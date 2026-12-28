// SPDX-License-Identifier: Apache-2.0
import * as esbuild from 'esbuild';
import {
  copyFileSync,
  existsSync,
  mkdirSync,
  readFileSync,
  rmSync,
  writeFileSync,
} from 'node:fs';
import { dirname, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

const extRoot = resolve(dirname(fileURLToPath(import.meta.url)), '..');
const repoRoot = resolve(extRoot, '..', '..');
const distDir = resolve(extRoot, 'dist');

async function buildExtensionBundles() {
  rmSync(distDir, { recursive: true, force: true });
  mkdirSync(distDir, { recursive: true });

  for (const legalDoc of ['LICENSE.md', 'NOTICE.md']) {
    copyFileSync(resolve(repoRoot, legalDoc), resolve(extRoot, legalDoc));
  }
  const thirdPartySrc = resolve(repoRoot, 'packaging', 'THIRD_PARTY_NOTICES.md');
  if (existsSync(thirdPartySrc)) {
    const rewrittenNotices = readFileSync(thirdPartySrc, 'utf8')
      .replaceAll('](../LICENSE.md)', '](LICENSE.md)')
      .replaceAll('](../NOTICE.md)', '](NOTICE.md)');
    writeFileSync(
      resolve(extRoot, 'THIRD_PARTY_NOTICES.md'),
      rewrittenNotices,
      'utf8',
    );
  }

  await esbuild.build({
    entryPoints: [resolve(extRoot, 'src', 'extension.ts')],
    outfile: resolve(distDir, 'extension.js'),
    bundle: true,
    platform: 'node',
    format: 'cjs',
    target: 'node22',
    external: ['vscode'],
    sourcemap: false,
    legalComments: 'inline',
  });

  await esbuild.build({
    entryPoints: [resolve(extRoot, 'src', 'webview', 'main.ts')],
    outfile: resolve(distDir, 'webview.js'),
    bundle: true,
    platform: 'browser',
    format: 'iife',
    target: 'es2022',
    sourcemap: false,
    legalComments: 'inline',
  });

  await esbuild.build({
    entryPoints: [resolve(extRoot, 'src', 'webview', 'webview.css')],
    outfile: resolve(distDir, 'webview.css'),
    bundle: true,
    sourcemap: false,
  });
}

await buildExtensionBundles();
