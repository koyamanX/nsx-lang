<!-- SPDX-License-Identifier: Apache-2.0 -->
# 9. 診断コード・エラーコード一覧

この章では、NSX（基本仕様およびモダン NSX）のコンパイラ（`nsxc`）・プロジェクトツール（`nsx`）・Language Server（`nsxd`）・AI 連携サーバ（`nsx mcp`）が出力する**全 65 件の診断コード**、CLI 終了コード、JSON 診断形式、および各検証コマンドのステータス値を網羅的にまとめます。

## 診断コード体系と終了コード

### コード番号の読み方

すべての診断コードは **`<種別1文字><4桁番号>`** で構成されます。先頭文字が重大度・分類、千の位が検査段階を表します。

| コード帯 | 種別・重要度 | 検査段階・発生元 |
| --- | --- | --- |
| `E1000`〜`E1012` | Error | マニフェスト・ファイル I/O（`nsxd`）、字句解析（`lex`）、プリプロセッサ（`preprocess`） |
| `W1010` / `I1010` / `H1010` | Warning / Info / Hint | `#pragma nsx warning\|info\|hint` によるユーザー定義診断（`preprocess`） |
| `E2001`〜`E2003` | Error | EBNF 構文解析（`parse`） |
| `E3001`〜`E3016` | Error | `generate` 構造展開および展開時 `integer` 変数（`sema`） |
| `E4001`, `E4010`〜`E4021` | Error | 意味解析・ビット幅・型・階層・構造体リテラル・宣言解決（`sema`） |
| `E4030`〜`E4038` | Error | 確定組合せループ・無条件二重駆動/書込み競合、および モダン NSX 拡張（属性・`enum`/`match`・制御配列・`const func`・ジェネリクス・プロトコル・`import`）検査（`sema`） |
| `E5001`〜`E5003` | Error | `--target synth` / `simulation` 制約・`_init` / `_readmem*`（`sema`） |
| `W5001`〜`W5005` | Warning | 静的品質検査 `nsx lint`（`lint`） |
| `V6000`〜`V6005` | Warning / Error | Bitwuzla SMT 安全性検証 `nsx verify`（`verify`） |
| `V6100`〜`V6103` | Warning / Error | 2 回路間の論理等価検証 `nsx lec <LHS> <RHS>`（`verify`） |
| `V6201`〜`V6203` | Error | 生成 SystemVerilog の翻訳等価検証 `nsx lec --codegen`（`verify`） |

### CLI 終了コード（全サブコマンド共通）

| 終了コード | 意味 | 代表的なケース |
| --- | --- | --- |
| `0` | 正常完了・合格 | 検査エラーなし、`fmt --check` 差分なし、`lint` 合格、`verify`/`lec` 安全または証明済、`sim`/`test` 合格 |
| `1` | 検査不合格・違反検出 | コンパイルエラー、`fmt --check` 差分あり、`lint --deny-warnings` 警告あり、`verify`/`lec` 違反または未確定、`sim`/`test` 失敗（`_stop`・タイムアウト・メモリハザード） |
| `2` | 実行不能・環境エラー | `fmt`/`lint`/`verify`/`sim`/`test`/`lec`/`diagram`/`ppa`/`mcp` での不正 CLI オプション・`nsx.toml` エラー/欠落・I/O エラー・外部ツール未検出（`new`/`check`/`build`/`nsxc` は CLI・環境エラーでも `1` を返します） |

### JSON 診断形式（Diagnostic 1.0）とレポートステータス

`nsxc --diagnostics-json FILE`・`nsx lint --diagnostics-json FILE`・各 `--json` レポートの `diagnostics` 配列・`nsx mcp` は統一スキーマ（`schema_version: "1.0"`）を返します（`nsx mcp` の応答では `schema_version` がトップレベルに置かれ、各診断オブジェクトに `spec_id`・`message` フィールドも付与されます）。

