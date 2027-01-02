<!-- SPDX-License-Identifier: Apache-2.0 -->
# 4. 传输、并行块、分支与冲突规避

本章说明单相同步单周期并行执行模型、组合传输 `=`、解构传输 `.{ ... } =`、同步写入 `:=`、并行块 `{ ... }`、`if` / `alt` / `any` 及共享寄存器冲突规避模式。

## 单相同步单周期并行模型

- `module` 或 `{ ... }` 内的所有语句在基准时钟 `m_clock` 下**并行执行**：周期内计算所有 `=` 组合传输与条件，时钟沿同步提交所有 `:=`、`goto` 与 `proc` 启停。

## 组合传输 `=`、解构 `.{ a, b } = expr;` 与同步写入 `:=`

- `=` 驱动 `wire` / `output` / `inout` / 子模块 `input`；`.{ hi, lo } = din;`（`EBNF-057`）从高位到低位拆分驱动多个目标。无条件双驱动报 `E4031`，条件冲突多驱动由 `nsx verify` 报 `V6005`。
- `:=` 更新 `reg`、`Struct reg`（或 `.field`）与 `mem[addr]`；未触发周期自动保持原值。无条件双重写报 `E4032` / `E4033`，条件写冲突由 `nsx verify --prove` 报 `V6001` / `V6003`。
- `{ ... }` 构成并行块（块首部可声明局部信号：`EBNF-012`）；`;` 为空操作语句。

## 三种分支对比：`if / else`、`alt`、`any`

| 语法 | 语义 | 适用场景 |
| --- | --- | --- |
| `if (c1) s1 else if (c2) s2 else s3` | 互斥优先链 | 常规分支、FSM `goto` 转移（配合 `W5004` 检查） |
| `alt { c1: s1 c2: s2 else: s3 }` | **按顺序优先仲裁**（仅首条真分支执行） | 共享寄存器写仲裁（结构性消除 `V6001`） |
| `any { c1: s1 c2: s2 else: s3 }` | **并行独立评估**（全假时执行 `else:`） | 互斥/独热译码器（零优先链延迟） |

- **多位条件判定差异**：`if (x)` 判定非零（`x != 0`），而 `alt` / `any` 分支条件判定最低位（`x[0]`，`NSX-3.3-004`）。对多位信号请显式写为 1 位比较（如 `mode == 2'd1` 或 `|mask`）。
- **现代 NSX 的 `match` 与 `#[exhaustive] match`（`NSX-8.4`）**：在 `edition = "1.1"` 下，`match (target) { P1 : stmt1, P2 | P3 : stmt2, _ : default }` 同时支持语句和表达式形式，支持 `Enum::V`、`lo ..= hi`、`?` 无关位模式、元组 `(a, b)` 与必填末尾 `_`；互斥分支按 `any` 展开、重叠分支按顺序以 `alt` 展开，加 `#[exhaustive]` 可在编译期检查完备性（`E4032`）。

### 实用模式：`func_self` + 末尾单一 `alt` 汇总

多处 `proc` 或状态需更新同一寄存器时，通过触发 `func_self` 并将所有 `:=` 汇总到模块末尾的单一 `alt { ... }` 中按优先级更新，可确保 `nsx verify --prove` 证明通过。

## 示例：解构、`alt` 优先仲裁与 `any` 互斥译码（`TransferSelect`）

<!-- nsx-doc-test: id=ref03 top=TransferSelect verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare TransferSelect {
    input din[8];
    input clr_req;
    input inc_req;
    input mode_sel[2];
    output hi_nib[4];
    output lo_nib[4];
    output acc_out[8];
    output mode_val[8];
}

module TransferSelect {
    reg acc[8] = 8'd0;

    .{ hi_nib, lo_nib } = din;

    alt {
        clr_req:
        acc := 8'd0;
        inc_req: {
            wire next_acc[8];
            next_acc = acc + din;
            acc := next_acc;
        }
        else:
        acc := acc;
    }

    any {
        mode_sel == 2'd0:
        mode_val = { 4'h0, hi_nib };
        mode_sel == 2'd1:
        mode_val = { 4'h0, lo_nib };
        else:
        mode_val = 8'h00;
    }

    acc_out = acc;
}
```

<StudioLink target="ref03" title="Ref 4: TransferSelect（.{hi,lo}= / alt / any）" top="TransferSelect" autorun="verify" />

### 冲突形式化验证命令

```sh
nsx verify --prove --wave cex.vcd   # 违例时导出最短反例波形
```
