<!-- SPDX-License-Identifier: Apache-2.0 -->
# Chapter 4: Connecting Timer & UART into a Complete SoC (Formal Proof & Linux Boot)

A CPU core on its own cannot talk to the outside world. To print text to a console and wake up an OS scheduler periodically, we connect peripherals around the core to form a complete **SoC (System-on-Chip)**.

## 1. How a CPU Talks to Peripherals: Memory-Mapped I/O (MMIO)

RISC-V does not need dedicated "print character" or "read timer" instructions. Instead, **Memory-Mapped I/O (MMIO)** routes ordinary load/store (`lw`/`sw`) instructions to different devices based on their address:

- `0x8000_0000` range → Main RAM
- `0x1000_0000` range → Serial console (**`Uart8250`**): storing `'A'` here prints `'A'` to the terminal
- `0x1100_0000` range → 64-bit Timer (**`Clint`**): fires a timer interrupt once `mtime >= mtimecmp`
- `0x1110_0000` range → Power controller (**`syscon`**): writing `0x5555` signals clean shutdown

## 2. Zero-Boilerplate Bus Wiring with Control-Port Callbacks (`src/soc.nsx`)

In NSX, the CPU exposes `func_out bus_read` and `func_out bus_write`, and the top-level `ChibiVSoc` simply attaches event-handler style callbacks (`func cpu.bus_read` / `func cpu.bus_write`) to dispatch each device:

```text
// Excerpt from chibiV/src/soc.nsx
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

- **Uniform 1-cycle read protocol**: Latching `resp_dev` and `mmio_rdata` on `cpu.bus_read` makes MMIO peripherals behave identically to 1-cycle synchronous external RAM.
- **Conflict-free timer & receive FIFO**: Both `Clint` (CPU write vs. timer tick) and `Uart8250` (incoming keyboard byte `rx_push` on the exact cycle the CPU reads `RBR`) isolate updates into a single `alt` block proved conflict-free (`PROVED`).

## 3. Hands-On Circuit: `Clint` + `Uart8250` MMIO Subsystem (`ChibiVMmioSubsys`)

Below is a standalone MMIO subsystem combining `chibiV/src/soc.nsx`'s `Clint`, `Uart8250`, and `bus_decode`. Its testbench verifies **UART setup → `'O'`/`'K'` TX → simultaneous RX push and CPU read → CLINT timer and software interrupts**.

<!-- nsx-doc-test: edition=1.1 group=rv-ch04-soc path=src/ChibiVMmioSubsys.nsx top=ChibiVMmioSubsys verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
// MMIO subsystem combining chibiV src/soc.nsx's Clint, Uart8250, and bus_decode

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

::: details Bundled Testbench (tests/TbChibiVMmioSubsys.nsx)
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
            // 1. UART DLAB setup (LCR=0x80 -> DLL=0x1A -> LCR=0x03) and TX 'O', 'K'
            dut.bus_write(32'h1000_0003, 32'h0000_0080);
            dut.bus_write(32'h1000_0000, 32'h0000_001A);
            dut.bus_read(32'h1000_0000);
            _delay(1);
            if (dut.rdata[7 : 0] != 8'h1A) _stop("UART DLL readback mismatch");

            dut.bus_write(32'h1000_0003, 32'h0000_0003);
            dut.bus_write(32'h1000_0000, 32'h0000_004F); // 'O'
            dut.bus_write(32'h1000_0000, 32'h0000_004B); // 'K'

            // 2. Concurrent UART RX push and CPU RBR pop
            dut.uart_rx_push(8'h41); // 'A'
            {
                dut.uart_rx_push(8'h42); // push 'B' concurrently
                dut.bus_read(32'h1000_0000); // pop 'A' concurrently
            }
            _delay(1);
            if (dut.rdata[7 : 0] != 8'h41) _stop("UART RBR first byte mismatch");
            dut.bus_read(32'h1000_0000); // confirm 'B' remains
            _delay(1);
            if (dut.rdata[7 : 0] != 8'h42) _stop("UART RBR second byte mismatch");

            // 3. CLINT MSIP (software IRQ) & MTIMECMP (timer IRQ)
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

<StudioLink target="rv-ch04-soc" edition="1.1" title="RISC-V Ch.4-A: ChibiVMmioSubsys (SMT Formal Proof PROVED)" top="ChibiVMmioSubsys" autorun="verify" expect-verify="PROVED" label="▶ Verify Clint + Uart8250 SMT Proof in Web Studio" />

<StudioLink target="rv-ch04-soc" edition="1.1" title="RISC-V Ch.4-B: ChibiVMmioSubsys (UART / CLINT Waveform)" top="ChibiVMmioSubsys" autorun="sim" label="▶ Run MMIO Peripheral Waveform in Web Studio" />

## 4. Full-SoC Formal Proof & Booting Unmodified Linux 5.11

The complete SoC combining all 4 modules is hosted at [koyamanX/chibiV](https://github.com/koyamanX/chibiV). With `nsx` (1.1+) and Docker installed locally, you can reproduce everything from formal proof to an interactive Linux 5.11 shell.

### Step 1: Format, Lint, SMT Formal Proof & 32-Test Simulation

```sh
git clone https://github.com/koyamanX/chibiV.git
cd chibiV

# 1. Run nsx fmt --check, nsx check, nsx lint --deny-warnings, nsx verify --prove, and nsx test
make verify

# 2. Generate SystemVerilog (target/chibiv.sv)
make build

# (Optional) Lower the entire Modern NSX SoC to pure NSL (target/chibiv.nsl)
nsx build --emit-nsl
```

`make verify` formally proves **all 1,035 safety properties** across `ChibiVSoc`, `Rv32Core`, `IntDiv`, `Clint`, and `Uart8250` (`PROVED`, 0 warnings), and runs the 32-test self-checking `TbChibiVSoc` suite covering boot handoff, shifts, mul/div, atomics, privilege traps, virtual memory, timer, and UART.

### Step 2: Boot Unmodified OpenSBI + Linux 5.11 + BusyBox on Verilator

Immediately after reset, `Rv32Core` places the Device Tree (hardware map) address into `a1` (`x11`) and begins fetching at `0x8000_0000`, handing off cleanly to unmodified OpenSBI and Linux 5.11 (`Sv32`).

```sh
# 1. Build the Verilator + RV32 toolchain + static RV32 musl Docker image
./image/build.sh

# 2. Run automated smoke test (OpenSBI -> Linux 5.11 -> BusyBox ash -> poweroff -f -> exit 0)
./run.sh make linux-test

# 3. Boot an interactive Linux shell (exit with `poweroff -f` or Ctrl-C)
./run.sh make linux
```

> [!TIP]
> If `nsx` is on your host `PATH`, `./run.sh` automatically bind-mounts it read-only into the container, and `scripts/build_software.sh` builds DTB, BusyBox, Linux 5.11, and OpenSBI completely out-of-tree without patching upstream sources.

> [!NOTE]
> **Deploying to an FPGA board**: `ChibiVSoc` exposes external `ram_*` ports for its 64 MiB main memory and byte-level UART streams. Booting Linux on a physical FPGA board additionally requires connecting an external **SDRAM / DDR memory controller** (with wait-state adaptation if needed) and a serial baud-rate transceiver PHY for the board's UART pins. Small bare-metal programs can connect directly to on-chip FPGA Block RAM.

You have completed all 5 chapters of the **RISC-V (`chibiV`) Tutorial**. For complete Modern NSX specifications, see [Reference Chapter 10: Modern NSX Language Extensions](../../reference/09-modern-nsx.md).
