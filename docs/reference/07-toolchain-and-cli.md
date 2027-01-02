<!-- SPDX-License-Identifier: Apache-2.0 -->
# 8. ツールチェーンと `nsx.toml` リファレンス

この章では、NSX（基本仕様およびモダン NSX）ツールチェーン一式（プロジェクト設定 `nsx.toml`、統合コマンド `nsx`、単体コンパイラ `nsxc`、Language Server `nsxd`、AI 連携 `nsx mcp`、および診断コード体系）の使い方をまとめます。

## プロジェクトマニフェスト `nsx.toml`

`nsx` サブコマンドはカレントディレクトリから上位へ `nsx.toml` を自動探索します。

### 設定キー一覧

| キー | 型・必須 | 説明 |
| --- | --- | --- |
| `package.name` | 文字列（必須） | パッケージ名。`nsx build` の出力ファイル名 `target/<name>.sv` と依存解決名に使用 |
| `package.version` | 文字列（任意） | バージョン文字列（既定 `"0.1.0"`） |
| `package.edition` | 文字列（任意） | 言語エディション（`"1.0"` または `"1.1"`、省略時既定 `"1.0"`、`nsx new` は `"1.1"` を生成） |
| `build.sources` | 文字列配列（必須） | 合成対象 `.nsx` ファイル一覧（配列順がコンパイル順） |
| `build.top` | 文字列（任意） | 既定のトップモジュール名 |
| `build.options` | 文字列配列（任意） | 回路・ビルド設定フラグ（下表の10項目のみ許可） |
| `test.sources` | 文字列配列（任意） | テストベンチ `.nsx` ファイル一覧（`nsx build` からは分離、`nsx fmt` / `nsx sim` / `nsx test` に含む） |
| `dependencies.<pkg>` | インラインテーブル（任意） | `{ path = "../dir" }` または `{ git = "URL", tag = "v1.1.0" }` / `{ git = "URL", rev = "SHA" }`（モダン NSX では `pub` / `import` で参照） |

### `build.options` で指定できる回路設定

| オプション | 指定値 | 既定値 | 説明 |
| --- | --- | --- | --- |
| `--clock-edge` | `rising` \| `falling` | `rising` | 有効クロックエッジ |
| `--reset-polarity` | `active-high` \| `active-low` | `active-high` | リセット極性 |
| `--reset-mode` | `async` \| `sync` | `async` | 非同期 / 同期リセット |
| `--clock-name` | 任意の識別子 | `m_clock` | 暗黙クロック端子名 |
| `--reset-name` | 任意の識別子 | `p_reset` | 暗黙リセット端子名 |
| `--target` | `synth` \| `sim` | `synth` | 合成向け / シミュレーション向け |
| `--compat` | `strict` \| `nsl` | `strict` | NSX 厳格モード / NSL 後方互換モード |
| `--edition` | `1.0` \| `1.1` | `1.0` | 適用する言語エディション（`package.edition` より優先） |
| `-O0` / `-O1` / `-O2` | 最適化レベル | `-O2` | SystemVerilog 生成の最適化レベル（`-O0` は 1:1 デバッグ SV） |
| `--debug` | フラグ | オフ | 最適化時もデバッグ可視性・マップ情報を保持 |

### `nsx.toml` 記述例

```toml
[package]
name = "my_acc"
version = "0.1.0"
edition = "1.1"

[build]
sources = ["src/step_acc.nsx"]
top = "StepAcc"
options = ["--reset-polarity", "active-low", "--reset-mode", "sync"]

[test]
sources = ["tests/tb_step_acc.nsx"]

[dependencies]
# common_ip = { path = "../common_ip" }
```

## 統合プロジェクトツール `nsx` 全サブコマンド

