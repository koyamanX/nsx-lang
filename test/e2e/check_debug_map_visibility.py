#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""E2E verification for -O0 Debug SV visibility attributes and hierarchical .debug.json (#120)."""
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

WORKSPACE_DIR = Path(__file__).resolve().parents[2]

PKT_HEADER_NH = """\
#define SCRAMBLE_KEY 5'h15
#define PROBE_MAGIC  8'hC3
"""

SUB_BLOCKS_NSX = """\
#include "pkt_defs.nh"

struct PacketFrame {
    tag[3];
    payload[5];
};

struct StatusPair {
    err;
    code[3];
};

declare BitScrambler {
    input raw_in[5];
    output mix_out[5];
}
module BitScrambler {
    wire scr_probe_unused[5];
    reg last_raw_r[5] = 5'h00;

    last_raw_r := raw_in;
    scr_probe_unused = raw_in ^ SCRAMBLE_KEY;
    mix_out = (raw_in ^ last_raw_r) + 5'd1;
}

declare TapLane {
    input frame_bits[8];
    output lane_sum[5];
    output tap_arg[5];
    input tap_bias[5];
    func_in push_frame(frame_bits) : lane_sum;
    func_out on_tap(tap_arg) : tap_bias;
}
module TapLane {
    BitScrambler scr;
    PacketFrame reg saved_frame = {3'd1, 5'd2};
    reg lane_acc[5] = 5'd0;
    wire lane_unused_tag[3];

    scr.raw_in = frame_bits[4:0];
    lane_unused_tag = saved_frame.tag ^ frame_bits[7:5];

    func push_frame {
        saved_frame := frame_bits;
        lane_acc := scr.mix_out + on_tap(scr.mix_out);
        return scr.mix_out + lane_acc;
    }
}

declare AluEngine {
    param_int WIDTH = 8;
    param_int STEP = 1;
    input val_in[WIDTH];
    output val_out[WIDTH];
    func_in step_acc(val_in) : val_out;
}
module AluEngine {
    reg acc_r[WIDTH] = 0;
    wire alu_tap_unused[WIDTH];

    alu_tap_unused = ~val_in;
    func step_acc {
        acc_r := acc_r + val_in + WIDTH'(STEP);
        return acc_r + val_in;
    }
}
"""

HIER_TOP_NSX = """\
#include "pkt_defs.nh"

declare HierDebugTop {
    input feed_en;
    input lane_sel;
    input job_seed[8];
    output job_ack[8];
    output host_code[4];
    output wide_res[12];
    output final_out[8];
    func_in kick_job(job_seed) : job_ack;
    func_out notify_host(host_code);
}
module HierDebugTop {
    AluEngine alu_def;
    AluEngine alu_wide(WIDTH=12, STEP=3);
    TapLane lanes[2];

    PacketFrame wire comb_pkt;
    PacketFrame reg latched_pkt = {3'd2, 5'd9};
    PacketFrame wire pkt_hist[2];
    StatusPair wire cur_status;

    wire top_unused_probe[8];
    wire fold_in[8];
    wire fold_out[8];
    reg cycle_acc[8] = 8'h00;
    reg proc_arg_r[8] = 8'h00;
    mem trace_mem[4][8];

    func_self fold_pkt(fold_in) : fold_out;
    proc_name p_worker(proc_arg_r);
    state_name FSM_IDLE, FSM_RUN, FSM_COMMIT;
    first_state FSM_IDLE;

    comb_pkt.tag = job_seed[7:5];
    comb_pkt.payload = job_seed[4:0];
    pkt_hist[0] = comb_pkt;
    pkt_hist[1] = latched_pkt;
    cur_status.err = job_seed[7] & feed_en;
    cur_status.code = comb_pkt.tag;

    top_unused_probe = {comb_pkt.tag, comb_pkt.payload} ^ PROBE_MAGIC;

    func lanes[0].on_tap {
        return lanes[0].tap_arg ^ 5'h03;
    }
    func lanes[1].on_tap {
        return lanes[1].tap_arg ^ 5'h07;
    }

    func fold_pkt {
        return (fold_in ^ 8'h3A) + trace_mem[fold_in[1:0]];
    }

    func kick_job {
        p_worker(job_seed);
        notify_host({cur_status.err, cur_status.code});
        return alu_def.step_acc(job_seed);
    }

    proc p_worker {
        seq {
            {
                latched_pkt := proc_arg_r;
                trace_mem[proc_arg_r[1:0]] := proc_arg_r ^ 8'h55;
            }
            {
                cycle_acc := cycle_acc + fold_pkt(proc_arg_r);
                finish;
            }
        }
    }

    state FSM_IDLE {
        if (feed_en) {
            goto FSM_RUN;
        }
    }
    state FSM_RUN {
        if (lane_sel) {
            cycle_acc := cycle_acc + {3'b000, lanes[1].push_frame(job_seed)};
        } else {
            cycle_acc := cycle_acc + {3'b000, lanes[0].push_frame(job_seed)};
        }
        goto FSM_COMMIT;
    }
    state FSM_COMMIT {
        trace_mem[cycle_acc[1:0]] := cycle_acc;
        goto FSM_IDLE;
    }

    wide_res = alu_wide.step_acc({4'h1, job_seed});
    final_out = cycle_acc ^ {latched_pkt.tag, latched_pkt.payload};
}
"""

