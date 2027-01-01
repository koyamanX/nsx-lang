// SPDX-License-Identifier: Apache-2.0
import type {
  DiagramEdgeJson,
  DiagramEdgeSectionJson,
  DiagramGraphJson,
  DiagramNodeJson,
  DiagramPoint,
  SourceLocation,
} from '../types.js';
import {
  parseModuleActivityFromFiles,
  type ActivityBranchArm,
  type ActivityLaneAst,
  type ActivityLeafKind,
  type ActivitySourceFile,
  type ActivityStmtNode,
} from './activityParser.js';

interface BoxExit {
  nodeId: string;
  point: DiagramPoint;
  leadPoints?: DiagramPoint[];
  label?: string;
}

interface LayoutBox {
  width: number;
  height: number;
  entryX: number;
  exits: BoxExit[];
  nodes: DiagramNodeJson[];
  edges: DiagramEdgeJson[];
}

class IdGen {
  private seq = 0;

  next(prefix: string): string {
    this.seq += 1;
    return `${prefix}_${this.seq}`;
  }
}

function clipText(raw: string, maxChars: number): string {
  const clean = raw.trim();
  if (clean.length <= maxChars) return clean;
  return `${clean.slice(0, Math.max(4, maxChars - 1)).trimEnd()}…`;
}

function shiftSection(sec: DiagramEdgeSectionJson, dx: number, dy: number): DiagramEdgeSectionJson {
  return {
    ...(sec.id ? { id: sec.id } : {}),
    startPoint: { x: sec.startPoint.x + dx, y: sec.startPoint.y + dy },
    endPoint: { x: sec.endPoint.x + dx, y: sec.endPoint.y + dy },
    ...(sec.bendPoints
      ? { bendPoints: sec.bendPoints.map((p) => ({ x: p.x + dx, y: p.y + dy })) }
      : {}),
  };
}

function shiftPoint(p: DiagramPoint, dx: number, dy: number): DiagramPoint {
  return { x: p.x + dx, y: p.y + dy };
}

function translateBox(box: LayoutBox, dx: number, dy: number): LayoutBox {
  if (dx === 0 && dy === 0) return box;
  return {
    width: box.width,
    height: box.height,
    entryX: box.entryX + dx,
    exits: box.exits.map((ex) => ({
      ...ex,
      point: shiftPoint(ex.point, dx, dy),
      ...(ex.leadPoints ? { leadPoints: ex.leadPoints.map((p) => shiftPoint(p, dx, dy)) } : {}),
    })),
    nodes: box.nodes.map((n) => ({
      ...n,
      x: (n.x ?? 0) + dx,
      y: (n.y ?? 0) + dy,
    })),
    edges: box.edges.map((e) => ({
      ...e,
      ...(e.sections ? { sections: e.sections.map((s) => shiftSection(s, dx, dy)) } : {}),
    })),
  };
}

function makeOrthogonalEdge(
  ids: IdGen,
  sourceNode: string,
  targetNode: string,
  points: DiagramPoint[],
  loc: SourceLocation,
  opts: {
    label?: string;
    edgeKind?: 'data' | 'control' | 'transition' | 'flow';
    style?: 'solid' | 'dashed';
  } = {},
): DiagramEdgeJson {
  const start = points[0] ?? { x: 0, y: 0 };
  const end = points[points.length - 1] ?? start;
  const bends = points.slice(1, -1);
  const id = ids.next('act_e');
  return {
    id,
    source_node: sourceNode,
    target_node: targetNode,
    edge_kind: opts.edgeKind ?? 'flow',
    style: opts.style ?? 'solid',
    ...(opts.label ? { label: opts.label } : {}),
    sections: [
      {
        id: `${id}_s0`,
        startPoint: start,
        endPoint: end,
        ...(bends.length > 0 ? { bendPoints: bends } : {}),
      },
    ],
    loc,
  };
}

function firstTopNodeId(box: LayoutBox): string {
  return box.nodes[0]?.id ?? '';
}

