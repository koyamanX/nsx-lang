#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""設定ファイルに列挙した仕様項目のLean・Quintファイルを作成し、既存ファイルの仕様ヘッダーを同期する。"""
import argparse
from dataclasses import dataclass
from pathlib import Path
import sys
from tempfile import NamedTemporaryFile

TOOLS_DIR = Path(__file__).resolve().parent
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

from check_spec_tags import DOCUMENTS, SPECS, iter_items  # noqa: E402


@dataclass(frozen=True)
class TargetSpec:
    name: str
    comment_prefix: str
    license_line: str
    extension: str
    default_items_file: Path
    default_output_dir: Path


TARGETS = {
    "lean": TargetSpec(
        name="Lean",
        comment_prefix="--",
        license_line="-- SPDX-License-Identifier: Apache-2.0",
        extension=".lean",
        default_items_file=SPECS / "lean" / "items.txt",
        default_output_dir=SPECS / "lean" / "Items",
    ),
    "quint": TargetSpec(
        name="Quint",
        comment_prefix="//",
        license_line="// SPDX-License-Identifier: Apache-2.0",
        extension=".qnt",
        default_items_file=SPECS / "quint" / "items.txt",
        default_output_dir=SPECS / "quint" / "items",
    ),
}


def load_spec_items(spec_paths):
    """仕様書と互換性ガイドから番号付き仕様項目を一意に収集する。"""
    items = {}
    for spec in spec_paths:
        count = 0
        for number, item_id, body in iter_items(spec):
            count += 1
            if item_id in items:
                raise ValueError(f"{spec}:{number}: {item_id} が重複しています")
            items[item_id] = body
        if not count:
            raise ValueError(f"{spec}: 番号付きの仕様項目がありません")
    return items


def read_configured_items(items_file):
    """items.txt から空行と # 以降のコメントを除いた仕様番号のリストを返す。"""
    configured = []
    seen = set()
    for line in items_file.read_text(encoding="utf-8-sig").splitlines():
        item_id = line.partition("#")[0].strip()
        if item_id:
            if item_id in seen:
                raise ValueError(f"{items_file}: {item_id} が重複して記載されています")
            seen.add(item_id)
            configured.append(item_id)
    return configured


def update_header(source, item_id, body, target):
    """既存コード・BOM・改行形式を保ったまま、仕様原文コメントヘッダーを更新する。"""
    prefix_tok = target.comment_prefix
    begin = f"{prefix_tok} BEGIN NSX SPEC"
    end = f"{prefix_tok} END NSX SPEC"
    spdx_prefix = f"{prefix_tok} SPDX-License-Identifier:"

    bom = "\ufeff" if source.startswith("\ufeff") else ""
    lines = source[len(bom):].splitlines(keepends=True)
    newline = "\r\n" if lines and lines[0].endswith("\r\n") else "\n"
    start = 1 if lines and lines[0].startswith(spdx_prefix) else 0
    stop = start
    if start < len(lines) and lines[start].rstrip("\r\n") == begin:
        # 終端の欠落時に証明コードまで置き換えないよう、コメント行だけをたどる。
        stop += 1
        while stop < len(lines) and lines[stop].rstrip("\r\n") != end:
            if not lines[stop].startswith(f"{prefix_tok} ") or lines[stop].rstrip("\r\n") == begin:
                raise ValueError("仕様ヘッダーの終端がありません")
            stop += 1
        if stop == len(lines):
            raise ValueError("仕様ヘッダーの終端がありません")
        stop += 1
    if any(line.rstrip("\r\n") in (begin, end) for line in lines[stop:]):
        raise ValueError("仕様ヘッダーの区切りが先頭以外にあります")

    prefix = "".join(lines[:start])
    if prefix and not prefix.endswith("\n"):
        prefix += newline

    # 行コメントにすると、仕様中の記号も証明言語の構文として解釈されない。
    first, *continuation = body.split("\n")
    comments = [f"{prefix_tok} {item_id} {first}", *(f"{prefix_tok}   {line}" for line in continuation)]
    header = newline.join([begin, *comments, end, ""])
    return bom + prefix + header + "".join(lines[stop:])


def sync_target(spec_paths, target, output, items_file, selected, *, check=False):
    items = load_spec_items(spec_paths)
    configured = read_configured_items(items_file)

    unknown = set(configured) - items.keys()
    if unknown:
        raise ValueError(f"{items_file}: 仕様書にない項目: " + ", ".join(sorted(unknown)))
    unlisted = set(selected) - set(configured)
    if unlisted:
        raise ValueError(f"{items_file}: 設定にない項目: " + ", ".join(sorted(unlisted)))

    changes = {}
    for item_id in selected or configured:
        # モジュール名としてそのまま使えるよう、仕様番号の区切りを下線にする。
        module = item_id.replace("-", "_").replace(".", "_")
        path = output / f"{module}{target.extension}"
        original = path.read_bytes().decode("utf-8") if path.exists() else None
        initial = target.license_line + "\n"
        try:
            updated = update_header(original if original is not None else initial, item_id, items[item_id], target)
        except ValueError as exc:
            raise ValueError(f"{path}: {exc}") from exc
        if original != updated:
            changes[path] = updated

    if not changes:
        return 0
    if check:
        paths = "\n".join(str(path) for path in changes)
        raise ValueError(
            f"{target.name} の仕様ヘッダーを同期してください。\n{paths}\n"
            "同期コマンド: python3 specs/tools/sync_spec_headers.py"
        )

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
    parser.add_argument("--target", choices=("all", "lean", "quint"), default="all",
                        help="同期対象（既定: all）")
    parser.add_argument("--spec", type=Path, nargs="+", default=DOCUMENTS,
                        help="読み取る仕様書（既定: 言語仕様と互換性ガイド）")
    parser.add_argument("items", metavar="NSX-ID", nargs="*",
                        help="今回同期する項目を設定内の仕様番号に絞る")
    args = parser.parse_args()

    selected_targets = ("lean", "quint") if args.target == "all" else (args.target,)
    try:
        for name in selected_targets:
            target = TARGETS[name]
            count = sync_target(
                args.spec,
                target,
                target.default_output_dir,
                target.default_items_file,
                args.items,
                check=args.check,
            )
            if args.check:
                print(f"対象の{target.name}ヘッダーは仕様書と一致しています")
            else:
                print(f"{target.name}ファイルの作成・更新: {count} 件")
    except (OSError, ValueError) as exc:
        print(exc, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
