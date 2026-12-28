// SPDX-License-Identifier: Apache-2.0
import assert from 'node:assert/strict';
import {
  chmodSync,
  existsSync,
  mkdtempSync,
  readdirSync,
  readFileSync,
  rmSync,
  writeFileSync,
} from 'node:fs';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';
import { PassThrough, Writable } from 'node:stream';
import test, { type TestContext } from 'node:test';
import { pathToFileURL } from 'node:url';
import {
  evaluatePackageTestVerdict,
  execNsxCommand,
  fetchModuleDiagrams,
  fetchModuleDiagramsWithContext,
  runSimulation,
  runVerification,
  type NsxSimRunOutput,
} from '../src/cli/nsxRunner.js';
import { JsonRpcTransport } from '../src/lsp/jsonRpcTransport.js';
import { NsxdStdioClient } from '../src/lsp/nsxdClient.js';
import type { LspPublishDiagnosticsParams } from '../src/lsp/types.js';
import { CrossProbeCoordinator } from '../src/panels/crossProbeCoordinator.js';

const extRoot = resolve(__dirname, '..', '..');
const repoRoot = resolve(extRoot, '..', '..');

function resolveLiveBinaryOrSkip(
  t: TestContext,
  envKey: string,
  binaryName: string,
): string | null {
  const requireLive = process.env['NSX_REQUIRE_LIVE_BINARIES'] === '1';
  const exeSuffix = process.platform === 'win32' ? '.exe' : '';
  const fromEnv = process.env[envKey]?.trim();
  if (fromEnv) {
    assert.ok(existsSync(fromEnv), `${envKey} points to missing binary: ${fromEnv}`);
    return fromEnv;
  }
  const localBuild = join(repoRoot, 'build', `${binaryName}${exeSuffix}`);
  if (existsSync(localBuild)) {
    return localBuild;
  }
  if (requireLive) {
    assert.fail(`Required live binary '${binaryName}' not found (set ${envKey})`);
  }
  t.skip(`${binaryName} binary not available`);
  return null;
}

function countVscodeNsxTempDirs(): number {
  return readdirSync(tmpdir()).filter((name) => name.startsWith('vscode-nsx-')).length;
}

test('JsonRpcTransport reassembles split UTF-8 frames and rejects pending requests on stream errors', async () => {
  const serverToClient = new PassThrough();
  const clientToServer = new PassThrough();
  const notifications: Array<{ method: string; params: unknown }> = [];

  const transport = new JsonRpcTransport(
    serverToClient,
    clientToServer,
    (method, params) => notifications.push({ method, params }),
  );

  const notifJson = JSON.stringify({
    jsonrpc: '2.0',
    method: 'window/logMessage',
    params: { message: '回路図テスト ✓' },
  });
  const notifBody = Buffer.from(notifJson, 'utf8');
  const fullFrame = Buffer.concat([
    Buffer.from(`Content-Length: ${notifBody.length}\r\n\r\n`, 'ascii'),
    notifBody,
  ]);

  for (let i = 0; i < fullFrame.length; i += 7) {
    serverToClient.write(fullFrame.subarray(i, i + 7));
  }

  assert.equal(notifications.length, 1);
  assert.deepEqual(notifications[0]?.params, { message: '回路図テスト ✓' });
  transport.close();

  // Failing Writable output stream rejects pending request without uncaught error
  const inStream = new PassThrough();
  const failingOut = new Writable({
    write(_chunk, _enc, cb) {
      cb(new Error('simulated broken pipe'));
    },
  });
  const failingTransport = new JsonRpcTransport(inStream, failingOut, () => {});
  await assert.rejects(
    () => failingTransport.sendRequest('textDocument/hover', {}),
    /simulated broken pipe/,
  );

  // Failing Readable input stream rejects pending request directly
  const errIn = new PassThrough();
  const okOut = new PassThrough();
  const inErrTransport = new JsonRpcTransport(errIn, okOut, () => {});
  const pendingReq = inErrTransport.sendRequest('initialize', {});
  errIn.emit('error', new Error('simulated input read failure'));
  await assert.rejects(() => pendingReq, /simulated input read failure/);
});

