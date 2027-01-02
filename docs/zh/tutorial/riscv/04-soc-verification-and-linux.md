<!-- SPDX-License-Identifier: Apache-2.0 -->
# 第4章：连接定时器与串口完成 SoC（形式化证明与 Linux 启动）

仅有 CPU 核心还无法与外部世界通信。要向终端打印文字并定时唤醒操作系统调度器，就需要将外设连到核心周围，组成完整的 **SoC（片上系统）**。

## 1. CPU 如何与外设对话：内存映射 I/O（MMIO）

RISC-V 不需要专门的“串口打印”或“读定时器”指令，而是采用 **内存映射 I/O（MMIO）**——直接按普通访存指令（`lw` / `sw`）的地址区间路由到不同硬件：

- `0x8000_0000` 地址段 → 主存（RAM）
- `0x1000_0000` 地址段 → 串口（**`Uart8250`**）：往这里写入 `'A'` 即可向控制台输出字符
- `0x1100_0000` 地址段 → 64 位定时器（**`Clint`**）：当 `mtime >= mtimecmp` 时产生定时中断
- `0x1110_0000` 地址段 → 电源控制（**`syscon`**）：写入 `0x5555` 通知优雅关机

## 2. 用控制端口回调轻松完成 SoC 总线互联（`src/soc.nsx`）

在 NSX 中，CPU 引出 `func_out bus_read` 与 `func_out bus_write`，顶层 `ChibiVSoc` 只需像事件回调一样写 `func cpu.bus_read { ... }` / `func cpu.bus_write { ... }`，即可把所有外设连成总线：

```text
// 节选自 chibiV/src/soc.nsx
rbus_dev = bus_decode::<RAM_ADDR_W>(cpu.bus_raddr);
wbus_dev = bus_decode::<RAM_ADDR_W>(cpu.bus_waddr);
cpu.bus_rdata = if (resp_dev == BusDev::DEV_RAM) ram_rdata else mmio_rdata;

func cpu.bus_read {
    resp_dev := rbus_dev;
    mmio_rdata := match (rbus_dev) {
        BusDev::DEV_UART: uart.read_reg(cpu.bus_raddr[2 : 0]),
        BusDev::DEV_CLINT: clint.read_reg(cpu.bus_raddr[15 : 0]),
        _: 32'd0
    };
}

func cpu.bus_write {
    match (wbus_dev) {
        BusDev::DEV_UART: uart.write_reg(cpu.bus_waddr[2 : 0], cpu.bus_wdata[7 : 0]),
        BusDev::DEV_CLINT: clint.write_reg(cpu.bus_waddr[15 : 0], cpu.bus_wdata),
        _:;
    }
}
```

- **统一 RAM 与 MMIO 的 1 周期读时序**：在读请求周期锁存设备编号 `resp_dev` 与 `mmio_rdata`，让外设读与同步外部 RAM 保持完全一致的 1 周期协议。
- **定时器与接收 FIFO 零冲突**：`Clint`（CPU 写入与自动递增）和 `Uart8250`（键盘字符到达 `rx_push` 与 CPU 同周期读出 `RBR`）均用单一 `alt` 聚合，经 `nsx verify --prove` 证明绝不冲突。

## 3. 实战电路：运行 `Clint` + `Uart8250` MMIO 子系统（`ChibiVMmioSubsys`）

以下独立模块整合了 `chibiV/src/soc.nsx` 的 `Clint`、`Uart8250` 与 `bus_decode`，测试平台覆盖：**UART 初始化 → 发送 `'O'`/`'K'` → 接收 FIFO 并发 push/pop → 定时中断与软件中断触发**。

<!-- nsx-doc-test: edition=1.1 group=rv-ch04-soc path=src/ChibiVMmioSubsys.nsx top=ChibiVMmioSubsys verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
// 集成 chibiV src/soc.nsx 中 Clint、Uart8250 与 bus_decode 的 MMIO 子系统

enum BusDev {
    DEV_RAM,
    DEV_UART,
    DEV_CLINT,
    DEV_SYSCON,
    DEV_NONE
}

enum ClintReg: bit<16> {
    MSIP = 16'h0000,
    MTIMECMP_LO = 16'h4000,
    MTIMECMP_HI = 16'h4004,
    MTIME_LO = 16'hBFF8,
    MTIME_HI = 16'hBFFC
}

