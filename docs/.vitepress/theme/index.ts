// SPDX-License-Identifier: Apache-2.0
import type { Theme } from 'vitepress';
import DefaultTheme from 'vitepress/theme';
import StudioLink from './components/StudioLink.vue';
import './custom.css';

const theme: Theme = {
  extends: DefaultTheme,
  enhanceApp({ app }) {
    app.component('StudioLink', StudioLink);
  },
};

export default theme;
