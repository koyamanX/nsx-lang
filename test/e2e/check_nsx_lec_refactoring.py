#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Comprehensive E2E `nsx lec` regression suite for refactoring pairs and codegen modes (#169)."""
from __future__ import annotations

import argparse
from dataclasses import dataclass
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

E2E_DIR = Path(__file__).resolve().parent
REPO_ROOT = E2E_DIR.parents[1]
if str(E2E_DIR) not in sys.path:
    sys.path.insert(0, str(E2E_DIR))

from check_equiv_miter import parse_scoped_vcd, vcd_value_at  # noqa: E402
from check_nsx_lec import make_python_tool_wrapper, resolve_firtool, run_lec  # noqa: E402


@dataclass(frozen=True)
class LecCtx:
    nsx_bin: Path
    nsxc_bin: Path
    work_dir: Path
    env: dict[str, str]
    has_firtool: bool


@dataclass(frozen=True)
class EquivPairSpec:
    name: str
    lhs_files: dict[str, str]
    rhs_files: dict[str, str]
    bound: int
    extra_args: tuple[str, ...] = ()


@dataclass(frozen=True)
class BugPairSpec:
    name: str
    lhs_src: str
    rhs_src: str
    bound: int
    expected_cycle: int
    expected_port: str


# ============================================================================
# Category A Circuit Definitions: Equivalent Refactoring Pairs
# ============================================================================

PRIO_IF_LHS_NSX = """\
declare PrioIfCtrl {
    input req_crit, req_high, req_low, op_sel, a[8], b[8];
    output grant_id[2], result_y[8], served_cnt[4];
}
module PrioIfCtrl {
    reg cnt_r[4] = 4'd0;
    if (req_crit) {
        grant_id = 2'd3;
        result_y = a + b;
    } else if (req_high) {
        grant_id = 2'd2;
        if (op_sel) result_y = a ^ b; else result_y = a & b;
    } else if (req_low) {
        grant_id = 2'd1;
        result_y = a - b;
    } else {
        grant_id = 2'd0;
        result_y = 8'h00;
    }
    if (req_crit || req_high || req_low) {
        cnt_r := cnt_r + 4'd1;
    }
    served_cnt = cnt_r;
}
"""

PRIO_ALT_RHS_NSX = """\
declare PrioAltCtrl {
    input req_crit, req_high, req_low, op_sel, a[8], b[8];
    output grant_id[2], result_y[8], served_cnt[4];
}
module PrioAltCtrl {
    reg cnt_r[4] = 4'd0;
    wire high_alu[8];
    alt {
        op_sel: high_alu = b ^ a;
        else: high_alu = b & a;
    }
    alt {
        req_crit: { grant_id = 2'd3; result_y = b + a; }
        req_high: { grant_id = 2'd2; result_y = high_alu; }
        req_low: { grant_id = 2'd1; result_y = a + (~b) + 8'd1; }
        else: { grant_id = 2'd0; result_y = 8'h00; }
    }
    if (~(~req_crit & ~req_high & ~req_low)) {
        cnt_r := cnt_r + 4'd1;
    }
    served_cnt = cnt_r;
}
"""

DECODE_IF_LHS_NSX = """\
declare DecodeIfMux {
    input latch_en, sel[2], d0[8], d1[8], d2[8], d3[8];
    output mux_out[8], saved_out[8];
}
module DecodeIfMux {
    reg saved_r[8] = 8'hA5;
    wire picked[8];
    if (sel == 2'd0) picked = d0 ^ 8'h11;
    else if (sel == 2'd1) picked = d1 + 8'h22;
    else if (sel == 2'd2) picked = d2 ^ 8'h44;
    else picked = d3 + 8'h88;
    if (latch_en) saved_r := picked;
    mux_out = picked;
    saved_out = saved_r;
}
"""

DECODE_ANY_RHS_NSX = """\
declare DecodeAnyMux {
    input latch_en, sel[2], d0[8], d1[8], d2[8], d3[8];
    output mux_out[8], saved_out[8];
}
module DecodeAnyMux {
    reg saved_r[8] = 8'hA5;
    wire oh[4], picked[8];
    oh = 4'b0001 << sel;
    any {
        oh[0]: picked = d0 ^ 8'h11;
        oh[1]: picked = d1 + 8'h22;
        oh[2]: picked = d2 ^ 8'h44;
        oh[3]: picked = d3 + 8'h88;
    }
    if (latch_en) saved_r := picked;
    mux_out = picked;
    saved_out = saved_r;
}
"""

MONO_FILTER_LHS_NSX = """\
declare MonoFilter {
    input mode_sel, sample_in[8];
    output instant_y[8], tap_acc[8];
    func_in push_sample(mode_sel, sample_in) : instant_y;
}
module MonoFilter {
    reg tap0_r[8] = 8'h00;
    reg tap1_r[8] = 8'h00;
    func push_sample {
        wire scaled[8];
        if (mode_sel) scaled = (sample_in << 1) ^ 8'h35;
        else scaled = sample_in + 8'h09;
        tap0_r := scaled;
        tap1_r := tap0_r + scaled;
        return scaled ^ tap0_r;
    }
    tap_acc = tap0_r ^ tap1_r;
}
"""

HIER_SUB_UNITS_RHS_NSX = """\
declare SampleScaler {
    input sel, raw_x[8];
    output scaled_y[8];
    func_in compute(sel, raw_x) : scaled_y;
}
module SampleScaler {
    func compute {
        alt {
            sel: return (raw_x + raw_x) ^ 8'h35;
            else: return raw_x + 8'h09;
        }
    }
}
declare TapStateBank {
    input wr_en, next_v[8];
    output t0_q[8], t1_q[8];
}
module TapStateBank {
    reg r0[8] = 8'h00;
    reg r1[8] = 8'h00;
    if (wr_en) {
        r0 := next_v;
        r1 := r0 + next_v;
    }
    t0_q = r0;
    t1_q = r1;
}
"""

