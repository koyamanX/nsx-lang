<!-- SPDX-License-Identifier: Apache-2.0 -->
<script setup lang="ts">
import { useData, withBase } from 'vitepress';
import { computed } from 'vue';

declare const __NSX_SHOW_V1_1_DOCS__: boolean | undefined;

const showV1_1 =
  typeof __NSX_SHOW_V1_1_DOCS__ === 'boolean' ? __NSX_SHOW_V1_1_DOCS__ : false;

const { lang } = useData();

const localeKey = computed<'ja' | 'en' | 'zh'>(() => {
  const tag = (lang.value ?? '').toLowerCase();
  if (tag.startsWith('en')) return 'en';
  if (tag.startsWith('zh')) return 'zh';
  return 'ja';
});

const localePrefix = computed(() => {
  if (localeKey.value === 'en') return '/en/';
  if (localeKey.value === 'zh') return '/zh/';
  return '/';
});

const labels = computed(() => {
  if (localeKey.value === 'en') {
    return {
      colSection: 'Section',
      colDesc: 'Description',
      basicsTitle: 'Tutorial: NSX Basics',
      basicsBeforeCode:
        'Start from Hello World (LED Blink) and learn combinational logic, automatic timers, FSMs, ',
      basicsAfterCode:
        ', and SMT formal verification across 6 executable chapters (Chapters 0–5) with 1-click Web Studio links.',
      modernNsxTitle: 'Tutorial: Modern NSX',
      modernNsxDesc:
        'Learn Modern NSX extensions across 3 executable chapters: bit<W>, enum, #[exhaustive] match, const func / const for, arrays, generics, protocol conformance, pub / import packages, and --emit-nsl.',
      riscvTitle: 'Tutorial: RISC-V',
      riscvDesc:
        'Build and formally verify chibiV — a ~1,300-line Modern NSX RISC-V SoC (RV32IMA + Sv32 MMU + M/S/U) with SMT formal proof (PROVED) that boots unmodified Linux 5.11 — across 5 executable chapters with 1-click Web Studio links.',
      patternsTitle: 'Design Patterns',
      referenceTitle: 'Reference',
      referenceDesc: showV1_1
        ? 'Complete 10-chapter NSX (core & Modern NSX) language, toolchain, and diagnostic/error code reference covering every construct, runnable examples, nsx.toml, nsx CLI, nsxc, nsxd, nsx mcp, --emit-nsl, and all 65 diagnostic codes.'
        : 'Complete 9-chapter NSX language, toolchain, and diagnostic/error code reference covering every construct, runnable examples, nsx.toml, nsx CLI, nsxc, nsxd, nsx mcp, and all 65 diagnostic codes.',
      devGuideTitle: 'Developer Guide',
      devGuideDesc:
        'Repository directory structure, branching workflow, and CONTRIBUTION.md sign-off / AI commit guidelines.',
      contactTitle: 'Contact',
      wip: 'Coming Soon',
      contactDesc: 'GitHub Discussions & Email Contact Form (contact@nsx-lang.org)',
    };
  }
  if (localeKey.value === 'zh') {
    return {
      colSection: '章节',
      colDesc: '内容说明',
      basicsTitle: '教程：NSX 基础',
      basicsBeforeCode:
        '从 Hello World（LED 闪烁）起步，通过 6 章（第 0 章〜第 5 章）可执行电路与 Web Studio 一键链接，系统学习组合逻辑、自动定时器、FSM、',
      basicsAfterCode: ' 与 SMT 形式化验证。',
      modernNsxTitle: '教程：现代 NSX',
      modernNsxDesc:
        '通过 3 章可执行电路与 Web Studio 链接掌握现代 NSX 语法：bit<W>、enum、#[exhaustive] match、const func / const for、数组、泛型与协议适配、pub / import 多包与 --emit-nsl。',
      riscvTitle: '教程：RISC-V',
      riscvDesc:
        '通过 5 章可执行电路与 Web Studio 一键链接，深入剖析仅约 1,300 行现代 NSX 编写、通过 SMT 形式化证明（PROVED）并能启动未修改 Linux 5.11 的 RISC-V SoC“chibiV（RV32IMA + Sv32 MMU + M/S/U）”。',
      patternsTitle: '设计模式',
      referenceTitle: '参考手册',
      referenceDesc: showV1_1
        ? '共 10 章完整涵盖 NSX（基础语法与现代 NSX 扩展）全部语言要素、可执行示例、nsx.toml / nsx / nsxc / nsxd / nsx mcp / --emit-nsl 工具链用法以及全部 65 个诊断与错误代码。'
        : '共 9 章完整涵盖 NSX 全部语言要素、可执行示例、nsx.toml / nsx / nsxc / nsxd / nsx mcp 工具链用法以及全部 65 个诊断与错误代码。',
      devGuideTitle: '开发者指南',
      devGuideDesc:
        '仓库目录结构、分支管理流程以及 CONTRIBUTION.md 签署与 AI 提交规范摘要。',
      contactTitle: '联系我们',
      wip: '准备中',
      contactDesc: 'GitHub Discussions 社区与邮件联系表单（contact@nsx-lang.org）',
    };
  }
  return {
    colSection: 'セクション',
    colDesc: '内容',
    basicsTitle: 'チュートリアル：NSX 基礎',
    basicsBeforeCode:
      'Hello World（Lチカ）から組み合わせ回路・自動点滅タイマ・FSM・',
    basicsAfterCode:
      '・SMT形式検証までを全6章（第0章〜第5章）の実行可能な回路と Web Studio リンクで学びます。',
    modernNsxTitle: 'チュートリアル：モダン NSX',
    modernNsxDesc:
      'bit<W>・enum・#[exhaustive] match・const func / const for・配列・ジェネリクス＆プロトコル適合・pub / import パッケージ・--emit-nsl を全3章の実行可能な回路と Web Studio リンクで学びます。',
    riscvTitle: 'チュートリアル：RISC-V',
    riscvDesc:
      '約 1,300 行のモダン NSX で記述され、SMT 形式証明（PROVED）と未改変 Linux 5.11 ブートを達成した RISC-V SoC「chibiV（RV32IMA + Sv32 MMU + M/S/U）」を全5章の実行可能な回路と Web Studio リンクで学びます。',
    patternsTitle: 'デザインパターン',
    referenceTitle: 'リファレンス',
    referenceDesc: showV1_1
      ? 'NSX（基本仕様およびモダン NSX 拡張）の全言語要素、ツールチェーン（nsx.toml・nsx・nsxc・nsxd・nsx mcp・--emit-nsl）、および全 65 件の診断・エラーコードを実行例付きで全10章にまとめています。'
      : 'NSX の全言語要素、ツールチェーン（nsx.toml・nsx・nsxc・nsxd・nsx mcp）、および全 65 件の診断・エラーコードを実行例付きで全9章にまとめています。',
    devGuideTitle: '開発者ガイド',
    devGuideDesc:
      'リポジトリのディレクトリ構造、ブランチ運用、および CONTRIBUTION.md のサインオフ・AI コミット規約をまとめています。',
    contactTitle: 'お問い合わせ',
    wip: '準備中',
    contactDesc: 'GitHub Discussions 案内・メールお問い合わせフォーム（contact@nsx-lang.org）',
  };
});

