<!-- SPDX-License-Identifier: Apache-2.0 -->
# Chapter 0: Hello World in NSX

Welcome to NSX! Before diving into multi-bit datapaths, let's run your very first **"Hello World"** in 5 seconds and build the classic hardware Hello World—a **1-bit LED Blinker (`BlinkLed`)**—to experience NSX syntax, flowcharts, waveforms, and formal proofs right in your browser.

Click any **"▶ ... in Web Studio"** button below to run the example immediately with zero installation.

## 1. Minimal Hello World (Console Output)

Just like printing `"Hello, World!"` in software, let's run the smallest NSX `simulation` module that prints a greeting and finishes.

Mark non-synthesizable test modules with `simulation`, and use `_init` with a sequential `seq` block to run `_display(...)` and `_finish;` step by step:

<!-- nsx-doc-test: group=ch00-hello path=tests/hello.nsx top=HelloWorld -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare HelloWorld simulation {}

module HelloWorld {
    _init {
        seq {
            _display("Hello, NSX World!");
            _finish;
        }
    }
}
```

<StudioLink target="ch00-hello" title="Chapter 0-A: Minimal Hello, NSX World!" top="HelloWorld" autorun="sim" label="▶ Run Hello World in Web Studio" />

Web Studio automatically runs the simulation and prints `Hello, NSX World!` with status `PASSED` in the console drawer.

## 2. The Hardware Hello World: LED Blinker (`BlinkLed`)

In hardware design, the true Hello World is blinking an LED (**`BlinkLed`**).

Unlike software programs that execute one line after another sequentially, NSX describes **circuit elements that operate concurrently every clock cycle** on a single synchronous clock. Let's look at the four core NSX building blocks in `BlinkLed`:

<!-- nsx-doc-test: group=ch00-blink path=src/BlinkLed.nsx top=BlinkLed verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare BlinkLed {
    output led;
    func_in toggle();
}

module BlinkLed {
    reg led_r = 1'b0;

    led = led_r;

    func toggle {
        led_r := ~led_r;
    }
}
```

- **`declare` and `module`**: `declare` defines external I/O pins and callable control triggers; `module` defines internal behavior. Clock and reset ports are managed automatically by the compiler—no boilerplate wiring required.
- **`reg led_r = 1'b0;`**: A 1-bit state register initialized to `0` (LED off) on reset.
- **`led = led_r;` (combinational drive `=`)**: Continuously drives the current register value onto output pin `led`.
- **`func_in toggle()` and `:=` (register update)**: On cycles when external control port `toggle()` is called, schedules `led_r` to flip (`~led_r`: `0 → 1` or `1 → 0`) on the next rising clock edge. When `toggle()` is not called, `led_r` holds its value automatically.

### Simulate and Inspect the Flowchart, Waveforms & Formal Proof

Paired with testbench `TbBlinkLed` below, which calls `dut.toggle()` three times, you can watch `led` toggle `0 → 1 → 0 → 1`:

::: details Bundled Testbench (tests/TbBlinkLed.nsx)
<!-- nsx-doc-test: group=ch00-blink path=tests/TbBlinkLed.nsx -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare TbBlinkLed simulation {}

module TbBlinkLed {
    BlinkLed dut;

    _init {
        seq {
            _display("init: led=%b", dut.led);
            dut.toggle();
            _display("toggle 1 -> led=%b", dut.led);
            dut.toggle();
            _display("toggle 2 -> led=%b", dut.led);
            dut.toggle();
            _display("toggle 3 -> led=%b", dut.led);
            _finish;
        }
    }
}
```
:::

<StudioLink target="ch00-blink" title="Chapter 0-B: BlinkLed Activity Flowchart" top="BlinkLed" autorun="diagram" label="▶ View BlinkLed Flowchart in Web Studio" />

<StudioLink target="ch00-blink" title="Chapter 0-C: BlinkLed Waveform Simulation" top="BlinkLed" autorun="sim" label="▶ Simulate LED Blink Waveforms in Web Studio" />

Once inside Web Studio, try these three views as well:

1. **Activity Flowchart (`ACTIVITY`)**: Shows `always (= comb)` (`led = led_r`) and `func toggle` (`led_r := ~led_r`) branching concurrently off the parallel cycle bar. Click any box to highlight its NSX source line.
2. **Verify (SMT)**: Check **"Prove"** and click **"Verify (SMT)"** to mathematically prove (`PROVED`) freedom from write conflicts across all clock cycles—even without a testbench.
3. **-O0 SystemVerilog**: Click the **"-O0 SystemVerilog"** tab in the top-right to inspect the clean, 1-to-1 SystemVerilog RTL generated from `BlinkLed`.

## 3. Running Locally with the `nsx` CLI

If you have installed `nsx` locally, five commands take you from a new project to formal proof and SystemVerilog generation:

```sh
# 1. Create a new NSX project
nsx new blink_led
cd blink_led

# 2. Replace src/main.nsx with BlinkLed above, then run checks & lint
nsx check
nsx lint --deny-warnings

# 3. Prove hardware safety with the built-in SMT solver
nsx verify --prove --top BlinkLed

# 4. Generate synthesizable SystemVerilog in target/blink_led.sv
nsx build
```

Now that you have run your first NSX circuit, we will **progressively grow this 1-bit LED Blinker chapter by chapter** into a complete Smart LED Controller—adding multi-LED combinational patterns (`alt` / `any`), an automatic blink timer, a 4-mode FSM, a blink pattern sequencer (`proc` / `seq`), SMT conflict proofs, and standard library (`SyncFifo` + `UartTx`) integration!
