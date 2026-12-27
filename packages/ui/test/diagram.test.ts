// SPDX-License-Identifier: Apache-2.0
import assert from 'node:assert/strict';
import test from 'node:test';

import {
  DiagramViewportController,
  normalizeDiagramGraph,
  renderDiagramSvg,
  type DiagramGraphJson,
} from '../src/index.js';
import { findAllXmlNodes, findXmlById, parseStrictSvg } from './helpers/xml_dom.js';

const BLOCK_GRAPH_JSON: DiagramGraphJson = {
  schema_version: '1.0',
  id: 'root',
  kind: 'block',
  module: 'AudioHub',
  base_module: 'AudioHub',
  loc: { file: '/proj/audio_hub.nsx', line: 27, column: 1 },
  width: 780,
  height: 320,
  nodes: [
    {
      id: 'port_stream_x',
      label: 'stream_x[16]',
      kind: 'boundary_input',
      x: 36,
      y: 70,
      width: 128,
      height: 38,
      ports: [
        {
          id: 'port_stream_x.out',
          name: 'stream_x',
          label: 'stream_x[16]',
          port_kind: 'data',
          direction: 'output',
          side: 'EAST',
          bit_width: 16,
          x: 128,
          y: 19,
          loc: { file: '/proj/audio_hub.nsx', line: 19, column: 5 },
        },
      ],
      properties: { port_name: 'stream_x', port_kind: 'data' },
      loc: { file: '/proj/audio_hub.nsx', line: 19, column: 5 },
    },
    {
      id: 'ctrl_in_host_exec',
      label: 'func_in host_exec',
      kind: 'boundary_control_in',
      x: 36,
      y: 140,
      width: 152,
      height: 38,
      ports: [
        {
          id: 'ctrl_in_host_exec.out',
          name: 'host_exec',
          label: 'host_exec',
          port_kind: 'control',
          control_kind: 'func_in',
          direction: 'output',
          side: 'EAST',
          bit_width: 8,
          x: 152,
          y: 19,
          loc: { file: '/proj/audio_hub.nsx', line: 24, column: 5 },
        },
      ],
      properties: { port_name: 'host_exec', port_kind: 'control', control_kind: 'func_in' },
      loc: { file: '/proj/audio_hub.nsx', line: 24, column: 5 },
    },
    {
      id: 'inst_u_0',
      label: 'u[0] : DspCore',
      kind: 'instance',
      x: 280,
      y: 68,
      width: 210,
      height: 98,
      ports: [
        {
          id: 'inst_u_0.port.sample_in',
          name: 'sample_in',
          label: 'sample_in[16]',
          port_kind: 'data',
          direction: 'input',
          side: 'WEST',
          bit_width: 16,
          x: 0,
          y: 44,
          loc: { file: '/proj/audio_hub.nsx', line: 2, column: 5 },
        },
        {
          id: 'inst_u_0.port.issue',
          name: 'issue',
          label: 'func_in issue',
          port_kind: 'control',
          control_kind: 'func_in',
          direction: 'input',
          side: 'WEST',
          bit_width: 8,
          x: 0,
          y: 66,
          loc: { file: '/proj/audio_hub.nsx', line: 7, column: 5 },
        },
        {
          id: 'inst_u_0.port.sample_out',
          name: 'sample_out',
          label: 'sample_out[16]',
          port_kind: 'data',
          direction: 'output',
          side: 'EAST',
          bit_width: 16,
          x: 210,
          y: 44,
          loc: { file: '/proj/audio_hub.nsx', line: 4, column: 5 },
        },
      ],
      properties: { instance_name: 'u[0]', target_module_name: 'DspCore' },
      loc: { file: '/proj/audio_hub.nsx', line: 28, column: 5 },
    },
    {
      id: 'port_stream_y',
      label: 'stream_y[16]',
      kind: 'boundary_output',
      x: 590,
      y: 80,
      width: 128,
      height: 38,
      ports: [
        {
          id: 'port_stream_y.in',
          name: 'stream_y',
          label: 'stream_y[16]',
          port_kind: 'data',
          direction: 'input',
          side: 'WEST',
          bit_width: 16,
          x: 0,
          y: 19,
          loc: { file: '/proj/audio_hub.nsx', line: 21, column: 5 },
        },
      ],
      properties: { port_name: 'stream_y', port_kind: 'data' },
      loc: { file: '/proj/audio_hub.nsx', line: 21, column: 5 },
    },
  ],
  edges: [
    {
      id: 'e_data_in',
      sources: ['port_stream_x.out'],
      targets: ['inst_u_0.port.sample_in'],
      source_node: 'port_stream_x',
      source_port: 'port_stream_x.out',
      target_node: 'inst_u_0',
      target_port: 'inst_u_0.port.sample_in',
      edge_kind: 'data',
      style: 'solid',
      label: 'stream_x[16]',
      bit_width: 16,
      loc: { file: '/proj/audio_hub.nsx', line: 31, column: 5 },
    },
    {
      id: 'e_ctrl_issue',
      sources: ['ctrl_in_host_exec.out'],
      targets: ['inst_u_0.port.issue'],
      source_node: 'ctrl_in_host_exec',
      source_port: 'ctrl_in_host_exec.out',
      target_node: 'inst_u_0',
      target_port: 'inst_u_0.port.issue',
      edge_kind: 'control',
      control_kind: 'func_in',
      style: 'dashed',
      label: 'host_exec -> u[0].issue',
      bit_width: 8,
      loc: { file: '/proj/audio_hub.nsx', line: 40, column: 9 },
    },
    {
      id: 'e_data_out',
      sources: ['inst_u_0.port.sample_out'],
      targets: ['port_stream_y.in'],
      source_node: 'inst_u_0',
      source_port: 'inst_u_0.port.sample_out',
      target_node: 'port_stream_y',
      target_port: 'port_stream_y.in',
      edge_kind: 'data',
      style: 'solid',
      label: 'mid_stream[16]',
      bit_width: 16,
      loc: { file: '/proj/audio_hub.nsx', line: 34, column: 5 },
    },
  ],
};

