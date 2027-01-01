#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Run non-blocking BMC (--verify) and k-induction (--prove) sweeps on third_party submodules."""

from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor, as_completed
from dataclasses import dataclass, field
import json
import os
from pathlib import Path
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import time
import tomllib

SAFETY_CODES: tuple[str, ...] = ("V6001", "V6002", "V6003", "V6004", "V6005")
VALID_FORMAL_STATUSES: frozenset[str] = frozenset(
    {"PROVED", "SAFE", "VIOLATED", "INCONCLUSIVE"}
)
ALL_OUTCOME_COLS: tuple[str, ...] = (
    "PROVED",
    "SAFE",
    "VIOLATED",
    "INCONCLUSIVE",
    "TIMEOUT",
)
FRONTEND_ERR_RE = re.compile(r"^E[1-5]\d{3}$")


@dataclass(frozen=True)
class VerifyTarget:
    submodule: str
    label: str
    kind: str  # "module" or "bundle"
    sources: tuple[Path, ...]
    flags: tuple[str, ...]
    bound: int
    cwd: Path


@dataclass
class ModeOutcome:
    submodule: str
    label: str
    kind: str
    mode: str  # "bmc" or "prove"
    bound: int
    status: str
    ci_ok: bool
    module_name: str = ""
    num_properties: int = 0
    sat_by_code: dict[str, int] = field(
        default_factory=lambda: dict.fromkeys(SAFETY_CODES, 0)
    )
    elapsed_sec: float = 0.0
    returncode: int | None = None
    error_detail: str = ""


def resolve_verifier_exe(explicit: Path | None, repo_root: Path) -> Path:
    suffix = ".exe" if os.name == "nt" else ""
    if explicit is not None:
        cand = explicit if explicit.is_file() else (repo_root / explicit)
        resolved = cand.resolve()
        if not resolved.is_file() or not os.access(resolved, os.X_OK):
            raise FileNotFoundError(
                f"verifier executable missing or not executable: {explicit}"
            )
        return resolved

    rel_candidates = (
        Path("build") / f"nsx-frontend-standalone{suffix}",
        Path("build-standalone") / f"nsx-frontend-standalone{suffix}",
        Path("build") / f"nsxc{suffix}",
    )
    for rel in rel_candidates:
        cand = (repo_root / rel).resolve()
        if cand.is_file() and os.access(cand, os.X_OK):
            return cand

    for tool_name in ("nsx-frontend-standalone", "nsxc"):
        found = shutil.which(tool_name)
        if found:
            return Path(found).resolve()

    raise FileNotFoundError(
        "could not locate nsx-frontend-standalone or nsxc (pass --exe PATH)"
    )


def collect_turbov_targets(
    repo_root: Path,
    mod_bound: int,
    bundle_bound: int,
    allow_missing: bool,
) -> tuple[list[VerifyTarget], list[dict[str, str]]]:
    turbov_dir = repo_root / "third_party" / "turboV"
    if not (turbov_dir / "CMakeLists.txt").is_file():
        if allow_missing:
            print(
                f"[turbov] skipping uninitialized submodule at {turbov_dir}",
                flush=True,
            )
            return [], []
        raise FileNotFoundError(
            f"third_party/turboV is not initialized at {turbov_dir}"
        )

    common_flags = (
        "--reset-polarity",
        "active-high",
        "-DENABLE_DEBUG",
        f"-I{turbov_dir / 'src' / 'core'}",
        f"-I{turbov_dir / 'src' / 'integration'}",
        f"-I{turbov_dir / 'src' / 'wishbone'}",
        f"-I{turbov_dir}",
    )

    core_srcs = sorted((turbov_dir / "src" / "core").glob("*.nsx"))
    integ_srcs = sorted((turbov_dir / "src" / "integration").glob("*.nsx"))
    wb_srcs = sorted((turbov_dir / "src" / "wishbone").glob("*.nsx"))
    sim_src = turbov_dir / "simulator" / "turboVSim.nsx"
    indiv_srcs = [*core_srcs, *integ_srcs, *wb_srcs, sim_src]

    targets: list[VerifyTarget] = [
        VerifyTarget(
            submodule="turbov",
            label=src.relative_to(turbov_dir).as_posix(),
            kind="module",
            sources=(src,),
            flags=common_flags,
            bound=mod_bound,
            cwd=turbov_dir,
        )
        for src in indiv_srcs
    ]

    # Exclude free_list.nsx in multi-file top bundles so turboV uses the
    # `declare free_list` interface from free_list.h while free_list.nsx itself
    # is verified directly in the individual module sweep above.
    bundle_rtl_srcs = tuple(
        p for p in (*core_srcs, *integ_srcs, *wb_srcs) if p.name != "free_list.nsx"
    )
    targets.append(
        VerifyTarget(
            submodule="turbov",
            label="bundle:turboV",
            kind="bundle",
            sources=bundle_rtl_srcs,
            flags=(*common_flags, "--top", "turboV"),
            bound=bundle_bound,
            cwd=turbov_dir,
        )
    )
    targets.append(
        VerifyTarget(
            submodule="turbov",
            label="bundle:turboVSim",
            kind="bundle",
            sources=(*bundle_rtl_srcs, sim_src),
            flags=(*common_flags, "--top", "turboVSim"),
            bound=bundle_bound,
            cwd=turbov_dir,
        )
    )
    return targets, []


