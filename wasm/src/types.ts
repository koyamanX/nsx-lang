// SPDX-License-Identifier: Apache-2.0

// ============================================================================
// Virtual Files & Workspace Inputs
// ============================================================================

export interface NsxVirtualFile {
  path: string;
  content: string;
}

export interface NsxSourceInput {
  filename?: string;
  source: string;
}

export interface NsxWorkspaceInput {
  files: readonly NsxVirtualFile[] | Record<string, string>;
  entryFiles?: readonly string[];
}

export type NsxDesignInput =
  | string
  | NsxSourceInput
  | readonly NsxVirtualFile[]
  | NsxWorkspaceInput;

// ============================================================================
// Diagnostics, Source Locations, & Fix-It Hints
// ============================================================================

export type DiagnosticSeverity = 'error' | 'warning' | 'info' | 'hint';

export interface SourceLocation {
  file: string;
  line: number;
  column: number;
  end_line?: number;
  end_column?: number;
  endLine?: number;
  endColumn?: number;
}

export interface FixItRange {
  file: string;
  line: number;
  column: number;
  end_line: number;
  end_column: number;
}

export interface FixItHint {
  file: string;
  line: number;
  column: number;
  end_line: number;
  end_column: number;
  range?: FixItRange;
  replacement: string;
  message: string;
  description: string;
}

export interface NsxDiagnostic {
  schema_version?: string;
  severity: DiagnosticSeverity;
  code: string;
  stage: string;
  spec_id: string;
  req_id: string;
  file: string;
  line: number;
  column: number;
  end_line: number;
  end_column: number;
  message: string;
  reason: string;
  fixits: FixItHint[];
}

// ============================================================================
// Common Frontend Options
// ============================================================================

export type CompatOption = 'nsx' | 'strict' | 'nsl';
export type EditionOption = '1.0' | '1.1';
export type CompileTargetOption = 'synth' | 'sim';
export type ClockEdgeOption = 'rising' | 'falling';
export type ResetPolarityOption = 'active-high' | 'active-low';
export type ResetModeOption = 'async' | 'sync';
export type OptLevelOption = '0' | '1' | '2' | 'O0' | 'O1' | 'O2';

export interface CommonCompileOptions {
  top?: string;
  compat?: CompatOption;
  edition?: EditionOption;
  target?: CompileTargetOption;
  clockEdge?: ClockEdgeOption;
  resetPolarity?: ResetPolarityOption;
  resetMode?: ResetModeOption;
  clockName?: string;
  resetName?: string;
  optLevel?: OptLevelOption;
  debug?: boolean;
  defines?: Record<string, string>;
  undefs?: readonly string[];
  includeDirs?: readonly string[];
}

export interface CheckOptions extends CommonCompileOptions {
  checkOnly?: boolean;
}

export interface CoreIrModuleJson {
  schema_version?: string;
  module: string;
  ports?: Array<Record<string, unknown>>;
  wires?: Array<Record<string, unknown>>;
  registers?: Array<Record<string, unknown>>;
  memories?: Array<Record<string, unknown>>;
  outputs?: Array<Record<string, unknown>>;
  [key: string]: unknown;
}

export interface CoreIrProgramJson {
  schema_version?: string;
  modules: CoreIrModuleJson[];
}

export interface CheckResult {
  ok: boolean;
  selectedModule: string;
  coreIr: CoreIrModuleJson | null;
  programCoreIr: CoreIrProgramJson | null;
  diagnostics: NsxDiagnostic[];
  requirements: string[];
  errorMessage: string;
}

// ============================================================================
// SemanticIndex Analysis, Hover, & Go-To-Definition
// ============================================================================

export interface CursorQuery {
  file?: string;
  line: number;
  column: number;
}

export interface SemanticWidthInfo {
  t: number;
  v: number;
  s: number;
}

export interface SemanticSpanInfo {
  file: string;
  line: number;
  column: number;
  end_line: number;
  end_column: number;
  endLine?: number;
  endColumn?: number;
}

