<!-- SPDX-License-Identifier: Apache-2.0 -->
# nsx-lang

nsx-lang は、ハードウェア記述言語 **NSX（Next Synthesis eXtended）** とそのコンパイラツールチェーンを独立に開発するプロジェクトです。NSXはNSLとの後方互換性を目指しています。[NSX言語仕様](specs/nsx-language-specification.md)・[互換性ガイド](specs/COMPATIBILITY_GUIDE.md)・[検証アーキテクチャ](specs/verification-architecture.md)

## リポジトリ構成

| 場所 | 内容 |
| --- | --- |
| [include/](include/)・[lib/](lib/)・[tools/](tools/) | 純フロントエンド（`NSXFrontend`）・CIRCTコード生成/トレース（`NSXCodeGen`）・整形（`NSXFormat`）・共通ドライバ/マニフェスト（`NSXDriver`）・方言/変換パス（`NSXDialect` / `NSXToCIRCT`）、およびツール（`nsx`・`nsxc`・`nsx-opt`） |
| [specs/](specs/) | NSX言語仕様とEBNF、[用語集](specs/Glossary.md)、[要求タグの表記](specs/RFC_2119.md)、[CLI仕様（nsx・nsxc）](specs/cli.md) |
| [specs/quint/](specs/quint/) | Quint ゴールデンモデルと仕様不変条件・ITFトレース検証（`specs/quint/items.txt`） |
| [specs/lean/](specs/lean/) | Lean 4 ライブラリ（`NSX.*`）・仕様項目普遍証明（`Items.*`）・`nsx-itf-check`・翻訳検証器 `nsx-tv` |
| [specs/traceability/](specs/traceability/) | 仕様・EBNF・CLI 全849項目（`NSX-*` 731件・`EBNF-*` 86件・`CLI-*` 32件）の要件トレーサビリティマトリクス（[rtm.json](specs/traceability/rtm.json)） |
| [specs/compliance/](specs/compliance/README.md) | 適合試験の手引き、[試験回路 1,376件](specs/compliance/cases/)、[CLI適合試験](specs/tools/check_cli.py)、[仕様番号と試験の対応表](specs/compliance/coverage.csv) |
| [specs/tools/](specs/tools/README.md) | 仕様・適合試験・RTMの検査（`check.py`・`rtm.py`）、デュアルアダプタ（`nsx_sv_adapter.py`・`nsx_quint_adapter.py`）、ヘッダー同期（`sync_spec_headers.py`・`sync_lean_headers.py`） |
| [test/](test/) | CMake/CTest統合テスト（[test/CMakeLists.txt](test/CMakeLists.txt)）、C++単体テスト（`nsx-unit-tests`）、複数ファイル・Verilator実行時検証（`test/multifile/`・`test/sim_runtime/`）、MLIR変換確認（`test/datapath.mlir`） |
| [scripts/env.sh](scripts/env.sh) | ローカル導入済みの CIRCT SDK（`firtool` / `circt-verilog`）・Lean 4・Quint・Python 仮想環境のパス設定 |
| [scripts/test_submodules.sh](scripts/test_submodules.sh) | `nsxc` ビルドからサブモジュール（`turboV`・`rv32x_dev`）の回帰試験までを一括実行するスクリプト |
| [.skills/](.skills/) | 仕様書のレビュー・編集と適合試験の文書レビューに使うスキル |
| [.github/workflows/](.github/workflows/) | 仕様の自動検査、ビルド・形式検証・適合試験・サブモジュール回帰試験、貢献ルールの確認、緊急修正の開発ブランチへの反映 |
| [third_party/circt](third_party/circt) | CIRCTのGitサブモジュール |
| [third_party/turboV](third_party/turboV)・[third_party/rv32x_dev](third_party/rv32x_dev) | 回帰検証対象の NSL RISC-V 実装サブモジュール |

## コンパイラとSystemVerilog生成

`build/nsxc` は `.nsx` / `.nsl` を入力として構文解析・意味解析・ビット幅推論を行い、`NSX.CoreIR`（`.core.json`）、適用仕様IDトレース（`.trace.json`）、および `nsx` MLIR方言を経由して CIRCT（`hw` / `comb` / `seq` / `sv`）と `firtool` 連携により SystemVerilog（`.sv`）を生成します。`build/nsx-opt` は展開とビット幅決定を終えた `nsx` 方言の `.mlir` を `--lower-nsx-to-circt` で CIRCT 方言へ変換します。

