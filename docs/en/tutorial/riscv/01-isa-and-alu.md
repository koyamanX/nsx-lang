<!-- SPDX-License-Identifier: Apache-2.0 -->
# Chapter 1: Clean Instruction Decode & ALU (`enum`, `match` & `const func`)

The first job of any CPU is turning a 32-bit chunk of 0s and 1s (a machine instruction) into answers: *"Which operation is this? Which registers do I read? What constant is embedded inside?"* — and computing the result.

`chibiV` stays compact (~1,300 lines) and remarkably readable because **every stateless decoding and arithmetic rule lives in `src/isa.nsx` as typed `enum`s and pure `const func` helpers**.

## 1. How to Read a 32-Bit RISC-V Instruction

Every 32-bit RISC-V instruction has a fixed 32-bit length with consistent bit positions:

- **`insn[6:0]` (`opcode`)**: The instruction family (register math, immediate math, branch, load, store).
- **`insn[11:7]` (`rd`)**: Destination register number (`0`–`31`).
- **`insn[19:15]` (`rs1`) & `insn[24:20]` (`rs2`)**: The two source register numbers.
- **`insn[14:12]` (`funct3`)**: The specific operation inside that family (add, XOR, shift, compare, etc.).
- **Remaining bits (immediate)**: A constant embedded directly inside the instruction (such as `-1` in `addi x3, x3, -1` or a branch offset).

Sprinkling raw bit patterns like `7'b0110011` or `3'b100` everywhere makes RTL painful to read. In Modern NSX, defining width-typed `enum`s and casting with `Opcode'(insn[6:0])` lets the compiler check bit widths while keeping your code self-documenting:

| `enum` Type | Backing Width | Instruction Field |
| --- | --- | --- |
| `Opcode` | `bit<7>` | `insn[6:0]` (`OPIMM`, `OP`, `BRANCH`, `LOAD`, `STORE`, `LUI`, `AUIPC`, `JAL`, `JALR`, `AMO`, etc.) |
| `AluOp` | `bit<3>` | Arithmetic `funct3` (`ADD_SUB`, `SLL`, `SLT`, `SLTU`, `XOR`, `SR`, `OR`, `AND`) |
| `BranchOp` | `bit<3>` | Branch `funct3` (`BEQ`, `BNE`, `BLT`, `BGE`, `BLTU`, `BGEU`) |
| `LoadOp` / `MemSize` | `bit<3>` / `bit<2>` | Load kind (`LB`..`LHU`) and access width (`BYTE` 1B, `HALF` 2B, `WORD` 4B) |

## 2. Four Ways Modern NSX Keeps ISA Logic Clean

Every `const func` in `src/isa.nsx` compiles down to zero-cycle combinational logic:

1. **Assembling immediates & sign extension `32#(...)` (`imm_eval`)**:
   - Because RISC-V keeps `rd`/`rs1`/`rs2` in fixed positions across formats, immediate bits are split slightly across the word. `match (op)` concatenates `{ ... }` for each format and applies **`32#(...)`** (sign extension) so negative numbers like `-1` fill upper bits with `1`s cleanly (while `32'(...)` zero-extends).
2. **Compact ALU & branch comparison (`alu_eval` & `branch_eval`)**:
   - `ADD` and `SUB` share a single 32-bit adder (`lhs + (if (alt_op) (~rhs) else rhs) + 32'(alt_op)`).
   - Right shifts (`SRL` / `SRA`) unify logical and arithmetic shifting by prepending 32 sign bits into a 64-bit value before shifting.
   - Signed less-than (`slt_signed`) flips only the sign bit so one comparator handles both ALU `SLT` and branch `BLT`/`BGE`.
3. **1-byte & 2-byte memory alignment (`load_extract`, `store_align`, `store_strb`)**:
   - A 32-bit memory bus moves 4 bytes at a time. To write a single byte (`sb`), `4{ wdata[7:0] }` replicates that byte across all 4 lanes and pairs it with a 4-bit lane mask (`store_strb`, e.g., `4'b0010`).
4. **Testable in isolation before building the CPU core**:
   - Because these helpers hold no registers, you can unit-test and formally prove instruction decoding and arithmetic on their own first.

## 3. Hands-On Circuit: Unit-Testing Decode & ALU (`Rv32IsaAlu`)

Below is a standalone evaluation harness wrapping `chibiV/src/isa.nsx`'s `imm_eval`, `slt_signed`, `alu_eval`, `branch_eval`, `load_extract`, `store_align`, and `store_strb`. Open it in Web Studio to inspect `SRA`, `SRL`, signed `BLT`, sign-extended `LB`, and halfword `SH` byte masks.

<!-- nsx-doc-test: edition=1.1 group=rv-ch01-isa path=src/Rv32IsaAlu.nsx top=Rv32IsaAlu verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
// Standalone evaluation harness for chibiV src/isa.nsx enums and pure const func helpers

