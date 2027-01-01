<!-- SPDX-License-Identifier: Apache-2.0 -->
# 第 6 章：标准库集成（带命令队列与 UART 回执的智能 LED 控制器）

在循序渐进 LED 教程的最后一章，我们将从单模块扩展至**层次化设计（连接多个已验证模块）**。

NSX 1.0 随附全部通过 `nsx lint --deny-warnings` 与 `nsx verify --prove` 的标准核心 IP 库 **`nsx-std 1.0`（`stdlib/`）**。本章组合同步队列 **`SyncFifo`** 与串行发送器 **`UartTx`**，构建 **`SmartLedController`**：将主机连续下发的亮灯命令缓冲至 FIFO，依次更新 4 位 LED 灯组，并通过 8N1 UART 发回执行完成回执！

## 1. 在 `nsx.toml` 中引用标准库包

在 `nsx.toml` 的 `[dependencies]` 中声明所需标准包，并通过 `#include` 引入头文件（`.nsxh`）：

```text
smart_led/
├── nsx.toml
├── stdlib/
│   ├── fifo/
│   └── io/
├── src/
│   └── SmartLedController.nsx
└── tests/
    └── tb_smart_led.nsx
```

```toml
[package]
name = "smart_led"
version = "0.1.0"
edition = "1.0"

[build]
sources = ["src/SmartLedController.nsx"]
top = "SmartLedController"

[test]
sources = ["tests/tb_smart_led.nsx"]

[dependencies]
nsx_std_fifo = { path = "stdlib/fifo" }
nsx_std_io = { path = "stdlib/io" }
```

## 2. 使用 `SyncFifo` 与 `UartTx` 构建 `SmartLedController`

- **`SyncFifo(DATA_W = 8, ADDR_W = 2)`**：深度 4 字的直通式（FWFT）同步命令队列，`empty == 0` 时队首命令直接呈现在 `rdata` 上。
- **`UartTx(CLKS_PER_BIT = 2, DIV_W = 4)`**：8N1 串口发送器，空闲（`busy == 0`）时收到 `start == 1` 即发送 `tx_data`。

当 `~cmd_q.empty & ~status_tx.busy` 成立时，在同一周期弹出队首命令、以低 4 位更新 `leds_r` 并启动 UART 回执发送：

<!-- nsx-doc-test: group=ch06-smart-led path=src/SmartLedController.nsx stdlib=fifo,io top=SmartLedController verify-prove -->
```nsx [src/SmartLedController.nsx]
// SPDX-License-Identifier: Apache-2.0
#include "../stdlib/fifo/include/fifo.nsxh"
#include "../stdlib/io/include/io.nsxh"

declare SmartLedController {
    input cmd_push;
    input cmd_byte[8];
    output leds[4];
    output uart_tx;
    output fifo_full, fifo_empty, tx_busy, ack_done;
    output queued_count[3];
}

module SmartLedController {
    reg leds_r[4] = 4'b0000;
    wire apply_cmd;
    SyncFifo cmd_q(DATA_W = 8, ADDR_W = 2);
    UartTx status_tx(CLKS_PER_BIT = 2, DIV_W = 4);

    // 队列非空且 UART 空闲时立即应用下一条亮灯命令
    apply_cmd = ~cmd_q.empty & ~status_tx.busy;

    if (apply_cmd) {
        leds_r := cmd_q.rdata[3:0];
    }

    cmd_q.enq = cmd_push;
    cmd_q.deq = apply_cmd;
    cmd_q.wdata = cmd_byte;

    status_tx.start = apply_cmd;
    status_tx.tx_data = cmd_q.rdata;

    leds = leds_r;
    uart_tx = status_tx.tx;
    fifo_full = cmd_q.full;
    fifo_empty = cmd_q.empty;
    tx_busy = status_tx.busy;
    ack_done = status_tx.done;
    queued_count = cmd_q.count;
}
```

## 3. 突发命令仿真测试平台

连续 2 周期突发写入两条命令（`'A' = 8'h41` → 点亮 `0001`，`'F' = 8'h46` → 点亮 `0110`），仿真验证 LED 依次切换且两帧 UART 串口回执均发送完成：

::: details 随附测试平台（tests/tb_smart_led.nsx）
<!-- nsx-doc-test: group=ch06-smart-led path=tests/tb_smart_led.nsx -->
```nsx [tests/tb_smart_led.nsx]
// SPDX-License-Identifier: Apache-2.0
declare TbSmartLedController simulation {}

module TbSmartLedController {
    reg push_r = 1'b0;
    reg cmd_r[8] = 8'h00;
    reg ack_cnt[2] = 2'd0;
    SmartLedController dut;

    dut.cmd_push = push_r;
    dut.cmd_byte = cmd_r;

    if (dut.ack_done) {
        ack_cnt := ack_cnt + 2'd1;
        _display("UART ack #%d done -> leds=%b", ack_cnt + 2'd1, dut.leds);
    }

    _init {
        seq {
            // 连续突发写入 'A' (0x41 -> LED 0001) 与 'F' (0x46 -> LED 0110)
            { push_r := 1'b1; cmd_r := 8'h41; }
            { push_r := 1'b1; cmd_r := 8'h46; }
            { push_r := 1'b0; cmd_r := 8'h00; }
            // 等待两帧 8N1 UART 串行发送完成
            _delay(50);
            _display(
                "final leds=%b ack_cnt=%d fifo_empty=%b",
                dut.leds,
                ack_cnt,
                dut.fifo_empty
            );
            if ((ack_cnt == 2'd2) & dut.fifo_empty & (dut.leds == 4'b0110)) {
                _finish;
            } else {
                _stop;
            }
        }
    }
}
```
:::

## 4. 在 Web Studio 中查看层次框图、SMT 证明与 UART 波形

打开 Web Studio 后点击图上方 **BLOCK** 按钮，还可查看 `cmd_q : SyncFifo` 连接至 `status_tx : UartTx` 的**层次化结构框图**：

<StudioLink target="ch06-smart-led" title="第 6 章-A：SmartLedController + SyncFifo + UartTx 全层次 SMT 安全性证明" top="SmartLedController" active-file="src/SmartLedController.nsx" autorun="verify" expect-verify="PROVED" label="▶ 在 Web Studio 中执行全层次 SMT 证明" />

<StudioLink target="ch06-smart-led" title="第 6 章-B：SmartLedController LED 切换与 UART 串行波形仿真" top="SmartLedController" active-file="src/SmartLedController.nsx" autorun="sim" label="▶ 在 Web Studio 中查看 LED 与 UART 波形" />

恭喜！从最简 1 位 LED 闪烁电路出发，你已完成“NSX 基础”全部 7 章（第 0 章〜第 6 章）的学习。
