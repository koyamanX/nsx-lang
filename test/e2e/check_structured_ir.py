#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Binary E2E verification for post-Sema unflattened StructuredIR (#117)."""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

REPO_ROOT = Path(__file__).resolve().parents[2]

HIERARCHY_NSX = """\
declare Leaf {
    input raw_in[8];
    input step_arg[8];
    output raw_out[8];
    output step_ret[8];
    func_in step(step_arg) : step_ret;
}
module Leaf {
    reg leaf_reg[8] = 8'h3C;
    func step {
        leaf_reg := step_arg ^ 8'hA5;
        return leaf_reg + step_arg;
    }
    raw_out = leaf_reg ^ raw_in;
}
declare Mid {
    input x[8];
    input fn_x[8];
    output y[8];
    output fn_y[8];
    func_in compute(fn_x) : fn_y;
}
module Mid {
    Leaf u_leaf;
    wire mid_tmp[8];
    u_leaf.raw_in = x;
    y = u_leaf.raw_out;
    func compute {
        mid_tmp = u_leaf.step(fn_x);
        return mid_tmp;
    }
}
declare Top {
    input sel;
    input a[8], b[8];
    output direct_y[8];
    output called_y[8];
}
module Top {
    Mid u_a, u_b;
    u_a.x = a;
    u_b.x = b;
    direct_y = if (sel) u_a.y else u_b.y;
    if (sel) {
        called_y = u_a.compute(a);
    } else {
        called_y = u_b.compute(b);
    }
}
"""

PARAM_SPEC_NSX = """\
declare Fifo {
    param_int WIDTH = 8;
    param_int DEPTH = 4;
    param_str TAG = "std";
    input wdata[WIDTH];
    input addr[2];
    input we;
    output rdata[WIDTH];
}
module Fifo {
    reg head_reg[WIDTH] = 0;
    mem buf_mem[DEPTH][WIDTH];
    if (we) {
        buf_mem[addr] := wdata;
        head_reg := wdata;
    }
    rdata = buf_mem[addr] ^ head_reg;
}
declare ParamTop {
    input d_narrow[8], d_wide[16];
    input idx[2];
    input wr_en;
    output q_narrow[8], q_wide[16];
}
module ParamTop {
    Fifo u_def(WIDTH=8, DEPTH=4, TAG="std");
    Fifo u_custom(16, 8, "wide_fast");

    u_def.wdata = d_narrow;
    u_def.addr = idx;
    u_def.we = wr_en;
    q_narrow = u_def.rdata;

    u_custom.wdata = d_wide;
    u_custom.addr = idx;
    u_custom.we = wr_en;
    q_wide = u_custom.rdata;
}
"""

BEHAVIORAL_NSX = """\
struct Packet {
    tag[4];
    payload[8];
};
declare BehavioralCore {
    input mode[4];
    input din[8];
    input addr[2];
    input start_fsm;
    input run_seq;
    input retry_seq;
    input sel_a, sel_b;
    input ext_arg[8];
    output ext_ret[8];
    output comb_out[8];
    output alt_out[8];
    output rev_out[8];
    func_in ext_calc(ext_arg) : ext_ret;
}
module BehavioralCore {
    Packet wire pkt_w;
    Packet reg pkt_r = {4'h3, 8'h5A};
    wire helper_arg[8];
    wire helper_res[8];
    wire pulse_flag;
    reg seq_reg[8] = 8'h00;
    reg any_r0[8] = 8'h00, any_r1[8] = 8'h00, any_r2[8] = 8'h00;
    reg p_seed[8] = 8'h00, p_acc[8] = 8'h00;
    mem table_mem[4][8] = {8'h10, 8'h20, 8'h30, 8'h40};
    func_self calc_helper(helper_arg) : helper_res;
    func_self emit_pulse();
    proc_name proc_load(p_seed), proc_finish(p_acc);
    state_name ST_IDLE, ST_STORE, ST_WRAP;
    first_state ST_IDLE;
    integer gi;
    variable rev_var[8];

    pkt_w.tag = mode;
    pkt_w.payload = din;

    if (mode == 4'h1) {
        comb_out = din + 8'h01;
    } else if (mode == 4'h2) {
        comb_out = din - 8'h01;
    } else {
        comb_out = pkt_r.payload ^ any_r0 ^ any_r1 ^ any_r2 ^ p_acc ^ seq_reg;
    }

    alt {
        mode[0]: alt_out = 8'h11;
        mode[1]: alt_out = 8'h22;
        else: alt_out = 8'hEE;
    }

    any {
        sel_a: any_r0 := din;
        sel_b: any_r1 := din ^ 8'hFF;
        else: any_r2 := 8'h01;
    }

    generate (gi = 0; gi < 8; gi++) {
        rev_var[gi] = din[7 - gi];
    }
    rev_var[3:0] = rev_var[3:0] ^ 4'hF;
    rev_out = rev_var ^ table_mem[addr];

    if (run_seq) {
        seq {
            label_name L_LOOP;
            seq_reg := 8'h01;
            L_LOOP:
            seq_reg := seq_reg + 8'h02;
            if (retry_seq) goto L_LOOP;
            seq_reg := seq_reg + 8'h04;
        }
    }

    func calc_helper {
        return {helper_arg[3:0], 2{2'b10}} & helper_arg;
    }
    func emit_pulse {
        pulse_flag = 1'b1;
    }
    func ext_calc {
        emit_pulse();
        return calc_helper(ext_arg) ^ 8#(ext_arg[3:0]);
    }

    proc proc_load {
        proc_finish(p_seed + 8'h10);
    }
    proc proc_finish {
        p_acc := p_acc + 8'h01;
        finish;
    }

    state ST_IDLE {
        if (start_fsm) {
            proc_load(din);
            goto ST_STORE;
        }
    }
    state ST_STORE {
        table_mem[addr] := pkt_w.payload;
        pkt_r := pkt_w;
        goto ST_WRAP;
    }
    state ST_WRAP {
        goto ST_IDLE;
    }
}
"""