enum Opcode: bit<7> {
    LUI = 7'b0110111,
    AUIPC = 7'b0010111,
    JAL = 7'b1101111,
    JALR = 7'b1100111,
    BRANCH = 7'b1100011,
    LOAD = 7'b0000011,
    STORE = 7'b0100011,
    OPIMM = 7'b0010011,
    OP = 7'b0110011,
    AMO = 7'b0101111
}

enum AluOp: bit<3> {
    ADD_SUB = 3'b000,
    SLL = 3'b001,
    SLT = 3'b010,
    SLTU = 3'b011,
    XOR = 3'b100,
    SR = 3'b101,
    OR = 3'b110,
    AND = 3'b111
}

enum BranchOp: bit<3> {
    BEQ = 3'b000,
    BNE = 3'b001,
    BLT = 3'b100,
    BGE = 3'b101,
    BLTU = 3'b110,
    BGEU = 3'b111
}

enum LoadOp: bit<3> {
    LB = 3'b000,
    LH = 3'b001,
    LW = 3'b010,
    LBU = 3'b100,
    LHU = 3'b101
}

enum MemSize: bit<2> {
    BYTE = 2'b00,
    HALF = 2'b01,
    WORD = 2'b10
}

const bit<4> WSTRB_WORD = 4'b1111;
const bit<4> WSTRB_NONE = 4'b0000;

const func imm_eval(Opcode op, bit<32> insn): bit<32> {
    return match (op) {
        Opcode::LUI | Opcode::AUIPC: {
            insn[31 : 12], 12'd0
        },
        Opcode::JAL: 32#({ insn[31], insn[19 : 12], insn[20], insn[30 : 21], 1'b0 }),
        Opcode::BRANCH: 32#({ insn[31], insn[7], insn[30 : 25], insn[11 : 8], 1'b0 }),
        Opcode::STORE: 32#({ insn[31 : 25], insn[11 : 7] }),
        Opcode::AMO: 32'd0,
        _: 32#(insn[31 : 20])
    };
}

const func slt_signed(bit<32> lhs, bit<32> rhs): bit {
    return ({~lhs[31], lhs[30 : 0] } < {~rhs[31], rhs[30 : 0] });
}

const func alu_eval(bit<3> funct3, bit alt_op, bit<32> lhs, bit<32> rhs): bit<32> {
    bit<5> variable shamt = rhs[4 : 0];
    bit<64> variable shr_ext = 64'({ if (alt_op & lhs[31]) 32'hFFFF_FFFF else 32'd0,
        lhs }) >> shamt;
    return match (AluOp'(funct3)) {
        AluOp::ADD_SUB: lhs + (if (alt_op)(~rhs) else rhs) + 32'(alt_op),
        AluOp::SLL: lhs << shamt,
        AluOp::SLT: 32'(slt_signed(lhs, rhs)),
        AluOp::SLTU: 32'(lhs < rhs),
        AluOp::XOR: lhs ^ rhs,
        AluOp::SR: shr_ext[31 : 0],
        AluOp::OR: lhs | rhs,
        AluOp::AND: lhs & rhs,
        _: 32'd0
    };
}

const func branch_eval(bit<3> funct3, bit<32> lhs, bit<32> rhs): bit {
    return match (BranchOp'(funct3)) {
        BranchOp::BEQ: lhs == rhs,
        BranchOp::BNE: lhs != rhs,
        BranchOp::BLT: slt_signed(lhs, rhs),
        BranchOp::BGE: ~slt_signed(lhs, rhs),
        BranchOp::BLTU: lhs < rhs,
        BranchOp::BGEU: ~(lhs < rhs),
        _: 1'b0
    };
}

const func load_extract(bit<3> funct3, bit<2> byte_ofs, bit<32> word): bit<32> {
    bit<32> variable shifted = word >> { 27'd0, byte_ofs, 3'b000 };
    return match (LoadOp'(funct3)) {
        LoadOp::LB: 32#(shifted[7 : 0]),
        LoadOp::LH: 32#(shifted[15 : 0]),
        LoadOp::LW: word,
        LoadOp::LBU: 32'(shifted[7 : 0]),
        LoadOp::LHU: 32'(shifted[15 : 0]),
        _: word
    };
}

const func store_align(bit<3> funct3, bit<32> wdata): bit<32> {
    return match (MemSize'(funct3[1 : 0])) {
        MemSize::BYTE: 4{ wdata[7 : 0] },
        MemSize::HALF: 2{ wdata[15 : 0] },
        _: wdata
    };
}

const func store_strb(bit<3> funct3, bit<2> byte_ofs): bit<4> {
    return match (MemSize'(funct3[1 : 0])) {
        MemSize::BYTE: 4'b0001 << byte_ofs,
        MemSize::HALF: if (byte_ofs[1]) 4'b1100 else 4'b0011,
        MemSize::WORD: WSTRB_WORD,
        _: WSTRB_NONE
    };
}

