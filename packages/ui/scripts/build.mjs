// SPDX-License-Identifier: Apache-2.0
import { execFileSync } from 'node:child_process';
import { copyFileSync, mkdirSync, rmSync } from 'node:fs';
import { dirname, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

const pkgRoot = resolve(dirname(fileURLToPath(import.meta.url)), '..');
const repoRoot = resolve(pkgRoot, '..', '..');
const distDir = resolve(pkgRoot, 'dist');
const tscBin = resolve(pkgRoot, 'node_modules', 'typescript', 'bin', 'tsc');

rmSync(distDir, { recursive: true, force: true });
execFileSync(process.execPath, [tscBin, '-p', resolve(pkgRoot, 'tsconfig.json')], {
  cwd: pkgRoot,
  stdio: 'inherit',
});

const cssSrc = resolve(pkgRoot, 'src', 'styles', 'nsx-ui.css');
const cssDst = resolve(distDir, 'styles', 'nsx-ui.css');
mkdirSync(dirname(cssDst), { recursive: true });
copyFileSync(cssSrc, cssDst);

for (const legalDoc of ['LICENSE.md', 'NOTICE.md']) {
  copyFileSync(resolve(repoRoot, legalDoc), resolve(pkgRoot, legalDoc));
}
