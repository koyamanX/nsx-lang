// SPDX-License-Identifier: Apache-2.0
import type {
  DebugMapJson,
  DiagramGraphJson,
  SimWaveformJson,
  VerifyWaveformJson,
} from '@nsx/ui';
import assert from 'node:assert/strict';
import test from 'node:test';
import {
  CrossProbeCoordinator,
  type SourceNavigationRequest,
} from '../src/panels/crossProbeCoordinator.js';
import {
  buildWebviewHtml,
  type HostToWebviewMessage,
} from '../src/panels/protocol.js';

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
    { name: 'start_req', sv_name: 'start_req', dir: 'input', width: 1, loc: { file: SAMPLE_FILE, line: 2, column: 11 } },
    { name: 'busy_flag', sv_name: 'busy_flag', dir: 'output', width: 1, loc: { file: SAMPLE_FILE, line: 3, column: 12 } },
  ],
};

test('buildWebviewHtml emits strict Content-Security-Policy with nonce and role attribute', () => {
  const html = buildWebviewHtml({
    role: 'diagram',
    title: 'NSX Diagram: PktFsm',
    cspSource: 'vscode-webview://test-origin',
    scriptUri: 'vscode-webview://test-origin/dist/webview.js',
    styleUri: 'vscode-webview://test-origin/dist/webview.css',
    nonce: 'abc123nonce',
  });
  assert.ok(html.includes("default-src 'none'"));
  assert.ok(html.includes("script-src 'nonce-abc123nonce'"));
  assert.ok(!html.includes('unsafe-inline'));
  assert.ok(html.includes('data-nsx-role="diagram"'));
});

test('CrossProbeCoordinator synchronizes 3-way Diagram <-> Waveform <-> Editor selections and cycle overlays', async () => {
  const revealed: SourceNavigationRequest[] = [];
  const diagramInbox: HostToWebviewMessage[] = [];
  const waveformInbox: HostToWebviewMessage[] = [];

  const coordinator = new CrossProbeCoordinator({
    revealLocation: (req) => {
      revealed.push(req);
    },
  });
  coordinator.attachPanel('diagram', { postMessage: (msg) => void diagramInbox.push(msg) });
  coordinator.attachPanel('waveform', { postMessage: (msg) => void waveformInbox.push(msg) });

  coordinator.loadDiagrams('PktFsm', { block: SAMPLE_BLOCK_GRAPH, fsm: SAMPLE_FSM_GRAPH }, SAMPLE_DEBUG_MAP);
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
