#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""`nsx mcp`（AI エージェント直結 MCP サーバ：全仕様即時検索＋検査/Verify/Test/Diagram/PPA 自律設計ループ）の E2E テスト (#178)。"""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import threading
from typing import Callable, TypeVar
import xml.etree.ElementTree as ET

_T = TypeVar("_T")


class PersistentMcpClient:
    """単一の常駐 `nsx mcp` プロセスと改行区切りおよび Content-Length 両方式で対話するテストクライアント。"""

    def __init__(self, nsx_bin: Path, cwd: Path, env: dict[str, str]) -> None:
        self._proc = subprocess.Popen(
            [str(nsx_bin), "mcp"],
            cwd=cwd,
            env=env,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )
        self._next_id = 100

    def _run_io_with_deadline(
        self, op: Callable[[], _T], timeout_sec: float = 15.0
    ) -> _T:
        box: list[_T] = []
        err_box: list[BaseException] = []

        def _worker() -> None:
            try:
                box.append(op())
            except BaseException as exc:  # noqa: BLE001
                err_box.append(exc)

        th = threading.Thread(target=_worker, daemon=True)
        th.start()
        th.join(timeout=timeout_sec)
        if th.is_alive():
            self.force_close()
            raise TimeoutError(f"MCP stdio operation timed out after {timeout_sec}s")
        if err_box:
            raise err_box[0]
        return box[0]

    def send_line_raw(self, raw_line: str) -> dict[str, object]:
        assert self._proc.stdin is not None and self._proc.stdout is not None
        stdout = self._proc.stdout
        self._proc.stdin.write((raw_line + "\n").encode("utf-8"))
        self._proc.stdin.flush()
        reply = self._run_io_with_deadline(stdout.readline)
        assert reply, "MCP サーバから応答行が返りませんでした"
        return json.loads(reply.decode("utf-8"))

    def notify_line(self, method: str, params: dict[str, object] | None = None) -> None:
        assert self._proc.stdin is not None
        msg: dict[str, object] = {"jsonrpc": "2.0", "method": method}
        if params is not None:
            msg["params"] = params
        self._proc.stdin.write((json.dumps(msg) + "\n").encode("utf-8"))
        self._proc.stdin.flush()

    def request_line(self, method: str, params: dict[str, object] | None = None) -> dict[str, object]:
        req_id = self._next_id
        self._next_id += 1
        msg: dict[str, object] = {"jsonrpc": "2.0", "id": req_id, "method": method}
        if params is not None:
            msg["params"] = params
        resp = self.send_line_raw(json.dumps(msg))
        assert resp.get("jsonrpc") == "2.0" and resp.get("id") == req_id, f"ID mismatch: {resp}"
        return resp

    def call_tool(self, name: str, arguments: dict[str, object]) -> dict[str, object]:
        resp = self.request_line("tools/call", {"name": name, "arguments": arguments})
        assert "result" in resp, f"expected tool result for {name}, got: {resp}"
        res = resp["result"]
        assert isinstance(res, dict)
        content = res.get("content")
        assert isinstance(content, list) and len(content) == 1
        assert content[0]["type"] == "text"
        parsed_text = json.loads(content[0]["text"])
        assert parsed_text == res["structuredContent"]
        return res

    def request_content_length(
        self, method: str, params: dict[str, object] | None = None
    ) -> dict[str, object]:
        assert self._proc.stdin is not None and self._proc.stdout is not None
        req_id = self._next_id
        self._next_id += 1
        msg: dict[str, object] = {"jsonrpc": "2.0", "id": req_id, "method": method}
        if params is not None:
            msg["params"] = params
        body = json.dumps(msg).encode("utf-8")
        frame = f"Content-Length: {len(body)}\r\nContent-Type: application/vscode-jsonrpc; charset=utf-8\r\n\r\n".encode(
            "ascii"
        ) + body
        self._proc.stdin.write(frame)
        self._proc.stdin.flush()

        stdout = self._proc.stdout

        def _read_framed_body() -> bytes:
            content_len = -1
            while True:
                hdr = stdout.readline()
                assert hdr, "Content-Length 応答ヘッダ読み取り中に EOF になりました"
                stripped = hdr.decode("ascii").strip()
                if not stripped:
                    break
                if stripped.lower().startswith("content-length:"):
                    content_len = int(stripped.split(":", 1)[1].strip())
            assert content_len > 0, f"不正な Content-Length: {content_len}"
            data = stdout.read(content_len)
            assert len(data) == content_len
            return data

        payload = self._run_io_with_deadline(_read_framed_body)
        resp = json.loads(payload.decode("utf-8"))
        assert resp.get("id") == req_id
        return resp

    def close_and_verify_clean_exit(self) -> None:
        assert self._proc.stdin is not None and self._proc.stdout is not None
        stdout = self._proc.stdout
        stderr = self._proc.stderr
        if not self._proc.stdin.closed:
            self._proc.stdin.close()

        def _drain_and_wait() -> tuple[bytes, int, str]:
            rem = stdout.read()
            code = self._proc.wait(timeout=15)
            err_s = (
                stderr.read().decode("utf-8", errors="replace")
                if stderr is not None
                else ""
            )
            return rem, code, err_s

        trailing, rc, stderr_txt = self._run_io_with_deadline(_drain_and_wait)
        assert trailing == b"", f"EOF 後に余分な標準出力が検出されました: {trailing!r}"
        assert rc == 0, f"nsx mcp exited with {rc}: {stderr_txt}"

    def force_close(self) -> None:
        if self._proc.stdin is not None and not self._proc.stdin.closed:
            self._proc.stdin.close()
        if self._proc.poll() is None:
            self._proc.terminate()
            try:
                self._proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                self._proc.kill()
                self._proc.wait(timeout=5)
        if self._proc.stdout is not None and not self._proc.stdout.closed:
            self._proc.stdout.close()
        if self._proc.stderr is not None and not self._proc.stderr.closed:
            self._proc.stderr.close()


