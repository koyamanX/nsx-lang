#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Binary E2E verification for lib/Diagram, `nsx diagram`, and `--emit-diagram` (#172)."""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import re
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


def line_of(source_text: str, needle: str) -> int:
    hits = [
        idx
        for idx, raw_line in enumerate(source_text.splitlines(), start=1)
        if needle in raw_line
    ]
    assert len(hits) == 1, f"expected unique line matching {needle!r}, got {hits}"
    return hits[0]


def svg_elem_by_id(root: ET.Element, elem_id: str) -> ET.Element:
    matches = [el for el in root.iter() if el.attrib.get("id") == elem_id]
    assert len(matches) == 1, f"expected unique SVG id={elem_id!r}, got {len(matches)}"
    return matches[0]


def assert_svg_self_loop_in_bounds(root: ET.Element, edge_id: str) -> None:
    svg_w = float(root.attrib["width"])
    svg_h = float(root.attrib["height"])
    grp = svg_elem_by_id(root, edge_id)
    path_el = grp.find("{http://www.w3.org/2000/svg}path")
    assert path_el is not None, f"missing <path> in self-loop {edge_id}"
    nums = [float(tok) for tok in re.findall(r"-?\d+(?:\.\d+)?", path_el.attrib["d"])]
    assert len(nums) == 8, f"expected cubic Bezier (8 numbers), got {path_el.attrib['d']!r}"
    sx, sy, c1x, c1y, c2x, c2y, dx, dy = nums
    assert sx < dx, f"expected top self-loop sx < dx, got sx={sx}, dx={dx}"
    assert c1y < sy - 20.0 and c2y < dy - 20.0, (
        f"expected upward self-loop control points, got {nums}"
    )
    for px, py in ((sx, sy), (c1x, c1y), (c2x, c2y), (dx, dy)):
        assert 0.0 <= px <= svg_w and 0.0 <= py <= svg_h, (
            f"self-loop point ({px}, {py}) outside canvas ({svg_w}x{svg_h})"
        )
    text_el = grp.find("{http://www.w3.org/2000/svg}text")
    if text_el is not None:
        tx = float(text_el.attrib["x"])
        ty = float(text_el.attrib["y"])
        half_est = len(text_el.text or "") * 3.3
        assert 0.0 <= tx - half_est and tx + half_est <= svg_w, (
            f"self-loop label x={tx} (text={text_el.text!r}) exceeds width {svg_w}"
        )
        assert 10.0 <= ty <= svg_h, f"self-loop label y={ty} outside height {svg_h}"
        nodes_grp = root.find("{http://www.w3.org/2000/svg}g[@class='nsx-nodes']")
        assert nodes_grp is not None
        for node_g in nodes_grp.findall("{http://www.w3.org/2000/svg}g"):
            rect_el = node_g.find("{http://www.w3.org/2000/svg}rect")
            if rect_el is None:
                continue
            rx = float(rect_el.attrib["x"])
            ry = float(rect_el.attrib["y"])
            rw = float(rect_el.attrib["width"])
            rh = float(rect_el.attrib["height"])
            x_overlaps = (tx + half_est > rx) and (tx - half_est < rx + rw)
            y_overlaps = (ty + 3.0 > ry) and (ty - 11.0 < ry + rh)
            assert not (x_overlaps and y_overlaps), (
                f"self-loop label ({tx}, {ty}) on {edge_id} overlaps node "
                f"{node_g.attrib.get('id')} rect ({rx}, {ry}, {rw}, {rh})"
            )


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
    assert payload["loc"]["line"] == line_of(BLOCK_DESIGN_NSX, "module AudioHub {")
    nodes = payload["children"]
    assert nodes == payload["nodes"]
    node_kinds = {n["id"]: n["kind"] for n in nodes}
    assert "inst_u_stage0" in node_kinds and node_kinds["inst_u_stage0"] == "instance"
    assert "inst_u_stage1" in node_kinds and node_kinds["inst_u_stage1"] == "instance"
    assert "ctrl_in_host_exec" in node_kinds
    assert "ctrl_out_host_alert" in node_kinds
    assert "port_host_exec" not in node_kinds
    assert "port_host_alert" not in node_kinds

    for n in nodes:
        check_loc_fields(n["loc"], "audio_hub.nsx", f"node({n['id']})")
        for p in n["ports"]:
            check_loc_fields(p["loc"], "audio_hub.nsx", f"port({p['id']})")
            assert p["port_kind"] in ("data", "control")

    node_by_id = {n["id"]: n for n in nodes}
    assert node_by_id["port_stream_x"]["loc"]["line"] == line_of(
        BLOCK_DESIGN_NSX, "input stream_x[16];"
    )
    assert node_by_id["ctrl_in_host_exec"]["loc"]["line"] == line_of(
        BLOCK_DESIGN_NSX, "func_in host_exec(host_cmd) : host_resp;"
    )
    u0 = node_by_id["inst_u_stage0"]
    assert u0["loc"]["line"] == line_of(BLOCK_DESIGN_NSX, "DspCore u_stage0, u_stage1;")
    port_by_name = {p["name"]: p for p in u0["ports"]}
    assert port_by_name["sample_in"]["port_kind"] == "data"
    assert port_by_name["sample_in"]["bit_width"] == 16
    assert port_by_name["sample_in"]["loc"]["line"] == line_of(
        BLOCK_DESIGN_NSX, "input sample_in[16];"
    )
    assert port_by_name["issue"]["port_kind"] == "control"
    assert port_by_name["issue"]["control_kind"] == "func_in"
    assert port_by_name["issue"]["loc"]["line"] == line_of(
        BLOCK_DESIGN_NSX, "func_in issue(cmd_op) : cmd_ack;"
    )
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

    mid_edge = next(
        e
        for e in data_edges
        if e["source_node"] == "inst_u_stage0"
        and e["target_node"] == "inst_u_stage1"
        and "mid_stream[16]" in e["label"]
    )
    assert mid_edge["loc"]["line"] == line_of(
        BLOCK_DESIGN_NSX, "u_stage1.sample_in = mid_stream;"
    )
    host_exec_edge = next(
        e
        for e in ctrl_edges
        if e["source_node"] == "ctrl_in_host_exec"
        and e["target_node"] == "inst_u_stage0"
        and e["control_kind"] == "func_in"
    )
    assert host_exec_edge["loc"]["line"] == line_of(
        BLOCK_DESIGN_NSX, "return u_stage0.issue(host_cmd);"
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
    assert int(svg_root.attrib["data-source-line"]) == line_of(
        BLOCK_DESIGN_NSX, "module AudioHub {"
    )
    assert int(svg_elem_by_id(svg_root, "inst_u_stage0").attrib["data-source-line"]) == line_of(
        BLOCK_DESIGN_NSX, "DspCore u_stage0, u_stage1;"
    )
    assert int(
        svg_elem_by_id(svg_root, "inst_u_stage0.port.sample_in").attrib["data-source-line"]
    ) == line_of(BLOCK_DESIGN_NSX, "input sample_in[16];")
    assert int(svg_elem_by_id(svg_root, mid_edge["id"]).attrib["data-source-line"]) == line_of(
        BLOCK_DESIGN_NSX, "u_stage1.sample_in = mid_stream;"
    )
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
    assert fsm_json["loc"]["line"] == line_of(FSM_DESIGN_NSX, "module PacketFsm {")
    state_nodes = [n for n in fsm_json["nodes"] if n["kind"] == "fsm_state"]
    state_labels = [n["label"] for n in state_nodes]
    assert state_labels == ["S_RESET", "S_HEADER", "S_PAYLOAD", "S_DONE"]
    init_states = [n["label"] for n in state_nodes if n["is_initial"]]
    assert init_states == ["S_RESET"]
    for n in fsm_json["nodes"]:
        check_loc_fields(n["loc"], "packet_fsm.nsx", f"fsm_node({n['id']})")
    fsm_node_by_id = {n["id"]: n for n in fsm_json["nodes"]}
    assert fsm_node_by_id["state_S_RESET"]["loc"]["line"] == line_of(
        FSM_DESIGN_NSX, "state S_RESET {"
    )
    assert fsm_node_by_id["state_S_PAYLOAD"]["loc"]["line"] == line_of(
        FSM_DESIGN_NSX, "state S_PAYLOAD {"
    )

    edges = fsm_json["edges"]
    assert len(edges) >= 7
    for e in edges:
        assert e["edge_kind"] == "transition"
        check_loc_fields(e["loc"], "packet_fsm.nsx", f"fsm_edge({e['id']})")
    reset_to_hdr = next(
        e
        for e in edges
        if e["source_node"] == "state_S_RESET" and e["target_node"] == "state_S_HEADER"
    )
    assert reset_to_hdr["loc"]["line"] == line_of(FSM_DESIGN_NSX, "goto S_HEADER;")
    payload_self = next(
        e
        for e in edges
        if e["source_node"] == "state_S_PAYLOAD" and e["target_node"] == "state_S_PAYLOAD"
    )
    assert payload_self["loc"]["line"] == line_of(
        FSM_DESIGN_NSX, "            goto S_PAYLOAD;"
    )
    edge_labels = [e["label"] for e in edges]
    assert any("start_req && !abort_req" in lbl for lbl in edge_labels)
    assert any("<" in lbl and "||" in lbl for lbl in edge_labels)
    assert any(">=" in lbl and ">" in lbl and "&" in lbl for lbl in edge_labels)

    fsm_svg = run_fmt("svg")
    fsm_svg_root = verify_svg_xml(fsm_svg, "fsm", "PacketFsm")
    assert int(
        svg_elem_by_id(fsm_svg_root, "state_S_PAYLOAD").attrib["data-source-line"]
    ) == line_of(FSM_DESIGN_NSX, "state S_PAYLOAD {")
    assert int(
        svg_elem_by_id(fsm_svg_root, payload_self["id"]).attrib["data-source-line"]
    ) == line_of(FSM_DESIGN_NSX, "            goto S_PAYLOAD;")
    assert_svg_self_loop_in_bounds(fsm_svg_root, payload_self["id"])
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
    assert flow_json["loc"]["line"] == line_of(FLOW_DESIGN_NSX, "module PipelineFlow {")
    kinds = {n["kind"] for n in flow_json["nodes"]}
    assert {"proc", "proc_trigger", "proc_finish", "seq_entry", "seq_stage"}.issubset(kinds)
    for n in flow_json["nodes"]:
        check_loc_fields(n["loc"], "pipeline_flow.nsx", f"flow_node({n['id']})")
    for e in flow_json["edges"]:
        assert e["edge_kind"] == "flow"
        check_loc_fields(e["loc"], "pipeline_flow.nsx", f"flow_edge({e['id']})")
    flow_nodes = {n["id"]: n for n in flow_json["nodes"]}
    assert flow_nodes["proc_p_prepare"]["loc"]["line"] == line_of(
        FLOW_DESIGN_NSX, "proc p_prepare {"
    )
    assert flow_nodes["proc_p_commit"]["loc"]["line"] == line_of(
        FLOW_DESIGN_NSX, "proc p_commit {"
    )

    prep_to_commit = next(
        e
        for e in flow_json["edges"]
        if e["source_node"] == "proc_p_prepare" and e["target_node"] == "proc_p_commit"
    )
    assert prep_to_commit["loc"]["line"] == line_of(
        FLOW_DESIGN_NSX, "p_commit(work_reg + 8'h03);"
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
    flow_svg_root = verify_svg_xml(flow_svg, "flow", "PipelineFlow")
    assert int(
        svg_elem_by_id(flow_svg_root, "proc_p_prepare").attrib["data-source-line"]
    ) == line_of(FLOW_DESIGN_NSX, "proc p_prepare {")
    assert int(
        svg_elem_by_id(flow_svg_root, prep_to_commit["id"]).attrib["data-source-line"]
    ) == line_of(FLOW_DESIGN_NSX, "p_commit(work_reg + 8'h03);")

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
        assert bad_ext.stderr.strip().endswith(
            "(expected .json, .svg, .mmd, or .mermaid, or pass --diagram-format)"
        ), bad_ext.stderr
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

    # Short `-o FILE` and `-oFILE` aliases for `--output`
    short_mmd = work / "short_o.mmd"
    res_short_o = invoke_cmd(
        [str(nsx_bin), "diagram", "-I", str(inc_dir), "-o", str(short_mmd)],
        cwd=proj,
    )
    assert res_short_o.returncode == 0, res_short_o.stderr
    assert short_mmd.read_text(encoding="utf-8").startswith("flowchart LR\n")

    joined_svg = work / "joined_o.svg"
    res_joined_o = invoke_cmd(
        [str(nsx_bin), "diagram", "-I", str(inc_dir), f"-o{joined_svg}"],
        cwd=proj,
    )
    assert res_joined_o.returncode == 0, res_joined_o.stderr
    verify_svg_xml(joined_svg.read_text(encoding="utf-8"), "block", "TopMod")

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
        ["-o"],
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
        if bad_args[0] == "--output" and bad_args[1].endswith("unknown.ext"):
            assert rc2.stderr.strip().endswith(
                "(expected .json, .svg, .mmd, or .mermaid, or pass --format)"
            ), rc2.stderr


def emit_diagram_text(
    nsx_bin: Path | None, standalone_bin: Path | None, src: Path, kind: str, fmt: str
) -> str:
    if nsx_bin is not None:
        res = invoke_cmd([str(nsx_bin), "diagram", "--kind", kind, "--format", fmt, str(src)])
    else:
        assert standalone_bin is not None
        res = invoke_cmd(
            [
                str(standalone_bin),
                "--diagram-kind",
                kind,
                "--diagram-format",
                fmt,
                "--emit-diagram",
                "-",
                str(src),
            ]
        )
    assert res.returncode == 0, res.stderr
    return res.stdout


def verify_review_regressions(
    work: Path, nsx_bin: Path | None, standalone_bin: Path | None
) -> None:
    block_reg_text = (
        "declare AskLeaf {\n"
        "    input d[8];\n"
        "    input arg[8];\n"
        "    input reply[8];\n"
        "    output q[8];\n"
        "    func_in push(arg);\n"
        "    func_out ask() : reply;\n"
        "}\n"
        "module AskLeaf {\n"
        "    q = d ^ arg ^ reply;\n"
        "    func push {}\n"
        "}\n"
        "declare BlockRegTop {\n"
        "    input a[8];\n"
        "    input cb_data[8];\n"
        "    output y[8];\n"
        "    output z1[8];\n"
        "    output z2[8];\n"
        "    func_in start();\n"
        "}\n"
        "module BlockRegTop {\n"
        "    AskLeaf u[2];\n"
        "    AskLeaf u_0_;\n"
        "    wire ret_w[8];\n"
        "    func_self compute() : ret_w;\n"
        "    func_self uncalled_push();\n"
        "    func_self start_helper();\n"
        "    y = a;\n"
        "    u[0].d = y;\n"
        "    u[1].d = u[0].q;\n"
        "    u_0_.d = u[1].q;\n"
        "    func compute { return a; }\n"
        "    z1 = compute();\n"
        "    z2 = ret_w;\n"
        "    func u[0].ask { return cb_data; }\n"
        "    func u[1].ask { return a; }\n"
        "    func u_0_.ask { return a; }\n"
        "    func uncalled_push { u[1].push(a); }\n"
        "    func start_helper { u_0_.push(a); }\n"
        "    func start { start_helper(); }\n"
        "}\n"
    )
    block_reg_src = work / "block_regressions.nsx"
    block_reg_src.write_text(block_reg_text, encoding="utf-8")

    blk = json.loads(emit_diagram_text(nsx_bin, standalone_bin, block_reg_src, "block", "json"))
    node_ids = [n["id"] for n in blk["nodes"]]
    assert len(node_ids) == len(set(node_ids)), f"duplicate node IDs: {node_ids}"
    port_ids = [p["id"] for n in blk["nodes"] for p in n["ports"]]
    assert len(port_ids) == len(set(port_ids)), f"duplicate port IDs: {port_ids}"
    assert "port_start" not in node_ids and "ctrl_in_start" in node_ids

    inst_by_raw = {
        n["properties"]["instance_name"]: n
        for n in blk["nodes"]
        if n["kind"] == "instance"
    }
    assert set(inst_by_raw) == {"u[0]", "u[1]", "u_0_"}
    u0_id = inst_by_raw["u[0]"]["id"]
    u1_id = inst_by_raw["u[1]"]["id"]
    u_scalar_id = inst_by_raw["u_0_"]["id"]
    assert len({u0_id, u1_id, u_scalar_id}) == 3

    # Output port y = a; u[0].d = y traces source port_a -> u[0].d
    assert any(
        e["edge_kind"] == "data"
        and e["source_node"] == "port_a"
        and e["target_port"] == f"{u0_id}.port.d"
        and "y[8]" in e["label"]
        for e in blk["edges"]
    )
    # func_self return signal ret_w resolves to port_a for both z1 = compute() and z2 = ret_w
    for z_node in ("port_z1", "port_z2"):
        assert any(
            e["edge_kind"] == "data"
            and e["source_node"] == "port_a"
            and e["target_node"] == z_node
            and "ret_w[8]" in e["label"]
            for e in blk["edges"]
        ), f"missing func_self return data edge to {z_node}"
    # ChildFuncOut `func u[0].ask { return cb_data; }` targets u[0]'s input port `reply`
    assert any(
        e["edge_kind"] == "data"
        and e["source_node"] == "port_cb_data"
        and e["target_port"] == f"{u0_id}.port.reply"
        for e in blk["edges"]
    )
    # Data-only func_self walk connects data args without spurious ctrl_module -> callee edges
    assert any(
        e["edge_kind"] == "data"
        and e["source_node"] == "port_a"
        and e["target_port"] == f"{u1_id}.port.arg"
        for e in blk["edges"]
    )
    ctrl_edges = [e for e in blk["edges"] if e["edge_kind"] == "control"]
    assert not any(e["target_port"] == f"{u1_id}.port.push" for e in ctrl_edges)
    assert any(
        e["source_node"] == "ctrl_in_start" and e["target_port"] == f"{u_scalar_id}.port.push"
        for e in ctrl_edges
    )
    assert not any(e["source_node"] == "ctrl_module" for e in ctrl_edges)

    blk_svg_root = verify_svg_xml(
        emit_diagram_text(nsx_bin, standalone_bin, block_reg_src, "block", "svg"),
        "block",
        "BlockRegTop",
    )
    svg_ids = [el.attrib["id"] for el in blk_svg_root.iter() if "id" in el.attrib]
    assert len(svg_ids) == len(set(svg_ids)), f"duplicate SVG element IDs: {svg_ids}"

    # FSM regressions: guard precedence `(a || b) && c`, FuncSelf expansion, self-loop SVG bounds
    fsm_reg_text = (
        "declare FsmReg {\n"
        "    input a, b, c, long_self_loop_condition_flag;\n"
        "    output active_o;\n"
        "}\n"
        "module FsmReg {\n"
        "    state_name S0, S1;\n"
        "    first_state S0;\n"
        "    func_self advance();\n"
        "    active_o = a;\n"
        "    func advance {\n"
        "        if (c) {\n"
        "            goto S1; // via_helper\n"
        "        }\n"
        "    }\n"
        "    state S0 {\n"
        "        if (a || b) {\n"
        "            advance();\n"
        "        }\n"
        "    }\n"
        "    state S1 {\n"
        "        if (a || long_self_loop_condition_flag) {\n"
        "            if (c) {\n"
        "                goto S1; // self_loop\n"
        "            }\n"
        "        }\n"
        "    }\n"
        "}\n"
    )
    fsm_reg_src = work / "fsm_regressions.nsx"
    fsm_reg_src.write_text(fsm_reg_text, encoding="utf-8")
    fsm_reg = json.loads(emit_diagram_text(nsx_bin, standalone_bin, fsm_reg_src, "fsm", "json"))
    assert all(n["kind"] != "fsm_trigger" for n in fsm_reg["nodes"])
    s0_to_s1 = next(
        e
        for e in fsm_reg["edges"]
        if e["source_node"] == "state_S0" and e["target_node"] == "state_S1"
    )
    assert s0_to_s1["label"] == "(a || b) && c"
    assert s0_to_s1["loc"]["line"] == line_of(fsm_reg_text, "goto S1; // via_helper")

    s1_self = next(
        e
        for e in fsm_reg["edges"]
        if e["source_node"] == "state_S1" and e["target_node"] == "state_S1"
    )
    assert s1_self["label"] == "(a || long_self_loop_condition_flag) && c"
    assert s1_self["loc"]["line"] == line_of(fsm_reg_text, "goto S1; // self_loop")
    fsm_reg_svg_root = verify_svg_xml(
        emit_diagram_text(nsx_bin, standalone_bin, fsm_reg_src, "fsm", "svg"),
        "fsm",
        "FsmReg",
    )
    assert_svg_self_loop_in_bounds(fsm_reg_svg_root, s1_self["id"])

    # CLI `--top logic` validation with effective `--compat nsl` (before, after, and manifest)
    if nsx_bin is not None:
        nsl_dir = work / "nsl_top_proj"
        nsl_dir.mkdir(parents=True)
        nsl_src = nsl_dir / "legacy_logic.nsl"
        nsl_src.write_text(
            "declare logic { input d; output q; }\n"
            "module logic { q = d; }\n"
            "declare WrapperMod { input x; output y; }\n"
            "module WrapperMod { y = x; }\n",
            encoding="utf-8",
        )
        for cli_args in (
            ["--top", "logic", "--compat", "nsl", str(nsl_src)],
            ["--compat", "nsl", "--top", "logic", str(nsl_src)],
        ):
            ok_res = invoke_cmd([str(nsx_bin), "diagram", *cli_args])
            assert ok_res.returncode == 0, ok_res.stderr
            assert json.loads(ok_res.stdout)["module"] == "logic"

        (nsl_dir / "nsx.toml").write_text(
            '[package]\nname = "nsl_pkg"\n\n'
            '[build]\nsources = ["legacy_logic.nsl"]\n'
            'options = ["--compat", "nsl"]\n',
            encoding="utf-8",
        )
        manifest_ok = invoke_cmd([str(nsx_bin), "diagram", "--top", "logic"], cwd=nsl_dir)
        assert manifest_ok.returncode == 0, manifest_ok.stderr
        assert json.loads(manifest_ok.stdout)["module"] == "logic"

        strict_reject = invoke_cmd([str(nsx_bin), "diagram", "--top", "logic", str(nsl_src)])
        assert strict_reject.returncode == 2
        assert "invalid --top" in strict_reject.stderr

        warn_src = work / "warn_diag.nsx"
        warn_src.write_text(
            '#pragma nsx warning "diagram pragma warning"\n'
            "declare WarnMod { input a; output b; }\n"
            "module WarnMod { b = a; }\n",
            encoding="utf-8",
        )
        warn_ok = invoke_cmd([str(nsx_bin), "diagram", str(warn_src)])
        assert warn_ok.returncode == 0, warn_ok.stderr
        assert json.loads(warn_ok.stdout)["module"] == "WarnMod"
        assert "W1010" in warn_ok.stderr and "diagram pragma warning" in warn_ok.stderr


def verify_round2_regressions(
    work: Path, nsx_bin: Path | None, standalone_bin: Path | None
) -> None:
    # 1. Parent func_out return signal tracing (`func_out f() : va; q = f();`)
    fout_ret_src = work / "func_out_return.nsx"
    fout_ret_src.write_text(
        "declare FuncOutRet {\n"
        "    input en, va[8], vb[8];\n"
        "    output q1[8], q2[8], q3[8];\n"
        "    func_out f() : va;\n"
        "    func_out g() : vb;\n"
        "}\n"
        "module FuncOutRet {\n"
        "    wire mid[8];\n"
        "    q1 = f();\n"
        "    mid = g();\n"
        "    q2 = mid;\n"
        "    q3 = if (en) f() else g();\n"
        "}\n",
        encoding="utf-8",
    )
    fout_blk = json.loads(emit_diagram_text(nsx_bin, standalone_bin, fout_ret_src, "block", "json"))
    fout_data = [
        (e["source_node"], e["target_node"], e["label"])
        for e in fout_blk["edges"]
        if e["edge_kind"] == "data"
    ]
    assert ("port_va", "port_q1", "[8]") in fout_data, fout_data
    assert ("port_vb", "port_q2", "mid[8]") in fout_data, fout_data
    assert ("port_va", "port_q3", "[8]") in fout_data, fout_data
    assert ("port_vb", "port_q3", "[8]") in fout_data, fout_data

    # 2 & 6. FSM diamond helper memoization/dedup + multi-row non-top self-loop SVG clearance
    fsm_r2_src = work / "fsm_round2.nsx"
    fsm_r2_src.write_text(
        "declare FsmRound2 {\n"
        "    input go_top, go_bot, stay_bot, step_next;\n"
        "    output flag_o;\n"
        "}\n"
        "module FsmRound2 {\n"
        "    state_name S0, S_TOP, S_BOT;\n"
        "    first_state S0;\n"
        "    func_self h0();\n"
        "    func_self h1();\n"
        "    func_self h2();\n"
        "    flag_o = go_top;\n"
        "    func h2 { goto S_TOP; }\n"
        "    func h1 { h2(); h2(); }\n"
        "    func h0 { h1(); h1(); }\n"
        "    state S0 {\n"
        "        if (go_top) {\n"
        "            h0();\n"
        "            h0();\n"
        "        }\n"
        "        if (go_bot) {\n"
        "            goto S_BOT;\n"
        "            goto S_BOT;\n"
        "        }\n"
        "    }\n"
        "    state S_TOP {\n"
        "        if (step_next) goto S0;\n"
        "    }\n"
        "    state S_BOT {\n"
        "        if (stay_bot) goto S_BOT;\n"
        "    }\n"
        "}\n",
        encoding="utf-8",
    )
    fsm_r2 = json.loads(emit_diagram_text(nsx_bin, standalone_bin, fsm_r2_src, "fsm", "json"))
    s0_to_top = [
        e
        for e in fsm_r2["edges"]
        if e["source_node"] == "state_S0" and e["target_node"] == "state_S_TOP"
    ]
    assert len(s0_to_top) == 1 and s0_to_top[0]["label"] == "go_top", s0_to_top
    s0_to_bot = [
        e
        for e in fsm_r2["edges"]
        if e["source_node"] == "state_S0" and e["target_node"] == "state_S_BOT"
    ]
    assert len(s0_to_bot) == 1 and s0_to_bot[0]["label"] == "go_bot", s0_to_bot

    nodes_by_id = {n["id"]: n for n in fsm_r2["nodes"]}
    s_top_node = nodes_by_id["state_S_TOP"]
    s_bot_node = nodes_by_id["state_S_BOT"]
    assert s_top_node["x"] == s_bot_node["x"] and s_top_node["y"] < s_bot_node["y"]

    bot_self = next(
        e
        for e in fsm_r2["edges"]
        if e["source_node"] == "state_S_BOT" and e["target_node"] == "state_S_BOT"
    )
    fsm_r2_svg = verify_svg_xml(
        emit_diagram_text(nsx_bin, standalone_bin, fsm_r2_src, "fsm", "svg"),
        "fsm",
        "FsmRound2",
    )
    assert_svg_self_loop_in_bounds(fsm_r2_svg, bot_self["id"])
    bot_self_grp = svg_elem_by_id(fsm_r2_svg, bot_self["id"])
    bot_label_el = bot_self_grp.find("{http://www.w3.org/2000/svg}text")
    assert bot_label_el is not None
    bot_label_y = float(bot_label_el.attrib["y"])
    upper_bottom_y = float(s_top_node["y"]) + float(s_top_node["height"])
    assert upper_bottom_y < bot_label_y < float(s_bot_node["y"]), (
        f"expected {upper_bottom_y} < {bot_label_y} < {s_bot_node['y']}"
    )

    # 3, 4 & 5. Flow seq loop-header calls, proc termination stop-fallthrough, func_self inline guards
    flow_r2_src = work / "flow_round2.nsx"
    flow_r2_src.write_text(
        "declare FlowRound2 {\n"
        "    input go, rdy;\n"
        "    output out_v[4];\n"
        "}\n"
        "module FlowRound2 {\n"
        "    reg cnt[4] = 4'd0;\n"
        "    reg flag_r[4] = 4'd0;\n"
        "    wire h_ret;\n"
        "    wire upd_ret[4];\n"
        "    func_self launch();\n"
        "    func_self launch_d1();\n"
        "    func_self cond_launch() : h_ret;\n"
        "    func_self upd_launch() : upd_ret;\n"
        "    func_self uncalled_helper();\n"
        "    proc_name p_entry(), p_target(), p_init(), p_upd(), p_cond();\n"
        "    proc_name p_seq_fin(), p_seq_handoff(), p_seq_cont();\n"
        "    out_v = cnt ^ flag_r;\n"
        "    func launch { if (rdy) p_target.invoke(); }\n"
        "    func launch_d1 { launch(); launch(); }\n"
        "    func cond_launch { p_cond.invoke(); return cnt < 4'd2; }\n"
        "    func upd_launch { p_upd.invoke(); return cnt + 4'd1; }\n"
        "    func uncalled_helper { p_target.invoke(); }\n"
        "    proc p_entry {\n"
        "        if (go) {\n"
        "            launch_d1();\n"
        "            launch_d1();\n"
        "        }\n"
        "    }\n"
        "    proc p_target {\n"
        "        seq {\n"
        "            for (p_init.invoke(); cond_launch(); cnt := upd_launch()) {\n"
        "                flag_r := cnt;\n"
        "            }\n"
        "            finish;\n"
        "        }\n"
        "    }\n"
        "    proc p_init { finish; }\n"
        "    proc p_upd { finish; }\n"
        "    proc p_cond { finish; }\n"
        "    proc p_seq_fin {\n"
        "        seq {\n"
        "            finish;\n"
        "            flag_r := 4'd1;\n"
        "        }\n"
        "    }\n"
        "    proc p_seq_handoff {\n"
        "        seq {\n"
        "            p_init();\n"
        "            flag_r := 4'd2;\n"
        "        }\n"
        "    }\n"
        "    proc p_seq_cont {\n"
        "        seq {\n"
        "            p_init.invoke();\n"
        "            finish p_upd;\n"
        "            flag_r := 4'd3;\n"
        "        }\n"
        "    }\n"
        "}\n",
        encoding="utf-8",
    )
    flow_r2 = json.loads(emit_diagram_text(nsx_bin, standalone_bin, flow_r2_src, "flow", "json"))
    flow_node_ids = {n["id"] for n in flow_r2["nodes"]}
    assert not any(nid.startswith("trigger_func_") for nid in flow_node_ids), flow_node_ids

    # Finding 5: `proc p_entry { if (go) launch_d1(); }` -> single deduplicated `go && rdy` edge
    entry_to_tgt = [
        e
        for e in flow_r2["edges"]
        if e["source_node"] == "proc_p_entry" and e["target_node"] == "proc_p_target"
    ]
    assert len(entry_to_tgt) == 1 and entry_to_tgt[0]["label"] == "go && rdy", entry_to_tgt

    # Finding 3: `for (p_init.invoke(); cond_launch(); p_upd.invoke())` emits header activations
    for_stages = [
        n["id"]
        for n in flow_r2["nodes"]
        if n["kind"] == "seq_stage" and n["properties"].get("stage_kind") == "for"
    ]
    assert len(for_stages) == 1, for_stages
    for_id = for_stages[0]
    for_callees = {
        e["target_node"]
        for e in flow_r2["edges"]
        if e["source_node"] == for_id and e["style"] == "solid"
    }
    assert {"proc_p_init", "proc_p_cond", "proc_p_upd"}.issubset(for_callees), for_callees

    # Finding 4: unconditional self-finish or ProcCall stops seq fallthrough; invoke/other-finish keeps it
    edges_set = {(e["source_node"], e["target_node"]) for e in flow_r2["edges"]}

    def stages_of_proc(proc_node_id: str) -> list[dict]:
        entry_stage_id = next(
            e["target_node"]
            for e in flow_r2["edges"]
            if e["source_node"] == proc_node_id and e["target_node"].startswith("seq_stage_")
        )
        seq_id = next(
            n["properties"]["seq_id"]
            for n in flow_r2["nodes"]
            if n["id"] == entry_stage_id
        )
        stgs = [
            n
            for n in flow_r2["nodes"]
            if n["kind"] == "seq_stage" and n["properties"].get("seq_id") == seq_id
        ]
        stgs.sort(key=lambda item: int(item["properties"]["stage_index"]))
        return stgs

    fin_stgs = stages_of_proc("proc_p_seq_fin")
    assert len(fin_stgs) == 2
    assert (fin_stgs[0]["id"], fin_stgs[1]["id"]) not in edges_set

    handoff_stgs = stages_of_proc("proc_p_seq_handoff")
    assert len(handoff_stgs) == 2
    assert (handoff_stgs[0]["id"], "proc_p_init") in edges_set
    assert (handoff_stgs[0]["id"], handoff_stgs[1]["id"]) not in edges_set

    cont_stgs = stages_of_proc("proc_p_seq_cont")
    assert len(cont_stgs) == 3
    assert (cont_stgs[0]["id"], cont_stgs[1]["id"]) in edges_set
    assert (cont_stgs[1]["id"], cont_stgs[2]["id"]) in edges_set


def verify_round3_regressions(
    work: Path, nsx_bin: Path | None, standalone_bin: Path | None
) -> None:
    flow_r3_src = work / "flow_round3.nsx"
    flow_r3_src.write_text(
        "declare FlowRound3 {\n"
        "    input c1, c2;\n"
        "    output out_v[4];\n"
        "}\n"
        "module FlowRound3 {\n"
        "    reg r[4] = 4'd0;\n"
        "    reg idx[4] = 4'd0;\n"
        "    wire upd_ret[4];\n"
        "    func_self launch_handoff();\n"
        "    func_self shared_seq_helper();\n"
        "    func_self upd_callee() : upd_ret;\n"
        "    proc_name p_callee(), p_helper_caller(), p_seq_caller_a(), p_seq_caller_b();\n"
        "    proc_name p_for_handoff(), p_for_upd_guard();\n"
        "    proc_name p_if_both_fin(), p_if_one_fin(), p_alt_both_handoff(), p_any_both_fin();\n"
        "    proc_name p_if_invoke_else_other_fin();\n"
        "    out_v = r ^ idx;\n"
        "    func launch_handoff { p_callee(); }\n"
        "    func upd_callee { p_callee.invoke(); return idx + 4'd1; }\n"
        "    func shared_seq_helper {\n"
        "        seq {\n"
        "            p_callee.invoke();\n"
        "            r := 4'd7;\n"
        "        }\n"
        "    }\n"
        "    proc p_callee { finish; }\n"
        "    proc p_helper_caller {\n"
        "        seq {\n"
        "            launch_handoff();\n"
        "            r := 4'd1;\n"
        "        }\n"
        "    }\n"
        "    proc p_seq_caller_a {\n"
        "        if (c1) shared_seq_helper();\n"
        "        if (c2) shared_seq_helper();\n"
        "    }\n"
        "    proc p_seq_caller_b {\n"
        "        shared_seq_helper();\n"
        "    }\n"
        "    proc p_for_handoff {\n"
        "        seq {\n"
        "            for (p_callee(); idx < 4'd2; idx := idx + 4'd1) {\n"
        "                r := idx;\n"
        "            }\n"
        "            r := 4'd2;\n"
        "        }\n"
        "    }\n"
        "    proc p_for_upd_guard {\n"
        "        seq {\n"
        "            for (p_callee.invoke(); idx < 4'd0; idx := upd_callee()) {\n"
        "                r := 4'd3;\n"
        "            }\n"
        "            finish;\n"
        "        }\n"
        "    }\n"
        "    proc p_if_both_fin {\n"
        "        seq {\n"
        "            if (c1) { finish; } else { p_callee(); }\n"
        "            r := 4'd4;\n"
        "        }\n"
        "    }\n"
        "    proc p_if_one_fin {\n"
        "        seq {\n"
        "            if (c1) { finish; }\n"
        "            r := 4'd5;\n"
        "        }\n"
        "    }\n"
        "    proc p_alt_both_handoff {\n"
        "        seq {\n"
        "            alt {\n"
        "                c1: { p_callee(); }\n"
        "                c2: { finish; }\n"
        "                else: { p_callee(); }\n"
        "            }\n"
        "            r := 4'd6;\n"
        "        }\n"
        "    }\n"
        "    proc p_any_both_fin {\n"
        "        seq {\n"
        "            any {\n"
        "                c1: { finish; }\n"
        "                else: { finish; }\n"
        "            }\n"
        "            r := 4'd8;\n"
        "        }\n"
        "    }\n"
        "    proc p_if_invoke_else_other_fin {\n"
        "        seq {\n"
        "            if (c1) { p_callee.invoke(); } else { finish p_callee; }\n"
        "            r := 4'd9;\n"
        "        }\n"
        "    }\n"
        "}\n",
        encoding="utf-8",
    )
    flow_r3 = json.loads(emit_diagram_text(nsx_bin, standalone_bin, flow_r3_src, "flow", "json"))
    node_ids = [n["id"] for n in flow_r3["nodes"]]
    assert len(node_ids) == len(set(node_ids)), f"duplicate flow node IDs: {node_ids}"

    flow_r3_svg = verify_svg_xml(
        emit_diagram_text(nsx_bin, standalone_bin, flow_r3_src, "flow", "svg"),
        "flow",
        "FlowRound3",
    )
    svg_ids = [el.attrib["id"] for el in flow_r3_svg.iter() if "id" in el.attrib]
    assert len(svg_ids) == len(set(svg_ids)), f"duplicate flow SVG IDs: {svg_ids}"

    edges = flow_r3["edges"]
    edges_set = {(e["source_node"], e["target_node"]) for e in edges}

    def stages_of_proc(proc_node_id: str) -> list[dict]:
        entry_stage_id = next(
            e["target_node"]
            for e in edges
            if e["source_node"] == proc_node_id and e["target_node"].startswith("seq_stage_")
        )
        seq_id = next(
            n["properties"]["seq_id"] for n in flow_r3["nodes"] if n["id"] == entry_stage_id
        )
        stgs = [
            n
            for n in flow_r3["nodes"]
            if n["kind"] == "seq_stage" and n["properties"].get("seq_id") == seq_id
        ]
        stgs.sort(key=lambda item: int(item["properties"]["stage_index"]))
        return stgs

    # 1. ProcCall inside func_self helper does NOT finish caller proc, so stage 0 falls through!
    helper_stgs = stages_of_proc("proc_p_helper_caller")
    assert len(helper_stgs) == 2
    assert (helper_stgs[0]["id"], "proc_p_callee") in edges_set
    assert (helper_stgs[0]["id"], helper_stgs[1]["id"]) in edges_set

    # 2. Shared func_self seq helper reuses single unique seq graph and connects both callers!
    a_targets = [
        (e["target_node"], e["label"])
        for e in edges
        if e["source_node"] == "proc_p_seq_caller_a"
    ]
    b_targets = [
        (e["target_node"], e["label"])
        for e in edges
        if e["source_node"] == "proc_p_seq_caller_b"
    ]
    assert len(a_targets) == 2 and len(b_targets) == 1
    shared_entry = b_targets[0][0]
    assert shared_entry.startswith("seq_stage_0_")
    assert {lbl for _, lbl in a_targets} == {"c1", "c2"}
    assert all(tgt == shared_entry for tgt, _ in a_targets)

    # 3. Direct ProcCall in `for` initializer terminates enclosing proc and omits fallthrough!
    for_handoff_stgs = stages_of_proc("proc_p_for_handoff")
    top_for_handoff = [
        s for s in for_handoff_stgs if int(s["properties"]["stage_index"]) in (0, 2)
    ]
    assert len(top_for_handoff) == 2
    assert (top_for_handoff[0]["id"], "proc_p_callee") in edges_set
    assert (top_for_handoff[0]["id"], top_for_handoff[1]["id"]) not in edges_set

    # 4. `for` update activations carry the loop condition guard (preserving distinct edge from init)!
    upd_stgs = stages_of_proc("proc_p_for_upd_guard")
    upd_for_id = upd_stgs[0]["id"]
    upd_callee_labels = {
        e["label"]
        for e in edges
        if e["source_node"] == upd_for_id and e["target_node"] == "proc_p_callee"
    }
    assert "" in upd_callee_labels
    assert any("<" in lbl for lbl in upd_callee_labels), upd_callee_labels

    # 5. Exhaustive conditional finish/handoff stops fallthrough; partial/invoke/other-finish keeps it!
    for term_proc in ("proc_p_if_both_fin", "proc_p_alt_both_handoff", "proc_p_any_both_fin"):
        stgs = stages_of_proc(term_proc)
        assert len(stgs) == 2, (term_proc, stgs)
        assert (stgs[0]["id"], stgs[1]["id"]) not in edges_set, term_proc

    for cont_proc in ("proc_p_if_one_fin", "proc_p_if_invoke_else_other_fin"):
        stgs = stages_of_proc(cont_proc)
        assert len(stgs) == 2, (cont_proc, stgs)
        assert (stgs[0]["id"], stgs[1]["id"]) in edges_set, cont_proc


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
        verify_review_regressions(work, nsx_bin, standalone_bin)
        verify_round2_regressions(work, nsx_bin, standalone_bin)
        verify_round3_regressions(work, nsx_bin, standalone_bin)

    print("[nsx_diagram_e2e] ALL checks passed.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
