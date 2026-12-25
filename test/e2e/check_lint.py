#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""End-to-end binary verification suite for NSXLint (W5001..W5005) and `nsx lint` (#159)."""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import subprocess
import sys
import tempfile

DIAG_KEYS = {
    "schema_version",
    "severity",
    "code",
    "stage",
    "req_id",
    "file",
    "line",
    "column",
    "end_line",
    "end_column",
    "reason",
    "fixits",
}


def run_cmd(argv: list[str], cwd: Path) -> subprocess.CompletedProcess[str]:
    return subprocess.run(argv, cwd=cwd, capture_output=True, text=True)


def run_project_lint(
    nsx: Path,
    workdir: Path,
    name: str,
    source: str,
    *,
    deny_warnings: bool = False,
    options: list[str] | None = None,
) -> tuple[subprocess.CompletedProcess[str], list[dict]]:
    proj = workdir / name
    (proj / "src").mkdir(parents=True, exist_ok=True)
    opt_line = ""
    if options:
        rendered = ", ".join(f'"{o}"' for o in options)
        opt_line = f"options = [{rendered}]\n"
    (proj / "nsx.toml").write_text(
        f'[package]\nname = "{name}"\n\n[build]\nsources = ["src/main.nsx"]\n{opt_line}',
        encoding="utf-8",
        newline="\n",
    )
    (proj / "src" / "main.nsx").write_text(source, encoding="utf-8", newline="\n")
    diag_json = proj / "diag.json"
    cmd = [str(nsx), "lint", "--diagnostics-json", str(diag_json)]
    if deny_warnings:
        cmd.append("--deny-warnings")
    proc = run_cmd(cmd, proj)
    assert diag_json.is_file(), f"missing diagnostics JSON for {name}: {proc.stderr}"
    payload = json.loads(diag_json.read_text(encoding="utf-8"))
    assert isinstance(payload, list), payload
    for item in payload:
        assert DIAG_KEYS <= item.keys(), item
        assert item["schema_version"] == "1.0", item
        assert item["line"] >= 1 and item["column"] >= 1, item
        assert item["end_line"] >= item["line"], item
        if item["end_line"] == item["line"]:
            assert item["end_column"] > item["column"], f"expected half-open span: {item}"
    return proc, payload


