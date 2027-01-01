#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""E2E binary tests for implicit safety BMC and k-induction (--prove) (#161)."""
import argparse
import json
from pathlib import Path
import subprocess
import tempfile

REPO_ROOT = Path(__file__).resolve().parents[2]


def run_verify(
    exe: Path,
    nsx_files: list[Path],
    work_dir: Path,
    tag: str,
    bound: int = 20,
    prove: bool = False,
    extra_args: list[str] | None = None,
) -> tuple[int, dict, list[dict], str]:
    report_json = work_dir / f"{tag}.verify.json"
    diag_json = work_dir / f"{tag}.diag.json"
    cmd = [
        str(exe),
        "--verify",
        "--bound",
        str(bound),
        "--verify-json",
        str(report_json),
        "--diagnostics-json",
        str(diag_json),
    ]
    if prove:
        cmd.append("--prove")
    if extra_args:
        cmd.extend(extra_args)
    cmd.extend(str(p) for p in nsx_files)
    proc = subprocess.run(cmd, capture_output=True, text=True)
    assert report_json.is_file(), (
        f"Expected verify report {report_json} (rc={proc.returncode}):\n"
        f"{proc.stderr}"
    )
    assert diag_json.is_file(), f"Expected diagnostics JSON {diag_json}"
    report = json.loads(report_json.read_text(encoding="utf-8"))
    diags = json.loads(diag_json.read_text(encoding="utf-8"))
    return proc.returncode, report, diags, proc.stderr


def check_sim_runtime_hazards(exe: Path, tmp: Path) -> None:
    # 1. test/sim_runtime/reg_fsm_conflict.nsx (zero user testbench!)
    reg_fsm = REPO_ROOT / "test" / "sim_runtime" / "reg_fsm_conflict.nsx"
    rc, rep, diags, stderr = run_verify(exe, [reg_fsm], tmp, "reg_fsm", bound=5)
    assert rc != 0, "Expected violation exit code on reg_fsm_conflict.nsx"
    assert rep["overall_status"] == "VIOLATED"
    assert rep["passed"] is False

    reg_props = [
        p for p in rep["properties"] if p["kind"] == "reg_write_conflict"
    ]
    assert len(reg_props) == 1
    assert reg_props[0]["req_id"] == "NSX-3.2-018"
    assert reg_props[0]["status"] == "SAT"
    assert reg_props[0]["violation_cycle"] == 0
    assert {
        reg_props[0]["primary_loc"]["line"],
        reg_props[0]["secondary_loc"]["line"],
    } == {16, 17}

    fsm_props = [
        p for p in rep["properties"] if p["kind"] == "fsm_transition_conflict"
    ]
    # Same-target transitions (lines 14 & 15 -> S1, 14 & 18 -> S1, 15 & 18 -> S1)
    # must NOT appear as conflicting properties; distinct-state pairs targeting
    # S1 vs S2 (involving line 19) MUST be SAT at cycle 0.
    line_pairs = {
        frozenset(
            (p["primary_loc"]["line"], p["secondary_loc"]["line"])
        ): p
        for p in fsm_props
    }
    assert frozenset((14, 15)) not in line_pairs
    assert frozenset((14, 18)) not in line_pairs
    assert frozenset((15, 18)) not in line_pairs
    assert frozenset((18, 19)) in line_pairs
    p_18_19 = line_pairs[frozenset((18, 19))]
    assert p_18_19["req_id"] == "NSX-4.3-015"
    assert p_18_19["status"] == "SAT"
    assert p_18_19["violation_cycle"] == 0
    assert any(d["code"] == "V6001" for d in diags)
    assert any(d["code"] == "V6002" for d in diags)
    assert "V6001" in stderr and "V6002" in stderr

    # 2. test/sim_runtime/mem_hazard.nsx (zero user testbench!)
    mem_haz = REPO_ROOT / "test" / "sim_runtime" / "mem_hazard.nsx"
    rc, rep, diags, _ = run_verify(exe, [mem_haz], tmp, "mem_haz", bound=5)
    assert rc != 0
    assert rep["overall_status"] == "VIOLATED"
    haz_props = [
        p for p in rep["properties"] if p["kind"] == "mem_write_hazard"
    ]
    assert len(haz_props) == 1
    assert haz_props[0]["req_id"] == "NSX-5.3-031"
    assert haz_props[0]["status"] == "SAT"
    assert {
        haz_props[0]["primary_loc"]["line"],
        haz_props[0]["secondary_loc"]["line"],
    } == {13, 14}

    oob_props = [
        p for p in rep["properties"] if p["kind"] == "mem_out_of_bounds"
    ]
    by_line = {p["primary_loc"]["line"]: p for p in oob_props}
    # Writes at lines 13 & 14 use 4-bit addr into depth-4 mem -> OOB SAT.
    assert by_line[13]["status"] == "SAT"
    assert by_line[13]["req_id"] == "NSX-1.4-021"
    assert by_line[14]["status"] == "SAT"
    # Read at line 15 uses 2-bit raddr (0..3 < 4) -> UNSAT!
    assert by_line[15]["status"] == "UNSAT"


