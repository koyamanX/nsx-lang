// SPDX-License-Identifier: Apache-2.0
import type { AnalyzeResult, FixItHint } from '@nsx/wasm';
import type * as Monaco from 'monaco-editor';
import {
  buildCompletionCandidates,
  exactPathsMatch,
  formatHoverMarkdown,
  normalizeStudioPath,
  type FormattedMarkerDescriptor,
} from './formatters.js';
import {
  monacoColToNsxCol,
  nsxSpanToMonacoRange,
} from './textPosition.js';

export interface IntelligenceProviderBridge {
  getLatestAnalysis(): AnalyzeResult | null;
  getPathForModel(model: Monaco.editor.ITextModel): string;
  getOrCreateModelForPath(filePath: string): Monaco.editor.ITextModel | null;
  getExactModelForPath?(filePath: string): Monaco.editor.ITextModel | null;
  getMarkersForFile(filePath: string): FormattedMarkerDescriptor[];
  queryCursor(
    filePath: string,
    line: number,
    column: number,
  ): Promise<AnalyzeResult | null>;
  formatSource(source: string): Promise<string>;
  openFileAtRange(
    filePath: string,
    line: number,
    column: number,
    endLine?: number,
    endColumn?: number,
  ): void;
}

function rangesIntersect(
  a: Monaco.IRange,
  bStartLine: number,
  bStartCol: number,
  bEndLine: number,
  bEndCol: number,
): boolean {
  if (a.endLineNumber < bStartLine || bEndLine < a.startLineNumber) {
    return false;
  }
  if (a.endLineNumber === bStartLine && a.endColumn < bStartCol) {
    return false;
  }
  if (bEndLine === a.startLineNumber && bEndCol < a.startColumn) {
    return false;
  }
  return true;
}

function resolveExpectedFixVersion(
  marker: FormattedMarkerDescriptor,
  targetPath: string,
): { tracked: boolean; expectedVersion: number | undefined } {
  const tracked =
    marker.targetModelVersions !== undefined ||
    marker.modelVersionId !== undefined;
  const expectedVersion =
    marker.targetModelVersions?.get(targetPath) ??
    (exactPathsMatch(targetPath, marker.file)
      ? marker.modelVersionId
      : undefined);
  return { tracked, expectedVersion };
}

export function toFixItWorkspaceEdit(
  fixit: FixItHint,
  marker: FormattedMarkerDescriptor,
  bridge: IntelligenceProviderBridge,
): Monaco.languages.IWorkspaceTextEdit | null {
  const targetPath = normalizeStudioPath(fixit.file || marker.file);
  const targetModel = bridge.getExactModelForPath
    ? bridge.getExactModelForPath(targetPath)
    : bridge.getOrCreateModelForPath(targetPath);
  if (!targetModel || targetModel.isDisposed()) {
    return null;
  }
  const { tracked, expectedVersion } = resolveExpectedFixVersion(
    marker,
    targetPath,
  );
  if (
    tracked &&
    (expectedVersion === undefined ||
      targetModel.getVersionId() !== expectedVersion)
  ) {
    return null;
  }
  const r = fixit.range ?? fixit;
  const range = nsxSpanToMonacoRange(
    targetModel,
    r.line,
    r.column,
    r.end_line,
    r.end_column,
  );
  return {
    resource: targetModel.uri,
    versionId: expectedVersion,
    textEdit: {
      range,
      text: fixit.replacement,
    },
  };
}

function mapCompletionKind(
  monacoApi: typeof Monaco,
  category: 'symbol' | 'module' | 'keyword' | 'type' | 'builtin',
): Monaco.languages.CompletionItemKind {
  switch (category) {
    case 'module':
      return monacoApi.languages.CompletionItemKind.Module;
    case 'symbol':
      return monacoApi.languages.CompletionItemKind.Variable;
    case 'type':
      return monacoApi.languages.CompletionItemKind.Struct;
    case 'builtin':
      return monacoApi.languages.CompletionItemKind.Function;
    case 'keyword':
      return monacoApi.languages.CompletionItemKind.Keyword;
  }
}

