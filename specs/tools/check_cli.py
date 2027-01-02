#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""CLI compliance test suite for nsx and nsxc (CLI-1.0-* through CLI-3.0-*)."""
import argparse
import hashlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import platform
import re
import shutil
import stat
import subprocess
import sys
import tarfile
import tempfile
import threading
import zipfile

REPO_ROOT = Path(__file__).resolve().parents[2]
CASES_DIR = REPO_ROOT / "specs" / "compliance" / "cases"


class _SkipCliCase(Exception):
    """任意の外部前提（Lean・Verilator・firtool 等）が未導入の構成で未検証のまま PASS と誤認させないためのスキップ例外。"""


def _run(cmd, cwd=None, env=None):
    return subprocess.run(cmd, cwd=cwd, env=env, capture_output=True, text=True)


def _expected_cli_version() -> str:
    override = os.environ.get("NSX_EXPECTED_VERSION", "").strip()
    if override:
        return override
    ver_file = REPO_ROOT / "VERSION"
    assert ver_file.is_file(), f"Missing repository VERSION file: {ver_file}"
    ver = ver_file.read_text(encoding="utf-8").splitlines()[0].strip()
    assert ver, "VERSION file must not be empty"
    return ver


def test_nsx_new_and_build(nsx: Path, nsxc: Path) -> None:
    with tempfile.TemporaryDirectory(prefix="nsx_cli_new_") as tmp:
        root = Path(tmp)
        r = _run([str(nsx), "new", "counter"], cwd=root)
        assert r.returncode == 0, f"nsx new failed: {r.stderr}\n{r.stdout}"

        proj = root / "counter"
        toml_p = proj / "nsx.toml"
        main_p = proj / "src" / "main.nsx"
        assert toml_p.is_file(), "nsx.toml not created"
        assert main_p.is_file(), "src/main.nsx not created"
        assert not (proj / "src" / "main.nsl").exists(), "src/main.nsl must not be created by default"
        toml_txt = toml_p.read_text(encoding="utf-8")
        assert 'name = "counter"' in toml_txt, toml_txt
        assert 'edition = "1.1"' in toml_txt, toml_txt
        assert 'sources = ["src/main.nsx"]' in toml_txt, toml_txt

        fc = _run([str(nsx), "fmt", "--check"], cwd=proj)
        assert fc.returncode == 0, f"fresh project should pass fmt --check: {fc.stderr}\n{fc.stdout}"

        lt = _run([str(nsx), "lint", "--deny-warnings"], cwd=proj)
        assert lt.returncode == 0 and lt.stderr == "", (
            f"fresh nsx new template must pass nsx lint --deny-warnings cleanly: {lt.stderr}"
        )

        env = os.environ.copy()
        env["NSXC"] = str(nsxc)
        b = _run([str(nsx), "build"], cwd=proj, env=env)
        assert b.returncode == 0, f"nsx build failed right after nsx new: {b.stderr}\n{b.stdout}"
        sv_p = proj / "target" / "counter.sv"
        assert sv_p.is_file() and "module " in sv_p.read_text(encoding="utf-8")


def test_upward_manifest_and_relative_paths(nsx: Path, nsxc: Path) -> None:
    with tempfile.TemporaryDirectory(prefix="nsx_cli_up_") as tmp:
        root = Path(tmp)
        env = os.environ.copy()
        env["NSXC"] = str(nsxc)

        # Missing nsx.toml upward -> error on stderr, non-zero exit
        missing_dir = root / "empty"
        missing_dir.mkdir()
        for sub in ("fmt", "lint", "check", "verify", "sim", "test", "build"):
            res = _run([str(nsx), sub], cwd=missing_dir, env=env)
            assert res.returncode != 0, f"nsx {sub} unexpectedly succeeded without nsx.toml"
            assert res.stderr.strip(), f"nsx {sub} must report error on stderr"
        assert _run([str(nsx), "lint"], cwd=missing_dir, env=env).returncode == 2
        assert _run([str(nsx), "sim"], cwd=missing_dir, env=env).returncode == 2
        assert _run([str(nsx), "test"], cwd=missing_dir, env=env).returncode == 2
        lec_cg_missing = _run([str(nsx), "lec", "--codegen"], cwd=missing_dir, env=env)
        assert lec_cg_missing.returncode == 2 and lec_cg_missing.stderr.strip()

        assert _run([str(nsx), "new", "subproj"], cwd=root, env=env).returncode == 0
        proj = root / "subproj"
        sub_cwd = proj / "src"

        ck = _run([str(nsx), "check"], cwd=sub_cwd, env=env)
        assert ck.returncode == 0, f"nsx check from src/ failed: {ck.stderr}"

        bd = _run([str(nsx), "build"], cwd=sub_cwd, env=env)
        assert bd.returncode == 0, f"nsx build from src/ failed: {bd.stderr}"
        assert (proj / "target" / "subproj.sv").is_file(), "target/subproj.sv must resolve relative to nsx.toml"
        assert not (sub_cwd / "target").exists(), "target/ must not be created inside src/"


def test_manifest_options_and_equivalence(nsx: Path, nsxc: Path) -> None:
    with tempfile.TemporaryDirectory(prefix="nsx_cli_opt_") as tmp:
        root = Path(tmp)
        env = os.environ.copy()
        env["NSXC"] = str(nsxc)

        proj = root / "counter"
        (proj / "src").mkdir(parents=True)
        (proj / "nsx.toml").write_text(
            '[package]\n'
            'name = "counter"\n\n'
            '[build]\n'
            'sources = ["src/sub.nsl", "src/main.nsl"]\n'
            'options = ["--reset-polarity", "active-low", "--reset-mode", "sync"]\n',
            encoding="utf-8",
            newline="\n",
        )
        (proj / "src" / "sub.nsl").write_text(
            "declare Sub { input d[4]; output q[4]; }\nmodule Sub { q = d + 4'd1; }\n",
            encoding="utf-8",
            newline="\n",
        )
        (proj / "src" / "main.nsl").write_text(
            "declare Top { input a[4]; output y[4]; }\n"
            "module Top {\n"
            "    Sub u;\n"
            "    reg r[4] = 0;\n"
            "    u.d = a;\n"
            "    r := u.q;\n"
            "    y = r;\n"
            "}\n",
            encoding="utf-8",
            newline="\n",
        )

        bd = _run([str(nsx), "build"], cwd=proj, env=env)
        assert bd.returncode == 0, f"nsx build failed: {bd.stderr}"

        direct_sv = root / "direct.sv"
        dr = _run(
            [
                str(nsxc),
                "--reset-polarity", "active-low",
                "--reset-mode", "sync",
                "--output", str(direct_sv),
                "src/sub.nsl",
                "src/main.nsl",
            ],
            cwd=proj,
        )
        assert dr.returncode == 0, f"direct nsxc failed: {dr.stderr}"
        assert (proj / "target" / "counter.sv").read_text(encoding="utf-8") == direct_sv.read_text(encoding="utf-8")

        # Disallowed option in build.options must be rejected
        bad_opt = root / "bad_opt"
        (bad_opt / "src").mkdir(parents=True)
        (bad_opt / "src" / "a.nsl").write_text("declare A { output y; }\nmodule A { y = 1; }\n", encoding="utf-8", newline="\n")
        (bad_opt / "nsx.toml").write_text(
            '[package]\nname = "bad"\n[build]\nsources = ["src/a.nsl"]\noptions = ["--check"]\n',
            encoding="utf-8",
            newline="\n",
        )
        res_bad = _run([str(nsx), "build"], cwd=bad_opt, env=env)
        assert res_bad.returncode != 0 and res_bad.stderr.strip()

        # Unknown key in manifest must be rejected
        bad_key = root / "bad_key"
        (bad_key / "src").mkdir(parents=True)
        (bad_key / "src" / "a.nsl").write_text("declare A { output y; }\nmodule A { y = 1; }\n", encoding="utf-8", newline="\n")
        (bad_key / "nsx.toml").write_text(
            '[package]\nname = "bad"\n[build]\nsources = ["src/a.nsl"]\nextra = "no"\n',
            encoding="utf-8",
            newline="\n",
        )
        res_key = _run([str(nsx), "check"], cwd=bad_key, env=env)
        assert res_key.returncode != 0 and res_key.stderr.strip()


def test_fmt_preserve_idempotent_and_selective_write(nsx: Path, nsxc: Path) -> None:
    with tempfile.TemporaryDirectory(prefix="nsx_cli_fmt_") as tmp:
        proj = Path(tmp) / "p"
        (proj / "src").mkdir(parents=True)
        (proj / "nsx.toml").write_text(
            '[package]\nname = "p"\n[build]\nsources = ["src/clean.nsl", "src/messy.nsl"]\n',
            encoding="utf-8",
            newline="\n",
        )
        clean_src = (
            "// already clean\n"
            "declare Clean {\n"
            "    input x[8];\n"
            "    output y[8];\n"
            "}\n\n"
            "module Clean {\n"
            "    y = x;\n"
            "}\n"
        )
        messy_src = (
            "// header comment preserved\n"
            "declare Messy {input a[8];output first_out[8],second_out[4];}\n"
            "module Messy { /* block comment */ reg first_r[8]=8'h0A;reg second_r[4]=4'b1010;\n"
            "first_r:=a;second_r:=a[3:0];first_out=first_r;second_out=second_r;}\n"
        )
        clean_p = proj / "src" / "clean.nsl"
        messy_p = proj / "src" / "messy.nsl"
        clean_p.write_text(clean_src, encoding="utf-8", newline="\n")
        messy_p.write_text(messy_src, encoding="utf-8", newline="\n")

        fc1 = _run([str(nsx), "fmt", "--check"], cwd=proj)
        assert fc1.returncode == 1, f"expected exit 1 for unformatted file, got {fc1.returncode} ({fc1.stderr})"
        assert "src/messy.nsl" in fc1.stdout and "src/clean.nsl" not in fc1.stdout, fc1.stdout
        assert messy_p.read_text(encoding="utf-8") == messy_src, "fmt --check must not modify files"

        clean_mtime_ns = clean_p.stat().st_mtime_ns
        f1 = _run([str(nsx), "fmt"], cwd=proj)
        assert f1.returncode == 0, f"nsx fmt failed: {f1.stderr}"
        assert clean_p.stat().st_mtime_ns == clean_mtime_ns, "unchanged clean.nsl must not be rewritten"

        fmt1 = messy_p.read_text(encoding="utf-8")
        assert "// header comment preserved" in fmt1
        assert "/* block comment */" in fmt1
        assert "8'h0A" in fmt1 and "4'b1010" in fmt1
        assert fmt1.index("first_r") < fmt1.index("second_r")
        assert fmt1.index("first_out = first_r;") < fmt1.index("second_out = second_r;")

        # Already clean second run
        fc2 = _run([str(nsx), "fmt", "--check"], cwd=proj)
        assert fc2.returncode == 0 and fc2.stdout == "", f"expected clean exit 0, got {fc2.returncode}: {fc2.stdout}"
        f2 = _run([str(nsx), "fmt"], cwd=proj)
        assert f2.returncode == 0
        assert messy_p.read_text(encoding="utf-8") == fmt1


def test_fmt_corpus_idempotence(nsx: Path, nsxc: Path) -> None:
    candidates = []
    for p in sorted(CASES_DIR.rglob("*.nsx")):
        txt = p.read_text(encoding="utf-8")
        if "// EXPECT: accept" not in txt or "// EXTRA-SOURCE:" in txt or "#include" in txt:
            continue
        edition = "1.1" if "// EDITION: 1.1" in txt else "1.0"
        # Strip runner directive lines just like check.py would before compiling directly
        stripped = "\n".join(
            ln for ln in txt.splitlines()
            if not any(
                ln.lstrip().startswith(f"// {k}:")
                for k in (
                    "SPEC", "EXPECT", "TOP", "RESET", "RESET-MODE", "TARGET", "EDITION",
                    "CLOCK-NAME", "RESET-NAME", "CLOCK-PERIOD-NS", "FIRST-EDGE-NS",
                    "TICK", "RESET-ON", "RESET-OFF", "DRIVE", "SAMPLE", "CHECK",
                    "CHECK-PORTS", "CHECK-EVENTS", "CHECK-DETAIL", "NO-DIAGNOSTIC-AT",
                    "MEMORY-FILE", "DIAG", "DIAG-SET", "DIAG-SUBSET",
                )
            )
        ) + "\n"
        # Pick representative diversity across subdirs (~60 cases)
        subdir = p.relative_to(CASES_DIR).parts[0]
        if sum(1 for c in candidates if c[0] == subdir) < 10:
            candidates.append((subdir, p.name, stripped, edition))

    assert len(candidates) >= 50, f"Expected >=50 diverse corpus cases, got {len(candidates)}"
    with tempfile.TemporaryDirectory(prefix="nsx_cli_corpus_") as tmp:
        for idx, (_, name, body, edition) in enumerate(candidates):
            proj = Path(tmp) / f"c_{idx}"
            proj.mkdir()
            (proj / "nsx.toml").write_text(
                f'[package]\nname = "c_{idx}"\nedition = "{edition}"\n[build]\nsources = ["{name}"]\n',
                encoding="utf-8",
                newline="\n",
            )
            src = proj / name
            src.write_text(body, encoding="utf-8", newline="\n")

            r1 = _run([str(nsx), "fmt"], cwd=proj)
            assert r1.returncode == 0, f"fmt pass 1 failed on {name}: {r1.stderr}"
            after1 = src.read_text(encoding="utf-8")

            r2 = _run([str(nsx), "fmt", "--check"], cwd=proj)
            assert r2.returncode == 0, f"non-idempotent on {name}:\n{after1}\nstderr={r2.stderr}"

            # Skip TARGET: synth-only/diag nuances by running nsxc --check
            ck = _run([str(nsxc), "--edition", edition, "--check", str(src)], cwd=proj)
            assert ck.returncode == 0, f"formatted corpus case {name} failed nsxc --check: {ck.stderr}\n{after1}"


def test_fmt_syntax_error_atomic_rollback(nsx: Path, nsxc: Path) -> None:
    with tempfile.TemporaryDirectory(prefix="nsx_cli_err_") as tmp:
        proj = Path(tmp) / "errproj"
        (proj / "src").mkdir(parents=True)
        (proj / "nsx.toml").write_text(
            '[package]\nname = "errproj"\n[build]\nsources = ["src/a.nsl", "src/broken.nsl"]\n',
            encoding="utf-8",
            newline="\n",
        )
        a_orig = "declare A {output y;}\nmodule A {y=1;}\n"
        b_orig = "declare Broken { output y; }\nmodule Broken { y = ; }\n"
        a_p = proj / "src" / "a.nsl"
        b_p = proj / "src" / "broken.nsl"
        a_p.write_text(a_orig, encoding="utf-8", newline="\n")
        b_p.write_text(b_orig, encoding="utf-8", newline="\n")

        fc = _run([str(nsx), "fmt", "--check"], cwd=proj)
        assert fc.returncode == 2, f"expected exit 2 on syntax error, got {fc.returncode}"
        assert fc.stderr.strip(), "expected error on stderr"
        assert a_p.read_text(encoding="utf-8") == a_orig
        assert b_p.read_text(encoding="utf-8") == b_orig

        fm = _run([str(nsx), "fmt"], cwd=proj)
        assert fm.returncode != 0
        assert a_p.read_text(encoding="utf-8") == a_orig, "a.nsl must not be modified when broken.nsl has error"
        assert b_p.read_text(encoding="utf-8") == b_orig


def test_nsxc_cli_options_and_outputs(nsx: Path, nsxc: Path) -> None:
    firtool_name = "firtool.exe" if os.name == "nt" else "firtool"
    firtool = shutil.which("firtool")
    if not firtool:
        sibling = nsxc.resolve().parent / firtool_name
        if sibling.is_file():
            firtool = str(sibling)
    if not firtool:
        cand = REPO_ROOT / ".tools" / "circt" / "firtool-1.164.0" / "bin" / firtool_name
        if cand.is_file():
            firtool = str(cand)
    assert firtool, "firtool not found"

    with tempfile.TemporaryDirectory(prefix="nsx_cli_nsxc_") as tmp:
        d = Path(tmp)
        (d / "defs.h").write_text("#define INC_VAL 8'd2\n", encoding="utf-8", newline="\n")
        a_nsl = d / "a.nsl"
        b_nsl = d / "b.nsl"
        a_nsl.write_text(
            '#include "defs.h"\n'
            "declare Child { input x[8]; output q[8]; }\n"
            "module Child { q = x + INC_VAL + ADD_D; }\n",
            encoding="utf-8",
            newline="\n",
        )
        b_nsl.write_text(
            "declare Child { input x[8]; output q[8]; }\n"
            "declare SimMod simulation { output dbg; }\n"
            "module SimMod {\n"
            "    reg cnt[4] = 0;\n"
            "    cnt := cnt + 4'd1;\n"
            "    dbg = cnt[0];\n"
            '    _init { _display("t=%d", _time); _finish(); }\n'
            "}\n"
            "declare Top { input a[8]; output y[8]; }\n"
            "module Top {\n"
            "    Child u;\n"
            "    reg r[8] = 0;\n"
            "    u.x = a;\n"
            "    r := u.q;\n"
            "    y = r;\n"
            '    _display("y=%d", r);\n'
            "}\n",
            encoding="utf-8",
            newline="\n",
        )

        # --help & --version -> exit 0, exact single-line version format, and version sync
        expected_ver = _expected_cli_version()
        nsxc_help = _run([str(nsxc), "--help"])
        assert nsxc_help.returncode == 0 and nsxc_help.stderr == "" and "Usage: nsxc" in nsxc_help.stdout
        nsx_help = _run([str(nsx), "--help"])
        assert nsx_help.returncode == 0 and nsx_help.stderr == "" and "Usage: nsx" in nsx_help.stdout

        nsxc_ver = _run([str(nsxc), "--version"])
        assert nsxc_ver.returncode == 0 and nsxc_ver.stderr == "", nsxc_ver.stderr
        m_nsxc = re.fullmatch(r"nsxc (\S+)\n", nsxc_ver.stdout)
        assert m_nsxc is not None, f"unexpected nsxc --version output: {nsxc_ver.stdout!r}"

        nsx_ver = _run([str(nsx), "--version"])
        assert nsx_ver.returncode == 0 and nsx_ver.stderr == "", nsx_ver.stderr
        m_nsx = re.fullmatch(r"nsx (\S+)\n", nsx_ver.stdout)
        assert m_nsx is not None, f"unexpected nsx --version output: {nsx_ver.stdout!r}"

        assert m_nsx.group(1) == m_nsxc.group(1), (
            f"nsx ({m_nsx.group(1)!r}) and nsxc ({m_nsxc.group(1)!r}) reported different versions"
        )
        assert m_nsx.group(1) == expected_ver, (
            f"CLI version {m_nsx.group(1)!r} != expected version {expected_ver!r}"
        )

        # Unknown flag / missing value -> non-zero + stderr
        unk = _run([str(nsxc), "--no-such-flag", str(a_nsl)])
        assert unk.returncode != 0 and unk.stderr.strip()

        # Multi-file without --output -> error
        no_out = _run([str(nsxc), "-I", str(d), "-DADD_D=1", str(a_nsl), str(b_nsl)])
        assert no_out.returncode != 0 and no_out.stderr.strip()

        # --check + --output -> error
        chk_out = _run([str(nsxc), "--check", "--output", str(d / "x.sv"), str(b_nsl)])
        assert chk_out.returncode != 0 and chk_out.stderr.strip()

        # -E preprocess-only to stdout & --output
        pp = _run([str(nsxc), "-E", "-I", str(d), "-DADD_D=5", "-DTMP=1", "-UTMP", str(a_nsl)])
        assert pp.returncode == 0 and "8'd2 + 5" in pp.stdout, pp.stderr

        # Single file omits --output -> sibling .sv
        single = d / "single.nsl"
        single.write_text("declare Single { input a; output y; }\nmodule Single { y = a; }\n", encoding="utf-8", newline="\n")
        assert _run([str(nsxc), str(single)]).returncode == 0
        assert (d / "single.sv").is_file()

        # Missing --top -> error
        bad_top = _run([str(nsxc), "-I", str(d), "-DADD_D=0", "--top", "NoSuchMod", "--output", str(d / "m.sv"), str(a_nsl), str(b_nsl)])
        assert bad_top.returncode != 0 and bad_top.stderr.strip()

        # synth target excludes simulation module & $display/$finish
        synth_sv = d / "synth.sv"
        core_p = d / "core.json"
        mlir_p = d / "nsx.mlir"
        hw_p = d / "hw.mlir"
        trace_p = d / "trace.json"
        diag_p = d / "diag.json"
        res_synth = _run([
            str(nsxc),
            "-I", str(d), "-DADD_D=8'd1",
            "--target", "synth",
            "--clock-edge", "falling",
            "--reset-polarity", "active-low",
            "--reset-mode", "sync",
            "--clock-name", "clk_i",
            "--reset-name", "rst_n",
            "--emit-core-ir", str(core_p),
            "--emit-mlir", str(mlir_p),
            "--emit-hw-mlir", str(hw_p),
            "--emit-trace", str(trace_p),
            "--diagnostics-json", str(diag_p),
            "--firtool", firtool,
            "--output", str(synth_sv),
            str(a_nsl), str(b_nsl),
        ])
        assert res_synth.returncode == 0, res_synth.stderr
        sv_txt = synth_sv.read_text(encoding="utf-8")
        assert "module Top(" in sv_txt and "module SimMod(" not in sv_txt
        assert "$display" not in sv_txt and "$finish" not in sv_txt
        assert "clk_i" in sv_txt and "rst_n" in sv_txt
        for aux in (core_p, mlir_p, hw_p, trace_p, diag_p):
            assert aux.is_file()

        # sim target keeps SimMod and $display/$finish
        sim_sv = d / "sim.sv"
        res_sim = _run([
            str(nsxc),
            "-I", str(d), "-DADD_D=8'd1",
            "--target", "sim",
            "--top", "SimMod",
            "--output", str(sim_sv),
            str(a_nsl), str(b_nsl),
        ])
        assert res_sim.returncode == 0, res_sim.stderr
        sim_txt = sim_sv.read_text(encoding="utf-8")
        assert "module SimMod(" in sim_txt and "$display" in sim_txt and "$finish" in sim_txt

        # Failed recompilation must preserve existing output file
        broken = d / "broken.nsl"
        broken.write_text("declare Top { output y; }\nmodule Top { y = undef_sig; }\n", encoding="utf-8", newline="\n")
        before_sv = synth_sv.read_text(encoding="utf-8")
        fail_res = _run([str(nsxc), "--output", str(synth_sv), str(broken)])
        assert fail_res.returncode != 0 and fail_res.stderr.strip()
        assert synth_sv.read_text(encoding="utf-8") == before_sv

        # Bare argv[0] resolved via PATH must never execute ./firtool from CWD
        if os.name == "posix":
            untrusted = d / "untrusted"
            untrusted.mkdir()
            dummy_firtool = untrusted / "firtool"
            dummy_firtool.write_text(
                '#!/bin/sh\necho "should-not-run" >&2\nexit 99\n',
                encoding="utf-8",
                newline="\n",
            )
            dummy_firtool.chmod(0o755)
            path_env = os.environ.copy()
            base_path = [
                p for p in path_env.get("PATH", "").split(os.pathsep)
                if p and p != "." and Path(p).resolve() != untrusted.resolve()
            ]
            path_env["PATH"] = os.pathsep.join(
                [str(nsxc.resolve().parent), str(Path(firtool).resolve().parent), *base_path]
            )
            path_res = _run(
                ["nsxc", "--output", str(d / "path_out.sv"), str(single)],
                cwd=untrusted,
                env=path_env,
            )
            assert path_res.returncode == 0, path_res.stderr
            assert "should-not-run" not in path_res.stderr


