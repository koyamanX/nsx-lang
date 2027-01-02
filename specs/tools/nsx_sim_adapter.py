#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""CoreIR 4-state simulator (NSXSim) compliance adapter for check.py."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

from nsx_adapter_common import (
    NSXC_BIN,
    NsxcResult,
    REPO_ROOT,
    collect_file_package_flags,
    read_adapter_request,
    write_adapter_reply,
    write_request_workspace,
)

_EXE_SUFFIX = ".exe" if os.name == "nt" else ""
STANDALONE_BIN = REPO_ROOT / "build" / f"nsx-frontend-standalone{_EXE_SUFFIX}"


def resolve_sim_driver_binary() -> Path | None:
    """Locate the fastest available NSXSim driver executable."""
    override = os.environ.get("NSX_SIM_ADAPTER_BIN", "").strip()
    if override:
        cand = Path(override)
        if cand.is_file():
            return cand.resolve()
        sys.stderr.write(f"Missing NSX_SIM_ADAPTER_BIN executable: {cand}\n")
        return None
    for cand in (STANDALONE_BIN, NSXC_BIN):
        if cand.is_file():
            return cand.resolve()
    sys.stderr.write(
        f"Missing NSXSim binary (checked {STANDALONE_BIN} and {NSXC_BIN})\n"
    )
    return None


def render_stimulus_script(actions: list[dict]) -> str:
    """Translate check.py action records into an NSXSim stimulus script."""
    lines: list[str] = []
    for item in actions:
        kind = item["op"]
        if kind == "drive":
            assignments = " ".join(
                f"{sig}={val}" for sig, val in item["signals"].items()
            )
            lines.append(f"drive {assignments}")
        elif kind == "reset":
            lines.append("reset_on" if item["active"] else "reset_off")
        elif kind == "tick":
            lines.append("tick 1")
        elif kind == "sample":
            targets = " ".join(item["signals"])
            lines.append(f"sample {targets}")
    return "\n".join(lines) + "\n"


def convert_sample_record(rec: dict[str, dict]) -> dict[str, int | str]:
    """Convert one NSXSim scripted_samples map into check.py sample values."""
    out: dict[str, int | str] = {}
    for sig, meta in rec.items():
        bits = meta["bin"]
        if set(bits) <= {"0", "1"}:
            out[sig] = int(bits, 2)
        elif set(bits) == {"z"}:
            out[sig] = "z"
        else:
            out[sig] = "x"
    return out


def convert_sim_events(raw_events: list[dict], cfg: dict) -> list[dict]:
    """Convert NSXSim report events into check.py event observations."""
    with_time = ("clock_period_ns" in cfg) or ("first_edge_ns" in cfg)
    clk_period = int(cfg.get("clock_period_ns", 10))
    first_edge = int(cfg.get("first_edge_ns", 5))

    result: list[dict] = []
    dedup_flags: set[tuple[int, str]] = set()
    for item in raw_events:
        tick = int(item["cycle"])
        raw_kind = item["kind"]
        if raw_kind == "warning":
            emitted = [("hazard", "")]
        elif raw_kind == "error":
            emitted = [("hazard", ""), ("error-stop", "")]
        else:
            emitted = [(raw_kind, item["text"])]

        for ev_kind, ev_text in emitted:
            if ev_kind in ("hazard", "error-stop"):
                tag = (tick, ev_kind)
                if tag in dedup_flags:
                    continue
                dedup_flags.add(tag)
            entry: dict = {"tick": tick, "kind": ev_kind, "text": ev_text}
            if with_time:
                entry["time_ns"] = (
                    0 if tick == 0 else first_edge + (tick - 1) * clk_period
                )
            result.append(entry)
    return result


def build_driver_command(
    driver_bin: Path,
    req: dict,
    observe: set[str],
    tmp_dir: Path,
    src_path: Path,
    diag_path: Path,
    core_path: Path,
    sim_rep_path: Path,
) -> list[str]:
    """Assemble CLI arguments for a single compile-and-simulate invocation."""
    cfg = req.get("config", {})
    polarity = "active-low" if req.get("reset") == "negative" else "active-high"
    argv = [
        str(driver_bin),
        "--reset-polarity",
        polarity,
        "--reset-mode",
        cfg.get("reset_mode", "async"),
        "--target",
        cfg.get("target", "sim"),
        "--clock-name",
        cfg.get("clock_name", "m_clock"),
        "--reset-name",
        cfg.get("reset_name", "p_reset"),
        "--diagnostics-json",
        str(diag_path),
    ]
    if "ports" in observe:
        argv.extend(["--emit-core-ir", str(core_path)])
    if req.get("top"):
        argv.extend(["--top", str(req["top"])])
    if cfg.get("edition"):
        argv.extend(["--edition", str(cfg["edition"])])
    if cfg.get("clock_edge"):
        argv.extend(["--clock-edge", str(cfg["clock_edge"])])
    if req.get("source_dir"):
        argv.extend(["-I", str(req["source_dir"])])

    actions = req.get("actions", [])
    if actions:
        stim_file = tmp_dir / "actions.stim"
        stim_file.write_text(render_stimulus_script(actions), encoding="utf-8")
        argv.extend(
            ["--sim", "--sim-stim", str(stim_file), "--sim-json", str(sim_rep_path)]
        )
    else:
        argv.append("--check")

    argv.extend(collect_file_package_flags(req, tmp_dir, src_path))
    argv.append(str(src_path))
    for aux in req.get("extra_sources", []):
        argv.append(str(tmp_dir / aux))
    return argv


