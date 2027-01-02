---
# SPDX-License-Identifier: Apache-2.0
layout: home

hero:
  name: "NSX 1.1"
  text: "Write Hardware Safely with AI Agents"
  tagline: "Eliminate the latches, write conflicts, and hallucinations AI causes in Verilog. With a spec-embedded MCP server and zero-testbench formal proofs, AI agents self-repair RTL and emit clean, readable SystemVerilog."
  actions:
    - theme: brand
      text: "▶ Try in Browser (Web Studio)"
      link: "#quickstart"
    - theme: alt
      text: "Connect AI Agent (MCP)"
      link: "#ai-mcp"
    - theme: alt
      text: "Tutorial →"
      link: /en/tutorial/00-hello-world

features:
  - title: "Spec-Embedded MCP Without Hallucination"
    details: "Embeds all 972 language spec rules and compliance tests right in the binary (nsx mcp). Spec-linked JSON diagnostics and Fix-its let Claude Code, Codex, and other AI agents design and self-repair reliably."
  - title: "Zero-Testbench Formal Proofs for AI RTL"
    details: "Automatically extracts 5 safety invariants and proves freedom from write conflicts and memory OOB across unbounded cycles with Bitwuzla SMT—returning minimal counterexamples to AI and engineers immediately."
  - title: "Concise Syntax Built for AI & Humans"
    details: "Behavior-centric, single-phase synchronous modeling automates clock/reset boilerplate. Clear separation of wires (=), registers (:=), priority (alt), and parallel (any) structurally prevents unintended latches."
  - title: "Drop-In 1:1 SystemVerilog for Existing Flows"
    details: "Emit readable SystemVerilog (-O0 --debug) preserving hierarchy, signal names, and FSM states 1-to-1, or optimized synthesis SV (-O2). Integrates directly with Vivado, Verilator, and existing Verilog/SV IP."
  - title: "Visually Inspect AI-Generated Hardware"
    details: "Includes a built-in 4-state (0/1/X/Z) cycle simulator plus block, FSM, and procedure flow diagrams with 3-way cross-probing across source code, diagrams, and waveforms."
  - title: "Fast Single-Binary Loop for Rapid Iteration"
    details: "Unifies formatting, checks, lint, formal proofs, coverage testing, and pre-synthesis area/depth (PPA) estimation into one fast CLI—so AI iteration never stalls waiting for heavy EDA tools."
---

<script setup lang="ts">
import { withBase } from 'vitepress';
declare const __NSX_SHOW_V1_1_DOCS__: boolean | undefined;
const showV1_1 =
  typeof __NSX_SHOW_V1_1_DOCS__ === 'boolean' ? __NSX_SHOW_V1_1_DOCS__ : false;
</script>

## Why Do AI Agents Struggle with Traditional Verilog / SystemVerilog?

While AI coding agents transformed software engineering, traditional HDLs remain brittle for AI: generated RTL easily introduces latches, race conditions, and optimistic testbenches that hide bugs. NSX is engineered from the ground up as a **safe hardware foundation for AI agents and engineers**.

| Challenge | Traditional Verilog / SystemVerilog + AI | NSX 1.1 + AI Agents |
| --- | --- | --- |
| **Boilerplate Traps** | Clock, reset, and latch pitfalls make AI-generated RTL fragile | **Behavior-centric × single-phase sync** keeps RTL concise and prevents unintended latches structurally |
| **Verification Gap** | AI-written testbenches often miss edge cases and write conflicts | **Zero-testbench formal verification (SMT)** proves safety across unbounded cycles automatically |
| **Hallucinations** | AI invents invalid syntax or misreads ambiguous specs | **Spec-embedded `nsx mcp` (all 972 rules)** lets AI look up specs and self-repair with structured JSON |
| **Production Fit** | New HDLs struggle to plug into existing EDA toolchains | **1:1 debug SystemVerilog** plugs directly into Vivado, Verilator, and existing Verilog/SV IP |

