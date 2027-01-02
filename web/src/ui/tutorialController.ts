// SPDX-License-Identifier: Apache-2.0
import { applyStudioChromeLocale } from './studioI18n.js';
import {
  TUTORIAL_UI_CHROME,
  getStepsForMode,
  type StudioLocale,
  type TutorialModeId,
  type TutorialStepAction,
  type TutorialStepSpec,
  type TutorialViewPreset,
} from './tutorialData.js';

const LOCALE_STORAGE_KEY = 'nsx-preferred-locale';
const HIGHLIGHT_CLASS = 'nsx-tutorial-highlight';

export interface TutorialDomElements {
  modeSelect: HTMLSelectElement;
  langSelect: HTMLSelectElement;
  btnToggle: HTMLButtonElement;
  bar: HTMLElement;
  stepBadge: HTMLElement;
  stepDots: HTMLElement;
  stepTitle: HTMLElement;
  stepBody: HTMLElement;
  btnAction: HTMLButtonElement;
  btnPrev: HTMLButtonElement;
  btnNext: HTMLButtonElement;
  btnClose: HTMLButtonElement;
}

export interface TutorialHostCallbacks {
  onSelectSample(sampleId: string): void;
  getCurrentSampleId?(): string;
  onApplyViewPreset(preset: TutorialViewPreset): void;
  onExecuteAction(action: TutorialStepAction): void;
  onLocaleChanged(locale: StudioLocale): void;
  onLayoutChanged(): void;
}

