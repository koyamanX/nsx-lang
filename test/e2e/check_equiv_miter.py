#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""End-to-end binary tests for CoreIR <-> CoreIR miter equivalence checking (#167)."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import tempfile


def parse_scoped_vcd(vcd_text: str) -> tuple[dict[str, tuple[str, int, str]], dict[int, dict[str, str]]]:
    """Parse hierarchical VCD scopes into {'miter.lhs.y': (type, width, id)} and {timestamp: {id: val}}."""
    scope_stack: list[str] = []
    hier_vars: dict[str, tuple[str, int, str]] = {}
    timeline: dict[int, dict[str, str]] = {}
    cur_time = 0
    in_defs = True

    for raw_line in vcd_text.splitlines():
        tok = raw_line.strip()
        if not tok:
            continue
        if in_defs:
            parts = tok.split()
            if parts[0] == "$scope" and len(parts) >= 4:
                scope_stack.append(parts[2])
            elif parts[0] == "$upscope" and scope_stack:
                scope_stack.pop()
            elif parts[0] == "$var" and len(parts) >= 6:
                vtype, width_s, vid, vname = parts[1], parts[2], parts[3], parts[4]
                full_name = ".".join([*scope_stack, vname])
                hier_vars[full_name] = (vtype, int(width_s), vid)
            elif tok == "$enddefinitions $end":
                in_defs = False
            continue

        if tok.startswith("#") and tok[1:].isdigit():
            cur_time = int(tok[1:])
            timeline.setdefault(cur_time, {})
        elif tok in ("$dumpvars", "$end"):
            continue
        elif tok[0] in ("b", "B", "s", "S"):
            val_part, vid = tok[1:].split(None, 1)
            timeline.setdefault(cur_time, {})[vid] = val_part
        elif tok[0] in ("0", "1", "x", "X", "z", "Z"):
            timeline.setdefault(cur_time, {})[tok[1:]] = tok[0].lower()

    return hier_vars, timeline


def vcd_value_at(timeline: dict[int, dict[str, str]], vid: str, target_ts: int) -> str:
    last_val = ""
    for ts in sorted(timeline):
        if ts > target_ts:
            break
        if vid in timeline[ts]:
            last_val = timeline[ts][vid]
    return last_val


def invoke_equiv(
    binary: Path,
    lhs_files: list[Path],
    rhs_files: list[Path],
    out_dir: Path,
    label: str,
    *,
    bound: int = 20,
    prove: bool = False,
    wave_ext: str | None = None,
    extra_flags: list[str] | None = None,
) -> tuple[subprocess.CompletedProcess[str], dict, list[dict], Path | None]:
    eq_json = out_dir / f"{label}.equiv.json"
    dg_json = out_dir / f"{label}.diag.json"
    wave_file = (out_dir / f"{label}.wave{wave_ext}") if wave_ext else None

    argv = [
        str(binary),
        "--bound",
        str(bound),
        "--equiv-json",
        str(eq_json),
        "--diagnostics-json",
        str(dg_json),
    ]
    for rf in rhs_files:
        argv.extend(["--equiv-rhs", str(rf)])
    if prove:
        argv.append("--prove")
    if wave_file is not None:
        argv.extend(["--wave", str(wave_file)])
    if extra_flags:
        argv.extend(extra_flags)
    argv.extend(str(lf) for lf in lhs_files)

    proc = subprocess.run(argv, capture_output=True, text=True)
    assert eq_json.is_file(), f"Missing --equiv-json {eq_json}:\n{proc.stderr}"
    assert dg_json.is_file(), f"Missing --diagnostics-json {dg_json}:\n{proc.stderr}"
    rep = json.loads(eq_json.read_text(encoding="utf-8"))
    diags = json.loads(dg_json.read_text(encoding="utf-8"))
    return proc, rep, diags, wave_file


