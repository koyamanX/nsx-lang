// SPDX-License-Identifier: Apache-2.0
import {
  CrossProbeController,
  mountNsxWorkspace,
  type DebugMapJson as UiDebugMapJson,
  type DiagramGraphJson as UiDiagramGraphJson,
  type DiagramKind as UiDiagramKind,
  type MountedNsxWorkspace,
  type SourceLocation as UiSourceLocation,
} from '@nsx/ui';
import {
  NsxCancelledError,
  type AnalyzeResult,
  type DebugSvResult,
  type FixItHint,
  type NsxVirtualFile,
  type SemanticModuleInfo,
  type SimulateResult,
  type VerifyResult,
} from '@nsx/wasm';
import type * as Monaco from 'monaco-editor';
import {
  StudioEngineCoordinator,
  isAbortError,
  pickSimulationTopModule,
  type LiveWorkspaceBundle,
} from './engineCoordinator.js';
import {
  exactPathsMatch,
  normalizeStudioPath,
  toMarkerDescriptor,
  type FormattedMarkerDescriptor,
} from './intelligence/formatters.js';
import {
  applyMarkersToModels,
  registerNsxIntelligenceProviders,
} from './intelligence/monacoProviders.js';
import {
  monacoColToNsxCol,
  nsxColToMonacoCol,
  nsxSpanToMonacoRange,
} from './intelligence/textPosition.js';
import { registerStudioLanguages } from './languages/registerLanguages.js';
import {
  DEFAULT_SAMPLE_ID,
  STUDIO_SAMPLES,
  getSampleById,
  sampleToProject,
} from './samples.js';
import {
  resolveStudioDomRefs,
  type RightViewMode,
  type StudioDomRefs,
} from './ui/domRefs.js';
import {
  renderDiagnosticsDrawer,
  renderSimDrawer,
  renderVerifyDrawer,
  setActiveDrawerTab,
  setRightViewMode,
  updateCrossProbeStatus,
  updateEngineStatusPill,
} from './ui/drawerView.js';
import {
  StudioTutorialController,
  detectInitialStudioLocale,
} from './ui/tutorialController.js';
import type {
  StudioLocale,
  TutorialStepAction,
  TutorialViewPreset,
} from './ui/tutorialData.js';
import {
  formatProjectHash,
  parseStudioLocationHash,
  type ParsedStudioHash,
  type SharedStudioProject,
  type StudioAutorunAction,
} from './urlCodec.js';
import { WorkspaceModelManager } from './workspaceModels.js';

const CUSTOM_PROJECT_OPTION = '__custom__';

export interface StudioCoordinatorLike {
  initEngine(): Promise<string>;
  getVersion(): string;
  setEdition?(edition: '1.0' | '1.1'): void;
  cancelLiveRefresh(): void;
  cancelActiveAction(): void;
  analyzeModules(
    files: readonly NsxVirtualFile[],
    top: string,
    signal?: AbortSignal,
  ): Promise<AnalyzeResult>;
  runLiveWorkspaceRefresh(
    files: readonly NsxVirtualFile[],
    requestedTop: string,
  ): Promise<LiveWorkspaceBundle>;
  runVerify(
    files: readonly NsxVirtualFile[],
    top: string,
    bound: number,
    prove: boolean,
    signal?: AbortSignal,
  ): Promise<VerifyResult>;
  runSimulate(
    files: readonly NsxVirtualFile[],
    simTop: string,
    maxCycles: number,
    signal?: AbortSignal,
  ): Promise<{ simResult: SimulateResult; simDebugSv: DebugSvResult }>;
  queryCursor(
    files: readonly NsxVirtualFile[],
    top: string,
    file: string,
    line: number,
    column: number,
  ): Promise<AnalyzeResult | null>;
  formatSource(source: string): Promise<string>;
}

export interface StudioWindowLike {
  location: { hash: string; href: string; search?: string };
  addEventListener(type: 'hashchange', listener: () => void): void;
  navigator?: {
    clipboard?: { writeText?: (text: string) => Promise<void> };
    languages?: readonly string[];
    language?: string;
  };
}

export interface NsxStudioAppOptions {
  coordinator?: StudioCoordinatorLike;
  windowTarget?: StudioWindowLike;
  parseLocationHash?: (hash: string) => Promise<ParsedStudioHash>;
  mountVisual?: typeof mountNsxWorkspace;
}

interface ActiveActionToken {
  id: number;
  kind: 'verify' | 'sim';
  controller: AbortController;
}

function raceWithAbort<T>(promise: Promise<T>, signal: AbortSignal): Promise<T> {
  if (signal.aborted) {
    return Promise.reject(new NsxCancelledError());
  }
  return new Promise<T>((resolve, reject) => {
    const onAbort = (): void => reject(new NsxCancelledError());
    signal.addEventListener('abort', onAbort, { once: true });
    promise.then(
      (value) => {
        signal.removeEventListener('abort', onAbort);
        resolve(value);
      },
      (err) => {
        signal.removeEventListener('abort', onAbort);
        reject(err);
      },
    );
  });
}

export class NsxStudioApp {
  private readonly monacoApi: typeof Monaco;
  private readonly win: StudioWindowLike;
  private readonly parseHashFn: (hash: string) => Promise<ParsedStudioHash>;
  private readonly refs: StudioDomRefs;
  private readonly coordinator: StudioCoordinatorLike;
  private readonly editor: Monaco.editor.IStandaloneCodeEditor;
  private readonly svEditor: Monaco.editor.IStandaloneCodeEditor;
  private readonly svModel: Monaco.editor.ITextModel;
  private readonly workspaceModels: WorkspaceModelManager;
  private readonly crossProbeStore: CrossProbeController;
  private readonly mountedVisual: MountedNsxWorkspace;
  private readonly probeDecorations: Monaco.editor.IEditorDecorationsCollection;
  private readonly svProbeDecorations: Monaco.editor.IEditorDecorationsCollection;
  private readonly tutorial: StudioTutorialController;