```json
[
  {
    "schema_version": "1.0",
    "severity": "warning",
    "code": "W5001",
    "stage": "lint",
    "req_id": "CLI-1.3-001",
    "file": "src/main.nsx",
    "line": 6,
    "column": 8,
    "end_line": 6,
    "end_column": 14,
    "reason": "unused wire 'tmp'",
    "fixits": []
  }
]
```

| コマンド | ステータスフィールド | 取り得る値 |
| --- | --- | --- |
| `nsx verify --json` | `overall_status` | `SAFE`（有界安全）・`PROVED`（k-帰納法証明済）・`VIOLATED`（反例検出）・`INCONCLUSIVE`（深さ不足）・`COMPILE_ERROR` |
| `nsx lec --json` | `status` | `EQUIVALENT`・`PROVED`・`NOT_EQUIVALENT`・`PORT_MISMATCH`・`INCONCLUSIVE`・`COMPILE_ERROR`（`--codegen` ではさらに `PARSE_ERROR`・`CODEGEN_ERROR`・`TOOL_UNAVAILABLE`・`MANIFEST_ERROR`・`CLI_ERROR`・`IO_ERROR`） |
| `nsx sim --json` | `stop_reason` | `finish`・`stop`・`max_cycles`・`mem_hazard`・`stimulus_done`・`runtime_error`・`COMPILE_ERROR` |

---

## 1. マニフェスト・I/O・字句解析・プリプロセッサ（`1xxx`）

| コード | 重要度 | 段階 | 発生原因 | 対処方法 |
| --- | --- | --- | --- | --- |
| `E1000` | Error | `manifest` / `io` | LSP ワークスペースにおける `nsx.toml` の構文・依存解決エラー、またはソースファイルの読み込み失敗 | `nsx.toml` のキー・パス・依存定義および対象ファイルの存在と権限を確認する |
| `E1001` | Error | `lex` | 不正・途中で切れた UTF-8 バイト列、または無効な Unicode コードポイント（`NSX-1.1-017`） | ソースファイルを正当な UTF-8 で保存し直す |
| `E1002` | Error | `lex` | コメント外の不正文字、識別子内の不正文字、または閉じられていない文字列リテラル `"..."`（`NSX-A.2-002`・`NSX-1.1-012`） | 全角記号や不正文字を除去し、文字列リテラルを同一行内で `"` で閉じる |
| `E1003` | Error | `lex` | 識別子に連続アンダースコア `__` が含まれている（`NSX-1.1-005`） | 内部生成名との衝突防止のため単一の `_` に置き換える |
| `E1004` | Error | `lex` | ユーザー定義識別子が先頭 `_` で始まっている（`NSX-1.1-004`） | 先頭 `_` は組込み関数専用のため、英字で始まる識別子名に変更する |
| `E1005` | Error | `lex` | ブロックコメント `/* ... */` がファイル末尾までに閉じられていない（`NSX-1.1-010`） | 対応する `*/` を追記する（ブロックコメントはネスト不可） |
| `E1006` | Error | `lex` | 基数付きリテラル（`8'b...`, `8'o...`, `8'd...`, `8'h...`）の基数外桁、桁欠落、または `_` 直後の桁欠落 | 基数に合った桁文字のみを使用し、末尾や直後の不正な `_` を取り除く |
| `E1007` | Error | `lex` | リテラルビット幅（`0'b0` 等）または幅変換キャスト（`0'(x)` / `0#(x)`）に `0` を指定（`NSX-2.1-018`） | `1` 以上の正のビット幅を指定する |
| `E1008` | Error | `lex` | 実数リテラルの小数部/指数部の桁欠落、または 10 進整数・実数の不正な接尾辞/区切り（`NSX-2.1-016`） | `1.5`・`1.0e-3`・`8'd42` のような正規数値リテラル表記に修正する |
| `E1009` | Error | `lex` | `'` または `#` の直後に基数または `(expr)` がない（`NSX-A.2-014`） | `8'(x)`・`8#(x)`・`8'hFF` のように `'` / `#` の直後に空白を入れず記述する |
| `E1011` | Error | `preprocess` | `#include` のファイル名書式不正、ファイル未検出、またはインクルードネスト上限超過 | パスと `-I DIR` を確認し、循環インクルードには `#pragma once` またはガードを使う |
| `E1012` | Error | `preprocess` | `#define`/`#undef`/`#if`/`#elif`/`#else`/`#endif` の書式不正、マクロ引数数不一致、`#if` の 0 除算、`#endif` 漏れ | プリプロセッサ指令の対応と引数・定数式を修正する（`nsxc -E` で展開確認可能） |
| `W1010` | Warning | `preprocess` | `#pragma nsx warning <メッセージ>` によるユーザー定義警告 | 該当コード内のプラグマ条件・指示内容を確認する |
| `I1010` | Info | `preprocess` | `#pragma nsx info <メッセージ>` によるユーザー定義情報通知 | 情報出力のため動作への影響はない |
| `H1010` | Hint | `preprocess` | `#pragma nsx hint <メッセージ>` によるユーザー定義ヒント通知 | 補助ヒント出力のため動作への影響はない |