HIER_TOP_RHS_NSX = """\
declare HierFilterTop {
    input mode_sel, sample_in[8];
    output instant_y[8], tap_acc[8];
    func_in push_sample(mode_sel, sample_in) : instant_y;
}
module HierFilterTop {
    SampleScaler u_scale;
    TapStateBank u_bank;
    wire inst_a[8], inst_b[8], inst_o[8];
    wire acc_a[8], acc_b[8], acc_o[8];
    func_self fold_instant(inst_a, inst_b) : inst_o;
    func_self fold_taps(acc_a, acc_b) : acc_o;

    func fold_instant { return inst_a ^ inst_b; }
    func fold_taps { return acc_a ^ acc_b; }
    func push_sample {
        wire s_val[8];
        s_val = u_scale.compute(mode_sel, sample_in);
        u_bank.wr_en = 1'b1;
        u_bank.next_v = s_val;
        return fold_instant(s_val, u_bank.t0_q);
    }
    tap_acc = fold_taps(u_bank.t0_q, u_bank.t1_q);
}
"""

PROC_CALC_LHS_NSX = """\
declare ProcCalcUnit {
    input start, din[8];
    output busy, done_pulse, out_val[8];
}
module ProcCalcUnit {
    reg cap_arg[8] = 8'd0;
    reg fold_arg[8] = 8'd0;
    reg res_r[8] = 8'h12;
    proc_name P_CAP(cap_arg), P_FOLD(fold_arg);

    if (start && !P_CAP && !P_FOLD) {
        P_CAP(din);
    }
    proc P_CAP {
        res_r := cap_arg + 8'h07;
        P_FOLD(cap_arg ^ 8'h3C);
    }
    proc P_FOLD {
        res_r := res_r ^ fold_arg;
        finish;
    }
    busy = P_CAP | P_FOLD;
    done_pulse = P_FOLD;
    out_val = res_r;
}
"""

FSM_CALC_RHS_NSX = """\
declare ExplicitFsmUnit {
    input start, din[8];
    output busy, done_pulse, out_val[8];
}
module ExplicitFsmUnit {
    reg arg_r[8] = 8'd0;
    reg res_r[8] = 8'h12;
    state_name HS_IDLE, HS_CAP, HS_FOLD;
    first_state HS_IDLE;

    state HS_IDLE {
        busy = 1'b0;
        done_pulse = 1'b0;
        if (start) { arg_r := din; goto HS_CAP; }
    }
    state HS_CAP {
        busy = 1'b1;
        done_pulse = 1'b0;
        res_r := arg_r + 8'h07;
        arg_r := arg_r ^ 8'h3C;
        goto HS_FOLD;
    }
    state HS_FOLD {
        busy = 1'b1;
        done_pulse = 1'b1;
        res_r := res_r ^ arg_r;
        goto HS_IDLE;
    }
    out_val = res_r;
}
"""

PROC_SEQ_LHS_NSX = """\
declare ProcSeqStepper {
    input kick, seed_in[8];
    output val_out[8], active_flag;
}
module ProcSeqStepper {
    reg arg_r[8] = 8'h00;
    reg acc_r[8] = 8'h00;
    proc_name RUN_SEQ(arg_r);

    if (kick && !RUN_SEQ) {
        RUN_SEQ(seed_in);
    }
    proc RUN_SEQ {
        seq {
            acc_r := arg_r + 8'h05;
            acc_r := (acc_r << 1) ^ 8'h1D;
            {
                acc_r := acc_r + 8'h03;
                finish;
            }
        }
    }
    val_out = acc_r;
    active_flag = RUN_SEQ;
}
"""

COUNTER_FSM_RHS_NSX = """\
declare StepCounterStepper {
    input kick, seed_in[8];
    output val_out[8], active_flag;
}
module StepCounterStepper {
    reg step_r[2] = 2'd0;
    reg arg_r[8] = 8'h00;
    reg acc_r[8] = 8'h00;

    alt {
        step_r == 2'd0: {
            if (kick) { arg_r := seed_in; step_r := 2'd1; }
        }
        step_r == 2'd1: {
            acc_r := arg_r + 8'h05;
            step_r := 2'd2;
        }
        step_r == 2'd2: {
            acc_r := (acc_r << 1) ^ 8'h1D;
            step_r := 2'd3;
        }
        else: {
            acc_r := acc_r + 8'h03;
            step_r := 2'd0;
        }
    }
    val_out = acc_r;
    active_flag = (step_r != 2'd0);
}
"""

STRUCT_PIPE_LHS_NSX = """\
struct SampleMeta {
    valid;
    chan[3];
    sample[4];
};
struct GainPair {
    ka[4];
    kb[4];
    bias[8];
};
declare StructPipeMac {
    input v_in, ch_in[3], x_in[4], ka_in[4], kb_in[4], bias_in[8];
    output meta_out[4], mac_out[8];
}
module StructPipeMac {
    SampleMeta wire meta_w;
    SampleMeta reg s1_meta = {1'b0, 3'd0, 4'h0};
    GainPair reg s1_gain = {4'h0, 4'h0, 8'h00};
    reg s2_meta[4] = 4'h0;
    reg s2_mac[8] = 8'h00;
    wire x_ext[8], ka_ext[8], kb_ext[8];

    meta_w.valid = v_in;
    meta_w.chan = ch_in;
    meta_w.sample = x_in;
    s1_meta := meta_w;
    s1_gain := {ka_in, kb_in, bias_in};

    x_ext = {4'h0, s1_meta.sample};
    ka_ext = {4'h0, s1_gain.ka};
    kb_ext = {4'h0, s1_gain.kb};
    s2_meta := {s1_meta.valid, s1_meta.chan};
    s2_mac := (x_ext * ka_ext) + (x_ext * kb_ext) + s1_gain.bias;
    meta_out = s2_meta;
    mac_out = s2_mac;
}
"""

