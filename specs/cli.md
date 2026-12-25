<!-- SPDX-License-Identifier: Apache-2.0 -->
# NSX CLI仕様

`nsx` はプロジェクトの作成・整形・検査・ビルドを行う。`nsxc` は1個以上の `.nsl`・`.nsx` ファイルを入力とし、SystemVerilogを生成する。

## 1. プロジェクトツール `nsx`

| コマンド | 動作 |
| --- | --- |
| `nsx new NAME` | `NAME/nsx.toml` と `NAME/src/main.nsx` を生成する。`package.name` は `NAME` とし、生成直後に `nsx build` できるプロジェクトを作る。 |
| `nsx fmt` | 自パッケージの `build.sources` および `test.sources` の各ファイルを重複なく整形し、差分のあるファイルだけを書き戻す。 |
| `nsx fmt --check` | 自パッケージの整形対象のうち差分のあるファイル名を表示する。ファイルは書き換えない。 |
| `nsx lint [OPTIONS]` | 依存グラフから解決したコンパイル単位を解析し、自パッケージの静的品質検査（`W5001`〜`W5005`）を実行する。 |
| `nsx check` | 依存グラフから解決した `build.sources` 列、`build.top`、および `build.options` を使って `nsxc --check` 相当の構文・意味検査を行う。 |
| `nsx build` | `nsx check` と同じソース順・回路設定でコンパイルし、`target/<package.name>.sv` を生成する。 |

- <a id="cli-1.0-001"></a>**CLI-1.0-001** `[SHALL]` `nsx new NAME` は、`package.name` を `NAME`、`build.sources` を `["src/main.nsx"]` とした `NAME/nsx.toml` および `NAME/src/main.nsx` を生成し、生成直後に `nsx build` が成功するプロジェクトを作成しなければならない。
- <a id="cli-1.0-002"></a>**CLI-1.0-002** `[SHALL]` `nsx fmt` は、自パッケージの `build.sources` と `test.sources` に列挙された各ファイルを出現順に重複なく整形し、整形前後で差分のあるファイルだけを書き戻さなければならない。
- <a id="cli-1.0-003"></a>**CLI-1.0-003** `[SHALL]` `nsx fmt --check` は、整形差分のある対象ファイル名を表示しなければならない。
- <a id="cli-1.0-004"></a>**CLI-1.0-004** `[SHALL NOT]` `nsx fmt --check` は、対象ファイルを書き換えてはならない。
- <a id="cli-1.0-005"></a>**CLI-1.0-005** `[SHALL]` `nsx check` は、依存グラフから解決した `build.sources` 列、`build.top`、および `build.options` を用いて `nsxc --check` 相当の構文・意味検査を実行しなければならない。
- <a id="cli-1.0-006"></a>**CLI-1.0-006** `[SHALL]` `nsx build` は、`nsx check` と同じソース順および回路設定でコンパイルし、`target/<package.name>.sv` を生成しなければならない。
- <a id="cli-1.0-007"></a>**CLI-1.0-007** `[SHALL]` `nsx` の `fmt`・`lint`・`check`・`build` は、カレントディレクトリから親方向に探索して最初に見つけた `nsx.toml` を使用し、見つからない場合はエラーを報告しなければならない。
- <a id="cli-1.0-008"></a>**CLI-1.0-008** `[SHALL]` `nsx` は、各マニフェスト内の相対パスをその `nsx.toml` のあるディレクトリを基準として解決し、`target/` 出力先をルートパッケージの `nsx.toml` のあるディレクトリを基準として解決しなければならない。
- <a id="cli-1.0-009"></a>**CLI-1.0-009** `[SHALL NOT]` `nsx fmt` および `nsx fmt --check` は、`dependencies` で参照された外部依存パッケージのファイルを検査または書き換えてはならない。

### 1.1 マニフェスト

