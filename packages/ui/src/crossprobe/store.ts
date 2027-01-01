// SPDX-License-Identifier: Apache-2.0
import { computeDiagramCycleOverlay } from '../diagram/overlay.js';
import { normalizeDiagramGraph } from '../diagram/layout.js';
import { renderDiagramSvg } from '../diagram/render.js';
import { DiagramViewportController, type DiagramViewportOptions } from '../diagram/viewport.js';
import type {
  CrossProbeCallbacks,
  CrossProbeOrigin,
  CrossProbeSnapshot,
  DebugMapJson,
  DiagramCycleOverlay,
  DiagramElementTarget,
  DiagramGraphJson,
  DiagramKind,
  NormalizedDiagramEdge,
  NormalizedDiagramGraph,
  NormalizedDiagramNode,
  NormalizedDiagramPort,
  ParsedWaveform,
  PresentedSignalRow,
  PresentedWaveformModel,
  SimWaveformJson,
  SourceLocation,
  StructDescriptor,
  VerifyWaveformJson,
} from '../types.js';
import { isValidSourceLocation, sourceLocationMatchesLine } from '../utils/source.js';
import { fmtSvgNum, getOwnRecordValue } from '../utils/xml.js';
import { WaveformViewportController, type WaveformControllerOptions } from '../waveform/controller.js';
import { parseWaveform } from '../waveform/parse.js';
import { buildPresentedWaveform } from '../waveform/presentation.js';
import { renderWaveformSvg, type RenderWaveformSvgOptions } from '../waveform/render.js';

export interface CrossProbeStoreOptions extends CrossProbeCallbacks {
  diagram?: DiagramGraphJson | NormalizedDiagramGraph | string | null;
  diagrams?: Partial<Record<DiagramKind, DiagramGraphJson | NormalizedDiagramGraph | string>>;
  activeDiagramKind?: DiagramKind;
  waveform?: string | SimWaveformJson | VerifyWaveformJson | ParsedWaveform | null;
  debugMap?: DebugMapJson | string | null;
  structs?: StructDescriptor[];
  showInternalSignals?: boolean;
  initialCycle?: number;
  secondaryCycle?: number | null;
  diagramViewport?: DiagramViewportOptions;
  waveformViewport?: WaveformControllerOptions;
}

function stripSignalWidth(label: string): string {
  return label.replace(/\[\d+(?::\d+)?\]$/, '').trim();
}

const ALL_DIAGRAM_KINDS: readonly DiagramKind[] = ['activity', 'block', 'fsm', 'flow'];

function extractNodeSymbols(node: NormalizedDiagramNode): string[] {
  const out: string[] = [];
  if (node.properties['symbols']) {
    for (const sym of node.properties['symbols'].split(',')) {
      const trimmed = sym.trim();
      if (trimmed) out.push(trimmed);
    }
  }
  if (node.properties['control_name']) {
    out.push(node.properties['control_name']);
  }
  if (node.properties['port_name']) {
    out.push(node.properties['port_name']);
  }
  if (node.properties['proc_name']) {
    out.push(
      node.properties['proc_name'],
      `proc ${node.properties['proc_name']}`,
      `__proc_${node.properties['proc_name']}_active`,
    );
  }
  if (node.properties['state_name']) {
    out.push('FSM', node.properties['fsm_name'] ?? '');
  }
  if (node.properties['instance_name']) {
    out.push(node.properties['instance_name']);
  }
  return out.filter(Boolean);
}

function extractPortSymbols(node: NormalizedDiagramNode, port: NormalizedDiagramPort): string[] {
  const inst = node.properties['instance_name'];
  if (inst) {
    return [`${inst}.${port.name}`, `${inst}__${port.name}`];
  }
  const topPort = node.properties['port_name'] ?? port.name;
  return [topPort, port.name];
}

function extractEdgeSymbols(edge: NormalizedDiagramEdge): string[] {
  return edge.label
    .split(/[,\s->]+/)
    .map((tok) => stripSignalWidth(tok))
    .filter((tok) => /^[A-Za-z_][A-Za-z0-9_.]*$/.test(tok));
}

