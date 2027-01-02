// SPDX-License-Identifier: Apache-2.0
import assert from 'node:assert/strict';
import { existsSync, readFileSync } from 'node:fs';
import { dirname, resolve } from 'node:path';
import { describe, it } from 'node:test';
import { fileURLToPath } from 'node:url';
import { deflateRawSync } from 'node:zlib';

import type { MountedNsxWorkspace } from '@nsx/ui';
import { NsxCancelledError, NsxWasmEngine } from '@nsx/wasm';
import type * as Monaco from 'monaco-editor';
import {
  buildCompletionCandidates,
  exactPathsMatch,
  formatHoverMarkdown,
  normalizeStudioPath,
  toMarkerDescriptor,
} from '../src/intelligence/formatters.js';
import {
  applyMarkersToModels,
  registerNsxIntelligenceProviders,
  toFixItWorkspaceEdit,
} from '../src/intelligence/monacoProviders.js';
import {
  createTextLineAccessor,
  monacoColToNsxColOnLine,
  nsxColToMonacoColOnLine,
} from '../src/intelligence/textPosition.js';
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
import { NsxStudioApp } from '../src/studioApp.js';
import { resolveStudioDomRefs } from '../src/ui/domRefs.js';
import {
  mapPropertyVerdict,
  renderVerifyDrawer,
} from '../src/ui/drawerView.js';
import {
  bytesToBase64Url,
  decodeProjectPayload,
  encodeProjectPayload,
  formatProjectHash,
  parseStudioLocationHash,
  type ParsedStudioHash,
  type SharedStudioProject,
} from '../src/urlCodec.js';
import { WorkspaceModelManager } from '../src/workspaceModels.js';
import {
  FakeDocument,
  applyTextEditsToSource,
  createDeferred,
  createFakeMonacoHarness,
  createFakeWindow,
  createStubCoordinator,
  flushMicrotasks,
  makeEmptyAnalysis,
  makeLiveBundle,
  type Deferred,
} from './studioTestHarness.js';

const hereDir = dirname(fileURLToPath(import.meta.url));
// dist-test/test -> pkgRoot is ../.. -> repoRoot is ../../..
const pkgRoot = resolve(hereDir, '..', '..');
const repoRoot = resolve(pkgRoot, '..');

function noopMountVisual(): MountedNsxWorkspace {
  return {
    render: () => {},
    destroy: () => {},
  } as unknown as MountedNsxWorkspace;
}

describe('Packaging & documentation prerequisites (#1, #2)', () => {
  it('documents Chromium installation prerequisite in web/README.md and rewrites flat THIRD_PARTY_NOTICES.md links', () => {
    const readmeText = readFileSync(resolve(pkgRoot, 'README.md'), 'utf8');
    assert.ok(
      readmeText.includes('npx playwright install --with-deps chromium'),
      'Expected Playwright Chromium installation prerequisite in web/README.md',
    );

    const distNoticePath = resolve(pkgRoot, 'dist', 'THIRD_PARTY_NOTICES.md');
    if (existsSync(distNoticePath)) {
      const distNotices = readFileSync(distNoticePath, 'utf8');
      assert.ok(distNotices.includes('](LICENSE.md)'));
      assert.ok(distNotices.includes('](NOTICE.md)'));
      assert.ok(!distNotices.includes('](../LICENSE.md)'));
      assert.ok(!distNotices.includes('](../NOTICE.md)'));
    }
  });
});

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
          content:
            '#include "../include/hdr.nsxh"\nmodule PacketRouter { y = a; }\n',
        },
      ],
    };

    const encoded = await encodeProjectPayload(project);
    assert.ok(!encoded.includes('+'), 'Expected URL-safe - instead of +');
    assert.ok(!encoded.includes('/'), 'Expected URL-safe _ instead of /');
    assert.ok(!encoded.includes('='), 'Expected unpadded Base64URL');

    const decoded = await decodeProjectPayload(encoded);
    assert.deepEqual(decoded, project);

    const nodeRawDeflated = deflateRawSync(
      Buffer.from(JSON.stringify(project), 'utf8'),
    );
    const nodeBase64Url = bytesToBase64Url(new Uint8Array(nodeRawDeflated));
    const decodedFromNode = await decodeProjectPayload(nodeBase64Url);
    assert.deepEqual(decodedFromNode, project);
  });
});

