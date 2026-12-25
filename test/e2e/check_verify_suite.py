#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Comprehensive E2E formal verification matrix for V6001-V6005 & k-induction (#204)."""
from __future__ import annotations

import argparse
from dataclasses import dataclass
import json
from pathlib import Path
import subprocess
import tempfile


@dataclass(frozen=True)
class VerifyHarness:
    label: str
    binary: Path
    is_nsx_cli: bool

    def invoke(
        self,
        work_dir: Path,
        tag: str,
        source_text: str,
        *,
        bound: int = 4,
        prove: bool = False,
        top: str | None = None,
        circuit_opts: tuple[str, ...] = (),
        wave_ext: str | None = None,
    ) -> tuple[int, dict, str, Path | None]:
        case_dir = work_dir / tag
        case_dir.mkdir(parents=True, exist_ok=True)
        src_file = case_dir / "dut.nsx"
        src_file.write_text(source_text, encoding="utf-8", newline="\n")
        wave_file = (case_dir / f"trace.{wave_ext}") if wave_ext else None

        if self.is_nsx_cli and circuit_opts:
            opts_toml = ", ".join(f'"{o}"' for o in circuit_opts)
            top_line = f'top = "{top}"\n' if top else ""
            (case_dir / "nsx.toml").write_text(
                f'[package]\nname = "{tag}"\n[build]\n'
                f'sources = ["dut.nsx"]\n{top_line}options = [{opts_toml}]\n',
                encoding="utf-8",
                newline="\n",
            )
            cmd = [str(self.binary), "verify", "--json", "--bound", str(bound)]
            if prove:
                cmd.append("--prove")
            if wave_file:
                cmd.extend(["--wave", str(wave_file)])
            proc = subprocess.run(cmd, cwd=case_dir, capture_output=True, text=True)
            rep = json.loads(proc.stdout)
            return proc.returncode, rep, proc.stderr, wave_file

        if self.is_nsx_cli:
            cmd = [str(self.binary), "verify", "--json", "--bound", str(bound)]
            if prove:
                cmd.append("--prove")
            if top:
                cmd.extend(["--top", top])
            if wave_file:
                cmd.extend(["--wave", str(wave_file)])
            cmd.append(str(src_file))
            proc = subprocess.run(cmd, capture_output=True, text=True)
            rep = json.loads(proc.stdout)
            return proc.returncode, rep, proc.stderr, wave_file

        rep_file = case_dir / "report.json"
        cmd = [
            str(self.binary),
            "--verify",
            "--bound",
            str(bound),
            "--verify-json",
            str(rep_file),
            *circuit_opts,
        ]
        if prove:
            cmd.append("--prove")
        if top:
            cmd.extend(["--top", top])
        if wave_file:
            cmd.extend(["--wave", str(wave_file)])
        cmd.append(str(src_file))
        proc = subprocess.run(cmd, capture_output=True, text=True)
        assert rep_file.is_file(), f"{self.label} failed on {tag}: {proc.stderr}"
        rep = json.loads(rep_file.read_text(encoding="utf-8"))
        return proc.returncode, rep, proc.stderr, wave_file


def sat_props(rep: dict, code: str | None = None) -> list[dict]:
    return [
        p
        for p in rep["properties"]
        if p["status"] == "SAT" and (code is None or p["code"] == code)
    ]


def props_by_code(rep: dict, code: str) -> list[dict]:
    return [p for p in rep["properties"] if p["code"] == code]


def extract_vcd_symbols(vcd_body: str) -> dict[str, str]:
    mapping: dict[str, str] = {}
    for raw in vcd_body.splitlines():
        toks = raw.strip().split()
        if toks and toks[0] == "$enddefinitions":
            break
        if len(toks) >= 6 and toks[0] == "$var":
            mapping[toks[4]] = toks[3]
    return mapping


def vcd_section_after(vcd_body: str, marker: str) -> str:
    lines = vcd_body.splitlines()
    collecting = False
    acc: list[str] = []
    for ln in lines:
        s = ln.strip()
        if s == marker:
            collecting = True
            continue
        if collecting:
            if s.startswith("#"):
                break
            acc.append(s)
    return "\n".join(acc)


CHILD_HAZARD_DECL = """\
declare ChildHaz {
    input en1, en2, d1[4], d2[4];
    output q[4];
}
module ChildHaz {
    reg r[4] = 4'd0;
    if (en1) r := d1;
    if (en2) r := d2;
    q = r;
}
"""


