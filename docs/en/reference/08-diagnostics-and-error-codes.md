<!-- SPDX-License-Identifier: Apache-2.0 -->
# 9. Diagnostic & Error Codes

This chapter provides a complete catalog of **all 65 diagnostic codes** emitted by the NSX (core & Modern NSX) compiler (`nsxc`), project CLI (`nsx`), Language Server (`nsxd`), and AI MCP server (`nsx mcp`), along with CLI exit codes, Diagnostic 1.0 JSON format, report statuses, and executable remediation examples.

## Code Structure, Exit Codes & Report Statuses

### Naming Scheme

Every diagnostic code follows **`<Prefix><4-digit number>`**, where the prefix identifies the category/severity and the thousands digit identifies the analysis stage:

| Code Range | Severity | Stage / Source |
| --- | --- | --- |
| `E1000`–`E1012` | Error | Manifest / file I/O (`nsxd`), lexer (`lex`), preprocessor (`preprocess`) |
| `W1010` / `I1010` / `H1010` | Warning / Info / Hint | User-defined `#pragma nsx warning\|info\|hint` diagnostics (`preprocess`) |
| `E2001`–`E2003` | Error | EBNF parser (`parse`) |
| `E3001`–`E3016` | Error | `generate` elaboration and compile-time `integer` variables (`sema`) |
| `E4001`, `E4010`–`E4021` | Error | Semantics, bit-width, types, struct literals, hierarchy, and declaration resolution (`sema`) |
| `E4030`–`E4038` | Error | Unconditional combinational loops, double-write conflicts, and Modern NSX checks (attributes, `enum`/`match`, control arrays, `const func`, generics, protocols, `import`; `sema`) |
| `E5001`–`E5003` | Error | `--target synth` / `simulation` constraints, `_init`, and `_readmem*` (`sema`) |
| `W5001`–`W5005` | Warning | Static quality checks via `nsx lint` (`lint`) |
| `V6000`–`V6005` | Warning / Error | Bitwuzla SMT safety verification via `nsx verify` (`verify`) |
| `V6100`–`V6103` | Warning / Error | Circuit-to-circuit logical equivalence via `nsx lec <LHS> <RHS>` (`verify`) |
| `V6201`–`V6203` | Error | Generated SystemVerilog translation validation via `nsx lec --codegen` (`verify`) |

### CLI Exit Codes (Shared Across Subcommands)

| Exit Code | Meaning | Typical Cases |
| --- | --- | --- |
| `0` | Success / Pass | No errors, `fmt --check` clean, `lint` pass, `verify`/`lec` safe or proved, `sim`/`test` pass |
| `1` | Check Failed / Violation | Compile error, `fmt --check` diff, `lint --deny-warnings` warning, `verify`/`lec` violation or inconclusive, `sim`/`test` failure (`_stop`, timeout, memory hazard) |
| `2` | Tool / Environment Error | Invalid CLI flag, malformed/missing `nsx.toml`, I/O error, or missing external tool in `fmt`/`lint`/`verify`/`sim`/`test`/`lec`/`diagram`/`ppa`/`mcp` (`new`/`check`/`build`/`nsxc` exit with `1` on CLI/environment errors) |

### Diagnostic 1.0 JSON & Report Status Values

`nsxc --diagnostics-json FILE`, `nsx lint --diagnostics-json FILE`, embedded `diagnostics` arrays in `--json` reports, and `nsx mcp` emit the unified `schema_version: "1.0"` structure (in `nsx mcp` tool responses, `schema_version` sits at the top level and each diagnostic object also includes `spec_id` and `message`):

```json
[
  {
    "schema_version": "1.0",
    "severity": "warning",
    "code": "W5001",
    "stage": "lint",
    "req_id": "CLI-1.3-001",
    "file": "src/main.nsx",
    "line": 6,
    "column": 8,
    "end_line": 6,
    "end_column": 14,
    "reason": "unused wire 'tmp'",
    "fixits": []
  }
]
```

