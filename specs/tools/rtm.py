#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""NSX・CLI全仕様項目（898件：`NSX-*` 731件・`EBNF-*` 86件・`CLI-*` 81件）の Requirement Traceability Matrix (RTM) を生成・検証する。"""
import argparse
import json
from pathlib import Path
import re
import sys

TOOLS_DIR = Path(__file__).resolve().parent
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

from check import discover, read_case  # noqa: E402
from check_cli import CLI_CASES  # noqa: E402
from check_spec_tags import DOCUMENTS, SPECS, TAG, iter_items  # noqa: E402


REPO_ROOT = SPECS.parent
DEFAULT_RTM = SPECS / "traceability" / "rtm.json"

ANCHOR_RE = re.compile(r'<a id="((?:nsx|ebnf|cli)-[^"]+)"></a>')
EBNF_HEADING_RE = re.compile(r"^####\s+(EBNF-\d{3})\b(.*)$")
REQ_TAG_RE = re.compile(r"(?:@req)\s+((?:(?:NSX|CLI)-(?:[0-9]+|[A-Z])(?:\.[0-9]+)+|EBNF)-[0-9]{3})")
SPEC_HDR_RE = re.compile(r"^\s*(?:--|//)\s+((?:(?:NSX|CLI)-(?:[0-9]+|[A-Z])(?:\.[0-9]+)+|EBNF)-[0-9]{3})\b")
SORRY_RE = re.compile(r"\bsorry\b")

PHASE1_EXTRA_IDS = {
    "NSX-2.2-014", "NSX-2.2-017",
    "NSX-2.3-004", "NSX-2.3-005", "NSX-2.3-007", "NSX-2.3-008",
    "NSX-2.4-007", "NSX-2.4-008", "NSX-2.4-014", "NSX-2.4-015", "NSX-2.4-016", "NSX-2.4-017",
    "NSX-3.1-005", "NSX-3.1-009", "NSX-3.1-010", "NSX-3.1-011",
    "NSX-6.1-009", "NSX-6.1-010",
}

GRAMMAR_CH23_IDS = {
    "NSX-2.1-007",
    "NSX-2.1-011", "NSX-2.1-012", "NSX-2.1-013", "NSX-2.1-014", "NSX-2.1-015",
    "NSX-2.1-016", "NSX-2.1-017", "NSX-2.1-018", "NSX-2.1-019", "NSX-2.1-022",
    "NSX-2.3-028", "NSX-2.3-029", "NSX-2.3-030", "NSX-2.3-031",
    "NSX-3.1-024", "NSX-3.1-026", "NSX-3.1-027",
    "NSX-3.2-008", "NSX-3.2-009", "NSX-3.2-011",
}

STATIC_CH23_IDS = {
    "NSX-2.1-001", "NSX-2.1-002", "NSX-2.1-009", "NSX-2.1-010", "NSX-2.1-023",
    "NSX-2.3-010", "NSX-2.3-013", "NSX-2.3-020", "NSX-2.3-023",
    "NSX-2.4-001", "NSX-2.4-004", "NSX-2.4-005", "NSX-2.4-010", "NSX-2.4-012",
    "NSX-2.4-018", "NSX-2.4-019", "NSX-2.4-020", "NSX-2.4-021", "NSX-2.4-022",
    "NSX-2.5-006", "NSX-2.5-007", "NSX-2.5-008", "NSX-2.5-009", "NSX-2.5-010",
    "NSX-2.5-011", "NSX-2.5-012",
    "NSX-3.1-004", "NSX-3.1-008", "NSX-3.1-015",
    "NSX-3.1-020", "NSX-3.1-021", "NSX-3.1-022", "NSX-3.1-023", "NSX-3.1-028",
    "NSX-3.2-012", "NSX-3.2-013", "NSX-3.2-017",
}

PHASE3_EXTRA_IDS = {
    "NSX-1.2-009", "NSX-1.2-011",
    "NSX-1.4-011", "NSX-1.4-012", "NSX-1.4-013", "NSX-1.4-014",
    "NSX-3.1-003",
    "NSX-3.4-002", "NSX-3.4-003", "NSX-3.4-005", "NSX-3.4-009", "NSX-3.4-010",
}