def run_v6001_matrix(h: VerifyHarness, tmp: Path) -> None:
    # Violation 1: struct register same-field simultaneous write (s.a := x vs s := full_val)
    rc, rep, _, _ = h.invoke(
        tmp,
        "v6001_struct_bad",
        """\
struct Pair { a[4]; b[4]; };
declare StructBad {
    input c1, c2, x[4], full_val[8];
    output y[8];
}
module StructBad {
    Pair reg s = 0;
    if (c1) s.a := x;
    if (c2) s := full_val;
    y = s;
}
""",
    )
    assert rc != 0 and rep["overall_status"] == "VIOLATED"
    hits = sat_props(rep, "V6001")
    assert any(p["target"] == "s.a" and p["req_id"] == "NSX-3.2-018" for p in hits), hits

    # Violation 2: proc_name work(arg_r) concurrent invocation from two any branches
    rc, rep, _, _ = h.invoke(
        tmp,
        "v6001_proc_bad",
        """\
declare ProcBad {
    input c1, c2, d1[4], d2[4];
    output y[4];
}
module ProcBad {
    reg arg_r[4] = 4'd0;
    proc_name work(arg_r);
    any {
        c1: work(d1);
        c2: work(d2);
    }
    proc work {
        finish;
    }
    y = arg_r;
}
""",
    )
    assert rc != 0 and rep["overall_status"] == "VIOLATED"
    assert any(p["target"] == "arg_r" for p in sat_props(rep, "V6001"))

    # Violation 3: seq 3-step block reaching conflict at exact violation_cycle == 2
    seq_src = """\
declare Seq3Bad {
    input a, b;
    output y[4];
    func_in go();
}
module Seq3Bad {
    reg r[4] = 4'd0;
    func go seq {
        ;
        ;
        {
            if (a) r := 4'd3;
            if (b) r := 4'd4;
        }
    }
    y = r;
}
"""
    rc_b1, rep_b1, _, _ = h.invoke(tmp, "v6001_seq_b1", seq_src, bound=1)
    assert rc_b1 == 0 and rep_b1["overall_status"] == "SAFE"
    rc_b3, rep_b3, _, _ = h.invoke(tmp, "v6001_seq_b3", seq_src, bound=3)
    assert rc_b3 != 0 and rep_b3["overall_status"] == "VIOLATED"
    r_hits = [p for p in sat_props(rep_b3, "V6001") if p["target"] == "r"]
    assert r_hits and min(p["violation_cycle"] for p in r_hits) == 2, r_hits

    # Violation 4: Child u[2] array where parent keeps u[0] safe and triggers u[1] conflict
    rc, rep, _, _ = h.invoke(
        tmp,
        "v6001_child_arr_bad",
        CHILD_HAZARD_DECL
        + """\
declare ParentArrBad {
    input c1, c2, x[4], z[4];
    output y[4];
}
module ParentArrBad {
    ChildHaz u[2];
    u[0].en1 = c1;
    u[0].en2 = 1'b0;
    u[0].d1 = x;
    u[0].d2 = z;
    u[1].en1 = c1;
    u[1].en2 = c2;
    u[1].d1 = x;
    u[1].d2 = z;
    y = u[0].q ^ u[1].q;
}
""",
        top="ParentArrBad",
    )
    assert rc != 0 and rep["overall_status"] == "VIOLATED"
    v6001_all = props_by_code(rep, "V6001")
    assert [p["status"] for p in v6001_all] == ["UNSAT", "SAT"], v6001_all

    # OK/Proved 1: disjoint struct member writes
    rc, rep, _, _ = h.invoke(
        tmp,
        "v6001_struct_ok",
        """\
struct PairOk { a[4]; b[4]; };
declare StructOk {
    input c1, c2, x[4], z[4];
    output y[8];
}
module StructOk {
    PairOk reg s = 0;
    if (c1) s.a := x;
    if (c2) s.b := z;
    y = s;
}
""",
        prove=True,
    )
    assert rc == 0 and rep["overall_status"] == "PROVED"

    # OK/Proved 2: alt mutually-exclusive proc & func_self callers
    rc, rep, _, _ = h.invoke(
        tmp,
        "v6001_alt_proc_ok",
        """\
declare AltCallerOk {
    input c1, c2, x[4], z[4];
    output y[4];
}
module AltCallerOk {
    reg acc[4] = 4'd0;
    wire arg_w[4], res_w[4];
    proc_name step(acc);
    func_self bump(arg_w) : res_w;
    func bump {
        res_w = arg_w + 4'd1;
    }
    if (!step) {
        alt {
            c1: step(bump(x));
            c2: step(bump(z));
        }
    }
    proc step {
        finish;
    }
    y = acc;
}
""",
        prove=True,
    )
    assert rc == 0 and rep["overall_status"] == "PROVED", rep

    # OK/Proved 3: Parent constraining hazard-capable Child u[2] safely
    rc, rep, _, _ = h.invoke(
        tmp,
        "v6001_child_arr_ok",
        CHILD_HAZARD_DECL
        + """\
declare ParentArrOk {
    input sel, x[4], z[4];
    output y[4];
}
module ParentArrOk {
    ChildHaz u[2];
    u[0].en1 = sel;
    u[0].en2 = ~sel;
    u[0].d1 = x;
    u[0].d2 = z;
    u[1].en1 = sel;
    u[1].en2 = 1'b0;
    u[1].d1 = x;
    u[1].d2 = z;
    y = u[0].q + u[1].q;
}
""",
        top="ParentArrOk",
        prove=True,
    )
    assert rc == 0 and rep["overall_status"] == "PROVED"
    assert len(props_by_code(rep, "V6001")) == 2

    # OK/Proved 4: --compat nsl child u.p_reset held active masking child reg conflict
    rc, rep, _, _ = h.invoke(
        tmp,
        "v6001_child_preset_ok",
        """\
declare ChildRst interface {
    input m_clock, p_reset, do, en2;
    output q[4];
}
module ChildRst {
    reg r[4] = 4'd0;
    if (do) r := 4'd1;
    if (en2) r := 4'd2;
    q = r;
}
declare ParentRstMask {
    input a, b;
    output y[4];
}
module ParentRstMask {
    ChildRst u;
    u.m_clock = m_clock;
    u.p_reset = 1'b1;
    u.do = a;
    u.en2 = b;
    y = u.q;
}
""",
        top="ParentRstMask",
        prove=True,
        circuit_opts=("--compat", "nsl"),
    )
    assert rc == 0 and rep["overall_status"] == "PROVED", rep
    assert len(props_by_code(rep, "V6001")) == 1


