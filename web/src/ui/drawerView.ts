// SPDX-License-Identifier: Apache-2.0
import type { CrossProbeSnapshot } from '@nsx/ui';
import type {
  FixItHint,
  SimulateResult,
  SourceLocation,
  VerifyPropertyEntryJson,
  VerifyResult,
} from '@nsx/wasm';
import type { FormattedMarkerDescriptor } from '../intelligence/formatters.js';
import type { DrawerTabId, RightViewMode, StudioDomRefs } from './domRefs.js';

export interface DrawerActionCallbacks {
  onJumpToLocation: (file: string, line: number, column: number) => void;
  onApplyFixIt: (fixits: FixItHint[], fallbackFile: string) => void;
}

export function setActiveDrawerTab(refs: StudioDomRefs, tab: DrawerTabId): void {
  const entries: Array<[DrawerTabId, HTMLButtonElement, HTMLElement]> = [
    ['diagnostics', refs.drawerTabDiagnostics, refs.panelDiagnostics],
    ['verify', refs.drawerTabVerify, refs.panelVerify],
    ['sim', refs.drawerTabSim, refs.panelSim],
  ];
  for (const [id, btn, panel] of entries) {
    const active = id === tab;
    btn.classList.toggle('nsx-active', active);
    panel.hidden = !active;
  }
}

export function setRightViewMode(refs: StudioDomRefs, mode: RightViewMode): void {
  refs.rightContent.setAttribute('data-view-mode', mode);
  refs.rightTabVisual.classList.toggle('nsx-active', mode === 'visual');
  refs.rightTabSv.classList.toggle('nsx-active', mode === 'sv');
  refs.rightTabSplit.classList.toggle('nsx-active', mode === 'split');
}

function createLocationButton(
  doc: Document,
  loc: { file: string; line: number; column: number },
  onJump: (file: string, line: number, column: number) => void,
): HTMLButtonElement {
  const btn = doc.createElement('button');
  btn.type = 'button';
  btn.className = 'nsx-loc-link';
  btn.textContent = `${loc.file}:${loc.line}:${loc.column}`;
  btn.addEventListener('click', () => onJump(loc.file, loc.line, loc.column));
  return btn;
}

export function renderDiagnosticsDrawer(
  refs: StudioDomRefs,
  markers: readonly FormattedMarkerDescriptor[],
  callbacks: DrawerActionCallbacks,
): void {
  const doc = refs.panelDiagnostics.ownerDocument;
  refs.diagCountBadge.textContent = String(markers.length);
  if (markers.length === 0) {
    const empty = doc.createElement('div');
    empty.className = 'nsx-empty-msg';
    empty.textContent = 'No compiler errors or W5xxx lint warnings.';
    refs.panelDiagnostics.replaceChildren(empty);
    return;
  }

  const list = doc.createElement('div');
  list.className = 'nsx-diag-list';
  for (const m of markers) {
    const row = doc.createElement('div');
    row.className = 'nsx-diag-row';
    row.setAttribute('data-severity', m.severity);

    const textSpan = doc.createElement('span');
    textSpan.textContent = m.message;
    row.appendChild(textSpan);

    const rightGroup = doc.createElement('div');
    rightGroup.style.display = 'inline-flex';
    rightGroup.style.alignItems = 'center';
    rightGroup.style.gap = '8px';

    if (m.fixits.length > 0) {
      const fixBtn = doc.createElement('button');
      fixBtn.type = 'button';
      fixBtn.className = 'nsx-action-btn nsx-btn-small';
      fixBtn.setAttribute('data-testid', 'btn-apply-fixit');
      fixBtn.textContent = 'Quick Fix';
      fixBtn.addEventListener('click', () =>
        callbacks.onApplyFixIt(m.fixits, m.file),
      );
      rightGroup.appendChild(fixBtn);
    }

    rightGroup.appendChild(
      createLocationButton(
        doc,
        { file: m.file, line: m.startLineNumber, column: m.startColumn },
        callbacks.onJumpToLocation,
      ),
    );
    row.appendChild(rightGroup);
    list.appendChild(row);
  }
  refs.panelDiagnostics.replaceChildren(list);
}

