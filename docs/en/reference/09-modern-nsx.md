<!-- SPDX-License-Identifier: Apache-2.0 -->
# 10. Modern NSX Language Extensions Reference

This chapter summarizes all **Modern NSX** extensions (Specification Chapter 8: `NSX-8.1`–`NSX-8.11`, `EBNF-100`–`EBNF-113`), enabled via `edition = "1.1"` in `nsx.toml` or `--edition 1.1` on the CLI, together with an Classic NSX vs. 1.1 comparison matrix and a formally proved showcase module.

## Classic NSX vs. Modern NSX Feature Matrix

| Goal | Classic NSX (`edition = "1.0"`) | Modern NSX (`edition = "1.1"`) | Spec Refs |
| --- | --- | --- | --- |
| Bit-width types | `input a[8];` / `reg r[8];` | `input bit<8> a;` / `bit<8> reg r;` (`bit` for 1-bit; `[W]` still valid) | `NSX-8.6-007` |
| Constants & elaboration | `#define`, `integer`, `generate` | `const`, `const if`, `const for (i in lo .. hi)` (`..=` too), `_clog2`, `_widthof` | `NSX-8.2`, `NSX-8.6-005`–`006` |
| Encoded states / tags | `reg s[2]` + macros | `enum E [: bit<W>] { ... }` + `#[encoding(binary\|onehot\|gray)]` | `NSX-8.3` |
| Pattern decoding | `alt` / `any` / `if-else` | `match (x) { pat : body, ..., _ : default }` + `#[exhaustive]` | `NSX-8.4` |
| Structs & memories | Local `struct`, `mem m[D][W]` | `struct` ports, named literals `S { ... }`, `T mem m[D]`, `struct wire` in `func_self` | `NSX-8.6-001`–`004` |
| Arrays & indexing | Constant index, scalar `func_*` | `[N][W]` / `T x[N]`, `func_in/out/self f[N]`, dynamic `arr[idx]` / `arr[idx] := v;` | `NSX-8.7` |
| Pure combinational logic | Value-returning `func_self` | `const func f(args) : Ret { ... }` (const folding + 0-cycle inline) | `NSX-8.8` |
| Parameterization | `param_int` / `param_str` | `<T, const N = 4, M : Proto>` monomorphization, `::<...>`, `: Proto` conformance | `NSX-8.9` |
| Package boundaries | `#include "*.nsxh"` | `pub` visibility, `import pkg::{Sym, ...};`, package namespaces | `NSX-8.10` |
| `proc` argument safety | Runtime SMT (`V6001`) | Compile-time exclusive ownership of `proc_name` formal registers (`E4012`) | `NSX-8.11-001` |
| Legacy NSL interop | `--compat nsl` input | `nsx build --emit-nsl` / `nsxc --emit-nsl` pure NSL lowering | `NSX-8.5-001` |

## 1. Lexicon, Reserved Words, and Attributes (§8.1)

- **Additional reserved words (`--compat=strict`)**: `match`, `pub`, and `in` join Appendix A.2's 271 reserved words (`E2002`).
- **Additional tokens**: `::`, `..=`, `..`, `#[`, and standalone `_` (valid only inside `match` patterns). Digits immediately followed by `..` lex as an integer plus `..` / `..=`, not a float.
- **Attributes `#[...]`**: Leading `#[` on a line passes through the preprocessor as an attribute token (`NSX-8.1-003`). Supported attributes are `#[encoding(binary|onehot|gray)]` on `enum` and `#[exhaustive]` on `match` (unknown/invalid attributes fail with `E4030` / `E2001`).

## 2. `const`, `const if`, `const for`, and Type Queries (§8.2, §8.6)

- `const NAME = expr;` is permitted at top level, inside `declare`, and inside `module`; `const` items in `declare` are visible in the matching `module` without redeclaration (`NSX-8.2-002`).
- `const if (cond) { ... } else const if (...) { ... } else { ... }` works in `struct`, `declare`, `module` declaration sections, and action blocks; untaken branches are excluded from name resolution and type checking (`NSX-8.2-004`).
- `const for (i in lo .. hi)` (`lo <= i < hi`) and `const for (i in lo ..= hi)` (`lo <= i <= hi`) unroll statically with zero clock cycles.
- `_clog2(N)` returns `0` for `N == 1` and `ceil(log2(N))` for `N >= 2`; `_widthof(target)` returns the total bit width of a type, signal, or sized constant expression.

## 3. `enum`, `match`, First-Class `struct`, and `bit<W>` (§8.3, §8.4, §8.6)

- **Enums**: `enum E [: bit | : bit<W>] { V0 [= e0], ... }`. `#[encoding(onehot)]` and `#[encoding(gray)]` cannot be combined with explicit discriminants (`E4031`). Implicit mixing with other types is disallowed; use explicit casts `E'(expr)` and `bit<W>'(expr)`.
- **Pattern matching**: `match (target) { P1 : body1, ..., _ : default }` supports `Enum::V`, literals, `?` don't-care bit patterns, `lo ..= hi` ranges, `P1 | P2` OR patterns, `(P1, P2)` tuples, and the required trailing `_`. Disjoint arms lower to parallel `any`; overlapping arms lower to source-order `alt`. Directly inside `seq`, `match` occupies one step. Prefixing `#[exhaustive]` verifies complete coverage before `_` (uncovered values, missing `_`, or unreachable arms fail with `E4032`).
- **Structs & typed memories**: `struct` fields accept `bit<W>`, `enum`, and nested `struct`; structs work as module ports, `T mem ram[DEPTH]`, `func_self` `wire` ports, and named literals `S { f1 = e1, f2 }` (missing/unknown/duplicate fields fail with `E4001`; field type/width mismatch fails with `E4033`).

