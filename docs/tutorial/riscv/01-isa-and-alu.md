<!-- SPDX-License-Identifier: Apache-2.0 -->
# 第1章：命令の解読と ALU をスッキリ書く（`enum`・`match`・`const func`）

CPU を作るとき最初にぶつかるのが、「32 ビットの 0 と 1 の塊（機械語命令）から『何の命令か』『どのレジスタを使うか』『いくつを足すか』を読み取って計算する」という処理です。

`chibiV` が約 1,300 行とコンパクトで読みやすい最大の理由は、**クロックや状態を持たない命令解読・計算ルールをすべて `src/isa.nsx` の `enum` と純粋関数 `const func` にまとめている** 点にあります。

## 1. 32 ビットの RISC-V 命令はどう読む？

RISC-V（32 ビット版）の命令はすべて **32 ビット固定長** で、ビット位置に決まった役割が割り当てられています：

- **`insn[6:0]`（`opcode`）**：命令の大分類（レジスタ演算か、定数演算か、条件分岐か、メモリ読み書きか）
- **`insn[11:7]`（`rd`）**：計算結果を書き込むレジスタ番号（`0`〜`31`）
- **`insn[19:15]`（`rs1`）・`insn[24:20]`（`rs2`）**：計算に使う入力レジスタ 2 本の番号
- **`insn[14:12]`（`funct3`）**：同じ大分類の中の細かい操作（足し算・XOR・シフト・大小比較など）
- **残りのビット（即値 / immediate）**：命令の中に直接埋め込まれた定数（例：`addi x3, x3, -1` の `-1` や分岐先の相対距離）

生のビット番号（`7'b0110011` や `3'b100`）を回路のあちこちに直書きするとすぐ読めなくなりますが、モダン NSX では **基底ビット幅付きの `enum`** を定義して `Opcode'(insn[6:0])` のように変換するだけで、コンパイラがビット幅を検査しながら読みやすく書けます。

| `enum` 型 | 基底幅 | 表す命令フィールド |
| --- | --- | --- |
| `Opcode` | `bit<7>` | `insn[6:0]`（`OPIMM`, `OP`, `BRANCH`, `LOAD`, `STORE`, `LUI`, `AUIPC`, `JAL`, `JALR`, `AMO` 等） |
| `AluOp` | `bit<3>` | 演算種別 `funct3`（`ADD_SUB`, `SLL`, `SLT`, `SLTU`, `XOR`, `SR`, `OR`, `AND`） |
| `BranchOp` | `bit<3>` | 条件分岐 `funct3`（`BEQ`, `BNE`, `BLT`, `BGE`, `BLTU`, `BGEU`） |
| `LoadOp` / `MemSize` | `bit<3>` / `bit<2>` | メモリ読み出し種別（`LB`〜`LHU`）およびアクセス幅（1 バイト `BYTE`・2 バイト `HALF`・4 バイト `WORD`） |

## 2. NSX で綺麗に書ける 4 つの設計ポイント

`src/isa.nsx` の各 `const func` はクロックを 1 サイクルも消費せず、そのまま組み合わせ回路へ展開されます：

1. **即値の組み立てと符号拡張 `32#(...)`（`imm_eval`）**
   - RISC-V では `rd` / `rs1` / `rs2` の位置を全命令で揃えるため、即値のビットが命令形式ごとに少し分割配置されます。`match (op)` で形式ごとにビット連結 `{ ... }` し、負の数も正しく 32 ビットへ伸ばす **符号拡張キャスト `32#(...)`** を 1 回掛けるだけで取り出せます（ゼロ埋めしたいときは `32'(...)` を使います）。
2. **計算ユニット ALU と条件分岐（`alu_eval`・`branch_eval`）**
   - `ADD` と `SUB` は「減算フラグ `alt_op` が 1 ならビット反転して +1」と書くことで 1 個の 32 ビット加算器を共有できます。
   - 右シフトも 64 ビットに符号ビットを補ってからシフトすることで、論理右シフト（`SRL`）と符号付き算術右シフト（`SRA`）を 1 式で統一しています。
   - 符号付き比較（`SLT` / `BLT`）は最上位の符号ビットだけを反転する `slt_signed` を用意し、ALU と分岐で再利用しています。
