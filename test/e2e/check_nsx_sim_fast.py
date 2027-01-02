#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""E2E binary tests for `nsx sim --fast` and `nsx test --fast` Verilator cache driver (#166)."""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import shutil
import stat
import subprocess
import sys
import tempfile
import time

REPO_ROOT = Path(__file__).resolve().parents[2]


def call_nsx(
    nsx_bin: Path,
    sub_argv: list[str],
    cwd: Path,
    env: dict[str, str],
) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [str(nsx_bin), *sub_argv],
        cwd=cwd,
        env=env,
        capture_output=True,
        text=True,
    )


def list_cache_entries(base_dir: Path) -> dict[str, Path]:
    cache_root = base_dir / "target" / ".cache" / "fast-sim"
    if not cache_root.is_dir():
        return {}
    exe_leaf = "nsx_fast_sim.exe" if os.name == "nt" else "nsx_fast_sim"
    found: dict[str, Path] = {}
    for child in sorted(cache_root.iterdir()):
        if child.is_dir() and not child.name.startswith("."):
            assert len(child.name) == 64, f"Expected 64-char SHA-256 key, got {child.name}"
            bin_p = child / exe_leaf
            assert bin_p.is_file(), f"Missing cached binary {bin_p}"
            assert (child / "ready.ok").is_file(), f"Missing ready.ok in {child}"
            found[child.name] = bin_p
    return found


def parse_vcd_signal_final_values(vcd_text: str) -> dict[str, str]:
    """Extract final binary bit-strings for every named VCD variable inside module scopes."""
    code_to_names: dict[str, list[str]] = {}
    scope_stack: list[str] = []
    in_defs = True
    current_vals: dict[str, str] = {}

    for raw_ln in vcd_text.splitlines():
        ln = raw_ln.strip()
        if not ln:
            continue
        if in_defs:
            if ln.startswith("$scope "):
                parts = ln.split()
                if len(parts) >= 3:
                    scope_stack.append(parts[2])
            elif ln.startswith("$upscope"):
                if scope_stack:
                    scope_stack.pop()
            elif ln.startswith("$var "):
                parts = ln.split()
                if len(parts) >= 5 and parts[1] != "string":
                    if scope_stack and scope_stack[0] != "$rootio":
                        width = int(parts[2])
                        code = parts[3]
                        ident = parts[4]
                        code_to_names.setdefault(code, []).append((ident, width))
            elif ln.startswith("$enddefinitions"):
                in_defs = False
            continue

        if ln.startswith(("#", "$")):
            continue
        if ln[0] in ("b", "B"):
            sp = ln.split()
            if len(sp) == 2:
                current_vals[sp[1]] = sp[0][1:]
        elif ln[0] in ("0", "1", "x", "z", "X", "Z"):
            current_vals[ln[1:].strip()] = ln[0].lower()

    named_final: dict[str, str] = {}
    for code, entries in code_to_names.items():
        if code not in current_vals:
            continue
        raw_bits = current_vals[code]
        for ident, width in entries:
            padded = raw_bits.rjust(width, "0") if set(raw_bits) <= {"0", "1"} else raw_bits
            named_final[ident] = padded
    return named_final


def verify_platform_independent_cli_rejections(
    nsx_bin: Path,
    nsxc_bin: Path,
    work: Path,
) -> None:
    """Verify exit-code-2 validation even on machines where Verilator is not installed."""
    env = os.environ.copy()
    env["NSXC"] = str(nsxc_bin)

    proj = work / "err_checks"
    (proj / "src").mkdir(parents=True)
    (proj / "src" / "m.nsx").write_text(
        "declare M simulation { output q; }\nmodule M { q = 1'b1; _finish(); }\n",
        encoding="utf-8",
    )
    (proj / "nsx.toml").write_text(
        '[package]\nname = "err_checks"\n[build]\nsources = ["src/m.nsx"]\n',
        encoding="utf-8",
    )

    missing_bin = str(work / "definitely_missing_verilator")
    # 1. --fast with missing --verilator executable or directory -> exit 2
    for sub in ("sim", "test"):
        r_miss = call_nsx(nsx_bin, [sub, "--fast", "--verilator", missing_bin], proj, env)
        assert r_miss.returncode == 2 and "not found" in r_miss.stderr, r_miss.stderr
        r_dir = call_nsx(nsx_bin, [sub, "--fast", f"--verilator={proj}"], proj, env)
        assert r_dir.returncode == 2 and r_dir.stderr.strip(), r_dir.stderr
        # 2. --verilator without --fast -> exit 2
        r_nofast = call_nsx(nsx_bin, [sub, "--verilator", missing_bin], proj, env)
        assert r_nofast.returncode == 2 and "--fast" in r_nofast.stderr, r_nofast.stderr
        # 3. Missing argument after --verilator -> exit 2
        r_noarg = call_nsx(nsx_bin, [sub, "--fast", "--verilator"], proj, env)
        assert r_noarg.returncode == 2 and r_noarg.stderr.strip(), r_noarg.stderr

    # 4. --fast combined with --coverage / --coverage-json -> exit 2
    r_cov = call_nsx(nsx_bin, ["test", "--fast", "--coverage"], proj, env)
    assert r_cov.returncode == 2 and "--coverage" in r_cov.stderr, r_cov.stderr
    r_covj = call_nsx(
        nsx_bin, ["test", "--fast", "--coverage-json", str(work / "cov.json")], proj, env
    )
    assert r_covj.returncode == 2 and "--coverage" in r_covj.stderr, r_covj.stderr

    # 5. NSX_VERILATOR pointing to nonexistent path -> exit 2
    bad_env = env.copy()
    bad_env["NSX_VERILATOR"] = missing_bin
    r_env = call_nsx(nsx_bin, ["sim", "--fast"], proj, bad_env)
    assert r_env.returncode == 2 and "NSX_VERILATOR" in r_env.stderr, r_env.stderr

    # 6. Empty PATH without --verilator or NSX_VERILATOR -> exit 2 with clear diagnostic
    empty_path_env = env.copy()
    empty_path_env.pop("NSX_VERILATOR", None)
    empty_path_env["PATH"] = str(work / "empty_bin_dir")
    r_nopath = call_nsx(nsx_bin, ["sim", "--fast"], proj, empty_path_env)
    assert r_nopath.returncode == 2 and "verilator" in r_nopath.stderr.lower(), r_nopath.stderr


