// SPDX-License-Identifier: Apache-2.0
import {
  CrossProbeController,
  mountNsxWorkspace,
  type MountedNsxWorkspace,
} from '@nsx/ui';
import type {
  HostToWebviewMessage,
  NsxPanelRole,
  WebviewToHostMessage,
} from '../panels/protocol.js';
import { createWebviewSyncBridge } from '../panels/webviewStateSync.js';

interface VsCodeWebviewApi {
  postMessage(msg: WebviewToHostMessage): void;
}

declare function acquireVsCodeApi(): VsCodeWebviewApi;

function detectRole(): NsxPanelRole {
  const attr = document.body?.getAttribute('data-nsx-role');
  return attr === 'waveform' ? 'waveform' : 'diagram';
}

function updateHeaderBanner(
  store: CrossProbeController,
  moduleName: string,
  role: NsxPanelRole,
): void {
  const badgeEl = document.getElementById('nsx-module-badge');
  const violationEl = document.getElementById('nsx-violation-banner');
  if (badgeEl) {
    const labelPrefix = role === 'waveform' ? 'Waveform' : 'Diagram';
    badgeEl.textContent = moduleName ? `${labelPrefix}: ${moduleName}` : labelPrefix;
  }
  if (!violationEl) return;
  const wf = store.getPresentedWaveform()?.waveform;
  if (wf && typeof wf.violationCycle === 'number') {
    const prop = wf.violatedProperty;
    const codeText = prop?.code ? `[${prop.code}] ` : '';
    const descText = prop?.description ?? 'Safety property violated';
    violationEl.textContent = `✗ VIOLATED @ Cycle ${wf.violationCycle}: ${codeText}${descText}`;
    violationEl.hidden = false;
  } else {
    violationEl.textContent = '';
    violationEl.hidden = true;
  }
}

function bootNsxWebview(): void {
  const vscodeApi = acquireVsCodeApi();
  const role = detectRole();
  const hostEl = document.getElementById('nsx-workspace-host');
  if (!hostEl) return;

  const bridge = createWebviewSyncBridge(role, (msg) => vscodeApi.postMessage(msg));
  const mounted: MountedNsxWorkspace = mountNsxWorkspace(hostEl, {
    store: bridge.store,
    injectStyles: false,
  });

  window.addEventListener('message', (event: MessageEvent<HostToWebviewMessage>) => {
    const msg = event.data;
    if (!msg || typeof msg.type !== 'string') return;

    bridge.receiveHostMessage(msg, () => {
      if (msg.type === 'hydrate') {
        updateHeaderBanner(bridge.store, msg.moduleName, role);
        mounted.render();
      }
    });
  });

  vscodeApi.postMessage({ type: 'ready', role });
}

bootNsxWebview();