---

## 2. 構文解析（`2xxx`）

| コード | 重要度 | 段階 | 発生原因 | 対処方法 |
| --- | --- | --- | --- | --- |
| `E2001` | Error | `parse` | EBNF 文法違反全般（`;` や括弧漏れ、ブロック先頭以外での宣言配置、`alt`/`any` の空分岐・先頭 `else:`・`else:` 重複、空ループ本体、位置引数と名前付きパラメータ引数の混在、`finish()` への引数付与など） | 宣言をブロック先頭へ移動し、文法構造と終端 `;`（`struct` 末尾の `;` 含む）を整える |
| `E2002` | Error | `parse` | 予約語（付録 A.2 の 271 語に加え、モダン NSX では `match`・`pub`・`in`）を識別子として使用（`NSX-A.2-004`・`NSX-8.1-002`） | 予約語と衝突しない識別子名へリネームする |
| `E2003` | Error | `parse` | 転送文の左辺に連接式 `{a, b} = expr;` を記述（`NSX-3.1-027`） | 複数信号への分解代入にはドット付き連接構文 `.{a, b} = expr;` を使う |

---

## 3. `generate` 展開・コンパイル時 `integer`（`3xxx`）

| コード | 重要度 | 段階 | 発生原因 | 対処方法 |
| --- | --- | --- | --- | --- |
| `E3001` | Error | `sema` | `generate` ループの反復回数が上限（`10,000` 回）を超過（`NSX-5.3-010`） | ループ終了条件と `i++` / `i--` の更新方向を見直し、有限回で終了させる |
| `E3002` | Error | `sema` | `generate` 条件に実行時信号が混入、またはループ更新対象が `integer` でない／更新式不正 | `integer`・`param_int`・定数式のみで構成し、更新対象を宣言済み `integer` にする |
| `E3015` | Error | `sema` | `integer` 変数への代入右辺が展開時定数整数でない | 展開時に確定する整数定数式（`param_int`・リテラル・他 `integer` の演算）のみを代入する |
| `E3016` | Error | `sema` | 未代入の `integer` 変数を参照した | 参照するより前に初期値または代入文で値を設定する |

---

## 4. 意味解析・ビット幅・階層・確定競合（`4xxx`）

