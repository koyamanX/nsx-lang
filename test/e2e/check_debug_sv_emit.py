#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Binary E2E test suite for the -O0 1:1 behavioral Debug SV emitter (#119)."""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

REPO_ROOT = Path(__file__).resolve().parents[2]

# 1. Parallel func_in / func_self OR driving (NSX-3.2-002), alt (LSB0), any, variable
SCENARIO_COMB_CTRL_NSX = """\
declare AluMuxUnit {
    input a[8];
    input b[8];
    input sel_bits[2];
    input mask_flags[3];
    output bus_y[8];
    output hit_any;
    output shared_tag[4];
    func_in op_add(a, b) : bus_y;
    func_in op_mix(a, b) : bus_y;
}
module AluMuxUnit {
    wire xform_in[8];
    wire xform_out[8];
    wire pulse_a;
    wire pulse_b;
    wire alt_nibble[4];
    variable scratch_v[8];
    reg acc_r[8] = 8'h10;
    func_self byte_xform(xform_in) : xform_out;
    func_self mark_hit();

    func byte_xform {
        return (xform_in ^ 8'h3C) + 8'h05;
    }
    func mark_hit {
        hit_any = 1'b1;
    }
    func op_add {
        mark_hit();
        pulse_a = 1'b1;
        acc_r := a + b;
        return a + b + acc_r;
    }
    func op_mix {
        mark_hit();
        pulse_b = 1'b1;
        return byte_xform(a) ^ b;
    }

    // variable sequential overwrite + conditional slice update (NSX-5.1-017, NSX-5.1-022)
    // and alt LSB bit-0 selection (NSX-3.2-015)
    scratch_v = acc_r;
    scratch_v = scratch_v + 8'h02;
    if (sel_bits[1]) {
        scratch_v[3:0] = 4'hC;
    }
    alt {
        sel_bits: {
            alt_nibble = 4'hA;
        }
        mask_flags[1]: {
            alt_nibble = ~scratch_v[3:0];
        }
        else: {
            alt_nibble = scratch_v[7:4];
        }
    }

    // any executes all matching branches in parallel
    any {
        mask_flags[0]: shared_tag = 4'h3;
        mask_flags[2]: mark_hit();
    }
    if (~mask_flags[0]) {
        shared_tag = alt_nibble;
    }
    if (pulse_a | pulse_b) {
        hit_any = 1'b1;
    }
}
"""

# 2. Multi-state FSM with first_state, state, and goto
SCENARIO_FSM_NSX = """\
declare PacketFsm {
    input start_pkt;
    input has_body;
    input err_flag;
    input payload[8];
    output phase_code[3];
    output checksum[8];
    output pkt_done;
}
module PacketFsm {
    reg sum_r[8] = 8'h00;
    state_name ST_BOOT, ST_IDLE, ST_HDR, ST_BODY, ST_CRC, ST_ERR;
    first_state ST_IDLE;

    checksum = sum_r;

    state ST_BOOT {
        phase_code = 3'd0;
        goto ST_IDLE;
    }
    state ST_IDLE {
        phase_code = 3'd1;
        if (start_pkt) {
            sum_r := payload;
            goto ST_HDR;
        }
    }
    state ST_HDR {
        phase_code = 3'd2;
        if (err_flag) {
            goto ST_ERR;
        } else if (has_body) {
            sum_r := sum_r ^ payload;
            goto ST_BODY;
        } else {
            goto ST_CRC;
        }
    }
    state ST_BODY {
        phase_code = 3'd3;
        sum_r := sum_r + payload;
        goto ST_CRC;
    }
    state ST_CRC {
        phase_code = 3'd4;
        pkt_done = 1'b1;
        goto ST_IDLE;
    }
    state ST_ERR {
        phase_code = 3'd7;
        sum_r := 8'hEE;
        goto ST_IDLE;
    }
}
"""

# 3. proc (handoff, fork .invoke, finish) + seq (steps, while, for, label goto)
SCENARIO_PROC_SEQ_NSX = """\
declare SeqProcEngine {
    input kick_proc;
    input kick_seq;
    input skip_loop;
    input seed_in[8];
    output total_out[8];
    output bg_ticks[4];
    output busy_flag;
}
module SeqProcEngine {
    reg seed_arg[8] = 8'h00;
    reg work_arg[8] = 8'h00;
    reg bg_arg[4] = 4'h0;
    reg acc_val[8] = 8'h00;
    reg loop_idx[4] = 4'h0;
    reg bg_cnt[4] = 4'h0;

    proc_name p_load(seed_arg);
    proc_name p_compute(work_arg);
    proc_name p_bg(bg_arg);

    if (kick_proc) {
        p_load(seed_in);
    }

    proc p_load {
        p_bg.invoke(seed_arg[3:0]);
        p_compute(seed_arg + 8'h02);
    }

    proc p_bg {
        seq {
            bg_cnt := bg_arg + 4'h1;
            {
                bg_cnt := bg_cnt + 4'h1;
                finish;
            }
        }
    }

    proc p_compute {
        seq {
            label_name L_DONE;
            {
                acc_val := work_arg;
                if (skip_loop) {
                    goto L_DONE;
                }
            }
            for (loop_idx := 4'd0; loop_idx < 4'd3; loop_idx++) {
                acc_val := acc_val + {4'h0, loop_idx} + 8'h01;
            }
            while (acc_val[0]) {
                acc_val := acc_val + 8'h01;
            }
            L_DONE: {
                acc_val := acc_val ^ 8'h50;
                finish;
            }
        }
    }

    if (kick_seq) {
        seq {
            acc_val := seed_in;
            acc_val := acc_val + 8'h10;
        }
    }

    total_out = acc_val;
    bg_ticks = bg_cnt;
    busy_flag = p_load | p_compute | p_bg;
}
"""

# 4. Packed struct + mem (_readmemh + read/write) + hierarchy (u0, array u[2], func_out callback) + inout
SCENARIO_STRUCT_MEM_HIER_NSX = """\
struct LaneWord {
    tag[3];
    data[5];
};

declare ScaleLane {
    param_int BIAS = 1;
    input raw_x[5];
    output scaled_y[5];
    output audit_val[5];
    input audit_mask[5];
    func_in xform(raw_x) : scaled_y;
    func_out on_audit(audit_val) : audit_mask;
}
module ScaleLane {
    reg hist_r[5] = 5'd0;
    func xform {
        hist_r := raw_x + 5'(BIAS);
        return (raw_x + hist_r) ^ on_audit(raw_x);
    }
}

declare AccumTile {
    input din[8];
    output dout[8];
}
module AccumTile {
    reg tap_r[8] = 8'h03;
    tap_r := din ^ tap_r;
    dout = tap_r;
}

declare SubsysTop {
    input wr_en;
    input rd_idx[2];
    input wr_idx[2];
    input pkt_in[8];
    input lane_en;
    input pad_drv_en;
    inout ext_pad[4];
    output merged_out[16];
    output pad_mon[4];
}
module SubsysTop {
    AccumTile u0;
    ScaleLane lanes[2];
    ScaleLane wide_lane(BIAS=3);

    LaneWord wire cur_word;
    LaneWord reg saved_word = {3'b010, 5'd7};
    LaneWord wire word_pair[2];
    mem coeff_mem[4][8];
    reg cb_hits[4] = 4'h0;
    wire l0_v[5], l1_v[5], lw_v[5];

    _readmemh("coeffs.hex", coeff_mem);

    cur_word.tag = pkt_in[7:5];
    cur_word.data = pkt_in[4:0];
    if (wr_en) {
        coeff_mem[wr_idx] := pkt_in;
        saved_word := cur_word;
    }

    word_pair[0] = cur_word;
    word_pair[1] = saved_word;

    u0.din = coeff_mem[rd_idx] ^ {word_pair[1].tag, word_pair[0].data};

    func lanes[0].on_audit {
        cb_hits := cb_hits + 4'h1;
        return lanes[0].audit_val ^ 5'b00101;
    }
    func lanes[1].on_audit {
        return lanes[1].audit_val ^ 5'b10010;
    }
    func wide_lane.on_audit {
        return 5'b00001;
    }

    if (lane_en) {
        l0_v = lanes[0].xform(cur_word.data);
        l1_v = lanes[1].xform(saved_word.data);
        lw_v = wide_lane.xform(u0.dout[4:0]);
    }

    if (pad_drv_en) {
        ext_pad = cb_hits;
    }
    pad_mon = ext_pad;
    merged_out = {u0.dout, l0_v[2:0], (l1_v ^ lw_v)};
}
"""

