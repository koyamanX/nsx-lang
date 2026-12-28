// SPDX-License-Identifier: Apache-2.0
import { NsxWasmEngine } from './engine.js';
import type { NsxWasmLoaderOptions } from './types.js';
import type {
  SerializableWorkerLoaderConfig,
  WorkerMethodMap,
  WorkerMethodName,
  WorkerRequestMessage,
  WorkerResponseMessage,
} from './worker-protocol.js';

interface HostChannel {
  post(msg: WorkerResponseMessage): void;
}

export class NsxWasmWorkerHost {
  private enginePromise: Promise<NsxWasmEngine> | null = null;
  private latestConfig: SerializableWorkerLoaderConfig | undefined;

  constructor(defaultConfig?: SerializableWorkerLoaderConfig) {
    this.latestConfig = defaultConfig;
  }

  private getEngine(
    cfg?: SerializableWorkerLoaderConfig,
  ): Promise<NsxWasmEngine> {
    if (cfg !== undefined) {
      this.latestConfig = cfg;
    }
    if (!this.enginePromise) {
      const merged = this.latestConfig;
      const loaderOpts: NsxWasmLoaderOptions = {};
      if (merged?.moduleJsPathOrUrl !== undefined) {
        loaderOpts.moduleJsPathOrUrl = merged.moduleJsPathOrUrl;
      }
      if (merged?.wasmPathOrUrl !== undefined) {
        loaderOpts.wasmPathOrUrl = merged.wasmPathOrUrl;
      }
      if (merged?.wasmBinary !== undefined) {
        loaderOpts.wasmBinary = merged.wasmBinary;
      }
      const pending = NsxWasmEngine.create(loaderOpts).catch((err: unknown) => {
        if (this.enginePromise === pending) {
          this.enginePromise = null;
        }
        throw err;
      });
      this.enginePromise = pending;
    }
    return this.enginePromise;
  }

  private dispatch<M extends WorkerMethodName>(
    engine: NsxWasmEngine,
    method: M,
    params: WorkerMethodMap[M]['params'],
  ): WorkerMethodMap[M]['result'] {
    switch (method) {
      case 'version':
        return engine.version() as WorkerMethodMap[M]['result'];
      case 'format': {
        const p = params as WorkerMethodMap['format']['params'];
        return engine.format(p.source) as WorkerMethodMap[M]['result'];
      }
      case 'check': {
        const p = params as WorkerMethodMap['check']['params'];
        return engine.check(p.input, p.options) as WorkerMethodMap[M]['result'];
      }
      case 'compile': {
        const p = params as WorkerMethodMap['compile']['params'];
        return engine.compile(
          p.input,
          p.options,
        ) as WorkerMethodMap[M]['result'];
      }
      case 'lint': {
        const p = params as WorkerMethodMap['lint']['params'];
        return engine.lint(p.input, p.options) as WorkerMethodMap[M]['result'];
      }
      case 'analyze': {
        const p = params as WorkerMethodMap['analyze']['params'];
        return engine.analyze(
          p.input,
          p.options,
        ) as WorkerMethodMap[M]['result'];
      }
      case 'verify': {
        const p = params as WorkerMethodMap['verify']['params'];
        return engine.verify(
          p.input,
          p.options,
        ) as WorkerMethodMap[M]['result'];
      }
      case 'simulate': {
        const p = params as WorkerMethodMap['simulate']['params'];
        return engine.simulate(
          p.input,
          p.options,
        ) as WorkerMethodMap[M]['result'];
      }
      case 'diagram': {
        const p = params as WorkerMethodMap['diagram']['params'];
        return engine.diagram(
          p.input,
          p.options,
        ) as WorkerMethodMap[M]['result'];
      }
      case 'emitDebugSv': {
        const p = params as WorkerMethodMap['emitDebugSv']['params'];
        return engine.emitDebugSv(
          p.input,
          p.options,
        ) as WorkerMethodMap[M]['result'];
      }
      case 'emitSmt2': {
        const p = params as WorkerMethodMap['emitSmt2']['params'];
        return engine.emitSmt2(
          p.filename,
          p.source,
          p.bound,
          p.options,
        ) as WorkerMethodMap[M]['result'];
      }
    }
  }

  async handleMessage(
    raw: unknown,
    channel: HostChannel,
  ): Promise<void> {
    if (
      !raw ||
      typeof raw !== 'object' ||
      (raw as { type?: unknown }).type !== 'nsx-wasm-request'
    ) {
      return;
    }
    const msg = raw as WorkerRequestMessage;
    try {
      const engine = await this.getEngine(msg.loaderConfig);
      const result = this.dispatch(engine, msg.method, msg.params);
      channel.post({
        type: 'nsx-wasm-response',
        requestId: msg.requestId,
        ok: true,
        result,
      });
    } catch (err) {
      const errorObj =
        err instanceof Error
          ? {
              name: err.name,
              message: err.message,
              ...(err.stack !== undefined ? { stack: err.stack } : {}),
            }
          : { name: 'Error', message: String(err) };
      channel.post({
        type: 'nsx-wasm-response',
        requestId: msg.requestId,
        ok: false,
        error: errorObj,
      });
    }
  }
}

async function attachDefaultWorkerRuntime(): Promise<void> {
  const proc = (globalThis as { process?: { versions?: { node?: string } } })
    .process;
  if (typeof proc?.versions?.node === 'string') {
    const wt = await import('node:worker_threads');
    if (!wt.isMainThread && wt.parentPort) {
      const port = wt.parentPort;
      const host = new NsxWasmWorkerHost(
        wt.workerData as SerializableWorkerLoaderConfig | undefined,
      );
      port.on('message', (msg: unknown) => {
        void host.handleMessage(msg, {
          post: (resp) => port.postMessage(resp),
        });
      });
    }
    return;
  }
  const webScope = globalThis as unknown as {
    postMessage?: (msg: unknown) => void;
    addEventListener?: (
      type: string,
      cb: (ev: MessageEvent<unknown>) => void,
    ) => void;
    document?: unknown;
  };
  if (
    typeof webScope.postMessage === 'function' &&
    typeof webScope.addEventListener === 'function' &&
    webScope.document === undefined
  ) {
    const host = new NsxWasmWorkerHost();
    webScope.addEventListener('message', (ev: MessageEvent<unknown>) => {
      void host.handleMessage(ev.data, {
        post: (resp) => webScope.postMessage?.(resp),
      });
    });
  }
}

void attachDefaultWorkerRuntime();
