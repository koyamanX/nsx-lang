<!-- SPDX-License-Identifier: Apache-2.0 -->
<script setup lang="ts">
import { useData } from 'vitepress';
import DefaultTheme from 'vitepress/theme';
import { computed } from 'vue';
import HeroAiLoopVisual from './components/HeroAiLoopVisual.vue';

const { Layout: BaseLayout } = DefaultTheme;
const { lang } = useData();

const isUnverifiedZh = computed(() =>
  (lang.value ?? '').toLowerCase().startsWith('zh'),
);
</script>

<template>
  <BaseLayout>
    <template #home-hero-before>
      <div
        v-if="isUnverifiedZh"
        class="nsx-mt-banner-container"
        data-testid="cn-mt-notice"
      >
        <div class="nsx-mt-banner" role="note">
          <strong>自动翻译 · 未经人工审校：</strong>
          本简体中文文档由机器自动翻译生成，尚未经人工审校确认。如表述存在歧义，请以日语（日本語）或英语（English）版本为准。
        </div>
      </div>
    </template>
    <template #home-hero-image>
      <HeroAiLoopVisual />
    </template>
    <template #doc-before>
      <div
        v-if="isUnverifiedZh"
        class="nsx-mt-banner nsx-mt-banner-doc"
        data-testid="cn-mt-notice"
        role="note"
      >
        <strong>自动翻译 · 未经人工审校：</strong>
        本简体中文文档由机器自动翻译生成，尚未经人工审校确认。如表述存在歧义，请以日语（日本語）或英语（English）版本为准。
      </div>
    </template>
  </BaseLayout>
</template>