function leafNodeKind(kind: ActivityLeafKind): string {
  if (kind === 'reg') return 'activity_reg';
  if (kind === 'comb') return 'activity_comb';
  return 'activity_call';
}

function leafBadgeTag(kind: ActivityLeafKind, firstText: string): string {
  if (kind === 'reg') return 'reg :=';
  if (kind === 'comb') return 'comb =';
  if (/^goto\b/.test(firstText)) return 'goto';
  if (/^finish\b|^_finish\b/.test(firstText)) return 'finish';
  return 'call';
}

function layoutBasicBlock(
  stmt: Extract<ActivityStmtNode, { type: 'basic_block' }>,
  ids: IdGen,
): LayoutBox {
  const lines = stmt.items.map((it) => clipText(it.text, 38));
  const maxChars = lines.reduce((m, ln) => Math.max(m, ln.length), 8);
  const width = Math.max(158, Math.min(296, Math.ceil(maxChars * 6.9 + 34)));
  const height = 22 + lines.length * 16;
  const id = ids.next('act_op');
  const tag = leafBadgeTag(stmt.leafKind, stmt.items[0]?.text ?? '');

  const node: DiagramNodeJson = {
    id,
    label: lines.join('\n'),
    kind: leafNodeKind(stmt.leafKind),
    x: 0,
    y: 0,
    width,
    height,
    properties: {
      activity_tag: tag,
      symbols: stmt.symbols.join(','),
    },
    loc: stmt.loc,
  };

  return {
    width,
    height,
    entryX: width * 0.5,
    exits: [{ nodeId: id, point: { x: width * 0.5, y: height } }],
    nodes: [node],
    edges: [],
  };
}

function createDecisionDiamondNode(
  arm: ActivityBranchArm,
  ids: IdGen,
  cascadeMeta?: { cascadeId: string; armIndex: number },
): { node: DiagramNodeJson; width: number; height: number } {
  const cleanGuard = clipText(arm.guard, 28);
  const label = `${cleanGuard} ?`;
  const width = Math.max(138, Math.min(256, Math.ceil(label.length * 7.1 + 52)));
  const height = 52;
  const id = ids.next('act_dec');
  return {
    width,
    height,
    node: {
      id,
      label,
      kind: 'activity_decision',
      x: 0,
      y: 0,
      width,
      height,
      properties: {
        guard_expr: arm.guard,
        symbols: arm.symbols.join(','),
        ...(cascadeMeta
          ? {
              cascade_id: cascadeMeta.cascadeId,
              arm_index: String(cascadeMeta.armIndex),
            }
          : {}),
      },
      loc: arm.loc,
    },
  };
}

function layoutEmptyPlaceholder(loc: SourceLocation, ids: IdGen, text = '(no-op)'): LayoutBox {
  const id = ids.next('act_nop');
  const width = 124;
  const height = 32;
  return {
    width,
    height,
    entryX: width * 0.5,
    exits: [{ nodeId: id, point: { x: width * 0.5, y: height } }],
    nodes: [
      {
        id,
        label: text,
        kind: 'activity_comb',
        x: 0,
        y: 0,
        width,
        height,
        properties: { activity_tag: 'noop' },
        loc,
      },
    ],
    edges: [],
  };
}

