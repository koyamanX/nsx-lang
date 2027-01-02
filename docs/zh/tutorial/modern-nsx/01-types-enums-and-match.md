<!-- SPDX-License-Identifier: Apache-2.0 -->
# 第 1 章：类型安全信号、`enum` 与 `#[exhaustive] match`（RGB LED 命令解码器）

NSX 1.1 在保持与经典语法完全兼容的基础上引入了 **现代 NSX** 语言扩展，为大规模 RTL 设计提供更强的类型安全与表达力。本章将通过一个 RGB LED 命令解码器电路，学习现代 NSX 的核心类型系统与模式匹配。

## 1. 启用现代 NSX

从 NSX 1.1 起，`nsx new` 创建的 `nsx.toml` 默认设置 `edition = "1.1"`。若要将既有 经典语法 项目升级到 现代 NSX，可在 `[package]` 中指定：

```toml
[package]
name = "rgb_led_demo"
version = "0.1.0"
edition = "1.1"
```

> [!TIP]
> 在无 `nsx.toml` 情况下直接调用 `nsxc`、`nsx sim`、`nsx diagram` 或 `nsx lec` 时，请附加 `--edition 1.1`。

## 2. `bit` / `bit<W>`、`enum`、一等 `struct` 与类型化存储器

现代 NSX 允许使用前置位宽类型 `bit`（1 位）与 `bit<W>`（`W` 位），并支持将 `enum` 和 `struct` 直接用于模块端口、存储器与 `func_self`：

- **`bit` / `bit<W>` 与显式转换**：`input bit<4> ch;` 与 `input ch[4];` 等价；显式位宽转换也支持 `bit<8>'(expr)`（零扩展/截断）与 `bit<8>#(expr)`（符号扩展）。
- **`enum` 与编码属性**：
  - 默认采用最小位宽的 `#[encoding(binary)]`，并可指定独热码 `#[encoding(onehot)]` 或格雷码 `#[encoding(gray)]`。
  - 禁止不同 `enum` 之间或与普通位向量隐式混用（编译错误 `E4031`），需显式使用 `LedCmd'(raw_bits)` 转换。
- **一等 `struct`、命名结构体字面量与类型化 `T mem`**：
  - 可直接声明 `output RgbColor rgb_out;` 结构体端口；使用 `RgbColor { r = 4'hF, g = 4'h0, b = 4'h0 }` 可在编译期捕获缺失、重复或类型不匹配的字段（`E4001`、`E4033`）。
  - 支持 `RgbColor mem palette[4] = { ... };` 类型化存储器，且 `func_self` 的参数与返回值也可直接绑定 `struct` 类型 `wire`。

## 3. `match` 与 `#[exhaustive]` 完备性检查

`match (目标) { 模式 : 主体, ... }` 同时支持表达式形式与动作语句形式，且末尾分支必须包含通配符 `_`：

| 模式语法 | 含义 | 示例 |
| --- | --- | --- |
| `Enum::Variant` | 枚举变体匹配 | `LedCmd::Boost` |
| `P1 \| P2` | 或模式 | `LedCmd::Warm \| LedCmd::Cool` |
| `lo ..= hi` | 常量闭区间范围 | `4'd0 ..= 4'd3` |
| `4'b10??` | 含无关位 `?` 的位模式 | `4'b11??` |
| `_` | 末尾通配符（必填） | `_ : 1'b0` |

> [!IMPORTANT]
> 除末尾 `_` 外，若各分支模式两两互斥则按并行选择（等价 `any`）展开；若存在重叠则按书写顺序优先选择（等价 `alt`，`NSX-8.4-006`）。添加 **`#[exhaustive]`** 属性可在编译期强制检查 `_` 之前的分支是否覆盖全部枚举变体或全部位值。

### 编译期捕获遗漏分支示例（`E4032`）

若为 `enum` 新增了变体却忘记在 `#[exhaustive] match` 中处理，`nsx check` 会立即报告 `E4032`：

<!-- nsx-doc-test: edition=1.1 expect-compile-error=E4032 -->
```nsx
// SPDX-License-Identifier: Apache-2.0
// 【编译错误示例 E4032】#[exhaustive] match 未覆盖 LedMode::Solid
enum LedMode {
    Off,
    Blink,
    Solid,
}

declare MissingModeCase {
    input LedMode mode;
    output bit active;
}

module MissingModeCase {
    #[exhaustive]
    active = match (mode) {
        LedMode::Off : 1'b0,
        LedMode::Blink : 1'b1,
        _ : 1'b0,
    };
}
```

## 4. 实战电路：RGB LED 命令解码器 `RgbCmdDecoder`

以下电路综合运用了独热码 `enum`（`LedCmd`）、结构体端口（`RgbColor`）、类型化调色板存储器（`RgbColor mem`）、使用结构体 `wire` 的 `func_self`，以及语句与表达式两种形式的 `#[exhaustive] match`：

