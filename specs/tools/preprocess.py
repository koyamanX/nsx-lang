#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""NSX前処理（#include / #define / 条件分岐 / #pragma once / %マクロ名% 連結）のPython実装。"""
from pathlib import Path
import re


MAX_INCLUDE_DEPTH = 64
MAX_EXPAND_DEPTH = 64
IDENT_RE = re.compile(r"[A-Za-z_][A-Za-z0-9_]*")


class PreprocessError(Exception):
    """前処理中のエラー（ファイル未検出、閉じていない条件ブロック等）を表す。"""


def _is_ident_start(ch: str) -> bool:
    return ("a" <= ch <= "z") or ("A" <= ch <= "Z") or ch == "_"


def _is_ident_cont(ch: str) -> bool:
    return _is_ident_start(ch) or ("0" <= ch <= "9")


def _split_logical_lines(raw: str, *, strip_bom: bool = True):
    """改行・行末バックスラッシュ継続を結合して (テキスト, 物理開始行番号) の列を返す。"""
    if strip_bom and raw.startswith("\ufeff"):
        raw = raw[1:]
    norm = raw.replace("\r\n", "\n").replace("\r", "\n")
    phys = norm.split("\n")
    if phys and phys[-1] == "":
        phys.pop()

    out = []
    idx = 0
    n = len(phys)
    while idx < n:
        start_line = idx + 1
        buf = phys[idx]
        while buf.endswith("\\") and idx + 1 < n:
            buf = buf[:-1] + phys[idx + 1]
            idx += 1
        out.append((buf, start_line))
        idx += 1
    return out


def _strip_directive_comments(s: str, in_block: bool):
    """指令行からコメントを除去し、複数行ブロックコメント状態を更新する。"""
    out = []
    in_str = False
    i = 0
    n = len(s)
    while i < n:
        if in_block:
            if i + 1 < n and s[i] == "*" and s[i + 1] == "/":
                in_block = False
                i += 2
                out.append(" ")
            else:
                i += 1
            continue
        if in_str:
            out.append(s[i])
            if s[i] == "\\" and i + 1 < n:
                out.append(s[i + 1])
                i += 2
            else:
                if s[i] == '"':
                    in_str = False
                i += 1
            continue
        if i + 1 < n and s[i] == "/" and s[i + 1] == "/":
            break
        if i + 1 < n and s[i] == "/" and s[i + 1] == "*":
            in_block = True
            i += 2
            continue
        if s[i] == '"':
            in_str = True
        out.append(s[i])
        i += 1
    return "".join(out), in_block


def _advance_comment_state(s: str, in_block: bool) -> bool:
    """通常コード行上のブロックコメント状態を更新して返す。"""
    in_str = False
    i = 0
    n = len(s)
    while i < n:
        if in_block:
            if i + 1 < n and s[i] == "*" and s[i + 1] == "/":
                in_block = False
                i += 2
            else:
                i += 1
            continue
        if in_str:
            if s[i] == "\\" and i + 1 < n:
                i += 2
            else:
                if s[i] == '"':
                    in_str = False
                i += 1
            continue
        if i + 1 < n and s[i] == "/" and s[i + 1] == "/":
            break
        if i + 1 < n and s[i] == "/" and s[i + 1] == "*":
            in_block = True
            i += 2
            continue
        if s[i] == '"':
            in_str = True
        i += 1
    return in_block


def _starts_with_hash(line: str, in_block: bool) -> bool:
    if in_block:
        return False
    return line.lstrip(" \t").startswith("#")


def has_preprocessor_directives(source: str) -> bool:
    """ブロックコメント外の行頭 '#' 指令、または __FILE__ / __LINE__ を含むか判定する。"""
    if "__FILE__" in source or "__LINE__" in source:
        return True
    in_block = False
    for text, _ in _split_logical_lines(source, strip_bom=True):
        if _starts_with_hash(text, in_block):
            return True
        in_block = _advance_comment_state(text, in_block)
    return False


