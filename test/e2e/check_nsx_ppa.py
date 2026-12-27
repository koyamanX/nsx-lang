#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""`nsx ppa`（Yosys 早期面積・最大論理段数見積もり・クリティカルパス NSX 信号逆対応付け）の E2E テスト (#177)。"""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


def invoke_ppa(
    nsx_bin: Path,
    extra_args: list[str],
    *,
    cwd: Path,
    env: dict[str, str],
) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [str(nsx_bin), "ppa", *extra_args],
        cwd=cwd,
        env=env,
        capture_output=True,
        text=True,
    )


def line_number_of(src_text: str, needle: str) -> int:
    for idx, raw in enumerate(src_text.splitlines(), 1):
        if needle in raw:
            return idx
    raise AssertionError(f"snippet {needle!r} not found in source")


def locate_yosys_for_test(env: dict[str, str]) -> str | None:
    override = env.get("YOSYS", "").strip()
    if override and Path(override).is_file():
        return override
    return shutil.which("yosys", path=env.get("PATH"))


def verify_cli_and_error_contracts(nsx_bin: Path, work: Path, env: dict[str, str]) -> None:
    """Yosys の有無に依存しない CLI オプション・コンパイルエラー・Yosys 未検出終了コードを検証する。"""
    h_long = invoke_ppa(nsx_bin, ["--help"], cwd=work, env=env)
    h_short = invoke_ppa(nsx_bin, ["-h"], cwd=work, env=env)
    assert h_long.returncode == 0 and "ppa" in h_long.stdout
    assert h_short.returncode == 0 and "ppa" in h_short.stdout

    # nsx.toml が存在しないディレクトリで入力ファイル省略時は終了コード 2 を返すことを確認する。
    empty_dir = work / "no_manifest_here"
    empty_dir.mkdir()
    r_no_manifest = invoke_ppa(nsx_bin, [], cwd=empty_dir, env=env)
    assert r_no_manifest.returncode == 2 and r_no_manifest.stderr.strip() != ""

    valid_file = work / "tiny_valid.nsx"
    valid_file.write_text(
        "declare TinyValid { input a[4]; output y[4]; }\n"
        "module TinyValid { y = a + 4'd1; }\n",
        encoding="utf-8",
    )

    # 規定外のフラグや引数欠落は終了コード 2 で拒否されることを確認する。
    for invalid_argv in (
        ["--bogus-flag", str(valid_file)],
        ["-O4", str(valid_file)],
        ["--compat", "verilog", str(valid_file)],
        ["--top=", str(valid_file)],
        ["--yosys=", str(valid_file)],
        ["-I"],
        ["-D"],
    ):
        res = invoke_ppa(nsx_bin, invalid_argv, cwd=work, env=env)
        assert res.returncode == 2 and res.stderr.strip() != "", f"expected rc=2 for {invalid_argv}"

    # 存在しない --yosys パスおよび YOSYS 環境変数では導入案内を伴う終了コード 2 を返すことを確認する。
    ghost_yosys = work / "nonexistent_yosys_exe"
    r_flag_miss = invoke_ppa(nsx_bin, ["--yosys", str(ghost_yosys), str(valid_file)], cwd=work, env=env)
    assert r_flag_miss.returncode == 2
    for hint_tok in ("apt-get install yosys", "brew install yosys", "--yosys", "YOSYS"):
        assert hint_tok in r_flag_miss.stderr, f"missing {hint_tok!r} in stderr:\n{r_flag_miss.stderr}"

    bad_y_env = dict(env)
    bad_y_env["YOSYS"] = str(ghost_yosys)
    r_env_miss = invoke_ppa(nsx_bin, [str(valid_file)], cwd=work, env=bad_y_env)
    assert r_env_miss.returncode == 2 and "YOSYS" in r_env_miss.stderr

    # 構文エラー・意味エラー・存在しない --top 指定は PATH 上に yosys が無くても終了コード 1 を返すことを確認する。
    isolated_env = dict(env)
    isolated_env.pop("YOSYS", None)
    isolated_env["PATH"] = str(empty_dir)

    syntax_bad = work / "syntax_bad.nsx"
    syntax_bad.write_text("declare SynBad { output y; }\nmodule SynBad { y = ; }\n", encoding="utf-8")
    r_syn = invoke_ppa(nsx_bin, [str(syntax_bad)], cwd=work, env=isolated_env)
    assert r_syn.returncode == 1 and "E2001" in r_syn.stderr

    sema_bad = work / "sema_bad.nsx"
    sema_bad.write_text("declare SemaBad { output y[4]; }\nmodule SemaBad { y = unknown_w; }\n", encoding="utf-8")
    r_sem = invoke_ppa(nsx_bin, [str(sema_bad)], cwd=work, env=isolated_env)
    assert r_sem.returncode == 1 and "E4021" in r_sem.stderr

    r_notop = invoke_ppa(nsx_bin, ["--top", "NoSuchModule", str(valid_file)], cwd=work, env=isolated_env)
    assert r_notop.returncode == 1 and r_notop.stderr.strip() != ""