def run_v6002_matrix(h: VerifyHarness, tmp: Path) -> None:
    # Violation 1: delayed multi-cycle V6002 (cycle == 2) as sole violation + VCD/JSON check
    delayed_fsm_src = """\
declare DelayedFsmOnly {
    input step, g1, g2;
    output st_code[2];
}
module DelayedFsmOnly {
    state_name S0, S1, S2;
    first_state S0;
    state S0 {
        st_code = 2'd0;
        if (step) goto S1;
    }
    state S1 {
        st_code = 2'd1;
        if (step) goto S2;
    }
    state S2 {
        st_code = 2'd2;
        if (g1) goto S0;
        if (g2) goto S1;
    }
}
"""
    rc, rep, _, vcd_p = h.invoke(
        tmp, "v6002_delayed_vcd", delayed_fsm_src, bound=4, wave_ext="vcd"
    )
    assert rc != 0 and rep["overall_status"] == "VIOLATED"
    sats = sat_props(rep)
    assert len(sats) == 1 and sats[0]["code"] == "V6002"
    assert sats[0]["req_id"] == "NSX-4.3-015" and sats[0]["violation_cycle"] == 2
    assert vcd_p is not None and vcd_p.is_file()
    vcd_txt = vcd_p.read_text(encoding="utf-8")
    syms = extract_vcd_symbols(vcd_txt)
    fsm_st_id = syms["FSM_state"]
    for tok in ("sS0", "sS1", "sS2", "sX"):
        assert f"{tok} {fsm_st_id}" in vcd_txt, f"Missing {tok} in VCD:\n{vcd_txt}"

    rc_j, _, _, json_p = h.invoke(
        tmp, "v6002_delayed_json", delayed_fsm_src, bound=4, wave_ext="json"
    )
    assert rc_j != 0 and json_p is not None and json_p.is_file()
    wjson = json.loads(json_p.read_text(encoding="utf-8"))
    assert wjson["violation_cycle"] == 2
    assert wjson["violated_property"]["code"] == "V6002"
    fsm_sig = next(s for s in wjson["signals"] if s["kind"] == "fsm")
    assert fsm_sig["state_names"] == ["S0", "S1", "S2"]

    # Violation 2: any { c1: goto S1; c2: goto S2; }
    rc, rep, _, _ = h.invoke(
        tmp,
        "v6002_any_bad",
        """\
declare FsmAnyBad {
    input c1, c2;
    output y;
}
module FsmAnyBad {
    state_name A, B, C;
    first_state A;
    y = c1;
    state A {
        any {
            c1: goto B;
            c2: goto C;
        }
    }
    state B { goto A; }
    state C { goto A; }
}
""",
    )
    assert rc != 0 and len(sat_props(rep, "V6002")) == 1

    # Violation 3: proc-owned FSM conflicting only after proc activation
    proc_fsm_src = """\
declare ProcFsmBad {
    input start, a, b;
    output active;
}
module ProcFsmBad {
    proc_name worker();
    active = worker;
    if (start && !worker) worker();
    proc worker {
        state_name P0, P1, P2;
        first_state P0;
        state P0 {
            if (a) goto P1;
            if (b) goto P2;
        }
        state P1 { finish; }
        state P2 { finish; }
    }
}
"""
    rc0, rep0, _, _ = h.invoke(tmp, "v6002_procfsm_b0", proc_fsm_src, bound=0)
    assert rc0 == 0 and rep0["overall_status"] == "SAFE"
    rc2, rep2, _, _ = h.invoke(tmp, "v6002_procfsm_b2", proc_fsm_src, bound=2)
    assert rc2 != 0 and rep2["overall_status"] == "VIOLATED"
    pf_hits = sat_props(rep2, "V6002")
    assert pf_hits and pf_hits[0]["violation_cycle"] == 1

    # OK/Proved 1 & 2: alt priority transitions + parallel same-target goto S1
    rc, rep, _, _ = h.invoke(
        tmp,
        "v6002_alt_and_same_ok",
        """\
declare FsmSafe {
    input c1, c2;
    output y[2];
}
module FsmSafe {
    state_name S0, S1, S2;
    first_state S0;
    state S0 {
        y = 2'd0;
        if (c1) goto S1;
        if (c2) goto S1;
    }
    state S1 {
        y = 2'd1;
        alt {
            c1: goto S2;
            c2: goto S0;
            else: goto S1;
        }
    }
    state S2 {
        y = 2'd2;
        goto S0;
    }
}
""",
        prove=True,
    )
    assert rc == 0 and rep["overall_status"] == "PROVED"

    # OK/Proved 3: uninvoked proc FSM with internal conflict guards -> PROVED unreachable
    rc, rep, _, _ = h.invoke(
        tmp,
        "v6002_uninvoked_proc_ok",
        """\
declare UninvokedProcFsm {
    input a, b;
    output active;
}
module UninvokedProcFsm {
    proc_name dormant();
    active = dormant;
    proc dormant {
        state_name P0, P1, P2;
        first_state P0;
        state P0 {
            if (a) goto P1;
            if (b) goto P2;
        }
        state P1 { finish; }
        state P2 { finish; }
    }
}
""",
        prove=True,
    )
    assert rc == 0 and rep["overall_status"] == "PROVED"
    assert len(props_by_code(rep, "V6002")) == 1


