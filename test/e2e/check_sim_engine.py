#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""E2E binary tests for CoreIR-native 4-state cycle simulator NSXSim (#163)."""
import argparse
from collections import Counter
import concurrent.futures
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

REPO_ROOT = Path(__file__).resolve().parents[2]
SPECS_TOOLS = REPO_ROOT / "specs" / "tools"
if str(SPECS_TOOLS) not in sys.path:
    sys.path.insert(0, str(SPECS_TOOLS))

from check import discover, events_match, matches, read_case  # noqa: E402
from nsx_adapter_common import (  # noqa: E402
    collect_file_package_flags,
    write_request_workspace,
)


def run_sim_bin(
    exe: Path,
    nsx_files: list[Path],
    extra_args: list[str] | None = None,
    cwd: Path | None = None,
) -> subprocess.CompletedProcess[str]:
    cmd = [str(exe), "--sim"]
    if extra_args:
        cmd.extend(extra_args)
    cmd.extend(str(f) for f in nsx_files)
    return subprocess.run(cmd, cwd=cwd, capture_output=True, text=True)


def check_four_state_and_inout(exe: Path, work: Path) -> None:
    src = work / "four_state.nsx"
    src.write_text(
        """\
declare FourStateDut {
    input sel;
    input a[4], b[4];
    input idx[3];
    input big_a[128], big_b[128];
    input drv_en;
    input drv_val[4];
    inout bus[4];
    output y_and[4], y_or[4], y_not[4], y_mux[4], y_rev[4];
    output y_bit, y_red_and, y_red_or, y_z_mux;
    output y_sext[6];
    output y_big[128];
    output bus_obs[4];
}
module FourStateDut {
    y_and = a & b;
    y_or = a | b;
    y_not = ~a;
    y_mux = if (sel) a else b;
    y_rev = a[0:3];
    y_bit = a[idx];
    y_red_and = &a;
    y_red_or = |a;
    y_z_mux = if (sel) 1'bz else 1'bz;
    y_sext = 6#(a);
    y_big = big_a + big_b;
    if (drv_en) bus = drv_val;
    bus_obs = bus;
}
""",
        encoding="utf-8",
    )
    stim = work / "four_state.stim"
    stim.write_text(
        """\
# Step 1: 4-state truth tables, ~z==x, x-mux merge, reverse slice, 128-bit add
drive sel=1'bx a=4'b10xz b=4'b1100 idx=3'd1 drv_en=0 bus=4'bzzzz
drive big_a=128'hFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFF big_b=128'd2
sample y_and y_or y_not y_mux y_rev y_bit y_red_and y_red_or y_z_mux y_sext y_big bus_obs

# Step 2: known bit-select OOB -> x, signed X-extension, tri-state bus drive & contention
drive sel=1 a=4'b1010 b=4'b0101 idx=3'd6 drv_en=1 drv_val=4'b1100 bus=4'b10zz
sample y_rev y_bit y_sext bus_obs
""",
        encoding="utf-8",
    )
    rep_path = work / "four_state.report.json"
    wave_vcd = work / "four_state.vcd"
    proc = run_sim_bin(
        exe,
        [src],
        [
            "--sim-stim",
            str(stim),
            "--sim-json",
            str(rep_path),
            "--sim-wave",
            str(wave_vcd),
        ],
    )
    assert proc.returncode == 0, f"four_state failed:\n{proc.stderr}"
    rep = json.loads(rep_path.read_text(encoding="utf-8"))
    assert rep["passed"] is True
    assert rep["stop_reason"] == "stimulus_done"
    s0, s1 = rep["scripted_samples"]

    # a=10xz, b=1100:
    # bit3: 1&1=1, 1|1=1, ~1=0, mux(x,1,1)=1
    # bit2: 0&1=0, 0|1=1, ~0=1, mux(x,0,1)=x
    # bit1: x&0=0, x|0=x, ~x=x, mux(x,x,0)=x
    # bit0: z&0=0, z|0=x, ~z=x, mux(x,z,0)=x
    assert s0["y_and"]["bin"] == "1000"
    assert s0["y_or"]["bin"] == "11xx"
    assert s0["y_not"]["bin"] == "01xx"
    assert s0["y_mux"]["bin"] == "1xxx"
    assert s0["y_rev"]["bin"] == "zx01"
    assert s0["y_bit"]["bin"] == "x"
    assert s0["y_red_and"]["bin"] == "0"
    assert s0["y_red_or"]["bin"] == "1"
    assert s0["y_z_mux"]["bin"] == "x"
    assert s0["y_sext"]["bin"] == "1110xz"
    assert s0["y_big"]["hex"] == "00000000000000000000000000000001"
    assert s0["bus_obs"]["bin"] == "zzzz"

    # Step 2: a=1010 -> rev=0101, idx=6 OOB -> x, 6#(1010) -> 111010
    # bus resolve(internal 1100, external 10zz) -> bit3:1&1=1, bit2:1 vs 0=x, bit1:0 vs z=0, bit0:0 vs z=0 -> 1x00
    assert s1["y_rev"]["bin"] == "0101"
    assert s1["y_bit"]["bin"] == "x"
    assert s1["y_sext"]["bin"] == "111010"
    assert s1["bus_obs"]["bin"] == "1x00"

    # 3. 4-state shifts preserve X and Z data bits when shift count is known (NSX-2.3-015)
    shift_src = work / "four_state_shift.nsx"
    shift_src.write_text(
        """\
declare FourStateShift {
    input a[4];
    input sh[3];
    output y_shl[4], y_shr[4];
}
module FourStateShift {
    y_shl = a << sh;
    y_shr = a >> sh;
}
""",
        encoding="utf-8",
    )
    shift_stim = work / "four_state_shift.stim"
    shift_stim.write_text(
        """\
drive a=4'b00x1 sh=3'd1
sample y_shl y_shr
drive a=4'b0z10 sh=3'd1
sample y_shl y_shr
drive a=4'b1z0x sh=3'd0
sample y_shl y_shr
drive a=4'b1z0x sh=3'd4
sample y_shl y_shr
drive a=4'b0101 sh=3'b00x
sample y_shl y_shr
drive a=4'b0101 sh=3'b0z0
sample y_shl y_shr
""",
        encoding="utf-8",
    )
    shift_rep = work / "four_state_shift.json"
    p_shift = run_sim_bin(
        exe, [shift_src], ["--sim-stim", str(shift_stim), "--sim-json", str(shift_rep)]
    )
    assert p_shift.returncode == 0, p_shift.stderr
    sh_s = json.loads(shift_rep.read_text(encoding="utf-8"))["scripted_samples"]
    assert sh_s[0]["y_shl"]["bin"] == "0x10"
    assert sh_s[0]["y_shr"]["bin"] == "000x"
    assert sh_s[1]["y_shl"]["bin"] == "z100"
    assert sh_s[1]["y_shr"]["bin"] == "00z1"
    assert sh_s[2]["y_shl"]["bin"] == "1z0x"
    assert sh_s[2]["y_shr"]["bin"] == "1z0x"
    assert sh_s[3]["y_shl"]["bin"] == "0000"
    assert sh_s[3]["y_shr"]["bin"] == "0000"
    assert sh_s[4]["y_shl"]["bin"] == "xxxx"
    assert sh_s[4]["y_shr"]["bin"] == "xxxx"
    assert sh_s[5]["y_shl"]["bin"] == "xxxx"
    assert sh_s[5]["y_shr"]["bin"] == "xxxx"


