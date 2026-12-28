#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""E2E regression test for -O0 vs -O2 Verilator & LEC semantic equivalence (#121)."""
from __future__ import annotations

import argparse
from dataclasses import dataclass
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

REPO_ROOT = Path(__file__).resolve().parents[2]


@dataclass(frozen=True)
class ToolEnv:
    nsx_bin: Path
    nsxc_bin: Path
    firtool_bin: Path
    verilator_bin: Path
    nsx_tv_bin: Path | None
    work_dir: Path
    env: dict[str, str]


@dataclass(frozen=True)
class EquivCase:
    name: str
    top_module: str
    sources: dict[str, str]
    extra_flags: tuple[str, ...]
    in_ports: tuple[tuple[str, int], ...]
    out_ports: tuple[tuple[str, int], ...]
    check_lean: bool = False


FSM_SIGNED_NSX = """\
declare FsmSignedCtrl {
    input start_ev, mode_neg, dx[6], dy[6];
    output valid_o, acc_o[12], phase_o[2];
}
module FsmSignedCtrl {
    reg acc_r[12] = 12'h010;
    wire prod_w[12];
    state_name PH_IDLE, PH_MAC, PH_EMIT;
    first_state PH_IDLE;

    prod_w = (12#(dx) * 12#(dy)) - 12'h005;

    state PH_IDLE {
        phase_o = 2'd0;
        valid_o = 1'b0;
        if (start_ev) {
            acc_r := 12#(dx);
            goto PH_MAC;
        }
    }
    state PH_MAC {
        phase_o = 2'd1;
        valid_o = 1'b0;
        if (mode_neg) acc_r := acc_r - prod_w;
        else acc_r := acc_r + prod_w;
        goto PH_EMIT;
    }
    state PH_EMIT {
        phase_o = 2'd2;
        valid_o = 1'b1;
        acc_r := acc_r ^ 12'h0A5;
        goto PH_IDLE;
    }
    acc_o = acc_r;
}
"""

PROC_SEQ_NSX = """\
declare ProcSeqEngine {
    input kick_p, kick_s, seed_v[8];
    output p_res[8], s_res[8], active_o;
}
module ProcSeqEngine {
    reg p_reg[8] = 8'h00;
    reg p_out_r[8] = 8'h12;
    reg s_acc_r[8] = 8'h03;
    reg s_idx_r[3] = 3'd0;
    proc_name P_STAGE1(p_reg), P_STAGE2(p_reg);

    if (kick_p && !P_STAGE1 && !P_STAGE2) {
        P_STAGE1(seed_v);
    }
    proc P_STAGE1 {
        P_STAGE2((p_reg << 1) + 8'h07);
    }
    proc P_STAGE2 {
        p_out_r := p_out_r ^ p_reg;
        finish;
    }

    if (kick_s) {
        seq {
            for (s_idx_r := 3'd0; s_idx_r < 3'd3; s_idx_r++) {
                s_acc_r := s_acc_r + {5'd0, s_idx_r} + (seed_v & 8'h0F);
            }
        }
    }

    p_res = p_out_r;
    s_res = s_acc_r;
    active_o = P_STAGE1 | P_STAGE2;
}
"""

STRUCT_MUX_NSX = """\
struct PacketHdr {
    tag[3];
    len_v[5];
};

declare StructMuxPipe {
    input wr_en, prio_hi, sel_idx[2], raw_in[8];
    output pkt_out[8], score_out[8];
}
module StructMuxPipe {
    PacketHdr wire in_hdr;
    PacketHdr reg cur_hdr = {3'd2, 5'd9};
    wire oh_w[4], lane_w[8];

    in_hdr.tag = raw_in[7:5];
    in_hdr.len_v = raw_in[4:0];
    if (wr_en) cur_hdr := in_hdr;

    oh_w = 4'b0001 << sel_idx;
    any {
        oh_w[0]: lane_w = {cur_hdr.tag, cur_hdr.len_v} ^ 8'h3C;
        oh_w[1]: lane_w = {cur_hdr.len_v, cur_hdr.tag} + 8'h15;
        oh_w[2]: lane_w = ({5'd0, cur_hdr.tag} << 2) ^ {3'd0, cur_hdr.len_v};
        oh_w[3]: lane_w = raw_in - {3'd0, cur_hdr.len_v};
    }

    alt {
        prio_hi: score_out = lane_w + 8'h21;
        wr_en: score_out = lane_w ^ raw_in;
        else: score_out = lane_w;
    }
    pkt_out = {cur_hdr.tag, cur_hdr.len_v};
}
"""