| キー | 型 | 意味 |
| --- | --- | --- |
| `package.name` | 文字列、必須 | パッケージ名。生成する `.sv` のベース名および依存解決の識別名に使う。 |
| `package.version` | 文字列、省略可 | パッケージのバージョン文字列。省略時は `"0.1.0"` とし、指定時は空でない文字列とする。 |
| `package.edition` | 文字列、省略可 | 言語エディション。省略時は `"1.0"` とし、NSX 1.0 では `"1.0"` のみを受理する。 |
| `build.sources` | 文字列の配列、必須 | 1個以上の合成対象ソースファイルのパス。パッケージ内のコンパイル順となる。 |
| `build.top` | 文字列、省略可 | 対象トップモジュール名（有効な NSX 識別子）。指定時は `nsx check`・`nsx build` で `--top` として適用する。 |
| `build.options` | 文字列の配列、省略可 | 第2節の回路設定をコマンドラインと同じ引数単位で記述する。省略時は空配列とする。 |
| `test.sources` | 文字列の配列、省略可 | 1個以上のテストベンチ用ソースファイルのパス。`build.sources` の合成対象とは分離し、`nsx fmt` の整形対象に含める。 |
| `dependencies.<pkg>` | インラインテーブル、省略可 | 依存パッケージ `<pkg>` の取得元。`{ path = "DIR" }`、`{ git = "URL", tag = "TAG" }`、または `{ git = "URL", rev = "REV" }` で指定する。 |

```toml
[package]
name = "counter"
version = "0.1.0"
edition = "1.0"

[build]
sources = ["src/main.nsx"]
top = "Counter"
options = ["--reset-polarity", "active-low", "--reset-mode", "sync"]

[test]
sources = ["tests/tb_counter.nsx"]
```

このプロジェクトの `nsx build` は、プロジェクトルートから次のコマンドを実行するのと同じHDLを `target/counter.sv` に生成する。

```sh
nsxc --reset-polarity active-low --reset-mode sync --top Counter --output target/counter.sv src/main.nsx
```

- <a id="cli-1.1-001"></a>**CLI-1.1-001** `[SHALL]` `nsx` は、マニフェストの必須キー `package.name`（空でない文字列）を検証し、生成する `.sv` のベース名に使用しなければならない。
- <a id="cli-1.1-002"></a>**CLI-1.1-002** `[SHALL]` `nsx` は、マニフェストの必須キー `build.sources`（空でない文字列1個以上の配列）を検証し、配列の順番をパッケージ内のコンパイル順としなければならない。
- <a id="cli-1.1-003"></a>**CLI-1.1-003** `[SHALL]` `nsx` は、マニフェストの省略可能キー `build.options`（文字列の配列、省略時は空配列）を解釈し、第2節で許可された7項目の回路設定以外のオプション、未知のテーブル・未知のキー、重複するテーブル・キー、または不正な型が含まれる場合はエラーを報告しなければならない。
- <a id="cli-1.1-004"></a>**CLI-1.1-004** `[SHALL]` `nsx` は、マニフェストの省略可能キー `package.version`（省略時は `"0.1.0"`）を受け付け、空文字列または文字列以外の型が指定された場合はエラーを報告しなければならない。
- <a id="cli-1.1-005"></a>**CLI-1.1-005** `[SHALL]` `nsx` は、マニフェストの省略可能キー `package.edition`（省略時は `"1.0"`）を検証し、`"1.0"` 以外の値または文字列以外の型が指定された場合はエラーを報告しなければならない。
- <a id="cli-1.1-006"></a>**CLI-1.1-006** `[SHALL]` `nsx` は、マニフェストの省略可能キー `build.top` に有効な NSX 識別子が指定されたとき `nsx check` および `nsx build` で `--top <build.top>` を適用し、無効な識別子または文字列以外の型が指定された場合はエラーを報告しなければならない。
- <a id="cli-1.1-007"></a>**CLI-1.1-007** `[SHALL]` `nsx` は、省略可能な `[test]` テーブルの `sources` キー（指定時は空でない文字列1個以上の配列）を検証して `nsx check` および `nsx build` の合成対象から分離し、空配列・空文字列要素・不正な型が含まれる場合はエラーを報告しなければならない。
- <a id="cli-1.1-008"></a>**CLI-1.1-008** `[SHALL]` `nsx` は、省略可能な `[dependencies]` テーブルの各項目 `<pkg>` について、`{ path = "DIR" }`、`{ git = "URL", tag = "TAG" }`、または `{ git = "URL", rev = "REV" }`（各値は空でない文字列）のいずれかのインラインテーブルであることを検証し、`path` と `git` の両方または欠落、`git` 指定時の `tag`・`rev` の両方または欠落、未知のキー、または不正な型が含まれる場合はエラーを報告しなければならない。
- <a id="cli-1.1-009"></a>**CLI-1.1-009** `[SHALL]` `nsx check` および `nsx build` は、`[dependencies]` で宣言された依存パッケージの `nsx.toml` を再帰的に読み込んでトポロジカル順に依存先の `build.sources` を自パッケージの `build.sources` より前に解決し、依存マニフェストの欠落・取得失敗、`package.name` の不一致、または自己依存を含む循環依存を検出した場合はエラーを報告しなければならない。