def stage_rv32x_workspace(rv32x_dir: Path, stage_dir: Path) -> Path:
    mmcspi_orig = rv32x_dir / "integration" / "mmcspi" / "src"
    staged_mmcspi = stage_dir / "mmcspi"
    shutil.copytree(mmcspi_orig, staged_mmcspi / "src")

    patch_file = rv32x_dir / "scripts" / "nsx" / "patches" / "mmcspi-nsx.patch"
    if not patch_file.is_file():
        raise FileNotFoundError(f"missing mmcspi patch file: {patch_file}")

    patch_proc = subprocess.run(
        [
            "patch",
            "-N",
            "-s",
            "-p1",
            "-d",
            str(staged_mmcspi),
            "-i",
            str(patch_file),
        ],
        capture_output=True,
        text=True,
        check=False,
    )
    if patch_proc.returncode != 0:
        raise RuntimeError(
            f"applying mmcspi-nsx.patch failed:\n{patch_proc.stdout}\n{patch_proc.stderr}"
        )

    (stage_dir / "bootrom.hex").write_text("00\n" * 16, encoding="utf-8")
    return staged_mmcspi / "src"


def _load_manifest_sources(pkg_dir: Path) -> tuple[Path, ...]:
    """nsx.toml の [build].sources を順序通りに解決して返す。"""
    data = tomllib.loads((pkg_dir / "nsx.toml").read_text(encoding="utf-8"))
    rels = data.get("build", {}).get("sources", [])
    return tuple(pkg_dir / r for r in rels)


def _pkg_flags(srcs: tuple[Path, ...], pkg: str, ed: str = "") -> tuple[str, ...]:
    """指定ファイル群に対する --file-package（および任意の --file-edition）フラグ列を返す。"""
    out: list[str] = []
    for s in srcs:
        if ed:
            out.extend(("--file-edition", f"{s}={ed}"))
        out.extend(("--file-package", f"{s}={pkg}"))
    return tuple(out)


def _stage_rv32x_sdram_ctrl(rv32x_dir: Path, stage_dir: Path) -> tuple[Path, ...]:
    """SDRAM_Controler が初期化済みなら interface 端子を補完した一時コピーを作成する。"""
    orig_dir = rv32x_dir / "FPGA" / "SDRAM_Controler"
    if not (orig_dir / "SDRAM_CTR.inc").is_file():
        return ()
    dst = stage_dir / "sdram_ctrl"
    dst.mkdir(parents=True, exist_ok=True)
    for item in orig_dir.iterdir():
        if item.is_file() and item.suffix in {".nsl", ".inc"}:
            shutil.copy2(item, dst / item.name)
    ctr_inc = dst / "SDRAM_CTR.inc"
    inc_txt = ctr_inc.read_text(encoding="utf-8")
    patched = re.sub(
        r"declare\s+SDRAM_CTR\s*\{",
        "declare SDRAM_CTR interface {\n\tinput\tm_clock;\n\tinput\tp_reset;",
        inc_txt,
        count=1,
    )
    ctr_inc.write_text(patched, encoding="utf-8")
    return (dst / "ASYNCRX.nsl", dst / "ASYNCTX.nsl", dst / "SDRAM_CTR.nsl")


