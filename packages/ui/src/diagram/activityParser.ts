// SPDX-License-Identifier: Apache-2.0
import type { SourceLocation } from '../types.js';

export interface ActivitySourceFile {
  path: string;
  content: string;
}

export type ActivityLeafKind = 'comb' | 'reg' | 'call';

export interface ActivityLeafItem {
  kind: ActivityLeafKind;
  text: string;
  symbols: string[];
  loc: SourceLocation;
}

export interface ActivityBranchArm {
  guard: string;
  symbols: string[];
  loc: SourceLocation;
  body: ActivityStmtNode[];
}

export type ActivityStmtNode =
  | {
      type: 'basic_block';
      leafKind: ActivityLeafKind;
      items: ActivityLeafItem[];
      symbols: string[];
      loc: SourceLocation;
    }
  | {
      type: 'decision';
      mode: 'if' | 'alt';
      arms: ActivityBranchArm[];
      elseBody: ActivityStmtNode[];
      loc: SourceLocation;
    }
  | {
      type: 'any_parallel';
      arms: ActivityBranchArm[];
      elseBody: ActivityStmtNode[];
      loc: SourceLocation;
    }
  | {
      type: 'seq_chain';
      stages: Array<{ label: string; body: ActivityStmtNode[]; loc: SourceLocation }>;
      loc: SourceLocation;
    };

export type ActivityLaneKind = 'comb' | 'branch' | 'func' | 'state' | 'proc' | 'init';

export interface ActivityLaneAst {
  id: string;
  laneKind: ActivityLaneKind;
  title: string;
  triggerName: string;
  isInitial: boolean;
  symbols: string[];
  loc: SourceLocation;
  body: ActivityStmtNode[];
}

export interface ParsedModuleActivity {
  moduleName: string;
  isSimulation: boolean;
  loc: SourceLocation;
  lanes: ActivityLaneAst[];
}

const NSX_KEYWORDS = new Set([
  'declare',
  'module',
  'interface',
  'simulation',
  'input',
  'output',
  'inout',
  'func_in',
  'func_out',
  'func_self',
  'func',
  'return',
  'reg',
  'wire',
  'mem',
  'integer',
  'variable',
  'genvar',
  'param_int',
  'param_str',
  'struct',
  'state_name',
  'first_state',
  'state',
  'goto',
  'proc_name',
  'proc',
  'seq',
  'label_name',
  'label',
  'generate',
  'invoke',
  'finish',
  'if',
  'else',
  'alt',
  'any',
  'while',
  'for',
  'signed',
  '_init',
  '_delay',
  '_display',
  '_write',
  '_monitor',
  '_finish',
  '_stop',
  '_assert',
  '_readmemh',
  '_readmemb',
  '_time',
  '_random',
]);

const PREPROCESSOR_LINE_RE =
  /^[ \t]*#\s*(?:include|define|undef|ifdef|ifndef|if|elif|else|endif|pragma|line|error|warning)\b/;

interface SourceCursor {
  readonly file: string;
  readonly raw: string;
  readonly clean: string;
  readonly lineOffsets: number[];
  pos: number;
}

interface ModuleMeta {
  funcSigs: Map<string, string>;
  procSigs: Map<string, string>;
  states: string[];
  firstState: string;
  isSimulation: boolean;
}

function blankSpanPreservingNewlines(raw: string, out: string[], start: number, end: number): void {
  for (let i = start; i < end; i += 1) {
    out[i] = raw.charCodeAt(i) === 10 ? '\n' : ' ';
  }
}

function scanStringEnd(raw: string, start: number): number {
  let i = start + 1;
  while (i < raw.length && raw[i] !== '"') {
    i += raw[i] === '\\' && i + 1 < raw.length ? 2 : 1;
  }
  return i < raw.length ? i + 1 : raw.length;
}

function scanLineEnd(raw: string, start: number): number {
  const nl = raw.indexOf('\n', start);
  return nl >= 0 ? nl : raw.length;
}

function scanBlockCommentEnd(raw: string, start: number): number {
  const endIdx = raw.indexOf('*/', start + 2);
  return endIdx >= 0 ? endIdx + 2 : raw.length;
}

function stripCommentsAndDirectives(raw: string): string {
  const len = raw.length;
  const out = new Array<string>(len);
  let i = 0;
  let atLineStart = true;

  while (i < len) {
    if (atLineStart && PREPROCESSOR_LINE_RE.test(raw.slice(i, Math.min(len, i + 64)))) {
      const end = scanLineEnd(raw, i);
      blankSpanPreservingNewlines(raw, out, i, end);
      i = end;
      atLineStart = false;
      continue;
    }

    const ch = raw[i]!;
    const next = raw[i + 1];
    if (ch === '"') {
      const end = scanStringEnd(raw, i);
      blankSpanPreservingNewlines(raw, out, i, end);
      i = end;
      atLineStart = false;
    } else if (ch === '/' && next === '/') {
      const end = scanLineEnd(raw, i);
      blankSpanPreservingNewlines(raw, out, i, end);
      i = end;
      atLineStart = false;
    } else if (ch === '/' && next === '*') {
      const end = scanBlockCommentEnd(raw, i);
      blankSpanPreservingNewlines(raw, out, i, end);
      i = end;
      atLineStart = false;
    } else {
      out[i] = ch;
      atLineStart = ch === '\n';
      i += 1;
    }
  }
  return out.join('');
}