enum UartReg: bit<3> {
    RBR_THR_DLL = 3'd0,
    IER_DLM = 3'd1,
    IIR_FCR = 3'd2,
    LCR = 3'd3,
    MCR = 3'd4,
    LSR = 3'd5,
    MSR = 3'd6,
    SCR = 3'd7
}

const bit<11> MMIO_UART_PAGE = 11'h100;
const bit<11> MMIO_CLINT_PAGE = 11'h110;
const bit<11> MMIO_SYSCON_PAGE = 11'h111;
const bit<64> CLINT_MTIMECMP_INIT = 64'hFFFF_FFFF_FFFF_FFFF;

const UART_LCR_DLAB_BIT = 7;
const UART_IER_RDI_BIT = 0;
const UART_IER_THRI_BIT = 1;
const bit<8> UART_IIR_NO_INT = 8'h01;
const bit<8> UART_IIR_THRI = 8'h02;
const bit<8> UART_IIR_RDI = 8'h04;
const bit<8> UART_LSR_TX_IDLE = 8'h60;
const bit<8> UART_MSR_READY = 8'hB0;
const bit<12> SYSCON_CTRL_OFS = 12'h000;

const func inc64(bit<64> val): bit<64> {
    return { val[63 : 32] + 32'(val[31 : 0] == 32'hFFFF_FFFF), val[31 : 0] + 32'd1 };
}

