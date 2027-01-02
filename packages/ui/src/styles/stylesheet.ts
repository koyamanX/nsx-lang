// SPDX-License-Identifier: Apache-2.0

export const DIAGRAM_SVG_CSS = `
.nsx-bg { fill: #ffffff; }
.nsx-title { font-family: monospace, sans-serif; font-size: 14px; font-weight: bold; fill: #0f172a; }
.nsx-legend-text { font-family: monospace, sans-serif; font-size: 11px; fill: #334155; }
.nsx-node { cursor: pointer; }
.nsx-node-shape { stroke-width: 1.6; }
.nsx-node-instance .nsx-node-shape { fill: #f8fafc; stroke: #1e293b; }
.nsx-node-boundary .nsx-node-shape { fill: #eff6ff; stroke: #2563eb; }
.nsx-node-control .nsx-node-shape { fill: #fdf4ff; stroke: #9333ea; stroke-dasharray: 5,3; }
.nsx-node-state .nsx-node-shape { fill: #f0fdf4; stroke: #15803d; }
.nsx-node-flow .nsx-node-shape { fill: #fffbeb; stroke: #b45309; }
.nsx-node-act-start .nsx-node-shape { fill: #0f172a; stroke: #1e293b; }
.nsx-node-act-start .nsx-label { fill: #f8fafc; font-weight: bold; }
.nsx-node-act-fork .nsx-node-shape { fill: #334155; stroke: #0f172a; }
.nsx-node-act-trigger-comb .nsx-node-shape { fill: #e0f2fe; stroke: #0284c7; }
.nsx-node-act-trigger-func .nsx-node-shape { fill: #fdf4ff; stroke: #9333ea; }
.nsx-node-act-trigger-state .nsx-node-shape { fill: #dcfce7; stroke: #15803d; }
.nsx-node-act-trigger-proc .nsx-node-shape { fill: #fef3c7; stroke: #b45309; }
.nsx-node-act-trigger-branch .nsx-node-shape { fill: #f1f5f9; stroke: #475569; }
.nsx-node-act-decision .nsx-node-shape { fill: #fffbeb; stroke: #d97706; }
.nsx-node-act-reg .nsx-node-shape { fill: #f0fdf4; stroke: #059669; }
.nsx-node-act-comb .nsx-node-shape { fill: #f0f9ff; stroke: #0284c7; }
.nsx-node-act-call .nsx-node-shape { fill: #faf5ff; stroke: #9333ea; }
.nsx-act-tag { font-family: monospace, sans-serif; font-size: 9px; font-weight: bold; fill: #64748b; }
.nsx-act-line { font-family: monospace, sans-serif; font-size: 11px; fill: #0f172a; }
.nsx-edge-label-bg { fill: #ffffff; fill-opacity: 0.9; }
.nsx-node.nsx-highlighted .nsx-node-shape { stroke: #f59e0b; stroke-width: 3; }
.nsx-node.nsx-live-active-node .nsx-node-shape { stroke: #10b981; stroke-width: 3; fill: #ecfdf5; }
.nsx-live-glow-ring { fill: none; stroke: #34d399; stroke-width: 4; stroke-opacity: 0.45; }
.nsx-port { cursor: pointer; }
.nsx-port-data { fill: #1e293b; stroke: #ffffff; stroke-width: 1; }
.nsx-port-control { fill: #9333ea; stroke: #ffffff; stroke-width: 1; }
.nsx-port.nsx-highlighted .nsx-port-data, .nsx-port.nsx-highlighted .nsx-port-control { fill: #f59e0b; stroke: #0f172a; stroke-width: 1.5; }
.nsx-edge-group { cursor: pointer; }
.nsx-edge-data { fill: none; stroke: #1e293b; stroke-width: 1.8; }
.nsx-edge-control { fill: none; stroke: #9333ea; stroke-width: 1.8; stroke-dasharray: 6,4; }
.nsx-edge-transition { fill: none; stroke: #15803d; stroke-width: 1.8; }
.nsx-edge-flow { fill: none; stroke: #b45309; stroke-width: 1.8; }
.nsx-edge-group.nsx-highlighted path { stroke: #f59e0b; stroke-width: 3; }
.nsx-edge-group.nsx-live-active-edge path { stroke: #10b981; stroke-width: 2.8; }
.nsx-label { font-family: monospace, sans-serif; font-size: 12px; fill: #0f172a; }
.nsx-subchip { font-family: monospace, sans-serif; font-size: 9px; fill: #475569; }
.nsx-port-label { font-family: monospace, sans-serif; font-size: 10px; fill: #334155; }
.nsx-edge-label { font-family: monospace, sans-serif; font-size: 11px; fill: #1e293b; }
.nsx-live-pill-normal { fill: #0f172a; stroke: #38bdf8; stroke-width: 1; }
.nsx-live-pill-x { fill: #fef2f2; stroke: #dc2626; stroke-width: 1.4; }
.nsx-live-pill-z { fill: #fffbeb; stroke: #d97706; stroke-width: 1.4; }
.nsx-live-pill-active { fill: #ecfdf5; stroke: #059669; stroke-width: 1.4; }
.nsx-live-text-normal { font-family: monospace, sans-serif; font-size: 9.5px; font-weight: bold; fill: #f8fafc; }
.nsx-live-text-x { font-family: monospace, sans-serif; font-size: 9.5px; font-weight: bold; fill: #b91c1c; }
.nsx-live-text-z { font-family: monospace, sans-serif; font-size: 9.5px; font-weight: bold; fill: #b45309; }
.nsx-live-text-active { font-family: monospace, sans-serif; font-size: 9.5px; font-weight: bold; fill: #047857; }
`.trim();

