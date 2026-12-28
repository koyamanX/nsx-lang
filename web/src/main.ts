// SPDX-License-Identifier: Apache-2.0
import './styles.css';
import { configureMonacoWorkers, monaco } from './monacoCore.js';
import { NsxStudioApp } from './studioApp.js';

function boot(): void {
  configureMonacoWorkers();
  const app = new NsxStudioApp(document, monaco);
  void app.start();
}

if (document.readyState === 'loading') {
  document.addEventListener('DOMContentLoaded', boot, { once: true });
} else {
  boot();
}
