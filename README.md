# nsx-lang

nsx-lang は、ハードウェア記述言語 **NSX（Next Synthesis eXtended）** とそのコンパイラツールチェーンを独立に開発するプロジェクトです。NSXはNSLとの後方互換性を目指しています。[NSX言語仕様](specs/nsx-language-specification.md)・[互換性ガイド](specs/COMPATIBILITY_GUIDE.md)

## リポジトリ構成

| 場所 | 内容 |
| --- | --- |
| [specs/](specs/) | NSXの言語仕様とEBNF、[用語集](specs/Glossary.md)、[要求タグの表記](specs/RFC_2119.md)、[コマンドライン仕様案（nsx・nsxc）](specs/cli.md) |
| [specs/compliance/](specs/compliance/README.md) | 適合試験の手引き、[試験回路](specs/compliance/cases/)、[仕様番号と試験の対応表](specs/compliance/coverage.csv) |
| [specs/tools/](specs/tools/) | 仕様・適合試験の検査、対応表の生成、Leanの仕様ヘッダーの同期 |
| [.skills/](.skills/) | 仕様書のレビュー・編集と適合試験の文書レビューに使うスキル |
| [.github/workflows/](.github/workflows/) | 仕様の自動検査、貢献ルールの確認、緊急修正の開発ブランチへの反映 |
| [thrid_party/circt](thrid_party/circt) | CIRCTのGitサブモジュール |

## NSX方言からSystemVerilogを生成する

`nsx-opt` は、展開とビット幅の決定を終えた回路をMLIRで受け取ります。モジュールと端子は `hw.module` で表します。現在の入力形式は `.mlir` です。`.nsx`・`.nsl` からこのIRを生成するフロントエンドは未実装です。

| NSX方言の演算 | `--lower-nsx-to-circt` の変換 |
| --- | --- |
| `nsx.resize` | 広げるときは `hw.constant` と `comb.concat` でゼロ拡張し、狭めるときは `comb.extract` で下位ビットを取り出す。同じ幅なら入力をそのまま使う。 |
| `nsx.add`、`nsx.sub`、`nsx.mul`、`nsx.and`、`nsx.or`、`nsx.xor` | 対応する `comb` 演算に変換する。両オペランドと結果は同じ正のビット幅を持つ。 |
| `nsx.reg` | `seq.to_clock` と `seq.compreg.ce` に変換する。立ち上がりで書き込みが有効なら入力値を取り込み、それ以外は保持する。初期値とリセットを持たないレジスタに対応する。 |

サブモジュールで固定したCIRCTとLLVM/MLIRを使います。CIRCTのビルド手順に従って開発用ライブラリ、`mlir-tblgen`、`firtool` を用意し、リポジトリのルートで以下を実行します。ここではCIRCTのビルド先を `thrid_party/circt/build` としています。[CIRCTのビルド手順](thrid_party/circt/README.md#getting-started)

```sh
circt_build="$PWD/thrid_party/circt/build"
cmake -S . -B build -DCMAKE_PREFIX_PATH="$circt_build" -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure

build/nsx-opt --lower-nsx-to-circt test/datapath.mlir -o build/datapath.hw.mlir
"$circt_build/bin/firtool" --format=mlir --verilog build/datapath.hw.mlir -o build/datapath.sv
```

試験回路は4ビットの入力を8ビットに広げてから加算し、加算結果とその下位4ビットを出力します。CMakeの構成時にIcarus Verilog（`iverilog`、`vvp`）があれば、生成したSystemVerilogについて、両入力の全4096通りで組合せ出力とレジスタの更新・保持を検査します。[試験回路](test/datapath.mlir)・[テストベンチ](test/datapath_tb.sv)

## 仕様の検証

Python環境に Lark 1.3.1 をインストールし、リポジトリのルートで次のコマンドを実行します。GitHub Actionsでも、仕様項目の要求タグ、Leanヘッダーと仕様原文の一致、仕様書のEBNFに基づく試験回路の構文を検査します。[GitHub Actionsの検査設定](.github/workflows/specification.yml)

```sh
python3 specs/tools/check_spec_tags.py
python3 specs/tools/sync_lean_headers.py --check
python3 specs/tools/check_syntax.py --syntax-only
```

## 貢献

変更内容を確認した担当者本人が、各コミットに `git commit -s` でサインオフしてください。件名には変更の作成に使ったモデルをすべて `[AI: モデル名]` の形式で列挙します。人間が作成し、AIをレビューだけに使った変更には `[AI: none]` を使います。[貢献ガイド](CONTRIBUTION.md)

GPT-6を使って言語仕様と適合試験を追加した初回コミットの例です。

```sh
git commit -s -m "Initial commit: NSX言語仕様と適合試験を追加 [AI: GPT-6]"
```

## ライセンス

[Apache License 2.0](LICENSE.md) · [NOTICE](NOTICE.md)