MEM_RAM_NSX = """\
declare InitMemWindow {
    input we_i, raddr_i[3], waddr_i[3], wdata_i[12];
    output rdata_o[12], fold_o[12];
}
module InitMemWindow {
    mem lut_m[8][12] = {
        12'h101, 12'h202, 12'h303, 12'h404,
        12'h505, 12'h606, 12'h707, 12'h808
    };
    reg prev_r[12] = 12'h055;
    wire rd_cur[12];

    rd_cur = lut_m[raddr_i];
    if (we_i) {
        lut_m[waddr_i] := wdata_i ^ 12'h0FF;
        prev_r := rd_cur;
    }
    rdata_o = rd_cur;
    fold_o = rd_cur + prev_r;
}
"""

MULTIFILE_CHILD_NSX = """\
declare TapCell {
    param_int K_ADD = 3;
    input step_en, x_in[8], fn_arg[8];
    output y_out[8];
    func_in mix_fn(fn_arg) : y_out;
}
module TapCell {
    reg hold_r[8] = 8'h09;
    if (step_en) hold_r := x_in + 8'(K_ADD);
    func mix_fn {
        return (hold_r ^ fn_arg) + 8'(K_ADD);
    }
}
"""

MULTIFILE_TOP_NSX = """\
declare HierArrayTop {
    input en_a, en_b, sample_x[8];
    output merged_y[8];
}
module HierArrayTop {
    TapCell cells[2];
    TapCell custom_c(K_ADD=11);
    reg post_r[8] = 8'hA0;
    wire c0_w[8], c1_w[8], cc_w[8];

    cells[0].step_en = en_a;
    cells[0].x_in = sample_x;
    cells[1].step_en = en_b;
    cells[1].x_in = sample_x ^ 8'h55;
    custom_c.step_en = en_a ^ en_b;
    custom_c.x_in = post_r;

    c0_w = cells[0].mix_fn(sample_x);
    c1_w = cells[1].mix_fn(c0_w);
    cc_w = custom_c.mix_fn(c1_w);
    post_r := (c0_w + c1_w) ^ cc_w;
    merged_y = post_r ^ cc_w;
}
"""

COMPAT_NSL_SRC = """\
declare LegacyNslUnit {
    input trig_i, nibble_a[4], nibble_b[4];
    output joined_o[8], busy_o;
}
module LegacyNslUnit {
    reg hi_q[4] = 4'h3, lo_q[4] = 4'hC;
    reg task_arg[8] = 8'h00;
    wire do_arg[8];
    func_self do(do_arg);
    proc_name P_RUN(task_arg);

    func do {
        .{hi_q, lo_q} := do_arg + 8'h19;
    }
    if (trig_i && !P_RUN) {
        P_RUN({nibble_a, nibble_b});
    }
    proc P_RUN {
        do(task_arg ^ 8'h5A);
        finish;
    }
    joined_o = {hi_q, lo_q};
    busy_o = P_RUN;
}
"""

LEAN_DATAPATH_NSX = """\
declare LeanEquivPipe {
    input load_en, op_mode, lhs_v[8], rhs_v[8];
    output res_v[8];
}
module LeanEquivPipe {
    reg state_acc[8] = 8'h2D;
    wire comb_step[8];
    alt {
        op_mode: comb_step = (lhs_v + rhs_v) ^ 8'h17;
        else: comb_step = (lhs_v - rhs_v) + ((15 + 1) / 2);
    }
    if (load_en) state_acc := state_acc ^ comb_step;
    else state_acc := state_acc + 8'h01;
    res_v = state_acc + comb_step;
}
"""

EXT_PARAM_FORWARD_NSX = """\
declare Foreign {
    param_int W = 8;
    param_str MODE = "dflt";
    input a[W];
    output b[W];
}
declare ExtParamTop {
    input x8[8], x16[16];
    output y8[8], y16[16];
}
module ExtParamTop {
    Foreign u_def;
    Foreign u_ovr(W=16, MODE="wide");
    u_def.a = x8;
    y8 = u_def.b;
    u_ovr.a = x16;
    y16 = u_ovr.b;
}
"""

