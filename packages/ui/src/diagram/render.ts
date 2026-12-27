// SPDX-License-Identifier: Apache-2.0
import type {
  DiagramCycleOverlay,
  DiagramGraphJson,
  DiagramPoint,
  DiagramViewportTransform,
  LiveValueHealth,
  NormalizedDiagramEdge,
  NormalizedDiagramGraph,
  NormalizedDiagramNode,
  NormalizedDiagramPort,
} from '../types.js';
import {
  escapeXml,
  fmtSvgNum,
  formatSvgViewportTransform,
  getOwnRecordValue,
  renderSourceDataAttrs,
  truncateSvgText,
} from '../utils/xml.js';
import { normalizeDiagramGraph } from './layout.js';

export interface RenderDiagramSvgOptions {
  viewport?: DiagramViewportTransform;
  viewportWidth?: number;
  viewportHeight?: number;
  highlightedNodeIds?: Iterable<string>;
  highlightedPortIds?: Iterable<string>;
  highlightedEdgeIds?: Iterable<string>;
  overlay?: DiagramCycleOverlay | null;
}

interface AnchorTable {
  portPoints: Map<string, DiagramPoint>;
  nodesById: Map<string, NormalizedDiagramNode>;
}

function buildAnchorTable(graph: NormalizedDiagramGraph): AnchorTable {
  const portPoints = new Map<string, DiagramPoint>();
  const nodesById = new Map<string, NormalizedDiagramNode>();
  for (const node of graph.nodes) {
    nodesById.set(node.id, node);
    for (const port of node.ports) {
      portPoints.set(port.id, { x: node.x + port.x, y: node.y + port.y });
    }
  }
  return { portPoints, nodesById };
}

function resolveEdgeEndpoints(
  edge: NormalizedDiagramEdge,
  anchors: AnchorTable,
): { src: DiagramPoint; dst: DiagramPoint } {
  const firstSection = edge.sections?.[0];
  if (firstSection) {
    const lastSection = edge.sections![edge.sections!.length - 1]!;
    return {
      src: firstSection.startPoint,
      dst: lastSection.endPoint,
    };
  }

  const srcPortPt = anchors.portPoints.get(edge.sourcePort || edge.source);
  const dstPortPt = anchors.portPoints.get(edge.targetPort || edge.target);
  const sn = anchors.nodesById.get(edge.sourceNode);
  const tn = anchors.nodesById.get(edge.targetNode);

  if (edge.sourceNode === edge.targetNode && sn && !srcPortPt && !dstPortPt) {
    const midX = sn.x + sn.width * 0.5;
    const dx = Math.min(18, sn.width * 0.25);
    const edgeY = sn.y < 48 ? sn.y + sn.height : sn.y;
    return {
      src: { x: midX - dx, y: edgeY },
      dst: { x: midX + dx, y: edgeY },
    };
  }

  let src: DiagramPoint = { x: 40, y: 60 };
  let dst: DiagramPoint = { x: 160, y: 60 };

  if (srcPortPt) {
    src = srcPortPt;
  } else if (sn) {
    const back = Boolean(tn && tn.x < sn.x);
    src = { x: back ? sn.x : sn.x + sn.width, y: sn.y + sn.height * 0.5 };
  }

  if (dstPortPt) {
    dst = dstPortPt;
  } else if (tn) {
    const back = Boolean(sn && tn.x < sn.x);
    dst = { x: back ? tn.x + tn.width : tn.x, y: tn.y + tn.height * 0.5 };
  }

  return { src, dst };
}

