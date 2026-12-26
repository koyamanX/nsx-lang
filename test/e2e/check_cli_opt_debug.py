#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Binary E2E verification for -O0/-O1/-O2, --debug, and --emit-debug-map (#116)."""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

REPO_ROOT = Path(__file__).resolve().parents[2]

SAMPLE_CIRCUIT = """\
declare SubPipe {
    input din[8];
    output dout[8];
}
module SubPipe {
    dout = din ^ 8'h5A;
}
declare DebugTarget {
    input en;
    input addr[2];
    input wdata[8];
    output result[8];
}
module DebugTarget {
    SubPipe stage0;
    wire pipe_out[8];
    reg acc_reg[8] = 8'h00;
    mem table_mem[4][8];
    state_name ST_WAIT, ST_ACCUM;
    first_state ST_WAIT;

    stage0.din = wdata;
    pipe_out = stage0.dout;

    state ST_WAIT {
        if (en) {
            table_mem[addr] := pipe_out;
            goto ST_ACCUM;
        }
    }
    state ST_ACCUM {
        acc_reg := acc_reg + table_mem[addr];
        goto ST_WAIT;
    }
    result = acc_reg;
}
"""


def invoke_binary(
    argv: list[str],
    *,
    cwd: Path | None = None,
    env: dict[str, str] | None = None,
) -> subprocess.CompletedProcess[str]:
    return subprocess.run(argv, cwd=cwd, env=env, capture_output=True, text=True)


def assert_rejected(
    argv: list[str],
    *,
    cwd: Path | None = None,
    env: dict[str, str] | None = None,
    stderr_substr: str | None = None,
) -> None:
    proc = invoke_binary(argv, cwd=cwd, env=env)
    assert proc.returncode != 0, f"expected failure for {argv}, got exit 0"
    assert proc.stderr.strip(), f"expected stderr diagnostic for {argv}"
    if stderr_substr is not None:
        assert stderr_substr in proc.stderr, (
            f"expected {stderr_substr!r} in stderr for {argv}, got: {proc.stderr!r}"
        )


def resolve_firtool_binary(explicit_firtool: Path | None, nsxc_bin: Path) -> Path | None:
    if explicit_firtool is not None:
        resolved = explicit_firtool.resolve()
        assert resolved.is_file(), f"Explicit --firtool binary not found: {resolved}"
        return resolved
    exe_name = "firtool.exe" if os.name == "nt" else "firtool"
    path_hit = shutil.which("firtool")
    if path_hit:
        return Path(path_hit).resolve()
    for candidate in (
        nsxc_bin.resolve().parent / exe_name,
        REPO_ROOT / ".tools" / "circt" / "firtool-1.164.0" / "bin" / exe_name,
    ):
        if candidate.is_file():
            return candidate
    return None


def check_wire_symbol_emission(payload: dict, *, expect_user_wire_emitted: bool) -> None:
    expected_sv = "pipe_out" if expect_user_wire_emitted else None
    wires_by_name = {w["name"]: w for w in payload["wires"]}
    assert "pipe_out" in wires_by_name, payload["wires"]
    user_wire = wires_by_name["pipe_out"]
    assert user_wire["emitted"] is expect_user_wire_emitted, user_wire
    assert user_wire["sv_name"] == expected_sv, user_wire
    for name, item in wires_by_name.items():
        if "__" in name:
            assert item["emitted"] is False and item["sv_name"] is None, item

    wire_sigs = {
        s["logical_name"]: s for s in payload["signals"] if s["kind"] == "wire"
    }
    assert "pipe_out" in wire_sigs, payload["signals"]
    assert wire_sigs["pipe_out"]["emitted"] is expect_user_wire_emitted, wire_sigs["pipe_out"]
    assert wire_sigs["pipe_out"]["sv_name"] == expected_sv, wire_sigs["pipe_out"]
    for name, sig in wire_sigs.items():
        if "__" in name:
            assert sig["emitted"] is False and sig["sv_name"] is None, sig
    for sig in payload["signals"]:
        if sig["kind"] != "wire":
            assert sig["emitted"] is True and isinstance(sig["sv_name"], str), sig


def check_debug_map_payload(
    payload: dict,
    *,
    expected_opt: str,
    expected_debug: bool,
) -> None:
    assert payload["schema_version"] == "1.0", payload
    assert payload["module"] == "DebugTarget", payload
    assert payload["opt_level"] == expected_opt, payload
    assert payload["debug"] is expected_debug, payload
    assert payload["instances"][0]["logical_path"] == "DebugTarget", payload
    port_names = {p["name"] for p in payload["ports"]}
    assert {"en", "addr", "wdata", "result"} <= port_names, port_names
    reg_names = {r["name"] for r in payload["registers"]}
    assert "acc_reg" in reg_names, reg_names
    mem_names = {m["name"] for m in payload["memories"]}
    assert "table_mem" in mem_names, payload["memories"]
    assert len(payload["fsm_states"]) == 1, payload["fsm_states"]
    assert payload["fsm_states"][0]["states"] == ["ST_WAIT", "ST_ACCUM"], payload["fsm_states"]
    kinds = {s["kind"] for s in payload["signals"]}
    assert {"port", "wire", "reg", "mem", "state_enum"} <= kinds, kinds
    check_wire_symbol_emission(
        payload,
        expect_user_wire_emitted=(expected_debug or expected_opt == "O0"),
    )


