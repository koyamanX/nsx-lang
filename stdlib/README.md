<!-- SPDX-License-Identifier: Apache-2.0 -->
# NSX Standard Core IP Library (`nsx-std 1.0`)

`stdlib/` provides the `nsx-std 1.0` core synthesizable IP packages written in strict NSX 1.0 (`edition = "1.0"`). Every synthesis module in `stdlib/` passes `nsx fmt --check`, `nsx lint --deny-warnings`, `nsx test`, SystemVerilog code generation (`nsx build`), and unbounded SMT k-induction safety proof (`nsx verify --prove`, verifying `V6001..V6005`).

## Packages Overview

| Directory | Package Name (`nsx.toml`) | Header (`include/`) | Synthesis Modules |
| --- | --- | --- | --- |
| `stdlib/fifo` | `nsx_std_fifo` | `fifo.nsxh` | `SyncFifo` |
| `stdlib/arbiter` | `nsx_std_arbiter` | `arbiter.nsxh` | `FixedArbiter`, `RoundRobinArbiter` |
| `stdlib/sram` | `nsx_std_sram` | `sram.nsxh` | `Sram1RW`, `Sram1R1W` |
| `stdlib/sync` | `nsx_std_sync` | `sync.nsxh` | `Sync2FF`, `Sync2FFBus` |
| `stdlib/io` | `nsx_std_io` | `io.nsxh` | `UartTx`, `UartRx`, `SpiMaster` |
| `stdlib/fifo11` | `nsx_std_fifo_1_1` | *(Edition 1.1 `import`)* | `SyncFifo<T, const DEPTH>` |
| `stdlib/arbiter11` | `nsx_std_arbiter_1_1` | *(Edition 1.1 `import`)* | `FixedArbiter<const N>`, `RoundRobinArbiter<const N>` |

## Consuming `stdlib/` via `[dependencies]`

Add the required packages to your project's `nsx.toml` (the dependency key must match the target package's `[package].name`):

```toml
[package]
name = "my_soc"
version = "0.1.0"
edition = "1.0"

[build]
sources = ["src/top.nsx"]
top = "MySocTop"

[dependencies]
nsx_std_fifo = { path = "../stdlib/fifo" }
nsx_std_arbiter = { path = "../stdlib/arbiter" }
nsx_std_sram = { path = "../stdlib/sram" }
nsx_std_sync = { path = "../stdlib/sync" }
nsx_std_io = { path = "../stdlib/io" }
```

Downstream modules can either `#include "<pkg>.nsxh"` (e.g. `#include "fifo.nsxh"`) or directly instantiate the exported modules (`SyncFifo`, `RoundRobinArbiter`, `Sram1R1W`, `Sync2FF`, `UartTx`, `UartRx`, `SpiMaster`) with optional `param_int` overrides such as `SyncFifo rx_q(DATA_W = 8, ADDR_W = 4);`.

> **Installed Toolchain Path**: Prebuilt NSX release archives (`.tar.gz` / `.zip`), Linux system packages (`.deb` / `.rpm`), and the official container image bundle `stdlib/` under `<prefix>/share/nsx/stdlib/<pkg>` (e.g. `/usr/share/nsx/stdlib/fifo` on Debian/Ubuntu/Fedora or `/usr/local/share/nsx/stdlib/fifo` in Docker).

## Module Reference & Formal Guarantees

### 1. `nsx_std_fifo` (`stdlib/fifo`)
- **`SyncFifo`** (`param_int DATA_W = 8`, `param_int ADDR_W = 2`; depth `1 << ADDR_W`):
  - **Ports**: `input enq, deq`, `input wdata[DATA_W]`, `output rdata[DATA_W]`, `output full, empty`, `output count[ADDR_W + 1]`.
  - **Semantics**: Show-ahead (first-word-fall-through) synchronous FIFO. Supports simultaneous `enq` + `deq` on the same clock cycle when non-empty (including when `full == 1`, popping the oldest entry while writing `wdata` into the freed slot with `count` unchanged). Asserting `deq` when `empty == 1` is ignored; asserting `enq` when `full == 1` without `deq` is ignored.

### 2. `nsx_std_arbiter` (`stdlib/arbiter`)
- **`FixedArbiter`** (`param_int N = 4`):
  - **Ports**: `input req[N]`, `output gnt[N]`, `output valid`.
  - **Semantics**: Combinational fixed-priority one-hot arbiter (`req[0]` highest priority, `req[N - 1]` lowest).