def verify_lifecycle_and_tool_schemas(client: PersistentMcpClient) -> None:
    """1. initialize -> notifications/initialized -> ping -> tools/list で全 7 ツールとスキーマを検証する。"""
    init_res = client.request_line(
        "initialize",
        {
            "protocolVersion": "2025-03-26",
            "capabilities": {},
            "clientInfo": {"name": "nsx-e2e-agent", "version": "1.0.0"},
        },
    )["result"]
    assert init_res["protocolVersion"] == "2025-03-26"
    assert init_res["serverInfo"]["name"] == "nsx-mcp"
    assert init_res["serverInfo"]["version"] != ""
    assert "tools" in init_res["capabilities"]

    client.notify_line("notifications/initialized")
    assert client.request_line("ping")["result"] == {}

    tools = client.request_line("tools/list")["result"]["tools"]
    assert len(tools) == 7
    by_name = {t["name"]: t for t in tools}
    expected_tools = {
        "nsx_spec_lookup",
        "nsx_check",
        "nsx_lint",
        "nsx_verify",
        "nsx_test",
        "nsx_diagram",
        "nsx_ppa",
    }
    assert set(by_name.keys()) == expected_tools
    for name, schema_entry in by_name.items():
        in_schema = schema_entry["inputSchema"]
        assert in_schema["type"] == "object", name
        assert isinstance(in_schema["properties"], dict) and in_schema["properties"], name