def verify_w5001_unused_symbols(nsx: Path, workdir: Path) -> None:
    # Positive: unused wire, reg, mem, func_self (even with body), proc_name (even with body), state_name
    pos_src = (
        "declare UnusedMod {\n"
        "    input unused_ext_in[8], go;\n"
        "    output y[8];\n"
        "    inout unused_ext_io[8];\n"
        "    func_in unused_ext_fin();\n"
        "    func_out unused_ext_fout();\n"
        "}\n"
        "module UnusedMod {\n"
        "    wire dead_w[8];\n"
        "    wire written_only_w[8];\n"
        "    reg dead_r[8] = 8'd0;\n"
        "    mem dead_m[4][8];\n"
        "    func_self dead_fn();\n"
        "    proc_name dead_pr();\n"
        "    state_name IDLE, RUN, DEAD_ST;\n"
        "    written_only_w = 8'hAA;\n"
        "    func dead_fn {\n"
        "    }\n"
        "    proc dead_pr {\n"
        "        finish();\n"
        "    }\n"
        "    state IDLE {\n"
        "        if (go) goto RUN;\n"
        "    }\n"
        "    state RUN {\n"
        "        goto IDLE;\n"
        "    }\n"
        "    y = 8'h01;\n"
        "}\n"
    )
    proc, diags = run_project_lint(nsx, workdir, "w5001_pos", pos_src, deny_warnings=True)
    assert proc.returncode == 1
    codes = [d["code"] for d in diags]
    assert codes == ["W5001"] * 7, f"expected 7 W5001 warnings without W5002/W5004 noise, got {diags}"
    reasons = " | ".join(d["reason"] for d in diags)
    for expected in (
        "unused wire 'dead_w'",
        "unused wire 'written_only_w'",
        "unused reg 'dead_r'",
        "unused mem 'dead_m'",
        "unused func_self 'dead_fn'",
        "unused proc_name 'dead_pr'",
        "unused state_name 'DEAD_ST'",
    ):
        assert expected in reasons, f"missing '{expected}' in {reasons}"
    # External boundary ports (input/inout/func_in/func_out) must never trigger W5001.
    for boundary in ("unused_ext_in", "unused_ext_io", "unused_ext_fin", "unused_ext_fout", "IDLE", "RUN"):
        assert boundary not in reasons, f"boundary/active symbol '{boundary}' falsely flagged: {reasons}"
    # Check exact half-open identifier span on `wire dead_w[8];` (line 9, col 10..16)
    dead_w_diag = next(d for d in diags if "'dead_w'" in d["reason"])
    assert (dead_w_diag["line"], dead_w_diag["column"], dead_w_diag["end_line"], dead_w_diag["end_column"]) == (
        9,
        10,
        9,
        16,
    ), dead_w_diag

    # Negative: all 6 symbol kinds properly used (including func_self return wire & proc formal reg)
    neg_src = (
        "declare UsedMod {\n"
        "    input din[8], idx[2], go;\n"
        "    output dout[8];\n"
        "}\n"
        "module UsedMod {\n"
        "    wire arg_w[8], ret_w[8];\n"
        "    reg acc_r[8] = 8'd0;\n"
        "    mem lut_m[4][8] = { 8'd1, 8'd2, 8'd3, 8'd4 };\n"
        "    func_self compute(arg_w) : ret_w;\n"
        "    proc_name worker(acc_r);\n"
        "    state_name S_IDLE, S_BUSY;\n"
        "    func compute {\n"
        "        return arg_w ^ lut_m[idx];\n"
        "    }\n"
        "    proc worker {\n"
        "        finish();\n"
        "    }\n"
        "    state S_IDLE {\n"
        "        if (go) {\n"
        "            worker(compute(din));\n"
        "            goto S_BUSY;\n"
        "        }\n"
        "    }\n"
        "    state S_BUSY {\n"
        "        goto S_IDLE;\n"
        "    }\n"
        "    dout = acc_r;\n"
        "}\n"
    )
    ok_proc, ok_diags = run_project_lint(nsx, workdir, "w5001_neg", neg_src, deny_warnings=True)
    assert ok_proc.returncode == 0 and ok_diags == [], f"unexpected warnings on clean UsedMod: {ok_diags}"


def verify_w5002_undriven_and_never_written(nsx: Path, workdir: Path) -> None:
    # Positive: undriven wire (that is read), undriven output, and never-written reg (even with reset init)
    pos_src = (
        "declare UndrivenMod {\n"
        "    input a[4];\n"
        "    output driven_out[4], open_out[4];\n"
        "}\n"
        "module UndrivenMod {\n"
        "    wire floating_w[4];\n"
        "    reg frozen_r[4] = 4'd9;\n"
        "    driven_out = a ^ floating_w ^ frozen_r;\n"
        "}\n"
    )
    proc, diags = run_project_lint(nsx, workdir, "w5002_pos", pos_src, deny_warnings=True)
    assert proc.returncode == 1
    assert [d["code"] for d in diags] == ["W5002", "W5002", "W5002"], diags
    reasons = " | ".join(d["reason"] for d in diags)
    assert "undriven output 'open_out'" in reasons
    assert "undriven wire 'floating_w'" in reasons
    assert "register 'frozen_r' is never written via ':='" in reasons

    # Negative: reg updated via ++, wire driven, output driven via func_in return, unbound external declare ignored
    neg_src = (
        "declare UnboundExt {\n"
        "    input x[4];\n"
        "    output y[4];\n"
        "}\n"
        "declare DrivenMod {\n"
        "    input x[4];\n"
        "    output y[4], cnt_out[4];\n"
        "    func_in step(x) : y;\n"
        "}\n"
        "module DrivenMod {\n"
        "    reg cnt[4] = 0;\n"
        "    wire tap[4];\n"
        "    cnt++;\n"
        "    tap = cnt;\n"
        "    cnt_out = tap;\n"
        "    func step {\n"
        "        return x + 4'd1;\n"
        "    }\n"
        "}\n"
    )
    ok_proc, ok_diags = run_project_lint(nsx, workdir, "w5002_neg", neg_src, deny_warnings=True)
    assert ok_proc.returncode == 0 and ok_diags == [], ok_diags


