// SPDX-License-Identifier: Apache-2.0

export interface LineContentAccessor {
  getLineContent(lineNumber: number): string;
  getLineCount(): number;
}

export interface SimpleTextRange {
  startLineNumber: number;
  startColumn: number;
  endLineNumber: number;
  endColumn: number;
}

export function createTextLineAccessor(sourceText: string): LineContentAccessor {
  const lines = sourceText.split(/\r\n|\r|\n/);
  return {
    getLineCount: () => lines.length,
    getLineContent: (lineNumber: number) => lines[lineNumber - 1] ?? '',
  };
}

/**
 * Convert a 1-based NSX code-point column into a 1-based Monaco UTF-16 column.
 * Matches `lib/Frontend/Lexer.cpp` (which skips a leading UTF-8 BOM on line 1
 * before `col = 1` and increments `col` once per Unicode code point) and
 * `lib/LSP/TextPosition.cpp` (`nsxToLspPosition`).
 */
export function nsxColToMonacoColOnLine(
  lineText: string,
  nsxCol1: number,
  isFirstLine = false,
): number {
  const targetCol = Math.max(1, nsxCol1 || 1);
  let utf16Idx = isFirstLine && lineText.charCodeAt(0) === 0xfeff ? 1 : 0;
  let curNsxCol = 1;
  while (utf16Idx < lineText.length && curNsxCol < targetCol) {
    const cp = lineText.codePointAt(utf16Idx) ?? 0;
    utf16Idx += cp > 0xffff ? 2 : 1;
    curNsxCol += 1;
  }
  return utf16Idx + 1;
}

/**
 * Convert a 1-based Monaco UTF-16 column into a 1-based NSX code-point column.
 * Matches `lib/LSP/TextPosition.cpp` (`lspToNsxPosition`).
 */
export function monacoColToNsxColOnLine(
  lineText: string,
  monacoCol1: number,
  isFirstLine = false,
): number {
  const targetUtf16 = Math.max(0, (monacoCol1 || 1) - 1);
  let utf16Idx = 0;
  if (isFirstLine && lineText.charCodeAt(0) === 0xfeff) {
    if (targetUtf16 === 0) {
      return 1;
    }
    utf16Idx = 1;
  }
  let nsxCol = 1;
  while (utf16Idx < lineText.length && utf16Idx < targetUtf16) {
    const cp = lineText.codePointAt(utf16Idx) ?? 0;
    const units = cp > 0xffff ? 2 : 1;
    if (utf16Idx + units > targetUtf16) {
      break;
    }
    utf16Idx += units;
    nsxCol += 1;
  }
  return nsxCol;
}

export function nsxColToMonacoCol(
  accessor: LineContentAccessor | null | undefined,
  line1: number,
  nsxCol1: number,
): number {
  const safeCol = Math.max(1, nsxCol1 || 1);
  if (!accessor) {
    return safeCol;
  }
  const safeLine = Math.max(1, line1 || 1);
  if (safeLine > accessor.getLineCount()) {
    return safeCol;
  }
  return nsxColToMonacoColOnLine(
    accessor.getLineContent(safeLine),
    safeCol,
    safeLine === 1,
  );
}

export function monacoColToNsxCol(
  accessor: LineContentAccessor | null | undefined,
  line1: number,
  monacoCol1: number,
): number {
  const safeCol = Math.max(1, monacoCol1 || 1);
  if (!accessor) {
    return safeCol;
  }
  const safeLine = Math.max(1, line1 || 1);
  if (safeLine > accessor.getLineCount()) {
    return safeCol;
  }
  return monacoColToNsxColOnLine(
    accessor.getLineContent(safeLine),
    safeCol,
    safeLine === 1,
  );
}

export function nsxSpanToMonacoRange(
  accessor: LineContentAccessor | null | undefined,
  startLine1: number,
  startCol1: number,
  endLine1: number,
  endCol1: number,
): SimpleTextRange {
  const sLine = Math.max(1, startLine1 || 1);
  const eLine = Math.max(sLine, endLine1 || sLine);
  const safeStartNsxCol = Math.max(1, startCol1 || 1);
  const safeEndNsxCol =
    eLine === sLine
      ? Math.max(safeStartNsxCol, endCol1 || safeStartNsxCol)
      : Math.max(1, endCol1 || 1);
  const sCol = nsxColToMonacoCol(accessor, sLine, safeStartNsxCol);
  const eCol = nsxColToMonacoCol(accessor, eLine, safeEndNsxCol);
  return {
    startLineNumber: sLine,
    startColumn: sCol,
    endLineNumber: eLine,
    endColumn: eLine === sLine ? Math.max(sCol, eCol) : eCol,
  };
}