SCALAR_CSE_PIPE_RHS_NSX = """\
declare ScalarCseRetimedMac {
    input v_in, ch_in[3], x_in[4], ka_in[4], kb_in[4], bias_in[8];
    output meta_out[4], mac_out[8];
}
module ScalarCseRetimedMac {
    wire gain_sum[8];
    reg s1_v = 1'b0;
    reg s1_ch[3] = 3'd0;
    reg s1_prod[8] = 8'h00;
    reg s1_bias[8] = 8'h00;
    reg s2_meta[4] = 4'h0;
    reg s2_mac[8] = 8'h00;

    gain_sum = {4'h0, ka_in} + {4'h0, kb_in};
    s1_v := v_in;
    s1_ch := ch_in;
    s1_prod := {4'h0, x_in} * gain_sum;
    s1_bias := bias_in;

    s2_meta := {s1_v, s1_ch};
    s2_mac := s1_prod + s1_bias;
    meta_out = s2_meta;
    mac_out = s2_mac;
}
"""

# ============================================================================
# Category B Circuit Definitions: Subtle Refactoring Bug Pairs
# ============================================================================

LATENCY_GOLD_NSX = """\
declare Pipe1StageGold {
    input din[8], mask[8];
    output dout[8];
}
module Pipe1StageGold {
    reg stg1_r[8] = 8'h00;
    stg1_r := (din ^ mask) + 8'h01;
    dout = stg1_r;
}
"""

LATENCY_BUG_NSX = """\
declare Pipe2StageBug {
    input din[8], mask[8];
    output dout[8];
}
module Pipe2StageBug {
    reg stg1_r[8] = 8'h00;
    reg stg2_r[8] = 8'h00;
    stg1_r := (din ^ mask) + 8'h01;
    stg2_r := stg1_r;
    dout = stg2_r;
}
"""

ALT_PRIO_GOLD_NSX = """\
declare PrioGold {
    input req_urgent, req_bg, pay_a[8], pay_b[8];
    output grant_vec[8];
}
module PrioGold {
    alt {
        req_urgent: grant_vec = pay_a | 8'h80;
        req_bg: grant_vec = pay_b & 8'h7F;
        else: grant_vec = 8'h00;
    }
}
"""

ALT_PRIO_BUG_NSX = """\
declare PrioSwappedBug {
    input req_urgent, req_bg, pay_a[8], pay_b[8];
    output grant_vec[8];
}
module PrioSwappedBug {
    alt {
        req_bg: grant_vec = pay_b & 8'h7F;
        req_urgent: grant_vec = pay_a | 8'h80;
        else: grant_vec = 8'h00;
    }
}
"""

SAT_BOUND_GOLD_NSX = """\
declare SatIncGold {
    input level_in[8];
    output sat_out[8];
}
module SatIncGold {
    if (level_in < 8'hFF) sat_out = level_in + 8'd1;
    else sat_out = 8'hFF;
}
"""

SAT_BOUND_BUG_NSX = """\
declare SatIncOffByOneBug {
    input level_in[8];
    output sat_out[8];
}
module SatIncOffByOneBug {
    if (level_in <= 8'hFF) sat_out = level_in + 8'd1;
    else sat_out = 8'hFF;
}
"""

WATCHDOG_GOLD_NSX = """\
declare WatchdogGold {
    input fault_in, tag_in[4];
    output wd_code[2], trip_alarm;
}
module WatchdogGold {
    state_name WD_OK, WD_W1, WD_W2, WD_TRIP;
    first_state WD_OK;

    state WD_OK {
        wd_code = 2'd0;
        trip_alarm = 1'b0;
        if (fault_in) goto WD_W1;
    }
    state WD_W1 {
        wd_code = 2'd1;
        trip_alarm = 1'b0;
        if (fault_in) goto WD_W2; else goto WD_OK;
    }
    state WD_W2 {
        wd_code = 2'd2;
        trip_alarm = 1'b0;
        if (fault_in) goto WD_TRIP; else goto WD_OK;
    }
    state WD_TRIP {
        wd_code = 2'd3;
        trip_alarm = 1'b1;
    }
}
"""

WATCHDOG_BUG_NSX = """\
declare WatchdogCornerBug {
    input fault_in, tag_in[4];
    output wd_code[2], trip_alarm;
}
module WatchdogCornerBug {
    state_name WD_OK, WD_W1, WD_W2, WD_TRIP;
    first_state WD_OK;

    state WD_OK {
        wd_code = 2'd0;
        trip_alarm = 1'b0;
        if (fault_in) goto WD_W1;
    }
    state WD_W1 {
        wd_code = 2'd1;
        trip_alarm = 1'b0;
        if (fault_in) goto WD_W2; else goto WD_OK;
    }
    state WD_W2 {
        wd_code = 2'd2;
        trip_alarm = 1'b0;
        if (fault_in && (tag_in == 4'hD)) goto WD_W1;
        else if (fault_in) goto WD_TRIP;
        else goto WD_OK;
    }
    state WD_TRIP {
        wd_code = 2'd3;
        trip_alarm = 1'b1;
    }
}
"""