SIM_SHOWCASE_NSX = """\
declare SimBench simulation {
    param_str MSG_FMT = "cycle=%d cnt=%x";
    output done_pin;
}
module SimBench {
    reg cnt[8] = 8'h00;
    cnt := cnt + 8'h01;
    done_pin = (cnt == 8'h04);
    if (cnt == 8'h01) {
        _display(MSG_FMT, _time, cnt);
    } else if (cnt == 8'h02) {
        _stop;
    } else if (cnt == 8'h04) {
        _finish("completed at %d", cnt);
    }
}
"""

INVALID_NSX = """\
declare Broken {
    input a[8];
    output y[8];
}
module Broken {
    reg r[8] = 0;
    r = a;
    y = undeclared_sig;
}
"""


def run_cli(
    cmd: list[str],
    *,
    cwd: Path | None = None,
) -> subprocess.CompletedProcess[str]:
    return subprocess.run(cmd, cwd=cwd, capture_output=True, text=True)


def locate_firtool(explicit: Path | None, nsxc_path: Path | None) -> Path | None:
    if explicit is not None and explicit.is_file():
        return explicit.resolve()
    exe = "firtool.exe" if os.name == "nt" else "firtool"
    found = shutil.which("firtool")
    if found:
        return Path(found).resolve()
    candidates = [REPO_ROOT / ".tools" / "circt" / "firtool-1.164.0" / "bin" / exe]
    if nsxc_path is not None:
        candidates.insert(0, nsxc_path.resolve().parent / exe)
    for cand in candidates:
        if cand.is_file():
            return cand
    return None


def assert_valid_loc(loc: dict, context: str) -> None:
    assert isinstance(loc, dict), f"missing loc dict at {context}: {loc!r}"
    assert isinstance(loc.get("file"), str) and len(loc["file"]) > 0, (
        f"empty loc.file at {context}: {loc!r}"
    )
    assert isinstance(loc.get("line"), int) and loc["line"] >= 1, (
        f"invalid loc.line at {context}: {loc!r}"
    )
    assert isinstance(loc.get("column"), int) and loc["column"] >= 1, (
        f"invalid loc.column at {context}: {loc!r}"
    )


def audit_expr_tree(expr: dict, context: str, seen_kinds: set[str]) -> None:
    kind = expr.get("kind")
    assert isinstance(kind, str) and kind, f"missing expr kind at {context}"
    seen_kinds.add(kind)
    assert_valid_loc(expr.get("loc"), f"{context}.expr({kind})")
    assert isinstance(expr.get("width"), int) and expr["width"] >= 1, (
        f"invalid expr width at {context}: {expr!r}"
    )
    assert isinstance(expr.get("signed"), bool), (
        f"missing bool signed on expr at {context}: {expr!r}"
    )
    for sub_key in (
        "base",
        "addr",
        "index",
        "arg",
        "elem",
        "lhs",
        "rhs",
        "cond",
        "true_expr",
        "false_expr",
        "cast_arg",
    ):
        if sub_key in expr:
            audit_expr_tree(expr[sub_key], f"{context}.{sub_key}", seen_kinds)
    if "args" in expr and isinstance(expr["args"], list):
        for idx, item in enumerate(expr["args"]):
            if kind == "call":
                assert_valid_loc(item.get("loc"), f"{context}.call_arg[{idx}]")
                assert isinstance(item.get("width"), int) and item["width"] >= 1
                audit_expr_tree(item["expr"], f"{context}.call_arg[{idx}]", seen_kinds)
            else:
                audit_expr_tree(item, f"{context}.args[{idx}]", seen_kinds)