class _IfExprEvaluator:
    """#if / #elif の定数整数式を評価する。"""

    def __init__(self, text: str, loc: str):
        self.s = text
        self.p = 0
        self.loc = loc

    def skip_ws(self):
        while self.p < len(self.s) and self.s[self.p] in " \t":
            self.p += 1

    def consume(self, op: str) -> bool:
        self.skip_ws()
        if not self.s.startswith(op, self.p):
            return False
        if len(op) == 1 and op in "<>=!&|" and self.p + 1 < len(self.s) and self.s[self.p + 1] in (op, "="):
            return False
        self.p += len(op)
        return True

    def parse(self) -> int:
        val = self._ternary()
        self.skip_ws()
        if self.p < len(self.s):
            raise PreprocessError(f"{self.loc}: unexpected trailing tokens in '#if' expression")
        return val

    def _ternary(self) -> int:
        c = self._log_or()
        if self.consume("?"):
            t = self._ternary()
            if not self.consume(":"):
                raise PreprocessError(f"{self.loc}: expected ':' in conditional '#if' expression")
            f = self._ternary()
            return t if c else f
        return c

    def _log_or(self) -> int:
        v = self._log_and()
        while self.consume("||"):
            r = self._log_and()
            v = int(bool(v) or bool(r))
        return v

    def _log_and(self) -> int:
        v = self._bit_or()
        while self.consume("&&"):
            r = self._bit_or()
            v = int(bool(v) and bool(r))
        return v

    def _bit_or(self) -> int:
        v = self._bit_xor()
        while self.consume("|"):
            v |= self._bit_xor()
        return v

    def _bit_xor(self) -> int:
        v = self._bit_and()
        while self.consume("^"):
            v ^= self._bit_and()
        return v

    def _bit_and(self) -> int:
        v = self._eq()
        while self.consume("&"):
            v &= self._eq()
        return v

    def _eq(self) -> int:
        v = self._rel()
        while True:
            if self.consume("=="):
                v = int(v == self._rel())
            elif self.consume("!="):
                v = int(v != self._rel())
            else:
                break
        return v

    def _rel(self) -> int:
        v = self._shift()
        while True:
            if self.consume("<="):
                v = int(v <= self._shift())
            elif self.consume(">="):
                v = int(v >= self._shift())
            elif self.consume("<"):
                v = int(v < self._shift())
            elif self.consume(">"):
                v = int(v > self._shift())
            else:
                break
        return v

    def _shift(self) -> int:
        v = self._add()
        while True:
            if self.consume("<<"):
                sh = self._add()
                v = (v << sh) if 0 <= sh < 64 else 0
            elif self.consume(">>"):
                sh = self._add()
                v = (v >> sh) if 0 <= sh < 64 else 0
            else:
                break
        return v

    def _add(self) -> int:
        v = self._mul()
        while True:
            if self.consume("+"):
                v += self._mul()
            elif self.consume("-"):
                v -= self._mul()
            else:
                break
        return v

    def _mul(self) -> int:
        v = self._unary()
        while True:
            if self.consume("*"):
                v *= self._unary()
            elif self.consume("/"):
                r = self._unary()
                if r == 0:
                    raise PreprocessError(f"{self.loc}: division by zero in '#if' expression")
                v = int(v / r)
            elif self.consume("%"):
                r = self._unary()
                if r == 0:
                    raise PreprocessError(f"{self.loc}: modulo by zero in '#if' expression")
                v %= r
            else:
                break
        return v

    def _unary(self) -> int:
        self.skip_ws()
        if self.consume("!"):
            return int(not bool(self._unary()))
        if self.consume("~"):
            return ~self._unary()
        if self.consume("-"):
            return -self._unary()
        if self.consume("+"):
            return self._unary()
        return self._primary()

    def _primary(self) -> int:
        self.skip_ws()
        if self.p >= len(self.s):
            raise PreprocessError(f"{self.loc}: unexpected end of '#if' expression")
        if self.s[self.p] == "(":
            self.p += 1
            v = self._ternary()
            if not self.consume(")"):
                raise PreprocessError(f"{self.loc}: expected ')' in '#if' expression")
            return v
        if self.s[self.p].isdigit():
            if self.s.startswith(("0x", "0X"), self.p):
                j = self.p + 2
                while j < len(self.s) and (self.s[j] in "0123456789abcdefABCDEF_"):
                    j += 1
                tok = self.s[self.p + 2 : j].replace("_", "")
                self.p = j
                return int(tok or "0", 16)
            if self.s.startswith(("0b", "0B"), self.p):
                j = self.p + 2
                while j < len(self.s) and self.s[j] in "01_":
                    j += 1
                tok = self.s[self.p + 2 : j].replace("_", "")
                self.p = j
                return int(tok or "0", 2)
            j = self.p
            while j < len(self.s) and self.s[j].isdigit():
                j += 1
            val = int(self.s[self.p : j], 10)
            self.p = j
            return val
        if _is_ident_start(self.s[self.p]):
            j = self.p + 1
            while j < len(self.s) and _is_ident_cont(self.s[j]):
                j += 1
            self.p = j
            return 0
        raise PreprocessError(f"{self.loc}: invalid token in '#if' expression")


