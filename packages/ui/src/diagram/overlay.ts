// SPDX-License-Identifier: Apache-2.0
import type {
  DiagramCycleOverlay,
  DiagramEdgeLiveValue,
  DiagramNodeLiveHighlight,
  DiagramPortLiveValue,
  LiveValueHealth,
  NormalizedDiagramEdge,
  NormalizedDiagramGraph,
  NormalizedDiagramNode,
  NormalizedDiagramPort,
  PresentedSignalRow,
  PresentedWaveformModel,
} from '../types.js';
import { sourceLocationMatchesLine } from '../utils/source.js';
import { getOwnRecordValue } from '../utils/xml.js';
import { classifyFourState, formatWaveformValue } from '../waveform/format.js';

function classifyHealth(rawBin: string): LiveValueHealth {
  const kind = classifyFourState(rawBin);
  if (kind === 'x') return 'x';
  if (kind === 'z') return 'z';
  return 'normal';
}

function stripWidthSuffix(label: string): string {
  return label.replace(/\[\d+(?::\d+)?\]$/, '').trim();
}

function buildRowLookup(rows: readonly PresentedSignalRow[]): Map<string, PresentedSignalRow> {
  const lookup = new Map<string, PresentedSignalRow>();
  for (const row of rows) {
    for (const exactKey of [row.logicalName, row.rawName]) {
      if (exactKey && !lookup.has(exactKey)) {
        lookup.set(exactKey, row);
      }
    }
  }

  const aliasOwner = new Map<string, PresentedSignalRow | null>();
  for (const row of rows) {
    for (const aliasKey of [row.shortLabel, ...row.aliases]) {
      if (!aliasKey || lookup.has(aliasKey)) {
        continue;
      }
      if (!aliasOwner.has(aliasKey)) {
        aliasOwner.set(aliasKey, row);
      } else if (aliasOwner.get(aliasKey) !== row) {
        aliasOwner.set(aliasKey, null);
      }
    }
  }

  for (const [aliasKey, owner] of aliasOwner.entries()) {
    if (owner !== null && !lookup.has(aliasKey)) {
      lookup.set(aliasKey, owner);
    }
  }
  return lookup;
}

function resolveDutInstancePrefix(
  graph: NormalizedDiagramGraph,
  model: PresentedWaveformModel,
): string {
  if (!graph.moduleName || !model.waveform.moduleName || graph.moduleName === model.waveform.moduleName) {
    return '';
  }
  const scopes = new Set<string>();
  const allRows = [...model.rows, ...(model.hiddenControlRows ?? [])];
  for (const row of allRows) {
    if (row.scopePath.length >= 2 && row.scopePath[1]) {
      scopes.add(row.scopePath[1]);
    }
  }
  if (scopes.size === 1) {
    return [...scopes][0]!;
  }
  if (scopes.has('dut')) {
    return 'dut';
  }
  return '';
}

function buildScopedRowLookup(
  rows: readonly PresentedSignalRow[],
  dutScope: string,
): Map<string, PresentedSignalRow> {
  const lookup = buildRowLookup(rows);
  if (!dutScope) {
    return lookup;
  }
  const sanDut = sanitizeInstanceToken(dutScope);
  const prefixes = dutScope === sanDut ? [`${dutScope}.`, `${dutScope}__`] : [`${dutScope}.`, `${dutScope}__`, `${sanDut}.`, `${sanDut}__`];
  for (const row of rows) {
    if (row.scopePath.length < 2 || row.scopePath[1] !== dutScope) {
      continue;
    }
    const relFromScope = row.scopePath.slice(2).concat(row.shortLabel).filter(Boolean).join('.');
    if (relFromScope) {
      lookup.set(relFromScope, row);
    }
    for (const key of [row.logicalName, row.rawName, ...row.aliases]) {
      for (const pfx of prefixes) {
        if (key && key.startsWith(pfx) && key.length > pfx.length) {
          lookup.set(key.slice(pfx.length), row);
        }
      }
    }
  }
  return lookup;
}