test('Block diagram renders valid XML/SVG distinguishing solid data wires vs dashed func_in/out control channels and array instances', () => {
  const svg = renderDiagramSvg(BLOCK_GRAPH_JSON);
  const root = parseStrictSvg(svg);

  assert.equal(root.attrs['data-diagram-kind'], 'block');
  assert.equal(root.attrs['data-module'], 'AudioHub');
  assert.equal(root.attrs['data-source-line'], '27');

  const instNode = findXmlById(root, 'inst_u_0');
  assert.ok(instNode);
  assert.equal(instNode.attrs['data-array-instance'], 'true');
  assert.equal(instNode.attrs['data-source-line'], '28');

  const dataEdge = findXmlById(root, 'e_data_in');
  assert.ok(dataEdge);
  assert.equal(dataEdge.attrs['data-edge-kind'], 'data');
  const dataPath = dataEdge.children.find((c) => c.tag === 'path');
  assert.ok(dataPath);
  assert.equal(dataPath.attrs['class'], 'nsx-edge-data');
  assert.equal(dataPath.attrs['stroke-dasharray'], undefined);

  const ctrlEdge = findXmlById(root, 'e_ctrl_issue');
  assert.ok(ctrlEdge);
  assert.equal(ctrlEdge.attrs['data-edge-kind'], 'control');
  const ctrlPath = ctrlEdge.children.find((c) => c.tag === 'path');
  assert.ok(ctrlPath);
  assert.equal(ctrlPath.attrs['class'], 'nsx-edge-control');
  assert.equal(ctrlPath.attrs['stroke-dasharray'], '6,4');

  const ctrlPins = findAllXmlNodes(root, (n) => n.tag === 'polygon' && n.attrs['class'] === 'nsx-port-control');
  const dataPins = findAllXmlNodes(root, (n) => n.tag === 'circle' && n.attrs['class'] === 'nsx-port-data');
  assert.ok(ctrlPins.length >= 2);
  assert.ok(dataPins.length >= 4);
});

