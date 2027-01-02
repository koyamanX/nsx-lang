<!-- SPDX-License-Identifier: Apache-2.0 -->
# 8. Toolchain CLI & `nsx.toml` Reference

This chapter documents the `nsx.toml` manifest format, all `nsx` project commands, standalone compiler `nsxc`, Language Server `nsxd`, AI MCP server `nsx mcp`, and diagnostic codes.

## Project Manifest (`nsx.toml`)

`nsx` automatically searches upward from the current directory for `nsx.toml`.

### Manifest Schema

| Key | Type | Description |
| --- | --- | --- |
| `package.name` | string (required) | Package name; sets `target/<name>.sv` output stem and dependency identity |
| `package.version` | string (optional) | Semantic version string (default `"0.1.0"`) |
| `package.edition` | string (optional) | Language edition (`"1.0"` or `"1.1"`; defaults to `"1.0"` when omitted, `nsx new` generates `"1.1"`) |
| `build.sources` | string[] (required) | Synthesizable `.nsx` files in compilation order |
| `build.top` | string (optional) | Default top module name |
| `build.options` | string[] (optional) | Circuit and build configuration options (limited to the 10 flags below) |
| `test.sources` | string[] (optional) | Testbench `.nsx` files (included in `fmt`/`sim`/`test`, excluded from `build`) |
| `dependencies.<pkg>` | inline table (optional) | `{ path = "../dir" }` or `{ git = "URL", tag = "v1.1.0" }` / `{ git = "URL", rev = "SHA" }` (use `pub` / `import` in Modern NSX) |

### Allowed `[build].options` Flags

| Option | Values | Default | Description |
| --- | --- | --- | --- |
| `--clock-edge` | `rising` \| `falling` | `rising` | Active clock edge |
| `--reset-polarity` | `active-high` \| `active-low` | `active-high` | Reset polarity |
| `--reset-mode` | `async` \| `sync` | `async` | Asynchronous or synchronous reset |
| `--clock-name` | valid identifier | `m_clock` | Implicit clock port name |
| `--reset-name` | valid identifier | `p_reset` | Implicit reset port name |
| `--target` | `synth` \| `sim` | `synth` | Synthesis vs. simulation target |
| `--compat` | `strict` \| `nsl` | `strict` | Strict NSX vs. NSL compatibility mode |
| `--edition` | `1.0` \| `1.1` | `1.0` | Language edition override (takes precedence over `package.edition`) |
| `-O0` / `-O1` / `-O2` | optimization level | `-O2` | SystemVerilog emission optimization level (`-O0` emits 1:1 debug SV) |
| `--debug` | flag | off | Preserve debug visibility and debug map metadata |

### Example `nsx.toml`

```toml
[package]
name = "my_acc"
version = "0.1.0"
edition = "1.1"

[build]
sources = ["src/step_acc.nsx"]
top = "StepAcc"
options = ["--reset-polarity", "active-low", "--reset-mode", "sync"]

[test]
sources = ["tests/tb_step_acc.nsx"]

[dependencies]
# common_ip = { path = "../common_ip" }
```

## Project Tool (`nsx`) Subcommands

| Subcommand | Key Options | Purpose & Exit Codes |
| --- | --- | --- |
| `nsx new <NAME>` | — | Scaffold a new project (`edition = "1.1"` `nsx.toml` + `src/main.nsx`) |
| `nsx fmt` | `--check`, `--build-only`, `--lines START:END [FILE]` | Format `build.sources` & `test.sources` (`--build-only`: `build.sources` only; `--check`: `0`=clean, `1`=diff, `2`=error) |
| `nsx check` | `-O0`, `-O1`, `-O2`, `--debug` | Fast syntax, width & unconditional conflict check without codegen |
| `nsx lint` | `--deny-warnings`, `--diagnostics-json FILE` | Static quality checks `W5001`–`W5005` (`--deny-warnings` exits `1` on warnings) |
| `nsx verify` | `--top`, `--bound K`, `--prove`, `--wave FILE`, `--emit-smt2 FILE`, `--json` | Bitwuzla BMC / k-induction safety proof (`0`=safe/proved, `1`=violated/inconclusive, `2`=tool error) |
| `nsx sim` | `--top`, `--max-cycles`, `--reset-cycles`, `--sim-stim`, `--wave`, `--fast`, `--verilator`, `--json` | 4-state cycle simulation (`.vcd`/`.json` waveforms; `--fast` for Verilator) |
| `nsx test` | `--filter`, `--max-cycles`, `-j N`, `--coverage`, `--coverage-json`, `--fast`, `--json` | Run package `simulation` testbenches in parallel with line/guard/FSM coverage |
| `nsx build` | `-O0`, `-O1`, `-O2` (default), `--debug`, `--emit-debug-map FILE`, `--emit-nsl [FILE]` | Emit SystemVerilog to `target/<package.name>.sv` (and pure NSL when `--emit-nsl` is passed) |
| `nsx lec` | `<LHS> <RHS> [--prove] [--wave FILE]`, `--codegen [--backend smt\|lean]` | Circuit equivalence proof (refactors / NSL migration) or codegen translation validation |
| `nsx diagram` | `--kind block\|fsm\|flow`, `--format json\|svg\|mermaid`, `--top`, `-o` / `--output FILE` | Generate block, FSM, or procedural flow diagrams |
| `nsx ppa` | `--top`, `--yosys PATH`, `-O0\|-O1\|-O2\|--debug`, `--keep-dsp`, `--json` | Early Yosys gate/DSP (`--keep-dsp`)/FF/memory area & critical-path depth estimate mapped to NSX signals |
| `nsx mcp` | `--help` | Start JSON-RPC 2.0 MCP server over stdio for AI coding agents |
| `nsx update` | `--check`, `--yes` / `-y`, `--version TAG`, `--install-type TYPE`, `--json` | Auto-detect installation type (`deb`/`rpm`/`archive`/`source`) and upgrade from GitHub Releases with SHA-256 verification (`0`=ok, `1`=refused/verify failed, `2`=error) |