def _collect_rv32x_edition11_targets(
    repo_root: Path,
    rv32x_dir: Path,
    staged_mmcspi_src: Path,
    stage_dir: Path,
    mod_bound: int,
    bundle_bound: int,
) -> tuple[list[VerifyTarget], list[dict[str, str]]]:
    """Edition 1.1 パッケージ構成の rv32x_dev 検証ターゲット群を構築する。"""
    stdlib_fifo = (repo_root / "stdlib" / "fifo" / "src" / "fifo.nsx",)
    core_srcs = _load_manifest_sources(rv32x_dir / "core")
    integ_srcs = _load_manifest_sources(rv32x_dir / "integration")
    mmcspi_srcs = tuple(sorted(staged_mmcspi_src.glob("*.nsl")))
    sim_top_src = (rv32x_dir / "simulation" / "rv32x_simulation.nsx",)
    bram_srcs = (
        rv32x_dir / "FPGA" / "bram" / "bootrom_bram.nsx",
        rv32x_dir / "FPGA" / "bram" / "mainmem.nsx",
    )
    pll_srcs = (rv32x_dir / "FPGA" / "pll" / "pll.nsx",)

    base_11 = ("--edition", "1.1", "--reset-polarity", "active-low")
    core_flags = (*base_11, "-DSIM", *_pkg_flags(core_srcs, "rv32x_core"))
    soc_srcs = (*mmcspi_srcs, *stdlib_fifo, *core_srcs, *integ_srcs)
    soc_flags = (
        *base_11,
        "-DSIM",
        f"-I{staged_mmcspi_src}",
        *_pkg_flags(mmcspi_srcs, "mmcspi", "1.0"),
        *_pkg_flags(stdlib_fifo, "nsx_std_fifo"),
        *_pkg_flags(core_srcs, "rv32x_core"),
        *_pkg_flags(integ_srcs, "rv32x_integration"),
    )

    tlb_srcs = (rv32x_dir / "core" / "isa.nsx", rv32x_dir / "core" / "tlb.nsx")
    tlb_flags = (*base_11, "-DSIM", *_pkg_flags(tlb_srcs, "rv32x_core"))

    targets: list[VerifyTarget] = [
        VerifyTarget(
            submodule="rv32x",
            label="core:Tlb",
            kind="module",
            sources=tlb_srcs,
            flags=(*tlb_flags, "--top", "Tlb"),
            bound=mod_bound,
            cwd=stage_dir,
        )
    ]
    for mod in (
        "reg32",
        "mul32",
        "div32",
        "munit32",
        "btb",
        "iqueue",
        "ptw",
        "cache",
        "ifetch_unit",
        "load_store_unit",
        "csr32",
        "rv32x5p",
    ):
        targets.append(
            VerifyTarget(
                submodule="rv32x",
                label=f"core:{mod}",
                kind="module",
                sources=core_srcs,
                flags=(*core_flags, "--top", mod),
                bound=mod_bound,
                cwd=stage_dir,
            )
        )
    for mod in ("bootrom", "clint", "plic", "mmio_dev"):
        targets.append(
            VerifyTarget(
                submodule="rv32x",
                label=f"integration:{mod}",
                kind="module",
                sources=soc_srcs,
                flags=(*soc_flags, "--top", mod),
                bound=mod_bound,
                cwd=stage_dir,
            )
        )
    for src in mmcspi_srcs:
        targets.append(
            VerifyTarget(
                submodule="rv32x",
                label=f"integration/mmcspi/src/{src.name}",
                kind="module",
                sources=(src,),
                flags=("--reset-polarity", "active-low", f"-I{staged_mmcspi_src}"),
                bound=mod_bound,
                cwd=stage_dir,
            )
        )

    fpga_bram_top = (
        rv32x_dir / "FPGA" / "debug_display.nsx",
        rv32x_dir / "FPGA" / "top_bram.nsx",
        rv32x_dir / "FPGA" / "top.nsx",
    )
    fpga_common = (
        *base_11,
        f"-I{staged_mmcspi_src}",
        "-DCV",
        "-DDE10_lite",
        "-DCPU_FREQ=40000000",
        "-DPLL_DIV=5",
        "-DPLL_MUL=4",
        *_pkg_flags(mmcspi_srcs, "mmcspi", "1.0"),
        *_pkg_flags(stdlib_fifo, "nsx_std_fifo"),
        *_pkg_flags(core_srcs, "rv32x_core"),
        *_pkg_flags(bram_srcs, "fpga_bram"),
        *_pkg_flags(pll_srcs, "fpga_pll"),
        *_pkg_flags(integ_srcs, "rv32x_integration"),
    )

    bundles: list[tuple[str, tuple[str, ...], tuple[Path, ...]]] = [
        ("bundle:rv32x_core", (*core_flags, "--top", "rv32x_core"), core_srcs),
        (
            "bundle:rv32x_integration",
            (*soc_flags, "--top", "rv32x_integration"),
            soc_srcs,
        ),
        (
            "bundle:rv32x_simulation",
            (
                *soc_flags,
                *_pkg_flags(sim_top_src, "rv32x_simulation"),
                "--target",
                "sim",
                "--top",
                "rv32x_simulation",
            ),
            (*soc_srcs, *sim_top_src),
        ),
        (
            "bundle:fpga_top_bram",
            (
                *fpga_common,
                *_pkg_flags(fpga_bram_top, "rv32x_fpga"),
                "-DBRAM",
                "--top",
                "top",
            ),
            (*mmcspi_srcs, *stdlib_fifo, *core_srcs, *bram_srcs, *pll_srcs, *integ_srcs, *fpga_bram_top),
        ),
    ]

    skipped = [
        {
            "submodule": "rv32x",
            "file": "FPGA/sim/topsd_sim.nsx",
            "reason": "upstream scratch testbench includes non-existent mmcspi_slave.h",
        }
    ]
    sdram_srcs = _stage_rv32x_sdram_ctrl(rv32x_dir, stage_dir)
    if sdram_srcs:
        fpga_sdram_top = (
            rv32x_dir / "FPGA" / "debug_display.nsx",
            rv32x_dir / "FPGA" / "top_sdram.nsx",
            rv32x_dir / "FPGA" / "top.nsx",
        )
        bundles.append(
            (
                "bundle:fpga_top_sdram",
                (
                    *fpga_common,
                    f"-I{stage_dir / 'sdram_ctrl'}",
                    *_pkg_flags(sdram_srcs, "sdram_ctrl", "1.0"),
                    *_pkg_flags(fpga_sdram_top, "rv32x_fpga"),
                    "-DSDRAM",
                    "--top",
                    "top",
                ),
                (
                    *mmcspi_srcs,
                    *sdram_srcs,
                    *stdlib_fifo,
                    *core_srcs,
                    *bram_srcs,
                    *pll_srcs,
                    *integ_srcs,
                    *fpga_sdram_top,
                ),
            )
        )

    for label, bflags, bsrcs in bundles:
        targets.append(
            VerifyTarget(
                submodule="rv32x",
                label=label,
                kind="bundle",
                sources=bsrcs,
                flags=bflags,
                bound=bundle_bound,
                cwd=stage_dir,
            )
        )
    return targets, skipped


