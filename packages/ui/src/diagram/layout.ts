// SPDX-License-Identifier: Apache-2.0
import type {
  DiagramEdgeJson,
  DiagramGraphJson,
  DiagramKind,
  DiagramNodeJson,
  DiagramPortJson,
  NormalizedDiagramEdge,
  NormalizedDiagramGraph,
  NormalizedDiagramNode,
  NormalizedDiagramPort,
  SourceLocation,
} from '../types.js';
import { ensureSourceLocation } from '../utils/source.js';

export interface NormalizeDiagramOptions {
  forceAutoLayout?: boolean;
}

function parseKind(raw?: string): DiagramKind {
  if (raw === 'activity' || raw === 'fsm' || raw === 'flow') {
    return raw;
  }
  return 'block';
}

function resolveLabel(explicitLabel?: string, labels?: Array<{ text: string }>, fallback = ''): string {
  if (typeof explicitLabel === 'string' && explicitLabel.length > 0) {
    return explicitLabel;
  }
  const first = labels?.[0]?.text;
  if (typeof first === 'string' && first.length > 0) {
    return first;
  }
  return fallback;
}

function normalizePortSide(rawSide?: string, props?: Record<string, string>, dir?: string): 'WEST' | 'EAST' | 'NORTH' | 'SOUTH' {
  const candidate = (rawSide ?? props?.['elk.port.side'] ?? '').toUpperCase();
  if (candidate === 'WEST' || candidate === 'EAST' || candidate === 'NORTH' || candidate === 'SOUTH') {
    return candidate;
  }
  return dir === 'output' ? 'EAST' : 'WEST';
}

function normalizePort(raw: DiagramPortJson, parentLoc: SourceLocation): NormalizedDiagramPort {
  const props: Record<string, string> = { ...(raw.properties ?? {}) };
  const direction: 'input' | 'output' | 'inout' =
    raw.direction === 'output' || raw.direction === 'inout' ? raw.direction : 'input';
  const portKind: 'data' | 'control' = raw.port_kind === 'control' ? 'control' : 'data';
  const name = raw.name ?? raw.id;
  return {
    id: raw.id,
    name,
    label: resolveLabel(raw.label, raw.labels, name),
    portKind,
    controlKind: raw.control_kind ?? '',
    direction,
    side: normalizePortSide(raw.side, props, direction),
    bitWidth: typeof raw.bit_width === 'number' && raw.bit_width >= 0 ? Math.trunc(raw.bit_width) : 1,
    isSigned: Boolean(raw.signed),
    x: typeof raw.x === 'number' && Number.isFinite(raw.x) ? raw.x : 0,
    y: typeof raw.y === 'number' && Number.isFinite(raw.y) ? raw.y : 0,
    width: typeof raw.width === 'number' && raw.width > 0 ? raw.width : 8,
    height: typeof raw.height === 'number' && raw.height > 0 ? raw.height : 8,
    properties: props,
    loc: ensureSourceLocation(raw.loc, parentLoc),
  };
}

function normalizeNode(raw: DiagramNodeJson, graphLoc: SourceLocation): NormalizedDiagramNode {
  const nodeLoc = ensureSourceLocation(raw.loc, graphLoc);
  const props: Record<string, string> = { ...(raw.properties ?? {}) };
  const ports = (raw.ports ?? []).map((p) => normalizePort(p, nodeLoc));
  return {
    id: raw.id,
    label: resolveLabel(raw.label, raw.labels, raw.id),
    kind: raw.kind ?? 'instance',
    isInitial: Boolean(raw.is_initial || props['is_initial'] === 'true'),
    x: typeof raw.x === 'number' && Number.isFinite(raw.x) ? raw.x : 0,
    y: typeof raw.y === 'number' && Number.isFinite(raw.y) ? raw.y : 0,
    width: typeof raw.width === 'number' && Number.isFinite(raw.width) ? raw.width : 0,
    height: typeof raw.height === 'number' && Number.isFinite(raw.height) ? raw.height : 0,
    ports,
    properties: props,
    loc: nodeLoc,
  };
}

function normalizeEdgeKind(
  rawKind: string | undefined,
  graphKind: DiagramKind,
): 'data' | 'control' | 'transition' | 'flow' {
  if (rawKind === 'data' || rawKind === 'control' || rawKind === 'transition' || rawKind === 'flow') {
    return rawKind;
  }
  if (graphKind === 'fsm') {
    return 'transition';
  }
  if (graphKind === 'flow' || graphKind === 'activity') {
    return 'flow';
  }
  return 'data';
}

