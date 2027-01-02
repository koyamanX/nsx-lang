#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Synchronize GitHub Issues, Pull Requests, Epics, and Project V2 ('NSX 1.0.0').

Capabilities:
1. Close Sync: Closes open issues referenced with Closing keywords ('Closes #N',
   'Fixes #N', 'Resolves #N') by PRs merged into 'develop' or 'master', ticks
   '- [x] #N' in open parent Epic task lists, and auto-closes completed Epics
   once all sub-issues are closed and no unchecked task items remain.
2. Membership Sync: Adds missing milestone ('v1.0.0') issues and issues linked to
   active PRs or feature/fix branches onto the Project V2 board.
3. Status Sync: Updates Project V2 'Status' ('Todo', 'In Progress', 'In Review',
   'Done') from live issue/PR/branch state and rolls child progress up to Epics.
"""
from __future__ import annotations

import argparse
from collections import deque
from collections.abc import Callable
from dataclasses import dataclass, field
import json
import os
import re
import subprocess
import sys
from typing import Any


CLOSING_KEYWORD_RE = re.compile(
    r"\b(?:close[sd]?|fix(?:e[sd])?|resolve[sd]?)\s*:?\s+#(\d+)\b",
    re.IGNORECASE,
)
ASSOC_ISSUE_BODY_RE = re.compile(
    r"(?:\b(?:close[sd]?|fix(?:e[sd])?|resolve[sd]?)\s*:?\s+|関連(?:Issue)?\s*:?\s*)#(\d+)\b",
    re.IGNORECASE,
)
BRANCH_ISSUE_RE = re.compile(
    r"^(?:refs/heads/)?(?:feature|fix|chore|docs|refactor|test)/(\d+)(?:-|$)"
)
TITLE_ISSUE_RE = re.compile(r"\(#(\d+)\)")
_FENCE_OPEN_TOKEN_RE = re.compile(r"^(`{3,}[^`]*|~{3,}.*)$")
_LIST_MARKER_AT_RE = re.compile(r"^([-*+]|\d{1,9}[.)])(?=[ \t]|$)")
_THEMATIC_BREAK_RE = re.compile(
    r"^(?:-[ \t]*){3,}$|^(?:\*[ \t]*){3,}$|^(?:_[ \t]*){3,}$"
)
_ATX_HEADING_RE = re.compile(r"^#{1,6}(?:[ \t]|$)")
_SETEXT_UNDERLINE_RE = re.compile(r"^(?:=+|-+)[ \t]*$")
_TASK_BOX_PREFIX_RE = re.compile(r"^\[([ xX])\](?=[ \t]|$)")
_LEADING_ISSUE_REF_RE = re.compile(r"^#(\d+)\b")
_MD_LINE_RE = re.compile(r"[^\r\n]*(?:\r\n|\r|\n)|[^\r\n]+\Z")
_HTTP_404_STATUS_RE = re.compile(r"\bHTTP 404\b")
_HTML_TYPE1_OPENERS = ("<pre", "<script", "<style", "<textarea")
_HTML_TYPE1_CLOSERS = ("</pre>", "</script>", "</style>", "</textarea>")
_HTML_TYPE6_TAGS = frozenset(
    {
        "address", "article", "aside", "base", "basefont", "blockquote",
        "body", "caption", "center", "col", "colgroup", "dd", "details",
        "dialog", "dir", "div", "dl", "dt", "fieldset", "figcaption",
        "figure", "footer", "form", "frame", "frameset", "h1", "h2", "h3",
        "h4", "h5", "h6", "head", "header", "hr", "html", "iframe", "legend",
        "li", "link", "main", "menu", "menuitem", "nav", "noframes", "ol",
        "optgroup", "option", "p", "param", "search", "section", "summary",
        "table", "tbody", "td", "tfoot", "th", "thead", "title", "tr",
        "track", "ul",
    }
)

REQUIRED_STATUSES = ("Todo", "In Progress", "In Review", "Done")
ACTIVE_BASE_BRANCHES = frozenset({"develop", "master"})
IN_PROGRESS_LABELS = frozenset({"in-progress", "in progress", "status: in-progress", "wip"})


@dataclass
class IssueRecord:
    number: int
    node_id: str
    state: str  # "open" | "closed"
    title: str
    body: str
    milestone: str | None
    labels: set[str] = field(default_factory=set)
    sub_issues: list[int] = field(default_factory=list)


@dataclass
class PullRequestRecord:
    number: int
    node_id: str
    state: str  # "open" | "closed"
    is_draft: bool
    merged: bool
    base_ref: str
    head_ref: str
    title: str
    body: str
    closing_issues: set[int] = field(default_factory=set)
    linked_issues: set[int] = field(default_factory=set)


@dataclass
class ProjectBoardItem:
    item_id: str
    content_type: str  # "Issue" | "PullRequest" | "DraftIssue"
    number: int | None
    content_node_id: str | None
    status: str | None


@dataclass
class ProjectMeta:
    project_id: str
    title: str
    status_field_id: str
    status_options: dict[str, str]
    items: list[ProjectBoardItem]


def run_gh(args: list[str], input_text: str | None = None) -> str:
    proc = subprocess.run(
        ["gh", *args],
        input=input_text,
        capture_output=True,
        text=True,
        check=False,
    )
    if proc.returncode != 0:
        raise RuntimeError(
            f"gh {' '.join(args[:4])} failed (exit {proc.returncode}): {proc.stderr.strip()}"
        )
    return proc.stdout


def run_gh_graphql(query: str, variables: dict[str, Any]) -> dict[str, Any]:
    cmd = ["api", "graphql", "-f", f"query={query}"]
    for key, val in variables.items():
        if isinstance(val, int):
            cmd.extend(["-F", f"{key}={val}"])
        elif val is not None:
            cmd.extend(["-f", f"{key}={val}"])
    payload = json.loads(run_gh(cmd))
    if payload.get("errors"):
        raise RuntimeError(f"GraphQL errors: {json.dumps(payload['errors'])}")
    data = payload.get("data")
    if not isinstance(data, dict):
        raise RuntimeError("GraphQL response missing data object")
    return data


def run_gh_rest_paginated(endpoint: str) -> list[dict[str, Any]]:
    raw = run_gh(["api", "--paginate", endpoint])
    decoder = json.JSONDecoder()
    idx = 0
    length = len(raw)
    results: list[dict[str, Any]] = []
    while idx < length:
        while idx < length and raw[idx].isspace():
            idx += 1
        if idx >= length:
            break
        page, idx = decoder.raw_decode(raw, idx)
        if isinstance(page, list):
            for entry in page:
                if isinstance(entry, dict):
                    results.append(entry)
        elif isinstance(page, dict):
            results.append(page)
    return results


def _measure_indent(
    raw: str, start_idx: int = 0, start_col: int = 0
) -> tuple[int, int]:
    idx = start_idx
    col = start_col
    length = len(raw)
    while idx < length:
        ch = raw[idx]
        if ch == " ":
            col += 1
        elif ch == "\t":
            col += 4 - (col % 4)
        else:
            break
        idx += 1
    return idx, col


def _is_closing_fence_token(text: str, fence_char: str, min_len: int) -> bool:
    run = len(text) - len(text.lstrip(fence_char))
    return run >= min_len and text[run:].strip(" \t") == ""


def _step_blockquote_marker(
    raw: str, idx: int, col: int
) -> tuple[int, int, int]:
    after_idx = idx + 1
    after_col = col + 1
    if after_idx < len(raw) and raw[after_idx] == " ":
        base_col = after_col + 1
        next_idx, next_col = _measure_indent(raw, after_idx + 1, base_col)
        return next_idx, next_col, base_col
    if after_idx < len(raw) and raw[after_idx] == "\t":
        base_col = after_col + 1
        tab_col = after_col + (4 - (after_col % 4))
        next_idx, next_col = _measure_indent(raw, after_idx + 1, tab_col)
        return next_idx, next_col, base_col
    next_idx, next_col = _measure_indent(raw, after_idx, after_col)
    return next_idx, next_col, after_col


def _is_html_type1_start(tail: str) -> bool:
    low = tail.lower()
    for prefix in _HTML_TYPE1_OPENERS:
        if low.startswith(prefix):
            end_pos = len(prefix)
            if end_pos == len(low) or low[end_pos] in (" ", "\t", ">"):
                return True
    return False


def _has_html_type1_end(text: str) -> bool:
    low = text.lower()
    return any(closer in low for closer in _HTML_TYPE1_CLOSERS)


def _is_html_type4_start(tail: str) -> bool:
    return (
        len(tail) >= 3
        and tail.startswith("<!")
        and tail[2].isascii()
        and tail[2].isalpha()
    )


def _is_html_type6_start(tail: str) -> bool:
    if not tail.startswith("<"):
        return False
    pos = 2 if tail.startswith("</") else 1
    start = pos
    while pos < len(tail) and tail[pos].isascii() and tail[pos].isalnum():
        pos += 1
    if pos == start or tail[start:pos].lower() not in _HTML_TYPE6_TAGS:
        return False
    if pos == len(tail) or tail[pos] in (" ", "\t", ">"):
        return True
    return tail.startswith("/>", pos)


def _scan_html_tag_name(s: str, pos: int) -> int:
    if pos >= len(s) or not (s[pos].isascii() and s[pos].isalpha()):
        return -1
    pos += 1
    while pos < len(s) and (
        (s[pos].isascii() and s[pos].isalnum()) or s[pos] == "-"
    ):
        pos += 1
    return pos


def _scan_html_attr_value(s: str, pos: int) -> int:
    if pos >= len(s):
        return -1
    if s[pos] in ("'", '"'):
        end_q = s.find(s[pos], pos + 1)
        return end_q + 1 if end_q != -1 else -1
    start = pos
    while pos < len(s) and s[pos] not in " \t\"'=<>`":
        pos += 1
    return pos if pos > start else -1


def _is_attr_name_start(ch: str) -> bool:
    return (ch.isascii() and ch.isalpha()) or ch in "_:"


def _is_attr_name_cont(ch: str) -> bool:
    return (ch.isascii() and ch.isalnum()) or ch in "_.:-"


def _scan_single_html_attr(body: str, pos: int) -> int:
    if not _is_attr_name_start(body[pos]):
        return -1
    pos += 1
    while pos < len(body) and _is_attr_name_cont(body[pos]):
        pos += 1
    ws_eq = pos
    while pos < len(body) and body[pos] in (" ", "\t"):
        pos += 1
    if pos < len(body) and body[pos] == "=":
        pos += 1
        while pos < len(body) and body[pos] in (" ", "\t"):
            pos += 1
        return _scan_html_attr_value(body, pos)
    return ws_eq


def _scan_html_open_tag_tail(s: str, pos: int) -> bool:
    body = s[:-1]  # strip trailing '>'
    end_limit = len(body)
    while pos < end_limit:
        ws_start = pos
        while pos < end_limit and body[pos] in (" ", "\t"):
            pos += 1
        if pos == end_limit:
            return True
        if pos == end_limit - 1 and body[pos] == "/":
            return True
        if pos == ws_start:
            return False
        pos = _scan_single_html_attr(body, pos)
        if pos == -1:
            return False
    return True


def _is_html_type7_start(tail: str) -> bool:
    s = tail.rstrip(" \t")
    if len(s) < 3 or s[0] != "<" or s[-1] != ">":
        return False
    if s.startswith("</"):
        end_name = _scan_html_tag_name(s, 2)
        return end_name != -1 and s[end_name:-1].strip(" \t") == ""
    end_name = _scan_html_tag_name(s, 1)
    if end_name == -1:
        return False
    if end_name == len(s) - 2 and s[end_name] == "/":
        return True
    return _scan_html_open_tag_tail(s, end_name)


_HTML_BLOCK_DETECTORS: tuple[
    tuple[Callable[[str], bool], Callable[[str], bool] | None, bool], ...
] = (
    (_is_html_type1_start, _has_html_type1_end, True),
    (lambda s: s.startswith("<!--"), lambda s: "-->" in s, True),
    (lambda s: s.startswith("<?"), lambda s: "?>" in s, True),
    (_is_html_type4_start, lambda s: ">" in s, True),
    (lambda s: s.startswith("<![CDATA["), lambda s: "]]>" in s, True),
    (_is_html_type6_start, None, True),
    (_is_html_type7_start, None, False),
)


@dataclass
class _TaskCheckbox:
    start: int
    end: int
    checked: bool
    issue_number: int | None


@dataclass
class _MdBlock:
    kind: str  # "doc" | "blockquote" | "list_item" | "fence" | "indented_code" | "html" | "paragraph"
    offset: int = 0
    marker_type: str = ""
    empty_first_line: bool = False
    can_start_task: bool = False
    fence_char: str = ""
    fence_len: int = 0
    html_end_pred: Callable[[str], bool] | None = None
    pending_task: _TaskCheckbox | None = None
    task_record: _TaskCheckbox | None = None


@dataclass
class _LineCursor:
    idx: int
    col: int
    base_col: int
    container_depth: int
    tip_is_paragraph: bool
    unmatched_closed: bool = False


@dataclass
class _MdScanResult:
    segments: list[tuple[bool, str]]
    tasks: list[_TaskCheckbox]


class _MarkdownScanner:
    def __init__(self) -> None:
        self.blocks: list[_MdBlock] = [_MdBlock("doc")]
        self.segments: list[tuple[bool, str]] = []
        self.tasks: list[_TaskCheckbox] = []
        self.buf: list[str] = []
        self.buf_fenced: bool = False

    def flush(self) -> None:
        if self.buf:
            self.segments.append((self.buf_fenced, "".join(self.buf)))
            self.buf = []

    def append_line(self, line: str, *, is_fenced: bool) -> None:
        if self.buf and self.buf_fenced != is_fenced:
            self.flush()
        self.buf_fenced = is_fenced
        self.buf.append(line)

    @staticmethod
    def _matches_leaf_continuation(
        blk: _MdBlock, raw: str, idx: int, col: int, base_col: int
    ) -> bool:
        if blk.kind == "fence":
            return True
        if blk.kind == "indented_code":
            return idx == len(raw) or col - base_col >= 4
        if blk.kind == "html":
            return blk.html_end_pred is not None or idx < len(raw)
        return False

    def _match_open_blocks(self, raw: str) -> tuple[int, int, int, int]:
        idx, col = _measure_indent(raw)
        base_col = 0
        matched = 0
        for depth in range(1, len(self.blocks)):
            blk = self.blocks[depth]
            if blk.kind == "blockquote":
                if idx >= len(raw) or col - base_col > 3 or raw[idx] != ">":
                    break
                idx, col, base_col = _step_blockquote_marker(raw, idx, col)
                matched = depth
            elif blk.kind == "list_item":
                if idx == len(raw):
                    if blk.empty_first_line:
                        break
                    base_col = blk.offset
                    col = max(col, base_col)
                    matched = depth
                elif col >= blk.offset:
                    blk.empty_first_line = False
                    base_col = blk.offset
                    matched = depth
                else:
                    break
            else:
                if self._matches_leaf_continuation(blk, raw, idx, col, base_col):
                    matched = depth
                break
        return matched, idx, col, base_col

    def _handle_matched_code_leaf(
        self, line: str, raw: str, matched: int, idx: int, col: int
    ) -> bool:
        blk = self.blocks[matched]
        if blk.kind == "fence":
            self.append_line(line, is_fenced=True)
            if (
                idx < len(raw)
                and col - blk.offset <= 3
                and _is_closing_fence_token(
                    raw[idx:], blk.fence_char, blk.fence_len
                )
            ):
                self.blocks.pop()
                self.flush()
            return True
        if blk.kind == "indented_code":
            self.append_line(line, is_fenced=False)
            return True
        if blk.kind == "html":
            self.append_line(line, is_fenced=False)
            if blk.html_end_pred is not None and blk.html_end_pred(raw[idx:]):
                self.blocks.pop()
                self.flush()
            return True
        return False

    def _close_unmatched(self, cur: _LineCursor) -> None:
        if not cur.unmatched_closed:
            del self.blocks[cur.container_depth + 1 :]
            cur.unmatched_closed = True
            cur.tip_is_paragraph = False

    def _disable_container_task(self, depth: int) -> None:
        if self.blocks[depth].kind == "list_item":
            self.blocks[depth].can_start_task = False

    def _try_enter_list_item(self, raw: str, cur: _LineCursor) -> bool:
        match = _LIST_MARKER_AT_RE.match(raw[cur.idx :])
        if match is None:
            return False
        marker_str = match.group(1)
        marker_type = marker_str[-1]
        is_ordered = marker_type in (".", ")")
        after_idx = cur.idx + len(marker_str)
        after_col = cur.col + len(marker_str)
        next_idx, next_col = _measure_indent(raw, after_idx, after_col)
        is_empty = next_idx == len(raw)

        has_sibling_list = (
            not cur.unmatched_closed
            and cur.container_depth + 1 < len(self.blocks)
            and self.blocks[cur.container_depth + 1].kind == "list_item"
            and self.blocks[cur.container_depth + 1].marker_type == marker_type
        )
        if not has_sibling_list and cur.tip_is_paragraph:
            if is_empty or (is_ordered and int(marker_str[:-1]) != 1):
                return False

        self._close_unmatched(cur)
        self._disable_container_task(cur.container_depth)
        if is_empty:
            item_offset = after_col + 1
            next_col = item_offset
        else:
            ws_cols = next_col - after_col
            item_offset = after_col + (ws_cols if ws_cols <= 4 else 1)

        self.blocks.append(
            _MdBlock(
                "list_item",
                offset=item_offset,
                marker_type=marker_type,
                empty_first_line=is_empty,
                can_start_task=True,
            )
        )
        cur.idx = next_idx
        cur.col = next_col
        cur.base_col = item_offset
        cur.container_depth = len(self.blocks) - 1
        return True

    def _try_open_html_block(
        self, line: str, tail: str, cur: _LineCursor
    ) -> bool:
        for start_pred, end_pred, can_interrupt in _HTML_BLOCK_DETECTORS:
            if cur.tip_is_paragraph and not can_interrupt:
                continue
            if not start_pred(tail):
                continue
            self._close_unmatched(cur)
            self._disable_container_task(cur.container_depth)
            self.flush()
            self.append_line(line, is_fenced=False)
            if end_pred is not None and end_pred(tail):
                self.flush()
            else:
                self.blocks.append(_MdBlock("html", html_end_pred=end_pred))
            return True
        return False

    def _try_consume_leaf_opener(
        self, line: str, raw: str, cur: _LineCursor
    ) -> bool:
        tail = raw[cur.idx :]
        if (
            not cur.unmatched_closed
            and cur.container_depth == len(self.blocks) - 2
            and self.blocks[-1].kind == "paragraph"
            and _SETEXT_UNDERLINE_RE.match(tail) is not None
        ):
            popped = self.blocks.pop()
            if popped.task_record is not None:
                self.tasks.remove(popped.task_record)
            self.append_line(line, is_fenced=False)
            self.flush()
            return True
        if (
            _THEMATIC_BREAK_RE.match(tail) is not None
            or _ATX_HEADING_RE.match(tail) is not None
        ):
            self._close_unmatched(cur)
            self._disable_container_task(cur.container_depth)
            self.flush()
            self.append_line(line, is_fenced=False)
            self.flush()
            return True
        if self._try_open_html_block(line, tail, cur):
            return True
        if _FENCE_OPEN_TOKEN_RE.match(tail) is not None:
            self._close_unmatched(cur)
            self._disable_container_task(cur.container_depth)
            fch = tail[0]
            flen = len(tail) - len(tail.lstrip(fch))
            self.blocks.append(
                _MdBlock("fence", offset=cur.base_col, fence_char=fch, fence_len=flen)
            )
            self.append_line(line, is_fenced=True)
            return True
        return False

    def _record_paragraph_task(
        self, raw: str, idx: int, line_start: int
    ) -> tuple[_TaskCheckbox | None, _TaskCheckbox | None]:
        parent = self.blocks[-1]
        if parent.kind != "list_item" or not parent.can_start_task:
            return None, None
        parent.can_start_task = False
        tail = raw[idx:]
        match = _TASK_BOX_PREFIX_RE.match(tail)
        if match is None:
            return None, None
        box_start = line_start + idx
        rest = tail[3:].lstrip(" \t")
        iss_num: int | None = None
        awaiting_wrapped_ref = False
        if rest == "":
            awaiting_wrapped_ref = True
        else:
            ref_match = _LEADING_ISSUE_REF_RE.match(rest)
            if ref_match is not None:
                iss_num = int(ref_match.group(1))
        task = _TaskCheckbox(
            start=box_start,
            end=box_start + 3,
            checked=(match.group(1) != " "),
            issue_number=iss_num,
        )
        self.tasks.append(task)
        return task, (task if awaiting_wrapped_ref else None)

    def _resolve_pending_paragraph_task(self, cont_tail: str) -> None:
        tip = self.blocks[-1]
        if tip.kind != "paragraph" or tip.pending_task is None:
            return
        ref_match = _LEADING_ISSUE_REF_RE.match(cont_tail)
        if ref_match is not None:
            tip.pending_task.issue_number = int(ref_match.group(1))
        tip.pending_task = None

    def _open_new_blocks(
        self, line: str, raw: str, line_start: int, cur: _LineCursor
    ) -> None:
        while cur.idx < len(raw):
            rel = cur.col - cur.base_col
            if rel <= 3 and raw[cur.idx] == ">":
                self._close_unmatched(cur)
                self._disable_container_task(cur.container_depth)
                cur.idx, cur.col, cur.base_col = _step_blockquote_marker(
                    raw, cur.idx, cur.col
                )
                self.blocks.append(_MdBlock("blockquote"))
                cur.container_depth = len(self.blocks) - 1
                continue
            if rel <= 3:
                if self._try_consume_leaf_opener(line, raw, cur):
                    return
                if self._try_enter_list_item(raw, cur):
                    continue
            elif not cur.tip_is_paragraph:
                self._close_unmatched(cur)
                self._disable_container_task(cur.container_depth)
                self.flush()
                self.blocks.append(_MdBlock("indented_code"))
                self.append_line(line, is_fenced=False)
                return
            break

        if cur.idx == len(raw):
            self._close_unmatched(cur)
            self.flush()
            self.append_line(line, is_fenced=False)
            self.flush()
            return
        if cur.tip_is_paragraph:
            self._resolve_pending_paragraph_task(raw[cur.idx :])
        else:
            self._close_unmatched(cur)
            self.flush()
            task_rec, pending = self._record_paragraph_task(
                raw, cur.idx, line_start
            )
            self.blocks.append(
                _MdBlock(
                    "paragraph",
                    pending_task=pending,
                    task_record=task_rec,
                )
            )
        self.append_line(line, is_fenced=False)

    def feed_line(self, line: str, line_start: int) -> None:
        raw = line.rstrip("\r\n")
        matched, idx, col, base_col = self._match_open_blocks(raw)
        if self._handle_matched_code_leaf(line, raw, matched, idx, col):
            return
        if idx == len(raw):
            del self.blocks[matched + 1 :]
            self.flush()
            self.append_line(line, is_fenced=False)
            self.flush()
            return
        cur = _LineCursor(
            idx=idx,
            col=col,
            base_col=base_col,
            container_depth=matched,
            tip_is_paragraph=(self.blocks[-1].kind == "paragraph"),
        )
        self._open_new_blocks(line, raw, line_start, cur)


def _scan_markdown(markdown_text: str) -> _MdScanResult:
    scanner = _MarkdownScanner()
    for match in _MD_LINE_RE.finditer(markdown_text):
        scanner.feed_line(match.group(0), match.start())
    scanner.flush()
    return _MdScanResult(segments=scanner.segments, tasks=scanner.tasks)


def strip_fenced_code_blocks(markdown_text: str) -> str:
    return "".join(
        chunk
        for is_fenced, chunk in _scan_markdown(markdown_text).segments
        if not is_fenced
    )


def _find_backtick_runs(text: str) -> list[tuple[int, int, int]]:
    runs: list[tuple[int, int, int]] = []
    idx = 0
    length = len(text)
    while idx < length:
        if text[idx] != "`":
            idx += 1
            continue
        start = idx
        while idx < length and text[idx] == "`":
            idx += 1
        runs.append((start, idx, idx - start))
    return runs


def _strip_triple_backtick_code_spans(text: str) -> str:
    runs = _find_backtick_runs(text)
    if len(runs) < 2:
        return text
    by_len: dict[int, deque[int]] = {}
    for idx, (_, _, run_len) in enumerate(runs):
        if run_len >= 3:
            by_len.setdefault(run_len, deque()).append(idx)
    if not by_len:
        return text
    out: list[str] = []
    cursor = 0
    r_idx = 0
    while r_idx < len(runs):
        start_i, _, len_i = runs[r_idx]
        if len_i < 3:
            r_idx += 1
            continue
        queue = by_len[len_i]
        while queue and queue[0] <= r_idx:
            queue.popleft()
        if not queue:
            r_idx += 1
            continue
        match_j = queue.popleft()
        out.append(text[cursor:start_i])
        out.append("\x00")
        cursor = runs[match_j][1]
        r_idx = match_j + 1
    if not out:
        return text
    out.append(text[cursor:])
    return "".join(out)


def extract_pr_issue_links(
    head_ref: str, title: str, body: str
) -> tuple[set[int], set[int]]:
    clean_body = "".join(
        _strip_triple_backtick_code_spans(chunk)
        for is_fenced, chunk in _scan_markdown(body).segments
        if not is_fenced
    )
    closing = {int(m.group(1)) for m in CLOSING_KEYWORD_RE.finditer(clean_body)}
    linked = set(closing)
    branch_match = BRANCH_ISSUE_RE.match(head_ref)
    if branch_match is not None:
        linked.add(int(branch_match.group(1)))
    linked.update(int(m.group(1)) for m in TITLE_ISSUE_RE.finditer(title))
    if not linked:
        linked.update(int(m.group(1)) for m in ASSOC_ISSUE_BODY_RE.finditer(clean_body))
    return closing, linked


def _extract_sub_issue_numbers(epic_num: int, body: str) -> list[int]:
    sub_nums: list[int] = []
    seen_subs: set[int] = set()
    for task in _scan_markdown(body).tasks:
        child_num = task.issue_number
        if (
            child_num is not None
            and child_num != epic_num
            and child_num not in seen_subs
        ):
            seen_subs.add(child_num)
            sub_nums.append(child_num)
    return sub_nums


def _parse_issue_record(obj: dict[str, Any]) -> IssueRecord:
    num = int(obj["number"])
    body = obj.get("body") or ""
    ms_obj = obj.get("milestone")
    ms_title = ms_obj.get("title") if isinstance(ms_obj, dict) else None
    labels = {
        str(lbl.get("name", "")).strip().casefold()
        for lbl in (obj.get("labels") or [])
        if isinstance(lbl, dict) and lbl.get("name")
    }
    return IssueRecord(
        number=num,
        node_id=str(obj.get("node_id") or ""),
        state=str(obj.get("state") or "open").lower(),
        title=str(obj.get("title") or ""),
        body=body,
        milestone=ms_title,
        labels=labels,
        sub_issues=_extract_sub_issue_numbers(num, body),
    )


def fetch_repository_issues(repo: str) -> dict[int, IssueRecord]:
    raw_items = run_gh_rest_paginated(f"repos/{repo}/issues?state=all&per_page=100")
    issues: dict[int, IssueRecord] = {}
    for obj in raw_items:
        if "pull_request" in obj:
            continue
        rec = _parse_issue_record(obj)
        issues[rec.number] = rec
    return issues


def fetch_repository_prs(repo: str) -> dict[int, PullRequestRecord]:
    raw_prs = run_gh_rest_paginated(f"repos/{repo}/pulls?state=all&per_page=100")
    prs: dict[int, PullRequestRecord] = {}
    for obj in raw_prs:
        num = int(obj["number"])
        head_ref = str((obj.get("head") or {}).get("ref") or "")
        base_ref = str((obj.get("base") or {}).get("ref") or "")
        title = str(obj.get("title") or "")
        body = str(obj.get("body") or "")
        closing, linked = extract_pr_issue_links(head_ref, title, body)
        prs[num] = PullRequestRecord(
            number=num,
            node_id=str(obj["node_id"]),
            state=str(obj["state"]).lower(),
            is_draft=bool(obj.get("draft", False)),
            merged=obj.get("merged_at") is not None,
            base_ref=base_ref,
            head_ref=head_ref,
            title=title,
            body=body,
            closing_issues=closing,
            linked_issues=linked,
        )
    return prs


def fetch_active_branch_issues(repo: str) -> set[int]:
    refs = run_gh_rest_paginated(f"repos/{repo}/git/matching-refs/heads/")
    active: set[int] = set()
    for ref_obj in refs:
        ref_name = str(ref_obj.get("ref") or "")
        m = BRANCH_ISSUE_RE.match(ref_name)
        if m is not None:
            active.add(int(m.group(1)))
    return active


_PROJECT_META_QUERY_TMPL = """
query($owner: String!, $number: Int!) {{
  {owner_kind}(login: $owner) {{
    projectV2(number: $number) {{
      id
      title
      fields(first: 50) {{
        nodes {{
          ... on ProjectV2SingleSelectField {{
            id
            name
            options {{
              id
              name
            }}
          }}
        }}
      }}
    }}
  }}
}}
"""

_PROJECT_ITEMS_QUERY_TMPL = """
query($owner: String!, $number: Int!, $cursor: String) {{
  {owner_kind}(login: $owner) {{
    projectV2(number: $number) {{
      items(first: 100, after: $cursor) {{
        pageInfo {{
          hasNextPage
          endCursor
        }}
        nodes {{
          id
          fieldValueByName(name: "Status") {{
            ... on ProjectV2ItemFieldSingleSelectValue {{
              name
            }}
          }}
          content {{
            __typename
            ... on Issue {{
              id
              number
            }}
            ... on PullRequest {{
              id
              number
            }}
          }}
        }}
      }}
    }}
  }}
}}
"""


def _resolve_project_owner_kind(owner: str, number: int) -> tuple[str, dict[str, Any]]:
    last_err: Exception | None = None
    for kind in ("user", "organization"):
        try:
            data = run_gh_graphql(
                _PROJECT_META_QUERY_TMPL.format(owner_kind=kind),
                {"owner": owner, "number": number},
            )
            holder = data.get(kind)
            proj = holder.get("projectV2") if isinstance(holder, dict) else None
            if isinstance(proj, dict) and proj.get("id"):
                return kind, proj
        except RuntimeError as err:
            last_err = err
    raise RuntimeError(
        f"Could not locate ProjectV2 #{number} under '{owner}'"
        + (f": {last_err}" if last_err else "")
    )


def _extract_status_field(proj: dict[str, Any]) -> tuple[str, dict[str, str]]:
    for f_node in (proj.get("fields") or {}).get("nodes") or []:
        if not isinstance(f_node, dict) or f_node.get("name") != "Status":
            continue
        field_id = str(f_node.get("id") or "")
        options = {
            str(opt["name"]): str(opt["id"])
            for opt in (f_node.get("options") or [])
            if isinstance(opt, dict) and opt.get("name") and opt.get("id")
        }
        return field_id, options
    return "", {}


def _parse_project_item_node(node: dict[str, Any]) -> ProjectBoardItem:
    content = node.get("content") or {}
    fv = node.get("fieldValueByName") or {}
    cur_status = str(fv["name"]) if isinstance(fv, dict) and fv.get("name") else None
    return ProjectBoardItem(
        item_id=str(node["id"]),
        content_type=str(content.get("__typename") or "DraftIssue"),
        number=int(content["number"]) if "number" in content else None,
        content_node_id=str(content["id"]) if "id" in content else None,
        status=cur_status,
    )


def fetch_project_board(owner: str, number: int) -> ProjectMeta:
    owner_kind, proj = _resolve_project_owner_kind(owner, number)
    project_id = str(proj["id"])
    title = str(proj.get("title") or "")
    status_field_id, status_options = _extract_status_field(proj)

    missing_opts = [name for name in REQUIRED_STATUSES if name not in status_options]
    if not status_field_id or missing_opts:
        raise RuntimeError(
            f"Project '{title}' (#{number}) is missing required Status options: {missing_opts}"
        )

    items: list[ProjectBoardItem] = []
    cursor: str | None = None
    items_query = _PROJECT_ITEMS_QUERY_TMPL.format(owner_kind=owner_kind)
    while True:
        data = run_gh_graphql(
            items_query, {"owner": owner, "number": number, "cursor": cursor}
        )
        conn = data[owner_kind]["projectV2"]["items"]
        items.extend(
            _parse_project_item_node(n)
            for n in (conn.get("nodes") or [])
            if isinstance(n, dict)
        )
        page_info = conn.get("pageInfo") or {}
        if not page_info.get("hasNextPage"):
            break
        cursor = str(page_info["endCursor"])

    return ProjectMeta(
        project_id=project_id,
        title=title,
        status_field_id=status_field_id,
        status_options=status_options,
        items=items,
    )


def _close_merged_pr_issues(
    repo: str,
    issues: dict[int, IssueRecord],
    prs: dict[int, PullRequestRecord],
    dry_run: bool,
) -> int:
    merged_closing_prs: dict[int, list[int]] = {}
    for pr in sorted(prs.values(), key=lambda p: p.number):
        if not pr.merged or pr.base_ref not in ACTIVE_BASE_BRANCHES:
            continue
        for iss_num in sorted(pr.closing_issues):
            merged_closing_prs.setdefault(iss_num, []).append(pr.number)

    closed_count = 0
    for iss_num, pr_nums in sorted(merged_closing_prs.items()):
        iss = issues.get(iss_num)
        if iss is None or iss.state == "closed":
            continue
        pr_list_str = ", ".join(f"#{n}" for n in pr_nums)
        print(f"[close-sync] Closing issue #{iss_num} (merged via PR {pr_list_str})")
        if not dry_run:
            run_gh(
                [
                    "api",
                    "-X",
                    "PATCH",
                    f"repos/{repo}/issues/{iss_num}",
                    "-f",
                    "state=closed",
                    "-f",
                    "state_reason=completed",
                ]
            )
        iss.state = "closed"
        closed_count += 1
    return closed_count


def _tick_closed_epic_children(
    repo: str,
    epic: IssueRecord,
    issues: dict[int, IssueRecord],
    dry_run: bool,
) -> bool:
    closed_children = {
        child_num
        for child_num in epic.sub_issues
        if (child := issues.get(child_num)) is not None and child.state == "closed"
    }
    if not closed_children:
        return False

    spans: list[tuple[int, int]] = []
    ticked_set: set[int] = set()
    for task in _scan_markdown(epic.body).tasks:
        if not task.checked and task.issue_number in closed_children:
            spans.append((task.start, task.end))
            ticked_set.add(task.issue_number)
    if not spans:
        return False

    parts: list[str] = []
    cursor = 0
    for start, end in spans:
        parts.append(epic.body[cursor:start])
        parts.append("[x]")
        cursor = end
    parts.append(epic.body[cursor:])
    new_body = "".join(parts)
    if new_body == epic.body:
        return False

    ticked_children = [c for c in epic.sub_issues if c in ticked_set]
    kids = ", ".join(f"#{n}" for n in ticked_children)
    print(f"[epic-sync] Checking off {kids} in Epic #{epic.number}")
    if not dry_run:
        run_gh(
            [
                "api",
                "-X",
                "PATCH",
                f"repos/{repo}/issues/{epic.number}",
                "--input",
                "-",
            ],
            input_text=json.dumps({"body": new_body}),
        )
    epic.body = new_body
    return True


def _is_epic_completed(epic: IssueRecord, issues: dict[int, IssueRecord]) -> bool:
    if not epic.sub_issues:
        return False
    all_children_closed = all(
        child_num in issues and issues[child_num].state == "closed"
        for child_num in epic.sub_issues
    )
    if not all_children_closed:
        return False
    return all(task.checked for task in _scan_markdown(epic.body).tasks)


def _refresh_issue_from_api(
    repo: str, issue_num: int, issues: dict[int, IssueRecord]
) -> IssueRecord | None:
    try:
        raw = run_gh(["api", f"repos/{repo}/issues/{issue_num}"])
    except RuntimeError as err:
        msg = str(err)
        stderr_part = msg.split("): ", 1)[1] if "): " in msg else msg
        if _HTTP_404_STATUS_RE.search(stderr_part) is not None:
            issues.pop(issue_num, None)
            return None
        raise
    obj = json.loads(raw)
    if not isinstance(obj, dict) or "pull_request" in obj:
        issues.pop(issue_num, None)
        return None
    rec = _parse_issue_record(obj)
    existing = issues.get(issue_num)
    if existing is not None:
        existing.node_id = rec.node_id or existing.node_id
        existing.state = rec.state
        existing.title = rec.title
        existing.body = rec.body
        existing.milestone = rec.milestone
        existing.labels = rec.labels
        existing.sub_issues = rec.sub_issues
        return existing
    issues[issue_num] = rec
    return rec


def _refresh_epic_and_children(
    repo: str, epic_num: int, issues: dict[int, IssueRecord]
) -> IssueRecord | None:
    refreshed = _refresh_issue_from_api(repo, epic_num, issues)
    if refreshed is None or refreshed.state != "open" or not refreshed.sub_issues:
        return refreshed
    for child_num in refreshed.sub_issues:
        _refresh_issue_from_api(repo, child_num, issues)
    return refreshed


def sync_merged_pr_closures_and_epic_checklists(
    repo: str,
    issues: dict[int, IssueRecord],
    prs: dict[int, PullRequestRecord],
    dry_run: bool,
) -> tuple[int, int]:
    closed_count = _close_merged_pr_issues(repo, issues, prs, dry_run)
    updated_epics: set[int] = set()

    closed_in_pass = True
    while closed_in_pass:
        closed_in_pass = False
        candidate_nums = [
            iss.number
            for iss in sorted(issues.values(), key=lambda i: i.number)
            if iss.state == "open" and iss.sub_issues
        ]
        for epic_num in candidate_nums:
            epic = (
                issues.get(epic_num)
                if dry_run
                else _refresh_epic_and_children(repo, epic_num, issues)
            )
            if epic is None or epic.state != "open" or not epic.sub_issues:
                continue
            if _tick_closed_epic_children(repo, epic, issues, dry_run):
                updated_epics.add(epic.number)
            if _is_epic_completed(epic, issues):
                print(
                    f"[epic-sync] Closing completed Epic #{epic.number} "
                    "(all sub-issues closed)"
                )
                if not dry_run:
                    run_gh(
                        [
                            "api",
                            "-X",
                            "PATCH",
                            f"repos/{repo}/issues/{epic.number}",
                            "-f",
                            "state=closed",
                            "-f",
                            "state_reason=completed",
                        ]
                    )
                epic.state = "closed"
                closed_count += 1
                closed_in_pass = True

    return closed_count, len(updated_epics)


def add_item_to_project(project_id: str, content_node_id: str) -> str:
    mutation = """
    mutation($projectId: ID!, $contentId: ID!) {
      addProjectV2ItemById(input: {projectId: $projectId, contentId: $contentId}) {
        item {
          id
        }
      }
    }
    """
    data = run_gh_graphql(
        mutation, {"projectId": project_id, "contentId": content_node_id}
    )
    return str(data["addProjectV2ItemById"]["item"]["id"])


def update_project_item_status(
    project_id: str, item_id: str, field_id: str, option_id: str
) -> None:
    mutation = """
    mutation($projectId: ID!, $itemId: ID!, $fieldId: ID!, $optionId: String!) {
      updateProjectV2ItemFieldValue(
        input: {
          projectId: $projectId
          itemId: $itemId
          fieldId: $fieldId
          value: { singleSelectOptionId: $optionId }
        }
      ) {
        projectV2Item {
          id
        }
      }
    }
    """
    run_gh_graphql(
        mutation,
        {
            "projectId": project_id,
            "itemId": item_id,
            "fieldId": field_id,
            "optionId": option_id,
        },
    )


def _should_enroll_issue(
    iss: IssueRecord,
    milestone_title: str,
    open_pr_linked_issues: set[int],
    active_branch_issues: set[int],
) -> bool:
    if milestone_title and iss.milestone == milestone_title:
        return True
    if iss.number in open_pr_linked_issues:
        return True
    return iss.state == "open" and iss.number in active_branch_issues


def ensure_board_membership(
    board: ProjectMeta,
    issues: dict[int, IssueRecord],
    prs: dict[int, PullRequestRecord],
    active_branch_issues: set[int],
    milestone_title: str,
    dry_run: bool,
) -> int:
    on_board_issues = {
        it.number for it in board.items if it.content_type == "Issue" and it.number is not None
    }
    open_pr_linked_issues: set[int] = set()
    for pr in prs.values():
        if pr.state == "open" and pr.base_ref in ACTIVE_BASE_BRANCHES:
            open_pr_linked_issues.update(pr.linked_issues)

    candidates = [
        iss
        for iss in sorted(issues.values(), key=lambda i: i.number)
        if iss.number not in on_board_issues
        and _should_enroll_issue(
            iss, milestone_title, open_pr_linked_issues, active_branch_issues
        )
    ]

    added = 0
    for iss in candidates:
        print(f"[board-add] Adding issue #{iss.number} ('{iss.title[:55]}') to '{board.title}'")
        item_id = (
            f"DRY_RUN_ITEM_{iss.number}"
            if dry_run
            else add_item_to_project(board.project_id, iss.node_id)
        )
        board.items.append(
            ProjectBoardItem(
                item_id=item_id,
                content_type="Issue",
                number=iss.number,
                content_node_id=iss.node_id,
                status=None,
            )
        )
        added += 1
    return added


def _index_open_prs_by_issue(
    issues: dict[int, IssueRecord], prs: dict[int, PullRequestRecord]
) -> tuple[dict[int, list[int]], dict[int, list[int]]]:
    ready_by_issue: dict[int, list[int]] = {}
    draft_by_issue: dict[int, list[int]] = {}
    for pr in prs.values():
        if pr.state != "open" or pr.base_ref not in ACTIVE_BASE_BRANCHES:
            continue
        target_map = draft_by_issue if pr.is_draft else ready_by_issue
        for iss_num in pr.linked_issues:
            iss_obj = issues.get(iss_num)
            if iss_obj is not None and iss_obj.sub_issues and iss_num not in pr.closing_issues:
                continue
            target_map.setdefault(iss_num, []).append(pr.number)
    return ready_by_issue, draft_by_issue


def _rollup_open_epic_progress(
    issues: dict[int, IssueRecord], desired: dict[int, str]
) -> None:
    active_child_states = ("In Progress", "In Review", "Done")
    changed = True
    while changed:
        changed = False
        for num, iss in issues.items():
            if iss.state != "open" or not iss.sub_issues or desired[num] != "Todo":
                continue
            has_started_child = any(
                desired.get(c, "Todo") in active_child_states
                for c in iss.sub_issues
                if c in issues
            )
            if has_started_child:
                desired[num] = "In Progress"
                changed = True


def compute_desired_issue_statuses(
    issues: dict[int, IssueRecord],
    prs: dict[int, PullRequestRecord],
    active_branch_issues: set[int],
) -> dict[int, str]:
    open_ready, open_draft = _index_open_prs_by_issue(issues, prs)
    desired: dict[int, str] = {}
    for num, iss in issues.items():
        if iss.state == "closed":
            desired[num] = "Done"
        elif num in open_ready:
            desired[num] = "In Review"
        elif (
            num in open_draft
            or num in active_branch_issues
            or bool(iss.labels & IN_PROGRESS_LABELS)
        ):
            desired[num] = "In Progress"
        else:
            desired[num] = "Todo"
    _rollup_open_epic_progress(issues, desired)
    return desired


def compute_desired_pr_status(pr: PullRequestRecord) -> str | None:
    if pr.merged:
        return "Done"
    if pr.state == "open":
        return "In Progress" if pr.is_draft else "In Review"
    return None


def sync_board_statuses(
    board: ProjectMeta,
    issues: dict[int, IssueRecord],
    prs: dict[int, PullRequestRecord],
    desired_issue_status: dict[int, str],
    dry_run: bool,
) -> int:
    updated = 0
    for item in board.items:
        target_status: str | None = None
        label = item.item_id
        if item.content_type == "Issue" and item.number is not None:
            if item.number not in issues:
                continue
            target_status = desired_issue_status.get(item.number)
            label = f"Issue #{item.number}"
        elif item.content_type == "PullRequest" and item.number is not None:
            pr = prs.get(item.number)
            if pr is None:
                continue
            target_status = compute_desired_pr_status(pr)
            label = f"PR #{item.number}"

        if target_status is None or item.status == target_status:
            continue

        opt_id = board.status_options[target_status]
        print(f"[status-sync] {label}: {item.status!r} -> {target_status!r}")
        if not dry_run:
            update_project_item_status(
                board.project_id,
                item.item_id,
                board.status_field_id,
                opt_id,
            )
        item.status = target_status
        updated += 1
    return updated


def parse_args(argv: list[str] | None = None) -> argparse.Namespace:
    default_repo = os.environ.get("GITHUB_REPOSITORY", "nsx-lang/nsx-lang")
    default_owner = default_repo.split("/", 1)[0]
    default_proj_num = int(os.environ.get("NSX_PROJECT_NUMBER", "11"))

    parser = argparse.ArgumentParser(
        description="Synchronize NSX 1.0.0 GitHub Project V2 board and issue states."
    )
    parser.add_argument(
        "--repo",
        default=default_repo,
        help="Target GitHub repository in OWNER/REPO format (default: %(default)s)",
    )
    parser.add_argument(
        "--project-owner",
        default=default_owner,
        help="GitHub user or org owning the Project V2 board (default: %(default)s)",
    )
    parser.add_argument(
        "--project-number",
        type=int,
        default=default_proj_num,
        help="Project V2 number (default: %(default)s)",
    )
    parser.add_argument(
        "--milestone",
        default="v1.0.0",
        help="Milestone title auto-enrolled onto the Project board (default: %(default)s)",
    )
    parser.add_argument(
        "--skip-project-board",
        action="store_true",
        help="Run merged-PR issue closures and Epic checklist updates only.",
    )
    parser.add_argument(
        "--dry-run",
        action="store_true",
        help="Print planned mutations without modifying GitHub issues or Project items.",
    )
    parser.add_argument(
        "--self-test",
        action="store_true",
        help="Run built-in Markdown list-container fence and Epic checklist regression tests.",
    )
    return parser.parse_args(argv)


def _assert_list_container_fence_cases() -> None:
    c2 = IssueRecord(2, "N2", "closed", "Child 2", "", "v1.0.0")

    # Form 1: inline list-item fence opener (`- ```text`) with indented closer
    body_inline = (
        "- [ ] #2\n"
        "- ```text\n"
        "  - [ ] #2\n"
        "  ```\n"
        "- [ ] Finish verification\n"
    )
    e_inline = IssueRecord(1, "N1", "open", "E1", body_inline, "v1.0.0", sub_issues=[2])
    assert _tick_closed_epic_children("o/r", e_inline, {1: e_inline, 2: c2}, True)
    assert "  - [ ] #2\n" in e_inline.body
    assert not _is_epic_completed(e_inline, {1: e_inline, 2: c2})

    # Form 2: fence indented 4 spaces beneath `- Example:`
    body_indented = (
        "- [ ] #2\n"
        "- Example:\n"
        "    ```markdown\n"
        "    - [ ] #2\n"
        "    ```\n"
    )
    e_ind = IssueRecord(3, "N3", "open", "E3", body_indented, "v1.0.0", sub_issues=[2])
    assert _tick_closed_epic_children("o/r", e_ind, {3: e_ind, 2: c2}, True)
    assert e_ind.body.startswith("- [x] #2\n")
    assert "    - [ ] #2\n" in e_ind.body
    assert _is_epic_completed(e_ind, {3: e_ind, 2: c2})

    # Form 3: unclosed fence indented beneath `- Example:` ended by sibling item
    body_unclosed = (
        "- [x] #2\n"
        "- Example:\n"
        "  ```\n"
        "  - [ ] #2\n"
        "- [ ] Finish verification\n"
    )
    e_unc = IssueRecord(4, "N4", "open", "E4", body_unclosed, "v1.0.0", sub_issues=[2])
    assert not _tick_closed_epic_children("o/r", e_unc, {4: e_unc, 2: c2}, True)
    assert "  - [ ] #2\n" in e_unc.body
    assert not _is_epic_completed(e_unc, {4: e_unc, 2: c2})


def _assert_paragraph_and_blockquote_cases() -> None:
    c2 = IssueRecord(2, "N2", "closed", "Child 2", "", "v1.0.0")

    # Ordered list marker != 1 cannot interrupt an open paragraph (no fence opened)
    body_para_ord = "- [x] #2\n\nParagraph\n2. ~~~\n   - [ ] Finish verification\n"
    e_para = IssueRecord(6, "N6", "open", "E6", body_para_ord, "v1.0.0", sub_issues=[2])
    assert not _is_epic_completed(e_para, {6: e_para, 2: c2})

    # Sibling `2.` in an existing ordered list still opens container and fence
    body_sib_ord = (
        "1. [ ] #2\n"
        "2. ~~~\n"
        "   - [ ] #2\n"
        "   ~~~\n"
        "3. [ ] Finish verification\n"
    )
    e_sib = IssueRecord(7, "N7", "open", "E7", body_sib_ord, "v1.0.0", sub_issues=[2])
    assert _tick_closed_epic_children("o/r", e_sib, {7: e_sib, 2: c2}, True)
    assert e_sib.body.startswith("1. [x] #2\n")
    assert "   - [ ] #2\n" in e_sib.body
    assert not _is_epic_completed(e_sib, {7: e_sib, 2: c2})

    # Blockquoted unchecked task blocks closure; quoted fenced example is excluded
    body_bq_block = "- [x] #2\n\n> - [ ] Finish verification\n"
    e_bq1 = IssueRecord(8, "N8", "open", "E8", body_bq_block, "v1.0.0", sub_issues=[2])
    assert not _is_epic_completed(e_bq1, {8: e_bq1, 2: c2})

    body_bq_fenced = (
        "> - [ ] #2\n"
        "> ```markdown\n"
        "> - [ ] #2\n"
        "> ```\n"
    )
    e_bq2 = IssueRecord(9, "N9", "open", "E9", body_bq_fenced, "v1.0.0", sub_issues=[2])
    assert _tick_closed_epic_children("o/r", e_bq2, {9: e_bq2, 2: c2}, True)
    assert e_bq2.body.startswith("> - [x] #2\n")
    assert "> ```markdown\n> - [ ] #2\n> ```\n" in e_bq2.body
    assert _is_epic_completed(e_bq2, {9: e_bq2, 2: c2})


def _assert_html_wrap_and_refresh_cases() -> None:
    c2 = IssueRecord(2, "N2", "closed", "Child 2", "", "v1.0.0")
    c3_open = IssueRecord(3, "N3", "open", "Child 3", "", "v1.0.0")

    # HTML comment containing ``` must not open a fence hiding tasks after `-->`
    body_html = "- [x] #2\n\n<!--\n```\n-->\n- [ ] Finish verification\n"
    e_html = IssueRecord(12, "N12", "open", "E12", body_html, "v1.0.0", sub_issues=[2])
    assert not _is_epic_completed(e_html, {12: e_html, 2: c2})

    # Wrapped child reference (`- [x]\n  #3` and `- [ ]\n  #2`) retains ref & span
    body_wrap = "- [ ]\n  #2\n- [x]\n  #3\n"
    subs_wrap = _extract_sub_issue_numbers(13, body_wrap)
    assert subs_wrap == [2, 3], f"Expected [2, 3], got {subs_wrap}"
    e_wrap = IssueRecord(13, "N13", "open", "E13", body_wrap, "v1.0.0", sub_issues=subs_wrap)
    assert _tick_closed_epic_children("o/r", e_wrap, {13: e_wrap, 2: c2, 3: c3_open}, True)
    assert e_wrap.body.startswith("- [x]\n  #2\n")
    assert not _is_epic_completed(e_wrap, {13: e_wrap, 2: c2, 3: c3_open})

    # Live refresh (`dry_run=False`) catches reopened child and intervened Epic edit
    global run_gh
    orig_run_gh = run_gh
    calls: list[tuple[list[str], str | None]] = []

    def fake_gh(args: list[str], input_text: str | None = None) -> str:
        calls.append((args, input_text))
        if args == ["api", "repos/o/r/issues/1"]:
            return json.dumps(
                {"number": 1, "node_id": "N1", "state": "open", "body": "- [ ] #2\n- [ ] New task\n"}
            )
        if args == ["api", "repos/o/r/issues/2"]:
            return json.dumps({"number": 2, "node_id": "N2", "state": "closed", "body": ""})
        if args == ["api", "repos/o/r/issues/4"]:
            return json.dumps({"number": 4, "node_id": "N4", "state": "open", "body": "- [x] #5\n"})
        if args == ["api", "repos/o/r/issues/5"]:
            return json.dumps({"number": 5, "node_id": "N5", "state": "open", "body": ""})
        return "{}"

    try:
        run_gh = fake_gh
        stale_e1 = IssueRecord(1, "N1", "open", "E1", "- [ ] #2\n", "v1.0.0", sub_issues=[2])
        stale_e4 = IssueRecord(4, "N4", "open", "E4", "- [x] #5\n", "v1.0.0", sub_issues=[5])
        stale_c5 = IssueRecord(5, "N5", "closed", "C5", "", "v1.0.0")
        closed_n, updated_n = sync_merged_pr_closures_and_epic_checklists(
            "o/r", {1: stale_e1, 2: c2, 4: stale_e4, 5: stale_c5}, {}, False
        )
        assert (closed_n, updated_n) == (0, 1)
        assert "- [ ] New task\n" in stale_e1.body
    finally:
        run_gh = orig_run_gh


def _assert_line_ending_and_404_cases() -> None:
    c2 = IssueRecord(2, "N2", "closed", "Child 2", "", "v1.0.0")
    for non_cm_nl in ("\x0c", "\u2028"):
        body_nl = f"- [x] #2\n\nPrefix{non_cm_nl}```\n- [ ] Finish verification\n"
        e_nl = IssueRecord(14, "N14", "open", "E14", body_nl, "v1.0.0", sub_issues=[2])
        assert not _is_epic_completed(e_nl, {14: e_nl, 2: c2})

    global run_gh
    orig_run_gh = run_gh

    def fake_gh_errors(args: list[str], input_text: str | None = None) -> str:
        if args == ["api", "repos/o/r/issues/1404"]:
            raise RuntimeError(
                "gh api repos/o/r/issues/1404 failed (exit 1): gh: rate limit (HTTP 403)"
            )
        raise RuntimeError(
            "gh api repos/o/r/issues/999 failed (exit 1): gh: Not Found (HTTP 404)"
        )

    try:
        run_gh = fake_gh_errors
        rec_1404 = IssueRecord(1404, "N1404", "open", "I1404", "", "v1.0.0")
        issues_map = {1404: rec_1404, 999: IssueRecord(999, "N999", "open", "I999", "", "v1.0.0")}
        raised = False
        try:
            _refresh_issue_from_api("o/r", 1404, issues_map)
        except RuntimeError:
            raised = True
        assert raised and 1404 in issues_map
        assert _refresh_issue_from_api("o/r", 999, issues_map) is None
        assert 999 not in issues_map
    finally:
        run_gh = orig_run_gh


def _assert_setext_and_inline_backtick_cases() -> None:
    c2 = IssueRecord(2, "N2", "closed", "Child 2", "", "v1.0.0")

    # Setext heading under `- [ ] ...` removes the tentative task record
    body_setext = (
        "- [x] #2\n\n"
        "- [ ] Documentation title\n"
        "  =====================\n"
        "- [ ] #3\n"
        "  ---\n"
    )
    assert _extract_sub_issue_numbers(15, body_setext) == [2]
    e_stx = IssueRecord(15, "N15", "open", "E15", body_setext, "v1.0.0", sub_issues=[2])
    assert not _tick_closed_epic_children("o/r", e_stx, {15: e_stx, 2: c2, 3: c2}, True)
    assert "- [ ] #3\n" in e_stx.body
    assert _is_epic_completed(e_stx, {15: e_stx, 2: c2})

    # Inline 3+ backtick spans excluded from closing keywords; single-backtick kept
    pr_body = (
        "Syntax example: ```Closes #12``` and ```` ```Fixes #13``` ````.\n"
        "Single backtick `Resolves #14` stays active.\n\n"
        "Closes #182\n"
    )
    closing, linked = extract_pr_issue_links("feature/182-rel", "Release", pr_body)
    assert closing == {14, 182}, f"Unexpected closing set: {closing}"
    assert 12 not in linked and 13 not in linked


def _assert_backtick_block_and_perf_cases() -> None:
    # CRLF multiline inline span excludes #12; actual CRLF blank line keeps #12
    crlf_span = "Example: ```x\r\nCloses #12\r\ny```\r\n\r\nCloses #182\r\n"
    closing_span, linked_span = extract_pr_issue_links("feature/182", "Rel", crlf_span)
    assert closing_span == {182} and 12 not in linked_span

    crlf_blank = "Example: ```x\r\n\r\nCloses #12\r\n\r\ny```"
    closing_blk, _ = extract_pr_issue_links("feature/182", "Rel", crlf_blank)
    assert closing_blk == {12}

    # Unmatched runs do not pair across headings, lists, blockquotes, or thematic breaks
    block_cases = (
        "Some ```text\n## Heading\nCloses #12 and ```more\n",
        "Some ```text\n---\nCloses #12 and ```more\n",
        "- First ```text\n- Closes #12 and ```more\n",
        "Some ```text\n> Closes #12 and ```more\n",
        "Some ```text\n***\nCloses #12 and ```more\n",
    )
    for body in block_cases:
        cls_set, _ = extract_pr_issue_links("feature/182", "Rel", body)
        assert cls_set == {12}, f"Expected {{12}} for:\n{body}"

    # Linear-time scaling on 320 distinct unmatched backtick runs
    heavy = " ".join("x" + "`" * i for i in range(3, 323)) + "\n\nCloses #182\n"
    cls_heavy, _ = extract_pr_issue_links("feature/182", "Rel", heavy)
    assert cls_heavy == {182}


def run_self_tests() -> None:
    _assert_list_container_fence_cases()
    _assert_paragraph_and_blockquote_cases()
    _assert_html_wrap_and_refresh_cases()
    _assert_line_ending_and_404_cases()
    _assert_setext_and_inline_backtick_cases()
    _assert_backtick_block_and_perf_cases()

    c2 = IssueRecord(2, "N2", "closed", "Child 2", "", "v1.0.0")
    for marker in ("* [ ] Finish", "+ [ ] Docs", "1. [ ] Step", "2) [ ] Step"):
        ep = IssueRecord(5, "N5", "open", "E5", f"- [x] #2\n\n{marker}\n", "v1.0.0", sub_issues=[2])
        assert not _is_epic_completed(ep, {5: ep, 2: c2})

    parent = IssueRecord(10, "N10", "open", "P", "- [ ] #11\n- [ ] #20\n", "v1.0.0", sub_issues=[11, 20])
    leaf11 = IssueRecord(11, "N11", "closed", "L11", "", "v1.0.0")
    sub20 = IssueRecord(20, "N20", "open", "S20", "* [ ] #21\n", "v1.0.0", sub_issues=[21])
    leaf21 = IssueRecord(21, "N21", "closed", "L21", "", "v1.0.0")
    closed_cnt, updated_cnt = sync_merged_pr_closures_and_epic_checklists(
        "o/r", {10: parent, 11: leaf11, 20: sub20, 21: leaf21}, {}, True
    )
    assert (closed_cnt, updated_cnt) == (2, 2)


def main(argv: list[str] | None = None) -> int:
    args = parse_args(argv)
    if args.self_test:
        run_self_tests()
        print("[project-sync] self-tests OK")
        return 0
    issues = fetch_repository_issues(args.repo)
    prs = fetch_repository_prs(args.repo)

    closed_issues, updated_epics = sync_merged_pr_closures_and_epic_checklists(
        args.repo, issues, prs, args.dry_run
    )
    mode = "dry-run" if args.dry_run else "applied"
    if args.skip_project_board:
        print(
            f"[project-sync] ({mode}, issues-only) "
            f"closed_issues={closed_issues}, updated_epics={updated_epics}"
        )
        return 0

    active_branch_issues = fetch_active_branch_issues(args.repo)
    board = fetch_project_board(args.project_owner, args.project_number)
    added_items = ensure_board_membership(
        board,
        issues,
        prs,
        active_branch_issues,
        args.milestone,
        args.dry_run,
    )
    desired_statuses = compute_desired_issue_statuses(
        issues, prs, active_branch_issues
    )
    updated_statuses = sync_board_statuses(
        board, issues, prs, desired_statuses, args.dry_run
    )

    print(
        f"[project-sync] ({mode}) project='{board.title}' (#{args.project_number}): "
        f"closed_issues={closed_issues}, updated_epics={updated_epics}, "
        f"added_items={added_items}, updated_statuses={updated_statuses}"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
