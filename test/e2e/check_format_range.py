#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""End-to-end binary tests for `nsx fmt --lines` range formatting and NSXFormat edge cases (#157)."""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile


def invoke_nsx(nsx_bin: Path, cli_args: list[str], workdir: Path) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [str(nsx_bin), *cli_args],
        cwd=workdir,
        capture_output=True,
        text=True,
    )


def setup_project(
    base_dir: Path,
    pkg_name: str,
    files: dict[str, bytes],
    sources: list[str] | None = None,
    build_opts: list[str] | None = None,
) -> Path:
    proj = base_dir / pkg_name
    proj.mkdir(parents=True, exist_ok=True)
    src_list = sources if sources is not None else list(files.keys())
    src_items = ", ".join(f'"{s}"' for s in src_list)
    opt_line = ""
    if build_opts:
        opt_items = ", ".join(f'"{o}"' for o in build_opts)
        opt_line = f"options = [{opt_items}]\n"
    manifest = f'[package]\nname = "{pkg_name}"\n\n[build]\nsources = [{src_items}]\n{opt_line}'
    (proj / "nsx.toml").write_bytes(manifest.encode("utf-8"))
    for rel, raw_bytes in files.items():
        dest = proj / rel
        dest.parent.mkdir(parents=True, exist_ok=True)
        dest.write_bytes(raw_bytes)
    return proj


def verify_nested_range_and_crlf_byte_invariance(nsx_bin: Path, root: Path) -> None:
    # Lines 1..4 and 8..10 intentionally keep tabs, irregular spacing, trailing spaces,
    # and CRLF (\r\n) endings; only lines 5..7 are formatted inside module -> func -> if/else.
    prefix = (
        b"declare   Nested{\tinput  a[8],b[4];   output  y[8];  func_in do_work(); }\r\n"
        b"module  Nested {\r\n"
        b"\tfunc   do_work  {  /* ugly outer */   \r\n"
        b"  if(a==8'h9a){\r\n"
    )
    mid_messy = (
        b"y=8'{b,4'b0011};\n"
        b"}else{\n"
        b"y=a+8'd1; // inner note\n"
    )
    suffix = (
        b"  }\t// untouched outer end  \r\n"
        b"\t}\r\n"
        b"}   \r\n"
    )
    expected_mid = (
        b"            y = 8'{ b, 4'b0011 };\n"
        b"        } else {\n"
        b"            y = a + 8'd1; // inner note\n"
    )
    proj = setup_project(root, "nested_crlf", {"src/nested.nsl": prefix + mid_messy + suffix})
    target = proj / "src/nested.nsl"

    chk1 = invoke_nsx(nsx_bin, ["fmt", "--check", "--lines", "5:7"], proj)
    assert chk1.returncode == 1 and "src/nested.nsl" in chk1.stdout, chk1.stderr
    assert target.read_bytes() == prefix + mid_messy + suffix

    res1 = invoke_nsx(nsx_bin, ["fmt", "--lines", "5:7"], proj)
    assert res1.returncode == 0, res1.stderr
    after_bytes = target.read_bytes()
    assert after_bytes == prefix + expected_mid + suffix

    # Second pass on already-formatted range [5, 7] must report clean (exit 0) and keep mtime/bytes
    chk2 = invoke_nsx(nsx_bin, ["fmt", "--check", "--lines=5:7", "src/nested.nsl"], proj)
    assert chk2.returncode == 0 and chk2.stdout == "", f"rc={chk2.returncode} out={chk2.stdout}"
    mtime_before = target.stat().st_mtime_ns
    res2 = invoke_nsx(nsx_bin, ["fmt", "--lines=5:7", "src/nested.nsl"], proj)
    assert res2.returncode == 0 and target.read_bytes() == after_bytes
    assert target.stat().st_mtime_ns == mtime_before


