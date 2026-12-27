// SPDX-License-Identifier: Apache-2.0
import {
  CrossProbeController,
  mountNsxWorkspace,
  type CrossProbeSnapshot,
  type DiagramKind,
  type MountedNsxWorkspace,
} from '@nsx/ui';
import type {
  HostToWebviewMessage,
  NsxPanelRole,
  WebviewToHostMessage,
} from '../panels/protocol.js';

interface VsCodeWebviewApi {
  postMessage(msg: WebviewToHostMessage): void;
}

declare function acquireVsCodeApi(): VsCodeWebviewApi;

function detectRole(): NsxPanelRole {
  const attr = document.body?.getAttribute('data-nsx-role');
  return attr === 'waveform' ? 'waveform' : 'diagram';
}

function updateHeaderBanner(store: CrossProbeController, moduleName: string, role: NsxPanelRole): void {
  const badgeEl = document.getElementById('nsx-module-badge');
  const violationEl = document.getElementById('nsx-violation-banner');
  if (badgeEl) {
    const labelPrefix = role === 'waveform' ? 'Waveform' : 'Diagram';
    badgeEl.textContent = moduleName ? `${labelPrefix}: ${moduleName}` : labelPrefix;
  }
  if (!violationEl) return;
  const wf = store.getPresentedWaveform()?.waveform;
  if (wf && typeof wf.violationCycle === 'number') {
    const prop = wf.violatedProperty;
    const codeText = prop?.code ? `[${prop.code}] ` : '';
    const descText = prop?.description ?? 'Safety property violated';
    violationEl.textContent = `✗ VIOLATED @ Cycle ${wf.violationCycle}: ${codeText}${descText}`;
    violationEl.hidden = false;
  } else {
    violationEl.textContent = '';
    violationEl.hidden = true;
  }
}

function bootNsxWebview(): void {
  const vscodeApi = acquireVsCodeApi();
  const role = detectRole();
  const hostEl = document.getElementById('nsx-workspace-host');
  if (!hostEl) return;

  let applyingHostMessage = false;
  let lastDiagramKind: DiagramKind = 'block';
  let lastSelectedCycle = 0;
  let lastSecondaryCycle: number | null = null;
  let lastSymbolName: string | null = null;

  const store = new CrossProbeController({
    onRevealSource: (ev) => {
      if (applyingHostMessage) return;
      vscodeApi.postMessage({
        type: 'navigateToSource',
        file: ev.file,
        line: ev.line,
        column: ev.column,
        ...(ev.symbolName ? { symbolName: ev.symbolName } : {}),
        origin: role,
      });
    },
    onSelectionChange: (snap: CrossProbeSnapshot) => {
      if (applyingHostMessage) return;
      if (snap.activeDiagramKind !== lastDiagramKind) {
        lastDiagramKind = snap.activeDiagramKind;
        vscodeApi.postMessage({
          type: 'setDiagramKind',
          kind: snap.activeDiagramKind,
          origin: role,
        });
      }
      if (
        snap.selectedCycle !== lastSelectedCycle ||
        snap.secondaryCycle !== lastSecondaryCycle
      ) {
        lastSelectedCycle = snap.selectedCycle;
        lastSecondaryCycle = snap.secondaryCycle;
        vscodeApi.postMessage({
          type: 'setCycle',
          cycle: snap.selectedCycle,
          secondaryCycle: snap.secondaryCycle,
          origin: role,
        });
      }
      if (snap.activeSymbolName && snap.activeSymbolName !== lastSymbolName) {
        lastSymbolName = snap.activeSymbolName;
        vscodeApi.postMessage({
          type: 'selectSignal',
          signalName: snap.activeSymbolName,
          origin: role,
        });
      }
    },
  });

  const mounted: MountedNsxWorkspace = mountNsxWorkspace(hostEl, {
    store,
    injectStyles: false,
  });

  const syncSnapshotTrackers = (): void => {
    const snap = store.getSnapshot();
    lastDiagramKind = snap.activeDiagramKind;
    lastSelectedCycle = snap.selectedCycle;
    lastSecondaryCycle = snap.secondaryCycle;
    lastSymbolName = snap.activeSymbolName;
  };

  window.addEventListener('message', (event: MessageEvent<HostToWebviewMessage>) => {
    const msg = event.data;
    if (!msg || typeof msg.type !== 'string') return;

    applyingHostMessage = true;
    try {
      applyIncomingHostMessage(store, mounted, role, msg);
      syncSnapshotTrackers();
    } finally {
      applyingHostMessage = false;
    }
  });

  vscodeApi.postMessage({ type: 'ready', role });
}

function applyIncomingHostMessage(
  store: CrossProbeController,
  mounted: MountedNsxWorkspace,
  role: NsxPanelRole,
  msg: HostToWebviewMessage,
): void {
  switch (msg.type) {
    case 'hydrate': {
      store.setDebugMap(msg.debugMap);
      for (const kind of ['block', 'fsm', 'flow'] as const) {
        const g = msg.diagrams[kind];
        if (g) store.setDiagram(g, false);
      }
      store.setActiveDiagramKind(msg.activeDiagramKind);
      store.setWaveform(msg.waveform);
      store.setSelectedCycle(msg.selectedCycle);
      store.setSecondaryCycle(msg.secondaryCycle);
      updateHeaderBanner(store, msg.moduleName, role);
      mounted.render();
      return;
    }
    case 'selectSourceLocation':
      store.selectSourceLocation(msg.file, msg.line, msg.column);
      return;
    case 'selectSignal':
      store.selectWaveformSignal(msg.signalName, 'programmatic');
      return;
    case 'selectDiagramElement':
      if (msg.diagramKind) store.setActiveDiagramKind(msg.diagramKind);
      store.selectDiagramElement(msg.target, 'programmatic');
      return;
    case 'setCycle':
      store.setSelectedCycle(msg.cycle);
      store.setSecondaryCycle(msg.secondaryCycle);
      return;
    case 'setDiagramKind':
      store.setActiveDiagramKind(msg.kind);
      return;
  }
}

bootNsxWebview();