const func bus_decode<const RAM_ADDR_W = 26>(bit<32> addr): BusDev {
    return if (addr[31])(if ((addr[30 : 0] >> RAM_ADDR_W) == 31'd0) BusDev::DEV_RAM
        else BusDev::DEV_NONE)
        else if (addr[30 : 20] == MMIO_UART_PAGE) BusDev::DEV_UART
        else if (addr[30 : 20] == MMIO_CLINT_PAGE) BusDev::DEV_CLINT
        else if (addr[30 : 20] == MMIO_SYSCON_PAGE) BusDev::DEV_SYSCON
        else BusDev::DEV_NONE;
}

declare Clint<const MTIME_DIV = 4> {
    input raddr[16];
    input waddr[16];
    input wdata[32];
    output rdata[32];
    output irq_timer;
    output irq_soft;
    output mtime_out[64];
    func_in read_reg(raddr): rdata;
    func_in write_reg(waddr, wdata);
}

module Clint<const MTIME_DIV = 4> {
    const DIV_W = if (MTIME_DIV > 1) _clog2(MTIME_DIV) else 1;

    reg prescaler[DIV_W] = 0;
    reg mtime[64] = 64'd0;
    reg mtimecmp[64] = CLINT_MTIMECMP_INIT;
    reg msip = 1'b0;
    reg irq_timer_r = 1'b0;

    prescaler := if (prescaler == DIV_W'(MTIME_DIV - 1)) DIV_W'(0) else(prescaler + DIV_W'(1));
    irq_timer_r := (mtime[63 : 32] > mtimecmp[63 : 32]) |
        ((mtime[63 : 32] == mtimecmp[63 : 32]) & (mtime[31 : 0] >= mtimecmp[31 : 0]));
    irq_timer = irq_timer_r;
    irq_soft = msip;
    mtime_out = mtime;

    func read_reg {
        return match (ClintReg'(raddr)) {
            ClintReg::MSIP: 32'(msip),
            ClintReg::MTIMECMP_LO: mtimecmp[31 : 0],
            ClintReg::MTIMECMP_HI: mtimecmp[63 : 32],
            ClintReg::MTIME_LO: mtime[31 : 0],
            ClintReg::MTIME_HI: mtime[63 : 32],
            _: 32'd0
        };
    }

    func write_reg {
        match (ClintReg'(waddr)) {
            ClintReg::MSIP: msip := wdata[0],
            ClintReg::MTIMECMP_LO: mtimecmp := { mtimecmp[63 : 32], wdata },
            ClintReg::MTIMECMP_HI: mtimecmp := { wdata, mtimecmp[31 : 0] },
            _:;
        }
    }

    alt {
        write_reg & (ClintReg'(waddr) == ClintReg::MTIME_LO): mtime := { mtime[63 : 32], wdata };
        write_reg & (ClintReg'(waddr) == ClintReg::MTIME_HI): mtime := { wdata, mtime[31 : 0] };
        prescaler == DIV_W'(MTIME_DIV - 1): mtime := inc64(mtime);
    }
}

declare Uart8250<const RX_DEPTH = 4> {
    input raddr[3];
    input waddr[3];
    input wdata[8];
    input rx_byte[8];
    output rdata[32];
    output tx_byte[8];
    output rx_full;
    func_in read_reg(raddr): rdata;
    func_in write_reg(waddr, wdata);
    func_in rx_push(rx_byte);
    func_out tx_send(tx_byte);
}

module Uart8250<const RX_DEPTH = 4> {
    const PTR_W = _clog2(RX_DEPTH);
    const CNT_W = _clog2(RX_DEPTH + 1);

    reg ier[8] = 8'd0;
    reg lcr[8] = 8'd0;
    reg mcr[8] = 8'd0;
    reg scr[8] = 8'd0;
    reg dll[8] = 8'd0;
    reg dlm[8] = 8'd0;
    reg rx_fifo[RX_DEPTH][8] = 0;
    reg rx_wptr[PTR_W] = 0;
    reg rx_rptr[PTR_W] = 0;
    reg rx_count[CNT_W] = 0;

    wire rx_is_full;
    wire rx_empty;
    wire rx_head[8];
    func_self pop_rx();

    rx_is_full = (rx_count == CNT_W'(RX_DEPTH));
    rx_empty = (rx_count == CNT_W'(0));
    rx_head = rx_fifo[rx_rptr];
    rx_full = rx_is_full;

    func read_reg {
        wire dlab;
        wire reg_byte[8];

        dlab = lcr[UART_LCR_DLAB_BIT];
        reg_byte = match (UartReg'(raddr)) {
            UartReg::RBR_THR_DLL: if (dlab) dll else if (rx_empty) 8'd0 else rx_head,
            UartReg::IER_DLM: if (dlab) dlm else ier,
            UartReg::IIR_FCR: if (ier[UART_IER_RDI_BIT] & (~rx_empty)) UART_IIR_RDI
            else if (ier[UART_IER_THRI_BIT]) UART_IIR_THRI else UART_IIR_NO_INT,
            UartReg::LCR: lcr,
            UartReg::MCR: mcr,
            UartReg::LSR: UART_LSR_TX_IDLE | 8'(~rx_empty),
            UartReg::MSR: UART_MSR_READY,
            UartReg::SCR: scr,
            _: 8'd0
        };

        if ((UartReg'(raddr) == UartReg::RBR_THR_DLL) & (~dlab) & (~rx_empty)) {
            rx_rptr := if (rx_rptr == PTR_W'(RX_DEPTH - 1)) PTR_W'(0) else(rx_rptr + PTR_W'(1));
            pop_rx();
        }
        return 4{ reg_byte };
    }

    func write_reg {
        match (UartReg'(waddr), lcr[UART_LCR_DLAB_BIT]) {
            (UartReg::RBR_THR_DLL, 1'b1): dll := wdata,
            (UartReg::RBR_THR_DLL, 1'b0): tx_send(wdata),
            (UartReg::IER_DLM, 1'b1): dlm := wdata,
            (UartReg::IER_DLM, 1'b0): ier := wdata,
            (UartReg::LCR, _): lcr := wdata,
            (UartReg::MCR, _): mcr := wdata,
            (UartReg::SCR, _): scr := wdata,
            _:;
        }
    }

    func rx_push {
        if (~rx_is_full) {
            rx_fifo[rx_wptr] := rx_byte;
            rx_wptr := if (rx_wptr == PTR_W'(RX_DEPTH - 1)) PTR_W'(0) else(rx_wptr + PTR_W'(1));
        }
    }

    alt {
        (rx_push & (~rx_is_full)) & (~pop_rx): rx_count := rx_count + CNT_W'(1);
        (~(rx_push & (~rx_is_full))) & pop_rx: rx_count := rx_count - CNT_W'(1);
    }
}

declare ChibiVMmioSubsys {
    input raddr[32];
    input waddr[32];
    input wdata[32];
    input uart_rx_data[8];
    output rdata[32];
    output uart_tx_valid;
    output uart_tx_data[8];
    output uart_rx_full;
    output irq_timer;
    output irq_soft;
    output mtime_lo[32];
    output syscon_valid;
    output syscon_data[32];
    func_in bus_read(raddr);
    func_in bus_write(waddr, wdata);
    func_in uart_rx_push(uart_rx_data);
}

module ChibiVMmioSubsys {
    const RAM_ADDR_W = 26;
    const MTIME_DIV = 4;
    const UART_RX_DEPTH = 4;
    Clint<MTIME_DIV> clint;
    Uart8250<UART_RX_DEPTH> uart;

    reg mmio_rdata[32] = 32'd0;
    BusDev wire rbus_dev;
    BusDev wire wbus_dev;

    rbus_dev = bus_decode::<RAM_ADDR_W>(raddr);
    wbus_dev = bus_decode::<RAM_ADDR_W>(waddr);

    rdata = mmio_rdata;
    uart_tx_valid = uart.tx_send;
    uart_tx_data = uart.tx_byte;
    uart_rx_full = uart.rx_full;
    irq_timer = clint.irq_timer;
    irq_soft = clint.irq_soft;
    mtime_lo = clint.mtime_out[31 : 0];
    syscon_valid = bus_write & (wbus_dev == BusDev::DEV_SYSCON) &
        (waddr[11 : 0] == SYSCON_CTRL_OFS);
    syscon_data = wdata;

    func uart_rx_push {
        uart.rx_push(uart_rx_data);
    }

    func bus_read {
        mmio_rdata := match (rbus_dev) {
            BusDev::DEV_UART: uart.read_reg(raddr[2 : 0]),
            BusDev::DEV_CLINT: clint.read_reg(raddr[15 : 0]),
            _: 32'd0
        };
    }

    func bus_write {
        match (wbus_dev) {
            BusDev::DEV_UART: uart.write_reg(waddr[2 : 0], wdata[7 : 0]),
            BusDev::DEV_CLINT: clint.write_reg(waddr[15 : 0], wdata),
            _:;
        }
    }
}
```

::: details 配套测试平台（tests/TbChibiVMmioSubsys.nsx）
<!-- nsx-doc-test: edition=1.1 group=rv-ch04-soc path=tests/TbChibiVMmioSubsys.nsx -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare TbChibiVMmioSubsys simulation {}

module TbChibiVMmioSubsys {
    ChibiVMmioSubsys dut;
    reg tx_seen[2] = 2'd0;

    if (dut.uart_tx_valid) {
        if (dut.uart_tx_data == 8'h4F) {
            tx_seen := tx_seen | 2'b01;
        } else if (dut.uart_tx_data == 8'h4B) {
            tx_seen := tx_seen | 2'b10;
        }
    }

    _init {
        seq {
            // 1. UART DLAB 配置 (LCR=0x80 -> DLL=0x1A -> LCR=0x03) 与发送 'O','K'
            dut.bus_write(32'h1000_0003, 32'h0000_0080);
            dut.bus_write(32'h1000_0000, 32'h0000_001A);
            dut.bus_read(32'h1000_0000);
            _delay(1);
            if (dut.rdata[7 : 0] != 8'h1A) _stop("UART DLL readback mismatch");

            dut.bus_write(32'h1000_0003, 32'h0000_0003);
            dut.bus_write(32'h1000_0000, 32'h0000_004F); // 'O'
            dut.bus_write(32'h1000_0000, 32'h0000_004B); // 'K'

            // 2. UART RX push 与 CPU RBR 读同周期并发执行
            dut.uart_rx_push(8'h41); // 'A'
            {
                dut.uart_rx_push(8'h42); // 同时压入 'B'
                dut.bus_read(32'h1000_0000); // 同时弹出 'A'
            }
            _delay(1);
            if (dut.rdata[7 : 0] != 8'h41) _stop("UART RBR first byte mismatch");
            dut.bus_read(32'h1000_0000); // 确认 'B' 完好保留
            _delay(1);
            if (dut.rdata[7 : 0] != 8'h42) _stop("UART RBR second byte mismatch");

            // 3. CLINT MSIP（软中断）与 MTIMECMP（定时中断）
            dut.bus_write(32'h1100_0000, 32'd1);
            dut.bus_write(32'h1100_4004, 32'd0); // mtimecmp_hi = 0
            dut.bus_write(32'h1100_4000, 32'd1); // mtimecmp_lo = 1
            _delay(8);
            if ((~dut.irq_soft) | (~dut.irq_timer) | (tx_seen != 2'b11)) {
                _stop("CLINT/UART assertion failed: soft=%d timer=%d tx=0x%x",
                    dut.irq_soft, dut.irq_timer, tx_seen);
            }

            _display("TbChibiVMmioSubsys PASS (mtime_lo=%d)", dut.mtime_lo);
            _finish();
        }
    }
}
```
:::

<StudioLink target="rv-ch04-soc" edition="1.1" title="RISC-V 第4章-A: ChibiVMmioSubsys（SMT 形式化证明 PROVED）" top="ChibiVMmioSubsys" autorun="verify" expect-verify="PROVED" label="▶ 在 Web Studio 中验证 Clint + Uart8250 SMT 证明" />

<StudioLink target="rv-ch04-soc" edition="1.1" title="RISC-V 第4章-B: ChibiVMmioSubsys（UART / CLINT 波形）" top="ChibiVMmioSubsys" autorun="sim" label="▶ 在 Web Studio 中查看 MMIO 外设波形" />

## 4. 完整版 chibiV 的全芯片 SMT 证明与 Linux 5.11 启动

整合上述 4 个模块的完整 SoC 托管于 [koyamanX/chibiV](https://github.com/koyamanX/chibiV)。在本地安装 `nsx`（1.1+）与 Docker 后即可一键复现形式化证明与交互式 Linux 5.11 Shell。

### 步骤 1：格式检查、Lint、SMT 证明与 32 项自检仿真

```sh
git clone https://github.com/koyamanX/chibiV.git
cd chibiV

# 1. 一键运行 nsx fmt --check / nsx check / nsx lint --deny-warnings / nsx verify --prove / nsx test
make verify

# 2. 生成 SystemVerilog (target/chibiv.sv)
make build

# （可选）将整个现代 NSX SoC 降级输出为纯 NSL (target/chibiv.nsl)
nsx build --emit-nsl
```

`make verify` 会对 `ChibiVSoc`、`Rv32Core`、`IntDiv`、`Clint` 与 `Uart8250` 全部 **1,035 条安全性属性** 完成形式化证明（`PROVED`，零警告），并运行涵盖启动交接、移位、乘除、原子指令、特权异常、虚拟内存、定时器与串口的 32 项自检测试 `TbChibiVSoc`。

### 步骤 2：在 Verilator 上启动未修改 OpenSBI + Linux 5.11 + BusyBox

复位后，`Rv32Core` 自动将设备树（硬件配置表）地址写入 `a1`（`x11`）并从 `0x8000_0000` 取指，将控制权顺畅移交给未修改的 OpenSBI 与 Linux 5.11（`Sv32`）。

```sh
# 1. 构建内置 Verilator + RV32 工具链 + 静态 RV32 musl 的容器镜像
./image/build.sh

# 2. 运行自动冒烟测试（OpenSBI -> Linux 5.11 -> BusyBox ash -> poweroff -f，退出码 0）
./run.sh make linux-test

# 3. 启动交互式 Linux Shell（输入 `poweroff -f` 或 Ctrl-C 退出）
./run.sh make linux
```

> [!TIP]
> 若宿主机 `PATH` 中已安装 `nsx`，`./run.sh` 会自动以只读方式挂载进容器；`scripts/build_software.sh` 全程树外构建 DTB、BusyBox、Linux 5.11 与 OpenSBI，不修改任何上游源码。

> [!NOTE]
> **部署到实机 FPGA 开发板的说明**：`ChibiVSoc` 外部引出了 64 MiB 主存端口（`ram_*`）与字节级串口流。若要在实体 FPGA 板上启动 Linux，需额外接入板载 **SDRAM / DDR 内存控制器**（按需适配等待周期）与串口物理层收发器；小型裸机程序则可直接连接到 FPGA 片内 Block RAM 运行。

至此，**教程：RISC-V（chibiV）** 全部 5 章已告完成。现代 NSX 各特性的完整规范请查阅 [参考手册（第 10 章：现代 NSX 语言扩展参考）](../../reference/09-modern-nsx.md)。