function layoutSingleGuardIf(
  arm: ActivityBranchArm,
  ids: IdGen,
): LayoutBox {
  const diamond = createDecisionDiamondNode(arm, ids, {
    cascadeId: ids.next('act_casc'),
    armIndex: 0,
  });
  const bodyBox =
    arm.body.length > 0
      ? layoutStmtSequence(arm.body, ids)
      : layoutEmptyPlaceholder(arm.loc, ids);
  const vGap = 24;
  const spineX = Math.max(diamond.width * 0.5, bodyBox.entryX);
  const dxDiamond = spineX - diamond.width * 0.5;
  const dxBody = spineX - bodyBox.entryX;

  const placedDiamond: DiagramNodeJson = { ...diamond.node, x: dxDiamond, y: 0 };
  const placedBody = translateBox(bodyBox, dxBody, diamond.height + vGap);
  const width = Math.max(dxDiamond + diamond.width, dxBody + bodyBox.width);
  const height = diamond.height + vGap + bodyBox.height;

  const yesEdge = makeOrthogonalEdge(
    ids,
    placedDiamond.id,
    firstTopNodeId(placedBody),
    [
      { x: spineX, y: diamond.height },
      { x: spineX, y: diamond.height + vGap },
    ],
    arm.loc,
    { label: 'Yes', edgeKind: 'transition' },
  );

  const bypassX = width + 16;
  const noBypassExit: BoxExit = {
    nodeId: placedDiamond.id,
    leadPoints: [
      { x: dxDiamond + diamond.width, y: diamond.height * 0.5 },
      { x: bypassX, y: diamond.height * 0.5 },
    ],
    point: { x: bypassX, y: height },
    label: 'No',
  };

  return {
    width,
    height,
    entryX: spineX,
    exits: [...placedBody.exits, noBypassExit],
    nodes: [placedDiamond, ...placedBody.nodes],
    edges: [yesEdge, ...placedBody.edges],
  };
}

function layoutBinaryIfElse(
  arm: ActivityBranchArm,
  elseBody: ActivityStmtNode[],
  ids: IdGen,
): LayoutBox {
  const diamond = createDecisionDiamondNode(arm, ids, {
    cascadeId: ids.next('act_casc'),
    armIndex: 0,
  });
  const rawLeft =
    arm.body.length > 0 ? layoutStmtSequence(arm.body, ids) : layoutEmptyPlaceholder(arm.loc, ids);
  const rawRight = layoutStmtSequence(elseBody, ids);

  const minBranchSpan = diamond.width + 36;
  const naturalGap = 28;
  const currentSpan = rawLeft.width - rawLeft.entryX + naturalGap + rawRight.entryX;
  const hGap = currentSpan < minBranchSpan ? naturalGap + (minBranchSpan - currentSpan) : naturalGap;

  const childTopY = diamond.height + 24;
  const leftEntryX = rawLeft.entryX;
  const rightOffsetX = rawLeft.width + hGap;
  const rightEntryX = rightOffsetX + rawRight.entryX;
  const midX = (leftEntryX + rightEntryX) * 0.5;

  const shiftRight = midX - diamond.width * 0.5 < 0 ? diamond.width * 0.5 - midX : 0;
  const diamondX = midX - diamond.width * 0.5 + shiftRight;
  const placedDiamond: DiagramNodeJson = { ...diamond.node, x: diamondX, y: 0 };
  const placedLeft = translateBox(rawLeft, shiftRight, childTopY);
  const placedRight = translateBox(rawRight, rightOffsetX + shiftRight, childTopY);

  const midDiamondY = diamond.height * 0.5;
  const lx = leftEntryX + shiftRight;
  const rx = rightEntryX + shiftRight;

  const yesEdge = makeOrthogonalEdge(
    ids,
    placedDiamond.id,
    firstTopNodeId(placedLeft),
    [
      { x: diamondX, y: midDiamondY },
      { x: lx, y: midDiamondY },
      { x: lx, y: childTopY },
    ],
    arm.loc,
    { label: 'Yes', edgeKind: 'transition' },
  );

  const noEdge = makeOrthogonalEdge(
    ids,
    placedDiamond.id,
    firstTopNodeId(placedRight),
    [
      { x: diamondX + diamond.width, y: midDiamondY },
      { x: rx, y: midDiamondY },
      { x: rx, y: childTopY },
    ],
    elseBody[0]?.loc ?? arm.loc,
    { label: 'No', edgeKind: 'flow' },
  );

  const width = Math.max(
    diamondX + diamond.width,
    shiftRight + rawLeft.width + hGap + rawRight.width,
  );
  const height = childTopY + Math.max(rawLeft.height, rawRight.height);

  return {
    width,
    height,
    entryX: diamondX + diamond.width * 0.5,
    exits: [...placedLeft.exits, ...placedRight.exits],
    nodes: [placedDiamond, ...placedLeft.nodes, ...placedRight.nodes],
    edges: [yesEdge, noEdge, ...placedLeft.edges, ...placedRight.edges],
  };
}

