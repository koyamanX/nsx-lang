// SPDX-License-Identifier: Apache-2.0
import { NsxCancelledError } from './types.js';
import type {
  AnalyzeOptions,
  AnalyzeResult,
  CheckOptions,
  CheckResult,
  CommonCompileOptions,
  DebugSvOptions,
  DebugSvResult,
  DiagramOptions,
  DiagramResult,
  LintOptions,
  LintResult,
  NsxDesignInput,
  SimulateOptions,
  SimulateResult,
  Smt2Result,
  VerifyOptions,
  VerifyResult,
  WorkerRequestOptions,
} from './types.js';
import type {
  SerializableWorkerLoaderConfig,
  WorkerMethodMap,
  WorkerMethodName,
  WorkerRequestMessage,
  WorkerResponseMessage,
} from './worker-protocol.js';

export interface NsxWasmWorkerClientOptions {
  /** Custom path or URL to the worker host script (`worker-host.js`). */
  workerScriptUrl?: string | URL;
  /** Custom path or URL to `nsx_frontend.js`. */
  moduleJsPathOrUrl?: string | URL;
  /** Custom path or URL to `nsx_frontend.wasm`. */
  wasmPathOrUrl?: string | URL;
  /** Pre-fetched Wasm binary bytes cloned safely across worker respawns. */
  wasmBinary?: ArrayBuffer | Uint8Array;
  /** Eagerly respawn replacement worker immediately after mid-flight cancellation (default: true). */
  eagerRespawn?: boolean;
}

interface WorkerTransport {
  postMessage(msg: WorkerRequestMessage): void;
  terminate(): void;
  detach(): void;
}

interface PendingTask<M extends WorkerMethodName = WorkerMethodName> {
  requestId: number;
  method: M;
  params: WorkerMethodMap[M]['params'];
  resolve: (val: WorkerMethodMap[M]['result']) => void;
  reject: (err: Error) => void;
  cleanupAbort?: () => void;
}

export interface CancellableCallHandle<T> {
  readonly requestId: number;
  readonly promise: Promise<T>;
  cancel(): boolean;
}

function isNodeRuntime(): boolean {
  const proc = (globalThis as { process?: { versions?: { node?: string } } })
    .process;
  return typeof proc?.versions?.node === 'string';
}

function toSerializableConfig(
  options?: NsxWasmWorkerClientOptions,
): SerializableWorkerLoaderConfig {
  const cfg: SerializableWorkerLoaderConfig = {};
  if (options?.moduleJsPathOrUrl !== undefined) {
    cfg.moduleJsPathOrUrl = String(options.moduleJsPathOrUrl);
  }
  if (options?.wasmPathOrUrl !== undefined) {
    cfg.wasmPathOrUrl = String(options.wasmPathOrUrl);
  }
  if (options?.wasmBinary !== undefined) {
    cfg.wasmBinary =
      options.wasmBinary instanceof Uint8Array
        ? options.wasmBinary.slice()
        : options.wasmBinary.slice(0);
  }
  return cfg;
}

async function spawnNodeWorkerTransport(
  scriptUrl: URL,
  loaderCfg: SerializableWorkerLoaderConfig,
  onMessage: (msg: WorkerResponseMessage) => void,
  onFatalError: (err: Error) => void,
): Promise<WorkerTransport> {
  const { Worker } = await import('node:worker_threads');
  const worker = new Worker(scriptUrl, { workerData: loaderCfg });
  let detached = false;
  const msgHandler = (raw: unknown) => {
    if (!detached && raw && typeof raw === 'object') {
      onMessage(raw as WorkerResponseMessage);
    }
  };
  const errHandler = (err: Error) => {
    if (!detached) {
      onFatalError(err);
    }
  };
  const exitHandler = (code: number) => {
    if (!detached) {
      onFatalError(
        new Error(`NSX Wasm worker exited unexpectedly with code ${code}`),
      );
    }
  };
  worker.on('message', msgHandler);
  worker.on('error', errHandler);
  worker.on('exit', exitHandler);
  const detach = () => {
    detached = true;
    worker.off('message', msgHandler);
    worker.off('error', errHandler);
    worker.off('exit', exitHandler);
  };
  return {
    postMessage: (msg) => worker.postMessage(msg),
    detach,
    terminate: () => {
      detach();
      void worker.terminate();
    },
  };
}