def parse_diagnostics(diag_path: Path, core_path: Path, target_mode: str, ok: bool) -> NsxcResult:
    """Load diagnostics JSON written by the frontend driver into NsxcResult."""
    raw_diags = (
        json.loads(diag_path.read_text(encoding="utf-8"))
        if diag_path.is_file()
        else []
    )
    codes = [d["code"] for d in raw_diags]
    details = [
        {
            "file": d["file"],
            "line": d["line"],
            "column": d["column"],
            "reason": d["reason"],
            "stage": d["stage"],
            "code": d["code"],
        }
        for d in raw_diags
    ]
    return NsxcResult(
        ok=ok,
        core_path=core_path,
        diag_codes=codes,
        details=details,
        target_mode=target_mode,
    )


def main() -> int:
    req = read_adapter_request()
    if req is None:
        return 1
    driver_bin = resolve_sim_driver_binary()
    if driver_bin is None:
        return 1

    observe = set(req.get("observe", []))
    cfg = req.get("config", {})
    actions = req.get("actions", [])
    target_mode = cfg.get("target", "sim")

    with tempfile.TemporaryDirectory(prefix="nsx_sim_") as td:
        tmp_dir = Path(td)
        src_path = write_request_workspace(req, tmp_dir)
        if src_path is None:
            return 1

        diag_path = tmp_dir / "out.diag.json"
        core_path = tmp_dir / "out.core.json"
        sim_rep_path = tmp_dir / "out.sim.json"
        cmd = build_driver_command(
            driver_bin,
            req,
            observe,
            tmp_dir,
            src_path,
            diag_path,
            core_path,
            sim_rep_path,
        )
        proc = subprocess.run(cmd, cwd=tmp_dir, capture_output=True, text=True)

        if proc.returncode < 0 or proc.returncode >= 128:
            sys.stderr.write(
                proc.stderr
                or f"NSXSim driver terminated by signal (exit {proc.returncode})\n"
            )
            return 1

        if diag_path.is_file():
            try:
                raw_diags = json.loads(diag_path.read_text(encoding="utf-8"))
            except json.JSONDecodeError as exc:
                sys.stderr.write(
                    f"Invalid diagnostics JSON from NSXSim driver: {exc}\n"
                )
                return 1
        else:
            raw_diags = []

        has_err_diag = any(d.get("severity") == "error" for d in raw_diags)
        if has_err_diag:
            nsxc_res = parse_diagnostics(diag_path, core_path, target_mode, False)
            return write_adapter_reply("reject", observe, nsxc_res)

        accepted = (
            (proc.returncode == 0 or sim_rep_path.is_file())
            if actions
            else (proc.returncode == 0)
        )
        if not accepted:
            sys.stderr.write(
                proc.stderr
                or f"NSXSim driver failed without error diagnostics (exit {proc.returncode})\n"
            )
            return 1

        nsxc_res = parse_diagnostics(diag_path, core_path, target_mode, True)

        ports: dict = {}
        if "ports" in observe and core_path.is_file():
            core_obj = json.loads(core_path.read_text(encoding="utf-8"))
            ports = {p["name"]: [p["dir"], p["width"]] for p in core_obj["ports"]}

        samples: list = []
        events: list = []
        if actions:
            if not sim_rep_path.is_file():
                sys.stderr.write("NSXSim did not produce simulation report JSON\n")
                return 1
            rep = json.loads(sim_rep_path.read_text(encoding="utf-8"))
            samples = [convert_sample_record(s) for s in rep["scripted_samples"]]
            if "events" in observe:
                events = convert_sim_events(rep.get("events", []), cfg)

        return write_adapter_reply(
            "accept",
            observe,
            nsxc_res,
            samples=samples,
            ports=ports,
            events=events,
        )


if __name__ == "__main__":
    sys.exit(main())