PHASE4_EXTRA_IDS = {
    "NSX-1.2-022",
    "NSX-1.4-015", "NSX-1.4-016",
    "NSX-1.5-005", "NSX-1.5-012", "NSX-1.5-014", "NSX-1.5-015",
    "NSX-2.1-001", "NSX-2.1-002", "NSX-2.1-023",
    "NSX-2.4-020",
    "NSX-2.5-007", "NSX-2.5-008", "NSX-2.5-009", "NSX-2.5-010",
    "NSX-3.1-023",
}


def classify_id(item_id):
    """仕様番号をカテゴリ（G/S/D/T/M/C）と計画フェーズ（1..5）に分類する。"""
    if item_id.startswith("CLI-"):
        return "C", 5
    if item_id.startswith("EBNF-"):
        num = int(item_id.split("-")[1])
        category = "G"
        if (31 <= num <= 49) or (83 <= num <= 85):
            phase = 1
        elif num in (1, 2, 4, 5, 11, 12, 13, 14, 15, 51, 52, 54, 55, 56, 57, 58, 60, 61, 79, 80, 82, 93, 94, 96, 98, 99):
            phase = 2
        elif num in (6, 16, 17, 18, 19, 20, 21, 22, 62, 63, 64, 65, 66, 67, 68, 69, 70, 71, 81, 86, 87, 89, 90, 91, 92):
            phase = 3
        else:
            phase = 4
        return category, phase

    # NSX-<section>-<seq>
    section = item_id[len("NSX-"):].rsplit("-", 1)[0]
    seq = int(item_id.rsplit("-", 1)[1])

    if section.startswith("A."):
        if section == "A.3":
            return "M" if seq <= 2 else "S", 1
        if section == "A.1":
            return "G", 1
        if seq <= 14 or seq >= 25:
            return "G", 1
        return "S", 1

    if section.startswith("8."):
        if section == "8.1":
            return "G", 2
        # match (8.4-001/006/007)、動的配列添字 (8.7-004/005)、const func 組合せ展開 (8.8-004) は動的意味論 D とする。
        if (
            (section == "8.4" and seq in {1, 6, 7})
            or (section == "8.7" and seq in {4, 5})
            or (section == "8.8" and seq == 4)
        ):
            return "D", 3
        if section in {"8.2", "8.5", "8.6", "8.7", "8.8", "8.9", "8.10", "8.11"}:
            return "S", 4
        return "S", 2

    if item_id == "NSX-1.2-022" or section == "6.3":
        category = "T"
    elif section in {"1.1", "3.4"} or item_id in GRAMMAR_CH23_IDS:
        category = "G"
    elif section in {"1.2", "1.3", "1.4", "1.5", "2.2", "5.1", "5.2", "5.3"} or item_id in STATIC_CH23_IDS:
        category = "S"
    elif section in {"0.1", "6.4", "6.5", "7.1"}:
        category = "M"
    else:
        category = "D"

    if item_id in PHASE1_EXTRA_IDS:
        phase = 1
    elif item_id in PHASE3_EXTRA_IDS:
        phase = 3
    elif item_id in PHASE4_EXTRA_IDS:
        phase = 4
    elif section in {"1.1", "1.2", "1.3", "1.4", "1.5", "2.1", "2.2", "2.3", "2.4", "2.5", "3.1", "3.2", "3.4"}:
        phase = 2
    elif section in {"3.3", "4.1", "4.2", "4.3"}:
        phase = 3
    elif section in {"5.1", "5.2", "5.3", "6.1", "6.2", "6.3"}:
        phase = 4
    else:
        phase = 5
    return category, phase