def collect_rv32x_targets(
    repo_root: Path,
    stage_dir: Path,
    mod_bound: int,
    bundle_bound: int,
    allow_missing: bool,
) -> tuple[list[VerifyTarget], list[dict[str, str]]]:
    rv32x_dir = repo_root / "third_party" / "rv32x_dev"
    mmcspi_src_orig = rv32x_dir / "integration" / "mmcspi" / "src"
    if not (rv32x_dir / "core").is_dir() or not mmcspi_src_orig.is_dir():
        if allow_missing:
            print(
                f"[rv32x] skipping uninitialized submodule at {rv32x_dir}",
                flush=True,
            )
            return [], []
        raise FileNotFoundError(
            f"third_party/rv32x_dev (or nested integration/mmcspi) not initialized at {rv32x_dir}"
        )

    staged_mmcspi_src = stage_rv32x_workspace(rv32x_dir, stage_dir)
    if (rv32x_dir / "core" / "nsx.toml").is_file():
        return _collect_rv32x_edition11_targets(
            repo_root,
            rv32x_dir,
            staged_mmcspi_src,
            stage_dir,
            mod_bound,
            bundle_bound,
        )
    common_flags = (
        "--compat",
        "nsl",
        "--reset-polarity",
        "active-low",
        f"-I{rv32x_dir / 'core'}",
        f"-I{rv32x_dir / 'integration'}",
        f"-I{staged_mmcspi_src}",
    )
    sim_flags = (*common_flags, "-DSIM")
    fpga_base_flags = (
        *common_flags,
        f"-I{rv32x_dir / 'FPGA'}",
        f"-I{rv32x_dir / 'FPGA' / 'bram'}",
        f"-I{rv32x_dir / 'FPGA' / 'pll'}",
        f"-I{rv32x_dir / 'FPGA' / 'SDRAM_Controler'}",
        f"-I{rv32x_dir / 'FPGA' / 'SDRAM_Controler' / 'simulation'}",
        "-DCV",
        "-DDE10_lite",
        "-DCPU_FREQ=40000000",
        "-DPLL_DIV=5",
        "-DPLL_MUL=4",
    )

    core_srcs = sorted((rv32x_dir / "core").glob("*.nsx"))
    integ_srcs = sorted((rv32x_dir / "integration").glob("*.nsx"))
    mmcspi_srcs = sorted(staged_mmcspi_src.glob("*.nsl"))
    sim_top_src = rv32x_dir / "simulation" / "rv32x_simulation.nsx"

    skipped = [
        {
            "submodule": "rv32x",
            "file": "FPGA/sim/topsd_sim.nsx",
            "reason": "upstream scratch testbench includes non-existent mmcspi_slave.h",
        }
    ]

    fpga_top_srcs = sorted((rv32x_dir / "FPGA").glob("*.nsx"))
    fpga_bram_srcs = sorted((rv32x_dir / "FPGA" / "bram").glob("*.nsx"))
    fpga_pll_src = rv32x_dir / "FPGA" / "pll" / "pll.nsx"
    sdram_initialized = (
        rv32x_dir / "FPGA" / "SDRAM_Controler" / "SDRAM_CTR.inc"
    ).is_file()
    if sdram_initialized:
        fpga_sdram_srcs = sorted(
            (rv32x_dir / "FPGA" / "SDRAM_Controler").glob("*.nsl")
        )
        fpga_sdram_sim_src = (
            rv32x_dir
            / "FPGA"
            / "SDRAM_Controler"
            / "simulation"
            / "SDRAM_SIM.nsl"
        )
        fpga_sdram_extra = (
            (*fpga_sdram_srcs, fpga_sdram_sim_src)
            if fpga_sdram_sim_src.is_file()
            else tuple(fpga_sdram_srcs)
        )
    else:
        print(
            f"[SKIP] rv32x/FPGA/top_sdram.nsx and rv32x/FPGA/SDRAM_Controler/* "
            f"(nested submodule FPGA/SDRAM_Controler not initialized at "
            f"{rv32x_dir / 'FPGA' / 'SDRAM_Controler'})",
            flush=True,
        )
        fpga_top_srcs = [p for p in fpga_top_srcs if p.name != "top_sdram.nsx"]
        fpga_sdram_extra = ()
        skipped.extend(
            [
                {
                    "submodule": "rv32x",
                    "file": "FPGA/top_sdram.nsx",
                    "reason": "nested submodule FPGA/SDRAM_Controler is not initialized",
                },
                {
                    "submodule": "rv32x",
                    "file": "FPGA/SDRAM_Controler/*",
                    "reason": "nested submodule FPGA/SDRAM_Controler is not initialized",
                },
            ]
        )

    targets: list[VerifyTarget] = []
    for src in (*core_srcs, *integ_srcs):
        targets.append(
            VerifyTarget(
                submodule="rv32x",
                label=src.relative_to(rv32x_dir).as_posix(),
                kind="module",
                sources=(src,),
                flags=sim_flags,
                bound=mod_bound,
                cwd=stage_dir,
            )
        )
    targets.append(
        VerifyTarget(
            submodule="rv32x",
            label=sim_top_src.relative_to(rv32x_dir).as_posix(),
            kind="module",
            sources=(sim_top_src,),
            flags=(*sim_flags, "--top", "rv32x_simulation"),
            bound=mod_bound,
            cwd=stage_dir,
        )
    )
    for src in mmcspi_srcs:
        targets.append(
            VerifyTarget(
                submodule="rv32x",
                label=f"integration/mmcspi/src/{src.name}",
                kind="module",
                sources=(src,),
                flags=sim_flags,
                bound=mod_bound,
                cwd=stage_dir,
            )
        )

    fpga_indiv = (
        *fpga_top_srcs,
        *fpga_bram_srcs,
        fpga_pll_src,
        *fpga_sdram_extra,
    )
    for src in fpga_indiv:
        ram_macro = "-DSDRAM" if src.name == "top_sdram.nsx" else "-DBRAM"
        targets.append(
            VerifyTarget(
                submodule="rv32x",
                label=src.relative_to(rv32x_dir).as_posix(),
                kind="module",
                sources=(src,),
                flags=(*fpga_base_flags, ram_macro),
                bound=mod_bound,
                cwd=stage_dir,
            )
        )

    bundle_specs: tuple[tuple[str, tuple[str, ...], tuple[Path, ...]], ...] = (
        (
            "bundle:rv32x_core",
            (*sim_flags, "--top", "rv32x_core"),
            tuple(core_srcs),
        ),
        (
            "bundle:rv32x_integration",
            (*sim_flags, "--top", "rv32x_integration"),
            (*core_srcs, *integ_srcs, *mmcspi_srcs),
        ),
        (
            "bundle:rv32x_simulation",
            (*sim_flags, "--top", "rv32x_simulation"),
            (*core_srcs, *integ_srcs, sim_top_src, *mmcspi_srcs),
        ),
        (
            "bundle:fpga_top_bram",
            (*fpga_base_flags, "-DBRAM", "--top", "top"),
            (
                *core_srcs,
                *integ_srcs,
                *mmcspi_srcs,
                fpga_pll_src,
                rv32x_dir / "FPGA" / "top_bram.nsx",
                rv32x_dir / "FPGA" / "top.nsx",
            ),
        ),
    )
    for label, bflags, bsrcs in bundle_specs:
        targets.append(
            VerifyTarget(
                submodule="rv32x",
                label=label,
                kind="bundle",
                sources=bsrcs,
                flags=bflags,
                bound=bundle_bound,
                cwd=stage_dir,
            )
        )

    return targets, skipped