def verify_sim_fast_parity_and_caching(
    nsx_bin: Path,
    verilator_bin: Path,
    base_env: dict[str, str],
    work: Path,
) -> None:
    """Verify cache miss/hit, mtime invariance, VCD/JSON parity, and invalidation triggers."""
    env = base_env.copy()
    env["NSX_VERILATOR"] = str(verilator_bin)

    # Direct-file mode (without nsx.toml): cache under <cwd>/target/.cache/fast-sim/<sha256>/
    direct_dir = work / "direct_workspace"
    direct_dir.mkdir(parents=True)
    hdr_p = direct_dir / "step_cfg.nsxh"
    mem_p = direct_dir / "seed.mem"
    dut_p = direct_dir / "accum_tb.nsx"

    hdr_p.write_text("#ifndef STEP_DELTA\n#define STEP_DELTA 8'd4\n#endif\n", encoding="utf-8")
    mem_p.write_text("0A\n14\n1E\n28\n", encoding="utf-8")
    dut_p.write_text(
        '#include "step_cfg.nsxh"\n'
        "declare RomStepper {\n"
        "    input idx[2];\n"
        "    output val_o[8];\n"
        "}\n"
        "module RomStepper {\n"
        "    mem rom[4][8];\n"
        "    reg acc[8] = 8'd1;\n"
        '    _readmemh("seed.mem", rom);\n'
        "    acc := acc + rom[idx] + STEP_DELTA;\n"
        "    val_o = acc;\n"
        "}\n"
        "declare TbRomStepper simulation {\n"
        "    output done_o;\n"
        "    output cur_o[8];\n"
        "}\n"
        "module TbRomStepper {\n"
        "    RomStepper dut;\n"
        "    reg cyc[4] = 4'd0;\n"
        "    dut.idx = cyc[1:0];\n"
        "    cyc := cyc + 4'd1;\n"
        "    cur_o = dut.val_o;\n"
        "    done_o = (cyc == 4'd3);\n"
        '    _display("c=%d v=%d", cyc, dut.val_o);\n'
        "    if (cyc == 4'd3) {\n"
        '        _finish("DONE_STEPPER");\n'
        "    }\n"
        "}\n",
        encoding="utf-8",
    )

    ref_vcd = work / "ref_direct.vcd"
    fast_vcd = work / "fast_direct.vcd"
    r_ref = call_nsx(
        nsx_bin,
        ["sim", "--wave", str(ref_vcd), "--json", str(dut_p)],
        direct_dir,
        env,
    )
    r_fast = call_nsx(
        nsx_bin,
        ["sim", "--fast", "--wave", str(fast_vcd), "--json", str(dut_p)],
        direct_dir,
        env,
    )
    assert r_ref.returncode == 0, r_ref.stderr
    assert r_fast.returncode == 0, r_fast.stderr

    j_ref = json.loads(r_ref.stdout)
    j_fast = json.loads(r_fast.stdout)
    for key in (
        "schema_version",
        "module",
        "passed",
        "stop_reason",
        "cycles_executed",
        "stdout",
        "warnings",
        "errors",
        "final_samples",
        "scripted_samples",
        "events",
    ):
        assert j_fast[key] == j_ref[key], f"Mismatch in --json[{key!r}]: {j_fast[key]} != {j_ref[key]}"

    vcd_ref_sigs = parse_vcd_signal_final_values(ref_vcd.read_text(encoding="utf-8"))
    vcd_fast_sigs = parse_vcd_signal_final_values(fast_vcd.read_text(encoding="utf-8"))
    for port_nm in ("done_o", "cur_o", "cyc"):
        assert vcd_fast_sigs[port_nm] == vcd_ref_sigs[port_nm], (
            f"VCD mismatch for {port_nm}: {vcd_fast_sigs} vs {vcd_ref_sigs}"
        )

    entries_1 = list_cache_entries(direct_dir)
    assert len(entries_1) == 1
    first_key, first_bin = next(iter(entries_1.items()))
    first_stat = first_bin.stat()

    # Second run with DIFFERENT --max-cycles, --reset-cycles, and --wave (.json) MUST hit cache!
    time.sleep(0.02)
    fast_wjson = work / "fast_hit.wave.json"
    ref_wjson = work / "ref_hit.wave.json"
    r_hit = call_nsx(
        nsx_bin,
        [
            "sim",
            "--fast",
            "--max-cycles",
            "250",
            "--reset-cycles",
            "2",
            "--wave",
            str(fast_wjson),
            str(dut_p),
        ],
        direct_dir,
        env,
    )
    r_ref2 = call_nsx(
        nsx_bin,
        ["sim", "--max-cycles", "250", "--reset-cycles", "2", "--wave", str(ref_wjson), str(dut_p)],
        direct_dir,
        env,
    )
    assert r_hit.returncode == 0 and r_hit.stdout == r_ref2.stdout
    wj_fast = json.loads(fast_wjson.read_text(encoding="utf-8"))
    wj_ref = json.loads(ref_wjson.read_text(encoding="utf-8"))
    assert wj_fast["module"] == wj_ref["module"] and wj_fast["num_samples"] == wj_ref["num_samples"]

    entries_after_hit = list_cache_entries(direct_dir)
    assert list(entries_after_hit.keys()) == [first_key]
    after_stat = first_bin.stat()
    assert after_stat.st_mtime_ns == first_stat.st_mtime_ns, "Cached binary was unexpectedly rebuilt!"
    assert after_stat.st_ino == first_stat.st_ino

    # Also verify --top RomStepper with --sim-stim hits its own module key and caches across stim changes
    stim1 = work / "s1.stim"
    stim1.write_text("reset_on\ntick 1\nreset_off\ndrive idx=2'd2\ntick 1\nsample val_o\n", encoding="utf-8")
    r_st_fast = call_nsx(
        nsx_bin,
        ["sim", "--fast", "--top", "RomStepper", "--sim-stim", str(stim1), "--json", str(dut_p)],
        direct_dir,
        env,
    )
    r_st_ref = call_nsx(
        nsx_bin,
        ["sim", "--top", "RomStepper", "--sim-stim", str(stim1), "--json", str(dut_p)],
        direct_dir,
        env,
    )
    assert r_st_fast.returncode == 0 and json.loads(r_st_fast.stdout) == json.loads(r_st_ref.stdout)
    entries_2 = list_cache_entries(direct_dir)
    assert len(entries_2) == 2
    dut_key = next(k for k in entries_2 if k != first_key)
    dut_mtime = entries_2[dut_key].stat().st_mtime_ns

    stim2 = work / "s2.stim"
    stim2.write_text("reset_on\ntick 1\nreset_off\ndrive idx=2'd3\ntick 2\nsample val_o\n", encoding="utf-8")
    r_st2_fast = call_nsx(
        nsx_bin,
        ["sim", "--fast", "--top", "RomStepper", "--sim-stim", str(stim2), "--json", str(dut_p)],
        direct_dir,
        env,
    )
    r_st2_ref = call_nsx(
        nsx_bin,
        ["sim", "--top", "RomStepper", "--sim-stim", str(stim2), "--json", str(dut_p)],
        direct_dir,
        env,
    )
    assert r_st2_fast.returncode == 0 and json.loads(r_st2_fast.stdout) == json.loads(r_st2_ref.stdout)
    assert entries_2[dut_key].stat().st_mtime_ns == dut_mtime

    # Cache invalidation 1: -D macro change -> cache miss & updated output
    r_macro_fast = call_nsx(
        nsx_bin,
        ["sim", "--fast", "-DSTEP_DELTA=8'd20", "--json", str(dut_p)],
        direct_dir,
        env,
    )
    r_macro_ref = call_nsx(
        nsx_bin,
        ["sim", "-DSTEP_DELTA=8'd20", "--json", str(dut_p)],
        direct_dir,
        env,
    )
    assert r_macro_fast.returncode == 0
    assert json.loads(r_macro_fast.stdout) == json.loads(r_macro_ref.stdout)
    assert json.loads(r_macro_fast.stdout)["final_samples"]["cur_o"] != j_fast["final_samples"]["cur_o"]
    assert len(list_cache_entries(direct_dir)) == 3

    # Cache invalidation 2: --reset-polarity active-low -> cache miss & active-low reset parity
    r_pol_fast = call_nsx(
        nsx_bin,
        ["sim", "--fast", "--reset-polarity", "active-low", "--json", str(dut_p)],
        direct_dir,
        env,
    )
    r_pol_ref = call_nsx(
        nsx_bin,
        ["sim", "--reset-polarity", "active-low", "--json", str(dut_p)],
        direct_dir,
        env,
    )
    assert r_pol_fast.returncode == 0
    assert json.loads(r_pol_fast.stdout) == json.loads(r_pol_ref.stdout)
    assert len(list_cache_entries(direct_dir)) == 4

    # Cache invalidation 3: modifying _readmemh file and .nsx source -> cache misses & updated results
    mem_p.write_text("01\n02\n03\n04\n", encoding="utf-8")
    r_mem_fast = call_nsx(nsx_bin, ["sim", "--fast", "--json", str(dut_p)], direct_dir, env)
    r_mem_ref = call_nsx(nsx_bin, ["sim", "--json", str(dut_p)], direct_dir, env)
    assert r_mem_fast.returncode == 0 and json.loads(r_mem_fast.stdout) == json.loads(r_mem_ref.stdout)
    assert len(list_cache_entries(direct_dir)) == 5

    dut_p.write_text(
        dut_p.read_text(encoding="utf-8").replace("reg acc[8] = 8'd1;", "reg acc[8] = 8'd50;"),
        encoding="utf-8",
    )
    r_src_fast = call_nsx(nsx_bin, ["sim", "--fast", "--json", str(dut_p)], direct_dir, env)
    r_src_ref = call_nsx(nsx_bin, ["sim", "--json", str(dut_p)], direct_dir, env)
    assert r_src_fast.returncode == 0 and json.loads(r_src_fast.stdout) == json.loads(r_src_ref.stdout)
    assert len(list_cache_entries(direct_dir)) == 6