# 5. Parallel reg write conflict (NSX-3.2-018) & parallel FSM goto conflict (NSX-4.3-015) + sim tasks
SCENARIO_CONFLICT_GUARD_NSX = """\
declare HazardProbe {
    input wr_a;
    input wr_b;
    input val_a[8];
    input val_b[8];
    input jmp_same;
    input jmp_m1;
    input jmp_m2;
    output reg_obs[8];
    output fsm_obs[2];
}
module HazardProbe {
    reg shared_r[8] = 8'h22;
    state_name M0, M1, M2;
    first_state M0;

    state M0 { fsm_obs = 2'd0; }
    state M1 { fsm_obs = 2'd1; }
    state M2 { fsm_obs = 2'd2; }

    if (wr_a) {
        shared_r := val_a;
    }
    if (wr_b) {
        shared_r := val_b;
    }
    if (jmp_same) {
        goto M1;
    }
    if (jmp_same) {
        goto M1;
    }
    if (jmp_m1) {
        goto M1;
    }
    if (jmp_m2) {
        goto M2;
    }
    reg_obs = shared_r;
}
"""

SCENARIO_SIM_BENCH_NSX = """\
declare AutoSimBench simulation {
    output tick_q[8];
}
module AutoSimBench {
    reg step_r[8] = 8'd4;
    tick_q = step_r;
    if (step_r == 8'd5) {
        _monitor("mon_step=%0d", step_r);
    }
    _init {
        seq {
            {
                step_r := step_r + 8'd1;
                _write("t0=%0d ", _time);
                _display("r0=%0d", step_r);
            }
            _delay(2);
            {
                step_r := step_r + 8'd3;
                _display("t1=%0d r1=%0d", _time, step_r);
            }
            {
                _display("t2=%0d r2=%0d", _time, step_r);
                _finish("BENCH_COMPLETE");
            }
        }
    }
}
"""

# 7. Regression suite for PR #222 review findings:
#    - Distinct struct member parallel updates (p.lo := ...; p.hi := ...;) without conflict
#    - Parenthesized dynamic bit-selection ternary under !a[i] and ~a[i]
#    - Expression-level IncDec register writes (y := x++) in final stage of multi-stage seq while/for
SCENARIO_REVIEW_LOCKSTEP_NSX = """\
struct PairNib {
    hi[4];
    lo[4];
};

declare ReviewSynthRegressions {
    input upd_split;
    input upd_whole;
    input in_hi[4];
    input in_lo[4];
    input scalar_a;
    input scalar_b;
    input bit_idx[2];
    input start_while;
    input start_for;
    output pair_out[8];
    output not_a_bit;
    output inv_a_bit;
    output not_xor_bit;
    output while_stages[4];
    output while_last_y[4];
    output for_stages[4];
}
module ReviewSynthRegressions {
    PairNib reg p = {4'hA, 4'h5};
    reg wx[4] = 4'd0;
    reg wy[4] = 4'd0;
    reg witers[4] = 4'd0;
    reg wstages[4] = 4'd0;
    reg fi[4] = 4'd0;
    reg fz[4] = 4'd0;
    reg fy[4] = 4'd0;
    reg fstages[4] = 4'd0;

    if (upd_split) {
        p.lo := in_lo;
        p.hi := in_hi;
    }
    if (upd_whole) {
        p := {in_hi, in_lo};
    }

    if (start_while) {
        seq {
            {
                wx := 4'd1;
                witers := 4'd0;
                wstages := 4'd0;
            }
            while (wx != 4'd0) {
                {
                    wx := 4'd0;
                    wstages := wstages + 4'd1;
                }
                if (witers < 4'd2) {
                    wy := wx++;
                    witers := witers + 4'd1;
                }
            }
        }
    }

    if (start_for) {
        seq {
            {
                fz := 4'd1;
                fstages := 4'd0;
            }
            for (fi := 4'd0; (fi < 4'd3) && (fz != 4'd0); fi++) {
                {
                    fz := 4'd0;
                    fstages := fstages + 4'd1;
                }
                if (fi < 4'd2) {
                    fy := fz++;
                }
            }
        }
    }

    pair_out = {p.hi, p.lo};
    not_a_bit = !scalar_a[bit_idx];
    inv_a_bit = ~scalar_a[bit_idx];
    not_xor_bit = !(scalar_a ^ scalar_b)[bit_idx];
    while_stages = wstages;
    while_last_y = wy;
    for_stages = fstages;
}
"""

# 8. Simulation builtin (_time) in seq guard + overlapping long _delay(40) in proc seq
SCENARIO_SIM_GUARD_LONG_DELAY_NSX = """\
declare SimGuardLongDelay simulation {
    input kick_q;
    output time_seq_out[8];
    output second_hits[8];
    output q_active;
}
module SimGuardLongDelay {
    reg time_r[8] = 8'h00;
    reg hits_r[8] = 8'h00;
    func_self second();
    proc_name Q();

    func second {
        hits_r := hits_r + 8'd1;
    }

    if (_time == 64'd4) {
        seq {
            time_r := 8'hA1;
            time_r := time_r + 8'h05;
        }
    }

    if (kick_q) {
        Q();
    }

    proc Q {
        seq {
            _delay(40);
            second();
        }
    }

    time_seq_out = time_r;
    second_hits = hits_r;
    q_active = Q;
}
"""

# 9. Struct member vs whole-struct parallel write conflict hazard probe
SCENARIO_STRUCT_CONFLICT_NSX = """\
struct SplitByte {
    hi[4];
    lo[4];
};

declare StructHazardProbe {
    input wr_split;
    input wr_whole;
    input wr_lo_a;
    input wr_lo_b;
    input val_hi[4];
    input val_lo[4];
    input alt_lo[4];
    output q_hi[4];
    output q_lo[4];
}
module StructHazardProbe {
    SplitByte reg p = {4'h3, 4'hC};

    if (wr_split) {
        p.lo := val_lo;
        p.hi := val_hi;
    }
    if (wr_whole) {
        p := {val_hi, val_lo};
    }
    if (wr_lo_a) {
        p.lo := alt_lo;
    }
    if (wr_lo_b) {
        p.lo := 4'hE;
    }

    q_hi = p.hi;
    q_lo = p.lo;
}
"""


def invoke_proc(cmd: list[str], *, cwd: Path | None = None) -> subprocess.CompletedProcess[str]:
    return subprocess.run(cmd, cwd=cwd, capture_output=True, text=True)


def locate_tool(override: Path | None, bin_name: str, peer: Path | None) -> Path | None:
    if override is not None and override.is_file():
        return override.resolve()
    ext = ".exe" if os.name == "nt" else ""
    via_path = shutil.which(bin_name)
    if via_path:
        return Path(via_path).resolve()
    candidates = [
        REPO_ROOT / ".tools" / "circt" / "firtool-1.164.0" / "bin" / f"{bin_name}{ext}",
        REPO_ROOT / ".tools" / "usr-tools" / "usr" / "bin" / f"{bin_name}{ext}",
    ]
    if peer is not None:
        candidates.insert(0, peer.resolve().parent / f"{bin_name}{ext}")
    for cand in candidates:
        if cand.is_file():
            return cand.resolve()
    return None


def assert_clean_1to1_sv(
    sv_path: Path,
    circt_verilog: Path | None,
    label: str,
    *,
    expect_comb: bool = True,
    expect_ff: bool = True,
) -> str:
    text = sv_path.read_text(encoding="utf-8")
    for forbidden in ("_GEN", "_RANDOM", "ENABLE_INITIAL_REG_"):
        assert forbidden not in text, f"unexpected CIRCT artifact {forbidden!r} in {label}:\n{text}"
    if expect_comb:
        assert "always_comb begin" in text, f"missing always_comb in {label}:\n{text}"
    if expect_ff:
        assert "always_ff @(" in text, f"missing always_ff in {label}:\n{text}"
    assert re.search(r"//\s*\S+\.nsx:\d+", text) is not None, (
        f"missing source location comments '// <file>.nsx:<line>' in {label}:\n{text}"
    )
    if circt_verilog is not None:
        res = invoke_proc([str(circt_verilog), "--parse-only", str(sv_path)])
        assert res.returncode == 0, (
            f"circt-verilog --parse-only failed for {label}:\n{res.stderr}\nSV:\n{text}"
        )
    return text


