// SPDX-License-Identifier: Apache-2.0
import type {
  AnalyzeResult,
  DebugSvResult,
  NsxVirtualFile,
  SimulateResult,
  VerifyResult,
} from '@nsx/wasm';
import type * as Monaco from 'monaco-editor';
import type { LiveWorkspaceBundle } from '../src/engineCoordinator.js';
import { createTextLineAccessor } from '../src/intelligence/textPosition.js';
import type {
  StudioCoordinatorLike,
  StudioWindowLike,
} from '../src/studioApp.js';

export interface Deferred<T> {
  promise: Promise<T>;
  resolve: (value: T | PromiseLike<T>) => void;
  reject: (reason?: unknown) => void;
}

export function createDeferred<T>(): Deferred<T> {
  let resolve!: (value: T | PromiseLike<T>) => void;
  let reject!: (reason?: unknown) => void;
  const promise = new Promise<T>((res, rej) => {
    resolve = res;
    reject = rej;
  });
  return { promise, resolve, reject };
}

export async function flushMicrotasks(turns = 6): Promise<void> {
  for (let i = 0; i < turns; i += 1) {
    await Promise.resolve();
  }
  await new Promise<void>((resolve) => setTimeout(resolve, 15));
}

class FakeClassList {
  private readonly classes = new Set<string>();

  syncFromString(raw: string): void {
    this.classes.clear();
    for (const token of raw.split(/\s+/).filter(Boolean)) {
      this.classes.add(token);
    }
  }

  toString(): string {
    return [...this.classes].join(' ');
  }

  toggle(token: string, force?: boolean): boolean {
    const next = force ?? !this.classes.has(token);
    if (next) {
      this.classes.add(token);
    } else {
      this.classes.delete(token);
    }
    return next;
  }

  contains(token: string): boolean {
    return this.classes.has(token);
  }
}

export class FakeElement {
  readonly tagName: string;
  readonly ownerDocument: FakeDocument;
  readonly style: Record<string, string> = {};
  readonly classList = new FakeClassList();
  readonly children: FakeElement[] = [];
  id = '';
  lang = 'en';
  type = '';
  title = '';
  value = '';
  checked = false;
  disabled = false;
  hidden = false;
  private ownText = '';
  private readonly attrs = new Map<string, string>();
  private readonly listeners = new Map<string, Set<(ev: unknown) => void>>();

  constructor(doc: FakeDocument, tagName: string) {
    this.ownerDocument = doc;
    this.tagName = tagName.toUpperCase();
  }

  get className(): string {
    return this.classList.toString();
  }

  set className(val: string) {
    this.classList.syncFromString(val);
  }

  get textContent(): string {
    if (this.children.length === 0) {
      return this.ownText;
    }
    return (
      this.ownText + this.children.map((child) => child.textContent).join('')
    );
  }

  set textContent(val: string) {
    this.children.length = 0;
    this.ownText = val;
  }

  setAttribute(name: string, val: string): void {
    this.attrs.set(name, val);
    if (name === 'id') {
      this.id = val;
    }
  }

  getAttribute(name: string): string | null {
    return this.attrs.get(name) ?? null;
  }

  removeAttribute(name: string): void {
    this.attrs.delete(name);
  }

  appendChild<T extends FakeElement>(child: T): T {
    this.children.push(child);
    return child;
  }

  append(...nodes: Array<FakeElement | string>): void {
    for (const node of nodes) {
      if (typeof node === 'string') {
        const span = this.ownerDocument.createElement('span');
        span.textContent = node;
        this.children.push(span);
      } else {
        this.children.push(node);
      }
    }
  }

  replaceChildren(...nodes: FakeElement[]): void {
    this.children.length = 0;
    this.ownText = '';
    this.children.push(...nodes);
  }

  addEventListener(eventType: string, cb: (ev: unknown) => void): void {
    const bucket = this.listeners.get(eventType) ?? new Set();
    bucket.add(cb);
    this.listeners.set(eventType, bucket);
  }

  dispatch(eventType: string, extra?: Record<string, unknown>): void {
    const ev = {
      type: eventType,
      preventDefault: () => {},
      stopPropagation: () => {},
      ...extra,
    };
    for (const cb of this.listeners.get(eventType) ?? []) {
      cb(ev);
    }
  }

