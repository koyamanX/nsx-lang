#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""SystemVerilog + Lean 4 Translation Validation compliance adapter for check.py."""
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

REPO_ROOT = Path(__file__).resolve().parents[2]
NSXC_BIN = REPO_ROOT / "build" / "nsxc"
NSX_TV_BIN = REPO_ROOT / "specs" / "lean" / ".lake" / "build" / "bin" / "nsx-tv"
LEAN_DIR = REPO_ROOT / "specs" / "lean"
CIRCT_BIN_DIR = REPO_ROOT / ".tools" / "circt" / "firtool-1.164.0" / "bin"
ELAN_BIN_DIR = Path.home() / ".elan" / "bin"
TV_CACHE_DIR = REPO_ROOT / "build" / "tv-cache"


def build_env():
    env = os.environ.copy()
    extra = [str(CIRCT_BIN_DIR), str(ELAN_BIN_DIR)]
    env["PATH"] = ":".join(extra + [env.get("PATH", "")])
    return env


def count_muls(e: dict) -> int:
    c = 1 if e.get("op") == "mul" else 0
    if "arg" in e:
        c += count_muls(e["arg"])
    for a in e.get("args", []):
        c += count_muls(a)
    for k in ("cond", "true_val", "false_val"):
        if k in e:
            c += count_muls(e[k])
    if "addr" in e:
        c += count_muls(e["addr"])
    return c


def expr_is_2state_provable(e: dict) -> bool:
    op = e.get("op")
    if op == "const":
        return not e.get("has_z", False) and not e.get("has_x", False)
    if op in ("mem_read", "resolve"):
        return False
    if op == "mul" and e.get("width", 0) > 16:
        return False
    if "arg" in e and not expr_is_2state_provable(e["arg"]):
        return False
    for a in e.get("args", []):
        if not expr_is_2state_provable(a):
            return False
    for k in ("cond", "true_val", "false_val"):
        if k in e and not expr_is_2state_provable(e[k]):
            return False
    return True


def can_prove_2state_bv(core: dict) -> bool:
    if core.get("memories") or core.get("inouts") or core.get("has_external_instances"):
        return False
    if any(p.get("dir") == "inout" for p in core.get("ports", [])):
        return False
    cfg = core.get("config", {})
    cfg_clk = cfg.get("clock_name", "m_clock")
    cfg_rst = cfg.get("reset_name", "p_reset")
    for r in core.get("registers", []):
        if r.get("clock_signal", cfg_clk) != cfg_clk:
            return False
        if r.get("reset_signal", cfg_rst) != cfg_rst:
            return False
        if not r.get("has_reset", True):
            return False
        if r.get("init_has_z") or len(r.get("writes", [])) != 1:
            return False
        for wr in r.get("writes", []):
            if count_muls(wr["guard"]) > 1 or count_muls(wr["value"]) > 1:
                return False
            if not expr_is_2state_provable(wr["guard"]) or not expr_is_2state_provable(wr["value"]):
                return False
    for section in ("wires", "outputs"):
        for item in core.get(section, []):
            for dr in item.get("drives", []):
                if count_muls(dr["guard"]) > 1 or count_muls(dr["value"]) > 1:
                    return False
                if not expr_is_2state_provable(dr["guard"]) or not expr_is_2state_provable(dr["value"]):
                    return False
    return True


def run_prove_cached(core_path: Path, sv_path: Path, trace_path: Path, tmp_dir: Path, env: dict):
    TV_CACHE_DIR.mkdir(parents=True, exist_ok=True)
    h = hashlib.sha256()
    tv_stat = NSX_TV_BIN.stat()
    h.update(f"nsx-tv:{tv_stat.st_size}:{tv_stat.st_mtime_ns}".encode("utf-8"))
    tmp_marker = str(tmp_dir).encode("utf-8")
    for p in (core_path, sv_path, trace_path):
        h.update(p.read_bytes().replace(tmp_marker, b"<TMP>"))
    digest = h.hexdigest()
    ok_marker = TV_CACHE_DIR / f"{digest}.ok"
    if ok_marker.exists():
        return

    lean_out = tmp_dir / f"TV_{digest[:16]}.lean"
    proc = subprocess.run(
        [
            str(NSX_TV_BIN),
            "--prove",
            str(core_path),
            str(sv_path),
            str(trace_path),
            "--out-lean",
            str(lean_out),
            "--lean-dir",
            str(LEAN_DIR),
        ],
        capture_output=True,
        text=True,
        env=env,
    )
    if proc.returncode != 0:
        raise RuntimeError(
            f"nsx-tv --prove failed:\n{proc.stdout}\n{proc.stderr}".strip()
        )
    tmp_marker_path = TV_CACHE_DIR / f"{digest}.{os.getpid()}.tmp"
    tmp_marker_path.write_text(proc.stdout.strip() + "\n", encoding="utf-8")
    os.replace(tmp_marker_path, ok_marker)