function renderSvgDefs(): string {
  return [
    '  <defs>',
    '    <style><![CDATA[',
    '      .nsx-bg { fill: #ffffff; }',
    '      .nsx-title { font-family: monospace, sans-serif; font-size: 14px; font-weight: bold; fill: #0f172a; }',
    '      .nsx-legend-text { font-family: monospace, sans-serif; font-size: 11px; fill: #334155; }',
    '      .nsx-node { cursor: pointer; }',
    '      .nsx-node-shape { stroke-width: 1.6; }',
    '      .nsx-node-instance .nsx-node-shape { fill: #f8fafc; stroke: #1e293b; }',
    '      .nsx-node-boundary .nsx-node-shape { fill: #eff6ff; stroke: #2563eb; }',
    '      .nsx-node-control .nsx-node-shape { fill: #fdf4ff; stroke: #9333ea; stroke-dasharray: 5,3; }',
    '      .nsx-node-state .nsx-node-shape { fill: #f0fdf4; stroke: #15803d; }',
    '      .nsx-node-flow .nsx-node-shape { fill: #fffbeb; stroke: #b45309; }',
    '      .nsx-node.nsx-highlighted .nsx-node-shape { stroke: #f59e0b; stroke-width: 3; }',
    '      .nsx-node.nsx-live-active-node .nsx-node-shape { stroke: #10b981; stroke-width: 3; fill: #ecfdf5; }',
    '      .nsx-live-glow-ring { fill: none; stroke: #34d399; stroke-width: 4; stroke-opacity: 0.45; }',
    '      .nsx-port { cursor: pointer; }',
    '      .nsx-port-data { fill: #1e293b; stroke: #ffffff; stroke-width: 1; }',
    '      .nsx-port-control { fill: #9333ea; stroke: #ffffff; stroke-width: 1; }',
    '      .nsx-port.nsx-highlighted .nsx-port-data, .nsx-port.nsx-highlighted .nsx-port-control { fill: #f59e0b; stroke: #0f172a; stroke-width: 1.5; }',
    '      .nsx-edge-group { cursor: pointer; }',
    '      .nsx-edge-data { fill: none; stroke: #1e293b; stroke-width: 1.8; }',
    '      .nsx-edge-control { fill: none; stroke: #9333ea; stroke-width: 1.8; stroke-dasharray: 6,4; }',
    '      .nsx-edge-transition { fill: none; stroke: #15803d; stroke-width: 1.8; }',
    '      .nsx-edge-flow { fill: none; stroke: #b45309; stroke-width: 1.8; }',
    '      .nsx-edge-group.nsx-highlighted path { stroke: #f59e0b; stroke-width: 3; }',
    '      .nsx-edge-group.nsx-live-active-edge path { stroke: #10b981; stroke-width: 2.8; }',
    '      .nsx-label { font-family: monospace, sans-serif; font-size: 12px; fill: #0f172a; }',
    '      .nsx-subchip { font-family: monospace, sans-serif; font-size: 9px; fill: #475569; }',
    '      .nsx-port-label { font-family: monospace, sans-serif; font-size: 10px; fill: #334155; }',
    '      .nsx-edge-label { font-family: monospace, sans-serif; font-size: 11px; fill: #1e293b; }',
    '      .nsx-live-pill-normal { fill: #0f172a; stroke: #38bdf8; stroke-width: 1; }',
    '      .nsx-live-pill-x { fill: #fef2f2; stroke: #dc2626; stroke-width: 1.4; }',
    '      .nsx-live-pill-z { fill: #fffbeb; stroke: #d97706; stroke-width: 1.4; }',
    '      .nsx-live-pill-active { fill: #ecfdf5; stroke: #059669; stroke-width: 1.4; }',
    '      .nsx-live-text-normal { font-family: monospace, sans-serif; font-size: 9.5px; font-weight: bold; fill: #f8fafc; }',
    '      .nsx-live-text-x { font-family: monospace, sans-serif; font-size: 9.5px; font-weight: bold; fill: #b91c1c; }',
    '      .nsx-live-text-z { font-family: monospace, sans-serif; font-size: 9.5px; font-weight: bold; fill: #b45309; }',
    '      .nsx-live-text-active { font-family: monospace, sans-serif; font-size: 9.5px; font-weight: bold; fill: #047857; }',
    '    ]]></style>',
    '    <marker id="nsx-arrow-data" viewBox="0 0 10 10" refX="9" refY="5" markerWidth="7" markerHeight="7" orient="auto-start-reverse">',
    '      <path d="M 0 1 L 10 5 L 0 9 z" fill="#1e293b"/>',
    '    </marker>',
    '    <marker id="nsx-arrow-control" viewBox="0 0 10 10" refX="9" refY="5" markerWidth="7" markerHeight="7" orient="auto-start-reverse">',
    '      <polygon points="0,5 5,1 10,5 5,9" fill="#9333ea"/>',
    '    </marker>',
    '    <marker id="nsx-arrow-transition" viewBox="0 0 10 10" refX="9" refY="5" markerWidth="7" markerHeight="7" orient="auto-start-reverse">',
    '      <path d="M 0 1 L 10 5 L 0 9 z" fill="#15803d"/>',
    '    </marker>',
    '    <marker id="nsx-arrow-flow" viewBox="0 0 10 10" refX="9" refY="5" markerWidth="7" markerHeight="7" orient="auto-start-reverse">',
    '      <path d="M 0 1 L 10 5 L 0 9 z" fill="#b45309"/>',
    '    </marker>',
    '  </defs>',
  ].join('\n');
}

