#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""E2E binary tests for `nsx sim --fast` and `nsx test --fast` Verilator cache driver (#166)."""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time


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
        if verilator_bin is not None:
            verify_sim_fast_parity_and_caching(nsx_bin, verilator_bin, base_env, work)
            verify_parallel_test_fast_parity(nsx_bin, verilator_bin, base_env, work)
            print(f"[e2e] check_nsx_sim_fast.py: ALL PASSED (with Verilator: {verilator_bin})")
        else:
            print("[e2e] check_nsx_sim_fast.py: CLI validation PASSED (Verilator not installed)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
