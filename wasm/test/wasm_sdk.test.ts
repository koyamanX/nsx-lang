// SPDX-License-Identifier: Apache-2.0
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { dirname, resolve } from 'node:path';
import { describe, it } from 'node:test';
import { fileURLToPath } from 'node:url';

import {
  NsxCancelledError,
  NsxWasmEngine,
  NsxWasmWorkerClient,
  type NsxVirtualFile,
} from '../src/index.js';

const hereDir = dirname(fileURLToPath(import.meta.url));
// dist-test/test -> pkgRoot is ../.. -> repoRoot is ../../..
const pkgRoot = resolve(hereDir, '..', '..');
const repoRoot = resolve(pkgRoot, '..');
const expectedVersion = readFileSync(resolve(repoRoot, 'VERSION'), 'utf8')
  .split(/\r?\n/)[0]!
  .trim();

describe('@nsx/wasm NsxWasmEngine direct API', () => {
  it('loads version and supports error-recovery analyze with Fix-it, symbols, hover, and go-to-definition', async () => {
    const engine = await NsxWasmEngine.create();
    assert.equal(engine.version(), expectedVersion);

    const brokenWorkspace: NsxVirtualFile[] = [
      {
        path: 'include/widths.nsxh',
        content: '#define DATA_W 16\n',
      },
      {
        path: 'src/broken_top.nsx',
        content: [
          '#include "include/widths.nsxh"',
          'declare BrokenCounter {',
          '  input en;',
          '  input step[DATA_W];',
          '  output count_out[DATA_W];',
          '}',
          'module BrokenCounter {',
          "  reg counter[DATA_W] = 16'd0;",
          '  state_name IDLE, ACTIVE;',
          '  first_state IDLE;',
          '  count_out = counter;',
          '  state IDLE {',
          '    if (en) {',
          '      counter := counter + step', // Missing semicolon on statement!
          '      goto ACTIVE;',
          '    }',
          '  }',
          '  state ACTIVE {',
          '    goto IDLE;',
          '  }',
          '}',
          '',
        ].join('\n'),
      },
    ];

    const res = engine.analyze(brokenWorkspace, {
      query: { file: 'src/broken_top.nsx', line: 11, column: 16 },
      queries: [
        { file: 'src/broken_top.nsx', line: 14, column: 28 },
        { file: 'src/broken_top.nsx', line: 15, column: 13 },
      ],
    });

    assert.equal(res.ok, false);
    assert.ok(res.diagnostics.length >= 1);
    const semiDiag = res.diagnostics.find((d) => d.code === 'E2001');
    assert.ok(semiDiag, 'Expected E2001 parse diagnostic');
    assert.equal(semiDiag.spec_id, 'NSX-1.1-013');
    assert.ok(semiDiag.fixits.length >= 1, 'Expected missing-semicolon Fix-it');
    assert.equal(semiDiag.fixits[0]?.replacement, ';');
    assert.ok(semiDiag.fixits[0]?.range !== undefined);

    // Despite the syntax error on line 8, SemanticIndex recovers the full module!
    const counterSym = res.symbols.find(
      (s) => s.name === 'counter' && s.kind === 'reg',
    );
    assert.ok(counterSym, 'Expected surviving reg symbol counter in SemanticIndex');
    assert.equal(counterSym.bit_width, 16);

    const modInfo = res.modules.find((m) => m.name === 'BrokenCounter');
    assert.ok(modInfo);
    assert.ok(modInfo.ports.includes('step'));
    assert.ok(modInfo.states.includes('IDLE'));
    assert.ok(modInfo.states.includes('ACTIVE'));

    // Primary hover & go-to-definition on `counter` reference at line 11
    assert.ok(res.hover !== null);
    assert.equal(res.hover.symbol_name, 'counter');
    assert.equal(res.hover.bit_width, 16);
    assert.ok(res.hover.contents.includes('reg counter[16]'));
    assert.ok(res.definition !== null);
    assert.equal(res.definition.file, 'src/broken_top.nsx');
    assert.equal(res.definition.line, 8);
    assert.equal(res.definition.symbol_name, 'counter');

    // Batch queries (`query` + `queries`)
    assert.equal(res.queryResults.length, 3);
    assert.equal(res.queryResults[1]?.hover?.symbol_name, 'step');
    assert.equal(res.queryResults[2]?.hover?.symbol_name, 'ACTIVE');
  });

  it('formats NSX code idempotently and runs lint with rule & file filtering', async () => {
    const engine = await NsxWasmEngine.create();
    const unformatted =
      '// preserve comment\ndeclare Fmt{input a[8],b[8];output y[8];}\nmodule Fmt{y=a+b;}\n';
    const formatted = engine.format(unformatted);
    assert.ok(formatted.includes('// preserve comment'));
    assert.ok(formatted.includes('y = a + b;'));
    assert.equal(engine.format(formatted), formatted);

    const lintWorkspace: NsxVirtualFile[] = [
      {
        path: 'helper.nsx',
        content:
          'declare Helper { input a[4]; output y[4]; }\nmodule Helper { wire unused_helper; y = a; }\n',
      },
      {
        path: 'main.nsx',
        content: [
          'declare MainLint {',
          '  input x[8], go;',
          '  output y[4], undriven_out;',
          '}',
          'module MainLint {',
          '  Helper h;',
          '  wire unused_main;',
          '  state_name IDLE, DONE, ORPHAN;',
          '  h.a = x[3:0];',
          '  y = x + { 4\'d0, h.y };',
          '  state IDLE { if (go) goto DONE; }',
          '  state DONE {}',
          '  state ORPHAN { goto IDLE; }',
          '}',
          '',
        ].join('\n'),
      },
    ];

    const fullLint = engine.lint(lintWorkspace, { top: 'MainLint' });
    assert.equal(fullLint.ok, true, fullLint.errorMessage);
    const fullCodes = new Set(fullLint.diagnostics.map((d) => d.code));
    assert.ok(fullCodes.has('W5001'));
    assert.ok(fullCodes.has('W5002'));
    assert.ok(fullCodes.has('W5003'));
    assert.ok(fullCodes.has('W5004'));

    const filteredRules = engine.lint(lintWorkspace, {
      top: 'MainLint',
      rules: ['W5001'],
      allowedFiles: ['main.nsx'],
    });
    assert.equal(filteredRules.ok, true);
    assert.ok(filteredRules.diagnostics.length >= 1);
    assert.ok(
      filteredRules.diagnostics.every(
        (d) => d.code === 'W5001' && d.file === 'main.nsx',
      ),
    );

    const disabledW5001 = engine.lint(lintWorkspace, {
      top: 'MainLint',
      disabledRules: ['W5001'],
    });
    assert.equal(disabledW5001.ok, true);
    assert.ok(disabledW5001.diagnostics.every((d) => d.code !== 'W5001'));
  });

  it('runs Bitwuzla verify to catch write conflicts with @nsx/ui counterexample wave JSON and proves fixed design', async () => {
    const engine = await NsxWasmEngine.create();

    const buggyArbiter = [
      'declare Arbiter {',
      '  input req_a, req_b;',
      '  input data_a[8], data_b[8];',
      '  output grant_data[8];',
      '}',
      'module Arbiter {',
      "  reg hold[8] = 8'h00;",
      '  if (req_a) hold := data_a;',
      '  if (req_b) hold := data_b;',
      '  grant_data = hold;',
      '}',
      '',
    ].join('\n');

    const badVerify = engine.verify(
      { filename: 'arbiter.nsx', source: buggyArbiter },
      { bound: 5, prove: false },
    );
    assert.equal(badVerify.ok, true);
    assert.equal(badVerify.passed, false);
    assert.equal(badVerify.overallStatus, 'VIOLATED');
    assert.equal(badVerify.violationCycle, 0);
    assert.ok(badVerify.waveform !== null);
    assert.equal(badVerify.waveform.schema_version, '1.0');
    assert.equal(badVerify.waveform.module, 'Arbiter');
    assert.equal(badVerify.waveform.violation_cycle, 0);
    assert.equal(badVerify.waveform.violated_property?.req_id, 'NSX-3.2-018');
    assert.ok((badVerify.waveform.signals?.length ?? 0) > 0);
    assert.ok(badVerify.vcd.includes('$dumpvars'));

    // Fix conflict using mutually exclusive priority `else if` and prove by k-induction!
    const fixedArbiter = buggyArbiter.replace(
      '  if (req_b) hold := data_b;',
      '  else if (req_b) hold := data_b;',
    );
    const provedVerify = engine.verify(
      { filename: 'arbiter.nsx', source: fixedArbiter },
      { bound: 5, prove: true },
    );
    assert.equal(provedVerify.ok, true);
    assert.equal(provedVerify.passed, true);
    assert.equal(provedVerify.overallStatus, 'PROVED');
    assert.equal(provedVerify.violationCycle, null);
    assert.equal(provedVerify.waveform, null);
  });

  it('runs 4-state (0/1/X/Z) simulation with _display capture and @nsx/ui waveform JSON', async () => {
    const engine = await NsxWasmEngine.create();

    const stimulus = [
      "drive load=0 din=4'b10x1",
      'drive m_clock=0',
      'drive m_clock=1',
      'drive load=1',
      'drive m_clock=0',
      'drive m_clock=1',
      "drive load=1 din=4'b1z01",
      'drive m_clock=0',
      'drive m_clock=1',
    ].join('\n');

    const scriptedSim = engine.simulate(
      {
        filename: 'four_state_stim.nsx',
        source: [
          'declare FourStateStim {',
          '  input load;',
          '  input din[4];',
          '  output dout[4];',
          '}',
          'module FourStateStim {',
          '  reg uninit_r[4];',
          '  if (load) uninit_r := din;',
          '  dout = uninit_r;',
          '  _monitor("mon dout=%b", dout);',
          '}',
          '',
        ].join('\n'),
      },
      { maxCycles: 10, stimulus },
    );
    assert.equal(scriptedSim.ok, true, scriptedSim.errorMessage);
    assert.equal(scriptedSim.passed, true);
    assert.equal(scriptedSim.stopReason, 'stimulus_done');
    assert.ok(scriptedSim.stdout.includes('mon dout=xxxx'));
    assert.ok(scriptedSim.stdout.includes('mon dout=10x1'));
    assert.ok(scriptedSim.stdout.includes('mon dout=1z01'));
    assert.ok(scriptedSim.waveform !== null);
    assert.equal(scriptedSim.waveform.schema_version, '1.0');
    const stimTrack = scriptedSim.waveform.signals.find((s) => s.name === 'dout');
    assert.ok(stimTrack, 'Expected dout signal in SimWaveformJson');
    assert.equal(stimTrack.values_bin[0], 'xxxx');
    assert.ok(stimTrack.values_bin.some((v) => v.includes('x')));
    assert.ok(stimTrack.values_bin.some((v) => v.includes('z')));

    const autoTbSim = engine.simulate(
      {
        filename: 'four_state_tb.nsx',
        source: [
          'declare AutoTb simulation {',
          '  output dout[4];',
          '}',
          'module AutoTb {',
          '  reg r[4];',
          '  dout = r;',
          '  _init {',
          '    seq {',
          '      { _display("tb0=%b", dout); r := 4\'b1010; }',
          '      { _display("tb1=%b", dout); _finish("DONE_4STATE"); }',
          '    }',
          '  }',
          '}',
          '',
        ].join('\n'),
      },
      { maxCycles: 10 },
    );
    assert.equal(autoTbSim.ok, true, autoTbSim.errorMessage);
    assert.equal(autoTbSim.passed, true);
    assert.equal(autoTbSim.stopReason, 'finish');
    assert.ok(autoTbSim.stdout.includes('tb0=xxxx'));
    assert.ok(autoTbSim.stdout.includes('tb1=1010'));
    assert.ok(autoTbSim.stdout.includes('DONE_4STATE'));
  });

  it('emits block, fsm, and flow diagrams in @nsx/ui JSON, SVG, and Mermaid plus 1:1 SystemVerilog & debug_map', async () => {
    const engine = await NsxWasmEngine.create();

    const pipelineSrc = [
      'declare LeafAlu {',
      '  input a[8], b[8];',
      '  output sum[8];',
      '}',
      'module LeafAlu {',
      '  sum = a + b;',
      '}',
      'declare Controller {',
      '  input start, x[8], y[8];',
      '  output result[8], busy;',
      '}',
      'module Controller {',
      '  LeafAlu alu;',
      "  reg acc[8] = 8'd0;",
      "  reg pipe_arg[8] = 8'd0;",
      '  proc_name run_pipe(pipe_arg);',
      '  state_name IDLE, COMPUTE;',
      '  first_state IDLE;',
      '  alu.a = x;',
      '  alu.b = y;',
      '  result = acc;',
      '  state IDLE {',
      "    busy = 1'b0;",
      '    if (start) {',
      '      acc := alu.sum;',
      '      goto COMPUTE;',
      '    }',
      '  }',
      '  state COMPUTE {',
      "    busy = 1'b1;",
      "    run_pipe(acc + 8'd1);",
      '    goto IDLE;',
      '  }',
      '  proc run_pipe {',
      '    acc := pipe_arg;',
      '    finish;',
      '  }',
      '}',
      '',
    ].join('\n');

    for (const kind of ['block', 'fsm', 'flow'] as const) {
      const jsonDiag = engine.diagram(
        { filename: 'ctrl.nsx', source: pipelineSrc },
        { kind, format: 'json', top: 'Controller' },
      );
      assert.equal(jsonDiag.ok, true, jsonDiag.errorMessage);
      assert.equal(jsonDiag.kind, kind);
      assert.equal(jsonDiag.topModule, 'Controller');
      assert.ok(jsonDiag.graph !== null);
      assert.equal(jsonDiag.graph.schema_version, '1.0');
      assert.equal(jsonDiag.graph.module, 'Controller');
      const nodes = jsonDiag.graph.children ?? jsonDiag.graph.nodes ?? [];
      assert.ok(nodes.length > 0, `Expected diagram nodes for kind=${kind}`);

      const svgDiag = engine.diagram(
        { filename: 'ctrl.nsx', source: pipelineSrc },
        { kind, format: 'svg', top: 'Controller' },
      );
      assert.equal(svgDiag.ok, true);
      assert.ok(svgDiag.output.includes('<svg'));
      assert.equal(svgDiag.graph, null);
    }

    const mermaidDiag = engine.diagram(
      { filename: 'ctrl.nsx', source: pipelineSrc },
      { kind: 'fsm', format: 'mermaid', top: 'Controller' },
    );
    assert.equal(mermaidDiag.ok, true);
    assert.ok(mermaidDiag.output.length > 0);

    const svPreview = engine.emitDebugSv(
      { filename: 'ctrl.nsx', source: pipelineSrc },
      { top: 'Controller' },
    );
    assert.equal(svPreview.ok, true, svPreview.errorMessage);
    assert.equal(svPreview.topModule, 'Controller');
    assert.ok(svPreview.sv.includes('module LeafAlu'));
    assert.ok(svPreview.sv.includes('module Controller'));
    assert.ok(svPreview.sv.includes('always_comb'));
    assert.ok(svPreview.sv.includes('always_ff'));
    assert.ok(svPreview.debugMap !== null);
    assert.equal(svPreview.debugMap.schema_version, '1.0');
    assert.equal(svPreview.debugMap.module, 'Controller');
  });
});

