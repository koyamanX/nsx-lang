#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""E2E binary tests for `nsx test --coverage` and `--coverage-json` (#165)."""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

REPO_ROOT = Path(__file__).resolve().parents[2]


def _run_nsx(
    nsx_bin: Path,
    argv: list[str],
    cwd: Path,
) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [str(nsx_bin), *argv],
        cwd=cwd,
        capture_output=True,
        text=True,
    )


def check_help_flags(nsx_bin: Path, work: Path) -> None:
    res = _run_nsx(nsx_bin, ["--help"], cwd=work)
    assert res.returncode == 0, res.stderr
    assert "--coverage" in res.stdout
    assert "--coverage-json FILE" in res.stdout


def check_partial_fsm_and_alt_branch_coverage(nsx_bin: Path, work: Path) -> None:
    # Scenario 1 & 3: Circuit with unreached FSM state (S_ERR), unfired if/alt branches,
    # memory writes, and external [dependencies] package excluded from root coverage.
    ext_pkg = work / "ext_ip"
    (ext_pkg / "src").mkdir(parents=True)
    (ext_pkg / "nsx.toml").write_text(
        '[package]\nname = "ext_ip"\n[build]\nsources = ["src/codec.nsx"]\n',
        encoding="utf-8",
        newline="\n",
    )
    (ext_pkg / "src" / "codec.nsx").write_text(
        "declare ByteInv { input d[8]; output q[8]; }\n"
        "module ByteInv {\n"
        "    if (d == 8'hAA) q = 8'h55;\n"
        "    else q = ~d;\n"
        "}\n",
        encoding="utf-8",
        newline="\n",
    )

    app = work / "fsm_cov_app"
    (app / "src").mkdir(parents=True)
    (app / "tests").mkdir(parents=True)
    (app / "nsx.toml").write_text(
        '[package]\nname = "fsm_cov_app"\n'
        '[build]\nsources = ["src/pkt_ctrl.nsx"]\ntop = "PktCtrl"\n'
        '[test]\nsources = ["tests/tb_pkt.nsx"]\n'
        '[dependencies]\next_ip = { path = "../ext_ip" }\n',
        encoding="utf-8",
        newline="\n",
    )
    # Line numbers in src/pkt_ctrl.nsx are deterministic (1-indexed):
    #  1: declare PktCtrl { input start, fault; input mode[2]; output out_y[8]; }
    #  2: module PktCtrl {
    #  3:     ByteInv inv_u;
    #  4:     mem log_mem[4][8];
    #  5:     reg data_r[8] = 8'h00;
    #  6:     wire mux_w[8];
    #  7:     state_name IDLE, WORK, S_ERR;
    #  8:     alt {
    #  9:         (mode == 2'd0): mux_w = 8'h11;
    # 10:         (mode == 2'd1): mux_w = 8'h22;
    # 11:         else:           mux_w = 8'hFF;
    # 12:     }
    # 13:     inv_u.d = data_r;
    # 14:     out_y = inv_u.q ^ mux_w;
    # 15:     state IDLE {
    # 16:         if (start) goto WORK;
    # 17:         if (fault) goto S_ERR;
    # 18:     }
    # 19:     state WORK {
    # 20:         data_r := 8'h0F;
    # 21:         log_mem[2'd0] := mux_w;
    # 22:         goto IDLE;
    # 23:     }
    # 24:     state S_ERR {
    # 25:         data_r := 8'hDE;
    # 26:         log_mem[2'd3] := 8'hEE;
    # 27:         goto IDLE;
    # 28:     }
    # 29: }
    (app / "src" / "pkt_ctrl.nsx").write_text(
        "declare PktCtrl { input start, fault; input mode[2]; output out_y[8]; }\n"
        "module PktCtrl {\n"
        "    ByteInv inv_u;\n"
        "    mem log_mem[4][8];\n"
        "    reg data_r[8] = 8'h00;\n"
        "    wire mux_w[8];\n"
        "    state_name IDLE, WORK, S_ERR;\n"
        "    alt {\n"
        "        (mode == 2'd0): mux_w = 8'h11;\n"
        "        (mode == 2'd1): mux_w = 8'h22;\n"
        "        else:           mux_w = 8'hFF;\n"
        "    }\n"
        "    inv_u.d = data_r;\n"
        "    out_y = inv_u.q ^ mux_w;\n"
        "    state IDLE {\n"
        "        if (start) goto WORK;\n"
        "        if (fault) goto S_ERR;\n"
        "    }\n"
        "    state WORK {\n"
        "        data_r := 8'h0F;\n"
        "        log_mem[2'd0] := mux_w;\n"
        "        goto IDLE;\n"
        "    }\n"
        "    state S_ERR {\n"
        "        data_r := 8'hDE;\n"
        "        log_mem[2'd3] := 8'hEE;\n"
        "        goto IDLE;\n"
        "    }\n"
        "}\n",
        encoding="utf-8",
        newline="\n",
    )
    # Testbench exercises mode==2'd0 ONLY, start==1 (IDLE -> WORK -> IDLE), fault==0 (S_ERR unreached).
    # Trackable user guards in src/pkt_ctrl.nsx:
    #   Covered (7): lines 9, 13, 14, 16, 20, 21, 22
    #   Uncovered (6): lines 10, 11 (alt branches), 17 (goto S_ERR), 25, 26, 27 (S_ERR body)
    #   Total guards = 13 -> 7/13 = 53.85%
    #   FSM states: IDLE, WORK visited (2/3 = 66.67%), unvisited = ["S_ERR"]
    #   FSM transitions: IDLE->WORK (hit), IDLE->S_ERR (0), WORK->IDLE (hit), S_ERR->IDLE (0) -> 2/4 = 50.00%
    (app / "tests" / "tb_pkt.nsx").write_text(
        "declare TbNominal simulation { output ok; }\n"
        "module TbNominal {\n"
        "    PktCtrl dut;\n"
        "    reg cyc[3] = 3'd0;\n"
        "    reg tb_never_taken = 1'b0;\n"
        "    dut.start = (cyc == 3'd0);\n"
        "    dut.fault = 1'b0;\n"
        "    dut.mode = 2'd0;\n"
        "    cyc := cyc + 3'd1;\n"
        "    if (cyc == 3'd7) tb_never_taken := 1'b1;\n"
        "    ok = (dut.out_y == 8'hE1);\n"
        "    if (cyc == 3'd3) {\n"
        "        if (dut.out_y == 8'hE1) _finish(); else _stop();\n"
        "    }\n"
        "}\n",
        encoding="utf-8",
        newline="\n",
    )

    cov_json_path = work / "pkt_cov.json"
    res = _run_nsx(
        nsx_bin,
        ["test", "--coverage", "--coverage-json", str(cov_json_path)],
        cwd=app,
    )
    assert res.returncode == 0, res.stderr

    # Verify terminal table output
    assert "Coverage Summary:" in res.stdout
    assert "Guards          : 7/13 (53.85%)" in res.stdout, res.stdout
    assert "Lines           : 7/13 (53.85%)" in res.stdout, res.stdout
    assert "FSM States      : 2/3 (66.67%)" in res.stdout, res.stdout
    assert "FSM Transitions : 2/4 (50.00%)" in res.stdout, res.stdout
    assert "src/pkt_ctrl.nsx" in res.stdout
    assert "codec.nsx" not in res.stdout and "tb_pkt.nsx" not in res.stdout
    assert "uncovered lines: 10, 11, 17, 25, 26, 27" in res.stdout, res.stdout
    assert "unvisited states: S_ERR" in res.stdout, res.stdout

    # Verify --coverage-json schema 1.0
    rep = json.loads(cov_json_path.read_text(encoding="utf-8"))
    assert rep["schema_version"] == "1.0"
    assert rep["summary"]["guards"] == {"covered": 7, "total": 13, "percent": 53.85}
    assert rep["summary"]["lines"] == {"covered": 7, "total": 13, "percent": 53.85}
    assert rep["summary"]["fsm_states"] == {"covered": 2, "total": 3, "percent": 66.67}
    assert rep["summary"]["fsm_transitions"] == {"covered": 2, "total": 4, "percent": 50.0}

    assert len(rep["files"]) == 1
    f0 = rep["files"][0]
    assert f0["file"] == "src/pkt_ctrl.nsx"
    assert f0["covered_lines"] == [9, 13, 14, 16, 20, 21, 22]
    assert f0["uncovered_lines"] == [10, 11, 17, 25, 26, 27]

    assert len(rep["fsms"]) == 1
    fsm0 = rep["fsms"][0]
    assert fsm0["name"] == "PktCtrl"
    assert fsm0["file"] == "src/pkt_ctrl.nsx"
    assert fsm0["visited_states"] == ["IDLE", "WORK"]
    assert fsm0["unvisited_states"] == ["S_ERR"]
    assert [(t["from_state"], t["to_state"], t["hits"] > 0) for t in fsm0["transitions"]] == [
        ("IDLE", "WORK", True),
        ("IDLE", "S_ERR", False),
        ("WORK", "IDLE", True),
        ("S_ERR", "IDLE", False),
    ]

    # Scenario 4: --coverage combined with --json keeps stdout valid JSON and embeds coverage
    cov_only_file = work / "pkt_implicit_cov.json"
    res_j = _run_nsx(
        nsx_bin,
        ["test", "--coverage", "--json", f"--coverage-json={cov_only_file}"],
        cwd=app,
    )
    assert res_j.returncode == 0, res_j.stderr
    stdout_payload = json.loads(res_j.stdout)
    assert stdout_payload["passed"] is True
    assert stdout_payload["coverage"] == rep
    assert json.loads(cov_only_file.read_text(encoding="utf-8")) == rep

    # Implicit collection when only --coverage-json FILE is passed (no terminal table spam)
    cov_quiet = work / "pkt_quiet.json"
    res_q = _run_nsx(nsx_bin, ["test", "--coverage-json", str(cov_quiet)], cwd=app)
    assert res_q.returncode == 0, res_q.stderr
    assert "Coverage Summary:" not in res_q.stdout
    assert json.loads(cov_quiet.read_text(encoding="utf-8")) == rep