function rowMatchesSymbols(row: PresentedSignalRow, symbols: Set<string>): boolean {
  if (symbols.size === 0) return false;
  for (const key of [row.logicalName, row.rawName, row.shortLabel, ...row.aliases]) {
    if (key && symbols.has(key)) {
      return true;
    }
  }
  // If an instance name itself was selected (e.g. `u_stage0`), match scoped signals under `u_stage0`
  if (row.scopePath.length > 1) {
    const subScope = row.scopePath.slice(1).join('.');
    if (symbols.has(subScope)) {
      return true;
    }
  }
  return false;
}

export class CrossProbeController {
  private readonly diagrams: Partial<Record<DiagramKind, NormalizedDiagramGraph>> = {};
  private activeDiagramKind: DiagramKind = 'block';
  private rawWaveform: ParsedWaveform | null = null;
  private debugMap: DebugMapJson | null = null;
  private structs: StructDescriptor[];
  private showInternalSignals: boolean;
  private presentedWaveform: PresentedWaveformModel | null = null;

  private activeSource: SourceLocation | null = null;
  private activeSymbolName: string | null = null;
  private activeDiagramTarget: DiagramElementTarget | null = null;
  private activeWaveformSignalKey: string | null = null;
  private highlightedNodeIds: string[] = [];
  private highlightedPortIds: string[] = [];
  private highlightedEdgeIds: string[] = [];
  private highlightedSignalIds: string[] = [];
  private diagramOverlay: DiagramCycleOverlay | null = null;

  public readonly diagramViewport: DiagramViewportController;
  public readonly waveformController: WaveformViewportController;

  private readonly callbacks: CrossProbeCallbacks;
  private readonly listeners = new Set<(snapshot: CrossProbeSnapshot) => void>();

  public constructor(options: CrossProbeStoreOptions = {}) {
    this.structs = options.structs ? [...options.structs] : [];
    this.showInternalSignals = Boolean(options.showInternalSignals);
    this.callbacks = {
      onRevealSource: options.onRevealSource,
      onSelectionChange: options.onSelectionChange,
      onCycleChange: options.onCycleChange,
    };

    this.diagramViewport = new DiagramViewportController(options.diagramViewport);
    this.waveformController = new WaveformViewportController({
      ...options.waveformViewport,
      ...(options.initialCycle !== undefined ? { initialCycle: options.initialCycle } : {}),
      ...(options.secondaryCycle !== undefined ? { secondaryCycle: options.secondaryCycle } : {}),
    });

    if (options.debugMap) {
      this.debugMap =
        typeof options.debugMap === 'string'
          ? (JSON.parse(options.debugMap) as DebugMapJson)
          : options.debugMap;
    }

    if (options.diagrams) {
      for (const kind of ALL_DIAGRAM_KINDS) {
        const g = options.diagrams[kind];
        if (g) {
          this.diagrams[kind] = normalizeDiagramGraph(g);
        }
      }
    }

    if (options.diagram) {
      const norm = normalizeDiagramGraph(options.diagram);
      this.diagrams[norm.kind] = norm;
      this.activeDiagramKind = norm.kind;
    }

    if (options.activeDiagramKind && this.diagrams[options.activeDiagramKind]) {
      this.activeDiagramKind = options.activeDiagramKind;
    } else {
      const firstAvail = ALL_DIAGRAM_KINDS.find((k) => Boolean(this.diagrams[k]));
      if (firstAvail) {
        this.activeDiagramKind = firstAvail;
      } else if (options.activeDiagramKind) {
        this.activeDiagramKind = options.activeDiagramKind;
      }
    }

    if (options.waveform) {
      this.rawWaveform = parseWaveform(options.waveform);
      this.normalizeWaveformCursors();
    }

    this.rebuildPresentationAndOverlay();
  }

  public subscribe(listener: (snapshot: CrossProbeSnapshot) => void): () => void {
    this.listeners.add(listener);
    return () => {
      this.listeners.delete(listener);
    };
  }

