#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Verify 100% bit-exact CoreIR JSON and diagnostics parity across compliance cases."""
from __future__ import annotations

import argparse
from collections import Counter
import concurrent.futures
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

REPO_ROOT = Path(__file__).resolve().parents[2]
SPECS_TOOLS = REPO_ROOT / "specs" / "tools"
if str(SPECS_TOOLS) not in sys.path:
    sys.path.insert(0, str(SPECS_TOOLS))

from check import Case, discover, read_case  # noqa: E402
from nsx_adapter_common import (  # noqa: E402
    collect_file_package_flags,
    write_request_workspace,
)


def build_frontend_cmd(
    binary: Path,
    req: dict,
    src_path: Path,
    tmp_dir: Path,
    tag: str,
) -> tuple[list[str], Path, Path]:
    cfg = req.get("config", {})
    core_out = tmp_dir / f"{tag}.core.json"
    diag_out = tmp_dir / f"{tag}.diag.json"
    pol = "active-low" if req.get("reset") == "negative" else "active-high"
    cmd = [
        str(binary),
        "--check",
        "--reset-polarity",
        pol,
        "--reset-mode",
        cfg.get("reset_mode", "async"),
        "--target",
        cfg.get("target", "sim"),
        "--clock-name",
        cfg.get("clock_name", "m_clock"),
        "--reset-name",
        cfg.get("reset_name", "p_reset"),
        "--diagnostics-json",
        str(diag_out),
        "--emit-core-ir",
        str(core_out),
    ]
    for opt_flag, opt_val in (
        ("--top", req.get("top")),
        ("--clock-edge", cfg.get("clock_edge")),
        ("--edition", cfg.get("edition")),
        ("-I", req.get("source_dir")),
    ):
        if opt_val:
            cmd += [opt_flag, str(opt_val)]
    # 複数パッケージ適合試験でも standalone と nsxc の双方に同一の --file-package を渡す
    cmd += collect_file_package_flags(req, tmp_dir, src_path)
    extra_paths = [str(tmp_dir / rel) for rel in req.get("extra_sources", [])]
    return [*cmd, str(src_path), *extra_paths], core_out, diag_out


def invoke_binary(
    binary: Path,
    req: dict,
    src_path: Path,
    tmp_dir: Path,
    tag: str,
) -> tuple[int, str, list[dict], str]:
    cmd, core_out, diag_out = build_frontend_cmd(binary, req, src_path, tmp_dir, tag)
    proc = subprocess.run(cmd, capture_output=True, text=True)
    core_raw = core_out.read_text(encoding="utf-8") if core_out.exists() else ""
    diags = json.loads(diag_out.read_text(encoding="utf-8")) if diag_out.exists() else []
    return proc.returncode, core_raw, diags, proc.stderr


def check_case_expectations(case: Case, ok: bool, diags: list[dict]) -> str | None:
    expected_accept = case.metadata["EXPECT"] == "accept"
    if ok != expected_accept:
        return (
            f"{case.path}: expected {case.metadata['EXPECT']}, "
            f"standalone returned {'accept' if ok else 'reject'}"
        )
    codes = [d["code"] for d in diags]
    if not case.diagnostic_mode:
        return None
    if case.diagnostic_mode == "DIAG-SET":
        matched = Counter(codes) == Counter(case.diagnostics)
    elif case.diagnostic_mode == "DIAG-SUBSET":
        matched = bool(codes) and not (Counter(codes) - Counter(case.diagnostics))
    else:
        matched = codes == case.diagnostics
    if not matched:
        return (
            f"{case.path}: expected diagnostics {case.diagnostics!r} "
            f"({case.diagnostic_mode}), got {codes!r}"
        )
    return None


def check_single_case(
    case_path: Path,
    standalone_bin: Path,
    nsxc_bin: Path | None,
) -> str | None:
    case = read_case(case_path)
    req = case.request()
    with tempfile.TemporaryDirectory(prefix="nsx_parity_") as tmp:
        tmp_dir = Path(tmp)
        src_path = write_request_workspace(req, tmp_dir)
        if src_path is None:
            return f"{case_path}: failed materializing temporary workspace"

        st_rc, st_core, st_diags, st_err = invoke_binary(
            standalone_bin, req, src_path, tmp_dir, "standalone"
        )
        if st_rc < 0 or st_rc not in (0, 1):
            return (
                f"{case_path}: standalone terminated abnormally with exit code {st_rc}\n"
                f"stderr: {st_err.strip()}"
            )
        st_ok = st_rc == 0
        exp_err = check_case_expectations(case, st_ok, st_diags)
        if exp_err is not None:
            return f"{exp_err}\nstderr: {st_err.strip()}"

        if st_ok and st_core:
            parsed = json.loads(st_core)
            if parsed.get("schema_version") != "1.0":
                return f"{case_path}: invalid CoreIR schema_version"

        if nsxc_bin is None:
            return None

        ref_rc, ref_core, ref_diags, ref_err = invoke_binary(
            nsxc_bin, req, src_path, tmp_dir, "nsxc"
        )
        if ref_rc < 0 or ref_rc not in (0, 1):
            return (
                f"{case_path}: nsxc terminated abnormally with exit code {ref_rc}\n"
                f"stderr: {ref_err.strip()}"
            )
        ref_ok = ref_rc == 0
        if st_ok != ref_ok:
            return (
                f"{case_path}: status mismatch (nsxc={ref_ok}, standalone={st_ok})"
            )
        if st_diags != ref_diags:
            return (
                f"{case_path}: diagnostics JSON mismatch:\n"
                f"  nsxc      : {ref_diags}\n"
                f"  standalone: {st_diags}"
            )
        if st_core != ref_core:
            return (
                f"{case_path}: CoreIR JSON mismatch "
                f"(nsxc len={len(ref_core)}, standalone len={len(st_core)})"
            )
    return None


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument(
        "paths",
        type=Path,
        nargs="+",
        help="Compliance case directories or .nsx files",
    )
    ap.add_argument(
        "--standalone",
        type=Path,
        required=True,
        help="Path to standalone frontend binary (APIntCompat)",
    )
    ap.add_argument(
        "--nsxc",
        type=Path,
        default=None,
        help="Optional path to reference nsxc binary (llvm::APInt) for bit-exact parity check",
    )
    ap.add_argument(
        "-j",
        "--jobs",
        type=int,
        default=max(1, os.cpu_count() or 4),
        help="Parallel worker count",
    )
    args = ap.parse_args()

    standalone_bin = args.standalone.resolve()
    if not standalone_bin.is_file():
        print(f"Missing standalone binary: {standalone_bin}", file=sys.stderr)
        return 1
    nsxc_bin = args.nsxc.resolve() if args.nsxc is not None else None
    if nsxc_bin is not None and not nsxc_bin.is_file():
        print(f"Missing reference nsxc binary: {nsxc_bin}", file=sys.stderr)
        return 1

    cases = list(discover(args.paths))
    failures: list[str] = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=max(1, args.jobs)) as pool:
        futs = [
            pool.submit(check_single_case, p, standalone_bin, nsxc_bin)
            for p in cases
        ]
        for fut in futs:
            err = fut.result()
            if err is not None:
                failures.append(err)

    for err in failures:
        print(err, file=sys.stderr)

    mode = "bit-exact nsxc parity" if nsxc_bin is not None else "standalone compliance"
    print(
        f"Verified {len(cases)} compliance case(s) ({mode}): "
        f"{len(cases) - len(failures)} passed, {len(failures)} failed"
    )
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