def main() -> int:
    raw = sys.stdin.readline()
    if not raw:
        return 1
    req = json.loads(raw)
    observe = set(req.get("observe", []))
    env = build_env()

    if not NSXC_BIN.exists():
        sys.stderr.write(f"Missing nsxc binary: {NSXC_BIN}\n")
        return 1
    if not NSX_TV_BIN.exists():
        sys.stderr.write(f"Missing nsx-tv binary: {NSX_TV_BIN}\n")
        return 1

    with tempfile.TemporaryDirectory(prefix="nsx_sv_") as tmp:
        tmp_dir = Path(tmp)
        src_name = req.get("source_name") or "input.nsx"
        src_path = tmp_dir / src_name
        src_path.write_text(req["source"], encoding="utf-8")
        for rel_name, content in req.get("files", {}).items():
            if Path(rel_name).name != rel_name:
                sys.stderr.write(f"Invalid auxiliary file path: {rel_name!r}\n")
                return 1
            (tmp_dir / rel_name).write_text(content, encoding="utf-8")

        sv_path = tmp_dir / "out.sv"
        core_path = tmp_dir / "out.core.json"
        trace_path = tmp_dir / "out.trace.json"
        diag_path = tmp_dir / "out.diag.json"
        req_path = tmp_dir / "req.json"
        req_path.write_text(json.dumps(req, ensure_ascii=False), encoding="utf-8")

        cfg = req.get("config", {})
        reset_pol = "active-low" if req.get("reset") == "negative" else "active-high"
        reset_mode = cfg.get("reset_mode", "async")
        target_mode = cfg.get("target", "sim")
        clock_name = cfg.get("clock_name", "m_clock")
        reset_name = cfg.get("reset_name", "p_reset")

        cmd = [
            str(NSXC_BIN),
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
            "--emit-trace",
            str(trace_path),
            "--output",
            str(sv_path),
        ]
        if req.get("top"):
            cmd.extend(["--top", req["top"]])
        if cfg.get("clock_edge"):
            cmd.extend(["--clock-edge", cfg["clock_edge"]])
        if req.get("source_dir"):
            cmd.extend(["-I", req["source_dir"]])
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

        if cproc.returncode != 0:
            reply = {"status": "reject", "diagnostics": diag_codes, "samples": []}
            if "details" in observe:
                reply["details"] = details
            if "ports" in observe:
                reply["ports"] = {}
            if "events" in observe:
                reply["events"] = []
            sys.stdout.write(json.dumps(reply, ensure_ascii=False) + "\n")
            return 0

        # Parse-check generated SystemVerilog using circt-verilog (slang frontend)
        circt_vlog = CIRCT_BIN_DIR / "circt-verilog"
        vproc = subprocess.run(
            [str(circt_vlog), "--parse-only", str(sv_path)],
            capture_output=True,
            text=True,
            env=env,
        )
        if vproc.returncode != 0:
            sys.stderr.write(f"circt-verilog --parse-only failed:\n{vproc.stderr}\n")
            return 1

        if target_mode == "synth":
            sv_text = sv_path.read_text(encoding="utf-8")
            m_sys = re.search(
                r"\$(?:display|write|monitor|finish|stop|warning|error|fatal)\b",
                sv_text,
            )
            if m_sys:
                sys.stderr.write(
                    f"synth output unexpectedly contains simulation task '{m_sys.group(0)}'\n"
                )
                return 1

        # Prove universal 1-cycle equivalence in Lean 4 (via bv_decide, zero sorryAx)
        if core_path.exists() and trace_path.exists():
            core_data = json.loads(core_path.read_text(encoding="utf-8"))
            if can_prove_2state_bv(core_data):
                run_prove_cached(core_path, sv_path, trace_path, tmp_dir, env)

        # Simulate actions directly on parsed generated SV
        samples = []
        ports = {}
        events = []
        if core_path.exists():
            sproc = subprocess.run(
                [str(NSX_TV_BIN), "--sim", str(sv_path), str(core_path), str(req_path)],
                capture_output=True,
                text=True,
                env=env,
            )
            if sproc.returncode != 0:
                sys.stderr.write(f"nsx-tv --sim failed:\n{sproc.stderr}\n")
                return 1
            sim_res = json.loads(sproc.stdout)
            samples = sim_res["samples"]
            ports = sim_res["ports"]
            events = sim_res.get("events", [])

        reply = {"status": "accept", "diagnostics": diag_codes, "samples": samples}
        if "details" in observe:
            reply["details"] = details
        if "ports" in observe:
            reply["ports"] = ports
        if "events" in observe:
            reply["events"] = events
        sys.stdout.write(json.dumps(reply, ensure_ascii=False) + "\n")
        return 0


if __name__ == "__main__":
    sys.exit(main())
