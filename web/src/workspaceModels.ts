// SPDX-License-Identifier: Apache-2.0
import type { NsxVirtualFile } from '@nsx/wasm';
import type * as Monaco from 'monaco-editor';
import {
  normalizeStudioPath,
  pathsMatch,
} from './intelligence/formatters.js';
import {
  createTextLineAccessor,
  type LineContentAccessor,
} from './intelligence/textPosition.js';
import { detectLanguageForPath } from './languages/registerLanguages.js';

export interface WorkspaceModelEvents {
  onContentChanged: () => void;
  onActiveFileChanged: (activePath: string) => void;
}

export interface WorkspaceSnapshot {
  files: NsxVirtualFile[];
  modelVersions: Map<string, number>;
  lineAccessors: Map<string, LineContentAccessor>;
}

function validateAndNormalizeWorkspaceFiles(
  files: readonly NsxVirtualFile[],
): NsxVirtualFile[] {
  if (files.length === 0) {
    throw new Error('Workspace requires at least one file');
  }
  const normalized: NsxVirtualFile[] = [];
  const seen = new Set<string>();
  for (const file of files) {
    const clean = normalizeStudioPath(file.path);
    if (!clean || clean === '..' || clean.startsWith('../')) {
      throw new Error(`Invalid workspace file path '${file.path}'`);
    }
    if (seen.has(clean)) {
      throw new Error(
        `Duplicate workspace file path after normalization: '${clean}'`,
      );
    }
    seen.add(clean);
    normalized.push({ path: clean, content: file.content });
  }
  return normalized;
}

export class WorkspaceModelManager {
  private readonly monacoApi: typeof Monaco;
  private readonly editor: Monaco.editor.IStandaloneCodeEditor;
  private readonly tabsContainer: HTMLElement;
  private readonly events: WorkspaceModelEvents;
  private readonly models = new Map<string, Monaco.editor.ITextModel>();
  private readonly modelListeners = new Map<string, Monaco.IDisposable>();
  private readonly fileOrder: string[] = [];
  private activeFilePath = '';
  private suppressChangeNotify = false;

  constructor(
    monacoApi: typeof Monaco,
    editor: Monaco.editor.IStandaloneCodeEditor,
    tabsContainer: HTMLElement,
    events: WorkspaceModelEvents,
  ) {
    this.monacoApi = monacoApi;
    this.editor = editor;
    this.tabsContainer = tabsContainer;
    this.events = events;
  }

  getActiveFilePath(): string {
    return this.activeFilePath;
  }

  getModelsMap(): ReadonlyMap<string, Monaco.editor.ITextModel> {
    return this.models;
  }

  getExactModel(rawPath: string): Monaco.editor.ITextModel | null {
    const clean = normalizeStudioPath(rawPath);
    return clean ? (this.models.get(clean) ?? null) : null;
  }

  getVirtualFiles(): NsxVirtualFile[] {
    return this.fileOrder.map((path) => ({
      path,
      content: this.models.get(path)?.getValue() ?? '',
    }));
  }

  getWorkspaceSnapshot(): WorkspaceSnapshot {
    const files: NsxVirtualFile[] = [];
    const modelVersions = new Map<string, number>();
    const lineAccessors = new Map<string, LineContentAccessor>();
    for (const path of this.fileOrder) {
      const model = this.models.get(path);
      const content = model?.getValue() ?? '';
      files.push({ path, content });
      if (model) {
        modelVersions.set(path, model.getVersionId());
      }
      lineAccessors.set(path, createTextLineAccessor(content));
    }
    return { files, modelVersions, lineAccessors };
  }

  getPathForModel(model: Monaco.editor.ITextModel): string {
    for (const [path, candidate] of this.models.entries()) {
      if (candidate === model) {
        return path;
      }
    }
    return normalizeStudioPath(model.uri.path);
  }

  findModelByPath(rawPath: string): {
    path: string;
    model: Monaco.editor.ITextModel;
  } | null {
    const clean = normalizeStudioPath(rawPath);
    if (!clean) {
      return null;
    }
    const exact = this.models.get(clean);
    if (exact) {
      return { path: clean, model: exact };
    }
    for (const [path, model] of this.models.entries()) {
      if (pathsMatch(path, clean)) {
        return { path, model };
      }
    }
    return null;
  }

