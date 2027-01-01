<!-- SPDX-License-Identifier: Apache-2.0 -->
# Chapter 3: Finite State Machines & Waveforms (LED Lighting Mode Switch)

Flashlights and device indicator LEDs often cycle through modes each time you press a button: **Off (`MODE_OFF`) → Slow Blink (`MODE_SLOW`) → Fast Blink (`MODE_FAST`) → Solid On (`MODE_SOLID`) → Off**.

Circuits whose behavior depends on the active mode and transitions on events are modeled cleanly and safely with NSX's built-in FSM constructs (`state_name`, `first_state`, `state`, `goto`).

## 1. The Four FSM Keywords

- **`state_name MODE_OFF, MODE_SLOW, MODE_FAST, MODE_SOLID;`**  
  Declares the named states of the state machine.
- **`first_state MODE_OFF;`**  
  Specifies the initial state on reset (defaults to the first listed state if omitted).
- **`state MODE_SLOW { ... }`**  
  Defines behavior executed only during cycles when the FSM is in `MODE_SLOW`.
- **`goto MODE_FAST;`**  
  Transitions to `MODE_FAST` on the next rising clock edge. Without `goto`, the current state is held.

> [!TIP]
> Static lint rule `W5004` (`nsx lint`) automatically checks the state transition graph for unreachable states or deadlock states with no outgoing `goto`. Always connect the final mode (`MODE_SOLID`) back to `MODE_OFF`!

## 2. 4-Mode LED Controller `LedModeFsm`

Let's build `LedModeFsm`, which advances through four LED lighting modes each time `mode_btn` asserts:

<!-- nsx-doc-test: group=ch03-led-fsm path=src/LedModeFsm.nsx top=LedModeFsm verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare LedModeFsm {
    input mode_btn;
    output led;
    output active;
}

module LedModeFsm {
    reg div_cnt[2] = 2'd0;
    reg led_r = 1'b0;
    reg active_r = 1'b0;
    state_name MODE_OFF, MODE_SLOW, MODE_FAST, MODE_SOLID;
    first_state MODE_OFF;

    // Mode 0: LED off
    state MODE_OFF {
        div_cnt := 2'd0;
        if (mode_btn) {
            led_r := 1'b1;
            active_r := 1'b1;
            goto MODE_SLOW;
        } else {
            led_r := 1'b0;
            active_r := 1'b0;
        }
    }

    // Mode 1: Slow blink (flip every 2 clock cycles)
    state MODE_SLOW {
        if (mode_btn) {
            div_cnt := 2'd0;
            led_r := 1'b1;
            goto MODE_FAST;
        } else if (div_cnt == 2'd1) {
            div_cnt := 2'd0;
            led_r := ~led_r;
        } else {
            div_cnt := div_cnt + 2'd1;
        }
    }

    // Mode 2: Fast blink (flip every clock cycle)
    state MODE_FAST {
        if (mode_btn) {
            led_r := 1'b1;
            goto MODE_SOLID;
        } else {
            led_r := ~led_r;
        }
    }

    // Mode 3: Solid on
    state MODE_SOLID {
        if (mode_btn) {
            led_r := 1'b0;
            active_r := 1'b0;
            goto MODE_OFF;
        } else {
            led_r := 1'b1;
        }
    }

    led = led_r;
    active = active_r;
}
```

::: details Bundled Testbench (tests/TbLedModeFsm.nsx)
<!-- nsx-doc-test: group=ch03-led-fsm path=tests/TbLedModeFsm.nsx -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare TbLedModeFsm simulation {}

module TbLedModeFsm {
    reg btn_r = 1'b0;
    LedModeFsm dut;

    dut.mode_btn = btn_r;

    _init {
        seq {
            // 1. Press button -> MODE_SLOW (observe slow blink for 4 cycles)
            { btn_r := 1'b1; }
            { btn_r := 1'b0; }
            _delay(4);
            _display("SLOW mode: active=%b led=%b", dut.active, dut.led);

            // 2. Press button -> MODE_FAST (observe fast blink for 3 cycles)
            { btn_r := 1'b1; }
            { btn_r := 1'b0; }
            _delay(3);
            _display("FAST mode: active=%b led=%b", dut.active, dut.led);

            // 3. Press button -> MODE_SOLID (observe solid on for 2 cycles)
            { btn_r := 1'b1; }
            { btn_r := 1'b0; }
            _delay(2);
            _display("SOLID mode: active=%b led=%b", dut.active, dut.led);

            // 4. Press button -> back to MODE_OFF
            { btn_r := 1'b1; }
            { btn_r := 1'b0; }
            _delay(1);
            _display("OFF mode: active=%b led=%b", dut.active, dut.led);
            _finish;
        }
    }
}
```
:::

<StudioLink target="ch03-led-fsm" title="Chapter 3-A: 4-Mode LED Controller (LedModeFsm) Flowchart & State Diagram" top="LedModeFsm" autorun="diagram" />

<StudioLink target="ch03-led-fsm" title="Chapter 3-B: 4-Mode LED Controller (LedModeFsm) Symbolic FSM Waveforms" top="LedModeFsm" autorun="sim" label="▶ View Mode Transitions & Blink Waveforms in Web Studio" />

## 3. Cross-Probing State Diagrams and Symbolic Waveforms

1. **ACTIVITY & FSM Views**: The default **ACTIVITY** flowchart displays the decision logic inside each `state`, while clicking **FSM** in the diagram toolbar switches to the state transition ring (`MODE_OFF` → `MODE_SLOW` → `MODE_FAST` → `MODE_SOLID` → `MODE_OFF`). Click any state node to jump to its source line.
2. **Symbolic State Names in Waveforms**: Instead of raw integers (`0, 1, 2, 3`), the `FSM` waveform row displays **`MODE_OFF` → `MODE_SLOW` → `MODE_FAST` → `MODE_SOLID`** right above the changing `led` blink waveform!

Next, Chapter 4 uses procedures (`proc`) and sequential blocks (`seq`) to play a multi-step **double-flash beacon sequence** on demand and automatically stop when finished.
