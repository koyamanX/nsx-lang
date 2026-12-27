#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Binary E2E verification for lib/Diagram, `nsx diagram`, and `--emit-diagram` (#172)."""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET


BLOCK_DESIGN_NSX = """\
declare DspCore {
    input sample_in[16];
    input cmd_op[8];
    output sample_out[16];
    output cmd_ack[8];
    output irq_code[4];
    func_in issue(cmd_op) : cmd_ack;
    func_out raise_irq(irq_code);
}
module DspCore {
    reg acc[16] = 16'h0000;
    sample_out = acc ^ sample_in;
    func issue {
        acc := sample_in + {8'h00, cmd_op};
        if (cmd_op == 8'hFF) {
            raise_irq(4'hA);
        }
        return cmd_op ^ 8'h55;
    }
}

declare AudioHub {
    input kick;
    input stream_x[16];
    input host_cmd[8];
    output stream_y[16];
    output host_resp[8];
    output alert_vec[4];
    func_in host_exec(host_cmd) : host_resp;
    func_out host_alert(alert_vec);
}
module AudioHub {
    DspCore u_stage0, u_stage1;
    wire mid_stream[16];

    u_stage0.sample_in = stream_x;
    mid_stream = u_stage0.sample_out;
    u_stage1.sample_in = mid_stream;
    stream_y = u_stage1.sample_out;

    if (kick) {
        u_stage1.issue(8'h01);
    }

    func host_exec {
        return u_stage0.issue(host_cmd);
    }
    func u_stage0.raise_irq {
        u_stage1.issue({4'h0, u_stage0.irq_code});
        host_alert(u_stage0.irq_code);
    }
    func u_stage1.raise_irq {
        alert_vec = u_stage1.irq_code;
    }
}
"""

FSM_DESIGN_NSX = """\
declare PacketFsm {
    input start_req;
    input abort_req;
    input byte_cnt[8];
    input mode_bits[2];
    output busy_flag;
}
module PacketFsm {
    reg seen[8] = 8'd0;
    state_name S_RESET, S_HEADER, S_PAYLOAD, S_DONE;
    first_state S_RESET;

    busy_flag = (seen != 8'd0);

    state S_RESET {
        if (start_req && !abort_req) {
            seen := 8'd1;
            goto S_HEADER;
        }
    }
    state S_HEADER {
        alt {
            abort_req || (byte_cnt < 8'd4): goto S_RESET;
            (byte_cnt >= 8'd4) && (byte_cnt > 8'd0) && ((mode_bits & 2'b01) != 2'b00): goto S_PAYLOAD;
            else: goto S_DONE;
        }
    }
    state S_PAYLOAD {
        seen := seen + 8'd1;
        if (seen >= byte_cnt) {
            goto S_DONE;
        } else {
            goto S_PAYLOAD;
        }
    }
    state S_DONE {
        seen := 8'd0;
        goto S_RESET;
    }
}
"""

FLOW_DESIGN_NSX = """\
declare PipelineFlow {
    input go_flow;
    input retry_flag;
    input keep_spinning;
    input seed_in[8];
    output result_out[8];
}
module PipelineFlow {
    reg work_reg[8] = 8'h00;
    reg seq_acc[8] = 8'h00;
    proc_name p_prepare(work_reg), p_commit(work_reg);
    state_name F_WAIT, F_ACTIVE;
    first_state F_WAIT;

    result_out = work_reg ^ seq_acc;

    state F_WAIT {
        if (go_flow) {
            p_prepare(seed_in);
            goto F_ACTIVE;
        }
    }
    state F_ACTIVE {
        goto F_WAIT;
    }

    proc p_prepare {
        p_commit(work_reg + 8'h03);
    }
    proc p_commit {
        seq {
            work_reg := work_reg ^ 8'h1F;
            while (keep_spinning) {
                work_reg := work_reg + 8'h01;
            }
            finish;
        }
    }

    if (go_flow) {
        seq {
            label_name L_RETRY;
            seq_acc := 8'h10;
            L_RETRY:
            p_prepare(seq_acc);
            if (retry_flag) {
                goto L_RETRY;
            }
            seq_acc := seq_acc + 8'h01;
        }
    }
}
"""


def invoke_cmd(args: list[str], cwd: Path | None = None) -> subprocess.CompletedProcess[str]:
    return subprocess.run(args, cwd=cwd, capture_output=True, text=True)