function buildLineOffsets(text: string): number[] {
  const offsets = [0];
  for (let i = 0; i < text.length; i += 1) {
    if (text.charCodeAt(i) === 10) {
      offsets.push(i + 1);
    }
  }
  return offsets;
}

function offsetToLoc(cur: SourceCursor, startOffset: number, endOffset?: number): SourceLocation {
  const findLineCol = (off: number): { line: number; col: number } => {
    const clamped = Math.max(0, Math.min(cur.clean.length, off));
    let lo = 0;
    let hi = cur.lineOffsets.length - 1;
    while (lo <= hi) {
      const mid = (lo + hi) >> 1;
      if ((cur.lineOffsets[mid] ?? 0) <= clamped) lo = mid + 1;
      else hi = mid - 1;
    }
    const lineIdx = Math.max(0, hi);
    return {
      line: lineIdx + 1,
      col: clamped - (cur.lineOffsets[lineIdx] ?? 0) + 1,
    };
  };
  const s = findLineCol(startOffset);
  if (endOffset !== undefined && endOffset > startOffset) {
    const e = findLineCol(endOffset);
    return { file: cur.file, line: s.line, column: s.col, endLine: e.line, endColumn: e.col };
  }
  return { file: cur.file, line: s.line, column: s.col };
}

function extractIdentifiers(expr: string): string[] {
  const cleaned = expr
    .replace(/\d+'[sS]?[bBdDhHoO][0-9a-fA-FxXzZ_]+/g, ' ')
    .replace(/\b0[bB][01xXzZ_]+\b|\b0[xX][0-9a-fA-FxXzZ_]+\b/g, ' ');
  const matches = cleaned.match(/[A-Za-z_][A-Za-z0-9_.]*/g) ?? [];
  const out = new Set<string>();
  for (const rawTok of matches) {
    const base = rawTok.split('.')[0] ?? rawTok;
    if (!NSX_KEYWORDS.has(rawTok) && !NSX_KEYWORDS.has(base)) {
      out.add(rawTok);
      if (base !== rawTok) out.add(base);
    }
  }
  return [...out];
}

function compactWhitespace(text: string): string {
  return text.replace(/\s+/g, ' ').trim();
}

function skipWs(cur: SourceCursor, endLimit: number): void {
  while (cur.pos < endLimit && /\s/.test(cur.clean[cur.pos]!)) {
    cur.pos += 1;
  }
}

function findMatchingDelim(
  text: string,
  openPos: number,
  openCh: string,
  closeCh: string,
  endLimit = text.length,
): number {
  const limit = Math.min(text.length, endLimit);
  let depth = 0;
  let braceDepth = 0;
  const trackBraces = openCh === '(';
  for (let i = openPos; i < limit; i += 1) {
    const c = text[i];
    if (trackBraces) {
      if (c === '{') {
        braceDepth += 1;
        continue;
      }
      if (c === '}') {
        if (braceDepth === 0) return Math.max(openPos, i - 1);
        braceDepth -= 1;
        continue;
      }
    }
    if (c === openCh) depth += 1;
    else if (c === closeCh) {
      depth -= 1;
      if (depth === 0) return i;
    }
  }
  return Math.max(openPos, limit - 1);
}

function readWordAt(text: string, pos: number): { word: string; nextPos: number } | null {
  const slice = text.slice(pos);
  const m = /^[A-Za-z_][A-Za-z0-9_.]*/.exec(slice);
  if (!m) return null;
  return { word: m[0], nextPos: pos + m[0].length };
}

function readUntilSemicolon(cur: SourceCursor, endLimit: number): { start: number; end: number; text: string } {
  const start = cur.pos;
  let paren = 0;
  let brace = 0;
  while (cur.pos < endLimit) {
    const c = cur.clean[cur.pos]!;
    if (c === '(') paren += 1;
    else if (c === ')') paren = Math.max(0, paren - 1);
    else if (c === '{') brace += 1;
    else if (c === '}') {
      if (brace === 0) {
        if (cur.pos === start) cur.pos += 1;
        break;
      }
      brace -= 1;
    } else if (c === ';' && paren === 0 && brace === 0) {
      const end = cur.pos;
      cur.pos += 1;
      return { start, end, text: compactWhitespace(cur.raw.slice(start, end)) };
    }
    cur.pos += 1;
  }
  const end = cur.pos;
  return { start, end, text: compactWhitespace(cur.raw.slice(start, end)) };
}

function splitTopLevelCommas(raw: string): string[] {
  const parts: string[] = [];
  let paren = 0;
  let bracket = 0;
  let start = 0;
  for (let i = 0; i < raw.length; i += 1) {
    const c = raw[i]!;
    if (c === '(') paren += 1;
    else if (c === ')') paren = Math.max(0, paren - 1);
    else if (c === '[') bracket += 1;
    else if (c === ']') bracket = Math.max(0, bracket - 1);
    else if (c === ',' && paren === 0 && bracket === 0) {
      parts.push(raw.slice(start, i));
      start = i + 1;
    }
  }
  parts.push(raw.slice(start));
  return parts;
}

function hasTopLevelCombAssign(stmtText: string): boolean {
  let paren = 0;
  let bracket = 0;
  let inStr = false;
  for (let i = 0; i < stmtText.length; i += 1) {
    const ch = stmtText[i]!;
    if (inStr) {
      if (ch === '\\') i += 1;
      else if (ch === '"') inStr = false;
      continue;
    }
    if (ch === '"') inStr = true;
    else if (ch === '(') paren += 1;
    else if (ch === ')') paren = Math.max(0, paren - 1);
    else if (ch === '[') bracket += 1;
    else if (ch === ']') bracket = Math.max(0, bracket - 1);
    else if (ch === '=' && paren === 0 && bracket === 0) {
      const prev = stmtText[i - 1];
      const next = stmtText[i + 1];
      if (prev !== ':' && prev !== '!' && prev !== '<' && prev !== '>' && prev !== '=' && next !== '=') {
        return true;
      }
    }
  }
  return false;
}

function isPureSubmoduleInstantiation(stmtText: string): boolean {
  const m = /^([A-Za-z_][A-Za-z0-9_]*)\s+([A-Za-z_][A-Za-z0-9_]*)(?:\s*\[[^\]]+\])?(?:\s*\([\s\S]*\))?$/.exec(
    stmtText,
  );
  if (!m) return false;
  return !NSX_KEYWORDS.has(m[1]!);
}