def check_parallel_multi_testbench_union(nsx_bin: Path, work: Path) -> None:
    # Scenario 2: Two testbenches (TbPathA, TbPathB) run in parallel (`nsx test -j 2 --coverage`):
    # individual `--filter TbPathA` or `--filter TbPathB` has <100% coverage;
    # combined parallel run unions hits across instances `u_a` and `u_b` to 100%!
    proj = work / "union_proj"
    (proj / "src").mkdir(parents=True)
    (proj / "tests").mkdir(parents=True)
    (proj / "nsx.toml").write_text(
        '[package]\nname = "union_proj"\n'
        '[build]\nsources = ["src/dual_path.nsx"]\ntop = "DualPath"\n'
        '[test]\nsources = ["tests/tb_a.nsx", "tests/tb_b.nsx"]\n',
        encoding="utf-8",
        newline="\n",
    )
    (proj / "src" / "dual_path.nsx").write_text(
        "declare DualPath { input sel_b, go; output res[8]; }\n"
        "module DualPath {\n"
        "    reg r[8] = 8'h00;\n"
        "    state_name IDLE, S_A, S_B;\n"
        "    if (sel_b) res = r + 8'h02;\n"
        "    else       res = r + 8'h01;\n"
        "    state IDLE {\n"
        "        if (go & ~sel_b) goto S_A;\n"
        "        if (go & sel_b)  goto S_B;\n"
        "    }\n"
        "    state S_A {\n"
        "        r := 8'h10;\n"
        "        goto IDLE;\n"
        "    }\n"
        "    state S_B {\n"
        "        r := 8'h20;\n"
        "        goto IDLE;\n"
        "    }\n"
        "}\n",
        encoding="utf-8",
        newline="\n",
    )
    # Note different instance names (`u_a` vs `u_b`) to verify canonical SourceLoc aggregation!
    (proj / "tests" / "tb_a.nsx").write_text(
        "declare TbPathA simulation { output ok; }\n"
        "module TbPathA {\n"
        "    DualPath u_a;\n"
        "    reg c[3] = 3'd0;\n"
        "    u_a.sel_b = 1'b0;\n"
        "    u_a.go = (c == 3'd0);\n"
        "    c := c + 3'd1;\n"
        "    ok = (u_a.res == 8'h11);\n"
        "    if (c == 3'd3) {\n"
        "        if (u_a.res == 8'h11) _finish(); else _stop();\n"
        "    }\n"
        "}\n",
        encoding="utf-8",
        newline="\n",
    )
    (proj / "tests" / "tb_b.nsx").write_text(
        "declare TbPathB simulation { output ok; }\n"
        "module TbPathB {\n"
        "    DualPath u_b;\n"
        "    reg c[3] = 3'd0;\n"
        "    u_b.sel_b = 1'b1;\n"
        "    u_b.go = (c == 3'd0);\n"
        "    c := c + 3'd1;\n"
        "    ok = (u_b.res == 8'h22);\n"
        "    if (c == 3'd3) {\n"
        "        if (u_b.res == 8'h22) _finish(); else _stop();\n"
        "    }\n"
        "}\n",
        encoding="utf-8",
        newline="\n",
    )

    cov_a = work / "only_a.json"
    r_a = _run_nsx(
        nsx_bin,
        ["test", "--filter", "TbPathA", "--coverage-json", str(cov_a)],
        cwd=proj,
    )
    assert r_a.returncode == 0, r_a.stderr
    ja = json.loads(cov_a.read_text(encoding="utf-8"))
    assert ja["summary"]["guards"]["percent"] == 50.0
    assert ja["summary"]["lines"]["percent"] == 50.0
    assert ja["summary"]["fsm_states"]["percent"] == 66.67
    assert ja["summary"]["fsm_transitions"]["percent"] == 50.0
    assert ja["fsms"][0]["unvisited_states"] == ["S_B"]

    cov_all = work / "combined_ab.json"
    r_all = _run_nsx(
        nsx_bin,
        ["test", "-j", "2", "--coverage", "--coverage-json", str(cov_all)],
        cwd=proj,
    )
    assert r_all.returncode == 0, r_all.stderr
    assert "Guards          : 8/8 (100.00%)" in r_all.stdout, r_all.stdout
    assert "Lines           : 8/8 (100.00%)" in r_all.stdout, r_all.stdout
    assert "FSM States      : 3/3 (100.00%)" in r_all.stdout, r_all.stdout
    assert "FSM Transitions : 4/4 (100.00%)" in r_all.stdout, r_all.stdout
    assert "uncovered lines: none" in r_all.stdout
    assert "unvisited states: none" in r_all.stdout

    jall = json.loads(cov_all.read_text(encoding="utf-8"))
    assert jall["summary"]["guards"] == {"covered": 8, "total": 8, "percent": 100.0}
    assert jall["summary"]["lines"] == {"covered": 8, "total": 8, "percent": 100.0}
    assert jall["summary"]["fsm_states"] == {"covered": 3, "total": 3, "percent": 100.0}
    assert jall["summary"]["fsm_transitions"] == {"covered": 4, "total": 4, "percent": 100.0}
    assert jall["files"][0]["uncovered_lines"] == []
    assert jall["fsms"][0]["unvisited_states"] == []


