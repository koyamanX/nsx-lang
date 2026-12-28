// SPDX-License-Identifier: Apache-2.0
import * as esbuild from 'esbuild';
import {
  copyFileSync,
  existsSync,
  mkdirSync,
  readFileSync,
  readdirSync,
  rmSync,
  statSync,
  writeFileSync,
} from 'node:fs';
import { dirname, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

const webRoot = resolve(dirname(fileURLToPath(import.meta.url)), '..');
const repoRoot = resolve(webRoot, '..');
const distDir = resolve(webRoot, 'dist');
const wasmOutDir = resolve(distDir, 'wasm');

function resolveWasmArtifacts() {
  const candidates = [
    resolve(repoRoot, 'wasm', 'dist', 'wasm'),
    resolve(repoRoot, 'build-wasm'),
  ];
  for (const dir of candidates) {
    const jsPath = resolve(dir, 'nsx_frontend.js');
    const wasmPath = resolve(dir, 'nsx_frontend.wasm');
    if (existsSync(jsPath) && existsSync(wasmPath)) {
      return { jsPath, wasmPath };
    }
  }
  throw new Error(
    'Missing nsx_frontend.{js,wasm}. Build build-wasm and @nsx/wasm before building @nsx/web-studio.',
  );
}

async function buildWebStudio() {
  rmSync(distDir, { recursive: true, force: true });
  mkdirSync(wasmOutDir, { recursive: true });

  const { jsPath, wasmPath } = resolveWasmArtifacts();
  copyFileSync(jsPath, resolve(wasmOutDir, 'nsx_frontend.js'));
  copyFileSync(wasmPath, resolve(wasmOutDir, 'nsx_frontend.wasm'));
  copyFileSync(resolve(webRoot, 'src', 'index.html'), resolve(distDir, 'index.html'));

  for (const docName of ['LICENSE.md', 'NOTICE.md']) {
    const srcDoc = resolve(repoRoot, docName);
    if (existsSync(srcDoc)) {
      copyFileSync(srcDoc, resolve(webRoot, docName));
      copyFileSync(srcDoc, resolve(distDir, docName));
    }
  }
  const thirdPartySrc = resolve(repoRoot, 'packaging', 'THIRD_PARTY_NOTICES.md');
  if (existsSync(thirdPartySrc)) {
    const rewrittenNotices = readFileSync(thirdPartySrc, 'utf8')
      .replaceAll('](../LICENSE.md)', '](LICENSE.md)')
      .replaceAll('](../NOTICE.md)', '](NOTICE.md)');
    writeFileSync(
      resolve(distDir, 'THIRD_PARTY_NOTICES.md'),
      rewrittenNotices,
      'utf8',
    );
  }

  await esbuild.build({
    entryPoints: { app: resolve(webRoot, 'src', 'main.ts') },
    outdir: distDir,
    bundle: true,
    platform: 'browser',
    format: 'esm',
    target: 'es2022',
    external: ['node:*'],
    minify: true,
    sourcemap: false,
    publicPath: './',
    assetNames: 'assets/[name]-[hash]',
    loader: {
      '.ttf': 'file',
    },
    legalComments: 'none',
  });

  await esbuild.build({
    entryPoints: [
      resolve(
        webRoot,
        'node_modules',
        'monaco-editor',
        'esm',
        'vs',
        'editor',
        'editor.worker.js',
      ),
    ],
    outfile: resolve(distDir, 'editor.worker.js'),
    bundle: true,
    platform: 'browser',
    format: 'esm',
    target: 'es2022',
    external: ['node:*'],
    minify: true,
    sourcemap: false,
    legalComments: 'none',
  });

  await esbuild.build({
    entryPoints: [resolve(webRoot, 'src', 'workerEntry.ts')],
    outfile: resolve(distDir, 'nsx.worker.js'),
    bundle: true,
    platform: 'browser',
    format: 'esm',
    target: 'es2022',
    external: ['node:*'],
    minify: true,
    sourcemap: false,
    legalComments: 'none',
  });

  const summary = [];
  for (const entry of readdirSync(distDir)) {
    const full = resolve(distDir, entry);
    const st = statSync(full);
    if (st.isFile()) {
      summary.push(`${entry}: ${(st.size / 1024).toFixed(1)} KiB`);
    }
  }
  console.log(`[nsx-web-studio] Built offline bundle -> ${summary.join(', ')}`);
}

await buildWebStudio();
