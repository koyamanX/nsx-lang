#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Quint Golden Model compliance adapter for check.py."""
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

REPO_ROOT = Path(__file__).resolve().parents[2]
NSXC_BIN = REPO_ROOT / "build" / "nsxc"
QUINT_BIN = REPO_ROOT / ".tools" / "quint" / "node_modules" / ".bin" / "quint"
QUINT_TMP_DIR = REPO_ROOT / "build" / "quint-tmp"


def build_env():
    env = os.environ.copy()
    extra = [
        str(REPO_ROOT / ".tools" / "quint" / "node_modules" / ".bin"),
        str(REPO_ROOT / ".tools" / "jre" / "bin"),
    ]
    env["PATH"] = ":".join(extra + [env.get("PATH", "")])
    if (REPO_ROOT / ".tools" / "jre").exists():
        env["JAVA_HOME"] = str(REPO_ROOT / ".tools" / "jre")
    return env


def q_ident(name: str) -> str:
    return f"s_{name}"


def all_bit_quint_vec(width: int, bit_tag: str) -> str:
    return "[" + ", ".join([bit_tag] * width) + "]"


def int_to_quint_vec(width: int, v_int: int) -> str:
    return "[" + ", ".join("B1" if ((v_int >> i) & 1) else "B0" for i in range(width)) + "]"


def hex_to_quint_vec(
    width: int, hex_val: str, z_hex: str, has_z: bool, x_hex: str = "0", has_x: bool = False
) -> str:
    v_int = int(hex_val, 16) if hex_val else 0
    z_int = int(z_hex, 16) if (has_z and z_hex) else 0
    x_int = int(x_hex, 16) if (has_x and x_hex) else 0
    bits = []
    for i in range(width):
        if (x_int >> i) & 1:
            bits.append("BX")
        elif (z_int >> i) & 1:
            bits.append("BZ")
        elif (v_int >> i) & 1:
            bits.append("B1")
        else:
            bits.append("B0")
    return "[" + ", ".join(bits) + "]"


def emit_quint_expr(
    e: dict, st_var: str = "st", wire_var_set: set = None, mem_dims: dict = None
) -> str:
    op = e["op"]
    w = e["width"]
    if op == "const":
        return hex_to_quint_vec(
            w,
            e["hex_val"],
            e.get("z_mask_hex", "0"),
            e.get("has_z", False),
            e.get("x_mask_hex", "0"),
            e.get("has_x", False),
        )
    if op == "input":
        return f"{st_var}.{q_ident(e['name'])}"
    if op == "reg":
        return f"{st_var}.{q_ident(e['name'])}"
    if op == "wire":
        if wire_var_set is not None and e["name"] not in wire_var_set:
            return f"{st_var}.{q_ident(e['name'])}"
        return q_ident(e["name"])
    if op == "mem_read":
        addr = emit_quint_expr(e["addr"], st_var, wire_var_set, mem_dims)
        d, mw = (mem_dims or {})[e["name"]]
        rd = f"readMemAsync({st_var}.{q_ident(e['name'])}, {d}, {mw}, {addr})"
        return rd if w == mw else f"resizeUnsigned4({rd}, {w})"
    if op == "resize":
        if not e.get("signed") and e["arg"]["width"] == w:
            return emit_quint_expr(e["arg"], st_var, wire_var_set, mem_dims)
        arg = emit_quint_expr(e["arg"], st_var, wire_var_set, mem_dims)
        return f"resizeSigned4({arg}, {w})" if e.get("signed") else f"resizeUnsigned4({arg}, {w})"
    if op == "slice":
        arg = emit_quint_expr(e["arg"], st_var, wire_var_set, mem_dims)
        return f"slice4({arg}, {e['msb']}, {e['lsb']})"
    if op == "bit_sel":
        base = emit_quint_expr(e["args"][0], st_var, wire_var_set, mem_dims)
        idx = emit_quint_expr(e["args"][1], st_var, wire_var_set, mem_dims)
        return f"dynBitSel4({base}, {idx})"
    if op == "concat":
        args = [emit_quint_expr(a, st_var, wire_var_set, mem_dims) for a in e["args"]]
        acc = args[-1]
        for a in reversed(args[:-1]):
            acc = f"concat4({a}, {acc})"
        return acc
    if op == "not":
        arg = emit_quint_expr(e["arg"], st_var, wire_var_set, mem_dims)
        return f"not4({arg}, {w})"
    if op in ("add", "sub", "mul", "and", "or", "xor", "shl", "shr"):
        l = emit_quint_expr(e["args"][0], st_var, wire_var_set, mem_dims)
        r = emit_quint_expr(e["args"][1], st_var, wire_var_set, mem_dims)
        fn = {
            "add": "add4",
            "sub": "sub4",
            "mul": "mul4",
            "and": "and4",
            "or": "or4",
            "xor": "xor4",
            "shl": "shlVec4",
            "shr": "shrVec4",
        }[op]
        return f"{fn}({l}, {r}, {w})"
    if op == "cmp":
        l = emit_quint_expr(e["args"][0], st_var, wire_var_set, mem_dims)
        r = emit_quint_expr(e["args"][1], st_var, wire_var_set, mem_dims)
        fn = {
            "eq": "eq4",
            "ne": "ne4",
            "ult": "ult4",
            "ule": "ule4",
            "ugt": "ugt4",
            "uge": "uge4",
        }[e["pred"]]
        return f"{fn}({l}, {r})"
    if op == "reduce":
        arg = emit_quint_expr(e["arg"], st_var, wire_var_set, mem_dims)
        fn = {
            "and": "redAnd4",
            "or": "redOr4",
            "xor": "redXor4",
            "nand": "redNand4",
            "nor": "redNor4",
            "xnor": "redXnor4",
        }[e["kind"]]
        return f"{fn}({arg})"
    if op == "mux":
        c = emit_quint_expr(e["cond"], st_var, wire_var_set, mem_dims)
        t = emit_quint_expr(e["true_val"], st_var, wire_var_set, mem_dims)
        f = emit_quint_expr(e["false_val"], st_var, wire_var_set, mem_dims)
        return f"mux4({c}, {t}, {f}, {w})"
    if op == "resolve":
        args = [emit_quint_expr(a, st_var, wire_var_set, mem_dims) for a in e.get("args", [])]
        acc = all_bit_quint_vec(w, "BZ")
        for a in args:
            acc = f"resolveVec4W({acc}, {a}, {w})"
        return acc
    raise ValueError(f"Unsupported CoreIR op: {op}")


