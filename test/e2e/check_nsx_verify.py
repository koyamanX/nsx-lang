#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""E2E tests for VCD/JSON counterexample waveform generation and `nsx verify` (#162)."""
import argparse
import json
from pathlib import Path
import re
import subprocess
import tempfile

REPO_ROOT = Path(__file__).resolve().parents[2]

VCD_VAR_RE = re.compile(
    r"^\$var\s+(wire|reg|string)\s+(\d+)\s+(\S+)\s+(\S+)(?:\s+\[\d+:0\])?\s+\$end$"
)


def parse_vcd_header_and_timestamps(vcd_text: str) -> tuple[dict[str, dict], list[int]]:
    vars_by_name: dict[str, dict] = {}
    timestamps: list[int] = []
    in_defs = True
    for raw in vcd_text.splitlines():
        line = raw.strip()
        if line == "$enddefinitions $end":
            in_defs = False
            continue
        if in_defs:
            m = VCD_VAR_RE.match(line)
            if m:
                vars_by_name[m.group(4)] = {
                    "type": m.group(1),
                    "width": int(m.group(2)),
                    "id": m.group(3),
                }
        elif line.startswith("#") and line[1:].isdigit():
            timestamps.append(int(line[1:]))
    return vars_by_name, timestamps


def verify_reg_fsm_waveforms(cmd_prefix: list[str], tmp: Path, is_nsx_subcmd: bool) -> None:
    reg_fsm = REPO_ROOT / "test" / "sim_runtime" / "reg_fsm_conflict.nsx"
    vcd_path = tmp / "reg_fsm.vcd"
    json_path = tmp / "reg_fsm.json"

    vcd_cmd = list(cmd_prefix) + ["--bound", "5", "--wave", str(vcd_path), str(reg_fsm)]
    p_vcd = subprocess.run(vcd_cmd, capture_output=True, text=True)
    assert p_vcd.returncode != 0
    assert "V6001" in p_vcd.stderr and "V6002" in p_vcd.stderr
    assert vcd_path.is_file()

    vcd_txt = vcd_path.read_text(encoding="utf-8")
    assert "$timescale 1ns $end" in vcd_txt
    assert "$scope module RegFsmConflict $end" in vcd_txt
    assert "$dumpvars" in vcd_txt
    vars_by_name, timestamps = parse_vcd_header_and_timestamps(vcd_txt)
    for expected_sig in (
        "m_clock",
        "p_reset",
        "c1",
        "c2",
        "go_s1",
        "go_s2",
        "r",
        "FSM",
        "FSM_state",
    ):
        assert expected_sig in vars_by_name, f"Missing {expected_sig} in VCD: {vars_by_name}"
    assert vars_by_name["FSM_state"]["type"] == "string"
    # Cycle 0 synchronous register conflict -> post-edge X observation cycle at #10..#20
    assert timestamps == [0, 5, 10, 15, 20], f"Unexpected VCD timestamps: {timestamps}"
    assert f"sS0 {vars_by_name['FSM_state']['id']}" in vcd_txt
    assert f"bxxxx {vars_by_name['r']['id']}" in vcd_txt
    assert f"bxxxx {vars_by_name['r_out']['id']}" in vcd_txt

    json_cmd = list(cmd_prefix) + ["--bound", "5", "--wave", str(json_path), str(reg_fsm)]
    if is_nsx_subcmd:
        json_cmd.insert(-1, "--json")
    p_json = subprocess.run(json_cmd, capture_output=True, text=True)
    assert p_json.returncode != 0
    assert json_path.is_file()
    wave = json.loads(json_path.read_text(encoding="utf-8"))
    assert wave["schema_version"] == "1.0"
    assert wave["module"] == "RegFsmConflict"
    assert wave["overall_status"] == "VIOLATED"
    assert wave["violation_cycle"] == 0
    assert wave["num_cycles"] == 1
    sig_map = {s["display_name"]: s for s in wave["signals"]}
    assert sig_map["FSM"]["state_names"] == ["S0"]
    assert sig_map["c1"]["values_bin"] == ["1"]
    assert sig_map["c2"]["values_bin"] == ["1"]

    if is_nsx_subcmd:
        stdout_rep = json.loads(p_json.stdout)
        assert stdout_rep["overall_status"] == "VIOLATED"


