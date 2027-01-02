// SPDX-License-Identifier: Apache-2.0
import type { DefaultTheme, LocaleSpecificConfig } from 'vitepress';

export interface NormalizedSemver {
  major: number;
  minor: number;
  patch: number;
  prerelease: string[];
  tag: string;
}

export function parseSemverIgnoringBuild(raw: string): NormalizedSemver | null {
  const cleaned = raw.trim().replace(/^v/i, '').split('+', 1)[0] ?? '';
  const match =
    /^(\d+)\.(\d+)\.(\d+)(?:\.\d+)?(?:-([0-9A-Za-z._-]+))?$/.exec(cleaned);
  if (!match) {
    return null;
  }
  const major = Number(match[1]);
  const minor = Number(match[2]);
  const patch = Number(match[3]);
  const prerelease = match[4] ? match[4].split('.') : [];
  const core = `${major}.${minor}.${patch}`;
  const tag =
    prerelease.length > 0 ? `v${core}-${prerelease.join('.')}` : `v${core}`;
  return { major, minor, patch, prerelease, tag };
}

export function isAtLeastV1_1(raw: string): boolean {
  const parsed = parseSemverIgnoringBuild(raw);
  if (!parsed) {
    return false;
  }
  return parsed.major > 1 || (parsed.major === 1 && parsed.minor >= 1);
}

export function formatMajorMinorTitle(raw: string): string {
  const parsed = parseSemverIgnoringBuild(raw);
  return parsed ? `NSX ${parsed.major}.${parsed.minor}` : 'NSX 1.0';
}

function comparePrereleaseIdentifiers(a: string, b: string): number {
  const aNum = /^\d+$/.test(a);
  const bNum = /^\d+$/.test(b);
  if (aNum && bNum) return Number(a) - Number(b);
  if (aNum !== bNum) return aNum ? -1 : 1;
  return a < b ? -1 : a > b ? 1 : 0;
}

function compareSemverDesc(a: NormalizedSemver, b: NormalizedSemver): number {
  if (a.major !== b.major) return b.major - a.major;
  if (a.minor !== b.minor) return b.minor - a.minor;
  if (a.patch !== b.patch) return b.patch - a.patch;
  if (a.prerelease.length === 0 && b.prerelease.length === 0) return 0;
  if (a.prerelease.length === 0) return -1;
  if (b.prerelease.length === 0) return 1;
  const len = Math.min(a.prerelease.length, b.prerelease.length);
  for (let i = 0; i < len; i += 1) {
    const cmp = comparePrereleaseIdentifiers(a.prerelease[i]!, b.prerelease[i]!);
    if (cmp !== 0) return -cmp;
  }
  return b.prerelease.length - a.prerelease.length;
}

export function buildVersionSwitcherNav(
  currentRaw: string,
  extraVersionsRaw: string | undefined,
  localePrefix: string,
): DefaultTheme.NavItemWithChildren {
  const fallback: NormalizedSemver = {
    major: 1,
    minor: 0,
    patch: 0,
    prerelease: [],
    tag: 'v1.0.0',
  };
  const current = parseSemverIgnoringBuild(currentRaw) ?? fallback;
  const subPath = localePrefix === '/' ? '' : localePrefix.replace(/^\/+/, '');
  const trimmedExtra = (extraVersionsRaw ?? '').trim();
  if (!trimmedExtra) {
    const items: DefaultTheme.NavItemWithLink[] = [
      { text: current.tag, link: localePrefix },
    ];
    if (isAtLeastV1_1(current.tag)) {
      items.push({
        text: 'v1.0.0',
        link: 'https://github.com/koyamanX/nsx-lang/releases/tag/v1.0.0',
      });
    }
    return { text: current.tag, items };
  }
  const candidates = [currentRaw, ...trimmedExtra.split(',')];
  const byTag = new Map<string, NormalizedSemver>([[current.tag, current]]);
  for (const cand of candidates) {
    const parsed = parseSemverIgnoringBuild(cand);
    if (parsed && !byTag.has(parsed.tag)) {
      byTag.set(parsed.tag, parsed);
    }
  }
  const sorted = [...byTag.values()].sort(compareSemverDesc);
  const rawBase = (process.env.NSX_PAGES_BASE ?? '/').trim();
  const normalizedBase =
    !rawBase || rawBase === '/'
      ? '/'
      : `/${rawBase.replace(/^\/+|\/+$/g, '')}/`;
  const hasVersionBaseSuffix = /v\d+\.\d+\.\d+[^/]*\/$/.test(normalizedBase);
  return {
    text: current.tag,
    items: sorted.map((ver) => {
      if (ver.tag === current.tag) {
        return { text: ver.tag, link: localePrefix };
      }
      if (hasVersionBaseSuffix) {
        return {
          text: ver.tag,
          link: `../${ver.tag}/${subPath}`,
          target: '_self',
        };
      }
      return {
        text: ver.tag,
        link: `/${ver.tag}/${subPath}`,
        target: '_self',
      };
    }),
  };
}