def check_combinational_refactoring(binary: Path, work: Path) -> None:
    lhs = work / "comb_lhs.nsx"
    rhs = work / "comb_rhs.nsx"
    lhs.write_text(
        """\
declare CombOrig {
    input sel[2], a[8], b[8], c[8];
    output y[8], dm_flag;
}
module CombOrig {
    if (sel == 2'd0) {
        y = (a * b) + (a * c);
    } else if (sel == 2'd1) {
        y = (a ^ b) ^ c;
    } else {
        y = a + b + 8'd1;
    }
    dm_flag = ~(a[0] & b[0]);
}
""",
        encoding="utf-8",
    )
    rhs.write_text(
        """\
declare CombRefactored interface {
    input sel[2], a[8], b[8], c[8];
    output y[8], dm_flag;
}
module CombRefactored {
    alt {
        sel == 2'd0: y = a * (b + c);
        sel == 2'd1: y = a ^ (b ^ c);
        else: y = (b - (~a));
    }
    dm_flag = (~a[0]) | (~b[0]);
}
""",
        encoding="utf-8",
    )

    stale_vcd = work / "comb_ok.wave.vcd"
    stale_vcd.write_text("OLD_STALE_WAVE", encoding="utf-8")
    p_bmc, rep_bmc, diags_bmc, w_path = invoke_equiv(
        binary, [lhs], [rhs], work, "comb_ok", bound=4, prove=False, wave_ext=".vcd"
    )
    assert p_bmc.returncode == 0, p_bmc.stderr
    assert rep_bmc["status"] == "EQUIVALENT" and rep_bmc["passed"] is True
    assert rep_bmc["diverged_outputs"] == []
    assert diags_bmc == []
    assert w_path is not None and not w_path.exists()
    assert "EQUIVALENT" in p_bmc.stderr

    p_prv, rep_prv, diags_prv, _ = invoke_equiv(
        binary, [lhs], [rhs], work, "comb_prove", bound=4, prove=True
    )
    assert p_prv.returncode == 0, p_prv.stderr
    assert rep_prv["status"] == "PROVED" and rep_prv["passed"] is True
    assert rep_prv["induction_depth"] == 0
    assert diags_prv == []
    assert "PROVED" in p_prv.stderr

    io_lhs = work / "io_lhs.nsx"
    io_rhs_ok = work / "io_rhs_ok.nsx"
    io_rhs_bad = work / "io_rhs_bad.nsx"
    io_lhs.write_text(
        "declare IoA { input en, d[4]; output rd[4]; inout bus[4]; }\n"
        "module IoA { if (en) bus = d; rd = bus ^ 4'h3; }\n",
        encoding="utf-8",
    )
    io_rhs_ok.write_text(
        "declare IoB { input en, d[4]; output rd[4]; inout bus[4]; }\n"
        "module IoB { if (!!en) bus = (d | 4'h0); rd = 4'h3 ^ bus; }\n",
        encoding="utf-8",
    )
    io_rhs_bad.write_text(
        "declare IoBad { input en, d[4]; output rd[4]; inout bus[4]; }\n"
        "module IoBad { bus = d; rd = bus ^ 4'h3; }\n",
        encoding="utf-8",
    )
    p_io_ok, rep_io_ok, _, _ = invoke_equiv(
        binary, [io_lhs], [io_rhs_ok], work, "io_ok", bound=2, prove=True
    )
    assert p_io_ok.returncode == 0, p_io_ok.stderr
    assert rep_io_ok["status"] == "PROVED"

    p_io_bad, rep_io_bad, _, io_bad_vcd = invoke_equiv(
        binary, [io_lhs], [io_rhs_bad], work, "io_bad", bound=2, wave_ext=".vcd"
    )
    assert p_io_bad.returncode != 0
    assert rep_io_bad["status"] == "NOT_EQUIVALENT"
    assert any(d["name"] == "bus" for d in rep_io_bad["diverged_outputs"])
    io_flat = {s["name"]: s for s in rep_io_bad["signals"]}
    assert io_flat["lhs.bus"]["values_bin"][0] == "zzzz"
    assert io_flat["lhs.bus"]["values_bin"][0] != io_flat["rhs.bus"]["values_bin"][0]
    assert io_bad_vcd is not None and io_bad_vcd.is_file()
    io_vars, io_tl = parse_scoped_vcd(io_bad_vcd.read_text(encoding="utf-8"))
    assert vcd_value_at(io_tl, io_vars["miter.lhs.bus"][2], 0) == "zzzz"
    assert vcd_value_at(io_tl, io_vars["miter.rhs.bus"][2], 0) != "zzzz"

    # Tri-state Z-mask propagation across Concat, Slice, and Resize
    tri_concat_lhs = work / "tri_concat_lhs.nsx"
    tri_concat_rhs = work / "tri_concat_rhs.nsx"
    tri_concat_lhs.write_text(
        """\
declare TriConcatA {
    input a[2], en;
    output obs[4];
    inout bus[4], wide_bus[4];
}
module TriConcatA {
    bus = {2'bzz, a};
    if (en) wide_bus = {1'bz, 2'bz1, a, 1'bz}[4:1];
    else wide_bus = 2'bz1;
    obs = bus ^ wide_bus;
}
""",
        encoding="utf-8",
    )
    tri_concat_rhs.write_text(
        """\
declare TriConcatB {
    input a[2], en;
    output obs[4];
    inout bus[4], wide_bus[4];
}
module TriConcatB {
    bus = {1'bz, 1'bz, a[1], a[0]};
    if (en) wide_bus = {2'bz1, a};
    else wide_bus = {2'b00, 2'bz1};
    obs = wide_bus ^ bus;
}
""",
        encoding="utf-8",
    )
    p_tc_self, rep_tc_self, _, _ = invoke_equiv(
        binary, [tri_concat_lhs], [tri_concat_lhs], work, "tri_concat_self", bound=2
    )
    assert p_tc_self.returncode == 0, p_tc_self.stderr
    assert rep_tc_self["status"] == "EQUIVALENT"

    p_tc_prv, rep_tc_prv, _, _ = invoke_equiv(
        binary,
        [tri_concat_lhs],
        [tri_concat_rhs],
        work,
        "tri_concat_prove",
        bound=2,
        prove=True,
    )
    assert p_tc_prv.returncode == 0, p_tc_prv.stderr
    assert rep_tc_prv["status"] == "PROVED"


