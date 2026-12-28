// SPDX-License-Identifier: Apache-2.0
import type {
  DebugMapJson,
  DiagramGraphJson,
  SimWaveformJson,
  VerifyWaveformJson,
} from '@nsx/ui';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { join, resolve } from 'node:path';
import test from 'node:test';
import {
  CrossProbeCoordinator,
  resolveSourceFilePath,
  type SourceNavigationRequest,
} from '../src/panels/crossProbeCoordinator.js';
import {
  buildWebviewHtml,
  type HostToWebviewMessage,
  type WebviewToHostMessage,
} from '../src/panels/protocol.js';
import { createWebviewSyncBridge } from '../src/panels/webviewStateSync.js';

const extRoot = resolve(__dirname, '..', '..');
const SAMPLE_FILE = '/ws/src/pkt_fsm.nsx';

const SAMPLE_BLOCK_GRAPH: DiagramGraphJson = {
  schema_version: '1.0',
  kind: 'block',
  module: 'PktFsm',
  children: [
    {
      id: 'node_start',
      label: 'start_req',
      kind: 'boundary_input',
      properties: { port_name: 'start_req' },
      loc: { file: SAMPLE_FILE, line: 2, column: 5 },
      ports: [
        {
          id: 'port_start_out',
          name: 'start_req',
          direction: 'output',
          loc: { file: SAMPLE_FILE, line: 2, column: 11 },
        },
      ],
    },
    {
      id: 'node_busy',
      label: 'busy_flag',
      kind: 'boundary_output',
      properties: { port_name: 'busy_flag' },
      loc: { file: SAMPLE_FILE, line: 3, column: 5 },
      ports: [
        {
          id: 'port_busy_in',
          name: 'busy_flag',
          direction: 'input',
          loc: { file: SAMPLE_FILE, line: 3, column: 12 },
        },
      ],
    },
  ],
  edges: [
    {
      id: 'edge_busy',
      sources: ['port_start_out'],
      targets: ['port_busy_in'],
      label: 'busy_flag',
      loc: { file: SAMPLE_FILE, line: 9, column: 5 },
    },
  ],
};

const SAMPLE_FSM_GRAPH: DiagramGraphJson = {
  schema_version: '1.0',
  kind: 'fsm',
  module: 'PktFsm',
  children: [
    {
      id: 'state_idle',
      label: 'S_IDLE',
      kind: 'fsm_state',
      properties: { state_name: 'S_IDLE', fsm_name: 'FSM' },
      loc: { file: SAMPLE_FILE, line: 11, column: 5 },
    },
    {
      id: 'state_run',
      label: 'S_RUN',
      kind: 'fsm_state',
      properties: { state_name: 'S_RUN', fsm_name: 'FSM' },
      loc: { file: SAMPLE_FILE, line: 16, column: 5 },
    },
  ],
  edges: [],
};

const SAMPLE_SIM_WAVE: SimWaveformJson = {
  schema_version: '1.0',
  module: 'PktFsm',
  num_samples: 3,
  signals: [
    { name: 'start_req', display_name: 'start_req', width: 1, values_bin: ['0', '1', '0'] },
    { name: 'busy_flag', display_name: 'busy_flag', width: 1, values_bin: ['0', '0', '1'] },
    {
      name: 'FSM',
      display_name: 'FSM',
      kind: 'fsm',
      width: 1,
      values_bin: ['0', '0', '1'],
      state_names: ['S_IDLE', 'S_IDLE', 'S_RUN'],
    },
  ],
};

const SAMPLE_DEBUG_MAP: DebugMapJson = {
  schema_version: '1.0',
  module: 'PktFsm',
  ports: [
    {
      name: 'start_req',
      sv_name: 'start_req',
      dir: 'input',
      width: 1,
      loc: { file: SAMPLE_FILE, line: 2, column: 11 },
    },
    {
      name: 'busy_flag',
      sv_name: 'busy_flag',
      dir: 'output',
      width: 1,
      loc: { file: SAMPLE_FILE, line: 3, column: 12 },
    },
  ],
};

