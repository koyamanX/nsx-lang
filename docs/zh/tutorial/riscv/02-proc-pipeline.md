<!-- SPDX-License-Identifier: Apache-2.0 -->
# 第2章：接力式 CPU 流水线与除法器（`proc` 与 `.invoke`）

备好译码与运算函数后，接下来就是搭建按时钟节拍推进指令的 **CPU 控制器（流水线）**。

## 1. 为什么传统 HDL 的 CPU 控制容易混乱，而 NSX 能化繁为简

不同指令需要的时钟周期数差异很大：

- 加法（`add`）1 个执行周期即可完成
- 乘法（`mul`）常拆成 3 个周期以保持高主频
- 除法（`div`）逐位计算需要 30 多个周期
- 访存（`lw` / `sw`）必须等待总线返回数据

若手工维护状态编号与 `valid` / `busy` / `stall` 标志位，漏清一个标志就可能导致两个阶段同时覆写寄存器。

NSX 将每个阶段声明为 **独占所属寄存器的过程（`proc_name`）**，像接力棒一样交接数据，彻底解决这一难题：

```text
// 节选自 chibiV/src/cpu.nsx：每个 proc_name 一对一独占阶段寄存器
proc_name fetch_stage(pc);
proc_name if_wait_stage();
proc_name decode_stage(id_insn);
proc_name reg_stage(rr_insn, rr_imm);
proc_name exec_stage(ex_reg);
proc_name mul_stage(mul_reg);
proc_name mul_add_stage(mul_add);
proc_name mul_fin_stage(mul_fin);
proc_name div_stage(div_rd);
proc_name xlat_stage(xreq);
proc_name mem_stage(mem_req);
proc_name mem_done_stage(mem_done);
proc_name wb_stage(wb_rd, wb_val, wb_npc, wb_ret);
```

- 在 `exec_stage` 中调用 `wb_stage(rd, alu_out, pc_plus4, 1'b1)` 时，**下一阶段的寄存器会一次性锁存数据，同时当前阶段在周期末尾自动停止**。
- 遇到除法、乘法或访存时，只需把接力棒交给 `div_stage`、`mul_stage` 或 `xlat_stage`，完全不需要手工管理 `valid` 位。

### 为什么用两块 `mem` 存放 32 个通用寄存器

RISC-V 指令单次需同时读取 `rs1` 与 `rs2` 两个寄存器。`Rv32Core` 将 32 个寄存器镜像存放在 `mem rf_a[32][32]` 与 `mem rf_b[32][32]` 中，写入时双写、读取时并行双读：

```text
// 节选自 chibiV/src/cpu.nsx
rf_rs1_raw := rf_a[id_insn[19 : 15]];
rf_rs2_raw := rf_b[id_insn[24 : 20]];
...
proc wb_stage {
    if (wb_rd != REG_ZERO) {
        rf_a[wb_rd] := wb_val;
        rf_b[wb_rd] := wb_val;
    }
    minstret := if (wb_ret) inc64(minstret) else minstret;
    fetch_stage(wb_npc);
}
```

- `decode_stage` 发出寄存器编号，下一周期的 `reg_stage` 收到读出值（若为 `x0` / `REG_ZERO` 则替换为 `32'd0`）。
- 使用 `mem` 而非 32 个普通 `reg`，可让 FPGA 工具直接映射到片内 RAM 块，省去上千个触发器与庞大的读多路器。

### 不结束自身的并发调用 `.invoke(...)` 与三级乘法流水线

- **用 `.invoke(...)` 启动总线读过程**：调用 `bus_rd.invoke(addr)` 会启动从总线过程而 **不结束调用方**，调用方可原地等待 `if (bus_resp) { ... }`。
- **三级流水线乘法器**：把 32×32 乘法拆成 `mul_stage`（4 路 16×16 部分积）→ `mul_add_stage`（累加）→ `mul_fin_stage`（符号恢复）三个轻量 `proc`，轻松跑出高主频。

## 2. 像手算竖式一样的 80 行除法器：`IntDiv<const W = 32>`（`src/div32.nsx`）

硬件里的二进制除法就像小学竖式除法：每拍移下 1 位、试减除数、决定商位是 `1` 还是 `0`。`chibiV/src/div32.nsx` 将其写成宽度参数化的 **`IntDiv<const W = 32>`**：

