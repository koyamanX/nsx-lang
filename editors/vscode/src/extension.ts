// SPDX-License-Identifier: Apache-2.0
import { readFileSync } from 'node:fs';
import { basename } from 'node:path';
import * as vscode from 'vscode';
import {
  fetchModuleDiagrams,
  loadAdjacentDebugMap,
  resolveToolBinary,
  runPackageTest,
  runPpaEstimate,
  runSimulation,
  runVerification,
  type NsxRunnerContext,
} from './cli/nsxRunner.js';
import { parseNsxDeclarations } from './codelens/parser.js';
import { NsxCodeLensProvider } from './codelens/provider.js';
import { NsxdStdioClient } from './lsp/nsxdClient.js';
import {
  applyPublishedDiagnostics,
  registerNsxdVsCodeProviders,
  syncOpenNsxDocuments,
} from './lsp/vscodeAdapter.js';
import { NsxPanelManager } from './panels/panelManager.js';

let activeClient: NsxdStdioClient | null = null;

function getWorkspacePaths(): string[] {
  return (vscode.workspace.workspaceFolders ?? []).map((f) => f.uri.fsPath);
}

function getNsxRunnerContext(
  filePathArg?: string,
  topModuleArg?: string,
): NsxRunnerContext | null {
  const editor = vscode.window.activeTextEditor;
  const filePath = filePathArg ?? editor?.document.uri.fsPath;
  if (!filePath) {
    void vscode.window.showWarningMessage('Open an NSX (.nsx / .nsl) file first.');
    return null;
  }

  let topModule = topModuleArg;
  if (!topModule && editor && editor.document.uri.fsPath === filePath) {
    const decls = parseNsxDeclarations(editor.document.getText());
    const cursorLine = editor.selection.active.line;
    const nearest =
      [...decls].reverse().find((d) => d.line <= cursorLine) ?? decls[0];
    topModule = nearest?.name;
  }

  const cfg = vscode.workspace.getConfiguration('nsx');
  const nsxPath = resolveToolBinary(
    cfg.get<string>('path', 'nsx'),
    'nsx',
    getWorkspacePaths(),
  );
  return { nsxPath, filePath, ...(topModule ? { topModule } : {}) };
}

function createLanguageClient(
  diagnostics: vscode.DiagnosticCollection,
  output: vscode.OutputChannel,
): NsxdStdioClient {
  const cfg = vscode.workspace.getConfiguration('nsx');
  const wsPaths = getWorkspacePaths();
  const exePath = resolveToolBinary(cfg.get<string>('lsp.path', 'nsxd'), 'nsxd', wsPaths);
  let warnedMissing = false;

  return new NsxdStdioClient({
    executablePath: exePath,
    workspaceFolders: wsPaths,
    onDiagnostics: (params) => applyPublishedDiagnostics(diagnostics, params),
    onLog: (line) => output.appendLine(line),
    onServerMissing: (binPath) => {
      if (warnedMissing) return;
      warnedMissing = true;
      output.appendLine(`[vscode-nsx] nsxd executable not found at '${binPath}'.`);
      void vscode.window.showWarningMessage(
        `NSX language server '${binPath}' was not found. Configure 'nsx.lsp.path' and run 'NSX: Restart Language Server (nsxd)'.`,
      );
    },
  });
}

async function handleShowDiagram(
  panels: NsxPanelManager,
  output: vscode.OutputChannel,
  filePath?: string,
  topModule?: string,
): Promise<void> {
  const ctx = getNsxRunnerContext(filePath, topModule);
  if (!ctx) return;
  try {
    const diagrams = await fetchModuleDiagrams(ctx);
    const label =
      ctx.topModule ?? diagrams.block?.module ?? basename(ctx.filePath, '.nsx');
    const debugMap = loadAdjacentDebugMap(ctx.filePath, label);
    panels.showDiagramPanel(label, diagrams, debugMap);
  } catch (err) {
    output.appendLine(`[nsx diagram] ${String(err)}`);
    void vscode.window.showErrorMessage(`NSX Diagram failed: ${String(err)}`);
  }
}