test('buildWebviewHtml keeps strict CSP while bundled webview.css carries SVG renderer and pane layout rules', () => {
  const html = buildWebviewHtml({
    role: 'diagram',
    title: 'NSX Diagram: PktFsm',
    cspSource: 'vscode-webview://test-origin',
    scriptUri: 'vscode-webview://test-origin/dist/webview.js',
    styleUri: 'vscode-webview://test-origin/dist/webview.css',
    nonce: 'abc123nonce',
  });
  assert.ok(html.includes("default-src 'none'"));
  assert.ok(html.includes("style-src vscode-webview://test-origin"));
  assert.ok(html.includes("script-src 'nonce-abc123nonce'"));
  assert.ok(!html.includes('unsafe-inline'));
  assert.ok(html.includes('data-nsx-role="diagram"'));

  const bundledCss = readFileSync(resolve(extRoot, 'dist', 'webview.css'), 'utf8');
  assert.ok(bundledCss.includes('.nsx-edge-data'));
  assert.ok(bundledCss.includes('.nsx-wave-step'));
  assert.ok(bundledCss.includes('.nsx-wave-violation-line'));
  assert.ok(bundledCss.includes('.nsx-vscode-host > .nsx-ui-workspace > .nsx-ui-panes'));
  assert.ok(bundledCss.includes('minmax(0, 1fr)'));
});

test('CrossProbeCoordinator synchronizes 3-way Diagram <-> Waveform <-> Editor selections and cycle overlays', async () => {
  const revealed: SourceNavigationRequest[] = [];
  const diagramInbox: HostToWebviewMessage[] = [];
  const waveformInbox: HostToWebviewMessage[] = [];

  const coordinator = new CrossProbeCoordinator({
    revealLocation: (req) => void revealed.push(req),
  });
  coordinator.attachPanel('diagram', { postMessage: (msg) => void diagramInbox.push(msg) });
  coordinator.attachPanel('waveform', { postMessage: (msg) => void waveformInbox.push(msg) });

  coordinator.loadDiagrams(
    'PktFsm',
    { block: SAMPLE_BLOCK_GRAPH, fsm: SAMPLE_FSM_GRAPH },
    SAMPLE_DEBUG_MAP,
  );
  coordinator.loadWaveform('PktFsm', SAMPLE_SIM_WAVE, SAMPLE_DEBUG_MAP);
  diagramInbox.length = 0;
  waveformInbox.length = 0;

  await coordinator.handleWebviewMessage('diagram', {
    type: 'selectDiagramElement',
    target: { nodeId: 'node_start' },
    diagramKind: 'block',
    origin: 'diagram',
  });
  assert.equal(revealed.at(-1)?.line, 2);
  assert.deepEqual(waveformInbox.at(-1), { type: 'selectSignal', signalName: 'start_req' });
  assert.equal(diagramInbox.length, 0);

  waveformInbox.length = 0;
  await coordinator.handleWebviewMessage('waveform', {
    type: 'selectSignal',
    signalName: 'busy_flag',
    origin: 'waveform',
  });
  assert.equal(revealed.at(-1)?.line, 3);
  assert.deepEqual(diagramInbox.at(-1), { type: 'selectSignal', signalName: 'busy_flag' });
  assert.equal(waveformInbox.length, 0);

  diagramInbox.length = 0;
  await coordinator.handleWebviewMessage('waveform', {
    type: 'setCycle',
    cycle: 2,
    secondaryCycle: 0,
    origin: 'waveform',
  });
  assert.deepEqual(diagramInbox.at(-1), { type: 'setCycle', cycle: 2, secondaryCycle: 0 });
  assert.deepEqual(coordinator.getSnapshot().diagramOverlay?.activeFsmStates, ['S_RUN']);

  diagramInbox.length = 0;
  waveformInbox.length = 0;
  const snapFromLine = coordinator.revealFromEditor(SAMPLE_FILE, 2, 11);
  assert.ok(snapFromLine.highlightedNodeIds.includes('node_start'));
  assert.equal(diagramInbox.at(-1)?.type, 'selectSourceLocation');
  assert.equal(waveformInbox.at(-1)?.type, 'selectSourceLocation');
});