  public getActiveDiagram(): NormalizedDiagramGraph | null {
    return this.diagrams[this.activeDiagramKind] ?? null;
  }

  public getDiagram(kind: DiagramKind): NormalizedDiagramGraph | null {
    return this.diagrams[kind] ?? null;
  }

  public getAvailableDiagramKinds(): DiagramKind[] {
    return ALL_DIAGRAM_KINDS.filter((k) => Boolean(this.diagrams[k]));
  }

  public getPresentedWaveform(): PresentedWaveformModel | null {
    return this.presentedWaveform;
  }

  public getSnapshot(): CrossProbeSnapshot {
    return {
      activeDiagramKind: this.activeDiagramKind,
      activeSource: this.activeSource ? { ...this.activeSource } : null,
      activeSymbolName: this.activeSymbolName,
      activeDiagramTarget: this.activeDiagramTarget ? { ...this.activeDiagramTarget } : null,
      highlightedNodeIds: [...this.highlightedNodeIds],
      highlightedPortIds: [...this.highlightedPortIds],
      highlightedEdgeIds: [...this.highlightedEdgeIds],
      highlightedSignalIds: [...this.highlightedSignalIds],
      selectedCycle: this.waveformController.getPrimaryCursor(),
      secondaryCycle: this.waveformController.getSecondaryCursor(),
      cursorDelta: this.waveformController.getCursorDelta(),
      diagramOverlay: this.diagramOverlay,
    };
  }

  public setActiveDiagramKind(kind: DiagramKind): CrossProbeSnapshot {
    this.activeDiagramKind = kind;
    this.recomputeOverlayOnly();
    this.reapplyActiveSelectionHighlights();
    return this.notifySelection();
  }

  public setDiagram(
    input: DiagramGraphJson | NormalizedDiagramGraph | string,
    makeActive = true,
  ): CrossProbeSnapshot {
    const norm = normalizeDiagramGraph(input);
    this.diagrams[norm.kind] = norm;
    if (makeActive) {
      this.activeDiagramKind = norm.kind;
    }
    this.rebuildPresentationAndOverlay();
    return this.notifySelection();
  }

  public setDiagrams(
    diagrams: Partial<Record<DiagramKind, DiagramGraphJson | NormalizedDiagramGraph | string>>,
    preferredActiveKind?: DiagramKind,
  ): CrossProbeSnapshot {
    for (const kind of ALL_DIAGRAM_KINDS) {
      delete this.diagrams[kind];
    }
    let firstAvail: DiagramKind | null = null;
    for (const kind of ALL_DIAGRAM_KINDS) {
      const graph = diagrams[kind];
      if (graph) {
        this.diagrams[kind] = normalizeDiagramGraph(graph);
        if (firstAvail === null) {
          firstAvail = kind;
        }
      }
    }
    if (preferredActiveKind && this.diagrams[preferredActiveKind]) {
      this.activeDiagramKind = preferredActiveKind;
    } else if (firstAvail) {
      this.activeDiagramKind = firstAvail;
    } else {
      this.activeDiagramKind = preferredActiveKind ?? 'block';
    }
    if (this.activeDiagramTarget && !this.applyDiagramTargetSelection(this.activeDiagramTarget)) {
      this.activeDiagramTarget = null;
    }
    this.rebuildPresentationAndOverlay();
    return this.notifySelection();
  }

  public setWaveform(
    input: string | SimWaveformJson | VerifyWaveformJson | ParsedWaveform | null,
  ): CrossProbeSnapshot {
    this.rawWaveform = input ? parseWaveform(input) : null;
    this.normalizeWaveformCursors();
    this.rebuildPresentationAndOverlay();
    return this.notifySelection();
  }

  public setDebugMap(debugMap: DebugMapJson | string | null): CrossProbeSnapshot {
    this.debugMap =
      typeof debugMap === 'string' ? (JSON.parse(debugMap) as DebugMapJson) : debugMap;
    this.rebuildPresentationAndOverlay();
    return this.notifySelection();
  }

