#!/usr/bin/env python3
"""Write a CSV mapping NSX specification and grammar IDs to executable cases."""
import csv
from pathlib import Path
import re
import sys

from check import read_case
from check_cli import CLI_CASES


def main():
    root = Path(__file__).resolve().parents[1] / "compliance"
    anchors = []
    for filename in ("nsx-language-specification.md", "COMPATIBILITY_GUIDE.md", "cli.md"):
        document = (root.parent / filename).read_text(encoding="utf-8")
        anchors.extend(re.findall(r'<a id="((?:nsx|ebnf|cli)-[^"]+)"></a>', document))
    cases_by_id = {anchor.upper(): [] for anchor in anchors}
    if not anchors or len(cases_by_id) != len(anchors):
        raise ValueError("仕様番号を一意に取得できません")
    files = sorted((root / "cases").rglob("*.nsx"))
    if not files:
        raise ValueError("試験がありません")
    for path in files:
        case = read_case(path)
        for ident in case.metadata["SPEC"].split(","):
            ident = ident.strip()
            if ident not in cases_by_id:
                raise ValueError(f"{path}: 本文にない仕様番号 {ident}")
            cases_by_id[ident].append(path.relative_to(root).as_posix())
    for case_id, req_ids, _ in CLI_CASES:
        ref = f"specs/tools/check_cli.py::{case_id}"
        for ident in req_ids:
            if ident not in cases_by_id:
                raise ValueError(f"{ref}: 本文にない仕様番号 {ident}")
            cases_by_id[ident].append(ref)
    with (root / "coverage-notes.csv").open(encoding="utf-8-sig", newline="") as source:
        notes = {r["仕様番号"]: (r["確認方法"], r["確認範囲"]) for r in csv.DictReader(source)}
    unknown = notes.keys() - cases_by_id.keys()
    if unknown:
        raise ValueError(f"本文にない仕様番号 {sorted(unknown)}")
    writer = csv.writer(sys.stdout)
    writer.writerow(["仕様番号", "関連する実行ケース数", "ケース", "ケース以外の確認方法・補足", "確認範囲"])
    for ident, names in cases_by_id.items():
        method, note = notes.get(ident, ("", "") if names else ("試験未収録", "対応するケースを追加する。"))
        writer.writerow([ident, len(names), " / ".join(names), method, note])
    covered = sum(bool(names) for names in cases_by_id.values())
    print(f"{len(files)} cases, {covered}/{len(anchors)} IDs with cases", file=sys.stderr)


if __name__ == "__main__":
    try:
        main()
    except (ValueError, OSError) as exc:
        sys.exit(str(exc))
