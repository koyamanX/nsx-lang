<!-- SPDX-License-Identifier: Apache-2.0 -->
# Chapter 4: Procedures (`proc`) & Sequential (`seq`) (Blink Pattern Player)

Chapter 3's FSM was ideal for a controller that always stays in one mode. Sometimes, however, you want an on-demand burst—like a camera self-timer flash or an SOS beacon—that **wakes up on a trigger, plays a fixed step-by-step blink sequence (`Flash → Pause → Flash → Done Pulse`), and automatically stops**.

Writing long step sequences as an FSM requires inventing a state name for every single cycle (`STEP1, STEP2, STEP3...`). With NSX **procedures (`proc_name` / `proc`)** and **sequential blocks (`seq`)**, you simply write the steps top to bottom in the order they happen!

## 1. Procedure Lifecycle: Launch, Parallel `invoke`, and `finish()`

Formal arguments of `proc_name P(arg_reg);` bind to registers declared in the module:

| Call Syntax | Where Called | Behavior Starting Next Clock |
| --- | --- | --- |
| `P(x);` | Module body or `func` | Latches `x` into `arg_reg` and starts `P` on the next clock. |
| `Q(x);` | Inside procedure `P` | **Relay**: Stops `P` and hands off control to `Q` on the next clock. |
| `Q.invoke(x);` | Inside `P` or `func` | **Parallel Fork**: Keeps `P` running while also starting `Q` in parallel. |
| `finish();` | Inside procedure `P` | Executes the current cycle's actions and deactivates `P` on the next clock. |

Referencing `P` without parentheses in an expression reads a 1-bit active flag (`1` while `P` is running, `0` when idle).

## 2. One Step per Clock with `seq`

Inside `proc P seq { ... }`, each direct element advances **one step per clock cycle**:

- Wrap multiple actions that should happen in the same clock cycle in braces `{ stmt1; stmt2; }`.
- Loops (`while (cond) { ... }` and `for (...) { ... }`) can also be used inside `seq`.

## 3. Double-Flash Beacon & Completion Indicator `LedPatternPlayer`

When `trigger(long_tail)` is called, `LedPatternPlayer` launches `PlaySeq` to emit a double flash (`ON → OFF → ON`), forks `DoneFlash.invoke(...)` in parallel to pulse a completion indicator LED, and finishes cleanly:

<!-- nsx-doc-test: group=ch04-led-seq path=src/LedPatternPlayer.nsx top=LedPatternPlayer verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare LedPatternPlayer {
    input long_tail;
    output led;
    output busy, done_led;
    func_in trigger(long_tail);
}

module LedPatternPlayer {
    reg tail_cfg = 1'b0;
    reg notify_tag = 1'b0;
    reg led_r = 1'b0;
    reg done_r = 1'b0;
    proc_name PlaySeq(tail_cfg), DoneFlash(notify_tag);

    // Launch PlaySeq when triggered while idle
    func trigger {
        if (~PlaySeq & ~DoneFlash) {
            PlaySeq(long_tail);
        }
    }

    // Sequential procedure: advances 1 step block per clock cycle
    proc PlaySeq seq {
        {
            // Step 1: First flash ON
            led_r := 1'b1;
        }
        {
            // Step 2: Blank pause OFF
            led_r := 1'b0;
        }
        {
            // Step 3: Second flash ON & fork completion indicator procedure
            led_r := 1'b1;
            DoneFlash.invoke(tail_cfg);
        }
        {
            // Step 4: Turn off main sequence and stop
            led_r := 1'b0;
            finish();
        }
    }

    // Pulse secondary completion LED for 1 cycle and finish
    proc DoneFlash seq {
        {
            done_r := 1'b1;
        }
        {
            done_r := 1'b0;
            finish();
        }
    }

    // Extend main LED tail glow during DoneFlash when triggered with long_tail=1
    led = led_r | (notify_tag & DoneFlash);
    busy = PlaySeq;
    done_led = done_r;
}
```

::: details Bundled Testbench (tests/TbLedPatternPlayer.nsx)
<!-- nsx-doc-test: group=ch04-led-seq path=tests/TbLedPatternPlayer.nsx -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare TbLedPatternPlayer simulation {}

module TbLedPatternPlayer {
    LedPatternPlayer dut;

    _init {
        seq {
            // Trigger double-flash sequence with extended tail (long_tail = 1)
            dut.trigger(1'b1);
            { _display("step1: busy=%b led=%b done_led=%b", dut.busy, dut.led, dut.done_led); }
            { _display("step2: busy=%b led=%b done_led=%b", dut.busy, dut.led, dut.done_led); }
            { _display("step3: busy=%b led=%b done_led=%b", dut.busy, dut.led, dut.done_led); }
            { _display("step4: busy=%b led=%b done_led=%b", dut.busy, dut.led, dut.done_led); }
            { _display("step5: busy=%b led=%b done_led=%b", dut.busy, dut.led, dut.done_led); }
            _delay(1);
            _display("idle : busy=%b led=%b done_led=%b", dut.busy, dut.led, dut.done_led);
            _finish;
        }
    }
}
```
:::

<StudioLink target="ch04-led-seq" title="Chapter 4-A: Blink Pattern Player (LedPatternPlayer) Activity Flowchart" top="LedPatternPlayer" autorun="diagram" />

<StudioLink target="ch04-led-seq" title="Chapter 4-B: Blink Pattern Player (LedPatternPlayer) Multi-Cycle Waveforms" top="LedPatternPlayer" autorun="sim" label="▶ Simulate Blink Sequence Waveforms in Web Studio" />

## 4. Activity Steps (`ACTIVITY`) & Procedure Flow (`FLOW`)

In Web Studio's **ACTIVITY** view, `proc PlaySeq` displays `Step 1` → `next clk` → `Step 2` → `Step 3` → `Step 4` vertically so you can trace every cycle's register update. Clicking **FLOW** (`nsx diagram --kind flow`) switches to the procedure interaction graph showing `trigger` → `PlaySeq` → parallel `DoneFlash` → `finish()`.

Next, Chapter 5 uses built-in Bitwuzla SMT formal verification to catch and fix a subtle **dual-write conflict when an automatic blink timer and a manual Off button fire on the same clock cycle**!
