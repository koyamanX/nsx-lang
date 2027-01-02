<!-- SPDX-License-Identifier: Apache-2.0 -->
# Chapter 5: SMT Formal Verification & Conflict Detection (Timer vs. Off Button)

When an LED controller has both an **automatic blink timer** and a **manual force-off button**, one of hardware design's nastiest bugs can sneak in: **two conditions that fire at different times in casual tests happen to coincide on the exact same clock cycle, writing conflicting values to the LED register simultaneously**.

NSX 1.1 embeds the **Bitwuzla** SMT solver so `nsx verify` and `nsx verify --prove` mathematically check **every possible input timing combination with zero lines of testbench code**.

## 1. Two-Tier Defense: Compile-Time Checks & SMT Proofs

NSX prevents conflicting writes at two stages:

1. **Compile-Time Unconditional Conflict Errors (`E4031`–`E4033`)**  
   Unconditional parallel drives to the same `wire` / `output` (`E4031`), `reg` (`E4032`), or constant memory address (`E4033`) are rejected immediately at compile time.
2. **SMT Verification & Safety Proofs (`V6001`–`V6005`)**  
   Conditional conflicts—like pressing `off_btn` on the exact cycle `cnt == 3` wraps—are checked by `nsx verify`. Adding `--prove` (checking **"Prove"** in Web Studio) uses k-induction to prove (`PROVED`) that no conflict can ever occur across **infinite clock cycles**.

| Diagnostic Code | Automatically Verified Hardware Safety Property |
| --- | --- |
| `V6001` | Multiple write guards for the same `reg` are never simultaneously active outside reset |
| `V6002` | Multiple FSM `goto` transitions to distinct states are never simultaneously active |
| `V6003` | Multiple writes never target the same valid memory address in the same cycle |
| `V6004` | Memory reads/writes never access out-of-bounds addresses (`addr >= depth`) |
| `V6005` | Multiple guards never drive conflicting values onto the same `wire` / `output` |

### Compile-Time Unconditional Dual Drive (`E4031`) Example

Wiring two switches unconditionally onto `led` fails immediately in `nsxc --check` with `E4031`:

<!-- nsx-doc-test: expect-compile-error=E4031 -->
```nsx
// SPDX-License-Identifier: Apache-2.0
// [Compile Error E4031] Unconditional dual drive on the same LED output pin
declare UnconditionalLedConflict {
    input sw_a, sw_b;
    output led;
}

module UnconditionalLedConflict {
    led = sw_a;
    led = sw_b; // Error E4031: parallel unconditional drives to 'led'
}
```

## 2. Catching a Timer vs. Off-Button Conflict (`V6001`)

Now inspect `BlinkTimerBuggy`, which compiles cleanly yet hides a bug: the timer flip `if (run_en & (cnt == 2'd3))` and the manual off button `if (off_btn)` are written as **two independent `if` statements**.

In software (C/Python), the second `if` would overwrite the first. In hardware, **both `if` blocks evaluate in parallel on the same clock**—so if `off_btn == 1` arrives when `cnt == 3`, `led_r := ~led_r` and `led_r := 1'b0` collide head-on!

<!-- nsx-doc-test: group=ch05-led-conflict path=src/BlinkTimerBuggy.nsx top=BlinkTimerBuggy expect-verify-fail=V6001 -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare BlinkTimerBuggy {
    input run_en, off_btn;
    output led;
}

module BlinkTimerBuggy {
    reg cnt[2] = 2'd0;
    reg led_r = 1'b0;

    if (run_en) {
        cnt := cnt + 2'd1;
    }