| コード | 重要度 | 段階 | 発生原因 | 対処方法 |
| --- | --- | --- | --- | --- |
| `E4001` | Error | `sema` | 構造体値リテラル `S { ... }` における未知メンバ名・重複メンバ名・メンバ欠落（`NSX-8.6-004`） | 対象 `struct` の展開後全メンバを過不足・重複なく指定する |
| `E4010` | Error | `sema` | 非定数・非正のビット幅/配列長、`reg` 初期値へのキャスト式・非定数指定、パラメータ型不一致、負または非定数の `_delay` 引数など | 幅や配列長は正の定数整数とし、`reg` 初期値は `8'd0` 等の定数リテラルを直接指定する |
| `E4011` | Error | `sema` | 不正な代入左辺（`mem` 全体への添字なし書込み、`reg`/`mem`/`output` への部分ビット・スライス書込み `r[3:0] := ...`、`.{...} =` 内の不正ターゲット） | メモリには必ず添字 `m[addr] := v;` を付け、部分更新は `r := {r[7:4], v};` のように全幅で更新する |
| `E4012` | Error | `sema` | 構文要素の文脈違反（`reg`/`mem` への `=`、`wire`/`output` への `:=`、`proc` 外の `finish()`、`state` 外の `goto`、`func` 外の `return`、モダン NSX での `proc_name` 仮引数レジスタの重複束縛・直接 `:=` 書込み：`NSX-8.11-001` 等） | 記憶素子には `:=`・組合せ信号には `=` を使い、制御文は対応するブロック内へ配置する。`proc_name` 仮引数レジスタは手続き起動時の実引数渡しのみで更新する |
| `E4013` | Error | `sema` | 入出力方向違反・未代入変数参照（自 `input`・子 `output` への書込み、内部からの `func_in` 呼出、外部からの `func_out` 呼出、未代入 `variable` の読出し） | 端子の向きと制御端子の呼び出し方向（`func_in` は外部から、`func_out` は内部から）を確認し、`variable` は読出し前に代入する |
| `E4014` | Error | `sema` | `func`・`proc`・インスタンスパラメータの引数個数不一致、未知/重複の名前付き引数、位置引数と名前付き引数の混在 | `declare` / `proc_name` 定義と引数の数・名前を一致させ、位置指定か名前指定のどちらかに統一する |
| `E4015` | Error | `sema` | ビット選択 `x[i]` やスライス `x[msb:lsb]` の範囲外、`msb < lsb`、サブモジュール配列・構造体配列の非定数または範囲外添字 | ビット範囲を `[W-1:0]`・`msb >= lsb` に収め、配列インスタンス添字は `[0..N-1]` の定数にする |
| `E4016` | Error | `sema` | 型・次元・メンバ不一致（非配列への添字、`mem`/配列インスタンス/構造体配列の添字省略、未知の構造体メンバ・子端子、構造体全体への算術演算など） | 配列次元・構造体メンバ名・子モジュール `declare` の端子名を確認する |
| `E4017` | Error | `sema` | リダクション単項演算子（`&`, `|`, `^`, `~&`, `~|`, `~^`）を 1 ビット信号に適用（`NSX-2.3-010`） | 2 ビット以上の信号にのみ使用し、1 ビット信号はそのまままたは `~x` を使う |
| `E4018` | Error | `sema` | ビット幅推論不能（無サイズ整数リテラルが左辺にあり幅決定できない式、両枝が無サイズの `if-else` 式など：`NSX-2.2-008`） | `8'd1` や `8'(expr)` のように明示幅を付ける |
| `E4019` | Error | `sema` | 定数評価・数学組込み関数の定義域エラー（0 除算・0 剰余、負のシフト量、`_sqrt` の負引数、`_log10` の非正引数、`_pow`/`_int`/32bit 実数初期値のオーバーフローや非有限値） | 除数・シフト量・定義域・IEEE-754 表現範囲を確認する |
| `E4020` | Error | `sema` | 同一スコープ内の識別子・`declare`・`module`・`struct` メンバ・`state_name`・ラベル等の重複宣言、または `declare` / `module` 間の定義衝突 | 重複定義を削除または別名に変更し、`declare` と `module` の定義を整合させる |
| `E4021` | Error | `sema` | 未宣言の識別子・型・`state_name`・`proc_name`・モジュールの参照、`module` より前の `declare` 欠落、`--top` 未検出、またはインスタンス階層の循環 | 参照前に `declare` / 宣言を配置（ヘッダを `#include`）し、`--top` 名と階層の非循環性を確認する |
| `E4030` | Error | `sema` | コンパイル時に確定した組合せ論理フィードバックループ（`NSX-5.3-024`）、または モダン NSX での未定義・不正な `#[...]` 属性（`NSX-8.1-006`） | 循環経路に `reg`（`:=`）を挿入し、属性名・引数・付与対象を確認する |
| `E4031` | Error | `sema` | 同一 `wire` / `output` への無条件の並列二重駆動（`NSX-5.3-017`）、または モダン NSX での `enum` 定義/符号化違反・異種 `enum`/`struct` の暗黙混用・`match` パターン型/幅不一致（`NSX-8.3`・`8.4`・`8.6`） | 二重駆動は `alt`/`if-else` で調停し、`enum`/`struct` 変換には明示キャスト `E'(...)` を用いる |
| `E4032` | Error | `sema` | 同一 `reg` への無条件二重書込み・同一 FSM での無条件複数遷移（`NSX-5.3-018`）、または モダン NSX での `match` 末尾 `_` 欠落・`#[exhaustive]` 未網羅・到達不能アーム（`NSX-8.4-003`〜`005`） | 競合更新は `alt` へ集約し、`match` 末尾の `_` と全バリアント/全値網羅・重複アームを確認する |
| `E4033` | Error | `sema` | 同一 `mem` 定数アドレスへの無条件二重書込み（`NSX-5.3-019`）、または モダン NSX での構造体値リテラルのメンバ型/幅不一致（`NSX-8.6-004`） | 同一アドレス書込みを `alt`/`if-else` で調停し、構造体リテラル各メンバの型と幅を一致させる |
| `E4034` | Error | `sema` | モダン NSX の制御端子配列（`func_in` / `func_out` / `func_self f[N]`）で仮引数または戻り値のポート配列長が `N` と不一致（`NSX-8.7-002`） | 制御端子配列に束縛するすべての引数・戻り値ポートを同じ要素数 `N` の配列として宣言する |
| `E4035` | Error | `sema` | モダン NSX の `const func` 純粋性・`return` 網羅・ガード直置き違反（`NSX-8.8`）、またはジェネリクス仮パラメータ・実引数・`::<...>` の種別/構文違反（`NSX-8.9`） | `const func` から状態要素・副作用・再帰を除いて全経路で `return` し、ジェネリック引数の種別（型/`const`/モジュール）と `::<...>` 構文を合わせる |
| `E4036` | Error | `sema` | モダン NSX ジェネリクス単相化の循環依存または展開深さ上限超過（`NSX-8.9-003`） | 自己再帰・相互再帰するジェネリックインスタンス化の連鎖を取り除く |
| `E4037` | Error | `sema` | モダン NSX プロトコル制約 `M : Proto` に対する実引数モジュールのインターフェース不適合（`NSX-8.9-006`） | `module Impl : Proto` で明示継承するか、端子名・方向・型・幅・制御端子対応を `Proto` と完全一致させる |
| `E4038` | Error | `sema` | モダン NSX パッケージ `import` における未知パッケージ/シンボル、`pub` 非公開シンボルの外部参照、または `import` 名衝突（`NSX-8.10-002`〜`004`） | 公開したい宣言に `pub` を付け、`nsx.toml` の `[dependencies]`・インポート名・重複シンボルを確認する |

