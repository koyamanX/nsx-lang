// SPDX-License-Identifier: Apache-2.0
import assert from 'node:assert/strict';
import test from 'node:test';

import {
  createCrossProbeStore,
  mountNsxWorkspace,
  type DebugMapJson,
  type DiagramGraphJson,
  type RevealSourceEvent,
  type SimWaveformJson,
} from '../src/index.js';
import {
  TestDomEvent,
  createTestDomContainer,
  findXmlById,
  parseStrictSvg,
} from './helpers/xml_dom.js';

const DEMO_BLOCK: DiagramGraphJson = {
  schema_version: '1.0',
  kind: 'block',
  module: 'PipelineMod',
  loc: { file: '/workspace/rtl/pipeline.nsx', line: 10, column: 1 },
  nodes: [
    {
      id: 'port_seed_in',
      label: 'seed_in[8]',
      kind: 'boundary_input',
      ports: [
        {
          id: 'port_seed_in.out',
          name: 'seed_in',
          port_kind: 'data',
          direction: 'output',
          side: 'EAST',
          bit_width: 8,
          loc: { file: '/workspace/rtl/pipeline.nsx', line: 3, column: 5 },
        },
      ],
      properties: { port_name: 'seed_in' },
      loc: { file: '/workspace/rtl/pipeline.nsx', line: 3, column: 5 },
    },
    {
      id: 'inst_u0',
      label: 'u0 : StageCore',
      kind: 'instance',
      ports: [
        {
          id: 'inst_u0.port.din',
          name: 'din',
          label: 'din[8]',
          port_kind: 'data',
          direction: 'input',
          side: 'WEST',
          bit_width: 8,
          loc: { file: '/workspace/rtl/pipeline.nsx', line: 2, column: 5 },
        },
        {
          id: 'inst_u0.port.dout',
          name: 'dout',
          label: 'dout[8]',
          port_kind: 'data',
          direction: 'output',
          side: 'EAST',
          bit_width: 8,
          loc: { file: '/workspace/rtl/pipeline.nsx', line: 4, column: 5 },
        },
      ],
      properties: { instance_name: 'u0', target_module_name: 'StageCore' },
      loc: { file: '/workspace/rtl/pipeline.nsx', line: 12, column: 5 },
    },
    {
      id: 'port_result_out',
      label: 'result_out[8]',
      kind: 'boundary_output',
      ports: [
        {
          id: 'port_result_out.in',
          name: 'result_out',
          port_kind: 'data',
          direction: 'input',
          side: 'WEST',
          bit_width: 8,
          loc: { file: '/workspace/rtl/pipeline.nsx', line: 5, column: 5 },
        },
      ],
      properties: { port_name: 'result_out' },
      loc: { file: '/workspace/rtl/pipeline.nsx', line: 5, column: 5 },
    },
  ],
  edges: [
    {
      id: 'e_seed',
      source_node: 'port_seed_in',
      source_port: 'port_seed_in.out',
      target_node: 'inst_u0',
      target_port: 'inst_u0.port.din',
      edge_kind: 'data',
      style: 'solid',
      label: 'seed_in[8]',
      loc: { file: '/workspace/rtl/pipeline.nsx', line: 14, column: 5 },
    },
    {
      id: 'e_res',
      source_node: 'inst_u0',
      source_port: 'inst_u0.port.dout',
      target_node: 'port_result_out',
      target_port: 'port_result_out.in',
      edge_kind: 'data',
      style: 'solid',
      label: 'mid_bus[8]',
      loc: { file: '/workspace/rtl/pipeline.nsx', line: 15, column: 5 },
    },
  ],
};