test('CrossProbeCoordinator invalidates predecessor dataset on unrelated circuit transitions and honors explicit testbench association', async () => {
  const revealed: SourceNavigationRequest[] = [];
  const inbox: HostToWebviewMessage[] = [];
  const coordinator = new CrossProbeCoordinator({
    revealLocation: (req) => void revealed.push(req),
  });
  coordinator.attachPanel('diagram', { postMessage: (msg) => void inbox.push(msg) });

  // Load Circuit A waveform + debug map + selection
  coordinator.loadWaveform('CircuitA', SAMPLE_SIM_WAVE, SAMPLE_DEBUG_MAP);
  coordinator.revealFromEditor(SAMPLE_FILE, 99, 1, 'start_req');
  assert.ok(coordinator.getSnapshot().highlightedSignalIds.includes('sig:start_req'));

  // Transition to unrelated Circuit B with debugMap = null: must clear A's waveform, debugMap, and selection
  const blockB: DiagramGraphJson = {
    schema_version: '1.0',
    kind: 'block',
    module: 'CircuitB',
    children: [{ id: 'n_b', label: 'b_in', kind: 'boundary_input', properties: { port_name: 'b_in' } }],
    edges: [],
  };
  coordinator.loadDiagrams('CircuitB', { block: blockB }, null);
  const hydB = inbox.at(-1) as Extract<HostToWebviewMessage, { type: 'hydrate' }>;
  assert.equal(hydB.moduleName, 'CircuitB');
  assert.equal(hydB.waveform, null);
  assert.equal(hydB.debugMap, null);
  assert.deepEqual(coordinator.getSnapshot().highlightedSignalIds, []);

  // Selecting A's signal name must NOT navigate to A's source file
  revealed.length = 0;
  await coordinator.handleWebviewMessage('diagram', {
    type: 'selectSignal',
    signalName: 'start_req',
    origin: 'diagram',
  });
  assert.equal(revealed.length, 0);

  // Reverse transition: loadDiagrams(PktFsm) -> loadWaveform(UnrelatedWave) clears diagrams & debugMap
  coordinator.loadDiagrams('PktFsm', { block: SAMPLE_BLOCK_GRAPH, fsm: SAMPLE_FSM_GRAPH }, SAMPLE_DEBUG_MAP);
  coordinator.loadWaveform('UnrelatedWave', { schema_version: '1.0', module: 'UnrelatedWave', num_samples: 1, signals: [] }, null);
  const hydUnrel = inbox.at(-1) as Extract<HostToWebviewMessage, { type: 'hydrate' }>;
  assert.deepEqual(hydUnrel.diagrams, {});
  assert.equal(hydUnrel.debugMap, null);

  // Explicit testbench association preserves DUT diagrams and debugMap
  coordinator.loadDiagrams('PktFsm', { block: SAMPLE_BLOCK_GRAPH }, SAMPLE_DEBUG_MAP);
  coordinator.loadWaveform('PktFsmTb', SAMPLE_SIM_WAVE, null, { associatedModules: ['PktFsm'] });
  const hydAssoc = inbox.at(-1) as Extract<HostToWebviewMessage, { type: 'hydrate' }>;
  assert.equal(hydAssoc.diagrams.block?.module, 'PktFsm');
  assert.equal(hydAssoc.debugMap?.module, 'PktFsm');
});

