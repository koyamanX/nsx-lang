<!-- SPDX-License-Identifier: Apache-2.0 -->
# Chapter 3: Generics, Protocol Conformance, Packages, and Pure NSL Lowering

In this chapter, you will learn how to build reusable hardware IPs with **generics `<T, const N, M : Proto>`**, **protocol inheritance and structural conformance**, **multi-package `pub` / `import` boundaries**, and **`--emit-nsl`** transpilation to pure NSL.

## 1. Generics (Monomorphization) and Turbofish `::<...>`

Top-level `struct`, `enum`, `const func`, `declare`, and `module` definitions accept `<...>` generic parameters in three flavors (trailing parameters may specify defaults, `NSX-8.9-001`):

1. **Value type parameter**: `T = bit<8>` (accepts `bit`, `bit<W>`, `struct`, or `enum`)
2. **Compile-time constant parameter**: `const W = 8`
3. **Protocol-constrained module parameter** (`declare` / `module` only): `Stage : StageProto<T> = PassStage<T>`

Use `<...>` in type positions and child instantiations (`PipeWrap<bit<6>, BiasStage<6, 5>>`), and **turbofish `::<...>`** inside expressions for struct literals, enum variants, casts, and generic `const func` calls (`Tagged::<bit<6>> { ... }`, `add_sat::<W>(a, b)`).

## 2. Protocol Inheritance (`: Proto`) and Structural Conformance

A module satisfies a protocol bound `Stage : StageProto<T>` in either of two ways (`NSX-8.9-005`, `NSX-8.9-006`):

- **Explicit inheritance**: Omit a separate `declare` and write `module BiasStage<const W> : StageProto<bit<W>> { ... }` to inherit every port, control terminal, `const`, and `const func` from `StageProto`.
- **Structural conformance**: Any regular `declare` / `module` pair whose ports and control terminals match `StageProto<T>` in name, direction, type/width, array length, and argument/return binding conforms automatically.

### Compile-Time Protocol Mismatch Example (`E4037`)

Passing a module whose port widths or signatures do not match the required protocol fails monomorphization immediately with `E4037`:

<!-- nsx-doc-test: edition=1.1 expect-compile-error=E4037 -->
```nsx
// SPDX-License-Identifier: Apache-2.0
// [Compile Error E4037] Port width mismatch against protocol StageProto<bit<8>>
declare StageProto<T> {
    input T din;
    output T dout;
}

declare BadNarrowStage {
    input bit<4> din;
    output bit<4> dout;
}

module BadNarrowStage {
    dout = din;
}

declare Wrapper<Stage : StageProto<bit<8>>> {
    input bit<8> x;
    output bit<8> y;
}

module Wrapper<Stage : StageProto<bit<8>>> {
    Stage u;
    u.din = x;
    y = u.dout;
}

declare ProtoFailTop {
    input bit<8> a;
    output bit<8> b;
}

module ProtoFailTop {
    Wrapper<BadNarrowStage> w; // Error E4037: din/dout width is 4 bits instead of 8
    w.x = a;
    b = w.y;
}
```

## 3. Runnable Circuit: Protocol-Pluggable Generic Pipeline (`GenericPipeDemo`)

This example combines a generic `struct Tagged<T>`, a generic `const func add_sat<const W>`, explicit protocol inheritance (`BiasStage`), structural conformance (`InvertStage`), and a protocol-parameterized wrapper (`PipeWrap<T, Stage : StageProto<T>>`):

<!-- nsx-doc-test: edition=1.1 group=ed11-ch03-gen path=src/GenericPipeDemo.nsx top=GenericPipeDemo verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
struct Tagged<T> {
    bit valid;
    T payload;
};

const func add_sat<const W>(bit<W> a, bit<W> b) : bit<W> {
    bit<W + 1> variable sum = bit<W + 1>'(a) + bit<W + 1>'(b);
    return if (sum[W]) ~bit<W>'(0) else sum[W - 1 : 0];
}

declare StageProto<T> {
    input T din;
    output T dout;
}

// Explicit protocol inheritance (: StageProto)
module BiasStage<const W = 8, const BIAS = 1> : StageProto<bit<W>> {
    dout = add_sat::<W>(din, bit<W>'(BIAS));
}

// Structural conformance (separate declare matching StageProto<bit<W>>)
declare InvertStage<const W = 8> {
    input bit<W> din;
    output bit<W> dout;
}

module InvertStage<const W = 8> {
    dout = ~din;
}

declare PipeWrap<T, Stage : StageProto<T>> {
    input Tagged<T> in_pkt;
    output Tagged<T> out_pkt;
}

module PipeWrap<T, Stage : StageProto<T>> {
    Stage u_stage;
    Tagged<T> reg pipe_r = 0;

    u_stage.din = in_pkt.payload;
    pipe_r := Tagged::<T> {
        valid = in_pkt.valid,
        payload = u_stage.dout,
    };
    out_pkt = pipe_r;
}

declare GenericPipeDemo {
    input bit in_valid;
    input bit<6> in_val;
    output bit bias_valid;
    output bit<6> bias_out;
    output bit<6> inv_out;
}

module GenericPipeDemo {
    // Non-default instantiation (W = 6, BIAS = 5) plugging both explicit and structural stages
    PipeWrap<bit<6>, BiasStage<6, 5>> u_bias;
    PipeWrap<bit<6>, InvertStage<6>> u_inv;
    Tagged<bit<6>> wire req_pkt;

