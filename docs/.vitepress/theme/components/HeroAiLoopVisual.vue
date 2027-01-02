<!-- SPDX-License-Identifier: Apache-2.0 -->
<script setup lang="ts">
import { useData } from 'vitepress';
import { computed } from 'vue';

const { lang } = useData();

const localeKey = computed<'ja' | 'en' | 'zh'>(() => {
  const tag = (lang.value ?? '').toLowerCase();
  if (tag.startsWith('en')) return 'en';
  if (tag.startsWith('zh')) return 'zh';
  return 'ja';
});

const copy = computed(() => {
  if (localeKey.value === 'en') {
    return {
      headerTitle: 'nsx mcp · AI Self-Repair Loop',
      badge: 'PROVED (k-induction)',
      steps: [
        {
          num: '01',
          tag: 'AI Agent + Spec MCP',
          title: 'Generate RTL without hallucination',
          detail: 'Claude Code / Codex / agy queries all 968 spec rules via nsx_spec_lookup & nsx_check.',
        },
        {
          num: '02',
          tag: 'Zero-TB Formal Gate',
          title: 'Prove safety with Bitwuzla SMT',
          detail: 'nsx_verify checks write conflicts & OOB across unbounded cycles—returning counterexamples to AI.',
        },
        {
          num: '03',
          tag: 'Production Output',
          title: 'Emit readable 1:1 SystemVerilog',
          detail: 'Drop verified RTL straight into existing Vivado, Verilator, or ASIC flows.',
        },
      ],
      loopNote: 'Bug found → spec-linked JSON counterexample → AI auto-fixes',
      tryCta: '▶ Try in Browser',
      mcpCta: 'Setup MCP in 30s',
      tryHref: '#quickstart',
      mcpHref: '#ai-mcp',
    };
  }
  if (localeKey.value === 'zh') {
    return {
      headerTitle: 'nsx mcp · AI 自主修复闭环',
      badge: 'PROVED (k-归纳法)',
      steps: [
        {
          num: '01',
          tag: 'AI 智能体 + 规范 MCP',
          title: '零幻觉生成清晰 RTL',
          detail: 'Claude Code / Codex / agy 通过 nsx_spec_lookup 实时查询全部 968 条规范。',
        },
        {
          num: '02',
          tag: '零测试平台形式化门禁',
          title: 'Bitwuzla SMT 数学证明安全',
          detail: 'nsx_verify 无界证明无写入冲突与越界；若发现缺陷即时返回反例给 AI 修复。',
        },
        {
          num: '03',
          tag: '生产级输出',
          title: '输出 1:1 可读 SystemVerilog',
          detail: '无缝接入既有 Vivado、Verilator 或商用 EDA 综合流程。',
        },
      ],
      loopNote: '发现缺陷 → 附带规范 ID 的 JSON 反例 → AI 自动修复',
      tryCta: '▶ 浏览器体验',
      mcpCta: '30 秒接入 MCP',
      tryHref: '#quickstart',
      mcpHref: '#ai-mcp',
    };
  }
  return {
    headerTitle: 'nsx mcp · AI 自己修復ループ',
    badge: 'PROVED (k-帰納法)',
    steps: [
      {
        num: '01',
        tag: 'AI エージェント + 仕様 MCP',
        title: 'ハルシネーションなしで RTL 生成',
        detail: 'Claude Code / Codex / agy が全968項目の言語仕様を nsx_spec_lookup で参照。',
      },
      {
        num: '02',
        tag: 'テストベンチ 0 行の数学検品',
        title: 'Bitwuzla SMT で安全性を自動証明',
        detail: 'nsx_verify が競合・範囲外アクセスを無限サイクル検査し、バグ時は反例を AI へ返却。',
      },
      {
        num: '03',
        tag: '既存現場へそのまま投入',
        title: '読める 1:1 SystemVerilog を出力',
        detail: '証明済みの回路を既存の Vivado・Verilator・商用 EDA フローへ即連携。',
      },
    ],
    loopNote: 'バグ検出 → 仕様ID付き反例 JSON → AI が自己修復して再証明',
    tryCta: '▶ ブラウザで体験',
    mcpCta: '30秒で MCP 接続',
    tryHref: '#quickstart',
    mcpHref: '#ai-mcp',
  };
});
</script>

<template>
  <div class="nsx-hero-visual" role="region" :aria-label="copy.headerTitle">
    <div class="nsx-hv-header">
      <div class="nsx-hv-dots" aria-hidden="true">
        <span class="nsx-hv-dot"></span>
        <span class="nsx-hv-dot"></span>
        <span class="nsx-hv-dot"></span>
      </div>
      <span class="nsx-hv-title">{{ copy.headerTitle }}</span>
      <span class="nsx-hv-badge">✓ {{ copy.badge }}</span>
    </div>

    <ol class="nsx-hv-steps">
      <li v-for="step in copy.steps" :key="step.num" class="nsx-hv-step">
        <div class="nsx-hv-step-head">
          <span class="nsx-hv-num">{{ step.num }}</span>
          <span class="nsx-hv-tag">{{ step.tag }}</span>
        </div>
        <div class="nsx-hv-step-title">{{ step.title }}</div>
        <p class="nsx-hv-step-detail">{{ step.detail }}</p>
      </li>
    </ol>

    <div class="nsx-hv-loop-bar">
      <span class="nsx-hv-loop-icon" aria-hidden="true">↻</span>
      <span>{{ copy.loopNote }}</span>
    </div>

    <div class="nsx-hv-footer">
      <a class="nsx-hv-link nsx-hv-link-primary" :href="copy.tryHref">
        {{ copy.tryCta }}
      </a>
      <a class="nsx-hv-link nsx-hv-link-secondary" :href="copy.mcpHref">
        {{ copy.mcpCta }}
      </a>
    </div>
  </div>
</template>
