#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""End-to-end LSP 3.17 JSON-RPC tests against the compiled `nsxd` binary (#171)."""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
from typing import Any


REPO_ROOT = Path(__file__).resolve().parents[2]


def resolve_expected_version(cli_override: str | None) -> str:
    if cli_override and cli_override.strip():
        return cli_override.strip()
    env_ver = os.environ.get("NSX_EXPECTED_VERSION", "").strip()
    if env_ver:
        return env_ver
    return (REPO_ROOT / "VERSION").read_text(encoding="utf-8").strip()


def utf16_col(line_text: str, needle: str, occurrence: int = 0) -> int:
    start = 0
    idx = -1
    for _ in range(occurrence + 1):
        idx = line_text.index(needle, start)
        start = idx + len(needle)
    prefix = line_text[:idx]
    return len(prefix.encode("utf-16-le")) // 2


def find_utf16_pos(doc_text: str, needle: str, occurrence: int = 0) -> dict[str, int]:
    lines = doc_text.splitlines()
    seen = 0
    for line_idx, line in enumerate(lines):
        pos = 0
        while True:
            hit = line.find(needle, pos)
            if hit < 0:
                break
            if seen == occurrence:
                col16 = len(line[:hit].encode("utf-16-le")) // 2
                return {"line": line_idx, "character": col16}
            seen += 1
            pos = hit + len(needle)
    raise AssertionError(f"Could not find {needle!r} (occurrence {occurrence}) in document")


def apply_lsp_text_edits(doc_text: str, edits: list[dict[str, Any]]) -> str:
    def pos_to_offset(text: str, line0: int, char16: int) -> int:
        idx = 0
        cur_line = 0
        n = len(text)
        while idx < n and cur_line < line0:
            ch = text[idx]
            idx += 1
            if ch == "\r":
                if idx < n and text[idx] == "\n":
                    idx += 1
                cur_line += 1
            elif ch == "\n":
                cur_line += 1
        if cur_line < line0:
            return n
        line_end = idx
        while line_end < n and text[line_end] not in ("\r", "\n"):
            line_end += 1
        cur16 = 0
        while idx < line_end and cur16 < char16:
            units = 2 if ord(text[idx]) > 0xFFFF else 1
            if cur16 + units > char16:
                break
            cur16 += units
            idx += 1
        return idx

    resolved: list[tuple[int, int, str]] = []
    for ed in edits:
        rng = ed["range"]
        s_off = pos_to_offset(doc_text, rng["start"]["line"], rng["start"]["character"])
        e_off = pos_to_offset(doc_text, rng["end"]["line"], rng["end"]["character"])
        resolved.append((s_off, e_off, ed["newText"]))

    out = doc_text
    for s_off, e_off, rep in sorted(resolved, key=lambda item: (item[0], item[1]), reverse=True):
        out = out[:s_off] + rep + out[e_off:]
    return out


class LspClient:
    def __init__(self, nsxd_bin: Path, cwd: Path) -> None:
        self.proc = subprocess.Popen(
            [str(nsxd_bin), "--stdio"],
            cwd=cwd,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )
        self.next_id = 1
        self.notifications: list[dict[str, Any]] = []
        self.latest_diagnostics: dict[str, list[dict[str, Any]]] = {}

    def send_raw(self, payload: dict[str, Any]) -> None:
        assert self.proc.stdin is not None
        body = json.dumps(payload, ensure_ascii=False).encode("utf-8")
        header = f"Content-Length: {len(body)}\r\n\r\n".encode("ascii")
        self.proc.stdin.write(header + body)
        self.proc.stdin.flush()

    def notify(self, method: str, params: dict[str, Any] | None = None) -> None:
        msg: dict[str, Any] = {"jsonrpc": "2.0", "method": method}
        if params is not None:
            msg["params"] = params
        self.send_raw(msg)

    def read_one_message(self) -> dict[str, Any]:
        assert self.proc.stdout is not None
        content_length: int | None = None
        while True:
            line = self.proc.stdout.readline()
            if not line:
                stderr_txt = (
                    self.proc.stderr.read().decode("utf-8", errors="replace")
                    if self.proc.stderr
                    else ""
                )
                raise RuntimeError(f"Unexpected EOF from nsxd stdout. stderr={stderr_txt}")
            stripped = line.decode("ascii").rstrip("\r\n")
            if stripped == "":
                break
            if stripped.lower().startswith("content-length:"):
                content_length = int(stripped.split(":", 1)[1].strip())
        assert content_length is not None, "Missing Content-Length header from nsxd"
        raw = self.proc.stdout.read(content_length)
        assert len(raw) == content_length, "Truncated JSON-RPC payload from nsxd"
        msg = json.loads(raw.decode("utf-8"))
        if "method" in msg and "id" not in msg:
            self.notifications.append(msg)
            if msg["method"] == "textDocument/publishDiagnostics":
                p = msg.get("params", {})
                self.latest_diagnostics[p["uri"]] = p.get("diagnostics", [])
        return msg

    def request(self, method: str, params: dict[str, Any] | None = None) -> dict[str, Any]:
        req_id = self.next_id
        self.next_id += 1
        msg: dict[str, Any] = {"jsonrpc": "2.0", "id": req_id, "method": method}
        if params is not None:
            msg["params"] = params
        self.send_raw(msg)
        while True:
            incoming = self.read_one_message()
            if incoming.get("id") == req_id:
                return incoming

    def drain_diagnostics_until(self, expected_uri: str) -> list[dict[str, Any]]:
        while expected_uri not in self.latest_diagnostics:
            self.read_one_message()
        # Probe with a lightweight request barrier so all queued notifications
        # emitted for the preceding notification have been flushed and consumed.
        return self.latest_diagnostics[expected_uri]

    def sync_barrier(self, probe_uri: str) -> None:
        resp = self.request(
            "textDocument/documentSymbol",
            {"textDocument": {"uri": probe_uri}},
        )
        assert "result" in resp, f"Expected barrier result, got {resp}"

    def close_and_wait(self, timeout: float = 10.0) -> int:
        rc = self.proc.wait(timeout=timeout)
        if self.proc.stdin:
            self.proc.stdin.close()
        if self.proc.stdout:
            self.proc.stdout.close()
        if self.proc.stderr:
            self.proc.stderr.close()
        return rc