### 1.2 整形

| `nsx fmt --check` の終了コード | 意味 |
| --- | --- |
| `0` | 全対象が整形済み |
| `1` | 検査に成功し、整形差分がある |
| `2` | 構文・入出力などのエラーで検査を完了できない |

- <a id="cli-1.2-001"></a>**CLI-1.2-001** `[SHALL]` `nsx fmt` の整形は、コメント、リテラルの表記、宣言順、および文の順序を保持しなければならない。
- <a id="cli-1.2-002"></a>**CLI-1.2-002** `[SHALL]` `nsx fmt` の整形は冪等であり、整形済みのファイルを続けて整形したときに差分を生じない結果としなければならない。
- <a id="cli-1.2-003"></a>**CLI-1.2-003** `[SHALL]` `nsx fmt` は、自パッケージの `build.sources` および `test.sources` の全対象の構文を検査してから書き戻しを行わなければならない。
- <a id="cli-1.2-004"></a>**CLI-1.2-004** `[SHALL]` 自パッケージの `build.sources` または `test.sources` のいずれかに構文エラーまたは入出力エラーがある場合、`nsx fmt` は全対象ファイルを元の状態に保たなければならない。
- <a id="cli-1.2-005"></a>**CLI-1.2-005** `[SHALL]` `nsx fmt --check` は、全対象が整形済みのとき終了コード `0` を返さなければならない。
- <a id="cli-1.2-006"></a>**CLI-1.2-006** `[SHALL]` `nsx fmt --check` は、構文検査に成功し1個以上の対象に整形差分があるとき終了コード `1` を返さなければならない。
- <a id="cli-1.2-007"></a>**CLI-1.2-007** `[SHALL]` `nsx fmt --check` は、構文エラー・マニフェスト不正・入出力エラー等で検査を完了できないとき終了コード `2` を返さなければならない。

### 1.3 静的品質検査

```text
nsx lint [--deny-warnings] [--diagnostics-json FILE]
```

| 警告コード | 検査項目 |
| --- | --- |
| `W5001` | 未使用シンボル（モジュール内で未参照の `wire`・`reg`・`mem`・`func_self`・`proc_name`・`state_name`） |
| `W5002` | 未駆動の `wire`・`output`、および一度も同期書き込みのない `reg` |
| `W5003` | 暗黙のビット幅切り捨て、および符号有無混在リスク |
| `W5004` | 状態機械における到達不能な `state_name` および脱出不能デッドロック状態 |
| `W5005` | 同一モジュール内の組み合わせ論理サイクル |

| `nsx lint` の終了コード | 意味 |
| --- | --- |
| `0` | エラーがなく、かつ `--deny-warnings` 未指定または警告が0件 |
| `1` | コンパイルエラーがあるか、または `--deny-warnings` 指定時に1件以上の警告がある |
| `2` | オプション不正・マニフェスト不正・依存解決失敗・入出力エラー等で検査を完了できない |

- <a id="cli-1.3-001"></a>**CLI-1.3-001** `[SHALL]` `nsx lint` は、依存グラフから解決した `build.sources` 列、`build.top`、および `build.options` を用いて構文・意味解析を実行した上で、自パッケージのモジュールに対する静的品質警告 `W5001`〜`W5005` を `stage` が `"lint"`、`severity` が `"warning"` の診断として検出しなければならない。
- <a id="cli-1.3-002"></a>**CLI-1.3-002** `[SHALL NOT]` `nsx lint` は、`dependencies` で参照された外部依存パッケージのファイルに対する静的品質警告を出力してはならない。
- <a id="cli-1.3-003"></a>**CLI-1.3-003** `[SHALL]` `nsx lint` は、`--diagnostics-json FILE` が指定されたとき、検出した診断を Diagnostic 1.0 スキーマの JSON 配列として `FILE` に書き出さなければならない。
- <a id="cli-1.3-004"></a>**CLI-1.3-004** `[SHALL]` `nsx lint` は、コンパイルエラーがなく、かつ `--deny-warnings` 未指定または警告が0件のとき終了コード `0` を返さなければならない。
- <a id="cli-1.3-005"></a>**CLI-1.3-005** `[SHALL]` `nsx lint` は、コンパイルエラーがあるとき、または `--deny-warnings` 指定時に1件以上の警告があるとき終了コード `1` を返さなければならない。
- <a id="cli-1.3-006"></a>**CLI-1.3-006** `[SHALL]` `nsx lint` は、未知のオプション・引数値の欠落・マニフェスト不正・依存解決失敗・入出力エラー等で検査を完了できないとき終了コード `2` を返さなければならない。

