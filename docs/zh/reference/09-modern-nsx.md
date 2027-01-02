<!-- SPDX-License-Identifier: Apache-2.0 -->
# 10. 现代 NSX 语言扩展参考

本章汇总在 `nsx.toml` 中指定 `edition = "1.1"`（或 CLI 传入 `--edition 1.1`）后启用的 **现代 NSX** 全部扩展特性（语言规范第 8 章 `NSX-8.1`〜`NSX-8.11`、`EBNF-100`〜`EBNF-113`），并提供 经典语法 / 1.1 特性对照表与形式化证明示例。

## 经典语法与现代 NSX 特性对照表

| 用途 | 经典语法（`edition = "1.0"`） | 现代 NSX（`edition = "1.1"`） | 相关规范 |
| --- | --- | --- | --- |
| 位宽类型 | `input a[8];` / `reg r[8];` | `input bit<8> a;` / `bit<8> reg r;`（1 位为 `bit`，仍兼容 `[W]`） | `NSX-8.6-007` |
| 常量与展开 | `#define`、`integer`、`generate` | `const`、`const if`、`const for (i in lo .. hi)`（支持 `..=`）、`_clog2`、`_widthof` | `NSX-8.2`、`NSX-8.6-005`〜`006` |
| 编码状态/标签 | `reg s[2]` + 宏常量 | `enum E [: bit<W>] { ... }` + `#[encoding(binary\|onehot\|gray)]` | `NSX-8.3` |
| 多路解码 | `alt` / `any` / `if-else` | `match (x) { pat : body, ..., _ : default }` + `#[exhaustive]` | `NSX-8.4` |
| 结构体与存储 | 局部 `struct`、`mem m[D][W]` | `struct` 端口、命名结构体字面量 `S { ... }`、`T mem m[D]`、`func_self` 结构体 `wire` | `NSX-8.6-001`〜`004` |
| 数组与索引 | 仅常量索引、标量 `func_*` | `[N][W]` / `T x[N]`、`func_in/out/self f[N]`、动态 `arr[idx]` / `arr[idx] := v;` | `NSX-8.7` |
| 纯组合函数 | 带返回值 `func_self` | `const func f(args) : Ret { ... }`（常量折叠 + 零周期组合展开） | `NSX-8.8` |
| 参数化与多态 | `param_int` / `param_str` | `<T, const N = 4, M : Proto>` 单态化、`::<...>`、`: Proto` 继承/结构化适配 | `NSX-8.9` |
| 包边界管理 | `#include "*.nsxh"` | `pub` 可见性、`import pkg::{Sym, ...};`、包命名空间 | `NSX-8.10` |
| `proc` 实参安全 | 运行时 SMT（`V6001`） | 编译期强制 `proc_name` 形参寄存器独占所有权（`E4012`） | `NSX-8.11-001` |
| NSL 资产协同 | `--compat nsl` 读入 | `nsx build --emit-nsl` / `nsxc --emit-nsl` 完整脱糖为纯 NSL | `NSX-8.5-001` |

## 1. 词法、保留字与属性（§8.1）

- **新增保留字（`--compat=strict`）**：在附录 A.2 的 271 个保留字基础上新增 `match`、`pub`、`in`（`E2002`）。
- **新增词法记号**：`::`、`..=`、`..`、`#[` 以及独立 `_`（仅用于 `match` 模式）。十进制数字紧接 `..` 会解析为整数 + `..` / `..=` 而非实数。
- **属性 `#[...]`**：行首 `#[` 不会作为预处理指令处理，而是作为属性传递到词法分析（`NSX-8.1-003`）。支持 `enum` 的 `#[encoding(binary|onehot|gray)]` 与 `match` 的 `#[exhaustive]`（未知或目标错误报 `E4030` / `E2001`）。

## 2. `const`、`const if`、`const for` 与类型查询（§8.2、§8.6）

- `const NAME = expr;` 可声明于顶层、`declare` 内与 `module` 内；`declare` 内的 `const` 在同名 `module` 中无需重复声明即可引用（`NSX-8.2-002`）。
- `const if (cond) { ... } else const if (...) { ... } else { ... }` 可用于 `struct`、`declare`、`module` 声明区与动作区；未选中分支不进入名字解析与类型检查（`NSX-8.2-004`）。
- `const for (i in lo .. hi)`（`lo <= i < hi`）与 `const for (i in lo ..= hi)`（`lo <= i <= hi`）零周期静态展开。
- `_clog2(N)`（`N == 1` 返回 `0`，`N >= 2` 返回 `ceil(log2(N))`）与 `_widthof(类型或信号/常量表达式)` 在展开期返回总位宽。

## 3. `enum`、`match`、一等 `struct` 与 `bit<W>`（§8.3、§8.4、§8.6）