def verify_common_debug_map_collisions(
    tool_bin: Path,
    tag: str,
    artifact_flags: list[tuple[list[str], str, str]],
    sandbox: Path,
    env: dict[str, str] | None = None,
) -> None:
    col_dir = sandbox / f"collisions_{tag}"
    col_dir.mkdir()

    # Input source file collision (e.g. `--check --emit-debug-map a.nsx a.nsx`)
    src_victim = col_dir / "a.nsx"
    src_victim.write_text(SAMPLE_CIRCUIT, encoding="utf-8", newline="\n")
    assert_rejected(
        [str(tool_bin), "--check", "--emit-debug-map", str(src_victim), str(src_victim)],
        env=env,
        stderr_substr="must not alias input file",
    )
    assert src_victim.read_text(encoding="utf-8") == SAMPLE_CIRCUIT

    # `#include`d header file collision
    hdr_text = "#define ACC_SEED 8'h00\n"
    inc_hdr = col_dir / "defs.nh"
    inc_hdr.write_text(hdr_text, encoding="utf-8", newline="\n")
    inc_src = col_dir / "with_inc.nsx"
    inc_src.write_text(
        '#include "defs.nh"\n' + SAMPLE_CIRCUIT.replace("8'h00", "ACC_SEED"),
        encoding="utf-8",
        newline="\n",
    )
    assert_rejected(
        [str(tool_bin), "--check", "--emit-debug-map", str(inc_hdr), str(inc_src)],
        env=env,
        stderr_substr="must not alias included file",
    )
    assert inc_hdr.read_text(encoding="utf-8") == hdr_text

    # Simulation stimulus file (--sim-stim, including literal '-') and --equiv-rhs input collisions
    stim_text = "tick 1\n"
    stim_victim = col_dir / "session.stim"
    stim_victim.write_text(stim_text, encoding="utf-8", newline="\n")
    assert_rejected(
        [
            str(tool_bin),
            "--sim",
            "--sim-stim",
            str(stim_victim),
            "--emit-debug-map",
            str(stim_victim),
            str(src_victim),
        ],
        env=env,
        stderr_substr="must not alias --sim-stim file",
    )
    assert stim_victim.read_text(encoding="utf-8") == stim_text

    dash_stim_dir = col_dir / "dash_stim_cwd"
    dash_stim_dir.mkdir()
    dash_stim_file = dash_stim_dir / "-"
    dash_stim_file.write_text(stim_text, encoding="utf-8", newline="\n")
    assert_rejected(
        [
            str(tool_bin),
            "--sim",
            "--sim-stim",
            "-",
            "--emit-debug-map",
            "./-",
            str(src_victim),
        ],
        cwd=dash_stim_dir,
        env=env,
        stderr_substr="must not alias --sim-stim file",
    )
    assert dash_stim_file.read_text(encoding="utf-8") == stim_text

    rhs_victim = col_dir / "rhs_equiv.nsx"
    rhs_victim.write_text(SAMPLE_CIRCUIT, encoding="utf-8", newline="\n")
    assert_rejected(
        [
            str(tool_bin),
            "--equiv-rhs",
            str(rhs_victim),
            "--emit-debug-map",
            str(rhs_victim),
            str(src_victim),
        ],
        env=env,
        stderr_substr="must not alias --equiv-rhs file",
    )
    assert rhs_victim.read_text(encoding="utf-8") == SAMPLE_CIRCUIT

    # _readmemh / _readmemb input files must be protected from --emit-debug-map
    rom_hex_text = "A5 3C\n"
    rom_hex = col_dir / "rom_seed.hex"
    rom_hex.write_text(rom_hex_text, encoding="utf-8", newline="\n")
    rom_src = col_dir / "rom_reader.nsx"
    rom_src.write_text(
        "declare RomReader { input addr; output q[8]; }\n"
        "module RomReader {\n"
        "    mem rom[2][8];\n"
        '    _readmemh("rom_seed.hex", rom);\n'
        "    q = rom[addr];\n"
        "}\n",
        encoding="utf-8",
        newline="\n",
    )
    assert_rejected(
        [str(tool_bin), "--check", "--emit-debug-map", str(rom_hex), str(rom_src)],
        env=env,
        stderr_substr="must not alias $readmemh/$readmemb file",
    )
    assert rom_hex.read_text(encoding="utf-8") == rom_hex_text

    # Empty LHS + --emit-debug-map + --equiv-rhs + --diagnostics-json <rhs_header> must not clobber RHS header
    empty_lhs = col_dir / "empty_lhs.nsx"
    empty_lhs.write_text("// empty translation unit\n", encoding="utf-8", newline="\n")
    rhs_hdr_text = "#define RHS_HDR_VAL 8'h5A\n"
    rhs_hdr = col_dir / "rhs_defs.nh"
    rhs_hdr.write_text(rhs_hdr_text, encoding="utf-8", newline="\n")
    rhs_with_hdr = col_dir / "rhs_with_hdr.nsx"
    rhs_with_hdr.write_text(
        '#include "rhs_defs.nh"\n'
        "declare RhsWithHdr { output y[8]; }\n"
        "module RhsWithHdr { y = RHS_HDR_VAL; }\n",
        encoding="utf-8",
        newline="\n",
    )
    assert_rejected(
        [
            str(tool_bin),
            "--equiv-rhs",
            str(rhs_with_hdr),
            "--emit-debug-map",
            str(col_dir / "unused_empty.debug.json"),
            "--diagnostics-json",
            str(rhs_hdr),
            str(empty_lhs),
        ],
        env=env,
    )
    assert rhs_hdr.read_text(encoding="utf-8") == rhs_hdr_text

    # Active artifact output collisions (including --verify-json and --wave)
    for idx, (prefix_flags, suffix_ext, expected_role) in enumerate(artifact_flags):
        shared_out = col_dir / f"shared_{idx}{suffix_ext}"
        assert_rejected(
            [
                str(tool_bin),
                *prefix_flags,
                str(shared_out),
                "--emit-debug-map",
                str(shared_out),
                str(src_victim),
            ],
            env=env,
            stderr_substr=f"must not alias {expected_role}",
        )
        assert not shared_out.exists()

    # Pre-existing --wave file must neither be overwritten nor deleted on collision
    existing_wave = col_dir / "keep_wave.json"
    existing_wave.write_text('{"keep":true}\n', encoding="utf-8")
    assert_rejected(
        [
            str(tool_bin),
            "--verify",
            "--bound",
            "1",
            "--wave",
            str(existing_wave),
            "--emit-debug-map",
            str(existing_wave),
            str(src_victim),
        ],
        env=env,
        stderr_substr="must not alias --wave output",
    )
    assert existing_wave.read_text(encoding="utf-8") == '{"keep":true}\n'

    # POSIX /dev/null sink (direct and symlinked) is exempt; literal 'NUL' is a normal file
    if os.name != "nt":
        null_link = col_dir / "dev_null_alias.json"
        null_link.symlink_to("/dev/null")
        for null_dest in ("/dev/null", str(null_link)):
            null_res = invoke_binary(
                [
                    str(tool_bin),
                    "--check",
                    "--emit-core-ir",
                    "/dev/null",
                    "--emit-debug-map",
                    null_dest,
                    str(src_victim),
                ],
                env=env,
            )
            assert null_res.returncode == 0, null_res.stderr
        assert_rejected(
            [
                str(tool_bin),
                "--check",
                "--emit-core-ir",
                "NUL",
                "--emit-debug-map",
                "./NUL",
                str(src_victim),
            ],
            cwd=col_dir,
            env=env,
            stderr_substr="must not alias --emit-core-ir output",
        )
        assert not (col_dir / "NUL").exists()

        # Symlink chains: <=40 hops resolve for alias detection; >40 hops are rejected upfront
        deep_dir = col_dir / "symlink_chains"
        deep_dir.mkdir()
        mid_target = deep_dir / "mid_20_target.json"
        mid_cur = mid_target
        for hop in range(20):
            nxt = deep_dir / f"mid_hop_{hop}.json"
            nxt.symlink_to(mid_cur.name)
            mid_cur = nxt
        assert_rejected(
            [
                str(tool_bin),
                "--check",
                "--diagnostics-json",
                str(mid_target),
                "--emit-debug-map",
                str(mid_cur),
                str(src_victim),
            ],
            env=env,
            stderr_substr="must not alias --diagnostics-json output",
        )
        assert not mid_target.exists()
        r_mid_ok = invoke_binary(
            [str(tool_bin), "--check", "--debug", "--emit-debug-map", str(mid_cur), str(src_victim)],
            env=env,
        )
        assert r_mid_ok.returncode == 0, r_mid_ok.stderr
        check_debug_map_payload(
            json.loads(mid_target.read_text(encoding="utf-8")),
            expected_opt="O0",
            expected_debug=True,
        )

        deep_target = deep_dir / "deep_45_target.json"
        deep_cur = deep_target
        for hop in range(45):
            nxt = deep_dir / f"deep_hop_{hop}.json"
            nxt.symlink_to(deep_cur.name)
            deep_cur = nxt
        assert_rejected(
            [
                str(tool_bin),
                "--check",
                "--diagnostics-json",
                str(deep_target),
                "--emit-debug-map",
                str(deep_cur),
                str(src_victim),
            ],
            env=env,
            stderr_substr="cannot resolve debug map path",
        )
        assert_rejected(
            [
                str(tool_bin),
                "--check",
                "--diagnostics-json",
                str(deep_cur),
                "--emit-debug-map",
                str(deep_target),
                str(src_victim),
            ],
            env=env,
            stderr_substr="unresolvable --diagnostics-json output",
        )
        assert not deep_target.exists()


def assert_true(cond: bool, detail: object = None) -> None:
    assert cond, detail


def verify_nsxc_dash_file_with_stdout_map(
    cmd: list[str],
    scratch_dir: Path,
    file_validator,
    env: dict[str, str],
) -> None:
    scratch_dir.mkdir()
    res = invoke_binary(cmd, cwd=scratch_dir, env=env)
    assert res.returncode == 0, f"{cmd} failed: {res.stderr}"
    check_debug_map_payload(
        json.loads(res.stdout),
        expected_opt="O0",
        expected_debug=True,
    )
    dash_file = scratch_dir / "-"
    assert dash_file.is_file(), f"expected literal '-' file in {scratch_dir}"
    file_validator(dash_file.read_text(encoding="utf-8"))
    dash_file.unlink()