def check_loc_fields(loc: object, expected_suffix: str, ctx: str) -> None:
    assert isinstance(loc, dict), f"missing loc object in {ctx}: {loc!r}"
    file_val = loc.get("file")
    line_val = loc.get("line")
    col_val = loc.get("column")
    assert isinstance(file_val, str) and file_val.endswith(expected_suffix), (
        f"unexpected loc.file in {ctx}: {loc!r} (expected suffix {expected_suffix!r})"
    )
    assert isinstance(line_val, int) and line_val >= 1, f"invalid loc.line in {ctx}: {loc!r}"
    assert isinstance(col_val, int) and col_val >= 1, f"invalid loc.column in {ctx}: {loc!r}"


def verify_svg_xml(svg_text: str, expected_kind: str, expected_mod: str) -> ET.Element:
    assert svg_text.lstrip().startswith("<svg "), f"not an SVG root: {svg_text[:120]!r}"
    root = ET.fromstring(svg_text)
    assert root.tag == "{http://www.w3.org/2000/svg}svg", f"unexpected tag {root.tag}"
    assert root.attrib.get("data-diagram-kind") == expected_kind
    assert root.attrib.get("data-module") == expected_mod
    assert int(root.attrib.get("data-source-line", "0")) >= 1
    mapped_groups = [
        elem
        for elem in root.iter("{http://www.w3.org/2000/svg}g")
        if "data-source-file" in elem.attrib and "data-source-line" in elem.attrib
    ]
    assert len(mapped_groups) >= 3, "expected SVG <g> elements with data-source-* attributes"
    for g in mapped_groups:
        assert int(g.attrib["data-source-line"]) >= 1
        assert int(g.attrib["data-source-col"]) >= 1
    return root


def verify_block_views(work: Path, nsx_bin: Path | None, standalone_bin: Path | None) -> None:
    src = work / "audio_hub.nsx"
    src.write_text(BLOCK_DESIGN_NSX, encoding="utf-8")

    def emit(fmt: str) -> str:
        if nsx_bin is not None:
            res = invoke_cmd([str(nsx_bin), "diagram", "--kind", "block", "--format", fmt, str(src)])
            assert res.returncode == 0, res.stderr
            text = res.stdout
            if standalone_bin is not None:
                s_res = invoke_cmd(
                    [
                        str(standalone_bin),
                        "--diagram-kind",
                        "block",
                        "--diagram-format",
                        fmt,
                        "--emit-diagram",
                        "-",
                        str(src),
                    ]
                )
                assert s_res.returncode == 0, s_res.stderr
                assert s_res.stdout == text, f"standalone vs nsx mismatch for block/{fmt}"
            return text
        assert standalone_bin is not None
        s_res = invoke_cmd(
            [
                str(standalone_bin),
                "--diagram-kind",
                "block",
                "--diagram-format",
                fmt,
                "--emit-diagram",
                "-",
                str(src),
            ]
        )
        assert s_res.returncode == 0, s_res.stderr
        return s_res.stdout

    payload = json.loads(emit("json"))
    assert payload["schema_version"] == "1.0"
    assert payload["kind"] == "block"
    assert payload["module"] == "AudioHub"
    check_loc_fields(payload["loc"], "audio_hub.nsx", "block.root")
    nodes = payload["children"]
    assert nodes == payload["nodes"]
    node_kinds = {n["id"]: n["kind"] for n in nodes}
    assert "inst_u_stage0" in node_kinds and node_kinds["inst_u_stage0"] == "instance"
    assert "inst_u_stage1" in node_kinds and node_kinds["inst_u_stage1"] == "instance"
    assert "ctrl_in_host_exec" in node_kinds
    assert "ctrl_out_host_alert" in node_kinds

    for n in nodes:
        check_loc_fields(n["loc"], "audio_hub.nsx", f"node({n['id']})")
        for p in n["ports"]:
            check_loc_fields(p["loc"], "audio_hub.nsx", f"port({p['id']})")
            assert p["port_kind"] in ("data", "control")

    u0 = next(n for n in nodes if n["id"] == "inst_u_stage0")
    port_by_name = {p["name"]: p for p in u0["ports"]}
    assert port_by_name["sample_in"]["port_kind"] == "data"
    assert port_by_name["sample_in"]["bit_width"] == 16
    assert port_by_name["issue"]["port_kind"] == "control"
    assert port_by_name["issue"]["control_kind"] == "func_in"
    assert port_by_name["raise_irq"]["port_kind"] == "control"
    assert port_by_name["raise_irq"]["control_kind"] == "func_out"

    edges = payload["edges"]
    data_edges = [e for e in edges if e["edge_kind"] == "data"]
    ctrl_edges = [e for e in edges if e["edge_kind"] == "control"]
    assert len(data_edges) >= 5
    assert len(ctrl_edges) >= 4
    for e in data_edges:
        assert e["style"] == "solid"
        check_loc_fields(e["loc"], "audio_hub.nsx", f"data_edge({e['id']})")
    for e in ctrl_edges:
        assert e["style"] == "dashed"
        check_loc_fields(e["loc"], "audio_hub.nsx", f"ctrl_edge({e['id']})")

    assert any(
        e["source_node"] == "inst_u_stage0"
        and e["target_node"] == "inst_u_stage1"
        and e["edge_kind"] == "data"
        and "mid_stream[16]" in e["label"]
        for e in data_edges
    )
    assert any(
        e["source_node"] == "ctrl_in_host_exec"
        and e["target_node"] == "inst_u_stage0"
        and e["control_kind"] == "func_in"
        for e in ctrl_edges
    )
    assert any(
        e["source_node"] == "inst_u_stage0"
        and e["target_node"] == "inst_u_stage1"
        and e["edge_kind"] == "control"
        for e in ctrl_edges
    )
    assert any(
        e["source_node"] == "inst_u_stage0"
        and e["target_node"] == "ctrl_out_host_alert"
        and e["control_kind"] == "func_out"
        for e in ctrl_edges
    )

    svg_text = emit("svg")
    svg_root = verify_svg_xml(svg_text, "block", "AudioHub")
    assert "nsx-edge-data" in svg_text
    assert "nsx-edge-control" in svg_text
    assert 'stroke-dasharray="6,4"' in svg_text
    assert "nsx-port-control" in svg_text
    ctrl_polygons = [
        el
        for el in svg_root.iter("{http://www.w3.org/2000/svg}polygon")
        if el.attrib.get("class") == "nsx-port-control"
    ]
    assert len(ctrl_polygons) >= 4

    mmd_text = emit("mermaid")
    assert mmd_text.startswith("flowchart LR\n")
    assert " -->" in mmd_text
    assert " -.->" in mmd_text
    assert '["u_stage0 : DspCore"]' in mmd_text


