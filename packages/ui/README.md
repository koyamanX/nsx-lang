# `@nsx/ui`

Shared visualization and 3-way cross-probing frontend library for NSX (`editors/vscode` Webviews and `website/` Web Studio).

## Features

- **Interactive 3-View Diagram Renderer (`@nsx/ui/diagram`)**:
  - Consumes `nsx diagram --format json` (`schema_version: "1.0"`) for `block`, `fsm`, and `flow` views, with zero-dependency TypeScript Sugiyama layered auto-layout fallback for unpositioned ELK graphs.
  - Visually distinguishes data buses/ports (solid wires, circular pins) from `func_in` / `func_out` control channels (dashed wires, diamond pins), FSM initial/state transitions & self-loops, and `proc_name` / `seq` progression vs `wait` / `loop_back` flow edges.
  - Zoom, pan, fit-to-view, zoom-to-node, and live waveform cycle overlays (port/wire 4-state values, active FSM state glow, active `proc_name` / `seq` stage highlight).
- **NSX Native 4-State Waveform Viewer (`@nsx/ui/waveform`)**:
  - Parses `nsx sim --wave *.json`, `nsx verify --wave *.json` counterexamples, and IEEE 1364 `.vcd` dumps.
  - NSX-native logical signal presentation: shadow wire demangling, collapsible `struct` member expansion, FSM state label decoding (`IDLE` -> `WORK` -> `DONE`), and active `proc_name` timelines.
  - Per-signal radix switching (`bin`, `udec`, `sdec`, `hex`, `enum`), distinct 4-state `X` (red hatch) and `Z` (amber mid-rail) rendering, and dual-cursor `Δ`-cycle measurement.
- **3-Way Cross-Probing Workspace (`@nsx/ui/crossprobe`, `@nsx/ui`)**:
  - Synchronizes Code Editor <-> Diagram <-> Waveform selections and live cycle overlays via both headless reactive APIs (`CrossProbeStore`) and a mountable DOM workspace (`mountNsxWorkspace`).

## License

Apache-2.0 — see [LICENSE.md](https://github.com/nsx-lang/nsx-lang/blob/develop/LICENSE.md) and [NOTICE.md](https://github.com/nsx-lang/nsx-lang/blob/develop/NOTICE.md) (also bundled as `LICENSE.md` and `NOTICE.md` in the published `@nsx/ui` package).