def check_invalid_coverage_json_and_collisions(nsx_bin: Path, work: Path) -> None:
    # Scenario 5: Invalid --coverage-json arguments and input/include/readmem/manifest
    # path collisions exit with code 2 without modifying existing files!
    proj = work / "err_proj"
    (proj / "include").mkdir(parents=True)
    (proj / "src").mkdir(parents=True)
    (proj / "tests").mkdir(parents=True)

    toml_p = proj / "nsx.toml"
    hdr_p = proj / "include" / "cfg.nsxh"
    mem_p = proj / "rom_init.hex"
    src_p = proj / "src" / "dut.nsx"
    tb_p = proj / "tests" / "tb.nsx"

    toml_p.write_text(
        '[package]\nname = "err_proj"\n'
        '[build]\nsources = ["src/dut.nsx"]\n'
        '[test]\nsources = ["tests/tb.nsx"]\n',
        encoding="utf-8",
        newline="\n",
    )
    hdr_p.write_text("#define BIAS_VAL 8'h05\n", encoding="utf-8", newline="\n")
    mem_p.write_text("10\n20\n", encoding="utf-8", newline="\n")
    src_p.write_text(
        '#include "cfg.nsxh"\n'
        "declare RomDut { input idx; output y[8]; }\n"
        "module RomDut {\n"
        "    mem rom[2][8];\n"
        '    _readmemh("rom_init.hex", rom);\n'
        "    y = rom[idx] + BIAS_VAL;\n"
        "}\n",
        encoding="utf-8",
        newline="\n",
    )
    tb_p.write_text(
        "declare TbRom simulation { output ok; }\n"
        "module TbRom {\n"
        "    RomDut u;\n"
        "    reg done = 1'b0;\n"
        "    u.idx = 1'b0;\n"
        "    done := 1'b1;\n"
        "    ok = (u.y == 8'h15);\n"
        "    if (done) { if (u.y == 8'h15) _finish(); else _stop(); }\n"
        "}\n",
        encoding="utf-8",
        newline="\n",
    )

    # First ensure the project itself passes when given a valid output path (note -I include via relative path? Put cfg.nsxh in src/)
    (proj / "src" / "cfg.nsxh").write_text(hdr_p.read_text(encoding="utf-8"), encoding="utf-8", newline="\n")
    inc_p = proj / "src" / "cfg.nsxh"
    ok_cov = work / "ok_cov.json"
    r_ok = _run_nsx(nsx_bin, ["test", "--coverage-json", str(ok_cov)], cwd=proj)
    assert r_ok.returncode == 0, r_ok.stderr

    # Missing value / empty path / directory path -> exit 2
    assert _run_nsx(nsx_bin, ["test", "--coverage-json"], cwd=proj).returncode == 2
    assert _run_nsx(nsx_bin, ["test", "--coverage-json="], cwd=proj).returncode == 2
    assert _run_nsx(nsx_bin, ["test", "--coverage-json", ""], cwd=proj).returncode == 2
    assert _run_nsx(nsx_bin, ["test", "--coverage-json", str(proj / "src")], cwd=proj).returncode == 2
    assert _run_nsx(nsx_bin, ["test", "--coverage-json", str(work / "no_parent_dir" / "c.json")], cwd=proj).returncode == 2

    # Collisions with nsx.toml, build.sources, test.sources, #include header, and _readmemh file -> exit 2 & untouched!
    protected = [toml_p, src_p, tb_p, inc_p, mem_p]
    snapshots = {p: p.read_text(encoding="utf-8") for p in protected}
    for target in protected:
        rc = _run_nsx(nsx_bin, ["test", "--coverage-json", str(target)], cwd=proj)
        assert rc.returncode == 2, f"expected exit 2 for collision {target}, got {rc.returncode}"
        assert target.read_text(encoding="utf-8") == snapshots[target], f"corrupted {target}"

    if os.name == "posix":
        sym_alias = work / "symlink_to_src.json"
        sym_alias.symlink_to(src_p)
        rc_sym = _run_nsx(nsx_bin, ["test", "--coverage-json", str(sym_alias)], cwd=proj)
        assert rc_sym.returncode == 2
        assert src_p.read_text(encoding="utf-8") == snapshots[src_p]

        # Intermediate directory symlink (direct and via `..` traversal) -> exit 2.
        # Place inside a dedicated 0o775 (S_IWGRP) untrusted parent directory AND also
        # verify direct child symlink under 0o700 `work` (covers uid==0 container runs).
        real_out_dir = work / "real_out_dir"
        real_out_dir.mkdir(parents=True, exist_ok=True)
        untrusted_parent = work / "untrusted_sym_parent"
        untrusted_parent.mkdir(parents=True, exist_ok=True)
        os.chmod(untrusted_parent, 0o775)
        sym_dir = untrusted_parent / "sym_out_dir"
        sym_dir.symlink_to(real_out_dir)
        rc_sym_dir = _run_nsx(
            nsx_bin,
            ["test", "--coverage-json", str(sym_dir / "cov.json")],
            cwd=proj,
        )
        assert rc_sym_dir.returncode == 2
        assert not (real_out_dir / "cov.json").exists()

        rc_sym_dotdot = _run_nsx(
            nsx_bin,
            ["test", "--coverage-json", f"{sym_dir}/../via_sym_dotdot.json"],
            cwd=proj,
        )
        assert rc_sym_dotdot.returncode == 2
        assert not (untrusted_parent / "via_sym_dotdot.json").exists()
        assert not (work / "via_sym_dotdot.json").exists()

        direct_sym_dir = work / "direct_sym_out_dir"
        direct_sym_dir.symlink_to(real_out_dir)
        rc_direct_sym = _run_nsx(
            nsx_bin,
            ["test", "--coverage-json", str(direct_sym_dir / "cov2.json")],
            cwd=proj,
        )
        assert rc_direct_sym.returncode == 2
        assert not (real_out_dir / "cov2.json").exists()

        # Hardlink to protected source file -> rejected by (st_dev, st_ino) check before ftruncate!
        hard_alias = work / "hardlink_to_src.json"
        os.link(src_p, hard_alias)
        rc_hard = _run_nsx(nsx_bin, ["test", "--coverage-json", str(hard_alias)], cwd=proj)
        assert rc_hard.returncode == 2
        assert src_p.read_text(encoding="utf-8") == snapshots[src_p]

    # Overwriting a longer pre-existing regular file truncates cleanly to valid JSON
    preexisting = work / "preexisting_long.json"
    preexisting.write_text("X" * 16384, encoding="utf-8", newline="\n")
    rc_over = _run_nsx(nsx_bin, ["test", "--coverage-json", str(preexisting)], cwd=proj)
    assert rc_over.returncode == 0, rc_over.stderr
    over_json = json.loads(preexisting.read_text(encoding="utf-8"))
    assert over_json["schema_version"] == "1.0"


