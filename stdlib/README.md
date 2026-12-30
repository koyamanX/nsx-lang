<!-- SPDX-License-Identifier: Apache-2.0 -->
# NSX Standard Core IP Library (`nsx-std`)

`stdlib/` provides the synthesizable core IP packages written in NSX Edition 1.1 (`edition = "1.1"`). Every synthesis module in `stdlib/` passes `nsx fmt --check`, `nsx lint --deny-warnings`, `nsx test`, SystemVerilog & pure NSL code generation (`nsx build --emit-nsl`), and unbounded SMT k-induction safety proof (`nsx verify --prove`, verifying `V6001..V6005`).

## Packages Overview

| Directory | Package Name (`nsx.toml`) | Public Synthesis Modules |
| --- | --- | --- |
| `stdlib/fifo` | `nsx_std_fifo` | `SyncFifo<T = bit<8>, const DEPTH = 4>` |
| `stdlib/arbiter` | `nsx_std_arbiter` | `FixedArbiter<const N = 4>`, `RoundRobinArbiter<const N = 4>` |
| `stdlib/sram` | `nsx_std_sram` | `Sram1RW<T = bit<8>, const DEPTH = 16>`, `Sram1R1W<T = bit<8>, const DEPTH = 16>` |
| `stdlib/sync` | `nsx_std_sync` | `Sync2FF`, `Sync2FFBus<T = bit<8>>` |
| `stdlib/io` | `nsx_std_io` | `UartTx<const CLKS_PER_BIT = 4>`, `UartRx<const CLKS_PER_BIT = 4>`, `SpiMaster<const CLK_DIV = 2, const DATA_W = 8>` |

## Consuming `stdlib/` via `[dependencies]` and `import`

Add the required packages to your project's `nsx.toml`:

```toml
[package]
name = "my_soc"
version = "0.1.0"
edition = "1.1"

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

Import the `pub` modules in `.nsx` sources and instantiate them with generic arguments (or omit `<...>` to use the defaults):

```nsx
import nsx_std_fifo::SyncFifo;
import nsx_std_io::UartTx;

declare BufferedTx {
    input push;
    input data_in[8];
    output tx, full;
}

module BufferedTx {
    SyncFifo<bit<8>, 8> q;
    UartTx<4> phy;
    wire send;

    send = ~q.empty & ~phy.busy;
    q.enq = push;
    q.deq = send;
    q.wdata = data_in;
    phy.start = send;
    phy.tx_data = q.rdata;
    tx = phy.tx;
    full = q.full;
}
```
