// SPDX-License-Identifier: Apache-2.0
import {
  CrossProbeController,
  mountNsxWorkspace,
  type DebugMapJson as UiDebugMapJson,
  type DiagramGraphJson as UiDiagramGraphJson,
  type MountedNsxWorkspace,
} from '@nsx/ui';
import type { AnalyzeResult, FixItHint } from '@nsx/wasm';
import {
  StudioEngineCoordinator,
  isAbortError,
  pickSimulationTopModule,
} from './engineCoordinator.js';
import {
  normalizeStudioPath,
  pathsMatch,
  toMarkerDescriptor,
  type FormattedMarkerDescriptor,
} from './intelligence/formatters.js';
import {
  applyMarkersToModels,
  registerNsxIntelligenceProviders,
} from './intelligence/monacoProviders.js';
import { registerStudioLanguages } from './languages/registerLanguages.js';
import { configureMonacoWorkers, monaco } from './monacoCore.js';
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
  formatProjectHash,
  parseStudioLocationHash,
  type SharedStudioProject,
  type StudioAutorunAction,
} from './urlCodec.js';
import { WorkspaceModelManager } from './workspaceModels.js';

const CUSTOM_PROJECT_OPTION = '__custom__';

export class NsxStudioApp {
  private readonly refs: StudioDomRefs;
  private readonly coordinator = new StudioEngineCoordinator();
  private readonly editor: monaco.editor.IStandaloneCodeEditor;
  private readonly svEditor: monaco.editor.IStandaloneCodeEditor;
  private readonly svModel: monaco.editor.ITextModel;
  private readonly workspaceModels: WorkspaceModelManager;
  private readonly crossProbeStore: CrossProbeController;
  private readonly mountedVisual: MountedNsxWorkspace;
  private readonly probeDecorations: monaco.editor.IEditorDecorationsCollection;

  private latestAnalysis: AnalyzeResult | null = null;
  private latestMarkers: FormattedMarkerDescriptor[] = [];
  private selectedTop = '';
  private projectTitle = 'NSX Web Studio Project';
  private debounceTimer: ReturnType<typeof setTimeout> | null = null;
  private toastTimer: ReturnType<typeof setTimeout> | null = null;
  private suppressCursorSync = false;
  private lastSelfWrittenHash = '';

  constructor(doc: Document) {
    configureMonacoWorkers();
    registerStudioLanguages(monaco);
    this.refs = resolveStudioDomRefs(doc);

    this.editor = monaco.editor.create(this.refs.editorHost, {
      theme: 'vs-dark',
      automaticLayout: true,
      minimap: { enabled: false },
      fontSize: 13,
      tabSize: 4,
      insertSpaces: true,
      scrollBeyondLastLine: false,
      glyphMargin: true,
      lightbulb: {
        enabled: monaco.editor.ShowLightbulbIconMode.On,
      },
    });
    this.probeDecorations = this.editor.createDecorationsCollection();

    this.svModel = monaco.editor.createModel(
      '// Waiting for NSX Wasm compiler...\n',
      'systemverilog',
      monaco.Uri.parse('inmemory://preview/debug_preview.sv'),
    );
    this.svEditor = monaco.editor.create(this.refs.svEditorHost, {
      model: this.svModel,
      theme: 'vs-dark',
      readOnly: true,
      automaticLayout: true,
      minimap: { enabled: false },
      fontSize: 12,
      scrollBeyondLastLine: false,
    });

    this.workspaceModels = new WorkspaceModelManager(
      monaco,
      this.editor,
      this.refs.fileTabs,
      {
        onContentChanged: () => this.scheduleLiveRefresh(),
        onActiveFileChanged: () => this.updateCursorReadout(),
      },
    );

    this.crossProbeStore = new CrossProbeController({
      onRevealSource: (ev) => {
        this.revealLocationInEditor(ev.file, ev.line, ev.column, true);
      },
      onSelectionChange: (snap) => {
        updateCrossProbeStatus(this.refs, snap);
      },
    });
    this.mountedVisual = mountNsxWorkspace(this.refs.visualHost, {
      store: this.crossProbeStore,
    });

    this.populateSampleSelector();
    this.registerEditorAndLanguageHooks();
    this.bindToolbarEvents();
  }

