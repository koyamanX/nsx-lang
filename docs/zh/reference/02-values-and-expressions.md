<!-- SPDX-License-Identifier: Apache-2.0 -->
# 3. 值、字面量、位宽与运算符

本章说明四值逻辑、字面量、位选择与拼接、显式位宽转换、运算符优先级、带更新的自增自减（`++` / `--`）以及编译期常量数学函数。

## 四值逻辑与位序

- 信号取值 **`0`、`1`、`X`（不定）、`Z`（高阻）**；向量采用 **`[MSB : LSB]`** 位序（最低位为 `0`）。

## 字面量一览

| 类型 | 示例 | 说明 |
| --- | --- | --- |
| 无位宽十进制 | `0`, `42` | 编译期整数或按上下文定宽（不可单独用于 `{ ... }`） |
| 定宽进制字面量 | `8'd255`, `8'hFF`, `8'o377`, `8'b1010_0101` | 支持 `'b`/`'o`/`'d`/`'h` 与 `_` 分隔符 |
| 前缀位串字面量 | `0b0011`, `0xFF`, `0b10_x0` | 按含前导 `0` 在内的位数定宽（`0b` 每位 1 bit，`0x` 每位 4 bit；`NSX-2.1-013`〜`015`） |
| 有符号字面量 | `8'sd12`, `8'shF0`, `8'sb1111_1100` | 使用 `'sb`/`'so`/`'sd`/`'sh` |
| 四值字面量 | `4'b10x0`, `4'hZ`, `1'bx` | 不定态 `x`/`X` 与高阻态 `z`/`Z` |
| 实数字面量 | `2.0`, `7.5`, `1.25e2` | 仅用于编译期常量数学函数 |
| 字符串 | `"CMOS"`, `"t=%d"` | `param_str` 与仿真输出/读文件内建 |

## 选择、拼接、重复拼接与显式位宽转换

- **索引与切片**：`a[7]`、`a[idx]`、`a[7 : 4]`、存储器字内切片 `mem_arr[addr][3 : 2]`。
- **拼接与重复拼接**：`{ a[3 : 0], b[3 : 0] }` 与 `4{ a[7] }`（`EBNF-061`）。
- **显式位宽转换（`EBNF-060`）**：**`W'(expr)`**（无符号零扩展/截断，`'` 后无空格）与 **`W#(expr)`**（有符号符号扩展/截断，启用算术右移与有符号比较）。现代 NSX 还支持 `bit<W>'(expr)` / `bit<W>#(expr)`、枚举显式转换 `EnumType'(expr)`、`match (x) { ... }` 表达式及 `const func` 调用（泛型版 `fn::<W>(...)`）。

## 运算符优先级表（从高到低）

| 优先级 | 运算符 | 类别 | 说明 |
| --- | --- | --- | --- |
| 1 | `()` `[]` `.` `{}` `N{}` `W'()` `W#()` | 基本、选择、拼接、转换 | 可用 `W'()` 消除 `W5003` 隐式截断警告 |
| 2 | `!` `~` `-` `&` `\|` `^` `~&` `~\|` `~^` `++` `--` | 单目、归约、自增自减 | 归约结果为 1 位 |
| 3 | `*`（仅编译期整数/实数支持 `/`） | 乘法（展开期除法） | 运行时硬件信号禁止 `/` 与 `%` |
| 4 | `+` `-` | 加减 | 保留进位请显式扩展（如 `9'(a) + 9'(b)`） |
| 5 | `<<` `>>` | 移位 | 无符号逻辑右移，有符号算术右移 |
| 6 | `<` `<=` `>` `>=` | 大小比较 | 1 位结果 |
| 7 | `==` `!=` | 相等比较 | 1 位结果 |
| 8 | `&` `^` | 按位与、按位异或 | 同级左结合 |
| 9 | `\|` | 按位或 | |
| 10 | `&&` | 逻辑与 | 1 位布尔值 |
| 11 | `\|\|` | 逻辑或 | 1 位布尔值 |
| 12 | `if (cond) expr1 else expr2` | 条件表达式 | 不支持 `?:`（`EBNF-058`） |

## 带更新的自增自减（`++` / `--`）与常量数学函数

- 前置 `++r` / `--r` 与后置 `r++` / `r--` 均在时钟沿更新 `r := r +/- 1`；同周期求值时前置返回更新后值，后置返回原值。
- 编译期常量数学函数（`EBNF-074`）：`_int(r)`、`_real(i)`、`_sqrt(r)`、`_log10(r)`、`_pow(a, b)`。现代 NSX 新增 `_clog2(N)`（`N == 1` 返回 `0`，`N >= 2` 返回 `ceil(log2(N))`）与 `_widthof(类型或信号/常量表达式)`（`NSX-8.6-005`〜`006`）。

## 示例：位宽转换、拼接、条件表达式与 `++`（`ExprShowcase`）

<!-- nsx-doc-test: id=ref02 top=ExprShowcase verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare ExprShowcase {
    param_int W = _int(_pow(2.0, 3.0));
    input a[W];
    input b[W];
    input sel;
    input step_en;
    output wide_u[W + 1];
    output wide_s[W + 1];
    output mux_byte[W];
    output parity_ok;
    output pre_out[W];
    output post_out[W];
}

module ExprShowcase {
    reg r_pre[W] = 0;
    reg r_post[W] = 0;
    wire mask[W];
    wire sign_rep[4];

    mask = 8'b1010_0101;
    sign_rep = 4{ a[7] };

    wide_u = 9'(a) + 9'(b);
    wide_s = 9#(a) + 9#(b);
    mux_byte = if (sel) { sign_rep, b[3 : 0] } else(a & mask);
    parity_ok = ^ mux_byte;

    if (step_en) {
        pre_out =++ r_pre;
        post_out = r_post++;
    } else {
        pre_out = r_pre;
        post_out = r_post;
    }
}
```

<StudioLink target="ref02" title="Ref 3: ExprShowcase（位宽转换、运算符、++r 与 r++）" top="ExprShowcase" autorun="verify" />