async function handleRunSim(
  panels: NsxPanelManager,
  output: vscode.OutputChannel,
  filePath?: string,
  topModule?: string,
): Promise<void> {
  const ctx = getNsxRunnerContext(filePath, topModule);
  if (!ctx) return;
  const maxCycles = vscode.workspace
    .getConfiguration('nsx')
    .get<number>('sim.maxCycles', 1000);

  try {
    const res = await runSimulation(ctx, maxCycles);
    output.appendLine(res.stdout || res.stderr);
    const modName = ctx.topModule ?? res.waveform?.module ?? basename(ctx.filePath);
    if (res.waveform) {
      panels.showWaveformPanel(
        modName,
        res.waveform,
        loadAdjacentDebugMap(ctx.filePath, modName),
      );
    }
    if (res.code === 0) {
      void vscode.window.showInformationMessage(`NSX Sim (${modName}) completed.`);
    } else {
      void vscode.window.showWarningMessage(
        `NSX Sim (${modName}) exited with status ${res.code}.`,
      );
    }
  } catch (err) {
    output.appendLine(`[nsx sim] ${String(err)}`);
    void vscode.window.showErrorMessage(`NSX Sim failed: ${String(err)}`);
  }
}

async function handleRunTest(
  panels: NsxPanelManager,
  output: vscode.OutputChannel,
  filePath?: string,
  topModule?: string,
): Promise<void> {
  const ctx = getNsxRunnerContext(filePath, topModule);
  if (!ctx) return;
  const maxCycles = vscode.workspace
    .getConfiguration('nsx')
    .get<number>('sim.maxCycles', 1000);

  try {
    const { testResult, simOutput } = await runPackageTest(ctx, maxCycles);
    if (testResult) output.appendLine(testResult.stdout || testResult.stderr);
    output.appendLine(simOutput.stdout || simOutput.stderr);
    const modName =
      ctx.topModule ?? simOutput.waveform?.module ?? basename(ctx.filePath);
    if (simOutput.waveform) {
      panels.showWaveformPanel(
        modName,
        simOutput.waveform,
        loadAdjacentDebugMap(ctx.filePath, modName),
      );
    }
    const passed = (testResult?.code ?? simOutput.code) === 0;
    if (passed) {
      void vscode.window.showInformationMessage(`✓ NSX Test (${modName}): PASSED`);
    } else {
      void vscode.window.showErrorMessage(`✗ NSX Test (${modName}): FAILED`);
    }
  } catch (err) {
    output.appendLine(`[nsx test] ${String(err)}`);
    void vscode.window.showErrorMessage(`NSX Test failed: ${String(err)}`);
  }
}

async function handleRunVerify(
  panels: NsxPanelManager,
  output: vscode.OutputChannel,
  filePath?: string,
  topModule?: string,
): Promise<void> {
  const ctx = getNsxRunnerContext(filePath, topModule);
  if (!ctx) return;
  const bound = vscode.workspace.getConfiguration('nsx').get<number>('verify.bound', 20);

  try {
    const res = await runVerification(ctx, bound);
    output.appendLine(res.stdout || res.stderr);
    const modName = ctx.topModule ?? res.waveform?.module ?? basename(ctx.filePath);
    if (res.passed) {
      void vscode.window.showInformationMessage(
        `✓ NSX Verify (${modName}): ${res.overallStatus} (bound ${bound})`,
      );
      return;
    }
    if (res.waveform) {
      panels.showWaveformPanel(
        modName,
        res.waveform,
        loadAdjacentDebugMap(ctx.filePath, modName),
      );
    }
    const cyc = res.violatedProperty?.violation_cycle;
    const suffix = typeof cyc === 'number' ? ` at cycle ${cyc}` : '';
    void vscode.window.showErrorMessage(
      `✗ NSX Verify (${modName}): ${res.overallStatus}${suffix}`,
    );
  } catch (err) {
    output.appendLine(`[nsx verify] ${String(err)}`);
    void vscode.window.showErrorMessage(`NSX Verify failed: ${String(err)}`);
  }
}