def run_v6003_matrix(h: VerifyHarness, tmp: Path) -> None:
    # Violation 1: equal-data simultaneous writes to same valid address -> SAT
    rc, rep, _, _ = h.invoke(
        tmp,
        "v6003_eq_data_bad",
        """\
declare MemEqDataBad {
    input w1, w2, addr[2], din[8];
    output dout[8];
}
module MemEqDataBad {
    mem m[4][8];
    if (w1) m[addr] := din;
    if (w2) m[addr] := din;
    dout = m[2'd0];
}
""",
    )
    assert rc != 0 and len(sat_props(rep, "V6003")) == 1

    # Violation 2: multi-cycle pointer convergence (p0=0 +2, p1=2 +1 -> collide at addr=4 on cycle 2)
    conv_src = """\
declare MemPtrConverge {
    input d0[4], d1[4];
    output y[4];
}
module MemPtrConverge {
    mem m[8][4];
    reg p0[3] = 3'd0;
    reg p1[3] = 3'd2;
    m[p0] := d0;
    m[p1] := d1;
    p0 := p0 + 3'd2;
    p1 := p1 + 3'd1;
    y = m[3'd0];
}
"""
    rc1, rep1, _, _ = h.invoke(tmp, "v6003_conv_b1", conv_src, bound=1)
    assert rc1 == 0 and rep1["overall_status"] == "SAFE"
    rc3, rep3, _, _ = h.invoke(tmp, "v6003_conv_b3", conv_src, bound=3)
    assert rc3 != 0 and rep3["overall_status"] == "VIOLATED"
    c_hits = sat_props(rep3, "V6003")
    assert len(c_hits) == 1 and c_hits[0]["violation_cycle"] == 2

    # Violation 3: runtime write overlapping generate clear loop + distinct static const pruning check
    rc, rep, _, _ = h.invoke(
        tmp,
        "v6003_gen_clear_bad",
        """\
declare MemGenClear {
    input clr, we, waddr[2], wdata[8];
    output y[8];
}
module MemGenClear {
    mem m[4][8];
    integer i;
    generate (i = 0; i < 4; i = i + 1) {
        if (clr) m[i] := 8'h00;
    }
    if (we) m[waddr] := wdata;
    y = m[2'd0];
}
""",
    )
    assert rc != 0 and rep["overall_status"] == "VIOLATED"
    # C(4, 2) = 6 distinct static constant pairs (0..3) MUST be pruned, leaving exact 4 pairs!
    v6003_gen = props_by_code(rep, "V6003")
    assert len(v6003_gen) == 4, f"Expected 4 V6003 properties after static pruning, got {len(v6003_gen)}"
    assert all(p["status"] == "SAT" for p in v6003_gen)

    # Leading-zero / differing-width static constant addresses (2'h1 vs 4'h01 == same addr 1) MUST NOT be pruned!
    rc_w, rep_w, _, _ = h.invoke(
        tmp,
        "v6003_same_const_diff_width",
        """\
declare SameConstWidth {
    input w1, w2;
    output y[4];
}
module SameConstWidth {
    mem m[4][4];
    if (w1) m[2'h1] := 4'hA;
    if (w2) m[4'h01] := 4'hB;
    y = m[2'd1];
}
""",
    )
    assert rc_w != 0 and len(sat_props(rep_w, "V6003")) == 1

    # OK 1: OOB-address non-hazard boundary (depth-5 mem where ports 0 & 1 only collide at addr >= 5)
    rc, rep, _, _ = h.invoke(
        tmp,
        "v6003_oob_boundary",
        """\
declare OobBoundary {
    input w0, w1, d0[8], d1[8];
    output y[8];
}
module OobBoundary {
    mem m[5][8];
    wire a_oob[3];
    a_oob = 3'd5;
    if (w0) m[a_oob] := d0;
    if (w1) m[a_oob] := d1;
    y = m[3'd0];
}
""",
    )
    assert rc != 0 and rep["overall_status"] == "VIOLATED"
    haz = props_by_code(rep, "V6003")
    assert len(haz) == 1 and haz[0]["status"] == "UNSAT", haz
    assert len(sat_props(rep, "V6004")) == 2

    # OK/Proved 2: lockstep odd/even ring pointers (wptr0=0, wptr1=1, both +2 mod 4) -> PROVED at k >= 1
    rc, rep, _, _ = h.invoke(
        tmp,
        "v6003_odd_even_ring_ok",
        """\
declare OddEvenRing {
    input d0[8], d1[8], raddr[2];
    output y[8];
}
module OddEvenRing {
    mem m[4][8];
    reg wptr0[2] = 2'd0;
    reg wptr1[2] = 2'd1;
    m[wptr0] := d0;
    m[wptr1] := d1;
    wptr0 := wptr0 + 2'd2;
    wptr1 := wptr1 + 2'd2;
    y = m[raddr];
}
""",
        bound=2,
        prove=True,
    )
    assert rc == 0 and rep["overall_status"] == "PROVED", rep
    ring_haz = props_by_code(rep, "V6003")
    assert len(ring_haz) == 1 and ring_haz[0]["induction_depth"] >= 1