def emit_guarded_comb(
    drives: list,
    w: int,
    st_var: str = "st",
    mem_dims: dict = None,
    wire_var_set: set = None,
) -> str:
    if not drives:
        return all_bit_quint_vec(w, "B0")
    if len(drives) == 1 and drives[0]["guard"]["op"] == "const" and drives[0]["guard"]["hex_val"] == "1":
        return emit_quint_expr(drives[0]["value"], st_var, wire_var_set, mem_dims)
    acc = all_bit_quint_vec(w, "B0")
    for d in reversed(drives):
        g = emit_quint_expr(d["guard"], st_var, wire_var_set, mem_dims)
        v = emit_quint_expr(d["value"], st_var, wire_var_set, mem_dims)
        acc = f"mux4({g}, {v}, {acc}, {w})"
    return acc


def decode_itf_vec4(j_val):
    if isinstance(j_val, dict) and "tag" in j_val:
        bits = [j_val["tag"]]
    else:
        bits = [x["tag"] for x in j_val]
    if all(b in ("B0", "B1") for b in bits):
        val = 0
        for idx, b in enumerate(bits):
            if b == "B1":
                val |= 1 << idx
        return val
    if all(b == "BZ" for b in bits):
        return "z"
    return "x"


def decode_itf_bits(j_val) -> list:
    if isinstance(j_val, dict) and "tag" in j_val:
        return [j_val["tag"]]
    return [x["tag"] for x in j_val]


def format_vec4_arg(spec: str, bits: list) -> str:
    known = all(b in ("B0", "B1") for b in bits)
    val = 0
    if known:
        for idx, b in enumerate(bits):
            if b == "B1":
                val |= 1 << idx
    if spec in ("b", "B"):
        if known:
            return bin(val)[2:]
        s = "".join({"B0": "0", "B1": "1", "BX": "x", "BZ": "z"}.get(b, "x") for b in reversed(bits))
        return s.lstrip("0") or "0"
    if not known:
        return "x"
    if spec in ("o", "O"):
        return oct(val)[2:]
    if spec in ("d", "D"):
        return str(val)
    if spec in ("x", "h"):
        return hex(val)[2:]
    if spec in ("X", "H"):
        return hex(val)[2:].upper()
    if spec in ("c", "C"):
        b = val & 0xFF
        return chr(b) if b != 0 else ""
    if spec in ("s", "S"):
        nbytes = (len(bits) + 7) // 8
        out = []
        for idx in range(nbytes - 1, -1, -1):
            b = (val >> (idx * 8)) & 0xFF
            if b != 0:
                out.append(chr(b))
        return "".join(out)
    return "%" + spec


def format_sim_string(fmt: str, arg_bits: list) -> str:
    out = []
    i = 0
    ai = 0
    while i < len(fmt):
        if fmt[i] == "%" and i + 1 < len(fmt):
            nxt = fmt[i + 1]
            if nxt == "%":
                out.append("%")
                i += 2
                continue
            if ai < len(arg_bits):
                out.append(format_vec4_arg(nxt, arg_bits[ai]))
                ai += 1
            else:
                out.append("%" + nxt)
            i += 2
        else:
            out.append(fmt[i])
            i += 1
    return "".join(out)