NSL_KEYWORD_DESIGN = """\
declare KwLeaf {
    input byte[4];
    output priority[4];
}
module KwLeaf {
    wire unique[4];
    reg final[4] = 4'h3;
    final := byte;
    unique = byte ^ final;
    priority = unique;
}

declare KwTop {
    input string[4];
    output chandle[4];
}
module KwTop {
    KwLeaf bit;
    wire event[4];
    bit.byte = string;
    event = bit.priority ^ 4'hA;
    chandle = event;
}
"""

VERILATOR_HARNESS_CPP = """\
#include "VHierDebugTop.h"
#include "VHierDebugTop__Syms.h"
#include "VHierDebugTop___024root.h"
#include "verilated.h"
#include "verilated_syms.h"
#include "verilated_vcd_c.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>

int main(int argc, char **argv) {
  if (argc < 2) {
    std::fprintf(stderr, "usage: vhier_sim <out.vcd>\\n");
    return 2;
  }
  VerilatedContext ctx;
  ctx.traceEverOn(true);
  VHierDebugTop dut(&ctx, "TOP");
  VerilatedVcdC vcd;
  dut.trace(&vcd, 99);
  vcd.open(argv[1]);

  uint64_t simTime = 0;
  auto stepHalf = [&](uint8_t clk) {
    dut.m_clock = clk;
    dut.eval();
    vcd.dump(simTime);
    simTime += 5;
  };
  auto tick = [&]() {
    stepHalf(0);
    stepHalf(1);
  };

  dut.p_reset = 1;
  dut.feed_en = 0;
  dut.lane_sel = 0;
  dut.job_seed = 0;
  dut.kick_job = 0;
  tick();
  tick();

  dut.p_reset = 0;
  bool sawUnusedTopProbe = false;
  bool sawUnusedLeafProbe = false;
  bool sawFsmRun = false;
  bool sawProcActive = false;

  for (int cyc = 0; cyc < 12; ++cyc) {
    dut.feed_en = (cyc % 2 == 0) ? 1 : 0;
    dut.lane_sel = (cyc >= 5) ? 1 : 0;
    dut.job_seed = static_cast<uint8_t>(0x29U + (cyc * 13U));
    dut.kick_job = (cyc == 1 || cyc == 6) ? 1 : 0;
    stepHalf(0);

    const uint8_t expectedProbe = static_cast<uint8_t>(dut.job_seed ^ 0xC3U);
    if (dut.rootp->HierDebugTop__DOT__top_unused_probe == expectedProbe &&
        expectedProbe != 0U) {
      sawUnusedTopProbe = true;
    }
    if (dut.rootp->HierDebugTop__DOT__lanes_0__DOT__scr__DOT__scr_probe_unused != 0U) {
      sawUnusedLeafProbe = true;
    }
    if (dut.rootp->HierDebugTop__DOT__state == 1U) {
      sawFsmRun = true;
    }
    if (dut.rootp->HierDebugTop__DOT__p_worker == 1U) {
      sawProcActive = true;
    }
    stepHalf(1);
  }

  vcd.close();

  const VerilatedScope *topScope = ctx.scopeFind("TOP.HierDebugTop");
  const VerilatedScope *leafScope =
      ctx.scopeFind("TOP.HierDebugTop.lanes_0.scr");
  if (topScope == nullptr || leafScope == nullptr) {
    std::fprintf(stderr, "missing VerilatedScope for public_flat_rd hierarchy\\n");
    return 1;
  }
  if (topScope->varFind("top_unused_probe") == nullptr ||
      leafScope->varFind("scr_probe_unused") == nullptr) {
    std::fprintf(stderr, "public_flat_rd failed to preserve unused debug wires in Syms\\n");
    return 1;
  }
  if (!sawUnusedTopProbe || !sawUnusedLeafProbe || !sawFsmRun || !sawProcActive) {
    std::fprintf(stderr,
                 "unexpected runtime activity flags: top=%d leaf=%d fsm=%d proc=%d\\n",
                 int(sawUnusedTopProbe), int(sawUnusedLeafProbe),
                 int(sawFsmRun), int(sawProcActive));
    return 1;
  }
  std::printf("PUBLIC_FLAT_RD_RUNTIME_OK wide_acc=%u mem0=%u pkt=0x%02x\\n",
              unsigned(dut.rootp->HierDebugTop__DOT__alu_wide__DOT__acc_r),
              unsigned(dut.rootp->HierDebugTop__DOT__trace_mem[0]),
              unsigned(dut.rootp->HierDebugTop__DOT__latched_pkt));
  return 0;
}
"""


def run_cmd(argv: list[str], *, cwd: Path | None = None) -> subprocess.CompletedProcess[str]:
    return subprocess.run(argv, cwd=cwd, capture_output=True, text=True)