function formatRowAtCycle(row: PresentedSignalRow, cycle: number): { formatted: string; rawBin: string; health: LiveValueHealth } {
  const rawBin = row.cycleBinValues[cycle] ?? '0';
  const formatted = formatWaveformValue(rawBin, row.width, row.defaultRadix, {
    enumLabels: row.enumLabels,
    explicitStateName: row.cycleStateNames[cycle],
    isSigned: row.isSigned,
  });
  return {
    formatted,
    rawBin,
    health: classifyHealth(rawBin),
  };
}

interface ScopedControlSpec {
  instName: string;
  ctrlName: string;
}

interface ParsedFiredControl {
  scope: string;
  leaf: string;
}

interface BlockControlMatchContext {
  firedEntries: ParsedFiredControl[];
  controlLookup: Map<string, PresentedSignalRow>;
  controlEndpointCounts: Map<string, number>;
  dutScope: string;
}

function sanitizeInstanceToken(instName: string): string {
  return instName.replace(/\[(\d+)\]/g, '_$1');
}

function parseFiredControlEntries(
  rawFired: readonly string[],
  moduleName: string,
  knownInstances: readonly string[],
): ParsedFiredControl[] {
  const sortedInsts = [...knownInstances].sort((a, b) => b.length - a.length);
  const modPrefix = moduleName ? `${moduleName}.` : '';
  return rawFired
    .filter(Boolean)
    .map((raw) => {
      const rel = modPrefix && raw.startsWith(modPrefix) ? raw.slice(modPrefix.length) : raw;
      const lastDot = rel.lastIndexOf('.');
      if (lastDot >= 0) {
        return {
          scope: rel.slice(0, lastDot),
          leaf: rel.slice(lastDot + 1),
        };
      }
      if (!rel.startsWith('__')) {
        for (const inst of sortedInsts) {
          const prefix = `${inst}__`;
          if (rel.startsWith(prefix) && rel.length > prefix.length) {
            return {
              scope: inst,
              leaf: rel.slice(prefix.length),
            };
          }
        }
      }
      return { scope: '', leaf: rel };
    });
}

function buildBlockControlMatchContext(
  graph: NormalizedDiagramGraph,
  model: PresentedWaveformModel,
  cycle: number,
): BlockControlMatchContext {
  const instSet = new Set<string>();
  const controlEndpointCounts = new Map<string, number>();

  for (const node of graph.nodes) {
    const inst = node.properties['instance_name'] ?? '';
    if (inst) {
      instSet.add(inst);
      instSet.add(sanitizeInstanceToken(inst));
    }
    for (const port of node.ports) {
      if (port.portKind !== 'control') continue;
      const names = new Set<string>([port.name]);
      if (!inst && node.properties['port_name']) {
        names.add(node.properties['port_name']);
      }
      for (const nm of names) {
        if (nm) {
          controlEndpointCounts.set(nm, (controlEndpointCounts.get(nm) ?? 0) + 1);
        }
      }
    }
  }

  const allControlCapableRows = [...model.rows, ...(model.hiddenControlRows ?? [])];
  for (const row of allControlCapableRows) {
    if (row.scopePath.length > 1) {
      const subScope = row.scopePath.slice(1).join('.');
      instSet.add(subScope);
      instSet.add(sanitizeInstanceToken(subScope));
    }
  }

  const dutScope = resolveDutInstancePrefix(graph, model);
  return {
    firedEntries: parseFiredControlEntries(
      model.waveform.firedControlsByCycle[cycle] ?? [],
      model.waveform.moduleName,
      [...instSet],
    ),
    controlLookup: buildScopedRowLookup(allControlCapableRows, dutScope),
    controlEndpointCounts,
    dutScope,
  };
}