describe('urlCodec hash parsing, percent-escape errors, and duplicate paths (#14, #15)', () => {
  it('parses #project=..., #sample=..., autorun overrides, and malformed percent escapes (#sample=%, #project=%) safely', async () => {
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

    const invalidParsed = await parseStudioLocationHash(
      '#project=!!!invalid!!!',
    );
    assert.equal(invalidParsed.kind, 'error');

    const malformedSamplePct = await parseStudioLocationHash('#sample=%');
    assert.equal(malformedSamplePct.kind, 'error');

    const malformedProjectPct = await parseStudioLocationHash('#project=%');
    assert.equal(malformedProjectPct.kind, 'error');
  });

  it('rejects duplicate normalized file paths (a.nsx and ./a.nsx) in shared project payloads', async () => {
    const rawDupPayload = bytesToBase64Url(
      new Uint8Array(
        deflateRawSync(
          Buffer.from(
            JSON.stringify({
              v: 1,
              files: [
                { path: 'a.nsx', content: '// first\n' },
                { path: './a.nsx', content: '// second\n' },
              ],
            }),
            'utf8',
          ),
        ),
      ),
    );
    const parsed = await parseStudioLocationHash(`#project=${rawDupPayload}`);
    assert.equal(parsed.kind, 'error');
    assert.match(parsed.message, /Duplicate file path/i);
  });
});

describe('WorkspaceModelManager & exact canonical path scoping (#3, #15, #16)', () => {
  it('rejects duplicate normalized paths before clearing models and preserves prior workspace', () => {
    const doc = new FakeDocument();
    const harness = createFakeMonacoHarness();
    const host = doc.getElementById('nsx-editor-host') as unknown as HTMLElement;
    const tabs = doc.getElementById('nsx-file-tabs') as unknown as HTMLElement;
    const editor = harness.monacoApi.editor.create(host);
    const mgr = new WorkspaceModelManager(harness.monacoApi, editor, tabs, {
      onContentChanged: () => {},
      onActiveFileChanged: () => {},
    });

    mgr.loadFiles(
      [{ path: 'src/KeepMe.nsx', content: 'declare KeepMe {}\n' }],
      'src/KeepMe.nsx',
    );
    assert.throws(() => {
      mgr.loadFiles([
        { path: 'a.nsx', content: '// 1\n' },
        { path: './a.nsx', content: '// 2\n' },
      ]);
    }, /Duplicate workspace file path/);

    assert.deepEqual(mgr.getVirtualFiles(), [
      { path: 'src/KeepMe.nsx', content: 'declare KeepMe {}\n' },
    ]);
    assert.equal(mgr.getActiveFilePath(), 'src/KeepMe.nsx');
  });

  it('uses exact path identity in addFile so Foo.nsx and src/Foo.nsx coexist in either creation order', () => {
    const doc = new FakeDocument();
    const harness = createFakeMonacoHarness();
    const editor = harness.monacoApi.editor.create(
      doc.getElementById('nsx-editor-host') as unknown as HTMLElement,
    );
    const tabs = doc.getElementById('nsx-file-tabs') as unknown as HTMLElement;
    const mgr = new WorkspaceModelManager(harness.monacoApi, editor, tabs, {
      onContentChanged: () => {},
      onActiveFileChanged: () => {},
    });

    mgr.loadFiles([{ path: 'src/Foo.nsx', content: '// nested\n' }]);
    const addedRoot = mgr.addFile('Foo.nsx', '// root\n');
    assert.equal(addedRoot, 'Foo.nsx');
    assert.deepEqual(
      mgr.getVirtualFiles().map((f) => f.path),
      ['src/Foo.nsx', 'Foo.nsx'],
    );

    mgr.loadFiles([{ path: 'Foo.nsx', content: '// root first\n' }]);
    const addedNested = mgr.addFile('src/Foo.nsx', '// nested second\n');
    assert.equal(addedNested, 'src/Foo.nsx');
    assert.deepEqual(
      mgr.getVirtualFiles().map((f) => f.path),
      ['Foo.nsx', 'src/Foo.nsx'],
    );
  });

  it('scopes diagnostics strictly to canonical file identity when Foo.nsx and src/Foo.nsx coexist', () => {
    assert.equal(normalizeStudioPath('src/../include/hdr.nsxh'), 'include/hdr.nsxh');
    assert.equal(exactPathsMatch('Foo.nsx', 'src/Foo.nsx'), false);
    assert.equal(exactPathsMatch('./src/Foo.nsx', 'src/Foo.nsx'), true);

    const harness = createFakeMonacoHarness();
    const rootModel = harness.monacoApi.editor.createModel(
      'declare Foo {}\n',
      'nsx',
      harness.monacoApi.Uri.parse('inmemory://studio/Foo.nsx'),
    );
    const nestedModel = harness.monacoApi.editor.createModel(
      'module Foo {}\n',
      'nsx',
      harness.monacoApi.Uri.parse('inmemory://studio/src/Foo.nsx'),
    );
    const models = new Map<string, Monaco.editor.ITextModel>([
      ['Foo.nsx', rootModel],
      ['src/Foo.nsx', nestedModel],
    ]);

    const rootMarker = toMarkerDescriptor(
      {
        severity: 'error',
        code: 'E2001',
        stage: 'parse',
        spec_id: 'NSX-1.1-001',
        req_id: 'NSX-1.1-001',
        file: 'Foo.nsx',
        line: 1,
        column: 1,
        end_line: 1,
        end_column: 8,
        message: 'root diagnostic',
        reason: 'root diagnostic',
        fixits: [],
      },
      'Foo.nsx',
      { workspacePaths: ['Foo.nsx', 'src/Foo.nsx'] },
    );

    applyMarkersToModels(harness.monacoApi, models, [rootMarker]);
    assert.equal(
      harness.markersByUri.get(rootModel.uri.toString())?.length,
      1,
    );
    assert.equal(
      harness.markersByUri.get(nestedModel.uri.toString())?.length,
      0,
    );
  });
});