function scanDeclarationsInFiles(files: readonly ActivitySourceFile[]): Map<string, ModuleMeta> {
  const metaByMod = new Map<string, ModuleMeta>();
  const ensure = (name: string): ModuleMeta => {
    let m = metaByMod.get(name);
    if (!m) {
      m = { funcSigs: new Map(), procSigs: new Map(), states: [], firstState: '', isSimulation: false };
      metaByMod.set(name, m);
    }
    return m;
  };

  for (const f of files) {
    const clean = stripCommentsAndDirectives(f.content);
    const declRe = /\bdeclare\s+([A-Za-z_][A-Za-z0-9_]*)\s*(simulation\b)?[^{]*\{/g;
    let dm: RegExpExecArray | null;
    while ((dm = declRe.exec(clean)) !== null) {
      const modName = dm[1]!;
      const meta = ensure(modName);
      if (dm[2]) meta.isSimulation = true;
      const openIdx = clean.indexOf('{', dm.index);
      const closeIdx = findMatchingDelim(clean, openIdx, '{', '}');
      const body = clean.slice(openIdx + 1, closeIdx);
      const fnRe = /\bfunc_in\s+([A-Za-z_][A-Za-z0-9_]*)(\s*\([^;)]*\))?/g;
      let fm: RegExpExecArray | null;
      while ((fm = fnRe.exec(body)) !== null) {
        const fnName = fm[1]!;
        const args = fm[2] ? compactWhitespace(fm[2]) : '';
        meta.funcSigs.set(fnName, `${fnName}${args}`);
      }
    }
  }
  return metaByMod;
}

function recordDeclarationMeta(stmtText: string, meta: ModuleMeta, isTopModuleScope: boolean): boolean {
  const firstStateMatch = /^first_state\s+([A-Za-z_][A-Za-z0-9_]*)$/.exec(stmtText);
  if (firstStateMatch) {
    if (isTopModuleScope) meta.firstState = firstStateMatch[1]!;
    return true;
  }
  const stateNameMatch = /^state_name\s+(.+)$/.exec(stmtText);
  if (stateNameMatch) {
    if (isTopModuleScope) {
      for (const part of splitTopLevelCommas(stateNameMatch[1]!)) {
        const st = part.trim();
        if (st && !meta.states.includes(st)) meta.states.push(st);
      }
    }
    return true;
  }
  const procNameMatch = /^proc_name\s+(.+)$/.exec(stmtText);
  if (procNameMatch) {
    for (const part of splitTopLevelCommas(procNameMatch[1]!)) {
      const pm = /^([A-Za-z_][A-Za-z0-9_]*)\s*(\([^)]*\))?/.exec(part.trim());
      if (pm?.[1]) {
        meta.procSigs.set(pm[1], `${pm[1]}${pm[2] ? compactWhitespace(pm[2]) : ''}`);
      }
    }
    return true;
  }
  const funcSelfMatch = /^func_self\s+([A-Za-z_][A-Za-z0-9_]*)(\s*\([^)]*\))?/.exec(stmtText);
  if (funcSelfMatch?.[1]) {
    const args = funcSelfMatch[2] ? compactWhitespace(funcSelfMatch[2]) : '';
    meta.funcSigs.set(funcSelfMatch[1], `${funcSelfMatch[1]}${args}`);
    return true;
  }
  return false;
}