def build_and_run_verilator(
    verilator: Path,
    sv_files: list[Path],
    work_dir: Path,
    tag: str,
) -> subprocess.CompletedProcess[str]:
    mdir = work_dir / f"vobj_{tag}"
    mdir.mkdir(parents=True, exist_ok=True)
    exe_name = f"vsim_{tag}"
    comp = invoke_proc(
        [
            str(verilator),
            "--binary",
            "-sv",
            "-Wno-lint",
            "-Wno-fatal",
            "--Mdir",
            str(mdir),
            "--top-module",
            "tb_lockstep",
            "-o",
            exe_name,
            *[str(p) for p in sv_files],
        ],
        cwd=work_dir,
    )
    assert comp.returncode == 0, (
        f"Verilator build failed ({tag}):\nstdout:\n{comp.stdout}\nstderr:\n{comp.stderr}"
    )
    return invoke_proc([str(mdir / exe_name)], cwd=work_dir)


def run_three_way_lockstep(
    *,
    runner_exe: Path,
    nsxc_exe: Path | None,
    firtool: Path | None,
    circt_verilog: Path | None,
    verilator: Path | None,
    work_dir: Path,
    tag: str,
    nsx_source: str,
    top_module: str,
    inputs: list[tuple[str, int]],
    outputs: list[tuple[str, int]],
    inouts: list[tuple[str, int]],
    vectors: list[dict[str, int | str]],
    extra_compile_flags: list[str] | None = None,
    clock_name: str = "m_clock",
    reset_name: str = "p_reset",
    clock_rising: bool = True,
    reset_active_high: bool = True,
) -> str:
    work_dir.mkdir(parents=True, exist_ok=True)
    nsx_file = work_dir / f"{tag}.nsx"
    nsx_file.write_text(nsx_source, encoding="utf-8", newline="\n")
    flags = list(extra_compile_flags or [])

    dbg_sv = work_dir / f"{tag}.o0.sv"
    emit_cmd = [str(runner_exe), "--check", "-O0", "--top", top_module, *flags, "--emit-debug-sv", str(dbg_sv), str(nsx_file)]
    r_emit = invoke_proc(emit_cmd, cwd=work_dir)
    assert r_emit.returncode == 0, f"--emit-debug-sv failed ({tag}):\n{r_emit.stderr}"
    dbg_text = assert_clean_1to1_sv(dbg_sv, circt_verilog, tag)

    # 1. Run NSXSim cycle-by-cycle
    out_names = [nm for nm, _ in outputs] + [nm for nm, _ in inouts]
    stim_lines = ["reset_on", "tick", "reset_off"]
    for vec in vectors:
        assigns = []
        for in_name, in_w in inputs:
            val = vec.get(in_name, 0)
            assigns.append(f"{in_name}={in_w}'d{int(val)}")
        for io_name, io_w in inouts:
            raw_v = vec.get(io_name, "z" * io_w)
            if isinstance(raw_v, str):
                assigns.append(f"{io_name}={io_w}'b{raw_v}")
            else:
                assigns.append(f"{io_name}={io_w}'d{int(raw_v)}")
        if assigns:
            stim_lines.append("drive " + " ".join(assigns))
        stim_lines.append("sample " + " ".join(out_names))
        stim_lines.append("tick")
        stim_lines.append("sample " + " ".join(out_names))

    stim_file = work_dir / f"{tag}.stim"
    stim_file.write_text("\n".join(stim_lines) + "\n", encoding="utf-8", newline="\n")
    sim_json = work_dir / f"{tag}.sim.json"
    r_sim = invoke_proc(
        [
            str(runner_exe),
            "--sim",
            "--top",
            top_module,
            *flags,
            "--sim-stim",
            str(stim_file),
            "--sim-json",
            str(sim_json),
            str(nsx_file),
        ],
        cwd=work_dir,
    )
    assert r_sim.returncode == 0, f"NSXSim failed ({tag}):\n{r_sim.stderr}"
    nsxsim_samples = json.loads(sim_json.read_text(encoding="utf-8"))["scripted_samples"]
    assert len(nsxsim_samples) == 2 * len(vectors)

    if verilator is None:
        return dbg_text

    # 2. Generate Verilator lockstep testbench for -O0 (and -O2 when nsxc+firtool available)
    clk_idle = "1'b0" if clock_rising else "1'b1"
    clk_act = "1'b1" if clock_rising else "1'b0"
    rst_on = "1'b1" if reset_active_high else "1'b0"
    rst_off = "1'b0" if reset_active_high else "1'b1"

    tb_lines = [
        "module tb_lockstep;",
        f"  logic {clock_name} = {clk_idle};",
        f"  logic {reset_name} = {rst_on};",
    ]
    port_conns = [f".{clock_name}({clock_name})", f".{reset_name}({reset_name})"]
    for nm, w in inputs:
        decl_rng = f"[{w - 1}:0] " if w > 1 else ""
        tb_lines.append(f"  logic {decl_rng}{nm} = '0;")
        port_conns.append(f".{nm}({nm})")
    for nm, w in outputs:
        decl_rng = f"[{w - 1}:0] " if w > 1 else ""
        tb_lines.append(f"  logic {decl_rng}{nm};")
        port_conns.append(f".{nm}({nm})")
    for nm, w in inouts:
        decl_rng = f"[{w - 1}:0] " if w > 1 else ""
        tb_lines.append(f"  wire {decl_rng}{nm};")
        tb_lines.append(f"  logic {nm}__tb_oe = 1'b0;")
        tb_lines.append(f"  logic {decl_rng}{nm}__tb_val = '0;")
        tb_lines.append(f"  assign {nm} = {nm}__tb_oe ? {nm}__tb_val : {w}'bz;")
        port_conns.append(f".{nm}({nm})")

    tb_lines.append(f"  {top_module} dut ({', '.join(port_conns)});")
    fmt_parts = " ".join(f"{nm}=%b" for nm in out_names)
    arg_parts = ", ".join(out_names)
    tb_lines.extend(
        [
            "  task automatic emit_sample;",
            "    begin",
            f'      $display("SMP {fmt_parts}", {arg_parts});',
            "    end",
            "  endtask",
            "  task automatic pulse_clk;",
            "    begin",
            f"      #5 {clock_name} = {clk_act};",
            f"      #5 {clock_name} = {clk_idle};",
            "    end",
            "  endtask",
            "  initial begin",
            f"    {reset_name} = {rst_on};",
            "    pulse_clk();",
            f"    {reset_name} = {rst_off};",
            "    #1;",
        ]
    )
    for vec in vectors:
        for in_name, in_w in inputs:
            val = int(vec.get(in_name, 0))
            tb_lines.append(f"    {in_name} = {in_w}'d{val};")
        for io_name, io_w in inouts:
            raw_v = vec.get(io_name, "z" * io_w)
            if isinstance(raw_v, str) and set(raw_v.lower()) == {"z"}:
                tb_lines.append(f"    {io_name}__tb_oe = 1'b0;")
                tb_lines.append(f"    {io_name}__tb_val = {io_w}'d0;")
            elif isinstance(raw_v, str):
                tb_lines.append(f"    {io_name}__tb_oe = 1'b1;")
                tb_lines.append(f"    {io_name}__tb_val = {io_w}'b{raw_v};")
            else:
                tb_lines.append(f"    {io_name}__tb_oe = 1'b1;")
                tb_lines.append(f"    {io_name}__tb_val = {io_w}'d{int(raw_v)};")
        tb_lines.append("    #1; emit_sample();")
        tb_lines.append("    pulse_clk();")
        tb_lines.append("    #1; emit_sample();")
    tb_lines.extend(["    $finish;", "  end", "endmodule"])

    tb_sv = work_dir / f"tb_{tag}.sv"
    tb_sv.write_text("\n".join(tb_lines) + "\n", encoding="utf-8", newline="\n")

    def parse_verilator_samples(stdout_txt: str) -> list[dict[str, str]]:
        parsed: list[dict[str, str]] = []
        for ln in stdout_txt.splitlines():
            ln = ln.strip()
            if not ln.startswith("SMP "):
                continue
            row: dict[str, str] = {}
            for tok in ln[4:].split():
                k, v = tok.split("=", 1)
                row[k] = v.lower()
            parsed.append(row)
        return parsed

    v_o0 = build_and_run_verilator(verilator, [dbg_sv, tb_sv], work_dir, f"{tag}_o0")
    assert v_o0.returncode == 0, f"Verilator -O0 run failed ({tag}):\n{v_o0.stdout}\n{v_o0.stderr}"
    o0_samples = parse_verilator_samples(v_o0.stdout)
    assert len(o0_samples) == len(nsxsim_samples), (
        f"sample count mismatch in {tag}: O0={len(o0_samples)} vs NSXSim={len(nsxsim_samples)}"
    )

    for idx, (o0_row, sim_row) in enumerate(zip(o0_samples, nsxsim_samples)):
        for nm in out_names:
            sim_bits = sim_row[nm]["bin"].lower()
            o0_bits = o0_row[nm]
            # Verilator 2-state/tri-state boundary: compare exact 0/1 bits when no x/z,
            # and verify matching bit pattern across all cycles.
            assert o0_bits == sim_bits, (
                f"{tag} sample #{idx} port {nm!r} mismatch: "
                f"-O0 Verilator={o0_bits!r} vs NSXSim={sim_bits!r}\nSV:\n{dbg_text}"
            )

    if nsxc_exe is not None and firtool is not None:
        o2_sv = work_dir / f"{tag}.o2.sv"
        r_o2 = invoke_proc(
            [
                str(nsxc_exe),
                "-O2",
                "--top",
                top_module,
                *flags,
                "--firtool",
                str(firtool),
                "--output",
                str(o2_sv),
                str(nsx_file),
            ],
            cwd=work_dir,
        )
        assert r_o2.returncode == 0, f"-O2 compile failed ({tag}):\n{r_o2.stderr}"
        v_o2 = build_and_run_verilator(verilator, [o2_sv, tb_sv], work_dir, f"{tag}_o2")
        assert v_o2.returncode == 0, f"Verilator -O2 run failed ({tag}):\n{v_o2.stdout}\n{v_o2.stderr}"
        o2_samples = parse_verilator_samples(v_o2.stdout)
        assert o0_samples == o2_samples, (
            f"{tag} -O0 vs -O2 Verilator mismatch:\nO0={o0_samples}\nO2={o2_samples}"
        )

    return dbg_text