def test_cli_flags_and_unclean_exit(nsxd_bin: Path, tmp_root: Path, expected_ver: str) -> None:
    if sys.platform.startswith("linux") and shutil.which("readelf"):
        dyn_out = subprocess.run(
            ["readelf", "-d", str(nsxd_bin)], capture_output=True, text=True, check=True
        ).stdout
        assert "libLLVM" not in dyn_out and "libCIRCT" not in dyn_out, dyn_out
    if sys.platform.startswith("linux") and shutil.which("nm"):
        nm_out = subprocess.run(
            ["nm", "-C", str(nsxd_bin)], capture_output=True, text=True
        ).stdout
        assert "llvm::APInt::" not in nm_out, "nsxd must not link LLVMSupport llvm::APInt"

    ver_res = subprocess.run([str(nsxd_bin), "--version"], capture_output=True, text=True)
    assert ver_res.returncode == 0, ver_res.stderr
    assert ver_res.stdout == f"nsxd {expected_ver}\n", f"Unexpected --version: {ver_res.stdout!r}"
    assert ver_res.stderr == ""

    for flag in ("--help", "-h"):
        help_res = subprocess.run([str(nsxd_bin), flag], capture_output=True, text=True)
        assert help_res.returncode == 0, help_res.stderr
        assert "nsxd" in help_res.stdout and "--stdio" in help_res.stdout

    bad_res = subprocess.run([str(nsxd_bin), "--bogus-flag"], capture_output=True, text=True)
    assert bad_res.returncode == 1

    # Sending `exit` without `shutdown` must return exit code 1 per LSP 3.17.
    client = LspClient(nsxd_bin, tmp_root)
    pre_init = client.request("textDocument/hover", {})
    assert pre_init["error"]["code"] == -32002, pre_init
    client.notify("exit")
    assert client.close_and_wait() == 1


