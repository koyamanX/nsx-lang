// SPDX-License-Identifier: Apache-2.0
import type {
  DebugMapJson,
  DiagramKind,
  NormalizedDiagramGraph,
  ParsedWaveform,
  PresentedSignalRow,
  PresentedWaveformModel,
  RawWaveformTrack,
  SignalRowKind,
  SourceLocation,
  StructDescriptor,
} from '../types.js';
import { isValidSourceLocation } from '../utils/source.js';
import { defaultRadixForSignal, sliceFourStateBits } from './format.js';

export interface WaveformPresentationOptions {
  debugMap?: DebugMapJson | null;
  diagrams?: Partial<Record<DiagramKind, NormalizedDiagramGraph>> | NormalizedDiagramGraph | null;
  structs?: StructDescriptor[];
  showInternalSignals?: boolean;
}

interface DebugSymbolMeta {
  logicalName: string;
  kind?: SignalRowKind;
  enumLabels?: string[];
  loc?: SourceLocation;
}

function collectDiagramMap(
  diagrams?: Partial<Record<DiagramKind, NormalizedDiagramGraph>> | NormalizedDiagramGraph | null,
): Partial<Record<DiagramKind, NormalizedDiagramGraph>> {
  if (!diagrams) return {};
  if ('moduleName' in diagrams && 'kind' in diagrams && typeof diagrams.kind === 'string') {
    return { [diagrams.kind]: diagrams };
  }
  return diagrams as Partial<Record<DiagramKind, NormalizedDiagramGraph>>;
}

