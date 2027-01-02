<!-- SPDX-License-Identifier: Apache-2.0 -->
# 4. Transfers, Parallel Blocks, Branching & Conflict Avoidance

This chapter explains NSX's single-phase concurrent execution model, combinational `=`, destructuring `.{ ... } =`, synchronous `:=`, parallel blocks `{ ... }`, and `if` / `alt` / `any` selection.

## Single-Phase Concurrent Cycle Model

Statements inside `module` or `{ ... }` execute **concurrently** on one reference clock `m_clock`:

1. **Within the cycle**: All `=` transfers, `wire`s, `output`s, control calls, and guards evaluate combinationally from current inputs and registers.
2. **On the clock edge**: All active `:=` writes, FSM `goto` transitions, and `proc` launches/finishes commit simultaneously.

## Combinational Transfer (`=`) & Destructuring (`.{ a, b } = expr;`)

```text
y = a + b;            // Single combinational target
.{ hi, lo } = din;    // MSB-to-LSB unpacking into multiple targets
```

- Unconditional double driving triggers compile error **`E4031`**; conditionally reachable conflicting drivers trigger formal violation **`V6005`**.
- Destructuring `.{ hi, lo } = din;` (`EBNF-057`) splits the RHS vector from MSB to LSB across each LHS target's width.

## Synchronous Write (`:=`) & Automatic State Retention

```text
acc := next_val;           // Register update on next clock edge
pkt.tag := 2'd3;           // Struct register field update
ram[waddr] := wdata;       // Synchronous memory write
```

- Registers automatically retain their value whenever no `:=` fires in a cycle (zero accidental latches).
- Unconditional double writes are rejected at compile time (**`E4032`** for `reg`, **`E4033`** for same-address `mem`), while conditional write conflicts are caught mathematically by `nsx verify --prove` (**`V6001`** / **`V6003`**).

## Parallel Blocks (`{ ... }`) & Empty Statement (`;`)

- `{ ... }` groups concurrent statements and allows block-top local declarations (`EBNF-012`).
- `;` is a no-op statement (also used for 1-cycle idle steps inside `seq` or `while`).

## Branching Constructs: `if / else`, `alt`, and `any`

| Construct | Evaluation Semantics | When to Use |
| --- | --- | --- |
| `if (c1) s1 else if (c2) s2 else s3` | Exclusive 2-way / priority chain | General conditions, FSM `goto` transitions (`W5004`-safe) |
| `alt { c1: s1 c2: s2 else: s3 }` | **Ordered priority arbiter** (first true branch only) | Arbitrating overlapping updates to shared registers (`V6001`-free) |
| `any { c1: s1 c2: s2 else: s3 }` | **Parallel independent guards** (`else:` when all false) | Mutually exclusive / one-hot decoders without priority cascade delay |

- **Multi-bit guard semantics**: `if (x)` tests non-zero (`x != 0`), whereas `alt` / `any` guards test the LSB (`x[0]`, `NSX-3.3-004`). Always write explicit 1-bit comparisons (e.g., `mode == 2'd1` or `|mask`) for multi-bit values.
- **Modern NSX `match` & `#[exhaustive] match` (`NSX-8.4`)**: Under `edition = "1.1"`, `match (target) { P1 : stmt1, P2 | P3 : stmt2, _ : default }` works as both statement and expression with `Enum::V`, `lo ..= hi` ranges, `?` don't-care bit literals, tuples `(a, b)`, and a required trailing `_`. Disjoint arms lower to parallel `any`; overlapping arms lower to source-order `alt`. Prefixing `#[exhaustive]` checks complete value coverage at compile time (`E4032`).

### Idiomatic Pattern: `func_self` + Single Bottom `alt` Aggregator

To prevent `V6001` write conflicts when multiple `proc`s or states update a shared register, fire `func_self` events from each producer and centralize all `:=` updates into one priority-ordered `alt { ... }` block at the bottom of the module.

## Example: Destructuring, `alt` Priority & `any` Decode (`TransferSelect`)

<!-- nsx-doc-test: id=ref03 top=TransferSelect verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare TransferSelect {
    input din[8];
    input clr_req;
    input inc_req;
    input mode_sel[2];
    output hi_nib[4];
    output lo_nib[4];
    output acc_out[8];
    output mode_val[8];
}

module TransferSelect {
    reg acc[8] = 8'd0;

    .{ hi_nib, lo_nib } = din;

    alt {
        clr_req:
        acc := 8'd0;
        inc_req: {
            wire next_acc[8];
            next_acc = acc + din;
            acc := next_acc;
        }
        else:
        acc := acc;
    }

    any {
        mode_sel == 2'd0:
        mode_val = { 4'h0, hi_nib };
        mode_sel == 2'd1:
        mode_val = { 4'h0, lo_nib };
        else:
        mode_val = 8'h00;
    }

    acc_out = acc;
}
```

<StudioLink target="ref03" title="Ref 4: TransferSelect (.{hi,lo}= / alt / any)" top="TransferSelect" autorun="verify" />

### Verifying Conflict Freedom

```sh
nsx verify --prove --wave cex.vcd   # Emits minimal counterexample waveform if violated
```