def verify_fsm_views(work: Path, nsx_bin: Path | None, standalone_bin: Path | None) -> None:
    src = work / "packet_fsm.nsx"
    src.write_text(FSM_DESIGN_NSX, encoding="utf-8")

    runner = (
        [str(nsx_bin), "diagram", "--kind", "fsm"]
        if nsx_bin is not None
        else [str(standalone_bin), "--diagram-kind", "fsm", "--emit-diagram", "-"]
    )

    def run_fmt(fmt: str) -> str:
        flag = "--format" if nsx_bin is not None else "--diagram-format"
        res = invoke_cmd([*runner, flag, fmt, str(src)])
        assert res.returncode == 0, res.stderr
        return res.stdout

    fsm_json = json.loads(run_fmt("json"))
    assert fsm_json["kind"] == "fsm"
    assert fsm_json["module"] == "PacketFsm"
    state_nodes = [n for n in fsm_json["nodes"] if n["kind"] == "fsm_state"]
    state_labels = [n["label"] for n in state_nodes]
    assert state_labels == ["S_RESET", "S_HEADER", "S_PAYLOAD", "S_DONE"]
    init_states = [n["label"] for n in state_nodes if n["is_initial"]]
    assert init_states == ["S_RESET"]
    for n in fsm_json["nodes"]:
        check_loc_fields(n["loc"], "packet_fsm.nsx", f"fsm_node({n['id']})")

    edges = fsm_json["edges"]
    assert len(edges) >= 7
    for e in edges:
        assert e["edge_kind"] == "transition"
        check_loc_fields(e["loc"], "packet_fsm.nsx", f"fsm_edge({e['id']})")
    edge_labels = [e["label"] for e in edges]
    assert any("start_req && !abort_req" in lbl for lbl in edge_labels)
    assert any("<" in lbl and "||" in lbl for lbl in edge_labels)
    assert any(">=" in lbl and ">" in lbl and "&" in lbl for lbl in edge_labels)

    fsm_svg = run_fmt("svg")
    verify_svg_xml(fsm_svg, "fsm", "PacketFsm")
    assert "&amp;&amp;" in fsm_svg
    assert "&lt;" in fsm_svg
    assert "&gt;" in fsm_svg

    fsm_mmd = run_fmt("mermaid")
    assert fsm_mmd.startswith("stateDiagram-v2\n")
    assert "  [*] --> S_RESET\n" in fsm_mmd
    assert "S_RESET --> S_HEADER : start_req && !abort_req" in fsm_mmd
    assert "S_DONE --> S_RESET\n" in fsm_mmd