describe('NSX code-point <-> Monaco UTF-16 column conversion & versioned QuickFix (#4, #11)', () => {
  it('converts non-BMP emoji, multibyte BMP text, and leading UTF-8 BOM accurately', () => {
    const emojiLine = 'module B { /*😀*/ y = a }';
    assert.equal(nsxColToMonacoColOnLine(emojiLine, 23), 24);
    assert.equal(monacoColToNsxColOnLine(emojiLine, 24), 23);

    const cjkLine = 'module B { /*日本語*/ y = a }';
    assert.equal(nsxColToMonacoColOnLine(cjkLine, 24), 24);
    assert.equal(monacoColToNsxColOnLine(cjkLine, 24), 24);

    const bomEmojiLine = '\uFEFF/*😀*/ wire x;';
    assert.equal(nsxColToMonacoColOnLine(bomEmojiLine, 1, true), 2);
    assert.equal(nsxColToMonacoColOnLine(bomEmojiLine, 8, true), 10);
    assert.equal(monacoColToNsxColOnLine(bomEmojiLine, 10, true), 8);
  });

  it('inserts missing semicolon AFTER identifier on emoji comment lines and rejects stale model versions', async () => {
    const engine = await NsxWasmEngine.create();
    const source = 'declare B { input a; output y; }\nmodule B { /*😀*/ y = a }\n';
    const analysis = engine.analyze({ filename: 'src/B.nsx', source });
    assert.ok(analysis.diagnostics.length >= 1);

    const harness = createFakeMonacoHarness();
    const model = harness.monacoApi.editor.createModel(
      source,
      'nsx',
      harness.monacoApi.Uri.parse('inmemory://studio/src/B.nsx'),
    );
    const versions = new Map([['src/B.nsx', model.getVersionId()]]);
    const marker = toMarkerDescriptor(analysis.diagnostics[0]!, 'src/B.nsx', {
      workspacePaths: ['src/B.nsx'],
      getLineAccessor: () => createTextLineAccessor(source),
      modelVersions: versions,
    });
    assert.ok(marker.fixits.length >= 1);

    const bridge = {
      getLatestAnalysis: () => analysis,
      getPathForModel: () => 'src/B.nsx',
      getOrCreateModelForPath: () => model,
      getExactModelForPath: () => model,
      getMarkersForFile: () => [marker],
      queryCursor: async (_f: string, line: number, col: number) =>
        engine.analyze({
          filename: 'src/B.nsx',
          source: 'declare B { input a; output y; }\nmodule B { /*😀*/ y = a; }\n',
        }, { query: { file: 'src/B.nsx', line, column: col } }),
      formatSource: async (s: string) => s,
      openFileAtRange: () => {},
    };

    const wsEdit = toFixItWorkspaceEdit(marker.fixits[0]!, marker, bridge);
    assert.ok(wsEdit !== null);
    assert.equal(wsEdit.versionId, 1);
    const fixedText = applyTextEditsToSource(source, [wsEdit.textEdit]);
    assert.equal(
      fixedText,
      'declare B { input a; output y; }\nmodule B { /*😀*/ y = a; }\n',
    );

    // Edit the model (bumping versionId to 2) -> stale QuickFix must be rejected!
    model.setValue(`// inserted line\n${source}`);
    assert.equal(model.getVersionId(), 2);
    const staleEdit = toFixItWorkspaceEdit(marker.fixits[0]!, marker, bridge);
    assert.equal(staleEdit, null);
  });

  it('converts hover and definition cursor queries & returned spans across non-BMP characters', async () => {
    const engine = await NsxWasmEngine.create();
    const source =
      'declare B { input a[8]; output y[8]; }\nmodule B { /*😀🎉*/ y = a; }\n';
    const harness = createFakeMonacoHarness();
    const model = harness.monacoApi.editor.createModel(
      source,
      'nsx',
      harness.monacoApi.Uri.parse('inmemory://studio/src/B.nsx'),
    );
    const queriedCols: number[] = [];

    registerNsxIntelligenceProviders(harness.monacoApi, {
      getLatestAnalysis: () => null,
      getPathForModel: () => 'src/B.nsx',
      getOrCreateModelForPath: () => model,
      getExactModelForPath: () => model,
      getMarkersForFile: () => [],
      queryCursor: async (file, line, col) => {
        queriedCols.push(col);
        return engine.analyze(
          { filename: file, source },
          { query: { file, line, column: col } },
        );
      },
      formatSource: async (s) => s,
      openFileAtRange: () => {},
    });

    // In `module B { /*😀🎉*/ y = a; }`, 'a' is at 0-based UTF-16 index 24 -> Monaco col 25, NSX col 23.
    const monacoColOfA = source.split('\n')[1]!.indexOf('a;') + 1;
    assert.equal(monacoColOfA, 25);

    const hoverRes = await harness.getHoverProvider()!.provideHover(
      model,
      { lineNumber: 2, column: monacoColOfA } as Monaco.Position,
      {} as Monaco.CancellationToken,
      {} as Monaco.languages.HoverContext<Monaco.languages.Hover>,
    );
    assert.equal(queriedCols[0], 23);
    assert.ok(hoverRes && hoverRes.range);
    assert.equal(hoverRes.range.startColumn, 25);
    assert.equal(hoverRes.range.endColumn, 26);

    const defRes = await harness.getDefinitionProvider()!.provideDefinition(
      model,
      { lineNumber: 2, column: monacoColOfA } as Monaco.Position,
      {} as Monaco.CancellationToken,
    );
    assert.ok(defRes && 'range' in defRes);
    assert.equal(defRes.range.startLineNumber, 1);
  });
});

