# nsx-lang への貢献

コード、テスト、仕様書、文書を含むすべての変更は、次の手順で提出してください。

1. **関連するIssueを用意する。** 変更の目的に合うIssueがあればそれを使い、なければPRを開く前に作成してください。
2. **内容を確認し、各コミットにサインオフする。** 提出者本人が変更内容を確認し、各コミットに `git commit -s` で自分の `Signed-off-by` を付けてください。提出者は、作業内容と成果物が [LICENSE](LICENSE.md) および [NOTICE](NOTICE.md) に準拠していることを確認し、その責任を負います。
3. **Pull Request（PR）を開く。** PR本文に `関連 #123` のようにIssue番号を記載してください。デフォルトブランチ宛てのPRで、マージと同時にIssueを閉じる場合は `Closes #123` を使えます。変更の要点と確認結果を添えると、レビュアーが判断しやすくなります。
4. **PR作成者に応じて承認を受ける。** `@koyamanX` は、自分で作成したPRを、必須チェックの成功後に承認なしでマージできます。他の作成者のPRには、最新コミットに対する `@koyamanX` の承認が必要です。追加のpush後は再承認を受けてください。

## ブランチ運用

`master` はリリース用、`develop` は開発の統合用です。作業ブランチはPRの宛先から分岐し、`feature/<Issue番号>-<概要>` または `fix/<Issue番号>-<概要>` と名付けます。PRごとに1本作り、マージ後に削除してください。

```mermaid
flowchart LR
    feature["feature/*"] -->|機能追加PR| develop["develop"]
    fix["fix/*（通常修正）"] -->|修正PR| develop
    develop -->|リリースPR| master["master"]
    hotfix["fix/*（緊急修正）"] -->|修正PR| master
    master -.->|緊急修正後の自動PR| develop
```

リリースタグは修正版を含めて `master` に付けます。緊急修正の反映PRはGitHub Actionsが作成または再利用し、上記の承認手順に従ってマージします。`master` へのマージで作成するコミットにも、件名のAI表記とマージ担当者本人のサインオフが必要です。

### ブランチ保護

`master` と `develop` への変更には、全員がPRを使い、必須チェック `NSX contribution policy`・`NSX specification`・`NSX build and tests` を通します。強制pushとブランチ削除は全員に対して禁止します。[共通の保護ルール](.github/rulesets/protected-branches.json)

管理者は、リポジトリの **Settings → Rules → Rulesets → New ruleset → Import a ruleset** から、共通の保護ルールと承認ルールのJSONをそれぞれ読み込み、両方を **Active** にします。`@koyamanX` が自分のPRをマージする場合は、承認ルールのバイパスを使えます。他の作成者のPRでは、必須チェックが `@koyamanX` の承認を確認します。[承認ルール](.github/rulesets/code-owner-review.json)・[貢献チェック](.github/workflows/contribution.yml)・[仕様チェック](.github/workflows/specification.yml)・[ビルド・テスト](.github/workflows/build-and-test.yml)

## AIを使う場合

実装、テスト、文書作成、レビューにAIを利用できます。AIが作成・提案した内容も、提出者本人が提出前に読み、妥当性と提出する権利を確認してください。変更理由を説明し、レビューで指摘された問題に対応する責任は、人間の提出者が負います。

各コミットの件名（1行目）には、その変更内容の作成に使ったモデルを `[AI: モデル名]` の形式で記載してください。複数なら `[AI: モデルA, モデルB]`、変更内容をすべて人間が作成した場合は `[AI: none]` とします。

| AIレビューの結果 | 件名の表記 |
| --- | --- |
| 人間が書いた変更にAIがコメントしただけ | 元のコミットは `[AI: none]` のまま |
| AIが不具合を指摘し、人間が修正方法を考えて実装した | 修正コミットも `[AI: none]` |
| AIが示した具体的な修正案、コード、テスト、文案を採用した | 採用したコミットに `[AI: モデル名]` |

AIレビューを利用した場合も、提出者本人による内容確認と、PR作成者に応じた承認の手順を適用します。