def verify_standalone_frontend(
    standalone: Path,
    ref_nsxc: Path | None,
    sandbox: Path,
) -> None:
    design = sandbox / "standalone_design.nsx"
    design.write_text(SAMPLE_CIRCUIT, encoding="utf-8", newline="\n")
    empty_src = sandbox / "standalone_empty.nsx"
    empty_src.write_text("// empty translation unit\n", encoding="utf-8", newline="\n")

    help_proc = invoke_binary([str(standalone), "--help"])
    assert help_proc.returncode == 0
    assert "-O0" in help_proc.stdout and "--emit-debug-map" in help_proc.stdout

    matrix = [
        ([], "O2", False),
        (["-O0"], "O0", False),
        (["-O1"], "O1", False),
        (["-O2"], "O2", False),
        (["--debug"], "O0", True),
        (["-O2", "--debug"], "O0", True),
        (["--debug", "-O2"], "O2", True),
        (["-O0", "-O2", "-O1"], "O1", False),
        (["--opt-level", "O0", "--debug"], "O0", True),
        (["--debug", "--opt-level", "O1"], "O1", True),
    ]
    for idx, (extra_flags, exp_opt, exp_dbg) in enumerate(matrix):
        core_out = sandbox / f"st_{idx}.core.json"
        map_out = sandbox / f"st_{idx}.debug.json"
        cmd = [
            str(standalone),
            "--check",
            *extra_flags,
            "--emit-core-ir",
            str(core_out),
            "--emit-debug-map",
            str(map_out),
            str(design),
        ]
        res = invoke_binary(cmd)
        assert res.returncode == 0, f"standalone case {idx} failed: {res.stderr}"
        core_data = json.loads(core_out.read_text(encoding="utf-8"))
        assert core_data["config"]["opt_level"] == exp_opt, core_data["config"]
        assert core_data["config"]["debug"] is exp_dbg, core_data["config"]
        map_data = json.loads(map_out.read_text(encoding="utf-8"))
        check_debug_map_payload(map_data, expected_opt=exp_opt, expected_debug=exp_dbg)

        if ref_nsxc is not None and "--opt-level" not in extra_flags:
            nsxc_core = sandbox / f"nsxc_ref_{idx}.core.json"
            nsxc_map = sandbox / f"nsxc_ref_{idx}.debug.json"
            ref_res = invoke_binary(
                [
                    str(ref_nsxc),
                    "--check",
                    *extra_flags,
                    "--emit-core-ir",
                    str(nsxc_core),
                    f"--emit-debug-map={nsxc_map}",
                    str(design),
                ]
            )
            assert ref_res.returncode == 0, f"nsxc parity {idx} failed: {ref_res.stderr}"
            assert core_out.read_text(encoding="utf-8") == nsxc_core.read_text(encoding="utf-8")
            assert map_out.read_text(encoding="utf-8") == nsxc_map.read_text(encoding="utf-8")

    # Attached --emit-debug-map=- writes valid JSON to stdout (including with --verify)
    for ok_stdout_cmd in (
        [str(standalone), "--check", "--debug", "--emit-debug-map=-", str(design)],
        [str(standalone), "--verify", "--bound", "2", "--debug", "--emit-debug-map", "-", str(design)],
    ):
        stdout_res = invoke_binary(ok_stdout_cmd)
        assert stdout_res.returncode == 0, stdout_res.stderr
        check_debug_map_payload(json.loads(stdout_res.stdout), expected_opt="O0", expected_debug=True)

    # Reject shared stdout '-' between --emit-debug-map and other '-' outputs
    for other_stdout_flags in (
        ["--check", "--emit-core-ir", "-"],
        ["--check", "--emit-program-core-ir", "-"],
        ["--check", "--emit-smt2", "-"],
        ["--verify", "--bound", "1", "--emit-smt2", "-"],
        ["--verify", "--bound", "1", "--verify-json", "-"],
        ["--check", "--diagnostics-json", "-"],
    ):
        assert_rejected(
            [str(standalone), *other_stdout_flags, "--emit-debug-map", "-", str(design)],
            stderr_substr="cannot share stdout",
        )

    # Failed --emit-debug-map write must NOT skip --verify report/SMT2/stale-waveform cleanup
    stale_wave = sandbox / "st_verify_stale.vcd"
    stale_wave.write_text("STALE_WAVEFORM\n", encoding="utf-8")
    verify_rep = sandbox / "st_verify_after_map_err.json"
    verify_smt = sandbox / "st_verify_after_map_err.smt2"
    unwritable_map = sandbox / "nonexistent_map_dir" / "fail.debug.json"
    v_fail_map = invoke_binary(
        [
            str(standalone),
            "--verify",
            "--bound",
            "2",
            "--verify-json",
            str(verify_rep),
            "--emit-smt2",
            str(verify_smt),
            "--wave",
            str(stale_wave),
            "--emit-debug-map",
            str(unwritable_map),
            str(design),
        ]
    )
    assert v_fail_map.returncode != 0, "expected non-zero exit when debug-map write fails"
    assert verify_rep.is_file(), f"--verify-json skipped on debug-map failure: {v_fail_map.stderr}"
    assert json.loads(verify_rep.read_text(encoding="utf-8"))["overall_status"] == "SAFE"
    assert verify_smt.is_file() and "(set-logic QF_ABV)" in verify_smt.read_text(encoding="utf-8")
    assert not stale_wave.exists(), "stale --wave file was not cleaned up when debug-map failed"

    # Empty .nsx without --emit-debug-map succeeds; explicit --emit-debug-map fails
    assert invoke_binary([str(standalone), "--check", "--debug", str(empty_src)]).returncode == 0
    empty_map = sandbox / "st_empty_uncreated.debug.json"
    assert_rejected(
        [str(standalone), "--check", "--emit-debug-map", str(empty_map), str(empty_src)],
        stderr_substr="no target module available for --emit-debug-map",
    )
    assert not empty_map.exists()

    # Plain --format succeeds; -E or --format combined with --emit-debug-map is rejected
    assert invoke_binary([str(standalone), "--format", str(design)]).returncode == 0
    for idx_mode, mode_flag in enumerate(("-E", "--format")):
        uncreated_a = sandbox / f"bad_mode_{idx_mode}_a.debug.json"
        uncreated_b = sandbox / f"bad_mode_{idx_mode}_b.debug.json"
        for bad_mode_cmd in (
            [str(standalone), mode_flag, "--emit-debug-map", str(uncreated_a), str(design)],
            [str(standalone), f"--emit-debug-map={uncreated_b}", mode_flag, str(design)],
        ):
            assert_rejected(
                bad_mode_cmd,
                stderr_substr=f"--emit-debug-map cannot be combined with {mode_flag}",
            )
        assert not uncreated_a.exists() and not uncreated_b.exists()

    for bad in (
        [str(standalone), "-O", "--check", str(design)],
        [str(standalone), "-O3", "--check", str(design)],
        [str(standalone), "-Os", "--check", str(design)],
        [str(standalone), "-Ofast", "--check", str(design)],
        [str(standalone), "--opt-level", "O3", "--check", str(design)],
        [str(standalone), "--check", "--emit-debug-map"],
        [str(standalone), "--check", "--emit-debug-map=", str(design)],
    ):
        assert_rejected(bad)

    verify_common_debug_map_collisions(
        standalone,
        "standalone",
        [
            (["--check", "--emit-core-ir"], ".json", "--emit-core-ir output"),
            (["--check", "--emit-program-core-ir"], ".json", "--emit-program-core-ir output"),
            (["--check", "--emit-smt2"], ".smt2", "--emit-smt2 output"),
            (["--verify", "--bound", "1", "--emit-smt2"], ".smt2", "--emit-smt2 output"),
            (["--verify", "--bound", "1", "--verify-json"], ".json", "--verify-json output"),
            (["--verify", "--bound", "1", "--wave"], ".json", "--wave output"),
            (["--check", "--diagnostics-json"], ".json", "--diagnostics-json output"),
        ],
        sandbox,
    )