function classifyLeafStatement(
  stmtText: string,
  loc: SourceLocation,
  meta: ModuleMeta,
  isTopModuleScope: boolean,
): ActivityLeafItem | null {
  if (!stmtText) return null;
  if (recordDeclarationMeta(stmtText, meta, isTopModuleScope)) return null;

  if (
    /^(?:reg|mem|integer|variable|genvar|param_int|param_str|label_name|struct|func_self|func_in|func_out|input|output|inout)\b/.test(
      stmtText,
    ) ||
    /^[A-Za-z_][A-Za-z0-9_]*\s+(?:reg|mem|variable)\b/.test(stmtText)
  ) {
    return null;
  }

  const inlineWireMatch = /^(?:[A-Za-z_][A-Za-z0-9_]*\s+)?wire\s+(?:signed\s+)?([A-Za-z_][A-Za-z0-9_]*)(?:\s*\[[^\]]+\])?\s*=\s*(.+)$/.exec(
    stmtText,
  );
  if (inlineWireMatch) {
    const cleanAssign = `${inlineWireMatch[1]} = ${inlineWireMatch[2]}`;
    return { kind: 'comb', text: cleanAssign, symbols: extractIdentifiers(cleanAssign), loc };
  }
  if (/^(?:[A-Za-z_][A-Za-z0-9_]*\s+)?wire\b/.test(stmtText)) return null;

  if (stmtText.includes(':=')) {
    return { kind: 'reg', text: stmtText, symbols: extractIdentifiers(stmtText), loc };
  }
  if (isPureSubmoduleInstantiation(stmtText)) return null;
  if (/^(?:goto|invoke|finish|return|_finish|_stop|_delay|_display|_write|_monitor|_assert)\b/.test(stmtText)) {
    return { kind: 'call', text: stmtText, symbols: extractIdentifiers(stmtText), loc };
  }
  if (hasTopLevelCombAssign(stmtText)) {
    return { kind: 'comb', text: stmtText, symbols: extractIdentifiers(stmtText), loc };
  }
  return { kind: 'call', text: stmtText, symbols: extractIdentifiers(stmtText), loc };
}

function appendLeafToNodes(nodes: ActivityStmtNode[], leaf: ActivityLeafItem): void {
  const prev = nodes[nodes.length - 1];
  const prevEndLine = prev ? (prev.loc.endLine ?? prev.loc.line) : -1;
  const isAdjacentLine = prev !== undefined && prev.loc.file === leaf.loc.file && leaf.loc.line <= prevEndLine + 1;
  if (
    prev &&
    prev.type === 'basic_block' &&
    prev.leafKind === leaf.kind &&
    leaf.kind !== 'call' &&
    isAdjacentLine &&
    prev.items.length < 4
  ) {
    prev.items.push(leaf);
    for (const s of leaf.symbols) {
      if (!prev.symbols.includes(s)) prev.symbols.push(s);
    }
    prev.loc = {
      ...prev.loc,
      endLine: leaf.loc.endLine ?? leaf.loc.line,
      ...(leaf.loc.endColumn ? { endColumn: leaf.loc.endColumn } : {}),
    };
    return;
  }
  nodes.push({
    type: 'basic_block',
    leafKind: leaf.kind,
    items: [leaf],
    symbols: [...leaf.symbols],
    loc: { ...leaf.loc },
  });
}

function parseSingleOrBlockBody(
  cur: SourceCursor,
  endLimit: number,
  meta: ModuleMeta,
  isTopModuleScope = false,
): ActivityStmtNode[] {
  skipWs(cur, endLimit);
  if (cur.pos < endLimit && cur.clean[cur.pos] === '{') {
    const closeBrace = findMatchingDelim(cur.clean, cur.pos, '{', '}', endLimit);
    cur.pos += 1;
    const inner = parseStmtList(cur, closeBrace, meta, isTopModuleScope);
    cur.pos = Math.min(endLimit, closeBrace + 1);
    return inner;
  }
  return parseNextStmts(cur, endLimit, meta, isTopModuleScope);
}