  public selectDiagramElement(
    target: { nodeId?: string; portId?: string; edgeId?: string },
    origin: CrossProbeOrigin = 'diagram',
  ): CrossProbeSnapshot {
    if (!this.applyDiagramTargetSelection(target)) {
      return this.getSnapshot();
    }

    if (this.activeSource && origin !== 'editor') {
      this.callbacks.onRevealSource?.({
        file: this.activeSource.file,
        line: this.activeSource.line,
        column: this.activeSource.column,
        ...(this.activeSymbolName ? { symbolName: this.activeSymbolName } : {}),
        origin,
      });
    }

    return this.notifySelection();
  }

  private applyDiagramTargetSelection(target: {
    nodeId?: string;
    portId?: string;
    edgeId?: string;
  }): boolean {
    const graph = this.getActiveDiagram();
    if (!graph) {
      return false;
    }

    let chosenLoc: SourceLocation | null = null;
    let symbolName: string | null = null;
    const symbols = new Set<string>();
    const nodeHighlights = new Set<string>();
    const portHighlights = new Set<string>();
    const edgeHighlights = new Set<string>();

    if (target.portId) {
      for (const node of graph.nodes) {
        const port = node.ports.find((p) => p.id === target.portId);
        if (port) {
          portHighlights.add(port.id);
          nodeHighlights.add(node.id);
          chosenLoc = isValidSourceLocation(port.loc) ? port.loc : node.loc;
          const syms = extractPortSymbols(node, port);
          syms.forEach((s) => symbols.add(s));
          symbolName = syms[0] ?? port.name;
          break;
        }
      }
    } else if (target.edgeId) {
      const edge = graph.edges.find((e) => e.id === target.edgeId);
      if (edge) {
        edgeHighlights.add(edge.id);
        chosenLoc = edge.loc;
        const syms = extractEdgeSymbols(edge);
        syms.forEach((s) => symbols.add(s));
        symbolName = syms[0] ?? (edge.label || edge.id);
      }
    } else if (target.nodeId) {
      const node = graph.nodes.find((n) => n.id === target.nodeId);
      if (node) {
        nodeHighlights.add(node.id);
        chosenLoc = node.loc;
        const syms = extractNodeSymbols(node);
        syms.forEach((s) => symbols.add(s));
        symbolName = syms[0] ?? node.label;
      }
    }

    if (nodeHighlights.size === 0 && portHighlights.size === 0 && edgeHighlights.size === 0) {
      return false;
    }

    const sigHighlights = new Set<string>();
    if (this.presentedWaveform) {
      for (const row of this.presentedWaveform.rows) {
        const bySym = rowMatchesSymbols(row, symbols);
        const byLoc =
          isValidSourceLocation(chosenLoc) &&
          sourceLocationMatchesLine(row.loc, chosenLoc.file, chosenLoc.line);
        if (bySym || byLoc) {
          sigHighlights.add(row.id);
          if (row.parentRowId) {
            this.waveformController.setRowExpanded(row.parentRowId, true);
          }
        }
      }
    }

    this.activeSource = isValidSourceLocation(chosenLoc) ? { ...chosenLoc } : null;
    this.activeSymbolName = symbolName;
    this.activeDiagramTarget = { ...target };
    this.activeWaveformSignalKey = null;
    this.highlightedNodeIds = [...nodeHighlights];
    this.highlightedPortIds = [...portHighlights];
    this.highlightedEdgeIds = [...edgeHighlights];
    this.highlightedSignalIds = [...sigHighlights];
    return true;
  }

  public selectWaveformSignal(
    signalIdOrName: string,
    origin: CrossProbeOrigin = 'waveform',
  ): CrossProbeSnapshot {
    if (!this.applyWaveformSignalSelection(signalIdOrName)) {
      return this.getSnapshot();
    }

    if (this.activeSource && origin !== 'editor' && this.activeSymbolName) {
      this.callbacks.onRevealSource?.({
        file: this.activeSource.file,
        line: this.activeSource.line,
        column: this.activeSource.column,
        symbolName: this.activeSymbolName,
        origin,
      });
    }

    return this.notifySelection();
  }

