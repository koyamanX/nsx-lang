// SPDX-License-Identifier: Apache-2.0
import { readFileSync } from 'node:fs';
import { dirname, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import { defineConfig, type LanguageInput } from 'vitepress';
import {
  buildAutoLocaleHeadScript,
  buildLocalesConfig,
  buildSearchLocales,
  formatMajorMinorTitle,
  isAtLeastV1_1,
} from './locales.js';
import { installStudioMarkdownPlugin } from './studioCodec.js';

const hereDir = dirname(fileURLToPath(import.meta.url));
const docsDir = resolve(hereDir, '..');
const repoRoot = resolve(docsDir, '..');

const repoVersionRaw = readFileSync(resolve(repoRoot, 'VERSION'), 'utf8').trim();
const docVersionRaw =
  (process.env.NSX_DOC_VERSION ?? '').trim() || repoVersionRaw;
const showV1_1Docs = isAtLeastV1_1(docVersionRaw);

const nsxGrammarRaw = JSON.parse(
  readFileSync(
    resolve(repoRoot, 'editors/vscode/syntaxes/nsx.tmLanguage.json'),
    'utf8',
  ),
) as Record<string, unknown>;

const nsxLanguage: LanguageInput = {
  ...(nsxGrammarRaw as object),
  name: 'nsx',
  aliases: ['nsl'],
} as LanguageInput;

function normalizePagesBase(raw: string | undefined): string {
  const trimmed = (raw ?? '').trim();
  if (!trimmed || trimmed === '/') {
    return '/';
  }
  const withLeading = trimmed.startsWith('/') ? trimmed : `/${trimmed}`;
  return withLeading.endsWith('/') ? withLeading : `${withLeading}/`;
}

const pagesBase = normalizePagesBase(process.env.NSX_PAGES_BASE);

const studioBaseUrl =
  process.env.NSX_STUDIO_URL ??
  process.env.VITE_NSX_STUDIO_URL ??
  './studio/';

export default defineConfig({
  base: pagesBase,
  title: formatMajorMinorTitle(docVersionRaw),
  ignoreDeadLinks: false,
  cleanUrls: false,
  srcExclude: showV1_1Docs
    ? ['**/stdlib/**']
    : [
        '**/tutorial/modern-nsx/**',
        '**/tutorial/riscv/**',
        '**/patterns/**',
        '**/stdlib/**',
        '**/reference/09-modern-nsx.md',
      ],
  head: [
    ['link', { rel: 'icon', type: 'image/svg+xml', href: `${pagesBase}favicon.svg` }],
    ['script', {}, buildAutoLocaleHeadScript(pagesBase)],
  ],
  locales: buildLocalesConfig(docVersionRaw, process.env.NSX_DOC_VERSIONS),
  vite: {
    define: {
      __NSX_DEFAULT_STUDIO_URL__: JSON.stringify(studioBaseUrl),
      __NSX_SHOW_V1_1_DOCS__: JSON.stringify(showV1_1Docs),
    },
  },
  markdown: {
    languages: [nsxLanguage],
    config(md) {
      installStudioMarkdownPlugin(md, docsDir);
    },
  },
  themeConfig: {
    logo: '/favicon.svg',
    socialLinks: [
      {
        icon: 'github',
        link: 'https://github.com/nsx-lang/nsx-lang',
        ariaLabel: 'GitHub Repository',
      },
    ],
    search: {
      provider: 'local',
      options: {
        locales: buildSearchLocales(),
      },
    },
  },
});
