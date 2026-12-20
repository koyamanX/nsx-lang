#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""CLI compliance test suite for nsx and nsxc (CLI-1.0-* through CLI-3.0-*)."""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

REPO_ROOT = Path(__file__).resolve().parents[2]
CASES_DIR = REPO_ROOT / "specs" / "compliance" / "cases"


def _run(cmd, cwd=None, env=None):
    return subprocess.run(cmd, cwd=cwd, env=env, capture_output=True, text=True)


def test_nsx_new_and_build(nsx: Path, nsxc: Path) -> None:
    with tempfile.TemporaryDirectory(prefix="nsx_cli_new_") as tmp:
        root = Path(tmp)
        r = _run([str(nsx), "new", "counter"], cwd=root)
        assert r.returncode == 0, f"nsx new failed: {r.stderr}\n{r.stdout}"

        proj = root / "counter"
        toml_p = proj / "nsx.toml"
        main_p = proj / "src" / "main.nsl"
        assert toml_p.is_file(), "nsx.toml not created"
        assert main_p.is_file(), "src/main.nsl not created"
        toml_txt = toml_p.read_text(encoding="utf-8")
        assert 'name = "counter"' in toml_txt, toml_txt
        assert "src/main.nsl" in toml_txt, toml_txt

        fc = _run([str(nsx), "fmt", "--check"], cwd=proj)
        assert fc.returncode == 0, f"fresh project should pass fmt --check: {fc.stderr}\n{fc.stdout}"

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
        for sub in ("fmt", "check", "build"):
            res = _run([str(nsx), sub], cwd=missing_dir, env=env)
            assert res.returncode != 0, f"nsx {sub} unexpectedly succeeded without nsx.toml"
            assert res.stderr.strip(), f"nsx {sub} must report error on stderr"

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
        # Strip runner directive lines just like check.py would before compiling directly
        stripped = "\n".join(
            ln for ln in txt.splitlines()
            if not any(
                ln.lstrip().startswith(f"// {k}:")
                for k in (
                    "SPEC", "EXPECT", "TOP", "RESET", "RESET-MODE", "TARGET",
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
            candidates.append((subdir, p.name, stripped))

    assert len(candidates) >= 50, f"Expected >=50 diverse corpus cases, got {len(candidates)}"
    with tempfile.TemporaryDirectory(prefix="nsx_cli_corpus_") as tmp:
        for idx, (_, name, body) in enumerate(candidates):
            proj = Path(tmp) / f"c_{idx}"
            proj.mkdir()
            (proj / "nsx.toml").write_text(
                f'[package]\nname = "c_{idx}"\n[build]\nsources = ["{name}"]\n',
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
            ck = _run([str(nsxc), "--check", str(src)], cwd=proj)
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

        # --help & --version -> exit 0
        assert _run([str(nsxc), "--help"]).returncode == 0
        assert _run([str(nsxc), "--version"]).returncode == 0
        assert _run([str(nsx), "--help"]).returncode == 0
        assert _run([str(nsx), "--version"]).returncode == 0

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
]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--nsx", type=Path, default=REPO_ROOT / "build" / "nsx")
    parser.add_argument("--nsxc", type=Path, default=REPO_ROOT / "build" / "nsxc")
    parser.add_argument("--list-cases", action="store_true")
    args = parser.parse_args()

    if args.list_cases:
        for cid, reqs, _ in CLI_CASES:
            print(f"{cid}: {', '.join(reqs)}")
        return 0

    for cid, _, fn in CLI_CASES:
        print(f"[cli-check] running {cid}...", flush=True)
        fn(args.nsx, args.nsxc)
        print(f"[cli-check] PASS {cid}", flush=True)

    print(f"{len(CLI_CASES)} CLI case(s) passed, 0 failed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