function renderHeaderAndLegend(
  graph: NormalizedDiagramGraph,
  overlay?: DiagramCycleOverlay | null,
): string {
  const cycleSuffix = overlay ? ` [Cycle ${overlay.cycle}]` : '';
  const lines: string[] = [
    '    <g class="nsx-header">',
    `      <text x="20" y="24" class="nsx-title">${escapeXml(graph.moduleName)} (${escapeXml(graph.kind)})${escapeXml(cycleSuffix)}</text>`,
  ];
  if (graph.kind === 'block') {
    const lx = Math.max(220, graph.width - 284);
    lines.push(
      '      <g class="nsx-legend">',
      `        <line x1="${fmtSvgNum(lx)}" y1="19" x2="${fmtSvgNum(lx + 26)}" y2="19" class="nsx-edge-data" marker-end="url(#nsx-arrow-data)"/>`,
      `        <text x="${fmtSvgNum(lx + 32)}" y="23" class="nsx-legend-text">data</text>`,
      `        <line x1="${fmtSvgNum(lx + 82)}" y1="19" x2="${fmtSvgNum(lx + 108)}" y2="19" class="nsx-edge-control" stroke-dasharray="6,4" marker-end="url(#nsx-arrow-control)"/>`,
      `        <text x="${fmtSvgNum(lx + 114)}" y="23" class="nsx-legend-text">control (func_in/out)</text>`,
      '      </g>',
    );
  }
  lines.push('    </g>');
  return lines.join('\n');
}

function renderValueBadge(
  cx: number,
  cy: number,
  text: string,
  health: LiveValueHealth,
  extraAttrs = '',
): string {
  const safeHealth: LiveValueHealth =
    health === 'x' || health === 'z' || health === 'active' ? health : 'normal';
  const display = truncateSvgText(String(text ?? ''), 16);
  const pillW = Math.max(24, display.length * 6.2 + 10);
  const pillH = 15;
  const rx = cx - pillW * 0.5;
  const ry = cy - pillH * 0.5;
  return [
    `      <g class="nsx-live-value-badge nsx-live-value-${safeHealth}" data-value-state="${safeHealth}"${extraAttrs}>`,
    `        <rect class="nsx-live-pill-${safeHealth}" x="${fmtSvgNum(rx)}" y="${fmtSvgNum(ry)}" width="${fmtSvgNum(pillW)}" height="${pillH}" rx="4" ry="4"/>`,
    `        <text x="${fmtSvgNum(cx)}" y="${fmtSvgNum(cy + 3.4)}" text-anchor="middle" class="nsx-live-text-${safeHealth}">${escapeXml(display)}</text>`,
    '      </g>',
  ].join('\n');
}