## 4. Arrays, Control Port Arrays, and Dynamic Indexing (§8.7)

- **Signal arrays**: Prefix-typed `T x[N]` or unprefixed 2D `x[N][W]` (combining a prefix type `T` with `[N][W]` is rejected).
- **Control port arrays**: `func_in f[N](arg) : ret;`, `func_out`, and `func_self` arrays require argument and return ports to be arrays of the same length `N` (`E4034`). Port and control array indices must be elaboration-time constants.
- **Dynamic indexing**: Runtime `arr[idx]` reads and `arr[idx] = v;` / `arr[idx] := v;` writes on internal `wire`/`reg` arrays evaluate `idx` and RHS at most once; writes with `idx >= N` leave all elements unchanged (and consume 1 step directly under `seq`).

## 5. `const func`, Generics, Packages, and `proc` Ownership (§8.8–§8.11)

- **`const func`**: Disallows stateful declarations, `:=`, `++`/`--`, `seq`/`for`/`while`, recursion, and control/proc calls, and requires every path to reach `return` (`E4035`). Constant arguments fold at elaboration time; runtime arguments inline into 0-cycle combinational logic (runtime calls cannot sit directly in `alt` or loop guards).
- **Generics & protocols**: `struct`, `enum`, `const func`, `declare`, and `module` accept `<T = Default, const N = 8, M : Proto = Impl>`. Expressions use turbofish `Name::<...>`. Both explicit `: Proto` inheritance and structural conformance are supported; cyclic monomorphization fails with `E4036` and protocol mismatch fails with `E4037`.
- **`pub` and `import`**: Export top-level symbols with `pub` and import them via `import pkg::Sym;`, `import pkg::{A, B};`, or `import pkg::*;` (private access, unknown symbol/package, or collisions fail with `E4038`).
- **`proc_name` ownership (`NSX-8.11-001`)**: In Modern NSX strict mode, binding the same register to multiple `proc_name` formal slots or writing to it directly via `:=` outside procedure invocation is rejected with `E4012`.

## Runnable Reference Example (`ModernNsxShowcase`)

This formally proved module combines `#[encoding(gray)] enum`, `struct` ports, named literals, `const` / `_clog2` / `_widthof`, `const func`, `const for`, generic `declare` / `module` with `: Proto` inheritance, and `#[exhaustive] match`:

<!-- nsx-doc-test: edition=1.1 id=ref09 top=ModernNsxShowcase verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
#[encoding(gray)]
enum OpKind {
    Pass,
    Inc,
    Dec,
    Zero,
}

struct Frame<const W = 8> {
    OpKind op;
    bit<W> data;
};

const func apply_op<const W>(OpKind op, bit<W> v) : bit<W> {
    #[exhaustive]
    return match (op) {
        OpKind::Pass : v,
        OpKind::Inc : v + bit<W>'(1),
        OpKind::Dec : v - bit<W>'(1),
        OpKind::Zero : bit<W>'(0),
        _ : bit<W>'(0),
    };
}

declare LaneProto<const W> {
    input Frame<W> req;
    output bit<W> resp;
}

module AluLane<const W = 8> : LaneProto<W> {
    resp = apply_op::<W>(req.op, req.data);
}

declare ModernNsxShowcase {
    const LANES = 2;
    const DATA_W = 8;
    const TOTAL_W = _widthof(Frame<DATA_W>);
    const LANE_SEL_W = _clog2(LANES);

    input Frame<DATA_W> in_frames[LANES];
    input bit<LANE_SEL_W> sel;
    output bit<DATA_W> lane_out[LANES];
    output bit<DATA_W> selected_out;
    output bit<8> frame_bits;
}

module ModernNsxShowcase {
    AluLane<DATA_W> u_lane[LANES];
    bit<DATA_W> reg out_r[LANES] = 0;

    const for (i in 0 .. LANES) {
        u_lane[i].req = in_frames[i];
        out_r[i] := u_lane[i].resp;
        lane_out[i] = out_r[i];
    }

    selected_out = out_r[sel];
    frame_bits = 8'(TOTAL_W);
}
```

<StudioLink target="ref09" edition="1.1" title="Ref 10: ModernNsxShowcase (Modern NSX Comprehensive Reference)" top="ModernNsxShowcase" autorun="verify" expect-verify="PROVED" />

### Pure NSL Lowering & Equivalence Check

```sh
nsxc --edition 1.1 --top ModernNsxShowcase --emit-nsl out.nsl src/main.nsx
nsx lec --edition 1.1 --rhs-edition 1.0 --rhs-compat nsl --prove src/main.nsx out.nsl
```