    // Bug: if off_btn is pressed on the exact cycle cnt == 2'd3 wraps,
    // two parallel 'if' blocks write to led_r simultaneously! (V6001)
    if (run_en & (cnt == 2'd3)) {
        led_r := ~led_r;
    }
    if (off_btn) {
        led_r := 1'b0;
    }

    led = led_r;
}
```

::: details Bundled Testbench (tests/TbBlinkTimerBuggy.nsx — observe X corruption in 4-state Simulate)
<!-- nsx-doc-test: group=ch05-led-conflict path=tests/TbBlinkTimerBuggy.nsx -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare TbBlinkTimerBuggy simulation {}

module TbBlinkTimerBuggy {
    reg en_r = 1'b0;
    reg off_r = 1'b0;
    BlinkTimerBuggy dut;

    dut.run_en = en_r;
    dut.off_btn = off_r;

    _init {
        seq {
            // Advance cnt 0 -> 1 -> 2 -> 3, then press off_btn on the wrap cycle
            { en_r := 1'b1; off_r := 1'b0; }
            _delay(2);
            { en_r := 1'b1; off_r := 1'b1; }
            { en_r := 1'b0; off_r := 1'b0; }
            _delay(1);
            _display("after conflict: led=%b", dut.led);
            _finish;
        }
    }
}
```
:::

Click below to open **Web Studio**: Bitwuzla immediately reports `VIOLATED (V6001)` and **automatically switches to the counterexample waveform** showing `cnt == 3` and `off_btn == 1` colliding at the red violation marker. Switch to **Flow / Diagram** to see the two `if` blocks splitting into separate parallel lanes that both write `led_r :=`!

<StudioLink target="ch05-led-conflict" title="Chapter 5-A: [Counterexample Demo] Timer Wrap vs. Off Button Conflict (V6001)" top="BlinkTimerBuggy" autorun="verify" expect-verify="VIOLATED:V6001" label="▶ Inspect V6001 Counterexample Waveform in Web Studio" />

> [!WARNING]
> Try clicking **Simulate** in Web Studio as well: on the clock edge right after the collision, `led` collapses into red-hatched unknown **`X`**.

## 3. Fixing & Proving Safety with `alt` (`PROVED`)

To fix the conflict, combine the branches into a single **`alt` (priority selection)** block so `off_btn` explicitly takes priority over the timer wrap:

<!-- nsx-doc-test: group=ch05-led-proved path=src/BlinkTimerSafe.nsx top=BlinkTimerSafe verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare BlinkTimerSafe {
    input run_en, off_btn;
    output led;
}

module BlinkTimerSafe {
    reg cnt[2] = 2'd0;
    reg led_r = 1'b0;

    // alt gives off_btn strict top priority—no dual write can ever occur
    alt {
        off_btn : {
            cnt := 2'd0;
            led_r := 1'b0;
        }
        run_en & (cnt == 2'd3) : {
            cnt := 2'd0;
            led_r := ~led_r;
        }
        run_en : {
            cnt := cnt + 2'd1;
        }
    }

    led = led_r;
}
```

::: details Bundled Testbench (tests/TbBlinkTimerSafe.nsx)
<!-- nsx-doc-test: group=ch05-led-proved path=tests/TbBlinkTimerSafe.nsx -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare TbBlinkTimerSafe simulation {}

module TbBlinkTimerSafe {
    reg en_r = 1'b0;
    reg off_r = 1'b0;
    BlinkTimerSafe dut;

    dut.run_en = en_r;
    dut.off_btn = off_r;

    _init {
        seq {
            { en_r := 1'b1; off_r := 1'b0; }
            _delay(3);
            // Pressing off_btn on a wrap cycle cleanly turns LED off (0)
            { en_r := 1'b1; off_r := 1'b1; }
            { en_r := 1'b0; off_r := 1'b0; }
            _delay(1);
            _display("safe after simultaneous off_btn: led=%b", dut.led);
            _finish;
        }
    }
}
```
:::

<StudioLink target="ch05-led-proved" title="Chapter 5-B: [PROVED] Conflict-Free Priority Blink Timer" top="BlinkTimerSafe" autorun="verify" expect-verify="PROVED" label="▶ Verify SMT Safety Proof in Web Studio" />

```sh
nsx verify --prove --top BlinkTimerSafe src/BlinkTimerSafe.nsx
# => nsx verify: module 'BlinkTimerSafe' PROVED (mode=k-induction, bound=20, properties=2)
```

Congratulations! Starting from a minimal 1-bit LED blinker, you have completed all 6 chapters (Chapters 0–5) of the NSX Basics tutorial—covering combinational logic, automatic timers, mode-switching FSMs, blink sequencers, and SMT formal safety proofs.

<script setup lang="ts">
import { withBase } from 'vitepress';
const showV1_1 = __NSX_SHOW_V1_1_DOCS__;
</script>

## Next Steps

- <a v-if="showV1_1" :href="withBase('/en/tutorial/modern-nsx/01-types-enums-and-match.html')"><strong>Tutorial: Modern NSX</strong></a><span v-if="showV1_1"> — Learn NSX 1.1 extensions including <code>bit&lt;W&gt;</code>, <code>enum</code>, <code>match</code>, and generics</span>
- <a v-if="showV1_1" :href="withBase('/en/tutorial/riscv/')"><strong>Tutorial: RISC-V</strong></a><span v-if="showV1_1"> — Build and formally verify the Linux-capable RISC-V SoC "chibiV" in 5 chapters</span>
- **[Language Reference](../reference/index.md)** — Complete syntax, CLI, and 65-code diagnostics catalog