function edgeCssAndMarker(edge: NormalizedDiagramEdge): { cssClass: string; markerUrl: string } {
  switch (edge.edgeKind) {
    case 'control':
      return { cssClass: 'nsx-edge-control', markerUrl: 'url(#nsx-arrow-control)' };
    case 'transition':
      return { cssClass: 'nsx-edge-transition', markerUrl: 'url(#nsx-arrow-transition)' };
    case 'flow':
      return { cssClass: 'nsx-edge-flow', markerUrl: 'url(#nsx-arrow-flow)' };
    default:
      return { cssClass: 'nsx-edge-data', markerUrl: 'url(#nsx-arrow-data)' };
  }
}

function renderSingleEdge(
  edge: NormalizedDiagramEdge,
  anchors: AnchorTable,
  isHighlighted: boolean,
  overlay?: DiagramCycleOverlay | null,
): string {
  const { src, dst } = resolveEdgeEndpoints(edge, anchors);
  const { cssClass, markerUrl } = edgeCssAndMarker(edge);
  const liveEdge = getOwnRecordValue(overlay?.edgeValues, edge.id);
  const groupClasses = [
    'nsx-edge-group',
    isHighlighted ? 'nsx-highlighted' : '',
    liveEdge?.isActiveControl ? 'nsx-live-active-edge' : '',
  ]
    .filter(Boolean)
    .join(' ');

  let pathD = `M ${fmtSvgNum(src.x)} ${fmtSvgNum(src.y)}`;
  let labelX = (src.x + dst.x) * 0.5;
  let labelY = (src.y + dst.y) * 0.5 - 6;

  if (edge.sections && edge.sections.length > 0) {
    const pts: DiagramPoint[] = [];
    for (const sec of edge.sections) {
      for (const bp of sec.bendPoints ?? []) {
        pts.push(bp);
      }
      pts.push(sec.endPoint);
    }
    for (const pt of pts) {
      pathD += ` L ${fmtSvgNum(pt.x)} ${fmtSvgNum(pt.y)}`;
    }
  } else if (edge.sourceNode === edge.targetNode) {
    const selfNode = anchors.nodesById.get(edge.sourceNode);
    const topBaseY = selfNode ? selfNode.y : Math.min(src.y, dst.y);
    const routeBelow = topBaseY < 48;
    const bottomBaseY = selfNode ? selfNode.y + selfNode.height : Math.max(src.y, dst.y);
    const ctrlY = routeBelow ? bottomBaseY + 38 : topBaseY - 38;
    const spread = dst.x - src.x < 8 ? 28 : 18;
    const c1x = Math.max(4, src.x <= dst.x ? src.x - spread : src.x + 28);
    const c2x = Math.max(4, src.x <= dst.x ? dst.x + spread : dst.x - 28);
    pathD += ` C ${fmtSvgNum(c1x)} ${fmtSvgNum(ctrlY)}, ${fmtSvgNum(c2x)} ${fmtSvgNum(ctrlY)}, ${fmtSvgNum(dst.x)} ${fmtSvgNum(dst.y)}`;
    if (selfNode) {
      labelX = selfNode.x + selfNode.width * 0.5;
    }
    const minLabelX = edge.label ? edge.label.length * 3.6 + 8 : 8;
    labelX = Math.max(minLabelX, labelX);
    labelY = routeBelow ? bottomBaseY + 46 : topBaseY - 34;
  } else if (dst.x < src.x) {
    const arcY = Math.min(src.y, dst.y) - 36;
    pathD += ` C ${fmtSvgNum(src.x - 24)} ${fmtSvgNum(arcY)}, ${fmtSvgNum(dst.x + 24)} ${fmtSvgNum(arcY)}, ${fmtSvgNum(dst.x)} ${fmtSvgNum(dst.y)}`;
    labelY = arcY - 4;
  } else {
    const bend = Math.max(28, (dst.x - src.x) * 0.45);
    pathD += ` C ${fmtSvgNum(src.x + bend)} ${fmtSvgNum(src.y)}, ${fmtSvgNum(dst.x - bend)} ${fmtSvgNum(dst.y)}, ${fmtSvgNum(dst.x)} ${fmtSvgNum(dst.y)}`;
  }

  const dashAttr = edge.style === 'dashed' ? ' stroke-dasharray="6,4"' : '';
  const lines: string[] = [
    `      <g id="${escapeXml(edge.id)}" class="${groupClasses}" data-edge-id="${escapeXml(edge.id)}" data-edge-kind="${escapeXml(edge.edgeKind)}" data-style="${escapeXml(edge.style)}"${renderSourceDataAttrs(edge.loc)}>`,
    `        <path class="${cssClass}"${dashAttr} marker-end="${markerUrl}" d="${pathD}"/>`,
  ];

  if (edge.label) {
    lines.push(
      `        <text x="${fmtSvgNum(labelX)}" y="${fmtSvgNum(labelY)}" text-anchor="middle" class="nsx-edge-label">${escapeXml(edge.label)}</text>`,
    );
  }
  if (liveEdge) {
    const badgeY = edge.label ? labelY + 14 : labelY + 4;
    lines.push(
      renderValueBadge(
        labelX,
        badgeY,
        liveEdge.formattedValue,
        liveEdge.health,
        ` data-edge-overlay="${escapeXml(edge.id)}"`,
      ),
    );
  }
  lines.push('      </g>');
  return lines.join('\n');
}

