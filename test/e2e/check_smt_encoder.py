#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""E2E binary tests for Bitwuzla static link & CoreIR -> QF_ABV SMT encoder (#160)."""
import argparse
import json
from pathlib import Path
import shutil
import subprocess
import tempfile

ALL_OPS_DESIGN = """\
declare AllOps {
    input a[8], b[8], sh[3], idx[3], sel;
    input wide_a[128], wide_b[128];
    input we, waddr[3], wdata[8], raddr[3];
    input oe_int, drv_in[4];
    inout io_bus[4];
    output y_arith[8], y_logic[8], y_shift[8], y_slice[8], y_cmp_red[8];
    output y_wide[128], y_mem[8], y_io[4], y_reg[8];
}
module AllOps {
    wire w_add[8], w_sub[8], w_mul[8];
    wire w_and[8], w_or[8], w_xor[8], w_not[8];
    wire w_shl[8], w_shr[8];
    wire w_zext[8], w_sext[8], w_sl_norm[4], w_sl_rev[4];
    wire w_bsel, w_mux[8], w_xz[8];
    wire c_eq, c_ne, c_ult, c_ule, c_ugt, c_uge;
    wire r_and, r_or, r_xor, r_nand, r_nor, r_xnor;
    reg acc[8] = 8'hA5;
    reg wide_acc[128] = 128'hFEDCBA98765432100123456789ABCDEF;
    mem tbl[5][8];

    w_add = a + b;
    w_sub = a - b;
    w_mul = 8'(a[3:0] * b[3:0]);
    w_and = a & b;
    w_or = a | b;
    w_xor = a ^ b;
    w_not = ~a;
    w_shl = a << sh;
    w_shr = a >> sh;
    w_zext = 8'(a[3:0]);
    w_sext = 8#(a[3:0]);
    w_sl_norm = a[5:2];
    w_sl_rev = a[2:5];
    w_bsel = a[idx];
    w_xz = 8'b10zz_0100;
    w_mux = if (sel) (w_zext ^ w_sext) else w_xz;

    c_eq = (a == b);
    c_ne = (a != b);
    c_ult = (a < b);
    c_ule = (a <= b);
    c_ugt = (a > b);
    c_uge = (a >= b);

    r_and = &a;
    r_or = |a;
    r_xor = ^a;
    r_nand = ~&a;
    r_nor = ~|a;
    r_xnor = ~^a;

    if (sel) acc := acc + w_add;
    wide_acc := (wide_acc + wide_a) ^ wide_b;
    if (we) tbl[waddr] := wdata;
    if (oe_int) io_bus = drv_in;

    y_arith = w_add ^ w_sub ^ w_mul ^ w_mux;
    y_logic = w_and ^ w_or ^ w_xor ^ w_not;
    y_shift = w_shl ^ w_shr;
    y_slice = {w_sl_norm, w_sl_rev} ^ {7'd0, w_bsel};
    y_cmp_red = {c_eq, c_ne, c_ult, c_ule, c_ugt, c_uge, r_and ^ r_nand,
                 r_or ^ r_nor ^ r_xor ^ r_xnor};
    y_wide = wide_acc;
    y_mem = tbl[raddr];
    y_io = io_bus;
    y_reg = acc;
}
"""

EXPECTED_CORE_OPS = {
    "const",
    "input",
    "wire",
    "reg",
    "resize",
    "slice",
    "bit_sel",
    "concat",
    "add",
    "sub",
    "mul",
    "and",
    "or",
    "xor",
    "not",
    "shl",
    "shr",
    "cmp",
    "reduce",
    "mux",
    "mem_read",
    "resolve",
}