def test_nsxc_compat_nsl_mode(nsx: Path, nsxc: Path) -> None:
    """CLI-1.1-003, CLI-2.0-011, CLI-3.0-002: --compat strict|nsl and manifest build.options."""
    compat_src = (
        "struct Pack { hi[4]; lo[4]; };\n"
        "declare CompatMod {\n"
        "  input x[8], en;\n"
        "  output y[4], z[8];\n"
        "  func_in do(x);\n"
        "}\n"
        "module CompatMod {\n"
        "  reg a[4] = 0, b[4] = 0;\n"
        "  wire pw[8], w[4];\n"
        "  func_self pick(pw);\n"
        "  func pick { w = (Pack)(pw).lo; }\n"
        "  func do {\n"
        "    .{a, b} := x;\n"
        "  }\n"
        "  y = pick(x).w;\n"
        "  z = {a, b} + if (en) 8'd1 else 8'd0;\n"
        "}\n"
    )
    nsl_reserved_src = "declare Bad { input module; output q; }\nmodule Bad { q = module; }\n"
    with tempfile.TemporaryDirectory() as td:
        d = Path(td)
        src_path = d / "compat.nsl"
        src_path.write_text(compat_src, encoding="utf-8", newline="\n")
        bad_path = d / "bad.nsl"
        bad_path.write_text(nsl_reserved_src, encoding="utf-8", newline="\n")

        # Default strict mode rejects non-NSL reserved words such as 'do'.
        strict_def = _run([str(nsxc), "--check", str(src_path)])
        assert strict_def.returncode != 0
        assert "do" in strict_def.stderr

        strict_exp = _run([str(nsxc), "--compat", "strict", "--check", str(src_path)])
        assert strict_exp.returncode != 0

        # Invalid --compat values are rejected.
        bad_opt = _run([str(nsxc), "--compat=legacy", "--check", str(src_path)])
        assert bad_opt.returncode != 0

        # --compat=nsl and --compat nsl accept and emit IEEE 1800 `\do ` escaped identifier.
        out_sv = d / "compat.sv"
        ok_eq = _run([str(nsxc), "--compat=nsl", "--output", str(out_sv), str(src_path)])
        assert ok_eq.returncode == 0, ok_eq.stderr
        sv_text = out_sv.read_text(encoding="utf-8")
        assert "\\do " in sv_text or "\\do\n" in sv_text
        assert "__nsx_svkw_" not in sv_text

        ok_sp = _run([str(nsxc), "--compat", "nsl", "--check", str(src_path)])
        assert ok_sp.returncode == 0, ok_sp.stderr

        # Core NSL=1 reserved words remain rejected even under --compat=nsl.
        nsl_kw = _run([str(nsxc), "--compat=nsl", "--check", str(bad_path)])
        assert nsl_kw.returncode != 0

        # Manifest build.options supports --compat nsl across fmt/check/build.
        proj = d / "proj"
        (proj / "src").mkdir(parents=True)
        (proj / "src" / "main.nsl").write_text(compat_src, encoding="utf-8", newline="\n")
        (proj / "nsx.toml").write_text(
            '[package]\nname = "compat_proj"\n[build]\nsources = ["src/main.nsl"]\n'
            'options = ["--compat", "nsl"]\n',
            encoding="utf-8",
            newline="\n",
        )
        fmt_res = _run([str(nsx), "fmt"], cwd=proj)
        assert fmt_res.returncode == 0, fmt_res.stderr
        chk_res = _run([str(nsx), "check"], cwd=proj)
        assert chk_res.returncode == 0, chk_res.stderr
        bld_res = _run([str(nsx), "build"], cwd=proj)
        assert bld_res.returncode == 0, bld_res.stderr
        assert "\\do " in (proj / "target" / "compat_proj.sv").read_text(encoding="utf-8")


def _clear_readonly_tree(root: Path) -> None:
    """Windows の .git/objects 読み取り専用属性を解除して一時ディレクトリ削除失敗を防ぐ。"""
    for dirpath, dirnames, filenames in os.walk(root):
        dp = Path(dirpath)
        for name in (*dirnames, *filenames):
            p = dp / name
            if p.is_symlink():
                continue
            try:
                p.chmod(p.stat().st_mode | stat.S_IWRITE)
            except OSError:
                pass


def test_manifest_1_0_schema_and_top(nsx: Path, nsxc: Path) -> None:
    """CLI-1.1-004..007: version, edition, build.top, and [test].sources separation."""
    with tempfile.TemporaryDirectory(prefix="nsx_cli_m10_") as tmp:
        root = Path(tmp)
        env = os.environ.copy()
        env["NSXC"] = str(nsxc)

        # Minimal backward-compatible manifest and empty optional [test]/[dependencies] tables.
        legacy = root / "legacy"
        (legacy / "src").mkdir(parents=True)
        (legacy / "src" / "only.nsl").write_text(
            "declare Only {\n    input a;\n    output y;\n}\n\nmodule Only {\n    y = a;\n}\n",
            encoding="utf-8",
            newline="\n",
        )
        for extra_tables in ("", "\n[test]\n[dependencies]\n"):
            (legacy / "nsx.toml").write_text(
                '[package]\nname = "legacy"\n[build]\nsources = ["src/only.nsl"]\n' + extra_tables,
                encoding="utf-8",
                newline="\n",
            )
            assert _run([str(nsx), "fmt", "--check"], cwd=legacy, env=env).returncode == 0
            assert _run([str(nsx), "check"], cwd=legacy, env=env).returncode == 0
            assert _run([str(nsx), "build"], cwd=legacy, env=env).returncode == 0

        # Full 1.0 manifest: ChosenTop precedes TrailingHelper, and [test].sources has a simulation testbench.
        proj = root / "soc"
        (proj / "src").mkdir(parents=True)
        (proj / "tests").mkdir(parents=True)
        (proj / "src" / "design.nsx").write_text(
            "declare ChosenTop {\n"
            "    input x[8];\n"
            "    output y[8];\n"
            "}\n\n"
            "module ChosenTop {\n"
            "    y = x + 8'd1;\n"
            "}\n\n"
            "declare TrailingHelper {\n"
            "    input a;\n"
            "    output b;\n"
            "}\n\n"
            "module TrailingHelper {\n"
            "    b = a;\n"
            "}\n",
            encoding="utf-8",
            newline="\n",
        )
        (proj / "tests" / "tb_soc.nsx").write_text(
            "declare TbSoc simulation {\n"
            "    output done;\n"
            "}\n\n"
            "module TbSoc {\n"
            "    ChosenTop dut;\n"
            "    dut.x = 8'd3;\n"
            "    done = dut.y[0];\n"
            '    _init {\n        _display("y=%d", dut.y);\n        _finish();\n    }\n'
            "}\n",
            encoding="utf-8",
            newline="\n",
        )
        (proj / "nsx.toml").write_text(
            '[package]\n'
            'name = "soc"\n'
            'version = "1.0.0"\n'
            'edition = "1.0"\n\n'
            '[build]\n'
            'sources = ["src/design.nsx"]\n'
            'top = "ChosenTop"\n\n'
            '[test]\n'
            'sources = ["tests/tb_soc.nsx"]\n',
            encoding="utf-8",
            newline="\n",
        )

        # [test].sources is excluded from synth check/build, and --top ChosenTop is verified by nsxc.
        ck = _run([str(nsx), "check"], cwd=proj, env=env)
        assert ck.returncode == 0, f"nsx check failed: {ck.stderr}"
        bd = _run([str(nsx), "build"], cwd=proj, env=env)
        assert bd.returncode == 0, f"nsx build failed: {bd.stderr}"
        sv_out = (proj / "target" / "soc.sv").read_text(encoding="utf-8")
        assert "module ChosenTop(" in sv_out and "module TbSoc" not in sv_out

        # Valid identifier in build.top that does not exist in sources -> check & build fail (--top passed to nsxc).
        (proj / "nsx.toml").write_text(
            '[package]\nname = "soc"\n[build]\nsources = ["src/design.nsx"]\ntop = "NoSuchTop"\n',
            encoding="utf-8",
            newline="\n",
        )
        assert _run([str(nsx), "check"], cwd=proj, env=env).returncode == 1
        assert _run([str(nsx), "build"], cwd=proj, env=env).returncode == 1

        # Schema rejections: check/build -> exit 1, fmt --check -> exit 2, diagnostics on stderr.
        bad_manifests = [
            '[package]\nname = "p"\nversion = ""\n[build]\nsources = ["src/a.nsx"]\n',
            '[package]\nname = "p"\nversion = 1\n[build]\nsources = ["src/a.nsx"]\n',
            '[package]\nname = "p"\nversion = "0.1"\nversion = "0.2"\n[build]\nsources = ["src/a.nsx"]\n',
            '[package]\nname = "p"\nedition = "2.0"\n[build]\nsources = ["src/a.nsx"]\n',
            '[package]\nname = "p"\nedition = ""\n[build]\nsources = ["src/a.nsx"]\n',
            '[package]\nname = "p"\nedition = ["1.0"]\n[build]\nsources = ["src/a.nsx"]\n',
            '[package]\nname = "p"\n[build]\nsources = ["src/a.nsx"]\ntop = ""\n',
            '[package]\nname = "p"\n[build]\nsources = ["src/a.nsx"]\ntop = "123bad"\n',
            '[package]\nname = "p"\n[build]\nsources = ["src/a.nsx"]\ntop = "_bad"\n',
            '[package]\nname = "p"\n[build]\nsources = ["src/a.nsx"]\ntop = "a__b"\n',
            '[package]\nname = "p"\n[build]\nsources = ["src/a.nsx"]\ntop = "module"\n',
            '[package]\nname = "p"\n[build]\nsources = ["src/a.nsx"]\ntop = "A"\ntop = "B"\n',
            '[package]\nname = "p"\n[build]\nsources = ["src/a.nsx"]\n[test]\nsources = []\n',
            '[package]\nname = "p"\n[build]\nsources = ["src/a.nsx"]\n[test]\nsources = [""]\n',
            '[package]\nname = "p"\n[build]\nsources = ["src/a.nsx"]\n[test]\nsources = "tb.nsx"\n',
            '[package]\nname = "p"\n[build]\nsources = ["src/a.nsx"]\n[test]\nextra = ["tb.nsx"]\n',
            '[package]\nname = "p"\n[build]\nsources = ["src/a.nsx"]\n[test]\n[test]\n',
            '[package]\nname = "p"\n[build]\nsources = ["src/a.nsx"]\n[unknown_sec]\n',
        ]
        bp = root / "bad_schema"
        (bp / "src").mkdir(parents=True)
        (bp / "src" / "a.nsx").write_text(
            "declare A { output y; }\nmodule A { y = 1; }\n",
            encoding="utf-8",
            newline="\n",
        )
        for idx, bad_toml in enumerate(bad_manifests):
            (bp / "nsx.toml").write_text(bad_toml, encoding="utf-8", newline="\n")
            rc_ck = _run([str(nsx), "check"], cwd=bp, env=env)
            assert rc_ck.returncode == 1 and rc_ck.stderr.strip(), f"case {idx} check should fail"
            rc_fm = _run([str(nsx), "fmt", "--check"], cwd=bp, env=env)
            assert rc_fm.returncode == 2 and rc_fm.stderr.strip(), f"case {idx} fmt should exit 2"


