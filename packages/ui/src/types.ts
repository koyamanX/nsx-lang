// SPDX-License-Identifier: Apache-2.0

export interface SourceLocation {
  file: string;
  line: number;
  column: number;
  endLine?: number;
  endColumn?: number;
}

// ============================================================================
// Diagram Types (`nsx diagram --format json`, schema_version "1.0" + ELK JSON)
// ============================================================================

export type DiagramKind = 'activity' | 'block' | 'fsm' | 'flow';

export interface DiagramLabelJson {
  text: string;
}

export interface DiagramPoint {
  x: number;
  y: number;
}

export interface DiagramEdgeSectionJson {
  id?: string;
  startPoint: DiagramPoint;
  endPoint: DiagramPoint;
  bendPoints?: DiagramPoint[];
}

export interface DiagramPortJson {
  id: string;
  name?: string;
  label?: string;
  labels?: DiagramLabelJson[];
  port_kind?: string;
  control_kind?: string;
  direction?: string;
  side?: string;
  bit_width?: number;
  signed?: boolean;
  x?: number;
  y?: number;
  width?: number;
  height?: number;
  properties?: Record<string, string>;
  loc?: SourceLocation;
}

export interface DiagramNodeJson {
  id: string;
  label?: string;
  labels?: DiagramLabelJson[];
  kind?: string;
  is_initial?: boolean;
  x?: number;
  y?: number;
  width?: number;
  height?: number;
  ports?: DiagramPortJson[];
  properties?: Record<string, string>;
  loc?: SourceLocation;
}

export interface DiagramEdgeJson {
  id: string;
  sources?: string[];
  targets?: string[];
  source_node?: string;
  source_port?: string;
  target_node?: string;
  target_port?: string;
  edge_kind?: string;
  control_kind?: string;
  style?: string;
  label?: string;
  labels?: DiagramLabelJson[];
  bit_width?: number;
  sections?: DiagramEdgeSectionJson[];
  loc?: SourceLocation;
}

export interface DiagramGraphJson {
  schema_version?: string;
  id?: string;
  kind?: DiagramKind | string;
  module?: string;
  base_module?: string;
  loc?: SourceLocation;
  width?: number;
  height?: number;
  layoutOptions?: Record<string, string>;
  children?: DiagramNodeJson[];
  nodes?: DiagramNodeJson[];
  edges?: DiagramEdgeJson[];
}

export interface NormalizedDiagramPort {
  id: string;
  name: string;
  label: string;
  portKind: 'data' | 'control';
  controlKind: '' | 'func_in' | 'func_out' | string;
  direction: 'input' | 'output' | 'inout';
  side: 'WEST' | 'EAST' | 'NORTH' | 'SOUTH';
  bitWidth: number;
  isSigned: boolean;
  x: number;
  y: number;
  width: number;
  height: number;
  properties: Record<string, string>;
  loc: SourceLocation;
}

export interface NormalizedDiagramNode {
  id: string;
  label: string;
  kind: string;
  isInitial: boolean;
  x: number;
  y: number;
  width: number;
  height: number;
  ports: NormalizedDiagramPort[];
  properties: Record<string, string>;
  loc: SourceLocation;
}

export interface NormalizedDiagramEdge {
  id: string;
  source: string;
  target: string;
  sourceNode: string;
  sourcePort: string;
  targetNode: string;
  targetPort: string;
  edgeKind: 'data' | 'control' | 'transition' | 'flow';
  controlKind: '' | 'func_in' | 'func_out' | string;
  style: 'solid' | 'dashed';
  label: string;
  bitWidth: number;
  sections?: DiagramEdgeSectionJson[];
  loc: SourceLocation;
}

export interface NormalizedDiagramGraph {
  schemaVersion: string;
  id: string;
  kind: DiagramKind;
  moduleName: string;
  baseModuleName: string;
  loc: SourceLocation;
  width: number;
  height: number;
  nodes: NormalizedDiagramNode[];
  edges: NormalizedDiagramEdge[];
}

export interface DiagramViewportTransform {
  zoom: number;
  panX: number;
  panY: number;
}

// ============================================================================
// Live Diagram Overlay Types (Waveform Cycle -> Diagram)
// ============================================================================

export type LiveValueHealth = 'normal' | 'x' | 'z' | 'active';

export interface DiagramPortLiveValue {
  portId: string;
  nodeId: string;
  signalName: string;
  formattedValue: string;
  rawBin: string;
  health: LiveValueHealth;
}

