<!-- SPDX-License-Identifier: Apache-2.0 -->
# Chapter 6: Standard Library Integration (Queued & UART-Reporting Smart LED Controller)

In the final chapter of our progressive LED tutorial, we scale from a single module to **hierarchical design (connecting multiple verified modules)**.

NSX 1.0 includes **`nsx-std 1.0` (`stdlib/`)**, where every core IP passes `nsx lint --deny-warnings` and `nsx verify --prove`. Here we combine **`SyncFifo`** (`stdlib/fifo`) and **`UartTx`** (`stdlib/io`) to build **`SmartLedController`**: it buffers burst LED pattern commands from a host, updates a 4-LED bank, and transmits each applied command byte back over 8N1 UART!

## 1. Referencing Standard Packages in `nsx.toml`

Declare `[dependencies]` in `nsx.toml` and `#include` the package headers (`.nsxh`):

```text
smart_led/
├── nsx.toml
├── stdlib/
│   ├── fifo/
│   └── io/
├── src/
│   └── SmartLedController.nsx
└── tests/
    └── tb_smart_led.nsx
```

```toml
[package]
name = "smart_led"
version = "0.1.0"
edition = "1.0"

[build]
sources = ["src/SmartLedController.nsx"]
top = "SmartLedController"

[test]
sources = ["tests/tb_smart_led.nsx"]

[dependencies]
nsx_std_fifo = { path = "stdlib/fifo" }
nsx_std_io = { path = "stdlib/io" }
```

## 2. Building `SmartLedController` with `SyncFifo` and `UartTx`

- **`SyncFifo(DATA_W = 8, ADDR_W = 2)`**: 4-entry First-Word-Fall-Through (FWFT) synchronous command queue. Whenever `empty == 0`, the next command byte is already available on `rdata`.
- **`UartTx(CLKS_PER_BIT = 2, DIV_W = 4)`**: 8N1 UART transmitter that serializes `tx_data` when `start == 1` while `busy == 0`.

Whenever `~cmd_q.empty & ~status_tx.busy` holds, `SmartLedController` pops the command, latches `cmd_q.rdata[3:0]` into `leds_r`, and starts UART transmission of the acknowledgment byte in the same cycle:

<!-- nsx-doc-test: group=ch06-smart-led path=src/SmartLedController.nsx stdlib=fifo,io top=SmartLedController verify-prove -->
```nsx [src/SmartLedController.nsx]
// SPDX-License-Identifier: Apache-2.0
#include "../stdlib/fifo/include/fifo.nsxh"
#include "../stdlib/io/include/io.nsxh"

declare SmartLedController {
    input cmd_push;
    input cmd_byte[8];
    output leds[4];
    output uart_tx;
    output fifo_full, fifo_empty, tx_busy, ack_done;
    output queued_count[3];
}

module SmartLedController {
    reg leds_r[4] = 4'b0000;
    wire apply_cmd;
    SyncFifo cmd_q(DATA_W = 8, ADDR_W = 2);
    UartTx status_tx(CLKS_PER_BIT = 2, DIV_W = 4);

    // Apply next LED command as soon as queue is non-empty and UART Tx is ready
    apply_cmd = ~cmd_q.empty & ~status_tx.busy;

    if (apply_cmd) {
        leds_r := cmd_q.rdata[3:0];
    }

    cmd_q.enq = cmd_push;
    cmd_q.deq = apply_cmd;
    cmd_q.wdata = cmd_byte;

    status_tx.start = apply_cmd;
    status_tx.tx_data = cmd_q.rdata;

    leds = leds_r;
    uart_tx = status_tx.tx;
    fifo_full = cmd_q.full;
    fifo_empty = cmd_q.empty;
    tx_busy = status_tx.busy;
    ack_done = status_tx.done;
    queued_count = cmd_q.count;
}
```

## 3. Burst Command Simulation Testbench

We burst-enqueue two LED commands back to back (`'A' = 8'h41` → LEDs `0001`, then `'F' = 8'h46` → LEDs `0110`) and simulate until both UART acknowledgments complete:

::: details Bundled Testbench (tests/tb_smart_led.nsx)
<!-- nsx-doc-test: group=ch06-smart-led path=tests/tb_smart_led.nsx -->
```nsx [tests/tb_smart_led.nsx]
// SPDX-License-Identifier: Apache-2.0
declare TbSmartLedController simulation {}

module TbSmartLedController {
    reg push_r = 1'b0;
    reg cmd_r[8] = 8'h00;
    reg ack_cnt[2] = 2'd0;
    SmartLedController dut;

    dut.cmd_push = push_r;
    dut.cmd_byte = cmd_r;

    if (dut.ack_done) {
        ack_cnt := ack_cnt + 2'd1;
        _display("UART ack #%d done -> leds=%b", ack_cnt + 2'd1, dut.leds);
    }

    _init {
        seq {
            // Burst-enqueue 'A' (0x41 -> LED 0001) and 'F' (0x46 -> LED 0110)
            { push_r := 1'b1; cmd_r := 8'h41; }
            { push_r := 1'b1; cmd_r := 8'h46; }
            { push_r := 1'b0; cmd_r := 8'h00; }
            // Wait for two 8N1 UART frames to finish
            _delay(50);
            _display(
                "final leds=%b ack_cnt=%d fifo_empty=%b",
                dut.leds,
                ack_cnt,
                dut.fifo_empty
            );
            if ((ack_cnt == 2'd2) & dut.fifo_empty & (dut.leds == 4'b0110)) {
                _finish;
            } else {
                _stop;
            }
        }
    }
}
```
:::

## 4. Inspect Block Hierarchy, SMT Proof & UART Waveforms in Web Studio

Click **BLOCK** in Web Studio's diagram toolbar to view the hierarchical block diagram connecting `cmd_q : SyncFifo` into `status_tx : UartTx` and `leds`:

<StudioLink target="ch06-smart-led" title="Chapter 6-A: Hierarchical SMT Proof of SmartLedController + SyncFifo + UartTx" top="SmartLedController" active-file="src/SmartLedController.nsx" autorun="verify" expect-verify="PROVED" label="▶ Run Hierarchical SMT Proof in Web Studio" />

<StudioLink target="ch06-smart-led" title="Chapter 6-B: SmartLedController LED Pattern & UART Serial Waveforms" top="SmartLedController" active-file="src/SmartLedController.nsx" autorun="sim" label="▶ View LED & UART Waveforms in Web Studio" />

Congratulations! Starting from a 1-bit LED blinker, you have completed all 7 chapters (Chapters 0–6) of the NSX Basics tutorial.
