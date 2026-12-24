#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""End-to-end binary verification for Parser/Sema error recovery and SemanticIndex."""
import argparse
from collections import Counter
import json
from pathlib import Path
import subprocess
import tempfile


def invoke_nsxc(nsxc_bin: Path, extra_args: list[str]) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [str(nsxc_bin), *extra_args],
        capture_output=True,
        text=True,
        timeout=15,
        check=False,
    )


def locate_token(source_text: str, needle: str, occurrence: int = 1) -> tuple[int, int]:
    cursor = 0
    found = 0
    while cursor <= len(source_text):
        pos = source_text.find(needle, cursor)
        if pos < 0:
            break
        found += 1
        if found == occurrence:
            prefix = source_text[:pos]
            line_no = prefix.count("\n") + 1
            last_nl = prefix.rfind("\n")
            col_no = (pos + 1) if last_nl < 0 else (pos - last_nl)
            return line_no, col_no
        cursor = pos + 1
    raise AssertionError(f"Token {needle!r} (#{occurrence}) not found")


def find_indexed_symbol(payload: dict, module_name: str, sym_name: str, kind: str | None = None) -> dict:
    for item in payload["symbols"]:
        if item["module"] == module_name and item["name"] == sym_name:
            if kind is None or item["kind"] == kind:
                return item
    raise AssertionError(f"Missing symbol {module_name}.{sym_name} (kind={kind})")


def scenario_parser_multi_level_recovery(nsxc_bin: Path, work: Path) -> None:
    src_text = (
        "struct Packet {\n"
        "    123 broken_tok;\n"
        "    bad_field[];\n"
        "    tag[4];\n"
        "    payload[8];\n"
        "};\n"
        "declare BrokenMod {\n"
        "    input a[8]\n"
        "    input bad_port[];\n"
        "    output y[8];\n"
        "    func_in run();\n"
        "}\n"
        "module BrokenMod {\n"
        "    Packet wire pkt;\n"
        "    reg acc[8] = 8'd0;\n"
        "    y = ;\n"
        "    if (a[0] {\n"
        "        acc := a;\n"
        "    }\n"
        "    { acc := }\n"
        "    pkt.tag = a[3:0];\n"
        "    pkt.bad_field = a[0];\n"
        "    y = acc + {4'd0, pkt.tag};\n"
        "    func run {\n"
        "        acc := + * ;\n"
        "        acc := a;\n"
        "    }\n"
        "}\n"
        "declare UnclosedDecl {\n"
        "    input x[4];\n"
        "declare CleanAfterErrors {\n"
        "    input p[4];\n"
        "    output q[4];\n"
        "}\n"
        "module CleanAfterErrors {\n"
        "    q = p ^ 4'hA;\n"
        "}\n"
    )
    nsx_file = work / "parser_recovery.nsx"
    sv_out = work / "should_not_exist.sv"
    diag_out = work / "parser_diag.json"
    idx_out = work / "parser_index.json"
    nsx_file.write_text(src_text, encoding="utf-8", newline="\n")

    p_line, p_col = locate_token(src_text, "p ^", 1)
    acc_line, acc_col = locate_token(src_text, "acc +", 1)

    proc = invoke_nsxc(
        nsxc_bin,
        [
            "--output", str(sv_out),
            "--diagnostics-json", str(diag_out),
            "--emit-semantic-index", str(idx_out),
            "--semantic-query", f"{nsx_file}:{p_line}:{p_col}",
            "--semantic-query", f"{nsx_file}:{acc_line}:{acc_col}",
            str(nsx_file),
        ],
    )
    assert proc.returncode != 0, "Expected non-zero exit when syntax errors exist"
    assert not sv_out.exists(), "Invalid code must never emit SystemVerilog"

    diags = json.loads(diag_out.read_text(encoding="utf-8"))
    codes = Counter(d["code"] for d in diags)
    assert codes["E2001"] >= 5, f"Expected >=5 recovered parse diagnostics, got {diags}"
    assert codes["E4021"] == 0, f"Expected 0 cascading E4021 errors, got {diags}"

    idx = json.loads(idx_out.read_text(encoding="utf-8"))
    clean_p = find_indexed_symbol(idx, "CleanAfterErrors", "p", "input")
    clean_q = find_indexed_symbol(idx, "CleanAfterErrors", "q", "output")
    assert clean_p["width"] == {"t": 4, "v": 4, "s": 4}
    assert clean_q["width"] == {"t": 4, "v": 4, "s": 4}

    broken_acc = find_indexed_symbol(idx, "BrokenMod", "acc", "reg")
    assert broken_acc["width"] == {"t": 8, "v": 8, "s": 8}
    assert broken_acc["referenceCount"] >= 3

    queries = idx["queries"]
    assert len(queries) == 2
    assert queries[0]["isReference"] and queries[0]["symbol"]["name"] == "p"
    assert queries[1]["isReference"] and queries[1]["symbol"]["name"] == "acc"


