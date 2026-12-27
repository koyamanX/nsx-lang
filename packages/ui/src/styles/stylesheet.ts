// SPDX-License-Identifier: Apache-2.0

export const NSX_UI_STYLESHEET = `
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