const DEMO_FSM: DiagramGraphJson = {
  schema_version: '1.0',
  kind: 'fsm',
  module: 'PipelineMod',
  loc: { file: '/workspace/rtl/pipeline.nsx', line: 10, column: 1 },
  nodes: [
    { id: 'state_F_WAIT', label: 'F_WAIT', kind: 'fsm_state', is_initial: true, properties: { state_name: 'F_WAIT' }, loc: { file: '/workspace/rtl/pipeline.nsx', line: 20, column: 5 } },
    { id: 'state_F_ACTIVE', label: 'F_ACTIVE', kind: 'fsm_state', properties: { state_name: 'F_ACTIVE' }, loc: { file: '/workspace/rtl/pipeline.nsx', line: 26, column: 5 } },
  ],
  edges: [
    { id: 'e_f0', source_node: 'state_F_WAIT', target_node: 'state_F_ACTIVE', edge_kind: 'transition', label: 'go_flow', loc: { file: '/workspace/rtl/pipeline.nsx', line: 22, column: 9 } },
  ],
};

const DEMO_FLOW: DiagramGraphJson = {
  schema_version: '1.0',
  kind: 'flow',
  module: 'PipelineMod',
  loc: { file: '/workspace/rtl/pipeline.nsx', line: 10, column: 1 },
  nodes: [
    { id: 'proc_p_prepare', label: 'proc p_prepare', kind: 'proc', properties: { proc_name: 'p_prepare' }, loc: { file: '/workspace/rtl/pipeline.nsx', line: 30, column: 5 } },
    { id: 'seq_stage_0', label: 'stage 0 (while busy)', kind: 'seq_stage', properties: { stage_index: '0' }, loc: { file: '/workspace/rtl/pipeline.nsx', line: 36, column: 9 } },
  ],
  edges: [
    { id: 'e_fl0', source_node: 'proc_p_prepare', target_node: 'seq_stage_0', edge_kind: 'flow', style: 'solid', loc: { file: '/workspace/rtl/pipeline.nsx', line: 36, column: 9 } },
  ],
};

const DEMO_DEBUG_MAP: DebugMapJson = {
  schema_version: '1.0',
  module: 'PipelineMod',
  instances: [
    { logical_path: 'PipelineMod', sv_path: 'PipelineMod', module: 'PipelineMod' },
    { logical_path: 'PipelineMod.u0', sv_path: 'PipelineMod.u0', module: 'StageCore', loc: { file: '/workspace/rtl/pipeline.nsx', line: 12, column: 5 } },
  ],
  ports: [
    { name: 'seed_in', sv_name: 'seed_in', dir: 'input', width: 8, loc: { file: '/workspace/rtl/pipeline.nsx', line: 3, column: 5 } },
    { name: 'result_out', sv_name: 'result_out', dir: 'output', width: 8, loc: { file: '/workspace/rtl/pipeline.nsx', line: 5, column: 5 } },
  ],
  wires: [
    { name: 'mid_bus', sv_name: 'mid_bus', emitted: true, width: 8, loc: { file: '/workspace/rtl/pipeline.nsx', line: 11, column: 5 } },
  ],
  registers: [
    {
      name: '__fsm_0',
      ir_name: '__nsx_ctl_0_r',
      sv_name: '__nsx_ctl_0_r',
      width: 1,
      is_fsm_state: true,
      fsm_states: ['F_WAIT', 'F_ACTIVE'],
      loc: { file: '/workspace/rtl/pipeline.nsx', line: 18, column: 5 },
    },
    {
      name: '__proc_p_prepare_active',
      ir_name: '__nsx_ctl_1_r',
      sv_name: '__nsx_ctl_1_r',
      width: 1,
      is_fsm_state: false,
      fsm_states: [],
      loc: { file: '/workspace/rtl/pipeline.nsx', line: 30, column: 5 },
    },
    {
      name: '__seq_while_w0',
      ir_name: '__nsx_ctl_2_r',
      sv_name: '__nsx_ctl_2_r',
      width: 1,
      is_fsm_state: false,
      fsm_states: [],
      loc: { file: '/workspace/rtl/pipeline.nsx', line: 36, column: 9 },
    },
  ],
};

