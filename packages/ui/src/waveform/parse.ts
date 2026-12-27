// SPDX-License-Identifier: Apache-2.0
import type {
  ParsedWaveform,
  RawWaveformTrack,
  SimWaveformJson,
  VerifyMemWriteJson,
  VerifySignalJson,
  VerifyViolatedPropertyJson,
  VerifyWaveformJson,
} from '../types.js';
import { normalizeFourStateBits } from './format.js';

export interface ParseWaveformOptions {
  violationIndex?: number;
  collapseHalfCycleClock?: boolean;
}

function inferNumCyclesFromTracks(tracks: Array<{ cycleBinValues: string[] }>): number {
  let maxLen = 0;
  for (const t of tracks) {
    maxLen = Math.max(maxLen, t.cycleBinValues.length);
  }
  return maxLen;
}

function padTrackValues(values: string[], width: number, numCycles: number): string[] {
  const out: string[] = [];
  let last = '0'.repeat(Math.max(1, width));
  for (let c = 0; c < numCycles; c += 1) {
    const cur = values[c];
    if (cur !== undefined) {
      last = normalizeFourStateBits(cur, width);
    }
    out.push(last);
  }
  return out;
}

export function parseSimWaveformJson(data: SimWaveformJson): ParsedWaveform {
  const rawTracks: RawWaveformTrack[] = (data.signals ?? []).map((sig) => {
    const width = Math.max(1, Math.trunc(sig.width ?? 1));
    const displayName = sig.display_name || sig.name;
    const localName = sig.local_name || displayName;
    const scopePath = sig.scope && sig.scope.length > 0 ? [...sig.scope] : [data.module || 'Top'];
    return {
      rawName: sig.name,
      displayName,
      localName,
      scopePath,
      kind: sig.kind ?? 'wire',
      width,
      isControl: Boolean(sig.is_control),
      controlKind: sig.control_kind ?? '',
      enumLabels: sig.fsm_enum ? [...sig.fsm_enum] : [],
      cycleBinValues: (sig.values_bin ?? []).map((v) => normalizeFourStateBits(v, width)),
      cycleStateNames: sig.state_names ? [...sig.state_names] : [],
      firedCycles: sig.fired_cycles ? [...sig.fired_cycles] : [],
    };
  });

  const explicitSamples =
    typeof data.num_samples === 'number' && Number.isFinite(data.num_samples)
      ? Math.max(0, Math.trunc(data.num_samples))
      : 0;
  const numCycles = Math.max(
    explicitSamples,
    inferNumCyclesFromTracks(rawTracks),
  );
  for (const t of rawTracks) {
    t.cycleBinValues = padTrackValues(t.cycleBinValues, t.width, numCycles);
  }

  const firedControlsByCycle: Record<number, string[]> = {};
  for (const ca of data.control_activity ?? []) {
    if (typeof ca.cycle === 'number' && Number.isInteger(ca.cycle) && ca.cycle >= 0) {
      firedControlsByCycle[ca.cycle] = [...(ca.fired_controls ?? [])];
    }
  }

  return {
    format: 'nsx-sim-json',
    moduleName: data.module || 'Top',
    numCycles,
    timestamps: Array.from({ length: numCycles }, (_, idx) => idx * 10),
    timescale: '1ns',
    clockName: data.clock?.name ?? 'm_clock',
    clockRisingEdge: (data.clock?.edge ?? 'rising') !== 'falling',
    resetName: data.reset?.name ?? 'p_reset',
    resetActiveHigh: (data.reset?.polarity ?? 'active-high') !== 'active-low',
    tracks: rawTracks,
    firedControlsByCycle,
    events: data.events ? [...data.events] : [],
  };
}