function buildDebugLookup(
  debugMap?: DebugMapJson | null,
  diagrams?: Partial<Record<DiagramKind, NormalizedDiagramGraph>>,
): {
  bySymbol: Map<string, DebugSymbolMeta>;
  fsmStatesFallback: string[];
  instanceNames: Set<string>;
} {
  const bySymbol = new Map<string, DebugSymbolMeta>();
  const instanceNames = new Set<string>();
  let fsmStatesFallback: string[] = [];

  const registerMeta = (keys: Array<string | null | undefined>, meta: DebugSymbolMeta): void => {
    for (const k of keys) {
      if (k && !bySymbol.has(k)) {
        bySymbol.set(k, meta);
      }
    }
  };

  if (debugMap) {
    for (const inst of debugMap.instances ?? []) {
      const dotPos = inst.logical_path.indexOf('.');
      if (dotPos >= 0) {
        instanceNames.add(inst.logical_path.slice(dotPos + 1));
      }
    }
    for (const p of debugMap.ports ?? []) {
      const kind: SignalRowKind =
        p.role === 'clock'
          ? 'clock'
          : p.role === 'reset'
            ? 'reset'
            : p.dir === 'output'
              ? 'output'
              : p.dir === 'inout'
                ? 'inout'
                : 'input';
      registerMeta([p.name, p.sv_name, `__out_${p.name}`], {
        logicalName: p.name,
        kind,
        loc: p.loc,
      });
    }
    for (const w of debugMap.wires ?? []) {
      registerMeta([w.name, w.sv_name], {
        logicalName: w.name,
        kind: 'wire',
        loc: w.loc,
      });
    }
    for (const r of debugMap.registers ?? []) {
      if (r.is_fsm_state && r.fsm_states.length > 0 && fsmStatesFallback.length === 0) {
        fsmStatesFallback = [...r.fsm_states];
      }
      registerMeta([r.name, r.ir_name, r.sv_name], {
        logicalName: r.name,
        kind: r.is_fsm_state ? 'fsm' : 'reg',
        enumLabels: r.is_fsm_state ? [...r.fsm_states] : undefined,
        loc: r.loc,
      });
    }
    for (const fs of debugMap.fsm_states ?? []) {
      if (fs.states.length > 0 && fsmStatesFallback.length === 0) {
        fsmStatesFallback = [...fs.states];
      }
      registerMeta([fs.name, fs.sv_name, 'FSM'], {
        logicalName: fs.name,
        kind: 'fsm',
        enumLabels: [...fs.states],
        loc: fs.loc,
      });
    }
    for (const m of debugMap.memories ?? []) {
      registerMeta([m.name, m.sv_name], {
        logicalName: m.name,
        kind: 'mem',
        loc: m.loc,
      });
    }
    for (const s of debugMap.signals ?? []) {
      registerMeta([s.logical_name, s.sv_name], {
        logicalName: s.logical_name,
        loc: s.loc,
      });
    }
  }

  const blockDiag = diagrams?.block;
  if (blockDiag) {
    for (const node of blockDiag.nodes) {
      if (node.kind === 'instance') {
        const instName = node.properties['instance_name'];
        if (instName) {
          instanceNames.add(instName);
          for (const port of node.ports) {
            registerMeta([`${instName}.${port.name}`, `${instName}__${port.name}`], {
              logicalName: `${instName}.${port.name}`,
              loc: isValidSourceLocation(port.loc) ? port.loc : node.loc,
            });
          }
        }
      } else if (node.kind.startsWith('boundary_')) {
        const pName = node.properties['port_name'];
        if (pName) {
          registerMeta([pName, `__out_${pName}`], {
            logicalName: pName,
            loc: node.loc,
          });
        }
      }
    }
    for (const edge of blockDiag.edges) {
      const wireBase = edge.label.replace(/\[\d+(?::\d+)?\]$/, '').trim();
      if (wireBase && /^[A-Za-z_][A-Za-z0-9_.]*$/.test(wireBase)) {
        registerMeta([wireBase], {
          logicalName: wireBase,
          loc: edge.loc,
        });
      }
    }
  }

  const fsmDiag = diagrams?.fsm;
  if (fsmDiag) {
    const stateNodes = fsmDiag.nodes.filter((n) => n.kind === 'fsm_state');
    if (stateNodes.length > 0 && fsmStatesFallback.length === 0) {
      fsmStatesFallback = stateNodes.map((n) => n.properties['state_name'] ?? n.label);
    }
    if (stateNodes[0]) {
      registerMeta(['FSM', '__fsm_0'], {
        logicalName: 'FSM',
        kind: 'fsm',
        enumLabels: fsmStatesFallback,
        loc: fsmDiag.loc,
      });
    }
  }

  const flowDiag = diagrams?.flow;
  if (flowDiag) {
    for (const node of flowDiag.nodes) {
      if (node.kind === 'proc') {
        const procName = node.properties['proc_name'];
        if (procName) {
          registerMeta([`__proc_${procName}_active`, `proc ${procName}`, procName], {
            logicalName: `proc ${procName}`,
            kind: 'proc',
            loc: node.loc,
          });
        }
      }
    }
  }

  const activityDiag = diagrams?.activity;
  if (activityDiag) {
    const actStates: string[] = [];
    for (const node of activityDiag.nodes) {
      if (node.kind !== 'activity_trigger') continue;
      const stName = node.properties['state_name'];
      if (stName && !actStates.includes(stName)) {
        actStates.push(stName);
      }
      const procName = node.properties['proc_name'];
      if (procName) {
        registerMeta([`__proc_${procName}_active`, `proc ${procName}`, procName], {
          logicalName: `proc ${procName}`,
          kind: 'proc',
          loc: node.loc,
        });
      }
    }
    if (actStates.length > 0 && fsmStatesFallback.length === 0) {
      fsmStatesFallback = actStates;
      registerMeta(['FSM', '__fsm_0'], {
        logicalName: 'FSM',
        kind: 'fsm',
        enumLabels: fsmStatesFallback,
        loc: activityDiag.loc,
      });
    }
  }

  return { bySymbol, fsmStatesFallback, instanceNames };
}

interface DemangledSignalInfo {
  logicalName: string;
  shortLabel: string;
  scopePath: string[];
  kind: SignalRowKind;
  procName?: string;
  fsmName?: string;
  structParentPath?: string;
  structMemberName?: string;
  isInternalHidden: boolean;
  aliases: string[];
}

