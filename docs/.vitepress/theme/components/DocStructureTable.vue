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
      riscvTitle: 'Tutorial: RISC-V',
      patternsTitle: 'Design Patterns',
      stdlibTitle: 'Standard Library',
      referenceTitle: 'Reference',
      referenceDesc:
        'Complete 9-chapter NSX 1.0 language, toolchain, and diagnostic/error code reference covering every construct, runnable examples, nsx.toml, nsx CLI, nsxc, nsxd, nsx mcp, and all 59 diagnostic codes.',
      devGuideTitle: 'Developer Guide',
      devGuideDesc:
        'Repository directory structure, branching workflow, and CONTRIBUTION.md sign-off / AI commit guidelines.',
      contactTitle: 'Contact',
      wip: 'Coming Soon',
      contactDesc: 'GitHub Discussions & Contact Form (Coming Soon)',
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
      riscvTitle: '教程：RISC-V',
      patternsTitle: '设计模式',
      stdlibTitle: '标准库',
      referenceTitle: '参考手册',
      referenceDesc:
        '共 9 章完整涵盖 NSX 1.0 全部语言要素、可执行示例、nsx.toml / nsx / nsxc / nsxd / nsx mcp 工具链用法以及全部 59 个诊断与错误代码。',
      devGuideTitle: '开发者指南',
      devGuideDesc:
        '仓库目录结构、分支管理流程以及 CONTRIBUTION.md 签署与 AI 提交规范摘要。',
      contactTitle: '联系我们',
      wip: '准备中',
      contactDesc: 'GitHub Discussions 社区与联系表单（准备中）',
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
    riscvTitle: 'チュートリアル：RISC-V',
    patternsTitle: 'デザインパターン',
    stdlibTitle: '標準ライブラリ',
    referenceTitle: 'リファレンス',
    referenceDesc:
      'NSX 1.0 の全言語要素（宣言・演算子・転送・分岐・FSM・proc・seq・generate・テストベンチ）、ツールチェーン（nsx.toml・nsx・nsxc・nsxd・nsx mcp）、および全 59 件の診断・エラーコードを実行例付きで全9章にまとめています。',
    devGuideTitle: '開発者ガイド',
    devGuideDesc:
      'リポジトリのディレクトリ構造、ブランチ運用、および CONTRIBUTION.md のサインオフ・AI コミット規約をまとめています。',
    contactTitle: 'お問い合わせ',
    wip: '準備中',
    contactDesc: 'GitHub Discussions 案内・メールフォーム（準備中）',
  };
});

const hrefs = computed(() => {
  const p = localePrefix.value;
  return {
    basics: withBase(`${p}tutorial/00-hello-world.html`),
    riscv: withBase(`${p}tutorial/riscv/`),
    patterns: withBase(`${p}patterns/`),
    stdlib: withBase(`${p}stdlib/`),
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
          <a :href="hrefs.riscv">{{ labels.riscvTitle }}</a>
        </td>
        <td>{{ labels.wip }}</td>
      </tr>
      <tr v-if="showV1_1">
        <td>
          <a :href="hrefs.patterns">{{ labels.patternsTitle }}</a>
        </td>
        <td>{{ labels.wip }}</td>
      </tr>
      <tr v-if="showV1_1">
        <td>
          <a :href="hrefs.stdlib">{{ labels.stdlibTitle }}</a>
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