def verify_comb_ctrl_scenario(
    runner: Path,
    nsxc: Path | None,
    firtool: Path | None,
    circt_verilog: Path | None,
    verilator: Path | None,
    area: Path,
) -> str:
    vectors: list[dict[str, int | str]] = [
        {"op_add": 1, "op_mix": 0, "a": 12, "b": 5, "sel_bits": 0b10, "mask_flags": 0b000},
        {"op_add": 0, "op_mix": 1, "a": 0x5A, "b": 0x13, "sel_bits": 0b01, "mask_flags": 0b001},
        {"op_add": 0, "op_mix": 0, "a": 3, "b": 7, "sel_bits": 0b10, "mask_flags": 0b110},
        {"op_add": 1, "op_mix": 0, "a": 20, "b": 9, "sel_bits": 0b11, "mask_flags": 0b101},
        {"op_add": 0, "op_mix": 1, "a": 0xA5, "b": 0x0F, "sel_bits": 0b00, "mask_flags": 0b000},
    ]
    sv_txt = run_three_way_lockstep(
        runner_exe=runner,
        nsxc_exe=nsxc,
        firtool=firtool,
        circt_verilog=circt_verilog,
        verilator=verilator,
        work_dir=area / "s1_comb",
        tag="comb_ctrl",
        nsx_source=SCENARIO_COMB_CTRL_NSX,
        top_module="AluMuxUnit",
        inputs=[
            ("a", 8),
            ("b", 8),
            ("sel_bits", 2),
            ("mask_flags", 3),
            ("op_add", 1),
            ("op_mix", 1),
        ],
        outputs=[("bus_y", 8), ("hit_any", 1), ("shared_tag", 4)],
        inouts=[],
        vectors=vectors,
    )
    assert "end else if (" in sv_txt, f"expected 'else if' for alt in:\n{sv_txt}"
    assert "hit_any = (hit_any | " in sv_txt, f"expected OR accumulation in:\n{sv_txt}"
    return sv_txt


def verify_fsm_and_custom_clk_rst_scenario(
    runner: Path,
    nsxc: Path | None,
    firtool: Path | None,
    circt_verilog: Path | None,
    verilator: Path | None,
    area: Path,
) -> str:
    vectors: list[dict[str, int | str]] = [
        {"start_pkt": 0, "has_body": 0, "err_flag": 0, "payload": 0x00},
        {"start_pkt": 1, "has_body": 0, "err_flag": 0, "payload": 0x42},
        {"start_pkt": 0, "has_body": 1, "err_flag": 0, "payload": 0x18},
        {"start_pkt": 0, "has_body": 0, "err_flag": 0, "payload": 0x05},
        {"start_pkt": 0, "has_body": 0, "err_flag": 0, "payload": 0x00},
        {"start_pkt": 1, "has_body": 0, "err_flag": 0, "payload": 0x99},
        {"start_pkt": 0, "has_body": 0, "err_flag": 1, "payload": 0x00},
        {"start_pkt": 0, "has_body": 0, "err_flag": 0, "payload": 0x00},
    ]
    sv_default = run_three_way_lockstep(
        runner_exe=runner,
        nsxc_exe=nsxc,
        firtool=firtool,
        circt_verilog=circt_verilog,
        verilator=verilator,
        work_dir=area / "s2_fsm",
        tag="pkt_fsm",
        nsx_source=SCENARIO_FSM_NSX,
        top_module="PacketFsm",
        inputs=[("start_pkt", 1), ("has_body", 1), ("err_flag", 1), ("payload", 8)],
        outputs=[("phase_code", 3), ("checksum", 8), ("pkt_done", 1)],
        inouts=[],
        vectors=vectors,
    )
    assert "typedef enum logic [2:0]" in sv_default
    assert "case (state)" in sv_default
    assert "ST_HDR: begin" in sv_default

    # Also test falling clock + active-low sync reset + custom clock/reset names
    sv_custom = run_three_way_lockstep(
        runner_exe=runner,
        nsxc_exe=nsxc,
        firtool=firtool,
        circt_verilog=circt_verilog,
        verilator=verilator,
        work_dir=area / "s2_fsm_custom",
        tag="pkt_fsm_neg_sync",
        nsx_source=SCENARIO_FSM_NSX,
        top_module="PacketFsm",
        inputs=[("start_pkt", 1), ("has_body", 1), ("err_flag", 1), ("payload", 8)],
        outputs=[("phase_code", 3), ("checksum", 8), ("pkt_done", 1)],
        inouts=[],
        vectors=vectors,
        extra_compile_flags=[
            "--clock-edge",
            "falling",
            "--reset-polarity",
            "active-low",
            "--reset-mode",
            "sync",
            "--clock-name",
            "sys_ck",
            "--reset-name",
            "sys_rn",
        ],
        clock_name="sys_ck",
        reset_name="sys_rn",
        clock_rising=False,
        reset_active_high=False,
    )
    assert "always_ff @(negedge sys_ck) begin" in sv_custom
    assert "if (!sys_rn) begin" in sv_custom
    return sv_default