| NSX方言の演算 | `--lower-nsx-to-circt` の変換 |
| --- | --- |
| `nsx.resize` | 広げるときは `hw.constant` と `comb.concat` でゼロ拡張し、狭めるときは `comb.extract` で下位ビットを取り出す。同じ幅なら入力をそのまま使う。 |
| `nsx.add`、`nsx.sub`、`nsx.mul`、`nsx.and`、`nsx.or`、`nsx.xor` | 対応する `comb` 演算に変換する。両オペランドと結果は同じ正のビット幅を持つ。 |
| `nsx.reg` | 非同期リセット・同期リセット・有効イネーブル有無に応じて `seq.to_clock` と `seq.compreg.ce` / `seq.firreg` に変換する。 |

開発ツールチェーン環境（`source scripts/env.sh`）を有効にしたうえで、リポジトリのルートでビルドと試験、`nsxc` / `nsx-opt` の実行を行います。

```sh
source scripts/env.sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure

# .nsx からのコンパイル（CoreIR・仕様トレース・SystemVerilog生成と構文検査）
build/nsxc --emit-core-ir build/Acc.core.json --emit-trace build/Acc.trace.json \
  --output build/Acc.sv specs/compliance/cases/syntax/statements/main-book-Acc.nsx
circt-verilog --parse-only build/Acc.sv

# MLIR からの低レベル変換パス確認
build/nsx-opt --lower-nsx-to-circt test/datapath.mlir -o build/datapath.hw.mlir
firtool --format=mlir --verilog build/datapath.hw.mlir -o build/datapath.sv
```

試験回路 [datapath.mlir](test/datapath.mlir) と [datapath_tb.sv](test/datapath_tb.sv) は、4ビット入力を8ビットに拡張して加算する組合せ・順序回路を検査します。

## 仕様の検証と要件トレーサビリティ

仕様正本から Quint ゴールデンモデル、Lean 4 証明、コンパイラ実装、生成 `.sv` までの整合性および適合試験を次の手順で検証できます。

```sh
source scripts/env.sh

# 1. 仕様タグ・ヘッダー同期・EBNF構文検査
python3 specs/tools/check_spec_tags.py
python3 specs/tools/sync_spec_headers.py --check
python3 specs/tools/sync_lean_headers.py --check
python3 specs/tools/check_syntax.py --syntax-only

# 2. Lean 4 ライブラリ・普遍証明・ITFチェック・SystemVerilog翻訳検証（nsx-tv）
(cd specs/lean && lake build)
specs/lean/.lake/build/bin/nsx-itf-check build/Acc.core.json build/Acc_accComplianceTraceTest_0.itf.json
specs/lean/.lake/build/bin/nsx-tv --prove build/Acc.core.json build/Acc.sv build/Acc.trace.json --out-lean build/TV_Acc.lean

# 3. デュアル適合試験（SystemVerilog生成系 ＆ Quintゴールデンモデル系）
python3 specs/tools/check.py -j "$(nproc)" --timeout 60 specs/compliance/cases --adapter python3 specs/tools/nsx_sv_adapter.py
python3 specs/tools/check.py -j "$(nproc)" --timeout 60 specs/compliance/cases --adapter python3 specs/tools/nsx_quint_adapter.py

# 4. 849項目 要件トレーサビリティマトリクス（RTM）検査
python3 specs/tools/rtm.py --check --require-phase 5
```

## サブモジュール回帰テスト（turboV・rv32x_dev）

[scripts/test_submodules.sh](scripts/test_submodules.sh) を使うと、`nsxc` のビルドから `turboV`・`rv32x_dev` の SystemVerilog 生成・Verilator ビルド・実テスト実行までを一括で確認できます。

```sh
# nsxc のビルドから turboV (53 CTest) / rv32x_dev (riscv-tests 131件) の生成・検証まで一括実行
./scripts/test_submodules.sh

# Linux 5.11 + BusyBox UART 起動・対話シェル検証も含める場合
./scripts/test_submodules.sh --with-linux
```

## 貢献

変更内容を確認した担当者本人が、各コミットに `git commit -s` でサインオフしてください。件名には変更の作成に使ったモデルをすべて `[AI: モデル名]` の形式で列挙します。人間が作成し、AIをレビューだけに使った変更には `[AI: none]` を使います。[貢献ガイド](CONTRIBUTION.md)

GPT-6を使って言語仕様と適合試験を追加した初回コミットの例です。

```sh
git commit -s -m "Initial commit: NSX言語仕様と適合試験を追加 [AI: GPT-6]"
```

## ライセンス

[Apache License 2.0](LICENSE.md) · [NOTICE](NOTICE.md)