def scenario_sema_local_recovery_and_cascades(nsxc_bin: Path, work: Path) -> None:
    src_text = (
        "declare ModA {\n"
        "    input in_a[8];\n"
        "    output out_a[8];\n"
        "    output out_b[8];\n"
        "}\n"
        "module ModA {\n"
        "    wire bad_zero[0];\n"
        "    wire bad_expr[MISSING_PARAM];\n"
        "    wire ok_w[8];\n"
        "    out_a = (bad_zero + 8'd1) ^ bad_expr;\n"
        "    ok_w = (undef_sig + 8'd3) & 8'hFF;\n"
        "    out_b = in_a;\n"
        "    in_a = 8'd0;\n"
        "}\n"
        "declare ModLoop {\n"
        "    output y[4];\n"
        "}\n"
        "module ModLoop {\n"
        "    wire c1[4], c2[4];\n"
        "    c1 = c2;\n"
        "    c2 = c1;\n"
        "    y = c1;\n"
        "}\n"
    )
    nsx_file = work / "sema_recovery.nsx"
    sv_out = work / "sema_no_emit.sv"
    mlir_out = work / "sema_no_emit.mlir"
    diag_out = work / "sema_diag.json"
    idx_out = work / "sema_index.json"
    nsx_file.write_text(src_text, encoding="utf-8", newline="\n")

    ina_line, ina_col = locate_token(src_text, "in_a;", 1)
    proc = invoke_nsxc(
        nsxc_bin,
        [
            "--output", str(sv_out),
            "--emit-mlir", str(mlir_out),
            "--diagnostics-json", str(diag_out),
            "--emit-semantic-index", str(idx_out),
            "--semantic-query", f"{nsx_file}:{ina_line}:{ina_col + 1}",
            str(nsx_file),
        ],
    )
    assert proc.returncode != 0
    assert not sv_out.exists() and not mlir_out.exists()

    diags = json.loads(diag_out.read_text(encoding="utf-8"))
    codes = Counter(d["code"] for d in diags)
    assert codes == Counter({"E4010": 1, "E4021": 2, "E4013": 1, "E4030": 1}), (
        f"Unexpected diagnostic multiset: {diags}"
    )

    idx = json.loads(idx_out.read_text(encoding="utf-8"))
    q0 = idx["queries"][0]
    assert q0["isReference"]
    assert q0["symbol"]["name"] == "in_a"
    assert q0["symbol"]["kind"] == "input"
    assert q0["symbol"]["width"] == {"t": 8, "v": 8, "s": 8}


