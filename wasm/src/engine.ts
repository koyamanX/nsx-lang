// SPDX-License-Identifier: Apache-2.0
import type {
  AnalyzeOptions,
  AnalyzeResult,
  CheckOptions,
  CheckResult,
  CommonCompileOptions,
  CoreIrModuleJson,
  CoreIrProgramJson,
  CursorQueryResult,
  DebugMapJson,
  DebugSvOptions,
  DebugSvResult,
  DiagramFormat,
  DiagramGraphJson,
  DiagramKind,
  DiagramOptions,
  DiagramResult,
  EmscriptenInitOverrides,
  FormatResult,
  LintOptions,
  LintResult,
  NsxDesignInput,
  NsxDiagnostic,
  NsxRawCompileBindingResult,
  NsxRawSimBindingResult,
  NsxRawVerifyBindingResult,
  NsxRawWasmModule,
  NsxRawWasmModuleFactory,
  NsxVirtualFile,
  NsxWasmLoaderOptions,
  SemanticDefinitionInfo,
  SemanticHoverInfo,
  SemanticModuleInfo,
  SemanticReferenceInfo,
  SemanticSymbolInfo,
  SimWaveformJson,
  SimulateOptions,
  SimulateResult,
  Smt2Result,
  VerifyOptions,
  VerifyReportJson,
  VerifyResult,
  VerifyWaveformJson,
} from './types.js';

type NormalizedInput =
  | { mode: 'single'; filename: string; source: string }
  | { mode: 'workspace'; filesJson: string; entryFilesJson: string };

function isNodeRuntime(): boolean {
  const proc = (globalThis as { process?: { versions?: { node?: string } } })
    .process;
  return typeof proc?.versions?.node === 'string';
}

function pickNum(val: number | undefined, fallback: number): number {
  return val !== undefined ? val : fallback;
}

function pickStr(
  primary: string | undefined,
  secondary: string | undefined,
): string {
  if (primary !== undefined) {
    return primary;
  }
  return secondary !== undefined ? secondary : '';
}

function normalizeFixIt(
  fx: Partial<NsxDiagnostic['fixits'][number]>,
  parentFile: string,
  parentLine: number,
  parentCol: number,
): NsxDiagnostic['fixits'][number] {
  const fxLine = pickNum(fx.line, parentLine);
  const fxCol = pickNum(fx.column, parentCol);
  const fxEndLine = pickNum(fx.end_line, fxLine);
  const fxEndCol = pickNum(fx.end_column, fxCol);
  const fxFile = pickStr(fx.file, parentFile);
  const desc = pickStr(fx.message, fx.description);
  const range = fx.range ?? {
    file: fxFile,
    line: fxLine,
    column: fxCol,
    end_line: fxEndLine,
    end_column: fxEndCol,
  };
  return {
    file: fxFile,
    line: fxLine,
    column: fxCol,
    end_line: fxEndLine,
    end_column: fxEndCol,
    range,
    replacement: pickStr(fx.replacement, ''),
    message: desc,
    description: desc,
  };
}

function normalizeDiagnostic(raw: Partial<NsxDiagnostic>): NsxDiagnostic {
  const line = pickNum(raw.line, 1);
  const col = pickNum(raw.column, 1);
  const endLine = pickNum(raw.end_line, line);
  const endCol = pickNum(raw.end_column, col);
  const file = pickStr(raw.file, '');
  const msg = pickStr(raw.message, raw.reason);
  const specId = pickStr(raw.spec_id, raw.req_id);
  const fixits = (raw.fixits ?? []).map((fx) =>
    normalizeFixIt(fx, file, line, col),
  );
  return {
    ...(raw.schema_version !== undefined
      ? { schema_version: raw.schema_version }
      : {}),
    severity: raw.severity ?? 'error',
    code: pickStr(raw.code, ''),
    stage: pickStr(raw.stage, ''),
    spec_id: specId,
    req_id: specId,
    file,
    line,
    column: col,
    end_line: endLine,
    end_column: endCol,
    message: msg,
    reason: msg,
    fixits,
  };
}

