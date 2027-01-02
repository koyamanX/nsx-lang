// SPDX-License-Identifier: Apache-2.0
import assert from 'node:assert/strict';
import { existsSync, readFileSync, statSync } from 'node:fs';
import { resolve } from 'node:path';
import test from 'node:test';
import { inflateRawSync } from 'node:zlib';

const extRoot = resolve(__dirname, '..', '..');

interface ParsedZipEntry {
  name: string;
  compressedSize: number;
  uncompressedSize: number;
  data: Buffer;
}

function parseZipArchive(zipBuf: Buffer): Map<string, ParsedZipEntry> {
  let eocdOffset = -1;
  for (let i = zipBuf.length - 22; i >= 0; i -= 1) {
    if (zipBuf.readUInt32LE(i) === 0x06054b50) {
      eocdOffset = i;
      break;
    }
  }
  assert.ok(eocdOffset >= 0, 'Missing ZIP End-of-Central-Directory signature');

  const totalEntries = zipBuf.readUInt16LE(eocdOffset + 10);
  const cdOffset = zipBuf.readUInt32LE(eocdOffset + 16);
  const entries = new Map<string, ParsedZipEntry>();

  let ptr = cdOffset;
  for (let idx = 0; idx < totalEntries; idx += 1) {
    assert.equal(zipBuf.readUInt32LE(ptr), 0x02014b50);
    const method = zipBuf.readUInt16LE(ptr + 10);
    const compressedSize = zipBuf.readUInt32LE(ptr + 20);
    const uncompressedSize = zipBuf.readUInt32LE(ptr + 24);
    const nameLen = zipBuf.readUInt16LE(ptr + 28);
    const extraLen = zipBuf.readUInt16LE(ptr + 30);
    const commentLen = zipBuf.readUInt16LE(ptr + 32);
    const localHeaderOffset = zipBuf.readUInt32LE(ptr + 42);
    const name = zipBuf.subarray(ptr + 46, ptr + 46 + nameLen).toString('utf8');

    assert.equal(zipBuf.readUInt32LE(localHeaderOffset), 0x04034b50);
    const localNameLen = zipBuf.readUInt16LE(localHeaderOffset + 26);
    const localExtraLen = zipBuf.readUInt16LE(localHeaderOffset + 28);
    const dataStart = localHeaderOffset + 30 + localNameLen + localExtraLen;
    const rawSlice = zipBuf.subarray(dataStart, dataStart + compressedSize);
    const data = method === 8 ? inflateRawSync(rawSlice) : Buffer.from(rawSlice);
    assert.equal(data.length, uncompressedSize, `Size mismatch inflating ${name}`);

    entries.set(name, { name, compressedSize, uncompressedSize, data });
    ptr += 46 + nameLen + extraLen + commentLen;
  }
  return entries;
}

const expectedVersion = readFileSync(
  resolve(extRoot, '..', '..', 'VERSION'),
  'utf8',
).trim();

test(`vscode-nsx-${expectedVersion}.vsix is a valid, lightweight (< 2 MB), node_modules-free OPC archive`, () => {
  const vsixPath = resolve(extRoot, `vscode-nsx-${expectedVersion}.vsix`);
  assert.ok(existsSync(vsixPath), `Expected packaged VSIX at ${vsixPath}`);

  const st = statSync(vsixPath);
  assert.ok(st.size > 1024, 'VSIX unexpectedly tiny');
  assert.ok(st.size < 2 * 1024 * 1024, `VSIX exceeds 2 MB limit: ${st.size} bytes`);

  const entries = parseZipArchive(readFileSync(vsixPath));
  const requiredPaths = [
    '[Content_Types].xml',
    'extension.vsixmanifest',
    'extension/package.json',
    'extension/README.md',
    'extension/LICENSE.md',
    'extension/NOTICE.md',
    'extension/THIRD_PARTY_NOTICES.md',
    'extension/language-configuration.json',
    'extension/syntaxes/nsx.tmLanguage.json',
    'extension/syntaxes/nsx-toml.tmLanguage.json',
    'extension/dist/extension.js',
    'extension/dist/webview.js',
    'extension/dist/webview.css',
  ];

  for (const reqPath of requiredPaths) {
    assert.ok(entries.has(reqPath), `Missing required VSIX entry: ${reqPath}`);
  }

  for (const entryName of entries.keys()) {
    assert.ok(
      !entryName.includes('node_modules/'),
      `VSIX must not bundle node_modules bloat: ${entryName}`,
    );
  }

  const manifestXml = entries.get('extension.vsixmanifest')!.data.toString('utf8');
  assert.ok(manifestXml.includes('Id="vscode-nsx"'));
  assert.ok(manifestXml.includes(`Version="${expectedVersion}"`));

  const pkgJson = JSON.parse(
    entries.get('extension/package.json')!.data.toString('utf8'),
  ) as Record<string, unknown>;
  assert.equal(pkgJson['name'], 'vscode-nsx');
  assert.equal(pkgJson['version'], expectedVersion);
  assert.equal(pkgJson['license'], 'Apache-2.0');
});