def scenario_semantic_index_queries(nsxc_bin: Path, work: Path) -> None:
    child_text = (
        "struct Pair { hi[4]; lo[8]; };\n"
        "declare Child {\n"
        "    param_int W = 4;\n"
        '    param_str TAG = "ok";\n'
        "    input cx[W];\n"
        "    output cy[W];\n"
        "    func_in push(cx);\n"
        "}\n"
        "module Child {\n"
        "    cy = cx;\n"
        "    func push { cy = cx; }\n"
        "}\n"
    )
    top_text = (
        "declare StandaloneExt {\n"
        "    input ext_in[16];\n"
        "    output ext_out[16];\n"
        "}\n"
        "declare Top {\n"
        "    input a[4], b[4];\n"
        "    inout io[8];\n"
        "    output y[8];\n"
        "    func_in kick(a);\n"
        "    func_out done();\n"
        "}\n"
        "module Top {\n"
        "    Child u(W=8);\n"
        "    Pair wire pkt;\n"
        "    wire prod_w[8];\n"
        "    wire cast_w[8];\n"
        "    wire h_arg[4], h_ret[8];\n"
        "    reg acc_r[8] = 8'd0;\n"
        "    mem lut[16][12];\n"
        "    integer k;\n"
        "    variable tmp_v[8];\n"
        "    func_self helper(h_arg) : h_ret;\n"
        "    proc_name worker(acc_r);\n"
        "    state_name S0, S1, S2, S3, S4;\n"
        "    first_state S0;\n"
        "    k = 3;\n"
        "    tmp_v = 8'h5A;\n"
        "    pkt.hi = a;\n"
        "    pkt.lo = tmp_v;\n"
        "    u.cx = pkt.lo;\n"
        "    prod_w = a * b;\n"
        "    cast_w = 8#a;\n"
        "    io = u.cy;\n"
        "    y = prod_w ^ cast_w ^ helper(h_arg=b) ^ lut[a][7:0];\n"
        "    broken_later_stmt = ;\n"
        "    func helper { return {4'd0, h_arg}; }\n"
        "    func kick { lut[a] := 12'hABC; worker(acc_r); goto S1; }\n"
        "    proc worker {\n"
        "        seq {\n"
        "            label_name L_RETRY;\n"
        "            L_RETRY: acc_r++;\n"
        "            if (a[0]) goto L_RETRY;\n"
        "            { done(); finish; }\n"
        "        }\n"
        "    }\n"
        "    state S0 { if (b[0]) goto S4; }\n"
        "    state S1 { S0(); }\n"
        "    state S2 { goto S3; }\n"
        "    state S3 { goto S4; }\n"
        "    state S4 { goto S0; }\n"
        "}\n"
    )
    child_file = work / "child.nsx"
    top_file = work / "top.nsx"
    diag_out = work / "rich_diag.json"
    idx_out = work / "rich_index.json"
    child_file.write_text(child_text, encoding="utf-8", newline="\n")
    top_file.write_text(top_text, encoding="utf-8", newline="\n")

    mul_ln, mul_col = locate_token(top_text, "*", 1)
    cast_ln, cast_col = locate_token(top_text, "8#a", 1)
    ucx_ln, ucx_col = locate_token(top_text, "cx =", 1)
    wovr_ln, wovr_col = locate_token(top_text, "W=8", 1)
    plo_ln, plo_col = locate_token(top_text, "lo =", 1)
    harg_ln, harg_col = locate_token(top_text, "h_arg=b", 1)
    lbl_ln, lbl_col = locate_token(top_text, "L_RETRY;", 2)

    query_specs = [
        f"{top_file}:{mul_ln}:{mul_col}",
        f"{top_file}:{cast_ln}:{cast_col + 1}",
        f"{top_file}:{ucx_ln}:{ucx_col}",
        f"{top_file}:{wovr_ln}:{wovr_col}",
        f"{top_file}:{plo_ln}:{plo_col}",
        f"{top_file}:{harg_ln}:{harg_col + 1}",
        f"{top_file}:{lbl_ln}:{lbl_col + 2}",
    ]
    cli_args = [
        "--check",
        "--diagnostics-json", str(diag_out),
        "--emit-semantic-index", str(idx_out),
    ]
    for q in query_specs:
        cli_args.extend(["--semantic-query", q])
    cli_args.extend([str(child_file), str(top_file)])

    proc = invoke_nsxc(nsxc_bin, cli_args)
    assert proc.returncode != 0
    diags = json.loads(diag_out.read_text(encoding="utf-8"))
    assert [d["code"] for d in diags] == ["E2001", "E4021"], (
        f"Expected E2001 + E4021 on broken_later_stmt, got {diags}"
    )

    idx = json.loads(idx_out.read_text(encoding="utf-8"))
    expected_symbols = [
        ("StandaloneExt", "ext_in", "input", 16, False),
        ("Child", "W", "param_int", 32, True),
        ("Child", "cx", "input", 4, False),
        ("Child", "cy", "output", 4, False),
        ("Child", "push", "func_in", 1, False),
        ("Top", "a", "input", 4, False),
        ("Top", "b", "input", 4, False),
        ("Top", "io", "inout", 8, False),
        ("Top", "y", "output", 8, False),
        ("Top", "kick", "func_in", 1, False),
        ("Top", "done", "func_out", 1, False),
        ("Top", "helper", "func_self", 1, False),
        ("Top", "prod_w", "wire", 8, False),
        ("Top", "acc_r", "reg", 8, False),
        ("Top", "lut", "mem", 12, False),
        ("Top", "worker", "proc_name", 1, False),
        ("Top", "S0", "state_name", 3, False),
        ("Top", "S4", "state_name", 3, False),
        ("Top", "k", "integer", 32, True),
        ("Top", "tmp_v", "variable", 8, False),
        ("Top", "pkt", "struct_var", 12, False),
    ]
    for mod_name, sym_name, kind, width, is_signed in expected_symbols:
        sym = find_indexed_symbol(idx, mod_name, sym_name, kind)
        assert sym["widthResolved"], sym
        assert sym["width"] == {"t": width, "v": width, "s": width}, sym
        assert sym["isSigned"] is is_signed, sym

    lut_sym = find_indexed_symbol(idx, "Top", "lut", "mem")
    assert lut_sym["memDepth"] == 16
    tag_sym = find_indexed_symbol(idx, "Child", "TAG", "param_str")
    assert not tag_sym["widthResolved"]
    sub_sym = find_indexed_symbol(idx, "Top", "u", "submodule")
    assert sub_sym["typeName"] == "Child"
    s0_sym = find_indexed_symbol(idx, "Top", "S0", "state_name")
    assert s0_sym["referenceCount"] == 4

    qs = idx["queries"]
    assert qs[0]["expr"]["width"] == {"t": 8, "v": 4, "s": 4}
    assert qs[0]["expr"]["isSigned"] is False
    assert qs[1]["expr"]["width"] == {"t": 8, "v": 8, "s": 8}
    assert qs[1]["expr"]["isSigned"] is True

    assert qs[2]["symbol"]["name"] == "cx" and qs[2]["symbol"]["declSpan"]["file"] == str(child_file)
    assert qs[3]["symbol"]["name"] == "W" and qs[3]["symbol"]["kind"] == "param_int"
    assert qs[4]["symbol"]["name"] == "lo" and qs[4]["symbol"]["kind"] == "struct_member"
    assert qs[5]["symbol"]["name"] == "h_arg" and qs[5]["symbol"]["kind"] == "wire"
    assert qs[6]["symbol"]["name"] == "L_RETRY" and qs[6]["symbol"]["referenceCount"] == 2