def verify_w5003_truncation_and_sign_mixing(nsx: Path, workdir: Path) -> None:
    # Positive:
    # 1. Wide 8-bit signal assigned to 4-bit wire without cast/slice
    # 2. Oversized integer constant 300 assigned to 8-bit reg
    # 3. Signed 8#(s) mixed with unsigned u in addition
    # 4. Signed 8#(s) compared with unsigned literal in '<'
    # 5. Negative signed integer -1 assigned to unsigned output without cast
    pos_src = (
        "declare WidthSignMod {\n"
        "    input wide[8], s[4], u[8];\n"
        "    output out_trunc[4], out_mix[8], out_cmp, out_neg[8], out_reg[8];\n"
        "}\n"
        "module WidthSignMod {\n"
        "    reg r[8] = 300;\n"
        "    r := wide;\n"
        "    out_trunc = wide;\n"
        "    out_mix = 8#(s) + u;\n"
        "    out_cmp = (8#(s) < 8'd5);\n"
        "    out_neg = -1;\n"
        "    out_reg = r;\n"
        "}\n"
    )
    proc, diags = run_project_lint(nsx, workdir, "w5003_pos", pos_src, deny_warnings=True)
    assert proc.returncode == 1
    assert all(d["code"] == "W5003" for d in diags), diags
    assert len(diags) == 5, f"expected 5 W5003 warnings, got {diags}"

    # Negative: explicit casts 4'(wide), explicit slice wide[3:0], clean counter cnt := cnt + 4'd1,
    # standalone sign-extension extended = 8#(s), and signed+signed addition 8#(s) + 8#(s2)
    neg_src = (
        "declare CleanWidthMod {\n"
        "    input wide[8], s1[4], s2[4], sel;\n"
        "    output lo_cast[4], lo_slice[4], ext_out[8], sum_signed[8], cnt_out[4];\n"
        "}\n"
        "module CleanWidthMod {\n"
        "    reg cnt[4] = 4'd0;\n"
        "    cnt := cnt + 4'd1;\n"
        "    lo_cast = 4'(wide);\n"
        "    lo_slice = wide[3:0];\n"
        "    ext_out = if (sel) 8#(s1) else 8#(s2);\n"
        "    sum_signed = 8#(s1) + 8#(s2);\n"
        "    cnt_out = cnt;\n"
        "}\n"
    )
    ok_proc, ok_diags = run_project_lint(nsx, workdir, "w5003_neg", neg_src, deny_warnings=True)
    assert ok_proc.returncode == 0 and ok_diags == [], ok_diags


def verify_w5004_fsm_unreachable_and_deadlock(nsx: Path, workdir: Path) -> None:
    # Positive: ORPHAN_A <-> ORPHAN_B disconnected island (unreachable), and TRAP self-loop (deadlock)
    pos_src = (
        "declare BadFsmMod {\n"
        "    input go;\n"
        "    output st_out[2];\n"
        "}\n"
        "module BadFsmMod {\n"
        "    state_name START, TRAP, ORPHAN_A, ORPHAN_B;\n"
        "    first_state START;\n"
        "    state START {\n"
        "        st_out = 2'd0;\n"
        "        if (go) goto TRAP;\n"
        "    }\n"
        "    state TRAP {\n"
        "        st_out = 2'd1;\n"
        "        goto TRAP;\n"
        "    }\n"
        "    state ORPHAN_A {\n"
        "        st_out = 2'd2;\n"
        "        goto ORPHAN_B;\n"
        "    }\n"
        "    state ORPHAN_B {\n"
        "        st_out = 2'd3;\n"
        "        goto ORPHAN_A;\n"
        "    }\n"
        "}\n"
    )
    proc, diags = run_project_lint(nsx, workdir, "w5004_pos", pos_src, deny_warnings=True)
    assert proc.returncode == 1
    assert [d["code"] for d in diags] == ["W5004", "W5004", "W5004"], diags
    reasons = " | ".join(d["reason"] for d in diags)
    assert "inescapable deadlock FSM state 'TRAP'" in reasons
    assert "unreachable FSM state 'ORPHAN_A'" in reasons
    assert "unreachable FSM state 'ORPHAN_B'" in reasons

    # Negative: transition via func_self helper + simulation FSM ending with _finish()
    neg_src = (
        "declare SimFsm simulation {\n"
        "    output done;\n"
        "}\n"
        "module SimFsm {\n"
        "    func_self advance();\n"
        "    state_name S0, S1;\n"
        "    func advance {\n"
        "        goto S1;\n"
        "    }\n"
        "    state S0 {\n"
        "        done = 1'b0;\n"
        "        advance();\n"
        "    }\n"
        "    state S1 {\n"
        "        done = 1'b1;\n"
        "        _finish();\n"
        "    }\n"
        "}\n"
    )
    ok_proc, ok_diags = run_project_lint(
        nsx,
        workdir,
        "w5004_neg",
        neg_src,
        deny_warnings=True,
        options=["--target", "sim"],
    )
    assert ok_proc.returncode == 0 and ok_diags == [], ok_diags