- **泛型位宽 `<const W = 32>`**：用 `_clog2(W + 1)` 自动算出计数器宽度，同一份代码即可实例化为 8 位、16 位或 32 位除法器。
- **单周期处理 RISC-V 无异常边界规则**：RISC-V 规定除以 `0` 返回全 1（`-1`），最小负数除以 `-1` 溢出返回最小负数；`func start` 对这两种情况单周期直达 `emit_result(...)`。
- **三级 `proc` 接力**：常规路径依次经过 `run_step`（`W` 周期减法循环）→ `neg_step`（符号恢复）→ `emit_result`（`done(out_reg); finish();`）。
- **防重入守卫**：`if (~(run_step | neg_step | emit_result))` 保证运算中途再次触发 `start` 也不会破坏寄存器，`nsx verify --prove` 在 0.1 秒内给出 `PROVED`。

以下是完整的 `chibiV/src/div32.nsx` 源码（附 32 位顶层封装 `IntDiv32`）及覆盖有符号 `DIV`/`REM`、除零、溢出与 8 位 `IntDiv<8>` 的测试平台。

<!-- nsx-doc-test: edition=1.1 group=rv-ch02-div path=src/IntDiv.nsx top=IntDiv32 verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
// Parameterized W-bit RISC-V M-extension divider/remainder using func_in, func_out, and proc relay

declare IntDiv<const W = 32> {
    input dividend[W];
    input divisor[W];
    input is_signed;
    input is_rem;
    output result[W];
    func_in start(dividend, divisor, is_signed, is_rem);
    func_out done(result);
}

module IntDiv<const W = 32> {
    const CNT_W = _clog2(W + 1);
    const bit<W> SIGN_MIN = W'(1) << (W - 1);
    const bit<W> ALL_ONES = ~W'(0);

    reg step_cnt[CNT_W] = 0;
    reg quot_reg[W] = 0;
    reg rem_reg[W] = 0;
    reg div_reg[W] = 0;
    reg res_neg = 1'b0;
    reg rem_sel = 1'b0;
    reg neg_val[W] = 0;
    reg neg_sign = 1'b0;
    reg out_reg[W] = 0;

    proc_name run_step(step_cnt, quot_reg, rem_reg, div_reg, res_neg, rem_sel);
    proc_name neg_step(neg_val, neg_sign);
    proc_name emit_result(out_reg);