function buildVerifyMemWriteTracks(
  moduleName: string,
  memWrites: VerifyMemWriteJson[],
  numCycles: number,
  appendPostEdge: boolean,
  prop?: VerifyViolatedPropertyJson,
): RawWaveformTrack[] {
  if (memWrites.length === 0 || numCycles === 0) {
    return [];
  }
  const grouped = new Map<string, { mem: string; idx: number; addrW: number; dataW: number; byCycle: Map<number, VerifyMemWriteJson> }>();
  for (const mw of memWrites) {
    const key = `${mw.memory}::${mw.write_index}`;
    let entry = grouped.get(key);
    if (!entry) {
      entry = {
        mem: mw.memory,
        idx: mw.write_index,
        addrW: Math.max(1, mw.addr_width),
        dataW: Math.max(1, mw.data_width),
        byCycle: new Map(),
      };
      grouped.set(key, entry);
    }
    if (!entry.byCycle.has(mw.cycle)) {
      entry.byCycle.set(mw.cycle, mw);
    }
  }

  const out: RawWaveformTrack[] = [];
  for (const g of grouped.values()) {
    const prefix = `${g.mem}.wr${g.idx}`;
    const weVals: string[] = [];
    const addrVals: string[] = [];
    const dataVals: string[] = [];
    let firstLoc = undefined;
    for (let c = 0; c < numCycles; c += 1) {
      const ev = g.byCycle.get(c);
      if (ev?.loc && !firstLoc) firstLoc = ev.loc;
      weVals.push(ev ? '1' : '0');
      addrVals.push(ev ? normalizeFourStateBits(ev.addr_bin, g.addrW) : '0'.repeat(g.addrW));
      dataVals.push(ev ? normalizeFourStateBits(ev.data_bin, g.dataW) : '0'.repeat(g.dataW));
    }
    if (appendPostEdge) {
      weVals.push('0');
      addrVals.push(addrVals[addrVals.length - 1] ?? '0'.repeat(g.addrW));
      const isHazardTarget =
        prop &&
        (prop.kind === 'mem_write_hazard' || prop.kind === 'mem_out_of_bounds') &&
        (prop.target === g.mem || g.mem.endsWith(prop.target)) &&
        g.byCycle.has(prop.violation_cycle);
      dataVals.push(isHazardTarget ? 'x'.repeat(g.dataW) : (dataVals[dataVals.length - 1] ?? '0'.repeat(g.dataW)));
    }
    out.push(
      {
        rawName: `${prefix}.we`,
        displayName: `${prefix}.we`,
        localName: `wr${g.idx}.we`,
        scopePath: [moduleName],
        kind: 'mem',
        width: 1,
        isControl: false,
        controlKind: '',
        enumLabels: [],
        cycleBinValues: weVals,
        cycleStateNames: [],
        firedCycles: [],
        loc: firstLoc,
      },
      {
        rawName: `${prefix}.addr`,
        displayName: `${prefix}.addr`,
        localName: `wr${g.idx}.addr`,
        scopePath: [moduleName],
        kind: 'mem',
        width: g.addrW,
        isControl: false,
        controlKind: '',
        enumLabels: [],
        cycleBinValues: addrVals,
        cycleStateNames: [],
        firedCycles: [],
        loc: firstLoc,
      },
      {
        rawName: `${prefix}.data`,
        displayName: `${prefix}.data`,
        localName: `wr${g.idx}.data`,
        scopePath: [moduleName],
        kind: 'mem',
        width: g.dataW,
        isControl: false,
        controlKind: '',
        enumLabels: [],
        cycleBinValues: dataVals,
        cycleStateNames: [],
        firedCycles: [],
        loc: firstLoc,
      },
    );
  }
  return out;
}