function nodeCategoryClass(node: NormalizedDiagramNode): string {
  if (node.kind === 'instance') {
    return 'nsx-node nsx-node-instance';
  }
  if (
    node.kind === 'boundary_control_in' ||
    node.kind === 'boundary_control_out' ||
    node.kind === 'control_logic'
  ) {
    return 'nsx-node nsx-node-control';
  }
  if (node.kind.startsWith('boundary_')) {
    return 'nsx-node nsx-node-boundary';
  }
  if (node.kind.startsWith('fsm_')) {
    return 'nsx-node nsx-node-state';
  }
  return 'nsx-node nsx-node-flow';
}

function renderSinglePort(
  node: NormalizedDiagramNode,
  port: NormalizedDiagramPort,
  isHighlighted: boolean,
  overlay?: DiagramCycleOverlay | null,
): string {
  const px = node.x + port.x;
  const py = node.y + port.y;
  const livePort = getOwnRecordValue(overlay?.portValues, port.id);
  const portClass = ['nsx-port', isHighlighted ? 'nsx-highlighted' : ''].filter(Boolean).join(' ');
  const ctrlAttr = port.controlKind ? ` data-control-kind="${escapeXml(port.controlKind)}"` : '';
  const widthAttr = ` data-bit-width="${escapeXml(String(Math.trunc(port.bitWidth)))}"`;

  const lines: string[] = [
    `        <g id="${escapeXml(port.id)}" class="${portClass}" data-port-id="${escapeXml(port.id)}" data-node-id="${escapeXml(node.id)}" data-port-name="${escapeXml(port.name)}" data-port-kind="${escapeXml(port.portKind)}"${ctrlAttr}${widthAttr}${renderSourceDataAttrs(port.loc)}>`,
  ];

  if (port.portKind === 'control') {
    const pts = `${fmtSvgNum(px)},${fmtSvgNum(py - 4.5)} ${fmtSvgNum(px + 4.5)},${fmtSvgNum(py)} ${fmtSvgNum(px)},${fmtSvgNum(py + 4.5)} ${fmtSvgNum(px - 4.5)},${fmtSvgNum(py)}`;
    lines.push(`          <polygon class="nsx-port-control" points="${pts}"/>`);
  } else {
    lines.push(
      `          <circle class="nsx-port-data" cx="${fmtSvgNum(px)}" cy="${fmtSvgNum(py)}" r="3.5"/>`,
    );
  }

  if (node.kind === 'instance') {
    const isWest = port.side === 'WEST';
    lines.push(
      `          <text x="${fmtSvgNum(isWest ? px + 8 : px - 8)}" y="${fmtSvgNum(py + 3.5)}" text-anchor="${isWest ? 'start' : 'end'}" class="nsx-port-label">${escapeXml(port.label)}</text>`,
    );
  }

  if (livePort) {
    const badgeOffsetX = port.side === 'WEST' ? -28 : 28;
    const badgeOffsetY = node.kind === 'instance' ? -9 : -14;
    lines.push(
      renderValueBadge(
        px + badgeOffsetX,
        py + badgeOffsetY,
        livePort.formattedValue,
        livePort.health,
        ` data-port-overlay="${escapeXml(port.id)}"`,
      ),
    );
  }

  lines.push('        </g>');
  return lines.join('\n');
}

