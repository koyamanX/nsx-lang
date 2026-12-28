#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Binary E2E test suite for the -O0 1:1 Debug SystemVerilog declaration emitter (#118)."""
from __future__ import annotations

import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

WORKSPACE_ROOT = Path(__file__).resolve().parents[2]

THREE_LEVEL_CPU_NSX = """\
declare Rob {
    input alloc_valid;
    input alloc_tag[5];
    output commit_ready;
    output head_tag[5];
}
module Rob {
    reg head_ptr[4] = 4'h0;
    reg tail_ptr[4] = 4'h0;
    mem tag_cam[16][5];
    wire full_flag;

    full_flag = (tail_ptr + 4'h1) == head_ptr;
    if (alloc_valid & ~full_flag) {
        tag_cam[tail_ptr] := alloc_tag;
        tail_ptr := tail_ptr + 4'h1;
    }
    commit_ready = (head_ptr != tail_ptr);
    if (commit_ready) {
        head_ptr := head_ptr + 4'h1;
    }
    head_tag = tag_cam[head_ptr];
}

declare Core {
    input dispatch_en;
    input uop_tag[5];
    output wb_valid;
    output wb_tag[5];
}
module Core {
    Rob rob;
    wire core_issue_ok;
    reg retire_cnt[8] = 8'h00;

    core_issue_ok = dispatch_en;
    rob.alloc_valid = core_issue_ok;
    rob.alloc_tag = uop_tag;
    if (rob.commit_ready) {
        retire_cnt := retire_cnt + 8'h01;
    }
    wb_valid = rob.commit_ready;
    wb_tag = rob.head_tag ^ retire_cnt[4:0];
}

declare Top {
    input ext_valid;
    input ext_tag[5];
    output top_done;
    output top_tag[5];
}
module Top {
    Core core;
    core.dispatch_en = ext_valid;
    core.uop_tag = ext_tag;
    top_done = core.wb_valid;
    top_tag = core.wb_tag;
}
"""

FSM_STRUCT_CTRL_NSX = """\
struct BusFrame {
    opcode[3];
    addr[5];
    wdata[16];
};

declare CtrlEngine {
    input cmd_arg[16];
    output cmd_ret[16];
    output req_addr[8];
    input req_ack[8];
    inout pad_bus[8];
    inout pad_bit;
    input pad_oe;
    output status_vec[24];
    func_in exec_cmd(cmd_arg) : cmd_ret;
    func_out issue_bus(req_addr) : req_ack;
}
module CtrlEngine {
    BusFrame wire frame_comb;
    BusFrame reg frame_latched = {3'b101, 5'h12, 16'hCAFE};
    BusFrame wire frame_pipe[2];
    wire local_arg[16];
    wire local_out[16];
    wire notify_pulse;
    reg proc_seed_r[16] = 16'h0001;
    BusFrame reg proc_pkt_r = {3'b000, 5'h00, 16'h0000};
    mem scratch_ram[8][16];
    variable fold_tmp[16];
    func_self xform_word(local_arg) : local_out;
    func_self raise_notify();
    proc_name run_seed(proc_seed_r), run_frame(proc_pkt_r);
    state_name FSM_RESET, FSM_DECODE, FSM_COMMIT, FSM_TRAP;
    first_state FSM_DECODE;

    frame_comb.opcode = cmd_arg[15:13];
    frame_comb.addr = cmd_arg[12:8];
    frame_comb.wdata = cmd_arg;
    frame_pipe[0] = frame_comb;
    frame_pipe[1] = frame_latched;

    fold_tmp = 16#(cmd_arg[7:0]) + proc_seed_r;
    if (pad_oe) {
        pad_bus = fold_tmp[7:0];
        pad_bit = fold_tmp[0];
    }

    func xform_word {
        return (local_arg ^ 16'h55AA) + scratch_ram[local_arg[2:0]];
    }
    func raise_notify {
        notify_pulse = 1'b1;
    }
    func exec_cmd {
        raise_notify();
        run_seed(cmd_arg);
        return xform_word(cmd_arg) ^ issue_bus(cmd_arg[7:0]);
    }

    proc run_seed {
        run_frame(frame_comb);
    }
    proc run_frame {
        frame_latched := proc_pkt_r;
        finish;
    }

    state FSM_RESET {
        goto FSM_DECODE;
    }
    state FSM_DECODE {
        scratch_ram[frame_comb.addr[2:0]] := frame_comb.wdata;
        goto FSM_COMMIT;
    }
    state FSM_COMMIT {
        if (pad_bit) {
            goto FSM_TRAP;
        } else {
            goto FSM_DECODE;
        }
    }
    state FSM_TRAP {
        goto FSM_RESET;
    }

    status_vec = {frame_pipe[0].opcode, frame_pipe[1].addr, pad_bus, frame_latched.wdata[7:0]};
}
"""

