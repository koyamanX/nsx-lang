#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""設定ファイルに列挙した仕様項目のLeanファイルを作成し、既存ファイルのヘッダーを更新する。"""
import argparse
from pathlib import Path
import sys

TOOLS_DIR = Path(__file__).resolve().parent
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

from check_spec_tags import DOCUMENTS, SPECS  # noqa: E402
from sync_spec_headers import TARGETS, sync_target  # noqa: E402


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true",
                        help="ファイルを変更せず、作成または更新が必要なら終了コード1を返す")
    parser.add_argument("--spec", type=Path, nargs="+", default=DOCUMENTS,
                        help="読み取る仕様書（既定: 言語仕様と互換性ガイド）")
    parser.add_argument("--output-dir", type=Path, default=SPECS / "lean" / "Items",
                        help="項目別のLeanファイルを置くディレクトリ")
    parser.add_argument("--items-file", type=Path, default=SPECS / "lean" / "items.txt",
                        help="対象の仕様番号を1行ずつ記載した設定ファイル")
    parser.add_argument("items", metavar="NSX-ID", nargs="*", help="今回同期する項目を設定内の仕様番号に絞る")
    args = parser.parse_args()
    try:
        count = sync_target(
            args.spec,
            TARGETS["lean"],
            args.output_dir,
            args.items_file,
            args.items,
            check=args.check,
        )
    except (OSError, ValueError) as exc:
        print(exc, file=sys.stderr)
        return 1
    if args.check:
        print("対象のLeanヘッダーは仕様書と一致しています")
    else:
        print(f"Leanファイルの作成・更新: {count} 件")
    return 0


if __name__ == "__main__":
    sys.exit(main())