def check_child_inout_driver_coverage(nsx_bin: Path, work: Path) -> None:
    proj = work / "child_inout_proj"
    (proj / "src").mkdir(parents=True)
    (proj / "tests").mkdir(parents=True)
    (proj / "nsx.toml").write_text(
        '[package]\nname = "child_inout_proj"\n'
        '[build]\nsources = ["src/bidir.nsx"]\ntop = "BidirChild"\n'
        '[test]\nsources = ["tests/tb_bidir.nsx"]\n',
        encoding="utf-8",
        newline="\n",
    )
    # Line numbers in src/bidir.nsx:
    # 1: declare BidirChild { input oe_a, oe_b; inout bus[8]; output rx[8]; }
    # 2: module BidirChild {
    # 3:     if (oe_a) bus = 8'hA1;
    # 4:     if (oe_b) bus = 8'hB2;
    # 5:     rx = bus;
    # 6: }
    (proj / "src" / "bidir.nsx").write_text(
        "declare BidirChild { input oe_a, oe_b; inout bus[8]; output rx[8]; }\n"
        "module BidirChild {\n"
        "    if (oe_a) bus = 8'hA1;\n"
        "    if (oe_b) bus = 8'hB2;\n"
        "    rx = bus;\n"
        "}\n",
        encoding="utf-8",
        newline="\n",
    )
    (proj / "tests" / "tb_bidir.nsx").write_text(
        "declare TbBidir simulation { output ok; }\n"
        "module TbBidir {\n"
        "    BidirChild dut;\n"
        "    reg cyc[2] = 2'd0;\n"
        "    dut.oe_a = (cyc == 2'd0);\n"
        "    dut.oe_b = 1'b0;\n"
        "    if (cyc == 2'd1) dut.bus = 8'h5C;\n"
        "    cyc := cyc + 2'd1;\n"
        "    ok = (dut.rx == 8'h5C);\n"
        "    if (cyc == 2'd1) {\n"
        "        if (dut.rx == 8'h5C) _finish(); else _stop();\n"
        "    }\n"
        "}\n",
        encoding="utf-8",
        newline="\n",
    )
    cov_p = work / "child_inout_cov.json"
    res = _run_nsx(nsx_bin, ["test", "--coverage-json", str(cov_p)], cwd=proj)
    assert res.returncode == 0, res.stderr
    rep = json.loads(cov_p.read_text(encoding="utf-8"))
    assert rep["summary"]["guards"] == {"covered": 2, "total": 3, "percent": 66.67}
    f0 = rep["files"][0]
    assert f0["file"] == "src/bidir.nsx"
    assert f0["covered_lines"] == [3, 5]
    assert f0["uncovered_lines"] == [4]
    guards_by_line = {g["line"]: g for g in f0["guards"]}
    assert guards_by_line[3]["kind"] == "inout" and guards_by_line[3]["target"] == "bus"
    assert guards_by_line[3]["hits"] > 0
    assert guards_by_line[4]["kind"] == "inout" and guards_by_line[4]["target"] == "bus"
    assert guards_by_line[4]["hits"] == 0


def check_dead_and_parameterized_fsm_transitions(nsx_bin: Path, work: Path) -> None:
    proj = work / "param_fsm_proj"
    (proj / "src").mkdir(parents=True)
    (proj / "tests").mkdir(parents=True)
    (proj / "nsx.toml").write_text(
        '[package]\nname = "param_fsm_proj"\n'
        '[build]\nsources = ["src/param_fsm.nsx"]\ntop = "ParamFsm"\n'
        '[test]\nsources = ["tests/tb_param_fsm.nsx"]\n',
        encoding="utf-8",
        newline="\n",
    )
    # Line numbers in src/param_fsm.nsx:
    #  1: declare ParamFsm { param_int MODE = 0; input go; output tag[2]; }
    #  2: module ParamFsm {
    #  3:     state_name IDLE, S_A, S_B, S_DEAD;
    #  4:     state IDLE {
    #  5:         tag = 2'd0;
    #  6:         if (0) goto S_DEAD;
    #  7:         if (MODE == 0) {
    #  8:             if (go) goto S_A;
    #  9:         } else {
    # 10:             if (go) goto S_B;
    # 11:         }
    # 12:     }
    # 13:     state S_A {
    # 14:         tag = 2'd1;
    # 15:         goto IDLE;
    # 16:     }
    # 17:     state S_B {
    # 18:         tag = 2'd2;
    # 19:         goto IDLE;
    # 20:     }
    # 21:     state S_DEAD {
    # 22:         tag = 2'd3;
    # 23:         goto IDLE;
    # 24:     }
    # 25: }
    (proj / "src" / "param_fsm.nsx").write_text(
        "declare ParamFsm { param_int MODE = 0; input go; output tag[2]; }\n"
        "module ParamFsm {\n"
        "    state_name IDLE, S_A, S_B, S_DEAD;\n"
        "    state IDLE {\n"
        "        tag = 2'd0;\n"
        "        if (0) goto S_DEAD;\n"
        "        if (MODE == 0) {\n"
        "            if (go) goto S_A;\n"
        "        } else {\n"
        "            if (go) goto S_B;\n"
        "        }\n"
        "    }\n"
        "    state S_A {\n"
        "        tag = 2'd1;\n"
        "        goto IDLE;\n"
        "    }\n"
        "    state S_B {\n"
        "        tag = 2'd2;\n"
        "        goto IDLE;\n"
        "    }\n"
        "    state S_DEAD {\n"
        "        tag = 2'd3;\n"
        "        goto IDLE;\n"
        "    }\n"
        "}\n",
        encoding="utf-8",
        newline="\n",
    )
    # Instantiate MODE=0 (u0, kept idle with go=0) and MODE=1 (u1, pulsed with go=1).
    (proj / "tests" / "tb_param_fsm.nsx").write_text(
        "declare TbParamFsm simulation { output ok; }\n"
        "module TbParamFsm {\n"
        "    ParamFsm u0(0);\n"
        "    ParamFsm u1(1);\n"
        "    reg cyc[2] = 2'd0;\n"
        "    u0.go = 1'b0;\n"
        "    u1.go = (cyc == 2'd0);\n"
        "    cyc := cyc + 2'd1;\n"
        "    ok = (u0.tag == 2'd0) & (u1.tag == 2'd2);\n"
        "    if (cyc == 2'd1) {\n"
        "        if (ok) _finish(); else _stop();\n"
        "    }\n"
        "}\n",
        encoding="utf-8",
        newline="\n",
    )
    cov_p = work / "param_fsm_cov.json"
    res = _run_nsx(nsx_bin, ["test", "--coverage-json", str(cov_p)], cwd=proj)
    assert res.returncode == 0, res.stderr
    rep = json.loads(cov_p.read_text(encoding="utf-8"))
    f0 = rep["files"][0]
    assert 6 in f0["uncovered_lines"], f0["uncovered_lines"]
    assert 8 in f0["uncovered_lines"], f0["uncovered_lines"]
    assert 10 in f0["covered_lines"], f0["covered_lines"]

    fsm0 = rep["fsms"][0]
    assert fsm0["visited_states"] == ["IDLE", "S_B"]
    assert fsm0["unvisited_states"] == ["S_A", "S_DEAD"]
    trans_hits = {
        (t["from_state"], t["to_state"], t["line"]): t["hits"]
        for t in fsm0["transitions"]
    }
    assert trans_hits[("IDLE", "S_DEAD", 6)] == 0
    assert trans_hits[("IDLE", "S_A", 8)] == 0
    assert trans_hits[("IDLE", "S_B", 10)] > 0