HIER_SPECIAL_NSX = """\
declare ExtMacro {
    input addr[4];
    input din[8];
    output dout[8];
    inout io_pin;
}

declare RawClkBus interface {
    input sys_clk;
    input raw_in[4];
    output raw_out[4];
}
module RawClkBus {
    raw_out = raw_in ^ {4{sys_clk}};
}

declare SliceUnit {
    param_int W = 8;
    input lane_in[W];
    output lane_out[W];
}
module SliceUnit {
    reg stage_r[W] = 0;
    stage_r := lane_in;
    lane_out = stage_r;
}

declare ComplexFabric {
    input bus_in[16];
    output bus_out[16];
    inout ext_pin0, ext_pin1;
}
module ComplexFabric {
    ExtMacro ext_a, ext_b;
    RawClkBus ifc_bridge;
    SliceUnit lane[2];
    SliceUnit wide_slice(W=16);
    wire lane_0[8];

    ifc_bridge.sys_clk = bus_in[0];
    ifc_bridge.raw_in = bus_in[3:0];

    ext_a.addr = ifc_bridge.raw_out;
    ext_a.din = bus_in[7:0];
    ext_b.addr = bus_in[11:8];
    ext_b.din = bus_in[15:8];

    lane_0 = ext_a.dout;
    lane[0].lane_in = lane_0;
    lane[1].lane_in = ext_b.dout;
    wide_slice.lane_in = {lane[1].lane_out, lane[0].lane_out};
    bus_out = wide_slice.lane_out;
}
"""

SV_KEYWORD_COMPAT_NSX = """\
declare KeywordSub {
    input byte[8];
    output priority[8];
    func_in do(byte) : priority;
}
module KeywordSub {
    reg final[8] = 8'h11;
    wire unique[8];
    state_name logic, event;
    first_state logic;

    unique = byte ^ final;
    func do {
        final := unique;
        return unique;
    }
    state logic {
        goto event;
    }
    state event {
        goto logic;
    }
}

declare KeywordParent {
    input string[8];
    output chandle[8];
}
module KeywordParent {
    KeywordSub bit;
    chandle = bit.do(string);
}
"""

SYNTH_VS_SIM_NSX = """\
declare SimMonitor simulation {
    input probe[4];
    output seen;
}
module SimMonitor {
    seen = |probe;
}

declare SynthDut {
    input x[4];
    output y[4];
}
module SynthDut {
    SimMonitor used_mon;
    used_mon.probe = x;
    y = {x[3:1], used_mon.seen};
}

declare StandaloneBench simulation {
    output bench_done;
}
module StandaloneBench {
    SynthDut u_dut;
    reg tick[4] = 4'h0;
    tick := tick + 4'h1;
    u_dut.x = tick;
    bench_done = u_dut.y[0];
}
"""

Z_INIT_AND_TYPEDEF_SHADOW_NSX = """\
struct M {
    bits[8];
};

declare M {
    input din[8];
    output dout[8];
}
module M {
    wire M_2[8];
    M wire packet;
    M reg packet_z = 8'b1010zzzz;
    reg r_all_z[4] = 4'bzzzz;
    reg r_mix_z[8] = 8'b1010zzzz;
    reg r_fine_z[5] = 5'b1z01z;
    reg r_known[4] = 4'h5;

    M_2 = din;
    packet.bits = M_2 ^ packet_z.bits ^ {r_all_z, r_known};
    packet_z.bits := packet.bits ^ r_mix_z ^ {3'b000, r_fine_z};
    r_all_z := din[3:0];
    r_mix_z := din;
    r_fine_z := din[4:0];
    r_known := din[7:4];
    dout = packet.bits;
}
"""


