<!-- SPDX-License-Identifier: Apache-2.0 -->
# 3. Values, Literals, Bit Widths & Operators

This chapter covers NSX's 4-state logic model, literal syntax, slicing, concatenation, explicit width casts, operator precedence, stateful `++` / `--`, and compile-time constant math functions.

## 4-State Logic & Bit Order

- Signals take **`0`, `1`, `X` (unknown), or `Z` (high-impedance)**. `nsx sim` and `nsx test` track 4-state propagation cycle by cycle.
- Vectors use **`[MSB : LSB]`** indexing with LSB at bit `0`.

## Literal Forms

| Kind | Examples | Notes |
| --- | --- | --- |
| Unsized decimal | `0`, `42` | Compile-time integer or context-sized constant (not allowed bare in `{ ... }`) |
| Sized radix | `8'd255`, `8'hFF`, `8'o377`, `8'b1010_0101` | Radices `'b`/`'o`/`'d`/`'h` with optional `_` separators |
| Prefix bit-string | `0b0011`, `0xFF`, `0b10_x0` | Fixed width determined by digit count including leading zeros (`0b`: 1 bit/digit, `0x`: 4 bits/digit; `NSX-2.1-013`–`015`) |
| Signed radix | `8'sd12`, `8'shF0`, `8'sb1111_1100` | Signed interpretation via `'sb`/`'so`/`'sd`/`'sh` |
| 4-state literals | `4'b10x0`, `4'hZ`, `1'bx` | Unknown `x`/`X` and high-Z `z`/`Z` |
| Real literals | `2.0`, `7.5`, `1.25e2` | Compile-time constant math functions only |
| Strings | `"CMOS"`, `"t=%d"` | `param_str` and simulation formatting/file built-ins |

## Selection, Concatenation, Replication & Width Casts

- **Indexing & Slicing**: Single bit `a[7]` / `a[idx]`, static range `a[7 : 4]`, memory word slice `mem_arr[addr][3 : 2]`.
- **Concatenation & Replication**: `{ a[3 : 0], b[3 : 0] }` (MSB-to-LSB, all elements sized) and `4{ a[7] }` (`EBNF-061`).
- **Explicit Width Conversion (`EBNF-060`)**:
  - **`W'(expr)` (unsigned)**: Zero-extend or truncate to `W` bits (no whitespace after `'`).
  - **`W#(expr)` (signed)**: Sign-extend or truncate to `W` bits and mark expression signed (enables arithmetic `>>` and signed comparisons).
  - **Modern NSX Casts & Expressions**: Under `edition = "1.1"`, `bit<W>'(expr)` / `bit<W>#(expr)`, explicit enum casts `EnumType'(expr)`, `match (x) { ... }` expressions, and `const func` calls (generic: `fn::<W>(...)`) are available in expression positions.

## Complete Operator Precedence Table (Highest to Lowest)

| Prec. | Operators | Category | Notes |
| --- | --- | --- | --- |
| 1 | `()` `[]` `.` `{}` `N{}` `W'()` `W#()` | Primary, select, concat, casts | Use `W'()` to avoid implicit truncation (`W5003`) |
| 2 | `!` `~` `-` `&` `\|` `^` `~&` `~\|` `~^` `++` `--` | Unary, reduction, inc/dec | Reduction yields 1 bit |
| 3 | `*` (and compile-time `/` only) | Multiply (elaboration divide) | Runtime hardware `/` and `%` are disallowed |
| 4 | `+` `-` | Add, subtract | Extend explicitly (`9'(a) + 9'(b)`) to preserve carry |
| 5 | `<<` `>>` | Shift | Logical `>>` when unsigned, arithmetic when signed |
| 6 | `<` `<=` `>` `>=` | Relational | 1-bit result |
| 7 | `==` `!=` | Equality | 1-bit result |
| 8 | `&` `^` | Bitwise AND, XOR | Left-associative |
| 9 | `\|` | Bitwise OR | |
| 10 | `&&` | Logical AND | 1-bit boolean |
| 11 | `\|\|` | Logical OR | 1-bit boolean |
| 12 | `if (cond) expr1 else expr2` | Conditional expression | No `?:` ternary in NSX (`EBNF-058`) |

## Stateful Increment / Decrement (`++` / `--`)

- Both prefix (`++r` / `--r`) and postfix (`r++` / `r--`) schedule `r := r +/- 1` on the active clock edge.
- Within the same cycle, **prefix `++r` / `--r`** returns the updated value (`r + 1`), whereas **postfix `r++` / `r--`** returns the pre-update value (`r`).

## Compile-Time Constant Math Functions (`EBNF-074`)

`_int(r)`, `_real(i)`, `_sqrt(r)`, `_log10(r)`, and `_pow(a, b)` evaluate at compile time for `param_int` and width calculations. Modern NSX adds `_clog2(N)` (`0` for `N == 1`, `ceil(log2(N))` for `N >= 2`) and `_widthof(type_or_expr)` for type/signal bit-width queries (`NSX-8.6-005`–`006`).

## Example: Width Casts, Concatenation, Conditionals & `++` (`ExprShowcase`)

<!-- nsx-doc-test: id=ref02 top=ExprShowcase verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare ExprShowcase {
    param_int W = _int(_pow(2.0, 3.0));
    input a[W];
    input b[W];
    input sel;
    input step_en;
    output wide_u[W + 1];
    output wide_s[W + 1];
    output mux_byte[W];
    output parity_ok;
    output pre_out[W];
    output post_out[W];
}

module ExprShowcase {
    reg r_pre[W] = 0;
    reg r_post[W] = 0;
    wire mask[W];
    wire sign_rep[4];

    mask = 8'b1010_0101;
    sign_rep = 4{ a[7] };

    wide_u = 9'(a) + 9'(b);
    wide_s = 9#(a) + 9#(b);
    mux_byte = if (sel) { sign_rep, b[3 : 0] } else(a & mask);
    parity_ok = ^ mux_byte;

    if (step_en) {
        pre_out =++ r_pre;
        post_out = r_post++;
    } else {
        pre_out = r_pre;
        post_out = r_post;
    }
}
```

<StudioLink target="ref02" title="Ref 3: ExprShowcase (casts, operators, ++r vs r++)" top="ExprShowcase" autorun="verify" />