EXT_FOREIGN_IMPL_SV = """\
module Foreign #(
  parameter int W = 8,
  parameter string MODE = "dflt"
) (
  input logic [W-1:0] a,
  output logic [W-1:0] b,
  input logic m_clock,
  input logic p_reset
);
  wire _unused = &{1'b0, m_clock, p_reset};
  localparam int BIAS = (MODE == "wide") ? 9 : 3;
  assign b = a + W'(BIAS);
endmodule

module tb_ext_param;
  logic m_clock = 1'b0;
  logic p_reset = 1'b0;
  logic [7:0] x8 = 8'h20;
  logic [15:0] x16 = 16'h1230;
  wire [7:0] y8;
  wire [15:0] y16;
  ExtParamTop dut (
    .x8(x8), .x16(x16), .y8(y8), .y16(y16),
    .m_clock(m_clock), .p_reset(p_reset)
  );
  initial begin
    #2;
    if (y8 !== 8'h23 || y16 !== 16'h1239) begin
      $display("FAIL y8=%h y16=%h", y8, y16);
      $fatal(1);
    end
    $display("EXT_OK %h %h", y8, y16);
    $finish;
  end
endmodule
"""


def build_cases() -> list[EquivCase]:
    return [
        EquivCase(
            name="fsm_signed_arith",
            top_module="FsmSignedCtrl",
            sources={"fsm_signed.nsx": FSM_SIGNED_NSX},
            extra_flags=(),
            in_ports=(("start_ev", 1), ("mode_neg", 1), ("dx", 6), ("dy", 6)),
            out_ports=(("valid_o", 1), ("acc_o", 12), ("phase_o", 2)),
        ),
        EquivCase(
            name="proc_seq_pipeline",
            top_module="ProcSeqEngine",
            sources={"proc_seq.nsx": PROC_SEQ_NSX},
            extra_flags=(),
            in_ports=(("kick_p", 1), ("kick_s", 1), ("seed_v", 8)),
            out_ports=(("p_res", 8), ("s_res", 8), ("active_o", 1)),
        ),
        EquivCase(
            name="packed_struct_mux",
            top_module="StructMuxPipe",
            sources={"struct_mux.nsx": STRUCT_MUX_NSX},
            extra_flags=(),
            in_ports=(("wr_en", 1), ("prio_hi", 1), ("sel_idx", 2), ("raw_in", 8)),
            out_ports=(("pkt_out", 8), ("score_out", 8)),
        ),
        EquivCase(
            name="initialized_mem_ram",
            top_module="InitMemWindow",
            sources={"mem_ram.nsx": MEM_RAM_NSX},
            extra_flags=(),
            in_ports=(("we_i", 1), ("raddr_i", 3), ("waddr_i", 3), ("wdata_i", 12)),
            out_ports=(("rdata_o", 12), ("fold_o", 12)),
        ),
        EquivCase(
            name="multifile_param_hier",
            top_module="HierArrayTop",
            sources={"child.nsx": MULTIFILE_CHILD_NSX, "top.nsx": MULTIFILE_TOP_NSX},
            extra_flags=(),
            in_ports=(("en_a", 1), ("en_b", 1), ("sample_x", 8)),
            out_ports=(("merged_y", 8),),
        ),
        EquivCase(
            name="compat_nsl_legacy",
            top_module="LegacyNslUnit",
            sources={"legacy_unit.nsl": COMPAT_NSL_SRC},
            extra_flags=("--compat", "nsl"),
            in_ports=(("trig_i", 1), ("nibble_a", 4), ("nibble_b", 4)),
            out_ports=(("joined_o", 8), ("busy_o", 1)),
        ),
        EquivCase(
            name="lean_datapath_pipe",
            top_module="LeanEquivPipe",
            sources={"lean_pipe.nsx": LEAN_DATAPATH_NSX},
            extra_flags=(),
            in_ports=(("load_en", 1), ("op_mode", 1), ("lhs_v", 8), ("rhs_v", 8)),
            out_ports=(("res_v", 8),),
            check_lean=True,
        ),
    ]