function createPropertyRow(
  doc: Document,
  prop: VerifyPropertyEntryJson,
  onJump: (file: string, line: number, column: number) => void,
): HTMLElement {
  const row = doc.createElement('div');
  row.className = 'nsx-prop-row';

  const badge = doc.createElement('span');
  badge.className = 'nsx-verdict-badge';
  const verdict =
    prop.status === 'SAT' || prop.status === 'VIOLATED'
      ? 'VIOLATED'
      : prop.status === 'PROVED'
        ? 'PROVED'
        : 'SAFE';
  badge.setAttribute('data-verdict', verdict);
  badge.textContent = verdict;

  const desc = doc.createElement('span');
  const cycNote =
    typeof prop.violation_cycle === 'number'
      ? ` @ cycle ${prop.violation_cycle}`
      : '';
  desc.textContent = `[${prop.req_id || prop.code}] ${prop.target}: ${prop.description ?? prop.kind}${cycNote}`;

  const left = doc.createElement('div');
  left.style.display = 'inline-flex';
  left.style.alignItems = 'center';
  left.style.gap = '8px';
  left.append(badge, desc);
  row.appendChild(left);

  const loc: SourceLocation | undefined = prop.primary_loc ?? prop.secondary_loc;
  if (loc && loc.file) {
    row.appendChild(
      createLocationButton(
        doc,
        { file: loc.file, line: loc.line || 1, column: loc.column || 1 },
        onJump,
      ),
    );
  }
  return row;
}

export function renderVerifyDrawer(
  refs: StudioDomRefs,
  result: VerifyResult | null,
  onJump: (file: string, line: number, column: number) => void,
): void {
  const doc = refs.panelVerify.ownerDocument;
  if (!result) {
    refs.verifyBadge.textContent = 'IDLE';
    refs.verifyBadge.removeAttribute('data-verdict');
    const msg = doc.createElement('div');
    msg.className = 'nsx-empty-msg';
    msg.textContent = 'Click "Verify (SMT)" to run Bitwuzla formal safety verification.';
    refs.panelVerify.replaceChildren(msg);
    return;
  }

  const verdict = result.overallStatus || (result.passed ? 'SAFE' : 'VIOLATED');
  refs.verifyBadge.textContent = verdict;
  refs.verifyBadge.setAttribute('data-verdict', verdict);

  const header = doc.createElement('div');
  header.className = 'nsx-sim-summary';
  const modeLabel = result.report?.prove ? 'k-induction' : 'BMC';
  const boundLabel = result.report?.bound ?? '';
  const cycText =
    result.violationCycle !== null
      ? ` — Counterexample at Cycle ${result.violationCycle}`
      : '';
  header.textContent = `Module ${result.selectedModule} · ${verdict} (${modeLabel}, bound=${boundLabel})${cycText}`;

  const list = doc.createElement('div');
  list.className = 'nsx-prop-list';
  for (const prop of result.report?.properties ?? []) {
    list.appendChild(createPropertyRow(doc, prop, onJump));
  }
  refs.panelVerify.replaceChildren(header, list);
}

export function renderSimDrawer(
  refs: StudioDomRefs,
  result: SimulateResult | null,
): void {
  if (!result) {
    refs.simBadge.textContent = 'IDLE';
    refs.simBadge.removeAttribute('data-verdict');
    refs.simSummary.textContent =
      'Click "Simulate" to run cycle-accurate 4-state simulation.';
    refs.simStdout.textContent = '';
    return;
  }
  const badge = result.ok && result.passed ? 'PASSED' : 'FAILED';
  refs.simBadge.textContent = badge;
  refs.simBadge.setAttribute('data-verdict', badge);
  refs.simSummary.textContent = `Module ${result.selectedModule} · ${badge} (${result.stopReason}, ${result.cyclesExecuted} cycles)`;
  refs.simStdout.textContent =
    result.stdout.trim() || '(No _display / _monitor console output)';
}

export function updateEngineStatusPill(
  refs: StudioDomRefs,
  state: 'booting' | 'ready' | 'running' | 'error',
  label: string,
): void {
  refs.engineState.setAttribute('data-state', state);
  refs.engineState.textContent = label;
  refs.btnCancel.hidden = state !== 'running';
}

export function updateCrossProbeStatus(
  refs: StudioDomRefs,
  snap: CrossProbeSnapshot,
): void {
  const parts: string[] = [`Cycle ${snap.selectedCycle}`];
  if (snap.activeSymbolName) {
    parts.unshift(`Symbol: ${snap.activeSymbolName}`);
  } else if (snap.highlightedNodeIds.length > 0) {
    parts.unshift(`Nodes: ${snap.highlightedNodeIds.length}`);
  } else if (snap.highlightedSignalIds.length > 0) {
    parts.unshift(`Signals: ${snap.highlightedSignalIds.length}`);
  }
  refs.crossProbeStatus.textContent = parts.join(' · ');
}
