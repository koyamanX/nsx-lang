#!/usr/bin/env python3
"""Verify --target sim/synth SV emission and Verilator runtime checks."""
import argparse
import os
from pathlib import Path
import subprocess
import sys


def run_cmd(cmd, *, cwd=None):
    return subprocess.run(cmd, cwd=cwd, capture_output=True, text=True)


def verilate_and_run(verilator: str, dut_sv: Path, tb_sv: Path, work: Path, tag: str) -> subprocess.CompletedProcess:
    obj_dir = work / f"obj_{tag}"
    obj_dir.mkdir(parents=True, exist_ok=True)
    comp = run_cmd(
        [
            verilator,
            "--binary",
            "-sv",
            "-Wno-lint",
            "--Mdir",
            str(obj_dir),
            "--top-module",
            "tb",
            "-o",
            f"sim_{tag}",
            str(dut_sv),
            str(tb_sv),
        ],
        cwd=work,
    )
    if comp.returncode != 0:
        raise RuntimeError(
            f"verilator build failed ({tag}):\n{comp.stdout}\n{comp.stderr}"
        )
    return run_cmd([str(obj_dir / f"sim_{tag}")], cwd=work)


def test_tasks_init_time(nsxc: str, verilator: str, src_dir: Path, work: Path) -> None:
    nsl = src_dir / "tasks_init_time.nsx"
    sv = work / "tasks_init_time.sv"
    p = run_cmd([nsxc, "--target", "sim", "--top", "TasksInitTime", "--output", str(sv), str(nsl)])
    if p.returncode != 0:
        raise RuntimeError(f"nsxc --target sim failed for {nsl}:\n{p.stderr}")

    tb = work / "tb_tasks_init_time.sv"
    tb.write_text(
        """module tb;
  logic clk = 0;
  logic rst = 1;
  logic [7:0] q;
  TasksInitTime dut(.m_clock(clk), .p_reset(rst), .q(q));
  initial begin
    // Hold reset active across the first rising edge; _init and _time advance independently,
    // then release reset so step 1 updates cnt (10 -> 11) while pre-edge _display observes 10.
    #5 clk = 1;
    #5 clk = 0;
    rst = 0;
    repeat (5) begin
      #5 clk = 1;
      #5 clk = 0;
    end
    $display("ERROR: _finish did not terminate simulation");
    $fatal;
  end
endmodule
""",
        encoding="utf-8",
    )
    sim = verilate_and_run(verilator, sv, tb, work, "tasks_init_time")
    out = sim.stdout + sim.stderr
    if sim.returncode != 0:
        raise RuntimeError(f"tasks_init_time exited with {sim.returncode}:\n{out}")
    expected_lines = [
        "init_t=2 pre_cnt=10",
        "step2_t=3 post_cnt=11 rnd_ok=1",
        "INIT_DONE",
    ]
    for needle in expected_lines:
        if needle not in out:
            raise RuntimeError(f"missing {needle!r} in tasks_init_time output:\n{out}")