def verify_w5005_intra_module_comb_cycles(
    nsx: Path,
    standalone: Path | None,
    workdir: Path,
) -> None:
    # Positive 1: Cross-coupled unclocked combinational `interface` instances inside a module
    pos_src = (
        "declare CombBox interface {\n"
        "    input a[8];\n"
        "    output y[8];\n"
        "}\n"
        "declare CycleTop {\n"
        "    input din[8];\n"
        "    output dout[8];\n"
        "}\n"
        "module CycleTop {\n"
        "    CombBox b1, b2;\n"
        "    wire mid[8];\n"
        "    b1.a = b2.y ^ din;\n"
        "    mid = b1.y;\n"
        "    b2.a = mid;\n"
        "    dout = mid;\n"
        "}\n"
    )
    proc, diags = run_project_lint(nsx, workdir, "w5005_pos", pos_src, deny_warnings=True)
    assert proc.returncode == 1
    assert len(diags) == 1 and diags[0]["code"] == "W5005", diags
    assert diags[0]["stage"] == "lint" and diags[0]["severity"] == "warning"
    assert "CycleTop" in diags[0]["reason"] and "mid" in diags[0]["reason"], diags[0]

    if standalone is not None and standalone.is_file():
        st_json = workdir / "standalone_w5005.json"
        st_src = workdir / "w5005_pos" / "src" / "main.nsx"
        st_allow = run_cmd(
            [str(standalone), "--lint", "--diagnostics-json", str(st_json), str(st_src)],
            workdir,
        )
        assert st_allow.returncode == 0, st_allow.stderr
        st_diags = json.loads(st_json.read_text(encoding="utf-8"))
        assert len(st_diags) == 1 and st_diags[0]["code"] == "W5005", st_diags
        st_deny = run_cmd([str(standalone), "--lint", "--deny-warnings", str(st_src)], workdir)
        assert st_deny.returncode == 1 and "warning [W5005]" in st_deny.stderr

    # Negative:
    # 1. Sequential feedback through `reg` (`r := w; w = r + 1;`)
    # 2. External non-interface (implicitly clocked) submodule (`SeqBox u; u.d = u.q + 1;`)
    # 3. External interface submodule WITH explicit `clk` input (`ClkBox c; c.d = c.q ^ din;`)
    # 4. Feed-forward DAG of unclocked `CombBox` (`f1.a = din; f2.a = f1.y;`)
    neg_src = (
        "declare CombBox interface {\n"
        "    input a[8];\n"
        "    output y[8];\n"
        "}\n"
        "declare SeqBox {\n"
        "    input d[8];\n"
        "    output q[8];\n"
        "}\n"
        "declare ClkIfcBox interface {\n"
        "    input clk, d[8];\n"
        "    output q[8];\n"
        "}\n"
        "declare AcyclicTop {\n"
        "    input din[8];\n"
        "    output dout[8];\n"
        "}\n"
        "module AcyclicTop {\n"
        "    CombBox f1, f2;\n"
        "    SeqBox seq_u;\n"
        "    ClkIfcBox clk_u;\n"
        "    reg acc[8] = 8'd0;\n"
        "    wire next_acc[8];\n"
        "    f1.a = din;\n"
        "    f2.a = f1.y;\n"
        "    seq_u.d = seq_u.q + 8'd1;\n"
        "    clk_u.clk = m_clock;\n"
        "    clk_u.d = clk_u.q ^ f2.y;\n"
        "    next_acc = acc + seq_u.q + clk_u.q;\n"
        "    acc := next_acc;\n"
        "    dout = acc;\n"
        "}\n"
    )
    ok_proc, ok_diags = run_project_lint(nsx, workdir, "w5005_neg", neg_src, deny_warnings=True)
    assert ok_proc.returncode == 0 and ok_diags == [], ok_diags