function demangleTrackIdentity(
  track: RawWaveformTrack,
  moduleName: string,
  meta: DebugSymbolMeta | undefined,
  instanceNames: Set<string>,
): DemangledSignalInfo {
  const raw = track.rawName;
  const disp = meta?.logicalName ?? track.displayName ?? raw;
  const aliases = [raw, track.displayName, track.localName, disp].filter(Boolean);

  // Check `__proc_<name>_active` (top-level or scoped `u0.__proc_<name>_active` / `u0____proc_<name>_active`)
  const procCandidate = [disp, track.displayName, raw].find((s) => /__proc_[A-Za-z0-9_]+_active$/.test(s));
  if (procCandidate) {
    const procMatch = /^(?:(.*?)(?:\.|____|__))?__proc_([A-Za-z0-9_]+)_active$/.exec(procCandidate);
    if (procMatch) {
      const prefix = procMatch[1] ? procMatch[1].replace(/__/g, '.') : '';
      const procName = procMatch[2]!;
      const scopeSegs = prefix ? [moduleName, ...prefix.split('.')] : [moduleName];
      const logicalName = prefix ? `${prefix}.proc ${procName}` : `proc ${procName}`;
      return {
        logicalName,
        shortLabel: `proc ${procName}`,
        scopePath: scopeSegs,
        kind: 'proc',
        procName,
        isInternalHidden: false,
        aliases: [...new Set([...aliases, procName, `proc ${procName}`, `__proc_${procName}_active`])],
      };
    }
  }

  // Check FSM state register
  const isFsm =
    track.kind === 'fsm' ||
    meta?.kind === 'fsm' ||
    /^__fsm_\d+$/.test(disp) ||
    /\.__fsm_\d+$/.test(disp) ||
    disp === 'FSM';
  if (isFsm) {
    const scopeParts = track.scopePath.length > 0 ? [...track.scopePath] : [moduleName];
    const subPrefix = scopeParts.length > 1 ? `${scopeParts.slice(1).join('.')}.` : '';
    const fsmTagMatch = /(__fsm_\d+)$/.exec(disp);
    const fsmName = fsmTagMatch?.[1] ?? 'FSM';
    const cleanLabel = fsmName === '__fsm_0' ? 'FSM' : fsmName.replace(/^__fsm_/, 'FSM#');
    return {
      logicalName: `${subPrefix}${cleanLabel}`,
      shortLabel: cleanLabel,
      scopePath: scopeParts,
      kind: 'fsm',
      fsmName,
      isInternalHidden: false,
      aliases: [...new Set([...aliases, fsmName, cleanLabel, `${subPrefix}${cleanLabel}`])],
    };
  }

  // Hide compiler internal control wires/regs unless user asked for internal signals
  const leafCheck = track.localName || raw;
  const isLowLevelInternal =
    raw.endsWith('__resolved') ||
    /^__(?:nsx_ctl|seq|init|sim|act)_/.test(leafCheck) ||
    /^__(?:nsx_ctl|seq|init|sim|act)_/.test(disp) ||
    /__proc_[A-Za-z0-9_]+_(?:start|finish)$/.test(disp) ||
    /__proc_[A-Za-z0-9_]+_(?:start|finish)$/.test(raw);

  // Strip `__out_` shadow wire prefix (top-level or sub-scope `u0.__out_sig`)
  const subScopeDotPrefix =
    track.scopePath.length > 1 ? `${track.scopePath.slice(1).join('.')}.` : '';
  let cleanFull = disp;
  if (cleanFull.startsWith('__out_') && cleanFull.length > 6) {
    cleanFull = cleanFull.slice(6);
  } else if (
    subScopeDotPrefix &&
    cleanFull.startsWith(`${subScopeDotPrefix}__out_`) &&
    cleanFull.length > subScopeDotPrefix.length + 6
  ) {
    cleanFull = `${subScopeDotPrefix}${cleanFull.slice(subScopeDotPrefix.length + 6)}`;
  } else if (raw.startsWith('__out_') && raw.length > 6 && cleanFull === raw) {
    cleanFull = raw.slice(6);
  }

  // Detect NSX `__m__` lowered struct members (both from raw `__m__` and demangled `pkt.field`)
  let structParentPath: string | undefined;
  let structMemberName: string | undefined;
  let scopePath = track.scopePath.length > 0 ? [...track.scopePath] : [moduleName];

  if (raw.includes('__m__')) {
    const rawWithoutOut = raw.startsWith('__out_') ? raw.slice(6) : raw;
    const mPos = rawWithoutOut.indexOf('__m__');
    const leftPart = rawWithoutOut.slice(0, mPos);
    const memberChain = rawWithoutOut.slice(mPos + 5).replace(/__m__/g, '.');
    const leftSegs = leftPart.split('__').filter(Boolean);
    const instSegs = leftSegs.slice(0, -1);
    const structBase = leftSegs[leftSegs.length - 1] ?? leftPart;
    scopePath = [moduleName, ...instSegs];
    structParentPath = instSegs.length > 0 ? `${instSegs.join('.')}.${structBase}` : structBase;
    structMemberName = memberChain;
    cleanFull = `${structParentPath}.${structMemberName}`;
  } else if (cleanFull.includes('.') && track.kind !== 'mem') {
    const dotSegs = cleanFull.split('.');
    let instEnd = 0;
    while (instEnd < dotSegs.length - 1 && (instanceNames.has(dotSegs[instEnd]!) || scopePath.includes(dotSegs[instEnd]!))) {
      instEnd += 1;
    }
    if (dotSegs.length - instEnd >= 2) {
      const instPrefix = dotSegs.slice(0, instEnd);
      scopePath = [moduleName, ...instPrefix];
      const structBase = dotSegs[instEnd]!;
      structParentPath = instPrefix.length > 0 ? `${instPrefix.join('.')}.${structBase}` : structBase;
      structMemberName = dotSegs.slice(instEnd + 1).join('.');
    }
  }

  const normalizedKind: SignalRowKind =
    meta?.kind ??
    (track.kind === 'clock' ||
    track.kind === 'reset' ||
    track.kind === 'input' ||
    track.kind === 'output' ||
    track.kind === 'inout' ||
    track.kind === 'wire' ||
    track.kind === 'reg' ||
    track.kind === 'mem' ||
    track.kind === 'control'
      ? track.kind
      : raw.startsWith('__out_')
        ? 'output'
        : 'wire');

  const shortLabel = structMemberName
    ? `.${structMemberName}`
    : scopePath.length > 1 && cleanFull.startsWith(`${scopePath.slice(1).join('.')}.`)
      ? cleanFull.slice(scopePath.slice(1).join('.').length + 1)
      : cleanFull;

  return {
    logicalName: cleanFull,
    shortLabel,
    scopePath,
    kind: structMemberName ? 'struct_member' : normalizedKind,
    ...(structParentPath ? { structParentPath, structMemberName } : {}),
    isInternalHidden: isLowLevelInternal,
    aliases: [...new Set([...aliases, cleanFull])],
  };
}