describe('Verify drawer verdicts: INCONCLUSIVE vs SAFE and ERROR vs VIOLATED (#12, #13)', () => {
  it('preserves INCONCLUSIVE and UNKNOWN property statuses and distinguishes compile ERROR from VIOLATED', async () => {
    assert.equal(mapPropertyVerdict('UNSAT'), 'SAFE');
    assert.equal(mapPropertyVerdict('PROVED'), 'PROVED');
    assert.equal(mapPropertyVerdict('SAT'), 'VIOLATED');
    assert.equal(mapPropertyVerdict('INCONCLUSIVE'), 'INCONCLUSIVE');
    assert.equal(mapPropertyVerdict('UNKNOWN'), 'UNKNOWN');

    const doc = new FakeDocument();
    const refs = resolveStudioDomRefs(doc as unknown as Document);

    renderVerifyDrawer(
      refs,
      {
        ok: true,
        passed: false,
        selectedModule: 'Pipe4',
        overallStatus: 'INCONCLUSIVE',
        violationCycle: null,
        report: {
          module: 'Pipe4',
          bound: 3,
          prove: true,
          overall_status: 'INCONCLUSIVE',
          properties: [
            {
              kind: 'reg_write_conflict',
              req_id: 'NSX-3.2-018',
              code: 'V1001',
              target: 'stage3',
              status: 'INCONCLUSIVE',
            },
          ],
        },
        vcd: '',
        waveform: null,
        diagnostics: [],
        errorMessage: '',
      },
      () => {},
    );
    assert.equal(refs.verifyBadge.textContent, 'INCONCLUSIVE');
    const propBadges = (
      doc.getElementById('nsx-panel-verify')!
    ).findAll((el) => el.classList.contains('nsx-verdict-badge'));
    assert.equal(propBadges.length, 1);
    assert.equal(propBadges[0]!.textContent, 'INCONCLUSIVE');

    const engine = await NsxWasmEngine.create();
    const compileFailedVerify = engine.verify({
      filename: 'broken.nsx',
      source: 'declare Broken { input a; output y; }\nmodule Broken { y = }\n',
    });
    assert.equal(compileFailedVerify.ok, false);
    renderVerifyDrawer(refs, compileFailedVerify, () => {});
    assert.equal(refs.verifyBadge.textContent, 'ERROR');
    assert.notEqual(refs.verifyBadge.textContent, 'VIOLATED');
    assert.ok(refs.panelVerify.textContent.includes('E2001'));

    // Regression guard: SAFE/PROVED properties carrying default violation_cycle: 0
    // in the JSON schema must NEVER display '@ cycle 0' as if a conflict occurred.
    const safeCounterVerify = engine.verify({
      filename: 'sat.nsx',
      source:
        'declare S { input a[4]; output y[4]; func_in add(a); func_in clr(); }\n' +
        "module S { reg r[4] = 4'd0; alt { clr: r := 4'd0; add: r := r + a; } y = r; }\n",
    }, { prove: true });
    assert.equal(safeCounterVerify.ok, true);
    assert.equal(safeCounterVerify.overallStatus, 'PROVED');
    renderVerifyDrawer(refs, safeCounterVerify, () => {}, 'ja');
    assert.equal(refs.panelVerify.textContent.includes('@ cycle'), false);
    assert.ok(refs.panelVerify.textContent.includes('違反なし'));
  });
});

