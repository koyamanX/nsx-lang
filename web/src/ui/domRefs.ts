// SPDX-License-Identifier: Apache-2.0

export type DrawerTabId = 'diagnostics' | 'verify' | 'sim';
export type RightViewMode = 'diagram' | 'waveform' | 'visual' | 'sv' | 'split';

export interface StudioDomRefs {
  versionPill: HTMLElement;
  sampleSelect: HTMLSelectElement;
  topSelect: HTMLSelectElement;
  btnFormat: HTMLButtonElement;
  verifyBoundInput: HTMLInputElement;
  verifyProveInput: HTMLInputElement;
  btnVerify: HTMLButtonElement;
  simCyclesInput: HTMLInputElement;
  btnSimulate: HTMLButtonElement;
  btnCancel: HTMLButtonElement;
  btnShare: HTMLButtonElement;
  toast: HTMLElement;
  fileTabs: HTMLElement;
  btnAddFile: HTMLButtonElement;
  addFileForm: HTMLFormElement;
  newFileInput: HTMLInputElement;
  btnCancelAddFile: HTMLButtonElement;
  editorHost: HTMLElement;
  diagCountBadge: HTMLElement;
  verifyBadge: HTMLElement;
  simBadge: HTMLElement;
  drawerTabDiagnostics: HTMLButtonElement;
  drawerTabVerify: HTMLButtonElement;
  drawerTabSim: HTMLButtonElement;
  panelDiagnostics: HTMLElement;
  panelVerify: HTMLElement;
  panelSim: HTMLElement;
  simSummary: HTMLElement;
  simStdout: HTMLElement;
  rightTabDiagram: HTMLButtonElement | null;
  rightTabWaveform: HTMLButtonElement | null;
  rightTabVisual: HTMLButtonElement;
  rightTabSv: HTMLButtonElement;
  rightTabSplit: HTMLButtonElement;
  activeTopLabel: HTMLElement;
  rightContent: HTMLElement;
  visualHost: HTMLElement;
  svStatus: HTMLElement;
  svEditorHost: HTMLElement;
  engineState: HTMLElement;
  cursorStatus: HTMLElement;
  crossProbeStatus: HTMLElement;
}

function mustGet<T extends HTMLElement>(doc: Document, id: string): T {
  const el = doc.getElementById(id);
  if (!el) {
    throw new Error(`Missing required NSX Web Studio DOM element #${id}`);
  }
  return el as T;
}

export function resolveStudioDomRefs(doc: Document): StudioDomRefs {
  return {
    versionPill: mustGet(doc, 'nsx-version-pill'),
    sampleSelect: mustGet<HTMLSelectElement>(doc, 'nsx-sample-select'),
    topSelect: mustGet<HTMLSelectElement>(doc, 'nsx-top-select'),
    btnFormat: mustGet<HTMLButtonElement>(doc, 'nsx-btn-format'),
    verifyBoundInput: mustGet<HTMLInputElement>(doc, 'nsx-verify-bound'),
    verifyProveInput: mustGet<HTMLInputElement>(doc, 'nsx-verify-prove'),
    btnVerify: mustGet<HTMLButtonElement>(doc, 'nsx-btn-verify'),
    simCyclesInput: mustGet<HTMLInputElement>(doc, 'nsx-sim-cycles'),
    btnSimulate: mustGet<HTMLButtonElement>(doc, 'nsx-btn-simulate'),
    btnCancel: mustGet<HTMLButtonElement>(doc, 'nsx-btn-cancel'),
    btnShare: mustGet<HTMLButtonElement>(doc, 'nsx-btn-share'),
    toast: mustGet(doc, 'nsx-toast'),
    fileTabs: mustGet(doc, 'nsx-file-tabs'),
    btnAddFile: mustGet<HTMLButtonElement>(doc, 'nsx-btn-add-file'),
    addFileForm: mustGet<HTMLFormElement>(doc, 'nsx-add-file-form'),
    newFileInput: mustGet<HTMLInputElement>(doc, 'nsx-new-file-input'),
    btnCancelAddFile: mustGet<HTMLButtonElement>(doc, 'nsx-btn-cancel-add-file'),
    editorHost: mustGet(doc, 'nsx-editor-host'),
    diagCountBadge: mustGet(doc, 'nsx-diag-count'),
    verifyBadge: mustGet(doc, 'nsx-verify-badge'),
    simBadge: mustGet(doc, 'nsx-sim-badge'),
    drawerTabDiagnostics: mustGet<HTMLButtonElement>(doc, 'nsx-drawer-tab-diagnostics'),
    drawerTabVerify: mustGet<HTMLButtonElement>(doc, 'nsx-drawer-tab-verify'),
    drawerTabSim: mustGet<HTMLButtonElement>(doc, 'nsx-drawer-tab-sim'),
    panelDiagnostics: mustGet(doc, 'nsx-panel-diagnostics'),
    panelVerify: mustGet(doc, 'nsx-panel-verify'),
    panelSim: mustGet(doc, 'nsx-panel-sim'),
    simSummary: mustGet(doc, 'nsx-sim-summary'),
    simStdout: mustGet(doc, 'nsx-sim-stdout'),
    rightTabDiagram: (doc.getElementById('nsx-right-tab-diagram') as HTMLButtonElement | null) ?? null,
    rightTabWaveform: (doc.getElementById('nsx-right-tab-waveform') as HTMLButtonElement | null) ?? null,
    rightTabVisual: mustGet<HTMLButtonElement>(doc, 'nsx-right-tab-visual'),
    rightTabSv: mustGet<HTMLButtonElement>(doc, 'nsx-right-tab-sv'),
    rightTabSplit: mustGet<HTMLButtonElement>(doc, 'nsx-right-tab-split'),
    activeTopLabel: mustGet(doc, 'nsx-active-top-label'),
    rightContent: mustGet(doc, 'nsx-right-content'),
    visualHost: mustGet(doc, 'nsx-visual-host'),
    svStatus: mustGet(doc, 'nsx-sv-status'),
    svEditorHost: mustGet(doc, 'nsx-sv-editor-host'),
    engineState: mustGet(doc, 'nsx-engine-state'),
    cursorStatus: mustGet(doc, 'nsx-cursor-status'),
    crossProbeStatus: mustGet(doc, 'nsx-crossprobe-status'),
  };
}