const DEMO_WAVE: SimWaveformJson = {
  schema_version: '1.0',
  module: 'PipelineMod',
  num_samples: 3,
  signals: [
    { name: 'm_clock', display_name: 'm_clock', kind: 'clock', width: 1, values_bin: ['1', '1', '1'] },
    { name: 'seed_in', display_name: 'seed_in', kind: 'input', width: 8, values_bin: ['00010010', '10100101', 'xxxxxxxx'] },
    { name: 'u0__din', display_name: 'u0.din', local_name: 'din', scope: ['PipelineMod', 'u0'], kind: 'wire', width: 8, values_bin: ['00010010', '10100101', 'xxxxxxxx'] },
    { name: 'mid_bus', display_name: 'mid_bus', kind: 'wire', width: 8, values_bin: ['00000000', '01011010', 'zzzzzzzz'] },
    { name: 'result_out', display_name: 'result_out', kind: 'output', width: 8, values_bin: ['00000000', '01011010', 'zzzzzzzz'] },
    {
      name: '__nsx_ctl_0_r',
      display_name: '__fsm_0',
      kind: 'fsm',
      width: 1,
      fsm_enum: ['F_WAIT', 'F_ACTIVE'],
      values_bin: ['0', '1', '1'],
      state_names: ['F_WAIT', 'F_ACTIVE', 'F_ACTIVE'],
    },
    {
      name: '__nsx_ctl_1_r',
      display_name: '__proc_p_prepare_active',
      kind: 'control',
      width: 1,
      is_control: true,
      values_bin: ['0', '1', '0'],
      fired_cycles: [1],
    },
    {
      name: '__nsx_ctl_2_r',
      display_name: '__seq_while_w0',
      kind: 'control',
      width: 1,
      is_control: true,
      values_bin: ['0', '0', '1'],
    },
  ],
};