test('NsxdStdioClient gracefully reports missing executable without throwing', async () => {
  let missingPath = '';
  const client = new NsxdStdioClient({
    executablePath: '/nonexistent/path/to/nsxd-missing-binary',
    workspaceFolders: [],
    onServerMissing: (binPath) => {
      missingPath = binPath;
    },
  });

  const started = await client.start();
  assert.equal(started, false);
  assert.equal(client.isRunning(), false);
  assert.equal(missingPath, '/nonexistent/path/to/nsxd-missing-binary');
});

function createMockLspExecutable(
  dir: string,
  name: string,
  mode: 'ignore-shutdown' | 'normal',
  pidLogPath?: string,
): string {
  const jsPath = join(dir, `${name}.cjs`);
  const pidLine = pidLogPath
    ? `require('node:fs').appendFileSync(${JSON.stringify(pidLogPath)}, process.pid + '\\n');`
    : '';
  writeFileSync(
    jsPath,
    [
      'const fs = require("node:fs");',
      pidLine,
      'let buf = Buffer.alloc(0);',
      'function send(obj) {',
      '  const b = Buffer.from(JSON.stringify(obj), "utf8");',
      '  process.stdout.write(`Content-Length: ${b.length}\\r\\n\\r\\n`);',
      '  process.stdout.write(b);',
      '}',
      'process.stdin.on("data", (chunk) => {',
      '  buf = Buffer.concat([buf, chunk]);',
      '  while (true) {',
      '    const sep = buf.indexOf("\\r\\n\\r\\n");',
      '    if (sep < 0) break;',
      '    const m = /Content-Length:\\s*(\\d+)/i.exec(buf.subarray(0, sep).toString("ascii"));',
      '    const len = m ? Number(m[1]) : 0;',
      '    if (buf.length < sep + 4 + len) break;',
      '    const msg = JSON.parse(buf.subarray(sep + 4, sep + 4 + len).toString("utf8"));',
      '    buf = buf.subarray(sep + 4 + len);',
      '    if (msg.method === "initialize") {',
      '      send({ jsonrpc: "2.0", id: msg.id, result: { capabilities: {}, serverInfo: { name: "mock-nsxd" } } });',
      `    } else if (msg.method === "shutdown" && ${JSON.stringify(mode)} === "normal") {`,
      '      send({ jsonrpc: "2.0", id: msg.id, result: null });',
      `    } else if (msg.method === "exit" && ${JSON.stringify(mode)} === "normal") {`,
      '      process.exit(0);',
      '    }',
      '  }',
      '});',
      'setInterval(() => {}, 10000);',
    ].join('\n'),
    'utf8',
  );

  if (process.platform === 'win32') {
    const cmdPath = join(dir, `${name}.cmd`);
    writeFileSync(cmdPath, `@echo off\r\n"${process.execPath}" "${jsPath}" %*\r\n`, 'utf8');
    return cmdPath;
  }
  const shPath = join(dir, name);
  writeFileSync(shPath, `#!/bin/sh\nexec "${process.execPath}" "${jsPath}" "$@"\n`, 'utf8');
  chmodSync(shPath, 0o755);
  return shPath;
}

