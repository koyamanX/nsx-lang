// SPDX-License-Identifier: Apache-2.0
import { spawn, type ChildProcessWithoutNullStreams } from 'node:child_process';
import { pathToFileURL } from 'node:url';
import { JsonRpcTransport } from './jsonRpcTransport.js';
import type {
  LspCodeAction,
  LspCompletionItem,
  LspCompletionList,
  LspContentChangeEvent,
  LspDiagnostic,
  LspDocumentSymbol,
  LspHover,
  LspInitializeResult,
  LspLocation,
  LspPosition,
  LspPrepareRenameResult,
  LspPublishDiagnosticsParams,
  LspRange,
  LspTextEdit,
  LspWorkspaceEdit,
} from './types.js';

export interface NsxdClientOptions {
  executablePath: string;
  workspaceFolders: string[];
  cwd?: string;
  env?: NodeJS.ProcessEnv;
  shutdownTimeoutMs?: number;
  onDiagnostics?: (params: LspPublishDiagnosticsParams) => void;
  onServerMissing?: (executablePath: string, err: Error) => void;
  onLog?: (line: string) => void;
}

const DEFAULT_SHUTDOWN_TIMEOUT_MS = 1500;
const FORCE_KILL_GRACE_MS = 200;

export class NsxdStdioClient {
  private options: NsxdClientOptions;
  private proc: ChildProcessWithoutNullStreams | null = null;
  private transport: JsonRpcTransport | null = null;
  private initResult: LspInitializeResult | null = null;
  private running = false;
  private lifecycleChain: Promise<void> = Promise.resolve();

  public constructor(options: NsxdClientOptions) {
    this.options = { ...options };
  }

  public isRunning(): boolean {
    return (
      this.running &&
      this.transport !== null &&
      this.proc !== null &&
      this.proc.exitCode === null &&
      this.proc.signalCode === null
    );
  }

  public getInitializeResult(): LspInitializeResult | null {
    return this.initResult;
  }

  public updateExecutablePath(executablePath: string): void {
    this.options = { ...this.options, executablePath };
  }

  public start(): Promise<boolean> {
    return this.enqueueLifecycle(() => this.startUnlocked());
  }

  public stop(): Promise<void> {
    return this.enqueueLifecycle(() => this.stopUnlocked());
  }

  public restart(newExecutablePath?: string): Promise<boolean> {
    return this.enqueueLifecycle(async () => {
      await this.stopUnlocked();
      if (newExecutablePath) {
        this.updateExecutablePath(newExecutablePath);
      }
      return this.startUnlocked();
    });
  }

  public didOpen(uri: string, languageId: string, version: number, text: string): void {
    this.transport?.sendNotification('textDocument/didOpen', {
      textDocument: { uri, languageId, version, text },
    });
  }

  public didChange(
    uri: string,
    version: number,
    contentChanges: LspContentChangeEvent[],
  ): void {
    this.transport?.sendNotification('textDocument/didChange', {
      textDocument: { uri, version },
      contentChanges,
    });
  }

  public didSave(uri: string, text: string): void {
    this.transport?.sendNotification('textDocument/didSave', {
      textDocument: { uri },
      text,
    });
  }

  public didClose(uri: string): void {
    this.transport?.sendNotification('textDocument/didClose', {
      textDocument: { uri },
    });
  }

  public async hover(uri: string, position: LspPosition): Promise<LspHover | null> {
    if (!this.transport) return null;
    return this.transport.sendRequest<LspHover | null>('textDocument/hover', {
      textDocument: { uri },
      position,
    });
  }

  public async definition(
    uri: string,
    position: LspPosition,
  ): Promise<LspLocation | LspLocation[] | null> {
    if (!this.transport) return null;
    return this.transport.sendRequest<LspLocation | LspLocation[] | null>(
      'textDocument/definition',
      { textDocument: { uri }, position },
    );
  }

  public async references(
    uri: string,
    position: LspPosition,
    includeDeclaration = true,
  ): Promise<LspLocation[]> {
    if (!this.transport) return [];
    const res = await this.transport.sendRequest<LspLocation[] | null>(
      'textDocument/references',
      {
        textDocument: { uri },
        position,
        context: { includeDeclaration },
      },
    );
    return res ?? [];
  }