function registerHoverAndDefinition(
  monacoApi: typeof Monaco,
  bridge: IntelligenceProviderBridge,
  disposables: Monaco.IDisposable[],
): void {
  disposables.push(
    monacoApi.languages.registerHoverProvider('nsx', {
      provideHover: async (model, position) => {
        const filePath = bridge.getPathForModel(model);
        const nsxCol = monacoColToNsxCol(
          model,
          position.lineNumber,
          position.column,
        );
        const res = await bridge.queryCursor(
          filePath,
          position.lineNumber,
          nsxCol,
        );
        const hover = res?.hover;
        if (!hover || model.isDisposed()) {
          return null;
        }
        const md = formatHoverMarkdown(
          hover,
          res ?? bridge.getLatestAnalysis(),
        );
        const span = hover.range;
        return {
          contents: [{ value: md }],
          ...(span
            ? {
                range: nsxSpanToMonacoRange(
                  model,
                  span.line,
                  span.column,
                  span.end_line || span.line,
                  span.end_column || span.column + 1,
                ),
              }
            : {}),
        };
      },
    }),
  );

  disposables.push(
    monacoApi.languages.registerDefinitionProvider('nsx', {
      provideDefinition: async (model, position) => {
        const filePath = bridge.getPathForModel(model);
        const nsxCol = monacoColToNsxCol(
          model,
          position.lineNumber,
          position.column,
        );
        const res = await bridge.queryCursor(
          filePath,
          position.lineNumber,
          nsxCol,
        );
        const def = res?.definition;
        if (!def) {
          return null;
        }
        const targetFile = def.file || filePath;
        const targetModel = bridge.getOrCreateModelForPath(targetFile);
        if (!targetModel || targetModel.isDisposed()) {
          return null;
        }
        return {
          uri: targetModel.uri,
          range: nsxSpanToMonacoRange(
            targetModel,
            def.line,
            def.column,
            def.end_line || def.line,
            def.end_column || def.column + 1,
          ),
        };
      },
    }),
  );
}

function buildQuickFixesForRange(
  markers: readonly FormattedMarkerDescriptor[],
  range: Monaco.IRange,
  bridge: IntelligenceProviderBridge,
): Monaco.languages.CodeAction[] {
  const actions: Monaco.languages.CodeAction[] = [];
  for (const marker of markers) {
    if (
      marker.fixits.length === 0 ||
      !rangesIntersect(
        range,
        marker.startLineNumber,
        marker.startColumn,
        marker.endLineNumber,
        marker.endColumn,
      )
    ) {
      continue;
    }
    const edits = marker.fixits
      .map((fx) => toFixItWorkspaceEdit(fx, marker, bridge))
      .filter((e): e is Monaco.languages.IWorkspaceTextEdit => e !== null);
    if (edits.length !== marker.fixits.length) {
      continue;
    }
    const label =
      marker.fixits[0]?.message ||
      marker.fixits[0]?.description ||
      `Apply NSX fix${marker.code ? ` (${marker.code})` : ''}`;
    actions.push({
      title: label,
      kind: 'quickfix',
      isPreferred: true,
      edit: { edits },
    });
  }
  return actions;
}

function registerQuickFixAndFormatting(
  monacoApi: typeof Monaco,
  bridge: IntelligenceProviderBridge,
  disposables: Monaco.IDisposable[],
): void {
  disposables.push(
    monacoApi.languages.registerCodeActionProvider('nsx', {
      provideCodeActions: (model, range) => {
        const filePath = bridge.getPathForModel(model);
        const markers = bridge.getMarkersForFile(filePath);
        return {
          actions: buildQuickFixesForRange(markers, range, bridge),
          dispose: () => {},
        };
      },
    }),
  );

  disposables.push(
    monacoApi.languages.registerDocumentFormattingEditProvider('nsx', {
      provideDocumentFormattingEdits: async (model) => {
        if (model.isDisposed()) {
          return [];
        }
        const versionBefore = model.getVersionId();
        const original = model.getValue();
        const formatted = await bridge.formatSource(original);
        if (
          model.isDisposed() ||
          model.getVersionId() !== versionBefore ||
          !formatted ||
          formatted === original
        ) {
          return [];
        }
        return [
          {
            range: model.getFullModelRange(),
            text: formatted,
          },
        ];
      },
    }),
  );
}