test('3-way cross-probing synchronizes Diagram <-> Editor <-> Waveform and updates live cycle overlays across Block, FSM, and Flow views', () => {
  const revealed: RevealSourceEvent[] = [];
  const store = createCrossProbeStore({
    diagrams: {
      block: DEMO_BLOCK,
      fsm: DEMO_FSM,
      flow: DEMO_FLOW,
    },
    activeDiagramKind: 'block',
    waveform: DEMO_WAVE,
    debugMap: DEMO_DEBUG_MAP,
    initialCycle: 0,
    onRevealSource: (ev) => revealed.push(ev),
  });

  // 1. Diagram edge click -> reveals source line 15 & highlights `mid_bus` in waveform
  const afterEdgeClick = store.selectDiagramElement({ edgeId: 'e_res' });
  assert.equal(revealed.length, 1);
  assert.equal(revealed[0]!.line, 15);
  assert.equal(revealed[0]!.origin, 'diagram');
  assert.deepEqual(afterEdgeClick.highlightedEdgeIds, ['e_res']);
  assert.ok(afterEdgeClick.highlightedSignalIds.includes('sig:mid_bus'));

  // 2. Waveform signal click -> reveals source line 3 & highlights `port_seed_in` in block diagram
  const afterWaveClick = store.selectWaveformSignal('sig:seed_in');
  assert.equal(revealed.length, 2);
  assert.equal(revealed[1]!.line, 3);
  assert.equal(revealed[1]!.symbolName, 'seed_in');
  assert.equal(revealed[1]!.origin, 'waveform');
  assert.ok(afterWaveClick.highlightedNodeIds.includes('port_seed_in'));

  // 3. Editor cursor line selection (using relative suffix path!) -> highlights diagram + waveform WITHOUT echoing onRevealSource
  const afterEditorSelect = store.selectSourceLocation('rtl/pipeline.nsx', 5);
  assert.equal(revealed.length, 2, 'Editor-origin selection must not echo onRevealSource back');
  assert.ok(afterEditorSelect.highlightedNodeIds.includes('port_result_out'));
  assert.ok(afterEditorSelect.highlightedSignalIds.includes('sig:result_out'));

  // 4. Waveform cycle selection -> live overlay in Block view (cycle 1: 0xA5, 0x5A; cycle 2: X, Z)
  store.setSelectedCycle(1);
  const blockSvgC1 = store.renderDiagramSvg();
  parseStrictSvg(blockSvgC1);
  assert.ok(blockSvgC1.includes('0xA5'));
  assert.ok(blockSvgC1.includes('0x5A'));

  store.setSelectedCycle(2);
  const blockSvgC2 = store.renderDiagramSvg();
  const rootBlockC2 = parseStrictSvg(blockSvgC2);
  const seedOverlay = rootBlockC2.children
    .flatMap((c) => [c, ...c.children])
    .length;
  assert.ok(seedOverlay > 0);
  assert.ok(blockSvgC2.includes('data-value-state="x"'));
  assert.ok(blockSvgC2.includes('data-value-state="z"'));

  // 5. Switch to FSM view -> cycle 0 highlights F_WAIT, cycle 1 highlights F_ACTIVE
  store.setActiveDiagramKind('fsm');
  store.setSelectedCycle(0);
  const fsmRootC0 = parseStrictSvg(store.renderDiagramSvg());
  assert.ok(findXmlById(fsmRootC0, 'state_F_WAIT')!.attrs['class']!.includes('nsx-live-active-node'));
  assert.ok(!findXmlById(fsmRootC0, 'state_F_ACTIVE')!.attrs['class']!.includes('nsx-live-active-node'));

  store.setSelectedCycle(1);
  const fsmRootC1 = parseStrictSvg(store.renderDiagramSvg());
  assert.ok(!findXmlById(fsmRootC1, 'state_F_WAIT')!.attrs['class']!.includes('nsx-live-active-node'));
  assert.ok(findXmlById(fsmRootC1, 'state_F_ACTIVE')!.attrs['class']!.includes('nsx-live-active-node'));

  // 6. Switch to Flow view -> cycle 1 highlights `proc_p_prepare`, cycle 2 highlights `seq_stage_0` (via hidden `__seq_while_w0` debugMap loc!)
  store.setActiveDiagramKind('flow');
  const flowRootC1 = parseStrictSvg(store.renderDiagramSvg());
  assert.ok(findXmlById(flowRootC1, 'proc_p_prepare')!.attrs['class']!.includes('nsx-live-active-node'));

  store.setSelectedCycle(2);
  const flowRootC2 = parseStrictSvg(store.renderDiagramSvg());
  assert.ok(findXmlById(flowRootC2, 'seq_stage_0')!.attrs['class']!.includes('nsx-live-active-node'));
});