function parseIfChain(
  cur: SourceCursor,
  endLimit: number,
  meta: ModuleMeta,
  isTopModuleScope = false,
): ActivityStmtNode {
  const startOff = cur.pos;
  const arms: ActivityBranchArm[] = [];
  let elseBody: ActivityStmtNode[] = [];

  while (cur.pos < endLimit) {
    const iterStart = cur.pos;
    const kw = readWordAt(cur.clean, cur.pos);
    if (!kw || kw.word !== 'if') break;
    cur.pos = kw.nextPos;
    skipWs(cur, endLimit);
    let guard = 'cond';
    let guardEnd = cur.pos;
    if (cur.pos < endLimit && cur.clean[cur.pos] === '(') {
      const closeParen = findMatchingDelim(cur.clean, cur.pos, '(', ')', endLimit);
      guard = compactWhitespace(cur.raw.slice(cur.pos + 1, closeParen));
      guardEnd = closeParen;
      cur.pos = Math.min(endLimit, closeParen + 1);
    }
    const armLoc = offsetToLoc(cur, iterStart, guardEnd);
    const body = parseSingleOrBlockBody(cur, endLimit, meta, isTopModuleScope);
    arms.push({ guard, symbols: extractIdentifiers(guard), loc: armLoc, body });

    const saved = cur.pos;
    skipWs(cur, endLimit);
    const nextKw = readWordAt(cur.clean, cur.pos);
    if (!nextKw || nextKw.word !== 'else') {
      cur.pos = saved;
      break;
    }
    cur.pos = nextKw.nextPos;
    skipWs(cur, endLimit);
    const afterElse = readWordAt(cur.clean, cur.pos);
    if (afterElse && afterElse.word === 'if') {
      if (cur.pos <= iterStart) cur.pos = iterStart + 1;
      continue;
    }
    elseBody = parseSingleOrBlockBody(cur, endLimit, meta, isTopModuleScope);
    break;
  }

  return {
    type: 'decision',
    mode: 'if',
    arms,
    elseBody,
    loc: arms[0]?.loc ?? offsetToLoc(cur, startOff),
  };
}

function findTopLevelColon(clean: string, start: number, endLimit: number): number {
  let paren = 0;
  let bracket = 0;
  for (let i = start; i < endLimit; i += 1) {
    const ch = clean[i]!;
    if (ch === '(') paren += 1;
    else if (ch === ')') paren = Math.max(0, paren - 1);
    else if (ch === '[') bracket += 1;
    else if (ch === ']') bracket = Math.max(0, bracket - 1);
    else if (ch === ':' && clean[i + 1] !== '=' && clean[i - 1] !== ':' && paren === 0 && bracket === 0) {
      return i;
    }
  }
  return -1;
}

function parseAltOrAnyBlock(
  cur: SourceCursor,
  endLimit: number,
  mode: 'alt' | 'any',
  meta: ModuleMeta,
): ActivityStmtNode {
  const startOff = cur.pos;
  const kw = readWordAt(cur.clean, cur.pos);
  if (kw) cur.pos = kw.nextPos;
  skipWs(cur, endLimit);
  const arms: ActivityBranchArm[] = [];
  let elseBody: ActivityStmtNode[] = [];

  if (cur.pos >= endLimit || cur.clean[cur.pos] !== '{') {
    return { type: 'decision', mode: 'alt', arms, elseBody, loc: offsetToLoc(cur, startOff) };
  }
  const closeBrace = findMatchingDelim(cur.clean, cur.pos, '{', '}', endLimit);
  cur.pos += 1;

  while (cur.pos < closeBrace) {
    const iterStart = cur.pos;
    skipWs(cur, closeBrace);
    if (cur.pos >= closeBrace) break;
    const armStart = cur.pos;
    const colonPos = findTopLevelColon(cur.clean, cur.pos, closeBrace);
    if (colonPos < 0) break;
    const rawGuard = compactWhitespace(cur.raw.slice(armStart, colonPos));
    const armLoc = offsetToLoc(cur, armStart, colonPos);
    cur.pos = colonPos + 1;
    const body = parseSingleOrBlockBody(cur, closeBrace, meta, false);
    if (rawGuard === 'else') {
      elseBody = body;
    } else {
      arms.push({ guard: rawGuard, symbols: extractIdentifiers(rawGuard), loc: armLoc, body });
    }
    if (cur.pos <= iterStart) cur.pos = iterStart + 1;
  }
  cur.pos = Math.min(endLimit, closeBrace + 1);

  const headLoc = offsetToLoc(cur, startOff, startOff + 3);
  if (mode === 'any') {
    return { type: 'any_parallel', arms, elseBody, loc: headLoc };
  }
  return { type: 'decision', mode: 'alt', arms, elseBody, loc: headLoc };
}

