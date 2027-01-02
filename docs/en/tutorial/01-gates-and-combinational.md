<!-- SPDX-License-Identifier: Apache-2.0 -->
# Chapter 1: Combinational Logic & `alt` / `any` (Switches & Multi-LED Patterns)

In Chapter 0, you ran `BlinkLed`, a minimal 1-bit LED blinker. From here on, we will **progressively extend that LED circuit step by step** into a full-featured Smart LED Controller.

In Chapter 1, we expand to a 4-LED bar and learn **combinational logic (`wire` and `=`)** plus NSX's two hardware branching constructs—**`alt` (priority selection)** and **`any` (parallel selection)**—to control LED patterns cleanly from switches.

## 1. Multi-Bit Ports & Combinational Drives (LED Level Bar)

Every NSX module separates interface from implementation:

1. **`declare M { ... }` (External Interface)**: Declares I/O pins (`input`, `output`) and control ports (`func_in`, `func_out`). Specify bit-widths with `[4]`; omitting `[W]` defaults to **1 bit**.
2. **`module M { ... }` (Internal Implementation)**: Declares internal `wire` signals and `reg` registers at the top, followed by behavioral statements.

Let's start with `LedLevelBar`, which takes a 2-bit brightness knob `level[2]` (0..3) and a `+1` `boost` switch to light up a 4-LED thermometer bar `led_bar[4]`:

<!-- nsx-doc-test: group=ch01-led-level path=src/LedLevelBar.nsx top=LedLevelBar verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare LedLevelBar {
    input level[2];
    input boost;
    output led_bar[4];
    output max_alert;
}

module LedLevelBar {
    wire total[3];