interface LocaleTextPack {
  label: string;
  lang: string;
  prefix: '/' | '/en/' | '/zh/';
  description: string;
  siteTitle: string;
  langMenuLabel: string;
  nav: {
    home: string;
    tutorial: string;
    patterns: string;
    stdlib: string;
    reference: string;
    devGuide: string;
    contact: string;
  };
  tutorialTracks: {
    basics: string;
    modernNsx: string;
    riscv: string;
  };
  sidebarIntro: { section: string; home: string };
  tutorials: [string, string, string, string, string, string];
  modernNsxTutorials: [string, string, string];
  riscvTutorials: [string, string, string, string, string];
  references: [string, string, string, string, string, string, string, string, string];
  modernNsxReferenceTitle: string;
  wipLabel: string;
  communitySection: string;
  ui: {
    outline: string;
    prev: string;
    next: string;
    top: string;
    menu: string;
    darkMode: string;
    footerMsg: string;
    searchBtn: string;
    searchNoResults: string;
    searchReset: string;
    searchSelect: string;
    searchNavigate: string;
    searchClose: string;
  };
}

const TUTORIAL_SLUGS = [
  '00-hello-world',
  '01-gates-and-combinational',
  '02-registers-and-pipelines',
  '03-state-machines',
  '04-proc-and-seq',
  '05-formal-verification',
] as const;

const MODERN_NSX_TUTORIAL_SLUGS = [
  '01-types-enums-and-match',
  '02-const-func-and-arrays',
  '03-generics-protocols-and-packages',
] as const;

const RISCV_TUTORIAL_SLUGS = [
  'index',
  '01-isa-and-alu',
  '02-proc-pipeline',
  '03-priv-csr-and-sv32-mmu',
  '04-soc-verification-and-linux',
] as const;

const REFERENCE_SLUGS = [
  'index',
  '01-declarations-and-hierarchy',
  '02-values-and-expressions',
  '03-transfers-and-selection',
  '04-control-fsm-and-proc',
  '05-seq-loops-and-elaboration',
  '06-simulation-and-verification',
  '07-toolchain-and-cli',
  '08-diagnostics-and-error-codes',
] as const;