| Command | Status Field | Possible Values |
| --- | --- | --- |
| `nsx verify --json` | `overall_status` | `SAFE` (bounded BMC), `PROVED` (k-induction), `VIOLATED` (counterexample), `INCONCLUSIVE` (bound insufficient), `COMPILE_ERROR` |
| `nsx lec --json` | `status` | `EQUIVALENT`, `PROVED`, `NOT_EQUIVALENT`, `PORT_MISMATCH`, `INCONCLUSIVE`, `COMPILE_ERROR` (`--codegen` also uses `PARSE_ERROR`, `CODEGEN_ERROR`, `TOOL_UNAVAILABLE`, `MANIFEST_ERROR`, `CLI_ERROR`, `IO_ERROR`) |
| `nsx sim --json` | `stop_reason` | `finish`, `stop`, `max_cycles`, `mem_hazard`, `stimulus_done`, `runtime_error`, `COMPILE_ERROR` |

---

## 1. Manifest, I/O, Lexical & Preprocessor (`1xxx`)

| Code | Severity | Stage | Cause | Remediation |
| --- | --- | --- | --- | --- |
| `E1000` | Error | `manifest` / `io` | `nsx.toml` parse/dependency failure or source file read failure in LSP workspace | Check `nsx.toml` schema, relative paths, dependencies, and file permissions |
| `E1001` | Error | `lex` | Invalid/truncated UTF-8 byte sequence or invalid Unicode codepoint (`NSX-1.1-017`) | Re-save the source file as valid UTF-8 |
| `E1002` | Error | `lex` | Unexpected character outside comments, invalid identifier character, or unterminated string literal (`NSX-A.2-002`, `NSX-1.1-012`) | Remove stray/non-ASCII symbols and close `"..."` strings on the same line |
| `E1003` | Error | `lex` | Identifier contains double underscore `__` (`NSX-1.1-005`) | Replace `__` with a single `_` (double underscores are reserved for compiler-generated names) |
| `E1004` | Error | `lex` | User identifier starts with `_` (`NSX-1.1-004`) | Rename to start with a letter; leading `_` is reserved for built-ins (`_finish`, `_pow`, etc.) |
| `E1005` | Error | `lex` | Unterminated `/* ... */` block comment at EOF (`NSX-1.1-010`) | Close the comment with `*/` (nested block comments are not allowed) |
| `E1006` | Error | `lex` | Invalid digit for radix, missing digits, or dangling `_` in based literal (`8'b...`, `8'h...`) | Use valid digits for the radix and avoid trailing or isolated `_` separators |
| `E1007` | Error | `lex` | Zero bit-width in based literal (`0'b0`) or width cast (`0'(x)` / `0#(x)`) (`NSX-2.1-018`) | Specify a positive bit-width (`>= 1`) |
| `E1008` | Error | `lex` | Missing fraction/exponent digits in real literal or invalid numeric suffix/separator (`NSX-2.1-016`) | Use valid numeric syntax such as `1.5`, `1.0e-3`, or `8'd42` |
| `E1009` | Error | `lex` | Missing radix specifier or `(expr)` immediately after `'` or `#` (`NSX-A.2-014`) | Remove whitespace after `'`/`#` (write `8'(x)`, `8#(x)`, `8'hFF`) |
| `E1011` | Error | `preprocess` | Malformed `#include` filename, missing included file, or include nesting limit exceeded | Verify path and `-I DIR`; guard circular includes with `#pragma once` or include guards |
| `E1012` | Error | `preprocess` | Invalid `#define`/`#undef`/`#if`/`#elif`/`#else`/`#endif`, macro arity mismatch, division by zero in `#if`, or missing `#endif` | Fix directive syntax/matching and inspect expansion with `nsxc -E` |
| `W1010` | Warning | `preprocess` | User-defined warning emitted by `#pragma nsx warning <msg>` | Review the pragma condition and message in source |
| `I1010` | Info | `preprocess` | User-defined informational note emitted by `#pragma nsx info <msg>` | Informational only; no build failure |
| `H1010` | Hint | `preprocess` | User-defined hint emitted by `#pragma nsx hint <msg>` | Advisory hint only; no build failure |