def discover_exe(explicit: Path | None, tool_name: str, anchor: Path | None) -> Path | None:
    if explicit is not None and explicit.is_file():
        return explicit.resolve()
    suffix = ".exe" if os.name == "nt" else ""
    found = shutil.which(tool_name)
    if found:
        return Path(found).resolve()
    guesses = [
        WORKSPACE_DIR / ".tools" / "circt" / "firtool-1.164.0" / "bin" / f"{tool_name}{suffix}",
        WORKSPACE_DIR / ".tools" / "usr-tools" / "usr" / "bin" / f"{tool_name}{suffix}",
    ]
    if anchor is not None:
        guesses.insert(0, anchor.resolve().parent / f"{tool_name}{suffix}")
    for g in guesses:
        if g.is_file():
            return g.resolve()
    return None


def parse_vcd_hierarchy_and_samples(
    vcd_path: Path,
    root_mod: str,
) -> tuple[set[str], dict[str, int], dict[str, str], dict[str, list[str]]]:
    """Parses VCD scopes, $var declarations, and value history under `root_mod`."""
    lines = vcd_path.read_text(encoding="utf-8").splitlines()
    scope_stack: list[str] = []
    module_scopes: set[str] = set()
    var_widths: dict[str, int] = {}
    path_to_code: dict[str, str] = {}
    code_to_paths: dict[str, list[str]] = {}
    in_header = True

    var_re = re.compile(r"^\$var\s+\S+\s+(\d+)\s+(\S+)\s+(\S+)(?:\s+\[\d+:\d+\])?\s+\$end$")
    scope_re = re.compile(r"^\$scope\s+\S+\s+(\S+)\s+\$end$")

    def normalize_scope(stack: list[str]) -> str | None:
        if stack and stack[0] == "TOP":
            trimmed = stack[1:]
        else:
            trimmed = stack
        if not trimmed or trimmed[0] != root_mod:
            return None
        if any(seg.startswith("unnamedblk") for seg in trimmed):
            return None
        return ".".join(trimmed)

    history: dict[str, list[str]] = {}
    for raw in lines:
        line = raw.strip()
        if not line:
            continue
        if in_header:
            if line.startswith("$scope "):
                m = scope_re.match(line)
                assert m is not None, f"unrecognized $scope line: {line}"
                scope_stack.append(m.group(1))
                norm = normalize_scope(scope_stack)
                if norm is not None:
                    module_scopes.add(norm)
            elif line.startswith("$upscope"):
                scope_stack.pop()
            elif line.startswith("$var "):
                norm = normalize_scope(scope_stack)
                if norm is not None:
                    m = var_re.match(line)
                    assert m is not None, f"unrecognized $var line: {line}"
                    width = int(m.group(1))
                    code = m.group(2)
                    sig_name = m.group(3)
                    full_sv = f"{norm}.{sig_name}"
                    var_widths[full_sv] = width
                    path_to_code[full_sv] = code
                    code_to_paths.setdefault(code, []).append(full_sv)
            elif line.startswith("$enddefinitions"):
                in_header = False
            continue

        if line.startswith("#") or line.startswith("$"):
            continue
        if line[0] in ("b", "B"):
            bits, code = line[1:].split()
        elif line[0] in ("0", "1", "x", "X", "z", "Z"):
            bits, code = line[0], line[1:]
        else:
            continue
        for p in code_to_paths.get(code, ()):
            history.setdefault(p, []).append(bits.lower())

    return module_scopes, var_widths, path_to_code, history


def expected_vcd_vars_from_debug_map(dmap: dict) -> dict[str, int]:
    """Builds the exact expected VCD (sv_path -> width) table from `.debug.json`."""
    expected: dict[str, int] = {}
    for sig in dmap["signals"]:
        if not sig["emitted"]:
            assert sig["sv_name"] is None and sig["sv_path"] is None, sig
            continue
        sv_path = sig["sv_path"]
        assert isinstance(sv_path, str) and sv_path, sig
        depth = int(sig.get("depth", 0))
        if sig["kind"] == "mem" or depth > 0:
            elem_w = int(sig.get("elem_width", sig["width"]))
            assert depth >= 1, sig
            for idx in range(depth):
                elem_path = f"{sv_path}[{idx}]"
                assert elem_path not in expected, f"duplicate VCD array path {elem_path}"
                expected[elem_path] = elem_w
        else:
            assert sv_path not in expected, f"duplicate VCD signal path {sv_path}"
            expected[sv_path] = int(sig["width"])
    return expected


