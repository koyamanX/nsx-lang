#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""ビルド時に NSX・EBNF・CLI 全仕様項目を C++ 静的テーブル (.inc) へ埋め込む生成スクリプト。"""
from __future__ import annotations

import argparse
import csv
from dataclasses import dataclass
from pathlib import Path
import re
import sys


HEADING_PAT = re.compile(r"^(#{2,3})\s+(.+?)\s*$")
ANCHOR_PAT = re.compile(r'<a\s+id="((?:nsx|ebnf|cli)-[^"]+)"></a>')
BULLET_ITEM_PAT = re.compile(
    r"^\s*(?:[-*+]\s+)?(?:<a\s+id=\"[^\"]+\"></a>\s*)?"
    r"\*\*((?:NSX|CLI)-(?:[0-9]+|[A-Z])\.\d+-\d{3})\*\*\s*(.*)$"
)
EBNF_TITLE_PAT = re.compile(r"^####\s+(EBNF-\d{3})\s*(.*)$")
RFC_TAG_PAT = re.compile(r"^`\[(SHALL NOT|SHALL|SHOULD NOT|SHOULD|MAY)\]`\s*(.*)$")
FENCE_PAT = re.compile(r"^\s*(`{3,}|~{3,})(.*)$")
RAW_DELIM = "NSXSPEC"


@dataclass
class SpecRecord:
    item_id: str
    category: str
    document: str
    line: int
    section: str
    tag: str
    text: str
    example_case: str = ""
    example_snippet: str = ""


def _kind_for_id(ident: str) -> str:
    if ident.startswith("EBNF-"):
        return "EBNF"
    if ident.startswith("CLI-"):
        return "CLI"
    return "NSX"


def _read_ebnf_detail(lines: list[str], heading_idx: int) -> str:
    """EBNF 見出し直後の ebnf コードブロックと補足段落を結合して返す。"""
    chunks: list[str] = []
    idx = heading_idx + 1
    in_ebnf = False
    while idx < len(lines):
        raw = lines[idx]
        stripped = raw.strip()
        if not in_ebnf:
            if ANCHOR_PAT.search(raw) or stripped.startswith("#"):
                break
            if stripped.startswith("```"):
                in_ebnf = True
            elif stripped:
                chunks.append(stripped)
        else:
            if stripped.startswith("```"):
                in_ebnf = False
            else:
                chunks.append(raw.rstrip())
        idx += 1
    return "\n".join(chunks).strip()


def _parse_bullet_record(
    lines: list[str],
    idx: int,
    item_m: re.Match[str],
    rel_doc: str,
    cur_section: str,
    pending_anchors: dict[str, tuple[int, str]],
) -> SpecRecord:
    ident = item_m.group(1)
    body_parts = [item_m.group(2).strip()]
    cont = idx + 1
    while cont < len(lines) and lines[cont].startswith(("  ", "\t")):
        c_strip = lines[cont].strip()
        if not c_strip or BULLET_ITEM_PAT.match(c_strip) or FENCE_PAT.match(c_strip):
            break
        body_parts.append(c_strip)
        cont += 1
    raw_body = " ".join(body_parts)
    tag_m = RFC_TAG_PAT.match(raw_body)
    rfc_tag = tag_m.group(1) if tag_m else ""
    lineno = idx + 1
    sec = pending_anchors.get(ident, (lineno, cur_section))[1]
    return SpecRecord(
        item_id=ident,
        category=_kind_for_id(ident),
        document=rel_doc,
        line=lineno,
        section=sec,
        tag=rfc_tag,
        text=raw_body,
    )


def _parse_single_document(repo_root: Path, doc_path: Path) -> tuple[list[str], dict[str, SpecRecord]]:
    rel_doc = doc_path.relative_to(repo_root).as_posix()
    lines = doc_path.read_text(encoding="utf-8-sig").splitlines()
    order: list[str] = []
    records: dict[str, SpecRecord] = {}
    h2_title, h3_title, active_fence = "", "", ""
    pending_anchors: dict[str, tuple[int, str]] = {}

    for idx, line in enumerate(lines):
        stripped = line.strip()
        if active_fence:
            if stripped.startswith(active_fence) and not stripped.strip(active_fence[0]):
                active_fence = ""
            continue
        if fence_m := FENCE_PAT.match(line):
            active_fence = fence_m.group(1)
            continue
        if h_m := HEADING_PAT.match(line):
            if h_m.group(1) == "##":
                h2_title, h3_title = h_m.group(2).strip(), ""
            else:
                h3_title = h_m.group(2).strip()
        cur_section = h3_title if h3_title else h2_title

        for anc in ANCHOR_PAT.findall(line):
            ident = anc.upper()
            if ident not in pending_anchors:
                pending_anchors[ident] = (idx + 1, cur_section)
                order.append(ident)

        if item_m := BULLET_ITEM_PAT.match(line):
            rec = _parse_bullet_record(lines, idx, item_m, rel_doc, cur_section, pending_anchors)
            records[rec.item_id] = rec
        elif ebnf_m := EBNF_TITLE_PAT.match(stripped):
            ident, rule_title = ebnf_m.group(1), ebnf_m.group(2).strip()
            detail = _read_ebnf_detail(lines, idx)
            full_text = f"{rule_title}\n{detail}".strip() if detail else rule_title
            anc_line, sec = pending_anchors.get(ident, (idx + 1, cur_section))
            records[ident] = SpecRecord(
                ident, "EBNF", rel_doc, anc_line, sec, "EBNF", full_text
            )

    return order, records