---

## 2. Syntax / Parser (`2xxx`)

| Code | Severity | Stage | Cause | Remediation |
| --- | --- | --- | --- | --- |
| `E2001` | Error | `parse` | General EBNF syntax error (missing `;`/braces, declaration after statements, empty/duplicate/leading `else:` in `alt`/`any`, empty loop body, mixed positional & named parameters, arguments passed to `finish()`) | Place all declarations at block start and verify punctuation (including `;` after `struct { ... };`) |
| `E2002` | Error | `parse` | Reserved word (271 Appendix A.2 keywords plus `match`, `pub`, and `in` in Modern NSX) used as an identifier (`NSX-A.2-004`, `NSX-8.1-002`) | Choose a non-reserved identifier name |
| `E2003` | Error | `parse` | Concatenation `{a, b} = expr;` on transfer LHS (`NSX-3.1-027`) | Use dotted LHS unpacking syntax `.{a, b} = expr;` |

---

## 3. `generate` Elaboration & Compile-Time `integer` (`3xxx`)

| Code | Severity | Stage | Cause | Remediation |
| --- | --- | --- | --- | --- |
| `E3001` | Error | `sema` | `generate` loop exceeded the `10,000`-iteration limit (`NSX-5.3-010`) | Fix loop termination condition and step direction |
| `E3002` | Error | `sema` | Runtime signal inside `generate` condition or non-`integer`/invalid loop update target | Restrict `generate` guards and updates to `integer`, `param_int`, and constant expressions |
| `E3015` | Error | `sema` | RHS of an `integer` assignment is not an elaboration-time integer constant | Assign only compile-time constant integer expressions |
| `E3016` | Error | `sema` | Reading an unassigned `integer` variable | Initialize or assign the `integer` before reading it |

---

## 4. Semantics, Bit-Width, Hierarchy & Unconditional Conflicts (`4xxx`)

