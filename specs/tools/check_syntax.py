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
from pathlib import Path
import re
import sys

from lark import GrammarError, Lark, Token, Tree, UnexpectedInput
from lark.grammar import NonTerminal, RuleOptions, Terminal
from lark.load_grammar import Grammar, resolve_term_references

from check import CaseError, discover, read_case
from preprocess import PreprocessError, has_preprocessor_directives, preprocess_source


SPECS = Path(__file__).resolve().parents[1]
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

    def __init__(self, reserved):
        self.reserved = reserved

    def process(self, stream):
        # キーワードを認識した後で識別子を検査する。幅を名前で指定したリテラルも対象になる。
        for token in stream:
            if token.type in {"ID", "bit_string_literal"}:
                prefix = self.identifier.match(token)
                if prefix and (prefix[0] in self.reserved or "__" in prefix[0]):
                    token = Token.new_borrow_pos("INVALID", token, token)
            yield token
        # EBNFの END に対応する入力終端を一度だけ渡す。
        yield Token("FILE_END", "", start_pos=-1)


def value(item):
    return Tree("value", [item])


def quantified(item, op):
    return Tree("expr", [item, Token("OP", op)])


def regex(pattern):
    return value(Tree("literal", [Token("REGEXP", pattern)]))


def make_parser(blocks):
    """仕様書から読み込んだ番号付きのEBNFブロックをLarkの文法に変換する。"""
    rules = read_rules(blocks)
    # 付録A.2とB.8の字句規則は、構文解析の前に文字を一つの字句にまとめる。
    ignored = ["token_separator"]
    lexical = set()
    pending = ["ID", "UINT", "BITS", "real_literal", "bit_string_literal", "string_literal", *ignored]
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
            priority = 2 if name in {"real_literal", "bit_string_literal"} else 0
            terminals[name] = (compiled, priority)
        else:
            productions.append((name, (), compiled, RuleOptions(keep_all_tokens=True)))
    resolve_term_references({name: tree for name, (tree, _) in terminals.items()})
    terminals["FILE_END"] = (None, 0)  # 最後の字句の後で CheckedTokens が渡す。
    grammar = Grammar(productions, list(terminals.items()), ignored)
    with (SPECS / "reserved-words.csv").open(encoding="utf-8", newline="") as data:
        reserved = {row["予約語"] for row in csv.DictReader(data)}
    tokens = CheckedTokens(reserved)
    parser = Lark(grammar, start=START, parser="earley", lexer="basic",
                  keep_all_tokens=True, postlex=tokens)
    tokens.identifier = re.compile(parser.get_terminal("ID").pattern.to_regexp())
    return parser, {name: production.ref for name, production in rules.items()}


def rule_ref(origin, refs):
    # Larkが反復のために生成した補助規則は、仕様書にある元の規則に対応付ける。
    helper = re.fullmatch(r"__(.+)_(?:star|plus)_[0-9]+", origin)
    return refs.get(helper[1] if helper else origin)


def parse_case(parser, ids, source, case_path=None):
    source = source.removeprefix("\ufeff").replace("\r\n", "\n").replace("\r", "\n")
    # 行頭の # 指令を含む適合試験は前処理後に EBNF 構文検査を適用する。
    if has_preprocessor_directives(source):
        inc_dirs = [case_path.resolve().parent] if case_path is not None else []
        try:
            source = preprocess_source(
                source,
                filename=str(case_path) if case_path is not None else "<case>",
                include_dirs=inc_dirs,
            )
        except PreprocessError as exc:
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
        parser, ids = make_parser(blocks)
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
        reason, labels = parse_case(parser, ids, case.source, case_path=path)
        if not reason and case.extra_sources:
            all_labels = set(labels)
            for extra_name, extra_lines in case.extra_sources.items():
                extra_reason, extra_labels = parse_case(
                    parser,
                    ids,
                    "\n".join(extra_lines) + "\n",
                    case_path=path.parent / extra_name,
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
