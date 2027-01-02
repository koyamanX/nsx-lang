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


def parse_human_endpoint_field(raw: str) -> dict[str, object]:
    raw = raw.strip()
    if raw == "(none)":
        return {"nsx_name": "", "kind": "none", "file": "", "line": 0}
    assert raw.endswith(")"), f"malformed human endpoint: {raw!r}"
    lp = raw.rfind(" (")
    assert lp > 0, f"missing kind suffix in human endpoint: {raw!r}"
    nsx_name = raw[:lp]
    meta = raw[lp + 2 : -1]
    if ", " in meta:
        kind, loc = meta.split(", ", 1)
        file_part, line_part = loc.rsplit(":", 1)
        return {
            "nsx_name": nsx_name,
            "kind": kind,
            "file": file_part,
            "line": int(line_part),
        }
    return {"nsx_name": nsx_name, "kind": meta, "file": "", "line": 0}


def parse_human_ppa_report(stdout: str) -> dict[str, object]:
    lines = [ln.rstrip() for ln in stdout.splitlines() if ln.strip()]
    assert lines, "empty human PPA report"
    header = lines[0]
    prefix = "NSX Early PPA Report - Top Module: "
    assert header.startswith(prefix) and header.endswith(")"), f"bad header: {header!r}"
    lp = header.find(" (", len(prefix))
    assert lp > 0, f"missing Yosys version in header: {header!r}"
    top_mod = header[len(prefix) : lp]
    yosys_ver = header[lp + 2 : -1]

    modules: list[dict[str, object]] = []
    summary: dict[str, int] | None = None
    logic_depth: int | None = None
    startpoint: dict[str, object] | None = None
    endpoint: dict[str, object] | None = None

    for ln in lines[1:]:
        stripped = ln.strip()
        if stripped.startswith("Module") or stripped.startswith("---") or stripped == "Critical Path:":
            continue
        if stripped.startswith("Max Logic Depth:"):
            val_str = stripped.removeprefix("Max Logic Depth:").removesuffix("levels").strip()
            logic_depth = int(val_str)
            continue
        if stripped.startswith("Startpoint:"):
            startpoint = parse_human_endpoint_field(stripped.removeprefix("Startpoint:"))
            continue
        if stripped.startswith("Endpoint:"):
            endpoint = parse_human_endpoint_field(stripped.removeprefix("Endpoint:"))
            continue
        cols = stripped.split()
        assert len(cols) == 6 and all(c.isdigit() for c in cols[1:]), f"unexpected table line: {ln!r}"
        row_metrics = {
            "gate_cells": int(cols[1]),
            "comb_cells": int(cols[2]),
            "ff_bits": int(cols[3]),
            "memory_bits": int(cols[4]),
            "max_logic_depth": int(cols[5]),
        }
        if cols[0] == "Total":
            summary = row_metrics
        else:
            modules.append({"module": cols[0], **row_metrics})

    assert summary is not None and logic_depth is not None
    assert startpoint is not None and endpoint is not None
    return {
        "top_module": top_mod,
        "yosys_version": yosys_ver,
        "modules": modules,
        "summary": summary,
        "critical_path": {
            "logic_depth": logic_depth,
            "startpoint": startpoint,
            "endpoint": endpoint,
        },
    }


