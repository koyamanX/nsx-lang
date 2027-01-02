<!-- SPDX-License-Identifier: Apache-2.0 -->
# 5. Control Ports, State Machines (FSM) & Procedures (`proc`)

This chapter covers `func` bodies with `return`, finite state machines (`state_name` / `first_state` / `state` / `goto`), and procedures (`proc_name` / `proc` / `finish()`).

## Control Port Bodies (`func`) & `return`

- Define `func_in` / `func_self` behavior using `func name { ... return expr; }` (`EBNF-063`, `EBNF-064`).
- Callers support positional (`u.op(x, y)`) and named arguments (`u.op(b = y, a = x)`).
- Referencing a control port name in an expression reads its 1-bit active status (`if (start) { ... }`).
- A parent handles a child's `func_out done(res);` callback by defining `func u.done { ... }`.
- **Modern NSX Control Port Arrays & Encoded Enums**: Under `edition = "1.1"`, `func_in f[N](arg): ret;`, `func_out`, and `func_self` can be declared as arrays and implemented via `const for (k in 0 .. N) { func f[k] { ... } }` (`NSX-8.7-002`–`003`, `E4034`). `enum` with `#[encoding(onehot|gray)]` provides type-safe state/mode registers.

## Finite State Machines (`state_name`, `first_state`, `state`, `goto`)

```text
state_name ST_IDLE;
state_name ST_WAIT;
first_state ST_IDLE;   // Defaults to first declared state if omitted

state ST_IDLE {
    if (start) {
        goto ST_WAIT;  // State-call form ST_WAIT(); is equivalent
    }
}
state ST_WAIT {
    if (ack) {
        goto ST_IDLE;
    }
}
```

- `goto Next;` commits on the active clock edge (`V6002` checks simultaneous conflicting transitions; `W5004` checks unreachable/deadlock states—use `if / else if / else` rather than `alt` `else:` for `goto` branches).
- FSMs may live at module scope, inside a `proc` (active while the stage runs), or inside a `func` (`seq` is allowed directly inside `func`-owned states, not module/`proc`-owned states: `EBNF-091`).

## Procedures (`proc_name`, `proc`, `finish`)

```text
reg work_reg[8] = 8'd0;
proc_name Worker(work_reg);   // Formal args must be reg or Struct reg (NSX-5.3-027)

Worker(req_val);              // Launch; inside a proc, relays control and auto-finishes caller proc
Worker.invoke(req_val);       // Parallel fork: launches Worker without terminating caller proc (required in sequential func)
busy = Worker;                // 1-bit active status flag
finish();                     // End current proc (also finish;, Worker.finish();, finish Worker;)
```

- **Relay (`Q(x);`) vs. Parallel Fork (`Q.invoke(x);`) (`NSX-4.2-014`–`017`, `NSX-4.2-030`)**: Calling `Q(...)` directly inside `proc P` launches `Q` on the next clock edge and **automatically finishes `P`** at cycle end. Using `Q.invoke(...)` forks `Q` **without terminating `P`** (and is required when launching a `proc` from a sequential `func`). Because a `func` body detaches from the caller `proc` context, return computed values from `func_self` and call `Q(...)` / `finish()` directly inside `proc`.
- **Modern NSX Formal Register Ownership (`NSX-8.11-001`)**: Under `edition = "1.1"` strict mode (`--compat=strict`), binding the same register to multiple `proc_name` formal slots or writing directly to a `proc_name`-owned register via `:=` outside procedure invocation is rejected at compile time with `E4012`.

## Example: FSM & `proc` Coordination (`FsmProcDemo`)

<!-- nsx-doc-test: id=ref04 top=FsmProcDemo verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare FsmProcDemo {
    input req_val[8];
    input ack;
    func_in start(req_val);
    func_out done(res_out);
    output res_out[8];
    output busy;
}

module FsmProcDemo {
    reg work_reg[8] = 8'd0;
    wire nv_in[8];
    wire nv_out[8];
    func_self next_val(nv_in): nv_out;
    proc_name Worker(work_reg);
    state_name ST_IDLE;
    state_name ST_WAIT;
    first_state ST_IDLE;

    func next_val {
        return nv_in + 8'd1;
    }

    state ST_IDLE {
        if (start) {
            Worker(req_val);
            goto ST_WAIT;
        }
    }

    state ST_WAIT {
        if (ack) {
            goto ST_IDLE;
        }
    }

    proc Worker {
        if (ack) {
            done(next_val(work_reg));
            finish();
        }
    }

    busy = Worker;
}
```

<StudioLink target="ref04" title="Ref 5: FsmProcDemo (func / state FSM / proc)" top="FsmProcDemo" autorun="verify" />

### Generating FSM & Flow Diagrams

```sh
nsx diagram --kind fsm  --format mermaid --top FsmProcDemo
nsx diagram --kind flow --format svg     --top FsmProcDemo --output flow.svg
```
