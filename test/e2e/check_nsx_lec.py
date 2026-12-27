#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""End-to-end binary tests for `nsx lec` and `nsx lec --codegen` (#168)."""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

REPO_ROOT = Path(__file__).resolve().parents[2]


def run_lec(nsx_bin: Path, argv: list[str], *, cwd: Path, env: dict[str, str]) -> subprocess.CompletedProcess[str]:
    return subprocess.run([str(nsx_bin), "lec", *argv], cwd=cwd, env=env, capture_output=True, text=True)


def make_mutating_nsxc_wrapper(
    work_dir: Path,
    real_nsxc: Path,
    label: str,
    old_snippet: str,
    new_snippet: str,
    *,
    replace_whole_sv: str | None = None,
) -> Path:
    """本物の nsxc を実行した後に --output の生成 SystemVerilog を書き換えるラッパーを生成する。"""
    py_script = work_dir / f"wrap_{label}.py"
    py_script.write_text(
        "import pathlib, subprocess, sys\n"
        f"real_nsxc = {str(real_nsxc)!r}\n"
        f"old_s = {old_snippet!r}\n"
        f"new_s = {new_snippet!r}\n"
        f"whole_sv = {replace_whole_sv!r}\n"
        "args = sys.argv[1:]\n"
        "rc = subprocess.call([real_nsxc, *args])\n"
        "if rc != 0:\n"
        "    sys.exit(rc)\n"
        "if '--output' in args:\n"
        "    sv_p = pathlib.Path(args[args.index('--output') + 1])\n"
        "    if whole_sv is not None:\n"
        "        sv_p.write_text(whole_sv, encoding='utf-8')\n"
        "    else:\n"
        "        txt = sv_p.read_text(encoding='utf-8')\n"
        "        assert old_s in txt, f'expected {old_s!r} in generated SV:\\n{txt}'\n"
        "        sv_p.write_text(txt.replace(old_s, new_s, 1), encoding='utf-8')\n"
        "sys.exit(0)\n",
        encoding="utf-8",
    )
    if os.name == "nt":
        cmd_p = work_dir / f"wrap_{label}.cmd"
        cmd_p.write_text(f'@"{sys.executable}" "{py_script}" %*\r\n', encoding="utf-8")
        return cmd_p
    sh_p = work_dir / f"wrap_{label}.sh"
    sh_p.write_text(f'#!/bin/sh\nexec "{sys.executable}" "{py_script}" "$@"\n', encoding="utf-8")
    sh_p.chmod(0o755)
    return sh_p


