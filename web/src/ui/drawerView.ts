// SPDX-License-Identifier: Apache-2.0
import type { CrossProbeSnapshot } from '@nsx/ui';
import type {
  FixItHint,
  NsxDiagnostic,
  SimulateResult,
  SourceLocation,
  VerifyPropertyEntryJson,
  VerifyResult,
} from '@nsx/wasm';
import {
  formatDiagnosticMessage,
  normalizeStudioPath,
  type FormattedMarkerDescriptor,
} from '../intelligence/formatters.js';
import type { DrawerTabId, RightViewMode, StudioDomRefs } from './domRefs.js';
import { STUDIO_CHROME_COPY } from './studioI18n.js';
import type { StudioLocale } from './tutorialData.js';

export interface DrawerActionCallbacks {
  onJumpToLocation: (file: string, line: number, column: number) => void;
  onApplyFixIt: (
    fixits: FixItHint[],
    fallbackFile: string,
    targetModelVersions?: ReadonlyMap<string, number>,
  ) => void;
}

export function mapPropertyVerdict(rawStatus: string): string {
  const normalized = rawStatus.trim().toUpperCase();
  if (normalized === 'SAT' || normalized === 'VIOLATED') {
    return 'VIOLATED';
  }
  if (normalized === 'PROVED') {
    return 'PROVED';
  }
  if (normalized === 'UNSAT' || normalized === 'SAFE') {
    return 'SAFE';
  }
  if (normalized === 'INCONCLUSIVE') {
    return 'INCONCLUSIVE';
  }
  return normalized || 'UNKNOWN';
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

export function setRightViewMode(
  refs: StudioDomRefs,
  mode: RightViewMode,
): void {
  refs.rightContent.setAttribute('data-view-mode', mode);
  refs.rightTabDiagram?.classList.toggle('nsx-active', mode === 'diagram');
  refs.rightTabWaveform?.classList.toggle('nsx-active', mode === 'waveform');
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
  locale: StudioLocale = 'en',
): void {
  const doc = refs.panelDiagnostics.ownerDocument;
  refs.diagCountBadge.textContent = String(markers.length);
  if (markers.length === 0) {
    const empty = doc.createElement('div');
    empty.className = 'nsx-empty-msg';
    empty.textContent = STUDIO_CHROME_COPY[locale].diagEmpty;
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
        callbacks.onApplyFixIt(m.fixits, m.file, m.targetModelVersions),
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
  locale: StudioLocale,
): HTMLElement {
  const row = doc.createElement('div');
  row.className = 'nsx-prop-row';

  const badge = doc.createElement('span');
  badge.className = 'nsx-verdict-badge';
  const verdict = mapPropertyVerdict(prop.status);
  badge.setAttribute('data-verdict', verdict);
  badge.textContent = verdict;

  const desc = doc.createElement('span');
  const rawDesc = prop.description ?? prop.kind;
  const tag = prop.req_id || prop.code;
  if (verdict === 'SAFE' || verdict === 'PROVED') {
    const okNote =
      locale === 'ja'
        ? `違反なし（検査項目: ${rawDesc}）`
        : locale === 'zh'
          ? `无冲突违例（已检查: ${rawDesc}）`
          : `no violation (checked: ${rawDesc})`;
    desc.textContent = `[${tag}] ${prop.target} — ${okNote}`;
  } else {
    const cycNote =
      verdict === 'VIOLATED' && typeof prop.violation_cycle === 'number'
        ? ` @ cycle ${prop.violation_cycle}`
        : '';
    desc.textContent = `[${tag}] ${prop.target}: ${rawDesc}${cycNote}`;
  }

  const left = doc.createElement('div');
  left.style.display = 'inline-flex';
  left.style.alignItems = 'center';
  left.style.gap = '8px';
  left.append(badge, desc);
  row.appendChild(left);

  const loc: SourceLocation | undefined =
    prop.primary_loc ?? prop.secondary_loc;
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

function createVerifyDiagnosticRow(
  doc: Document,
  diag: NsxDiagnostic,
  onJump: (file: string, line: number, column: number) => void,
): HTMLElement {
  const row = doc.createElement('div');
  row.className = 'nsx-diag-row';
  row.setAttribute('data-severity', diag.severity || 'error');

  const textSpan = doc.createElement('span');
  textSpan.textContent = formatDiagnosticMessage(diag);
  row.appendChild(textSpan);

  const cleanFile = normalizeStudioPath(diag.file);
  if (cleanFile) {
    row.appendChild(
      createLocationButton(
        doc,
        {
          file: cleanFile,
          line: Math.max(1, diag.line || 1),
          column: Math.max(1, diag.column || 1),
        },
        onJump,
      ),
    );
  }
  return row;
}

function renderVerifyErrorDrawer(
  refs: StudioDomRefs,
  doc: Document,
  result: VerifyResult,
  onJump: (file: string, line: number, column: number) => void,
): void {
  refs.verifyBadge.textContent = 'ERROR';
  refs.verifyBadge.setAttribute('data-verdict', 'ERROR');

  const header = doc.createElement('div');
  header.className = 'nsx-sim-summary';
  const detail =
    result.errorMessage ||
    (result.diagnostics.length > 0
      ? `${result.diagnostics.length} diagnostic(s) prevented verification`
      : 'Verification failed to run');
  const prefix = result.selectedModule
    ? `Module ${result.selectedModule}`
    : 'Verification could not run';
  header.textContent = `${prefix} · ERROR — ${detail}`;

  const list = doc.createElement('div');
  list.className = 'nsx-diag-list';
  if (result.errorMessage && result.diagnostics.length === 0) {
    const errRow = doc.createElement('div');
    errRow.className = 'nsx-diag-row';
    errRow.setAttribute('data-severity', 'error');
    errRow.textContent = result.errorMessage;
    list.appendChild(errRow);
  }
  for (const diag of result.diagnostics) {
    list.appendChild(createVerifyDiagnosticRow(doc, diag, onJump));
  }
  refs.panelVerify.replaceChildren(header, list);
}

export function renderVerifyDrawer(
  refs: StudioDomRefs,
  result: VerifyResult | null,
  onJump: (file: string, line: number, column: number) => void,
  locale: StudioLocale = 'en',
): void {
  const doc = refs.panelVerify.ownerDocument;
  if (!result) {
    refs.verifyBadge.textContent = 'IDLE';
    refs.verifyBadge.removeAttribute('data-verdict');
    const msg = doc.createElement('div');
    msg.className = 'nsx-empty-msg';
    msg.textContent = STUDIO_CHROME_COPY[locale].verifyEmpty;
    refs.panelVerify.replaceChildren(msg);
    return;
  }

  if (!result.ok) {
    renderVerifyErrorDrawer(refs, doc, result, onJump);
    return;
  }

  const verdict = result.overallStatus
    ? mapPropertyVerdict(result.overallStatus)
    : result.passed
      ? 'SAFE'
      : 'VIOLATED';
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
    list.appendChild(createPropertyRow(doc, prop, onJump, locale));
  }
  refs.panelVerify.replaceChildren(header, list);
}

export function renderSimDrawer(
  refs: StudioDomRefs,
  result: SimulateResult | null,
  locale: StudioLocale = 'en',
): void {
  if (!result) {
    refs.simBadge.textContent = 'IDLE';
    refs.simBadge.removeAttribute('data-verdict');
    refs.simSummary.textContent = STUDIO_CHROME_COPY[locale].simEmpty;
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
