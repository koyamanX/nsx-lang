// SPDX-License-Identifier: Apache-2.0
import { readFileSync } from 'node:fs';
import { dirname, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import { defineConfig, type LanguageInput } from 'vitepress';
import {
  buildAutoLocaleHeadScript,
  buildLocalesConfig,
  buildSearchLocales,
} from './locales.js';
import { installStudioMarkdownPlugin } from './studioCodec.js';

const hereDir = dirname(fileURLToPath(import.meta.url));
const docsDir = resolve(hereDir, '..');
const repoRoot = resolve(docsDir, '..');

const repoVersionRaw = readFileSync(resolve(repoRoot, 'VERSION'), 'utf8').trim();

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
  title: 'NSX 1.0',
  ignoreDeadLinks: false,
  cleanUrls: false,
  head: [['script', {}, buildAutoLocaleHeadScript(pagesBase)]],
  locales: buildLocalesConfig(repoVersionRaw, process.env.NSX_DOC_VERSIONS),
  vite: {
    define: {
      __NSX_DEFAULT_STUDIO_URL__: JSON.stringify(studioBaseUrl),
    },
  },
  markdown: {
    languages: [nsxLanguage],
    config(md) {
      installStudioMarkdownPlugin(md, docsDir);
    },
  },
  themeConfig: {
    socialLinks: [
      {
        icon: 'github',
        link: 'https://github.com/koyamanX/nsx-lang',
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