describe('NsxStudioApp async concurrency, epochs, and version guards (#5, #6, #7, #8, #9, #10, #11, #14)', () => {
  it('recovers from malformed #sample=% startup hash and clears self-written hash marker for Back navigation (#5, #14)', async () => {
    const doc = new FakeDocument();
    const harness = createFakeMonacoHarness();
    const win = createFakeWindow('#sample=%');
    const app = new NsxStudioApp(
      doc as unknown as Document,
      harness.monacoApi,
      {
        coordinator: createStubCoordinator(),
        windowTarget: win,
        mountVisual: noopMountVisual,
      },
    );

    await app.start();
    assert.equal(doc.getElementById('nsx-sample-select')!.value, DEFAULT_SAMPLE_ID);

    // Share current project (Counter), firing self-written hashchange once.
    await app.handleShareClick();
    const hashA = win.location.hash;
    assert.ok(hashA.startsWith('#project='));
    win.fireHashChange();
    await flushMicrotasks();

    // Sharing again when URL already has hashA must not leave a stale marker.
    await app.handleShareClick();

    // Navigate externally to fsm-uart, then press Back to hashA -> must reload project A!
    win.location.hash = '#sample=fsm-uart';
    win.fireHashChange();
    await flushMicrotasks();
    assert.equal(doc.getElementById('nsx-sample-select')!.value, 'fsm-uart');

    win.location.hash = hashA;
    win.fireHashChange();
    await flushMicrotasks(12);
    assert.equal(doc.getElementById('nsx-sample-select')!.value, '__custom__');
  });

  it('rejects superseded hash navigations and aborted live refreshes before autorun (#6)', async () => {
    const doc = new FakeDocument();
    const harness = createFakeMonacoHarness();
    const win = createFakeWindow('');
    const slowProjectParse = createDeferred<ParsedStudioHash>();
    const refreshQueue: Array<Deferred<ReturnType<typeof makeLiveBundle>>> = [];
    let verifyCalls = 0;

    const app = new NsxStudioApp(
      doc as unknown as Document,
      harness.monacoApi,
      {
        windowTarget: win,
        mountVisual: noopMountVisual,
        parseLocationHash: async (hash) => {
          if (hash === '#project=slowA') {
            return slowProjectParse.promise;
          }
          return parseStudioLocationHash(hash);
        },
        coordinator: createStubCoordinator({
          runLiveWorkspaceRefresh: async (_files, top) => {
            if (top === 'Counter') {
              const d = createDeferred<ReturnType<typeof makeLiveBundle>>();
              refreshQueue.push(d);
              return d.promise;
            }
            return makeLiveBundle(top || 'UartTx');
          },
          runVerify: async () => {
            verifyCalls += 1;
            throw new Error('Should not execute superseded autorun');
          },
        }),
      },
    );

    // Boot straight on fsm-uart so initial refresh resolves immediately.
    win.location.hash = '#sample=fsm-uart';
    await app.start();
    assert.equal(doc.getElementById('nsx-sample-select')!.value, 'fsm-uart');

    // Navigation 1: slow #project=slowA starts decompressing.
    win.location.hash = '#project=slowA';
    win.fireHashChange();
    await flushMicrotasks();

    // Navigation 2: #sample=counter&autorun=verify starts live refresh (held in refreshQueue[0]).
    win.location.hash = '#sample=counter&autorun=verify';
    win.fireHashChange();
    await flushMicrotasks();
    assert.equal(refreshQueue.length, 1);

    // Navigation 3: #sample=fsm-uart supersedes both Navigation 1 and Navigation 2!
    win.location.hash = '#sample=fsm-uart';
    win.fireHashChange();
    await flushMicrotasks();

    // Resolve slowA decompression & reject counter's cancelled live refresh: neither may overwrite fsm-uart or run verify!
    slowProjectParse.resolve({
      kind: 'project',
      autorun: 'verify',
      project: {
        v: 1,
        title: 'Stale Project A',
        top: 'StaleTop',
        files: [{ path: 'src/Stale.nsx', content: 'declare StaleTop {}\n' }],
      },
    });
    refreshQueue[0]!.reject(new NsxCancelledError());
    await flushMicrotasks(10);

    assert.equal(doc.getElementById('nsx-sample-select')!.value, 'fsm-uart');
    assert.equal(verifyCalls, 0);
  });

  it('invalidates in-flight Verify results on project switch and guards engine status across double-Verify & Cancel (#7, #9)', async () => {
    const doc = new FakeDocument();
    const harness = createFakeMonacoHarness();
    const win = createFakeWindow('#sample=counter');
    const verifyDeferreds: Array<Deferred< Awaited<ReturnType< ReturnType<typeof createStubCoordinator>['runVerify'] >> >> = [];

    const app = new NsxStudioApp(
      doc as unknown as Document,
      harness.monacoApi,
      {
        windowTarget: win,
        mountVisual: noopMountVisual,
        coordinator: createStubCoordinator({
          runVerify: () => {
            const d = createDeferred<Awaited<ReturnType<ReturnType<typeof createStubCoordinator>['runVerify']>>>();
            verifyDeferreds.push(d);
            return d.promise;
          },
        }),
      },
    );
    await app.start();

    // Click Verify #1, then immediately Verify #2.
    const p1 = app.handleVerifyClick();
    const p2 = app.handleVerifyClick();
    assert.equal(verifyDeferreds.length, 2);

    // #1 rejects with AbortError: engine must stay 'running' with Cancel visible for #2!
    verifyDeferreds[0]!.reject(new NsxCancelledError());
    await p1;
    assert.equal(
      doc.getElementById('nsx-engine-state')!.getAttribute('data-state'),
      'running',
    );
    assert.equal(doc.getElementById('nsx-btn-cancel')!.hidden, false);

    // User clicks Cancel on #2: preserves 'Verification cancelled' label.
    doc.getElementById('nsx-btn-cancel')!.click();
    verifyDeferreds[1]!.reject(new NsxCancelledError());
    await p2;
    assert.equal(
      doc.getElementById('nsx-engine-state')!.textContent,
      'Verification cancelled',
    );
    assert.equal(doc.getElementById('nsx-btn-cancel')!.hidden, true);

    // Start Verify #3 on Counter, then switch sample to fsm-uart before #3 resolves!
    const p3 = app.handleVerifyClick();
    const sampleSel = doc.getElementById('nsx-sample-select')!;
    sampleSel.value = 'fsm-uart';
    sampleSel.dispatch('change');
    await flushMicrotasks();

    verifyDeferreds[2]!.resolve({
      ok: true,
      passed: false,
      selectedModule: 'Counter',
      overallStatus: 'VIOLATED',
      violationCycle: 2,
      report: null,
      vcd: '',
      waveform: { module: 'Counter', signals: [] },
      diagnostics: [],
      errorMessage: '',
    });
    await p3;
    assert.equal(doc.getElementById('nsx-verify-badge')!.textContent, 'IDLE');
  });

  it('waits for current workspace analysis before picking simulation top and guards Format & drawer QuickFix versions (#8, #10, #11)', async () => {
    const doc = new FakeDocument();
    const harness = createFakeMonacoHarness();
    const win = createFakeWindow('#sample=counter');
    let uartRefreshDeferred: Deferred<ReturnType<typeof makeLiveBundle>> | null =
      null;
    const simulatedTops: string[] = [];
    const formatDeferred = createDeferred<string>();

    const app = new NsxStudioApp(
      doc as unknown as Document,
      harness.monacoApi,
      {
        windowTarget: win,
        mountVisual: noopMountVisual,
        coordinator: createStubCoordinator({
          runLiveWorkspaceRefresh: (_files, top) => {
            if (top === 'Counter') {
              return Promise.resolve(
                makeLiveBundle(
                  'Counter',
                  [
                    {
                      name: 'Counter',
                      file: 'src/Counter.nsx',
                      line: 1,
                      column: 1,
                      is_interface: false,
                      is_simulation: false,
                      has_parse_error: false,
                      ports: [],
                      states: [],
                    },
                    {
                      name: 'TbCounter',
                      file: 'sim/TbCounter.nsx',
                      line: 1,
                      column: 1,
                      is_interface: false,
                      is_simulation: true,
                      has_parse_error: false,
                      ports: [],
                      states: [],
                    },
                  ],
                  [
                    {
                      severity: 'error',
                      code: 'E2001',
                      stage: 'parse',
                      spec_id: 'NSX-1.1-001',
                      req_id: 'NSX-1.1-001',
                      file: 'src/Counter.nsx',
                      line: 1,
                      column: 1,
                      end_line: 1,
                      end_column: 2,
                      message: 'expected ;',
                      reason: 'expected ;',
                      fixits: [
                        {
                          file: 'src/Counter.nsx',
                          line: 1,
                          column: 1,
                          end_line: 1,
                          end_column: 1,
                          replacement: '// stale\n',
                          message: 'Insert ;',
                          description: 'Insert ;',
                        },
                      ],
                    },
                  ],
                ),
              );
            }
            uartRefreshDeferred = createDeferred();
            return uartRefreshDeferred.promise;
          },
          analyzeModules: async (_files, top) =>
            makeEmptyAnalysis([
              {
                name: top,
                file: 'src/UartTx.nsx',
                line: 1,
                column: 1,
                is_interface: false,
                is_simulation: false,
                has_parse_error: false,
                ports: [],
                states: [],
              },
              {
                name: 'TbUartTx',
                file: 'sim/TbUartTx.nsx',
                line: 1,
                column: 1,
                is_interface: false,
                is_simulation: true,
                has_parse_error: false,
                ports: [],
                states: [],
              },
            ]),
          runSimulate: async (_files, simTop) => {
            simulatedTops.push(simTop);
            return createStubCoordinator().runSimulate(_files, simTop, 30);
          },
          formatSource: () => formatDeferred.promise,
        }),
      },
    );
    await app.start();

    // Edit active model before clicking Format vs during Format:
    const counterModel = harness.monacoApi.editor.getModel(
      harness.monacoApi.Uri.parse('inmemory://studio/src/Counter.nsx'),
    )!;
    const formatPromise = app.handleFormatClick();
    counterModel.setValue('// user edit while formatter in flight\n');
    formatDeferred.resolve('// outdated formatter output\n');
    await formatPromise;
    assert.equal(
      counterModel.getValue(),
      '// user edit while formatter in flight\n',
    );

    // Clicking the drawer QuickFix button computed before the user edit must be rejected!
    const fixBtns = doc
      .getElementById('nsx-panel-diagnostics')!
      .findAll((el) => el.getAttribute('data-testid') === 'btn-apply-fixit');
    assert.equal(fixBtns.length, 1);
    fixBtns[0]!.click();
    assert.equal(
      counterModel.getValue(),
      '// user edit while formatter in flight\n',
    );

    // Switch from Counter to fsm-uart and IMMEDIATELY click Simulate before uartRefreshDeferred finishes!
    const sampleSel = doc.getElementById('nsx-sample-select')!;
    sampleSel.value = 'fsm-uart';
    sampleSel.dispatch('change');
    const simPromise = app.handleSimulateClick();
    uartRefreshDeferred!.resolve(
      makeLiveBundle('UartTx', [
        {
          name: 'UartTx',
          file: 'src/UartTx.nsx',
          line: 1,
          column: 1,
          is_interface: false,
          is_simulation: false,
          has_parse_error: false,
          ports: [],
          states: [],
        },
        {
          name: 'TbUartTx',
          file: 'sim/TbUartTx.nsx',
          line: 1,
          column: 1,
          is_interface: false,
          is_simulation: true,
          has_parse_error: false,
          ports: [],
          states: [],
        },
      ]),
    );
    await simPromise;
    assert.deepEqual(simulatedTops, ['TbUartTx']);
  });
});