def check_mode_a_nsl_migration_and_multicycle(nsx_bin: Path, work: Path, base_env: dict[str, str]) -> None:
    """Mode A: NSL 旧資産から NSX への移行証明、順序回路パイプライン、反例波形、衝突防止を検証する。"""
    hdr_dir = work / "headers"
    hdr_dir.mkdir()
    hdr_file = hdr_dir / "pipe_cfg.nsxh"
    hdr_file.write_text("#define INIT_BIAS 8'h10\n", encoding="utf-8")

    # 1. NSL 旧資産（proc_name・do 予約語・.{...} 代入）と厳格 NSX 実装の非有界等価性証明（--compat 自動判定）を確認する。
    legacy_p = work / "legacy_proc.nsl"
    modern_p = work / "modern_fsm.nsx"
    legacy_p.write_text(
        '#include "pipe_cfg.nsxh"\n'
        "declare ProcUnit {\n"
        "    input start, step_in[8];\n"
        "    output busy, total[8];\n"
        "}\n"
        "module ProcUnit {\n"
        "    reg hi_n[4] = 4'h1, lo_n[4] = 4'h0;\n"
        "    reg load_arg[8] = 8'd0, fin_arg[8] = 8'd0;\n"
        "    wire do_in[8];\n"
        "    func_self do(do_in);\n"
        "    proc_name LOAD(load_arg), FINISH(fin_arg);\n"
        "    func do {\n"
        "        .{hi_n, lo_n} := do_in + SCALE_ADD;\n"
        "    }\n"
        "    if (start && !LOAD && !FINISH) {\n"
        "        LOAD(step_in);\n"
        "    }\n"
        "    proc LOAD {\n"
        "        do(load_arg);\n"
        "        FINISH({hi_n, lo_n});\n"
        "    }\n"
        "    proc FINISH {\n"
        "        .{hi_n, lo_n} := fin_arg ^ INIT_BIAS;\n"
        "        finish;\n"
        "    }\n"
        "    busy = LOAD | FINISH;\n"
        "    total = {hi_n, lo_n};\n"
        "}\n",
        encoding="utf-8",
    )
    modern_p.write_text(
        '#include "pipe_cfg.nsxh"\n'
        "declare ModernFsm {\n"
        "    input start, step_in[8];\n"
        "    output busy, total[8];\n"
        "}\n"
        "module ModernFsm {\n"
        "    reg acc[8] = INIT_BIAS;\n"
        "    reg arg_r[8] = 8'd0;\n"
        "    state_name IDLE, S_LOAD, S_FIN;\n"
        "    first_state IDLE;\n"
        "    state IDLE {\n"
        "        busy = 1'b0;\n"
        "        if (start) { arg_r := step_in; goto S_LOAD; }\n"
        "    }\n"
        "    state S_LOAD {\n"
        "        busy = 1'b1;\n"
        "        acc := arg_r + SCALE_ADD;\n"
        "        arg_r := acc;\n"
        "        goto S_FIN;\n"
        "    }\n"
        "    state S_FIN {\n"
        "        busy = 1'b1;\n"
        "        acc := arg_r ^ INIT_BIAS;\n"
        "        goto IDLE;\n"
        "    }\n"
        "    total = acc;\n"
        "}\n",
        encoding="utf-8",
    )

    stale_wave = work / "stale_pass.vcd"
    stale_wave.write_text("STALE_CONTENT", encoding="utf-8")
    p_mig = run_lec(
        nsx_bin,
        [
            str(legacy_p), str(modern_p),
            "-I", str(hdr_dir), "-DSCALE_ADD=8'd5",
            "--prove", "--bound", "8",
            "--wave", str(stale_wave), "--json",
        ],
        cwd=work,
        env=base_env,
    )
    assert p_mig.returncode == 0, p_mig.stderr
    rep_mig = json.loads(p_mig.stdout)
    assert rep_mig["passed"] is True and rep_mig["status"] == "PROVED"
    assert rep_mig["lhs_module"] == "ProcUnit" and rep_mig["rhs_module"] == "ModernFsm"
    assert not stale_wave.exists(), "等価成立時は既存の古い --wave ファイルを削除しなければならない"

    # 明示 --compat strict 指定時は .nsl の非互換予約語 do がコンパイルエラー（終了コード 1）になることを確認する。
    p_strict_fail = run_lec(
        nsx_bin,
        [str(legacy_p), str(modern_p), "--compat", "strict", "-I", str(hdr_dir), "-DSCALE_ADD=8'd5", "--json"],
        cwd=work,
        env=base_env,
    )
    assert p_strict_fail.returncode == 1
    assert json.loads(p_strict_fail.stdout)["status"] == "COMPILE_ERROR"

    # 2. サイクル 2 で初めて差分が現れるバグ入りリファクタリングで反例 VCD / JSON 波形を検証する。
    gold_seq = work / "gold_acc.nsx"
    bug_seq = work / "bug_acc.nsx"
    gold_seq.write_text(
        "declare GoldAcc { input en, x[8]; output sum_q[8]; }\n"
        "module GoldAcc {\n"
        "    reg cnt[2] = 2'd0;\n"
        "    reg s[8] = 8'd0;\n"
        "    if (en) { cnt := cnt + 2'd1; s := s + x; }\n"
        "    sum_q = s;\n"
        "}\n",
        encoding="utf-8",
    )
    bug_seq.write_text(
        "declare BugAcc { input en, x[8]; output sum_q[8]; }\n"
        "module BugAcc {\n"
        "    reg cnt[2] = 2'd0;\n"
        "    reg s[8] = 8'd0;\n"
        "    if (en) { cnt := cnt + 2'd1; s := s + x; }\n"
        "    if (cnt == 2'd2 && x == 8'h3C) sum_q = s ^ 8'h01; else sum_q = s;\n"
        "}\n",
        encoding="utf-8",
    )

    # --bound 1 では有界等価（終了コード 0）、--bound 1 --prove では帰納法未確定（終了コード 1）となることを確認する。
    p_b1 = run_lec(nsx_bin, [str(gold_seq), str(bug_seq), "--bound", "1", "--json"], cwd=work, env=base_env)
    assert p_b1.returncode == 0 and json.loads(p_b1.stdout)["status"] == "EQUIVALENT"

    p_inc = run_lec(nsx_bin, [str(gold_seq), str(bug_seq), "--bound", "1", "--prove", "--json"], cwd=work, env=base_env)
    assert p_inc.returncode == 1 and json.loads(p_inc.stdout)["status"] == "INCONCLUSIVE"

    vcd_out = work / "cex_cyc2.vcd"
    json_out = work / "cex_cyc2.json"
    p_bug = run_lec(
        nsx_bin,
        [str(gold_seq), str(bug_seq), "--bound", "4", "--wave", str(vcd_out), "--json"],
        cwd=work,
        env=base_env,
    )
    assert p_bug.returncode == 1
    rep_bug = json.loads(p_bug.stdout)
    assert rep_bug["status"] == "NOT_EQUIVALENT" and rep_bug["violation_cycle"] == 2
    assert rep_bug["diverged_outputs"][0]["name"] == "sum_q"
    assert "V6103" in p_bug.stderr and "sum_q" in p_bug.stderr
    vcd_txt = vcd_out.read_text(encoding="utf-8")
    for token in ("$scope module miter $end", "$scope module lhs $end", "$scope module rhs $end", "miter_diff", "#20"):
        assert token in vcd_txt, f"missing {token} in VCD"

    p_bug_j = run_lec(nsx_bin, [str(gold_seq), str(bug_seq), "--bound", "4", "--wave", str(json_out)], cwd=work, env=base_env)
    assert p_bug_j.returncode == 1 and "NOT_EQUIVALENT at cycle 2" in p_bug_j.stdout
    j_wave = json.loads(json_out.read_text(encoding="utf-8"))
    assert j_wave["violation_cycle"] == 2 and j_wave["miter_diff"] == ["0", "0", "1"]

    # 3. 入力ソースや #include ヘッダと衝突する --wave 指定が終了コード 2 で拒否され元ファイルが保護されることを確認する。
    orig_gold = gold_seq.read_text(encoding="utf-8")
    orig_hdr = hdr_file.read_text(encoding="utf-8")
    for collide_target in (gold_seq, bug_seq):
        c_res = run_lec(nsx_bin, [str(gold_seq), str(bug_seq), "--wave", str(collide_target)], cwd=work, env=base_env)
        assert c_res.returncode == 2 and c_res.stderr.strip()
    c_hdr = run_lec(
        nsx_bin,
        [str(legacy_p), str(modern_p), "-I", str(hdr_dir), "-DSCALE_ADD=8'd5", "--wave", str(hdr_file)],
        cwd=work,
        env=base_env,
    )
    assert c_hdr.returncode == 2 and c_hdr.stderr.strip()
    assert gold_seq.read_text(encoding="utf-8") == orig_gold
    assert hdr_file.read_text(encoding="utf-8") == orig_hdr

    # 4. ポート不一致（PORT_MISMATCH）で終了コード 1 が返ることを確認する。
    mismatch_p = work / "port_mm.nsx"
    mismatch_p.write_text("declare PortMm { input en, x[8]; output sum_q[4]; }\nmodule PortMm { sum_q = x[3:0]; }\n", encoding="utf-8")
    p_pm = run_lec(nsx_bin, [str(gold_seq), str(mismatch_p), "--json"], cwd=work, env=base_env)
    assert p_pm.returncode == 1 and json.loads(p_pm.stdout)["status"] == "PORT_MISMATCH"