  public async prepareRename(
    uri: string,
    position: LspPosition,
  ): Promise<LspPrepareRenameResult | LspRange | null> {
    if (!this.transport) return null;
    return this.transport.sendRequest<LspPrepareRenameResult | LspRange | null>(
      'textDocument/prepareRename',
      { textDocument: { uri }, position },
    );
  }

  public async rename(
    uri: string,
    position: LspPosition,
    newName: string,
  ): Promise<LspWorkspaceEdit | null> {
    if (!this.transport) return null;
    return this.transport.sendRequest<LspWorkspaceEdit | null>('textDocument/rename', {
      textDocument: { uri },
      position,
      newName,
    });
  }

  public async documentSymbols(uri: string): Promise<LspDocumentSymbol[]> {
    if (!this.transport) return [];
    const res = await this.transport.sendRequest<LspDocumentSymbol[] | null>(
      'textDocument/documentSymbol',
      { textDocument: { uri } },
    );
    return res ?? [];
  }

  public async completion(
    uri: string,
    position: LspPosition,
  ): Promise<LspCompletionItem[]> {
    if (!this.transport) return [];
    const res = await this.transport.sendRequest<
      LspCompletionList | LspCompletionItem[] | null
    >('textDocument/completion', {
      textDocument: { uri },
      position,
    });
    if (!res) return [];
    return Array.isArray(res) ? res : res.items;
  }

  public async codeActions(
    uri: string,
    range: LspRange,
    diagnostics: LspDiagnostic[],
  ): Promise<LspCodeAction[]> {
    if (!this.transport) return [];
    const res = await this.transport.sendRequest<LspCodeAction[] | null>(
      'textDocument/codeAction',
      {
        textDocument: { uri },
        range,
        context: { diagnostics, only: ['quickfix'] },
      },
    );
    return res ?? [];
  }

  public async formatting(
    uri: string,
    tabSize = 4,
    insertSpaces = true,
  ): Promise<LspTextEdit[]> {
    if (!this.transport) return [];
    const res = await this.transport.sendRequest<LspTextEdit[] | null>(
      'textDocument/formatting',
      {
        textDocument: { uri },
        options: { tabSize, insertSpaces },
      },
    );
    return res ?? [];
  }

  public async rangeFormatting(
    uri: string,
    range: LspRange,
    tabSize = 4,
    insertSpaces = true,
  ): Promise<LspTextEdit[]> {
    if (!this.transport) return [];
    const res = await this.transport.sendRequest<LspTextEdit[] | null>(
      'textDocument/rangeFormatting',
      {
        textDocument: { uri },
        range,
        options: { tabSize, insertSpaces },
      },
    );
    return res ?? [];
  }

  private enqueueLifecycle<T>(op: () => Promise<T>): Promise<T> {
    const next = this.lifecycleChain.then(op, op);
    this.lifecycleChain = next.then(
      () => undefined,
      () => undefined,
    );
    return next;
  }

  private async startUnlocked(): Promise<boolean> {
    if (this.isRunning()) return true;
    const spawned = await this.spawnProcess();
    if (!spawned || !this.transport) return false;

    try {
      const folders = this.options.workspaceFolders.map((dirPath, idx) => ({
        uri: pathToFileURL(dirPath).toString(),
        name: `ws-${idx}`,
      }));
      const rootUri = folders[0]?.uri ?? null;
      this.initResult = await this.transport.sendRequest<LspInitializeResult>(
        'initialize',
        {
          processId: process.pid,
          rootUri,
          workspaceFolders: folders,
          capabilities: {
            textDocument: {
              synchronization: { didSave: true },
              hover: { contentFormat: ['markdown', 'plaintext'] },
              completion: { completionItem: { snippetSupport: false } },
              codeAction: {
                codeActionLiteralSupport: {
                  codeActionKind: { valueSet: ['quickfix'] },
                },
              },
            },
          },
        },
      );
      this.transport.sendNotification('initialized', {});
      this.running = true;
      return true;
    } catch (err) {
      this.options.onLog?.(`nsxd initialize failed: ${String(err)}`);
      await this.stopUnlocked();
      return false;
    }
  }