export interface SemanticSymbolInfo {
  id: number;
  name: string;
  kind: string;
  spec_id: string;
  module: string;
  scope: string;
  type_name: string;
  decl_span: SemanticSpanInfo;
  bit_width: number;
  width: SemanticWidthInfo;
  is_signed: boolean;
  width_resolved: boolean;
  mem_depth: number;
  is_implicit: boolean;
  reference_count: number;
}

export interface SemanticReferenceInfo {
  ref_span: SemanticSpanInfo;
  module: string;
  target_id: number;
  target_name: string;
  target_kind: string;
  bit_width: number;
  is_signed: boolean;
  width_resolved: boolean;
  is_write: boolean;
}

export interface SemanticModuleInfo {
  name: string;
  file: string;
  line: number;
  column: number;
  is_interface: boolean;
  is_simulation: boolean;
  has_parse_error: boolean;
  ports: string[];
  states: string[];
}

export interface SemanticHoverInfo {
  contents: string;
  signature: string;
  symbol_name: string;
  kind: string;
  spec_id: string;
  module: string;
  bit_width: number;
  is_signed: boolean;
  range: SemanticSpanInfo | null;
}

export interface SemanticDefinitionInfo {
  file: string;
  line: number;
  column: number;
  end_line: number;
  end_column: number;
  symbol_name: string;
  kind: string;
}

export interface CursorQueryResult {
  file: string;
  line: number;
  column: number;
  is_reference: boolean;
  is_declaration: boolean;
  hover: SemanticHoverInfo | null;
  definition: SemanticDefinitionInfo | null;
}

export interface AnalyzeOptions extends CommonCompileOptions {
  lint?: boolean;
  rules?: readonly string[];
  disabledRules?: readonly string[];
  allowedFiles?: readonly string[];
  query?: CursorQuery;
  queries?: readonly CursorQuery[];
}

export interface AnalyzeResult {
  ok: boolean;
  errorMessage: string;
  diagnostics: NsxDiagnostic[];
  symbols: SemanticSymbolInfo[];
  references: SemanticReferenceInfo[];
  modules: SemanticModuleInfo[];
  hover: SemanticHoverInfo | null;
  definition: SemanticDefinitionInfo | null;
  queryResults: CursorQueryResult[];
}

// ============================================================================
// Format & Lint
// ============================================================================

export interface FormatResult {
  formatted: string;
}

export interface LintOptions extends CommonCompileOptions {
  rules?: readonly string[];
  disabledRules?: readonly string[];
  allowedFiles?: readonly string[];
}

export interface LintResult {
  ok: boolean;
  selectedModule: string;
  diagnostics: NsxDiagnostic[];
  errorMessage: string;
}

// ============================================================================
// Bitwuzla SMT Verification (`@nsx/ui`-Compatible Counterexample Waveform)
// ============================================================================

export type VerifyOverallStatus =
  | 'SAFE'
  | 'PROVED'
  | 'VIOLATED'
  | 'INCONCLUSIVE'
  | string;

export interface VerifyOptions extends CommonCompileOptions {
  bound?: number;
  prove?: boolean;
}

export interface VerifyViolatedPropertyJson {
  kind: string;
  req_id: string;
  code: string;
  target: string;
  description: string;
  violation_cycle: number;
  primary_loc?: SourceLocation;
  secondary_loc?: SourceLocation;
}

export interface VerifyPropertyEntryJson {
  kind: string;
  req_id: string;
  code: string;
  target: string;
  description?: string;
  status: string;
  violation_cycle?: number;
  primary_loc?: SourceLocation;
  secondary_loc?: SourceLocation;
}

export interface VerifyReportJson {
  schema_version?: string;
  module: string;
  mode?: 'bmc' | 'k-induction' | string;
  bound: number;
  prove: boolean;
  overall_status: VerifyOverallStatus;
  properties: VerifyPropertyEntryJson[];
}

export interface WasmWaveClockSpec {
  name: string;
  edge: string;
}

export interface WasmWaveResetSpec {
  name: string;
  polarity: string;
}

export interface WasmWaveSignalBase {
  name: string;
  display_name?: string;
  kind?: string;
  width: number;
  values_bin: string[];
  values_hex?: string[];
  state_names?: string[];
}