# ============================================================================
# Category C Circuit Definition: Representative Control + Datapath Target
# ============================================================================

CODEGEN_CTRL_DATAPATH_NSX = """\
struct FrameSlot {
    op[2];
    pay[6];
};

declare SubStage {
    param_int BIAS = 2;
    input en, raw_x[8];
    output stg_q[8];
}
module SubStage {
    reg stg_r[8] = 8'h05;
    if (en) stg_r := raw_x + 8'(BIAS);
    stg_q = stg_r;
}

declare SubCombiner {
    input a[8], b[8];
    output y[8];
    func_in blend(a, b) : y;
}
module SubCombiner {
    func blend { return (a ^ b) + 8'h03; }
}

declare FullModeTarget {
    input go_seq, go_proc, we, sel[2], addr[2], din[8];
    output main_y[8], seq_y[8], busy_flag;
}
module FullModeTarget {
    SubStage s_head;
    SubStage s_lanes[2];
    SubStage s_biased(BIAS=9);
    SubCombiner u_comb;
    FrameSlot wire slot_w;
    FrameSlot reg slot_r = {2'b01, 6'd11};
    wire user_tap_w[8], decoded_w[8], oh_sel[4];
    reg acc_r[8] = 8'h10;
    reg seq_r[8] = 8'h00;
    reg loop_i[3] = 3'd0;
    reg p_arg[8] = 8'h00;
    mem lut_ram[4][8] = {8'hA0, 8'hB1, 8'hC2, 8'hD3};
    proc_name P_STEP(p_arg), P_FIN(p_arg);
    state_name ST_IDLE, ST_WORK;
    first_state ST_IDLE;

    slot_w.op = din[7:6];
    slot_w.pay = din[5:0];
    s_head.en = we;
    s_head.raw_x = din;
    s_lanes[0].en = we;
    s_lanes[0].raw_x = s_head.stg_q;
    s_lanes[1].en = ~we;
    s_lanes[1].raw_x = {slot_r.op, slot_r.pay};
    s_biased.en = we;
    s_biased.raw_x = lut_ram[addr];

    if (we) {
        slot_r := slot_w;
        lut_ram[addr] := s_head.stg_q;
    }

    alt {
        sel == 2'd0: user_tap_w = u_comb.blend(s_lanes[0].stg_q, acc_r);
        sel == 2'd1: user_tap_w = s_lanes[1].stg_q + s_biased.stg_q;
        else: user_tap_w = lut_ram[addr] ^ {slot_r.op, slot_r.pay};
    }

    oh_sel = 4'b0001 << sel;
    any {
        oh_sel[0]: decoded_w = user_tap_w ^ 8'h0F;
        oh_sel[1]: decoded_w = user_tap_w ^ 8'hF0;
        oh_sel[2]: decoded_w = user_tap_w + 8'h11;
        oh_sel[3]: decoded_w = user_tap_w - 8'h11;
    }

    state ST_IDLE {
        if (go_proc && !P_STEP && !P_FIN) {
            P_STEP(din);
            goto ST_WORK;
        }
    }
    state ST_WORK {
        acc_r := acc_r + user_tap_w;
        goto ST_IDLE;
    }

    proc P_STEP { P_FIN(p_arg + 8'h01); }
    proc P_FIN { acc_r := acc_r ^ p_arg; finish; }

    if (go_seq) {
        seq {
            for (loop_i := 3'd0; loop_i < 3'd2; loop_i++) {
                seq_r := seq_r + {5'd0, loop_i} + 8'h01;
            }
        }
    }

    main_y = acc_r ^ decoded_w;
    seq_y = seq_r;
    busy_flag = P_STEP | P_FIN;
}
"""


# ============================================================================
# Assertion & Verification Helpers
# ============================================================================


def write_bundle(base_dir: Path, files: dict[str, str]) -> str:
    paths: list[str] = []
    for rel_name, content in files.items():
        dst = base_dir / rel_name
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_text(content, encoding="utf-8", newline="\n")
        paths.append(str(dst))
    return ",".join(paths)


def assert_equiv_pair_bmc_and_prove(ctx: LecCtx, spec: EquivPairSpec) -> None:
    case_dir = ctx.work_dir / f"equiv_{spec.name}"
    case_dir.mkdir(parents=True, exist_ok=True)
    lhs_arg = write_bundle(case_dir / "lhs", spec.lhs_files)
    rhs_arg = write_bundle(case_dir / "rhs", spec.rhs_files)

    p_bmc = run_lec(
        ctx.nsx_bin,
        [lhs_arg, rhs_arg, "--bound", str(spec.bound), "--json", *spec.extra_args],
        cwd=case_dir,
        env=ctx.env,
    )
    assert p_bmc.returncode == 0, f"{spec.name} BMC failed:\n{p_bmc.stderr}\n{p_bmc.stdout}"
    rep_bmc = json.loads(p_bmc.stdout)
    assert rep_bmc["schema_version"] == "1.0"
    assert rep_bmc["passed"] is True and rep_bmc["status"] == "EQUIVALENT"
    assert rep_bmc["mode"] == "bmc" and rep_bmc["bound"] == spec.bound
    assert rep_bmc["diverged_outputs"] == [] and rep_bmc["diagnostics"] == []

    stale_wave = case_dir / "stale_cex.vcd"
    stale_wave.write_text("STALE_WAVE", encoding="utf-8")
    p_prv = run_lec(
        ctx.nsx_bin,
        [
            lhs_arg,
            rhs_arg,
            "--bound",
            str(spec.bound),
            "--prove",
            "--wave",
            str(stale_wave),
            "--json",
            *spec.extra_args,
        ],
        cwd=case_dir,
        env=ctx.env,
    )
    assert p_prv.returncode == 0, f"{spec.name} k-induction failed:\n{p_prv.stderr}\n{p_prv.stdout}"
    rep_prv = json.loads(p_prv.stdout)
    assert rep_prv["passed"] is True and rep_prv["status"] == "PROVED"
    assert rep_prv["mode"] == "k-induction"
    assert rep_prv["diverged_outputs"] == [] and rep_prv["diagnostics"] == []
    assert not stale_wave.exists(), f"{spec.name}: --wave stale file was not cleaned on PROVED"