function parseDiagnosticsJson(jsonText: string): NsxDiagnostic[] {
  if (!jsonText) {
    return [];
  }
  const parsed = JSON.parse(jsonText) as Array<Partial<NsxDiagnostic>>;
  return parsed.map(normalizeDiagnostic);
}

function normalizeDesignInput(input: NsxDesignInput): NormalizedInput {
  if (typeof input === 'string') {
    return { mode: 'single', filename: 'input.nsx', source: input };
  }
  if (Array.isArray(input)) {
    return {
      mode: 'workspace',
      filesJson: JSON.stringify(input),
      entryFilesJson: '[]',
    };
  }
  if ('source' in input) {
    return {
      mode: 'single',
      filename: input.filename ?? 'input.nsx',
      source: input.source,
    };
  }
  const wsInput = input as {
    files: readonly NsxVirtualFile[] | Record<string, string>;
    entryFiles?: readonly string[];
  };
  return {
    mode: 'workspace',
    filesJson: JSON.stringify(wsInput.files),
    entryFilesJson: JSON.stringify(wsInput.entryFiles ?? []),
  };
}

function buildCommonOptionsPayload(
  opts?: CommonCompileOptions,
): Record<string, unknown> {
  if (!opts) {
    return {};
  }
  const out: Record<string, unknown> = {};
  const scalarKeys: Array<keyof CommonCompileOptions> = [
    'top',
    'compat',
    'edition',
    'target',
    'clockEdge',
    'resetPolarity',
    'resetMode',
    'clockName',
    'resetName',
    'optLevel',
    'debug',
    'defines',
    'undefs',
    'includeDirs',
  ];
  for (const key of scalarKeys) {
    const val = opts[key];
    if (val !== undefined) {
      out[key] = val;
    }
  }
  return out;
}

function buildEmscriptenOverrides(
  options?: NsxWasmLoaderOptions,
  resolvedWasmHref?: string,
): EmscriptenInitOverrides {
  const overrides: EmscriptenInitOverrides = {};
  if (options?.wasmBinary) {
    overrides.wasmBinary =
      options.wasmBinary instanceof Uint8Array
        ? options.wasmBinary.slice()
        : options.wasmBinary.slice(0);
  }
  if (options?.locateFile) {
    overrides.locateFile = options.locateFile;
  } else if (resolvedWasmHref) {
    overrides.locateFile = (p: string, dir: string) =>
      p.endsWith('.wasm') ? resolvedWasmHref : `${dir}${p}`;
  }
  return overrides;
}

async function resolveNodeFactory(
  options?: NsxWasmLoaderOptions,
): Promise<{ factory: NsxRawWasmModuleFactory; wasmPath?: string }> {
  const [{ existsSync }, { createRequire }, { dirname, resolve }, { fileURLToPath }] =
    await Promise.all([
      import('node:fs'),
      import('node:module'),
      import('node:path'),
      import('node:url'),
    ]);
  const hereDir = dirname(fileURLToPath(import.meta.url));
  const candidates: string[] = [];
  if (options?.moduleJsPathOrUrl) {
    const raw = options.moduleJsPathOrUrl;
    candidates.push(
      raw instanceof URL
        ? raw.protocol === 'file:'
          ? fileURLToPath(raw)
          : raw.href
        : raw.startsWith('file://')
          ? fileURLToPath(raw)
          : resolve(raw),
    );
  } else {
    candidates.push(
      resolve(hereDir, 'wasm', 'nsx_frontend.js'),
      resolve(hereDir, '..', 'dist', 'wasm', 'nsx_frontend.js'),
      resolve(hereDir, '..', '..', 'build-wasm', 'nsx_frontend.js'),
      resolve(hereDir, '..', '..', '..', 'build-wasm', 'nsx_frontend.js'),
    );
  }
  const foundJs = candidates.find((p) => existsSync(p));
  if (!foundJs) {
    throw new Error(
      `Unable to locate nsx_frontend.js (searched: ${candidates.join(', ')})`,
    );
  }
  let wasmPath: string | undefined;
  if (options?.wasmPathOrUrl) {
    const rawWasm = options.wasmPathOrUrl;
    wasmPath =
      rawWasm instanceof URL
        ? rawWasm.protocol === 'file:'
          ? fileURLToPath(rawWasm)
          : rawWasm.href
        : rawWasm.startsWith('file://')
          ? fileURLToPath(rawWasm)
          : resolve(rawWasm);
  } else {
    const siblingWasm = resolve(dirname(foundJs), 'nsx_frontend.wasm');
    if (existsSync(siblingWasm)) {
      wasmPath = siblingWasm;
    }
  }
  const req = createRequire(import.meta.url);
  const loaded = req(foundJs) as
    | NsxRawWasmModuleFactory
    | { default: NsxRawWasmModuleFactory };
  const factory = typeof loaded === 'function' ? loaded : loaded.default;
  return { factory, ...(wasmPath !== undefined ? { wasmPath } : {}) };
}