test('Unpositioned ELK JSON auto-lays out left boundary, internal instances, and right boundary cleanly', () => {
  const unpositioned: DiagramGraphJson = {
    kind: 'block',
    module: 'AutoLayoutTop',
    children: [
      { id: 'in_a', label: 'a[8]', kind: 'boundary_input', ports: [{ id: 'in_a.out', side: 'EAST' }] },
      { id: 'u_core', label: 'u_core : Core', kind: 'instance', ports: [{ id: 'u_core.in', side: 'WEST' }, { id: 'u_core.out', side: 'EAST' }] },
      { id: 'out_y', label: 'y[8]', kind: 'boundary_output', ports: [{ id: 'out_y.in', side: 'WEST' }] },
    ],
    edges: [
      { id: 'e0', sources: ['in_a.out'], targets: ['u_core.in'], edge_kind: 'data' },
      { id: 'e1', sources: ['u_core.out'], targets: ['out_y.in'], edge_kind: 'data' },
    ],
  };

  const norm = normalizeDiagramGraph(unpositioned);
  const inNode = norm.nodes.find((n) => n.id === 'in_a')!;
  const coreNode = norm.nodes.find((n) => n.id === 'u_core')!;
  const outNode = norm.nodes.find((n) => n.id === 'out_y')!;

  assert.ok(inNode.x < coreNode.x);
  assert.ok(coreNode.x < outNode.x);
  assert.ok(norm.width >= outNode.x + outNode.width);
  assert.ok(norm.height >= coreNode.y + coreNode.height);
});

test('FSM diagram renders initial state marker, XML-escaped guards, and in-bounds self-loop Beziers', () => {
  const fsmGraph: DiagramGraphJson = {
    schema_version: '1.0',
    kind: 'fsm',
    module: 'PacketFsm',
    loc: { file: 'packet_fsm.nsx', line: 8, column: 1 },
    nodes: [
      { id: 'fsm_init', label: '[*]', kind: 'fsm_initial', is_initial: true, loc: { file: 'packet_fsm.nsx', line: 10, column: 5 } },
      { id: 'state_S_RESET', label: 'S_RESET', kind: 'fsm_state', is_initial: true, properties: { state_name: 'S_RESET' }, loc: { file: 'packet_fsm.nsx', line: 14, column: 5 } },
      { id: 'state_S_PAYLOAD', label: 'S_PAYLOAD', kind: 'fsm_state', properties: { state_name: 'S_PAYLOAD' }, loc: { file: 'packet_fsm.nsx', line: 27, column: 5 } },
    ],
    edges: [
      { id: 'e_init', source_node: 'fsm_init', target_node: 'state_S_RESET', edge_kind: 'transition' },
      {
        id: 'e_start',
        source_node: 'state_S_RESET',
        target_node: 'state_S_PAYLOAD',
        edge_kind: 'transition',
        label: 'start_req && (byte_cnt >= 8\'d4)',
        loc: { file: 'packet_fsm.nsx', line: 17, column: 13 },
      },
      {
        id: 'e_self',
        source_node: 'state_S_PAYLOAD',
        target_node: 'state_S_PAYLOAD',
        edge_kind: 'transition',
        label: '!(seen >= byte_cnt) || keep_going',
        loc: { file: 'packet_fsm.nsx', line: 32, column: 13 },
      },
    ],
  };

  const svg = renderDiagramSvg(fsmGraph);
  assert.ok(svg.includes('&amp;&amp;'));
  assert.ok(svg.includes('&gt;='));

  const root = parseStrictSvg(svg);
  const svgW = parseFloat(root.attrs['width']!);
  const svgH = parseFloat(root.attrs['height']!);

  const selfLoop = findXmlById(root, 'e_self');
  assert.ok(selfLoop);
  const pathNode = selfLoop.children.find((c) => c.tag === 'path')!;
  const nums = (pathNode.attrs['d']!.match(/-?\d+(?:\.\d+)?/g) ?? []).map(Number);
  assert.equal(nums.length, 8);
  for (let i = 0; i < nums.length; i += 2) {
    assert.ok(nums[i]! >= 0 && nums[i]! <= svgW, `x=${nums[i]} out of [0, ${svgW}]`);
    assert.ok(nums[i + 1]! >= 0 && nums[i + 1]! <= svgH, `y=${nums[i + 1]} out of [0, ${svgH}]`);
  }
});