def verify_spec_lookup_catalog(client: PersistentMcpClient) -> None:
    """2. nsx_spec_lookup による全仕様項目の ID 検索・カテゴリ別集計・日本語/構文キーワード検索を検証する。"""
    repo_root = Path(__file__).resolve().parents[2]
    expected_counts = {"NSX": 0, "EBNF": 0, "CLI": 0}
    for doc in ("nsx-language-specification.md", "COMPATIBILITY_GUIDE.md", "cli.md"):
        txt = (repo_root / "specs" / doc).read_text(encoding="utf-8")
        for prefix in re.findall(r'<a id="(nsx|ebnf|cli)-[^"]+"></a>', txt):
            expected_counts[prefix.upper()] += 1
    expected_total = sum(expected_counts.values())

    total_sum = 0
    for cat, exp_count in expected_counts.items():
        res = client.call_tool("nsx_spec_lookup", {"category": cat, "limit": 5})
        assert res["isError"] is False
        sc = res["structuredContent"]
        assert sc["catalog_total"] == expected_total
        assert sc["total_matches"] == exp_count, f"{cat}: {sc['total_matches']} != {exp_count}"
        assert sc["returned_count"] == 5
        total_sum += sc["total_matches"]
    assert total_sum == expected_total

    for exact_id, expect_cat, expect_substr in (
        ("NSX-5.3-017", "NSX", "E4031"),
        ("NSX-8.4-001", "NSX", "match"),
        ("EBNF-006", "EBNF", "func_in"),
        ("CLI-1.9-001", "CLI", "nsx mcp"),
        ("CLI-2.0-014", "CLI", "--emit-nsl"),
    ):
        exact = client.call_tool("nsx_spec_lookup", {"id": exact_id})["structuredContent"]
        assert exact["total_matches"] == 1
        item = exact["items"][0]
        assert item["id"] == exact_id and item["category"] == expect_cat
        assert expect_substr in item["text"], f"{exact_id}: missing {expect_substr!r} in {item['text']}"

    for kw in ("func_in", "alt", "クロック"):
        kw_sc = client.call_tool("nsx_spec_lookup", {"query": kw, "limit": 10})["structuredContent"]
        assert kw_sc["total_matches"] >= 3, f"expected matches for keyword {kw!r}"
        assert any(
            kw.lower() in (it["text"] + " " + it["section"]).lower() for it in kw_sc["items"]
        )

    for en_query, expected_ids in (
        ("signed multiply", {"NSX-2.2-025", "NSX-2.3-002"}),
        ("sign-extend", {"NSX-2.3-003"}),
        ("k-induction", {"CLI-1.4-001", "CLI-1.4-003"}),
        ("out-of-bounds", {"NSX-2.4-023", "NSX-1.4-022"}),
    ):
        en_sc = client.call_tool(
            "nsx_spec_lookup", {"query": en_query, "limit": 10}
        )["structuredContent"]
        assert en_sc["total_matches"] >= 1, f"expected English matches for {en_query!r}"
        got_ids = {it["id"] for it in en_sc["items"]}
        assert got_ids & expected_ids, (
            f"expected one of {expected_ids} in top results for {en_query!r}, got {got_ids}"
        )
        for it in en_sc["items"]:
            assert {"id", "category", "document", "section", "text"} <= set(it.keys())
            assert "searchKeywords" not in it and "search_keywords" not in it

    # Word-boundary matching prevents short HDL abbreviations (`ff`) from
    # matching unrelated substrings (`difference` in subtraction rules).
    ff_sc = client.call_tool("nsx_spec_lookup", {"query": "ff", "limit": 50})[
        "structuredContent"
    ]
    assert ff_sc["total_matches"] >= 1
    ff_ids = {it["id"] for it in ff_sc["items"]}
    assert "NSX-2.3-004" not in ff_ids and "NSX-2.3-005" not in ff_ids, ff_ids


def verify_agent_check_and_lint_phase(client: PersistentMcpClient) -> None:
    """3. バグ入りコード検査 -> spec_id 逆引き -> Lint Fix-it (W5001/W5003) 検出を検証する。"""
    buggy_src = (
        "declare Arbiter {\n"
        "    input req_a, req_b;\n"
        "    input val_a[8], val_b[8];\n"
        "    output grant_out[8];\n"
        "}\n"
        "module Arbiter {\n"
        "    reg hold_r[8] = 8'd0;\n"
        "    hold_r := val_a\n"
        "    grant_out = unknown_bus;\n"
        "}\n"
    )
    chk_bad = client.call_tool("nsx_check", {"source": buggy_src})["structuredContent"]
    assert chk_bad["passed"] is False and chk_bad["error_count"] >= 1
    diags = chk_bad["diagnostics"]
    assert any(len(d["fixits"]) >= 1 for d in diags), f"expected parser Fix-it in {diags}"
    spec_diag = next((d for d in diags if d["spec_id"]), None)
    assert spec_diag is not None, f"expected spec_id in diagnostics: {diags}"

    looked_up = client.call_tool("nsx_spec_lookup", {"id": spec_diag["spec_id"]})["structuredContent"]
    assert looked_up["total_matches"] == 1
    assert looked_up["items"][0]["id"] == spec_diag["spec_id"]

    lint_buggy_src = (
        "declare Arbiter {\n"
        "    input req_a, req_b;\n"
        "    input val_a[8], val_b[8];\n"
        "    output grant_out[8];\n"
        "}\n"
        "module Arbiter {\n"
        "    wire wide_sum[16];\n"
        "    wire unused_tap[4];\n"
        "    reg hold_r[8] = 8'd0;\n"
        "    wide_sum = {8'd0, val_a} + {8'd0, val_b};\n"
        "    any {\n"
        "        req_a : hold_r := wide_sum;\n"
        "        req_b : hold_r := val_b;\n"
        "    }\n"
        "    grant_out = hold_r;\n"
        "}\n"
    )
    lint_res = client.call_tool(
        "nsx_lint", {"source": lint_buggy_src, "deny_warnings": True}
    )["structuredContent"]
    assert lint_res["passed"] is False and lint_res["warning_count"] >= 2
    by_code = {d["code"]: d for d in lint_res["diagnostics"]}
    assert "W5001" in by_code and "W5003" in by_code
    assert by_code["W5003"]["spec_id"] == "NSX-2.4-015"
    assert any("8'(" in fx["replacement"] for fx in by_code["W5003"]["fixits"])