def verify_nsxc_and_nsx_frontend_only(
    nsx: Path,
    nsxc: Path,
    design: Path,
    empty_src: Path,
    proj: Path,
    sandbox: Path,
    env: dict[str, str],
) -> None:
    for bad_nsxc in (
        [str(nsxc), "-O3", "--check", str(design)],
        [str(nsxc), "-O", "--check", str(design)],
        [str(nsxc), "-Oz", "--check", str(design)],
        [str(nsxc), "--emit-debug-map"],
        [str(nsxc), "--emit-debug-map=", "--check", str(design)],
    ):
        assert_rejected(bad_nsxc, env=env)

    for bad_pp in (
        [str(nsxc), "-E", "--emit-debug-map", str(sandbox / "pp.json"), str(design)],
        [str(nsxc), f"--emit-debug-map={sandbox / 'pp2.json'}", "-E", str(design)],
        [str(nsxc), "-E", "--emit-debug-map", "-", str(design)],
        [str(nsxc), "-E", "--output", "-", "--emit-debug-map", "-", str(design)],
    ):
        assert_rejected(
            bad_pp,
            env=env,
            stderr_substr="--emit-debug-map cannot be combined with -E",
        )

    # Sole stdout '--emit-debug-map -' succeeds with --verify; shared '-' is rejected
    nsxc_v_stdout = invoke_binary(
        [str(nsxc), "--verify", "--bound", "2", "--debug", "--emit-debug-map", "-", str(design)],
        env=env,
    )
    assert nsxc_v_stdout.returncode == 0, nsxc_v_stdout.stderr
    check_debug_map_payload(
        json.loads(nsxc_v_stdout.stdout),
        expected_opt="O0",
        expected_debug=True,
    )
    # Actual stdout writers in nsxc conflict with '--emit-debug-map -'
    for nsxc_stdout_conflict in (
        ["--verify", "--bound", "1", "--emit-smt2", "-"],
        ["--verify", "--bound", "1", "--verify-json", "-"],
        ["--verify-json", "-"],
    ):
        assert_rejected(
            [str(nsxc), *nsxc_stdout_conflict, "--emit-debug-map", "-", str(design)],
            env=env,
            stderr_substr="cannot share stdout",
        )

    # File-only '-' flags in nsxc write literal '-' file while '--emit-debug-map=-' writes stdout
    nsxc_dash_cases = [
        (
            ["--check", "--debug", "--emit-core-ir", "-"],
            lambda txt: assert_true(
                json.loads(txt)["module"] == "DebugTarget"
                and json.loads(txt)["config"]["opt_level"] == "O0",
                txt,
            ),
        ),
        (
            ["--check", "--debug", "--emit-mlir", "-"],
            lambda txt: assert_true("DebugTarget" in txt, txt),
        ),
        (
            ["--check", "--debug", "--emit-hw-mlir", "-"],
            lambda txt: assert_true("hw.module" in txt, txt),
        ),
        (
            ["--check", "--debug", "--emit-trace", "-"],
            lambda txt: assert_true("applied_requirements" in json.loads(txt), txt),
        ),
        (
            ["--check", "--debug", "--emit-smt2", "-"],
            lambda txt: assert_true("(set-logic QF_ABV)" in txt, txt),
        ),
        (
            ["--check", "--debug", "--emit-semantic-index", "-"],
            lambda txt: assert_true(isinstance(json.loads(txt), dict), txt),
        ),
        (
            ["--check", "--debug", "--diagnostics-json", "-"],
            lambda txt: assert_true(json.loads(txt) == [], txt),
        ),
    ]
    for idx_dash, (dash_flags, validator) in enumerate(nsxc_dash_cases):
        verify_nsxc_dash_file_with_stdout_map(
            [str(nsxc), *dash_flags, "--emit-debug-map=-", str(design)],
            sandbox / f"nsxc_dash_fe_{idx_dash}",
            validator,
            env,
        )

    # Literal '-' file output MUST collide with '--emit-debug-map ./-'
    dash_alias_dir = sandbox / "nsxc_dash_alias"
    dash_alias_dir.mkdir()
    assert_rejected(
        [str(nsxc), "--check", "--emit-core-ir", "-", "--emit-debug-map", "./-", str(design)],
        cwd=dash_alias_dir,
        env=env,
        stderr_substr="must not alias --emit-core-ir output",
    )
    assert not (dash_alias_dir / "-").exists()

    verify_common_debug_map_collisions(
        nsxc,
        "nsxc",
        [
            (["--check", "--emit-core-ir"], ".json", "--emit-core-ir output"),
            (["--check", "--emit-mlir"], ".mlir", "--emit-mlir output"),
            (["--check", "--emit-hw-mlir"], ".mlir", "--emit-hw-mlir output"),
            (["--check", "--emit-trace"], ".json", "--emit-trace output"),
            (["--check", "--emit-smt2"], ".smt2", "--emit-smt2 output"),
            (["--verify", "--bound", "1", "--emit-smt2"], ".smt2", "--emit-smt2 output"),
            (["--verify", "--bound", "1", "--verify-json"], ".json", "--verify-json output"),
            (["--verify", "--bound", "1", "--wave"], ".json", "--wave output"),
            (["--check", "--emit-semantic-index"], ".json", "--emit-semantic-index output"),
            (["--check", "--diagnostics-json"], ".json", "--diagnostics-json output"),
        ],
        sandbox,
        env=env,
    )

    # Reject debug-map path aliasing --output SV destination
    alias_sv = sandbox / "alias_same.sv"
    for alias_cmd in (
        [str(nsxc), "--output", str(alias_sv), "--emit-debug-map", str(alias_sv), str(design)],
        [
            str(nsxc),
            "--output",
            str(sandbox / "sub_nonexistent" / ".." / "alias_same.sv"),
            "--emit-debug-map",
            str(alias_sv),
            str(design),
        ],
    ):
        assert_rejected(alias_cmd, env=env, stderr_substr="must not alias SystemVerilog output")
    assert not alias_sv.exists()
    assert_rejected(
        [str(nsx), "build", "--emit-debug-map", "target/pkg_opt.sv"],
        cwd=proj,
        env=env,
        stderr_substr="must not alias SystemVerilog output",
    )

    # Empty .nsx: --check --debug succeeds; --check --emit-debug-map fails loudly
    assert invoke_binary([str(nsxc), "--check", "--debug", str(empty_src)], env=env).returncode == 0
    empty_chk_map = sandbox / "nsxc_empty_chk.debug.json"
    assert_rejected(
        [str(nsxc), "--check", "--emit-debug-map", str(empty_chk_map), str(empty_src)],
        env=env,
        stderr_substr="no target module available for --emit-debug-map",
    )
    assert not empty_chk_map.exists()

    # Check-only with --debug must NOT create an implicit sibling .debug.json
    chk_dbg = invoke_binary([str(nsxc), "--check", "--debug", str(design)], env=env)
    assert chk_dbg.returncode == 0, chk_dbg.stderr
    assert not (sandbox / "full_design.debug.json").exists()
    assert not (sandbox / "full_design.sv").exists()

    # Check-only with -O2 --emit-debug-map marks user wire emitted=false, sv_name=null
    chk_o2_map = sandbox / "chk_o2.debug.json"
    chk_o2 = invoke_binary(
        [str(nsxc), "--check", "-O2", "--emit-debug-map", str(chk_o2_map), str(design)],
        env=env,
    )
    assert chk_o2.returncode == 0, chk_o2.stderr
    check_debug_map_payload(
        json.loads(chk_o2_map.read_text(encoding="utf-8")),
        expected_opt="O2",
        expected_debug=False,
    )

    # fmt / lint / verify / check all succeed with ["-O0", "--debug"] in build.options
    assert invoke_binary([str(nsx), "fmt", "--check"], cwd=proj, env=env).returncode == 0
    assert invoke_binary([str(nsx), "lint"], cwd=proj, env=env).returncode == 0
    assert invoke_binary([str(nsx), "verify", "--bound", "3"], cwd=proj, env=env).returncode == 0
    assert invoke_binary([str(nsx), "check"], cwd=proj, env=env).returncode == 0
    assert invoke_binary([str(nsx), "check", "-O2"], cwd=proj, env=env).returncode == 0

    for bad_nsx in (
        [str(nsx), "build", "-O3"],
        [str(nsx), "build", "-O"],
        [str(nsx), "build", "--emit-debug-map"],
        [str(nsx), "build", "--emit-debug-map="],
        [str(nsx), "check", "-O3"],
        [str(nsx), "check", "--emit-debug-map", str(sandbox / "x.json")],
    ):
        assert_rejected(bad_nsx, cwd=proj, env=env)

    bad_proj = sandbox / "bad_manifest_opt"
    (bad_proj / "src").mkdir(parents=True)
    (bad_proj / "src" / "main.nsx").write_text(SAMPLE_CIRCUIT, encoding="utf-8", newline="\n")
    for bad_opt_entry in ('"-O3"', '"--emit-debug-map", "out.json"'):
        (bad_proj / "nsx.toml").write_text(
            f'[package]\nname = "bad_manifest_opt"\n[build]\nsources = ["src/main.nsx"]\n'
            f"options = [{bad_opt_entry}]\n",
            encoding="utf-8",
            newline="\n",
        )
        assert_rejected([str(nsx), "check"], cwd=bad_proj, env=env)