async function resolveBrowserFactory(
  options?: NsxWasmLoaderOptions,
): Promise<{ factory: NsxRawWasmModuleFactory; wasmHref?: string }> {
  const jsUrl = options?.moduleJsPathOrUrl
    ? String(options.moduleJsPathOrUrl)
    : new URL('./wasm/nsx_frontend.js', import.meta.url).href;
  const wasmHref = options?.wasmPathOrUrl
    ? String(options.wasmPathOrUrl)
    : new URL('./wasm/nsx_frontend.wasm', import.meta.url).href;
  let factory: NsxRawWasmModuleFactory | undefined;
  try {
    const imported = (await import(jsUrl)) as {
      default?: NsxRawWasmModuleFactory;
      createNsxFrontendModule?: NsxRawWasmModuleFactory;
    };
    factory =
      imported.default ??
      imported.createNsxFrontendModule ??
      (
        globalThis as {
          createNsxFrontendModule?: NsxRawWasmModuleFactory;
        }
      ).createNsxFrontendModule;
  } catch {
    // Fallback to UMD fetch evaluation below when raw UMD script is served directly.
  }
  if (typeof factory !== 'function' && typeof globalThis.fetch === 'function') {
    const resp = await globalThis.fetch(jsUrl);
    if (!resp.ok) {
      throw new Error(`Failed fetching Wasm loader '${jsUrl}' (${resp.status})`);
    }
    const scriptText = await resp.text();
    const umdExports: Record<string, unknown> = {};
    const umdModule: { exports: unknown } = { exports: umdExports };
    const evalUmd = new Function(
      'exports',
      'module',
      `${scriptText}\nreturn (module && module.exports && (module.exports.default || module.exports)) || (typeof createNsxFrontendModule === 'function' ? createNsxFrontendModule : undefined);`,
    ) as (
      exp: Record<string, unknown>,
      mod: { exports: unknown },
    ) => NsxRawWasmModuleFactory | undefined;
    factory = evalUmd(umdExports, umdModule);
  }
  if (typeof factory !== 'function') {
    throw new Error(
      `Loaded module '${jsUrl}' did not export createNsxFrontendModule`,
    );
  }
  return { factory, wasmHref };
}

function mapCompileResult(raw: NsxRawCompileBindingResult): CheckResult {
  return {
    ok: raw.ok,
    selectedModule: raw.selectedModule,
    coreIr: raw.coreIrJson
      ? (JSON.parse(raw.coreIrJson) as CoreIrModuleJson)
      : null,
    programCoreIr: raw.programCoreIrJson
      ? (JSON.parse(raw.programCoreIrJson) as CoreIrProgramJson)
      : null,
    diagnostics: parseDiagnosticsJson(raw.diagnosticsJson),
    requirements: raw.requirementsJson
      ? (JSON.parse(raw.requirementsJson) as string[])
      : [],
    errorMessage: raw.errorMessage,
  };
}

