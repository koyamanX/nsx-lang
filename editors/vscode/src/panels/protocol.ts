// SPDX-License-Identifier: Apache-2.0
import type {
  DebugMapJson,
  DiagramElementTarget,
  DiagramGraphJson,
  DiagramKind,
  SimWaveformJson,
  SourceLocation,
  VerifyWaveformJson,
} from '@nsx/ui';

export type { DiagramElementTarget };

export type NsxPanelRole = 'diagram' | 'waveform';

export type RawWaveformPayload = SimWaveformJson | VerifyWaveformJson | string;

export type HostToWebviewMessage =
  | {
      type: 'hydrate';
      role: NsxPanelRole;
      moduleName: string;
      diagrams: Partial<Record<DiagramKind, DiagramGraphJson>>;
      activeDiagramKind: DiagramKind;
      waveform: RawWaveformPayload | null;
      debugMap: DebugMapJson | null;
      selectedCycle: number;
      secondaryCycle: number | null;
      selectedSource?: SourceLocation | null;
      selectedSignalName?: string | null;
      selectedDiagramTarget?: DiagramElementTarget | null;
    }
  | {
      type: 'selectSourceLocation';
      file: string;
      line: number;
      column: number;
    }
  | {
      type: 'selectSignal';
      signalName: string;
    }
  | {
      type: 'selectDiagramElement';
      target: DiagramElementTarget;
      diagramKind?: DiagramKind;
    }
  | {
      type: 'setCycle';
      cycle: number;
      secondaryCycle: number | null;
    }
  | {
      type: 'setDiagramKind';
      kind: DiagramKind;
    };

export type WebviewToHostMessage =
  | {
      type: 'ready';
      role: NsxPanelRole;
    }
  | {
      type: 'navigateToSource';
      file: string;
      line: number;
      column: number;
      symbolName?: string;
      origin: NsxPanelRole;
    }
  | {
      type: 'selectSignal';
      signalName: string;
      origin: NsxPanelRole;
    }
  | {
      type: 'selectDiagramElement';
      target: DiagramElementTarget;
      diagramKind: DiagramKind;
      origin: NsxPanelRole;
    }
  | {
      type: 'setCycle';
      cycle: number;
      secondaryCycle: number | null;
      origin: NsxPanelRole;
    }
  | {
      type: 'setDiagramKind';
      kind: DiagramKind;
      origin: NsxPanelRole;
    };

export interface WebviewHtmlBuildOptions {
  role: NsxPanelRole;
  title: string;
  cspSource: string;
  scriptUri: string;
  styleUri: string;
  nonce: string;
}

function escapeHtmlAttr(text: string): string {
  return text
    .replace(/&/g, '&amp;')
    .replace(/</g, '&lt;')
    .replace(/>/g, '&gt;')
    .replace(/"/g, '&quot;');
}

export function buildWebviewHtml(opts: WebviewHtmlBuildOptions): string {
  const csp = [
    "default-src 'none'",
    `img-src ${opts.cspSource} data:`,
    `style-src ${opts.cspSource}`,
    `script-src 'nonce-${escapeHtmlAttr(opts.nonce)}'`,
  ].join('; ');

  return [
    '<!DOCTYPE html>',
    '<html lang="en">',
    '<head>',
    '  <meta charset="UTF-8"/>',
    `  <meta http-equiv="Content-Security-Policy" content="${csp}"/>`,
    '  <meta name="viewport" content="width=device-width, initial-scale=1.0"/>',
    `  <title>${escapeHtmlAttr(opts.title)}</title>`,
    `  <link rel="stylesheet" href="${escapeHtmlAttr(opts.styleUri)}"/>`,
    '</head>',
    `<body data-nsx-role="${escapeHtmlAttr(opts.role)}">`,
    '  <header id="nsx-panel-header" class="nsx-vscode-header">',
    '    <span id="nsx-module-badge" class="nsx-vscode-badge">NSX</span>',
    '    <span id="nsx-violation-banner" class="nsx-vscode-violation" hidden></span>',
    '  </header>',
    '  <main id="nsx-workspace-host" class="nsx-vscode-host"></main>',
    `  <script nonce="${escapeHtmlAttr(opts.nonce)}" src="${escapeHtmlAttr(opts.scriptUri)}"></script>`,
    '</body>',
    '</html>',
    '',
  ].join('\n');
}