  private latestAnalysis: AnalyzeResult | null = null;
  private latestVerifyResult: VerifyResult | null = null;
  private latestSimResult: SimulateResult | null = null;
  private analysisRevision = -1;
  private latestMarkers: FormattedMarkerDescriptor[] = [];
  private selectedTop = '';
  private selectedEdition: '1.0' | '1.1' = '1.0';
  private projectTitle = 'NSX Web Studio Project';
  private debounceTimer: ReturnType<typeof setTimeout> | null = null;
  private toastTimer: ReturnType<typeof setTimeout> | null = null;
  private suppressCursorSync = false;
  private lastSelfWrittenHash = '';
  private navigationEpoch = 0;
  private workspaceRevision = 0;
  private nextActionId = 0;
  private currentAction: ActiveActionToken | null = null;
  private inFlightRefresh: { rev: number; promise: Promise<boolean> } | null =
    null;
  private engineReady = false;

  constructor(
    doc: Document,
    monacoApi: typeof Monaco,
    options?: NsxStudioAppOptions,
  ) {
    this.monacoApi = monacoApi;
    this.win = options?.windowTarget ?? globalThis.window;
    this.parseHashFn = options?.parseLocationHash ?? parseStudioLocationHash;
    this.coordinator = options?.coordinator ?? new StudioEngineCoordinator();
    registerStudioLanguages(monacoApi);
    this.refs = resolveStudioDomRefs(doc);

    this.editor = this.createMainEditor();
    this.probeDecorations = this.editor.createDecorationsCollection();
    const sv = this.createSvPreviewEditor();
    this.svModel = sv.model;
    this.svEditor = sv.editor;
    this.svProbeDecorations = this.svEditor.createDecorationsCollection();

    this.workspaceModels = new WorkspaceModelManager(
      monacoApi,
      this.editor,
      this.refs.fileTabs,
      {
        onContentChanged: () => this.onWorkspaceSourceEdited(),
        onActiveFileChanged: () => this.updateCursorReadout(),
      },
    );

    this.crossProbeStore = new CrossProbeController({
      activeDiagramKind: 'activity',
      onRevealSource: (ev) => {
        this.revealNsxLocationInEditor(ev.file, ev.line, ev.column, true);
      },
      onSelectionChange: (snap) => {
        updateCrossProbeStatus(this.refs, snap);
        this.syncSvPreviewHighlight(snap.activeSource);
      },
    });
    const mountFn = options?.mountVisual ?? mountNsxWorkspace;
    this.mountedVisual = mountFn(this.refs.visualHost, {
      store: this.crossProbeStore,
    });

    this.populateSampleSelector();
    this.registerEditorAndLanguageHooks();
    this.bindToolbarEvents();
    this.tutorial = new StudioTutorialController(
      doc,
      detectInitialStudioLocale(this.win),
      {
        onSelectSample: (sampleId) => {
          this.navigationEpoch += 1;
          this.loadSample(sampleId);
          void this.refreshLiveWorkspace();
        },
        getCurrentSampleId: () => this.refs.sampleSelect.value,
        onApplyViewPreset: (preset) => {
          this.applyTutorialViewPreset(preset);
        },
        onExecuteAction: (act) => {
          void this.executeTutorialStepAction(act);
        },
        onLocaleChanged: (loc) => {
          this.refreshLocalizedDrawers(loc);
        },
        onLayoutChanged: () => {
          this.mountedVisual.render();
          this.editor.layout();
          this.svEditor.layout();
        },
      },
    );
  }

  private createMainEditor(): Monaco.editor.IStandaloneCodeEditor {
    return this.monacoApi.editor.create(this.refs.editorHost, {
      theme: 'vs-dark',
      automaticLayout: true,
      minimap: { enabled: false },
      fontSize: 13,
      tabSize: 4,
      insertSpaces: true,
      scrollBeyondLastLine: false,
      glyphMargin: true,
      lightbulb: {
        enabled: this.monacoApi.editor.ShowLightbulbIconMode.On,
      },
    });
  }

  private createSvPreviewEditor(): {
    model: Monaco.editor.ITextModel;
    editor: Monaco.editor.IStandaloneCodeEditor;
  } {
    const model = this.monacoApi.editor.createModel(
      '// Waiting for NSX Wasm compiler...\n',
      'systemverilog',
      this.monacoApi.Uri.parse('inmemory://preview/debug_preview.sv'),
    );
    const editor = this.monacoApi.editor.create(this.refs.svEditorHost, {
      model,
      theme: 'vs-dark',
      readOnly: true,
      automaticLayout: true,
      minimap: { enabled: false },
      fontSize: 12,
      scrollBeyondLastLine: false,
    });
    return { model, editor };
  }