function leafMatchesControlName(leaf: string, ctrlName: string): boolean {
  if (!leaf || !ctrlName) return false;
  if (leaf === ctrlName || leaf === `__act_${ctrlName}` || leaf === `__func_${ctrlName}`) {
    return true;
  }
  return (
    leaf.startsWith('__') &&
    (leaf.endsWith(`__act_${ctrlName}`) || leaf.endsWith(`__func_${ctrlName}`))
  );
}

function scopeMatchesInstance(scope: string, instName: string): boolean {
  const san = sanitizeInstanceToken(instName);
  return (
    scope === instName ||
    scope === san ||
    scope.endsWith(`.${instName}`) ||
    scope.endsWith(`.${san}`)
  );
}

function isRowActiveAtCycle(row: PresentedSignalRow | undefined, cycle: number): boolean {
  if (!row) return false;
  if (row.activeCycles.includes(cycle)) {
    return true;
  }
  const bits = row.cycleBinValues[cycle];
  return Boolean(bits && bits.includes('1') && !bits.toLowerCase().includes('x'));
}

function isTopLevelControlActive(
  ctrlName: string,
  ctx: BlockControlMatchContext,
  cycle: number,
): boolean {
  const matchesScope = (scope: string): boolean =>
    scope === '' || (ctx.dutScope !== '' && scopeMatchesInstance(scope, ctx.dutScope));
  if (
    ctx.firedEntries.some(
      (entry) => matchesScope(entry.scope) && leafMatchesControlName(entry.leaf, ctrlName),
    )
  ) {
    return true;
  }
  for (const key of [ctrlName, `__act_${ctrlName}`, `__func_${ctrlName}`]) {
    const row = ctx.controlLookup.get(key);
    if (
      row &&
      (row.scopePath.length <= 1 || (ctx.dutScope !== '' && row.scopePath[1] === ctx.dutScope)) &&
      isRowActiveAtCycle(row, cycle)
    ) {
      return true;
    }
  }
  if (ctx.dutScope) {
    const san = sanitizeInstanceToken(ctx.dutScope);
    const prefixes = ctx.dutScope === san ? [ctx.dutScope] : [ctx.dutScope, san];
    for (const pfx of prefixes) {
      for (const cand of [
        `${pfx}.${ctrlName}`,
        `${pfx}__${ctrlName}`,
        `${pfx}.__act_${ctrlName}`,
        `${pfx}____act_${ctrlName}`,
        `${pfx}.__func_${ctrlName}`,
        `${pfx}____func_${ctrlName}`,
      ]) {
        if (isRowActiveAtCycle(ctx.controlLookup.get(cand), cycle)) {
          return true;
        }
      }
    }
  }
  return false;
}

function isScopedControlFiredAtCycle(
  specs: readonly ScopedControlSpec[],
  ctx: BlockControlMatchContext,
  cycle: number,
): boolean {
  for (const { instName, ctrlName } of specs) {
    if (!ctrlName) continue;
    if (!instName) {
      if (isTopLevelControlActive(ctrlName, ctx, cycle)) {
        return true;
      }
      continue;
    }

    if (
      ctx.firedEntries.some(
        (entry) =>
          entry.scope !== '' &&
          scopeMatchesInstance(entry.scope, instName) &&
          leafMatchesControlName(entry.leaf, ctrlName),
      )
    ) {
      return true;
    }

    const san = sanitizeInstanceToken(instName);
    const prefixes = instName === san ? [instName] : [instName, san];
    for (const pfx of prefixes) {
      for (const cand of [
        `${pfx}.${ctrlName}`,
        `${pfx}__${ctrlName}`,
        `${pfx}.__act_${ctrlName}`,
        `${pfx}____act_${ctrlName}`,
        `${pfx}.__func_${ctrlName}`,
        `${pfx}____func_${ctrlName}`,
      ]) {
        if (isRowActiveAtCycle(ctx.controlLookup.get(cand), cycle)) {
          return true;
        }
      }
    }

    if ((ctx.controlEndpointCounts.get(ctrlName) ?? 0) <= 1) {
      if (isTopLevelControlActive(ctrlName, ctx, cycle)) {
        return true;
      }
    }
  }
  return false;
}