def verify_visibility_attribute_gating(
    tool_bin: Path,
    src_files: list[Path],
    inc_dir: Path,
    circt_verilog: Path | None,
    work_dir: Path,
) -> tuple[Path, Path, dict]:
    sv_no_dbg = work_dir / "hier_no_debug.sv"
    sv_o0_only = work_dir / "hier_o0_only.sv"
    sv_dbg = work_dir / "hier_with_debug.sv"
    map_dbg = work_dir / "hier_with_debug.debug.json"

    base_args = [str(tool_bin), "--check", "-I", str(inc_dir), "--top", "HierDebugTop"]

    r_plain = run_cmd([*base_args, "--emit-debug-sv", str(sv_no_dbg), *[str(f) for f in src_files]])
    assert r_plain.returncode == 0, r_plain.stderr
    r_o0 = run_cmd([*base_args, "-O0", "--emit-debug-sv", str(sv_o0_only), *[str(f) for f in src_files]])
    assert r_o0.returncode == 0, r_o0.stderr

    txt_plain = sv_no_dbg.read_text(encoding="utf-8")
    txt_o0 = sv_o0_only.read_text(encoding="utf-8")
    assert "verilator public_flat_rd" not in txt_plain, "plain --emit-debug-sv must omit visibility attrs"
    assert "verilator public_flat_rd" not in txt_o0, "-O0 without --debug must omit visibility attrs"
    assert txt_plain == txt_o0

    r_dbg = run_cmd(
        [
            *base_args,
            "--debug",
            "--emit-debug-sv",
            str(sv_dbg),
            "--emit-debug-map",
            str(map_dbg),
            *[str(f) for f in src_files],
        ]
    )
    assert r_dbg.returncode == 0, r_dbg.stderr
    txt_dbg = sv_dbg.read_text(encoding="utf-8")
    attr = "/* verilator public_flat_rd */"
    assert txt_dbg.count(attr) >= 35, f"expected public_flat_rd across ports/signals:\n{txt_dbg}"

    for must_have in (
        f"input logic feed_en {attr}",
        f"output logic [7:0] final_out {attr}",
        f"state_t state {attr}; // init: FSM_IDLE",
        f"PacketFrame comb_pkt {attr};",
        f"PacketFrame latched_pkt {attr};",
        f"PacketFrame pkt_hist [0:1] {attr};",
        f"logic [7:0] top_unused_probe {attr};",
        f"logic [7:0] trace_mem [0:3] {attr};",
        f"logic fold_pkt {attr};",
        f"logic p_worker {attr};",
        f"logic [4:0] scr_probe_unused {attr};",
    ):
        assert must_have in txt_dbg, f"missing {must_have!r} in:\n{txt_dbg}"

    if circt_verilog is not None:
        for sv_candidate in (sv_no_dbg, sv_dbg):
            cv_res = run_cmd([str(circt_verilog), "--parse-only", str(sv_candidate)])
            assert cv_res.returncode == 0, f"circt-verilog rejected {sv_candidate}:\n{cv_res.stderr}"

    return sv_no_dbg, sv_dbg, json.loads(map_dbg.read_text(encoding="utf-8"))


def _verify_debug_map_structs_and_instances(dmap: dict) -> None:
    structs_by_name = {s["name"]: s for s in dmap["structs"]}
    assert {"PacketFrame", "StatusPair"} <= set(structs_by_name), structs_by_name
    pf = structs_by_name["PacketFrame"]
    assert pf["total_width"] == 8
    pf_fields = {f["name"]: f for f in pf["fields"]}
    assert pf_fields["tag"]["msb"] == 7 and pf_fields["tag"]["lsb"] == 5 and pf_fields["tag"]["width"] == 3
    assert pf_fields["payload"]["msb"] == 4 and pf_fields["payload"]["lsb"] == 0 and pf_fields["payload"]["width"] == 5

    inst_by_logical = {i["logical_path"]: i for i in dmap["instances"]}
    expected_inst_map = {
        "HierDebugTop": ("HierDebugTop", "HierDebugTop"),
        "HierDebugTop.alu_def": ("HierDebugTop.alu_def", "AluEngine"),
        "HierDebugTop.alu_wide": ("HierDebugTop.alu_wide", "AluEngine"),
        "HierDebugTop.lanes[0]": ("HierDebugTop.lanes_0", "TapLane"),
        "HierDebugTop.lanes[0].scr": ("HierDebugTop.lanes_0.scr", "BitScrambler"),
        "HierDebugTop.lanes[1]": ("HierDebugTop.lanes_1", "TapLane"),
        "HierDebugTop.lanes[1].scr": ("HierDebugTop.lanes_1.scr", "BitScrambler"),
    }
    assert set(inst_by_logical) == set(expected_inst_map), inst_by_logical
    for lpath, (exp_sv_path, exp_base_mod) in expected_inst_map.items():
        entry = inst_by_logical[lpath]
        assert entry["sv_path"] == exp_sv_path and entry["base_module"] == exp_base_mod, entry
        loc = entry["loc"]
        assert loc["file"].endswith(".nsx") and loc["line"] >= 1 and loc["column"] >= 1, entry
    assert inst_by_logical["HierDebugTop.alu_wide"]["module"] != "AluEngine"
    assert "12" in inst_by_logical["HierDebugTop.alu_wide"]["module"]


