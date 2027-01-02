<!-- SPDX-License-Identifier: Apache-2.0 -->
# Chapter 0: Building a RISC-V CPU in NSX & Minimal Core (chibiV)

In this track, we use **[chibiV](https://github.com/nsx-lang/chibiV)** (Apache-2.0 licensed) — a practical Linux-capable RISC-V SoC written in Modern NSX — to see how NSX makes building a RISC-V CPU simple, readable, and provably bug-free across 5 hands-on chapters.

## 1. What Does a CPU Actually Do? Why NSX Makes It Easy

A CPU may sound intimidating, yet at its core it simply **fetches one 32-bit instruction from memory at a time and repeats 5 straightforward steps**:

1. **Fetch**: Read the 32-bit instruction stored at the current **Program Counter (`PC`)** address.
2. **Decode**: Inspect the instruction bits to see what operation it asks for (add, branch, memory store, etc.) and extract any embedded constant (**immediate**).
3. **Register Read**: Read up to two input numbers from the CPU's 32 fast internal scratchpad slots — the **general-purpose registers (`x0`–`x31`, where `x0` is always `0`)**.
4. **Execute**: Compute the arithmetic/comparison result or calculate the next jump address.
5. **Write-Back**: Save the result into the destination register and pass the next `PC` back to step 1.

<ChibiVDiagram kind="pipeline" />

In traditional HDLs like Verilog, you end up hand-wiring `valid` / `stall` / `flush` flags across every stage and repeating raw bit slices until control logic turns into spaghetti. Modern NSX cleans up the hardest parts of CPU design directly in the language:

- **Name your bitfields (`enum`, `match`, `const func`)**: Opcodes and ALU operations become typed enums instead of cryptic binary constants.
- **Pass the baton between stages (`proc`)**: Calling `exec_stage(data)` latches the next stage's registers and automatically finishes the current stage in one line — no manual `valid`-bit bookkeeping.
- **Prove simultaneous-write bugs impossible (`nsx verify --prove`)**: Catch accidental multi-writer conflicts on registers mathematically in under a second, with zero testbench lines required.

## 2. The Goal of This Track: A Linux-Capable RISC-V SoC (`chibiV`)

Following this exact style all the way through builds `chibiV` — a complete RISC-V SoC in **~1,300 lines of Modern NSX** that boots unmodified Linux 5.11 on Verilator and is formally proved conflict-free (`PROVED`).

<ChibiVDiagram kind="soc" />

| Metric | Specification |
| --- | --- |
| RTL size (`src/*.nsx`) | ~1,300 non-blank lines (4 source files) |
| ISA & Privilege | `RV32IMA_Zicsr_Zifencei`, `Sv32` virtual memory MMU, `M / S / U` modes |
| Lint & SMT Formal Proof | `nsx lint --deny-warnings` 0 warnings, `nsx verify --prove` **PROVED** (1,035 properties) |
| Linux Bring-up (Verilator) | Unmodified OpenSBI + Linux 5.11 + static BusyBox `/bin/sh` |

### Source Layout & Memory Map

| File | Responsibility | Covered In |
| --- | --- | --- |
| `src/isa.nsx` | Instruction opcodes (`enum`), stage handoff `struct`s, pure ALU/decode functions (`const func`) | Chapters 1 & 3 |
| `src/div32.nsx` | Multi-cycle integer divider/remainder `IntDiv<const W = 32>` | Chapter 2 |
| `src/cpu.nsx` | `Rv32Core` (`proc` relay pipeline, 32-register file, virtual memory walker, `alt` aggregation) | Chapters 2 & 3 |
| `src/soc.nsx` | Timer (`Clint`), serial console (`Uart8250`), and top-level `ChibiVSoc` | Chapter 4 |

| Address Range | Size | Device | Purpose |
| --- | --- | --- | --- |
| `0x8000_0000` - `0x83FF_FFFF` | 64 MiB | External RAM (`ram_*`) | Program & data memory (execution starts at `0x8000_0000`) |
| `0x1000_0000` - `0x100F_FFFF` | 1 MiB | `Uart8250` (Serial) | Console text output & keyboard input |
| `0x1100_0000` - `0x110F_FFFF` | 1 MiB | `Clint` (Timer) | 64-bit wall-clock counter & periodic timer IRQ for OS scheduling |
| `0x1110_0000` - `0x111F_FFFF` | 1 MiB | `syscon` (Power) | Write `0x5555` for clean poweroff, `0x7777` for reboot |

> [!NOTE]
> **Repository & FPGA Deployment Note**: [nsx-lang/chibiV](https://github.com/nsx-lang/chibiV) is actively maintained in its own repository. While `ChibiVSoc`'s CPU core and peripherals are synthesizable RTL, its 64 MiB main memory (`ram_*`) is exposed as external ports. Verilator Linux simulation attaches a C++ RAM model; **running Linux on a physical FPGA board additionally requires an external SDRAM / DDR memory controller, a serial UART physical-layer transceiver, and a board pin wrapper** (small bare-metal programs can run directly on internal FPGA Block RAM).

## 3. Run a Minimal RISC-V CPU in Your Browser (`MiniRv32`)

Before exploring full `chibiV`, let's run `MiniRv32` — a ~160-line CPU distilled to the 5 steps above and just 4 instruction families:

- **`OPIMM` (e.g., `addi x3, x0, 6`)**: Add a small constant to a register.
- **`OP` (e.g., `add x4, x1, x2`)**: Add two registers together.
- **`BRANCH` (e.g., `bne x3, x0, -16`)**: Jump backward if two registers differ (forming a loop).
- **`STORE` (e.g., `sw x2, 0(x0)`)**: Emit the finished result to the `mmio_write` output port.

Its embedded 9-instruction ROM loops 6 times to compute Fibonacci `F(7) = 13` and emits `13`. Notice how each stage simply calls the next `proc` to keep the CPU running cleanly.

<!-- nsx-doc-test: edition=1.1 group=rv-ch00-mini path=src/MiniRv32.nsx top=MiniRv32 verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
// Minimal RV32I core following chibiV's proc relay pattern (computes F(7) = 13 from embedded ROM)

enum Opcode: bit<7> {
    OPIMM = 7'b0010011,
    OP = 7'b0110011,
    BRANCH = 7'b1100011,
    STORE = 7'b0100011
}

enum AluOp: bit<3> {
    ADD_SUB = 3'b000,
    XOR = 3'b100,
    OR = 3'b110,
    AND = 3'b111
}

const bit<5> REG_ZERO = 5'd0;

struct ExReg {
    insn[32];
    imm[32];
    rs1[32];
    rs2[32];
};

const func imm_eval(Opcode op, bit<32> insn): bit<32> {
    return match (op) {
        Opcode::BRANCH: 32#({ insn[31], insn[7], insn[30 : 25], insn[11 : 8], 1'b0 }),
        Opcode::STORE: 32#({ insn[31 : 25], insn[11 : 7] }),
        _: 32#(insn[31 : 20])
    };
}

const func alu_eval(bit<3> funct3, bit alt_op, bit<32> lhs, bit<32> rhs): bit<32> {
    return match (AluOp'(funct3)) {
        AluOp::ADD_SUB: lhs + (if (alt_op)(~rhs) else rhs) + 32'(alt_op),
        AluOp::XOR: lhs ^ rhs,
        AluOp::OR: lhs | rhs,
        AluOp::AND: lhs & rhs,
        _: 32'd0
    };
}

// Embedded RV32I program ROM (computes Fibonacci F(7) = 13 and stores via sw x2, 0(x0))
const func rom_word(bit<4> idx): bit<32> {
    return match (idx) {
        4'd0: 32'h0000_0093, // addi x1, x0, 0   (a = 0)
        4'd1: 32'h0010_0113, // addi x2, x0, 1   (b = 1)
        4'd2: 32'h0060_0193, // addi x3, x0, 6   (cnt = 6)
        4'd3: 32'h0020_8233, // loop: add x4, x1, x2
        4'd4: 32'h0001_0093, // addi x1, x2, 0   (a = b)
        4'd5: 32'h0002_0113, // addi x2, x4, 0   (b = a + b)
        4'd6: 32'hFFF1_8193, // addi x3, x3, -1  (cnt--)
        4'd7: 32'hFE01_98E3, // bne  x3, x0, -16 (goto loop)
        4'd8: 32'h0020_2023, // sw   x2, 0(x0)   (emit 13)
        _: 32'h0000_0063     // beq  x0, x0, 0   (halt)
    };
}

declare MiniRv32 {
    output mmio_addr[32];
    output mmio_wdata[32];
    output dbg_pc[32];
    func_out mmio_write(mmio_addr, mmio_wdata);
}

module MiniRv32 {
    // Dual-bank synchronous-read register file (same BRAM/LUTRAM pattern as chibiV)
    mem rf_a[32][32] = {
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0
    };
    mem rf_b[32][32] = {
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0
    };
    reg rf_rs1_raw[32] = 32'd0;
    reg rf_rs2_raw[32] = 32'd0;

    // Pipeline stage registers owned 1-to-1 by each proc_name
    reg booted = 1'b0;
    reg pc[32] = 32'd0;
    reg id_insn[32] = 32'd0;
    reg rr_insn[32] = 32'd0;
    reg rr_imm[32] = 32'd0;
    ExReg reg ex_reg = ExReg'(0);
    reg wb_rd[5] = 5'd0;
    reg wb_val[32] = 32'd0;
    reg wb_npc[32] = 32'd0;

    proc_name fetch_stage(pc);
    proc_name decode_stage(id_insn);
    proc_name reg_stage(rr_insn, rr_imm);
    proc_name exec_stage(ex_reg);
    proc_name wb_stage(wb_rd, wb_val, wb_npc);

    wire pc_plus4[32];
    pc_plus4 = pc + 32'd4;
    dbg_pc = pc;
    rf_rs1_raw := rf_a[id_insn[19 : 15]];
    rf_rs2_raw := rf_b[id_insn[24 : 20]];

    if ((~booted) & (~(fetch_stage | decode_stage | reg_stage | exec_stage | wb_stage))) {
        booted := 1'b1;
        fetch_stage(32'd0);
    }

    proc fetch_stage {
        decode_stage(rom_word(pc[5 : 2]));
    }

    proc decode_stage {
        reg_stage(id_insn, imm_eval(Opcode'(id_insn[6 : 0]), id_insn));
    }

    proc reg_stage {
        wire rs1_v[32];
        wire rs2_v[32];
        rs1_v = if (rr_insn[19 : 15] == REG_ZERO) 32'd0 else rf_rs1_raw;
        rs2_v = if (rr_insn[24 : 20] == REG_ZERO) 32'd0 else rf_rs2_raw;
        exec_stage(ExReg {
            insn = rr_insn,
            imm = rr_imm,
            rs1 = rs1_v,
            rs2 = rs2_v
        });
    }

    proc exec_stage {
        Opcode wire ex_op;
        wire ex_rd[5];
        wire f3[3];
        wire alu_rhs[32];
        wire alu_alt;
        wire alu_out[32];
        wire br_taken;

        ex_op = Opcode'(ex_reg.insn[6 : 0]);
        ex_rd = ex_reg.insn[11 : 7];
        f3 = ex_reg.insn[14 : 12];
        alu_rhs = if (ex_op == Opcode::OP) ex_reg.rs2 else ex_reg.imm;
        alu_alt = (ex_op == Opcode::OP) & ex_reg.insn[30];
        alu_out = alu_eval(f3, alu_alt, ex_reg.rs1, alu_rhs);
        br_taken = if (f3 == 3'b001)(ex_reg.rs1 != ex_reg.rs2) else(ex_reg.rs1 == ex_reg.rs2);

        match (ex_op) {
            Opcode::OPIMM | Opcode::OP: wb_stage(ex_rd, alu_out, pc_plus4),
            Opcode::BRANCH: wb_stage(REG_ZERO, 32'd0, if (br_taken)(pc + ex_reg.imm) else pc_plus4),
            Opcode::STORE: {
                mmio_write(ex_reg.rs1 + ex_reg.imm, ex_reg.rs2);
                wb_stage(REG_ZERO, 32'd0, pc_plus4);
            }
            _: wb_stage(REG_ZERO, 32'd0, pc_plus4),
        }
    }

    proc wb_stage {
        if (wb_rd != REG_ZERO) {
            rf_a[wb_rd] := wb_val;
            rf_b[wb_rd] := wb_val;
        }
        fetch_stage(wb_npc);
    }
}
```

::: details Bundled Testbench (tests/TbMiniRv32.nsx)
<!-- nsx-doc-test: edition=1.1 group=rv-ch00-mini path=tests/TbMiniRv32.nsx -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare TbMiniRv32 simulation {}

module TbMiniRv32 {
    MiniRv32 dut;
    reg cyc[10] = 10'd0;
    reg done_r = 1'b0;

    cyc := cyc + 10'd1;

    if (dut.mmio_write & (~done_r)) {
        done_r := 1'b1;
        _display("MiniRv32 MMIO write: addr=0x%x data=%d (cycle %d)",
            dut.mmio_addr, dut.mmio_wdata, cyc);
        if ((dut.mmio_addr != 32'd0) | (dut.mmio_wdata != 32'd13)) {
            _stop("unexpected MiniRv32 result");
        }
        _finish();
    } else if ((~done_r) & (cyc == 10'd400)) {
        _stop("MiniRv32 timeout at pc=0x%x", dut.dbg_pc);
    }
}
```
:::

<StudioLink target="rv-ch00-mini" edition="1.1" title="RISC-V Ch.0-A: MiniRv32 (SMT Formal Proof PROVED)" top="MiniRv32" autorun="verify" expect-verify="PROVED" label="▶ Verify SMT Safety Proof in Web Studio" />

<StudioLink target="rv-ch00-mini" edition="1.1" title="RISC-V Ch.0-B: MiniRv32 (Fibonacci F(7)=13 Waveform)" top="MiniRv32" autorun="sim" label="▶ Run RV32I Simulation Waveform in Web Studio" />

## 4. Track Roadmap

1. **[Chapter 1: Clean Instruction Decode & ALU](./01-isa-and-alu.md)** — Reading 32-bit machine instructions and writing ALU, branches, and byte/halfword memory alignment cleanly with `enum`, `match`, and `const func`.
2. **[Chapter 2: Baton-Relay CPU Pipeline & Divider](./02-proc-pipeline.md)** — Unifying 1-cycle adds and 32-cycle divides via `proc` relays and `.invoke(...)`, plus `IntDiv<W>`.
3. **[Chapter 3: Privilege Modes, Conflict-Free `alt` & Virtual Memory MMU](./03-priv-csr-and-sv32-mmu.md)** — Adding OS protection rings, interrupts, and 2-level address translation safely with `alt` and FSMs inside `proc`.
4. **[Chapter 4: Complete SoC, Formal Proof & Linux Boot](./04-soc-verification-and-linux.md)** — Wiring Timer and UART via control-port callbacks, running the full 1,035-property proof, and booting Linux 5.11 on Verilator.