def audit_stmt_tree(
    stmt: dict,
    context: str,
    seen_stmt_kinds: set[str],
    seen_expr_kinds: set[str],
) -> None:
    kind = stmt.get("kind")
    assert isinstance(kind, str) and kind, f"missing stmt kind at {context}"
    seen_stmt_kinds.add(kind)
    assert_valid_loc(stmt.get("loc"), f"{context}.stmt({kind})")

    if "target" in stmt:
        tgt = stmt["target"]
        assert_valid_loc(tgt.get("loc"), f"{context}.target")
        assert isinstance(tgt.get("width"), int) and tgt["width"] >= 1
        assert isinstance(tgt.get("signed"), bool)
        if "index" in tgt:
            audit_expr_tree(tgt["index"], f"{context}.target.index", seen_expr_kinds)
    for idx, ut in enumerate(stmt.get("unpack_targets", [])):
        assert_valid_loc(ut.get("loc"), f"{context}.unpack[{idx}]")
        assert isinstance(ut.get("width"), int) and ut["width"] >= 1
    if "rhs" in stmt:
        audit_expr_tree(stmt["rhs"], f"{context}.rhs", seen_expr_kinds)
    if "cond" in stmt:
        audit_expr_tree(stmt["cond"], f"{context}.cond", seen_expr_kinds)
    for list_key in ("then_body", "else_body", "stmts", "body"):
        for idx, child in enumerate(stmt.get(list_key, [])):
            audit_stmt_tree(
                child, f"{context}.{list_key}[{idx}]", seen_stmt_kinds, seen_expr_kinds
            )
    for idx, arm in enumerate(stmt.get("branches", [])):
        assert_valid_loc(arm.get("loc"), f"{context}.branch[{idx}]")
        audit_expr_tree(arm["cond"], f"{context}.branch[{idx}].cond", seen_expr_kinds)
        for b_idx, bst in enumerate(arm.get("body", [])):
            audit_stmt_tree(
                bst,
                f"{context}.branch[{idx}].body[{b_idx}]",
                seen_stmt_kinds,
                seen_expr_kinds,
            )
    if kind == "invoke":
        for idx, arg in enumerate(stmt.get("args", [])):
            assert_valid_loc(arg.get("loc"), f"{context}.invoke_arg[{idx}]")
            assert isinstance(arg.get("width"), int) and arg["width"] >= 1
            audit_expr_tree(
                arg["expr"], f"{context}.invoke_arg[{idx}]", seen_expr_kinds
            )
    if kind == "sim_task":
        for idx, arg in enumerate(stmt.get("args", [])):
            audit_expr_tree(arg, f"{context}.sim_arg[{idx}]", seen_expr_kinds)
    if kind == "seq":
        audit_seq_stages(
            stmt.get("stages", []),
            f"{context}.stages",
            seen_stmt_kinds,
            seen_expr_kinds,
        )


def audit_seq_stages(
    stages: list[dict],
    context: str,
    seen_stmt_kinds: set[str],
    seen_expr_kinds: set[str],
) -> None:
    for idx, stg in enumerate(stages):
        assert_valid_loc(stg.get("loc"), f"{context}[{idx}]")
        if "cond" in stg:
            audit_expr_tree(stg["cond"], f"{context}[{idx}].cond", seen_expr_kinds)
        for key in ("init_stmts", "update_stmts", "body"):
            for s_idx, sub in enumerate(stg.get(key, [])):
                audit_stmt_tree(
                    sub,
                    f"{context}[{idx}].{key}[{s_idx}]",
                    seen_stmt_kinds,
                    seen_expr_kinds,
                )
        if "sub_stages" in stg:
            audit_seq_stages(
                stg["sub_stages"],
                f"{context}[{idx}].sub_stages",
                seen_stmt_kinds,
                seen_expr_kinds,
            )


