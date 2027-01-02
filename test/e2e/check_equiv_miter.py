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
    ]
    if binary.stem == "nsxc":
        rejected_invocations.append(["--emit-core-ir", "-", "--diagnostics-json", "-"])
    else:
        rejected_invocations.append(["--equiv-json", "-", "--diagnostics-json", "-"])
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


def check_round3_rhs_safety_clock_tristate_and_deep_mem(
    binary: Path, work: Path
) -> None:
    # 1. Protect LHS & RHS input source files from output writers (including aliases)
    lhs_src = work / "r3_protect_lhs.nsx"
    rhs_src = work / "r3_protect_rhs.nsx"
    rhs_json_named = work / "r3_protect_rhs_src.json"
    lhs_text = "declare R3ProtA { input x; output y; }\nmodule R3ProtA { y = x; }\n"
    rhs_text = "declare R3ProtB { input x; output y; }\nmodule R3ProtB { y = !!x; }\n"
    lhs_src.write_text(lhs_text, encoding="utf-8")
    rhs_src.write_text(rhs_text, encoding="utf-8")
    rhs_json_named.write_text(rhs_text, encoding="utf-8")

    rhs_hard = work / "r3_protect_rhs_hard.nsx"
    os.link(rhs_src, rhs_hard)

    alias_cases = [
        ["--emit-core-ir", str(rhs_src), "--equiv-rhs", str(rhs_src), str(lhs_src)],
        ["--equiv-json", str(rhs_src), "--equiv-rhs", str(rhs_src), str(lhs_src)],
        ["--diagnostics-json", str(rhs_src), "--equiv-rhs", str(rhs_src), str(lhs_src)],
        ["--emit-core-ir", str(rhs_hard), "--equiv-rhs", str(rhs_src), str(lhs_src)],
        ["--emit-core-ir", str(lhs_src), "--equiv-rhs", str(rhs_src), str(lhs_src)],
        ["--equiv-json", str(lhs_src), "--equiv-rhs", str(rhs_src), str(lhs_src)],
        ["--wave", str(rhs_json_named), "--equiv-rhs", str(rhs_json_named), str(lhs_src)],
        ["-E", "--output", str(lhs_src), str(lhs_src)],
    ]
    if os.name != "nt":
        rhs_sym = work / "r3_protect_rhs_sym.nsx"
        os.symlink(rhs_src.name, rhs_sym)
        alias_cases.append(
            ["--emit-core-ir", str(rhs_sym), "--equiv-rhs", str(rhs_src), str(lhs_src)]
        )
    if binary.stem == "nsxc":
        alias_cases.append(
            ["--output", str(rhs_src), "--equiv-rhs", str(rhs_src), str(lhs_src)]
        )
    else:
        alias_cases.append(
            [
                "--emit-program-core-ir",
                str(rhs_src),
                "--equiv-rhs",
                str(rhs_src),
                str(lhs_src),
            ]
        )

    for bad_argv in alias_cases:
        p_alias = subprocess.run(
            [str(binary), *bad_argv],
            capture_output=True,
            text=True,
        )
        assert p_alias.returncode != 0, f"Expected input-overwrite rejection: {bad_argv}"
        assert lhs_src.read_text(encoding="utf-8") == lhs_text
        assert rhs_src.read_text(encoding="utf-8") == rhs_text
        assert rhs_json_named.read_text(encoding="utf-8") == rhs_text

    # 2. Preserve existing compiler outputs when RHS compilation fails (CLI-3.0-004),
    #    while still emitting CoreIR when both compile cleanly even if NOT_EQUIVALENT.
    broken_rhs = work / "r3_broken_rhs.nsx"
    broken_rhs.write_text("declare BrokenRhs { input x; output y;\n", encoding="utf-8")
    existing_core = work / "r3_existing_core.json"
    existing_core.write_text('{"sentinel":"keep_core_ir"}\n', encoding="utf-8")
    extra_preserve: list[str] = []
    existing_prog = work / "r3_existing_prog.json"
    existing_sv = work / "r3_existing_out.sv"
    if binary.stem == "nsxc":
        existing_sv.write_text("// sentinel_sv\n", encoding="utf-8")
        extra_preserve = ["--output", str(existing_sv)]
    else:
        existing_prog.write_text('{"sentinel":"keep_prog_ir"}\n', encoding="utf-8")
        extra_preserve = ["--emit-program-core-ir", str(existing_prog)]

    p_rhs_fail = subprocess.run(
        [
            str(binary),
            "--emit-core-ir",
            str(existing_core),
            *extra_preserve,
            "--equiv-rhs",
            str(broken_rhs),
            str(lhs_src),
        ],
        capture_output=True,
        text=True,
    )
    assert p_rhs_fail.returncode != 0
    assert json.loads(existing_core.read_text(encoding="utf-8")) == {
        "sentinel": "keep_core_ir"
    }
    if binary.stem == "nsxc":
        assert existing_sv.read_text(encoding="utf-8") == "// sentinel_sv\n"
    else:
        assert json.loads(existing_prog.read_text(encoding="utf-8")) == {
            "sentinel": "keep_prog_ir"
        }

    neq_rhs = work / "r3_neq_rhs.nsx"
    neq_rhs.write_text(
        "declare R3Neq { input x; output y; }\nmodule R3Neq { y = ~x; }\n",
        encoding="utf-8",
    )
    emitted_on_neq = work / "r3_emitted_on_neq.json"
    emitted_on_neq.write_text('{"sentinel":"old"}\n', encoding="utf-8")
    p_neq_emit = subprocess.run(
        [
            str(binary),
            "--emit-core-ir",
            str(emitted_on_neq),
            "--equiv-rhs",
            str(neq_rhs),
            str(lhs_src),
        ],
        capture_output=True,
        text=True,
    )
    assert p_neq_emit.returncode != 0
    emitted_ir = json.loads(emitted_on_neq.read_text(encoding="utf-8"))
    assert emitted_ir.get("module") == "R3ProtA"

    # 3. Preprocessing (-E) combined with '--diagnostics-json -' and discard device '/dev/null'
    pp_dir = work / "r3_pp_cwd"
    pp_dir.mkdir(parents=True, exist_ok=True)
    pp_ok_src = pp_dir / "pp_ok.nsx"
    pp_ok_src.write_text(
        "#define VAL_ONE 1'b1\n"
        "declare PpOk { output y; }\n"
        "module PpOk { y = VAL_ONE; }\n",
        encoding="utf-8",
    )
    p_pp_ok = subprocess.run(
        [str(binary), "-E", "--diagnostics-json", "-", str(pp_ok_src)],
        capture_output=True,
        text=True,
        cwd=pp_dir,
    )
    assert p_pp_ok.returncode == 0, p_pp_ok.stderr
    assert "1'b1" in p_pp_ok.stdout
    if binary.stem == "nsxc":
        dash_file = pp_dir / "-"
        assert dash_file.is_file()
        assert json.loads(dash_file.read_text(encoding="utf-8")) == []
    else:
        assert not (pp_dir / "-").exists()
        pp_err_src = pp_dir / "pp_err.nsx"
        pp_err_src.write_text('#include "nonexistent_r3_header.nsx"\n', encoding="utf-8")
        p_pp_err = subprocess.run(
            [str(binary), "-E", "--diagnostics-json", "-", str(pp_err_src)],
            capture_output=True,
            text=True,
            cwd=pp_dir,
        )
        assert p_pp_err.returncode != 0
        pp_diags = json.loads(p_pp_err.stdout)
        assert isinstance(pp_diags, list) and len(pp_diags) >= 1

    if os.name != "nt" and Path("/dev/null").exists():
        p_null = subprocess.run(
            [
                str(binary),
                "--emit-core-ir",
                "/dev/null",
                "--equiv-json",
                "/dev/null",
                "--equiv-rhs",
                str(rhs_src),
                str(lhs_src),
            ],
            capture_output=True,
            text=True,
        )
        assert p_null.returncode == 0, p_null.stderr

    # 4. Sampled-clock mode in equivalence VCD preserves solver witness m_clock=0
    clk_lhs = work / "r3_clk_lhs.nsx"
    clk_rhs = work / "r3_clk_rhs.nsx"
    clk_lhs.write_text(
        "declare R3ClkLhs { output q; }\nmodule R3ClkLhs { q = m_clock; }\n",
        encoding="utf-8",
    )
    clk_rhs.write_text(
        "declare R3ClkRhs { output q; }\nmodule R3ClkRhs { q = 1'b1; }\n",
        encoding="utf-8",
    )
    p_clk_vcd, rep_clk, _, clk_vcd = invoke_equiv(
        binary, [clk_lhs], [clk_rhs], work, "r3_sampled_clk", bound=2, wave_ext=".vcd"
    )
    assert p_clk_vcd.returncode != 0 and rep_clk["status"] == "NOT_EQUIVALENT"
    clk_sigs = {s["name"]: s for s in rep_clk["signals"]}
    assert clk_sigs["m_clock"]["values_bin"] == ["0"]
    assert clk_vcd is not None and clk_vcd.is_file()
    cv_vars, cv_tl = parse_scoped_vcd(clk_vcd.read_text(encoding="utf-8"))
    assert vcd_value_at(cv_tl, cv_vars["miter.m_clock"][2], 0) == "0"
    assert vcd_value_at(cv_tl, cv_vars["miter.m_clock"][2], 5) == "0"
    assert vcd_value_at(cv_tl, cv_vars["miter.lhs.q"][2], 0) == "0"
    assert vcd_value_at(cv_tl, cv_vars["miter.rhs.q"][2], 0) == "1"

    # 5. Tri-state driven mask preserved through dynamic BitSelect
    bsel_lhs = work / "r3_tri_bsel_lhs.nsx"
    bsel_rhs = work / "r3_tri_bsel_rhs.nsx"
    bsel_bad = work / "r3_tri_bsel_bad.nsx"
    bsel_lhs.write_text(
        """\
declare TriBselLhs {
    input sel, idx[2];
    output obs;
    inout bus, pick_bus;
}
module TriBselLhs {
    bus = (2'bz0)[sel];
    pick_bus = (4'b1z0z)[idx];
    obs = bus ^ pick_bus;
}
""",
        encoding="utf-8",
    )
    bsel_rhs.write_text(
        """\
declare TriBselRhs {
    input sel, idx[2];
    output obs;
    inout bus, pick_bus;
}
module TriBselRhs {
    bus = if (sel) 1'bz else 1'b0;
    alt {
        idx == 2'd0: pick_bus = 1'bz;
        idx == 2'd1: pick_bus = 1'b0;
        idx == 2'd2: pick_bus = 1'bz;
        else: pick_bus = 1'b1;
    }
    obs = pick_bus ^ bus;
}
""",
        encoding="utf-8",
    )
    bsel_bad.write_text(
        """\
declare TriBselBad {
    input sel, idx[2];
    output obs;
    inout bus, pick_bus;
}
module TriBselBad {
    bus = (2'b10)[sel];
    pick_bus = (4'b1z0z)[idx];
    obs = bus ^ pick_bus;
}
""",
        encoding="utf-8",
    )
    p_bs_ok, rep_bs_ok, _, _ = invoke_equiv(
        binary, [bsel_lhs], [bsel_rhs], work, "r3_tri_bsel_ok", bound=2, prove=True
    )
    assert p_bs_ok.returncode == 0, p_bs_ok.stderr
    assert rep_bs_ok["status"] == "PROVED"

    p_bs_bad, rep_bs_bad, _, _ = invoke_equiv(
        binary, [bsel_bad], [bsel_rhs], work, "r3_tri_bsel_bad", bound=2
    )
    assert p_bs_bad.returncode != 0 and rep_bs_bad["status"] == "NOT_EQUIVALENT"

    # 6. Deep memory (> 4096 words) post-edge read at newly formed post-edge address
    deep_io_lhs = work / "r3_deep_io_lhs.nsx"
    deep_io_rhs = work / "r3_deep_io_rhs.nsx"
    deep_io_lhs.write_text(
        """\
declare DeepIoLhs {
    output post_word[8];
    inout probe[8];
}
module DeepIoLhs {
    mem m[8192][8];
    reg step = 1'b0;
    reg ptr[13] = 13'd0;
    if (!step) {
        step := 1'b1;
    } else {
        ptr := 13'd5000;
        if (m[13'd5000] == 8'hA5) probe = 8'h3C;
    }
    post_word = if (ptr == 13'd5000) m[ptr] else 8'h00;
}
""",
        encoding="utf-8",
    )
    deep_io_rhs.write_text(
        """\
declare DeepIoRhs {
    output post_word[8];
    inout probe[8];
}
module DeepIoRhs {
    post_word = 8'h00;
}
""",
        encoding="utf-8",
    )
    p_dio, rep_dio, _, dio_vcd = invoke_equiv(
        binary,
        [deep_io_lhs],
        [deep_io_rhs],
        work,
        "r3_deep_mem_io",
        bound=3,
        wave_ext=".vcd",
    )
    assert p_dio.returncode != 0 and rep_dio["violation_cycle"] == 1
    dio_flat = {s["name"]: s for s in rep_dio["signals"]}
    assert dio_flat["lhs.post_word"]["post_edge_bin"] == "10100101"
    assert dio_vcd is not None and dio_vcd.is_file()
    dio_vars, dio_tl = parse_scoped_vcd(dio_vcd.read_text(encoding="utf-8"))
    assert vcd_value_at(dio_tl, dio_vars["miter.lhs.post_word"][2], 20) == "10100101"

    deep_new_lhs = work / "r3_deep_new_addr_lhs.nsx"
    deep_new_rhs = work / "r3_deep_new_addr_rhs.nsx"
    deep_new_lhs.write_text(
        """\
declare DeepNewAddrLhs {
    output y[8], post_word[8], post_word_inv[8];
}
module DeepNewAddrLhs {
    mem m[8192][8];
    reg step = 1'b0;
    reg ptr[13] = 13'd2500;
    reg held[8] = 8'h00;
    if (!step) {
        held := m[13'd0];
        step := 1'b1;
    } else {
        ptr := ptr + 13'd2500;
    }
    y = held;
    post_word = if (ptr >= 13'd4096) m[ptr] else 8'h00;
    post_word_inv = if (ptr >= 13'd4096) (~m[ptr]) else 8'hFF;
}
""",
        encoding="utf-8",
    )
    deep_new_rhs.write_text(
        """\
declare DeepNewAddrRhs {
    output y[8], post_word[8], post_word_inv[8];
}
module DeepNewAddrRhs {
    y = 8'h00;
    post_word = 8'h00;
    post_word_inv = 8'hFF;
}
""",
        encoding="utf-8",
    )
    p_dn, rep_dn, _, dn_vcd = invoke_equiv(
        binary,
        [deep_new_lhs],
        [deep_new_rhs],
        work,
        "r3_deep_mem_new_addr",
        bound=3,
        wave_ext=".vcd",
    )
    assert p_dn.returncode != 0 and rep_dn["violation_cycle"] == 1
    dn_flat = {s["name"]: s for s in rep_dn["signals"]}
    assert dn_flat["lhs.ptr"]["post_edge_bin"] == "1001110001000"
    pw_post = dn_flat["lhs.post_word"]["post_edge_bin"]
    pwi_post = dn_flat["lhs.post_word_inv"]["post_edge_bin"]
    assert len(pw_post) == 8 and all(ch in ("0", "1") for ch in pw_post)
    assert "".join("1" if ch == "0" else "0" for ch in pw_post) == pwi_post
    assert dn_vcd is not None and dn_vcd.is_file()
    dn_vars, dn_tl = parse_scoped_vcd(dn_vcd.read_text(encoding="utf-8"))
    assert vcd_value_at(dn_tl, dn_vars["miter.lhs.post_word"][2], 20) == pw_post
    assert vcd_value_at(dn_tl, dn_vars["miter.lhs.post_word_inv"][2], 20) == pwi_post


