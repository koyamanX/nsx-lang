<!-- SPDX-License-Identifier: Apache-2.0 -->
# 2. Internal Declarations, Storage, Structs & Hierarchy

This chapter covers `wire`, `reg` (with and without reset), `mem`, `struct`, `func_self`, `param_int` / `param_str`, and submodule hierarchy.

## Internal Wires (`wire`)

```text
wire flag;
wire bus[8];
```

- Same-cycle combinational signal nets.
- Keep module-level `wire` declarations limited to cross-block nets and `func_self` port bindings; declare single-block temporaries at the top of their enclosing `{ ... }` block.

## Registers (`reg`: With vs. Without Reset)

```text
reg counter[8] = 8'd0;   // Reset-initialized on p_reset
reg pipe_data[8];        // Uninitialized datapath register (no reset wiring)
```

- Initializers must be integer constant expressions or bit literals, not width-cast expressions (`E4010`).
- Omitting the initializer creates a reset-free datapath register, reducing reset fanout and area for pipeline stages.

## Memories (`mem`)

```text
mem ram[256][32];                                  // Depth 256 x 32-bit
mem bits[16];                                      // Default 1-bit word width
mem gain_lut[4][6] = { 6'd1, 6'd2, 6'd4, 6'd8 };   // Initialized ROM / LUT
```

- **Read**: `gain_lut[idx]` reads combinationally within the cycle (word slicing `gain_lut[idx][3 : 0]` is also supported).
- **Write**: `gain_lut[idx] := wdata;` writes synchronously on the active clock edge.
- **Safety & Synthesis**: Slice address indices to an explicit `ADDR_W`-bit `wire` to prevent implicit truncation (`W5003`) and out-of-bounds access (`V6004`), and latch read data into a `reg` when targeting Block RAM.
- **Modern NSX Extensions (`bit<W>`, Generalized Arrays & Typed `mem`)**: Under `edition = "1.1"`, you can declare prefix-typed signals (`bit<8> wire bus;`, `bit<8> reg cnt = 8'd0;`), generalized arrays (`reg arr[N][W] = 0;` / `T reg arr[N] = 0;`) with runtime dynamic indexing `arr[idx]` / `arr[idx] := val;` (`NSX-8.7`), and composite memories `T mem ram[DEPTH];` (`NSX-8.6-003`).

## Packed Structs (`struct`)

```text
struct Packet {
    tag[2];
    payload[6];
};

Packet reg cur_pkt = { 2'd0, 6'd0 };   // Field-order brace initializer (or scalar 0)
Packet wire next_pkt;                  // Struct combinational net
Packet reg queue[4] = 0;               // Struct register array (edition = "1.1"; scalar init only)
```

- `struct` definitions require a trailing semicolon **`};`** (`EBNF-054`).
- Fields are packed MSB-to-LSB in declaration order and support both whole-struct transfers (`cur_pkt := next_pkt;`) and member access (`cur_pkt.tag`, `cur_pkt.tag := 2'd1;`).
- **Modern NSX First-Class `struct` & Named Literals**: Under `edition = "1.1"`, `struct` fields accept `bit<W>`, `enum`, and nested `struct`; structs work directly as module ports and support named literals `Packet { tag = 2'd1, payload = val }` (`E4001` for missing/duplicate fields, `E4033` for type/width mismatch).

## Intra-Module Control Ports (`func_self`)

```text
wire mix_a[6];
wire mix_b[6];
wire mix_y[6];
func_self mix_fn(mix_a, mix_b): mix_y;

func mix_fn {
    return mix_a + mix_b;
}
```

- Internal single-cycle functions and state-update triggers. Bound formal argument and return ports must be flat module-declared `wire`s (`NSX-1.3-019`; Modern NSX also supports `struct`-typed `wire`s such as `Packet wire arg;` and control port arrays `func_self f[N](arg): ret;`).

## Parameters (`param_int` / `param_str`) & Submodule Hierarchy

```text
declare ScaleCell {
    param_int BIAS = 1;
    input din[6];
    output dout[6];
}

ScaleCell u_default;            // Default BIAS = 1
ScaleCell u_scale(BIAS = 2);    // Named parameter override (positional ScaleCell u_scale(2); also valid)
ScaleCell lane[4];              // Instance array (lane[0]..lane[3], wired via generate)
```

- Drive child inputs via `u_scale.din = ...;`, read outputs via `u_scale.dout`, and invoke child `func_in` ports via `u_child.step(val)`. Under Modern NSX, modules, structs, enums, and `const func` also support monomorphized generics `<T, const N = 4, M : Proto>` and `: Proto` protocol conformance (`NSX-8.9`).

## Example: Structs, Memory, `func_self` & Hierarchy (`PacketStage`)

<!-- nsx-doc-test: id=ref01 top=PacketStage verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
struct Packet {
    tag[2];
    payload[6];
};

declare ScaleCell {
    param_int BIAS = 1;
    input din[6];
    output dout[6];
}

module ScaleCell {
    dout = din + 6'(BIAS);
}

declare PacketStage {
    input in_tag[2];
    input in_payload[6];
    input wr_lut;
    input lut_idx[2];
    input lut_wdata[6];
    func_in push(in_tag, in_payload);
    output out_tag[2];
    output out_payload[6];
    output tap_out[6];
}

module PacketStage {
    ScaleCell u_scale(BIAS = 2);
    Packet reg cur_pkt = { 2'd0, 6'd0 };
    reg raw_tap[6];
    mem gain_lut[4][6] = { 6'd1, 6'd2, 6'd4, 6'd8 };
    wire mix_a[6];
    wire mix_b[6];
    wire mix_y[6];
    func_self mix_fn(mix_a, mix_b): mix_y;

    func mix_fn {
        return mix_a + mix_b;
    }

    if (wr_lut) {
        gain_lut[lut_idx] := lut_wdata;
    }

    u_scale.din = in_payload;

    func push {
        Packet wire next_pkt;
        wire lut_val[6];
        lut_val = gain_lut[in_tag];
        next_pkt = { in_tag, mix_fn(u_scale.dout, lut_val) };
        cur_pkt := next_pkt;
        raw_tap := in_payload;
    }

    out_tag = cur_pkt.tag;
    out_payload = cur_pkt.payload;
    tap_out = raw_tap;
}
```

<StudioLink target="ref01" title="Ref 2: PacketStage (struct / reg / mem / func_self / hierarchy)" top="PacketStage" autorun="verify" />

### Generating a Block Diagram

```sh
nsx diagram --kind block --format svg --top PacketStage --output packet_stage.svg
```