function findMatchingStructDescriptor(
  row: PresentedSignalRow,
  descriptors: StructDescriptor[],
): StructDescriptor | undefined {
  return descriptors.find(
    (d) =>
      d.signal === row.logicalName ||
      d.signal === row.shortLabel ||
      row.logicalName.endsWith(`.${d.signal}`),
  );
}

function resolveTrackDebugMeta(
  track: RawWaveformTrack,
  bySymbol: Map<string, DebugSymbolMeta>,
): DebugSymbolMeta | undefined {
  if (track.scopePath.length <= 1) {
    return (
      bySymbol.get(track.rawName) ??
      bySymbol.get(track.displayName) ??
      bySymbol.get(track.localName)
    );
  }

  const subScopes = track.scopePath.slice(1);
  const dotPrefix = `${subScopes.join('.')}.`;
  const svPrefix = `${subScopes.join('__')}__`;
  const isScopeQualified = (key: string): boolean =>
    key.startsWith(dotPrefix) || key.startsWith(svPrefix);

  const candidates: string[] = [];
  for (const key of [track.rawName, track.displayName]) {
    if (!key) continue;
    if (isScopeQualified(key)) {
      candidates.push(key);
    } else {
      candidates.push(`${dotPrefix}${key}`, `${svPrefix}${key}`);
    }
  }
  if (track.localName) {
    candidates.push(`${dotPrefix}${track.localName}`, `${svPrefix}${track.localName}`);
  }

  for (const cand of candidates) {
    const hit = bySymbol.get(cand);
    if (hit) {
      return hit;
    }
  }
  return undefined;
}

function isShadowOutTrack(track: RawWaveformTrack): boolean {
  return (
    track.rawName.startsWith('__out_') ||
    track.localName.startsWith('__out_') ||
    track.displayName.startsWith('__out_') ||
    track.rawName.includes('____out_') ||
    track.displayName.includes('.__out_')
  );
}

function computeActiveCycles(
  cycleBinValues: readonly string[],
  firedCycles: readonly number[],
): number[] {
  const firedSet = new Set(firedCycles);
  const active: number[] = [];
  cycleBinValues.forEach((val, cyc) => {
    if (firedSet.has(cyc) || val === '1') {
      active.push(cyc);
    }
  });
  return active;
}