function normalizeEdges(
  rawEdges: DiagramEdgeJson[],
  nodes: NormalizedDiagramNode[],
  graphKind: DiagramKind,
  graphLoc: SourceLocation,
): NormalizedDiagramEdge[] {
  const portOwnerMap = new Map<string, string>();
  const nodeIds = new Set<string>();
  for (const n of nodes) {
    nodeIds.add(n.id);
    for (const p of n.ports) {
      portOwnerMap.set(p.id, n.id);
    }
  }

  return rawEdges.map((raw, idx) => {
    const source = raw.sources?.[0] ?? raw.source_port ?? raw.source_node ?? '';
    const target = raw.targets?.[0] ?? raw.target_port ?? raw.target_node ?? '';
    const sourceNode =
      raw.source_node ||
      portOwnerMap.get(source) ||
      (nodeIds.has(source) ? source : '');
    const targetNode =
      raw.target_node ||
      portOwnerMap.get(target) ||
      (nodeIds.has(target) ? target : '');
    const sourcePort = raw.source_port || (portOwnerMap.has(source) ? source : '');
    const targetPort = raw.target_port || (portOwnerMap.has(target) ? target : '');
    const edgeKind = normalizeEdgeKind(raw.edge_kind, graphKind);
    const style: 'solid' | 'dashed' =
      raw.style === 'dashed' || (raw.style === undefined && edgeKind === 'control')
        ? 'dashed'
        : 'solid';

    return {
      id: raw.id || `e${idx}`,
      source,
      target,
      sourceNode,
      sourcePort,
      targetNode,
      targetPort,
      edgeKind,
      controlKind: raw.control_kind ?? '',
      style,
      label: resolveLabel(raw.label, raw.labels, ''),
      bitWidth: typeof raw.bit_width === 'number' && raw.bit_width >= 0 ? Math.trunc(raw.bit_width) : 0,
      ...(raw.sections && raw.sections.length > 0 ? { sections: raw.sections } : {}),
      loc: ensureSourceLocation(raw.loc, graphLoc),
    };
  });
}

function sizeSingleNode(node: NormalizedDiagramNode): void {
  if (node.kind === 'fsm_initial') {
    if (node.width <= 0) node.width = 24;
    if (node.height <= 0) node.height = 24;
    return;
  }

  if (node.kind === 'instance') {
    const westPorts = node.ports.filter((p) => p.side === 'WEST');
    const eastPorts = node.ports.filter((p) => p.side !== 'WEST');
    const maxWestChars = westPorts.reduce((m, p) => Math.max(m, p.label.length), 0);
    const maxEastChars = eastPorts.reduce((m, p) => Math.max(m, p.label.length), 0);
    const portRowSpan = (maxWestChars + maxEastChars) * 6.8 + 48;
    const titleSpan = node.label.length * 7.6 + 32;
    const portRows = Math.max(westPorts.length, eastPorts.length);
    if (node.width <= 0) {
      node.width = Math.max(176, Math.ceil(Math.max(portRowSpan, titleSpan)));
    }
    if (node.height <= 0) {
      node.height = portRows > 0 ? 40 + portRows * 22 + 10 : 52;
    }
    return;
  }

  const lines = node.label.split('\n');
  const maxLineChars = lines.reduce((m, ln) => Math.max(m, ln.length), 0);
  const minWidth = node.kind.startsWith('boundary_') ? 124 : 144;
  if (node.width <= 0) {
    node.width = Math.max(minWidth, Math.ceil(maxLineChars * 7.6 + 28));
  }
  if (node.height <= 0) {
    node.height =
      lines.length > 1
        ? 22 + lines.length * 16
        : node.kind.startsWith('boundary_')
          ? 38
          : 46;
  }
}

