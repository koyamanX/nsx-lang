// SPDX-License-Identifier: Apache-2.0
import type {
  DebugMapJson,
  DiagramGraphJson,
  DiagramKind,
  SimWaveformJson,
  SourceLocation,
  VerifyWaveformJson,
} from '@nsx/ui';
import { execFile } from 'node:child_process';
import { existsSync, mkdtempSync, readFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { basename, dirname, extname, isAbsolute, join, resolve } from 'node:path';

export interface ExecCommandResult {
  code: number;
  stdout: string;
  stderr: string;
}

export interface NsxRunnerContext {
  nsxPath: string;
  filePath: string;
  topModule?: string;
  env?: NodeJS.ProcessEnv;
}

export interface NsxSimRunOutput {
  code: number;
  stdout: string;
  stderr: string;
  report: Record<string, unknown> | null;
  waveform: SimWaveformJson | null;
  wavePath: string;
}

export interface NsxVerifyReportProperty {
  req_id?: string;
  code?: string;
  description?: string;
  violation_cycle?: number;
  primary_loc?: SourceLocation;
}

export interface NsxVerifyRunOutput {
  code: number;
  stdout: string;
  stderr: string;
  overallStatus: string;
  passed: boolean;
  violatedProperty: NsxVerifyReportProperty | null;
  waveform: VerifyWaveformJson | null;
  wavePath: string | null;
}

export function resolveToolBinary(
  configuredPath: string,
  defaultName: 'nsx' | 'nsxd',
  workspaceFolders: readonly string[],
): string {
  const trimmed = configuredPath.trim();
  if (trimmed && trimmed !== defaultName) {
    if (isAbsolute(trimmed)) return trimmed;
    for (const ws of workspaceFolders) {
      const cand = resolve(ws, trimmed);
      if (existsSync(cand)) return cand;
    }
    return trimmed;
  }

  const envKey = defaultName === 'nsx' ? 'NSX_BIN' : 'NSXD_BIN';
  const envVal = process.env[envKey]?.trim();
  if (envVal && existsSync(envVal)) {
    return envVal;
  }

  const exeSuffix = process.platform === 'win32' ? '.exe' : '';
  for (const ws of workspaceFolders) {
    const localBuild = join(ws, 'build', `${defaultName}${exeSuffix}`);
    if (existsSync(localBuild)) return localBuild;
  }
  return defaultName;
}

export function findNearestManifestDir(startFilePath: string): string | null {
  let current = dirname(resolve(startFilePath));
  while (true) {
    if (existsSync(join(current, 'nsx.toml'))) {
      return current;
    }
    const parent = dirname(current);
    if (parent === current) {
      return null;
    }
    current = parent;
  }
}

export function execNsxCommand(
  nsxBin: string,
  args: readonly string[],
  cwd: string,
  env?: NodeJS.ProcessEnv,
): Promise<ExecCommandResult> {
  return new Promise<ExecCommandResult>((resolvePromise, rejectPromise) => {
    execFile(
      nsxBin,
      [...args],
      {
        cwd,
        env: env ?? process.env,
        maxBuffer: 32 * 1024 * 1024,
      },
      (err, stdout, stderr) => {
        if (err && typeof (err as NodeJS.ErrnoException).code === 'string') {
          rejectPromise(err);
          return;
        }
        const exitCode =
          err && typeof (err as { code?: unknown }).code === 'number'
            ? ((err as { code: number }).code)
            : 0;
        resolvePromise({
          code: exitCode,
          stdout: String(stdout),
          stderr: String(stderr),
        });
      },
    );
  });
}

async function execManifestOrDirectFile(
  ctx: NsxRunnerContext,
  baseArgs: readonly string[],
): Promise<ExecCommandResult> {
  const absFile = resolve(ctx.filePath);
  const manifestDir = findNearestManifestDir(absFile);
  if (manifestDir) {
    const manifestRes = await execNsxCommand(ctx.nsxPath, baseArgs, manifestDir, ctx.env);
    if (manifestRes.code === 0 || !manifestRes.stderr.includes('unknown top module')) {
      return manifestRes;
    }
  }
  return execNsxCommand(
    ctx.nsxPath,
    [...baseArgs, absFile],
    dirname(absFile),
    ctx.env,
  );
}

function tryParseJson<T>(raw: string): T | null {
  const trimmed = raw.trim();
  if (!trimmed) return null;
  try {
    return JSON.parse(trimmed) as T;
  } catch {
    return null;
  }
}

function createTempWavePath(prefix: string): string {
  const dir = mkdtempSync(join(tmpdir(), 'vscode-nsx-'));
  return join(dir, `${prefix}.wave.json`);
}

export async function fetchModuleDiagrams(
  ctx: NsxRunnerContext,
): Promise<Partial<Record<DiagramKind, DiagramGraphJson>>> {
  const kinds: readonly DiagramKind[] = ['block', 'fsm', 'flow'];
  const out: Partial<Record<DiagramKind, DiagramGraphJson>> = {};
  let lastStderr = '';

  for (const kind of kinds) {
    const args = ['diagram', '--kind', kind, '--format', 'json'];
    if (ctx.topModule) {
      args.push('--top', ctx.topModule);
    }
    const res = await execManifestOrDirectFile(ctx, args);
    if (res.code === 0) {
      const parsed = tryParseJson<DiagramGraphJson>(res.stdout);
      if (parsed) {
        out[kind] = parsed;
      }
    } else if (res.stderr) {
      lastStderr = res.stderr.trim();
    }
  }

  if (Object.keys(out).length === 0) {
    throw new Error(lastStderr || 'nsx diagram produced no JSON output');
  }
  return out;
}

export async function runSimulation(
  ctx: NsxRunnerContext,
  maxCycles = 1000,
): Promise<NsxSimRunOutput> {
  const wavePath = createTempWavePath(ctx.topModule ?? 'sim');
  const args = ['sim', '--max-cycles', String(maxCycles), '--wave', wavePath, '--json'];
  if (ctx.topModule) {
    args.push('--top', ctx.topModule);
  }
  const res = await execManifestOrDirectFile(ctx, args);
  const report = tryParseJson<Record<string, unknown>>(res.stdout);
  const waveform = existsSync(wavePath)
    ? tryParseJson<SimWaveformJson>(readFileSync(wavePath, 'utf8'))
    : null;

  return {
    code: res.code,
    stdout: res.stdout,
    stderr: res.stderr,
    report,
    waveform,
    wavePath,
  };
}

export async function runPackageTest(
  ctx: NsxRunnerContext,
  maxCycles = 1000,
): Promise<{ testResult: ExecCommandResult | null; simOutput: NsxSimRunOutput }> {
  const absFile = resolve(ctx.filePath);
  const manifestDir = findNearestManifestDir(absFile);
  let testResult: ExecCommandResult | null = null;

  if (manifestDir) {
    const testArgs = ['test', '--max-cycles', String(maxCycles), '--json'];
    if (ctx.topModule) {
      testArgs.push('--filter', ctx.topModule);
    }
    testResult = await execNsxCommand(ctx.nsxPath, testArgs, manifestDir, ctx.env);
  }
  const simOutput = await runSimulation(ctx, maxCycles);
  return { testResult, simOutput };
}

export async function runVerification(
  ctx: NsxRunnerContext,
  bound = 20,
): Promise<NsxVerifyRunOutput> {
  const wavePath = createTempWavePath(ctx.topModule ?? 'verify');
  const args = ['verify', '--bound', String(bound), '--wave', wavePath, '--json'];
  if (ctx.topModule) {
    args.push('--top', ctx.topModule);
  }
  const res = await execManifestOrDirectFile(ctx, args);
  const rep = tryParseJson<Record<string, unknown>>(res.stdout);
  const waveform = existsSync(wavePath)
    ? tryParseJson<VerifyWaveformJson>(readFileSync(wavePath, 'utf8'))
    : null;

  const overallStatus =
    typeof rep?.['overall_status'] === 'string'
      ? rep['overall_status']
      : res.code === 0
        ? 'SAFE'
        : 'VIOLATED';
  const passed =
    typeof rep?.['passed'] === 'boolean' ? rep['passed'] : overallStatus === 'SAFE';
  const violatedProperty = waveform?.violated_property ?? null;

  return {
    code: res.code,
    stdout: res.stdout,
    stderr: res.stderr,
    overallStatus,
    passed,
    violatedProperty,
    waveform,
    wavePath: waveform ? wavePath : null,
  };
}

export async function runPpaEstimate(ctx: NsxRunnerContext): Promise<ExecCommandResult> {
  const args = ['ppa'];
  if (ctx.topModule) {
    args.push('--top', ctx.topModule);
  }
  return execManifestOrDirectFile(ctx, args);
}

export function loadAdjacentDebugMap(
  filePath: string,
  topModule?: string,
): DebugMapJson | null {
  const absFile = resolve(filePath);
  const dir = dirname(absFile);
  const stem = basename(absFile, extname(absFile));
  const candidates = [join(dir, `${stem}.debug.json`)];

  if (topModule) {
    candidates.push(join(dir, `${topModule}.debug.json`));
    const manifestDir = findNearestManifestDir(absFile);
    if (manifestDir) {
      candidates.push(join(manifestDir, 'target', `${topModule}.debug.json`));
    }
  }

  for (const cand of candidates) {
    if (existsSync(cand)) {
      const parsed = tryParseJson<DebugMapJson>(readFileSync(cand, 'utf8'));
      if (parsed) return parsed;
    }
  }
  return null;
}