def verify_proc_and_seq_scenario(
    runner: Path,
    nsxc: Path | None,
    firtool: Path | None,
    circt_verilog: Path | None,
    verilator: Path | None,
    area: Path,
) -> str:
    vectors: list[dict[str, int | str]] = [
        {"kick_proc": 1, "kick_seq": 0, "skip_loop": 0, "seed_in": 10},
        *([{"kick_proc": 0, "kick_seq": 0, "skip_loop": 0, "seed_in": 0}] * 9),
        {"kick_proc": 1, "kick_seq": 0, "skip_loop": 1, "seed_in": 25},
        *([{"kick_proc": 0, "kick_seq": 0, "skip_loop": 1, "seed_in": 0}] * 4),
        {"kick_proc": 0, "kick_seq": 1, "skip_loop": 0, "seed_in": 7},
        {"kick_proc": 0, "kick_seq": 0, "skip_loop": 0, "seed_in": 0},
        {"kick_proc": 0, "kick_seq": 0, "skip_loop": 0, "seed_in": 0},
    ]
    return run_three_way_lockstep(
        runner_exe=runner,
        nsxc_exe=nsxc,
        firtool=firtool,
        circt_verilog=circt_verilog,
        verilator=verilator,
        work_dir=area / "s3_proc_seq",
        tag="proc_seq",
        nsx_source=SCENARIO_PROC_SEQ_NSX,
        top_module="SeqProcEngine",
        inputs=[("kick_proc", 1), ("kick_seq", 1), ("skip_loop", 1), ("seed_in", 8)],
        outputs=[("total_out", 8), ("bg_ticks", 4), ("busy_flag", 1)],
        inouts=[],
        vectors=vectors,
    )


def verify_struct_mem_hierarchy_scenario(
    runner: Path,
    nsxc: Path | None,
    firtool: Path | None,
    circt_verilog: Path | None,
    verilator: Path | None,
    area: Path,
) -> str:
    s4_dir = area / "s4_hier"
    s4_dir.mkdir(parents=True, exist_ok=True)
    (s4_dir / "coeffs.hex").write_text("12\n34\n56\n78\n", encoding="utf-8", newline="\n")

    vectors: list[dict[str, int | str]] = [
        {"wr_en": 0, "rd_idx": 0, "wr_idx": 0, "pkt_in": 0x45, "lane_en": 1, "pad_drv_en": 1, "ext_pad": "zzzz"},
        {"wr_en": 1, "rd_idx": 1, "wr_idx": 2, "pkt_in": 0x9B, "lane_en": 1, "pad_drv_en": 0, "ext_pad": "1010"},
        {"wr_en": 0, "rd_idx": 2, "wr_idx": 0, "pkt_in": 0x2D, "lane_en": 1, "pad_drv_en": 1, "ext_pad": "zzzz"},
        {"wr_en": 0, "rd_idx": 3, "wr_idx": 1, "pkt_in": 0x71, "lane_en": 0, "pad_drv_en": 0, "ext_pad": "0101"},
        {"wr_en": 1, "rd_idx": 2, "wr_idx": 0, "pkt_in": 0xE4, "lane_en": 1, "pad_drv_en": 1, "ext_pad": "zzzz"},
        {"wr_en": 0, "rd_idx": 0, "wr_idx": 0, "pkt_in": 0x11, "lane_en": 1, "pad_drv_en": 1, "ext_pad": "zzzz"},
    ]
    sv_txt = run_three_way_lockstep(
        runner_exe=runner,
        nsxc_exe=nsxc,
        firtool=firtool,
        circt_verilog=circt_verilog,
        verilator=verilator,
        work_dir=s4_dir,
        tag="struct_mem_hier",
        nsx_source=SCENARIO_STRUCT_MEM_HIER_NSX,
        top_module="SubsysTop",
        inputs=[
            ("wr_en", 1),
            ("rd_idx", 2),
            ("wr_idx", 2),
            ("pkt_in", 8),
            ("lane_en", 1),
            ("pad_drv_en", 1),
        ],
        outputs=[("merged_out", 16), ("pad_mon", 4)],
        inouts=[("ext_pad", 4)],
        vectors=vectors,
    )
    assert "typedef struct packed" in sv_txt
    assert "ScaleLane_BIAS3 wide_lane (" in sv_txt
    assert "ScaleLane lanes_0 (" in sv_txt
    assert "ScaleLane lanes_1 (" in sv_txt
    assert "assign ext_pad =" in sv_txt
    return sv_txt


def verify_conflict_guards_and_sim_runtime(
    runner: Path,
    circt_verilog: Path | None,
    verilator: Path | None,
    area: Path,
) -> tuple[str, str]:
    c_dir = area / "s5_conflict"
    c_dir.mkdir(parents=True, exist_ok=True)
    nsx_p = c_dir / "hazard_probe.nsx"
    nsx_p.write_text(SCENARIO_CONFLICT_GUARD_NSX, encoding="utf-8", newline="\n")

    sim_sv = c_dir / "hazard_probe.sim.sv"
    synth_sv = c_dir / "hazard_probe.synth.sv"
    r_sim = invoke_proc(
        [str(runner), "--check", "--target", "sim", "--emit-debug-sv", str(sim_sv), str(nsx_p)]
    )
    assert r_sim.returncode == 0, r_sim.stderr
    sim_txt = assert_clean_1to1_sv(sim_sv, circt_verilog, "conflict sim")
    assert "$warning(" in sim_txt
    assert "state_t'('x)" in sim_txt
    assert "'x;" in sim_txt

    r_syn = invoke_proc(
        [str(runner), "--check", "--target", "synth", "--emit-debug-sv", str(synth_sv), str(nsx_p)]
    )
    assert r_syn.returncode == 0, r_syn.stderr
    syn_txt = assert_clean_1to1_sv(synth_sv, circt_verilog, "conflict synth")
    assert "$warning(" not in syn_txt, "synth target must omit $warning"
    assert "state_t'('x)" in syn_txt
    assert "'x;" in syn_txt

    # Also test simulation bench (_init, _delay(2), _time, _monitor, _display, _finish)
    bench_nsx = c_dir / "auto_bench.nsx"
    bench_nsx.write_text(SCENARIO_SIM_BENCH_NSX, encoding="utf-8", newline="\n")
    bench_sv = c_dir / "auto_bench.sim.sv"
    r_bench = invoke_proc(
        [str(runner), "--check", "--target", "sim", "--emit-debug-sv", str(bench_sv), str(bench_nsx)]
    )
    assert r_bench.returncode == 0, r_bench.stderr
    assert_clean_1to1_sv(bench_sv, circt_verilog, "auto sim bench")

    if verilator is not None:
        tb_conf = c_dir / "tb_conflict.sv"
        tb_conf.write_text(
            """\
module tb_lockstep;
  logic m_clock = 1'b0;
  logic p_reset = 1'b1;
  logic wr_a = 1'b0, wr_b = 1'b0;
  logic [7:0] val_a = 8'h00, val_b = 8'h00;
  logic jmp_same = 1'b0, jmp_m1 = 1'b0, jmp_m2 = 1'b0;
  logic [7:0] reg_obs;
  logic [1:0] fsm_obs;

  HazardProbe dut (
    .m_clock(m_clock), .p_reset(p_reset),
    .wr_a(wr_a), .wr_b(wr_b), .val_a(val_a), .val_b(val_b),
    .jmp_same(jmp_same), .jmp_m1(jmp_m1), .jmp_m2(jmp_m2),
    .reg_obs(reg_obs), .fsm_obs(fsm_obs)
  );

  task automatic tick_edge;
    begin
      #5 m_clock = 1'b1;
      #5 m_clock = 1'b0;
    end
  endtask

  initial begin
    // 1. Active reset suppresses parallel conflict warnings
    wr_a = 1'b1; wr_b = 1'b1; jmp_m1 = 1'b1; jmp_m2 = 1'b1;
    tick_edge();
    wr_a = 1'b0; wr_b = 1'b0; jmp_m1 = 1'b0; jmp_m2 = 1'b0;
    p_reset = 1'b0;

    // 2. Normal single write + same-target parallel goto M1 must NOT warn
    wr_a = 1'b1; val_a = 8'h55; jmp_same = 1'b1;
    tick_edge();
    #1;
    if (reg_obs !== 8'h55 || fsm_obs !== 2'd1) $fatal(1, "expected 0x55 and M1");
    wr_a = 1'b0; jmp_same = 1'b0;

    // 3. Parallel reg write conflict (even with identical data!) must warn [NSX-3.2-018]
    wr_a = 1'b1; wr_b = 1'b1; val_a = 8'h77; val_b = 8'h77;
    tick_edge();
    wr_a = 1'b0; wr_b = 1'b0;

    // 4. Parallel distinct FSM goto conflict must warn [NSX-4.3-015]
    jmp_m1 = 1'b1; jmp_m2 = 1'b1;
    tick_edge();
    $display("HAZARD_TEST_OK");
    $finish;
  end
endmodule
""",
            encoding="utf-8",
            newline="\n",
        )
        run_c = build_and_run_verilator(verilator, [sim_sv, tb_conf], c_dir, "conflict_rt")
        merged_c = run_c.stdout + run_c.stderr
        assert run_c.returncode == 0, f"conflict Verilator run failed:\n{merged_c}"
        assert "HAZARD_TEST_OK" in merged_c, merged_c
        assert merged_c.count("NSX runtime warning [NSX-3.2-018]: simultaneous writes to register 'shared_r'") == 1, merged_c
        assert merged_c.count("NSX runtime warning [NSX-4.3-015]: simultaneous transitions to distinct states in FSM") == 1, merged_c

        tb_bench = c_dir / "tb_bench.sv"
        tb_bench.write_text(
            """\
module tb_lockstep;
  logic m_clock = 1'b0;
  logic p_reset = 1'b1;
  logic [7:0] tick_q;
  AutoSimBench dut (.m_clock(m_clock), .p_reset(p_reset), .tick_q(tick_q));
  initial begin
    #5 m_clock = 1'b1;
    #5 m_clock = 1'b0;
    p_reset = 1'b0;
    repeat (10) begin
      #5 m_clock = 1'b1;
      #5 m_clock = 1'b0;
    end
    $fatal(1, "expected _finish before timeout");
  end
endmodule
""",
            encoding="utf-8",
            newline="\n",
        )
        run_b = build_and_run_verilator(verilator, [bench_sv, tb_bench], c_dir, "bench_rt")
        merged_b = run_b.stdout + run_b.stderr
        assert run_b.returncode == 0, f"AutoSimBench Verilator run failed:\n{merged_b}"
        for expected in ("t0=2 r0=4", "mon_step=5", "t1=5 r1=5", "mon_step=8", "t2=6 r2=8", "BENCH_COMPLETE"):
            assert expected in merged_b, f"missing {expected!r} in:\n{merged_b}"

    return sim_txt, syn_txt