3. **1 バイト / 2 バイト読み書きの整列（`load_extract`・`store_align`・`store_strb`）**
   - メモリバスは 4 バイト（32 ビット）単位で読み書きするのが基本です。1 バイトだけ書きたい（`sb`）ときは、`4{ wdata[7:0] }` で 4 レーンすべてに同じバイトをコピーし、どのバイト位置を有効にするかを示す 4 ビットマスク `store_strb`（例：`4'b0010`）を添えるだけで簡潔に実装できます。
4. **状態のある本体（`cpu.nsx`）から完全に切り離せる**
   - 純粋な `const func` にしておけば、CPU 本体を作る前に命令デコードと ALU だけを単体でテスト・形式証明できます。

## 3. 実践回路：命令解読と ALU を単体で動かす（`Rv32IsaAlu`）

以下は `chibiV/src/isa.nsx` の `imm_eval`・`slt_signed`・`alu_eval`・`branch_eval`・`load_extract`・`store_align`・`store_strb` をそのまま組み込んだ単体評価ユニットです。Web Studio で `SRA`（算術右シフト）・`SRL`（論理右シフト）・`BLT`（符号付き分岐）・`LB`（符号付き 1 バイト読出し）・`SH`（2 バイト書込みマスク）の結果を確認できます。

<!-- nsx-doc-test: edition=1.1 group=rv-ch01-isa path=src/Rv32IsaAlu.nsx top=Rv32IsaAlu verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
// chibiV src/isa.nsx の主要 enum と純粋 const func 群を検証する単体評価ユニット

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

::: details 同梱テストベンチ（tests/TbRv32IsaAlu.nsx）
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

            // 3. SLT / BLT: -5 < 3 は true、SLTU / BLTU は false
            //    insn = blt x1, x2, -16 (funct3=100, off=-16 -> 0xFE20_C8E3)
            dut.eval(32'hFE20_C8E3, 32'hFFFF_FFFB, 32'd3, 32'd0, 2'd0);
            _delay(1);
            if ((dut.imm_out != 32'hFFFF_FFF0) | (dut.br_taken != 1'b1)) {
                _stop("BLT / B-imm mismatch");
            }

            // 4. LB (符号拡張) at byte_ofs=1 from 0x1234_80AB -> 0xFFFF_FF80
            //    insn = lb x1, 0(x0) (0x0000_0083)
            dut.eval(32'h0000_0083, 32'd0, 32'd0, 32'h1234_80AB, 2'd1);
            _delay(1);
            if (dut.load_out != 32'hFFFF_FF80) _stop("LB sign-ext mismatch: 0x%x", dut.load_out);

            // 5. SH at byte_ofs=2: store_data = 0xBEEF_BEEF, store_mask = 4'b1100
            //    insn = sh x2, 4(x1) (funct3=001 -> 0x0020_9223)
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

<StudioLink target="rv-ch01-isa" edition="1.1" title="RISC-V 第1章-A: Rv32IsaAlu（SMT 形式証明 PROVED）" top="Rv32IsaAlu" autorun="verify" expect-verify="PROVED" label="▶ Web Studio で SMT 安全性証明を確認" />

<StudioLink target="rv-ch01-isa" edition="1.1" title="RISC-V 第1章-B: Rv32IsaAlu（命令デコード・ALU 波形）" top="Rv32IsaAlu" autorun="sim" label="▶ Web Studio で ALU・即値・Load/Store 波形を確認" />

[次章](./02-proc-pipeline.md)では、これらの純粋 `const func` 群を駆動する `Rv32Core` の `proc` リレーパイプラインと、M 拡張のパラメータ化除算器 `IntDiv<W>` を解説します。
