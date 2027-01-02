<!-- SPDX-License-Identifier: Apache-2.0 -->
# 1. Overview, Lexicon, Preprocessor, Modules & Ports

This reference documents **every language element of NSX (core & Modern NSX)** (declarations, storage, types, operators, transfers, branching, control ports, state machines, procedures, sequential blocks, elaboration, generics, packages, and testbenches) together with practical usage of the **NSX toolchain** (`nsx`, `nsxc`, `nsxd`, `nsx mcp`, and `nsx.toml`), backed by runnable examples.

## Execution Model & Quick-Lookup Table

NSX follows a **behavior-centric × single-phase synchronous model**: every standard module executes concurrently on one reference clock (`m_clock`) and reset (`p_reset`), cleanly separating external interfaces (`declare`) from internal behavior (`module`).

| Category | Key NSX Elements | Purpose | Chapter |
| --- | --- | --- | --- |
| Modules & Ports | `declare`, `module`, `interface`, `simulation`, `input`, `output`, `inout`, `func_in`, `func_out` | Interface/implementation separation & external pins | This page |
| Declarations & Hierarchy | `wire`, `reg`, `mem`, `struct`, `func_self`, `param_int`, `param_str`, child instances | Storage, packed structs, parameters & hierarchy | [Ch 2](./01-declarations-and-hierarchy.md) |
| Values & Operators | 4-state literals, `[]`, `[h:l]`, `{}`, `N{}`, `W'()`, `W#()`, `if-else` expr, `++`/`--`, `_pow` | Bit widths, operator precedence & constant math | [Ch 3](./02-values-and-expressions.md) |
| Transfers & Selection | `=`, `.{a,b} =`, `:=`, `{}`, `if`, `alt`, `any` | Combinational/sync updates, arbitration & safety | [Ch 4](./03-transfers-and-selection.md) |
| Control, FSM & `proc` | `func`, `return`, `state_name`, `first_state`, `state`, `goto`, `proc_name`, `proc`, `finish` | Handshakes, FSMs & pipeline procedures | [Ch 5](./04-control-fsm-and-proc.md) |
| Sequential & Elaboration | `seq`, `label_name`, `for`, `while`, `integer`, `variable`, `generate` | Multi-cycle steps, loops & static unrolling | [Ch 6](./05-seq-loops-and-elaboration.md) |
| Testbenches | `simulation`, `_init`, `_delay`, `_display`, `_write`, `_monitor`, `_finish`, `_stop`, `_readmem*`, `_time`, `_random` | 4-state self-checking simulation | [Ch 7](./06-simulation-and-verification.md) |
| Toolchain & CLI | `nsx.toml`, `nsx` subcommands, `nsxc`, `nsxd`, `nsx mcp` | Project workflow, formal proofs & synthesis build | [Ch 8](./07-toolchain-and-cli.md) |
| Diagnostic & Error Codes | `E1000`–`E5003`, `W1010`/`I1010`/`H1010`, `W5001`–`W5005`, `V6000`–`V6203`, exit codes | Complete 65-code catalog, JSON format & fixes | [Ch 9](./08-diagnostics-and-error-codes.md) |
| Modern NSX Extensions | `bit<W>`, `enum`, `match`, `const func`, `const if`/`const for`, generics, `pub`/`import` | `edition = "1.1"` modern extensions, 1.0 vs. 1.1 & `--emit-nsl` | <a v-if="showV1_1" :href="withBase('/en/reference/09-modern-nsx.html')">Ch 10</a><span v-else>v1.1+</span> |

<script setup lang="ts">
import { withBase } from 'vitepress';
const showV1_1 = __NSX_SHOW_V1_1_DOCS__;
</script>

## Lexical Rules, Comments & Semicolons

