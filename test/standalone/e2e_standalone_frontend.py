#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""End-to-end binary verification of nsx-frontend-standalone (and optional nsxc parity)."""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import subprocess
import sys
import tempfile


def run_cli(cmd: list[str]) -> subprocess.CompletedProcess[str]:
    return subprocess.run(cmd, capture_output=True, text=True)


def check_wide_apint_and_struct_e2e(
    primary_bin: Path,
    ref_nsxc: Path | None,
    work_dir: Path,
    *,
    has_program_ir_flag: bool,
) -> None:
    src = """\
struct WidePacket {
    hi[72];
    mid[80];
    lo[48];
};
declare WideArith {
    param_int W128 = 128;
    param_int W192 = 192;
    input din[256];
    output dout[256];
    output pktOut[200];
}
module WideArith {
    WidePacket reg pkt = {
        72'h123456789ABCDEF012,
        80'hFEDCBA9876543210ABCD,
        48'h112233445566
    };
    reg rHex192[192] = W192'hFEDCBA98765432100123456789ABCDEF1122334455667788;
    reg rDec128[128] = W128'd340282366920938463463374607431768211455;
    reg rBin[12] = 12'b1011_0011_1001;
    reg rOct[12] = 12'o5471;
    reg rTopZ[16] = 16'bz1010;
    reg rNegDiv[32] = (-1000 / 7);
    reg rNegRem[32] = (-1000 % 7);
    reg rShl[128] = (1 << 100);
    reg rShr[32] = ((1 << 20) >> 12);
    reg rWide513[513] = 513'h1F0000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000007;
    dout = din ^ { rDec128, rShl } ^ 256'(rHex192) ^ 256#(rNegDiv) ^ 256#(rNegRem) ^
           256'({ rBin, rOct }) ^ 256'(rTopZ) ^ 256'(rShr) ^ rWide513[255:0];
    pktOut = pkt;
}
"""
    nsx_file = work_dir / "wide_arith.nsx"
    nsx_file.write_text(src, encoding="utf-8")
    st_core = work_dir / "wide.primary.core.json"
    st_prog = work_dir / "wide.primary.prog.json"
    st_diag = work_dir / "wide.primary.diag.json"

    cmd = [
        str(primary_bin),
        "--check",
        "--emit-core-ir",
        str(st_core),
        "--diagnostics-json",
        str(st_diag),
    ]
    if has_program_ir_flag:
        cmd.extend(["--emit-program-core-ir", str(st_prog)])
    cmd.append(str(nsx_file))

    res = run_cli(cmd)
    assert res.returncode == 0, f"wide_arith failed: {res.stderr}"
    assert json.loads(st_diag.read_text(encoding="utf-8")) == []

    core = json.loads(st_core.read_text(encoding="utf-8"))
    regs = {r["name"]: r for r in core["registers"]}
    assert regs["pkt__m__hi"]["init_hex"] == "123456789ABCDEF012"
    assert regs["pkt__m__mid"]["init_hex"] == "FEDCBA9876543210ABCD"
    assert regs["pkt__m__lo"]["init_hex"] == "112233445566"
    assert (
        regs["rHex192"]["init_hex"]
        == "FEDCBA98765432100123456789ABCDEF1122334455667788"
    )
    assert regs["rDec128"]["init_hex"] == "FFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFF"
    assert regs["rBin"]["init_hex"] == "B39"
    assert regs["rOct"]["init_hex"] == "B39"
    assert regs["rTopZ"]["init_has_z"] is True
    assert regs["rTopZ"]["init_z_mask_hex"] == "FFF0"
    assert regs["rTopZ"]["init_hex"] == "A"
    assert regs["rNegDiv"]["init_hex"] == "FFFFFF72"
    assert regs["rNegRem"]["init_hex"] == "FFFFFFFA"
    assert regs["rShl"]["init_hex"] == "10000000000000000000000000"
    assert regs["rShr"]["init_hex"] == "100"
    assert (
        regs["rWide513"]["init_hex"]
        == "1F000000000000000000000000000000000000000000000000000000000000000"
        "0000000000000000000000000000000000000000000000000000000000000007"
    )

    if has_program_ir_flag:
        prog = json.loads(st_prog.read_text(encoding="utf-8"))
        assert len(prog["modules"]) == 1
        assert prog["modules"][0]["module"] == "WideArith"

    if ref_nsxc is not None:
        ref_core = work_dir / "wide.nsxc.core.json"
        ref_res = run_cli(
            [
                str(ref_nsxc),
                "--check",
                "--emit-core-ir",
                str(ref_core),
                str(nsx_file),
            ]
        )
        assert ref_res.returncode == 0, f"nsxc wide_arith failed: {ref_res.stderr}"
        assert st_core.read_text(encoding="utf-8") == ref_core.read_text(
            encoding="utf-8"
        )


