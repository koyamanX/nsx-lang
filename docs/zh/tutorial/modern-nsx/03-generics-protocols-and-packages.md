<!-- SPDX-License-Identifier: Apache-2.0 -->
# 第 3 章：泛型、协议适配、多包管理与纯 NSL 输出

本章将介绍现代 NSX 面向复用设计的核心特性：**泛型 `<T, const N, M : Proto>`**、**协议继承与结构化适配**、**`pub` / `import` 多包命名空间**，以及将现代 NSX 电路还原为纯 NSL 的 **`--emit-nsl`**。

## 1. 泛型（单态化）与 Turbofish `::<...>`

顶层 `struct`、`enum`、`const func`、`declare` 与 `module` 均可在标识符后通过 `<...>` 声明泛型形参（末尾形参可提供默认值，`NSX-8.9-001`）：

1. **值类型参数**：`T = bit<8>`（接受 `bit`、`bit<W>`、`struct`、`enum`）
2. **编译期常量参数**：`const W = 8`
3. **带协议约束的模块参数**（仅限 `declare` / `module`）：`Stage : StageProto<T> = PassStage<T>`

在类型位置和子实例声明中使用 `<...>`（如 `PipeWrap<bit<6>, BiasStage<6, 5>>`）；在表达式内的结构体字面量、枚举变体、类型转换与泛型 `const func` 调用中使用 **`::<...>`**（如 `Tagged::<bit<6>> { ... }`、`add_sat::<W>(a, b)`）。

## 2. 协议继承（`: Proto`）与结构化适配

实参模块可通过以下任一方式满足协议约束 `Stage : StageProto<T>`（`NSX-8.9-005`、`NSX-8.9-006`）：

- **显式继承**：省略同名 `declare`，直接写 `module BiasStage<const W> : StageProto<bit<W>> { ... }`，即可继承 `StageProto` 的全部端口、控制端口、`const` 与 `const func`。
- **结构化适配**：普通的 `declare` / `module` 对只要在端口名、方向、类型/位宽、数组长度及控制端口参数/返回绑定上与 `StageProto<T>` 完全一致，即可直接传入。

### 编译期捕获协议不适配示例（`E4037`）

若传入的模块端口位宽或签名与协议要求不符，单态化阶段会立即报错 `E4037`：

<!-- nsx-doc-test: edition=1.1 expect-compile-error=E4037 -->
```nsx
// SPDX-License-Identifier: Apache-2.0
// 【编译错误示例 E4037】端口位宽与协议 StageProto<bit<8>> 不匹配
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
    Wrapper<BadNarrowStage> w; // Error E4037: din/dout 位宽为 4 位而非 8 位
    w.x = a;
    b = w.y;
}
```

## 3. 实战电路：可插拔协议泛型流水线 `GenericPipeDemo`

本例综合展示了泛型结构体 `Tagged<T>`、泛型纯函数 `add_sat<const W>`、显式协议继承模块 `BiasStage`、结构化适配模块 `InvertStage`，以及带协议约束的包装模块 `PipeWrap<T, Stage : StageProto<T>>`：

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

// 显式协议继承 (: StageProto)
module BiasStage<const W = 8, const BIAS = 1> : StageProto<bit<W>> {
    dout = add_sat::<W>(din, bit<W>'(BIAS));
}

// 结构化适配（独立 declare，但接口与 StageProto<bit<W>> 完全一致）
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
    // 以非默认参数 (W = 6, BIAS = 5) 同时实例化显式继承与结构化适配模块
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

::: details 随附测试平台（tests/TbGenericPipeDemo.nsx）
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

            // 饱和边界：61 + 5 -> 63 (6'h3F)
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

<StudioLink target="ed11-ch03-gen" edition="1.1" title="现代 NSX 第 3 章-A：GenericPipeDemo（SMT 形式化证明 PROVED）" top="GenericPipeDemo" autorun="verify" expect-verify="PROVED" label="▶ 在 Web Studio 中验证 SMT 安全性证明" />

<StudioLink target="ed11-ch03-gen" edition="1.1" title="现代 NSX 第 3 章-B：GenericPipeDemo（四值波形仿真）" top="GenericPipeDemo" autorun="sim" label="▶ 在 Web Studio 中查看泛型流水线波形" />

## 4. 使用 `pub` 与 `import` 组织多包工程

在多包构建中，每个源文件的顶层声明隶属于自身包命名空间（`nsx.toml` 的 `package.name`）。需要对外暴露的符号使用 **`pub`** 修饰，调用方包通过 **`import 包名::{符号1, 符号2};`**（或 `import 包名::符号;` / `import 包名::*;`）显式导入。跨包访问未标记 `pub` 的符号将被 `E4038` 拒绝。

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

## 5. 还原为纯 NSL（`--emit-nsl`）与等价性证明

所有合法的 现代 NSX 电路均可在保持逐周期外部可观测行为不变的前提下，脱糖输出为 **纯 NSL 源码**（`NSX-8.5-001`）：

```sh
# 为整个工程同时生成 SystemVerilog 与纯 NSL（target/<package.name>.nsl）
nsx build --emit-nsl

# 对单文件生成纯 NSL，并用 k-归纳法证明与原电路逻辑等价
nsxc --edition 1.1 --top GenericPipeDemo --emit-nsl GenericPipeDemo.nsl src/GenericPipeDemo.nsx
nsx lec --edition 1.1 --rhs-edition 1.0 --rhs-compat nsl --prove src/GenericPipeDemo.nsx GenericPipeDemo.nsl
```

至此，**现代 NSX** 全部 3 章教程已完成！如需查阅经典语法与现代 NSX 对照表及语法细则，请参阅 **[参考手册（第 10 章：现代 NSX 语言扩展参考）](../../reference/09-modern-nsx.md)**；诊断代码一览请参阅 **[参考手册（第 9 章：诊断与错误代码参考）](../../reference/08-diagnostics-and-error-codes.md)**。
