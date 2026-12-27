// SPDX-License-Identifier: Apache-2.0
import {
  CrossProbeController,
  type CrossProbeStoreOptions,
} from './crossprobe/store.js';
import { NSX_UI_STYLESHEET } from './styles/stylesheet.js';
import type { DiagramKind } from './types.js';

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

  const root = doc.createElement('div');
  root.className = 'nsx-ui-workspace';
  root.setAttribute('tabindex', '0');

  const toolbar = doc.createElement('div');
  toolbar.className = 'nsx-ui-toolbar';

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

  const renderToolbar = (): void => {
    const snap = store.getSnapshot();
    const kinds = store.getAvailableDiagramKinds();
    const wf = store.getPresentedWaveform()?.waveform;
    const maxCyc = wf ? wf.numCycles : 0;

    const kindButtons = (kinds.length > 0 ? kinds : ([snap.activeDiagramKind] as DiagramKind[]))
      .map((kind) => {
        const active = kind === snap.activeDiagramKind;
        return `<button type="button" class="nsx-ui-btn${active ? ' nsx-ui-btn-active' : ''}" aria-pressed="${active ? 'true' : 'false'}" data-toolbar-action="set-kind" data-diagram-kind="${kind}">${kind.toUpperCase()}</button>`;
      })
      .join('');

    const deltaHtml = snap.cursorDelta
      ? `<span class="nsx-ui-readout" data-nsx-readout="delta">Δ=${snap.cursorDelta.delta}c (C${snap.cursorDelta.cycleA}..C${snap.cursorDelta.cycleB})</span>` +
        '<button type="button" class="nsx-ui-btn" data-toolbar-action="clear-c2">Clear C2</button>'
      : '';

    toolbar.innerHTML = [
      `<div class="nsx-ui-toolbar-group" data-toolbar-group="views">${kindButtons}</div>`,
      '<div class="nsx-ui-toolbar-group" data-toolbar-group="viewport">',
      '  <button type="button" class="nsx-ui-btn" data-toolbar-action="zoom-out">−</button>',
      '  <button type="button" class="nsx-ui-btn" data-toolbar-action="zoom-in">+</button>',
      '  <button type="button" class="nsx-ui-btn" data-toolbar-action="zoom-fit">Fit</button>',
      '  <button type="button" class="nsx-ui-btn" data-toolbar-action="zoom-reset">1:1</button>',
      '</div>',
      '<div class="nsx-ui-toolbar-group" data-toolbar-group="cycle">',
      '  <button type="button" class="nsx-ui-btn" data-toolbar-action="prev-cycle">◀</button>',
      `  <span class="nsx-ui-readout" data-nsx-readout="cycle">Cycle ${snap.selectedCycle}${maxCyc > 0 ? ` / ${maxCyc - 1}` : ''}</span>`,
      '  <button type="button" class="nsx-ui-btn" data-toolbar-action="next-cycle">▶</button>',
      `  ${deltaHtml}`,
      '</div>',
    ].join('');
  };

  const updateViewportGroupAttr = (): void => {
    const vpGroup = diagramPane.querySelector('.nsx-viewport');
    if (vpGroup) {
      vpGroup.setAttribute('transform', store.diagramViewport.toSvgTransformAttr());
    }
  };

  const renderAll = (): void => {
    renderToolbar();
    diagramPane.innerHTML = store.renderDiagramSvg();
    waveformPane.innerHTML = store.renderWaveformSvg();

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
  };

  const onToolbarClick = (ev: Event): void => {
    const target = ev.target as Element | null;
    const btn = findAncestorWithAttr(target, toolbar, 'data-toolbar-action');
    if (!btn) return;
    const action = btn.getAttribute('data-toolbar-action');
    if (action === 'set-kind') {
      const k = btn.getAttribute('data-diagram-kind') as DiagramKind | null;
      if (k === 'block' || k === 'fsm' || k === 'flow') {
        store.setActiveDiagramKind(k);
      }
    } else if (action === 'zoom-in') {
      store.diagramViewport.zoomIn();
      updateViewportGroupAttr();
    } else if (action === 'zoom-out') {
      store.diagramViewport.zoomOut();
      updateViewportGroupAttr();
    } else if (action === 'zoom-reset') {
      store.diagramViewport.reset();
      updateViewportGroupAttr();
    } else if (action === 'zoom-fit') {
      const g = store.getActiveDiagram();
      if (g) {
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

  const onDiagramPointerUp = (): void => {
    dragActive = false;
  };

  const onDiagramWheel = (ev: Event): void => {
    const we = ev as WheelEvent;
    if (typeof we.preventDefault === 'function') {
      we.preventDefault();
    }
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
          waveformPane.innerHTML = store.renderWaveformSvg();
        }
        return;
      }
      if (action === 'cycle-radix') {
        const sigId = actionEl.getAttribute('data-signal-id');
        const row = sigId ? store.getPresentedWaveform()?.rowsById[sigId] : undefined;
        if (row) {
          store.waveformController.cycleRowRadix(row);
          waveformPane.innerHTML = store.renderWaveformSvg();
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
      store.diagramViewport.zoomIn();
      updateViewportGroupAttr();
    } else if (ke.key === '-') {
      store.diagramViewport.zoomOut();
      updateViewportGroupAttr();
    } else if (ke.key === '0') {
      store.diagramViewport.reset();
      updateViewportGroupAttr();
    }
  };

  toolbar.addEventListener('click', onToolbarClick);
  diagramPane.addEventListener('mousedown', onDiagramPointerDown);
  diagramPane.addEventListener('mousemove', onDiagramPointerMove);
  diagramPane.addEventListener('mouseup', onDiagramPointerUp);
  diagramPane.addEventListener('wheel', onDiagramWheel);
  diagramPane.addEventListener('click', onDiagramClick);
  waveformPane.addEventListener('click', onWaveformClick);
  root.addEventListener('keydown', onKeyDown);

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
      unsubscribe();
      toolbar.removeEventListener('click', onToolbarClick);
      diagramPane.removeEventListener('mousedown', onDiagramPointerDown);
      diagramPane.removeEventListener('mousemove', onDiagramPointerMove);
      diagramPane.removeEventListener('mouseup', onDiagramPointerUp);
      diagramPane.removeEventListener('wheel', onDiagramWheel);
      diagramPane.removeEventListener('click', onDiagramClick);
      waveformPane.removeEventListener('click', onWaveformClick);
      root.removeEventListener('keydown', onKeyDown);
      container.replaceChildren();
    },
  };
}