def check_reset_modes_and_readmem(exe: Path, work: Path) -> None:
    (work / "rom_init.hex").write_text("A5 3C 0F F0\n", encoding="utf-8")
    (work / "rom_bin.mem").write_text("1010 0101\n", encoding="utf-8")
    src = work / "reset_mem.nsx"
    src.write_text(
        """\
declare ResetMemDut simulation {
    input we;
    input raddr[3];
    input waddr[2], wdata[8];
    output q_reg[8], q_hex[8], q_bin[4], q_inline[8];
}
module ResetMemDut {
    reg r[8] = 8'h42;
    mem m_hex[4][8];
    mem m_bin[2][4];
    mem m_inline[2][8] = { 8'h12, 8'h34 };
    _init {
        _readmemh("rom_init.hex", m_hex);
        _readmemb("rom_bin.mem", m_bin);
    }
    if (we) {
        r := wdata;
        m_hex[waddr] := wdata;
        m_inline[waddr[0]] := wdata;
    }
    q_reg = r;
    q_hex = m_hex[raddr];
    q_bin = m_bin[raddr[0]];
    q_inline = m_inline[raddr[0]];
}
""",
        encoding="utf-8",
    )

    # 1. Async active-low reset: asserting reset_on immediately restores r=0x42 without tick,
    #    and invalidates all memories connected to reset (both _readmemh/_readmemb and inline)
    #    to all-X on re-reset after a normal tick (NSX-1.4-020).
    stim_async = work / "reset_async.stim"
    stim_async.write_text(
        """\
reset_on
sample q_reg
drive raddr=3'd1
sample q_hex q_bin q_inline
reset_off
drive we=1 waddr=2'd1 wdata=8'h99 raddr=3'd1
tick 1
drive we=0 raddr=3'd5
sample q_reg q_hex
drive raddr=3'd1
sample q_hex q_inline
reset_on
drive raddr=3'd1
sample q_reg q_hex q_bin q_inline
""",
        encoding="utf-8",
    )
    rep_async_p = work / "reset_async.json"
    p_async = run_sim_bin(
        exe,
        [src],
        [
            "--reset-polarity",
            "active-low",
            "--reset-mode",
            "async",
            "--sim-stim",
            str(stim_async),
            "--sim-json",
            str(rep_async_p),
        ],
        cwd=work,
    )
    assert p_async.returncode == 0, p_async.stderr
    samples_a = json.loads(rep_async_p.read_text(encoding="utf-8"))["scripted_samples"]
    assert samples_a[0]["q_reg"]["hex"] == "42"
    assert samples_a[1]["q_hex"]["hex"] == "3c"
    assert samples_a[1]["q_bin"]["bin"] == "0101"
    assert samples_a[1]["q_inline"]["hex"] == "34"
    assert samples_a[2]["q_reg"]["hex"] == "99"
    assert samples_a[2]["q_hex"]["bin"] == "xxxxxxxx"  # OOB raddr=5
    assert samples_a[3]["q_hex"]["hex"] == "99"
    assert samples_a[3]["q_inline"]["hex"] == "99"
    assert samples_a[4]["q_reg"]["hex"] == "42"  # immediate async reset
    assert samples_a[4]["q_hex"]["bin"] == "xxxxxxxx"  # NSX-1.4-020 re-reset invalidates _readmemh mem
    assert samples_a[4]["q_bin"]["bin"] == "xxxx"  # NSX-1.4-020 re-reset invalidates _readmemb mem
    assert samples_a[4]["q_inline"]["bin"] == "xxxxxxxx"  # NSX-1.4-020 re-reset invalidates inline mem

    # 2. Sync reset: reset_on does NOT change q_reg or memories until clock edge ticks!
    stim_sync = work / "reset_sync.stim"
    stim_sync.write_text(
        """\
reset_on
sample q_reg
tick 1
sample q_reg
reset_off
drive we=1 waddr=2'd0 wdata=8'h77 raddr=3'd0
tick 1
drive we=0
reset_on
sample q_reg q_hex
tick 1
sample q_reg q_hex q_bin q_inline
""",
        encoding="utf-8",
    )
    rep_sync_p = work / "reset_sync.json"
    p_sync = run_sim_bin(
        exe,
        [src],
        [
            "--reset-mode",
            "sync",
            "--sim-stim",
            str(stim_sync),
            "--sim-json",
            str(rep_sync_p),
        ],
        cwd=work,
    )
    assert p_sync.returncode == 0, p_sync.stderr
    samples_s = json.loads(rep_sync_p.read_text(encoding="utf-8"))["scripted_samples"]
    assert samples_s[0]["q_reg"]["hex"] == "00"
    assert samples_s[1]["q_reg"]["hex"] == "42"
    assert samples_s[2]["q_reg"]["hex"] == "77"  # held before sync clock edge!
    assert samples_s[2]["q_hex"]["hex"] == "77"  # held before sync clock edge!
    assert samples_s[3]["q_reg"]["hex"] == "42"  # reset on clock edge
    assert samples_s[3]["q_hex"]["bin"] == "xxxxxxxx"  # NSX-1.4-020 sync re-reset invalidates _readmemh
    assert samples_s[3]["q_bin"]["bin"] == "xxxx"
    assert samples_s[3]["q_inline"]["bin"] == "xxxxxxxx"

    # 3. Uninitialized ordinary registers start as all-X (NSX-1.4-006, NSX-6.1-014) AND
    #    accept enabled writes even while synchronous/asynchronous reset is active!
    #    Also verify resetless flattened interface child memory is NOT invalidated by parent reset.
    uninit_src = work / "uninit_and_resetless.nsx"
    uninit_src.write_text(
        """\
declare ResetlessChild interface {
    input m_clock, we, addr;
    input wdata[8];
    output rdata[8];
}
module ResetlessChild {
    mem cm[2][8] = { 8'hAA, 8'h55 };
    if (we) cm[addr] := wdata;
    rdata = cm[addr];
}
declare UninitRegDut simulation {
    input en;
    input d[4];
    input cwe, caddr;
    input cwdata[8];
    output q[4];
    output cq[8];
}
module UninitRegDut {
    reg r[4];
    ResetlessChild u;
    if (en) r := d;
    q = r;
    u.m_clock = m_clock;
    u.we = cwe;
    u.addr = caddr;
    u.wdata = cwdata;
    cq = u.rdata;
}
""",
        encoding="utf-8",
    )
    uninit_stim = work / "uninit_sync.stim"
    uninit_stim.write_text(
        """\
# Initial state before any write: q must be xxxx and persist across unwritten ticks
drive en=0 d=4'd0 cwe=0 caddr=0 cwdata=8'h00
sample q cq
tick 1
sample q cq
# Write 5 during normal operation, and write 8'hCC to resetless child mem
drive en=1 d=4'd5 cwe=1 caddr=0 cwdata=8'hCC
tick 1
drive en=0 cwe=0
sample q cq
# Assert sync reset WHILE writing 9 to uninitialized reg r: write MUST NOT be suppressed,
# and resetless child interface memory u.cm MUST NOT be invalidated by parent p_reset!
reset_on
drive en=1 d=4'd9
tick 1
sample q cq
""",
        encoding="utf-8",
    )
    uninit_rep = work / "uninit_sync.json"
    p_uninit = run_sim_bin(
        exe,
        [uninit_src],
        ["--reset-mode", "sync", "--sim-stim", str(uninit_stim), "--sim-json", str(uninit_rep)],
        cwd=work,
    )
    assert p_uninit.returncode == 0, p_uninit.stderr
    us = json.loads(uninit_rep.read_text(encoding="utf-8"))["scripted_samples"]
    assert us[0]["q"]["bin"] == "xxxx"
    assert us[0]["cq"]["hex"] == "aa"
    assert us[1]["q"]["bin"] == "xxxx"
    assert us[2]["q"]["uint"] == 5
    assert us[2]["cq"]["hex"] == "cc"
    assert us[3]["q"]["uint"] == 9
    assert us[3]["cq"]["hex"] == "cc"