const hrefs = computed(() => {
  const p = localePrefix.value;
  return {
    basics: withBase(`${p}tutorial/00-hello-world.html`),
    modernNsx: withBase(`${p}tutorial/modern-nsx/01-types-enums-and-match.html`),
    riscv: withBase(`${p}tutorial/riscv/`),
    patterns: withBase(`${p}patterns/`),
    reference: withBase(`${p}reference/`),
    devGuide: withBase(`${p}developer-guide/`),
    contact: withBase(`${p}contact/`),
  };
});
</script>

<template>
  <table data-testid="doc-structure-table">
    <thead>
      <tr>
        <th>{{ labels.colSection }}</th>
        <th>{{ labels.colDesc }}</th>
      </tr>
    </thead>
    <tbody>
      <tr>
        <td>
          <a :href="hrefs.basics">{{ labels.basicsTitle }}</a>
        </td>
        <td>
          {{ labels.basicsBeforeCode }}<code>proc</code>/<code>seq</code>{{ labels.basicsAfterCode }}
        </td>
      </tr>
      <tr v-if="showV1_1">
        <td>
          <a :href="hrefs.modernNsx">{{ labels.modernNsxTitle }}</a>
        </td>
        <td>{{ labels.modernNsxDesc }}</td>
      </tr>
      <tr v-if="showV1_1">
        <td>
          <a :href="hrefs.riscv">{{ labels.riscvTitle }}</a>
        </td>
        <td>{{ labels.riscvDesc }}</td>
      </tr>
      <tr v-if="showV1_1">
        <td>
          <a :href="hrefs.patterns">{{ labels.patternsTitle }}</a>
        </td>
        <td>{{ labels.wip }}</td>
      </tr>
      <tr>
        <td>
          <a :href="hrefs.reference">{{ labels.referenceTitle }}</a>
        </td>
        <td>{{ labels.referenceDesc }}</td>
      </tr>
      <tr>
        <td>
          <a :href="hrefs.devGuide">{{ labels.devGuideTitle }}</a>
        </td>
        <td>{{ labels.devGuideDesc }}</td>
      </tr>
      <tr>
        <td>
          <a :href="hrefs.contact">{{ labels.contactTitle }}</a>
        </td>
        <td>{{ labels.contactDesc }}</td>
      </tr>
    </tbody>
  </table>
</template>