def verify_single_line_expansion_and_multi_file_selection(nsx_bin: Path, root: Path) -> None:
    untouched_other = b"declare Other{output q;}\nmodule Other{q=1'b1;}\n"
    before = b"declare M{input c;output y[4];}\nmodule M{\n"
    packed = b"reg r[4]=4'd0;if(c){r:=4'd1;y=r;}else{y=4'd2;}\n"
    after = b"// untouched tail   \n}\n"
    proj = setup_project(
        root,
        "multi_expand",
        {
            "src/other.nsl": untouched_other,
            "src/target.nsl": before + packed + after,
        },
    )

    # Multi-file project without specifying FILE for --lines must fail with exit 2
    missing_file = invoke_nsx(nsx_bin, ["fmt", "--lines", "3:3"], proj)
    assert missing_file.returncode == 2 and missing_file.stderr.strip()

    # Format only line 3 of src/target.nsl (expands into lines 3..9); src/other.nsl stays untouched
    ok = invoke_nsx(nsx_bin, ["fmt", "--lines", "3:3", "src/target.nsl"], proj)
    assert ok.returncode == 0, ok.stderr
    assert (proj / "src/other.nsl").read_bytes() == untouched_other

    expected_expanded = (
        b"    reg r[4] = 4'd0;\n"
        b"    if (c) {\n"
        b"        r := 4'd1;\n"
        b"        y = r;\n"
        b"    } else {\n"
        b"        y = 4'd2;\n"
        b"    }\n"
    )
    expanded_doc = before + expected_expanded + after
    assert (proj / "src/target.nsl").read_bytes() == expanded_doc

    # Re-checking expanded range [3, 9] and inner sub-range [4, 6] from subdirectory src/
    sub_chk = invoke_nsx(nsx_bin, ["fmt", "--check", "--lines", "3:9", "target.nsl"], proj / "src")
    assert sub_chk.returncode == 0, sub_chk.stderr
    inner_chk = invoke_nsx(nsx_bin, ["fmt", "--check", "--lines", "4:6", "target.nsl"], proj / "src")
    assert inner_chk.returncode == 0, inner_chk.stderr

    # Canonical CWD identity must win over manifest-relative name collision ("main.nsl" vs "src/main.nsl")
    root_raw = b"declare RootMod{output y;}\nmodule RootMod{y=1'b0;}\n"
    sub_raw = b"declare SubMod{output y;}\nmodule SubMod{y=1'b1;}\n"
    ambig = setup_project(
        root,
        "cwd_precedence",
        {"main.nsl": root_raw, "src/main.nsl": sub_raw},
        sources=["main.nsl", "src/main.nsl"],
    )
    cwd_run = invoke_nsx(nsx_bin, ["fmt", "--lines", "1:2", "main.nsl"], ambig / "src")
    assert cwd_run.returncode == 0, cwd_run.stderr
    assert (ambig / "main.nsl").read_bytes() == root_raw
    assert (ambig / "src/main.nsl").read_bytes() != sub_raw