def check_mode_b_codegen_smt_and_mutations(
    nsx_bin: Path, nsxc_bin: Path, work: Path, base_env: dict[str, str]
) -> None:
    """Mode B (--codegen): SMT 翻訳等価検証（-O0/-O1/-O2/--debug・メモリ・双方向バス）および変異 SV 検出を検証する。"""
    # 1. 依存パッケージ・active-low 同期リセット設定を持つ nsx.toml プロジェクトでの翻訳等価証明を確認する。
    dep_pkg = work / "alu_dep"
    (dep_pkg / "src").mkdir(parents=True)
    (dep_pkg / "nsx.toml").write_text(
        '[package]\nname = "alu_dep"\n[build]\nsources = ["src/alu.nsx"]\n',
        encoding="utf-8",
    )
    (dep_pkg / "src" / "alu.nsx").write_text(
        "declare AluSub {\n"
        "    input a[8], b[4], sh[2];\n"
        "    output res[8];\n"
        "}\n"
        "module AluSub {\n"
        "    wire sext_b[8];\n"
        "    sext_b = 8#(b);\n"
        "    res = ((a + sext_b) << sh) ^ (a >> sh) ^ {7'd0, a[sh]};\n"
        "}\n",
        encoding="utf-8",
    )

    app_pkg = work / "soc_app"
    (app_pkg / "src").mkdir(parents=True)
    (app_pkg / "nsx.toml").write_text(
        '[package]\nname = "soc_app"\n'
        '[build]\nsources = ["src/top.nsx"]\ntop = "SocTop"\n'
        'options = ["--reset-polarity", "active-low", "--reset-mode", "sync"]\n'
        '[dependencies]\nalu_dep = { path = "../alu_dep" }\n',
        encoding="utf-8",
    )
    (app_pkg / "src" / "top.nsx").write_text(
        "declare SocTop {\n"
        "    input go, we, addr[2], din[8], b_in[4], io_oe;\n"
        "    output dout[8], bus_obs[4];\n"
        "    inout pad_bus[4];\n"
        "}\n"
        "module SocTop {\n"
        "    AluSub alu;\n"
        "    reg acc[8] = 8'hA5;\n"
        "    reg free_r[8];\n"
        "    reg const_tag[4] = 4'hC;\n"
        "    mem tbl[4][8] = {8'h11, 8'h22, 8'h33, 8'h44};\n"
        "    state_name ST_IDLE, ST_WORK;\n"
        "    alu.a = acc;\n"
        "    alu.b = b_in;\n"
        "    alu.sh = addr;\n"
        "    free_r := din;\n"
        "    if (we) tbl[addr] := alu.res;\n"
        "    state ST_IDLE { if (go) { acc := din; goto ST_WORK; } }\n"
        "    state ST_WORK { acc := alu.res ^ tbl[addr]; goto ST_IDLE; }\n"
        "    if (io_oe) pad_bus = b_in ^ const_tag;\n"
        "    bus_obs = pad_bus;\n"
        "    dout = acc ^ free_r;\n"
        "}\n",
        encoding="utf-8",
    )

    for opt_flags in ([], ["-O0"], ["-O1"], ["-O2"], ["--debug"]):
        p_ok = run_lec(nsx_bin, ["--codegen", *opt_flags, "--json"], cwd=app_pkg / "src", env=base_env)
        assert p_ok.returncode == 0, f"flags={opt_flags} failed:\n{p_ok.stderr}\n{p_ok.stdout}"
        rep_ok = json.loads(p_ok.stdout)
        assert rep_ok["passed"] is True and rep_ok["status"] == "PROVED"
        assert rep_ok["module"] == "SocTop" and rep_ok["backend"] == "smt"
        assert rep_ok["checked_outputs"] == 3
        assert rep_ok["checked_registers"] >= 3
        assert rep_ok["checked_memories"] == 1

    # 2. ネガティブ検証: ラッパー NSXC で生成 SystemVerilog の演算子・レジスタ更新・クロック極性・構文を意図的に破壊し検出を確認する。
    target_nsx = work / "mut_target.nsx"
    target_nsx.write_text(
        "declare MutTarget {\n"
        "    input en, a[8], b[8];\n"
        "    output sum_out[8], reg_out[8];\n"
        "}\n"
        "module MutTarget {\n"
        "    reg acc[8] = 8'h00;\n"
        "    if (en) acc := acc + 8'h01;\n"
        "    sum_out = a + b;\n"
        "    reg_out = acc;\n"
        "}\n",
        encoding="utf-8",
    )
    p_clean = run_lec(nsx_bin, ["--codegen", "--json", str(target_nsx)], cwd=work, env=base_env)
    assert p_clean.returncode == 0 and json.loads(p_clean.stdout)["status"] == "PROVED"

    # (a) 組み合わせ出力 sum_out = a + b の '+' を '-' に改変 -> NOT_EQUIVALENT (exit 1, name == 'sum_out')
    w_out_bug = make_mutating_nsxc_wrapper(work, nsxc_bin, "out_flip", "a + b", "a - b")
    env_out_bug = {**base_env, "NSXC": str(w_out_bug)}
    p_out_bug = run_lec(nsx_bin, ["--codegen", "--json", str(target_nsx)], cwd=work, env=env_out_bug)
    assert p_out_bug.returncode == 1, p_out_bug.stderr
    rep_out_bug = json.loads(p_out_bug.stdout)
    assert rep_out_bug["passed"] is False and rep_out_bug["status"] == "NOT_EQUIVALENT"
    assert rep_out_bug["mismatches"][0]["kind"] == "output"
    assert rep_out_bug["mismatches"][0]["name"] == "sum_out"
    assert rep_out_bug["mismatches"][0]["witness"]
    assert "V6202" in p_out_bug.stderr and "sum_out" in p_out_bug.stderr

    # (b) 順序レジスタ acc <= acc + 8'h1 の増分定数を 8'h3 に改変 -> NOT_EQUIVALENT (exit 1, name == 'acc')
    w_reg_bug = make_mutating_nsxc_wrapper(work, nsxc_bin, "reg_flip", "8'h1", "8'h3")
    env_reg_bug = {**base_env, "NSXC": str(w_reg_bug)}
    p_reg_bug = run_lec(nsx_bin, ["--codegen", "--json", str(target_nsx)], cwd=work, env=env_reg_bug)
    assert p_reg_bug.returncode == 1, p_reg_bug.stderr
    rep_reg_bug = json.loads(p_reg_bug.stdout)
    assert rep_reg_bug["status"] == "NOT_EQUIVALENT"
    assert rep_reg_bug["mismatches"][0]["kind"] == "register"
    assert rep_reg_bug["mismatches"][0]["name"] == "acc"
    assert "V6203" in p_reg_bug.stderr

    # (c) クロック極性 posedge m_clock を negedge m_clock に改変 -> NOT_EQUIVALENT (exit 1)
    w_clk_bug = make_mutating_nsxc_wrapper(work, nsxc_bin, "clk_flip", "posedge m_clock", "negedge m_clock")
    env_clk_bug = {**base_env, "NSXC": str(w_clk_bug)}
    p_clk_bug = run_lec(nsx_bin, ["--codegen", "--json", str(target_nsx)], cwd=work, env=env_clk_bug)
    assert p_clk_bug.returncode == 1 and json.loads(p_clk_bug.stdout)["status"] == "NOT_EQUIVALENT"

    # (d) 破損した構文不正の SystemVerilog -> PARSE_ERROR (exit 2)
    w_parse_err = make_mutating_nsxc_wrapper(
        work, nsxc_bin, "corrupt_sv", "", "", replace_whole_sv="module Broken(input a\n"
    )
    env_parse_err = {**base_env, "NSXC": str(w_parse_err)}
    p_parse_err = run_lec(nsx_bin, ["--codegen", "--json", str(target_nsx)], cwd=work, env=env_parse_err)
    assert p_parse_err.returncode == 2
    assert json.loads(p_parse_err.stdout)["status"] == "PARSE_ERROR"