  click(): void {
    this.dispatch('click');
  }

  focus(): void {}
  select(): void {}

  findAll(predicate: (el: FakeElement) => boolean): FakeElement[] {
    const hits: FakeElement[] = [];
    const visit = (node: FakeElement): void => {
      if (predicate(node)) {
        hits.push(node);
      }
      for (const child of node.children) {
        visit(child);
      }
    };
    visit(this);
    return hits;
  }
}

const STUDIO_REQUIRED_IDS: Array<[string, string]> = [
  ['nsx-version-pill', 'span'],
  ['nsx-sample-select', 'select'],
  ['nsx-top-select', 'select'],
  ['nsx-btn-format', 'button'],
  ['nsx-verify-bound', 'input'],
  ['nsx-verify-prove', 'input'],
  ['nsx-btn-verify', 'button'],
  ['nsx-sim-cycles', 'input'],
  ['nsx-btn-simulate', 'button'],
  ['nsx-btn-cancel', 'button'],
  ['nsx-btn-share', 'button'],
  ['nsx-toast', 'div'],
  ['nsx-file-tabs', 'div'],
  ['nsx-btn-add-file', 'button'],
  ['nsx-add-file-form', 'form'],
  ['nsx-new-file-input', 'input'],
  ['nsx-btn-cancel-add-file', 'button'],
  ['nsx-editor-host', 'div'],
  ['nsx-diag-count', 'span'],
  ['nsx-verify-badge', 'span'],
  ['nsx-sim-badge', 'span'],
  ['nsx-drawer-tab-diagnostics', 'button'],
  ['nsx-drawer-tab-verify', 'button'],
  ['nsx-drawer-tab-sim', 'button'],
  ['nsx-panel-diagnostics', 'div'],
  ['nsx-panel-verify', 'div'],
  ['nsx-panel-sim', 'div'],
  ['nsx-sim-summary', 'div'],
  ['nsx-sim-stdout', 'pre'],
  ['nsx-right-tab-diagram', 'button'],
  ['nsx-right-tab-waveform', 'button'],
  ['nsx-right-tab-visual', 'button'],
  ['nsx-right-tab-sv', 'button'],
  ['nsx-active-top-label', 'span'],
  ['nsx-right-content', 'div'],
  ['nsx-visual-host', 'div'],
  ['nsx-sv-status', 'span'],
  ['nsx-sv-editor-host', 'div'],
  ['nsx-engine-state', 'span'],
  ['nsx-cursor-status', 'span'],
  ['nsx-crossprobe-status', 'span'],
  ['nsx-tutorial-mode', 'select'],
  ['nsx-studio-lang', 'select'],
  ['nsx-btn-tutorial-toggle', 'button'],
  ['nsx-tutorial-bar', 'section'],
  ['nsx-tutorial-step-badge', 'span'],
  ['nsx-tutorial-dots', 'div'],
  ['nsx-tutorial-title', 'div'],
  ['nsx-tutorial-body', 'div'],
  ['nsx-btn-tutorial-action', 'button'],
  ['nsx-btn-tutorial-prev', 'button'],
  ['nsx-btn-tutorial-next', 'button'],
  ['nsx-btn-tutorial-close', 'button'],
];

export class FakeDocument {
  private readonly byId = new Map<string, FakeElement>();
  readonly documentElement: FakeElement;

  constructor() {
    this.documentElement = new FakeElement(this, 'html');
    for (const [id, tag] of STUDIO_REQUIRED_IDS) {
      const el = new FakeElement(this, tag);
      el.id = id;
      if (id === 'nsx-verify-bound') el.value = '10';
      if (id === 'nsx-sim-cycles') el.value = '30';
      if (id === 'nsx-btn-cancel' || id === 'nsx-toast') el.hidden = true;
      this.byId.set(id, el);
    }
  }

  createElement(tag: string): FakeElement {
    return new FakeElement(this, tag);
  }

  getElementById(id: string): FakeElement | null {
    return this.byId.get(id) ?? null;
  }
}