def test_multifile_workspace_lsp_features(nsxd_bin: Path, tmp_root: Path, expected_ver: str) -> None:
    proj = tmp_root / "ws_project"
    dep_dir = proj / "deps" / "math_pkg"
    (dep_dir / "src").mkdir(parents=True)
    (proj / "include").mkdir(parents=True)
    (proj / "src").mkdir(parents=True)
    (proj / "tests").mkdir(parents=True)

    (dep_dir / "nsx.toml").write_text(
        '[package]\nname = "math_pkg"\nversion = "0.1.0"\nedition = "1.0"\n\n'
        '[build]\nsources = ["src/adder.nsx"]\n',
        encoding="utf-8",
    )
    adder_path = dep_dir / "src" / "adder.nsx"
    adder_path.write_text(
        "declare Adder {\n"
        "    input x[8], y[8];\n"
        "    output sum[8];\n"
        "}\n"
        "module Adder {\n"
        "    sum = x + y;\n"
        "}\n",
        encoding="utf-8",
    )

    (proj / "nsx.toml").write_text(
        '[package]\nname = "demo_top"\nversion = "0.1.0"\nedition = "1.0"\n\n'
        '[build]\nsources = ["src/child.nsx", "src/top.nsx"]\ntop = "Top"\n\n'
        '[test]\nsources = ["tests/tb.nsx"]\n\n'
        '[dependencies]\nmath_pkg = { path = "deps/math_pkg" }\n',
        encoding="utf-8",
    )

    # On-disk header intentionally has broken identifier macro `bad__hdr` (E1003)
    # so we can prove unsaved header buffer overlays fix compilation without disk writes!
    defs_path = proj / "include" / "defs.nh"
    broken_defs_disk = "#define DATA_W 8\n#define BROKEN_ALIAS bad__hdr\n"
    defs_path.write_text(broken_defs_disk, encoding="utf-8")

    child_path = proj / "src" / "child.nsx"
    child_src = (
        "struct Packet {\n"
        "    tag[4];\n"
        "    payload[8];\n"
        "};\n"
        "declare Child {\n"
        "    input a[8], b[8];\n"
        "    output res[8];\n"
        "    func_in compute(a, b) : res;\n"
        "}\n"
        "module Child {\n"
        "    Packet wire pkt;\n"
        "    Adder add_u;\n"
        "    state_name IDLE, BUSY;\n"
        "    pkt.tag = a[3:0];\n"
        "    pkt.payload = b;\n"
        "    add_u.x = {4'h0, pkt.tag};\n"
        "    add_u.y = pkt.payload;\n"
        "    state IDLE {\n"
        "        if (compute) goto BUSY;\n"
        "    }\n"
        "    state BUSY {\n"
        "        goto IDLE;\n"
        "    }\n"
        "    func compute {\n"
        "        res = add_u.sum;\n"
        "    }\n"
        "}\n"
    )
    child_path.write_text(child_src, encoding="utf-8")

    # On-disk `src/top.nsx` intentionally has a missing semicolon (E2001 with FixItEdit)
    # AND `src/child_lint` / `Top` will also trigger W5001 unused signal warning!
    top_path = proj / "src" / "top.nsx"
    broken_top_disk = (
        '#include "defs.nh"\n'
        "declare LintHelper {\n"
        "    input d[8];\n"
        "    output q[8];\n"
        "}\n"
        "module LintHelper {\n"
        "    wire unused_lint_wire[8];\n"
        "    q = d;\n"
        "}\n"
        "declare Top {\n"
        "    input in_a[DATA_W], in_b[DATA_W];\n"
        "    output y[DATA_W];\n"
        "}\n"
        "module Top {\n"
        "    Child u0;\n"
        "    /* 日本語コメント 🚀 位置検証 */ wire sum_wire[DATA_W];\n"
        "    sum_wire = u0.compute(in_a, in_b)\n"
        "    y = sum_wire;\n"
        "}\n"
    )
    top_path.write_text(broken_top_disk, encoding="utf-8")

    tb_path = proj / "tests" / "tb.nsx"
    tb_src = (
        "declare Tb simulation {\n"
        "    output obs[8];\n"
        "}\n"
        "module Tb {\n"
        "    Top dut;\n"
        "    dut.in_a = 8'h12;\n"
        "    dut.in_b = 8'h34;\n"
        "    obs = dut.y;\n"
        "}\n"
    )
    tb_path.write_text(tb_src, encoding="utf-8")

    proj_uri = proj.resolve().as_uri()
    top_uri = top_path.resolve().as_uri()
    child_uri = child_path.resolve().as_uri()
    defs_uri = defs_path.resolve().as_uri()
    tb_uri = tb_path.resolve().as_uri()
    adder_uri = adder_path.resolve().as_uri()

    client = LspClient(nsxd_bin, proj)

    # 1. initialize & initialized
    init_resp = client.request(
        "initialize",
        {
            "processId": None,
            "rootUri": proj_uri,
            "workspaceFolders": [{"uri": proj_uri, "name": "demo_top"}],
            "capabilities": {},
        },
    )
    assert "result" in init_resp, init_resp
    caps = init_resp["result"]["capabilities"]
    assert caps["hoverProvider"] is True
    assert caps["definitionProvider"] is True
    assert caps["referencesProvider"] is True
    assert caps["renameProvider"]["prepareProvider"] is True
    assert caps["documentSymbolProvider"] is True
    assert "." in caps["completionProvider"]["triggerCharacters"]
    assert "quickfix" in caps["codeActionProvider"]["codeActionKinds"]
    assert caps["documentFormattingProvider"] is True
    assert caps["documentRangeFormattingProvider"] is True
    assert init_resp["result"]["serverInfo"] == {"name": "nsxd", "version": expected_ver}
    client.notify("initialized", {})

    # 2. didOpen with compile error (E2001 missing ';') + lint warning (W5001)
    client.notify(
        "textDocument/didOpen",
        {
            "textDocument": {
                "uri": top_uri,
                "languageId": "nsx",
                "version": 1,
                "text": broken_top_disk,
            }
        },
    )
    client.sync_barrier(top_uri)
    top_diags = client.latest_diagnostics.get(top_uri, [])
    diag_codes = {d.get("code") for d in top_diags}
    assert "E2001" in diag_codes, f"Expected E2001 in {top_diags}"
    assert "W5001" in diag_codes, f"Expected W5001 lint warning in {top_diags}"
    assert any(d["severity"] == 1 for d in top_diags)
    assert any(d["severity"] == 2 and d.get("code") == "W5001" for d in top_diags)

    # 3. textDocument/codeAction quickfix for E2001 missing ';'
    e2001_diag = next(d for d in top_diags if d.get("code") == "E2001")
    ca_resp = client.request(
        "textDocument/codeAction",
        {
            "textDocument": {"uri": top_uri},
            "range": e2001_diag["range"],
            "context": {"diagnostics": [e2001_diag], "only": ["quickfix"]},
        },
    )
    actions = ca_resp["result"]
    assert len(actions) >= 1, f"Expected quickfix CodeAction, got {ca_resp}"
    qf = actions[0]
    assert qf["kind"] == "quickfix"
    qf_edits = qf["edit"]["changes"][top_uri]
    assert any(ed["newText"] == ";" for ed in qf_edits), qf_edits

    # Apply the quickfix in memory AND expose `BROKEN_ALIAS` from unsaved `defs.nh`
    fixed_semi_top = apply_lsp_text_edits(broken_top_disk, qf_edits)
    assert "sum_wire = u0.compute(in_a, in_b);" in fixed_semi_top

    # Test unsaved `#include "defs.nh"` macro usage: first reference `BROKEN_ALIAS` in memory
    top_using_hdr_macro = fixed_semi_top.replace(
        "wire unused_lint_wire[8];",
        "wire BROKEN_ALIAS[8];\n    BROKEN_ALIAS = d;",
    ).replace("q = d;", "q = BROKEN_ALIAS;")
    client.notify(
        "textDocument/didChange",
        {
            "textDocument": {"uri": top_uri, "version": 2},
            "contentChanges": [{"text": top_using_hdr_macro}],
        },
    )
    client.sync_barrier(top_uri)
    # Because on-disk defs.nh defines `BROKEN_ALIAS` as `bad__hdr`, E1003 is reported!
    all_codes_with_bad_hdr = {
        d.get("code")
        for ds in client.latest_diagnostics.values()
        for d in ds
    }
    assert "E1003" in all_codes_with_bad_hdr, client.latest_diagnostics

    # Now open `include/defs.nh` and fix `BROKEN_ALIAS` ONLY via incremental didChange in memory!
    client.notify(
        "textDocument/didOpen",
        {
            "textDocument": {
                "uri": defs_uri,
                "languageId": "nsx",
                "version": 1,
                "text": broken_defs_disk,
            }
        },
    )
    bad_pos = find_utf16_pos(broken_defs_disk, "bad__hdr")
    client.notify(
        "textDocument/didChange",
        {
            "textDocument": {"uri": defs_uri, "version": 2},
            "contentChanges": [
                {
                    "range": {
                        "start": bad_pos,
                        "end": {
                            "line": bad_pos["line"],
                            "character": bad_pos["character"] + len("bad__hdr"),
                        },
                    },
                    "text": "clean_hdr_wire",
                }
            ],
        },
    )
    # Add signed cast expression and distinct (T, V, S) multiplication in `Top` in memory
    clean_top_mem = (
        top_using_hdr_macro.replace(
            "wire sum_wire[DATA_W];",
            "wire sum_wire[DATA_W];\n    wire signed_cast_w[8], mul_w[8];",
        ).replace(
            "y = sum_wire;",
            "signed_cast_w = 8#(in_a) + 8#(in_b);\n"
            "    mul_w = in_a[3:0] * in_b[3:0];\n"
            "    y = sum_wire ^ signed_cast_w ^ mul_w;",
        )
    )
    client.notify(
        "textDocument/didChange",
        {
            "textDocument": {"uri": top_uri, "version": 3},
            "contentChanges": [{"text": clean_top_mem}],
        },
    )
    client.sync_barrier(top_uri)

    # Verify on-disk files are STILL completely unmodified (broken), yet in-memory diagnostics are 0!
    assert defs_path.read_text(encoding="utf-8") == broken_defs_disk
    assert top_path.read_text(encoding="utf-8") == broken_top_disk
    assert client.latest_diagnostics.get(top_uri) == [], client.latest_diagnostics
    assert client.latest_diagnostics.get(defs_uri) == [], client.latest_diagnostics
    assert client.latest_diagnostics.get(child_uri) == [], client.latest_diagnostics
    assert client.latest_diagnostics.get(tb_uri) == [], client.latest_diagnostics

    # 4. UTF-8 Japanese + Emoji line column accuracy & textDocument/hover
    jp_sum_pos = find_utf16_pos(clean_top_mem, "sum_wire", occurrence=0)
    hover_sig = client.request(
        "textDocument/hover",
        {"textDocument": {"uri": top_uri}, "position": jp_sum_pos},
    )["result"]
    assert hover_sig is not None
    sig_md = hover_sig["contents"]["value"]
    assert "wire sum_wire[8]" in sig_md, sig_md
    assert "`8`-bit `unsigned` (`T=8, V=8, S=8`)" in sig_md, sig_md
    assert "NSX-1.4-001" in sig_md, sig_md

    # Hover on signed width-cast expression `8#(in_a)` AND binary `*` (`T=8, V=4, S=4`)
    cast_pos = find_utf16_pos(clean_top_mem, "8#(in_a)")
    hover_cast = client.request(
        "textDocument/hover",
        {"textDocument": {"uri": top_uri}, "position": cast_pos},
    )["result"]
    assert hover_cast is not None
    cast_md = hover_cast["contents"]["value"]
    assert "`8`-bit `signed` (`T=8, V=8, S=8`)" in cast_md, cast_md
    assert "NSX-2.2-001" in cast_md, cast_md

    mul_pos = find_utf16_pos(clean_top_mem, "* in_b[3:0]")
    hover_mul = client.request(
        "textDocument/hover",
        {"textDocument": {"uri": top_uri}, "position": mul_pos},
    )["result"]
    assert hover_mul is not None
    mul_md = hover_mul["contents"]["value"]
    assert "T=8, V=4, S=4" in mul_md, mul_md
    assert "NSX-2.2-001" in mul_md, mul_md

    # Hover on struct member `pkt.tag` in `src/child.nsx`
    client.notify(
        "textDocument/didOpen",
        {
            "textDocument": {
                "uri": child_uri,
                "languageId": "nsx",
                "version": 1,
                "text": child_src,
            }
        },
    )
    client.sync_barrier(child_uri)
    tag_ref_pos = find_utf16_pos(child_src, "tag", occurrence=1)
    hover_member = client.request(
        "textDocument/hover",
        {"textDocument": {"uri": child_uri}, "position": tag_ref_pos},
    )["result"]
    assert hover_member is not None
    member_md = hover_member["contents"]["value"]
    assert "Packet.tag[4]" in member_md, member_md
    assert "`4`-bit `unsigned` (`T=4, V=4, S=4`)" in member_md, member_md
    assert "NSX-1.5-001" in member_md, member_md

    # Hover on `func_in` call `u0.compute(in_a, in_b)` in `src/top.nsx`
    compute_call_pos = find_utf16_pos(clean_top_mem, "compute")
    hover_fn = client.request(
        "textDocument/hover",
        {"textDocument": {"uri": top_uri}, "position": compute_call_pos},
    )["result"]
    assert hover_fn is not None
    fn_md = hover_fn["contents"]["value"]
    assert "func_in Child.compute(a[8], b[8]) : res[8]" in fn_md, fn_md
    assert "Return bit-width: `8`-bit `unsigned` (`T=8, V=8, S=8`)" in fn_md, fn_md
    assert "NSX-4.1-001" in fn_md, fn_md

    # 5. textDocument/definition & textDocument/references across top <-> child <-> dep <-> tb
    def_compute = client.request(
        "textDocument/definition",
        {"textDocument": {"uri": top_uri}, "position": compute_call_pos},
    )["result"]
    assert def_compute["uri"] == child_uri, def_compute
    expected_compute_decl = find_utf16_pos(child_src, "compute", occurrence=0)
    assert def_compute["range"]["start"] == expected_compute_decl, def_compute

    adder_use_pos = find_utf16_pos(child_src, "Adder")
    def_adder = client.request(
        "textDocument/definition",
        {"textDocument": {"uri": child_uri}, "position": adder_use_pos},
    )["result"]
    assert def_adder["uri"] == adder_uri, def_adder

    dut_top_pos = find_utf16_pos(tb_src, "Top")
    def_top_from_tb = client.request(
        "textDocument/definition",
        {"textDocument": {"uri": tb_uri}, "position": dut_top_pos},
    )["result"]
    assert def_top_from_tb["uri"] == top_uri, def_top_from_tb

    refs_compute = client.request(
        "textDocument/references",
        {
            "textDocument": {"uri": top_uri},
            "position": compute_call_pos,
            "context": {"includeDeclaration": True},
        },
    )["result"]
    ref_uris = {loc["uri"] for loc in refs_compute}
    assert child_uri in ref_uris and top_uri in ref_uris, refs_compute
    # Declaration in declare Child + `if (compute)` + `func compute` in Child + `u0.compute` in Top = 4
    assert len(refs_compute) == 4, refs_compute

    top_y_pos = find_utf16_pos(clean_top_mem, "y[DATA_W]")
    refs_top_y = client.request(
        "textDocument/references",
        {
            "textDocument": {"uri": top_uri},
            "position": top_y_pos,
            "context": {"includeDeclaration": False},
        },
    )["result"]
    ref_y_uris = {loc["uri"] for loc in refs_top_y}
    assert top_uri in ref_y_uris and tb_uri in ref_y_uris, refs_top_y

    # 6. textDocument/prepareRename & textDocument/rename (valid + invalid `-32602`)
    kw_pos = find_utf16_pos(clean_top_mem, "module Top")
    prep_kw = client.request(
        "textDocument/prepareRename",
        {"textDocument": {"uri": top_uri}, "position": kw_pos},
    )["result"]
    assert prep_kw is None, f"Expected null prepareRename on keyword, got {prep_kw}"

    prep_fn = client.request(
        "textDocument/prepareRename",
        {"textDocument": {"uri": top_uri}, "position": compute_call_pos},
    )["result"]
    assert prep_fn is not None and prep_fn["placeholder"] == "compute", prep_fn

    bad_rename = client.request(
        "textDocument/rename",
        {
            "textDocument": {"uri": top_uri},
            "position": compute_call_pos,
            "newName": "bad__name",
        },
    )
    assert "error" in bad_rename and bad_rename["error"]["code"] == -32602, bad_rename

    good_rename = client.request(
        "textDocument/rename",
        {
            "textDocument": {"uri": top_uri},
            "position": compute_call_pos,
            "newName": "exec_op",
        },
    )["result"]
    changes = good_rename["changes"]
    assert child_uri in changes and top_uri in changes, changes
    assert len(changes[child_uri]) == 3  # declare func_in + if (compute) + func compute
    assert len(changes[top_uri]) == 1    # u0.compute(...)

    # Also test renaming module `Top` across `src/top.nsx` (declare + module) and `tests/tb.nsx` (`Top dut;`)
    top_name_pos = find_utf16_pos(clean_top_mem, "Top", occurrence=0)
    mod_rename = client.request(
        "textDocument/rename",
        {
            "textDocument": {"uri": top_uri},
            "position": top_name_pos,
            "newName": "TopCore",
        },
    )["result"]
    mod_changes = mod_rename["changes"]
    assert len(mod_changes[top_uri]) == 2 and len(mod_changes[tb_uri]) == 1, mod_changes

    # 7. textDocument/documentSymbol
    doc_syms = client.request(
        "textDocument/documentSymbol",
        {"textDocument": {"uri": child_uri}},
    )["result"]
    by_name_kind = {(s["name"], s["kind"]): s for s in doc_syms}
    assert ("Packet", 23) in by_name_kind, doc_syms
    assert ("Child", 11) in by_name_kind, doc_syms
    assert ("Child", 2) in by_name_kind, doc_syms
    pkt_children = {c["name"] for c in by_name_kind[("Packet", 23)]["children"]}
    assert pkt_children == {"tag", "payload"}, pkt_children
    decl_children = {c["name"] for c in by_name_kind[("Child", 11)]["children"]}
    assert {"a", "b", "res", "compute"}.issubset(decl_children), decl_children
    mod_children = {c["name"] for c in by_name_kind[("Child", 2)]["children"]}
    assert {"pkt", "add_u", "IDLE", "BUSY"}.issubset(mod_children), mod_children

    # 8. textDocument/completion (<submodule>., <struct_var>., goto FSM states, local signals & keywords)
    u0_dot_pos = find_utf16_pos(clean_top_mem, "compute")
    comp_submod = client.request(
        "textDocument/completion",
        {"textDocument": {"uri": top_uri}, "position": u0_dot_pos},
    )["result"]
    submod_labels = {item["label"] for item in comp_submod}
    assert submod_labels == {"a", "b", "res", "compute"}, submod_labels

    pkt_dot_pos = find_utf16_pos(child_src, "tag", occurrence=1)
    comp_struct = client.request(
        "textDocument/completion",
        {"textDocument": {"uri": child_uri}, "position": pkt_dot_pos},
    )["result"]
    struct_labels = {item["label"] for item in comp_struct}
    assert struct_labels == {"tag", "payload"}, struct_labels

    goto_state_pos = find_utf16_pos(child_src, "BUSY", occurrence=1)
    comp_goto = client.request(
        "textDocument/completion",
        {"textDocument": {"uri": child_uri}, "position": goto_state_pos},
    )["result"]
    goto_items_by_label = {item["label"]: item for item in comp_goto}
    assert "IDLE" in goto_items_by_label and "BUSY" in goto_items_by_label
    assert goto_items_by_label["BUSY"]["sortText"].startswith("0_")
    assert "state_name" in goto_items_by_label and "wire" in goto_items_by_label

    # 9. textDocument/formatting & textDocument/rangeFormatting byte invariance
    fmt_file = proj / "src" / "messy_fmt.nsx"
    fmt_uri = fmt_file.resolve().as_uri()
    prefix_untouched = "declare   FmtMod{\tinput  a[8];  output  y[8]; }\r\nmodule  FmtMod {\r\n"
    mid_unformatted = "wire   tmp[8];\ntmp=a+8'd1;\n"
    suffix_untouched = "\ty=tmp;   // keep ugly tail  \r\n}\r\n"
    messy_doc = prefix_untouched + mid_unformatted + suffix_untouched

    client.notify(
        "textDocument/didOpen",
        {
            "textDocument": {
                "uri": fmt_uri,
                "languageId": "nsx",
                "version": 1,
                "text": messy_doc,
            }
        },
    )
    range_edits = client.request(
        "textDocument/rangeFormatting",
        {
            "textDocument": {"uri": fmt_uri},
            "range": {
                "start": {"line": 2, "character": 0},
                "end": {"line": 3, "character": 10},
            },
            "options": {"tabSize": 4, "insertSpaces": True},
        },
    )["result"]
    assert len(range_edits) == 1, range_edits
    after_range_fmt = apply_lsp_text_edits(messy_doc, range_edits)
    assert after_range_fmt.startswith(prefix_untouched), after_range_fmt
    assert after_range_fmt.endswith(suffix_untouched), after_range_fmt
    assert "    wire tmp[8];\n    tmp = a + 8'd1;\n" in after_range_fmt, after_range_fmt

    full_edits = client.request(
        "textDocument/formatting",
        {
            "textDocument": {"uri": fmt_uri},
            "options": {"tabSize": 4, "insertSpaces": True},
        },
    )["result"]
    assert len(full_edits) == 1
    fully_formatted = apply_lsp_text_edits(messy_doc, full_edits)
    client.notify(
        "textDocument/didChange",
        {
            "textDocument": {"uri": fmt_uri, "version": 2},
            "contentChanges": [{"text": fully_formatted}],
        },
    )
    noop_edits = client.request(
        "textDocument/formatting",
        {
            "textDocument": {"uri": fmt_uri},
            "options": {"tabSize": 4, "insertSpaces": True},
        },
    )["result"]
    assert noop_edits == [], noop_edits

    client.notify("textDocument/didClose", {"textDocument": {"uri": fmt_uri}})

    # 10. shutdown -> post-shutdown InvalidRequest (-32600) -> exit (0)
    shut_resp = client.request("shutdown")
    assert shut_resp["result"] is None, shut_resp

    post_shut = client.request(
        "textDocument/hover",
        {"textDocument": {"uri": top_uri}, "position": {"line": 0, "character": 0}},
    )
    assert post_shut["error"]["code"] == -32600, post_shut

    client.notify("exit")
    assert client.close_and_wait() == 0