def verify_combinational_and_sequential_paths(
    nsx_bin: Path, work: Path, env: dict[str, str]
) -> None:
    """純組み合わせ回路（input -> output / 段数0直結）と順序回路（reg -> reg）の面積・始終点逆対応付けを検証する。"""
    comb_src = (
        "declare PureComb {\n"
        "    input lhs[8], rhs[8];\n"
        "    output out_v[8];\n"
        "}\n"
        "module PureComb {\n"
        "    out_v = ((lhs + rhs) * lhs) ^ rhs;\n"
        "}\n"
        "declare DirectFeed {\n"
        "    input src_p[4];\n"
        "    output dst_p[4];\n"
        "}\n"
        "module DirectFeed {\n"
        "    dst_p = src_p;\n"
        "}\n"
    )
    comb_file = work / "comb_cases.nsx"
    comb_file.write_text(comb_src, encoding="utf-8")

    # 1. 純組み合わせ回路: ff_bits == 0, memory_bits == 0, input -> output クリティカルパスを確認する。
    r_comb = invoke_ppa(nsx_bin, ["--top", "PureComb", "--json", str(comb_file)], cwd=work, env=env)
    assert r_comb.returncode == 0, r_comb.stderr
    j_comb = json.loads(r_comb.stdout)
    assert j_comb["schema_version"] == "1.0" and j_comb["top_module"] == "PureComb"
    assert j_comb["summary"]["ff_bits"] == 0 and j_comb["summary"]["memory_bits"] == 0
    assert j_comb["summary"]["comb_cells"] > 10
    assert j_comb["summary"]["gate_cells"] == j_comb["summary"]["comb_cells"]
    assert j_comb["summary"]["max_logic_depth"] > 5

    cp_comb = j_comb["critical_path"]
    assert cp_comb["logic_depth"] == j_comb["summary"]["max_logic_depth"]
    assert cp_comb["startpoint"]["kind"] == "input"
    assert cp_comb["startpoint"]["sv_name"] in ("lhs", "rhs")
    assert cp_comb["startpoint"]["nsx_name"].startswith(cp_comb["startpoint"]["sv_name"] + "[")
    assert cp_comb["startpoint"]["line"] == line_number_of(comb_src, "input lhs[8], rhs[8];")
    assert cp_comb["endpoint"]["kind"] == "output"
    assert cp_comb["endpoint"]["sv_name"] == "out_v"
    assert cp_comb["endpoint"]["nsx_name"].startswith("out_v[")
    assert cp_comb["endpoint"]["line"] == line_number_of(comb_src, "output out_v[8];")

    # 2. 論理段数 0 の直結配線回路: 暗黙クロック・リセットではなく実データ端子 src_p -> dst_p が選ばれることを確認する。
    r_feed = invoke_ppa(nsx_bin, ["--top=DirectFeed", "--json", str(comb_file)], cwd=work, env=env)
    assert r_feed.returncode == 0, r_feed.stderr
    j_feed = json.loads(r_feed.stdout)
    assert j_feed["summary"]["gate_cells"] == 0 and j_feed["summary"]["max_logic_depth"] == 0
    assert j_feed["critical_path"]["startpoint"]["nsx_name"] == "src_p[0]"
    assert j_feed["critical_path"]["startpoint"]["kind"] == "input"
    assert j_feed["critical_path"]["endpoint"]["nsx_name"] == "dst_p[0]"
    assert j_feed["critical_path"]["endpoint"]["kind"] == "output"

    # 3. 順序回路 (reg -> reg): クリティカルパスが FF 境界 (-noff) で正しく切断され state_acc -> state_acc に逆対応付けされることを確認する。
    seq_src = (
        "declare SeqLoop {\n"
        "    input step_en;\n"
        "    output obs[8];\n"
        "}\n"
        "module SeqLoop {\n"
        "    reg state_acc[8] = 8'd3;\n"
        "    if (step_en) {\n"
        "        state_acc := (state_acc * 8'd5) + 8'd11;\n"
        "    }\n"
        "    obs = state_acc;\n"
        "}\n"
    )
    seq_file = work / "seq_loop.nsx"
    seq_file.write_text(seq_src, encoding="utf-8")
    r_seq = invoke_ppa(nsx_bin, ["--json", str(seq_file)], cwd=work, env=env)
    assert r_seq.returncode == 0, r_seq.stderr
    j_seq = json.loads(r_seq.stdout)
    assert j_seq["summary"]["ff_bits"] == 8 and j_seq["summary"]["memory_bits"] == 0
    assert j_seq["summary"]["max_logic_depth"] > 4
    sp_seq = j_seq["critical_path"]["startpoint"]
    ep_seq = j_seq["critical_path"]["endpoint"]
    reg_line = line_number_of(seq_src, "reg state_acc[8] = 8'd3;")
    assert sp_seq["kind"] == "reg" and sp_seq["nsx_name"].startswith("state_acc[")
    assert ep_seq["kind"] == "reg" and ep_seq["nsx_name"].startswith("state_acc[")
    assert sp_seq["line"] == reg_line and ep_seq["line"] == reg_line