def _collect_ops_in_expr(expr: dict, out: set) -> None:
    out.add(expr["op"])
    if "arg" in expr:
        _collect_ops_in_expr(expr["arg"], out)
    if "addr" in expr:
        _collect_ops_in_expr(expr["addr"], out)
    if "cond" in expr:
        _collect_ops_in_expr(expr["cond"], out)
        _collect_ops_in_expr(expr["true_val"], out)
        _collect_ops_in_expr(expr["false_val"], out)
    for child in expr.get("args", []):
        _collect_ops_in_expr(child, out)


def _collect_all_module_ops(core_mod: dict) -> set:
    found = set()
    for group in ("wires", "outputs", "inouts"):
        for item in core_mod.get(group, []):
            for drv in item.get("drives", []):
                _collect_ops_in_expr(drv["guard"], found)
                _collect_ops_in_expr(drv["value"], found)
    for reg in core_mod.get("registers", []):
        for wr in reg.get("writes", []):
            _collect_ops_in_expr(wr["guard"], found)
            _collect_ops_in_expr(wr["value"], found)
    for mem in core_mod.get("memories", []):
        for wr in mem.get("writes", []):
            _collect_ops_in_expr(wr["guard"], found)
            _collect_ops_in_expr(wr["addr"], found)
            _collect_ops_in_expr(wr["data"], found)
    return found