def audit_module_metadata(
    mod: dict,
    seen_stmt_kinds: set[str],
    seen_expr_kinds: set[str],
) -> None:
    mname = mod["name"]
    assert_valid_loc(mod.get("loc"), f"module({mname})")
    assert_valid_loc(mod.get("declare_loc"), f"module({mname}).declare")
    for p in mod["resolved_params"]:
        assert_valid_loc(p["loc"], f"{mname}.param({p['name']})")
    for sd in mod["structs"]:
        assert_valid_loc(sd["loc"], f"{mname}.struct({sd['name']})")
        assert sd["width"] >= 1
        for mem in sd["members"]:
            assert_valid_loc(mem["loc"], f"{mname}.struct({sd['name']}).{mem['name']}")
            assert mem["width"] >= 1
    for port in mod["ports"]:
        assert_valid_loc(port["loc"], f"{mname}.port({port['name']})")
        assert isinstance(port["width"], int) and port["width"] >= 1
        assert isinstance(port["signed"], bool)
    for sig in mod["signals"]:
        assert_valid_loc(sig["loc"], f"{mname}.signal({sig['name']})")
        assert isinstance(sig["width"], int) and sig["width"] >= 1
        assert isinstance(sig["signed"], bool)
    for cp in mod["control_ports"]:
        assert_valid_loc(cp["loc"], f"{mname}.ctrl({cp['name']})")
        for fp in cp["params"]:
            assert_valid_loc(fp["loc"], f"{mname}.ctrl({cp['name']}).{fp['name']}")
            assert fp["width"] >= 1 and isinstance(fp["signed"], bool)
    for fsm in mod["fsm_states"]:
        assert_valid_loc(fsm["loc"], f"{mname}.fsm({fsm['name']})")
        assert fsm["encoding_width"] >= 1
    for inst in mod["instances"]:
        assert_valid_loc(inst["loc"], f"{mname}.inst({inst['instance_name']})")
        for ip in inst["ports"]:
            assert_valid_loc(ip["loc"], f"{mname}.inst_port({ip['name']})")
            assert ip["width"] >= 1 and isinstance(ip["signed"], bool)

    for idx, st in enumerate(mod["top_stmts"]):
        audit_stmt_tree(st, f"{mname}.top_stmts[{idx}]", seen_stmt_kinds, seen_expr_kinds)
    for fd in mod["func_defs"]:
        assert_valid_loc(fd["loc"], f"{mname}.func({fd['name']})")
        for idx, st in enumerate(fd["body"]):
            audit_stmt_tree(
                st, f"{mname}.func({fd['name']})[{idx}]", seen_stmt_kinds, seen_expr_kinds
            )
    for pd in mod["proc_defs"]:
        assert_valid_loc(pd["loc"], f"{mname}.proc({pd['name']})")
        for idx, st in enumerate(pd["body"]):
            audit_stmt_tree(
                st, f"{mname}.proc({pd['name']})[{idx}]", seen_stmt_kinds, seen_expr_kinds
            )
    for sb in mod["state_blocks"]:
        assert_valid_loc(sb["loc"], f"{mname}.state({sb['state_name']})")
        for idx, st in enumerate(sb["body"]):
            audit_stmt_tree(
                st,
                f"{mname}.state({sb['state_name']})[{idx}]",
                seen_stmt_kinds,
                seen_expr_kinds,
            )


def verify_unflattened_hierarchy(tool_bin: Path, work_dir: Path) -> None:
    src = work_dir / "hierarchy.nsx"
    src.write_text(HIERARCHY_NSX, encoding="utf-8", newline="\n")
    core_json_path = work_dir / "hierarchy.core.json"
    sir_json_path = work_dir / "hierarchy.sir.json"

    res = run_cli(
        [
            str(tool_bin),
            "--check",
            "-O0",
            "--debug",
            "--emit-core-ir",
            str(core_json_path),
            "--emit-structured-ir",
            str(sir_json_path),
            str(src),
        ]
    )
    assert res.returncode == 0, f"hierarchy compile failed: {res.stderr}"

    core_payload = json.loads(core_json_path.read_text(encoding="utf-8"))
    assert core_payload["module"] == "Top"
    flattened_regs = {r["name"] for r in core_payload["registers"]}
    assert "u_a__u_leaf__leaf_reg" in flattened_regs, flattened_regs
    assert "u_b__u_leaf__leaf_reg" in flattened_regs, flattened_regs

    sir_payload = json.loads(sir_json_path.read_text(encoding="utf-8"))
    assert sir_payload["schema_version"] == "1.0"
    assert sir_payload["top_module"] == "Top"
    mod_names = [m["name"] for m in sir_payload["modules"]]
    assert mod_names == ["Leaf", "Mid", "Top"], mod_names

    mods = {m["name"]: m for m in sir_payload["modules"]}
    assert mods["Leaf"]["is_top"] is False
    assert mods["Mid"]["is_top"] is False
    assert mods["Top"]["is_top"] is True

    assert mods["Leaf"]["instances"] == []
    assert [s["name"] for s in mods["Leaf"]["signals"]] == ["leaf_reg"]

    mid_insts = mods["Mid"]["instances"]
    assert len(mid_insts) == 1
    assert mid_insts[0]["instance_name"] == "u_leaf"
    assert mid_insts[0]["target_module_name"] == "Leaf"
    assert set(mid_insts[0]["accessed_ports"]) == {"raw_in", "raw_out"}
    assert mid_insts[0]["invoked_methods"] == ["step"]
    assert all("__" not in s["name"] for s in mods["Mid"]["signals"])

    top_insts = mods["Top"]["instances"]
    assert [i["instance_name"] for i in top_insts] == ["u_a", "u_b"]
    assert all(i["target_module_name"] == "Mid" for i in top_insts)
    assert all(i["invoked_methods"] == ["compute"] for i in top_insts)
    assert mods["Top"]["signals"] == []

    # Verify stdout '-' emission matches file emission identically
    stdout_res = run_cli(
        [str(tool_bin), "--check", "--emit-structured-ir", "-", str(src)]
    )
    assert stdout_res.returncode == 0, stdout_res.stderr
    stdout_payload = json.loads(stdout_res.stdout)
    assert stdout_payload == sir_payload