def generate_testbench_sv(case: EquivCase) -> str:
    decls = ["  logic m_clock = 1'b0;", "  logic p_reset = 1'b1;"]
    conns = [".m_clock(m_clock)", ".p_reset(p_reset)"]
    total_in_bits = sum(w for _, w in case.in_ports)
    for pname, width in case.in_ports:
        rng = f"[{width - 1}:0] " if width > 1 else ""
        decls.append(f"  logic {rng}{pname} = '0;")
        conns.append(f".{pname}({pname})")
    for pname, width in case.out_ports:
        rng = f"[{width - 1}:0] " if width > 1 else ""
        decls.append(f"  wire {rng}{pname};")
        conns.append(f".{pname}({pname})")

    drive_lines: list[str] = []
    lsb = 0
    for pname, width in case.in_ports:
        msb = lsb + width - 1
        sl = f"stim_vec[{msb}:{lsb}]" if width > 1 else f"stim_vec[{lsb}]"
        drive_lines.append(f"      {pname} = {sl};")
        lsb += width

    out_concat = ", ".join(p for p, _ in case.out_ports)
    vec_w = max(32, total_in_bits + 4)
    return (
        "module tb_equiv;\n"
        + "\n".join(decls)
        + f"\n  logic [{vec_w - 1}:0] lfsr = {vec_w}'hACE1_5B3D;\n"
        + f"  logic [{vec_w - 1}:0] stim_vec = '0;\n"
        + f"  {case.top_module} dut ({', '.join(conns)});\n"
        + "  integer cyc;\n"
        + "  initial begin\n"
        + "    for (cyc = 0; cyc < 56; cyc = cyc + 1) begin\n"
        + "      p_reset = (cyc < 2 || cyc == 29) ? 1'b1 : 1'b0;\n"
        + f"      lfsr = {{lfsr[{vec_w - 2}:0], lfsr[{vec_w - 1}] ^ lfsr[5] ^ lfsr[3] ^ lfsr[0]}};\n"
        + "      stim_vec = lfsr ^ cyc;\n"
        + "\n".join(drive_lines)
        + f"\n      #2 $display(\"PRE %0d %b\", cyc, {{{out_concat}}});\n"
        + "      #3 m_clock = 1'b1;\n"
        + f"      #2 $display(\"POS %0d %b\", cyc, {{{out_concat}}});\n"
        + "      #3 m_clock = 1'b0;\n"
        + "    end\n"
        + "    $finish;\n"
        + "  end\n"
        + "endmodule\n"
    )


def run_verilator_trace(
    tools: ToolEnv, sv_file: Path, tb_file: Path, out_dir: Path, tag: str
) -> list[str]:
    out_dir.mkdir(parents=True, exist_ok=True)
    exe_name = f"sim_{tag}.exe" if os.name == "nt" else f"sim_{tag}"
    comp = subprocess.run(
        [
            str(tools.verilator_bin),
            "--binary",
            "-sv",
            "-Wno-lint",
            "-Wno-fatal",
            "-j",
            "2",
            "--Mdir",
            str(out_dir),
            "--top-module",
            "tb_equiv",
            "-o",
            exe_name,
            str(sv_file),
            str(tb_file),
        ],
        cwd=out_dir,
        env=tools.env,
        capture_output=True,
        text=True,
    )
    if comp.returncode != 0:
        raise RuntimeError(f"Verilator compile failed ({tag}):\n{comp.stdout}\n{comp.stderr}")
    sim = subprocess.run(
        [str(out_dir / exe_name)],
        cwd=out_dir,
        env=tools.env,
        capture_output=True,
        text=True,
    )
    if sim.returncode != 0:
        raise RuntimeError(f"Verilator run failed ({tag}):\n{sim.stdout}\n{sim.stderr}")
    lines = [
        ln.strip()
        for ln in sim.stdout.splitlines()
        if ln.startswith(("PRE ", "POS "))
    ]
    assert len(lines) == 112, f"unexpected trace length {len(lines)} for {tag}"
    return lines


def compile_sv_for_opt(
    tools: ToolEnv, case: EquivCase, src_paths: list[Path], out_sv: Path, opt_flag: str
) -> None:
    cmd = [
        str(tools.nsxc_bin),
        opt_flag,
        "--firtool",
        str(tools.firtool_bin),
        "--top",
        case.top_module,
        *case.extra_flags,
        "--output",
        str(out_sv),
        *(str(p) for p in src_paths),
    ]
    proc = subprocess.run(cmd, cwd=out_sv.parent, env=tools.env, capture_output=True, text=True)
    if proc.returncode != 0:
        raise RuntimeError(f"nsxc {opt_flag} failed on {case.name}:\n{proc.stderr}")