function renderSingleNode(
  node: NormalizedDiagramNode,
  isHighlighted: boolean,
  highlightedPortSet: Set<string>,
  overlay?: DiagramCycleOverlay | null,
): string {
  const liveNode = getOwnRecordValue(overlay?.activeNodes, node.id);
  const instName = node.properties['instance_name'] ?? '';
  const isArrayInstance = /\[\d+\]/.test(instName) || /\[\d+\]\s*:/.test(node.label);
  const classes = [
    nodeCategoryClass(node),
    isHighlighted ? 'nsx-highlighted' : '',
    liveNode ? 'nsx-live-active-node' : '',
  ]
    .filter(Boolean)
    .join(' ');
  const arrayAttr = isArrayInstance ? ' data-array-instance="true"' : '';

  const lines: string[] = [
    `      <g id="${escapeXml(node.id)}" class="${classes}" data-node-id="${escapeXml(node.id)}" data-node-kind="${escapeXml(node.kind)}"${arrayAttr}${renderSourceDataAttrs(node.loc)}>`,
  ];

  if (node.kind === 'fsm_initial') {
    lines.push(
      `        <circle cx="${fmtSvgNum(node.x + node.width * 0.5)}" cy="${fmtSvgNum(node.y + node.height * 0.5)}" r="10" fill="#15803d"/>`,
      '      </g>',
    );
    return lines.join('\n');
  }

  if (liveNode) {
    lines.push(
      `        <rect class="nsx-live-glow-ring" x="${fmtSvgNum(node.x - 3)}" y="${fmtSvgNum(node.y - 3)}" width="${fmtSvgNum(node.width + 6)}" height="${fmtSvgNum(node.height + 6)}" rx="10" ry="10"/>`,
    );
  }

  if (isArrayInstance) {
    lines.push(
      `        <rect class="nsx-node-shape" fill="#e2e8f0" stroke="#64748b" x="${fmtSvgNum(node.x + 4)}" y="${fmtSvgNum(node.y - 4)}" width="${fmtSvgNum(node.width)}" height="${fmtSvgNum(node.height)}" rx="8" ry="8"/>`,
    );
  }

  lines.push(
    `        <rect class="nsx-node-shape" x="${fmtSvgNum(node.x)}" y="${fmtSvgNum(node.y)}" width="${fmtSvgNum(node.width)}" height="${fmtSvgNum(node.height)}" rx="8" ry="8"/>`,
  );

  if (node.isInitial || node.kind === 'proc_finish') {
    lines.push(
      `        <rect class="nsx-node-shape" fill="none" x="${fmtSvgNum(node.x + 3)}" y="${fmtSvgNum(node.y + 3)}" width="${fmtSvgNum(Math.max(4, node.width - 6))}" height="${fmtSvgNum(Math.max(4, node.height - 6))}" rx="6" ry="6"/>`,
    );
  }

  const textY = node.kind === 'instance' ? node.y + 21 : node.y + node.height * 0.5 + 4;
  lines.push(
    `        <text x="${fmtSvgNum(node.x + node.width * 0.5)}" y="${fmtSvgNum(textY)}" text-anchor="middle" class="nsx-label">${escapeXml(node.label)}</text>`,
  );

  const delayCycles = node.properties['delay_cycles'];
  const waitsForProc = node.properties['waits_for_proc'];
  if (node.kind === 'seq_stage' && (delayCycles || waitsForProc)) {
    const subText = delayCycles ? `delay: ${delayCycles}c` : `waits: ${waitsForProc}`;
    lines.push(
      `        <text x="${fmtSvgNum(node.x + node.width * 0.5)}" y="${fmtSvgNum(node.y + node.height - 5)}" text-anchor="middle" class="nsx-subchip">${escapeXml(subText)}</text>`,
    );
  }

  if (node.kind === 'instance' && node.ports.length > 0) {
    lines.push(
      `        <line x1="${fmtSvgNum(node.x)}" y1="${fmtSvgNum(node.y + 30)}" x2="${fmtSvgNum(node.x + node.width)}" y2="${fmtSvgNum(node.y + 30)}" stroke="#cbd5e1" stroke-width="1"/>`,
    );
  }

  for (const port of node.ports) {
    lines.push(renderSinglePort(node, port, highlightedPortSet.has(port.id), overlay));
  }

  if (liveNode) {
    lines.push(
      renderValueBadge(
        node.x + node.width - 26,
        node.y - 8,
        liveNode.badgeText,
        'active',
        ` data-node-overlay="${escapeXml(node.id)}"`,
      ),
    );
  }

  lines.push('      </g>');
  return lines.join('\n');
}