def verify_nsxc_and_nsx_sv_synthesis(
    nsx: Path,
    nsxc: Path,
    firtool: Path,
    design: Path,
    empty_src: Path,
    proj: Path,
    sandbox: Path,
    env: dict[str, str],
) -> None:
    nsxc_ft = [str(nsxc), "--firtool", str(firtool)]
    sv_default = sandbox / "out_default.sv"
    sv_o2 = sandbox / "out_o2.sv"
    map_o2 = sandbox / "out_o2.debug.json"
    sv_o1 = sandbox / "out_o1.sv"
    sv_o0 = sandbox / "out_o0.sv"
    trace_o0 = sandbox / "out_o0.trace.json"

    assert invoke_binary([*nsxc_ft, "--output", str(sv_default), str(design)], env=env).returncode == 0
    r_o2 = invoke_binary(
        [*nsxc_ft, "-O2", "--emit-debug-map", str(map_o2), "--output", str(sv_o2), str(design)],
        env=env,
    )
    assert r_o2.returncode == 0, r_o2.stderr
    sv_o2_text = sv_o2.read_text(encoding="utf-8")
    assert sv_default.read_text(encoding="utf-8") == sv_o2_text
    assert re.search(r"\bpipe_out\b", sv_o2_text) is None, sv_o2_text
    check_debug_map_payload(
        json.loads(map_o2.read_text(encoding="utf-8")),
        expected_opt="O2",
        expected_debug=False,
    )

    assert invoke_binary([*nsxc_ft, "-O1", "--output", str(sv_o1), str(design)], env=env).returncode == 0
    assert "module DebugTarget(" in sv_o1.read_text(encoding="utf-8")

    r_o0 = invoke_binary(
        [*nsxc_ft, "-O0", "--emit-trace", str(trace_o0), "--output", str(sv_o0), str(design)],
        env=env,
    )
    assert r_o0.returncode == 0, r_o0.stderr
    sv_o0_text = sv_o0.read_text(encoding="utf-8")
    assert "module DebugTarget(" in sv_o0_text
    assert re.search(r"\bwire\b[^\n;]*\bpipe_out\b", sv_o0_text) is not None, sv_o0_text
    assert not (sandbox / "out_o0.debug.json").exists(), "-O0 without --debug must not auto-emit .debug.json"
    trace_reqs = set(json.loads(trace_o0.read_text(encoding="utf-8"))["applied_requirements"])
    assert "CLI-2.0-012" in trace_reqs, trace_reqs

    # `--output -` in nsxc writes SV to literal '-' file alongside '--emit-debug-map=-' stdout
    for idx_sv_dash, sv_dash_flags in enumerate(
        (
            ["--debug", "--output", "-"],
            ["--verify", "--bound", "1", "--debug", "--output", "-"],
        )
    ):
        verify_nsxc_dash_file_with_stdout_map(
            [*nsxc_ft, *sv_dash_flags, "--emit-debug-map=-", str(design)],
            sandbox / f"nsxc_dash_sv_{idx_sv_dash}",
            lambda txt: assert_true("module DebugTarget(" in txt, txt),
            env,
        )

    # Empty .nsx: plain synthesis succeeds; --debug fails because companion .debug.json has no module
    empty_plain_sv = sandbox / "empty_plain.sv"
    assert invoke_binary([*nsxc_ft, "--output", str(empty_plain_sv), str(empty_src)], env=env).returncode == 0
    empty_dbg_sv = sandbox / "empty_dbg.sv"
    assert_rejected(
        [*nsxc_ft, "--debug", "--output", str(empty_dbg_sv), str(empty_src)],
        env=env,
        stderr_substr="no target module available for --emit-debug-map",
    )
    assert not empty_dbg_sv.exists() and not (sandbox / "empty_dbg.debug.json").exists()

    # Single-file default output path with --debug emits <in>.sv (with wire preserved) and <in>.debug.json
    single_dir = sandbox / "single_dbg"
    single_dir.mkdir()
    single_nsx = single_dir / "unit.nsx"
    single_nsx.write_text(SAMPLE_CIRCUIT, encoding="utf-8", newline="\n")
    r_single = invoke_binary([*nsxc_ft, "--debug", str(single_nsx)], env=env)
    assert r_single.returncode == 0, r_single.stderr
    unit_sv_text = (single_dir / "unit.sv").read_text(encoding="utf-8")
    assert re.search(r"\bwire\b[^\n;]*\bpipe_out\b", unit_sv_text) is not None, unit_sv_text
    check_debug_map_payload(
        json.loads((single_dir / "unit.debug.json").read_text(encoding="utf-8")),
        expected_opt="O0",
        expected_debug=True,
    )

    # Failed compilation with --debug must NOT overwrite an existing .debug.json (CLI-3.0-004)
    broken_nsx = single_dir / "broken.nsx"
    broken_nsx.write_text("declare Bad { output y; }\nmodule Bad { y = missing_sig; }\n", encoding="utf-8")
    prev_map_txt = (single_dir / "unit.debug.json").read_text(encoding="utf-8")
    r_fail = invoke_binary(
        [*nsxc_ft, "--debug", "--output", str(single_dir / "unit.sv"), str(broken_nsx)],
        env=env,
    )
    assert r_fail.returncode != 0
    assert (single_dir / "unit.debug.json").read_text(encoding="utf-8") == prev_map_txt

    # `nsx build` without CLI override uses manifest ["-O0", "--debug"]
    b_manifest = invoke_binary([str(nsx), "build"], cwd=proj, env=env)
    assert b_manifest.returncode == 0, b_manifest.stderr
    target_sv = proj / "target" / "pkg_opt.sv"
    target_map = proj / "target" / "pkg_opt.debug.json"
    assert target_sv.is_file() and target_map.is_file()
    assert re.search(r"\bwire\b[^\n;]*\bpipe_out\b", target_sv.read_text(encoding="utf-8")) is not None
    check_debug_map_payload(
        json.loads(target_map.read_text(encoding="utf-8")),
        expected_opt="O0",
        expected_debug=True,
    )

    # `nsx build -O2` overrides manifest -O0 to O2 while preserving debug=true (and wire symbol!)
    b_override = invoke_binary([str(nsx), "build", "-O2"], cwd=proj, env=env)
    assert b_override.returncode == 0, b_override.stderr
    assert re.search(r"\bwire\b[^\n;]*\bpipe_out\b", target_sv.read_text(encoding="utf-8")) is not None
    check_debug_map_payload(
        json.loads(target_map.read_text(encoding="utf-8")),
        expected_opt="O2",
        expected_debug=True,
    )

    # `nsx build --emit-debug-map rel_sub.debug.json` from proj/src resolves path relative to caller CWD
    b_sub = invoke_binary(
        [str(nsx), "build", "-O1", "--emit-debug-map", "rel_sub.debug.json"],
        cwd=proj / "src",
        env=env,
    )
    assert b_sub.returncode == 0, b_sub.stderr
    sub_map = proj / "src" / "rel_sub.debug.json"
    assert sub_map.is_file()
    check_debug_map_payload(
        json.loads(sub_map.read_text(encoding="utf-8")),
        expected_opt="O1",
        expected_debug=True,
    )

    # Pre-existing unrelated regular files at auto-derived <out>.debug.json / target/<pkg>.debug.json
    verify_auto_map_unrelated_file_protection(nsx, nsxc_ft, design, proj, sandbox, env)

    # Failed debug-map emission in nsxc backend path must still flush --emit-trace & --diagnostics-json
    verify_nsxc_backend_trace_and_diag_on_map_failure(nsxc_ft, design, sandbox, env)

    # POSIX symlink & permission checks: '..' resolution, 0300 dirs, auto-map symlink refusal, alias guards
    if os.name != "nt":
        real_a = sandbox / "real_a"
        (real_a / "sub").mkdir(parents=True)
        (proj / "link_sub").symlink_to(real_a / "sub", target_is_directory=True)
        b_sym = invoke_binary(
            [str(nsx), "build", "--emit-debug-map", "link_sub/../map.json"],
            cwd=proj,
            env=env,
        )
        assert b_sym.returncode == 0, b_sym.stderr
        assert (real_a / "map.json").is_file()
        assert not (proj / "map.json").exists()
        check_debug_map_payload(
            json.loads((real_a / "map.json").read_text(encoding="utf-8")),
            expected_opt="O0",
            expected_debug=True,
        )
        verify_posix_write_search_only_output_dir(nsxc_ft, design, sandbox, env)
        verify_posix_debug_map_symlink_safety(nsx, nsxc_ft, design, proj, sandbox, env)