export interface VerifySignalJson extends WasmWaveSignalBase {
  post_edge_bin?: string;
  post_edge_state?: string;
}

export interface VerifyMemWriteJson {
  cycle: number;
  write_index: number;
  memory: string;
  memory_loc?: SourceLocation;
  loc?: SourceLocation;
  addr_width: number;
  data_width: number;
  addr_bin: string;
  addr_hex?: string;
  data_bin: string;
  data_hex?: string;
}

export interface VerifyViolationEntryJson {
  property: VerifyViolatedPropertyJson;
  num_cycles: number;
  signals: VerifySignalJson[];
  clock?: WasmWaveClockSpec;
  reset?: WasmWaveResetSpec;
  memory_writes?: VerifyMemWriteJson[];
}

export interface VerifyWaveformJson {
  schema_version?: string;
  module: string;
  overall_status?: string;
  num_cycles?: number;
  violation_cycle?: number;
  violated_property?: VerifyViolatedPropertyJson;
  clock?: WasmWaveClockSpec;
  reset?: WasmWaveResetSpec;
  signals?: VerifySignalJson[];
  memory_writes?: VerifyMemWriteJson[];
  violations?: VerifyViolationEntryJson[];
}

export interface VerifyResult {
  ok: boolean;
  passed: boolean;
  selectedModule: string;
  overallStatus: VerifyOverallStatus;
  violationCycle: number | null;
  report: VerifyReportJson | null;
  vcd: string;
  waveform: VerifyWaveformJson | null;
  diagnostics: NsxDiagnostic[];
  errorMessage: string;
}

export interface Smt2Result {
  ok: boolean;
  selectedModule: string;
  smt2: string;
  diagnostics: NsxDiagnostic[];
  errorMessage: string;
}

// ============================================================================
// 4-State Cycle Simulation (`@nsx/ui`-Compatible Waveform)
// ============================================================================

export interface SimulateOptions extends CommonCompileOptions {
  maxCycles?: number;
  stimulus?: string;
}

export interface SimSignalJson extends WasmWaveSignalBase {
  local_name?: string;
  scope?: string[];
  is_control?: boolean;
  control_kind?: string;
  fsm_enum?: string[];
  fired_cycles?: number[];
}

export interface SimControlActivityJson {
  cycle: number;
  fired_controls: string[];
  active_guards: number;
  total_guards: number;
}

export interface SimEventJson {
  cycle: number;
  kind: string;
  text: string;
  req_id?: string;
  target?: string;
}

export interface SimWaveformJson {
  schema_version?: string;
  module: string;
  signals: SimSignalJson[];
  passed?: boolean;
  stop_reason?: string;
  cycles_executed?: number;
  num_samples?: number;
  clock?: WasmWaveClockSpec;
  reset?: WasmWaveResetSpec;
  stdout?: string;
  warnings?: string[];
  errors?: string[];
  control_activity?: SimControlActivityJson[];
  events?: SimEventJson[];
}

export interface SimulateResult {
  ok: boolean;
  passed: boolean;
  selectedModule: string;
  stopReason: string;
  cyclesExecuted: number;
  stdout: string;
  report: Record<string, unknown> | null;
  vcd: string;
  waveform: SimWaveformJson | null;
  diagnostics: NsxDiagnostic[];
  errorMessage: string;
}

// ============================================================================
// Diagram Generation (`@nsx/ui`-Compatible `DiagramGraphJson`)
// ============================================================================

export type DiagramKind = 'block' | 'fsm' | 'flow';
export type DiagramFormat = 'json' | 'svg' | 'mermaid';

export interface DiagramOptions extends CommonCompileOptions {
  kind?: DiagramKind;
  format?: DiagramFormat;
}

export interface DiagramLabelJson {
  text: string;
}

export interface DiagramPoint {
  x: number;
  y: number;
}

export interface DiagramEdgeSectionJson {
  startPoint: DiagramPoint;
  endPoint: DiagramPoint;
  id?: string;
  bendPoints?: DiagramPoint[];
}

export interface WasmDiagramBoxBounds {
  x?: number;
  y?: number;
  width?: number;
  height?: number;
}