test('mountNsxWorkspace mounts interactive DOM panes, delegates click/wheel/drag/keyboard events, and cleans up on destroy', () => {
  const { container, rawContainer } = createTestDomContainer();
  const revealed: RevealSourceEvent[] = [];

  const mounted = mountNsxWorkspace(container, {
    diagrams: { block: DEMO_BLOCK, fsm: DEMO_FSM, flow: DEMO_FLOW },
    activeDiagramKind: 'block',
    waveform: DEMO_WAVE,
    debugMap: DEMO_DEBUG_MAP,
    onRevealSource: (ev) => revealed.push(ev),
  });

  // Click on diagram node `inst_u0`
  const rawDiagPane = rawContainer.querySelector('[data-nsx-pane="diagram"]')!;
  const instEl = rawDiagPane.querySelector('[data-node-id="inst_u0"]')!;
  instEl.dispatchEvent(new TestDomEvent('click'));
  assert.equal(revealed.length, 1);
  assert.equal(revealed[0]!.line, 12);

  // Wheel zoom & drag pan on diagram pane
  rawDiagPane.dispatchEvent(new TestDomEvent('wheel', { deltaY: -100, offsetX: 150, offsetY: 100 }));
  const zoomedIn = mounted.store.diagramViewport.getTransform().zoom;
  assert.ok(zoomedIn > 1.0);

  rawDiagPane.dispatchEvent(new TestDomEvent('mousedown', { button: 0, clientX: 50, clientY: 50 }));
  rawDiagPane.dispatchEvent(new TestDomEvent('mousemove', { clientX: 90, clientY: 75 }));
  rawDiagPane.dispatchEvent(new TestDomEvent('mouseup', { clientX: 90, clientY: 75 }));
  assert.notEqual(mounted.store.diagramViewport.getTransform().panX, 0);

  // Click cycle 1 hitbox on waveform pane, then Shift+click cycle 2 for Δ measurement
  const rawWavePane = rawContainer.querySelector('[data-nsx-pane="waveform"]')!;
  const cyc1Hit = rawWavePane.querySelector('[data-cycle="1"]')!;
  cyc1Hit.dispatchEvent(new TestDomEvent('click'));
  assert.equal(mounted.store.getSnapshot().selectedCycle, 1);

  const cyc2Hit = rawWavePane.querySelector('[data-cycle="2"]')!;
  cyc2Hit.dispatchEvent(new TestDomEvent('click', { shiftKey: true }));
  assert.deepEqual(mounted.store.getSnapshot().cursorDelta, { cycleA: 1, cycleB: 2, delta: 1 });
  const deltaReadout = rawContainer.querySelector('[data-nsx-readout="delta"]');
  assert.ok(deltaReadout);
  assert.ok(deltaReadout.textContent.includes('Δ=1c'));

  // Editor line selection scrolls matching waveform signal row into view
  mounted.store.selectSourceLocation('pipeline.nsx', 3);
  const seedRow = rawWavePane.querySelector('[data-signal-id="sig:seed_in"]')!;
  assert.ok(seedRow.scrollIntoViewCount >= 1);

  // Switch diagram tab via toolbar button (`FSM`) and step cycle via keyboard
  const fsmBtn = rawContainer.querySelector('[data-diagram-kind="fsm"]')!;
  fsmBtn.dispatchEvent(new TestDomEvent('click'));
  assert.equal(mounted.store.getSnapshot().activeDiagramKind, 'fsm');

  const wsRoot = rawContainer.querySelector('.nsx-ui-workspace')!;
  wsRoot.dispatchEvent(new TestDomEvent('keydown', { key: 'ArrowLeft' }));
  assert.equal(mounted.store.getSnapshot().selectedCycle, 0);

  mounted.destroy();
  assert.equal(rawContainer.children.length, 0);
});

test('CrossProbeStore normalizes primary/secondary cursors on load, excludes inherited rowsById keys, and reapplies activeSource highlights across setWaveform and setDebugMap', () => {
  // 1. Out-of-bounds initialCycle & secondaryCycle normalize on construction and when replacing with a shorter waveform
  const store = createCrossProbeStore({
    waveform: DEMO_WAVE, // 3 cycles (0..2)
    initialCycle: 99,
    secondaryCycle: 88,
  });
  assert.equal(store.getSnapshot().selectedCycle, 2);
  assert.equal(store.getSnapshot().secondaryCycle, 2);

  const twoCycleWave: SimWaveformJson = {
    module: 'ShortMod',
    num_samples: 2,
    signals: [
      { name: 'm_clock', kind: 'clock', width: 1, values_bin: ['1', '1'] },
      { name: 'constructor', display_name: 'constructor', kind: 'wire', width: 4, values_bin: ['0001', '0010'] },
    ],
  };
  const afterShortLoad = store.setWaveform(twoCycleWave);
  assert.equal(afterShortLoad.selectedCycle, 1);
  assert.equal(afterShortLoad.secondaryCycle, 1);
  parseStrictSvg(store.renderWaveformSvg());

  // 2. Selecting a signal literally named `constructor` or `toString` ignores Object.prototype
  const noMatchSnap = store.selectWaveformSignal('toString');
  assert.deepEqual(noMatchSnap.highlightedSignalIds, []);
  const ctorSnap = store.selectWaveformSignal('constructor');
  assert.deepEqual(ctorSnap.highlightedSignalIds, ['sig:constructor']);

  // 3. Selecting source line BEFORE setWaveform / setDebugMap highlights matching rows as soon as they arrive
  const delayedStore = createCrossProbeStore();
  delayedStore.selectSourceLocation('/workspace/rtl/pipeline.nsx', 11);
  assert.deepEqual(delayedStore.getSnapshot().highlightedSignalIds, []);

  // Load waveform without debugMap first (no loc yet on `mid_bus`), then load debugMap supplying line 11
  delayedStore.setWaveform(DEMO_WAVE);
  assert.deepEqual(delayedStore.getSnapshot().highlightedSignalIds, []);
  const afterDebugMap = delayedStore.setDebugMap(DEMO_DEBUG_MAP);
  assert.ok(afterDebugMap.highlightedSignalIds.includes('sig:mid_bus'));

  // Also test selecting line 3 before setWaveform when debugMap is already loaded
  const waveLateStore = createCrossProbeStore({ debugMap: DEMO_DEBUG_MAP });
  waveLateStore.selectSourceLocation('/workspace/rtl/pipeline.nsx', 3);
  assert.deepEqual(waveLateStore.getSnapshot().highlightedSignalIds, []);
  const afterWaveLoad = waveLateStore.setWaveform(DEMO_WAVE);
  assert.ok(afterWaveLoad.highlightedSignalIds.includes('sig:seed_in'));
});