function spawnBrowserWorkerTransport(
  scriptUrl: URL | string,
  onMessage: (msg: WorkerResponseMessage) => void,
  onFatalError: (err: Error) => void,
): WorkerTransport {
  const worker = new globalThis.Worker(scriptUrl, { type: 'module' });
  let detached = false;
  const msgListener = (ev: MessageEvent<unknown>) => {
    if (!detached && ev.data && typeof ev.data === 'object') {
      onMessage(ev.data as WorkerResponseMessage);
    }
  };
  const errListener = (ev: ErrorEvent) => {
    if (!detached) {
      onFatalError(
        ev.error instanceof Error
          ? ev.error
          : new Error(ev.message || 'NSX Wasm WebWorker error'),
      );
    }
  };
  worker.addEventListener('message', msgListener);
  worker.addEventListener('error', errListener);
  const detach = () => {
    detached = true;
    worker.removeEventListener('message', msgListener);
    worker.removeEventListener('error', errListener);
  };
  return {
    postMessage: (msg) => worker.postMessage(msg),
    detach,
    terminate: () => {
      detach();
      worker.terminate();
    },
  };
}

export class NsxWasmWorkerClient {
  private readonly options: NsxWasmWorkerClientOptions;
  private nextId = 1;
  private disposed = false;
  private transportPromise: Promise<WorkerTransport> | null = null;
  private activeTransport: WorkerTransport | null = null;
  private inFlight: PendingTask | null = null;
  private sentInitialConfig = false;
  private readonly queue: PendingTask[] = [];
  private respawnCount = 0;

  constructor(options: NsxWasmWorkerClientOptions = {}) {
    this.options = options;
  }

  /** Number of times the underlying worker was respawned after cancellation/crash. */
  get workerRespawnCount(): number {
    return this.respawnCount;
  }

  /** Number of currently active + queued requests. */
  get pendingCount(): number {
    return (this.inFlight ? 1 : 0) + this.queue.length;
  }

  private resolveScriptUrl(): URL {
    if (this.options.workerScriptUrl instanceof URL) {
      return this.options.workerScriptUrl;
    }
    if (typeof this.options.workerScriptUrl === 'string') {
      return new URL(this.options.workerScriptUrl, import.meta.url);
    }
    return new URL('./worker-host.js', import.meta.url);
  }

  private ensureTransport(): Promise<WorkerTransport> {
    if (this.transportPromise) {
      return this.transportPromise;
    }
    this.sentInitialConfig = false;
    const onMsg = (msg: WorkerResponseMessage) => this.handleWorkerMessage(msg);
    const onErr = (err: Error) => this.handleWorkerCrash(err);

    const promise = Promise.resolve()
      .then(() => {
        const scriptUrl = this.resolveScriptUrl();
        const loaderCfg = toSerializableConfig(this.options);
        return isNodeRuntime()
          ? spawnNodeWorkerTransport(scriptUrl, loaderCfg, onMsg, onErr)
          : spawnBrowserWorkerTransport(scriptUrl, onMsg, onErr);
      })
      .then((transport) => {
        if (this.transportPromise === promise) {
          this.activeTransport = transport;
        } else {
          transport.terminate();
        }
        return transport;
      })
      .catch((err: unknown) => {
        if (this.transportPromise === promise) {
          this.transportPromise = null;
        }
        throw err;
      });
    this.transportPromise = promise;
    return promise;
  }

  private teardownActiveWorker(
    countAsRespawn: boolean,
    allowEagerRespawn: boolean,
  ): void {
    const currentTransport = this.activeTransport;
    const pendingTransport = this.transportPromise;
    this.activeTransport = null;
    this.transportPromise = null;
    this.sentInitialConfig = false;
    if (currentTransport) {
      currentTransport.terminate();
    } else if (pendingTransport) {
      void pendingTransport.then((t) => t.terminate()).catch(() => {});
    }
    if (countAsRespawn && !this.disposed) {
      this.respawnCount += 1;
      if (
        (allowEagerRespawn && this.options.eagerRespawn !== false) ||
        this.queue.length > 0
      ) {
        void this.ensureTransport().catch(() => {});
      }
    }
  }

