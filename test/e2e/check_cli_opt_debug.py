#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Binary E2E verification for -O0/-O1/-O2, --debug, and --emit-debug-map (#116)."""
from __future__ import annotations

import argparse
from dataclasses import dataclass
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


@dataclass(frozen=True)
class DriverCtx:
    nsx: Path
    nsxc: Path
    nsxc_ft: list[str]
    design: Path
    empty_src: Path
    proj: Path
    sandbox: Path
    env: dict[str, str]


def verify_input_and_include_map_collisions(
    tool_bin: Path,
    col_dir: Path,
    src_victim: Path,
    env: dict[str, str] | None,
) -> None:
    assert_rejected(
        [str(tool_bin), "--check", "--emit-debug-map", str(src_victim), str(src_victim)],
        env=env,
        stderr_substr="must not alias input file",
    )
    assert src_victim.read_text(encoding="utf-8") == SAMPLE_CIRCUIT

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


def verify_stim_rhs_and_readmem_map_collisions(
    tool_bin: Path,
    col_dir: Path,
    src_victim: Path,
    env: dict[str, str] | None,
) -> None:
    stim_text = "tick 1\n"
    stim_victim = col_dir / "session.stim"
    stim_victim.write_text(stim_text, encoding="utf-8", newline="\n")
    assert_rejected(
        [
            str(tool_bin), "--sim", "--sim-stim", str(stim_victim),
            "--emit-debug-map", str(stim_victim), str(src_victim),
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
        [str(tool_bin), "--sim", "--sim-stim", "-", "--emit-debug-map", "./-", str(src_victim)],
        cwd=dash_stim_dir,
        env=env,
        stderr_substr="must not alias --sim-stim file",
    )
    assert dash_stim_file.read_text(encoding="utf-8") == stim_text

    rhs_victim = col_dir / "rhs_equiv.nsx"
    rhs_victim.write_text(SAMPLE_CIRCUIT, encoding="utf-8", newline="\n")
    assert_rejected(
        [
            str(tool_bin), "--equiv-rhs", str(rhs_victim),
            "--emit-debug-map", str(rhs_victim), str(src_victim),
        ],
        env=env,
        stderr_substr="must not alias --equiv-rhs file",
    )
    assert rhs_victim.read_text(encoding="utf-8") == SAMPLE_CIRCUIT

    rom_hex_text = "A5 3C\n"
    rom_hex = col_dir / "rom_seed.hex"
    rom_hex.write_text(rom_hex_text, encoding="utf-8", newline="\n")
    rom_src = col_dir / "rom_reader.nsx"
    rom_src.write_text(
        "declare RomReader { input addr; output q[8]; }\n"
        "module RomReader {\n    mem rom[2][8];\n"
        '    _readmemh("rom_seed.hex", rom);\n    q = rom[addr];\n}\n',
        encoding="utf-8",
        newline="\n",
    )
    assert_rejected(
        [str(tool_bin), "--check", "--emit-debug-map", str(rom_hex), str(rom_src)],
        env=env,
        stderr_substr="must not alias $readmemh/$readmemb file",
    )
    assert rom_hex.read_text(encoding="utf-8") == rom_hex_text


def verify_empty_lhs_and_artifact_map_collisions(
    tool_bin: Path,
    col_dir: Path,
    src_victim: Path,
    artifact_flags: list[tuple[list[str], str, str]],
    env: dict[str, str] | None,
) -> None:
    empty_lhs = col_dir / "empty_lhs.nsx"
    empty_lhs.write_text("// empty translation unit\n", encoding="utf-8", newline="\n")
    rhs_hdr_text = "#define RHS_HDR_VAL 8'h5A\n"
    rhs_hdr = col_dir / "rhs_defs.nh"
    rhs_hdr.write_text(rhs_hdr_text, encoding="utf-8", newline="\n")
    rhs_with_hdr = col_dir / "rhs_with_hdr.nsx"
    rhs_with_hdr.write_text(
        '#include "rhs_defs.nh"\n'
        "declare RhsWithHdr { output y[8]; }\nmodule RhsWithHdr { y = RHS_HDR_VAL; }\n",
        encoding="utf-8",
        newline="\n",
    )
    assert_rejected(
        [
            str(tool_bin), "--equiv-rhs", str(rhs_with_hdr),
            "--emit-debug-map", str(col_dir / "unused_empty.debug.json"),
            "--diagnostics-json", str(rhs_hdr), str(empty_lhs),
        ],
        env=env,
    )
    assert rhs_hdr.read_text(encoding="utf-8") == rhs_hdr_text

    for idx, (prefix_flags, suffix_ext, expected_role) in enumerate(artifact_flags):
        shared_out = col_dir / f"shared_{idx}{suffix_ext}"
        assert_rejected(
            [
                str(tool_bin), *prefix_flags, str(shared_out),
                "--emit-debug-map", str(shared_out), str(src_victim),
            ],
            env=env,
            stderr_substr=f"must not alias {expected_role}",
        )
        assert not shared_out.exists()

    existing_wave = col_dir / "keep_wave.json"
    existing_wave.write_text('{"keep":true}\n', encoding="utf-8")
    assert_rejected(
        [
            str(tool_bin), "--verify", "--bound", "1", "--wave", str(existing_wave),
            "--emit-debug-map", str(existing_wave), str(src_victim),
        ],
        env=env,
        stderr_substr="must not alias --wave output",
    )
    assert existing_wave.read_text(encoding="utf-8") == '{"keep":true}\n'


def verify_posix_symlink_hop_chains(
    tool_bin: Path,
    deep_dir: Path,
    src_victim: Path,
    env: dict[str, str] | None,
) -> None:
    mid_target = deep_dir / "mid_20_target.json"
    mid_cur = mid_target
    for hop in range(20):
        nxt = deep_dir / f"mid_hop_{hop}.json"
        nxt.symlink_to(mid_cur.name)
        mid_cur = nxt
    assert_rejected(
        [
            str(tool_bin), "--check", "--diagnostics-json", str(mid_target),
            "--emit-debug-map", str(mid_cur), str(src_victim),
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
            str(tool_bin), "--check", "--diagnostics-json", str(deep_target),
            "--emit-debug-map", str(deep_cur), str(src_victim),
        ],
        env=env,
        stderr_substr="cannot resolve debug map path",
    )
    assert_rejected(
        [
            str(tool_bin), "--check", "--diagnostics-json", str(deep_cur),
            "--emit-debug-map", str(deep_target), str(src_victim),
        ],
        env=env,
        stderr_substr="unresolvable --diagnostics-json output",
    )
    assert not deep_target.exists()


def verify_posix_devnull_and_chain_collisions(
    tool_bin: Path,
    col_dir: Path,
    src_victim: Path,
    env: dict[str, str] | None,
) -> None:
    null_link = col_dir / "dev_null_alias.json"
    null_link.symlink_to("/dev/null")
    for null_dest in ("/dev/null", str(null_link)):
        null_res = invoke_binary(
            [
                str(tool_bin), "--check", "--emit-core-ir", "/dev/null",
                "--emit-debug-map", null_dest, str(src_victim),
            ],
            env=env,
        )
        assert null_res.returncode == 0, null_res.stderr
    assert_rejected(
        [str(tool_bin), "--check", "--emit-core-ir", "NUL", "--emit-debug-map", "./NUL", str(src_victim)],
        cwd=col_dir,
        env=env,
        stderr_substr="must not alias --emit-core-ir output",
    )
    assert not (col_dir / "NUL").exists()

    deep_dir = col_dir / "symlink_chains"
    deep_dir.mkdir()
    verify_posix_symlink_hop_chains(tool_bin, deep_dir, src_victim, env)


def verify_common_debug_map_collisions(
    tool_bin: Path,
    tag: str,
    artifact_flags: list[tuple[list[str], str, str]],
    sandbox: Path,
    env: dict[str, str] | None = None,
) -> None:
    col_dir = sandbox / f"collisions_{tag}"
    col_dir.mkdir()
    src_victim = col_dir / "a.nsx"
    src_victim.write_text(SAMPLE_CIRCUIT, encoding="utf-8", newline="\n")

    verify_input_and_include_map_collisions(tool_bin, col_dir, src_victim, env)
    verify_stim_rhs_and_readmem_map_collisions(tool_bin, col_dir, src_victim, env)
    verify_empty_lhs_and_artifact_map_collisions(tool_bin, col_dir, src_victim, artifact_flags, env)
    if os.name != "nt":
        verify_posix_devnull_and_chain_collisions(tool_bin, col_dir, src_victim, env)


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


def verify_standalone_opt_matrix(
    standalone: Path,
    ref_nsxc: Path | None,
    design: Path,
    sandbox: Path,
) -> None:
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
        res = invoke_binary(
            [
                str(standalone), "--check", *extra_flags,
                "--emit-core-ir", str(core_out),
                "--emit-debug-map", str(map_out), str(design),
            ]
        )
        assert res.returncode == 0, f"standalone case {idx} failed: {res.stderr}"
        core_data = json.loads(core_out.read_text(encoding="utf-8"))
        assert core_data["config"]["opt_level"] == exp_opt, core_data["config"]
        assert core_data["config"]["debug"] is exp_dbg, core_data["config"]
        check_debug_map_payload(
            json.loads(map_out.read_text(encoding="utf-8")),
            expected_opt=exp_opt,
            expected_debug=exp_dbg,
        )
        if ref_nsxc is not None and "--opt-level" not in extra_flags:
            nsxc_core = sandbox / f"nsxc_ref_{idx}.core.json"
            nsxc_map = sandbox / f"nsxc_ref_{idx}.debug.json"
            ref_res = invoke_binary(
                [
                    str(ref_nsxc), "--check", *extra_flags,
                    "--emit-core-ir", str(nsxc_core),
                    f"--emit-debug-map={nsxc_map}", str(design),
                ]
            )
            assert ref_res.returncode == 0, f"nsxc parity {idx} failed: {ref_res.stderr}"
            assert core_out.read_text(encoding="utf-8") == nsxc_core.read_text(encoding="utf-8")
            assert map_out.read_text(encoding="utf-8") == nsxc_map.read_text(encoding="utf-8")


def verify_standalone_stdout_and_verify_cleanup(
    standalone: Path,
    design: Path,
    sandbox: Path,
) -> None:
    for ok_stdout_cmd in (
        [str(standalone), "--check", "--debug", "--emit-debug-map=-", str(design)],
        [str(standalone), "--verify", "--bound", "2", "--debug", "--emit-debug-map", "-", str(design)],
    ):
        stdout_res = invoke_binary(ok_stdout_cmd)
        assert stdout_res.returncode == 0, stdout_res.stderr
        check_debug_map_payload(json.loads(stdout_res.stdout), expected_opt="O0", expected_debug=True)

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

    stale_wave = sandbox / "st_verify_stale.vcd"
    stale_wave.write_text("STALE_WAVEFORM\n", encoding="utf-8")
    verify_rep = sandbox / "st_verify_after_map_err.json"
    verify_smt = sandbox / "st_verify_after_map_err.smt2"
    unwritable_map = sandbox / "nonexistent_map_dir" / "fail.debug.json"
    v_fail_map = invoke_binary(
        [
            str(standalone), "--verify", "--bound", "2",
            "--verify-json", str(verify_rep), "--emit-smt2", str(verify_smt),
            "--wave", str(stale_wave), "--emit-debug-map", str(unwritable_map), str(design),
        ]
    )
    assert v_fail_map.returncode != 0, "expected non-zero exit when debug-map write fails"
    assert verify_rep.is_file(), f"--verify-json skipped on debug-map failure: {v_fail_map.stderr}"
    assert json.loads(verify_rep.read_text(encoding="utf-8"))["overall_status"] == "SAFE"
    assert verify_smt.is_file() and "(set-logic QF_ABV)" in verify_smt.read_text(encoding="utf-8")
    assert not stale_wave.exists(), "stale --wave file was not cleaned up when debug-map failed"


def verify_standalone_mode_and_flag_rejections(
    standalone: Path,
    design: Path,
    empty_src: Path,
    sandbox: Path,
) -> None:
    assert invoke_binary([str(standalone), "--check", "--debug", str(empty_src)]).returncode == 0
    empty_map = sandbox / "st_empty_uncreated.debug.json"
    assert_rejected(
        [str(standalone), "--check", "--emit-debug-map", str(empty_map), str(empty_src)],
        stderr_substr="no target module available for --emit-debug-map",
    )
    assert not empty_map.exists()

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

    verify_standalone_opt_matrix(standalone, ref_nsxc, design, sandbox)
    verify_standalone_stdout_and_verify_cleanup(standalone, design, sandbox)
    verify_standalone_mode_and_flag_rejections(standalone, design, empty_src, sandbox)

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


def verify_nsxc_frontend_rejections_and_stdout(ctx: DriverCtx) -> None:
    for bad_nsxc in (
        [str(ctx.nsxc), "-O3", "--check", str(ctx.design)],
        [str(ctx.nsxc), "-O", "--check", str(ctx.design)],
        [str(ctx.nsxc), "-Oz", "--check", str(ctx.design)],
        [str(ctx.nsxc), "--emit-debug-map"],
        [str(ctx.nsxc), "--emit-debug-map=", "--check", str(ctx.design)],
    ):
        assert_rejected(bad_nsxc, env=ctx.env)

    for bad_pp in (
        [str(ctx.nsxc), "-E", "--emit-debug-map", str(ctx.sandbox / "pp.json"), str(ctx.design)],
        [str(ctx.nsxc), f"--emit-debug-map={ctx.sandbox / 'pp2.json'}", "-E", str(ctx.design)],
        [str(ctx.nsxc), "-E", "--emit-debug-map", "-", str(ctx.design)],
        [str(ctx.nsxc), "-E", "--output", "-", "--emit-debug-map", "-", str(ctx.design)],
    ):
        assert_rejected(
            bad_pp,
            env=ctx.env,
            stderr_substr="--emit-debug-map cannot be combined with -E",
        )

    nsxc_v_stdout = invoke_binary(
        [str(ctx.nsxc), "--verify", "--bound", "2", "--debug", "--emit-debug-map", "-", str(ctx.design)],
        env=ctx.env,
    )
    assert nsxc_v_stdout.returncode == 0, nsxc_v_stdout.stderr
    check_debug_map_payload(
        json.loads(nsxc_v_stdout.stdout),
        expected_opt="O0",
        expected_debug=True,
    )
    for nsxc_stdout_conflict in (
        ["--verify", "--bound", "1", "--emit-smt2", "-"],
        ["--verify", "--bound", "1", "--verify-json", "-"],
        ["--verify-json", "-"],
    ):
        assert_rejected(
            [str(ctx.nsxc), *nsxc_stdout_conflict, "--emit-debug-map", "-", str(ctx.design)],
            env=ctx.env,
            stderr_substr="cannot share stdout",
        )


def verify_nsxc_frontend_dash_files(ctx: DriverCtx) -> None:
    nsxc_dash_cases = [
        (
            ["--check", "--debug", "--emit-core-ir", "-"],
            lambda txt: assert_true(
                json.loads(txt)["module"] == "DebugTarget"
                and json.loads(txt)["config"]["opt_level"] == "O0",
                txt,
            ),
        ),
        (["--check", "--debug", "--emit-mlir", "-"], lambda txt: assert_true("DebugTarget" in txt, txt)),
        (["--check", "--debug", "--emit-hw-mlir", "-"], lambda txt: assert_true("hw.module" in txt, txt)),
        (
            ["--check", "--debug", "--emit-trace", "-"],
            lambda txt: assert_true("applied_requirements" in json.loads(txt), txt),
        ),
        (["--check", "--debug", "--emit-smt2", "-"], lambda txt: assert_true("(set-logic QF_ABV)" in txt, txt)),
        (
            ["--check", "--debug", "--emit-semantic-index", "-"],
            lambda txt: assert_true(isinstance(json.loads(txt), dict), txt),
        ),
        (["--check", "--debug", "--diagnostics-json", "-"], lambda txt: assert_true(json.loads(txt) == [], txt)),
    ]
    for idx_dash, (dash_flags, validator) in enumerate(nsxc_dash_cases):
        verify_nsxc_dash_file_with_stdout_map(
            [str(ctx.nsxc), *dash_flags, "--emit-debug-map=-", str(ctx.design)],
            ctx.sandbox / f"nsxc_dash_fe_{idx_dash}",
            validator,
            ctx.env,
        )

    dash_alias_dir = ctx.sandbox / "nsxc_dash_alias"
    dash_alias_dir.mkdir()
    assert_rejected(
        [str(ctx.nsxc), "--check", "--emit-core-ir", "-", "--emit-debug-map", "./-", str(ctx.design)],
        cwd=dash_alias_dir,
        env=ctx.env,
        stderr_substr="must not alias --emit-core-ir output",
    )
    assert not (dash_alias_dir / "-").exists()


def verify_nsxc_frontend_alias_and_manifest(ctx: DriverCtx) -> None:
    alias_sv = ctx.sandbox / "alias_same.sv"
    for alias_cmd in (
        [str(ctx.nsxc), "--output", str(alias_sv), "--emit-debug-map", str(alias_sv), str(ctx.design)],
        [
            str(ctx.nsxc), "--output", str(ctx.sandbox / "sub_nonexistent" / ".." / "alias_same.sv"),
            "--emit-debug-map", str(alias_sv), str(ctx.design),
        ],
    ):
        assert_rejected(alias_cmd, env=ctx.env, stderr_substr="must not alias SystemVerilog output")
    assert not alias_sv.exists()
    assert_rejected(
        [str(ctx.nsx), "build", "--emit-debug-map", "target/pkg_opt.sv"],
        cwd=ctx.proj,
        env=ctx.env,
        stderr_substr="must not alias SystemVerilog output",
    )

    assert invoke_binary([str(ctx.nsxc), "--check", "--debug", str(ctx.empty_src)], env=ctx.env).returncode == 0
    empty_chk_map = ctx.sandbox / "nsxc_empty_chk.debug.json"
    assert_rejected(
        [str(ctx.nsxc), "--check", "--emit-debug-map", str(empty_chk_map), str(ctx.empty_src)],
        env=ctx.env,
        stderr_substr="no target module available for --emit-debug-map",
    )
    assert not empty_chk_map.exists()

    chk_dbg = invoke_binary([str(ctx.nsxc), "--check", "--debug", str(ctx.design)], env=ctx.env)
    assert chk_dbg.returncode == 0, chk_dbg.stderr
    assert not (ctx.sandbox / "full_design.debug.json").exists()
    assert not (ctx.sandbox / "full_design.sv").exists()

    chk_o2_map = ctx.sandbox / "chk_o2.debug.json"
    chk_o2 = invoke_binary(
        [str(ctx.nsxc), "--check", "-O2", "--emit-debug-map", str(chk_o2_map), str(ctx.design)],
        env=ctx.env,
    )
    assert chk_o2.returncode == 0, chk_o2.stderr
    check_debug_map_payload(
        json.loads(chk_o2_map.read_text(encoding="utf-8")),
        expected_opt="O2",
        expected_debug=False,
    )

    for subcmd in (["fmt", "--check"], ["lint"], ["verify", "--bound", "3"], ["check"], ["check", "-O2"]):
        assert invoke_binary([str(ctx.nsx), *subcmd], cwd=ctx.proj, env=ctx.env).returncode == 0

    for bad_nsx in (
        [str(ctx.nsx), "build", "-O3"],
        [str(ctx.nsx), "build", "-O"],
        [str(ctx.nsx), "build", "--emit-debug-map"],
        [str(ctx.nsx), "build", "--emit-debug-map="],
        [str(ctx.nsx), "check", "-O3"],
        [str(ctx.nsx), "check", "--emit-debug-map", str(ctx.sandbox / "x.json")],
    ):
        assert_rejected(bad_nsx, cwd=ctx.proj, env=ctx.env)

    bad_proj = ctx.sandbox / "bad_manifest_opt"
    (bad_proj / "src").mkdir(parents=True)
    (bad_proj / "src" / "main.nsx").write_text(SAMPLE_CIRCUIT, encoding="utf-8", newline="\n")
    for bad_opt_entry in ('"-O3"', '"--emit-debug-map", "out.json"'):
        (bad_proj / "nsx.toml").write_text(
            f'[package]\nname = "bad_manifest_opt"\n[build]\nsources = ["src/main.nsx"]\n'
            f"options = [{bad_opt_entry}]\n",
            encoding="utf-8",
            newline="\n",
        )
        assert_rejected([str(ctx.nsx), "check"], cwd=bad_proj, env=ctx.env)


O0_COMB_GUARD_AND_UNSIZED_NSX = """\
declare CombGuardUnsized {
    input sel_i, flag_a, flag_b, a_in[8], b_in[8];
    output mut_t_o[8], else_hit_o, alt_o[2], and_lit_o, or_lit_o;
    output tern_lit_o[8], not_cond_o, cond_sum_o[8], cond_eq6_o, const_fold_o[8];
}
module CombGuardUnsized {
    variable t[8], u[8];
    t = a_in;
    if (t) {
        t = 8'h00;
    } else {
        else_hit_o = 1'b1;
    }
    mut_t_o = t;

    u = b_in;
    alt {
        u[0]: {
            u = 8'h02;
            alt_o = 2'd1;
        }
        u[1]: {
            alt_o = 2'd2;
        }
        else: {
            alt_o = 2'd3;
        }
    }

    and_lit_o = flag_a && 2;
    or_lit_o = flag_b || 2;
    tern_lit_o = if (2) a_in else b_in;
    not_cond_o = !(if (sel_i) 2 else 0);
    cond_sum_o = (if (sel_i) 3 else 5) + 1;
    cond_eq6_o = (((if (sel_i) 3 else 5) + 1) == 6);
    const_fold_o = (15 + 1) / 2;
}
"""

O0_EXT_IFACE_NSX = """\
declare VendorBusIp interface {
    param_int DATA_W = 12;
    param_str PROFILE = "std";
    input req_vec[DATA_W];
    output rsp_vec[DATA_W];
}
declare VendorBridge {
    input lane_std[12], lane_hi[24];
    output out_std[12], out_hi[24];
}
module VendorBridge {
    VendorBusIp ip_std;
    VendorBusIp ip_hi(DATA_W=24, PROFILE="turbo");
    ip_std.req_vec = lane_std;
    out_std = ip_std.rsp_vec;
    ip_hi.req_vec = lane_hi;
    out_hi = ip_hi.rsp_vec;
}
"""

O0_EXT_IFACE_SV = """\
module VendorBusIp #(
  parameter int DATA_W = 12,
  parameter string PROFILE = "std"
) (
  input logic [DATA_W-1:0] req_vec,
  output logic [DATA_W-1:0] rsp_vec
);
  localparam int MASK = (PROFILE == "turbo") ? 21 : 7;
  assign rsp_vec = req_vec ^ DATA_W'(MASK);
endmodule
"""


def verify_o0_comb_guard_and_unsized_exprs(ctx: DriverCtx) -> None:
    sem_dir = ctx.sandbox / "o0_comb_unsized"
    sem_dir.mkdir()
    src = sem_dir / "comb_unsized.nsx"
    out_sv = sem_dir / "comb_unsized.sv"
    src.write_text(O0_COMB_GUARD_AND_UNSIZED_NSX, encoding="utf-8", newline="\n")
    res = invoke_binary(
        [str(ctx.nsxc), "-O0", "--output", str(out_sv), str(src)],
        env=ctx.env,
    )
    assert res.returncode == 0, res.stderr
    sv = out_sv.read_text(encoding="utf-8")
    assert "logic __nsx_cond_0;" in sv, sv
    assert "__nsx_cond_0 = ((|(t))) ? 1'b1 : 1'b0;" in sv, sv
    assert "if (__nsx_cond_0) begin" in sv and "if (!__nsx_cond_0) begin" in sv, sv
    assert "end else begin\n      t = '0;\n    end" in sv, sv
    assert "__nsx_cond_1 = (u[0]) ? 1'b1 : 1'b0;" in sv, sv
    assert "__nsx_cond_2 = (u[1]) ? 1'b1 : 1'b0;" in sv, sv
    assert "and_lit_o = ((flag_a) && ((|(32'h2))));" in sv, sv
    assert "or_lit_o = ((flag_b) || ((|(32'h2))));" in sv, sv
    assert "tern_lit_o = (((|(32'h2))) ? (a_in) : (b_in));" in sv, sv
    assert "not_cond_o = (!(|(((sel_i) ? (32'h2) : (32'h0)))));" in sv, sv
    assert "cond_sum_o = 8'((((sel_i) ? (8'h3) : (8'h5))) + (8'h1));" in sv, sv
    assert "cond_eq6_o = ((32'((((sel_i) ? (32'h3) : (32'h5))) + (32'h1))) == (32'h6));" in sv, sv
    assert "const_fold_o = 8'h8;" in sv, sv

    cv_bin = shutil.which("circt-verilog", path=ctx.env.get("PATH"))
    if cv_bin:
        cv_res = invoke_binary([cv_bin, "--top=CombGuardUnsized", str(out_sv)], env=ctx.env)
        assert cv_res.returncode == 0, cv_res.stderr


def verify_o0_external_param_forwarding(ctx: DriverCtx) -> None:
    ext_dir = ctx.sandbox / "o0_ext_params"
    ext_dir.mkdir()
    src = ext_dir / "vendor_bridge.nsx"
    out_sv = ext_dir / "vendor_bridge.sv"
    src.write_text(O0_EXT_IFACE_NSX, encoding="utf-8", newline="\n")
    res = invoke_binary(
        [str(ctx.nsxc), "-O0", "--top", "VendorBridge", "--output", str(out_sv), str(src)],
        env=ctx.env,
    )
    assert res.returncode == 0, res.stderr
    sv = out_sv.read_text(encoding="utf-8")
    assert "(* blackbox *)" not in sv and "VendorBusIp_DATA_W24" not in sv, sv
    assert "  VendorBusIp ip_std (\n" in sv, sv
    assert '  VendorBusIp #(.DATA_W(24), .PROFILE("turbo")) ip_hi (\n' in sv, sv

    cv_bin = shutil.which("circt-verilog", path=ctx.env.get("PATH"))
    if cv_bin:
        vendor_sv = ext_dir / "vendor_ip.sv"
        vendor_sv.write_text(O0_EXT_IFACE_SV, encoding="utf-8", newline="\n")
        cv_res = invoke_binary(
            [cv_bin, "--top=VendorBridge", str(out_sv), str(vendor_sv)], env=ctx.env
        )
        assert cv_res.returncode == 0, cv_res.stderr


def verify_nsxc_and_nsx_frontend_only(ctx: DriverCtx) -> None:
    verify_nsxc_frontend_rejections_and_stdout(ctx)
    verify_nsxc_frontend_dash_files(ctx)
    verify_o0_comb_guard_and_unsized_exprs(ctx)
    verify_o0_external_param_forwarding(ctx)
    verify_common_debug_map_collisions(
        ctx.nsxc,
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
        ctx.sandbox,
        env=ctx.env,
    )
    verify_nsxc_frontend_alias_and_manifest(ctx)


def verify_nsxc_opt_level_sv_outputs(ctx: DriverCtx) -> None:
    sv_default = ctx.sandbox / "out_default.sv"
    sv_o2 = ctx.sandbox / "out_o2.sv"
    map_o2 = ctx.sandbox / "out_o2.debug.json"
    sv_o1 = ctx.sandbox / "out_o1.sv"
    sv_o0 = ctx.sandbox / "out_o0.sv"
    trace_o0 = ctx.sandbox / "out_o0.trace.json"

    assert invoke_binary([*ctx.nsxc_ft, "--output", str(sv_default), str(ctx.design)], env=ctx.env).returncode == 0
    r_o2 = invoke_binary(
        [*ctx.nsxc_ft, "-O2", "--emit-debug-map", str(map_o2), "--output", str(sv_o2), str(ctx.design)],
        env=ctx.env,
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

    assert invoke_binary([*ctx.nsxc_ft, "-O1", "--output", str(sv_o1), str(ctx.design)], env=ctx.env).returncode == 0
    assert "module DebugTarget(" in sv_o1.read_text(encoding="utf-8")

    r_o0 = invoke_binary(
        [*ctx.nsxc_ft, "-O0", "--emit-trace", str(trace_o0), "--output", str(sv_o0), str(ctx.design)],
        env=ctx.env,
    )
    assert r_o0.returncode == 0, r_o0.stderr
    sv_o0_text = sv_o0.read_text(encoding="utf-8")
    assert re.search(r"\bmodule\s+DebugTarget\s*\(", sv_o0_text) is not None, sv_o0_text
    assert re.search(r"\b(?:wire|logic)\b[^\n;]*\bpipe_out\b", sv_o0_text) is not None, sv_o0_text
    assert not (ctx.sandbox / "out_o0.debug.json").exists(), "-O0 without --debug must not auto-emit .debug.json"
    trace_reqs = set(json.loads(trace_o0.read_text(encoding="utf-8"))["applied_requirements"])
    assert "CLI-2.0-012" in trace_reqs, trace_reqs

    for idx_sv_dash, sv_dash_flags in enumerate(
        (["--debug", "--output", "-"], ["--verify", "--bound", "1", "--debug", "--output", "-"])
    ):
        verify_nsxc_dash_file_with_stdout_map(
            [*ctx.nsxc_ft, *sv_dash_flags, "--emit-debug-map=-", str(ctx.design)],
            ctx.sandbox / f"nsxc_dash_sv_{idx_sv_dash}",
            lambda txt: assert_true(re.search(r"\bmodule\s+DebugTarget\s*\(", txt) is not None, txt),
            ctx.env,
        )


def verify_nsxc_single_and_empty_debug_sv(ctx: DriverCtx) -> None:
    empty_plain_sv = ctx.sandbox / "empty_plain.sv"
    assert invoke_binary([*ctx.nsxc_ft, "--output", str(empty_plain_sv), str(ctx.empty_src)], env=ctx.env).returncode == 0
    empty_dbg_sv = ctx.sandbox / "empty_dbg.sv"
    assert_rejected(
        [*ctx.nsxc_ft, "--debug", "--output", str(empty_dbg_sv), str(ctx.empty_src)],
        env=ctx.env,
        stderr_substr="no target module available for --emit-debug-map",
    )
    assert not empty_dbg_sv.exists() and not (ctx.sandbox / "empty_dbg.debug.json").exists()

    single_dir = ctx.sandbox / "single_dbg"
    single_dir.mkdir()
    single_nsx = single_dir / "unit.nsx"
    single_nsx.write_text(SAMPLE_CIRCUIT, encoding="utf-8", newline="\n")
    r_single = invoke_binary([*ctx.nsxc_ft, "--debug", str(single_nsx)], env=ctx.env)
    assert r_single.returncode == 0, r_single.stderr
    unit_sv_text = (single_dir / "unit.sv").read_text(encoding="utf-8")
    assert re.search(r"\b(?:wire|logic)\b[^\n;]*\bpipe_out\b", unit_sv_text) is not None, unit_sv_text
    check_debug_map_payload(
        json.loads((single_dir / "unit.debug.json").read_text(encoding="utf-8")),
        expected_opt="O0",
        expected_debug=True,
    )

    broken_nsx = single_dir / "broken.nsx"
    broken_nsx.write_text("declare Bad { output y; }\nmodule Bad { y = missing_sig; }\n", encoding="utf-8")
    prev_map_txt = (single_dir / "unit.debug.json").read_text(encoding="utf-8")
    r_fail = invoke_binary(
        [*ctx.nsxc_ft, "--debug", "--output", str(single_dir / "unit.sv"), str(broken_nsx)],
        env=ctx.env,
    )
    assert r_fail.returncode != 0
    assert (single_dir / "unit.debug.json").read_text(encoding="utf-8") == prev_map_txt


def verify_nsx_manifest_build_modes(ctx: DriverCtx) -> None:
    b_manifest = invoke_binary([str(ctx.nsx), "build"], cwd=ctx.proj, env=ctx.env)
    assert b_manifest.returncode == 0, b_manifest.stderr
    target_sv = ctx.proj / "target" / "pkg_opt.sv"
    target_map = ctx.proj / "target" / "pkg_opt.debug.json"
    assert target_sv.is_file() and target_map.is_file()
    assert re.search(r"\b(?:wire|logic)\b[^\n;]*\bpipe_out\b", target_sv.read_text(encoding="utf-8")) is not None
    check_debug_map_payload(
        json.loads(target_map.read_text(encoding="utf-8")),
        expected_opt="O0",
        expected_debug=True,
    )

    b_override = invoke_binary([str(ctx.nsx), "build", "-O2"], cwd=ctx.proj, env=ctx.env)
    assert b_override.returncode == 0, b_override.stderr
    assert re.search(r"\bwire\b[^\n;]*\bpipe_out\b", target_sv.read_text(encoding="utf-8")) is not None
    check_debug_map_payload(
        json.loads(target_map.read_text(encoding="utf-8")),
        expected_opt="O2",
        expected_debug=True,
    )

    b_sub = invoke_binary(
        [str(ctx.nsx), "build", "-O1", "--emit-debug-map", "rel_sub.debug.json"],
        cwd=ctx.proj / "src",
        env=ctx.env,
    )
    assert b_sub.returncode == 0, b_sub.stderr
    sub_map = ctx.proj / "src" / "rel_sub.debug.json"
    assert sub_map.is_file()
    check_debug_map_payload(
        json.loads(sub_map.read_text(encoding="utf-8")),
        expected_opt="O1",
        expected_debug=True,
    )


def verify_nsxc_and_nsx_sv_synthesis(ctx: DriverCtx) -> None:
    verify_nsxc_opt_level_sv_outputs(ctx)
    verify_nsxc_single_and_empty_debug_sv(ctx)
    verify_nsx_manifest_build_modes(ctx)
    verify_auto_map_unrelated_file_protection(ctx)
    verify_nsxc_backend_trace_and_diag_on_map_failure(ctx.nsxc_ft, ctx.design, ctx.sandbox, ctx.env)

    if os.name != "nt":
        real_a = ctx.sandbox / "real_a"
        (real_a / "sub").mkdir(parents=True)
        (ctx.proj / "link_sub").symlink_to(real_a / "sub", target_is_directory=True)
        b_sym = invoke_binary(
            [str(ctx.nsx), "build", "--emit-debug-map", "link_sub/../map.json"],
            cwd=ctx.proj,
            env=ctx.env,
        )
        assert b_sym.returncode == 0, b_sym.stderr
        assert (real_a / "map.json").is_file() and not (ctx.proj / "map.json").exists()
        check_debug_map_payload(
            json.loads((real_a / "map.json").read_text(encoding="utf-8")),
            expected_opt="O0",
            expected_debug=True,
        )
        verify_posix_write_search_only_output_dir(ctx.nsxc_ft, ctx.design, ctx.sandbox, ctx.env)
        verify_posix_debug_map_symlink_safety(ctx)


def verify_auto_map_nsxc_and_manifest_guards(ctx: DriverCtx, prot_dir: Path) -> None:
    core_sample_path = prot_dir / "sample_core.json"
    r_core = invoke_binary(
        [ctx.nsxc_ft[0], "--check", "--emit-core-ir", str(core_sample_path), str(ctx.design)],
        env=ctx.env,
    )
    assert r_core.returncode == 0, r_core.stderr
    core_sample_txt = core_sample_path.read_text(encoding="utf-8")

    for idx_case, unrelated_body in enumerate(('{"unrelated":"keep_me"}\n', core_sample_txt, "")):
        sv_dest = prot_dir / f"case_{idx_case}.sv"
        map_dest = prot_dir / f"case_{idx_case}.debug.json"
        map_dest.write_text(unrelated_body, encoding="utf-8")
        assert_rejected(
            [*ctx.nsxc_ft, "--debug", "--output", str(sv_dest), str(ctx.design)],
            env=ctx.env,
            stderr_substr="refusing to overwrite existing non-debug-map file",
        )
        assert map_dest.read_text(encoding="utf-8") == unrelated_body and not sv_dest.exists()

    ow_sv = prot_dir / "case_0.sv"
    ow_map = prot_dir / "case_0.debug.json"
    r_explicit = invoke_binary(
        [*ctx.nsxc_ft, "--debug", "--output", str(ow_sv), "--emit-debug-map", str(ow_map), str(ctx.design)],
        env=ctx.env,
    )
    assert r_explicit.returncode == 0, r_explicit.stderr
    check_debug_map_payload(
        json.loads(ow_map.read_text(encoding="utf-8")), expected_opt="O0", expected_debug=True
    )
    r_auto_next = invoke_binary(
        [*ctx.nsxc_ft, "--debug", "-O2", "--output", str(ow_sv), str(ctx.design)], env=ctx.env
    )
    assert r_auto_next.returncode == 0, r_auto_next.stderr
    check_debug_map_payload(
        json.loads(ow_map.read_text(encoding="utf-8")), expected_opt="O2", expected_debug=True
    )

    target_map = ctx.proj / "target" / "pkg_opt.debug.json"
    manifest_user_note = "USER_FILE_DO_NOT_CLOBBER\n"
    target_map.write_text(manifest_user_note, encoding="utf-8")
    assert_rejected(
        [str(ctx.nsx), "build"], cwd=ctx.proj, env=ctx.env,
        stderr_substr="refusing to overwrite existing non-debug-map file",
    )
    assert target_map.read_text(encoding="utf-8") == manifest_user_note
    assert invoke_binary(
        [str(ctx.nsx), "build", "--emit-debug-map", "target/pkg_opt.debug.json"],
        cwd=ctx.proj, env=ctx.env,
    ).returncode == 0
    r_proj_auto = invoke_binary([str(ctx.nsx), "build", "-O1"], cwd=ctx.proj, env=ctx.env)
    assert r_proj_auto.returncode == 0, r_proj_auto.stderr
    check_debug_map_payload(
        json.loads(target_map.read_text(encoding="utf-8")), expected_opt="O1", expected_debug=True
    )


def verify_auto_map_long_and_near_max_names(ctx: DriverCtx) -> None:
    long_dir = ctx.sandbox / "long_mod_auto_map"
    long_dir.mkdir()
    long_mod_name = "LongMod_" + ("A" * 5000)
    long_src = long_dir / "long_mod.nsx"
    long_src.write_text(
        f"declare {long_mod_name} {{ input x; output y; }}\nmodule {long_mod_name} {{ y = x; }}\n",
        encoding="utf-8",
        newline="\n",
    )
    long_sv = long_dir / "long_mod.sv"
    long_map = long_dir / "long_mod.debug.json"
    r_seed_long = invoke_binary(
        [*ctx.nsxc_ft, "--check", "--emit-debug-map", str(long_map), str(long_src)], env=ctx.env
    )
    assert r_seed_long.returncode == 0, r_seed_long.stderr
    assert json.loads(long_map.read_text(encoding="utf-8"))["module"] == long_mod_name
    r_auto_long = invoke_binary(
        [*ctx.nsxc_ft, "--debug", "--output", str(long_sv), str(long_src)], env=ctx.env
    )
    assert r_auto_long.returncode == 0, f"Long-module auto-map rejected: {r_auto_long.stderr}"
    long_map_obj = json.loads(long_map.read_text(encoding="utf-8"))
    assert long_map_obj["module"] == long_mod_name and long_map_obj["debug"] is True

    near_stem_len = (
        max(40, 245 - len(str(long_dir)) - len(".debug.json") - 1) if os.name == "nt" else 240
    )
    near_max_stem = "a" * near_stem_len
    near_max_sv = long_dir / f"{near_max_stem}.sv"
    near_max_map = long_dir / f"{near_max_stem}.debug.json"
    for near_opt in ("-O0", "-O1"):
        r_near = invoke_binary(
            [*ctx.nsxc_ft, "--debug", near_opt, "--output", str(near_max_sv), str(ctx.design)],
            env=ctx.env,
        )
        assert r_near.returncode == 0, f"Near-limit auto-map failed ({near_opt}): {r_near.stderr}"
        check_debug_map_payload(
            json.loads(near_max_map.read_text(encoding="utf-8")),
            expected_opt=near_opt[1:],
            expected_debug=True,
        )


def verify_auto_map_unrelated_file_protection(ctx: DriverCtx) -> None:
    prot_dir = ctx.sandbox / "unrelated_guard"
    prot_dir.mkdir()
    verify_auto_map_nsxc_and_manifest_guards(ctx, prot_dir)
    verify_auto_map_long_and_near_max_names(ctx)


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
    assert sv_a.is_file() and re.search(
        r"\bmodule\s+DebugTarget\s*\(", sv_a.read_text(encoding="utf-8")
    )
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
        assert re.search(
            r"\bmodule\s+DebugTarget\s*\(",
            (out_rel / "design.sv").read_text(encoding="utf-8"),
        )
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


def verify_posix_symlink_and_hardlink_refusals(
    ctx: DriverCtx,
    sym_dir: Path,
    victim: Path,
    target_map: Path,
) -> None:
    auto_sv = sym_dir / "auto_live.sv"
    (sym_dir / "auto_live.debug.json").symlink_to(victim)
    assert_rejected(
        [*ctx.nsxc_ft, "--debug", "--output", str(auto_sv), str(ctx.design)],
        env=ctx.env,
        stderr_substr="refusing to overwrite symlink",
    )
    assert victim.read_text(encoding="utf-8") == "KEEP_INTACT\n" and not auto_sv.exists()

    dangling_target = sym_dir / "dangling_victim.txt"
    (sym_dir / "auto_dangling.debug.json").symlink_to(dangling_target)
    assert_rejected(
        [*ctx.nsxc_ft, "--debug", "--output", str(sym_dir / "auto_dangling.sv"), str(ctx.design)],
        env=ctx.env,
        stderr_substr="refusing to overwrite symlink",
    )
    assert not dangling_target.exists()

    target_map.unlink()
    target_map.symlink_to(victim)
    assert_rejected(
        [str(ctx.nsx), "build"], cwd=ctx.proj, env=ctx.env, stderr_substr="refusing to overwrite symlink"
    )
    assert victim.read_text(encoding="utf-8") == "KEEP_INTACT\n"
    target_map.unlink()

    hl_sv = sym_dir / "auto_hardlink.sv"
    hl_map = sym_dir / "auto_hardlink.debug.json"
    os.link(victim, hl_map)
    assert_rejected(
        [*ctx.nsxc_ft, "--debug", "--output", str(hl_sv), str(ctx.design)],
        env=ctx.env,
        stderr_substr="refusing to overwrite multi-linked file",
    )
    assert victim.read_text(encoding="utf-8") == "KEEP_INTACT\n" and not hl_sv.exists()
    hl_map.unlink()

    os.link(victim, target_map)
    assert_rejected(
        [str(ctx.nsx), "build"],
        cwd=ctx.proj,
        env=ctx.env,
        stderr_substr="refusing to overwrite multi-linked file",
    )
    assert victim.read_text(encoding="utf-8") == "KEEP_INTACT\n"
    target_map.unlink()


def verify_posix_target_dir_and_explicit_symlinks(
    ctx: DriverCtx,
    sym_dir: Path,
    target_map: Path,
) -> None:
    sym_target_proj = sym_dir / "sym_target_proj"
    (sym_target_proj / "src").mkdir(parents=True)
    (sym_target_proj / "src" / "main.nsx").write_text(SAMPLE_CIRCUIT, encoding="utf-8", newline="\n")
    (sym_target_proj / "nsx.toml").write_text(
        '[package]\nname = "sym_pkg"\n[build]\nsources = ["src/main.nsx"]\noptions = ["--debug"]\n',
        encoding="utf-8",
        newline="\n",
    )
    outside_target = sym_dir / "outside_target"
    outside_target.mkdir()
    outside_victim = outside_target / "sym_pkg.debug.json"
    outside_victim.write_text("OUTSIDE_KEEP\n", encoding="utf-8")
    (sym_target_proj / "target").symlink_to(outside_target, target_is_directory=True)
    assert_rejected(
        [str(ctx.nsx), "build"],
        cwd=sym_target_proj,
        env=ctx.env,
        stderr_substr="refusing to overwrite symlink",
    )
    assert outside_victim.read_text(encoding="utf-8") == "OUTSIDE_KEEP\n"

    for cli_extra, exp_opt in (([], "O0"), (["-O1"], "O1")):
        b_clean = invoke_binary([str(ctx.nsx), "build", *cli_extra], cwd=ctx.proj, env=ctx.env)
        assert b_clean.returncode == 0, b_clean.stderr
        assert target_map.stat().st_nlink == 1
        check_debug_map_payload(
            json.loads(target_map.read_text(encoding="utf-8")), expected_opt=exp_opt, expected_debug=True
        )

    explicit_real = sym_dir / "explicit_real.json"
    explicit_link = sym_dir / "explicit_link.json"
    explicit_link.symlink_to(explicit_real)
    explicit_sv = sym_dir / "explicit_ok.sv"
    r_exp = invoke_binary(
        [*ctx.nsxc_ft, "--debug", "--output", str(explicit_sv), "--emit-debug-map", str(explicit_link), str(ctx.design)],
        env=ctx.env,
    )
    assert r_exp.returncode == 0, r_exp.stderr
    check_debug_map_payload(
        json.loads(explicit_real.read_text(encoding="utf-8")), expected_opt="O0", expected_debug=True
    )

    sv_via_link = sym_dir / "aliased_out.sv"
    map_to_sv = sym_dir / "map_points_to_sv.json"
    map_to_sv.symlink_to(sv_via_link)
    assert_rejected(
        [*ctx.nsxc_ft, "--output", str(sv_via_link), "--emit-debug-map", str(map_to_sv), str(ctx.design)],
        env=ctx.env,
        stderr_substr="must not alias SystemVerilog output",
    )
    sv_to_auto_map = sym_dir / "sv_points_to_map.sv"
    sv_to_auto_map.symlink_to(sym_dir / "sv_points_to_map.debug.json")
    assert_rejected(
        [*ctx.nsxc_ft, "--debug", "--output", str(sv_to_auto_map), str(ctx.design)],
        env=ctx.env,
        stderr_substr="must not alias SystemVerilog output",
    )


def verify_posix_debug_map_symlink_safety(ctx: DriverCtx) -> None:
    sym_dir = ctx.sandbox / "sym_guard"
    sym_dir.mkdir()
    victim = sym_dir / "protected.txt"
    victim.write_text("KEEP_INTACT\n", encoding="utf-8")
    target_map = ctx.proj / "target" / "pkg_opt.debug.json"

    verify_posix_symlink_and_hardlink_refusals(ctx, sym_dir, victim, target_map)
    verify_posix_target_dir_and_explicit_symlinks(ctx, sym_dir, target_map)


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
        env["PATH"] = f"{firtool.parent}{os.pathsep}{env.get('PATH', '')}"

    nsxc_ft = [str(nsxc), "--firtool", str(firtool)] if firtool is not None else [str(nsxc)]
    ctx = DriverCtx(nsx, nsxc, nsxc_ft, design, empty_src, proj, sandbox, env)
    verify_nsxc_and_nsx_frontend_only(ctx)

    if firtool is None:
        if without_firtool:
            return
        raise AssertionError(
            "firtool executable not found for SV synthesis tests "
            "(provide --firtool or --without-firtool)"
        )

    verify_nsxc_and_nsx_sv_synthesis(ctx)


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