def _verify_debug_map_signal_entries(by_sv_path: dict[str, dict]) -> None:
    expected_kinds = {
        "HierDebugTop.kick_job": "func_in",
        "HierDebugTop.notify_host": "func_out",
        "HierDebugTop.fold_pkt": "func_self",
        "HierDebugTop.p_worker": "proc",
    }
    for svp, kind in expected_kinds.items():
        assert by_sv_path[svp]["kind"] == kind

    fsm_sig = by_sv_path["HierDebugTop.state"]
    assert fsm_sig["kind"] == "state_enum"
    assert fsm_sig["states"] == ["FSM_IDLE", "FSM_RUN", "FSM_COMMIT"]
    assert fsm_sig["state_encoding"] == {"FSM_IDLE": 0, "FSM_RUN": 1, "FSM_COMMIT": 2}

    mem_sig = by_sv_path["HierDebugTop.trace_mem"]
    assert mem_sig["kind"] == "mem" and mem_sig["depth"] == 4 and mem_sig["elem_width"] == 8

    struct_sig = by_sv_path["HierDebugTop.latched_pkt"]
    assert struct_sig["kind"] == "struct" and struct_sig["struct_type"] == "PacketFrame"
    assert len(struct_sig["fields"]) == 2

    struct_arr = by_sv_path["HierDebugTop.pkt_hist"]
    assert struct_arr["kind"] == "struct" and struct_arr["depth"] == 2 and struct_arr["elem_width"] == 8

    wide_reg = by_sv_path["HierDebugTop.alu_wide.acc_r"]
    assert wide_reg["kind"] == "reg" and wide_reg["width"] == 12
    assert wide_reg["logical_path"] == "HierDebugTop.alu_wide.acc_r"

    leaf_wire = by_sv_path["HierDebugTop.lanes_0.scr.scr_probe_unused"]
    assert leaf_wire["kind"] == "wire" and leaf_wire["width"] == 5
    assert leaf_wire["logical_path"] == "HierDebugTop.lanes[0].scr.scr_probe_unused"
    assert leaf_wire["instance"] == "HierDebugTop.lanes[0].scr"


def verify_debug_map_contents(dmap: dict) -> None:
    assert dmap["schema_version"] == "1.0" and dmap["module"] == "HierDebugTop"
    assert dmap["opt_level"] == "O0" and dmap["debug"] is True
    _verify_debug_map_structs_and_instances(dmap)

    emitted_sigs = [s for s in dmap["signals"] if s["emitted"]]
    required_kinds = {
        "port",
        "wire",
        "reg",
        "mem",
        "func_in",
        "func_out",
        "func_self",
        "proc",
        "state_enum",
        "struct",
    }
    assert required_kinds <= {s["kind"] for s in emitted_sigs}

    by_sv_path = {s["sv_path"]: s for s in emitted_sigs}
    assert len(by_sv_path) == len(emitted_sigs), "every emitted signal must have a unique sv_path"
    for sig in emitted_sigs:
        loc = sig["loc"]
        assert loc["file"].endswith(".nsx") and loc["line"] >= 1 and loc["column"] >= 1, sig

    _verify_debug_map_signal_entries(by_sv_path)

    for s in dmap["signals"]:
        if s["kind"] == "wire" and "__" in s["logical_name"]:
            assert s["emitted"] is False and s["sv_name"] is None and s["sv_path"] is None, s


def _read_verilator_syms_sources(mdir: Path) -> str:
    files = sorted(mdir.glob("VHierDebugTop__Syms*.cpp"))
    assert files, f"No VHierDebugTop__Syms*.cpp in {mdir}: {[p.name for p in mdir.iterdir()]}"
    return "\n".join(p.read_text(encoding="utf-8") for p in files)


def _verify_vcd_fsm_and_struct_samples(dmap: dict, history: dict[str, list[str]]) -> None:
    fsm_samples = {int(bits, 2) for bits in history.get("HierDebugTop.state", []) if set(bits) <= {"0", "1"}}
    inv_fsm = {v: k for k, v in dmap["fsm_states"][0]["state_encoding"].items()}
    decoded_states = {inv_fsm[val] for val in fsm_samples if val in inv_fsm}
    assert {"FSM_IDLE", "FSM_RUN", "FSM_COMMIT"} <= decoded_states, decoded_states

    pkt_samples = [b.zfill(8) for b in history.get("HierDebugTop.latched_pkt", []) if set(b) <= {"0", "1"}]
    assert pkt_samples, "expected VCD transitions on HierDebugTop.latched_pkt"
    pf_fields = {f["name"]: f for s in dmap["structs"] if s["name"] == "PacketFrame" for f in s["fields"]}
    tag_hi = 7 - pf_fields["tag"]["msb"]
    tag_lo = 8 - pf_fields["tag"]["lsb"]
    pay_hi = 7 - pf_fields["payload"]["msb"]
    pay_lo = 8 - pf_fields["payload"]["lsb"]
    sliced_pairs = {
        (int(bits[tag_hi:tag_lo], 2), int(bits[pay_hi:pay_lo], 2))
        for bits in pkt_samples
    }
    assert {(2, 9), (1, 22)} <= sliced_pairs, sliced_pairs