def verify_cli_flags_escaping_and_guards(
    runner: Path,
    is_nsxc: bool,
    firtool: Path | None,
    circt_verilog: Path | None,
    area: Path,
) -> str:
    g_dir = area / "s6_cli"
    g_dir.mkdir(parents=True, exist_ok=True)

    # SV keyword escaping in behavioral always_comb / always_ff under --compat nsl
    kw_nsx = g_dir / "kw_behav.nsx"
    kw_nsx.write_text(
        """\
declare KwLeaf {
    input byte[8];
    output priority[8];
    func_in do(byte) : priority;
}
module KwLeaf {
    reg final[8] = 8'h33;
    func do {
        final := byte + 8'h01;
        return final ^ byte;
    }
}
declare KwTop {
    input string[8];
    output chandle[8];
}
module KwTop {
    KwLeaf bit;
    chandle = bit.do(string);
}
""",
        encoding="utf-8",
        newline="\n",
    )
    kw_sv = g_dir / "kw_behav.sv"
    r_kw = invoke_proc([str(runner), "--compat", "nsl", "--check", "--emit-debug-sv", str(kw_sv), str(kw_nsx)])
    assert r_kw.returncode == 0, r_kw.stderr
    kw_txt = assert_clean_1to1_sv(kw_sv, circt_verilog, "SV keyword escaping")
    for kw in ("byte", "priority", "do", "final", "string", "chandle", "bit"):
        assert f"\\{kw} " in kw_txt

    # '--emit-debug-sv=FILE' and '-' stdout parity
    eq_sv = g_dir / "kw_eq.sv"
    r_eq = invoke_proc([str(runner), "--compat=nsl", "--check", f"--emit-debug-sv={eq_sv}", str(kw_nsx)])
    assert r_eq.returncode == 0 and eq_sv.read_text(encoding="utf-8") == kw_txt
    r_std = invoke_proc([str(runner), "--compat", "nsl", "--check", "--emit-debug-sv", "-", str(kw_nsx)])
    assert r_std.returncode == 0 and r_std.stdout == kw_txt

    # Empty path & Sema failure non-creation
    assert invoke_proc([str(runner), "--check", "--emit-debug-sv=", str(kw_nsx)]).returncode != 0
    bad_nsx = g_dir / "err.nsx"
    bad_out = g_dir / "never_written.sv"
    bad_nsx.write_text("declare E { output y; }\nmodule E { y = nope; }\n", encoding="utf-8", newline="\n")
    assert invoke_proc([str(runner), "--check", "--emit-debug-sv", str(bad_out), str(bad_nsx)]).returncode != 0
    assert not bad_out.exists()

    # Collision checks against input, #include, _readmemh, and sibling emit flags
    hdr = g_dir / "inc_val.nh"
    hdr_txt = "#define K_MASK 8'hA5\n"
    hdr.write_text(hdr_txt, encoding="utf-8", newline="\n")
    mem_f = g_dir / "init_lut.hex"
    mem_txt = "0F\nF0\n"
    mem_f.write_text(mem_txt, encoding="utf-8", newline="\n")
    src_f = g_dir / "with_deps.nsx"
    src_txt = (
        '#include "inc_val.nh"\n'
        "declare WithDeps { input sel; output q[8]; }\n"
        "module WithDeps {\n"
        "    mem rom[2][8];\n"
        '    _readmemh("init_lut.hex", rom);\n'
        "    q = rom[sel] ^ K_MASK;\n"
        "}\n"
    )
    src_f.write_text(src_txt, encoding="utf-8", newline="\n")

    for guarded, expected_txt in ((src_f, src_txt), (hdr, hdr_txt), (mem_f, mem_txt)):
        rc = invoke_proc([str(runner), "--check", "--emit-debug-sv", str(guarded), str(src_f)])
        assert rc.returncode != 0 and guarded.read_text(encoding="utf-8") == expected_txt

    dup = g_dir / "same_dest.out"
    for peer_flag in ("--emit-debug-sv-decl", "--emit-structured-ir", "--emit-debug-map", "--emit-core-ir"):
        rc = invoke_proc([str(runner), "--check", peer_flag, str(dup), "--emit-debug-sv", str(dup), str(src_f)])
        assert rc.returncode != 0

    for peer_std in ("--emit-debug-sv-decl", "--emit-structured-ir", "--emit-debug-map"):
        rc = invoke_proc([str(runner), "--check", peer_std, "-", "--emit-debug-sv", "-", str(src_f)])
        assert rc.returncode != 0

    assert invoke_proc([str(runner), "-E", "--emit-debug-sv", str(dup), str(src_f)]).returncode != 0

    if is_nsxc:
        assert invoke_proc([str(runner), "--output", str(dup), "--emit-debug-sv", str(dup), str(src_f)]).returncode != 0
        # CLI-3.0-004 deferred post-codegen write preservation on backend failure
        kept = g_dir / "kept.debug.sv"
        marker = "// KEEP ON BACKEND FAILURE\n"
        kept.write_text(marker, encoding="utf-8", newline="\n")
        no_fir = g_dir / "missing_firtool_exe"
        fail_be = invoke_proc(
            [str(runner), "--emit-debug-sv", str(kept), "--firtool", str(no_fir), "--output", str(g_dir / "main.sv"), str(src_f)]
        )
        assert fail_be.returncode != 0 and kept.read_text(encoding="utf-8") == marker

        fail_std = invoke_proc(
            [str(runner), "--emit-debug-sv", "-", "--firtool", str(no_fir), "--output", str(g_dir / "main.sv"), str(src_f)]
        )
        assert fail_std.returncode != 0 and fail_std.stdout == ""

        if firtool is not None:
            # Verify --target synth omits top-level simulation modules
            mix_nsx = g_dir / "mix_sim_synth.nsx"
            mix_nsx.write_text(
                "declare RealHw { input a; output b; }\nmodule RealHw { b = ~a; }\n" + SCENARIO_SIM_BENCH_NSX,
                encoding="utf-8",
                newline="\n",
            )
            syn_out = g_dir / "mix.synth.debug.sv"
            rc_syn = invoke_proc(
                [str(runner), "--target", "synth", "--firtool", str(firtool), "--output", str(g_dir / "mix.circt.sv"), "--emit-debug-sv", str(syn_out), str(mix_nsx)]
            )
            assert rc_syn.returncode == 0, rc_syn.stderr
            syn_body = syn_out.read_text(encoding="utf-8")
            assert "module RealHw " in syn_body and "module AutoSimBench " not in syn_body
    else:
        assert invoke_proc([str(runner), "--format", "--emit-debug-sv", str(dup), str(src_f)]).returncode != 0

    return kw_txt