def check_reset_time_noinit_reg_and_readmem_suppression(
    nsx_bin: Path,
    work: Path,
) -> None:
    proj = work / "rst_write_proj"
    (proj / "src").mkdir(parents=True)
    (proj / "tests").mkdir(parents=True)
    (proj / "nsx.toml").write_text(
        '[package]\nname = "rst_write_proj"\n'
        '[build]\nsources = ["src/rst_dut.nsx"]\ntop = "RstWriteDut"\n'
        '[test]\nsources = ["tests/tb_rst.nsx"]\n',
        encoding="utf-8",
        newline="\n",
    )
    (proj / "rom.hex").write_text("10\n20\n", encoding="utf-8", newline="\n")
    # Line numbers in src/rst_dut.nsx:
    #  1: declare RstWriteDut { input rst_wr; output y[8]; }
    #  2: module RstWriteDut {
    #  3:     mem rom_m[2][8];
    #  4:     reg r_noinit[8];
    #  5:     reg r_inited[8] = 8'h00;
    #  6:     _readmemh("rom.hex", rom_m);
    #  7:     if (rst_wr) r_noinit := 8'hA5;
    #  8:     if (rst_wr) r_inited := 8'h5A;
    #  9:     if (rst_wr) rom_m[1'b0] := 8'hFF;
    # 10:     y = (r_noinit ^ r_inited) + rom_m[1'b0];
    # 11: }
    (proj / "src" / "rst_dut.nsx").write_text(
        "declare RstWriteDut { input rst_wr; output y[8]; }\n"
        "module RstWriteDut {\n"
        "    mem rom_m[2][8];\n"
        "    reg r_noinit[8];\n"
        "    reg r_inited[8] = 8'h00;\n"
        '    _readmemh("rom.hex", rom_m);\n'
        "    if (rst_wr) r_noinit := 8'hA5;\n"
        "    if (rst_wr) r_inited := 8'h5A;\n"
        "    if (rst_wr) rom_m[1'b0] := 8'hFF;\n"
        "    y = (r_noinit ^ r_inited) + rom_m[1'b0];\n"
        "}\n",
        encoding="utf-8",
        newline="\n",
    )
    # `_init` fires on cycle 3, which is still inside `--reset-cycles 3`!
    # Post-reset (cycle 4+), `dut.rst_wr` is 0.
    (proj / "tests" / "tb_rst.nsx").write_text(
        "declare TbRstWrite simulation { output ok; }\n"
        "module TbRstWrite {\n"
        "    RstWriteDut dut;\n"
        "    reg post_rst = 1'b0;\n"
        "    _init {\n"
        "        dut.rst_wr = 1'b1;\n"
        "    }\n"
        "    post_rst := 1'b1;\n"
        "    ok = (dut.y == 8'hB5);\n"
        "    if (post_rst) {\n"
        "        if (dut.y == 8'hB5) _finish(); else _stop();\n"
        "    }\n"
        "}\n",
        encoding="utf-8",
        newline="\n",
    )
    cov_p = work / "rst_write_cov.json"
    res = _run_nsx(
        nsx_bin,
        ["test", "--reset-cycles", "3", "--coverage-json", str(cov_p)],
        cwd=proj,
    )
    assert res.returncode == 0, res.stderr
    rep = json.loads(cov_p.read_text(encoding="utf-8"))
    f0 = rep["files"][0]
    assert f0["covered_lines"] == [7, 10], f0
    assert f0["uncovered_lines"] == [8, 9], f0


def check_max_cycles_terminal_fsm_state(nsx_bin: Path, work: Path) -> None:
    proj = work / "max_cyc_fsm_proj"
    (proj / "src").mkdir(parents=True)
    (proj / "tests").mkdir(parents=True)
    (proj / "nsx.toml").write_text(
        '[package]\nname = "max_cyc_fsm_proj"\n'
        '[build]\nsources = ["src/one_step.nsx"]\ntop = "OneStepFsm"\n'
        '[test]\nsources = ["tests/tb_one_step.nsx"]\n',
        encoding="utf-8",
        newline="\n",
    )
    (proj / "src" / "one_step.nsx").write_text(
        "declare OneStepFsm { input go; output done_f; }\n"
        "module OneStepFsm {\n"
        "    state_name IDLE, DONE;\n"
        "    state IDLE {\n"
        "        done_f = 1'b0;\n"
        "        if (go) goto DONE;\n"
        "    }\n"
        "    state DONE {\n"
        "        done_f = 1'b1;\n"
        "    }\n"
        "}\n",
        encoding="utf-8",
        newline="\n",
    )
    (proj / "tests" / "tb_one_step.nsx").write_text(
        "declare TbMaxCycFsm simulation { output ok; }\n"
        "module TbMaxCycFsm {\n"
        "    OneStepFsm dut;\n"
        "    dut.go = 1'b1;\n"
        "    ok = dut.done_f;\n"
        "}\n",
        encoding="utf-8",
        newline="\n",
    )
    # 1 reset cycle + 1 active cycle (--max-cycles 2): cycle 2 transitions IDLE -> DONE
    # and MaxCycles terminates right after the step! DONE must be counted as visited.
    cov_2 = work / "max_cyc_2.json"
    res_2 = _run_nsx(
        nsx_bin,
        ["test", "--reset-cycles", "1", "--max-cycles", "2", "--coverage-json", str(cov_2)],
        cwd=proj,
    )
    assert res_2.returncode == 1
    rep_2 = json.loads(cov_2.read_text(encoding="utf-8"))
    fsm_2 = rep_2["fsms"][0]
    assert fsm_2["visited_states"] == ["IDLE", "DONE"], fsm_2
    assert fsm_2["unvisited_states"] == [], fsm_2
    assert {s["name"]: s["hits"] for s in fsm_2["states"]} == {"IDLE": 1, "DONE": 1}

    # Reset-only run (--reset-cycles 1 --max-cycles 1, 0 active post-reset steps):
    # neither state was actively stepped, so visited_states must remain empty.
    cov_1 = work / "max_cyc_1.json"
    res_1 = _run_nsx(
        nsx_bin,
        ["test", "--reset-cycles", "1", "--max-cycles", "1", "--coverage-json", str(cov_1)],
        cwd=proj,
    )
    assert res_1.returncode == 1
    rep_1 = json.loads(cov_1.read_text(encoding="utf-8"))
    fsm_1 = rep_1["fsms"][0]
    assert fsm_1["visited_states"] == [], fsm_1
    assert fsm_1["unvisited_states"] == ["IDLE", "DONE"], fsm_1