  private async stopUnlocked(): Promise<void> {
    const activeTransport = this.transport;
    const activeProc = this.proc;
    this.running = false;
    this.initResult = null;
    this.transport = null;
    this.proc = null;

    if (!activeProc || activeProc.exitCode !== null || activeProc.signalCode !== null) {
      activeTransport?.close();
      return;
    }

    const timeoutMs = this.options.shutdownTimeoutMs ?? DEFAULT_SHUTDOWN_TIMEOUT_MS;
    const exitPromise = new Promise<void>((resolve) => {
      activeProc.once('exit', () => resolve());
    });
    let deadlineTimer: ReturnType<typeof setTimeout> | null = null;
    const deadlinePromise = new Promise<'timeout'>((resolve) => {
      deadlineTimer = setTimeout(() => resolve('timeout'), timeoutMs);
    });

    try {
      if (activeTransport) {
        const shutdownReq = activeTransport
          .sendRequest('shutdown')
          .then(() => 'responded' as const)
          .catch(() => 'failed' as const);
        const outcome = await Promise.race([shutdownReq, deadlinePromise]);
        if (outcome === 'responded') {
          activeTransport.sendNotification('exit');
        }
        activeTransport.close();
      }

      const exitOutcome = await Promise.race([
        exitPromise.then(() => 'exited' as const),
        deadlinePromise,
      ]);
      if (exitOutcome === 'timeout') {
        await this.forceTerminateProcess(activeProc, exitPromise);
      }
    } finally {
      if (deadlineTimer !== null) {
        clearTimeout(deadlineTimer);
      }
      activeTransport?.close();
    }
  }

  private async forceTerminateProcess(
    child: ChildProcessWithoutNullStreams,
    exitPromise: Promise<void>,
  ): Promise<void> {
    if (child.exitCode !== null || child.signalCode !== null) return;
    child.kill();
    let killTimer: ReturnType<typeof setTimeout> | null = null;
    try {
      const outcome = await Promise.race([
        exitPromise.then(() => 'exited' as const),
        new Promise<'force'>((resolve) => {
          killTimer = setTimeout(() => resolve('force'), FORCE_KILL_GRACE_MS);
        }),
      ]);
      if (outcome === 'force' && child.exitCode === null && child.signalCode === null) {
        try {
          child.kill('SIGKILL');
        } catch {
          // Ignore platform-specific signal errors if process already exited.
        }
        await exitPromise;
      }
    } finally {
      if (killTimer !== null) {
        clearTimeout(killTimer);
      }
    }
  }

  private spawnProcess(): Promise<boolean> {
    return new Promise<boolean>((resolve) => {
      let settled = false;
      const child = spawn(this.options.executablePath, ['--stdio'], {
        cwd: this.options.cwd ?? this.options.workspaceFolders[0] ?? process.cwd(),
        env: this.options.env ?? process.env,
        stdio: 'pipe',
      });

      child.once('error', (err: NodeJS.ErrnoException) => {
        if (this.proc === child) {
          this.running = false;
          this.proc = null;
          this.transport = null;
          this.initResult = null;
        }
        this.options.onServerMissing?.(this.options.executablePath, err);
        if (!settled) {
          settled = true;
          resolve(false);
        }
      });

      child.once('spawn', () => {
        const transport = new JsonRpcTransport(
          child.stdout,
          child.stdin,
          (method, params) => this.handleNotification(method, params),
        );
        this.proc = child;
        this.transport = transport;
        child.stderr.on('data', (chunk: Buffer | string) => {
          this.options.onLog?.(String(chunk).trimEnd());
        });
        child.once('exit', () => {
          transport.close();
          if (this.proc === child) {
            this.running = false;
            this.proc = null;
            this.transport = null;
            this.initResult = null;
          }
        });
        if (!settled) {
          settled = true;
          resolve(true);
        }
      });
    });
  }

  private handleNotification(method: string, params: unknown): void {
    if (method === 'textDocument/publishDiagnostics' && params) {
      const diagParams = params as LspPublishDiagnosticsParams;
      if (typeof diagParams.uri === 'string' && Array.isArray(diagParams.diagnostics)) {
        this.options.onDiagnostics?.(diagParams);
      }
    }
  }
}
