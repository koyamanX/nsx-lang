#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""End-to-end formal proof, lint, simulation, and codegen suite for stdlib/ (#179)."""
from __future__ import annotations

import argparse
from dataclasses import dataclass
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

REPO_ROOT = Path(__file__).resolve().parents[2]
STDLIB_SRC_DIR = REPO_ROOT / "stdlib"

STDLIB_PACKAGES: tuple[tuple[str, str, tuple[str, ...], int], ...] = (
    ("fifo", "nsx_std_fifo", ("SyncFifo",), 2),
    ("arbiter", "nsx_std_arbiter", ("FixedArbiter", "RoundRobinArbiter"), 2),
    ("sram", "nsx_std_sram", ("Sram1RW", "Sram1R1W"), 2),
    ("sync", "nsx_std_sync", ("Sync2FF", "Sync2FFBus"), 2),
    ("io", "nsx_std_io", ("UartTx", "UartRx", "SpiMaster"), 2),
)

SOC_SUBSYS_NSX = """\
// SPDX-License-Identifier: Apache-2.0
import nsx_std_arbiter::RoundRobinArbiter;
import nsx_std_fifo::SyncFifo;
import nsx_std_io::UartRx;
import nsx_std_sram::Sram1R1W;
import nsx_std_sync::Sync2FF;

declare SocIngressStage {
    input ext_trig_async;
    input host_push;
    input host_byte[8];
    input rx_pin;
    input pop_fifo;
    input log_raddr[3];
    output fifo_head[8];
    output fifo_empty;
    output log_rdata[8];
    output trig_sync;
    output rx_err;
}

module SocIngressStage {
    Sync2FF trig_cdc;
    UartRx<4> serial_in;
    RoundRobinArbiter<2> ingress_arb;
    SyncFifo<bit<8>, 4> cmd_q;
    Sram1R1W<bit<8>, 8> audit_ram;
    reg log_wptr[3] = 3'd0;
    wire req_bus[2];
    wire win_uart, win_host, do_write;
    wire sel_byte[8];

    trig_cdc.d = ext_trig_async;
    serial_in.rx = rx_pin;

    req_bus = { host_push, serial_in.rx_valid };
    ingress_arb.req = req_bus;
    ingress_arb.ack = ~cmd_q.full;

    win_uart = ingress_arb.gnt[0];
    win_host = ingress_arb.gnt[1];
    do_write = (win_uart | win_host) & ~cmd_q.full;
    sel_byte = if (win_uart) serial_in.rx_data else host_byte;

    cmd_q.enq = do_write;
    cmd_q.deq = pop_fifo;
    cmd_q.wdata = sel_byte;

    audit_ram.we = do_write;
    audit_ram.waddr = log_wptr;
    audit_ram.wdata = sel_byte;
    audit_ram.re = 1'b1;
    audit_ram.raddr = log_raddr;

    if (do_write) {
        log_wptr := log_wptr + 3'd1;
    }

    fifo_head = cmd_q.rdata;
    fifo_empty = cmd_q.empty;
    log_rdata = audit_ram.rdata;
    trig_sync = trig_cdc.q;
    rx_err = serial_in.frame_err;
}
"""

SOC_TOP_NSX = """\
// SPDX-License-Identifier: Apache-2.0
import nsx_std_io::{ SpiMaster, UartTx };

// Intentionally references SocIngressStage from the same package without import to verify intra-package visibility.
declare SocPeriphTop {
    input ext_trig_async;
    input host_push;
    input host_byte[8];
    input uart_rx_pin;
    input spi_miso;
    input log_raddr[3];
    output uart_tx_pin;
    output spi_cs_n, spi_sclk, spi_mosi;
    output spi_rx_byte[8];
    output spi_done, uart_tx_done;
    output log_rdata[8];
    output trig_sync, rx_err;
}

module SocPeriphTop {
    SocIngressStage ingress;
    UartTx<4> serial_out;
    SpiMaster<2, 8> spi_out;
    wire launch_egress;

    launch_egress = ~ingress.fifo_empty & ~serial_out.busy & ~spi_out.busy;

    ingress.ext_trig_async = ext_trig_async;
    ingress.host_push = host_push;
    ingress.host_byte = host_byte;
    ingress.rx_pin = uart_rx_pin;
    ingress.pop_fifo = launch_egress;
    ingress.log_raddr = log_raddr;

    serial_out.start = launch_egress;
    serial_out.tx_data = ingress.fifo_head;

    spi_out.start = launch_egress;
    spi_out.tx_data = ingress.fifo_head;
    spi_out.miso = spi_miso;

    uart_tx_pin = serial_out.tx;
    spi_cs_n = spi_out.cs_n;
    spi_sclk = spi_out.sclk;
    spi_mosi = spi_out.mosi;
    spi_rx_byte = spi_out.rx_data;
    spi_done = spi_out.done;
    uart_tx_done = serial_out.done;
    log_rdata = ingress.log_rdata;
    trig_sync = ingress.trig_sync;
    rx_err = ingress.rx_err;
}
"""