def verify_verilator_and_vcd_bijection(
    verilator: Path,
    sv_no_dbg: Path,
    sv_dbg: Path,
    dmap: dict,
    work_dir: Path,
) -> None:
    mdir_plain = work_dir / "vobj_plain"
    r_vplain = run_cmd(
        [
            str(verilator),
            "--cc",
            "-sv",
            "-Wno-lint",
            "-Wno-fatal",
            "--Mdir",
            str(mdir_plain),
            "--top-module",
            "HierDebugTop",
            str(sv_no_dbg),
        ],
        cwd=work_dir,
    )
    assert r_vplain.returncode == 0, r_vplain.stderr
    plain_syms = _read_verilator_syms_sources(mdir_plain)
    assert "top_unused_probe" not in plain_syms and "scr_probe_unused" not in plain_syms

    harness_cpp = work_dir / "harness.cpp"
    harness_cpp.write_text(VERILATOR_HARNESS_CPP, encoding="utf-8", newline="\n")
    mdir_dbg = work_dir / "vobj_dbg"
    r_vbuild = run_cmd(
        [
            str(verilator),
            "--cc",
            "--exe",
            "--build",
            "-j",
            "2",
            "--trace",
            "-sv",
            "-Wno-lint",
            "-Wno-fatal",
            "--Mdir",
            str(mdir_dbg),
            "--top-module",
            "HierDebugTop",
            "-o",
            "vhier_sim",
            str(sv_dbg),
            str(harness_cpp),
        ],
        cwd=work_dir,
    )
    assert r_vbuild.returncode == 0, f"Verilator build failed:\n{r_vbuild.stdout}\n{r_vbuild.stderr}"

    dbg_syms = _read_verilator_syms_sources(mdir_dbg)
    assert '"top_unused_probe"' in dbg_syms and "VLVF_PUB_RD" in dbg_syms
    assert '"scr_probe_unused"' in dbg_syms

    vcd_file = work_dir / "hier_debug.vcd"
    r_sim = run_cmd([str(mdir_dbg / "vhier_sim"), str(vcd_file)], cwd=work_dir)
    assert r_sim.returncode == 0 and "PUBLIC_FLAT_RD_RUNTIME_OK" in r_sim.stdout, r_sim.stdout

    vcd_scopes, vcd_vars, _, history = parse_vcd_hierarchy_and_samples(vcd_file, "HierDebugTop")
    expected_scopes = {inst["sv_path"] for inst in dmap["instances"] if not inst.get("is_external", False)}
    assert vcd_scopes == expected_scopes
    assert vcd_vars == expected_vcd_vars_from_debug_map(dmap)
    _verify_vcd_fsm_and_struct_samples(dmap, history)


def _run_verilator_kw_vcd_check(verilator: Path, kw_dir: Path, kw_sv: Path, map_txt: str) -> None:
    kw_cpp = kw_dir / "kw_main.cpp"
    kw_cpp.write_text(
        '#include "VKwTop.h"\n'
        '#include "verilated.h"\n'
        '#include "verilated_vcd_c.h"\n'
        "int main(int argc, char **argv) {\n"
        "  VerilatedContext ctx; ctx.traceEverOn(true);\n"
        '  VKwTop top(&ctx, "TOP");\n'
        "  VerilatedVcdC tfp; top.trace(&tfp, 99); tfp.open(argv[1]);\n"
        "  top.p_reset = 1; top.m_clock = 0; top.eval(); tfp.dump(0);\n"
        "  top.m_clock = 1; top.eval(); tfp.dump(5);\n"
        "  top.p_reset = 0; top.m_clock = 0; top.eval(); tfp.dump(10);\n"
        "  top.m_clock = 1; top.eval(); tfp.dump(15);\n"
        "  tfp.close(); return 0;\n"
        "}\n",
        encoding="utf-8",
        newline="\n",
    )
    mdir = kw_dir / "vobj_kw"
    vb = run_cmd(
        [
            str(verilator),
            "--cc",
            "--exe",
            "--build",
            "-j",
            "2",
            "--trace",
            "-sv",
            "-Wno-lint",
            "-Wno-fatal",
            "--Mdir",
            str(mdir),
            "--top-module",
            "KwTop",
            "-o",
            "vkw_sim",
            str(kw_sv),
            str(kw_cpp),
        ],
        cwd=kw_dir,
    )
    assert vb.returncode == 0, f"{vb.stdout}\n{vb.stderr}"
    kw_vcd = kw_dir / "kw.vcd"
    assert run_cmd([str(mdir / "vkw_sim"), str(kw_vcd)], cwd=kw_dir).returncode == 0
    kw_dmap = json.loads(map_txt)
    v_scopes, v_vars, _, _ = parse_vcd_hierarchy_and_samples(kw_vcd, "KwTop")
    assert v_scopes == {i["sv_path"] for i in kw_dmap["instances"]}
    assert v_vars == expected_vcd_vars_from_debug_map(kw_dmap)


def verify_nsl_keyword_escaped_visibility_and_vcd(
    tool_bin: Path,
    kw_nsx: Path,
    circt_verilog: Path | None,
    verilator: Path | None,
    work_dir: Path,
) -> tuple[str, str]:
    kw_dir = work_dir / "kw_vis"
    kw_dir.mkdir(parents=True, exist_ok=True)
    kw_sv = kw_dir / "kw_vis.sv"
    kw_map = kw_dir / "kw_vis.debug.json"
    res = run_cmd(
        [
            str(tool_bin),
            "--compat",
            "nsl",
            "--check",
            "--debug",
            "--emit-debug-sv",
            str(kw_sv),
            "--emit-debug-map",
            str(kw_map),
            str(kw_nsx),
        ]
    )
    assert res.returncode == 0, res.stderr
    sv_txt = kw_sv.read_text(encoding="utf-8")
    map_txt = kw_map.read_text(encoding="utf-8")
    assert "\\byte /* verilator public_flat_rd */" in sv_txt, sv_txt
    assert "\\final /* verilator public_flat_rd */;" in sv_txt, sv_txt

    if circt_verilog is not None:
        cv = run_cmd([str(circt_verilog), "--parse-only", str(kw_sv)])
        assert cv.returncode == 0, cv.stderr
    if verilator is not None:
        _run_verilator_kw_vcd_check(verilator, kw_dir, kw_sv, map_txt)
    return sv_txt, map_txt


