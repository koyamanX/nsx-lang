#!/usr/bin/env node
// SPDX-License-Identifier: Apache-2.0
import assert from 'node:assert/strict';
import { existsSync, readFileSync, statSync } from 'node:fs';
import { createServer } from 'node:http';
import { createRequire } from 'node:module';
import { dirname, extname, normalize, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

const hereDir = dirname(fileURLToPath(import.meta.url));
const repoRoot = resolve(hereDir, '..');
const requireFromWeb = createRequire(resolve(repoRoot, 'web', 'package.json'));
const { chromium } = requireFromWeb('playwright');

const MIME_TYPES = {
  '.html': 'text/html; charset=utf-8',
  '.js': 'text/javascript; charset=utf-8',
  '.css': 'text/css; charset=utf-8',
  '.wasm': 'application/wasm',
  '.ttf': 'font/ttf',
  '.woff': 'font/woff',
  '.woff2': 'font/woff2',
  '.json': 'application/json; charset=utf-8',
  '.svg': 'image/svg+xml',
  '.png': 'image/png',
  '.md': 'text/markdown; charset=utf-8',
};

function normalizeBasePath(raw) {
  const trimmed = String(raw ?? '').trim();
  if (!trimmed || trimmed === '/') {
    return '/';
  }
  const withLeading = trimmed.startsWith('/') ? trimmed : `/${trimmed}`;
  return withLeading.endsWith('/') ? withLeading : `${withLeading}/`;
}

function parseCliArgs(argv) {
  let siteDir = resolve(repoRoot, 'build-pages', '_site');
  let basePath = '/';
  for (let i = 0; i < argv.length; i += 1) {
    const arg = argv[i];
    if (arg === '--site-dir' && i + 1 < argv.length) {
      siteDir = resolve(argv[i + 1]);
      i += 1;
    } else if (arg === '--base' && i + 1 < argv.length) {
      basePath = normalizeBasePath(argv[i + 1]);
      i += 1;
    }
  }
  return { siteDir, basePath };
}

function resolveChromiumExecutablePath() {
  const envPath = process.env.PLAYWRIGHT_EXECUTABLE_PATH?.trim();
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

async function startMountedSiteServer(siteDir, basePath) {
  const server = createServer((req, res) => {
    const rawUrl = req.url ?? '/';
    const pathname = decodeURIComponent(rawUrl.split(/[?#]/, 1)[0] ?? '/');
    if (!pathname.startsWith(basePath)) {
      res.writeHead(404, { 'Content-Type': 'text/plain; charset=utf-8' });
      res.end(`Outside mounted base (${basePath}): ${pathname}`);
      return;
    }
    let relPath = pathname.slice(basePath.length);
    if (!relPath || relPath.endsWith('/')) {
      relPath = `${relPath}index.html`;
    }
    const target = resolve(siteDir, normalize(relPath));
    if (!target.startsWith(siteDir) || !existsSync(target) || !statSync(target).isFile()) {
      res.writeHead(404, { 'Content-Type': 'text/plain; charset=utf-8' });
      res.end(`Not Found: ${pathname}`);
      return;
    }
    const mime = MIME_TYPES[extname(target).toLowerCase()] ?? 'application/octet-stream';
    res.writeHead(200, {
      'Content-Type': mime,
      'Cache-Control': 'no-cache',
    });
    res.end(readFileSync(target));
  });

  await new Promise((resolveListen, rejectListen) => {
    server.once('error', rejectListen);
    server.listen(0, '127.0.0.1', () => resolveListen());
  });
  const addr = server.address();
  return { server, origin: `http://127.0.0.1:${addr.port}` };
}

function attachPageTelemetry(page, allowedOrigin, telemetry) {
  page.on('request', (req) => {
    const url = req.url();
    const ok =
      url.startsWith(`${allowedOrigin}/`) ||
      url === allowedOrigin ||
      url.startsWith('blob:') ||
      url.startsWith('data:');
    if (!ok) {
      telemetry.externalRequests.push(url);
    }
  });
  page.on('response', (resp) => {
    if (resp.status() >= 400 && !resp.url().endsWith('/favicon.ico')) {
      telemetry.httpErrors.push(`${resp.status()} ${resp.url()}`);
    }
  });
  page.on('pageerror', (err) => {
    telemetry.pageErrors.push(err.stack ?? err.message);
  });
}

async function verifyVersionGatedLinks(page, expectV1_1) {
  assert.equal(
    await page.locator('a[href*="tutorial/uart"]').count(),
    0,
    'Expected UART tutorial link to be completely removed',
  );
  assert.equal(
    await page.locator('a[href*="stdlib/"]').count(),
    0,
    'Expected unpublished stdlib link to remain hidden',
  );
  for (const needle of ['tutorial/modern-nsx/', 'tutorial/riscv', 'patterns/']) {
    const count = await page.locator(`a[href*="${needle}"]`).count();
    if (expectV1_1) {
      assert.ok(
        count > 0,
        `Expected v1.1+ section link matching ${needle} to be visible`,
      );
    } else {
      assert.equal(
        count,
        0,
        `Expected v1.1-only section link matching ${needle} to be hidden on v1.0`,
      );
    }
  }
}

async function verifyStudioLaunchFromDocsPage(context, docsPage, origin, basePath, expectedTop) {
  const studioBtn = docsPage.locator('a.nsx-studio-btn').first();
  await studioBtn.waitFor({ timeout: 15000 });
  const rawHref = await studioBtn.getAttribute('href');
  assert.ok(rawHref, 'Expected StudioLink anchor to carry href attribute');
  const resolvedUrl = new URL(rawHref, docsPage.url());
  assert.equal(resolvedUrl.pathname, `${basePath}studio/`);
  assert.ok(resolvedUrl.hash.startsWith('#project='));

  const [studioPage] = await Promise.all([
    context.waitForEvent('page'),
    studioBtn.click(),
  ]);
  try {
    await studioPage.locator('[data-testid="engine-state"][data-state="ready"]').waitFor({
      timeout: 30000,
    });
    await studioPage.locator('[data-testid="monaco-editor"] .monaco-editor').waitFor();
    await studioPage.locator('[data-nsx-pane="diagram"] svg [data-node-id]').first().waitFor();
    if (expectedTop) {
      const activeTop = await studioPage.locator('[data-testid="top-select"]').inputValue();
      assert.equal(activeTop, expectedTop);
    }
  } finally {
    await studioPage.close();
  }
}

async function main() {
  const { siteDir, basePath } = parseCliArgs(process.argv.slice(2));
  assert.ok(existsSync(resolve(siteDir, 'index.html')), `Missing ${siteDir}/index.html`);
  assert.ok(existsSync(resolve(siteDir, 'studio', 'index.html')), `Missing ${siteDir}/studio/index.html`);

  const { server, origin } = await startMountedSiteServer(siteDir, basePath);
  const executablePath = resolveChromiumExecutablePath();
  const browser = await chromium.launch({
    headless: true,
    ...(executablePath ? { executablePath } : {}),
    args: ['--no-sandbox', '--disable-setuid-sandbox', '--disable-dev-shm-usage'],
  });

  const telemetry = { externalRequests: [], httpErrors: [], pageErrors: [] };
  const context = await browser.newContext({
    viewport: { width: 1440, height: 900 },
    locale: 'ja-JP',
  });
  context.on('page', (p) => attachPageTelemetry(p, origin, telemetry));

  try {
    const docsPage = await context.newPage();
    await docsPage.goto(`${origin}${basePath}`, { waitUntil: 'networkidle' });
    assert.equal(new URL(docsPage.url()).pathname, basePath);
    const homeTitle = await docsPage.title();
    const expectV1_1 = /^NSX (?:1\.[1-9]\d*|[2-9]\d*\.\d+)/.test(homeTitle);
    assert.ok(
      /^NSX \d+\.\d+/.test(homeTitle),
      `Unexpected docs home title: ${homeTitle}`,
    );
    assert.equal(await docsPage.locator('[data-testid="cn-mt-notice"]').count(), 0);
    await verifyVersionGatedLinks(docsPage, expectV1_1);
    const jaBody = await docsPage.locator('body').innerText();
    assert.ok(jaBody.includes('nsx-design') && jaBody.includes('nsx mcp'), 'Expected AI setup instructions on JA home');

    // 1. Click StudioLink on root JA index page -> opens <base>studio/#project=...
    await verifyStudioLaunchFromDocsPage(context, docsPage, origin, basePath, 'SaturatingCounter');

    // 2. Navigate to nested tutorial page -> click StudioLink -> opens <base>studio/#project=...
    await docsPage.goto(`${origin}${basePath}tutorial/01-gates-and-combinational.html`, {
      waitUntil: 'networkidle',
    });
    await verifyStudioLaunchFromDocsPage(context, docsPage, origin, basePath, '');

    // 3. Verify browser-based auto-selection for English (en-US -> <base>en/)
    const enCtx = await browser.newContext({
      viewport: { width: 1440, height: 900 },
      locale: 'en-US',
    });
    enCtx.on('page', (p) => attachPageTelemetry(p, origin, telemetry));
    try {
      const enPage = await enCtx.newPage();
      await enPage.goto(`${origin}${basePath}`, { waitUntil: 'networkidle' });
      assert.equal(new URL(enPage.url()).pathname, `${basePath}en/`);
      assert.equal(await enPage.locator('[data-testid="cn-mt-notice"]').count(), 0);
      await verifyVersionGatedLinks(enPage, expectV1_1);
      const enBody = await enPage.locator('body').innerText();
      assert.ok(enBody.includes('nsx-design') && enBody.includes('nsx mcp'), 'Expected AI setup instructions on EN home');
    } finally {
      await enCtx.close();
    }

    // 4. Verify browser-based auto-selection for Chinese (zh-CN -> <base>zh/),
    //    CN unreviewed notice banner presence, and manual language switch back to JA.
    const zhCtx = await browser.newContext({
      viewport: { width: 1440, height: 900 },
      locale: 'zh-CN',
    });
    zhCtx.on('page', (p) => attachPageTelemetry(p, origin, telemetry));
    try {
      const zhPage = await zhCtx.newPage();
      await zhPage.goto(`${origin}${basePath}`, { waitUntil: 'networkidle' });
      assert.equal(new URL(zhPage.url()).pathname, `${basePath}zh/`);
      await zhPage.locator('[data-testid="cn-mt-notice"]').first().waitFor();
      await verifyVersionGatedLinks(zhPage, expectV1_1);
      const zhBody = await zhPage.locator('body').innerText();
      assert.ok(zhBody.includes('nsx-design') && zhBody.includes('nsx mcp'), 'Expected AI setup instructions on ZH home');

      await zhPage.locator('.VPNavBarTranslations').hover();
      await zhPage.locator('.VPNavBarTranslations a', { hasText: '日本語' }).click();
      await zhPage.waitForURL((u) => u.pathname === basePath || u.pathname === `${basePath}index.html`);
      await zhPage.reload({ waitUntil: 'networkidle' });
      const reloadedPath = new URL(zhPage.url()).pathname;
      assert.ok(reloadedPath === basePath || reloadedPath === `${basePath}index.html`);
    } finally {
      await zhCtx.close();
    }

    assert.deepEqual(telemetry.externalRequests, [], 'Expected zero external network requests');
    assert.deepEqual(telemetry.httpErrors, [], `Expected zero HTTP >= 400 responses, got: ${telemetry.httpErrors}`);
    assert.deepEqual(telemetry.pageErrors, [], `Expected zero uncaught page errors, got: ${telemetry.pageErrors}`);
    console.log(
      `[verify-pages-e2e] OK: verified unified JA/EN/CN Docs + Web Studio bundle at ${basePath} (0 external requests, 0 HTTP errors)`,
    );
  } finally {
    await context.close();
    await browser.close();
    await new Promise((r) => server.close(() => r()));
  }
}

await main();
