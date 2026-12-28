<!-- SPDX-License-Identifier: Apache-2.0 -->
# CLI・LSP・`nsx.toml` マニフェスト リファレンス

本ページは、`specs/cli.md`（`CLI-*` 仕様項目）に基づく統合プロジェクトツール **`nsx`**（全12サブコマンド）、単体コンパイラ **`nsxc`**、LSP サーバ **`nsxd`**、およびパッケージマニフェスト **`nsx.toml`** の完全リファレンスです。

## 1. 統合 CLI `nsx` 全12サブコマンド一覧

すべてのサブコマンドは、正常完了時に終了コード **`0`**、検査・検証不合格やコンパイルエラー時に **`1`**、コマンドライン引数不正・マニフェスト不正・外部ツール未検出・入出力エラー時に **`2`** を返します（`CLI-3.0-001`〜`CLI-3.0-004`）。

| サブコマンド | 書式と主要オプション | 機能と関連仕様番号 |
| --- | --- | --- |
| **`nsx new`** | `nsx new <NAME>` | `<NAME>/nsx.toml` と `<NAME>/src/main.nsx` を生成する（直後に `nsx build` 可能：`CLI-1.0-001`）。 |
| **`nsx fmt`** | `nsx fmt [--check] [--lines START:END [FILE]]` | `build.sources` と `test.sources` を冪等整形する。`--check` は差分があれば終了コード `1`（`CLI-1.2-001`〜`007`）。 |
| **`nsx lint`** | `nsx lint [--deny-warnings] [--diagnostics-json FILE]` | 自パッケージの静的品質警告 `W5001`〜`W5005` を検査する（外部依存は警告対象外：`CLI-1.3-001`〜`006`）。 |
| **`nsx check`** | `nsx check [-O0\|-O1\|-O2\|--debug]` | 依存グラフをトポロジカル解決し、HDL を出力せずに構文・意味検査を実行する（`CLI-1.0-005`）。 |
| **`nsx build`** | `nsx build [-O0\|-O1\|-O2\|--debug] [--emit-debug-map FILE]` | 依存パッケージを含めてコンパイルし、`target/<package.name>.sv` を出力する（`CLI-1.0-006`）。 |
| **`nsx verify`** | `nsx verify [--top NAME] [--bound K] [--prove] [--wave FILE] [--emit-smt2 FILE] [--json] [FILE...]` | 暗黙安全性 `V6001`〜`V6005` を有界モデル検査（既定 `K=20`）または `--prove` k-帰納法で検証する。違反時は `.vcd`/`.json` 反例波形を出力可能（`CLI-1.4-001`〜`006`）。 |
| **`nsx sim`** | `nsx sim [--top NAME] [--max-cycles N] [--reset-cycles N] [--sim-stim FILE] [--wave FILE] [--fast] [--verilator PATH] [--compat strict\|nsl] [-I DIR] [-D NAME[=VAL]] [-U NAME] [--json] [FILE...]` | 4値サイクルシミュレーションを実行する。`--fast` 指定時は Verilator ネイティブバイナリを SHA-256 キャッシュ（`target/.cache/fast-sim/`）して高速実行する（`CLI-1.5-001`〜`003`, `009`）。 |
| **`nsx test`** | `nsx test [--filter PATTERN] [--max-cycles N] [--reset-cycles N] [-j\|--jobs N] [--coverage] [--coverage-json FILE] [--fast] [--verilator PATH] [--json]` | 自パッケージの `simulation` モジュールを自動検出して並列実行し、行・ガード・FSM状態/遷移カバレッジを集計する（`CLI-1.5-004`〜`009`）。 |
| **`nsx lec`** | ① `nsx lec <LHS> <RHS> [--top NAME] [--rhs-top NAME] [--compat ...] [--rhs-compat ...] [--bound K] [--prove] [--wave FILE] [--json]`<br>② `nsx lec --codegen [--top NAME] [--backend smt\|lean] [--nsx-tv PATH] [-O0\|-O1\|-O2\|--debug] [--json] [FILE...]` | ① 2つの NSX/NSL 回路間の論理等価検証（BMC / k-帰納法）。<br>② CoreIR と生成 SystemVerilog の翻訳等価検証（内蔵 SMT または Lean 4 `nsx-tv`：`CLI-1.6-001`〜`007`）。 |
| **`nsx diagram`** | `nsx diagram [--kind block\|fsm\|flow] [--format json\|svg\|mermaid] [--top NAME] [--output FILE] [--compat strict\|nsl] [-I DIR] [-D NAME[=VAL]] [FILE...]` | ソース位置情報付きの階層ブロック図・FSM状態遷移図・手続きフロー図を ELK JSON / SVG / Mermaid で出力する（`CLI-1.7-001`〜`004`）。 |
| **`nsx ppa`** | `nsx ppa [--top NAME] [--yosys PATH] [-O0\|-O1\|-O2\|--debug] [--compat strict\|nsl] [-I DIR] [-D NAME[=VAL]] [--json] [FILE...]` | Yosys 連携により総セル数・FFビット数・メモリビット数・NSX信号名に逆対応付けした最大組み合わせ論理段数を見積もる（`CLI-1.8-001`〜`004`）。 |
| **`nsx mcp`** | `nsx mcp [--help \| -h]` | 標準入出力上で JSON-RPC 2.0 準拠の MCP サーバを起動し、仕様検索と回路解析・検証の7ツールを公開する（`CLI-1.9-001`〜`004`）。 |

