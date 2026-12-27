<!-- SPDX-License-Identifier: Apache-2.0 -->
# `specs/tools/` スクリプト一覧

`specs/tools/` 配下のスクリプトは、以下の 3 つの役割に分類される。

## 1. 適合試験ランナー・アダプタ

| ファイル | 役割 |
| --- | --- |
| [check.py](check.py) | `.nsx` 適合試験ディレクティブのリンタ（`--lint`）および並列実行ランナー（`--adapter` / `--actual` / `-j` / `--report`） |
| [check_cli.py](check_cli.py) | `nsx` / `nsxc` の全 53 項目の CLI 仕様（`CLI-*`）を検証する実行型適合試験（CTest `nsx_cli_compliance` から実行） |
| [nsx_sv_adapter.py](nsx_sv_adapter.py) | `check.py` 用アダプタ：`build/nsxc` → `circt-verilog --parse-only` → Lean `nsx-tv`（翻訳検証およびサイクル模擬） |
| [nsx_quint_adapter.py](nsx_quint_adapter.py) | `check.py` 用アダプタ：`build/nsxc --emit-core-ir` の CoreIR JSON から Quint 模擬モジュールを生成し `quint test` で検証 |
| [nsx_sim_adapter.py](nsx_sim_adapter.py) | `check.py` 用アダプタ：CoreIR 4値サイクルシミュレータ `NSXSim` でコンパイル診断・端子・サイクル模擬・イベントを検証 |

## 2. 仕様書・EBNF・カバレッジ検査

| ファイル | 役割 |
| --- | --- |
| [check_spec_tags.py](check_spec_tags.py) | 仕様書（`nsx-language-specification.md` / `COMPATIBILITY_GUIDE.md` / `cli.md`）の RFC 2119 タグ・アンカー形式・文体検査 |
| [check_syntax.py](check_syntax.py) | 仕様書内の `EBNF-*` ブロックと `reserved-words.csv` から Lark パーサーを生成し、全 `.nsx` 適合試験を構文検証（前処理部は `nsxc -E` / `Preprocessor.cpp` を利用） |
| [coverage.py](coverage.py) | 仕様項目・適合試験・注記を突合し、`specs/compliance/coverage.csv` を生成 |

## 3. RTM・ヘッダー同期

| ファイル | 役割 |
| --- | --- |
| [rtm.py](rtm.py) | 全 870 仕様項目・Quint・Lean・コンパイラ（`include/`・`lib/`・`tools/`）・適合試験・`.trace.json` の要件トレーサビリティマトリクス（[rtm.json](../traceability/rtm.json)）を生成（`--write`）および検証（`--check`） |
| [sync_spec_headers.py](sync_spec_headers.py) | Lean 4（`specs/lean/Items/`）と Quint（`specs/quint/items/`）の仕様原文ヘッダーコメントを仕様正本と同期・検査（`--check`） |
| [sync_lean_headers.py](sync_lean_headers.py) | Lean ヘッダー同期のみを呼び出す互換ラッパー CLI |
