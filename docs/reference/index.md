<!-- SPDX-License-Identifier: Apache-2.0 -->
# 1. 言語の全体像・字句・プリプロセッサ・モジュールと端子

このリファレンスは **NSX（基本仕様およびモダン NSX）** の全言語要素（宣言・記憶素子・型・演算子・転送・分岐・制御端子・状態機械・手続き・逐次動作・構造展開・ジェネリクス・パッケージ・テストベンチ）と、ツールチェーン（`nsx`・`nsxc`・`nsxd`・`nsx mcp`・`nsx.toml`）の実践的な使い方を、実行可能なコード例とともに網羅的に解説します。

## NSX の実行モデルと構文早見表

NSX は **動作主体（モジュール・制御端子・状態・手続き）× 単相同期モデル** に基づくハードウェア記述言語です。すべての通常モジュールは 1 つの基準クロック（既定 `m_clock`）とリセット（既定 `p_reset`）のもとで毎サイクル並列動作し、外部境界（`declare`）と内部動作（`module`）を明確に分離して記述します。

| カテゴリ | 主な NSX 要素 | 役割 | 詳説 |
| --- | --- | --- | --- |
| モジュール・端子 | `declare`・`module`・`interface`・`simulation`・`input`・`output`・`inout`・`func_in`・`func_out` | 外部インターフェース定義と実装の分離 | 本ページ |
| 内部宣言・階層 | `wire`・`reg`・`mem`・`struct`・`func_self`・`param_int`・`param_str`・子インスタンス | 記憶素子・構造体・パラメータ化・階層設計 | [第2章](./01-declarations-and-hierarchy.md) |
| 値・演算子 | 4値リテラル・`[]`・`[h:l]`・`{}`・`N{}`・`W'()`・`W#()`・`if-else` 式・`++`/`--`・`_pow` 等 | ビット幅規則・演算子優先順位・定数関数 | [第3章](./02-values-and-expressions.md) |
| 転送・分岐・競合 | `=`・`.{a,b} =`・`:=`・`{}`・`if`・`alt`・`any` | 組合せ転送・同期更新・優先調停と競合回避 | [第4章](./03-transfers-and-selection.md) |
| 制御・FSM・手続き | `func`・`return`・`state_name`・`first_state`・`state`・`goto`・`proc_name`・`proc`・`finish` | ハンドシェイク・状態機械・パイプライン制御 | [第5章](./04-control-fsm-and-proc.md) |
| 逐次・反復・展開 | `seq`・`label_name`・`for`・`while`・`integer`・`variable`・`generate` | 多サイクル手順・ループ・コンパイル時構造展開 | [第6章](./05-seq-loops-and-elaboration.md) |
| テストベンチ | `simulation`・`_init`・`_delay`・`_display`・`_write`・`_monitor`・`_finish`・`_stop`・`_readmem*`・`_time`・`_random` | 4値サイクル検証・自己チェックテストベンチ | [第7章](./06-simulation-and-verification.md) |
| ツールチェーン | `nsx.toml`・`nsx` 全サブコマンド・`nsxc`・`nsxd`・`nsx mcp` | プロジェクト管理・形式証明・テスト・合成ビルド | [第8章](./07-toolchain-and-cli.md) |
| 診断・エラーコード | `E1000`〜`E5003`・`W1010`/`I1010`/`H1010`・`W5001`〜`W5005`・`V6000`〜`V6203`・終了コード | 全 65 コードの原因・対処法・JSON 形式・修正例 | [第9章](./08-diagnostics-and-error-codes.md) |
| モダン NSX 拡張 | `bit<W>`・`enum`・`match`・`const func`・`const if`/`const for`・ジェネリクス・`pub`/`import` | `edition = "1.1"` 向けモダン拡張・1.0対照表・`--emit-nsl` | <a v-if="showV1_1" :href="withBase('/reference/09-modern-nsx.html')">第10章</a><span v-else>v1.1+</span> |

<script setup lang="ts">
import { withBase } from 'vitepress';
const showV1_1 = __NSX_SHOW_V1_1_DOCS__;
</script>

## 字句要素・コメント・文の区切り

- **識別子**: `strict` モードのユーザー定義識別子は **ASCII 英字（`[A-Za-z]`）で始まり**、2 文字目以降に英数字および単一の `_` が続く大文字・小文字区別ありの名前です（`NSX-A.2-002`）。先頭 `_` は組込み関数専用（`E1004`）、連続 `__` は内部生成名専用（`E1003`）、予約語は識別子として使用不可（`E2002`、モダン NSX ではさらに `match`・`pub`・`in` が予約語）です。
- **モダン NSX の字句・属性・パッケージ**: `edition = "1.1"` では `::`・`..`・`..=`・`#[`・単独の `_`（`match` パターン専用）が認識され、行頭 `#[...]` はプリプロセッサ指令ではなく属性として渡されます（`NSX-8.1-003`〜`006`）。複数パッケージ間では `pub` で公開したトップレベル宣言を `import pkg::{Sym, ...};` で導入します（`NSX-8.10`）。
- **コメント**: 行コメント `// ...` とブロックコメント `/* ... */`（ネスト不可）をサポートします。
- **セミコロン**: 宣言および単純文は `;` で終端します。`declare { ... }`・`module { ... }`・複文ブロック `{ ... }` の末尾には `;` を付けません（例外として `struct Name { ... };` の末尾のみ `;` が必須です）。