def verify_flow_views(work: Path, nsx_bin: Path | None, standalone_bin: Path | None) -> None:
    src = work / "pipeline_flow.nsx"
    src.write_text(FLOW_DESIGN_NSX, encoding="utf-8")

    sim_delay_src = work / "sim_delay_flow.nsx"
    sim_delay_src.write_text(
        "declare DelayBench simulation {}\n"
        "module DelayBench {\n"
        "    reg step_r[4] = 4'd0;\n"
        "    _init {\n"
        "        step_r := 4'd1;\n"
        "        _delay(3);\n"
        "        step_r := 4'd2;\n"
        "    }\n"
        "}\n",
        encoding="utf-8",
    )

    def run_flow(target_src: Path, fmt: str) -> str:
        if nsx_bin is not None:
            res = invoke_cmd(
                [str(nsx_bin), "diagram", "--kind", "flow", "--format", fmt, str(target_src)]
            )
        else:
            assert standalone_bin is not None
            res = invoke_cmd(
                [
                    str(standalone_bin),
                    "--diagram-kind",
                    "flow",
                    "--diagram-format",
                    fmt,
                    "--emit-diagram",
                    "-",
                    str(target_src),
                ]
            )
        assert res.returncode == 0, res.stderr
        return res.stdout

    flow_json = json.loads(run_flow(src, "json"))
    assert flow_json["kind"] == "flow"
    assert flow_json["module"] == "PipelineFlow"
    kinds = {n["kind"] for n in flow_json["nodes"]}
    assert {"proc", "proc_trigger", "proc_finish", "seq_entry", "seq_stage"}.issubset(kinds)
    for n in flow_json["nodes"]:
        check_loc_fields(n["loc"], "pipeline_flow.nsx", f"flow_node({n['id']})")
    for e in flow_json["edges"]:
        assert e["edge_kind"] == "flow"
        check_loc_fields(e["loc"], "pipeline_flow.nsx", f"flow_edge({e['id']})")

    assert any(
        e["source_node"] == "proc_p_prepare" and e["target_node"] == "proc_p_commit"
        for e in flow_json["edges"]
    )
    assert any(e["target_node"].startswith("finish_") for e in flow_json["edges"])
    assert any(
        n["kind"] == "seq_stage" and n["properties"].get("waits_for_proc") == "p_prepare"
        for n in flow_json["nodes"]
    )
    assert any(
        e["style"] == "dashed" and e["label"] == "loop_back" for e in flow_json["edges"]
    )
    assert any(
        e["style"] == "dashed" and e["label"] == "retry_flag" for e in flow_json["edges"]
    )

    delay_json = json.loads(run_flow(sim_delay_src, "json"))
    assert any(
        n["kind"] == "seq_stage" and n["properties"].get("delay_cycles") == "3"
        for n in delay_json["nodes"]
    )

    flow_svg = run_flow(src, "svg")
    verify_svg_xml(flow_svg, "flow", "PipelineFlow")

    flow_mmd = run_flow(src, "mermaid")
    assert flow_mmd.startswith("flowchart TD\n")
    assert " -->" in flow_mmd
    assert " -.->" in flow_mmd


