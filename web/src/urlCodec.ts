// SPDX-License-Identifier: Apache-2.0
import { normalizeStudioPath } from './intelligence/formatters.js';

export type StudioAutorunAction = 'verify' | 'sim' | 'diagram' | 'analyze';
export type StudioHashLocale = 'ja' | 'en' | 'zh';

export interface SharedStudioFile {
  path: string;
  content: string;
}

export interface SharedStudioProject {
  v: 1;
  title?: string;
  top?: string;
  activeFile?: string;
  edition?: '1.0' | '1.1';
  autorun?: StudioAutorunAction;
  prove?: boolean;
  files: Array<{ path: string; content: string }>;
}

export type ParsedStudioHash =
  | { kind: 'none'; locale?: StudioHashLocale }
  | {
      kind: 'project';
      project: SharedStudioProject;
      autorun?: StudioAutorunAction;
      locale?: StudioHashLocale;
    }
  | {
      kind: 'sample';
      sampleId: string;
      autorun?: StudioAutorunAction;
      locale?: StudioHashLocale;
    }
  | { kind: 'error'; message: string };

const VALID_AUTORUNS = new Set<StudioAutorunAction>([
  'verify',
  'sim',
  'diagram',
  'analyze',
]);

export function parseAutorunAction(
  raw: unknown,
): StudioAutorunAction | undefined {
  if (
    typeof raw === 'string' &&
    VALID_AUTORUNS.has(raw as StudioAutorunAction)
  ) {
    return raw as StudioAutorunAction;
  }
  return undefined;
}