  async start(): Promise<void> {
    const navEpoch = ++this.navigationEpoch;
    this.win.addEventListener('hashchange', () => {
      if (
        this.lastSelfWrittenHash !== '' &&
        this.win.location.hash === this.lastSelfWrittenHash
      ) {
        this.lastSelfWrittenHash = '';
        return;
      }
      this.lastSelfWrittenHash = '';
      void this.onExternalHashChange();
    });

    const hydrated = await this.hydrateFromLocationHash(
      this.win.location.hash,
      navEpoch,
    );
    if (navEpoch !== this.navigationEpoch) {
      return;
    }
    if (hydrated.locale) {
      this.tutorial.setLocale(hydrated.locale);
    }
    this.tutorial.syncForParsedHash(hydrated.hasDeepLink, true);

    try {
      const ver = await this.coordinator.initEngine();
      this.engineReady = true;
      this.refs.versionPill.textContent = `v${ver}`;
      if (!this.currentAction) {
        updateEngineStatusPill(this.refs, 'ready', `Ready (NSX ${ver})`);
      }
    } catch (err) {
      const msg = err instanceof Error ? err.message : String(err);
      updateEngineStatusPill(this.refs, 'error', `Wasm Error: ${msg}`);
      return;
    }

    if (navEpoch !== this.navigationEpoch) {
      return;
    }
    const refreshed = await this.refreshLiveWorkspace();
    if (!refreshed || navEpoch !== this.navigationEpoch) {
      return;
    }
    if (hydrated.autorun) {
      await this.executeAutorun(hydrated.autorun);
    }
  }

  private async onExternalHashChange(): Promise<void> {
    const navEpoch = ++this.navigationEpoch;
    const hydrated = await this.hydrateFromLocationHash(
      this.win.location.hash,
      navEpoch,
    );
    if (navEpoch !== this.navigationEpoch) {
      return;
    }
    if (hydrated.locale) {
      this.tutorial.setLocale(hydrated.locale);
    }
    this.tutorial.syncForParsedHash(hydrated.hasDeepLink, false);
    const refreshed = await this.refreshLiveWorkspace();
    if (!refreshed || navEpoch !== this.navigationEpoch) {
      return;
    }
    if (hydrated.autorun) {
      await this.executeAutorun(hydrated.autorun);
    }
  }

  private populateSampleSelector(): void {
    const doc = this.refs.sampleSelect.ownerDocument;
    const opts: HTMLOptionElement[] = [];
    for (const sample of STUDIO_SAMPLES) {
      const opt = doc.createElement('option');
      opt.value = sample.id;
      opt.textContent = `[${sample.badge}] ${sample.title}`;
      opts.push(opt);
    }
    const customOpt = doc.createElement('option');
    customOpt.value = CUSTOM_PROJECT_OPTION;
    customOpt.textContent = '[Shared] Custom URL Project';
    customOpt.hidden = true;
    opts.push(customOpt);
    this.refs.sampleSelect.replaceChildren(...opts);
  }

  private loadSample(sampleId: string): void {
    const sample = getSampleById(sampleId) ?? getSampleById(DEFAULT_SAMPLE_ID)!;
    this.refs.sampleSelect.value = sample.id;
    this.refs.verifyBoundInput.value = String(sample.defaultVerifyBound);
    this.refs.verifyProveInput.checked = sample.expectVerifyStatus === 'PROVED';
    this.refs.simCyclesInput.value = String(sample.defaultMaxCycles);
    this.applyProjectToWorkspace(sampleToProject(sample), false);
  }

  private applyProjectToWorkspace(
    project: SharedStudioProject,
    markCustom: boolean,
  ): void {
    this.workspaceModels.loadFiles(project.files, project.activeFile);
    this.clearPendingLiveRefresh();
    this.workspaceRevision += 1;
    this.abortActiveActionForWorkspaceChange();
    this.latestAnalysis = null;
    this.latestVerifyResult = null;
    this.latestSimResult = null;
    this.analysisRevision = -1;
    this.latestMarkers = [];

    this.projectTitle = project.title ?? 'NSX Web Studio Project';
    this.selectedTop = project.top ?? '';
    this.selectedEdition = project.edition === '1.1' ? '1.1' : '1.0';
    this.coordinator.setEdition?.(this.selectedEdition);
    if (markCustom) {
      this.refs.sampleSelect.value = CUSTOM_PROJECT_OPTION;
      this.refs.verifyBoundInput.value = '10';
      this.refs.verifyProveInput.checked = Boolean(project.prove);
      this.refs.simCyclesInput.value = '30';
    }
    this.crossProbeStore.setActiveDiagramKind('activity');
    this.crossProbeStore.setWaveform(null);
    this.probeDecorations.clear();
    this.svProbeDecorations.clear();
    if (this.getRightViewMode() === 'waveform') {
      this.switchRightView('diagram');
    }
    const loc = this.tutorial.getLocale();
    renderVerifyDrawer(
      this.refs,
      null,
      (f, l, c) => this.revealNsxLocationInEditor(f, l, c, false),
      loc,
    );
    renderSimDrawer(this.refs, null, loc);
  }

  private handleInvalidHashRecovery(message: string): {
    hasDeepLink: boolean;
    autorun?: StudioAutorunAction;
    locale?: StudioLocale;
  } {
    this.showToast(`Invalid shared URL payload: ${message}`);
    if (this.workspaceModels.getVirtualFiles().length === 0) {
      this.loadSample(DEFAULT_SAMPLE_ID);
    }
    return { hasDeepLink: false };
  }