| Code | Severity | Stage | Cause | Remediation |
| --- | --- | --- | --- | --- |
| `E4001` | Error | `sema` | Unknown, duplicate, or missing field in an Modern NSX named struct literal `S { ... }` (`NSX-8.6-004`) | Specify every expanded field of `S` exactly once |
| `E4010` | Error | `sema` | Non-constant/non-positive width or array bound, cast or non-constant `reg` initializer, parameter type mismatch, or negative/non-constant `_delay` | Use positive integer constants for widths/bounds and direct literals (`8'd0`) for `reg` initializers |
| `E4011` | Error | `sema` | Illegal assignment target (unindexed `mem` write, partial bit/slice write to `reg`/`mem`/`output`, invalid `.{...} =` target) | Index memory as `m[addr] := v;` and rewrite full register width via `r := {r[7:4], v};` |
| `E4012` | Error | `sema` | Construct misuse (`=` on `reg`/`mem`, `:=` on `wire`/`output`, `finish()` outside `proc`, `goto` outside `state`, `return` outside `func`, Modern NSX duplicate `proc_name` formal register binding or direct `:=` write: `NSX-8.11-001`) | Use `:=` for storage, `=` for combinational targets, and update `proc_name`-owned registers exclusively via procedure invocation |
| `E4013` | Error | `sema` | Port direction or uninitialized variable error (writing own `input` or child `output`, invoking `func_in` internally or `func_out` externally, reading unassigned `variable`) | Respect port/control directions and assign `variable` before reading it |
| `E4014` | Error | `sema` | Argument count mismatch, unknown/duplicate named argument, or mixed positional and named arguments on `func`/`proc`/instance parameters | Match the `declare`/`proc_name` signature using either all positional or all named arguments |
| `E4015` | Error | `sema` | Out-of-bounds bit/slice index, `msb < lsb`, or non-constant/out-of-bounds submodule or struct array index | Keep bit indices within `[W-1:0]` with `msb >= lsb` and use constant `[0..N-1]` array indices |
| `E4016` | Error | `sema` | Type, dimension, or member mismatch (indexing scalar, omitting index on `mem`/array instance/struct array, unknown struct field or child port, arithmetic on whole struct) | Check array dimensions, struct fields, and child `declare` port names |
| `E4017` | Error | `sema` | Unary reduction operator (`&`, `|`, `^`, `~&`, `~|`, `~^`) applied to a 1-bit signal (`NSX-2.3-010`) | Apply reduction operators only to signals of width `>= 2`; use `x` or `~x` for 1-bit signals |
| `E4018` | Error | `sema` | Ambiguous bit-width inference (e.g., unsized integer LHS operand or unsized `if-else` arms; `NSX-2.2-008`) | Provide an explicit sized literal (`8'd1`) or cast (`8'(expr)`) |
| `E4019` | Error | `sema` | Constant evaluation or math domain error (division/modulo by zero, negative shift, invalid `_sqrt`/`_log10`/`_pow`/`_int` domain or IEEE-754 overflow) | Ensure non-zero divisors, non-negative shifts, and valid finite numeric ranges |
| `E4020` | Error | `sema` | Duplicate or conflicting declaration in the same scope (signal, `declare`, `module`, `struct` member, `state_name`, label) | Remove the duplicate declaration or rename the conflicting symbol |
| `E4021` | Error | `sema` | Undeclared identifier/type/`state_name`/`proc_name`/module, missing `declare` before `module`, `--top` not found, or recursive module instantiation cycle | Declare or `#include` the symbol/interface beforehand and ensure the hierarchy is acyclic |
| `E4030` | Error | `sema` | Unconditional combinational feedback loop (`NSX-5.3-024`), or unknown/invalid Modern NSX `#[...]` attribute (`NSX-8.1-006`) | Break the combinational cycle with a `reg` (`:=`), or verify attribute name/arguments/target |
| `E4031` | Error | `sema` | Unconditional parallel `wire`/`output` drivers (`NSX-5.3-017`), or Modern NSX `enum` definition/encoding error, implicit `enum`/`struct` type mixing, or `match` pattern type/width mismatch (`NSX-8.3`, `8.4`, `8.6`) | Arbitrate drivers via `alt`/`if-else`, and use explicit casts `E'(...)` across distinct types |
| `E4032` | Error | `sema` | Unconditional parallel `reg` writes or simultaneous FSM transitions (`NSX-5.3-018`), or Modern NSX missing trailing `_`, non-exhaustive `#[exhaustive] match`, or unreachable arm (`NSX-8.4-003`–`005`) | Merge writes into one `alt`, ensure trailing `_`, cover all variants/values, and remove unreachable arms |
| `E4033` | Error | `sema` | Unconditional parallel writes to the same constant `mem` address (`NSX-5.3-019`), or Modern NSX struct literal field type/width mismatch (`NSX-8.6-004`) | Arbitrate same-address writes via `alt`/`if-else`, and match each struct field's type and width |
| `E4034` | Error | `sema` | Modern NSX control port array (`func_in`/`func_out`/`func_self f[N]`) argument or return port array length mismatch (`NSX-8.7-002`) | Declare all bound argument and return ports as arrays of matching length `N` |
| `E4035` | Error | `sema` | Modern NSX `const func` purity, missing `return`, or guard-placement violation (`NSX-8.8`), or generic parameter/argument/`::<...>` mismatch (`NSX-8.9`) | Keep `const func` pure with returns on all paths, and align generic argument kinds and turbofish syntax |
| `E4036` | Error | `sema` | Cyclic Modern NSX generic monomorphization or expansion depth limit exceeded (`NSX-8.9-003`) | Break recursive generic instantiation cycles |
| `E4037` | Error | `sema` | Module passed to an Modern NSX protocol bound `M : Proto` does not conform to `Proto` (`NSX-8.9-006`) | Inherit via `module Impl : Proto` or match all port/control names, directions, types, and bindings |
| `E4038` | Error | `sema` | Modern NSX package `import` error: unknown package/symbol, private (non-`pub`) cross-package symbol, or import name collision (`NSX-8.10-002`–`004`) | Mark exported items `pub`, check `[dependencies]` in `nsx.toml`, and resolve symbol collisions |