def verify_vcd_cex_scopes_and_port(
    vcd_path: Path, expected_cycle: int, port_name: str, lhs_bin: str, rhs_bin: str
) -> tuple[dict[str, tuple[str, int, str]], dict[int, dict[str, str]]]:
    assert vcd_path.is_file(), f"expected VCD file at {vcd_path}"
    hier_vars, timeline = parse_scoped_vcd(vcd_path.read_text(encoding="utf-8"))
    diff_key = "miter.miter_diff"
    lhs_key = f"miter.lhs.{port_name}"
    rhs_key = f"miter.rhs.{port_name}"
    assert diff_key in hier_vars, f"missing {diff_key} in {list(hier_vars)}"
    assert lhs_key in hier_vars and rhs_key in hier_vars, f"missing {port_name} in {list(hier_vars)}"

    diff_id = hier_vars[diff_key][2]
    lhs_id = hier_vars[lhs_key][2]
    rhs_id = hier_vars[rhs_key][2]
    for prev_cyc in range(expected_cycle):
        ts = prev_cyc * 10
        assert vcd_value_at(timeline, diff_id, ts) == "0", f"premature VCD diff at cycle {prev_cyc}"

    viol_ts = expected_cycle * 10
    assert vcd_value_at(timeline, diff_id, viol_ts) == "1"
    assert vcd_value_at(timeline, lhs_id, viol_ts) == lhs_bin
    assert vcd_value_at(timeline, rhs_id, viol_ts) == rhs_bin
    return hier_vars, timeline


def assert_bug_pair_diagnostics_and_waves(
    ctx: LecCtx,
    spec: BugPairSpec,
) -> tuple[dict, dict, tuple[dict[str, tuple[str, int, str]], dict[int, dict[str, str]]]]:
    case_dir = ctx.work_dir / f"bug_{spec.name}"
    case_dir.mkdir(parents=True, exist_ok=True)
    lhs_p = case_dir / "golden.nsx"
    rhs_p = case_dir / "buggy.nsx"
    lhs_p.write_text(spec.lhs_src, encoding="utf-8", newline="\n")
    rhs_p.write_text(spec.rhs_src, encoding="utf-8", newline="\n")

    vcd_p = case_dir / "diff.vcd"
    json_wave_p = case_dir / "diff.json"
    p_vcd = run_lec(
        ctx.nsx_bin,
        [str(lhs_p), str(rhs_p), "--bound", str(spec.bound), "--wave", str(vcd_p), "--json"],
        cwd=case_dir,
        env=ctx.env,
    )
    assert p_vcd.returncode == 1, f"{spec.name} expected exit 1, got {p_vcd.returncode}"
    assert "V6103" in p_vcd.stderr and spec.expected_port in p_vcd.stderr, p_vcd.stderr

    rep = json.loads(p_vcd.stdout)
    assert rep["passed"] is False and rep["status"] == "NOT_EQUIVALENT"
    assert rep["violation_cycle"] == spec.expected_cycle
    div_map = {d["name"]: d for d in rep["diverged_outputs"]}
    assert spec.expected_port in div_map, rep["diverged_outputs"]
    div_entry = div_map[spec.expected_port]
    assert div_entry["lhs_bin"] != div_entry["rhs_bin"]

    vcd_parsed = verify_vcd_cex_scopes_and_port(
        vcd_p, spec.expected_cycle, spec.expected_port, div_entry["lhs_bin"], div_entry["rhs_bin"]
    )

    p_jw = run_lec(
        ctx.nsx_bin,
        [str(lhs_p), str(rhs_p), "--bound", str(spec.bound), "--prove", "--wave", str(json_wave_p)],
        cwd=case_dir,
        env=ctx.env,
    )
    assert p_jw.returncode == 1
    assert f"NOT_EQUIVALENT at cycle {spec.expected_cycle}" in p_jw.stdout
    wave_json = json.loads(json_wave_p.read_text(encoding="utf-8"))
    assert wave_json["status"] == "NOT_EQUIVALENT"
    assert wave_json["violation_cycle"] == spec.expected_cycle
    assert wave_json["miter_diff"] == (["0"] * spec.expected_cycle) + ["1"]
    sig_map = {s["name"]: s for s in wave_json["signals"]}
    assert sig_map[f"lhs.{spec.expected_port}"]["values_bin"][spec.expected_cycle] != (
        sig_map[f"rhs.{spec.expected_port}"]["values_bin"][spec.expected_cycle]
    )
    return rep, wave_json, vcd_parsed


# ============================================================================
# Suite Runners (Categories A, B, and C)
# ============================================================================


