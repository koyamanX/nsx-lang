<!-- SPDX-License-Identifier: Apache-2.0 -->
# 5. 控制端口、状态机（FSM）与过程（`proc`）

本章介绍 `func` 与 `return`、有限状态机（`state_name` / `first_state` / `state` / `goto`）以及过程（`proc_name` / `proc` / `finish()`）。

## 控制端口体 `func` 与 `return`

- 使用 `func name { ... return expr; }` 实现 `func_in` / `func_self` 逻辑；调用支持位置实参和命名实参 `u.op(b = y, a = x)`。
- 在表达式中读取控制端口名可得其 1 位激活状态；父模块可用 `func u.done { ... }` 响应子模块的 `func_out`。
- **现代 NSX 控制端口数组与编码枚举**：在 `edition = "1.1"` 下，`func_in f[N](arg): ret;`、`func_out` 与 `func_self` 均支持数组化并通过 `const for (k in 0 .. N) { func f[k] { ... } }` 定义（`NSX-8.7-002`〜`003`、`E4034`）；`enum` + `#[encoding(onehot|gray)]` 提供类型安全的状态/模式编码。

## 有限状态机（`state_name`、`first_state`、`state`、`goto`）

```text
state_name ST_IDLE;
state_name ST_WAIT;
first_state ST_IDLE;   // 省略时默认首个声明的状态

state ST_IDLE {
    if (start) {
        goto ST_WAIT;  // 也等价于 ST_WAIT();
    }
}
state ST_WAIT {
    if (ack) {
        goto ST_IDLE;
    }
}
```

- 同周期向不同状态发起多个 `goto` 会触发 `V6002`；不可达/死锁状态由 `W5004` 检查（含 `goto` 的分支请用 `if / else if / else`）。
- FSM 可归属模块、`proc` 或 `func`（`EBNF-091`）。

## 过程 `proc`（流水线级与多周期接力）

```text
reg work_reg[8] = 8'd0;
proc_name Worker(work_reg);   // 形参须为 reg 或 Struct reg（NSX-5.3-027）

Worker(req_val);              // 启动；在 proc 内部调用时同时结束调用方 proc（控制接力）
Worker.invoke(req_val);       // 并行派生：在 proc 内部启动 Worker 且不结束调用方 proc（顺序 func 中亦须使用）
busy = Worker;                // 1 位激活状态标志
finish();                     // 结束当前过程（也支持 finish;、Worker.finish();、finish Worker;）
```

- **接力（`Q(x);`）与并行派生（`Q.invoke(x);`）的区别（`NSX-4.2-014`〜`017`、`NSX-4.2-030`）**：在 `proc P` 本体内直接调用 `Q(...)` 会在下拍启动 `Q` 并于周期末**自动结束 `P`**；使用 `Q.invoke(...)` 则可在**不结束 `P`** 的前提下并行派生 `Q`（在顺序 `func` 内启动 `proc` 时也必须使用 `.invoke`）。在 `func` 体内调用不会结束调用方 `proc`，应由 `func_self` 仅返回计算结果并在 `proc` 本体内直接调用 `Q(...)` / `finish()`。
- **现代 NSX 形参寄存器独占所有权（`NSX-8.11-001`）**：在 `edition = "1.1"` 严格模式（`--compat=strict`）下，将同一寄存器重复绑定至多个 `proc_name` 形参，或在过程调用之外直接对其进行 `:=` 写入会在编译期报错 `E4012`。

## 示例：FSM 与 `proc` 协同（`FsmProcDemo`）

<!-- nsx-doc-test: id=ref04 top=FsmProcDemo verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare FsmProcDemo {
    input req_val[8];
    input ack;
    func_in start(req_val);
    func_out done(res_out);
    output res_out[8];
    output busy;
}

module FsmProcDemo {
    reg work_reg[8] = 8'd0;
    wire nv_in[8];
    wire nv_out[8];
    func_self next_val(nv_in): nv_out;
    proc_name Worker(work_reg);
    state_name ST_IDLE;
    state_name ST_WAIT;
    first_state ST_IDLE;

    func next_val {
        return nv_in + 8'd1;
    }

    state ST_IDLE {
        if (start) {
            Worker(req_val);
            goto ST_WAIT;
        }
    }

    state ST_WAIT {
        if (ack) {
            goto ST_IDLE;
        }
    }

    proc Worker {
        if (ack) {
            done(next_val(work_reg));
            finish();
        }
    }

    busy = Worker;
}
```

<StudioLink target="ref04" title="Ref 5: FsmProcDemo（func / state FSM / proc）" top="FsmProcDemo" autorun="verify" />

### 生成状态机与流程图

```sh
nsx diagram --kind fsm  --format mermaid --top FsmProcDemo
nsx diagram --kind flow --format svg     --top FsmProcDemo --output flow.svg
```