test('mountNsxWorkspace preserves toolbar focus, synchronizes Fit viewport dimensions with SVG viewBox, and terminates drag on outside mouseup with full destroy cleanup', () => {
  const { doc, container, rawContainer } = createTestDomContainer();
  const mounted = mountNsxWorkspace(container, {
    diagrams: { block: DEMO_BLOCK, fsm: DEMO_FSM },
    activeDiagramKind: 'block',
    waveform: DEMO_WAVE,
    debugMap: DEMO_DEBUG_MAP,
    secondaryCycle: 2,
  });

  // 1. Focus preservation on next-cycle button and fallback to workspace root when clear-c2 removes itself
  const wsRoot = rawContainer.querySelector('.nsx-ui-workspace')!;
  const nextCycleBtn = rawContainer.querySelector('[data-toolbar-action="next-cycle"]')!;
  nextCycleBtn.focus();
  assert.equal(doc.activeElement, nextCycleBtn);
  nextCycleBtn.dispatchEvent(new TestDomEvent('click'));
  assert.equal(mounted.store.getSnapshot().selectedCycle, 1);
  assert.equal(doc.activeElement, nextCycleBtn, 'next-cycle button must retain focus after renderAll()');
  // Keyboard event dispatched on doc.activeElement bubbles to workspace root
  doc.activeElement.dispatchEvent(new TestDomEvent('keydown', { key: 'ArrowRight' }));
  assert.equal(mounted.store.getSnapshot().selectedCycle, 2);

  const clearC2Btn = rawContainer.querySelector('[data-toolbar-action="clear-c2"]')!;
  clearC2Btn.focus();
  clearC2Btn.dispatchEvent(new TestDomEvent('click'));
  assert.equal(mounted.store.getSnapshot().secondaryCycle, null);
  assert.equal(doc.activeElement, wsRoot, 'Focus must fall back to workspace root when Clear C2 removes itself');

  // 2. Fit synchronizes controller dimensions and SVG viewBox (both unmeasured and measured pane resize)
  const rawDiagPane = rawContainer.querySelector('[data-nsx-pane="diagram"]')!;
  const fitBtn = rawContainer.querySelector('[data-toolbar-action="zoom-fit"]')!;
  fitBtn.dispatchEvent(new TestDomEvent('click'));

  const checkAllNodesInsideViewBox = (): void => {
    const svgEl = rawDiagPane.querySelector('svg')!;
    const vbParts = (svgEl.getAttribute('viewBox') ?? '').split(/\s+/).map(Number);
    const [, , vbW, vbH] = vbParts;
    const vpSize = mounted.store.diagramViewport.getViewportSize();
    assert.equal(vpSize.width, vbW);
    assert.equal(vpSize.height, vbH);
    const tf = mounted.store.diagramViewport.getTransform();
    const graph = mounted.store.getActiveDiagram()!;
    for (const node of graph.nodes) {
      const left = tf.panX + node.x * tf.zoom;
      const top = tf.panY + node.y * tf.zoom;
      const right = tf.panX + (node.x + node.width) * tf.zoom;
      const bottom = tf.panY + (node.y + node.height) * tf.zoom;
      assert.ok(left >= 0 && right <= vbW!, `Node ${node.id} x=[${left}, ${right}] outside viewBox width ${vbW}`);
      assert.ok(top >= 0 && bottom <= vbH!, `Node ${node.id} y=[${top}, ${bottom}] outside viewBox height ${vbH}`);
    }
  };
  checkAllNodesInsideViewBox();

  // Simulate browser layout resize to 800x500 and trigger window resize + Fit
  rawDiagPane.clientWidth = 800;
  rawDiagPane.clientHeight = 500;
  doc.defaultView.dispatchEvent(new TestDomEvent('resize', { bubbles: false }));
  fitBtn.dispatchEvent(new TestDomEvent('click'));
  assert.deepEqual(mounted.store.diagramViewport.getViewportSize(), { width: 800, height: 500 });
  checkAllNodesInsideViewBox();

  // 3. Dragging inside diagramPane and releasing mouse inside waveformPane ends drag and does not swallow next click
  const rawWavePane = rawContainer.querySelector('[data-nsx-pane="waveform"]')!;
  rawDiagPane.dispatchEvent(new TestDomEvent('mousedown', { button: 0, clientX: 100, clientY: 100 }));
  rawDiagPane.dispatchEvent(new TestDomEvent('mousemove', { clientX: 130, clientY: 120 }));
  const panAfterDrag = mounted.store.diagramViewport.getTransform();
  // Release outside diagramPane (in waveformPane)
  rawWavePane.dispatchEvent(new TestDomEvent('mouseup', { clientX: 130, clientY: 120 }));
  // Returning to diagramPane without pressing mouse button must NOT pan
  rawDiagPane.dispatchEvent(new TestDomEvent('mousemove', { clientX: 200, clientY: 200 }));
  assert.deepEqual(mounted.store.diagramViewport.getTransform(), panAfterDrag);

  // Subsequent click inside diagramPane must NOT be swallowed by stale dragMoved
  const instEl = rawDiagPane.querySelector('[data-node-id="inst_u0"]')!;
  instEl.dispatchEvent(new TestDomEvent('click'));
  assert.ok(mounted.store.getSnapshot().highlightedNodeIds.includes('inst_u0'));

  // 4. destroy() removes all document and window listeners
  mounted.destroy();
  assert.equal(doc.listenerCount('mouseup'), 0);
  assert.equal(doc.listenerCount('pointerup'), 0);
  assert.equal(doc.listenerCount('pointercancel'), 0);
  assert.equal(doc.defaultView.listenerCount('blur'), 0);
  assert.equal(doc.defaultView.listenerCount('resize'), 0);
});

test('CrossProbeStore: preserves symbol-based correlation across setDebugMap and setWaveform refreshes', () => {
  const store = createCrossProbeStore({
    diagram: DEMO_BLOCK,
    waveform: DEMO_WAVE,
    debugMap: DEMO_DEBUG_MAP,
  });

  const s1 = store.selectWaveformSignal('mid_bus');
  assert.equal(s1.activeSymbolName, 'mid_bus');
  assert.ok(s1.highlightedEdgeIds.includes('e_res'));

  const s2 = store.setDebugMap(DEMO_DEBUG_MAP);
  assert.equal(s2.activeSymbolName, 'mid_bus');
  assert.ok(s2.highlightedEdgeIds.includes('e_res'));

  const s3 = store.setWaveform(DEMO_WAVE);
  assert.equal(s3.activeSymbolName, 'mid_bus');
  assert.ok(s3.highlightedEdgeIds.includes('e_res'));
});
