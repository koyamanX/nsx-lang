#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""End-to-end binary tests for CoreIR <-> CoreIR miter equivalence checking (#167)."""
import argparse
import json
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

    p_io_bad, rep_io_bad, _, _ = invoke_equiv(
        binary, [io_lhs], [io_rhs_bad], work, "io_bad", bound=2
    )
    assert p_io_bad.returncode != 0
    assert rep_io_bad["status"] == "NOT_EQUIVALENT"
    assert any(d["name"] == "bus" for d in rep_io_bad["diverged_outputs"])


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


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--standalone", type=Path, required=True)
    parser.add_argument("--nsxc", type=Path, default=None)
    args = parser.parse_args()

    assert args.standalone.is_file(), f"Missing standalone binary: {args.standalone}"
    binaries = [args.standalone]
    if args.nsxc is not None:
        assert args.nsxc.is_file(), f"Missing nsxc binary: {args.nsxc}"
        binaries.append(args.nsxc)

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

    print("check_equiv_miter: all CoreIR <-> CoreIR miter equivalence E2E tests passed")


if __name__ == "__main__":
    main()