def exec_tool(argv: list[str], *, cwd: Path | None = None) -> subprocess.CompletedProcess[str]:
    return subprocess.run(argv, cwd=cwd, capture_output=True, text=True)


def find_optional_exe(explicit: Path | None, name: str, sibling_ref: Path | None) -> Path | None:
    if explicit is not None and explicit.is_file():
        return explicit.resolve()
    suffix = ".exe" if os.name == "nt" else ""
    hit = shutil.which(name)
    if hit:
        return Path(hit).resolve()
    search_list = [WORKSPACE_ROOT / ".tools" / "circt" / "firtool-1.164.0" / "bin" / f"{name}{suffix}"]
    if sibling_ref is not None:
        search_list.insert(0, sibling_ref.resolve().parent / f"{name}{suffix}")
    for p in search_list:
        if p.is_file():
            return p.resolve()
    return None


def validate_sv_syntax(circt_verilog: Path | None, sv_file: Path, context: str) -> None:
    sv_body = sv_file.read_text(encoding="utf-8")
    for banned in ("ENABLE_INITIAL_REG_", "_RANDOM", "_GEN"):
        assert banned not in sv_body, f"forbidden FIRRTL artifact {banned!r} in {context}:\n{sv_body}"
    if circt_verilog is None:
        return
    proc = exec_tool([str(circt_verilog), "--parse-only", str(sv_file)])
    assert proc.returncode == 0, (
        f"circt-verilog --parse-only failed on {context} ({sv_file}):\n"
        f"stderr:\n{proc.stderr}\nSV:\n{sv_body}"
    )


def extract_module_slice(sv_text: str, mod_name: str) -> str:
    pattern = re.compile(
        rf"(?:\(\*\s*blackbox\s*\*\)\s*)?module\s+{re.escape(mod_name)}\b.*?endmodule",
        re.DOTALL,
    )
    match = pattern.search(sv_text)
    assert match is not None, f"module {mod_name!r} not found in:\n{sv_text}"
    return match.group(0)


def check_three_level_hierarchy(
    tool: Path, circt_verilog: Path | None, scratch: Path
) -> str:
    nsx_p = scratch / "cpu3.nsx"
    sv_p = scratch / "cpu3.debug.sv"
    nsx_p.write_text(THREE_LEVEL_CPU_NSX, encoding="utf-8", newline="\n")

    proc = exec_tool([str(tool), "--check", "-O0", "--emit-debug-sv-decl", str(sv_p), str(nsx_p)])
    assert proc.returncode == 0, proc.stderr
    validate_sv_syntax(circt_verilog, sv_p, "3-level hierarchy")

    sv_text = sv_p.read_text(encoding="utf-8")
    pos_rob = sv_text.index("module Rob ")
    pos_core = sv_text.index("module Core ")
    pos_top = sv_text.index("module Top ")
    assert pos_rob < pos_core < pos_top, "modules must be emitted leaf-first (Rob -> Core -> Top)"

    rob_blk = extract_module_slice(sv_text, "Rob")
    assert "input logic alloc_valid" in rob_blk
    assert "input logic [4:0] alloc_tag" in rob_blk
    assert "output logic commit_ready" in rob_blk
    assert "output logic [4:0] head_tag" in rob_blk
    assert "logic [3:0] head_ptr;" in rob_blk
    assert "logic [3:0] tail_ptr;" in rob_blk
    assert "logic [4:0] tag_cam [0:15];" in rob_blk
    assert "logic full_flag;" in rob_blk

    core_blk = extract_module_slice(sv_text, "Core")
    assert "Rob rob (" in core_blk
    assert ".alloc_valid(rob__alloc_valid)" in core_blk
    assert ".head_tag(rob__head_tag)" in core_blk
    assert ".m_clock(m_clock)" in core_blk
    assert ".p_reset(p_reset)" in core_blk
    assert "logic [7:0] retire_cnt;" in core_blk

    top_blk = extract_module_slice(sv_text, "Top")
    assert "Core core (" in top_blk
    assert ".dispatch_en(core__dispatch_en)" in top_blk

    # Stdout '-' emission and '--emit-debug-sv-decl=FILE' form must match identically
    eq_p = scratch / "cpu3.eq.sv"
    proc_eq = exec_tool([str(tool), "--check", f"--emit-debug-sv-decl={eq_p}", str(nsx_p)])
    assert proc_eq.returncode == 0, proc_eq.stderr
    assert eq_p.read_text(encoding="utf-8") == sv_text

    proc_dash = exec_tool([str(tool), "--check", "--emit-debug-sv-decl", "-", str(nsx_p)])
    assert proc_dash.returncode == 0, proc_dash.stderr
    assert proc_dash.stdout == sv_text
    return sv_text


