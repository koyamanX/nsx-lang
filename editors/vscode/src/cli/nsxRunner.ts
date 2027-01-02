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
import { existsSync, mkdtempSync, readFileSync, rmSync } from 'node:fs';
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
  wavePath: string | null;
  sourceBaseDir: string;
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
  sourceBaseDir: string;
}

export interface NsxDiagramsRunOutput {
  diagrams: Partial<Record<DiagramKind, DiagramGraphJson>>;
  sourceBaseDir: string;
}

export type PackageTestVerdict = 'passed' | 'no_tests' | 'failed';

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
        if (err) {
          const rawCode = (err as { code?: unknown }).code;
          if (typeof rawCode === 'number' && rawCode !== 0) {
            resolvePromise({
              code: rawCode,
              stdout: String(stdout),
              stderr: String(stderr),
            });
            return;
          }
          rejectPromise(err);
          return;
        }
        resolvePromise({
          code: 0,
          stdout: String(stdout),
          stderr: String(stderr),
        });
      },
    );
  });
}

const MISSING_ANY_TOP_RE = new RegExp("top module '[^'\\r\\n]+' not found");

function isMissingTopDiagnostic(
  res: ExecCommandResult,
  requestedTop?: string,
): boolean {
  const combined = `${res.stderr}\n${res.stdout}`;
  if (combined.includes('unknown top module')) {
    return true;
  }
  if (requestedTop) {
    return combined.includes(`top module '${requestedTop}' not found`);
  }
  return MISSING_ANY_TOP_RE.test(combined);
}