def assert_human_report_matches_json(human_text: str, json_rep: dict[str, object]) -> None:
    parsed = parse_human_ppa_report(human_text)
    assert parsed["top_module"] == json_rep["top_module"]
    assert parsed["yosys_version"] == json_rep["yosys_version"]
    assert parsed["modules"] == json_rep["modules"]
    assert parsed["summary"] == json_rep["summary"]
    cp_txt = parsed["critical_path"]
    cp_js = json_rep["critical_path"]
    assert isinstance(cp_txt, dict) and isinstance(cp_js, dict)
    assert cp_txt["logic_depth"] == cp_js["logic_depth"]
    for side in ("startpoint", "endpoint"):
        s_txt = cp_txt[side]
        s_js = cp_js[side]
        assert isinstance(s_txt, dict) and isinstance(s_js, dict)
        assert s_txt["nsx_name"] == s_js["nsx_name"]
        assert s_txt["kind"] == s_js["kind"]
        if s_js["file"] and s_js["line"] > 0:
            assert s_txt["file"] == s_js["file"]
            assert s_txt["line"] == s_js["line"]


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

    # simulation モジュールに対する --top 指定や合成対象モジュール不在は、セットアップ失敗 (2) ではなくコンパイルエラー (1) を返すことを確認する。
    sim_mixed = work / "sim_mixed.nsx"
    sim_mixed.write_text(
        "declare SynthLeaf { input a[4]; output y[4]; }\n"
        "module SynthLeaf { y = a ^ 4'h5; }\n"
        "declare SimOnlyTb simulation {}\n"
        "module SimOnlyTb { SynthLeaf dut; dut.a = 4'd3; }\n",
        encoding="utf-8",
    )
    r_sim_top = invoke_ppa(nsx_bin, ["--top", "SimOnlyTb", str(sim_mixed)], cwd=work, env=isolated_env)
    assert r_sim_top.returncode == 1 and "E5001" in r_sim_top.stderr

    sim_only = work / "sim_only.nsx"
    sim_only.write_text(
        "declare PureTb simulation {}\n"
        "module PureTb { reg r[4] = 0; r := r + 1; }\n",
        encoding="utf-8",
    )
    r_sim_only = invoke_ppa(nsx_bin, [str(sim_only)], cwd=work, env=isolated_env)
    assert r_sim_only.returncode == 1 and "E5001" in r_sim_only.stderr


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
    r_deep_o2_tbl = invoke_ppa(nsx_bin, ["-I", str(inc_dir)], cwd=nested_dir, env=env)
    assert r_deep_o2_tbl.returncode == 0, r_deep_o2_tbl.stderr
    assert "W1010" in r_deep_o2_tbl.stderr and "early ppa hierarchical check" in r_deep_o2_tbl.stderr
    r_deep_o2_js = invoke_ppa(nsx_bin, ["--json", "-I", str(inc_dir)], cwd=nested_dir, env=env)
    assert r_deep_o2_js.returncode == 0, r_deep_o2_js.stderr
    assert_human_report_matches_json(r_deep_o2_tbl.stdout, json.loads(r_deep_o2_js.stdout))

    # DeepHierTop (--debug 上書き指定) のテキスト表と JSON、および PipelinedHierTop (--top 上書き指定) の JSON PPA レポートを取得・比較する。
    r_deep_tbl = invoke_ppa(nsx_bin, ["--debug", "-I", str(inc_dir)], cwd=nested_dir, env=env)
    assert r_deep_tbl.returncode == 0, r_deep_tbl.stderr
    assert "W1010" in r_deep_tbl.stderr

    r_deep = invoke_ppa(nsx_bin, ["--json", "--debug", "-I", str(inc_dir)], cwd=nested_dir, env=env)
    assert r_deep.returncode == 0, r_deep.stderr
    assert "W1010" in r_deep.stderr
    j_deep = json.loads(r_deep.stdout)
    assert_human_report_matches_json(r_deep_tbl.stdout, j_deep)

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