def run_codegen_lec_check(
    tools: ToolEnv,
    case: EquivCase,
    src_paths: list[Path],
    opt_flag: str,
    backend: str,
) -> dict:
    extra_tv = ["--nsx-tv", str(tools.nsx_tv_bin)] if backend == "lean" else []
    cmd = [
        str(tools.nsx_bin),
        "lec",
        "--codegen",
        "--backend",
        backend,
        *extra_tv,
        opt_flag,
        "--top",
        case.top_module,
        *case.extra_flags,
        "--json",
        *(str(p) for p in src_paths),
    ]
    proc = subprocess.run(cmd, cwd=src_paths[0].parent, env=tools.env, capture_output=True, text=True)
    if proc.returncode != 0:
        raise RuntimeError(
            f"nsx lec --codegen ({backend}, {opt_flag}) failed on {case.name}:\n"
            f"{proc.stderr}\n{proc.stdout}"
        )
    report = json.loads(proc.stdout)
    assert report["passed"] is True and report["status"] == "PROVED", report
    assert report["module"] == case.top_module and report["backend"] == backend, report
    return report


def verify_single_case(tools: ToolEnv, case: EquivCase) -> None:
    cdir = tools.work_dir / case.name
    cdir.mkdir(parents=True, exist_ok=True)
    src_paths: list[Path] = []
    for rel, body in case.sources.items():
        sp = cdir / rel
        sp.write_text(body, encoding="utf-8", newline="\n")
        src_paths.append(sp)

    sv_o0 = cdir / f"{case.top_module}_o0.sv"
    sv_o2 = cdir / f"{case.top_module}_o2.sv"
    compile_sv_for_opt(tools, case, src_paths, sv_o0, "-O0")
    compile_sv_for_opt(tools, case, src_paths, sv_o2, "-O2")

    tb_sv = cdir / "tb_equiv.sv"
    tb_sv.write_text(generate_testbench_sv(case), encoding="utf-8", newline="\n")
    trace_o0 = run_verilator_trace(tools, sv_o0, tb_sv, cdir / "obj_o0", f"{case.name}_o0")
    trace_o2 = run_verilator_trace(tools, sv_o2, tb_sv, cdir / "obj_o2", f"{case.name}_o2")
    if trace_o0 != trace_o2:
        for idx, (l0, l2) in enumerate(zip(trace_o0, trace_o2)):
            if l0 != l2:
                raise AssertionError(
                    f"{case.name}: Verilator trace mismatch at entry {idx}: O0={l0!r} vs O2={l2!r}"
                )

    rep_o0 = run_codegen_lec_check(tools, case, src_paths, "-O0", "smt")
    rep_o2 = run_codegen_lec_check(tools, case, src_paths, "-O2", "smt")
    for field in ("checked_outputs", "checked_registers", "checked_memories"):
        assert rep_o0[field] == rep_o2[field], (case.name, field, rep_o0, rep_o2)

    if case.check_lean and tools.nsx_tv_bin is not None:
        run_codegen_lec_check(tools, case, src_paths, "-O0", "lean")
        run_codegen_lec_check(tools, case, src_paths, "-O2", "lean")


def verify_external_param_forwarding(tools: ToolEnv) -> None:
    ext_dir = tools.work_dir / "ext_param_forward"
    ext_dir.mkdir(parents=True, exist_ok=True)
    src_nsx = ext_dir / "ext_param.nsx"
    src_nsx.write_text(EXT_PARAM_FORWARD_NSX, encoding="utf-8", newline="\n")
    out_sv = ext_dir / "ExtParamTop_o0.sv"
    proc = subprocess.run(
        [str(tools.nsxc_bin), "-O0", "--top", "ExtParamTop", "--output", str(out_sv), str(src_nsx)],
        cwd=ext_dir,
        env=tools.env,
        capture_output=True,
        text=True,
    )
    if proc.returncode != 0:
        raise RuntimeError(f"nsxc -O0 failed on ExtParamTop:\n{proc.stderr}")
    sv_text = out_sv.read_text(encoding="utf-8")
    assert "(* blackbox *)" not in sv_text, sv_text
    assert "Foreign_W16" not in sv_text, sv_text
    assert "  Foreign u_def (\n" in sv_text, sv_text
    assert '  Foreign #(.W(16), .MODE("wide")) u_ovr (\n' in sv_text, sv_text

    impl_sv = ext_dir / "foreign_tb.sv"
    impl_sv.write_text(EXT_FOREIGN_IMPL_SV, encoding="utf-8", newline="\n")
    obj_dir = ext_dir / "obj_ext"
    obj_dir.mkdir(parents=True, exist_ok=True)
    exe_name = "sim_ext.exe" if os.name == "nt" else "sim_ext"
    comp = subprocess.run(
        [
            str(tools.verilator_bin), "--binary", "-sv", "-Wno-lint", "-Wno-fatal",
            "-j", "2", "--Mdir", str(obj_dir), "--top-module", "tb_ext_param",
            "-o", exe_name, str(out_sv), str(impl_sv),
        ],
        cwd=obj_dir,
        env=tools.env,
        capture_output=True,
        text=True,
    )
    if comp.returncode != 0:
        raise RuntimeError(f"Verilator compile failed on ExtParamTop:\n{comp.stdout}\n{comp.stderr}")
    sim = subprocess.run([str(obj_dir / exe_name)], cwd=obj_dir, env=tools.env, capture_output=True, text=True)
    if sim.returncode != 0 or "EXT_OK 23 1239" not in sim.stdout:
        raise RuntimeError(f"Verilator run failed on ExtParamTop:\n{sim.stdout}\n{sim.stderr}")