declare Rv32IsaAlu {
    input insn[32];
    input rs1[32];
    input rs2[32];
    input mem_word[32];
    input byte_ofs[2];
    output imm_out[32];
    output alu_out[32];
    output br_taken;
    output load_out[32];
    output store_data[32];
    output store_mask[4];
    func_in eval(insn, rs1, rs2, mem_word, byte_ofs);
}

module Rv32IsaAlu {
    reg imm_r[32] = 32'd0;
    reg alu_r[32] = 32'd0;
    reg br_r = 1'b0;
    reg load_r[32] = 32'd0;
    reg sdata_r[32] = 32'd0;
    reg smask_r[4] = 4'd0;

    imm_out = imm_r;
    alu_out = alu_r;
    br_taken = br_r;
    load_out = load_r;
    store_data = sdata_r;
    store_mask = smask_r;

    func eval {
        Opcode wire op;
        wire f3[3];
        wire imm_v[32];
        wire alu_rhs[32];
        wire alu_alt;

        op = Opcode'(insn[6 : 0]);
        f3 = insn[14 : 12];
        imm_v = imm_eval(op, insn);
        alu_rhs = if (op == Opcode::OP) rs2 else imm_v;
        alu_alt = insn[30] & ((op == Opcode::OP) | (AluOp'(f3) == AluOp::SR));

        imm_r := imm_v;
        alu_r := alu_eval(f3, alu_alt, rs1, alu_rhs);
        br_r := branch_eval(f3, rs1, rs2);
        load_r := load_extract(f3, byte_ofs, mem_word);
        sdata_r := store_align(f3, rs2);
        smask_r := store_strb(f3, byte_ofs);
    }
}
```

::: details Bundled Testbench (tests/TbRv32IsaAlu.nsx)
<!-- nsx-doc-test: edition=1.1 group=rv-ch01-isa path=tests/TbRv32IsaAlu.nsx -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare TbRv32IsaAlu simulation {}

module TbRv32IsaAlu {
    Rv32IsaAlu dut;

    _init {
        seq {
            // 1. SRA: 0x8000_0010 >>> 4 == 0xF800_0001
            //    insn = sra x3, x1, x2 (0x4020_D1B3)
            dut.eval(32'h4020_D1B3, 32'h8000_0010, 32'd4, 32'd0, 2'd0);
            _delay(1);
            if (dut.alu_out != 32'hF800_0001) _stop("SRA mismatch: 0x%x", dut.alu_out);

            // 2. SRL: 0x8000_0010 >> 4 == 0x0800_0001 (0x0020_D1B3)
            dut.eval(32'h0020_D1B3, 32'h8000_0010, 32'd4, 32'd0, 2'd0);
            _delay(1);
            if (dut.alu_out != 32'h0800_0001) _stop("SRL mismatch: 0x%x", dut.alu_out);

            // 3. BLT: -5 < 3 is true with B-type imm -16 (0xFE20_C8E3)
            dut.eval(32'hFE20_C8E3, 32'hFFFF_FFFB, 32'd3, 32'd0, 2'd0);
            _delay(1);
            if ((dut.imm_out != 32'hFFFF_FFF0) | (dut.br_taken != 1'b1)) {
                _stop("BLT / B-imm mismatch");
            }

            // 4. LB (sign-extended) at byte_ofs=1 from 0x1234_80AB -> 0xFFFF_FF80
            dut.eval(32'h0000_0083, 32'd0, 32'd0, 32'h1234_80AB, 2'd1);
            _delay(1);
            if (dut.load_out != 32'hFFFF_FF80) _stop("LB sign-ext mismatch: 0x%x", dut.load_out);

            // 5. SH at byte_ofs=2: store_data = 0xBEEF_BEEF, store_mask = 4'b1100
            dut.eval(32'h0020_9223, 32'd0, 32'h0000_BEEF, 32'd0, 2'd2);
            _delay(1);
            if ((dut.imm_out != 32'd4) | (dut.store_data != 32'hBEEF_BEEF) |
                (dut.store_mask != 4'b1100)) {
                _stop("SH align/strb mismatch");
            }

            _display("TbRv32IsaAlu PASS");
            _finish();
        }
    }
}
```
:::

<StudioLink target="rv-ch01-isa" edition="1.1" title="RISC-V Ch.1-A: Rv32IsaAlu (SMT Formal Proof PROVED)" top="Rv32IsaAlu" autorun="verify" expect-verify="PROVED" label="▶ Verify SMT Safety Proof in Web Studio" />

<StudioLink target="rv-ch01-isa" edition="1.1" title="RISC-V Ch.1-B: Rv32IsaAlu (Decode & ALU Waveform)" top="Rv32IsaAlu" autorun="sim" label="▶ Run Decode & ALU Waveform in Web Studio" />

In [the next chapter](./02-proc-pipeline.md), we examine how `Rv32Core` orchestrates these pure functions via a `proc` relay pipeline alongside the parameterized M-extension divider `IntDiv<W>`.