describe('NSX Monarch tokenizer keyword parity', () => {
  it('matches 100% of specs/reserved-words.csv (271 words) and 16 built-ins', () => {
    const csvPath = resolve(repoRoot, 'specs', 'reserved-words.csv');
    const lines = readFileSync(csvPath, 'utf8')
      .split(/\r?\n/)
      .map((ln) => ln.trim())
      .filter(Boolean);
    const specWords = new Set(
      lines.slice(1).map((ln) => ln.split(',', 1)[0]!.trim()),
    );
    assert.equal(specWords.size, 271);

    const monarchWords = new Set(NSX_ALL_SPEC_RESERVED_WORDS);
    const missing = [...specWords].filter((w) => !monarchWords.has(w));
    const unexpected = [...monarchWords].filter((w) => !specWords.has(w));
    assert.deepEqual(
      missing,
      [],
      `Missing reserved words: ${missing.join(', ')}`,
    );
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
  assert.equal(
    analyzeRes.ok,
    true,
    `[${sample.id}] analyze failed: ${analyzeRes.errorMessage}`,
  );
  assert.equal(
    analyzeRes.diagnostics.length,
    0,
    `[${sample.id}] expected zero diagnostics`,
  );

  const svRes = engine.emitDebugSv(sample.files, { top: sample.top });
  assert.equal(
    svRes.ok,
    true,
    `[${sample.id}] emitDebugSv failed: ${svRes.errorMessage}`,
  );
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
  assert.equal(
    verifyRes.ok,
    true,
    `[${sample.id}] verify engine error: ${verifyRes.errorMessage}`,
  );

  if (sample.expectVerifyStatus === 'VIOLATED') {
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
  assert.equal(
    simRes.ok,
    true,
    `[${sample.id}] sim failed: ${simRes.errorMessage}`,
  );
  assert.equal(simRes.passed, true, `[${sample.id}] sim did not pass`);
  assert.equal(
    simRes.stopReason,
    'finish',
    `[${sample.id}] expected _finish()`,
  );
  assert.ok(
    simRes.stdout.trim().length > 0,
    `[${sample.id}] expected _display stdout`,
  );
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
    assert.ok(
      candidates.some((c) => c.label === 'Counter' && c.category === 'module'),
    );
    assert.ok(
      candidates.some((c) => c.label === 'acc' && c.category === 'symbol'),
    );
    assert.ok(
      candidates.some(
        (c) => c.label === '_display' && c.category === 'builtin',
      ),
    );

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

describe('Review regression guards: prove payload, autorun diagram, locale/hash sync, and tutorial preservation (H-5, H-6, M-1, M-2, L-2)', () => {
  it('round-trips prove: true and &lang= hash params, resets custom workspace verify controls, and runs autorun diagram in full diagram mode', async () => {
    const payload = await encodeProjectPayload({
      v: 1,
      title: 'Proved Demo',
      top: 'Top',
      activeFile: 'src/Top.nsx',
      autorun: 'diagram',
      prove: true,
      files: [{ path: 'src/Top.nsx', content: 'declare Top { input a; output y; }\nmodule Top { y = a; }\n' }],
    });
    const parsed = await parseStudioLocationHash(`#project=${payload}&lang=en`);
    assert.equal(parsed.kind, 'project');
    if (parsed.kind === 'project') {
      assert.equal(parsed.project.prove, true);
      assert.equal(parsed.locale, 'en');
    }

    const doc = new FakeDocument();
    const harness = createFakeMonacoHarness();
    const win = createFakeWindow(`#project=${payload}&lang=en`);
    const app = new NsxStudioApp(doc as unknown as Document, harness.monacoApi, {
      coordinator: createStubCoordinator(),
      windowTarget: win,
      mountVisual: noopMountVisual,
    });
    await app.start();
    await flushMicrotasks();

    assert.equal(doc.getElementById('nsx-verify-prove')?.checked, true);
    assert.equal(doc.getElementById('nsx-right-content')?.getAttribute('data-view-mode'), 'diagram');
    assert.equal(doc.documentElement.lang, 'en');
    assert.equal(doc.getElementById('nsx-tutorial-bar')?.hidden, true);
  });

  it('hides tutorial bar for out-of-order #autorun=verify&sample=counter and preserves step index across ? Guide toggles', async () => {
    const doc = new FakeDocument();
    const harness = createFakeMonacoHarness();
    const win = createFakeWindow('#autorun=verify&sample=counter');
    const app = new NsxStudioApp(doc as unknown as Document, harness.monacoApi, {
      coordinator: createStubCoordinator(),
      windowTarget: win,
      mountVisual: noopMountVisual,
    });
    await app.start();
    await flushMicrotasks();

    assert.equal(doc.getElementById('nsx-tutorial-bar')?.hidden, true);

    // Toggle Guide open -> advance to step 2 -> toggle closed -> toggle open -> stays on step 2
    doc.getElementById('nsx-btn-tutorial-toggle')?.click();
    assert.equal(doc.getElementById('nsx-tutorial-bar')?.hidden, false);
    doc.getElementById('nsx-btn-tutorial-next')?.click();
    assert.ok(doc.getElementById('nsx-tutorial-step-badge')?.textContent.includes('2 / 6'));
    doc.getElementById('nsx-btn-tutorial-toggle')?.click();
    assert.equal(doc.getElementById('nsx-tutorial-bar')?.hidden, true);
    doc.getElementById('nsx-btn-tutorial-toggle')?.click();
    assert.equal(doc.getElementById('nsx-tutorial-bar')?.hidden, false);
    assert.ok(doc.getElementById('nsx-tutorial-step-badge')?.textContent.includes('2 / 6'));
  });

  it('round-trips edition: 1.1 in #project payloads, forwards setEdition to coordinator, and preserves edition on Share', async () => {
    const payload = await encodeProjectPayload({
      v: 1,
      title: 'Modern NSX Demo',
      top: 'Top11',
      activeFile: 'src/Top11.nsx',
      edition: '1.1',
      prove: true,
      files: [
        {
          path: 'src/Top11.nsx',
          content:
            'declare Top11 { input bit<4> a; output bit<4> y; }\nmodule Top11 { y = a; }\n',
        },
      ],
    });
    const parsed = await parseStudioLocationHash(`#project=${payload}`);
    assert.equal(parsed.kind, 'project');
    if (parsed.kind === 'project') {
      assert.equal(parsed.project.edition, '1.1');
    }

    const observedEditions: Array<'1.0' | '1.1'> = [];
    const baseCoord = createStubCoordinator();
    const coord = {
      ...baseCoord,
      setEdition(ed: '1.0' | '1.1') {
        observedEditions.push(ed);
      },
    };
    const doc = new FakeDocument();
    const harness = createFakeMonacoHarness();
    const win = createFakeWindow(`#project=${payload}`);
    const app = new NsxStudioApp(doc as unknown as Document, harness.monacoApi, {
      coordinator: coord,
      windowTarget: win,
      mountVisual: noopMountVisual,
    });
    await app.start();
    await flushMicrotasks();

    assert.deepEqual(observedEditions, ['1.1']);
    await app.handleShareClick();
    const reshared = await parseStudioLocationHash(win.location.hash);
    assert.equal(reshared.kind, 'project');
    if (reshared.kind === 'project') {
      assert.equal(reshared.project.edition, '1.1');
    }
  });
});