    func start {
        wire dividend_neg;
        wire divisor_neg;
        dividend_neg = is_signed & dividend[W - 1];
        divisor_neg = is_signed & divisor[W - 1];

        if (~(run_step | neg_step | emit_result)) {
            if ((divisor == W'(0)) | (is_signed & (dividend == SIGN_MIN) & (divisor == ALL_ONES))) {
                emit_result(if (divisor == W'(0))(if (is_rem) dividend else ALL_ONES)
                    else(if (is_rem) W'(0) else SIGN_MIN));
            } else {
                run_step(CNT_W'(W),
                    if (dividend_neg)(W'(0) - dividend) else dividend,
                    W'(0),
                    if (divisor_neg)(W'(0) - divisor) else divisor,
                    if (is_rem) dividend_neg else(dividend_neg ^ divisor_neg),
                    is_rem);
            }
        }
    }

    proc run_step {
        wire trial_rem[W + 1];
        wire trial_diff[W + 1];
        wire next_rem[W];
        wire next_quot[W];

        trial_rem = { 1'b0, rem_reg[W - 2 : 0], quot_reg[W - 1] };
        trial_diff = trial_rem - { 1'b0, div_reg };
        next_rem = if (~trial_diff[W]) trial_diff[W - 1 : 0] else trial_rem[W - 1 : 0];
        next_quot = { quot_reg[W - 2 : 0], ~trial_diff[W] };

        if (step_cnt == CNT_W'(1)) {
            neg_step(if (rem_sel) next_rem else next_quot, res_neg);
        } else {
            run_step(step_cnt - CNT_W'(1), next_quot, next_rem, div_reg, res_neg, rem_sel);
        }
    }

    proc neg_step {
        emit_result(if (neg_sign)(W'(0) - neg_val) else neg_val);
    }

    proc emit_result {
        done(out_reg);
        finish();
    }
}

// 32 位顶层实例化封装（供 Web Studio 与 SMT 形式化验证使用）
declare IntDiv32 {
    input dividend[32];
    input divisor[32];
    input is_signed;
    input is_rem;
    output result[32];
    func_in start(dividend, divisor, is_signed, is_rem);
    func_out done(result);
}

module IntDiv32 {
    IntDiv<32> u_div;

    func start {
        u_div.start(dividend, divisor, is_signed, is_rem);
    }

    func u_div.done {
        done(u_div.result);
    }
}
```

::: details 配套测试平台（tests/TbIntDiv.nsx — 32 位边界用例 + 非默认 IntDiv&lt;8&gt;）
<!-- nsx-doc-test: edition=1.1 group=rv-ch02-div path=tests/TbIntDiv.nsx -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare TbIntDiv simulation {}

module TbIntDiv {
    IntDiv32 dut32;
    IntDiv<8> dut8;
    reg cyc[10] = 10'd0;

    state_name S_DIV_START;
    state_name S_DIV_WAIT;
    state_name S_REM_START;
    state_name S_REM_WAIT;
    state_name S_ZERO_START;
    state_name S_ZERO_WAIT;
    state_name S_OVF_START;
    state_name S_OVF_WAIT;
    state_name S_W8_START;
    state_name S_W8_WAIT;
    first_state S_DIV_START;

    cyc := cyc + 10'd1;
    if (cyc == 10'd300) {
        _stop("TbIntDiv timeout");
    }

    // 1. 有符号 DIV: -100 / 7 == -14 (0xFFFF_FFF2)
    state S_DIV_START {
        dut32.start(32'hFFFF_FF9C, 32'd7, 1'b1, 1'b0);
        goto S_DIV_WAIT;
    }
    state S_DIV_WAIT {
        if (dut32.done) {
            if (dut32.result != 32'hFFFF_FFF2) _stop("DIV mismatch: 0x%x", dut32.result);
            goto S_REM_START;
        }
    }

    // 2. 有符号 REM: -100 % 7 == -2 (0xFFFF_FFFE)
    state S_REM_START {
        dut32.start(32'hFFFF_FF9C, 32'd7, 1'b1, 1'b1);
        goto S_REM_WAIT;
    }
    state S_REM_WAIT {
        if (dut32.done) {
            if (dut32.result != 32'hFFFF_FFFE) _stop("REM mismatch: 0x%x", dut32.result);
            goto S_ZERO_START;
        }
    }

    // 3. 除零（单周期直出）: 123 / 0 == 0xFFFF_FFFF
    state S_ZERO_START {
        dut32.start(32'd123, 32'd0, 1'b0, 1'b0);
        goto S_ZERO_WAIT;
    }
    state S_ZERO_WAIT {
        if (dut32.done) {
            if (dut32.result != 32'hFFFF_FFFF) _stop("DIV0 mismatch: 0x%x", dut32.result);
            goto S_OVF_START;
        }
    }

    // 4. 有符号溢出（单周期直出）: 0x8000_0000 / -1 == 0x8000_0000
    state S_OVF_START {
        dut32.start(32'h8000_0000, 32'hFFFF_FFFF, 1'b1, 1'b0);
        goto S_OVF_WAIT;
    }
    state S_OVF_WAIT {
        if (dut32.done) {
            if (dut32.result != 32'h8000_0000) _stop("OVF mismatch: 0x%x", dut32.result);
            goto S_W8_START;
        }
    }

    // 5. 非默认泛型宽度 IntDiv<8>: 200 / 13 == 15
    state S_W8_START {
        dut8.start(8'd200, 8'd13, 1'b0, 1'b0);
        goto S_W8_WAIT;
    }
    state S_W8_WAIT {
        if (dut8.done) {
            if (dut8.result != 8'd15) _stop("IntDiv<8> mismatch: %d", dut8.result);
            _display("TbIntDiv PASS (cycles=%d)", cyc);
            _finish();
        }
    }
}
```
:::

<StudioLink target="rv-ch02-div" edition="1.1" title="RISC-V 第2章-A: IntDiv32（SMT 形式化证明 PROVED）" top="IntDiv32" autorun="verify" expect-verify="PROVED" label="▶ 在 Web Studio 中验证 IntDiv SMT 证明" />

<StudioLink target="rv-ch02-div" edition="1.1" title="RISC-V 第2章-B: IntDiv32（除法接力波形）" top="IntDiv32" autorun="sim" label="▶ 在 Web Studio 中查看 M 扩展除法器波形" />

[下一章](./03-priv-csr-and-sv32-mmu.md)将剖析启动 Linux 的关键核心：`M / S / U` 特权模式、CSR 的 `alt` 冲突聚合，以及嵌入 `proc xlat_stage` 的两级 `Sv32` 硬件页表遍历器。
