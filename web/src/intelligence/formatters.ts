// SPDX-License-Identifier: Apache-2.0
import type {
  AnalyzeResult,
  FixItHint,
  NsxDiagnostic,
  SemanticHoverInfo,
  SemanticModuleInfo,
  SemanticSymbolInfo,
} from '@nsx/wasm';
import {
  NSX_BUILTINS,
  NSX_CONTROL_KEYWORDS,
  NSX_DECLARATION_KEYWORDS,
  NSX_IMPLICIT_NETS,
  NSX_TYPE_ALIASES,
  NSX_TYPE_KEYWORDS,
} from '../languages/nsxMonarch.js';
import {
  nsxColToMonacoCol,
  type LineContentAccessor,
} from './textPosition.js';

export interface FormattedMarkerDescriptor {
  file: string;
  severity: 'error' | 'warning' | 'info' | 'hint';
  code: string;
  specId: string;
  startLineNumber: number;
  startColumn: number;
  endLineNumber: number;
  endColumn: number;
  message: string;
  fixits: FixItHint[];
  modelVersionId?: number;
  targetModelVersions?: ReadonlyMap<string, number>;
}

export interface MarkerConversionContext {
  workspacePaths?: Iterable<string>;
  getLineAccessor?: (canonicalPath: string) => LineContentAccessor | null;
  modelVersions?: ReadonlyMap<string, number>;
}

export interface CompletionCandidate {
  label: string;
  category: 'symbol' | 'module' | 'keyword' | 'type' | 'builtin';
  detail: string;
  documentation?: string;
  insertText: string;
}