test('NsxdStdioClient bounds unresponsive shutdown, clears state on unexpected exit, and serializes concurrent restarts', async () => {
  const workDir = mkdtempSync(join(tmpdir(), 'vscode-nsxd-lifecycle-'));
  try {
    // 1. Bounded shutdown when server ignores shutdown request
    const hungExe = createMockLspExecutable(workDir, 'hung-nsxd', 'ignore-shutdown');
    const hungClient = new NsxdStdioClient({
      executablePath: hungExe,
      workspaceFolders: [workDir],
      shutdownTimeoutMs: 250,
    });
    assert.equal(await hungClient.start(), true);
    const t0 = Date.now();
    await hungClient.stop();
    const elapsed = Date.now() - t0;
    assert.ok(elapsed < 1200, `Expected bounded stop(), took ${elapsed} ms`);
    assert.equal(hungClient.isRunning(), false);

    // 2. Unexpected child exit clears state; subsequent start() spawns replacement; concurrent restarts leave 1 child
    const pidLog = join(workDir, 'pids.txt');
    const normalExe = createMockLspExecutable(workDir, 'normal-nsxd', 'normal', pidLog);
    const client = new NsxdStdioClient({
      executablePath: normalExe,
      workspaceFolders: [workDir],
    });
    assert.equal(await client.start(), true);
    const firstPid = Number(readFileSync(pidLog, 'utf8').trim().split(/\s+/)[0]);
    process.kill(firstPid, 'SIGTERM');
    await new Promise((r) => setTimeout(r, 80));
    assert.equal(client.isRunning(), false);
    assert.equal(client.getInitializeResult(), null);

    // Concurrent restarts serialize without leaking extra children
    const [r1, r2] = await Promise.all([client.restart(), client.restart()]);
    assert.equal(r1, true);
    assert.equal(r2, true);
    assert.equal(client.isRunning(), true);
    await client.stop();
    assert.equal(client.isRunning(), false);

    const allPids = readFileSync(pidLog, 'utf8')
      .trim()
      .split(/\s+/)
      .map((s) => Number(s))
      .filter(Boolean);
    for (const pid of allPids) {
      let alive = false;
      try {
        process.kill(pid, 0);
        alive = true;
      } catch {
        alive = false;
      }
      assert.equal(alive, false, `Leaked child process PID ${pid}`);
    }
  } finally {
    rmSync(workDir, { recursive: true, force: true });
  }
});

test('nsxRunner handles signal termination, missing-top manifest fallback, temp wave cleanup, and package test verdicts', async () => {
  const workDir = mkdtempSync(join(tmpdir(), 'vscode-nsx-runner-unit-'));
  const beforeTmpCount = countVscodeNsxTempDirs();
  try {
    // 1. Signal termination must reject (never report code 0 or SAFE)
    if (process.platform !== 'win32') {
      const sigBin = join(workDir, 'sig-nsx');
      writeFileSync(
        sigBin,
        `#!/bin/sh\nexec "${process.execPath}" -e "process.kill(process.pid, 'SIGTERM')"\n`,
        'utf8',
      );
      chmodSync(sigBin, 0o755);
      await assert.rejects(() => execNsxCommand(sigBin, ['verify'], workDir));
      await assert.rejects(() =>
        runVerification({ nsxPath: sigBin, filePath: join(workDir, 'a.nsx') }, 5),
      );
    }

    // 2. Manifest fallback on "top module 'Extra' not found" + temp directory cleanup
    const stubJs = join(workDir, 'stub-nsx.cjs');
    writeFileSync(
      stubJs,
      [
        'const fs = require("node:fs");',
        'const args = process.argv.slice(2);',
        'const hasDirectFile = args.some((a) => a.endsWith(".nsx"));',
        'if (args[0] === "diagram") {',
        '  if (!hasDirectFile) {',
        '    process.stderr.write("error[E4021]: top module \'Extra\' not found\\n");',
        '    process.exit(1);',
        '  }',
        '  process.stdout.write(JSON.stringify({ schema_version: "1.0", kind: "block", module: "Extra", children: [], edges: [] }));',
        '  process.exit(0);',
        '}',
        'if (args[0] === "sim") {',
        '  const wIdx = args.indexOf("--wave");',
        '  if (wIdx >= 0) fs.writeFileSync(args[wIdx + 1], JSON.stringify({ schema_version: "1.0", module: "Extra", num_samples: 1, signals: [] }));',
        '  process.stdout.write(JSON.stringify({ schema_version: "1.0", passed: true }));',
        '  process.exit(0);',
        '}',
        'process.exit(1);',
      ].join('\n'),
      'utf8',
    );
    const stubBin =
      process.platform === 'win32'
        ? (() => {
            const p = join(workDir, 'stub-nsx.cmd');
            writeFileSync(p, `@echo off\r\n"${process.execPath}" "${stubJs}" %*\r\n`, 'utf8');
            return p;
          })()
        : (() => {
            const p = join(workDir, 'stub-nsx');
            writeFileSync(p, `#!/bin/sh\nexec "${process.execPath}" "${stubJs}" "$@"\n`, 'utf8');
            chmodSync(p, 0o755);
            return p;
          })();

    writeFileSync(join(workDir, 'nsx.toml'), '[package]\nname = "p"\n[build]\nsources = ["main.nsx"]\n', 'utf8');
    const extraFile = join(workDir, 'sub', 'extra.nsx');
    rmSync(join(workDir, 'sub'), { recursive: true, force: true });
    writeFileSync(join(workDir, 'main.nsx'), 'declare Main {}\n', 'utf8');
    const subDir = mkdtempSync(join(workDir, 'sub-'));
    const extraPath = join(subDir, 'extra.nsx');
    writeFileSync(extraPath, 'declare Extra {}\n', 'utf8');
    void extraFile;

    const diagOut = await fetchModuleDiagramsWithContext({
      nsxPath: stubBin,
      filePath: extraPath,
      topModule: 'Extra',
    });
    assert.equal(diagOut.diagrams.block?.module, 'Extra');
    assert.equal(diagOut.sourceBaseDir, subDir);

    const simRes = await runSimulation({ nsxPath: stubBin, filePath: extraPath, topModule: 'Extra' }, 10);
    assert.equal(simRes.code, 0);
    assert.equal(simRes.wavePath, null);
    assert.equal(countVscodeNsxTempDirs(), beforeTmpCount);

    // 3. Package test verdict checks
    const okSim: NsxSimRunOutput = {
      code: 0,
      stdout: '{"passed":true}',
      stderr: '',
      report: { passed: true },
      waveform: null,
      wavePath: null,
      sourceBaseDir: workDir,
    };
    const failSim: NsxSimRunOutput = { ...okSim, code: 1, report: { passed: false } };
    assert.equal(
      evaluatePackageTestVerdict({ code: 0, stdout: '{"passed":true,"total":0}', stderr: '' }, okSim).verdict,
      'no_tests',
    );
    assert.equal(
      evaluatePackageTestVerdict({ code: 0, stdout: '{"passed":true,"total":2}', stderr: '' }, failSim).verdict,
      'failed',
    );
    assert.equal(
      evaluatePackageTestVerdict({ code: 0, stdout: '{"passed":true,"total":2}', stderr: '' }, okSim).verdict,
      'passed',
    );
  } finally {
    rmSync(workDir, { recursive: true, force: true });
  }
});

