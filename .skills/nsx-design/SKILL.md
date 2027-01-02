---
name: nsx-design
description: NSX（Edition 1.0 / 1.1）でCPU・バス・ペリフェラル・アクセラレータなどのRTLモジュールやテストベンチを設計・実装・リファクタリング・形式検証するときに使う。動作主体×単相同期モデル、func / proc / state / alt の使い分け、競合回避、パラメータ化、Lint・SMT安全性証明（nsx verify --prove）・論理合成（Fmax・面積）を意識した設計パターンと検証手順を提供する。
---
<!-- SPDX-License-Identifier: Apache-2.0 -->

# NSX RTL設計パターンと実装指針

## 1. 仕様照会ファーストとエディション確認

- **作業開始時に `nsx --version` と `edition` を確認する**: `nsx.toml` の `edition`（省略時は `"1.0"`）と既存ソースを必ず確認する。**NSX 1.0.x（`nsx --version` が `1.0.*`）は `edition = "1.0"` のみをサポートし、`edition = "1.1"` はエラーで拒否される**。`const func`、`<const W = 32>` ジェネリクス、`bit<W>`、`enum` / `match`、`pub` / `import`、`_clog2` などの Edition 1.1 構文は **NSX 1.1+ かつ `edition = "1.1"` のプロジェクトでのみ使う**（NSX 1.0.x では必ず `edition = "1.0"` の `param_int`・`#include`・`func_self` を用いる）。
- **推測で書かず `nsx_spec_lookup` で照会する**: 構文・組み込み関数・診断コード（`E1xxx`〜`E4xxx`、`W5001`〜`W5005`、`V6001`〜`V6005`）に迷ったら、`nsx mcp` の `nsx_spec_lookup` を先に呼んで仕様原文と EBNF を確認する。

## 2. 基本モデル（動作主体 × 単相同期）と構文の急所

- **`declare` と `module`**: `declare` は外部ピン（`input` / `output` / `inout`）と制御端子（`func_in` / `func_out`）の宣言部、`module` が内部実装部。単相同期クロック `m_clock` と正論理リセット `p_reset` は暗黙生成される。外部 Verilog IP を生ピンでラップする場合のみ `declare ... interface`、テストベンチには `declare ... simulation` を使う。
- **`=` と `:=`**: `=` は同一サイクル内の組合せ転送（`wire` / `output` / 子モジュール入力へ。未カバー経路は `X` になる）、`:=` は次クロック立ち上がりでの同期更新（`reg` / `mem[addr]` へ。未更新サイクルは値を保持）。
- **Verilog / C との代表的な構文差異**:
  - 条件式は三項演算子 `cond ? a : b` ではなく **`if (cond) a else b`** を使う（`EBNF-058`）。
  - 明示幅変換は **`W'(expr)`**（ゼロ拡張・切り詰め）または **`W#(expr)`**（符号拡張）とし、`'` / `#` の直後に空白を入れない（`EBNF-060`）。
  - 構造体定義は末尾にセミコロンが必要（`struct Foo { a[8]; b[8]; };`、`EBNF-054`）。`declare` / `module` にはセミコロンを付けない。
  - シミュレーション検証は `_assert` や `$display` ではなく **`if (err) _stop("msg", ...);`** と **`_finish();`** を使う（`EBNF-075`）。

## 3. 制御構造とパイプラインの使い分け

- **`func_in` / `func_out` / `func_self`（同一サイクル内の制御・ハンドシェイク）**: モジュール境界の要求・応答は `func_in` / `func_out`、モジュール内の共通変換や状態更新トリガは `func_self` で表す。`func_self f(a): r;` の引数・戻り値にバインドする内部ポートは、構造体メンバではなく自モジュールで宣言した平坦な `wire` を用いる（`NSX-1.3-019`）。
- **`const func`（純粋組合せ論理 — Edition 1.1）**: デコード、算術・比較、アドレス判定、権限検査など状態を持たない演算を切り出す。ローカル変数は未初期化 `wire`（`W5001`）ではなく `<Type> variable x = expr;` で宣言する。Edition 1.0 では戻り値付き `func_self` または中間 `wire` で表現する。
- **`proc`（パイプライン段・多サイクル処理リレー）**: パイプラインの各ステージや直列処理は、`reg` または `struct` レジスタを引数に持つ `proc_name stage(stage_reg);` で表現する（仮引数に `wire` は禁止：`NSX-5.3-027`）。次段 `proc(...)` の呼び出し（または完了時の `finish()`）で現段がサイクル末尾に自動終了する。
  - **注意（`NSX-4.2-014`）**: `func` 本体の中では呼び出し元 `proc` のコンテキストが切れるため、`func` 内で次段 `proc(...)` を呼んでも呼び出し元 `proc` は終了しない。`func_self` は遷移先値（次PC等）を `return` するだけにとどめ、`proc(...)` / `finish()` 遷移は必ず各 `proc` 本体の中で直接呼ぶ。