  private applyWaveformSignalSelection(signalIdOrName: string): boolean {
    const model = this.presentedWaveform;
    if (!model) {
      return false;
    }

    const row =
      getOwnRecordValue(model.rowsById, signalIdOrName) ??
      model.rows.find(
        (r) => r.logicalName === signalIdOrName || r.rawName === signalIdOrName,
      ) ??
      model.rows.find((r) => r.aliases.includes(signalIdOrName));
    if (!row) {
      return false;
    }

    const symbols = new Set<string>([
      row.logicalName,
      row.rawName,
      row.shortLabel,
      ...row.aliases,
    ]);
    // For struct rows/members, also correlate the parent struct base name
    const parentRow = row.parentRowId
      ? getOwnRecordValue(model.rowsById, row.parentRowId)
      : undefined;
    if (parentRow) {
      symbols.add(parentRow.logicalName);
    }

    const nodeHighlights = new Set<string>();
    const portHighlights = new Set<string>();
    const edgeHighlights = new Set<string>();
    let fallbackLoc: SourceLocation | null = isValidSourceLocation(row.loc) ? row.loc : null;

    const graph = this.getActiveDiagram();
    if (graph) {
      for (const node of graph.nodes) {
        const nodeSyms = extractNodeSymbols(node);
        const nodeMatch =
          nodeSyms.some((s) => symbols.has(s)) ||
          (fallbackLoc !== null && sourceLocationMatchesLine(node.loc, fallbackLoc.file, fallbackLoc.line));
        if (nodeMatch) {
          nodeHighlights.add(node.id);
          if (!fallbackLoc && isValidSourceLocation(node.loc)) {
            fallbackLoc = node.loc;
          }
        }
        for (const port of node.ports) {
          const portSyms = extractPortSymbols(node, port);
          const portMatch =
            portSyms.some((s) => symbols.has(s)) ||
            (fallbackLoc !== null && sourceLocationMatchesLine(port.loc, fallbackLoc.file, fallbackLoc.line));
          if (portMatch) {
            portHighlights.add(port.id);
            nodeHighlights.add(node.id);
            if (!fallbackLoc && isValidSourceLocation(port.loc)) {
              fallbackLoc = port.loc;
            }
          }
        }
      }
      for (const edge of graph.edges) {
        const edgeSyms = extractEdgeSymbols(edge);
        const edgeMatch =
          edgeSyms.some((s) => symbols.has(s)) ||
          (fallbackLoc !== null && sourceLocationMatchesLine(edge.loc, fallbackLoc.file, fallbackLoc.line));
        if (edgeMatch) {
          edgeHighlights.add(edge.id);
          if (!fallbackLoc && isValidSourceLocation(edge.loc)) {
            fallbackLoc = edge.loc;
          }
        }
      }
    }

    this.activeSource = fallbackLoc ? { ...fallbackLoc } : null;
    this.activeSymbolName = row.logicalName;
    this.activeWaveformSignalKey = row.logicalName;
    this.activeDiagramTarget = null;
    this.highlightedSignalIds = [row.id];
    this.highlightedNodeIds = [...nodeHighlights];
    this.highlightedPortIds = [...portHighlights];
    this.highlightedEdgeIds = [...edgeHighlights];
    return true;
  }

  public selectSourceLocation(file: string, line: number, column = 1): CrossProbeSnapshot {
    this.activeSource = {
      file,
      line: Math.max(1, Math.trunc(line)),
      column: Math.max(1, Math.trunc(column)),
    };
    this.activeSymbolName = null;
    this.activeDiagramTarget = null;
    this.activeWaveformSignalKey = null;
    this.applySourceHighlights(this.activeSource.file, this.activeSource.line);
    return this.notifySelection();
  }

