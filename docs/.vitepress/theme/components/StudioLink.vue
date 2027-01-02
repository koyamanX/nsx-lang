<!-- SPDX-License-Identifier: Apache-2.0 -->
<script setup lang="ts">
import { useData } from 'vitepress';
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
    label: '',
    relPrefix: '',
    fileCount: 1,
    expectVerify: '',
  },
);

const { lang } = useData();

const localeKey = computed<'ja' | 'en' | 'zh'>(() => {
  const tag = (lang.value ?? '').toLowerCase();
  if (tag.startsWith('en')) return 'en';
  if (tag.startsWith('zh')) return 'zh';
  return 'ja';
});

const defaultButtonLabel = computed(() => {
  if (props.label) return props.label;
  if (localeKey.value === 'en') return '▶ Open in Web Studio';
  if (localeKey.value === 'zh') return '▶ 在 Web Studio 中打开';
  return '▶ Web Studio で開く';
});

const fallbackTitle = computed(() => {
  if (props.title) return props.title;
  if (localeKey.value === 'en') return 'NSX Web Studio Project';
  if (localeKey.value === 'zh') return 'NSX Web Studio 项目';
  return 'NSX Web Studio プロジェクト';
});

const autorunBadge = computed(() => {
  const l = localeKey.value;
  switch (props.autorun) {
    case 'diagram':
      return l === 'en' ? 'Flow & Diagram' : l === 'zh' ? '流程图 (Diagram)' : '動作フロー図 (Diagram)';
    case 'sim':
      return l === 'en'
        ? '4-State Sim'
        : l === 'zh'
          ? '四值波形仿真 (Sim)'
          : '4値波形シミュレーション (Sim)';
    case 'verify':
      return l === 'en'
        ? 'SMT Verify'
        : l === 'zh'
          ? 'SMT 形式化验证 (Verify)'
          : 'SMT 形式検証 (Verify)';
    case 'analyze':
      return l === 'en'
        ? 'Static Analyze'
        : l === 'zh'
          ? '静态分析 (Analyze)'
          : '静的解析 (Analyze)';
    default:
      return l === 'en' ? 'Interactive' : l === 'zh' ? '交互式' : 'インタラクティブ';
  }
});

const fileCountLabel = computed(() => {
  const n = Number(props.fileCount);
  if (localeKey.value === 'en') return `${n} files`;
  if (localeKey.value === 'zh') return `${n} 个文件`;
  return `${n} ファイル`;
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
  return `${base}#project=${props.payload}&lang=${localeKey.value}`;
});

function persistLocalePreference(): void {
  try {
    window.localStorage.setItem('nsx-preferred-locale', localeKey.value);
  } catch {
    // Ignore storage errors in restricted browsing contexts.
  }
}
</script>

<template>
  <div class="nsx-studio-card">
    <div class="nsx-studio-meta">
      <span class="nsx-studio-title">{{ fallbackTitle }}</span>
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
          {{ fileCountLabel }}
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
      @click="persistLocalePreference"
    >
      {{ defaultButtonLabel }}
    </a>
  </div>
</template>