def test_review_regressions_standalone_and_dep_sync(nsxd_bin: Path, tmp_root: Path) -> None:
    # A. Standalone macro-only #include tracking, didClose disk fallback, orphaned header diag clear,
    #    completion after closing '}', rename conflict & macro-span safety, float ID precision, and POSIX URIs.
    sa_dir = tmp_root / "standalone_regressions"
    sa_dir.mkdir(parents=True)
    mac_hdr = sa_dir / "macro_only.nsxh"
    mac_hdr.write_text("#define ONLY_W 8\n", encoding="utf-8")
    sa_src = sa_dir / "design.nsx"
    sa_disk_text = (
        '#include "macro_only.nsxh"\n'
        "declare SaMod { input a[ONLY_W], b[8]; output y[ONLY_W]; }\n"
        "module SaMod {\n"
        "    wire loc_secret[ONLY_W];\n"
        "    wire collide_w[8];\n"
        "    loc_secret = a;\n"
        "    collide_w = b;\n"
        "    y = loc_secret ^ {collide_w[0], {(ONLY_W - 1){1'b0}}};\n"
        "}\n\n\n"
    )
    sa_src.write_text(sa_disk_text, encoding="utf-8")

    mac_uri = mac_hdr.resolve().as_uri()
    sa_uri = sa_src.resolve().as_uri()

    client = LspClient(nsxd_bin, sa_dir)
    # Float request ID precision (1234567.5 must not round to 1.23457e+06)
    client.send_raw(
        {
            "jsonrpc": "2.0",
            "id": 1234567.5,
            "method": "initialize",
            "params": {"processId": None, "rootUri": None, "capabilities": {}},
        }
    )
    init_msg = client.read_one_message()
    assert init_msg["id"] == 1234567.5, init_msg
    client.notify("initialized", {})

    client.notify(
        "textDocument/didOpen",
        {"textDocument": {"uri": sa_uri, "languageId": "nsx", "version": 1, "text": sa_disk_text}},
    )
    client.sync_barrier(sa_uri)

    # Huge out-of-range double position (1e100) must clamp/fallback cleanly without UB or crash
    huge_hover = client.request(
        "textDocument/hover",
        {"textDocument": {"uri": sa_uri}, "position": {"line": 0, "character": 1e100}},
    )
    assert "result" in huge_hover, huge_hover

    # Completion on trailing blank line AFTER module SaMod's closing '}' must NOT leak loc_secret
    after_mod_comp = client.request(
        "textDocument/completion",
        {"textDocument": {"uri": sa_uri}, "position": {"line": 10, "character": 0}},
    )["result"]
    comp_labels = {item["label"] for item in after_mod_comp}
    assert "loc_secret" not in comp_labels, comp_labels
    assert "SaMod" in comp_labels

    # Rename conflict: renaming loc_secret -> collide_w must be rejected (-32602)
    secret_pos = find_utf16_pos(sa_disk_text, "loc_secret", occurrence=1)
    conflict_ren = client.request(
        "textDocument/rename",
        {"textDocument": {"uri": sa_uri}, "position": secret_pos, "newName": "collide_w"},
    )
    assert conflict_ren["error"]["code"] == -32602, conflict_ren

    # Rename safety on macro-shifted declaration line: `input a[ONLY_W], b[8];`
    b_ref_pos = find_utf16_pos(sa_disk_text, "b;", occurrence=0)
    macro_ren = client.request(
        "textDocument/rename",
        {"textDocument": {"uri": sa_uri}, "position": b_ref_pos, "newName": "b_safe"},
    )
    assert macro_ren["error"]["code"] == -32602, macro_ren

    # Macro-only header tracking + didClose disk fallback:
    # Open macro_only.nsxh with unsaved ONLY_W=16 -> hover on loc_secret in design.nsx reflects 16 bits!
    client.notify(
        "textDocument/didOpen",
        {
            "textDocument": {
                "uri": mac_uri,
                "languageId": "nsx",
                "version": 1,
                "text": "#define ONLY_W 16\n",
            }
        },
    )
    client.sync_barrier(sa_uri)
    hov_16 = client.request(
        "textDocument/hover",
        {"textDocument": {"uri": sa_uri}, "position": secret_pos},
    )["result"]["contents"]["value"]
    assert "16" in hov_16, hov_16

    # Discard unsaved header edit via didClose -> design.nsx immediately falls back to disk ONLY_W=8!
    client.notify("textDocument/didClose", {"textDocument": {"uri": mac_uri}})
    client.sync_barrier(sa_uri)
    hov_8 = client.request(
        "textDocument/hover",
        {"textDocument": {"uri": sa_uri}, "position": secret_pos},
    )["result"]["contents"]["value"]
    assert "`8`" in hov_8 or "8 (" in hov_8 or "[8]" in hov_8, hov_8

    # Unsaved virtual standalone document including an error-producing header: didClose clears header diagnostics
    err_hdr = sa_dir / "broken_hdr.nsxh"
    err_hdr.write_text("wire broken_top_hdr_decl;\n", encoding="utf-8")
    err_hdr_uri = err_hdr.resolve().as_uri()
    unsaved_uri = (sa_dir / "ephemeral_unsaved.nsx").resolve().as_uri()
    client.notify(
        "textDocument/didOpen",
        {
            "textDocument": {
                "uri": unsaved_uri,
                "languageId": "nsx",
                "version": 1,
                "text": '#include "broken_hdr.nsxh"\ndeclare Eph { output q; }\nmodule Eph { q = 1\'b0; }\n',
            }
        },
    )
    client.sync_barrier(sa_uri)
    assert client.latest_diagnostics.get(err_hdr_uri), client.latest_diagnostics
    client.notify("textDocument/didClose", {"textDocument": {"uri": unsaved_uri}})
    client.sync_barrier(sa_uri)
    assert client.latest_diagnostics.get(err_hdr_uri) == [], client.latest_diagnostics
    assert client.latest_diagnostics.get(unsaved_uri) == [], client.latest_diagnostics

    if os.name == "posix":
        # Thread 11: root-level `file:///x:design.nsx` must preserve leading '/' on POSIX (not become `<cwd>/x:design.nsx`)
        root_colon_uri = "file:///x:virtual_posix.nsx"
        client.notify(
            "textDocument/didOpen",
            {
                "textDocument": {
                    "uri": root_colon_uri,
                    "languageId": "nsx",
                    "version": 1,
                    "text": "declare RootCol { output y; }\nmodule RootCol { y = 1'b1; }\n",
                }
            },
        )
        syms_col = client.request(
            "textDocument/documentSymbol", {"textDocument": {"uri": root_colon_uri}}
        )["result"]
        assert any(s["name"] == "RootCol" for s in syms_col), syms_col
        assert not (sa_dir / "x:virtual_posix.nsx").exists()
        client.notify("textDocument/didClose", {"textDocument": {"uri": root_colon_uri}})

        # Thread 12: unopened POSIX dependency filename containing literal '\' must percent-encode as '%5C'
        bs_hdr = sa_dir / r"lit\bs_hdr.nsxh"
        bs_hdr.write_text("wire bad_bs_hdr;\n", encoding="utf-8")
        bs_user = sa_dir / "uses_bs.nsx"
        bs_user_txt = '#include "lit\\bs_hdr.nsxh"\ndeclare BsMod { output z; }\nmodule BsMod { z = 1\'b1; }\n'
        bs_user.write_text(bs_user_txt, encoding="utf-8")
        bs_user_uri = bs_user.resolve().as_uri()
        client.notify(
            "textDocument/didOpen",
            {"textDocument": {"uri": bs_user_uri, "languageId": "nsx", "version": 1, "text": bs_user_txt}},
        )
        client.sync_barrier(bs_user_uri)
        assert any("lit%5Cbs_hdr.nsxh" in u for u in client.latest_diagnostics), client.latest_diagnostics

    # B. Multi-unit path dependency rebuild: editing dependency source immediately updates open root unit!
    dep_root = tmp_root / "multi_unit_dep"
    (dep_root / "src").mkdir(parents=True)
    (dep_root / "nsx.toml").write_text(
        '[package]\nname = "mdep"\n[build]\nsources = ["src/ leaf.nsx"]\n'.replace(" leaf", "leaf"),
        encoding="utf-8",
    )
    leaf_p = dep_root / "src" / "leaf.nsx"
    leaf_p.write_text(
        "declare LeafU { input x[8]; output y[8]; }\nmodule LeafU { y = x; }\n",
        encoding="utf-8",
    )
    app_root = tmp_root / "multi_unit_app"
    (app_root / "src").mkdir(parents=True)
    (app_root / "nsx.toml").write_text(
        '[package]\nname = "mapp"\n[build]\nsources = ["src/app.nsx"]\ntop = "AppU"\n'
        '[dependencies]\nmdep = { path = "../multi_unit_dep" }\n',
        encoding="utf-8",
    )
    app_p = app_root / "src" / "app.nsx"
    app_txt = (
        "declare AppU { input a[8]; output q[8]; }\n"
        "module AppU { LeafU u; u.x = a; q = u.y; }\n"
    )
    app_p.write_text(app_txt, encoding="utf-8")
    app_uri = app_p.resolve().as_uri()
    leaf_uri = leaf_p.resolve().as_uri()

    client.notify(
        "textDocument/didOpen",
        {"textDocument": {"uri": app_uri, "languageId": "nsx", "version": 1, "text": app_txt}},
    )
    client.sync_barrier(app_uri)
    assert client.latest_diagnostics.get(app_uri) == []

    # Open leaf.nsx and rename port `y` -> `y_changed`, breaking AppU (`u.y` unknown port)
    client.notify(
        "textDocument/didOpen",
        {
            "textDocument": {
                "uri": leaf_uri,
                "languageId": "nsx",
                "version": 1,
                "text": "declare LeafU { input x[8]; output y_changed[8]; }\nmodule LeafU { y_changed = x; }\n",
            }
        },
    )
    client.sync_barrier(app_uri)
    assert client.latest_diagnostics.get(app_uri), "Root app.nsx diagnostics must update immediately on dependency edit"

    # C. Round-2 regressions:
    # 1) Completion on blank line inside unfinished module (no closing '}') still offers local signals.
    unfin_uri = (sa_dir / "unfinished.nsx").resolve().as_uri()
    unfin_txt = "declare Unfin { input a[8]; output y[8]; }\nmodule Unfin {\n    wire inner_unfinished_sig[8];\n\n"
    client.notify(
        "textDocument/didOpen",
        {"textDocument": {"uri": unfin_uri, "languageId": "nsx", "version": 1, "text": unfin_txt}},
    )
    unfin_comp = client.request(
        "textDocument/completion",
        {"textDocument": {"uri": unfin_uri}, "position": {"line": 3, "character": 4}},
    )["result"]
    assert "inner_unfinished_sig" in {c["label"] for c in unfin_comp}, unfin_comp

    # 2) Completion inside module whose closing '}' comes from line 1 of an #include tail header.
    tail_hdr = sa_dir / "tail_close.nsxh"
    tail_hdr.write_text("}\n", encoding="utf-8")
    inc_close_uri = (sa_dir / "inc_close.nsx").resolve().as_uri()
    inc_close_txt = (
        "declare IncClose { input a[4]; output y[4]; }\n"
        "module IncClose {\n"
        "    wire tail_closed_sig[4];\n"
        "    tail_closed_sig = a;\n"
        "    y = tail_closed_sig;\n"
        '#include "tail_close.nsxh"\n'
    )
    client.notify(
        "textDocument/didOpen",
        {"textDocument": {"uri": inc_close_uri, "languageId": "nsx", "version": 1, "text": inc_close_txt}},
    )
    tail_comp = client.request(
        "textDocument/completion",
        {"textDocument": {"uri": inc_close_uri}, "position": {"line": 4, "character": 8}},
    )["result"]
    assert "tail_closed_sig" in {c["label"] for c in tail_comp}, tail_comp

    # 3) Struct member names must NOT block renaming a module-local wire to the same field identifier.
    struct_ren_uri = (sa_dir / "struct_field_ok.nsx").resolve().as_uri()
    struct_ren_txt = (
        "struct Packet { payload[8]; };\n"
        "declare SFieldOk { input a[8]; output y[8]; }\n"
        "module SFieldOk {\n"
        "    wire w_loc[8];\n"
        "    w_loc = a;\n"
        "    y = w_loc;\n"
        "}\n"
    )
    client.notify(
        "textDocument/didOpen",
        {"textDocument": {"uri": struct_ren_uri, "languageId": "nsx", "version": 1, "text": struct_ren_txt}},
    )
    w_loc_pos = find_utf16_pos(struct_ren_txt, "w_loc", occurrence=1)
    s_ren_resp = client.request(
        "textDocument/rename",
        {"textDocument": {"uri": struct_ren_uri}, "position": w_loc_pos, "newName": "payload"},
    )
    assert "result" in s_ren_resp and struct_ren_uri in s_ren_resp["result"]["changes"], s_ren_resp

    # 4) Shared header republished with remaining owner's diagnostics when one standalone owner drops #include.
    cond_hdr = sa_dir / "shared_cond.nsxh"
    cond_hdr.write_text("#ifdef TRIGGER_BAD\n@\n#endif\n", encoding="utf-8")
    cond_hdr_uri = cond_hdr.resolve().as_uri()
    owner_b_uri = (sa_dir / "owner_b.nsx").resolve().as_uri()
    owner_a_uri = (sa_dir / "owner_a.nsx").resolve().as_uri()
    client.notify(
        "textDocument/didOpen",
        {
            "textDocument": {
                "uri": owner_b_uri,
                "languageId": "nsx",
                "version": 1,
                "text": '#include "shared_cond.nsxh"\ndeclare OwnB { output q; }\nmodule OwnB { q = 1\'b1; }\n',
            }
        },
    )
    client.notify(
        "textDocument/didOpen",
        {
            "textDocument": {
                "uri": owner_a_uri,
                "languageId": "nsx",
                "version": 1,
                "text": '#define TRIGGER_BAD 1\n#include "shared_cond.nsxh"\ndeclare OwnA { output q; }\nmodule OwnA { q = 1\'b0; }\n',
            }
        },
    )
    client.sync_barrier(owner_a_uri)
    assert client.latest_diagnostics.get(cond_hdr_uri), client.latest_diagnostics
    # Owner A drops the #include -> shared_cond.nsxh must immediately republish [] from remaining owner B!
    client.notify(
        "textDocument/didChange",
        {
            "textDocument": {"uri": owner_a_uri, "version": 2},
            "contentChanges": [{"text": "declare OwnA { output q; }\nmodule OwnA { q = 1'b0; }\n"}],
        },
    )
    client.sync_barrier(owner_a_uri)
    assert client.latest_diagnostics.get(cond_hdr_uri) == [], client.latest_diagnostics

    client.request("shutdown")
    client.notify("exit")
    assert client.close_and_wait() == 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--nsxd", type=Path, required=True, help="Path to compiled nsxd binary")
    parser.add_argument("--expected-version", default=None, help="Configured NSX_PACKAGE_VERSION")
    args = parser.parse_args()

    nsxd_bin = args.nsxd.resolve()
    assert nsxd_bin.is_file(), f"nsxd binary does not exist: {nsxd_bin}"
    expected_ver = resolve_expected_version(args.expected_version)

    with tempfile.TemporaryDirectory(prefix="nsxd_lsp_e2e_") as td:
        tmp_root = Path(td)
        test_cli_flags_and_unclean_exit(nsxd_bin, tmp_root, expected_ver)
        test_multifile_workspace_lsp_features(nsxd_bin, tmp_root, expected_ver)
        test_review_regressions_standalone_and_dep_sync(nsxd_bin, tmp_root)

    print("[OK] nsxd LSP 3.17 end-to-end tests passed.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