---

## 5. Target Mode & Simulation Restrictions (`5xxx` Errors)

| Code | Severity | Stage | Cause | Remediation |
| --- | --- | --- | --- | --- |
| `E5001` | Error | `sema` | `simulation`-only built-in (`_init`, `_delay`, `_display`, `_write`, `_monitor`, `_finish`, `_stop`, `_time`, `_random`, `_readmem*`) or `simulation` top used under `--target synth` (`nsx build`) | Move testbenches to `[test].sources` and run via `nsx sim` / `nsx test` or `--target sim` |
| `E5002` | Error | `sema` | Transferring control to `proc(...)` from inside `_init` | Trigger `proc` from normal synchronous module logic, `func`, or `state` |
| `E5003` | Error | `sema` | `_readmemh` / `_readmemb` target is not a `mem`, invalid filename string, unreadable file, or malformed data | Point to a declared `mem` and verify the data file path and hex/binary syntax |

---

## 6. Static Quality Checks `nsx lint` (`W5xxx`)

| Code | Severity | Stage | Cause | Remediation |
| --- | --- | --- | --- | --- |
| `W5001` | Warning | `lint` | Unused symbol (`wire`, `reg`, `mem`, `func_self`, `proc_name`, or `state_name` never read/used) | Remove the unused declaration or connect it |
| `W5002` | Warning | `lint` | Undriven `wire` / `output`, or `reg` never written via `:=` | Drive every `wire`/`output`; replace constant `reg` with `wire` or `param_int` |
| `W5003` | Warning | `lint` | Implicit bit-width truncation or negative signed-to-unsigned conversion | Slice explicitly (`expr[W-1:0]`) or cast with `W'(expr)` / `W#(expr)` |
| `W5004` | Warning | `lint` | Unreachable `state_name` from `first_state` or inescapable deadlock FSM state | Fix transitions; write `goto` branches with `if / else if / else` rather than `alt` `else:` |
| `W5005` | Warning | `lint` | Intra-module combinational logic cycle (including through conditional paths) | Insert a `reg` (`:=`) to break the combinational feedback loop |

---

## 7. SMT Formal Verification `nsx verify` (`V60xx`)

| Code | Severity | Stage | Cause | Remediation |
| --- | --- | --- | --- | --- |
| `V6000` | Warning | `verify` | k-induction (`--prove`) inconclusive at bound `K` (no BMC violation up to cycle `K`) | Increase `--bound K` (e.g. `--bound 40`) or simplify unreachable state encodings |
| `V6001` | Error | `verify` | Simultaneous register write conflict in a reachable non-reset state (`NSX-3.2-018`) | Inspect `--wave` counterexample and merge writes into a single `alt` or exclusive `if / else if` |
| `V6002` | Error | `verify` | Simultaneous transitions to distinct FSM states (`NSX-4.3-015`) | Make `goto` guards mutually exclusive |
| `V6003` | Error | `verify` | Simultaneous writes to the same valid memory address (`addr < depth`; `NSX-5.3-031`) | Arbitrate memory write ports with `alt` or address guards |
| `V6004` | Error | `verify` | Out-of-bounds memory read/write (`addr >= depth`; `NSX-1.4-021`) | Guard accesses with `if (addr < DEPTH)` or clamp the index when `DEPTH` is not a power of 2 |
| `V6005` | Error | `verify` | Conflicting multi-driver values on the same `wire` or `output` (`NSX-5.3-017`) | Combine drivers into one `alt` or `if / else` block |