def verify_parallel_test_fast_parity(
    nsx_bin: Path,
    verilator_bin: Path,
    base_env: dict[str, str],
    work: Path,
) -> None:
    """Verify `nsx test -j 2 --fast` parallel execution across pass, _stop, timeout, and mem_hazard."""
    env = base_env.copy()

    dep = work / "helper_dep"
    (dep / "src").mkdir(parents=True)
    (dep / "nsx.toml").write_text(
        '[package]\nname = "helper_dep"\n[build]\nsources = ["src/mul2.nsx"]\n',
        encoding="utf-8",
    )
    (dep / "src" / "mul2.nsx").write_text(
        "declare Mul2 { input x[16]; output y[16]; }\n"
        "module Mul2 { y = x << 1; }\n"
        "declare IgnoredDepTb simulation { output z; }\n"
        "module IgnoredDepTb { z = 1'b0; _stop(); }\n",
        encoding="utf-8",
    )

    pkg = work / "parallel_suite"
    (pkg / "src").mkdir(parents=True)
    (pkg / "tests").mkdir(parents=True)
    (pkg / "nsx.toml").write_text(
        '[package]\nname = "parallel_suite"\n'
        '[build]\nsources = ["src/pipe.nsx"]\ntop = "WidePipe"\n'
        'options = ["--reset-polarity", "active-low"]\n'
        '[test]\nsources = ["tests/tb_suite.nsx"]\n'
        '[dependencies]\nhelper_dep = { path = "../helper_dep" }\n',
        encoding="utf-8",
    )
    (pkg / "src" / "pipe.nsx").write_text(
        "declare WidePipe { input a[16], b[128]; output sum16[16], wide_out[128]; }\n"
        "module WidePipe {\n"
        "    Mul2 m;\n"
        "    reg r16[16] = 16'd0;\n"
        "    reg rw[128] = 128'd0;\n"
        "    m.x = a;\n"
        "    r16 := r16 + m.y;\n"
        "    rw := b + {112'd0, r16};\n"
        "    sum16 = r16;\n"
        "    wide_out = rw;\n"
        "}\n",
        encoding="utf-8",
    )
    (pkg / "tests" / "tb_suite.nsx").write_text(
        "declare TbPassA simulation { output ok; }\n"
        "module TbPassA {\n"
        "    WidePipe p;\n"
        "    reg k[4] = 4'd0;\n"
        "    p.a = 16'd7;\n"
        "    p.b = 128'h10000000000000000000000000000000;\n"
        "    k := k + 4'd1;\n"
        "    ok = (k == 4'd4);\n"
        "    if (k == 4'd4) {\n"
        '        _display("passA=%d", p.sum16);\n'
        "        if (p.sum16 == 16'd56) _finish(); else _stop();\n"
        "    }\n"
        "}\n"
        "declare TbPassB simulation { output ok; }\n"
        "module TbPassB {\n"
        "    WidePipe p;\n"
        "    reg k[4] = 4'd0;\n"
        "    p.a = 16'd3;\n"
        "    p.b = 128'd10;\n"
        "    k := k + 4'd1;\n"
        "    ok = (k == 4'd2);\n"
        "    if (k == 4'd2) {\n"
        "        if (p.wide_out == 128'd16) _finish(); else _stop();\n"
        "    }\n"
        "}\n"
        "declare TbFailStop simulation { output bad; }\n"
        "module TbFailStop {\n"
        "    reg k[3] = 3'd0;\n"
        "    k := k + 3'd1;\n"
        "    bad = (k == 3'd2);\n"
        "    if (k == 3'd2) {\n"
        '        _display("boom_stop=%d", k);\n'
        "        _stop();\n"
        "    }\n"
        "}\n"
        "declare TbFailTimeout simulation { output spin; }\n"
        "module TbFailTimeout {\n"
        "    reg c[8] = 8'd0;\n"
        "    c := c + 8'd1;\n"
        "    spin = c[0];\n"
        "}\n"
        "declare TbFailHazard simulation { output h; }\n"
        "module TbFailHazard {\n"
        "    mem ram[4][8];\n"
        "    reg en = 1'b0;\n"
        "    en := 1'b1;\n"
        "    h = en;\n"
        "    if (en) ram[2'd2] := 8'h11;\n"
        "    if (en) ram[2'd2] := 8'h22;\n"
        "}\n",
        encoding="utf-8",
    )

    # 1. Passing subset (--filter TbPass) with -j 2 --fast
    r_pass_fast = call_nsx(
        nsx_bin,
        ["test", "-j", "2", "--filter", "TbPass", "--fast", "--verilator", str(verilator_bin), "--json"],
        pkg / "src",
        env,
    )
    r_pass_ref = call_nsx(
        nsx_bin,
        ["test", "-j", "2", "--filter", "TbPass", "--json"],
        pkg / "src",
        env,
    )
    assert r_pass_fast.returncode == 0, r_pass_fast.stderr
    assert r_pass_ref.returncode == 0, r_pass_ref.stderr
    jp_fast = json.loads(r_pass_fast.stdout)
    jp_ref = json.loads(r_pass_ref.stdout)
    assert jp_fast["passed"] is True and jp_fast["total"] == 2
    for tf, tr in zip(jp_fast["tests"], jp_ref["tests"]):
        for fld in ("module", "passed", "status", "stop_reason", "cycles_executed", "stdout"):
            assert tf[fld] == tr[fld], f"{fld}: {tf} vs {tr}"

    # 2. Full mixed suite (2 pass + 3 fail: stop, max_cycles, mem_hazard) with -j 2 --fast
    r_all_fast = call_nsx(
        nsx_bin,
        ["test", "-j", "2", "--max-cycles", "12", "--fast", "--verilator", str(verilator_bin), "--json"],
        pkg,
        env,
    )
    r_all_ref = call_nsx(
        nsx_bin,
        ["test", "-j", "2", "--max-cycles", "12", "--json"],
        pkg,
        env,
    )
    assert r_all_fast.returncode == 1
    assert r_all_ref.returncode == 1
    ja_fast = json.loads(r_all_fast.stdout)
    ja_ref = json.loads(r_all_ref.stdout)
    for k in ("schema_version", "passed", "total", "passed_count", "failed_count", "max_cycles", "jobs"):
        assert ja_fast[k] == ja_ref[k], f"Summary mismatch on {k}: {ja_fast} vs {ja_ref}"
    for tf, tr in zip(ja_fast["tests"], ja_ref["tests"]):
        for fld in ("module", "passed", "status", "stop_reason", "cycles_executed", "stdout", "warnings", "errors"):
            assert tf[fld] == tr[fld], f"Test {tf['module']} mismatch on {fld}: {tf} vs {tr}"

    # 3. Verify all 5 testbench binaries are cached under <pkg>/target/.cache/fast-sim/ and reused
    entries_before = list_cache_entries(pkg)
    assert len(entries_before) == 5
    mtimes_before = {k: p.stat().st_mtime_ns for k, p in entries_before.items()}
    time.sleep(0.02)
    r_all_hit = call_nsx(
        nsx_bin,
        ["test", "-j", "2", "--max-cycles", "15", "--fast", "--verilator", str(verilator_bin)],
        pkg,
        env,
    )
    assert r_all_hit.returncode == 1
    assert "FAIL  TbFailStop [STOP]" in r_all_hit.stdout
    assert "boom_stop=2" in r_all_hit.stdout
    assert "FAIL  TbFailTimeout [TIMEOUT (MAX_CYCLES)]" in r_all_hit.stdout
    assert "FAIL  TbFailHazard [MEM_HAZARD]" in r_all_hit.stdout
    entries_after = list_cache_entries(pkg)
    assert {k: p.stat().st_mtime_ns for k, p in entries_after.items()} == mtimes_before

    # 4. Legacy NSL (--compat nsl / .nsl) preserves Verilog width-padded $display formatting
    nsl_dir = work / "nsl_fmt"
    nsl_dir.mkdir(parents=True, exist_ok=True)
    nsl_p = nsl_dir / "tut_fmt.nsl"
    nsl_p.write_text(
        "declare tut_fmt simulation {}\n"
        "module tut_fmt {\n"
        "    reg v[8] = 0;\n"
        '    _display("Value = %d, Hex = %x", v, v);\n'
        "    _finish();\n"
        "}\n",
        encoding="utf-8",
    )
    r_nsl_fast = call_nsx(
        nsx_bin,
        ["sim", "--fast", "--verilator", str(verilator_bin), str(nsl_p)],
        nsl_dir,
        env,
    )
    assert r_nsl_fast.returncode == 0, r_nsl_fast.stderr
    assert "Value =   0, Hex = 00" in r_nsl_fast.stdout, r_nsl_fast.stdout


