#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""SystemVerilog + Lean 4 Translation Validation compliance adapter for check.py."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys

from nsx_adapter_common import AdapterSession, REPO_ROOT, run_adapter_main

NSX_TV_BIN = REPO_ROOT / "specs" / "lean" / ".lake" / "build" / "bin" / "nsx-tv"
LEAN_DIR = REPO_ROOT / "specs" / "lean"
_DEFAULT_CIRCT_DIR = REPO_ROOT / ".tools" / "circt" / "firtool-1.164.0"
CIRCT_BIN_DIR = Path(os.environ.get("CIRCT_SDK_DIR", str(_DEFAULT_CIRCT_DIR))) / "bin"
ELAN_BIN_DIR = Path(os.environ.get("ELAN_HOME", str(Path.home() / ".elan"))) / "bin"
TV_CACHE_DIR = REPO_ROOT / "build" / "tv-cache"


def build_env():
    env = os.environ.copy()
    extra = [str(p) for p in (CIRCT_BIN_DIR, ELAN_BIN_DIR) if p.is_dir()]
    if extra:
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


def guarded_pair_is_2state_provable(entry: dict) -> bool:
    guard = entry["guard"]
    val = entry["value"]
    if count_muls(guard) > 1 or count_muls(val) > 1:
        return False
    return expr_is_2state_provable(guard) and expr_is_2state_provable(val)


def reg_is_2state_provable(reg: dict, cfg_clk: str, cfg_rst: str) -> bool:
    if reg.get("clock_signal", cfg_clk) != cfg_clk:
        return False
    if reg.get("reset_signal", cfg_rst) != cfg_rst or not reg.get("has_reset", True):
        return False
    writes = reg.get("writes", [])
    if reg.get("init_has_z") or len(writes) != 1:
        return False
    return all(guarded_pair_is_2state_provable(wr) for wr in writes)


def can_prove_2state_bv(core: dict) -> bool:
    if core.get("memories") or core.get("inouts") or core.get("has_external_instances"):
        return False
    if any(p.get("dir") == "inout" for p in core.get("ports", [])):
        return False
    cfg = core.get("config", {})
    cfg_clk = cfg.get("clock_name", "m_clock")
    cfg_rst = cfg.get("reset_name", "p_reset")
    if not all(reg_is_2state_provable(r, cfg_clk, cfg_rst) for r in core.get("registers", [])):
        return False
    for section in ("wires", "outputs"):
        for item in core.get(section, []):
            if not all(guarded_pair_is_2state_provable(dr) for dr in item.get("drives", [])):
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


def can_prove_o0_2state_bv(core: dict, sv_text: str, trace_data: dict) -> bool:
    if not can_prove_2state_bv(core):
        return False
    if "typedef struct" in sv_text or "typedef enum" in sv_text:
        return False
    mod_count = len(re.findall(r"(?m)^\s*module\s+", sv_text))
    if mod_count != 1:
        return False
    trace_regs = {
        el.get("name"): el
        for el in trace_data.get("sv_elements", [])
        if el.get("kind") == "reg"
    }
    for r in core.get("registers", []):
        rname = r.get("name", "")
        if rname.startswith("__nsx_ctl_") or "__m__" in rname:
            return False
        tel = trace_regs.get(rname)
        if not tel or not tel.get("present_in_sv") or tel.get("always_sv_line", 0) == 0:
            return False
    return True


def should_run_prove(opt_level: str, core_path: Path, sv_path: Path, trace_path: Path) -> bool:
    if not (core_path.exists() and trace_path.exists()):
        return False
    core_data = json.loads(core_path.read_text(encoding="utf-8"))
    if opt_level != "O0":
        return can_prove_2state_bv(core_data)
    sv_text = sv_path.read_text(encoding="utf-8")
    trace_data = json.loads(trace_path.read_text(encoding="utf-8"))
    return can_prove_o0_2state_bv(core_data, sv_text, trace_data)


def evaluate_sv_with_opt(session: AdapterSession, opt_level: str) -> tuple[list, dict, list] | None:
    tmp_dir = session.tmp_dir
    env = session.env
    sv_path = tmp_dir / "out.sv"
    trace_path = tmp_dir / "out.trace.json"
    core_path = session.nsxc_res.core_path
    req_path = tmp_dir / "req.json"
    req_path.write_text(
        json.dumps(session.req, ensure_ascii=False), encoding="utf-8"
    )

    # Parse-check generated SystemVerilog using circt-verilog (slang frontend)
    circt_vlog = shutil.which("circt-verilog", path=env.get("PATH")) or str(
        CIRCT_BIN_DIR / "circt-verilog"
    )
    vproc = subprocess.run(
        [circt_vlog, "--parse-only", str(sv_path)],
        capture_output=True,
        text=True,
        env=env,
    )
    if vproc.returncode != 0:
        sys.stderr.write(f"circt-verilog --parse-only failed:\n{vproc.stderr}\n")
        return None

    if session.nsxc_res.target_mode == "synth":
        sv_text = sv_path.read_text(encoding="utf-8")
        m_sys = re.search(
            r"\$(?:display|write|monitor|finish|stop|warning|error|fatal)\b",
            sv_text,
        )
        if m_sys:
            sys.stderr.write(
                f"synth output unexpectedly contains simulation task '{m_sys.group(0)}'\n"
            )
            return None

    # Prove universal 1-cycle equivalence in Lean 4 (via bv_decide, zero sorryAx)
    if should_run_prove(opt_level, core_path, sv_path, trace_path):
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
            return None
        sim_res = json.loads(sproc.stdout)
        samples = sim_res["samples"]
        ports = sim_res["ports"]
        events = sim_res.get("events", [])
    return samples, ports, events


def parse_adapter_opt_level(argv: list[str]) -> str:
    env_default = os.environ.get("NSX_SV_ADAPTER_OPT", "O2").strip().lstrip("-").upper()
    if env_default not in ("O0", "O1", "O2"):
        raise ValueError(f"Invalid NSX_SV_ADAPTER_OPT={env_default!r} (expected O0, O1, or O2)")
    ap = argparse.ArgumentParser(description="NSX SystemVerilog compliance adapter")
    ap.add_argument(
        "--opt-level",
        default=env_default,
        help="Compiler optimization level (O0, O1, or O2; default: O2 or $NSX_SV_ADAPTER_OPT)",
    )
    ns = ap.parse_args(argv)
    opt = ns.opt_level.strip().lstrip("-").upper()
    if opt not in ("O0", "O1", "O2"):
        ap.error(f"invalid --opt-level {ns.opt_level!r} (expected O0, O1, or O2)")
    return opt


def main() -> int:
    opt_level = parse_adapter_opt_level(sys.argv[1:])
    return run_adapter_main(
        tmp_prefix=f"nsx_sv_{opt_level.lower()}_",
        extra_binaries=(("nsx-tv", NSX_TV_BIN),),
        env=build_env(),
        extra_flags_fn=lambda tmp_dir: [
            f"-{opt_level}",
            "--emit-trace",
            str(tmp_dir / "out.trace.json"),
            "--output",
            str(tmp_dir / "out.sv"),
        ],
        on_accept=lambda session: evaluate_sv_with_opt(session, opt_level),
    )


if __name__ == "__main__":
    sys.exit(main())