::: tip Production-Scale Proof: Linux-Capable RISC-V SoC in ~1,300 Lines (chibiV)
NSX scales far beyond toy counters. **[chibiV](https://github.com/nsx-lang/chibiV)**—a Linux-capable RV32IMA + Sv32 MMU RISC-V SoC—is written in ~1,300 lines of NSX and formally safety-proved with `nsx verify`. <span v-if="showV1_1">Follow the step-by-step <a :href="withBase('/en/tutorial/riscv/')">RISC-V CPU Tutorial</a> to see how it works.</span>
:::

## Experience NSX 1.1 in One Click {#quickstart}

This example is an **8-bit Saturating Counter**—a common building block in audio/image clamping and performance counters that stops and holds at **`255` (`0xFF`)** instead of wrapping back to `0` on overflow.

Click **"▶ Open in Web Studio"** to explore its block diagram, SMT formal proof, waveforms, and generated SystemVerilog right in your browser with zero installation.

<!-- nsx-doc-test: group=home-quickstart path=src/main.nsx top=SaturatingCounter verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare SaturatingCounter {
    input step[8];
    output count[8];
    output saturated;
    func_in add_step(step);
    func_in clear();
}

module SaturatingCounter {
    reg acc[8] = 8'd0;
    wire wide_sum[9];
    wire will_overflow;

    wide_sum = 9'(acc) + 9'(step);
    will_overflow = wide_sum[8];

    alt {
        clear : acc := 8'd0;
        add_step : acc := if (will_overflow) 8'hFF else wide_sum[7:0];
    }

    count = acc;
    saturated = (acc == 8'hFF);
}
```

::: details Bundled Simulation Testbench (tests/TbSaturatingCounter.nsx — ready to simulate in Web Studio)
<!-- nsx-doc-test: group=home-quickstart path=tests/TbSaturatingCounter.nsx -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare TbSaturatingCounter simulation {}

module TbSaturatingCounter {
    SaturatingCounter dut;

    _init {
        seq {
            // Add 100 three times -> 100, 200, 255 (clamps at 255 without wrapping) -> clear to 0
            dut.add_step(8'd100);
            dut.add_step(8'd100);
            dut.add_step(8'd100);
            _delay(1);
            _display("saturated=%d count=%d", dut.saturated, dut.count);
            dut.clear();
            _delay(1);
            _display("after clear: count=%d", dut.count);
            _finish;
        }
    }
}
```
:::

<StudioLink target="home-quickstart" title="NSX 1.1 Quickstart: 8-bit Saturating Counter" top="SaturatingCounter" autorun="diagram" />

::: details New to HDLs (Hardware Description Languages)? Quick Guide for Software Engineers
Circuits don't execute top-to-bottom—**every element runs in parallel on a single reference clock** (**single-phase synchronous**). Because NSX writes hardware in terms of "**which operations to trigger**" (**behavior-centric**), these 4 points let you read the code immediately:

- **`declare` / `module`**: Public header (pins `input` / `output` and callable triggers `func_in`) vs. internal implementation.
- **`wire` and `=`**: Stateless wires computed immediately in the same cycle (`9'(...)` zero-extends to 9 bits to catch carry-out).
- **`reg` and `:=`**: State-holding registers. `:=` schedules an update on the next rising clock edge.
- **`alt { ... }`**: Priority branching (`if / else if`). Even if `clear` and `add_step` fire together, `clear` wins—preventing double-write conflicts.
:::

## Installation {#installation}

Download the prebuilt release package for your OS from [GitHub Releases](https://github.com/nsx-lang/nsx-lang/releases). Every package bundles `nsx`, `nsxc`, `nsxd` (LSP server), `firtool`, and editor plugins for Vim / Neovim / Emacs (`share/nsx/editors/`).

::: code-group

```sh [Linux]
# Ubuntu / Debian (.deb package)
curl -fLO https://github.com/nsx-lang/nsx-lang/releases/download/v1.1.0/nsx-lang_1.1.0_amd64.deb
sudo apt install ./nsx-lang_1.1.0_amd64.deb

# Fedora / RHEL / Rocky Linux (.rpm package)
curl -fLO https://github.com/nsx-lang/nsx-lang/releases/download/v1.1.0/nsx-1.1.0-linux-x86_64.rpm
sudo dnf install ./nsx-1.1.0-linux-x86_64.rpm

# Generic Linux (.tar.gz archive)
curl -fLO https://github.com/nsx-lang/nsx-lang/releases/download/v1.1.0/nsx-1.1.0-linux-x86_64.tar.gz
mkdir -p ~/.local
tar -xzf nsx-1.1.0-linux-x86_64.tar.gz -C ~/.local --strip-components=1
export PATH="$HOME/.local/bin:$PATH"

nsx --version
```

```sh [macOS]
# macOS (Apple Silicon / arm64)
curl -fLO https://github.com/nsx-lang/nsx-lang/releases/download/v1.1.0/nsx-1.1.0-macos-arm64.tar.gz
mkdir -p ~/.local
tar -xzf nsx-1.1.0-macos-arm64.tar.gz -C ~/.local --strip-components=1
export PATH="$HOME/.local/bin:$PATH"

nsx --version
```

```powershell [Windows]
# Windows (x86_64 / PowerShell)
Invoke-WebRequest `
  -Uri "https://github.com/nsx-lang/nsx-lang/releases/download/v1.1.0/nsx-1.1.0-windows-x86_64.zip" `
  -OutFile "nsx-1.1.0-windows-x86_64.zip"

Expand-Archive -Path "nsx-1.1.0-windows-x86_64.zip" -DestinationPath "$HOME\nsx-temp" -Force
New-Item -ItemType Directory -Force -Path "$HOME\nsx" | Out-Null
Copy-Item -Path "$HOME\nsx-temp\nsx-1.1.0-windows-x86_64\*" -Destination "$HOME\nsx" -Recurse -Force
Remove-Item "$HOME\nsx-temp" -Recurse -Force

$env:Path = "$HOME\nsx\bin;$env:Path"
nsx --version
```

:::

:::: details Building Locally from Source
Unpack the CIRCT SDK (`firtool-1.164.0`) and build with CMake + Ninja (Bitwuzla SMT is fetched automatically on first configure; see [BUILD.md](https://github.com/nsx-lang/nsx-lang/blob/develop/BUILD.md) for details):

::: code-group

```sh [Linux]
# Ubuntu 22.04 / 24.04 & Debian (x86_64)
sudo apt-get update && sudo apt-get install -y --no-install-recommends \
  git ca-certificates curl tar xz-utils build-essential clang lld cmake ninja-build \
  python3 verilator z3 libz3-dev zlib1g-dev libxml2-dev

git clone https://github.com/nsx-lang/nsx-lang.git && cd nsx-lang
curl -fsSL -o /tmp/circt.tar.gz \
  https://github.com/llvm/circt/releases/download/firtool-1.164.0/circt-full-shared-linux-x64.tar.gz && \
mkdir -p .tools/circt && tar -xzf /tmp/circt.tar.gz -C .tools/circt && rm -f /tmp/circt.tar.gz

source scripts/env.sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
cmake --install build --prefix ~/.local
```

```sh [macOS]
# macOS (Apple Silicon / arm64, Xcode Command Line Tools + Homebrew)
brew install git curl cmake ninja python verilator z3

git clone https://github.com/nsx-lang/nsx-lang.git && cd nsx-lang
curl -fsSL -o /tmp/circt-static.tar.gz \
  https://github.com/llvm/circt/releases/download/firtool-1.164.0/circt-full-static-macos-arm64.tar.gz && \
mkdir -p .tools/circt && tar -xzf /tmp/circt-static.tar.gz -C .tools/circt && rm -f /tmp/circt-static.tar.gz

source scripts/env.sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
cmake --install build --prefix ~/.local
```

```powershell [Windows]
# Windows (x86_64 / Visual Studio 2022 C++ Build Tools + CMake + Ninja + 7-Zip)
git clone https://github.com/nsx-lang/nsx-lang.git; Set-Location nsx-lang
Invoke-WebRequest -Uri "https://github.com/llvm/circt/releases/download/firtool-1.164.0/circt-full-static-windows-x64.zip" -OutFile "$env:TEMP\circt.zip"
New-Item -ItemType Directory -Path ".tools/circt" -Force | Out-Null
& "C:\Program Files\7-Zip\7z.exe" x "$env:TEMP\circt.zip" "-o.tools/circt" -y

$vsPath = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
& "$vsPath\Common7\Tools\Launch-VsDevShell.ps1" -Arch amd64 -HostArch amd64 -SkipAutomaticLocation

$env:PATH = "$PWD\.tools\circt\firtool-1.164.0\bin;$env:PATH"
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=cl -DCMAKE_CXX_COMPILER=cl -DCMAKE_PREFIX_PATH="$PWD/.tools/circt/firtool-1.164.0"
cmake --build build --target nsx nsxc nsxd nsx-opt
cmake --install build --prefix "$HOME\nsx"
```

:::
::::

## Editor Support

The bundled Language Server **`nsxd`** provides real-time syntax/semantic diagnostics, lint warnings, resolved bit-width hover tooltips, go-to-definition, find references, symbol rename, and format-on-save (`nsx fmt`). The **VS Code extension (`vscode-nsx`)** further integrates 1-click verification/simulation CodeLens, interactive block/FSM/flow diagrams, a 4-state waveform viewer, and 3-way cross-probing.

::: code-group

```sh [VS Code]
# Download .vsix from GitHub Releases and install into VS Code
curl -fLO https://github.com/nsx-lang/nsx-lang/releases/download/v1.1.0/vscode-nsx-1.1.0.vsix
code --install-extension ./vscode-nsx-1.1.0.vsix
```

```lua [Neovim (lazy.nvim)]
-- lua/plugins/nsx.lua (lazy.nvim + Neovim 0.11+ vim.lsp.config)
return {
  dir = "/usr/share/nsx/editors/vim",
  -- (If extracted from .tar.gz to ~/.local: dir = vim.fn.expand("~/.local/share/nsx/editors/vim"),)
  name = "nsx.vim",
  ft = { "nsx" },
  config = function()
    vim.lsp.config("nsxd", {
      cmd = { "nsxd", "--stdio" },
      filetypes = { "nsx" },
      root_markers = { "nsx.toml", ".git" },
    })
    vim.lsp.enable("nsxd")
  end,
}
```

```sh [Vim]
# Symlink the bundled Vim plugin into ~/.vim/pack
mkdir -p ~/.vim/pack/nsx/start
ln -s /usr/share/nsx/editors/vim ~/.vim/pack/nsx/start/vim-nsx
# (If extracted from .tar.gz to ~/.local: ln -s ~/.local/share/nsx/editors/vim ~/.vim/pack/nsx/start/vim-nsx)
```

```elisp [Emacs]
;; Load bundled nsx-mode.el and hook into eglot (nsxd --stdio)
(use-package nsx-mode
  :load-path "/usr/share/nsx/editors/emacs"
  ;; (If extracted from .tar.gz to ~/.local: :load-path "~/.local/share/nsx/editors/emacs")
  :mode ("\\.nsx\\'" "\\.nsl\\'")
  :hook (nsx-mode . eglot-ensure))
```

:::

## AI Agent Integration (Skills / MCP) {#ai-mcp}

Connect the built-in MCP server (`nsx mcp`) and the packaged RTL design skill (`nsx-design`) to your AI coding agent with a single command:

::: code-group

```sh [Claude Code]
# Register nsx mcp server and install the nsx-design skill (one-liner)
claude mcp add --scope user nsx -- nsx mcp && mkdir -p ~/.claude/skills && ln -sfn /usr/share/nsx/skills/nsx-design ~/.claude/skills/nsx-design
# (.tar.gz in ~/.local: ~/.local/share/nsx/skills/nsx-design)
# (Windows PowerShell: claude mcp add --scope user nsx -- nsx mcp; New-Item -ItemType Directory -Force "$HOME\.claude\skills" | Out-Null; Copy-Item -Recurse -Force "$HOME\nsx\share\nsx\skills\nsx-design" "$HOME\.claude\skills\nsx-design")
```

```sh [Codex]
# Register nsx mcp server and install the nsx-design skill (one-liner)
codex mcp add nsx -- nsx mcp && mkdir -p ~/.agents/skills && ln -sfn /usr/share/nsx/skills/nsx-design ~/.agents/skills/nsx-design
# (.tar.gz in ~/.local: ~/.local/share/nsx/skills/nsx-design)
# (Windows PowerShell: codex mcp add nsx -- nsx mcp; New-Item -ItemType Directory -Force "$HOME\.agents\skills" | Out-Null; Copy-Item -Recurse -Force "$HOME\nsx\share\nsx\skills\nsx-design" "$HOME\.agents\skills\nsx-design")
```

```sh [Antigravity (agy)]
# Enable both nsx mcp and the nsx-design skill together via the bundled plugin (one-liner)
mkdir -p ~/.gemini/config/plugins && ln -sfn /usr/share/nsx/plugins/nsx ~/.gemini/config/plugins/nsx
# (.tar.gz in ~/.local: ~/.local/share/nsx/plugins/nsx)
# (Windows PowerShell: New-Item -ItemType Directory -Force "$HOME\.gemini\config\plugins" | Out-Null; Copy-Item -Recurse -Force "$HOME\nsx\share\nsx\plugins\nsx" "$HOME\.gemini\config\plugins\nsx")
```

:::

::: details 7 Built-In Tools Exposed by `nsx mcp`
`nsx mcp` runs a zero-dependency JSON-RPC 2.0 (stdio) MCP server exposing 7 hardware design tools:

- **`nsx_spec_lookup`**: Zero-hallucination search across all 972 NSX language, EBNF, and CLI specification rules
- **`nsx_check`**: Syntax, semantic, bit-width, and unconditional conflict checking with `spec_id` & Fix-it hints
- **`nsx_lint`**: Static quality analysis (`W5001`–`W5005`) with structured Fix-its
- **`nsx_verify`**: Built-in Bitwuzla BMC & k-induction safety proofs with counterexample reports
- **`nsx_test`**: In-process 4-state simulation testbench runner with coverage metrics
- **`nsx_diagram`**: Block (`block`), state machine (`fsm`), and procedural flow (`flow`) diagram generator
- **`nsx_ppa`**: Pre-synthesis gate area, FF/memory bit count, and critical-path depth estimation via Yosys
:::

## CLI Quickstart

Once installed, scaffold a project, run static quality checks, prove unbounded safety via Bitwuzla SMT, run tests with coverage, and emit SystemVerilog through a unified CLI:

```sh
# 1. Create a new project (generates nsx.toml and src/main.nsx)
nsx new my_counter
cd my_counter

# 2. Format check, syntax/semantic check, and static quality lint (W5001-W5005)
nsx fmt --check
nsx check
nsx lint --deny-warnings

# 3. Unbounded k-induction SMT proof of all 5 safety rules (no testbench required)
nsx verify --prove

# 4. Run simulation testbenches in parallel with coverage measurement
nsx test --coverage

# 5. Generate SystemVerilog (target/my_counter.sv)
nsx build
```

::: details How to Use `nsx` (Subcommand List)
Run `nsx <subcommand> [options]` inside an `nsx.toml` project or directly on standalone `.nsx` / `.nsl` files:

| Subcommand | Purpose & Key Options |
| --- | --- |
| `nsx new <NAME>` | Create a new project (`nsx.toml` and `src/main.nsx`) |
| `nsx fmt` | Format code to standard style (`--check` for diff check) |
| `nsx check` | Fast syntax, semantic, width, and conflict checks without codegen |
| `nsx lint` | Static quality checks `W5001`–`W5005` (`--deny-warnings` for CI) |
| `nsx verify` | SMT formal verification (`--prove` k-induction, `--wave` counterexample) |
| `nsx sim` | 4-state (`0/1/X/Z`) simulation (`--wave` output, `--fast` Verilator mode) |
| `nsx test` | Run `simulation` testbenches in parallel (`--coverage` metrics) |
| `nsx build` | Emit SystemVerilog to `target/<name>.sv` (`-O2` synth / `-O0 --debug` 1:1 debug) |
| `nsx diagram` | Export diagrams (`--kind block\|fsm\|flow`, `--format svg\|mermaid\|json`) |
| `nsx lec` | Prove equivalence (`<old> <new>`) or validate generated SV (`--codegen`) |
| `nsx ppa` | Estimate pre-synthesis gate area, FF/memory bits, and logic depth via Yosys |
| `nsx mcp` | Start the MCP (JSON-RPC 2.0 / stdio) server for AI agents |
| `nsx update` | Auto-detect install type (`deb`/`rpm`/`archive`/`source`) and upgrade from GitHub Releases with SHA-256 verification (`--check`, `--version TAG`, `--json`) |
:::

::: details Project Layout Generated by `nsx new`
`nsx new my_counter` creates a minimal project ready to verify and build:

```text
my_counter/
├── nsx.toml       # Package metadata, source list, and dependencies
├── src/main.nsx   # Initial synthesizable RTL module
├── (tests/)       # Optional simulation testbenches for nsx test
└── (target/)      # SystemVerilog outputs generated by nsx build
```

```toml
# nsx.toml
[package]
name = "my_counter"
edition = "1.1"

[build]
sources = ["src/main.nsx"]
```

```text
// src/main.nsx
declare main {
    input a[8];
    output y[8];
}
module main {
    y = a;
}
```
:::

::: details Syntax & Semantic Check (`nsx check`) and Diagnostic Codes
Runs fast frontend checks without codegen (like `cargo check`). Diagnostic prefixes show category (**`E`** = Error / **`W`** = Lint Warning / **`V`** = Formal Violation) and thousands digits show stage:

- **`E1xxx` (Lex / Preprocess)**: Invalid literals, missing `#include` files, macro errors
- **`E2xxx` (Syntax)**: EBNF grammar errors (delimiters, declaration order)
- **`E3xxx` (`generate` Elaboration)**: Loop bound exceeded (`E3001`) or runtime signal in loop condition (`E3002`)
- **`E4xxx` (Semantics / Width / Double Writes)**: Duplicate names (`E4020`), undeclared symbols (`E4021`), width mismatches, and unconditional double writes (**`E4031`**: `wire`/`output`, **`E4032`**: `reg`, **`E4033`**: same memory address)
:::

::: details What is Static Quality Checking (`nsx lint`)?
Checks 5 common synthesis and silicon pitfalls before simulation (`--deny-warnings` enforces in CI):

- **`W5001` (Unused symbol)**: Unreferenced `wire`, `reg`, `mem`, `proc_name`, `state_name`, etc.
- **`W5002` (Undriven / unwritten)**: Undriven `wire` / `output`, or `reg` never updated (`:=`)
- **`W5003` (Implicit truncation / sign mix)**: Silent narrowing or mixed signed/unsigned arithmetic
- **`W5004` (Unreachable / deadlock FSM state)**: States unreachable from initial state or with no outgoing transition
- **`W5005` (Combinational loop)**: Signal cycling back into itself without a register
:::

::: details What is SMT Safety Proof (`nsx verify --prove`)?
Uses built-in Bitwuzla to check **every possible input combination**. Default `nsx verify` runs bounded checking (BMC); `--prove` uses **k-induction** to prove all 5 safety rules across **infinite cycles** with zero testbenches (emitting minimal counterexample waveforms on failure):

- **`V6001` (Parallel register write)**: Multiple write guards for the same `reg` active in one cycle
- **`V6002` (Dual FSM transition)**: Multiple `goto` edges to distinct states active in one cycle
- **`V6003` (Memory write collision)**: Simultaneous writes to the same memory address
- **`V6004` (Memory out-of-bounds)**: Accessing `addr >= depth`
- **`V6005` (Combinational multi-driver)**: Conflicting values driven onto the same `wire` / `output`
:::

::: details What Does Parallel Testing & Coverage (`nsx test --coverage`) Do?
Runs all `declare ... simulation` testbenches in parallel on the built-in 4-state (`0/1/X/Z`) simulator (`_finish` = PASS, `_stop` or timeout = FAIL), aggregating 4 metrics under `--coverage` (`--coverage-json` for JSON output):

- **Line Coverage**: Behavioral lines executed at least once (lists uncovered lines)
- **Guard Coverage**: Hit counts for `if`, `alt`, `any`, `func`, and `proc` conditions
- **FSM State Coverage**: Visited vs. unvisited `state_name` states
- **FSM Transition Coverage**: Hit counts for each `from -> to` transition edge
:::

## Documentation Structure

<DocStructureTable />

## Community & Contact

- **Discussions, Questions & Proposals**: Join **[GitHub Discussions](https://github.com/nsx-lang/nsx-lang/discussions)** for usage questions, circuit design advice, feature requests, and feedback.
- **Email & Private Inquiries**: [Contact Page](./contact/index.md) (`contact@nsx-lang.org`)
