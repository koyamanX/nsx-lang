// SPDX-License-Identifier: Apache-2.0
import {
  CrossProbeController,
  isValidSourceLocation,
  type CrossProbeSnapshot,
  type DebugMapJson,
  type DiagramGraphJson,
  type DiagramKind,
} from '@nsx/ui';
import { isAbsolute, resolve } from 'node:path';
import type {
  HostToWebviewMessage,
  NsxPanelRole,
  RawWaveformPayload,
  WebviewToHostMessage,
} from './protocol.js';

export interface WebviewMessagePort {
  postMessage(message: HostToWebviewMessage): PromiseLike<boolean> | boolean | void;
}

export interface SourceNavigationRequest {
  file: string;
  line: number;
  column: number;
  symbolName?: string;
  origin: NsxPanelRole;
}

export interface EditorNavigator {
  revealLocation(req: SourceNavigationRequest): Promise<void> | void;
}

export interface DatasetLoadOptions {
  /** Producing manifest directory or direct-file directory for resolving relative `loc.file` paths. */
  sourceBaseDir?: string | null;
  /** Explicit module names associated with this dataset (e.g. linking a testbench to its DUT). */
  associatedModules?: readonly string[];
}

export function resolveSourceFilePath(
  rawFile: string,
  sourceBaseDir: string | null,
): string {
  if (!rawFile || isAbsolute(rawFile) || !sourceBaseDir) {
    return rawFile;
  }
  return resolve(sourceBaseDir, rawFile);
}

export class CrossProbeCoordinator {
  private readonly store: CrossProbeController;
  private readonly ports = new Map<NsxPanelRole, WebviewMessagePort>();
  private readonly editorNavigator: EditorNavigator;
  private readonly associatedModules = new Set<string>();
  private moduleName = '';
  private sourceBaseDir: string | null = null;
  private diagrams: Partial<Record<DiagramKind, DiagramGraphJson>> = {};
  private waveform: RawWaveformPayload | null = null;
  private debugMap: DebugMapJson | null = null;

  public constructor(editorNavigator: EditorNavigator) {
    this.editorNavigator = editorNavigator;
    this.store = new CrossProbeController();
  }

  public getSnapshot(): CrossProbeSnapshot {
    return this.store.getSnapshot();
  }

  public getModuleName(): string {
    return this.moduleName;
  }

  public getSourceBaseDir(): string | null {
    return this.sourceBaseDir;
  }

  public attachPanel(role: NsxPanelRole, port: WebviewMessagePort): () => void {
    this.ports.set(role, port);
    this.sendHydrate(role);
    return () => {
      if (this.ports.get(role) === port) {
        this.ports.delete(role);
      }
    };
  }

  public loadDiagrams(
    moduleName: string,
    diagrams: Partial<Record<DiagramKind, DiagramGraphJson>>,
    debugMap: DebugMapJson | null = null,
    options: DatasetLoadOptions = {},
  ): CrossProbeSnapshot {
    const related = this.isRelatedCircuit(moduleName, options);
    if (!related) {
      this.resetCircuitData();
    }
    const exactSameModule = related && moduleName === this.moduleName;
    this.recordCircuitAssociation(moduleName, options);
    this.diagrams = { ...diagrams };

    if (debugMap !== null || !related || exactSameModule) {
      this.debugMap = debugMap;
      this.store.setDebugMap(debugMap);
    }

    this.store.setDiagrams(diagrams);
    this.broadcastHydrate();
    return this.store.getSnapshot();
  }