SOC_TB_NSX = """\
// SPDX-License-Identifier: Apache-2.0
import nsx_std_io::{ UartRx, UartTx };

declare TbSocPeriphIntegration simulation {
    output ok;
}

module TbSocPeriphIntegration {
    SocPeriphTop dut;
    UartTx<4> stim_uart;
    UartRx<4> mon_uart;
    reg cyc[9] = 9'd0;
    reg rx_cnt[2] = 2'd0;
    reg spi_cnt[2] = 2'd0;
    reg rx_pass[2] = 2'd0;
    reg spi_pass[2] = 2'd0;
    reg err_free = 1'b1;
    reg trig_ok = 1'b0;

    cyc := cyc + 9'd1;
    if (cyc == 9'd320) _stop();

    dut.ext_trig_async = 1'b1;
    dut.uart_rx_pin = stim_uart.tx;
    dut.spi_miso = ~dut.spi_mosi;
    dut.log_raddr = if (rx_cnt == 2'd0) 3'd0 else 3'd1;
    mon_uart.rx = dut.uart_tx_pin;

    if (cyc == 9'd0) {
        stim_uart.start = 1'b1;
        stim_uart.tx_data = 8'h4B;
        dut.host_push = 1'b1;
        dut.host_byte = 8'h96;
    } else {
        stim_uart.start = 1'b0;
        stim_uart.tx_data = 8'h00;
        dut.host_push = 1'b0;
        dut.host_byte = 8'h00;
    }

    if (cyc == 9'd3) {
        if (dut.trig_sync == 1'b1) {
            trig_ok := 1'b1;
        } else {
            _stop();
        }
    }
    if ((dut.rx_err == 1'b0) & (mon_uart.frame_err == 1'b0)) {
        err_free := err_free;
    } else {
        err_free := 1'b0;
        _stop();
    }

    if (dut.spi_done == 1'b1) {
        if (spi_cnt == 2'd0) {
            if (dut.spi_rx_byte == 8'h69) {
                spi_pass := spi_pass + 2'd1;
                spi_cnt := 2'd1;
            } else {
                _stop();
            }
        } else if (spi_cnt == 2'd1) {
            if (dut.spi_rx_byte == 8'hB4) {
                spi_pass := spi_pass + 2'd1;
                spi_cnt := 2'd2;
            } else {
                _stop();
            }
        } else {
            _stop();
        }
    }

    if (mon_uart.rx_valid == 1'b1) {
        if (rx_cnt == 2'd0) {
            if ((mon_uart.rx_data == 8'h96) & (dut.log_rdata == 8'h96)) {
                rx_pass := rx_pass + 2'd1;
                rx_cnt := 2'd1;
            } else {
                _stop();
            }
        } else if (rx_cnt == 2'd1) {
            if ((mon_uart.rx_data == 8'h4B) & (dut.log_rdata == 8'h4B)) {
                rx_pass := rx_pass + 2'd1;
                rx_cnt := 2'd2;
            } else {
                _stop();
            }
        } else {
            _stop();
        }
    }

    if ((err_free == 1'b1) & (trig_ok == 1'b1) &
        (rx_pass == 2'd2) & (spi_pass == 2'd2) &
        (rx_cnt == 2'd2) & (spi_cnt == 2'd2)) {
        _finish();
    }

    ok = (err_free == 1'b1) & (trig_ok == 1'b1) & (rx_pass == 2'd2) & (spi_pass == 2'd2);
}
"""