- **`state` / `seq`（マルチサイクル状態制御）**: モジュールや `proc` ステージ内部で応答待ち・分岐を伴う複数サイクル手順（テーブルウォーク、バースト転送、ハンドシェイク待ち等）が必要な場合は、その中に `state_name` / `first_state` / `state` を閉じ込めて `goto` で制御する（モジュール・手続き所有の `state` 内に `seq` を直接置かない：`EBNF-091`）。分岐のない固定長シーケンスには `seq { ... }` を使う。

## 4. 共有レジスタの競合回避（`alt` 集約パターン）

- 複数のステージや条件から更新されうる共有レジスタ（ステータス、テーブル、FIFO カウンタ、予約フラグ等）は、各 `proc` や並列ブロックから直接 `:=` せず（`E4032` / `V6001` の原因）、`func_self` イベントを発火させてモジュール末尾の **`alt { ... }` 1箇所** に優先順位付きで更新を集約する。
- **ガードの注意**:
  - Edition 1.1 の実行時 `const func` 呼び出しは `alt` やループのガード条件に直接書けない（`E4035`）ため、事前に `wire` へ束縛するか `if / else` を使う。

## 5. 信号宣言・スコープ・命名規約

- **1行1宣言**: `wire` / `reg` / `input` / `output` / `const` / `proc_name` / `state_name` / `struct` メンバのカンマ区切り宣言は行わず、すべて1行1宣言とする。
- **最小スコープ宣言とブロック先頭配置**: 単一の `proc`・`state`・`func`・`{ ... }` ブロック内でのみ使う信号はモジュール先頭に置かず、使用するブロック内で宣言する。モジュール直下には複数ブロック間で共有する `reg` / `wire` と `func_self` ポート用 `wire` のみを置く。なお、`module` および `{ ... }` / `seq { ... }` ブロック内では **すべての宣言を動作文より前（ブロック先頭）に置く**（`EBNF-002`・`EBNF-012`・`EBNF-016`）。
- **明示的ビット幅・乗算全積・初期値・命名**:
  - 配列・メモリ添字の暗黙幅切り詰め警告（`W5003`）や範囲外アクセス（`V6004`）を防ぐため、インデックス幅の `wire idx[IDX_W];` を明示的に切り出してから添字に使う。
  - 乗算の全積（`A_W + B_W` ビット）を幅変換・連結等で使う場合、`W'(a * b)` は乗算が自己決定幅 `max(A_W, B_W)` で評価されて上位ビットを失う（`W5003`）ため、**`(A_W + B_W)'(a) * (A_W + B_W)'(b)` のようにオペランド側を先に幅拡張**する。
  - `reg` 初期値には幅変換キャスト式ではなく整数定数式またはビットリテラル（例：`0`、`8'h00`、`{ 2'b01, 6'd0 }`）を直接指定する（`E4010`）。
  - 信号名は `<stage/role>_<meaning>`（例：`fetch_xlat`、`mem_vaddr`、`rx_wptr`、`csr_rdata`）のように役割と意味を統一する。

## 6. パラメータ化（Edition 1.0 / Edition 1.1）