def check_round4_headers_nul_discard_and_index(binary: Path, work: Path) -> None:
    # 1. Protect #include'd header files on both LHS and RHS (including -I and -E)
    inc_dir = work / "r4_inc_dir"
    inc_dir.mkdir(parents=True, exist_ok=True)
    lhs_hdr = work / "r4_lhs_hdr.nsx"
    rhs_hdr = work / "r4_rhs_hdr.nsx"
    sub_hdr = inc_dir / "r4_sub_hdr.nsx"
    lhs_hdr_text = "#define R4_LHS_EXPR (x ^ 1'b1)\n"
    rhs_hdr_text = '#include "r4_sub_hdr.nsx"\n#define R4_RHS_EXPR (R4_SUB_EXPR)\n'
    sub_hdr_text = "#define R4_SUB_EXPR (~x)\n"
    lhs_hdr.write_text(lhs_hdr_text, encoding="utf-8")
    rhs_hdr.write_text(rhs_hdr_text, encoding="utf-8")
    sub_hdr.write_text(sub_hdr_text, encoding="utf-8")

    lhs_inc_main = work / "r4_lhs_inc_main.nsx"
    rhs_inc_main = work / "r4_rhs_inc_main.nsx"
    rhs_inc_broken = work / "r4_rhs_inc_broken.nsx"
    lhs_inc_main.write_text(
        '#include "r4_lhs_hdr.nsx"\n'
        "declare R4IncA { input x; output y; }\n"
        "module R4IncA { y = R4_LHS_EXPR; }\n",
        encoding="utf-8",
    )
    rhs_inc_main.write_text(
        '#include "r4_rhs_hdr.nsx"\n'
        "declare R4IncB { input x; output y; }\n"
        "module R4IncB { y = R4_RHS_EXPR; }\n",
        encoding="utf-8",
    )
    rhs_inc_broken.write_text(
        '#include "r4_rhs_hdr.nsx"\n'
        "declare R4IncBroken { input x; output y;\n",
        encoding="utf-8",
    )

    # Baseline sanity check: comparison with -I succeeds when outputs don't alias headers
    p_inc_ok, rep_inc_ok, _, _ = invoke_equiv(
        binary,
        [lhs_inc_main],
        [rhs_inc_main],
        work,
        "r4_inc_baseline",
        bound=2,
        extra_flags=["-I", str(inc_dir)],
    )
    assert p_inc_ok.returncode == 0, p_inc_ok.stderr
    assert rep_inc_ok["status"] == "EQUIVALENT"

    hdr_reject_cases = [
        [
            "-I",
            str(inc_dir),
            "--equiv-json",
            str(rhs_hdr),
            "--equiv-rhs",
            str(rhs_inc_main),
            str(lhs_inc_main),
        ],
        [
            "-I",
            str(inc_dir),
            "--equiv-json",
            str(sub_hdr),
            "--equiv-rhs",
            str(rhs_inc_main),
            str(lhs_inc_main),
        ],
        [
            "-I",
            str(inc_dir),
            "--equiv-json",
            str(lhs_hdr),
            "--equiv-rhs",
            str(rhs_inc_main),
            str(lhs_inc_main),
        ],
        [
            "-I",
            str(inc_dir),
            "--emit-core-ir",
            str(rhs_hdr),
            "--equiv-rhs",
            str(rhs_inc_main),
            str(lhs_inc_main),
        ],
        [
            "-I",
            str(inc_dir),
            "--diagnostics-json",
            str(rhs_hdr),
            "--equiv-rhs",
            str(rhs_inc_broken),
            str(lhs_inc_main),
        ],
        ["-E", "--output", str(lhs_hdr), str(lhs_inc_main)],
    ]
    for bad_hdr_argv in hdr_reject_cases:
        p_hdr = subprocess.run(
            [str(binary), *bad_hdr_argv],
            capture_output=True,
            text=True,
        )
        assert p_hdr.returncode != 0, f"Expected header protection for {bad_hdr_argv}"
        assert lhs_hdr.read_text(encoding="utf-8") == lhs_hdr_text
        assert rhs_hdr.read_text(encoding="utf-8") == rhs_hdr_text
        assert sub_hdr.read_text(encoding="utf-8") == sub_hdr_text

    # 2. POSIX NUL filename collision & NUL -> lhs.nsx source protection,
    #    plus preserving caller-managed discard.vcd -> /dev/null symlinks.
    r4_lhs = work / "r4_plain_lhs.nsx"
    r4_rhs = work / "r4_plain_rhs.nsx"
    r4_neq_rhs = work / "r4_plain_neq_rhs.nsx"
    r4_lhs_text = "declare R4PlainA { input x; output y; }\nmodule R4PlainA { y = x; }\n"
    r4_rhs_text = "declare R4PlainB { input x; output y; }\nmodule R4PlainB { y = !!x; }\n"
    r4_lhs.write_text(r4_lhs_text, encoding="utf-8")
    r4_rhs.write_text(r4_rhs_text, encoding="utf-8")
    r4_neq_rhs.write_text(
        "declare R4PlainNeq { input x; output y; }\nmodule R4PlainNeq { y = ~x; }\n",
        encoding="utf-8",
    )

    if os.name != "nt":
        nul_dup_dir = work / "r4_posix_nul_dup"
        nul_dup_dir.mkdir(parents=True, exist_ok=True)
        nul_file = nul_dup_dir / "NUL"
        nul_file.write_text('{"sentinel":"posix_nul"}\n', encoding="utf-8")
        p_nul_dup = subprocess.run(
            [
                str(binary),
                "--emit-core-ir",
                "NUL",
                "--equiv-json",
                "NUL",
                "--equiv-rhs",
                str(r4_rhs),
                str(r4_lhs),
            ],
            capture_output=True,
            text=True,
            cwd=nul_dup_dir,
        )
        assert p_nul_dup.returncode != 0
        assert json.loads(nul_file.read_text(encoding="utf-8")) == {
            "sentinel": "posix_nul"
        }

        nul_link_dir = work / "r4_posix_nul_link"
        nul_link_dir.mkdir(parents=True, exist_ok=True)
        nul_src_link = nul_link_dir / "NUL"
        os.symlink(r4_lhs, nul_src_link)
        p_nul_src = subprocess.run(
            [
                str(binary),
                "--equiv-json",
                str(nul_src_link),
                "--equiv-rhs",
                str(r4_rhs),
                str(r4_lhs),
            ],
            capture_output=True,
            text=True,
        )
        assert p_nul_src.returncode != 0
        assert r4_lhs.read_text(encoding="utf-8") == r4_lhs_text

        if Path("/dev/null").exists():
            discard_vcd = work / "r4_discard_wave.vcd"
            os.symlink("/dev/null", discard_vcd)
            p_disc_pass = subprocess.run(
                [
                    str(binary),
                    "--equiv-rhs",
                    str(r4_rhs),
                    "--wave",
                    str(discard_vcd),
                    str(r4_lhs),
                ],
                capture_output=True,
                text=True,
            )
            assert p_disc_pass.returncode == 0, p_disc_pass.stderr
            assert discard_vcd.is_symlink()
            assert os.readlink(discard_vcd) == "/dev/null"

            # Subsequent divergent run still writes through /dev/null link without creating a real file
            p_disc_fail = subprocess.run(
                [
                    str(binary),
                    "--equiv-rhs",
                    str(r4_neq_rhs),
                    "--wave",
                    str(discard_vcd),
                    str(r4_lhs),
                ],
                capture_output=True,
                text=True,
            )
            assert p_disc_fail.returncode != 0
            assert discard_vcd.is_symlink()
            assert os.readlink(discard_vcd) == "/dev/null"

            # Safety verification also preserves the discard link on a passing run
            p_disc_ver = subprocess.run(
                [
                    str(binary),
                    "--verify",
                    "--wave",
                    str(discard_vcd),
                    str(r4_lhs),
                ],
                capture_output=True,
                text=True,
            )
            assert p_disc_ver.returncode == 0, p_disc_ver.stderr
            assert discard_vcd.is_symlink()
            assert os.readlink(discard_vcd) == "/dev/null"

    # 3. nsxc --equiv-rhs + --emit-semantic-index preserves recovered index on LHS error,
    #    while still preserving existing index on RHS error when LHS succeeds.
    if binary.stem == "nsxc":
        broken_lhs = work / "r4_broken_lhs_idx.nsx"
        broken_lhs.write_text(
            "declare R4BrokenIdx { input a[4]; output y[4]; }\n"
            "module R4BrokenIdx {\n"
            "    wire w[4];\n"
            "    w = a;\n"
            "    y = missing_ident;\n"
            "}\n",
            encoding="utf-8",
        )
        recovered_idx = work / "r4_recovered_idx.json"
        p_lhs_idx = subprocess.run(
            [
                str(binary),
                "--equiv-rhs",
                str(r4_rhs),
                "--emit-semantic-index",
                str(recovered_idx),
                str(broken_lhs),
            ],
            capture_output=True,
            text=True,
        )
        assert p_lhs_idx.returncode != 0
        assert recovered_idx.is_file()
        idx_data = json.loads(recovered_idx.read_text(encoding="utf-8"))
        sym_names = {s.get("name") for s in idx_data.get("symbols", [])}
        assert "R4BrokenIdx" in sym_names and "w" in sym_names

        broken_rhs_idx = work / "r4_broken_rhs_idx.nsx"
        broken_rhs_idx.write_text(
            "declare R4BrokenRhs { input x; output y;\n", encoding="utf-8"
        )
        keep_idx = work / "r4_keep_idx_on_rhs_err.json"
        keep_idx.write_text('{"sentinel":"keep_idx"}\n', encoding="utf-8")
        p_rhs_idx = subprocess.run(
            [
                str(binary),
                "--equiv-rhs",
                str(broken_rhs_idx),
                "--emit-semantic-index",
                str(keep_idx),
                str(r4_lhs),
            ],
            capture_output=True,
            text=True,
        )
        assert p_rhs_idx.returncode != 0
        assert json.loads(keep_idx.read_text(encoding="utf-8")) == {
            "sentinel": "keep_idx"
        }

    # 4. Standalone -E allows shared OnSuccessOnly (--output) and OnErrorOnly (--diagnostics-json) file
    pp_ok_in = work / "r4_pp_same_ok.nsx"
    pp_ok_in.write_text(
        "#define R4_PP_VAL 4'hA\n"
        "declare R4Pp { output y[4]; }\n"
        "module R4Pp { y = R4_PP_VAL; }\n",
        encoding="utf-8",
    )
    pp_err_in = work / "r4_pp_same_err.nsx"
    pp_err_in.write_text('#include "r4_nonexistent_pp.nsx"\n', encoding="utf-8")
    same_pp_out = work / "r4_pp_shared_dest.txt"
    if binary.stem != "nsxc":
        p_same_ok = subprocess.run(
            [
                str(binary),
                "-E",
                "--output",
                str(same_pp_out),
                "--diagnostics-json",
                str(same_pp_out),
                str(pp_ok_in),
            ],
            capture_output=True,
            text=True,
        )
        assert p_same_ok.returncode == 0, p_same_ok.stderr
        assert "4'hA" in same_pp_out.read_text(encoding="utf-8")

        p_same_err = subprocess.run(
            [
                str(binary),
                "-E",
                "--output",
                str(same_pp_out),
                "--diagnostics-json",
                str(same_pp_out),
                str(pp_err_in),
            ],
            capture_output=True,
            text=True,
        )
        assert p_same_err.returncode != 0
        err_diags = json.loads(same_pp_out.read_text(encoding="utf-8"))
        assert isinstance(err_diags, list) and any(
            d.get("code") == "E1011" for d in err_diags
        )
    else:
        p_nsxc_same = subprocess.run(
            [
                str(binary),
                "-E",
                "--output",
                str(same_pp_out),
                "--diagnostics-json",
                str(same_pp_out),
                str(pp_ok_in),
            ],
            capture_output=True,
            text=True,
        )
        assert p_nsxc_same.returncode != 0

    # 5. Deep-memory (>4096) dependent pointer chain > 16 hops converges for post-edge witness
    chain_lines = [
        "declare R4DeepChainLhs {",
        "    output y[8], post_chain[13], post_chain_inv[13];",
        "}",
        "module R4DeepChainLhs {",
        "    mem m[8192][13];",
        "    reg step = 1'b0;",
        "    reg seed[13] = 13'd0;",
        "    reg held[8] = 8'h00;",
    ]
    for hop in range(20):
        chain_lines.append(f"    wire p{hop}[13];")
    chain_lines += [
        "    if (!step) {",
        "        held := 8'h5A;",
        "        step := 1'b1;",
        "    } else {",
        "        seed := 13'd5000;",
        "    }",
        "    p0 = m[seed];",
    ]
    for hop in range(1, 20):
        chain_lines.append(f"    p{hop} = m[p{hop - 1}];")
    chain_lines += [
        "    y = held;",
        "    post_chain = if (seed == 13'd5000) p19 else 13'd0;",
        "    post_chain_inv = if (seed == 13'd5000) (~p19) else 13'h1FFF;",
        "}",
    ]
    chain_lhs = work / "r4_deep_chain20_lhs.nsx"
    chain_rhs = work / "r4_deep_chain20_rhs.nsx"
    chain_lhs.write_text("\n".join(chain_lines) + "\n", encoding="utf-8")
    chain_rhs.write_text(
        "declare R4DeepChainRhs {\n"
        "    output y[8], post_chain[13], post_chain_inv[13];\n"
        "}\n"
        "module R4DeepChainRhs {\n"
        "    y = 8'h00;\n"
        "    post_chain = 13'd0;\n"
        "    post_chain_inv = 13'h1FFF;\n"
        "}\n",
        encoding="utf-8",
    )
    p_ch20, rep_ch20, _, _ = invoke_equiv(
        binary, [chain_lhs], [chain_rhs], work, "r4_deep_chain20", bound=3
    )
    assert p_ch20.returncode != 0 and rep_ch20["violation_cycle"] == 1
    ch20_flat = {s["name"]: s for s in rep_ch20["signals"]}
    assert "post_edge_bin" in ch20_flat["lhs.post_chain"]
    pc_bits = ch20_flat["lhs.post_chain"]["post_edge_bin"]
    pci_bits = ch20_flat["lhs.post_chain_inv"]["post_edge_bin"]
    assert len(pc_bits) == 13 and all(c in ("0", "1") for c in pc_bits)
    assert "".join("1" if c == "0" else "0" for c in pc_bits) == pci_bits


