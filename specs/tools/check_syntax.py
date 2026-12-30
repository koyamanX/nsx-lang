#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""NSX言語仕様のEBNFで適合試験の回路を構文解析する（Python 3.9以降、Lark 1.3）。

既定では構文解析の成否をコンパイルの期待値 EXPECT と比較する。
--syntax-only では、コンパイル成功を期待する回路と、構文解析段階の診断を
明示した回路の構文要件を確認する。試験ファイルの書式エラーはどちらでも失敗となる。
"""
import argparse
from collections import Counter
import csv
from dataclasses import dataclass
import hashlib
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

from lark import GrammarError, Lark, Token, Tree, UnexpectedInput
from lark.grammar import NonTerminal, RuleOptions, Terminal
from lark.load_grammar import Grammar, resolve_term_references

from check import CaseError, discover, read_case


SPECS = Path(__file__).resolve().parents[1]
REPO_ROOT = SPECS.parent
SPEC = SPECS / "nsx-language-specification.md"
START = "unit"
HEADING = re.compile(r"#### (EBNF-[0-9]+)\b.*")
FENCE = re.compile(r"`{3}([^`]*?)\s*")
EBNF = r"""
    start: production+
    production: NAME "=" alternatives ";"
    alternatives: sequence ("|" sequence)*
    sequence: item (","? item)*
    ?item: NAME | STRING | SPECIAL
         | "(" alternatives ")" -> group
         | "[" alternatives "]" -> optional
         | "{" alternatives "}" -> repeat
    NAME: /[a-zA-Z_][a-zA-Z_0-9]*/
    STRING: /"[^"\n]*"/
    SPECIAL: /\? [^\n]*? \?/
    %ignore /\s+/
