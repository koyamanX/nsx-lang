<!-- SPDX-License-Identifier: Apache-2.0 -->
<script setup lang="ts">
import { computed } from 'vue';

declare const __NSX_DEFAULT_STUDIO_URL__: string | undefined;

const props = withDefaults(
  defineProps<{
    payload: string;
    title?: string;
    top?: string;
    autorun?: 'verify' | 'sim' | 'diagram' | 'analyze';
    label?: string;
    relPrefix?: string;
    fileCount?: string | number;
    expectVerify?: string;
  }>(),
  {
    title: '',
    top: '',
    autorun: undefined,
    label: '▶ Web Studio で開く (Open in Web Studio)',
    relPrefix: '',
    fileCount: 1,
    expectVerify: '',
  },
);

const autorunBadge = computed(() => {
  switch (props.autorun) {
    case 'diagram':
      return '構造図 (Diagram)';
    case 'sim':
      return '4値波形シミュレーション (Sim)';
    case 'verify':
      return 'SMT 形式検証 (Verify)';
    case 'analyze':
      return '静的解析 (Analyze)';
    default:
      return 'Interactive';
  }
});

const studioHref = computed(() => {
  const envUrl = (
    import.meta as ImportMeta & {
      env?: Record<string, string | undefined>;
    }
  ).env?.VITE_NSX_STUDIO_URL;
  const configured =
    envUrl ??
    (typeof __NSX_DEFAULT_STUDIO_URL__ === 'string'
      ? __NSX_DEFAULT_STUDIO_URL__
      : './studio/');
  const isRelative =
    configured.startsWith('./') || configured.startsWith('../');
  const relTarget =
    props.relPrefix && configured.startsWith('./')
      ? configured.slice(2)
      : configured;
  const prefixed = isRelative ? `${props.relPrefix}${relTarget}` : configured;
  const base = prefixed.split('#')[0] ?? './studio/';
  return `${base}#project=${props.payload}`;
});
</script>

<template>
  <div class="nsx-studio-card">
    <div class="nsx-studio-meta">
      <span class="nsx-studio-title">{{ title || 'NSX Web Studio プロジェクト' }}</span>
      <span class="nsx-studio-badges">
        <span v-if="top" class="nsx-studio-badge nsx-studio-badge-top">
          top: {{ top }}
        </span>
        <span v-if="autorun" class="nsx-studio-badge nsx-studio-badge-mode">
          {{ autorunBadge }}
        </span>
        <span
          v-if="Number(fileCount) > 1"
          class="nsx-studio-badge nsx-studio-badge-files"
        >
          {{ fileCount }} files
        </span>
      </span>
    </div>
    <a
      class="nsx-studio-btn"
      :href="studioHref"
      :data-autorun="autorun || undefined"
      :data-top="top || undefined"
      :data-expect-verify="expectVerify || undefined"
      target="_blank"
      rel="noopener"
    >
      {{ label }}
    </a>
  </div>
</template>
