// SPDX-License-Identifier: Apache-2.0
import assert from 'node:assert/strict';
import { existsSync, mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';
import { PassThrough } from 'node:stream';
import test from 'node:test';
import { pathToFileURL } from 'node:url';
import {
  fetchModuleDiagrams,
  runSimulation,
  runVerification,
} from '../src/cli/nsxRunner.js';
import { JsonRpcTransport } from '../src/lsp/jsonRpcTransport.js';
import { NsxdStdioClient } from '../src/lsp/nsxdClient.js';
import type { LspPublishDiagnosticsParams } from '../src/lsp/types.js';
import { CrossProbeCoordinator } from '../src/panels/crossProbeCoordinator.js';

const extRoot = resolve(__dirname, '..', '..');
const repoRoot = resolve(extRoot, '..', '..');

function findLiveBinary(envKey: string, binaryName: string): string | null {
  const fromEnv = process.env[envKey]?.trim();
  if (fromEnv && existsSync(fromEnv)) return fromEnv;
  const localBuild = join(repoRoot, 'build', binaryName);
  if (existsSync(localBuild)) return localBuild;
  const sharedReadonlyBuild = `/home/koyaman/devel/nsx-lang/build/${binaryName}`;
  if (existsSync(sharedReadonlyBuild)) return sharedReadonlyBuild;
  return null;
}

test('JsonRpcTransport reassembles split frames with multi-byte UTF-8 payloads', async () => {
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

  // Feed in 7-byte slices across header and UTF-8 multi-byte boundaries
  for (let i = 0; i < fullFrame.length; i += 7) {
    serverToClient.write(fullFrame.subarray(i, i + 7));
  }

  assert.equal(notifications.length, 1);
  assert.deepEqual(notifications[0]?.params, { message: '回路図テスト ✓' });
  transport.close();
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

test('Live nsxd stdio LSP lifecycle: diagnostics, hover, definition, completion, QuickFix, formatting, and restart', async (t) => {
  const nsxdBin = findLiveBinary('NSXD_BIN', 'nsxd');
  if (!nsxdBin) {
    t.skip('nsxd binary not available');
    return;
  }

  const workDir = mkdtempSync(join(tmpdir(), 'vscode-nsxd-e2e-'));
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
    const client = new NsxdStdioClient({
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

    // QuickFix for E1003 ('bad__wire' -> 'bad_wire')
    const firstDiag = latestDiag.diagnostics[0]!;
    const actions = await client.codeActions(fileUri, firstDiag.range, [firstDiag]);
    assert.ok(actions.length > 0);

    // Fix document via didChange and check hover, definition, completion, formatting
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
    const hoverStr = typeof hover.contents === 'string' ? hover.contents : hover.contents.value;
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
    rmSync(workDir, { recursive: true, force: true });
  }
});

test('Live nsx CLI runner: diagram (block/fsm/flow), sim waveform, verify counterexample, and CrossProbeCoordinator', async (t) => {
  const nsxBin = findLiveBinary('NSX_BIN', 'nsx');
  if (!nsxBin) {
    t.skip('nsx binary not available');
    return;
  }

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
        '    state IDLE { active = 1\'b0; if (go) goto BUSY; }',
        '    state BUSY { active = 1\'b1; goto IDLE; }',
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
    const snap = coordinator.loadWaveform('SafeFsmTb', simOut.waveform!, null);
    assert.equal(snap.activeDiagramKind, 'block');
  } finally {
    rmSync(workDir, { recursive: true, force: true });
  }
});