| サブコマンド | 主なオプション | 用途と終了コード |
| --- | --- | --- |
| `nsx new <NAME>` | — | 新規プロジェクト（`edition = "1.1"` の `nsx.toml` + `src/main.nsx`）を雛形生成 |
| `nsx fmt` | `--check`, `--build-only`, `--lines START:END [FILE]` | `build.sources` と `test.sources` を標準書式に整形（`--build-only` で `build.sources` のみ対象、`--check`: `0`=差分なし, `1`=差分あり, `2`=エラー） |
| `nsx check` | `-O0`, `-O1`, `-O2`, `--debug` | 出力を生成せず構文・意味・ビット幅・確定競合を高速検査 |
| `nsx lint` | `--deny-warnings`, `--diagnostics-json FILE` | 静的品質検査 `W5001`〜`W5005`（`--deny-warnings` で警告を終了コード `1` として扱う） |
| `nsx verify` | `--top NAME`, `--bound K`, `--prove`, `--wave FILE`, `--emit-smt2 FILE`, `--json` | 内蔵 Bitwuzla による BMC / k-帰納法安全性証明（`0`=安全/証明済, `1`=違反/未確定, `2`=実行不可） |
| `nsx sim` | `--top NAME`, `--max-cycles N`, `--reset-cycles N`, `--sim-stim FILE`, `--wave FILE`, `--fast`, `--verilator PATH`, `--json` | 4値サイクルシミュレーション実行（`.vcd` / `.json` 波形、`--fast` で Verilator 高速実行） |
| `nsx test` | `--filter PAT`, `--max-cycles N`, `--reset-cycles N`, `-j N`, `--coverage`, `--coverage-json FILE`, `--fast`, `--json` | パッケージ内全 `simulation` テストを並列実行し、行・ガード・FSM カバレッジを集計 |
| `nsx build` | `-O0`, `-O1`, `-O2`（既定）, `--debug`, `--emit-debug-map FILE`, `--emit-nsl [FILE]` | `target/<package.name>.sv` へ SystemVerilog を生成（`--emit-nsl` 指定時は純粋 NSL ソースも出力） |
| `nsx lec` | `<LHS> <RHS> [--prove] [--wave FILE]`, `--codegen [--backend smt\|lean]` | 2回路間（NSL → NSX 移行やリファクタ前後）の論理等価性証明、または生成 HDL の翻訳検証 |
| `nsx diagram` | `--kind block\|fsm\|flow`, `--format json\|svg\|mermaid`, `--top NAME`, `-o` / `--output FILE` | 階層ブロック図・FSM 状態遷移図・手続きフロー図を生成 |
| `nsx ppa` | `--top NAME`, `--yosys PATH`, `-O0\|-O1\|-O2\|--debug`, `--keep-dsp`, `--json` | Yosys 連携でゲート数・DSP 数（`--keep-dsp`）・FF/メモリビット数・最大論理段数（NSX 信号逆対応付き）を見積もり |
| `nsx mcp` | `--help` | AI コーディングエージェント向け MCP（JSON-RPC 2.0 / stdio）サーバを起動 |
| `nsx update` | `--check`, `--yes` / `-y`, `--version TAG`, `--install-type TYPE`, `--json` | 導入種別（`deb`/`rpm`/`archive`/`source`）を自動判定し、最新リリースを SHA-256 検証付きで更新（`0`=最新/更新完了, `1`=拒否/検証失敗, `2`=実行不可） |

### よく使うワークフローコマンド集

```sh
# 1. 開発中の標準検証ループ（整形 → 検査 → Lint → 無限証明 → カバレッジ付きテスト）
nsx fmt --check && nsx check && nsx lint --deny-warnings && nsx verify --prove && nsx test --coverage

# 2. 合成向けビルドとデバッグ向けビルド
nsx build                     # target/<name>.sv（-O2 最適化）
nsx build -O0 --debug         # target/<name>.sv + target/<name>.debug.json（1:1 デバッグ）

# 3. リファクタリング前後・NSL 移行時の等価性証明
nsx lec old_ctrl.nsl new_ctrl.nsx --prove --wave diff.vcd
nsx lec --codegen

# 4. 回路構造図と早期 PPA 見積もり
nsx diagram --kind fsm --format mermaid --top FsmProcDemo
nsx ppa --top StepAcc
```

## 単体コンパイラ `nsxc` と Language Server `nsxd`

### `nsxc`（マニフェスト不要の単体コンパイラ）

単体ファイルや Makefile / CMake 連携で直接呼び出す場合に使用します。

```sh
nsxc --check src/step_acc.nsx                           # 検査のみ
nsxc -E -I include -D DATA_W=16 src/step_acc.nsx        # プリプロセス展開結果を表示
nsxc --compat nsl --output out.sv legacy.nsl            # NSL 互換モードで変換
nsxc --edition 1.1 --emit-nsl out.nsl src/main.nsx      # モダン NSX を純粋 NSL へ脱糖出力
nsxc -O0 --debug --output dbg.sv src/step_acc.nsx       # デバッグ出力 + dbg.debug.json
nsxc --diagnostics-json diag.json --check src/main.nsx  # 診断を JSON 出力
```