function mapVerifyResult(raw: NsxRawVerifyBindingResult): VerifyResult {
  const report = raw.reportJson
    ? (JSON.parse(raw.reportJson) as VerifyReportJson)
    : null;
  if (report && typeof report.prove !== 'boolean') {
    report.prove = report.mode === 'k-induction';
  }
  const waveform = raw.waveformJson
    ? (JSON.parse(raw.waveformJson) as VerifyWaveformJson)
    : null;
  let violationCycle: number | null = waveform?.violation_cycle ?? null;
  if (violationCycle === null && report) {
    const satProp = report.properties.find(
      (p) => p.status === 'SAT' && typeof p.violation_cycle === 'number',
    );
    violationCycle = satProp?.violation_cycle ?? null;
  }
  return {
    ok: raw.ok,
    passed: raw.passed,
    selectedModule: raw.selectedModule,
    overallStatus: raw.overallStatus,
    violationCycle,
    report,
    vcd: raw.vcd,
    waveform,
    diagnostics: parseDiagnosticsJson(raw.diagnosticsJson),
    errorMessage: raw.errorMessage,
  };
}

function mapSimResult(raw: NsxRawSimBindingResult): SimulateResult {
  return {
    ok: raw.ok,
    passed: raw.passed,
    selectedModule: raw.selectedModule,
    stopReason: raw.stopReason,
    cyclesExecuted: raw.cyclesExecuted,
    stdout: raw.stdoutText,
    report: raw.reportJson
      ? (JSON.parse(raw.reportJson) as Record<string, unknown>)
      : null,
    vcd: raw.vcd,
    waveform: raw.waveformJson
      ? (JSON.parse(raw.waveformJson) as SimWaveformJson)
      : null,
    diagnostics: parseDiagnosticsJson(raw.diagnosticsJson),
    errorMessage: raw.errorMessage,
  };
}

export class NsxWasmEngine {
  readonly raw: NsxRawWasmModule;

  constructor(rawModule: NsxRawWasmModule) {
    this.raw = rawModule;
  }

  static async create(options?: NsxWasmLoaderOptions): Promise<NsxWasmEngine> {
    if (options?.moduleFactory) {
      const wasmHref = options.wasmPathOrUrl
        ? String(options.wasmPathOrUrl)
        : undefined;
      const raw = await options.moduleFactory(
        buildEmscriptenOverrides(options, wasmHref),
      );
      return new NsxWasmEngine(raw);
    }
    if (isNodeRuntime()) {
      const { factory, wasmPath } = await resolveNodeFactory(options);
      const raw = await factory(buildEmscriptenOverrides(options, wasmPath));
      return new NsxWasmEngine(raw);
    }
    const { factory, wasmHref } = await resolveBrowserFactory(options);
    const raw = await factory(buildEmscriptenOverrides(options, wasmHref));
    return new NsxWasmEngine(raw);
  }

  version(): string {
    return this.raw.version();
  }

  format(source: string): string {
    return this.raw.formatSource(source);
  }

  formatResult(source: string): FormatResult {
    return { formatted: this.raw.formatSource(source) };
  }

  check(input: NsxDesignInput, options?: CheckOptions): CheckResult {
    const norm = normalizeDesignInput(input);
    const payload = buildCommonOptionsPayload(options);
    payload['checkOnly'] = options?.checkOnly ?? true;
    const optJson = JSON.stringify(payload);
    const raw =
      norm.mode === 'single'
        ? this.raw.checkSource(norm.filename, norm.source, optJson)
        : this.raw.checkWorkspace(norm.filesJson, norm.entryFilesJson, optJson);
    return mapCompileResult(raw);
  }

  compile(input: NsxDesignInput, options?: CheckOptions): CheckResult {
    const norm = normalizeDesignInput(input);
    const payload = buildCommonOptionsPayload(options);
    if (options?.checkOnly !== undefined) {
      payload['checkOnly'] = options.checkOnly;
    }
    const optJson = JSON.stringify(payload);
    const raw =
      norm.mode === 'single'
        ? this.raw.compileSource(norm.filename, norm.source, optJson)
        : norm.entryFilesJson === '[]'
          ? this.raw.checkWorkspace(
              norm.filesJson,
              norm.entryFilesJson,
              JSON.stringify({ ...payload, checkOnly: options?.checkOnly ?? false }),
            )
          : this.raw.compileWorkspace(
              norm.filesJson,
              norm.entryFilesJson,
              optJson,
            );
    return mapCompileResult(raw);
  }

