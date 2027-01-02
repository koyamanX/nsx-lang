// SPDX-License-Identifier: Apache-2.0
import {
  CrossProbeController,
  type CrossProbeStoreOptions,
} from './crossprobe/store.js';
import { NSX_UI_STYLESHEET } from './styles/stylesheet.js';
import type { DiagramKind } from './types.js';
import { fmtSvgNum, getOwnRecordValue } from './utils/xml.js';

export interface MountNsxWorkspaceOptions extends CrossProbeStoreOptions {
  store?: CrossProbeController;
  injectStyles?: boolean;
}

export interface MountedNsxWorkspace {
  readonly store: CrossProbeController;
  readonly rootElement: HTMLElement;
  readonly diagramPane: HTMLElement;
  readonly waveformPane: HTMLElement;
  render(): void;
  destroy(): void;
}

interface CapturedFocusTarget {
  isRoot: boolean;
  toolbarAction: string | null;
  diagramKind: string | null;
  waveAction: string | null;
  signalId: string | null;
  cycle: string | null;
  portId: string | null;
  edgeId: string | null;
  nodeId: string | null;
}

function isDescendantOrSelf(candidate: Element | null, ancestor: Element): boolean {
  let cur: Element | null = candidate;
  while (cur) {
    if (cur === ancestor) {
      return true;
    }
    cur = cur.parentElement;
  }
  return false;
}

function findAncestorWithAttr(
  start: Element | null,
  stopAt: Element,
  attr: string,
): Element | null {
  let cur: Element | null = start;
  while (cur && cur !== stopAt) {
    if (cur.hasAttribute(attr)) {
      return cur;
    }
    cur = cur.parentElement;
  }
  if (cur === stopAt && cur.hasAttribute(attr)) {
    return cur;
  }
  return null;
}

function injectWorkspaceStyles(doc: Document, container: HTMLElement): void {
  const head = doc.head;
  const host: Element = head ?? container;
  if (host.querySelector('style[data-nsx-ui-styles="true"]')) {
    return;
  }
  const styleEl = doc.createElement('style');
  styleEl.setAttribute('data-nsx-ui-styles', 'true');
  styleEl.textContent = NSX_UI_STYLESHEET;
  host.appendChild(styleEl);
}

function createToolbarButton(
  doc: Document,
  action: string,
  label: string,
  extraAttrs: Record<string, string> = {},
): HTMLButtonElement {
  const btn = doc.createElement('button');
  btn.setAttribute('type', 'button');
  btn.className = 'nsx-ui-btn';
  btn.setAttribute('data-toolbar-action', action);
  for (const [k, v] of Object.entries(extraAttrs)) {
    btn.setAttribute(k, v);
  }
  btn.textContent = label;
  return btn;
}

function captureFocusWithinRoot(doc: Document, root: HTMLElement): {
  element: Element | null;
  descriptor: CapturedFocusTarget | null;
} {
  const active = ((doc as { activeElement?: Element | null }).activeElement ?? null) as Element | null;
  if (!isDescendantOrSelf(active, root) || !active) {
    return { element: null, descriptor: null };
  }
  return {
    element: active,
    descriptor: {
      isRoot: active === root,
      toolbarAction: active.getAttribute('data-toolbar-action'),
      diagramKind: active.getAttribute('data-diagram-kind'),
      waveAction: active.getAttribute('data-action'),
      signalId: active.getAttribute('data-signal-id'),
      cycle: active.getAttribute('data-cycle'),
      portId: active.getAttribute('data-port-id'),
      edgeId: active.getAttribute('data-edge-id'),
      nodeId: active.getAttribute('data-node-id'),
    },
  };
}

