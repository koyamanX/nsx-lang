<!-- SPDX-License-Identifier: Apache-2.0 -->
# Chapter 1: Typed Signals, `enum`, and `#[exhaustive] match` (RGB LED Command Decoder)

NSX 1.1 introduces **Modern NSX**—a modern language extension that keeps 100% compatibility with Classic NSX while bringing type-safe signals, first-class composite types, and compile-time exhaustive pattern matching to large-scale RTL. In this chapter, you will build a formally proved RGB LED command decoder using Modern NSX's type system and `match`.

## 1. Enabling Modern NSX

Starting in NSX 1.1, `nsx new` generates `nsx.toml` with `edition = "1.1"` by default. To opt an existing Classic NSX project into Modern NSX, set `edition = "1.1"` under `[package]`:

```toml
[package]
name = "rgb_led_demo"
version = "0.1.0"
edition = "1.1"
```

> [!TIP]
> When invoking standalone tools such as `nsxc`, `nsx sim`, `nsx diagram`, or `nsx lec` directly on files without `nsx.toml`, pass `--edition 1.1`.

## 2. `bit` / `bit<W>`, `enum`, First-Class `struct`, and Typed Memory

Modern NSX lets you write prefix bit-vector types (`bit` for 1 bit, `bit<W>` for `W` bits) and use `enum` and `struct` directly as module ports, memories, and `func_self` arguments/returns:

- **`bit` / `bit<W>` and explicit casts**: `input bit<4> ch;` is equivalent to `input ch[4];`. Explicit width casts also support `bit<8>'(expr)` (zero-extend/truncate) and `bit<8>#(expr)` (sign-extend).
- **`enum` and encoding attributes**:
  - Defaults to minimum-width `#[encoding(binary)]`; you can also request one-hot (`#[encoding(onehot)]`) or Gray coding (`#[encoding(gray)]`).
  - Mixing different `enum` types or raw bit-vectors implicitly is rejected at compile time (`E4031`); explicit conversion requires `LedCmd'(raw_bits)`.
- **First-class `struct`, named literals, and typed `T mem`**:
  - `output RgbColor rgb_out;` passes a structured signal directly across module boundaries, and named struct literals `RgbColor { r = 4'hF, g = 4'h0, b = 4'h0 }` catch missing, duplicate, or mistyped fields at compile time (`E4001`, `E4033`).
  - Memories can hold composite elements (`RgbColor mem palette[4] = { ... };`), and `func_self` can bind `struct`-typed `wire` arguments and return values directly.

## 3. `match` and `#[exhaustive]` Checking

`match (target) { pattern : body, ... }` works as both a value expression and a hardware action statement. Every `match` must end with a trailing wildcard arm `_`:

| Pattern | Meaning | Example |
| --- | --- | --- |
| `Enum::Variant` | Enum variant match | `LedCmd::Boost` |
| `P1 \| P2` | OR pattern | `LedCmd::Warm \| LedCmd::Cool` |
| `lo ..= hi` | Inclusive constant range | `4'd0 ..= 4'd3` |
| `4'b10??` | Bit pattern with `?` don't-cares | `4'b11??` |
| `_` | Trailing wildcard (required) | `_ : 1'b0` |

> [!IMPORTANT]
> When non-wildcard arms are mutually disjoint, `match` lowers to parallel selection (`any` semantics); when arms overlap, it lowers to source-order priority selection (`alt` semantics, `NSX-8.4-006`). Adding **`#[exhaustive]`** proves at compile time that the arms before `_` cover every variant or bit value.

### Compile-Time Exhaustiveness Error Example (`E4032`)

If you add a new `enum` variant and forget to handle it in a `#[exhaustive]` `match`, `nsx check` immediately reports `E4032`:

<!-- nsx-doc-test: edition=1.1 expect-compile-error=E4032 -->
```nsx
// SPDX-License-Identifier: Apache-2.0
// [Compile Error E4032] LedMode::Solid is not covered in #[exhaustive] match
enum LedMode {
    Off,
    Blink,
    Solid,
}

declare MissingModeCase {
    input LedMode mode;
    output bit active;
}

module MissingModeCase {
    #[exhaustive]
    active = match (mode) {
        LedMode::Off : 1'b0,
        LedMode::Blink : 1'b1,
        _ : 1'b0,
    };
}
```

## 4. Runnable Circuit: RGB LED Command Decoder (`RgbCmdDecoder`)

This module combines a one-hot `enum` (`LedCmd`), `struct` ports (`RgbColor`), a typed palette memory (`RgbColor mem`), a `struct`-wire `func_self`, and both statement and expression `match` forms:

<!-- nsx-doc-test: edition=1.1 group=ed11-ch01-rgb path=src/RgbCmdDecoder.nsx top=RgbCmdDecoder verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
#[encoding(onehot)]
enum LedCmd {
    Off,
    Preset,
    Warm,
    Boost,
}