  private handleWorkerMessage(msg: WorkerResponseMessage): void {
    if (
      msg.type !== 'nsx-wasm-response' ||
      !this.inFlight ||
      this.inFlight.requestId !== msg.requestId
    ) {
      return;
    }
    const completed = this.inFlight;
    this.inFlight = null;
    completed.cleanupAbort?.();
    if (msg.ok) {
      completed.resolve(msg.result);
    } else {
      const err = new Error(msg.error.message);
      err.name = msg.error.name;
      if (msg.error.stack !== undefined) {
        err.stack = msg.error.stack;
      }
      completed.reject(err);
    }
    this.pumpQueue();
  }

  private handleWorkerCrash(err: Error): void {
    const active = this.inFlight;
    this.inFlight = null;
    this.teardownActiveWorker(true, false);
    if (active) {
      active.cleanupAbort?.();
      active.reject(err);
    }
    this.pumpQueue();
  }

  private pumpQueue(): void {
    if (this.disposed || this.inFlight || this.queue.length === 0) {
      return;
    }
    const nextTask = this.queue.shift();
    if (!nextTask) {
      return;
    }
    this.inFlight = nextTask;
    const includeCfg = !this.sentInitialConfig;
    this.sentInitialConfig = true;
    const reqMsg: WorkerRequestMessage = {
      type: 'nsx-wasm-request',
      requestId: nextTask.requestId,
      method: nextTask.method,
      params: nextTask.params,
      ...(includeCfg ? { loaderConfig: toSerializableConfig(this.options) } : {}),
    };
    void this.ensureTransport()
      .then((transport) => {
        if (this.inFlight?.requestId === nextTask.requestId) {
          transport.postMessage(reqMsg);
        }
      })
      .catch((err: unknown) => {
        if (this.inFlight?.requestId === nextTask.requestId) {
          this.inFlight = null;
          nextTask.cleanupAbort?.();
          nextTask.reject(
            err instanceof Error ? err : new Error(String(err)),
          );
          this.pumpQueue();
        }
      });
  }

  /**
   * Cancels a specific queued or in-flight request by `requestId`.
   * If the request is currently executing inside synchronous Wasm, the underlying
   * worker is terminated immediately, the request rejects right away with
   * `NsxCancelledError` (`name === 'AbortError'`), and a fresh Wasm worker is
   * transparently respawned for subsequent or queued requests.
   */
  cancel(requestId: number): boolean {
    if (this.inFlight && this.inFlight.requestId === requestId) {
      const task = this.inFlight;
      this.inFlight = null;
      task.cleanupAbort?.();
      this.teardownActiveWorker(true, true);
      task.reject(new NsxCancelledError(requestId));
      this.pumpQueue();
      return true;
    }
    const qIdx = this.queue.findIndex((t) => t.requestId === requestId);
    if (qIdx >= 0) {
      const [task] = this.queue.splice(qIdx, 1);
      if (task) {
        task.cleanupAbort?.();
        task.reject(new NsxCancelledError(requestId));
      }
      return true;
    }
    return false;
  }

  /**
   * Cancels the active in-flight request (terminating and respawning the worker)
   * as well as all queued requests. Returns the number of cancelled requests.
   */
  cancelAll(): number {
    let cancelled = 0;
    const queued = this.queue.splice(0, this.queue.length);
    for (const task of queued) {
      task.cleanupAbort?.();
      task.reject(new NsxCancelledError(task.requestId));
      cancelled += 1;
    }
    if (this.inFlight) {
      const active = this.inFlight;
      this.inFlight = null;
      active.cleanupAbort?.();
      this.teardownActiveWorker(true, true);
      active.reject(new NsxCancelledError(active.requestId));
      cancelled += 1;
    }
    return cancelled;
  }

  /** Permanently terminates the worker client and rejects all pending requests. */
  dispose(): void {
    if (this.disposed) {
      return;
    }
    this.disposed = true;
    const queued = this.queue.splice(0, this.queue.length);
    const active = this.inFlight;
    this.inFlight = null;
    this.teardownActiveWorker(false, false);
    if (active) {
      active.cleanupAbort?.();
      active.reject(new NsxCancelledError(active.requestId));
    }
    for (const task of queued) {
      task.cleanupAbort?.();
      task.reject(new NsxCancelledError(task.requestId));
    }
  }

