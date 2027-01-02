<!-- SPDX-License-Identifier: Apache-2.0 -->
# 第0章：用 NSX 打造 RISC-V CPU 与最小核心（chibiV）

本教程以采用现代 NSX 编写的实用 RISC-V SoC **[chibiV](https://github.com/nsx-lang/chibiV)**（Apache-2.0 许可）为主线，分 5 章演示如何借助 NSX 清晰、安全、简洁地从零搭建一颗 RISC-V CPU。

## 1. CPU 到底在做什么？为什么用 NSX 更容易写

CPU 听起来庞大，但它的核心工作其实非常简单——**不断从内存取出一条 32 位指令，循环执行 5 个步骤**：

1. **取指（Fetch）**：根据指向当前指令地址的 **程序计数器（`PC`）**，从内存读取 1 条 32 位指令。
2. **译码（Decode）**：查看这 32 位比特，判断它要做加法、跳转还是写内存，并取出指令中附带的常数（**立即数**）。
3. **读寄存器（RegRead）**：从 CPU 内部 32 个高速工作槽——**通用寄存器（`x0`〜`x31`，其中 `x0` 恒为 `0`）** 中读出最多两个输入数。
4. **执行（Execute）**：完成算术或比较运算，或计算下一条指令的跳转地址。
5. **写回（WriteBack）**：把运算结果写回目标寄存器，并把下一条 `PC` 交回第 1 步。

<ChibiVDiagram kind="pipeline" />

在传统 HDL（如 Verilog）中，每增加一个流水线阶段都得手写大量 `valid` / `stall` / `flush` 信号，还得到处硬编码比特区间，控制逻辑极易失控。现代 NSX 直接在语言层面消除了这些繁琐之处：

- **用名字替代魔数（`enum`、`match`、`const func`）**：操作码和运算种类都是定宽枚举，代码一目了然。
- **像接力赛一样衔接阶段（`proc`）**：只需写 `exec_stage(数据)`，即可在锁存下一阶段数据的同时自动结束当前阶段，无需手工维护 `valid` 位。
- **用数学证明杜绝并发写冲突（`nsx verify --prove`）**：无需海量测试向量，不到 1 秒即可证明寄存器绝不会在同一周期被多处同时覆盖。

## 2. 本教程的目标：可启动 Linux 的 RISC-V SoC “chibiV”

沿着这套写法一路扩展，仅用 **约 1,300 行现代 NSX** 就能搭出完整的 RISC-V SoC `chibiV`——通过全芯片形式化证明（`PROVED`），并在 Verilator 上启动未修改的 Linux 5.11。

<ChibiVDiagram kind="soc" />

| 指标 | 规格 |
| --- | --- |
| RTL 规模（`src/*.nsx`） | 约 1,300 非空行（4 个源文件） |
| 指令集与特权模式 | `RV32IMA_Zicsr_Zifencei`、`Sv32` 虚拟内存 MMU、`M / S / U` 模式 |
| 静态检查与 SMT 形式化证明 | `nsx lint --deny-warnings` 零警告，`nsx verify --prove` **PROVED**（全部 1,035 条属性） |
| Linux 启动验证（Verilator） | 未修改 OpenSBI + Linux 5.11 + 静态 BusyBox `/bin/sh` |

### 源码结构与地址映射

| 文件 | 职责 | 对应章节 |
| --- | --- | --- |
| `src/isa.nsx` | 指令操作码（`enum`）、阶段传递结构（`struct`）、ALU 与译码纯函数（`const func`） | 第 1 章、第 3 章 |
| `src/div32.nsx` | 多周期整数除/取余器 `IntDiv<const W = 32>` | 第 2 章 |
| `src/cpu.nsx` | `Rv32Core` 主体（`proc` 接力、32 寄存器堆、虚拟内存遍历、`alt` 冲突聚合） | 第 2 章、第 3 章 |
| `src/soc.nsx` | 定时器（`Clint`）、串口控制台（`Uart8250`）与顶层 `ChibiVSoc` | 第 4 章 |

| 地址范围 | 容量 | 设备 | 用途 |
| --- | --- | --- | --- |
| `0x8000_0000` - `0x83FF_FFFF` | 64 MiB | 外部 RAM（`ram_*`） | 程序与数据主存（复位从 `0x8000_0000` 启动） |
| `0x1000_0000` - `0x100F_FFFF` | 1 MiB | `Uart8250`（串口） | 控制台文字输出与键盘输入 |
| `0x1100_0000` - `0x110F_FFFF` | 1 MiB | `Clint`（定时器） | 供操作系统调度的 64 位时钟与定时中断 |
| `0x1110_0000` - `0x111F_FFFF` | 1 MiB | `syscon`（电源控制） | 写入 `0x5555` 优雅关机，`0x7777` 重启 |

> [!NOTE]
> **关于仓库与实机 FPGA 部署**：[nsx-lang/chibiV](https://github.com/nsx-lang/chibiV) 作为独立仓库持续更新。`ChibiVSoc` 的核心与外设均可直接综合，但 64 MiB 主存（`ram_*`）以外部端口引出。Linux 仿真时连接的是 Verilator C++ 内存模型，**若要部署到实机 FPGA 开发板运行 Linux，需额外连接板载 SDRAM / DDR 内存控制器与串口物理层（UART 波特率收发电路）等外围接口**（小型裸机程序可直接连接 FPGA 片内 Block RAM 运行）。

## 3. 先在浏览器里跑通最小 RISC-V CPU（`MiniRv32`）

在阅读完整 `chibiV` 之前，我们先运行把上述 5 步浓缩到约 160 行的最小 CPU `MiniRv32`。它只实现了 4 类基本指令：

- **`OPIMM`（如 `addi x3, x0, 6`）**：给寄存器加上一个小常数
- **`OP`（如 `add x4, x1, x2`）**：将两个寄存器相加
- **`BRANCH`（如 `bne x3, x0, -16`）**：两数不等时往回跳转（构成循环）
- **`STORE`（如 `sw x2, 0(x0)`）**：把算好的结果输出到外部端口 `mmio_write`

内置 ROM 中的 9 条指令循环 6 次计算斐波那契数 `1, 1, 2, 3, 5, 8, 13` 并输出 `13`。观察每个 `proc` 只需调用下一阶段即可让整颗 CPU 运转起来。

<!-- nsx-doc-test: edition=1.1 group=rv-ch00-mini path=src/MiniRv32.nsx top=MiniRv32 verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
// 采用 chibiV 相同 proc 接力模式的最小 RV32I 核心（内置 ROM 计算 F(7) = 13）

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

// 内置 RV32I 程序 ROM（计算斐波那契 F(7) = 13 并通过 sw x2, 0(x0) 输出）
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
    // 双体同步读寄存器堆（与 chibiV 相同的 BRAM/LUTRAM 推断结构）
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

    // 每个 proc 阶段一对一独占的流水线寄存器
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

::: details 配套测试平台（tests/TbMiniRv32.nsx）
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

<StudioLink target="rv-ch00-mini" edition="1.1" title="RISC-V 第0章-A: MiniRv32（SMT 形式化证明 PROVED）" top="MiniRv32" autorun="verify" expect-verify="PROVED" label="▶ 在 Web Studio 中验证 SMT 安全性证明" />

<StudioLink target="rv-ch00-mini" edition="1.1" title="RISC-V 第0章-B: MiniRv32（斐波那契 F(7)=13 波形）" top="MiniRv32" autorun="sim" label="▶ 在 Web Studio 中查看 RV32I 执行波形" />

## 4. 本教程学习路线

1. **[第 1 章：清晰编写指令译码与 ALU](./01-isa-and-alu.md)** — 认识 32 位机器指令结构，学习用 `enum`、`match` 与 `const func` 简洁编写 ALU、分支与字节访存对齐。
2. **[第 2 章：接力式 CPU 流水线与除法器](./02-proc-pipeline.md)** — 用 `proc` 接力与 `.invoke(...)` 统一单周期加法与多周期除法，并剖析 `IntDiv<W>`。
3. **[第 3 章：特权模式、防冲突 `alt` 与虚拟内存 MMU](./03-priv-csr-and-sv32-mmu.md)** — 用 `alt` 与 `proc` 内嵌 `state` 安全实现操作系统所需的特权保护、中断与两级地址翻译。
4. **[第 4 章：连接定时器与串口完成 SoC](./04-soc-verification-and-linux.md)** — 通过控制端口回调集成定时器与串口，完成 1,035 条属性证明并启动 Linux 5.11。