export function buildPresentedWaveform(
  waveform: ParsedWaveform,
  options: WaveformPresentationOptions = {},
): PresentedWaveformModel {
  const diagramMap = collectDiagramMap(options.diagrams);
  const { bySymbol, fsmStatesFallback, instanceNames } = buildDebugLookup(
    options.debugMap,
    diagramMap,
  );
  const structDescriptors: StructDescriptor[] = [
    ...(options.debugMap?.structs ?? []),
    ...(options.structs ?? []),
  ];

  const rows: PresentedSignalRow[] = [];
  const hiddenControlRows: PresentedSignalRow[] = [];
  const rowsById: Record<string, PresentedSignalRow> = Object.create(null) as Record<
    string,
    PresentedSignalRow
  >;
  const topLevelRowIds: string[] = [];
  const seenLogicalNames = new Set<string>();
  const loweredStructParents = new Map<string, PresentedSignalRow>();

  const registerRow = (row: PresentedSignalRow, isTopLevel: boolean): void => {
    rows.push(row);
    rowsById[row.id] = row;
    if (isTopLevel) {
      topLevelRowIds.push(row.id);
    }
  };

  const preparedTracks = waveform.tracks.map((track) => {
    const meta = resolveTrackDebugMeta(track, bySymbol);
    const info = demangleTrackIdentity(track, waveform.moduleName, meta, instanceNames);
    const isShadow = isShadowOutTrack(track);
    return { track, meta, info, isShadow };
  });

  const canonicalLogicalNames = new Set<string>();
  for (const item of preparedTracks) {
    if (!(item.info.isInternalHidden && !options.showInternalSignals) && !item.isShadow) {
      canonicalLogicalNames.add(item.info.logicalName);
    }
  }

  for (const { track, meta, info, isShadow } of preparedTracks) {
    if (info.isInternalHidden && !options.showInternalSignals) {
      hiddenControlRows.push({
        id: `internal:${track.rawName}`,
        rawName: track.rawName,
        logicalName: info.logicalName,
        shortLabel: info.shortLabel,
        scopePath: info.scopePath,
        groupLabel: info.scopePath.join('.'),
        kind: 'control',
        width: track.width,
        isSigned: false,
        defaultRadix: 'bin',
        enumLabels: [],
        cycleBinValues: [...track.cycleBinValues],
        cycleStateNames: [],
        activeCycles: computeActiveCycles(track.cycleBinValues, track.firedCycles),
        childRowIds: [],
        depth: 0,
        isCollapsible: false,
        loc: track.loc ?? meta?.loc,
        aliases: info.aliases,
      });
      continue;
    }

    // Deduplicate `__out_<port>` shadow wires regardless of whether `<port>` precedes or follows
    if (isShadow && canonicalLogicalNames.has(info.logicalName)) {
      continue;
    }
    if (seenLogicalNames.has(info.logicalName)) {
      continue;
    }
    seenLogicalNames.add(info.logicalName);

    const enumLabels =
      track.enumLabels.length > 0
        ? [...track.enumLabels]
        : meta?.enumLabels && meta.enumLabels.length > 0
          ? [...meta.enumLabels]
          : info.kind === 'fsm'
            ? [...fsmStatesFallback]
            : [];

    const activeCycles =
      info.kind === 'proc' || info.kind === 'control'
        ? computeActiveCycles(track.cycleBinValues, track.firedCycles)
        : [];

    if (info.structParentPath && info.structMemberName) {
      let parentRow = loweredStructParents.get(info.structParentPath);
      if (!parentRow) {
        const parentId = `struct:${info.structParentPath}`;
        const parentShort =
          info.scopePath.length > 1 && info.structParentPath.startsWith(`${info.scopePath.slice(1).join('.')}.`)
            ? info.structParentPath.slice(info.scopePath.slice(1).join('.').length + 1)
            : info.structParentPath;
        parentRow = {
          id: parentId,
          rawName: info.structParentPath,
          logicalName: info.structParentPath,
          shortLabel: parentShort,
          scopePath: info.scopePath,
          groupLabel: info.scopePath.join('.'),
          kind: 'struct',
          width: 0,
          isSigned: false,
          defaultRadix: 'hex',
          enumLabels: [],
          cycleBinValues: Array.from({ length: waveform.numCycles }, () => ''),
          cycleStateNames: [],
          activeCycles: [],
          childRowIds: [],
          depth: 0,
          isCollapsible: true,
          loc: track.loc ?? meta?.loc,
          aliases: [info.structParentPath, parentShort],
        };
        loweredStructParents.set(info.structParentPath, parentRow);
        registerRow(parentRow, true);
      }

      const memberId = `sig:${info.logicalName}`;
      const memberRow: PresentedSignalRow = {
        id: memberId,
        rawName: track.rawName,
        logicalName: info.logicalName,
        shortLabel: info.shortLabel,
        scopePath: info.scopePath,
        groupLabel: info.scopePath.join('.'),
        kind: 'struct_member',
        width: track.width,
        isSigned: false,
        defaultRadix: defaultRadixForSignal('struct_member', track.width, enumLabels.length > 0),
        enumLabels,
        cycleBinValues: [...track.cycleBinValues],
        cycleStateNames: [...track.cycleStateNames],
        activeCycles,
        parentRowId: parentRow.id,
        childRowIds: [],
        depth: 1,
        isCollapsible: false,
        loc: track.loc ?? meta?.loc,
        aliases: info.aliases,
      };

      parentRow.width += memberRow.width;
      parentRow.childRowIds.push(memberRow.id);
      for (let c = 0; c < waveform.numCycles; c += 1) {
        parentRow.cycleBinValues[c] = `${parentRow.cycleBinValues[c] ?? ''}${memberRow.cycleBinValues[c] ?? '0'}`;
      }
      // Insert member immediately after its parent's existing children
      const parentIdx = rows.indexOf(parentRow);
      const insertIdx = parentIdx + parentRow.childRowIds.length;
      rows.splice(insertIdx, 0, memberRow);
      rowsById[memberRow.id] = memberRow;
      continue;
    }

    const rowId = `sig:${info.logicalName}`;
    const hasEnum = enumLabels.length > 0 || track.cycleStateNames.length > 0;
    const row: PresentedSignalRow = {
      id: rowId,
      rawName: track.rawName,
      logicalName: info.logicalName,
      shortLabel: info.shortLabel,
      scopePath: info.scopePath,
      groupLabel: info.scopePath.join('.'),
      kind: info.kind,
      width: track.width,
      isSigned: false,
      defaultRadix: defaultRadixForSignal(info.kind, track.width, hasEnum),
      enumLabels,
      cycleBinValues: [...track.cycleBinValues],
      cycleStateNames: [...track.cycleStateNames],
      activeCycles,
      ...(info.procName ? { procName: info.procName } : {}),
      ...(info.fsmName ? { fsmName: info.fsmName } : {}),
      childRowIds: [],
      depth: 0,
      isCollapsible: false,
      loc: track.loc ?? meta?.loc,
      aliases: info.aliases,
    };

    registerRow(row, true);

    // Expand packed vector signal if a matching `StructDescriptor` was provided
    const sliceDesc = findMatchingStructDescriptor(row, structDescriptors);
    if (sliceDesc && sliceDesc.members.length > 0) {
      row.kind = 'struct';
      row.isCollapsible = true;
      row.defaultRadix = 'hex';
      for (const field of sliceDesc.members) {
        const fieldW = Math.abs(field.msb - field.lsb) + 1;
        const fieldLogical = `${row.logicalName}.${field.name}`;
        const fieldId = `sig:${fieldLogical}`;
        const fieldEnums = field.enumLabels ? [...field.enumLabels] : [];
        const fieldRow: PresentedSignalRow = {
          id: fieldId,
          rawName: `${row.rawName}[${field.msb}:${field.lsb}]`,
          logicalName: fieldLogical,
          shortLabel: `.${field.name}`,
          scopePath: row.scopePath,
          groupLabel: row.groupLabel,
          kind: 'struct_member',
          width: fieldW,
          isSigned: Boolean(field.signed),
          defaultRadix: field.signed
            ? 'sdec'
            : defaultRadixForSignal('struct_member', fieldW, fieldEnums.length > 0),
          enumLabels: fieldEnums,
          cycleBinValues: row.cycleBinValues.map((bits) =>
            sliceFourStateBits(bits, row.width, field.msb, field.lsb),
          ),
          cycleStateNames: [],
          activeCycles: [],
          parentRowId: row.id,
          childRowIds: [],
          depth: 1,
          isCollapsible: false,
          loc: row.loc,
          aliases: [fieldLogical, `${row.shortLabel}.${field.name}`],
        };
        row.childRowIds.push(fieldId);
        registerRow(fieldRow, false);
      }
    }
  }

  return {
    waveform,
    rows,
    hiddenControlRows,
    rowsById,
    topLevelRowIds,
  };
}