INVALID_IO_CASES: tuple[tuple[str, str], ...] = (
    (
        "uart_rx_clks_lt_2",
        "import nsx_std_io::UartRx;\n"
        "declare Bad { input rx; output v; }\n"
        "module Bad { UartRx<1> u; u.rx = rx; v = u.rx_valid; }\n",
    ),
    (
        "uart_tx_clks_lt_1",
        "import nsx_std_io::UartTx;\n"
        "declare Bad { input s; output tx; }\n"
        "module Bad {\n"
        "    UartTx<0> u;\n"
        "    u.start = s; u.tx_data = 8'h00; tx = u.tx;\n"
        "}\n",
    ),
    (
        "spi_clk_div_lt_1",
        "import nsx_std_io::SpiMaster;\n"
        "declare Bad { input s, m; output d; }\n"
        "module Bad {\n"
        "    SpiMaster<0, 8> u;\n"
        "    u.start = s; u.tx_data = 8'h00; u.miso = m; d = u.done;\n"
        "}\n",
    ),
    (
        "spi_data_w_lt_2",
        "import nsx_std_io::SpiMaster;\n"
        "declare Bad { input s, m; output d; }\n"
        "module Bad {\n"
        "    SpiMaster<2, 1> u;\n"
        "    u.start = s; u.tx_data = 1'b0; u.miso = m; d = u.done;\n"
        "}\n",
    ),
)


def find_optional_firtool(explicit_arg: Path | None, skip_firtool: bool, nsxc_exe: Path) -> Path | None:
    if skip_firtool:
        return None
    if explicit_arg is not None:
        resolved = explicit_arg.resolve()
        assert resolved.is_file(), f"--firtool binary does not exist: {resolved}"
        return resolved
    bin_name = "firtool.exe" if os.name == "nt" else "firtool"
    candidates = [
        nsxc_exe.parent / bin_name,
        REPO_ROOT / ".tools" / "circt" / "firtool-1.164.0" / "bin" / bin_name,
    ]
    from_path = shutil.which("firtool")
    if from_path:
        candidates.insert(1, Path(from_path))
    for cand in candidates:
        if cand.is_file():
            return cand.resolve()
    return None


def exec_tool(argv: list[str], cwd: Path, env: dict[str, str]) -> subprocess.CompletedProcess[str]:
    proc = subprocess.run(argv, cwd=cwd, env=env, capture_output=True, text=True)
    if proc.returncode != 0:
        raise AssertionError(
            f"Command failed (rc={proc.returncode}) in {cwd}: {' '.join(argv)}\n"
            f"--- stdout ---\n{proc.stdout}\n--- stderr ---\n{proc.stderr}"
        )
    return proc


def check_repo_stdlib_hygiene() -> None:
    assert (STDLIB_SRC_DIR / "README.md").is_file(), "stdlib/README.md is missing"
    if shutil.which("git") is not None and (REPO_ROOT / ".git").exists():
        ls_proc = subprocess.run(
            ["git", "ls-files", "stdlib"],
            cwd=REPO_ROOT,
            capture_output=True,
            text=True,
        )
        if ls_proc.returncode == 0:
            for rel_line in ls_proc.stdout.splitlines():
                rel_parts = Path(rel_line).parts
                assert "target" not in rel_parts, f"Tracked build artifact in stdlib: {rel_line}"
    for path in sorted(STDLIB_SRC_DIR.rglob("*")):
        if "target" in path.relative_to(STDLIB_SRC_DIR).parts:
            continue
        if path.is_file() and path.suffix in {".toml", ".nsx", ".nsxh", ".md"}:
            head = "\n".join(path.read_text(encoding="utf-8").splitlines()[:3])
            assert "SPDX-License-Identifier: Apache-2.0" in head, f"Missing SPDX license header in {path}"


@dataclass(frozen=True)
class ToolContext:
    nsx_exe: Path
    firtool_exe: Path | None
    circt_verilog_exe: Path | None
    env: dict[str, str]