export function normalizeStudioPath(rawPath: string): string {
  const slashed = rawPath
    .trim()
    .replace(/\\/g, '/')
    .replace(/^\/?tmp\/nsx_wasm_ws_\d+\//, '')
    .replace(/^\/+/, '');
  if (!slashed) {
    return '';
  }
  const segments: string[] = [];
  for (const seg of slashed.split('/')) {
    if (!seg || seg === '.') {
      continue;
    }
    if (
      seg === '..' &&
      segments.length > 0 &&
      segments[segments.length - 1] !== '..'
    ) {
      segments.pop();
      continue;
    }
    segments.push(seg);
  }
  return segments.join('/');
}

export function exactPathsMatch(a: string, b: string): boolean {
  const na = normalizeStudioPath(a);
  const nb = normalizeStudioPath(b);
  return Boolean(na && nb && na === nb);
}

/**
 * Suffix-tolerant path matcher reserved strictly for navigation lookup
 * (after exact canonical lookup fails). Never use for diagnostic scoping or
 * file creation identity, because `Foo.nsx` and `src/Foo.nsx` can coexist.
 */
export function pathsMatch(a: string, b: string): boolean {
  const na = normalizeStudioPath(a);
  const nb = normalizeStudioPath(b);
  if (!na || !nb) {
    return false;
  }
  return na === nb || na.endsWith(`/${nb}`) || nb.endsWith(`/${na}`);
}

export function resolveCanonicalDiagnosticPath(
  rawFile: string,
  fallbackFile: string,
  workspacePaths?: Iterable<string>,
): string {
  const candidate = normalizeStudioPath(rawFile || fallbackFile);
  if (!workspacePaths || !candidate) {
    return candidate;
  }
  for (const rawKnown of workspacePaths) {
    const known = normalizeStudioPath(rawKnown);
    if (known === candidate) {
      return known;
    }
  }
  return candidate;
}

export function formatDiagnosticMessage(diag: NsxDiagnostic): string {
  const tagParts: string[] = [];
  if (diag.code) {
    tagParts.push(diag.code);
  }
  const spec = diag.spec_id || diag.req_id;
  if (spec) {
    tagParts.push(spec);
  }
  const prefix = tagParts.length > 0 ? `[${tagParts.join(' · ')}] ` : '';
  return `${prefix}${diag.message}`;
}

export function toMarkerDescriptor(
  diag: NsxDiagnostic,
  fallbackFile: string,
  context?: MarkerConversionContext,
): FormattedMarkerDescriptor {
  const canonicalFile = resolveCanonicalDiagnosticPath(
    diag.file,
    fallbackFile,
    context?.workspacePaths,
  );
  const accessor = context?.getLineAccessor?.(canonicalFile) ?? null;
  const startLine = Math.max(1, diag.line || 1);
  const rawStartNsxCol = Math.max(1, diag.column || 1);
  const startCol = nsxColToMonacoCol(accessor, startLine, rawStartNsxCol);
  const rawEndLine = Math.max(startLine, diag.end_line || startLine);
  const rawEndNsxCol =
    rawEndLine === startLine
      ? Math.max(rawStartNsxCol + 1, diag.end_column || rawStartNsxCol + 1)
      : Math.max(1, diag.end_column || 1);
  const convertedEndCol = nsxColToMonacoCol(accessor, rawEndLine, rawEndNsxCol);
  const rawEndCol =
    rawEndLine === startLine
      ? Math.max(startCol + 1, convertedEndCol)
      : convertedEndCol;
  const modelVersionId = context?.modelVersions?.get(canonicalFile);
  return {
    file: canonicalFile,
    severity: diag.severity,
    code: diag.code,
    specId: diag.spec_id || diag.req_id,
    startLineNumber: startLine,
    startColumn: startCol,
    endLineNumber: rawEndLine,
    endColumn: rawEndCol,
    message: formatDiagnosticMessage(diag),
    fixits: diag.fixits ?? [],
    ...(modelVersionId !== undefined ? { modelVersionId } : {}),
    ...(context?.modelVersions
      ? { targetModelVersions: context.modelVersions }
      : {}),
  };
}

function findModuleDetails(
  hover: SemanticHoverInfo,
  analysis: AnalyzeResult | null,
): SemanticModuleInfo | undefined {
  if (!analysis) {
    return undefined;
  }
  return analysis.modules.find(
    (m) => m.name === hover.symbol_name || m.name === hover.module,
  );
}

function collectControlTerminals(
  moduleName: string,
  analysis: AnalyzeResult | null,
): { funcIns: string[]; funcOuts: string[] } {
  const funcIns: string[] = [];
  const funcOuts: string[] = [];
  if (!analysis || !moduleName) {
    return { funcIns, funcOuts };
  }
  for (const sym of analysis.symbols) {
    if (sym.module !== moduleName) continue;
    if (sym.kind === 'func_in') {
      funcIns.push(sym.name);
    } else if (sym.kind === 'func_out') {
      funcOuts.push(sym.name);
    }
  }
  return { funcIns, funcOuts };
}

export function formatHoverMarkdown(
  hover: SemanticHoverInfo,
  analysis: AnalyzeResult | null,
): string {
  const lines: string[] = [];
  const headline =
    hover.signature || hover.contents || `${hover.kind} ${hover.symbol_name}`;
  lines.push('```nsx', headline.trim(), '```');

  const metaItems: string[] = [];
  if (hover.kind) {
    metaItems.push(`**Kind**: \`${hover.kind}\``);
  }
  if (hover.bit_width > 0) {
    const signLabel = hover.is_signed ? 'signed' : 'unsigned';
    metaItems.push(`**Width**: \`${hover.bit_width}\`-bit (${signLabel})`);
  }
  if (hover.module) {
    metaItems.push(`**Module**: \`${hover.module}\``);
  }
  if (hover.spec_id) {
    metaItems.push(`**Spec**: \`${hover.spec_id}\``);
  }
  if (metaItems.length > 0) {
    lines.push(metaItems.join(' · '));
  }

  const targetModName =
    hover.kind === 'module' || hover.kind === 'declare'
      ? hover.symbol_name
      : hover.module;
  const { funcIns, funcOuts } = collectControlTerminals(
    targetModName,
    analysis,
  );
  if (funcIns.length > 0) {
    lines.push(`**func_in**: \`${funcIns.join('`, `')}\``);
  }
  if (funcOuts.length > 0) {
    lines.push(`**func_out**: \`${funcOuts.join('`, `')}\``);
  }

  const modInfo = findModuleDetails(hover, analysis);
  if (modInfo && hover.kind === 'module' && modInfo.ports.length > 0) {
    lines.push(`**Ports**: \`${modInfo.ports.join('`, `')}\``);
  }
  if (modInfo && modInfo.states.length > 0 && hover.kind === 'module') {
    lines.push(`**FSM States**: \`${modInfo.states.join('`, `')}\``);
  }
  return lines.join('\n\n');
}

function formatSymbolDetail(sym: SemanticSymbolInfo): string {
  const widthPart =
    sym.bit_width > 0
      ? ` [${sym.bit_width}] ${sym.is_signed ? 'signed' : 'unsigned'}`
      : '';
  const specPart = sym.spec_id ? ` (${sym.spec_id})` : '';
  return `${sym.kind}${widthPart}${specPart}`;
}

export function buildCompletionCandidates(
  analysis: AnalyzeResult | null,
): CompletionCandidate[] {
  const seen = new Set<string>();
  const out: CompletionCandidate[] = [];
  const pushUnique = (item: CompletionCandidate): void => {
    const key = `${item.category}:${item.label}`;
    if (!seen.has(key)) {
      seen.add(key);
      out.push(item);
    }
  };

  for (const mod of analysis?.modules ?? []) {
    pushUnique({
      label: mod.name,
      category: 'module',
      detail: mod.is_simulation ? 'simulation module' : 'hardware module',
      documentation:
        mod.ports.length > 0 ? `Ports: ${mod.ports.join(', ')}` : undefined,
      insertText: mod.name,
    });
  }

  for (const sym of analysis?.symbols ?? []) {
    if (sym.is_implicit) continue;
    pushUnique({
      label: sym.name,
      category: 'symbol',
      detail: formatSymbolDetail(sym),
      documentation: sym.module
        ? `Declared in module ${sym.module}`
        : undefined,
      insertText: sym.name,
    });
  }

  for (const kw of [...NSX_DECLARATION_KEYWORDS, ...NSX_CONTROL_KEYWORDS]) {
    pushUnique({
      label: kw,
      category: 'keyword',
      detail: 'NSX keyword',
      insertText: kw,
    });
  }

  for (const ty of [...NSX_TYPE_KEYWORDS, ...NSX_TYPE_ALIASES]) {
    pushUnique({
      label: ty,
      category: 'type',
      detail: 'NSX storage / terminal type',
      insertText: ty,
    });
  }

  for (const fn of [...NSX_BUILTINS, ...NSX_IMPLICIT_NETS]) {
    pushUnique({
      label: fn,
      category: 'builtin',
      detail: fn.startsWith('_')
        ? 'NSX system task/function'
        : 'Implicit clock/reset net',
      insertText: fn,
    });
  }

  return out;
}