def terminate_process_tree(proc: subprocess.Popen[str]) -> None:
    if os.name != "nt":
        try:
            os.killpg(proc.pid, signal.SIGKILL)
            return
        except ProcessLookupError:
            return
    proc.kill()


def extract_frontend_error(diag_path: Path) -> tuple[bool, str]:
    if not diag_path.is_file():
        return False, ""
    try:
        payload = json.loads(diag_path.read_text(encoding="utf-8"))
    except ValueError as exc:
        return True, f"malformed diagnostics JSON: {exc}"
    if not isinstance(payload, list):
        return True, "diagnostics JSON root is not a list"

    fe_errors: list[str] = []
    for entry in payload:
        if not isinstance(entry, dict):
            continue
        code = str(entry.get("code", ""))
        sev = str(entry.get("severity", "")).lower()
        if FRONTEND_ERR_RE.match(code) or (
            sev == "error" and not code.startswith("V6")
        ):
            fe_errors.append(f"{code}: {entry.get('reason', entry.get('message', ''))}")
    if fe_errors:
        return True, "; ".join(fe_errors[:3])
    return False, ""


def run_single_invocation(
    exe: Path,
    target: VerifyTarget,
    prove: bool,
    timeout_sec: float,
    scratch_dir: Path,
    slot_id: int,
) -> ModeOutcome:
    mode_name = "prove" if prove else "bmc"
    vjson_path = scratch_dir / f"verify_{slot_id}_{mode_name}.json"
    djson_path = scratch_dir / f"diag_{slot_id}_{mode_name}.json"

    cmd: list[str] = [
        str(exe),
        *target.flags,
        "--verify",
        *(["--prove"] if prove else []),
        "--bound",
        str(target.bound),
        "--verify-json",
        str(vjson_path),
        "--diagnostics-json",
        str(djson_path),
        *[str(s) for s in target.sources],
    ]

    t0 = time.monotonic()
    proc = subprocess.Popen(
        cmd,
        cwd=str(target.cwd),
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        start_new_session=(os.name != "nt"),
    )
    try:
        stdout_text, stderr_text = proc.communicate(timeout=timeout_sec)
    except subprocess.TimeoutExpired:
        terminate_process_tree(proc)
        proc.communicate()
        return ModeOutcome(
            submodule=target.submodule,
            label=target.label,
            kind=target.kind,
            mode=mode_name,
            bound=target.bound,
            status="TIMEOUT",
            ci_ok=True,
            elapsed_sec=round(time.monotonic() - t0, 3),
        )

    elapsed = round(time.monotonic() - t0, 3)
    rc = proc.returncode
    combined_tail = (stderr_text.strip() or stdout_text.strip())[-400:]

    if rc < 0:
        return ModeOutcome(
            submodule=target.submodule,
            label=target.label,
            kind=target.kind,
            mode=mode_name,
            bound=target.bound,
            status="CRASH",
            ci_ok=False,
            elapsed_sec=elapsed,
            returncode=rc,
            error_detail=f"killed by signal {-rc}: {combined_tail}",
        )

    if rc == 2:
        return ModeOutcome(
            submodule=target.submodule,
            label=target.label,
            kind=target.kind,
            mode=mode_name,
            bound=target.bound,
            status="CLI_ERROR",
            ci_ok=False,
            elapsed_sec=elapsed,
            returncode=rc,
            error_detail=f"CLI error (exit 2): {combined_tail}",
        )

    has_fe_err, fe_msg = extract_frontend_error(djson_path)
    if has_fe_err:
        err_status = (
            "MALFORMED_JSON" if fe_msg.startswith("malformed") else "COMPILE_ERROR"
        )
        return ModeOutcome(
            submodule=target.submodule,
            label=target.label,
            kind=target.kind,
            mode=mode_name,
            bound=target.bound,
            status=err_status,
            ci_ok=False,
            elapsed_sec=elapsed,
            returncode=rc,
            error_detail=fe_msg,
        )

    if not vjson_path.is_file():
        return ModeOutcome(
            submodule=target.submodule,
            label=target.label,
            kind=target.kind,
            mode=mode_name,
            bound=target.bound,
            status="COMPILE_ERROR",
            ci_ok=False,
            elapsed_sec=elapsed,
            returncode=rc,
            error_detail=f"missing --verify-json output (exit {rc}): {combined_tail}",
        )

    try:
        report = json.loads(vjson_path.read_text(encoding="utf-8"))
    except ValueError as exc:
        return ModeOutcome(
            submodule=target.submodule,
            label=target.label,
            kind=target.kind,
            mode=mode_name,
            bound=target.bound,
            status="MALFORMED_JSON",
            ci_ok=False,
            elapsed_sec=elapsed,
            returncode=rc,
            error_detail=f"malformed --verify-json: {exc}",
        )

    if not isinstance(report, dict) or report.get("schema_version") != "1.0":
        return ModeOutcome(
            submodule=target.submodule,
            label=target.label,
            kind=target.kind,
            mode=mode_name,
            bound=target.bound,
            status="MALFORMED_JSON",
            ci_ok=False,
            elapsed_sec=elapsed,
            returncode=rc,
            error_detail="unexpected schema_version in --verify-json",
        )

    overall = str(report.get("overall_status", ""))
    props = report.get("properties")
    if overall == "COMPILE_ERROR":
        return ModeOutcome(
            submodule=target.submodule,
            label=target.label,
            kind=target.kind,
            mode=mode_name,
            bound=target.bound,
            status="COMPILE_ERROR",
            ci_ok=False,
            elapsed_sec=elapsed,
            returncode=rc,
            error_detail=combined_tail or "overall_status == COMPILE_ERROR",
        )
    if overall not in VALID_FORMAL_STATUSES or not isinstance(props, list):
        return ModeOutcome(
            submodule=target.submodule,
            label=target.label,
            kind=target.kind,
            mode=mode_name,
            bound=target.bound,
            status="MALFORMED_JSON",
            ci_ok=False,
            elapsed_sec=elapsed,
            returncode=rc,
            error_detail=f"invalid overall_status={overall!r} or properties field",
        )

    if rc not in (0, 1):
        return ModeOutcome(
            submodule=target.submodule,
            label=target.label,
            kind=target.kind,
            mode=mode_name,
            bound=target.bound,
            status="CLI_ERROR",
            ci_ok=False,
            elapsed_sec=elapsed,
            returncode=rc,
            error_detail=f"unexpected return code {rc}: {combined_tail}",
        )

    sat_counts = dict.fromkeys(SAFETY_CODES, 0)
    for item in props:
        if isinstance(item, dict) and item.get("status") == "SAT":
            code = str(item.get("code", ""))
            if code in sat_counts:
                sat_counts[code] += 1

    return ModeOutcome(
        submodule=target.submodule,
        label=target.label,
        kind=target.kind,
        mode=mode_name,
        bound=target.bound,
        status=overall,
        ci_ok=True,
        module_name=str(report.get("module", "")),
        num_properties=len(props),
        sat_by_code=sat_counts,
        elapsed_sec=elapsed,
        returncode=rc,
    )


