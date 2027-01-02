// SPDX-License-Identifier: Apache-2.0

export interface NsxTopDeclaration {
  kind: 'declare' | 'module';
  name: string;
  isSimulation: boolean;
  isInterface: boolean;
  line: number;
  character: number;
  endLine: number;
  endCharacter: number;
}

export interface NsxCodeLensSpec {
  line: number;
  character: number;
  endLine: number;
  endCharacter: number;
  moduleName: string;
  isSimulation: boolean;
  title: string;
  command: string;
  arguments: [string, string];
}

interface ScanToken {
  text: string;
  line: number;
  character: number;
  endCharacter: number;
}

function isIdentStart(ch: string): boolean {
  return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || ch === '_';
}

function isIdentCont(ch: string): boolean {
  return isIdentStart(ch) || (ch >= '0' && ch <= '9');
}

interface CursorState {
  idx: number;
  line: number;
  col: number;
  atLineStart: boolean;
}

function advanceCursor(src: string, st: CursorState): string {
  const ch = src[st.idx] ?? '';
  st.idx += 1;
  if (ch === '\r') {
    if (src[st.idx] === '\n') st.idx += 1;
    st.line += 1;
    st.col = 0;
    st.atLineStart = true;
  } else if (ch === '\n') {
    st.line += 1;
    st.col = 0;
    st.atLineStart = true;
  } else {
    st.col += 1;
    if (ch !== ' ' && ch !== '\t') {
      st.atLineStart = false;
    }
  }
  return ch;
}

function skipLineComment(src: string, st: CursorState): void {
  while (st.idx < src.length && src[st.idx] !== '\n' && src[st.idx] !== '\r') {
    advanceCursor(src, st);
  }
}

function skipBlockComment(src: string, st: CursorState): void {
  const preservedLineStart = st.atLineStart;
  const startLine = st.line;
  advanceCursor(src, st);
  advanceCursor(src, st);
  while (st.idx < src.length) {
    if (src[st.idx] === '*' && src[st.idx + 1] === '/') {
      advanceCursor(src, st);
      advanceCursor(src, st);
      if (st.line === startLine && preservedLineStart) {
        st.atLineStart = true;
      }
      return;
    }
    advanceCursor(src, st);
  }
}

function skipDoubleQuotedString(src: string, st: CursorState): void {
  advanceCursor(src, st);
  while (st.idx < src.length) {
    const ch = advanceCursor(src, st);
    if (ch === '\\' && st.idx < src.length) {
      advanceCursor(src, st);
    } else if (ch === '"' || ch === '\n' || ch === '\r') {
      return;
    }
  }
}

function skipAttribute(src: string, st: CursorState): void {
  advanceCursor(src, st); // '#'
  advanceCursor(src, st); // '['
  let bracketDepth = 1;
  while (st.idx < src.length && bracketDepth > 0) {
    if (skipCommentOrString(src, st)) continue;
    const ch = advanceCursor(src, st);
    if (ch === '[') bracketDepth += 1;
    else if (ch === ']') bracketDepth -= 1;
  }
}

function consumeEscapedLineBreak(src: string, st: CursorState): boolean {
  let probe = st.idx;
  while (probe < src.length && (src[probe] === ' ' || src[probe] === '\t')) {
    probe += 1;
  }
  if (src[probe] !== '\r' && src[probe] !== '\n') {
    return false;
  }
  while (st.idx < probe) {
    advanceCursor(src, st);
  }
  advanceCursor(src, st);
  return true;
}

function skipPreprocessorDirective(src: string, st: CursorState): void {
  advanceCursor(src, st); // '#'
  while (st.idx < src.length) {
    const c0 = src[st.idx];
    const c1 = src[st.idx + 1];
    if (c0 === '/' && c1 === '*') {
      skipBlockComment(src, st);
      continue;
    }
    if (c0 === '/' && c1 === '/') {
      skipLineComment(src, st);
      if (st.idx < src.length) advanceCursor(src, st);
      return;
    }
    if (c0 === '"') {
      skipDoubleQuotedString(src, st);
      continue;
    }
    if (c0 === '\\') {
      advanceCursor(src, st);
      if (consumeEscapedLineBreak(src, st)) {
        continue;
      }
      continue;
    }
    if (c0 === '\r' || c0 === '\n') {
      advanceCursor(src, st);
      return;
    }
    advanceCursor(src, st);
  }
}

function skipCommentOrString(src: string, st: CursorState): boolean {
  const c0 = src[st.idx];
  const c1 = src[st.idx + 1];
  if (c0 === '/' && c1 === '/') {
    skipLineComment(src, st);
    return true;
  }
  if (c0 === '/' && c1 === '*') {
    skipBlockComment(src, st);
    return true;
  }
  if (c0 === '"') {
    skipDoubleQuotedString(src, st);
    return true;
  }
  return false;
}

