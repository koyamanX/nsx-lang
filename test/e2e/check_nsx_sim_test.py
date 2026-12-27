#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""E2E binary tests for `nsx sim` and `nsx test` subcommands (#164)."""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time

REPO_ROOT = Path(__file__).resolve().parents[2]


def _invoke_nsx(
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


def check_help_advertisement(nsx_bin: Path, work: Path) -> None:
    res = _invoke_nsx(nsx_bin, ["--help"], cwd=work)
    assert res.returncode == 0, res.stderr
    assert "sim [options]" in res.stdout
    assert "test [options]" in res.stdout


def check_nsx_sim_manifest_and_direct_modes(nsx_bin: Path, work: Path) -> None:
    # 1. Manifest project with unique simulation module auto-selection, #include, and $readmemh
    sub_ip = work / "pipe_ip"
    (sub_ip / "include").mkdir(parents=True)
    (sub_ip / "src").mkdir(parents=True)
    (sub_ip / "nsx.toml").write_text(
        '[package]\nname = "pipe_ip"\n[build]\nsources = ["src/stage.nsx"]\n',
        encoding="utf-8",
        newline="\n",
    )
    (sub_ip / "include" / "pipe_const.json").write_text(
        "#define PIPE_BIAS 8'h10\n",
        encoding="utf-8",
        newline="\n",
    )
    (sub_ip / "src" / "stage.nsx").write_text(
        '#include "pipe_const.json"\n'
        "declare BiasStage { input d[8]; output q[8]; }\n"
        "module BiasStage { q = d + PIPE_BIAS; }\n",
        encoding="utf-8",
        newline="\n",
    )

    app = work / "sim_proj"
    (app / "src").mkdir(parents=True)
    (app / "tests").mkdir(parents=True)
    (app / "rom.vcd").write_text("01\n02\n03\n04\n", encoding="utf-8", newline="\n")
    (app / "nsx.toml").write_text(
        '[package]\nname = "sim_proj"\n'
        '[build]\nsources = ["src/rom_acc.nsx"]\ntop = "RomAcc"\n'
        '[test]\nsources = ["tests/tb_unique.nsx"]\n'
        '[dependencies]\npipe_ip = { path = "../pipe_ip" }\n',
        encoding="utf-8",
        newline="\n",
    )
    (app / "src" / "rom_acc.nsx").write_text(
        "declare RomAcc { input addr[2]; output out_v[8]; }\n"
        "module RomAcc {\n"
        "    mem lut[4][8];\n"
        "    BiasStage st;\n"
        '    _readmemh("rom.vcd", lut);\n'
        "    st.d = lut[addr];\n"
        "    out_v = st.q;\n"
        "}\n",
        encoding="utf-8",
        newline="\n",
    )
    (app / "tests" / "tb_unique.nsx").write_text(
        "declare UniqueSimTb simulation { output ok; }\n"
        "module UniqueSimTb {\n"
        "    RomAcc dut;\n"
        "    reg cyc[3] = 3'd0;\n"
        "    dut.addr = cyc[1:0];\n"
        "    cyc := cyc + 3'd1;\n"
        "    ok = (dut.out_v == 8'h13);\n"
        "    if (cyc == 3'd2) {\n"
        '        _display("rom2=%x", dut.out_v);\n'
        "        if (dut.out_v == 8'h13) _finish(); else _stop();\n"
        "    }\n"
        "}\n",
        encoding="utf-8",
        newline="\n",
    )

    # Without --top, nsx sim auto-selects UniqueSimTb even though build.top = "RomAcc"
    vcd_file = work / "unique.vcd"
    json_wave = work / "unique.wave.json"
    r_auto = _invoke_nsx(nsx_bin, ["sim", "--wave", str(vcd_file)], cwd=app / "tests")
    assert r_auto.returncode == 0, r_auto.stderr
    assert "rom2=13" in r_auto.stdout
    vcd_body = vcd_file.read_text(encoding="utf-8")
    assert "Module: UniqueSimTb" in vcd_body and "$enddefinitions $end" in vcd_body

    r_auto_j = _invoke_nsx(
        nsx_bin,
        ["sim", "--max-cycles", "30", "--reset-cycles", "2", "--wave", str(json_wave), "--json"],
        cwd=app,
    )
    assert r_auto_j.returncode == 0, r_auto_j.stderr
    rep_auto = json.loads(r_auto_j.stdout)
    assert rep_auto["module"] == "UniqueSimTb"
    assert rep_auto["passed"] is True
    assert rep_auto["stop_reason"] == "finish"
    assert "rom2=13" in rep_auto["stdout"]
    wj = json.loads(json_wave.read_text(encoding="utf-8"))
    assert wj["module"] == "UniqueSimTb" and wj["num_samples"] >= 3

    # Explicit --top RomAcc with --sim-stim drives the synthesizable DUT directly
    stim = work / "rom.stim"
    stim.write_text("drive addr=2'd3\nsample out_v\n", encoding="utf-8", newline="\n")
    r_dut = _invoke_nsx(
        nsx_bin,
        ["sim", "--top", "RomAcc", "--sim-stim", str(stim), "--json"],
        cwd=app,
    )
    assert r_dut.returncode == 0, r_dut.stderr
    rep_dut = json.loads(r_dut.stdout)
    assert rep_dut["module"] == "RomAcc"
    assert rep_dut["stop_reason"] == "stimulus_done"
    assert rep_dut["scripted_samples"][0]["out_v"]["hex"] == "14"

    # Path collision checks (cross-platform direct paths + POSIX symlinks): --wave aliasing header / readmem / stim -> exit 2
    assert (
        _invoke_nsx(
            nsx_bin,
            ["sim", "--wave", str(sub_ip / "include" / "pipe_const.json")],
            cwd=app,
        ).returncode
        == 2
    )
    assert (
        _invoke_nsx(nsx_bin, ["sim", "--wave", str(app / "rom.vcd")], cwd=app).returncode
        == 2
    )
    if os.name == "posix":
        hdr_json_link = work / "hdr_alias.json"
        hdr_json_link.symlink_to(sub_ip / "include" / "pipe_const.json")
        assert _invoke_nsx(nsx_bin, ["sim", "--wave", str(hdr_json_link)], cwd=app).returncode == 2

    stim_vcd = work / "stim_alias.vcd"
    stim_vcd.write_text("drive addr=2'd0\n", encoding="utf-8", newline="\n")
    assert (
        _invoke_nsx(
            nsx_bin,
            ["sim", "--top", "RomAcc", "--sim-stim", str(stim_vcd), "--wave", str(stim_vcd)],
            cwd=app,
        ).returncode
        == 2
    )

    # Bad stimulus syntax -> exit 2; --sim-stim combined with --reset-cycles -> exit 2
    bad_stim = work / "bad.stim"
    bad_stim.write_text("unknown_command 123\n", encoding="utf-8", newline="\n")
    assert (
        _invoke_nsx(nsx_bin, ["sim", "--top", "RomAcc", "--sim-stim", str(bad_stim)], cwd=app).returncode
        == 2
    )
    r_stim_rst = _invoke_nsx(
        nsx_bin,
        ["sim", "--top", "RomAcc", "--sim-stim", str(stim), "--reset-cycles", "2"],
        cwd=app,
    )
    assert r_stim_rst.returncode == 2
    assert "--reset-cycles" in r_stim_rst.stderr and "--sim-stim" in r_stim_rst.stderr

    # Direct file mode outside any nsx.toml directory (unique simulation module preceded/followed by helper)
    no_toml = work / "isolated_files"
    no_toml.mkdir()
    f_sim = no_toml / "first_sim.nsx"
    f_hlp = no_toml / "second_helper.nsx"
    f_sim.write_text(
        "declare ChildMul { input a[4]; output p[4]; }\n"
        "declare DirectTb simulation { output flag; }\n"
        "module DirectTb {\n"
        "    ChildMul m;\n"
        "    m.a = 4'd3;\n"
        "    flag = (m.p == 4'd6);\n"
        '    _init { _display("direct=%d", m.p); _finish(); }\n'
        "}\n",
        encoding="utf-8",
        newline="\n",
    )
    f_hlp.write_text(
        "declare ChildMul { input a[4]; output p[4]; }\n"
        "module ChildMul { p = a << 1; }\n",
        encoding="utf-8",
        newline="\n",
    )
    r_direct = _invoke_nsx(nsx_bin, ["sim", str(f_sim), str(f_hlp)], cwd=no_toml)
    assert r_direct.returncode == 0, r_direct.stderr
    assert "direct=6" in r_direct.stdout

    # Compile error -> exit 1 (both text and --json modes)
    f_bad = no_toml / "compile_err.nsx"
    f_bad.write_text("declare E { output y; }\nmodule E { y = missing_sym; }\n", encoding="utf-8", newline="\n")
    r_ce = _invoke_nsx(nsx_bin, ["sim", "--json", str(f_bad)], cwd=no_toml)
    assert r_ce.returncode == 1
    ce_json = json.loads(r_ce.stdout)
    assert ce_json["passed"] is False and ce_json["stop_reason"] == "COMPILE_ERROR"
    assert any(d["code"] == "E4021" for d in ce_json["diagnostics"])

    # _stop in simulation -> exit 1
    f_stop = no_toml / "stop_case.nsx"
    f_stop.write_text(
        "declare S simulation { output q; }\n"
        "module S { q = 1; _init { _stop(); } }\n",
        encoding="utf-8",
        newline="\n",
    )
    r_st = _invoke_nsx(nsx_bin, ["sim", "--json", str(f_stop)], cwd=no_toml)
    assert r_st.returncode == 1
    st_json = json.loads(r_st.stdout)
    assert st_json["passed"] is False and st_json["stop_reason"] == "stop"


def check_nsx_test_parallel_and_failure_modes(nsx_bin: Path, work: Path) -> None:
    # Dependency package with its own failing simulation module (must NOT be run by root `nsx test`)
    dep_pkg = work / "math_dep"
    (dep_pkg / "src").mkdir(parents=True)
    (dep_pkg / "nsx.toml").write_text(
        '[package]\nname = "math_dep"\n[build]\nsources = ["src/shifter.nsx"]\n',
        encoding="utf-8",
        newline="\n",
    )
    (dep_pkg / "src" / "shifter.nsx").write_text(
        "declare LeftShift1 { input v[8]; output y[8]; }\n"
        "module LeftShift1 { y = v << 1; }\n"
        "declare ForeignDepSim simulation { output z; }\n"
        "module ForeignDepSim { z = 0; _init { _stop(); } }\n",
        encoding="utf-8",
        newline="\n",
    )

    # Multi-file root project with 5 simulation testbenches of varying cycle counts
    suite = work / "suite_proj"
    (suite / "src").mkdir(parents=True)
    (suite / "tests").mkdir(parents=True)
    (suite / "nsx.toml").write_text(
        '[package]\nname = "suite_proj"\n'
        '[build]\nsources = ["src/core_a.nsx", "src/core_b.nsx"]\ntop = "CoreB"\n'
        '[test]\nsources = ["tests/tb_group1.nsx", "tests/tb_group2.nsx"]\n'
        '[dependencies]\nmath_dep = { path = "../math_dep" }\n',
        encoding="utf-8",
        newline="\n",
    )
    (suite / "src" / "core_a.nsx").write_text(
        "declare CoreA { input x[8]; output y[8]; }\n"
        "module CoreA { LeftShift1 s; s.v = x; y = s.y + 8'd1; }\n",
        encoding="utf-8",
        newline="\n",
    )
    (suite / "src" / "core_b.nsx").write_text(
        "declare CoreB { input a[8], b[8]; output sum[8]; }\n"
        "module CoreB { CoreA ca; ca.x = a; sum = ca.y + b; }\n",
        encoding="utf-8",
        newline="\n",
    )
    # Intentionally give Tb1Slow more cycles (40) than Tb2Quick (3), Tb3Mid (15), Tb4Quick (2), Tb5End (8)
    # to verify parallel execution still preserves deterministic declaration order!
    (suite / "tests" / "tb_group1.nsx").write_text(
        "declare Tb1Slow simulation { output ok; }\n"
        "module Tb1Slow {\n"
        "    CoreB dut;\n"
        "    reg c[8] = 8'd0;\n"
        "    dut.a = 8'd4;\n"
        "    dut.b = c;\n"
        "    c := c + 8'd1;\n"
        "    ok = (c == 8'd40);\n"
        "    if (c == 8'd40) {\n"
        '        _display("tb1=%d", dut.sum);\n'
        "        if (dut.sum == 8'd49) _finish(); else _stop();\n"
        "    }\n"
        "}\n"
        "declare Tb2Quick simulation { output ok; }\n"
        "module Tb2Quick {\n"
        "    CoreB dut;\n"
        "    reg c[4] = 4'd0;\n"
        "    dut.a = 8'd1;\n"
        "    dut.b = 8'd2;\n"
        "    c := c + 4'd1;\n"
        "    ok = (c == 4'd3);\n"
        "    if (c == 4'd3) { if (dut.sum == 8'd5) _finish(); else _stop(); }\n"
        "}\n",
        encoding="utf-8",
        newline="\n",
    )
    (suite / "tests" / "tb_group2.nsx").write_text(
        "declare Tb3Mid simulation { output ok; }\n"
        "module Tb3Mid {\n"
        "    CoreA dut;\n"
        "    reg c[5] = 5'd0;\n"
        "    dut.x = 8'd10;\n"
        "    c := c + 5'd1;\n"
        "    ok = (c == 5'd15);\n"
        "    if (c == 5'd15) { if (dut.y == 8'd21) _finish(); else _stop(); }\n"
        "}\n"
        "declare Tb4Quick simulation { output ok; }\n"
        "module Tb4Quick {\n"
        "    CoreA dut;\n"
        "    reg c[4] = 4'd0;\n"
        "    dut.x = 8'd0;\n"
        "    c := c + 4'd1;\n"
        "    ok = (c == 4'd2);\n"
        "    if (c == 4'd2) { if (dut.y == 8'd1) _finish(); else _stop(); }\n"
        "}\n"
        "declare Tb5End simulation { output ok; }\n"
        "module Tb5End {\n"
        "    CoreB dut;\n"
        "    reg c[4] = 4'd0;\n"
        "    dut.a = 8'd7;\n"
        "    dut.b = 8'd3;\n"
        "    c := c + 4'd1;\n"
        "    ok = (c == 4'd8);\n"
        "    if (c == 4'd8) { if (dut.sum == 8'd18) _finish(); else _stop(); }\n"
        "}\n",
        encoding="utf-8",
        newline="\n",
    )

    expected_order = ["Tb1Slow", "Tb2Quick", "Tb3Mid", "Tb4Quick", "Tb5End"]

    # Measure single-project execution latency & verify deterministic order across -j 4 runs
    t0 = time.perf_counter()
    r_par = _invoke_nsx(nsx_bin, ["test", "-j", "4", "--json"], cwd=suite)
    elapsed_ms = (time.perf_counter() - t0) * 1000.0
    assert r_par.returncode == 0, r_par.stderr
    rep_par = json.loads(r_par.stdout)
    assert rep_par["passed"] is True
    assert rep_par["total"] == 5 and rep_par["passed_count"] == 5 and rep_par["failed_count"] == 0
    assert rep_par["jobs"] == 4
    assert [t["module"] for t in rep_par["tests"]] == expected_order
    # Generous CI wall-clock upper bound while recording in-process engine duration_ms
    assert rep_par["duration_ms"] < 2000 and elapsed_ms < 5000.0

    # Human summary output preserves exact declaration order
    r_hum = _invoke_nsx(nsx_bin, ["test", "--jobs=4"], cwd=suite / "src")
    assert r_hum.returncode == 0, r_hum.stderr
    positions = [r_hum.stdout.index(name) for name in expected_order]
    assert positions == sorted(positions), r_hum.stdout
    assert "5 passed, 0 failed, 5 total" in r_hum.stdout

    # Now add 3 failing testbenches: _stop failure, infinite loop (MaxCycles timeout), and MemHazard
    (suite / "tests" / "tb_failures.nsx").write_text(
        "declare TbFailStop simulation { output bad; }\n"
        "module TbFailStop {\n"
        "    reg k[3] = 3'd0;\n"
        "    k := k + 3'd1;\n"
        "    bad = (k == 3'd2);\n"
        "    if (k == 3'd2) {\n"
        '        _display("assertion mismatch at k=%d", k);\n'
        "        _stop();\n"
        "    }\n"
        "}\n"
        "declare TbFailLoopTimeout simulation { output spin; }\n"
        "module TbFailLoopTimeout {\n"
        "    reg cnt[8] = 8'd0;\n"
        "    cnt := cnt + 8'd1;\n"
        "    spin = cnt[0];\n"
        "}\n"
        "declare TbFailMemHazard simulation { output hz; }\n"
        "module TbFailMemHazard {\n"
        "    mem ram[4][8];\n"
        "    reg go1 = 1'b0;\n"
        "    reg go2 = 1'b0;\n"
        "    go1 := 1'b1;\n"
        "    go2 := 1'b1;\n"
        "    hz = go1 & go2;\n"
        "    if (go1) ram[2'd1] := 8'hAA;\n"
        "    if (go2) ram[2'd1] := 8'h55;\n"
        "}\n",
        encoding="utf-8",
        newline="\n",
    )
    (suite / "nsx.toml").write_text(
        '[package]\nname = "suite_proj"\n'
        '[build]\nsources = ["src/core_a.nsx", "src/core_b.nsx"]\ntop = "CoreB"\n'
        '[test]\nsources = ["tests/tb_group1.nsx", "tests/tb_group2.nsx", "tests/tb_failures.nsx"]\n'
        '[dependencies]\nmath_dep = { path = "../math_dep" }\n',
        encoding="utf-8",
        newline="\n",
    )

    # Full run with --max-cycles 25: Tb1Slow (needs 40 cycles) + 3 explicit failure TBs fail, 4 quick/mid TBs pass!
    r_mix = _invoke_nsx(nsx_bin, ["test", "-j4", "--max-cycles", "25", "--json"], cwd=suite)
    assert r_mix.returncode == 1
    rep_mix = json.loads(r_mix.stdout)
    assert rep_mix["passed"] is False
    assert rep_mix["total"] == 8
    assert rep_mix["passed_count"] == 4
    assert rep_mix["failed_count"] == 4
    by_mod = {t["module"]: t for t in rep_mix["tests"]}
    assert by_mod["Tb2Quick"]["passed"] is True and by_mod["Tb2Quick"]["stop_reason"] == "finish"
    assert by_mod["Tb1Slow"]["passed"] is False and by_mod["Tb1Slow"]["stop_reason"] == "max_cycles"
    assert by_mod["TbFailLoopTimeout"]["passed"] is False and by_mod["TbFailLoopTimeout"]["stop_reason"] == "max_cycles"
    assert by_mod["TbFailStop"]["passed"] is False and by_mod["TbFailStop"]["stop_reason"] == "stop"
    assert "assertion mismatch at k=2" in by_mod["TbFailStop"]["stdout"]
    assert by_mod["TbFailMemHazard"]["passed"] is False and by_mod["TbFailMemHazard"]["stop_reason"] == "mem_hazard"
    assert by_mod["TbFailMemHazard"]["errors"]

    # Human text mode prints failure reason tags and captured stdout on failure
    r_mix_txt = _invoke_nsx(nsx_bin, ["test", "--max-cycles", "25"], cwd=suite)
    assert r_mix_txt.returncode == 1
    assert "FAIL  TbFailStop [STOP]" in r_mix_txt.stdout
    assert "assertion mismatch at k=2" in r_mix_txt.stdout
    assert "FAIL  TbFailLoopTimeout [TIMEOUT (MAX_CYCLES)]" in r_mix_txt.stdout
    assert "FAIL  TbFailMemHazard [MEM_HAZARD]" in r_mix_txt.stdout

    # --filter selecting only passing Quick subset -> exit 0
    r_quick = _invoke_nsx(nsx_bin, ["test", "--filter", "Quick", "--json"], cwd=suite)
    assert r_quick.returncode == 0, r_quick.stderr
    rep_q = json.loads(r_quick.stdout)
    assert [t["module"] for t in rep_q["tests"]] == ["Tb2Quick", "Tb4Quick"]

    # --filter matching 0 simulation modules -> 0 tests run, exit 0
    r_zero = _invoke_nsx(nsx_bin, ["test", "--filter", "NonExistentPattern"], cwd=suite)
    assert r_zero.returncode == 0, r_zero.stderr
    assert "0 passed, 0 failed, 0 total" in r_zero.stdout

    # CLI option / manifest / compile error exit codes
    assert _invoke_nsx(nsx_bin, ["test", "-j", "0"], cwd=suite).returncode == 2
    assert _invoke_nsx(nsx_bin, ["test", "-j0"], cwd=suite).returncode == 2
    assert _invoke_nsx(nsx_bin, ["test", "--jobs", "-2"], cwd=suite).returncode == 2
    assert _invoke_nsx(nsx_bin, ["test", "--max-cycles", "abc"], cwd=suite).returncode == 2
    assert _invoke_nsx(nsx_bin, ["test", "--filter"], cwd=suite).returncode == 2
    assert _invoke_nsx(nsx_bin, ["test", "unexpected_file.nsx"], cwd=suite).returncode == 2

    empty_dir = work / "no_manifest_here"
    empty_dir.mkdir()
    assert _invoke_nsx(nsx_bin, ["test"], cwd=empty_dir).returncode == 2

    # Compile error in [test].sources -> exit 1 (and COMPILE_ERROR JSON when --json)
    (suite / "tests" / "tb_failures.nsx").write_text(
        "declare BrokenTb simulation { output x; }\nmodule BrokenTb { x = undeclared_var; }\n",
        encoding="utf-8",
        newline="\n",
    )
    r_comp_err = _invoke_nsx(nsx_bin, ["test", "--json"], cwd=suite)
    assert r_comp_err.returncode == 1
    ce_rep = json.loads(r_comp_err.stdout)
    assert ce_rep["passed"] is False and ce_rep["status"] == "COMPILE_ERROR"

    # Regression: [test].sources repeating a dependency source must NOT expose dependency W5001 in `nsx lint`
    lint_dep = work / "lint_dep_warn"
    (lint_dep / "src").mkdir(parents=True)
    (lint_dep / "nsx.toml").write_text(
        '[package]\nname = "lint_dep_warn"\n[build]\nsources = ["src/dep.nsx"]\n',
        encoding="utf-8",
        newline="\n",
    )
    (lint_dep / "src" / "dep.nsx").write_text(
        "declare DepWithUnused { input a; output y; }\n"
        "module DepWithUnused { wire unused_dep_wire; y = a; }\n",
        encoding="utf-8",
        newline="\n",
    )
    lint_root = work / "lint_root_pkg"
    (lint_root / "src").mkdir(parents=True)
    (lint_root / "nsx.toml").write_text(
        '[package]\nname = "lint_root_pkg"\n'
        '[build]\nsources = ["src/top.nsx"]\ntop = "RootClean"\n'
        '[test]\nsources = ["../lint_dep_warn/src/dep.nsx"]\n'
        '[dependencies]\nlint_dep_warn = { path = "../lint_dep_warn" }\n',
        encoding="utf-8",
        newline="\n",
    )
    (lint_root / "src" / "top.nsx").write_text(
        "declare RootClean { input x; output z; }\n"
        "module RootClean { DepWithUnused d; d.a = x; z = d.y; }\n",
        encoding="utf-8",
        newline="\n",
    )
    r_lint = _invoke_nsx(nsx_bin, ["lint", "--deny-warnings"], cwd=lint_root)
    assert r_lint.returncode == 0, r_lint.stderr
    assert "W5001" not in r_lint.stderr


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--nsx", type=Path, default=REPO_ROOT / "build" / "nsx")
    args = parser.parse_args()

    nsx_bin = args.nsx.resolve()
    assert nsx_bin.is_file(), f"nsx binary not found: {nsx_bin}"

    with tempfile.TemporaryDirectory(prefix="nsx_sim_test_e2e_") as td:
        work = Path(td)
        check_help_advertisement(nsx_bin, work)
        check_nsx_sim_manifest_and_direct_modes(nsx_bin, work)
        check_nsx_test_parallel_and_failure_modes(nsx_bin, work)

    print("[e2e] check_nsx_sim_test.py: ALL PASSED")
    return 0


if __name__ == "__main__":
    sys.exit(main())