function layoutPriorityCascade(
  arms: ActivityBranchArm[],
  elseBody: ActivityStmtNode[],
  loc: SourceLocation,
  ids: IdGen,
): LayoutBox {
  if (arms.length === 0) {
    return elseBody.length > 0
      ? layoutStmtSequence(elseBody, ids)
      : layoutEmptyPlaceholder(loc, ids);
  }

  const cascadeId = ids.next('act_casc');
  const diamonds = arms.map((a, idx) =>
    createDecisionDiamondNode(a, ids, { cascadeId, armIndex: idx }),
  );
  const armBoxes = arms.map((a) =>
    a.body.length > 0 ? layoutStmtSequence(a.body, ids) : layoutEmptyPlaceholder(a.loc, ids),
  );
  const elseBox = elseBody.length > 0 ? layoutStmtSequence(elseBody, ids) : null;

  const maxDiamondW = diamonds.reduce((m, d) => Math.max(m, d.width), 140);
  const spineX = Math.max(maxDiamondW * 0.5, elseBox ? elseBox.entryX : 0);
  const armLeftX = spineX + maxDiamondW * 0.5 + 44;
  const rowGap = 24;

  const allNodes: DiagramNodeJson[] = [];
  const allEdges: DiagramEdgeJson[] = [];
  const exits: BoxExit[] = [];
  const placedDiamondIds: string[] = [];
  const diamondBottomYs: number[] = [];
  const diamondTopYs: number[] = [];

  let curY = 0;
  let maxRight = spineX + maxDiamondW * 0.5;

  for (let i = 0; i < arms.length; i += 1) {
    const d = diamonds[i]!;
    const ab = armBoxes[i]!;
    const arm = arms[i]!;
    const dx = spineX - d.width * 0.5;
    const placedD: DiagramNodeJson = { ...d.node, x: dx, y: curY };
    allNodes.push(placedD);
    placedDiamondIds.push(placedD.id);
    diamondTopYs.push(curY);
    diamondBottomYs.push(curY + d.height);

    const singleNodeArm = ab.nodes.length === 1;
    const armY = singleNodeArm ? curY + Math.max(0, (d.height - ab.height) * 0.5) : curY + 8;
    const placedArm = translateBox(ab, armLeftX, armY);
    allNodes.push(...placedArm.nodes);
    allEdges.push(...placedArm.edges);
    exits.push(...placedArm.exits);
    maxRight = Math.max(maxRight, armLeftX + ab.width);

    const dMidY = curY + d.height * 0.5;
    const yesPoints = singleNodeArm
      ? [
          { x: dx + d.width, y: dMidY },
          { x: armLeftX, y: dMidY },
        ]
      : [
          { x: dx + d.width, y: dMidY },
          { x: placedArm.entryX, y: dMidY },
          { x: placedArm.entryX, y: armY },
        ];
    allEdges.push(
      makeOrthogonalEdge(ids, placedD.id, firstTopNodeId(placedArm), yesPoints, arm.loc, {
        label: 'Yes',
        edgeKind: 'transition',
      }),
    );

    if (i > 0) {
      allEdges.push(
        makeOrthogonalEdge(
          ids,
          placedDiamondIds[i - 1]!,
          placedD.id,
          [
            { x: spineX, y: diamondBottomYs[i - 1]! },
            { x: spineX, y: diamondTopYs[i]! },
          ],
          arm.loc,
          { label: 'No', edgeKind: 'flow' },
        ),
      );
    }

    const rowH = Math.max(d.height, armY - curY + ab.height);
    curY += rowH + rowGap;
  }

  if (elseBox) {
    const placedElse = translateBox(elseBox, spineX - elseBox.entryX, curY);
    allNodes.push(...placedElse.nodes);
    allEdges.push(...placedElse.edges);
    exits.push(...placedElse.exits);
    maxRight = Math.max(maxRight, spineX - elseBox.entryX + elseBox.width);
    const lastIdx = placedDiamondIds.length - 1;
    allEdges.push(
      makeOrthogonalEdge(
        ids,
        placedDiamondIds[lastIdx]!,
        firstTopNodeId(placedElse),
        [
          { x: spineX, y: diamondBottomYs[lastIdx]! },
          { x: spineX, y: curY },
        ],
        elseBody[0]?.loc ?? loc,
        { label: 'No', edgeKind: 'flow' },
      ),
    );
    curY += elseBox.height;
  } else {
    const lastIdx = placedDiamondIds.length - 1;
    const lastBottom = diamondBottomYs[lastIdx] ?? curY;
    exits.push({
      nodeId: placedDiamondIds[lastIdx]!,
      point: { x: spineX, y: lastBottom },
      label: 'No',
    });
    curY -= rowGap;
  }

  return {
    width: Math.ceil(maxRight),
    height: Math.max(48, curY),
    entryX: spineX,
    exits,
    nodes: allNodes,
    edges: allEdges,
  };
}