  public loadWaveform(
    moduleName: string,
    waveform: RawWaveformPayload,
    debugMap: DebugMapJson | null = null,
    options: DatasetLoadOptions = {},
  ): CrossProbeSnapshot {
    const related = this.isRelatedCircuit(moduleName, options);
    if (!related) {
      this.resetCircuitData();
    }
    const exactSameModule = related && moduleName === this.moduleName;
    this.recordCircuitAssociation(moduleName, options);
    this.waveform = waveform;

    if (debugMap !== null || !related || (exactSameModule && Object.keys(this.diagrams).length === 0)) {
      this.debugMap = debugMap;
      this.store.setDebugMap(debugMap);
    }

    this.store.setWaveform(waveform);
    const violationCycle = this.store.getPresentedWaveform()?.waveform.violationCycle;
    if (typeof violationCycle === 'number' && violationCycle >= 0) {
      this.store.setSelectedCycle(violationCycle);
    }
    this.broadcastHydrate();
    return this.store.getSnapshot();
  }

  public revealFromEditor(
    file: string,
    line1: number,
    column1 = 1,
    symbolAtCursor?: string,
  ): CrossProbeSnapshot {
    let snap = this.store.selectSourceLocation(file, line1, column1);
    const hasMatch =
      snap.highlightedNodeIds.length > 0 ||
      snap.highlightedPortIds.length > 0 ||
      snap.highlightedEdgeIds.length > 0 ||
      snap.highlightedSignalIds.length > 0;

    if (!hasMatch && symbolAtCursor) {
      snap = this.store.selectWaveformSignal(symbolAtCursor, 'editor');
      if (snap.highlightedSignalIds.length > 0 || snap.highlightedNodeIds.length > 0) {
        this.broadcastMessage({ type: 'selectSignal', signalName: symbolAtCursor });
        return snap;
      }
    }

    this.broadcastMessage({
      type: 'selectSourceLocation',
      file,
      line: Math.max(1, Math.trunc(line1)),
      column: Math.max(1, Math.trunc(column1)),
    });
    return snap;
  }

  public async handleWebviewMessage(
    senderRole: NsxPanelRole,
    msg: WebviewToHostMessage,
  ): Promise<void> {
    switch (msg.type) {
      case 'ready':
        this.sendHydrate(senderRole);
        return;
      case 'navigateToSource':
        await this.editorNavigator.revealLocation({
          file: resolveSourceFilePath(msg.file, this.sourceBaseDir),
          line: msg.line,
          column: msg.column,
          symbolName: msg.symbolName,
          origin: msg.origin,
        });
        return;
      case 'selectDiagramElement':
        await this.onDiagramElementSelected(senderRole, msg);
        return;
      case 'selectSignal':
        await this.onSignalSelected(senderRole, msg.signalName);
        return;
      case 'setCycle':
        this.store.setSelectedCycle(msg.cycle);
        this.store.setSecondaryCycle(msg.secondaryCycle);
        this.postToSibling(senderRole, {
          type: 'setCycle',
          cycle: this.store.getSnapshot().selectedCycle,
          secondaryCycle: this.store.getSnapshot().secondaryCycle,
        });
        return;
      case 'setDiagramKind':
        this.store.setActiveDiagramKind(msg.kind);
        this.postToSibling(senderRole, { type: 'setDiagramKind', kind: msg.kind });
        return;
    }
  }

  private isRelatedCircuit(
    nextModuleName: string,
    options: DatasetLoadOptions,
  ): boolean {
    if (!this.moduleName) {
      return false;
    }
    if (nextModuleName && (nextModuleName === this.moduleName || this.associatedModules.has(nextModuleName))) {
      return true;
    }
    const explicit = options.associatedModules ?? [];
    return explicit.some((m) => Boolean(m) && (m === this.moduleName || this.associatedModules.has(m)));
  }

  private recordCircuitAssociation(
    nextModuleName: string,
    options: DatasetLoadOptions,
  ): void {
    if (nextModuleName) {
      this.moduleName = nextModuleName;
      this.associatedModules.add(nextModuleName);
    } else if (!this.moduleName) {
      this.moduleName = '';
    }
    for (const assoc of options.associatedModules ?? []) {
      if (assoc) {
        this.associatedModules.add(assoc);
      }
    }
    if (options.sourceBaseDir !== undefined) {
      this.sourceBaseDir = options.sourceBaseDir;
    }
  }