test('Live nsxd stdio LSP lifecycle: diagnostics, hover, definition, completion, QuickFix, formatting, and restart', async (t) => {
  const nsxdBin = resolveLiveBinaryOrSkip(t, 'NSXD_BIN', 'nsxd');
  if (!nsxdBin) return;

  const workDir = mkdtempSync(join(tmpdir(), 'vscode-nsxd-e2e-'));
  let client: NsxdStdioClient | null = null;
  try {
    const filePath = join(workDir, 'alu.nsx');
    const badText = [
      'declare Alu {',
      '    input a[8], b[8];',
      '    output sum[8];',
      '}',
      'module Alu {',
      '    wire bad__wire[8];',
      '    bad__wire = a + b;',
      '    sum=a+b;',
      '}',
      '',
    ].join('\n');
    writeFileSync(filePath, badText, 'utf8');
    const fileUri = pathToFileURL(filePath).toString();

    const diagHistory: LspPublishDiagnosticsParams[] = [];
    client = new NsxdStdioClient({
      executablePath: nsxdBin,
      workspaceFolders: [workDir],
      onDiagnostics: (params) => {
        if (params.uri === fileUri) diagHistory.push(params);
      },
    });

    assert.equal(await client.start(), true);
    assert.equal(client.getInitializeResult()?.serverInfo?.name, 'nsxd');

    client.didOpen(fileUri, 'nsx', 1, badText);
    const symbols = await client.documentSymbols(fileUri);
    assert.ok(symbols.length > 0);
    const latestDiag = diagHistory.at(-1);
    assert.ok(latestDiag && latestDiag.diagnostics.length > 0);

    const firstDiag = latestDiag.diagnostics[0]!;
    const actions = await client.codeActions(fileUri, firstDiag.range, [firstDiag]);
    assert.ok(actions.length > 0);

    const cleanText = [
      'declare Alu {',
      '    input a[8], b[8];',
      '    output sum[8];',
      '}',
      'module Alu {',
      '    sum=a+b;',
      '}',
      '',
    ].join('\n');
    client.didChange(fileUri, 2, [{ text: cleanText }]);

    const hover = await client.hover(fileUri, { line: 5, character: 8 });
    assert.ok(hover);
    const hoverStr =
      typeof hover.contents === 'string' ? hover.contents : hover.contents.value;
    assert.ok(hoverStr.includes('8') && hoverStr.includes('NSX-'));

    const def = await client.definition(fileUri, { line: 5, character: 8 });
    assert.ok(def);

    const completions = await client.completion(fileUri, { line: 5, character: 9 });
    assert.ok(completions.length > 0);

    const fmtEdits = await client.formatting(fileUri, 4, true);
    assert.ok(fmtEdits.length > 0);

    assert.equal(await client.restart(), true);
    await client.stop();
    assert.equal(client.isRunning(), false);
  } finally {
    await client?.stop();
    rmSync(workDir, { recursive: true, force: true });
  }
});