## 2. コンパイラ `nsxc`

```text
nsxc [OPTIONS] FILE...
```

入力ファイルを指定順に1つのコンパイル単位として扱う。複数ファイルを指定した場合、各ファイルの前処理はファイルごとに独立して適用し、複数のファイル（共通ヘッダを含む）に同名のトップレベル `struct`・`declare`・`parameter` 宣言が完全一致の内容で現れた場合は同一宣言として受理する。通常のコンパイルは、入力で定義された全モジュールを1個のSystemVerilogファイルに出力する。トップモジュールの指定は `--top` で省略時に最終モジュールを用いる。

| オプション | 動作 |
| --- | --- |
| `--output FILE` | 出力先を指定する。入力が1個なら、省略時は入力と同じディレクトリで拡張子を `.sv` に置き換える。複数入力からHDLを生成する場合は必須。 |
| `--check` | 構文・意味検査だけを行う。入力数にかかわらずHDLを出力しない。`--output` との併用はエラーとする。 |
| `-E` | 前処理のみを実行し、前処理済みソースを `--output` 指定先または標準出力へ出力する。 |
| `-I DIR` | `#include` 探索ディレクトリを追加する。 |
| `-D NAME[=VALUE]` | プリプロセッサマクロを定義する（`=VALUE` 省略時は `1`）。 |
| `-U NAME` | プリプロセッサマクロの定義を解除する。 |
| `--top NAME` | `--emit-core-ir` / `--emit-trace` 等の対象モジュール名を指定する。 |
| `--target MODE` | 生成対象を指定する（`synth` または `sim`、既定：`synth`）。`synth` は `simulation` モジュールおよび表示・終了タスク等のシミュレーション専用記述を除外し（`_readmemb`/`_readmemh` の初期化データは保持）、`sim` はそれらを SystemVerilog として出力する。 |
| `--compat MODE` | 言語互換モードを指定する（`strict` または `nsl`、`--compat=nsl` 形式も受理、既定：`strict`）。`strict` は言語仕様の全制約を適用し、`nsl` は互換性ガイドに定める NSL 後方互換規則を有効にする。 |
| `--emit-core-ir FILE` | 確定済み CoreIR JSON を出力する。 |
| `--emit-mlir FILE` | 下位変換前の NSX MLIR を出力する。 |
| `--emit-hw-mlir FILE` | CIRCT HW/Comb/Seq MLIR を出力する。 |
| `--emit-trace FILE` | 要件トレーサビリティ JSON を出力する。 |
| `--diagnostics-json FILE` | 診断 JSON 配列を出力する。 |
| `--firtool PATH` | 使用する `firtool` 実行ファイルのパスを指定する。 |
| `--help` | 使用法を表示する。 |
| `--version` | コンパイラのバージョンを表示する。 |

回路設定はコンパイル単位全体に適用する。`build.options` に指定できるのは次の7項目とする。

| オプション | 指定値 | 既定値 | 動作 |
| --- | --- | --- | --- |
| `--clock-edge` | `rising`、`falling` | `rising` | 順にクロックの立ち上がり、立ち下がりを有効端とする。 |
| `--reset-polarity` | `active-high`、`active-low` | `active-high` | 順にリセット信号が1、0のときにリセットを有効とする。 |
| `--reset-mode` | `async`、`sync` | `async` | 順に非同期リセット、同期リセットを生成する。 |
| `--clock-name` | 端子名 | `m_clock` | 自動生成するクロック端子の名前を指定する。 |
| `--reset-name` | 端子名 | `p_reset` | 自動生成するリセット端子の名前を指定する。 |
| `--target` | `synth`、`sim` | `synth` | 順に論理合成向け出力（`simulation` モジュール・表示／終了タスクを除外）、シミュレーション向け出力とする。 |
| `--compat` | `strict`、`nsl` | `strict` | 順に厳格な NSX 仕様、互換性ガイドに定める NSL 後方互換モードとする。 |

`interface` を指定したモジュールでは暗黙のクロック・リセット端子の自動生成を抑制し、明示した端子名を保持する。