function resolveBlockPortOverlay(
  node: NormalizedDiagramNode,
  port: NormalizedDiagramPort,
  lookup: Map<string, PresentedSignalRow>,
  ctrlCtx: BlockControlMatchContext,
  cycle: number,
): DiagramPortLiveValue | null {
  const instName = node.properties['instance_name'] ?? '';
  const portBaseName = node.properties['port_name'] ?? port.name;

  if (port.portKind === 'control') {
    const specs: ScopedControlSpec[] = instName
      ? [{ instName, ctrlName: port.name }]
      : [
          { instName: '', ctrlName: portBaseName },
          ...(port.name !== portBaseName ? [{ instName: '', ctrlName: port.name }] : []),
        ];
    if (!isScopedControlFiredAtCycle(specs, ctrlCtx, cycle)) {
      return null;
    }
    return {
      portId: port.id,
      nodeId: node.id,
      signalName: instName ? `${instName}.${port.name}` : portBaseName,
      formattedValue: 'ACTIVE',
      rawBin: '1',
      health: 'active',
    };
  }

  const san = instName ? sanitizeInstanceToken(instName) : '';
  const instPrefixes = instName ? (instName === san ? [instName] : [instName, san]) : [];
  const candidates = instName
    ? instPrefixes.flatMap((pfx) => [
        `${pfx}.${port.name}`,
        `${pfx}__${port.name}`,
        `${pfx}.__out_${port.name}`,
        `${pfx}____out_${port.name}`,
      ])
    : [portBaseName, port.name, `__out_${portBaseName}`];

  for (const cand of candidates) {
    const row = lookup.get(cand);
    if (row) {
      const sample = formatRowAtCycle(row, cycle);
      return {
        portId: port.id,
        nodeId: node.id,
        signalName: row.logicalName,
        formattedValue: sample.formatted,
        rawBin: sample.rawBin,
        health: sample.health,
      };
    }
  }
  return null;
}

function buildControlEdgeSpecs(
  edge: NormalizedDiagramEdge,
  srcNode: NormalizedDiagramNode | undefined,
  dstNode: NormalizedDiagramNode | undefined,
): ScopedControlSpec[] {
  const specs: ScopedControlSpec[] = [];
  const srcInst = srcNode?.properties['instance_name'] ?? '';
  const dstInst = dstNode?.properties['instance_name'] ?? '';
  const srcPortObj = srcNode?.ports.find((p) => p.id === edge.sourcePort);
  const dstPortObj = dstNode?.ports.find((p) => p.id === edge.targetPort);

  if (srcPortObj) {
    specs.push({ instName: srcInst, ctrlName: srcPortObj.name });
  } else if (srcNode?.properties['port_name']) {
    specs.push({ instName: srcInst, ctrlName: srcNode.properties['port_name'] });
  }

  if (dstPortObj) {
    specs.push({ instName: dstInst, ctrlName: dstPortObj.name });
  } else if (dstNode?.properties['port_name']) {
    specs.push({ instName: dstInst, ctrlName: dstNode.properties['port_name'] });
  }

  for (const rawPart of edge.label.split(/\s*->\s*|\s*,\s*/)) {
    const tok = stripWidthSuffix(rawPart).replace(/\(\)$/, '').trim();
    if (!tok) continue;
    const dotIdx = tok.lastIndexOf('.');
    if (dotIdx >= 0) {
      specs.push({
        instName: tok.slice(0, dotIdx),
        ctrlName: tok.slice(dotIdx + 1),
      });
    } else if (srcNode && !srcInst && srcNode.properties['port_name'] === tok) {
      specs.push({ instName: '', ctrlName: tok });
    } else if (dstNode && !dstInst && dstNode.properties['port_name'] === tok) {
      specs.push({ instName: '', ctrlName: tok });
    } else if (dstInst && (!srcInst || dstPortObj?.name === tok)) {
      specs.push({ instName: dstInst, ctrlName: tok });
    } else if (srcInst) {
      specs.push({ instName: srcInst, ctrlName: tok });
    } else {
      specs.push({ instName: '', ctrlName: tok });
    }
  }

  return specs;
}