### Common CLI Workflows

```sh
# 1. Standard verification loop
nsx fmt --check && nsx check && nsx lint --deny-warnings && nsx verify --prove && nsx test --coverage

# 2. Synthesis build vs. debug build
nsx build                     # target/<name>.sv (-O2)
nsx build -O0 --debug         # target/<name>.sv + target/<name>.debug.json

# 3. Formal equivalence proof (refactoring / NSL migration / codegen validation)
nsx lec old_ctrl.nsl new_ctrl.nsx --prove --wave diff.vcd
nsx lec --codegen

# 4. Diagrams & early PPA estimation
nsx diagram --kind fsm --format mermaid --top FsmProcDemo
nsx ppa --top StepAcc
```

## Standalone Compiler (`nsxc`), Language Server (`nsxd`) & `nsx mcp`

### `nsxc`

```sh
nsxc --check src/step_acc.nsx                           # Frontend check only
nsxc -E -I include -D DATA_W=16 src/step_acc.nsx        # Preprocess only
nsxc --compat nsl --output out.sv legacy.nsl            # NSL compatibility mode
nsxc --edition 1.1 --emit-nsl out.nsl src/main.nsx      # Lower Modern NSX to pure NSL
nsxc -O0 --debug --output dbg.sv src/step_acc.nsx       # Debug SV + dbg.debug.json
nsxc --diagnostics-json diag.json --check src/main.nsx  # Structured JSON diagnostics
```

### `nsxd` (LSP 3.17)

```sh
nsxd --stdio               # Standard JSON-RPC stdio mode (default)
nsxd --stdio --log-stderr  # Log internal diagnostics to stderr
```

### `nsx mcp` (7 Built-in AI Agent Tools)

Exposes `nsx_spec_lookup`, `nsx_check`, `nsx_lint`, `nsx_verify`, `nsx_test`, `nsx_diagram`, and `nsx_ppa` over stdio JSON-RPC 2.0, accepting `manifest_dir`, `path`, inline `source`, or virtual `files`.

## Diagnostic Codes & Fixes

For the complete catalog of all 65 diagnostic and error codes (`E1000`–`E5003`, `W1010`/`I1010`/`H1010`, `W5001`–`W5005`, `V6000`–`V6203`), CLI exit codes, Diagnostic 1.0 JSON format, and runnable Before/After examples, see **[Chapter 9: Diagnostic & Error Codes](./08-diagnostics-and-error-codes.md)**.

| Range | Stage | Meaning & Remediation |
| --- | --- | --- |
| `E1xxx` | Lex / Preprocess | Invalid literal or missing `#include` (check path / `-I`) |
| `E2xxx` | Parse | Syntax error, reserved word (`E2002`), declaration after statement |
| `E3xxx` | `generate` | Loop bound exceeded (`E3001`) or runtime signal in guard (`E3002`) |
| `E4xxx` | Sema / Width / Conflicts | Cast `reg` init (`E4010`), dup/undef (`E4020`/`E4021`), unconditional double write (`E4031` `wire` / `E4032` `reg` / `E4033` `mem`) |
| `W5001` | Lint (Unused) | Remove unused `wire` / `reg` / `mem` / `proc_name` / `state_name` |
| `W5002` | Lint (Undriven) | Drive all `wire`/`output`; replace constant `reg` with `wire`/`param_int` |
| `W5003` | Lint (Width/Sign) | Slice explicit `wire idx[IDX_W]` or cast via `W'(...)` / `W#(...)` |
| `W5004` | Lint (FSM) | Eliminate unreachable/deadlock states; write `goto` with `if / else` |
| `W5005` | Lint (Comb Loop) | Break combinational cycle with a `reg` (`:=`) |
| `V6001` | Verify (`reg` conflict) | Arbitrate writes in a single `alt` or exclusive `if / else if` |
| `V6002` | Verify (FSM conflict) | Make simultaneous `goto` conditions mutually exclusive |
| `V6003` | Verify (`mem` hazard) | Arbitrate simultaneous same-address writes via `alt` / `if-else` |
| `V6004` | Verify (`mem` OOB) | Slice address to `ADDR_W` or guard with `addr < DEPTH` |
| `V6005` | Verify (Multi-driver) | Merge conflicting `wire` / `output` drivers into `alt` / `if-else` |