def verify_boundaries_clamping_straddling_and_cli_errors(nsx_bin: Path, root: Path) -> None:
    empty_proj = setup_project(root, "empty_doc", {"src/empty.nsl": b""})
    assert invoke_nsx(nsx_bin, ["fmt", "--lines", "1:5"], empty_proj).returncode == 0
    assert (empty_proj / "src/empty.nsl").read_bytes() == b""

    sample = b"declare B{input a;output y;}\nmodule B{\ny=a;\n}\n"
    proj = setup_project(root, "bounds", {"src/b.nsl": sample})
    b_path = proj / "src/b.nsl"

    # Malformed CLI options must fail with exit code 2
    for bad_args in (
        ["fmt", ""],
        ["fmt", "--lines", "1:1", ""],
        ["fmt", "--unknown-flag"],
        ["fmt", "--lines"],
        ["fmt", "--lines", "abc"],
        ["fmt", "--lines", "1:2:3"],
        ["fmt", "src/b.nsl"],
        ["fmt", "--lines", "1:2", "src/not_in_manifest.nsl"],
    ):
        bad = invoke_nsx(nsx_bin, bad_args, proj)
        assert bad.returncode == 2 and bad.stderr.strip(), f"args={bad_args} rc={bad.returncode}"

    # Inverted or completely out-of-bounds line ranges are clean no-ops
    for noop_range in ("3:2", "0:0", "-4:-1", "5:10"):
        res = invoke_nsx(nsx_bin, ["fmt", "--lines", noop_range], proj)
        assert res.returncode == 0, res.stderr
        assert b_path.read_bytes() == sample

    # Partial overlap [-3, 2] clamps to [1, 2] while preserving lines 3..4 and trailing newline
    assert invoke_nsx(nsx_bin, ["fmt", "--lines", "-3:2"], proj).returncode == 0
    assert b_path.read_bytes() == (
        b"declare B {\n"
        b"    input a;\n"
        b"    output y;\n"
        b"}\n"
        b"module B {\n"
        b"y=a;\n"
        b"}\n"
    )

    # Partial overlap [6, 99] on updated 7-line file clamps to [6, 7]
    assert invoke_nsx(nsx_bin, ["fmt", "--lines", "6:99"], proj).returncode == 0
    assert b_path.read_bytes() == (
        b"declare B {\n"
        b"    input a;\n"
        b"    output y;\n"
        b"}\n"
        b"module B {\n"
        b"    y = a;\n"
        b"}\n"
    )

    # Multi-line block comment & backslash-continued #define straddling range boundaries
    straddle_raw = (
        b"declare S { output y[8]; }\n"
        b"module S {\n"
        b"  wire a[8], b[8];\n"
        b"  a=8'd1; /* multi-line comment head\n"
        b"     comment tail */ b=8'd2;\n"
        b"  #define ADD1(x) \\\n"
        b"    ((x)+8'd1)\n"
        b"  y=ADD1(b);\n"
        b"}\n"
    )
    s_proj = setup_project(root, "straddle", {"src/s.nsl": straddle_raw})
    s_path = s_proj / "src/s.nsl"
    assert invoke_nsx(nsx_bin, ["fmt", "--lines", "5:6"], s_proj).returncode == 0
    expected_straddle = (
        b"declare S { output y[8]; }\n"
        b"module S {\n"
        b"  wire a[8], b[8];\n"
        b"  a=8'd1; /* multi-line comment head\n"
        b"     comment tail */ b = 8'd2;\n"
        b"#define ADD1(x) \\\n"
        b"    ((x)+8'd1)\n"
        b"  y=ADD1(b);\n"
        b"}\n"
    )
    assert s_path.read_bytes() == expected_straddle
    assert invoke_nsx(nsx_bin, ["fmt", "--check", "--lines", "5:6"], s_proj).returncode == 0

    # Blank line terminating a trailing backslash-continuation directive must be preserved
    cont_blank_raw = (
        b"#define UNUSED \\\n"
        b"   \n"
        b"declare ContM { output y; }\n"
        b"module ContM {\n"
        b"  y=1'b0; /* c1 */ /* c2 */ /* c3 */\n"
        b"}\n"
    )
    cb_proj = setup_project(root, "cont_blank", {"src/cb.nsl": cont_blank_raw})
    cb_path = cb_proj / "src/cb.nsl"
    assert invoke_nsx(nsx_bin, ["fmt", "--lines", "2:2"], cb_proj).returncode == 0
    assert cb_path.read_bytes().startswith(b"#define UNUSED \\\n\ndeclare ContM")
    assert invoke_nsx(nsx_bin, ["fmt", "--lines", "2:2"], cb_proj).returncode == 0
    assert invoke_nsx(nsx_bin, ["fmt"], cb_proj).returncode == 0
    assert b"#define UNUSED \\\n\ndeclare ContM {\n" in cb_path.read_bytes()
    assert b"y = 1'b0; /* c1 */ /* c2 */ /* c3 */\n" in cb_path.read_bytes()
    assert invoke_nsx(nsx_bin, ["fmt", "--check"], cb_proj).returncode == 0