function resolveBlockEdgeOverlay(
  edge: NormalizedDiagramEdge,
  portValues: Record<string, DiagramPortLiveValue>,
  nodeById: Map<string, NormalizedDiagramNode>,
  lookup: Map<string, PresentedSignalRow>,
  ctrlCtx: BlockControlMatchContext,
  cycle: number,
): DiagramEdgeLiveValue | null {
  if (edge.edgeKind === 'control') {
    const srcPortVal = getOwnRecordValue(portValues, edge.sourcePort);
    const dstPortVal = getOwnRecordValue(portValues, edge.targetPort);
    const srcNode = nodeById.get(edge.sourceNode);
    const dstNode = nodeById.get(edge.targetNode);
    const labelBase = stripWidthSuffix(edge.label).replace(/\(\)$/, '');
    const specs = buildControlEdgeSpecs(edge, srcNode, dstNode);

    const active =
      srcPortVal?.health === 'active' ||
      dstPortVal?.health === 'active' ||
      isScopedControlFiredAtCycle(specs, ctrlCtx, cycle);

    if (!active) {
      return null;
    }
    const firstSpec = specs[0];
    const fallbackName = firstSpec
      ? firstSpec.instName
        ? `${firstSpec.instName}.${firstSpec.ctrlName}`
        : firstSpec.ctrlName
      : labelBase || edge.id;
    return {
      edgeId: edge.id,
      signalName: srcPortVal?.signalName ?? dstPortVal?.signalName ?? fallbackName,
      formattedValue: 'ACTIVE',
      rawBin: '1',
      health: 'active',
      isActiveControl: true,
    };
  }

  const labelTokens = edge.label
    .split(/[,\s->]+/)
    .map((tok) => stripWidthSuffix(tok))
    .filter(Boolean);

  for (const tok of labelTokens) {
    const row = lookup.get(tok);
    if (row) {
      const sample = formatRowAtCycle(row, cycle);
      return {
        edgeId: edge.id,
        signalName: row.logicalName,
        formattedValue: sample.formatted,
        rawBin: sample.rawBin,
        health: sample.health,
        isActiveControl: false,
      };
    }
  }

  const fallbackPort =
    getOwnRecordValue(portValues, edge.sourcePort) ??
    getOwnRecordValue(portValues, edge.targetPort);
  if (fallbackPort) {
    return {
      edgeId: edge.id,
      signalName: fallbackPort.signalName,
      formattedValue: fallbackPort.formattedValue,
      rawBin: fallbackPort.rawBin,
      health: fallbackPort.health,
      isActiveControl: false,
    };
  }
  return null;
}

function populateBlockOverlay(
  graph: NormalizedDiagramGraph,
  model: PresentedWaveformModel,
  cycle: number,
  overlay: DiagramCycleOverlay,
): void {
  const ctrlCtx = buildBlockControlMatchContext(graph, model, cycle);
  const lookup = buildScopedRowLookup(model.rows, ctrlCtx.dutScope);
  const nodeById = new Map(graph.nodes.map((n) => [n.id, n]));

  for (const node of graph.nodes) {
    for (const port of node.ports) {
      const pv = resolveBlockPortOverlay(node, port, lookup, ctrlCtx, cycle);
      if (pv) {
        overlay.portValues[port.id] = pv;
        if (pv.health === 'active' && (node.kind.startsWith('boundary_control_') || node.kind === 'control_logic')) {
          overlay.activeNodes[node.id] = {
            nodeId: node.id,
            badgeText: 'ACTIVE',
            reason: 'control_active',
          };
        }
      }
    }
  }

  for (const edge of graph.edges) {
    const ev = resolveBlockEdgeOverlay(edge, overlay.portValues, nodeById, lookup, ctrlCtx, cycle);
    if (ev) {
      overlay.edgeValues[edge.id] = ev;
      if (!getOwnRecordValue(overlay.portValues, edge.targetPort) && edge.targetPort && edge.edgeKind === 'data') {
        const dstNode = nodeById.get(edge.targetNode);
        if (dstNode) {
          overlay.portValues[edge.targetPort] = {
            portId: edge.targetPort,
            nodeId: dstNode.id,
            signalName: ev.signalName,
            formattedValue: ev.formattedValue,
            rawBin: ev.rawBin,
            health: ev.health,
          };
        }
      }
    }
  }
}