def verify_hierarchical_deep_vs_pipelined_and_manifest(
    nsx_bin: Path, work: Path, env: dict[str, str]
) -> None:
    """多階層回路（Child + Top・reg・mem・struct・FSM）で深い組み合わせ段とパイプライン版の段数・FF・メモリ・NSX 名を比較検証する。"""
    proj = work / "hier_dsp_proj"
    nested_dir = proj / "src" / "sub"
    inc_dir = proj / "include"
    nested_dir.mkdir(parents=True)
    inc_dir.mkdir(parents=True)

    (inc_dir / "dsp_defs.nsxh").write_text(
        "#ifndef MEM_DEPTH\n#define MEM_DEPTH 16\n#endif\n",
        encoding="utf-8",
    )

    child_text = (
        '#include "dsp_defs.nsxh"\n'
        "declare MacChild {\n"
        "    input sample_in[8], coeff_in[8], wr_en;\n"
        "    output tap_out[8];\n"
        "}\n"
        "module MacChild {\n"
        "    reg acc_r[8] = 8'd1;\n"
        "    mem hist_mem[MEM_DEPTH][8] = {8'd1, 8'd2, 8'd3, 8'd4};\n"
        "    if (wr_en) {\n"
        "        acc_r := acc_r + sample_in;\n"
        "        hist_mem[sample_in[3:0]] := acc_r ^ coeff_in;\n"
        "    }\n"
        "    tap_out = acc_r ^ hist_mem[sample_in[3:0]];\n"
        "}\n"
    )
    top_text = (
        '#include "dsp_defs.nsxh"\n'
        '#pragma nsx warning "early ppa hierarchical check"\n'
        "struct FrameReg {\n"
        "    tag_bit;\n"
        "    payload[8];\n"
        "};\n"
        "declare DeepHierTop {\n"
        "    input x_in[8], k_in[8], go;\n"
        "    output y_out[8];\n"
        "}\n"
        "module DeepHierTop {\n"
        "    MacChild u0;\n"
        "    FrameReg reg pkt_r = 9'd1;\n"
        "    state_name IDLE, COMPUTE;\n"
        "    first_state IDLE;\n"
        "    u0.sample_in = x_in;\n"
        "    u0.coeff_in = k_in;\n"
        "    u0.wr_en = go;\n"
        "    state IDLE {\n"
        "        if (go) {\n"
        "            pkt_r.tag_bit := ~pkt_r.tag_bit;\n"
        "            pkt_r.payload := x_in;\n"
        "            goto COMPUTE;\n"
        "        }\n"
        "    }\n"
        "    state COMPUTE {\n"
        "        pkt_r.payload := (((u0.tap_out * pkt_r.payload) + k_in) * (u0.tap_out + 8'd3)) + pkt_r.payload;\n"
        "        goto IDLE;\n"
        "    }\n"
        "    if (pkt_r.tag_bit) y_out = pkt_r.payload; else y_out = u0.tap_out;\n"
        "}\n"
        "declare PipelinedHierTop {\n"
        "    input x_in[8], k_in[8], go;\n"
        "    output y_out[8];\n"
        "}\n"
        "module PipelinedHierTop {\n"
        "    MacChild u0;\n"
        "    FrameReg reg pkt_r = 9'd1;\n"
        "    reg stg1_r[8] = 8'd0;\n"
        "    reg stg2_r[8] = 8'd0;\n"
        "    state_name IDLE, COMPUTE;\n"
        "    first_state IDLE;\n"
        "    u0.sample_in = x_in;\n"
        "    u0.coeff_in = k_in;\n"
        "    u0.wr_en = go;\n"
        "    stg1_r := u0.tap_out + k_in;\n"
        "    stg2_r := stg1_r ^ pkt_r.payload;\n"
        "    state IDLE {\n"
        "        if (go) {\n"
        "            pkt_r.tag_bit := ~pkt_r.tag_bit;\n"
        "            pkt_r.payload := x_in;\n"
        "            goto COMPUTE;\n"
        "        }\n"
        "    }\n"
        "    state COMPUTE {\n"
        "        pkt_r.payload := stg2_r + 8'd3;\n"
        "        goto IDLE;\n"
        "    }\n"
        "    if (pkt_r.tag_bit) y_out = pkt_r.payload; else y_out = stg2_r;\n"
        "}\n"
    )

    (proj / "src" / "child.nsx").write_text(child_text, encoding="utf-8")
    (proj / "src" / "top.nsx").write_text(top_text, encoding="utf-8")
    (proj / "nsx.toml").write_text(
        '[package]\nname = "hier_dsp_proj"\n\n'
        '[build]\nsources = ["src/child.nsx", "src/top.nsx"]\n'
        'top = "DeepHierTop"\n'
        'options = ["-O2"]\n',
        encoding="utf-8",
    )

    # サブディレクトリからのマニフェスト上方探索と既定テーブル出力、および非致命警告 W1010 の stderr 出力を確認する。
    r_deep_tbl = invoke_ppa(nsx_bin, ["-I", str(inc_dir)], cwd=nested_dir, env=env)
    assert r_deep_tbl.returncode == 0, r_deep_tbl.stderr
    assert "W1010" in r_deep_tbl.stderr and "early ppa hierarchical check" in r_deep_tbl.stderr
    for expected_col in ("MacChild", "DeepHierTop", "Total", "Max Logic Depth:", "Startpoint:", "Endpoint:"):
        assert expected_col in r_deep_tbl.stdout, f"missing {expected_col!r} in:\n{r_deep_tbl.stdout}"

    # DeepHierTop (--debug 上書き指定) と PipelinedHierTop (--top 上書き指定) の JSON PPA レポートを取得・比較する。
    r_deep = invoke_ppa(nsx_bin, ["--json", "--debug", "-I", str(inc_dir)], cwd=nested_dir, env=env)
    assert r_deep.returncode == 0, r_deep.stderr
    assert "W1010" in r_deep.stderr
    j_deep = json.loads(r_deep.stdout)

    r_pipe = invoke_ppa(
        nsx_bin,
        ["--json", "--top", "PipelinedHierTop", "-I", str(inc_dir)],
        cwd=nested_dir,
        env=env,
    )
    assert r_pipe.returncode == 0, r_pipe.stderr
    j_pipe = json.loads(r_pipe.stdout)

    # FF ビット数: MacChild (acc_r:8) = 8, DeepHierTop (+ pkt_r:9 + FSM:1) = 18, PipelinedHierTop (+ stg1_r:8 + stg2_r:8) = 34。
    deep_mods = {m["module"]: m for m in j_deep["modules"]}
    assert list(deep_mods.keys()) == ["MacChild", "DeepHierTop"]
    assert deep_mods["MacChild"]["ff_bits"] == 8
    assert deep_mods["MacChild"]["memory_bits"] == 16 * 8
    assert j_deep["summary"]["ff_bits"] == 18
    assert j_deep["summary"]["memory_bits"] == 16 * 8
    assert j_pipe["summary"]["ff_bits"] == 34
    assert j_pipe["summary"]["memory_bits"] == 16 * 8

    # 深い乗加算チェインの最大論理段数はレジスタ分割パイプライン版より厳密に大きいことを検証する。
    assert j_deep["summary"]["max_logic_depth"] > j_pipe["summary"]["max_logic_depth"]
    assert j_deep["summary"]["comb_cells"] > j_pipe["summary"]["comb_cells"]

    # クリティカルパスの始点と終点が平坦化 SV 名 (__m__ / u0__) ではなく NSX 論理名と正しいファイル・行番号を持つことを確認する。
    cp_deep = j_deep["critical_path"]
    sp_deep = cp_deep["startpoint"]
    ep_deep = cp_deep["endpoint"]
    assert "__" not in sp_deep["nsx_name"], f"unmapped SV separator in {sp_deep}"
    assert "__" not in ep_deep["nsx_name"], f"unmapped SV separator in {ep_deep}"
    assert ep_deep["nsx_name"].startswith("pkt_r.payload[")
    assert ep_deep["kind"] == "reg"
    assert ep_deep["file"].replace("\\", "/").endswith("src/top.nsx")
    assert ep_deep["line"] == line_number_of(top_text, "FrameReg reg pkt_r = 9'd1;")
    assert sp_deep["kind"] in ("reg", "mem", "input", "fsm_state")
    assert any(
        sp_deep["nsx_name"].startswith(pref)
        for pref in ("u0.acc_r[", "u0.hist_mem[", "pkt_r.payload[", "x_in[", "k_in[", "state")
    ), f"unexpected startpoint: {sp_deep}"