## プリプロセッサ指令

C 言語互換の前処理器を内蔵しており、定数定義・ヘッダ共有・条件付きコンパイルに使えます（`nsxc -E` で展開結果だけを確認可能）。

```text
#include "include/common.nsxh"   // 相対パス優先でヘッダ取り込み（-I で検索パス追加）
#include <pkg/iface.nsxh>        // 検索パスから取り込み
#define DATA_W 8                 // オブジェクト形式マクロ（CLI: -D NAME=VALUE）
#define ADD1(v) ((v) + 1)        // 関数形式マクロ
#undef DATA_W                    // マクロ定義の解除（CLI: -U NAME）
#ifdef DATA_W                    // 条件付きコンパイル（#ifndef / #else / #endif）
...
#endif
```

## モジュール宣言部（`declare`）と実装部（`module`）

NSX では外部仕様（`declare`）と内部実装（`module`）を対で定義します。`declare` を `.nsxh` ヘッダに分離すれば、複数ファイル間でインターフェースを安全に共有できます。

```text
declare モジュール名 [interface | simulation] {
    param_int / param_str 宣言 ...
    input / output / inout 宣言 ...
    func_in / func_out 宣言 ...
}

module モジュール名 {
    // 1. すべての内部宣言（wire / reg / mem / proc_name / state_name 等）を先頭に配置
    // 2. 動作記述（= / := / func / proc / state / alt / any / if 等）
}
```

- **宣言先頭規則（`EBNF-002`）**: `module` 本体および `{ ... }` ブロック内では、すべての内部宣言を動作文より前（先頭）に配置します。
- **モジュール修飾子**:
  - **修飾子なし（標準 RTL）**: 合成対象の通常モジュール。基準クロック `m_clock` とリセット `p_reset` が暗黙接続されます（極性や名前は `nsx.toml` の `[build].options` で変更可能：[第8章](./07-toolchain-and-cli.md)）。
  - **`interface`**: 外部 IP や I/O パッドのピン境界だけを表す宣言。`module` 実装部を持たず、暗黙クロック/リセットも付与されません。
  - **`simulation`**: `nsx sim` / `nsx test` で実行するテストベンチ専用モジュール（[第7章](./06-simulation-and-verification.md)）。

## 入出力端子と外部制御端子

- **データ端子**: `input a;`（1ビット）、`input bus[W];`（`W` ビット）、`output y[W];`、`inout dq[4];`（双方向端子）。モダン NSX では前置型 `input bit<W> bus;`・`output Packet pkt;`・`input Mode m;` やポート配列 `input bit<8> lanes[4];` も記述できます。
- **外部制御端子**:
  - `func_in name(arg1, arg2): ret;` — 外部から1サイクル起動されるメソッド型の入力制御端子。`arg1` 等の入力データと戻り値 `ret` を宣言部で対応づけられます。
  - `func_out name(arg1): ret;` — 内部から外部へイベントや応答を通知する出力制御端子。
  - モダン NSX では `func_in req[N](arg) : ret;` / `func_out ack[N]();` のように制御端子配列も宣言できます（`NSX-8.7-002`）。

## 実行例：加算アキュムレータと外部境界宣言（`StepAcc`）

`#define`・`interface`・`input`/`output`・戻り値付き `func_in`・通知用 `func_out` を組み合わせた例です。同じサイクルに `clear()` と `add()` が同時要求されても、`alt` の記述順で `clear` が優先されるため競合は発生しません。

<!-- nsx-doc-test: id=ref00 top=StepAcc verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
#define DATA_W 8

declare ExtPad interface {
    param_str IO_STD = "CMOS";
    input pad_clk;
    inout pad_dq[4];
}

declare StepAcc {
    input x[DATA_W];
    output count[DATA_W];
    func_in clear();
    func_in add(x): count;
    func_out wrapped();
}

module StepAcc {
    reg acc[DATA_W] = 8'd0;

    alt {
        clear:
        acc := 8'd0;
        add: {
            wire wide_sum[DATA_W + 1];
            wide_sum = 9'(acc) + 9'(x);
            acc := wide_sum[DATA_W - 1 : 0];
            if (wide_sum[DATA_W]) {
                wrapped();
            }
        }
    }

    func add {
        return acc;
    }
}
```

<StudioLink target="ref00" title="Ref 1: StepAcc（declare / module / func_in / func_out）" top="StepAcc" autorun="verify" />

### ツールでの確認例

```sh
nsx check                    # 構文・ビット幅・確定競合を検査
nsx lint --deny-warnings     # 未使用・未駆動・幅切り捨て警告ゼロを確認
nsx verify --prove           # clear / add 同時入力でも競合しないことを k-帰納法で証明
```