def resolve_compiler_drivers(opts: argparse.Namespace) -> list[tuple[str, Path, bool]]:
    entries: list[tuple[str, Path, bool]] = []
    specs = (
        ("standalone", opts.standalone, False, opts.allow_missing_standalone),
        ("nsxc", opts.nsxc, True, False),
    )
    for tag, candidate, is_full_driver, optional in specs:
        if candidate is None:
            continue
        if candidate.is_file():
            entries.append((tag, candidate.resolve(), is_full_driver))
        elif not optional:
            raise RuntimeError(f"missing {tag} executable at {candidate}")
    if not entries:
        raise RuntimeError("at least one of --standalone or --nsxc is required")
    return entries


def _stage_test_sources(root: Path) -> tuple[Path, list[Path], Path]:
    inc_dir = root / "include"
    src_dir = root / "src"
    inc_dir.mkdir()
    src_dir.mkdir()
    (inc_dir / "pkt_defs.nh").write_text(PKT_HEADER_NH, encoding="utf-8", newline="\n")
    sub_nsx = src_dir / "sub_blocks.nsx"
    top_nsx = src_dir / "hier_top.nsx"
    kw_nsx = src_dir / "kw_vis.nsx"
    sub_nsx.write_text(SUB_BLOCKS_NSX, encoding="utf-8", newline="\n")
    top_nsx.write_text(HIER_TOP_NSX, encoding="utf-8", newline="\n")
    kw_nsx.write_text(NSL_KEYWORD_DESIGN, encoding="utf-8", newline="\n")
    return inc_dir, [sub_nsx, top_nsx], kw_nsx


def _verify_external_blackbox_ports(exe: Path, wdir: Path) -> None:
    ext_src = wdir / "ext_top.nsx"
    ext_src.write_text(
        "declare ExtBlackbox { input a[4]; output y[4]; }\n"
        "declare ExtHost { input x[4]; output z[4]; }\n"
        "module ExtHost { ExtBlackbox u_ext; u_ext.a = x; z = u_ext.y; }\n",
        encoding="utf-8",
        newline="\n",
    )
    ext_sv = wdir / "ext_top.sv"
    ext_map = wdir / "ext_top.debug.json"
    r_ext = run_cmd(
        [
            str(exe),
            "--check",
            "--debug",
            "--emit-debug-sv",
            str(ext_sv),
            "--emit-debug-map",
            str(ext_map),
            str(ext_src),
        ]
    )
    assert r_ext.returncode == 0, r_ext.stderr
    ext_dmap = json.loads(ext_map.read_text(encoding="utf-8"))
    ext_ports = {
        s["logical_path"]: s
        for s in ext_dmap["signals"]
        if s["instance"] == "ExtHost.u_ext" and s["kind"] == "port"
    }
    assert {"ExtHost.u_ext.a", "ExtHost.u_ext.y"} <= set(ext_ports)


def _verify_decl_o2_and_external_debug_map(
    exe: Path, inc_dir: Path, src_files: list[Path], wdir: Path
) -> None:
    attr = "/* verilator public_flat_rd */"
    decl_sv = wdir / "hier_decl.sv"
    decl_map = wdir / "hier_decl.debug.json"
    r_decl = run_cmd(
        [
            str(exe),
            "--check",
            "-I",
            str(inc_dir),
            "--top",
            "HierDebugTop",
            "--debug",
            "--emit-debug-sv-decl",
            str(decl_sv),
            "--emit-debug-map",
            str(decl_map),
            *[str(f) for f in src_files],
        ]
    )
    assert r_decl.returncode == 0, r_decl.stderr
    decl_txt = decl_sv.read_text(encoding="utf-8")
    assert f"input logic feed_en {attr}" in decl_txt
    assert f"state_t state {attr};" in decl_txt
    assert f"logic [7:0] top_unused_probe {attr};" in decl_txt

    o2_sv = wdir / "hier_o2_dbg.sv"
    o2_map = wdir / "hier_o2_dbg.debug.json"
    r_o2 = run_cmd(
        [
            str(exe),
            "--check",
            "-O2",
            "-I",
            str(inc_dir),
            "--top",
            "HierDebugTop",
            "--emit-debug-sv",
            str(o2_sv),
            "--emit-debug-map",
            str(o2_map),
            *[str(f) for f in src_files],
        ]
    )
    assert r_o2.returncode == 0, r_o2.stderr
    o2_dmap = json.loads(o2_map.read_text(encoding="utf-8"))
    o2_wires = {w["name"]: w for w in o2_dmap["wires"]}
    assert o2_wires["top_unused_probe"]["emitted"] is True
    assert o2_wires["top_unused_probe"]["sv_name"] == "top_unused_probe"
    o2_sigs = {s["logical_path"]: s for s in o2_dmap["signals"] if s["emitted"]}
    assert o2_sigs["HierDebugTop.lanes[0].scr.scr_probe_unused"]["sv_name"] == "scr_probe_unused"
    _verify_external_blackbox_ports(exe, wdir)


