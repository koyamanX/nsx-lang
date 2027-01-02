// SPDX-License-Identifier: Apache-2.0
import assert from 'node:assert/strict';
import { existsSync, readFileSync, statSync } from 'node:fs';
import { createServer, type IncomingMessage, type Server, type ServerResponse } from 'node:http';
import type { AddressInfo } from 'node:net';
import { dirname, extname, normalize, resolve } from 'node:path';
import { after, before, describe, it } from 'node:test';
import { fileURLToPath } from 'node:url';

import { chromium, type Browser, type Page } from 'playwright';
import {
  decodeProjectPayload,
  formatProjectHash,
} from '../src/urlCodec.js';

const hereDir = dirname(fileURLToPath(import.meta.url));
// dist-test/e2e -> pkgRoot is ../..
const webRoot = resolve(hereDir, '..', '..');
const distDir = resolve(webRoot, 'dist');

const MIME_TYPES: Record<string, string> = {
  '.html': 'text/html; charset=utf-8',
  '.js': 'text/javascript; charset=utf-8',
  '.css': 'text/css; charset=utf-8',
  '.wasm': 'application/wasm',
  '.ttf': 'font/ttf',
  '.json': 'application/json; charset=utf-8',
  '.svg': 'image/svg+xml',
  '.md': 'text/markdown; charset=utf-8',
};

function resolveChromiumExecutablePath(): string | undefined {
  const envPath = process.env['PLAYWRIGHT_EXECUTABLE_PATH']?.trim();
  if (envPath && existsSync(envPath)) {
    return envPath;
  }
  const managedPath = chromium.executablePath();
  if (managedPath && existsSync(managedPath)) {
    return undefined;
  }
  const systemFallbacks = [
    '/usr/bin/google-chrome',
    '/usr/bin/google-chrome-stable',
    '/usr/bin/chromium',
    '/usr/bin/chromium-browser',
  ];
  return systemFallbacks.find((candidate) => existsSync(candidate));
}