def collect_spec_catalog():
    """仕様書・互換性ガイド・CLI仕様の全898項目（NSX-* 731件・EBNF-* 86件・`CLI-*` 81件）を抽出する。"""
    catalog = {}
    anchor_order = []
    for doc in DOCUMENTS:
        text = doc.read_text(encoding="utf-8-sig")
        rel_doc = doc.relative_to(REPO_ROOT).as_posix()
        lines = text.splitlines()

        # 行番号付きで全アンカーを集め、順序と重複を検証する。
        for lineno, line in enumerate(lines, 1):
            for anchor in ANCHOR_RE.findall(line):
                ident = anchor.upper()
                if ident in catalog:
                    raise ValueError(f"{rel_doc}:{lineno}: 重複するアンカー {ident}")
                category, phase = classify_id(ident)
                catalog[ident] = {
                    "id": ident,
                    "kind": "EBNF" if ident.startswith("EBNF-") else ("CLI" if ident.startswith("CLI-") else "NSX"),
                    "category": category,
                    "phase": phase,
                    "spec": {"document": rel_doc, "line": lineno, "tag": None, "summary": ""},
                    "quint": [],
                    "compliance_cases": [],
                    "compiler": [],
                    "lean": [],
                    "traces": [],
                }
                anchor_order.append(ident)

        # NSX-* の本文と RFC 2119 タグを補完する。
        for lineno, item_id, body in iter_items(doc):
            if item_id not in catalog:
                raise ValueError(f"{rel_doc}:{lineno}: アンカーのない項目 {item_id}")
            m = TAG.match(body)
            catalog[item_id]["spec"]["tag"] = m[1] if m else None
            catalog[item_id]["spec"]["line"] = lineno
            catalog[item_id]["spec"]["summary"] = body.replace("\n", " ")[:120]

        # EBNF-* の見出し行を補完する。
        for lineno, line in enumerate(lines, 1):
            m = EBNF_HEADING_RE.match(line.strip())
            if m and m[1] in catalog:
                catalog[m[1]]["spec"]["line"] = lineno
                catalog[m[1]]["spec"]["summary"] = m[2].strip()

    return catalog, anchor_order


def scan_annotated_files(directory, suffixes, catalog, field_name, *, check_header=True, check_sorry=False):
    """ディレクトリ配下のファイルから仕様ヘッダーと @req タグを収集する。"""
    unknown_refs = []
    sorry_hits = []
    if not directory.exists():
        return unknown_refs, sorry_hits

    for path in sorted(directory.rglob("*")):
        if not path.is_file() or path.suffix not in suffixes:
            continue
        if any(part in {".lake", ".quint", "node_modules", "build"} for part in path.parts):
            continue
        rel = path.relative_to(REPO_ROOT).as_posix()
        in_spec_hdr = False
        block_depth = 0
        for lineno, line in enumerate(path.read_text(encoding="utf-8-sig").splitlines(), 1):
            stripped = line.strip()
            if stripped in {"-- BEGIN NSX SPEC", "// BEGIN NSX SPEC"}:
                in_spec_hdr = True
                continue
            if stripped in {"-- END NSX SPEC", "// END NSX SPEC"}:
                in_spec_hdr = False
                continue

            if check_header and in_spec_hdr:
                m = SPEC_HDR_RE.match(line)
                if m:
                    ident = m[1]
                    if ident not in catalog:
                        unknown_refs.append(f"{rel}:{lineno}: 仕様にないヘッダー番号 {ident}")
                    else:
                        catalog[ident][field_name].append({"file": rel, "line": lineno, "via": "spec-header"})

            for ident in REQ_TAG_RE.findall(line):
                if ident not in catalog:
                    unknown_refs.append(f"{rel}:{lineno}: 仕様にない @req 番号 {ident}")
                else:
                    catalog[ident][field_name].append({"file": rel, "line": lineno, "via": "req-tag"})

            code_chars = []
            i = 0
            n = len(line)
            in_str = False
            while i < n:
                if block_depth > 0:
                    if i + 1 < n and line[i : i + 2] == "/-":
                        block_depth += 1
                        i += 2
                    elif i + 1 < n and line[i : i + 2] == "-/":
                        block_depth -= 1
                        i += 2
                    else:
                        i += 1
                elif in_str:
                    if line[i] == "\\" and i + 1 < n:
                        code_chars.append(line[i : i + 2])
                        i += 2
                    else:
                        if line[i] == '"':
                            in_str = False
                        code_chars.append(line[i])
                        i += 1
                else:
                    if i + 1 < n and line[i : i + 2] == "--":
                        break
                    if i + 1 < n and line[i : i + 2] == "/-":
                        block_depth += 1
                        i += 2
                    else:
                        if line[i] == '"':
                            in_str = True
                        code_chars.append(line[i])
                        i += 1

            if check_sorry:
                code_part = "".join(code_chars)
                if SORRY_RE.search(code_part):
                    sorry_hits.append(f"{rel}:{lineno}: sorry を含んでいます")

    return unknown_refs, sorry_hits


