// SPDX-License-Identifier: Apache-2.0
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { dirname, resolve } from 'node:path';
import { describe, it } from 'node:test';
import { fileURLToPath } from 'node:url';
import { deflateRawSync } from 'node:zlib';

import { NsxWasmEngine } from '@nsx/wasm';
import {
  buildCompletionCandidates,
  formatHoverMarkdown,
  toMarkerDescriptor,
} from '../src/intelligence/formatters.js';
import {
  NSX_ALL_SPEC_RESERVED_WORDS,
  NSX_BUILTINS,
} from '../src/languages/nsxMonarch.js';
import {
  DEFAULT_SAMPLE_ID,
  STUDIO_SAMPLES,
  getSampleById,
  sampleToProject,
  type StudioSampleDefinition,
} from '../src/samples.js';
import {
  bytesToBase64Url,
  decodeProjectPayload,
  encodeProjectPayload,
  formatProjectHash,
  parseStudioLocationHash,
  type SharedStudioProject,
} from '../src/urlCodec.js';

const hereDir = dirname(fileURLToPath(import.meta.url));
// dist-test/test -> pkgRoot is ../.. -> repoRoot is ../../..
const pkgRoot = resolve(hereDir, '..', '..');
const repoRoot = resolve(pkgRoot, '..');

describe('urlCodec Shared URL Hash Contract (#176 <-> #180)', () => {
  it('round-trips multi-file projects and matches Node zlib.deflateRawSync Base64URL', async () => {
    const project: SharedStudioProject = {
      v: 1,
      title: 'Docs Tutorial Demo',
      top: 'PacketRouter',
      activeFile: 'src/PacketRouter.nsx',
      autorun: 'verify',
      files: [
        {
          path: 'include/hdr.nsxh',
          content: 'declare PacketRouter { input a[8]; output y[8]; }\n',
        },
        {
          path: 'src/PacketRouter.nsx',
          content: '#include "../include/hdr.nsxh"\nmodule PacketRouter { y = a; }\n',
        },
      ],
    };

    const encoded = await encodeProjectPayload(project);
    assert.ok(!encoded.includes('+'), 'Expected URL-safe - instead of +');
    assert.ok(!encoded.includes('/'), 'Expected URL-safe _ instead of /');
    assert.ok(!encoded.includes('='), 'Expected unpadded Base64URL');

    const decoded = await decodeProjectPayload(encoded);
    assert.deepEqual(decoded, project);

    // Must decode payloads produced externally by Node zlib.deflateRawSync (as used by docs/ Track 4!)
    const nodeRawDeflated = deflateRawSync(
      Buffer.from(JSON.stringify(project), 'utf8'),
    );
    const nodeBase64Url = bytesToBase64Url(new Uint8Array(nodeRawDeflated));
    const decodedFromNode = await decodeProjectPayload(nodeBase64Url);
    assert.deepEqual(decodedFromNode, project);
  });

  it('parses #project=..., #sample=..., autorun overrides, and malformed hashes safely', async () => {
    const sample = getSampleById(DEFAULT_SAMPLE_ID);
    assert.ok(sample);
    const proj = sampleToProject(sample);
    const hash = await formatProjectHash({ ...proj, autorun: 'sim' });
    assert.ok(hash.startsWith('#project='));

    const parsedProj = await parseStudioLocationHash(hash);
    assert.equal(parsedProj.kind, 'project');
    assert.equal(parsedProj.autorun, 'sim');
    assert.equal(parsedProj.project.top, sample.top);
    assert.equal(parsedProj.project.files.length, sample.files.length);

    const parsedSample = await parseStudioLocationHash(
      '#sample=fsm-uart&autorun=diagram',
    );
    assert.deepEqual(parsedSample, {
      kind: 'sample',
      sampleId: 'fsm-uart',
      autorun: 'diagram',
    });

    const emptyParsed = await parseStudioLocationHash('');
    assert.deepEqual(emptyParsed, { kind: 'none' });

    const invalidParsed = await parseStudioLocationHash('#project=!!!invalid!!!');
    assert.equal(invalidParsed.kind, 'error');
  });
});

describe('NSX Monarch tokenizer keyword parity', () => {
  it('matches 100% of specs/reserved-words.csv (271 words) and 16 built-ins', () => {
    const csvPath = resolve(repoRoot, 'specs', 'reserved-words.csv');
    const lines = readFileSync(csvPath, 'utf8')
      .split(/\r?\n/)
      .map((ln) => ln.trim())
      .filter(Boolean);
    const specWords = new Set(lines.slice(1).map((ln) => ln.split(',', 1)[0]!.trim()));
    assert.equal(specWords.size, 271);

    const monarchWords = new Set(NSX_ALL_SPEC_RESERVED_WORDS);
    const missing = [...specWords].filter((w) => !monarchWords.has(w));
    const unexpected = [...monarchWords].filter((w) => !specWords.has(w));
    assert.deepEqual(missing, [], `Missing reserved words: ${missing.join(', ')}`);
    assert.deepEqual(
      unexpected,
      [],
      `Unexpected reserved words: ${unexpected.join(', ')}`,
    );
    assert.equal(monarchWords.size, 271);
    assert.equal(NSX_BUILTINS.length, 16);
    assert.ok(NSX_BUILTINS.includes('_display'));
    assert.ok(NSX_BUILTINS.includes('_finish'));
  });
});