function extractLocaleFromUrl(
  loc?: { hash?: string; search?: string },
): StudioLocale | null {
  const sources = [loc?.hash ?? '', loc?.search ?? ''];
  for (const raw of sources) {
    const m = /(?:^|[#?&])lang=(ja|en|zh)(?:&|$)/i.exec(raw);
    if (m?.[1]) {
      return m[1].toLowerCase() as StudioLocale;
    }
  }
  return null;
}

export function detectInitialStudioLocale(
  win: {
    location?: { hash?: string; search?: string };
    navigator?: { languages?: readonly string[]; language?: string };
  },
): StudioLocale {
  const fromUrl = extractLocaleFromUrl(win.location);
  if (fromUrl) {
    return fromUrl;
  }
  try {
    const saved = globalThis.localStorage?.getItem(LOCALE_STORAGE_KEY)?.toLowerCase();
    if (saved === 'ja' || saved === 'en' || saved === 'zh') {
      return saved;
    }
  } catch {
    // Ignore storage errors in restricted browsing contexts.
  }
  const langs =
    win.navigator?.languages && win.navigator.languages.length > 0
      ? win.navigator.languages
      : [win.navigator?.language ?? ''];
  for (const raw of langs) {
    const tag = String(raw || '').toLowerCase();
    if (tag.startsWith('ja')) return 'ja';
    if (tag.startsWith('zh')) return 'zh';
    if (tag.startsWith('en')) return 'en';
  }
  return 'en';
}

function resolveOptionalTutorialDom(doc: Document): TutorialDomElements | null {
  const get = <T extends HTMLElement>(id: string): T | null =>
    (doc.getElementById(id) as T | null) ?? null;
  const modeSelect = get<HTMLSelectElement>('nsx-tutorial-mode');
  const langSelect = get<HTMLSelectElement>('nsx-studio-lang');
  const btnToggle = get<HTMLButtonElement>('nsx-btn-tutorial-toggle');
  const bar = get<HTMLElement>('nsx-tutorial-bar');
  const stepBadge = get<HTMLElement>('nsx-tutorial-step-badge');
  const stepDots = get<HTMLElement>('nsx-tutorial-dots');
  const stepTitle = get<HTMLElement>('nsx-tutorial-title');
  const stepBody = get<HTMLElement>('nsx-tutorial-body');
  const btnAction = get<HTMLButtonElement>('nsx-btn-tutorial-action');
  const btnPrev = get<HTMLButtonElement>('nsx-btn-tutorial-prev');
  const btnNext = get<HTMLButtonElement>('nsx-btn-tutorial-next');
  const btnClose = get<HTMLButtonElement>('nsx-btn-tutorial-close');
  if (
    !modeSelect ||
    !langSelect ||
    !btnToggle ||
    !bar ||
    !stepBadge ||
    !stepDots ||
    !stepTitle ||
    !stepBody ||
    !btnAction ||
    !btnPrev ||
    !btnNext ||
    !btnClose
  ) {
    return null;
  }
  return {
    modeSelect,
    langSelect,
    btnToggle,
    bar,
    stepBadge,
    stepDots,
    stepTitle,
    stepBody,
    btnAction,
    btnPrev,
    btnNext,
    btnClose,
  };
}

export class StudioTutorialController {
  private readonly doc: Document;
  private readonly els: TutorialDomElements | null;
  private readonly callbacks: TutorialHostCallbacks;
  private locale: StudioLocale;
  private mode: TutorialModeId = 'off';
  private stepIndex = 0;
  private lastActiveMode: Exclude<TutorialModeId, 'off'> = 'quickstart';
  private readonly savedStepByMode: Record<Exclude<TutorialModeId, 'off'>, number> = {
    quickstart: 0,
    'nsx-basics': 0,
  };
  private highlightedEls: HTMLElement[] = [];

  constructor(
    doc: Document,
    initialLocale: StudioLocale,
    callbacks: TutorialHostCallbacks,
  ) {
    this.doc = doc;
    this.els = resolveOptionalTutorialDom(doc);
    this.locale = initialLocale;
    this.callbacks = callbacks;
    applyStudioChromeLocale(this.doc, this.locale);
    if (this.els) {
      this.els.langSelect.value = this.locale;
      this.populateModeOptions();
      this.bindEvents();
      this.render();
    }
  }

  getLocale(): StudioLocale {
    return this.locale;
  }

  initializeForEntryHash(rawHash: string): void {
    const hasDeepLink = /(?:^|[#&])(?:project|sample)=/.test(rawHash.trim());
    this.syncForParsedHash(hasDeepLink, true);
  }

  syncForParsedHash(hasDeepLink: boolean, initialEntry: boolean): void {
    if (!this.els) return;
    if (hasDeepLink) {
      this.setMode('off', false);
    } else if (initialEntry) {
      this.setMode('quickstart', false);
    }
  }

  setMode(
    nextMode: TutorialModeId,
    triggerStepEnter = true,
    preserveStep = false,
  ): void {
    if (this.mode !== 'off') {
      this.savedStepByMode[this.mode] = this.stepIndex;
    }
    this.mode = nextMode;
    if (nextMode !== 'off') {
      this.lastActiveMode = nextMode;
      const steps = getStepsForMode(nextMode);
      const restored = preserveStep ? this.savedStepByMode[nextMode] : 0;
      this.stepIndex = Math.max(0, Math.min(Math.max(0, steps.length - 1), restored));
    } else if (!preserveStep) {
      this.stepIndex = 0;
    }
    this.render();
    if (triggerStepEnter) {
      this.applyStepSideEffects(!preserveStep);
    }
    this.callbacks.onLayoutChanged();
  }

  getMode(): TutorialModeId {
    return this.mode;
  }

  setLocale(nextLocale: StudioLocale): void {
    this.locale = nextLocale;
    try {
      globalThis.localStorage?.setItem(LOCALE_STORAGE_KEY, nextLocale);
    } catch {
      // Ignore storage failures.
    }
    applyStudioChromeLocale(this.doc, nextLocale);
    if (this.els) {
      this.els.langSelect.value = nextLocale;
      this.populateModeOptions();
      this.render();
    }
    this.callbacks.onLocaleChanged(nextLocale);
  }

  private bindEvents(): void {
    if (!this.els) return;
    this.els.modeSelect.addEventListener('change', () => {
      const val = this.els!.modeSelect.value as TutorialModeId;
      if (val === 'off' || val === 'quickstart' || val === 'nsx-basics') {
        this.setMode(val, true);
      }
    });
    this.els.langSelect.addEventListener('change', () => {
      const val = this.els!.langSelect.value as StudioLocale;
      if (val === 'ja' || val === 'en' || val === 'zh') {
        this.setLocale(val);
      }
    });
    this.els.btnToggle.addEventListener('click', () => {
      if (this.mode === 'off') {
        this.setMode(this.lastActiveMode, true, true);
      } else {
        this.setMode('off', false, true);
      }
    });
    this.els.btnPrev.addEventListener('click', () => this.goToStep(this.stepIndex - 1));
    this.els.btnNext.addEventListener('click', () => this.goToStep(this.stepIndex + 1));
    this.els.btnClose.addEventListener('click', () => this.setMode('off', false, true));
    this.els.btnAction.addEventListener('click', () => {
      const step = this.getCurrentStep();
      if (step) {
        this.callbacks.onExecuteAction(step.action);
      }
    });
  }

  private goToStep(targetIdx: number): void {
    const steps = getStepsForMode(this.mode);
    if (steps.length === 0) return;
    const clamped = Math.max(0, Math.min(steps.length - 1, targetIdx));
    if (clamped === this.stepIndex) return;
    this.stepIndex = clamped;
    if (this.mode !== 'off') {
      this.savedStepByMode[this.mode] = clamped;
    }
    this.render();
    this.applyStepSideEffects(true);
  }

  private applyStepSideEffects(allowSampleReload = true): void {
    const step = this.getCurrentStep();
    if (!step) return;
    if (step.autoLoadSampleId && allowSampleReload) {
      const currentId = this.callbacks.getCurrentSampleId?.();
      if (currentId !== step.autoLoadSampleId) {
        this.callbacks.onSelectSample(step.autoLoadSampleId);
      }
    }
    if (step.enterView) {
      this.callbacks.onApplyViewPreset(step.enterView);
    }
  }

  private getCurrentStep(): TutorialStepSpec | undefined {
    const steps = getStepsForMode(this.mode);
    return steps[this.stepIndex];
  }

  private populateModeOptions(): void {
    if (!this.els) return;
    const chrome = TUTORIAL_UI_CHROME[this.locale];
    this.els.modeSelect.setAttribute('aria-label', chrome.modeAria);
    const defs: Array<[TutorialModeId, string]> = [
      ['off', chrome.modeOff],
      ['quickstart', chrome.modeQuickstart],
      ['nsx-basics', chrome.modeBasics],
    ];
    const opts = defs.map(([val, label]) => {
      const opt = this.doc.createElement('option');
      opt.value = val;
      opt.textContent = label;
      return opt;
    });
    this.els.modeSelect.replaceChildren(...opts);
    this.els.modeSelect.value = this.mode;
    this.els.btnToggle.textContent = `? ${chrome.guideToggleBtn}`;
  }

  private clearHighlights(): void {
    for (const el of this.highlightedEls) {
      el.classList.toggle(HIGHLIGHT_CLASS, false);
    }
    this.highlightedEls = [];
  }

  private applyHighlights(ids: readonly string[]): void {
    this.clearHighlights();
    for (const id of ids) {
      const target = this.doc.getElementById(id);
      if (target) {
        target.classList.toggle(HIGHLIGHT_CLASS, true);
        this.highlightedEls.push(target);
      }
    }
  }

  private renderDots(total: number): void {
    if (!this.els) return;
    const dots: HTMLButtonElement[] = [];
    for (let i = 0; i < total; i += 1) {
      const btn = this.doc.createElement('button');
      btn.type = 'button';
      btn.className =
        i === this.stepIndex
          ? 'nsx-tutorial-dot nsx-active'
          : 'nsx-tutorial-dot';
      btn.textContent = String(i + 1);
      btn.setAttribute('data-testid', `tutorial-step-dot-${i + 1}`);
      btn.addEventListener('click', () => this.goToStep(i));
      dots.push(btn);
    }
    this.els.stepDots.replaceChildren(...dots);
  }

  private render(): void {
    if (!this.els) return;
    const chrome = TUTORIAL_UI_CHROME[this.locale];
    this.els.modeSelect.value = this.mode;
    this.els.btnToggle.classList.toggle('nsx-active', this.mode !== 'off');

    const steps = getStepsForMode(this.mode);
    const step = steps[this.stepIndex];
    if (this.mode === 'off' || !step) {
      this.els.bar.hidden = true;
      this.clearHighlights();
      return;
    }

    this.els.bar.hidden = false;
    const text = step.copy[this.locale];
    this.els.stepBadge.textContent = chrome.stepCounter(
      this.stepIndex + 1,
      steps.length,
    );
    this.renderDots(steps.length);
    this.els.stepTitle.textContent = text.title;
    this.els.stepBody.textContent = text.body;
    this.els.btnAction.textContent = text.actionLabel;
    this.els.btnPrev.textContent = chrome.prevBtn;
    this.els.btnNext.textContent = chrome.nextBtn;
    this.els.btnClose.textContent = chrome.closeBtn;
    this.els.btnPrev.disabled = this.stepIndex === 0;
    this.els.btnNext.disabled = this.stepIndex >= steps.length - 1;
    this.applyHighlights(step.highlightIds);
  }
}