### `nsxd`（LSP 3.17 Language Server）

エディタ（VS Code `vscode-nsx`・Neovim・Vim・Emacs）から起動され、リアルタイム診断・Lint・ビット幅ホバー・定義ジャンプ・参照検索・リネーム・保存時整形を提供します。

```sh
nsxd --stdio               # 標準入出力 JSON-RPC モード（既定）
nsxd --stdio --log-stderr  # サーバ内部ログを stderr へ出力（エディタ連携デバッグ用）
```

### `nsx mcp`（AI エージェント向け 7 ツール）

`nsx mcp` は追加ランタイム不要で以下の 7 ツールを公開します（共通入力として `manifest_dir`・`path`・インライン `source`・複数仮想ファイル `files` を受理）：

- `nsx_spec_lookup`：言語仕様・EBNF・CLI 仕様の全項目を仕様番号・キーワードで即時検索
- `nsx_check` / `nsx_lint`：構造化診断（`spec_id`・Fix-it 修正候補付き）を返却
- `nsx_verify`：BMC / k-帰納法証明（`prove: true`）と反例波形 JSON を返却
- `nsx_test`：4値シミュレーション実行・カバレッジ集計・波形 JSON を返却
- `nsx_diagram` / `nsx_ppa`：構造図（`block`/`fsm`/`flow`）と Yosys PPA 見積もりを返却

## 診断コード体系と代表的な対処

全 65 件の診断・エラーコード（`E1000`〜`E5003`・`W1010`/`I1010`/`H1010`・`W5001`〜`W5005`・`V6000`〜`V6203`）、CLI 終了コード、JSON スキーマ、および Before/After 修正例の詳細は **[第9章：診断コード・エラーコード一覧](./08-diagnostics-and-error-codes.md)** を参照してください。

| コード帯 | 検査段階 | 代表例と対処方法 |
| --- | --- | --- |
| `E1xxx` | 字句・前処理 | リテラル書式誤り、`#include` ファイル未検出（`-I` またはパス確認） |
| `E2xxx` | 構文解析 | セミコロン・括弧漏れ、予約語衝突（`E2002`）、ブロック先頭以外の宣言 |
| `E3xxx` | `generate` 展開 | ループ上限超過（`E3001`）、条件への実行時信号混入（`E3002`） |
| `E4xxx` | 意味・幅・確定競合 | `reg` キャスト初期値（`E4010`）、重複/未宣言（`E4020`/`E4021`）、無条件二重書込み（`E4031` `wire` / `E4032` `reg` / `E4033` `mem`） |
| `W5001` | Lint（未使用） | 未参照の `wire` / `reg` / `mem` / `proc_name` / `state_name` を削除 |
| `W5002` | Lint（未駆動/未書込） | 未駆動の `wire`/`output` を駆動、定数 `reg` を `wire` / `param_int` へ変更 |
| `W5003` | Lint（幅切り捨て・符号） | `wire idx[IDX_W];` で明示スライス、または `W'(...)` / `W#(...)` で明示幅変換 |
| `W5004` | Lint（FSM 到達性） | 到達不能・脱出不能状態を解消。`goto` 分岐は `if / else if / else` で記述 |
| `W5005` | Lint（組合せループ） | 組合せ循環経路に `reg`（`:=`）を挿入して同期境界で分割 |
| `V6001` | 形式検証（`reg` 競合） | 同一 `reg` への複数更新を単一 `alt` または排他 `if / else if` へ集約 |
| `V6002` | 形式検証（FSM 競合） | 同一サイクルの複数 `goto` 条件を排他化 |
| `V6003` | 形式検証（`mem` 衝突） | 同一アドレスへの同時書込みを `alt` / `if-else` で調停 |
| `V6004` | 形式検証（`mem` 範囲外） | 添字を `ADDR_W` へ明示スライス、または `addr < DEPTH` ガードを追加 |
| `V6005` | 形式検証（多重駆動） | 同一 `wire` / `output` への同時異値駆動を `alt` / `if-else` へ統合 |