def run_v6004_matrix(h: VerifyHarness, tmp: Path) -> None:
    # Violation 1: depth-5 off-by-one counter (0..5 -> SAFE at bound 4, VIOLATED at cycle == 5)
    off_by_one_src = """\
declare Depth5OffByOne {
    output y[8];
}
module Depth5OffByOne {
    mem tbl[5][8];
    reg cnt[3] = 3'd0;
    if (cnt == 3'd5) {
        cnt := 3'd0;
    } else {
        cnt := cnt + 3'd1;
    }
    y = tbl[cnt];
}
"""
    rc4, rep4, _, _ = h.invoke(tmp, "v6004_cnt_b4", off_by_one_src, bound=4)
    assert rc4 == 0 and rep4["overall_status"] == "SAFE"
    rc5, rep5, _, _ = h.invoke(tmp, "v6004_cnt_b5", off_by_one_src, bound=5)
    assert rc5 != 0 and rep5["overall_status"] == "VIOLATED"
    oob_hits = sat_props(rep5, "V6004")
    assert len(oob_hits) == 1 and oob_hits[0]["violation_cycle"] == 5

    # Violation 2: delayed OOB read (cycle == 2) as sole violation + --wave .vcd & .json
    delayed_oob_src = """\
declare DelayedOobRead {
    output y[8];
}
module DelayedOobRead {
    mem rom[4][8];
    reg idx[3] = 3'd2;
    idx := idx + 3'd1;
    y = rom[idx];
}
"""
    rc_v, rep_v, _, vcd_p = h.invoke(
        tmp, "v6004_delayed_vcd", delayed_oob_src, bound=4, wave_ext="vcd"
    )
    assert rc_v != 0 and len(sat_props(rep_v)) == 1
    assert sat_props(rep_v)[0]["code"] == "V6004" and sat_props(rep_v)[0]["violation_cycle"] == 2
    assert vcd_p is not None and vcd_p.is_file()
    vtxt = vcd_p.read_text(encoding="utf-8")
    vsyms = extract_vcd_symbols(vtxt)
    assert "rom_oob_read" in vsyms
    assert f"x{vsyms['rom_oob_read']}" in vcd_section_after(vtxt, "#20")

    rc_j, _, _, json_p = h.invoke(
        tmp, "v6004_delayed_json", delayed_oob_src, bound=4, wave_ext="json"
    )
    assert rc_j != 0 and json_p is not None and json_p.is_file()
    jdata = json.loads(json_p.read_text(encoding="utf-8"))
    assert jdata["violation_cycle"] == 2 and jdata["violated_property"]["code"] == "V6004"

    # Violation 3: unclamped inout bus used as memory index
    rc, rep, _, _ = h.invoke(
        tmp,
        "v6004_inout_idx_bad",
        """\
declare InoutIdxBad {
    input oe;
    inout bus[3];
    output y[8];
}
module InoutIdxBad {
    mem tbl[5][8];
    if (oe) bus = 3'd2;
    y = tbl[bus];
}
""",
    )
    assert rc != 0 and len(sat_props(rep, "V6004")) == 1

    # OK/Proved 1 & 2: short-circuit guarded reads (if + mux) & nested guarded read inside memory write
    rc, rep, _, _ = h.invoke(
        tmp,
        "v6004_guarded_and_nested_ok",
        """\
declare GuardedMemOk {
    input idx[3], we;
    output y_reg[2], y_mux[2], y_m2[8];
}
module GuardedMemOk {
    mem tbl[5][2];
    mem m2[4][8];
    reg r[2] = 2'd0;
    if (idx < 3'd5) {
        r := tbl[idx];
    }
    y_reg = r;
    y_mux = if (idx < 3'd5) tbl[idx] else 2'd0;
    if (we && (idx < 3'd5)) {
        m2[tbl[idx]] := 8'hA5;
    }
    y_m2 = m2[2'd0];
}
""",
        prove=True,
    )
    assert rc == 0 and rep["overall_status"] == "PROVED", rep
    assert len(props_by_code(rep, "V6004")) >= 3