def verify_nsx_new_and_vendored_dep_isolation(nsx: Path, workdir: Path) -> None:
    # 1. `nsx new demo && nsx lint --deny-warnings` must pass with 0 warnings.
    r_new = run_cmd([str(nsx), "new", "demo"], workdir)
    assert r_new.returncode == 0, r_new.stderr
    r_demo = run_cmd([str(nsx), "lint", "--deny-warnings"], workdir / "demo")
    assert r_demo.returncode == 0 and r_demo.stderr == "", r_demo.stderr

    # 2. Vendored dependency inside `app/vendor/subdep` with warnings + pragma warning
    #    must be excluded, while own `#include "inc/local.nsxh"` warning IS reported!
    app = workdir / "vendored_app"
    (app / "src").mkdir(parents=True)
    (app / "inc").mkdir(parents=True)
    vdep = app / "vendor" / "subdep"
    (vdep / "src").mkdir(parents=True)
    (vdep / "nsx.toml").write_text(
        '[package]\nname = "subdep"\n[build]\nsources = ["src/sub.nsx"]\n',
        encoding="utf-8",
        newline="\n",
    )
    (vdep / "src" / "sub.nsx").write_text(
        "#pragma nsx warning noisy vendor pragma\n"
        "declare SubDep { input a[8]; output y[4]; }\n"
        "module SubDep { wire unused_v; y = a; }\n",
        encoding="utf-8",
        newline="\n",
    )
    (app / "nsx.toml").write_text(
        '[package]\nname = "vendored_app"\n[build]\nsources = ["src/main.nsx"]\n'
        '[dependencies]\nsubdep = { path = "vendor/subdep" }\n',
        encoding="utf-8",
        newline="\n",
    )
    (app / "inc" / "local.nsxh").write_text(
        "declare LocalHelper {\n    input x[8];\n    output y[8];\n}\n"
        "module LocalHelper {\n    y = x;\n}\n",
        encoding="utf-8",
        newline="\n",
    )
    (app / "src" / "main.nsx").write_text(
        '#include "inc/local.nsxh"\n'
        "declare MainApp {\n    input x[8];\n    output y[4];\n}\n"
        "module MainApp {\n    LocalHelper h;\n    SubDep s;\n"
        "    h.x = x;\n    s.a = h.y;\n    y = s.y;\n}\n",
        encoding="utf-8",
        newline="\n",
    )
    r_clean = run_cmd([str(nsx), "lint", "--deny-warnings"], app)
    assert r_clean.returncode == 0 and r_clean.stderr == "", (
        f"vendored dependency warnings must be filtered out: {r_clean.stderr}"
    )

    # Add an unused wire inside own header `inc/local.nsxh` -> must be reported!
    (app / "inc" / "local.nsxh").write_text(
        "declare LocalHelper {\n    input x[8];\n    output y[8];\n}\n"
        "module LocalHelper {\n    wire hdr_unused;\n    y = x;\n}\n",
        encoding="utf-8",
        newline="\n",
    )
    hdr_json = app / "hdr.json"
    r_hdr = run_cmd(
        [str(nsx), "lint", "--deny-warnings", "--diagnostics-json", str(hdr_json)],
        app,
    )
    assert r_hdr.returncode == 1
    hdr_diags = json.loads(hdr_json.read_text(encoding="utf-8"))
    assert len(hdr_diags) == 1 and hdr_diags[0]["code"] == "W5001", hdr_diags
    assert "hdr_unused" in hdr_diags[0]["reason"]


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    repo_root = Path(__file__).resolve().parents[2]
    ap.add_argument("--nsx", type=Path, default=repo_root / "build" / "nsx")
    ap.add_argument("--standalone", type=Path, default=None)
    args = ap.parse_args()

    with tempfile.TemporaryDirectory(prefix="nsx_lint_e2e_") as td:
        workdir = Path(td)
        verify_w5001_unused_symbols(args.nsx, workdir)
        verify_w5002_undriven_and_never_written(args.nsx, workdir)
        verify_w5003_truncation_and_sign_mixing(args.nsx, workdir)
        verify_w5004_fsm_unreachable_and_deadlock(args.nsx, workdir)
        verify_w5005_intra_module_comb_cycles(args.nsx, args.standalone, workdir)
        verify_nsx_new_and_vendored_dep_isolation(args.nsx, workdir)

    print("nsx_lint_e2e: all W5001..W5005 and CLI checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
