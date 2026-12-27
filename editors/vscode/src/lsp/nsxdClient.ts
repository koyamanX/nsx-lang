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
  onDiagnostics?: (params: LspPublishDiagnosticsParams) => void;
  onServerMissing?: (executablePath: string, err: Error) => void;
  onLog?: (line: string) => void;
}

export class NsxdStdioClient {
  private options: NsxdClientOptions;
  private proc: ChildProcessWithoutNullStreams | null = null;
  private transport: JsonRpcTransport | null = null;
  private initResult: LspInitializeResult | null = null;
  private running = false;

  public constructor(options: NsxdClientOptions) {
    this.options = { ...options };
  }

  public isRunning(): boolean {
    return this.running && this.transport !== null;
  }

  public getInitializeResult(): LspInitializeResult | null {
    return this.initResult;
  }

  public updateExecutablePath(executablePath: string): void {
    this.options = { ...this.options, executablePath };
  }

  public async start(): Promise<boolean> {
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
      await this.stop();
      return false;
    }
  }

  public async stop(): Promise<void> {
    const activeTransport = this.transport;
    const activeProc = this.proc;
    this.running = false;
    this.initResult = null;
    this.transport = null;
    this.proc = null;

    if (activeTransport && activeProc && activeProc.exitCode === null) {
      try {
        await activeTransport.sendRequest('shutdown');
        activeTransport.sendNotification('exit');
      } catch {
        // Ignore shutdown errors if child already exited.
      }
    }
    activeTransport?.close();
    if (activeProc && activeProc.exitCode === null) {
      await new Promise<void>((resolve) => {
        const timer = setTimeout(() => {
          activeProc.kill();
          resolve();
        }, 1500);
        activeProc.once('exit', () => {
          clearTimeout(timer);
          resolve();
        });
      });
    }
  }

  public async restart(newExecutablePath?: string): Promise<boolean> {
    await this.stop();
    if (newExecutablePath) {
      this.updateExecutablePath(newExecutablePath);
    }
    return this.start();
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

  private spawnProcess(): Promise<boolean> {
    return new Promise<boolean>((resolve) => {
      let settled = false;
      const child = spawn(this.options.executablePath, ['--stdio'], {
        cwd: this.options.cwd ?? this.options.workspaceFolders[0] ?? process.cwd(),
        env: this.options.env ?? process.env,
        stdio: 'pipe',
      });

      child.once('error', (err: NodeJS.ErrnoException) => {
        this.running = false;
        this.options.onServerMissing?.(this.options.executablePath, err);
        if (!settled) {
          settled = true;
          resolve(false);
        }
      });

      child.once('spawn', () => {
        this.proc = child;
        child.stderr.on('data', (chunk: Buffer | string) => {
          this.options.onLog?.(String(chunk).trimEnd());
        });
        this.transport = new JsonRpcTransport(
          child.stdout,
          child.stdin,
          (method, params) => this.handleNotification(method, params),
        );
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