---

## 5. ターゲットモード・シミュレーション制約（`5xxx` エラー）

| コード | 重要度 | 段階 | 発生原因 | 対処方法 |
| --- | --- | --- | --- | --- |
| `E5001` | Error | `sema` | `--target synth`（`nsx build` 等）下で `simulation` 専用要素（`_init`, `_delay`, `_display`, `_write`, `_monitor`, `_finish`, `_stop`, `_time`, `_random`, `_readmem*`）を使用、または `simulation` モジュールをトップに指定 | テストベンチを `declare ... simulation` として `[test].sources` へ分離し、`nsx sim` / `nsx test` または `--target sim` で実行する |
| `E5002` | Error | `sema` | `_init` 初期ブロック内から手続き `proc(...)` への制御遷移を呼び出した | `proc` 起動は通常のクロック同期動作または `func` / `state` 内から呼び出す |
| `E5003` | Error | `sema` | `_readmemh` / `_readmemb` の対象が `mem` でない、ファイル名リテラル不正、ファイルが開けない、または初期値データ書式・語数エラー | 対象を宣言済み `mem` とし、ファイルパスおよび 16 進/2 進データ書式を確認する |

---

## 6. 静的品質検査 `nsx lint`（`W5xxx`）

| コード | 重要度 | 段階 | 発生原因 | 対処方法 |
| --- | --- | --- | --- | --- |
| `W5001` | Warning | `lint` | 未使用シンボル（モジュール内で一度も参照されない `wire`・`reg`・`mem`・`func_self`・`proc_name`・`state_name`） | 不要な宣言を削除するか、出力・ロジックへ接続する |
| `W5002` | Warning | `lint` | 未駆動の `wire` / `output`、または一度も `:=` で同期書込みされない `reg` | すべての `wire` / `output` を駆動し、値が変化しない `reg` は `wire` または `param_int` に変更する |
| `W5003` | Warning | `lint` | 暗黙のビット幅切り捨て（広い式の狭い左辺/添字への代入）または負の符号付き定数から符号なし信号への暗黙変換 | `expr[W-1:0]`・`W'(expr)`・`W#(expr)` で幅・符号変換を明示する |
| `W5004` | Warning | `lint` | FSM で `first_state` から到達不能な状態、または他状態へ遷移できない脱出不能（デッドロック）状態 | 状態遷移を見直す。なお `goto` を含む分岐は `alt` の `else:` ではなく `if / else if / else` で記述する |
| `W5005` | Warning | `lint` | 同一モジュール内の組合せ論理サイクル（条件分岐経由を含む循環依存） | 循環経路に `reg`（`:=`）を挿入して同期境界を設ける |