def check_ieee754_real_folding_e2e(
    primary_bin: Path,
    ref_nsxc: Path | None,
    work_dir: Path,
) -> None:
    src = """\
struct Fp32 { sign[1]; exp[8]; frac[23]; };
struct Fp64 { sign[1]; exp[11]; frac[52]; };
declare RealFold {
    output y32[32];
    output y64[64];
}
module RealFold {
    Fp32 reg rFloat = (1.5 + 0.75);
    Fp64 reg rDouble = (-1.5 * _sqrt(4.0));
    Fp64 reg rLogPow = (_pow(2.0, 3.0) + _log10(1000.0));
    Fp64 reg rWideReal = _real(1 << 64);
    Fp64 reg rNegIntReal = _real(-42);
    y32 = rFloat;
    y64 = rDouble ^ rLogPow ^ rWideReal ^ rNegIntReal;
}
"""
    nsx_file = work_dir / "real_fold.nsx"
    nsx_file.write_text(src, encoding="utf-8")
    st_core = work_dir / "real.primary.core.json"

    res = run_cli(
        [str(primary_bin), "--check", "--emit-core-ir", str(st_core), str(nsx_file)]
    )
    assert res.returncode == 0, f"real_fold failed: {res.stderr}"
    core = json.loads(st_core.read_text(encoding="utf-8"))
    regs = {r["name"]: r for r in core["registers"]}
    assert regs["rFloat__m__sign"]["init_hex"] == "0"
    assert regs["rFloat__m__exp"]["init_hex"] == "80"
    assert regs["rFloat__m__frac"]["init_hex"] == "100000"
    assert regs["rDouble__m__sign"]["init_hex"] == "1"
    assert regs["rDouble__m__exp"]["init_hex"] == "400"
    assert regs["rDouble__m__frac"]["init_hex"] == "8000000000000"
    # _real(1 << 64) == 2^64 == 0x43F0000000000000 -> sign=0, exp=0x43F, frac=0
    assert regs["rWideReal__m__sign"]["init_hex"] == "0"
    assert regs["rWideReal__m__exp"]["init_hex"] == "43F"
    assert regs["rWideReal__m__frac"]["init_hex"] == "0"
    # _real(-42) == -42.0 == 0xC045000000000000 -> sign=1, exp=0x404, frac=0x5000000000000
    assert regs["rNegIntReal__m__sign"]["init_hex"] == "1"
    assert regs["rNegIntReal__m__exp"]["init_hex"] == "404"
    assert regs["rNegIntReal__m__frac"]["init_hex"] == "5000000000000"

    if ref_nsxc is not None:
        ref_core = work_dir / "real.nsxc.core.json"
        ref_res = run_cli(
            [str(ref_nsxc), "--check", "--emit-core-ir", str(ref_core), str(nsx_file)]
        )
        assert ref_res.returncode == 0
        assert st_core.read_text(encoding="utf-8") == ref_core.read_text(
            encoding="utf-8"
        )