def aggregate_outcomes(outcomes: list[ModeOutcome]) -> dict[str, object]:
    status_counts = dict.fromkeys(ALL_OUTCOME_COLS, 0)
    tool_failures = 0
    total_props = 0
    sat_totals = dict.fromkeys(SAFETY_CODES, 0)
    cpu_sec = 0.0

    for out in outcomes:
        cpu_sec += out.elapsed_sec
        total_props += out.num_properties
        if out.status in status_counts:
            status_counts[out.status] += 1
        if not out.ci_ok:
            tool_failures += 1
        for code in SAFETY_CODES:
            sat_totals[code] += out.sat_by_code.get(code, 0)

    return {
        "invocations": len(outcomes),
        "status_counts": status_counts,
        "tool_failures": tool_failures,
        "properties_checked": total_props,
        "sat_by_code": sat_totals,
        "cpu_time_sec": round(cpu_sec, 2),
    }


def format_sat_codes(sat_by_code: dict[str, int]) -> str:
    parts = [f"{c}:{n}" for c, n in sat_by_code.items() if n > 0]
    return ", ".join(parts) if parts else "-"


def iter_submodule_mode_rows(
    targets: list[VerifyTarget],
    outcomes: list[ModeOutcome],
) -> list[tuple[str, str, dict[str, object], dict[str, int], dict[str, int]]]:
    rows: list[
        tuple[str, str, dict[str, object], dict[str, int], dict[str, int]]
    ] = []
    for sub in dict.fromkeys(t.submodule for t in targets):
        for mode in ("bmc", "prove"):
            agg = aggregate_outcomes(
                [o for o in outcomes if o.submodule == sub and o.mode == mode]
            )
            sc = agg["status_counts"]
            sat = agg["sat_by_code"]
            assert isinstance(sc, dict) and isinstance(sat, dict)
            rows.append((sub, mode, agg, sc, sat))
    return rows


