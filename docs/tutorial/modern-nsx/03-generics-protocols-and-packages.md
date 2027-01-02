<!-- SPDX-License-Identifier: Apache-2.0 -->
# 第3章：ジェネリクス・プロトコル適合・パッケージと純粋 NSL 出力

本章では、モダン NSX の再利用設計の要である **ジェネリクス `<T, const N, M : Proto>`**、**プロトコル継承と構造的適合**、**`pub` / `import` によるパッケージ境界**、およびモダン NSX 回路を既存 NSL 資産へ還元できる **`--emit-nsl`** を学びます。

## 1. ジェネリクス（単相化）とターボフィッシュ `::<...>`

`struct`・`enum`・`const func`・`declare`・`module` の識別子直後に `<...>` でジェネリック仮パラメータを定義できます。パラメータは以下の 3 種類で、末尾側に既定値を付けられます（`NSX-8.9-001`）：

1. **値型パラメータ**：`T = bit<8>`（`bit`・`bit<W>`・`struct`・`enum` を受理）
2. **コンパイル時定数パラメータ**：`const W = 8`
3. **プロトコル制約付きモジュールパラメータ**（`declare` / `module` 専用）：`Stage : StageProto<T> = PassStage<T>`

型位置や子インスタンス宣言では `PipeStage<bit<8>, 4>` のように `<...>` を使い、式中の構造体リテラル・`enum` バリアント・`const func` 呼び出しでは **`::<...>`（ターボフィッシュ）** を用います（例：`Tagged::<bit<8>> { ... }`、`add_sat::<8>(x, 8'd3)`）。

## 2. プロトコル継承（`: Proto`）と構造的適合

プロトコル制約 `Stage : StageProto<T>` には、次のどちらの方法でも適合できます（`NSX-8.9-005`・`006`）：

- **明示継承**：同名の `declare` を省略し、`module AddBias<const W> : StageProto<bit<W>> { ... }` と書くと、`StageProto` の全端子・`const`・`const func` をそのまま継承します。
- **構造的適合**：通常の `declare` / `module` ペアであっても、要求された `StageProto` と同一の名前・方向・型・制御端子対応を備えていればそのまま実引数に指定できます。

### コンパイル時にプロトコル不適合を検出する例（`E4037`）

必要な端子や幅が一致しないモジュールをプロトコル制約付きパラメータへ渡すと、単相化時に `E4037` として即座に拒否されます。

<!-- nsx-doc-test: edition=1.1 expect-compile-error=E4037 -->
```nsx
// SPDX-License-Identifier: Apache-2.0
// 【コンパイルエラー例 E4037】プロトコル StageProto<bit<8>> に対する端子幅不適合
declare StageProto<T> {
    input T din;
    output T dout;
}

declare BadNarrowStage {
    input bit<4> din;
    output bit<4> dout;
}

module BadNarrowStage {
    dout = din;
}

declare Wrapper<Stage : StageProto<bit<8>>> {
    input bit<8> x;
    output bit<8> y;
}

module Wrapper<Stage : StageProto<bit<8>>> {
    Stage u;
    u.din = x;
    y = u.dout;
}

declare ProtoFailTop {
    input bit<8> a;
    output bit<8> b;
}

module ProtoFailTop {
    Wrapper<BadNarrowStage> w; // Error E4037: din/dout 幅が 8bit ではなく 4bit
    w.x = a;
    b = w.y;
}
```

## 3. 実践回路：プロトコル差し替え可能ジェネリックパイプライン `GenericPipeDemo`

汎用 `struct Tagged<T>`、ジェネリック `const func add_sat<const W>`、明示継承 `module BiasStage<const W, const BIAS> : StageProto<bit<W>>`、構造的適合する `InvertStage<const W>`、およびプロトコル制約付き `PipeWrap<T, Stage : StageProto<T>>` を 1 つの回路に統合した例です。

<!-- nsx-doc-test: edition=1.1 group=ed11-ch03-gen path=src/GenericPipeDemo.nsx top=GenericPipeDemo verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
struct Tagged<T> {
    bit valid;
    T payload;
};

const func add_sat<const W>(bit<W> a, bit<W> b) : bit<W> {
    bit<W + 1> variable sum = bit<W + 1>'(a) + bit<W + 1>'(b);
    return if (sum[W]) ~bit<W>'(0) else sum[W - 1 : 0];
}

declare StageProto<T> {
    input T din;
    output T dout;
}

// 明示継承 (: StageProto) による実装
module BiasStage<const W = 8, const BIAS = 1> : StageProto<bit<W>> {
    dout = add_sat::<W>(din, bit<W>'(BIAS));
}

// 構造的適合による実装（独立した declare だが StageProto<bit<W>> と完全一致）
declare InvertStage<const W = 8> {
    input bit<W> din;
    output bit<W> dout;
}

module InvertStage<const W = 8> {
    dout = ~din;
}

declare PipeWrap<T, Stage : StageProto<T>> {
    input Tagged<T> in_pkt;
    output Tagged<T> out_pkt;
}

module PipeWrap<T, Stage : StageProto<T>> {
    Stage u_stage;
    Tagged<T> reg pipe_r = 0;

    u_stage.din = in_pkt.payload;
    pipe_r := Tagged::<T> {
        valid = in_pkt.valid,
        payload = u_stage.dout,
    };
    out_pkt = pipe_r;
}

declare GenericPipeDemo {
    input bit in_valid;
    input bit<6> in_val;
    output bit bias_valid;
    output bit<6> bias_out;
    output bit<6> inv_out;
}

module GenericPipeDemo {
    // 非デフォルト幅 (W = 6, BIAS = 5) で明示継承モジュールと構造的適合モジュールを差し替え
    PipeWrap<bit<6>, BiasStage<6, 5>> u_bias;
    PipeWrap<bit<6>, InvertStage<6>> u_inv;
    Tagged<bit<6>> wire req_pkt;