def verify_comments_preprocessor_and_long_expressions(nsx_bin: Path, root: Path) -> None:
    edge_src = (
        b"#include \"defs.nh\"\n"
        b"#define MAKE_MASK(w) /* keep\\\n"
        b"  multiline comment in macro */ \\\n"
        b"  ((w) + 8'h01)\n"
        b"struct Pair { hi[4]; lo[4]; }; /* end struct */\n"
        b"declare Edge { param_int W = 4; input a[8], sel, s1; output y[8], z[8]; }\n"
        b"module Edge {\n"
        b"#ifdef USE_ALT\n"
        b"if (sel) { /* then open */\n"
        b"y = { W'h3, 4'b0011 }; /* stmt end */\n"
        b"} // end then\n"
        b"else if (s1) {\n"
        b"y = 0x9a;\n"
        b"} /* end else-if */\n"
        b"else {\n"
        b"y = 8'(a[3:0]) ^ 8#(a[3:0]) ^ MAKE_MASK(a);\n"
        b"} /* end else */\n"
        b"#else\n"
        b"y = a;\n"
        b"#endif\n"
        b"z =\n"
        b"#ifdef INVERT_OUT\n"
        b"a\n"
        b"#else\n"
        b"-a\n"
        b"#endif\n"
        b";\n"
        b"} // end module\n"
    )
    expr_src = (
        b"declare ExprMod {\n"
        b"    input s0, s1, s2;\n"
        b"    input byte0[4], byte1[4], byte2[4], byte3[4], byte4[4], byte5[4], byte6[4], byte7[4];\n"
        b"    output wide_out[64], mux_out[8], sel_out[4], logic_out[8], cond_out[8];\n"
        b"}\n"
        b"module ExprMod {\n"
        b"    wire hi[4], lo[4];\n"
        b"    .{\n"
        b"    hi,\n"
        b"    lo\n"
        b"    } = { byte0, byte1 };\n"
        b"    wide_out = { byte0, byte1, byte2, byte3, byte4, byte5, byte6, byte7, byte0, byte1, byte2, byte3, byte4, byte5, byte6, byte7 };\n"
        b"    mux_out = if (s0) { byte0[3:0], byte1[3:0] } else if (s1) (if (s2) { byte2[3:0], byte3[3:0] } else { byte4[3:0], byte5[3:0] }) else { byte6[3:0], byte7[3:0] };\n"
        b"    sel_out = if (s0) byte0 else if (s1) byte1 else if (s2) byte2 else if (s0) byte3 else if (s1) byte4 else byte5;\n"
        b"    logic_out = ({ byte0[3:0], byte1[3:0] } ^ { byte2[3:0], byte3[3:0] }) | ({ byte4[3:0], byte5[3:0] } & { byte6[3:0], byte7[3:0] }) | { hi, lo };\n"
        b"    cond_out = if (s0) { hi, lo } else { lo, hi };\n"
        b"}\n"
    )
    proj = setup_project(
        root,
        "edge_and_expr",
        {
            "src/defs.nh": b"#define USE_ALT 1\n",
            "src/edge.nsl": edge_src,
            "src/expr.nsl": expr_src,
        },
        sources=["src/edge.nsl", "src/expr.nsl"],
        build_opts=["--compat", "nsl"],
    )

    # Range-format lines 12..15 of src/expr.nsl first and verify range idempotence
    r_fmt = invoke_nsx(nsx_bin, ["fmt", "--lines", "12:15", "src/expr.nsl"], proj)
    assert r_fmt.returncode == 0, r_fmt.stderr
    partial_expr = (proj / "src/expr.nsl").read_text(encoding="utf-8")
    adj_end = 15 + (len(partial_expr.splitlines()) - len(expr_src.decode("utf-8").splitlines()))
    r_chk = invoke_nsx(nsx_bin, ["fmt", "--check", "--lines", f"12:{adj_end}", "src/expr.nsl"], proj)
    assert r_chk.returncode == 0, r_chk.stderr

    # Full `nsx fmt` across both files and verify second-pass `--check` idempotence
    full_fmt = invoke_nsx(nsx_bin, ["fmt"], proj)
    assert full_fmt.returncode == 0, full_fmt.stderr
    full_chk = invoke_nsx(nsx_bin, ["fmt", "--check"], proj)
    assert full_chk.returncode == 0 and full_chk.stdout == "", full_chk.stderr

    edge_out = (proj / "src/edge.nsl").read_text(encoding="utf-8")
    ordered_edge_tokens = [
        '#include "defs.nh"',
        "#define MAKE_MASK(w)",
        "}; /* end struct */",
        "if (sel) { /* then open */",
        "y = { W'h3, 4'b0011 }; /* stmt end */",
        "} // end then\n    else if (s1) {",
        "y = 0x9a;",
        "} /* end else-if */\n    else {",
        "} /* end else */",
        "#else\n        -a\n#endif",
        "} // end module",
    ]
    cursor = 0
    for snippet in ordered_edge_tokens:
        found = edge_out.find(snippet, cursor)
        assert found != -1, f"missing or out-of-order snippet {snippet!r} in:\n{edge_out}"
        cursor = found + 1

    expr_out = (proj / "src/expr.nsl").read_text(encoding="utf-8")
    for snippet in (
        "    .{\n        hi,\n        lo\n    } = { byte0, byte1 };",
        "wide_out = {",
        "\n        byte",
        "mux_out = if (s0) { byte0[3 : 0], byte1[3 : 0] }",
        "\n        else",
        "logic_out = ({ byte0[3 : 0], byte1[3 : 0] }",
        "cond_out = if (s0) { hi, lo } else { lo, hi };",
    ):
        assert snippet in expr_out, f"missing snippet {snippet!r} in:\n{expr_out}"
    for line in expr_out.splitlines():
        assert len(line) <= 100, f"soft-wrapped line exceeded 100 cols ({len(line)}): {line}"

    # Full-file range 1:999 on fresh unformatted copies must match `nsx fmt` byte-for-byte
    fresh_range_proj = setup_project(
        root,
        "fresh_full_range",
        {
            "src/defs.nh": b"#define USE_ALT 1\n",
            "src/edge.nsl": edge_src,
            "src/expr.nsl": expr_src,
        },
        sources=["src/edge.nsl", "src/expr.nsl"],
        build_opts=["--compat", "nsl"],
    )
    assert invoke_nsx(nsx_bin, ["fmt", "--lines", "1:999", "src/edge.nsl"], fresh_range_proj).returncode == 0
    assert invoke_nsx(nsx_bin, ["fmt", "--lines", "1:999", "src/expr.nsl"], fresh_range_proj).returncode == 0
    assert (fresh_range_proj / "src/edge.nsl").read_bytes() == (proj / "src/edge.nsl").read_bytes()
    assert (fresh_range_proj / "src/expr.nsl").read_bytes() == (proj / "src/expr.nsl").read_bytes()
    assert invoke_nsx(nsx_bin, ["fmt", "--check", "--lines", "1:999", "src/edge.nsl"], proj).returncode == 0
    assert invoke_nsx(nsx_bin, ["fmt", "--check", "--lines", "1:999", "src/expr.nsl"], proj).returncode == 0


