<!-- SPDX-License-Identifier: Apache-2.0 -->
# 6. Sequential Blocks (`seq`), Loops & `generate` Elaboration

This chapter covers step-by-step `seq` blocks, `label_name` / `goto`, runtime `for` and `while` loops, and compile-time `integer` / `variable` / `generate` elaboration.

## Sequential Blocks (`seq { ... }`)

- Each top-level statement in `seq { ... }` runs in **1 clock cycle** from top to bottom.
- Group same-cycle parallel operations in `{ a := 1; b := 2; }`, or wait 1 cycle with `;`.
- **Re-Entry Guard**: A bare module-level `seq` re-enters step 0 every cycle. Place one-shot sequencers inside a `func` or `proc` and guard re-entry (e.g., `if (~Runner) { Runner(); }`).
- **Modern NSX Single-Step Statements**: Under `edition = "1.1"`, both a `match` statement (`NSX-8.4-007`) and a dynamic-index array write `arr[idx] := v;` (`NSX-8.7-005`) placed directly inside `seq` consume exactly 1 execution step.

## Position Labels (`label_name`) & `seq` Jumps (`goto`)

```text
proc Runner seq {
    label_name L_DONE;      // Allowed only at the top of a seq block (E4012)
    ...
    if (abort_req) {
        goto L_DONE;
    }
    ...
    L_DONE:
    finish();
}
```

## Runtime Loops (`for` & `while`)

- **`for (init; cond; update) { body }`**: Comma-separated `init` items (e.g. `i := 0`) run in parallel on loop entry; empty `cond` is always true; `update` supports `i++`, `i--`, and `i := expr`; semicolon-free headers treat all items as initializers (`EBNF-020`).
- **`while (cond) { body }`**: Repeats `body` while `cond` holds, exiting to the next step once `cond` becomes false.

## Compile-Time Elaboration (`integer`, `variable`, `generate`)

- **`integer k;`**: Elaboration-time integer counter evaluated in source order.
- **`variable rev_v[4];`**: Elaboration-time vector built bit-by-bit or slice-by-slice (`rev_v[k] = ...`, `rev_v[h : l] = ...`).
- **`generate (k = 0; k < N; k++) { ... }`**: Statically unrolls repeated wiring, bit reversals, or child instance array connections (`Child lane[N];`) at compile time.
- **Modern NSX Elaboration (`const`, `const if`, `const for`, `const func`)**: Under `edition = "1.1"`, prefer scoped `const N = 4;`, `const if (cond) { ... } else { ... }` (untaken branches skip name resolution), `const for (k in 0 .. N) { ... }` (`..=` inclusive), and pure `const func` (folding constants and inlining 0-cycle combinational logic; `NSX-8.2`, `NSX-8.8`).

## Example: `generate` Bit-Reversal & `proc` + `seq` Loops (`SeqGenDemo`)

<!-- nsx-doc-test: id=ref05 top=SeqGenDemo verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare SeqGenDemo {
    input vec_in[4];
    input abort_req;
    input hold_wait;
    func_in run();
    output rev_out[4];
    output cnt_out[4];
    output running;
}

module SeqGenDemo {
    reg step_i[4] = 4'd0;
    integer k;
    variable rev_v[4];
    proc_name Runner();

    generate (k = 0; k < 4; k++) {
        rev_v[k] = vec_in[3 - k];
    }
    rev_out = rev_v;
    cnt_out = step_i;
    running = Runner;

    func run {
        if (~Runner) {
            Runner();
        }
    }

    proc Runner seq {
        label_name L_DONE;
        for (step_i := 4'd0; step_i < 4'd3; step_i++) {
            if (abort_req) {
                goto L_DONE;
            }
        }
        while (hold_wait) {
            ;
        }
        L_DONE:
        finish();
    }
}
```

<StudioLink target="ref05" title="Ref 6: SeqGenDemo (seq / for / while / generate)" top="SeqGenDemo" autorun="verify" />

### Design Note

Guarding `Runner()` with `if (~Runner)` inside `func run` prevents external re-entry from colliding with `step_i++` mid-loop, allowing `nsx verify --prove` to prove `V6001` (`PROVED`).