def check_reg_equal_val_and_delayed_cycle(exe: Path, tmp: Path) -> None:
    # Equal-value simultaneous write to reg is STILL a conflict per NSX-3.2-018,
    # and delayed sequential reachability must report exact shortest cycle 4.
    src = tmp / "delayed_reg.nsx"
    src.write_text(
        """\
declare DelayedReg {
    input a, b;
    output y[4];
}
module DelayedReg {
    reg cnt[3] = 3'd0;
    reg r[4] = 4'd0;
    cnt := cnt + 3'd1;
    if ((cnt == 3'd4) && a) r := 4'd7;
    if ((cnt == 3'd4) && b) r := 4'd7;
    y = r;
}
""",
        encoding="utf-8",
    )
    # Within bound 3: no violation reachable yet (BMC SAFE),
    # but k-induction (--prove) MUST be INCONCLUSIVE (not falsely PROVED!).
    rc_b3, rep_b3, _, _ = run_verify(
        exe, [src], tmp, "delayed_bmc3", bound=3, prove=False
    )
    assert rc_b3 == 0
    assert rep_b3["overall_status"] == "SAFE"

    rc_p3, rep_p3, diags_p3, _ = run_verify(
        exe, [src], tmp, "delayed_prove3", bound=3, prove=True
    )
    assert rc_p3 != 0
    assert rep_p3["overall_status"] == "INCONCLUSIVE"
    assert any(d["code"] == "V6000" and d["severity"] == "warning" for d in diags_p3)

    # At bound 6: shortest counterexample is found at exact cycle 4.
    rc_b6, rep_b6, _, _ = run_verify(
        exe, [src], tmp, "delayed_bmc6", bound=6, prove=False
    )
    assert rc_b6 != 0
    assert rep_b6["overall_status"] == "VIOLATED"
    p = rep_b6["properties"][0]
    assert p["req_id"] == "NSX-3.2-018"
    assert p["status"] == "SAT"
    assert p["violation_cycle"] == 4