export const WAVEFORM_SVG_CSS = `
.nsx-wave-bg { fill: #ffffff; }
.nsx-wave-header-bg { fill: #f1f5f9; stroke: #cbd5e1; stroke-width: 1; }
.nsx-wave-title { font-family: monospace, sans-serif; font-size: 12px; font-weight: bold; fill: #0f172a; }
.nsx-wave-ruler-tick { stroke: #94a3b8; stroke-width: 1; }
.nsx-wave-grid-line { stroke: #f1f5f9; stroke-width: 1; }
.nsx-wave-ruler-text { font-family: monospace, sans-serif; font-size: 10px; fill: #475569; }
.nsx-wave-row-even { fill: #ffffff; }
.nsx-wave-row-odd { fill: #f8fafc; }
.nsx-wave-row.nsx-highlighted .nsx-wave-row-bg { fill: #fef3c7; stroke: #f59e0b; stroke-width: 1.5; }
.nsx-wave-sig-name { font-family: monospace, sans-serif; font-size: 11px; fill: #0f172a; cursor: pointer; }
.nsx-wave-sig-scope { font-family: monospace, sans-serif; font-size: 9.5px; fill: #64748b; }
.nsx-wave-sig-val { font-family: monospace, sans-serif; font-size: 10.5px; font-weight: bold; fill: #0f172a; }
.nsx-wave-sig-val-x { fill: #dc2626; }
.nsx-wave-sig-val-z { fill: #d97706; }
.nsx-wave-radix-pill { fill: #e2e8f0; stroke: #94a3b8; stroke-width: 0.8; cursor: pointer; }
.nsx-wave-radix-text { font-family: monospace, sans-serif; font-size: 9px; font-weight: bold; fill: #334155; cursor: pointer; }
.nsx-wave-toggle { font-family: monospace, sans-serif; font-size: 11px; font-weight: bold; fill: #2563eb; cursor: pointer; }
.nsx-wave-step { fill: none; stroke: #0284c7; stroke-width: 2; }
.nsx-wave-step-high-fill { fill: #e0f2fe; fill-opacity: 0.45; }
.nsx-wave-x-box { fill: url(#nsx-wave-hatch-x); stroke: #dc2626; stroke-width: 1.5; }
.nsx-wave-z-line { fill: none; stroke: #d97706; stroke-width: 2.2; stroke-dasharray: 5,3; }
.nsx-wave-z-box { fill: #fffbeb; stroke: #d97706; stroke-width: 1.4; stroke-dasharray: 4,2; }
.nsx-wave-bus { fill: #f0f9ff; stroke: #0369a1; stroke-width: 1.5; }
.nsx-wave-bus-fsm { fill: #ecfdf5; stroke: #047857; stroke-width: 1.6; }
.nsx-wave-bus-struct { fill: #eef2ff; stroke: #4338ca; stroke-width: 1.5; }
.nsx-wave-bus-x { fill: url(#nsx-wave-hatch-x); stroke: #dc2626; stroke-width: 1.6; }
.nsx-wave-bus-text { font-family: monospace, sans-serif; font-size: 10px; fill: #0f172a; }
.nsx-wave-bus-text-x { font-family: monospace, sans-serif; font-size: 10px; font-weight: bold; fill: #b91c1c; }
.nsx-wave-bus-text-z { font-family: monospace, sans-serif; font-size: 10px; font-weight: bold; fill: #b45309; }
.nsx-wave-proc-idle { stroke: #94a3b8; stroke-width: 1.4; stroke-dasharray: 3,3; }
.nsx-wave-proc-active { fill: #d1fae5; stroke: #059669; stroke-width: 1.8; }
.nsx-wave-proc-text { font-family: monospace, sans-serif; font-size: 9.5px; font-weight: bold; fill: #065f46; }
.nsx-wave-cursor-primary-line { stroke: #2563eb; stroke-width: 2; }
.nsx-wave-cursor-secondary-line { stroke: #9333ea; stroke-width: 2; stroke-dasharray: 5,3; }
.nsx-wave-cursor-span { fill: #ede9fe; fill-opacity: 0.35; }
.nsx-wave-violation-line { stroke: #dc2626; stroke-width: 1.6; stroke-dasharray: 3,3; }
.nsx-wave-hit-col { fill: transparent; cursor: crosshair; }
`.trim();

