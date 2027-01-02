<!-- SPDX-License-Identifier: Apache-2.0 -->
# `nsx mcp` ツール引数・診断コード対処表

## 1. `nsx mcp` 全 7 ツールの引数リファレンス

### 共通ソース指定引数

`nsx_check`、`nsx_lint`、`nsx_verify`、`nsx_test`、`nsx_diagram`、`nsx_ppa` はいずれも以下の入力モードをサポートする（`manifest_dir`・`path`・`source`・`files` は**排他指定**であり、複数同時指定すると JSON-RPC `-32602` エラーとなる）。

| 引数 | 型 | 用途 |
| --- | --- | --- |
| `manifest_dir` | `string` | `nsx.toml` があるプロジェクトディレクトリを指定（通常のプロジェクト作業では最優先） |
| `path` | `string \| string[]` | ディスク上の `.nsx` / `.nsl` ファイルを直接指定 |
| `source` / `filename` | `string` | 単一インメモリバッファを検査（試作や最小再現に有用） |
| `files` | `Array<{path, content}>` | 複数仮想ファイル（ヘッダ・RTL・TB）をまとめてインメモリ検査 |
| `top` | `string` | 対象トップモジュール名を明示指定 |
| `compat` | `"strict" \| "nsl"` | 互換モード指定（省略時は `"strict"`、NSL 互換時は `"nsl"` のみ受理） |

### ツール別固有引数

| ツール | 固有引数と推奨値 | 用途 |
| --- | --- | --- |
| `nsx_spec_lookup` | `query`（日英キーワード対応）、`id`、`category`（`"NSX" \| "EBNF" \| "CLI"`）、`section`、`limit` | 言語仕様・EBNF・CLI 仕様の原文と適合試験例を即時照会 |
| `nsx_check` | （共通引数のみ） | 構文・意味・ビット幅・確定競合を検査し `spec_id` と Fix-it を返却 |
| `nsx_lint` | `deny_warnings: true`、`rules: ["W5001", ...]` | 静的品質警告 `W5001`〜`W5005` を検査 |
| `nsx_verify` | `prove: true`、`bound: 20`、`checks`、`include_wave: false\|true` | Bitwuzla による BMC / k-帰納法安全性証明と反例波形 JSON の生成 |
| `nsx_test` | `include_coverage: true`、`include_wave`、`filter`、`max_cycles`、`reset_cycles` | 4値シミュレーション実行・カバレッジ集計・波形取得 |
| `nsx_diagram` | `kind: "block" \| "fsm" \| "flow"`、`format: "json" \| "mermaid" \| "svg"` | 階層ブロック図・FSM 図・手続きフロー図を生成 |
| `nsx_ppa` | `opt_level: "O0" \| "O1" \| "O2" \| "debug"`、`keep_dsp: false\|true`、`yosys` | Yosys 合成によるゲート数・DSP数（`keep_dsp`）・FF/メモリビット・論理段数見積もり |

## 2. 主要診断コードと修正レシピ

### コンパイル・意味エラー（`E1xxx`〜`E4xxx`・仕様番号）

| コード / 仕様番号 | 典型的な原因 | 修正方針 |
| --- | --- | --- |
| `E4010` | `reg r[W] = W'(0);` のように `reg` 初期値へキャスト式を指定 | `0`、`8'h00`、`{ 2'b01, 6'd0 }` の整数定数式またはビットリテラルへ変更 |
| `E4031` | 同じ `wire` / `output` への無条件二重駆動 | 条件を排他化するか、末尾の `alt` / `if-else` 1箇所へ集約 |
| `E4032` | 同じ `reg` への無条件二重書き込み | `func_self` イベント + モジュール末尾 `alt { ... }` に優先順位付き集約 |
| `E4033` | 同じメモリアドレスへの無条件二重書き込み | 書き込みポートを `alt` / `if-else` で調停 |
| `E4035` | Edition 1.1（NSX 1.1+）の `alt` / ループガードに実行時 `const func` を直接記述 | ブロック先頭で `wire cond;` を宣言し、`cond = my_fn(...);` と分離して束縛するか `if / else` を使う（`wire` の宣言時 `=` 初期化は `NSX-1.4-024` で不可） |
| `NSX-1.3-019` | `func_self` 引数・戻り値に構造体メンバや外部端子を指定 | 自モジュール直下に平坦な `wire` を宣言してバインドする |
| `NSX-4.2-014` | `func` 内で次段 `proc(...)` を呼んだため呼び出し元 `proc` が終了しない | `func_self` は値を `return` するだけにし、`proc(...)` / `finish()` は `proc` 本体で直接呼ぶ |
| `NSX-5.3-027` | `proc_name` 仮引数に `wire` を指定 | `reg` または `Struct reg` に変更する |
| `EBNF-002` / `012` | `{ ... }` や `module` の途中で `wire` / `reg` を宣言 | ブロック先頭へ宣言をまとめる |
| `EBNF-058` | 三項演算子 `c ? a : b` を使用 | `if (c) a else b` に書き換える |

### Lint 警告（`W5001`〜`W5005`）

| コード | 内容 | 修正方針 |
| --- | --- | --- |
| `W5001` | 未使用シンボル（`wire` / `reg` / `mem` / `proc_name` / `state_name`） | 不要宣言を削除。Edition 1.1 `const func` 内は `<Type> variable x = expr;` を使用 |
| `W5002` | 未駆動の `wire` / `output`、または未更新の `reg` | 全出力・`wire` を駆動し、定数扱いの `reg` は `const` / `param_int` や `wire` に変更 |
| `W5003` | 暗黙の幅切り詰め・乗算結果の狭幅評価後キャスト・符号混在 | `wire idx[IDX_W];` で明示スライス、`W'(expr)` / `W#(expr)` で明示幅変換。乗算全積は `W'(a) * W'(b)` とオペランド側を先に拡張 |
| `W5004` | FSM 到達不能・脱出不能状態 | 初期状態からの遷移経路と各状態からの脱出遷移（`goto` / `finish()`）を確認し孤立状態を解消 |
| `W5005` | 組合せ論理ループ | ループ経路に `reg`（`:=`）を挿入して同期境界で切る |

### SMT 形式検証違反（`V6001`〜`V6005`）

| コード | 内容 | 修正方針 |
| --- | --- | --- |
| `V6001` | 同一サイクルに同じ `reg` へ複数書き込み条件が同時成立 | `include_wave=true` で反例を確認し、更新を単一 `alt` または排他 `if / else if` へ集約 |
| `V6002` | 同一サイクルに異なる状態へ複数の `goto` が同時成立 | 遷移条件を排他化（単一 `if / else if` チェーンに整理） |
| `V6003` | 同一サイクルに同一 `mem` アドレスへ複数書き込みが同時成立 | 書き込みポートを優先順位付き `alt` / `if-else` で調停 |
| `V6004` | `mem` への範囲外アクセス（`addr >= depth`） | アドレス幅を `ADDR_W` へ明示スライス、または `addr < DEPTH` ガードを追加 |
| `V6005` | 同一 `wire` / `output` に異なる値の同時多重駆動 | 複数 `if` / `any` の同時駆動を `alt` または `if / else if / else` へ統合 |