def verify_mem_hazard_and_multicycle_waveforms(cmd_prefix: list[str], tmp: Path) -> None:
    mem_haz = REPO_ROOT / "test" / "sim_runtime" / "mem_hazard.nsx"
    vcd_path = tmp / "mem_haz.vcd"
    json_path = tmp / "mem_haz.json"

    p1 = subprocess.run(
        list(cmd_prefix) + ["--wave", str(vcd_path), str(mem_haz)],
        capture_output=True,
        text=True,
    )
    assert p1.returncode != 0
    assert vcd_path.is_file()
    mem_vcd_txt = vcd_path.read_text(encoding="utf-8")
    vars_by_name, mem_ts = parse_vcd_header_and_timestamps(mem_vcd_txt)
    # Both colliding write ports m_wr0_* and m_wr1_* must appear and transition to X at #10!
    assert "m_wr0_we" in vars_by_name and "m_wr1_we" in vars_by_name
    assert "m_wr0_addr" in vars_by_name and "m_wr1_addr" in vars_by_name
    assert mem_ts == [0, 5, 10, 15, 20], f"Unexpected mem_hazard VCD timestamps: {mem_ts}"
    assert f"bxxxxxxxx {vars_by_name['m_wr0_data']['id']}" in mem_vcd_txt
    assert f"bxxxxxxxx {vars_by_name['m_wr1_data']['id']}" in mem_vcd_txt

    p2 = subprocess.run(
        list(cmd_prefix) + ["--wave", str(json_path), str(mem_haz)],
        capture_output=True,
        text=True,
    )
    assert p2.returncode != 0 and json_path.is_file()
    wave = json.loads(json_path.read_text(encoding="utf-8"))
    assert wave["violated_property"]["req_id"] == "NSX-5.3-031"
    assert len(wave["memory_writes"]) == 2
    assert wave["memory_writes"][0]["addr_hex"] == wave["memory_writes"][1]["addr_hex"]

    # Multi-cycleFSM counterexample: S0 -> S1 -> S2 where conflict only triggers in S2 (cycle 2)
    multi_fsm = tmp / "multi_cycle_fsm.nsx"
    multi_fsm.write_text(
        """\
declare MultiFsm {
    input step, hit1, hit2;
    output out_v[4];
}
module MultiFsm {
    reg acc[4] = 4'd0;
    state_name INIT, STEP1, DANGER;
    first_state INIT;
    out_v = acc;
    state INIT {
        if (step) {
            acc := 4'd1;
            goto STEP1;
        }
    }
    state STEP1 {
        if (step) {
            acc := 4'd2;
            goto DANGER;
        }
    }
    state DANGER {
        if (hit1) acc := 4'd9;
        if (hit2) acc := 4'd11;
    }
}
""",
        encoding="utf-8",
    )
    mc_vcd = tmp / "multi_fsm.vcd"
    mc_json = tmp / "multi_fsm.json"
    assert (
        subprocess.run(
            list(cmd_prefix) + ["--wave", str(mc_vcd), str(multi_fsm)],
            capture_output=True,
            text=True,
        ).returncode
        != 0
    )
    assert (
        subprocess.run(
            list(cmd_prefix) + ["--wave", str(mc_json), str(multi_fsm)],
            capture_output=True,
            text=True,
        ).returncode
        != 0
    )
    mc_vars, mc_ts = parse_vcd_header_and_timestamps(mc_vcd.read_text(encoding="utf-8"))
    # Shortest violation at cycle 2 -> post-edge X observation cycle at #30..#40
    assert mc_ts == [0, 5, 10, 15, 20, 25, 30, 35, 40], f"Unexpected multi-cycle VCD timestamps: {mc_ts}"
    mc_txt = mc_vcd.read_text(encoding="utf-8")
    st_id = mc_vars["FSM_state"]["id"]
    assert f"sINIT {st_id}" in mc_txt
    assert f"sSTEP1 {st_id}" in mc_txt
    assert f"sDANGER {st_id}" in mc_txt
    assert f"bxxxx {mc_vars['acc']['id']}" in mc_txt

    mc_wave = json.loads(mc_json.read_text(encoding="utf-8"))
    assert mc_wave["violation_cycle"] == 2
    assert mc_wave["num_cycles"] == 3
    mc_sigs = {s["display_name"]: s for s in mc_wave["signals"]}
    assert mc_sigs["FSM"]["state_names"] == ["INIT", "STEP1", "DANGER"]
    assert mc_sigs["acc"]["values_hex"] == ["0", "1", "2"]

    # VCD reference-name collision check: user output `m_wr0_we` + memory `m` write channel
    collide_src = tmp / "vcd_name_collide.nsx"
    collide_src.write_text(
        """\
declare VcdCollide {
    input we1, we2, a[2], d1[4], d2[4];
    output m_wr0_we;
}
module VcdCollide {
    mem m[4][4];
    m_wr0_we = we1;
    if (we1) m[a] := d1;
    if (we2) m[a] := d2;
}
""",
        encoding="utf-8",
    )
    col_vcd = tmp / "collide.vcd"
    assert (
        subprocess.run(
            list(cmd_prefix) + ["--wave", str(col_vcd), str(collide_src)],
            capture_output=True,
            text=True,
        ).returncode
        != 0
    )
    col_vars, _ = parse_vcd_header_and_timestamps(col_vcd.read_text(encoding="utf-8"))
    assert "m_wr0_we" in col_vars and "m_wr0_we_1" in col_vars
    assert col_vars["m_wr0_we"]["id"] != col_vars["m_wr0_we_1"]["id"]

    # 4-state 'x' VCD checks for 1-bit reg (V6001), FSM (V6002), OOB read (V6004), and multi-driver (V6005)
    reg1_src = tmp / "reg1_conflict.nsx"
    reg1_src.write_text(
        "declare R1 { input a, b; output y; }\n"
        "module R1 { reg f = 1'b0; if (a) f := 1'b1; if (b) f := 1'b0; y = f; }\n",
        encoding="utf-8",
    )
    reg1_vcd = tmp / "reg1.vcd"
    assert subprocess.run(list(cmd_prefix) + ["--wave", str(reg1_vcd), str(reg1_src)], capture_output=True, text=True).returncode != 0
    reg1_txt = reg1_vcd.read_text(encoding="utf-8")
    reg1_vars, reg1_ts = parse_vcd_header_and_timestamps(reg1_txt)
    assert reg1_ts == [0, 5, 10, 15, 20]
    assert f"x{reg1_vars['f']['id']}" in reg1_txt

    fsm_src = tmp / "fsm_only_conflict.nsx"
    fsm_src.write_text(
        "declare FsmX { input g1, g2; output y[2]; }\n"
        "module FsmX {\n"
        "    state_name S0, S1, S2;\n"
        "    state S0 y = 2'd0;\n"
        "    state S1 y = 2'd1;\n"
        "    state S2 y = 2'd2;\n"
        "    if (g1) goto S1;\n"
        "    if (g2) goto S2;\n"
        "}\n",
        encoding="utf-8",
    )
    fsm_vcd = tmp / "fsm_only.vcd"
    assert subprocess.run(list(cmd_prefix) + ["--wave", str(fsm_vcd), str(fsm_src)], capture_output=True, text=True).returncode != 0
    fsm_txt = fsm_vcd.read_text(encoding="utf-8")
    fsm_vars, fsm_ts = parse_vcd_header_and_timestamps(fsm_txt)
    assert fsm_ts == [0, 5, 10, 15, 20]
    assert f"bxx {fsm_vars['FSM']['id']}" in fsm_txt
    assert f"sX {fsm_vars['FSM_state']['id']}" in fsm_txt

    oob_src = tmp / "oob_read.nsx"
    oob_src.write_text(
        "declare OobRead { input idx[3]; output y[4]; }\n"
        "module OobRead { mem rom[4][4]; y = rom[idx]; }\n",
        encoding="utf-8",
    )
    oob_vcd = tmp / "oob_read.vcd"
    assert subprocess.run(list(cmd_prefix) + ["--wave", str(oob_vcd), str(oob_src)], capture_output=True, text=True).returncode != 0
    oob_txt = oob_vcd.read_text(encoding="utf-8")
    oob_vars, oob_ts = parse_vcd_header_and_timestamps(oob_txt)
    assert oob_ts == [0, 5, 10]
    assert "rom_oob_read" in oob_vars
    assert f"x{oob_vars['rom_oob_read']['id']}" in oob_txt

    md_src = tmp / "multi_drv.nsx"
    md_src.write_text(
        "declare MultiDrv { input c1, c2; output bus[4]; }\n"
        "module MultiDrv { if (c1) bus = 4'hA; if (c2) bus = 4'h5; }\n",
        encoding="utf-8",
    )
    md_vcd = tmp / "multi_drv.vcd"
    assert subprocess.run(list(cmd_prefix) + ["--wave", str(md_vcd), str(md_src)], capture_output=True, text=True).returncode != 0
    md_txt = md_vcd.read_text(encoding="utf-8")
    md_vars, md_ts = parse_vcd_header_and_timestamps(md_txt)
    assert md_ts == [0, 5, 10]
    assert f"bxxxx {md_vars['bus']['id']}" in md_txt

    # Stale --wave file removal & SAFE_BOUNDED / PROVED status output when no violation occurs
    safe_src = tmp / "safe_no_cex.nsx"
    safe_src.write_text(
        "declare SafeMod { input en; output y[4]; }\n"
        "module SafeMod { reg r[4] = 4'd0; if (en) r := r + 4'd1; y = r; }\n",
        encoding="utf-8",
    )
    stale_vcd = tmp / "stale.vcd"
    stale_vcd.write_text("STALE_PREVIOUS_VCD\n", encoding="utf-8")
    p_safe = subprocess.run(
        list(cmd_prefix) + ["--bound", "4", "--wave", str(stale_vcd), str(safe_src)],
        capture_output=True,
        text=True,
    )
    assert p_safe.returncode == 0, p_safe.stderr
    assert not stale_vcd.exists(), "Stale --wave file must be removed when verification is safe"
    combined_out = p_safe.stdout + p_safe.stderr
    assert "module 'SafeMod' SAFE (mode=bmc, bound=4" in combined_out

    stale_vcd.write_text("STALE_PREVIOUS_VCD_2\n", encoding="utf-8")
    p_proved = subprocess.run(
        list(cmd_prefix) + ["--prove", "--bound", "4", "--wave", str(stale_vcd), str(safe_src)],
        capture_output=True,
        text=True,
    )
    assert p_proved.returncode == 0, p_proved.stderr
    assert not stale_vcd.exists(), "Stale --wave file must be removed when --prove succeeds"
    assert "module 'SafeMod' PROVED (mode=k-induction, bound=4" in (p_proved.stdout + p_proved.stderr)

    # Post-edge state updates for healthy register + dependent X output, OOB write X,
    # multi-FSM identity isolation, and generate-unrolled memory write port isolation
    post_edge_src = tmp / "post_edge_healthy.nsx"
    post_edge_src.write_text(
        "declare PostEdge { input c1, c2; output bad_out[4], ok_out[4]; }\n"
        "module PostEdge {\n"
        "    reg bad_r[4] = 4'd0;\n"
        "    reg healthy[4] = 4'd0;\n"
        "    healthy := 4'd3;\n"
        "    if (c1) bad_r := 4'd1;\n"
        "    if (c2) bad_r := 4'd2;\n"
        "    bad_out = bad_r;\n"
        "    ok_out = healthy;\n"
        "}\n",
        encoding="utf-8",
    )
    pe_vcd = tmp / "post_edge.vcd"
    assert subprocess.run(list(cmd_prefix) + ["--wave", str(pe_vcd), str(post_edge_src)], capture_output=True, text=True).returncode != 0
    pe_txt = pe_vcd.read_text(encoding="utf-8")
    pe_vars, _ = parse_vcd_header_and_timestamps(pe_txt)
    assert f"bxxxx {pe_vars['bad_r']['id']}" in pe_txt
    assert f"bxxxx {pe_vars['bad_out']['id']}" in pe_txt
    assert f"b0011 {pe_vars['healthy']['id']}" in pe_txt
    assert f"b0011 {pe_vars['ok_out']['id']}" in pe_txt

    oob_wr_src = tmp / "oob_write_only.nsx"
    oob_wr_src.write_text(
        "declare OobWr { input we, idx[3], d[4]; output y; }\n"
        "module OobWr { mem m[4][4]; if (we) m[idx] := d; y = we; }\n",
        encoding="utf-8",
    )
    oob_wr_vcd = tmp / "oob_wr.vcd"
    assert subprocess.run(list(cmd_prefix) + ["--wave", str(oob_wr_vcd), str(oob_wr_src)], capture_output=True, text=True).returncode != 0
    oob_wr_txt = oob_wr_vcd.read_text(encoding="utf-8")
    oob_wr_vars, oob_wr_ts = parse_vcd_header_and_timestamps(oob_wr_txt)
    assert oob_wr_ts == [0, 5, 10, 15, 20]
    assert "m_wr0_data" in oob_wr_vars
    assert f"bxxxx {oob_wr_vars['m_wr0_data']['id']}" in oob_wr_txt

    two_fsm_src = tmp / "two_fsms.nsx"
    two_fsm_src.write_text(
        "declare ChildOk { output s[2]; }\n"
        "module ChildOk {\n"
        "    state_name A0, A1;\n"
        "    state A0 { s = 2'd0; goto A1; }\n"
        "    state A1 { s = 2'd1; }\n"
        "}\n"
        "declare TwoFsms { input g1, g2; output y[2]; }\n"
        "module TwoFsms {\n"
        "    ChildOk ok_u;\n"
        "    state_name S0, S1, S2;\n"
        "    state S0 y = ok_u.s;\n"
        "    state S1 y = 2'd1;\n"
        "    state S2 y = 2'd2;\n"
        "    if (g1) goto S1;\n"
        "    if (g2) goto S2;\n"
        "}\n",
        encoding="utf-8",
    )
    tf_vcd = tmp / "two_fsms.vcd"
    assert subprocess.run(list(cmd_prefix) + ["--wave", str(tf_vcd), str(two_fsm_src)], capture_output=True, text=True).returncode != 0
    tf_txt = tf_vcd.read_text(encoding="utf-8")
    tf_vars, _ = parse_vcd_header_and_timestamps(tf_txt)
    assert "FSM_state" in tf_vars and "FSM_1_state" in tf_vars
    # Only the parent conflicting FSM becomes sX; ChildOk's FSM transitions cleanly to A1!
    assert (f"sX {tf_vars['FSM_state']['id']}" in tf_txt) ^ (f"sX {tf_vars['FSM_1_state']['id']}" in tf_txt)
    assert f"sA1 {tf_vars['FSM_state']['id']}" in tf_txt or f"sA1 {tf_vars['FSM_1_state']['id']}" in tf_txt

    gen_mem_src = tmp / "gen_mem_3ports.nsx"
    gen_mem_src.write_text(
        "declare GenMem { input a[2], d[4]; output y; }\n"
        "module GenMem {\n"
        "    mem m[4][4];\n"
        "    integer i;\n"
        "    generate (i = 0; i < 3; i = i + 1) {\n"
        "        m[a + (i >> 1)] := d;\n"
        "    }\n"
        "    y = a[0];\n"
        "}\n",
        encoding="utf-8",
    )
    gm_vcd = tmp / "gen_mem.vcd"
    assert subprocess.run(list(cmd_prefix) + ["--wave", str(gm_vcd), str(gen_mem_src)], capture_output=True, text=True).returncode != 0
    gm_txt = gm_vcd.read_text(encoding="utf-8")
    gm_vars, _ = parse_vcd_header_and_timestamps(gm_txt)
    assert f"bxxxx {gm_vars['m_wr0_data']['id']}" in gm_txt
    assert f"bxxxx {gm_vars['m_wr1_data']['id']}" in gm_txt
    assert f"bxxxx {gm_vars['m_wr2_data']['id']}" not in gm_txt