def verify_deep_hierarchy_dual_mem_and_specializations(
    nsx_bin: Path, work: Path, env: dict[str, str]
) -> None:
    """18 段超の非再帰階層、2 読出しポートメモリの第 2 ポート非ゼロビット、パラメータ特殊化子モジュール、および simulation 混在時の動作を検証する。"""
    # 1. 18 段の非再帰階層チェイン (Top -> M1 -> ... -> M18) で深さ 16 を超えるインスタンス経路が欠落しないことを確認する。
    chain_lines = [
        "declare ChainM18 { input step; output q[8]; }",
        "module ChainM18 {",
        "    reg leaf_r[8] = 8'd1;",
        "    if (step) leaf_r := (leaf_r * 8'd13) + 8'd7;",
        "    q = leaf_r;",
        "}",
    ]
    for lvl in range(17, 0, -1):
        nxt = lvl + 1
        chain_lines.extend([
            f"declare ChainM{lvl} {{ input step; output q[8]; }}",
            f"module ChainM{lvl} {{",
            f"    ChainM{nxt} u{nxt};",
            f"    u{nxt}.step = step;",
            f"    q = u{nxt}.q;",
            "}",
        ])
    chain_lines.extend([
        "declare DeepChainTop { input step; output q[8]; }",
        "module DeepChainTop {",
        "    ChainM1 u1;",
        "    u1.step = step;",
        "    q = u1.q;",
        "}",
    ])
    chain_file = work / "deep_chain_18.nsx"
    chain_file.write_text("\n".join(chain_lines) + "\n", encoding="utf-8")

    r_chain_js = invoke_ppa(nsx_bin, ["--json", str(chain_file)], cwd=work, env=env)
    assert r_chain_js.returncode == 0, r_chain_js.stderr
    j_chain = json.loads(r_chain_js.stdout)
    r_chain_tbl = invoke_ppa(nsx_bin, [str(chain_file)], cwd=work, env=env)
    assert r_chain_tbl.returncode == 0, r_chain_tbl.stderr
    assert_human_report_matches_json(r_chain_tbl.stdout, j_chain)

    expected_18_prefix = ".".join(f"u{i}" for i in range(1, 19)) + ".leaf_r["
    assert j_chain["summary"]["ff_bits"] == 8
    assert j_chain["critical_path"]["startpoint"]["nsx_name"].startswith(expected_18_prefix)
    assert j_chain["critical_path"]["endpoint"]["nsx_name"].startswith(expected_18_prefix)

    # 2. 2 読出しポートを持つ 8-bit メモリの第 2 読出しポート非ゼロビット (bit 5) が bank[0] に潰れず bank[5] に逆対応付けされることを確認する。
    dual_mem_src = (
        "declare DualReadMemA {\n"
        "    input raddr0[4], raddr1[4], waddr[4], wdata[8], we;\n"
        "    output out0[8], out1[8], deep_y;\n"
        "}\n"
        "module DualReadMemA {\n"
        "    mem bank[16][8];\n"
        "    wire p0[8], p1[8];\n"
        "    if (we) bank[waddr] := wdata;\n"
        "    p0 = bank[raddr0];\n"
        "    p1 = bank[raddr1];\n"
        "    out0 = ~p0;\n"
        "    out1 = ~p1;\n"
        "    deep_y = (((((((~p0[5]) & p0[1]) ^ p0[2]) & p0[3]) | p0[4]) ^ p0[6]) & p0[7]) ^ p0[0];\n"
        "}\n"
        "declare DualReadMemB {\n"
        "    input raddr0[4], raddr1[4], waddr[4], wdata[8], we;\n"
        "    output out0[8], out1[8], deep_y;\n"
        "}\n"
        "module DualReadMemB {\n"
        "    mem bank[16][8];\n"
        "    wire p0[8], p1[8];\n"
        "    if (we) bank[waddr] := wdata;\n"
        "    p0 = bank[raddr0];\n"
        "    p1 = bank[raddr1];\n"
        "    out0 = ~p0;\n"
        "    out1 = ~p1;\n"
        "    deep_y = (((((((~p1[5]) & p1[1]) ^ p1[2]) & p1[3]) | p1[4]) ^ p1[6]) & p1[7]) ^ p1[0];\n"
        "}\n"
    )
    dual_mem_file = work / "dual_read_mem.nsx"
    dual_mem_file.write_text(dual_mem_src, encoding="utf-8")
    for dual_top in ("DualReadMemA", "DualReadMemB"):
        r_dm = invoke_ppa(nsx_bin, ["--top", dual_top, "--json", str(dual_mem_file)], cwd=work, env=env)
        assert r_dm.returncode == 0, r_dm.stderr
        j_dm = json.loads(r_dm.stdout)
        assert j_dm["summary"]["memory_bits"] == 128
        sp_dm = j_dm["critical_path"]["startpoint"]
        assert sp_dm["kind"] == "mem", f"{dual_top}: {sp_dm}"
        assert sp_dm["nsx_name"] == "bank[5]" and sp_dm["bit"] == 5, f"{dual_top}: {sp_dm}"

    # 3. パラメータ上書きのみ (幅 32、既定 8 未使用) の子モジュール・既定値なし必須パラメータ子モジュール・複数特殊化を個別に採寸できることを確認する。
    param_spec_src = (
        "declare ParamPipe {\n"
        "    param_int W = 8;\n"
        "    input d[W], en;\n"
        "    output q[W];\n"
        "}\n"
        "module ParamPipe {\n"
        "    reg stage_r[W] = 0;\n"
        "    mem lut_m[8][W];\n"
        "    if (en) {\n"
        "        stage_r := stage_r + d;\n"
        "        lut_m[d[2:0]] := stage_r;\n"
        "    }\n"
        "    q = stage_r ^ lut_m[d[2:0]];\n"
        "}\n"
        "declare ReqPipe {\n"
        "    param_int RW;\n"
        "    input a[RW], en;\n"
        "    output b[RW];\n"
        "}\n"
        "module ReqPipe {\n"
        "    reg req_r[RW] = 0;\n"
        "    if (en) req_r := (req_r + a) ^ 1;\n"
        "    b = req_r;\n"
        "}\n"
        "declare SpecOnlyTop {\n"
        "    input x[32], y[16], en;\n"
        "    output z[32];\n"
        "}\n"
        "module SpecOnlyTop {\n"
        "    ParamPipe u_only32(W = 32);\n"
        "    ReqPipe u_req16(RW = 16);\n"
        "    u_only32.d = x;\n"
        "    u_only32.en = en;\n"
        "    u_req16.a = y;\n"
        "    u_req16.en = en;\n"
        "    z = u_only32.q ^ {16'd0, u_req16.b};\n"
        "}\n"
        "declare MultiSpecTop {\n"
        "    input a16[16], a32[32], en;\n"
        "    output z32[32];\n"
        "}\n"
        "module MultiSpecTop {\n"
        "    ParamPipe u16(W = 16);\n"
        "    ParamPipe u32(W = 32);\n"
        "    u16.d = a16;\n"
        "    u16.en = en;\n"
        "    u32.d = a32;\n"
        "    u32.en = en;\n"
        "    z32 = u32.q + {16'd0, u16.q};\n"
        "}\n"
    )
    param_spec_file = work / "param_specializations.nsx"
    param_spec_file.write_text(param_spec_src, encoding="utf-8")

    r_spec_js = invoke_ppa(nsx_bin, ["--top", "SpecOnlyTop", "--json", str(param_spec_file)], cwd=work, env=env)
    assert r_spec_js.returncode == 0, r_spec_js.stderr
    j_spec = json.loads(r_spec_js.stdout)
    r_spec_tbl = invoke_ppa(nsx_bin, ["--top", "SpecOnlyTop", str(param_spec_file)], cwd=work, env=env)
    assert r_spec_tbl.returncode == 0, r_spec_tbl.stderr
    assert_human_report_matches_json(r_spec_tbl.stdout, j_spec)

    spec_mods = {m["module"]: m for m in j_spec["modules"]}
    assert list(spec_mods.keys()) == ["ParamPipe_W32", "ReqPipe_RW16", "SpecOnlyTop"]
    assert spec_mods["ParamPipe_W32"]["ff_bits"] == 32
    assert spec_mods["ParamPipe_W32"]["memory_bits"] == 8 * 32
    assert spec_mods["ParamPipe_W32"]["comb_cells"] > 30
    assert spec_mods["ReqPipe_RW16"]["ff_bits"] == 16
    assert spec_mods["ReqPipe_RW16"]["memory_bits"] == 0
    assert j_spec["summary"]["ff_bits"] == 48
    assert j_spec["summary"]["memory_bits"] == 256

    r_multi = invoke_ppa(nsx_bin, ["--top", "MultiSpecTop", "--json", str(param_spec_file)], cwd=work, env=env)
    assert r_multi.returncode == 0, r_multi.stderr
    j_multi = json.loads(r_multi.stdout)
    multi_mods = {m["module"]: m for m in j_multi["modules"]}
    assert list(multi_mods.keys()) == ["ParamPipe_W16", "ParamPipe_W32", "MultiSpecTop"]
    assert multi_mods["ParamPipe_W16"]["ff_bits"] == 16 and multi_mods["ParamPipe_W16"]["memory_bits"] == 128
    assert multi_mods["ParamPipe_W32"]["ff_bits"] == 32 and multi_mods["ParamPipe_W32"]["memory_bits"] == 256
    assert multi_mods["ParamPipe_W32"]["comb_cells"] > multi_mods["ParamPipe_W16"]["comb_cells"]

    # --top ParamPipe (Child declared before Parent instantiating W=16 and W=32) must only report default ParamPipe (W=8)
    r_child_top = invoke_ppa(nsx_bin, ["--top", "ParamPipe", "--json", str(param_spec_file)], cwd=work, env=env)
    assert r_child_top.returncode == 0, r_child_top.stderr
    j_child_top = json.loads(r_child_top.stdout)
    assert [m["module"] for m in j_child_top["modules"]] == ["ParamPipe"], j_child_top["modules"]
    assert j_child_top["modules"][0]["ff_bits"] == 8
    assert j_child_top["modules"][0]["memory_bits"] == 64
    r_child_tbl = invoke_ppa(nsx_bin, ["--top", "ParamPipe", str(param_spec_file)], cwd=work, env=env)
    assert r_child_tbl.returncode == 0, r_child_tbl.stderr
    assert_human_report_matches_json(r_child_tbl.stdout, j_child_top)

    # 4. ライブ Yosys 環境でも simulation モジュール指定は 1、存在しない --firtool は 2、末尾 simulation 併記で --top 省略時は RTL 側が自動選択され 0 となることを確認する。
    rtl_and_tb = work / "rtl_and_tb.nsx"
    rtl_and_tb.write_text(
        "declare RtlUnit { input a[8]; output y[8]; }\n"
        "module RtlUnit { reg r[8] = 0; r := r + a; y = r; }\n"
        "declare TrailingTb simulation {}\n"
        "module TrailingTb { RtlUnit dut; dut.a = 8'd1; }\n",
        encoding="utf-8",
    )
    r_auto_rtl = invoke_ppa(nsx_bin, ["--json", str(rtl_and_tb)], cwd=work, env=env)
    assert r_auto_rtl.returncode == 0, r_auto_rtl.stderr
    assert json.loads(r_auto_rtl.stdout)["top_module"] == "RtlUnit"

    r_sim_live = invoke_ppa(nsx_bin, ["--top", "TrailingTb", str(rtl_and_tb)], cwd=work, env=env)
    assert r_sim_live.returncode == 1 and "E5001" in r_sim_live.stderr

    r_bad_ft = invoke_ppa(
        nsx_bin,
        ["--firtool", str(work / "missing_firtool_bin"), str(rtl_and_tb)],
        cwd=work,
        env=env,
    )
    assert r_bad_ft.returncode == 2

    # 5. 多分岐動的スライス MUX（バイト抽出 4 分岐・ALU 8 分岐）が -O2 で 2 次元 packed array を生成せず Yosys 0.33 等でも正常合成されることを確認する。
    mux_file = work / "multiway_dynamic_mux.nsx"
    mux_file.write_text(
        "declare MultiwayDynamicMux {\n"
        "    input off[2], fn[3], word[32], rhs[32];\n"
        "    output lane[8], res[32];\n"
        "}\n"
        "module MultiwayDynamicMux {\n"
        "    wire b[8];\n"
        "    b = if (off == 2'd0) word[7:0]\n"
        "        else if (off == 2'd1) word[15:8]\n"
        "        else if (off == 2'd2) word[23:16]\n"
        "        else word[31:24];\n"
        "    lane = b;\n"
        "    res = if (fn == 3'd0) (word + rhs)\n"
        "          else if (fn == 3'd1) (word - rhs)\n"
        "          else if (fn == 3'd2) (word ^ rhs)\n"
        "          else if (fn == 3'd3) (word | rhs)\n"
        "          else if (fn == 3'd4) (word & rhs)\n"
        "          else if (fn == 3'd5) {24'd0, b}\n"
        "          else if (fn == 3'd6) {b, word[23:0]}\n"
        "          else ~word;\n"
        "}\n",
        encoding="utf-8",
    )
    r_mux = invoke_ppa(nsx_bin, ["--json", "-O2", str(mux_file)], cwd=work, env=env)
    assert r_mux.returncode == 0, r_mux.stderr
    j_mux = json.loads(r_mux.stdout)
    assert j_mux["top_module"] == "MultiwayDynamicMux"
    assert j_mux["summary"]["comb_cells"] > 50 and j_mux["summary"]["max_logic_depth"] > 5