CHILD_REQ_DECL = """\
declare ReqChild {
    input x[4];
    output q[4];
    func_in req(x);
}
module ReqChild {
    func req {
        q = x + 4'd1;
    }
}
"""


def run_v6005_matrix(h: VerifyHarness, tmp: Path) -> None:
    # Violation 1: --bound 0 pure combinational conflict (cycle == 0)
    rc, rep, _, _ = h.invoke(
        tmp,
        "v6005_bound0_bad",
        """\
declare CombB0Bad {
    input c1, c2;
    output y[8];
}
module CombB0Bad {
    if (c1) y = 8'hAA;
    if (c2) y = 8'h55;
}
""",
        bound=0,
    )
    assert rc != 0 and rep["overall_status"] == "VIOLATED"
    hits = sat_props(rep, "V6005")
    assert len(hits) == 1 and hits[0]["violation_cycle"] == 0

    # Violation 2: parent calling child u.req(a) and u.req(b) concurrently with a != b
    rc, rep, _, _ = h.invoke(
        tmp,
        "v6005_child_req_bad",
        CHILD_REQ_DECL
        + """\
declare ParentReqBad {
    input c1, c2, a[4], b[4];
    output y[4];
}
module ParentReqBad {
    ReqChild u;
    if (c1) u.req(a);
    if (c2) u.req(b);
    y = u.q;
}
""",
        top="ParentReqBad",
        bound=0,
    )
    assert rc != 0 and any(p["target"] == "u.x" for p in sat_props(rep, "V6005"))

    # Violation 3: output port read back on RHS (__out_y shadow wire reported cleanly as y)
    rc, rep, stderr, vcd_p = h.invoke(
        tmp,
        "v6005_out_readback_bad",
        """\
declare OutReadback {
    input c1, c2, a[4], b[4];
    output y[4], z[4];
}
module OutReadback {
    if (c1) y = a;
    if (c2) y = b;
    z = y + 4'd1;
}
""",
        bound=1,
        wave_ext="vcd",
    )
    assert rc != 0 and rep["overall_status"] == "VIOLATED"
    out_hits = sat_props(rep, "V6005")
    assert len(out_hits) == 1 and out_hits[0]["target"] == "y"
    assert "__out_y" not in json.dumps(rep) and "__out_y" not in stderr
    assert vcd_p is not None and vcd_p.is_file()
    vtxt = vcd_p.read_text(encoding="utf-8")
    vsyms = extract_vcd_symbols(vtxt)
    assert "y" in vsyms and "__out_y" not in vsyms
    assert "Violated: NSX-5.3-017 [V6005]" in vtxt

    # OK/Proved 1: inout tri-state exemption (NSX-5.3-035) -> 0 V6005 properties, PROVED
    rc, rep, _, _ = h.invoke(
        tmp,
        "v6005_inout_exempt_ok",
        """\
declare TriExempt {
    input oe1, oe2, d1[8], d2[8];
    inout io[8];
    output mon[8];
}
module TriExempt {
    if (oe1) io = d1;
    if (oe2) io = d2;
    mon = io;
}
""",
        bound=1,
        prove=True,
    )
    assert rc == 0 and rep["overall_status"] == "PROVED"
    assert props_by_code(rep, "V6005") == []

    # OK/Proved 2 & 3: --bound 0 --prove pure combinational func_self/child mux + identical u.req(x)
    rc, rep, _, _ = h.invoke(
        tmp,
        "v6005_comb_prove_ok",
        CHILD_REQ_DECL
        + """\
declare CombMuxOk {
    input c1, c2, x[4], z[4];
    output y1[4], y2[4];
}
module CombMuxOk {
    ReqChild u_same, u_alt;
    wire arg_w[4], out_w[4];
    func_self mix(arg_w) : out_w;
    func mix {
        out_w = arg_w ^ 4'hF;
    }
    if (c1) u_same.req(x);
    if (c2) u_same.req(x);
    alt {
        c1: u_alt.req(mix(x));
        c2: u_alt.req(mix(z));
        else: u_alt.req(4'd0);
    }
    y1 = u_same.q;
    y2 = u_alt.q;
}
""",
        top="CombMuxOk",
        bound=0,
        prove=True,
    )
    assert rc == 0 and rep["overall_status"] == "PROVED", rep
    assert all(p["induction_depth"] == 0 for p in rep["properties"])