  private async hydrateFromLocationHash(
    hash: string,
    navEpoch: number,
  ): Promise<{
    hasDeepLink: boolean;
    autorun?: StudioAutorunAction;
    locale?: StudioLocale;
  }> {
    const parsed = await this.parseHashFn(hash);
    if (navEpoch !== this.navigationEpoch) {
      return { hasDeepLink: false };
    }
    if (parsed.kind === 'project') {
      try {
        this.applyProjectToWorkspace(parsed.project, true);
        return {
          hasDeepLink: true,
          ...(parsed.autorun ? { autorun: parsed.autorun } : {}),
          ...(parsed.locale ? { locale: parsed.locale } : {}),
        };
      } catch (err) {
        const msg = err instanceof Error ? err.message : String(err);
        return this.handleInvalidHashRecovery(msg);
      }
    }
    if (parsed.kind === 'sample') {
      const hit = getSampleById(parsed.sampleId);
      if (!hit) {
        this.showToast(`Unknown sample '${parsed.sampleId}'; loaded default.`);
      }
      this.loadSample(hit?.id ?? DEFAULT_SAMPLE_ID);
      return {
        hasDeepLink: true,
        ...(parsed.autorun ? { autorun: parsed.autorun } : {}),
        ...(parsed.locale ? { locale: parsed.locale } : {}),
      };
    }
    if (parsed.kind === 'error') {
      return this.handleInvalidHashRecovery(parsed.message);
    }
    this.loadSample(DEFAULT_SAMPLE_ID);
    return {
      hasDeepLink: false,
      ...(parsed.locale ? { locale: parsed.locale } : {}),
    };
  }

  private async executeAutorun(action: StudioAutorunAction): Promise<void> {
    if (action === 'verify') {
      await this.handleVerifyClick();
    } else if (action === 'sim') {
      await this.handleSimulateClick();
    } else if (action === 'diagram') {
      this.switchRightView('diagram');
      this.mountedVisual.render();
    } else if (action === 'analyze') {
      setActiveDrawerTab(this.refs, 'diagnostics');
    }
  }

  private applyTutorialViewPreset(preset: TutorialViewPreset): void {
    if (preset.diagramKind) {
      this.crossProbeStore.setActiveDiagramKind(preset.diagramKind);
    }
    if (preset.drawerTab) {
      setActiveDrawerTab(this.refs, preset.drawerTab);
    }
    if (preset.rightView) {
      this.switchRightView(preset.rightView);
    }
  }

  private refreshLocalizedDrawers(loc: StudioLocale): void {
    if (this.latestMarkers.length === 0) {
      renderDiagnosticsDrawer(
        this.refs,
        [],
        {
          onJumpToLocation: (f, l, c) =>
            this.revealMonacoLocationInEditor(f, l, c, false),
          onApplyFixIt: (fixits, file, versions) =>
            this.applyFixIts(fixits, file, versions),
        },
        loc,
      );
    }
    renderVerifyDrawer(
      this.refs,
      this.latestVerifyResult,
      (f, l, c) => this.revealNsxLocationInEditor(f, l, c, false),
      loc,
    );
    renderSimDrawer(this.refs, this.latestSimResult, loc);
  }

  private syncSvPreviewHighlight(loc: UiSourceLocation | null): void {
    if (!loc || !loc.file || loc.line <= 0) {
      this.svProbeDecorations.clear();
      return;
    }
    const base = normalizeStudioPath(loc.file).split('/').pop() ?? '';
    if (!base) {
      this.svProbeDecorations.clear();
      return;
    }
    const marker = `// ${base}:${loc.line}`;
    const lineCount = this.svModel.getLineCount();
    const matchedLines: number[] = [];
    for (let ln = 1; ln <= lineCount; ln += 1) {
      const text = this.svModel.getLineContent(ln);
      if (text.trimEnd().endsWith(marker)) {
        matchedLines.push(ln);
      }
    }
    if (matchedLines.length === 0) {
      this.svProbeDecorations.clear();
      return;
    }
    this.svProbeDecorations.set(
      matchedLines.map((ln) => ({
        range: new this.monacoApi.Range(ln, 1, ln, 1),
        options: {
          isWholeLine: true,
          className: 'nsx-crossprobe-line-highlight',
        },
      })),
    );
    this.svEditor.revealLineInCenter(matchedLines[0]!);
  }

  private async executeTutorialStepAction(
    act: TutorialStepAction,
  ): Promise<void> {
    if (act.kind === 'crossprobe-demo') {
      this.switchRightView(act.rightView ?? 'diagram');
      const activeFile = this.workspaceModels.getActiveFilePath();
      if (activeFile) {
        this.revealMonacoLocationInEditor(activeFile, 14, 5, false);
        this.crossProbeStore.selectSourceLocation(activeFile, 14, 5);
      }
      return;
    }
    if (act.kind === 'run-verify') {
      if (act.sampleId && this.refs.sampleSelect.value !== act.sampleId) {
        this.navigationEpoch += 1;
        this.loadSample(act.sampleId);
        await this.refreshLiveWorkspace();
      }
      if (typeof act.prove === 'boolean') {
        this.refs.verifyProveInput.checked = act.prove;
      }
      await this.handleVerifyClick(act.rightViewAfter);
      return;
    }
    if (act.kind === 'run-sim') {
      if (act.sampleId && this.refs.sampleSelect.value !== act.sampleId) {
        this.navigationEpoch += 1;
        this.loadSample(act.sampleId);
        await this.refreshLiveWorkspace();
      }
      if (act.diagramKind) {
        this.crossProbeStore.setActiveDiagramKind(act.diagramKind);
      }
      await this.handleSimulateClick(act.rightViewAfter);
      return;
    }
    if (act.kind === 'share-demo') {
      await this.handleShareClick();
    }
  }