  loadFiles(files: readonly NsxVirtualFile[], preferredActive?: string): void {
    const validated = validateAndNormalizeWorkspaceFiles(files);
    this.suppressChangeNotify = true;
    try {
      this.clearAllModels();
      for (const file of validated) {
        this.createFileModel(file.path, file.content);
      }
      const nextActive =
        (preferredActive && this.findModelByPath(preferredActive)?.path) ||
        this.fileOrder[0] ||
        '';
      if (nextActive) {
        this.setActiveFile(nextActive);
      }
    } finally {
      this.suppressChangeNotify = false;
    }
  }

  addFile(rawPath: string, initialContent?: string): string | null {
    const clean = normalizeStudioPath(rawPath);
    if (!clean || clean === '..' || clean.startsWith('../')) {
      return null;
    }
    if (this.models.has(clean)) {
      this.setActiveFile(clean);
      return clean;
    }
    const defaultBody =
      initialContent ??
      `// SPDX-License-Identifier: Apache-2.0\n// ${clean}\n`;
    this.createFileModel(clean, defaultBody);
    this.setActiveFile(clean);
    this.events.onContentChanged();
    return clean;
  }

  deleteFile(rawPath: string): boolean {
    if (this.fileOrder.length <= 1) {
      return false;
    }
    const hit = this.findModelByPath(rawPath);
    if (!hit) {
      return false;
    }
    const idx = this.fileOrder.indexOf(hit.path);
    if (idx >= 0) {
      this.fileOrder.splice(idx, 1);
    }
    this.modelListeners.get(hit.path)?.dispose();
    this.modelListeners.delete(hit.path);
    this.models.delete(hit.path);

    if (this.activeFilePath === hit.path) {
      const nextPath =
        this.fileOrder[Math.max(0, idx - 1)] ?? this.fileOrder[0]!;
      this.setActiveFile(nextPath);
    } else {
      this.renderTabs();
    }
    hit.model.dispose();
    this.events.onContentChanged();
    return true;
  }

  setActiveFile(rawPath: string): boolean {
    const hit = this.findModelByPath(rawPath);
    if (!hit) {
      return false;
    }
    this.activeFilePath = hit.path;
    if (this.editor.getModel() !== hit.model) {
      this.editor.setModel(hit.model);
    }
    this.renderTabs();
    this.events.onActiveFileChanged(hit.path);
    return true;
  }

  private createFileModel(rawPath: string, content: string): void {
    const path = normalizeStudioPath(rawPath);
    const uri = this.monacoApi.Uri.parse(`inmemory://studio/${path}`);
    const existing = this.monacoApi.editor.getModel(uri);
    existing?.dispose();
    const model = this.monacoApi.editor.createModel(
      content,
      detectLanguageForPath(path),
      uri,
    );
    this.models.set(path, model);
    this.fileOrder.push(path);
    const sub = model.onDidChangeContent(() => {
      if (!this.suppressChangeNotify) {
        this.events.onContentChanged();
      }
    });
    this.modelListeners.set(path, sub);
  }

  private clearAllModels(): void {
    this.editor.setModel(null);
    for (const sub of this.modelListeners.values()) {
      sub.dispose();
    }
    this.modelListeners.clear();
    for (const model of this.models.values()) {
      model.dispose();
    }
    this.models.clear();
    this.fileOrder.length = 0;
    this.activeFilePath = '';
  }

  renderTabs(): void {
    const doc = this.tabsContainer.ownerDocument;
    const canDelete = this.fileOrder.length > 1;
    const buttons: HTMLElement[] = [];

    for (const path of this.fileOrder) {
      const btn = doc.createElement('button');
      btn.type = 'button';
      btn.setAttribute('role', 'tab');
      btn.setAttribute('data-file-path', path);
      const isActive = path === this.activeFilePath;
      btn.className = `nsx-file-tab${isActive ? ' nsx-active' : ''}`;
      btn.setAttribute('aria-selected', isActive ? 'true' : 'false');

      const label = doc.createElement('span');
      label.textContent = path;
      btn.appendChild(label);

      if (canDelete) {
        const closeSpan = doc.createElement('span');
        closeSpan.className = 'nsx-file-tab-close';
        closeSpan.setAttribute('data-close-file', path);
        closeSpan.title = `Delete ${path}`;
        closeSpan.textContent = '×';
        closeSpan.addEventListener('click', (ev) => {
          ev.stopPropagation();
          this.deleteFile(path);
        });
        btn.appendChild(closeSpan);
      }

      btn.addEventListener('click', () => {
        this.setActiveFile(path);
        this.editor.focus();
      });
      buttons.push(btn);
    }

    this.tabsContainer.replaceChildren(...buttons);
  }
}