def check_multi_driver_and_safe_proofs(exe: Path, tmp: Path) -> None:
    # Parallel conflicting combinational drives -> SAT (NSX-3.2-019 / V6005).
    bad_drv = tmp / "bad_drv.nsx"
    bad_drv.write_text(
        """\
declare BadDrv {
    input c1, c2, a[8], b[8];
    output y[8];
}
module BadDrv {
    if (c1) y = a;
    if (c2) y = b;
}
""",
        encoding="utf-8",
    )
    rc, rep, diags, _ = run_verify(exe, [bad_drv], tmp, "bad_drv", bound=2)
    assert rc != 0
    assert rep["overall_status"] == "VIOLATED"
    p = rep["properties"][0]
    assert p["kind"] == "multi_driver_conflict"
    assert p["req_id"] == "NSX-5.3-017"
    assert p["status"] == "SAT"
    assert {p["primary_loc"]["line"], p["secondary_loc"]["line"]} == {6, 7}
    assert any(d["code"] == "V6005" for d in diags)

    # Safe design exercising all 5 property categories simultaneously:
    # 1. if/else + alt mutually-exclusive reg writes
    # 2. FSM with distinct-state mutually-exclusive transitions & same-state parallel goto
    # 3. Disjoint even/odd bank writes to non-power-of-two depth-6 memory
    # 4. Guarded read/write bounds checks + 2-stage modulo-5 pipeline pointer (requires k >= 2!)
    # 5. Parallel combinational drives with algebraically equivalent values (a + b == b + a)
    #    plus mutually-exclusive alt output drives.
    safe_all = tmp / "safe_all.nsx"
    safe_all.write_text(
        """\
declare SafeAll {
    input c1, c2, we0, we1;
    input bank_idx[2], raw_idx[3];
    input a[8], b[8];
    output y_eq[8], y_alt[8], y_mem_g[8], y_mem_pipe[8], y_fsm[2];
}
module SafeAll {
    reg r_acc[8] = 8'd0;
    reg p0[3] = 3'd0;
    reg p1[3] = 3'd0;
    mem tbl[6][8];
    state_name IDLE, WORK, DONE;
    first_state IDLE;

    if (c1) {
        r_acc := a;
    } else if (c2) {
        r_acc := b;
    }

    if (p0 == 3'd4) {
        p0 := 3'd0;
    } else {
        p0 := p0 + 3'd1;
    }
    p1 := p0;

    if (we0 && (bank_idx < 2'd3)) {
        tbl[{bank_idx, 1'b0}] := a;
    }
    if (we1 && (bank_idx < 2'd3)) {
        tbl[{bank_idx, 1'b1}] := b;
    }

    if (raw_idx < 3'd6) {
        y_mem_g = tbl[raw_idx];
    } else {
        y_mem_g = 8'h00;
    }
    y_mem_pipe = tbl[p1];

    if (c1) y_eq = a + b;
    if (c2) y_eq = b + a;

    alt {
        c1: y_alt = r_acc;
        c2: y_alt = a ^ b;
        else: y_alt = 8'h55;
    }

    state IDLE {
        y_fsm = 2'd0;
        if (c1) goto WORK;
        if (c2) goto WORK;
    }
    state WORK {
        y_fsm = 2'd1;
        if (c1) {
            goto DONE;
        } else if (c2) {
            goto IDLE;
        }
    }
    state DONE {
        y_fsm = 2'd2;
        goto IDLE;
    }
}
""",
        encoding="utf-8",
    )

    # Bound 2 is too shallow to prove the 2-stage pipeline p0 -> p1 < 6
    # (p0_0=5 -> p0_1=6 -> p1_2=6 violates 2-induction, requiring k == 3):
    rc_k2, rep_k2, _, _ = run_verify(
        exe, [safe_all], tmp, "safe_all_k2", bound=2, prove=True
    )
    assert rc_k2 != 0
    assert rep_k2["overall_status"] == "INCONCLUSIVE"

    # Bound 4 proves ALL properties for unbounded cycles (with p1 read at k == 3)!
    smt_out = tmp / "safe_all.smt2"
    rc_k4, rep_k4, diags_k4, _ = run_verify(
        exe,
        [safe_all],
        tmp,
        "safe_all_k4",
        bound=4,
        prove=True,
        extra_args=["--emit-smt2", str(smt_out)],
    )
    assert rc_k4 == 0, f"Expected PROVED on SafeAll, got: {json.dumps(rep_k4, indent=2)}"
    assert rep_k4["overall_status"] == "PROVED"
    assert rep_k4["passed"] is True
    assert diags_k4 == []
    assert smt_out.is_file() and "(set-logic QF_ABV)" in smt_out.read_text(encoding="utf-8")

    kinds_seen = {p["kind"] for p in rep_k4["properties"]}
    assert {
        "reg_write_conflict",
        "fsm_transition_conflict",
        "mem_write_hazard",
        "mem_out_of_bounds",
        "multi_driver_conflict",
    }.issubset(kinds_seen)
    assert all(p["status"] == "PROVED" for p in rep_k4["properties"])
    assert any(
        p["kind"] == "mem_out_of_bounds" and p["induction_depth"] == 3
        for p in rep_k4["properties"]
    ), f"Expected 3-step k-induction proof on pipelined memory read: {rep_k4['properties']}"