def check_sequential_and_nsl_refactoring(binary: Path, work: Path) -> None:
    # 2a. 3-state FSM + 2-stage pipeline vs explicit 2-bit state reg + retimed pipeline
    fsm_lhs = work / "seq_fsm_lhs.nsx"
    reg_rhs = work / "seq_reg_rhs.nsx"
    fsm_lhs.write_text(
        """\
declare SeqFsmPipe {
    input go, stop, a[8], b[8], mask[8];
    output state_out[2], pipe_y[8];
}
module SeqFsmPipe {
    reg sum_s1[8] = 8'd0;
    reg out_s2[8] = 8'd0;
    state_name IDLE, RUN, COOLDOWN;
    first_state IDLE;

    sum_s1 := a + b;
    out_s2 := sum_s1 ^ mask;
    pipe_y = out_s2;

    state IDLE {
        state_out = 2'd0;
        if (go) goto RUN;
    }
    state RUN {
        state_out = 2'd1;
        if (stop) goto COOLDOWN;
    }
    state COOLDOWN {
        state_out = 2'd2;
        goto IDLE;
    }
}
""",
        encoding="utf-8",
    )
    reg_rhs.write_text(
        """\
declare SeqExplicitPipe {
    input go, stop, a[8], b[8], mask[8];
    output state_out[2], pipe_y[8];
}
module SeqExplicitPipe {
    reg st[2] = 2'd0;
    reg a_s1[8] = 8'd0;
    reg b_s1[8] = 8'd0;
    reg out_s2[8] = 8'd0;

    a_s1 := a;
    b_s1 := b;
    out_s2 := (a_s1 + b_s1) ^ mask;
    pipe_y = out_s2;
    state_out = st;

    alt {
        st == 2'd0: { if (go) st := 2'd1; }
        st == 2'd1: { if (stop) st := 2'd2; }
        else: st := 2'd0;
    }
}
""",
        encoding="utf-8",
    )

    p_seq_b, rep_seq_b, _, _ = invoke_equiv(
        binary, [fsm_lhs], [reg_rhs], work, "seq_bmc", bound=8, prove=False
    )
    assert p_seq_b.returncode == 0, p_seq_b.stderr
    assert rep_seq_b["status"] == "EQUIVALENT"

    p_seq_p, rep_seq_p, _, _ = invoke_equiv(
        binary, [fsm_lhs], [reg_rhs], work, "seq_prove", bound=6, prove=True
    )
    assert p_seq_p.returncode == 0, p_seq_p.stderr
    assert rep_seq_p["status"] == "PROVED"
    assert rep_seq_p["induction_depth"] >= 1

    # 2b. Legacy NSL (--compat=nsl) circuit vs strict NSX (--equiv-rhs-compat=strict) circuit
    # Includes a 16-bit counter whose wrap flag only triggers at 16'hFFFF (exercises Houdini reg invariant!)
    nsl_lhs = work / "legacy_counter.nsl"
    nsx_rhs = work / "strict_counter.nsx"
    nsl_lhs.write_text(
        """\
struct SplitByte { hi[4]; lo[4]; };
declare LegacyNslUnit {
    input x[8], en;
    output nib[4], packed_next[8], wrap;
}
module LegacyNslUnit {
    reg hi_r[4] = 0, lo_r[4] = 0;
    reg cnt16[16] = 0;
    wire arg_w[8], lo_w[4];
    func_self extract_lo(arg_w);
    func extract_lo { lo_w = (SplitByte)(arg_w).lo; }

    if (en) {
        .{hi_r, lo_r} := x;
        cnt16 := cnt16 + 16'd1;
    }
    nib = extract_lo(x).lo_w;
    packed_next = {hi_r, lo_r} + if (en) 8'd1 else 8'd0;
    wrap = (cnt16 == 16'hFFFF);
}
""",
        encoding="utf-8",
    )
    nsx_rhs.write_text(
        """\
declare HelperUnused {
    input a;
    output b;
}
module HelperUnused {
    b = a;
}
declare StrictNsxUnit {
    input x[8], en;
    output nib[4], packed_next[8], wrap;
}
module StrictNsxUnit {
    reg hi_r[4] = 4'd0;
    reg lo_r[4] = 4'd0;
    reg cnt16[16] = 16'd0;

    if (en) {
        hi_r := x[7:4];
        lo_r := x[3:0];
        cnt16 := cnt16 + 16'd1;
    }
    nib = x[3:0];
    if (en) {
        packed_next = {hi_r, lo_r} + 8'd1;
    } else {
        packed_next = {hi_r, lo_r};
    }
    wrap = &cnt16;
}
""",
        encoding="utf-8",
    )

    p_nsl, rep_nsl, diags_nsl, _ = invoke_equiv(
        binary,
        [nsl_lhs],
        [nsx_rhs],
        work,
        "nsl_vs_nsx_prove",
        bound=5,
        prove=True,
        extra_flags=[
            "--compat=nsl",
            "--equiv-rhs-compat=strict",
            "--top",
            "LegacyNslUnit",
            "--equiv-rhs-top",
            "StrictNsxUnit",
        ],
    )
    assert p_nsl.returncode == 0, p_nsl.stderr
    assert rep_nsl["status"] == "PROVED"
    assert rep_nsl["lhs_module"] == "LegacyNslUnit"
    assert rep_nsl["rhs_module"] == "StrictNsxUnit"
    assert diags_nsl == []


def check_combinational_bug_waveforms(binary: Path, work: Path) -> None:
    lhs = work / "bug1_lhs.nsx"
    rhs = work / "bug1_rhs.nsx"
    lhs.write_text(
        """\
declare AluGold {
    input a[4], b[4], op;
    output res[4], parity;
}
module AluGold {
    wire tmp[4];
    if (op) tmp = a ^ b; else tmp = a & b;
    res = tmp;
    parity = ^tmp;
}
""",
        encoding="utf-8",
    )
    rhs.write_text(
        """\
declare AluBug1Bit {
    input a[4], b[4], op;
    output res[4], parity;
}
module AluBug1Bit {
    wire tmp[4];
    if (op) tmp = a ^ b; else tmp = a & b;
    res = tmp;
    parity = (^tmp) ^ (a == 4'hA && b == 4'h5 && !op);
}
""",
        encoding="utf-8",
    )

    p_vcd, rep, diags, vcd_file = invoke_equiv(
        binary, [lhs], [rhs], work, "bug1_vcd", bound=3, wave_ext=".vcd"
    )
    assert p_vcd.returncode != 0
    assert rep["status"] == "NOT_EQUIVALENT" and rep["passed"] is False
    assert rep["violation_cycle"] == 0
    assert len(rep["diverged_outputs"]) == 1
    div0 = rep["diverged_outputs"][0]
    assert div0["name"] == "parity" and div0["lhs_bin"] != div0["rhs_bin"]
    assert any(d["code"] == "V6103" for d in diags)
    assert "NOT_EQUIVALENT at cycle 0" in p_vcd.stderr

    assert vcd_file is not None and vcd_file.is_file()
    hier_vars, timeline = parse_scoped_vcd(vcd_file.read_text(encoding="utf-8"))
    assert "miter.miter_diff" in hier_vars
    assert "miter.lhs.parity" in hier_vars
    assert "miter.rhs.parity" in hier_vars
    assert vcd_value_at(timeline, hier_vars["miter.miter_diff"][2], 0) == "1"
    assert vcd_value_at(timeline, hier_vars["miter.lhs.parity"][2], 0) == div0["lhs_bin"]
    assert vcd_value_at(timeline, hier_vars["miter.rhs.parity"][2], 0) == div0["rhs_bin"]

    p_js, _, _, json_wave = invoke_equiv(
        binary, [lhs], [rhs], work, "bug1_json", bound=3, wave_ext=".json"
    )
    assert p_js.returncode != 0
    assert json_wave is not None and json_wave.is_file()
    wdata = json.loads(json_wave.read_text(encoding="utf-8"))
    assert wdata["status"] == "NOT_EQUIVALENT"
    assert wdata["violation_cycle"] == 0
    flat = {s["name"]: s for s in wdata["signals"]}
    assert "lhs.parity" in flat and "rhs.parity" in flat
    assert flat["lhs.parity"]["values_bin"][0] != flat["rhs.parity"]["values_bin"][0]
    assert flat["a"]["values_hex"] == ["a"]
    assert flat["b"]["values_hex"] == ["5"]
    assert flat["op"]["values_bin"] == ["0"]


