#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""番号付きのNSX仕様項目に、RFC_2119.mdで定めた要求タグがあるかを調べる。"""
import argparse
from pathlib import Path
import re
import sys


SPECS = Path(__file__).resolve().parents[1]
DOCUMENTS = [SPECS / "nsx-language-specification.md", SPECS / "COMPATIBILITY_GUIDE.md"]
ITEM = re.compile(r'^\s*(?:[-*+]\s+)?(?:<a\s+id="[^"]+"></a>\s*)?'
                  r'\*\*(NSX-(?:[0-9]+|[A-Z])\.\d+-\d{3})\*\*\s*(.*)')
TAG = re.compile(r'^`\[(SHALL NOT|SHALL|SHOULD NOT|SHOULD|MAY)\]`(?:\s|$)')
FENCE = re.compile(r"^\s*(`{3,}|~{3,})")

# 同じ強さの要求が続くときは先頭のタグが有効。強さを変える文には個別のタグが要る。
ENDINGS = {
    "なければならない": "SHALL",
    "てはならない": "SHALL NOT",
    "ではならない": "SHALL NOT",
    "ないことが望ましい": "SHOULD NOT",
    "ことが望ましい": "SHOULD",
    "てもよい": "MAY",
    "でもよい": "MAY",
}


def check_tags(body):
    tag = TAG.match(body)
    if not tag:
        return "項目の先頭に有効な要求タグが必要です"
    active = tag[1]
    # コード例の句点や末尾の節参照を除き、規定された文末から要求の強さを読める場合だけ照合する。
    prose = re.sub(r"`[^`]*`", lambda m: m[0] if TAG.fullmatch(m[0]) else "…", body)
    for sentence in prose.split("。"):
        sentence = sentence.strip()
        if tag := TAG.match(sentence):
            active = tag[1]
        sentence = re.sub(r"（[^（）]*）$", "", sentence)
        for ending, required in ENDINGS.items():
            if sentence.endswith(ending):
                if active != required:
                    return f"「{ending}」に対応する [{required}] が必要です（現在は [{active}]）"
                break
    return None


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("documents", nargs="*", type=Path, default=DOCUMENTS)
    count = errors = 0
    for path in cli.parse_args().documents:
        items = 0
        fence = ""
        for number, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
            # 回路例などのコードブロックに現れる文字列は、仕様項目に数えない。
            if fence:
                if line.strip().startswith(fence) and not line.strip().strip(fence[0]):
                    fence = ""
                continue
            if marker := FENCE.match(line):
                fence = marker[1]
                continue
            if item := ITEM.match(line):
                items += 1
                if error := check_tags(item[2]):
                    print(f"{path}:{number}: {item[1]}: {error}", file=sys.stderr)
                    errors += 1
        if not items:
            print(f"{path}: 番号付きの仕様項目がありません", file=sys.stderr)
            errors += 1
        count += items
    print(f"要求タグを確認した仕様項目: {count} 件、エラー: {errors} 件")
    return int(bool(errors))


if __name__ == "__main__":
    sys.exit(main())