function parseSeqBlock(cur: SourceCursor, endLimit: number, meta: ModuleMeta): ActivityStmtNode {
  const startOff = cur.pos;
  const kw = readWordAt(cur.clean, cur.pos);
  if (kw) cur.pos = kw.nextPos;
  skipWs(cur, endLimit);
  if (cur.pos < endLimit && cur.clean[cur.pos] !== '{') {
    const labelWord = readWordAt(cur.clean, cur.pos);
    if (labelWord) cur.pos = labelWord.nextPos;
    skipWs(cur, endLimit);
  }
  const stages: Array<{ label: string; body: ActivityStmtNode[]; loc: SourceLocation }> = [];
  if (cur.pos >= endLimit || cur.clean[cur.pos] !== '{') {
    return { type: 'seq_chain', stages, loc: offsetToLoc(cur, startOff) };
  }
  const closeBrace = findMatchingDelim(cur.clean, cur.pos, '{', '}', endLimit);
  cur.pos += 1;

  let stepIdx = 1;
  while (cur.pos < closeBrace) {
    const iterStart = cur.pos;
    skipWs(cur, closeBrace);
    if (cur.pos >= closeBrace) break;
    const stgStart = cur.pos;
    const stgLoc = offsetToLoc(cur, stgStart);
    if (cur.clean[cur.pos] === ';') {
      cur.pos += 1;
      const waitLeaf: ActivityLeafItem = { kind: 'call', text: '; (wait 1 clk)', symbols: [], loc: stgLoc };
      stages.push({
        label: `Step ${stepIdx}`,
        body: [{ type: 'basic_block', leafKind: 'call', items: [waitLeaf], symbols: [], loc: stgLoc }],
        loc: stgLoc,
      });
      stepIdx += 1;
      continue;
    }
    const body = parseSingleOrBlockBody(cur, closeBrace, meta, false);
    if (body.length > 0) {
      stages.push({ label: `Step ${stepIdx}`, body, loc: body[0]?.loc ?? stgLoc });
      stepIdx += 1;
    }
    if (cur.pos <= iterStart) cur.pos = iterStart + 1;
  }
  cur.pos = Math.min(endLimit, closeBrace + 1);
  return { type: 'seq_chain', stages, loc: offsetToLoc(cur, startOff, startOff + 3) };
}

function parseWhileOrFor(
  cur: SourceCursor,
  endLimit: number,
  kwName: 'while' | 'for',
  meta: ModuleMeta,
  isTopModuleScope = false,
): ActivityStmtNode {
  const startOff = cur.pos;
  const kw = readWordAt(cur.clean, cur.pos);
  if (kw) cur.pos = kw.nextPos;
  skipWs(cur, endLimit);
  let header: string = kwName;
  let headEnd = cur.pos;
  if (cur.pos < endLimit && cur.clean[cur.pos] === '(') {
    const closeParen = findMatchingDelim(cur.clean, cur.pos, '(', ')', endLimit);
    header = compactWhitespace(cur.raw.slice(cur.pos + 1, closeParen));
    headEnd = closeParen;
    cur.pos = Math.min(endLimit, closeParen + 1);
  }
  const loc = offsetToLoc(cur, startOff, headEnd);
  const body = parseSingleOrBlockBody(cur, endLimit, meta, isTopModuleScope);
  return {
    type: 'decision',
    mode: 'if',
    arms: [{ guard: `${kwName} (${header})`, symbols: extractIdentifiers(header), loc, body }],
    elseBody: [],
    loc,
  };
}

function parseLocalStateBlock(cur: SourceCursor, endLimit: number, meta: ModuleMeta): ActivityStmtNode {
  const startOff = cur.pos;
  const kw = readWordAt(cur.clean, cur.pos);
  if (kw) cur.pos = kw.nextPos;
  skipWs(cur, endLimit);
  const nm = readWordAt(cur.clean, cur.pos);
  const stName = nm ? nm.word : 'state';
  if (nm) cur.pos = nm.nextPos;
  const loc = offsetToLoc(cur, startOff, cur.pos);
  const body = parseSingleOrBlockBody(cur, endLimit, meta, false);
  return {
    type: 'decision',
    mode: 'if',
    arms: [{ guard: `state ${stName}`, symbols: [stName], loc, body }],
    elseBody: [],
    loc,
  };
}

function tryConsumeStatementLabel(cur: SourceCursor, endLimit: number, word: string, nextPos: number): boolean {
  if (NSX_KEYWORDS.has(word)) return false;
  let p = nextPos;
  while (p < endLimit && /\s/.test(cur.clean[p]!)) p += 1;
  if (p < endLimit && cur.clean[p] === ':' && cur.clean[p + 1] !== '=' && cur.clean[p + 1] !== ':') {
    cur.pos = p + 1;
    return true;
  }
  return false;
}

