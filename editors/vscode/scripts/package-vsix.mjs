// SPDX-License-Identifier: Apache-2.0
import { existsSync, mkdirSync, readFileSync, writeFileSync } from 'node:fs';
import { dirname, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import { deflateRawSync } from 'node:zlib';

const extRoot = resolve(dirname(fileURLToPath(import.meta.url)), '..');

function buildCrc32Table() {
  const table = new Uint32Array(256);
  for (let i = 0; i < 256; i += 1) {
    let crc = i;
    for (let bit = 0; bit < 8; bit += 1) {
      crc = (crc & 1) !== 0 ? (0xedb88320 ^ (crc >>> 1)) >>> 0 : crc >>> 1;
    }
    table[i] = crc >>> 0;
  }
  return table;
}

const CRC32_TABLE = buildCrc32Table();

function computeCrc32(buf) {
  let crc = 0xffffffff;
  for (let i = 0; i < buf.length; i += 1) {
    crc = (CRC32_TABLE[(crc ^ buf[i]) & 0xff] ^ (crc >>> 8)) >>> 0;
  }
  return (crc ^ 0xffffffff) >>> 0;
}

function escapeXmlText(raw) {
  return String(raw)
    .replace(/&/g, '&amp;')
    .replace(/</g, '&lt;')
    .replace(/>/g, '&gt;')
    .replace(/"/g, '&quot;');
}

function buildContentTypesXml() {
  return [
    '<?xml version="1.0" encoding="utf-8"?>',
    '<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types">',
    '  <Default Extension="json" ContentType="application/json"/>',
    '  <Default Extension="js" ContentType="application/javascript"/>',
    '  <Default Extension="css" ContentType="text/css"/>',
    '  <Default Extension="md" ContentType="text/markdown"/>',
    '  <Default Extension="vsixmanifest" ContentType="text/xml"/>',
    '</Types>',
    '',
  ].join('\n');
}

function buildVsixManifestXml(pkg) {
  const tags = Array.isArray(pkg.keywords) ? pkg.keywords.join(',') : 'nsx,hdl';
  const categories = Array.isArray(pkg.categories)
    ? pkg.categories.join(',')
    : 'Programming Languages';
  const vscodeEngine = pkg.engines?.vscode ?? '^1.96.0';

  return [
    '<?xml version="1.0" encoding="utf-8"?>',
    '<PackageManifest Version="2.0.0" xmlns="http://schemas.microsoft.com/developer/vsx-schema/2011" xmlns:d="http://schemas.microsoft.com/developer/vsx-schema-design/2011">',
    '  <Metadata>',
    `    <Identity Language="en-US" Id="${escapeXmlText(pkg.name)}" Version="${escapeXmlText(pkg.version)}" Publisher="${escapeXmlText(pkg.publisher)}"/>`,
    `    <DisplayName>${escapeXmlText(pkg.displayName ?? pkg.name)}</DisplayName>`,
    `    <Description xml:space="preserve">${escapeXmlText(pkg.description ?? '')}</Description>`,
    `    <Tags>${escapeXmlText(tags)}</Tags>`,
    `    <Categories>${escapeXmlText(categories)}</Categories>`,
    '    <GalleryFlags>Public</GalleryFlags>',
    '    <Properties>',
    `      <Property Id="Microsoft.VisualStudio.Code.Engine" Value="${escapeXmlText(vscodeEngine)}"/>`,
    '      <Property Id="Microsoft.VisualStudio.Code.ExtensionDependencies" Value=""/>',
    '      <Property Id="Microsoft.VisualStudio.Code.ExtensionPack" Value=""/>',
    '      <Property Id="Microsoft.VisualStudio.Code.ExtensionKind" Value="workspace"/>',
    '    </Properties>',
    '    <License>extension/LICENSE.md</License>',
    '  </Metadata>',
    '  <Installation>',
    '    <InstallationTarget Id="Microsoft.VisualStudio.Code"/>',
    '  </Installation>',
    '  <Dependencies/>',
    '  <Assets>',
    '    <Asset Type="Microsoft.VisualStudio.Code.Manifest" Path="extension/package.json" Addressable="true"/>',
    '    <Asset Type="Microsoft.VisualStudio.Services.Content.Details" Path="extension/README.md" Addressable="true"/>',
    '    <Asset Type="Microsoft.VisualStudio.Services.Content.License" Path="extension/LICENSE.md" Addressable="true"/>',
    '  </Assets>',
    '</PackageManifest>',
    '',
  ].join('\n');
}

function createZipEntryHeader(nameBuf, crc, compLen, rawLen, offset, isCentral) {
  const fixedDosTime = 0x0000;
  const fixedDosDate = (45 << 9) | (1 << 5) | 1; // 2025-01-01 deterministic
  const buf = Buffer.alloc(isCentral ? 46 + nameBuf.length : 30 + nameBuf.length);

  if (isCentral) {
    buf.writeUInt32LE(0x02014b50, 0);
    buf.writeUInt16LE(20, 4);
    buf.writeUInt16LE(20, 6);
    buf.writeUInt16LE(0x0800, 8);
    buf.writeUInt16LE(8, 10);
    buf.writeUInt16LE(fixedDosTime, 12);
    buf.writeUInt16LE(fixedDosDate, 14);
    buf.writeUInt32LE(crc, 16);
    buf.writeUInt32LE(compLen, 20);
    buf.writeUInt32LE(rawLen, 24);
    buf.writeUInt16LE(nameBuf.length, 28);
    buf.writeUInt32LE(0x81a40000, 38);
    buf.writeUInt32LE(offset, 42);
    nameBuf.copy(buf, 46);
  } else {
    buf.writeUInt32LE(0x04034b50, 0);
    buf.writeUInt16LE(20, 4);
    buf.writeUInt16LE(0x0800, 6);
    buf.writeUInt16LE(8, 8);
    buf.writeUInt16LE(fixedDosTime, 10);
    buf.writeUInt16LE(fixedDosDate, 12);
    buf.writeUInt32LE(crc, 14);
    buf.writeUInt32LE(compLen, 18);
    buf.writeUInt32LE(rawLen, 22);
    buf.writeUInt16LE(nameBuf.length, 26);
    nameBuf.copy(buf, 30);
  }
  return buf;
}

function buildDeterministicZip(entries) {
  const localChunks = [];
  const centralChunks = [];
  let offset = 0;

  for (const entry of entries) {
    const nameBuf = Buffer.from(entry.archivePath, 'utf8');
    const rawBuf = entry.data;
    const compBuf = deflateRawSync(rawBuf, { level: 9 });
    const crc = computeCrc32(rawBuf);
    const localHeader = createZipEntryHeader(
      nameBuf,
      crc,
      compBuf.length,
      rawBuf.length,
      offset,
      false,
    );
    const centralHeader = createZipEntryHeader(
      nameBuf,
      crc,
      compBuf.length,
      rawBuf.length,
      offset,
      true,
    );
    localChunks.push(localHeader, compBuf);
    centralChunks.push(centralHeader);
    offset += localHeader.length + compBuf.length;
  }

  const centralDirBuf = Buffer.concat(centralChunks);
  const eocd = Buffer.alloc(22);
  eocd.writeUInt32LE(0x06054b50, 0);
  eocd.writeUInt16LE(entries.length, 8);
  eocd.writeUInt16LE(entries.length, 10);
  eocd.writeUInt32LE(centralDirBuf.length, 12);
  eocd.writeUInt32LE(offset, 16);

  return Buffer.concat([...localChunks, centralDirBuf, eocd]);
}

function parseCliOptions(argv) {
  let versionOverride = '';
  let outDir = extRoot;
  for (let i = 0; i < argv.length; i += 1) {
    const arg = argv[i];
    if (arg === '--version' && i + 1 < argv.length) {
      versionOverride = argv[i + 1].trim();
      i += 1;
    } else if (arg.startsWith('--version=')) {
      versionOverride = arg.slice('--version='.length).trim();
    } else if (arg === '--out-dir' && i + 1 < argv.length) {
      outDir = resolve(argv[i + 1]);
      i += 1;
    } else if (arg.startsWith('--out-dir=')) {
      outDir = resolve(arg.slice('--out-dir='.length));
    } else {
      throw new Error(`Unknown package-vsix.mjs argument: ${arg}`);
    }
  }
  return { versionOverride, outDir };
}

function normalizeVsixManifestVersion(rawVersion) {
  const match = /^(\d+\.\d+\.\d+)/.exec(rawVersion);
  if (!match) {
    throw new Error(
      `Cannot extract MAJOR.MINOR.PATCH numeric semver for VSIX manifest from '${rawVersion}'`,
    );
  }
  return match[1];
}

function collectExtensionFiles(pkg, rawPkgBytes) {
  const relativeFiles = [
    'README.md',
    'LICENSE.md',
    'NOTICE.md',
    'THIRD_PARTY_NOTICES.md',
    'language-configuration.json',
    'nsx-toml.language-configuration.json',
    'syntaxes/nsx.tmLanguage.json',
    'syntaxes/nsx-toml.tmLanguage.json',
    'dist/extension.js',
    'dist/webview.js',
    'dist/webview.css',
  ];

  const entries = [
    {
      archivePath: '[Content_Types].xml',
      data: Buffer.from(buildContentTypesXml(), 'utf8'),
    },
    {
      archivePath: 'extension.vsixmanifest',
      data: Buffer.from(buildVsixManifestXml(pkg), 'utf8'),
    },
    {
      archivePath: 'extension/package.json',
      data: rawPkgBytes,
    },
  ];

  for (const rel of relativeFiles) {
    const abs = resolve(extRoot, rel);
    if (!existsSync(abs)) {
      throw new Error(`Missing required VSIX asset: ${abs}`);
    }
    entries.push({
      archivePath: `extension/${rel}`,
      data: readFileSync(abs),
    });
  }
  return entries;
}

const { versionOverride, outDir } = parseCliOptions(process.argv.slice(2));
const diskPkgBytes = readFileSync(resolve(extRoot, 'package.json'));
const diskPkgJson = JSON.parse(diskPkgBytes.toString('utf8'));
const artifactVersion = versionOverride || String(diskPkgJson.version);
const manifestVersion = normalizeVsixManifestVersion(artifactVersion);
const effectivePkg =
  manifestVersion === diskPkgJson.version
    ? diskPkgJson
    : { ...diskPkgJson, version: manifestVersion };
const archivePkgBytes =
  manifestVersion === diskPkgJson.version && !versionOverride
    ? diskPkgBytes
    : Buffer.from(`${JSON.stringify(effectivePkg, null, 2)}\n`, 'utf8');

mkdirSync(outDir, { recursive: true });
const vsixFileName = `${effectivePkg.name}-${artifactVersion}.vsix`;
const vsixOutPath = resolve(outDir, vsixFileName);
const zipBuffer = buildDeterministicZip(
  collectExtensionFiles(effectivePkg, archivePkgBytes),
);
writeFileSync(vsixOutPath, zipBuffer);
process.stdout.write(`Packaged ${vsixFileName} (${zipBuffer.length} bytes)\n`);