- **枚举**：`enum E [: bit | : bit<W>] { V0 [= e0], ... }`。`#[encoding(onehot)]` / `#[encoding(gray)]` 不可与显式数值混用（`E4031`）。禁止与其他类型隐式混用，须使用 `E'(expr)` / `bit<W>'(expr)` 显式转换。
- **模式匹配**：`match (target) { P1 : body1, ..., _ : default }` 支持 `Enum::V`、字面量、`?` 无关位模式、`lo ..= hi` 闭区间、`P1 | P2`、`(P1, P2)` 元组及必填末尾 `_`。分支互斥时按 `any` 展开，存在重叠时按书写顺序以 `alt` 展开；位于 `seq` 直接下层时占 1 个执行步。附加 `#[exhaustive]` 可校验 `_` 之前是否覆盖全部值（未覆盖、缺少末尾 `_` 或不可达分支报 `E4032`）。
- **结构体与类型化存储器**：`struct` 成员支持 `bit<W>`、`enum` 与嵌套 `struct`；可直接用于模块端口、`T mem ram[DEPTH]`、`func_self` 结构体 `wire` 及命名结构体字面量 `S { f1 = e1, f2 }`（字段缺失/未知/重复报 `E4001`，类型或位宽不符报 `E4033`）。

## 4. 数组、控制端口数组与动态索引（§8.7）

- **信号数组**：前置类型写法 `T x[N]` 或无前置类型二维写法 `x[N][W]`（不可同时指定前置类型与 `[N][W]`）。
- **控制端口数组**：`func_in f[N](arg) : ret;`、`func_out` 与 `func_self` 均支持数组化，其参数与返回端口也必须为长度 `N` 的数组（不一致报 `E4034`）。端口数组与控制端口数组索引必须为展开期常量。
- **动态索引**：对内部 `wire` / `reg` 数组执行运行时 `arr[idx]` 读取或 `arr[idx] = v;` / `arr[idx] := v;` 写入时，索引与右值至多求值一次；当 `idx >= N` 时写入不更新任何元素（位于 `seq` 直接下层时占 1 步）。

## 5. `const func`、泛型、多包管理与 `proc` 所有权（§8.8〜§8.11）

- **`const func`**：禁止状态元件、`:=`、`++`/`--`、`seq`/`for`/`while`、递归与控制/过程调用，且所有可达路径均须到达 `return`（违规报 `E4035`）。常量实参在展开期折叠，运行时实参内联为零周期组合逻辑（不可直接置于 `alt` 或循环条件中）。
- **泛型与协议**：`struct`、`enum`、`const func`、`declare` 与 `module` 均支持 `<T = Default, const N = 8, M : Proto = Impl>`；表达式中使用 `Name::<...>`。同时支持 `: Proto` 显式继承与结构化适配；循环单态化报 `E4036`，协议不适配报 `E4037`。
- **`pub` 与 `import`**：使用 `pub` 导出顶层符号，通过 `import pkg::Sym;`、`import pkg::{A, B};` 或 `import pkg::*;` 引入（访问私有符号、未知包/符号或命名冲突报 `E4038`）。
- **`proc_name` 所有权约束（`NSX-8.11-001`）**：现代 NSX 严格模式下，将同一寄存器重复绑定至多个 `proc_name` 形参，或在过程调用之外对其直接执行 `:=` 写入均会触发编译错误 `E4012`。

## 可执行参考示例（`ModernNsxShowcase`）

以下形式化证明通过的电路综合演示了 `#[encoding(gray)] enum`、结构体端口、`const` / `_clog2` / `_widthof`、`const func`、`const for`、泛型 `: Proto` 继承以及 `#[exhaustive] match`：

<!-- nsx-doc-test: edition=1.1 id=ref09 top=ModernNsxShowcase verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
#[encoding(gray)]
enum OpKind {
    Pass,
    Inc,
    Dec,
    Zero,
}

struct Frame<const W = 8> {
    OpKind op;
    bit<W> data;
};

const func apply_op<const W>(OpKind op, bit<W> v) : bit<W> {
    #[exhaustive]
    return match (op) {
        OpKind::Pass : v,
        OpKind::Inc : v + bit<W>'(1),
        OpKind::Dec : v - bit<W>'(1),
        OpKind::Zero : bit<W>'(0),
        _ : bit<W>'(0),
    };
}

declare LaneProto<const W> {
    input Frame<W> req;
    output bit<W> resp;
}

module AluLane<const W = 8> : LaneProto<W> {
    resp = apply_op::<W>(req.op, req.data);
}

declare ModernNsxShowcase {
    const LANES = 2;
    const DATA_W = 8;
    const TOTAL_W = _widthof(Frame<DATA_W>);
    const LANE_SEL_W = _clog2(LANES);

    input Frame<DATA_W> in_frames[LANES];
    input bit<LANE_SEL_W> sel;
    output bit<DATA_W> lane_out[LANES];
    output bit<DATA_W> selected_out;
    output bit<8> frame_bits;
}

module ModernNsxShowcase {
    AluLane<DATA_W> u_lane[LANES];
    bit<DATA_W> reg out_r[LANES] = 0;

    const for (i in 0 .. LANES) {
        u_lane[i].req = in_frames[i];
        out_r[i] := u_lane[i].resp;
        lane_out[i] = out_r[i];
    }

    selected_out = out_r[sel];
    frame_bits = 8'(TOTAL_W);
}
```

<StudioLink target="ref09" edition="1.1" title="Ref 10：ModernNsxShowcase（现代 NSX 综合参考示例）" top="ModernNsxShowcase" autorun="verify" expect-verify="PROVED" />

### 纯 NSL 输出与等价性验证命令

```sh
nsxc --edition 1.1 --top ModernNsxShowcase --emit-nsl out.nsl src/main.nsx
nsx lec --edition 1.1 --rhs-edition 1.0 --rhs-compat nsl --prove src/main.nsx out.nsl
```