function layoutNodePorts(node: NormalizedDiagramNode, forceReposition: boolean): void {
  if (node.ports.length === 0) {
    return;
  }
  const hasUnpositioned =
    forceReposition || node.ports.every((p) => p.x === 0 && p.y === 0);
  if (!hasUnpositioned) {
    return;
  }

  const west = node.ports.filter((p) => p.side === 'WEST');
  const east = node.ports.filter((p) => p.side !== 'WEST');
  const topOffset = node.kind === 'instance' ? 44 : node.height * 0.5;
  const rowStep = node.kind === 'instance' ? 22 : 18;

  west.forEach((p, idx) => {
    p.x = 0;
    p.y = west.length === 1 && node.kind !== 'instance' ? node.height * 0.5 : topOffset + idx * rowStep;
  });
  east.forEach((p, idx) => {
    p.x = node.width;
    p.y = east.length === 1 && node.kind !== 'instance' ? node.height * 0.5 : topOffset + idx * rowStep;
  });
}

function isLeftBoundary(kind: string): boolean {
  return kind === 'boundary_input' || kind === 'boundary_inout' || kind === 'boundary_control_in';
}

function isRightBoundary(kind: string): boolean {
  return kind === 'boundary_output' || kind === 'boundary_control_out';
}

function hasExplicitNodeCoords(raw: DiagramNodeJson): boolean {
  return (
    typeof raw.x === 'number' &&
    Number.isFinite(raw.x) &&
    typeof raw.y === 'number' &&
    Number.isFinite(raw.y)
  );
}

function needsAutoLayout(
  nodes: NormalizedDiagramNode[],
  rawNodes: DiagramNodeJson[],
): boolean {
  if (nodes.length === 0) {
    return false;
  }
  if (nodes.some((n) => n.width <= 0 || n.height <= 0)) {
    return true;
  }
  if (rawNodes.every((raw) => !hasExplicitNodeCoords(raw))) {
    return true;
  }
  return nodes.length > 1 && nodes.every((n) => n.x === 0 && n.y === 0);
}

function computeNodeLayers(graph: NormalizedDiagramGraph): Map<string, number> {
  const layers = new Map<string, number>();
  const indexById = new Map<string, number>();
  graph.nodes.forEach((n, idx) => indexById.set(n.id, idx));

  if (graph.kind === 'block') {
    let hasInternal = false;
    for (const n of graph.nodes) {
      if (isLeftBoundary(n.kind)) {
        layers.set(n.id, 0);
      } else if (!isRightBoundary(n.kind)) {
        layers.set(n.id, 1);
        hasInternal = true;
      } else {
        layers.set(n.id, 1);
      }
    }

    const passes = Math.min(graph.nodes.length, 16);
    for (let pass = 0; pass < passes; pass += 1) {
      for (const e of graph.edges) {
        const sIdx = indexById.get(e.sourceNode);
        const tIdx = indexById.get(e.targetNode);
        if (sIdx === undefined || tIdx === undefined || sIdx >= tIdx) {
          continue;
        }
        const tn = graph.nodes[tIdx]!;
        if (!isLeftBoundary(tn.kind) && !isRightBoundary(tn.kind)) {
          const prev = layers.get(tn.id) ?? 1;
          const srcL = layers.get(e.sourceNode) ?? 0;
          layers.set(tn.id, Math.max(prev, srcL + 1));
        }
      }
    }

    let maxInternal = hasInternal ? 1 : 0;
    for (const n of graph.nodes) {
      if (!isLeftBoundary(n.kind) && !isRightBoundary(n.kind)) {
        maxInternal = Math.max(maxInternal, layers.get(n.id) ?? 1);
      }
    }
    for (const n of graph.nodes) {
      if (isRightBoundary(n.kind)) {
        layers.set(n.id, maxInternal + 1);
      }
    }
    return layers;
  }

  let hasZeroLayer = false;
  for (const n of graph.nodes) {
    const isRoot =
      n.kind === 'fsm_initial' ||
      n.kind === 'fsm_trigger' ||
      n.kind === 'proc_trigger' ||
      n.kind === 'seq_entry';
    layers.set(n.id, isRoot ? 0 : 1);
    if (isRoot) {
      hasZeroLayer = true;
    }
  }
  if (!hasZeroLayer && graph.nodes[0]) {
    layers.set(graph.nodes[0].id, 0);
  }

  const passes = Math.min(graph.nodes.length, 24);
  for (let pass = 0; pass < passes; pass += 1) {
    for (const e of graph.edges) {
      if (e.style === 'dashed' || e.sourceNode === e.targetNode) {
        continue;
      }
      const sIdx = indexById.get(e.sourceNode);
      const tIdx = indexById.get(e.targetNode);
      if (sIdx !== undefined && tIdx !== undefined && sIdx < tIdx) {
        const cur = layers.get(e.targetNode) ?? 1;
        const srcL = layers.get(e.sourceNode) ?? 0;
        layers.set(e.targetNode, Math.max(cur, srcL + 1));
      }
    }
  }
  return layers;
}