  public clearSelection(): CrossProbeSnapshot {
    this.activeSource = null;
    this.activeSymbolName = null;
    this.activeDiagramTarget = null;
    this.activeWaveformSignalKey = null;
    this.highlightedNodeIds = [];
    this.highlightedPortIds = [];
    this.highlightedEdgeIds = [];
    this.highlightedSignalIds = [];
    return this.notifySelection();
  }

  public setSelectedCycle(cycle: number): CrossProbeSnapshot {
    const maxCycles = this.rawWaveform?.numCycles;
    const clamped = this.waveformController.setPrimaryCursor(cycle, maxCycles);
    this.recomputeOverlayOnly();
    this.callbacks.onCycleChange?.(clamped, this.diagramOverlay);
    return this.notifySelection();
  }

  public setSecondaryCycle(cycle: number | null): CrossProbeSnapshot {
    const maxCycles = this.rawWaveform?.numCycles;
    this.waveformController.setSecondaryCursor(cycle, maxCycles);
    return this.notifySelection();
  }

  public renderDiagramSvg(
    options: {
      viewportWidth?: number;
      viewportHeight?: number;
      includeInlineStyle?: boolean;
    } = {},
  ): string {
    const graph = this.getActiveDiagram();
    if (!graph) {
      const emptyW =
        typeof options.viewportWidth === 'number' &&
        Number.isFinite(options.viewportWidth) &&
        options.viewportWidth > 0
          ? fmtSvgNum(options.viewportWidth)
          : '360';
      const emptyH =
        typeof options.viewportHeight === 'number' &&
        Number.isFinite(options.viewportHeight) &&
        options.viewportHeight > 0
          ? fmtSvgNum(options.viewportHeight)
          : '120';
      return `<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 ${emptyW} ${emptyH}" width="${emptyW}" height="${emptyH}"></svg>\n`;
    }
    return renderDiagramSvg(graph, {
      viewport: this.diagramViewport.getTransform(),
      viewportWidth: options.viewportWidth,
      viewportHeight: options.viewportHeight,
      highlightedNodeIds: this.highlightedNodeIds,
      highlightedPortIds: this.highlightedPortIds,
      highlightedEdgeIds: this.highlightedEdgeIds,
      overlay: this.diagramOverlay,
      includeInlineStyle: options.includeInlineStyle,
    });
  }

  public renderWaveformSvg(options: Omit<RenderWaveformSvgOptions, 'highlightedSignalIds'> = {}): string {
    if (!this.presentedWaveform) {
      return '<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 360 80" width="360" height="80"></svg>\n';
    }
    return renderWaveformSvg(this.presentedWaveform, this.waveformController, {
      ...options,
      highlightedSignalIds: this.highlightedSignalIds,
    });
  }

  private applySourceHighlights(file: string, line: number): void {
    const nodes = new Set<string>();
    const ports = new Set<string>();
    const edges = new Set<string>();
    const linkedSymbols = new Set<string>();

    const graph = this.getActiveDiagram();
    if (graph) {
      for (const node of graph.nodes) {
        if (sourceLocationMatchesLine(node.loc, file, line)) {
          nodes.add(node.id);
          extractNodeSymbols(node).forEach((s) => linkedSymbols.add(s));
        }
        for (const port of node.ports) {
          if (sourceLocationMatchesLine(port.loc, file, line)) {
            ports.add(port.id);
            nodes.add(node.id);
            extractPortSymbols(node, port).forEach((s) => linkedSymbols.add(s));
          }
        }
      }
      for (const edge of graph.edges) {
        if (sourceLocationMatchesLine(edge.loc, file, line)) {
          edges.add(edge.id);
          extractEdgeSymbols(edge).forEach((s) => linkedSymbols.add(s));
        }
      }
    }

    const signals = new Set<string>();
    if (this.presentedWaveform) {
      for (const row of this.presentedWaveform.rows) {
        if (
          sourceLocationMatchesLine(row.loc, file, line) ||
          rowMatchesSymbols(row, linkedSymbols)
        ) {
          signals.add(row.id);
          if (row.parentRowId) {
            this.waveformController.setRowExpanded(row.parentRowId, true);
          }
        }
      }
    }

    this.highlightedNodeIds = [...nodes];
    this.highlightedPortIds = [...ports];
    this.highlightedEdgeIds = [...edges];
    this.highlightedSignalIds = [...signals];
  }