---

## 8. Equivalence & Translation Validation `nsx lec` (`V61xx` / `V62xx`)

| Code | Severity | Stage | Cause | Remediation |
| --- | --- | --- | --- | --- |
| `V6100` | Warning | `verify` | Equivalence inconclusive due to induction depth, external blackbox `interface`, multi-clock, or clock-as-data | Raise `--bound K` or compare single-clock RTL sub-modules individually |
| `V6101` | Error | `verify` | Missing/extra external port or port direction mismatch between LHS and RHS (`PORT_MISMATCH`; `NSX-0.1-003`) | Align port names and directions in both `declare` blocks |
| `V6102` | Error | `verify` | External port bit-width mismatch between LHS and RHS (`PORT_MISMATCH`; `NSX-0.1-003`) | Align bit-widths for matching ports |
| `V6103` | Error | `verify` | Functional divergence on output or state between LHS and RHS (`NOT_EQUIVALENT`) | Run with `--wave diff.vcd` (or `.json`) to inspect the shortest diverging cycle |
| `V6201` | Error | `verify` | `nsx lec --codegen`: generated SV module missing or port name/direction/width disagrees with CoreIR | Check `--top` and build options (file a compiler bug if reproducible) |
| `V6202` | Error | `verify` | `nsx lec --codegen`: generated SV combinational `output`/`inout` disagrees with CoreIR | Compare `-O0 --debug` vs `-O2` output and minimize the reproducer |
| `V6203` | Error | `verify` | `nsx lec --codegen`: generated SV `reg`/`mem` next-state, dimensions, or reset sensitivity disagrees with CoreIR | Inspect reset/init configuration and optimization level on the reported storage element |

---

## Practical Debugging Examples (Before / After)

### Example 1: Compile-Time Unconditional Double Write (`E4032`)

Two unconditional `:=` assignments to the same register `r` are immediately rejected by `nsx check` with `E4032`:

<!-- nsx-doc-test: expect-compile-error=E4032 -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare UncondRegConflict {
    input a[8];
    input b[8];
    output q[8];
}

module UncondRegConflict {
    reg r[8] = 8'd0;
    r := a;
    r := b; // Error E4032: unconditional parallel synchronous writes to 'r'
    q = r;
}
```

### Example 2: SMT Memory Out-of-Bounds (`V6004`) Fixed to `PROVED`

Indexing a 6-entry memory `mem lut[6][8];` directly with a 3-bit address (`0..7`) compiles cleanly, but `nsx verify` flags `V6004` for `addr == 6, 7`:

<!-- nsx-doc-test: top=UnsafeLut6 expect-verify-fail=V6004 -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare UnsafeLut6 {
    input addr[3];
    input wdata[8];
    output rdata[8];
    func_in write(addr, wdata);
}

module UnsafeLut6 {
    mem lut[6][8];
    if (write) {
        lut[addr] := wdata; // V6004 when addr == 6 or 7
    }
    rdata = lut[addr]; // V6004 when addr == 6 or 7
}
```

Guarding both reads and writes with `in_range = (addr < 3'd6);` achieves `PROVED` across all 5 safety properties under `nsx verify --prove`:

<!-- nsx-doc-test: id=ref08 top=SafeLut6 verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare SafeLut6 {
    input addr[3];
    input wdata[8];
    output rdata[8];
    output addr_err;
    func_in write(addr, wdata);
}

module SafeLut6 {
    mem lut[6][8];
    wire in_range;
    in_range = (addr < 3'd6);

    if (write & in_range) {
        lut[addr] := wdata;
    }
    if (in_range) {
        rdata = lut[addr];
    } else {
        rdata = 8'd0;
    }
    addr_err = ~in_range;
}
```

<StudioLink target="ref08" title="Ref 9: SafeLut6 (V6004 Bounds Guard -> PROVED)" top="SafeLut6" autorun="verify" />