function orderColumnsByBarycenter(
  columns: Map<number, NormalizedDiagramNode[]>,
  edges: NormalizedDiagramEdge[],
): void {
  const sortedLayerKeys = [...columns.keys()].sort((a, b) => a - b);
  const rankMap = new Map<string, number>();
  for (const key of sortedLayerKeys) {
    columns.get(key)!.forEach((n, idx) => rankMap.set(n.id, idx));
  }

  for (let sweep = 0; sweep < 2; sweep += 1) {
    for (let li = 1; li < sortedLayerKeys.length; li += 1) {
      const key = sortedLayerKeys[li]!;
      const col = columns.get(key)!;
      if (col.length <= 1) {
        continue;
      }
      const scored = col.map((node, origIdx) => {
        const neighborRanks: number[] = [];
        for (const e of edges) {
          if (e.targetNode === node.id && e.sourceNode !== node.id) {
            const r = rankMap.get(e.sourceNode);
            if (r !== undefined) neighborRanks.push(r);
          }
        }
        const bary =
          neighborRanks.length > 0
            ? neighborRanks.reduce((a, b) => a + b, 0) / neighborRanks.length
            : origIdx;
        return { node, bary, origIdx };
      });
      scored.sort((a, b) => (a.bary !== b.bary ? a.bary - b.bary : a.origIdx - b.origIdx));
      const nextCol = scored.map((s) => s.node);
      columns.set(key, nextCol);
      nextCol.forEach((n, idx) => rankMap.set(n.id, idx));
    }
  }
}

function ensureSelfLoopAndCanvasBounds(graph: NormalizedDiagramGraph, allowShift: boolean): void {
  const nodeById = new Map(graph.nodes.map((n) => [n.id, n]));
  let shiftX = 0;
  let shiftY = 0;
  let maxRight = Math.max(360, graph.width);
  let maxBottom = Math.max(180, graph.height);

  for (const n of graph.nodes) {
    maxRight = Math.max(maxRight, n.x + n.width + 24);
    maxBottom = Math.max(maxBottom, n.y + n.height + 24);
  }

  for (const e of graph.edges) {
    if (e.sourceNode !== e.targetNode) {
      continue;
    }
    const sn = nodeById.get(e.sourceNode);
    if (!sn) {
      continue;
    }
    const midX = sn.x + sn.width * 0.5;
    const labelHalfW = e.label ? e.label.length * 3.6 + 14 : 0;
    const reqMinX = Math.min(sn.x - 32, midX - labelHalfW);
    const reqTopY = sn.y - (e.label ? 54 : 44);
    const routesBelow = !allowShift && sn.y < 48;
    if (allowShift) {
      if (reqMinX < 16) shiftX = Math.max(shiftX, 16 - reqMinX);
      if (reqTopY < 34) shiftY = Math.max(shiftY, 34 - reqTopY);
    }
    maxRight = Math.max(maxRight, sn.x + sn.width + 52, midX + labelHalfW + 24);
    maxBottom = Math.max(
      maxBottom,
      sn.y + sn.height + (routesBelow ? (e.label ? 64 : 52) : 24),
    );
  }

  if (allowShift && (shiftX > 0 || shiftY > 0)) {
    for (const n of graph.nodes) {
      n.x += shiftX;
      n.y += shiftY;
    }
    maxRight += shiftX;
    maxBottom += shiftY;
  }

  graph.width = Math.ceil(maxRight);
  graph.height = Math.ceil(maxBottom);
}

