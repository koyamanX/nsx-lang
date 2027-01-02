#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""End-to-end binary verification suite for NSX Diagnostic 1.0 (#154)."""
import argparse
import json
from pathlib import Path
import subprocess
import sys
import tempfile

EXPECTED_DIAG_KEYS = {
    "schema_version",
    "severity",
    "code",
    "stage",
    "req_id",
    "file",
    "line",
    "column",
    "end_line",
    "end_column",
    "reason",
    "fixits",
}

EXPECTED_FIXIT_KEYS = {
    "file",
    "line",
    "column",
    "end_line",
    "end_column",
    "replacement",
    "description",
}


def invoke_tool(argv: list[str], workdir: Path) -> subprocess.CompletedProcess[str]:
    return subprocess.run(argv, cwd=workdir, capture_output=True, text=True)


def load_and_validate_diag_json(json_path: Path) -> list[dict]:
    assert json_path.is_file(), f"missing diagnostics JSON output: {json_path}"
    payload = json.loads(json_path.read_text(encoding="utf-8"))
    assert isinstance(payload, list), f"top-level JSON must remain array, got {type(payload)}"
    for entry in payload:
        assert isinstance(entry, dict), f"diagnostic item must be object: {entry!r}"
        assert EXPECTED_DIAG_KEYS <= entry.keys(), f"missing Diagnostic 1.0 keys in {entry!r}"
        assert entry["schema_version"] == "1.0", entry
        assert entry["severity"] in ("error", "warning", "info", "hint"), entry
        assert isinstance(entry["line"], int) and entry["line"] >= 1, entry
        assert isinstance(entry["column"], int) and entry["column"] >= 1, entry
        assert isinstance(entry["end_line"], int) and entry["end_line"] >= entry["line"], entry
        if entry["end_line"] == entry["line"]:
            assert entry["end_column"] >= entry["column"], entry
        assert isinstance(entry["fixits"], list), entry
        for fx in entry["fixits"]:
            assert EXPECTED_FIXIT_KEYS <= fx.keys(), f"missing FixItEdit keys in {fx!r}"
    return payload


def apply_single_line_fixit(source_text: str, fixit: dict) -> str:
    lines = source_text.splitlines(keepends=True)
    assert fixit["line"] == fixit["end_line"], fixit
    idx = fixit["line"] - 1
    orig = lines[idx]
    c0 = fixit["column"] - 1
    c1 = fixit["end_column"] - 1
    lines[idx] = orig[:c0] + fixit["replacement"] + orig[c1:]
    return "".join(lines)


def verify_non_fatal_severities(nsxc: Path, workdir: Path) -> None:
    src = workdir / "pragmas.nsx"
    diag_json = workdir / "pragmas.diag.json"
    src.write_text(
        "#pragma nsx warning review clock crossing\n"
        "  #pragma nsx info elaborated under strict mode\n"
        "#pragma nsx hint parameterize bus width\n"
        "declare PassThrough { input a[4]; output y[4]; }\n"
        "module PassThrough { y = a; }\n",
        encoding="utf-8",
        newline="\n",
    )
    proc = invoke_tool(
        [str(nsxc), "--check", "--diagnostics-json", str(diag_json), str(src)],
        workdir,
    )
    assert proc.returncode == 0, f"non-error severities must exit 0:\n{proc.stderr}"
    items = load_and_validate_diag_json(diag_json)
    assert [d["severity"] for d in items] == ["warning", "info", "hint"], items
    assert [d["code"] for d in items] == ["W1010", "I1010", "H1010"], items
    assert items[0]["column"] == 1 and items[0]["end_column"] == 42, items[0]
    assert items[1]["column"] == 3 and items[1]["end_column"] == 48, items[1]
    assert "warning [W1010]: review clock crossing" in proc.stderr, proc.stderr
    assert "info [I1010]: elaborated under strict mode" in proc.stderr, proc.stderr
    assert "hint [H1010]: parameterize bus width" in proc.stderr, proc.stderr
    assert " 2 |   #pragma nsx info elaborated under strict mode\n" in proc.stderr
    assert "   |   ^~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~\n" in proc.stderr

    # Clean source must still emit empty JSON array [] and zero stderr.
    clean = workdir / "clean.nsx"
    clean_json = workdir / "clean.diag.json"
    clean.write_text(
        "declare Clean { input x; output y; }\nmodule Clean { y = x; }\n",
        encoding="utf-8",
        newline="\n",
    )
    ok_proc = invoke_tool(
        [str(nsxc), "--check", "--diagnostics-json", str(clean_json), str(clean)],
        workdir,
    )
    assert ok_proc.returncode == 0 and ok_proc.stderr == "", ok_proc.stderr
    assert load_and_validate_diag_json(clean_json) == []


