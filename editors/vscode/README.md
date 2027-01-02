# VS Code NSX Extension (`vscode-nsx`)

First-class Visual Studio Code language support, `nsxd` LSP integration, one-click verification & simulation CodeLens, and interactive Diagram & 4-state Waveform viewers for **NSX** (`.nsx`, `.nsl`, and `nsx.toml`).

## Features

1. **Syntax Highlighting & Language Configuration**
   - Full TextMate grammar (`syntaxes/nsx.tmLanguage.json`) synchronized 100% with `specs/reserved-words.csv`, covering NSX/NSL declarations, ports, `func_in`/`func_out`/`func_self`, `proc`/`seq`/`any`/`alt`, `state_name`, attributes `#[...]`, preprocessor directives (`#include`, `#define`, `#ifdef`), built-in simulation tasks (`_display`, `_finish`, `$display`, `$assert`), and hardware sized/unsized bit literals (`8'hFF`, `4'b1010`, `4'bz`, `0x9A`, `'0`, `'1`, `'z`).
   - Rich `nsx.toml` package manifest grammar (`syntaxes/nsx-toml.tmLanguage.json`).
2. **`nsxd` Language Server Integration**
   - Automatic `nsxd --stdio` child-process lifecycle management with graceful missing-binary notification and `NSX: Restart Language Server (nsxd)` command.
   - Real-time diagnostics (syntax/semantic errors + `W5xxx` lint warnings), resolved bit-width hover (`T/V/S` + spec requirement IDs), go-to-definition, find references, symbol rename, document symbols, completion, QuickFix (`CodeAction`), and format-on-save (`nsx fmt`).
3. **One-Click CodeLens & CLI Commands**
   - Actionable CodeLens links above `module`, `declare`, and `simulation` declarations:
     - `▶ Run Sim` (`nsx.runSim`)
     - `▶ Run Test` (`nsx.runTest`)
     - `✓ Verify (SMT)` (`nsx.runVerify`)
     - `◈ Show Diagram` (`nsx.showDiagram`)
   - Command Palette commands for `NSX: Show Waveform Viewer`, `NSX: Reveal Signal at Cursor`, `NSX: Run Early PPA Estimate`, and `NSX: Restart Language Server (nsxd)`.
4. **Interactive Diagram & 4-State Waveform Webviews with 3-Way Cross-Probing**
   - Powered by `@nsx/ui` bundled directly into the `.vsix` with zero runtime `node_modules`.
   - Switch between **BLOCK**, **FSM**, and **FLOW** diagram views with zoom/pan and live simulation cycle value overlays.
   - Inspect 4-state (`0`, `1`, `X`, `Z`) waveforms with FSM state label decoding, struct member expansion, radix switching (`hex`, `bin`, `udec`, `sdec`, `enum`), dual cycle delta cursors, and SMT counterexample violation markers.
   - **3-way cross-probing**: click any diagram element or waveform signal to jump to its exact `{file, line, column}` in the editor and highlight the sibling panel; move the editor cursor (or run `NSX: Reveal Signal at Cursor`) to highlight matching diagram nodes/edges and waveform traces.

## Settings

| Setting | Default | Description |
| --- | --- | --- |
| `nsx.path` | `"nsx"` | Path to the `nsx` CLI executable. |
| `nsx.lsp.path` | `"nsxd"` | Path to the `nsxd` language server executable. |
| `nsx.codeLens.enabled` | `true` | Enable actionable CodeLens links above NSX declarations. |
| `nsx.verify.bound` | `20` | Default BMC cycle bound (`--bound K`) for `NSX: Verify Module (SMT)`. |
| `nsx.sim.maxCycles` | `1000` | Maximum cycle count (`--max-cycles N`) for interactive simulations. |
| `nsx.crossProbe.followCursor` | `true` | Sync editor cursor movement to open Diagram and Waveform panels. |

## Building and Installing from `.vsix`

```bash
npm --prefix packages/ui ci
npm --prefix packages/ui run build

cd editors/vscode
npm ci
npm run typecheck
npm test
npm run package

code --install-extension vscode-nsx-1.0.0.vsix
```

## License

Apache-2.0 (see `LICENSE.md` and `NOTICE.md`).