function lineColToOffset(text: string, line1: number, col1: number): number {
  let curLine = 1;
  let idx = 0;
  while (idx < text.length && curLine < line1) {
    if (text[idx] === '\r') {
      idx += text[idx + 1] === '\n' ? 2 : 1;
      curLine += 1;
    } else if (text[idx] === '\n') {
      idx += 1;
      curLine += 1;
    } else {
      idx += 1;
    }
  }
  let lineEnd = idx;
  while (
    lineEnd < text.length &&
    text[lineEnd] !== '\n' &&
    text[lineEnd] !== '\r'
  ) {
    lineEnd += 1;
  }
  return Math.min(lineEnd, idx + Math.max(0, col1 - 1));
}

export function applyTextEditsToSource(
  source: string,
  edits: ReadonlyArray<{ range: Monaco.IRange; text: string | null }>,
): string {
  const indexed = edits
    .map((edit) => ({
      start: lineColToOffset(
        source,
        edit.range.startLineNumber,
        edit.range.startColumn,
      ),
      end: lineColToOffset(
        source,
        edit.range.endLineNumber,
        edit.range.endColumn,
      ),
      text: edit.text ?? '',
    }))
    .sort((a, b) => b.start - a.start || b.end - a.end);

  let next = source;
  for (const item of indexed) {
    next = next.slice(0, item.start) + item.text + next.slice(item.end);
  }
  return next;
}

export interface FakeMonacoHarness {
  monacoApi: typeof Monaco;
  markersByUri: Map<string, Monaco.editor.IMarkerData[]>;
  getHoverProvider(): Monaco.languages.HoverProvider | null;
  getDefinitionProvider(): Monaco.languages.DefinitionProvider | null;
  getCodeActionProvider(): Monaco.languages.CodeActionProvider | null;
  getFormattingProvider():
    | Monaco.languages.DocumentFormattingEditProvider
    | null;
}

function createFakeTextModel(
  initialValue: string,
  uri: Monaco.Uri,
  onDisposed: () => void,
): Monaco.editor.ITextModel {
  let content = initialValue;
  let versionId = 1;
  let disposed = false;
  const listeners = new Set<() => void>();

  const notify = (): void => {
    for (const fn of listeners) {
      fn();
    }
  };

  return {
    uri,
    getValue: () => content,
    setValue: (val: string) => {
      content = val;
      versionId += 1;
      notify();
    },
    getVersionId: () => versionId,
    isDisposed: () => disposed,
    getLineCount: () => createTextLineAccessor(content).getLineCount(),
    getLineContent: (ln: number) =>
      createTextLineAccessor(content).getLineContent(ln),
    getFullModelRange: () => {
      const acc = createTextLineAccessor(content);
      const last = Math.max(1, acc.getLineCount());
      return {
        startLineNumber: 1,
        startColumn: 1,
        endLineNumber: last,
        endColumn: acc.getLineContent(last).length + 1,
      } as Monaco.Range;
    },
    getWordUntilPosition: (pos: Monaco.IPosition) => ({
      word: '',
      startColumn: pos.column,
      endColumn: pos.column,
    }),
    pushEditOperations: (
      _before: unknown,
      edits: Monaco.editor.IIdentifiedSingleEditOperation[],
    ) => {
      content = applyTextEditsToSource(content, edits);
      versionId += 1;
      notify();
      return null;
    },
    onDidChangeContent: (cb: () => void) => {
      listeners.add(cb);
      return { dispose: () => listeners.delete(cb) };
    },
    dispose: () => {
      disposed = true;
      listeners.clear();
      onDisposed();
    },
  } as unknown as Monaco.editor.ITextModel;
}