function skipNonTokenConstruct(src: string, st: CursorState): boolean {
  if (skipCommentOrString(src, st)) return true;
  const ch = src[st.idx] ?? '';
  if (ch === '#' && src[st.idx + 1] === '[') {
    skipAttribute(src, st);
    return true;
  }
  if (st.atLineStart && ch === '#') {
    skipPreprocessorDirective(src, st);
    return true;
  }
  return false;
}

function readIdentifierToken(src: string, st: CursorState): ScanToken {
  const startLine = st.line;
  const startCol = st.col;
  let word = '';
  while (st.idx < src.length && isIdentCont(src[st.idx] ?? '')) {
    word += advanceCursor(src, st);
  }
  return {
    text: word,
    line: startLine,
    character: startCol,
    endCharacter: st.col,
  };
}

function scanTopLevelTokens(sourceText: string): ScanToken[] {
  const tokens: ScanToken[] = [];
  const st: CursorState = { idx: 0, line: 0, col: 0, atLineStart: true };
  let braceDepth = 0;

  while (st.idx < sourceText.length) {
    if (skipNonTokenConstruct(sourceText, st)) continue;
    const ch = sourceText[st.idx] ?? '';
    if (ch === '{') {
      if (braceDepth === 0) {
        tokens.push({
          text: '{',
          line: st.line,
          character: st.col,
          endCharacter: st.col + 1,
        });
      }
      braceDepth += 1;
      advanceCursor(sourceText, st);
    } else if (ch === '}') {
      braceDepth = Math.max(0, braceDepth - 1);
      advanceCursor(sourceText, st);
    } else if (braceDepth === 0 && isIdentStart(ch)) {
      tokens.push(readIdentifierToken(sourceText, st));
    } else {
      advanceCursor(sourceText, st);
    }
  }
  return tokens;
}

export function parseNsxDeclarations(sourceText: string): NsxTopDeclaration[] {
  const tokens = scanTopLevelTokens(sourceText);
  const decls: NsxTopDeclaration[] = [];

  for (let i = 0; i < tokens.length; i += 1) {
    const kw = tokens[i];
    const nameTok = tokens[i + 1];
    if (!kw || !nameTok) continue;
    if ((kw.text !== 'declare' && kw.text !== 'module') || nameTok.text === '{') {
      continue;
    }
    let isSimulation = false;
    let isInterface = false;
    let cursor = i + 2;
    while (cursor < tokens.length && tokens[cursor]?.text !== '{') {
      const mod = tokens[cursor]?.text;
      if (mod === 'simulation') isSimulation = true;
      else if (mod === 'interface') isInterface = true;
      else break;
      cursor += 1;
    }
    if (tokens[cursor]?.text !== '{') continue;
    decls.push({
      kind: kw.text,
      name: nameTok.text,
      isSimulation,
      isInterface,
      line: kw.line,
      character: kw.character,
      endLine: nameTok.line,
      endCharacter: nameTok.endCharacter,
    });
    i = cursor;
  }
  return decls;
}

export function buildNsxCodeLensSpecs(
  sourceText: string,
  filePath: string,
): NsxCodeLensSpec[] {
  const decls = parseNsxDeclarations(sourceText);
  const simModules = new Set<string>();
  const hasModuleImpl = new Set<string>();

  for (const d of decls) {
    if (d.isSimulation) simModules.add(d.name);
    if (d.kind === 'module') hasModuleImpl.add(d.name);
  }

  const anchors = decls.filter(
    (d) => d.kind === 'module' || !hasModuleImpl.has(d.name),
  );

  const specs: NsxCodeLensSpec[] = [];
  for (const anchor of anchors) {
    const isSim = anchor.isSimulation || simModules.has(anchor.name);
    const base = {
      line: anchor.line,
      character: anchor.character,
      endLine: anchor.endLine,
      endCharacter: anchor.endCharacter,
      moduleName: anchor.name,
      isSimulation: isSim,
      arguments: [filePath, anchor.name] as [string, string],
    };

    specs.push({ ...base, title: '▶ Run Sim', command: 'nsx.runSim' });
    if (isSim) {
      specs.push({ ...base, title: '▶ Run Test', command: 'nsx.runTest' });
    } else {
      specs.push({ ...base, title: '✓ Verify (SMT)', command: 'nsx.runVerify' });
    }
    specs.push({ ...base, title: '◈ Show Diagram', command: 'nsx.showDiagram' });
  }
  return specs;
}