def verify_agent_smt_conflict_and_prove_phase(client: PersistentMcpClient) -> str:
    """4. Lint 通過後の SMT 同時書込競合 (V6001) 反例検出 -> alt 修正 -> k-帰納法証明を検証する。"""
    conflict_src = (
        "declare Arbiter {\n"
        "    input req_a, req_b;\n"
        "    input val_a[8], val_b[8];\n"
        "    output grant_out[8];\n"
        "}\n"
        "module Arbiter {\n"
        "    wire wide_sum[16];\n"
        "    reg hold_r[8] = 8'd0;\n"
        "    wide_sum = {8'd0, val_a} + {8'd0, val_b};\n"
        "    any {\n"
        "        req_a : hold_r := 8'(wide_sum);\n"
        "        req_b : hold_r := val_b;\n"
        "    }\n"
        "    grant_out = hold_r;\n"
        "}\n"
    )
    lint_clean = client.call_tool(
        "nsx_lint", {"source": conflict_src, "deny_warnings": True}
    )["structuredContent"]
    assert lint_clean["passed"] is True and lint_clean["warning_count"] == 0

    ver_fail = client.call_tool(
        "nsx_verify", {"source": conflict_src, "bound": 10, "include_wave": True}
    )["structuredContent"]
    assert ver_fail["passed"] is False and ver_fail["overall_status"] == "VIOLATED"
    cex = ver_fail["counterexample"]
    assert cex["code"] == "V6001" and cex["spec_id"] == "NSX-3.2-018"
    assert "req_a" in cex["signals"] and "req_b" in cex["signals"]
    assert "wave" in ver_fail and ver_fail["wave"]["schema_version"] == "1.0"

    alt_spec = client.call_tool("nsx_spec_lookup", {"id": "NSX-3.2-018"})["structuredContent"]
    assert alt_spec["total_matches"] == 1
    fixed_rtl = conflict_src.replace("    any {\n", "    alt {\n")
    ver_proved = client.call_tool(
        "nsx_verify", {"source": fixed_rtl, "bound": 12, "prove": True}
    )["structuredContent"]
    assert ver_proved["passed"] is True and ver_proved["overall_status"] == "PROVED"
    return fixed_rtl


def verify_agent_test_phase(client: PersistentMcpClient, verified_rtl: str) -> None:
    """5. 検証済み RTL に対する nsx_test（4状態Sim＋_display＋カバレッジ＋波形 JSON）を検証する。"""
    tb_src = (
        "declare Arbiter {\n"
        "    input req_a, req_b;\n"
        "    input val_a[8], val_b[8];\n"
        "    output grant_out[8];\n"
        "}\n"
        "declare ArbiterTb simulation {}\n"
        "module ArbiterTb {\n"
        "    Arbiter dut;\n"
        "    reg step[4] = 4'd0;\n"
        "    step := step + 4'd1;\n"
        "    dut.val_a = 8'd10;\n"
        "    dut.val_b = 8'd25;\n"
        "    dut.req_a = (step == 4'd1) | (step == 4'd2);\n"
        "    dut.req_b = (step == 4'd2) | (step == 4'd3);\n"
        "    if (step == 4'd2 && dut.grant_out != 8'd35) _stop();\n"
        "    if (step == 4'd3 && dut.grant_out != 8'd35) _stop();\n"
        "    if (step == 4'd4) {\n"
        "        if (dut.grant_out != 8'd25) _stop();\n"
        '        _display("ARBITER_PASS out=%d", dut.grant_out);\n'
        "        _finish();\n"
        "    }\n"
        "}\n"
    )
    test_sc = client.call_tool(
        "nsx_test",
        {
            "files": [
                {"path": "arbiter.nsx", "content": verified_rtl},
                {"path": "tb_arbiter.nsx", "content": tb_src},
            ],
            "max_cycles": 30,
            "include_wave": True,
            "include_coverage": True,
        },
    )["structuredContent"]
    assert test_sc["passed"] is True
    assert test_sc["total_tests"] == 1 and test_sc["passed_tests"] == 1 and test_sc["failed_tests"] == 0
    assert "ARBITER_PASS out=" in test_sc["stdout"] and "25" in test_sc["stdout"]
    assert test_sc["tests"][0]["assertion_failure_count"] == 0
    assert "wave" in test_sc["tests"][0]
    assert test_sc["coverage"]["summary"]["guards"]["covered"] > 0