  private registerEditorAndLanguageHooks(): void {
    registerNsxIntelligenceProviders(this.monacoApi, {
      getLatestAnalysis: () => this.latestAnalysis,
      getPathForModel: (m) => this.workspaceModels.getPathForModel(m),
      getOrCreateModelForPath: (p) =>
        this.workspaceModels.findModelByPath(p)?.model ?? null,
      getExactModelForPath: (p) => this.workspaceModels.getExactModel(p),
      getMarkersForFile: (filePath) =>
        this.latestMarkers.filter((m) => exactPathsMatch(m.file, filePath)),
      queryCursor: (file, line, col) =>
        this.coordinator.queryCursor(
          this.workspaceModels.getVirtualFiles(),
          this.selectedTop,
          file,
          line,
          col,
        ),
      formatSource: (src) => this.coordinator.formatSource(src),
      openFileAtRange: (file, line, col) => {
        this.revealMonacoLocationInEditor(file, line, col, false);
      },
    });

    this.editor.onDidChangeCursorPosition((ev) => {
      this.updateCursorReadout();
      if (this.suppressCursorSync) {
        return;
      }
      const activeFile = this.workspaceModels.getActiveFilePath();
      if (activeFile) {
        const model = this.editor.getModel();
        const nsxCol = monacoColToNsxCol(
          model,
          ev.position.lineNumber,
          ev.position.column,
        );
        this.crossProbeStore.selectSourceLocation(
          activeFile,
          ev.position.lineNumber,
          nsxCol,
        );
      }
    });
  }

  private bindToolbarEvents(): void {
    this.refs.sampleSelect.addEventListener('change', () => {
      const val = this.refs.sampleSelect.value;
      if (val && val !== CUSTOM_PROJECT_OPTION) {
        this.navigationEpoch += 1;
        this.loadSample(val);
        void this.refreshLiveWorkspace();
      }
    });

    this.refs.topSelect.addEventListener('change', () => {
      this.selectedTop = this.refs.topSelect.value;
      this.workspaceRevision += 1;
      this.abortActiveActionForWorkspaceChange();
      void this.refreshLiveWorkspace();
    });

    this.refs.btnFormat.addEventListener('click', () => {
      void this.handleFormatClick();
    });
    this.refs.btnVerify.addEventListener('click', () => {
      void this.handleVerifyClick();
    });
    this.refs.btnSimulate.addEventListener('click', () => {
      void this.handleSimulateClick();
    });
    this.refs.btnCancel.addEventListener('click', () => {
      this.cancelActiveActionByUser();
    });
    this.refs.btnShare.addEventListener('click', () => {
      void this.handleShareClick();
    });

    this.bindFileAndPaneTabEvents();
  }

  private bindFileAndPaneTabEvents(): void {
    this.refs.btnAddFile.addEventListener('click', () => {
      this.refs.addFileForm.hidden = false;
      this.refs.newFileInput.value = `src/Module${this.workspaceModels.getVirtualFiles().length + 1}.nsx`;
      this.refs.newFileInput.focus();
      this.refs.newFileInput.select();
    });
    this.refs.btnCancelAddFile.addEventListener('click', () => {
      this.refs.addFileForm.hidden = true;
    });
    this.refs.addFileForm.addEventListener('submit', (ev) => {
      ev.preventDefault();
      const added = this.workspaceModels.addFile(this.refs.newFileInput.value);
      this.refs.addFileForm.hidden = true;
      if (added) {
        this.editor.focus();
      }
    });

    this.refs.drawerTabDiagnostics.addEventListener('click', () =>
      setActiveDrawerTab(this.refs, 'diagnostics'),
    );
    this.refs.drawerTabVerify.addEventListener('click', () =>
      setActiveDrawerTab(this.refs, 'verify'),
    );
    this.refs.drawerTabSim.addEventListener('click', () =>
      setActiveDrawerTab(this.refs, 'sim'),
    );

    this.refs.rightTabDiagram?.addEventListener('click', () =>
      this.switchRightView('diagram'),
    );
    this.refs.rightTabWaveform?.addEventListener('click', () =>
      this.switchRightView('waveform'),
    );
    this.refs.rightTabVisual.addEventListener('click', () =>
      this.switchRightView('visual'),
    );
    this.refs.rightTabSv.addEventListener('click', () =>
      this.switchRightView('sv'),
    );
  }

  private getRightViewMode(): RightViewMode {
    const attr = this.refs.rightContent.getAttribute('data-view-mode');
    if (
      attr === 'diagram' ||
      attr === 'waveform' ||
      attr === 'visual' ||
      attr === 'sv'
    ) {
      return attr;
    }
    return 'diagram';
  }

  private revealWaveformViewIfHidden(preferred?: RightViewMode): void {
    if (preferred) {
      this.switchRightView(preferred);
      return;
    }
    const cur = this.getRightViewMode();
    if (cur === 'sv' || cur === 'diagram') {
      this.switchRightView('waveform');
    }
  }

  private switchRightView(mode: RightViewMode): void {
    setRightViewMode(this.refs, mode);
    this.mountedVisual.render();
    this.svEditor.layout();
  }

  private clearPendingLiveRefresh(): void {
    if (this.debounceTimer !== null) {
      clearTimeout(this.debounceTimer);
      this.debounceTimer = null;
    }
    this.coordinator.cancelLiveRefresh();
  }

  private onWorkspaceSourceEdited(): void {
    this.workspaceRevision += 1;
    this.scheduleLiveRefresh();
  }

  private scheduleLiveRefresh(): void {
    this.clearPendingLiveRefresh();
    this.debounceTimer = setTimeout(() => {
      this.debounceTimer = null;
      void this.refreshLiveWorkspace();
    }, 160);
  }