export interface WasmDiagramLabeledItem {
  id: string;
  label?: string;
  labels?: DiagramLabelJson[];
  loc?: SourceLocation;
}

export interface DiagramPortJson
  extends WasmDiagramLabeledItem,
    WasmDiagramBoxBounds {
  name?: string;
  direction?: string;
  side?: string;
  port_kind?: string;
  control_kind?: string;
  bit_width?: number;
  signed?: boolean;
  properties?: Record<string, string>;
}

export interface DiagramNodeJson
  extends WasmDiagramLabeledItem,
    WasmDiagramBoxBounds {
  kind?: string;
  is_initial?: boolean;
  ports?: DiagramPortJson[];
  properties?: Record<string, string>;
}

export interface DiagramEdgeJson extends WasmDiagramLabeledItem {
  sources?: string[];
  targets?: string[];
  source_node?: string;
  source_port?: string;
  target_node?: string;
  target_port?: string;
  bit_width?: number;
  edge_kind?: string;
  control_kind?: string;
  style?: string;
  sections?: DiagramEdgeSectionJson[];
}

export interface DiagramGraphJson extends WasmDiagramBoxBounds {
  schema_version?: string;
  id?: string;
  kind?: DiagramKind | string;
  module?: string;
  base_module?: string;
  loc?: SourceLocation;
  layoutOptions?: Record<string, string>;
  nodes?: DiagramNodeJson[];
  children?: DiagramNodeJson[];
  edges?: DiagramEdgeJson[];
}

export interface DiagramResult {
  ok: boolean;
  kind: DiagramKind;
  format: DiagramFormat;
  topModule: string;
  output: string;
  graph: DiagramGraphJson | null;
  diagnostics: NsxDiagnostic[];
  errorMessage: string;
}

// ============================================================================
// CIRCT-Free 1:1 SystemVerilog Preview & Debug Map (`@nsx/ui`-Compatible)
// ============================================================================

export interface DebugSvOptions extends CommonCompileOptions {
  declarationsOnly?: boolean;
  emitHeaderComment?: boolean;
  emitInitComments?: boolean;
  emitSourceLocComments?: boolean;
}

export interface DebugMapJson {
  schema_version?: string;
  module: string;
  opt_level?: string;
  debug?: boolean;
  instances?: Array<Record<string, unknown>>;
  ports?: Array<Record<string, unknown>>;
  wires?: Array<Record<string, unknown>>;
  registers?: Array<Record<string, unknown>>;
  memories?: Array<Record<string, unknown>>;
  fsm_states?: Array<Record<string, unknown>>;
  signals?: Array<Record<string, unknown>>;
}

export interface DebugSvResult {
  ok: boolean;
  topModule: string;
  sv: string;
  debugMap: DebugMapJson | null;
  diagnostics: NsxDiagnostic[];
  errorMessage: string;
}

// ============================================================================
// Raw Embind Module Contract, Loader Options, & Cancellation Error
// ============================================================================

export interface NsxRawCompileBindingResult {
  ok: boolean;
  selectedModule: string;
  coreIrJson: string;
  programCoreIrJson: string;
  diagnosticsJson: string;
  requirementsJson: string;
  errorMessage: string;
}

export interface NsxRawSmtBindingResult {
  ok: boolean;
  selectedModule: string;
  smt2: string;
  diagnosticsJson: string;
  errorMessage: string;
}

export interface NsxRawVerifyBindingResult {
  ok: boolean;
  passed: boolean;
  selectedModule: string;
  overallStatus: string;
  reportJson: string;
  vcd: string;
  waveformJson: string;
  diagnosticsJson: string;
  errorMessage: string;
}

export interface NsxRawSimBindingResult {
  ok: boolean;
  passed: boolean;
  selectedModule: string;
  stopReason: string;
  cyclesExecuted: number;
  stdoutText: string;
  reportJson: string;
  vcd: string;
  waveformJson: string;
  diagnosticsJson: string;
  errorMessage: string;
}