def verify_parameterized_specializations(tool_bin: Path, work_dir: Path) -> None:
    src = work_dir / "param_fifo.nsx"
    src.write_text(PARAM_SPEC_NSX, encoding="utf-8", newline="\n")
    sir_path = work_dir / "param_fifo.sir.json"

    res = run_cli(
        [str(tool_bin), "--check", f"--emit-structured-ir={sir_path}", str(src)]
    )
    assert res.returncode == 0, f"param specialization failed: {res.stderr}"

    payload = json.loads(sir_path.read_text(encoding="utf-8"))
    assert payload["top_module"] == "ParamTop"
    mods = payload["modules"]
    fifo_mods = [m for m in mods if m["base_module_name"] == "Fifo"]
    assert len(fifo_mods) == 2, [m["name"] for m in mods]

    by_name = {m["name"]: m for m in mods}
    top_mod = by_name["ParamTop"]
    assert len(top_mod["instances"]) == 2
    inst_def, inst_custom = top_mod["instances"]
    assert inst_def["instance_name"] == "u_def"
    assert inst_custom["instance_name"] == "u_custom"

    target_def = inst_def["target_module_name"]
    target_custom = inst_custom["target_module_name"]
    assert target_def != target_custom
    assert target_def == "Fifo"
    assert "WIDTH16" in target_custom and "DEPTH8" in target_custom

    mod_def = by_name[target_def]
    def_params = {p["name"]: p["value"] for p in mod_def["resolved_params"]}
    assert def_params == {"WIDTH": 8, "DEPTH": 4, "TAG": "std"}
    def_ports = {p["name"]: p["width"] for p in mod_def["ports"]}
    assert def_ports["wdata"] == 8 and def_ports["rdata"] == 8
    def_sigs = {s["name"]: s for s in mod_def["signals"]}
    assert def_sigs["head_reg"]["width"] == 8
    assert def_sigs["buf_mem"]["width"] == 8 and def_sigs["buf_mem"]["depth"] == 4

    mod_wide = by_name[target_custom]
    wide_params = {p["name"]: p["value"] for p in mod_wide["resolved_params"]}
    assert wide_params == {"WIDTH": 16, "DEPTH": 8, "TAG": "wide_fast"}
    wide_ports = {p["name"]: p["width"] for p in mod_wide["ports"]}
    assert wide_ports["wdata"] == 16 and wide_ports["rdata"] == 16
    wide_sigs = {s["name"]: s for s in mod_wide["signals"]}
    assert wide_sigs["head_reg"]["width"] == 16
    assert wide_sigs["buf_mem"]["width"] == 16 and wide_sigs["buf_mem"]["depth"] == 8

    # Children must precede ParamTop in topological module list
    names_order = [m["name"] for m in mods]
    assert names_order.index(target_def) < names_order.index("ParamTop")
    assert names_order.index(target_custom) < names_order.index("ParamTop")