def test_dependencies_path_git_and_cycles(nsx: Path, nsxc: Path) -> None:
    """CLI-1.0-005, CLI-1.0-006, CLI-1.0-008, CLI-1.1-008, CLI-1.1-009: path/git deps and cycle detection."""
    with tempfile.TemporaryDirectory(prefix="nsx_cli_deps_") as tmp:
        root = Path(tmp)
        try:
            env = os.environ.copy()
            env["NSXC"] = str(nsxc)

            # Offline local git repo 1: annotated tag v0.1.0 + extra untagged branch to test branch-as-tag rejection.
            git_repo = root / "git_ip"
            git_repo.mkdir()
            assert _run(["git", "init", "-q"], cwd=git_repo).returncode == 0
            assert _run(["git", "config", "user.email", "ci@example.com"], cwd=git_repo).returncode == 0
            assert _run(["git", "config", "user.name", "NSX CI"], cwd=git_repo).returncode == 0
            assert _run(["git", "config", "commit.gpgsign", "false"], cwd=git_repo).returncode == 0
            assert _run(["git", "config", "tag.gpgSign", "false"], cwd=git_repo).returncode == 0

            (git_repo / "include").mkdir()
            (git_repo / "src").mkdir()
            (git_repo / "include" / "ip_defs.h").write_text("#define IP_INC 8'd3\n", encoding="utf-8", newline="\n")
            (git_repo / "src" / "leaf.nsx").write_text(
                '#include "ip_defs.h"\n'
                "declare GitLeaf { input d[8]; output q[8]; }\n"
                "module GitLeaf { q = d + IP_INC; }\n",
                encoding="utf-8",
                newline="\n",
            )
            (git_repo / "nsx.toml").write_text(
                '[package]\nname = "git_ip"\nversion = "0.1.0"\n[build]\nsources = ["src/leaf.nsx"]\n',
                encoding="utf-8",
                newline="\n",
            )
            assert _run(["git", "add", "."], cwd=git_repo).returncode == 0
            assert _run(["git", "commit", "-q", "-m", "v0.1.0"], cwd=git_repo).returncode == 0
            assert _run(["git", "tag", "-a", "v0.1.0", "-m", "annotated release"], cwd=git_repo).returncode == 0
            assert _run(["git", "branch", "untagged-branch"], cwd=git_repo).returncode == 0

            # Offline local git repo 2: lightweight tag v0.0.1 followed by second commit tested via short rev SHA.
            rev_repo = root / "rev_ip"
            rev_repo.mkdir()
            assert _run(["git", "init", "-q"], cwd=rev_repo).returncode == 0
            assert _run(["git", "config", "user.email", "ci@example.com"], cwd=rev_repo).returncode == 0
            assert _run(["git", "config", "user.name", "NSX CI"], cwd=rev_repo).returncode == 0
            assert _run(["git", "config", "commit.gpgsign", "false"], cwd=rev_repo).returncode == 0
            assert _run(["git", "config", "tag.gpgSign", "false"], cwd=rev_repo).returncode == 0
            (rev_repo / "src").mkdir()
            (rev_repo / "src" / "old.nsx").write_text(
                "declare OldMod { output y; }\nmodule OldMod { y = 0; }\n",
                encoding="utf-8",
                newline="\n",
            )
            (rev_repo / "nsx.toml").write_text(
                '[package]\nname = "rev_ip"\n[build]\nsources = ["src/old.nsx"]\n',
                encoding="utf-8",
                newline="\n",
            )
            assert _run(["git", "add", "."], cwd=rev_repo).returncode == 0
            assert _run(["git", "commit", "-q", "-m", "old commit"], cwd=rev_repo).returncode == 0
            assert _run(["git", "tag", "v0.0.1"], cwd=rev_repo).returncode == 0

            (rev_repo / "src" / "scale.nsx").write_text(
                "declare RevAdder { input x[8]; output y[8]; }\n"
                "module RevAdder { y = x + 8'd5; }\n",
                encoding="utf-8",
                newline="\n",
            )
            (rev_repo / "nsx.toml").write_text(
                '[package]\nname = "rev_ip"\n[build]\nsources = ["src/scale.nsx"]\n',
                encoding="utf-8",
                newline="\n",
            )
            assert _run(["git", "add", "."], cwd=rev_repo).returncode == 0
            assert _run(["git", "commit", "-q", "-m", "rev commit"], cwd=rev_repo).returncode == 0
            rev_sha = _run(["git", "rev-parse", "HEAD"], cwd=rev_repo).stdout.strip()[:8]

            git_url = git_repo.resolve().as_uri()
            rev_url = rev_repo.resolve().as_uri()

            # Shared diamond dependency core_pkg (with its own [test].sources that must not leak into app synth build)
            core_pkg = root / "core_pkg"
            (core_pkg / "include").mkdir(parents=True)
            (core_pkg / "src").mkdir()
            (core_pkg / "tests").mkdir()
            (core_pkg / "include" / "core_defs.h").write_text("#define CORE_INC 8'd1\n", encoding="utf-8", newline="\n")
            (core_pkg / "src" / "core.nsx").write_text(
                '#include "core_defs.h"\n'
                "declare CoreUnit { input x[8]; output y[8]; }\n"
                "module CoreUnit { y = x + CORE_INC; }\n",
                encoding="utf-8",
                newline="\n",
            )
            (core_pkg / "tests" / "core_tb.nsx").write_text(
                "declare CoreTb simulation { output ok; }\nmodule CoreTb { ok = 1; }\n",
                encoding="utf-8",
                newline="\n",
            )
            (core_pkg / "nsx.toml").write_text(
                '[package]\nname = "core_pkg"\n[build]\nsources = ["src/core.nsx"]\n'
                '[test]\nsources = ["tests/core_tb.nsx"]\n',
                encoding="utf-8",
                newline="\n",
            )

            # Diamond branch A: mid_a -> core_pkg (path) + git_ip (annotated tag v0.1.0)
            mid_a = root / "mid_a"
            (mid_a / "src").mkdir(parents=True)
            (mid_a / "src" / "mid_a.nsx").write_text(
                "declare MidStageA { input a[8]; output b[8]; }\n"
                "module MidStageA {\n"
                "    CoreUnit c;\n"
                "    GitLeaf u;\n"
                "    c.x = a;\n"
                "    u.d = c.y;\n"
                "    b = u.q;\n"
                "}\n",
                encoding="utf-8",
                newline="\n",
            )
            (mid_a / "nsx.toml").write_text(
                '[package]\nname = "mid_a"\n[build]\nsources = ["src/mid_a.nsx"]\n'
                '[dependencies]\n'
                'core_pkg = { path = "../core_pkg" }\n'
                f'git_ip = {{ git = "{git_url}", tag = "v0.1.0" }}\n',
                encoding="utf-8",
                newline="\n",
            )

            # Diamond branch B: mid_b -> core_pkg (path)
            mid_b = root / "mid_b"
            (mid_b / "src").mkdir(parents=True)
            (mid_b / "src" / "mid_b.nsx").write_text(
                "declare MidStageB { input a[8]; output b[8]; }\n"
                "module MidStageB {\n"
                "    CoreUnit c;\n"
                "    c.x = a;\n"
                "    b = c.y;\n"
                "}\n",
                encoding="utf-8",
                newline="\n",
            )
            (mid_b / "nsx.toml").write_text(
                '[package]\nname = "mid_b"\n[build]\nsources = ["src/mid_b.nsx"]\n'
                '[dependencies]\ncore_pkg = { path = "../core_pkg" }\n',
                encoding="utf-8",
                newline="\n",
            )

            # Root app -> mid_a (path) + mid_b (path) + rev_ip (git short rev)
            app = root / "app"
            (app / "src").mkdir(parents=True)
            (app / "src" / "main.nsx").write_text(
                '#include "ip_defs.h"\n'
                '#include "core_defs.h"\n'
                "declare AppTop { input x[8]; output y[8]; }\n"
                "module AppTop {\n"
                "    MidStageA ma;\n"
                "    MidStageB mb;\n"
                "    RevAdder r;\n"
                "    ma.a = x;\n"
                "    mb.a = ma.b;\n"
                "    r.x = mb.b;\n"
                "    y = r.y + IP_INC + CORE_INC;\n"
                "}\n",
                encoding="utf-8",
                newline="\n",
            )
            (app / "nsx.toml").write_text(
                '[package]\nname = "app"\nversion = "0.2.0"\nedition = "1.0"\n'
                '[build]\nsources = ["src/main.nsx"]\ntop = "AppTop"\n'
                '[dependencies]\n'
                'mid_a = { path = "../mid_a" }\n'
                'mid_b = { path = "../mid_b" }\n'
                f'rev_ip = {{ git = "{rev_url}", rev = "{rev_sha}" }}\n',
                encoding="utf-8",
                newline="\n",
            )

            # Concurrent uncached git dependency resolution: two parallel `nsx check` processes must not race/clobber.
            p1 = subprocess.Popen([str(nsx), "check"], cwd=app / "src", env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
            p2 = subprocess.Popen([str(nsx), "check"], cwd=app / "src", env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
            _, err1 = p1.communicate()
            _, err2 = p2.communicate()
            assert p1.returncode == 0, f"concurrent nsx check #1 failed: {err1}"
            assert p2.returncode == 0, f"concurrent nsx check #2 failed: {err2}"

            # Clear target/.deps so `nsx fmt` also exercises uncached transitive git + path header resolution.
            if (app / "target").exists():
                _clear_readonly_tree(app / "target")
                shutil.rmtree(app / "target")

            fc_app = _run([str(nsx), "fmt", "--check"], cwd=app / "src", env=env)
            assert fc_app.returncode == 1 and fc_app.stdout.strip() == "src/main.nsx", (
                f"nsx fmt --check with transitive/git headers failed ({fc_app.returncode}): {fc_app.stderr}"
            )
            fm_app = _run([str(nsx), "fmt"], cwd=app / "src", env=env)
            assert fm_app.returncode == 0, f"nsx fmt with transitive/git headers failed: {fm_app.stderr}"
            fc_app_clean = _run([str(nsx), "fmt", "--check"], cwd=app / "src", env=env)
            assert fc_app_clean.returncode == 0, f"nsx fmt --check after fmt failed: {fc_app_clean.stderr}"

            ck = _run([str(nsx), "check"], cwd=app / "src", env=env)
            assert ck.returncode == 0, f"multi-pkg nsx check failed: {ck.stderr}"
            bd = _run([str(nsx), "build"], cwd=app / "src", env=env)
            assert bd.returncode == 0, f"multi-pkg nsx build failed: {bd.stderr}"
            # Second build hits local target/.deps cache deterministically
            bd2 = _run([str(nsx), "build"], cwd=app, env=env)
            assert bd2.returncode == 0, f"cached multi-pkg nsx build failed: {bd2.stderr}"
            app_sv = (app / "target" / "app.sv").read_text(encoding="utf-8")
            for mod_name in ("module CoreUnit(", "module GitLeaf(", "module RevAdder(",
                             "module MidStageA(", "module MidStageB(", "module AppTop("):
                assert mod_name in app_sv, f"missing {mod_name} in generated SV"
            assert "CoreTb" not in app_sv and "OldMod" not in app_sv

            # Invalid [dependencies] schema, git tag/rev errors, package.name mismatch, and self-cycle
            bad_dep_cases = [
                ('[package]\nname = "b"\n[build]\nsources = ["a.nsx"]\n[dependencies]\nx = "0.1.0"\n', ""),
                ('[package]\nname = "b"\n[build]\nsources = ["a.nsx"]\n[dependencies]\nx = {}\n', ""),
                ('[package]\nname = "b"\n[build]\nsources = ["a.nsx"]\n[dependencies]\nx = { path = "" }\n', ""),
                ('[package]\nname = "b"\n[build]\nsources = ["a.nsx"]\n[dependencies]\nx = { path = "../mid_a", git = "file:///x", tag = "v1" }\n', ""),
                ('[package]\nname = "b"\n[build]\nsources = ["a.nsx"]\n[dependencies]\nx = { path = "../mid_a", tag = "v1" }\n', ""),
                ('[package]\nname = "b"\n[build]\nsources = ["a.nsx"]\n[dependencies]\nx = { git = "file:///x" }\n', ""),
                ('[package]\nname = "b"\n[build]\nsources = ["a.nsx"]\n[dependencies]\nx = { git = "file:///x", tag = "v1", rev = "abc" }\n', ""),
                ('[package]\nname = "b"\n[build]\nsources = ["a.nsx"]\n[dependencies]\nx = { git = "file:///x", branch = "main" }\n', ""),
                ('[package]\nname = "b"\n[build]\nsources = ["a.nsx"]\n[dependencies]\nx = { path = "../core_pkg" }\nx = { path = "../mid_b" }\n', ""),
                ('[package]\nname = "b"\n[build]\nsources = ["a.nsx"]\n[dependencies]\n[dependencies]\n', ""),
                ('[package]\nname = "b"\n[build]\nsources = ["a.nsx"]\n[dependencies]\nx = { path = "../no_such_pkg" }\n', "not found"),
                ('[package]\nname = "b"\n[build]\nsources = ["a.nsx"]\n[dependencies]\nwrong_alias = { path = "../core_pkg" }\n', "mismatch"),
                (f'[package]\nname = "b"\n[build]\nsources = ["a.nsx"]\n[dependencies]\ngit_ip = {{ git = "{git_url}", tag = "v9.9.9" }}\n', "v9.9.9"),
                (f'[package]\nname = "b"\n[build]\nsources = ["a.nsx"]\n[dependencies]\ngit_ip = {{ git = "{git_url}", tag = "untagged-branch" }}\n', "untagged-branch"),
                (f'[package]\nname = "b"\n[build]\nsources = ["a.nsx"]\n[dependencies]\nrev_ip = {{ git = "{rev_url}", rev = "deadbeef0000" }}\n', "deadbeef0000"),
                ('[package]\nname = "b"\n[build]\nsources = ["a.nsx"]\n[dependencies]\nb = { path = "." }\n', "cycle"),
            ]
            bd_dir = root / "bad_dep"
            bd_dir.mkdir()
            (bd_dir / "a.nsx").write_text("declare A { output y; }\nmodule A { y = 1; }\n", encoding="utf-8", newline="\n")
            for idx, (btxt, expected_err) in enumerate(bad_dep_cases):
                (bd_dir / "nsx.toml").write_text(btxt, encoding="utf-8", newline="\n")
                res = _run([str(nsx), "check"], cwd=bd_dir, env=env)
                assert res.returncode == 1 and res.stderr.strip(), f"bad dep {idx} should fail"
                if expected_err:
                    assert expected_err in res.stderr, f"case {idx}: expected '{expected_err}' in '{res.stderr}'"

            # Mutual cycle A -> B -> A
            cyc_a = root / "cyc_a"
            cyc_b = root / "cyc_b"
            cyc_a.mkdir()
            cyc_b.mkdir()
            (cyc_a / "a.nsx").write_text("declare A { output y; }\nmodule A { y = 1; }\n", encoding="utf-8", newline="\n")
            (cyc_b / "b.nsx").write_text("declare B { output y; }\nmodule B { y = 1; }\n", encoding="utf-8", newline="\n")
            (cyc_a / "nsx.toml").write_text(
                '[package]\nname = "cyc_a"\n[build]\nsources = ["a.nsx"]\n[dependencies]\ncyc_b = { path = "../cyc_b" }\n',
                encoding="utf-8",
                newline="\n",
            )
            (cyc_b / "nsx.toml").write_text(
                '[package]\nname = "cyc_b"\n[build]\nsources = ["b.nsx"]\n[dependencies]\ncyc_a = { path = "../cyc_a" }\n',
                encoding="utf-8",
                newline="\n",
            )
            cyc_res = _run([str(nsx), "build"], cwd=cyc_a, env=env)
            assert cyc_res.returncode == 1 and "cycle" in cyc_res.stderr

            # Relative local git = "../../git_ip" declared in nested/sub/app/nsx.toml must resolve
            # relative to declaring nsx.toml (nested/git_ip, which is missing), NOT cwd (nested/sub/app/src -> nested/sub/git_ip).
            rel_git_ws = root / "nested" / "sub" / "app"
            (rel_git_ws / "src").mkdir(parents=True)
            shutil.copytree(git_repo, root / "nested" / "sub" / "git_ip")
            (rel_git_ws / "src" / "m.nsx").write_text(
                "declare M { output y; }\nmodule M { y = 1; }\n",
                encoding="utf-8",
                newline="\n",
            )
            (rel_git_ws / "nsx.toml").write_text(
                '[package]\nname = "rel_git_app"\n[build]\nsources = ["src/m.nsx"]\n'
                '[dependencies]\ngit_ip = { git = "../../git_ip", tag = "v0.1.0" }\n',
                encoding="utf-8",
                newline="\n",
            )
            rel_git_res = _run([str(nsx), "check"], cwd=rel_git_ws / "src", env=env)
            assert rel_git_res.returncode == 1 and rel_git_res.stderr.strip(), (
                "missing relative git path must resolve against declaring nsx.toml, not cwd"
            )

            # Symlink safety (CWE-59): failed tag cleanup must never add write permission to symlink targets.
            if os.name == "posix":
                ext_ro = root / "external_readonly.txt"
                ext_ro.write_text("secret\n", encoding="utf-8")
                ext_ro.chmod(0o444)
                sym_repo = root / "sym_repo"
                sym_repo.mkdir()
                assert _run(["git", "init", "-q"], cwd=sym_repo).returncode == 0
                assert _run(["git", "config", "user.email", "ci@example.com"], cwd=sym_repo).returncode == 0
                assert _run(["git", "config", "user.name", "NSX CI"], cwd=sym_repo).returncode == 0
                (sym_repo / "ext_link").symlink_to(ext_ro)
                (sym_repo / "nsx.toml").write_text(
                    '[package]\nname = "sym_repo"\n[build]\nsources = ["a.nsx"]\n',
                    encoding="utf-8",
                    newline="\n",
                )
                assert _run(["git", "add", "."], cwd=sym_repo).returncode == 0
                assert _run(["git", "commit", "-q", "-m", "with symlink"], cwd=sym_repo).returncode == 0
                sym_app = root / "sym_app"
                sym_app.mkdir()
                (sym_app / "a.nsx").write_text("declare A { output y; }\nmodule A { y = 1; }\n", encoding="utf-8", newline="\n")
                (sym_app / "nsx.toml").write_text(
                    '[package]\nname = "sym_app"\n[build]\nsources = ["a.nsx"]\n'
                    f'[dependencies]\nsym_repo = {{ git = "{sym_repo.resolve().as_uri()}", tag = "missing-tag" }}\n',
                    encoding="utf-8",
                    newline="\n",
                )
                assert _run([str(nsx), "check"], cwd=sym_app, env=env).returncode == 1
                assert (ext_ro.stat().st_mode & 0o222) == 0, "cleanup must not follow symlinks to chmod external files"
        finally:
            _clear_readonly_tree(root)


def test_fmt_test_sources_and_dep_isolation(nsx: Path, nsxc: Path) -> None:
    """CLI-1.0-002, CLI-1.0-009, CLI-1.1-007, CLI-1.2-003, CLI-1.2-004: fmt includes test.sources and skips deps."""
    with tempfile.TemporaryDirectory(prefix="nsx_cli_fmt_iso_") as tmp:
        root = Path(tmp)

        ext_dep = root / "ext_dep"
        (ext_dep / "src").mkdir(parents=True)
        ext_unformatted = "declare ExtDep{input a;output y;}\nmodule ExtDep{y=a;}\n"
        ext_file = ext_dep / "src" / "ext.nsx"
        ext_file.write_text(ext_unformatted, encoding="utf-8", newline="\n")
        (ext_dep / "nsx.toml").write_text(
            '[package]\nname = "ext_dep"\n[build]\nsources = ["src/ext.nsx"]\n',
            encoding="utf-8",
            newline="\n",
        )

        app = root / "app"
        (app / "src").mkdir(parents=True)
        (app / "tests").mkdir(parents=True)
        shared_messy = "declare Shared{input x;output y;}\nmodule Shared{y=x;}\n"
        tb_messy = "declare Tb simulation{output ok;}\nmodule Tb{Shared s;s.x=1;ok=s.y;}\n"
        shared_p = app / "src" / "shared.nsx"
        tb_p = app / "tests" / "tb.nsx"
        shared_p.write_text(shared_messy, encoding="utf-8", newline="\n")
        tb_p.write_text(tb_messy, encoding="utf-8", newline="\n")
        (app / "nsx.toml").write_text(
            '[package]\nname = "app"\n'
            '[build]\nsources = ["src/shared.nsx"]\n'
            '[test]\nsources = ["./src/shared.nsx", "tests/tb.nsx"]\n'
            '[dependencies]\next_dep = { path = "../ext_dep" }\n',
            encoding="utf-8",
            newline="\n",
        )

        fc = _run([str(nsx), "fmt", "--check"], cwd=app)
        assert fc.returncode == 1, fc.stderr
        reported = fc.stdout.strip().splitlines()
        assert reported == ["src/shared.nsx", "tests/tb.nsx"], f"expected deduplicated own files, got {reported}"
        assert ext_file.read_text(encoding="utf-8") == ext_unformatted

        # Range formatting (--lines) also works on [test].sources targets without touching build.sources or ext_dep
        rf = _run([str(nsx), "fmt", "--lines", "2:2", "tests/tb.nsx"], cwd=app)
        assert rf.returncode == 0, rf.stderr
        assert shared_p.read_text(encoding="utf-8") == shared_messy
        assert ext_file.read_text(encoding="utf-8") == ext_unformatted

        fm = _run([str(nsx), "fmt"], cwd=app)
        assert fm.returncode == 0, fm.stderr
        assert _run([str(nsx), "fmt", "--check"], cwd=app).returncode == 0
        # External dependency file must never be formatted or modified!
        assert ext_file.read_text(encoding="utf-8") == ext_unformatted

        # Syntax error in test.sources must roll back / prevent writing build.sources
        shared_p.write_text(shared_messy, encoding="utf-8", newline="\n")
        tb_broken = "declare Tb simulation { output ok; }\nmodule Tb { ok = ; }\n"
        tb_p.write_text(tb_broken, encoding="utf-8", newline="\n")
        assert _run([str(nsx), "fmt", "--check"], cwd=app).returncode == 2
        assert _run([str(nsx), "fmt"], cwd=app).returncode == 2
        assert shared_p.read_text(encoding="utf-8") == shared_messy


def test_nsx_lint_rules_and_options(nsx: Path, nsxc: Path) -> None:
    """CLI-1.3-001..006: nsx lint W5001..W5005, dep warning isolation, --deny-warnings, --diagnostics-json."""
    with tempfile.TemporaryDirectory(prefix="nsx_cli_lint_") as tmp:
        root = Path(tmp)

        # External dependency intentionally contains W5001/W5002/W5003 warnings;
        # own package must NOT fail --deny-warnings because of external dependency warnings.
        noisy_dep = root / "noisy_dep"
        (noisy_dep / "src").mkdir(parents=True)
        (noisy_dep / "nsx.toml").write_text(
            '[package]\nname = "noisy_dep"\n[build]\nsources = ["src/dep.nsx"]\n',
            encoding="utf-8",
            newline="\n",
        )
        (noisy_dep / "src" / "dep.nsx").write_text(
            "declare NoisyDep {\n"
            "    input a[8];\n"
            "    output y[4];\n"
            "}\n\n"
            "module NoisyDep {\n"
            "    wire unused_dep_wire;\n"
            "    y = a;\n"
            "}\n",
            encoding="utf-8",
            newline="\n",
        )

        app = root / "app"
        (app / "src").mkdir(parents=True)
        (app / "nsx.toml").write_text(
            '[package]\nname = "app"\n[build]\nsources = ["src/main.nsx"]\n'
            'top = "AppTop"\n'
            '[dependencies]\nnoisy_dep = { path = "../noisy_dep" }\n',
            encoding="utf-8",
            newline="\n",
        )
        clean_main = (
            "declare AppTop {\n"
            "    input x[8];\n"
            "    output y[4];\n"
            "}\n\n"
            "module AppTop {\n"
            "    NoisyDep u;\n"
            "    u.a = x;\n"
            "    y = u.y;\n"
            "}\n"
        )
        (app / "src" / "main.nsx").write_text(clean_main, encoding="utf-8", newline="\n")

        clean_json = root / "clean_lint.json"
        r_clean = _run(
            [str(nsx), "lint", "--deny-warnings", "--diagnostics-json", str(clean_json)],
            cwd=app / "src",
        )
        assert r_clean.returncode == 0 and r_clean.stderr == "", r_clean.stderr
        assert json.loads(clean_json.read_text(encoding="utf-8")) == []

        # Inject W5001..W5005 into own package and verify detection, JSON schema, and exit codes.
        warn_main = (
            "declare CombLut interface {\n"
            "    input a[4];\n"
            "    output y[4];\n"
            "}\n\n"
            "declare AppTop {\n"
            "    input x[8], go;\n"
            "    output y[4], undriven_out;\n"
            "}\n\n"
            "module AppTop {\n"
            "    NoisyDep u;\n"
            "    CombLut c1, c2;\n"
            "    wire unused_w[4];\n"
            "    reg const_r[4] = 4'd1;\n"
            "    state_name IDLE, STUCK, ORPHAN;\n"
            "    u.a = x;\n"
            "    c1.a = c2.y ^ u.y;\n"
            "    c2.a = c1.y;\n"
            "    y = x + { 4'd0, const_r } + { 4'd0, c1.y };\n"
            "    state IDLE {\n"
            "        if (go) goto STUCK;\n"
            "    }\n"
            "    state STUCK {\n"
            "    }\n"
            "    state ORPHAN {\n"
            "        goto IDLE;\n"
            "    }\n"
            "}\n"
        )
        (app / "src" / "main.nsx").write_text(warn_main, encoding="utf-8", newline="\n")

        warn_json = app / "warn_lint.json"
        r_allow = _run([str(nsx), "lint", f"--diagnostics-json={warn_json}"], cwd=app)
        assert r_allow.returncode == 0, f"warnings without --deny-warnings must exit 0: {r_allow.stderr}"
        diags = json.loads(warn_json.read_text(encoding="utf-8"))
        codes = {d["code"] for d in diags}
        assert {"W5001", "W5002", "W5003", "W5004", "W5005"} <= codes, f"missing codes in {diags}"
        for d in diags:
            assert d["schema_version"] == "1.0"
            assert d["severity"] == "warning"
            assert d["stage"] == "lint"
            assert d["file"] == "src/main.nsx", f"external dep diagnostic leaked: {d}"
            assert d["line"] >= 1 and d["column"] >= 1
            assert d["end_line"] >= d["line"]

        r_deny = _run([str(nsx), "lint", "--deny-warnings"], cwd=app)
        assert r_deny.returncode == 1, f"--deny-warnings with warnings must exit 1, got {r_deny.returncode}"
        assert "warning [W5001]" in r_deny.stderr and "warning [W5005]" in r_deny.stderr

        # Compile error (E*) -> exit 1 even without --deny-warnings.
        (app / "src" / "main.nsx").write_text(
            "declare AppTop { output y; }\nmodule AppTop { y = missing_ident; }\n",
            encoding="utf-8",
            newline="\n",
        )
        err_json = app / "err_lint.json"
        r_err = _run([str(nsx), "lint", "--diagnostics-json", str(err_json)], cwd=app)
        assert r_err.returncode == 1
        err_diags = json.loads(err_json.read_text(encoding="utf-8"))
        assert any(d["code"] == "E4021" and d["severity"] == "error" for d in err_diags)

        # CLI argument / I/O / manifest errors -> exit 2.
        (app / "src" / "main.nsx").write_text(clean_main, encoding="utf-8", newline="\n")
        assert _run([str(nsx), "lint", "--unknown-flag"], cwd=app).returncode == 2
        assert _run([str(nsx), "lint", "--diagnostics-json"], cwd=app).returncode == 2
        assert _run([str(nsx), "lint", "extra.nsx"], cwd=app).returncode == 2
        assert _run(
            [str(nsx), "lint", "--diagnostics-json", str(app / "no_such_dir" / "d.json")],
            cwd=app,
        ).returncode == 2
        if os.name == "posix" and hasattr(os, "geteuid") and os.geteuid() != 0:
            locked_inc = app / "src" / "locked.nsxh"
            locked_inc.write_text("// locked\n", encoding="utf-8", newline="\n")
            (app / "src" / "main.nsx").write_text(
                '#include "locked.nsxh"\n' + clean_main,
                encoding="utf-8",
                newline="\n",
            )
            locked_inc.chmod(0o000)
            try:
                assert _run([str(nsx), "lint"], cwd=app).returncode == 2
            finally:
                locked_inc.chmod(0o644)


def test_nsx_verify_bmc_prove_and_waveforms(nsx: Path, nsxc: Path) -> None:
    """CLI-1.4-001..006: nsx verify zero-testbench BMC, --prove, --wave (.vcd/.json), --emit-smt2, --json."""
    with tempfile.TemporaryDirectory(prefix="nsx_cli_verify_") as tmp:
        root = Path(tmp)

        # 1. Zero-testbench direct verification on reg_fsm_conflict.nsx and mem_hazard.nsx
        reg_fsm = REPO_ROOT / "test" / "sim_runtime" / "reg_fsm_conflict.nsx"
        mem_haz = REPO_ROOT / "test" / "sim_runtime" / "mem_hazard.nsx"
        reg_vcd = root / "reg_fsm.vcd"
        reg_json = root / "reg_fsm.json"
        mem_json = root / "mem_haz.json"
        smt_p = root / "reg_fsm.smt2"

        r1 = _run(
            [
                str(nsx),
                "verify",
                "--bound",
                "4",
                "--wave",
                str(reg_vcd),
                "--emit-smt2",
                str(smt_p),
                "--json",
                str(reg_fsm),
            ],
            cwd=root,
        )
        assert r1.returncode == 1, f"expected violation exit 1, got {r1.returncode}: {r1.stderr}"
        assert "NSX-3.2-018" in r1.stderr and "NSX-4.3-015" in r1.stderr
        rep1 = json.loads(r1.stdout)
        assert rep1["overall_status"] == "VIOLATED"
        assert reg_vcd.is_file()
        vcd_txt = reg_vcd.read_text(encoding="utf-8")
        assert "$timescale 1ns $end" in vcd_txt and "$dumpvars" in vcd_txt
        assert "FSM_state" in vcd_txt
        assert smt_p.is_file() and "(set-logic QF_ABV)" in smt_p.read_text(encoding="utf-8")

        r1_j = _run([str(nsx), "verify", "--wave", str(reg_json), str(reg_fsm)], cwd=root)
        assert r1_j.returncode == 1 and reg_json.is_file()
        wj1 = json.loads(reg_json.read_text(encoding="utf-8"))
        assert wj1["schema_version"] == "1.0"
        assert wj1["violation_cycle"] == 0

        r2 = _run([str(nsx), "verify", "--wave", str(mem_json), str(mem_haz)], cwd=root)
        assert r2.returncode == 1 and mem_json.is_file()
        assert "NSX-5.3-031" in r2.stderr and "NSX-1.4-021" in r2.stderr
        wj2 = json.loads(mem_json.read_text(encoding="utf-8"))
        assert len(wj2["violations"]) >= 2

        # 2. Manifest + [dependencies] project mode with --top, BMC SAFE (exit 0), and --prove PROVED (exit 0)
        dep = root / "dep_pkg"
        (dep / "src").mkdir(parents=True)
        (dep / "nsx.toml").write_text(
            '[package]\nname = "dep_pkg"\n[build]\nsources = ["src/adder.nsx"]\n',
            encoding="utf-8",
            newline="\n",
        )
        (dep / "src" / "adder.nsx").write_text(
            "declare Adder { input a[4], b[4]; output s[4]; }\nmodule Adder { s = a + b; }\n",
            encoding="utf-8",
            newline="\n",
        )

        app = root / "verify_app"
        (app / "src").mkdir(parents=True)
        (app / "nsx.toml").write_text(
            '[package]\nname = "verify_app"\n'
            '[build]\nsources = ["src/top.nsx"]\ntop = "SafeTop"\n'
            'options = ["--reset-polarity", "active-low"]\n'
            '[dependencies]\ndep_pkg = { path = "../dep_pkg" }\n',
            encoding="utf-8",
            newline="\n",
        )
        (app / "src" / "top.nsx").write_text(
            "declare SafeTop { input en, x[4]; output y[4]; }\n"
            "module SafeTop {\n"
            "    Adder u;\n"
            "    reg acc[4] = 4'd0;\n"
            "    u.a = acc;\n"
            "    u.b = x;\n"
            "    if (en) acc := u.s; else acc := acc;\n"
            "    y = acc;\n"
            "}\n"
            "declare BadAlt { input c1, c2; output z[4]; }\n"
            "module BadAlt {\n"
            "    if (c1) z = 4'd1;\n"
            "    if (c2) z = 4'd2;\n"
            "}\n",
            encoding="utf-8",
            newline="\n",
        )

        unused_wave = root / "should_not_exist.vcd"
        ok_prove = _run(
            [str(nsx), "verify", "--prove", "--bound", "6", "--wave", str(unused_wave), "--json"],
            cwd=app / "src",
        )
        assert ok_prove.returncode == 0, f"expected PROVED exit 0: {ok_prove.stderr}"
        assert json.loads(ok_prove.stdout)["overall_status"] == "PROVED"
        assert not unused_wave.exists(), "safe verification must not write counterexample --wave"

        bad_top = _run([str(nsx), "verify", "--top", "BadAlt", "--json"], cwd=app)
        assert bad_top.returncode == 1
        assert json.loads(bad_top.stdout)["module"] == "BadAlt"

        # 3. Error exit codes: compile error -> 1; CLI/manifest/IO errors -> 2
        broken = root / "broken.nsx"
        broken.write_text("declare B { output y; }\nmodule B { y = ; }\n", encoding="utf-8")
        assert _run([str(nsx), "verify", str(broken)], cwd=root).returncode == 1

        assert _run([str(nsx), "verify", "--unknown-opt", str(reg_fsm)], cwd=root).returncode == 2
        assert _run([str(nsx), "verify", "--top", "--prove", str(reg_fsm)], cwd=root).returncode == 2
        assert _run([str(nsx), "verify", "--top=123bad", str(reg_fsm)], cwd=root).returncode == 2
        assert _run([str(nsx), "verify", "--json", "--emit-smt2", "-", str(reg_fsm)], cwd=root).returncode == 2
        assert _run([str(nsx), "verify", "--bound", "-1", str(reg_fsm)], cwd=root).returncode == 2
        assert _run([str(nsx), "verify", "--wave", "bad.txt", str(reg_fsm)], cwd=root).returncode == 2
        assert _run([str(nsx), "verify", str(root / "nonexistent.nsx")], cwd=root).returncode == 2

        smt_stdout = _run([str(nsx), "verify", "--emit-smt2", "-", str(reg_fsm)], cwd=root)
        assert smt_stdout.returncode == 1
        assert "(set-logic QF_ABV)" in smt_stdout.stdout
        assert "nsx verify: module" not in smt_stdout.stdout
        assert "nsx verify: module" in smt_stdout.stderr


def test_cli_opt_level_and_debug_map(nsx: Path, nsxc: Path) -> None:
    """CLI-1.0-005, CLI-1.0-006, CLI-1.1-003, CLI-2.0-009, CLI-2.0-012: -O0/-O1/-O2, --debug, --emit-debug-map."""
    with tempfile.TemporaryDirectory(prefix="nsx_cli_optdbg_") as tmp:
        root = Path(tmp)
        env = os.environ.copy()
        env["NSXC"] = str(nsxc)

        src = root / "fsm_cnt.nsx"
        src.write_text(
            "declare FsmCnt {\n"
            "    input go;\n"
            "    output q[4];\n"
            "}\n"
            "module FsmCnt {\n"
            "    reg cnt[4] = 4'd0;\n"
            "    wire step_w[4];\n"
            "    state_name IDLE, RUN;\n"
            "    step_w = cnt + 4'd1;\n"
            "    state IDLE { if (go) goto RUN; }\n"
            "    state RUN { cnt := step_w; goto IDLE; }\n"
            "    q = cnt;\n"
            "}\n",
            encoding="utf-8",
            newline="\n",
        )

        # 既定値（フラグなし）と明示 -O2 の生成 SV が完全一致し、opt_level が O2 であることを確認する。
        sv_def = root / "def.sv"
        sv_o2 = root / "o2.sv"
        core_def = root / "def.core.json"
        assert _run([str(nsxc), "--emit-core-ir", str(core_def), "--output", str(sv_def), str(src)]).returncode == 0
        assert _run([str(nsxc), "-O2", "--output", str(sv_o2), str(src)]).returncode == 0
        assert sv_def.read_text(encoding="utf-8") == sv_o2.read_text(encoding="utf-8")
        cfg_def = json.loads(core_def.read_text(encoding="utf-8"))["config"]
        assert cfg_def["opt_level"] == "O2" and cfg_def["debug"] is False

        # --debug 指定時は -O0 が適用され、<out>.debug.json が自動生成されることを確認する。
        sv_dbg = root / "dbg_out.sv"
        dbg_auto = root / "dbg_out.debug.json"
        assert _run([str(nsxc), "--debug", "--output", str(sv_dbg), str(src)]).returncode == 0
        assert sv_dbg.is_file() and dbg_auto.is_file()
        dmap = json.loads(dbg_auto.read_text(encoding="utf-8"))
        assert dmap["module"] == "FsmCnt" and dmap["opt_level"] == "O0" and dmap["debug"] is True
        assert any(s["kind"] == "state_enum" for s in dmap["signals"])

        # 後勝ち規則（--debug の後に -O1）および --emit-debug-map=FILE 指定を確認する。
        explicit_map = root / "custom.map.json"
        r_override = _run([
            str(nsxc), "--debug", "-O1", f"--emit-debug-map={explicit_map}", "--check", str(src)
        ])
        assert r_override.returncode == 0, r_override.stderr
        cmap = json.loads(explicit_map.read_text(encoding="utf-8"))
        assert cmap["opt_level"] == "O1" and cmap["debug"] is True

        # マニフェスト build.options の -O0/--debug と nsx check / nsx build での CLI 後勝ち上書きを確認する。
        proj = root / "dbg_proj"
        (proj / "src").mkdir(parents=True)
        shutil.copyfile(src, proj / "src" / "main.nsx")
        (proj / "nsx.toml").write_text(
            '[package]\nname = "dbg_proj"\n[build]\nsources = ["src/main.nsx"]\n'
            'options = ["-O0", "--debug"]\n',
            encoding="utf-8",
            newline="\n",
        )
        assert _run([str(nsx), "check", "-O1"], cwd=proj, env=env).returncode == 0
        assert _run([str(nsx), "lint"], cwd=proj, env=env).returncode == 0
        assert _run([str(nsx), "build", "-O2"], cwd=proj, env=env).returncode == 0
        proj_map = json.loads((proj / "target" / "dbg_proj.debug.json").read_text(encoding="utf-8"))
        assert proj_map["opt_level"] == "O2" and proj_map["debug"] is True

        # 不正な最適化フラグや引数欠落は非ゼロ終了・標準エラー出力で拒否されることを確認する。
        for bad_cmd in (
            [str(nsxc), "-O3", "--check", str(src)],
            [str(nsxc), "-O", "--check", str(src)],
            [str(nsxc), "--emit-debug-map"],
            [str(nsx), "build", "-O3"],
            [str(nsx), "check", "--emit-debug-map", str(root / "no.json")],
        ):
            bad_res = _run(bad_cmd, cwd=proj, env=env)
            assert bad_res.returncode != 0 and bad_res.stderr.strip(), bad_cmd


def test_nsx_sim_and_test_subcommands(nsx: Path, nsxc: Path) -> None:
    """CLI-1.5-001..007: nsx sim and nsx test manifest/file modes, wave/json, parallel test runner."""
    with tempfile.TemporaryDirectory(prefix="nsx_cli_simtest_") as tmp:
        root = Path(tmp)

        # 外部依存パッケージ（自身の simulation モジュールを含めておき、nsx test から除外されることも検証する）
        dep = root / "alu_dep"
        (dep / "src").mkdir(parents=True)
        (dep / "nsx.toml").write_text(
            '[package]\nname = "alu_dep"\n[build]\nsources = ["src/alu.nsx"]\n',
            encoding="utf-8",
            newline="\n",
        )
        (dep / "src" / "alu.nsx").write_text(
            "declare DepAdder { input a[8], b[8]; output s[8]; }\n"
            "module DepAdder { s = a + b; }\n"
            "declare DepInternalTb simulation { output ok; }\n"
            "module DepInternalTb { ok = 1; _stop(); }\n",
            encoding="utf-8",
            newline="\n",
        )

        # ルートプロジェクト: build.sources + test.sources
        proj = root / "calc_app"
        (proj / "src").mkdir(parents=True)
        (proj / "tests").mkdir(parents=True)
        (proj / "nsx.toml").write_text(
            '[package]\nname = "calc_app"\n'
            '[build]\nsources = ["src/acc.nsx"]\ntop = "AccUnit"\n'
            'options = ["--reset-polarity", "active-low"]\n'
            '[test]\nsources = ["tests/tb_acc.nsx"]\n'
            '[dependencies]\nalu_dep = { path = "../alu_dep" }\n',
            encoding="utf-8",
            newline="\n",
        )
        (proj / "src" / "acc.nsx").write_text(
            "declare AccUnit { input inc[8]; output val[8]; }\n"
            "module AccUnit {\n"
            "    DepAdder add_u;\n"
            "    reg total[8] = 8'd0;\n"
            "    add_u.a = total;\n"
            "    add_u.b = inc;\n"
            "    total := add_u.s;\n"
            "    val = total;\n"
            "}\n",
            encoding="utf-8",
            newline="\n",
        )
        (proj / "tests" / "tb_acc.nsx").write_text(
            "declare TbAccFast simulation { output done; }\n"
            "module TbAccFast {\n"
            "    AccUnit u;\n"
            "    reg step[4] = 4'd0;\n"
            "    u.inc = 8'd3;\n"
            "    step := step + 4'd1;\n"
            "    done = (step == 4'd3);\n"
            "    if (step == 4'd3) {\n"
            '        _display("acc=%d", u.val);\n'
            "        if (u.val == 8'd9) _finish(); else _stop();\n"
            "    }\n"
            "}\n"
            "declare TbAccZero simulation { output done; }\n"
            "module TbAccZero {\n"
            "    AccUnit u;\n"
            "    reg step[4] = 4'd0;\n"
            "    u.inc = 8'd0;\n"
            "    step := step + 4'd1;\n"
            "    done = (step == 4'd2);\n"
            "    if (step == 4'd2) {\n"
            "        if (u.val == 8'd0) _finish(); else _stop();\n"
            "    }\n"
            "}\n",
            encoding="utf-8",
            newline="\n",
        )

        # nsx sim: サブディレクトリからマニフェスト解決 + --top + --wave (.vcd / .json) + 表示出力
        vcd_out = root / "tb_fast.vcd"
        wjson_out = root / "tb_fast.wave.json"
        r_sim_txt = _run(
            [str(nsx), "sim", "--top", "TbAccFast", "--max-cycles", "20", "--wave", str(vcd_out)],
            cwd=proj / "src",
        )
        assert r_sim_txt.returncode == 0, r_sim_txt.stderr
        assert "acc=9" in r_sim_txt.stdout
        assert vcd_out.is_file() and "$dumpvars" in vcd_out.read_text(encoding="utf-8")

        r_sim_json = _run(
            [str(nsx), "sim", "--top=TbAccFast", "--reset-cycles=1", f"--wave={wjson_out}", "--json"],
            cwd=proj,
        )
        assert r_sim_json.returncode == 0, r_sim_json.stderr
        sim_rep = json.loads(r_sim_json.stdout)
        assert sim_rep["module"] == "TbAccFast" and sim_rep["passed"] is True
        assert sim_rep["stop_reason"] == "finish" and "acc=9" in sim_rep["stdout"]
        assert json.loads(wjson_out.read_text(encoding="utf-8"))["module"] == "TbAccFast"

        # nsx sim: マニフェスト外での明示ファイル + --sim-stim 実行とエラー終了コード (1 / 2)
        standalone_dir = root / "standalone_sim"
        standalone_dir.mkdir()
        dut_p = standalone_dir / "pair.nsx"
        dut_p.write_text(
            "declare PairXor { input x[4], y[4]; output z[4]; }\n"
            "module PairXor { z = x ^ y; }\n",
            encoding="utf-8",
            newline="\n",
        )
        stim_p = standalone_dir / "pair.stim"
        stim_p.write_text("drive x=4'hA y=4'h5\nsample z\n", encoding="utf-8", newline="\n")
        r_stim = _run([str(nsx), "sim", "--sim-stim", str(stim_p), "--json", str(dut_p)], cwd=standalone_dir)
        assert r_stim.returncode == 0, r_stim.stderr
        assert json.loads(r_stim.stdout)["scripted_samples"][0]["z"]["hex"] == "f"
        # --sim-stim と --reset-cycles の同時指定は不正オプションとして終了コード 2 で拒否する
        assert (
            _run(
                [str(nsx), "sim", "--sim-stim", str(stim_p), "--reset-cycles=1", str(dut_p)],
                cwd=standalone_dir,
            ).returncode
            == 2
        )

        # パス衝突・オプション不正 -> 2、_stop / コンパイルエラー -> 1
        alias_src = standalone_dir / "collide.json"
        alias_src.write_text(dut_p.read_text(encoding="utf-8"), encoding="utf-8", newline="\n")
        assert _run([str(nsx), "sim", "--wave", str(alias_src), str(alias_src)], cwd=standalone_dir).returncode == 2
        assert _run([str(nsx), "sim", "--wave", "bad.ext", str(dut_p)], cwd=standalone_dir).returncode == 2
        assert _run([str(nsx), "sim", "--unknown", str(dut_p)], cwd=standalone_dir).returncode == 2

        stop_p = standalone_dir / "stop_only.nsx"
        stop_p.write_text(
            "declare StopTb simulation { output f; }\nmodule StopTb { f = 0; _stop(); }\n",
            encoding="utf-8",
            newline="\n",
        )
        assert _run([str(nsx), "sim", str(stop_p)], cwd=standalone_dir).returncode == 1

        # nsx test: 外部依存の DepInternalTb を除外して自パッケージ2件を並列合格 (exit 0)
        r_test_ok = _run([str(nsx), "test", "-j", "2", "--json"], cwd=proj / "src")
        assert r_test_ok.returncode == 0, r_test_ok.stderr
        t_rep = json.loads(r_test_ok.stdout)
        assert t_rep["passed"] is True and t_rep["total"] == 2
        assert [t["module"] for t in t_rep["tests"]] == ["TbAccFast", "TbAccZero"]

        # nsx test: --filter 部分一致および0件一致 (exit 0)
        r_filt = _run([str(nsx), "test", "--filter", "Zero", "--json"], cwd=proj)
        assert r_filt.returncode == 0 and json.loads(r_filt.stdout)["total"] == 1
        r_none = _run([str(nsx), "test", "--filter=NoMatchMod", "--json"], cwd=proj)
        assert r_none.returncode == 0 and json.loads(r_none.stdout)["total"] == 0

        # nsx test: _finish 未到達タイムアウトは不合格 (exit 1)、不正並列数は exit 2
        r_to = _run([str(nsx), "test", "--max-cycles", "2", "--json"], cwd=proj)
        assert r_to.returncode == 1
        assert json.loads(r_to.stdout)["failed_count"] >= 1
        assert _run([str(nsx), "test", "-j", "0"], cwd=proj).returncode == 2


def test_nsx_test_coverage_and_json_report(nsx: Path, nsxc: Path) -> None:
    """CLI-1.5-007, CLI-1.5-008: nsx test --coverage / --coverage-json ガード・行・FSM カバレッジ計測と合算。"""
    with tempfile.TemporaryDirectory(prefix="nsx_cli_cov_") as tmp:
        root = Path(tmp)

        # 外部依存パッケージのモジュールは自パッケージのカバレッジ集計から除外されることを確認する。
        ext_dep = root / "ext_cov_dep"
        (ext_dep / "src").mkdir(parents=True)
        (ext_dep / "nsx.toml").write_text(
            '[package]\nname = "ext_cov_dep"\n[build]\nsources = ["src/ext.nsx"]\n',
            encoding="utf-8",
            newline="\n",
        )
        (ext_dep / "src" / "ext.nsx").write_text(
            "declare ExtBias { input x[8]; output y[8]; }\n"
            "module ExtBias {\n"
            "    if (x == 8'hFF) y = 8'h00;\n"
            "    else y = x + 8'd1;\n"
            "}\n",
            encoding="utf-8",
            newline="\n",
        )

        # 未訪問状態 S_ERR を含む FSM と分岐を持つ自パッケージ DUT を用意し、複数テストベンチの並列合算を確認する。
        proj = root / "cov_proj"
        (proj / "src").mkdir(parents=True)
        (proj / "tests").mkdir(parents=True)
        (proj / "nsx.toml").write_text(
            '[package]\nname = "cov_proj"\n'
            '[build]\nsources = ["src/ctrl.nsx"]\ntop = "CtrlFsm"\n'
            '[test]\nsources = ["tests/tb_ctrl.nsx"]\n'
            '[dependencies]\next_cov_dep = { path = "../ext_cov_dep" }\n',
            encoding="utf-8",
            newline="\n",
        )
        (proj / "src" / "ctrl.nsx").write_text(
            "declare CtrlFsm { input go_a, go_b, err_in; output out_v[8]; }\n"
            "module CtrlFsm {\n"
            "    ExtBias b;\n"
            "    reg acc[8] = 8'd0;\n"
            "    state_name IDLE, PATH_A, PATH_B, S_ERR;\n"
            "    b.x = acc;\n"
            "    out_v = b.y;\n"
            "    state IDLE {\n"
            "        if (go_a) goto PATH_A;\n"
            "        if (go_b) goto PATH_B;\n"
            "        if (err_in) goto S_ERR;\n"
            "    }\n"
            "    state PATH_A {\n"
            "        acc := 8'h10;\n"
            "        goto IDLE;\n"
            "    }\n"
            "    state PATH_B {\n"
            "        acc := 8'h20;\n"
            "        goto IDLE;\n"
            "    }\n"
            "    state S_ERR {\n"
            "        acc := 8'hEE;\n"
            "        goto IDLE;\n"
            "    }\n"
            "}\n",
            encoding="utf-8",
            newline="\n",
        )
        (proj / "tests" / "tb_ctrl.nsx").write_text(
            "declare TbOnlyA simulation { output ok; }\n"
            "module TbOnlyA {\n"
            "    CtrlFsm dut;\n"
            "    reg step[3] = 3'd0;\n"
            "    dut.go_a = (step == 3'd0);\n"
            "    dut.go_b = 1'b0;\n"
            "    dut.err_in = 1'b0;\n"
            "    step := step + 3'd1;\n"
            "    ok = (dut.out_v == 8'h11);\n"
            "    if (step == 3'd3) {\n"
            "        if (dut.out_v == 8'h11) _finish(); else _stop();\n"
            "    }\n"
            "}\n"
            "declare TbOnlyB simulation { output ok; }\n"
            "module TbOnlyB {\n"
            "    CtrlFsm dut;\n"
            "    reg step[3] = 3'd0;\n"
            "    dut.go_a = 1'b0;\n"
            "    dut.go_b = (step == 3'd0);\n"
            "    dut.err_in = 1'b0;\n"
            "    step := step + 3'd1;\n"
            "    ok = (dut.out_v == 8'h21);\n"
            "    if (step == 3'd3) {\n"
            "        if (dut.out_v == 8'h21) _finish(); else _stop();\n"
            "    }\n"
            "}\n",
            encoding="utf-8",
            newline="\n",
        )

        # 単一テストのみ選択時は PATH_B と S_ERR が未訪問となることを確認する。
        cov_a = root / "cov_a.json"
        r_a = _run(
            [str(nsx), "test", "--filter", "TbOnlyA", "--coverage", "--coverage-json", str(cov_a)],
            cwd=proj,
        )
        assert r_a.returncode == 0, r_a.stderr
        assert "Coverage Summary:" in r_a.stdout and "S_ERR" in r_a.stdout
        rep_a = json.loads(cov_a.read_text(encoding="utf-8"))
        assert rep_a["schema_version"] == "1.0"
        assert [f["file"] for f in rep_a["files"]] == ["src/ctrl.nsx"]
        assert rep_a["fsms"][0]["unvisited_states"] == ["PATH_B", "S_ERR"]

        # 並列実行 (-j 2) 時は TbOnlyA と TbOnlyB の訪問状態・発火ガードが合算され、S_ERR のみ未訪問となることを確認する。
        cov_ab = root / "cov_ab.json"
        r_ab = _run(
            [str(nsx), "test", "-j", "2", "--coverage", f"--coverage-json={cov_ab}", "--json"],
            cwd=proj / "src",
        )
        assert r_ab.returncode == 0, r_ab.stderr
        stdout_json = json.loads(r_ab.stdout)
        file_json = json.loads(cov_ab.read_text(encoding="utf-8"))
        assert stdout_json["coverage"] == file_json
        fsm_ab = file_json["fsms"][0]
        assert fsm_ab["visited_states"] == ["IDLE", "PATH_A", "PATH_B"]
        assert fsm_ab["unvisited_states"] == ["S_ERR"]
        assert fsm_ab["states_covered"] == 3 and fsm_ab["states_total"] == 4
        assert fsm_ab["transitions_covered"] == 4 and fsm_ab["transitions_total"] == 6
        assert file_json["files"][0]["uncovered_lines"] == [11, 22, 23]

        # 入力ファイル衝突および不正な --coverage-json 指定は終了コード 2 で拒否され既存ファイルを破壊しないことを確認する。
        ctrl_path = proj / "src" / "ctrl.nsx"
        orig_ctrl = ctrl_path.read_text(encoding="utf-8")
        r_col = _run([str(nsx), "test", "--coverage-json", str(ctrl_path)], cwd=proj)
        assert r_col.returncode == 2 and ctrl_path.read_text(encoding="utf-8") == orig_ctrl
        assert _run([str(nsx), "test", "--coverage-json"], cwd=proj).returncode == 2
        assert _run([str(nsx), "test", "--coverage-json", str(proj)], cwd=proj).returncode == 2


def _locate_cli_verilator_and_firtool(nsxc: Path) -> tuple[str | None, str | None]:
    v_bin = os.environ.get("NSX_VERILATOR", "").strip() or shutil.which("verilator")
    if v_bin and not Path(v_bin).is_file():
        v_bin = None
    ft_name = "firtool.exe" if os.name == "nt" else "firtool"
    ft_bin = os.environ.get("NSX_FIRTOOL", "").strip() or shutil.which("firtool")
    if not ft_bin and (nsxc.parent / ft_name).is_file():
        ft_bin = str(nsxc.parent / ft_name)
    sdk_ft = REPO_ROOT / ".tools" / "circt" / "firtool-1.164.0" / "bin" / ft_name
    if not ft_bin and sdk_ft.is_file():
        ft_bin = str(sdk_ft)
    return v_bin, ft_bin


def test_nsx_sim_and_test_fast_verilator(nsx: Path, nsxc: Path) -> None:
    """CLI-1.5-009: nsx sim --fast / nsx test --fast Verilator キャッシュ実行と不正指定拒否。"""
    with tempfile.TemporaryDirectory(prefix="nsx_cli_fast_") as tmp:
        root = Path(tmp)
        env = os.environ.copy()
        env["NSXC"] = str(nsxc.resolve())

        pkg = root / "fast_pkg"
        (pkg / "src").mkdir(parents=True)
        (pkg / "tests").mkdir(parents=True)
        (pkg / "lut.mem").write_text("10\n20\n", encoding="utf-8", newline="\n")
        (pkg / "src" / "cfg.nsxh").write_text(
            "#ifndef GAIN\n#define GAIN 8'd5\n#endif\n",
            encoding="utf-8",
            newline="\n",
        )
        (pkg / "src" / "unit.nsx").write_text(
            '#include "cfg.nsxh"\n'
            "declare FastLut { input idx; output y[8]; }\n"
            "module FastLut {\n"
            "    mem tbl[2][8];\n"
            '    _readmemh("lut.mem", tbl);\n'
            "    y = tbl[idx] + GAIN;\n"
            "}\n",
            encoding="utf-8",
            newline="\n",
        )
        (pkg / "tests" / "tb.nsx").write_text(
            "declare TbFastOk simulation { output ok; }\n"
            "module TbFastOk {\n"
            "    FastLut u;\n"
            "    reg t[3] = 3'd0;\n"
            "    u.idx = 1'b1;\n"
            "    t := t + 3'd1;\n"
            "    ok = (u.y == 8'h25);\n"
            "    if (t == 3'd2) {\n"
            '        _display("fast_y=%x", u.y);\n'
            "        if (u.y == 8'h25) _finish(); else _stop();\n"
            "    }\n"
            "}\n",
            encoding="utf-8",
            newline="\n",
        )
        (pkg / "nsx.toml").write_text(
            '[package]\nname = "fast_pkg"\n'
            '[build]\nsources = ["src/unit.nsx"]\ntop = "FastLut"\n'
            '[test]\nsources = ["tests/tb.nsx"]\n',
            encoding="utf-8",
            newline="\n",
        )

        # Verilator の有無にかかわらず、併用不可オプション・--fast 欠落・未存在ツール指定は終了コード 2 で拒否されることを確認する。
        missing_v = str(root / "no_such_verilator_bin")
        for bad_argv in (
            ["sim", "--verilator", missing_v],
            ["test", "--verilator", missing_v],
            ["sim", "--fast", "--verilator", missing_v],
            ["test", "--fast", f"--verilator={missing_v}"],
            ["test", "--fast", "--coverage"],
            ["test", "--fast", "--coverage-json", str(root / "c.json")],
        ):
            r_bad = _run([str(nsx), *bad_argv], cwd=pkg, env=env)
            assert r_bad.returncode == 2 and r_bad.stderr.strip(), bad_argv

        v_bin, ft_bin = _locate_cli_verilator_and_firtool(nsxc.resolve())
        if not v_bin or not ft_bin:
            missing = [
                label
                for label, resolved in (("verilator", v_bin), ("firtool", ft_bin))
                if not resolved
            ]
            raise _SkipCliCase(f"{', '.join(missing)} not available")
        env["NSX_FIRTOOL"] = ft_bin

        # サブディレクトリ実行時もルート nsx.toml 基準の target/.cache/fast-sim/<sha256>/ にキャッシュし、再実行時は再ビルドしないことを確認する。
        vcd_1 = root / "w1.vcd"
        r1 = _run(
            [str(nsx), "sim", "--fast", "--verilator", v_bin, "--wave", str(vcd_1), "--json"],
            cwd=pkg / "tests",
            env=env,
        )
        assert r1.returncode == 0, r1.stderr
        j1 = json.loads(r1.stdout)
        assert j1["passed"] is True and j1["stop_reason"] == "finish" and "fast_y=25" in j1["stdout"]
        assert vcd_1.is_file() and "$enddefinitions" in vcd_1.read_text(encoding="utf-8")

        cache_dir = pkg / "target" / ".cache" / "fast-sim"
        entries = [p for p in cache_dir.iterdir() if p.is_dir() and not p.name.startswith(".")]
        assert len(entries) == 1 and len(entries[0].name) == 64
        bin_name = "nsx_fast_sim.exe" if os.name == "nt" else "nsx_fast_sim"
        cached_bin = entries[0] / bin_name
        mtime_before = cached_bin.stat().st_mtime_ns

        vcd_2 = root / "w2.vcd"
        r2 = _run(
            [str(nsx), "sim", "--fast", f"--verilator={v_bin}", "--max-cycles", "50", "--wave", str(vcd_2)],
            cwd=pkg,
            env=env,
        )
        assert r2.returncode == 0 and "fast_y=25" in r2.stdout and vcd_2.is_file()
        assert cached_bin.stat().st_mtime_ns == mtime_before

        # nsx test --fast でもキャッシュを利用して simulation モジュールを実行し JSON レポートが一致することを確認する。
        rt = _run([str(nsx), "test", "-j", "2", "--fast", "--verilator", v_bin, "--json"], cwd=pkg, env=env)
        assert rt.returncode == 0, rt.stderr
        jt = json.loads(rt.stdout)
        assert jt["passed"] is True and jt["total"] == 1 and jt["tests"][0]["module"] == "TbFastOk"
        assert cached_bin.stat().st_mtime_ns == mtime_before


def test_nsx_lec_circuits_and_codegen(nsx: Path, nsxc: Path) -> None:
    """CLI-1.6-001..007: nsx lec 回路間等価検証および --codegen SystemVerilog 翻訳等価検証。"""
    with tempfile.TemporaryDirectory(prefix="nsx_cli_lec_") as tmp:
        root = Path(tmp)
        env = os.environ.copy()
        env["NSXC"] = str(nsxc)

        inc_dir = root / "inc"
        inc_dir.mkdir()
        (inc_dir / "ofs.nsxh").write_text("#define STEP_INC 8'd1\n", encoding="utf-8", newline="\n")

        # .nsl 拡張子による nsl 互換モード自動適用（NSX 予約語 do・ビット展開 .{...} を含む旧資産）と移行後 .nsx の k-帰納法証明を確認する。
        legacy_nsl = root / "legacy.nsl"
        migrated_nsx = root / "migrated.nsx"
        legacy_nsl.write_text(
            '#include "ofs.nsxh"\n'
            "declare LegacyAcc {\n"
            "    input x[8], en;\n"
            "    output y[8];\n"
            "}\n"
            "module LegacyAcc {\n"
            "    reg hi[4] = 0, lo[4] = 0;\n"
            "    wire do_in[8];\n"
            "    func_self do(do_in);\n"
            "    func do { .{hi, lo} := do_in + STEP_INC; }\n"
            "    if (en) do(x);\n"
            "    y = {hi, lo} ^ MASK_BYTE;\n"
            "}\n",
            encoding="utf-8",
            newline="\n",
        )
        migrated_nsx.write_text(
            '#include "ofs.nsxh"\n'
            "declare HelperIgn { input a; output b; }\n"
            "module HelperIgn { b = a; }\n"
            "declare MigratedAcc {\n"
            "    input x[8], en;\n"
            "    output y[8];\n"
            "}\n"
            "module MigratedAcc {\n"
            "    reg acc[8] = 8'd0;\n"
            "    wire nxt[8];\n"
            "    nxt = x + STEP_INC;\n"
            "    if (en) acc := nxt;\n"
            "    y = acc ^ MASK_BYTE;\n"
            "}\n",
            encoding="utf-8",
            newline="\n",
        )

        r_prv = _run(
            [
                str(nsx), "lec", str(legacy_nsl), str(migrated_nsx),
                "-I", str(inc_dir), "-DMASK_BYTE=8'h5A",
                "--top", "LegacyAcc", "--rhs-top", "MigratedAcc",
                "--bound", "6", "--prove", "--json",
            ],
            cwd=root,
            env=env,
        )
        assert r_prv.returncode == 0, r_prv.stderr
        j_prv = json.loads(r_prv.stdout)
        assert j_prv["passed"] is True and j_prv["status"] == "PROVED"

        # カンマ区切り複数ファイル指定での有界等価性検査（EQUIVALENT・終了コード 0）を確認する。
        sub_p = root / "sub_u.nsx"
        top_p = root / "top_u.nsx"
        flat_p = root / "flat_u.nsx"
        sub_p.write_text("declare SubU { input d[4]; output q[4]; }\nmodule SubU { q = d + 4'd3; }\n", encoding="utf-8")
        top_p.write_text(
            "declare TopU { input a[4]; output y[4]; }\n"
            "module TopU { SubU u; u.d = a; y = u.q; }\n",
            encoding="utf-8",
        )
        flat_p.write_text(
            "declare FlatU { input a[4]; output y[4]; }\nmodule FlatU { y = a + 4'd3; }\n",
            encoding="utf-8",
        )
        r_bundle = _run([str(nsx), "lec", f"{sub_p},{top_p}", str(flat_p), "--bound", "3", "--json"], cwd=root, env=env)
        assert r_bundle.returncode == 0 and json.loads(r_bundle.stdout)["status"] == "EQUIVALENT"

        # 非等価回路で終了コード 1・標準エラー診断・VCD/JSON 反例波形が出力されることを確認する。
        buggy_p = root / "buggy_u.nsx"
        buggy_p.write_text(
            "declare BugU { input a[4]; output y[4]; }\nmodule BugU { y = a ^ 4'd3; }\n",
            encoding="utf-8",
        )
        cex_vcd = root / "lec_diff.vcd"
        cex_json = root / "lec_diff.json"
        r_neq = _run([str(nsx), "lec", str(flat_p), str(buggy_p), "--wave", str(cex_vcd), "--json"], cwd=root, env=env)
        assert r_neq.returncode == 1 and "V6103" in r_neq.stderr
        assert json.loads(r_neq.stdout)["status"] == "NOT_EQUIVALENT"
        assert cex_vcd.is_file() and "$scope module lhs $end" in cex_vcd.read_text(encoding="utf-8")

        r_neq_j = _run([str(nsx), "lec", str(flat_p), str(buggy_p), f"--wave={cex_json}"], cwd=root, env=env)
        assert r_neq_j.returncode == 1 and json.loads(cex_json.read_text(encoding="utf-8"))["status"] == "NOT_EQUIVALENT"

        # 外部端子不一致およびコンパイルエラーで終了コード 1 が返ることを確認する。
        bad_port = root / "bad_port.nsx"
        bad_port.write_text("declare BadP { input a[8]; output y[4]; }\nmodule BadP { y = a[3:0]; }\n", encoding="utf-8")
        assert _run([str(nsx), "lec", str(flat_p), str(bad_port)], cwd=root, env=env).returncode == 1

        broken_p = root / "broken_lec.nsx"
        broken_p.write_text("declare Brk { output y; }\nmodule Brk { y = ; }\n", encoding="utf-8")
        assert _run([str(nsx), "lec", str(flat_p), str(broken_p)], cwd=root, env=env).returncode == 1

        # nsx lec --codegen: マニフェスト解決（-O2 既定および --debug）と単体ファイル指定で SMT 翻訳等価証明（終了コード 0）を確認する。
        cg_proj = root / "cg_proj"
        (cg_proj / "src").mkdir(parents=True)
        (cg_proj / "nsx.toml").write_text(
            '[package]\nname = "cg_proj"\n[build]\nsources = ["src/main.nsx"]\ntop = "CgMod"\n',
            encoding="utf-8",
        )
        (cg_proj / "src" / "main.nsx").write_text(
            "declare CgMod { input go, d[8]; output q[8]; }\n"
            "module CgMod {\n"
            "    reg r[8] = 8'd0;\n"
            "    state_name S0, S1;\n"
            "    state S0 { if (go) { r := d + 8'd1; goto S1; } }\n"
            "    state S1 { r := r ^ d; goto S0; }\n"
            "    q = r;\n"
            "}\n",
            encoding="utf-8",
        )
        r_cg_proj = _run([str(nsx), "lec", "--codegen", "--json"], cwd=cg_proj / "src", env=env)
        assert r_cg_proj.returncode == 0, r_cg_proj.stderr
        j_cg = json.loads(r_cg_proj.stdout)
        assert j_cg["mode"] == "codegen" and j_cg["backend"] == "smt" and j_cg["status"] == "PROVED"

        r_cg_dbg = _run([str(nsx), "lec", "--codegen", "--debug", "--backend=smt"], cwd=cg_proj, env=env)
        assert r_cg_dbg.returncode == 0, r_cg_dbg.stderr

        r_cg_nsl = _run(
            [str(nsx), "lec", "--codegen", "-I", str(inc_dir), "-DMASK_BYTE=8'h5A", str(legacy_nsl)],
            cwd=root,
            env=env,
        )
        assert r_cg_nsl.returncode == 0, r_cg_nsl.stderr

        # オプション不正・有効な波形拡張子 (.json/.vcd) を持つ入力ファイル衝突・存在しない外部検証器指定で終了コード 2 が返ることを確認する。
        flat_orig = flat_p.read_text(encoding="utf-8")
        collide_json = root / "collide_input.json"
        collide_vcd = root / "collide_input.vcd"
        collide_json.write_text(flat_orig, encoding="utf-8")
        collide_vcd.write_text(flat_orig, encoding="utf-8")
        for collide_dst in (collide_json, collide_vcd):
            col_r = _run(
                [str(nsx), "lec", "--wave", str(collide_dst), str(collide_json), str(collide_vcd)],
                cwd=root,
                env=env,
            )
            assert col_r.returncode == 2 and "must not overwrite" in col_r.stderr, col_r.stderr
        assert collide_json.read_text(encoding="utf-8") == flat_orig
        assert collide_vcd.read_text(encoding="utf-8") == flat_orig

        for bad_args in (
            ["lec", "--no-such-opt", str(flat_p), str(flat_p)],
            ["lec", str(flat_p)],
            ["lec", "--bound", "-2", str(flat_p), str(flat_p)],
            ["lec", "--wave", "bad.txt", str(flat_p), str(flat_p)],
            ["lec", "--codegen", "--backend", "invalid", str(flat_p)],
            ["lec", "--codegen", "--prove", str(flat_p)],
            ["lec", "--codegen", "--backend", "lean", "--nsx-tv", str(root / "no_tv_bin"), str(flat_p)],
        ):
            bad_r = _run([str(nsx), *bad_args], cwd=root, env=env)
            assert bad_r.returncode == 2 and bad_r.stderr.strip(), f"{bad_args} -> {bad_r.returncode}"


def test_nsx_lec_codegen_lean_backend(nsx: Path, nsxc: Path) -> None:
    nsx = nsx.resolve()
    nsxc = nsxc.resolve()
    tv_exe_name = "nsx-tv.exe" if os.name == "nt" else "nsx-tv"
    tv_bin = REPO_ROOT / "specs" / "lean" / ".lake" / "build" / "bin" / tv_exe_name
    lake_exe_name = "lake.exe" if os.name == "nt" else "lake"
    lake_bin = shutil.which("lake") or (
        str(Path.home() / ".elan" / "bin" / lake_exe_name)
        if (Path.home() / ".elan" / "bin" / lake_exe_name).is_file()
        else None
    )
    if not tv_bin.is_file() or not lake_bin:
        raise _SkipCliCase("nsx-tv / lake prerequisites not built in this environment")

    ft_name = "firtool.exe" if os.name == "nt" else "firtool"
    ft_bin = shutil.which("firtool")
    if not ft_bin and (nsxc.parent / ft_name).is_file():
        ft_bin = str(nsxc.parent / ft_name)
    if not ft_bin and (REPO_ROOT / ".tools" / "circt" / "firtool-1.164.0" / "bin" / ft_name).is_file():
        ft_bin = str(REPO_ROOT / ".tools" / "circt" / "firtool-1.164.0" / "bin" / ft_name)
    if not ft_bin:
        raise _SkipCliCase("firtool not available")

    probe = subprocess.run(
        [lake_bin, "env", "lean", "--version"],
        cwd=REPO_ROOT / "specs" / "lean",
        capture_output=True,
        text=True,
    )
    if probe.returncode != 0:
        raise _SkipCliCase("Lean toolchain inactive under lake env")

    env = os.environ.copy()
    env["NSXC"] = str(nsxc)
    env["NSX_FIRTOOL"] = ft_bin

    with tempfile.TemporaryDirectory(prefix="nsx_cli_lec_lean_") as tmp:
        work = Path(tmp)
        src = work / "lean_cli_case.nsx"
        src.write_text(
            "declare LeanCliAcc { input go, d[8]; output q[8]; }\n"
            "module LeanCliAcc {\n"
            "    reg acc[8] = 8'd0;\n"
            "    if (go) acc := acc + d; else acc := acc;\n"
            "    q = acc ^ 8'h3C;\n"
            "}\n",
            encoding="utf-8",
        )
        res = _run(
            [str(nsx), "lec", "--codegen", "--backend", "lean", "--nsx-tv", str(tv_bin), "--json", str(src)],
            cwd=work,
            env=env,
        )
        assert res.returncode == 0, f"{res.stderr}\n{res.stdout}"
        payload = json.loads(res.stdout)
        assert payload["mode"] == "codegen"
        assert payload["backend"] == "lean"
        assert payload["status"] == "PROVED"
        assert payload["passed"] is True


def test_nsx_diagram_views_formats_and_errors(nsx: Path, nsxc: Path) -> None:
    _ = nsxc
    nsx = nsx.resolve()
    import xml.etree.ElementTree as ET

    with tempfile.TemporaryDirectory(prefix="nsx_cli_diagram_") as tmp:
        work = Path(tmp)
        # CLI-1.0-007: nsx.toml が存在しないディレクトリで入力省略時は終了コード 2 でエラーを報告する。
        no_manifest = _run([str(nsx), "diagram"], cwd=work)
        assert no_manifest.returncode == 2
        assert no_manifest.stderr.strip() != ""

        pkg = work / "diag_suite"
        nested = pkg / "src" / "sub"
        inc = pkg / "hdr"
        nested.mkdir(parents=True)
        inc.mkdir(parents=True)
        (inc / "cfg.nsxh").write_text("#ifndef W\n#define W 8\n#endif\n", encoding="utf-8")

        unit_src_text = (
            '#include "cfg.nsxh"\n'
            "declare SubUnit {\n"
            "    input din[W];\n"
            "    input arg_v[W];\n"
            "    output dout[W];\n"
            "    output ret_v[W];\n"
            "    func_in run_op(arg_v) : ret_v;\n"
            "    func_out done_cb();\n"
            "}\n"
            "module SubUnit {\n"
            "    reg hold[W] = 0;\n"
            "    dout = hold ^ din;\n"
            "    func run_op {\n"
            "        hold := arg_v;\n"
            "        done_cb();\n"
            "        return arg_v;\n"
            "    }\n"
            "}\n"
        )
        sys_src_text = (
            '#include "cfg.nsxh"\n'
            "declare SysTop {\n"
            "    input go;\n"
            "    input bus_in[W];\n"
            "    output bus_out[W];\n"
            "    func_in trigger(bus_in) : bus_out;\n"
            "    func_out finished();\n"
            "}\n"
            "module SysTop {\n"
            "    SubUnit u_core;\n"
            "    reg st_cnt[W] = 0;\n"
            "    proc_name p_kick(st_cnt), p_end(st_cnt);\n"
            "    state_name ST_A, ST_B;\n"
            "    first_state ST_A;\n"
            "    u_core.din = bus_in;\n"
            "    func trigger { return u_core.run_op(bus_in); }\n"
            "    func u_core.done_cb { finished(); }\n"
            "    state ST_A {\n"
            "        if (go && (st_cnt < 4)) { p_kick(bus_in); goto ST_B; }\n"
            "    }\n"
            "    state ST_B { goto ST_A; }\n"
            "    proc p_kick { p_end(st_cnt + 1); }\n"
            "    proc p_end {\n"
            "        seq { st_cnt := st_cnt + 1; finish; }\n"
            "    }\n"
            "}\n"
        )
        (pkg / "src" / "unit.nsx").write_text(unit_src_text, encoding="utf-8")
        (pkg / "src" / "system.nsx").write_text(sys_src_text, encoding="utf-8")
        (pkg / "nsx.toml").write_text(
            '[package]\nname = "diag_suite"\n\n'
            '[build]\nsources = ["src/unit.nsx", "src/system.nsx"]\n'
            'top = "SysTop"\noptions = ["--compat", "strict"]\n',
            encoding="utf-8",
        )

        def find_line(text: str, snippet: str) -> int:
            return next(i for i, ln in enumerate(text.splitlines(), 1) if snippet in ln)

        # CLI-1.7-001 / CLI-1.7-002 / CLI-1.7-003: サブディレクトリからマニフェストを解決し既定 block/json を標準出力へ出す。
        blk_res = _run([str(nsx), "diagram", "-I", str(inc), "-D", "W=12"], cwd=nested)
        assert blk_res.returncode == 0, blk_res.stderr
        blk = json.loads(blk_res.stdout)
        assert blk["kind"] == "block" and blk["module"] == "SysTop"
        assert blk["loc"]["line"] == find_line(sys_src_text, "module SysTop {")
        blk_nodes = {n["id"]: n for n in blk["nodes"]}
        assert "port_trigger" not in blk_nodes and "port_finished" not in blk_nodes
        assert blk_nodes["inst_u_core"]["loc"]["line"] == find_line(sys_src_text, "SubUnit u_core;")
        assert blk_nodes["ctrl_in_trigger"]["loc"]["line"] == find_line(
            sys_src_text, "func_in trigger(bus_in) : bus_out;"
        )
        din_port = next(p for p in blk_nodes["inst_u_core"]["ports"] if p["name"] == "din")
        assert din_port["loc"]["line"] == find_line(unit_src_text, "input din[W];")
        din_edge = next(
            e
            for e in blk["edges"]
            if e["edge_kind"] == "data"
            and e["source_node"] == "port_bus_in"
            and e["target_port"] == "inst_u_core.port.din"
        )
        assert din_edge["style"] == "solid" and din_edge["bit_width"] == 12
        assert din_edge["loc"]["line"] == find_line(sys_src_text, "u_core.din = bus_in;")
        assert any(e["edge_kind"] == "control" and e["style"] == "dashed" for e in blk["edges"])

        # CLI-1.7-002 / CLI-1.7-003: 出力拡張子 (.svg / .mermaid) から形式を推論し、FSM・Flow の整形式出力を検証する。
        fsm_svg_path = work / "fsm_view.svg"
        fsm_res = _run(
            [str(nsx), "diagram", "--kind", "fsm", "-I", str(inc), "--output", str(fsm_svg_path)],
            cwd=pkg,
        )
        assert fsm_res.returncode == 0, fsm_res.stderr
        fsm_svg_root = ET.fromstring(fsm_svg_path.read_text(encoding="utf-8"))
        assert int(fsm_svg_root.attrib["data-source-line"]) == find_line(
            sys_src_text, "module SysTop {"
        )
        svg_by_id = {el.attrib["id"]: el for el in fsm_svg_root.iter() if "id" in el.attrib}
        assert int(svg_by_id["state_ST_A"].attrib["data-source-line"]) == find_line(
            sys_src_text, "state ST_A {"
        )
        assert int(svg_by_id["state_ST_B"].attrib["data-source-line"]) == find_line(
            sys_src_text, "state ST_B {"
        )

        flow_mmd_path = work / "flow_view.mermaid"
        flow_res = _run(
            [
                str(nsx), "diagram", "--kind", "flow", "-I", str(inc),
                "--output", str(flow_mmd_path),
                str(pkg / "src" / "unit.nsx"), str(pkg / "src" / "system.nsx"),
            ],
            cwd=work,
        )
        assert flow_res.returncode == 0, flow_res.stderr
        assert flow_mmd_path.read_text(encoding="utf-8").startswith("flowchart TD\n")

        # CLI-1.7-004 / CLI-3.0-004: コンパイルエラー時は既存の出力ファイルを書き換えずに終了コード 1 を返す。
        bad_src = work / "err.nsx"
        bad_src.write_text("declare E { output y; }\nmodule E { y = nope; }\n", encoding="utf-8")
        keep_file = work / "keep.json"
        keep_file.write_text("KEEP\n", encoding="utf-8")
        c_err = _run([str(nsx), "diagram", "--output", str(keep_file), str(bad_src)], cwd=work)
        assert c_err.returncode == 1 and c_err.stderr.strip() != ""
        assert keep_file.read_text(encoding="utf-8") == "KEEP\n"

        # CLI-1.7-004 / CLI-3.0-002: 不正オプション・推論不能拡張子・入力衝突は終了コード 2 で拒否する。
        assert _run([str(nsx), "diagram", "--kind", "bad", str(bad_src)], cwd=work).returncode == 2
        assert _run([str(nsx), "diagram", "--output", str(work / "out.bin"), str(bad_src)], cwd=work).returncode == 2
        assert _run([str(nsx), "diagram", "--format", "json", "--output", str(bad_src), str(bad_src)], cwd=work).returncode == 2


def test_nsx_ppa_estimation_and_errors(nsx: Path, nsxc: Path) -> None:
    """CLI-1.8-001..004: nsx ppa 早期 PPA（面積・最大論理段数）見積もりおよびエラー処理。"""
    nsx_abs = nsx.resolve()
    nsxc_abs = nsxc.resolve()
    base_env = os.environ.copy()
    base_env["NSXC"] = str(nsxc_abs)

    # すべてのプラットフォーム（Yosys 未導入環境を含む）で --help、オプション検査、yosys 未検出案内、コンパイルエラー終了コード 1 を検証する。
    help_r = _run([str(nsx_abs), "ppa", "--help"], cwd=REPO_ROOT, env=base_env)
    assert help_r.returncode == 0 and "ppa" in help_r.stdout

    with tempfile.TemporaryDirectory(prefix="nsx_cli_ppa_") as tmp:
        area = Path(tmp)
        # CLI-1.0-007: nsx.toml が存在しないディレクトリで入力ファイル省略時は終了コード 2 を返す。
        no_toml = _run([str(nsx_abs), "ppa"], cwd=area, env=base_env)
        assert no_toml.returncode == 2 and no_toml.stderr.strip() != ""

        sample_ok = area / "sample_ok.nsx"
        sample_ok.write_text(
            "declare SampleOk { input x[4]; output y[4]; }\n"
            "module SampleOk { y = x ^ 4'hA; }\n",
            encoding="utf-8",
        )

        # CLI-1.8-004 / CLI-3.0-002: 未知オプション・不正値・引数値欠落は終了コード 2 で拒否する。
        for bad_flags in (
            ["--no-such-ppa-flag", str(sample_ok)],
            ["-O9", str(sample_ok)],
            ["--compat=badmode", str(sample_ok)],
            ["--top", "9bad_ident", str(sample_ok)],
            ["--top"],
            ["--yosys"],
        ):
            bad_res = _run([str(nsx_abs), "ppa", *bad_flags], cwd=area, env=base_env)
            assert bad_res.returncode == 2 and bad_res.stderr.strip() != "", f"{bad_flags}"

        # CLI-1.8-004: yosys 未検出時は導入案内（apt-get / brew / --yosys / YOSYS）を標準エラーに出力し終了コード 2 を返す。
        missing_yosys = area / "absent_yosys_binary"
        no_y_res = _run(
            [str(nsx_abs), "ppa", "--yosys", str(missing_yosys), str(sample_ok)],
            cwd=area,
            env=base_env,
        )
        assert no_y_res.returncode == 2
        assert "yosys" in no_y_res.stderr.lower()
        assert "--yosys" in no_y_res.stderr and "YOSYS" in no_y_res.stderr

        # CLI-1.8-004 / CLI-3.0-001: NSX コンパイルエラー（simulation モジュール --top 指定を含む）は Yosys の有無にかかわらず終了コード 1 を返す。
        no_path_env = dict(base_env)
        no_path_env.pop("YOSYS", None)
        no_path_env["PATH"] = str(area)
        broken_src = area / "broken_ppa.nsx"
        broken_src.write_text(
            "declare BrokenPpa { output z[4]; }\n"
            "module BrokenPpa { z = missing_sig; }\n",
            encoding="utf-8",
        )
        err_res = _run([str(nsx_abs), "ppa", str(broken_src)], cwd=area, env=no_path_env)
        assert err_res.returncode == 1 and "E4021" in err_res.stderr

        sim_src = area / "sim_top_ppa.nsx"
        sim_src.write_text(
            "declare SampleRtl { input x[4]; output y[4]; }\n"
            "module SampleRtl { y = x + 4'd1; }\n"
            "declare SimBench simulation {}\n"
            "module SimBench { SampleRtl dut; dut.x = 4'd2; }\n",
            encoding="utf-8",
        )
        sim_err = _run([str(nsx_abs), "ppa", "--top", "SimBench", str(sim_src)], cwd=area, env=no_path_env)
        assert sim_err.returncode == 1 and "E5001" in sim_err.stderr

        # 環境に実 Yosys が存在しない場合は未検証のまま PASS とせず SKIP として報告する。
        env_y = base_env.get("YOSYS", "").strip()
        yosys_bin = env_y if (env_y and Path(env_y).is_file()) else shutil.which("yosys", path=base_env.get("PATH"))
        if not yosys_bin:
            raise _SkipCliCase("yosys not installed")

        pkg_root = area / "ppa_pkg"
        sub_cwd = pkg_root / "src" / "inner"
        hdr_dir = pkg_root / "inc"
        sub_cwd.mkdir(parents=True)
        hdr_dir.mkdir(parents=True)
        (hdr_dir / "widths.nsxh").write_text("#ifndef DW\n#define DW 8\n#endif\n", encoding="utf-8")
        (pkg_root / "src" / "leaf.nsx").write_text(
            '#include "widths.nsxh"\n'
            "declare LeafTap {\n"
            "    input v[DW], en;\n"
            "    output q[DW];\n"
            "}\n"
            "module LeafTap {\n"
            "    reg tap_r[DW] = 0;\n"
            "    mem coef[8][DW] = {1, 3, 5, 7};\n"
            "    if (en) { tap_r := (tap_r + v) ^ coef[v[2:0]]; coef[v[2:0]] := tap_r; }\n"
            "    q = tap_r + v;\n"
            "}\n",
            encoding="utf-8",
        )
        (pkg_root / "src" / "root_mod.nsx").write_text(
            '#include "widths.nsxh"\n'
            '#pragma nsx warning "ppa cli warning check"\n'
            "declare PpaRoot {\n"
            "    input din[DW], kick;\n"
            "    output dout[DW];\n"
            "}\n"
            "module PpaRoot {\n"
            "    LeafTap u_leaf;\n"
            "    reg sum_r[DW] = 0;\n"
            "    u_leaf.v = din;\n"
            "    u_leaf.en = kick;\n"
            "    if (kick) sum_r := sum_r + u_leaf.q;\n"
            "    dout = sum_r ^ u_leaf.q;\n"
            "}\n",
            encoding="utf-8",
        )
        (pkg_root / "nsx.toml").write_text(
            '[package]\nname = "ppa_pkg"\n\n'
            '[build]\nsources = ["src/leaf.nsx", "src/root_mod.nsx"]\n'
            'top = "PpaRoot"\n',
            encoding="utf-8",
        )

        common_ppa_flags = [f"-I{hdr_dir}", "-DDW=8", f"--yosys={yosys_bin}"]
        tbl_res = _run([str(nsx_abs), "ppa", *common_ppa_flags], cwd=sub_cwd, env=base_env)
        assert tbl_res.returncode == 0, tbl_res.stderr
        assert "W1010" in tbl_res.stderr

        js_res = _run(
            [str(nsx_abs), "ppa", "--json", *common_ppa_flags],
            cwd=sub_cwd,
            env=base_env,
        )
        assert js_res.returncode == 0, js_res.stderr
        assert "W1010" in js_res.stderr
        rep = json.loads(js_res.stdout)
        assert rep["schema_version"] == "1.0" and rep["top_module"] == "PpaRoot"
        assert rep["yosys_version"].startswith("Yosys")
        sm = rep["summary"]
        assert sm["ff_bits"] == 16 and sm["memory_bits"] == 64
        assert sm["gate_cells"] == sm["comb_cells"] + sm["ff_bits"] and sm["comb_cells"] > 0
        assert sm["max_logic_depth"] == rep["critical_path"]["logic_depth"] and sm["max_logic_depth"] > 0
        assert [m["module"] for m in rep["modules"]] == ["LeafTap", "PpaRoot"]
        sp = rep["critical_path"]["startpoint"]
        ep = rep["critical_path"]["endpoint"]
        assert "__" not in sp["nsx_name"] and "__" not in ep["nsx_name"]
        assert sp["line"] > 0 and ep["line"] > 0

        # CLI-1.8-003: テキスト整形表の数値セル（FF ビット数・論理段数等）と NSX 信号名が同一条件の JSON レポートと一致することを検証する。
        tbl_rows: dict[str, tuple[int, int, int, int, int]] = {}
        tbl_depth_line: int | None = None
        tbl_start_str = ""
        tbl_end_str = ""
        for raw_ln in tbl_res.stdout.splitlines():
            stripped = raw_ln.strip()
            if stripped.startswith("Max Logic Depth:"):
                tbl_depth_line = int(stripped.removeprefix("Max Logic Depth:").removesuffix("levels").strip())
            elif stripped.startswith("Startpoint:"):
                tbl_start_str = stripped.removeprefix("Startpoint:").strip()
            elif stripped.startswith("Endpoint:"):
                tbl_end_str = stripped.removeprefix("Endpoint:").strip()
            else:
                cols = stripped.split()
                if len(cols) == 6 and all(c.isdigit() for c in cols[1:]):
                    tbl_rows[cols[0]] = (
                        int(cols[1]),
                        int(cols[2]),
                        int(cols[3]),
                        int(cols[4]),
                        int(cols[5]),
                    )

        for mod_entry in rep["modules"]:
            assert tbl_rows.get(mod_entry["module"]) == (
                mod_entry["gate_cells"],
                mod_entry["comb_cells"],
                mod_entry["ff_bits"],
                mod_entry["memory_bits"],
                mod_entry["max_logic_depth"],
            ), f"table row mismatch for {mod_entry['module']}: {tbl_rows}"
        assert tbl_rows.get("Total") == (
            sm["gate_cells"],
            sm["comb_cells"],
            sm["ff_bits"],
            sm["memory_bits"],
            sm["max_logic_depth"],
        )
        assert tbl_depth_line == rep["critical_path"]["logic_depth"]
        assert tbl_start_str == f"{sp['nsx_name']} ({sp['kind']}, {sp['file']}:{sp['line']})"
        assert tbl_end_str == f"{ep['nsx_name']} ({ep['kind']}, {ep['file']}:{ep['line']})"


def test_nsx_mcp_server_and_tools(nsx: Path, nsxc: Path) -> None:
    """CLI-1.9-001..004: nsx mcp の stdio JSON-RPC 2.0 サーバ、仕様検索、解析ツール群、およびエラー耐性。"""
    nsx_abs = nsx.resolve()
    mcp_env = os.environ.copy()
    mcp_env["NSXC"] = str(nsxc.resolve())

    # CLI-1.9-001 / CLI-3.0-003: --help および -h は使用法を標準出力に表示して終了コード 0 を返す。
    for help_flag in ("--help", "-h"):
        hr = _run([str(nsx_abs), "mcp", help_flag], cwd=REPO_ROOT, env=mcp_env)
        assert hr.returncode == 0 and "mcp" in hr.stdout

    # CLI-1.9-004 / CLI-3.0-001 / CLI-3.0-002: 未知オプション・余分な引数は標準エラーに報告し終了コード 2 を返す。
    for bad_arg in ("--invalid-mcp-flag", "unexpected_file.nsx"):
        br = _run([str(nsx_abs), "mcp", bad_arg], cwd=REPO_ROOT, env=mcp_env)
        assert br.returncode == 2 and br.stdout == "" and br.stderr.strip() != ""

    with tempfile.TemporaryDirectory(prefix="nsx_cli_mcp_") as tmp:
        isolated = Path(tmp) / "no_manifest_cwd"
        isolated.mkdir(parents=True)
        pkg_dir = Path(tmp) / "mini_pkg"
        (pkg_dir / "src").mkdir(parents=True)
        (pkg_dir / "nsx.toml").write_text(
            '[package]\nname = "mini_pkg"\n\n[build]\nsources = ["src/m.nsx"]\n',
            encoding="utf-8",
        )
        (pkg_dir / "src" / "m.nsx").write_text(
            "declare Mini { input a[4]; output y[4]; }\nmodule Mini { y = a + 4'd1; }\n",
            encoding="utf-8",
        )

        # CLI-1.9-001..004: 外部仕様ファイルのない空ディレクトリから起動し、一連の要求を単一セッションで処理する。
        requests = [
            json.dumps({"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"protocolVersion": "2024-11-05"}}),
            json.dumps({"jsonrpc": "2.0", "method": "notifications/initialized"}),
            json.dumps({"jsonrpc": "2.0", "id": 2, "method": "ping"}),
            json.dumps({"jsonrpc": "2.0", "id": 3, "method": "tools/list"}),
            json.dumps({"jsonrpc": "2.0", "id": 4, "method": "tools/call", "params": {"name": "nsx_spec_lookup", "arguments": {"id": "CLI-1.9-001"}}}),
            json.dumps({"jsonrpc": "2.0", "id": 5, "method": "tools/call", "params": {"name": "nsx_check", "arguments": {"manifest_dir": str(pkg_dir)}}}),
            json.dumps({"jsonrpc": "2.0", "id": 6, "method": "tools/call", "params": {"name": "nsx_check", "arguments": {}}}),
            "{broken-json",
            json.dumps({"jsonrpc": "2.0", "id": 7, "method": "no/such/method"}),
            json.dumps({"jsonrpc": "2.0", "id": 8, "method": "tools/call", "params": {"name": "unknown_tool", "arguments": {}}}),
            json.dumps({"jsonrpc": "2.0", "id": 9, "method": "tools/call", "params": {"name": "nsx_verify", "arguments": {"source": "declare V { input c1, c2; output q[4]; } module V { reg r[4] = 0; if (c1) r := 4'd1; if (c2) r := 4'd2; q = r; }"}}}),
            json.dumps({"jsonrpc": "2.0", "id": 10, "method": "ping"}),
        ]
        cl_body = json.dumps({"jsonrpc": "2.0", "id": 11, "method": "tools/call", "params": {"name": "nsx_diagram", "arguments": {"manifest_dir": str(pkg_dir), "kind": "block", "format": "mermaid"}}}).encode("utf-8")
        stdin_bytes = ("\n".join(requests) + "\n").encode("utf-8") + f"Content-Length: {len(cl_body)}\r\n\r\n".encode("ascii") + cl_body

        proc = subprocess.run(
            [str(nsx_abs), "mcp"],
            input=stdin_bytes,
            cwd=isolated,
            env=mcp_env,
            capture_output=True,
            timeout=30,
        )
        assert proc.returncode == 0, proc.stderr.decode("utf-8", errors="replace")

        raw_out = proc.stdout
        cl_idx = raw_out.find(b"Content-Length: ")
        assert cl_idx > 0, f"expected Content-Length reply in {raw_out!r}"
        line_Part = raw_out[:cl_idx].decode("utf-8").splitlines()
        by_id: dict[object, dict[str, object]] = {}
        parse_errors = 0
        for ln in line_Part:
            msg = json.loads(ln)
            if msg.get("id") is None and "error" in msg:
                assert msg["error"]["code"] == -32700
                parse_errors += 1
            else:
                by_id[msg["id"]] = msg

        assert parse_errors == 1
        assert by_id[1]["result"]["serverInfo"]["name"] == "nsx-mcp"
        assert by_id[2]["result"] == {}
        tool_names = {t["name"] for t in by_id[3]["result"]["tools"]}
        assert tool_names == {
            "nsx_spec_lookup", "nsx_check", "nsx_lint", "nsx_verify",
            "nsx_test", "nsx_diagram", "nsx_ppa",
        }
        spec_sc = by_id[4]["result"]["structuredContent"]
        expected_catalog_total = sum(
            len(re.findall(r'<a id="((?:nsx|ebnf|cli)-[^"]+)"></a>', (REPO_ROOT / "specs" / doc).read_text(encoding="utf-8")))
            for doc in ("nsx-language-specification.md", "COMPATIBILITY_GUIDE.md", "cli.md")
        )
        assert spec_sc["catalog_total"] == expected_catalog_total and spec_sc["items"][0]["id"] == "CLI-1.9-001"
        assert by_id[5]["result"]["isError"] is False and by_id[5]["result"]["structuredContent"]["passed"] is True
        # CLI-1.0-007: nsx.toml が存在しないディレクトリで入力省略時は isError: true で報告する。
        assert by_id[6]["result"]["isError"] is True
        assert by_id[7]["error"]["code"] == -32601
        assert by_id[8]["error"]["code"] == -32602
        ver_sc = by_id[9]["result"]["structuredContent"]
        assert ver_sc["passed"] is False and ver_sc["counterexample"]["code"] == "V6001"
        assert by_id[10]["result"] == {}

        hdr_end = raw_out.find(b"\r\n\r\n", cl_idx)
        assert hdr_end > cl_idx
        cl_len = int(raw_out[cl_idx + len(b"Content-Length: ") : hdr_end].decode("ascii"))
        cl_payload = raw_out[hdr_end + 4 : hdr_end + 4 + cl_len]
        assert len(cl_payload) == cl_len and hdr_end + 4 + cl_len == len(raw_out)
        cl_msg = json.loads(cl_payload.decode("utf-8"))
        assert cl_msg["id"] == 11 and "flowchart" in cl_msg["result"]["structuredContent"]["diagram"]


def test_edition_1_1_emit_nsl_and_mixed_deps(nsx: Path, nsxc: Path) -> None:
    """CLI-1.0-010, CLI-1.1-005, CLI-2.0-013, CLI-2.0-014: Edition 1.1 flags, mixed-edition deps, and --emit-nsl."""
    with tempfile.TemporaryDirectory(prefix="nsx_cli_emit_nsl_") as tmp:
        root = Path(tmp)
        env = os.environ.copy()
        env["NSXC"] = str(nsxc)

        modern_src = root / "alu.nsx"
        modern_src.write_text(
            "#[encoding(onehot)]\n"
            "enum Op {\n"
            "    Add,\n"
            "    Sub,\n"
            "    Xor,\n"
            "}\n\n"
            "const W = 8;\n\n"
            "declare Alu {\n"
            "    input Op op;\n"
            "    input a[W], b[W];\n"
            "    output y[W];\n"
            "}\n\n"
            "module Alu {\n"
            "    #[exhaustive]\n"
            "    y = match (op) {\n"
            "        Op::Add: a + b,\n"
            "        Op::Sub: a - b,\n"
            "        Op::Xor: a ^ b,\n"
            "        _: 8'd0,\n"
            "    };\n"
            "}\n",
            encoding="utf-8",
            newline="\n",
        )

        # CLI-2.0-013: default edition 1.0 rejects Edition 1.1 syntax; --edition 1.1 / --edition=1.1 accepts; invalid rejected
        assert _run([str(nsxc), "--check", str(modern_src)]).returncode != 0
        assert _run([str(nsxc), "--edition", "1.0", "--check", str(modern_src)]).returncode != 0
        assert _run([str(nsxc), "--edition", "1.1", "--check", str(modern_src)]).returncode == 0
        assert _run([str(nsxc), "--edition=1.1", "--check", str(modern_src)]).returncode == 0
        bad_ed = _run([str(nsxc), "--edition", "2.0", "--check", str(modern_src)])
        assert bad_ed.returncode != 0 and bad_ed.stderr.strip()

        # CLI-2.0-014: --emit-nsl FILE, --emit-nsl=FILE, stdout '-', -E conflict, path collision, pure NSL + LEC
        out_nsl = root / "alu.nsl"
        r_nsl = _run([str(nsxc), "--edition", "1.1", "--emit-nsl", str(out_nsl), str(modern_src)])
        assert r_nsl.returncode == 0 and out_nsl.is_file(), r_nsl.stderr
        r_stdout = _run([str(nsxc), "--edition=1.1", "--emit-nsl=-", str(modern_src)])
        assert r_stdout.returncode == 0 and r_stdout.stdout == out_nsl.read_text(encoding="utf-8")
        # -E + --emit-nsl must fail
        assert _run([str(nsxc), "-E", "--edition", "1.1", "--emit-nsl", str(root / "bad.nsl"), str(modern_src)]).returncode != 0
        # Output path collision with input file or --output must fail without clobbering input
        orig_txt = modern_src.read_text(encoding="utf-8")
        assert _run([str(nsxc), "--edition", "1.1", "--emit-nsl", str(modern_src), str(modern_src)]).returncode != 0
        assert modern_src.read_text(encoding="utf-8") == orig_txt
        same_out = root / "same.out"
        assert _run([str(nsxc), "--edition", "1.1", "--output", str(same_out), "--emit-nsl", str(same_out), str(modern_src)]).returncode != 0
        # Pure NSL compiles under --compat=nsl (Edition 1.0) and proves equivalent via nsx lec --prove
        assert _run([str(nsxc), "--compat=nsl", "--check", str(out_nsl)]).returncode == 0
        lec_r = _run([str(nsx), "lec", "--edition", "1.1", "--rhs-compat", "nsl", "--prove", str(modern_src), str(out_nsl)], env=env)
        assert lec_r.returncode == 0, lec_r.stderr

        # CLI-1.0-010 & CLI-1.1-005: Mixed-edition dependency graph (1.0 dep using 'match' as identifier + 1.1 root)
        legacy_dep = root / "legacy_dep"
        (legacy_dep / "src").mkdir(parents=True)
        (legacy_dep / "nsx.toml").write_text(
            '[package]\nname = "legacy_dep"\nedition = "1.0"\n[build]\nsources = ["src/legacy.nsx"]\n',
            encoding="utf-8",
            newline="\n",
        )
        # 'match', 'in', and 'pub' are valid user identifiers in Edition 1.0, proving per-package independent edition!
        (legacy_dep / "src" / "legacy.nsx").write_text(
            "declare LegacyCmp {\n"
            "    input lhs[8], ref_v[8];\n"
            "    output eq;\n"
            "}\n"
            "module LegacyCmp {\n"
            "    wire in[8];\n"
            "    wire match;\n"
            "    wire pub;\n"
            "    in = lhs;\n"
            "    match = (in == ref_v);\n"
            "    pub = match;\n"
            "    eq = pub;\n"
            "}\n",
            encoding="utf-8",
            newline="\n",
        )

        modern_app = root / "modern_app"
        (modern_app / "src").mkdir(parents=True)
        (modern_app / "nsx.toml").write_text(
            '[package]\nname = "modern_app"\nedition = "1.1"\n'
            '[build]\nsources = ["src/top.nsx"]\ntop = "ModernTop"\n'
            '[dependencies]\nlegacy_dep = { path = "../legacy_dep" }\n',
            encoding="utf-8",
            newline="\n",
        )
        (modern_app / "src" / "top.nsx").write_text(
            "import legacy_dep::LegacyCmp;\n"
            "enum Sel { Zero, Pass }\n"
            "declare ModernTop {\n"
            "    input Sel s;\n"
            "    input x[8];\n"
            "    output hit;\n"
            "}\n"
            "module ModernTop {\n"
            "    LegacyCmp cmp;\n"
            "    wire chosen[8];\n"
            "    chosen = match (s) {\n"
            "        Sel::Pass: x,\n"
            "        _: 8'd0,\n"
            "    };\n"
            "    cmp.lhs = chosen;\n"
            "    cmp.ref_v = 8'hA5;\n"
            "    hit = cmp.eq;\n"
            "}\n",
            encoding="utf-8",
            newline="\n",
        )

        assert _run([str(nsx), "check"], cwd=modern_app, env=env).returncode == 0
        assert _run([str(nsx), "lint", "--deny-warnings"], cwd=modern_app, env=env).returncode == 0
        b_def = _run([str(nsx), "build", "--emit-nsl"], cwd=modern_app, env=env)
        assert b_def.returncode == 0, b_def.stderr
        default_nsl = modern_app / "target" / "modern_app.nsl"
        assert default_nsl.is_file() and (modern_app / "target" / "modern_app.sv").is_file()
        assert _run([str(nsxc), "--compat=nsl", "--check", str(default_nsl)]).returncode == 0

        custom_nsl = root / "custom_out.nsl"
        b_cust = _run([str(nsx), "build", f"--emit-nsl={custom_nsl}"], cwd=modern_app, env=env)
        assert b_cust.returncode == 0 and custom_nsl.is_file(), b_cust.stderr
        assert custom_nsl.read_text(encoding="utf-8") == default_nsl.read_text(encoding="utf-8")


def _update_host_platform() -> tuple[str, str]:
    """テスト実行環境の OS・アーキテクチャ識別子を返す。"""
    sys_name = platform.system().lower()
    if sys_name == "darwin":
        os_tag = "macos"
    elif sys_name == "windows":
        os_tag = "windows"
    else:
        os_tag = "linux"
    mach = platform.machine().lower()
    arch_tag = "arm64" if mach in ("arm64", "aarch64") else "x86_64"
    return os_tag, arch_tag


def _make_mock_release_archive(
    dest_dir: Path, ver: str, os_tag: str, arch_tag: str
) -> Path:
    """更新後の実行ファイルと share マーカーを含む配布アーカイブを作成する。"""
    top_dir = f"nsx-{ver}-{os_tag}-{arch_tag}"
    stage = dest_dir / f"stage_{ver}"
    (stage / top_dir / "bin").mkdir(parents=True, exist_ok=True)
    (stage / top_dir / "share" / "nsx").mkdir(parents=True, exist_ok=True)
    (stage / top_dir / "share" / "nsx" / "upgraded.txt").write_text(
        f"upgraded-{ver}\n", encoding="utf-8"
    )
    if os_tag == "windows":
        stub = stage / top_dir / "bin" / "nsx.exe"
        stub.write_bytes(b"mock-windows-nsx-binary")
        archive = dest_dir / f"{top_dir}.zip"
        with zipfile.ZipFile(archive, "w", compression=zipfile.ZIP_DEFLATED) as zf:
            for item in sorted((stage / top_dir).rglob("*")):
                if item.is_file():
                    zf.write(item, item.relative_to(stage).as_posix())
        return archive

    stub = stage / top_dir / "bin" / "nsx"
    stub.write_text(f"#!/bin/sh\necho 'nsx {ver}'\n", encoding="utf-8")
    stub.chmod(0o755)
    archive = dest_dir / f"{top_dir}.tar.gz"
    with tarfile.open(archive, "w:gz") as tf:
        tf.add(stage / top_dir, arcname=top_dir)
    return archive


def _start_update_http_server(routes: dict[str, bytes]) -> tuple[ThreadingHTTPServer, str]:
    """ローカル HTTP モックリリースサーバをエフェメラルポートで起動する。"""
    class _Handler(BaseHTTPRequestHandler):
        def do_GET(self):  # noqa: N802
            body = routes.get(self.path)
            if body is None:
                self.send_response(404)
                self.end_headers()
                return
            self.send_response(200)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def log_message(self, fmt, *args):
            return

    server = ThreadingHTTPServer(("127.0.0.1", 0), _Handler)
    port = server.server_address[1]
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    return server, f"http://127.0.0.1:{port}"


def _write_exec_script(path: Path, body: str) -> None:
    """POSIX 用の実行可能モックスクリプトを書き出す。"""
    path.write_text(body, encoding="utf-8")
    path.chmod(path.stat().st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)


def _check_update_deb_and_rpm(
    nsx: Path, root: Path, routes: dict[str, bytes], base_url: str
) -> None:
    """CLI-1.10-001/003/004: POSIX 上で deb / rpm の自動検出・SHA256SUMS・更新実行を検証する。"""
    deb_pkg = b"mock-deb-payload-99.2.0"
    deb_name = "nsx-lang_99.2.0_amd64.deb"
    deb_sha = hashlib.sha256(deb_pkg).hexdigest()
    rpm_pkg = b"mock-rpm-payload-99.2.0"
    rpm_name = "nsx-lang-99.2.0-1.x86_64.rpm"
    rpm_sha = hashlib.sha256(rpm_pkg).hexdigest()
    sums_bytes = f"{deb_sha}  {deb_name}\n{rpm_sha}  {rpm_name}\n".encode("utf-8")

    routes[f"/files/{deb_name}"] = deb_pkg
    routes["/files/SHA256SUMS"] = sums_bytes
    routes[f"/files/{rpm_name}"] = rpm_pkg
    routes[f"/files/{rpm_name}.sha256"] = f"{rpm_sha}  {rpm_name}\n".encode("utf-8")
    rel_99_2 = json.dumps(
        {
            "tag_name": "v99.2.0",
            "assets": [
                {"name": deb_name, "browser_download_url": f"{base_url}/files/{deb_name}"},
                {"name": "SHA256SUMS", "browser_download_url": f"{base_url}/files/SHA256SUMS"},
                {"name": rpm_name, "browser_download_url": f"{base_url}/files/{rpm_name}"},
                {"name": f"{rpm_name}.sha256", "browser_download_url": f"{base_url}/files/{rpm_name}.sha256"},
            ],
        }
    ).encode("utf-8")
    routes["/releases/tags/v99.2.0"] = rel_99_2

    # 1. deb 自動検出（dpkg -S が nsx-lang を返し、SHA256SUMS 経由で検証後に apt-get を呼ぶ）
    deb_prefix = root / "deb_inst"
    (deb_prefix / "bin").mkdir(parents=True)
    deb_nsx = deb_prefix / "bin" / nsx.name
    shutil.copy2(nsx, deb_nsx)
    deb_mocks = root / "deb_mocks"
    deb_mocks.mkdir()
    apt_log = root / "apt_log.txt"
    _write_exec_script(
        deb_mocks / "dpkg",
        "#!/bin/sh\nif [ \"$1\" = \"-S\" ]; then echo \"nsx-lang: $2\"; exit 0; fi\nexit 1\n",
    )
    _write_exec_script(
        deb_mocks / "apt-get",
        f"#!/bin/sh\nprintf '%s\\n' \"$@\" > '{apt_log}'\nexit 0\n",
    )
    deb_env = os.environ.copy()
    deb_env["PATH"] = f"{deb_mocks}{os.pathsep}{deb_env.get('PATH', '')}"
    deb_env["NSX_UPDATE_API_URL"] = f"{base_url}/releases"
    deb_env["NSX_UPDATE_PLATFORM"] = "linux-x86_64"
    deb_env["NSX_UPDATE_NO_SUDO"] = "1"
    r_deb = _run([str(deb_nsx), "update", "--version", "99.2.0", "-y", "--json"], cwd=root, env=deb_env)
    assert r_deb.returncode == 0, f"deb update failed: {r_deb.stderr}\n{r_deb.stdout}"
    deb_rep = json.loads(r_deb.stdout)
    assert deb_rep["install_type"] == "deb" and deb_rep["status"] == "updated", deb_rep
    assert deb_rep["asset_name"] == deb_name and deb_rep["asset_sha256"] == deb_sha, deb_rep
    apt_args = apt_log.read_text(encoding="utf-8").splitlines()
    assert apt_args[:3] == ["install", "-y", "--"] and apt_args[3].endswith(deb_name), apt_args

    # 2. rpm 自動検出（dpkg は非所有、rpm -qf が nsx-lang を返し、dnf upgrade -y を呼ぶ）
    rpm_mocks = root / "rpm_mocks"
    rpm_mocks.mkdir()
    dnf_log = root / "dnf_log.txt"
    _write_exec_script(rpm_mocks / "dpkg", "#!/bin/sh\nexit 1\n")
    _write_exec_script(
        rpm_mocks / "rpm",
        "#!/bin/sh\nif [ \"$1\" = \"-qf\" ]; then echo 'nsx-lang'; exit 0; fi\nexit 1\n",
    )
    _write_exec_script(
        rpm_mocks / "dnf",
        f"#!/bin/sh\nprintf '%s\\n' \"$@\" > '{dnf_log}'\nexit 0\n",
    )
    rpm_env = dict(deb_env)
    rpm_env["PATH"] = f"{rpm_mocks}{os.pathsep}{os.environ.get('PATH', '')}"
    r_rpm = _run([str(deb_nsx), "update", "--version=v99.2.0", "--json"], cwd=root, env=rpm_env)
    assert r_rpm.returncode == 0, f"rpm update failed: {r_rpm.stderr}\n{r_rpm.stdout}"
    rpm_rep = json.loads(r_rpm.stdout)
    assert rpm_rep["install_type"] == "rpm" and rpm_rep["status"] == "updated", rpm_rep
    assert rpm_rep["asset_name"] == rpm_name and rpm_rep["asset_sha256"] == rpm_sha, rpm_rep
    dnf_args = dnf_log.read_text(encoding="utf-8").splitlines()
    assert dnf_args[:2] == ["upgrade", "-y"] and dnf_args[2].endswith(rpm_name), dnf_args


def test_nsx_update_detection_and_upgrade(nsx: Path, nsxc: Path) -> None:
    """CLI-1.10-001..004: nsx update の導入種別判定・検証・アーカイブ/deb/rpm 更新・異常系を検証する。"""
    _ = nsxc
    os_tag, arch_tag = _update_host_platform()
    with tempfile.TemporaryDirectory(prefix="nsx_cli_update_") as tmp:
        root = Path(tmp)
        arch_file = _make_mock_release_archive(root, "99.1.0", os_tag, arch_tag)
        arch_bytes = arch_file.read_bytes()
        arch_sha = hashlib.sha256(arch_bytes).hexdigest()

        routes: dict[str, bytes] = {}
        server, base_url = _start_update_http_server(routes)
        try:
            bad_asset_name = f"nsx-99.9.9-{os_tag}-{arch_tag}" + (".zip" if os_tag == "windows" else ".tar.gz")
            routes[f"/files/{arch_file.name}"] = arch_bytes
            routes[f"/files/{arch_file.name}.sha256"] = f"{arch_sha}  {arch_file.name}\n".encode("utf-8")
            routes[f"/files/{bad_asset_name}.badsha256"] = f"{'0' * 64}  {bad_asset_name}\n".encode("utf-8")
            routes["/releases/latest"] = json.dumps(
                {
                    "tag_name": "v99.1.0",
                    "assets": [
                        {"name": arch_file.name, "browser_download_url": f"{base_url}/files/{arch_file.name}"},
                        {
                            "name": f"{arch_file.name}.sha256",
                            "browser_download_url": f"{base_url}/files/{arch_file.name}.sha256",
                        },
                    ],
                }
            ).encode("utf-8")
            routes["/releases/tags/v0.1.0"] = json.dumps(
                {
                    "tag_name": "v0.1.0",
                    "assets": [
                        {
                            "name": f"nsx-0.1.0-{os_tag}-{arch_tag}" + (".zip" if os_tag == "windows" else ".tar.gz"),
                            "browser_download_url": f"{base_url}/files/none",
                        }
                    ],
                }
            ).encode("utf-8")
            routes["/releases/tags/v99.9.9"] = json.dumps(
                {
                    "tag_name": "v99.9.9",
                    "assets": [
                        {
                            "name": bad_asset_name,
                            "browser_download_url": f"{base_url}/files/{arch_file.name}",
                        },
                        {
                            "name": f"{bad_asset_name}.sha256",
                            "browser_download_url": f"{base_url}/files/{bad_asset_name}.badsha256",
                        },
                    ],
                }
            ).encode("utf-8")
            routes["/releases/tags/v98.0.0"] = json.dumps({"tag_name": "v98.0.0", "assets": []}).encode("utf-8")

            env = os.environ.copy()
            env["NSX_UPDATE_API_URL"] = f"{base_url}/releases"

            # 1. CMake ビルドディレクトリ内のバイナリは source と自動判定され、--check は成功・更新実行は拒否される。
            if (nsx.parent / "CMakeCache.txt").is_file() or (nsx.parent.parent / "CMakeCache.txt").is_file():
                r_src_chk = _run([str(nsx), "update", "--check", "--json"], cwd=root, env=env)
                assert r_src_chk.returncode == 0, f"source --check failed: {r_src_chk.stderr}"
                src_rep = json.loads(r_src_chk.stdout)
                assert src_rep["install_type"] == "source" and src_rep["status"] == "update_available", src_rep
                assert src_rep["update_available"] is True and src_rep["updated"] is False, src_rep

                r_src_upd = _run([str(nsx), "update", "--json"], cwd=root, env=env)
                assert r_src_upd.returncode == 1 and r_src_upd.stderr.strip(), (r_src_upd.returncode, r_src_upd.stderr)
                src_upd_rep = json.loads(r_src_upd.stdout)
                assert src_upd_rep["status"] == "unsupported_source_build", src_upd_rep

            # 2. ポータブルアーカイブ導入先 (<prefix>/bin/nsx) の判定・最新時スキップ・チェックサム不一致拒否・自己更新。
            opt_prefix = root / "opt_nsx"
            (opt_prefix / "bin").mkdir(parents=True)
            opt_nsx = opt_prefix / "bin" / nsx.name
            shutil.copy2(nsx, opt_nsx)

            # 古い版が latest の場合は更新不要として終了コード 0 を返す（file:// URL 経由も併せて検証）。
            file_api = root / "file_api"
            file_api.mkdir()
            (file_api / "latest").write_text(
                json.dumps(
                    {
                        "tag_name": "v0.1.0",
                        "assets": [
                            {
                                "name": f"nsx-0.1.0-{os_tag}-{arch_tag}" + (".zip" if os_tag == "windows" else ".tar.gz"),
                                "browser_download_url": (file_api / "unused").as_uri(),
                            }
                        ],
                    }
                ),
                encoding="utf-8",
            )
            file_env = dict(env)
            file_env["NSX_UPDATE_API_URL"] = file_api.as_uri()
            r_uptodate = _run([str(opt_nsx), "update", "--json"], cwd=root, env=file_env)
            assert r_uptodate.returncode == 0, f"up_to_date failed: {r_uptodate.stderr}"
            utd_rep = json.loads(r_uptodate.stdout)
            assert utd_rep["install_type"] == "archive" and utd_rep["status"] == "up_to_date", utd_rep
            assert utd_rep["update_available"] is False and utd_rep["updated"] is False, utd_rep

            # --check はファイルを変更せず更新可能を報告する。
            r_chk = _run([str(opt_nsx), "update", "--check", "--json"], cwd=root, env=env)
            assert r_chk.returncode == 0, f"archive --check failed: {r_chk.stderr}"
            chk_rep = json.loads(r_chk.stdout)
            assert chk_rep["install_type"] == "archive" and chk_rep["status"] == "update_available", chk_rep
            assert chk_rep["asset_name"] == arch_file.name and not (opt_prefix / "share" / "nsx" / "upgraded.txt").exists()

            # SHA-256 不一致時は終了コード 1 を返し、既存バイナリを変更しない。
            orig_sha = hashlib.sha256(opt_nsx.read_bytes()).hexdigest()
            r_bad_sha = _run([str(opt_nsx), "update", "--version", "v99.9.9", "--json"], cwd=root, env=env)
            assert r_bad_sha.returncode == 1 and "SHA-256" in r_bad_sha.stderr, (r_bad_sha.returncode, r_bad_sha.stderr)
            assert hashlib.sha256(opt_nsx.read_bytes()).hexdigest() == orig_sha

            # 正常な .tar.gz / .zip で自己更新し、share と更新後の bin/nsx が配置される。
            r_upd = _run([str(opt_nsx), "update", "--json"], cwd=root, env=env)
            assert r_upd.returncode == 0, f"archive self-update failed: {r_upd.stderr}\n{r_upd.stdout}"
            upd_rep = json.loads(r_upd.stdout)
            assert upd_rep["status"] == "updated" and upd_rep["updated"] is True, upd_rep
            assert upd_rep["asset_sha256"] == arch_sha, upd_rep
            assert (opt_prefix / "share" / "nsx" / "upgraded.txt").read_text(encoding="utf-8").strip() == "upgraded-99.1.0"
            if os_tag != "windows":
                r_ver = _run([str(opt_nsx), "--version"], cwd=root)
                assert r_ver.returncode == 0 and r_ver.stdout.strip() == "nsx 99.1.0", (r_ver.returncode, r_ver.stdout)

            # 3. bin/ 配下でない孤立バイナリへの archive 更新はプレフィックス不明のため終了コード 1 で拒否する。
            stray_dir = root / "stray_tools"
            stray_dir.mkdir()
            stray_nsx = stray_dir / nsx.name
            shutil.copy2(nsx, stray_nsx)
            r_stray = _run([str(stray_nsx), "update", "--install-type=archive"], cwd=root, env=env)
            assert r_stray.returncode == 1 and r_stray.stderr.strip(), (r_stray.returncode, r_stray.stderr)

            # 4. POSIX 上で deb / rpm 自動検出と更新コマンド呼び出しを検証する。
            if os_tag != "windows":
                _check_update_deb_and_rpm(nsx, root, routes, base_url)

            # 5. オプション不正・バージョン書式不正・対応アセット欠落はいずれも終了コード 2 を返す。
            for bad_args in (
                ["update", "--bogus"],
                ["update", "--version"],
                ["update", "--version", "../evil"],
                ["update", "--install-type", "snap"],
                ["update", "--install-type=archive", "--version", "v98.0.0"],
            ):
                r_err = _run([str(nsx), *bad_args], cwd=root, env=env)
                assert r_err.returncode == 2 and r_err.stderr.strip(), (
                    f"expected exit 2 for {bad_args}, got {r_err.returncode}: {r_err.stderr}"
                )
        finally:
            server.shutdown()
            server.server_close()


CLI_CASES = [
    ("nsx_new_and_build", ["CLI-1.0-001", "CLI-1.0-006", "CLI-1.1-001", "CLI-1.1-002"], test_nsx_new_and_build),
    ("upward_manifest_and_relative_paths", ["CLI-1.0-005", "CLI-1.0-007", "CLI-1.0-008", "CLI-3.0-001"], test_upward_manifest_and_relative_paths),
    ("manifest_options_and_equivalence", ["CLI-1.0-006", "CLI-1.1-003", "CLI-3.0-002"], test_manifest_options_and_equivalence),
    (
        "fmt_preserve_idempotent_and_selective_write",
        ["CLI-1.0-002", "CLI-1.0-003", "CLI-1.0-004", "CLI-1.2-001", "CLI-1.2-002", "CLI-1.2-005", "CLI-1.2-006"],
        test_fmt_preserve_idempotent_and_selective_write,
    ),
    ("fmt_corpus_idempotence", ["CLI-1.2-001", "CLI-1.2-002"], test_fmt_corpus_idempotence),
    ("fmt_syntax_error_atomic_rollback", ["CLI-1.2-003", "CLI-1.2-004", "CLI-1.2-007", "CLI-3.0-004"], test_fmt_syntax_error_atomic_rollback),
    (
        "nsxc_cli_options_and_outputs",
        [
            "CLI-2.0-001", "CLI-2.0-002", "CLI-2.0-003", "CLI-2.0-004", "CLI-2.0-005",
            "CLI-2.0-006", "CLI-2.0-007", "CLI-2.0-008", "CLI-2.0-009", "CLI-2.0-010",
            "CLI-3.0-001", "CLI-3.0-002", "CLI-3.0-003", "CLI-3.0-004",
        ],
        test_nsxc_cli_options_and_outputs,
    ),
    (
        "nsxc_compat_nsl_mode",
        ["CLI-1.1-003", "CLI-2.0-011", "CLI-3.0-002"],
        test_nsxc_compat_nsl_mode,
    ),
    (
        "manifest_1_0_schema_and_top",
        [
            "CLI-1.0-005", "CLI-1.0-006", "CLI-1.1-003", "CLI-1.1-004",
            "CLI-1.1-005", "CLI-1.1-006", "CLI-1.1-007", "CLI-3.0-001",
            "CLI-3.0-002", "CLI-3.0-003",
        ],
        test_manifest_1_0_schema_and_top,
    ),
    (
        "dependencies_path_git_and_cycles",
        [
            "CLI-1.0-005", "CLI-1.0-006", "CLI-1.0-008", "CLI-1.1-008",
            "CLI-1.1-009", "CLI-3.0-001", "CLI-3.0-003",
        ],
        test_dependencies_path_git_and_cycles,
    ),
    (
        "fmt_test_sources_and_dep_isolation",
        [
            "CLI-1.0-002", "CLI-1.0-003", "CLI-1.0-004", "CLI-1.0-009",
            "CLI-1.1-007", "CLI-1.2-003", "CLI-1.2-004", "CLI-1.2-007",
        ],
        test_fmt_test_sources_and_dep_isolation,
    ),
    (
        "nsx_lint_rules_and_options",
        [
            "CLI-1.0-007", "CLI-1.3-001", "CLI-1.3-002", "CLI-1.3-003",
            "CLI-1.3-004", "CLI-1.3-005", "CLI-1.3-006", "CLI-3.0-001",
            "CLI-3.0-002", "CLI-3.0-003",
        ],
        test_nsx_lint_rules_and_options,
    ),
    (
        "nsx_verify_bmc_prove_and_waveforms",
        [
            "CLI-1.0-007", "CLI-1.1-006", "CLI-1.1-009",
            "CLI-1.4-001", "CLI-1.4-002", "CLI-1.4-003",
            "CLI-1.4-004", "CLI-1.4-005", "CLI-1.4-006",
            "CLI-3.0-001", "CLI-3.0-002", "CLI-3.0-003",
        ],
        test_nsx_verify_bmc_prove_and_waveforms,
    ),
    (
        "cli_opt_level_and_debug_map",
        [
            "CLI-1.0-005", "CLI-1.0-006", "CLI-1.1-003",
            "CLI-2.0-009", "CLI-2.0-012",
            "CLI-3.0-001", "CLI-3.0-002", "CLI-3.0-003",
        ],
        test_cli_opt_level_and_debug_map,
    ),
    (
        "nsx_sim_and_test_subcommands",
        [
            "CLI-1.0-007",
            "CLI-1.5-001", "CLI-1.5-002", "CLI-1.5-003",
            "CLI-1.5-004", "CLI-1.5-005", "CLI-1.5-006", "CLI-1.5-007",
            "CLI-3.0-001", "CLI-3.0-002", "CLI-3.0-003",
        ],
        test_nsx_sim_and_test_subcommands,
    ),
    (
        "nsx_test_coverage_and_json_report",
        [
            "CLI-1.5-007", "CLI-1.5-008",
            "CLI-3.0-001", "CLI-3.0-002", "CLI-3.0-003",
        ],
        test_nsx_test_coverage_and_json_report,
    ),
    (
        "nsx_sim_and_test_fast_verilator",
        [
            "CLI-1.0-008", "CLI-1.5-009",
            "CLI-3.0-001", "CLI-3.0-002", "CLI-3.0-003",
        ],
        test_nsx_sim_and_test_fast_verilator,
    ),
    (
        "nsx_lec_circuits_and_codegen",
        [
            "CLI-1.0-007",
            "CLI-1.6-001", "CLI-1.6-002", "CLI-1.6-003", "CLI-1.6-004",
            "CLI-1.6-005", "CLI-1.6-006", "CLI-1.6-007",
            "CLI-3.0-001", "CLI-3.0-002", "CLI-3.0-003",
        ],
        test_nsx_lec_circuits_and_codegen,
    ),
    (
        "nsx_lec_codegen_lean_backend",
        [
            "CLI-1.6-004", "CLI-1.6-006", "CLI-1.6-007",
        ],
        test_nsx_lec_codegen_lean_backend,
    ),
    (
        "nsx_diagram_views_formats_and_errors",
        [
            "CLI-1.0-007",
            "CLI-1.7-001", "CLI-1.7-002", "CLI-1.7-003", "CLI-1.7-004",
            "CLI-3.0-001", "CLI-3.0-002", "CLI-3.0-003", "CLI-3.0-004",
        ],
        test_nsx_diagram_views_formats_and_errors,
    ),
    (
        "nsx_ppa_estimation_and_errors",
        [
            "CLI-1.0-007",
            "CLI-1.8-001", "CLI-1.8-002", "CLI-1.8-003", "CLI-1.8-004",
            "CLI-3.0-001", "CLI-3.0-002", "CLI-3.0-003",
        ],
        test_nsx_ppa_estimation_and_errors,
    ),
    (
        "nsx_mcp_server_and_tools",
        [
            "CLI-1.0-007",
            "CLI-1.9-001", "CLI-1.9-002", "CLI-1.9-003", "CLI-1.9-004",
            "CLI-3.0-001", "CLI-3.0-002", "CLI-3.0-003",
        ],
        test_nsx_mcp_server_and_tools,
    ),
    (
        "edition_1_1_emit_nsl_and_mixed_deps",
        [
            "CLI-1.0-010", "CLI-1.1-005", "CLI-2.0-013", "CLI-2.0-014",
            "CLI-3.0-001", "CLI-3.0-002", "CLI-3.0-003", "CLI-3.0-004",
        ],
        test_edition_1_1_emit_nsl_and_mixed_deps,
    ),
    (
        "nsx_update_detection_and_upgrade",
        [
            "CLI-1.10-001", "CLI-1.10-002", "CLI-1.10-003", "CLI-1.10-004",
            "CLI-3.0-001", "CLI-3.0-002", "CLI-3.0-003", "CLI-3.0-004",
        ],
        test_nsx_update_detection_and_upgrade,
    ),
]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--nsx", type=Path, default=REPO_ROOT / "build" / "nsx")
    parser.add_argument("--nsxc", type=Path, default=REPO_ROOT / "build" / "nsxc")
    parser.add_argument("--expected-version", default=None)
    parser.add_argument("--list-cases", action="store_true")
    args = parser.parse_args()

    if args.expected_version:
        os.environ["NSX_EXPECTED_VERSION"] = args.expected_version.strip()

    if args.list_cases:
        for cid, reqs, _ in CLI_CASES:
            print(f"{cid}: {', '.join(reqs)}")
        return 0

    passed_count = 0
    skipped_count = 0
    for cid, _, fn in CLI_CASES:
        print(f"[cli-check] running {cid}...", flush=True)
        try:
            fn(args.nsx, args.nsxc)
        except _SkipCliCase as sk:
            skipped_count += 1
            print(f"[cli-check] SKIP {cid} ({sk})", flush=True)
            continue
        passed_count += 1
        print(f"[cli-check] PASS {cid}", flush=True)

    print(f"{passed_count} CLI case(s) passed, {skipped_count} skipped, 0 failed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