function buildLocaleSpecificConfig(
  pack: LocaleTextPack,
  versionNav: DefaultTheme.NavItemWithChildren,
  showV1_1Docs: boolean,
  siteMajorMinorTitle: string,
): LocaleSpecificConfig<DefaultTheme.Config> & { label: string; link?: string } {
  const p = pack.prefix === '/' ? '' : pack.prefix.slice(0, -1);
  const wip = (title: string) => `${title} (${pack.wipLabel})`;
  const tutorialNav: DefaultTheme.NavItem = showV1_1Docs
    ? {
        text: pack.nav.tutorial,
        activeMatch: `${p}/tutorial/`,
        items: [
          {
            text: pack.tutorialTracks.basics,
            link: `${p}/tutorial/00-hello-world`,
          },
          {
            text: pack.tutorialTracks.modernNsx,
            link: `${p}/tutorial/modern-nsx/01-types-enums-and-match`,
          },
          { text: pack.tutorialTracks.riscv, link: `${p}/tutorial/riscv/` },
        ],
      }
    : {
        text: pack.nav.tutorial,
        link: `${p}/tutorial/00-hello-world`,
        activeMatch: `${p}/tutorial/`,
      };

  const navItems: DefaultTheme.NavItem[] = [
    { text: pack.nav.home, link: `${p}/` },
    tutorialNav,
    ...(showV1_1Docs
      ? [
          { text: pack.nav.patterns, link: `${p}/patterns/`, activeMatch: `${p}/patterns/` },
        ]
      : []),
    { text: pack.nav.reference, link: `${p}/reference/`, activeMatch: `${p}/reference/` },
    {
      text: pack.nav.devGuide,
      link: `${p}/developer-guide/`,
      activeMatch: `${p}/developer-guide/`,
    },
    { text: pack.nav.contact, link: `${p}/contact/`, activeMatch: `${p}/contact/` },
    versionNav,
  ];

  const sidebarItems: DefaultTheme.SidebarItem[] = [
    {
      text: pack.sidebarIntro.section,
      items: [{ text: pack.sidebarIntro.home, link: `${p}/` }],
    },
    {
      text: `${pack.nav.tutorial}: ${pack.tutorialTracks.basics}`,
      collapsed: false,
      items: TUTORIAL_SLUGS.map((slug, idx) => ({
        text: pack.tutorials[idx]!,
        link: `${p}/tutorial/${slug}`,
      })),
    },
    ...(showV1_1Docs
      ? [
          {
            text: `${pack.nav.tutorial}: ${pack.tutorialTracks.modernNsx}`,
            collapsed: false,
            items: MODERN_NSX_TUTORIAL_SLUGS.map((slug, idx) => ({
              text: pack.modernNsxTutorials[idx]!,
              link: `${p}/tutorial/modern-nsx/${slug}`,
            })),
          },
          {
            text: `${pack.nav.tutorial}: ${pack.tutorialTracks.riscv}`,
            collapsed: false,
            items: RISCV_TUTORIAL_SLUGS.map((slug, idx) => ({
              text: pack.riscvTutorials[idx]!,
              link:
                slug === 'index'
                  ? `${p}/tutorial/riscv/`
                  : `${p}/tutorial/riscv/${slug}`,
            })),
          },
          {
            text: pack.nav.patterns,
            items: [{ text: wip(pack.nav.patterns), link: `${p}/patterns/` }],
          },
        ]
      : []),
    {
      text: pack.nav.reference,
      collapsed: false,
      items: [
        ...REFERENCE_SLUGS.map((slug, idx) => ({
          text: pack.references[idx]!,
          link: slug === 'index' ? `${p}/reference/` : `${p}/reference/${slug}`,
        })),
        ...(showV1_1Docs
          ? [
              {
                text: pack.modernNsxReferenceTitle,
                link: `${p}/reference/09-modern-nsx`,
              },
            ]
          : []),
      ],
    },
    {
      text: pack.nav.devGuide,
      items: [{ text: pack.nav.devGuide, link: `${p}/developer-guide/` }],
    },
    {
      text: pack.communitySection,
      items: [
        {
          text: 'GitHub Discussions',
          link: 'https://github.com/koyamanX/nsx-lang/discussions',
        },
        { text: wip(pack.nav.contact), link: `${p}/contact/` },
      ],
    },
  ];

  return {
    label: pack.label,
    lang: pack.lang,
    ...(p ? { link: `${p}/` } : {}),
    title: siteMajorMinorTitle,
    description: pack.description,
    themeConfig: {
      siteTitle: pack.siteTitle,
      langMenuLabel: pack.langMenuLabel,
      nav: navItems,
      sidebar: sidebarItems,
      outline: { level: [2, 3], label: pack.ui.outline },
      docFooter: { prev: pack.ui.prev, next: pack.ui.next },
      returnToTopLabel: pack.ui.top,
      sidebarMenuLabel: pack.ui.menu,
      darkModeSwitchLabel: pack.ui.darkMode,
      footer: {
        message: pack.ui.footerMsg,
        copyright: 'nsx-lang contributors',
      },
    },
  };
}