def verify_behavioral_and_sim_constructs(tool_bin: Path, work_dir: Path) -> None:
    beh_src = work_dir / "behavioral.nsx"
    beh_src.write_text(BEHAVIORAL_NSX, encoding="utf-8", newline="\n")
    beh_out = work_dir / "behavioral.sir.json"

    res = run_cli(
        [str(tool_bin), "--check", "--emit-structured-ir", str(beh_out), str(beh_src)]
    )
    assert res.returncode == 0, f"behavioral compile failed: {res.stderr}"
    beh_payload = json.loads(beh_out.read_text(encoding="utf-8"))
    assert len(beh_payload["modules"]) == 1
    mod = beh_payload["modules"][0]

    seen_stmts: set[str] = set()
    seen_exprs: set[str] = set()
    audit_module_metadata(mod, seen_stmts, seen_exprs)

    # Struct layout check
    assert len(mod["structs"]) == 1
    pkt_struct = mod["structs"][0]
    assert pkt_struct["name"] == "Packet" and pkt_struct["width"] == 12
    members = {m["name"]: m for m in pkt_struct["members"]}
    assert members["tag"]["width"] == 4 and members["tag"]["bit_offset"] == 8
    assert members["payload"]["width"] == 8 and members["payload"]["bit_offset"] == 0

    # Signals & FSM check
    sig_kinds = {s["name"]: s["kind"] for s in mod["signals"]}
    assert sig_kinds["pkt_w"] == "struct_wire"
    assert sig_kinds["pkt_r"] == "struct_reg"
    assert sig_kinds["table_mem"] == "mem"
    assert sig_kinds["rev_var"] == "variable"
    assert sig_kinds["seq_reg"] == "reg"

    assert len(mod["fsm_states"]) == 1
    fsm = mod["fsm_states"][0]
    assert fsm["initial_state"] == "ST_IDLE"
    assert fsm["states"] == ["ST_IDLE", "ST_STORE", "ST_WRAP"]
    assert fsm["encoding_width"] == 2

    # Preserved behavioral statements & expressions check
    expected_stmts = {
        "continuous_assign",
        "reg_assign",
        "var_assign",
        "return",
        "if",
        "alt",
        "any",
        "invoke",
        "goto",
        "finish",
        "seq",
    }
    assert expected_stmts <= seen_stmts, f"missing stmts: {expected_stmts - seen_stmts}"

    expected_exprs = {
        "const",
        "signal_ref",
        "struct_member",
        "mem_read",
        "bit_select",
        "slice",
        "width_cast",
        "concat",
        "replicate",
        "binary",
        "call",
    }
    assert expected_exprs <= seen_exprs, f"missing exprs: {expected_exprs - seen_exprs}"

    # Nested if / else if / else chain check
    if_stmts = [s for s in mod["top_stmts"] if s["kind"] == "if"]
    chained_if = if_stmts[0]
    assert len(chained_if["else_body"]) == 1
    assert chained_if["else_body"][0]["kind"] == "if"
    assert len(chained_if["else_body"][0]["else_body"]) == 1

    # Unrolled generate integer loop check (8 bit-select var_assigns + 1 slice var_assign)
    var_assigns = [s for s in mod["top_stmts"] if s["kind"] == "var_assign"]
    bit_var_assigns = [
        s for s in var_assigns if s["target"]["target_kind"] == "variable_bit_select"
    ]
    assert len(bit_var_assigns) == 8
    assert [s["target"]["msb"] for s in bit_var_assigns] == list(range(8))
    rhs_indices = [s["rhs"]["const_index"] for s in bit_var_assigns]
    assert rhs_indices == [7, 6, 5, 4, 3, 2, 1, 0]

    # Seq block metadata & label stage mapping check
    seq_if = if_stmts[1]
    seq_stmt = seq_if["then_body"][0]
    assert seq_stmt["kind"] == "seq"
    assert seq_stmt["metadata"]["total_stages"] == 4
    assert seq_stmt["metadata"]["stage_counter_width"] == 2
    assert seq_stmt["metadata"]["declared_labels"] == ["L_LOOP"]
    assert seq_stmt["metadata"]["label_stages"] == [{"label": "L_LOOP", "stage_index": 1}]

    # Func / Proc / State regions check
    func_names = {f["name"]: f for f in mod["func_defs"]}
    assert set(func_names) == {"calc_helper", "emit_pulse", "ext_calc"}
    assert func_names["ext_calc"]["kind"] == "func_in"
    assert func_names["calc_helper"]["kind"] == "func_self"
    ext_ret_stmt = func_names["ext_calc"]["body"][1]
    assert ext_ret_stmt["rhs"]["rhs"]["kind"] == "width_cast"
    assert ext_ret_stmt["rhs"]["rhs"]["signed"] is True
    assert ext_ret_stmt["rhs"]["rhs"]["width"] == 8

    proc_names = {p["name"]: p for p in mod["proc_defs"]}
    assert set(proc_names) == {"proc_load", "proc_finish"}
    state_names = [s["state_name"] for s in mod["state_blocks"]]
    assert state_names == ["ST_IDLE", "ST_STORE", "ST_WRAP"]
    assert mod["state_blocks"][0]["is_initial"] is True
    assert mod["state_blocks"][1]["is_initial"] is False

    # Simulation module check
    sim_src = work_dir / "sim_bench.nsx"
    sim_src.write_text(SIM_SHOWCASE_NSX, encoding="utf-8", newline="\n")
    sim_out = work_dir / "sim_bench.sir.json"
    sim_res = run_cli(
        [
            str(tool_bin),
            "--target",
            "sim",
            "--check",
            "--emit-structured-ir",
            str(sim_out),
            str(sim_src),
        ]
    )
    assert sim_res.returncode == 0, f"sim showcase failed: {sim_res.stderr}"
    sim_mod = json.loads(sim_out.read_text(encoding="utf-8"))["modules"][0]
    assert sim_mod["is_simulation"] is True
    sim_stmts: set[str] = set()
    sim_exprs: set[str] = set()
    audit_module_metadata(sim_mod, sim_stmts, sim_exprs)
    assert "sim_task" in sim_stmts