def verify_build_only_and_missing_test_hint(nsx_bin: Path, root: Path) -> None:
    proj = root / "build_only_pkg"
    (proj / "src").mkdir(parents=True, exist_ok=True)
    (proj / "nsx.toml").write_text(
        '[package]\nname = "build_only_pkg"\n\n'
        '[build]\nsources = ["src/rtl.nsx"]\n\n'
        '[test]\nsources = ["tests/tb_not_created_yet.nsx"]\n',
        encoding="utf-8",
    )
    messy_rtl = b"declare Rtl{input a;output y;}\nmodule Rtl{y=a;}\n"
    rtl_path = proj / "src/rtl.nsx"
    rtl_path.write_bytes(messy_rtl)

    # Default `nsx fmt` exits with 2 when `[test].sources` is missing, with actionable hint
    default_fail = invoke_nsx(nsx_bin, ["fmt"], proj)
    assert default_fail.returncode == 2
    assert "--build-only" in default_fail.stderr, default_fail.stderr

    # `--build-only` formats and checks `[build].sources` without requiring `[test].sources`
    chk_dirty = invoke_nsx(nsx_bin, ["fmt", "--check", "--build-only"], proj)
    assert chk_dirty.returncode == 1 and "src/rtl.nsx" in chk_dirty.stdout
    fmt_ok = invoke_nsx(nsx_bin, ["fmt", "--build-only"], proj)
    assert fmt_ok.returncode == 0, fmt_ok.stderr
    assert rtl_path.read_bytes() != messy_rtl
    chk_clean = invoke_nsx(nsx_bin, ["fmt", "--check", "--build-only"], proj)
    assert chk_clean.returncode == 0 and chk_clean.stdout == ""

    # When `[test].sources` exists and is unformatted, `--build-only` leaves it untouched
    (proj / "tests").mkdir(parents=True, exist_ok=True)
    messy_tb = b"declare Tb simulation{}\nmodule Tb{_init{_finish(\"ok\");}}\n"
    tb_path = proj / "tests/tb_not_created_yet.nsx"
    tb_path.write_bytes(messy_tb)
    assert invoke_nsx(nsx_bin, ["fmt", "--check", "--build-only"], proj).returncode == 0
    assert invoke_nsx(nsx_bin, ["fmt", "--build-only"], proj).returncode == 0
    assert tb_path.read_bytes() == messy_tb
    assert invoke_nsx(nsx_bin, ["fmt", "--check"], proj).returncode == 1


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--nsx", type=Path, required=True, help="Path to built nsx binary")
    args = ap.parse_args()

    nsx_bin = args.nsx.resolve()
    assert nsx_bin.is_file(), f"nsx binary not found: {nsx_bin}"

    with tempfile.TemporaryDirectory(prefix="nsx_fmt_range_e2e_") as tmp:
        root = Path(tmp)
        verify_nested_range_and_crlf_byte_invariance(nsx_bin, root)
        verify_single_line_expansion_and_multi_file_selection(nsx_bin, root)
        verify_boundaries_clamping_straddling_and_cli_errors(nsx_bin, root)
        verify_comments_preprocessor_and_long_expressions(nsx_bin, root)
        verify_build_only_and_missing_test_hint(nsx_bin, root)

    print("[fmt-range-e2e] all E2E range-formatting checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