def _escape_str_lit(s: str) -> str:
    return '"' + s.replace("\\", "\\\\").replace('"', '\\"') + '"'


def _stringify_arg(raw: str) -> str:
    trimmed = raw.strip(" \t\r\n")
    out = ['"']
    in_str = False
    pending_ws = False
    i = 0
    n = len(trimmed)
    while i < n:
        c = trimmed[i]
        if in_str:
            out.append("\\\\" if c == "\\" else ('\\"' if c == '"' else c))
            if c == "\\" and i + 1 < n:
                i += 1
                nc = trimmed[i]
                out.append("\\\\" if nc == "\\" else ('\\"' if nc == '"' else nc))
            elif c == '"':
                in_str = False
            i += 1
            continue
        if c in " \t\r\n":
            pending_ws = True
            i += 1
            continue
        if pending_ws:
            out.append(" ")
            pending_ws = False
        if c == '"':
            in_str = True
            out.append('\\"')
        elif c == "\\":
            out.append("\\\\")
        else:
            out.append(c)
        i += 1
    out.append('"')
    return "".join(out)


def _paste_object_body(body: str) -> str:
    if "##" not in body:
        return body
    out = []
    in_str = False
    i = 0
    n = len(body)
    while i < n:
        if in_str:
            out.append(body[i])
            if body[i] == "\\" and i + 1 < n:
                out.append(body[i + 1])
                i += 2
            else:
                if body[i] == '"':
                    in_str = False
                i += 1
            continue
        if body[i] == '"':
            in_str = True
            out.append(body[i])
            i += 1
            continue
        if i + 1 < n and body[i] == "#" and body[i + 1] == "#":
            while out and out[-1] in " \t":
                out.pop()
            i += 2
            while i < n and body[i] in " \t":
                i += 1
            continue
        out.append(body[i])
        i += 1
    return "".join(out)


