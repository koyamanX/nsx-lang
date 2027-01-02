#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""End-to-end binary verification suite for NSXLint (W5001..W5005) and `nsx lint` (#159)."""
from __future__ import annotations

import argparse
import json
import os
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
    edition: str | None = None,
) -> tuple[subprocess.CompletedProcess[str], list[dict]]:
    proj = workdir / name
    (proj / "src").mkdir(parents=True, exist_ok=True)
    ed_line = f'edition = "{edition}"\n' if edition else ""
    opt_line = ""
    if options:
        rendered = ", ".join(f'"{o}"' for o in options)
        opt_line = f"options = [{rendered}]\n"
    (proj / "nsx.toml").write_text(
        f'[package]\nname = "{name}"\n{ed_line}\n[build]\nsources = ["src/main.nsx"]\n{opt_line}',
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

    # Regression checks for:
    # - Parameterized child instance bindings `Child u(W=8)` (ports & func_in args/returns)
    # - 32-bit `integer` truncation (`k = 4294967296` -> `0`)
    # - Zero-iteration `generate(i = 0; i < 0; i++)` not executing `k = 16`
    # - Wide constant sum overflow guard (`2305843009213693951 + ...`) without signed UB
    reg_src = (
        "declare ParamChild {\n"
        "    param_int W = 4;\n"
        "    input a[W], x[W];\n"
        "    output y[W], r[W];\n"
        "    func_in xfer(x) : r;\n"
        "}\n"
        "module ParamChild {\n"
        "    y = a;\n"
        "    func xfer {\n"
        "        return x;\n"
        "    }\n"
        "}\n"
        "declare RegressionsClean {\n"
        "    input wide8[8];\n"
        "    output out8[8], q_trunc32[4], q_gen0[4], q_big; \n"
        "}\n"
        "module RegressionsClean {\n"
        "    ParamChild u_wide(W=8);\n"
        "    integer i, k, z;\n"
        "    u_wide.a = wide8;\n"
        "    out8 = u_wide.y ^ u_wide.xfer(wide8);\n"
        "    z = 4294967296;\n"
        "    q_trunc32 = z;\n"
        "    k = 0;\n"
        "    generate (i = 0; i < 0; i++) {\n"
        "        k = 16;\n"
        "    }\n"
        "    q_gen0 = k;\n"
        "    q_big = ((2305843009213693951 + 2305843009213693951 + "
        "2305843009213693951 + 2305843009213693951 + 2305843009213693951) != 0);\n"
        "}\n"
    )
    reg_proc, reg_diags = run_project_lint(
        nsx, workdir, "w5003_regressions", reg_src, deny_warnings=True
    )
    assert reg_proc.returncode == 0 and reg_diags == [], reg_diags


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

    # Regression: uncalled `func_self jump { goto S1; }` must NOT make S0 escapable or S1 reachable.
    uncalled_fn_src = (
        "declare UncalledFuncFsm {\n"
        "    output done;\n"
        "}\n"
        "module UncalledFuncFsm {\n"
        "    func_self jump();\n"
        "    state_name S0, S1;\n"
        "    func jump {\n"
        "        goto S1;\n"
        "    }\n"
        "    state S0 {\n"
        "        done = 1'b0;\n"
        "    }\n"
        "    state S1 {\n"
        "        done = 1'b1;\n"
        "        goto S0;\n"
        "    }\n"
        "}\n"
    )
    uf_proc, uf_diags = run_project_lint(
        nsx, workdir, "w5004_uncalled_func", uncalled_fn_src, deny_warnings=True
    )
    assert uf_proc.returncode == 1
    uf_reasons = " | ".join(f"{d['code']}:{d['reason']}" for d in uf_diags)
    assert "W5001:unused func_self 'jump'" in uf_reasons, uf_reasons
    assert "W5004:inescapable deadlock FSM state 'S0'" in uf_reasons, uf_reasons
    assert "W5004:unreachable FSM state 'S1'" in uf_reasons, uf_reasons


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
    (app / "src" / "local.nsxh").write_text(
        "declare LocalHelper {\n    input x[8];\n    output y[8];\n}\n"
        "module LocalHelper {\n    y = x;\n}\n",
        encoding="utf-8",
        newline="\n",
    )
    (app / "src" / "main.nsx").write_text(
        '#include "local.nsxh"\n'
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

    # Add an unused wire inside own header `src/local.nsxh` -> must be reported!
    (app / "src" / "local.nsxh").write_text(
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

    # 3. Ancestor path dependency (`path = "../.."`) containing the current package directory
    #    must still preserve W5001 warnings from own-package `#include`d headers.
    anc_root = workdir / "ancestor_ws"
    (anc_root / "src").mkdir(parents=True)
    (anc_root / "nsx.toml").write_text(
        '[package]\nname = "root_pkg"\n[build]\nsources = ["src/root.nsx"]\n',
        encoding="utf-8",
        newline="\n",
    )
    (anc_root / "src" / "root.nsx").write_text(
        "declare RootIp { input a[4]; output y[4]; }\n"
        "module RootIp { wire root_unused; y = a; }\n",
        encoding="utf-8",
        newline="\n",
    )
    sub_app = anc_root / "examples" / "app"
    (sub_app / "src").mkdir(parents=True)
    (sub_app / "nsx.toml").write_text(
        '[package]\nname = "sub_app"\n[build]\nsources = ["src/main.nsx"]\n'
        '[dependencies]\nroot_pkg = { path = "../.." }\n',
        encoding="utf-8",
        newline="\n",
    )
    (sub_app / "src" / "locals.h").write_text(
        "declare SubLocal { input a[4]; output y[4]; }\n"
        "module SubLocal { wire sub_hdr_unused; y = a; }\n",
        encoding="utf-8",
        newline="\n",
    )
    (sub_app / "src" / "main.nsx").write_text(
        '#include "locals.h"\n'
        "declare SubMain { input a[4]; output y[4]; }\n"
        "module SubMain { RootIp r; SubLocal l; r.a = a; l.a = r.y; y = l.y; }\n",
        encoding="utf-8",
        newline="\n",
    )
    anc_json = sub_app / "anc.json"
    r_anc = run_cmd(
        [str(nsx), "lint", "--deny-warnings", "--diagnostics-json", str(anc_json)],
        sub_app,
    )
    assert r_anc.returncode == 1, f"expected own header W5001 in nested app: {r_anc.stderr}"
    anc_diags = json.loads(anc_json.read_text(encoding="utf-8"))
    assert len(anc_diags) == 1 and anc_diags[0]["code"] == "W5001", anc_diags
    assert "sub_hdr_unused" in anc_diags[0]["reason"]

    # 4. Include directory search order parity between `nsx check` and `nsx lint`:
    #    dependency `include/config.h` must take precedence over an unconfigured root `config.h`.
    inc_dep = workdir / "inc_dep"
    (inc_dep / "include").mkdir(parents=True)
    (inc_dep / "src").mkdir(parents=True)
    (inc_dep / "nsx.toml").write_text(
        '[package]\nname = "inc_dep"\n[build]\nsources = ["src/dep.nsx"]\n',
        encoding="utf-8",
        newline="\n",
    )
    (inc_dep / "include" / "config.h").write_text(
        "#define CFG_WIDTH 8\n",
        encoding="utf-8",
        newline="\n",
    )
    (inc_dep / "src" / "dep.nsx").write_text(
        "declare IncDepDummy { input a; output y; }\nmodule IncDepDummy { y = a; }\n",
        encoding="utf-8",
        newline="\n",
    )
    inc_app = workdir / "inc_app"
    (inc_app / "src").mkdir(parents=True)
    (inc_app / "nsx.toml").write_text(
        '[package]\nname = "inc_app"\n[build]\nsources = ["src/main.nsx"]\n'
        '[dependencies]\ninc_dep = { path = "../inc_dep" }\n',
        encoding="utf-8",
        newline="\n",
    )
    # Stray `config.h` in package root (outside `src/` and `include/`) would break width if searched first.
    (inc_app / "config.h").write_text(
        "#define CFG_WIDTH 2\n",
        encoding="utf-8",
        newline="\n",
    )
    (inc_app / "src" / "main.nsx").write_text(
        '#include "config.h"\n'
        "declare IncApp { input x[8]; output y[CFG_WIDTH]; }\n"
        "module IncApp { y = x; }\n",
        encoding="utf-8",
        newline="\n",
    )
    r_inc_lint = run_cmd([str(nsx), "lint", "--deny-warnings"], inc_app)
    assert r_inc_lint.returncode == 0 and r_inc_lint.stderr == "", r_inc_lint.stderr

    # 5. Unreadable existing `#include` header must return exit code 2 (I/O error),
    #    while a missing `#include` continues returning exit code 1 (compile error).
    miss_app = workdir / "missing_inc_app"
    (miss_app / "src").mkdir(parents=True)
    (miss_app / "nsx.toml").write_text(
        '[package]\nname = "missing_inc_app"\n[build]\nsources = ["src/main.nsx"]\n',
        encoding="utf-8",
        newline="\n",
    )
    (miss_app / "src" / "main.nsx").write_text(
        '#include "does_not_exist.h"\n'
        "declare MissInc { input a; output y; }\nmodule MissInc { y = a; }\n",
        encoding="utf-8",
        newline="\n",
    )
    assert run_cmd([str(nsx), "lint"], miss_app).returncode == 1

    if os.name == "posix" and hasattr(os, "geteuid") and os.geteuid() != 0:
        unread_hdr = miss_app / "src" / "does_not_exist.h"
        unread_hdr.write_text("// unreadable\n", encoding="utf-8", newline="\n")
        unread_hdr.chmod(0o000)
        try:
            r_unread = run_cmd([str(nsx), "lint"], miss_app)
            assert r_unread.returncode == 2, (
                f"expected exit 2 on unreadable include, got {r_unread.returncode}: {r_unread.stderr}"
            )
        finally:
            unread_hdr.chmod(0o644)


def verify_w5003_generic_const_if_specializations(nsx: Path, workdir: Path) -> None:
    # Multi-specialization generic module with `const if` (e.g. SdpBram<16, ..., BYPASS=1>
    # alongside SdpBram<64, ..., BYPASS=0>) and inlined `const func` helper wires at the
    # same source location must not leak widths across specializations via SemanticIndex.
    clean_src = (
        "const func eval_lane_hit(bit<5> dx, bit<5> dy) : bit<2> {\n"
        "    bit<2> variable hit = 2'b00;\n"
        "    if (dx < 5'd8 && dy < 5'd8) {\n"
        "        hit = 2'b01;\n"
        "    } else if (dx < 5'd16) {\n"
        "        hit = 2'b10;\n"
        "    }\n"
        "    return hit;\n"
        "}\n"
        "declare GenSdpBram<const DATA_W = 16, const DEPTH = 16, const BYPASS = 1> {\n"
        "    input we, waddr[_clog2(DEPTH)], wdata[DATA_W], raddr[_clog2(DEPTH)];\n"
        "    output rdata[DATA_W];\n"
        "}\n"
        "module GenSdpBram<const DATA_W = 16, const DEPTH = 16, const BYPASS = 1> {\n"
        "    mem ram[DEPTH][DATA_W];\n"
        "    reg raddr_r[_clog2(DEPTH)] = 0;\n"
        "    if (we) { ram[waddr] := wdata; }\n"
        "    raddr_r := raddr;\n"
        "    const if (BYPASS != 0) {\n"
        "        reg byp_v = 0;\n"
        "        reg byp_d[DATA_W] = 0;\n"
        "        byp_v := we && (waddr == raddr);\n"
        "        byp_d := wdata;\n"
        "        rdata = if (byp_v) byp_d else ram[raddr_r];\n"
        "    } else {\n"
        "        rdata = ram[raddr_r];\n"
        "    }\n"
        "}\n"
        "declare GenSpecTop {\n"
        "    input we, a4[4], d16[16], d64[64], dx[5], dy[5];\n"
        "    output q16[16], q64[64], hit_o[2];\n"
        "}\n"
        "module GenSpecTop {\n"
        "    GenSdpBram<16, 16, 1> u_narrow;\n"
        "    GenSdpBram<64, 16, 0> u_wide;\n"
        "    u_narrow.we = we;\n"
        "    u_narrow.waddr = a4;\n"
        "    u_narrow.wdata = d16;\n"
        "    u_narrow.raddr = a4;\n"
        "    u_wide.we = we;\n"
        "    u_wide.waddr = a4;\n"
        "    u_wide.wdata = d64;\n"
        "    u_wide.raddr = a4;\n"
        "    q16 = u_narrow.rdata;\n"
        "    q64 = u_wide.rdata;\n"
        "    hit_o = eval_lane_hit(dx, dy);\n"
        "}\n"
    )
    ok_proc, ok_diags = run_project_lint(
        nsx,
        workdir,
        "w5003_gen_const_if_clean",
        clean_src,
        deny_warnings=True,
        edition="1.1",
    )
    assert ok_proc.returncode == 0 and ok_diags == [], (
        f"unexpected lint warnings on clean generic const-if specializations: {ok_diags}\n{ok_proc.stderr}"
    )

    # Genuine truncation inside a taken `const if (1)` branch must still emit W5003,
    # whereas an untaken `const if (0)` branch must not emit W5003.
    mixed_src = (
        "declare ConstIfTrunc<const TAKE_BAD = 0> {\n"
        "    input x[16];\n"
        "    output y[8];\n"
        "}\n"
        "module ConstIfTrunc<const TAKE_BAD = 0> {\n"
        "    const if (TAKE_BAD != 0) {\n"
        "        y = x;\n"
        "    } else {\n"
        "        y = x[7:0];\n"
        "    }\n"
        "}\n"
        "declare ConstIfTruncTop { input x[16]; output y0[8], y1[8]; }\n"
        "module ConstIfTruncTop {\n"
        "    ConstIfTrunc<0> u_ok;\n"
        "    ConstIfTrunc<1> u_bad;\n"
        "    u_ok.x = x;\n"
        "    u_bad.x = x;\n"
        "    y0 = u_ok.y;\n"
        "    y1 = u_bad.y;\n"
        "}\n"
    )
    bad_proc, bad_diags = run_project_lint(
        nsx,
        workdir,
        "w5003_gen_const_if_taken",
        mixed_src,
        deny_warnings=True,
        edition="1.1",
    )
    assert bad_proc.returncode == 1
    assert len(bad_diags) == 1 and bad_diags[0]["code"] == "W5003", bad_diags


def verify_alt_any_else_and_multiply_widening_regressions(nsx: Path, workdir: Path) -> None:
    # 1. Clean alt/any with else: branches reading signals, driving wires/regs, and transitioning FSM
    clean_else_src = (
        "declare ElseClean {\n"
        "    input c0, c1, x[8], y[8];\n"
        "    output out_alt[8], out_any[8], st_done;\n"
        "}\n"
        "module ElseClean {\n"
        "    wire only_in_alt_else[8], only_in_any_else[8];\n"
        "    reg acc_r[8] = 8'd0;\n"
        "    state_name IDLE, WORK, FINISH;\n"
        "    first_state IDLE;\n"
        "    only_in_alt_else = x ^ 8'h5A;\n"
        "    only_in_any_else = y ^ 8'hA5;\n"
        "    alt {\n"
        "        c0: out_alt = x;\n"
        "        else: out_alt = only_in_alt_else;\n"
        "    }\n"
        "    any {\n"
        "        c1: out_any = y;\n"
        "        else: out_any = only_in_any_else + acc_r;\n"
        "    }\n"
        "    state IDLE {\n"
        "        st_done = 1'b0;\n"
        "        alt {\n"
        "            c0: goto IDLE;\n"
        "            else: {\n"
        "                acc_r := x;\n"
        "                goto WORK;\n"
        "            }\n"
        "        }\n"
        "    }\n"
        "    state WORK {\n"
        "        st_done = 1'b0;\n"
        "        any {\n"
        "            c1: goto IDLE;\n"
        "            else: goto FINISH;\n"
        "        }\n"
        "    }\n"
        "    state FINISH {\n"
        "        st_done = 1'b1;\n"
        "        goto IDLE;\n"
        "    }\n"
        "}\n"
    )
    proc_clean, diags_clean = run_project_lint(
        nsx, workdir, "alt_any_else_clean", clean_else_src, deny_warnings=True
    )
    assert proc_clean.returncode == 0 and diags_clean == [], (proc_clean.stderr, diags_clean)

    # 2. Genuine W5003 truncation and W5005 combinational cycle inside alt else: must be caught
    buggy_else_src = (
        "declare CombBox interface {\n"
        "    input a[8];\n"
        "    output y[8];\n"
        "}\n"
        "declare ElseBuggy {\n"
        "    input sel, wide_in[16];\n"
        "    output narrow_out[8], cyc_out[8];\n"
        "}\n"
        "module ElseBuggy {\n"
        "    CombBox b1, b2;\n"
        "    wire mid[8];\n"
        "    b1.a = b2.y;\n"
        "    mid = b1.y;\n"
        "    alt {\n"
        "        sel: {\n"
        "            narrow_out = 8'd0;\n"
        "            b2.a = 8'd0;\n"
        "        }\n"
        "        else: {\n"
        "            narrow_out = wide_in;\n"
        "            b2.a = mid;\n"
        "        }\n"
        "    }\n"
        "    cyc_out = mid;\n"
        "}\n"
    )
    _, diags_else_bug = run_project_lint(nsx, workdir, "alt_else_bugs", buggy_else_src)
    else_codes = {d["code"] for d in diags_else_bug}
    assert "W5003" in else_codes and "W5005" in else_codes, diags_else_bug

    # 3. Pre-widened unsigned multiply/MAC and explicit truncating cast are clean;
    #    lossy widening cast 26'(a8 * b16) and overflowing pre-widened product warn W5003.
    clean_mul_src = (
        "declare MulClean {\n"
        "    input w0[8], w1[8], z0[16], z1[16];\n"
        "    output interp[26], low16[16];\n"
        "}\n"
        "module MulClean {\n"
        "    interp = (26'(w0) * 26'(z0)) + (26'(w1) * 26'(z1));\n"
        "    low16 = 16'(w0 * z0);\n"
        "}\n"
    )
    proc_mul_ok, diags_mul_ok = run_project_lint(
        nsx, workdir, "mul_prewidened_clean", clean_mul_src, deny_warnings=True
    )
    assert proc_mul_ok.returncode == 0 and diags_mul_ok == [], (
        proc_mul_ok.stderr,
        diags_mul_ok,
    )

    lossy_mul_src = (
        "declare MulLossy {\n"
        "    input a8[8], b16[16];\n"
        "    output bad_cast[26], bad_narrow[16], bad_cat[41];\n"
        "}\n"
        "module MulLossy {\n"
        "    bad_cast = 26'(a8 * b16);\n"
        "    bad_narrow = 24'(a8) * 24'(b16);\n"
        "    bad_cat = { 1'b0, 20'(a8) * 20'(b16) };\n"
        "}\n"
    )
    _, diags_mul_bad = run_project_lint(nsx, workdir, "mul_widening_lossy", lossy_mul_src)
    w5003_reasons = [d["reason"] for d in diags_mul_bad if d["code"] == "W5003"]
    assert len(w5003_reasons) == 3, diags_mul_bad
    assert any(
        "widening cast (26 bits) evaluates operand in 16-bit self-determined context" in r
        for r in w5003_reasons
    ), w5003_reasons
    assert any("24 bits to 16 bits" in r for r in w5003_reasons), w5003_reasons
    assert any(
        "24 bits to 20 bits inside concatenation" in r for r in w5003_reasons
    ), w5003_reasons


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    repo_root = Path(__file__).resolve().parents[2]
    ap.add_argument("--nsx", type=Path, default=repo_root / "build" / "nsx")
    ap.add_argument("--standalone", type=Path, default=None)
    args = ap.parse_args()
    nsx_bin = args.nsx.resolve()
    standalone_bin = args.standalone.resolve() if args.standalone is not None else None

    with tempfile.TemporaryDirectory(prefix="nsx_lint_e2e_") as td:
        workdir = Path(td)
        verify_w5001_unused_symbols(nsx_bin, workdir)
        verify_w5002_undriven_and_never_written(nsx_bin, workdir)
        verify_w5003_truncation_and_sign_mixing(nsx_bin, workdir)
        verify_w5003_generic_const_if_specializations(nsx_bin, workdir)
        verify_w5004_fsm_unreachable_and_deadlock(nsx_bin, workdir)
        verify_w5005_intra_module_comb_cycles(nsx_bin, standalone_bin, workdir)
        verify_nsx_new_and_vendored_dep_isolation(nsx_bin, workdir)
        verify_alt_any_else_and_multiply_widening_regressions(nsx_bin, workdir)

    print("nsx_lint_e2e: all W5001..W5005 and CLI checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