const JA_PACK: LocaleTextPack = {
  label: '日本語',
  lang: 'ja-JP',
  prefix: '/',
  description:
    '形式検証ファースト・AIネイティブのハードウェア記述言語 NSX 公式ドキュメント & Web Studio',
  siteTitle: 'NSX ドキュメント',
  langMenuLabel: '言語を切り替え',
  nav: {
    home: 'ホーム',
    tutorial: 'チュートリアル',
    patterns: 'デザインパターン',
    stdlib: '標準ライブラリ',
    reference: 'リファレンス',
    devGuide: '開発者ガイド',
    contact: 'お問い合わせ',
  },
  tutorialTracks: {
    basics: 'NSX 基礎',
    modernNsx: 'モダン NSX',
    riscv: 'RISC-V',
  },
  sidebarIntro: { section: 'はじめに', home: 'NSX 概要・クイックスタート' },
  tutorials: [
    '0. Hello World と最小の Lチカ',
    '1. 組み合わせ回路と alt / any（複数 LED）',
    '2. レジスタと制御端子（自動点滅タイマ）',
    '3. 状態機械 FSM（LED 点灯モード切替）',
    '4. 手続き proc と seq（発光パターン再生）',
    '5. SMT 形式検証（タイマと消灯の競合）',
  ],
  modernNsxTutorials: [
    '1. 型安全な信号・enum・match（RGB デコーダ）',
    '2. const func・const for と配列（PWM 調光バンク）',
    '3. ジェネリクス・プロトコル・パッケージ',
  ],
  riscvTutorials: [
    '0. NSX で作る RISC-V CPU と最小コア',
    '1. 命令解読と ALU（enum・const func）',
    '2. proc パイプラインと除算器',
    '3. 特権モード・alt と仮想メモリ MMU',
    '4. SoC 完成・形式証明と Linux 起動',
  ],
  references: [
    '1. 全体像・字句・プリプロセッサ・モジュールと端子',
    '2. 内部宣言・記憶素子・構造体・階層化',
    '3. 値・リテラル・ビット幅・演算子',
    '4. 転送・並列ブロック・分岐と競合回避',
    '5. 制御端子・状態機械（FSM）・手続き（proc）',
    '6. 逐次動作（seq）・反復・構造展開（generate）',
    '7. テストベンチ（simulation）と組込み関数',
    '8. ツールチェーンと nsx.toml',
    '9. 診断コード・エラーコード一覧',
  ],
  modernNsxReferenceTitle: '10. モダン NSX 言語拡張リファレンス',
  wipLabel: '準備中',
  communitySection: 'コミュニティ & お問い合わせ',
  ui: {
    outline: '目次',
    prev: '前のページ',
    next: '次のページ',
    top: 'ページ先頭へ戻る',
    menu: 'メニュー',
    darkMode: 'テーマ切替',
    footerMsg:
      'Apache License 2.0 に基づき公開（独立実装に関する通知は NOTICE.md を参照）',
    searchBtn: 'ドキュメントを検索',
    searchNoResults: '該当する結果が見つかりませんでした',
    searchReset: '検索条件をクリア',
    searchSelect: '選択',
    searchNavigate: '移動',
    searchClose: '閉じる',
  },
};