"""


@dataclass(frozen=True, order=True)
class Reference:
    label: str
    name: str

    def __str__(self):
        return f"{self.label}/{self.name}"


def read_blocks():
    source = SPEC.read_text(encoding="utf-8")
    blocks = {}
    label = None
    fence = None
    body = []
    for number, line in enumerate(source.splitlines(keepends=True), 1):
        stripped = line.rstrip("\r\n")
        if fence is not None:
            if stripped == "```":
                if fence == "ebnf":
                    blocks[label] = "".join(body)
                fence = label = None
            elif fence == "ebnf":
                body.append(line)
            continue
        if heading := HEADING.fullmatch(stripped):
            label = heading[1]
        elif opening := FENCE.fullmatch(stripped):
            fence = opening[1]
            if fence == "ebnf":
                if not label or label in blocks:
                    raise ValueError(f"{SPEC}:{number}: EBNF block needs a unique numbered heading")
                body = []
        elif stripped.strip():
            label = None
    if fence == "ebnf" or not blocks:
        raise ValueError(f"{SPEC}: incomplete or missing EBNF blocks")
    return blocks


@dataclass(frozen=True)
class Production:
    ref: Reference
    body: Tree
    source: str


def read_rules(blocks):
    notation = Lark(EBNF, parser="lalr", propagate_positions=True)
    rules = {}
    for label, block in blocks.items():
        try:
            parsed = notation.parse(block)
        except UnexpectedInput as exc:
            raise ValueError(f"{label}: malformed EBNF at {exc.get_context(block).rstrip()}") from exc
        for production in parsed.children:
            name, body = production.children
            ref = Reference(label, str(name))
            if name in rules:
                raise ValueError(f"{ref}: duplicate production (also in {rules[name].ref.label})")
            pos = production.meta
            rules[str(name)] = Production(ref, body, block[pos.start_pos:pos.end_pos])
    return rules


class CheckedTokens:
    # 未知の文字もパーサーに渡し、その位置で候補になる生成規則を報告できるようにする。
    always_accept = ("INVALID",)

    def __init__(self, reserved, *, edition="1.0", dotdot_type=None, dotdoteq_type=None, gt_type=None):
        self.reserved = reserved
        self.edition = edition
        self.dotdot_type = dotdot_type
        self.dotdoteq_type = dotdoteq_type
        self.gt_type = gt_type

    def _split_edition11_ranges(self, stream):
        if self.edition != "1.1" or not self.dotdot_type or not self.dotdoteq_type:
            yield from stream
            return
        toks = list(stream)
        i = 0
        n = len(toks)
        while i < n:
            tok = toks[i]
            # NSX-8.1-004: 十進数字列の直後に .. が続く場合は UINT と .. / ..= に分割する。
            if (
                tok.type == "real_literal"
                and tok.value.endswith(".")
                and tok.value[:-1].isdigit()
                and i + 1 < n
                and toks[i + 1].start_pos == tok.end_pos
            ):
                nxt = toks[i + 1]
                uint_tok = Token.new_borrow_pos("UINT", tok.value[:-1], tok)
                if nxt.type == "real_literal" and nxt.value.startswith(".") and nxt.value[1:].isdigit():
                    yield uint_tok
                    yield Token.new_borrow_pos(self.dotdot_type, "..", tok)
                    yield Token.new_borrow_pos("UINT", nxt.value[1:], nxt)
                    i += 2
                    continue
                if nxt.value == ".":
                    if i + 2 < n and toks[i + 2].start_pos == nxt.end_pos and toks[i + 2].value == "=":
                        yield uint_tok
                        yield Token.new_borrow_pos(self.dotdoteq_type, "..=", nxt)
                        i += 3
                        continue
                    yield uint_tok
                    yield Token.new_borrow_pos(self.dotdot_type, "..", nxt)
                    i += 2
                    continue
            yield tok
            i += 1

    def _split_edition11_nested_angles(self, stream):
        if self.edition != "1.1" or not self.gt_type:
            yield from stream
            return
        # NSX-8.9-002: 入れ子のジェネリック実引数末尾に現れる >> を2つの > に分割する。
        angle_depths = []
        paren_depth = 0
        bracket_depth = 0
        brace_depth = 0
        prev_was_generic_lead = False
        for tok in stream:
            val = tok.value
            if val == "(":
                paren_depth += 1
                prev_was_generic_lead = False
            elif val == ")":
                paren_depth = max(0, paren_depth - 1)
                prev_was_generic_lead = False
            elif val == "[":
                bracket_depth += 1
                prev_was_generic_lead = False
            elif val == "]":
                bracket_depth = max(0, bracket_depth - 1)
                prev_was_generic_lead = False
            elif val == "{":
                brace_depth += 1
                angle_depths.clear()
                prev_was_generic_lead = False
            elif val == "}":
                brace_depth = max(0, brace_depth - 1)
                angle_depths.clear()
                prev_was_generic_lead = False
            elif val == ";":
                angle_depths.clear()
                prev_was_generic_lead = False
            elif val == "<" and prev_was_generic_lead:
                angle_depths.append((paren_depth, bracket_depth, brace_depth))
                prev_was_generic_lead = False
            elif val == ">" and angle_depths and angle_depths[-1] == (paren_depth, bracket_depth, brace_depth):
                angle_depths.pop()
                prev_was_generic_lead = False
            elif val == ">>" and len(angle_depths) >= 2 and angle_depths[-1] == (paren_depth, bracket_depth, brace_depth) and angle_depths[-2] == (paren_depth, bracket_depth, brace_depth):
                angle_depths.pop()
                angle_depths.pop()
                prev_was_generic_lead = False
                yield Token.new_borrow_pos(self.gt_type, ">", tok)
                yield Token.new_borrow_pos(self.gt_type, ">", tok)
                continue
            else:
                prev_was_generic_lead = (tok.type == "ID" or val in {"::", "bit"})
            yield tok

    def process(self, stream):
        # キーワードを認識した後で識別子を検査する。幅を名前で指定したリテラルも対象になる。
        prev_apostrophe = None
        for token in self._split_edition11_nested_angles(self._split_edition11_ranges(stream)):
            if prev_apostrophe is not None:
                # アポストロフィ直後の空白（NSX-A.2-014）と、基数文字 b/o/d/h に不正な数字が続く記述（NSX-A.2-010）を拒否する。
                has_space_after_quote = token.start_pos != prev_apostrophe.end_pos
                is_bad_radix_tail = (
                    token.type == "ID"
                    and len(token.value) >= 2
                    and token.value[0] in "bBoOdDhH"
                )
                if has_space_after_quote or is_bad_radix_tail:
                    token = Token.new_borrow_pos("INVALID", token, token)
                prev_apostrophe = None
            if token.type in {"ID", "bit_string_literal", "pattern_bit_string_literal"}:
                prefix = self.identifier.match(token)
                if prefix and (prefix[0] in self.reserved or "__" in prefix[0]):
                    token = Token.new_borrow_pos("INVALID", token, token)
            if token.value == "'":
                prev_apostrophe = token
            yield token
        # EBNFの END に対応する入力終端を一度だけ渡す。
        yield Token("FILE_END", "", start_pos=-1)


def value(item):
    return Tree("value", [item])


def quantified(item, op):
    return Tree("expr", [item, Token("OP", op)])


def regex(pattern):
    return value(Tree("literal", [Token("REGEXP", pattern)]))


def make_parser(blocks, *, edition="1.0"):
    """仕様書から読み込んだ番号付きのEBNFブロックをLarkの文法に変換する。"""
    rules = read_rules(blocks)
    # 付録A.2・B.8・B.9の字句規則は、構文解析の前に文字を一つの字句にまとめる。
    ignored = ["token_separator"]
    lexical = set()
    pending = ["ID", "UINT", "BITS", "real_literal", "bit_string_literal", "string_literal", *ignored]
    if "pattern_bit_string_literal" in rules:
        pending.append("pattern_bit_string_literal")
    while pending:
        name = pending.pop()
        if name not in rules:
            raise ValueError(f"undefined lexical production {name}")
        if name not in lexical:
            lexical.add(name)
            pending.extend(t for t in rules[name].body.scan_values(lambda t: isinstance(t, Token))
                           if t.type == "NAME")
    # 構文解析結果を仕様書の規則名で報告できるように、同じ名前をLarkでも使う。
    symbols = {name: Terminal(name) if name in lexical else NonTerminal(name) for name in rules}

    terminals = {"INVALID": (regex(r"/[\s\S]/"), -10)}

    def compile_node(node, owner):
        if isinstance(node, Token):
            if node.type == "STRING":
                return value(Tree("literal", [node]))
            if node.type == "SPECIAL":
                if node == "? end of input ?":
                    return value(Terminal("FILE_END"))
                if node.startswith("? pattern /") and node.endswith("/ ?"):
                    return regex(node[len("? pattern "):-2])
                raise ValueError(f"{rules[owner].ref}: unknown special sequence {node}")
            if node not in symbols:
                raise ValueError(f"{rules[owner].ref}: undefined symbol {node}")
            return value(symbols[node])
        children = [compile_node(x, owner) for x in node.children]
        if node.data == "group":
            return children[0]
        if node.data == "optional":
            return quantified(children[0], "?")
        if node.data == "repeat":
            return quantified(children[0], "*")
        if node.data == "alternatives":
            return Tree("expansions", children)
        return Tree("expansion", children)

    productions = []
    for name, production in rules.items():
        compiled = compile_node(production.body, name)
        if name in lexical:
            if name == "pattern_bit_string_literal":
                priority = 3
            elif name in {"real_literal", "bit_string_literal"}:
                priority = 2
            else:
                priority = 0
            terminals[name] = (compiled, priority)
        else:
            productions.append((name, (), compiled, RuleOptions(keep_all_tokens=True)))
    resolve_term_references({name: tree for name, (tree, _) in terminals.items()})
    terminals["FILE_END"] = (None, 0)  # 最後の字句の後で CheckedTokens が渡す。
    grammar = Grammar(productions, list(terminals.items()), ignored)
    with (SPECS / "reserved-words.csv").open(encoding="utf-8", newline="") as data:
        reserved = {row["予約語"] for row in csv.DictReader(data)}
    if edition == "1.1":
        # NSX-8.1-002: Edition 1.1 で追加される予約語を識別子から除外する。
        reserved = reserved | {"match", "pub", "in"}
    start_sym = "edition_1_1_source_file" if (edition == "1.1" and "edition_1_1_source_file" in rules) else START
    tokens = CheckedTokens(reserved, edition=edition)
    parser = Lark(grammar, start=start_sym, parser="earley", lexer="basic",
                  keep_all_tokens=True, postlex=tokens)
    tokens.identifier = re.compile(parser.get_terminal("ID").pattern.to_regexp())
    for term in parser.terminals:
        if term.pattern.type == "str":
            if term.pattern.value == "..":
                tokens.dotdot_type = term.name
            elif term.pattern.value == "..=":
                tokens.dotdoteq_type = term.name
            elif term.pattern.value == ">":
                tokens.gt_type = term.name
    return parser, {name: production.ref for name, production in rules.items()}


def rule_ref(origin, refs):
    # Larkが反復のために生成した補助規則は、仕様書にある元の規則に対応付ける。
    helper = re.fullmatch(r"__(.+)_(?:star|plus)_[0-9]+", origin)
    return refs.get(helper[1] if helper else origin)


def has_preprocessor_directives(source: str, *, edition: str = "1.0") -> bool:
    """ブロックコメント外の行頭 '#' 指令、または __FILE__ / __LINE__ を含むか判定する。"""
    if "__FILE__" in source or "__LINE__" in source:
        return True
    norm = source.removeprefix("\ufeff").replace("\r\n", "\n").replace("\r", "\n")
    lines = norm.split("\n")
    idx = 0
    in_block = False
    while idx < len(lines):
        buf = lines[idx]
        while buf.endswith("\\") and idx + 1 < len(lines):
            idx += 1
            buf = buf[:-1] + lines[idx]
        idx += 1

        i = 0
        n = len(buf)
        state = in_block
        at_code_start = not state
        while i < n:
            if state:
                end = buf.find("*/", i)
                if end < 0:
                    i = n
                else:
                    state = False
                    i = end + 2
                continue
            ch = buf[i]
            if at_code_start:
                if ch in " \t":
                    i += 1
                    continue
                if buf.startswith("/*", i):
                    state = True
                    i += 2
                    continue
                if ch == "#":
                    # NSX-8.1-003: Edition 1.1 の行頭 #[ は属性であり前処理指令ではない。
                    if edition == "1.1" and buf.startswith("#[", i):
                        at_code_start = False
                        i += 2
                        continue
                    return True
                at_code_start = False
            if buf.startswith("//", i):
                break
            if buf.startswith("/*", i):
                state = True
                i += 2
                continue
            i += 1
        in_block = state
    return False


_STANDALONE_PP_SHIM = r"""
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Frontend/Preprocessor.h"
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