const WORKSPACE_LAYOUT_CSS = `
.nsx-ui-workspace {
  --nsx-ui-bg: #ffffff;
  --nsx-ui-panel-bg: #f8fafc;
  --nsx-ui-border: #cbd5e1;
  --nsx-ui-fg: #0f172a;
  --nsx-ui-muted: #475569;
  --nsx-ui-accent: #2563eb;
  --nsx-ui-highlight: #f59e0b;
  --nsx-ui-active-glow: #10b981;
  --nsx-ui-danger-x: #dc2626;
  --nsx-ui-warn-z: #d97706;
  display: flex;
  flex-direction: column;
  gap: 8px;
  font-family: ui-monospace, SFMono-Regular, Menlo, Monaco, Consolas, monospace;
  color: var(--nsx-ui-fg);
  background: var(--nsx-ui-bg);
  border: 1px solid var(--nsx-ui-border);
  border-radius: 8px;
  padding: 8px;
  box-sizing: border-box;
}
.nsx-ui-toolbar {
  display: flex;
  flex-wrap: wrap;
  align-items: center;
  justify-content: space-between;
  gap: 8px;
  padding: 6px 8px;
  background: var(--nsx-ui-panel-bg);
  border: 1px solid var(--nsx-ui-border);
  border-radius: 6px;
}
.nsx-ui-toolbar-group { display: flex; align-items: center; gap: 4px; }
.nsx-ui-btn {
  font-family: inherit;
  font-size: 12px;
  padding: 4px 8px;
  border-radius: 4px;
  border: 1px solid var(--nsx-ui-border);
  background: var(--nsx-ui-bg);
  color: var(--nsx-ui-fg);
  cursor: pointer;
}
.nsx-ui-btn[aria-pressed="true"], .nsx-ui-btn.nsx-ui-btn-active {
  background: var(--nsx-ui-accent);
  border-color: var(--nsx-ui-accent);
  color: #ffffff;
}
.nsx-ui-panes {
  display: grid;
  grid-template-rows: minmax(220px, 1fr) minmax(200px, 1fr);
  gap: 8px;
}
.nsx-ui-diagram-pane, .nsx-ui-waveform-pane {
  overflow: auto;
  border: 1px solid var(--nsx-ui-border);
  border-radius: 6px;
  background: var(--nsx-ui-bg);
}
.nsx-ui-diagram-pane svg, .nsx-ui-waveform-pane svg {
  display: block;
  user-select: none;
}
.nsx-ui-readout { font-size: 12px; color: var(--nsx-ui-muted); padding: 0 4px; }
`.trim();

export const NSX_UI_STYLESHEET = [
  WORKSPACE_LAYOUT_CSS,
  DIAGRAM_SVG_CSS,
  WAVEFORM_SVG_CSS,
].join('\n');
