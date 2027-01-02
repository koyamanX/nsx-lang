<!-- SPDX-License-Identifier: Apache-2.0 -->
# 第 2 章：寄存器、定时器与控制端口（自动闪烁 LED）

第 0 章的 `BlinkLed` 需要外部手动调用 `toggle()` 才会翻转，第 1 章则是实时响应开关的组合电路。要在真实硬件中让 LED 自动持续闪烁，需要一个**对时钟计数并在达到设定周期时自动翻转 LED 的分频定时器（计数器）**。

本章结合状态寄存器 `reg` 与控制端口 **`func_in` / `func_out`**，实现可在线修改闪烁速度的自动闪烁电路 `AutoBlinkLed`。

## 1. 单相同步模型：隐式时钟 `m_clock` 与复位 `p_reset`

在普通模块中，编译器自动生成时钟端口 `m_clock` 与复位端口 `p_reset` 并自动连接至所有寄存器与子实例，省去了重复编写 `always_ff @(posedge clk or posedge rst)` 的样板代码。

- **默认配置**：时钟上升沿同步、高电平有效异步复位（可在 `nsx.toml` 或 `nsxc` 选项中全局切换）。
- 仅在需要显式连接既有 Verilog/SystemVerilog IP 或自定义时钟域时使用 `declare M interface { ... }`。

## 2. 寄存器 `reg` 与同步更新 `:=`

- `reg timer_r[4] = 4'd0;` 声明复位初值为 `0` 的 4 位计数寄存器。
- **同步更新 `timer_r := timer_r + 4'd1;`** 基于当前周期的值计算 `+ 1`，并在**下一个时钟上升沿**锁存更新。
- 未执行 `:=` 的周期内，寄存器自动保持当前值。

## 3. 带 `func_in` / `func_out` 的自动闪烁定时器 `AutoBlinkLed`

控制端口将控制触发信号与数据参数绑定在一起：

- **`func_in set_period(new_period);`**：父模块调用 `dut.set_period(4'd1);` 时，在同一周期向 `new_period` 传入数值并触发 `set_period == 1`。
- **`func_out blinked(led);`**：当定时器计满翻转 LED 时调用 `blinked(~led_r);`，输出新 LED 状态的同时向父模块发出翻转事件脉冲。

<!-- nsx-doc-test: group=ch02-auto-blink path=src/AutoBlinkLed.nsx top=AutoBlinkLed verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare AutoBlinkLed {
    input new_period[4];
    input run_en;
    output led;
    func_in clear();
    func_in set_period(new_period);
    func_out blinked(led);
}

module AutoBlinkLed {
    reg period_r[4] = 4'd2;
    reg timer_r[4] = 4'd0;
    reg led_r = 1'b0;
    wire tick_wrap;

    // 运行使能（run_en）期间计数值达到设定周期时记满
    tick_wrap = run_en & (timer_r >= period_r);

    // 更新闪烁周期寄存器（clear 优先）
    alt {
        clear : period_r := 4'd2;
        set_period : period_r := new_period;
    }

    // 更新定时器与 LED 状态寄存器
    alt {
        clear : {
            timer_r := 4'd0;
            led_r := 1'b0;
        }
        set_period : {
            timer_r := 4'd0;
        }
        tick_wrap : {
            timer_r := 4'd0;
            led_r := ~led_r;
        }
        run_en : {
            timer_r := timer_r + 4'd1;
        }
    }

    // 翻转周期通过 func_out 通知父模块，其余周期输出当前 led_r
    if (~clear & ~set_period & tick_wrap) {
        blinked(~led_r);
    } else {
        led = led_r;
    }
}
```

::: details 随附测试平台（tests/TbAutoBlinkLed.nsx）
<!-- nsx-doc-test: group=ch02-auto-blink path=tests/TbAutoBlinkLed.nsx -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare TbAutoBlinkLed simulation {}

module TbAutoBlinkLed {
    reg en_r = 1'b0;
    reg blink_events[4] = 4'd0;
    AutoBlinkLed dut;

    dut.run_en = en_r;

    // 每次触发 dut.blinked 时统计翻转次数
    func dut.blinked {
        blink_events := blink_events + 4'd1;
        _display("event #%d -> led=%b", blink_events + 4'd1, dut.led);
    }

    _init {
        seq {
            // 设为每 2 周期翻转一次（period = 1）并启动自动闪烁
            { dut.set_period(4'd1); en_r := 1'b1; }
            _delay(8);
            _display("total blinks=%d current led=%b", blink_events, dut.led);
            _finish;
        }
    }
}
```
:::

<StudioLink target="ch02-auto-blink" title="第 2 章-A：自动闪烁定时器 (AutoBlinkLed) 行为流程图与框图" top="AutoBlinkLed" autorun="diagram" />

<StudioLink target="ch02-auto-blink" title="第 2 章-B：自动闪烁定时器 (AutoBlinkLed) 四值波形仿真" top="AutoBlinkLed" autorun="sim" label="▶ 在 Web Studio 中运行自动闪烁波形" />

## 4. 流程图与结构框图阅读要点

1. **行为流程图（`ACTIVITY`）与结构框图（`BLOCK`）**：默认 **ACTIVITY** 视图展示周期更新、定时计数与 `blinked` 通知每周期并行运行；点击图上方 **BLOCK** 切换至框图时，数据端口（`new_period`, `run_en`, `led`）为**实线**，控制端口（`clear`, `set_period`, `blinked`）为**虚线**。
2. **测试平台自动隔离**：标记为 `simulation` 的模块仅用于仿真，执行 `nsx build` 生成可综合 SystemVerilog 时会自动排除。

下一章将利用有限状态机（FSM），让 LED 每次按下按钮时依次切换 **“熄灭 → 慢闪 → 快闪 → 常亮”** 四种模式！