<!-- nsx-doc-test: edition=1.1 group=ed11-ch01-rgb path=src/RgbCmdDecoder.nsx top=RgbCmdDecoder verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
#[encoding(onehot)]
enum LedCmd {
    Off,
    Preset,
    Warm,
    Boost,
}

struct RgbColor {
    bit<4> r;
    bit<4> g;
    bit<4> b;
};

declare RgbCmdDecoder {
    input LedCmd cmd;
    input bit<2> preset_idx;
    input bit<4> level;
    func_in apply(cmd, preset_idx, level);
    output RgbColor rgb_out;
    output bit high_power;
}

module RgbCmdDecoder {
    RgbColor reg cur_rgb = RgbColor { r = 4'h0, g = 4'h0, b = 4'h0 };
    RgbColor mem palette[4] = {
        RgbColor { r = 4'hF, g = 4'h2, b = 4'h2 },
        RgbColor { r = 4'h2, g = 4'hF, b = 4'h4 },
        RgbColor { r = 4'h2, g = 4'h6, b = 4'hF },
        RgbColor { r = 4'hF, g = 4'hD, b = 4'h6 }
    };
    RgbColor wire dim_in;
    RgbColor wire dim_out;
    func_self half_bright(dim_in) : dim_out;

    func half_bright {
        return RgbColor {
            r = { 1'b0, dim_in.r[3:1] },
            g = { 1'b0, dim_in.g[3:1] },
            b = { 1'b0, dim_in.b[3:1] },
        };
    }

    func apply {
        RgbColor wire base_col;
        RgbColor wire next_col;

        base_col = palette[preset_idx];

        #[exhaustive]
        match (cmd) {
            LedCmd::Off : next_col = RgbColor { r = 4'h0, g = 4'h0, b = 4'h0 },
            LedCmd::Preset : next_col = if (level < 4'd8) half_bright(base_col) else base_col,
            LedCmd::Warm : next_col = RgbColor { r = 4'hF, g = 4'h8, b = 4'h2 },
            LedCmd::Boost : next_col = RgbColor { r = 4'hF, g = 4'hF, b = 4'hF },
            _ : next_col = RgbColor { r = 4'h0, g = 4'h0, b = 4'h0 },
        }

        cur_rgb := next_col;
    }

    rgb_out = cur_rgb;

    high_power = match (cur_rgb.r) {
        4'd0 ..= 4'd7 : 1'b0,
        4'b11?? : 1'b1,
        _ : 1'b0,
    };
}
```

::: details 随附测试平台（tests/TbRgbCmdDecoder.nsx）
<!-- nsx-doc-test: edition=1.1 group=ed11-ch01-rgb path=tests/TbRgbCmdDecoder.nsx -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare TbRgbCmdDecoder simulation {}

module TbRgbCmdDecoder {
    RgbCmdDecoder dut;

    _init {
        seq {
            dut.apply(LedCmd::Preset, 2'd0, 4'd12);
            _delay(1);
            if ((dut.rgb_out.r != 4'hF) | (dut.high_power != 1'b1)) {
                _stop("Preset full failed");
            }
            _display("Preset full -> r=%x g=%x b=%x hp=%b", dut.rgb_out.r, dut.rgb_out.g, dut.rgb_out.b, dut.high_power);

            dut.apply(LedCmd::Preset, 2'd0, 4'd4);
            _delay(1);
            if ((dut.rgb_out.r != 4'h7) | (dut.high_power != 1'b0)) {
                _stop("Preset dimmed failed");
            }
            _display("Preset dim  -> r=%x g=%x b=%x hp=%b", dut.rgb_out.r, dut.rgb_out.g, dut.rgb_out.b, dut.high_power);

            dut.apply(LedCmd::Boost, 2'd0, 4'd0);
            _delay(1);
            if ((dut.rgb_out.r != 4'hF) | (dut.rgb_out.b != 4'hF)) {
                _stop("Boost failed");
            }
            _display("Boost       -> r=%x g=%x b=%x hp=%b", dut.rgb_out.r, dut.rgb_out.g, dut.rgb_out.b, dut.high_power);

            dut.apply(LedCmd::Off, 2'd0, 4'd0);
            _delay(1);
            if (dut.rgb_out.r != 4'h0) {
                _stop("Off failed");
            }
            _finish;
        }
    }
}
```
:::

<StudioLink target="ed11-ch01-rgb" edition="1.1" title="现代 NSX 第 1 章-A：RgbCmdDecoder（SMT 形式化证明 PROVED）" top="RgbCmdDecoder" autorun="verify" expect-verify="PROVED" label="▶ 在 Web Studio 中验证 SMT 安全性证明" />

<StudioLink target="ed11-ch01-rgb" edition="1.1" title="现代 NSX 第 1 章-B：RgbCmdDecoder（四值波形仿真）" top="RgbCmdDecoder" autorun="sim" label="▶ 在 Web Studio 中查看仿真波形" />

[下一章](./02-const-func-and-arrays.md)将学习 `const`、纯函数 `const func`、`const for` 展开、通用数组与控制端口数组、动态索引，以及现代 NSX 的过程参数寄存器独占所有权规则。