export function layoutDiagramGraph(graph: NormalizedDiagramGraph): NormalizedDiagramGraph {
  for (const n of graph.nodes) {
    sizeSingleNode(n);
  }
  for (const e of graph.edges) {
    delete e.sections;
  }

  const selfLoopIds = new Set<string>();
  for (const e of graph.edges) {
    if (e.sourceNode === e.targetNode) {
      selfLoopIds.add(e.sourceNode);
    }
  }

  const layerMap = computeNodeLayers(graph);
  const columns = new Map<number, NormalizedDiagramNode[]>();
  for (const n of graph.nodes) {
    const lyr = layerMap.get(n.id) ?? 0;
    const list = columns.get(lyr) ?? [];
    list.push(n);
    columns.set(lyr, list);
  }
  orderColumnsByBarycenter(columns, graph.edges);

  const sortedLayers = [...columns.keys()].sort((a, b) => a - b);
  const leftPad = 36;
  const topHeader = 56;
  const hGap = 96;
  const vGap = 26;
  const selfLoopExtra = 48;

  const colWidths = new Map<number, number>();
  const colHeights = new Map<number, number>();
  let maxColHeight = 0;

  for (const lyr of sortedLayers) {
    const col = columns.get(lyr)!;
    let cw = 0;
    let ch = 0;
    col.forEach((n, idx) => {
      cw = Math.max(cw, n.width);
      const extra = selfLoopIds.has(n.id) ? selfLoopExtra : 0;
      ch += extra + n.height + (idx > 0 ? vGap : 0);
    });
    colWidths.set(lyr, cw);
    colHeights.set(lyr, ch);
    maxColHeight = Math.max(maxColHeight, ch);
  }

  let curX = leftPad;
  for (const lyr of sortedLayers) {
    const col = columns.get(lyr)!;
    const cw = colWidths.get(lyr) ?? 160;
    const ch = colHeights.get(lyr) ?? 52;
    let curY = topHeader + (maxColHeight - ch) * 0.5;
    for (const n of col) {
      if (selfLoopIds.has(n.id)) {
        curY += selfLoopExtra;
      }
      n.x = curX + (cw - n.width) * 0.5;
      n.y = curY;
      layoutNodePorts(n, true);
      curY += n.height + vGap;
    }
    curX += cw + hGap;
  }

  graph.width = sortedLayers.length === 0 ? 360 : curX - hGap + leftPad;
  graph.height = topHeader + maxColHeight + 36;
  ensureSelfLoopAndCanvasBounds(graph, true);
  return graph;
}

export function normalizeDiagramGraph(
  input: DiagramGraphJson | NormalizedDiagramGraph | string,
  options: NormalizeDiagramOptions = {},
): NormalizedDiagramGraph {
  if (typeof input === 'object' && input !== null && 'moduleName' in input && 'schemaVersion' in input) {
    const cloned: NormalizedDiagramGraph = {
      ...input,
      nodes: input.nodes.map((n) => ({
        ...n,
        ports: n.ports.map((p) => ({ ...p, properties: { ...p.properties } })),
        properties: { ...n.properties },
      })),
      edges: input.edges.map((e) => ({
        ...e,
        ...(e.sections
          ? {
              sections: e.sections.map((sec) => ({
                ...sec,
                startPoint: { ...sec.startPoint },
                endPoint: { ...sec.endPoint },
                ...(sec.bendPoints ? { bendPoints: sec.bendPoints.map((bp) => ({ ...bp })) } : {}),
              })),
            }
          : {}),
      })),
    };
    return options.forceAutoLayout ? layoutDiagramGraph(cloned) : cloned;
  }

  const parsed: DiagramGraphJson =
    typeof input === 'string' ? (JSON.parse(input) as DiagramGraphJson) : input;
  const kind = parseKind(parsed.kind);
  const graphLoc = ensureSourceLocation(parsed.loc);
  const rawNodes = parsed.nodes ?? parsed.children ?? [];
  const nodes = rawNodes.map((n) => normalizeNode(n, graphLoc));
  const edges = normalizeEdges(parsed.edges ?? [], nodes, kind, graphLoc);

  const graph: NormalizedDiagramGraph = {
    schemaVersion: parsed.schema_version ?? '1.0',
    id: parsed.id ?? 'root',
    kind,
    moduleName: parsed.module ?? 'Module',
    baseModuleName: parsed.base_module ?? parsed.module ?? 'Module',
    loc: graphLoc,
    width: typeof parsed.width === 'number' && parsed.width > 0 ? parsed.width : 360,
    height: typeof parsed.height === 'number' && parsed.height > 0 ? parsed.height : 180,
    nodes,
    edges,
  };

  if (options.forceAutoLayout || needsAutoLayout(graph.nodes, rawNodes)) {
    return layoutDiagramGraph(graph);
  }

  for (const n of graph.nodes) {
    sizeSingleNode(n);
    layoutNodePorts(n, false);
  }
  ensureSelfLoopAndCanvasBounds(graph, false);
  return graph;
}
