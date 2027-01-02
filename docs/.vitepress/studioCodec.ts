// SPDX-License-Identifier: Apache-2.0
import { readFileSync } from 'node:fs';
import { posix, resolve } from 'node:path';
import { deflateRawSync } from 'node:zlib';
import type MarkdownIt from 'markdown-it';

export type StudioAutorun = 'verify' | 'sim' | 'diagram' | 'analyze';

export interface StudioVirtualFile {
  path: string;
  content: string;
}

export interface StudioProjectPayload {
  v: 1;
  title: string;
  top: string;
  activeFile: string;
  autorun?: StudioAutorun;
  prove?: boolean;
  files: StudioVirtualFile[];
}

interface SnippetEntry {
  path: string;
  content: string;
  stdlib: string[];
  verifyProve: boolean;
}

const STDLIB_PACKAGES: Readonly<Record<string, readonly string[]>> = {
  fifo: ['stdlib/fifo/include/fifo.nsxh', 'stdlib/fifo/src/fifo.nsx'],
  arbiter: [
    'stdlib/arbiter/include/arbiter.nsxh',
    'stdlib/arbiter/src/arbiter.nsx',
  ],
  sram: ['stdlib/sram/include/sram.nsxh', 'stdlib/sram/src/sram.nsx'],
  sync: ['stdlib/sync/include/sync.nsxh', 'stdlib/sync/src/sync.nsx'],
  io: ['stdlib/io/include/io.nsxh', 'stdlib/io/src/io.nsx'],
};

const DOC_DIRECTIVE_RE = /<!--\s*nsx-doc-test:\s*([\s\S]*?)-->/;
const STUDIO_TAG_RE = /<StudioLink\b([\s\S]*?)\/>/g;
const ATTR_RE = /([A-Za-z_:][-A-Za-z0-9_:.]*)\s*=\s*"([^"]*)"/g;

export function encodeStudioProject(payload: StudioProjectPayload): string {
  const rawJson = Buffer.from(JSON.stringify(payload), 'utf8');
  return deflateRawSync(rawJson).toString('base64url');
}

export function computeRelStudioPrefix(relativePath: string): string {
  const normalized = relativePath.replace(/\\/g, '/').replace(/^\/+/, '');
  if (!normalized.includes('/')) {
    return '';
  }
  const depth = normalized.split('/').length - 1;
  return '../'.repeat(depth);
}

function parseDirectiveTokens(raw: string): Record<string, string> {
  const out: Record<string, string> = {};
  for (const part of raw.trim().split(/\s+/)) {
    if (!part) {
      continue;
    }
    const eqIdx = part.indexOf('=');
    if (eqIdx < 0) {
      out[part] = 'true';
    } else {
      out[part.slice(0, eqIdx)] = part.slice(eqIdx + 1);
    }
  }
  return out;
}

function parseHtmlAttrs(attrText: string): Record<string, string> {
  const attrs: Record<string, string> = {};
  for (const match of attrText.matchAll(ATTR_RE)) {
    attrs[match[1]!] = match[2]!;
  }
  return attrs;
}

function splitCsv(raw: string | undefined): string[] {
  if (!raw) {
    return [];
  }
  return raw
    .split(',')
    .map((s) => s.trim())
    .filter((s) => s.length > 0);
}

export function loadStdlibFiles(
  repoRoot: string,
  pkgNames: readonly string[],
): StudioVirtualFile[] {
  const seen = new Set<string>();
  const files: StudioVirtualFile[] = [];
  for (const pkg of pkgNames) {
    const relPaths = STDLIB_PACKAGES[pkg];
    if (!relPaths) {
      throw new Error(`Unknown stdlib package '${pkg}' in StudioLink`);
    }
    for (const rel of relPaths) {
      if (seen.has(rel)) {
        continue;
      }
      seen.add(rel);
      const abs = resolve(repoRoot, rel);
      files.push({ path: rel, content: readFileSync(abs, 'utf8') });
    }
  }
  return files;
}