def check_delayed_multicycle_bug(binary: Path, work: Path) -> None:
    # Diverges ONLY at exact cycle 3 (cycles 0, 1, 2 are 100% identical)
    lhs = work / "delay_lhs.nsx"
    rhs = work / "delay_rhs.nsx"
    lhs.write_text(
        """\
declare DelayGold {
    input en, din[4];
    output dout[4];
}
module DelayGold {
    reg step_cnt[3] = 3'd0;
    reg acc[4] = 4'd0;
    if (en && step_cnt < 3'd5) {
        step_cnt := step_cnt + 3'd1;
    }
    acc := acc + din;
    dout = acc;
}
""",
        encoding="utf-8",
    )
    rhs.write_text(
        """\
declare DelayBugCyc3 {
    input en, din[4];
    output dout[4];
}
module DelayBugCyc3 {
    reg step_cnt[3] = 3'd0;
    reg acc[4] = 4'd0;
    if (en && step_cnt < 3'd5) {
        step_cnt := step_cnt + 3'd1;
    }
    acc := acc + din;
    if (step_cnt == 3'd3 && en && (din == 4'h7)) {
        dout = acc ^ 4'h1;
    } else {
        dout = acc;
    }
}
""",
        encoding="utf-8",
    )

    # 1. --bound 2 (BMC) -> EQUIVALENT (exit 0)
    p_b2, rep_b2, diags_b2, _ = invoke_equiv(
        binary, [lhs], [rhs], work, "delay_b2", bound=2, prove=False
    )
    assert p_b2.returncode == 0, p_b2.stderr
    assert rep_b2["status"] == "EQUIVALENT" and rep_b2["passed"] is True
    assert diags_b2 == []

    # 2. --bound 2 --prove -> INCONCLUSIVE (exit 1)
    p_p2, rep_p2, diags_p2, _ = invoke_equiv(
        binary, [lhs], [rhs], work, "delay_p2", bound=2, prove=True
    )
    assert p_p2.returncode != 0
    assert rep_p2["status"] == "INCONCLUSIVE" and rep_p2["passed"] is False
    assert any(d["code"] == "V6100" and d["severity"] == "warning" for d in diags_p2)
    assert "INCONCLUSIVE" in p_p2.stderr

    # 3. --bound 5 -> NOT_EQUIVALENT at exact violation_cycle == 3 with VCD & JSON waveforms
    p_b5, rep_b5, diags_b5, vcd_b5 = invoke_equiv(
        binary, [lhs], [rhs], work, "delay_b5", bound=5, prove=False, wave_ext=".vcd"
    )
    assert p_b5.returncode != 0
    assert rep_b5["status"] == "NOT_EQUIVALENT"
    assert rep_b5["violation_cycle"] == 3
    assert rep_b5["num_cycles"] == 4
    assert rep_b5["miter_diff"] == ["0", "0", "0", "1"]
    assert any(d["code"] == "V6103" for d in diags_b5)

    flat = {s["name"]: s for s in rep_b5["signals"]}
    assert flat["lhs.dout"]["values_bin"][:3] == flat["rhs.dout"]["values_bin"][:3]
    assert flat["lhs.dout"]["values_bin"][3] != flat["rhs.dout"]["values_bin"][3]
    assert "post_edge_bin" in flat["lhs.step_cnt"]

    assert vcd_b5 is not None and vcd_b5.is_file()
    hier_vars, timeline = parse_scoped_vcd(vcd_b5.read_text(encoding="utf-8"))
    diff_id = hier_vars["miter.miter_diff"][2]
    lhs_dout_id = hier_vars["miter.lhs.dout"][2]
    rhs_dout_id = hier_vars["miter.rhs.dout"][2]
    for cyc_ts in (0, 10, 20):
        assert vcd_value_at(timeline, diff_id, cyc_ts) == "0"
        assert vcd_value_at(timeline, lhs_dout_id, cyc_ts) == vcd_value_at(
            timeline, rhs_dout_id, cyc_ts
        )
    assert vcd_value_at(timeline, diff_id, 30) == "1"
    assert vcd_value_at(timeline, lhs_dout_id, 30) != vcd_value_at(
        timeline, rhs_dout_id, 30
    )

    p_b5_js, _, _, js_b5 = invoke_equiv(
        binary, [lhs], [rhs], work, "delay_b5_js", bound=5, prove=True, wave_ext=".json"
    )
    assert p_b5_js.returncode != 0
    assert js_b5 is not None and js_b5.is_file()
    js_payload = json.loads(js_b5.read_text(encoding="utf-8"))
    assert js_payload["violation_cycle"] == 3