def check_category_a_equivalent_refactorings(ctx: LecCtx) -> None:
    specs = [
        EquivPairSpec(
            name="if_else_vs_alt",
            bound=6,
            lhs_files={"prio_if.nsx": PRIO_IF_LHS_NSX},
            rhs_files={"prio_alt.nsx": PRIO_ALT_RHS_NSX},
        ),
        EquivPairSpec(
            name="onehot_if_vs_any",
            bound=6,
            lhs_files={"decode_if.nsx": DECODE_IF_LHS_NSX},
            rhs_files={"decode_any.nsx": DECODE_ANY_RHS_NSX},
        ),
        EquivPairSpec(
            name="monolithic_vs_hierarchy_func_self",
            bound=6,
            extra_args=("--top", "MonoFilter", "--rhs-top", "HierFilterTop"),
            lhs_files={"mono_filter.nsx": MONO_FILTER_LHS_NSX},
            rhs_files={"sub_units.nsx": HIER_SUB_UNITS_RHS_NSX, "hier_top.nsx": HIER_TOP_RHS_NSX},
        ),
        EquivPairSpec(
            name="proc_handshake_vs_state_fsm",
            bound=8,
            lhs_files={"proc_calc.nsx": PROC_CALC_LHS_NSX},
            rhs_files={"fsm_calc.nsx": FSM_CALC_RHS_NSX},
        ),
        EquivPairSpec(
            name="proc_seq_vs_step_counter_reg",
            bound=8,
            lhs_files={"proc_seq.nsx": PROC_SEQ_LHS_NSX},
            rhs_files={"counter_fsm.nsx": COUNTER_FSM_RHS_NSX},
        ),
        EquivPairSpec(
            name="packed_struct_vs_scalar_cse_pipe",
            bound=4,
            lhs_files={"struct_pipe.nsx": STRUCT_PIPE_LHS_NSX},
            rhs_files={"scalar_cse_pipe.nsx": SCALAR_CSE_PIPE_RHS_NSX},
        ),
    ]
    for spec in specs:
        assert_equiv_pair_bmc_and_prove(ctx, spec)


def check_category_b_refactoring_bugs(ctx: LecCtx) -> None:
    _, lat_wave, _ = assert_bug_pair_diagnostics_and_waves(
        ctx,
        BugPairSpec("latency_skew_1cyc", LATENCY_GOLD_NSX, LATENCY_BUG_NSX, 4, 1, "dout"),
    )
    lat_sigs = {s["name"]: s for s in lat_wave["signals"]}
    assert lat_sigs["lhs.dout"]["values_bin"][0] == "00000000"
    assert lat_sigs["rhs.dout"]["values_bin"][:2] == ["00000000", "00000000"]
    assert lat_sigs["lhs.dout"]["values_bin"][1] != "00000000"

    _, prio_wave, (p_vars, p_tl) = assert_bug_pair_diagnostics_and_waves(
        ctx,
        BugPairSpec("alt_priority_inversion", ALT_PRIO_GOLD_NSX, ALT_PRIO_BUG_NSX, 3, 0, "grant_vec"),
    )
    prio_sigs = {s["name"]: s for s in prio_wave["signals"]}
    assert prio_sigs["req_urgent"]["values_bin"][0] == "1"
    assert prio_sigs["req_bg"]["values_bin"][0] == "1"
    assert vcd_value_at(p_tl, p_vars["miter.req_urgent"][2], 0) == "1"
    assert vcd_value_at(p_tl, p_vars["miter.req_bg"][2], 0) == "1"

    _, sat_wave, (s_vars, s_tl) = assert_bug_pair_diagnostics_and_waves(
        ctx,
        BugPairSpec("boundary_0xff_overflow", SAT_BOUND_GOLD_NSX, SAT_BOUND_BUG_NSX, 3, 0, "sat_out"),
    )
    sat_sigs = {s["name"]: s for s in sat_wave["signals"]}
    assert sat_sigs["level_in"]["values_hex"] == ["ff"]
    assert sat_sigs["lhs.sat_out"]["values_bin"] == ["11111111"]
    assert sat_sigs["rhs.sat_out"]["values_bin"] == ["00000000"]
    assert vcd_value_at(s_tl, s_vars["miter.level_in"][2], 0) == "11111111"

    assert_bug_pair_diagnostics_and_waves(
        ctx,
        BugPairSpec("fsm_corner_cycle3", WATCHDOG_GOLD_NSX, WATCHDOG_BUG_NSX, 6, 3, "trip_alarm"),
    )
    wd_dir = ctx.work_dir / "bug_fsm_corner_cycle3"
    lhs_p, rhs_p = wd_dir / "golden.nsx", wd_dir / "buggy.nsx"
    p_b2 = run_lec(ctx.nsx_bin, [str(lhs_p), str(rhs_p), "--bound", "2", "--json"], cwd=wd_dir, env=ctx.env)
    assert p_b2.returncode == 0 and json.loads(p_b2.stdout)["status"] == "EQUIVALENT"
    p_p2 = run_lec(
        ctx.nsx_bin, [str(lhs_p), str(rhs_p), "--bound", "2", "--prove", "--json"], cwd=wd_dir, env=ctx.env
    )
    assert p_p2.returncode == 1 and json.loads(p_p2.stdout)["status"] == "INCONCLUSIVE"


def make_forced_mode_nsxc_wrapper(
    work_dir: Path, real_nsxc: Path, label: str, forced_flags: list[str]
) -> Path:
    body = (
        "import subprocess, sys\n"
        f"real_nsxc = {str(real_nsxc)!r}\n"
        f"forced = {forced_flags!r}\n"
        "filtered = []\n"
        "skip_next = False\n"
        "for tok in sys.argv[1:]:\n"
        "    if skip_next:\n"
        "        skip_next = False\n"
        "        continue\n"
        "    if tok in ('-O0', '-O1', '-O2', '--debug'):\n"
        "        continue\n"
        "    if tok == '--emit-debug-map':\n"
        "        skip_next = True\n"
        "        continue\n"
        "    if tok.startswith('--emit-debug-map='):\n"
        "        continue\n"
        "    filtered.append(tok)\n"
        "if '--debug' in forced:\n"
        "    out_idx = filtered.index('--output')\n"
        "    dbg_p = filtered[out_idx + 1] + '.forced.debug.json'\n"
        "    forced = [*forced, '--emit-debug-map', dbg_p]\n"
        "sys.exit(subprocess.call([real_nsxc, *forced, *filtered]))\n"
    )
    return make_python_tool_wrapper(work_dir, real_nsxc.parent, label, body)