export function parseVerifyWaveformJson(
  data: VerifyWaveformJson,
  options: ParseWaveformOptions = {},
): ParsedWaveform {
  const chosenViolation =
    options.violationIndex !== undefined && data.violations?.[options.violationIndex]
      ? data.violations[options.violationIndex]
      : undefined;

  const prop = chosenViolation?.property ?? data.violated_property ?? data.violations?.[0]?.property;
  const rawSignals: VerifySignalJson[] =
    chosenViolation?.signals ?? data.signals ?? data.violations?.[0]?.signals ?? [];
  const memWrites =
    chosenViolation?.memory_writes ?? data.memory_writes ?? data.violations?.[0]?.memory_writes ?? [];
  const clockMeta = chosenViolation?.clock ?? data.clock ?? data.violations?.[0]?.clock;
  const resetMeta = chosenViolation?.reset ?? data.reset ?? data.violations?.[0]?.reset;
  const rawDeclaredCycles = chosenViolation?.num_cycles ?? data.num_cycles ?? 0;
  const declaredCycles =
    typeof rawDeclaredCycles === 'number' && Number.isFinite(rawDeclaredCycles)
      ? Math.max(0, Math.trunc(rawDeclaredCycles))
      : 0;
  const baseCycles = Math.max(
    declaredCycles,
    rawSignals.reduce((m, s) => Math.max(m, s.values_bin?.length ?? 0), 0),
  );
  const hasPostEdge = rawSignals.some((s) => Boolean(s.post_edge_bin || s.post_edge_state));
  const totalCycles = hasPostEdge ? baseCycles + 1 : baseCycles;
  const moduleName = data.module || 'Top';
  const clockRising = (clockMeta?.edge ?? 'rising') !== 'falling';

  const tracks: RawWaveformTrack[] = rawSignals.map((sig) => {
    const width = Math.max(1, Math.trunc(sig.width ?? 1));
    const disp = sig.display_name || sig.name;
    const vals = padTrackValues(sig.values_bin ?? [], width, baseCycles);
    const states = sig.state_names ? [...sig.state_names] : [];

    if (
      prop?.kind === 'multi_driver_conflict' &&
      (sig.name === prop.target || disp === prop.target) &&
      (sig.kind === 'wire' || sig.kind === 'output' || sig.kind === 'inout') &&
      prop.violation_cycle < vals.length
    ) {
      vals[prop.violation_cycle] = 'x'.repeat(width);
    }

    if (hasPostEdge) {
      if (sig.kind === 'clock') {
        vals.push(clockRising ? '1' : '0');
      } else if (sig.post_edge_bin) {
        vals.push(normalizeFourStateBits(sig.post_edge_bin, width));
      } else {
        vals.push(vals[vals.length - 1] ?? '0'.repeat(width));
      }
      if (sig.kind === 'fsm') {
        states.push(sig.post_edge_state || states[states.length - 1] || '');
      }
    }

    return {
      rawName: sig.name,
      displayName: disp,
      localName: disp,
      scopePath: [moduleName],
      kind: sig.kind ?? 'wire',
      width,
      isControl: false,
      controlKind: '',
      enumLabels: [],
      cycleBinValues: vals,
      cycleStateNames: states,
      firedCycles: [],
    };
  });

  tracks.push(...buildVerifyMemWriteTracks(moduleName, memWrites, baseCycles, hasPostEdge, prop));

  const validViolationCycle =
    prop &&
    typeof prop.violation_cycle === 'number' &&
    Number.isInteger(prop.violation_cycle) &&
    prop.violation_cycle >= 0
      ? prop.violation_cycle
      : undefined;

  return {
    format: 'nsx-verify-json',
    moduleName,
    numCycles: totalCycles,
    timestamps: Array.from({ length: totalCycles }, (_, idx) => idx * 10),
    timescale: '1ns',
    clockName: clockMeta?.name ?? 'm_clock',
    clockRisingEdge: clockRising,
    resetName: resetMeta?.name ?? 'p_reset',
    resetActiveHigh: (resetMeta?.polarity ?? 'active-high') !== 'active-low',
    ...(prop
      ? {
          ...(validViolationCycle !== undefined ? { violationCycle: validViolationCycle } : {}),
          violatedProperty: prop,
        }
      : {}),
    tracks,
    firedControlsByCycle: {},
    events: [],
  };
}