def run_clock_reset_compat_and_kinduction(h: VerifyHarness, tmp: Path) -> None:
    # 1. Non-default clock/reset: active-low, falling edge, sync, clk_i, rst_ni + VCD & JSON metadata
    clk_opts = (
        "--reset-polarity",
        "active-low",
        "--clock-edge",
        "falling",
        "--reset-mode",
        "sync",
        "--clock-name",
        "clk_i",
        "--reset-name",
        "rst_ni",
    )
    clk_src = """\
declare CustomClkRst {
    input c1, c2;
    output y[4];
}
module CustomClkRst {
    reg r[4] = 4'd3;
    if (c1) r := 4'd9;
    if (c2) r := 4'd6;
    y = r;
}
"""
    rc_v, _, _, vcd_p = h.invoke(
        tmp, "clk_rst_vcd", clk_src, bound=2, circuit_opts=clk_opts, wave_ext="vcd"
    )
    assert rc_v != 0 and vcd_p is not None and vcd_p.is_file()
    vtxt = vcd_p.read_text(encoding="utf-8")
    syms = extract_vcd_symbols(vtxt)
    assert "clk_i" in syms and "rst_ni" in syms
    sec0 = vcd_section_after(vtxt, "#0")
    sec5 = vcd_section_after(vtxt, "#5")
    assert f"0{syms['clk_i']}" in sec0
    assert f"1{syms['rst_ni']}" in sec0
    assert f"1{syms['clk_i']}" in sec5

    rc_j, _, _, json_p = h.invoke(
        tmp, "clk_rst_json", clk_src, bound=2, circuit_opts=clk_opts, wave_ext="json"
    )
    assert rc_j != 0 and json_p is not None and json_p.is_file()
    wmeta = json.loads(json_p.read_text(encoding="utf-8"))
    assert wmeta["clock"] == {"name": "clk_i", "edge": "falling"}
    assert wmeta["reset"] == {"name": "rst_ni", "polarity": "active-low"}
    rst_sig = next(s for s in wmeta["signals"] if s["name"] == "rst_ni")
    assert rst_sig["values_bin"] == ["1"]

    # 2. 4-stage shift-register pipeline into depth-5 mem: bound 3 -> INCONCLUSIVE (V6000), bound 4 -> PROVED (depth 4)
    pipe4_src = """\
declare ShiftPipe4 {
    input din[3];
    output dout[8];
}
module ShiftPipe4 {
    mem lut[5][8];
    reg s0[3] = 3'd0;
    reg s1[3] = 3'd0;
    reg s2[3] = 3'd0;
    reg s3[3] = 3'd0;
    s0 := if (din < 3'd5) din else 3'd0;
    s1 := s0;
    s2 := s1;
    s3 := s2;
    dout = lut[s3];
}
"""
    rc3, rep3, _, _ = h.invoke(tmp, "pipe4_k3", pipe4_src, bound=3, prove=True)
    assert rc3 != 0 and rep3["overall_status"] == "INCONCLUSIVE"
    assert any(d["code"] == "V6000" and d["severity"] == "warning" for d in rep3["diagnostics"])

    rc4, rep4, _, _ = h.invoke(tmp, "pipe4_k4", pipe4_src, bound=4, prove=True)
    assert rc4 == 0 and rep4["overall_status"] == "PROVED"
    oob_p = props_by_code(rep4, "V6004")
    assert len(oob_p) == 1 and oob_p[0]["induction_depth"] == 4

    # 3. --compat nsl legacy .{a, b} := x + reserved port identifier (input do;) -> PROVED
    rc_c, rep_c, _, _ = h.invoke(
        tmp,
        "compat_nsl_destructure",
        """\
declare CompatDestruct {
    input do, x[8];
    output y[8];
}
module CompatDestruct {
    reg a[4] = 4'd0, b[4] = 4'd0;
    if (do) {
        .{a, b} := x;
    }
    y = {a, b};
}
""",
        bound=3,
        prove=True,
        circuit_opts=("--compat", "nsl"),
    )
    assert rc_c == 0 and rep_c["overall_status"] == "PROVED"