---

## 7. SMT 形式検証 `nsx verify`（`V60xx`）

| コード | 重要度 | 段階 | 発生原因 | 対処方法 |
| --- | --- | --- | --- | --- |
| `V6000` | Warning | `verify` | `--prove`（k-帰納法）で深さ `K` までの有界検査では違反なしだが帰納ステップが未収束（`INCONCLUSIVE`） | `--bound K` を増やす（例：`--bound 40`）か、不要な到達不能状態が生まれないよう制御条件を整理する |
| `V6001` | Error | `verify` | レジスタ同時書込競合：非リセット到達状態で同一 `reg` への複数書込ガードが同時成立（`NSX-3.2-018`） | `--wave` で衝突サイクルを確認し、単一 `alt { ... }` または排他 `if / else if` へ更新を集約する |
| `V6002` | Error | `verify` | FSM 異状態同時遷移競合：同一サイクルに異なる遷移先への複数 `goto` ガードが同時成立（`NSX-4.3-015`） | 各状態の `goto` 分岐を排他的な `if / else if` へ整理する |
| `V6003` | Error | `verify` | メモリ同一有効アドレス同時書込ハザード：`addr < depth` の同一番地へ複数書込が同時成立（`NSX-5.3-031`） | 書込ポートを `alt` で優先調停するか、アドレス不一致ガードを付ける |
| `V6004` | Error | `verify` | メモリ範囲外アクセス：到達可能な読出しまたは書込みで `addr >= depth` となる（`NSX-1.4-021`） | 深さが 2 の冪でないメモリでは `if (addr < DEPTH)` ガードまたは上限クランプを追加する |
| `V6005` | Error | `verify` | 組合せ信号の異値多重駆動競合：同一 `wire` / `output` へ異なる値を流す複数ガードが同時成立（`NSX-5.3-017`） | 駆動条件を単一 `alt` または `if / else` に統合する |

---

## 8. 論理等価性・翻訳等価検証 `nsx lec`（`V61xx`・`V62xx`）