def check_port_mismatches_and_cli(binary: Path, work: Path) -> None:
    base = work / "port_base.nsx"
    bad_w = work / "port_width.nsx"
    bad_missing = work / "port_missing.nsx"
    bad_dir = work / "port_dir.nsx"

    base.write_text(
        "declare PortBase { input a[8], b[4]; output y[8]; }\n"
        "module PortBase { y = a + {4'd0, b}; }\n",
        encoding="utf-8",
    )
    bad_w.write_text(
        "declare PortBadW { input a[8], b[4]; output y[4]; }\n"
        "module PortBadW { y = a[3:0] + b; }\n",
        encoding="utf-8",
    )
    bad_missing.write_text(
        "declare PortMissing { input a[8]; output y[8]; }\n"
        "module PortMissing { y = a; }\n",
        encoding="utf-8",
    )
    bad_dir.write_text(
        "declare PortBadDir { input a[8]; output b[4], y[8]; }\n"
        "module PortBadDir { b = 4'd0; y = a; }\n",
        encoding="utf-8",
    )

    p_w, rep_w, diags_w, _ = invoke_equiv(binary, [base], [bad_w], work, "pm_width")
    assert p_w.returncode != 0
    assert rep_w["status"] == "PORT_MISMATCH" and rep_w["passed"] is False
    assert any(d["req_id"] == "NSX-0.1-004" and d["code"] == "V6102" for d in diags_w)
    assert "PORT_MISMATCH" in p_w.stderr

    p_m, rep_m, diags_m, _ = invoke_equiv(
        binary, [base], [bad_missing], work, "pm_missing"
    )
    assert p_m.returncode != 0
    assert rep_m["status"] == "PORT_MISMATCH"
    assert any(d["req_id"] == "NSX-0.1-003" and d["code"] == "V6101" for d in diags_m)

    p_d, rep_d, diags_d, _ = invoke_equiv(binary, [base], [bad_dir], work, "pm_dir")
    assert p_d.returncode != 0
    assert rep_d["status"] == "PORT_MISMATCH"
    assert any(d["req_id"] == "NSX-0.1-003" and d["code"] == "V6101" for d in diags_d)

    # --lec-rhs synonym and orphan --equiv-rhs-top rejection
    lec_ok = subprocess.run(
        [str(binary), "--lec-rhs", str(base), str(base)],
        capture_output=True,
        text=True,
    )
    assert lec_ok.returncode == 0 and "EQUIVALENT" in lec_ok.stderr

    orphan_err = subprocess.run(
        [str(binary), "--equiv-rhs-top", "PortBase", str(base)],
        capture_output=True,
        text=True,
    )
    assert orphan_err.returncode != 0 and "--equiv-rhs" in orphan_err.stderr