def render_markdown_report(
    targets: list[VerifyTarget],
    outcomes: list[ModeOutcome],
    wall_elapsed: float,
    exe: Path,
) -> str:
    by_key = {(o.submodule, o.label, o.mode): o for o in outcomes}

    lines: list[str] = [
        "## Third-Party Formal Verification Summary (`--verify` & `--prove`)",
        "",
        f"- **Binary**: `{exe.name}`",
        f"- **Targets**: `{len(targets)}` (`{len(outcomes)}` total BMC + $k$-induction runs)",
        f"- **Wall Time**: `{wall_elapsed:.2f}s`",
        "",
        "| Submodule | Mode | Runs | PROVED | SAFE | VIOLATED | INCONCLUSIVE | TIMEOUT | Tool Errors | Properties | V6001 | V6002 | V6003 | V6004 | V6005 |",
        "| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |",
    ]

    for sub, mode, agg, sc, sat in iter_submodule_mode_rows(targets, outcomes):
        mode_label = (
            "BMC (`--verify`)" if mode == "bmc" else "k-induction (`--prove`)"
        )
        lines.append(
            f"| `{sub}` | {mode_label} | {agg['invocations']} | "
            f"{sc['PROVED']} | {sc['SAFE']} | {sc['VIOLATED']} | "
            f"{sc['INCONCLUSIVE']} | {sc['TIMEOUT']} | {agg['tool_failures']} | "
            f"{agg['properties_checked']} | {sat['V6001']} | {sat['V6002']} | "
            f"{sat['V6003']} | {sat['V6004']} | {sat['V6005']} |"
        )

    lines.extend(
        [
            "",
            "<details>",
            "<summary>Per-Target BMC & k-Induction Results</summary>",
            "",
            "| Submodule | Target | Kind | Module | Bound | Props | BMC | `--prove` | SAT Codes | Time (s) |",
            "| --- | --- | --- | --- | ---: | ---: | --- | --- | --- | ---: |",
        ]
    )

    for tgt in targets:
        bmc = by_key[(tgt.submodule, tgt.label, "bmc")]
        prv = by_key[(tgt.submodule, tgt.label, "prove")]
        mod_name = bmc.module_name or prv.module_name or "-"
        props = max(bmc.num_properties, prv.num_properties)
        merged_sat = {
            c: max(bmc.sat_by_code.get(c, 0), prv.sat_by_code.get(c, 0))
            for c in SAFETY_CODES
        }
        tot_t = bmc.elapsed_sec + prv.elapsed_sec
        lines.append(
            f"| `{tgt.submodule}` | `{tgt.label}` | {tgt.kind} | `{mod_name}` | "
            f"{tgt.bound} | {props} | `{bmc.status}` | `{prv.status}` | "
            f"{format_sat_codes(merged_sat)} | {tot_t:.2f} |"
        )

    lines.extend(["", "</details>", ""])
    return "\n".join(lines)


def print_console_summary(
    targets: list[VerifyTarget],
    outcomes: list[ModeOutcome],
    wall_elapsed: float,
) -> None:
    print("\n=== Third-Party Formal Verification Summary ===", flush=True)
    header = (
        f"{'Submodule':<10} {'Mode':<7} {'Runs':>4} {'PROVED':>7} {'SAFE':>6} "
        f"{'VIOLATED':>9} {'INCONCL':>8} {'TIMEOUT':>8} {'ERR':>4} "
        f"{'Props':>8}  {'SAT (V6001..V6005)'}"
    )
    print(header, flush=True)
    print("-" * len(header), flush=True)
    for sub, mode, agg, sc, sat in iter_submodule_mode_rows(targets, outcomes):
        print(
            f"{sub:<10} {mode:<7} {agg['invocations']:>4} "
            f"{sc['PROVED']:>7} {sc['SAFE']:>6} {sc['VIOLATED']:>9} "
            f"{sc['INCONCLUSIVE']:>8} {sc['TIMEOUT']:>8} "
            f"{agg['tool_failures']:>4} {agg['properties_checked']:>8}  "
            f"{format_sat_codes(sat)}",
            flush=True,
        )
    overall = aggregate_outcomes(outcomes)
    print(
        f"\nTotal runs: {overall['invocations']} | "
        f"Properties checked: {overall['properties_checked']} | "
        f"Tool failures: {overall['tool_failures']} | "
        f"Wall elapsed: {wall_elapsed:.2f}s",
        flush=True,
    )


def build_cli_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--exe",
        type=Path,
        default=None,
        help="Path to nsx-frontend-standalone or nsxc binary",
    )
    parser.add_argument(
        "--repo-root",
        type=Path,
        default=Path(__file__).resolve().parent.parent,
        help="Repository root containing third_party/ submodules",
    )
    parser.add_argument(
        "--only",
        choices=("all", "turbov", "rv32x"),
        default="all",
        help="Submodule subset to verify (default: all)",
    )
    parser.add_argument(
        "--bound",
        type=int,
        default=2,
        help="Unroll bound K for individual module runs (default: 2)",
    )
    parser.add_argument(
        "--bundle-bound",
        type=int,
        default=1,
        help="Unroll bound K for full multi-file top-level bundles (default: 1)",
    )
    parser.add_argument(
        "--timeout",
        type=float,
        default=20.0,
        help="Per-invocation solver timeout in seconds (default: 20.0)",
    )
    parser.add_argument(
        "-j",
        "--jobs",
        type=int,
        default=os.cpu_count() or 4,
        help="Number of parallel worker threads",
    )
    parser.add_argument(
        "--summary-json",
        type=Path,
        default=None,
        help="Optional path to write structured JSON summary report",
    )
    parser.add_argument(
        "--summary-md",
        type=Path,
        default=None,
        help="Optional path to write Markdown summary table",
    )
    parser.add_argument(
        "--allow-missing-submodules",
        action="store_true",
        help="Skip uninitialized submodules cleanly instead of failing",
    )
    return parser