- **Identifiers**: In `strict` mode, user-defined identifiers are case-sensitive names that **must start with an ASCII letter (`[A-Za-z]`)**, followed by letters, digits, or single `_` (`NSX-A.2-002`). Leading `_` is reserved for built-ins (`E1004`), consecutive `__` is forbidden (`E1003`), and reserved words cannot be used (`E2002`; Modern NSX also reserves `match`, `pub`, and `in`).
- **Modern NSX Lexicon, Attributes & Packages**: Under `edition = "1.1"`, `::`, `..`, `..=`, `#[`, and standalone `_` (`match` patterns only) are recognized, leading `#[...]` lines pass through the preprocessor as attributes (`NSX-8.1-003`–`006`), and cross-package symbols use `pub` and `import pkg::{Sym, ...};` (`NSX-8.10`).
- **Comments**: Line comments `// ...` and non-nested block comments `/* ... */`.
- **Semicolons**: Declarations and simple statements end with `;`. `declare { ... }`, `module { ... }`, and `{ ... }` blocks do not take trailing semicolons; only `struct Name { ... };` requires a trailing `;`.

## Preprocessor Directives

NSX includes a C-compatible preprocessor (inspect expansion via `nsxc -E`):

```text
#include "include/common.nsxh"   // Relative-first header include (-I adds search dirs)
#include <pkg/iface.nsxh>        // Search-path include
#define DATA_W 8                 // Object-like macro (CLI: -D NAME=VALUE)
#define ADD1(v) ((v) + 1)        // Function-like macro
#undef DATA_W                    // Undefine macro (CLI: -U NAME)
#ifdef DATA_W                    // Conditional compilation (#ifndef / #else / #endif)
...
#endif
```

## Module Declarations (`declare`) and Implementations (`module`)

```text
declare ModuleName [interface | simulation] {
    param_int / param_str declarations ...
    input / output / inout declarations ...
    func_in / func_out declarations ...
}

module ModuleName {
    // 1. Place all internal declarations (wire / reg / mem / proc_name / state_name ...) at the top
    // 2. Place behavioral statements (= / := / func / proc / state / alt / any / if ...) below
}
```

- **Declarations First (`EBNF-002`)**: Inside `module` and any `{ ... }` block, all internal declarations must appear before behavioral statements.
- **Module Modifiers**:
  - **None (standard RTL)**: Synthesizable module with implicit `m_clock` and `p_reset` (customizable via `[build].options` in `nsx.toml`; see [Chapter 8](./07-toolchain-and-cli.md)).
  - **`interface`**: External IP or pad boundary without a `module` body or implicit clock/reset.
  - **`simulation`**: Testbench module executed by `nsx sim` / `nsx test` ([Chapter 7](./06-simulation-and-verification.md)).

## I/O Ports & External Control Ports

- **Data Ports**: `input a;` (1-bit), `input bus[W];` (`W`-bit), `output y[W];`, `inout dq[4];`. Modern NSX also supports prefix types (`input bit<W> bus;`, `output Packet pkt;`, `input Mode m;`) and port arrays (`input bit<8> lanes[4];`).
- **External Control Ports**:
  - `func_in name(arg1, arg2): ret;` — Single-cycle method-like input control port binding argument inputs and an optional return output.
  - `func_out name(arg1): ret;` — Output control port firing events or responses to the parent module.
  - Modern NSX also supports control port arrays `func_in req[N](arg) : ret;` and `func_out ack[N]();` (`NSX-8.7-002`).

## Example: Accumulator & External Boundary (`StepAcc`)

<!-- nsx-doc-test: id=ref00 top=StepAcc verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
#define DATA_W 8

declare ExtPad interface {
    param_str IO_STD = "CMOS";
    input pad_clk;
    inout pad_dq[4];
}

declare StepAcc {
    input x[DATA_W];
    output count[DATA_W];
    func_in clear();
    func_in add(x): count;
    func_out wrapped();
}

module StepAcc {
    reg acc[DATA_W] = 8'd0;

    alt {
        clear:
        acc := 8'd0;
        add: {
            wire wide_sum[DATA_W + 1];
            wide_sum = 9'(acc) + 9'(x);
            acc := wide_sum[DATA_W - 1 : 0];
            if (wide_sum[DATA_W]) {
                wrapped();
            }
        }
    }

    func add {
        return acc;
    }
}
```

<StudioLink target="ref00" title="Ref 1: StepAcc (declare / module / func_in / func_out)" top="StepAcc" autorun="verify" />

### Checking & Proving with `nsx`

```sh
nsx check                    # Syntax, width, and unconditional conflict checks
nsx lint --deny-warnings     # Enforce zero W5001..W5005 warnings
nsx verify --prove           # Prove clear vs. add priority is conflict-free via k-induction
```