interface VcdVarDef {
  idCode: string;
  varType: string;
  width: number;
  name: string;
  scopePath: string[];
  isClock: boolean;
}

interface VcdStepRecord {
  timestamp: number;
  changes: Map<string, string>;
  stringChanges: Map<string, string>;
}

function classifyVcdVarKind(v: VcdVarDef): string {
  const lower = v.name.toLowerCase();
  if (lower === 'm_clock' || lower === 'clk' || lower === 'clock') {
    return 'clock';
  }
  if (lower === 'p_reset' || lower === 'rst' || lower === 'reset' || lower === 'rst_n') {
    return 'reset';
  }
  if (v.varType === 'reg') {
    return 'reg';
  }
  return 'wire';
}

function parseVcdHeaderSection(headerText: string): {
  timescale: string;
  moduleName: string;
  vars: VcdVarDef[];
} {
  let timescale = '1ns';
  const scopeStack: string[] = [];
  let topModule = 'Top';
  const vars: VcdVarDef[] = [];

  const cmdRegex = /\$(date|version|comment|timescale|scope|upscope|var|enddefinitions)\b([\s\S]*?)\$end\b/g;
  let match: RegExpExecArray | null;
  while ((match = cmdRegex.exec(headerText)) !== null) {
    const cmd = match[1]!;
    const body = match[2]!.trim();
    if (cmd === 'timescale') {
      timescale = body.replace(/\s+/g, '');
    } else if (cmd === 'scope') {
      const parts = body.split(/\s+/);
      const scopeName = parts[1] ?? parts[0] ?? 'scope';
      scopeStack.push(scopeName);
      if (scopeStack.length === 1) {
        topModule = scopeName;
      }
    } else if (cmd === 'upscope') {
      scopeStack.pop();
    } else if (cmd === 'var') {
      const tokens = body.split(/\s+/).filter(Boolean);
      if (tokens.length >= 4) {
        const varType = tokens[0]!;
        const width = Math.max(1, parseInt(tokens[1]!, 10) || 1);
        const idCode = tokens[2]!;
        let refName = tokens[3]!;
        if (tokens.length >= 5 && !tokens[4]!.startsWith('[')) {
          refName = tokens[3]!;
        }
        const strippedName = refName.replace(/\[\d+(?::\d+)?\]$/, '');
        const lower = strippedName.toLowerCase();
        vars.push({
          idCode,
          varType,
          width,
          name: strippedName,
          scopePath: scopeStack.length > 0 ? [...scopeStack] : [topModule],
          isClock: lower === 'm_clock' || lower === 'clk' || lower === 'clock',
        });
      }
    }
  }

  return { timescale, moduleName: topModule, vars };
}