def verify_project_gate(
    proj_dir: Path,
    pkg_name: str,
    synth_modules: tuple[str, ...],
    expected_tests: int,
    ctx: ToolContext,
) -> dict[str, int]:
    fmt_proc = exec_tool([str(ctx.nsx_exe), "fmt", "--check"], proj_dir, ctx.env)
    assert fmt_proc.stdout.strip() == "", f"Unformatted files in {pkg_name}: {fmt_proc.stdout}"

    diag_json = proj_dir / "lint_report.json"
    exec_tool([str(ctx.nsx_exe), "lint", "--deny-warnings", "--diagnostics-json", str(diag_json)], proj_dir, ctx.env)
    lint_items = json.loads(diag_json.read_text(encoding="utf-8"))
    assert lint_items == [], f"Unexpected lint diagnostics in {pkg_name}: {lint_items}"
    diag_json.unlink()

    proof_depths: dict[str, int] = {}
    for mod in synth_modules:
        v_proc = exec_tool([str(ctx.nsx_exe), "verify", "--prove", "--top", mod, "--json"], proj_dir, ctx.env)
        v_rep = json.loads(v_proc.stdout)
        assert v_rep["passed"] is True, v_rep
        assert v_rep["overall_status"] == "PROVED", v_rep
        assert v_rep["module"] == mod, v_rep
        max_k = 0
        for prop in v_rep["properties"]:
            assert prop["status"] == "PROVED", f"Non-proved property in {mod}: {prop}"
            max_k = max(max_k, int(prop.get("induction_depth", 0)))
        proof_depths[mod] = max_k

    t_proc = exec_tool([str(ctx.nsx_exe), "test", "-j", "2", "--json"], proj_dir, ctx.env)
    t_rep = json.loads(t_proc.stdout)
    assert t_rep["passed"] is True, t_rep
    assert t_rep["total"] == expected_tests and t_rep["failed_count"] == 0, t_rep
    assert all(item["passed"] is True for item in t_rep["tests"]), t_rep

    exec_tool([str(ctx.nsx_exe), "check"], proj_dir, ctx.env)

    if ctx.firtool_exe is not None:
        exec_tool([str(ctx.nsx_exe), "build"], proj_dir, ctx.env)
        sv_out = proj_dir / "target" / f"{pkg_name}.sv"
        assert sv_out.is_file() and sv_out.stat().st_size > 0, f"Missing SV output: {sv_out}"
        if ctx.circt_verilog_exe is not None:
            exec_tool([str(ctx.circt_verilog_exe), "--parse-only", str(sv_out)], proj_dir, ctx.env)

    return proof_depths


def build_and_verify_consumer_soc(work_root: Path, ctx: ToolContext) -> dict[str, int]:
    soc_dir = work_root / "soc_consumer"
    (soc_dir / "src").mkdir(parents=True)
    (soc_dir / "tests").mkdir(parents=True)

    dep_lines = "\n".join(
        f'{pkg_name} = {{ path = "../stdlib/{folder}" }}'
        for folder, pkg_name, _, _ in STDLIB_PACKAGES
    )
    (soc_dir / "nsx.toml").write_text(
        "# SPDX-License-Identifier: Apache-2.0\n"
        "[package]\n"
        'name = "soc_periph_demo"\n'
        'version = "0.1.0"\n'
        'edition = "1.1"\n\n'
        "[build]\n"
        'sources = ["src/soc_subsys.nsx", "src/soc_top.nsx"]\n'
        'top = "SocPeriphTop"\n\n'
        "[test]\n"
        'sources = ["tests/tb_soc.nsx"]\n\n'
        "[dependencies]\n"
        f"{dep_lines}\n",
        encoding="utf-8",
        newline="\n",
    )
    (soc_dir / "src" / "soc_subsys.nsx").write_text(SOC_SUBSYS_NSX, encoding="utf-8", newline="\n")
    (soc_dir / "src" / "soc_top.nsx").write_text(SOC_TOP_NSX, encoding="utf-8", newline="\n")
    (soc_dir / "tests" / "tb_soc.nsx").write_text(SOC_TB_NSX, encoding="utf-8", newline="\n")

    exec_tool([str(ctx.nsx_exe), "fmt"], soc_dir, ctx.env)
    return verify_project_gate(
        proj_dir=soc_dir,
        pkg_name="soc_periph_demo",
        synth_modules=("SocIngressStage", "SocPeriphTop"),
        expected_tests=1,
        ctx=ctx,
    )


