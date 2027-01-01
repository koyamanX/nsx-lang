<!-- SPDX-License-Identifier: Apache-2.0 -->
# Chapter 2: Registers, Timers & Control Ports (Automatic Blink Timer)

Chapter 0's `BlinkLed` only flipped when `toggle()` was called manually, and Chapter 1 reacted immediately to switches. To make an LED blink on its own in real hardware, we need a **clock-dividing timer (counter)** that counts clock cycles and flips the LED every `N` cycles.

In this chapter, we combine state registers (`reg` and `:=`) with control ports (**`func_in` / `func_out`**) to build `AutoBlinkLed`—an automatic blinker whose blink period can be reconfigured on the fly.

## 1. Single-Phase Synchronous Model: Implicit `m_clock` and `p_reset`

In standard NSX modules, the compiler automatically generates clock port `m_clock` and reset port `p_reset`, wiring them to every register and child instance. You never have to repeat `always_ff @(posedge clk or posedge rst)` boilerplate.

- **Default clocking**: rising-edge clock, active-high asynchronous reset (configurable project-wide in `nsx.toml` or `nsxc` flags).
- Use `declare M interface { ... }` only when wiring external Verilog/SystemVerilog IPs or custom clock domains explicitly.

## 2. Registers `reg` and Synchronous Update `:=`

- `reg timer_r[4] = 4'd0;` declares a 4-bit counter register initialized to `0` on reset.
- **Synchronous update `timer_r := timer_r + 4'd1;`** computes `+ 1` from the current cycle's value and latches it on the **next rising clock edge**.
- On cycles where no `:=` executes, a register holds its value automatically.

## 3. Programmable Blink Timer `AutoBlinkLed` with `func_in` / `func_out`

Control ports bind a 1-bit trigger strobe with data arguments like a hardware method call:

- **`func_in set_period(new_period);`**: Calling `dut.set_period(4'd1);` passes `4'd1` onto `new_period` and fires `set_period == 1` in the same cycle.
- **`func_out blinked(led);`**: On cycles when the timer wraps and flips the LED, calling `blinked(~led_r);` outputs the new LED state while pulsing an event notification back to the parent module.

<!-- nsx-doc-test: group=ch02-auto-blink path=src/AutoBlinkLed.nsx top=AutoBlinkLed verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare AutoBlinkLed {
    input new_period[4];
    input run_en;
    output led;
    func_in clear();
    func_in set_period(new_period);
    func_out blinked(led);
}

module AutoBlinkLed {
    reg period_r[4] = 4'd2;
    reg timer_r[4] = 4'd0;
    reg led_r = 1'b0;
    wire tick_wrap;

    // Timer wraps whenever enabled and counter reaches configured period
    tick_wrap = run_en & (timer_r >= period_r);

    // Period register update (clear takes priority)
    alt {
        clear : period_r := 4'd2;
        set_period : period_r := new_period;
    }

    // Timer and LED state update
    alt {
        clear : {
            timer_r := 4'd0;
            led_r := 1'b0;
        }
        set_period : {
            timer_r := 4'd0;
        }
        tick_wrap : {
            timer_r := 4'd0;
            led_r := ~led_r;
        }
        run_en : {
            timer_r := timer_r + 4'd1;
        }
    }

    // Pulse func_out blinked() on flip cycles; otherwise drive current led_r
    if (~clear & ~set_period & tick_wrap) {
        blinked(~led_r);
    } else {
        led = led_r;
    }
}
```

::: details Bundled Testbench (tests/TbAutoBlinkLed.nsx)
<!-- nsx-doc-test: group=ch02-auto-blink path=tests/TbAutoBlinkLed.nsx -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare TbAutoBlinkLed simulation {}

module TbAutoBlinkLed {
    reg en_r = 1'b0;
    reg blink_events[4] = 4'd0;
    AutoBlinkLed dut;

    dut.run_en = en_r;

    // Count every blink event fired by dut.blinked
    func dut.blinked {
        blink_events := blink_events + 4'd1;
        _display("event #%d -> led=%b", blink_events + 4'd1, dut.led);
    }

    _init {
        seq {
            // Configure 2-cycle toggle period (period = 1: timer counts 0 -> 1) and enable
            { dut.set_period(4'd1); en_r := 1'b1; }
            _delay(8);
            _display("total blinks=%d current led=%b", blink_events, dut.led);
            _finish;
        }
    }
}
```
:::

<StudioLink target="ch02-auto-blink" title="Chapter 2-A: Automatic Blink Timer (AutoBlinkLed) Flowchart & Block Diagram" top="AutoBlinkLed" autorun="diagram" />

<StudioLink target="ch02-auto-blink" title="Chapter 2-B: Automatic Blink Timer (AutoBlinkLed) Waveform Simulation" top="AutoBlinkLed" autorun="sim" label="▶ Simulate AutoBlinkLed Waveforms in Web Studio" />

## 4. Reading the Flowchart and Block Views

1. **Activity Flowchart (`ACTIVITY`) & Block Diagram (`BLOCK`)**: The default **ACTIVITY** view shows the period update, timer/LED counter, and `blinked` notification lanes running concurrently every cycle. Switching to **BLOCK** in the diagram toolbar renders data ports (`new_period`, `run_en`, `led`) as **solid lines** and control ports (`clear`, `set_period`, `blinked`) as **dashed lines**.
2. **Testbench Isolation**: Modules declared with `simulation` run only in simulation (`nsx sim` / `nsx test`) and are automatically excluded from synthesis output (`nsx build`).

Next, Chapter 3 upgrades our blinker with a Finite State Machine (FSM) so pressing a button cycles through **Off → Slow Blink → Fast Blink → Solid On**!