def _check_with_z3_if_available(smt2_text: str, extra_query: str,
                                expected_status: str, work: Path,
                                tag: str) -> None:
    z3_bin = shutil.which("z3")
    if not z3_bin:
        return
    base = smt2_text.replace("(check-sat)\n", "")
    query_file = work / f"z3_{tag}.smt2"
    query_file.write_text(base + extra_query + "\n(check-sat)\n",
                          encoding="utf-8")
    proc = subprocess.run([z3_bin, "-smt2", str(query_file)],
                          capture_output=True, text=True, check=False)
    assert proc.returncode == 0, f"z3 failed on {tag}:\n{proc.stderr}\n{proc.stdout}"
    first_line = proc.stdout.strip().splitlines()[0].strip()
    assert first_line == expected_status, (
        f"z3 expected {expected_status} for {tag}, got {proc.stdout}"
    )


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--standalone", required=True, type=Path)
    ap.add_argument("--nsxc", type=Path, default=None)
    args = ap.parse_args()

    is_standalone = args.standalone.is_file()
    if is_standalone:
        primary_bin = args.standalone
        ref_nsxc = args.nsxc if (args.nsxc is not None and args.nsxc.is_file()) else None
    elif args.nsxc is not None and args.nsxc.is_file():
        primary_bin = args.nsxc
        ref_nsxc = None
    else:
        raise RuntimeError(f"Missing binary: {args.standalone}")

    with tempfile.TemporaryDirectory(prefix="nsx_smt_e2e_") as tmp:
        work = Path(tmp)
        src_path = work / "all_ops.nsx"
        core_path = work / "all_ops.core.json"
        smt_path = work / "all_ops.smt2"
        src_path.write_text(ALL_OPS_DESIGN, encoding="utf-8")

        res = subprocess.run(
            [
                str(primary_bin),
                "--check",
                "--bound",
                "3",
                "--emit-core-ir",
                str(core_path),
                "--emit-smt2",
                str(smt_path),
                str(src_path),
            ],
            capture_output=True,
            text=True,
            check=False,
        )
        assert res.returncode == 0, f"{primary_bin} --emit-smt2 failed:\n{res.stderr}"

        core_json = json.loads(core_path.read_text(encoding="utf-8"))
        seen_ops = _collect_all_module_ops(core_json)
        missing_ops = EXPECTED_CORE_OPS - seen_ops
        assert not missing_ops, f"Test design missed CoreExpr ops: {sorted(missing_ops)}"

        smt_text = smt_path.read_text(encoding="utf-8")
        assert "(set-logic QF_ABV)" in smt_text
        assert "(_ BitVec 128)" in smt_text
        assert "(Array (_ BitVec 3) (_ BitVec 8))" in smt_text
        assert "#xfedcba98765432100123456789abcdef" in smt_text
        assert "((_ sign_extend 4)" in smt_text
        assert "((_ zero_extend 4)" in smt_text
        assert "(store " in smt_text and "(select " in smt_text
        assert "c0_reg_acc" in smt_text and "c3_reg_acc" in smt_text
        assert "c0_mem_tbl" in smt_text and "c3_mem_tbl" in smt_text
        assert smt_text.rstrip().endswith("(check-sat)")

        # Cross-validate semantics with Z3 when available:
        # 0) Unmodified exported transition system must itself be satisfiable.
        _check_with_z3_if_available(
            smt_text,
            "",
            "sat",
            work,
            "base_transition_sat",
        )
        # 1) Cycle-0 reset init of acc must equal 0xA5 (so acc != 0xA5 is unsat).
        _check_with_z3_if_available(
            smt_text,
            "(assert (not (= c0_out_y_reg #xa5)))",
            "unsat",
            work,
            "c0_init_acc",
        )
        # 2) Cycle-0 128-bit reset init of wide_acc must equal exact 128-bit hex.
        _check_with_z3_if_available(
            smt_text,
            "(assert (not (= c0_out_y_wide #xfedcba98765432100123456789abcdef)))",
            "unsat",
            work,
            "c0_init_wide",
        )
        # 3) Write-then-read on non-power-of-two memory (depth=5):
        #    if we=1, waddr=4 (<5), wdata=0x5C at cycle 0, and raddr=4 at cycle 1,
        #    then y_mem at cycle 1 must equal 0x5C!
        mem_inbounds_stim = (
            "(assert (= c0_in_we #b1))\n"
            "(assert (= c0_in_waddr #b100))\n"
            "(assert (= c0_in_wdata #x5c))\n"
            "(assert (= c1_in_raddr #b100))"
        )
        _check_with_z3_if_available(
            smt_text,
            mem_inbounds_stim,
            "sat",
            work,
            "mem_write_read_inbounds_stim_sat",
        )
        _check_with_z3_if_available(
            smt_text,
            mem_inbounds_stim + "\n(assert (not (= c1_out_y_mem #x5c)))",
            "unsat",
            work,
            "mem_write_read_inbounds",
        )
        # 4) Out-of-bounds memory write (waddr=5 >= depth=5) at cycle 0 must NOT
        #    overwrite in-bounds slot 1 (5 mod 4 == 1 if truncated without bounds guard!).
        mem_oob_stim = (
            "(assert (= (select c0_mem_tbl #b001) #x33))\n"
            "(assert (= c0_in_we #b1))\n"
            "(assert (= c0_in_waddr #b101))\n"
            "(assert (= c0_in_wdata #x99))\n"
            "(assert (= c1_in_raddr #b001))"
        )
        _check_with_z3_if_available(
            smt_text,
            mem_oob_stim,
            "sat",
            work,
            "mem_oob_write_noop_stim_sat",
        )
        _check_with_z3_if_available(
            smt_text,
            mem_oob_stim + "\n(assert (not (= c1_out_y_mem #x33)))",
            "unsat",
            work,
            "mem_oob_write_noop",
        )

        # Verify stdout '-' emission (standalone) and invalid --bound rejection.
        if is_standalone:
            stdout_res = subprocess.run(
                [str(primary_bin), "--check", "--bound", "1", "--emit-smt2", "-", str(src_path)],
                capture_output=True,
                text=True,
                check=False,
            )
            assert stdout_res.returncode == 0 and "(set-logic QF_ABV)" in stdout_res.stdout

        bad_bound = subprocess.run(
            [str(primary_bin), "--check", "--bound", "-1", "--emit-smt2", str(work / "bad.smt2"), str(src_path)],
            capture_output=True,
            text=True,
            check=False,
        )
        assert bad_bound.returncode != 0

        empty_bound = subprocess.run(
            [str(primary_bin), "--check", "--bound", "", "--emit-smt2", str(work / "bad_empty.smt2"), str(src_path)],
            capture_output=True,
            text=True,
            check=False,
        )
        assert empty_bound.returncode != 0

        empty_nsx = work / "empty.nsx"
        empty_nsx.write_text("", encoding="utf-8")
        no_mod_smt = work / "no_mod.smt2"
        no_mod_res = subprocess.run(
            [str(primary_bin), "--check", "--emit-smt2", str(no_mod_smt), str(empty_nsx)],
            capture_output=True,
            text=True,
            check=False,
        )
        assert no_mod_res.returncode != 0 and not no_mod_smt.exists()

        # Verify >2-part nested binary SMT-LIB2 concat, out-of-range BitSelect X,
        # ordinary input driver inside inout mux, and linear multi-write memory defs.
        edge_src = work / "edge_ops.nsx"
        edge_smt = work / "edge_ops.smt2"
        edge_src.write_text(
            """\
declare EdgeOps {
    input a[4], pos[3], en, d_in[4];
    input e0, e1, e2, d0[8], d1[8], d2[8];
    inout pad[4];
    output q_bsel, q_cat[9], q_pad[4], q_mem[8];
}
module EdgeOps {
    mem m[4][8];
    if (e0) m[2'd0] := d0;
    if (e1) m[2'd1] := d1;
    if (e2) m[2'd2] := d2;
    if (en) pad = d_in;
    q_bsel = a[pos];
    q_cat = {3{a[2:0]}};
    q_pad = pad;
    q_mem = m[2'd1];
}
""",
            encoding="utf-8",
        )
        edge_res = subprocess.run(
            [str(primary_bin), "--check", "--bound", "1", "--emit-smt2", str(edge_smt), str(edge_src)],
            capture_output=True,
            text=True,
            check=False,
        )
        assert edge_res.returncode == 0, edge_res.stderr
        edge_txt = edge_smt.read_text(encoding="utf-8")
        assert "c0_mem_m_w0" in edge_txt and "c0_mem_m_w1" in edge_txt
        assert "(concat (concat " in edge_txt
        _check_with_z3_if_available(edge_txt, "", "sat", work, "edge_base_sat")
        # Out-of-range pos=4 must allow q_bsel == 1 even when a == 0!
        _check_with_z3_if_available(
            edge_txt,
            "(assert (= c0_in_a #x0))\n(assert (= c0_in_pos #b100))\n(assert (= c0_out_q_bsel #b1))",
            "sat",
            work,
            "edge_bsel_oob_unconstrained",
        )
        # Ordinary input d_in=0 with en=1 and external pad undriven (c0_io_oe_pad_... == 0)
        # must resolve q_pad == 0 (cannot float)!
        oe_lines = [
            ln.split()[1]
            for ln in edge_txt.splitlines()
            if ln.startswith("(declare-const c0_io_oe_pad_")
        ]
        assert len(oe_lines) == 1
        _check_with_z3_if_available(
            edge_txt,
            f"(assert (= {oe_lines[0]} #x0))\n(assert (= c0_in_en #b1))\n(assert (= c0_in_d_in #x0))\n(assert (not (= c0_out_q_pad #x0)))",
            "unsat",
            work,
            "edge_input_in_inout_driven",
        )

        # Parity check against nsxc --check --emit-smt2 when full compiler is built.
        if ref_nsxc is not None:
            nsxc_smt_path = work / "nsxc_all_ops.smt2"
            nsxc_res = subprocess.run(
                [
                    str(ref_nsxc),
                    "--check",
                    "--bound",
                    "3",
                    "--emit-smt2",
                    str(nsxc_smt_path),
                    str(src_path),
                ],
                capture_output=True,
                text=True,
                check=False,
            )
            assert nsxc_res.returncode == 0, f"nsxc --emit-smt2 failed:\n{nsxc_res.stderr}"
            assert nsxc_smt_path.read_text(encoding="utf-8") == smt_text


if __name__ == "__main__":
    main()