  callWithHandle<M extends WorkerMethodName>(
    method: M,
    params: WorkerMethodMap[M]['params'],
    reqOpts?: WorkerRequestOptions,
  ): CancellableCallHandle<WorkerMethodMap[M]['result']> {
    const requestId = this.nextId++;
    reqOpts?.onRequestId?.(requestId);

    const promise = new Promise<WorkerMethodMap[M]['result']>(
      (resolve, reject) => {
        if (this.disposed) {
          reject(new Error('NsxWasmWorkerClient has been disposed'));
          return;
        }
        const signal = reqOpts?.signal;
        if (signal?.aborted) {
          reject(new NsxCancelledError(requestId));
          return;
        }
        const task: PendingTask<M> = {
          requestId,
          method,
          params,
          resolve,
          reject,
        };
        if (signal) {
          const onAbort = () => {
            this.cancel(requestId);
          };
          signal.addEventListener('abort', onAbort, { once: true });
          task.cleanupAbort = () => {
            signal.removeEventListener('abort', onAbort);
          };
        }
        this.queue.push(task as unknown as PendingTask);
        this.pumpQueue();
      },
    );

    return {
      requestId,
      promise,
      cancel: () => this.cancel(requestId),
    };
  }

  private invoke<M extends WorkerMethodName>(
    method: M,
    params: WorkerMethodMap[M]['params'],
    reqOpts?: WorkerRequestOptions,
  ): Promise<WorkerMethodMap[M]['result']> {
    return this.callWithHandle(method, params, reqOpts).promise;
  }

  version(reqOpts?: WorkerRequestOptions): Promise<string> {
    return this.invoke('version', {}, reqOpts);
  }

  format(source: string, reqOpts?: WorkerRequestOptions): Promise<string> {
    return this.invoke('format', { source }, reqOpts);
  }

  check(
    input: NsxDesignInput,
    options?: CheckOptions,
    reqOpts?: WorkerRequestOptions,
  ): Promise<CheckResult> {
    return this.invoke(
      'check',
      options !== undefined ? { input, options } : { input },
      reqOpts,
    );
  }

  compile(
    input: NsxDesignInput,
    options?: CheckOptions,
    reqOpts?: WorkerRequestOptions,
  ): Promise<CheckResult> {
    return this.invoke(
      'compile',
      options !== undefined ? { input, options } : { input },
      reqOpts,
    );
  }

  lint(
    input: NsxDesignInput,
    options?: LintOptions,
    reqOpts?: WorkerRequestOptions,
  ): Promise<LintResult> {
    return this.invoke(
      'lint',
      options !== undefined ? { input, options } : { input },
      reqOpts,
    );
  }

  analyze(
    input: NsxDesignInput,
    options?: AnalyzeOptions,
    reqOpts?: WorkerRequestOptions,
  ): Promise<AnalyzeResult> {
    return this.invoke(
      'analyze',
      options !== undefined ? { input, options } : { input },
      reqOpts,
    );
  }

  verify(
    input: NsxDesignInput,
    options?: VerifyOptions,
    reqOpts?: WorkerRequestOptions,
  ): Promise<VerifyResult> {
    return this.invoke(
      'verify',
      options !== undefined ? { input, options } : { input },
      reqOpts,
    );
  }

  simulate(
    input: NsxDesignInput,
    options?: SimulateOptions,
    reqOpts?: WorkerRequestOptions,
  ): Promise<SimulateResult> {
    return this.invoke(
      'simulate',
      options !== undefined ? { input, options } : { input },
      reqOpts,
    );
  }

  diagram(
    input: NsxDesignInput,
    options?: DiagramOptions,
    reqOpts?: WorkerRequestOptions,
  ): Promise<DiagramResult> {
    return this.invoke(
      'diagram',
      options !== undefined ? { input, options } : { input },
      reqOpts,
    );
  }

  emitDebugSv(
    input: NsxDesignInput,
    options?: DebugSvOptions,
    reqOpts?: WorkerRequestOptions,
  ): Promise<DebugSvResult> {
    return this.invoke(
      'emitDebugSv',
      options !== undefined ? { input, options } : { input },
      reqOpts,
    );
  }

  emitSmt2(
    filename: string,
    source: string,
    bound?: number,
    options?: CommonCompileOptions,
    reqOpts?: WorkerRequestOptions,
  ): Promise<Smt2Result> {
    return this.invoke(
      'emitSmt2',
      {
        filename,
        source,
        ...(bound !== undefined ? { bound } : {}),
        ...(options !== undefined ? { options } : {}),
      },
      reqOpts,
    );
  }
}
