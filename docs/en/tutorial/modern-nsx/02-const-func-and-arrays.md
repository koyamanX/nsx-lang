<!-- SPDX-License-Identifier: Apache-2.0 -->
# Chapter 2: `const func`, `const for`, and Arrays (Multi-Channel LED PWM Bank)

In Classic NSX, repeating channels or lanes required preprocessor `#define` macros together with `integer` / `generate`. Modern NSX replaces that boilerplate with scoped **`const` declarations, pure `const func`, `const if` / `const for`, generalized arrays, control port arrays, and runtime dynamic indexing**—all with zero cycle overhead.

## 1. `const`, `_clog2` / `_widthof`, and Pure `const func`

- **`const` and type queries**: `const CHANNELS = 4;`, `const CH_W = _clog2(CHANNELS);`, and `_widthof(T_or_signal)` compute bit widths and array sizes safely at elaboration time (`const` declarations inside `declare` are automatically visible in the matching `module`).
- **Pure `const func`**: Extracts stateless logic without registers, `:=`, `proc` launches, or recursion.
  - When all arguments are compile-time constants, calls fold at elaboration time (e.g., `const MAX_DUTY = max_level(DUTY_W);`).
  - When given runtime signals, calls inline into zero-cycle combinational hardware (use `<Type> variable tmp = ...;` for local temporaries).

> [!TIP]
> A runtime `const func` call cannot appear directly inside an `alt` or loop guard (`E4035`). Bind it to a `wire` first or use it on the right-hand side of `=` / `:=`.

## 2. `const if` / `const for`, Generalized Arrays, and Dynamic Indexing

- **`const for (ch in 0 .. CHANNELS) { ... }`** (or inclusive `0 ..= 3`): Binds an immutable compile-time integer `ch` and unrolls declarations, wiring, and control handlers with zero clock cycles.
- **`const if (ENABLE_OPT) { ... } else { ... }`**: Unselected branches are excluded from name resolution and type checking, cleanly toggling optional ports and storage.
- **Generalized & control port arrays**:
  - Declare signal arrays via `bit<8> reg duty_r[CHANNELS] = 0;` (or `reg duty_r[CHANNELS][8] = 0;`).
  - Declare control port arrays via `func_in boost_ch[CHANNELS]();` (bound argument/return ports must also be arrays of length `CHANNELS`, or `E4034` is reported).
- **Runtime dynamic indexing**: Read `duty_r[rd_ch]` and update a single element with `duty_r[sel_ch] := ...;` (out-of-bounds indices update no element: `NSX-8.7-005`).

## 3. Modern NSX `proc_name` Formal Register Ownership

In Modern NSX strict mode (`--compat=strict`), any register bound as a formal parameter of `proc_name` is **exclusively owned** by that procedure:

- The same register cannot be bound to multiple `proc_name` formal slots.
- Directly writing `:=` to a `proc_name`-owned register outside procedure invocation is rejected at compile time with **`E4012`**.

### Compile-Time Ownership Violation Example (`E4012`)

<!-- nsx-doc-test: edition=1.1 expect-compile-error=E4012 -->
```nsx
// SPDX-License-Identifier: Apache-2.0
// [Compile Error E4012] Direct := write to a register owned by proc_name Worker
declare BadProcOwner {
    input bit<4> req_v;
    func_in start(req_v);
    func_in clobber(req_v);
    output bit<4> out_v;
}

module BadProcOwner {
    bit<4> reg arg_r = 4'd0;
    proc_name Worker(arg_r);

    func start {
        if (~Worker) {
            Worker(req_v);
        }
    }

    func clobber {
        arg_r := req_v; // Error E4012 (NSX-8.11-001): cannot write directly to Worker's owned register
    }

    proc Worker {
        finish();
    }

    out_v = arg_r;
}
```

## 4. Runnable Circuit: 4-Channel LED PWM Dimmer Bank (`LedPwmBank`)

This module combines `const`, `_clog2`, compile-time & combinational `const func`, `const for`, a control port array (`func_in boost_ch[CHANNELS]()`), dynamic runtime array reads/writes, and an ownership-clean `proc FadeStep`:

<!-- nsx-doc-test: edition=1.1 group=ed11-ch02-pwm path=src/LedPwmBank.nsx top=LedPwmBank verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
const CHANNELS = 4;
const CH_W = _clog2(CHANNELS);
const DUTY_W = 4;
const BOOST_STEP = 2;

const func max_level(integer bits) : integer {
    return (1 << bits) - 1;
}