export interface DiagramEdgeLiveValue {
  edgeId: string;
  signalName: string;
  formattedValue: string;
  rawBin: string;
  health: LiveValueHealth;
  isActiveControl: boolean;
}

export interface DiagramNodeLiveHighlight {
  nodeId: string;
  badgeText: string;
  reason: 'fsm_state' | 'proc_active' | 'seq_stage_active' | 'control_active';
}

export interface DiagramCycleOverlay {
  cycle: number;
  activeFsmStates: string[];
  activeProcs: string[];
  portValues: Record<string, DiagramPortLiveValue>;
  edgeValues: Record<string, DiagramEdgeLiveValue>;
  activeNodes: Record<string, DiagramNodeLiveHighlight>;
}

// ============================================================================
// Compiler `.debug.json` Types (`coreModuleToDebugMapJson`)
// ============================================================================

export interface DebugInstanceEntry {
  logical_path: string;
  sv_path: string;
  module: string;
  loc?: SourceLocation;
}

export interface DebugPortEntry {
  name: string;
  sv_name: string;
  dir: string;
  width: number;
  implicit?: boolean;
  role?: string;
  loc?: SourceLocation;
}

export interface DebugWireEntry {
  name: string;
  sv_name: string | null;
  emitted: boolean;
  width: number;
  loc?: SourceLocation;
}

export interface DebugRegisterEntry {
  name: string;
  ir_name: string;
  sv_name: string;
  width: number;
  is_fsm_state: boolean;
  fsm_states: string[];
  loc?: SourceLocation;
}

export interface DebugMemoryEntry {
  name: string;
  sv_name: string;
  depth: number;
  width: number;
  loc?: SourceLocation;
}

export interface DebugFsmStateEntry {
  name: string;
  sv_name: string;
  width: number;
  states: string[];
  loc?: SourceLocation;
}

export interface DebugSignalEntry {
  kind: string;
  logical_name: string;
  sv_name: string | null;
  emitted: boolean;
  width: number;
  loc?: SourceLocation;
}

export interface StructMemberSliceDescriptor {
  name: string;
  msb: number;
  lsb: number;
  signed?: boolean;
  enumLabels?: string[];
}

export interface StructDescriptor {
  /** Signal logical name or suffix (e.g., "pkt" or "u0.pkt"). */
  signal: string;
  typeName?: string;
  members: StructMemberSliceDescriptor[];
}

export interface DebugMapJson {
  schema_version?: string;
  module: string;
  opt_level?: string;
  debug?: boolean;
  instances?: DebugInstanceEntry[];
  ports?: DebugPortEntry[];
  wires?: DebugWireEntry[];
  registers?: DebugRegisterEntry[];
  memories?: DebugMemoryEntry[];
  fsm_states?: DebugFsmStateEntry[];
  signals?: DebugSignalEntry[];
  structs?: StructDescriptor[];
}

// ============================================================================
// Waveform JSON & VCD Types (`nsx sim --wave`, `nsx verify --wave`, `.vcd`)
// ============================================================================

export type WaveformRadix = 'bin' | 'udec' | 'sdec' | 'hex' | 'enum';

export type FourStateKind = 'zero' | 'one' | 'bus' | 'x' | 'z';

export type WaveformSourceFormat = 'nsx-sim-json' | 'nsx-verify-json' | 'vcd';

export interface SimSignalJson {
  name: string;
  display_name?: string;
  local_name?: string;
  scope?: string[];
  kind?: string;
  width: number;
  is_control?: boolean;
  control_kind?: string;
  fsm_enum?: string[];
  values_bin: string[];
  values_hex?: string[];
  state_names?: string[];
  fired_cycles?: number[];
}

export interface SimControlActivityJson {
  cycle: number;
  active_guards: number;
  total_guards: number;
  fired_controls: string[];
}

export interface SimEventJson {
  cycle: number;
  kind: string;
  req_id?: string;
  target?: string;
  text: string;
}