## 2. コンパイラ `nsxc` オプション一覧

`nsxc [OPTIONS] FILE...` は1個以上の `.nsx` / `.nsl` ファイルを指定順に単一のコンパイル単位として処理します（`CLI-2.0-001`〜`CLI-2.0-012`）。

### 回路設定オプション（`nsx.toml` の `build.options` にも指定可能な9項目）

| オプション | 指定可能な値 | 既定値 | 説明 |
| --- | --- | --- | --- |
| `--clock-edge` | `rising`, `falling` | `rising` | 同期動作の有効クロックエッジ |
| `--reset-polarity` | `active-high`, `active-low` | `active-high` | リセット有効極性（`1` 有効 / `0` 有効） |
| `--reset-mode` | `async`, `sync` | `async` | 非同期リセット / 同期リセット |
| `--clock-name` | 有効な識別子 | `m_clock` | 通常モジュールに自動生成するクロック端子名 |
| `--reset-name` | 有効な識別子 | `p_reset` | 通常モジュールに自動生成するリセット端子名 |
| `--target` | `synth`, `sim` | `synth` | 合成向け（`simulation` 除外） / シミュレーション向け出力 |
| `--compat` | `strict`, `nsl` | `strict` | 厳格な NSX 1.0 仕様 / NSL 後方互換モード |
| `-O0`, `-O1`, `-O2` | 単一フラグ | `-O2` | コード生成の最適化レベル（複数指定時は後勝ち） |
| `--debug` | 単一フラグ | 無効 | デバッグ出力モードを有効化（最適化レベルを `-O0` に設定し、HDL 出力時に `.debug.json` デバッグシンボルマップを自動出力） |

### 入出力・前処理・IR 補助オプション