def check_fsm_struct_and_control_ports(
    tool: Path, circt_verilog: Path | None, scratch: Path
) -> str:
    nsx_p = scratch / "fsm_struct.nsx"
    sv_p = scratch / "fsm_struct.debug.sv"
    nsx_p.write_text(FSM_STRUCT_CTRL_NSX, encoding="utf-8", newline="\n")

    proc = exec_tool([str(tool), "--check", "--debug", "--emit-debug-sv-decl", str(sv_p), str(nsx_p)])
    assert proc.returncode == 0, proc.stderr
    validate_sv_syntax(circt_verilog, sv_p, "fsm + struct + control ports")

    sv_text = sv_p.read_text(encoding="utf-8")
    assert "__m__" not in sv_text, f"struct members must not flatten to __m__:\n{sv_text}"

    # Verify typedef struct packed MSB-to-LSB member order: opcode [2:0], addr [4:0], wdata [15:0]
    struct_match = re.search(
        r"typedef\s+struct\s+packed\s*\{(.*?)\}\s*BusFrame\s*;",
        sv_text,
        re.DOTALL,
    )
    assert struct_match is not None, sv_text
    s_body = struct_match.group(1)
    i_op = s_body.index("logic [2:0] opcode;")
    i_ad = s_body.index("logic [4:0] addr;")
    i_wd = s_body.index("logic [15:0] wdata;")
    assert i_op < i_ad < i_wd, f"expected MSB-to-LSB order in BusFrame:\n{s_body}"

    eng_blk = extract_module_slice(sv_text, "CtrlEngine")
    # Ports: inout MUST be wire, scalar omits [0:0]
    assert "inout wire [7:0] pad_bus" in eng_blk
    assert "inout wire pad_bit" in eng_blk
    assert "input logic [15:0] cmd_arg" in eng_blk
    assert "output logic [15:0] cmd_ret" in eng_blk
    assert "input logic exec_cmd" in eng_blk
    assert "output logic issue_bus" in eng_blk

    # FSM typedef enum logic + enum-typed state variable
    enum_match = re.search(
        r"typedef\s+enum\s+logic\s*\[1:0\]\s*\{(.*?)\}\s*state_t\s*;",
        eng_blk,
        re.DOTALL,
    )
    assert enum_match is not None, eng_blk
    eb = enum_match.group(1)
    for idx, st_name in enumerate(("FSM_RESET", "FSM_DECODE", "FSM_COMMIT", "FSM_TRAP")):
        assert f"{st_name} = 2'd{idx}" in eb, eb
    vis = "/* verilator public_flat_rd */"
    assert f"state_t state {vis}; // init: FSM_DECODE" in eng_blk

    # Struct signals (scalar & array), memory, variable, func_self, proc_name
    assert f"BusFrame frame_comb {vis};" in eng_blk
    assert f"BusFrame frame_latched {vis};" in eng_blk
    assert f"BusFrame frame_pipe [0:1] {vis};" in eng_blk
    assert f"BusFrame proc_pkt_r {vis};" in eng_blk
    assert f"logic [15:0] scratch_ram [0:7] {vis};" in eng_blk
    assert f"logic [15:0] fold_tmp {vis};" in eng_blk
    assert f"logic xform_word {vis};" in eng_blk
    assert f"logic raise_notify {vis};" in eng_blk
    assert f"logic run_seed {vis};" in eng_blk
    assert f"logic run_frame {vis};" in eng_blk
    return sv_text


