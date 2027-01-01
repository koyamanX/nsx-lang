// SPDX-License-Identifier: Apache-2.0
import {
  buildActivityDiagram,
  type DiagramKind as UiDiagramKind,
} from '@nsx/ui';
import {
  NsxCancelledError,
  NsxWasmWorkerClient,
  type AnalyzeResult,
  type DebugSvResult,
  type DiagramGraphJson,
  type NsxVirtualFile,
  type SemanticModuleInfo,
  type SimulateResult,
  type VerifyResult,
} from '@nsx/wasm';

export interface LiveWorkspaceBundle {
  analysis: AnalyzeResult;
  resolvedTop: string;
  diagrams: Partial<Record<UiDiagramKind, DiagramGraphJson>>;
  svPreview: DebugSvResult;
}

export function isAbortError(err: unknown): boolean {
  return (
    err instanceof NsxCancelledError ||
    (err instanceof Error && err.name === 'AbortError')
  );
}

export function pickResolvedTopModule(
  modules: readonly SemanticModuleInfo[],
  requestedTop: string,
): string {
  if (requestedTop && modules.some((m) => m.name === requestedTop)) {
    return requestedTop;
  }
  const firstHardware = modules.find(
    (m) => !m.is_simulation && !m.is_interface,
  );
  if (firstHardware) {
    return firstHardware.name;
  }
  return modules[0]?.name ?? requestedTop;
}

export function pickSimulationTopModule(
  modules: readonly SemanticModuleInfo[],
  selectedTop: string,
): string {
  const currentMod = modules.find((m) => m.name === selectedTop);
  if (currentMod?.is_simulation) {
    return currentMod.name;
  }
  const matchingTb = modules.find(
    (m) =>
      m.is_simulation &&
      m.name.toLowerCase() === `tb${selectedTop.toLowerCase()}`,
  );
  if (matchingTb) {
    return matchingTb.name;
  }
  const anySim = modules.find((m) => m.is_simulation);
  return anySim?.name ?? selectedTop;
}

function linkExternalSignal(
  controller: AbortController,
  externalSignal?: AbortSignal,
): void {
  if (!externalSignal) {
    return;
  }
  if (externalSignal.aborted) {
    controller.abort();
    return;
  }
  externalSignal.addEventListener('abort', () => controller.abort(), {
    once: true,
  });
}

export class StudioEngineCoordinator {
  readonly client: NsxWasmWorkerClient;
  private liveAbort: AbortController | null = null;
  private actionAbort: AbortController | null = null;
  private engineVersion = '1.0.0';

  constructor() {
    this.client = new NsxWasmWorkerClient({
      workerScriptUrl: new URL('./nsx.worker.js', import.meta.url),
      moduleJsPathOrUrl: new URL('./wasm/nsx_frontend.js', import.meta.url)
        .href,
      wasmPathOrUrl: new URL('./wasm/nsx_frontend.wasm', import.meta.url).href,
    });
  }

  async initEngine(): Promise<string> {
    this.engineVersion = await this.client.version();
    return this.engineVersion;
  }

  getVersion(): string {
    return this.engineVersion;
  }

  cancelLiveRefresh(): void {
    if (this.liveAbort) {
      this.liveAbort.abort();
      this.liveAbort = null;
    }
  }

  cancelActiveAction(): void {
    if (this.actionAbort) {
      this.actionAbort.abort();
      this.actionAbort = null;
    }
  }

  async analyzeModules(
    files: readonly NsxVirtualFile[],
    top: string,
    signal?: AbortSignal,
  ): Promise<AnalyzeResult> {
    return this.client.analyze(
      files,
      { ...(top ? { top } : {}), lint: false },
      signal ? { signal } : undefined,
    );
  }

  async runLiveWorkspaceRefresh(
    files: readonly NsxVirtualFile[],
    requestedTop: string,
  ): Promise<LiveWorkspaceBundle> {
    this.cancelLiveRefresh();
    const controller = new AbortController();
    this.liveAbort = controller;
    const reqOpts = { signal: controller.signal };

    const analysis = await this.client.analyze(
      files,
      { ...(requestedTop ? { top: requestedTop } : {}), lint: true },
      reqOpts,
    );
    const resolvedTop = pickResolvedTopModule(analysis.modules, requestedTop);
    const topOpt = resolvedTop ? { top: resolvedTop } : {};

    const [svPreview, blockRes, fsmRes, flowRes] = await Promise.all([
      this.client.emitDebugSv(files, topOpt, reqOpts),
      this.client.diagram(
        files,
        { ...topOpt, kind: 'block', format: 'json' },
        reqOpts,
      ),
      this.client.diagram(
        files,
        { ...topOpt, kind: 'fsm', format: 'json' },
        reqOpts,
      ),
      this.client.diagram(
        files,
        { ...topOpt, kind: 'flow', format: 'json' },
        reqOpts,
      ),
    ]);

    const diagrams: Partial<Record<UiDiagramKind, DiagramGraphJson>> = {};
    const activityGraph = buildActivityDiagram(files, resolvedTop);
    if (activityGraph && (activityGraph.nodes?.length ?? 0) > 0) {
      diagrams.activity = activityGraph as DiagramGraphJson;
    }
    for (const res of [blockRes, fsmRes, flowRes]) {
      const nodeCount =
        (res.graph?.children?.length ?? 0) + (res.graph?.nodes?.length ?? 0);
      if (res.ok && res.graph && nodeCount > 0) {
        diagrams[res.kind] = res.graph;
      }
    }

    return { analysis, resolvedTop, diagrams, svPreview };
  }

  async runVerify(
    files: readonly NsxVirtualFile[],
    top: string,
    bound: number,
    prove: boolean,
    signal?: AbortSignal,
  ): Promise<VerifyResult> {
    this.cancelActiveAction();
    const controller = new AbortController();
    this.actionAbort = controller;
    linkExternalSignal(controller, signal);
    return this.client.verify(
      files,
      { ...(top ? { top } : {}), bound, prove },
      { signal: controller.signal },
    );
  }

  async runSimulate(
    files: readonly NsxVirtualFile[],
    simTop: string,
    maxCycles: number,
    signal?: AbortSignal,
  ): Promise<{ simResult: SimulateResult; simDebugSv: DebugSvResult }> {
    this.cancelActiveAction();
    const controller = new AbortController();
    this.actionAbort = controller;
    linkExternalSignal(controller, signal);
    const reqOpts = { signal: controller.signal };
    const topOpt = simTop ? { top: simTop } : {};
    const [simResult, simDebugSv] = await Promise.all([
      this.client.simulate(files, { ...topOpt, maxCycles }, reqOpts),
      this.client.emitDebugSv(files, topOpt, reqOpts),
    ]);
    return { simResult, simDebugSv };
  }

  async queryCursor(
    files: readonly NsxVirtualFile[],
    top: string,
    file: string,
    line: number,
    column: number,
  ): Promise<AnalyzeResult | null> {
    try {
      return await this.client.analyze(files, {
        ...(top ? { top } : {}),
        lint: false,
        query: { file, line, column },
      });
    } catch {
      return null;
    }
  }

  async formatSource(source: string): Promise<string> {
    return this.client.format(source);
  }

  dispose(): void {
    this.cancelLiveRefresh();
    this.cancelActiveAction();
    this.client.dispose();
  }
}
