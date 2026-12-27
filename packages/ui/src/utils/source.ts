// SPDX-License-Identifier: Apache-2.0
import type { SourceLocation } from '../types.js';

export function normalizeSourcePath(filePath: string): string {
  let clean = filePath.trim().replace(/\\/g, '/');
  while (clean.startsWith('./')) {
    clean = clean.slice(2);
  }
  return clean;
}

export function isValidSourceLocation(
  loc: SourceLocation | undefined | null,
): loc is SourceLocation {
  return Boolean(
    loc &&
      typeof loc.file === 'string' &&
      loc.file.length > 0 &&
      loc.file !== '<module>' &&
      typeof loc.line === 'number' &&
      loc.line >= 1,
  );
}

export function sourceFilesMatch(fileA: string, fileB: string): boolean {
  const normA = normalizeSourcePath(fileA);
  const normB = normalizeSourcePath(fileB);
  if (!normA || !normB) {
    return false;
  }
  if (normA === normB) {
    return true;
  }
  const slashA = normA.startsWith('/') ? normA : `/${normA}`;
  const slashB = normB.startsWith('/') ? normB : `/${normB}`;
  return slashA.endsWith(slashB) || slashB.endsWith(slashA);
}

export function sourceLocationMatchesLine(
  loc: SourceLocation | undefined | null,
  file: string,
  line: number,
): boolean {
  if (!isValidSourceLocation(loc) || line < 1) {
    return false;
  }
  if (!sourceFilesMatch(loc.file, file)) {
    return false;
  }
  const endLine = loc.endLine && loc.endLine >= loc.line ? loc.endLine : loc.line;
  return line >= loc.line && line <= endLine;
}

export function ensureSourceLocation(
  loc: SourceLocation | undefined | null,
  fallback?: SourceLocation,
): SourceLocation {
  if (loc && typeof loc.file === 'string' && loc.file.length > 0 && loc.line >= 1) {
    return {
      file: loc.file,
      line: Math.trunc(loc.line),
      column: loc.column && loc.column >= 1 ? Math.trunc(loc.column) : 1,
      ...(loc.endLine ? { endLine: Math.trunc(loc.endLine) } : {}),
      ...(loc.endColumn ? { endColumn: Math.trunc(loc.endColumn) } : {}),
    };
  }
  if (fallback) {
    return ensureSourceLocation(fallback);
  }
  return { file: '<module>', line: 1, column: 1 };
}
