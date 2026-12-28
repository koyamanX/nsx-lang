// SPDX-License-Identifier: Apache-2.0
import {
  CrossProbeController,
  type CrossProbeSnapshot,
  type DiagramElementTarget,
  type DiagramKind,
  type RevealSourceEvent,
} from '@nsx/ui';
import type {
  HostToWebviewMessage,
  NsxPanelRole,
  WebviewToHostMessage,
} from './protocol.js';

export function serializeDiagramTargetKey(
  kind: DiagramKind,
  target: DiagramElementTarget | null | undefined,
): string | null {
  if (!target) return null;
  if (!target.nodeId && !target.portId && !target.edgeId) return null;
  return `${kind}|${target.nodeId ?? ''}|${target.portId ?? ''}|${target.edgeId ?? ''}`;
}

function hasAnySelectionHighlight(snap: CrossProbeSnapshot): boolean {
  return (
    snap.highlightedNodeIds.length > 0 ||
    snap.highlightedPortIds.length > 0 ||
    snap.highlightedEdgeIds.length > 0 ||
    snap.highlightedSignalIds.length > 0
  );
}

function replayHydratedSelection(
  store: CrossProbeController,
  msg: Extract<HostToWebviewMessage, { type: 'hydrate' }>,
): void {
  let applied = false;
  if (msg.selectedDiagramTarget) {
    const snap = store.selectDiagramElement(msg.selectedDiagramTarget, 'programmatic');
    applied = hasAnySelectionHighlight(snap);
  }
  if (!applied && msg.selectedSignalName) {
    const snap = store.selectWaveformSignal(msg.selectedSignalName, 'programmatic');
    applied = hasAnySelectionHighlight(snap);
  }
  if (!applied && msg.selectedSource) {
    store.selectSourceLocation(
      msg.selectedSource.file,
      msg.selectedSource.line,
      msg.selectedSource.column,
    );
    applied = true;
  }
  if (!applied) {
    store.clearSelection();
  }
}

export function applyHostMessageToWebviewStore(
  store: CrossProbeController,
  msg: HostToWebviewMessage,
): void {
  switch (msg.type) {
    case 'hydrate':
      store.setDebugMap(msg.debugMap);
      store.setDiagrams(msg.diagrams, msg.activeDiagramKind);
      store.setWaveform(msg.waveform);
      store.setSelectedCycle(msg.selectedCycle);
      store.setSecondaryCycle(msg.secondaryCycle);
      replayHydratedSelection(store, msg);
      return;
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

export interface WebviewSyncBridge {
  readonly store: CrossProbeController;
  receiveHostMessage(msg: HostToWebviewMessage, afterApply?: () => void): void;
}

export function createWebviewSyncBridge(
  role: NsxPanelRole,
  postMessage: (msg: WebviewToHostMessage) => void,
): WebviewSyncBridge {
  let applyingHostMessage = false;
  let lastDiagramKind: DiagramKind = 'block';
  let lastSelectedCycle = 0;
  let lastSecondaryCycle: number | null = null;
  let lastDiagramTargetKey: string | null = null;
  let lastWaveformSignal: string | null = null;

  const onRevealSource = (ev: RevealSourceEvent): void => {
    if (applyingHostMessage) return;
    postMessage({
      type: 'navigateToSource',
      file: ev.file,
      line: ev.line,
      column: ev.column,
      ...(ev.symbolName ? { symbolName: ev.symbolName } : {}),
      origin: role,
    });
  };

  const onSelectionChange = (snap: CrossProbeSnapshot): void => {
    if (applyingHostMessage) return;
    if (snap.activeDiagramKind !== lastDiagramKind) {
      lastDiagramKind = snap.activeDiagramKind;
      postMessage({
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
      postMessage({
        type: 'setCycle',
        cycle: snap.selectedCycle,
        secondaryCycle: snap.secondaryCycle,
        origin: role,
      });
    }
    if (snap.activeDiagramTarget) {
      lastWaveformSignal = null;
      const targetKey = serializeDiagramTargetKey(
        snap.activeDiagramKind,
        snap.activeDiagramTarget,
      );
      if (targetKey && targetKey !== lastDiagramTargetKey) {
        lastDiagramTargetKey = targetKey;
        postMessage({
          type: 'selectDiagramElement',
          target: snap.activeDiagramTarget,
          diagramKind: snap.activeDiagramKind,
          origin: role,
        });
      }
      return;
    }
    lastDiagramTargetKey = null;
    if (snap.activeSymbolName && snap.activeSymbolName !== lastWaveformSignal) {
      lastWaveformSignal = snap.activeSymbolName;
      postMessage({
        type: 'selectSignal',
        signalName: snap.activeSymbolName,
        origin: role,
      });
    } else if (!snap.activeSymbolName) {
      lastWaveformSignal = null;
    }
  };

  const store = new CrossProbeController({ onRevealSource, onSelectionChange });

  const syncTrackers = (): void => {
    const snap = store.getSnapshot();
    lastDiagramKind = snap.activeDiagramKind;
    lastSelectedCycle = snap.selectedCycle;
    lastSecondaryCycle = snap.secondaryCycle;
    lastDiagramTargetKey = serializeDiagramTargetKey(
      snap.activeDiagramKind,
      snap.activeDiagramTarget,
    );
    lastWaveformSignal = snap.activeDiagramTarget ? null : snap.activeSymbolName;
  };

  return {
    store,
    receiveHostMessage(msg: HostToWebviewMessage, afterApply?: () => void): void {
      applyingHostMessage = true;
      try {
        applyHostMessageToWebviewStore(store, msg);
        afterApply?.();
        syncTrackers();
      } finally {
        applyingHostMessage = false;
      }
    },
  };
}
