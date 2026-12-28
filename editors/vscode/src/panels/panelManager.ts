// SPDX-License-Identifier: Apache-2.0
import type { DebugMapJson, DiagramGraphJson, DiagramKind } from '@nsx/ui';
import { randomBytes } from 'node:crypto';
import { existsSync } from 'node:fs';
import * as vscode from 'vscode';
import {
  CrossProbeCoordinator,
  resolveSourceFilePath,
  type SourceNavigationRequest,
} from './crossProbeCoordinator.js';
import {
  buildWebviewHtml,
  type NsxPanelRole,
  type RawWaveformPayload,
  type WebviewToHostMessage,
} from './protocol.js';

export class NsxPanelManager implements vscode.Disposable {
  public readonly coordinator: CrossProbeCoordinator;
  private readonly extensionUri: vscode.Uri;
  private readonly panels = new Map<NsxPanelRole, vscode.WebviewPanel>();
  private readonly highlightDecoration: vscode.TextEditorDecorationType;
  private readonly disposables: vscode.Disposable[] = [];
  private suppressNextSelectionEvent = false;

  public constructor(extensionUri: vscode.Uri) {
    this.extensionUri = extensionUri;
    this.highlightDecoration = vscode.window.createTextEditorDecorationType({
      isWholeLine: true,
      backgroundColor: new vscode.ThemeColor('editor.rangeHighlightBackground'),
      overviewRulerColor: new vscode.ThemeColor('editorInfo.foreground'),
      overviewRulerLane: vscode.OverviewRulerLane.Center,
    });
    this.coordinator = new CrossProbeCoordinator({
      revealLocation: (req) => this.revealInEditor(req),
    });

    this.disposables.push(
      vscode.window.onDidChangeTextEditorSelection((ev) => {
        this.onEditorSelectionChanged(ev);
      }),
    );
  }

  public showDiagramPanel(
    moduleName: string,
    diagrams: Partial<Record<DiagramKind, DiagramGraphJson>>,
    debugMap: DebugMapJson | null,
    sourceBaseDir: string | null = null,
  ): void {
    this.ensurePanel('diagram', `NSX Diagram: ${moduleName}`);
    this.coordinator.loadDiagrams(moduleName, diagrams, debugMap, { sourceBaseDir });
  }

  public showWaveformPanel(
    moduleName: string,
    waveform: RawWaveformPayload,
    debugMap: DebugMapJson | null,
    sourceBaseDir: string | null = null,
  ): void {
    this.ensurePanel('waveform', `NSX Waveform: ${moduleName}`);
    this.coordinator.loadWaveform(moduleName, waveform, debugMap, { sourceBaseDir });
  }

  public revealActiveEditorCursor(): void {
    const editor = vscode.window.activeTextEditor;
    if (!editor || editor.document.languageId !== 'nsx') return;
    const pos = editor.selection.active;
    const wordRange = editor.document.getWordRangeAtPosition(pos);
    const word = wordRange ? editor.document.getText(wordRange) : undefined;
    this.coordinator.revealFromEditor(
      editor.document.uri.fsPath,
      pos.line + 1,
      pos.character + 1,
      word,
    );
  }

  public dispose(): void {
    for (const panel of this.panels.values()) {
      panel.dispose();
    }
    this.panels.clear();
    this.highlightDecoration.dispose();
    for (const d of this.disposables) {
      d.dispose();
    }
  }

  private ensurePanel(role: NsxPanelRole, title: string): vscode.WebviewPanel {
    const existing = this.panels.get(role);
    if (existing) {
      existing.title = title;
      existing.reveal(vscode.ViewColumn.Beside, true);
      return existing;
    }

    const distUri = vscode.Uri.joinPath(this.extensionUri, 'dist');
    const panel = vscode.window.createWebviewPanel(
      `nsx.${role}View`,
      title,
      { viewColumn: vscode.ViewColumn.Beside, preserveFocus: true },
      {
        enableScripts: true,
        retainContextWhenHidden: true,
        localResourceRoots: [distUri],
      },
    );

    const scriptUri = panel.webview
      .asWebviewUri(vscode.Uri.joinPath(distUri, 'webview.js'))
      .toString();
    const styleUri = panel.webview
      .asWebviewUri(vscode.Uri.joinPath(distUri, 'webview.css'))
      .toString();
    const nonce = randomBytes(16).toString('hex');

    panel.webview.html = buildWebviewHtml({
      role,
      title,
      cspSource: panel.webview.cspSource,
      scriptUri,
      styleUri,
      nonce,
    });

    const detach = this.coordinator.attachPanel(role, panel.webview);
    const msgSub = panel.webview.onDidReceiveMessage((msg: WebviewToHostMessage) => {
      void this.coordinator.handleWebviewMessage(role, msg);
    });

    panel.onDidDispose(() => {
      msgSub.dispose();
      detach();
      this.panels.delete(role);
    });

    this.panels.set(role, panel);
    return panel;
  }

  private async revealInEditor(req: SourceNavigationRequest): Promise<void> {
    const resolvedFile = resolveSourceFilePath(
      req.file,
      this.coordinator.getSourceBaseDir(),
    );
    if (!resolvedFile || !existsSync(resolvedFile)) return;
    const uri = vscode.Uri.file(resolvedFile);
    const doc = await vscode.workspace.openTextDocument(uri);
    const line0 = Math.max(0, Math.min(doc.lineCount - 1, req.line - 1));
    const col0 = Math.max(0, req.column - 1);
    const pos = new vscode.Position(line0, col0);
    const range = new vscode.Range(pos, pos);

    this.suppressNextSelectionEvent = true;
    const editor = await vscode.window.showTextDocument(doc, {
      viewColumn: vscode.ViewColumn.One,
      preserveFocus: false,
      selection: range,
    });
    editor.revealRange(range, vscode.TextEditorRevealType.InCenterIfOutsideViewport);
    editor.setDecorations(this.highlightDecoration, [doc.lineAt(line0).range]);
  }

  private onEditorSelectionChanged(ev: vscode.TextEditorSelectionChangeEvent): void {
    if (this.suppressNextSelectionEvent) {
      this.suppressNextSelectionEvent = false;
      return;
    }
    if (this.panels.size === 0) return;
    const doc = ev.textEditor.document;
    if (doc.languageId !== 'nsx' || doc.uri.scheme !== 'file') return;

    const cfg = vscode.workspace.getConfiguration('nsx', doc.uri);
    if (!cfg.get<boolean>('crossProbe.followCursor', true)) return;

    ev.textEditor.setDecorations(this.highlightDecoration, []);
    const pos = ev.selections[0]?.active;
    if (!pos) return;
    const wordRange = doc.getWordRangeAtPosition(pos);
    const word = wordRange ? doc.getText(wordRange) : undefined;
    this.coordinator.revealFromEditor(
      doc.uri.fsPath,
      pos.line + 1,
      pos.character + 1,
      word,
    );
  }
}