def check_mode_b_lean_backend(
    nsx_bin: Path, nsxc_bin: Path, work: Path, base_env: dict[str, str], has_firtool: bool
) -> None:
    """Mode B (--backend lean): 欠落検証器の終了コード 2、および Lean 4 導入環境での実カーネル証明を検証する。"""
    simple_nsx = work / "lean_target.nsx"
    simple_nsx.write_text(
        "declare LeanTarget {\n"
        "    input en, x[8];\n"
        "    output y[8];\n"
        "}\n"
        "module LeanTarget {\n"
        "    reg r[8] = 8'd0;\n"
        "    if (en) r := r + x; else r := r;\n"
        "    y = r ^ 8'h55;\n"
        "}\n",
        encoding="utf-8",
    )

    if not has_firtool:
        # firtool 未構成ビルドでもダミー NSXC で --nsx-tv 未検出時の終了コード 2 を検証する。
        noop_nsxc = make_mutating_nsxc_wrapper(
            work, nsxc_bin, "stub", "", "", replace_whole_sv="module LeanTarget(input m_clock); endmodule\n"
        )
        stub_py = work / "stub_nsxc.py"
        stub_py.write_text(
            "import pathlib, sys\n"
            "args = sys.argv[1:]\n"
            "for flag in ('--output', '--emit-core-ir', '--emit-trace'):\n"
            "    if flag in args:\n"
            "        pathlib.Path(args[args.index(flag) + 1]).write_text('{}', encoding='utf-8')\n",
            encoding="utf-8",
        )
        if os.name != "nt":
            noop_nsxc.write_text(f'#!/bin/sh\nexec "{sys.executable}" "{stub_py}" "$@"\n', encoding="utf-8")
            noop_nsxc.chmod(0o755)
        no_tv_env = {**base_env, "NSXC": str(noop_nsxc)}
    else:
        no_tv_env = base_env

    p_no_tv = run_lec(
        nsx_bin,
        ["--codegen", "--backend", "lean", "--nsx-tv", str(work / "missing_nsx_tv"), "--json", str(simple_nsx)],
        cwd=work,
        env=no_tv_env,
    )
    assert p_no_tv.returncode == 2, p_no_tv.stderr
    assert json.loads(p_no_tv.stdout)["status"] == "TOOL_UNAVAILABLE"

    if not has_firtool:
        return

    tv_cand = REPO_ROOT / "specs" / "lean" / ".lake" / "build" / "bin" / ("nsx-tv.exe" if os.name == "nt" else "nsx-tv")
    elan_lake = Path.home() / ".elan" / "bin" / ("lake.exe" if os.name == "nt" else "lake")
    has_lake = bool(shutil.which("lake")) or elan_lake.is_file()
    if tv_cand.is_file() and has_lake:
        p_lean_ok = run_lec(
            nsx_bin,
            ["--codegen", "--backend", "lean", "--nsx-tv", str(tv_cand), "--json", str(simple_nsx)],
            cwd=work,
            env=base_env,
        )
        assert p_lean_ok.returncode == 0, f"nsx-tv failed:\n{p_lean_ok.stderr}\n{p_lean_ok.stdout}"
        rep_lean = json.loads(p_lean_ok.stdout)
        assert rep_lean["passed"] is True and rep_lean["backend"] == "lean" and rep_lean["status"] == "PROVED"

        # 改変 SV では Lean カーネル証明も確実に失敗（終了コード 1・NOT_EQUIVALENT）することを確認する。
        w_lean_bad = make_mutating_nsxc_wrapper(work, nsxc_bin, "lean_flip", "8'h55", "8'h54")
        env_lean_bad = {**base_env, "NSXC": str(w_lean_bad)}
        p_lean_bad = run_lec(
            nsx_bin,
            ["--codegen", "--backend", "lean", "--nsx-tv", str(tv_cand), "--json", str(simple_nsx)],
            cwd=work,
            env=env_lean_bad,
        )
        assert p_lean_bad.returncode == 1
        assert json.loads(p_lean_bad.stdout)["status"] == "NOT_EQUIVALENT"