def check_sim_tasks_and_runtime_hazards(exe: Path, work: Path) -> None:
    # 1. Exact Verilator parity on test/sim_runtime/tasks_init_time.nsx
    tasks_nsx = REPO_ROOT / "test" / "sim_runtime" / "tasks_init_time.nsx"
    rep_tasks = work / "tasks_init_time.json"
    p_tasks = run_sim_bin(
        exe,
        [tasks_nsx],
        ["--top", "TasksInitTime", "--sim-json", str(rep_tasks)],
    )
    assert p_tasks.returncode == 0, f"tasks_init_time failed:\n{p_tasks.stderr}"
    for needle in (
        "init_t=2 pre_cnt=10",
        "step2_t=3 post_cnt=11 rnd_ok=1",
        "INIT_DONE",
    ):
        assert needle in p_tasks.stdout, f"missing {needle!r} in {p_tasks.stdout!r}"
    rep_t = json.loads(rep_tasks.read_text(encoding="utf-8"))
    assert rep_t["stop_reason"] == "finish"
    assert rep_t["passed"] is True

    # 2. _monitor arming & post-edge / input-drive change tracking
    mon_nsx = work / "mon_multi.nsx"
    mon_nsx.write_text(
        """\
declare MonMulti {
    input en, d;
    input w[4];
    output q;
}
module MonMulti {
    q = d;
    if (en) _monitor("v=%b", d);
    if (en) _monitor("w=%0d", w);
}
""",
        encoding="utf-8",
    )
    mon_stim = work / "mon_multi.stim"
    mon_stim.write_text(
        """\
reset_on
tick 1
reset_off
drive en=0 d=0 w=4'd0
tick 1
drive en=1
tick 1
drive en=0
tick 1
drive d=1
tick 1
drive w=4'd5
tick 1
drive d=0
tick 1
""",
        encoding="utf-8",
    )
    p_mon = run_sim_bin(exe, [mon_nsx], ["--sim-stim", str(mon_stim)])
    assert p_mon.returncode == 0, p_mon.stderr
    mon_lines = [
        ln.strip()
        for ln in p_mon.stdout.splitlines()
        if ln.strip().startswith(("v=", "w="))
    ]
    assert mon_lines == ["v=0", "w=0", "v=1", "w=5", "v=0"], mon_lines

    # 2b. _monitor change detection compares argument Vec4 values, NOT rendered text (NSX-6.3-006):
    #     changing 16-bit v from 16'h0041 -> 16'h0141 must re-emit "A", while holding suppresses.
    mon_char_nsx = work / "mon_char_arg.nsx"
    mon_char_nsx.write_text(
        """\
declare MonCharArg {
    input en;
    input v[16];
    output y;
}
module MonCharArg {
    y = v[0];
    if (en) _monitor("c=%c", v);
}
""",
        encoding="utf-8",
    )
    mon_char_stim = work / "mon_char_arg.stim"
    mon_char_stim.write_text(
        """\
drive en=1 v=16'h0041
tick 1
# Hold identical 16'h0041 across active pre-edge and post-edge -> suppressed
tick 1
drive en=0 v=16'h0041
tick 1
# Change upper byte 16'h0041 -> 16'h0141 (both render as 'A') -> MUST emit!
drive v=16'h0141
# Hold 16'h0141 -> suppressed
tick 1
""",
        encoding="utf-8",
    )
    p_mon_char = run_sim_bin(exe, [mon_char_nsx], ["--sim-stim", str(mon_char_stim)])
    assert p_mon_char.returncode == 0, p_mon_char.stderr
    char_lines = [
        ln.strip() for ln in p_mon_char.stdout.splitlines() if ln.strip().startswith("c=")
    ]
    assert char_lines == ["c=A", "c=A"], char_lines

    # 3. _stop task must exit non-zero with stop_reason == "stop"
    stop_nsx = work / "stop_tb.nsx"
    stop_nsx.write_text(
        """\
declare StopTb simulation { output y; }
module StopTb {
    y = 1'b1;
    _init { _stop("STOP_TRIGGERED"); }
}
""",
        encoding="utf-8",
    )
    stop_rep = work / "stop_tb.json"
    p_stop = run_sim_bin(exe, [stop_nsx], ["--sim-json", str(stop_rep)])
    assert p_stop.returncode != 0
    assert "STOP_TRIGGERED" in p_stop.stdout
    assert json.loads(stop_rep.read_text(encoding="utf-8"))["stop_reason"] == "stop"

    # 3b. Input-driven clock edge (drive m_clock=1) MUST execute pre-edge simulation tasks
    #     (NSX-6.2-010) and charge state-advancing stimulus edges against --max-cycles!
    drv_stop_nsx = work / "drive_clk_stop.nsx"
    drv_stop_nsx.write_text(
        """\
declare DriveClkStop {
    output y;
}
module DriveClkStop {
    y = 1'b1;
    _stop("EDGE_STOP");
}
""",
        encoding="utf-8",
    )
    drv_stop_stim = work / "drive_clk_stop.stim"
    drv_stop_stim.write_text("drive m_clock=0\ndrive m_clock=1\n", encoding="utf-8")
    drv_stop_rep = work / "drive_clk_stop.json"
    p_drv_stop = run_sim_bin(
        exe,
        [drv_stop_nsx],
        ["--sim-stim", str(drv_stop_stim), "--sim-json", str(drv_stop_rep)],
    )
    assert p_drv_stop.returncode != 0
    assert "EDGE_STOP" in p_drv_stop.stdout
    drv_stop_j = json.loads(drv_stop_rep.read_text(encoding="utf-8"))
    assert drv_stop_j["stop_reason"] == "stop"
    assert drv_stop_j["cycles_executed"] == 1

    # 4. Register write conflict (NSX-3.2-018) & FSM transition conflict (NSX-4.3-015)
    reg_fsm_nsx = REPO_ROOT / "test" / "sim_runtime" / "reg_fsm_conflict.nsx"
    rf_stim = work / "reg_fsm.stim"
    rf_stim.write_text(
        """\
reset_on
drive c1=1 c2=1 go_s1=1 go_s2=1
tick 1
drive c1=0 c2=0 go_s1=0 go_s2=0
reset_off
drive s_same=1
tick 1
sample st_out
drive s_same=0 c1=1 c2=1
tick 1
sample r_out
drive c1=0 c2=0 go_s1=1 go_s2=1
tick 1
sample st_out
""",
        encoding="utf-8",
    )
    rf_rep_p = work / "reg_fsm.json"
    p_rf = run_sim_bin(
        exe,
        [reg_fsm_nsx],
        ["--sim-stim", str(rf_stim), "--sim-json", str(rf_rep_p)],
    )
    assert p_rf.returncode == 0, f"warnings must continue simulation:\n{p_rf.stderr}"
    assert p_rf.stderr.count("NSX runtime warning [NSX-3.2-018]") == 1, p_rf.stderr
    assert p_rf.stderr.count("NSX runtime warning [NSX-4.3-015]") == 1, p_rf.stderr
    rf_samples = json.loads(rf_rep_p.read_text(encoding="utf-8"))["scripted_samples"]
    assert rf_samples[0]["st_out"]["uint"] == 1
    assert rf_samples[1]["r_out"]["bin"] == "xxxx"
    # All state outputs 4'd0 (0000), 4'd1 (0001), 4'd2 (0010) share upper bits 00,
    # so X-mux merging (NSX-2.3-035) yields 4'b00xx while the 2-bit FSM state is 'xx'.
    assert rf_samples[2]["st_out"]["bin"] == "00xx"

    # 5. Memory write hazard (NSX-5.3-032): distinct/OOB ok, same valid address fatal
    mem_haz_nsx = REPO_ROOT / "test" / "sim_runtime" / "mem_hazard.nsx"
    mh_ok_stim = work / "mem_ok.stim"
    mh_ok_stim.write_text(
        """\
reset_on
tick 1
reset_off
drive we1=1 addr1=4'd1 data1=8'hAA we2=1 addr2=4'd2 data2=8'h55
tick 1
drive we1=0 we2=0 raddr=2'd1
sample rdata
drive raddr=2'd2
sample rdata
drive we1=1 addr1=4'd5 data1=8'h11 we2=1 addr2=4'd5 data2=8'h22
tick 1
""",
        encoding="utf-8",
    )
    mh_ok_rep = work / "mem_ok.json"
    p_mh_ok = run_sim_bin(
        exe,
        [mem_haz_nsx],
        ["--sim-stim", str(mh_ok_stim), "--sim-json", str(mh_ok_rep)],
    )
    assert p_mh_ok.returncode == 0, p_mh_ok.stderr
    mh_s = json.loads(mh_ok_rep.read_text(encoding="utf-8"))["scripted_samples"]
    assert mh_s[0]["rdata"]["hex"] == "aa"
    assert mh_s[1]["rdata"]["hex"] == "55"

    mh_bad_stim = work / "mem_bad.stim"
    mh_bad_stim.write_text(
        """\
reset_on
tick 1
reset_off
drive we1=1 addr1=4'd1 data1=8'hAA we2=1 addr2=4'd1 data2=8'hBB
tick 10
""",
        encoding="utf-8",
    )
    mh_bad_rep = work / "mem_bad.json"
    p_mh_bad = run_sim_bin(
        exe,
        [mem_haz_nsx],
        ["--sim-stim", str(mh_bad_stim), "--sim-json", str(mh_bad_rep)],
    )
    assert p_mh_bad.returncode != 0
    assert "NSX runtime error [NSX-5.3-032]: memory write hazard on 'm'" in p_mh_bad.stderr
    mh_bad_json = json.loads(mh_bad_rep.read_text(encoding="utf-8"))
    assert mh_bad_json["stop_reason"] == "mem_hazard"
    assert mh_bad_json["cycles_executed"] == 2

    # 6. Dual-memory hazard isolation: unrelated memory preserves pre-edge contents
    dual_mem_nsx = work / "dual_mem_haz.nsx"
    dual_mem_nsx.write_text(
        """\
declare DualMemHaz {
    input init_en, haz_en;
    output q_good[8], q_bad[8];
}
module DualMemHaz {
    mem m_good[2][8];
    mem m_bad[2][8];
    if (init_en) {
        m_good[1'd0] := 8'h5A;
        m_bad[1'd0] := 8'h33;
    }
    if (haz_en) {
        m_good[1'd0] := 8'h99;
        m_bad[1'd0] := 8'hAA;
    }
    if (haz_en & ~init_en) m_bad[1'd0] := 8'hBB;
    q_good = m_good[1'd0];
    q_bad = m_bad[1'd0];
}
""",
        encoding="utf-8",
    )
    dual_stim = work / "dual_mem_haz.stim"
    dual_stim.write_text(
        "reset_on\ntick 1\nreset_off\ndrive init_en=1 haz_en=0\ntick 1\n"
        "drive init_en=0 haz_en=1\ntick 1\nsample q_good q_bad\n",
        encoding="utf-8",
    )
    dual_rep = work / "dual_mem_haz.json"
    p_dual = run_sim_bin(
        exe, [dual_mem_nsx], ["--sim-stim", str(dual_stim), "--sim-json", str(dual_rep)]
    )
    assert p_dual.returncode != 0
    dual_data = json.loads(dual_rep.read_text(encoding="utf-8"))
    assert dual_data["final_samples"]["q_good"]["hex"] == "5a"
    assert dual_data["final_samples"]["q_bad"]["bin"] == "xxxxxxxx"

    # 7. >64-bit %c low-byte extraction, raw 0xFF UTF-8 safe JSON, huge %width guard, --sim-json -
    fmt_edge_nsx = work / "fmt_edge.nsx"
    fmt_edge_nsx.write_text(
        """\
declare FmtEdge simulation { output done_o; }
module FmtEdge {
    done_o = 1'b1;
    _init {
        _display("bigc=%c raw=%c huge=%99999999999999999999d",
                 128'h10000000000000000000000000000041, 8'hFF, 8'd7);
        _finish;
    }
}
""",
        encoding="utf-8",
    )
    fmt_wave_json = work / "fmt_edge.wave.json"
    p_fmt = run_sim_bin(
        exe, [fmt_edge_nsx], ["--sim-json", "-", "--sim-wave", str(fmt_wave_json)]
    )
    assert p_fmt.returncode == 0, p_fmt.stderr
    fmt_rep = json.loads(p_fmt.stdout)
    fmt_wj = json.loads(fmt_wave_json.read_text(encoding="utf-8"))
    assert "bigc=A raw=\xff huge=%99999999999999999999d" in fmt_rep["stdout"]
    assert fmt_wj["stdout"] == fmt_rep["stdout"]