def verify_auto_map_unrelated_file_protection(
    nsx: Path,
    nsxc_ft: list[str],
    design: Path,
    proj: Path,
    sandbox: Path,
    env: dict[str, str],
) -> None:
    prot_dir = sandbox / "unrelated_guard"
    prot_dir.mkdir()
    core_sample_path = prot_dir / "sample_core.json"
    r_core = invoke_binary(
        [nsxc_ft[0], "--check", "--emit-core-ir", str(core_sample_path), str(design)],
        env=env,
    )
    assert r_core.returncode == 0, r_core.stderr
    core_sample_txt = core_sample_path.read_text(encoding="utf-8")

    for idx_case, unrelated_body in enumerate(
        (
            '{"unrelated":"keep_me"}\n',
            core_sample_txt,
            "",
        )
    ):
        sv_dest = prot_dir / f"case_{idx_case}.sv"
        map_dest = prot_dir / f"case_{idx_case}.debug.json"
        map_dest.write_text(unrelated_body, encoding="utf-8")
        assert_rejected(
            [*nsxc_ft, "--debug", "--output", str(sv_dest), str(design)],
            env=env,
            stderr_substr="refusing to overwrite existing non-debug-map file",
        )
        assert map_dest.read_text(encoding="utf-8") == unrelated_body
        assert not sv_dest.exists()

    # Explicit --emit-debug-map overwrites unrelated file; subsequent auto-derived --debug updates it
    ow_sv = prot_dir / "case_0.sv"
    ow_map = prot_dir / "case_0.debug.json"
    r_explicit = invoke_binary(
        [*nsxc_ft, "--debug", "--output", str(ow_sv), "--emit-debug-map", str(ow_map), str(design)],
        env=env,
    )
    assert r_explicit.returncode == 0, r_explicit.stderr
    check_debug_map_payload(
        json.loads(ow_map.read_text(encoding="utf-8")),
        expected_opt="O0",
        expected_debug=True,
    )
    r_auto_next = invoke_binary(
        [*nsxc_ft, "--debug", "-O2", "--output", str(ow_sv), str(design)],
        env=env,
    )
    assert r_auto_next.returncode == 0, r_auto_next.stderr
    check_debug_map_payload(
        json.loads(ow_map.read_text(encoding="utf-8")),
        expected_opt="O2",
        expected_debug=True,
    )

    # Manifest-driven `nsx build` refuses unrelated regular file at target/<pkg>.debug.json
    target_map = proj / "target" / "pkg_opt.debug.json"
    manifest_user_note = "USER_FILE_DO_NOT_CLOBBER\n"
    target_map.write_text(manifest_user_note, encoding="utf-8")
    assert_rejected(
        [str(nsx), "build"],
        cwd=proj,
        env=env,
        stderr_substr="refusing to overwrite existing non-debug-map file",
    )
    assert target_map.read_text(encoding="utf-8") == manifest_user_note
    r_proj_exp = invoke_binary(
        [str(nsx), "build", "--emit-debug-map", "target/pkg_opt.debug.json"],
        cwd=proj,
        env=env,
    )
    assert r_proj_exp.returncode == 0, r_proj_exp.stderr
    r_proj_auto = invoke_binary([str(nsx), "build", "-O1"], cwd=proj, env=env)
    assert r_proj_auto.returncode == 0, r_proj_auto.stderr
    check_debug_map_payload(
        json.loads(target_map.read_text(encoding="utf-8")),
        expected_opt="O1",
        expected_debug=True,
    )

    # Auto-derived debug map recognizes pre-existing generated map even when module name > 4096 chars
    long_dir = sandbox / "long_mod_auto_map"
    long_dir.mkdir()
    long_mod_name = "LongMod_" + ("A" * 5000)
    long_src = long_dir / "long_mod.nsx"
    long_src.write_text(
        f"declare {long_mod_name} {{ input x; output y; }}\n"
        f"module {long_mod_name} {{ y = x; }}\n",
        encoding="utf-8",
        newline="\n",
    )
    long_sv = long_dir / "long_mod.sv"
    long_map = long_dir / "long_mod.debug.json"
    r_seed_long = invoke_binary(
        [*nsxc_ft, "--check", "--emit-debug-map", str(long_map), str(long_src)],
        env=env,
    )
    assert r_seed_long.returncode == 0, r_seed_long.stderr
    assert json.loads(long_map.read_text(encoding="utf-8"))["module"] == long_mod_name
    r_auto_long = invoke_binary(
        [*nsxc_ft, "--debug", "--output", str(long_sv), str(long_src)],
        env=env,
    )
    assert r_auto_long.returncode == 0, f"Long-module auto-map rejected: {r_auto_long.stderr}"
    long_map_obj = json.loads(long_map.read_text(encoding="utf-8"))
    assert long_map_obj["module"] == long_mod_name
    assert long_map_obj["debug"] is True

    # Near-limit derived .debug.json basename (251 bytes under POSIX NAME_MAX=255, or ~245 total chars
    # under Windows MAX_PATH=260) stages & replaces via short temp name without ENAMETOOLONG / MAX_PATH failure
    if os.name == "nt":
        near_stem_len = max(40, 245 - len(str(long_dir)) - len(".debug.json") - 1)
    else:
        near_stem_len = 240
    near_max_stem = "a" * near_stem_len
    near_max_sv = long_dir / f"{near_max_stem}.sv"
    near_max_map = long_dir / f"{near_max_stem}.debug.json"
    for near_opt in ("-O0", "-O1"):
        r_near = invoke_binary(
            [*nsxc_ft, "--debug", near_opt, "--output", str(near_max_sv), str(design)],
            env=env,
        )
        assert r_near.returncode == 0, f"Near-limit auto-map failed ({near_opt}): {r_near.stderr}"
        check_debug_map_payload(
            json.loads(near_max_map.read_text(encoding="utf-8")),
            expected_opt=near_opt[1:],
            expected_debug=True,
        )