function parseNextStmts(
  cur: SourceCursor,
  endLimit: number,
  meta: ModuleMeta,
  isTopModuleScope = false,
): ActivityStmtNode[] {
  skipWs(cur, endLimit);
  if (cur.pos >= endLimit) return [];

  if (cur.clean[cur.pos] === ';') {
    cur.pos += 1;
    return [];
  }
  if (cur.clean[cur.pos] === '{') {
    const closeBrace = findMatchingDelim(cur.clean, cur.pos, '{', '}', endLimit);
    cur.pos += 1;
    const nested = parseStmtList(cur, closeBrace, meta, isTopModuleScope);
    cur.pos = Math.min(endLimit, closeBrace + 1);
    return nested;
  }

  const kw = readWordAt(cur.clean, cur.pos);
  if (kw && tryConsumeStatementLabel(cur, endLimit, kw.word, kw.nextPos)) {
    return parseNextStmts(cur, endLimit, meta, isTopModuleScope);
  }
  if (kw?.word === 'generate') {
    cur.pos = kw.nextPos;
    return parseSingleOrBlockBody(cur, endLimit, meta, isTopModuleScope);
  }
  if (kw?.word === 'state' && !isTopModuleScope) {
    return [parseLocalStateBlock(cur, endLimit, meta)];
  }
  if (kw?.word === 'if') return [parseIfChain(cur, endLimit, meta, isTopModuleScope)];
  if (kw?.word === 'alt') return [parseAltOrAnyBlock(cur, endLimit, 'alt', meta)];
  if (kw?.word === 'any') return [parseAltOrAnyBlock(cur, endLimit, 'any', meta)];
  if (kw?.word === 'seq') return [parseSeqBlock(cur, endLimit, meta)];
  if (kw?.word === 'while' || kw?.word === 'for') {
    return [parseWhileOrFor(cur, endLimit, kw.word, meta, isTopModuleScope)];
  }

  const rawStmt = readUntilSemicolon(cur, endLimit);
  const loc = offsetToLoc(cur, rawStmt.start, rawStmt.end);
  const leaf = classifyLeafStatement(rawStmt.text, loc, meta, isTopModuleScope);
  if (!leaf) return [];
  return [
    {
      type: 'basic_block',
      leafKind: leaf.kind,
      items: [leaf],
      symbols: [...leaf.symbols],
      loc,
    },
  ];
}

function parseStmtList(
  cur: SourceCursor,
  endLimit: number,
  meta: ModuleMeta,
  isTopModuleScope = false,
): ActivityStmtNode[] {
  const nodes: ActivityStmtNode[] = [];
  while (cur.pos < endLimit) {
    const iterStart = cur.pos;
    skipWs(cur, endLimit);
    if (cur.pos >= endLimit) break;
    const stmts = parseNextStmts(cur, endLimit, meta, isTopModuleScope);
    for (const stmt of stmts) {
      const firstLeaf = stmt.type === 'basic_block' ? stmt.items[0] : undefined;
      if (stmt.type === 'basic_block' && stmt.items.length === 1 && firstLeaf) {
        appendLeafToNodes(nodes, firstLeaf);
      } else {
        nodes.push(stmt);
      }
    }
    if (cur.pos <= iterStart) cur.pos = iterStart + 1;
  }
  return nodes;
}

function parseNamedHandlerLane(
  cur: SourceCursor,
  endLimit: number,
  laneKind: 'func' | 'state' | 'proc' | 'init',
  meta: ModuleMeta,
  laneIdx: number,
): ActivityLaneAst | null {
  const startOff = cur.pos;
  const kw = readWordAt(cur.clean, cur.pos);
  if (!kw) return null;
  cur.pos = kw.nextPos;
  skipWs(cur, endLimit);

  let handlerName = '_init';
  if (laneKind !== 'init') {
    const nm = readWordAt(cur.clean, cur.pos);
    if (nm) {
      handlerName = nm.word;
      cur.pos = nm.nextPos;
    }
    skipWs(cur, endLimit);
    if (cur.pos < endLimit && cur.clean[cur.pos] === '(') {
      cur.pos = Math.min(endLimit, findMatchingDelim(cur.clean, cur.pos, '(', ')', endLimit) + 1);
      skipWs(cur, endLimit);
    }
  }

  const headLoc = offsetToLoc(cur, startOff, Math.max(startOff, cur.pos - 1));
  const body = parseSingleOrBlockBody(cur, endLimit, meta, false);
  const sig =
    laneKind === 'func'
      ? (meta.funcSigs.get(handlerName) ?? handlerName)
      : laneKind === 'proc'
        ? (meta.procSigs.get(handlerName) ?? handlerName)
        : handlerName;
  const isInitial =
    laneKind === 'state' &&
    (handlerName === meta.firstState || (!meta.firstState && meta.states[0] === handlerName));
  const titlePrefix =
    laneKind === 'func'
      ? `func ${sig}`
      : laneKind === 'state'
        ? `state ${handlerName}${isInitial ? ' [init]' : ''}`
        : laneKind === 'proc'
          ? `proc ${sig}`
          : '_init';

  return {
    id: `lane_${laneKind}_${handlerName.replace(/[^A-Za-z0-9_]/g, '_')}_${laneIdx}`,
    laneKind,
    title: titlePrefix,
    triggerName: handlerName,
    isInitial,
    symbols: extractIdentifiers(sig),
    loc: { file: headLoc.file, line: headLoc.line, column: headLoc.column },
    body,
  };
}

function makeBranchLaneTitle(stmt: ActivityStmtNode, branchIdx: number): string {
  if (stmt.type === 'decision' && stmt.mode === 'alt') return `alt priority #${branchIdx}`;
  if (stmt.type === 'any_parallel') return `any parallel #${branchIdx}`;
  if (stmt.type === 'seq_chain') return `seq #${branchIdx}`;
  return `parallel logic #${branchIdx}`;
}