def verify_invalid_io_param_rejections(
    work_root: Path,
    nsx_exe: Path,
    env: dict[str, str],
) -> None:
    for case_name, bad_src in INVALID_IO_CASES:
        bad_dir = work_root / f"neg_{case_name}"
        (bad_dir / "src").mkdir(parents=True)
        (bad_dir / "nsx.toml").write_text(
            "# SPDX-License-Identifier: Apache-2.0\n"
            "[package]\n"
            f'name = "neg_{case_name}"\n'
            'version = "0.1.0"\n'
            'edition = "1.1"\n\n'
            "[build]\n"
            'sources = ["src/bad.nsx"]\n'
            'top = "Bad"\n\n'
            "[dependencies]\n"
            'nsx_std_io = { path = "../stdlib/io" }\n',
            encoding="utf-8",
            newline="\n",
        )
        (bad_dir / "src" / "bad.nsx").write_text(
            f"// SPDX-License-Identifier: Apache-2.0\n{bad_src}",
            encoding="utf-8",
            newline="\n",
        )
        proc = subprocess.run(
            [str(nsx_exe), "check"],
            cwd=bad_dir,
            env=env,
            capture_output=True,
            text=True,
        )
        combined = f"{proc.stdout}\n{proc.stderr}"
        # 不正なジェネリック定数パラメータが _clog2 制約により E4010 で拒否されることを確認する
        assert proc.returncode != 0, f"Expected compile failure for {case_name}, but succeeded!"
        assert "E4010" in combined, f"Expected E4010 elaboration diagnostic for {case_name}:\n{combined}"


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--nsx", type=Path, default=REPO_ROOT / "build" / "nsx")
    ap.add_argument("--nsxc", type=Path, default=REPO_ROOT / "build" / "nsxc")
    ap.add_argument("--firtool", type=Path, default=None)
    ap.add_argument("--without-firtool", action="store_true")
    ap.add_argument("--circt-verilog", type=Path, default=None)
    opts = ap.parse_args()

    nsx_exe = opts.nsx.resolve()
    nsxc_exe = opts.nsxc.resolve()
    assert nsx_exe.is_file(), f"nsx executable not found: {nsx_exe}"
    assert nsxc_exe.is_file(), f"nsxc executable not found: {nsxc_exe}"

    firtool_exe = find_optional_firtool(opts.firtool, opts.without_firtool, nsxc_exe)
    circt_verilog_exe: Path | None = None
    if opts.circt_verilog is not None and firtool_exe is not None:
        circt_verilog_exe = opts.circt_verilog.resolve()
        assert circt_verilog_exe.is_file(), f"--circt-verilog binary not found: {circt_verilog_exe}"

    check_repo_stdlib_hygiene()

    tool_env = os.environ.copy()
    tool_env["NSXC"] = str(nsxc_exe)
    if firtool_exe is not None:
        tool_env["NSX_FIRTOOL"] = str(firtool_exe)

    ctx = ToolContext(
        nsx_exe=nsx_exe,
        firtool_exe=firtool_exe,
        circt_verilog_exe=circt_verilog_exe,
        env=tool_env,
    )

    all_depths: dict[str, int] = {}
    with tempfile.TemporaryDirectory(prefix="nsx_stdlib_e2e_") as tmp:
        work_root = Path(tmp)
        copied_stdlib = work_root / "stdlib"
        shutil.copytree(STDLIB_SRC_DIR, copied_stdlib, ignore=shutil.ignore_patterns("target"))

        for folder, pkg_name, synth_mods, num_tbs in STDLIB_PACKAGES:
            pkg_depths = verify_project_gate(
                proj_dir=copied_stdlib / folder,
                pkg_name=pkg_name,
                synth_modules=synth_mods,
                expected_tests=num_tbs,
                ctx=ctx,
            )
            all_depths.update(pkg_depths)

        soc_depths = build_and_verify_consumer_soc(work_root, ctx)
        all_depths.update(soc_depths)
        verify_invalid_io_param_rejections(work_root, nsx_exe, tool_env)

    depth_summary = ", ".join(f"{m}:k={k}" for m, k in all_depths.items())
    print(f"[check_stdlib] ALL STDLIB PACKAGES & SOC INTEGRATION PROVED ({depth_summary})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