def check_reset_clock_mem_and_cli_regressions(binary: Path, work: Path) -> None:
    # 1. Shared symbolic mid-run reset:
    #    - Under sync reset, matches through cycle 1 and diverges at cycle 2 when p_reset=1 at cycle 1.
    #    - Under default async reset, matches at cycle 0 and diverges at cycle 1 when p_reset=1 at cycle 1.
    rst_lhs = work / "mid_rst_lhs.nsx"
    rst_rhs = work / "mid_rst_rhs.nsx"
    rst_lhs.write_text(
        """\
declare MidRstReg {
    input we, din[8];
    output dout[8];
}
module MidRstReg {
    reg r[8] = 8'h00;
    if (we) r := din;
    dout = r;
}
""",
        encoding="utf-8",
    )
    rst_rhs.write_text(
        """\
declare MidRstMem {
    input we, din[8];
    output dout[8];
}
module MidRstMem {
    mem slot[1][8] = {8'h00};
    if (we) slot[1'b0] := din;
    dout = slot[1'b0];
}
""",
        encoding="utf-8",
    )
    p_r1, rep_r1, _, _ = invoke_equiv(
        binary,
        [rst_lhs],
        [rst_rhs],
        work,
        "mid_rst_sync_b1",
        bound=1,
        extra_flags=["--reset-mode", "sync"],
    )
    assert p_r1.returncode == 0 and rep_r1["status"] == "EQUIVALENT"

    p_r2, rep_r2, _, rst_vcd = invoke_equiv(
        binary,
        [rst_lhs],
        [rst_rhs],
        work,
        "mid_rst_sync_b2",
        bound=3,
        wave_ext=".vcd",
        extra_flags=["--reset-mode", "sync"],
    )
    assert p_r2.returncode != 0 and rep_r2["status"] == "NOT_EQUIVALENT"
    assert rep_r2["violation_cycle"] == 2
    r_flat = {s["name"]: s for s in rep_r2["signals"]}
    assert r_flat["p_reset"]["values_bin"][:2] == ["0", "1"]
    assert r_flat["we"]["values_bin"][0] == "1"
    assert rst_vcd is not None and rst_vcd.is_file()
    rv_vars, rv_tl = parse_scoped_vcd(rst_vcd.read_text(encoding="utf-8"))
    assert vcd_value_at(rv_tl, rv_vars["miter.p_reset"][2], 0) == "0"
    assert vcd_value_at(rv_tl, rv_vars["miter.p_reset"][2], 10) == "1"

    p_ra0, rep_ra0, _, _ = invoke_equiv(
        binary, [rst_lhs], [rst_rhs], work, "mid_rst_async_b0", bound=0
    )
    assert p_ra0.returncode == 0 and rep_ra0["status"] == "EQUIVALENT"

    p_ra1, rep_ra1, _, _ = invoke_equiv(
        binary, [rst_lhs], [rst_rhs], work, "mid_rst_async_b2", bound=2
    )
    assert p_ra1.returncode != 0 and rep_ra1["status"] == "NOT_EQUIVALENT"
    assert rep_ra1["violation_cycle"] == 1

    # 2. Derived child clock rejected as INCONCLUSIVE (V6100), while direct m_clock forwarding passes
    drv_clk = work / "derived_clk.nsx"
    fwd_clk = work / "forwarded_clk.nsx"
    child_hdr = """\
declare ChildHeld interface {
    input m_clock, p_reset, d[8];
    output q[8];
}
module ChildHeld {
    reg held[8] = 8'h00;
    held := d;
    q = held;
}
"""
    drv_clk.write_text(
        child_hdr
        + """\
declare DerivedTop {
    input d[8];
    output q[8];
}
module DerivedTop {
    reg div = 1'b0;
    ChildHeld u;
    div := ~div;
    u.m_clock = div;
    u.p_reset = p_reset;
    u.d = d;
    q = u.q;
}
""",
        encoding="utf-8",
    )
    fwd_clk.write_text(
        child_hdr
        + """\
declare ForwardedTop {
    input d[8];
    output q[8];
}
module ForwardedTop {
    ChildHeld u;
    u.m_clock = m_clock;
    u.p_reset = p_reset;
    u.d = d;
    q = u.q;
}
""",
        encoding="utf-8",
    )
    p_dc, rep_dc, diags_dc, _ = invoke_equiv(
        binary, [drv_clk], [drv_clk], work, "derived_clk_inc", bound=3
    )
    assert p_dc.returncode != 0
    assert rep_dc["status"] == "INCONCLUSIVE" and rep_dc["passed"] is False
    assert any(
        d["code"] == "V6100" and "derived/multi-clock domain" in d["reason"]
        for d in diags_dc
    )

    p_fc, rep_fc, _, _ = invoke_equiv(
        binary, [fwd_clk], [fwd_clk], work, "forwarded_clk_prv", bound=3, prove=True
    )
    assert p_fc.returncode == 0 and rep_fc["status"] == "PROVED"

    # 3. Uninitialized memory load-then-hold post-edge continuity
    mem_lhs = work / "mem_post_lhs.nsx"
    mem_rhs = work / "mem_post_rhs.nsx"
    mem_lhs.write_text(
        """\
declare MemHoldLhs interface {
    input m_clock;
    output y[8];
}
module MemHoldLhs {
    mem lut[2][8];
    reg loaded = 1'b0;
    reg held[8] = 8'h00;
    if (!loaded) {
        held := lut[1'b0];
        loaded := 1'b1;
    }
    y = held;
}
""",
        encoding="utf-8",
    )
    mem_rhs.write_text(
        """\
declare MemHoldRhs interface {
    input m_clock;
    output y[8];
}
module MemHoldRhs {
    reg loaded = 1'b0;
    reg held[8] = 8'h00;
    if (!loaded) {
        held := 8'h00;
        loaded := 1'b1;
    }
    y = held;
}
""",
        encoding="utf-8",
    )
    p_mp, rep_mp, _, mp_vcd = invoke_equiv(
        binary, [mem_lhs], [mem_rhs], work, "mem_post_hold", bound=3, wave_ext=".vcd"
    )
    assert p_mp.returncode != 0 and rep_mp["violation_cycle"] == 1
    mp_flat = {s["name"]: s for s in rep_mp["signals"]}
    held_c1 = mp_flat["lhs.held"]["values_bin"][1]
    assert held_c1 != "00000000"
    assert mp_flat["lhs.held"]["post_edge_bin"] == held_c1
    assert mp_vcd is not None and mp_vcd.is_file()
    mp_vars, mp_tl = parse_scoped_vcd(mp_vcd.read_text(encoding="utf-8"))
    assert vcd_value_at(mp_tl, mp_vars["miter.lhs.held"][2], 20) == held_c1

    # 4. User port named 'miter_diff' avoids collision in VCD & JSON
    md_lhs = work / "md_port_lhs.nsx"
    md_rhs = work / "md_port_rhs.nsx"
    md_lhs.write_text(
        "declare MdA { input miter_diff, x; output y; }\n"
        "module MdA { y = miter_diff ^ x; }\n",
        encoding="utf-8",
    )
    md_rhs.write_text(
        "declare MdB { input miter_diff, x; output y; }\n"
        "module MdB { y = miter_diff & x; }\n",
        encoding="utf-8",
    )
    p_md, rep_md, _, md_vcd = invoke_equiv(
        binary, [md_lhs], [md_rhs], work, "md_collision", bound=2, wave_ext=".vcd"
    )
    assert p_md.returncode != 0
    md_by_name = {s["name"]: s for s in rep_md["signals"]}
    assert len(md_by_name) == len(rep_md["signals"])
    assert md_by_name["miter_diff"]["kind"] == "input"
    assert md_by_name["miter_diff_1"]["kind"] == "miter"
    assert md_vcd is not None and md_vcd.is_file()
    md_vars, md_tl = parse_scoped_vcd(md_vcd.read_text(encoding="utf-8"))
    assert "miter.miter_diff" in md_vars and "miter.miter_diff_1" in md_vars
    assert vcd_value_at(md_tl, md_vars["miter.miter_diff_1"][2], 0) == "1"

    # 5. Default RHS target module selection matches LHS module name before trailing modules
    def_lhs = work / "default_sel_lhs.nsx"
    def_rhs = work / "default_sel_rhs.nsx"
    def_lhs.write_text(
        "declare SharedTop { input a[4]; output y[4]; }\n"
        "module SharedTop { y = a + 4'd1; }\n",
        encoding="utf-8",
    )
    def_rhs.write_text(
        "declare SharedTop { input a[4]; output y[4]; }\n"
        "module SharedTop { y = 4'd1 + a; }\n"
        "declare TrailingUnrelated { input u, v; output w; }\n"
        "module TrailingUnrelated { w = u & v; }\n",
        encoding="utf-8",
    )
    p_ds, rep_ds, _, _ = invoke_equiv(
        binary, [def_lhs], [def_rhs], work, "default_rhs_match", bound=2, prove=True
    )
    assert p_ds.returncode == 0, p_ds.stderr
    assert rep_ds["rhs_module"] == "SharedTop" and rep_ds["status"] == "PROVED"

    # 6. Overlapping --equiv-json and --wave path is rejected without deleting existing file
    overlap_path = work / "overlap_report.json"
    overlap_path.write_text('{"keep":true}\n', encoding="utf-8")
    p_ov = subprocess.run(
        [
            str(binary),
            "--equiv-rhs",
            str(def_lhs),
            "--equiv-json",
            str(overlap_path),
            "--wave",
            str(work / "." / "overlap_report.json"),
            str(def_lhs),
        ],
        capture_output=True,
        text=True,
    )
    assert p_ov.returncode != 0
    assert overlap_path.is_file()
    assert json.loads(overlap_path.read_text(encoding="utf-8")) == {"keep": True}

    # 7. Combining --equiv-rhs with explicit --verify / --verify-json runs BOTH checks
    both_oob = work / "both_equiv_verify_oob.nsx"
    both_oob.write_text(
        """\
declare BothOob {
    input idx[2];
    output y[4];
}
module BothOob {
    mem rom[3][4] = {4'h1, 4'h2, 4'h3};
    if (idx < 2'd3) y = rom[idx];
    else y = rom[idx] & 4'd0;
}
""",
        encoding="utf-8",
    )
    eq_both = work / "both.equiv.json"
    ver_both = work / "both.verify.json"
    p_both = subprocess.run(
        [
            str(binary),
            "--equiv-rhs",
            str(both_oob),
            "--equiv-json",
            str(eq_both),
            "--verify-json",
            str(ver_both),
            str(both_oob),
        ],
        capture_output=True,
        text=True,
    )
    assert p_both.returncode != 0
    assert eq_both.is_file() and ver_both.is_file()
    assert json.loads(eq_both.read_text(encoding="utf-8"))["status"] == "EQUIVALENT"
    assert (
        json.loads(ver_both.read_text(encoding="utf-8"))["overall_status"]
        == "VIOLATED"
    )

    eq_clean = work / "both_ok.equiv.json"
    ver_clean = work / "both_ok.verify.json"
    p_both_ok = subprocess.run(
        [
            str(binary),
            "--equiv-rhs",
            str(def_lhs),
            "--equiv-json",
            str(eq_clean),
            "--verify-json",
            str(ver_clean),
            str(def_lhs),
        ],
        capture_output=True,
        text=True,
    )
    assert p_both_ok.returncode == 0, p_both_ok.stderr
    assert json.loads(eq_clean.read_text(encoding="utf-8"))["status"] == "EQUIVALENT"
    assert (
        json.loads(ver_clean.read_text(encoding="utf-8"))["overall_status"] == "SAFE"
    )