export function bytesToBase64Url(bytes: Uint8Array): string {
  let binary = '';
  const chunkSize = 0x4000;
  for (let i = 0; i < bytes.length; i += chunkSize) {
    const slice = bytes.subarray(i, Math.min(i + chunkSize, bytes.length));
    for (let j = 0; j < slice.length; j += 1) {
      binary += String.fromCharCode(slice[j]!);
    }
  }
  return globalThis
    .btoa(binary)
    .replace(/\+/g, '-')
    .replace(/\//g, '_')
    .replace(/=+$/g, '');
}

export function base64UrlToBytes(encoded: string): Uint8Array {
  const trimmed = encoded.trim();
  if (!trimmed) {
    throw new Error('Empty Base64URL payload');
  }
  if (!/^[A-Za-z0-9\-_+/=]+$/.test(trimmed)) {
    throw new Error('Invalid characters in Base64URL payload');
  }
  const std = trimmed
    .replace(/-/g, '+')
    .replace(/_/g, '/')
    .replace(/=+$/g, '');
  if (std.length % 4 === 1) {
    throw new Error('Invalid Base64URL length');
  }
  const padLen = (4 - (std.length % 4)) % 4;
  const binary = globalThis.atob(std + '='.repeat(padLen));
  const out = new Uint8Array(binary.length);
  for (let i = 0; i < binary.length; i += 1) {
    out[i] = binary.charCodeAt(i);
  }
  return out;
}

async function runDeflateTransform(
  input: Uint8Array,
  stream: CompressionStream | DecompressionStream,
): Promise<Uint8Array> {
  const pair = stream as unknown as ReadableWritablePair<Uint8Array, Uint8Array>;
  const writer = pair.writable.getWriter();
  const reader = pair.readable.getReader();
  const writePromise = writer.write(input).then(() => writer.close());
  writePromise.catch(() => {});

  const chunks: Uint8Array[] = [];
  let totalBytes = 0;
  for (;;) {
    const step = await reader.read();
    if (step.done) {
      break;
    }
    chunks.push(step.value);
    totalBytes += step.value.byteLength;
  }
  await writePromise;

  const merged = new Uint8Array(totalBytes);
  let offset = 0;
  for (const chunk of chunks) {
    merged.set(chunk, offset);
    offset += chunk.byteLength;
  }
  return merged;
}

export async function deflateRawBytes(input: Uint8Array): Promise<Uint8Array> {
  return runDeflateTransform(input, new CompressionStream('deflate-raw'));
}

export async function inflateRawBytes(input: Uint8Array): Promise<Uint8Array> {
  return runDeflateTransform(input, new DecompressionStream('deflate-raw'));
}

function validateSharedFiles(rawFiles: unknown[]): SharedStudioFile[] {
  const files: SharedStudioFile[] = [];
  const seenNormalized = new Set<string>();
  for (const entry of rawFiles) {
    if (!entry || typeof entry !== 'object') {
      throw new Error('Invalid file entry in shared project');
    }
    const fRec = entry as Record<string, unknown>;
    const path = typeof fRec['path'] === 'string' ? fRec['path'].trim() : '';
    const content = fRec['content'];
    if (!path || typeof content !== 'string') {
      throw new Error(
        'Each shared project file requires non-empty path and string content',
      );
    }
    const normalized = normalizeStudioPath(path);
    if (!normalized || normalized === '..' || normalized.startsWith('../')) {
      throw new Error(`Invalid file path in shared project: '${path}'`);
    }
    if (seenNormalized.has(normalized)) {
      throw new Error(
        `Duplicate file path in shared project: '${normalized}'`,
      );
    }
    seenNormalized.add(normalized);
    files.push({ path, content });
  }
  return files;
}

function validateSharedProject(raw: unknown): SharedStudioProject {
  if (!raw || typeof raw !== 'object') {
    throw new Error('Shared project payload must be a JSON object');
  }
  const rec = raw as Record<string, unknown>;
  if (rec['v'] !== 1) {
    throw new Error(
      `Unsupported shared project schema version: ${String(rec['v'])}`,
    );
  }
  if (!Array.isArray(rec['files']) || rec['files'].length === 0) {
    throw new Error('Shared project must include at least one file');
  }
  const files = validateSharedFiles(rec['files']);
  const autorun = parseAutorunAction(rec['autorun']);
  const edition =
    rec['edition'] === '1.0' || rec['edition'] === '1.1'
      ? (rec['edition'] as '1.0' | '1.1')
      : undefined;
  return {
    v: 1,
    ...(typeof rec['title'] === 'string' && rec['title']
      ? { title: rec['title'] }
      : {}),
    ...(typeof rec['top'] === 'string' && rec['top'] ? { top: rec['top'] } : {}),
    ...(typeof rec['activeFile'] === 'string' && rec['activeFile']
      ? { activeFile: rec['activeFile'] }
      : {}),
    ...(edition ? { edition } : {}),
    ...(autorun ? { autorun } : {}),
    ...(typeof rec['prove'] === 'boolean' ? { prove: rec['prove'] } : {}),
    files,
  };
}

export async function encodeProjectPayload(
  project: SharedStudioProject,
): Promise<string> {
  const normalized = validateSharedProject(project);
  const utf8 = new TextEncoder().encode(JSON.stringify(normalized));
  const deflated = await deflateRawBytes(utf8);
  return bytesToBase64Url(deflated);
}

export async function decodeProjectPayload(
  payload: string,
): Promise<SharedStudioProject> {
  const rawBytes = base64UrlToBytes(payload);
  const inflated = await inflateRawBytes(rawBytes);
  const jsonText = new TextDecoder('utf-8', { fatal: true }).decode(inflated);
  return validateSharedProject(JSON.parse(jsonText) as unknown);
}

export async function formatProjectHash(
  project: SharedStudioProject,
): Promise<string> {
  const payload = await encodeProjectPayload(project);
  return `#project=${payload}`;
}

function parseHashParams(hash: string): Map<string, string> {
  const stripped = hash.startsWith('#') ? hash.slice(1) : hash;
  const params = new Map<string, string>();
  if (!stripped.trim()) {
    return params;
  }
  for (const part of stripped.split('&')) {
    if (!part) continue;
    const eqIdx = part.indexOf('=');
    if (eqIdx < 0) continue;
    const key = decodeURIComponent(part.slice(0, eqIdx).trim());
    const rawVal = part.slice(eqIdx + 1);
    const val =
      key === 'project'
        ? decodeURIComponent(rawVal)
        : decodeURIComponent(rawVal.trim());
    params.set(key, val);
  }
  return params;
}

function parseHashLocale(raw: string | undefined): StudioHashLocale | undefined {
  const low = raw?.trim().toLowerCase();
  if (low === 'ja' || low === 'en' || low === 'zh') return low;
  return undefined;
}

function parseHashProve(raw: string | undefined): boolean | undefined {
  const low = raw?.trim().toLowerCase();
  if (low === 'true' || low === '1') return true;
  if (low === 'false' || low === '0') return false;
  return undefined;
}

function parseHashEdition(raw: string | undefined): '1.0' | '1.1' | undefined {
  const trimmed = raw?.trim();
  if (trimmed === '1.0' || trimmed === '1.1') return trimmed;
  return undefined;
}

export async function parseStudioLocationHash(
  hash: string,
): Promise<ParsedStudioHash> {
  try {
    const params = parseHashParams(hash);
    if (params.size === 0) {
      return { kind: 'none' };
    }
    const explicitAutorun = parseAutorunAction(params.get('autorun'));
    const locale = parseHashLocale(params.get('lang'));
    const explicitProve = parseHashProve(params.get('prove'));
    const explicitEdition = parseHashEdition(params.get('edition'));
    const projectPayload = params.get('project');
    if (projectPayload !== undefined) {
      const project = await decodeProjectPayload(projectPayload);
      const autorun = explicitAutorun ?? project.autorun;
      const prove = explicitProve ?? project.prove;
      const edition = explicitEdition ?? project.edition;
      return {
        kind: 'project',
        project: {
          ...project,
          ...(edition ? { edition } : {}),
          ...(autorun ? { autorun } : {}),
          ...(typeof prove === 'boolean' ? { prove } : {}),
        },
        ...(autorun ? { autorun } : {}),
        ...(locale ? { locale } : {}),
      };
    }
    const sampleId = params.get('sample');
    if (sampleId) {
      return {
        kind: 'sample',
        sampleId,
        ...(explicitAutorun ? { autorun: explicitAutorun } : {}),
        ...(locale ? { locale } : {}),
      };
    }
    return { kind: 'none', ...(locale ? { locale } : {}) };
  } catch (err) {
    return {
      kind: 'error',
      message: err instanceof Error ? err.message : String(err),
    };
  }
}