def verify_lexer_spans_remap_and_replace_fixit(nsxc: Path, workdir: Path) -> None:
    (workdir / "defs.nsxh").write_text(
        "#define W 8\n// second header line\n// third header line\n",
        encoding="utf-8",
        newline="\n",
    )
    bad_lex = workdir / "bad_lex.nsx"
    lex_json = workdir / "bad_lex.diag.json"
    bad_src_text = (
        '#include "defs.nsxh"\n'
        "declare BadLex {\n"
        "  input bad__sig[W];\n"
        "  output y[W];\n"
        "}\n"
        "module BadLex { y = 8'd0; }\n"
    )
    bad_lex.write_text(bad_src_text, encoding="utf-8", newline="\n")

    proc = invoke_tool(
        [
            str(nsxc),
            "-I",
            str(workdir),
            "--check",
            "--diagnostics-json",
            str(lex_json),
            str(bad_lex),
        ],
        workdir,
    )
    assert proc.returncode != 0, "expected lexical error exit"
    items = load_and_validate_diag_json(lex_json)
    e1003 = next((d for d in items if d["code"] == "E1003"), None)
    assert e1003 is not None, items
    assert e1003["req_id"] == "NSX-1.1-005", e1003
    assert e1003["line"] == 3 and e1003["end_line"] == 3, e1003
    assert e1003["column"] == 9 and e1003["end_column"] == 17, e1003
    assert len(e1003["fixits"]) == 1, e1003
    fx = e1003["fixits"][0]
    assert (fx["line"], fx["column"], fx["end_line"], fx["end_column"]) == (3, 9, 3, 17), fx
    assert fx["replacement"] == "bad_sig" and fx["description"], fx
    assert "(NSX-1.1-005)" in proc.stderr, proc.stderr
    assert " 3 |   input bad__sig[W];\n   |         ^~~~~~~~\n" in proc.stderr, proc.stderr
    assert '= fix-it: replace consecutive \'__\' with \'_\' (3:9-3:17): "bad_sig"' in proc.stderr

    # Self-repair E2E check: apply FixItEdit::replace and verify nsxc --check passes!
    repaired_lex = workdir / "repaired_lex.nsx"
    repaired_lex.write_text(apply_single_line_fixit(bad_src_text, fx), encoding="utf-8", newline="\n")
    fixed_proc = invoke_tool([str(nsxc), "-I", str(workdir), "--check", str(repaired_lex)], workdir)
    assert fixed_proc.returncode == 0, f"repaired lex source failed:\n{fixed_proc.stderr}"


