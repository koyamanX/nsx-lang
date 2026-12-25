#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Build and simulate all 11 suites of ip-arch/NSLSamples using installed NSX tools.

Note on licensing (see NOTICE.md):
This harness does NOT copy or redistribute any source from ip-arch/NSLSamples.
It fetches ip-arch/NSLSamples at a pinned revision into a temporary workspace
at runtime and invokes the installed `nsxc` / `nsx` binaries and an external
SystemVerilog simulator (Verilator or Icarus Verilog).
"""

from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor, as_completed
from dataclasses import asdict, dataclass, field
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import time
from typing import Callable

NSLSAMPLES_REPO = "https://github.com/ip-arch/NSLSamples.git"
NSLSAMPLES_COMMIT = "86f963adcc132de8bb2242754139c662dfa8dd86"
ALL_SUITES = (
    "NSL-1",
    "NSL-F",
    "NSL_Tutorials",
    "Comet2",
    "m65nsl",
    "snx2013",
    "SNX",
    "m8",
    "midway",
    "pop11-1.1.2",
    "uart",
)

# Upstream files not referenced by Makefiles that cannot compile standalone in NSL:
# - midway/sp3kit.nsl: includes midway.nsl while redeclaring `declare midway` with conflicting ports
# - pop11-1.1.2/SRC/rs232c/dec5.nsl: unused legacy SFL file (`func do par { ... }`) never converted to NSL
EXCLUDED_UPSTREAM_SCRATCH = frozenset(
    {"midway/sp3kit.nsl", "pop11-1.1.2/SRC/rs232c/dec5.nsl"}
)

NSL1_TARGETS = tuple([f"NS{i:02d}" for i in range(18)] + [f"nsb{i}" for i in range(6)])

TUTORIAL_EXPECTATIONS: dict[str, tuple[str, ...]] = {
    "fpadd": ("TIME=  0", "TIME= 15"),
    "fpmul": ("3e800000 * 40200000 = 3f200000(exp 3f200000)",),
    "tut0": ("Hello World",),
    "tut1": ("Hello World", "bye"),
    "tut2": ("x= 1,y= 2,count= 0", "x=10,y=11,count= 9", "End"),
    "tut3": ("Value =   0",),
    "tut4": ("loop = 110, count = 101", "bye: count = 111"),
    "tut5": ("loop =   0, count = 101", "loop =   9, count = 110", "bye: count = 111"),
    "tut6": ("loop =   0, count = 101", "loop =   4, count = 105", "bye: count = 106"),
    "tut7": ("count: 61, res:122, ovf:0", "count: 70, res:140, ovf:1", "bye"),
    "tut8": ("start ", "result ="),
    "tut9": ("READ: ADDRESS:00, DATA:00", "SIM STOP"),
    "tut10": ("in state1 0", "in state3 3"),
    "tut11": ("random generate", "finished"),
    "tut13": ("Hello World: value = 100, count = 100", "bye: count = 103"),
    "tut14": ("Hello World: value = 100, count1 = 101", "countX = 200"),
    "tut15": ("count1 = 101", "sub:count3 = 106", "countX = 200"),
    "tut20": ("Hello World: time =", "103"),
    "tut21": ("Hello World:", "103", "bye:", "204"),
    "tut22": ("x=a5, (ct)(x).b=9, y=1",),
}

COMET2_CASES: dict[str, str] = {
    "test01": "0000: 6400 0007 0000",
    "test02": "0000: 6400 0007 0001",
    "test03": "0000: 6400 0007 0009",
    "test04": "0000: 6400 0007 002a",
}

SNX_VARIANTS = (
    "inc16.nsl",
    "snx.nsl",
    "snx15.nsl",
    "snx15b.nsl",
    "snx15c.nsl",
    "snx15d.nsl",
    "snx15e.nsl",
    "snx15o.nsl",
    "snx15p.nsl",
    "snx15s.nsl",
)


@dataclass
class CaseResult:
    suite: str
    case: str
    compiled: bool
    simulated: bool
    passed: bool
    duration_sec: float
    detail: str = ""
    formal_verified: bool = False


@dataclass
class HarnessConfig:
    nsxc: Path
    nsx: Path | None
    samples_dir: Path
    mode: str
    simulator: str
    jobs: int
    suites: tuple[str, ...] = field(default_factory=lambda: ALL_SUITES)


def run_proc(
    cmd: list[str],
    *,
    cwd: Path | None = None,
    timeout: int = 180,
) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        cmd,
        cwd=str(cwd) if cwd else None,
        text=True,
        capture_output=True,
        timeout=timeout,
        check=False,
    )


def ensure_nslsamples_checkout(samples_dir: Path, commit: str) -> None:
    git_head_file = samples_dir / ".git" / "HEAD"
    if git_head_file.is_file():
        raw_head = git_head_file.read_text(encoding="utf-8", errors="ignore").strip()
        if raw_head == commit:
            return
    if not (samples_dir / ".git").exists():
        samples_dir.parent.mkdir(parents=True, exist_ok=True)
        init_res = run_proc(["git", "init", str(samples_dir)])
        if init_res.returncode != 0:
            raise RuntimeError(f"git init failed: {init_res.stderr}")
        add_res = run_proc(
            ["git", "remote", "add", "origin", NSLSAMPLES_REPO], cwd=samples_dir
        )
        if add_res.returncode != 0:
            raise RuntimeError(f"git remote add failed: {add_res.stderr}")
    head = run_proc(["git", "rev-parse", "--verify", "HEAD"], cwd=samples_dir)
    if head.returncode != 0 or head.stdout.strip() != commit:
        fetch = run_proc(
            ["git", "fetch", "--depth", "1", "origin", commit],
            cwd=samples_dir,
            timeout=300,
        )
        if fetch.returncode != 0:
            raise RuntimeError(f"git fetch {commit} failed: {fetch.stderr}")
        co = run_proc(["git", "checkout", "--force", "FETCH_HEAD"], cwd=samples_dir)
        if co.returncode != 0:
            raise RuntimeError(f"git checkout {commit} failed: {co.stderr}")


def verify_installed_isolation(nsxc: Path, nsx: Path | None) -> None:
    leaked = [
        var
        for var in ("CIRCT_SDK_DIR", "NSX_FIRTOOL", "MLIR_DIR", "LLVM_DIR")
        if os.environ.get(var)
    ]
    if leaked:
        raise RuntimeError(
            f"--verify-installed rejects build-tree environment variables: {leaked}"
        )
    for tool in (nsxc, nsx):
        if tool is None:
            continue
        if not tool.is_file() or not os.access(tool, os.X_OK):
            raise RuntimeError(f"installed binary is missing or not executable: {tool}")
        ver = run_proc([str(tool), "--version"])
        if ver.returncode != 0:
            raise RuntimeError(f"{tool} --version failed:\n{ver.stderr}")


def detect_simulator(requested: str, mode: str) -> str:
    if mode in ("compile-only", "verify"):
        return "none"
    has_verilator = bool(shutil.which("verilator_bin") or shutil.which("verilator"))
    has_iverilog = bool(shutil.which("iverilog") and shutil.which("vvp"))
    if requested == "verilator":
        if not has_verilator:
            raise RuntimeError("requested simulator 'verilator' not found on PATH")
        return "verilator"
    if requested == "iverilog":
        if not has_iverilog:
            raise RuntimeError("requested simulator 'iverilog' not found on PATH")
        return "iverilog"
    if has_verilator:
        return "verilator"
    if has_iverilog:
        return "iverilog"
    raise RuntimeError("no supported simulator (verilator or iverilog+vvp) on PATH")


def verify_nsl_inventory(samples_dir: Path) -> dict[str, int]:
    all_nsl = {
        p.relative_to(samples_dir).as_posix()
        for p in samples_dir.rglob("*.nsl")
        if ".git" not in p.parts
    }
    direct_roots: set[str] = set()
    for s in ("NSL-1", "NSL-F"):
        for t in NSL1_TARGETS:
            direct_roots.add(f"{s}/{t}/{t}.nsl")
    for p in (samples_dir / "NSL_Tutorials").glob("*.nsl"):
        direct_roots.add(p.relative_to(samples_dir).as_posix())
    direct_roots.update(
        {
            "Comet2/system.nsl",
            "Comet2/fpga/almem.nsl",
            "m65nsl/ap1.nsl",
            "m65nsl/m65.nsl",
            "m65nsl/cpa.nsl",
            "snx2013/snx.nsl",
            "snx2013/system.nsl",
            *(f"SNX/{v}" for v in SNX_VARIANTS),
            "m8/NSL/m8.nsl",
            "m8/SIM/board.nsl",
            "midway/midway.nsl",
            "pop11-1.1.2/SIM/top.nsl",
            "pop11-1.1.2/SIM/rk.nsl",
            "pop11-1.1.2/SRC/pop11.nsl",
            "pop11-1.1.2/SRC/top.nsl",
            "uart/uart.nsl",
        }
    )

    inc_re = re.compile(r'^\s*#include\s+"([^"]+)"', re.MULTILINE)
    visited: set[str] = set()
    queue = [r for r in direct_roots if (samples_dir / r).exists()]
    while queue:
        rel = queue.pop()
        if rel in visited:
            continue
        visited.add(rel)
        cur_file = samples_dir / rel
        text = cur_file.read_text(encoding="utf-8", errors="ignore")
        for inc in inc_re.findall(text):
            for base in (cur_file.parent, samples_dir / rel.split("/")[0]):
                cand = (base / inc).resolve()
                if cand.is_file() and cand.suffix == ".nsl":
                    crel = cand.relative_to(samples_dir).as_posix()
                    if crel not in visited:
                        queue.append(crel)

    unaccounted = sorted(all_nsl - visited - EXCLUDED_UPSTREAM_SCRATCH)
    if unaccounted:
        raise RuntimeError(f"unaccounted .nsl files in NSLSamples: {unaccounted}")
    return {
        "total_nsl_files": len(all_nsl),
        "covered_nsl_files": len(visited),
        "excluded_scratch_files": len(EXCLUDED_UPSTREAM_SCRATCH),
    }


def compile_nsl(
    nsxc: Path,
    sources: list[Path],
    out_sv: Path,
    *,
    top: str | None = None,
    extra_args: list[str] | None = None,
    cwd: Path | None = None,
) -> None:
    cmd = [str(nsxc), "--compat=nsl", "--target", "sim"]
    if top:
        cmd.extend(["--top", top])
    if extra_args:
        cmd.extend(extra_args)
    cmd.extend([str(s) for s in sources])
    cmd.extend(["--output", str(out_sv)])
    res = run_proc(cmd, cwd=cwd)
    if res.returncode != 0 or not out_sv.is_file():
        raise RuntimeError(
            f"nsxc failed ({' '.join(cmd)}):\n{res.stdout}\n{res.stderr}"
        )


def formal_verify_nsl(
    nsxc: Path,
    sources: list[Path],
    work_dir: Path,
    tag_name: str,
    *,
    top: str | None = None,
    extra_args: list[str] | None = None,
    cwd: Path | None = None,
    bound: int = 2,
    timeout_sec: int = 15,
) -> tuple[bool, str]:
    report_file = work_dir / f"{tag_name}.verify.json"
    diag_file = work_dir / f"{tag_name}.diag.json"
    cmd = [
        str(nsxc),
        "--compat",
        "nsl",
        "--verify",
        "--prove",
        "--bound",
        str(bound),
        "--verify-json",
        str(report_file),
        "--diagnostics-json",
        str(diag_file),
    ]
    if top:
        cmd.extend(["--top", top])
    if extra_args:
        cmd.extend(extra_args)
    cmd.extend([str(s) for s in sources])
    try:
        res = run_proc(cmd, cwd=cwd, timeout=timeout_sec)
    except subprocess.TimeoutExpired:
        return False, f"{tag_name}:TIMEOUT"

    if res.returncode < 0 or res.returncode == 2:
        raise RuntimeError(
            f"nsxc formal verify crashed/errored (rc={res.returncode}):\n{res.stderr}"
        )
    if diag_file.is_file():
        diags = json.loads(diag_file.read_text(encoding="utf-8"))
        fe_errs = [
            d.get("code", "")
            for d in diags
            if isinstance(d, dict)
            and str(d.get("severity", "")).lower() == "error"
            and not str(d.get("code", "")).startswith("V6")
        ]
        if fe_errs:
            raise RuntimeError(f"nsxc compile error ({fe_errs}):\n{res.stderr}")
    if not report_file.is_file():
        raise RuntimeError(f"missing --verify-json for {tag_name}:\n{res.stderr}")

    doc = json.loads(report_file.read_text(encoding="utf-8"))
    status = doc.get("overall_status") if isinstance(doc, dict) else None
    props = doc.get("properties") if isinstance(doc, dict) else None
    if (
        not isinstance(doc, dict)
        or doc.get("schema_version") != "1.0"
        or status not in ("PROVED", "SAFE", "VIOLATED", "INCONCLUSIVE")
        or not isinstance(props, list)
    ):
        raise RuntimeError(f"malformed --verify-json for {tag_name}: {status!r}")
    return True, f"{tag_name}:{status}({len(props)})"


def make_verify_case_result(
    suite: str,
    case: str,
    t0: float,
    checks: list[tuple[bool, str]],
) -> CaseResult:
    return CaseResult(
        suite=suite,
        case=case,
        compiled=False,
        simulated=False,
        passed=True,
        duration_sec=time.monotonic() - t0,
        detail=", ".join(note for _, note in checks),
        formal_verified=bool(checks) and all(done for done, _ in checks),
    )


def simulate_sv(
    simulator: str,
    sv_files: list[Path],
    top_module: str,
    work_dir: Path,
    *,
    run_cwd: Path | None = None,
) -> str:
    exec_cwd = run_cwd or work_dir
    rel_sv = [Path(os.path.relpath(f, work_dir)).as_posix() for f in sv_files]
    if simulator == "verilator":
        mdir = work_dir / "vobj"
        verilator_exe = (
            shutil.which("verilator_bin")
            if os.name == "nt" and shutil.which("verilator_bin")
            else (shutil.which("verilator") or shutil.which("verilator_bin"))
        )
        if not verilator_exe:
            raise RuntimeError("verilator executable not found on PATH")
        win_makeflags = (
            [
                "--MAKEFLAGS",
                "OPT_FAST=-O2",
                "--MAKEFLAGS",
                "OPT_SLOW=-O2",
                "--MAKEFLAGS",
                "OPT_GLOBAL=-O2",
            ]
            if os.name == "nt"
            else []
        )
        cmd = [
            verilator_exe,
            "--binary",
            "--timing",
            "-Wno-fatal",
            *win_makeflags,
            "--top-module",
            top_module,
            *rel_sv,
            "--Mdir",
            "vobj",
            "-o",
            "Vsim",
        ]
        bld = run_proc(cmd, cwd=work_dir, timeout=240)
        if bld.returncode != 0:
            raise RuntimeError(f"verilator build failed:\n{bld.stdout}\n{bld.stderr}")
        vsim_bin = mdir / "Vsim.exe" if (mdir / "Vsim.exe").is_file() else mdir / "Vsim"
        sim = run_proc([str(vsim_bin)], cwd=exec_cwd, timeout=180)
    elif simulator == "iverilog":
        vvp_out = work_dir / "sim.vvp"
        bld = run_proc(
            [
                "iverilog",
                "-g2012",
                "-s",
                top_module,
                "-o",
                "sim.vvp",
                *rel_sv,
            ],
            cwd=work_dir,
            timeout=180,
        )
        if bld.returncode != 0:
            raise RuntimeError(f"iverilog build failed:\n{bld.stdout}\n{bld.stderr}")
        sim = run_proc(["vvp", str(vvp_out)], cwd=exec_cwd, timeout=180)
    else:
        raise RuntimeError(f"unsupported simulator: {simulator}")

    combined = f"{sim.stdout}\n{sim.stderr}"
    if sim.returncode != 0:
        raise RuntimeError(f"simulation exited {sim.returncode}:\n{combined}")
    if "NSX_HARNESS_TIMEOUT" in combined:
        raise RuntimeError(f"simulation timed out:\n{combined}")
    return sim.stdout


def make_clock_reset_tb(
    dut_name: str,
    *,
    active_low_reset: bool = False,
    max_delay: int = 500000,
) -> str:
    rst_assert = "1'b0" if active_low_reset else "1'b1"
    rst_deassert = "1'b1" if active_low_reset else "1'b0"
    return (
        "module tb;\n"
        "  logic m_clock = 1'b0;\n"
        f"  logic p_reset = {rst_assert};\n"
        "  always #5 m_clock = ~m_clock;\n"
        f"  {dut_name} dut(.m_clock(m_clock), .p_reset(p_reset));\n"
        "  initial begin\n"
        f"    #22 p_reset = {rst_deassert};\n"
        f'    #{max_delay} $display("NSX_HARNESS_TIMEOUT");\n'
        "    $finish;\n"
        "  end\n"
        "endmodule\n"
    )


def run_nsl1_or_nslf_case(cfg: HarnessConfig, suite: str, target: str) -> CaseResult:
    t0 = time.monotonic()
    src_dir = cfg.samples_dir / suite / target
    nsl_file = src_dir / f"{target}.nsl"
    main_file = src_dir / f"{target}.main"
    with tempfile.TemporaryDirectory(prefix=f"nsx-{suite}-{target}-") as tmp:
        wdir = Path(tmp)
        if cfg.mode == "verify":
            chk = formal_verify_nsl(
                cfg.nsxc, [nsl_file], wdir, target, top=target, cwd=src_dir
            )
            return make_verify_case_result(suite, target, t0, [chk])
        out_sv = wdir / f"{target}.sv"
        compile_nsl(cfg.nsxc, [nsl_file], out_sv, top=target, cwd=src_dir)
        if cfg.mode == "compile-only":
            return CaseResult(suite, target, True, False, True, time.monotonic() - t0)

        tb_sv = wdir / "tb_wrap.sv"
        if target == "NS17":
            # Upstream NS17.main peeks nsl2vl internal FSM net `_reg_0`; drive
            # public port `\do ` across reset and FSM transitions instead.
            tb_sv.write_text(
                "module main;\n"
                "  logic m_clock = 1'b0, p_reset = 1'b0, do_i = 1'b0;\n"
                "  always #5 m_clock = ~m_clock;\n"
                "  NS17 dut(.m_clock(m_clock), .p_reset(p_reset), .\\do (do_i));\n"
                "  initial begin\n"
                "    #12 p_reset = 1'b1; #20 p_reset = 1'b0;\n"
                "    @(negedge m_clock) do_i = 1'b1;\n"
                "    @(negedge m_clock) do_i = 1'b0;\n"
                "    repeat (10) @(posedge m_clock);\n"
                '    $display("NS17_PORT_OK");\n'
                "    $finish;\n"
                "  end\n"
                "endmodule\n",
                encoding="utf-8",
            )
            out = simulate_sv(cfg.simulator, [out_sv, tb_sv], "main", wdir)
            if "NS17_PORT_OK" not in out:
                raise RuntimeError(f"NS17 unexpected output:\n{out}")
        else:
            raw_main = main_file.read_text(encoding="utf-8", errors="ignore")
            tb_sv.write_text(
                '`begin_keywords "1364-2001"\n' + raw_main + "\n`end_keywords\n",
                encoding="utf-8",
            )
            simulate_sv(cfg.simulator, [out_sv, tb_sv], "main", wdir, run_cwd=src_dir)
        return CaseResult(suite, target, True, True, True, time.monotonic() - t0)


def run_tutorial_case(cfg: HarnessConfig, name: str) -> CaseResult:
    t0 = time.monotonic()
    src_dir = cfg.samples_dir / "NSL_Tutorials"
    nsl_file = src_dir / f"{name}.nsl"
    with tempfile.TemporaryDirectory(prefix=f"nsx-tut-{name}-") as tmp:
        wdir = Path(tmp)
        if cfg.mode == "verify":
            chk = formal_verify_nsl(
                cfg.nsxc, [nsl_file], wdir, name, top=name, cwd=src_dir
            )
            return make_verify_case_result("NSL_Tutorials", name, t0, [chk])
        out_sv = wdir / f"{name}.sv"
        compile_nsl(cfg.nsxc, [nsl_file], out_sv, top=name, cwd=src_dir)
        if cfg.mode == "compile-only" or name == "tut12":
            return CaseResult(
                "NSL_Tutorials", name, True, False, True, time.monotonic() - t0
            )
        tb_sv = wdir / "tb.sv"
        tb_sv.write_text(make_clock_reset_tb(name, max_delay=800000), encoding="utf-8")
        out = simulate_sv(cfg.simulator, [out_sv, tb_sv], "tb", wdir, run_cwd=src_dir)
        for needle in TUTORIAL_EXPECTATIONS[name]:
            if needle not in out:
                raise RuntimeError(
                    f"tutorial {name} missing expected '{needle}' in output:\n{out}"
                )
        return CaseResult(
            "NSL_Tutorials", name, True, True, True, time.monotonic() - t0
        )


def run_comet2_case(cfg: HarnessConfig, cas_name: str) -> CaseResult:
    t0 = time.monotonic()
    src_dir = cfg.samples_dir / "Comet2"
    with tempfile.TemporaryDirectory(prefix=f"nsx-comet2-{cas_name}-") as tmp:
        wdir = Path(tmp)
        for item in src_dir.iterdir():
            if item.is_file():
                shutil.copy2(item, wdir / item.name)
        asm = run_proc([sys.executable, "asm.py", f"{cas_name}.cas"], cwd=wdir)
        if asm.returncode != 0:
            raise RuntimeError(f"Comet2 asm.py {cas_name} failed:\n{asm.stderr}")
        shutil.copy2(wdir / f"{cas_name}.hex", wdir / "comet.mem")

        if cfg.mode == "verify":
            checks = [
                formal_verify_nsl(
                    cfg.nsxc,
                    [wdir / "system.nsl"],
                    wdir,
                    "system",
                    top="system",
                    cwd=wdir,
                )
            ]
            if cas_name == "test01":
                checks.append(
                    formal_verify_nsl(
                        cfg.nsxc,
                        [src_dir / "fpga" / "almem.nsl"],
                        wdir,
                        "almem",
                        top="sys",
                        cwd=src_dir / "fpga",
                    )
                )
            return make_verify_case_result("Comet2", cas_name, t0, checks)

        out_sv = wdir / "system.sv"
        if cas_name == "test01" and cfg.nsx is not None:
            # Verify `nsx check` + `nsx build` with nsx.toml manifest options too.
            (wdir / "nsx.toml").write_text(
                '[package]\nname = "system"\n'
                '[build]\nsources = ["system.nsl"]\n'
                'options = ["--compat", "nsl", "--target", "sim"]\n',
                encoding="utf-8",
            )
            chk = run_proc([str(cfg.nsx), "check"], cwd=wdir)
            if chk.returncode != 0:
                raise RuntimeError(f"nsx check failed on Comet2:\n{chk.stderr}")
            bld = run_proc([str(cfg.nsx), "build"], cwd=wdir)
            if bld.returncode != 0:
                raise RuntimeError(f"nsx build failed on Comet2:\n{bld.stderr}")
            built_sv = wdir / "target" / "system.sv"
            if not built_sv.is_file():
                raise RuntimeError(f"expected nsx build artifact missing: {built_sv}")
            shutil.copy2(built_sv, out_sv)
        else:
            compile_nsl(cfg.nsxc, [wdir / "system.nsl"], out_sv, top="system", cwd=wdir)

        if cas_name == "test01":
            compile_nsl(
                cfg.nsxc,
                [src_dir / "fpga" / "almem.nsl"],
                wdir / "almem.sv",
                cwd=src_dir / "fpga",
            )

        if cfg.mode == "compile-only":
            return CaseResult(
                "Comet2", cas_name, True, False, True, time.monotonic() - t0
            )

        tb_sv = wdir / "tb.sv"
        tb_sv.write_text(
            make_clock_reset_tb("system", max_delay=2000000), encoding="utf-8"
        )
        out = simulate_sv(cfg.simulator, [out_sv, tb_sv], "tb", wdir, run_cwd=wdir)
        expected_mem = COMET2_CASES[cas_name]
        if "CPU HALT" not in out or expected_mem not in out:
            raise RuntimeError(
                f"Comet2 {cas_name} missing '{expected_mem}' or CPU HALT:\n{out}"
            )
        return CaseResult("Comet2", cas_name, True, True, True, time.monotonic() - t0)


def run_m65nsl_suite(cfg: HarnessConfig) -> CaseResult:
    t0 = time.monotonic()
    src_dir = cfg.samples_dir / "m65nsl"
    with tempfile.TemporaryDirectory(prefix="nsx-m65nsl-") as tmp:
        wdir = Path(tmp)
        if cfg.mode == "verify":
            m65_targets = (
                ("m65.nsl", "m65"),
                ("cpa.nsl", "cpa8"),
                ("ap1.nsl", "ap1"),
            )
            checks = [
                formal_verify_nsl(
                    cfg.nsxc,
                    [src_dir / name],
                    wdir,
                    Path(name).stem,
                    top=top_mod,
                    extra_args=["-I", str(src_dir)],
                    cwd=src_dir,
                )
                for name, top_mod in m65_targets
            ]
            return make_verify_case_result("m65nsl", "ap1", t0, checks)
        for name in ("m65.nsl", "cpa.nsl"):
            compile_nsl(
                cfg.nsxc,
                [src_dir / name],
                wdir / f"{Path(name).stem}.sv",
                extra_args=["-I", str(src_dir)],
                cwd=src_dir,
            )
        ap1_sv = wdir / "ap1.sv"
        compile_nsl(
            cfg.nsxc,
            [src_dir / "ap1.nsl"],
            ap1_sv,
            top="ap1",
            extra_args=["-I", str(src_dir)],
            cwd=src_dir,
        )
        if cfg.mode == "compile-only":
            return CaseResult("m65nsl", "ap1", True, False, True, time.monotonic() - t0)
        tb_sv = wdir / "tb.sv"
        tb_sv.write_text(make_clock_reset_tb("ap1", max_delay=2000000), encoding="utf-8")
        simulate_sv(cfg.simulator, [ap1_sv, tb_sv], "tb", wdir, run_cwd=src_dir)
        return CaseResult("m65nsl", "ap1", True, True, True, time.monotonic() - t0)


def run_snx2013_suite(cfg: HarnessConfig) -> CaseResult:
    t0 = time.monotonic()
    src_dir = cfg.samples_dir / "snx2013"
    with tempfile.TemporaryDirectory(prefix="nsx-snx2013-") as tmp:
        wdir = Path(tmp)
        for item in src_dir.iterdir():
            if item.is_file():
                shutil.copy2(item, wdir / item.name)
        shutil.copy2(src_dir / "reidai.mem", wdir / "snx.mem")
        snx2013_flags = [
            "--reset-polarity",
            "active-low",
            "-DMEMADRSZ=12",
            "-DDATAOFF=0x1000",
            "-DRAMEND=0x2000",
        ]
        if cfg.mode == "verify":
            chk = formal_verify_nsl(
                cfg.nsxc,
                [wdir / "snx.nsl", wdir / "system.nsl"],
                wdir,
                "system",
                top="system",
                extra_args=snx2013_flags,
                cwd=wdir,
            )
            return make_verify_case_result("snx2013", "system", t0, [chk])
        out_sv = wdir / "system.sv"
        compile_nsl(
            cfg.nsxc,
            [wdir / "snx.nsl", wdir / "system.nsl"],
            out_sv,
            top="system",
            extra_args=snx2013_flags,
            cwd=wdir,
        )
        if cfg.mode == "compile-only":
            return CaseResult(
                "snx2013", "system", True, False, True, time.monotonic() - t0
            )
        tb_sv = wdir / "tb.sv"
        tb_sv.write_text(
            make_clock_reset_tb("system", active_low_reset=True, max_delay=2500000),
            encoding="utf-8",
        )
        out = simulate_sv(cfg.simulator, [out_sv, tb_sv], "tb", wdir, run_cwd=wdir)
        if "PC:0114 IS:9b00" not in out:
            raise RuntimeError(f"snx2013 missing instruction trace:\n{out}")
        return CaseResult("snx2013", "system", True, True, True, time.monotonic() - t0)


def run_snx_suite(cfg: HarnessConfig) -> CaseResult:
    t0 = time.monotonic()
    src_dir = cfg.samples_dir / "SNX"
    with tempfile.TemporaryDirectory(prefix="nsx-snx-") as tmp:
        wdir = Path(tmp)
        extra = ["--reset-polarity", "active-low", "-I", str(src_dir)]
        if cfg.mode == "verify":
            checks = [
                formal_verify_nsl(
                    cfg.nsxc,
                    [src_dir / variant],
                    wdir,
                    Path(variant).stem,
                    top="inc16" if variant == "inc16.nsl" else "snx",
                    extra_args=extra,
                    cwd=src_dir,
                )
                for variant in SNX_VARIANTS
            ]
            return make_verify_case_result("SNX", "snx+variants", t0, checks)
        for variant in SNX_VARIANTS:
            vstem = Path(variant).stem
            compile_nsl(
                cfg.nsxc,
                [src_dir / variant],
                wdir / f"{vstem}.sv",
                extra_args=extra,
                cwd=src_dir,
            )
        if cfg.mode == "compile-only":
            return CaseResult(
                "SNX", "snx+variants", True, False, True, time.monotonic() - t0
            )
        shutil.copy2(src_dir / "reidai.mem", wdir / "snx.mem")
        dmem_src = (
            src_dir / "snx.dmem"
            if (src_dir / "snx.dmem").is_file()
            else src_dir / "reidai.mem"
        )
        shutil.copy2(dmem_src, wdir / "snx.dmem")
        snx_sv = wdir / "snx_top.sv"
        compile_nsl(
            cfg.nsxc,
            [src_dir / "snx.nsl"],
            snx_sv,
            top="snx",
            extra_args=["--reset-polarity", "active-low", "-I", str(src_dir)],
            cwd=src_dir,
        )
        tb_sv = wdir / "tb_snx.sv"
        tb_sv.write_text(
            "module tb;\n"
            "  logic m_clock = 1'b0, p_reset = 1'b0;\n"
            "  logic [15:0] imem [0:1023];\n"
            "  logic [15:0] dmem [0:1023];\n"
            "  logic [15:0] inst = 16'h0, datai = 16'h0;\n"
            "  wire [15:0] datao, iadrs, adrs;\n"
            "  wire inst_read, inst_write, memory_read, memory_write, wb, hlt;\n"
            "  always #5 m_clock = ~m_clock;\n"
            "  snx cpu(.p_reset(p_reset), .m_clock(m_clock), .inst(inst),\n"
            "          .datai(datai), .datao(datao), .iadrs(iadrs), .adrs(adrs),\n"
            "          .inst_read(inst_read), .inst_write(inst_write),\n"
            "          .memory_read(memory_read), .memory_write(memory_write),\n"
            "          .wb(wb), .hlt(hlt));\n"
            "  always @(negedge m_clock) begin\n"
            "    if (memory_read && !adrs[15]) datai <= dmem[adrs[9:0]];\n"
            "    if (memory_write && !adrs[15]) dmem[adrs[9:0]] <= datao;\n"
            "    if (inst_read) inst <= imem[iadrs[9:0]];\n"
            "    if (hlt) begin\n"
            '      $display("SNX_HALT_DMEM0=%04x", dmem[0]);\n'
            "      $finish;\n"
            "    end\n"
            "  end\n"
            "  initial begin\n"
            '    $readmemh("snx.mem", imem);\n'
            '    $readmemh("snx.dmem", dmem);\n'
            "    #10 p_reset = 1'b1;\n"
            '    #300000 $display("NSX_HARNESS_TIMEOUT");\n'
            "    $finish;\n"
            "  end\n"
            "endmodule\n",
            encoding="utf-8",
        )
        out = simulate_sv(cfg.simulator, [snx_sv, tb_sv], "tb", wdir, run_cwd=wdir)
        if "SNX_HALT_DMEM0=0006" not in out:
            raise RuntimeError(f"SNX unexpected dmem[0] result:\n{out}")
        return CaseResult(
            "SNX", "snx+variants", True, True, True, time.monotonic() - t0
        )


def run_m8_suite(cfg: HarnessConfig) -> CaseResult:
    t0 = time.monotonic()
    m8_dir = cfg.samples_dir / "m8"
    with tempfile.TemporaryDirectory(prefix="nsx-m8-") as tmp:
        wdir = Path(tmp)
        if cfg.mode == "verify":
            c_m8 = formal_verify_nsl(
                cfg.nsxc,
                [m8_dir / "NSL" / "m8.nsl"],
                wdir,
                "m8",
                top="m8",
                extra_args=["-I", str(m8_dir / "NSL")],
                cwd=m8_dir / "NSL",
            )
            c_brd = formal_verify_nsl(
                cfg.nsxc,
                [m8_dir / "SIM" / "board.nsl"],
                wdir,
                "board",
                top="board",
                cwd=m8_dir / "SIM",
            )
            return make_verify_case_result("m8", "m8+board", t0, [c_m8, c_brd])
        m8_sv = wdir / "m8.sv"
        compile_nsl(
            cfg.nsxc,
            [m8_dir / "NSL" / "m8.nsl"],
            m8_sv,
            top="m8",
            extra_args=["-I", str(m8_dir / "NSL")],
            cwd=m8_dir / "NSL",
        )
        compile_nsl(
            cfg.nsxc,
            [m8_dir / "SIM" / "board.nsl"],
            wdir / "board.sv",
            top="board",
            cwd=m8_dir / "SIM",
        )
        if cfg.mode == "compile-only":
            return CaseResult("m8", "m8+board", True, False, True, time.monotonic() - t0)
        shutil.copy2(m8_dir / "SIM" / "m8.mem", wdir / "m8.mem")
        tb_sv = wdir / "tb_m8.sv"
        tb_sv.write_text(
            "module tb;\n"
            "  logic m_clock = 1'b0, p_reset = 1'b1, start = 1'b0;\n"
            "  logic [7:0] ram [0:255];\n"
            "  wire [7:0] a, d;\n"
            "  wire mr, mw;\n"
            "  wire [7:0] i = mr ? ram[a] : 8'h00;\n"
            "  integer writes = 0;\n"
            "  always #5 m_clock = ~m_clock;\n"
            "  m8 cpu(.m_clock(m_clock), .p_reset(p_reset), .start(start),\n"
            "         .a(a), .d(d), .i(i), .mr(mr), .mw(mw));\n"
            "  always @(posedge m_clock) begin\n"
            "    if (mw) begin ram[a] <= d; writes <= writes + 1; end\n"
            "  end\n"
            "  initial begin\n"
            '    $readmemh("m8.mem", ram);\n'
            "    #22 p_reset = 1'b0;\n"
            "    @(negedge m_clock) start = 1'b1;\n"
            "    @(negedge m_clock) start = 1'b0;\n"
            '    #5000 $display("M8_OK writes=%0d r24=%02x r25=%02x",\n'
            "                   writes, ram[8'h24], ram[8'h25]);\n"
            "    $finish;\n"
            "  end\n"
            "endmodule\n",
            encoding="utf-8",
        )
        out = simulate_sv(cfg.simulator, [m8_sv, tb_sv], "tb", wdir, run_cwd=wdir)
        if "M8_OK writes=40 r24=36 r25=27" not in out:
            raise RuntimeError(f"m8 unexpected simulation output:\n{out}")
        return CaseResult("m8", "m8+board", True, True, True, time.monotonic() - t0)


def run_midway_suite(cfg: HarnessConfig) -> CaseResult:
    t0 = time.monotonic()
    src_dir = cfg.samples_dir / "midway"
    with tempfile.TemporaryDirectory(prefix="nsx-midway-") as tmp:
        wdir = Path(tmp)
        if cfg.mode == "verify":
            chk = formal_verify_nsl(
                cfg.nsxc,
                [src_dir / "midway.nsl"],
                wdir,
                "midway",
                top="midway",
                extra_args=["-I", str(src_dir)],
                cwd=src_dir,
            )
            return make_verify_case_result("midway", "midway", t0, [chk])
        out_sv = wdir / "midway.sv"
        compile_nsl(
            cfg.nsxc,
            [src_dir / "midway.nsl"],
            out_sv,
            top="midway",
            extra_args=["-I", str(src_dir)],
            cwd=src_dir,
        )
        if cfg.mode == "compile-only":
            return CaseResult("midway", "midway", True, False, True, time.monotonic() - t0)
        tb_sv = wdir / "tb_midway.sv"
        tb_sv.write_text(
            "module tb;\n"
            "  logic m_clock = 1'b0, p_reset = 1'b1;\n"
            "  logic [2:0] btn = 3'b0;\n"
            "  logic RXD = 1'b1, PS2D = 1'b1, PS2C = 1'b1;\n"
            "  logic [7:0] sw = 8'h00;\n"
            "  wire TXD, VGA_R, VGA_G, VGA_B, VGA_H, VGA_V;\n"
            "  wire [7:0] led, sseg;\n"
            "  wire [3:0] an;\n"
            "  always #5 m_clock = ~m_clock;\n"
            "  midway dut(.m_clock(m_clock), .p_reset(p_reset), .btn(btn),\n"
            "             .RXD(RXD), .PS2D(PS2D), .PS2C(PS2C), .sw(sw),\n"
            "             .TXD(TXD), .VGA_R(VGA_R), .VGA_G(VGA_G), .VGA_B(VGA_B),\n"
            "             .VGA_H(VGA_H), .VGA_V(VGA_V), .led(led),\n"
            "             .sseg(sseg), .an(an));\n"
            "  initial begin\n"
            "    #22 p_reset = 1'b0;\n"
            "    repeat (500) @(posedge m_clock);\n"
            '    $display("MIDWAY_SIM_OK an=%x", an);\n'
            "    $finish;\n"
            "  end\n"
            "endmodule\n",
            encoding="utf-8",
        )
        out = simulate_sv(cfg.simulator, [out_sv, tb_sv], "tb", wdir)
        if "MIDWAY_SIM_OK" not in out:
            raise RuntimeError(f"midway simulation failed:\n{out}")
        return CaseResult("midway", "midway", True, True, True, time.monotonic() - t0)


def run_pop11_suite(cfg: HarnessConfig) -> CaseResult:
    t0 = time.monotonic()
    pop_dir = cfg.samples_dir / "pop11-1.1.2"
    sim_dir = pop_dir / "SIM"
    src_dir = pop_dir / "SRC"
    with tempfile.TemporaryDirectory(prefix="nsx-pop11-") as tmp:
        wdir = Path(tmp)
        if cfg.mode == "verify":
            c_src = formal_verify_nsl(
                cfg.nsxc,
                [src_dir / "top.nsl"],
                wdir,
                "src_top",
                top="top",
                cwd=src_dir,
            )
            c_sim = formal_verify_nsl(
                cfg.nsxc,
                [sim_dir / "top.nsl", src_dir / "pop11.nsl", sim_dir / "rk.nsl"],
                wdir,
                "pop11_linked",
                top="top",
                cwd=sim_dir,
            )
            return make_verify_case_result(
                "pop11-1.1.2", "top+pop11+rk", t0, [c_src, c_sim]
            )
        compile_nsl(cfg.nsxc, [src_dir / "top.nsl"], wdir / "src_top.sv", cwd=src_dir)

        linked_sv = wdir / "pop11_linked.sv"
        compile_nsl(
            cfg.nsxc,
            [sim_dir / "top.nsl", src_dir / "pop11.nsl", sim_dir / "rk.nsl"],
            linked_sv,
            cwd=sim_dir,
        )
        if cfg.mode == "compile-only":
            return CaseResult(
                "pop11-1.1.2", "top+pop11+rk", True, False, True, time.monotonic() - t0
            )
        tb_sv = wdir / "tb_pop11.sv"
        tb_sv.write_text(
            "module tb;\n"
            "  logic m_clock = 1'b0, p_reset = 1'b1;\n"
            "  logic [15:0] D0in = 16'h00a0, D1in = 16'h00a0;\n"
            "  logic [15:0] in_bus = 16'h0, dsk_in = 16'h0;\n"
            "  logic rts = 1'b0, txd = 1'b1;\n"
            "  wire [15:0] D0out, D1out, adr, out_bus, dsk_out;\n"
            "  wire [20:0] dsk_adr;\n"
            "  wire cs0, cs1, ble0, bhe0, ble1, bhe1, cts, rxd;\n"
            "  wire rd, wt, rd_lo, rd_hi, wt_lo, wt_hi, dsk_rd, dsk_wt;\n"
            "  integer rd_count = 0;\n"
            "  always #5 m_clock = ~m_clock;\n"
            "  top_module dut(\n"
            "    .m_clock(m_clock), .p_reset(p_reset),\n"
            "    .D0in(D0in), .D1in(D1in), .D0out(D0out), .D1out(D1out),\n"
            "    .adr(adr), .cs0(cs0), .cs1(cs1),\n"
            "    .ble0(ble0), .bhe0(bhe0), .ble1(ble1), .bhe1(bhe1),\n"
            "    .in(in_bus), .out(out_bus), .rts(rts), .txd(txd),\n"
            "    .cts(cts), .rxd(rxd), .dsk_in(dsk_in), .dsk_out(dsk_out),\n"
            "    .dsk_adr(dsk_adr), .rd(rd), .wt(wt),\n"
            "    .rd_lo(rd_lo), .rd_hi(rd_hi), .wt_lo(wt_lo), .wt_hi(wt_hi),\n"
            "    .dsk_rd(dsk_rd), .dsk_wt(dsk_wt));\n"
            "  always @(posedge m_clock) if (!p_reset && rd) rd_count <= rd_count + 1;\n"
            "  initial begin\n"
            "    #22 p_reset = 1'b0;\n"
            "    repeat (400) @(posedge m_clock);\n"
            '    $display("POP11_SIM_OK rd_count=%0d", rd_count);\n'
            "    $finish;\n"
            "  end\n"
            "endmodule\n",
            encoding="utf-8",
        )
        out = simulate_sv(cfg.simulator, [linked_sv, tb_sv], "tb", wdir)
        if "POP11_SIM_OK" not in out:
            raise RuntimeError(f"pop11-1.1.2 simulation failed:\n{out}")
        return CaseResult(
            "pop11-1.1.2", "top+pop11+rk", True, True, True, time.monotonic() - t0
        )


def run_uart_suite(cfg: HarnessConfig) -> CaseResult:
    t0 = time.monotonic()
    src_dir = cfg.samples_dir / "uart"
    with tempfile.TemporaryDirectory(prefix="nsx-uart-") as tmp:
        wdir = Path(tmp)
        if cfg.mode == "verify":
            chk = formal_verify_nsl(
                cfg.nsxc,
                [src_dir / "uart.nsl"],
                wdir,
                "uart",
                top="uart",
                extra_args=["-I", str(src_dir)],
                cwd=src_dir,
            )
            return make_verify_case_result("uart", "loopback", t0, [chk])
        out_sv = wdir / "uart.sv"
        compile_nsl(
            cfg.nsxc,
            [src_dir / "uart.nsl"],
            out_sv,
            top="uart",
            extra_args=["-I", str(src_dir)],
            cwd=src_dir,
        )
        if cfg.mode == "compile-only":
            return CaseResult("uart", "loopback", True, False, True, time.monotonic() - t0)
        tb_sv = wdir / "tb_uart.sv"
        tb_sv.write_text(
            "module tb;\n"
            "  logic m_clock = 1'b0, p_reset = 1'b1;\n"
            "  logic [7:0] data_out = 8'h00;\n"
            "  logic [15:0] ck_div = 16'd20;\n"
            "  logic send_txdata = 1'b0, read_rxdata = 1'b0, set_divider = 1'b0;\n"
            "  wire [7:0] data_in;\n"
            "  wire txd, txready, rxready;\n"
            "  always #5 m_clock = ~m_clock;\n"
            "  uart dut(.m_clock(m_clock), .p_reset(p_reset),\n"
            "           .rxd(txd), .data_in(data_in),\n"
            "           .read_rxdata(read_rxdata), .rxready(rxready),\n"
            "           .txd(txd), .data_out(data_out),\n"
            "           .send_txdata(send_txdata), .txready(txready),\n"
            "           .ck_div(ck_div), .set_divider(set_divider));\n"
            "  task automatic send_and_expect(input [7:0] b);\n"
            "    wait (txready === 1'b1);\n"
            "    @(negedge m_clock);\n"
            "    data_out = b; send_txdata = 1'b1;\n"
            "    @(negedge m_clock);\n"
            "    send_txdata = 1'b0;\n"
            "    wait (rxready === 1'b1);\n"
            "    wait (txready === 1'b1);\n"
            "    @(negedge m_clock);\n"
            "    read_rxdata = 1'b1;\n"
            "    #1;\n"
            "    if (data_in !== b) begin\n"
            '      $display("UART_MISMATCH got=%02x exp=%02x", data_in, b);\n'
            "      $fatal(1);\n"
            "    end\n"
            "    @(negedge m_clock);\n"
            "    read_rxdata = 1'b0;\n"
            "  endtask\n"
            "  initial begin\n"
            "    #22 p_reset = 1'b0;\n"
            "    @(negedge m_clock) set_divider = 1'b1;\n"
            "    @(negedge m_clock) set_divider = 1'b0;\n"
            "    send_and_expect(8'hA5);\n"
            "    send_and_expect(8'h3C);\n"
            '    $display("UART_LOOPBACK_OK");\n'
            "    $finish;\n"
            "  end\n"
            "  initial begin\n"
            '    #20000000 $display("NSX_HARNESS_TIMEOUT");\n'
            "    $finish;\n"
            "  end\n"
            "endmodule\n",
            encoding="utf-8",
        )
        out = simulate_sv(cfg.simulator, [out_sv, tb_sv], "tb", wdir)
        if "UART_LOOPBACK_OK" not in out:
            raise RuntimeError(f"uart loopback failed:\n{out}")
        return CaseResult("uart", "loopback", True, True, True, time.monotonic() - t0)


def build_tasks(cfg: HarnessConfig) -> list[tuple[str, str, Callable[[], CaseResult]]]:
    tasks: list[tuple[str, str, Callable[[], CaseResult]]] = []
    wanted = set(cfg.suites)
    for s in ("NSL-1", "NSL-F"):
        if s in wanted:
            for target in NSL1_TARGETS:
                tasks.append(
                    (s, target, lambda s=s, target=target: run_nsl1_or_nslf_case(cfg, s, target))
                )
    if "NSL_Tutorials" in wanted:
        all_tuts = sorted([*TUTORIAL_EXPECTATIONS.keys(), "tut12"])
        for tut in all_tuts:
            tasks.append(("NSL_Tutorials", tut, lambda tut=tut: run_tutorial_case(cfg, tut)))
    if "Comet2" in wanted:
        for cas in COMET2_CASES:
            tasks.append(("Comet2", cas, lambda cas=cas: run_comet2_case(cfg, cas)))
    suite_runners: tuple[tuple[str, str, Callable[[HarnessConfig], CaseResult]], ...] = (
        ("m65nsl", "ap1", run_m65nsl_suite),
        ("snx2013", "system", run_snx2013_suite),
        ("SNX", "snx+variants", run_snx_suite),
        ("m8", "m8+board", run_m8_suite),
        ("midway", "midway", run_midway_suite),
        ("pop11-1.1.2", "top+pop11+rk", run_pop11_suite),
        ("uart", "loopback", run_uart_suite),
    )
    for sname, cname, fn in suite_runners:
        if sname in wanted:
            tasks.append((sname, cname, lambda fn=fn: fn(cfg)))
    return tasks


def dump_manifest() -> dict[str, object]:
    return {
        "repository": NSLSAMPLES_REPO,
        "pinned_commit": NSLSAMPLES_COMMIT,
        "suites": list(ALL_SUITES),
        "excluded_upstream_scratch": sorted(EXCLUDED_UPSTREAM_SCRATCH),
        "counts": {
            "NSL-1": len(NSL1_TARGETS),
            "NSL-F": len(NSL1_TARGETS),
            "NSL_Tutorials": len(TUTORIAL_EXPECTATIONS) + 1,
            "Comet2": len(COMET2_CASES),
            "m65nsl": 1,
            "snx2013": 1,
            "SNX": len(SNX_VARIANTS),
            "m8": 2,
            "midway": 1,
            "pop11-1.1.2": 4,
            "uart": 1,
        },
    }


def parse_args() -> argparse.Namespace:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--nsxc", type=Path, default=None, help="Path to installed nsxc binary")
    ap.add_argument("--nsx", type=Path, default=None, help="Path to installed nsx binary")
    ap.add_argument(
        "--samples-dir",
        type=Path,
        default=Path(f"/tmp/NSLSamples-{NSLSAMPLES_COMMIT[:8]}"),
        help="Temporary directory where ip-arch/NSLSamples is cloned",
    )
    ap.add_argument("--commit", default=NSLSAMPLES_COMMIT, help="Pinned NSLSamples git SHA")
    ap.add_argument(
        "--mode",
        choices=("full", "compile-only", "compile", "verify"),
        default="full",
        help="Run compile + simulation ('full'), compilation only ('compile-only'/'compile'), or non-blocking formal verification ('verify')",
    )
    ap.add_argument(
        "--simulator",
        choices=("auto", "verilator", "iverilog"),
        default="auto",
        help="SystemVerilog simulator backend",
    )
    ap.add_argument(
        "--suite",
        action="append",
        choices=ALL_SUITES,
        default=None,
        help="Run only selected suite(s); defaults to all 11 suites",
    )
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 4)
    ap.add_argument(
        "--verify-installed",
        action="store_true",
        help="Reject build-tree environment variables and verify standalone package binaries",
    )
    ap.add_argument("--summary-json", type=Path, default=None)
    ap.add_argument("--dump-manifest", action="store_true")
    return ap.parse_args()


def main() -> int:
    args = parse_args()
    if args.dump_manifest:
        print(json.dumps(dump_manifest(), indent=2))
        return 0

    nsxc_str = str(args.nsxc) if args.nsxc else shutil.which("nsxc")
    if not nsxc_str:
        print("error: nsxc binary not found (pass --nsxc or add to PATH)", file=sys.stderr)
        return 2
    nsxc_path = Path(nsxc_str).resolve()

    nsx_path: Path | None = None
    if args.nsx:
        nsx_path = args.nsx.resolve()
    else:
        sibling = nsxc_path.parent / ("nsx.exe" if nsxc_path.suffix.lower() == ".exe" else "nsx")
        if sibling.is_file():
            nsx_path = sibling

    if args.verify_installed:
        verify_installed_isolation(nsxc_path, nsx_path)

    run_mode = "compile-only" if args.mode == "compile" else args.mode
    simulator = detect_simulator(args.simulator, run_mode)
    ensure_nslsamples_checkout(args.samples_dir, args.commit)
    inv = verify_nsl_inventory(args.samples_dir)

    suites = tuple(dict.fromkeys(args.suite)) if args.suite else ALL_SUITES
    cfg = HarnessConfig(
        nsxc=nsxc_path,
        nsx=nsx_path,
        samples_dir=args.samples_dir.resolve(),
        mode=run_mode,
        simulator=simulator,
        jobs=max(1, args.jobs),
        suites=suites,
    )

    tasks = build_tasks(cfg)
    print(
        f"[NSLSamples] commit={args.commit[:12]} mode={cfg.mode} sim={simulator} "
        f"suites={len(suites)} cases={len(tasks)} inventory={inv['covered_nsl_files']}/{inv['total_nsl_files']} "
        f"nsxc={cfg.nsxc}",
        flush=True,
    )

    results: list[CaseResult] = []
    t_start = time.monotonic()
    with ThreadPoolExecutor(max_workers=cfg.jobs) as pool:
        fut_map = {
            pool.submit(fn): (sname, cname) for sname, cname, fn in tasks
        }
        for fut in as_completed(fut_map):
            sname, cname = fut_map[fut]
            try:
                res = fut.result()
                results.append(res)
                if cfg.mode == "verify":
                    tag = f"VERIFY {res.detail}" if res.detail else "VERIFY"
                else:
                    tag = "SIM+BUILD" if res.simulated else "BUILD"
                print(
                    f"  [PASS] {res.suite}/{res.case} ({tag}, {res.duration_sec:.2f}s)",
                    flush=True,
                )
            except Exception as exc:  # noqa: BLE001
                results.append(
                    CaseResult(sname, cname, False, False, False, 0.0, str(exc))
                )
                print(f"  [FAIL] {sname}/{cname}: {exc}", file=sys.stderr, flush=True)

    elapsed = time.monotonic() - t_start
    results.sort(key=lambda r: (r.suite, r.case))
    failed = [r for r in results if not r.passed]
    sim_count = sum(1 for r in results if r.simulated and r.passed)
    comp_count = sum(1 for r in results if r.compiled and r.passed)
    ver_count = sum(1 for r in results if r.formal_verified and r.passed)

    summary = {
        "repository": NSLSAMPLES_REPO,
        "commit": args.commit,
        "mode": cfg.mode,
        "simulator": simulator,
        "nsxc": str(cfg.nsxc),
        "nsx": str(cfg.nsx) if cfg.nsx else None,
        "inventory": inv,
        "total_cases": len(results),
        "compiled_passed": comp_count,
        "simulated_passed": sim_count,
        "formal_verified_passed": ver_count,
        "failed_cases": len(failed),
        "elapsed_sec": round(elapsed, 2),
        "results": [asdict(r) for r in results],
    }
    if args.summary_json:
        args.summary_json.parent.mkdir(parents=True, exist_ok=True)
        args.summary_json.write_text(json.dumps(summary, indent=2), encoding="utf-8")

    if failed:
        print(
            f"[FAIL] NSLSamples verification failed: {len(failed)}/{len(results)} failed ({elapsed:.1f}s)",
            file=sys.stderr,
        )
        return 1

    if cfg.mode == "verify":
        print(
            f"[PASS] All {len(results)} NSLSamples cases passed "
            f"(formal_verified={ver_count}/{len(results)}, elapsed={elapsed:.1f}s)"
        )
    else:
        print(
            f"[PASS] All {len(results)} NSLSamples cases passed "
            f"(compiled={comp_count}, simulated={sim_count}, elapsed={elapsed:.1f}s)"
        )
    return 0


if __name__ == "__main__":
    sys.exit(main())