    req_pkt = Tagged::<bit<6>> {
        valid = in_valid,
        payload = in_val,
    };

    u_bias.in_pkt = req_pkt;
    u_inv.in_pkt = req_pkt;

    bias_valid = u_bias.out_pkt.valid;
    bias_out = u_bias.out_pkt.payload;
    inv_out = u_inv.out_pkt.payload;
}
```

::: details 同梱テストベンチ（tests/TbGenericPipeDemo.nsx）
<!-- nsx-doc-test: edition=1.1 group=ed11-ch03-gen path=tests/TbGenericPipeDemo.nsx -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare TbGenericPipeDemo simulation {}

module TbGenericPipeDemo {
    bit reg v_r = 1'b0;
    bit<6> reg d_r = 6'd0;
    GenericPipeDemo dut;

    dut.in_valid = v_r;
    dut.in_val = d_r;

    _init {
        seq {
            { v_r := 1'b1; d_r := 6'd10; }
            _delay(1);
            if ((dut.bias_valid != 1'b1) | (dut.bias_out != 6'd15) | (dut.inv_out != 6'd53)) {
                _stop("normal case mismatch");
            }
            _display("in=10 -> bias=%d inv=%d", dut.bias_out, dut.inv_out);

            // 飽和境界: 61 + 5 -> 63 (6'h3F)
            { v_r := 1'b1; d_r := 6'd61; }
            _delay(1);
            if (dut.bias_out != 6'd63) {
                _stop("saturation mismatch");
            }
            _display("in=61 -> bias=%d inv=%d", dut.bias_out, dut.inv_out);
            _finish;
        }
    }
}
```
:::

<StudioLink target="ed11-ch03-gen" edition="1.1" title="モダン NSX 第3章-A: GenericPipeDemo（SMT 形式証明 PROVED）" top="GenericPipeDemo" autorun="verify" expect-verify="PROVED" label="▶ Web Studio で SMT 安全性証明を確認" />

<StudioLink target="ed11-ch03-gen" edition="1.1" title="モダン NSX 第3章-B: GenericPipeDemo（4値シミュレーション波形）" top="GenericPipeDemo" autorun="sim" label="▶ Web Studio でジェネリックパイプライン波形を確認" />

## 4. `pub` と `import` による複数パッケージ構成

複数パッケージに分割したプロジェクトでは、外部へ公開したいトップレベル宣言（`enum`・`struct`・`const`・`const func`・`declare`・`module`）に **`pub`** を付け、利用側パッケージのソース先頭で **`import パッケージ名::{シンボル, ...};`**（または `import パッケージ名::シンボル;`・`import パッケージ名::*;`）を宣言します。`pub` のないシンボルはパッケージ内部専用となり、外部からの参照は `E4038` で拒否されます。

<!-- nsx-doc-test: edition=1.1 group=ed11-ch03-pkg path=color_pkg/nsx.toml -->
```toml
[package]
name = "color_pkg"
version = "0.1.0"
edition = "1.1"

[build]
sources = ["src/lib.nsx"]
```

<!-- nsx-doc-test: edition=1.1 group=ed11-ch03-pkg path=color_pkg/src/lib.nsx -->
```nsx
// SPDX-License-Identifier: Apache-2.0
pub struct Pixel<const W = 4> {
    bit<W> r;
    bit<W> g;
    bit<W> b;
};

pub const func make_gray<const W>(bit<W> lv) : Pixel<W> {
    return Pixel::<W> { r = lv, g = lv, b = lv };
}
```

<!-- nsx-doc-test: edition=1.1 group=ed11-ch03-pkg path=nsx.toml -->
```toml
[package]
name = "led_app"
version = "0.1.0"
edition = "1.1"

[build]
sources = ["src/main.nsx"]
top = "GrayLamp"

[dependencies]
color_pkg = { path = "color_pkg" }
```

<!-- nsx-doc-test: edition=1.1 group=ed11-ch03-pkg path=src/main.nsx top=GrayLamp verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
import color_pkg::{Pixel, make_gray};

declare GrayLamp {
    input bit<4> level;
    output Pixel<4> px_out;
}

module GrayLamp {
    px_out = make_gray::<4>(level);
}
```

## 5. 純粋 NSL への還元（`--emit-nsl`）と等価性証明

モダン NSX のすべての機能（ジェネリクス・プロトコル・`enum`・`match`・`const func`・`const for`・配列・`pub`/`import`）は、外部入出力とサイクルごとの観測動作を保ったまま **純粋な NSL ソースコード** へ脱糖出力できます（`NSX-8.5-001`）。

```sh
# プロジェクト全体を SystemVerilog と純粋 NSL（target/<package.name>.nsl）へ出力
nsx build --emit-nsl

# 単体ファイルから純粋 NSL を生成し、元回路との論理等価性を k-帰納法で証明
nsxc --edition 1.1 --top GenericPipeDemo --emit-nsl GenericPipeDemo.nsl src/GenericPipeDemo.nsx
nsx lec --edition 1.1 --rhs-edition 1.0 --rhs-compat nsl --prove src/GenericPipeDemo.nsx GenericPipeDemo.nsl
```

以上で **モダン NSX** チュートリアル全3章は完了です。各構文の詳細な仕様・従来構文との対照表は **[リファレンス（第10章：モダン NSX 言語拡張リファレンス）](../../reference/09-modern-nsx.md)**、診断コード一覧は **[リファレンス（第9章：診断・エラーコード一覧）](../../reference/08-diagnostics-and-error-codes.md)** を参照してください。