def scenario_edge_case_regressions(nsxc_bin: Path, work: Path) -> None:
    edge_src = (
        "param_int W = 8;\n"
        "declare ShadowExt {\n"
        "    param_int W = Missing;\n"
        "    input sx[W];\n"
        "    input bad_br[8 output good_br[4];\n"
        "    input bad_cond[if (1) 2];\n"
        "}\n"
        "declare ChildBroken {\n"
        "    output 123 x;\n"
        "    input 456 p;\n"
        "    func_in f(p) : x;\n"
        "}\n"
        "module ChildBroken {}\n"
        "declare TopBroken {\n"
        "    output out_v;\n"
        "}\n"
        "module TopBroken {\n"
        "    ChildBroken c;\n"
        "    integer gi;\n"
        "    out_v = c.f(1'b1);\n"
        '    generate (gi = 0; "bad"; gi++) { gi = gi + 1; }\n'
        "}\n"
    )
    edge_file = work / "edge_cases.nsx"
    edge_diag = work / "edge_diag.json"
    edge_idx = work / "edge_index.json"
    edge_file.write_text(edge_src, encoding="utf-8", newline="\n")

    proc = invoke_nsxc(
        nsxc_bin,
        [
            "--check",
            "--diagnostics-json", str(edge_diag),
            "--emit-semantic-index", str(edge_idx),
            str(edge_file),
        ],
    )
    assert proc.returncode != 0
    diags = json.loads(edge_diag.read_text(encoding="utf-8"))
    codes = Counter(d["code"] for d in diags)
    assert codes["E3002"] == 1, f"Expected E3002 on string generate condition, got {diags}"

    idx = json.loads(edge_idx.read_text(encoding="utf-8"))
    good_br = find_indexed_symbol(idx, "ShadowExt", "good_br", "output")
    assert good_br["width"] == {"t": 4, "v": 4, "s": 4} and good_br["widthResolved"]
    sx_sym = find_indexed_symbol(idx, "ShadowExt", "sx", "input")
    assert sx_sym["widthResolved"] is False, f"Unresolved local W must shadow outer W: {sx_sym}"
    bad_cond = find_indexed_symbol(idx, "ShadowExt", "bad_cond", "input")
    assert bad_cond["widthResolved"] is False

    pp_file = work / "pp_error.nsx"
    pp_diag = work / "pp_diag.json"
    pp_file.write_text(
        "#define X 1\n"
        "#else\n"
        "declare PpMod { output y; }\n"
        "module PpMod { y = undef_after_pp_error; }\n",
        encoding="utf-8",
        newline="\n",
    )
    pp_proc = invoke_nsxc(
        nsxc_bin,
        ["--check", "--diagnostics-json", str(pp_diag), str(pp_file)],
    )
    assert pp_proc.returncode != 0
    pp_diags = json.loads(pp_diag.read_text(encoding="utf-8"))
    assert len(pp_diags) == 1 and pp_diags[0]["stage"] == "preprocess", pp_diags
    assert pp_diags[0]["line"] == 2, pp_diags