  async start(): Promise<void> {
    const initialAutorun = await this.hydrateFromLocationHash(
      window.location.hash,
    );
    window.addEventListener('hashchange', () => {
      if (window.location.hash === this.lastSelfWrittenHash) {
        return;
      }
      void this.onExternalHashChange();
    });

    try {
      const ver = await this.coordinator.initEngine();
      this.refs.versionPill.textContent = `v${ver}`;
      updateEngineStatusPill(this.refs, 'ready', `Ready (NSX ${ver})`);
    } catch (err) {
      const msg = err instanceof Error ? err.message : String(err);
      updateEngineStatusPill(this.refs, 'error', `Wasm Error: ${msg}`);
      return;
    }

    await this.refreshLiveWorkspace();
    if (initialAutorun) {
      await this.executeAutorun(initialAutorun);
    }
  }

  private async onExternalHashChange(): Promise<void> {
    const autorun = await this.hydrateFromLocationHash(window.location.hash);
    await this.refreshLiveWorkspace();
    if (autorun) {
      await this.executeAutorun(autorun);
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
    this.projectTitle = project.title ?? 'NSX Web Studio Project';
    this.selectedTop = project.top ?? '';
    if (markCustom) {
      this.refs.sampleSelect.value = CUSTOM_PROJECT_OPTION;
    }
    this.workspaceModels.loadFiles(project.files, project.activeFile);
    this.crossProbeStore.setWaveform(null);
    this.probeDecorations.clear();
    renderVerifyDrawer(this.refs, null, (f, l, c) =>
      this.revealLocationInEditor(f, l, c, false),
    );
    renderSimDrawer(this.refs, null);
  }

  private async hydrateFromLocationHash(
    hash: string,
  ): Promise<StudioAutorunAction | undefined> {
    const parsed = await parseStudioLocationHash(hash);
    if (parsed.kind === 'project') {
      this.applyProjectToWorkspace(parsed.project, true);
      return parsed.autorun;
    }
    if (parsed.kind === 'sample') {
      const hit = getSampleById(parsed.sampleId);
      if (!hit) {
        this.showToast(`Unknown sample '${parsed.sampleId}'; loaded default.`);
      }
      this.loadSample(hit?.id ?? DEFAULT_SAMPLE_ID);
      return parsed.autorun;
    }
    if (parsed.kind === 'error') {
      this.showToast(`Invalid shared URL payload: ${parsed.message}`);
    }
    this.loadSample(DEFAULT_SAMPLE_ID);
    return undefined;
  }

  private async executeAutorun(action: StudioAutorunAction): Promise<void> {
    if (action === 'verify') {
      await this.handleVerifyClick();
    } else if (action === 'sim') {
      await this.handleSimulateClick();
    } else if (action === 'diagram') {
      this.switchRightView('visual');
      this.mountedVisual.render();
    } else if (action === 'analyze') {
      setActiveDrawerTab(this.refs, 'diagnostics');
    }
  }

  private registerEditorAndLanguageHooks(): void {
    registerNsxIntelligenceProviders(monaco, {
      getLatestAnalysis: () => this.latestAnalysis,
      getPathForModel: (m) => this.workspaceModels.getPathForModel(m),
      getOrCreateModelForPath: (p) =>
        this.workspaceModels.findModelByPath(p)?.model ?? null,
      getMarkersForFile: (filePath) =>
        this.latestMarkers.filter((m) => pathsMatch(m.file, filePath)),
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
        this.revealLocationInEditor(file, line, col, false);
      },
    });

    this.editor.onDidChangeCursorPosition((ev) => {
      this.updateCursorReadout();
      if (this.suppressCursorSync) {
        return;
      }
      const activeFile = this.workspaceModels.getActiveFilePath();
      if (activeFile) {
        this.crossProbeStore.selectSourceLocation(
          activeFile,
          ev.position.lineNumber,
          ev.position.column,
        );
      }
    });
  }