function collectPageTargets(
  tokens: MarkdownIt.Token[],
): Map<string, SnippetEntry[]> {
  const targets = new Map<string, SnippetEntry[]>();
  let pendingDirective: Record<string, string> | null = null;
  let autoIndex = 0;

  for (const tok of tokens) {
    if (tok.type === 'html_block' || tok.type === 'html_inline') {
      const m = DOC_DIRECTIVE_RE.exec(tok.content);
      if (m) {
        pendingDirective = parseDirectiveTokens(m[1]!);
      }
      continue;
    }
    if (tok.type !== 'fence') {
      continue;
    }
    const lang = tok.info.trim().split(/[\s{[:]/)[0] ?? '';
    if (lang !== 'nsx' && lang !== 'nsl') {
      pendingDirective = null;
      continue;
    }
    const meta = pendingDirective ?? {};
    pendingDirective = null;
    const key = meta.group ?? meta.id;
    if (!key) {
      continue;
    }
    const list = targets.get(key) ?? [];
    const defaultPath =
      list.length === 0 ? 'src/main.nsx' : `src/part_${++autoIndex}.nsx`;
    const entry: SnippetEntry = {
      path: posix.normalize(meta.path ?? defaultPath),
      content: tok.content,
      stdlib: splitCsv(meta.stdlib),
      verifyProve: meta['verify-prove'] === 'true',
    };
    list.push(entry);
    targets.set(key, list);
    if (meta.id && meta.group && meta.id !== meta.group) {
      targets.set(meta.id, [entry]);
    }
  }
  return targets;
}

function escapeHtmlAttr(val: string): string {
  return val
    .replace(/&/g, '&amp;')
    .replace(/"/g, '&quot;')
    .replace(/</g, '&lt;')
    .replace(/>/g, '&gt;');
}

function buildPayloadFromAttrs(
  attrs: Record<string, string>,
  targets: Map<string, SnippetEntry[]>,
  repoRoot: string,
  pagePath: string,
): StudioProjectPayload {
  const targetKey = attrs.target ?? '';
  const entries = targets.get(targetKey);
  if (!entries || entries.length === 0) {
    throw new Error(
      `StudioLink target '${targetKey}' not found in ${pagePath}`,
    );
  }
  const excludeTests = attrs['exclude-tests'] === 'true';
  const filtered = excludeTests
    ? entries.filter((e) => !e.path.startsWith('tests/'))
    : entries;
  const stdlibPkgs = [
    ...filtered.flatMap((e) => e.stdlib),
    ...splitCsv(attrs.stdlib),
  ];
  const stdlibFiles = loadStdlibFiles(repoRoot, stdlibPkgs);
  const userFiles = filtered.map((e) => ({ path: e.path, content: e.content }));
  const files = [...stdlibFiles, ...userFiles];
  const activeFile = attrs['active-file'] ?? userFiles[0]?.path ?? 'src/main.nsx';
  const autorun = attrs.autorun as StudioAutorun | undefined;
  const expectVerify = attrs['expect-verify'] ?? '';
  const prove =
    attrs.prove === 'true' ||
    expectVerify === 'PROVED' ||
    (attrs.prove !== 'false' &&
      !expectVerify &&
      filtered.some((e) => e.verifyProve));
  return {
    v: 1,
    title: attrs.title ?? targetKey,
    top: attrs.top ?? '',
    activeFile,
    ...(autorun ? { autorun } : {}),
    ...(prove ? { prove: true } : {}),
    files,
  };
}

function rewriteStudioTag(
  fullTag: string,
  attrBody: string,
  targets: Map<string, SnippetEntry[]>,
  repoRoot: string,
  relPath: string,
): string {
  const attrs = parseHtmlAttrs(attrBody);
  if (attrs.payload) {
    return fullTag;
  }
  const payloadObj = buildPayloadFromAttrs(attrs, targets, repoRoot, relPath);
  const encoded = encodeStudioProject(payloadObj);
  const relPrefix = computeRelStudioPrefix(relPath);
  const injected = [
    `payload="${escapeHtmlAttr(encoded)}"`,
    `rel-prefix="${escapeHtmlAttr(relPrefix)}"`,
    `file-count="${payloadObj.files.length}"`,
  ].join(' ');
  return `<StudioLink ${attrBody.trim()} ${injected} />`;
}

export function installStudioMarkdownPlugin(
  md: MarkdownIt,
  docsDir: string,
): void {
  const repoRoot = resolve(docsDir, '..');
  md.core.ruler.push('nsx_studio_link_injector', (state) => {
    const relPath =
      (state.env as { relativePath?: string } | undefined)?.relativePath ?? '';
    const targets = collectPageTargets(state.tokens);
    for (const tok of state.tokens) {
      if (
        (tok.type === 'html_block' || tok.type === 'html_inline') &&
        tok.content.includes('<StudioLink')
      ) {
        tok.content = tok.content.replace(
          STUDIO_TAG_RE,
          (full, attrBody: string) =>
            rewriteStudioTag(full, attrBody, targets, repoRoot, relPath),
        );
      }
    }
  });
}
