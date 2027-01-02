<!-- SPDX-License-Identifier: Apache-2.0 -->
# Chapter 2: Baton-Relay CPU Pipeline & Divider (`proc` & `.invoke`)

Once decoding and arithmetic are ready, the next step is building the **CPU controller (pipeline)** that steps instructions through the hardware cycle by cycle.

## 1. Why CPU Control Gets Tangled in Traditional HDLs — and How NSX Fixes It

Real instructions take very different numbers of clock cycles:

- An `add` finishes in 1 execute cycle.
- A 32×32 `mul` is often split into 3 cycles to keep clock speed high.
- Integer division (`div`) takes 30+ cycles one bit at a time.
- Memory loads (`lw`) must wait for the memory bus to respond.

Tracking all of those with manual state integers and `valid` / `busy` / `stall` wires makes it easy to forget one flag and accidentally activate two stages at once.

NSX eliminates that entire class of bugs by turning each stage into a **`proc_name` that owns its own registers**, handing off work like a relay race:

```text
// Excerpt from chibiV/src/cpu.nsx: each proc_name owns its stage registers 1-to-1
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

- Calling `wb_stage(rd, alu_out, pc_plus4, 1'b1)` from inside `exec_stage` **latches the next stage's registers and automatically stops `exec_stage` at the clock edge**.
- If the instruction is a divide, multiply, or memory access, `exec_stage` simply passes the baton to `div_stage`, `mul_stage`, or `xlat_stage` instead — zero manual `valid` flags needed.

### Why `Rv32Core` Stores `x0`–`x31` in Two `mem` Banks

A RISC-V instruction reads two registers (`rs1` and `rs2`) at the same time. `Rv32Core` mirrors all 32 registers across two memories (`mem rf_a[32][32]` and `mem rf_b[32][32]`) so both reads happen simultaneously:

```text
// Excerpt from chibiV/src/cpu.nsx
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

- `decode_stage` presents the register indices and `reg_stage` receives the read values on the next cycle (substituting `32'd0` whenever the index is `x0` / `REG_ZERO`).
- Using `mem` instead of 32 resettable `reg`s lets FPGA tools map the register file into compact built-in RAM blocks instead of over 1,000 flip-flops and huge read multiplexers.

### Calling Helpers Without Stopping (`.invoke(...)`) & 3-Stage Multiply

- **Concurrent slave bus via `.invoke(...)`**: Calling `bus_rd.invoke(addr)` starts the bus-read procedure *without* terminating the caller, so the caller can wait cleanly on `if (bus_resp) { ... }`.
- **3-stage pipelined multiply**: Splitting 32×32 multiplication into `mul_stage` (four 16×16 partial products) → `mul_add_stage` (accumulate) → `mul_fin_stage` (sign restore) takes only three small `proc` blocks.

## 2. Long-Division Hardware in 80 Lines: `IntDiv<const W = 32>` (`src/div32.nsx`)

Binary division in hardware works just like pencil-and-paper long division: shift down one bit per clock, test if the divisor fits, and record `1` or `0` in the quotient. `chibiV/src/div32.nsx` implements this cleanly as a generic **`IntDiv<const W = 32>`**:

- **Generic width `<const W = 32>`**: `_clog2(W + 1)` automatically sizes the step counter, so the exact same code instantiates as an 8-bit, 16-bit, or 32-bit divider.
- **RISC-V's non-trapping edge cases in 1 cycle**: RISC-V specifies that dividing by `0` returns all 1s (`-1`) instead of crashing, and signed overflow `SIGN_MIN / -1` returns `SIGN_MIN`. `func start` routes both straight to `emit_result(...)` in 1 cycle.
- **3-stage `proc` relay**: Normal divisions flow cleanly through `run_step` (`W`-cycle subtract loop) → `neg_step` (sign restore) → `emit_result` (`done(out_reg); finish();`).
- **Start guard**: `if (~(run_step | neg_step | emit_result))` guarantees that calling `start` while busy never corrupts registers — proved conflict-free (`PROVED`) by `nsx verify --prove` in under 0.1s.

Below is the complete `chibiV/src/div32.nsx` divider (plus a 32-bit top wrapper `IntDiv32`) and a testbench covering signed `DIV`/`REM`, divide-by-zero, signed overflow, and non-default `IntDiv<8>`.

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

// Concrete 32-bit top-level instantiation for Web Studio & SMT verification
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

::: details Bundled Testbench (tests/TbIntDiv.nsx — 32-bit Corner Cases + Non-Default IntDiv&lt;8&gt;)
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

    // 1. Signed DIV: -100 / 7 == -14 (0xFFFF_FFF2)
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

    // 2. Signed REM: -100 % 7 == -2 (0xFFFF_FFFE)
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

    // 3. Divide-by-zero (1-cycle fast path): 123 / 0 == 0xFFFF_FFFF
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

    // 4. Signed overflow (1-cycle fast path): 0x8000_0000 / -1 == 0x8000_0000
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

    // 5. Non-default generic IntDiv<8>: 200 / 13 == 15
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

<StudioLink target="rv-ch02-div" edition="1.1" title="RISC-V Ch.2-A: IntDiv32 (SMT Formal Proof PROVED)" top="IntDiv32" autorun="verify" expect-verify="PROVED" label="▶ Verify IntDiv SMT Proof in Web Studio" />

<StudioLink target="rv-ch02-div" edition="1.1" title="RISC-V Ch.2-B: IntDiv32 (Divider Relay Waveform)" top="IntDiv32" autorun="sim" label="▶ Run M-Extension Divider Waveform in Web Studio" />

In [the next chapter](./03-priv-csr-and-sv32-mmu.md), we dive into the heart of Linux support: `M / S / U` privilege modes, CSR `alt` conflict aggregation, and the 2-level `Sv32` hardware page table walker embedded inside `proc xlat_stage`.