def verify_sv_wire_preservation_diff(ctx: LecCtx, src_file: Path, cg_dir: Path) -> None:
    sv_o0 = cg_dir / "mode_o0.sv"
    sv_o2 = cg_dir / "mode_o2.sv"
    ft_args = ["--firtool", ctx.env["NSX_FIRTOOL"]] if "NSX_FIRTOOL" in ctx.env else []
    r0 = subprocess.run(
        [str(ctx.nsxc_bin), "-O0", *ft_args, "--output", str(sv_o0), str(src_file)],
        capture_output=True,
        text=True,
    )
    r2 = subprocess.run(
        [str(ctx.nsxc_bin), "-O2", *ft_args, "--output", str(sv_o2), str(src_file)],
        capture_output=True,
        text=True,
    )
    assert r0.returncode == 0 and r2.returncode == 0, f"{r0.stderr}\n{r2.stderr}"
    assert "user_tap_w" in sv_o0.read_text(encoding="utf-8")
    assert "user_tap_w" not in sv_o2.read_text(encoding="utf-8")


def discover_real_nsx_tv(nsx_bin: Path) -> Path | None:
    tv_name = "nsx-tv.exe" if os.name == "nt" else "nsx-tv"
    lake_name = "lake.exe" if os.name == "nt" else "lake"
    has_lake = bool(shutil.which("lake")) or (Path.home() / ".elan" / "bin" / lake_name).is_file()
    if not has_lake:
        return None
    for cand in (
        nsx_bin.parent / tv_name,
        REPO_ROOT / "specs" / "lean" / ".lake" / "build" / "bin" / tv_name,
    ):
        if cand.is_file():
            return cand
    on_path = shutil.which("nsx-tv")
    return Path(on_path) if on_path else None


def verify_mixed_blocking_nba_mem_sv_detection(ctx: LecCtx, cg_dir: Path) -> None:
    mem_nsx = cg_dir / "mixed_mem.nsx"
    mem_nsx.write_text(
        "declare MixedMem { input we; output q0[8]; }\n"
        "module MixedMem {\n"
        "    mem m[2][8];\n"
        "    if (we) { m[1'b0] := 8'h11; m[1'b1] := 8'h22; }\n"
        "    q0 = m[1'b0] ^ m[1'b1];\n"
        "}\n",
        encoding="utf-8",
        newline="\n",
    )
    sv_tpl = (
        "module MixedMem(input we, output [7:0] q0, input m_clock, input p_reset);\n"
        "  reg [7:0] m[0:1];\n"
        "  always_ff @(posedge m_clock) begin\n"
        "    if (we & ~p_reset) begin m[1'h0] <= {M0}; m[1'h1] = 8'h22; end\n"
        "  end\n"
        "  assign q0 = m[1'h0] ^ m[1'h1];\n"
        "endmodule\n"
    )
    for tag, m0_lit, exp_rc, exp_status in (
        ("mixed_ok", "8'h11", 0, "PROVED"),
        ("mixed_bad", "8'h99", 1, "NOT_EQUIVALENT"),
    ):
        sv_body = sv_tpl.replace("{M0}", m0_lit)
        wrap_body = (
            "from pathlib import Path\nimport sys\n"
            "out_idx = sys.argv.index('--output')\n"
            f"Path(sys.argv[out_idx + 1]).write_text({sv_body!r}, encoding='utf-8')\n"
        )
        wrap = make_python_tool_wrapper(cg_dir, ctx.nsxc_bin.parent, tag, wrap_body)
        res = run_lec(
            ctx.nsx_bin,
            ["--codegen", "--backend", "smt", "--json", str(mem_nsx)],
            cwd=cg_dir,
            env={**ctx.env, "NSXC": str(wrap)},
        )
        assert res.returncode == exp_rc, f"{tag}: {res.stderr}\n{res.stdout}"
        assert json.loads(res.stdout)["status"] == exp_status


def verify_lean_codegen_modes(ctx: LecCtx, cg_dir: Path) -> list[str]:
    tv_exe = discover_real_nsx_tv(ctx.nsx_bin)
    if tv_exe is None:
        print("[check_nsx_lec_refactoring] SKIP: category_c_lean_backend (nsx-tv/lake unavailable)")
        return ["category_c_lean_backend"]
    lean_file = cg_dir / "lean_mode_target.nsx"
    lean_file.write_text(
        "declare LeanModeTarget {\n"
        "    input en, sel, x[8], y[8];\n"
        "    output out_v[8];\n"
        "}\n"
        "module LeanModeTarget {\n"
        "    reg acc[8] = 8'h00;\n"
        "    wire step[8];\n"
        "    alt {\n"
        "        sel: step = x + y;\n"
        "        else: step = x ^ 8'h5A;\n"
        "    }\n"
        "    if (en) acc := acc + step; else acc := acc;\n"
        "    out_v = acc ^ 8'hA5;\n"
        "}\n",
        encoding="utf-8",
        newline="\n",
    )
    for mode_flag in ("-O0", "-O1", "-O2", "--debug"):
        p_lean = run_lec(
            ctx.nsx_bin,
            [
                "--codegen",
                "--backend",
                "lean",
                "--nsx-tv",
                str(tv_exe),
                mode_flag,
                "--json",
                str(lean_file),
            ],
            cwd=cg_dir,
            env=ctx.env,
        )
        assert p_lean.returncode == 0, (
            f"lean codegen {mode_flag} failed:\n{p_lean.stderr}\n{p_lean.stdout}"
        )
        assert json.loads(p_lean.stdout)["status"] == "PROVED"
    return []