def run_nsx_toml_transitive_workspace(nsx_bin: Path, tmp: Path) -> None:
    ws = tmp / "transitive_ws"
    leaf = ws / "leaf"
    mid = ws / "mid"
    app_bad = ws / "app_bad"
    app_ok = ws / "app_ok"
    for pkg in (leaf, mid, app_bad, app_ok):
        (pkg / "src").mkdir(parents=True, exist_ok=True)

    (leaf / "nsx.toml").write_text(
        '[package]\nname = "leaf"\n[build]\nsources = ["src/leaf.nsx"]\n',
        encoding="utf-8",
        newline="\n",
    )
    (leaf / "src" / "leaf.nsx").write_text(
        "declare LeafLut {\n    input idx[3];\n    output val[8];\n}\n"
        "module LeafLut {\n    mem rom[5][8];\n    val = rom[idx];\n}\n",
        encoding="utf-8",
        newline="\n",
    )

    (mid / "nsx.toml").write_text(
        '[package]\nname = "mid"\n[build]\nsources = ["src/mid.nsx"]\n'
        '[dependencies]\nleaf = { path = "../leaf" }\n',
        encoding="utf-8",
        newline="\n",
    )
    (mid / "src" / "mid.nsx").write_text(
        "declare MidBridge {\n    input mid_idx[3];\n    output mid_val[8];\n}\n"
        "module MidBridge {\n    LeafLut leaf_u;\n"
        "    leaf_u.idx = mid_idx;\n    mid_val = leaf_u.val;\n}\n",
        encoding="utf-8",
        newline="\n",
    )

    (app_bad / "nsx.toml").write_text(
        '[package]\nname = "app_bad"\n[build]\nsources = ["src/app.nsx"]\ntop = "AppBad"\n'
        '[dependencies]\nmid = { path = "../mid" }\n',
        encoding="utf-8",
        newline="\n",
    )
    (app_bad / "src" / "app.nsx").write_text(
        "declare AppBad {\n    input raw_idx[3];\n    output out_v[8];\n}\n"
        "module AppBad {\n    MidBridge mid_u;\n"
        "    mid_u.mid_idx = raw_idx;\n    out_v = mid_u.mid_val;\n}\n",
        encoding="utf-8",
        newline="\n",
    )

    (app_ok / "nsx.toml").write_text(
        '[package]\nname = "app_ok"\n[build]\nsources = ["src/app.nsx"]\ntop = "AppOk"\n'
        '[dependencies]\nmid = { path = "../mid" }\n',
        encoding="utf-8",
        newline="\n",
    )
    (app_ok / "src" / "app.nsx").write_text(
        "declare AppOk {\n    input raw_idx[3];\n    output out_v[8];\n}\n"
        "module AppOk {\n    MidBridge mid_u;\n"
        "    mid_u.mid_idx = if (raw_idx < 3'd5) raw_idx else 3'd0;\n"
        "    out_v = mid_u.mid_val;\n}\n",
        encoding="utf-8",
        newline="\n",
    )

    p_bad = subprocess.run(
        [str(nsx_bin), "verify", "--json", "--bound", "2"],
        cwd=app_bad,
        capture_output=True,
        text=True,
    )
    assert p_bad.returncode != 0
    rep_bad = json.loads(p_bad.stdout)
    assert rep_bad["overall_status"] == "VIOLATED"
    bad_hits = sat_props(rep_bad, "V6004")
    assert len(bad_hits) == 1
    assert "leaf.nsx" in bad_hits[0]["primary_loc"]["file"]
    assert bad_hits[0]["target"] == "mid_u.leaf_u.rom"

    p_ok = subprocess.run(
        [str(nsx_bin), "verify", "--prove", "--json", "--bound", "2"],
        cwd=app_ok,
        capture_output=True,
        text=True,
    )
    assert p_ok.returncode == 0, p_ok.stderr
    rep_ok = json.loads(p_ok.stdout)
    assert rep_ok["overall_status"] == "PROVED"


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--nsx", type=Path, default=None)
    ap.add_argument("--standalone", type=Path, default=None)
    ap.add_argument("--nsxc", type=Path, default=None)
    args = ap.parse_args()

    harnesses: list[VerifyHarness] = []
    if args.nsx is not None and args.nsx.is_file():
        harnesses.append(VerifyHarness("nsx", args.nsx.resolve(), True))
    if args.standalone is not None and args.standalone.is_file():
        harnesses.append(VerifyHarness("standalone", args.standalone.resolve(), False))
    if args.nsxc is not None and args.nsxc.is_file():
        harnesses.append(VerifyHarness("nsxc", args.nsxc.resolve(), False))
    assert harnesses, "No valid verification executable provided"

    with tempfile.TemporaryDirectory(prefix="nsx_verify_suite_") as td:
        root = Path(td)
        for h in harnesses:
            sub = root / h.label
            sub.mkdir(parents=True, exist_ok=True)
            run_v6001_matrix(h, sub)
            run_v6002_matrix(h, sub)
            run_v6003_matrix(h, sub)
            run_v6004_matrix(h, sub)
            run_v6005_matrix(h, sub)
            run_clock_reset_compat_and_kinduction(h, sub)
        if args.nsx is not None and args.nsx.is_file():
            run_nsx_toml_transitive_workspace(args.nsx.resolve(), root)

    labels = ", ".join(h.label for h in harnesses)
    print(f"check_verify_suite: comprehensive V6001-V6005 matrix passed ({labels})")


if __name__ == "__main__":
    main()
