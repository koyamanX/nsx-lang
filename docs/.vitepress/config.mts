// SPDX-License-Identifier: Apache-2.0
import { readFileSync } from 'node:fs';
import { dirname, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import { defineConfig, type LanguageInput } from 'vitepress';
import { installStudioMarkdownPlugin } from './studioCodec.js';

const hereDir = dirname(fileURLToPath(import.meta.url));
const docsDir = resolve(hereDir, '..');
const repoRoot = resolve(docsDir, '..');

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
  lang: 'ja-JP',
  title: 'NSX 1.0',
  description:
    '形式検証ファースト・ハードウェア記述言語 NSX 公式ドキュメント & Web Studio インタラクティブ・チュートリアル',
  ignoreDeadLinks: false,
  cleanUrls: false,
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
    siteTitle: 'NSX 1.0 ドキュメント',
    nav: [
      { text: 'ホーム', link: '/' },
      {
        text: 'チュートリアル',
        link: '/tutorial/01-gates-and-combinational',
        activeMatch: '/tutorial/',
      },
      {
        text: 'デザインパターン',
        link: '/patterns/ready-valid-pipelines',
        activeMatch: '/patterns/',
      },
      {
        text: 'リファレンス',
        link: '/reference/language-spec',
        activeMatch: '/reference/',
      },
    ],
    sidebar: [
      {
        text: 'はじめに',
        items: [{ text: 'NSX 1.0 概要・クイックスタート', link: '/' }],
      },
      {
        text: '段階的チュートリアル',
        items: [
          {
            text: '1. 組み合わせ回路と alt / any',
            link: '/tutorial/01-gates-and-combinational',
          },
          {
            text: '2. レジスタ・パイプラインと制御端子',
            link: '/tutorial/02-registers-and-pipelines',
          },
          {
            text: '3. 状態機械（FSM）と波形可視化',
            link: '/tutorial/03-state-machines',
          },
          {
            text: '4. 手続き（proc）と逐次動作（seq）',
            link: '/tutorial/04-proc-and-seq',
          },
          {
            text: '5. SMT 形式検証と競合バグ検出',
            link: '/tutorial/05-formal-verification',
          },
          {
            text: '6. 標準ライブラリ連携（UART + FIFO）',
            link: '/tutorial/06-stdlib-uart-fifo',
          },
        ],
      },
      {
        text: 'デザインパターン集',
        items: [
          {
            text: 'Ready/Valid パイプラインと Skid Buffer',
            link: '/patterns/ready-valid-pipelines',
          },
          {
            text: '競合フリー設計（Verify & Lint 完全準拠）',
            link: '/patterns/conflict-free-design',
          },
          {
            text: '構造体・階層設計と -O0 デバッグ観測性',
            link: '/patterns/structs-and-hierarchy',
          },
        ],
      },
      {
        text: 'リファレンス & 移行ガイド',
        items: [
          { text: '言語仕様ガイド', link: '/reference/language-spec' },
          {
            text: 'CLI・LSP・nsx.toml マニフェスト',
            link: '/reference/cli-and-manifest',
          },
          {
            text: 'NSL 移行ガイド & --compat=nsl',
            link: '/reference/nsl-migration',
          },
          {
            text: '標準コア IP ライブラリ（nsx-std 1.0）',
            link: '/reference/stdlib',
          },
          {
            text: 'エディタ統合 & AI エージェント MCP',
            link: '/reference/editors-and-mcp',
          },
        ],
      },
    ],
    search: {
      provider: 'local',
      options: {
        translations: {
          button: {
            buttonText: 'ドキュメントを検索',
            buttonAriaLabel: 'ドキュメントを検索',
          },
          modal: {
            noResultsText: '該当する結果が見つかりませんでした',
            resetButtonTitle: '検索条件をクリア',
            footer: {
              selectText: '選択',
              navigateText: '移動',
              closeText: '閉じる',
            },
          },
        },
      },
    },
    outline: {
      level: [2, 3],
      label: '目次',
    },
    docFooter: {
      prev: '前のページ',
      next: '次のページ',
    },
    returnToTopLabel: 'ページ先頭へ戻る',
    sidebarMenuLabel: 'メニュー',
    darkModeSwitchLabel: 'テーマ切替',
    footer: {
      message:
        'Apache License 2.0 に基づき公開（独立実装に関する通知は NOTICE.md を参照）',
      copyright: 'nsx-lang contributors',
    },
  },
});