- <a id="cli-2.0-001"></a>**CLI-2.0-001** `[SHALL]` `nsxc` は、コマンドラインで指定された1個以上の入力ファイルを指定順に1つのコンパイル単位として処理し、通常のコンパイルでは対象モジュールを1個の SystemVerilog ファイルに出力しなければならない。
- <a id="cli-2.0-002"></a>**CLI-2.0-002** `[SHALL]` `nsxc` は、`--output FILE` 指定時に出力先を `FILE` とし、入力が1個で `--output` 省略時は入力と同じディレクトリで拡張子を `.sv` に置き換えたパスを用い、複数入力から HDL を生成する際に `--output` が省略された場合はエラーを報告しなければならない。
- <a id="cli-2.0-003"></a>**CLI-2.0-003** `[SHALL]` `nsxc --check` は、構文・意味検査のみを実行して HDL ファイルを生成せず、`--output` と併用された場合はエラーを報告しなければならない。
- <a id="cli-2.0-004"></a>**CLI-2.0-004** `[SHALL]` `nsxc -E` は、前処理のみを実行し、前処理済みソースを `--output` 指定先または標準出力へ出力しなければならない。
- <a id="cli-2.0-005"></a>**CLI-2.0-005** `[SHALL]` `nsxc` は、`-I DIR`、`-D NAME[=VALUE]`（`=VALUE` 省略時は `1`）、および `-U NAME` を各入力ファイルの前処理に適用しなければならない。
- <a id="cli-2.0-006"></a>**CLI-2.0-006** `[SHALL]` `nsxc` は、`--top NAME` で対象トップモジュールを指定でき、省略時は最終モジュールを対象とし、指定した名前のモジュールが存在しない場合はエラーを報告しなければならない。
- <a id="cli-2.0-007"></a>**CLI-2.0-007** `[SHALL]` `nsxc` は、`--target synth|sim`（既定値 `synth`）を受け付け、`synth` では `simulation` モジュールと表示・終了タスクを除外しつつ `_readmemb`/`_readmemh` の初期化データを保持し、`sim` ではそれらを SystemVerilog として出力しなければならない。
- <a id="cli-2.0-008"></a>**CLI-2.0-008** `[SHALL]` `nsxc` は、`--clock-edge rising|falling`（既定値 `rising`）、`--reset-polarity active-high|active-low`（既定値 `active-high`）、`--reset-mode async|sync`（既定値 `async`）、`--clock-name NAME`（既定値 `m_clock`）、および `--reset-name NAME`（既定値 `p_reset`）をコンパイル単位全体に適用しなければならない。
- <a id="cli-2.0-009"></a>**CLI-2.0-009** `[SHALL]` `nsxc` は、`--emit-core-ir FILE`、`--emit-mlir FILE`、`--emit-hw-mlir FILE`、`--emit-trace FILE`、`--diagnostics-json FILE`、および `--firtool PATH` の各補助出力・ツール指定オプションに対応しなければならない。
- <a id="cli-2.0-010"></a>**CLI-2.0-010** `[SHALL]` `nsxc` は、`--help` で使用法を、`--version` でバージョン情報を表示して終了コード `0` で終了しなければならない。
- <a id="cli-2.0-011"></a>**CLI-2.0-011** `[SHALL]` `nsxc` は、`--compat strict|nsl`（`--compat=strict` および `--compat=nsl` 形式も受理、既定値 `strict`）を受け付け、`strict` では本仕様の全制約を適用し、`nsl` では互換性ガイドに定める NSL 後方互換規則を有効にしなければならない。

## 3. 診断と終了

- <a id="cli-3.0-001"></a>**CLI-3.0-001** `[SHALL]` `nsx` と `nsxc` は、診断メッセージを標準エラー出力に出力しなければならない。
- <a id="cli-3.0-002"></a>**CLI-3.0-002** `[SHALL]` `nsx` と `nsxc` は、未知のオプション、引数値の欠落、または規定外のオプション値をエラーとして拒否しなければならない。
- <a id="cli-3.0-003"></a>**CLI-3.0-003** `[SHALL]` `nsx` と `nsxc` は、正常終了時に終了コード `0` を返し、第1.2節の `nsx fmt --check` および第1.3節の `nsx lint` の終了コード（`0`/`1`/`2`）に従いつつ、エラー終了時に非ゼロの終了コードを返さなければならない。
- <a id="cli-3.0-004"></a>**CLI-3.0-004** `[SHALL]` コンパイルまたは整形の検査に失敗した場合、`nsx` と `nsxc` は既存の出力ファイルおよび対象ファイルを書き換えずに保持しなければならない。