| コード | 重要度 | 段階 | 発生原因 | 対処方法 |
| --- | --- | --- | --- | --- |
| `V6100` | Warning | `verify` | 等価検証のモデル化制限により未確定（`INCONCLUSIVE`：k-帰納法深さ不足、外部ブラックボックス `interface`、派生/マルチクロック、クロック信号のデータ利用など） | `--bound K` を引き上げるか、比較対象を単相同期 RTL サブモジュール単位に分割する |
| `V6101` | Error | `verify` | 比較する 2 モジュール間の外部端子名の欠落/余剰、または入出力方向の不一致（`PORT_MISMATCH`：`NSX-0.1-003`） | LHS / RHS の `declare` 端子名・方向（`input`/`output`/`inout`）を一致させる |
| `V6102` | Error | `verify` | 比較する 2 モジュール間の同名外部端子のビット幅不一致（`PORT_MISMATCH`：`NSX-0.1-003`） | LHS / RHS で同一端子のビット幅を一致させる |
| `V6103` | Error | `verify` | 回路間等価検証で外部出力または次状態が一致しない入力系列を検出（`NOT_EQUIVALENT`） | `nsx lec ... --wave diff.vcd`（または `.json`）で最短差分サイクル波形を確認しロジック差を修正する |
| `V6201` | Error | `verify` | `nsx lec --codegen` で生成 SystemVerilog モジュール未検出、または端子名・方向・幅が CoreIR と不一致 | トップモジュール指定（`--top`）と生成オプションを確認する（コンパイラ不具合が疑われる場合は Issue 報告対象） |
| `V6202` | Error | `verify` | `nsx lec --codegen` で生成 SystemVerilog の組合せ出力（`output` / `inout`）が CoreIR と不一致 | `-O0 --debug` と `-O2` の出力を比較し、必要に応じて最小再現ケースを作成する |
| `V6203` | Error | `verify` | `nsx lec --codegen` で生成 SystemVerilog の順序素子（`reg` / `mem` の次状態・寸法・リセット感度）が CoreIR と不一致 | 該当レジスタ/メモリの初期値・リセット設定・最適化オプションを確認する |

---

## 実践デバッグ例（Before / After）

### 例 1：コンパイル時に即検出される無条件二重書込み（`E4032`）

同一レジスタ `r` に条件なしで 2 回 `:=` を書くと、`nsx check` の段階で即座に `E4032` になります。

<!-- nsx-doc-test: expect-compile-error=E4032 -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare UncondRegConflict {
    input a[8];
    input b[8];
    output q[8];
}

module UncondRegConflict {
    reg r[8] = 8'd0;
    r := a;
    r := b; // Error E4032: 同一レジスタへの無条件二重書込み
    q = r;
}
```

### 例 2：SMT が検出するメモリ範囲外アクセス（`V6004`）とガードによる証明（`PROVED`）

深さ `6` のメモリ `mem lut[6][8];` を 3 ビットアドレス `addr[3]`（値域 `0..7`）でそのまま添字参照すると、コンパイルは通っても `nsx verify` が `addr = 6, 7` での範囲外アクセス（`V6004`）を反例付きで検出します。

<!-- nsx-doc-test: top=UnsafeLut6 expect-verify-fail=V6004 -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare UnsafeLut6 {
    input addr[3];
    input wdata[8];
    output rdata[8];
    func_in write(addr, wdata);
}

module UnsafeLut6 {
    mem lut[6][8];
    if (write) {
        lut[addr] := wdata; // V6004: addr == 6, 7 で範囲外書込み
    }
    rdata = lut[addr]; // V6004: addr == 6, 7 で範囲外読出し
}
```

以下のように `in_range = (addr < 3'd6);` で読書き双方をガードすれば、`nsx verify --prove` で全 5 項目が無限サイクルまで `PROVED` になります。

<!-- nsx-doc-test: id=ref08 top=SafeLut6 verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare SafeLut6 {
    input addr[3];
    input wdata[8];
    output rdata[8];
    output addr_err;
    func_in write(addr, wdata);
}

module SafeLut6 {
    mem lut[6][8];
    wire in_range;
    in_range = (addr < 3'd6);

    if (write & in_range) {
        lut[addr] := wdata;
    }
    if (in_range) {
        rdata = lut[addr];
    } else {
        rdata = 8'd0;
    }
    addr_err = ~in_range;
}
```

<StudioLink target="ref08" title="Ref 9: SafeLut6（V6004 範囲外ガードと PROVED 証明）" top="SafeLut6" autorun="verify" />