async function handleShowWaveformFile(panels: NsxPanelManager): Promise<void> {
  const picked = await vscode.window.showOpenDialog({
    canSelectMany: false,
    title: 'Open NSX Waveform (.json / .vcd)',
    filters: {
      'NSX Waveforms': ['json', 'vcd'],
    },
  });
  const targetUri = picked?.[0];
  if (!targetUri) return;
  const raw = readFileSync(targetUri.fsPath, 'utf8');
  panels.showWaveformPanel(basename(targetUri.fsPath), raw, null);
}

async function handleRunPpa(
  output: vscode.OutputChannel,
  filePath?: string,
  topModule?: string,
): Promise<void> {
  const ctx = getNsxRunnerContext(filePath, topModule);
  if (!ctx) return;
  try {
    const res = await runPpaEstimate(ctx);
    output.appendLine(res.stdout || res.stderr);
    output.show(true);
    if (res.code === 0) {
      void vscode.window.showInformationMessage('NSX Early PPA report written to output.');
    } else {
      void vscode.window.showWarningMessage(`NSX PPA exited with status ${res.code}.`);
    }
  } catch (err) {
    output.appendLine(`[nsx ppa] ${String(err)}`);
    void vscode.window.showErrorMessage(`NSX PPA failed: ${String(err)}`);
  }
}

export async function activate(context: vscode.ExtensionContext): Promise<void> {
  const output = vscode.window.createOutputChannel('NSX');
  const diagnostics = vscode.languages.createDiagnosticCollection('nsx');
  const panels = new NsxPanelManager(context.extensionUri);
  const codeLensProvider = new NsxCodeLensProvider();
  const client = createLanguageClient(diagnostics, output);
  activeClient = client;

  context.subscriptions.push(
    output,
    diagnostics,
    panels,
    codeLensProvider,
    registerNsxdVsCodeProviders(client),
    vscode.languages.registerCodeLensProvider(
      [{ scheme: 'file', language: 'nsx' }],
      codeLensProvider,
    ),
    vscode.workspace.onDidChangeConfiguration((ev) => {
      if (ev.affectsConfiguration('nsx.codeLens.enabled')) {
        codeLensProvider.refresh();
      }
    }),
    vscode.commands.registerCommand('nsx.showDiagram', (f?: string, m?: string) =>
      handleShowDiagram(panels, output, f, m),
    ),
    vscode.commands.registerCommand('nsx.runSim', (f?: string, m?: string) =>
      handleRunSim(panels, output, f, m),
    ),
    vscode.commands.registerCommand('nsx.runTest', (f?: string, m?: string) =>
      handleRunTest(panels, output, f, m),
    ),
    vscode.commands.registerCommand('nsx.runVerify', (f?: string, m?: string) =>
      handleRunVerify(panels, output, f, m),
    ),
    vscode.commands.registerCommand('nsx.showWaveform', () =>
      handleShowWaveformFile(panels),
    ),
    vscode.commands.registerCommand('nsx.revealAtCursor', () =>
      panels.revealActiveEditorCursor(),
    ),
    vscode.commands.registerCommand('nsx.runPpa', (f?: string, m?: string) =>
      handleRunPpa(output, f, m),
    ),
    vscode.commands.registerCommand('nsx.restartLanguageServer', async () => {
      const cfg = vscode.workspace.getConfiguration('nsx');
      const nextBin = resolveToolBinary(
        cfg.get<string>('lsp.path', 'nsxd'),
        'nsxd',
        getWorkspacePaths(),
      );
      diagnostics.clear();
      const started = await client.restart(nextBin);
      if (started) {
        syncOpenNsxDocuments(client);
        void vscode.window.showInformationMessage('NSX Language Server (nsxd) restarted.');
      }
    }),
  );

  const started = await client.start();
  if (started) {
    syncOpenNsxDocuments(client);
  }
}

export async function deactivate(): Promise<void> {
  if (activeClient) {
    await activeClient.stop();
    activeClient = null;
  }
}