async function execManifestOrDirectFile(
  ctx: NsxRunnerContext,
  baseArgs: readonly string[],
): Promise<{ result: ExecCommandResult; sourceBaseDir: string }> {
  const absFile = resolve(ctx.filePath);
  const manifestDir = findNearestManifestDir(absFile);
  if (manifestDir) {
    const manifestRes = await execNsxCommand(
      ctx.nsxPath,
      baseArgs,
      manifestDir,
      ctx.env,
    );
    if (manifestRes.code === 0 || !isMissingTopDiagnostic(manifestRes, ctx.topModule)) {
      return { result: manifestRes, sourceBaseDir: manifestDir };
    }
  }
  const directDir = dirname(absFile);
  const directRes = await execNsxCommand(
    ctx.nsxPath,
    [...baseArgs, absFile],
    directDir,
    ctx.env,
  );
  return { result: directRes, sourceBaseDir: directDir };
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

async function withTempWaveFile<T>(
  prefix: string,
  fn: (wavePath: string) => Promise<T>,
): Promise<T> {
  const safePrefix = prefix.replace(/[^A-Za-z0-9_.-]/g, '_') || 'wave';
  const dir = mkdtempSync(join(tmpdir(), 'vscode-nsx-'));
  const wavePath = join(dir, `${safePrefix}.wave.json`);
  try {
    return await fn(wavePath);
  } finally {
    rmSync(dir, { recursive: true, force: true });
  }
}

export async function fetchModuleDiagramsWithContext(
  ctx: NsxRunnerContext,
): Promise<NsxDiagramsRunOutput> {
  const kinds: readonly DiagramKind[] = ['block', 'fsm', 'flow'];
  const diagrams: Partial<Record<DiagramKind, DiagramGraphJson>> = {};
  let sourceBaseDir = dirname(resolve(ctx.filePath));
  let lastStderr = '';

  for (const kind of kinds) {
    const args = ['diagram', '--kind', kind, '--format', 'json'];
    if (ctx.topModule) {
      args.push('--top', ctx.topModule);
    }
    const { result, sourceBaseDir: runDir } = await execManifestOrDirectFile(ctx, args);
    if (result.code === 0) {
      const parsed = tryParseJson<DiagramGraphJson>(result.stdout);
      if (parsed) {
        diagrams[kind] = parsed;
        sourceBaseDir = runDir;
      }
    } else if (result.stderr) {
      lastStderr = result.stderr.trim();
    }
  }

  if (Object.keys(diagrams).length === 0) {
    throw new Error(lastStderr || 'nsx diagram produced no JSON output');
  }
  return { diagrams, sourceBaseDir };
}

export async function fetchModuleDiagrams(
  ctx: NsxRunnerContext,
): Promise<Partial<Record<DiagramKind, DiagramGraphJson>>> {
  const { diagrams } = await fetchModuleDiagramsWithContext(ctx);
  return diagrams;
}

export async function runSimulation(
  ctx: NsxRunnerContext,
  maxCycles = 1000,
): Promise<NsxSimRunOutput> {
  return withTempWaveFile(ctx.topModule ?? 'sim', async (wavePath) => {
    const args = ['sim', '--max-cycles', String(maxCycles), '--wave', wavePath, '--json'];
    if (ctx.topModule) {
      args.push('--top', ctx.topModule);
    }
    const { result, sourceBaseDir } = await execManifestOrDirectFile(ctx, args);
    const report = tryParseJson<Record<string, unknown>>(result.stdout);
    const waveform = existsSync(wavePath)
      ? tryParseJson<SimWaveformJson>(readFileSync(wavePath, 'utf8'))
      : null;

    return {
      code: result.code,
      stdout: result.stdout,
      stderr: result.stderr,
      report,
      waveform,
      wavePath: null,
      sourceBaseDir,
    };
  });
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

export function evaluatePackageTestVerdict(
  testResult: ExecCommandResult | null,
  simOutput: NsxSimRunOutput,
): { verdict: PackageTestVerdict; totalTests: number } {
  const simPassed = simOutput.code === 0 && simOutput.report?.['passed'] !== false;
  if (!testResult) {
    return { verdict: simPassed ? 'passed' : 'failed', totalTests: 0 };
  }
  const rep = tryParseJson<Record<string, unknown>>(testResult.stdout);
  const total =
    typeof rep?.['total'] === 'number' && Number.isFinite(rep['total'])
      ? Math.max(0, Math.trunc(rep['total']))
      : 0;
  if (testResult.code !== 0 || !rep || rep['passed'] === false || !simPassed) {
    return { verdict: 'failed', totalTests: total };
  }
  if (total <= 0) {
    return { verdict: 'no_tests', totalTests: 0 };
  }
  return { verdict: 'passed', totalTests: total };
}

export async function runVerification(
  ctx: NsxRunnerContext,
  bound = 20,
): Promise<NsxVerifyRunOutput> {
  return withTempWaveFile(ctx.topModule ?? 'verify', async (wavePath) => {
    const args = ['verify', '--bound', String(bound), '--wave', wavePath, '--json'];
    if (ctx.topModule) {
      args.push('--top', ctx.topModule);
    }
    const { result, sourceBaseDir } = await execManifestOrDirectFile(ctx, args);
    const rep = tryParseJson<Record<string, unknown>>(result.stdout);
    const waveform = existsSync(wavePath)
      ? tryParseJson<VerifyWaveformJson>(readFileSync(wavePath, 'utf8'))
      : null;

    const overallStatus =
      typeof rep?.['overall_status'] === 'string'
        ? rep['overall_status']
        : result.code === 0
          ? 'SAFE'
          : 'ERROR';
    const passed =
      typeof rep?.['passed'] === 'boolean'
        ? rep['passed'] && result.code === 0
        : result.code === 0 && overallStatus === 'SAFE';
    const violatedProperty = waveform?.violated_property ?? null;

    return {
      code: result.code,
      stdout: result.stdout,
      stderr: result.stderr,
      overallStatus,
      passed,
      violatedProperty,
      waveform,
      wavePath: null,
      sourceBaseDir,
    };
  });
}

export async function runPpaEstimate(ctx: NsxRunnerContext): Promise<ExecCommandResult> {
  const args = ['ppa'];
  if (ctx.topModule) {
    args.push('--top', ctx.topModule);
  }
  const { result } = await execManifestOrDirectFile(ctx, args);
  return result;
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