export function createFakeMonacoHarness(): FakeMonacoHarness {
  const modelsByUri = new Map<string, Monaco.editor.ITextModel>();
  const markersByUri = new Map<string, Monaco.editor.IMarkerData[]>();
  let hoverProvider: Monaco.languages.HoverProvider | null = null;
  let definitionProvider: Monaco.languages.DefinitionProvider | null = null;
  let codeActionProvider: Monaco.languages.CodeActionProvider | null = null;
  let formattingProvider:
    | Monaco.languages.DocumentFormattingEditProvider
    | null = null;

  class FakeRange {
    constructor(
      public readonly startLineNumber: number,
      public readonly startColumn: number,
      public readonly endLineNumber: number,
      public readonly endColumn: number,
    ) {}
  }

  const parseUri = (raw: string): Monaco.Uri => {
    const match = /^([a-z0-9+.-]+):\/\/[^/]*(\/.*)$/i.exec(raw);
    return {
      scheme: match?.[1] ?? 'inmemory',
      path: match?.[2] ?? raw,
      toString: () => raw,
    } as unknown as Monaco.Uri;
  };

  const monacoApi = {
    Range: FakeRange,
    Uri: { parse: parseUri },
    MarkerSeverity: { Hint: 1, Info: 2, Warning: 4, Error: 8 },
    languages: {
      CompletionItemKind: {
        Module: 1,
        Variable: 2,
        Struct: 3,
        Function: 4,
        Keyword: 5,
      },
      register: () => {},
      setLanguageConfiguration: () => ({ dispose: () => {} }),
      setMonarchTokensProvider: () => ({ dispose: () => {} }),
      registerHoverProvider: (
        _lang: string,
        provider: Monaco.languages.HoverProvider,
      ) => {
        hoverProvider = provider;
        return { dispose: () => {} };
      },
      registerDefinitionProvider: (
        _lang: string,
        provider: Monaco.languages.DefinitionProvider,
      ) => {
        definitionProvider = provider;
        return { dispose: () => {} };
      },
      registerCodeActionProvider: (
        _lang: string,
        provider: Monaco.languages.CodeActionProvider,
      ) => {
        codeActionProvider = provider;
        return { dispose: () => {} };
      },
      registerDocumentFormattingEditProvider: (
        _lang: string,
        provider: Monaco.languages.DocumentFormattingEditProvider,
      ) => {
        formattingProvider = provider;
        return { dispose: () => {} };
      },
      registerCompletionItemProvider: () => ({ dispose: () => {} }),
    },
    editor: {
      ShowLightbulbIconMode: { On: 'on' },
      createModel: (val: string, _lang?: string, uri?: Monaco.Uri) => {
        const resolvedUri =
          uri ?? parseUri(`inmemory://studio/anon_${modelsByUri.size}.nsx`);
        const key = resolvedUri.toString();
        const model = createFakeTextModel(val, resolvedUri, () => {
          if (modelsByUri.get(key) === model) {
            modelsByUri.delete(key);
          }
        });
        modelsByUri.set(key, model);
        return model;
      },
      getModel: (uri: Monaco.Uri) => modelsByUri.get(uri.toString()) ?? null,
      setModelMarkers: (
        model: Monaco.editor.ITextModel,
        _owner: string,
        markers: Monaco.editor.IMarkerData[],
      ) => {
        markersByUri.set(model.uri.toString(), markers);
      },
      registerEditorOpener: () => ({ dispose: () => {} }),
      create: (
        _host: HTMLElement,
        opts?: Monaco.editor.IStandaloneEditorConstructionOptions,
      ) => {
        let activeModel: Monaco.editor.ITextModel | null = opts?.model ?? null;
        let position = { lineNumber: 1, column: 1 };
        const cursorListeners = new Set<
          (ev: { position: { lineNumber: number; column: number } }) => void
        >();
        return {
          createDecorationsCollection: () => ({
            set: () => [],
            clear: () => {},
          }),
          getModel: () => activeModel,
          setModel: (m: Monaco.editor.ITextModel | null) => {
            activeModel = m;
          },
          getPosition: () => position,
          setPosition: (pos: { lineNumber: number; column: number }) => {
            position = pos;
            for (const cb of cursorListeners) {
              cb({ position });
            }
          },
          revealLineInCenter: () => {},
          onDidChangeCursorPosition: (
            cb: (ev: {
              position: { lineNumber: number; column: number };
            }) => void,
          ) => {
            cursorListeners.add(cb);
            return { dispose: () => cursorListeners.delete(cb) };
          },
          layout: () => {},
          focus: () => {},
        };
      },
    },
  } as unknown as typeof Monaco;

  return {
    monacoApi,
    markersByUri,
    getHoverProvider: () => hoverProvider,
    getDefinitionProvider: () => definitionProvider,
    getCodeActionProvider: () => codeActionProvider,
    getFormattingProvider: () => formattingProvider,
  };
}