const func sat_add4(bit<DUTY_W> cur, bit<DUTY_W> delta) : bit<DUTY_W> {
    bit<5> variable wide = bit<5>'(cur) + bit<5>'(delta);
    return if (wide[4]) 4'hF else wide[3:0];
}

declare LedPwmBank {
    const MAX_DUTY = max_level(DUTY_W);
    input bit<CH_W> sel_ch;
    input bit<CH_W> rd_ch;
    input bit<DUTY_W> new_duty;
    func_in write_duty(sel_ch, new_duty);
    func_in boost_ch[CHANNELS]();
    func_in fade_one(sel_ch);
    output bit leds[CHANNELS];
    output bit<DUTY_W> cur_duty;
    output bit fading;
}

module LedPwmBank {
    bit<DUTY_W> reg pwm_cnt = 4'd0;
    bit<DUTY_W> reg duty_r[CHANNELS] = 0;
    bit<CH_W> reg fade_ch_r = 2'd0;
    bit<DUTY_W> wire target_duty;
    bit wire any_boost;
    proc_name FadeStep(fade_ch_r);

    pwm_cnt := pwm_cnt + 4'd1;
    any_boost = boost_ch[0] | boost_ch[1] | boost_ch[2] | boost_ch[3];

    func fade_one {
        if (~FadeStep) {
            FadeStep(sel_ch);
        }
    }

    target_duty = duty_r[fade_ch_r];

    // Centralize all updates to duty_r in one alt block so SMT proves zero write conflicts
    alt {
        FadeStep : {
            if (target_duty != 4'd0) {
                duty_r[fade_ch_r] := target_duty - 4'd1;
            }
        }
        write_duty : {
            duty_r[sel_ch] := if (new_duty > bit<DUTY_W>'(MAX_DUTY)) bit<DUTY_W>'(MAX_DUTY) else new_duty;
        }
        any_boost : {
            const for (ch in 0 .. CHANNELS) {
                if (boost_ch[ch]) {
                    duty_r[ch] := sat_add4(duty_r[ch], bit<DUTY_W>'(BOOST_STEP));
                }
            }
        }
    }

    proc FadeStep {
        finish();
    }

    const for (ch in 0 .. CHANNELS) {
        leds[ch] = (pwm_cnt < duty_r[ch]);
    }

    cur_duty = duty_r[rd_ch];
    fading = FadeStep;
}
```

::: details Bundled Testbench (tests/TbLedPwmBank.nsx)
<!-- nsx-doc-test: edition=1.1 group=ed11-ch02-pwm path=tests/TbLedPwmBank.nsx -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare TbLedPwmBank simulation {}

module TbLedPwmBank {
    bit<2> reg probe_ch = 2'd0;
    LedPwmBank dut;

    dut.rd_ch = probe_ch;

    _init {
        seq {
            // Dynamically write 13 to channel 1
            { dut.write_duty(2'd1, 4'd13); probe_ch := 2'd1; }
            _delay(1);
            if (dut.cur_duty != 4'd13) {
                _stop("write_duty mismatch");
            }
            _display("ch1 after write=%d", dut.cur_duty);

            // Control port array boost_ch[1]() adds +2 -> saturates at 15
            dut.boost_ch[1]();
            _delay(1);
            if (dut.cur_duty != 4'd15) {
                _stop("boost_ch saturate mismatch");
            }
            _display("ch1 after boost=%d", dut.cur_duty);

            // FadeStep procedure decrements 15 -> 14
            dut.fade_one(2'd1);
            _delay(2);
            if (dut.cur_duty != 4'd14) {
                _stop("fade_one mismatch");
            }
            _display("ch1 after fade=%d leds0=%b leds1=%b", dut.cur_duty, dut.leds[0], dut.leds[1]);
            _finish;
        }
    }
}
```
:::

<StudioLink target="ed11-ch02-pwm" edition="1.1" title="Modern NSX Ch 2-A: LedPwmBank (SMT Proof PROVED)" top="LedPwmBank" autorun="verify" expect-verify="PROVED" label="▶ Verify Safety Proof in Web Studio" />

<StudioLink target="ed11-ch02-pwm" edition="1.1" title="Modern NSX Ch 2-B: LedPwmBank (4-State Simulation)" top="LedPwmBank" autorun="sim" label="▶ Run PWM Bank Waveform in Web Studio" />

In [Chapter 3](./03-generics-protocols-and-packages.md), you will explore **generics (monomorphization), protocol conformance, multi-package `pub` / `import`**, and pure NSL transpilation via **`--emit-nsl`**.