def _create_single_dut_project(
    work: Path,
    pkg_name: str,
    top_name: str,
    src_rel: str,
    src_code: str,
    tb_code: str,
) -> Path:
    proj = work / pkg_name
    (proj / "src").mkdir(parents=True)
    (proj / "tests").mkdir(parents=True)
    (proj / "nsx.toml").write_text(
        f'[package]\nname = "{pkg_name}"\n'
        f'[build]\nsources = ["{src_rel}"]\ntop = "{top_name}"\n'
        '[test]\nsources = ["tests/tb.nsx"]\n',
        encoding="utf-8",
        newline="\n",
    )
    (proj / src_rel).write_text(src_code, encoding="utf-8", newline="\n")
    (proj / "tests" / "tb.nsx").write_text(tb_code, encoding="utf-8", newline="\n")
    return proj


def check_fsm_transition_reading_output_port(nsx_bin: Path, work: Path) -> None:
    # Regression for output shadow remapping in rawFsmTransitions:
    # FSM transition condition `if (ready) goto DONE;` reads output port `ready`.
    proj = _create_single_dut_project(
        work,
        "fsm_out_shadow_proj",
        "OutShadowFsm",
        "src/out_fsm.nsx",
        "declare OutShadowFsm { input trig; output ready, finished; }\n"
        "module OutShadowFsm {\n"
        "    state_name IDLE, DONE;\n"
        "    ready = trig;\n"
        "    state IDLE {\n"
        "        finished = 1'b0;\n"
        "        if (ready) goto DONE;\n"
        "    }\n"
        "    state DONE {\n"
        "        finished = 1'b1;\n"
        "    }\n"
        "}\n",
        "declare TbOutFsm simulation { output ok; }\n"
        "module TbOutFsm {\n"
        "    OutShadowFsm dut;\n"
        "    reg c[2] = 2'd0;\n"
        "    dut.trig = 1'b1;\n"
        "    c := c + 2'd1;\n"
        "    ok = dut.finished;\n"
        "    if (c == 2'd1) {\n"
        "        if (dut.finished) _finish(); else _stop();\n"
        "    }\n"
        "}\n",
    )
    cov_p = work / "fsm_out_shadow_cov.json"
    res = _run_nsx(nsx_bin, ["test", "--coverage-json", str(cov_p)], cwd=proj)
    assert res.returncode == 0, res.stderr
    rep = json.loads(cov_p.read_text(encoding="utf-8"))
    fsm0 = rep["fsms"][0]
    assert fsm0["visited_states"] == ["IDLE", "DONE"], fsm0
    assert fsm0["transitions_covered"] == 1 and fsm0["transitions_total"] == 1, fsm0
    assert fsm0["transitions"][0]["from_state"] == "IDLE"
    assert fsm0["transitions"][0]["to_state"] == "DONE"
    assert fsm0["transitions"][0]["hits"] >= 1, fsm0
    assert rep["summary"]["guards"]["percent"] == 100.0, rep["summary"]


def check_partial_z_ternary_inout_driver(nsx_bin: Path, work: Path) -> None:
    # Regression for unconditional conditional-expr inout driver with partial-Z false branch:
    # `bus = if (sel) 8'hFF else 8'hZ0;` drives low nibble 0 even when `sel == 0`, so it
    # is an active unconditional driver and must be counted as covered with sel == 0.
    proj = _create_single_dut_project(
        work,
        "partial_z_inout_proj",
        "PartialZBidir",
        "src/p_bidir.nsx",
        "declare PartialZBidir { input sel; inout bus[8]; output obs[8]; }\n"
        "module PartialZBidir {\n"
        "    bus = if (sel) 8'hFF else 8'hZ0;\n"
        "    obs = bus;\n"
        "}\n",
        "declare TbPartialZ simulation { output ok; }\n"
        "module TbPartialZ {\n"
        "    PartialZBidir dut;\n"
        "    reg step = 1'b0;\n"
        "    dut.sel = 1'b0;\n"
        "    dut.bus = 8'hAZ;\n"
        "    step := 1'b1;\n"
        "    ok = (dut.obs == 8'hA0);\n"
        "    if (step) {\n"
        "        if (dut.obs == 8'hA0) _finish(); else _stop();\n"
        "    }\n"
        "}\n",
    )
    cov_p = work / "partial_z_inout_cov.json"
    res = _run_nsx(nsx_bin, ["test", "--coverage-json", str(cov_p)], cwd=proj)
    assert res.returncode == 0, res.stderr
    rep = json.loads(cov_p.read_text(encoding="utf-8"))
    assert rep["summary"]["guards"] == {"covered": 2, "total": 2, "percent": 100.0}, rep
    f0 = rep["files"][0]
    assert f0["uncovered_lines"] == [], f0
    g_line3 = [g for g in f0["guards"] if g["line"] == 3]
    assert len(g_line3) == 1 and g_line3[0]["hits"] >= 1, g_line3


def check_whole_struct_partial_member_exposure(nsx_bin: Path, work: Path) -> None:
    # Regression for whole-struct assignment guard deduplication across standalone
    # baseline elaboration and child runtime elaboration when only the second struct
    # member (`lo`) is exposed to an output port.
    proj = _create_single_dut_project(
        work,
        "struct_merge_proj",
        "StructChild",
        "src/s_child.nsx",
        "struct SplitByte { hi[4]; lo[4]; };\n"
        "declare StructChild { input en; output out_lo[4]; }\n"
        "module StructChild {\n"
        "    SplitByte wire p;\n"
        "    if (en) p = 8'hA5;\n"
        "    out_lo = p.lo;\n"
        "}\n",
        "declare TbStructChild simulation { output ok; }\n"
        "module TbStructChild {\n"
        "    StructChild dut;\n"
        "    reg step = 1'b0;\n"
        "    dut.en = 1'b1;\n"
        "    step := 1'b1;\n"
        "    ok = (dut.out_lo == 4'h5);\n"
        "    if (step) {\n"
        "        if (dut.out_lo == 4'h5) _finish(); else _stop();\n"
        "    }\n"
        "}\n",
    )
    cov_p = work / "struct_merge_cov.json"
    res = _run_nsx(nsx_bin, ["test", "--coverage-json", str(cov_p)], cwd=proj)
    assert res.returncode == 0, res.stderr
    rep = json.loads(cov_p.read_text(encoding="utf-8"))
    assert rep["summary"]["guards"] == {"covered": 2, "total": 2, "percent": 100.0}, rep
    f0 = rep["files"][0]
    assert f0["covered_lines"] == [5, 6], f0
    assert f0["uncovered_lines"] == [], f0
    line5_guards = [g for g in f0["guards"] if g["line"] == 5]
    assert len(line5_guards) == 1 and line5_guards[0]["hits"] >= 1, line5_guards