  private normalizeWaveformCursors(): void {
    if (!this.rawWaveform || this.rawWaveform.numCycles <= 0) {
      this.waveformController.setPrimaryCursor(0);
      this.waveformController.setSecondaryCursor(null);
      this.waveformController.setScrollCycleOffset(0);
      return;
    }
    const maxCycles = this.rawWaveform.numCycles;
    this.waveformController.setPrimaryCursor(
      this.waveformController.getPrimaryCursor(),
      maxCycles,
    );
    const secondary = this.waveformController.getSecondaryCursor();
    if (secondary !== null) {
      this.waveformController.setSecondaryCursor(secondary, maxCycles);
    }
    this.waveformController.setScrollCycleOffset(
      this.waveformController.getScrollCycleOffset(),
      maxCycles,
    );
  }

  private reapplyActiveSelectionHighlights(): void {
    if (this.activeSymbolName !== null) {
      if (
        this.activeWaveformSignalKey &&
        this.applyWaveformSignalSelection(this.activeWaveformSignalKey)
      ) {
        return;
      }
      if (this.activeDiagramTarget && this.applyDiagramTargetSelection(this.activeDiagramTarget)) {
        return;
      }
      if (this.applySymbolCorrelationHighlights(this.activeSymbolName)) {
        return;
      }
    }
    if (this.activeSource) {
      this.applySourceHighlights(this.activeSource.file, this.activeSource.line);
    }
  }

  private applySymbolCorrelationHighlights(symbolName: string): boolean {
    if (this.applyWaveformSignalSelection(symbolName)) {
      return true;
    }
    const symbols = new Set<string>([symbolName]);
    const nodes = new Set<string>();
    const ports = new Set<string>();
    const edges = new Set<string>();
    const graph = this.getActiveDiagram();
    if (graph) {
      for (const node of graph.nodes) {
        if (extractNodeSymbols(node).some((s) => symbols.has(s))) {
          nodes.add(node.id);
        }
        for (const port of node.ports) {
          if (extractPortSymbols(node, port).some((s) => symbols.has(s))) {
            ports.add(port.id);
            nodes.add(node.id);
          }
        }
      }
      for (const edge of graph.edges) {
        if (extractEdgeSymbols(edge).some((s) => symbols.has(s))) {
          edges.add(edge.id);
        }
      }
    }
    if (nodes.size === 0 && ports.size === 0 && edges.size === 0) {
      return false;
    }
    this.highlightedNodeIds = [...nodes];
    this.highlightedPortIds = [...ports];
    this.highlightedEdgeIds = [...edges];
    this.highlightedSignalIds = [];
    return true;
  }

  private rebuildPresentationAndOverlay(): void {
    if (!this.rawWaveform) {
      this.presentedWaveform = null;
      this.diagramOverlay = null;
    } else {
      this.presentedWaveform = buildPresentedWaveform(this.rawWaveform, {
        debugMap: this.debugMap,
        diagrams: this.diagrams,
        structs: this.structs,
        showInternalSignals: this.showInternalSignals,
      });
      this.recomputeOverlayOnly();
    }
    this.reapplyActiveSelectionHighlights();
  }

  private recomputeOverlayOnly(): void {
    this.diagramOverlay = computeDiagramCycleOverlay(
      this.getActiveDiagram(),
      this.presentedWaveform,
      this.waveformController.getPrimaryCursor(),
    );
  }

  private notifySelection(): CrossProbeSnapshot {
    const snap = this.getSnapshot();
    this.callbacks.onSelectionChange?.(snap);
    for (const fn of this.listeners) {
      fn(snap);
    }
    return snap;
  }
}

export function createCrossProbeStore(options: CrossProbeStoreOptions = {}): CrossProbeController {
  return new CrossProbeController(options);
}