def check_specializations_arrays_interfaces_and_blackboxes(
    tool: Path, circt_verilog: Path | None, scratch: Path
) -> str:
    nsx_p = scratch / "fabric.nsx"
    sv_p = scratch / "fabric.debug.sv"
    nsx_p.write_text(HIER_SPECIAL_NSX, encoding="utf-8", newline="\n")

    proc = exec_tool(
        [
            str(tool),
            "--check",
            "--clock-name",
            "clk_main",
            "--reset-name",
            "rst_main",
            "--emit-debug-sv-decl",
            str(sv_p),
            str(nsx_p),
        ]
    )
    assert proc.returncode == 0, proc.stderr
    validate_sv_syntax(circt_verilog, sv_p, "specializations + arrays + interface + blackbox")

    sv_text = sv_p.read_text(encoding="utf-8")
    # External blackbox deduplicated: exactly one module ExtMacro definition with (* blackbox *)
    assert len(re.findall(r"\(\*\s*blackbox\s*\*\)\s*module\s+ExtMacro\b", sv_text)) == 1
    assert len(re.findall(r"\bmodule\s+ExtMacro\b", sv_text)) == 1
    ext_blk = extract_module_slice(sv_text, "ExtMacro")
    assert "inout wire io_pin" in ext_blk

    # Interface module must NOT get implicit clk_main / rst_main
    ifc_blk = extract_module_slice(sv_text, "RawClkBus")
    assert "clk_main" not in ifc_blk and "rst_main" not in ifc_blk
    assert "input logic sys_clk" in ifc_blk

    # Parameterized specializations: SliceUnit (W=8) and SliceUnit_W16 (W=16)
    su8_blk = extract_module_slice(sv_text, "SliceUnit")
    assert "input logic [7:0] lane_in" in su8_blk
    assert "input logic clk_main" in su8_blk and "input logic rst_main" in su8_blk

    su16_blk = extract_module_slice(sv_text, "SliceUnit_W16")
    assert "input logic [15:0] lane_in" in su16_blk

    # Instance array disambiguation when user wire 'lane_0' already exists in ComplexFabric
    fab_blk = extract_module_slice(sv_text, "ComplexFabric")
    assert "logic [7:0] lane_0;" in fab_blk
    assert "SliceUnit lane__0 (" in fab_blk
    assert "SliceUnit lane_1 (" in fab_blk
    assert "SliceUnit_W16 wide_slice (" in fab_blk
    assert "wire ext_a__io_pin;" in fab_blk
    assert "wire ext_b__io_pin;" in fab_blk
    return sv_text


def check_sv_keyword_escaping(
    tool: Path, circt_verilog: Path | None, scratch: Path
) -> str:
    nsx_p = scratch / "sv_kw.nsx"
    sv_p = scratch / "sv_kw.debug.sv"
    nsx_p.write_text(SV_KEYWORD_COMPAT_NSX, encoding="utf-8", newline="\n")

    proc = exec_tool(
        [str(tool), "--compat", "nsl", "--check", "--emit-debug-sv-decl", str(sv_p), str(nsx_p)]
    )
    assert proc.returncode == 0, proc.stderr
    validate_sv_syntax(circt_verilog, sv_p, "SystemVerilog keyword escaping")

    sv_text = sv_p.read_text(encoding="utf-8")
    for kw in ("byte", "priority", "do", "final", "unique", "logic", "event", "string", "chandle", "bit"):
        assert f"\\{kw} " in sv_text, f"expected escaped \\{kw}  in:\n{sv_text}"
    return sv_text