def _extract_nsx_snippet(case_file: Path, max_chars: int = 320) -> str:
    if not case_file.is_file():
        return ""
    raw_lines = case_file.read_text(encoding="utf-8", errors="replace").splitlines()
    expect_line = ""
    code_lines: list[str] = []
    for ln in raw_lines:
        s = ln.strip()
        if s.startswith("// EXPECT:") and not expect_line:
            expect_line = s
            continue
        if s.startswith("//") or not s:
            continue
        code_lines.append(ln.replace("\t", "    ").rstrip())
    if not code_lines:
        return ""
    joined = "\n".join(code_lines)
    if expect_line:
        joined = f"{expect_line}\n{joined}"
    if len(joined) > max_chars:
        joined = joined[: max_chars - 3].rstrip() + "..."
    return joined


def _attach_compliance_examples(repo_root: Path, coverage_csv: Path, records: dict[str, SpecRecord]) -> None:
    if not coverage_csv.is_file():
        return
    comp_root = repo_root / "specs" / "compliance"
    with coverage_csv.open(encoding="utf-8-sig", newline="") as fh:
        for row in csv.DictReader(fh):
            ident = row.get("仕様番号", "").strip()
            rec = records.get(ident)
            if rec is None:
                continue
            raw_cases = [c.strip() for c in row.get("ケース", "").split(" / ") if c.strip()]
            if not raw_cases:
                note = row.get("確認範囲", "").strip()
                if note:
                    rec.example_case = note
                continue
            chosen = raw_cases[0]
            chosen_snippet = ""
            for cand in raw_cases[:6]:
                if cand.startswith("cases/"):
                    full_p = comp_root / cand
                    txt = full_p.read_text(encoding="utf-8", errors="replace") if full_p.is_file() else ""
                    if "// EXPECT: accept" in txt:
                        chosen = f"specs/compliance/{cand}"
                        chosen_snippet = _extract_nsx_snippet(full_p)
                        break
            if not chosen_snippet and chosen.startswith("cases/"):
                full_first = comp_root / chosen
                chosen = f"specs/compliance/{chosen}"
                chosen_snippet = _extract_nsx_snippet(full_first)
            rec.example_case = chosen
            rec.example_snippet = chosen_snippet


def _cpp_raw(val: str) -> str:
    closing = f"){RAW_DELIM}"
    if closing in val:
        raise ValueError(f"raw string delimiter collision in value: {val!r}")
    return f'R"{RAW_DELIM}({val}){RAW_DELIM}"'


def generate_inc_text(ordered_records: list[SpecRecord]) -> str:
    out: list[str] = [
        "// SPDX-License-Identifier: Apache-2.0",
        "// Auto-generated by tools/nsx/gen_spec_db.py. DO NOT EDIT.",
        "",
        "struct EmbeddedSpecEntry {",
        "  const char *id;",
        "  const char *category;",
        "  const char *document;",
        "  int line;",
        "  const char *section;",
        "  const char *tag;",
        "  const char *text;",
        "  const char *exampleCase;",
        "  const char *exampleSnippet;",
        "};",
        "",
        "static constexpr EmbeddedSpecEntry kEmbeddedSpecEntries[] = {",
    ]
    for rec in ordered_records:
        out.append(
            "  {"
            f"{_cpp_raw(rec.item_id)}, "
            f"{_cpp_raw(rec.category)}, "
            f"{_cpp_raw(rec.document)}, "
            f"{rec.line}, "
            f"{_cpp_raw(rec.section)}, "
            f"{_cpp_raw(rec.tag)}, "
            f"{_cpp_raw(rec.text)}, "
            f"{_cpp_raw(rec.example_case)}, "
            f"{_cpp_raw(rec.example_snippet)}"
            "},"
        )
    out.append("};")
    out.append(
        f"static constexpr size_t kEmbeddedSpecEntryCount = {len(ordered_records)}U;"
    )
    out.append("")
    return "\n".join(out)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repo-root", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()

    repo_root = args.repo_root.resolve()
    docs = [
        repo_root / "specs" / "nsx-language-specification.md",
        repo_root / "specs" / "COMPATIBILITY_GUIDE.md",
        repo_root / "specs" / "cli.md",
    ]
    all_order: list[str] = []
    all_records: dict[str, SpecRecord] = {}
    for doc in docs:
        doc_order, doc_recs = _parse_single_document(repo_root, doc)
        for ident in doc_order:
            if ident in all_records:
                raise ValueError(f"Duplicate specification ID across docs: {ident}")
            if ident not in doc_recs:
                raise ValueError(f"Anchor {ident} in {doc} had no parsed item body")
            all_records[ident] = doc_recs[ident]
            all_order.append(ident)

    _attach_compliance_examples(
        repo_root, repo_root / "specs" / "compliance" / "coverage.csv", all_records
    )
    ordered = [all_records[i] for i in all_order]
    if len(ordered) < 890:
        raise ValueError(f"Unexpectedly few specification entries parsed: {len(ordered)}")

    rendered = generate_inc_text(ordered)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    if not args.output.is_file() or args.output.read_text(encoding="utf-8") != rendered:
        args.output.write_text(rendered, encoding="utf-8")
    return 0


if __name__ == "__main__":
    sys.exit(main())