  refreshLiveWorkspace(): Promise<boolean> {
    if (this.debounceTimer !== null) {
      clearTimeout(this.debounceTimer);
      this.debounceTimer = null;
    }
    const rev = this.workspaceRevision;
    const promise = this.executeLiveWorkspaceRefresh(rev);
    const tracker = { rev, promise };
    this.inFlightRefresh = tracker;
    void promise.finally(() => {
      if (this.inFlightRefresh === tracker) {
        this.inFlightRefresh = null;
      }
    });
    return promise;
  }

  private async executeLiveWorkspaceRefresh(rev: number): Promise<boolean> {
    const snapshot = this.workspaceModels.getWorkspaceSnapshot();
    if (snapshot.files.length === 0) {
      return false;
    }
    try {
      const bundle = await this.coordinator.runLiveWorkspaceRefresh(
        snapshot.files,
        this.selectedTop,
      );
      if (rev !== this.workspaceRevision) {
        return false;
      }
      this.latestAnalysis = bundle.analysis;
      this.analysisRevision = rev;
      this.selectedTop = bundle.resolvedTop;
      this.syncTopSelectorOptions(bundle.analysis, bundle.resolvedTop);

      const fallbackFile = this.workspaceModels.getActiveFilePath();
      const workspacePaths = snapshot.files.map((f) => f.path);
      this.latestMarkers = bundle.analysis.diagnostics.map((d) =>
        toMarkerDescriptor(d, fallbackFile, {
          workspacePaths,
          getLineAccessor: (p) => snapshot.lineAccessors.get(p) ?? null,
          modelVersions: snapshot.modelVersions,
        }),
      );
      applyMarkersToModels(
        this.monacoApi,
        this.workspaceModels.getModelsMap(),
        this.latestMarkers,
      );
      renderDiagnosticsDrawer(
        this.refs,
        this.latestMarkers,
        {
          onJumpToLocation: (f, l, c) =>
            this.revealMonacoLocationInEditor(f, l, c, false),
          onApplyFixIt: (fixits, file, versions) =>
            this.applyFixIts(fixits, file, versions),
        },
        this.tutorial.getLocale(),
      );

      this.updateDiagramsAndSvPreview(bundle.diagrams, bundle.svPreview);
      return true;
    } catch (err) {
      if (!isAbortError(err) && rev === this.workspaceRevision) {
        const msg = err instanceof Error ? err.message : String(err);
        updateEngineStatusPill(this.refs, 'error', `Analyze failed: ${msg}`);
      }
      return false;
    }
  }

  private updateDiagramsAndSvPreview(
    diagrams: Partial<Record<UiDiagramKind, unknown>>,
    svPreview: {
      ok: boolean;
      topModule: string;
      sv: string;
      debugMap: unknown;
      errorMessage: string;
    },
  ): void {
    const currentKind = this.crossProbeStore.getSnapshot().activeDiagramKind;
    const preferredKind: UiDiagramKind = diagrams[currentKind]
      ? currentKind
      : diagrams.activity
        ? 'activity'
        : diagrams.fsm
          ? 'fsm'
          : 'block';
    this.crossProbeStore.setDiagrams(
      diagrams as Partial<Record<UiDiagramKind, UiDiagramGraphJson>>,
      preferredKind,
    );
    if (svPreview.ok) {
      this.svModel.setValue(svPreview.sv);
      this.refs.svStatus.textContent = `module ${svPreview.topModule}`;
      this.crossProbeStore.setDebugMap(
        (svPreview.debugMap as UiDebugMapJson | null) ?? null,
      );
    } else if (svPreview.errorMessage) {
      this.refs.svStatus.textContent = 'Compile errors present';
    }
    this.refs.activeTopLabel.textContent = this.selectedTop
      ? `Top: ${this.selectedTop}`
      : '';
    this.updateCursorReadout();
  }

  private syncTopSelectorOptions(
    analysis: AnalyzeResult,
    resolvedTop: string,
  ): void {
    const doc = this.refs.topSelect.ownerDocument;
    const modules = analysis.modules;
    const names =
      modules.length > 0
        ? modules.map((m) => m.name)
        : resolvedTop
          ? [resolvedTop]
          : [];
    const opts = names.map((name) => {
      const opt = doc.createElement('option');
      const info = modules.find((m) => m.name === name);
      opt.value = name;
      opt.textContent = info?.is_simulation ? `${name} (sim)` : name;
      return opt;
    });
    this.refs.topSelect.replaceChildren(...opts);
    if (resolvedTop && names.includes(resolvedTop)) {
      this.refs.topSelect.value = resolvedTop;
    }
  }

  private beginAction(kind: 'verify' | 'sim'): ActiveActionToken {
    this.currentAction?.controller.abort();
    this.coordinator.cancelActiveAction();
    const token: ActiveActionToken = {
      id: ++this.nextActionId,
      kind,
      controller: new AbortController(),
    };
    this.currentAction = token;
    return token;
  }

  private cancelActiveActionByUser(): void {
    if (!this.currentAction) {
      this.coordinator.cancelActiveAction();
      return;
    }
    const label =
      this.currentAction.kind === 'verify'
        ? 'Verification cancelled'
        : 'Simulation cancelled';
    this.currentAction.controller.abort();
    this.currentAction = null;
    this.coordinator.cancelActiveAction();
    updateEngineStatusPill(this.refs, 'ready', label);
  }

  private abortActiveActionForWorkspaceChange(): void {
    if (!this.currentAction) {
      return;
    }
    this.currentAction.controller.abort();
    this.currentAction = null;
    this.coordinator.cancelActiveAction();
    if (this.engineReady) {
      updateEngineStatusPill(
        this.refs,
        'ready',
        `Ready (NSX ${this.coordinator.getVersion()})`,
      );
    }
  }