| オプション | 説明 |
| --- | --- |
| `--output FILE` | 生成 SystemVerilog の出力パス（複数ファイル入力時は必須） |
| `--check` | HDL を生成せず構文・意味検査のみ実行（`--output` との併用は不可） |
| `-E` | 前処理のみを実行し、展開後のソースを出力 |
| `-I DIR`, `-D NAME[=VAL]`, `-U NAME` | `#include` 探索パス追加、マクロ定義（値省略時は `1`）、マクロ解除 |
| `--top NAME` | 対象トップモジュール名（省略時は最終モジュール） |
| `--emit-debug-map FILE` | デバッグシンボルマップ JSON の出力先を指定 |
| `--emit-debug-sv FILE` | StructuredIR から 1対1 ビヘイビアデバッグ SystemVerilog を出力（`-` で標準出力、`nsxc` 専用） |
| `--emit-debug-sv-decl FILE` | 1対1 デバッグ SystemVerilog の宣言部のみを出力（`-` で標準出力、`nsxc` 専用） |
| `--emit-structured-ir FILE` | 平坦化前の StructuredIR JSON を出力（`-` で標準出力、`nsxc` 専用） |
| `--emit-core-ir FILE` | 確定済み CoreIR JSON を出力 |
| `--emit-mlir FILE` / `--emit-hw-mlir FILE` | 下位変換前の NSX MLIR / CIRCT HW・Comb・Seq MLIR を出力 |
| `--emit-trace FILE` | 適用された要件番号のトレーサビリティ JSON を出力 |
| `--emit-smt2 FILE` | `QF_ABV` SMT-LIB2 遷移系を出力 |
| `--diagnostics-json FILE` | Diagnostic 1.0 スキーマの診断配列を JSON 出力 |
| `--firtool PATH` | 使用する `firtool` 実行ファイルのパスを指定 |

## 3. Language Server `nsxd`

```sh
nsxd [--stdio] [--log-stderr] [--version] [--help]
```

`nsxd` は標準入出力（JSON-RPC 2.0 / LSP 3.17）で動作する公式 Language Server です。エラー回復付きパーサと `SemanticIndex` により、編集中で構文エラーが残っているファイルでもリアルタイム診断（`spec_id` と Fix-it 付き）、解決済みビット幅 `W=(T,V,S)` ホバー、定義ジャンプ、参照検索、シンボル一括リネーム、補完、および `nsx fmt` ベースのドキュメント/範囲フォーマットを提供します。

## 4. `nsx.toml` 1.0 マニフェストスキーマ（`CLI-1.1-001`〜`CLI-1.1-009`）

```toml
[package]
name = "uart_subsystem"
version = "1.0.0"
edition = "1.0"

[build]
sources = ["src/uart_ctrl.nsx", "src/top.nsx"]
top = "UartSubsystemTop"
options = ["--reset-polarity", "active-low", "--reset-mode", "sync"]

[test]
sources = ["tests/tb_uart_subsystem.nsx"]

[dependencies]
nsx_std_fifo = { path = "../stdlib/fifo" }
nsx_std_io = { path = "../stdlib/io" }
# Git リポジトリ依存の場合は tag または rev の一方を指定:
# common_bus = { git = "https://example.com/common_bus.git", tag = "v1.0.0" }
```

| キー | 必須 | 型・制約 | 説明 |
| --- | --- | --- | --- |
| `package.name` | 必須 | 空でない文字列 | パッケージ識別名および `target/<name>.sv` の出力ベース名 |
| `package.version` | 任意 | 空でない文字列（既定 `"0.1.0"`） | パッケージバージョン |
| `package.edition` | 任意 | `"1.0"`（既定 `"1.0"`） | NSX 言語エディション（NSX 1.0 では `"1.0"` のみ受理） |
| `build.sources` | 必須 | 空でない文字列1個以上の配列 | 合成対象ソースの相対パス（配列順がコンパイル順） |
| `build.top` | 任意 | 有効な NSX 識別子 | `nsx check` / `nsx build` 等での既定トップモジュール |
| `build.options` | 任意 | 文字列配列（既定 `[]`） | 上記「回路設定9項目」のみ指定可（未知のキー・オプションはエラー） |
| `test.sources` | 任意 | 空でない文字列1個以上の配列 | テストベンチ専用ソース（`build`/`check` の合成対象から分離し、`fmt`/`sim`/`test` に含める） |
| `dependencies.<pkg>` | 任意 | インラインテーブル | `{ path = "DIR" }`、`{ git = "URL", tag = "TAG" }`、`{ git = "URL", rev = "REV" }` のいずれか。依存先の `package.name` は `<pkg>` と一致必須。循環依存はエラー。 |
