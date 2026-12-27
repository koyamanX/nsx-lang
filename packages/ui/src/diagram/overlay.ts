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

function buildRowLookup(model: PresentedWaveformModel): Map<string, PresentedSignalRow> {
  const lookup = new Map<string, PresentedSignalRow>();
  for (const row of model.rows) {
    for (const key of [row.logicalName, row.rawName, row.shortLabel, ...row.aliases]) {
      if (key && !lookup.has(key)) {
        lookup.set(key, row);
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

function isControlFiredAtCycle(
  candidates: string[],
  firedSet: Set<string>,
  lookup: Map<string, PresentedSignalRow>,
  cycle: number,
): boolean {
  for (const cand of candidates) {
    if (!cand) continue;
    if (firedSet.has(cand)) {
      return true;
    }
    for (const fired of firedSet) {
      if (fired === cand || fired.endsWith(`.${cand}`) || fired.includes(`__act_${cand}`) || fired.includes(`__func_${cand}`)) {
        return true;
      }
    }
    const row = lookup.get(cand);
    if (row) {
      if (row.activeCycles.includes(cycle)) {
        return true;
      }
      const bits = row.cycleBinValues[cycle];
      if (bits && bits.includes('1') && !bits.toLowerCase().includes('x')) {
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
  firedSet: Set<string>,
  cycle: number,
): DiagramPortLiveValue | null {
  const instName = node.properties['instance_name'] ?? '';
  const portBaseName = node.properties['port_name'] ?? port.name;

  if (port.portKind === 'control') {
    const ctrlCandidates = instName
      ? [`${instName}.${port.name}`, `${instName}__${port.name}`, port.name]
      : [portBaseName, port.name];
    if (!isControlFiredAtCycle(ctrlCandidates, firedSet, lookup, cycle)) {
      return null;
    }
    return {
      portId: port.id,
      nodeId: node.id,
      signalName: ctrlCandidates[0]!,
      formattedValue: 'ACTIVE',
      rawBin: '1',
      health: 'active',
    };
  }

  const candidates = instName
    ? [
        `${instName}.${port.name}`,
        `${instName}__${port.name}`,
        `${instName}.__out_${port.name}`,
        `${instName}____out_${port.name}`,
      ]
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

function resolveBlockEdgeOverlay(
  edge: NormalizedDiagramEdge,
  portValues: Record<string, DiagramPortLiveValue>,
  nodeById: Map<string, NormalizedDiagramNode>,
  lookup: Map<string, PresentedSignalRow>,
  firedSet: Set<string>,
  cycle: number,
): DiagramEdgeLiveValue | null {
  if (edge.edgeKind === 'control') {
    const srcPortVal = portValues[edge.sourcePort];
    const dstPortVal = portValues[edge.targetPort];
    const srcNode = nodeById.get(edge.sourceNode);
    const dstNode = nodeById.get(edge.targetNode);
    const labelBase = stripWidthSuffix(edge.label).replace(/\(\)$/, '');
    const candidates = [
      labelBase,
      srcNode?.properties['port_name'] ?? '',
      dstNode?.properties['port_name'] ?? '',
    ].filter(Boolean);

    const active =
      srcPortVal?.health === 'active' ||
      dstPortVal?.health === 'active' ||
      isControlFiredAtCycle(candidates, firedSet, lookup, cycle);

    if (!active) {
      return null;
    }
    return {
      edgeId: edge.id,
      signalName: srcPortVal?.signalName ?? dstPortVal?.signalName ?? (labelBase || edge.id),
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

  const fallbackPort = portValues[edge.sourcePort] ?? portValues[edge.targetPort];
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
  const lookup = buildRowLookup(model);
  const firedSet = new Set(model.waveform.firedControlsByCycle[cycle] ?? []);
  const nodeById = new Map(graph.nodes.map((n) => [n.id, n]));

  for (const node of graph.nodes) {
    for (const port of node.ports) {
      const pv = resolveBlockPortOverlay(node, port, lookup, firedSet, cycle);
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
    const ev = resolveBlockEdgeOverlay(edge, overlay.portValues, nodeById, lookup, firedSet, cycle);
    if (ev) {
      overlay.edgeValues[edge.id] = ev;
      if (!overlay.portValues[edge.targetPort] && edge.targetPort && edge.edgeKind === 'data') {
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
    portValues: {},
    edgeValues: {},
    activeNodes: {},
  };

  if (graph.kind === 'block') {
    populateBlockOverlay(graph, model, clampedCycle, overlay);
  } else if (graph.kind === 'fsm') {
    populateFsmOverlay(graph, activeFsmPairs, overlay);
  } else if (graph.kind === 'flow') {
    populateFlowOverlay(graph, model, activeProcs, clampedCycle, overlay);
  }

  return overlay;
}