def check_hierarchical_waveforms_and_cli_errors(exe: Path, work: Path) -> None:
    src = work / "hier_fsm.nsx"
    src.write_text(
        """\
declare Leaf {
    input x[4];
    output y[4];
}
module Leaf {
    reg tap[4] = 4'h0;
    tap := x + 4'd1;
    y = tap;
}
declare Mid {
    input din[4];
    output dout[4];
    func_in step(din);
}
module Mid {
    Leaf g;
    reg acc[4] = 4'h0;
    g.x = acc;
    dout = g.y;
    func step {
        acc := din;
    }
}
declare HierTop {
    input start, abort_conflict;
    input payload[4];
    output result[4];
}
module HierTop {
    Mid u;
    state_name IDLE, BUSY, DONE;
    first_state IDLE;
    result = u.dout;
    state IDLE {
        if (start) {
            u.step(payload);
            goto BUSY;
        }
    }
    state BUSY {
        if (abort_conflict) goto IDLE;
        goto DONE;
    }
    state DONE {
        goto IDLE;
    }
}
""",
        encoding="utf-8",
    )
    stim = work / "hier_fsm.stim"
    stim.write_text(
        """\
reset_on
tick 1
reset_off
drive start=1 payload=4'hA abort_conflict=0
tick 1
drive start=0 abort_conflict=0
tick 1
tick 1
drive start=1 payload=4'b10xz abort_conflict=0
tick 1
drive start=0 abort_conflict=1
tick 1
""",
        encoding="utf-8",
    )
    vcd_path = work / "hier.vcd"
    json_wave_path = work / "hier.wave.json"

    p_vcd = run_sim_bin(
        exe,
        [src],
        ["--top", "HierTop", "--sim-stim", str(stim), "--sim-wave", str(vcd_path)],
    )
    assert p_vcd.returncode == 0, p_vcd.stderr
    vcd_txt = vcd_path.read_text(encoding="utf-8")
    assert "$scope module HierTop $end" in vcd_txt
    assert "$scope module u $end" in vcd_txt
    assert "$scope module g $end" in vcd_txt
    assert "$var string 1 " in vcd_txt
    assert "sIDLE " in vcd_txt and "sBUSY " in vcd_txt and "sDONE " in vcd_txt
    assert "sX " in vcd_txt  # FSM conflict -> state X
    assert "b10xz " in vcd_txt  # 4-state X/Z vector recorded in VCD

    p_json = run_sim_bin(
        exe,
        [src],
        [
            "--top",
            "HierTop",
            "--sim-stim",
            str(stim),
            "--sim-wave",
            str(json_wave_path),
        ],
    )
    assert p_json.returncode == 0, p_json.stderr
    wj = json.loads(json_wave_path.read_text(encoding="utf-8"))
    assert wj["schema_version"] == "1.0"
    assert wj["module"] == "HierTop"
    sigs_by_disp = {s["display_name"]: s for s in wj["signals"]}
    assert "u.acc" in sigs_by_disp
    assert sigs_by_disp["u.acc"]["scope"] == ["HierTop", "u"]
    assert "u.g.tap" in sigs_by_disp
    assert sigs_by_disp["u.g.tap"]["scope"] == ["HierTop", "u", "g"]

    fsm_sigs = [s for s in wj["signals"] if s["kind"] == "fsm"]
    assert len(fsm_sigs) == 1
    assert fsm_sigs[0]["fsm_enum"] == ["IDLE", "BUSY", "DONE"]
    assert "IDLE" in fsm_sigs[0]["state_names"]
    assert "BUSY" in fsm_sigs[0]["state_names"]
    assert "DONE" in fsm_sigs[0]["state_names"]
    assert "X" in fsm_sigs[0]["state_names"]
    assert len(wj["control_activity"]) == wj["num_samples"]
    assert any(c["active_guards"] > 0 for c in wj["control_activity"])

    # Verify func_in + seq pipeline & fired_controls metadata
    pipe_nsx = work / "func_seq_pipe.nsx"
    pipe_nsx.write_text(
        """\
declare PipeSeq {
    input d[8];
    func_in go;
    output q[8];
}
module PipeSeq {
    reg a[8] = 8'd0, b[8] = 8'd0;
    q = b;
    func go seq {
        a := d;
        b := a;
    }
}
""",
        encoding="utf-8",
    )
    pipe_stim = work / "func_seq_pipe.stim"
    pipe_stim.write_text(
        """\
drive go=0 d=0
reset_on
tick 1
reset_off
drive go=1 d=165
tick 1
sample q
drive go=1 d=60
tick 1
sample q
drive go=0 d=0
tick 1
sample q
""",
        encoding="utf-8",
    )
    pipe_wave = work / "func_seq_pipe.wave.json"
    pipe_rep = work / "func_seq_pipe.rep.json"
    p_pipe = run_sim_bin(
        exe,
        [pipe_nsx],
        [
            "--sim-stim",
            str(pipe_stim),
            "--sim-wave",
            str(pipe_wave),
            "--sim-json",
            str(pipe_rep),
        ],
    )
    assert p_pipe.returncode == 0, p_pipe.stderr
    ps = json.loads(pipe_rep.read_text(encoding="utf-8"))["scripted_samples"]
    assert [s["q"]["uint"] for s in ps] == [0, 165, 60]
    pw = json.loads(pipe_wave.read_text(encoding="utf-8"))
    assert any(s["is_control"] and len(s["fired_cycles"]) > 0 for s in pw["signals"])
    assert any(len(c["fired_controls"]) > 0 for c in pw["control_activity"])

    # Derived child clock driven by parent divider register (NSX-6.1-005)
    clk_div_nsx = work / "clk_div_child.nsx"
    clk_div_nsx.write_text(
        """\
declare ChildClkCnt interface {
    input m_clock, p_reset;
    output cnt[4];
}
module ChildClkCnt {
    reg c[4] = 4'd0;
    c := c + 4'd1;
    cnt = c;
}
declare ParentClkDiv {
    output div_clk;
    output child_cnt[4];
}
module ParentClkDiv {
    reg div_r = 1'b0;
    ChildClkCnt u;
    div_r := ~div_r;
    u.m_clock = div_r;
    u.p_reset = p_reset;
    div_clk = div_r;
    child_cnt = u.cnt;
}
""",
        encoding="utf-8",
    )
    clk_div_stim = work / "clk_div_child.stim"
    clk_div_stim.write_text(
        "reset_on\ntick 1\nreset_off\n"
        "tick 1\nsample div_clk child_cnt\n"
        "tick 1\nsample div_clk child_cnt\n"
        "tick 1\nsample div_clk child_cnt\n"
        "tick 1\nsample div_clk child_cnt\n",
        encoding="utf-8",
    )
    clk_div_rep = work / "clk_div_child.json"
    p_cdiv = run_sim_bin(
        exe,
        [clk_div_nsx],
        ["--top", "ParentClkDiv", "--sim-stim", str(clk_div_stim), "--sim-json", str(clk_div_rep)],
    )
    assert p_cdiv.returncode == 0, p_cdiv.stderr
    cdiv_s = json.loads(clk_div_rep.read_text(encoding="utf-8"))["scripted_samples"]
    assert [(s["div_clk"]["uint"], s["child_cnt"]["uint"]) for s in cdiv_s] == [
        (1, 1),
        (0, 1),
        (1, 2),
        (0, 2),
    ]

    # Reject unmodeled external interface instance & verify --sim + --emit-smt2 coexistence
    ext_ifc_nsx = work / "ext_ifc_unmodeled.nsx"
    ext_ifc_nsx.write_text(
        "declare UnmodeledBox interface { input a[4]; output y[4]; }\n"
        "declare TopWithExt { input x[4]; output z[4]; }\n"
        "module TopWithExt { UnmodeledBox bx; bx.a = x; z = bx.y; }\n",
        encoding="utf-8",
    )
    p_ext = run_sim_bin(exe, [ext_ifc_nsx], ["--top", "TopWithExt"])
    assert p_ext.returncode != 0
    assert "external interface instance 'bx'" in p_ext.stderr

    smt_combo_out = work / "combo_sim.smt2"
    disp_smt_nsx = work / "disp_with_smt.nsx"
    disp_smt_nsx.write_text(
        """\
declare DispSmt simulation { output y; }
module DispSmt {
    y = 1'b1;
    _init {
        _display("VISIBLE_WITH_FILE_SMT");
        _finish;
    }
}
""",
        encoding="utf-8",
    )
    p_combo = run_sim_bin(
        exe, [disp_smt_nsx], ["--max-cycles", "5", "--emit-smt2", str(smt_combo_out)]
    )
    assert p_combo.returncode == 0, p_combo.stderr
    assert "VISIBLE_WITH_FILE_SMT" in p_combo.stdout
    assert smt_combo_out.is_file() and "(set-logic QF_ABV)" in smt_combo_out.read_text(encoding="utf-8")

    # --sim --emit-smt2 - must write SMT-LIB2 cleanly to stdout (never creating a literal '-' file)
    dash_dir = work / "smt_dash_cwd"
    dash_dir.mkdir(parents=True, exist_ok=True)
    p_smt_stdout = run_sim_bin(
        exe, [disp_smt_nsx], ["--max-cycles", "5", "--emit-smt2", "-"], cwd=dash_dir
    )
    assert p_smt_stdout.returncode == 0, p_smt_stdout.stderr
    assert "(set-logic QF_ABV)" in p_smt_stdout.stdout
    assert "VISIBLE_WITH_FILE_SMT" not in p_smt_stdout.stdout
    assert not (dash_dir / "-").exists()

    # Reject conflicting output destinations upfront (--sim-wave vs --wave, symlinks, duplicate '-')
    same_vcd = work / "same_conflict.vcd"
    same_vcd.write_text("KEEP_PREEXISTING_VCD\n", encoding="utf-8")
    p_conflict = run_sim_bin(
        exe,
        [pipe_nsx],
        ["--max-cycles", "2", "--sim-wave", str(same_vcd), "--verify", "--wave", str(same_vcd)],
    )
    assert p_conflict.returncode != 0
    assert "conflicting output destination" in p_conflict.stderr
    assert same_vcd.is_file() and same_vcd.read_text(encoding="utf-8") == "KEEP_PREEXISTING_VCD\n"

    if os.name != "nt":
        dangling_target = work / "dangling_target.vcd"
        dangling_link = work / "dangling_link.vcd"
        dangling_link.symlink_to(dangling_target)
        p_sym_conflict = run_sim_bin(
            exe,
            [pipe_nsx],
            ["--max-cycles", "2", "--sim-wave", str(dangling_link), "--verify", "--wave", str(dangling_target)],
        )
        assert p_sym_conflict.returncode != 0
        assert "conflicting output destination" in p_sym_conflict.stderr
        assert not dangling_target.exists()

    p_dash_conflict = run_sim_bin(
        exe,
        [pipe_nsx],
        ["--max-cycles", "2", "--sim-json", "-", "--emit-smt2", "-"],
    )
    assert p_dash_conflict.returncode != 0
    assert "conflicting output destination" in p_dash_conflict.stderr

    # Enforce --max-cycles across auto reset, stimulus tick loops, AND input-driven clock edges
    zero_rep = work / "zero_budget.json"
    assert run_sim_bin(exe, [pipe_nsx], ["--max-cycles", "0", "--sim-json", str(zero_rep)]).returncode == 0
    zj = json.loads(zero_rep.read_text(encoding="utf-8"))
    assert zj["stop_reason"] == "max_cycles" and zj["cycles_executed"] == 0

    cap_stim = work / "cap_budget.stim"
    cap_stim.write_text("tick 25\n", encoding="utf-8")
    cap_rep = work / "cap_budget.json"
    assert run_sim_bin(
        exe, [pipe_nsx], ["--max-cycles", "3", "--sim-stim", str(cap_stim), "--sim-json", str(cap_rep)]
    ).returncode == 0
    cj = json.loads(cap_rep.read_text(encoding="utf-8"))
    assert cj["stop_reason"] == "max_cycles" and cj["cycles_executed"] == 3

    drv_clk_stim = work / "drv_clk_budget.stim"
    drv_clk_stim.write_text(
        "reset_on\ndrive m_clock=0 go=1 d=8'd10\ndrive m_clock=1\nreset_off\n"
        + "drive m_clock=0 go=1 d=8'd77\ndrive m_clock=1\n" * 8
        + "sample q\n",
        encoding="utf-8",
    )
    drv_clk_rep = work / "drv_clk_budget.json"
    assert run_sim_bin(
        exe,
        [pipe_nsx],
        ["--max-cycles", "3", "--sim-stim", str(drv_clk_stim), "--sim-json", str(drv_clk_rep)],
    ).returncode == 0
    dcj = json.loads(drv_clk_rep.read_text(encoding="utf-8"))
    assert dcj["stop_reason"] == "max_cycles"
    assert dcj["cycles_executed"] == 3
    assert dcj["scripted_samples"][0]["q"]["uint"] == 77

    # CLI & stimulus tick validation errors
    bad_ext = run_sim_bin(exe, [src], ["--sim-wave", str(work / "bad.txt")])
    assert bad_ext.returncode != 0
    for bad_flag, bad_val in (
        ("--max-cycles", "notanumber"),
        ("--max-cycles", "-1"),
        ("--reset-cycles", "+2"),
        ("--max-cycles", "99999999999999999999999999999"),
    ):
        assert run_sim_bin(exe, [src], [bad_flag, bad_val]).returncode != 0
    for idx_bad, bad_line in enumerate(
        ("unknown_directive 123\n", "tick -1\n", "tick 2 trailing\n", "tick 99999999999999999999999999\n")
    ):
        bad_stim = work / f"bad_{idx_bad}.stim"
        bad_stim.write_text(bad_line, encoding="utf-8")
        assert run_sim_bin(exe, [src], ["--sim-stim", str(bad_stim)]).returncode != 0