def verify_cli_modes_and_errors(
    work: Path, nsx_bin: Path | None, standalone_bin: Path | None
) -> None:
    if standalone_bin is not None:
        s_src = work / "standalone_ext.nsx"
        s_src.write_text(FSM_DESIGN_NSX, encoding="utf-8")
        out_svg = work / "auto_inferred.svg"
        res = invoke_cmd(
            [str(standalone_bin), "--diagram-kind=fsm", f"--emit-diagram={out_svg}", str(s_src)]
        )
        assert res.returncode == 0, res.stderr
        verify_svg_xml(out_svg.read_text(encoding="utf-8"), "fsm", "PacketFsm")

        bad_ext = invoke_cmd(
            [str(standalone_bin), "--emit-diagram", str(work / "bad.xyz"), str(s_src)]
        )
        assert bad_ext.returncode != 0
        orphan = invoke_cmd([str(standalone_bin), "--diagram-kind", "fsm", str(s_src)])
        assert orphan.returncode != 0

    if nsx_bin is None:
        return

    proj = work / "pkg_proj"
    sub_dir = proj / "rtl" / "sub"
    inc_dir = proj / "include"
    sub_dir.mkdir(parents=True)
    inc_dir.mkdir(parents=True)
    (inc_dir / "widths.nsxh").write_text("#define BUS_W 8\n", encoding="utf-8")
    (proj / "rtl" / "leaf.nsx").write_text(
        '#include "widths.nsxh"\n'
        "declare LeafMod { input d[BUS_W]; output q[BUS_W]; }\n"
        "module LeafMod { q = d; }\n",
        encoding="utf-8",
    )
    (proj / "rtl" / "top.nsx").write_text(
        '#include "widths.nsxh"\n'
        "declare TopMod { input x[BUS_W]; output y[BUS_W]; }\n"
        "module TopMod { LeafMod u0; u0.d = x; y = u0.q; }\n",
        encoding="utf-8",
    )
    (proj / "nsx.toml").write_text(
        '[package]\nname = "diag_pkg"\n\n'
        '[build]\nsources = ["rtl/leaf.nsx", "rtl/top.nsx"]\ntop = "TopMod"\n',
        encoding="utf-8",
    )

    # Upward manifest discovery + -I override + extension format inference (.svg, .mmd, .json)
    svg_out = work / "manifest_top.svg"
    res_svg = invoke_cmd(
        [str(nsx_bin), "diagram", "-I", "../..", "-I", "../../include", "--output", str(svg_out)],
        cwd=sub_dir,
    )
    assert res_svg.returncode == 0, res_svg.stderr
    verify_svg_xml(svg_out.read_text(encoding="utf-8"), "block", "TopMod")

    mmd_out = work / "manifest_leaf.mmd"
    res_mmd = invoke_cmd(
        [
            str(nsx_bin),
            "diagram",
            "--top",
            "LeafMod",
            "-I",
            str(inc_dir),
            "--output",
            str(mmd_out),
        ],
        cwd=proj,
    )
    assert res_mmd.returncode == 0, res_mmd.stderr
    assert mmd_out.read_text(encoding="utf-8").startswith("flowchart LR\n")

    # Compile error preserves pre-existing --output file and exits with 1
    broken = work / "broken.nsx"
    broken.write_text(
        "declare Bad { input a; output b; }\nmodule Bad { b = missing_sig; }\n",
        encoding="utf-8",
    )
    sentinel = "PRESERVED_PRIOR_DIAGRAM_CONTENT\n"
    preserved_out = work / "keep_me.json"
    preserved_out.write_text(sentinel, encoding="utf-8")
    err_res = invoke_cmd(
        [str(nsx_bin), "diagram", "--output", str(preserved_out), str(broken)]
    )
    assert err_res.returncode == 1
    assert preserved_out.read_text(encoding="utf-8") == sentinel

    # Invalid flags, unknown extensions, path collisions, and directory targets exit with 2
    for bad_args in (
        ["--kind", "unknown", str(proj / "rtl" / "top.nsx")],
        ["--format", "dot", str(proj / "rtl" / "top.nsx")],
        ["--unknown-flag"],
        ["--output", str(work / "unknown.ext"), str(proj / "rtl" / "top.nsx")],
        ["--format", "json", "--output", str(work), str(proj / "rtl" / "top.nsx")],
        [
            "-I",
            str(inc_dir),
            "--format",
            "json",
            "--output",
            str(proj / "rtl" / "top.nsx"),
            str(proj / "rtl" / "top.nsx"),
        ],
        [
            "-I",
            str(inc_dir),
            "--format",
            "json",
            "--output",
            str(inc_dir / "widths.nsxh"),
            str(proj / "rtl" / "leaf.nsx"),
        ],
    ):
        rc2 = invoke_cmd([str(nsx_bin), "diagram", *bad_args], cwd=work)
        assert rc2.returncode == 2, f"expected rc=2 for {bad_args}, got {rc2.returncode}"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--nsx", type=Path, default=None)
    parser.add_argument("--standalone", type=Path, default=None)
    args = parser.parse_args()

    nsx_bin = args.nsx.resolve() if args.nsx and args.nsx.is_file() else None
    standalone_bin = (
        args.standalone.resolve()
        if args.standalone and args.standalone.is_file()
        else None
    )
    if nsx_bin is None and standalone_bin is None:
        print("error: neither --nsx nor --standalone binary exists", file=sys.stderr)
        return 2

    with tempfile.TemporaryDirectory(prefix="nsx_diagram_e2e_") as tmp:
        work = Path(tmp)
        verify_block_views(work, nsx_bin, standalone_bin)
        verify_fsm_views(work, nsx_bin, standalone_bin)
        verify_flow_views(work, nsx_bin, standalone_bin)
        verify_cli_modes_and_errors(work, nsx_bin, standalone_bin)

    print("[nsx_diagram_e2e] ALL checks passed.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