export function createFakeWindow(initialHash = ''): StudioWindowLike & {
  fireHashChange(): void;
} {
  const hashListeners = new Set<() => void>();
  const loc = {
    _hash: initialHash,
    get hash(): string {
      return this._hash;
    },
    set hash(val: string) {
      this._hash = val === '' || val.startsWith('#') ? val : `#${val}`;
    },
    get href(): string {
      return `http://127.0.0.1:8080/${this._hash}`;
    },
  };
  return {
    location: loc,
    addEventListener: (_type: 'hashchange', cb: () => void) => {
      hashListeners.add(cb);
    },
    fireHashChange: () => {
      for (const cb of hashListeners) {
        cb();
      }
    },
  };
}

export function makeEmptyAnalysis(
  modules: AnalyzeResult['modules'] = [],
  diagnostics: AnalyzeResult['diagnostics'] = [],
): AnalyzeResult {
  return {
    ok: diagnostics.every((d) => d.severity !== 'error'),
    errorMessage: '',
    diagnostics,
    symbols: [],
    references: [],
    modules,
    hover: null,
    definition: null,
    queryResults: [],
  };
}

export function makeLiveBundle(
  resolvedTop: string,
  modules: AnalyzeResult['modules'] = [],
  diagnostics: AnalyzeResult['diagnostics'] = [],
): LiveWorkspaceBundle {
  const svPreview: DebugSvResult = {
    ok: true,
    topModule: resolvedTop,
    sv: `module ${resolvedTop}; endmodule\n`,
    debugMap: null,
    diagnostics: [],
    errorMessage: '',
  };
  return {
    analysis: makeEmptyAnalysis(modules, diagnostics),
    resolvedTop,
    diagrams: {},
    svPreview,
  };
}

export function createStubCoordinator(
  overrides?: Partial<StudioCoordinatorLike>,
): StudioCoordinatorLike {
  return {
    initEngine: async () => '1.0.0',
    getVersion: () => '1.0.0',
    cancelLiveRefresh: () => {},
    cancelActiveAction: () => {},
    analyzeModules: async (_files: readonly NsxVirtualFile[], top: string) =>
      makeEmptyAnalysis(
        top
          ? [
              {
                name: top,
                file: 'src/Main.nsx',
                line: 1,
                column: 1,
                is_interface: false,
                is_simulation: false,
                has_parse_error: false,
                ports: [],
                states: [],
              },
            ]
          : [],
      ),
    runLiveWorkspaceRefresh: async (
      _files: readonly NsxVirtualFile[],
      requestedTop: string,
    ) => makeLiveBundle(requestedTop || 'Counter'),
    runVerify: async (): Promise<VerifyResult> => ({
      ok: true,
      passed: true,
      selectedModule: 'Counter',
      overallStatus: 'SAFE',
      violationCycle: null,
      report: {
        module: 'Counter',
        bound: 10,
        prove: false,
        overall_status: 'SAFE',
        properties: [],
      },
      vcd: '',
      waveform: null,
      diagnostics: [],
      errorMessage: '',
    }),
    runSimulate: async (): Promise<{
      simResult: SimulateResult;
      simDebugSv: DebugSvResult;
    }> => ({
      simResult: {
        ok: true,
        passed: true,
        selectedModule: 'TbCounter',
        stopReason: 'finish',
        cyclesExecuted: 12,
        stdout: 'ok\n',
        report: null,
        vcd: '',
        waveform: null,
        diagnostics: [],
        errorMessage: '',
      },
      simDebugSv: {
        ok: true,
        topModule: 'TbCounter',
        sv: 'module TbCounter; endmodule\n',
        debugMap: null,
        diagnostics: [],
        errorMessage: '',
      },
    }),
    queryCursor: async () => null,
    formatSource: async (src: string) => src,
    ...overrides,
  };
}