def check_proc_pipeline_houdini_and_onehot(
    exe: Path, nsxc: Path | None, tmp: Path
) -> None:
    # Edition 1.1 multi-stage proc_name pipeline with monotonic boot flag,
    # arbitrary-wait stage, multi-caller wb_stage(wb_reg), and shared func_self.
    # Proves at k <= 1 via Houdini control-exclusion lemmas and lowers proc
    # formal registers without 'bx/'hx conflict muxes in synth SV.
    pipe_src = tmp / "proc_pipe_houdini.nsx"
    pipe_src.write_text(
        """\
declare ProcPipeHoudini {
    input ready;
    input branch_en;
    input din[8];
    output bus_req;
    output bus_addr_o[8];
    output res_o[8];
}
module ProcPipeHoudini {
    reg booted = 1'b0;
    reg pc[8] = 8'd0;
    reg wb_reg[8] = 8'd0;
    reg out_r[8] = 8'd0;
    proc_name fetch_stage(pc);
    proc_name wait_stage();
    proc_name wb_stage(wb_reg);
    wire bus_addr[8];
    func_self issue(bus_addr);

    if (~booted) {
        booted := 1'b1;
        fetch_stage(8'd1);
    }

    proc fetch_stage {
        issue(pc);
        if (branch_en) {
            wait_stage();
        } else {
            wb_stage(pc + din);
        }
    }

    proc wait_stage {
        issue(pc ^ 8'hFF);
        if (ready) {
            wb_stage(din);
        }
    }

    proc wb_stage {
        out_r := wb_reg;
        fetch_stage(pc + 8'd1);
    }

    bus_req = issue;
    bus_addr_o = if (issue) bus_addr else 8'd0;
    res_o = out_r;
}
""",
        encoding="utf-8",
    )
    rc, rep, diags, _ = run_verify(
        exe,
        [pipe_src],
        tmp,
        "proc_pipe_houdini",
        bound=8,
        prove=True,
        extra_args=["--edition", "1.1"],
    )
    assert rc == 0, f"Expected PROVED on ProcPipeHoudini: {json.dumps(rep, indent=2)}"
    assert rep["overall_status"] == "PROVED"
    assert rep["passed"] is True
    assert diags == []
    kinds_seen = {p["kind"] for p in rep["properties"]}
    assert "reg_write_conflict" in kinds_seen
    assert "multi_driver_conflict" in kinds_seen
    assert all(p["status"] == "PROVED" for p in rep["properties"])
    assert all(p["bound_checked"] == 8 for p in rep["properties"])

    if nsxc is not None and nsxc.is_file():
        out_sv = tmp / "proc_pipe_houdini_synth.sv"
        r_sv = subprocess.run(
            [str(nsxc), "--edition", "1.1", "--output", str(out_sv), str(pipe_src)],
            capture_output=True,
            text=True,
        )
        assert r_sv.returncode == 0, r_sv.stderr
        sv_text = out_sv.read_text(encoding="utf-8")
        assert "wb_reg" in sv_text
        assert "'bx" not in sv_text and "'hx" not in sv_text, (
            "Expected 1-hot OR-tree lowering without 'x conflict mux for proc "
            f"formal registers:\n{sv_text}"
        )

    # Concurrent .invoke collision on wb_stage(wb_reg) must still be caught!
    bad_pipe_src = tmp / "proc_pipe_collide.nsx"
    bad_pipe_src.write_text(
        """\
declare ProcPipeCollide {
    input c1;
    input c2;
    input a[8];
    input b[8];
    output y[8];
}
module ProcPipeCollide {
    reg wb_reg[8] = 8'd0;
    proc_name wb_stage(wb_reg);
    if (c1) wb_stage.invoke(a);
    if (c2) wb_stage.invoke(b);
    proc wb_stage {
        finish();
    }
    y = wb_reg;
}
""",
        encoding="utf-8",
    )
    rc_bad, rep_bad, diags_bad, _ = run_verify(
        exe,
        [bad_pipe_src],
        tmp,
        "proc_pipe_collide",
        bound=4,
        prove=True,
        extra_args=["--edition", "1.1"],
    )
    assert rc_bad != 0
    assert rep_bad["overall_status"] == "VIOLATED"
    assert any(
        p["kind"] == "reg_write_conflict"
        and p["req_id"] == "NSX-3.2-018"
        and p["status"] == "SAT"
        for p in rep_bad["properties"]
    )
    assert any(d["code"] == "V6001" for d in diags_bad)