function layoutAnyParallel(
  stmt: Extract<ActivityStmtNode, { type: 'any_parallel' }>,
  ids: IdGen,
): LayoutBox {
  const cols: LayoutBox[] = stmt.arms.map((arm) => layoutSingleGuardIf(arm, ids));
  if (stmt.elseBody.length > 0) {
    cols.push(layoutStmtSequence(stmt.elseBody, ids));
  }
  if (cols.length === 0) {
    return layoutEmptyPlaceholder(stmt.loc, ids, 'any {}');
  }

  const colGap = 24;
  const barH = 10;
  const topGap = 22;
  const placedCols: LayoutBox[] = [];
  const colCenters: number[] = [];
  let curX = 0;
  let maxColH = 0;

  for (const col of cols) {
    const placed = translateBox(col, curX, barH + topGap);
    placedCols.push(placed);
    colCenters.push(placed.entryX);
    curX += col.width + colGap;
    maxColH = Math.max(maxColH, col.height);
  }

  const totalW = curX - colGap;
  const firstCx = colCenters[0] ?? totalW * 0.5;
  const lastCx = colCenters[colCenters.length - 1] ?? totalW * 0.5;
  const barX = Math.max(0, firstCx - 24);
  const barW = Math.min(totalW - barX, Math.max(88, lastCx - firstCx + 48));
  const forkId = ids.next('act_any_fork');

  const forkNode: DiagramNodeJson = {
    id: forkId,
    label: 'any (parallel)',
    kind: 'activity_fork',
    x: barX,
    y: 0,
    width: barW,
    height: barH,
    properties: { fork_kind: 'any' },
    loc: stmt.loc,
  };

  const forkEdges = placedCols.map((col, idx) =>
    makeOrthogonalEdge(
      ids,
      forkId,
      firstTopNodeId(col),
      [
        { x: colCenters[idx]!, y: barH },
        { x: colCenters[idx]!, y: barH + topGap },
      ],
      stmt.arms[idx]?.loc ?? stmt.loc,
      {
        ...(idx === stmt.arms.length && stmt.elseBody.length > 0 ? { label: 'else' } : {}),
        edgeKind: 'flow',
      },
    ),
  );

  return {
    width: totalW,
    height: barH + topGap + maxColH,
    entryX: barX + barW * 0.5,
    exits: placedCols.flatMap((c) => c.exits),
    nodes: [forkNode, ...placedCols.flatMap((c) => c.nodes)],
    edges: [...forkEdges, ...placedCols.flatMap((c) => c.edges)],
  };
}