def _resolve_env_executable(env: dict[str, str], env_key: str, exe_name: str) -> str | None:
    override = env.get(env_key, "").strip()
    if override and Path(override).is_file():
        return override
    return shutil.which(exe_name, path=env.get("PATH"))


def verify_agent_diagram_and_ppa_phase(
    client: PersistentMcpClient,
    verified_rtl: str,
    env: dict[str, str],
    work_dir: Path,
    skip_live_ppa: bool = False,
) -> None:
    """6 & 7. nsx_diagram（block/fsm/flow × json/mermaid/svg）および nsx_ppa 面積・論理段数を検証する。"""
    rich_src = (
        "declare Leaf { input x[8]; output y[8]; }\n"
        "module Leaf { y = x ^ 8'h5A; }\n"
        "declare CtrlTop { input din[8], go; output dout[8]; func_in kick(din); }\n"
        "module CtrlTop {\n"
        "    Leaf u_leaf;\n"
        "    reg acc[8] = 8'd0;\n"
        "    proc_name run_pipe(acc);\n"
        "    state_name S_IDLE, S_WORK;\n"
        "    first_state S_IDLE;\n"
        "    u_leaf.x = din;\n"
        "    func kick { run_pipe(u_leaf.y); }\n"
        "    proc run_pipe { seq { acc := acc + 8'd1; finish(); } }\n"
        "    state S_IDLE { dout = acc; if (go) goto S_WORK; }\n"
        "    state S_WORK { dout = u_leaf.y + acc; goto S_IDLE; }\n"
        "}\n"
    )
    for kind, fmt in (("block", "json"), ("fsm", "mermaid"), ("flow", "svg")):
        diag_res = client.call_tool(
            "nsx_diagram",
            {"source": rich_src, "top": "CtrlTop", "kind": kind, "format": fmt},
        )
        assert diag_res["isError"] is False
        dsc = diag_res["structuredContent"]
        assert dsc["passed"] is True and dsc["module"] == "CtrlTop"
        assert dsc["node_count"] >= 2 and len(dsc["graph"]["nodes"]) == dsc["node_count"]
        if fmt == "mermaid":
            assert "S_IDLE" in dsc["diagram"] and "S_WORK" in dsc["diagram"]
        elif fmt == "svg":
            svg_root = ET.fromstring(dsc["diagram"])
            assert svg_root.tag.endswith("svg")

    _verify_agent_ppa_calls(
        client, verified_rtl, rich_src, env, work_dir, skip_live_ppa
    )