def check_z_init_comments_and_resolved_typedef_reservation(
    tool: Path, circt_verilog: Path | None, scratch: Path
) -> str:
    nsx_p = scratch / "z_typedef_shadow.nsx"
    sv_p = scratch / "z_typedef_shadow.debug.sv"
    nsx_p.write_text(Z_INIT_AND_TYPEDEF_SHADOW_NSX, encoding="utf-8", newline="\n")

    proc = exec_tool([str(tool), "--check", "--emit-debug-sv-decl", str(sv_p), str(nsx_p)])
    assert proc.returncode == 0, proc.stderr
    validate_sv_syntax(circt_verilog, sv_p, "Z init comments + resolved typedef reservation")

    sv_text = sv_p.read_text(encoding="utf-8")
    # Struct M collides with module M, so typedef is renamed to M_2
    assert re.search(
        r"typedef\s+struct\s+packed\s*\{\s*logic\s*\[7:0\]\s*bits;\s*\}\s*M_2\s*;",
        sv_text,
    ), sv_text

    m_blk = extract_module_slice(sv_text, "M")
    # Signal M_2 must NOT receive M_2 and shadow typedef M_2 inside module M
    assert "logic [7:0] M_2;" not in m_blk, m_blk
    assert "logic [7:0] M_2_2;" in m_blk, m_blk
    assert "M_2 packet;" in m_blk, m_blk

    # Z bits in initializers must be preserved accurately in comments
    assert "M_2 packet_z; // init: 8'b1010zzzz" in m_blk, m_blk
    assert "logic [3:0] r_all_z; // init: 4'bzzzz" in m_blk, m_blk
    assert "logic [7:0] r_mix_z; // init: 8'b1010zzzz" in m_blk, m_blk
    assert "logic [4:0] r_fine_z; // init: 5'b1z01z" in m_blk, m_blk
    assert "logic [3:0] r_known; // init: 4'h5" in m_blk, m_blk
    return sv_text