test('Live nsx CLI runner: diagram (block/fsm/flow), sim waveform, verify counterexample, and CrossProbeCoordinator', async (t) => {
  const nsxBin = resolveLiveBinaryOrSkip(t, 'NSX_BIN', 'nsx');
  if (!nsxBin) return;

  const workDir = mkdtempSync(join(tmpdir(), 'vscode-nsx-cli-e2e-'));
  try {
    const designFile = join(workDir, 'design.nsx');
    writeFileSync(
      designFile,
      [
        'declare SafeFsm { input go; output active; }',
        'module SafeFsm {',
        '    state_name IDLE, BUSY;',
        '    first_state IDLE;',
        "    state IDLE { active = 1'b0; if (go) goto BUSY; }",
        "    state BUSY { active = 1'b1; goto IDLE; }",
        '}',
        'declare SafeFsmTb simulation { output ok; }',
        'module SafeFsmTb {',
        '    SafeFsm dut;',
        "    reg cyc[3] = 3'd0;",
        "    dut.go = 1'b1;",
        "    cyc := cyc + 3'd1;",
        "    ok = 1'b1;",
        "    if (cyc == 3'd3) _finish();",
        '}',
        'declare BadConflict { input c1, c2; output y[4]; }',
        'module BadConflict {',
        "    if (c1) y = 4'd1;",
        "    if (c2) y = 4'd2;",
        '}',
        '',
      ].join('\n'),
      'utf8',
    );

    const diagrams = await fetchModuleDiagrams({
      nsxPath: nsxBin,
      filePath: designFile,
      topModule: 'SafeFsm',
    });
    assert.equal(diagrams.block?.module, 'SafeFsm');
    assert.equal(diagrams.fsm?.module, 'SafeFsm');

    const safeVerify = await runVerification(
      { nsxPath: nsxBin, filePath: designFile, topModule: 'SafeFsm' },
      5,
    );
    assert.equal(safeVerify.passed, true);
    assert.equal(safeVerify.overallStatus, 'SAFE');

    const simOut = await runSimulation(
      { nsxPath: nsxBin, filePath: designFile, topModule: 'SafeFsmTb' },
      20,
    );
    assert.equal(simOut.code, 0);
    assert.ok(simOut.waveform && simOut.waveform.signals.length > 0);

    const badVerify = await runVerification(
      { nsxPath: nsxBin, filePath: designFile, topModule: 'BadConflict' },
      3,
    );
    assert.equal(badVerify.passed, false);
    assert.equal(badVerify.overallStatus, 'VIOLATED');
    assert.ok(badVerify.waveform);

    const coordinator = new CrossProbeCoordinator({ revealLocation() {} });
    coordinator.loadDiagrams('SafeFsm', diagrams, null);
    const snap = coordinator.loadWaveform('SafeFsmTb', simOut.waveform!, null, {
      associatedModules: ['SafeFsm'],
    });
    assert.equal(snap.activeDiagramKind, 'block');
  } finally {
    rmSync(workDir, { recursive: true, force: true });
  }
});