def check_category_c_codegen_modes(ctx: LecCtx) -> list[str]:
    if not ctx.has_firtool:
        print("[check_nsx_lec_refactoring] SKIP: category_c_codegen_modes (firtool unavailable)")
        return ["category_c_codegen_modes"]
    cg_dir = ctx.work_dir / "codegen_modes"
    (cg_dir / "src").mkdir(parents=True, exist_ok=True)
    src_file = cg_dir / "src" / "full_target.nsx"
    src_file.write_text(CODEGEN_CTRL_DATAPATH_NSX, encoding="utf-8", newline="\n")
    (cg_dir / "nsx.toml").write_text(
        '[package]\nname = "full_mode_pkg"\n'
        '[build]\nsources = ["src/full_target.nsx"]\ntop = "FullModeTarget"\n'
        'options = ["-O0"]\n',
        encoding="utf-8",
        newline="\n",
    )

    verify_sv_wire_preservation_diff(ctx, src_file, cg_dir)

    reports: dict[str, dict] = {}
    for mode_flag in ("-O0", "-O1", "-O2", "--debug"):
        p_cg = run_lec(
            ctx.nsx_bin,
            ["--codegen", "--backend", "smt", mode_flag, "--json"],
            cwd=cg_dir,
            env=ctx.env,
        )
        assert p_cg.returncode == 0, f"codegen {mode_flag} failed:\n{p_cg.stderr}\n{p_cg.stdout}"
        rep = json.loads(p_cg.stdout)
        assert rep["passed"] is True and rep["status"] == "PROVED"
        assert rep["module"] == "FullModeTarget" and rep["backend"] == "smt"
        assert rep["checked_outputs"] == 3 and rep["checked_memories"] == 1
        assert rep["checked_registers"] >= 10
        reports[mode_flag] = rep

    mode_pairs = [
        ("o0_vs_o1", "-O0", "-O1"),
        ("o0_vs_o2", "-O0", "-O2"),
        ("o1_vs_o2", "-O1", "-O2"),
        ("debug_vs_o2", "--debug", "-O2"),
    ]
    for label, sv_mode, core_mode in mode_pairs:
        for count_key in ("checked_outputs", "checked_registers", "checked_memories"):
            assert reports[sv_mode][count_key] == reports[core_mode][count_key]
        wrap = make_forced_mode_nsxc_wrapper(cg_dir, ctx.nsxc_bin, f"force_{label}", [sv_mode])
        p_pair = run_lec(
            ctx.nsx_bin,
            ["--codegen", "--backend", "smt", core_mode, "--json", str(src_file)],
            cwd=cg_dir,
            env={**ctx.env, "NSXC": str(wrap)},
        )
        assert p_pair.returncode == 0, f"pair {label} failed:\n{p_pair.stderr}\n{p_pair.stdout}"
        assert json.loads(p_pair.stdout)["status"] == "PROVED"

    verify_mixed_blocking_nba_mem_sv_detection(ctx, cg_dir)
    return verify_lean_codegen_modes(ctx, cg_dir)


def build_cli_context(argv: list[str], temp_root: Path) -> LecCtx:
    ap = argparse.ArgumentParser(prog="check_nsx_lec_refactoring")
    ap.add_argument("--nsx", type=Path, required=True, help="Path to built nsx binary")
    ap.add_argument("--nsxc", type=Path, required=True, help="Path to built nsxc binary")
    ap.add_argument("--firtool", default=None, help="Optional firtool executable path")
    ap.add_argument("--without-firtool", action="store_true", help="Skip firtool codegen checks")
    parsed = ap.parse_args(argv)

    resolved_nsx = parsed.nsx.resolve()
    resolved_nsxc = parsed.nsxc.resolve()
    if not resolved_nsx.is_file() or not resolved_nsxc.is_file():
        raise FileNotFoundError(f"missing binary: nsx={resolved_nsx}, nsxc={resolved_nsxc}")

    proc_env = {**os.environ, "NSXC": str(resolved_nsxc)}
    ft_path = None if parsed.without_firtool else resolve_firtool(parsed.firtool, resolved_nsxc)
    if ft_path is not None:
        proc_env["NSX_FIRTOOL"] = str(Path(ft_path).resolve())
    return LecCtx(resolved_nsx, resolved_nsxc, temp_root, proc_env, ft_path is not None)


def main() -> int:
    with tempfile.TemporaryDirectory(prefix="nsx_lec_refact_") as tmp:
        ctx = build_cli_context(sys.argv[1:], Path(tmp))
        check_category_a_equivalent_refactorings(ctx)
        check_category_b_refactoring_bugs(ctx)
        skipped = check_category_c_codegen_modes(ctx)
    if skipped:
        print(
            "[check_nsx_lec_refactoring] REFACTORING LEC TESTS PASSED "
            f"(skipped: {', '.join(skipped)})"
        )
    else:
        print("[check_nsx_lec_refactoring] ALL REFACTORING & CROSS-MODE LEC TESTS PASSED")
    return 0


if __name__ == "__main__":
    sys.exit(main())