test('WebviewSyncBridge replays late-attaching panel selection, removes omitted diagram kinds, and preserves clicked FSM state target', async () => {
  const revealed: SourceNavigationRequest[] = [];
  const coordinator = new CrossProbeCoordinator({
    revealLocation: (req) => void revealed.push(req),
  });
  coordinator.loadDiagrams('PktFsm', { block: SAMPLE_BLOCK_GRAPH, fsm: SAMPLE_FSM_GRAPH }, SAMPLE_DEBUG_MAP);
  coordinator.loadWaveform('PktFsm', SAMPLE_SIM_WAVE, SAMPLE_DEBUG_MAP);

  // Select signal via editor before any panel attaches
  coordinator.revealFromEditor('/other.nsx', 50, 1, 'busy_flag');
  assert.deepEqual(coordinator.getSnapshot().highlightedSignalIds, ['sig:busy_flag']);

  const hostOutbox: HostToWebviewMessage[] = [];
  const webviewToHost: WebviewToHostMessage[] = [];
  const bridge = createWebviewSyncBridge('diagram', (msg) => void webviewToHost.push(msg));
  coordinator.attachPanel('diagram', {
    postMessage: (msg) => {
      hostOutbox.push(msg);
      bridge.receiveHostMessage(msg);
    },
  });

  // Freshly attached store replayed busy_flag highlight without echoing messages back to host
  assert.deepEqual(bridge.store.getSnapshot().highlightedSignalIds, ['sig:busy_flag']);
  assert.equal(webviewToHost.length, 0);
  assert.deepEqual(bridge.store.getAvailableDiagramKinds(), ['block', 'fsm']);

  // Clicking FSM state S_RUN (line 16) sends selectDiagramElement (NOT selectSignal("FSM")) and navigates to line 16
  bridge.store.setActiveDiagramKind('fsm');
  webviewToHost.length = 0;
  bridge.store.selectDiagramElement({ nodeId: 'state_run' }, 'diagram');
  assert.equal(
    webviewToHost.some((m) => m.type === 'selectSignal'),
    false,
    'Diagram selection must not reduce S_RUN to selectSignal("FSM")',
  );
  const diagSelMsg = webviewToHost.find((m) => m.type === 'selectDiagramElement');
  assert.ok(diagSelMsg && diagSelMsg.type === 'selectDiagramElement');
  assert.deepEqual(diagSelMsg.target, { nodeId: 'state_run' });
  assert.equal(diagSelMsg.diagramKind, 'fsm');

  for (const msg of webviewToHost) {
    await coordinator.handleWebviewMessage('diagram', msg);
  }
  assert.equal(revealed.at(-1)?.line, 16);

  // Replacement hydration omitting FSM removes stale FSM diagram kind from both coordinator and webview store
  coordinator.loadDiagrams('PktFsm', { block: SAMPLE_BLOCK_GRAPH }, SAMPLE_DEBUG_MAP);
  assert.deepEqual(bridge.store.getAvailableDiagramKinds(), ['block']);
  assert.equal(bridge.store.getDiagram('fsm'), null);
});

test('CrossProbeCoordinator resolves manifest-relative source locations against sourceBaseDir while preserving absolute paths', async () => {
  const revealed: SourceNavigationRequest[] = [];
  const coordinator = new CrossProbeCoordinator({
    revealLocation: (req) => void revealed.push(req),
  });
  const manifestRoot = resolve('/tmp/nsx-manifest-proj');
  const relGraph: DiagramGraphJson = {
    schema_version: '1.0',
    kind: 'block',
    module: 'RelMod',
    children: [
      {
        id: 'n_rel',
        label: 'in_a',
        kind: 'boundary_input',
        properties: { port_name: 'in_a' },
        loc: { file: 'src/design.nsx', line: 7, column: 3 },
      },
    ],
    edges: [],
  };

  coordinator.loadDiagrams('RelMod', { block: relGraph }, null, {
    sourceBaseDir: manifestRoot,
  });
  await coordinator.handleWebviewMessage('diagram', {
    type: 'selectDiagramElement',
    target: { nodeId: 'n_rel' },
    diagramKind: 'block',
    origin: 'diagram',
  });
  assert.equal(revealed.at(-1)?.file, join(manifestRoot, 'src', 'design.nsx'));
  assert.equal(
    resolveSourceFilePath(SAMPLE_FILE, manifestRoot),
    SAMPLE_FILE,
  );
});

test('CrossProbeCoordinator auto-positions cursor on counterexample violationCycle', () => {
  const coordinator = new CrossProbeCoordinator({ revealLocation() {} });
  const verifyWave: VerifyWaveformJson = {
    schema_version: '1.0',
    module: 'ConflictMod',
    overall_status: 'VIOLATED',
    violation_cycle: 3,
    num_cycles: 4,
    violated_property: {
      kind: 'write_conflict',
      req_id: 'NSX-3.1-002',
      code: 'V6001',
      target: 'y',
      description: 'simultaneous conflicting drivers on y',
      violation_cycle: 3,
    },
    signals: [
      { name: 'y', display_name: 'y', width: 4, values_bin: ['0000', '0001', '0010', 'xxxx'] },
    ],
  };

  const snap = coordinator.loadWaveform('ConflictMod', verifyWave, null);
  assert.equal(snap.selectedCycle, 3);
});