def test_reg_fsm_conflict(nsxc: str, verilator: str, src_dir: Path, work: Path) -> None:
    nsl = src_dir / "reg_fsm_conflict.nsx"
    sv_sim = work / "reg_fsm_conflict_sim.sv"
    p = run_cmd([nsxc, "--target", "sim", "--top", "RegFsmConflict", "--output", str(sv_sim), str(nsl)])
    if p.returncode != 0:
        raise RuntimeError(f"nsxc --target sim failed for {nsl}:\n{p.stderr}")

    sv_synth = work / "reg_fsm_conflict_synth.sv"
    ps = run_cmd([nsxc, "--target", "synth", "--top", "RegFsmConflict", "--output", str(sv_synth), str(nsl)])
    if ps.returncode != 0 or "$warning" in sv_synth.read_text(encoding="utf-8"):
        raise RuntimeError("synth target should succeed and omit $warning")

    tb = work / "tb_reg_fsm_conflict.sv"
    tb.write_text(
        """module tb;
  logic clk = 0, rst = 1;
  logic c1 = 0, c2 = 0, s_same = 0, go_s1 = 0, go_s2 = 0;
  logic [3:0] r_out, st_out;
  RegFsmConflict dut(
    .m_clock(clk), .p_reset(rst),
    .c1(c1), .c2(c2), .s_same(s_same), .go_s1(go_s1), .go_s2(go_s2),
    .r_out(r_out), .st_out(st_out)
  );
  task automatic step_clk;
    begin
      #5 clk = 1;
      #5 clk = 0;
    end
  endtask
  initial begin
    // Active reset must suppress conflict warnings
    c1 = 1; c2 = 1; go_s1 = 1; go_s2 = 1;
    step_clk();
    c1 = 0; c2 = 0; go_s1 = 0; go_s2 = 0;
    rst = 0;
    // Same-target simultaneous FSM requests must not warn
    s_same = 1;
    step_clk();
    if (st_out !== 4'd1) $fatal;
    s_same = 0;
    // Dynamic reg write conflict must warn and continue
    c1 = 1; c2 = 1;
    step_clk();
    c1 = 0; c2 = 0;
    // Dynamic distinct FSM transition conflict must warn and continue
    go_s1 = 1; go_s2 = 1;
    step_clk();
    $display("CONFLICT_CONTINUED");
    $finish;
  end
endmodule
""",
        encoding="utf-8",
    )
    sim = verilate_and_run(verilator, sv_sim, tb, work, "reg_fsm_conflict")
    out = sim.stdout + sim.stderr
    if sim.returncode != 0:
        raise RuntimeError(f"reg_fsm_conflict exited with {sim.returncode}:\n{out}")
    for needle in (
        "NSX runtime warning [NSX-3.2-018]: simultaneous writes to register 'r'",
        "NSX runtime warning [NSX-4.3-015]: simultaneous transitions to distinct states in FSM",
        "CONFLICT_CONTINUED",
    ):
        if needle not in out:
            raise RuntimeError(f"missing {needle!r} in reg_fsm_conflict output:\n{out}")
    if out.count("NSX runtime warning [NSX-4.3-015]") != 1:
        raise RuntimeError(f"expected exactly 1 FSM warning (same-target / reset suppressed), got:\n{out}")
    if out.count("NSX runtime warning [NSX-3.2-018]") != 1:
        raise RuntimeError(f"expected exactly 1 reg warning (reset suppressed), got:\n{out}")


def test_mem_hazard(nsxc: str, verilator: str, src_dir: Path, work: Path) -> None:
    nsl = src_dir / "mem_hazard.nsx"
    sv_sim = work / "mem_hazard_sim.sv"
    p = run_cmd([nsxc, "--target", "sim", "--top", "MemHazard", "--output", str(sv_sim), str(nsl)])
    if p.returncode != 0:
        raise RuntimeError(f"nsxc --target sim failed for {nsl}:\n{p.stderr}")

    sv_synth = work / "mem_hazard_synth.sv"
    ps = run_cmd([nsxc, "--target", "synth", "--top", "MemHazard", "--output", str(sv_synth), str(nsl)])
    if ps.returncode != 0 or "$fatal" in sv_synth.read_text(encoding="utf-8"):
        raise RuntimeError("synth target should succeed and omit $fatal")

    # Subtest A: distinct valid addresses + identical out-of-bounds address must succeed
    tb_ok = work / "tb_mem_ok.sv"
    tb_ok.write_text(
        """module tb;
  logic clk = 0, rst = 1;
  logic we1 = 0, we2 = 0;
  logic [3:0] addr1 = 0, addr2 = 0;
  logic [7:0] data1 = 0, data2 = 0, rdata;
  logic [1:0] raddr = 0;
  MemHazard dut(
    .m_clock(clk), .p_reset(rst),
    .we1(we1), .addr1(addr1), .data1(data1),
    .we2(we2), .addr2(addr2), .data2(data2),
    .raddr(raddr), .rdata(rdata)
  );
  task automatic step_clk;
    begin
      #5 clk = 1;
      #5 clk = 0;
    end
  endtask
  initial begin
    step_clk();
    rst = 0;
    we1 = 1; addr1 = 4'd1; data1 = 8'hAA;
    we2 = 1; addr2 = 4'd2; data2 = 8'h55;
    step_clk();
    we1 = 0; we2 = 0;
    raddr = 2'd1; #1;
    if (rdata !== 8'hAA) $fatal;
    raddr = 2'd2; #1;
    if (rdata !== 8'h55) $fatal;
    we1 = 1; addr1 = 4'd5; data1 = 8'h11;
    we2 = 1; addr2 = 4'd5; data2 = 8'h22; // out-of-bounds (depth=4): no hazard
    step_clk();
    $display("MEM_DISTINCT_OK");
    $finish;
  end
endmodule
""",
        encoding="utf-8",
    )
    sim_ok = verilate_and_run(verilator, sv_sim, tb_ok, work, "mem_ok")
    out_ok = sim_ok.stdout + sim_ok.stderr
    if sim_ok.returncode != 0 or "MEM_DISTINCT_OK" not in out_ok:
        raise RuntimeError(f"mem_ok failed:\n{out_ok}")

    # Subtest B: identical valid address must report hazard and $fatal with non-zero rc
    tb_haz = work / "tb_mem_haz.sv"
    tb_haz.write_text(
        """module tb;
  logic clk = 0, rst = 1;
  logic we1 = 0, we2 = 0;
  logic [3:0] addr1 = 0, addr2 = 0;
  logic [7:0] data1 = 0, data2 = 0, rdata;
  logic [1:0] raddr = 0;
  MemHazard dut(
    .m_clock(clk), .p_reset(rst),
    .we1(we1), .addr1(addr1), .data1(data1),
    .we2(we2), .addr2(addr2), .data2(data2),
    .raddr(raddr), .rdata(rdata)
  );
  initial begin
    #5 clk = 1; #5 clk = 0;
    rst = 0;
    we1 = 1; addr1 = 4'd1; data1 = 8'hAA;
    we2 = 1; addr2 = 4'd1; data2 = 8'hBB;
    #5 clk = 1; #5 clk = 0;
    $display("ERROR: hazard did not stop");
  end
endmodule
""",
        encoding="utf-8",
    )
    sim_haz = verilate_and_run(verilator, sv_sim, tb_haz, work, "mem_haz")
    out_haz = sim_haz.stdout + sim_haz.stderr
    if sim_haz.returncode == 0 or "NSX runtime error [NSX-5.3-032]: memory write hazard" not in out_haz or "ERROR: hazard did not stop" in out_haz:
        raise RuntimeError(f"mem_haz did not fail/stop as expected (rc={sim_haz.returncode}):\n{out_haz}")