  private handleActionFailure(action: ActiveActionToken, err: unknown): void {
    if (this.currentAction?.id !== action.id) {
      return;
    }
    this.currentAction = null;
    const cancelled = isAbortError(err);
    const label = cancelled
      ? action.kind === 'verify'
        ? 'Verification cancelled'
        : 'Simulation cancelled'
      : action.kind === 'verify'
        ? 'Verify error'
        : 'Simulation error';
    updateEngineStatusPill(this.refs, cancelled ? 'ready' : 'error', label);
  }

  async handleFormatClick(): Promise<void> {
    const model = this.editor.getModel();
    if (!model || model.isDisposed()) return;
    try {
      const versionBefore = model.getVersionId();
      const original = model.getValue();
      const formatted = await this.coordinator.formatSource(original);
      if (model.isDisposed() || model.getVersionId() !== versionBefore) {
        return;
      }
      if (formatted && formatted !== original) {
        model.pushEditOperations(
          [],
          [{ range: model.getFullModelRange(), text: formatted }],
          () => null,
        );
      }
    } catch (err) {
      if (!isAbortError(err)) {
        this.showToast('Unable to format file with syntax errors.');
      }
    }
  }

  async handleVerifyClick(preferredRightView?: RightViewMode): Promise<void> {
    const rev = this.workspaceRevision;
    const files = this.workspaceModels.getVirtualFiles();
    const top = this.selectedTop;
    const bound = Math.max(
      1,
      Number.parseInt(this.refs.verifyBoundInput.value, 10) || 10,
    );
    const prove = this.refs.verifyProveInput.checked;
    const action = this.beginAction('verify');
    updateEngineStatusPill(
      this.refs,
      'running',
      'Verifying (Bitwuzla SMT)...',
    );
    try {
      const res = await this.coordinator.runVerify(
        files,
        top,
        bound,
        prove,
        action.controller.signal,
      );
      if (this.currentAction?.id !== action.id) {
        return;
      }
      this.currentAction = null;
      updateEngineStatusPill(
        this.refs,
        'ready',
        `Ready (NSX ${this.coordinator.getVersion()})`,
      );
      if (rev !== this.workspaceRevision) {
        return;
      }
      this.latestVerifyResult = res;
      renderVerifyDrawer(
        this.refs,
        res,
        (f, l, c) => this.revealNsxLocationInEditor(f, l, c, false),
        this.tutorial.getLocale(),
      );
      setActiveDrawerTab(this.refs, 'verify');
      if (res.ok && res.waveform) {
        this.crossProbeStore.setWaveform(res.waveform);
        if (typeof res.violationCycle === 'number') {
          this.crossProbeStore.setSelectedCycle(res.violationCycle);
        }
        this.revealWaveformViewIfHidden(preferredRightView);
      } else {
        this.crossProbeStore.setWaveform(null);
        if (preferredRightView) {
          this.switchRightView(preferredRightView);
        } else if (this.getRightViewMode() === 'waveform') {
          this.switchRightView('diagram');
        }
      }
    } catch (err) {
      this.handleActionFailure(action, err);
    }
  }

  private async resolveModulesForSimulation(
    rev: number,
    files: readonly NsxVirtualFile[],
    top: string,
    signal: AbortSignal,
  ): Promise<readonly SemanticModuleInfo[]> {
    if (this.latestAnalysis && this.analysisRevision === rev) {
      return this.latestAnalysis.modules;
    }
    if (this.inFlightRefresh && this.inFlightRefresh.rev === rev) {
      await raceWithAbort(this.inFlightRefresh.promise, signal);
    }
    if (this.latestAnalysis && this.analysisRevision === rev) {
      return this.latestAnalysis.modules;
    }
    const fresh = await this.coordinator.analyzeModules(files, top, signal);
    return fresh.modules;
  }

  async handleSimulateClick(preferredRightView?: RightViewMode): Promise<void> {
    const rev = this.workspaceRevision;
    const files = this.workspaceModels.getVirtualFiles();
    const top = this.selectedTop;
    const maxCycles = Math.max(
      1,
      Number.parseInt(this.refs.simCyclesInput.value, 10) || 30,
    );
    const action = this.beginAction('sim');
    updateEngineStatusPill(this.refs, 'running', 'Preparing simulation...');
    try {
      const modules = await this.resolveModulesForSimulation(
        rev,
        files,
        top,
        action.controller.signal,
      );
      if (this.currentAction?.id !== action.id) {
        return;
      }
      if (rev !== this.workspaceRevision) {
        this.currentAction = null;
        updateEngineStatusPill(
          this.refs,
          'ready',
          `Ready (NSX ${this.coordinator.getVersion()})`,
        );
        return;
      }
      const simTop = pickSimulationTopModule(modules, this.selectedTop || top);
      updateEngineStatusPill(this.refs, 'running', `Simulating ${simTop}...`);
      const { simResult, simDebugSv } = await this.coordinator.runSimulate(
        files,
        simTop,
        maxCycles,
        action.controller.signal,
      );
      if (this.currentAction?.id !== action.id) {
        return;
      }
      this.currentAction = null;
      updateEngineStatusPill(
        this.refs,
        'ready',
        `Ready (NSX ${this.coordinator.getVersion()})`,
      );
      if (rev !== this.workspaceRevision) {
        return;
      }
      this.latestSimResult = simResult;
      renderSimDrawer(this.refs, simResult, this.tutorial.getLocale());
      setActiveDrawerTab(this.refs, 'sim');
      if (simDebugSv.ok && simDebugSv.debugMap) {
        this.crossProbeStore.setDebugMap(
          simDebugSv.debugMap as unknown as UiDebugMapJson,
        );
      }
      this.crossProbeStore.setWaveform(simResult.waveform);
      this.revealWaveformViewIfHidden(preferredRightView);
    } catch (err) {
      this.handleActionFailure(action, err);
    }
  }

