<!-- SPDX-License-Identifier: Apache-2.0 -->
# NSX CLI仕様

`nsx` はプロジェクトの作成・整形・検査・ビルドを行う。`nsxc` は1個以上の `.nsl`・`.nsx` ファイルを入力とし、SystemVerilogを生成する。

## 1. プロジェクトツール `nsx`

| コマンド | 動作 |
| --- | --- |
| `nsx new NAME` | `NAME/nsx.toml` と `NAME/src/main.nsl` を生成する。`package.name` は `NAME` とし、生成直後に `nsx build` できるプロジェクトを作る。 |
| `nsx fmt` | `build.sources` の各ファイルを整形し、差分のあるファイルだけを書き戻す。 |
| `nsx fmt --check` | 整形差分のあるファイル名を表示する。ファイルは書き換えない。 |
| `nsx check` | `build.sources` と `build.options` を使って `nsxc --check` 相当の構文・意味検査を行う。 |
| `nsx build` | `nsx check` と同じソース順・回路設定でコンパイルし、`target/<package.name>.sv` を生成する。 |

- <a id="cli-1.0-001"></a>**CLI-1.0-001** `[SHALL]` `nsx new NAME` は、`package.name` を `NAME` とした `NAME/nsx.toml` と `NAME/src/main.nsl` を生成し、生成直後に `nsx build` が成功するプロジェクトを作成しなければならない。
- <a id="cli-1.0-002"></a>**CLI-1.0-002** `[SHALL]` `nsx fmt` は、`build.sources` の各ファイルを整形し、整形前後で差分のあるファイルだけを書き戻さなければならない。
- <a id="cli-1.0-003"></a>**CLI-1.0-003** `[SHALL]` `nsx fmt --check` は、整形差分のある対象ファイル名を表示しなければならない。
- <a id="cli-1.0-004"></a>**CLI-1.0-004** `[SHALL NOT]` `nsx fmt --check` は、対象ファイルを書き換えてはならない。
- <a id="cli-1.0-005"></a>**CLI-1.0-005** `[SHALL]` `nsx check` は、`build.sources` と `build.options` を用いて `nsxc --check` 相当の構文・意味検査を実行しなければならない。
- <a id="cli-1.0-006"></a>**CLI-1.0-006** `[SHALL]` `nsx build` は、`nsx check` と同じソース順および回路設定でコンパイルし、`target/<package.name>.sv` を生成しなければならない。
- <a id="cli-1.0-007"></a>**CLI-1.0-007** `[SHALL]` `nsx` の `fmt`・`check`・`build` は、カレントディレクトリから親方向に探索して最初に見つけた `nsx.toml` を使用し、見つからない場合はエラーを報告しなければならない。
- <a id="cli-1.0-008"></a>**CLI-1.0-008** `[SHALL]` `nsx` は、マニフェスト内の相対パスおよび `target/` 出力先を、見つけた `nsx.toml` のあるディレクトリを基準として解決しなければならない。

### 1.1 マニフェスト

| キー | 型 | 意味 |
| --- | --- | --- |
| `package.name` | 文字列、必須 | プロジェクト名。生成する `.sv` のベース名に使う。 |
| `build.sources` | 文字列の配列、必須 | 1個以上のソースファイルのパス。配列順がコンパイル順となる。 |
| `build.options` | 文字列の配列、省略可 | 第2節の回路設定をコマンドラインと同じ引数単位で記述する。省略時は空配列とする。 |

```toml
[package]
name = "counter"

[build]
sources = ["src/main.nsl"]
options = ["--reset-polarity", "active-low", "--reset-mode", "sync"]
```

このプロジェクトの `nsx build` は、プロジェクトルートから次のコマンドを実行するのと同じHDLを `target/counter.sv` に生成する。

```sh
nsxc --reset-polarity active-low --reset-mode sync --output target/counter.sv src/main.nsl
```

- <a id="cli-1.1-001"></a>**CLI-1.1-001** `[SHALL]` `nsx` は、マニフェストの必須キー `package.name`（空でない文字列）を検証し、生成する `.sv` のベース名に使用しなければならない。
- <a id="cli-1.1-002"></a>**CLI-1.1-002** `[SHALL]` `nsx` は、マニフェストの必須キー `build.sources`（1個以上の文字列の配列）を検証し、配列の順番をコンパイル順としなければならない。
- <a id="cli-1.1-003"></a>**CLI-1.1-003** `[SHALL]` `nsx` は、マニフェストの省略可能キー `build.options`（文字列の配列、省略時は空配列）を解釈し、第2節で許可された7項目の回路設定以外のオプションまたは不正な型・未知のキーが含まれる場合はエラーを報告しなければならない。

### 1.2 整形

| `nsx fmt --check` の終了コード | 意味 |
| --- | --- |
| `0` | 全対象が整形済み |
| `1` | 検査に成功し、整形差分がある |
| `2` | 構文・入出力などのエラーで検査を完了できない |

- <a id="cli-1.2-001"></a>**CLI-1.2-001** `[SHALL]` `nsx fmt` の整形は、コメント、リテラルの表記、宣言順、および文の順序を保持しなければならない。
- <a id="cli-1.2-002"></a>**CLI-1.2-002** `[SHALL]` `nsx fmt` の整形は冪等であり、整形済みのファイルを続けて整形したときに差分を生じない結果としなければならない。
- <a id="cli-1.2-003"></a>**CLI-1.2-003** `[SHALL]` `nsx fmt` は、`build.sources` の全対象の構文を検査してから書き戻しを行わなければならない。
- <a id="cli-1.2-004"></a>**CLI-1.2-004** `[SHALL]` `build.sources` のいずれかに構文エラーまたは入出力エラーがある場合、`nsx fmt` は全対象ファイルを元の状態に保たなければならない。
- <a id="cli-1.2-005"></a>**CLI-1.2-005** `[SHALL]` `nsx fmt --check` は、全対象が整形済みのとき終了コード `0` を返さなければならない。
- <a id="cli-1.2-006"></a>**CLI-1.2-006** `[SHALL]` `nsx fmt --check` は、構文検査に成功し1個以上の対象に整形差分があるとき終了コード `1` を返さなければならない。
- <a id="cli-1.2-007"></a>**CLI-1.2-007** `[SHALL]` `nsx fmt --check` は、構文エラー・マニフェスト不正・入出力エラー等で検査を完了できないとき終了コード `2` を返さなければならない。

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
- <a id="cli-3.0-003"></a>**CLI-3.0-003** `[SHALL]` `nsx` と `nsxc` は、正常終了時に終了コード `0` を返し、第1.2節に定める `nsx fmt --check` の終了コード（`0`/`1`/`2`）に従いつつ、エラー終了時に非ゼロの終了コードを返さなければならない。
- <a id="cli-3.0-004"></a>**CLI-3.0-004** `[SHALL]` コンパイルまたは整形の検査に失敗した場合、`nsx` と `nsxc` は既存の出力ファイルおよび対象ファイルを書き換えずに保持しなければならない。
