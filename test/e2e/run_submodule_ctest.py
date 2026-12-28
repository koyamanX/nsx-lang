#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""CTest harness for turboV and rv32x_dev submodule regression suites (#43, #121)."""
from __future__ import annotations

import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys

SKIP_EXIT_CODE = 77
REPO_ROOT = Path(__file__).resolve().parents[2]


def is_truthy_flag(val: str | None) -> bool:
    if val is None:
        return False
    return val.strip().lower() in ("1", "on", "true", "yes")


def has_riscv_host_toolchain(env_path: str) -> bool:
    if shutil.which("verilator", path=env_path) is None:
        return False
    for candidate in ("riscv64-unknown-elf-gcc", "riscv32-unknown-elf-gcc"):
        if shutil.which(candidate, path=env_path) is not None:
            return True
    if Path("/tmp/bin/riscv32-unknown-elf-gcc").is_file():
        return True
    tools_root = os.environ.get("NSX_HOST_TOOLS_ROOT", "")
    if tools_root and (Path(tools_root) / "usr" / "bin" / "riscv64-unknown-elf-gcc").is_file():
        return True
    return False


def parse_args() -> argparse.Namespace:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--submodule", choices=("turbov", "rv32x"), required=True)
    ap.add_argument("--opt-level", choices=("O0", "O1", "O2"), required=True)
    ap.add_argument("--nsxc", type=Path, required=True)
    ap.add_argument("--work-dir", type=Path, required=True)
    ap.add_argument("--firtool", default=None)
    ap.add_argument("--cmake-enabled", default="OFF")
    return ap.parse_args()


def main() -> int:
    args = parse_args()
    if sys.platform != "linux":
        print(f"[submodule-ctest] SKIP: unsupported platform '{sys.platform}'")
        return SKIP_EXIT_CODE

    env_override = os.environ.get("NSX_ENABLE_SUBMODULE_CTEST")
    enabled = (
        is_truthy_flag(env_override)
        if env_override is not None
        else is_truthy_flag(args.cmake_enabled)
    )
    if not enabled:
        print(
            "[submodule-ctest] SKIP: NSX_ENABLE_SUBMODULE_CTEST is OFF "
            "(enable via -DNSX_ENABLE_SUBMODULE_CTEST=ON or NSX_ENABLE_SUBMODULE_CTEST=1)"
        )
        return SKIP_EXIT_CODE

    bash_bin = shutil.which("bash")
    env_path = os.environ.get("PATH", "")
    if bash_bin is None or not has_riscv_host_toolchain(env_path):
        print("[submodule-ctest] SKIP: bash, verilator, or RISC-V cross-compiler unavailable")
        return SKIP_EXIT_CODE

    submod_rel = "third_party/turboV/CMakeLists.txt" if args.submodule == "turbov" else "third_party/rv32x_dev/simulation/Makefile"
    if not (REPO_ROOT / submod_rel).is_file():
        print(f"[submodule-ctest] SKIP: submodule checkout not initialized ({submod_rel})")
        return SKIP_EXIT_CODE

    nsxc_bin = args.nsxc.resolve()
    if not nsxc_bin.is_file():
        print(f"[submodule-ctest] ERROR: nsxc binary not found: {nsxc_bin}", file=sys.stderr)
        return 1

    proc_env = {**os.environ, "NSXC": str(nsxc_bin)}
    if args.firtool and Path(args.firtool).is_file():
        ft_resolved = Path(args.firtool).resolve()
        proc_env["NSX_FIRTOOL"] = str(ft_resolved)
        proc_env["PATH"] = f"{ft_resolved.parent}{os.pathsep}{proc_env.get('PATH', '')}"

    jobs = os.environ.get("NSX_SUBMODULE_JOBS", "3")
    cmd = [
        bash_bin,
        str(REPO_ROOT / "scripts" / "test_submodules.sh"),
        "--skip-nsxc-build",
        "--only",
        args.submodule,
        "--opt-level",
        args.opt_level,
        "--work-dir",
        str(args.work_dir.resolve()),
        "--jobs",
        str(jobs),
    ]
    res = subprocess.run(cmd, cwd=REPO_ROOT, env=proc_env)
    return res.returncode


if __name__ == "__main__":
    sys.exit(main())
