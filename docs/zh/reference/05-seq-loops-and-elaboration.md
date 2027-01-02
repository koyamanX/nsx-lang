<!-- SPDX-License-Identifier: Apache-2.0 -->
# 6. 顺序块（`seq`）、循环与 `generate` 展开

本章介绍按周期步进的 `seq`、`label_name` / `goto`、运行时 `for` / `while` 循环以及编译期 `integer` / `variable` / `generate` 结构展开。

## 顺序块 `seq { ... }`、`label_name` 与循环

- `seq { ... }` 内每条顶层语句占用 **1 个时钟周期**；同周期并行操作用 `{ a := 1; b := 2; }` 包裹，单周期等待写 `;`。
- 单次启动序列请放在 `func` 或 `proc` 内并加保护（如 `if (~Runner) { Runner(); }`），防止重复重入引发写冲突。
- `label_name L_DONE;` 声明在 `seq` 顶部（`E4012`），配合 `L_DONE:` 与 `goto L_DONE;` 实现跨步跳转。
- `for (init; cond; update) { body }` 与 `while (cond) { body }` 可在 `seq` 中实现多周期迭代控制（`EBNF-018`〜`EBNF-022`）。
- **现代 NSX 单步语句**：在 `edition = "1.1"` 下，直接位于 `seq` 中的 `match` 语句（`NSX-8.4-007`）与动态索引数组写入 `arr[idx] := v;`（`NSX-8.7-005`）均各占 1 个执行步。

## 编译期结构展开（`integer`、`variable`、`generate`）

- `integer k;` 为编译期整数计数器；`variable rev_v[4];` 支持按位/切片组装向量；`generate (k = 0; k < N; k++) { ... }` 在编译期静态复制逻辑或子模块数组连线。
- **现代 NSX 展开语法（`const`、`const if`、`const for`、`const func`）**：在 `edition = "1.1"` 下推荐使用带作用域的 `const N = 4;`、`const if (cond) { ... } else { ... }`（未选分支跳过名字解析）、`const for (k in 0 .. N) { ... }`（`..=` 闭区间）以及兼顾常量折叠与零周期组合内联的纯函数 `const func`（`NSX-8.2`、`NSX-8.8`）。

## 示例：`generate` 位反转与 `proc` + `seq` 循环（`SeqGenDemo`）

<!-- nsx-doc-test: id=ref05 top=SeqGenDemo verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare SeqGenDemo {
    input vec_in[4];
    input abort_req;
    input hold_wait;
    func_in run();
    output rev_out[4];
    output cnt_out[4];
    output running;
}

module SeqGenDemo {
    reg step_i[4] = 4'd0;
    integer k;
    variable rev_v[4];
    proc_name Runner();

    generate (k = 0; k < 4; k++) {
        rev_v[k] = vec_in[3 - k];
    }
    rev_out = rev_v;
    cnt_out = step_i;
    running = Runner;

    func run {
        if (~Runner) {
            Runner();
        }
    }

    proc Runner seq {
        label_name L_DONE;
        for (step_i := 4'd0; step_i < 4'd3; step_i++) {
            if (abort_req) {
                goto L_DONE;
            }
        }
        while (hold_wait) {
            ;
        }
        L_DONE:
        finish();
    }
}
```

<StudioLink target="ref05" title="Ref 6: SeqGenDemo（seq / for / while / generate）" top="SeqGenDemo" autorun="verify" />