def resolve_firtool(explicit: Path | None, nsxc_exe: Path | None) -> Path | None:
    if explicit is not None:
        assert explicit.is_file(), f"Missing --firtool binary: {explicit}"
        return explicit.resolve()
    if nsxc_exe is not None:
        exe_name = "firtool.exe" if os.name == "nt" else "firtool"
        sibling = nsxc_exe.parent / exe_name
        if sibling.is_file() and os.access(sibling, os.X_OK):
            return sibling.resolve()
    found = shutil.which("firtool")
    return Path(found).resolve() if found else None


def check_round3_regressions(
    exe: Path, work: Path, firtool_bin: Path | None
) -> None:
    is_nsxc = exe.name.startswith("nsxc")

    # 1. Symlink prefix with '..' (link -> real/inner, link/../out.json == real/out.json != ./out.json)
    #    and discard device (os.devnull) exemption + standalone -E --diagnostics-json -
    simple_nsx = work / "simple_r3.nsx"
    simple_nsx.write_text(
        """\
declare SimpleR3 {
    input d[4];
    output q[4];
}
module SimpleR3 {
    reg r[4] = 4'd0;
    r := d;
    q = r;
    if (~p_reset) {
        _display("SIM_TASK_ONLY_BANNER");
        _finish;
    }
}
declare SimpleR3SimOnly simulation {
    output done_o;
}
module SimpleR3SimOnly {
    SimpleR3 dut;
    dut.d = 4'hA;
    done_o = |dut.q;
}
""",
        encoding="utf-8",
    )

    if os.name != "nt":
        sym_dir = work / "symlink_dotdot"
        (sym_dir / "real" / "inner").mkdir(parents=True, exist_ok=True)
        link_p = sym_dir / "link"
        link_p.symlink_to(Path("real") / "inner")
        # link/../out.json resolves to real/out.json, which is distinct from ./out.json
        p_distinct = run_sim_bin(
            exe,
            [simple_nsx],
            [
                "--max-cycles",
                "2",
                "--sim-wave",
                str(Path("link") / ".." / "out.json"),
                "--sim-json",
                "out.json",
            ],
            cwd=sym_dir,
        )
        assert p_distinct.returncode == 0, p_distinct.stderr
        assert (sym_dir / "real" / "out.json").is_file()
        assert (sym_dir / "out.json").is_file()

        # link/../same.json and real/same.json DO resolve to the same file and must be rejected
        p_same_real = run_sim_bin(
            exe,
            [simple_nsx],
            [
                "--max-cycles",
                "2",
                "--sim-wave",
                str(Path("link") / ".." / "same.json"),
                "--sim-json",
                str(Path("real") / "same.json"),
            ],
            cwd=sym_dir,
        )
        assert p_same_real.returncode != 0
        assert "conflicting output destination" in p_same_real.stderr

    # Multiple outputs discarded to os.devnull (/dev/null or nul) must succeed
    p_devnull = subprocess.run(
        [
            str(exe),
            "--check",
            "--emit-core-ir",
            os.devnull,
            "--diagnostics-json",
            os.devnull,
            str(simple_nsx),
        ],
        capture_output=True,
        text=True,
    )
    assert p_devnull.returncode == 0, p_devnull.stderr

    if not is_nsxc:
        # Standalone -E with --diagnostics-json - must not be rejected
        p_pp = subprocess.run(
            [str(exe), "-E", "--diagnostics-json", "-", str(simple_nsx)],
            capture_output=True,
            text=True,
        )
        assert p_pp.returncode == 0, p_pp.stderr
        assert "module SimpleR3" in p_pp.stdout
        # Non-sim / non-verify sequential '-' outputs continue to work in standalone
        p_seq_dash = subprocess.run(
            [
                str(exe),
                "--check",
                "--emit-core-ir",
                "-",
                "--diagnostics-json",
                "-",
                str(simple_nsx),
            ],
            capture_output=True,
            text=True,
        )
        assert p_seq_dash.returncode == 0, p_seq_dash.stderr

    # 2. Child-clocked _time counter & sim_tasks clock_signal serialization
    child_time_nsx = work / "child_time_clk.nsx"
    child_time_nsx.write_text(
        """\
declare SimTimeProbe simulation {
    input en;
    output t_low[8];
}
module SimTimeProbe {
    t_low = _time[7:0];
    if (en) _display("ct=%d", _time);
}
declare ChildTimeIfc interface {
    input m_clock, p_reset, en;
    output t_low[8];
}
module ChildTimeIfc {
    SimTimeProbe pr;
    pr.en = en;
    t_low = pr.t_low;
}
declare ParentTimeDiv simulation {
    input en;
    output top_t[8], child_t[8];
}
module ParentTimeDiv {
    reg div_r = 1'b0;
    ChildTimeIfc u;
    div_r := ~div_r;
    u.m_clock = div_r;
    u.p_reset = p_reset;
    u.en = en;
    top_t = _time[7:0];
    child_t = u.t_low;
}
""",
        encoding="utf-8",
    )
    ct_stim = work / "child_time_clk.stim"
    ct_stim.write_text(
        "drive en=0\nreset_on\ntick 1\nreset_off\ndrive en=1\n"
        "tick 1\nsample top_t child_t\n"
        "tick 1\nsample top_t child_t\n"
        "tick 1\nsample top_t child_t\n"
        "tick 1\nsample top_t child_t\n",
        encoding="utf-8",
    )
    ct_rep = work / "child_time_clk.rep.json"
    ct_core = work / "child_time_clk.core.json"
    p_ct = run_sim_bin(
        exe,
        [child_time_nsx],
        [
            "--target",
            "sim",
            "--top",
            "ParentTimeDiv",
            "--emit-core-ir",
            str(ct_core),
            "--sim-stim",
            str(ct_stim),
            "--sim-json",
            str(ct_rep),
        ],
    )
    assert p_ct.returncode == 0, p_ct.stderr
    ct_data = json.loads(ct_rep.read_text(encoding="utf-8"))
    # Reset tick pulsed m_clock once (top_t=1) while div_r stayed 0 (child_t=0).
    # Subsequent 4 top ticks toggle div_r: 0->1 (child edge #1: prints 0, child_t->1),
    # 1->0 (no child edge, child_t=1), 0->1 (child edge #2: prints 1, child_t->2), 1->0.
    assert [(s["top_t"]["uint"], s["child_t"]["uint"]) for s in ct_data["scripted_samples"]] == [
        (2, 1),
        (3, 1),
        (4, 2),
        (5, 2),
    ]
    ct_disp = [ev["text"].strip() for ev in ct_data["events"] if ev["kind"] == "display"]
    assert ct_disp == ["ct=0", "ct=1"], f"unexpected child _time displays: {ct_disp}"
    ct_core_json = json.loads(ct_core.read_text(encoding="utf-8"))
    assert ct_core_json["sim_tasks"][0]["clock_signal"] == "u__m_clock"

    if is_nsxc and firtool_bin is not None:
        ct_sv = work / "child_time_sim.sv"
        p_ct_sv = subprocess.run(
            [
                str(exe),
                "--firtool",
                str(firtool_bin),
                "--target",
                "sim",
                "--top",
                "ParentTimeDiv",
                "--output",
                str(ct_sv),
                str(child_time_nsx),
            ],
            capture_output=True,
            text=True,
        )
        assert p_ct_sv.returncode == 0, p_ct_sv.stderr
        ct_sv_txt = ct_sv.read_text(encoding="utf-8")
        assert "$display" in ct_sv_txt
        assert "posedge div_r" in ct_sv_txt or "posedge u__m_clock" in ct_sv_txt

    # 3. 3-level dependent asynchronous reset propagation before scripted sample
    chain_nsx = work / "async_rst_chain.nsx"
    chain_nsx.write_text(
        """\
declare RstLeaf interface {
    input m_clock, p_reset;
    output q[4];
}
module RstLeaf {
    reg r[4] = 4'd5;
    q = r;
}
declare RstMid interface {
    input m_clock, p_reset;
    output q[4];
}
module RstMid {
    reg mr = 1'b1;
    RstLeaf leaf;
    leaf.m_clock = m_clock;
    leaf.p_reset = mr;
    q = leaf.q;
}
declare RstParent {
    output q[4];
}
module RstParent {
    reg pr = 1'b1;
    RstMid mid;
    mid.m_clock = m_clock;
    mid.p_reset = pr;
    q = mid.q;
}
""",
        encoding="utf-8",
    )
    chain_stim = work / "async_rst_chain.stim"
    chain_stim.write_text("sample q\nreset_on\nsample q\n", encoding="utf-8")
    chain_rep = work / "async_rst_chain.json"
    p_chain = run_sim_bin(
        exe,
        [chain_nsx],
        ["--top", "RstParent", "--sim-stim", str(chain_stim), "--sim-json", str(chain_rep)],
    )
    assert p_chain.returncode == 0, p_chain.stderr
    chain_s = json.loads(chain_rep.read_text(encoding="utf-8"))["scripted_samples"]
    assert [s["q"]["uint"] for s in chain_s] == [0, 5]

    # 4. Input-driven child-only clock edges preserve m_clock=0 in JSON & VCD waveforms
    c_only_nsx = work / "child_only_edge.nsx"
    c_only_nsx.write_text(
        """\
declare ChildOnlyCnt interface {
    input m_clock, p_reset;
    output cnt[4];
}
module ChildOnlyCnt {
    reg c[4] = 4'd0;
    c := c + 4'd1;
    cnt = c;
}
declare TopChildOnly {
    input child_clock;
    output cnt[4];
}
module TopChildOnly {
    ChildOnlyCnt u;
    u.m_clock = child_clock;
    u.p_reset = p_reset;
    cnt = u.cnt;
}
""",
        encoding="utf-8",
    )
    c_only_stim = work / "child_only_edge.stim"
    c_only_stim.write_text(
        "reset_on\nreset_off\n"
        "drive child_clock=0\ndrive child_clock=1\n"
        "drive child_clock=0\ndrive child_clock=1\n"
        "sample cnt\n",
        encoding="utf-8",
    )
    c_only_wj = work / "child_only_edge.wave.json"
    c_only_vcd = work / "child_only_edge.vcd"
    c_only_rep = work / "child_only_edge.rep.json"
    p_co_j = run_sim_bin(
        exe,
        [c_only_nsx],
        [
            "--top",
            "TopChildOnly",
            "--sim-stim",
            str(c_only_stim),
            "--sim-wave",
            str(c_only_wj),
            "--sim-json",
            str(c_only_rep),
        ],
    )
    assert p_co_j.returncode == 0, p_co_j.stderr
    co_rep = json.loads(c_only_rep.read_text(encoding="utf-8"))
    assert co_rep["scripted_samples"][0]["cnt"]["uint"] == 2
    co_wj = json.loads(c_only_wj.read_text(encoding="utf-8"))
    co_sigs = {s["name"]: s for s in co_wj["signals"]}
    assert all(v == "0" for v in co_sigs["m_clock"]["values_bin"]), co_sigs["m_clock"]

    p_co_vcd = run_sim_bin(
        exe,
        [c_only_nsx],
        ["--top", "TopChildOnly", "--sim-stim", str(c_only_stim), "--sim-wave", str(c_only_vcd)],
    )
    assert p_co_vcd.returncode == 0, p_co_vcd.stderr
    vcd_lines = c_only_vcd.read_text(encoding="utf-8").splitlines()
    mclk_code = None
    for ln in vcd_lines:
        parts = ln.split()
        if len(parts) >= 5 and parts[0] == "$var" and parts[4] == "m_clock":
            mclk_code = parts[3]
            break
    assert mclk_code is not None, "m_clock VCD var declaration not found"
    assert f"1{mclk_code}" not in vcd_lines, f"m_clock falsely pulsed to 1 in VCD:\n{vcd_lines}"
    assert f"0{mclk_code}" in vcd_lines

    # 5. nsxc --sim --output hw.sv (without explicit --target) keeps hw.sv synthesis-clean
    if is_nsxc and firtool_bin is not None:
        hw_sv = work / "synth_clean.sv"
        sim_rep = work / "synth_clean.sim.json"
        p_both = subprocess.run(
            [
                str(exe),
                "--firtool",
                str(firtool_bin),
                "--sim",
                "--max-cycles",
                "5",
                "--sim-json",
                str(sim_rep),
                "--output",
                str(hw_sv),
                str(simple_nsx),
            ],
            capture_output=True,
            text=True,
        )
        assert p_both.returncode == 0, p_both.stderr
        hw_txt = hw_sv.read_text(encoding="utf-8")
        assert "module SimpleR3" in hw_txt
        assert "SimpleR3SimOnly" not in hw_txt
        assert "$display" not in hw_txt and "$finish" not in hw_txt
        assert "SIM_TASK_ONLY_BANNER" not in hw_txt
        both_rep = json.loads(sim_rep.read_text(encoding="utf-8"))
        assert "SIM_TASK_ONLY_BANNER" in both_rep["stdout"]
        assert both_rep["stop_reason"] == "finish"