struct RgbColor {
    bit<4> r;
    bit<4> g;
    bit<4> b;
};

declare RgbCmdDecoder {
    input LedCmd cmd;
    input bit<2> preset_idx;
    input bit<4> level;
    func_in apply(cmd, preset_idx, level);
    output RgbColor rgb_out;
    output bit high_power;
}

module RgbCmdDecoder {
    RgbColor reg cur_rgb = RgbColor { r = 4'h0, g = 4'h0, b = 4'h0 };
    RgbColor mem palette[4] = {
        RgbColor { r = 4'hF, g = 4'h2, b = 4'h2 },
        RgbColor { r = 4'h2, g = 4'hF, b = 4'h4 },
        RgbColor { r = 4'h2, g = 4'h6, b = 4'hF },
        RgbColor { r = 4'hF, g = 4'hD, b = 4'h6 }
    };
    RgbColor wire dim_in;
    RgbColor wire dim_out;
    func_self half_bright(dim_in) : dim_out;

    func half_bright {
        return RgbColor {
            r = { 1'b0, dim_in.r[3:1] },
            g = { 1'b0, dim_in.g[3:1] },
            b = { 1'b0, dim_in.b[3:1] },
        };
    }

    func apply {
        RgbColor wire base_col;
        RgbColor wire next_col;

        base_col = palette[preset_idx];

        #[exhaustive]
        match (cmd) {
            LedCmd::Off : next_col = RgbColor { r = 4'h0, g = 4'h0, b = 4'h0 },
            LedCmd::Preset : next_col = if (level < 4'd8) half_bright(base_col) else base_col,
            LedCmd::Warm : next_col = RgbColor { r = 4'hF, g = 4'h8, b = 4'h2 },
            LedCmd::Boost : next_col = RgbColor { r = 4'hF, g = 4'hF, b = 4'hF },
            _ : next_col = RgbColor { r = 4'h0, g = 4'h0, b = 4'h0 },
        }

        cur_rgb := next_col;
    }

    rgb_out = cur_rgb;

    high_power = match (cur_rgb.r) {
        4'd0 ..= 4'd7 : 1'b0,
        4'b11?? : 1'b1,
        _ : 1'b0,
    };
}
```

::: details Bundled Testbench (tests/TbRgbCmdDecoder.nsx)
<!-- nsx-doc-test: edition=1.1 group=ed11-ch01-rgb path=tests/TbRgbCmdDecoder.nsx -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare TbRgbCmdDecoder simulation {}

module TbRgbCmdDecoder {
    RgbCmdDecoder dut;

    _init {
        seq {
            dut.apply(LedCmd::Preset, 2'd0, 4'd12);
            _delay(1);
            if ((dut.rgb_out.r != 4'hF) | (dut.high_power != 1'b1)) {
                _stop("Preset full failed");
            }
            _display("Preset full -> r=%x g=%x b=%x hp=%b", dut.rgb_out.r, dut.rgb_out.g, dut.rgb_out.b, dut.high_power);

            dut.apply(LedCmd::Preset, 2'd0, 4'd4);
            _delay(1);
            if ((dut.rgb_out.r != 4'h7) | (dut.high_power != 1'b0)) {
                _stop("Preset dimmed failed");
            }
            _display("Preset dim  -> r=%x g=%x b=%x hp=%b", dut.rgb_out.r, dut.rgb_out.g, dut.rgb_out.b, dut.high_power);

            dut.apply(LedCmd::Boost, 2'd0, 4'd0);
            _delay(1);
            if ((dut.rgb_out.r != 4'hF) | (dut.rgb_out.b != 4'hF)) {
                _stop("Boost failed");
            }
            _display("Boost       -> r=%x g=%x b=%x hp=%b", dut.rgb_out.r, dut.rgb_out.g, dut.rgb_out.b, dut.high_power);

            dut.apply(LedCmd::Off, 2'd0, 4'd0);
            _delay(1);
            if (dut.rgb_out.r != 4'h0) {
                _stop("Off failed");
            }
            _finish;
        }
    }
}
```
:::

<StudioLink target="ed11-ch01-rgb" edition="1.1" title="Modern NSX Ch 1-A: RgbCmdDecoder (SMT Proof PROVED)" top="RgbCmdDecoder" autorun="verify" expect-verify="PROVED" label="▶ Verify Safety Proof in Web Studio" />

<StudioLink target="ed11-ch01-rgb" edition="1.1" title="Modern NSX Ch 1-B: RgbCmdDecoder (4-State Simulation)" top="RgbCmdDecoder" autorun="sim" label="▶ Run Waveform Simulation in Web Studio" />

In [the next chapter](./02-const-func-and-arrays.md), you will learn `const`, pure `const func`, `const for` unrolling, generalized arrays & control port arrays, dynamic runtime indexing, and Modern NSX's `proc_name` formal register ownership rule.