def scan_compliance_cases(catalog):
    """適合試験ファイル（.nsx）の SPEC メタデータを収集する。"""
    unknown_refs = []
    cases_dir = SPECS / "compliance" / "cases"
    for path in discover([cases_dir]):
        rel = path.relative_to(REPO_ROOT).as_posix()
        case = read_case(path)
        for ident in case.metadata["SPEC"].split(","):
            ident = ident.strip()
            if ident not in catalog:
                unknown_refs.append(f"{rel}: 仕様にない SPEC 番号 {ident}")
            else:
                catalog[ident]["compliance_cases"].append(rel)
    for case_id, req_ids, _ in CLI_CASES:
        ref = f"specs/tools/check_cli.py::{case_id}"
        for ident in req_ids:
            if ident not in catalog:
                unknown_refs.append(f"{ref}: 仕様にない CLI 番号 {ident}")
            else:
                catalog[ident]["compliance_cases"].append(ref)
    return unknown_refs


def scan_trace_files(trace_files, trace_dirs, catalog):
    """個体コンパイルトレース（.trace.json）を読み込み、適用済み仕様番号に紐付ける。"""
    unknown_refs = []
    all_traces = list(trace_files)
    for d in trace_dirs:
        if d.exists():
            all_traces.extend(sorted(d.rglob("*.trace.json")))

    for path in all_traces:
        data = json.loads(path.read_text(encoding="utf-8"))
        try:
            rel = path.resolve().relative_to(REPO_ROOT).as_posix()
        except ValueError:
            rel = str(path)
        for ident in data.get("applied_requirements", []):
            if ident not in catalog:
                unknown_refs.append(f"{rel}: 仕様にない applied_requirements {ident}")
            else:
                catalog[ident]["traces"].append({"trace_file": rel, "module": data.get("module")})
    return unknown_refs


def build_rtm(trace_files=(), trace_dirs=()):
    catalog, order = collect_spec_catalog()
    errors = []

    unknown_c = scan_compliance_cases(catalog)
    errors.extend(unknown_c)

    u_q, _ = scan_annotated_files(SPECS / "quint", {".qnt"}, catalog, "quint")
    errors.extend(u_q)

    u_l, sorry_hits = scan_annotated_files(SPECS / "lean", {".lean"}, catalog, "lean", check_sorry=True)
    errors.extend(u_l)
    errors.extend(sorry_hits)

    for cpp_dir in (REPO_ROOT / "include", REPO_ROOT / "lib", REPO_ROOT / "tools"):
        u_cpp, _ = scan_annotated_files(cpp_dir, {".h", ".hpp", ".cpp", ".td"}, catalog, "compiler", check_header=False)
        errors.extend(u_cpp)

    errors.extend(scan_trace_files(trace_files, trace_dirs, catalog))

    # 重複エントリを整理して決定的な順序に整える。
    items = []
    for ident in order:
        entry = catalog[ident]
        for key in ("quint", "lean", "compiler"):
            seen = set()
            dedup = []
            for ref in entry[key]:
                sig = (ref["file"], ref["line"], ref["via"])
                if sig not in seen:
                    seen.add(sig)
                    dedup.append(ref)
            entry[key] = sorted(dedup, key=lambda r: (r["file"], r["line"], r["via"]))
        entry["compliance_cases"] = sorted(set(entry["compliance_cases"]))
        items.append(entry)

    summary = {
        "total_ids": len(items),
        "nsx_ids": sum(1 for x in items if x["kind"] == "NSX"),
        "ebnf_ids": sum(1 for x in items if x["kind"] == "EBNF"),
        "cli_ids": sum(1 for x in items if x["kind"] == "CLI"),
        "with_compliance_cases": sum(1 for x in items if x["compliance_cases"]),
        "with_quint": sum(1 for x in items if x["quint"]),
        "with_compiler": sum(1 for x in items if x["compiler"]),
        "with_lean": sum(1 for x in items if x["lean"]),
        "with_traces": sum(1 for x in items if x["traces"]),
    }
    return {"schema_version": "1.0", "summary": summary, "items": items}, errors