def verify_nsxc_backend_trace_and_diag_on_map_failure(
    nsxc_ft: list[str],
    design: Path,
    sandbox: Path,
    env: dict[str, str],
) -> None:
    fl_dir = sandbox / "backend_map_fail_flush"
    fl_dir.mkdir()
    sv_a = fl_dir / "ok_a.sv"
    trace_a = fl_dir / "trace_a.json"
    diag_a = fl_dir / "diag_a.json"
    missing_map = fl_dir / "no_such_dir" / "fail.debug.json"
    res_a = invoke_binary(
        [
            *nsxc_ft,
            "--debug",
            "--output",
            str(sv_a),
            "--emit-debug-map",
            str(missing_map),
            "--emit-trace",
            str(trace_a),
            "--diagnostics-json",
            str(diag_a),
            str(design),
        ],
        env=env,
    )
    assert res_a.returncode != 0, "expected non-zero exit when explicit debug-map write fails"
    assert sv_a.is_file() and "module DebugTarget(" in sv_a.read_text(encoding="utf-8")
    assert trace_a.is_file() and "applied_requirements" in json.loads(
        trace_a.read_text(encoding="utf-8")
    )
    assert diag_a.is_file() and json.loads(diag_a.read_text(encoding="utf-8")) == []

    if os.name != "nt" and hasattr(os, "geteuid") and os.geteuid() != 0:
        sv_b = fl_dir / "ok_b.sv"
        map_b = fl_dir / "ok_b.debug.json"
        trace_b = fl_dir / "trace_b.json"
        diag_b = fl_dir / "diag_b.json"
        seed_res = invoke_binary(
            [*nsxc_ft, "--debug", "--output", str(sv_b), str(design)],
            env=env,
        )
        assert seed_res.returncode == 0, seed_res.stderr
        prior_map_text = map_b.read_text(encoding="utf-8")
        map_b.chmod(0o444)
        try:
            res_b = invoke_binary(
                [
                    *nsxc_ft,
                    "--debug",
                    "-O1",
                    "--output",
                    str(sv_b),
                    "--emit-trace",
                    str(trace_b),
                    "--diagnostics-json",
                    str(diag_b),
                    str(design),
                ],
                env=env,
            )
            assert res_b.returncode != 0, "expected non-zero exit when read-only auto-map fails"
            assert trace_b.is_file() and "applied_requirements" in json.loads(
                trace_b.read_text(encoding="utf-8")
            )
            assert diag_b.is_file() and json.loads(diag_b.read_text(encoding="utf-8")) == []
            assert map_b.read_text(encoding="utf-8") == prior_map_text
        finally:
            map_b.chmod(0o644)


def verify_posix_write_search_only_output_dir(
    nsxc_ft: list[str],
    design: Path,
    sandbox: Path,
    env: dict[str, str],
) -> None:
    if hasattr(os, "geteuid") and os.geteuid() == 0:
        return
    perm_root = sandbox / "perm_0300"
    out_rel = perm_root / "out_rel"
    out_abs = perm_root / "out_abs"
    out_rel.mkdir(parents=True)
    out_abs.mkdir(parents=True)
    out_rel.chmod(0o300)
    out_abs.chmod(0o300)
    try:
        r_rel1 = invoke_binary(
            [*nsxc_ft, "--debug", "--output", "out_rel/design.sv", str(design)],
            cwd=perm_root,
            env=env,
        )
        assert r_rel1.returncode == 0, f"0300 relative output failed: {r_rel1.stderr}"
        assert "module DebugTarget(" in (out_rel / "design.sv").read_text(encoding="utf-8")
        check_debug_map_payload(
            json.loads((out_rel / "design.debug.json").read_text(encoding="utf-8")),
            expected_opt="O0",
            expected_debug=True,
        )
        r_rel2 = invoke_binary(
            [*nsxc_ft, "--debug", "-O1", "--output", "out_rel/design.sv", str(design)],
            cwd=perm_root,
            env=env,
        )
        assert r_rel2.returncode == 0, f"0300 relative overwrite failed: {r_rel2.stderr}"
        check_debug_map_payload(
            json.loads((out_rel / "design.debug.json").read_text(encoding="utf-8")),
            expected_opt="O1",
            expected_debug=True,
        )

        r_abs = invoke_binary(
            [*nsxc_ft, "--debug", "--output", str(out_abs / "design.sv"), str(design)],
            env=env,
        )
        assert r_abs.returncode == 0, f"0300 absolute output failed: {r_abs.stderr}"
        check_debug_map_payload(
            json.loads((out_abs / "design.debug.json").read_text(encoding="utf-8")),
            expected_opt="O0",
            expected_debug=True,
        )
    finally:
        out_rel.chmod(0o700)
        out_abs.chmod(0o700)