def main() -> int:
    args = build_cli_parser().parse_args()
    repo_root = args.repo_root.resolve()
    try:
        exe = resolve_verifier_exe(args.exe, repo_root)
    except FileNotFoundError as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 2

    t_wall0 = time.monotonic()
    with tempfile.TemporaryDirectory(prefix="nsx-tp-verify-") as tmp_root_str:
        tmp_root = Path(tmp_root_str)
        rv32x_stage = tmp_root / "rv32x_stage"
        scratch_dir = tmp_root / "reports"
        rv32x_stage.mkdir(parents=True, exist_ok=True)
        scratch_dir.mkdir(parents=True, exist_ok=True)

        targets: list[VerifyTarget] = []
        skipped: list[dict[str, str]] = []
        try:
            if args.only in ("all", "turbov"):
                tv_targets, tv_skip = collect_turbov_targets(
                    repo_root,
                    args.bound,
                    args.bundle_bound,
                    args.allow_missing_submodules,
                )
                targets.extend(tv_targets)
                skipped.extend(tv_skip)
            if args.only in ("all", "rv32x"):
                rv_targets, rv_skip = collect_rv32x_targets(
                    repo_root,
                    rv32x_stage,
                    args.bound,
                    args.bundle_bound,
                    args.allow_missing_submodules,
                )
                targets.extend(rv_targets)
                skipped.extend(rv_skip)
        except (FileNotFoundError, RuntimeError) as exc:
            print(f"error: {exc}", file=sys.stderr)
            return 1

        work_items: list[tuple[int, VerifyTarget, bool]] = []
        for idx, tgt in enumerate(targets):
            work_items.append((idx * 2, tgt, False))
            work_items.append((idx * 2 + 1, tgt, True))

        # Submit heavy multi-file bundles first so their 20s budget overlaps
        # with fast individual module runs instead of extending the tail.
        scheduled_items = sorted(
            work_items,
            key=lambda item: (0 if item[1].kind == "bundle" else 1, item[0]),
        )

        print(
            f"[verify_third_party] exe={exe} only={args.only} "
            f"targets={len(targets)} runs={len(work_items)} "
            f"bound={args.bound} bundle_bound={args.bundle_bound} "
            f"timeout={args.timeout}s jobs={max(1, args.jobs)}",
            flush=True,
        )

        outcomes_by_slot: dict[int, ModeOutcome] = {}
        with ThreadPoolExecutor(max_workers=max(1, args.jobs)) as pool:
            fut_to_slot = {
                pool.submit(
                    run_single_invocation,
                    exe,
                    tgt,
                    prove_flag,
                    args.timeout,
                    scratch_dir,
                    slot,
                ): slot
                for slot, tgt, prove_flag in scheduled_items
            }
            for fut in as_completed(fut_to_slot):
                slot = fut_to_slot[fut]
                out = fut.result()
                outcomes_by_slot[slot] = out
                badge = "OK" if out.ci_ok else "FAIL"
                extra = (
                    f" ({out.error_detail})"
                    if not out.ci_ok and out.error_detail
                    else ""
                )
                print(
                    f"  [{badge}] {out.submodule}/{out.label} [{out.mode}] -> "
                    f"{out.status} (props={out.num_properties}, {out.elapsed_sec:.2f}s){extra}",
                    file=sys.stderr if not out.ci_ok else sys.stdout,
                    flush=True,
                )

    ordered_outcomes = [outcomes_by_slot[i] for i in sorted(outcomes_by_slot)]
    wall_elapsed = round(time.monotonic() - t_wall0, 2)
    print_console_summary(targets, ordered_outcomes, wall_elapsed)

    failures = [o for o in ordered_outcomes if not o.ci_ok]
    submodules_present = list(dict.fromkeys(t.submodule for t in targets))

    if args.summary_json is not None:
        per_sub = {
            sub: {
                "bmc": aggregate_outcomes(
                    [
                        o
                        for o in ordered_outcomes
                        if o.submodule == sub and o.mode == "bmc"
                    ]
                ),
                "prove": aggregate_outcomes(
                    [
                        o
                        for o in ordered_outcomes
                        if o.submodule == sub and o.mode == "prove"
                    ]
                ),
            }
            for sub in submodules_present
        }
        json_doc = {
            "exe": str(exe),
            "only": args.only,
            "bound": args.bound,
            "bundle_bound": args.bundle_bound,
            "timeout_sec": args.timeout,
            "wall_elapsed_sec": wall_elapsed,
            "ci_passed": len(failures) == 0,
            "overall": aggregate_outcomes(ordered_outcomes),
            "submodules": per_sub,
            "skipped": skipped,
            "results": [
                {
                    "submodule": o.submodule,
                    "target": o.label,
                    "kind": o.kind,
                    "mode": o.mode,
                    "bound": o.bound,
                    "module": o.module_name,
                    "status": o.status,
                    "ci_ok": o.ci_ok,
                    "properties": o.num_properties,
                    "sat_by_code": o.sat_by_code,
                    "elapsed_sec": o.elapsed_sec,
                    "returncode": o.returncode,
                    "error_detail": o.error_detail,
                }
                for o in ordered_outcomes
            ],
        }
        args.summary_json.parent.mkdir(parents=True, exist_ok=True)
        args.summary_json.write_text(
            json.dumps(json_doc, indent=2) + "\n", encoding="utf-8"
        )

    if args.summary_md is not None:
        md_text = render_markdown_report(
            targets, ordered_outcomes, wall_elapsed, exe
        )
        args.summary_md.parent.mkdir(parents=True, exist_ok=True)
        args.summary_md.write_text(md_text, encoding="utf-8")

    if failures:
        print(
            f"[FAIL] {len(failures)} tool/compile regression(s) detected.",
            file=sys.stderr,
        )
        return 1

    print("[PASS] All formal verification runs completed without tool errors.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
