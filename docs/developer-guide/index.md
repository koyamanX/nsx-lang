<!-- SPDX-License-Identifier: Apache-2.0 -->
# 開発者ガイド

`nsx-lang` のコンパイラ・ツールチェーン・仕様・Web Studio・ドキュメントの開発および貢献に参加するためのガイドです。詳細な貢献ポリシーは [CONTRIBUTION.md](https://github.com/koyamanX/nsx-lang/blob/develop/CONTRIBUTION.md) を参照してください。

## リポジトリのディレクトリ構造

```text
nsx-lang/
├── include/nsx/        # C++ 公開ヘッダ（Frontend / Lint / Verify / Sim / Diagram / LSP / Driver）
├── lib/                # C++ ライブラリ実装（構文解析・型検査・CIRCT/Debug SV 生成・Bitwuzla 検証等）
├── tools/              # 実行バイナリ（nsx / nsxc / nsxd / nsx-opt / nsx-wasm）
├── stdlib/             # 標準ハードウェア IP ライブラリ（fifo / arbiter / sram / sync / io）
├── packages/ui/        # 共通可視化 UI（@nsx/ui：回路図・波形・3方向クロスプローブ）
├── wasm/               # ブラウザ向け WebAssembly エンジン（@nsx/wasm）
├── web/                # ゼロインストール Web Studio（@nsx/web-studio）
├── docs/               # VitePress 多言語公式ドキュメント（@nsx/docs：JA / EN / ZH）
├── editors/            # エディタ統合（VS Code 拡張 vscode-nsx / Vim / Neovim / Emacs）
├── .skills/            # AI エージェント向けスキル定義（nsx-design / nsx-spec-review）
├── cmake/ & packaging/ # CMake / CPack 配布パッケージ設定・AI プラグイン・第三者ライセンス表記
├── specs/              # 言語/CLI/JSON 仕様書・Quint モデル・Lean 4 証明・適合試験・RTM
├── test/               # CTest 単体・統合・E2E テストスイート
└── scripts/            # 開発環境構築（env.sh）・Pages ビルド・サブモジュール回帰スクリプト
```

## 貢献の手順（`CONTRIBUTION.md` 要約）

コード、テスト、仕様書、ドキュメントを含むすべての変更は、以下の手順で提出してください。

1. **関連する Issue を用意する**: 変更の目的に合う Issue があればそれを使い、なければ PR を開く前に作成します。
2. **ライセンス準拠の確認とサインオフ（`git commit -s`）**: 提出者本人が変更内容を確認し、[LICENSE.md](https://github.com/koyamanX/nsx-lang/blob/develop/LICENSE.md)（Apache-2.0）および [NOTICE.md](https://github.com/koyamanX/nsx-lang/blob/develop/NOTICE.md)（独立クリーンルーム実装方針）に準拠していることを確認のうえ、すべてのコミットへ本人の `Signed-off-by: 氏名 <メールアドレス>` を付与します。
3. **Pull Request（PR）を開く**: PR 本文に `関連 #123`（またはマージと同時に閉じる場合は `Closes #123`）と変更の要点・検証結果を記載します。
4. **必須チェックと承認**: 必須 CI チェック（`NSX contribution policy`・`NSX specification`・`NSX build and tests`）を通過し、最新コミットに対するレビュー承認を受けてマージします。

## ブランチ運用と保護ルール

- **`master`**: リリース用ブランチ（リリースタグは修正版を含め `master` に付与）。
- **`develop`**: 開発統合用ブランチ。
- **作業ブランチ**: PR の宛先ブランチから PR ごとに 1 本作成し、`feature/<Issue番号>-<概要>` または `fix/<Issue番号>-<概要>` と命名します（マージ後に削除）。
- `master` および `develop` への直接 push・強制 push・ブランチ削除は全員に対して禁止されています。

```text
feature/<id>-<slug>  ──(機能追加 PR)──▶  develop  ──(リリース PR)──▶  master
fix/<id>-<slug>      ──(通常修正 PR)──▶  develop
fix/<id>-<slug>      ──(緊急修正 PR)──────────────────────────────▶  master
                                         develop ◀──(自動同期 PR)──  master
```

## AI を利用する場合のルール

実装・テスト・文書作成・レビューに AI を利用できますが、提出前に必ず人間の提出者本人が内容・妥当性・提出権利を確認し、変更理由の説明とレビュー指摘への対応責任を負います。

各コミットの件名（1行目）の先頭には、変更内容の作成に使ったモデル名を **`[AI: モデル名]`** の形式で記載します（複数モデルはカンマ区切り `[AI: モデルA, モデルB]`、すべて人間が作成した場合は **`[AI: none]`**）。

| AI の関与内容 | コミット件名の表記 |
| --- | --- |
| 人間が書いた変更に AI がレビューコメントしただけ | 元のコミットは `[AI: none]` のまま |
| AI が不具合を指摘し、人間が修正方法を考えて実装した | 修正コミットも `[AI: none]` |
| AI が示した具体的な修正案・コード・テスト・文案を採用した | 採用したコミットに `[AI: モデル名]` |

### ローカル検証の基本コマンド

```sh
source scripts/env.sh
cmake --build build -j 2
ctest --test-dir build --output-on-failure
```

ローカルビルド環境の構築手順と各レイヤのテスト手順は、[GitHub リポジトリの README.md](https://github.com/koyamanX/nsx-lang/blob/develop/README.md) を参照してください。