    req_pkt = Tagged::<bit<6>> {
        valid = in_valid,
        payload = in_val,
    };

    u_bias.in_pkt = req_pkt;
    u_inv.in_pkt = req_pkt;

    bias_valid = u_bias.out_pkt.valid;
    bias_out = u_bias.out_pkt.payload;
    inv_out = u_inv.out_pkt.payload;
}
```

::: details Bundled Testbench (tests/TbGenericPipeDemo.nsx)
<!-- nsx-doc-test: edition=1.1 group=ed11-ch03-gen path=tests/TbGenericPipeDemo.nsx -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare TbGenericPipeDemo simulation {}

module TbGenericPipeDemo {
    bit reg v_r = 1'b0;
    bit<6> reg d_r = 6'd0;
    GenericPipeDemo dut;

    dut.in_valid = v_r;
    dut.in_val = d_r;

    _init {
        seq {
            { v_r := 1'b1; d_r := 6'd10; }
            _delay(1);
            if ((dut.bias_valid != 1'b1) | (dut.bias_out != 6'd15) | (dut.inv_out != 6'd53)) {
                _stop("normal case mismatch");
            }
            _display("in=10 -> bias=%d inv=%d", dut.bias_out, dut.inv_out);

            // Saturation boundary: 61 + 5 -> 63 (6'h3F)
            { v_r := 1'b1; d_r := 6'd61; }
            _delay(1);
            if (dut.bias_out != 6'd63) {
                _stop("saturation mismatch");
            }
            _display("in=61 -> bias=%d inv=%d", dut.bias_out, dut.inv_out);
            _finish;
        }
    }
}
```
:::

<StudioLink target="ed11-ch03-gen" edition="1.1" title="Modern NSX Ch 3-A: GenericPipeDemo (SMT Proof PROVED)" top="GenericPipeDemo" autorun="verify" expect-verify="PROVED" label="▶ Verify Safety Proof in Web Studio" />

<StudioLink target="ed11-ch03-gen" edition="1.1" title="Modern NSX Ch 3-B: GenericPipeDemo (4-State Simulation)" top="GenericPipeDemo" autorun="sim" label="▶ Run Generic Pipeline Waveform in Web Studio" />

## 4. Multi-Package Design with `pub` and `import`

In multi-package builds, top-level declarations belong to their package namespace (`package.name` in `nsx.toml`). Mark exported symbols with **`pub`** and bring them into downstream files with **`import pkg::{Sym1, Sym2};`** (or `import pkg::Sym;` / `import pkg::*;`). Accessing a non-`pub` symbol across packages fails with `E4038`.

<!-- nsx-doc-test: edition=1.1 group=ed11-ch03-pkg path=color_pkg/nsx.toml -->
```toml
[package]
name = "color_pkg"
version = "0.1.0"
edition = "1.1"

[build]
sources = ["src/lib.nsx"]
```

<!-- nsx-doc-test: edition=1.1 group=ed11-ch03-pkg path=color_pkg/src/lib.nsx -->
```nsx
// SPDX-License-Identifier: Apache-2.0
pub struct Pixel<const W = 4> {
    bit<W> r;
    bit<W> g;
    bit<W> b;
};

pub const func make_gray<const W>(bit<W> lv) : Pixel<W> {
    return Pixel::<W> { r = lv, g = lv, b = lv };
}
```

<!-- nsx-doc-test: edition=1.1 group=ed11-ch03-pkg path=nsx.toml -->
```toml
[package]
name = "led_app"
version = "0.1.0"
edition = "1.1"

[build]
sources = ["src/main.nsx"]
top = "GrayLamp"

[dependencies]
color_pkg = { path = "color_pkg" }
```

<!-- nsx-doc-test: edition=1.1 group=ed11-ch03-pkg path=src/main.nsx top=GrayLamp verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
import color_pkg::{Pixel, make_gray};

declare GrayLamp {
    input bit<4> level;
    output Pixel<4> px_out;
}

module GrayLamp {
    px_out = make_gray::<4>(level);
}
```

## 5. Pure NSL Lowering (`--emit-nsl`) and Equivalence Proofs

Every valid Modern NSX circuit can be lowered to **pure NSL** preserving cycle-by-cycle observable behavior (`NSX-8.5-001`):

```sh
# Emit both SystemVerilog and pure NSL (target/<package.name>.nsl) for a project
nsx build --emit-nsl

# Emit pure NSL from a standalone file and prove equivalence with k-induction
nsxc --edition 1.1 --top GenericPipeDemo --emit-nsl GenericPipeDemo.nsl src/GenericPipeDemo.nsx
nsx lec --edition 1.1 --rhs-edition 1.0 --rhs-compat nsl --prove src/GenericPipeDemo.nsx GenericPipeDemo.nsl
```

You have completed all 3 chapters of the **Modern NSX** tutorial! For a complete Classic NSX vs. Modern NSX comparison matrix and syntax rules, see **[Reference Chapter 10: Modern NSX Language Extensions](../../reference/09-modern-nsx.md)**, and for the diagnostic catalog see **[Reference Chapter 9: Diagnostic & Error Codes](../../reference/08-diagnostics-and-error-codes.md)**.