  private bindToolbarEvents(): void {
    this.refs.sampleSelect.addEventListener('change', () => {
      const val = this.refs.sampleSelect.value;
      if (val && val !== CUSTOM_PROJECT_OPTION) {
        this.loadSample(val);
        void this.refreshLiveWorkspace();
      }
    });

    this.refs.topSelect.addEventListener('change', () => {
      this.selectedTop = this.refs.topSelect.value;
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
      this.coordinator.cancelActiveAction();
      updateEngineStatusPill(this.refs, 'ready', 'Cancelled');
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

    this.refs.rightTabVisual.addEventListener('click', () =>
      this.switchRightView('visual'),
    );
    this.refs.rightTabSv.addEventListener('click', () =>
      this.switchRightView('sv'),
    );
    this.refs.rightTabSplit.addEventListener('click', () =>
      this.switchRightView('split'),
    );
  }

  private switchRightView(mode: RightViewMode): void {
    setRightViewMode(this.refs, mode);
    this.mountedVisual.render();
    this.svEditor.layout();
  }

  private scheduleLiveRefresh(): void {
    if (this.debounceTimer !== null) {
      clearTimeout(this.debounceTimer);
    }
    this.coordinator.cancelLiveRefresh();
    this.debounceTimer = setTimeout(() => {
      this.debounceTimer = null;
      void this.refreshLiveWorkspace();
    }, 160);
  }

  async refreshLiveWorkspace(): Promise<void> {
    const files = this.workspaceModels.getVirtualFiles();
    if (files.length === 0) {
      return;
    }
    try {
      const bundle = await this.coordinator.runLiveWorkspaceRefresh(
        files,
        this.selectedTop,
      );
      this.latestAnalysis = bundle.analysis;
      this.selectedTop = bundle.resolvedTop;
      this.syncTopSelectorOptions(bundle.analysis, bundle.resolvedTop);

      const fallbackFile = this.workspaceModels.getActiveFilePath();
      this.latestMarkers = bundle.analysis.diagnostics.map((d) =>
        toMarkerDescriptor(d, fallbackFile),
      );
      applyMarkersToModels(
        monaco,
        this.workspaceModels.getModelsMap(),
        this.latestMarkers,
      );
      renderDiagnosticsDrawer(this.refs, this.latestMarkers, {
        onJumpToLocation: (f, l, c) =>
          this.revealLocationInEditor(f, l, c, false),
        onApplyFixIt: (fixits, file) => this.applyFixIts(fixits, file),
      });

      this.updateDiagramsAndSvPreview(bundle.diagrams, bundle.svPreview);
    } catch (err) {
      if (!isAbortError(err)) {
        const msg = err instanceof Error ? err.message : String(err);
        updateEngineStatusPill(this.refs, 'error', `Analyze failed: ${msg}`);
      }
    }
  }

  private updateDiagramsAndSvPreview(
    diagrams: Partial<Record<'block' | 'fsm' | 'flow', unknown>>,
    svPreview: { ok: boolean; topModule: string; sv: string; debugMap: unknown; errorMessage: string },
  ): void {
    const currentKind = this.crossProbeStore.getSnapshot().activeDiagramKind;
    const preferredKind = diagrams[currentKind]
      ? currentKind
      : diagrams.fsm
        ? 'fsm'
        : 'block';
    this.crossProbeStore.setDiagrams(
      diagrams as Partial<Record<'block' | 'fsm' | 'flow', UiDiagramGraphJson>>,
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

  private async handleFormatClick(): Promise<void> {
    const model = this.editor.getModel();
    if (!model) return;
    try {
      const original = model.getValue();
      const formatted = await this.coordinator.formatSource(original);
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

  async handleVerifyClick(): Promise<void> {
    const files = this.workspaceModels.getVirtualFiles();
    const bound = Math.max(
      1,
      Number.parseInt(this.refs.verifyBoundInput.value, 10) || 10,
    );
    const prove = this.refs.verifyProveInput.checked;
    updateEngineStatusPill(this.refs, 'running', 'Verifying (Bitwuzla SMT)...');
    try {
      const res = await this.coordinator.runVerify(
        files,
        this.selectedTop,
        bound,
        prove,
      );
      renderVerifyDrawer(this.refs, res, (f, l, c) =>
        this.revealLocationInEditor(f, l, c, false),
      );
      setActiveDrawerTab(this.refs, 'verify');
      if (res.waveform) {
        this.crossProbeStore.setWaveform(res.waveform);
        if (typeof res.violationCycle === 'number') {
          this.crossProbeStore.setSelectedCycle(res.violationCycle);
        }
      } else {
        this.crossProbeStore.setWaveform(null);
      }
      updateEngineStatusPill(
        this.refs,
        'ready',
        `Ready (NSX ${this.coordinator.getVersion()})`,
      );
    } catch (err) {
      const label = isAbortError(err) ? 'Verification cancelled' : 'Verify error';
      updateEngineStatusPill(this.refs, isAbortError(err) ? 'ready' : 'error', label);
    }
  }

  async handleSimulateClick(): Promise<void> {
    const files = this.workspaceModels.getVirtualFiles();
    const maxCycles = Math.max(
      1,
      Number.parseInt(this.refs.simCyclesInput.value, 10) || 30,
    );
    const simTop = pickSimulationTopModule(
      this.latestAnalysis?.modules ?? [],
      this.selectedTop,
    );
    updateEngineStatusPill(this.refs, 'running', `Simulating ${simTop}...`);
    try {
      const { simResult, simDebugSv } = await this.coordinator.runSimulate(
        files,
        simTop,
        maxCycles,
      );
      renderSimDrawer(this.refs, simResult);
      setActiveDrawerTab(this.refs, 'sim');
      if (simDebugSv.ok && simDebugSv.debugMap) {
        this.crossProbeStore.setDebugMap(
          simDebugSv.debugMap as unknown as UiDebugMapJson,
        );
      }
      this.crossProbeStore.setWaveform(simResult.waveform);
      updateEngineStatusPill(
        this.refs,
        'ready',
        `Ready (NSX ${this.coordinator.getVersion()})`,
      );
    } catch (err) {
      const label = isAbortError(err) ? 'Simulation cancelled' : 'Simulation error';
      updateEngineStatusPill(this.refs, isAbortError(err) ? 'ready' : 'error', label);
    }
  }

  private async handleShareClick(): Promise<void> {
    const project: SharedStudioProject = {
      v: 1,
      title: this.projectTitle,
      ...(this.selectedTop ? { top: this.selectedTop } : {}),
      activeFile: this.workspaceModels.getActiveFilePath(),
      files: this.workspaceModels.getVirtualFiles(),
    };
    const hash = await formatProjectHash(project);
    this.lastSelfWrittenHash = hash;
    window.location.hash = hash;
    let copied = false;
    if (navigator.clipboard?.writeText) {
      try {
        await navigator.clipboard.writeText(window.location.href);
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

  private applyFixIts(fixits: FixItHint[], fallbackFile: string): void {
    for (const fx of fixits) {
      const hit = this.workspaceModels.findModelByPath(fx.file || fallbackFile);
      if (!hit) continue;
      const r = fx.range ?? fx;
      hit.model.pushEditOperations(
        [],
        [
          {
            range: new monaco.Range(
              Math.max(1, r.line),
              Math.max(1, r.column),
              Math.max(1, r.end_line),
              Math.max(1, r.end_column),
            ),
            text: fx.replacement,
          },
        ],
        () => null,
      );
    }
  }

  private revealLocationInEditor(
    rawFile: string,
    line: number,
    column: number,
    fromCrossProbe: boolean,
  ): void {
    const target = this.workspaceModels.findModelByPath(
      normalizeStudioPath(rawFile),
    );
    const safeLine = Math.max(1, line || 1);
    const safeCol = Math.max(1, column || 1);
    this.suppressCursorSync = fromCrossProbe;
    try {
      if (target) {
        this.workspaceModels.setActiveFile(target.path);
      }
      this.editor.setPosition({ lineNumber: safeLine, column: safeCol });
      this.editor.revealLineInCenter(safeLine);
      this.probeDecorations.set([
        {
          range: new monaco.Range(safeLine, 1, safeLine, 1),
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