def check_round2_miter_and_path_regressions(binary: Path, work: Path) -> None:
    # 1. Clock-dependent combinational outputs vs constant, self-clock, and sequential clock-as-data
    clk_out = work / "clk_out.nsx"
    const1_out = work / "const1_out.nsx"
    const1_iface = work / "const1_iface.nsx"
    clk_seq_data = work / "clk_seq_data.nsx"
    clk_out.write_text(
        "declare ClkOut { output q; }\nmodule ClkOut { q = m_clock; }\n",
        encoding="utf-8",
    )
    const1_out.write_text(
        "declare Const1Out { output q; }\nmodule Const1Out { q = 1'b1; }\n",
        encoding="utf-8",
    )
    const1_iface.write_text(
        "declare Const1Iface interface { output q; }\n"
        "module Const1Iface { q = 1'b1; }\n",
        encoding="utf-8",
    )
    clk_seq_data.write_text(
        "declare ClkSeq { output q; }\n"
        "module ClkSeq { reg r = 1'b0; r := m_clock; q = r; }\n",
        encoding="utf-8",
    )

    p_cbad, rep_cbad, _, _ = invoke_equiv(
        binary, [clk_out], [const1_out], work, "clk_vs_one", bound=2, prove=True
    )
    assert p_cbad.returncode != 0 and rep_cbad["status"] == "NOT_EQUIVALENT"
    assert rep_cbad["violation_cycle"] == 0
    cbad_sigs = {s["name"]: s for s in rep_cbad["signals"]}
    assert cbad_sigs["m_clock"]["values_bin"] == ["0"]

    p_cif, rep_cif, _, _ = invoke_equiv(
        binary, [clk_out], [const1_iface], work, "clk_vs_iface_one", bound=2, prove=True
    )
    assert p_cif.returncode != 0 and rep_cif["status"] == "NOT_EQUIVALENT"

    p_cok, rep_cok, _, _ = invoke_equiv(
        binary, [clk_out], [clk_out], work, "clk_vs_clk", bound=2, prove=True
    )
    assert p_cok.returncode == 0 and rep_cok["status"] == "PROVED"

    p_cseq, rep_cseq, diags_cseq, _ = invoke_equiv(
        binary, [clk_seq_data], [clk_seq_data], work, "clk_seq_inc", bound=2
    )
    assert p_cseq.returncode != 0 and rep_cseq["status"] == "INCONCLUSIVE"
    assert any(d["code"] == "V6100" for d in diags_cseq)

    # 2. Asynchronous reset immediate current-cycle effect vs synchronous next-cycle-only reset
    async_lhs = work / "async_rst_lhs.nsx"
    async_rhs = work / "async_rst_rhs.nsx"
    async_lhs.write_text(
        "declare AsyncLhs { output q; }\n"
        "module AsyncLhs { reg r = 1'b0; r := 1'b1; q = r; }\n",
        encoding="utf-8",
    )
    async_rhs.write_text(
        "declare AsyncRhs { output q; }\n"
        "module AsyncRhs { reg r = 1'b0; r := 1'b1; q = if (p_reset) 1'b0 else r; }\n",
        encoding="utf-8",
    )
    p_ar, rep_ar, _, _ = invoke_equiv(
        binary, [async_lhs], [async_rhs], work, "async_rst_prv", bound=4, prove=True
    )
    assert p_ar.returncode == 0 and rep_ar["status"] == "PROVED"

    p_sr, rep_sr, _, _ = invoke_equiv(
        binary,
        [async_lhs],
        [async_rhs],
        work,
        "sync_rst_diff",
        bound=4,
        extra_flags=["--reset-mode", "sync"],
    )
    assert p_sr.returncode != 0 and rep_sr["status"] == "NOT_EQUIVALENT"
    assert rep_sr["violation_cycle"] == 1

    # 3. Declaration-only external child instance -> INCONCLUSIVE (V6100), not false NOT_EQUIVALENT
    ext_top = work / "extern_child_top.nsx"
    ext_top.write_text(
        "declare ExtChild { input d[4]; output q[4]; }\n"
        "declare ExtTop { input d[4]; output q[4]; }\n"
        "module ExtTop { ExtChild u; u.d = d; q = u.q; }\n",
        encoding="utf-8",
    )
    p_ext, rep_ext, diags_ext, _ = invoke_equiv(
        binary, [ext_top], [ext_top], work, "extern_inc", bound=2
    )
    assert p_ext.returncode != 0 and rep_ext["status"] == "INCONCLUSIVE"
    assert any(
        d["code"] == "V6100" and "external module instance" in d["reason"]
        for d in diags_ext
    )

    # 4. Register-write conflict choice at earlier cycle preserved in post-edge observer
    conf_lhs = work / "reg_conf_hold_lhs.nsx"
    conf_rhs = work / "reg_conf_hold_rhs.nsx"
    conf_lhs.write_text(
        """\
declare RegConfHoldLhs interface {
    input m_clock;
    output y;
}
module RegConfHoldLhs {
    reg loaded = 1'b0;
    reg zero = 1'b0;
    reg held = 1'b0;
    if (!loaded) {
        held := 1'b0;
        loaded := 1'b1;
    }
    if (!zero && !loaded) held := 1'b1;
    y = held;
}
""",
        encoding="utf-8",
    )
    conf_rhs.write_text(
        "declare RegConfHoldRhs interface { input m_clock; output y; }\n"
        "module RegConfHoldRhs { y = 1'b0; }\n",
        encoding="utf-8",
    )
    p_ch, rep_ch, _, ch_vcd = invoke_equiv(
        binary, [conf_lhs], [conf_rhs], work, "reg_conf_post", bound=3, wave_ext=".vcd"
    )
    assert p_ch.returncode != 0 and rep_ch["violation_cycle"] == 1
    ch_flat = {s["name"]: s for s in rep_ch["signals"]}
    assert ch_flat["lhs.held"]["values_bin"][1] == "1"
    assert ch_flat["lhs.held"]["post_edge_bin"] == "1"
    assert ch_vcd is not None and ch_vcd.is_file()
    ch_vars, ch_tl = parse_scoped_vcd(ch_vcd.read_text(encoding="utf-8"))
    assert vcd_value_at(ch_tl, ch_vars["miter.lhs.held"][2], 20) == "1"

    # 5. Filesystem aliases (hard links & dangling symlinks) and cross-flag / stdout collisions
    hard_a = work / "hard_alias_a.json"
    hard_b = work / "hard_alias_b.json"
    hard_a.write_text('{"sentinel":"hard"}\n', encoding="utf-8")
    os.link(hard_a, hard_b)

    dangling_target = work / "missing_alias_target.json"
    dangling_link = work / "dangling_alias_link.json"

    keep_diag = work / "shared_diag_equiv.json"
    keep_diag.write_text('{"sentinel":"diag"}\n', encoding="utf-8")
    keep_ir = work / "shared_core_ir.json"
    keep_ir.write_text('{"sentinel":"ir"}\n', encoding="utf-8")

    rejected_invocations = [
        ["--equiv-json", str(hard_a), "--wave", str(hard_b)],
        ["--equiv-json", str(keep_diag), "--diagnostics-json", str(keep_diag)],
        ["--emit-core-ir", str(keep_ir), "--wave", str(keep_ir)],
        ["--emit-core-ir", str(keep_ir), "--equiv-json", str(keep_ir)],
        ["--equiv-json", "-", "--verify-json", "-"],
        ["--equiv-json", "-", "--diagnostics-json", "-"],
    ]
    if os.name != "nt":
        os.symlink(dangling_target.name, dangling_link)
        rejected_invocations.append(["--equiv-json", str(dangling_link), "--wave", str(dangling_target)])
    if binary.stem == "nsxc":
        rejected_invocations.append(["--output", str(keep_ir), "--wave", str(keep_ir)])

    for bad_flags in rejected_invocations:
        p_rej = subprocess.run(
            [str(binary), "--equiv-rhs", str(clk_out), *bad_flags, str(clk_out)],
            capture_output=True,
            text=True,
        )
        assert p_rej.returncode != 0, f"Expected failure for {bad_flags}"

    assert json.loads(hard_a.read_text(encoding="utf-8")) == {"sentinel": "hard"}
    assert not dangling_target.exists()
    assert json.loads(keep_diag.read_text(encoding="utf-8")) == {"sentinel": "diag"}
    assert json.loads(keep_ir.read_text(encoding="utf-8")) == {"sentinel": "ir"}

    # Single stdout '--equiv-json -' remains valid and emits a single JSON document
    p_stdout = subprocess.run(
        [str(binary), "--equiv-rhs", str(clk_out), "--equiv-json", "-", str(clk_out)],
        capture_output=True,
        text=True,
    )
    assert p_stdout.returncode == 0, p_stdout.stderr
    assert json.loads(p_stdout.stdout)["status"] == "EQUIVALENT"


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--standalone", type=Path, default=None)
    parser.add_argument("--nsxc", type=Path, default=None)
    parser.add_argument("--allow-missing-standalone", action="store_true")
    args = parser.parse_args()

    binaries: list[Path] = []
    if args.standalone is not None:
        if not args.allow_missing_standalone:
            assert (
                args.standalone.is_file()
            ), f"Missing standalone binary: {args.standalone}"
        if args.standalone.is_file():
            binaries.append(args.standalone.resolve())
    if args.nsxc is not None:
        assert args.nsxc.is_file(), f"Missing nsxc binary: {args.nsxc}"
        binaries.append(args.nsxc.resolve())
    assert binaries, "No equivalence checker binaries found to test"

    with tempfile.TemporaryDirectory(prefix="nsx_equiv_miter_") as td:
        root = Path(td)
        for idx, binary in enumerate(binaries):
            sub = root / f"bin_{idx}_{binary.name}"
            sub.mkdir(parents=True, exist_ok=True)
            check_combinational_refactoring(binary, sub)
            check_sequential_and_nsl_refactoring(binary, sub)
            check_combinational_bug_waveforms(binary, sub)
            check_delayed_multicycle_bug(binary, sub)
            check_port_mismatches_and_cli(binary, sub)
            check_reset_clock_mem_and_cli_regressions(binary, sub)
            check_round2_miter_and_path_regressions(binary, sub)

    print("check_equiv_miter: all CoreIR <-> CoreIR miter equivalence E2E tests passed")


if __name__ == "__main__":
    main()