function layoutSeqChain(
  stmt: Extract<ActivityStmtNode, { type: 'seq_chain' }>,
  ids: IdGen,
): LayoutBox {
  if (stmt.stages.length === 0) {
    return layoutEmptyPlaceholder(stmt.loc, ids, 'seq {}');
  }
  const stageBoxes = stmt.stages.map((stg) => {
    const inner = layoutStmtSequence(stg.body, ids);
    const firstNode = inner.nodes[0];
    if (firstNode && firstNode.properties) {
      firstNode.properties['seq_step'] = stg.label;
      if (firstNode.properties['activity_tag']) {
        firstNode.properties['activity_tag'] = `${stg.label} · ${firstNode.properties['activity_tag']}`;
      }
    }
    return inner;
  });
  return stackBoxesVertically(stageBoxes, stmt.loc, ids, 'next clk');
}

function layoutStmtNode(stmt: ActivityStmtNode, ids: IdGen): LayoutBox {
  if (stmt.type === 'basic_block') {
    return layoutBasicBlock(stmt, ids);
  }
  if (stmt.type === 'any_parallel') {
    return layoutAnyParallel(stmt, ids);
  }
  if (stmt.type === 'seq_chain') {
    return layoutSeqChain(stmt, ids);
  }
  if (stmt.mode === 'if' && stmt.arms.length === 1 && stmt.elseBody.length === 0) {
    return layoutSingleGuardIf(stmt.arms[0]!, ids);
  }
  if (stmt.mode === 'if' && stmt.arms.length === 1 && stmt.elseBody.length > 0) {
    return layoutBinaryIfElse(stmt.arms[0]!, stmt.elseBody, ids);
  }
  return layoutPriorityCascade(stmt.arms, stmt.elseBody, stmt.loc, ids);
}

function buildExitMergePoints(
  ex: BoxExit,
  spineX: number,
  mergeY: number,
  targetY: number,
): DiagramPoint[] {
  const pts: DiagramPoint[] = [...(ex.leadPoints ?? []), ex.point];
  if (Math.abs(ex.point.x - spineX) < 0.5) {
    pts.push({ x: spineX, y: targetY });
    return pts;
  }
  const elbowY = Math.max(ex.point.y, mergeY);
  pts.push(
    { x: ex.point.x, y: elbowY },
    { x: spineX, y: elbowY },
    { x: spineX, y: targetY },
  );
  return pts;
}

function stackBoxesVertically(
  boxes: LayoutBox[],
  fallbackLoc: SourceLocation,
  ids: IdGen,
  stepLabel?: string,
): LayoutBox {
  if (boxes.length === 0) {
    return layoutEmptyPlaceholder(fallbackLoc, ids);
  }
  if (boxes.length === 1) {
    return boxes[0]!;
  }

  const spineX = boxes.reduce((m, b) => Math.max(m, b.entryX), 0);
  const vGap = stepLabel ? 28 : 24;
  const nodes: DiagramNodeJson[] = [];
  const edges: DiagramEdgeJson[] = [];
  const placedBoxes: LayoutBox[] = [];
  let curY = 0;
  let maxW = 0;

  for (let i = 0; i < boxes.length; i += 1) {
    const b = boxes[i]!;
    const dx = spineX - b.entryX;
    const placed = translateBox(b, dx, curY);
    placedBoxes.push(placed);
    nodes.push(...placed.nodes);
    edges.push(...placed.edges);
    maxW = Math.max(maxW, dx + b.width);

    if (i > 0) {
      const prev = placedBoxes[i - 1]!;
      const nextId = firstTopNodeId(placed);
      const mergeY = curY - Math.round(vGap * 0.5);
      const targetLoc = placed.nodes[0]?.loc ?? fallbackLoc;
      for (const ex of prev.exits) {
        const pts = buildExitMergePoints(ex, spineX, mergeY, curY);
        for (const p of pts) {
          maxW = Math.max(maxW, p.x + 8);
        }
        const edgeLabel = stepLabel ?? ex.label;
        edges.push(
          makeOrthogonalEdge(ids, ex.nodeId, nextId, pts, targetLoc, {
            ...(edgeLabel ? { label: edgeLabel } : {}),
            ...(stepLabel ? { style: 'dashed' } : {}),
            edgeKind: 'flow',
          }),
        );
      }
    }

    curY += b.height + vGap;
  }

  const lastPlaced = placedBoxes[placedBoxes.length - 1]!;
  return {
    width: maxW,
    height: curY - vGap,
    entryX: spineX,
    exits: lastPlaced.exits,
    nodes,
    edges,
  };
}