def _verify_agent_ppa_calls(
    client: PersistentMcpClient,
    verified_rtl: str,
    rich_src: str,
    env: dict[str, str],
    work_dir: Path,
    skip_live_ppa: bool = False,
) -> None:
    miss_ppa = client.call_tool(
        "nsx_ppa",
        {
            "source": verified_rtl,
            "filename": "scratch.txt",
            "yosys": str(work_dir / "no_such_yosys"),
        },
    )
    assert miss_ppa["isError"] is True and miss_ppa["structuredContent"]["passed"] is False
    assert "no input files" not in json.dumps(miss_ppa["structuredContent"])

    if skip_live_ppa:
        return
    yosys_bin = _resolve_env_executable(env, "YOSYS", "yosys")
    if yosys_bin is None or _resolve_env_executable(env, "NSX_FIRTOOL", "firtool") is None:
        return
    ppa_res = client.call_tool(
        "nsx_ppa",
        {"source": rich_src, "top": "CtrlTop", "opt_level": "O2", "yosys": yosys_bin},
    )
    assert ppa_res["isError"] is False, ppa_res
    psc = ppa_res["structuredContent"]
    assert psc["passed"] is True and psc["top_module"] == "CtrlTop"
    summary = psc["summary"]
    assert summary["gate_cells"] > 0 and summary["ff_bits"] >= 8
    assert summary["area_score"] >= summary["gate_cells"]
    assert summary["max_logic_depth"] > 0
    assert psc["critical_path"]["logic_depth"] == summary["max_logic_depth"]

    dsp_mul_src = (
        "declare McpDspMac {\n"
        "    input a[16], b[16], c[32];\n"
        "    output y[32];\n"
        "}\n"
        "module McpDspMac {\n"
        "    reg acc[32] = 32'd0;\n"
        "    acc := (32'(a) * 32'(b)) + c;\n"
        "    y = acc;\n"
        "}\n"
    )
    ppa_dsp = client.call_tool(
        "nsx_ppa",
        {
            "source": dsp_mul_src,
            "top": "McpDspMac",
            "opt_level": "O2",
            "yosys": yosys_bin,
            "keep_dsp": True,
        },
    )
    assert ppa_dsp["isError"] is False, ppa_dsp
    dsp_sc = ppa_dsp["structuredContent"]
    assert dsp_sc["passed"] is True and dsp_sc["keep_dsp"] is True
    assert dsp_sc["summary"]["dsp_cells"] == 1
    assert dsp_sc["modules"][0]["dsp_cells"] == 1



def verify_manifest_ownership_target_and_compat(
    client: PersistentMcpClient, work_dir: Path
) -> None:
    dep_dir = work_dir / "dep_pkg"
    (dep_dir / "src").mkdir(parents=True, exist_ok=True)
    (dep_dir / "nsx.toml").write_text(
        '[package]\nname = "dep_pkg"\n[build]\nsources = ["src/dep.nsx"]\n',
        encoding="utf-8",
    )
    (dep_dir / "src" / "dep.nsx").write_text(
        "declare DepAdder { input a[4]; output y[4]; }\n"
        "module DepAdder { y = a + 4'd1; }\n"
        "declare ForeignDepSim simulation {}\n"
        "module ForeignDepSim { _init { _stop(\"foreign fail\"); } }\n",
        encoding="utf-8",
    )
    app_dir = work_dir / "app_pkg"
    (app_dir / "src").mkdir(parents=True, exist_ok=True)
    (app_dir / "tests").mkdir(parents=True, exist_ok=True)
    (app_dir / "nsx.toml").write_text(
        '[package]\nname = "app_pkg"\n'
        '[dependencies]\ndep_pkg = { path = "../dep_pkg" }\n'
        '[build]\nsources = ["src/top.nsx"]\n'
        'options = ["--target", "synth"]\n'
        '[test]\nsources = ["tests/tb.nsx"]\n',
        encoding="utf-8",
    )
    (app_dir / "src" / "top.nsx").write_text(
        "declare AppTop { input x[4]; output y[4]; }\n"
        "module AppTop { DepAdder u; u.a = x; y = u.y; }\n",
        encoding="utf-8",
    )
    (app_dir / "tests" / "tb.nsx").write_text(
        "declare AppTb simulation {}\n"
        "module AppTb { AppTop dut; dut.x = 4'd2; _init { _finish(\"ok\"); } }\n",
        encoding="utf-8",
    )
    t_res = client.call_tool("nsx_test", {"manifest_dir": str(app_dir)})
    tsc = t_res["structuredContent"]
    assert tsc["passed"] is True and tsc["total_tests"] == 1
    assert tsc["tests"][0]["module"] == "AppTb"

    strict_nsl = work_dir / "strict_nsl_pkg"
    (strict_nsl / "src").mkdir(parents=True, exist_ok=True)
    (strict_nsl / "nsx.toml").write_text(
        '[package]\nname = "strict_nsl"\n'
        '[build]\nsources = ["src/leg.nsl"]\noptions = ["--compat", "strict"]\n',
        encoding="utf-8",
    )
    (strict_nsl / "src" / "leg.nsl").write_text(
        "declare Leg { input a[4]; output y[4]; }\n"
        "module Leg { wire byte[4]; byte = a; y = byte; }\n",
        encoding="utf-8",
    )
    chk_res = client.call_tool("nsx_check", {"manifest_dir": str(strict_nsl)})
    assert chk_res["structuredContent"]["passed"] is False


