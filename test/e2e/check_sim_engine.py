#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""E2E binary tests for CoreIR-native 4-state cycle simulator NSXSim (#163)."""
import argparse
import json
from pathlib import Path
import subprocess
import tempfile

REPO_ROOT = Path(__file__).resolve().parents[2]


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
    #    _readmemh memory (hasReset=false) preserves written value, while inline-init memory
    #    (hasReset=true) invalidates to all-X on re-reset after normal tick (NSX-1.4-020).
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
sample q_reg q_hex q_inline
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
    assert samples_a[4]["q_hex"]["hex"] == "99"  # _readmemh preserved across reset
    assert samples_a[4]["q_inline"]["bin"] == "xxxxxxxx"  # NSX-1.4-020 re-reset invalidates inline mem

    # 2. Sync reset: reset_on does NOT change q_reg until clock edge ticks!
    stim_sync = work / "reset_sync.stim"
    stim_sync.write_text(
        """\
reset_on
sample q_reg
tick 1
sample q_reg
reset_off
drive we=1 waddr=2'd0 wdata=8'h77
tick 1
drive we=0
reset_on
sample q_reg
tick 1
sample q_reg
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
    assert samples_s[3]["q_reg"]["hex"] == "42"  # reset on clock edge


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
    p_combo = run_sim_bin(
        exe, [pipe_nsx], ["--max-cycles", "2", "--emit-smt2", str(smt_combo_out)]
    )
    assert p_combo.returncode == 0, p_combo.stderr
    assert smt_combo_out.is_file() and "(set-logic QF_ABV)" in smt_combo_out.read_text(encoding="utf-8")

    # Enforce --max-cycles across auto reset & stimulus tick loops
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


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--standalone", type=Path, default=None)
    ap.add_argument("--nsxc", type=Path, default=None)
    args = ap.parse_args()

    runners: list[Path] = []
    if args.standalone is not None and args.standalone.is_file():
        runners.append(args.standalone.resolve())
    elif args.nsxc is None:
        raise AssertionError(f"Missing standalone binary: {args.standalone}")
    if args.nsxc is not None:
        assert args.nsxc.is_file(), f"Missing nsxc binary: {args.nsxc}"
        runners.append(args.nsxc.resolve())
    assert runners, "No simulation runner executable provided"

    with tempfile.TemporaryDirectory(prefix="nsx_sim_e2e_") as td:
        root = Path(td)
        for idx, exe in enumerate(runners):
            sub = root / f"run_{idx}_{exe.name}"
            sub.mkdir(parents=True, exist_ok=True)
            check_four_state_and_inout(exe, sub)
            check_reset_modes_and_readmem(exe, sub)
            check_sim_tasks_and_runtime_hazards(exe, sub)
            check_hierarchical_waveforms_and_cli_errors(exe, sub)

    print("check_sim_engine: all 4-state, task, hazard, and hierarchical waveform E2E checks passed")


if __name__ == "__main__":
    main()