function findMatchingFocusTarget(
  root: HTMLElement,
  toolbar: HTMLElement,
  diagramPane: HTMLElement,
  waveformPane: HTMLElement,
  desc: CapturedFocusTarget,
): HTMLElement {
  if (desc.isRoot) {
    return root;
  }
  if (desc.toolbarAction) {
    const buttons = toolbar.querySelectorAll('[data-toolbar-action]');
    for (const el of buttons) {
      if (
        el.getAttribute('data-toolbar-action') === desc.toolbarAction &&
        (desc.diagramKind === null || el.getAttribute('data-diagram-kind') === desc.diagramKind)
      ) {
        return el as HTMLElement;
      }
    }
  }
  if (desc.waveAction || desc.signalId || desc.cycle) {
    const candidates = desc.waveAction
      ? waveformPane.querySelectorAll('[data-action]')
      : desc.signalId
        ? waveformPane.querySelectorAll('[data-signal-id]')
        : waveformPane.querySelectorAll('[data-cycle]');
    for (const el of candidates) {
      if (
        (desc.waveAction === null || el.getAttribute('data-action') === desc.waveAction) &&
        (desc.signalId === null || el.getAttribute('data-signal-id') === desc.signalId) &&
        (desc.cycle === null || el.getAttribute('data-cycle') === desc.cycle)
      ) {
        return el as HTMLElement;
      }
    }
  }
  for (const [attr, val] of [
    ['data-port-id', desc.portId],
    ['data-edge-id', desc.edgeId],
    ['data-node-id', desc.nodeId],
  ] as const) {
    if (val) {
      for (const el of diagramPane.querySelectorAll(`[${attr}]`)) {
        if (el.getAttribute(attr) === val) {
          return el as HTMLElement;
        }
      }
    }
  }
  return root;
}