def verify_standalone_and_nsxc_edge_cases(
    standalone: Path | None, nsxc: Path | None, tmp: Path
) -> None:
    sim_conflict = tmp / "sim_conflict.nsx"
    sim_conflict.write_text(
        """\
declare SimOnly simulation {
    input c1, c2;
    output y[4];
}
module SimOnly {
    reg r[4] = 4'd0;
    if (c1) r := 4'd1;
    if (c2) r := 4'd2;
    y = r;
}
""",
        encoding="utf-8",
    )
    for idx, exe in enumerate(p for p in (standalone, nsxc) if p is not None and p.is_file()):
        # `--wave` alone (without `--verify`) must enable checkOnly so `simulation` modules verify
        sim_vcd = tmp / f"sim_only_{idx}.vcd"
        r_sim = subprocess.run(
            [str(exe), "--wave", str(sim_vcd), str(sim_conflict)],
            capture_output=True,
            text=True,
        )
        assert r_sim.returncode != 0
        assert "V6001" in r_sim.stderr and "E5001" not in r_sim.stderr
        assert sim_vcd.is_file()

        # When `--wave` points to an existing directory (write failure), diagnostics &
        # `--diagnostics-json` must still be flushed before returning nonzero!
        bad_dir_vcd = tmp / f"dir_wave_{idx}.vcd"
        bad_dir_vcd.mkdir(exist_ok=True)
        diag_json = tmp / f"flushed_diag_{idx}.json"
        r_fail = subprocess.run(
            [
                str(exe),
                "--wave",
                str(bad_dir_vcd),
                "--diagnostics-json",
                str(diag_json),
                str(sim_conflict),
            ],
            capture_output=True,
            text=True,
        )
        assert r_fail.returncode != 0
        assert "V6001" in r_fail.stderr
        assert diag_json.is_file()
        assert any(d["code"] == "V6001" for d in json.loads(diag_json.read_text(encoding="utf-8")))


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--nsx", type=Path, default=None)
    ap.add_argument("--standalone", type=Path, default=None)
    ap.add_argument("--nsxc", type=Path, default=None)
    args = ap.parse_args()

    invocations: list[tuple[str, list[str], bool]] = []
    if args.nsx is not None and args.nsx.is_file():
        invocations.append(("nsx_verify", [str(args.nsx), "verify"], True))
    if args.standalone is not None and args.standalone.is_file():
        invocations.append(("standalone", [str(args.standalone), "--verify"], False))
    elif args.nsxc is not None and args.nsxc.is_file():
        invocations.append(("nsxc", [str(args.nsxc), "--verify"], False))

    assert invocations, "No executable runner found for check_nsx_verify.py"

    with tempfile.TemporaryDirectory(prefix="nsx_verify_wave_") as td:
        tmp = Path(td)
        for name, cmd_prefix, is_nsx_subcmd in invocations:
            sub = tmp / name
            sub.mkdir(parents=True, exist_ok=True)
            verify_reg_fsm_waveforms(cmd_prefix, sub, is_nsx_subcmd)
            verify_mem_hazard_and_multicycle_waveforms(cmd_prefix, sub)
        verify_standalone_and_nsxc_edge_cases(args.standalone, args.nsxc, tmp)

    print("check_nsx_verify: VCD/JSON counterexample waveforms & nsx verify passed")


if __name__ == "__main__":
    main()