function assertSampleCompileAndDiagrams(
  engine: NsxWasmEngine,
  sample: StudioSampleDefinition,
): void {
  const analyzeRes = engine.analyze(sample.files, {
    top: sample.top,
    lint: true,
  });
  assert.equal(analyzeRes.ok, true, `[${sample.id}] analyze failed: ${analyzeRes.errorMessage}`);
  assert.equal(analyzeRes.diagnostics.length, 0, `[${sample.id}] expected zero diagnostics`);

  const svRes = engine.emitDebugSv(sample.files, { top: sample.top });
  assert.equal(svRes.ok, true, `[${sample.id}] emitDebugSv failed: ${svRes.errorMessage}`);
  assert.ok(svRes.sv.includes(`module ${sample.top}`));
  assert.ok(svRes.debugMap !== null);

  const blockDiag = engine.diagram(sample.files, {
    top: sample.top,
    kind: 'block',
    format: 'json',
  });
  assert.equal(blockDiag.ok, true, `[${sample.id}] block diagram failed`);
  assert.ok(blockDiag.graph !== null);
}

function assertSampleVerifyAndSim(
  engine: NsxWasmEngine,
  sample: StudioSampleDefinition,
): void {
  const verifyRes = engine.verify(sample.files, {
    top: sample.top,
    bound: sample.defaultVerifyBound,
    prove: sample.expectVerifyStatus === 'PROVED',
  });
  assert.equal(verifyRes.ok, true, `[${sample.id}] verify engine error: ${verifyRes.errorMessage}`);

  if (sample.id === 'smt-conflict') {
    assert.equal(verifyRes.passed, false);
    assert.equal(verifyRes.overallStatus, 'VIOLATED');
    assert.ok(verifyRes.waveform !== null);
    return;
  }

  assert.equal(verifyRes.passed, true, `[${sample.id}] expected verify pass`);
  assert.equal(verifyRes.overallStatus, sample.expectVerifyStatus);

  const simRes = engine.simulate(sample.files, {
    top: sample.simTop,
    maxCycles: sample.defaultMaxCycles,
  });
  assert.equal(simRes.ok, true, `[${sample.id}] sim failed: ${simRes.errorMessage}`);
  assert.equal(simRes.passed, true, `[${sample.id}] sim did not pass`);
  assert.equal(simRes.stopReason, 'finish', `[${sample.id}] expected _finish()`);
  assert.ok(simRes.stdout.trim().length > 0, `[${sample.id}] expected _display stdout`);
  assert.ok(simRes.waveform !== null);
}

describe('Sample Gallery end-to-end validation against @nsx/wasm NsxWasmEngine', () => {
  it('analyzes, generates diagrams + -O0 SV, verifies, and simulates all 6 built-in samples', async () => {
    assert.ok(STUDIO_SAMPLES.length >= 6);
    const engine = await NsxWasmEngine.create();
    for (const sample of STUDIO_SAMPLES) {
      assertSampleCompileAndDiagrams(engine, sample);
      assertSampleVerifyAndSim(engine, sample);
    }
  });

  it('formats intelligence markers, hover Markdown with func_in/func_out & spec_id, and completions', async () => {
    const engine = await NsxWasmEngine.create();
    const counterSample = getSampleById('counter')!;
    const analysis = engine.analyze(counterSample.files, {
      top: counterSample.top,
      query: { file: 'src/Counter.nsx', line: 2, column: 10 },
    });
    assert.ok(analysis.hover !== null);
    const md = formatHoverMarkdown(analysis.hover, analysis);
    assert.ok(md.includes('func_in'));
    assert.ok(md.includes('tick'));
    assert.ok(md.includes('func_out'));
    assert.ok(md.includes('wrapped'));

    const candidates = buildCompletionCandidates(analysis);
    assert.ok(candidates.some((c) => c.label === 'Counter' && c.category === 'module'));
    assert.ok(candidates.some((c) => c.label === 'acc' && c.category === 'symbol'));
    assert.ok(candidates.some((c) => c.label === '_display' && c.category === 'builtin'));

    const broken = engine.analyze({
      filename: 'broken.nsx',
      source: 'declare B { input a; output y; }\nmodule B { y = a }\n',
    });
    assert.ok(broken.diagnostics.length >= 1);
    const marker = toMarkerDescriptor(broken.diagnostics[0]!, 'broken.nsx');
    assert.equal(marker.code, 'E2001');
    assert.ok(marker.message.includes('E2001'));
    assert.ok(marker.fixits.length >= 1);
  });
});