  private resetCircuitData(): void {
    this.moduleName = '';
    this.sourceBaseDir = null;
    this.associatedModules.clear();
    this.diagrams = {};
    this.waveform = null;
    this.debugMap = null;
    this.store.clearSelection();
    this.store.setDebugMap(null);
    this.store.setDiagrams({});
    this.store.setWaveform(null);
    this.store.setSelectedCycle(0);
    this.store.setSecondaryCycle(null);
  }

  private async onDiagramElementSelected(
    senderRole: NsxPanelRole,
    msg: Extract<WebviewToHostMessage, { type: 'selectDiagramElement' }>,
  ): Promise<void> {
    if (this.store.getSnapshot().activeDiagramKind !== msg.diagramKind) {
      this.store.setActiveDiagramKind(msg.diagramKind);
    }
    const snap = this.store.selectDiagramElement(msg.target, 'diagram');
    if (snap.activeSource && isValidSourceLocation(snap.activeSource)) {
      await this.editorNavigator.revealLocation({
        file: resolveSourceFilePath(snap.activeSource.file, this.sourceBaseDir),
        line: snap.activeSource.line,
        column: snap.activeSource.column,
        ...(snap.activeSymbolName ? { symbolName: snap.activeSymbolName } : {}),
        origin: senderRole,
      });
    }
    if (snap.activeSymbolName) {
      this.postToSibling(senderRole, {
        type: 'selectSignal',
        signalName: snap.activeSymbolName,
      });
    } else if (snap.activeSource && isValidSourceLocation(snap.activeSource)) {
      this.postToSibling(senderRole, {
        type: 'selectSourceLocation',
        file: snap.activeSource.file,
        line: snap.activeSource.line,
        column: snap.activeSource.column,
      });
    }
  }

  private async onSignalSelected(
    senderRole: NsxPanelRole,
    signalName: string,
  ): Promise<void> {
    const snap = this.store.selectWaveformSignal(signalName, 'waveform');
    if (snap.activeSource && isValidSourceLocation(snap.activeSource)) {
      await this.editorNavigator.revealLocation({
        file: resolveSourceFilePath(snap.activeSource.file, this.sourceBaseDir),
        line: snap.activeSource.line,
        column: snap.activeSource.column,
        symbolName: snap.activeSymbolName ?? signalName,
        origin: senderRole,
      });
    }
    this.postToSibling(senderRole, {
      type: 'selectSignal',
      signalName: snap.activeSymbolName ?? signalName,
    });
  }

  private sendHydrate(role: NsxPanelRole): void {
    const port = this.ports.get(role);
    if (!port) return;
    const snap = this.store.getSnapshot();
    port.postMessage({
      type: 'hydrate',
      role,
      moduleName: this.moduleName,
      diagrams: this.diagrams,
      activeDiagramKind: snap.activeDiagramKind,
      waveform: this.waveform,
      debugMap: this.debugMap,
      selectedCycle: snap.selectedCycle,
      secondaryCycle: snap.secondaryCycle,
      selectedSource: snap.activeSource,
      selectedSignalName: snap.activeDiagramTarget ? null : snap.activeSymbolName,
      selectedDiagramTarget: snap.activeDiagramTarget,
    });
  }

  private broadcastHydrate(): void {
    for (const role of this.ports.keys()) {
      this.sendHydrate(role);
    }
  }

  private broadcastMessage(msg: HostToWebviewMessage): void {
    for (const port of this.ports.values()) {
      port.postMessage(msg);
    }
  }

  private postToSibling(senderRole: NsxPanelRole, msg: HostToWebviewMessage): void {
    const sibling: NsxPanelRole = senderRole === 'diagram' ? 'waveform' : 'diagram';
    this.ports.get(sibling)?.postMessage(msg);
  }
}