const EN_PACK: LocaleTextPack = {
  label: 'English',
  lang: 'en-US',
  prefix: '/en/',
  description:
    'Official Documentation & Web Studio for NSX — the Formal-First, AI-Native Hardware Description Language',
  siteTitle: 'NSX Docs',
  langMenuLabel: 'Change language',
  nav: {
    home: 'Home',
    tutorial: 'Tutorial',
    patterns: 'Patterns',
    stdlib: 'Stdlib',
    reference: 'Reference',
    devGuide: 'Dev Guide',
    contact: 'Contact',
  },
  tutorialTracks: {
    basics: 'NSX Basics',
    modernNsx: 'Modern NSX',
    riscv: 'RISC-V',
  },
  sidebarIntro: { section: 'Getting Started', home: 'NSX Overview & Quickstart' },
  tutorials: [
    '0. Hello World & Minimal LED Blink',
    '1. Combinational & alt / any (LED Bar)',
    '2. Registers & Control Ports (Blink Timer)',
    '3. State Machines (LED Mode Switch)',
    '4. Procedures & seq (Blink Sequencer)',
    '5. SMT Proofs (Timer vs. Off Conflict)',
  ],
  modernNsxTutorials: [
    '1. Typed Signals, enum & match (RGB Decoder)',
    '2. const func, const for & Arrays (PWM Bank)',
    '3. Generics, Protocols & Packages',
  ],
  riscvTutorials: [
    '0. Building a RISC-V CPU & Minimal Core',
    '1. Instruction Decode & ALU',
    '2. proc Pipeline & Divider',
    '3. Privilege Modes, alt & MMU',
    '4. Complete SoC, Proof & Linux Boot',
  ],
  references: [
    '1. Overview, Lexicon, Modules & Ports',
    '2. Declarations, Storage, Structs & Hierarchy',
    '3. Values, Literals, Widths & Operators',
    '4. Transfers, Parallel Blocks & Selection',
    '5. Control Ports, FSMs & Procedures',
    '6. Sequential seq, Loops & generate',
    '7. Testbenches (simulation) & Built-ins',
    '8. Toolchain CLI & nsx.toml',
    '9. Diagnostic & Error Codes',
  ],
  modernNsxReferenceTitle: '10. Modern NSX Language Extensions',
  wipLabel: 'Coming Soon',
  communitySection: 'Community & Contact',
  ui: {
    outline: 'On this page',
    prev: 'Previous page',
    next: 'Next page',
    top: 'Return to top',
    menu: 'Menu',
    darkMode: 'Appearance',
    footerMsg:
      'Released under the Apache License 2.0 (see NOTICE.md for independent clean-room notice)',
    searchBtn: 'Search docs',
    searchNoResults: 'No results found',
    searchReset: 'Reset search',
    searchSelect: 'to select',
    searchNavigate: 'to navigate',
    searchClose: 'to close',
  },
};

const ZH_PACK: LocaleTextPack = {
  label: '简体中文',
  lang: 'zh-CN',
  prefix: '/zh/',
  description:
    '形式化验证优先、AI 原生硬件描述语言 NSX 官方文档与 Web Studio 教程',
  siteTitle: 'NSX 文档',
  langMenuLabel: '切换语言',
  nav: {
    home: '首页',
    tutorial: '教程',
    patterns: '设计模式',
    stdlib: '标准库',
    reference: '参考手册',
    devGuide: '开发者指南',
    contact: '联系我们',
  },
  tutorialTracks: {
    basics: 'NSX 基础',
    modernNsx: '现代 NSX',
    riscv: 'RISC-V',
  },
  sidebarIntro: { section: '快速入门', home: 'NSX 概览与快速开始' },
  tutorials: [
    '0. Hello World 与最小 LED 闪烁',
    '1. 组合逻辑与 alt / any（多路 LED）',
    '2. 寄存器与控制端口（自动闪烁定时器）',
    '3. 有限状态机 FSM（点灯模式切换）',
    '4. 过程 proc 与 seq（闪烁序列播放）',
    '5. SMT 形式化验证（定时与关灯冲突）',
  ],
  modernNsxTutorials: [
    '1. 类型安全信号、enum 与 match（RGB 解码器）',
    '2. const func、const for 与数组（PWM 调光组）',
    '3. 泛型、协议适配与多包管理',
  ],
  riscvTutorials: [
    '0. 用 NSX 打造 RISC-V CPU 与最小核心',
    '1. 指令译码与 ALU',
    '2. proc 流水线与除法器',
    '3. 特权模式、alt 与虚拟内存 MMU',
    '4. 完成 SoC、形式化证明与 Linux 启动',
  ],
  references: [
    '1. 概览、词法、预处理、模块与端口',
    '2. 内部声明、存储元件、结构体与层次化',
    '3. 值、字面量、位宽与运算符',
    '4. 传输、并行块、分支与冲突规避',
    '5. 控制端口、状态机（FSM）与过程（proc）',
    '6. 顺序块（seq）、循环与 generate 展开',
    '7. 测试平台（simulation）与仿真内建',
    '8. 工具链 CLI 与 nsx.toml',
    '9. 诊断与错误代码参考',
  ],
  modernNsxReferenceTitle: '10. 现代 NSX 语言扩展参考',
  wipLabel: '准备中',
  communitySection: '社区与联系我们',
  ui: {
    outline: '本页目录',
    prev: '上一页',
    next: '下一页',
    top: '返回顶部',
    menu: '菜单',
    darkMode: '外观主题',
    footerMsg:
      '基于 Apache License 2.0 发布（关于独立洁净室实现的声明请参阅 NOTICE.md）',
    searchBtn: '搜索文档',
    searchNoResults: '未找到相关结果',
    searchReset: '清除搜索条件',
    searchSelect: '选择',
    searchNavigate: '切换',
    searchClose: '关闭',
  },
};