def check_preprocess_format_and_diagnostics_e2e(
    primary_bin: Path,
    work_dir: Path,
    *,
    has_format_flag: bool,
) -> None:
    inc_dir = work_dir / "inc"
    inc_dir.mkdir(parents=True, exist_ok=True)
    (inc_dir / "cfg.h").write_text("#define BUS_W 16\n", encoding="utf-8")

    messy_src = (
        '#include "cfg.h"\n'
        "// format preservation check\n"
        "declare   FmtMod{input   do[BUS_W];output y[BUS_W];}\n"
        "module FmtMod{y=do+16'h0001;}\n"
    )
    messy_file = work_dir / "messy.nsl"
    messy_file.write_text(messy_src, encoding="utf-8")

    target_file = messy_file
    if has_format_flag:
        # Directory read must fail rather than emitting empty output.
        dir_fmt = run_cli([str(primary_bin), "--format", str(inc_dir)])
        assert dir_fmt.returncode != 0
        fmt1 = run_cli([str(primary_bin), "--format", str(messy_file)])
        assert fmt1.returncode == 0, fmt1.stderr
        formatted_file = work_dir / "formatted.nsl"
        formatted_file.write_text(fmt1.stdout, encoding="utf-8")
        fmt2 = run_cli([str(primary_bin), "--format", str(formatted_file)])
        assert fmt2.returncode == 0
        assert fmt1.stdout == fmt2.stdout
        assert '#include "cfg.h"' in fmt1.stdout
        assert "// format preservation check" in fmt1.stdout
        target_file = formatted_file

    pp_res = run_cli([str(primary_bin), "-E", "-I", str(inc_dir), str(target_file)])
    assert pp_res.returncode == 0
    assert "16" in pp_res.stdout

    strict_diag = work_dir / "strict.diag.json"
    strict_res = run_cli(
        [
            str(primary_bin),
            "--check",
            "--compat=strict",
            "-I",
            str(inc_dir),
            "--diagnostics-json",
            str(strict_diag),
            str(target_file),
        ]
    )
    assert strict_res.returncode != 0
    assert len(json.loads(strict_diag.read_text(encoding="utf-8"))) >= 1

    nsl_core = work_dir / "nsl.core.json"
    nsl_res = run_cli(
        [
            str(primary_bin),
            "--check",
            "--compat=nsl",
            "-I",
            str(inc_dir),
            "--emit-core-ir",
            str(nsl_core),
            str(target_file),
        ]
    )
    assert nsl_res.returncode == 0, nsl_res.stderr
    assert json.loads(nsl_core.read_text(encoding="utf-8"))["module"] == "FmtMod"

    if has_format_flag:
        # Writing --diagnostics-json to a missing directory on valid compilation must return nonzero.
        bad_diag = work_dir / "missing_subdir" / "diag.json"
        bad_diag_res = run_cli(
            [
                str(primary_bin),
                "--check",
                "--compat=nsl",
                "-I",
                str(inc_dir),
                "--diagnostics-json",
                str(bad_diag),
                str(target_file),
            ]
        )
        assert bad_diag_res.returncode != 0

        # Standalone --lint and --deny-warnings check for W5001..W5005.
        lint_src = work_dir / "standalone_lint.nsx"
        lint_diag = work_dir / "standalone_lint.diag.json"
        lint_src.write_text(
            "declare CombCell interface { input a[4]; output y[4]; }\n"
            "declare LintSample {\n"
            "    input x[8], go;\n"
            "    output y[4], open_out;\n"
            "}\n"
            "module LintSample {\n"
            "    CombCell c1, c2;\n"
            "    wire unused_w;\n"
            "    state_name S0, S1, ORPHAN;\n"
            "    c1.a = c2.y;\n"
            "    c2.a = c1.y;\n"
            "    y = x + { 4'd0, c1.y };\n"
            "    state S0 { if (go) goto S1; }\n"
            "    state S1 {}\n"
            "    state ORPHAN { goto S0; }\n"
            "}\n",
            encoding="utf-8",
        )
        lint_ok = run_cli(
            [
                str(primary_bin),
                "--lint",
                "--diagnostics-json",
                str(lint_diag),
                str(lint_src),
            ]
        )
        assert lint_ok.returncode == 0, lint_ok.stderr
        lint_items = json.loads(lint_diag.read_text(encoding="utf-8"))
        assert {"W5001", "W5002", "W5003", "W5004", "W5005"} <= {
            d["code"] for d in lint_items
        }, lint_items
        lint_deny = run_cli(
            [str(primary_bin), "--lint", "--deny-warnings", str(lint_src)]
        )
        assert lint_deny.returncode == 1 and "warning [W5001]" in lint_deny.stderr


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--standalone", type=Path, required=True)
    ap.add_argument("--nsxc", type=Path, default=None)
    args = ap.parse_args()

    standalone = args.standalone.resolve()
    nsxc = args.nsxc.resolve() if args.nsxc is not None else None
    if nsxc is not None and not nsxc.is_file():
        print(f"Missing nsxc binary: {nsxc}", file=sys.stderr)
        return 1

    if standalone.is_file():
        primary_bin = standalone
        ref_nsxc = nsxc
        is_standalone = True
    elif nsxc is not None and nsxc.is_file():
        # Selective-target packaging builds (e.g. `--target nsx nsxc nsx-opt nsx-unit-tests`)
        # do not build nsx-frontend-standalone; run the E2E frontend checks against nsxc.
        primary_bin = nsxc
        ref_nsxc = None
        is_standalone = False
    else:
        print(f"Missing standalone binary: {standalone}", file=sys.stderr)
        return 1

    with tempfile.TemporaryDirectory(prefix="nsx_standalone_e2e_") as tmp:
        work_dir = Path(tmp)
        check_wide_apint_and_struct_e2e(
            primary_bin,
            ref_nsxc,
            work_dir,
            has_program_ir_flag=is_standalone,
        )
        check_ieee754_real_folding_e2e(primary_bin, ref_nsxc, work_dir)
        check_preprocess_format_and_diagnostics_e2e(
            primary_bin,
            work_dir,
            has_format_flag=is_standalone,
        )

    if is_standalone:
        print("nsx-frontend-standalone E2E tests: all checks passed")
    else:
        print(
            "nsx-frontend-standalone E2E tests: selective-target build detected, "
            "verified E2E CoreIR circuits via nsxc"
        )
    return 0


if __name__ == "__main__":
    sys.exit(main())