def resolve_firtool(explicit_ft: str | None, nsxc_bin: Path) -> str | None:
    if explicit_ft:
        return explicit_ft
    ft_name = "firtool.exe" if os.name == "nt" else "firtool"
    sibling = nsxc_bin.resolve().parent / ft_name
    if sibling.is_file():
        return str(sibling)
    on_path = shutil.which("firtool")
    if on_path:
        return on_path
    bundled = REPO_ROOT / ".tools" / "circt" / "firtool-1.164.0" / "bin" / ft_name
    if bundled.is_file():
        return str(bundled)
    return None


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--nsx", type=Path, required=True)
    parser.add_argument("--nsxc", type=Path, required=True)
    parser.add_argument("--firtool", default=None)
    parser.add_argument("--without-firtool", action="store_true")
    args = parser.parse_args()

    assert args.nsx.is_file(), f"nsx binary not found: {args.nsx}"
    assert args.nsxc.is_file(), f"nsxc binary not found: {args.nsxc}"

    base_env = os.environ.copy()
    base_env["NSXC"] = str(args.nsxc.resolve())
    firtool = None if args.without_firtool else resolve_firtool(args.firtool, args.nsxc)
    if firtool:
        base_env["NSX_FIRTOOL"] = firtool

    with tempfile.TemporaryDirectory(prefix="nsx_lec_e2e_") as tmp:
        work = Path(tmp)
        check_mode_a_nsl_migration_and_multicycle(args.nsx, work, base_env)
        if firtool:
            check_mode_b_codegen_smt_and_mutations(args.nsx, args.nsxc, work, base_env)
        check_mode_b_lean_backend(args.nsx, args.nsxc, work, base_env, bool(firtool))

    print("[check_nsx_lec] ALL E2E LEC & CODEGEN TRANSLATION VALIDATION TESTS PASSED")
    return 0


if __name__ == "__main__":
    sys.exit(main())