export function buildLocalesConfig(
  currentVersionRaw: string,
  extraVersionsRaw: string | undefined,
) {
  const showV1_1Docs = isAtLeastV1_1(currentVersionRaw);
  const titleText = formatMajorMinorTitle(currentVersionRaw);
  return {
    root: buildLocaleSpecificConfig(
      JA_PACK,
      buildVersionSwitcherNav(currentVersionRaw, extraVersionsRaw, '/'),
      showV1_1Docs,
      titleText,
    ),
    en: buildLocaleSpecificConfig(
      EN_PACK,
      buildVersionSwitcherNav(currentVersionRaw, extraVersionsRaw, '/en/'),
      showV1_1Docs,
      titleText,
    ),
    zh: buildLocaleSpecificConfig(
      ZH_PACK,
      buildVersionSwitcherNav(currentVersionRaw, extraVersionsRaw, '/zh/'),
      showV1_1Docs,
      titleText,
    ),
  };
}

export function buildSearchLocales(): Record<
  string,
  Partial<DefaultTheme.LocalSearchOptions>
> {
  const toSearchOpt = (pack: LocaleTextPack): Partial<DefaultTheme.LocalSearchOptions> => ({
    translations: {
      button: {
        buttonText: pack.ui.searchBtn,
        buttonAriaLabel: pack.ui.searchBtn,
      },
      modal: {
        noResultsText: pack.ui.searchNoResults,
        resetButtonTitle: pack.ui.searchReset,
        footer: {
          selectText: pack.ui.searchSelect,
          navigateText: pack.ui.searchNavigate,
          closeText: pack.ui.searchClose,
        },
      },
    },
  });
  return {
    root: toSearchOpt(JA_PACK),
    en: toSearchOpt(EN_PACK),
    zh: toSearchOpt(ZH_PACK),
  };
}

export function buildAutoLocaleHeadScript(basePath: string): string {
  const baseJson = JSON.stringify(basePath);
  return `(function(){try{var B=${baseJson},K="nsx-preferred-locale",p=location.pathname;var m=/[?&]lang=(ja|en|zh)(?:&|$)/i.exec(location.search);if(m){try{localStorage.setItem(K,m[1].toLowerCase())}catch(_){}}if(p!==B&&p!==B+"index.html")return;var s="";try{s=localStorage.getItem(K)||""}catch(_){}if(!s){var L=(navigator.languages&&navigator.languages.length)?navigator.languages:[navigator.language||""];for(var i=0;i<L.length;i++){var t=String(L[i]||"").toLowerCase();if(t.indexOf("ja")===0){s="ja";break}if(t.indexOf("zh")===0){s="zh";break}if(t.indexOf("en")===0){s="en";break}}if(!s)s="en"}if(s==="en"||s==="zh"){location.replace(B+s+"/"+location.search+location.hash)}}catch(_){}})();`;
}