    // Zero-extend to 3 bits via explicit cast 3'(...) to retain carry
    total = 3'(level) + 3'(boost);
    max_alert = (total >= 3'd3);

    // Select thermometer LED bar pattern immediately via conditional expression
    led_bar =
        if (total == 3'd0) 4'b0000
        else if (total == 3'd1) 4'b0001
        else if (total == 3'd2) 4'b0011
        else if (total == 3'd3) 4'b0111
        else 4'b1111;
}
```

::: details Bundled Testbench (tests/TbLedLevelBar.nsx)
<!-- nsx-doc-test: group=ch01-led-level path=tests/TbLedLevelBar.nsx -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare TbLedLevelBar simulation {}

module TbLedLevelBar {
    reg lv_r[2] = 2'd0;
    reg bst_r = 1'b0;
    LedLevelBar dut;

    dut.level = lv_r;
    dut.boost = bst_r;

    _init {
        seq {
            { lv_r := 2'd0; bst_r := 1'b0; }
            { _display("lv=0 boost=0 -> bar=%b alert=%b", dut.led_bar, dut.max_alert); lv_r := 2'd1; bst_r := 1'b1; }
            { _display("lv=1 boost=1 -> bar=%b alert=%b", dut.led_bar, dut.max_alert); lv_r := 2'd3; bst_r := 1'b1; }
            _delay(1);
            _display("lv=3 boost=1 -> bar=%b alert=%b", dut.led_bar, dut.max_alert);
            _finish;
        }
    }
}
```
:::

<StudioLink target="ch01-led-level" title="Chapter 1-A: 4-Bit LED Level Bar (LedLevelBar)" top="LedLevelBar" autorun="diagram" />

### Key Rules for Bit-Widths and Combinational `=`

- **Combinational drive `dst = expr;`** updates `dst` in the same clock cycle as soon as inputs change.
- **Numeric literals** use `width'radixValue` syntax such as `4'b0011` (binary), `8'hFF` (hex), `3'd3` (decimal), or digit-sized bit-string prefixes like `0b0011` (4 bits, 1 bit/digit) / `0xFF` (8 bits, 4 bits/digit).
- **Internal `wire` signals** store no state. Always cover all cases (including `else`) so output pins never float to unknown `X`.

## 2. Priority Selection `alt` vs. Parallel Selection `any`

When an LED panel has multiple override switches, what happens if two switches are pressed at once? NSX makes hardware selection intent explicit:

| Construct | Name | When Multiple Guards Are True | Typical LED Control Use Case |
| --- | --- | --- | --- |
| `alt { c1: A c2: B else: C }` | **Priority Selection** | Executes **only the first matching branch** in written order | Emergency `force_off` overrides `lamp_test` on a shared LED bus |
| `any { c1: A c2: B else: C }` | **Parallel Selection** | Executes **all matching branches concurrently** | Decoding independent status indicator LEDs or one-hot conditions |

> [!IMPORTANT]
> If multiple branches in `any` become true simultaneously and drive different values onto the same `wire` or `output`, NSX flags a multi-driver conflict (`V6005`). Use `alt` whenever driving a single output with priority.

### Priority Switch Overrides with `alt`

`LedPriorityCtrl` below applies three override switches—emergency `force_off`, all-LED `lamp_test`, and `invert`—over `pattern[4]` in strict priority order using `alt`:

<!-- nsx-doc-test: group=ch01-led-alt path=src/LedPriorityCtrl.nsx top=LedPriorityCtrl verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare LedPriorityCtrl {
    input pattern[4];
    input force_off, lamp_test, invert;
    output leds[4];
    output any_lit, all_lit;
}

module LedPriorityCtrl {
    wire active_leds[4];

    // alt (priority): force_off always wins even if lamp_test is also pressed
    alt {
        force_off : active_leds = 4'b0000;
        lamp_test : active_leds = 4'b1111;
        invert : active_leds = ~pattern;
        else : active_leds = pattern;
    }

    leds = active_leds;

    // Reduction operators: any_lit=1 if at least one LED is on; all_lit=1 if all four are on
    any_lit = |active_leds;
    all_lit = &active_leds;
}
```

::: details Bundled Testbench (tests/TbLedPriorityCtrl.nsx)
<!-- nsx-doc-test: group=ch01-led-alt path=tests/TbLedPriorityCtrl.nsx -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare TbLedPriorityCtrl simulation {}

module TbLedPriorityCtrl {
    reg off_r = 1'b0;
    reg test_r = 1'b0;
    reg inv_r = 1'b0;
    LedPriorityCtrl dut;

    dut.pattern = 4'b1010;
    dut.force_off = off_r;
    dut.lamp_test = test_r;
    dut.invert = inv_r;

    _init {
        seq {
            { off_r := 1'b0; test_r := 1'b0; inv_r := 1'b0; }
            { _display("NORMAL -> leds=%b any=%b all=%b", dut.leds, dut.any_lit, dut.all_lit); inv_r := 1'b1; }
            { _display("INVERT -> leds=%b any=%b all=%b", dut.leds, dut.any_lit, dut.all_lit); test_r := 1'b1; }
            { _display("LAMP_TEST -> leds=%b any=%b all=%b", dut.leds, dut.any_lit, dut.all_lit); off_r := 1'b1; }
            _delay(1);
            _display("FORCE_OFF+TEST -> leds=%b any=%b all=%b", dut.leds, dut.any_lit, dut.all_lit);
            _finish;
        }
    }
}
```
:::

<StudioLink target="ch01-led-alt" title="Chapter 1-B: Priority Override LED Controller (LedPriorityCtrl)" top="LedPriorityCtrl" autorun="diagram" />

In Web Studio's **ACTIVITY** flowchart, `alt` renders as a vertical diamond cascade (`force_off ?` → `No` → `lamp_test ?` → `No` → `invert ?`).

### Parallel Status LED Decoding with `any`

For parallel decoding across status indicators (Run, Error, Standby LEDs), `any` expresses concurrent evaluation cleanly:

<!-- nsx-doc-test: group=ch01-led-any path=src/LedStatusDecoder.nsx top=LedStatusDecoder verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare LedStatusDecoder {
    input pwr_ok;
    input mode_code[2];
    output led_run, led_err, led_standby;
}

module LedStatusDecoder {
    wire is_run, is_err;

    is_run = pwr_ok & (mode_code == 2'b01);
    is_err = pwr_ok & (mode_code == 2'b10);

    led_run = if (is_run) 1'b1 else 1'b0;
    led_err = if (is_err) 1'b1 else 1'b0;

    any {
        is_run : led_standby = 1'b0;
        is_err : led_standby = 1'b0;
        else : led_standby = 1'b1;
    }
}
```

::: details Bundled Testbench (tests/TbLedStatusDecoder.nsx)
<!-- nsx-doc-test: group=ch01-led-any path=tests/TbLedStatusDecoder.nsx -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare TbLedStatusDecoder simulation {}

module TbLedStatusDecoder {
    reg pwr_r = 1'b0;
    reg code_r[2] = 2'b00;
    LedStatusDecoder dut;

    dut.pwr_ok = pwr_r;
    dut.mode_code = code_r;

    _init {
        seq {
            { pwr_r := 1'b1; code_r := 2'b01; }
            { _display("RUN -> standby=%b run=%b err=%b", dut.led_standby, dut.led_run, dut.led_err); pwr_r := 1'b1; code_r := 2'b10; }
            { _display("ERR -> standby=%b run=%b err=%b", dut.led_standby, dut.led_run, dut.led_err); pwr_r := 1'b0; code_r := 2'b00; }
            _delay(1);
            _display("OFF -> standby=%b run=%b err=%b", dut.led_standby, dut.led_run, dut.led_err);
            _finish;
        }
    }
}
```
:::

<StudioLink target="ch01-led-any" title="Chapter 1-C: Parallel Status LED Decoder (LedStatusDecoder)" top="LedStatusDecoder" autorun="diagram" />

Next, in Chapter 2, we add a clock-counting timer register `reg` and control ports `func_in` / `func_out` so our LED **blinks automatically at a programmable speed**!