export function registerNsxIntelligenceProviders(
  monacoApi: typeof Monaco,
  bridge: IntelligenceProviderBridge,
): Monaco.IDisposable {
  const disposables: Monaco.IDisposable[] = [];

  registerHoverAndDefinition(monacoApi, bridge, disposables);
  registerQuickFixAndFormatting(monacoApi, bridge, disposables);

  disposables.push(
    monacoApi.languages.registerCompletionItemProvider('nsx', {
      provideCompletionItems: (model, position) => {
        const word = model.getWordUntilPosition(position);
        const range: Monaco.IRange = {
          startLineNumber: position.lineNumber,
          endLineNumber: position.lineNumber,
          startColumn: word.startColumn,
          endColumn: word.endColumn,
        };
        const candidates = buildCompletionCandidates(
          bridge.getLatestAnalysis(),
        );
        return {
          suggestions: candidates.map((c) => ({
            label: c.label,
            kind: mapCompletionKind(monacoApi, c.category),
            detail: c.detail,
            ...(c.documentation ? { documentation: c.documentation } : {}),
            insertText: c.insertText,
            range,
          })),
        };
      },
    }),
  );

  disposables.push(
    monacoApi.editor.registerEditorOpener({
      openCodeEditor: (_source, resource, selectionOrPosition) => {
        if (resource.scheme !== 'inmemory') {
          return false;
        }
        const targetPath = normalizeStudioPath(resource.path);
        const line = selectionOrPosition
          ? 'startLineNumber' in selectionOrPosition
            ? selectionOrPosition.startLineNumber
            : selectionOrPosition.lineNumber
          : 1;
        const col = selectionOrPosition
          ? 'startColumn' in selectionOrPosition
            ? selectionOrPosition.startColumn
            : selectionOrPosition.column
          : 1;
        const endLine =
          selectionOrPosition && 'endLineNumber' in selectionOrPosition
            ? selectionOrPosition.endLineNumber
            : undefined;
        const endCol =
          selectionOrPosition && 'endColumn' in selectionOrPosition
            ? selectionOrPosition.endColumn
            : undefined;
        bridge.openFileAtRange(targetPath, line, col, endLine, endCol);
        return true;
      },
    }),
  );

  return {
    dispose: () => {
      for (const d of disposables) {
        d.dispose();
      }
    },
  };
}

export function toMonacoMarkerSeverity(
  monacoApi: typeof Monaco,
  sev: FormattedMarkerDescriptor['severity'],
): Monaco.MarkerSeverity {
  switch (sev) {
    case 'error':
      return monacoApi.MarkerSeverity.Error;
    case 'warning':
      return monacoApi.MarkerSeverity.Warning;
    case 'hint':
      return monacoApi.MarkerSeverity.Hint;
    case 'info':
      return monacoApi.MarkerSeverity.Info;
  }
}

export function applyMarkersToModels(
  monacoApi: typeof Monaco,
  modelsByPath: ReadonlyMap<string, Monaco.editor.ITextModel>,
  markers: readonly FormattedMarkerDescriptor[],
): void {
  for (const [path, model] of modelsByPath.entries()) {
    const fileMarkers = markers
      .filter((m) => exactPathsMatch(m.file, path))
      .map((m) => ({
        severity: toMonacoMarkerSeverity(monacoApi, m.severity),
        startLineNumber: m.startLineNumber,
        startColumn: m.startColumn,
        endLineNumber: m.endLineNumber,
        endColumn: m.endColumn,
        message: m.message,
        code: m.code || undefined,
        source: m.specId ? `nsx (${m.specId})` : 'nsx',
      }));
    monacoApi.editor.setModelMarkers(model, 'nsx-wasm', fileMarkers);
  }
}