def check_target_filtering_and_error_guards(
    tool: Path,
    is_nsxc: bool,
    firtool: Path | None,
    circt_verilog: Path | None,
    scratch: Path,
) -> tuple[str | None, str]:
    nsx_p = scratch / "targets.nsx"
    nsx_p.write_text(SYNTH_VS_SIM_NSX, encoding="utf-8", newline="\n")

    sim_sv = scratch / "targets.sim.debug.sv"
    sim_cmd = [str(tool), "--target", "sim", "--emit-debug-sv-decl", str(sim_sv)]
    if is_nsxc:
        if firtool is not None:
            sim_cmd.extend(["--firtool", str(firtool), "--output", str(scratch / "targets.sim.full.sv")])
        else:
            sim_cmd.append("--check")
    sim_cmd.append(str(nsx_p))
    r_sim = exec_tool(sim_cmd)
    assert r_sim.returncode == 0, r_sim.stderr
    validate_sv_syntax(circt_verilog, sim_sv, "target sim")
    sim_txt = sim_sv.read_text(encoding="utf-8")
    assert "module SimMonitor " in sim_txt
    assert "module SynthDut " in sim_txt
    assert "module StandaloneBench " in sim_txt

    synth_txt: str | None = None
    if not is_nsxc or firtool is not None:
        synth_sv = scratch / "targets.synth.debug.sv"
        synth_cmd = [str(tool), "--target", "synth", "--emit-debug-sv-decl", str(synth_sv)]
        if is_nsxc:
            assert firtool is not None
            synth_cmd.extend(["--firtool", str(firtool), "--output", str(scratch / "targets.synth.full.sv")])
        synth_cmd.append(str(nsx_p))
        r_synth = exec_tool(synth_cmd)
        assert r_synth.returncode == 0, r_synth.stderr
        validate_sv_syntax(circt_verilog, synth_sv, "target synth")
        synth_txt = synth_sv.read_text(encoding="utf-8")
        assert "module SynthDut " in synth_txt
        assert "module SimMonitor " in synth_txt
        assert "module StandaloneBench " not in synth_txt

    # Sema failure must exit non-zero and never write output SV file
    bad_nsx = scratch / "invalid_sema.nsx"
    bad_sv = scratch / "should_not_exist.sv"
    bad_nsx.write_text(
        "declare BadMod { output q; }\nmodule BadMod { q = missing_wire; }\n",
        encoding="utf-8",
        newline="\n",
    )
    r_bad = exec_tool([str(tool), "--check", "--emit-debug-sv-decl", str(bad_sv), str(bad_nsx)])
    assert r_bad.returncode != 0 and not bad_sv.exists()

    # Empty path rejection
    r_empty = exec_tool([str(tool), "--check", "--emit-debug-sv-decl=", str(nsx_p)])
    assert r_empty.returncode != 0 and r_empty.stderr.strip()

    # Path collision checks against input, included header, readmem file, and sibling emit flags
    inc_file = scratch / "cfg.nh"
    inc_orig = "#define SEED_CONST 8'h42\n"
    inc_file.write_text(inc_orig, encoding="utf-8", newline="\n")

    hex_file = scratch / "table.hex"
    hex_orig = "11\n22\n"
    hex_file.write_text(hex_orig, encoding="utf-8", newline="\n")

    dep_nsx = scratch / "dep_mod.nsx"
    dep_orig = (
        '#include "cfg.nh"\n'
        "declare DepMod { input idx; output val[8]; }\n"
        "module DepMod {\n"
        "    mem lut[2][8];\n"
        '    _readmemh("table.hex", lut);\n'
        "    val = lut[idx] ^ SEED_CONST;\n"
        "}\n"
    )
    dep_nsx.write_text(dep_orig, encoding="utf-8", newline="\n")

    for protected, orig_content in (
        (dep_nsx, dep_orig),
        (inc_file, inc_orig),
        (hex_file, hex_orig),
    ):
        rc = exec_tool([str(tool), "--check", "--emit-debug-sv-decl", str(protected), str(dep_nsx)])
        assert rc.returncode != 0 and rc.stderr.strip()
        assert protected.read_text(encoding="utf-8") == orig_content

    collide_target = scratch / "dup_out.txt"
    for other_flag in ("--emit-structured-ir", "--emit-core-ir", "--emit-debug-map"):
        rc_f = exec_tool(
            [
                str(tool),
                "--check",
                other_flag,
                str(collide_target),
                "--emit-debug-sv-decl",
                str(collide_target),
                str(dep_nsx),
            ]
        )
        assert rc_f.returncode != 0 and rc_f.stderr.strip()

    for stdout_flag in ("--emit-structured-ir", "--emit-debug-map"):
        rc_s = exec_tool(
            [str(tool), "--check", stdout_flag, "-", "--emit-debug-sv-decl", "-", str(dep_nsx)]
        )
        assert rc_s.returncode != 0 and rc_s.stderr.strip()

    rc_pp = exec_tool([str(tool), "-E", "--emit-debug-sv-decl", str(collide_target), str(dep_nsx)])
    assert rc_pp.returncode != 0 and rc_pp.stderr.strip()

    if is_nsxc:
        rc_out = exec_tool(
            [
                str(tool),
                "--output",
                str(collide_target),
                "--emit-debug-sv-decl",
                str(collide_target),
                str(dep_nsx),
            ]
        )
        assert rc_out.returncode != 0 and rc_out.stderr.strip()

        # CLI-3.0-004: failing backend codegen (e.g. missing firtool) must preserve
        # an existing --emit-debug-sv-decl output file untouched and leave stdout clean.
        existing_decl = scratch / "existing_preserved.debug.sv"
        sentinel_text = "// SENTINEL: preserve on backend failure\nmodule Sentinel; endmodule\n"
        existing_decl.write_text(sentinel_text, encoding="utf-8", newline="\n")
        missing_firtool = scratch / "nonexistent_firtool_bin"
        failed_main_sv = scratch / "failed_backend_out.sv"
        rc_fail_be = exec_tool(
            [
                str(tool),
                "--emit-debug-sv-decl",
                str(existing_decl),
                "--firtool",
                str(missing_firtool),
                "--output",
                str(failed_main_sv),
                str(nsx_p),
            ]
        )
        assert rc_fail_be.returncode != 0, "expected failure with nonexistent --firtool"
        assert existing_decl.read_text(encoding="utf-8") == sentinel_text, (
            "existing --emit-debug-sv-decl file was modified despite compilation failure"
        )
        assert not failed_main_sv.exists()

        rc_fail_stdout = exec_tool(
            [
                str(tool),
                "--emit-debug-sv-decl",
                "-",
                "--firtool",
                str(missing_firtool),
                "--output",
                str(failed_main_sv),
                str(nsx_p),
            ]
        )
        assert rc_fail_stdout.returncode != 0
        assert rc_fail_stdout.stdout == "", (
            f"expected empty stdout on backend failure, got:\n{rc_fail_stdout.stdout}"
        )
    else:
        rc_fmt = exec_tool(
            [str(tool), "--format", "--emit-debug-sv-decl", str(collide_target), str(dep_nsx)]
        )
        assert rc_fmt.returncode != 0 and rc_fmt.stderr.strip()

    return synth_txt, sim_txt


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--standalone", type=Path, default=None)
    ap.add_argument("--nsxc", type=Path, default=None)
    ap.add_argument("--firtool", type=Path, default=None)
    ap.add_argument("--circt-verilog", type=Path, default=None)
    ap.add_argument("--allow-missing-standalone", action="store_true")
    args = ap.parse_args()

    runners: list[tuple[str, Path, bool]] = []
    if args.standalone is not None:
        if args.standalone.is_file():
            runners.append(("standalone", args.standalone.resolve(), False))
        elif not args.allow_missing_standalone:
            raise FileNotFoundError(f"missing standalone binary: {args.standalone}")
    if args.nsxc is not None:
        if not args.nsxc.is_file():
            raise FileNotFoundError(f"missing nsxc binary: {args.nsxc}")
        runners.append(("nsxc", args.nsxc.resolve(), True))
    assert runners, "supply --standalone and/or --nsxc"

    ref_bin = args.nsxc or args.standalone
    firtool = find_optional_exe(args.firtool, "firtool", ref_bin)
    circt_verilog = find_optional_exe(args.circt_verilog, "circt-verilog", ref_bin)

    outputs_by_runner: dict[str, tuple[str, str, str, str, str, str | None, str]] = {}
    with tempfile.TemporaryDirectory(prefix="nsx_dbg_sv_decl_") as tmp:
        root = Path(tmp)
        for name, exe, is_nsxc in runners:
            area = root / name
            area.mkdir()
            s1 = check_three_level_hierarchy(exe, circt_verilog, area)
            s2 = check_fsm_struct_and_control_ports(exe, circt_verilog, area)
            s3 = check_specializations_arrays_interfaces_and_blackboxes(
                exe, circt_verilog, area
            )
            s4 = check_sv_keyword_escaping(exe, circt_verilog, area)
            s5 = check_z_init_comments_and_resolved_typedef_reservation(
                exe, circt_verilog, area
            )
            s6_synth, s6_sim = check_target_filtering_and_error_guards(
                exe, is_nsxc, firtool, circt_verilog, area
            )
            outputs_by_runner[name] = (s1, s2, s3, s4, s5, s6_synth, s6_sim)

    if "standalone" in outputs_by_runner and "nsxc" in outputs_by_runner:
        st_out = outputs_by_runner["standalone"]
        nx_out = outputs_by_runner["nsxc"]
        for idx in range(5):
            assert st_out[idx] == nx_out[idx], f"byte-for-byte parity mismatch on case {idx}"
        if st_out[5] is not None and nx_out[5] is not None:
            assert st_out[5] == nx_out[5], "byte-for-byte parity mismatch on --target synth"
        if firtool is not None:
            assert st_out[6] == nx_out[6], "byte-for-byte parity mismatch on --target sim"

    checked_sv = f" (circt-verilog={circt_verilog})" if circt_verilog else " (no circt-verilog)"
    print(
        "DebugSVGen E2E passed for: "
        + ", ".join(nm for nm, _, _ in runners)
        + checked_sv
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