def verify_errors_and_collisions(
    tool_bin: Path,
    is_nsxc: bool,
    firtool_bin: Path | None,
    work_dir: Path,
) -> None:
    # 1. Sema error handling with --emit-structured-ir must fail cleanly without crashing
    bad_src = work_dir / "broken.nsx"
    bad_src.write_text(INVALID_NSX, encoding="utf-8", newline="\n")
    bad_out = work_dir / "broken.sir.json"
    bad_res = run_cli(
        [
            str(tool_bin),
            "--check",
            "-O0",
            "--debug",
            "--emit-structured-ir",
            str(bad_out),
            str(bad_src),
        ]
    )
    assert bad_res.returncode != 0, "expected non-zero exit on invalid NSX"
    assert "E4012" in bad_res.stderr or "E4021" in bad_res.stderr, bad_res.stderr
    assert not bad_out.exists(), "must not emit StructuredIR file on Sema error"

    # 2. Path collision guards: input .nsx, #include header, $readmemh file, --emit-core-ir, --emit-debug-map
    hdr = work_dir / "const_hdr.nh"
    hdr_content = "#define INIT_BYTE 8'h3C\n"
    hdr.write_text(hdr_content, encoding="utf-8", newline="\n")

    mem_hex = work_dir / "rom_data.hex"
    mem_content = "AA\nBB\nCC\nDD\n"
    mem_hex.write_text(mem_content, encoding="utf-8", newline="\n")

    inc_src = work_dir / "with_deps.nsx"
    inc_src_content = (
        '#include "const_hdr.nh"\n'
        "declare RomMod { input a[2]; output d[8]; }\n"
        "module RomMod {\n"
        "    reg r[8] = INIT_BYTE;\n"
        "    mem rom[4][8];\n"
        '    _readmemh("rom_data.hex", rom);\n'
        "    r := rom[a];\n"
        "    d = r;\n"
        "}\n"
    )
    inc_src.write_text(inc_src_content, encoding="utf-8", newline="\n")

    # Collision with input .nsx
    r_in = run_cli(
        [str(tool_bin), "--check", "--emit-structured-ir", str(inc_src), str(inc_src)]
    )
    assert r_in.returncode != 0 and r_in.stderr.strip()
    assert inc_src.read_text(encoding="utf-8") == inc_src_content

    # Collision with #include header
    r_hdr = run_cli(
        [str(tool_bin), "--check", "--emit-structured-ir", str(hdr), str(inc_src)]
    )
    assert r_hdr.returncode != 0 and r_hdr.stderr.strip()
    assert hdr.read_text(encoding="utf-8") == hdr_content

    # Collision with $readmemh data file
    r_mem = run_cli(
        [str(tool_bin), "--check", "--emit-structured-ir", str(mem_hex), str(inc_src)]
    )
    assert r_mem.returncode != 0 and r_mem.stderr.strip()
    assert mem_hex.read_text(encoding="utf-8") == mem_content

    # Collision with --emit-core-ir and --emit-debug-map (file and '-')
    shared_out = work_dir / "collision.json"
    r_core = run_cli(
        [
            str(tool_bin),
            "--check",
            "--emit-core-ir",
            str(shared_out),
            "--emit-structured-ir",
            str(shared_out),
            str(inc_src),
        ]
    )
    assert r_core.returncode != 0 and r_core.stderr.strip()

    r_dbg = run_cli(
        [
            str(tool_bin),
            "--check",
            "--emit-debug-map",
            "-",
            "--emit-structured-ir",
            "-",
            str(inc_src),
        ]
    )
    assert r_dbg.returncode != 0 and r_dbg.stderr.strip()

    # Incompatibility with -E
    r_pp = run_cli(
        [str(tool_bin), "-E", "--emit-structured-ir", str(shared_out), str(inc_src)]
    )
    assert r_pp.returncode != 0 and r_pp.stderr.strip()

    if is_nsxc:
        # Collision with --output in nsxc (checked pre-codegen even without firtool)
        sv_conflict = work_dir / "same_out.sv"
        r_sv = run_cli(
            [
                str(tool_bin),
                "--output",
                str(sv_conflict),
                "--emit-structured-ir",
                str(sv_conflict),
                str(inc_src),
            ]
        )
        assert r_sv.returncode != 0 and r_sv.stderr.strip()

        if firtool_bin is not None:
            full_sv = work_dir / "compiled.sv"
            full_sir = work_dir / "compiled.sir.json"
            r_full = run_cli(
                [
                    str(tool_bin),
                    "-O0",
                    "--debug",
                    "--firtool",
                    str(firtool_bin),
                    "--output",
                    str(full_sv),
                    "--emit-structured-ir",
                    str(full_sir),
                    str(inc_src),
                ]
            )
            assert r_full.returncode == 0, r_full.stderr
            assert full_sv.is_file() and full_sir.is_file()
            full_payload = json.loads(full_sir.read_text(encoding="utf-8"))
            rom_sig = [
                s
                for s in full_payload["modules"][0]["signals"]
                if s["name"] == "rom"
            ][0]
            assert [h.lower() for h in rom_sig["init_hex"]] == [
                "aa",
                "bb",
                "cc",
                "dd",
            ]