export interface NsxRawWasmModule {
  version(): string;
  formatSource(source: string): string;
  compileSource(
    filename: string,
    source: string,
    optionsJson: string,
  ): NsxRawCompileBindingResult;
  compileWorkspace(
    filesJson: string,
    entryFilesJson: string,
    optionsJson: string,
  ): NsxRawCompileBindingResult;
  checkSource(
    filename: string,
    source: string,
    optionsJson: string,
  ): NsxRawCompileBindingResult;
  checkWorkspace(
    filesJson: string,
    entryFilesJson: string,
    optionsJson: string,
  ): NsxRawCompileBindingResult;
  lintSource(
    filename: string,
    source: string,
    optionsJson: string,
  ): NsxRawCompileBindingResult;
  lintWorkspace(
    filesJson: string,
    entryFilesJson: string,
    optionsJson: string,
  ): NsxRawCompileBindingResult;
  analyzeSource(filename: string, source: string, optionsJson: string): string;
  analyzeWorkspace(
    filesJson: string,
    entryFilesJson: string,
    optionsJson: string,
  ): string;
  diagramSource(filename: string, source: string, optionsJson: string): string;
  diagramWorkspace(
    filesJson: string,
    entryFilesJson: string,
    optionsJson: string,
  ): string;
  emitDebugSvSource(
    filename: string,
    source: string,
    optionsJson: string,
  ): string;
  emitDebugSvWorkspace(
    filesJson: string,
    entryFilesJson: string,
    optionsJson: string,
  ): string;
  emitSmt2Source(
    filename: string,
    source: string,
    bound: number,
    optionsJson: string,
  ): NsxRawSmtBindingResult;
  verifySource(
    filename: string,
    source: string,
    bound: number,
    prove: boolean,
    optionsJson: string,
  ): NsxRawVerifyBindingResult;
  verifyWorkspace(
    filesJson: string,
    entryFilesJson: string,
    bound: number,
    prove: boolean,
    optionsJson: string,
  ): NsxRawVerifyBindingResult;
  simulateSource(
    filename: string,
    source: string,
    maxCycles: number,
    stimulusScript: string,
    optionsJson: string,
  ): NsxRawSimBindingResult;
  simulateWorkspace(
    filesJson: string,
    entryFilesJson: string,
    maxCycles: number,
    stimulusScript: string,
    optionsJson: string,
  ): NsxRawSimBindingResult;
}

export interface EmscriptenInitOverrides {
  wasmBinary?: ArrayBuffer | Uint8Array;
  locateFile?: (path: string, scriptDirectory: string) => string;
}

export type NsxRawWasmModuleFactory = (
  overrides?: EmscriptenInitOverrides,
) => Promise<NsxRawWasmModule>;

export interface NsxWasmLoaderOptions {
  /** Custom path or URL to `nsx_frontend.js`. */
  moduleJsPathOrUrl?: string | URL;
  /** Custom path or URL to `nsx_frontend.wasm`. */
  wasmPathOrUrl?: string | URL;
  /** Pre-fetched Wasm binary bytes (`ArrayBuffer` or `Uint8Array`). */
  wasmBinary?: ArrayBuffer | Uint8Array;
  /** Emscripten `locateFile` hook for custom asset hosting. */
  locateFile?: (path: string, scriptDirectory: string) => string;
  /** Direct pre-loaded Emscripten factory override. */
  moduleFactory?: NsxRawWasmModuleFactory;
}

export interface WorkerRequestOptions {
  /** Optional `AbortSignal` to cancel an in-flight or queued Worker request. */
  signal?: AbortSignal;
  /** Optional callback receiving the monotonic `requestId` as soon as scheduled. */
  onRequestId?: (requestId: number) => void;
}

export class NsxCancelledError extends Error {
  override readonly name = 'AbortError';
  readonly code = 'NSX_CANCELLED';
  readonly requestId: number | undefined;

  constructor(requestId?: number, message?: string) {
    super(
      message ??
        (requestId !== undefined
          ? `NSX Wasm worker request #${requestId} was cancelled`
          : 'NSX Wasm worker request was cancelled'),
    );
    this.requestId = requestId;
    Object.setPrototypeOf(this, new.target.prototype);
  }
}
