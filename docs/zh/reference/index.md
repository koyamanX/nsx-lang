<!-- SPDX-License-Identifier: Apache-2.0 -->
# 1. 概览、词法、预处理、模块与端口

本参考手册完整涵盖 **NSX（基础语法与现代 NSX）** 的全部语言要素（声明、存储、类型、运算符、传输、分支、控制端口、状态机、过程、顺序块、结构展开、泛型、多包与测试平台）以及 **NSX 工具链**（`nsx`、`nsxc`、`nsxd`、`nsx mcp`、`nsx.toml`）的实际用法，并附可执行示例。

## 执行模型与速查表

NSX 采用 **行为主体 × 单相同步模型**：所有标准模块在同一基准时钟（默认 `m_clock`）与复位（默认 `p_reset`）下每周期并行执行，并将外部接口（`declare`）与内部实现（`module`）清晰分离。

| 类别 | 主要 NSX 要素 | 作用 | 章节 |
| --- | --- | --- | --- |
| 模块与端口 | `declare`、`module`、`interface`、`simulation`、`input`、`output`、`inout`、`func_in`、`func_out` | 接口与实现分离及外部引脚 | 本页 |
| 内部声明与层次 | `wire`、`reg`、`mem`、`struct`、`func_self`、`param_int`、`param_str`、子实例 | 存储元件、结构体、参数化与层次化 | [第 2 章](./01-declarations-and-hierarchy.md) |
| 值与运算符 | 四值字面量、`[]`、`[h:l]`、`{}`、`N{}`、`W'()`、`W#()`、`if-else` 表达式、`++`/`--`、`_pow` | 位宽规则、运算符优先级与常量函数 | [第 3 章](./02-values-and-expressions.md) |
| 传输与分支 | `=`、`.{a,b} =`、`:=`、`{}`、`if`、`alt`、`any` | 组合/同步更新、优先仲裁与冲突规避 | [第 4 章](./03-transfers-and-selection.md) |
| 控制、FSM 与 `proc` | `func`、`return`、`state_name`、`first_state`、`state`、`goto`、`proc_name`、`proc`、`finish` | 握手控制、状态机与流水线过程 | [第 5 章](./04-control-fsm-and-proc.md) |
| 顺序与展开 | `seq`、`label_name`、`for`、`while`、`integer`、`variable`、`generate` | 多周期步进、循环与编译期结构展开 | [第 6 章](./05-seq-loops-and-elaboration.md) |
| 测试平台 | `simulation`、`_init`、`_delay`、`_display`、`_write`、`_monitor`、`_finish`、`_stop`、`_readmem*`、`_time`、`_random` | 四值周期自检仿真 | [第 7 章](./06-simulation-and-verification.md) |
| 工具链与 CLI | `nsx.toml`、`nsx` 全子命令、`nsxc`、`nsxd`、`nsx mcp` | 工程管理、形式化证明与综合构建 | [第 8 章](./07-toolchain-and-cli.md) |
| 诊断与错误代码 | `E1000`〜`E5003`、`W1010`/`I1010`/`H1010`、`W5001`〜`W5005`、`V6000`〜`V6203`、退出码 | 全部 65 个代码原因、修复方法与 JSON 格式 | [第 9 章](./08-diagnostics-and-error-codes.md) |
| 现代 NSX 扩展 | `bit<W>`、`enum`、`match`、`const func`、`const if`/`const for`、泛型、`pub`/`import` | `edition = "1.1"` 现代扩展、1.0 对照与 `--emit-nsl` | <a v-if="showV1_1" :href="withBase('/zh/reference/09-modern-nsx.html')">第 10 章</a><span v-else>v1.1+</span> |

<script setup lang="ts">
import { withBase } from 'vitepress';
const showV1_1 = __NSX_SHOW_V1_1_DOCS__;
</script>

## 词法规则、注释与分号

- **标识符**：区分大小写；在 `strict` 模式下，用户自定义标识符**必须以 ASCII 字母（`[A-Za-z]`）开头**，后续可接字母、数字或单个 `_`（`NSX-A.2-002`）。前导 `_` 为内建名保留（`E1004`），禁止连续 `__`（`E1003`），保留字不能用作标识符（`E2002`，现代 NSX 额外保留 `match`、`pub`、`in`）。
- **现代 NSX 词法、属性与包管理**：在 `edition = "1.1"` 下识别 `::`、`..`、`..=`、`#[` 与独立 `_`（仅用于 `match` 模式），行首 `#[...]` 作为属性透传（`NSX-8.1-003`〜`006`），跨包符号使用 `pub` 与 `import pkg::{Sym, ...};`（`NSX-8.10`）。
- **注释**：支持单行注释 `// ...` 和非嵌套块注释 `/* ... */`。
- **分号**：声明和简单语句以 `;` 结尾；`declare { ... }`、`module { ... }`、`{ ... }` 后不加分号，仅 `struct Name { ... };` 末尾必须加 `;`。

## 预处理指令

内置 C 风格预处理器（可用 `nsxc -E` 查看展开结果）：

```text
#include "include/common.nsxh"   // 优先按相对路径包含（-I 添加搜索路径）
#include <pkg/iface.nsxh>        // 按搜索路径包含
#define DATA_W 8                 // 对象宏（CLI: -D NAME=VALUE）
#define ADD1(v) ((v) + 1)        // 函数宏
#undef DATA_W                    // 取消宏定义（CLI: -U NAME）
#ifdef DATA_W                    // 条件编译（#ifndef / #else / #endif）
...
#endif
```

## 模块声明（`declare`）与实现（`module`）

```text
declare 模块名 [interface | simulation] {
    param_int / param_str 声明 ...
    input / output / inout 声明 ...
    func_in / func_out 声明 ...
}

module 模块名 {
    // 1. 所有内部声明（wire / reg / mem / proc_name / state_name 等）置顶
    // 2. 行为描述（= / := / func / proc / state / alt / any / if 等）置后
}
```

- **声明置顶规则（`EBNF-002`）**：在 `module` 及 `{ ... }` 块内，所有内部声明必须位于行为语句之前。
- **模块修饰符**：
  - **无修饰符**：可综合单相同步 RTL，自动连接 `m_clock` 与 `p_reset`（可在 `nsx.toml` 的 `[build].options` 定制，见[第 8 章](./07-toolchain-and-cli.md)）。
  - **`interface`**：外部 IP 或引脚边界声明，无 `module` 体且不附加隐式时钟/复位。
  - **`simulation`**：由 `nsx sim` / `nsx test` 运行的测试平台模块（[第 7 章](./06-simulation-and-verification.md)）。

## 输入输出端口与外部控制端口

- **数据端口**：`input a;`（1 位）、`input bus[W];`（`W` 位）、`output y[W];`、`inout dq[4];`。现代 NSX 还支持前置类型（`input bit<W> bus;`、`output Packet pkt;`、`input Mode m;`）与端口数组（`input bit<8> lanes[4];`）。
- **外部控制端口**：`func_in name(arg1, arg2): ret;`（单周期输入调用端口）与 `func_out name(arg1): ret;`（向外发出的通知控制端口）。现代 NSX 还支持控制端口数组 `func_in req[N](arg) : ret;` 与 `func_out ack[N]();`（`NSX-8.7-002`）。

## 示例：累加器与外部边界声明（`StepAcc`）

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

### 使用 `nsx` 检查与证明

```sh
nsx check                    # 语法、位宽与确定性冲突检查
nsx lint --deny-warnings     # 强制零 W5001〜W5005 警告
nsx verify --prove           # 使用 k-归纳法证明 clear / add 优先级无冲突
```