def check_final_settled_combinational_coverage(nsx_bin: Path, work: Path) -> None:
    # Regression for sampling the final settled combinational state without
    # double-counting when the final clock edge before `_finish()` commits a
    # register value that enables a combinational output branch.
    proj = _create_single_dut_project(
        work,
        "final_comb_proj",
        "FinalCombDut",
        "src/final_comb.nsx",
        "declare FinalCombDut { input commit; output y[8]; }\n"
        "module FinalCombDut {\n"
        "    reg armed = 1'b0;\n"
        "    if (commit) armed := 1'b1;\n"
        "    if (armed) y = 8'hAA;\n"
        "    else       y = 8'h11;\n"
        "}\n",
        "declare TbFinalComb simulation { output ok; }\n"
        "module TbFinalComb {\n"
        "    FinalCombDut dut;\n"
        "    reg cyc = 1'b0;\n"
        "    cyc := 1'b1;\n"
        "    dut.commit = cyc;\n"
        "    ok = (dut.y == 8'h11);\n"
        "    if (cyc) _finish();\n"
        "}\n",
    )
    cov_p = work / "final_comb_cov.json"
    res = _run_nsx(nsx_bin, ["test", "--coverage-json", str(cov_p)], cwd=proj)
    assert res.returncode == 0, res.stderr
    rep = json.loads(cov_p.read_text(encoding="utf-8"))
    assert rep["summary"]["guards"] == {"covered": 3, "total": 3, "percent": 100.0}, rep
    f0 = rep["files"][0]
    assert f0["uncovered_lines"] == [], f0
    hits_by_line = {g["line"]: g["hits"] for g in f0["guards"]}
    # Pre-edge of the 2 active cycles hits line 6 (`else y = 8'h11`) twice;
    # the final clock edge commits `armed := 1'b1` (line 4: 1 hit) and the final
    # settled combinational sample hits line 5 (`if (armed) y = 8'hAA`) once.
    assert hits_by_line[4] == 1, hits_by_line
    assert hits_by_line[5] == 1, hits_by_line
    assert hits_by_line[6] == 2, hits_by_line