function layoutStmtSequence(stmts: ActivityStmtNode[], ids: IdGen): LayoutBox {
  const boxes = stmts.map((s) => layoutStmtNode(s, ids));
  const loc = stmts[0]?.loc ?? { file: '<module>', line: 1, column: 1 };
  return stackBoxesVertically(boxes, loc, ids);
}

function layoutSwimlane(lane: ActivityLaneAst, ids: IdGen): LayoutBox {
  const titleText = clipText(lane.title, 30);
  const headW = Math.max(150, Math.min(256, Math.ceil(titleText.length * 7.3 + 34)));
  const headH = 32;
  const headId = ids.next('act_trig');

  const props: Record<string, string> = {
    lane_id: lane.id,
    lane_kind: lane.laneKind,
    ...(lane.symbols.length > 0 ? { symbols: lane.symbols.join(',') } : {}),
  };
  if (lane.laneKind === 'func' && lane.triggerName) {
    props['control_name'] = lane.triggerName;
    props['port_name'] = lane.triggerName;
  } else if (lane.laneKind === 'state' && lane.triggerName) {
    props['state_name'] = lane.triggerName;
  } else if (lane.laneKind === 'proc' && lane.triggerName) {
    props['proc_name'] = lane.triggerName;
  }

  const headBox: LayoutBox = {
    width: headW,
    height: headH,
    entryX: headW * 0.5,
    exits: [{ nodeId: headId, point: { x: headW * 0.5, y: headH } }],
    nodes: [
      {
        id: headId,
        label: titleText,
        kind: 'activity_trigger',
        is_initial: lane.isInitial,
        x: 0,
        y: 0,
        width: headW,
        height: headH,
        properties: props,
        loc: lane.loc,
      },
    ],
    edges: [],
  };

  const bodyBox =
    lane.body.length > 0
      ? layoutStmtSequence(lane.body, ids)
      : layoutEmptyPlaceholder(lane.loc, ids);
  for (const node of bodyBox.nodes) {
    node.properties = {
      ...(node.properties ?? {}),
      lane_id: lane.id,
      lane_kind: lane.laneKind,
    };
  }
  return stackBoxesVertically([headBox, bodyBox], lane.loc, ids);
}

/**
 * Builds an `@nsx/ui`-compatible Behavioral Flowchart / UML Activity Diagram (`kind: 'activity'`)
 * for the selected NSX module from virtual or workspace source files.
 */
