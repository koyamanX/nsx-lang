// SPDX-License-Identifier: Apache-2.0
import { execFileSync } from 'node:child_process';
import { copyFileSync, existsSync, mkdirSync, rmSync, writeFileSync } from 'node:fs';
import { dirname, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

const pkgRoot = resolve(dirname(fileURLToPath(import.meta.url)), '..');
const repoRoot = resolve(pkgRoot, '..');
const distDir = resolve(pkgRoot, 'dist');
const wasmOutDir = resolve(distDir, 'wasm');
const buildWasmDir = resolve(repoRoot, 'build-wasm');
const tscBin = resolve(pkgRoot, 'node_modules', 'typescript', 'bin', 'tsc');

rmSync(distDir, { recursive: true, force: true });
execFileSync(process.execPath, [tscBin, '-p', resolve(pkgRoot, 'tsconfig.json')], {
  cwd: pkgRoot,
  stdio: 'inherit',
});

const wasmJsSrc = resolve(buildWasmDir, 'nsx_frontend.js');
const wasmBinSrc = resolve(buildWasmDir, 'nsx_frontend.wasm');
const allowMissingWasm = process.argv.includes('--allow-missing-wasm');
if (existsSync(wasmJsSrc) && existsSync(wasmBinSrc)) {
  mkdirSync(wasmOutDir, { recursive: true });
  copyFileSync(wasmJsSrc, resolve(wasmOutDir, 'nsx_frontend.js'));
  copyFileSync(wasmBinSrc, resolve(wasmOutDir, 'nsx_frontend.wasm'));
  writeFileSync(
    resolve(wasmOutDir, 'package.json'),
    '{\n  "type": "commonjs"\n}\n',
    'utf8',
  );
} else if (!allowMissingWasm) {
  throw new Error(
    `Missing Emscripten Wasm artifacts (${wasmJsSrc}, ${wasmBinSrc}). Build 'build-wasm' first or pass --allow-missing-wasm.`,
  );
}

for (const legalDoc of ['LICENSE.md', 'NOTICE.md']) {
  const srcPath = resolve(repoRoot, legalDoc);
  if (existsSync(srcPath)) {
    copyFileSync(srcPath, resolve(pkgRoot, legalDoc));
    copyFileSync(srcPath, resolve(distDir, legalDoc));
  }
}