int main(int argc, char **argv) {
  nsx::fe::PreprocessorOptions opts;
  std::vector<std::string> files;
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    if (a == "-E") {
      continue;
    } else if (a == "--edition" && i + 1 < argc) {
      std::string ed = argv[++i];
      opts.edition = (ed == "1.1") ? nsx::fe::LanguageEdition::V1_1
                                   : nsx::fe::LanguageEdition::V1_0;
    } else if (a == "-I" && i + 1 < argc) {
      opts.includeDirs.emplace_back(argv[++i]);
    } else if (a.rfind("-I", 0) == 0 && a.size() > 2) {
      opts.includeDirs.emplace_back(a.substr(2));
    } else {
      files.push_back(a);
    }
  }
  nsx::fe::DiagnosticEngine diag;
  std::vector<std::string> reqIds;
  std::string bundle;
  for (const auto &f : files) {
    std::ifstream is(f, std::ios::binary);
    if (!is) {
      std::cerr << "cannot open input file: " << f << "\n";
      return 1;
    }
    std::ostringstream ss;
    ss << is.rdbuf();
    auto res = nsx::fe::preprocessSource(f, ss.str(), opts, diag, reqIds);
    bundle += res.text;
  }
  if (diag.hasError) {
    for (const auto &d : diag.diags) {
      std::cerr << d.loc.file << ":" << d.loc.line << ":" << d.loc.column
                << ": error [" << d.code << "]: " << d.reason << "\n";
    }
    return 1;
  }
  std::cout << bundle;
  return 0;
}
"""

_CACHED_PP_CMD = None


def _get_cpp_preprocessor():
    global _CACHED_PP_CMD
    if _CACHED_PP_CMD is not None:
        return _CACHED_PP_CMD
    if os.environ.get("NSX_FORCE_STANDALONE_PP") != "1":
        for cand in (
            os.environ.get("NSXC"),
            str(REPO_ROOT / "build" / "nsxc"),
            shutil.which("nsxc"),
        ):
            if cand and Path(cand).is_file() and os.access(cand, os.X_OK):
                _CACHED_PP_CMD = cand
                return _CACHED_PP_CMD

    deps = [
        REPO_ROOT / "include" / "nsx" / "Frontend" / "Diagnostic.h",
        REPO_ROOT / "include" / "nsx" / "Frontend" / "Preprocessor.h",
        REPO_ROOT / "lib" / "Frontend" / "Diagnostic.cpp",
        REPO_ROOT / "lib" / "Frontend" / "Preprocessor.cpp",
    ]
    h = hashlib.sha256(_STANDALONE_PP_SHIM.encode("utf-8"))
    for p in deps:
        h.update(p.read_bytes())
    exe_path = Path(tempfile.gettempdir()) / f"nsx-pp-{h.hexdigest()[:12]}"
    if not (exe_path.is_file() and os.access(exe_path, os.X_OK)):
        cxx = shutil.which("c++") or shutil.which("g++") or shutil.which("clang++")
        if not cxx:
            raise RuntimeError("Neither nsxc nor a C++17 compiler (c++/g++/clang++) was found for preprocessing")
        with tempfile.TemporaryDirectory() as tmpdir:
            shim_cpp = Path(tmpdir) / "nsx_pp_main.cpp"
            shim_cpp.write_text(_STANDALONE_PP_SHIM, encoding="utf-8")
            tmp_exe = Path(tempfile.gettempdir()) / f".{exe_path.name}.{os.getpid()}.tmp"
            cmd = [
                cxx,
                "-std=c++17",
                "-O2",
                f"-I{REPO_ROOT / 'include'}",
                str(shim_cpp),
                str(REPO_ROOT / "lib" / "Frontend" / "Preprocessor.cpp"),
                str(REPO_ROOT / "lib" / "Frontend" / "Diagnostic.cpp"),
                "-o",
                str(tmp_exe),
            ]
            proc = subprocess.run(cmd, capture_output=True, text=True)
            if proc.returncode != 0:
                raise RuntimeError(f"Failed building standalone preprocessor helper:\n{proc.stderr}")
            os.replace(tmp_exe, exe_path)
    _CACHED_PP_CMD = str(exe_path)
    return _CACHED_PP_CMD


def preprocess_with_cpp(source: str, case_path=None, *, edition: str = "1.0") -> str:
    pp_exe = _get_cpp_preprocessor()
    suffix = case_path.suffix if (case_path is not None and case_path.suffix) else ".nsx"
    with tempfile.NamedTemporaryFile(mode="w", encoding="utf-8", suffix=suffix, delete=False) as tf:
        tf.write(source)
        tmp_path = tf.name
    try:
        cmd = [pp_exe, "-E"]
        if edition != "1.0":
            cmd.extend(["--edition", edition])
        if case_path is not None:
            cmd.extend(["-I", str(case_path.resolve().parent)])
        cmd.append(tmp_path)
        proc = subprocess.run(cmd, capture_output=True, text=True)
        if proc.returncode != 0:
            raise RuntimeError(proc.stderr.strip() or f"preprocess failed with exit {proc.returncode}")
        return proc.stdout
    finally:
        try:
            os.unlink(tmp_path)
        except OSError:
            pass


def parse_case(parser, ids, source, case_path=None, *, edition="1.0"):
    source = source.removeprefix("\ufeff").replace("\r\n", "\n").replace("\r", "\n")
    # 行頭の # 指令を含む適合試験は C++ プリプロセッサ（nsxc -E 相当）適用後に EBNF 構文検査を行う。
    if has_preprocessor_directives(source, edition=edition):
        try:
            source = preprocess_with_cpp(source, case_path=case_path, edition=edition)
        except (RuntimeError, OSError) as exc:
            return str(exc), []
    try:
        tree = parser.parse(source)
    except UnexpectedInput as exc:
        candidates = {rule_ref(rule.origin.name, ids) for rule, _ in (exc.state or ())}
        if getattr(exc, "pos_in_stream", -1) < 0:
            lines = source.split("\n")
            reason = f"{len(lines)}:{len(lines[-1]) + 1}: unexpected EOF"
        else:
            reason = f"{exc.line}:{exc.column}: {exc.get_context(source, span=32).rstrip()}"
        return reason, sorted(candidates - {None})
    used = {ids[node.data] for node in tree.iter_subtrees() if node.data in ids}
    used.update(ids[t.type] for t in tree.scan_values(lambda t: isinstance(t, Token) and t.type in ids))
    return None, sorted(used)


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("paths", nargs="*", type=Path, help="Compliance files or directories (default: cases)")
    cli.add_argument("--verbose", action="store_true", help="also show matching cases with their IDs")
    cli.add_argument("--audit", action="store_true", help="report case counts by EBNF ID")
    cli.add_argument("--syntax-only", action="store_true",
                     help="require valid syntax for compile accepts and syntax errors for stage=parse cases")
    lookup = cli.add_mutually_exclusive_group()
    lookup.add_argument("--show-rule", metavar="ID[/NAME]", help="print a block or one named production verbatim")
    lookup.add_argument("--rule-map", action="store_true", help="list source IDs, names, and generated parser symbols")
    args = cli.parse_args()
    try:
        blocks = read_blocks()
        if args.show_rule:
            label, slash, name = args.show_rule.partition("/")
            if label not in blocks:
                cli.error(f"unknown EBNF ID: {label}")
            if slash:
                rule = read_rules({label: blocks[label]}).get(name)
                if rule is None:
                    cli.error(f"unknown EBNF production: {args.show_rule}")
                print(rule.ref)
                print(rule.source)
            else:
                print(label)
                print(blocks[label], end="")
            return 0
        parser, ids = make_parser(blocks, edition="1.0")
        parser_1_1, _ = make_parser(blocks, edition="1.1")
        if args.rule_map:
            print("EBNF ID\tsource production\tparser symbol")
            for symbol, ref in sorted(ids.items(), key=lambda item: item[1]):
                print(f"{ref.label}\t{ref.name}\t{symbol}")
            return 0
        groups = {label: [] for label in blocks}
        for ref in ids.values():
            groups[ref.label].append(ref.name)
        paths = discover(args.paths or [SPECS / "compliance" / "cases"])
    except (ValueError, OSError, GrammarError) as exc:
        cli.error(str(exc))
    print(f"Specification: {len(ids)} productions in {len(groups)} numbered blocks; start = {START}")
    counts = Counter()
    cited = Counter()
    derived = Counter()
    candidates = Counter()
    parse_required = Counter()
    invalid = 0
    mismatches = 0
    for path in paths:
        try:
            case = read_case(path)
        except (CaseError, OSError) as exc:
            print(exc, file=sys.stderr)
            invalid += 1
            continue
        edition = case.metadata.get("EDITION", "1.0")
        active_parser = parser_1_1 if edition == "1.1" else parser
        reason, labels = parse_case(active_parser, ids, case.source, case_path=path, edition=edition)
        if not reason and case.extra_sources:
            all_labels = set(labels)
            for extra_name, extra_lines in case.extra_sources.items():
                extra_reason, extra_labels = parse_case(
                    active_parser,
                    ids,
                    "\n".join(extra_lines) + "\n",
                    case_path=path.parent / extra_name,
                    edition=edition,
                )
                if extra_reason:
                    reason = f"{extra_name}: {extra_reason}"
                    labels = extra_labels
                    break
                all_labels.update(extra_labels)
            if not reason:
                labels = sorted(all_labels)
        actual = "reject" if reason else "accept"
        expected = case.metadata["EXPECT"]
        counts[expected, actual] += 1
        cited.update({tag.strip() for tag in case.metadata["SPEC"].split(",")})
        (candidates if reason else derived).update({ref.label for ref in labels})
        requires_parse_error = any(detail.get("stage") == "parse" for detail in case.observations.get("details", []))
        if requires_parse_error:
            parse_required[actual] += 1
        mismatch = actual != expected
        if args.syntax_only:
            # コンパイルエラーには未宣言の識別子などの意味エラーも含まれる。
            # 構文エラーを要求するのは、試験が診断の段階に parse を指定した場合だけ。
            mismatch = (expected == "accept" and actual == "reject") or (requires_parse_error and actual == "accept")
        mismatches += mismatch
        if args.verbose or mismatch:
            refs = "candidates" if reason else "derivation"
            print(f"{path}: EXPECT={expected} parse={actual} SPEC=[{case.metadata['SPEC']}] "
                  f"{refs}=[{', '.join(map(str, labels))}]" + (f" at {reason}" if reason else ""))

    if args.audit:
        print("EBNF ID    SPEC cases  accepted derivations  rejection candidates  productions")
        for label, members in sorted(groups.items()):
            print(f"{label} {cited[label]:>11} {derived[label]:>21} {candidates[label]:>21}  {', '.join(members)}")
    print("EXPECT   parse=accept  parse=reject")
    for expected in ("accept", "reject"):
        print(f"{expected:<8} {counts[expected, 'accept']:>12}  {counts[expected, 'reject']:>12}")
    print(f"CHECK-DETAIL stage=parse: {parse_required['reject']} rejected, {parse_required['accept']} accepted")
    comparison = "syntax expectation mismatches" if args.syntax_only else "differences from compile EXPECT"
    print(f"{sum(counts.values())} parsed, {mismatches} {comparison}, {invalid} case errors")
    return int(bool(mismatches or invalid))


if __name__ == "__main__":
    sys.exit(main())