def check_round4_regressions(exe: Path, work: Path) -> None:
    is_nsxc = exe.name.startswith("nsxc")

    # 1. _stop followed by _finish (and trailing _display) in the same task batch:
    #    must halt the batch at _stop, preserve stop_reason == "stop", passed == False,
    #    and exit non-zero without allowing _finish to overwrite abnormal termination.
    stop_fin_nsx = work / "stop_then_finish.nsx"
    stop_fin_nsx.write_text(
        """\
declare StopThenFinish simulation {
    input go;
    output q;
}
module StopThenFinish {
    q = go;
    if (go) {
        _display("BEFORE_STOP");
        _stop("HALT_NOW");
        _finish("LATE_FINISH");
        _display("AFTER_FINISH");
    }
}
""",
        encoding="utf-8",
    )
    stop_fin_stim = work / "stop_then_finish.stim"
    stop_fin_stim.write_text(
        "drive go=0\ntick 1\ndrive go=1\ntick 1\ntick 1\n",
        encoding="utf-8",
    )
    stop_fin_rep = work / "stop_then_finish.rep.json"
    p_sf = run_sim_bin(
        exe,
        [stop_fin_nsx],
        ["--sim-stim", str(stop_fin_stim), "--sim-json", str(stop_fin_rep)],
    )
    assert p_sf.returncode != 0, "Expected non-zero exit when _stop fires before _finish"
    sf_data = json.loads(stop_fin_rep.read_text(encoding="utf-8"))
    assert sf_data["passed"] is False, sf_data
    assert sf_data["stop_reason"] == "stop", sf_data
    assert "BEFORE_STOP" in sf_data["stdout"]
    assert "HALT_NOW" in sf_data["stdout"]
    assert "LATE_FINISH" not in sf_data["stdout"], sf_data["stdout"]
    assert "AFTER_FINISH" not in sf_data["stdout"], sf_data["stdout"]
    assert [ev["kind"] for ev in sf_data["events"]] == ["display", "stop"], sf_data["events"]

    # 2. Per-memory normal-operation tracking independent of unrelated child resets:
    #    writing 0x55 to parent memory while child stays in reset must still mark
    #    parent memory as having run a normal tick so later parent reset invalidates
    #    parent memory to X (both async and sync), while child memory held in reset
    #    with zero normal ticks preserves its initial contents until it runs normally.
    indep_rst_nsx = work / "indep_mem_reset.nsx"
    indep_rst_nsx.write_text(
        """\
declare ChildHeldInReset interface {
    input m_clock, p_reset, cwe;
    input cwdata[8];
    output cr_q[4], cm_q[8];
}
module ChildHeldInReset {
    reg cr[4] = 4'h7;
    mem cm[2][8] = { 8'hAA, 8'hBB };
    cr := cr + 4'd1;
    if (cwe) cm[1'b0] := cwdata;
    cr_q = cr;
    cm_q = cm[1'b0];
}
declare ParentMemIndep {
    input child_rst, pwe, cwe;
    input pwdata[8], cwdata[8];
    output pm_q[8], cr_q[4], cm_q[8];
}
module ParentMemIndep {
    mem pm[2][8] = { 8'h11, 8'h22 };
    ChildHeldInReset u;
    if (pwe) pm[1'b0] := pwdata;
    u.m_clock = m_clock;
    u.p_reset = child_rst;
    u.cwe = cwe;
    u.cwdata = cwdata;
    pm_q = pm[1'b0];
    cr_q = u.cr_q;
    cm_q = u.cm_q;
}
""",
        encoding="utf-8",
    )
    indep_async_stim = work / "indep_mem_async.stim"
    indep_async_stim.write_text(
        "drive child_rst=1 pwe=0 pwdata=8'h00 cwe=0 cwdata=8'h00\n"
        "reset_on\ntick 1\nreset_off\n"
        "drive pwe=1 pwdata=8'h55\ntick 1\n"
        "drive pwe=0\nsample pm_q cr_q cm_q\n"
        "reset_on\nsample pm_q cr_q cm_q\nreset_off\n"
        "drive child_rst=0 cwe=1 cwdata=8'h77\ntick 1\n"
        "drive cwe=0\nsample cm_q\n"
        "drive child_rst=1\nsample cm_q\n",
        encoding="utf-8",
    )
    indep_async_rep = work / "indep_mem_async.rep.json"
    p_ia = run_sim_bin(
        exe,
        [indep_rst_nsx],
        [
            "--top",
            "ParentMemIndep",
            "--reset-mode",
            "async",
            "--sim-stim",
            str(indep_async_stim),
            "--sim-json",
            str(indep_async_rep),
        ],
    )
    assert p_ia.returncode == 0, p_ia.stderr
    ia_s = json.loads(indep_async_rep.read_text(encoding="utf-8"))["scripted_samples"]
    assert ia_s[0]["pm_q"]["hex"] == "55"
    assert ia_s[0]["cr_q"]["hex"] == "7"
    assert ia_s[0]["cm_q"]["hex"] == "aa"
    assert ia_s[1]["pm_q"]["bin"] == "xxxxxxxx", ia_s[1]
    assert ia_s[1]["cm_q"]["hex"] == "aa", ia_s[1]
    assert ia_s[2]["cm_q"]["hex"] == "77", ia_s[2]
    assert ia_s[3]["cm_q"]["bin"] == "xxxxxxxx", ia_s[3]

    indep_sync_stim = work / "indep_mem_sync.stim"
    indep_sync_stim.write_text(
        "drive child_rst=1 pwe=0 pwdata=8'h00 cwe=0 cwdata=8'h00\n"
        "reset_on\ntick 1\nreset_off\n"
        "drive pwe=1 pwdata=8'h55\ntick 1\n"
        "drive pwe=0\nsample pm_q cr_q cm_q\n"
        "reset_on\ntick 1\nsample pm_q cr_q cm_q\n",
        encoding="utf-8",
    )
    indep_sync_rep = work / "indep_mem_sync.rep.json"
    p_is = run_sim_bin(
        exe,
        [indep_rst_nsx],
        [
            "--top",
            "ParentMemIndep",
            "--reset-mode",
            "sync",
            "--sim-stim",
            str(indep_sync_stim),
            "--sim-json",
            str(indep_sync_rep),
        ],
    )
    assert p_is.returncode == 0, p_is.stderr
    is_s = json.loads(indep_sync_rep.read_text(encoding="utf-8"))["scripted_samples"]
    assert is_s[0]["pm_q"]["hex"] == "55"
    assert is_s[0]["cm_q"]["hex"] == "aa"
    assert is_s[1]["pm_q"]["bin"] == "xxxxxxxx", is_s[1]
    assert is_s[1]["cm_q"]["hex"] == "aa", is_s[1]

    # 3. On POSIX, 'NUL' and 'nul' are ordinary filenames and must be checked for collisions
    if os.name != "nt":
        nul_dir = work / "posix_nul_collision"
        nul_dir.mkdir(parents=True, exist_ok=True)
        for nul_name in ("NUL", "nul"):
            p_nul = run_sim_bin(
                exe,
                [stop_fin_nsx],
                [
                    "--max-cycles",
                    "1",
                    "--sim-json",
                    nul_name,
                    "--diagnostics-json",
                    nul_name,
                ],
                cwd=nul_dir,
            )
            assert p_nul.returncode != 0, f"POSIX {nul_name!r} collision was not rejected"
            assert "conflicting output destination" in p_nul.stderr
            assert not (nul_dir / nul_name).exists()

    # 4. nsxc --sim --emit-core-ir core.json (without --target or --output):
    #    applies synthesis filtering to core.json (selecting R4SynthDut without sim_tasks)
    #    while executing trailing simulation testbench R4SimTb in NSXSim.
    if is_nsxc:
        (work / "r4_rom.mem").write_text("3C A5\n", encoding="utf-8")
        r4_nsx = work / "r4_coreir_synth_filter.nsx"
        r4_nsx.write_text(
            """\
declare R4SynthDut {
    input addr;
    output q[8];
}
module R4SynthDut {
    mem rom[2][8];
    _readmemh("r4_rom.mem", rom);
    q = rom[addr];
    if (~p_reset) _display("DUT_SIM_ONLY_DISPLAY");
}
declare R4SimTb simulation {
    output y[8];
}
module R4SimTb {
    R4SynthDut dut;
    dut.addr = 1'b1;
    y = dut.q;
    if (~p_reset) {
        _display("R4_TB_OK=%x", dut.q);
        _finish;
    }
}
""",
            encoding="utf-8",
        )
        r4_core = work / "r4_filtered.core.json"
        r4_sim = work / "r4_filtered.sim.json"
        p_r4 = subprocess.run(
            [
                str(exe),
                "--sim",
                "--max-cycles",
                "5",
                "--emit-core-ir",
                str(r4_core),
                "--sim-json",
                str(r4_sim),
                str(r4_nsx),
            ],
            capture_output=True,
            text=True,
        )
        assert p_r4.returncode == 0, p_r4.stderr
        r4_core_data = json.loads(r4_core.read_text(encoding="utf-8"))
        assert r4_core_data["module"] == "R4SynthDut", r4_core_data["module"]
        assert r4_core_data.get("sim_tasks", []) == [], r4_core_data
        assert r4_core_data["memories"][0]["init_hex"] == ["3C", "A5"]
        r4_sim_data = json.loads(r4_sim.read_text(encoding="utf-8"))
        assert r4_sim_data["module"] == "R4SimTb", r4_sim_data["module"]
        assert r4_sim_data["stop_reason"] == "finish"
        assert r4_sim_data["passed"] is True
        assert "R4_TB_OK=a5" in r4_sim_data["stdout"], r4_sim_data["stdout"]


