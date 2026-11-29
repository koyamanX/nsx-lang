#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""設定ファイルに列挙した仕様項目のLeanファイルを作成し、既存ファイルのヘッダーを更新する。"""
import argparse
from pathlib import Path
import sys
from tempfile import NamedTemporaryFile

from check_spec_tags import SPECS, iter_items


BEGIN = "-- BEGIN NSX SPEC"
END = "-- END NSX SPEC"
LICENSE = "-- SPDX-License-Identifier: Apache-2.0"


def update_header(source, item_id, body):
    # 既存のコード、BOM、改行の種類をそのまま保つ。
    bom = "\ufeff" if source.startswith("\ufeff") else ""
    lines = source[len(bom):].splitlines(keepends=True)
    newline = "\r\n" if lines and lines[0].endswith("\r\n") else "\n"
    start = 1 if lines and lines[0].startswith("-- SPDX-License-Identifier:") else 0
    stop = start
    if start < len(lines) and lines[start].rstrip("\r\n") == BEGIN:
        # 終端の欠落時に証明コードまで置き換えないよう、コメント行だけをたどる。
        stop += 1
        while stop < len(lines) and lines[stop].rstrip("\r\n") != END:
            if not lines[stop].startswith("-- ") or lines[stop].rstrip("\r\n") == BEGIN:
                raise ValueError("仕様ヘッダーの終端がありません")
            stop += 1
        if stop == len(lines):
            raise ValueError("仕様ヘッダーの終端がありません")
        stop += 1
    if any(line.rstrip("\r\n") in (BEGIN, END) for line in lines[stop:]):
        raise ValueError("仕様ヘッダーの区切りが先頭以外にあります")
    prefix = "".join(lines[:start])
    if prefix and not prefix.endswith("\n"):
        prefix += newline
    # 行コメントにすると、仕様中の記号もLeanのコードとして解釈されない。
    first, *continuation = body.split("\n")
    comments = [f"-- {item_id} {first}", *(f"--   {line}" for line in continuation)]
    header = newline.join([BEGIN, *comments, END, ""])
    return bom + prefix + header + "".join(lines[stop:])


def sync(spec, output, items_file, selected, *, check=False):
    items = {}
    for number, item_id, body in iter_items(spec):
        if item_id in items:
            raise ValueError(f"{spec}:{number}: {item_id} が重複しています")
        items[item_id] = body
    if not items:
        raise ValueError(f"{spec}: 番号付きの仕様項目がありません")
    # 行ごとに仕様番号を読み、空行と # 以降のコメントを除く。
    configured = []
    for line in items_file.read_text(encoding="utf-8-sig").splitlines():
        item_id = line.partition("#")[0].strip()
        if item_id:
            configured.append(item_id)
    unknown = set(configured) - items.keys()
    if unknown:
        raise ValueError(f"{items_file}: 仕様書にない項目: " + ", ".join(sorted(unknown)))
    unlisted = set(selected) - set(configured)
    if unlisted:
        raise ValueError(f"{items_file}: 設定にない項目: " + ", ".join(sorted(unlisted)))

    changes = {}
    for item_id in selected or configured:
        # Leanのimportでそのまま使えるよう、仕様番号の区切りを下線にする。
        module = item_id.replace("-", "_").replace(".", "_")
        path = output / f"{module}.lean"
        original = path.read_bytes().decode("utf-8") if path.exists() else None
        try:
            updated = update_header(original if original is not None else LICENSE + "\n", item_id, items[item_id])
        except ValueError as exc:
            raise ValueError(f"{path}: {exc}") from exc
        if original != updated:
            changes[path] = updated

    # 対象のヘッダーを確認してから、変更のあるファイルだけを書き込む。
    if not changes:
        return 0
    if check:
        paths = "\n".join(str(path) for path in changes)
        raise ValueError(f"仕様ヘッダーを同期してください。\n{paths}\n"
                         "同期コマンド: python3 specs/tools/sync_lean_headers.py")
    output.mkdir(parents=True, exist_ok=True)
    for path, updated in changes.items():
        if not path.exists():
            with path.open("xb") as new_file:
                new_file.write(updated.encode("utf-8"))
            continue
        # 書き込みに失敗しても既存の証明ファイルが途中で切れないようにする。
        with NamedTemporaryFile(dir=output, delete=False) as staging:
            temporary = Path(staging.name)
        try:
            temporary.write_bytes(updated.encode("utf-8"))
            temporary.chmod(path.stat().st_mode)
            temporary.replace(path)
        finally:
            temporary.unlink(missing_ok=True)
    return len(changes)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true",
                        help="ファイルを変更せず、作成または更新が必要なら終了コード1を返す")
    parser.add_argument("--spec", type=Path, default=SPECS / "nsx-language-specification.md",
                        help="読み取る仕様書")
    parser.add_argument("--output-dir", type=Path, default=SPECS / "lean" / "Items",
                        help="項目別のLeanファイルを置くディレクトリ")
    parser.add_argument("--items-file", type=Path, default=SPECS / "lean" / "items.txt",
                        help="対象の仕様番号を1行ずつ記載した設定ファイル")
    parser.add_argument("items", metavar="NSX-ID", nargs="*", help="今回同期する項目を設定内の仕様番号に絞る")
    args = parser.parse_args()
    try:
        count = sync(args.spec, args.output_dir, args.items_file, args.items, check=args.check)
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
