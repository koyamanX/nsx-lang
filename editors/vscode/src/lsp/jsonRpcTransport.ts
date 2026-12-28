// SPDX-License-Identifier: Apache-2.0
import type { Readable, Writable } from 'node:stream';

export interface JsonRpcRequestMessage {
  jsonrpc: '2.0';
  id: number;
  method: string;
  params?: unknown;
}

export interface JsonRpcNotificationMessage {
  jsonrpc: '2.0';
  method: string;
  params?: unknown;
}

export interface JsonRpcResponseMessage {
  jsonrpc: '2.0';
  id: number | null;
  result?: unknown;
  error?: {
    code: number;
    message: string;
    data?: unknown;
  };
}

interface PendingRequest {
  resolve: (value: unknown) => void;
  reject: (err: Error) => void;
}

function parseContentLength(headerBlock: string): number | null {
  for (const rawLine of headerBlock.split('\r\n')) {
    const colon = rawLine.indexOf(':');
    if (colon <= 0) continue;
    const key = rawLine.slice(0, colon).trim().toLowerCase();
    if (key === 'content-length') {
      const parsed = Number.parseInt(rawLine.slice(colon + 1).trim(), 10);
      return Number.isFinite(parsed) && parsed >= 0 ? parsed : null;
    }
  }
  return null;
}

export class JsonRpcTransport {
  private readonly output: Writable;
  private readonly onNotification: (method: string, params: unknown) => void;
  private readonly pending = new Map<number, PendingRequest>();
  private nextId = 1;
  private buffer: Buffer = Buffer.alloc(0);
  private closed = false;

  public constructor(
    input: Readable,
    output: Writable,
    onNotification: (method: string, params: unknown) => void,
  ) {
    this.output = output;
    this.onNotification = onNotification;
    input.on('data', (chunk: Buffer | string) => {
      const buf = Buffer.isBuffer(chunk) ? chunk : Buffer.from(chunk, 'utf8');
      this.appendChunk(buf);
    });
    input.on('error', (err: unknown) => {
      const reason =
        err instanceof Error ? err : new Error(`LSP input stream error: ${String(err)}`);
      this.disposeAllPending(reason);
    });
    output.on('error', (err: unknown) => {
      const reason =
        err instanceof Error ? err : new Error(`LSP output stream error: ${String(err)}`);
      this.disposeAllPending(reason);
    });
    input.on('close', () => {
      this.disposeAllPending(new Error('LSP stdio transport closed'));
    });
  }

  public sendNotification(method: string, params?: unknown): void {
    if (this.closed) return;
    const payload: JsonRpcNotificationMessage = {
      jsonrpc: '2.0',
      method,
      ...(params !== undefined ? { params } : {}),
    };
    this.writeFrame(payload);
  }

  public sendRequest<T = unknown>(method: string, params?: unknown): Promise<T> {
    if (this.closed) {
      return Promise.reject(new Error(`Cannot call ${method}: transport closed`));
    }
    const id = this.nextId;
    this.nextId += 1;
    const payload: JsonRpcRequestMessage = {
      jsonrpc: '2.0',
      id,
      method,
      ...(params !== undefined ? { params } : {}),
    };
    return new Promise<T>((resolve, reject) => {
      this.pending.set(id, {
        resolve: (val) => resolve(val as T),
        reject,
      });
      this.writeFrame(payload);
    });
  }

  public close(): void {
    this.disposeAllPending(new Error('LSP transport disposed'));
  }

  private writeFrame(payload: unknown): void {
    const body = Buffer.from(JSON.stringify(payload), 'utf8');
    const header = Buffer.from(`Content-Length: ${body.length}\r\n\r\n`, 'ascii');
    try {
      this.output.write(Buffer.concat([header, body]), (err) => {
        if (err) {
          this.disposeAllPending(err);
        }
      });
    } catch (err) {
      const reason =
        err instanceof Error ? err : new Error(`LSP write error: ${String(err)}`);
      this.disposeAllPending(reason);
    }
  }

  private appendChunk(chunk: Buffer): void {
    this.buffer = this.buffer.length === 0 ? chunk : Buffer.concat([this.buffer, chunk]);
    while (this.tryConsumeFrame()) {
      // Drain all complete frames currently buffered.
    }
  }

  private tryConsumeFrame(): boolean {
    const sepIdx = this.buffer.indexOf('\r\n\r\n');
    if (sepIdx < 0) return false;
    const headerStr = this.buffer.subarray(0, sepIdx).toString('ascii');
    const contentLength = parseContentLength(headerStr);
    const bodyStart = sepIdx + 4;
    if (contentLength === null) {
      this.buffer = this.buffer.subarray(bodyStart);
      return true;
    }
    if (this.buffer.length < bodyStart + contentLength) {
      return false;
    }
    const rawJson = this.buffer
      .subarray(bodyStart, bodyStart + contentLength)
      .toString('utf8');
    this.buffer = this.buffer.subarray(bodyStart + contentLength);
    this.dispatchPayload(rawJson);
    return true;
  }

  private dispatchPayload(rawJson: string): void {
    let msg: Record<string, unknown>;
    try {
      msg = JSON.parse(rawJson) as Record<string, unknown>;
    } catch {
      return;
    }
    if (typeof msg['id'] === 'number' && !('method' in msg)) {
      this.resolveResponse(msg as unknown as JsonRpcResponseMessage);
      return;
    }
    if (typeof msg['method'] === 'string') {
      this.onNotification(msg['method'], msg['params']);
    }
  }

  private resolveResponse(resp: JsonRpcResponseMessage): void {
    if (resp.id === null) return;
    const entry = this.pending.get(resp.id);
    if (!entry) return;
    this.pending.delete(resp.id);
    if (resp.error) {
      entry.reject(new Error(`LSP error (${resp.error.code}): ${resp.error.message}`));
    } else {
      entry.resolve(resp.result);
    }
  }

  private disposeAllPending(reason: Error): void {
    if (this.closed) return;
    this.closed = true;
    for (const entry of this.pending.values()) {
      entry.reject(reason);
    }
    this.pending.clear();
  }
}