function parseVcdBodySteps(bodyText: string): VcdStepRecord[] {
  const cleaned = bodyText.replace(/\$comment\b[\s\S]*?\$end\b/g, '');
  const tokens = cleaned.split(/\s+/).filter(Boolean);
  const steps: VcdStepRecord[] = [];
  let current: VcdStepRecord | null = null;

  const ensureCurrent = (): VcdStepRecord => {
    if (!current) {
      current = { timestamp: 0, changes: new Map(), stringChanges: new Map() };
      steps.push(current);
    }
    return current;
  };

  const vcdKeywordRe = /^\$(?:dumpvars|dumpon|dumpoff|dumpall|end)$/;
  const vcdTimestampRe = /^#\d+$/;

  for (let i = 0; i < tokens.length; i += 1) {
    const tok = tokens[i]!;
    if (vcdKeywordRe.test(tok)) {
      continue;
    }
    if (vcdTimestampRe.test(tok)) {
      const ts = parseInt(tok.slice(1), 10);
      const safeTs = Number.isFinite(ts) ? ts : 0;
      if (current && current.timestamp === safeTs) {
        continue;
      }
      current = { timestamp: safeTs, changes: new Map(), stringChanges: new Map() };
      steps.push(current);
      continue;
    }

    const head = tok[0]!;
    if (head === '0' || head === '1' || head === 'x' || head === 'X' || head === 'z' || head === 'Z') {
      const code = tok.slice(1);
      if (code) {
        ensureCurrent().changes.set(code, head.toLowerCase());
      }
      continue;
    }

    if (head === 'b' || head === 'B') {
      const bits = tok.slice(1);
      const code = tokens[i + 1];
      if (code && !vcdKeywordRe.test(code)) {
        ensureCurrent().changes.set(code, bits);
        i += 1;
      }
      continue;
    }

    if (head === 's' || head === 'S') {
      const label = tok.slice(1);
      const code = tokens[i + 1];
      if (code && !vcdKeywordRe.test(code)) {
        ensureCurrent().stringChanges.set(code, label);
        i += 1;
      }
      continue;
    }

    if (head === 'r' || head === 'R') {
      const code = tokens[i + 1];
      if (code && !vcdKeywordRe.test(code)) {
        i += 1;
      }
    }
  }

  // Drop trailing empty timestamp markers (e.g. `#20` after final half-cycle fall in Verify VCD)
  while (
    steps.length > 1 &&
    steps[steps.length - 1]!.changes.size === 0 &&
    steps[steps.length - 1]!.stringChanges.size === 0
  ) {
    steps.pop();
  }

  return steps;
}

function inferVcdClockPolarities(
  vars: readonly VcdVarDef[],
  clockCodes: Set<string>,
  rawSteps: readonly VcdStepRecord[],
): {
  activeValByClockCode: Map<string, '0' | '1'>;
  idleValByClockCode: Map<string, '0' | '1'>;
} {
  const activeValByClockCode = new Map<string, '0' | '1'>();
  const idleValByClockCode = new Map<string, '0' | '1'>();

  for (const v of vars) {
    if (!v.isClock) continue;
    let activeOneHits = 0;
    let activeZeroHits = 0;
    for (let idx = 1; idx < rawSteps.length; idx += 1) {
      const step = rawSteps[idx]!;
      const clkVal = step.changes.get(v.idCode);
      if (clkVal !== '0' && clkVal !== '1') continue;
      const hasNonClockChange =
        step.stringChanges.size > 0 ||
        [...step.changes.keys()].some((code) => !clockCodes.has(code));
      if (hasNonClockChange) {
        if (clkVal === '1') {
          activeOneHits += 1;
        } else {
          activeZeroHits += 1;
        }
      }
    }

    let activeVal: '0' | '1';
    if (activeZeroHits > activeOneHits) {
      activeVal = '0';
    } else if (activeOneHits > activeZeroHits) {
      activeVal = '1';
    } else {
      const initVal = rawSteps[0]?.changes.get(v.idCode);
      activeVal = initVal === '0' ? '0' : '1';
    }
    activeValByClockCode.set(v.idCode, activeVal);
    idleValByClockCode.set(v.idCode, activeVal === '0' ? '1' : '0');
  }

  return { activeValByClockCode, idleValByClockCode };
}