function parseModuleBodyIntoLanes(
  cur: SourceCursor,
  bodyEnd: number,
  meta: ModuleMeta,
): ActivityLaneAst[] {
  const combLeaves: ActivityLeafItem[] = [];
  const otherLanes: ActivityLaneAst[] = [];
  let branchIdx = 1;

  while (cur.pos < bodyEnd) {
    const iterStart = cur.pos;
    skipWs(cur, bodyEnd);
    if (cur.pos >= bodyEnd) break;
    const kw = readWordAt(cur.clean, cur.pos);
    if (kw && (kw.word === 'func' || kw.word === 'state' || kw.word === 'proc' || kw.word === '_init')) {
      const lane = parseNamedHandlerLane(
        cur,
        bodyEnd,
        kw.word === '_init' ? 'init' : kw.word,
        meta,
        otherLanes.length,
      );
      if (lane) otherLanes.push(lane);
      if (cur.pos <= iterStart) cur.pos = iterStart + 1;
      continue;
    }

    const stmts = parseNextStmts(cur, bodyEnd, meta, true);
    for (const stmt of stmts) {
      if (stmt.type === 'basic_block' && stmt.leafKind === 'comb') {
        combLeaves.push(...stmt.items);
      } else {
        otherLanes.push({
          id: `lane_branch_${branchIdx}`,
          laneKind: 'branch',
          title: makeBranchLaneTitle(stmt, branchIdx),
          triggerName: '',
          isInitial: false,
          symbols: [],
          loc: { file: stmt.loc.file, line: stmt.loc.line, column: stmt.loc.column },
          body: [stmt],
        });
        branchIdx += 1;
      }
    }
    if (cur.pos <= iterStart) cur.pos = iterStart + 1;
  }

  const lanes: ActivityLaneAst[] = [];
  if (combLeaves.length > 0) {
    const combBody: ActivityStmtNode[] = [];
    for (const lf of combLeaves) {
      appendLeafToNodes(combBody, lf);
    }
    const firstLoc = combLeaves[0]!.loc;
    lanes.push({
      id: 'lane_always_comb',
      laneKind: 'comb',
      title: 'always (= comb)',
      triggerName: '',
      isInitial: false,
      symbols: [],
      loc: { file: firstLoc.file, line: firstLoc.line, column: firstLoc.column },
      body: combBody,
    });
  }

  // Re-evaluate initial state in case `first_state` appeared after `state` blocks
  for (const ln of otherLanes) {
    if (ln.laneKind === 'state') {
      const init =
        ln.triggerName === meta.firstState ||
        (!meta.firstState && meta.states[0] === ln.triggerName);
      ln.isInitial = init;
      ln.title = `state ${ln.triggerName}${init ? ' [init]' : ''}`;
    }
    lanes.push(ln);
  }
  return lanes;
}

export function parseModuleActivityFromFiles(
  files: readonly ActivitySourceFile[],
  targetModule?: string,
): ParsedModuleActivity | null {
  if (files.length === 0) return null;
  const metaByMod = scanDeclarationsInFiles(files);
  const candidates: Array<{
    name: string;
    cur: SourceCursor;
    modStart: number;
    bodyOpen: number;
    bodyClose: number;
    meta: ModuleMeta;
  }> = [];

  for (const f of files) {
    const clean = stripCommentsAndDirectives(f.content);
    const lineOffsets = buildLineOffsets(clean);
    const modRe = /\bmodule\s+([A-Za-z_][A-Za-z0-9_]*)\s*\{/g;
    let mm: RegExpExecArray | null;
    while ((mm = modRe.exec(clean)) !== null) {
      const name = mm[1]!;
      const bodyOpen = clean.indexOf('{', mm.index);
      const bodyClose = findMatchingDelim(clean, bodyOpen, '{', '}');
      let meta = metaByMod.get(name);
      if (!meta) {
        meta = { funcSigs: new Map(), procSigs: new Map(), states: [], firstState: '', isSimulation: false };
        metaByMod.set(name, meta);
      }
      candidates.push({
        name,
        cur: { file: f.path, raw: f.content, clean, lineOffsets, pos: bodyOpen + 1 },
        modStart: mm.index,
        bodyOpen,
        bodyClose,
        meta,
      });
    }
  }

  if (candidates.length === 0) return null;
  const explicitTarget = targetModule?.trim() ?? '';
  const chosen = explicitTarget
    ? candidates.find((c) => c.name === explicitTarget)
    : (candidates.find((c) => !c.meta.isSimulation) ?? candidates[0]);
  if (!chosen) return null;

  chosen.cur.pos = chosen.bodyOpen + 1;
  const lanes = parseModuleBodyIntoLanes(chosen.cur, chosen.bodyClose, chosen.meta);
  const modLoc = offsetToLoc(chosen.cur, chosen.modStart);

  return {
    moduleName: chosen.name,
    isSimulation: chosen.meta.isSimulation,
    loc: { file: modLoc.file, line: modLoc.line, column: modLoc.column },
    lanes,
  };
}