export function mountNsxWorkspace(
  container: HTMLElement,
  options: MountNsxWorkspaceOptions = {},
): MountedNsxWorkspace {
  const doc = container.ownerDocument ?? globalThis.document;
  if (!doc) {
    throw new Error('mountNsxWorkspace requires an HTMLElement attached to a Document');
  }

  const store = options.store ?? new CrossProbeController(options);
  if (options.injectStyles !== false) {
    injectWorkspaceStyles(doc, container);
  }

  const explicitViewportW = options.diagramViewport?.viewportWidth;
  const explicitViewportH = options.diagramViewport?.viewportHeight;

  const root = doc.createElement('div');
  root.className = 'nsx-ui-workspace';
  root.setAttribute('tabindex', '0');

  const toolbar = doc.createElement('div');
  toolbar.className = 'nsx-ui-toolbar';

  const viewsGroup = doc.createElement('div');
  viewsGroup.className = 'nsx-ui-toolbar-group';
  viewsGroup.setAttribute('data-toolbar-group', 'views');

  const viewportGroup = doc.createElement('div');
  viewportGroup.className = 'nsx-ui-toolbar-group';
  viewportGroup.setAttribute('data-toolbar-group', 'viewport');
  viewportGroup.replaceChildren(
    createToolbarButton(doc, 'zoom-out', '−'),
    createToolbarButton(doc, 'zoom-in', '+'),
    createToolbarButton(doc, 'zoom-fit', 'Fit'),
    createToolbarButton(doc, 'zoom-reset', '1:1'),
  );

  const cycleGroup = doc.createElement('div');
  cycleGroup.className = 'nsx-ui-toolbar-group';
  cycleGroup.setAttribute('data-toolbar-group', 'cycle');
  const prevCycleBtn = createToolbarButton(doc, 'prev-cycle', '◀');
  const cycleReadoutEl = doc.createElement('span');
  cycleReadoutEl.className = 'nsx-ui-readout';
  cycleReadoutEl.setAttribute('data-nsx-readout', 'cycle');
  const nextCycleBtn = createToolbarButton(doc, 'next-cycle', '▶');
  const deltaReadoutEl = doc.createElement('span');
  deltaReadoutEl.className = 'nsx-ui-readout';
  deltaReadoutEl.setAttribute('data-nsx-readout', 'delta');
  const clearC2Btn = createToolbarButton(doc, 'clear-c2', 'Clear C2');
  cycleGroup.replaceChildren(prevCycleBtn, cycleReadoutEl, nextCycleBtn);

  toolbar.replaceChildren(viewsGroup, viewportGroup, cycleGroup);

  const panes = doc.createElement('div');
  panes.className = 'nsx-ui-panes';

  const diagramPane = doc.createElement('div');
  diagramPane.className = 'nsx-ui-diagram-pane';
  diagramPane.setAttribute('data-nsx-pane', 'diagram');

  const waveformPane = doc.createElement('div');
  waveformPane.className = 'nsx-ui-waveform-pane';
  waveformPane.setAttribute('data-nsx-pane', 'waveform');

  panes.appendChild(diagramPane);
  panes.appendChild(waveformPane);
  root.appendChild(toolbar);
  root.appendChild(panes);
  container.replaceChildren(root);

  let renderedKinds: DiagramKind[] = [];
  let kindButtonsByKind = new Map<DiagramKind, HTMLButtonElement>();
  let deltaControlsMounted = false;

  const renderToolbar = (): void => {
    const snap = store.getSnapshot();
    const availKinds = store.getAvailableDiagramKinds();
    const targetKinds: DiagramKind[] =
      availKinds.length > 0 ? availKinds : [snap.activeDiagramKind];
    const wf = store.getPresentedWaveform()?.waveform;
    const maxCyc = wf ? wf.numCycles : 0;

    const sameKinds =
      renderedKinds.length === targetKinds.length &&
      renderedKinds.every((k, idx) => k === targetKinds[idx]);
    if (!sameKinds) {
      renderedKinds = [...targetKinds];
      kindButtonsByKind = new Map();
      const nextBtns: HTMLButtonElement[] = [];
      for (const kind of targetKinds) {
        const btn = createToolbarButton(doc, 'set-kind', kind.toUpperCase(), {
          'data-diagram-kind': kind,
        });
        kindButtonsByKind.set(kind, btn);
        nextBtns.push(btn);
      }
      viewsGroup.replaceChildren(...nextBtns);
    }

    for (const [kind, btn] of kindButtonsByKind.entries()) {
      const active = kind === snap.activeDiagramKind;
      btn.className = `nsx-ui-btn${active ? ' nsx-ui-btn-active' : ''}`;
      btn.setAttribute('aria-pressed', active ? 'true' : 'false');
    }

    cycleReadoutEl.textContent = `Cycle ${snap.selectedCycle}${maxCyc > 0 ? ` / ${maxCyc - 1}` : ''}`;

    if (snap.cursorDelta) {
      deltaReadoutEl.textContent = `Δ=${snap.cursorDelta.delta}c (C${snap.cursorDelta.cycleA}..C${snap.cursorDelta.cycleB})`;
      if (!deltaControlsMounted) {
        cycleGroup.appendChild(deltaReadoutEl);
        cycleGroup.appendChild(clearC2Btn);
        deltaControlsMounted = true;
      }
    } else if (deltaControlsMounted) {
      cycleGroup.replaceChildren(prevCycleBtn, cycleReadoutEl, nextCycleBtn);
      deltaControlsMounted = false;
    }
  };

  const resolveDiagramViewportSize = (): { width: number; height: number } => {
    const paneW = (diagramPane as { clientWidth?: number }).clientWidth ?? 0;
    const paneH = (diagramPane as { clientHeight?: number }).clientHeight ?? 0;
    if (
      typeof paneW === 'number' &&
      Number.isFinite(paneW) &&
      paneW > 0 &&
      typeof paneH === 'number' &&
      Number.isFinite(paneH) &&
      paneH > 0
    ) {
      return { width: paneW, height: paneH };
    }
    if (
      typeof explicitViewportW === 'number' &&
      Number.isFinite(explicitViewportW) &&
      explicitViewportW > 0 &&
      typeof explicitViewportH === 'number' &&
      Number.isFinite(explicitViewportH) &&
      explicitViewportH > 0
    ) {
      return { width: explicitViewportW, height: explicitViewportH };
    }
    const activeGraph = store.getActiveDiagram();
    if (activeGraph) {
      return { width: activeGraph.width, height: activeGraph.height };
    }
    return { width: 360, height: 120 };
  };

  const syncDiagramViewportSize = (): { width: number; height: number } => {
    const { width, height } = resolveDiagramViewportSize();
    store.diagramViewport.setViewportSize(width, height);
    const svgEl = diagramPane.querySelector('svg');
    if (svgEl) {
      const wStr = fmtSvgNum(width);
      const hStr = fmtSvgNum(height);
      svgEl.setAttribute('viewBox', `0 0 ${wStr} ${hStr}`);
      svgEl.setAttribute('width', wStr);
      svgEl.setAttribute('height', hStr);
      const bgRect = svgEl.querySelector('.nsx-bg');
      if (bgRect) {
        bgRect.setAttribute('width', wStr);
        bgRect.setAttribute('height', hStr);
      }
    }
    return { width, height };
  };

  const updateViewportGroupAttr = (): void => {
    const vpGroup = diagramPane.querySelector('.nsx-viewport');
    if (vpGroup) {
      vpGroup.setAttribute('transform', store.diagramViewport.toSvgTransformAttr());
    }
  };

  const includeInlineSvgStyles = options.injectStyles !== false;

  const renderAll = (): void => {
    const capturedFocus = captureFocusWithinRoot(doc, root);
    renderToolbar();
    const vpDims = syncDiagramViewportSize();
    diagramPane.innerHTML = store.renderDiagramSvg({
      viewportWidth: vpDims.width,
      viewportHeight: vpDims.height,
      includeInlineStyle: includeInlineSvgStyles,
    });
    waveformPane.innerHTML = store.renderWaveformSvg({
      includeInlineStyle: includeInlineSvgStyles,
    });

    const snap = store.getSnapshot();
    const firstHighlightedSig = snap.highlightedSignalIds[0];
    if (firstHighlightedSig) {
      const rows = waveformPane.querySelectorAll('[data-signal-id]');
      for (const el of rows) {
        if (el.getAttribute('data-signal-id') === firstHighlightedSig) {
          if (typeof (el as HTMLElement).scrollIntoView === 'function') {
            (el as HTMLElement).scrollIntoView({ block: 'nearest' });
          }
          break;
        }
      }
    }

    if (capturedFocus.descriptor) {
      const currentActive = ((doc as { activeElement?: Element | null }).activeElement ?? null) as Element | null;
      if (!isDescendantOrSelf(currentActive, root) || !isDescendantOrSelf(capturedFocus.element, root)) {
        const nextFocusEl = findMatchingFocusTarget(
          root,
          toolbar,
          diagramPane,
          waveformPane,
          capturedFocus.descriptor,
        );
        if (typeof nextFocusEl.focus === 'function') {
          nextFocusEl.focus();
        }
      }
    }
  };

  const onToolbarClick = (ev: Event): void => {
    const target = ev.target as Element | null;
    const btn = findAncestorWithAttr(target, toolbar, 'data-toolbar-action');
    if (!btn) return;
    const action = btn.getAttribute('data-toolbar-action');
    if (action === 'set-kind') {
      const k = btn.getAttribute('data-diagram-kind') as DiagramKind | null;
      if (k === 'activity' || k === 'block' || k === 'fsm' || k === 'flow') {
        store.setActiveDiagramKind(k);
      }
    } else if (action === 'zoom-in') {
      syncDiagramViewportSize();
      store.diagramViewport.zoomIn();
      updateViewportGroupAttr();
    } else if (action === 'zoom-out') {
      syncDiagramViewportSize();
      store.diagramViewport.zoomOut();
      updateViewportGroupAttr();
    } else if (action === 'zoom-reset') {
      syncDiagramViewportSize();
      store.diagramViewport.reset();
      updateViewportGroupAttr();
    } else if (action === 'zoom-fit') {
      const g = store.getActiveDiagram();
      if (g) {
        syncDiagramViewportSize();
        store.diagramViewport.fitToView(g.width, g.height);
        updateViewportGroupAttr();
      }
    } else if (action === 'prev-cycle') {
      store.setSelectedCycle(store.getSnapshot().selectedCycle - 1);
    } else if (action === 'next-cycle') {
      store.setSelectedCycle(store.getSnapshot().selectedCycle + 1);
    } else if (action === 'clear-c2') {
      store.setSecondaryCycle(null);
    }
  };

  let dragActive = false;
  let lastDragX = 0;
  let lastDragY = 0;
  let dragMoved = false;

  const onDiagramPointerDown = (ev: Event): void => {
    const me = ev as MouseEvent;
    if (typeof me.button === 'number' && me.button !== 0) return;
    dragActive = true;
    dragMoved = false;
    lastDragX = me.clientX ?? 0;
    lastDragY = me.clientY ?? 0;
  };

  const onDiagramPointerMove = (ev: Event): void => {
    if (!dragActive) return;
    const me = ev as MouseEvent;
    if (typeof me.buttons === 'number' && (me.buttons & 1) === 0) {
      dragActive = false;
      dragMoved = false;
      return;
    }
    const cx = me.clientX ?? 0;
    const cy = me.clientY ?? 0;
    const dx = cx - lastDragX;
    const dy = cy - lastDragY;
    if (Math.abs(dx) > 2 || Math.abs(dy) > 2) {
      dragMoved = true;
    }
    if (dragMoved) {
      lastDragX = cx;
      lastDragY = cy;
      store.diagramViewport.panBy(dx, dy);
      updateViewportGroupAttr();
    }
  };

  const onGlobalPointerUp = (ev: Event): void => {
    if (!dragActive) return;
    dragActive = false;
    const target = (ev.target as Element | null) ?? null;
    if (!isDescendantOrSelf(target, diagramPane)) {
      dragMoved = false;
    }
  };

  const onGlobalPointerCancel = (): void => {
    dragActive = false;
    dragMoved = false;
  };

  const onDiagramWheel = (ev: Event): void => {
    const we = ev as WheelEvent;
    if (typeof we.preventDefault === 'function') {
      we.preventDefault();
    }
    syncDiagramViewportSize();
    const factor = (we.deltaY ?? 0) < 0 ? 1.15 : 1 / 1.15;
    store.diagramViewport.zoomAt(factor, we.offsetX ?? 120, we.offsetY ?? 120);
    updateViewportGroupAttr();
  };

  const onDiagramClick = (ev: Event): void => {
    if (dragMoved) {
      dragMoved = false;
      return;
    }
    const target = ev.target as Element | null;
    const portEl = findAncestorWithAttr(target, diagramPane, 'data-port-id');
    if (portEl) {
      store.selectDiagramElement({ portId: portEl.getAttribute('data-port-id') ?? undefined });
      return;
    }
    const edgeEl = findAncestorWithAttr(target, diagramPane, 'data-edge-id');
    if (edgeEl) {
      store.selectDiagramElement({ edgeId: edgeEl.getAttribute('data-edge-id') ?? undefined });
      return;
    }
    const nodeEl = findAncestorWithAttr(target, diagramPane, 'data-node-id');
    if (nodeEl) {
      store.selectDiagramElement({ nodeId: nodeEl.getAttribute('data-node-id') ?? undefined });
    }
  };

  const onWaveformClick = (ev: Event): void => {
    const me = ev as MouseEvent;
    const target = ev.target as Element | null;
    const actionEl = findAncestorWithAttr(target, waveformPane, 'data-action');
    if (actionEl) {
      const action = actionEl.getAttribute('data-action');
      if (action === 'toggle-struct') {
        const sigId = actionEl.getAttribute('data-signal-id');
        if (sigId) {
          store.waveformController.toggleRowExpanded(sigId);
          waveformPane.innerHTML = store.renderWaveformSvg({
            includeInlineStyle: includeInlineSvgStyles,
          });
        }
        return;
      }
      if (action === 'cycle-radix') {
        const sigId = actionEl.getAttribute('data-signal-id');
        const row = sigId
          ? getOwnRecordValue(store.getPresentedWaveform()?.rowsById, sigId)
          : undefined;
        if (row) {
          store.waveformController.cycleRowRadix(row);
          waveformPane.innerHTML = store.renderWaveformSvg({
            includeInlineStyle: includeInlineSvgStyles,
          });
        }
        return;
      }
      if (action === 'select-cycle') {
        const cyc = parseInt(actionEl.getAttribute('data-cycle') ?? '0', 10);
        if (Number.isFinite(cyc)) {
          if (me.shiftKey || me.altKey) {
            store.setSecondaryCycle(cyc);
          } else {
            store.setSelectedCycle(cyc);
          }
        }
        return;
      }
    }

    const rowEl = findAncestorWithAttr(target, waveformPane, 'data-signal-id');
    if (rowEl) {
      const sigId = rowEl.getAttribute('data-signal-id');
      if (sigId) {
        store.selectWaveformSignal(sigId);
      }
    }
  };

  const onKeyDown = (ev: Event): void => {
    const ke = ev as KeyboardEvent;
    if (ke.key === 'ArrowLeft') {
      store.setSelectedCycle(store.getSnapshot().selectedCycle - 1);
    } else if (ke.key === 'ArrowRight') {
      store.setSelectedCycle(store.getSnapshot().selectedCycle + 1);
    } else if (ke.key === '+' || ke.key === '=') {
      syncDiagramViewportSize();
      store.diagramViewport.zoomIn();
      updateViewportGroupAttr();
    } else if (ke.key === '-') {
      syncDiagramViewportSize();
      store.diagramViewport.zoomOut();
      updateViewportGroupAttr();
    } else if (ke.key === '0') {
      syncDiagramViewportSize();
      store.diagramViewport.reset();
      updateViewportGroupAttr();
    }
  };

  const onViewportResize = (): void => {
    syncDiagramViewportSize();
  };

  toolbar.addEventListener('click', onToolbarClick);
  diagramPane.addEventListener('mousedown', onDiagramPointerDown);
  diagramPane.addEventListener('mousemove', onDiagramPointerMove);
  diagramPane.addEventListener('mouseup', onGlobalPointerUp);
  diagramPane.addEventListener('wheel', onDiagramWheel);
  diagramPane.addEventListener('click', onDiagramClick);
  waveformPane.addEventListener('click', onWaveformClick);
  root.addEventListener('keydown', onKeyDown);

  if (typeof doc.addEventListener === 'function') {
    doc.addEventListener('mouseup', onGlobalPointerUp);
    doc.addEventListener('pointerup', onGlobalPointerUp);
    doc.addEventListener('pointercancel', onGlobalPointerCancel);
  }
  const win = doc.defaultView;
  if (win && typeof win.addEventListener === 'function') {
    win.addEventListener('blur', onGlobalPointerCancel);
    win.addEventListener('resize', onViewportResize);
  }
  const ResizeObserverCtor = (globalThis as { ResizeObserver?: typeof ResizeObserver }).ResizeObserver;
  const resizeObserver =
    typeof ResizeObserverCtor === 'function'
      ? new ResizeObserverCtor(() => {
          syncDiagramViewportSize();
        })
      : null;
  resizeObserver?.observe(diagramPane);

  const unsubscribe = store.subscribe(() => {
    renderAll();
  });

  renderAll();

  return {
    store,
    rootElement: root,
    diagramPane,
    waveformPane,
    render: renderAll,
    destroy(): void {
      dragActive = false;
      dragMoved = false;
      unsubscribe();
      resizeObserver?.disconnect();
      toolbar.removeEventListener('click', onToolbarClick);
      diagramPane.removeEventListener('mousedown', onDiagramPointerDown);
      diagramPane.removeEventListener('mousemove', onDiagramPointerMove);
      diagramPane.removeEventListener('mouseup', onGlobalPointerUp);
      diagramPane.removeEventListener('wheel', onDiagramWheel);
      diagramPane.removeEventListener('click', onDiagramClick);
      waveformPane.removeEventListener('click', onWaveformClick);
      root.removeEventListener('keydown', onKeyDown);
      if (typeof doc.removeEventListener === 'function') {
        doc.removeEventListener('mouseup', onGlobalPointerUp);
        doc.removeEventListener('pointerup', onGlobalPointerUp);
        doc.removeEventListener('pointercancel', onGlobalPointerCancel);
      }
      if (win && typeof win.removeEventListener === 'function') {
        win.removeEventListener('blur', onGlobalPointerCancel);
        win.removeEventListener('resize', onViewportResize);
      }
      container.replaceChildren();
    },
  };
}