- **`RoundRobinArbiter`** (`param_int N = 4`):
  - **Ports**: `input req[N]`, `input ack`, `output gnt[N]`, `output valid`.
  - **Semantics**: Thermometer-mask fair round-robin one-hot arbiter. Holds the active grant across stall cycles (`ack == 0`) while the granted requester keeps asserting `req`, and rotates priority past the granted requester on `ack & valid`, guaranteeing zero starvation.

### 3. `nsx_std_sram` (`stdlib/sram`)
- **`Sram1RW`** (`param_int DATA_W = 8`, `param_int ADDR_W = 4`; depth `1 << ADDR_W`):
  - **Ports**: `input ce, we`, `input addr[ADDR_W]`, `input wdata[DATA_W]`, `output rdata[DATA_W]`.
  - **Semantics**: Single-port synchronous BRAM-inferable SRAM wrapper with write-first registered `rdata` when `ce == 1` and output hold when `ce == 0`.
- **`Sram1R1W`** (`param_int DATA_W = 8`, `param_int ADDR_W = 4`; depth `1 << ADDR_W`):
  - **Ports**: `input we, re`, `input waddr[ADDR_W]`, `input wdata[DATA_W]`, `input raddr[ADDR_W]`, `output rdata[DATA_W]`.
  - **Semantics**: Simple dual-port synchronous SRAM wrapper with independent write and read ports, registered `rdata` hold when `re == 0`, and deterministic write-first forwarding on same-cycle `waddr == raddr` collisions.

### 4. `nsx_std_sync` (`stdlib/sync`)
- **`Sync2FF`**:
  - **Ports**: `input d`, `output q`.
  - **Semantics**: Single-bit 2-stage flip-flop CDC synchronizer initialized to `0` on reset with exact 2-cycle propagation latency.
- **`Sync2FFBus`** (`param_int WIDTH = 8`):
  - **Ports**: `input d[WIDTH]`, `output q[WIDTH]`.
  - **Semantics**: Multi-bit 2-stage flip-flop synchronizer initialized to `0` on reset (intended for Gray-coded pointers or quasi-static signals).

### 5. `nsx_std_io` (`stdlib/io`)
- **`UartTx`** (`param_int CLKS_PER_BIT = 4`, `param_int DIV_W = 16`):
  - **Parameter Constraints**: `CLKS_PER_BIT >= 1`, `DIV_W >= 1`, and `CLKS_PER_BIT <= (1 << DIV_W)` (enforced at elaboration).
  - **Ports**: `input start`, `input tx_data[8]`, `output tx`, `output busy, done`.
  - **Semantics**: 8N1 serial transmitter (idle high, 1 start bit, 8 LSB-first data bits, 1 stop bit). Completing `TX_STOP` pulses `done`, clears `busy`, and returns to `TX_IDLE`, accepting the next byte on the following clock (back-to-back framing with 1 idle high clock in `TX_IDLE` between frames, i.e., `10 * CLKS_PER_BIT + 1` clocks between consecutive frame starts).
- **`UartRx`** (`param_int CLKS_PER_BIT = 4`, `param_int DIV_W = 16`):
  - **Parameter Constraints**: `CLKS_PER_BIT >= 2`, `DIV_W >= 1`, and `CLKS_PER_BIT <= (1 << DIV_W)` (enforced at elaboration).
  - **Ports**: `input rx`, `output rx_data[8]`, `output rx_valid, busy, frame_err`.
  - **Semantics**: 8N1 serial receiver with internal 2-FF input synchronization, mid-bit start-bit glitch rejection, mid-bit data/stop oversampling, and framing-error reporting.
- **`SpiMaster`** (`param_int CLK_DIV = 2`, `param_int DIV_W = 8`):
  - **Parameter Constraints**: `CLK_DIV >= 1`, `DIV_W >= 1`, and `CLK_DIV <= (1 << DIV_W)` (enforced at elaboration).
  - **Ports**: `input start`, `input tx_data[8]`, `input miso`, `output rx_data[8]`, `output busy, done`, `output cs_n, sclk, mosi`.
  - **Semantics**: SPI Mode 0 (`CPOL = 0, CPHA = 0`) 8-bit MSB-first full-duplex master with half-period clock divider `CLK_DIV`.

## Formal Proof Guarantees (`nsx verify --prove`)

Every module in `nsx-std 1.0` is proved for all reachable cycles via SMT k-induction (`PROVED`) against all implicit NSX safety invariants:
- **`V6001`**: No simultaneous conflicting synchronous register writes.
- **`V6002`**: No simultaneous conflicting FSM state transitions.
- **`V6003`**: No simultaneous conflicting memory writes.
- **`V6004`**: No out-of-bounds memory read or write (all memory wrappers enforce power-of-two depth `1 << ADDR_W`).
- **`V6005`**: No conflicting combinational multi-driver hazards.