def verify_error_resilience_and_dual_framing(
    client: PersistentMcpClient, work_dir: Path
) -> None:
    """8. CLI-1.9-004 エラー耐性（不正 JSON / 未知メソッド / 未知ツール / 不正引数）と Content-Length 互換性を検証する。"""
    parse_err = client.send_line_raw("{malformed json")
    assert parse_err["error"]["code"] == -32700

    inv_req = client.send_line_raw(json.dumps(["not", "an", "object"]))
    assert inv_req["error"]["code"] == -32600

    no_method = client.send_line_raw(json.dumps({"jsonrpc": "2.0", "id": 999}))
    assert no_method["id"] == 999 and no_method["error"]["code"] == -32600

    unknown_m = client.request_line("resources/unknown_method")
    assert unknown_m["error"]["code"] == -32601

    no_tool_name = client.request_line("tools/call", {"arguments": {}})
    assert no_tool_name["error"]["code"] == -32602

    unknown_tool = client.request_line(
        "tools/call", {"name": "nsx_not_a_tool", "arguments": {}}
    )
    assert unknown_tool["error"]["code"] == -32602

    bad_args = client.request_line(
        "tools/call", {"name": "nsx_spec_lookup", "arguments": {"category": "INVALID_CAT"}}
    )
    assert bad_args["error"]["code"] == -32602

    too_many_tokens = client.request_line(
        "tools/call",
        {"name": "nsx_spec_lookup", "arguments": {"query": " ".join(["tok"] * 33)}},
    )
    assert too_many_tokens["error"]["code"] == -32602

    ext_sim_res = client.call_tool(
        "nsx_test",
        {
            "source": (
                "declare ExtIfc interface { input x; output y; }\n"
                "declare TbExt simulation {}\n"
                "module TbExt { ExtIfc u; u.x = 1'b0; _init { _finish(\"done\"); } }\n"
            )
        },
    )
    assert ext_sim_res["structuredContent"]["passed"] is False
    assert ext_sim_res["structuredContent"]["tests"][0]["stop_reason"] == "runtime_error"

    traversal_args = client.request_line(
        "tools/call",
        {
            "name": "nsx_check",
            "arguments": {"files": [{"path": "../escape.nsx", "content": ""}]},
        },
    )
    assert traversal_args["error"]["code"] == -32602

    missing_file_res = client.call_tool(
        "nsx_check", {"path": str(work_dir / "absent_file.nsx")}
    )
    assert missing_file_res["isError"] is True

    # 同じ常駐セッション上で Content-Length フレーミング要求に切り替え、さらに改行区切り ping へ戻して生存を確認する。
    cl_ping = client.request_content_length("ping")
    assert cl_ping["result"] == {}
    cl_lookup = client.request_content_length(
        "tools/call",
        {"name": "nsx_spec_lookup", "arguments": {"id": "CLI-1.9-004"}},
    )
    assert (
        cl_lookup["result"]["structuredContent"]["items"][0]["id"] == "CLI-1.9-004"
    )
    assert client.request_line("ping")["result"] == {}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--nsx", type=Path, required=True)
    parser.add_argument("--nsxc", type=Path, required=True)
    parser.add_argument("--firtool", type=Path, default=None)
    parser.add_argument("--without-firtool", action="store_true")
    args = parser.parse_args()

    env = os.environ.copy()
    env["NSXC"] = str(args.nsxc.resolve())
    if args.firtool is not None:
        env["NSX_FIRTOOL"] = str(args.firtool.resolve())

    with tempfile.TemporaryDirectory(prefix="nsx_mcp_e2e_") as tmp:
        work_dir = Path(tmp)
        client = PersistentMcpClient(args.nsx.resolve(), cwd=work_dir, env=env)
        try:
            verify_lifecycle_and_tool_schemas(client)
            verify_spec_lookup_catalog(client)
            verify_agent_check_and_lint_phase(client)
            verified_rtl = verify_agent_smt_conflict_and_prove_phase(client)
            verify_agent_test_phase(client, verified_rtl)
            verify_agent_diagram_and_ppa_phase(
                client,
                verified_rtl,
                env,
                work_dir,
                skip_live_ppa=args.without_firtool,
            )
            verify_manifest_ownership_target_and_compat(client, work_dir)
            verify_error_resilience_and_dual_framing(client, work_dir)
            client.close_and_verify_clean_exit()
        finally:
            client.force_close()

    print("[OK] nsx mcp E2E agent closed-loop session passed.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