def check_round5_lhs_err_rhs_headers_modes_and_pp(binary: Path, work: Path) -> None:
    # 1. Protect RHS-only #include'd headers on an LHS syntax/semantic/0-module error
    r5_inc_dir = work / "r5_inc_dir"
    r5_inc_dir.mkdir(parents=True, exist_ok=True)
    rhs_only_hdr = work / "r5_rhs_only_hdr.nsx"
    rhs_nested_hdr = r5_inc_dir / "r5_rhs_nested_hdr.nsx"
    rhs_only_text = '#include "r5_rhs_nested_hdr.nsx"\n#define R5_RHS_VAL (R5_NESTED_VAL)\n'
    rhs_nested_text = "#define R5_NESTED_VAL (a ^ 4'h5)\n"
    rhs_only_hdr.write_text(rhs_only_text, encoding="utf-8")
    rhs_nested_hdr.write_text(rhs_nested_text, encoding="utf-8")

    rhs_with_hdr = work / "r5_rhs_with_hdr.nsx"
    rhs_with_hdr.write_text(
        '#include "r5_rhs_only_hdr.nsx"\n'
        "declare R5RhsMod { input a[4]; output y[4]; }\n"
        "module R5RhsMod { y = R5_RHS_VAL; }\n",
        encoding="utf-8",
    )
    rhs_broken_with_hdr = work / "r5_rhs_broken_with_hdr.nsx"
    rhs_broken_with_hdr.write_text(
        '#include "r5_rhs_only_hdr.nsx"\n'
        "declare R5RhsBroken { input a[4]; output y[4]; }\n"
        "module R5RhsBroken { y = rhs_unknown_symbol; }\n",
        encoding="utf-8",
    )

    lhs_sema_err = work / "r5_lhs_sema_err.nsx"
    lhs_sema_err.write_text(
        "declare R5LhsSema { input a[4]; output y[4]; }\n"
        "module R5LhsSema {\n"
        "    wire keep_sym[4];\n"
        "    keep_sym = a;\n"
        "    y = lhs_unknown_symbol;\n"
        "}\n",
        encoding="utf-8",
    )
    lhs_syn_err = work / "r5_lhs_syn_err.nsx"
    lhs_syn_err.write_text(
        "declare R5LhsSyn { input a[4]; output y[4];\n",
        encoding="utf-8",
    )
    lhs_empty = work / "r5_lhs_empty.nsx"
    lhs_empty.write_text("// empty source unit\n", encoding="utf-8")

    safe_diag = work / "r5_safe_diag.json"
    lhs_err_reject_cases = [
        [
            "-I",
            str(r5_inc_dir),
            "--equiv-rhs",
            str(rhs_with_hdr),
            "--diagnostics-json",
            str(rhs_only_hdr),
            str(lhs_sema_err),
        ],
        [
            "-I",
            str(r5_inc_dir),
            "--equiv-rhs",
            str(rhs_with_hdr),
            "--diagnostics-json",
            str(rhs_nested_hdr),
            str(lhs_syn_err),
        ],
        [
            "-I",
            str(r5_inc_dir),
            "--equiv-rhs",
            str(rhs_with_hdr),
            "--diagnostics-json",
            str(rhs_only_hdr),
            str(lhs_empty),
        ],
    ]
    if binary.stem == "nsxc":
        lhs_err_reject_cases.extend(
            [
                [
                    "-I",
                    str(r5_inc_dir),
                    "--equiv-rhs",
                    str(rhs_with_hdr),
                    "--emit-semantic-index",
                    str(rhs_only_hdr),
                    "--diagnostics-json",
                    str(safe_diag),
                    str(lhs_sema_err),
                ],
                [
                    "-I",
                    str(r5_inc_dir),
                    "--equiv-rhs",
                    str(rhs_with_hdr),
                    "--emit-semantic-index",
                    str(rhs_nested_hdr),
                    str(lhs_syn_err),
                ],
            ]
        )

    for bad_case in lhs_err_reject_cases:
        proc_bad = subprocess.run(
            [str(binary), *bad_case],
            capture_output=True,
            text=True,
        )
        assert proc_bad.returncode != 0, f"Expected RHS header protection: {bad_case}"
        assert rhs_only_hdr.read_text(encoding="utf-8") == rhs_only_text
        assert rhs_nested_hdr.read_text(encoding="utf-8") == rhs_nested_text

    # Non-colliding LHS error still emits clean LHS-only diagnostics (and recovered index in nsxc)
    clean_lhs_diag = work / "r5_lhs_only_diag.json"
    clean_lhs_idx = work / "r5_lhs_recovered_idx.json"
    non_collide_argv = [
        str(binary),
        "-I",
        str(r5_inc_dir),
        "--equiv-rhs",
        str(rhs_broken_with_hdr),
        "--diagnostics-json",
        str(clean_lhs_diag),
    ]
    if binary.stem == "nsxc":
        non_collide_argv.extend(["--emit-semantic-index", str(clean_lhs_idx)])
    non_collide_argv.append(str(lhs_sema_err))
    proc_nc = subprocess.run(non_collide_argv, capture_output=True, text=True)
    assert proc_nc.returncode != 0
    nc_diags = json.loads(clean_lhs_diag.read_text(encoding="utf-8"))
    assert any("lhs_unknown_symbol" in d.get("reason", "") for d in nc_diags)
    assert not any("rhs_unknown_symbol" in d.get("reason", "") for d in nc_diags)
    if binary.stem == "nsxc":
        nc_idx = json.loads(clean_lhs_idx.read_text(encoding="utf-8"))
        nc_syms = {s.get("name") for s in nc_idx.get("symbols", [])}
        assert "R5LhsSema" in nc_syms and "keep_sym" in nc_syms

    # 2. Reject incompatible -E and --format combinations with equivalence/verification options
    valid_lhs = work / "r5_valid_lhs.nsx"
    valid_rhs = work / "r5_valid_rhs.nsx"
    valid_lhs.write_text(
        "declare R5ValidA { input a[4]; output y[4]; }\n"
        "module R5ValidA { y = a ^ 4'h5; }\n",
        encoding="utf-8",
    )
    valid_rhs.write_text(
        "declare R5ValidB { input a[4]; output y[4]; }\n"
        "module R5ValidB { y = a; }\n",
        encoding="utf-8",
    )
    existing_eq_rep = work / "r5_keep_equiv_report.json"
    existing_eq_rep.write_text('{"sentinel":"keep_equiv"}\n', encoding="utf-8")

    incompatible_modes = [
        ["-E", "--equiv-rhs", str(valid_rhs), str(valid_lhs)],
        ["-E", "--lec-rhs", str(valid_rhs), str(valid_lhs)],
        ["-E", "--equiv-json", str(existing_eq_rep), str(valid_lhs)],
        [
            "-E",
            "--equiv-rhs",
            str(valid_rhs),
            "--equiv-json",
            str(existing_eq_rep),
            str(valid_lhs),
        ],
        ["-E", "--verify", str(valid_lhs)],
    ]
    if binary.stem != "nsxc":
        incompatible_modes.extend(
            [
                ["--format", "--equiv-rhs", str(valid_rhs), str(valid_lhs)],
                ["--format", "--equiv-json", str(existing_eq_rep), str(valid_lhs)],
                [
                    "--format",
                    "--equiv-rhs",
                    str(valid_rhs),
                    "--equiv-json",
                    str(existing_eq_rep),
                    str(valid_lhs),
                ],
                ["--format", "-E", str(valid_lhs)],
                ["--format", "--verify", str(valid_lhs)],
            ]
        )

    for bad_mode in incompatible_modes:
        proc_mode = subprocess.run(
            [str(binary), *bad_mode],
            capture_output=True,
            text=True,
        )
        assert proc_mode.returncode != 0, f"Expected mode rejection: {bad_mode}"
        assert json.loads(existing_eq_rep.read_text(encoding="utf-8")) == {
            "sentinel": "keep_equiv"
        }

    # 3. Standalone -E validates ONLY the selected writer against input files & headers
    if binary.stem != "nsxc":
        pp_hdr = work / "r5_pp_hdr.nsx"
        pp_hdr_text = "#define R5_PP_CONST 4'hC\n"
        pp_hdr.write_text(pp_hdr_text, encoding="utf-8")

        pp_good = work / "r5_pp_good.nsx"
        pp_good_text = (
            '#include "r5_pp_hdr.nsx"\n'
            "declare R5PpGood { output y[4]; }\n"
            "module R5PpGood { y = R5_PP_CONST; }\n"
        )
        pp_good.write_text(pp_good_text, encoding="utf-8")

        # Success path: unused --diagnostics-json aliasing input or header does not block -E
        p_ok_stdout = subprocess.run(
            [str(binary), "-E", "--diagnostics-json", str(pp_good), str(pp_good)],
            capture_output=True,
            text=True,
        )
        assert p_ok_stdout.returncode == 0, p_ok_stdout.stderr
        assert "4'hC" in p_ok_stdout.stdout
        assert pp_good.read_text(encoding="utf-8") == pp_good_text

        pp_out_bundle = work / "r5_pp_bundle.txt"
        p_ok_file = subprocess.run(
            [
                str(binary),
                "-E",
                "--output",
                str(pp_out_bundle),
                "--diagnostics-json",
                str(pp_hdr),
                str(pp_good),
            ],
            capture_output=True,
            text=True,
        )
        assert p_ok_file.returncode == 0, p_ok_file.stderr
        assert "4'hC" in pp_out_bundle.read_text(encoding="utf-8")
        assert pp_hdr.read_text(encoding="utf-8") == pp_hdr_text

        # Error path: unused --output aliasing input or header does not block --diagnostics-json
        pp_fail = work / "r5_pp_fail.nsx"
        pp_fail_text = (
            '#include "r5_pp_hdr.nsx"\n'
            '#include "r5_pp_missing_header.nsx"\n'
        )
        pp_fail.write_text(pp_fail_text, encoding="utf-8")
        pp_err_diag1 = work / "r5_pp_err_diag1.json"
        p_fail_in = subprocess.run(
            [
                str(binary),
                "-E",
                "--output",
                str(pp_fail),
                "--diagnostics-json",
                str(pp_err_diag1),
                str(pp_fail),
            ],
            capture_output=True,
            text=True,
        )
        assert p_fail_in.returncode != 0
        assert pp_fail.read_text(encoding="utf-8") == pp_fail_text
        d1 = json.loads(pp_err_diag1.read_text(encoding="utf-8"))
        assert any(item.get("code") == "E1011" for item in d1)

        pp_err_diag2 = work / "r5_pp_err_diag2.json"
        p_fail_hdr = subprocess.run(
            [
                str(binary),
                "-E",
                "--output",
                str(pp_hdr),
                "--diagnostics-json",
                str(pp_err_diag2),
                str(pp_fail),
            ],
            capture_output=True,
            text=True,
        )
        assert p_fail_hdr.returncode != 0
        assert pp_hdr.read_text(encoding="utf-8") == pp_hdr_text
        d2 = json.loads(pp_err_diag2.read_text(encoding="utf-8"))
        assert any(item.get("code") == "E1011" for item in d2)

        # Selected writer aliasing header on error path IS still rejected without modifying header
        p_fail_collide = subprocess.run(
            [
                str(binary),
                "-E",
                "--diagnostics-json",
                str(pp_hdr),
                str(pp_fail),
            ],
            capture_output=True,
            text=True,
        )
        assert p_fail_collide.returncode != 0
        assert pp_hdr.read_text(encoding="utf-8") == pp_hdr_text

    # 4. Multiple symlinks to /dev/null do not collide as regular output files on POSIX
    if os.name != "nt" and Path("/dev/null").exists():
        null_ir = work / "r5_null_ir.json"
        null_eq = work / "r5_null_eq.json"
        os.symlink("/dev/null", null_ir)
        os.symlink("/dev/null", null_eq)
        p_null_links = subprocess.run(
            [
                str(binary),
                "--emit-core-ir",
                str(null_ir),
                "--equiv-json",
                str(null_eq),
                "--diagnostics-json",
                "/dev/null",
                "--equiv-rhs",
                str(valid_lhs),
                str(valid_lhs),
            ],
            capture_output=True,
            text=True,
        )
        assert p_null_links.returncode == 0, p_null_links.stderr
        assert null_ir.is_symlink() and null_eq.is_symlink()