export function renderDiagramSvg(
  input: NormalizedDiagramGraph | DiagramGraphJson | string,
  options: RenderDiagramSvgOptions = {},
): string {
  const graph = normalizeDiagramGraph(input);
  const anchors = buildAnchorTable(graph);
  const highlightedNodes = new Set(options.highlightedNodeIds ?? []);
  const highlightedPorts = new Set(options.highlightedPortIds ?? []);
  const highlightedEdges = new Set(options.highlightedEdgeIds ?? []);
  const vp = options.viewport;
  const vpTransform = vp
    ? formatSvgViewportTransform(vp.panX, vp.panY, vp.zoom)
    : 'translate(0 0) scale(1)';

  const svgWidth =
    typeof options.viewportWidth === 'number' &&
    Number.isFinite(options.viewportWidth) &&
    options.viewportWidth > 0
      ? options.viewportWidth
      : graph.width;
  const svgHeight =
    typeof options.viewportHeight === 'number' &&
    Number.isFinite(options.viewportHeight) &&
    options.viewportHeight > 0
      ? options.viewportHeight
      : graph.height;
  const wStr = fmtSvgNum(svgWidth);
  const hStr = fmtSvgNum(svgHeight);

  const out: string[] = [
    `<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 ${wStr} ${hStr}" width="${wStr}" height="${hStr}" data-diagram-kind="${escapeXml(graph.kind)}" data-module="${escapeXml(graph.moduleName)}"${renderSourceDataAttrs(graph.loc)}>`,
    renderSvgDefs(),
    `  <rect class="nsx-bg" x="0" y="0" width="${wStr}" height="${hStr}"/>`,
    `  <g class="nsx-viewport" transform="${vpTransform}">`,
    renderHeaderAndLegend(graph, options.overlay),
    '    <g class="nsx-edges">',
    ...graph.edges.map((e) =>
      renderSingleEdge(e, anchors, highlightedEdges.has(e.id), options.overlay),
    ),
    '    </g>',
    '    <g class="nsx-nodes">',
    ...graph.nodes.map((n) =>
      renderSingleNode(n, highlightedNodes.has(n.id), highlightedPorts, options.overlay),
    ),
    '    </g>',
    '  </g>',
    '</svg>',
  ];

  return `${out.join('\n')}\n`;
}
