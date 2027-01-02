<!-- SPDX-License-Identifier: Apache-2.0 -->
# 7. Testbenches (`simulation`) & Simulation Built-ins

This chapter covers authoring self-checking `declare ... simulation` testbenches and every simulation-only construct and built-in function.

## `simulation` Module Structure & Pass/Fail Rules

```text
declare TbMyModule simulation { }
module TbMyModule {
    MyModule dut;
    ...
}
```

- Register testbench files under `[test].sources` in `nsx.toml` so they stay separate from synthesizable RTL (`[build].sources`).
- `nsx test` discovers and executes all package `simulation` modules in parallel:
  - **PASS**: Reaches `_finish()` within `--max-cycles` with no runtime errors or memory write hazards.
  - **FAIL**: Hits `_stop()`, encounters a memory hazard/error, or exceeds `--max-cycles`.
- Instantiate both default and non-default parameter overrides (e.g., `Dut u_narrow(W = 4);`) to verify parameterization.

## Simulation Built-ins Reference

| Construct / Built-in | Semantics |
| --- | --- |
| `_init { ... }` | Runs once immediately after simulation start (`EBNF-077`) |
| `_delay(N);` | Waits `N` positive integer cycles inside `seq` (`EBNF-078`) |
| `_display(fmt, ...);` | Formatted print with trailing newline (`EBNF-075`) |
| `_write(fmt, ...);` | Formatted print without newline |
| `_monitor(fmt, e1, ...);` | Automatically prints whenever any monitored expression changes |
| `_finish([fmt, ...]);` | Optional message + PASS termination |
| `_stop([fmt, ...]);` | Optional message + FAIL halt (assertion failure) |
| `_readmemb("f", mem);` | Loads binary text image into `mem` (`EBNF-076`) |
| `_readmemh("f", mem);` | Loads hex text image into `mem` (`EBNF-076`) |
| `_time` / `_time()` | 64-bit current simulation cycle counter (`EBNF-096`) |
| `_random` | Deterministic 32-bit pseudo-random value (`EBNF-096`) |

Format specifiers: `%b`, `%o`, `%d`, `%x` / `%h`, `%s`, and `%%`. Example memory preload inside `_init`:

```text
mem rom[4][8];
_init {
    _readmemh("firmware.hex", rom);
}
```

## Example: Self-Checking Testbench (`TbCounter4`)

<!-- nsx-doc-test: id=ref06 top=TbCounter4 -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare Counter4 {
    func_in tick();
    output count[4];
}

module Counter4 {
    reg c[4] = 4'd0;

    func tick {
        c := c + 4'd1;
    }

    count = c;
}

declare TbCounter4 simulation {
}

module TbCounter4 {
    Counter4 dut;
    reg launched = 1'b0;
    reg rnd_sample[8] = 8'h00;
    proc_name Bench();

    _init {
        _monitor("mon t=%d count=%d", _time(), dut.count);
    }

    if (~launched) {
        launched := 1'b1;
        Bench();
    }

    proc Bench seq {
        rnd_sample := _random[7 : 0];
        dut.tick();
        dut.tick();
        _delay(2);
        if (dut.count != 4'd2) {
            _stop("mismatch: %d", dut.count);
        }
        _write("ok rnd=%x ", rnd_sample);
        _display("done at t=%d", _time());
        _finish();
    }
}
```

<StudioLink target="ref06" title="Ref 7: TbCounter4 (simulation testbench & built-ins)" top="TbCounter4" autorun="sim" />

### Running Simulation & Coverage

```sh
nsx test --coverage                         # Parallel test execution + line/guard/FSM coverage
nsx sim --top TbCounter4 --wave tb.vcd      # Single testbench with VCD/JSON waveform dump
nsx test --fast -j 4                        # Verilator-accelerated runs with SHA-256 caching
```