def verify_parser_sema_and_nsx_fmt_rich_output(nsx: Path, nsxc: Path, workdir: Path) -> None:
    # 1. Missing semicolon -> NSX-1.1-013 + zero-width insertion FixItEdit + self-repair!
    semi_src = (
        "declare SemiMod { input a; output y; }\n"
        "module SemiMod {\n"
        "  y = a\n"
        "}\n"
    )
    semi_file = workdir / "missing_semi.nsx"
    semi_json = workdir / "missing_semi.diag.json"
    semi_file.write_text(semi_src, encoding="utf-8", newline="\n")
    p_semi = invoke_tool(
        [str(nsxc), "--check", "--diagnostics-json", str(semi_json), str(semi_file)],
        workdir,
    )
    assert p_semi.returncode != 0
    semi_diags = load_and_validate_diag_json(semi_json)
    assert semi_diags[0]["code"] == "E2001" and semi_diags[0]["req_id"] == "NSX-1.1-013"
    assert len(semi_diags[0]["fixits"]) == 1
    ins_fx = semi_diags[0]["fixits"][0]
    assert (ins_fx["line"], ins_fx["column"], ins_fx["end_line"], ins_fx["end_column"]) == (3, 8, 3, 8)
    assert ins_fx["replacement"] == ";"
    assert '= fix-it: insert \';\' at end of statement (3:8-3:8): ";"' in p_semi.stderr

    repaired_semi = workdir / "repaired_semi.nsx"
    repaired_semi.write_text(apply_single_line_fixit(semi_src, ins_fx), encoding="utf-8", newline="\n")
    assert invoke_tool([str(nsxc), "--check", str(repaired_semi)], workdir).returncode == 0

    # 2. Reserved keyword span + Sema negative bitwidth span & multi-driver req_id
    kw_file = workdir / "bad_kw.nsx"
    kw_json = workdir / "bad_kw.diag.json"
    kw_file.write_text("declare K { input while; }\n", encoding="utf-8", newline="\n")
    p_kw = invoke_tool(
        [str(nsxc), "--check", "--diagnostics-json", str(kw_json), str(kw_file)],
        workdir,
    )
    kw_diags = load_and_validate_diag_json(kw_json)
    assert kw_diags[0]["code"] == "E2002" and kw_diags[0]["req_id"] == "NSX-A.2-004"
    assert kw_diags[0]["column"] == 19 and kw_diags[0]["end_column"] == 24
    assert "   |                   ^~~~~\n" in p_kw.stderr, p_kw.stderr

    sema_file = workdir / "bad_sema.nsx"
    sema_json = workdir / "bad_sema.diag.json"
    sema_file.write_text(
        "declare S { input a[-4]; output y; }\nmodule S { y = 1'b0; y = 1'b1; }\n",
        encoding="utf-8",
        newline="\n",
    )
    p_sema = invoke_tool(
        [str(nsxc), "--check", "--diagnostics-json", str(sema_json), str(sema_file)],
        workdir,
    )
    sema_diags = load_and_validate_diag_json(sema_json)
    assert sema_diags[0]["code"] == "E4010"
    assert (sema_diags[0]["column"], sema_diags[0]["end_column"]) == (21, 23)
    assert "   |                     ^~\n" in p_sema.stderr, p_sema.stderr
    assert any(d["code"] == "E4031" and d["req_id"] == "NSX-5.3-017" for d in sema_diags)

    # 3. `nsx fmt --check` rich stderr diagnostic formatting
    fmt_proj = workdir / "fmt_err_proj"
    (fmt_proj / "src").mkdir(parents=True)
    (fmt_proj / "nsx.toml").write_text(
        '[package]\nname = "fmt_err"\n[build]\nsources = ["src/broken.nsx"]\n',
        encoding="utf-8",
        newline="\n",
    )
    (fmt_proj / "src" / "broken.nsx").write_text(semi_src, encoding="utf-8", newline="\n")
    p_fmt = invoke_tool([str(nsx), "fmt", "--check"], fmt_proj)
    assert p_fmt.returncode == 2, p_fmt.returncode
    assert "(NSX-1.1-013)" in p_fmt.stderr and "fix-it:" in p_fmt.stderr, p_fmt.stderr


def verify_max_error_flood_cap(nsxc: Path, workdir: Path) -> None:
    flood_lines = ["declare Flood {"]
    for idx in range(135):
        flood_lines.append(f"  input sig__{idx};")
    flood_lines.append("}")
    flood_file = workdir / "flood.nsx"
    flood_json = workdir / "flood.diag.json"
    flood_file.write_text("\n".join(flood_lines) + "\n", encoding="utf-8", newline="\n")

    proc = invoke_tool(
        [str(nsxc), "--check", "--diagnostics-json", str(flood_json), str(flood_file)],
        workdir,
    )
    assert proc.returncode != 0
    items = load_and_validate_diag_json(flood_json)
    assert len(items) == 100, f"expected maxErrors=100 cap, got {len(items)}"
    assert "sig__0" in items[0]["reason"] and "sig__99" in items[99]["reason"]
    assert "error limit reached (100 errors)" in proc.stderr, proc.stderr


def run_suite() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    repo_root = Path(__file__).resolve().parents[2]
    ap.add_argument("--nsx", type=Path, default=repo_root / "build" / "nsx")
    ap.add_argument("--nsxc", type=Path, default=repo_root / "build" / "nsxc")
    opts = ap.parse_args()

    with tempfile.TemporaryDirectory(prefix="nsx_diag10_e2e_") as td:
        workdir = Path(td)
        verify_non_fatal_severities(opts.nsxc, workdir)
        verify_lexer_spans_remap_and_replace_fixit(opts.nsxc, workdir)
        verify_parser_sema_and_nsx_fmt_rich_output(opts.nsx, opts.nsxc, workdir)
        verify_max_error_flood_cap(opts.nsxc, workdir)

    print("nsx_diagnostic_1_0_e2e: all E2E binary checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(run_suite())