def check_phase_requirements(rtm, required_phase):
    """指定フェーズに属する項目が最低限の成果物リンクを持つか検査する。"""
    gaps = []
    for item in rtm["items"]:
        if item["phase"] > required_phase:
            continue
        ident = item["id"]
        if not item["quint"] and item["category"] in {"D", "M"}:
            gaps.append(f"{ident}: Phase {required_phase} の {item['category']} 項目に Quint リンクがありません")
        if not item["lean"] and item["category"] in {"D", "M"}:
            gaps.append(f"{ident}: Phase {required_phase} の {item['category']} 項目に Lean リンクがありません")
        if not item["compiler"]:
            gaps.append(f"{ident}: Phase {required_phase} 項目に C++ コンパイラの @req リンクがありません")
        if item["kind"] == "CLI" and not item["compliance_cases"]:
            gaps.append(f"{ident}: Phase {required_phase} の CLI 項目に適合ケースがありません")
    return gaps


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--rtm", type=Path, default=DEFAULT_RTM, help="RTM JSON ファイルのパス")
    parser.add_argument("--write", action="store_true", help="RTM JSON ファイルを書き出す")
    parser.add_argument("--check", action="store_true", help="RTM の整合性と既存JSONとの一致を検査する")
    parser.add_argument("--require-phase", type=int, choices=(1, 2, 3, 4, 5),
                        help="指定フェーズ以下の項目に必要なリンクが揃っているかを検査する")
    parser.add_argument("--trace-file", type=Path, action="append", default=[],
                        help="検査対象に加える .trace.json ファイル")
    parser.add_argument("--trace-dir", type=Path, action="append", default=[],
                        help=".trace.json を再帰探索するディレクトリ")
    args = parser.parse_args()

    rtm, errors = build_rtm(args.trace_file, args.trace_dir)
    if args.require_phase is not None:
        errors.extend(check_phase_requirements(rtm, args.require_phase))

    rendered = json.dumps(rtm, ensure_ascii=False, indent=2) + "\n"

    if args.write:
        args.rtm.parent.mkdir(parents=True, exist_ok=True)
        args.rtm.write_text(rendered, encoding="utf-8")

    if args.check:
        if not args.rtm.exists():
            errors.append(f"{args.rtm} が存在しません。`python3 specs/tools/rtm.py --write` を実行してください。")
        elif not args.trace_file and not args.trace_dir:
            existing = args.rtm.read_text(encoding="utf-8")
            if existing != rendered:
                errors.append(f"{args.rtm} が最新ではありません。`python3 specs/tools/rtm.py --write` で更新してください。")

    s = rtm["summary"]
    print(
        f"RTM: total={s['total_ids']} (NSX={s['nsx_ids']}, EBNF={s['ebnf_ids']}, CLI={s['cli_ids']}), "
        f"quint={s['with_quint']}, lean={s['with_lean']}, compiler={s['with_compiler']}, "
        f"cases={s['with_compliance_cases']}, traces={s['with_traces']}, errors={len(errors)}"
    )
    for err in errors:
        print(f"ERROR: {err}", file=sys.stderr)
    return int(bool(errors))


if __name__ == "__main__":
    sys.exit(main())