class _Preprocessor:
    def __init__(self, include_dirs, defines, undefs):
        self.include_dirs = [Path(d) for d in include_dirs]
        self.macros = {}
        for k, v in (defines or {}).items():
            self.macros[k] = (False, False, [], v if v != "" else "1")
        for u in (undefs or ()):
            self.macros.pop(u, None)
        self.pragma_once = set()

    def run(self, filename: str, source: str) -> str:
        if not self.macros and not has_preprocessor_directives(source):
            return source
        chunks = []
        self._process_buffer(Path(filename), source, 0, f"{filename}:1", chunks)
        return "".join(chunks)

    def _expand(self, text: str, expanding: set, depth: int, cur_file: str, start_line: int) -> str:
        if depth > MAX_EXPAND_DEPTH:
            return text
        out = []
        in_block = False
        in_str = False
        cur_line = start_line
        i = 0
        n = len(text)
        while i < n:
            if in_block:
                if i + 1 < n and text[i] == "*" and text[i + 1] == "/":
                    out.append("*/")
                    in_block = False
                    i += 2
                else:
                    if text[i] == "\n":
                        cur_line += 1
                    out.append(text[i])
                    i += 1
                continue
            if in_str:
                if text[i] == "\n":
                    cur_line += 1
                out.append(text[i])
                if text[i] == "\\" and i + 1 < n:
                    if text[i + 1] == "\n":
                        cur_line += 1
                    out.append(text[i + 1])
                    i += 2
                else:
                    if text[i] == '"':
                        in_str = False
                    i += 1
                continue
            if i + 1 < n and text[i] == "/" and text[i + 1] == "/":
                out.append(text[i:])
                break
            if i + 1 < n and text[i] == "/" and text[i + 1] == "*":
                out.append("/*")
                in_block = True
                i += 2
                continue
            if text[i] == '"':
                out.append('"')
                in_str = True
                i += 1
                continue

            if text[i] == "%" and i + 2 < n and _is_ident_start(text[i + 1]):
                j = i + 1
                while j < n and _is_ident_cont(text[j]):
                    j += 1
                if j < n and text[j] == "%":
                    mname = text[i + 1 : j]
                    m = self.macros.get(mname)
                    if m is not None and not m[0] and mname not in expanding:
                        expanding.add(mname)
                        rep = self._expand(_paste_object_body(m[3]), expanding, depth + 1, cur_file, cur_line).strip(" \t")
                        expanding.remove(mname)
                        out.append(rep)
                        i = j + 1
                        continue

            if _is_ident_start(text[i]):
                j = i + 1
                while j < n and _is_ident_cont(text[j]):
                    j += 1
                ident = text[i:j]
                m = self.macros.get(ident)
                if m is None:
                    if ident == "__FILE__":
                        out.append(_escape_str_lit(cur_file))
                        i = j
                        continue
                    if ident == "__LINE__":
                        out.append(str(cur_line))
                        i = j
                        continue
                    out.append(ident)
                    i = j
                    continue
                if ident in expanding:
                    out.append(ident)
                    i = j
                    continue
                is_fn, is_var, params, body = m
                if not is_fn:
                    expanding.add(ident)
                    out.append(self._expand(_paste_object_body(body), expanding, depth + 1, cur_file, cur_line))
                    expanding.remove(ident)
                    i = j
                    continue
                call_line = cur_line
                p = j
                while p < n and text[p] in " \t\n":
                    p += 1
                if p >= n or text[p] != "(":
                    out.append(ident)
                    i = j
                    continue
                parsed = self._parse_call_args(text, p)
                if parsed is None:
                    out.append(ident)
                    i = j
                    continue
                raw_args, close_pos = parsed
                va_empty = is_var and (
                    len(raw_args) <= len(params)
                    or (not params and len(raw_args) == 1 and raw_args[0].strip(" \t") == "")
                )
                if not params and len(raw_args) == 1 and raw_args[0].strip(" \t") == "":
                    raw_args = []
                if not is_var and len(raw_args) != len(params):
                    raise PreprocessError(
                        f"{cur_file}:{call_line}: macro '{ident}' expects {len(params)} argument(s), got {len(raw_args)}"
                    )
                if is_var and len(raw_args) < len(params):
                    raise PreprocessError(
                        f"{cur_file}:{call_line}: variadic macro '{ident}' expects at least {len(params)} argument(s)"
                    )
                sub = self._substitute_fn(params, is_var, va_empty, body, raw_args, expanding, depth + 1, cur_file, call_line)
                expanding.add(ident)
                out.append(self._expand(sub, expanding, depth + 1, cur_file, call_line))
                expanding.remove(ident)
                cur_line += text[i : close_pos + 1].count("\n")
                i = close_pos + 1
                continue

            if text[i] == "\n":
                cur_line += 1
            out.append(text[i])
            i += 1
        return "".join(out)

    def _parse_call_args(self, text: str, lparen: int):
        args = []
        depth = 0
        in_str = False
        in_blk = False
        arg_start = lparen + 1
        i = lparen
        n = len(text)
        while i < n:
            if in_blk:
                if i + 1 < n and text[i] == "*" and text[i + 1] == "/":
                    in_blk = False
                    i += 2
                else:
                    i += 1
                continue
            if in_str:
                if text[i] == "\\" and i + 1 < n:
                    i += 2
                else:
                    if text[i] == '"':
                        in_str = False
                    i += 1
                continue
            if i + 1 < n and text[i] == "/" and text[i + 1] == "*":
                in_blk = True
                i += 2
                continue
            if i + 1 < n and text[i] == "/" and text[i + 1] == "/":
                while i < n and text[i] != "\n":
                    i += 1
                continue
            if text[i] == '"':
                in_str = True
                i += 1
                continue
            if text[i] == "(":
                depth += 1
            elif text[i] == ")":
                depth -= 1
                if depth == 0:
                    args.append(text[arg_start:i])
                    return args, i
            elif text[i] == "," and depth == 1:
                args.append(text[arg_start:i])
                arg_start = i + 1
            i += 1
        return None

    def _substitute_fn(self, params, is_var: bool, va_empty: bool, body, raw_args, expanding: set, depth: int, cur_file: str, call_line: int) -> str:
        raw_map = {}
        exp_map = {}
        for idx, pname in enumerate(params):
            rv = raw_args[idx].strip(" \t") if idx < len(raw_args) else ""
            raw_map[pname] = rv
            exp_map[pname] = self._expand(rv, expanding, depth, cur_file, call_line)
        if is_var:
            va_items = [a.strip(" \t") for a in raw_args[len(params) :]]
            raw_map["__VA_ARGS__"] = ", ".join(va_items)
            exp_map["__VA_ARGS__"] = ", ".join(
                self._expand(rv, expanding, depth, cur_file, call_line) for rv in va_items
            )

        pieces = []  # (text, is_marker, pre_subst)
        i = 0
        n = len(body)
        while i < n:
            if body[i] == '"':
                j = i + 1
                while j < n:
                    if body[j] == "\\" and j + 1 < n:
                        j += 2
                    elif body[j] == '"':
                        j += 1
                        break
                    else:
                        j += 1
                pieces.append((body[i:j], False, True))
                i = j
                continue
            if i + 1 < n and body[i] == "#" and body[i + 1] == "#":
                while pieces and not pieces[-1][1] and pieces[-1][0].strip(" \t") == "":
                    pieces.pop()
                i += 2
                while i < n and body[i] in " \t":
                    i += 1
                if is_var and va_empty and pieces and not pieces[-1][1] and pieces[-1][0] == "," and i < n and _is_ident_start(body[i]):
                    e = i + 1
                    while e < n and _is_ident_cont(body[e]):
                        e += 1
                    if body[i:e] == "__VA_ARGS__":
                        pieces.pop()
                        i = e
                        continue
                if pieces:
                    pieces.append(("##MARKER##", True, False))
                continue
            if body[i] == "#":
                p = i + 1
                while p < n and body[p] in " \t":
                    p += 1
                if p < n and _is_ident_start(body[p]):
                    e = p + 1
                    while e < n and _is_ident_cont(body[e]):
                        e += 1
                    pname = body[p:e]
                    if pname in raw_map:
                        pieces.append((_stringify_arg(raw_map[pname]), False, True))
                        i = e
                        continue
            if _is_ident_start(body[i]):
                j = i + 1
                while j < n and _is_ident_cont(body[j]):
                    j += 1
                pieces.append((body[i:j], False, False))
                i = j
                continue
            j = i + 1
            if body[i] in " \t":
                while j < n and body[j] in " \t":
                    j += 1
            pieces.append((body[i:j], False, False))
            i = j

        out = []
        for idx, (tok, is_mark, pre_sub) in enumerate(pieces):
            if is_mark:
                continue
            if pre_sub:
                out.append(tok)
                continue
            adj = (idx > 0 and pieces[idx - 1][1]) or (idx + 1 < len(pieces) and pieces[idx + 1][1])
            if tok in raw_map:
                out.append(raw_map[tok] if adj else exp_map[tok])
            else:
                out.append(tok)
        return "".join(out)

    def _eval_if(self, expr: str, loc: str, cur_file: str, cur_line: int) -> bool:
        pre = []
        i = 0
        n = len(expr)
        in_str = False
        while i < n:
            if in_str:
                pre.append(expr[i])
                if expr[i] == "\\" and i + 1 < n:
                    pre.append(expr[i + 1])
                    i += 2
                else:
                    if expr[i] == '"':
                        in_str = False
                    i += 1
                continue
            if expr[i] == '"':
                in_str = True
                pre.append(expr[i])
                i += 1
                continue
            if _is_ident_start(expr[i]):
                j = i + 1
                while j < n and _is_ident_cont(expr[j]):
                    j += 1
                ident = expr[i:j]
                if ident == "defined":
                    p = j
                    while p < n and expr[p] in " \t":
                        p += 1
                    has_p = False
                    if p < n and expr[p] == "(":
                        has_p = True
                        p += 1
                        while p < n and expr[p] in " \t":
                            p += 1
                    ns = p
                    while p < n and _is_ident_cont(expr[p]):
                        p += 1
                    target = expr[ns:p]
                    if has_p:
                        while p < n and expr[p] in " \t":
                            p += 1
                        if p < n and expr[p] == ")":
                            p += 1
                    pre.append("1" if target in self.macros else "0")
                    i = p
                    continue
                pre.append(ident)
                i = j
                continue
            pre.append(expr[i])
            i += 1
        expanded = self._expand("".join(pre), set(), 0, cur_file, cur_line)
        return _IfExprEvaluator(expanded, loc).parse() != 0

    def _resolve_include(self, cur_file: Path, target: str, is_sys: bool):
        p = Path(target)
        if p.is_absolute():
            return p if p.is_file() else None
        dirs = (
            self.include_dirs + [cur_file.parent]
            if is_sys
            else [cur_file.parent] + self.include_dirs
        )
        for d in dirs:
            cand = d / p
            if cand.is_file():
                return cand
        return None

    def _process_buffer(self, file_path: Path, source: str, depth: int, inc_loc: str, chunks):
        if depth > MAX_INCLUDE_DEPTH:
            raise PreprocessError(f"{inc_loc}: include nesting depth exceeded")
        lines = _split_logical_lines(source, strip_bom=True)
        cond_stack = []
        in_block = False
        li = 0
        while li < len(lines):
            text, phys_line = lines[li]
            loc = f"{file_path}:{phys_line}"
            if _starts_with_hash(text, in_block):
                cleaned, in_block = _strip_directive_comments(text, in_block)
                s = cleaned.lstrip(" \t")[1:].lstrip(" \t")
                m = IDENT_RE.match(s)
                if not m:
                    li += 1
                    continue
                directive = m.group(0)
                rest = s[m.end() :].lstrip(" \t")
                active = True if not cond_stack else cond_stack[-1][2]

                if directive in ("ifdef", "ifndef"):
                    nm_m = IDENT_RE.match(rest.strip(" \t"))
                    cond = bool(nm_m and nm_m.group(0) in self.macros)
                    if directive == "ifndef":
                        cond = not cond
                    cond_stack.append([active, active and cond, active and cond, False, loc])
                elif directive == "if":
                    cond = self._eval_if(rest, loc, str(file_path), phys_line) if active else False
                    cond_stack.append([active, active and cond, active and cond, False, loc])
                elif directive == "elif":
                    if not cond_stack or cond_stack[-1][3]:
                        raise PreprocessError(f"{loc}: unexpected '#elif' directive")
                    cf = cond_stack[-1]
                    if cf[0] and not cf[1]:
                        cond = self._eval_if(rest, loc, str(file_path), phys_line)
                        cf[1] = cond
                        cf[2] = cond
                    else:
                        cf[2] = False
                elif directive == "else":
                    if not cond_stack or cond_stack[-1][3]:
                        raise PreprocessError(f"{loc}: unexpected '#else' directive")
                    cf = cond_stack[-1]
                    cf[3] = True
                    cf[2] = cf[0] and not cf[1]
                    cf[1] = True
                elif directive == "endif":
                    if not cond_stack:
                        raise PreprocessError(f"{loc}: unexpected '#endif' directive")
                    cond_stack.pop()
                elif not active:
                    pass
                elif directive == "define":
                    nm_m = IDENT_RE.match(rest)
                    if not nm_m:
                        raise PreprocessError(f"{loc}: expected macro name after '#define'")
                    mname = nm_m.group(0)
                    after = rest[nm_m.end() :]
                    if after.startswith("("):
                        close_p = after.find(")")
                        if close_p < 0:
                            raise PreprocessError(f"{loc}: unterminated macro parameter list")
                        raw_p = [x.strip(" \t") for x in after[1:close_p].split(",") if x.strip(" \t")]
                        plist = []
                        is_var = False
                        for pi, pt in enumerate(raw_p):
                            if pt == "...":
                                if pi + 1 != len(raw_p):
                                    raise PreprocessError(f"{loc}: '...' must be the last macro parameter")
                                is_var = True
                            else:
                                plist.append(pt)
                        body = after[close_p + 1 :].strip(" \t")
                        self.macros[mname] = (True, is_var, plist, body)
                    else:
                        self.macros[mname] = (False, False, [], after.strip(" \t"))
                elif directive == "undef":
                    nm_m = IDENT_RE.match(rest.strip(" \t"))
                    if nm_m:
                        self.macros.pop(nm_m.group(0), None)
                elif directive == "pragma":
                    if rest.strip(" \t") == "once":
                        self.pragma_once.add(file_path.resolve())
                elif directive == "include":
                    r = rest.strip(" \t")
                    if not (len(r) >= 2 and r[0] in ('"', "<")):
                        r = self._expand(r, set(), 0, str(file_path), phys_line).strip(" \t")
                    is_sys = r.startswith("<")
                    close_ch = ">" if is_sys else '"'
                    end_q = r.find(close_ch, 1) if len(r) >= 2 and r[0] in ('"', "<") else -1
                    if end_q < 0:
                        raise PreprocessError(f"{loc}: malformed '#include' directive")
                    target = r[1:end_q]
                    resolved = self._resolve_include(file_path, target, is_sys)
                    if resolved is None:
                        raise PreprocessError(f"{loc}: cannot find included file '{target}'")
                    key = resolved.resolve()
                    if key not in self.pragma_once:
                        self._process_buffer(resolved, resolved.read_text(encoding="utf-8-sig"), depth + 1, loc, chunks)
                else:
                    raise PreprocessError(f"{loc}: unknown preprocessor directive '#{directive}'")
                li += 1
                continue

            active = True if not cond_stack else cond_stack[-1][2]
            if not active:
                in_block = _advance_comment_state(text, in_block)
                li += 1
                continue

            chunk = text
            in_block = _advance_comment_state(chunk, in_block)
            expanded = self._expand(chunk, set(), 0, str(file_path), phys_line)
            chunks.append(expanded + "\n")
            li += 1

        if cond_stack:
            raise PreprocessError(f"{cond_stack[-1][4]}: unterminated conditional directive")


def preprocess_source(
    source: str,
    *,
    filename: str = "<input>",
    include_dirs=(),
    defines=None,
    undefs=None,
) -> str:
    """NSXソースに前処理を適用して前処理済みテキストを返す。"""
    return _Preprocessor(include_dirs, defines, undefs).run(filename, source)