function serveStaticDistRequest(req: IncomingMessage, res: ServerResponse): void {
  const rawUrl = req.url ?? '/';
  const pathname = decodeURIComponent(rawUrl.split(/[?#]/, 1)[0] ?? '/');
  const subpathPrefix = '/nsx-lang/studio/';
  let relPath = pathname.startsWith(subpathPrefix)
    ? pathname.slice(subpathPrefix.length)
    : pathname.replace(/^\/+/, '');
  if (!relPath || relPath.endsWith('/')) {
    relPath = `${relPath}index.html`;
  }
  const resolved = resolve(distDir, normalize(relPath));
  if (!resolved.startsWith(distDir) || !existsSync(resolved) || !statSync(resolved).isFile()) {
    res.writeHead(404, { 'Content-Type': 'text/plain; charset=utf-8' });
    res.end('Not Found');
    return;
  }
  const mime = MIME_TYPES[extname(resolved).toLowerCase()] ?? 'application/octet-stream';
  const body = readFileSync(resolved);
  res.writeHead(200, {
    'Content-Type': mime,
    'Cache-Control': 'no-cache',
  });
  res.end(body);
}

async function startEphemeralServer(): Promise<{ server: Server; baseUrl: string }> {
  const server = createServer(serveStaticDistRequest);
  await new Promise<void>((resolveListen, rejectListen) => {
    server.once('error', rejectListen);
    server.listen(0, '127.0.0.1', () => resolveListen());
  });
  const addr = server.address() as AddressInfo;
  return { server, baseUrl: `http://127.0.0.1:${addr.port}` };
}

interface PageTelemetry {
  externalRequests: string[];
  pageErrors: string[];
}

function attachOfflineAndErrorGuards(page: Page, allowedOrigin: string): PageTelemetry {
  const telemetry: PageTelemetry = {
    externalRequests: [],
    pageErrors: [],
  };
  page.on('request', (req) => {
    const url = req.url();
    const isAllowed =
      url.startsWith(`${allowedOrigin}/`) ||
      url === allowedOrigin ||
      url.startsWith('blob:') ||
      url.startsWith('data:');
    if (!isAllowed) {
      telemetry.externalRequests.push(url);
    }
  });
  page.on('pageerror', (err) => {
    telemetry.pageErrors.push(err.stack ?? err.message);
  });
  return telemetry;
}

describe('NSX Web Studio 1.0 Serverless Playwright E2E', () => {
  let server: Server;
  let baseUrl = '';
  let browser: Browser;

  before(async () => {
    const started = await startEphemeralServer();
    server = started.server;
    baseUrl = started.baseUrl;
    const executablePath = resolveChromiumExecutablePath();
    browser = await chromium.launch({
      headless: true,
      ...(executablePath ? { executablePath } : {}),
      args: ['--no-sandbox', '--disable-setuid-sandbox', '--disable-dev-shm-usage'],
    });
  });

  after(async () => {
    await browser?.close();
    await new Promise<void>((r) => server?.close(() => r()));
  });

  it('boots 100% offline, renders Monaco + Diagram SVG + -O0 SV, runs SMT Verify & 4-state Sim, and cross-probes 3 ways', async () => {
    const context = await browser.newContext({ viewport: { width: 1440, height: 900 } });
    const page = await context.newPage();
    const telemetry = attachOfflineAndErrorGuards(page, baseUrl);

    try {
      await page.goto(`${baseUrl}/`, { waitUntil: 'domcontentloaded' });
      await page.locator('[data-testid="engine-state"][data-state="ready"]').waitFor({
        timeout: 30000,
      });

      // 1. Default sample renders Monaco + Activity Flowchart SVG (no Split View tab) + -O0 SystemVerilog preview
      await page.locator('[data-testid="monaco-editor"] .monaco-editor').waitFor();
      assert.equal(await page.locator('[data-testid="tab-split-view"]').count(), 0);
      assert.equal(await page.locator('#nsx-right-content').getAttribute('data-view-mode'), 'diagram');
      await page.locator('[data-nsx-pane="diagram"] svg[data-diagram-kind="activity"] [data-node-kind="activity_decision"]').first().waitFor();
      await page.locator('[data-nsx-pane="diagram"] svg[data-diagram-kind="activity"] [data-node-kind="activity_fork"]').first().waitFor();
      await page.locator('[data-nsx-pane="diagram"] svg[data-diagram-kind="activity"] [data-node-kind="activity_reg"]').first().waitFor();
      await page.click('[data-testid="tab-sv-preview"]');
      await page.waitForFunction(() => {
        const svStatus = document.querySelector('[data-testid="sv-status"]')?.textContent ?? '';
        const svLines = (
          document.querySelector('[data-testid="sv-editor"]')?.textContent ?? ''
        ).replace(/\u00a0/g, ' ');
        return svStatus.includes('module Counter') && svLines.includes('module Counter');
      });

      // 2. Select smt-conflict and click Verify (SMT) -> VIOLATED + counterexample waveform
      await page.selectOption('[data-testid="sample-select"]', 'smt-conflict');
      await page.waitForFunction(() => {
        const topSel = document.querySelector<HTMLSelectElement>('[data-testid="top-select"]');
        return topSel?.value === 'ConflictArbiter';
      });
      await page.click('[data-testid="btn-verify"]');
      await page.waitForFunction(() => {
        const badge = document.querySelector('[data-testid="verify-verdict-badge"]');
        return badge?.textContent?.trim() === 'VIOLATED';
      });
      const verifyText = await page.locator('[data-testid="panel-verify"]').textContent();
      assert.ok(verifyText?.includes('NSX-3.2-018'), `Expected NSX-3.2-018 in ${verifyText}`);
      await page.locator('[data-nsx-pane="waveform"] svg [data-signal-id]').first().waitFor();
      const violationLines = await page.locator('[data-nsx-pane="waveform"] svg .nsx-wave-violation-line').count();
      assert.ok(violationLines >= 1, 'Expected red violation cycle marker in counterexample waveform');

      // 3. Select fsm-uart, inspect SV enum, and click Simulate -> _display console + FSM enum state labels
      await page.selectOption('[data-testid="sample-select"]', 'fsm-uart');
      await page.click('[data-testid="tab-sv-preview"]');
      await page.waitForFunction(() => {
        const svLines = (
          document.querySelector('[data-testid="sv-editor"]')?.textContent ?? ''
        ).replace(/\u00a0/g, ' ');
        return svLines.includes('typedef enum logic');
      });
      await page.click('[data-testid="btn-simulate"]');
      await page.waitForFunction(() => {
        const badge = document.querySelector('[data-testid="sim-status-badge"]');
        return badge?.textContent?.trim() === 'PASSED';
      });
      const stdoutText = await page.locator('[data-testid="sim-stdout"]').textContent();
      assert.ok(
        stdoutText?.includes('UART 8N1 byte 0xA5 complete'),
        `Expected _display output, got: ${stdoutText}`,
      );
      const waveSvgText = await page.locator('[data-nsx-pane="waveform"] svg').textContent();
      assert.ok(waveSvgText?.includes('TX_IDLE'), 'Expected TX_IDLE enum state in waveform');
      assert.ok(waveSvgText?.includes('TX_START'), 'Expected TX_START enum state in waveform');
      assert.ok(waveSvgText?.includes('TX_DATA'), 'Expected TX_DATA enum state in waveform');

      // 4. 3-way cross-probe: switch to Diagram & Wave ('visual'), select FSM diagram, click TX_START node & FSM waveform row
      await page.click('[data-testid="tab-visual"]');
      await page.click('[data-toolbar-action="set-kind"][data-diagram-kind="fsm"]');
      const txStartNode = page
        .locator('[data-nsx-pane="diagram"] svg [data-node-id]')
        .filter({ hasText: 'TX_START' })
        .first();
      await txStartNode.click();
      await page.waitForFunction(() => {
        const highlightedNodes = document.querySelectorAll(
          '[data-nsx-pane="diagram"] svg .nsx-node.nsx-highlighted',
        );
        const editorHighlight = document.querySelectorAll('.nsx-crossprobe-line-highlight');
        return highlightedNodes.length >= 1 && editorHighlight.length >= 1;
      });

      const fsmWaveRow = page
        .locator('[data-nsx-pane="waveform"] svg [data-signal-id="sig:FSM"] .nsx-wave-sig-name')
        .first();
      await fsmWaveRow.click();
      await page.waitForFunction(() => {
        const highlightedWave = document.querySelectorAll(
          '[data-nsx-pane="waveform"] svg .nsx-wave-row.nsx-highlighted',
        );
        const status = document.querySelector('[data-testid="crossprobe-status"]')?.textContent ?? '';
        return highlightedWave.length >= 1 && status.includes('FSM');
      });

      assert.deepEqual(telemetry.externalRequests, [], 'Expected ZERO external network requests');
      assert.deepEqual(telemetry.pageErrors, [], 'Expected ZERO uncaught page errors');
    } finally {
      await context.close();
    }
  });

  it('shares multi-file #project=... URLs and executes autorun=verify under subpath /nsx-lang/studio/', async () => {
    const context = await browser.newContext({ viewport: { width: 1440, height: 900 } });
    const page1 = await context.newPage();
    const telemetry1 = attachOfflineAndErrorGuards(page1, baseUrl);

    try {
      await page1.goto(`${baseUrl}/#sample=struct-router`, { waitUntil: 'domcontentloaded' });
      await page1.locator('[data-testid="engine-state"][data-state="ready"]').waitFor({
        timeout: 30000,
      });
      await page1.waitForFunction(() => {
        const topSel = document.querySelector<HTMLSelectElement>('[data-testid="top-select"]');
        return topSel?.value === 'PacketRouter';
      });

      // Add an extra notes/header file in multi-file workspace, then click Share URL
      await page1.click('[data-testid="btn-add-file"]');
      await page1.fill('[data-testid="new-file-input"]', 'include/notes.nsxh');
      await page1.click('[data-testid="btn-confirm-add-file"]');
      await page1.locator('[data-file-path="include/notes.nsxh"].nsx-active').waitFor();

      await page1.click('[data-testid="btn-share"]');
      await page1.locator('[data-testid="share-toast"]').waitFor({ state: 'visible' });
      const sharedUrl = new URL(page1.url());
      assert.ok(sharedUrl.hash.startsWith('#project='), `Expected #project= hash, got ${sharedUrl.hash}`);

      const rawPayload = sharedUrl.hash.slice('#project='.length);
      const decoded = await decodeProjectPayload(rawPayload);
      assert.equal(decoded.top, 'PacketRouter');
      assert.ok(decoded.files.some((f) => f.path === 'include/notes.nsxh'));

      // Re-encode with autorun: 'verify' (matching Track 4 docs tutorial 1-click links!)
      // and open a brand-new browser page under subpath `/nsx-lang/studio/`!
      const autorunHash = await formatProjectHash({
        ...decoded,
        autorun: 'verify',
      });

      const page2 = await context.newPage();
      const telemetry2 = attachOfflineAndErrorGuards(page2, baseUrl);
      await page2.goto(`${baseUrl}/nsx-lang/studio/${autorunHash}`, {
        waitUntil: 'domcontentloaded',
      });

      await page2.locator('[data-file-path="include/notes.nsxh"]').waitFor({ timeout: 30000 });
      await page2.waitForFunction(
        () => {
          const badge = document.querySelector('[data-testid="verify-verdict-badge"]')?.textContent?.trim();
          return badge === 'SAFE' || badge === 'PROVED';
        },
        undefined,
        { timeout: 30000 },
      );

      assert.deepEqual(telemetry1.externalRequests, []);
      assert.deepEqual(telemetry1.pageErrors, []);
      assert.deepEqual(telemetry2.externalRequests, []);
      assert.deepEqual(telemetry2.pageErrors, []);
    } finally {
      await context.close();
    }
  });

  it('applies live compiler QuickFix (fixits) on emoji lines, renders compile ERROR in Verify drawer, and serves flat THIRD_PARTY_NOTICES.md links', async () => {
    const noticeResp = await fetch(`${baseUrl}/nsx-lang/studio/THIRD_PARTY_NOTICES.md`);
    assert.equal(noticeResp.status, 200);
    const noticeBody = await noticeResp.text();
    assert.ok(noticeBody.includes('](LICENSE.md)'));
    assert.ok(noticeBody.includes('](NOTICE.md)'));
    assert.ok(!noticeBody.includes('](../LICENSE.md)'));
    assert.ok(!noticeBody.includes('](../NOTICE.md)'));

    const context = await browser.newContext({ viewport: { width: 1440, height: 900 } });
    const page = await context.newPage();
    const telemetry = attachOfflineAndErrorGuards(page, baseUrl);

    try {
      const brokenHash = await formatProjectHash({
        v: 1,
        title: 'QuickFix & Format E2E',
        top: 'FixDemo',
        activeFile: 'src/FixDemo.nsx',
        files: [
          {
            path: 'src/FixDemo.nsx',
            content: 'declare FixDemo{input a[8];output y[8];}\nmodule FixDemo{/*😀*/ y=a}\n',
          },
        ],
      });
      await page.goto(`${baseUrl}/${brokenHash}`, { waitUntil: 'domcontentloaded' });
      await page.locator('[data-testid="engine-state"][data-state="ready"]').waitFor({
        timeout: 30000,
      });

      // Clicking Verify on syntax-broken code must report ERROR (not VIOLATED)
      await page.click('[data-testid="btn-verify"]');
      await page.waitForFunction(() => {
        const badge = document.querySelector('[data-testid="verify-verdict-badge"]');
        return badge?.textContent?.trim() === 'ERROR';
      });

      // Switch back to Diagnostics drawer and apply QuickFix after non-BMP emoji comment
      await page.click('[data-testid="drawer-tab-diagnostics"]');
      await page.locator('[data-testid="btn-apply-fixit"]').first().waitFor();
      await page.locator('[data-testid="btn-apply-fixit"]').first().click();
      await page.waitForFunction(() => {
        const count = document.querySelector('[data-testid="diag-count"]')?.textContent?.trim();
        return count === '0';
      });

      await page.click('[data-testid="btn-format"]');
      await page.waitForFunction(() => {
        const lines = (
          document.querySelector('[data-testid="monaco-editor"]')?.textContent ?? ''
        ).replace(/\u00a0/g, ' ');
        return lines.includes('y = a;');
      });

      assert.deepEqual(telemetry.externalRequests, []);
      assert.deepEqual(telemetry.pageErrors, []);
    } finally {
      await context.close();
    }
  });

  it('auto-displays How-to-Use Tutorial Guide on bare launch, supports step execution, and switches Tutorial Mode', async () => {
    const context = await browser.newContext({
      viewport: { width: 1440, height: 900 },
      locale: 'ja-JP',
    });
    const page = await context.newPage();
    const telemetry = attachOfflineAndErrorGuards(page, baseUrl);

    try {
      await page.goto(`${baseUrl}/`, { waitUntil: 'domcontentloaded' });
      await page.locator('[data-testid="engine-state"][data-state="ready"]').waitFor({
        timeout: 30000,
      });

      // 1. Bare launch opens How-to-Use Quickstart Tour automatically in JA (6 steps)
      const tutorialBar = page.locator('[data-testid="tutorial-bar"]');
      await tutorialBar.waitFor({ state: 'visible' });
      const stepBadge = await page.locator('[data-testid="tutorial-step-badge"]').textContent();
      assert.ok(stepBadge?.includes('1 / 6'), `Expected step 1 / 6, got: ${stepBadge}`);
      assert.equal(await page.locator('#nsx-right-content').getAttribute('data-view-mode'), 'diagram');

      // 2. Step 2 automatically transitions right view to -O0 SystemVerilog ('sv')
      await page.click('[data-testid="btn-tutorial-next"]');
      const step2Badge = await page.locator('[data-testid="tutorial-step-badge"]').textContent();
      assert.ok(step2Badge?.includes('2 / 6'), `Expected step 2 / 6, got: ${step2Badge}`);
      assert.equal(await page.locator('#nsx-right-content').getAttribute('data-view-mode'), 'sv');

      // 3. While viewing 'sv', running Simulate automatically transitions to 'waveform' view!
      await page.click('[data-testid="btn-simulate"]');
      await page.waitForFunction(() => {
        const badge = document.querySelector('[data-testid="sim-status-badge"]');
        return badge?.textContent?.trim() === 'PASSED';
      });
      assert.equal(await page.locator('#nsx-right-content').getAttribute('data-view-mode'), 'waveform');

      // 4. Step 3 explains SMT formal verification and runs unbounded proof (PROVED)
      await page.click('[data-testid="btn-tutorial-next"]');
      const step3Badge = await page.locator('[data-testid="tutorial-step-badge"]').textContent();
      assert.ok(step3Badge?.includes('3 / 6'), `Expected step 3 / 6, got: ${step3Badge}`);
      await page.click('[data-testid="btn-tutorial-action"]');
      await page.waitForFunction(() => {
        const badge = document.querySelector('[data-testid="verify-verdict-badge"]');
        return badge?.textContent?.trim() === 'PROVED';
      });

      // 5. Switch Tutorial Mode to NSX Basics Hands-On (6 lessons starting with Lesson 0 Hello World) and jump to FSM LED
      await page.selectOption('[data-testid="tutorial-mode-select"]', 'nsx-basics');
      const basicsBadge = await page.locator('[data-testid="tutorial-step-badge"]').textContent();
      assert.ok(basicsBadge?.includes('1 / 6'), `Expected lesson 1 / 6, got: ${basicsBadge}`);
      await page.waitForFunction(() => {
        const sampleSel = document.querySelector<HTMLSelectElement>('[data-testid="sample-select"]');
        return sampleSel?.value === 'hello-blink';
      });
      assert.equal(await page.locator('#nsx-right-content').getAttribute('data-view-mode'), 'diagram');
      await page.click('[data-testid="tutorial-step-dot-4"]');
      await page.waitForFunction(() => {
        const sampleSel = document.querySelector<HTMLSelectElement>('[data-testid="sample-select"]');
        return sampleSel?.value === 'led-mode-fsm';
      });

      // 6. Close tutorial guide -> switches mode to 'off'
      await page.click('[data-testid="btn-tutorial-close"]');
      assert.equal(await tutorialBar.isHidden(), true);

      assert.deepEqual(telemetry.externalRequests, []);
      assert.deepEqual(telemetry.pageErrors, []);
    } finally {
      await context.close();
    }
  });
});
