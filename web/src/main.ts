// SPDX-License-Identifier: Apache-2.0
import './styles.css';
import { NsxStudioApp } from './studioApp.js';

function boot(): void {
  const app = new NsxStudioApp(document);
  void app.start();
}

if (document.readyState === 'loading') {
  document.addEventListener('DOMContentLoaded', boot, { once: true });
} else {
  boot();
}
