<!-- SPDX-License-Identifier: Apache-2.0 -->
# 第1章：組み合わせ回路と `alt` / `any`

NSX では、モジュールの**外部から見えるインターフェース**（`declare`）と**内部回路の実装**（`module`）を明確に分離して記述します。本章では、入出力端子とビット幅、内部配線 `wire`、組合せ転送 `=`、および NSX を特徴づける2種類の選択構文 `alt`（優先選択）と `any`（並列選択）を学びます。

## 1. `declare` と `module` の分離

NSX のモジュールは次の2要素で構成します（`NSX-1.2-002`〜`NSX-1.2-004`）：

1. **モジュール宣言部（`declare M { ... }`）**：入出力端子（`input`、`output`、`inout`）、制御端子（`func_in`、`func_out`）、パラメータ（`param_int`、`param_str`）を宣言します。
2. **モジュール実装部（`module M { ... }`）**：内部要素（`wire`、`reg`、`mem`、子インスタンスなど）を先頭で宣言し、その後に動作記述を並べます。`declare M` は同名の `module M` より前に置きます。

端子のビット幅は `[W]` で指定し、省略時は **1ビット** になります（`NSX-1.3-003`、`NSX-1.3-004`）。

<!-- nsx-doc-test: id=ch01-adder path=src/main.nsx top=FullAdder4 -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare FullAdder4 {
    input a[4], b[4];
    input cin;
    output sum[4];
    output cout;
}

module FullAdder4 {
    wire wide_total[5];

    // 明示幅変換 5'(...) でゼロ拡張してキャリーまで保持する (NSX-2.4-014)
    wide_total = 5'(a) + 5'(b) + 5'(cin);
    sum = wide_total[3:0];
    cout = wide_total[4];
}
```

<StudioLink target="ch01-adder" title="第1章-A: 4ビットキャリー付き加算器 (FullAdder4)" top="FullAdder4" autorun="diagram" />

### ビット幅と組合せ転送の規則

- **組合せ転送 `dst = expr;`** は、入力変化と同じサイクルの組合せ回路安定後に `dst` を駆動します（`NSX-2.2-016`、`NSX-3.1-005`）。
- **数値リテラル**は `8'hFF`、`4'b1010`、`6'd12` のような明示幅表記、または桁数から幅が決まる `0b0011`（4ビット）、`0x03`（8ビット）、`0o17`（6ビット）を使えます（`NSX-2.1-011`〜`NSX-2.1-022`）。
- **内部信号 `wire`** は値を保持しない配線です。駆動されないサイクルの `wire` や `output` の値は不定（4値シミュレーションでは `X`）となるため、組み合わせ出力は全条件で駆動するのが安全です（`NSX-1.4-003`、`NSX-3.1-007`）。

## 2. 優先選択 `alt` と並列選択 `any`

NSX にはハードウェアの選択論理を明瞭に表す2つの選択文があります（`NSX-3.2-006`〜`NSX-3.2-014`）：

| 構文 | 名称 | 複数条件が同時に真のときの動作 | 代表的な用途 |
| --- | --- | --- | --- |
| `alt { c1: A c2: B else: C }` | **優先選択** | 記述順で**最初に成立した1つだけ**を実行（プライオリティエンコーダ／優先MUX） | 優先度付き調停、クリア優先のレジスタ更新、単一出力の優先選択 |
| `any { c1: A c2: B else: C }` | **並列選択** | 成立した**すべての枝を同時に**実行（並列デコード／ワンホット選択） | 互いに素な信号群への独立駆動、排他性が保証されたワンホットMUX |

> [!IMPORTANT]
> `any` で複数の条件が同時に成立し、同じ `wire` や `output` に異なる値を駆動し得る回路は多重駆動競合（`V6005`）となります。単一の出力端子を優先順位付きで駆動するときは `alt` または条件式 `if (c) t else f` を使用します。

以下の `AluUnit` は、`alt` による緊急ゼロマスク優先選択と、`any` による独立ステータスフラグの並列判定を組み合わせた実践例です。

<!-- nsx-doc-test: id=ch01-alu path=src/main.nsx top=AluUnit verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare AluUnit {
    input lhs[8], rhs[8];
    input op_sel[2];
    input force_zero, invert_out;
    output result[8];
    output is_zero, has_msb, parity_odd;
}

module AluUnit {
    wire raw_out[8];
    wire final_out[8];

    // 条件式 if (...) ... else ... による演算選択 (NSX-2.3-022)
    raw_out =
        if (op_sel == 2'd0) (lhs + rhs)
        else if (op_sel == 2'd1) (lhs - rhs)
        else if (op_sel == 2'd2) (lhs & rhs)
        else (lhs ^ rhs);

    // alt（優先選択）：force_zero と invert_out が同時に 1 でも force_zero が優先される
    alt {
        force_zero : final_out = 8'h00;
        invert_out : final_out = ~raw_out;
        else : final_out = raw_out;
    }

    result = final_out;

    // 各ステータス出力は独立した信号であり、リダクション演算で同時に評価される (NSX-2.3-011)
    is_zero = ~|final_out;
    has_msb = final_out[7];
    parity_odd = ^final_out;
}
```

<StudioLink target="ch01-alu" title="第1章-B: alt 優先選択とリダクション演算による 8ビット ALU" top="AluUnit" autorun="diagram" />

### `any` による複数出力の同時駆動例

異なる出力端子を独立した条件で並列に駆動する場合は `any` が適しています。以下の `EventDecoder` では、複数イベントが同サイクルに重なっても各出力フラグを漏れなく駆動します。

<!-- nsx-doc-test: id=ch01-any-decoder path=src/main.nsx top=EventDecoder verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare EventDecoder {
    input pkt_valid;
    input hdr_tag[2];
    output notify_ctrl, notify_data, notify_idle;
}

module EventDecoder {
    wire is_ctrl, is_data;

    is_ctrl = pkt_valid & (hdr_tag == 2'b01);
    is_data = pkt_valid & (hdr_tag == 2'b10);

    notify_ctrl = if (is_ctrl) 1'b1 else 1'b0;
    notify_data = if (is_data) 1'b1 else 1'b0;

    any {
        is_ctrl : notify_idle = 1'b0;
        is_data : notify_idle = 1'b0;
        else : notify_idle = 1'b1;
    }
}
```

<StudioLink target="ch01-any-decoder" title="第1章-C: any 並列選択によるイベントデコーダ" top="EventDecoder" autorun="diagram" />

次章では、クロックとリセットを伴うレジスタ `reg` と、制御とデータを一体で扱う制御端子 `func_in` / `func_out` を学びます。
