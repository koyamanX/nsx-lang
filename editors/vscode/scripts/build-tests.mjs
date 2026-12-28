// SPDX-License-Identifier: Apache-2.0
import * as esbuild from 'esbuild';
import { mkdirSync, readdirSync, rmSync } from 'node:fs';
import { dirname, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

const extRoot = resolve(dirname(fileURLToPath(import.meta.url)), '..');
const testSrcDir = resolve(extRoot, 'test');
const distTestDir = resolve(extRoot, 'dist-test');
const outTestDir = resolve(distTestDir, 'test');

rmSync(distTestDir, { recursive: true, force: true });
mkdirSync(outTestDir, { recursive: true });

const entryPoints = readdirSync(testSrcDir)
  .filter((name) => name.endsWith('.test.ts'))
  .sort()
  .map((name) => resolve(testSrcDir, name));

await esbuild.build({
  entryPoints,
  outdir: outTestDir,
  bundle: true,
  platform: 'node',
  format: 'cjs',
  target: 'node22.0',
  sourcemap: false,
});