export function parseVcdWaveform(
  vcdText: string,
  options: ParseWaveformOptions = {},
): ParsedWaveform {
  const endDefMarker = '$enddefinitions';
  const endDefPos = vcdText.indexOf(endDefMarker);
  let headerPart = vcdText;
  let bodyPart = '';
  if (endDefPos >= 0) {
    const afterEnd = vcdText.indexOf('$end', endDefPos + endDefMarker.length);
    const splitAt = afterEnd >= 0 ? afterEnd + 4 : endDefPos + endDefMarker.length;
    headerPart = vcdText.slice(0, splitAt);
    bodyPart = vcdText.slice(splitAt);
  }

  const { timescale, moduleName, vars } = parseVcdHeaderSection(headerPart);
  const rawSteps = parseVcdBodySteps(bodyPart);
  const collapseHalfCycle = options.collapseHalfCycleClock !== false;

  const clockCodes = new Set(vars.filter((v) => v.isClock).map((v) => v.idCode));
  const { activeValByClockCode, idleValByClockCode } = inferVcdClockPolarities(
    vars,
    clockCodes,
    rawSteps,
  );
  const filteredSteps = collapseHalfCycle && clockCodes.size > 0
    ? rawSteps.filter((step, idx) => {
        if (idx === 0) return true;
        if (step.stringChanges.size > 0) return true;
        if (step.changes.size === 0) return false;
        const onlyClockIdle = [...step.changes.entries()].every(
          ([code, val]) => clockCodes.has(code) && val === idleValByClockCode.get(code),
        );
        return !onlyClockIdle;
      })
    : rawSteps;

  const steps = filteredSteps.length > 0 ? filteredSteps : [{ timestamp: 0, changes: new Map(), stringChanges: new Map() }];
  const timestamps = steps.map((s) => s.timestamp);

  // Separate `<sig>_state` VCD string tracks so they attach cleanly onto `<sig>`
  const stringVarsByKey = new Map<string, VcdVarDef>();
  const primaryVars: VcdVarDef[] = [];
  for (const v of vars) {
    if (v.varType === 'string' && v.name.endsWith('_state')) {
      const baseName = v.name.slice(0, -6);
      const scopeKey = `${v.scopePath.join('/')}::${baseName}`;
      stringVarsByKey.set(scopeKey, v);
    } else {
      primaryVars.push(v);
    }
  }

  const curBinByCode = new Map<string, string>();
  const curStrByCode = new Map<string, string>();
  const binHistoryByVar: string[][] = primaryVars.map(() => []);
  const strHistoryByVar: string[][] = primaryVars.map(() => []);

  for (const step of steps) {
    for (const [code, val] of step.changes.entries()) {
      curBinByCode.set(code, val);
    }
    for (const [code, str] of step.stringChanges.entries()) {
      curStrByCode.set(code, str);
    }
    primaryVars.forEach((v, idx) => {
      const rawVal = curBinByCode.get(v.idCode) ?? 'x';
      binHistoryByVar[idx]!.push(normalizeFourStateBits(rawVal, v.width));
      const scopeKey = `${v.scopePath.join('/')}::${v.name}`;
      const pairedStrVar = stringVarsByKey.get(scopeKey);
      if (pairedStrVar) {
        strHistoryByVar[idx]!.push(curStrByCode.get(pairedStrVar.idCode) ?? '');
      }
    });
  }

  const tracks: RawWaveformTrack[] = primaryVars.map((v, idx) => {
    const scopeKey = `${v.scopePath.join('/')}::${v.name}`;
    const hasStateTrack = stringVarsByKey.has(scopeKey);
    const stateHist = strHistoryByVar[idx]!;
    const subScopes = v.scopePath.slice(1);
    const displayName = subScopes.length > 0 ? `${subScopes.join('.')}.${v.name}` : v.name;
    const uniqueStates = [...new Set(stateHist.filter((s) => s && s !== 'X'))];

    return {
      rawName: subScopes.length > 0 ? `${subScopes.join('__')}__${v.name}` : v.name,
      displayName,
      localName: v.name,
      scopePath: v.scopePath,
      kind: hasStateTrack ? 'fsm' : classifyVcdVarKind(v),
      width: v.width,
      isControl: false,
      controlKind: '',
      enumLabels: uniqueStates,
      cycleBinValues: binHistoryByVar[idx]!,
      cycleStateNames: hasStateTrack ? stateHist : [],
      firedCycles: [],
    };
  });

  const primaryClockVar = primaryVars.find((v) => v.isClock);
  const clkTrack = tracks.find((t) => t.kind === 'clock');
  const rstTrack = tracks.find((t) => t.kind === 'reset');
  const clockRisingEdge = primaryClockVar
    ? activeValByClockCode.get(primaryClockVar.idCode) !== '0'
    : true;

  return {
    format: 'vcd',
    samplingMode: collapseHalfCycle ? 'cycle' : 'edge',
    moduleName,
    numCycles: steps.length,
    timestamps,
    timescale,
    clockName: clkTrack?.localName ?? 'm_clock',
    clockRisingEdge,
    resetName: rstTrack?.localName ?? 'p_reset',
    resetActiveHigh: true,
    tracks,
    firedControlsByCycle: {},
    events: [],
  };
}