function collectActiveFsmStates(model: PresentedWaveformModel, cycle: number): Array<{ fsmName: string; stateName: string }> {
  const active: Array<{ fsmName: string; stateName: string }> = [];
  for (const row of model.rows) {
    if (row.kind !== 'fsm') {
      continue;
    }
    const rawBin = row.cycleBinValues[cycle] ?? '';
    const stateLabel = formatWaveformValue(rawBin, row.width, 'enum', {
      enumLabels: row.enumLabels,
      explicitStateName: row.cycleStateNames[cycle],
    });
    if (stateLabel) {
      active.push({
        fsmName: row.fsmName ?? '',
        stateName: stateLabel,
      });
    }
  }
  return active;
}

function collectActiveProcs(model: PresentedWaveformModel, cycle: number): Set<string> {
  const procs = new Set<string>();
  for (const row of model.rows) {
    if (row.kind === 'proc' && row.procName) {
      const bit = row.cycleBinValues[cycle] ?? '0';
      if (row.activeCycles.includes(cycle) || bit === '1') {
        procs.add(row.procName);
      }
    }
  }
  for (const ctrl of model.waveform.firedControlsByCycle[cycle] ?? []) {
    const procMatch = /^(?:.*\.)?__proc_([A-Za-z0-9_]+)_(?:active|start)$/.exec(ctrl);
    if (procMatch?.[1]) {
      procs.add(procMatch[1]);
    }
  }
  return procs;
}

function populateFsmOverlay(
  graph: NormalizedDiagramGraph,
  activeStates: Array<{ fsmName: string; stateName: string }>,
  overlay: DiagramCycleOverlay,
): void {
  for (const node of graph.nodes) {
    if (node.kind !== 'fsm_state') {
      continue;
    }
    const nodeState = node.properties['state_name'] ?? node.label;
    const nodeFsm = node.properties['fsm_name'] ?? '';
    const matched = activeStates.some(
      (item) =>
        item.stateName === nodeState &&
        (!item.fsmName || !nodeFsm || item.fsmName === nodeFsm || item.fsmName === 'FSM'),
    );
    if (matched) {
      overlay.activeNodes[node.id] = {
        nodeId: node.id,
        badgeText: 'ACTIVE',
        reason: 'fsm_state',
      };
    }
  }
}