def check_cli_edge_cases(
    standalone: Path | None, nsxc: Path | None, tmp: Path
) -> None:
    empty_nsx = tmp / "empty.nsx"
    empty_nsx.write_text("", encoding="utf-8")

    if standalone is not None:
        # 1. Empty file with --verify --verify-json must fail without leaving a report.
        empty_rep = tmp / "empty_standalone.verify.json"
        r_empty = subprocess.run(
            [
                str(standalone),
                "--verify",
                "--verify-json",
                str(empty_rep),
                str(empty_nsx),
            ],
            capture_output=True,
            text=True,
        )
        assert r_empty.returncode != 0 and not empty_rep.exists()

        # 2. --verify-json alone on a `simulation` module must bypass synth pruning.
        sim_src = tmp / "sim_safe.nsx"
        sim_src.write_text(
            "declare SimSafe simulation { input a; output y; }\n"
            "module SimSafe { y = a; }\n",
            encoding="utf-8",
        )
        sim_rep = tmp / "sim_safe.verify.json"
        r_sim = subprocess.run(
            [str(standalone), "--verify-json", str(sim_rep), str(sim_src)],
            capture_output=True,
            text=True,
        )
        assert r_sim.returncode == 0, r_sim.stderr
        assert json.loads(sim_rep.read_text(encoding="utf-8"))["passed"] is True

        # 3. --verify --lint --deny-warnings must honor --deny-warnings on W5001.
        warn_safe = tmp / "warn_safe.nsx"
        warn_safe.write_text(
            "declare WarnSafe { input a; output y; }\n"
            "module WarnSafe { wire unused_w; y = a; }\n",
            encoding="utf-8",
        )
        r_deny = subprocess.run(
            [
                str(standalone),
                "--verify",
                "--lint",
                "--deny-warnings",
                str(warn_safe),
            ],
            capture_output=True,
            text=True,
        )
        assert r_deny.returncode != 0 and "W5001" in r_deny.stderr

    if nsxc is not None:
        # 4. Empty file with nsxc --verify must fail, and nsxc --verify --emit-mlir
        #    on a safe module must emit the requested MLIR file!
        r_empty_c = subprocess.run(
            [str(nsxc), "--verify", str(empty_nsx)],
            capture_output=True,
            text=True,
        )
        assert r_empty_c.returncode != 0

        safe_mlir_src = tmp / "safe_mlir.nsx"
        safe_mlir_src.write_text(
            "declare SafeMlir { input a[4]; output y[4]; }\n"
            "module SafeMlir { y = a; }\n",
            encoding="utf-8",
        )
        out_mlir = tmp / "safe_out.mlir"
        r_mlir = subprocess.run(
            [
                str(nsxc),
                "--verify",
                "--emit-mlir",
                str(out_mlir),
                str(safe_mlir_src),
            ],
            capture_output=True,
            text=True,
        )
        assert r_mlir.returncode == 0, r_mlir.stderr
        assert out_mlir.is_file() and "SafeMlir" in out_mlir.read_text(encoding="utf-8")


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--standalone", type=Path, required=True)
    ap.add_argument("--nsxc", type=Path, default=None)
    ap.add_argument("--allow-missing-standalone", action="store_true")
    args = ap.parse_args()

    if not args.allow_missing_standalone:
        assert args.standalone.is_file(), f"Missing standalone binary: {args.standalone}"
    if args.nsxc is not None:
        assert args.nsxc.is_file(), f"Missing nsxc binary: {args.nsxc}"

    runners: list[Path] = []
    if args.standalone.is_file():
        runners.append(args.standalone)
    if args.nsxc is not None and args.nsxc.is_file():
        runners.append(args.nsxc)
    assert runners, f"Neither {args.standalone} nor {args.nsxc} exists"

    with tempfile.TemporaryDirectory(prefix="nsx_bmc_kind_") as td:
        tmp = Path(td)
        for idx, exe in enumerate(runners):
            sub = tmp / f"runner_{idx}_{exe.name}"
            sub.mkdir(parents=True, exist_ok=True)
            check_sim_runtime_hazards(exe, sub)
            check_reg_equal_val_and_delayed_cycle(exe, sub)
            check_multi_driver_and_safe_proofs(exe, sub)
            check_proc_pipeline_houdini_and_onehot(
                exe, args.nsxc if idx == 0 else None, sub
            )
        check_cli_edge_cases(
            args.standalone if args.standalone.is_file() else None,
            args.nsxc,
            tmp,
        )

    print("check_bmc_kinduction: all 5 safety categories (BMC & k-induction) passed")


if __name__ == "__main__":
    main()