function validateParsedWaveform(candidate: Record<string, unknown>): ParsedWaveform {
  const fmt = candidate['format'];
  if (fmt !== 'nsx-sim-json' && fmt !== 'nsx-verify-json' && fmt !== 'vcd') {
    throw new TypeError('Invalid ParsedWaveform: unsupported format');
  }
  const numCycles = candidate['numCycles'];
  if (typeof numCycles !== 'number' || !Number.isInteger(numCycles) || numCycles < 0) {
    throw new TypeError('Invalid ParsedWaveform: numCycles must be a finite non-negative integer');
  }
  const rawTimestamps = candidate['timestamps'];
  if (
    rawTimestamps !== undefined &&
    (!Array.isArray(rawTimestamps) ||
      !rawTimestamps.every((ts) => typeof ts === 'number' && Number.isFinite(ts)))
  ) {
    throw new TypeError('Invalid ParsedWaveform: timestamps must be an array of finite numbers');
  }
  const violationCycle = candidate['violationCycle'];
  if (
    violationCycle !== undefined &&
    (typeof violationCycle !== 'number' ||
      !Number.isInteger(violationCycle) ||
      violationCycle < 0)
  ) {
    throw new TypeError(
      'Invalid ParsedWaveform: violationCycle must be a finite non-negative integer',
    );
  }
  const samplingMode = candidate['samplingMode'];
  if (samplingMode !== undefined && samplingMode !== 'cycle' && samplingMode !== 'edge') {
    throw new TypeError('Invalid ParsedWaveform: invalid samplingMode');
  }
  const tracks = candidate['tracks'];
  if (
    !Array.isArray(tracks) ||
    !tracks.every(
      (t) =>
        typeof t === 'object' &&
        t !== null &&
        typeof (t as RawWaveformTrack).rawName === 'string' &&
        typeof (t as RawWaveformTrack).width === 'number' &&
        Number.isFinite((t as RawWaveformTrack).width) &&
        Array.isArray((t as RawWaveformTrack).cycleBinValues),
    )
  ) {
    throw new TypeError('Invalid ParsedWaveform: tracks must be an array of valid track objects');
  }
  const wf = candidate as unknown as ParsedWaveform;
  if (rawTimestamps === undefined) {
    return {
      ...wf,
      timestamps: Array.from({ length: numCycles }, (_, idx) => idx * 10),
    };
  }
  return wf;
}

export function parseWaveform(
  input: string | SimWaveformJson | VerifyWaveformJson | ParsedWaveform,
  options: ParseWaveformOptions = {},
): ParsedWaveform {
  if (typeof input === 'object' && input !== null && 'tracks' in input && 'format' in input) {
    return validateParsedWaveform(input as unknown as Record<string, unknown>);
  }

  if (typeof input === 'string') {
    const trimmed = input.trim();
    if (!trimmed.startsWith('{')) {
      return parseVcdWaveform(input, options);
    }
    const parsedJson = JSON.parse(trimmed) as SimWaveformJson | VerifyWaveformJson;
    return parseWaveform(parsedJson, options);
  }

  if (
    'overall_status' in input ||
    'violations' in input ||
    'violated_property' in input ||
    ('num_cycles' in input && !('num_samples' in input))
  ) {
    return parseVerifyWaveformJson(input as VerifyWaveformJson, options);
  }

  return parseSimWaveformJson(input as SimWaveformJson);
}