def verify_keep_dsp_mode(nsx_bin: Path, work: Path, env: dict[str, str]) -> None:
    """`nsx ppa --keep-dsp` で乗算器 ($mul) が 1 段 DSP ブラックボックスとして保持され、DSP Cells 列・dsp_cells・クリティカルパス逆対応付けが機能することを検証する。"""
    dsp_src = (
        "declare DspLane {\n"
        "    input a[16], b[16], c[32];\n"
        "    output mac_y[32];\n"
        "}\n"
        "module DspLane {\n"
        "    reg acc_r[32] = 32'd0;\n"
        "    acc_r := (32'(a) * 32'(b)) + c;\n"
        "    mac_y = acc_r;\n"
        "}\n"
        "declare DspTop {\n"
        "    input x0[16], y0[16], x1[16], y1[16];\n"
        "    output z[32];\n"
        "}\n"
        "module DspTop {\n"
        "    DspLane u0, u1;\n"
        "    u0.a = x0;\n"
        "    u0.b = y0;\n"
        "    u0.c = 32'd1;\n"
        "    u1.a = x1;\n"
        "    u1.b = y1;\n"
        "    u1.c = u0.mac_y;\n"
        "    z = u1.mac_y;\n"
        "}\n"
    )
    dsp_file = work / "dsp_mac.nsx"
    dsp_file.write_text(dsp_src, encoding="utf-8")

    r_blast = invoke_ppa(nsx_bin, ["--top", "DspTop", "--json", str(dsp_file)], cwd=work, env=env)
    assert r_blast.returncode == 0, r_blast.stderr
    j_blast = json.loads(r_blast.stdout)
    assert "keep_dsp" not in j_blast
    assert "dsp_cells" not in j_blast["summary"]

    r_dsp_js = invoke_ppa(
        nsx_bin, ["--top", "DspTop", "--keep-dsp", "--json", str(dsp_file)], cwd=work, env=env
    )
    assert r_dsp_js.returncode == 0, r_dsp_js.stderr
    j_dsp = json.loads(r_dsp_js.stdout)
    assert j_dsp["keep_dsp"] is True
    assert j_dsp["summary"]["dsp_cells"] == 2, j_dsp["summary"]
    dsp_mods = {m["module"]: m for m in j_dsp["modules"]}
    assert dsp_mods["DspLane"]["dsp_cells"] == 1
    assert dsp_mods["DspTop"]["dsp_cells"] == 2
    assert j_dsp["summary"]["gate_cells"] < j_blast["summary"]["gate_cells"]
    assert j_dsp["summary"]["max_logic_depth"] < j_blast["summary"]["max_logic_depth"]

    cp_dsp = j_dsp["critical_path"]
    assert cp_dsp["logic_depth"] == j_dsp["summary"]["max_logic_depth"]
    assert cp_dsp["startpoint"]["kind"] in ("input", "reg"), cp_dsp
    assert cp_dsp["endpoint"]["kind"] == "reg", cp_dsp
    assert cp_dsp["endpoint"]["nsx_name"].startswith(("u0.acc_r[", "u1.acc_r[")), cp_dsp

    r_dsp_tbl = invoke_ppa(
        nsx_bin, ["--top", "DspTop", "--keep-dsp", str(dsp_file)], cwd=work, env=env
    )
    assert r_dsp_tbl.returncode == 0, r_dsp_tbl.stderr
    assert "DSP Cells" in r_dsp_tbl.stdout
    total_lines = [
        ln.strip().split()
        for ln in r_dsp_tbl.stdout.splitlines()
        if ln.strip().startswith("Total ")
    ]
    assert len(total_lines) == 1 and len(total_lines[0]) == 7, total_lines
    assert int(total_lines[0][3]) == 2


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
        verify_deep_hierarchy_dual_mem_and_specializations(nsx_bin, work, env)
        verify_keep_dsp_mode(nsx_bin, work, env)

    print("[nsx_ppa_e2e] ALL live Yosys PPA & critical-path back-annotation checks PASSED.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