def scenario_clean_check_with_index(nsxc_bin: Path, work: Path) -> None:
    clean_file = work / "clean_chk.nsx"
    idx_out = work / "clean_chk_index.json"
    clean_file.write_text(
        "declare CleanChk { input x[4]; output y[8]; }\n"
        "module CleanChk { y = x * x; }\n",
        encoding="utf-8",
        newline="\n",
    )
    proc = invoke_nsxc(
        nsxc_bin,
        ["--check", "--emit-semantic-index", str(idx_out), str(clean_file)],
    )
    assert proc.returncode == 0, f"Clean --check failed: {proc.stderr}"
    idx = json.loads(idx_out.read_text(encoding="utf-8"))
    x_sym = find_indexed_symbol(idx, "CleanChk", "x", "input")
    assert x_sym["referenceCount"] == 2


def scenario_clean_sv_compile_with_index(
    nsxc_bin: Path, work: Path, firtool_bin: Path | None
) -> None:
    clean_file = work / "clean_ok.nsx"
    sv_out = work / "clean_ok.sv"
    idx_out = work / "clean_index.json"
    clean_file.write_text(
        "declare CleanOk { input x[4]; output y[8]; }\n"
        "module CleanOk { y = x * x; }\n",
        encoding="utf-8",
        newline="\n",
    )
    cli = ["--output", str(sv_out), "--emit-semantic-index", str(idx_out)]
    if firtool_bin is not None:
        cli.extend(["--firtool", str(firtool_bin)])
    cli.append(str(clean_file))
    proc = invoke_nsxc(nsxc_bin, cli)
    assert proc.returncode == 0, f"Clean SV compile failed: {proc.stderr}"
    assert sv_out.is_file() and "module CleanOk" in sv_out.read_text(encoding="utf-8")
    idx = json.loads(idx_out.read_text(encoding="utf-8"))
    x_sym = find_indexed_symbol(idx, "CleanOk", "x", "input")
    assert x_sym["referenceCount"] == 2


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--nsxc", required=True, type=Path)
    ap.add_argument("--firtool", default=None, type=Path)
    ap.add_argument("--with-firtool", action="store_true")
    args = ap.parse_args()

    nsxc_bin = args.nsxc.resolve()
    assert nsxc_bin.is_file(), f"nsxc binary not found: {nsxc_bin}"

    with tempfile.TemporaryDirectory(prefix="nsx_e2e_err_idx_") as tmp_dir:
        work = Path(tmp_dir)
        if args.with_firtool:
            firtool_bin = args.firtool.resolve() if args.firtool else None
            scenario_clean_sv_compile_with_index(nsxc_bin, work, firtool_bin)
        else:
            scenario_parser_multi_level_recovery(nsxc_bin, work)
            scenario_sema_local_recovery_and_cascades(nsxc_bin, work)
            scenario_semantic_index_queries(nsxc_bin, work)
            scenario_edge_case_regressions(nsxc_bin, work)
            scenario_clean_check_with_index(nsxc_bin, work)
    print("nsx_error_recovery_semantic_index_e2e: all checks passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