  async handleShareClick(): Promise<void> {
    const project: SharedStudioProject = {
      v: 1,
      title: this.projectTitle,
      ...(this.selectedTop ? { top: this.selectedTop } : {}),
      activeFile: this.workspaceModels.getActiveFilePath(),
      ...(this.selectedEdition === '1.1' ? { edition: '1.1' } : {}),
      ...(this.refs.verifyProveInput.checked ? { prove: true } : {}),
      files: this.workspaceModels.getVirtualFiles(),
    };
    const hash = await formatProjectHash(project);
    if (this.win.location.hash !== hash) {
      this.lastSelfWrittenHash = hash;
      this.win.location.hash = hash;
    }
    let copied = false;
    const writeClipboard =
      this.win.navigator?.clipboard?.writeText ??
      globalThis.navigator?.clipboard?.writeText;
    if (writeClipboard) {
      try {
        await writeClipboard.call(
          this.win.navigator?.clipboard ?? globalThis.navigator.clipboard,
          this.win.location.href,
        );
        copied = true;
      } catch {
        copied = false;
      }
    }
    this.showToast(
      copied
        ? 'Shareable #project URL updated & copied to clipboard!'
        : 'Shareable #project URL written to address bar!',
    );
  }

  private applyFixIts(
    fixits: FixItHint[],
    fallbackFile: string,
    targetModelVersions?: ReadonlyMap<string, number>,
  ): void {
    const editsByModel = new Map<
      Monaco.editor.ITextModel,
      Monaco.editor.IIdentifiedSingleEditOperation[]
    >();

    for (const fx of fixits) {
      const targetPath = normalizeStudioPath(fx.file || fallbackFile);
      const model = this.workspaceModels.getExactModel(targetPath);
      const expectedVer = targetModelVersions?.get(targetPath);
      if (
        !model ||
        model.isDisposed() ||
        (targetModelVersions !== undefined &&
          (expectedVer === undefined || model.getVersionId() !== expectedVer))
      ) {
        this.showToast(
          'Quick Fix is out of date; wait for live analysis to refresh.',
        );
        return;
      }
      const r = fx.range ?? fx;
      const converted = nsxSpanToMonacoRange(
        model,
        r.line,
        r.column,
        r.end_line,
        r.end_column,
      );
      const list = editsByModel.get(model) ?? [];
      list.push({
        range: new this.monacoApi.Range(
          converted.startLineNumber,
          converted.startColumn,
          converted.endLineNumber,
          converted.endColumn,
        ),
        text: fx.replacement,
      });
      editsByModel.set(model, list);
    }

    for (const [model, edits] of editsByModel.entries()) {
      model.pushEditOperations([], edits, () => null);
    }
  }

  private revealNsxLocationInEditor(
    rawFile: string,
    nsxLine: number,
    nsxColumn: number,
    fromCrossProbe: boolean,
  ): void {
    const target = this.workspaceModels.findModelByPath(
      normalizeStudioPath(rawFile),
    );
    const safeLine = Math.max(1, nsxLine || 1);
    const monacoCol = nsxColToMonacoCol(target?.model, safeLine, nsxColumn);
    this.revealMonacoLocationInEditor(
      target?.path ?? rawFile,
      safeLine,
      monacoCol,
      fromCrossProbe,
    );
  }

  private revealMonacoLocationInEditor(
    rawFile: string,
    line: number,
    monacoColumn: number,
    fromCrossProbe: boolean,
  ): void {
    const target = this.workspaceModels.findModelByPath(
      normalizeStudioPath(rawFile),
    );
    const safeLine = Math.max(1, line || 1);
    const safeCol = Math.max(1, monacoColumn || 1);
    this.suppressCursorSync = fromCrossProbe;
    try {
      if (target) {
        this.workspaceModels.setActiveFile(target.path);
      }
      this.editor.setPosition({ lineNumber: safeLine, column: safeCol });
      this.editor.revealLineInCenter(safeLine);
      this.probeDecorations.set([
        {
          range: new this.monacoApi.Range(safeLine, 1, safeLine, 1),
          options: {
            isWholeLine: true,
            className: 'nsx-crossprobe-line-highlight',
          },
        },
      ]);
    } finally {
      this.suppressCursorSync = false;
    }
    this.updateCursorReadout();
  }

  private updateCursorReadout(): void {
    const pos = this.editor.getPosition();
    const active = this.workspaceModels.getActiveFilePath();
    const topPrefix = this.selectedTop ? `Top: ${this.selectedTop} · ` : '';
    this.refs.cursorStatus.textContent = `${topPrefix}${active} · Ln ${pos?.lineNumber ?? 1}, Col ${pos?.column ?? 1}`;
  }

  private showToast(message: string): void {
    if (this.toastTimer !== null) {
      clearTimeout(this.toastTimer);
    }
    this.refs.toast.textContent = message;
    this.refs.toast.hidden = false;
    this.toastTimer = setTimeout(() => {
      this.refs.toast.hidden = true;
      this.toastTimer = null;
    }, 3200);
  }
}