def verify_posix_debug_map_symlink_safety(
    nsx: Path,
    nsxc_ft: list[str],
    design: Path,
    proj: Path,
    sandbox: Path,
    env: dict[str, str],
) -> None:
    sym_dir = sandbox / "sym_guard"
    sym_dir.mkdir()
    victim = sym_dir / "protected.txt"
    victim.write_text("KEEP_INTACT\n", encoding="utf-8")

    # Auto-derived <output>.debug.json refuses both live and dangling symlinks
    auto_sv = sym_dir / "auto_live.sv"
    (sym_dir / "auto_live.debug.json").symlink_to(victim)
    assert_rejected(
        [*nsxc_ft, "--debug", "--output", str(auto_sv), str(design)],
        env=env,
        stderr_substr="refusing to overwrite symlink",
    )
    assert victim.read_text(encoding="utf-8") == "KEEP_INTACT\n"
    assert not auto_sv.exists()

    dangling_target = sym_dir / "dangling_victim.txt"
    (sym_dir / "auto_dangling.debug.json").symlink_to(dangling_target)
    assert_rejected(
        [*nsxc_ft, "--debug", "--output", str(sym_dir / "auto_dangling.sv"), str(design)],
        env=env,
        stderr_substr="refusing to overwrite symlink",
    )
    assert not dangling_target.exists()

    # Auto-derived target/<pkg>.debug.json from nsx.toml [build].options = ["--debug"]
    target_map = proj / "target" / "pkg_opt.debug.json"
    target_map.unlink()
    target_map.symlink_to(victim)
    assert_rejected(
        [str(nsx), "build"],
        cwd=proj,
        env=env,
        stderr_substr="refusing to overwrite symlink",
    )
    assert victim.read_text(encoding="utf-8") == "KEEP_INTACT\n"
    target_map.unlink()

    # Auto-derived debug map refuses hard-linked target/<pkg>.debug.json and direct <out>.debug.json
    hl_sv = sym_dir / "auto_hardlink.sv"
    hl_map = sym_dir / "auto_hardlink.debug.json"
    os.link(victim, hl_map)
    assert_rejected(
        [*nsxc_ft, "--debug", "--output", str(hl_sv), str(design)],
        env=env,
        stderr_substr="refusing to overwrite multi-linked file",
    )
    assert victim.read_text(encoding="utf-8") == "KEEP_INTACT\n"
    assert not hl_sv.exists()
    hl_map.unlink()

    os.link(victim, target_map)
    assert_rejected(
        [str(nsx), "build"],
        cwd=proj,
        env=env,
        stderr_substr="refusing to overwrite multi-linked file",
    )
    assert victim.read_text(encoding="utf-8") == "KEEP_INTACT\n"
    target_map.unlink()

    # Auto-derived debug map refuses symlinked relative parent directory `target` in `nsx build`
    sym_target_proj = sym_dir / "sym_target_proj"
    (sym_target_proj / "src").mkdir(parents=True)
    (sym_target_proj / "src" / "main.nsx").write_text(SAMPLE_CIRCUIT, encoding="utf-8", newline="\n")
    (sym_target_proj / "nsx.toml").write_text(
        '[package]\nname = "sym_pkg"\n[build]\nsources = ["src/main.nsx"]\n'
        'options = ["--debug"]\n',
        encoding="utf-8",
        newline="\n",
    )
    outside_target = sym_dir / "outside_target"
    outside_target.mkdir()
    outside_victim = outside_target / "sym_pkg.debug.json"
    outside_victim.write_text("OUTSIDE_KEEP\n", encoding="utf-8")
    (sym_target_proj / "target").symlink_to(outside_target, target_is_directory=True)
    assert_rejected(
        [str(nsx), "build"],
        cwd=sym_target_proj,
        env=env,
        stderr_substr="refusing to overwrite symlink",
    )
    assert outside_victim.read_text(encoding="utf-8") == "OUTSIDE_KEEP\n"

    # Consecutive normal `nsx build` runs create and overwrite single-link target/<pkg>.debug.json cleanly
    b_clean1 = invoke_binary([str(nsx), "build"], cwd=proj, env=env)
    assert b_clean1.returncode == 0, b_clean1.stderr
    assert target_map.stat().st_nlink == 1
    check_debug_map_payload(
        json.loads(target_map.read_text(encoding="utf-8")),
        expected_opt="O0",
        expected_debug=True,
    )
    b_clean2 = invoke_binary([str(nsx), "build", "-O1"], cwd=proj, env=env)
    assert b_clean2.returncode == 0, b_clean2.stderr
    assert target_map.stat().st_nlink == 1
    check_debug_map_payload(
        json.loads(target_map.read_text(encoding="utf-8")),
        expected_opt="O1",
        expected_debug=True,
    )

    # Explicit --emit-debug-map <symlink> continues to work when not aliasing --output
    explicit_real = sym_dir / "explicit_real.json"
    explicit_link = sym_dir / "explicit_link.json"
    explicit_link.symlink_to(explicit_real)
    explicit_sv = sym_dir / "explicit_ok.sv"
    r_exp = invoke_binary(
        [*nsxc_ft, "--debug", "--output", str(explicit_sv), "--emit-debug-map", str(explicit_link), str(design)],
        env=env,
    )
    assert r_exp.returncode == 0, r_exp.stderr
    check_debug_map_payload(
        json.loads(explicit_real.read_text(encoding="utf-8")),
        expected_opt="O0",
        expected_debug=True,
    )

    # Symlinked debug-map or --output aliasing the same destination is rejected
    sv_via_link = sym_dir / "aliased_out.sv"
    map_to_sv = sym_dir / "map_points_to_sv.json"
    map_to_sv.symlink_to(sv_via_link)
    assert_rejected(
        [*nsxc_ft, "--output", str(sv_via_link), "--emit-debug-map", str(map_to_sv), str(design)],
        env=env,
        stderr_substr="must not alias SystemVerilog output",
    )
    sv_to_auto_map = sym_dir / "sv_points_to_map.sv"
    sv_to_auto_map.symlink_to(sym_dir / "sv_points_to_map.debug.json")
    assert_rejected(
        [*nsxc_ft, "--debug", "--output", str(sv_to_auto_map), str(design)],
        env=env,
        stderr_substr="must not alias SystemVerilog output",
    )


def verify_nsxc_and_nsx_driver(
    nsx: Path,
    nsxc: Path,
    explicit_firtool: Path | None,
    without_firtool: bool,
    sandbox: Path,
) -> None:
    design = sandbox / "full_design.nsx"
    design.write_text(SAMPLE_CIRCUIT, encoding="utf-8", newline="\n")
    empty_src = sandbox / "full_empty.nsx"
    empty_src.write_text("// empty\n", encoding="utf-8", newline="\n")

    proj = sandbox / "pkg_opt"
    (proj / "src").mkdir(parents=True)
    (proj / "src" / "main.nsx").write_text(SAMPLE_CIRCUIT, encoding="utf-8", newline="\n")
    (proj / "nsx.toml").write_text(
        '[package]\n'
        'name = "pkg_opt"\n\n'
        '[build]\n'
        'sources = ["src/main.nsx"]\n'
        'top = "DebugTarget"\n'
        'options = ["-O0", "--debug"]\n',
        encoding="utf-8",
        newline="\n",
    )

    firtool = resolve_firtool_binary(explicit_firtool, nsxc)
    env = os.environ.copy()
    env["NSXC"] = str(nsxc)
    if firtool is not None:
        # `nsx build` does not accept `--firtool`; it spawns `nsxc`, which
        # discovers `firtool` via a companion binary or `PATH`.
        env["PATH"] = f"{firtool.parent}{os.pathsep}{env.get('PATH', '')}"

    verify_nsxc_and_nsx_frontend_only(nsx, nsxc, design, empty_src, proj, sandbox, env)

    if firtool is None:
        if without_firtool:
            return
        raise AssertionError(
            "firtool executable not found for SV synthesis tests "
            "(provide --firtool or --without-firtool)"
        )

    verify_nsxc_and_nsx_sv_synthesis(
        nsx, nsxc, firtool, design, empty_src, proj, sandbox, env
    )


def parse_arguments() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--standalone", type=Path, default=None)
    parser.add_argument("--allow-missing-standalone", action="store_true")
    parser.add_argument("--nsx", type=Path, default=None)
    parser.add_argument("--nsxc", type=Path, default=None)
    parser.add_argument("--firtool", type=Path, default=None)
    parser.add_argument("--without-firtool", action="store_true")
    return parser.parse_args()


def main() -> int:
    opts = parse_arguments()
    ran_any = False

    if opts.nsx is not None and opts.nsxc is None:
        print("--nsx requires --nsxc", file=sys.stderr)
        return 1

    with tempfile.TemporaryDirectory(prefix="nsx_e2e_opt_dbg_") as td:
        sandbox = Path(td)

        if opts.standalone is not None:
            st_bin = opts.standalone.resolve()
            if st_bin.is_file():
                ref = opts.nsxc.resolve() if (opts.nsxc and opts.nsxc.is_file()) else None
                verify_standalone_frontend(st_bin, ref, sandbox)
                ran_any = True
            elif not opts.allow_missing_standalone:
                print(f"Missing standalone executable: {st_bin}", file=sys.stderr)
                return 1

        if opts.nsx is not None and opts.nsxc is not None:
            nsx_bin = opts.nsx.resolve()
            nsxc_bin = opts.nsxc.resolve()
            if not nsx_bin.is_file() or not nsxc_bin.is_file():
                print(f"Missing nsx/nsxc binaries: {nsx_bin}, {nsxc_bin}", file=sys.stderr)
                return 1
            verify_nsxc_and_nsx_driver(
                nsx_bin,
                nsxc_bin,
                opts.firtool,
                opts.without_firtool,
                sandbox,
            )
            ran_any = True

    if not ran_any:
        print("No target binaries supplied to check_cli_opt_debug.py", file=sys.stderr)
        return 1

    print("check_cli_opt_debug: all E2E optimization & debug flag checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