  lint(input: NsxDesignInput, options?: LintOptions): LintResult {
    const norm = normalizeDesignInput(input);
    const payload = buildCommonOptionsPayload(options);
    if (options?.rules) {
      payload['rules'] = options.rules;
    }
    if (options?.disabledRules) {
      payload['disabledRules'] = options.disabledRules;
    }
    if (options?.allowedFiles) {
      payload['allowedFiles'] = options.allowedFiles;
    }
    const optJson = JSON.stringify(payload);
    let raw: NsxRawCompileBindingResult;
    if (norm.mode === 'single') {
      raw = this.raw.lintSource(norm.filename, norm.source, optJson);
    } else {
      let entryJson = norm.entryFilesJson;
      if (entryJson === '[]') {
        const parsedFiles = JSON.parse(norm.filesJson) as
          | NsxVirtualFile[]
          | Record<string, string>;
        const paths = Array.isArray(parsedFiles)
          ? parsedFiles.map((f) => f.path)
          : Object.keys(parsedFiles);
        entryJson = JSON.stringify(
          paths.filter((p) => p.endsWith('.nsx') || p.endsWith('.nsl')),
        );
      }
      raw = this.raw.lintWorkspace(norm.filesJson, entryJson, optJson);
    }
    return {
      ok: raw.ok,
      selectedModule: raw.selectedModule,
      diagnostics: parseDiagnosticsJson(raw.diagnosticsJson),
      errorMessage: raw.errorMessage,
    };
  }

  analyze(input: NsxDesignInput, options?: AnalyzeOptions): AnalyzeResult {
    const norm = normalizeDesignInput(input);
    const payload = buildCommonOptionsPayload(options);
    if (options?.lint !== undefined) {
      payload['lint'] = options.lint;
    }
    if (options?.rules) {
      payload['rules'] = options.rules;
    }
    if (options?.disabledRules) {
      payload['disabledRules'] = options.disabledRules;
    }
    if (options?.allowedFiles) {
      payload['allowedFiles'] = options.allowedFiles;
    }
    if (options?.query) {
      payload['query'] = options.query;
    }
    if (options?.queries) {
      payload['queries'] = options.queries;
    }
    const optJson = JSON.stringify(payload);
    const rawJson =
      norm.mode === 'single'
        ? this.raw.analyzeSource(norm.filename, norm.source, optJson)
        : this.raw.analyzeWorkspace(
            norm.filesJson,
            norm.entryFilesJson,
            optJson,
          );
    const parsed = JSON.parse(rawJson) as {
      ok: boolean;
      error_message?: string;
      diagnostics: Array<Partial<NsxDiagnostic>>;
      symbols: SemanticSymbolInfo[];
      references: SemanticReferenceInfo[];
      modules: SemanticModuleInfo[];
      hover: SemanticHoverInfo | null;
      definition: SemanticDefinitionInfo | null;
      query_results?: CursorQueryResult[];
    };
    return {
      ok: parsed.ok,
      errorMessage: parsed.error_message ?? '',
      diagnostics: (parsed.diagnostics ?? []).map(normalizeDiagnostic),
      symbols: parsed.symbols ?? [],
      references: parsed.references ?? [],
      modules: parsed.modules ?? [],
      hover: parsed.hover ?? null,
      definition: parsed.definition ?? null,
      queryResults: parsed.query_results ?? [],
    };
  }

  verify(input: NsxDesignInput, options?: VerifyOptions): VerifyResult {
    const norm = normalizeDesignInput(input);
    const bound = options?.bound ?? 10;
    const prove = options?.prove ?? false;
    const optJson = JSON.stringify(buildCommonOptionsPayload(options));
    const raw =
      norm.mode === 'single'
        ? this.raw.verifySource(norm.filename, norm.source, bound, prove, optJson)
        : this.raw.verifyWorkspace(
            norm.filesJson,
            norm.entryFilesJson,
            bound,
            prove,
            optJson,
          );
    return mapVerifyResult(raw);
  }

