# nsx-lang

nsx-lang は、ハードウェア記述言語 **NSX（Next Synthesis eXtended）** とそのコンパイラツールチェーンを独立に開発するプロジェクトです。NSXはNSLとの後方互換性を目指しています。[NSX言語仕様](specs/nsx-language-specification.md)・[互換性ガイド](specs/COMPATIBILITY_GUIDE.md)

## リポジトリ構成

| 場所 | 内容 |
| --- | --- |
| [specs/](specs/) | NSXの言語仕様とEBNF、[用語集](specs/Glossary.md)、[要求タグの表記](specs/RFC_2119.md)、[コマンドライン仕様案（nsx・nsxc）](specs/cli.md) |
| [specs/compliance/](specs/compliance/README.md) | 適合試験の手引き、検査スクリプト、[試験回路](specs/compliance/cases/)、[仕様番号と試験の対応表](specs/compliance/coverage.csv) |
| [.skills/](.skills/) | 仕様書のレビュー・編集と適合試験の文書レビューに使うスキル |
| [.github/workflows/](.github/workflows/) | 仕様の自動検査、貢献ルールの確認、緊急修正の開発ブランチへの反映 |
| [thrid_party/circt](thrid_party/circt) | CIRCTのGitサブモジュール |

## 仕様の検証

Python環境に Lark 1.3.1 をインストールし、リポジトリのルートで次のコマンドを実行します。1つ目は番号付き仕様項目の要求タグを、2つ目は仕様書のEBNFで試験回路を構文解析した結果を確認します。[GitHub Actionsの検査設定](.github/workflows/specification.yml)

```sh
python3 specs/compliance/check_spec_tags.py
python3 specs/compliance/check_syntax.py --syntax-only
```

## 貢献

変更内容を確認した担当者本人が、各コミットに `git commit -s` でサインオフしてください。件名には変更の作成に使ったモデルをすべて `[AI: モデル名]` の形式で列挙します。人間が作成し、AIをレビューだけに使った変更には `[AI: none]` を使います。[貢献ガイド](CONTRIBUTION.md)

GPT-6を使って言語仕様と適合試験を追加した初回コミットの例です。

```sh
git commit -s -m "Initial commit: NSX言語仕様と適合試験を追加 [AI: GPT-6]"
```

## ライセンス

[Apache License 2.0](LICENSE.md) · [NOTICE](NOTICE.md)
