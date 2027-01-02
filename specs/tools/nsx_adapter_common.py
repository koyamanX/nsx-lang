#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Shared workspace, nsxc execution, and JSON reply helpers for compliance adapters."""
from collections.abc import Callable
import json
from pathlib import Path
import subprocess
import sys
import tempfile
from typing import NamedTuple

REPO_ROOT = Path(__file__).resolve().parents[2]
NSXC_BIN = REPO_ROOT / "build" / "nsxc"


class NsxcResult(NamedTuple):
    ok: bool
    core_path: Path
    diag_codes: list[str]
    details: list[dict]
    target_mode: str


class AdapterSession(NamedTuple):
    req: dict
    observe: set[str]
    env: dict[str, str]
    tmp_dir: Path
    nsxc_res: NsxcResult


def read_adapter_request() -> dict | None:
    """Read a single JSON-line request from stdin."""
    raw = sys.stdin.readline()
    if not raw:
        return None
    return json.loads(raw)


def check_required_binaries(extra_binaries: tuple[tuple[str, Path], ...]) -> bool:
    """Verify NSXC_BIN and adapter-specific binaries exist."""
    for label, path in (("nsxc", NSXC_BIN), *extra_binaries):
        if not path.exists():
            sys.stderr.write(f"Missing {label} binary: {path}\n")
            return False
    return True


def write_request_workspace(req: dict, tmp_dir: Path) -> Path | None:
    """Materialize primary and auxiliary NSX sources into tmp_dir, rejecting path traversal."""
    src_name = req.get("source_name") or "input.nsx"
    src_path = tmp_dir / src_name
    src_path.write_text(req["source"], encoding="utf-8")
    for rel_name, content in req.get("files", {}).items():
        if Path(rel_name).name != rel_name:
            sys.stderr.write(f"Invalid auxiliary file path: {rel_name!r}\n")
            return None
        (tmp_dir / rel_name).write_text(content, encoding="utf-8")
    return src_path


def collect_file_package_flags(req: dict, tmp_dir: Path, src_path: Path) -> list[str]:
    """Build --file-package CLI flags when EXTRA-SOURCE files encode pkg-<pkg>-<stem>.nsx."""
    # EXTRA-SOURCE のファイル名規則 pkg-<pkg_name>-<stem>.nsx からパッケージ境界を復元する
    pkg_pairs: list[tuple[Path, str]] = []
    saw_pkg_extra = False
    for rel in req.get("extra_sources", []):
        name = Path(rel).name
        if name.startswith("pkg-"):
            parts = name.split("-", 2)
            if len(parts) == 3 and parts[1]:
                saw_pkg_extra = True
                pkg_pairs.append((tmp_dir / rel, parts[1]))
                continue
        pkg_pairs.append((tmp_dir / rel, "main_pkg"))
    if not saw_pkg_extra:
        return []
    flags: list[str] = ["--file-package", f"{src_path}=main_pkg"]
    for aux_path, pkg_name in pkg_pairs:
        flags.extend(["--file-package", f"{aux_path}={pkg_name}"])
    return flags


def run_nsxc(
    req: dict,
    tmp_dir: Path,
    src_path: Path,
    env: dict[str, str],
    extra_flags: list[str],
) -> NsxcResult:
    """Invoke nsxc on the prepared workspace and collect structured diagnostics."""
    core_path = tmp_dir / "out.core.json"
    diag_path = tmp_dir / "out.diag.json"

    cfg = req.get("config", {})
    reset_pol = "active-low" if req.get("reset") == "negative" else "active-high"
    reset_mode = cfg.get("reset_mode", "async")
    target_mode = cfg.get("target", "sim")
    clock_name = cfg.get("clock_name", "m_clock")
    reset_name = cfg.get("reset_name", "p_reset")

    cmd = [
        str(NSXC_BIN),
        *extra_flags,
        "--reset-polarity",
        reset_pol,
        "--reset-mode",
        reset_mode,
        "--target",
        target_mode,
        "--clock-name",
        clock_name,
        "--reset-name",
        reset_name,
        "--diagnostics-json",
        str(diag_path),
        "--emit-core-ir",
        str(core_path),
    ]
    if req.get("top"):
        cmd.extend(["--top", req["top"]])
    if cfg.get("edition"):
        cmd.extend(["--edition", str(cfg["edition"])])
    if cfg.get("clock_edge"):
        cmd.extend(["--clock-edge", cfg["clock_edge"]])
    if req.get("source_dir"):
        cmd.extend(["-I", req["source_dir"]])
    cmd.extend(collect_file_package_flags(req, tmp_dir, src_path))
    cmd.append(str(src_path))
    for extra_src in req.get("extra_sources", []):
        cmd.append(str(tmp_dir / extra_src))

    cproc = subprocess.run(cmd, capture_output=True, text=True, env=env)
    diags = []
    if diag_path.exists():
        diags = json.loads(diag_path.read_text(encoding="utf-8"))
    diag_codes = [d["code"] for d in diags]
    details = [
        {
            "file": d["file"],
            "line": d["line"],
            "column": d["column"],
            "reason": d["reason"],
            "stage": d["stage"],
            "code": d["code"],
        }
        for d in diags
    ]
    return NsxcResult(
        ok=(cproc.returncode == 0),
        core_path=core_path,
        diag_codes=diag_codes,
        details=details,
        target_mode=target_mode,
    )


def write_adapter_reply(
    status: str,
    observe: set[str],
    nsxc_res: NsxcResult,
    samples: list | None = None,
    ports: dict | None = None,
    events: list | None = None,
) -> int:
    """Emit the check.py JSON-line response to stdout and return exit code 0."""
    reply: dict = {
        "status": status,
        "diagnostics": nsxc_res.diag_codes,
        "samples": [] if samples is None else samples,
    }
    if "details" in observe:
        reply["details"] = nsxc_res.details
    if "ports" in observe:
        reply["ports"] = {} if ports is None else ports
    if "events" in observe:
        reply["events"] = [] if events is None else events
    sys.stdout.write(json.dumps(reply, ensure_ascii=False) + "\n")
    return 0


def run_adapter_main(
    *,
    tmp_prefix: str,
    extra_binaries: tuple[tuple[str, Path], ...],
    env: dict[str, str],
    extra_flags_fn: Callable[[Path], list[str]],
    on_accept: Callable[[AdapterSession], tuple[list, dict, list] | None],
) -> int:
    """Execute the common adapter lifecycle and delegate post-compile verification."""
    req = read_adapter_request()
    if req is None:
        return 1
    observe = set(req.get("observe", []))
    if not check_required_binaries(extra_binaries):
        return 1

    with tempfile.TemporaryDirectory(prefix=tmp_prefix) as tmp:
        tmp_dir = Path(tmp)
        src_path = write_request_workspace(req, tmp_dir)
        if src_path is None:
            return 1

        nsxc_res = run_nsxc(req, tmp_dir, src_path, env, extra_flags_fn(tmp_dir))
        if not nsxc_res.ok:
            return write_adapter_reply("reject", observe, nsxc_res)

        session = AdapterSession(
            req=req,
            observe=observe,
            env=env,
            tmp_dir=tmp_dir,
            nsxc_res=nsxc_res,
        )
        accepted = on_accept(session)
        if accepted is None:
            return 1
        samples, ports, events = accepted
        return write_adapter_reply(
            "accept", observe, nsxc_res, samples=samples, ports=ports, events=events
        )