def verify_review_regressions(
    runner: Path,
    nsxc: Path | None,
    firtool: Path | None,
    circt_verilog: Path | None,
    verilator: Path | None,
    area: Path,
) -> tuple[str, str, str]:
    r_dir = area / "s7_regressions"
    r_dir.mkdir(parents=True, exist_ok=True)

    # 1. 3-way lockstep: distinct struct member writes (p.lo + p.hi), in-bounds !a[i]/~a[i],
    #    and multi-stage seq while/for loops where final-stage y := x++ restores false->true condition.
    synth_vecs: list[dict[str, int | str]] = [
        {"upd_split": 1, "upd_whole": 0, "in_hi": 0x9, "in_lo": 0x4, "scalar_a": 0, "scalar_b": 0, "bit_idx": 0},
        {"upd_split": 0, "upd_whole": 1, "in_hi": 0x6, "in_lo": 0xB, "scalar_a": 1, "scalar_b": 0, "bit_idx": 0},
        {"upd_split": 1, "upd_whole": 0, "in_hi": 0xD, "in_lo": 0x2, "scalar_a": 1, "scalar_b": 1, "bit_idx": 0, "start_while": 1},
        *([{"scalar_a": 0, "scalar_b": 1, "bit_idx": 0}] * 10),
        {"start_for": 1, "scalar_a": 1, "scalar_b": 0, "bit_idx": 0},
        *([{"scalar_a": 0, "scalar_b": 0, "bit_idx": 0}] * 12),
    ]
    sv_synth = run_three_way_lockstep(
        runner_exe=runner,
        nsxc_exe=nsxc,
        firtool=firtool,
        circt_verilog=circt_verilog,
        verilator=verilator,
        work_dir=r_dir / "synth_reg",
        tag="review_synth",
        nsx_source=SCENARIO_REVIEW_LOCKSTEP_NSX,
        top_module="ReviewSynthRegressions",
        inputs=[
            ("upd_split", 1),
            ("upd_whole", 1),
            ("in_hi", 4),
            ("in_lo", 4),
            ("scalar_a", 1),
            ("scalar_b", 1),
            ("bit_idx", 2),
            ("start_while", 1),
            ("start_for", 1),
        ],
        outputs=[
            ("pair_out", 8),
            ("not_a_bit", 1),
            ("inv_a_bit", 1),
            ("not_xor_bit", 1),
            ("while_stages", 4),
            ("while_last_y", 4),
            ("for_stages", 4),
        ],
        inouts=[],
        vectors=synth_vecs,
    )
    assert "(!(((bit_idx) < 2'd1) ? 1'((scalar_a) >> (bit_idx)) : 1'bx))" in sv_synth, sv_synth
    assert "(~(((bit_idx) < 2'd1) ? 1'((scalar_a) >> (bit_idx)) : 1'bx))" in sv_synth, sv_synth

    synth_sim_json = json.loads((r_dir / "synth_reg" / "review_synth.sim.json").read_text(encoding="utf-8"))
    final_smp = synth_sim_json["scripted_samples"][-1]
    assert final_smp["pair_out"]["bin"] == "11010010", final_smp
    assert final_smp["while_stages"]["bin"] == "0011", f"expected 3 while iterations, got {final_smp}"
    assert final_smp["for_stages"]["bin"] == "0011", f"expected 3 for iterations, got {final_smp}"

    # Verify out-of-bounds !a[idx] and ~a[idx] produce 4-state X in NSXSim (and match SV ternary semantics)
    oob_stim = r_dir / "synth_reg" / "oob_bits.stim"
    oob_stim.write_text(
        "reset_on\ntick\nreset_off\n"
        "drive scalar_a=1'd0 scalar_b=1'd1 bit_idx=2'd2\n"
        "sample not_a_bit inv_a_bit not_xor_bit\n"
        "drive scalar_a=1'd1 scalar_b=1'd1 bit_idx=2'd3\n"
        "sample not_a_bit inv_a_bit not_xor_bit\n",
        encoding="utf-8",
        newline="\n",
    )
    oob_json = r_dir / "synth_reg" / "oob_bits.sim.json"
    r_oob = invoke_proc(
        [
            str(runner),
            "--sim",
            "--top",
            "ReviewSynthRegressions",
            "--sim-stim",
            str(oob_stim),
            "--sim-json",
            str(oob_json),
            str(r_dir / "synth_reg" / "review_synth.nsx"),
        ]
    )
    assert r_oob.returncode == 0, r_oob.stderr
    for smp in json.loads(oob_json.read_text(encoding="utf-8"))["scripted_samples"]:
        assert smp["not_a_bit"]["bin"].lower() == "x", smp
        assert smp["inv_a_bit"]["bin"].lower() == "x", smp
        assert smp["not_xor_bit"]["bin"].lower() == "x", smp

    # 2. 3-way lockstep: _time in seq guard + overlapping 40-cycle _delay(40) activations in proc Q seq
    sim_vecs: list[dict[str, int | str]] = [{"kick_q": 0} for _ in range(60)]
    sim_vecs[1] = {"kick_q": 1}
    sim_vecs[11] = {"kick_q": 1}
    sv_sim_delay = run_three_way_lockstep(
        runner_exe=runner,
        nsxc_exe=nsxc,
        firtool=firtool,
        circt_verilog=circt_verilog,
        verilator=verilator,
        work_dir=r_dir / "sim_delay",
        tag="sim_guard_long_delay",
        nsx_source=SCENARIO_SIM_GUARD_LONG_DELAY_NSX,
        top_module="SimGuardLongDelay",
        inputs=[("kick_q", 1)],
        outputs=[("time_seq_out", 8), ("second_hits", 8), ("q_active", 1)],
        inouts=[],
        vectors=sim_vecs,
        extra_compile_flags=["--target", "sim"],
    )
    assert "((__nsx_sim_time) == (64'h4))" in sv_sim_delay, sv_sim_delay
    sim_delay_samples = json.loads(
        (r_dir / "sim_delay" / "sim_guard_long_delay.sim.json").read_text(encoding="utf-8")
    )["scripted_samples"]
    assert sim_delay_samples[-1]["time_seq_out"]["bin"] == "10100110", sim_delay_samples[-1]
    assert sim_delay_samples[-1]["second_hits"]["bin"] == "00000010", (
        f"expected both overlapping 40-cycle activations to hit second(), got {sim_delay_samples[-1]}"
    )

    # 3. Struct member conflict probe: distinct members never warn; whole+member & member+member warn on p.lo only
    sh_dir = r_dir / "struct_hazard"
    sh_dir.mkdir(parents=True, exist_ok=True)
    sh_nsx = sh_dir / "struct_hazard.nsx"
    sh_nsx.write_text(SCENARIO_STRUCT_CONFLICT_NSX, encoding="utf-8", newline="\n")
    sh_sv = sh_dir / "struct_hazard.sim.sv"
    r_sh = invoke_proc([str(runner), "--check", "--target", "sim", "--emit-debug-sv", str(sh_sv), str(sh_nsx)])
    assert r_sh.returncode == 0, r_sh.stderr
    sv_sh = assert_clean_1to1_sv(sh_sv, circt_verilog, "struct member conflict")

    sh_stim = sh_dir / "struct_hazard.stim"
    sh_stim.write_text(
        "reset_on\ntick\nreset_off\n"
        "drive wr_split=1'd1 wr_whole=1'd0 wr_lo_a=1'd0 wr_lo_b=1'd0 val_hi=4'd9 val_lo=4'd4 alt_lo=4'd0\n"
        "tick\nsample q_hi q_lo\n"
        "drive wr_split=1'd0 wr_whole=1'd1 wr_lo_a=1'd1 wr_lo_b=1'd0 val_hi=4'd11 val_lo=4'd3 alt_lo=4'd7\n"
        "tick\nsample q_hi q_lo\n"
        "drive wr_split=1'd0 wr_whole=1'd0 wr_lo_a=1'd1 wr_lo_b=1'd1 val_hi=4'd0 val_lo=4'd0 alt_lo=4'd2\n"
        "tick\nsample q_hi q_lo\n",
        encoding="utf-8",
        newline="\n",
    )
    sh_json = sh_dir / "struct_hazard.sim.json"
    r_sh_sim = invoke_proc(
        [
            str(runner),
            "--sim",
            "--top",
            "StructHazardProbe",
            "--sim-stim",
            str(sh_stim),
            "--sim-json",
            str(sh_json),
            str(sh_nsx),
        ]
    )
    assert r_sh_sim.returncode == 0, r_sh_sim.stderr
    sh_report = json.loads(sh_json.read_text(encoding="utf-8"))
    sh_samps = sh_report["scripted_samples"]
    assert sh_samps[0]["q_hi"]["bin"] == "1001" and sh_samps[0]["q_lo"]["bin"] == "0100", sh_samps[0]
    assert sh_samps[1]["q_hi"]["bin"] == "1011" and sh_samps[1]["q_lo"]["bin"].lower() == "xxxx", sh_samps[1]
    assert sh_samps[2]["q_hi"]["bin"] == "1011" and sh_samps[2]["q_lo"]["bin"].lower() == "xxxx", sh_samps[2]
    sh_warns = sh_report.get("warnings", [])
    assert len(sh_warns) == 2 and all("'p.lo'" in w for w in sh_warns), sh_warns

    if verilator is not None:
        tb_sh = sh_dir / "tb_struct_hazard.sv"
        tb_sh.write_text(
            """\
module tb_lockstep;
  logic m_clock = 1'b0, p_reset = 1'b1;
  logic wr_split = 1'b0, wr_whole = 1'b0, wr_lo_a = 1'b0, wr_lo_b = 1'b0;
  logic [3:0] val_hi = 4'h0, val_lo = 4'h0, alt_lo = 4'h0;
  logic [3:0] q_hi, q_lo;

  StructHazardProbe dut (
    .m_clock(m_clock), .p_reset(p_reset),
    .wr_split(wr_split), .wr_whole(wr_whole), .wr_lo_a(wr_lo_a), .wr_lo_b(wr_lo_b),
    .val_hi(val_hi), .val_lo(val_lo), .alt_lo(alt_lo),
    .q_hi(q_hi), .q_lo(q_lo)
  );

  task automatic tick_edge;
    begin
      #5 m_clock = 1'b1;
      #5 m_clock = 1'b0;
    end
  endtask

  initial begin
    tick_edge();
    p_reset = 1'b0;

    // 1. p.lo := 4'h4; p.hi := 4'h9; -> distinct struct members update cleanly with NO warning
    wr_split = 1'b1; val_hi = 4'h9; val_lo = 4'h4;
    tick_edge();
    #1;
    if (q_hi !== 4'h9 || q_lo !== 4'h4) $fatal(1, "expected 0x9 and 0x4");
    wr_split = 1'b0;

    // 2. Whole-struct p := {0xB, 0x3} + member p.lo := 0x7 -> p.hi updates to 0xB, p.lo warns [NSX-3.2-018]
    wr_whole = 1'b1; wr_lo_a = 1'b1; val_hi = 4'hB; val_lo = 4'h3; alt_lo = 4'h7;
    tick_edge();
    #1;
    if (q_hi !== 4'hB) $fatal(1, "expected p.hi == 0xB on partial conflict");
    wr_whole = 1'b0; wr_lo_a = 1'b0;

    // 3. Parallel member writes p.lo := 0x2 and p.lo := 0xE -> p.hi holds 0xB, p.lo warns [NSX-3.2-018]
    wr_lo_a = 1'b1; wr_lo_b = 1'b1; alt_lo = 4'h2;
    tick_edge();
    #1;
    if (q_hi !== 4'hB) $fatal(1, "expected p.hi to hold 0xB");
    $display("STRUCT_HAZARD_OK");
    $finish;
  end
endmodule
""",
            encoding="utf-8",
            newline="\n",
        )
        run_sh = build_and_run_verilator(verilator, [sh_sv, tb_sh], sh_dir, "struct_hazard_rt")
        merged_sh = run_sh.stdout + run_sh.stderr
        assert run_sh.returncode == 0 and "STRUCT_HAZARD_OK" in merged_sh, merged_sh
        assert merged_sh.count("NSX runtime warning [NSX-3.2-018]: simultaneous writes to register 'p.lo'") == 2, merged_sh
        assert "register 'p'" not in merged_sh and "register 'p.hi'" not in merged_sh, merged_sh

    return sv_synth, sv_sim_delay, sv_sh


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--standalone", type=Path, default=None)
    parser.add_argument("--nsxc", type=Path, default=None)
    parser.add_argument("--firtool", type=Path, default=None)
    parser.add_argument("--circt-verilog", type=Path, default=None)
    parser.add_argument("--verilator", type=Path, default=None)
    parser.add_argument("--allow-missing-standalone", action="store_true")
    args = parser.parse_args()

    targets: list[tuple[str, Path, bool]] = []
    if args.standalone is not None:
        if args.standalone.is_file():
            targets.append(("standalone", args.standalone.resolve(), False))
        elif not args.allow_missing_standalone:
            raise FileNotFoundError(f"standalone binary not found: {args.standalone}")
    if args.nsxc is not None:
        if not args.nsxc.is_file():
            raise FileNotFoundError(f"nsxc binary not found: {args.nsxc}")
        targets.append(("nsxc", args.nsxc.resolve(), True))
    assert targets, "must specify --standalone and/or --nsxc"

    nsxc_resolved = args.nsxc.resolve() if (args.nsxc and args.nsxc.is_file()) else None
    peer_bin = nsxc_resolved or targets[0][1]
    firtool = locate_tool(args.firtool, "firtool", peer_bin)
    circt_verilog = locate_tool(args.circt_verilog, "circt-verilog", peer_bin)
    verilator = locate_tool(args.verilator, "verilator", peer_bin)

    emitted_snapshots: dict[str, tuple[str, ...]] = {}
    with tempfile.TemporaryDirectory(prefix="nsx_dbg_sv_emit_") as tmp_dir:
        root = Path(tmp_dir)
        for label, bin_path, is_nsxc in targets:
            sub = root / label
            sub.mkdir()
            t1 = verify_comb_ctrl_scenario(bin_path, nsxc_resolved if is_nsxc else None, firtool, circt_verilog, verilator, sub)
            t2 = verify_fsm_and_custom_clk_rst_scenario(bin_path, nsxc_resolved if is_nsxc else None, firtool, circt_verilog, verilator, sub)
            t3 = verify_proc_and_seq_scenario(bin_path, nsxc_resolved if is_nsxc else None, firtool, circt_verilog, verilator, sub)
            t4 = verify_struct_mem_hierarchy_scenario(bin_path, nsxc_resolved if is_nsxc else None, firtool, circt_verilog, verilator, sub)
            t5_sim, t5_syn = verify_conflict_guards_and_sim_runtime(bin_path, circt_verilog, verilator, sub)
            t6 = verify_cli_flags_escaping_and_guards(bin_path, is_nsxc, firtool, circt_verilog, sub)
            t7_syn, t7_sim, t7_sh = verify_review_regressions(
                bin_path, nsxc_resolved if is_nsxc else None, firtool, circt_verilog, verilator, sub
            )
            emitted_snapshots[label] = (t1, t2, t3, t4, t5_sim, t5_syn, t6, t7_syn, t7_sim, t7_sh)

    if "standalone" in emitted_snapshots and "nsxc" in emitted_snapshots:
        assert emitted_snapshots["standalone"] == emitted_snapshots["nsxc"], (
            "standalone vs nsxc --emit-debug-sv outputs diverged"
        )

    print(
        f"check_debug_sv_emit: OK (runners={[t[0] for t in targets]}, "
        f"circt_verilog={circt_verilog is not None}, verilator={verilator is not None})"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