  simulate(input: NsxDesignInput, options?: SimulateOptions): SimulateResult {
    const norm = normalizeDesignInput(input);
    const maxCycles = options?.maxCycles ?? 100;
    const stimulus = options?.stimulus ?? '';
    const optJson = JSON.stringify(buildCommonOptionsPayload(options));
    const raw =
      norm.mode === 'single'
        ? this.raw.simulateSource(
            norm.filename,
            norm.source,
            maxCycles,
            stimulus,
            optJson,
          )
        : this.raw.simulateWorkspace(
            norm.filesJson,
            norm.entryFilesJson,
            maxCycles,
            stimulus,
            optJson,
          );
    return mapSimResult(raw);
  }

  diagram(input: NsxDesignInput, options?: DiagramOptions): DiagramResult {
    const norm = normalizeDesignInput(input);
    const payload = buildCommonOptionsPayload(options);
    if (options?.kind) {
      payload['kind'] = options.kind;
    }
    if (options?.format) {
      payload['format'] = options.format;
    }
    const optJson = JSON.stringify(payload);
    const rawJson =
      norm.mode === 'single'
        ? this.raw.diagramSource(norm.filename, norm.source, optJson)
        : this.raw.diagramWorkspace(
            norm.filesJson,
            norm.entryFilesJson,
            optJson,
          );
    const parsed = JSON.parse(rawJson) as {
      ok: boolean;
      kind: DiagramKind;
      format: DiagramFormat;
      top_module: string;
      output: string;
      graph: DiagramGraphJson | null;
      diagnostics: Array<Partial<NsxDiagnostic>>;
      error_message?: string;
    };
    return {
      ok: parsed.ok,
      kind: parsed.kind,
      format: parsed.format,
      topModule: parsed.top_module,
      output: parsed.output,
      graph: parsed.graph ?? null,
      diagnostics: (parsed.diagnostics ?? []).map(normalizeDiagnostic),
      errorMessage: parsed.error_message ?? '',
    };
  }

  emitDebugSv(input: NsxDesignInput, options?: DebugSvOptions): DebugSvResult {
    const norm = normalizeDesignInput(input);
    const payload = buildCommonOptionsPayload(options);
    if (options?.declarationsOnly !== undefined) {
      payload['declarationsOnly'] = options.declarationsOnly;
    }
    if (options?.emitHeaderComment !== undefined) {
      payload['emitHeaderComment'] = options.emitHeaderComment;
    }
    if (options?.emitInitComments !== undefined) {
      payload['emitInitComments'] = options.emitInitComments;
    }
    if (options?.emitSourceLocComments !== undefined) {
      payload['emitSourceLocComments'] = options.emitSourceLocComments;
    }
    const optJson = JSON.stringify(payload);
    const rawJson =
      norm.mode === 'single'
        ? this.raw.emitDebugSvSource(norm.filename, norm.source, optJson)
        : this.raw.emitDebugSvWorkspace(
            norm.filesJson,
            norm.entryFilesJson,
            optJson,
          );
    const parsed = JSON.parse(rawJson) as {
      ok: boolean;
      top_module: string;
      sv: string;
      debug_map: DebugMapJson | null;
      diagnostics: Array<Partial<NsxDiagnostic>>;
      error_message?: string;
    };
    return {
      ok: parsed.ok,
      topModule: parsed.top_module,
      sv: parsed.sv,
      debugMap: parsed.debug_map ?? null,
      diagnostics: (parsed.diagnostics ?? []).map(normalizeDiagnostic),
      errorMessage: parsed.error_message ?? '',
    };
  }

  emitSmt2(
    filename: string,
    source: string,
    bound = 10,
    options?: CommonCompileOptions,
  ): Smt2Result {
    const optJson = JSON.stringify(buildCommonOptionsPayload(options));
    const raw = this.raw.emitSmt2Source(filename, source, bound, optJson);
    return {
      ok: raw.ok,
      selectedModule: raw.selectedModule,
      smt2: raw.smt2,
      diagnostics: parseDiagnosticsJson(raw.diagnosticsJson),
      errorMessage: raw.errorMessage,
    };
  }
}