describe('@nsx/wasm NsxWasmWorkerClient asynchronous & mid-flight cancellation', () => {
  it('executes full pipeline off the main thread and recovers instantly from mid-flight AbortController & cancel()', async () => {
    const client = new NsxWasmWorkerClient();
    try {
      assert.equal(await client.version(), expectedVersion);

      const formatted = await client.format(
        'declare W{input a[8];output y[8];}\nmodule W{y=a+8\'d1;}\n',
      );
      assert.ok(formatted.includes("y = a + 8'd1;"));

      const [diagRes, svRes] = await Promise.all([
        client.diagram(formatted, { kind: 'block', format: 'json' }),
        client.emitDebugSv(formatted),
      ]);
      assert.equal(diagRes.ok, true);
      assert.equal(svRes.ok, true);
      assert.ok(svRes.sv.includes('module W'));

      // Heavy synchronous Wasm simulation workload (100,000 cycles of wide arithmetic)
      // to exercise genuine mid-flight Worker termination & transparent respawn.
      const heavySimSrc = [
        'declare HeavySim simulation {',
        '  output out[128];',
        '}',
        'module HeavySim {',
        "  reg a[128] = 128'h0123456789ABCDEF0123456789ABCDEF;",
        "  reg b[128] = 128'hFEDCBA9876543210FEDCBA9876543210;",
        "  reg c[128] = 128'd1;",
        '  a := (a * 128\'d17) + (b ^ c);',
        '  b := (b + a) ^ (c << 3);',
        "  c := c + 128'd1;",
        '  out = a ^ b ^ c;',
        '}',
        '',
      ].join('\n');

      // 1) Mid-flight cancellation via AbortController
      const controller = new AbortController();
      let capturedId = -1;
      const heavyPromise = client.simulate(
        { filename: 'heavy.nsx', source: heavySimSrc },
        { maxCycles: 100000 },
        {
          signal: controller.signal,
          onRequestId: (id) => {
            capturedId = id;
          },
        },
      );
      assert.ok(capturedId > 0);

      // Give the worker 25ms to enter synchronous Wasm execution, then abort
      // and measure how quickly the promise rejects!
      await new Promise((r) => setTimeout(r, 25));
      const abortStart = performance.now();
      controller.abort();

      await assert.rejects(
        heavyPromise,
        (err: unknown) => {
          assert.ok(err instanceof NsxCancelledError);
          assert.equal(err.name, 'AbortError');
          assert.equal(err.requestId, capturedId);
          return true;
        },
      );
      const abortElapsedMs = performance.now() - abortStart;
      assert.ok(
        abortElapsedMs < 200,
        `Expected immediate AbortError resolution (<200ms), got ${abortElapsedMs.toFixed(1)}ms`,
      );
      assert.equal(client.workerRespawnCount, 1);

      // 2) Very next request right after mid-flight abort succeeds transparently on respawned worker!
      const postAbortAnalyze = await client.analyze(formatted, {
        query: { line: 1, column: 9 },
      });
      assert.equal(postAbortAnalyze.ok, true);
      assert.ok(postAbortAnalyze.modules.some((m) => m.name === 'W'));

      // 3) Explicit handle.cancel() while a second queued request waits behind the cancelled call:
      //    the cancelled in-flight request rejects with AbortError while the queued request
      //    transparently runs and succeeds on the freshly respawned worker!
      const handle = client.callWithHandle('simulate', {
        input: { filename: 'heavy2.nsx', source: heavySimSrc },
        options: { maxCycles: 100000 },
      });
      const queuedVerifyPromise = client.verify(formatted, {
        bound: 3,
        prove: true,
      });

      await new Promise((r) => setTimeout(r, 20));
      assert.equal(handle.cancel(), true);
      await assert.rejects(handle.promise, (err: unknown) => {
        assert.ok(err instanceof NsxCancelledError);
        assert.equal(err.name, 'AbortError');
        return true;
      });

      const survivingVerify = await queuedVerifyPromise;
      assert.equal(survivingVerify.ok, true);
      assert.equal(survivingVerify.passed, true);
      assert.equal(survivingVerify.overallStatus, 'PROVED');
      assert.equal(survivingVerify.report?.mode, 'k-induction');
      assert.equal(survivingVerify.report?.prove, true);
      assert.equal(client.workerRespawnCount, 2);
    } finally {
      client.dispose();
    }
  });

  it('handles startup URL errors, exit(0) workers, bounded crash retries, and host init recovery', async () => {
    // 1) Synchronous invalid workerScriptUrl cleans up inFlight and rejects every queued request cleanly
    const badUrlClient = new NsxWasmWorkerClient({
      workerScriptUrl: 'http://[',
    });
    try {
      await assert.rejects(badUrlClient.version());
      assert.equal(badUrlClient.pendingCount, 0);
      await assert.rejects(badUrlClient.version());
      assert.equal(badUrlClient.pendingCount, 0);
    } finally {
      badUrlClient.dispose();
    }

    // 2) Missing worker script rejects without spinning in an idle eager-respawn loop
    const missingClient = new NsxWasmWorkerClient({
      workerScriptUrl: new URL('./no_such_worker_script.js', import.meta.url),
    });
    try {
      await assert.rejects(missingClient.version());
      const respawnsAfterOneFailure = missingClient.workerRespawnCount;
      await new Promise((r) => setTimeout(r, 80));
      assert.equal(missingClient.workerRespawnCount, respawnsAfterOneFailure);
      assert.equal(missingClient.pendingCount, 0);
    } finally {
      missingClient.dispose();
    }

    // 3) Unexpected exit(0) from a custom worker rejects the active request instead of hanging
    const exitZeroUrl = new URL(
      'data:text/javascript,process.exit(0);',
    );
    const exitZeroClient = new NsxWasmWorkerClient({
      workerScriptUrl: exitZeroUrl,
    });
    try {
      await assert.rejects(exitZeroClient.version(), /exited unexpectedly/);
      assert.equal(exitZeroClient.pendingCount, 0);
    } finally {
      exitZeroClient.dispose();
    }

    // 4) NsxWasmWorkerHost clears rejected enginePromise and recovers on retry
    const { NsxWasmWorkerHost } = await import('../src/worker-host.js');
    const host = new NsxWasmWorkerHost({
      moduleJsPathOrUrl: '/nonexistent/nsx_frontend.js',
    });
    const responses: Array<{ ok: boolean }> = [];
    await host.handleMessage(
      { type: 'nsx-wasm-request', requestId: 1, method: 'version', params: {} },
      { post: (msg) => responses.push(msg) },
    );
    assert.equal(responses[0]?.ok, false);

    await host.handleMessage(
      {
        type: 'nsx-wasm-request',
        requestId: 2,
        method: 'version',
        params: {},
        loaderConfig: {
          moduleJsPathOrUrl: resolve(
            pkgRoot,
            'dist',
            'wasm',
            'nsx_frontend.js',
          ),
        },
      },
      { post: (msg) => responses.push(msg) },
    );
    assert.equal(responses[1]?.ok, true);
  });

  it('supports pre-loaded wasmBinary and cancelAll() via compiled dist bundle', async () => {
    const wasmBytes = new Uint8Array(
      readFileSync(resolve(pkgRoot, 'dist', 'wasm', 'nsx_frontend.wasm')),
    );
    const client = new NsxWasmWorkerClient({
      workerScriptUrl: new URL('../../dist/worker-host.js', import.meta.url),
      wasmBinary: wasmBytes,
    });
    try {
      assert.equal(await client.version(), expectedVersion);

      const longDesign = [
        'declare LongRun simulation { output q[64]; }',
        'module LongRun { reg r[64] = 64\'d1; r := (r * 64\'d33) + 64\'d7; q = r; }',
        '',
      ].join('\n');

      const p1 = client.simulate(longDesign, { maxCycles: 100000 });
      const p2 = client.format('declare A{output y;}\nmodule A{y=1\'b1;}\n');
      await new Promise((r) => setTimeout(r, 15));
      const count = client.cancelAll();
      assert.equal(count, 2);

      await assert.rejects(p1, { name: 'AbortError' });
      await assert.rejects(p2, { name: 'AbortError' });

      // Client remains healthy after cancelAll() even with wasmBinary respawn!
      const checkAfter = await client.check(
        'declare Ok { input a[4]; output y[4]; }\nmodule Ok { y = a; }\n',
      );
      assert.equal(checkAfter.ok, true);
      assert.equal(checkAfter.selectedModule, 'Ok');
    } finally {
      client.dispose();
    }
  });
});