def verify_nsl_compat_and_yosys_synth_failure(
    nsx_bin: Path, work: Path, env: dict[str, str]
) -> None:
    """.nsl 自動互換モードでの PPA 解析、および外部未定義ブラックボックス HDL に対する Yosys 合成失敗（終了コード 1）を検証する。"""
    legacy_nsl = work / "legacy_mac.nsl"
    legacy_nsl.write_text(
        "declare LegacyMac {\n"
        "    input d_in[8], en;\n"
        "    output d_out[8];\n"
        "}\n"
        "module LegacyMac {\n"
        "    reg hi_r[4] = 0, lo_r[4] = 0;\n"
        "    wire do_arg[8];\n"
        "    func_self do(do_arg);\n"
        "    func do { .{hi_r, lo_r} := ({hi_r, lo_r} + do_arg) ^ 8'h5A; }\n"
        "    if (en) do(d_in);\n"
        "    d_out = {hi_r, lo_r};\n"
        "}\n",
        encoding="utf-8",
    )
    r_nsl = invoke_ppa(nsx_bin, ["--json", "-O0", str(legacy_nsl)], cwd=work, env=env)
    assert r_nsl.returncode == 0, r_nsl.stderr
    j_nsl = json.loads(r_nsl.stdout)
    assert j_nsl["top_module"] == "LegacyMac" and j_nsl["summary"]["ff_bits"] == 8

    # 外部モジュール宣言のみで定義本体がない回路では NSX コンパイルは通るが Yosys hierarchy -check が失敗し終了コード 1 となることを確認する。
    ext_fail = work / "ext_blackbox.nsx"
    ext_fail.write_text(
        "declare MissingVendorMacro {\n"
        "    input a[8];\n"
        "    output b[8];\n"
        "}\n"
        "declare WrapperTop {\n"
        "    input x[8];\n"
        "    output y[8];\n"
        "}\n"
        "module WrapperTop {\n"
        "    MissingVendorMacro u_vendor;\n"
        "    u_vendor.a = x;\n"
        "    y = u_vendor.b;\n"
        "}\n",
        encoding="utf-8",
    )
    r_yfail = invoke_ppa(nsx_bin, [str(ext_fail)], cwd=work, env=env)
    assert r_yfail.returncode == 1 and "MissingVendorMacro" in r_yfail.stderr

    # サブモジュール配列 (u_bank[1])・FSM 状態レジスタ (state (...) / fsm_state)・メモリ読出し/書込み始終点の逆対応付けを検証する。
    adv_text = (
        "declare LaneUnit {\n"
        "    input d[8];\n"
        "    output q[8];\n"
        "}\n"
        "module LaneUnit {\n"
        "    reg lane_r[8] = 8'd1;\n"
        "    lane_r := d;\n"
        "    q = lane_r;\n"
        "}\n"
        "declare ArrayAndFsmTop {\n"
        "    input in_a[8], step;\n"
        "    output res_y[8];\n"
        "}\n"
        "module ArrayAndFsmTop {\n"
        "    LaneUnit u_bank[2];\n"
        "    state_name IDLE, S_MUL, S_ADD, S_XOR;\n"
        "    first_state IDLE;\n"
        "    u_bank[0].d = in_a;\n"
        "    u_bank[1].d = u_bank[0].q;\n"
        "    state IDLE { res_y = 8'd0; if (step) goto S_MUL; }\n"
        "    state S_MUL { res_y = (u_bank[1].q * 8'd19) + 8'd7; goto S_ADD; }\n"
        "    state S_ADD { res_y = (u_bank[1].q + 8'd31) ^ 8'hA5; goto S_XOR; }\n"
        "    state S_XOR { res_y = u_bank[1].q ^ 8'h3C; goto IDLE; }\n"
        "}\n"
        "declare MemEndpointMod {\n"
        "    input addr[4], din[8], we;\n"
        "    output dout[8];\n"
        "}\n"
        "module MemEndpointMod {\n"
        "    mem lut_ram[16][8];\n"
        "    if (we) {\n"
        "        lut_ram[addr] := ((din * din) + din) ^ 8'h55;\n"
        "    }\n"
        "    dout = lut_ram[addr];\n"
        "}\n"
    )
    adv_file = work / "adv_backannot.nsx"
    adv_file.write_text(adv_text, encoding="utf-8")

    r_arr = invoke_ppa(nsx_bin, ["--top", "ArrayAndFsmTop", "--json", str(adv_file)], cwd=work, env=env)
    assert r_arr.returncode == 0, r_arr.stderr
    j_arr = json.loads(r_arr.stdout)
    # u_bank[0] (8) + u_bank[1] (8) + 4状態 FSM (2) = 18 FF bits
    assert j_arr["summary"]["ff_bits"] == 18
    sp_arr = j_arr["critical_path"]["startpoint"]
    ep_arr = j_arr["critical_path"]["endpoint"]
    assert ep_arr["kind"] == "output" and ep_arr["nsx_name"].startswith("res_y[")
    assert (
        sp_arr["nsx_name"].startswith("u_bank[1].lane_r[")
        or ("IDLE/S_MUL/S_ADD/S_XOR" in sp_arr["nsx_name"] and sp_arr["kind"] == "fsm_state")
    ), f"unexpected array/fsm startpoint: {sp_arr}"

    r_mem = invoke_ppa(nsx_bin, ["--top", "MemEndpointMod", "--json", str(adv_file)], cwd=work, env=env)
    assert r_mem.returncode == 0, r_mem.stderr
    j_mem = json.loads(r_mem.stdout)
    assert j_mem["summary"]["ff_bits"] == 0 and j_mem["summary"]["memory_bits"] == 128
    sp_mem = j_mem["critical_path"]["startpoint"]
    ep_mem = j_mem["critical_path"]["endpoint"]
    assert sp_mem["kind"] == "input" and sp_mem["nsx_name"].startswith("din[")
    assert ep_mem["kind"] == "mem" and ep_mem["nsx_name"].startswith("lut_ram[")
    assert ep_mem["line"] == line_number_of(adv_text, "mem lut_ram[16][8];")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--nsx", type=Path, required=True)
    parser.add_argument("--nsxc", type=Path, required=True)
    parser.add_argument("--firtool", type=Path, default=None)
    parser.add_argument("--without-firtool", action="store_true")
    args = parser.parse_args()

    nsx_bin = args.nsx.resolve()
    nsxc_bin = args.nsxc.resolve()
    assert nsx_bin.is_file(), f"nsx binary not found: {nsx_bin}"
    assert nsxc_bin.is_file(), f"nsxc binary not found: {nsxc_bin}"

    env = os.environ.copy()
    env["NSXC"] = str(nsxc_bin)
    if args.firtool is not None:
        env["NSX_FIRTOOL"] = str(args.firtool.resolve())

    with tempfile.TemporaryDirectory(prefix="nsx_ppa_e2e_") as tmp:
        work = Path(tmp)
        verify_cli_and_error_contracts(nsx_bin, work, env)

        yosys_exe = locate_yosys_for_test(env)
        if args.without_firtool or not yosys_exe:
            print(f"[nsx_ppa_e2e] CLI/error checks passed (live Yosys skipped: yosys={yosys_exe})")
            return 0

        verify_combinational_and_sequential_paths(nsx_bin, work, env)
        verify_hierarchical_deep_vs_pipelined_and_manifest(nsx_bin, work, env)
        verify_nsl_compat_and_yosys_synth_failure(nsx_bin, work, env)

    print("[nsx_ppa_e2e] ALL live Yosys PPA & critical-path back-annotation checks PASSED.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
