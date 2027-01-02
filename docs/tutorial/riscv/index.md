<!-- SPDX-License-Identifier: Apache-2.0 -->
# 第0章：NSX で作る RISC-V CPU と最小コア（chibiV 入門）

このトラックでは、モダン NSX で書かれた実用 RISC-V SoC **[chibiV](https://github.com/nsx-lang/chibiV)**（Apache-2.0 ライセンス）を題材に、「RISC-V CPU を自分の手で作るとき、NSX を使うとどれほど素直に・安全に・短く書けるか」を全 5 章で体験します。

## 1. CPU は何をしている回路？ なぜ NSX だと作りやすいのか

CPU の中身は複雑に見えますが、基本の仕組みは **「メモリに並んだ 32 ビットの命令を 1 本ずつ取り出し、5 つのステップを繰り返す」** だけです。

1. **命令取出し（Fetch）**：いま実行すべき番地を指す **プログラムカウンタ（`PC`）** を使って、メモリから 32 ビットの命令を 1 本読み出します。
2. **命令解読（Decode）**：読み出した 32 ビットを見て、「足し算か？ 分岐か？ メモリ書き込みか？」や命令に埋め込まれた定数（即値）を取り出します。
3. **レジスタ読出し（RegRead）**：CPU 内部の作業用メモ帳にあたる 32 本の **汎用レジスタ（`x0`〜`x31`、`x0` は常に `0` 固定）** から、計算に使う 2 つの値を取り出します。
4. **計算・分岐（Execute）**：足し算や比較を行ったり、次に進む番地（分岐先 `PC`）を計算したりします。
5. **結果書戻し（WriteBack）**：計算結果を出力先レジスタに保存し、次の命令の番地を `PC` に渡してステップ 1 へ戻ります。

<ChibiVDiagram kind="pipeline" />

従来の HDL（Verilog など）でこの流れを書くと、「いまどのステージが動いているか」を示す `valid` / `stall` / `flush` 信号を手動で配線し、ビット位置を直書きするうちに制御ロジックがすぐ複雑になります。モダン NSX では CPU 設計の面倒な部分を言語機能でそのまま整理できます：

- **ビット列に名前を付ける（`enum`・`match`・`const func`）**：命令の種類や演算種別を型付き `enum` で書けるため、マジックナンバーが消えます。
- **ステージをバトンリレーで繋ぐ（`proc`）**：次のステージを `exec_stage(データ)` と呼ぶだけで、データ受け渡しと現在ステージの自動終了が 1 文で完結します。
- **書き換え衝突を数理証明で防ぐ（`nsx verify --prove`）**：複数箇所から同じレジスタを同時に書き換えてしまう CPU 特有のバグを、テストベンチなしで見つけて排除できます。

## 2. 本トラックのゴール：Linux が動く RISC-V SoC「chibiV」

この書き方を最後まで伸ばしていくと、**約 1,300 行のモダン NSX** だけで、未改変の Linux 5.11 が起動する完全な RISC-V SoC `chibiV` が組み上がります。

<ChibiVDiagram kind="soc" />

| 項目 | 仕様 |
| --- | --- |
| RTL 規模（`src/*.nsx`） | 約 1,300 行（4 ファイル構成） |
| 命令セット・特権モード | `RV32IMA_Zicsr_Zifencei`・`Sv32` 仮想メモリ MMU・`M / S / U` モード |
| 静的検査・SMT 形式証明 | `nsx lint --deny-warnings` 警告 0 件、`nsx verify --prove` **PROVED**（全 1,035 プロパティ） |
| Linux ブート検証 | Verilator 上で未改変 OpenSBI ＋ Linux 5.11 ＋静的 BusyBox `/bin/sh` を起動 |

### ソース構成とメモリマップ

| ファイル | 役割 | 本トラックでの対応章 |
| --- | --- | --- |
| `src/isa.nsx` | 命令の種類（`enum`）、受け渡しデータ構造（`struct`）、ALU や即値計算の純粋関数（`const func`） | 第 1 章・第 3 章 |
| `src/div32.nsx` | 割り算・余りを計算する多サイクル除算器 `IntDiv<const W = 32>` | 第 2 章 |
| `src/cpu.nsx` | `Rv32Core` 本体（`proc` リレー・32 本レジスタファイル・仮想メモリ変換・`alt` 競合集約） | 第 2 章・第 3 章 |
| `src/soc.nsx` | タイマ（`Clint`）・シリアル入出力（`Uart8250`）と最上位 `ChibiVSoc` | 第 4 章 |

| アドレス範囲 | サイズ | デバイス | 用途 |
| --- | --- | --- | --- |
| `0x8000_0000` - `0x83FF_FFFF` | 64 MiB | 外部 RAM（`ram_*`） | プログラムとデータ本体（リセット時は `0x8000_0000` から実行） |
| `0x1000_0000` - `0x100F_FFFF` | 1 MiB | `Uart8250`（シリアル） | コンソール文字出力・キーボード入力 |
| `0x1100_0000` - `0x110F_FFFF` | 1 MiB | `Clint`（タイマ） | OS スケジューラ用の 64 ビット時刻カウンタとタイマ割込み |
| `0x1110_0000` - `0x111F_FFFF` | 1 MiB | `syscon`（電源制御） | `0x5555` 書き込みでクリーン終了、`0x7777` で再起動 |

> [!NOTE]
> **リポジトリと実機 FPGA への展開について**：[nsx-lang/chibiV](https://github.com/nsx-lang/chibiV) は独立リポジトリとして継続更新されています。また、`ChibiVSoc` のコアと周辺回路は論理合成可能ですが、64 MiB のメインメモリ（`ram_*`）は外部ポートとして切り出されています。Linux 起動の検証では Verilator の C++ メモリモデルを接続しており、**実機 FPGA ボードへ載せて Linux を動かす場合はボード上の SDRAM / DDR コントローラやシリアル物理層（UART ボーレート送受信回路）等が別途必要**です（小規模なベアメタルプログラムであれば FPGA 内蔵 Block RAM だけで動作します）。

## 3. まずは最小 RISC-V CPU をブラウザで動かす（`MiniRv32`）

いきなり全機能を読む代わりに、上で見た 5 ステップを約 160 行に凝縮した最小の RISC-V CPU `MiniRv32` を動かしてみましょう。実装している命令は次の 4 グループだけです：

- **`OPIMM`（例：`addi x1, x0, 6`）**：レジスタに小さな定数を足す
- **`OP`（例：`add x4, x1, x2`）**：2 つのレジスタ同士を足す
- **`BRANCH`（例：`bne x3, x0, -16`）**：2 つのレジスタが等しくなければ少し前の命令へ戻る（ループを作る）
- **`STORE`（例：`sw x2, 0(x0)`）**：計算が終わったレジスタの値を外部出力 `mmio_write` へ書き出す

内蔵 ROM の 9 命令は、フィボナッチ数列 `1, 1, 2, 3, 5, 8, 13` を 6 回ループ計算して `13` を出力します。各ステージの末尾で次の `proc` を呼ぶだけで CPU が回り続ける点に注目してください。

<!-- nsx-doc-test: edition=1.1 group=rv-ch00-mini path=src/MiniRv32.nsx top=MiniRv32 verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
// chibiV と同じ proc リレー設計に基づく最小 RV32I コア（内蔵 ROM で F(7) = 13 を計算）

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

// 組み込み RV32I プログラム ROM（フィボナッチ F(7) = 13 を計算して sw x2, 0(x0) で出力）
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
    // 同期読出しデュアルバンク・レジスタファイル（chibiV と同じ BRAM/LUTRAM 推論構造）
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

    // 各 proc ステージが 1 対 1 で所有するパイプラインレジスタ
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

::: details 同梱テストベンチ（tests/TbMiniRv32.nsx）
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

<StudioLink target="rv-ch00-mini" edition="1.1" title="RISC-V 第0章-A: MiniRv32（SMT 形式証明 PROVED）" top="MiniRv32" autorun="verify" expect-verify="PROVED" label="▶ Web Studio で SMT 安全性証明を確認" />

<StudioLink target="rv-ch00-mini" edition="1.1" title="RISC-V 第0章-B: MiniRv32（フィボナッチ F(7)=13 波形）" top="MiniRv32" autorun="sim" label="▶ Web Studio で RV32I 実行波形を確認" />

## 4. これからの学習ロードマップ

1. **[第 1 章：命令解読と ALU（`enum`・`match`・`const func`）](./01-isa-and-alu.md)** — 32 ビット機械語の読み方と、ALU・分岐・バイト単位読み書きを純粋関数でスッキリ書く方法を学びます。
2. **[第 2 章：`proc` パイプラインと除算器（`proc` と `.invoke`）](./02-proc-pipeline.md)** — 1 サイクル命令と 32 サイクル除算を同じバトンリレーで統一するコツと、`IntDiv<W>` の実装を学びます。
3. **[第 3 章：特権モード・`alt` と仮想メモリ MMU](./03-priv-csr-and-sv32-mmu.md)** — OS を動かすために必要な権限保護・割り込み・仮想アドレス変換を、`alt` と `proc` 内 `state` で安全に組む方法を学びます。
4. **[第 4 章：SoC 完成・形式証明と Linux 起動](./04-soc-verification-and-linux.md)** — タイマと UART を制御端子で繋いで SoC を完成させ、全 1,035 プロパティ証明と Verilator 上の Linux 5.11 起動を体験します。