def test_monitor_changes(nsxc: str, verilator: str, work: Path) -> None:
    nsl = work / "monitor_multi.nsx"
    nsl.write_text(
        """declare MonMulti {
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
    sv = work / "monitor_multi.sv"
    p = run_cmd([nsxc, "--target", "sim", "--top", "MonMulti", "--output", str(sv), str(nsl)])
    if p.returncode != 0:
        raise RuntimeError(f"nsxc --target sim failed for {nsl}:\n{p.stderr}")

    tb = work / "tb_monitor_multi.sv"
    tb.write_text(
        """module tb;
  logic clk = 0, rst = 1, en = 0, d = 0;
  logic [3:0] w = 0;
  logic q;
  MonMulti dut(.m_clock(clk), .p_reset(rst), .en(en), .d(d), .w(w), .q(q));
  task automatic step_clk;
    begin
      #5 clk = 1;
      #5 clk = 0;
    end
  endtask
  initial begin
    step_clk(); // reset
    rst = 0;
    en = 0; d = 0; w = 4'd0;
    step_clk(); // not armed yet
    en = 1;
    step_clk(); // arm both at d=0, w=0 -> initial prints v=0 and w=0
    en = 0;
    step_clk(); // unchanged -> no print
    d = 1; #1;  // change d while en=0 -> v=1
    step_clk();
    w = 4'd5; #1; // change w while en=0 -> w=5
    step_clk();
    d = 0; #1;  // change d back -> v=0
    step_clk();
    $finish;
  end
endmodule
""",
        encoding="utf-8",
    )
    sim = verilate_and_run(verilator, sv, tb, work, "monitor_multi")
    out = sim.stdout + sim.stderr
    if sim.returncode != 0:
        raise RuntimeError(f"monitor_multi exited with {sim.returncode}:\n{out}")
    lines = [l.strip() for l in sim.stdout.splitlines() if l.strip().startswith(("v=", "w="))]
    expected = ["v=0", "w=0", "v=1", "w=5", "v=0"]
    if lines != expected:
        raise RuntimeError(f"monitor_multi mismatch: got {lines}, expected {expected}\nfull output:\n{out}")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--nsxc", required=True)
    ap.add_argument("--verilator", required=True)
    ap.add_argument("--work-dir", required=True)
    args = ap.parse_args()

    src_dir = Path(__file__).resolve().parent
    work = Path(args.work_dir)
    work.mkdir(parents=True, exist_ok=True)

    test_tasks_init_time(args.nsxc, args.verilator, src_dir, work)
    test_reg_fsm_conflict(args.nsxc, args.verilator, src_dir, work)
    test_mem_hazard(args.nsxc, args.verilator, src_dir, work)
    test_monitor_changes(args.nsxc, args.verilator, work)
    print("sim_runtime_check: all 4 Verilator runtime tests passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