def _verify_auto_derived_debug_map(
    exe: Path, firtool: Path, inc_dir: Path, src_files: list[Path], wdir: Path, dmap: dict
) -> None:
    auto_o0_sv = wdir / "auto_o0.sv"
    r_auto_o0 = run_cmd(
        [
            str(exe),
            "--firtool",
            str(firtool),
            "-I",
            str(inc_dir),
            "--top",
            "HierDebugTop",
            "--debug",
            "--output",
            str(auto_o0_sv),
            *[str(f) for f in src_files],
        ]
    )
    assert r_auto_o0.returncode == 0, r_auto_o0.stderr
    auto_o0_map = wdir / "auto_o0.debug.json"
    assert auto_o0_map.is_file() and json.loads(auto_o0_map.read_text(encoding="utf-8")) == dmap

    auto_sv = wdir / "auto_circt.sv"
    r_auto = run_cmd(
        [
            str(exe),
            "--firtool",
            str(firtool),
            "-I",
            str(inc_dir),
            "--top",
            "HierDebugTop",
            "--debug",
            "-O2",
            "--output",
            str(auto_sv),
            *[str(f) for f in src_files],
        ]
    )
    assert r_auto.returncode == 0, r_auto.stderr
    auto_map = wdir / "auto_circt.debug.json"
    assert auto_map.is_file()
    flat_dmap = json.loads(auto_map.read_text(encoding="utf-8"))
    assert [i["logical_path"] for i in flat_dmap["instances"]] == ["HierDebugTop"]

    auto_sv2 = wdir / "auto_with_dbg_sv.sv"
    paired_dbg_sv = wdir / "paired_dbg.sv"
    r_auto2 = run_cmd(
        [
            str(exe),
            "--firtool",
            str(firtool),
            "-I",
            str(inc_dir),
            "--top",
            "HierDebugTop",
            "--debug",
            "--output",
            str(auto_sv2),
            "--emit-debug-sv",
            str(paired_dbg_sv),
            *[str(f) for f in src_files],
        ]
    )
    assert r_auto2.returncode == 0, r_auto2.stderr
    auto_map2 = wdir / "auto_with_dbg_sv.debug.json"
    assert auto_map2.is_file() and json.loads(auto_map2.read_text(encoding="utf-8")) == dmap


def main() -> int:
    cli = argparse.ArgumentParser(description=__doc__)
    for flag in ("--standalone", "--nsxc", "--firtool", "--circt-verilog", "--verilator"):
        cli.add_argument(flag, type=Path, default=None)
    cli.add_argument("--allow-missing-standalone", action="store_true")
    args = cli.parse_args()
    runners = resolve_compiler_drivers(args)

    anchor = args.nsxc if (args.nsxc and args.nsxc.is_file()) else runners[0][1]
    firtool = discover_exe(args.firtool, "firtool", anchor)
    circt_verilog = discover_exe(args.circt_verilog, "circt-verilog", anchor)
    verilator = discover_exe(args.verilator, "verilator", anchor)

    snapshots: dict[str, tuple[str, str, str, str]] = {}
    ran_verilator = False

    with tempfile.TemporaryDirectory(prefix="nsx_dbg_map_vis_") as td:
        inc_dir, src_files, kw_nsx = _stage_test_sources(Path(td))
        for idx, (label, exe, is_nsxc) in enumerate(runners):
            wdir = Path(td) / label
            wdir.mkdir()
            sv_no_dbg, sv_dbg, dmap = verify_visibility_attribute_gating(
                exe, src_files, inc_dir, circt_verilog, wdir
            )
            verify_debug_map_contents(dmap)
            _verify_decl_o2_and_external_debug_map(exe, inc_dir, src_files, wdir)
            if is_nsxc and firtool is not None:
                _verify_auto_derived_debug_map(exe, firtool, inc_dir, src_files, wdir, dmap)
            if verilator is not None and not ran_verilator:
                verify_verilator_and_vcd_bijection(verilator, sv_no_dbg, sv_dbg, dmap, wdir)
                ran_verilator = True
            kw_sv, kw_map = verify_nsl_keyword_escaped_visibility_and_vcd(
                exe, kw_nsx, circt_verilog, verilator if idx == 0 else None, wdir
            )
            snapshots[label] = (
                sv_dbg.read_text(encoding="utf-8"),
                json.dumps(dmap, sort_keys=True),
                kw_sv,
                kw_map,
            )

    if "standalone" in snapshots and "nsxc" in snapshots:
        assert snapshots["standalone"] == snapshots["nsxc"]
    print(
        f"check_debug_map_visibility: OK (runners={[r[0] for r in runners]}, "
        f"circt_verilog={circt_verilog is not None}, verilator={ran_verilator})"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