function populateFlowOverlay(
  graph: NormalizedDiagramGraph,
  model: PresentedWaveformModel,
  activeProcs: Set<string>,
  cycle: number,
  overlay: DiagramCycleOverlay,
): void {
  const candidateRows = [...model.rows, ...(model.hiddenControlRows ?? [])];
  const activeControlRows = candidateRows.filter((r) => {
    if (r.kind !== 'control' && r.kind !== 'reg') {
      return false;
    }
    const val = r.cycleBinValues[cycle] ?? '0';
    return r.activeCycles.includes(cycle) || (r.width === 1 && val === '1');
  });

  for (const node of graph.nodes) {
    if (node.kind === 'proc') {
      const procName = node.properties['proc_name'] ?? node.label.replace(/^proc\s+/, '').replace(/\(.*\)$/, '').trim();
      if (activeProcs.has(procName)) {
        overlay.activeNodes[node.id] = {
          nodeId: node.id,
          badgeText: 'ACTIVE',
          reason: 'proc_active',
        };
      }
      continue;
    }

    if (node.kind === 'seq_stage') {
      const waitedProc = node.properties['waits_for_proc'];
      const locMatched = activeControlRows.some(
        (r) =>
          (r.loc && sourceLocationMatchesLine(node.loc, r.loc.file, r.loc.line)) ||
          r.logicalName === node.id ||
          r.aliases.includes(node.id),
      );
      if (locMatched) {
        overlay.activeNodes[node.id] = {
          nodeId: node.id,
          badgeText: 'ACTIVE',
          reason: 'seq_stage_active',
        };
      } else if (waitedProc && activeProcs.has(waitedProc)) {
        overlay.activeNodes[node.id] = {
          nodeId: node.id,
          badgeText: `WAIT ${waitedProc}`,
          reason: 'seq_stage_active',
        };
      }
    }
  }
}

function hasKnownControlSignal(ident: string, ctrlCtx: BlockControlMatchContext): boolean {
  if (
    ctrlCtx.controlLookup.has(ident) ||
    ctrlCtx.controlLookup.has(`__act_${ident}`) ||
    ctrlCtx.controlLookup.has(`__func_${ident}`)
  ) {
    return true;
  }
  if (!ctrlCtx.dutScope) return false;
  const pfx = ctrlCtx.dutScope;
  return (
    ctrlCtx.controlLookup.has(`${pfx}.${ident}`) ||
    ctrlCtx.controlLookup.has(`${pfx}.__act_${ident}`) ||
    ctrlCtx.controlLookup.has(`${pfx}.__func_${ident}`)
  );
}

function evaluateSimpleGuardAtCycle(
  guardExpr: string,
  lookup: Map<string, PresentedSignalRow>,
  ctrlCtx: BlockControlMatchContext,
  cycle: number,
): boolean | null {
  const clean = guardExpr.trim().replace(/^\((.*)\)$/, '$1').trim();
  const negMatch = /^[~!]\s*([A-Za-z_][A-Za-z0-9_.]*)$/.exec(clean);
  const ident = negMatch ? negMatch[1]! : /^[A-Za-z_][A-Za-z0-9_.]*$/.exec(clean)?.[0];
  if (!ident) return null;

  const row = lookup.get(ident);
  let bitVal: boolean | null = null;
  if (row && row.width === 1) {
    const raw = row.cycleBinValues[cycle];
    if (raw === '1') bitVal = true;
    else if (raw === '0') bitVal = false;
  } else if (isTopLevelControlActive(ident, ctrlCtx, cycle)) {
    bitVal = true;
  } else if (hasKnownControlSignal(ident, ctrlCtx)) {
    bitVal = false;
  }

  if (bitVal === null) return null;
  return negMatch ? !bitVal : bitVal;
}

function evaluateActivityTriggerNode(
  node: NormalizedDiagramNode,
  activeStates: Array<{ fsmName: string; stateName: string }>,
  activeProcs: Set<string>,
  ctrlCtx: BlockControlMatchContext,
  cycle: number,
): DiagramNodeLiveHighlight | null {
  const lk = node.properties['lane_kind'] ?? '';
  if (lk === 'func') {
    const ctrl = node.properties['control_name'] ?? '';
    if (ctrl && isTopLevelControlActive(ctrl, ctrlCtx, cycle)) {
      return { nodeId: node.id, badgeText: 'ACTIVE', reason: 'control_active' };
    }
  } else if (lk === 'state') {
    const st = node.properties['state_name'] ?? '';
    if (st && activeStates.some((item) => item.stateName === st)) {
      return { nodeId: node.id, badgeText: 'ACTIVE', reason: 'fsm_state' };
    }
  } else if (lk === 'proc') {
    const pr = node.properties['proc_name'] ?? '';
    if (pr && activeProcs.has(pr)) {
      return { nodeId: node.id, badgeText: 'ACTIVE', reason: 'proc_active' };
    }
  }
  return null;
}