def assert_fast_matches_ref_json(
    nsx_bin: Path,
    common_args: list[str],
    cwd: Path,
    env: dict[str, str],
    expected_rc: int = 0,
) -> dict:
    r_fast = call_nsx(nsx_bin, ["sim", "--fast", "--json", *common_args], cwd, env)
    r_ref = call_nsx(nsx_bin, ["sim", "--json", *common_args], cwd, env)
    assert r_fast.returncode == expected_rc, f"fast rc={r_fast.returncode}: {r_fast.stderr}"
    assert r_ref.returncode == expected_rc, f"ref rc={r_ref.returncode}: {r_ref.stderr}"
    j_fast = json.loads(r_fast.stdout)
    j_ref = json.loads(r_ref.stdout)
    assert j_fast == j_ref, f"Fast/ref JSON mismatch:\nFAST={j_fast}\nREF={j_ref}"
    return j_fast


def verify_adapter_and_cli_skip_regressions(
    nsx_bin: Path,
    nsxc_bin: Path,
    work: Path,
) -> None:
    """Verify check_cli skip reporting and nsx_sim_adapter relative/failure handling."""
    # 1. check_cli.py raises _SkipCliCase instead of returning PASS when Verilator/firtool missing
    skip_probe = (
        "import importlib.util, pathlib, sys\n"
        f"spec = importlib.util.spec_from_file_location('cc', {str(REPO_ROOT / 'specs/tools/check_cli.py')!r})\n"
        "mod = importlib.util.module_from_spec(spec)\n"
        "spec.loader.exec_module(mod)\n"
        "mod._locate_cli_verilator_and_firtool = lambda _p: ('', '')\n"
        "try:\n"
        f"    mod.test_nsx_sim_and_test_fast_verilator(pathlib.Path({str(nsx_bin)!r}), pathlib.Path({str(nsxc_bin)!r}))\n"
        "except mod._SkipCliCase as ex:\n"
        "    assert 'verilator' in str(ex) and 'firtool' in str(ex), str(ex)\n"
        "    sys.exit(0)\n"
        "sys.exit(1)\n"
    )
    r_skip = subprocess.run(
        [sys.executable, "-c", skip_probe],
        cwd=REPO_ROOT,
        capture_output=True,
        text=True,
    )
    assert r_skip.returncode == 0, r_skip.stderr

    # 2. nsx_sim_adapter.py resolves relative NSX_SIM_ADAPTER_BIN before changing to tmp_dir
    adapter_py = REPO_ROOT / "specs" / "tools" / "nsx_sim_adapter.py"
    rel_driver = os.path.relpath(nsxc_bin, REPO_ROOT)
    ad_env = os.environ.copy()
    ad_env["NSX_SIM_ADAPTER_BIN"] = rel_driver
    ok_req = json.dumps(
        {
            "source": "declare P { input a[4]; output y[4]; }\nmodule P { y = a; }\n",
            "observe": ["samples"],
            "actions": [
                {"op": "drive", "signals": {"a": 9}},
                {"op": "sample", "signals": ["y"]},
            ],
        }
    )
    r_rel = subprocess.run(
        [sys.executable, str(adapter_py)],
        input=ok_req + "\n",
        cwd=REPO_ROOT,
        env=ad_env,
        capture_output=True,
        text=True,
    )
    assert r_rel.returncode == 0, r_rel.stderr
    rel_rep = json.loads(r_rel.stdout)
    assert rel_rep["status"] == "accept" and rel_rep["samples"] == [{"y": 9}], rel_rep

    # 3. nsx_sim_adapter.py rejects abnormal/signal/non-diagnostic exits and keeps error rejections
    if os.name != "nt":
        fake_drv = work / "fake_sim_driver.py"
        fake_drv.write_text(
            f"#!{sys.executable}\n"
            "import json, os, pathlib, signal, sys\n"
            "mode = os.environ['FAKE_DRV_MODE']\n"
            "argv = sys.argv[1:]\n"
            "diag_p = pathlib.Path(argv[argv.index('--diagnostics-json') + 1])\n"
            "sim_p = pathlib.Path(argv[argv.index('--sim-json') + 1]) if '--sim-json' in argv else None\n"
            "if mode == 'crash_no_diag':\n"
            "    os.kill(os.getpid(), signal.SIGABRT)\n"
            "if mode == 'exit_no_diag':\n"
            "    sys.exit(1)\n"
            "if mode == 'signal_after_sim_json':\n"
            "    diag_p.write_text('[]', encoding='utf-8')\n"
            "    if sim_p:\n"
            "        sim_p.write_text(json.dumps({'scripted_samples': [], 'events': []}), encoding='utf-8')\n"
            "    os.kill(os.getpid(), signal.SIGTERM)\n"
            "if mode == 'compile_reject':\n"
            "    diag_p.write_text(json.dumps([{'code': 'E1001', 'severity': 'error', 'file': 'in.nsx', 'line': 1, 'column': 1, 'reason': 'bad', 'stage': 'parse'}]), encoding='utf-8')\n"
            "    sys.exit(1)\n"
            "if mode == 'normal_sim_stop':\n"
            "    diag_p.write_text('[]', encoding='utf-8')\n"
            "    sim_p.write_text(json.dumps({'scripted_samples': [{'y': {'bin': '0001'}}], 'events': [{'cycle': 1, 'kind': 'stop', 'text': ''}]}), encoding='utf-8')\n"
            "    sys.exit(1)\n",
            encoding="utf-8",
        )
        fake_drv.chmod(0o700)

        check_req = json.dumps({"source": "declare P { output y; }\nmodule P { y = 1'b0; }\n"})
        for fail_mode, payload in (
            ("crash_no_diag", check_req),
            ("exit_no_diag", check_req),
            ("signal_after_sim_json", ok_req),
        ):
            f_env = os.environ.copy()
            f_env["NSX_SIM_ADAPTER_BIN"] = str(fake_drv)
            f_env["FAKE_DRV_MODE"] = fail_mode
            rf = subprocess.run(
                [sys.executable, str(adapter_py)],
                input=payload + "\n",
                cwd=REPO_ROOT,
                env=f_env,
                capture_output=True,
                text=True,
            )
            assert rf.returncode == 1, f"Expected adapter failure for {fail_mode}, got {rf.stdout}"

        rej_env = os.environ.copy()
        rej_env["NSX_SIM_ADAPTER_BIN"] = str(fake_drv)
        rej_env["FAKE_DRV_MODE"] = "compile_reject"
        r_rej = subprocess.run(
            [sys.executable, str(adapter_py)],
            input=check_req + "\n",
            cwd=REPO_ROOT,
            env=rej_env,
            capture_output=True,
            text=True,
        )
        assert r_rej.returncode == 0 and json.loads(r_rej.stdout)["status"] == "reject"

        stop_env = os.environ.copy()
        stop_env["NSX_SIM_ADAPTER_BIN"] = str(fake_drv)
        stop_env["FAKE_DRV_MODE"] = "normal_sim_stop"
        r_stop = subprocess.run(
            [sys.executable, str(adapter_py)],
            input=ok_req + "\n",
            cwd=REPO_ROOT,
            env=stop_env,
            capture_output=True,
            text=True,
        )
        assert r_stop.returncode == 0 and json.loads(r_stop.stdout)["status"] == "accept"