- **Edition 1.0（`edition = "1.0"` — NSX 1.0.x の既定・唯一対応）**: `declare` 内に `param_int W = 32;` を宣言し、`Child u(W = 16);` でインスタンス化する。宣言の共有には `#include "child.nsxh"` を使う。
- **Edition 1.1（`edition = "1.1"` — NSX 1.1+ 専用、1.0.x では未対応）**: `declare` / `module` / `const func` / `struct` に `<const W = 32, const DEPTH = 16>`（および `<T, M : Proto>`）のデフォルト値付きジェネリクスを与える。幅は `const PTR_W = if (DEPTH > 1) _clog2(DEPTH) else 1;`、`const CNT_W = _clog2(W + 1);` で導出し、リテラルは `W'(0)`、`CNT_W'(1)`、`~W'(0)` のように生成する。公開・参照には `pub` / `import` を使う。
- いずれのエディションでも、テストベンチで **非デフォルトパラメータでのインスタンス化** が通ることを確認する。

## 7. 論理合成（Fmax・面積）を意識した設計

- **2次元 `reg` 配列 vs `mem`（Block RAM 推論）**: リセット付き2次元レジスタ配列は全ビットが FF＋大規模 LUT マルチプレクサに展開されるため、エントリ数や読出しポートが増えるとセル数が急増し配線遅延で Fmax を律速する。リセット不要かつ同期読出しにできる記憶構造（レジスタファイル、大容量 FIFO、キャッシュ/TLB データ部、オンチップ RAM）は `mem`（Edition 1.0: `mem arr[DEPTH][W];`、Edition 1.1: `T mem arr[DEPTH];`）を用いて Block RAM 推論に乗せる。
- **同期メモリ境界のパイプライン分割**: 同期 RAM の読出しデータ `rdata` を同サイクル内でデコード・演算・アドレス変換まで通して次サイクルの RAM アドレスへ戻す構成はクリティカルパスになりやすい。高 Fmax を狙う場合はフェッチ出力またはメモリアクセス段に `proc` パイプライン境界を1段追加し、`nsx_ppa` / `nsx ppa`（FPGA DSP 乗算器を使う回路は `keep_dsp=true` / `--keep-dsp`）で論理段数と DSP 数を確認する。

## 8. 標準検証手順（MCP 優先・CLI 併用）

RTL の追加・変更後は必ず以下の順序で検証を完走させる（`nsx mcp` 接続時は対応 MCP ツールを優先使用）。

1. **整形**: `nsx fmt && nsx fmt --check`（テストベンチ作成前に RTL のみ整形する場合は `nsx fmt --build-only`）
2. **構文・型・確定競合検査**: `nsx_check`（CLI: `nsx check`）— エラー 0 件
3. **静的品質検査（警告ゼロ）**: `nsx_lint(deny_warnings=true)`（CLI: `nsx lint --deny-warnings`）— `W5001`〜`W5005` ゼロ
4. **SMT 安全性証明（k-帰納法）**: `nsx_verify(prove=true)`（CLI: `nsx verify --prove`）— 暗黙安全性 5 項目（`V6001`〜`V6005`）が `PROVED` であることを確認。`VIOLATED` 時は `include_wave=true`（`--wave`）で反例サイクルを確認し、`alt` 集約や境界ガードで根本修正する
5. **4値シミュレーション & カバレッジ**: `nsx_test(include_coverage=true)`（CLI: `nsx test --coverage`）— 正常系・境界値・同時競合・非デフォルトパラメータを検証
6. **RTL 生成・構造図・PPA・等価性**:
   - `nsx build` および `nsx_diagram(kind="flow")`（CLI: `nsx diagram --kind flow --top <TopModule> -o flow.mmd`）
   - 面積・Fmax チューニング時は `nsx_ppa`（CLI: `nsx ppa`、FPGA DSP 利用時は `keep_dsp=true` / `nsx ppa --keep-dsp`）
   - リファクタリングや NSL/Verilog 移行時は `nsx lec <old.nsx> <new.nsx>` または `nsx lec --codegen` で等価性を証明

## 9. 詳細リファレンス

- コンパイル・形式証明済みの実装雛形と Edition 1.0 / 1.1 対照表: [コード雛形・Edition比較](./references/syntax-and-patterns.md)
- `nsx mcp` 7 ツールの引数一覧と `E4xxx` / `W5xxx` / `V6xxx` 診断対処表: [MCPツール引数・診断コード対処表](./references/diagnostics-and-mcp.md)