def discover_tool_paths(args: argparse.Namespace) -> tuple[Path, Path, Path | None]:
    nsxc_bin = args.nsxc.resolve()
    ft_cand = args.firtool
    if not ft_cand:
        ft_cand = os.environ.get("NSX_FIRTOOL") or shutil.which("firtool")
    if not ft_cand:
        sdk_ft = REPO_ROOT / ".tools" / "circt" / "firtool-1.164.0" / "bin" / "firtool"
        if sdk_ft.is_file():
            ft_cand = str(sdk_ft)
    assert ft_cand and Path(ft_cand).is_file(), f"firtool not found: {ft_cand}"

    ver_cand = args.verilator or shutil.which("verilator")
    assert ver_cand and Path(ver_cand).is_file(), f"verilator not found: {ver_cand}"

    tv_path: Path | None = None
    has_lake = bool(shutil.which("lake")) or (Path.home() / ".elan" / "bin" / "lake").is_file()
    if args.nsx_tv:
        tv_path = Path(args.nsx_tv).resolve()
    elif has_lake:
        tv_exe = "nsx-tv.exe" if os.name == "nt" else "nsx-tv"
        for cand in (
            nsxc_bin.parent / tv_exe,
            REPO_ROOT / "specs" / "lean" / ".lake" / "build" / "bin" / tv_exe,
        ):
            if cand.is_file():
                tv_path = cand.resolve()
                break
    return Path(ft_cand).resolve(), Path(ver_cand).resolve(), tv_path


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--nsx", type=Path, required=True)
    ap.add_argument("--nsxc", type=Path, required=True)
    ap.add_argument("--firtool", default=None)
    ap.add_argument("--verilator", default=None)
    ap.add_argument("--nsx-tv", default=None)
    args = ap.parse_args()

    nsx_bin = args.nsx.resolve()
    nsxc_bin = args.nsxc.resolve()
    assert nsx_bin.is_file() and nsxc_bin.is_file()
    firtool_bin, verilator_bin, nsx_tv_bin = discover_tool_paths(args)

    base_env = {
        **os.environ,
        "NSXC": str(nsxc_bin),
        "NSX_FIRTOOL": str(firtool_bin),
        "LEAN_NUM_THREADS": "1",
    }
    with tempfile.TemporaryDirectory(prefix="nsx_o0_o2_eq_") as tmp:
        tools = ToolEnv(
            nsx_bin=nsx_bin,
            nsxc_bin=nsxc_bin,
            firtool_bin=firtool_bin,
            verilator_bin=verilator_bin,
            nsx_tv_bin=nsx_tv_bin,
            work_dir=Path(tmp),
            env=base_env,
        )
        cases = build_cases()
        for case in cases:
            verify_single_case(tools, case)
        verify_external_param_forwarding(tools)

    lean_note = "enabled" if nsx_tv_bin is not None else "skipped (nsx-tv/lake absent)"
    print(
        f"[check_o0_o2_equivalence] ALL {len(cases)} -O0 vs -O2 EQUIVALENCE CASES + "
        f"EXTERNAL PARAM CHECK PASSED (lean={lean_note})"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