def verify_fast_sim_semantics_and_security_regressions(
    nsx_bin: Path,
    nsxc_bin: Path,
    verilator_bin: Path,
    base_env: dict[str, str],
    work: Path,
) -> None:
    """Verify X/Z stimulus, _stop halting, clock edges, monitor/task events, firtool key, and private cache."""
    env = base_env.copy()
    env["NSX_VERILATOR"] = str(verilator_bin)
    sem_dir = work / "sem_regressions"
    sem_dir.mkdir(parents=True, exist_ok=True)

    # 1. Four-state X/Z stimulus bits are preserved (never silently converted to zero)
    xz_src = sem_dir / "pass_xz.nsx"
    xz_src.write_text(
        "declare PassXZ { input a[4]; output y[4]; }\n"
        "module PassXZ { y = a; }\n",
        encoding="utf-8",
    )
    xz_stim = sem_dir / "pass_xz.stim"
    xz_stim.write_text(
        "drive a=x\nsample y\ndrive a=4'b10xz\nsample y\ndrive a=z\nsample y\n",
        encoding="utf-8",
    )
    j_xz = assert_fast_matches_ref_json(
        nsx_bin, ["--sim-stim", str(xz_stim), str(xz_src)], sem_dir, env
    )
    assert j_xz["scripted_samples"][0]["y"]["bin"] == "xxxx"
    assert j_xz["scripted_samples"][1]["y"]["bin"] == "10xz"
    assert j_xz["scripted_samples"][2]["y"]["bin"] == "zzzz"

    # 2. _stop prevents subsequent simulation tasks on the same edge
    stop_src = sem_dir / "stop_guard.nsx"
    stop_src.write_text(
        "declare TbStopGuard simulation { output q; }\n"
        "module TbStopGuard {\n"
        "    q = 1'b1;\n"
        '    _write("PRE;");\n'
        '    _stop("HALTED");\n'
        '    _display("AFTER_STOP");\n'
        '    _write("AFTER_WRITE");\n'
        "}\n",
        encoding="utf-8",
    )
    j_stop = assert_fast_matches_ref_json(
        nsx_bin, [str(stop_src)], sem_dir, env, expected_rc=1
    )
    assert "AFTER_STOP" not in j_stop["stdout"] and "AFTER_WRITE" not in j_stop["stdout"]
    assert [e["kind"] for e in j_stop["events"]] == ["write", "stop"], j_stop["events"]

    # 3. Explicit active-level clock drive before tick still generates an active edge & preserves clock input
    clk_src = sem_dir / "clk_drive_tick.nsx"
    clk_src.write_text(
        "declare ClkDriveTick { output cnt[4]; output clk_echo; }\n"
        "module ClkDriveTick {\n"
        "    reg c[4] = 4'd0;\n"
        "    c := c + 4'd1;\n"
        "    cnt = c;\n"
        "    clk_echo = m_clock;\n"
        "}\n",
        encoding="utf-8",
    )
    clk_stim = sem_dir / "clk_drive_tick.stim"
    clk_stim.write_text(
        "reset_on\ntick 1\nreset_off\n"
        "drive m_clock=1\nsample cnt clk_echo\n"
        "tick 1\nsample cnt clk_echo\n"
        "drive m_clock=1\nsample cnt clk_echo\n"
        "tick 1\nsample cnt clk_echo\n",
        encoding="utf-8",
    )
    j_clk = assert_fast_matches_ref_json(
        nsx_bin, ["--sim-stim", str(clk_stim), str(clk_src)], sem_dir, env
    )
    assert [s["cnt"]["hex"] for s in j_clk["scripted_samples"]] == ["1", "2", "2", "3"]
    assert [s["clk_echo"]["bin"] for s in j_clk["scripted_samples"]] == ["1", "1", "1", "1"]

    # 4. Drive without clock edge keeps monitor timestamp at current cycle, and multi-task boundaries match
    ev_src = sem_dir / "events_boundary.nsx"
    ev_src.write_text(
        "declare EvBoundary { input d[4]; output q[4]; }\n"
        "module EvBoundary {\n"
        "    reg r[4] = 4'd0;\n"
        "    r := r + 4'd1;\n"
        "    q = d;\n"
        '    _monitor("m=%d", d);\n'
        "    if (r == 4'd1) {\n"
        '        _write("a");\n'
        '        _display("b");\n'
        "        _finish();\n"
        "    }\n"
        "}\n",
        encoding="utf-8",
    )
    ev_stim_mon = sem_dir / "ev_mon_only.stim"
    ev_stim_mon.write_text("reset_on\ntick 1\nreset_off\ndrive d=4'd7\nsample q\n", encoding="utf-8")
    j_mon = assert_fast_matches_ref_json(
        nsx_bin, ["--sim-stim", str(ev_stim_mon), str(ev_src)], sem_dir, env
    )
    assert j_mon["cycles_executed"] == 1
    assert j_mon["events"] == [
        {"cycle": 1, "kind": "monitor", "text": "m=0\n"},
        {"cycle": 1, "kind": "monitor", "text": "m=7\n"},
    ], j_mon["events"]

    ev_stim_all = sem_dir / "ev_all.stim"
    ev_stim_all.write_text(
        "reset_on\ntick 1\nreset_off\ndrive d=4'd5\ntick 2\n",
        encoding="utf-8",
    )
    j_all = assert_fast_matches_ref_json(
        nsx_bin, ["--sim-stim", str(ev_stim_all), str(ev_src)], sem_dir, env
    )
    assert j_all["stdout"] == "m=0\nm=5\nab\n", j_all
    assert j_all["events"] == [
        {"cycle": 1, "kind": "monitor", "text": "m=0\n"},
        {"cycle": 1, "kind": "monitor", "text": "m=5\n"},
        {"cycle": 3, "kind": "write", "text": "a"},
        {"cycle": 3, "kind": "display", "text": "b\n"},
        {"cycle": 3, "kind": "finish", "text": ""},
    ], j_all["events"]

    if os.name != "nt":
        # 5. Effective PATH firtool identity is hashed when NSX_FIRTOOL is unset
        real_ft = env.get("NSX_FIRTOOL", "").strip() or shutil.which("firtool")
        assert real_ft, "Expected firtool for fast-sim regression test"
        isolated_nsxc_dir = work / "isolated_nsxc"
        isolated_nsxc_dir.mkdir(parents=True, exist_ok=True)
        nsxc_wrap = isolated_nsxc_dir / "nsxc"
        nsxc_wrap.write_text(f'#!/bin/sh\nexec "{nsxc_bin}" "$@"\n', encoding="utf-8")
        nsxc_wrap.chmod(0o700)

        ft_dir1 = work / "ft_path_1"
        ft_dir2 = work / "ft_path_2"
        ft_dir1.mkdir()
        ft_dir2.mkdir()
        (ft_dir1 / "firtool").write_text(f'#!/bin/sh\nexec "{real_ft}" "$@"\n', encoding="utf-8")
        (ft_dir2 / "firtool").write_text(
            f'#!/bin/sh\n# distinct-firtool-wrapper-v2\nexec "{real_ft}" "$@"\n',
            encoding="utf-8",
        )
        (ft_dir1 / "firtool").chmod(0o700)
        (ft_dir2 / "firtool").chmod(0o700)

        ft_proj = work / "ft_key_ws"
        ft_proj.mkdir()
        ft_nsx = ft_proj / "ft_t.nsx"
        ft_nsx.write_text(
            "declare FtT simulation { output y; }\nmodule FtT { y = 1'b1; _finish(); }\n",
            encoding="utf-8",
        )
        env1 = env.copy()
        env1.pop("NSX_FIRTOOL", None)
        env1["NSXC"] = str(nsxc_wrap)
        env1["PATH"] = f"{ft_dir1}:{env1.get('PATH', '')}"
        r_ft1 = call_nsx(nsx_bin, ["sim", "--fast", str(ft_nsx)], ft_proj, env1)
        assert r_ft1.returncode == 0, r_ft1.stderr
        assert len(list_cache_entries(ft_proj)) == 1

        env2 = env1.copy()
        env2["PATH"] = f"{ft_dir2}:{env.get('PATH', '')}"
        r_ft2 = call_nsx(nsx_bin, ["sim", "--fast", str(ft_nsx)], ft_proj, env2)
        assert r_ft2.returncode == 0, r_ft2.stderr
        assert len(list_cache_entries(ft_proj)) == 2

        # 6. Unwritable cwd/target uses private 0700 per-user fallback cache & rejects loose permissions
        ro_cwd = work / "readonly_cwd"
        ro_cwd.mkdir()
        (ro_cwd / "target").write_text("blocker\n", encoding="utf-8")
        xdg_root = work / "private_xdg_cache"
        xdg_root.mkdir(mode=0o700)
        ro_cwd.chmod(0o555)
        try:
            priv_env = env.copy()
            priv_env["XDG_CACHE_HOME"] = str(xdg_root)
            r_priv1 = call_nsx(nsx_bin, ["sim", "--fast", str(ft_nsx)], ro_cwd, priv_env)
            assert r_priv1.returncode == 0, r_priv1.stderr
            fb_cache = xdg_root / "nsx" / "fast-sim"
            assert fb_cache.is_dir()
            assert (stat.S_IMODE(fb_cache.lstat().st_mode) & 0o077) == 0
            fb_entries = [p for p in fb_cache.iterdir() if p.is_dir() and not p.name.startswith(".")]
            assert len(fb_entries) == 1
            fb_bin = fb_entries[0] / "nsx_fast_sim"
            assert (stat.S_IMODE(fb_entries[0].lstat().st_mode) & 0o077) == 0
            assert (stat.S_IMODE(fb_bin.lstat().st_mode) & 0o077) == 0

            mtime_ok = fb_bin.stat().st_mtime_ns
            r_priv_hit = call_nsx(nsx_bin, ["sim", "--fast", str(ft_nsx)], ro_cwd, priv_env)
            assert r_priv_hit.returncode == 0 and fb_bin.stat().st_mtime_ns == mtime_ok

            # Loosen binary permissions to 0777 -> cache check rejects & rebuilds with 0700
            time.sleep(0.02)
            fb_bin.chmod(0o777)
            r_priv_rebuilt = call_nsx(nsx_bin, ["sim", "--fast", str(ft_nsx)], ro_cwd, priv_env)
            assert r_priv_rebuilt.returncode == 0, r_priv_rebuilt.stderr
            assert (stat.S_IMODE(fb_bin.lstat().st_mode) & 0o077) == 0
            assert fb_bin.stat().st_mtime_ns != mtime_ok
        finally:
            ro_cwd.chmod(0o755)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--nsx", type=Path, required=True)
    ap.add_argument("--nsxc", type=Path, required=True)
    ap.add_argument("--verilator", type=Path, default=None)
    ap.add_argument("--firtool", type=Path, default=None)
    args = ap.parse_args()

    nsx_bin = args.nsx.resolve()
    nsxc_bin = args.nsxc.resolve()
    assert nsx_bin.is_file(), f"Missing nsx binary: {nsx_bin}"
    assert nsxc_bin.is_file(), f"Missing nsxc binary: {nsxc_bin}"

    verilator_bin: Path | None = None
    if args.verilator is not None and args.verilator.is_file():
        verilator_bin = args.verilator.resolve()
    else:
        found_v = os.environ.get("NSX_VERILATOR", "").strip() or shutil.which("verilator")
        if found_v and Path(found_v).is_file():
            verilator_bin = Path(found_v).resolve()

    base_env = os.environ.copy()
    base_env["NSXC"] = str(nsxc_bin)
    if args.firtool is not None and args.firtool.is_file():
        base_env["NSX_FIRTOOL"] = str(args.firtool.resolve())

    with tempfile.TemporaryDirectory(prefix="nsx_sim_fast_e2e_") as td:
        work = Path(td)
        verify_platform_independent_cli_rejections(nsx_bin, nsxc_bin, work)
        verify_adapter_and_cli_skip_regressions(nsx_bin, nsxc_bin, work)
        if verilator_bin is not None:
            verify_sim_fast_parity_and_caching(nsx_bin, verilator_bin, base_env, work)
            verify_parallel_test_fast_parity(nsx_bin, verilator_bin, base_env, work)
            verify_fast_sim_semantics_and_security_regressions(
                nsx_bin, nsxc_bin, verilator_bin, base_env, work
            )
            print(f"[e2e] check_nsx_sim_fast.py: ALL PASSED (with Verilator: {verilator_bin})")
        else:
            print("[e2e] check_nsx_sim_fast.py: CLI validation PASSED (Verilator not installed)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