test('Flow diagram renders proc, proc_trigger, proc_finish, seq_entry, seq_stage, and dashed wait/loop_back edges', () => {
  const flowGraph: DiagramGraphJson = {
    schema_version: '1.0',
    kind: 'flow',
    module: 'PipelineFlow',
    nodes: [
      { id: 'trigger_state_F_WAIT', label: 'state F_WAIT', kind: 'proc_trigger' },
      { id: 'proc_p_prepare', label: 'proc p_prepare(work_reg)', kind: 'proc', properties: { proc_name: 'p_prepare' } },
      { id: 'proc_p_commit', label: 'proc p_commit(work_reg)', kind: 'proc', properties: { proc_name: 'p_commit' } },
      { id: 'seq_entry_s0', label: 'module PipelineFlow (seq0)', kind: 'seq_entry' },
      { id: 'seq_stage_0_s0', label: 'stage 0 (wait p_prepare)', kind: 'seq_stage', properties: { waits_for_proc: 'p_prepare' } },
      { id: 'seq_stage_1_s0', label: 'stage 1 (delay 3)', kind: 'seq_stage', properties: { delay_cycles: '3' } },
      { id: 'finish_p_commit', label: 'finish (p_commit)', kind: 'proc_finish' },
    ],
    edges: [
      { id: 'f0', source_node: 'trigger_state_F_WAIT', target_node: 'proc_p_prepare', edge_kind: 'flow', style: 'solid', label: 'go_flow' },
      { id: 'f1', source_node: 'proc_p_prepare', target_node: 'proc_p_commit', edge_kind: 'flow', style: 'solid' },
      { id: 'f2', source_node: 'proc_p_commit', target_node: 'finish_p_commit', edge_kind: 'flow', style: 'solid' },
      { id: 'f3', source_node: 'seq_entry_s0', target_node: 'seq_stage_0_s0', edge_kind: 'flow', style: 'solid' },
      { id: 'f4', source_node: 'seq_stage_0_s0', target_node: 'proc_p_prepare', edge_kind: 'flow', style: 'dashed', label: 'wait p_prepare' },
      { id: 'f5', source_node: 'seq_stage_0_s0', target_node: 'seq_stage_1_s0', edge_kind: 'flow', style: 'solid' },
      { id: 'f6', source_node: 'seq_stage_1_s0', target_node: 'seq_stage_0_s0', edge_kind: 'flow', style: 'dashed', label: 'loop_back' },
    ],
  };

  const svg = renderDiagramSvg(flowGraph);
  const root = parseStrictSvg(svg);
  assert.equal(root.attrs['data-diagram-kind'], 'flow');

  const waitEdge = findXmlById(root, 'f4')!;
  assert.equal(waitEdge.attrs['data-style'], 'dashed');
  const finishNode = findXmlById(root, 'finish_p_commit')!;
  const finishRects = finishNode.children.filter((c) => c.tag === 'rect');
  assert.equal(finishRects.length, 2, 'proc_finish should render double-bordered terminal box');
  assert.ok(svg.includes('waits: p_prepare'));
  assert.ok(svg.includes('delay: 3c'));
});

test('DiagramViewportController handles zoom, focal zoom, pan, fitToView, and zoomToNode accurately', () => {
  const vp = new DiagramViewportController({ viewportWidth: 800, viewportHeight: 400 });
  vp.zoomAt(2.0, 200, 100);
  const afterFocal = vp.getTransform();
  assert.equal(afterFocal.zoom, 2.0);
  const diagPt = vp.clientToDiagramPoint(200, 100);
  assert.ok(Math.abs(diagPt.x - 200) < 1e-6);
  assert.ok(Math.abs(diagPt.y - 100) < 1e-6);

  vp.panBy(30, -15);
  assert.equal(vp.getTransform().panX, afterFocal.panX + 30);
  assert.equal(vp.getTransform().panY, afterFocal.panY - 15);

  const norm = normalizeDiagramGraph(BLOCK_GRAPH_JSON);
  const fit = vp.fitToView(norm.width, norm.height, 20);
  assert.ok(fit.zoom > 0.2 && fit.zoom <= 5.0);

  const inst = norm.nodes.find((n) => n.id === 'inst_u_0')!;
  vp.zoomToNode(inst);
  const centered = vp.clientToDiagramPoint(400, 200);
  assert.ok(Math.abs(centered.x - (inst.x + inst.width * 0.5)) < 1e-4);
  assert.ok(Math.abs(centered.y - (inst.y + inst.height * 0.5)) < 1e-4);

  const svg = renderDiagramSvg(norm, { viewport: vp.getTransform() });
  const root = parseStrictSvg(svg);
  const vpGroup = findAllXmlNodes(root, (n) => n.attrs['class'] === 'nsx-viewport')[0];
  assert.ok(vpGroup);
  assert.equal(vpGroup.attrs['transform'], vp.toSvgTransformAttr());
});