def check_unreset_regs_and_sdp_bram_equivalence(binary: Path, work: Path) -> None:
    # 1. Equivalent designs with intentionally unreset BRAM output register `reg rdata_r[16];`
    #    and uninitialized `mem ram[16][16];` must pass BOTH BMC and `--prove` k-induction,
    #    plus test Edition 1.1 `{ ... }` concatenation initializers in `nsx lec`.
    bram_lhs = work / "bram_unreset_lhs.nsx"
    bram_rhs = work / "bram_unreset_rhs.nsx"
    bram_lhs.write_text(
        """\
declare SdpPipeLhs {
    input we, waddr[4], wdata[16], raddr[4];
    output dout[16];
}
module SdpPipeLhs {
    mem ram[16][16];
    reg rdata_r[16];
    bit<16> reg mask_r = { 8'hAA, 8'h55 };
    if (we) {
        ram[waddr] := wdata;
    }
    rdata_r := ram[raddr];
    dout = rdata_r ^ mask_r;
}
""",
        encoding="utf-8",
    )
    bram_rhs.write_text(
        """\
const func make_mask(bit<8> hi, bit<8> lo) : bit<16> {
    bit<16> variable cat_val = { hi, lo };
    return cat_val;
}
declare SdpPipeRhs {
    input we, waddr[4], wdata[16], raddr[4];
    output dout[16];
}
module SdpPipeRhs {
    mem ram[16][16];
    reg rdata_r[16];
    bit<16> reg mask_r = make_mask(8'hAA, 8'h55);
    wire rd_word[16];
    if (we) {
        ram[waddr] := wdata;
    }
    rd_word = ram[raddr];
    rdata_r := rd_word;
    dout = rdata_r ^ mask_r;
}
""",
        encoding="utf-8",
    )
    p_bmc, rep_bmc, diags_bmc, _ = invoke_equiv(
        binary,
        [bram_lhs],
        [bram_rhs],
        work,
        "bram_unreset_bmc",
        bound=6,
        prove=False,
        extra_flags=["--edition", "1.1"],
    )
    assert p_bmc.returncode == 0 and rep_bmc["status"] == "EQUIVALENT", (
        f"expected EQUIVALENT for unreset BRAM output reg, got {rep_bmc}: {p_bmc.stderr}"
    )
    assert diags_bmc == []

    p_prv, rep_prv, diags_prv, _ = invoke_equiv(
        binary,
        [bram_lhs],
        [bram_rhs],
        work,
        "bram_unreset_prove",
        bound=6,
        prove=True,
        extra_flags=["--edition", "1.1"],
    )
    assert p_prv.returncode == 0 and rep_prv["status"] == "PROVED", (
        f"expected PROVED for unreset BRAM output reg, got {rep_prv}: {p_prv.stderr}"
    )
    assert diags_prv == []

    # 2. Mismatched reset vs unreset register (`reg r[8];` vs `reg r[8] = 8'h00;`)
    #    must still be rejected as NOT_EQUIVALENT at cycle 0 (`V6103`).
    unrst_lhs = work / "unrst_mismatch_lhs.nsx"
    rst_rhs = work / "unrst_mismatch_rhs.nsx"
    unrst_lhs.write_text(
        "declare UnrstLhs { input d[8]; output q[8]; }\n"
        "module UnrstLhs { reg r[8]; r := d; q = r; }\n",
        encoding="utf-8",
    )
    rst_rhs.write_text(
        "declare RstRhs { input d[8]; output q[8]; }\n"
        "module RstRhs { reg r[8] = 8'h00; r := d; q = r; }\n",
        encoding="utf-8",
    )
    p_mis, rep_mis, diags_mis, _ = invoke_equiv(
        binary, [unrst_lhs], [rst_rhs], work, "unrst_vs_rst", bound=3, prove=False
    )
    assert p_mis.returncode != 0 and rep_mis["status"] == "NOT_EQUIVALENT"
    assert rep_mis["violation_cycle"] == 0
    assert any(d["code"] == "V6103" for d in diags_mis)

    # 3. Genuine datapath write bug into shared uninitialized memory must still be caught.
    bram_bug = work / "bram_unreset_bug.nsx"
    bram_bug.write_text(
        """\
declare SdpPipeBug {
    input we, waddr[4], wdata[16], raddr[4];
    output dout[16];
}
module SdpPipeBug {
    mem ram[16][16];
    reg rdata_r[16];
    bit<16> reg mask_r = 16'hAA55;
    if (we) {
        ram[waddr] := wdata ^ 16'h0001;
    }
    rdata_r := ram[raddr];
    dout = rdata_r ^ mask_r;
}
""",
        encoding="utf-8",
    )
    p_bug, rep_bug, diags_bug, _ = invoke_equiv(
        binary,
        [bram_lhs],
        [bram_bug],
        work,
        "bram_unreset_bug_chk",
        bound=4,
        prove=False,
        extra_flags=["--edition", "1.1"],
    )
    assert p_bug.returncode != 0 and rep_bug["status"] == "NOT_EQUIVALENT"
    assert any(d["code"] == "V6103" for d in diags_bug)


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
            check_round3_rhs_safety_clock_tristate_and_deep_mem(binary, sub)
            check_round4_headers_nul_discard_and_index(binary, sub)
            check_round5_lhs_err_rhs_headers_modes_and_pp(binary, sub)
            check_unreset_regs_and_sdp_bram_equivalence(binary, sub)

    print("check_equiv_miter: all CoreIR <-> CoreIR miter equivalence E2E tests passed")


if __name__ == "__main__":
    main()
