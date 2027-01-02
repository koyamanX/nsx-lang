// SPDX-License-Identifier: Apache-2.0
import assert from 'node:assert/strict';
import test from 'node:test';

import {
  DiagramViewportController,
  buildActivityDiagram,
  buildPresentedWaveform,
  computeDiagramCycleOverlay,
  normalizeDiagramGraph,
  parseVcdWaveform,
  parseWaveform,
  renderDiagramSvg,
  type DiagramCycleOverlay,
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

test('normalizeDiagramGraph preserves explicit (0, 0) coordinates on a single node while auto-laying out unpositioned nodes and clearing stale edge sections on forceAutoLayout', () => {
  const explicitOriginNode: DiagramGraphJson = {
    kind: 'block',
    module: 'OriginSingle',
    width: 360,
    height: 180,
    nodes: [{ id: 'n_origin', label: 'OriginBox', kind: 'instance', x: 0, y: 0, width: 160, height: 52 }],
    edges: [],
  };
  const preserved = normalizeDiagramGraph(explicitOriginNode);
  assert.equal(preserved.nodes[0]!.x, 0);
  assert.equal(preserved.nodes[0]!.y, 0);

  const missingCoordsNode: DiagramGraphJson = {
    kind: 'block',
    module: 'UnpositionedSingle',
    nodes: [{ id: 'n_auto', label: 'AutoBox', kind: 'instance', width: 160, height: 52 }],
    edges: [],
  };
  const laidOut = normalizeDiagramGraph(missingCoordsNode);
  assert.ok(laidOut.nodes[0]!.x > 0 && laidOut.nodes[0]!.y > 0);

  const withElkSections: DiagramGraphJson = {
    kind: 'block',
    module: 'SectionedTop',
    width: 500,
    height: 220,
    nodes: [
      {
        id: 'src',
        label: 'a',
        kind: 'boundary_input',
        x: 10,
        y: 20,
        width: 120,
        height: 38,
        ports: [{ id: 'src.out', side: 'EAST', x: 120, y: 19 }],
      },
      {
        id: 'dst',
        label: 'b',
        kind: 'boundary_output',
        x: 300,
        y: 20,
        width: 120,
        height: 38,
        ports: [{ id: 'dst.in', side: 'WEST', x: 0, y: 19 }],
      },
    ],
    edges: [
      {
        id: 'e_sec',
        source_node: 'src',
        source_port: 'src.out',
        target_node: 'dst',
        target_port: 'dst.in',
        sections: [
          {
            startPoint: { x: 130, y: 39 },
            bendPoints: [{ x: 200, y: 39 }],
            endPoint: { x: 300, y: 39 },
          },
        ],
      },
    ],
  };

  const keptSections = normalizeDiagramGraph(withElkSections);
  assert.equal(keptSections.edges[0]!.sections?.length, 1);

  const relaid = normalizeDiagramGraph(keptSections, { forceAutoLayout: true });
  assert.equal(relaid.edges[0]!.sections, undefined);
  const relaidSvg = renderDiagramSvg(relaid);
  const relaidRoot = parseStrictSvg(relaidSvg);
  const edgePath = findXmlById(relaidRoot, 'e_sec')!.children.find((c) => c.tag === 'path')!;
  const newSrc = relaid.nodes.find((n) => n.id === 'src')!;
  const expectedStartX = newSrc.x + newSrc.ports[0]!.x;
  assert.ok(edgePath.attrs['d']!.startsWith(`M ${expectedStartX} `));
});

test('SVG transform serializer preserves zoom precision for small (0.02) and fractional (1.25) scales', () => {
  const tinyVp = new DiagramViewportController({ minZoom: 0.01, initialZoom: 0.02 });
  assert.equal(tinyVp.toSvgTransformAttr(), 'translate(0 0) scale(0.02)');
  const tinySvg = renderDiagramSvg(BLOCK_GRAPH_JSON, { viewport: tinyVp.getTransform() });
  const tinyRoot = parseStrictSvg(tinySvg);
  const tinyGroup = findAllXmlNodes(tinyRoot, (n) => n.attrs['class'] === 'nsx-viewport')[0]!;
  assert.equal(tinyGroup.attrs['transform'], 'translate(0 0) scale(0.02)');

  const stepVp = new DiagramViewportController({ viewportWidth: 800, viewportHeight: 400 });
  stepVp.zoomIn(1.25);
  assert.ok(stepVp.toSvgTransformAttr().endsWith('scale(1.25)'));
  const stepSvg = renderDiagramSvg(BLOCK_GRAPH_JSON, { viewport: stepVp.getTransform() });
  assert.ok(stepSvg.includes('scale(1.25)'));
});

test('Diagram overlay prioritizes exact signal names over scoped aliases, scopes fired controls per instance, and ignores Object.prototype keys', () => {
  const graphJson: DiagramGraphJson = {
    kind: 'block',
    module: 'Top',
    nodes: [
      {
        id: 'constructor',
        label: 'data[8]',
        kind: 'boundary_input',
        ports: [{ id: 'toString', name: 'data', port_kind: 'data', direction: 'output', side: 'EAST', bit_width: 8 }],
        properties: { port_name: 'data' },
      },
      {
        id: 'inst_u0',
        label: 'u0 : Child',
        kind: 'instance',
        ports: [
          { id: 'u0.data', name: 'data', port_kind: 'data', direction: 'input', side: 'WEST', bit_width: 8 },
          { id: 'u0.go', name: 'go', port_kind: 'control', control_kind: 'func_in', direction: 'input', side: 'WEST', bit_width: 1 },
        ],
        properties: { instance_name: 'u0' },
      },
      {
        id: 'inst_u1',
        label: 'u1 : Child',
        kind: 'instance',
        ports: [
          { id: 'u1.go', name: 'go', port_kind: 'control', control_kind: 'func_in', direction: 'input', side: 'WEST', bit_width: 1 },
        ],
        properties: { instance_name: 'u1' },
      },
      {
        id: 'ctrl_src',
        label: 'ctrl',
        kind: 'control_logic',
        ports: [],
      },
    ],
    edges: [
      {
        id: 'valueOf',
        source_node: 'ctrl_src',
        target_node: 'inst_u1',
        target_port: 'u1.go',
        edge_kind: 'control',
        style: 'dashed',
        label: 'go',
      },
      {
        id: 'e_u0_go',
        source_node: 'ctrl_src',
        target_node: 'inst_u0',
        target_port: 'u0.go',
        edge_kind: 'control',
        style: 'dashed',
        label: 'go',
      },
    ],
  };

  // VCD declares scoped `u0.data` BEFORE top-level `data`
  const vcd = `
$timescale 1ns $end
$scope module Top $end
$var wire 1 ! m_clock $end
$scope module u0 $end
$var wire 8 " data [7:0] $end
$upscope $end
$var wire 8 # data [7:0] $end
$upscope $end
$enddefinitions $end
#0
$dumpvars
1!
b00010010 "
b10101011 #
$end
`;
  const parsedVcd = parseVcdWaveform(vcd);
  const vcdModel = buildPresentedWaveform(parsedVcd);
  const normGraph = normalizeDiagramGraph(graphJson);
  const vcdOverlay = computeDiagramCycleOverlay(normGraph, vcdModel, 0)!;

  // Boundary port `toString` (named `data`) must get top-level `0xAB`, not `u0.data`'s `0x12`
  assert.equal(vcdOverlay.portValues['toString']?.formattedValue, '0xAB');
  assert.equal(vcdOverlay.portValues['u0.data']?.formattedValue, '0x12');

  // Render with plain-object empty overlay containers to verify prototype keys (`constructor`, `toString`, `valueOf`) do not throw
  const plainEmptyOverlay: DiagramCycleOverlay = {
    cycle: 0,
    activeFsmStates: [],
    activeProcs: [],
    portValues: {},
    edgeValues: {},
    activeNodes: {},
  };
  const safeSvg = renderDiagramSvg(normGraph, { overlay: plainEmptyOverlay });
  parseStrictSvg(safeSvg);

  // Scoped fired control `u0.go` must activate `u0.go` and `e_u0_go`, while leaving `u1.go` and `valueOf` (`ctrl_src -> u1.go`) idle
  const simModel = buildPresentedWaveform(
    parseWaveform({
      module: 'Top',
      num_samples: 1,
      signals: [{ name: 'm_clock', kind: 'clock', width: 1, values_bin: ['1'] }],
      control_activity: [{ cycle: 0, active_guards: 1, total_guards: 2, fired_controls: ['u0.go'] }],
    }),
  );
  const ctrlOverlay = computeDiagramCycleOverlay(normGraph, simModel, 0)!;
  assert.equal(ctrlOverlay.portValues['u0.go']?.health, 'active');
  assert.equal(ctrlOverlay.edgeValues['e_u0_go']?.isActiveControl, true);
  assert.equal(ctrlOverlay.portValues['u1.go'], undefined);
  assert.equal(ctrlOverlay.edgeValues['valueOf'], undefined);

  // Origin (0, 0) sized fsm_state with a self-loop keeps explicit (0, 0) coordinates and renders loop & label inside viewBox
  const originFsm: DiagramGraphJson = {
    schema_version: '1.0',
    id: 'root',
    kind: 'fsm',
    module: 'OriginFsm',
    nodes: [
      {
        id: 'st_origin',
        kind: 'fsm_state',
        label: 'IDLE',
        x: 0,
        y: 0,
        width: 120,
        height: 52,
        properties: { state_name: 'IDLE', is_initial: 'true' },
      },
    ],
    edges: [
      {
        id: 'e_self',
        sources: ['st_origin'],
        targets: ['st_origin'],
        label: '!go',
        edge_kind: 'transition',
        style: 'solid',
      },
    ],
  };
  const normOrigin = normalizeDiagramGraph(originFsm);
  assert.equal(normOrigin.nodes[0]!.x, 0);
  assert.equal(normOrigin.nodes[0]!.y, 0);
  const originSvg = renderDiagramSvg(normOrigin);
  const originDoc = parseStrictSvg(originSvg);
  const [, , vbW, vbH] = (originDoc.attrs['viewBox'] ?? '').split(/\s+/).map(Number);
  const selfGroup = findXmlById(originDoc, 'e_self')!;
  const pathNode = findAllXmlNodes(selfGroup, (n) => n.tag === 'path')[0]!;
  const pathD = pathNode.attrs['d'] ?? '';
  const coords = [...pathD.matchAll(/-?\d+(?:\.\d+)?/g)].map((m) => Number(m[0]));
  for (let idx = 0; idx < coords.length; idx += 2) {
    const px = coords[idx]!;
    const py = coords[idx + 1]!;
    assert.ok(px >= 0 && px <= vbW!, `Self-loop x=${px} outside [0, ${vbW}]`);
    assert.ok(py >= 0 && py <= vbH!, `Self-loop y=${py} outside [0, ${vbH}]`);
  }
  const lblEl = findAllXmlNodes(selfGroup, (n) => n.tag === 'text')[0]!;
  const lx = Number(lblEl.attrs['x']);
  const ly = Number(lblEl.attrs['y']);
  assert.ok(lx >= 0 && lx <= vbW!, `Self-loop label x=${lx} outside [0, ${vbW}]`);
  assert.ok(ly >= 0 && ly <= vbH!, `Self-loop label y=${ly} outside [0, ${vbH}]`);
});

test('Activity diagram builds top-down flowchart with decision diamonds, parallel fork bars, alt priority cascades, any forks, and cycle overlays', () => {
  const activityGraph = buildActivityDiagram(
    [
      {
        path: 'src/SaturatingCounter.nsx',
        content: [
          '// SPDX-License-Identifier: Apache-2.0',
          'declare SaturatingCounter {',
          '    input step[8];',
          '    output count[8];',
          '    func_in add_step(step);',
          '    func_in clear();',
          '}',
          'module SaturatingCounter {',
          "    reg acc[8] = 8'd0;",
          '    wire wide_sum[9];',
          '    wire sat_next[8];',
          "    wide_sum = 9'(acc) + 9'(step);",
          "    sat_next = if (wide_sum[8]) 8'hFF else wide_sum[7:0];",
          '    count = acc;',
          '    alt {',
          "        clear : acc := 8'd0;",
          '        add_step : acc := sat_next;',
          '    }',
          '    any {',
          "        clear : count = 8'd0;",
          '        else : count = acc;',
          '    }',
          '}',
        ].join('\n'),
      },
    ],
    'SaturatingCounter',
  );

  assert.ok(activityGraph);
  assert.equal(activityGraph.kind, 'activity');
  assert.equal(activityGraph.module, 'SaturatingCounter');

  const svg = renderDiagramSvg(activityGraph);
  const root = parseStrictSvg(svg);
  assert.equal(root.attrs['data-diagram-kind'], 'activity');
  assert.equal(root.attrs['data-module'], 'SaturatingCounter');

  const startNodes = findAllXmlNodes(root, (n) => n.attrs['data-node-kind'] === 'activity_start');
  const forkNodes = findAllXmlNodes(root, (n) => n.attrs['data-node-kind'] === 'activity_fork');
  const decisionNodes = findAllXmlNodes(root, (n) => n.attrs['data-node-kind'] === 'activity_decision');
  const regNodes = findAllXmlNodes(root, (n) => n.attrs['data-node-kind'] === 'activity_reg');
  const combNodes = findAllXmlNodes(root, (n) => n.attrs['data-node-kind'] === 'activity_comb');

  assert.equal(startNodes.length, 1);
  assert.ok(forkNodes.length >= 2, 'Expected module parallel fork bar and inner any parallel fork bar');
  assert.ok(decisionNodes.length >= 3, 'Expected decision diamonds for alt and any guards');
  assert.equal(regNodes.length, 2, 'Expected two := register action boxes');
  assert.ok(combNodes.length >= 1, 'Expected combinational = action boxes');

  // Verify decision nodes render true SVG diamond <polygon> shapes
  const firstDiamondPoly = decisionNodes[0]!.children.find((c) => c.tag === 'polygon');
  assert.ok(firstDiamondPoly, 'activity_decision must render a diamond <polygon>');

  // Verify live cycle overlay marks guard TRUE when control `clear` fires
  const simModel = buildPresentedWaveform(
    parseWaveform({
      module: 'SaturatingCounter',
      num_samples: 2,
      signals: [
        { name: 'm_clock', kind: 'clock', width: 1, values_bin: ['1', '1'] },
        { name: 'clear', kind: 'control', width: 1, is_control: true, values_bin: ['1', '0'], fired_cycles: [0] },
      ],
      control_activity: [
        { cycle: 0, active_guards: 1, total_guards: 2, fired_controls: ['clear'] },
        { cycle: 1, active_guards: 0, total_guards: 2, fired_controls: [] },
      ],
    }),
  );
  const normAct = normalizeDiagramGraph(activityGraph);
  const ov0 = computeDiagramCycleOverlay(normAct, simModel, 0)!;
  assert.ok(
    Object.values(ov0.activeNodes).some((h) => h.badgeText === 'TRUE'),
    'Expected clear ? decision diamond to highlight TRUE on cycle 0',
  );
  const ov1 = computeDiagramCycleOverlay(normAct, simModel, 1)!;
  assert.equal(Object.keys(ov1.activeNodes).length, 0);
});

test('Activity parser regression: malformed live-edit inputs terminate immediately without hanging (C-1)', () => {
  const malformedCases = [
    'module M { if ({a, b) { y = 1; } }',
    'module M { if (a + { x = 1) } y = 2; }',
    'module M { alt { a : { x := 1; } } } }',
    'module M { seq { a := 1; } } }',
    'module M { func f { if (a == 1 { x := 1; } } }',
  ];
  for (const src of malformedCases) {
    const start = Date.now();
    const g = buildActivityDiagram([{ path: 'bad.nsx', content: src }], 'M');
    const elapsed = Date.now() - start;
    assert.ok(elapsed < 100, `Malformed input took ${elapsed}ms: ${src}`);
    assert.ok(g === null || g.kind === 'activity');
  }
});

test('Activity parser regression: UTF-16 emoji offsets, NSX constructs, and explicit missing target (H-1, H-3, M-3, L-3)', () => {
  const src = [
    '// 💡 LED Blinker with 😀 emoji comment',
    'declare Demo {',
    '    input opcode[8];',
    '    output out_a;',
    '    output out_b;',
    '    func_in run();',
    '}',
    'module Demo {',
    '    reg r[8] = 8\'d0;',
    '    label_name L_DONE;',
    '    out_a = opcode[0];',
    '    alt {',
    "        opcode[7:4] == 4'hA : {",
    "            r := 8'd1;",
    "            _stop(\"led=%b\", r);",
    '        }',
    '        else : {',
    '            dut.trigger(opcode == 8\'d0);',
    '            u.op(b = opcode);',
    '        }',
    '    }',
    '    func run {',
    '        seq {',
    "            r := 8'd2;",
    '            ;',
    "            r := 8'd3;",
    '        }',
    '    }',
    '    out_b = opcode[1];',
    '}',
  ].join('\n');

  // Explicit missing target must return null instead of falling back
  assert.equal(buildActivityDiagram([{ path: 'demo.nsx', content: src }], 'ExternalBlackbox'), null);

  const g = buildActivityDiagram([{ path: 'demo.nsx', content: src }], 'Demo');
  assert.ok(g);
  const nodes = g.nodes ?? [];
  const decisions = nodes.filter((n) => n.kind === 'activity_decision');
  assert.ok(
    decisions.some((d) => d.properties?.['guard_expr'] === "opcode[7:4] == 4'hA"),
    'Bit-slice colon inside alt guard must not split guard',
  );
  // Nested `{ ... }` must keep both `r := 8'd1` and `_stop(...)` as separate actions
  assert.ok(nodes.some((n) => n.kind === 'activity_reg' && n.label?.includes("r := 8'd1")));
  assert.ok(
    nodes.some((n) => n.kind === 'activity_call' && n.label?.includes('_stop("led=%b", r)')),
    '_stop with = inside string must be classified as call, not comb =',
  );
  assert.ok(
    nodes.some((n) => n.kind === 'activity_call' && n.label?.includes('u.op(b = opcode)')),
    'Named-arg call must be classified as call, not comb =',
  );
  // `seq` standalone `;` must appear as explicit Step 2 wait stage and preserve Step 3
  assert.ok(nodes.some((n) => n.properties?.['seq_step'] === 'Step 2' && n.label?.includes('wait 1 clk')));
  assert.ok(nodes.some((n) => n.properties?.['seq_step'] === 'Step 3' && n.label?.includes("r := 8'd3")));
  // Non-adjacent top-level comb statements (`out_a` line 11, `out_b` line 29) must NOT merge into one box
  const combNodes = nodes.filter((n) => n.kind === 'activity_comb' && n.properties?.['lane_kind'] === 'comb');
  assert.equal(combNodes.length, 2, 'Non-adjacent comb statements must stay separate blocks');
  assert.equal(combNodes[0]!.loc?.line, 11);
  assert.equal(combNodes[1]!.loc?.line, 29);
});

test('Activity layout regression: post-if/else and post-alt statements connect all branch exits (H-2)', () => {
  const src = [
    'declare SeqFlow { input a; input b; output y; }',
    'module SeqFlow {',
    '    reg r = 1\'b0;',
    '    state_name S0, S1;',
    '    state S0 {',
    '        if (a) {',
    "            r := 1'b1;",
    '        } else {',
    "            r := 1'b0;",
    '        }',
    '        goto S1;',
    '    }',
    '}',
  ].join('\n');
  const g = buildActivityDiagram([{ path: 'flow.nsx', content: src }], 'SeqFlow');
  assert.ok(g);
  const gotoNode = (g.nodes ?? []).find((n) => n.label?.includes('goto S1'));
  assert.ok(gotoNode);
  const incomingToGoto = (g.edges ?? []).filter((e) => e.target_node === gotoNode.id);
  assert.equal(incomingToGoto.length, 2, 'Both if and else branch exits must connect into following goto S1');
});

test('Activity live overlay regression: Tb->dut scope, active-lane gating, and alt short-circuit (H-4)', () => {
  const src = [
    'declare DutCtrl {',
    '    input mode_btn;',
    '    input force_off;',
    '    input lamp_test;',
    '    output led;',
    '    func_in toggle();',
    '}',
    'module DutCtrl {',
    "    reg led_r = 1'b0;",
    '    state_name S_OFF, S_ON;',
    '    first_state S_OFF;',
    '    led = led_r;',
    '    func toggle { led_r := ~led_r; }',
    '    alt {',
    "        force_off : led_r := 1'b0;",
    "        lamp_test : led_r := 1'b1;",
    '    }',
    '    state S_OFF { if (mode_btn) goto S_ON; }',
    '    state S_ON { if (mode_btn) goto S_OFF; }',
    '}',
  ].join('\n');
  const g = buildActivityDiagram([{ path: 'dut.nsx', content: src }], 'DutCtrl');
  assert.ok(g);
  const norm = normalizeDiagramGraph(g);

  // Waveform simulated from testbench `TbDutCtrl` wrapping `dut`
  const simModel = buildPresentedWaveform(
    parseWaveform({
      module: 'TbDutCtrl',
      num_samples: 1,
      signals: [
        { name: 'm_clock', kind: 'clock', width: 1, values_bin: ['1'] },
        { name: 'dut.mode_btn', local_name: 'mode_btn', scope: ['TbDutCtrl', 'dut'], kind: 'input', width: 1, values_bin: ['1'] },
        { name: 'dut.force_off', local_name: 'force_off', scope: ['TbDutCtrl', 'dut'], kind: 'input', width: 1, values_bin: ['1'] },
        { name: 'dut.lamp_test', local_name: 'lamp_test', scope: ['TbDutCtrl', 'dut'], kind: 'input', width: 1, values_bin: ['1'] },
        {
          name: 'dut.__fsm_0',
          local_name: '__fsm_0',
          scope: ['TbDutCtrl', 'dut'],
          kind: 'fsm',
          width: 1,
          fsm_enum: ['S_OFF', 'S_ON'],
          values_bin: ['0'],
          state_names: ['S_OFF'],
        },
        {
          name: 'dut.toggle',
          local_name: 'toggle',
          scope: ['TbDutCtrl', 'dut'],
          kind: 'control',
          width: 1,
          is_control: true,
          values_bin: ['1'],
          fired_cycles: [0],
        },
      ],
      control_activity: [
        { cycle: 0, active_guards: 1, total_guards: 1, fired_controls: ['dut.toggle'] },
      ],
    }),
  );

  const ov = computeDiagramCycleOverlay(norm, simModel, 0)!;
  const trigToggle = norm.nodes.find((n) => n.kind === 'activity_trigger' && n.properties['control_name'] === 'toggle');
  assert.ok(trigToggle && ov.activeNodes[trigToggle.id]?.badgeText === 'ACTIVE', 'Tb->dut func toggle must light up ACTIVE');

  const decForceOff = norm.nodes.find((n) => n.kind === 'activity_decision' && n.properties['guard_expr'] === 'force_off');
  const decLampTest = norm.nodes.find((n) => n.kind === 'activity_decision' && n.properties['guard_expr'] === 'lamp_test');
  assert.ok(decForceOff && ov.activeNodes[decForceOff.id]?.badgeText === 'TRUE', 'Top alt arm force_off must be TRUE');
  assert.ok(decLampTest && !ov.activeNodes[decLampTest.id], 'Lower shadowed alt arm lamp_test must short-circuit off');

  const modeBtnDecs = norm.nodes.filter((n) => n.kind === 'activity_decision' && n.properties['guard_expr'] === 'mode_btn');
  assert.equal(modeBtnDecs.length, 2);
  const litModeBtns = modeBtnDecs.filter((d) => ov.activeNodes[d.id]?.badgeText === 'TRUE');
  assert.equal(litModeBtns.length, 1, 'Only the active FSM state lane may highlight mode_btn TRUE');
});
