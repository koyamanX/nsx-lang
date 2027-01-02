<!-- SPDX-License-Identifier: Apache-2.0 -->
# 第1章：清晰编写指令译码与 ALU（`enum`、`match` 与 `const func`）

制作 CPU 的第一步，是从一串 32 位 0 和 1（机器码指令）中读出“这是什么指令、要读哪两个寄存器、内置的常数是多少”，并算出结果。

`chibiV` 之所以只用约 1,300 行代码却格外易读，关键在于将 **所有无状态的指令译码与运算规则都集中到 `src/isa.nsx` 的定宽 `enum` 与纯组合 `const func` 中**。

## 1. 如何读懂一条 32 位 RISC-V 指令

32 位 RISC-V 的每条指令都固定为 32 比特，不同位置有固定含义：

- **`insn[6:0]`（`opcode`）**：指令大类（寄存器运算、立即数运算、条件分支、访存读写等）
- **`insn[11:7]`（`rd`）**：写入结果的目标寄存器编号（`0`〜`31`）
- **`insn[19:15]`（`rs1`）与 `insn[24:20]`（`rs2`）**：参与运算的两个源寄存器编号
- **`insn[14:12]`（`funct3`）**：同一大类中的具体操作（加减、异或、移位、比较等）
- **其余位（立即数 / immediate）**：直接嵌在指令里的常数（例如 `addi x3, x3, -1` 中的 `-1` 或分支偏移量）

若在电路各处散落 `7'b0110011`、`3'b100` 等魔数会非常难读。在现代 NSX 中，只需定义带位宽的 `enum` 并通过 `Opcode'(insn[6:0])` 显式转型，既能由编译器检查位宽，又让代码像文档一样清晰：

| `enum` 类型 | 底层位宽 | 对应指令字段 |
| --- | --- | --- |
| `Opcode` | `bit<7>` | `insn[6:0]`（`OPIMM`, `OP`, `BRANCH`, `LOAD`, `STORE`, `LUI`, `AUIPC`, `JAL`, `JALR`, `AMO` 等） |
| `AluOp` | `bit<3>` | 运算种类 `funct3`（`ADD_SUB`, `SLL`, `SLT`, `SLTU`, `XOR`, `SR`, `OR`, `AND`） |
| `BranchOp` | `bit<3>` | 条件分支 `funct3`（`BEQ`, `BNE`, `BLT`, `BGE`, `BLTU`, `BGEU`） |
| `LoadOp` / `MemSize` | `bit<3>` / `bit<2>` | 加载种类（`LB`〜`LHU`）与访存宽度（1 字节 `BYTE`、2 字节 `HALF`、4 字节 `WORD`） |

## 2. 现代 NSX 让 ISA 逻辑保持清爽的 4 个要点

`src/isa.nsx` 中的每个 `const func` 都不消耗时钟周期，会直接展开为纯组合逻辑：

1. **拼接立即数与符号扩展 `32#(...)`（`imm_eval`）**：
   - RISC-V 为了让 `rd`/`rs1`/`rs2` 位置保持固定，不同格式指令的立即数位略有拆分。用 `match (op)` 拼接 `{ ... }` 后，加上 **符号扩展转型 `32#(...)`** 即可让 `-1` 等负数自动用符号位填满高 32 位（无符号补零则用 `32'(...)`）。
2. **紧凑的 ALU 与分支比较（`alu_eval`、`branch_eval`）**：
   - `ADD` 与 `SUB` 复用同一个 32 位加法器（`lhs + (if (alt_op) (~rhs) else rhs) + 32'(alt_op)`）。
   - 右移将高 32 位补齐符号位拼成 64 位再右移，一行统一逻辑右移（`SRL`）与算术右移（`SRA`）。
   - `slt_signed` 通过翻转最高位符号位，让单个无符号比较器同时服务 ALU 与分支指令。
3. **1 字节 / 2 字节访存通道对齐（`load_extract`、`store_align`、`store_strb`）**：
   - 32 位总线一次传输 4 个字节。只写 1 字节（`sb`）时，用 `4{ wdata[7:0] }` 把该字节复制到 4 个通道，再配合 4 位字节掩码 `store_strb`（如 `4'b0010`）即可优雅完成。
4. **先于 CPU 主体独立验证**：
   - 纯组合函数不含状态寄存器，可以在编写完整流水线之前单独完成单元测试与形式化证明。

## 3. 实战电路：独立验证译码与 ALU（`Rv32IsaAlu`）

以下评估模块直接封装了 `chibiV/src/isa.nsx` 的 `imm_eval`、`slt_signed`、`alu_eval`、`branch_eval`、`load_extract`、`store_align` 与 `store_strb`，可在 Web Studio 中直观检验 `SRA`、`SRL`、`BLT`、`LB` 与 `SH` 的输出波形。

<!-- nsx-doc-test: edition=1.1 group=rv-ch01-isa path=src/Rv32IsaAlu.nsx top=Rv32IsaAlu verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
// 独立验证 chibiV src/isa.nsx 核心 enum 与纯组合 const func 的测试单元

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

::: details 配套测试平台（tests/TbRv32IsaAlu.nsx）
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

            // 3. BLT: -5 < 3 为真且 B 型立即数为 -16 (0xFE20_C8E3)
            dut.eval(32'hFE20_C8E3, 32'hFFFF_FFFB, 32'd3, 32'd0, 2'd0);
            _delay(1);
            if ((dut.imm_out != 32'hFFFF_FFF0) | (dut.br_taken != 1'b1)) {
                _stop("BLT / B-imm mismatch");
            }

            // 4. LB（符号扩展）: byte_ofs=1, word=0x1234_80AB -> 0xFFFF_FF80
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

<StudioLink target="rv-ch01-isa" edition="1.1" title="RISC-V 第1章-A: Rv32IsaAlu（SMT 形式化证明 PROVED）" top="Rv32IsaAlu" autorun="verify" expect-verify="PROVED" label="▶ 在 Web Studio 中验证 SMT 安全性证明" />

<StudioLink target="rv-ch01-isa" edition="1.1" title="RISC-V 第1章-B: Rv32IsaAlu（译码与 ALU 波形）" top="Rv32IsaAlu" autorun="sim" label="▶ 在 Web Studio 中查看 ALU 与译码波形" />

[下一章](./02-proc-pipeline.md)将讲解驱动这些纯组合函数的 `Rv32Core` `proc` 接力流水线以及参数化 M 扩展除法器 `IntDiv<W>`。