export function buildActivityDiagram(
  files: readonly ActivitySourceFile[],
  targetModule?: string,
): DiagramGraphJson | null {
  const parsed = parseModuleActivityFromFiles(files, targetModule);
  if (!parsed || parsed.lanes.length === 0) {
    return null;
  }

  const ids = new IdGen();
  const laneBoxes = parsed.lanes.map((ln) => layoutSwimlane(ln, ids));

  const leftPad = 36;
  const topHeaderY = 52;
  const laneGap = 36;

  const startLabel = `Cycle: ${parsed.moduleName}`;
  const startW = Math.max(192, Math.ceil(startLabel.length * 7.8 + 48));
  const startH = 34;
  const startId = 'act_cycle_start';

  const placedLanes: LayoutBox[] = [];
  const laneCenters: number[] = [];
  const hasFork = laneBoxes.length > 1;
  const forkY = topHeaderY + startH + 20;
  const forkH = 10;
  const lanesTopY = hasFork ? forkY + forkH + 24 : topHeaderY + startH + 24;

  let curX = leftPad;
  let maxLaneH = 0;
  for (const lb of laneBoxes) {
    const placed = translateBox(lb, curX, lanesTopY);
    placedLanes.push(placed);
    laneCenters.push(placed.entryX);
    curX += lb.width + laneGap;
    maxLaneH = Math.max(maxLaneH, lb.height);
  }

  const lanesSpanW = curX - laneGap - leftPad;
  const totalContentW = Math.max(lanesSpanW, startW);
  if (lanesSpanW < startW) {
    const extraShift = (startW - lanesSpanW) * 0.5;
    for (let i = 0; i < placedLanes.length; i += 1) {
      placedLanes[i] = translateBox(placedLanes[i]!, extraShift, 0);
      laneCenters[i] = (laneCenters[i] ?? 0) + extraShift;
    }
  }

  const firstCx = laneCenters[0] ?? leftPad + totalContentW * 0.5;
  const lastCx = laneCenters[laneCenters.length - 1] ?? firstCx;
  const overallCenterX = hasFork ? (firstCx + lastCx) * 0.5 : firstCx;

  const startNode: DiagramNodeJson = {
    id: startId,
    label: startLabel,
    kind: 'activity_start',
    is_initial: true,
    x: overallCenterX - startW * 0.5,
    y: topHeaderY,
    width: startW,
    height: startH,
    properties: { module_name: parsed.moduleName },
    loc: parsed.loc,
  };

  const nodes: DiagramNodeJson[] = [startNode];
  const edges: DiagramEdgeJson[] = [];

  if (hasFork) {
    const forkX = Math.max(leftPad - 8, firstCx - 24);
    const forkW = Math.max(120, lastCx - firstCx + 48);
    const forkId = 'act_cycle_fork';
    nodes.push({
      id: forkId,
      label: 'parallel cycle',
      kind: 'activity_fork',
      x: forkX,
      y: forkY,
      width: forkW,
      height: forkH,
      properties: { fork_kind: 'cycle' },
      loc: parsed.loc,
    });
    edges.push(
      makeOrthogonalEdge(
        ids,
        startId,
        forkId,
        [
          { x: overallCenterX, y: topHeaderY + startH },
          { x: overallCenterX, y: forkY },
        ],
        parsed.loc,
        { edgeKind: 'flow' },
      ),
    );
    placedLanes.forEach((pl, idx) => {
      const cx = laneCenters[idx]!;
      edges.push(
        makeOrthogonalEdge(
          ids,
          forkId,
          firstTopNodeId(pl),
          [
            { x: cx, y: forkY + forkH },
            { x: cx, y: lanesTopY },
          ],
          parsed.lanes[idx]?.loc ?? parsed.loc,
          { edgeKind: 'flow' },
        ),
      );
    });
  } else if (placedLanes[0]) {
    edges.push(
      makeOrthogonalEdge(
        ids,
        startId,
        firstTopNodeId(placedLanes[0]),
        [
          { x: overallCenterX, y: topHeaderY + startH },
          { x: overallCenterX, y: lanesTopY },
        ],
        parsed.lanes[0]?.loc ?? parsed.loc,
        { edgeKind: 'flow' },
      ),
    );
  }

  for (const pl of placedLanes) {
    nodes.push(...pl.nodes);
    edges.push(...pl.edges);
  }

  const totalWidth = Math.max(420, Math.ceil(leftPad + totalContentW + leftPad));
  const totalHeight = Math.max(220, Math.ceil(lanesTopY + maxLaneH + 36));

  return {
    schema_version: '1.0',
    id: 'root',
    kind: 'activity',
    module: parsed.moduleName,
    base_module: parsed.moduleName,
    loc: parsed.loc,
    width: totalWidth,
    height: totalHeight,
    nodes,
    edges,
  };
}
