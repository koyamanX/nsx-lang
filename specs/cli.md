# NSX CLI仕様（初版）

`nsx` はプロジェクトの作成・整形・検査・ビルドを行う。`nsxc` は1個以上の `.nsl`・`.nsx` ファイルを入力とし、SystemVerilogを生成する。

## 1. プロジェクトツール `nsx`

| コマンド | 動作 |
| --- | --- |
| `nsx new NAME` | `NAME/nsx.toml` と `NAME/src/main.nsl` を生成する。`package.name` は `NAME` とし、生成直後に `nsx build` できるプロジェクトを作る。 |
| `nsx fmt` | `build.sources` の各ファイルを整形し、差分のあるファイルだけを書き戻す。 |
| `nsx fmt --check` | 整形差分のあるファイル名を表示する。ファイルは書き換えない。 |
| `nsx check` | `build.sources` と `build.options` を使って `nsxc --check` 相当の構文・意味検査を行う。 |
| `nsx build` | `nsx check` と同じソース順・回路設定でコンパイルし、`target/<package.name>.sv` を生成する。 |

`fmt`・`check`・`build` はカレントディレクトリから親方向に探索し、最初に見つけた `nsx.toml` を使う。見つからなければエラーとする。プロジェクト内の相対パスは、このマニフェストのあるディレクトリを基準とする。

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

### 1.2 整形

整形はコメント、リテラルの表記、宣言順、文の順序を保持する。同じファイルを続けて整形したとき、2回目は差分を生じない。`nsx fmt` は全対象の構文を確認してから書き戻す。いずれかに構文エラーがあれば、全対象を元の状態に保つ。

| `nsx fmt --check` の終了コード | 意味 |
| --- | --- |
| `0` | 全対象が整形済み |
| `1` | 検査に成功し、整形差分がある |
| `2` | 構文・入出力などのエラーで検査を完了できない |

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
| `--emit-core-ir FILE` | 確定済み CoreIR JSON を出力する。 |
| `--emit-mlir FILE` | 下位変換前の NSX MLIR を出力する。 |
| `--emit-hw-mlir FILE` | CIRCT HW/Comb/Seq MLIR を出力する。 |
| `--emit-trace FILE` | 要件トレーサビリティ JSON を出力する。 |
| `--diagnostics-json FILE` | 診断 JSON 配列を出力する。 |
| `--firtool PATH` | 使用する `firtool` 実行ファイルのパスを指定する。 |
| `--help` | 使用法を表示する。 |
| `--version` | コンパイラのバージョンを表示する。 |

回路設定はコンパイル単位全体に適用する。`build.options` に指定できるのは次の6項目とする。

| オプション | 指定値 | 既定値 | 動作 |
| --- | --- | --- | --- |
| `--clock-edge` | `rising`、`falling` | `rising` | 順にクロックの立ち上がり、立ち下がりを有効端とする。 |
| `--reset-polarity` | `active-high`、`active-low` | `active-high` | 順にリセット信号が1、0のときにリセットを有効とする。 |
| `--reset-mode` | `async`、`sync` | `async` | 順に非同期リセット、同期リセットを生成する。 |
| `--clock-name` | 端子名 | `m_clock` | 自動生成するクロック端子の名前を指定する。 |
| `--reset-name` | 端子名 | `p_reset` | 自動生成するリセット端子の名前を指定する。 |
| `--target` | `synth`、`sim` | `synth` | 順に論理合成向け出力（`simulation` モジュール・表示／終了タスクを除外）、シミュレーション向け出力とする。 |

`interface` を指定したモジュールでは暗黙のクロック・リセット端子の自動生成を抑制し、明示した端子名を保持する。

## 3. 診断と終了

`nsx` と `nsxc` は診断を標準エラーに出力する。未知のオプション、値の欠落、規定外の値はエラーとする。正常終了は `0`、エラー終了は非ゼロとし、`nsx fmt --check` の終了コードは第1.2節に従う。コンパイルに失敗した場合は既存の出力ファイルを保持する。