def verify_synth_retains_instantiated_sim_child(
    tool_bin: Path, is_nsxc: bool, firtool_bin: Path | None, work_dir: Path
) -> None:
    """--target synth 時に非 simulation モジュールから実体化された simulation 子モジュールが欠落しないことを検証する。"""
    src = work_dir / "synth_with_sim_child.nsx"
    out_sir = work_dir / "synth_with_sim_child.sir.json"
    src.write_text(
        "declare SimChild simulation { input a[4]; output y[4]; }\n"
        "module SimChild { y = a ^ 4'hA; }\n"
        "declare SynthWrapper { input x[4]; output z[4]; }\n"
        "module SynthWrapper { SimChild sc; sc.a = x; z = sc.y; }\n"
        "declare UnreferencedTb simulation { output done; }\n"
        "module UnreferencedTb { done = 1'b1; }\n",
        encoding="utf-8",
        newline="\n",
    )
    cmd = [
        str(tool_bin),
        "--target",
        "synth",
        "--emit-structured-ir",
        str(out_sir),
    ]
    if is_nsxc:
        assert firtool_bin is not None
        cmd.extend(["--firtool", str(firtool_bin), "--output", str(work_dir / "synth_with_sim_child.sv")])
    cmd.append(str(src))
    res = run_cli(cmd)
    assert res.returncode == 0, res.stderr
    payload = json.loads(out_sir.read_text(encoding="utf-8"))
    mod_names = {m["specialized_name"] for m in payload["modules"]}
    assert "SynthWrapper" in mod_names
    assert "SimChild" in mod_names
    assert "UnreferencedTb" not in mod_names
    for m in payload["modules"]:
        for inst in m["instances"]:
            if not inst["is_external"]:
                assert inst["target_module_name"] in mod_names


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--standalone", type=Path, default=None)
    parser.add_argument("--nsxc", type=Path, default=None)
    parser.add_argument("--firtool", type=Path, default=None)
    parser.add_argument("--allow-missing-standalone", action="store_true")
    args = parser.parse_args()

    tested_tools: list[tuple[str, Path, bool]] = []
    if args.standalone is not None:
        if args.standalone.is_file():
            tested_tools.append(("standalone", args.standalone.resolve(), False))
        elif not args.allow_missing_standalone:
            raise FileNotFoundError(
                f"nsx-frontend-standalone binary not found: {args.standalone}"
            )
    if args.nsxc is not None:
        if not args.nsxc.is_file():
            raise FileNotFoundError(f"nsxc binary not found: {args.nsxc}")
        tested_tools.append(("nsxc", args.nsxc.resolve(), True))

    assert tested_tools, "at least one of --standalone or --nsxc must be provided"
    firtool_bin = locate_firtool(args.firtool, args.nsxc)

    with tempfile.TemporaryDirectory(prefix="nsx_structured_ir_e2e_") as tmp_root:
        root = Path(tmp_root)
        for label, tool_path, is_nsxc in tested_tools:
            sub = root / label
            sub.mkdir()
            verify_unflattened_hierarchy(tool_path, sub)
            verify_parameterized_specializations(tool_path, sub)
            verify_behavioral_and_sim_constructs(tool_path, sub)
            if not is_nsxc or firtool_bin is not None:
                verify_synth_retains_instantiated_sim_child(
                    tool_path, is_nsxc, firtool_bin, sub
                )
            verify_errors_and_collisions(tool_path, is_nsxc, firtool_bin, sub)

    print(
        "StructuredIR E2E passed for: "
        + ", ".join(label for label, _, _ in tested_tools)
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