def run_quint_sim(core: dict, actions: list, env: dict, need_events: bool, req_cfg: dict = None) -> tuple:
    sample_signals = sorted(
        {s for a in actions if a["op"] == "sample" for s in a["signals"]}
    )
    has_ticks = any(a["op"] == "tick" for a in actions)
    if not sample_signals and not (need_events and has_ticks):
        return [], []
    req_cfg = req_cfg or {}
    emit_time_ns = ("clock_period_ns" in req_cfg) or ("first_edge_ns" in req_cfg)
    clock_period_ns = int(req_cfg.get("clock_period_ns", 10))
    first_edge_ns = int(req_cfg.get("first_edge_ns", 5))
    sample_signals_set = set(sample_signals)
    sim_tasks = core.get("sim_tasks", [])
    has_tasks = len(sim_tasks) > 0
    monitor_indices = [idx for idx, t in enumerate(sim_tasks) if t["kind"] == "monitor"]

    QUINT_TMP_DIR.mkdir(parents=True, exist_ok=True)
    in_ports = [p for p in core["ports"] if p["dir"] in ("input", "inout")]
    in_port_names = {p["name"] for p in in_ports}
    in_dirs = {p["name"]: p["dir"] for p in in_ports}
    wire_names = {w["name"] for w in core["wires"]}
    inout_resolved_map = {
        io["name"]: f"{io['name']}__resolved"
        for io in core.get("inouts", [])
        if f"{io['name']}__resolved" in wire_names
    }
    regs = core["registers"]
    mems = core.get("memories", [])
    mem_dims = {m["name"]: (m["depth"], m["width"]) for m in mems}
    outs = core["outputs"]
    cfg = core["config"]
    clk_name = cfg["clock_name"]
    clk_edge = cfg.get("clock_edge", "rising")
    rst_name = cfg["reset_name"]
    active_high = "true" if cfg["reset_polarity"] == "active-high" else "false"
    is_async = "true" if cfg["reset_mode"] == "async" else "false"

    all_state_fields = (
        [(p["name"], p["width"], "input") for p in in_ports]
        + [(r["name"], r["width"], "reg") for r in regs]
        + [(m["name"], m["width"], "mem") for m in mems]
    )

    lines = [
        "// SPDX-License-Identifier: Apache-2.0",
        "module sim_case {",
        '  import values4.* from "../../specs/quint/common/values4"',
        '  import rtl_cycle.* from "../../specs/quint/common/rtl_cycle"',
        '  import mem_select.* from "../../specs/quint/common/mem_select"',
        "",
        "  pure def dynBitSel4(v: Vec4, idxVec: Vec4): Vec4 = {",
        "    match toNat(idxVec) {",
        "      | Known(k) => bitSelect4(v, k)",
        "      | HasXZ => [BX]",
        "    }",
        "  }",
        "",
    ]
    if all_state_fields:
        lines.append("  type State = {")
        for nm, _, kind in all_state_fields:
            ty = "MemState" if kind == "mem" else "Vec4"
            lines.append(f"    {q_ident(nm)}: {ty},")
        lines.append("  }")
    else:
        lines.append("  type State = int")
    lines.append("")

    if in_ports:
        lines.append("  type InputPatch = {")
        for p in in_ports:
            lines.append(f"    {q_ident(p['name'])}: Vec4,")
        lines.append("  }")
    else:
        lines.append("  type InputPatch = int")
    lines.append("")

    if sample_signals:
        lines.append("  type SampleRec = {")
        for nm in sample_signals:
            lines.append(f"    {q_ident(nm)}: Vec4,")
        lines.append("  }")
    else:
        lines.append("  type SampleRec = int")
    lines.append("")

    lines.extend(
        [
            "  type SimEvent = {",
            "    tick: int,",
            "    hasHazard: bool,",
            "    hasErrorStop: bool,",
            "  }",
            "",
            "  type TickRes = {",
            "    st: State,",
            "    hasHazard: bool,",
            "    hasErrorStop: bool,",
            "    wasResetActive: bool,",
            "  }",
            "",
            "  type SimAction =",
            "    | ActSetInputs(InputPatch)",
            "    | ActTick",
            "    | ActSample",
            "",
        ]
    )
    if has_tasks:
        lines.extend(
            [
                "  type RawTaskEv = {",
                "    tick: int,",
                "    phase: int,",
                "    taskIdx: int,",
                "    args: List[Vec4],",
                "  }",
                "",
                "  type SimTasksRes = {",
                "    rawEvs: List[RawTaskEv],",
                "    taskStop: bool,",
                "  }",
                "",
                "  pure val emptyRawTaskList: List[RawTaskEv] = []",
                "  pure val emptyVec4List: List[Vec4] = []",
                "",
                "  type SimAcc = {",
                "    tickCount: int,",
                "    st: State,",
                "    samples: List[SampleRec],",
                "    events: List[SimEvent],",
                "    rawTasks: List[RawTaskEv],",
                "    hasRunNormalTick: bool,",
                "    stopped: bool,",
                "  }",
                "",
            ]
        )
    else:
        lines.extend(
            [
                "  type SimAcc = {",
                "    tickCount: int,",
                "    st: State,",
                "    samples: List[SampleRec],",
                "    events: List[SimEvent],",
                "    hasRunNormalTick: bool,",
                "    stopped: bool,",
                "  }",
                "",
            ]
        )

    lines.append(
        f"  pure val cfg: ResetConfig = {{ activeHigh: {active_high}, isAsync: {is_async} }}"
    )
    lines.append("")

    # Evaluate all wires in topological order and requested outputs
    def wire_bindings_lines(st_var: str, out_filter: set = None) -> list:
        b = []
        for w in core["wires"]:
            expr_q = emit_guarded_comb(w["drives"], w["width"], st_var, mem_dims, wire_names)
            b.append(f"    val {q_ident(w['name'])} = {expr_q}")
        for o in outs:
            if out_filter is None or o["name"] in out_filter:
                expr_q = emit_guarded_comb(o["drives"], o["width"], st_var, mem_dims, wire_names)
                b.append(f"    val {q_ident(o['name'])} = {expr_q}")
        return b

    def sig_vec_expr(sig_nm: str, st_var: str = "st", fallback_bit: str = "B0") -> str:
        if sig_nm in in_port_names:
            return f"{st_var}.{q_ident(sig_nm)}"
        if sig_nm in wire_names:
            return q_ident(sig_nm)
        return f"[{fallback_bit}]"

    inactive_rst_bit = "B0" if cfg["reset_polarity"] == "active-high" else "B1"
    edge_prev_bit = "B0" if clk_edge == "rising" else "B1"
    edge_next_bit = "B1" if clk_edge == "rising" else "B0"
    distinct_clks = []
    for r in regs:
        c = r.get("clock_signal", clk_name)
        if c not in distinct_clks:
            distinct_clks.append(c)
    for m in mems:
        c = m.get("clock_signal", clk_name)
        if c not in distinct_clks:
            distinct_clks.append(c)
    clk_field_map = {c: f"clk_{idx}" for idx, c in enumerate(distinct_clks)}

    if distinct_clks:
        lines.append("  type ClkVals = {")
        for c in distinct_clks:
            lines.append(f"    {clk_field_map[c]}: Vec4,")
        lines.append("  }")
        lines.append("  type ClkFireSet = {")
        for c in distinct_clks:
            lines.append(f"    {clk_field_map[c]}: bool,")
        lines.append("  }")
        lines.append("")

    # Helper applying async reset to state (respecting per-reg/per-mem reset_signal and has_reset)
    has_rst_port = any(p["name"] == rst_name for p in in_ports)
    any_has_reset = any(r.get("has_reset", True) for r in regs) or any(m.get("has_reset", True) for m in mems)
    lines.append("  pure def applyAsync(st: State, hasRunNormal: bool): State = {")
    if (regs or mems) and cfg["reset_mode"] == "async" and any_has_reset:
        lines.extend(wire_bindings_lines("st", set()))
        lines.append("    {")
        for nm, _, kind in all_state_fields:
            if kind == "input":
                lines.append(f"      {q_ident(nm)}: st.{q_ident(nm)},")
        for r in regs:
            rn = r["name"]
            r_hr = r.get("has_reset", True)
            r_rst = r.get("reset_signal", rst_name)
            if r["has_init"] and r_hr and (r_rst in in_port_names or r_rst in wire_names):
                iv = hex_to_quint_vec(r["width"], r["init_hex"], r["init_z_mask_hex"], r["init_has_z"])
                rst_expr = sig_vec_expr(r_rst, "st", inactive_rst_bit)
                lines.append(
                    f"      {q_ident(rn)}: applyAsyncReset(cfg, ({rst_expr})[0], RegInitVal({iv}), st.{q_ident(rn)}, {r['width']}),"
                )
            else:
                lines.append(f"      {q_ident(rn)}: st.{q_ident(rn)},")
        for m in mems:
            mn = m["name"]
            m_hr = m.get("has_reset", True)
            m_rst = m.get("reset_signal", rst_name)
            if m_hr and (m_rst in in_port_names or m_rst in wire_names):
                rst_expr = sig_vec_expr(m_rst, "st", inactive_rst_bit)
                lines.append(
                    f"      {q_ident(mn)}: if (isResetActive(cfg, ({rst_expr})[0]) and hasRunNormal) reResetMem({m['depth']}, {m['width']}) else st.{q_ident(mn)},"
                )
            else:
                lines.append(f"      {q_ident(mn)}: st.{q_ident(mn)},")
        lines.append("    }")
    else:
        lines.append("    st")
    lines.append("  }")
    lines.append("")

    if distinct_clks:
        lines.append("  pure def evalClks(st: State): ClkVals = {")
        lines.extend(wire_bindings_lines("st", set()))
        lines.append("    {")
        for c in distinct_clks:
            lines.append(f"      {clk_field_map[c]}: {sig_vec_expr(c, 'st', 'B0')},")
        lines.append("    }")
        lines.append("  }")
        lines.append("")

    lines.append("  pure def takeSample(stRaw: State, hasRunNormal: bool): SampleRec = {")
    if sample_signals:
        lines.append("    val st = applyAsync(stRaw, hasRunNormal)")
        lines.extend(wire_bindings_lines("st", sample_signals_set))
        lines.append("    {")
        for nm in sample_signals:
            if nm in inout_resolved_map:
                lines.append(f"      {q_ident(nm)}: {q_ident(inout_resolved_map[nm])},")
            elif any(f[0] == nm for f in all_state_fields):
                lines.append(f"      {q_ident(nm)}: st.{q_ident(nm)},")
            else:
                lines.append(f"      {q_ident(nm)}: {q_ident(nm)},")
        lines.append("    }")
    else:
        lines.append("    0")
    lines.append("  }")
    lines.append("")

    # Clocked step helper over explicit ClkFireSet (supports both top clock TICK and child clock DRIVE edges)
    if distinct_clks:
        lines.append("  pure def doClockStep(stRaw: State, hasRunNormal: bool, fired: ClkFireSet): TickRes = {")
    else:
        lines.append("  pure def doTickStep(stRaw: State, hasRunNormal: bool): TickRes = {")
    lines.append("    val st = applyAsync(stRaw, hasRunNormal)")
    if has_rst_port:
        lines.append(f"    val rstB = st.{q_ident(rst_name)}[0]")
    else:
        lines.append(f"    val rstB = {inactive_rst_bit}")
    lines.append("    val rstOn = isResetActive(cfg, rstB)")
    if not regs and not mems:
        lines.append("    { st: st, hasHazard: false, hasErrorStop: false, wasResetActive: rstOn }")
    else:
        lines.extend(wire_bindings_lines("st", set()))
        haz_terms = []
        stop_terms = []
        for r in regs:
            rn = r["name"]
            rw = r["width"]
            r_clk = r.get("clock_signal", clk_name)
            r_rst = r.get("reset_signal", rst_name)
            r_hr = r.get("has_reset", True)
            r_rst_bit = f"({sig_vec_expr(r_rst, 'st', inactive_rst_bit)})[0]" if (r_hr and (r_rst in in_port_names or r_rst in wire_names)) else inactive_rst_bit
            init_spec = (
                f"RegInitVal({hex_to_quint_vec(rw, r['init_hex'], r['init_z_mask_hex'], r['init_has_z'])})"
                if r["has_init"]
                else "RegNoInit"
            )
            wr_items = []
            for wr in r["writes"]:
                g_q = emit_quint_expr(wr["guard"], "st", wire_names, mem_dims)
                v_q = emit_quint_expr(wr["value"], "st", wire_names, mem_dims)
                wr_items.append(f"condRegWrite({g_q}, {v_q}, {rw})")
            wr_list = "[" + ", ".join(wr_items) + "]"
            lines.append(
                f"    val step_{q_ident(rn)} = if (fired.{clk_field_map[r_clk]}) stepRegAtEdge(cfg, {r_rst_bit}, {init_spec}, st.{q_ident(rn)}, mergeRegWriteList({wr_list}), {rw}) else {{ nextVal: st.{q_ident(rn)}, conflictWarn: false }}"
            )
            haz_terms.append(f"step_{q_ident(rn)}.conflictWarn")
        for m in mems:
            mn = m["name"]
            md = m["depth"]
            mw = m["width"]
            m_clk = m.get("clock_signal", clk_name)
            m_rst = m.get("reset_signal", rst_name)
            m_hr = m.get("has_reset", True)
            m_rst_on = f"isResetActive(cfg, ({sig_vec_expr(m_rst, 'st', inactive_rst_bit)})[0])" if (m_hr and (m_rst in in_port_names or m_rst in wire_names)) else "false"
            mwr_items = []
            for wr in m["writes"]:
                g_q = emit_quint_expr(wr["guard"], "st", wire_names, mem_dims)
                a_q = emit_quint_expr(wr["addr"], "st", wire_names, mem_dims)
                d_q = emit_quint_expr(wr["data"], "st", wire_names, mem_dims)
                mwr_items.append(f"{{ en: truth4({g_q}), addr: {a_q}, data: {d_q} }}")
            mwr_list = "[" + ", ".join(mwr_items) + "]"
            lines.append(
                f"    val stepMem_{q_ident(mn)} = if (not(fired.{clk_field_map[m_clk]})) {{ nextMem: st.{q_ident(mn)}, writeHazard: false, errorStop: false }} else if ({m_rst_on}) {{ nextMem: (if (hasRunNormal) reResetMem({md}, {mw}) else st.{q_ident(mn)}), writeHazard: false, errorStop: false }} else stepMemAtEdge(st.{q_ident(mn)}, {md}, {mw}, {mwr_list}, false)"
            )
            haz_terms.append(f"stepMem_{q_ident(mn)}.writeHazard")
            stop_terms.append(f"stepMem_{q_ident(mn)}.errorStop")
        any_err_stop = " or ".join(stop_terms) if stop_terms else "false"
        lines.append(f"    val anyStop = {any_err_stop}")
        lines.append("    {")
        lines.append("      st: {")
        for nm, _, kind in all_state_fields:
            if kind == "input":
                lines.append(f"        {q_ident(nm)}: st.{q_ident(nm)},")
            elif kind == "reg":
                lines.append(f"        {q_ident(nm)}: if (anyStop) st.{q_ident(nm)} else step_{q_ident(nm)}.nextVal,")
            else:
                lines.append(f"        {q_ident(nm)}: stepMem_{q_ident(nm)}.nextMem,")
        lines.append("      },")
        lines.append(f"      hasHazard: {' or '.join(haz_terms) if haz_terms else 'false'},")
        lines.append("      hasErrorStop: anyStop,")
        lines.append("      wasResetActive: rstOn,")
        lines.append("    }")
    lines.append("  }")
    lines.append("")

    if distinct_clks:
        lines.append("  pure def doTickStep(stRaw: State, hasRunNormal: bool): TickRes = {")
        if clk_name in in_port_names:
            lines.append("    val stLo: State = {")
            for nm, _, _ in all_state_fields:
                v = f"[{edge_prev_bit}]" if nm == clk_name else f"stRaw.{q_ident(nm)}"
                lines.append(f"      {q_ident(nm)}: {v},")
            lines.append("    }")
            lines.append("    val stHi: State = {")
            for nm, _, _ in all_state_fields:
                v = f"[{edge_next_bit}]" if nm == clk_name else f"stRaw.{q_ident(nm)}"
                lines.append(f"      {q_ident(nm)}: {v},")
            lines.append("    }")
            lines.append("    val clksLo = evalClks(stLo)")
            lines.append("    val clksHi = evalClks(stHi)")
            lines.append("    val fired: ClkFireSet = {")
            for c in distinct_clks:
                f = clk_field_map[c]
                lines.append(f"      {f}: truth4(clksLo.{f}) == {edge_prev_bit} and truth4(clksHi.{f}) == {edge_next_bit},")
            lines.append("    }")
        else:
            lines.append("    val fired: ClkFireSet = {")
            for c in distinct_clks:
                lines.append(f"      {clk_field_map[c]}: false,")
            lines.append("    }")
        lines.append("    doClockStep(stRaw, hasRunNormal, fired)")
        lines.append("  }")
        lines.append("")

    if has_tasks:
        lines.append("  pure def evalSimTasksPreEdge(st: State, curTick: int): SimTasksRes = {")
        lines.extend(wire_bindings_lines("st", set()))
        acc_expr = "emptyRawTaskList"
        stop_exprs = []
        for tidx, stask in enumerate(sim_tasks):
            g_q = emit_quint_expr(stask["guard"], "st", wire_names, mem_dims)
            if stask.get("args"):
                args_str = ", ".join(emit_quint_expr(a, "st", wire_names, mem_dims) for a in stask["args"])
                lines.append(f"    val tArgs_{tidx}: List[Vec4] = [{args_str}]")
            else:
                lines.append(f"    val tArgs_{tidx}: List[Vec4] = emptyVec4List")
            lines.append(f"    val tCond_{tidx} = truth4({g_q}) == B1")
            lines.append(
                f"    val tList_{tidx}: List[RawTaskEv] = if (tCond_{tidx}) [{{ tick: curTick, phase: 0, taskIdx: {tidx}, args: tArgs_{tidx} }}] else emptyRawTaskList"
            )
            acc_expr = f"{acc_expr}.concat(tList_{tidx})"
            if stask["kind"] in ("finish", "stop"):
                stop_exprs.append(f"tCond_{tidx}")
        stop_cond = " or ".join(stop_exprs) if stop_exprs else "false"
        lines.append(f"    {{ rawEvs: {acc_expr}, taskStop: {stop_cond} }}")
        lines.append("  }")
        lines.append("")
        if monitor_indices:
            lines.append("  pure def snapshotMonitors(st: State, curTick: int): List[RawTaskEv] = {")
            lines.extend(wire_bindings_lines("st", set()))
            mon_items = []
            for tidx in monitor_indices:
                stask = sim_tasks[tidx]
                if stask.get("args"):
                    args_str = ", ".join(emit_quint_expr(a, "st", wire_names, mem_dims) for a in stask["args"])
                    mon_items.append(f"{{ tick: curTick, phase: 1, taskIdx: {tidx}, args: [{args_str}] }}")
                else:
                    mon_items.append(f"{{ tick: curTick, phase: 1, taskIdx: {tidx}, args: emptyVec4List }}")
            lines.append(f"    [{', '.join(mon_items)}]")
            lines.append("  }")
            lines.append("")

    # Single-copy transition function folded over actionList
    lines.append("  pure def stepSim(acc: SimAcc, act: SimAction): SimAcc = {")
    lines.append("    match act {")
    lines.append("      | ActSetInputs(inp) => {")
    lines.append("        if (acc.stopped) {")
    lines.append("          acc")
    lines.append("        } else {")
    if all_state_fields:
        lines.append("          val stPatched: State = {")
        for nm, _, kind in all_state_fields:
            if kind == "input":
                lines.append(f"            {q_ident(nm)}: inp.{q_ident(nm)},")
            else:
                lines.append(f"            {q_ident(nm)}: acc.st.{q_ident(nm)},")
        lines.append("          }")
    else:
        lines.append("          val stPatched: State = acc.st")
    snap_expr = (lambda st_v, tk_v: f"acc.rawTasks.concat(snapshotMonitors({st_v}, {tk_v}))") if (has_tasks and monitor_indices) else (lambda st_v, tk_v: "acc.rawTasks")
    raw_field_tr = (lambda expr: f" rawTasks: {expr},") if has_tasks else (lambda expr: "")
    if distinct_clks:
        lines.append("          val preClks = evalClks(acc.st)")
        lines.append("          val stAsync = applyAsync(stPatched, acc.hasRunNormalTick)")
        lines.append("          val postClks = evalClks(stAsync)")
        lines.append("          val fired: ClkFireSet = {")
        any_fired_terms = []
        for c in distinct_clks:
            f = clk_field_map[c]
            lines.append(f"            {f}: truth4(preClks.{f}) == {edge_prev_bit} and truth4(postClks.{f}) == {edge_next_bit},")
            any_fired_terms.append(f"fired.{f}")
        lines.append("          }")
        lines.append(f"          if ({' or '.join(any_fired_terms)}) {{")
        lines.append("            val tr = doClockStep(stAsync, acc.hasRunNormalTick, fired)")
        lines.append("            val evs1 = if (tr.hasHazard) acc.events.append({ tick: acc.tickCount, hasHazard: true, hasErrorStop: false }) else acc.events")
        lines.append("            val evs2 = if (tr.hasErrorStop) evs1.append({ tick: acc.tickCount, hasHazard: false, hasErrorStop: true }) else evs1")
        if has_tasks and monitor_indices:
            lines.append(f"            val raw2 = if (tr.hasErrorStop) acc.rawTasks else {snap_expr('tr.st', 'acc.tickCount')}")
            lines.append("            { tickCount: acc.tickCount, st: tr.st, samples: acc.samples, events: evs2, rawTasks: raw2, hasRunNormalTick: acc.hasRunNormalTick, stopped: tr.hasErrorStop }")
        else:
            lines.append(f"            {{ tickCount: acc.tickCount, st: tr.st, samples: acc.samples, events: evs2,{raw_field_tr('acc.rawTasks')} hasRunNormalTick: acc.hasRunNormalTick, stopped: tr.hasErrorStop }}")
        lines.append("          } else {")
        lines.append(f"            {{ tickCount: acc.tickCount, st: stAsync, samples: acc.samples, events: acc.events,{raw_field_tr(snap_expr('stAsync', 'acc.tickCount'))} hasRunNormalTick: acc.hasRunNormalTick, stopped: false }}")
        lines.append("          }")
    else:
        if has_tasks and monitor_indices:
            lines.append("          val stAsync = applyAsync(stPatched, acc.hasRunNormalTick)")
            lines.append(f"          {{ tickCount: acc.tickCount, st: stAsync, samples: acc.samples, events: acc.events,{raw_field_tr(snap_expr('stAsync', 'acc.tickCount'))} hasRunNormalTick: acc.hasRunNormalTick, stopped: false }}")
        else:
            lines.append(f"          {{ tickCount: acc.tickCount, st: applyAsync(stPatched, acc.hasRunNormalTick), samples: acc.samples, events: acc.events,{raw_field_tr('acc.rawTasks')} hasRunNormalTick: acc.hasRunNormalTick, stopped: false }}")
    lines.append("        }")
    lines.append("      }")
    lines.append("      | ActTick => {")
    lines.append("        val nxtTick = acc.tickCount + 1")
    lines.append("        if (acc.stopped) {")
    lines.append(f"          {{ tickCount: nxtTick, st: acc.st, samples: acc.samples, events: acc.events,{raw_field_tr('acc.rawTasks')} hasRunNormalTick: acc.hasRunNormalTick, stopped: true }}")
    lines.append("        } else {")
    if has_tasks:
        lines.append("          val taskRes = evalSimTasksPreEdge(acc.st, nxtTick)")
        lines.append("          val raw1 = acc.rawTasks.concat(taskRes.rawEvs)")
        lines.append("          val tr = doTickStep(acc.st, acc.hasRunNormalTick)")
        lines.append("          val evs1 = if (tr.hasHazard) acc.events.append({ tick: nxtTick, hasHazard: true, hasErrorStop: false }) else acc.events")
        lines.append("          val evs2 = if (tr.hasErrorStop) evs1.append({ tick: nxtTick, hasHazard: false, hasErrorStop: true }) else evs1")
        lines.append("          val nowStopped = tr.hasErrorStop or taskRes.taskStop")
        if monitor_indices:
            lines.append("          val raw2 = if (nowStopped) raw1 else raw1.concat(snapshotMonitors(tr.st, nxtTick))")
        else:
            lines.append("          val raw2 = raw1")
        lines.append("          { tickCount: nxtTick, st: tr.st, samples: acc.samples, events: evs2, rawTasks: raw2, hasRunNormalTick: acc.hasRunNormalTick or not(tr.wasResetActive), stopped: nowStopped }")
    else:
        lines.append("          val tr = doTickStep(acc.st, acc.hasRunNormalTick)")
        lines.append("          val evs1 = if (tr.hasHazard) acc.events.append({ tick: nxtTick, hasHazard: true, hasErrorStop: false }) else acc.events")
        lines.append("          val evs2 = if (tr.hasErrorStop) evs1.append({ tick: nxtTick, hasHazard: false, hasErrorStop: true }) else evs1")
        lines.append("          { tickCount: nxtTick, st: tr.st, samples: acc.samples, events: evs2, hasRunNormalTick: acc.hasRunNormalTick or not(tr.wasResetActive), stopped: tr.hasErrorStop }")
    lines.append("        }")
    lines.append("      }")
    lines.append(f"      | ActSample => {{ tickCount: acc.tickCount, st: acc.st, samples: acc.samples.append(takeSample(acc.st, acc.hasRunNormalTick)), events: acc.events,{raw_field_tr('acc.rawTasks')} hasRunNormalTick: acc.hasRunNormalTick, stopped: acc.stopped }}")
    lines.append("    }")
    lines.append("  }")
    lines.append("")

    init_rst_bit = "B0" if cfg["reset_polarity"] == "active-high" else "B1"
    cur_inputs = {}
    for p in in_ports:
        if p["name"] == rst_name:
            cur_inputs[p["name"]] = f"[{init_rst_bit}]"
        elif p["dir"] == "inout":
            cur_inputs[p["name"]] = all_bit_quint_vec(p["width"], "BZ")
        else:
            cur_inputs[p["name"]] = all_bit_quint_vec(p["width"], "B0")

    def format_input_patch(inp_map: dict) -> str:
        if not in_ports:
            return "0"
        fields = ", ".join(f"{q_ident(p['name'])}: {inp_map[p['name']]}" for p in in_ports)
        return "{ " + fields + " }"

    action_items = []
    port_widths = {p["name"]: p["width"] for p in in_ports}
    for act in actions:
        op = act["op"]
        if op == "drive":
            for nm, v in act["signals"].items():
                if nm in port_widths:
                    w = port_widths[nm]
                    if v == "z":
                        cur_inputs[nm] = all_bit_quint_vec(w, "BZ")
                    elif v == "x":
                        cur_inputs[nm] = all_bit_quint_vec(w, "BX")
                    else:
                        cur_inputs[nm] = int_to_quint_vec(w, int(v))
            action_items.append(f"    ActSetInputs({format_input_patch(cur_inputs)}),")
        elif op == "reset":
            active = act["active"]
            if cfg["reset_polarity"] == "active-high":
                rb = "B1" if active else "B0"
            else:
                rb = "B0" if active else "B1"
            if rst_name in cur_inputs:
                cur_inputs[rst_name] = f"[{rb}]"
            action_items.append(f"    ActSetInputs({format_input_patch(cur_inputs)}),")
        elif op == "tick":
            action_items.append("    ActTick,")
        elif op == "sample":
            action_items.append("    ActSample,")

    lines.append("  pure val actionList: List[SimAction] = [")
    lines.extend(action_items)
    lines.append("  ]")
    lines.append("")

    if has_tasks:
        lines.append("  pure val computedFinal: { samples: List[SampleRec], events: List[SimEvent], rawTasks: List[RawTaskEv] } = {")
    else:
        lines.append("  pure val computedFinal: { samples: List[SampleRec], events: List[SimEvent] } = {")
    mems_by_name = {m["name"]: m for m in mems}
    if all_state_fields:
        lines.append("    val st_0: State = applyAsync({")
        for nm, w, kind in all_state_fields:
            if kind == "input":
                if nm == rst_name:
                    lines.append(f"      {q_ident(nm)}: [{init_rst_bit}],")
                elif in_dirs.get(nm) == "inout":
                    lines.append(f"      {q_ident(nm)}: {all_bit_quint_vec(w, 'BZ')},")
                else:
                    lines.append(f"      {q_ident(nm)}: {all_bit_quint_vec(w, 'B0')},")
            elif kind == "mem":
                m = mems_by_name[nm]
                if m["has_init"]:
                    vecs = ", ".join(
                        hex_to_quint_vec(m["width"], m["init_hex"][k], m["init_z_mask_hex"][k], m["init_has_z"][k])
                        for k in range(m["depth"])
                    )
                    lines.append(f"      {q_ident(nm)}: initMem({m['depth']}, {m['width']}, MemInitVals([{vecs}])),")
                else:
                    lines.append(f"      {q_ident(nm)}: initMem({m['depth']}, {m['width']}, MemNoInit),")
            else:
                lines.append(f"      {q_ident(nm)}: {all_bit_quint_vec(w, 'B0')},")
        lines.append("    }, false)")
    else:
        lines.append("    val st_0: State = applyAsync(0, false)")
    lines.append("    val emptySamples: List[SampleRec] = []")
    lines.append("    val emptyEvents: List[SimEvent] = []")
    if has_tasks:
        lines.append("    val fin = actionList.foldl({ tickCount: 0, st: st_0, samples: emptySamples, events: emptyEvents, rawTasks: emptyRawTaskList, hasRunNormalTick: false, stopped: false }, (acc, act) => stepSim(acc, act))")
        lines.append("    { samples: fin.samples, events: fin.events, rawTasks: fin.rawTasks }")
        lines.append("  }")
        lines.append("")
        lines.append("  var outSamples: List[SampleRec]")
        lines.append("  var outEvents: List[SimEvent]")
        lines.append("  var outRawTasks: List[RawTaskEv]")
        lines.append("  action init = all { outSamples' = computedFinal.samples, outEvents' = computedFinal.events, outRawTasks' = computedFinal.rawTasks }")
        lines.append("  action step = all { outSamples' = outSamples, outEvents' = outEvents, outRawTasks' = outRawTasks }")
    else:
        lines.append("    val fin = actionList.foldl({ tickCount: 0, st: st_0, samples: emptySamples, events: emptyEvents, hasRunNormalTick: false, stopped: false }, (acc, act) => stepSim(acc, act))")
        lines.append("    { samples: fin.samples, events: fin.events }")
        lines.append("  }")
        lines.append("")
        lines.append("  var outSamples: List[SampleRec]")
        lines.append("  var outEvents: List[SimEvent]")
        lines.append("  action init = all { outSamples' = computedFinal.samples, outEvents' = computedFinal.events }")
        lines.append("  action step = all { outSamples' = outSamples, outEvents' = outEvents }")
    lines.append("  run adapterSimTest = init")
    lines.append("}")

    q_src = "\n".join(lines) + "\n"
    h = hashlib.sha256(q_src.encode("utf-8"))
    for dep in (
        REPO_ROOT / "specs" / "quint" / "common" / "values4.qnt",
        REPO_ROOT / "specs" / "quint" / "common" / "rtl_cycle.qnt",
        REPO_ROOT / "specs" / "quint" / "common" / "mem_select.qnt",
    ):
        if dep.exists():
            h.update(dep.read_bytes())
    key = h.hexdigest()[:16]
    QUINT_TMP_DIR.mkdir(parents=True, exist_ok=True)
    itf_path = QUINT_TMP_DIR / f"sim_{key}_0.itf.json"

    if os.environ.get("NSX_QUINT_NO_CACHE") or not itf_path.exists():
        pid = os.getpid()
        q_run_path = QUINT_TMP_DIR / f"sim_{key}_{pid}.qnt"
        itf_tpl = QUINT_TMP_DIR / f"sim_{key}_{pid}_{{seq}}.itf.json"
        itf_run_0 = QUINT_TMP_DIR / f"sim_{key}_{pid}_0.itf.json"
        try:
            q_run_path.write_text(q_src, encoding="utf-8")

            # Note: Quint replaces `{seq}` pattern in `--out-itf`
            proc = subprocess.run(
                [
                    str(QUINT_BIN),
                    "test",
                    "--max-samples=1",
                    "--main",
                    "sim_case",
                    "--match",
                    "adapterSimTest",
                    f"--out-itf={itf_tpl}",
                    str(q_run_path),
                ],
                capture_output=True,
                text=True,
                env=env,
                cwd=str(REPO_ROOT),
            )
            if proc.returncode != 0:
                raise RuntimeError(
                    f"quint test failed for {q_run_path}:\n{proc.stdout}\n{proc.stderr}".strip()
                )
            if itf_run_0.exists():
                produced = itf_run_0
            else:
                candidates = sorted(QUINT_TMP_DIR.glob(f"sim_{key}_{pid}_*.itf.json"))
                if not candidates:
                    raise RuntimeError(f"Quint did not emit ITF file matching {itf_tpl}")
                produced = candidates[0]
            os.replace(produced, itf_path)
        finally:
            q_run_path.unlink(missing_ok=True)
            for leftover in QUINT_TMP_DIR.glob(f"sim_{key}_{pid}_*.itf.json"):
                leftover.unlink(missing_ok=True)

    itf_data = json.loads(itf_path.read_text(encoding="utf-8"))
    last_state = itf_data["states"][-1]
    raw_samples = last_state["outSamples"]
    raw_events = last_state.get("outEvents", [])

    decoded_samples = []
    sample_idx = 0
    for act in actions:
        if act["op"] == "sample":
            rec = raw_samples[sample_idx]
            sample_idx += 1
            entry = {}
            for sname in act["signals"]:
                entry[sname] = decode_itf_vec4(rec[q_ident(sname)])
            decoded_samples.append(entry)

    decoded_events = []

    def push_ev(t_val: int, kind_str: str, txt: str):
        obj = {"tick": t_val, "kind": kind_str, "text": txt}
        if emit_time_ns:
            obj["time_ns"] = 0 if t_val == 0 else first_edge_ns + (t_val - 1) * clock_period_ns
        decoded_events.append(obj)

    for ev in raw_events:
        raw_t = ev["tick"]
        tick_val = int(raw_t["#bigint"]) if isinstance(raw_t, dict) else int(raw_t)
        if ev.get("hasHazard"):
            push_ev(tick_val, "hazard", "")
        if ev.get("hasErrorStop"):
            push_ev(tick_val, "error-stop", "")

    if has_tasks:
        armed_monitors = {}
        for tev in last_state.get("outRawTasks", []):
            raw_t = tev["tick"]
            tick_val = int(raw_t["#bigint"]) if isinstance(raw_t, dict) else int(raw_t)
            raw_p = tev["phase"]
            phase = int(raw_p["#bigint"]) if isinstance(raw_p, dict) else int(raw_p)
            raw_i = tev["taskIdx"]
            tidx = int(raw_i["#bigint"]) if isinstance(raw_i, dict) else int(raw_i)
            stask = sim_tasks[tidx]
            tkind = stask["kind"]
            arg_bits = [decode_itf_bits(v) for v in tev.get("args", [])]
            if phase == 0:
                if tkind == "display":
                    push_ev(tick_val, "display", format_sim_string(stask["format"], arg_bits) + "\n")
                elif tkind == "write":
                    push_ev(tick_val, "write", format_sim_string(stask["format"], arg_bits))
                elif tkind in ("finish", "stop"):
                    txt = format_sim_string(stask["format"], arg_bits) if stask.get("has_format") else ""
                    push_ev(tick_val, tkind, txt)
                elif tkind == "monitor":
                    txt = format_sim_string(stask["format"], arg_bits) + "\n"
                    if tidx not in armed_monitors or armed_monitors[tidx] != txt:
                        armed_monitors[tidx] = txt
                        push_ev(tick_val, "monitor", txt)
            else:
                if tkind == "monitor" and tidx in armed_monitors:
                    txt = format_sim_string(stask["format"], arg_bits) + "\n"
                    if armed_monitors[tidx] != txt:
                        armed_monitors[tidx] = txt
                        push_ev(tick_val, "monitor", txt)
    return decoded_samples, decoded_events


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
    if not QUINT_BIN.exists():
        sys.stderr.write(f"Missing quint binary: {QUINT_BIN}\n")
        return 1

    with tempfile.TemporaryDirectory(prefix="nsx_quint_") as tmp:
        tmp_dir = Path(tmp)
        src_name = req.get("source_name") or "input.nsx"
        src_path = tmp_dir / src_name
        src_path.write_text(req["source"], encoding="utf-8")
        for rel_name, content in req.get("files", {}).items():
            if Path(rel_name).name != rel_name:
                sys.stderr.write(f"Invalid auxiliary file path: {rel_name!r}\n")
                return 1
            (tmp_dir / rel_name).write_text(content, encoding="utf-8")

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
            "--check",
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

        if core_path.exists():
            core = json.loads(core_path.read_text(encoding="utf-8"))
            ports = {p["name"]: [p["dir"], p["width"]] for p in core["ports"]}
            actions = req.get("actions", [])
            samples, events = run_quint_sim(core, actions, env, "events" in observe, cfg) if actions else ([], [])
        else:
            ports, samples, events = {}, [], []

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
