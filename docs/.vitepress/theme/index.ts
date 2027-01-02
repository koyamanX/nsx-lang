// SPDX-License-Identifier: Apache-2.0
import type { Theme } from 'vitepress';
import DefaultTheme from 'vitepress/theme';
import StudioLink from './components/StudioLink.vue';
import DocStructureTable from './components/DocStructureTable.vue';
import ContactForm from './components/ContactForm.vue';
import ChibiVDiagram from './components/ChibiVDiagram.vue';
import Layout from './Layout.vue';
import './custom.css';

const LOCALE_STORAGE_KEY = 'nsx-preferred-locale';
const SWITCHER_SELECTOR =
  '.VPNavBarTranslations, .VPNavBarExtra .translations, .VPNavScreenTranslations';

function resolveLocaleFromPathname(pathname: string, base: string): 'ja' | 'en' | 'zh' {
  const rel = pathname.startsWith(base) ? pathname.slice(base.length) : pathname.replace(/^\/+/, '');
  if (rel === 'en' || rel.startsWith('en/')) return 'en';
  if (rel === 'zh' || rel.startsWith('zh/')) return 'zh';
  return 'ja';
}

function installLocaleSwitcherPersistence(): void {
  if (typeof window === 'undefined') return;
  const win = window as Window & { __nsxLocaleListenerInstalled?: boolean };
  if (win.__nsxLocaleListenerInstalled) return;
  win.__nsxLocaleListenerInstalled = true;

  document.addEventListener(
    'click',
    (ev: MouseEvent) => {
      const target = ev.target as Element | null;
      const anchor = target?.closest?.('a');
      if (!anchor || !anchor.closest(SWITCHER_SELECTOR)) return;
      const rawHref = anchor.getAttribute('href');
      if (!rawHref) return;
      try {
        const resolved = new URL(rawHref, window.location.href);
        const base = (import.meta as ImportMeta & { env?: { BASE_URL?: string } }).env?.BASE_URL ?? '/';
        const chosen = resolveLocaleFromPathname(resolved.pathname, base);
        window.localStorage.setItem(LOCALE_STORAGE_KEY, chosen);
      } catch {
        // Ignore storage errors in restricted browsing modes.
      }
    },
    true,
  );
}

const theme: Theme = {
  extends: DefaultTheme,
  Layout,
  enhanceApp({ app }) {
    app.component('StudioLink', StudioLink);
    app.component('DocStructureTable', DocStructureTable);
    app.component('ContactForm', ContactForm);
    app.component('ChibiVDiagram', ChibiVDiagram);
    installLocaleSwitcherPersistence();
  },
};

export default theme;