function populateActivityOverlay(
  graph: NormalizedDiagramGraph,
  model: PresentedWaveformModel,
  activeStates: Array<{ fsmName: string; stateName: string }>,
  activeProcs: Set<string>,
  cycle: number,
  overlay: DiagramCycleOverlay,
): void {
  const ctrlCtx = buildBlockControlMatchContext(graph, model, cycle);
  const lookup = buildScopedRowLookup(model.rows, ctrlCtx.dutScope);
  const activeLaneIds = new Set<string>();

  for (const node of graph.nodes) {
    if (node.kind !== 'activity_trigger') continue;
    const laneId = node.properties['lane_id'] ?? '';
    const lk = node.properties['lane_kind'] ?? '';
    if (lk === 'comb' || lk === 'branch' || (lk === 'init' && cycle === 0)) {
      if (laneId) activeLaneIds.add(laneId);
      continue;
    }
    const hl = evaluateActivityTriggerNode(node, activeStates, activeProcs, ctrlCtx, cycle);
    if (hl) {
      overlay.activeNodes[node.id] = hl;
      if (laneId) activeLaneIds.add(laneId);
    }
  }

  const blockedCascades = new Set<string>();
  for (const node of graph.nodes) {
    if (node.kind !== 'activity_decision') continue;
    const laneId = node.properties['lane_id'] ?? '';
    if (laneId && !activeLaneIds.has(laneId)) continue;
    const cascadeId = node.properties['cascade_id'] ?? '';
    if (cascadeId && blockedCascades.has(cascadeId)) continue;

    const guard = node.properties['guard_expr'] ?? '';
    if (!guard) continue;
    const evalResult = evaluateSimpleGuardAtCycle(guard, lookup, ctrlCtx, cycle);
    if (evalResult === true) {
      overlay.activeNodes[node.id] = {
        nodeId: node.id,
        badgeText: 'TRUE',
        reason: 'control_active',
      };
      if (cascadeId) blockedCascades.add(cascadeId);
    } else if (evalResult === null && cascadeId) {
      blockedCascades.add(cascadeId);
    }
  }
}

export function computeDiagramCycleOverlay(
  graph: NormalizedDiagramGraph | null,
  model: PresentedWaveformModel | null,
  cycle: number,
): DiagramCycleOverlay | null {
  if (!graph || !model || model.waveform.numCycles <= 0) {
    return null;
  }
  const clampedCycle = Math.max(0, Math.min(model.waveform.numCycles - 1, Math.trunc(cycle)));
  const activeFsmPairs = collectActiveFsmStates(model, clampedCycle);
  const activeProcs = collectActiveProcs(model, clampedCycle);

  const overlay: DiagramCycleOverlay = {
    cycle: clampedCycle,
    activeFsmStates: [...new Set(activeFsmPairs.map((p) => p.stateName))],
    activeProcs: [...activeProcs],
    portValues: Object.create(null) as Record<string, DiagramPortLiveValue>,
    edgeValues: Object.create(null) as Record<string, DiagramEdgeLiveValue>,
    activeNodes: Object.create(null) as Record<string, DiagramNodeLiveHighlight>,
  };

  if (graph.kind === 'activity') {
    populateActivityOverlay(graph, model, activeFsmPairs, activeProcs, clampedCycle, overlay);
  } else if (graph.kind === 'block') {
    populateBlockOverlay(graph, model, clampedCycle, overlay);
  } else if (graph.kind === 'fsm') {
    populateFsmOverlay(graph, activeFsmPairs, overlay);
  } else if (graph.kind === 'flow') {
    populateFlowOverlay(graph, model, activeProcs, clampedCycle, overlay);
  }

  return overlay;
}