def _decode_sim_sample_entry(entry: dict) -> int | str:
    b = entry["bin"]
    if all(ch in "01" for ch in b):
        return int(b, 2)
    if all(ch == "z" for ch in b):
        return "z"
    return "x"


def _diag_detail_matches(item: dict, pattern: dict) -> bool:
    for field, target in pattern.items():
        if field == "mentions":
            if not re.search(r"\b" + re.escape(target) + r"\b", item.get("reason", "")):
                return False
        elif field == "has_reason":
            if not item.get("reason", "").strip():
                return False
        elif field == "file":
            if Path(item.get("file", "")).name != target:
                return False
        elif item.get(field) != target:
            return False
    return True


def _run_one_compliance_case(exe: Path, case_path: Path) -> str | None:
    case = read_case(case_path)
    req = case.request()
    cfg = req.get("config", {})
    actions = req.get("actions", [])
    pol = "active-low" if req.get("reset") == "negative" else "active-high"

    with tempfile.TemporaryDirectory(prefix="nsx_sim_comp_") as td:
        tmp = Path(td)
        src_path = write_request_workspace(req, tmp)
        if src_path is None:
            return f"{case_path}: failed materializing workspace"

        diag_out = tmp / "out.diag.json"
        core_out = tmp / "out.core.json"
        cmd = [
            str(exe),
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
        for flag, val in (
            ("--top", req.get("top")),
            ("--edition", cfg.get("edition")),
            ("--clock-edge", cfg.get("clock_edge")),
            ("-I", req.get("source_dir")),
        ):
            if val:
                cmd += [flag, str(val)]

        rep_out = tmp / "out.sim.json"
        if actions:
            stim_lines: list[str] = []
            for act in actions:
                op = act["op"]
                if op == "drive":
                    kvs = " ".join(f"{k}={v}" for k, v in act["signals"].items())
                    stim_lines.append(f"drive {kvs}")
                elif op == "reset":
                    stim_lines.append("reset_on" if act["active"] else "reset_off")
                elif op == "tick":
                    stim_lines.append("tick 1")
                elif op == "sample":
                    stim_lines.append("sample " + " ".join(act["signals"]))
            stim_path = tmp / "run.stim"
            stim_path.write_text("\n".join(stim_lines) + "\n", encoding="utf-8")
            cmd += ["--sim", "--sim-stim", str(stim_path), "--sim-json", str(rep_out)]
        else:
            cmd.append("--check")

        # 複数パッケージ適合試験の EXTRA-SOURCE 名から --file-package を付与する
        cmd += collect_file_package_flags(req, tmp, src_path)
        cmd.append(str(src_path))
        for extra in req.get("extra_sources", []):
            cmd.append(str(tmp / extra))

        proc = subprocess.run(cmd, cwd=tmp, capture_output=True, text=True)
        diags = json.loads(diag_out.read_text(encoding="utf-8")) if diag_out.exists() else []
        err_diags = [d for d in diags if d.get("severity") == "error"]
        compile_ok = not err_diags and (proc.returncode == 0 or (bool(actions) and rep_out.exists()))
        expected_accept = case.metadata["EXPECT"] == "accept"
        if compile_ok != expected_accept:
            return f"{case_path}: expected {case.metadata['EXPECT']}, got accept={compile_ok}\n{proc.stderr}"

        codes = [d["code"] for d in diags]
        if case.diagnostic_mode == "DIAG-SET":
            if Counter(codes) != Counter(case.diagnostics):
                return f"{case_path}: DIAG-SET mismatch {codes!r} != {case.diagnostics!r}"
        elif case.diagnostic_mode == "DIAG-SUBSET":
            if not codes or (Counter(codes) - Counter(case.diagnostics)):
                return f"{case_path}: DIAG-SUBSET mismatch {codes!r} vs {case.diagnostics!r}"
        elif case.diagnostic_mode:
            if codes != case.diagnostics:
                return f"{case_path}: DIAG mismatch {codes!r} != {case.diagnostics!r}"

        if case.no_diagnostic_at and Counter(item.get("code") for item in diags) != Counter(codes):
            return f"{case_path}: all reported diagnostic codes must have corresponding location details"
        for instruction_line, forbidden_line in case.no_diagnostic_at:
            if any(
                Path(item.get("file", "")).name == case.path.name and item.get("line") == forbidden_line
                for item in diags
            ):
                return f"{case_path}:{instruction_line}: unexpected diagnostic on source line {forbidden_line}"

        if "details" in case.observations:
            wanted_details = case.observations["details"]
            if not all(any(_diag_detail_matches(item, pat) for item in diags) for pat in wanted_details):
                return f"{case_path}: CHECK-DETAIL mismatch: expected {wanted_details!r}, got {diags!r}"

        if not compile_ok:
            if proc.returncode == 0:
                return f"{case_path}: expected non-zero exit for rejected case, got 0"
            return None

        declared_events = case.observations.get("events", [])
        expects_sim_stop = bool(actions) and any(
            ev.get("kind") in ("stop", "error-stop") for ev in declared_events
        )
        if expects_sim_stop:
            if proc.returncode == 0:
                return f"{case_path}: expected non-zero simulation exit for stop/error-stop, got 0"
        elif proc.returncode != 0:
            return f"{case_path}: expected exit 0, got {proc.returncode}\n{proc.stderr}"

        if "ports" in case.observations:
            core = json.loads(core_out.read_text(encoding="utf-8"))
            actual_ports = {p["name"]: [p["dir"], p["width"]] for p in core["ports"]}
            if actual_ports != case.observations["ports"]:
                return f"{case_path}: CHECK-PORTS mismatch {actual_ports!r}"

        if not actions:
            return None
        if not rep_out.exists():
            return f"{case_path}: missing simulation report"

        rep = json.loads(rep_out.read_text(encoding="utf-8"))
        raw_samples = rep["scripted_samples"]
        if len(raw_samples) != len(case.checks):
            return f"{case_path}: expected {len(case.checks)} samples, got {len(raw_samples)}"
        for s_idx, ((line_no, wanted_map), got_map) in enumerate(zip(case.checks, raw_samples), 1):
            for sig_name, wanted_val in wanted_map.items():
                actual_val = _decode_sim_sample_entry(got_map[sig_name])
                if not matches(actual_val, wanted_val):
                    return (
                        f"{case_path}:{line_no} sample {s_idx} {sig_name}: "
                        f"expected {wanted_val!r}, got {actual_val!r}"
                    )

        if "events" in case.observations:
            emit_time_ns = ("clock_period_ns" in cfg) or ("first_edge_ns" in cfg)
            period_ns = int(cfg.get("clock_period_ns", 10))
            first_ns = int(cfg.get("first_edge_ns", 5))
            actual_events: list[dict] = []
            seen_tick_flags: set[tuple[int, str]] = set()
            for ev in rep["events"]:
                cyc = int(ev["cycle"])
                k = ev["kind"]
                txt = ev["text"]
                mapped_pairs: list[tuple[str, str]] = []
                if k == "warning":
                    mapped_pairs.append(("hazard", ""))
                elif k == "error":
                    mapped_pairs.extend([("hazard", ""), ("error-stop", "")])
                else:
                    mapped_pairs.append((k, txt))
                for mk, mtxt in mapped_pairs:
                    if mk in ("hazard", "error-stop"):
                        if (cyc, mk) in seen_tick_flags:
                            continue
                        seen_tick_flags.add((cyc, mk))
                    ev_obj: dict = {"tick": cyc, "kind": mk, "text": mtxt}
                    if emit_time_ns:
                        ev_obj["time_ns"] = 0 if cyc == 0 else first_ns + (cyc - 1) * period_ns
                    actual_events.append(ev_obj)
            if not events_match(case.observations["events"], actual_events):
                return (
                    f"{case_path}: CHECK-EVENTS mismatch:\n"
                    f"  expected: {case.observations['events']}\n"
                    f"  actual  : {actual_events}"
                )
    return None


def check_full_compliance_suite(exe: Path) -> None:
    cases_dir = REPO_ROOT / "specs" / "compliance" / "cases"
    cases = list(discover([cases_dir]))
    assert len(cases) >= 1377, f"Expected >= 1377 compliance cases, found {len(cases)}"
    workers = max(1, os.cpu_count() or 4)
    failures: list[str] = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=workers) as pool:
        for err in pool.map(lambda p: _run_one_compliance_case(exe, p), cases):
            if err is not None:
                failures.append(err)
    assert not failures, f"{len(failures)} compliance failure(s):\n" + "\n".join(failures[:20])


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--standalone", type=Path, default=None)
    ap.add_argument("--nsxc", type=Path, default=None)
    ap.add_argument("--firtool", type=Path, default=None)
    ap.add_argument("--allow-missing-standalone", action="store_true")
    args = ap.parse_args()

    runners: list[Path] = []
    nsxc_resolved: Path | None = None
    if args.standalone is not None:
        if args.standalone.is_file():
            runners.append(args.standalone.resolve())
        elif not args.allow_missing_standalone:
            raise AssertionError(f"Missing standalone binary: {args.standalone}")
    if args.nsxc is not None:
        assert args.nsxc.is_file(), f"Missing nsxc binary: {args.nsxc}"
        nsxc_resolved = args.nsxc.resolve()
        runners.append(nsxc_resolved)
    assert runners, "No simulation runner executable provided"
    firtool_bin = resolve_firtool(args.firtool, nsxc_resolved)

    with tempfile.TemporaryDirectory(prefix="nsx_sim_e2e_") as td:
        root = Path(td)
        for idx, exe in enumerate(runners):
            sub = root / f"run_{idx}_{exe.name}"
            sub.mkdir(parents=True, exist_ok=True)
            check_four_state_and_inout(exe, sub)
            check_reset_modes_and_readmem(exe, sub)
            check_sim_tasks_and_runtime_hazards(exe, sub)
            check_hierarchical_waveforms_and_cli_errors(exe, sub)
            check_round3_regressions(exe, sub, firtool_bin)
            check_round4_regressions(exe, sub)

    check_full_compliance_suite(runners[0])
    print("check_sim_engine: all 4-state, task, hazard, waveform, and compliance suite E2E checks passed")


if __name__ == "__main__":
    main()