def check_round4_generate_mem_cascade_and_test_source_dut(
    nsx_bin: Path,
    work: Path,
) -> None:
    # 1. Generate-loop memory writes sharing one source site with distinct guards (`sel == i`),
    #    driven only with `sel = 1`, must bind both guards and report the line as covered.
    gen_proj = _create_single_dut_project(
        work,
        "gen_mem_proj",
        "GenMemDut",
        "src/gen_mem.nsx",
        "declare GenMemDut { input sel; output out_v[8]; }\n"
        "module GenMemDut {\n"
        "    mem m[2][8] = {8'h00, 8'h00};\n"
        "    integer i;\n"
        "    generate (i = 0; i < 2; i = i + 1) {\n"
        "        if (sel == i) m[i] := 8'h5A;\n"
        "    }\n"
        "    out_v = m[1'b1];\n"
        "}\n",
        "declare TbGenMem simulation { output ok; }\n"
        "module TbGenMem {\n"
        "    GenMemDut dut;\n"
        "    reg cyc[2] = 2'd0;\n"
        "    dut.sel = 1'b1;\n"
        "    cyc := cyc + 2'd1;\n"
        "    ok = (dut.out_v == 8'h5A);\n"
        "    if (cyc == 2'd1) {\n"
        "        if (dut.out_v == 8'h5A) _finish(); else _stop();\n"
        "    }\n"
        "}\n",
    )
    gen_cov_p = work / "gen_mem_cov.json"
    r_gen = _run_nsx(nsx_bin, ["test", "--coverage-json", str(gen_cov_p)], cwd=gen_proj)
    assert r_gen.returncode == 0, r_gen.stderr
    rep_gen = json.loads(gen_cov_p.read_text(encoding="utf-8"))
    assert rep_gen["summary"]["guards"] == {"covered": 2, "total": 2, "percent": 100.0}, rep_gen
    assert rep_gen["files"][0]["uncovered_lines"] == [], rep_gen["files"][0]

    # 2. Derived-clock cascade step (`round == 1`): primary `m_clock` step sets `div_clk := 1`
    #    and `transient := 1`, which triggers derived-clock child `DerivedLeaf` in round 1 where
    #    `DerivedLeaf` immediately clears `ack` / advances, so a combinational guard true only
    #    in the intermediate pre-round-1 settled state is sampled once.
    casc_proj = _create_single_dut_project(
        work,
        "cascade_comb_proj",
        "CascadeTop",
        "src/cascade_top.nsx",
        "declare DerivedLeaf interface { input m_clock, p_reset, pulse; output seen; }\n"
        "module DerivedLeaf {\n"
        "    reg done_r = 1'b0;\n"
        "    if (pulse) done_r := 1'b1;\n"
        "    seen = done_r;\n"
        "}\n"
        "declare CascadeTop { output done_o, mid_o; }\n"
        "module CascadeTop {\n"
        "    reg div_clk = 1'b0;\n"
        "    DerivedLeaf leaf;\n"
        "    div_clk := ~div_clk;\n"
        "    leaf.m_clock = div_clk;\n"
        "    leaf.p_reset = p_reset;\n"
        "    leaf.pulse = div_clk & ~leaf.seen;\n"
        "    if (div_clk & ~leaf.seen) mid_o = 1'b1;\n"
        "    else                      mid_o = 1'b0;\n"
        "    done_o = leaf.seen;\n"
        "}\n",
        "declare TbCascade simulation { output ok; }\n"
        "module TbCascade {\n"
        "    CascadeTop dut;\n"
        "    reg c[2] = 2'd0;\n"
        "    c := c + 2'd1;\n"
        "    ok = dut.done_o;\n"
        "    if (c == 2'd1) {\n"
        "        if (dut.done_o) _finish(); else _stop();\n"
        "    }\n"
        "}\n",
    )
    casc_cov_p = work / "cascade_cov.json"
    r_casc = _run_nsx(nsx_bin, ["test", "--coverage-json", str(casc_cov_p)], cwd=casc_proj)
    assert r_casc.returncode == 0, r_casc.stderr
    rep_casc = json.loads(casc_cov_p.read_text(encoding="utf-8"))
    assert rep_casc["files"][0]["uncovered_lines"] == [], rep_casc["files"][0]

    # 3. Own-package DUT in `test.sources` (`tests/unit_dut_tb.nsx`) must be retained even when
    #    `build.sources` (`src/main_dut.nsx`) also contributes coverage items, while `simulation`
    #    testbenches AND testbench helper modules (`TbRefHelper`, `TbSimBfm`) remain excluded!
    mix_proj = work / "mixed_test_dut_proj"
    (mix_proj / "src").mkdir(parents=True)
    (mix_proj / "tests").mkdir(parents=True)
    (mix_proj / "nsx.toml").write_text(
        '[package]\nname = "mixed_test_dut_proj"\n'
        '[build]\nsources = ["src/main_dut.nsx"]\ntop = "MainDut"\n'
        '[test]\nsources = ["tests/tb_main.nsx", "tests/tb_local_dut.nsx"]\n',
        encoding="utf-8",
        newline="\n",
    )
    (mix_proj / "src" / "main_dut.nsx").write_text(
        "declare MainDut { input a; output y; }\n"
        "module MainDut {\n"
        "    if (a) y = 1'b1;\n"
        "    else   y = 1'b0;\n"
        "}\n",
        encoding="utf-8",
        newline="\n",
    )
    (mix_proj / "tests" / "tb_main.nsx").write_text(
        "declare TbRefHelper { input a; output ref_y; }\n"
        "module TbRefHelper {\n"
        "    if (a) ref_y = 1'b1;\n"
        "    else   ref_y = 1'b0;\n"
        "}\n"
        "declare TbMain simulation { output ok; }\n"
        "module TbMain {\n"
        "    MainDut dut;\n"
        "    TbRefHelper ref_m;\n"
        "    reg step = 1'b0;\n"
        "    step := 1'b1;\n"
        "    dut.a = 1'b1;\n"
        "    ref_m.a = 1'b1;\n"
        "    ok = (dut.y == ref_m.ref_y);\n"
        "    if (step) { if (ok) _finish(); else _stop(); }\n"
        "}\n",
        encoding="utf-8",
        newline="\n",
    )
    (mix_proj / "tests" / "tb_local_dut.nsx").write_text(
        "declare LocalTestDut { input en; output q; }\n"
        "module LocalTestDut {\n"
        "    if (en) q = 1'b1;\n"
        "    else    q = 1'b0;\n"
        "}\n"
        "declare TbSimBfm { input bad; output bfm_ok; }\n"
        "module TbSimBfm {\n"
        '    if (bad) _display("bfm error");\n'
        "    bfm_ok = ~bad;\n"
        "}\n"
        "declare TbLocal simulation { output ok; }\n"
        "module TbLocal {\n"
        "    LocalTestDut dut;\n"
        "    TbSimBfm bfm;\n"
        "    reg step = 1'b0;\n"
        "    step := 1'b1;\n"
        "    dut.en = 1'b1;\n"
        "    bfm.bad = 1'b0;\n"
        "    ok = dut.q & bfm.bfm_ok;\n"
        "    if (step) { if (ok) _finish(); else _stop(); }\n"
        "}\n",
        encoding="utf-8",
        newline="\n",
    )
    mix_cov_p = work / "mix_cov.json"
    r_mix = _run_nsx(nsx_bin, ["test", "--coverage-json", str(mix_cov_p)], cwd=mix_proj)
    assert r_mix.returncode == 0, r_mix.stderr
    rep_mix = json.loads(mix_cov_p.read_text(encoding="utf-8"))
    reported_files = {f["file"]: f for f in rep_mix["files"]}
    assert set(reported_files) == {"src/main_dut.nsx", "tests/tb_local_dut.nsx"}, reported_files
    # Only LocalTestDut lines (3, 4) in tests/tb_local_dut.nsx are tracked — NOT TbSimBfm or TbLocal!
    assert reported_files["tests/tb_local_dut.nsx"]["covered_lines"] == [3], reported_files
    assert reported_files["tests/tb_local_dut.nsx"]["uncovered_lines"] == [4], reported_files

    # 4. Shared expression DAG guard (`v = v ^ v;` 30x) must hash-cons in O(|V|) without O(2^N) string blowup!
    dag_assigns = "".join("    v = v ^ v;\n" for _ in range(30))
    dag_proj = _create_single_dut_project(
        work,
        "shared_dag_guard_proj",
        "DagGuardDut",
        "src/dag_guard.nsx",
        "declare DagGuardDut { input seed; output q; }\n"
        "module DagGuardDut {\n"
        "    variable v;\n"
        "    reg r = 1'b0;\n"
        "    v = seed;\n"
        f"{dag_assigns}"
        "    if (~v) r := 1'b1;\n"
        "    q = r;\n"
        "}\n",
        "declare TbDagGuard simulation { output ok; }\n"
        "module TbDagGuard {\n"
        "    DagGuardDut dut;\n"
        "    dut.seed = 1'b1;\n"
        "    ok = 1'b1;\n"
        "}\n",
    )
    # Use `--max-cycles 0` or `--filter NoMatch` so baseline seeding runs `SimCoverageTracker::reset`
    # over the 30-deep shared `CoreExpr` DAG instantly without running exponential tree eval!
    dag_cov_p = work / "dag_guard_cov.json"
    r_dag = _run_nsx(
        nsx_bin,
        ["test", "--filter", "NoMatch", "--coverage-json", str(dag_cov_p)],
        cwd=dag_proj,
    )
    assert r_dag.returncode == 0, r_dag.stderr
    rep_dag = json.loads(dag_cov_p.read_text(encoding="utf-8"))
    assert rep_dag["summary"]["guards"]["total"] == 2, rep_dag


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--nsx", type=Path, default=REPO_ROOT / "build" / "nsx")
    args = parser.parse_args()

    nsx_bin = args.nsx.resolve()
    assert nsx_bin.is_file(), f"nsx binary not found: {nsx_bin}"

    with tempfile.TemporaryDirectory(prefix="nsx_coverage_e2e_") as td:
        work = Path(td)
        check_help_flags(nsx_bin, work)
        check_partial_fsm_and_alt_branch_coverage(nsx_bin, work)
        check_parallel_multi_testbench_union(nsx_bin, work)
        check_invalid_coverage_json_and_collisions(nsx_bin, work)
        check_child_inout_driver_coverage(nsx_bin, work)
        check_dead_and_parameterized_fsm_transitions(nsx_bin, work)
        check_reset_time_noinit_reg_and_readmem_suppression(nsx_bin, work)
        check_max_cycles_terminal_fsm_state(nsx_bin, work)
        check_fsm_transition_reading_output_port(nsx_bin, work)
        check_partial_z_ternary_inout_driver(nsx_bin, work)
        check_whole_struct_partial_member_exposure(nsx_bin, work)
        check_final_settled_combinational_coverage(nsx_bin, work)
        check_round4_generate_mem_cascade_and_test_source_dut(nsx_bin, work)

    print("[e2e] check_nsx_coverage.py: ALL PASSED")
    return 0


if __name__ == "__main__":
    sys.exit(main())