export interface SimWaveformJson {
  schema_version?: string;
  module: string;
  passed?: boolean;
  stop_reason?: string;
  cycles_executed?: number;
  num_samples?: number;
  clock?: { name: string; edge: string };
  reset?: { name: string; polarity: string };
  stdout?: string;
  warnings?: string[];
  errors?: string[];
  signals: SimSignalJson[];
  control_activity?: SimControlActivityJson[];
  events?: SimEventJson[];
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

export interface VerifySignalJson {
  name: string;
  display_name?: string;
  kind?: string;
  width: number;
  values_bin: string[];
  values_hex?: string[];
  state_names?: string[];
  post_edge_bin?: string;
  post_edge_state?: string;
}

export interface VerifyMemWriteJson {
  cycle: number;
  write_index: number;
  memory: string;
  addr_width: number;
  data_width: number;
  addr_bin: string;
  addr_hex?: string;
  data_bin: string;
  data_hex?: string;
  loc?: SourceLocation;
}

export interface VerifyViolationEntryJson {
  property: VerifyViolatedPropertyJson;
  num_cycles: number;
  clock?: { name: string; edge: string };
  reset?: { name: string; polarity: string };
  signals: VerifySignalJson[];
  memory_writes?: VerifyMemWriteJson[];
}

export interface VerifyWaveformJson {
  schema_version?: string;
  module: string;
  overall_status?: string;
  violation_cycle?: number;
  violated_property?: VerifyViolatedPropertyJson;
  num_cycles?: number;
  clock?: { name: string; edge: string };
  reset?: { name: string; polarity: string };
  signals?: VerifySignalJson[];
  memory_writes?: VerifyMemWriteJson[];
  violations?: VerifyViolationEntryJson[];
}

export interface RawWaveformTrack {
  rawName: string;
  displayName: string;
  localName: string;
  scopePath: string[];
  kind: string;
  width: number;
  isControl: boolean;
  controlKind: string;
  enumLabels: string[];
  cycleBinValues: string[];
  cycleStateNames: string[];
  firedCycles: number[];
  loc?: SourceLocation;
}

export interface ParsedWaveform {
  format: WaveformSourceFormat;
  samplingMode?: 'cycle' | 'edge';
  moduleName: string;
  numCycles: number;
  timestamps: number[];
  timescale: string;
  clockName: string;
  clockRisingEdge: boolean;
  resetName: string;
  resetActiveHigh: boolean;
  violationCycle?: number;
  violatedProperty?: VerifyViolatedPropertyJson;
  tracks: RawWaveformTrack[];
  firedControlsByCycle: Record<number, string[]>;
  events: SimEventJson[];
}

export type SignalRowKind =
  | 'clock'
  | 'reset'
  | 'input'
  | 'output'
  | 'inout'
  | 'wire'
  | 'reg'
  | 'fsm'
  | 'proc'
  | 'struct'
  | 'struct_member'
  | 'control'
  | 'mem';

export interface PresentedSignalRow {
  id: string;
  rawName: string;
  logicalName: string;
  shortLabel: string;
  scopePath: string[];
  groupLabel: string;
  kind: SignalRowKind;
  width: number;
  isSigned: boolean;
  defaultRadix: WaveformRadix;
  enumLabels: string[];
  cycleBinValues: string[];
  cycleStateNames: string[];
  activeCycles: number[];
  procName?: string;
  fsmName?: string;
  parentRowId?: string;
  childRowIds: string[];
  depth: number;
  isCollapsible: boolean;
  loc?: SourceLocation;
  aliases: string[];
}

export interface PresentedWaveformModel {
  waveform: ParsedWaveform;
  rows: PresentedSignalRow[];
  hiddenControlRows: PresentedSignalRow[];
  rowsById: Record<string, PresentedSignalRow>;
  topLevelRowIds: string[];
}

// ============================================================================
// 3-Way Cross-Probing Types
// ============================================================================

export type CrossProbeOrigin = 'diagram' | 'waveform' | 'editor' | 'programmatic';

export interface RevealSourceEvent {
  file: string;
  line: number;
  column: number;
  symbolName?: string;
  origin: CrossProbeOrigin;
}

export interface CursorDeltaMeasurement {
  cycleA: number;
  cycleB: number;
  delta: number;
}

export interface DiagramElementTarget {
  nodeId?: string;
  portId?: string;
  edgeId?: string;
}

export interface CrossProbeSnapshot {
  activeDiagramKind: DiagramKind;
  activeSource: SourceLocation | null;
  activeSymbolName: string | null;
  activeDiagramTarget: DiagramElementTarget | null;
  highlightedNodeIds: string[];
  highlightedPortIds: string[];
  highlightedEdgeIds: string[];
  highlightedSignalIds: string[];
  selectedCycle: number;
  secondaryCycle: number | null;
  cursorDelta: CursorDeltaMeasurement | null;
  diagramOverlay: DiagramCycleOverlay | null;
}

export interface CrossProbeCallbacks {
  onRevealSource?: (event: RevealSourceEvent) => void;
  onSelectionChange?: (snapshot: CrossProbeSnapshot) => void;
  onCycleChange?: (cycle: number, overlay: DiagramCycleOverlay | null) => void;
}
