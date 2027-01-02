<!-- SPDX-License-Identifier: Apache-2.0 -->
# 第 3 章：有限状态机（FSM）与波形可视化（LED 点灯模式切换）

手电筒与智能设备的 LED 指示灯通常在每次按下按钮时循环切换模式：**熄灭（`MODE_OFF`）→ 慢速闪烁（`MODE_SLOW`）→ 快速闪烁（`MODE_FAST`）→ 常亮（`MODE_SOLID`）→ 熄灭**。

这种“根据当前所处模式决定行为，并在条件满足时迁移至下一模式”的控制电路，使用 NSX 内置状态机语法（`state_name`、`first_state`、`state`、`goto`）即可简洁安全地实现。

## 1. FSM 的四个关键字

- **`state_name MODE_OFF, MODE_SLOW, MODE_FAST, MODE_SOLID;`**  
  声明状态机包含的所有状态名。
- **`first_state MODE_OFF;`**  
  指定复位后的初始状态（省略时取第一个状态名）。
- **`state MODE_SLOW { ... }`**  
  定义仅在处于 `MODE_SLOW` 状态的周期执行的行为。
- **`goto MODE_FAST;`**  
  在下一个时钟上升沿迁移至 `MODE_FAST`；未执行 `goto` 的周期保持当前状态。

> [!TIP]
> `nsx lint` 的静态检查（`W5004`）会自动检测从初始态不可达的状态或无任何 `goto` 出边的死锁状态。请记得在最后一个模式（`MODE_SOLID`）通过 `goto MODE_OFF;` 回到初始态。

## 2. 四模式切换 LED 控制器 `LedModeFsm`

下面实现每次 `mode_btn` 为 `1` 时依次循环切换四种点灯模式的 `LedModeFsm`：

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

    // 模式 0：熄灭待机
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

    // 模式 1：慢速闪烁（每 2 周期翻转）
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

    // 模式 2：快速闪烁（每周期翻转）
    state MODE_FAST {
        if (mode_btn) {
            led_r := 1'b1;
            goto MODE_SOLID;
        } else {
            led_r := ~led_r;
        }
    }

    // 模式 3：常亮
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

::: details 随附测试平台（tests/TbLedModeFsm.nsx）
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
            // 1. 按下按钮 -> MODE_SLOW（观察 4 周期慢闪）
            { btn_r := 1'b1; }
            { btn_r := 1'b0; }
            _delay(4);
            _display("SLOW mode: active=%b led=%b", dut.active, dut.led);

            // 2. 按下按钮 -> MODE_FAST（观察 3 周期快闪）
            { btn_r := 1'b1; }
            { btn_r := 1'b0; }
            _delay(3);
            _display("FAST mode: active=%b led=%b", dut.active, dut.led);

            // 3. 按下按钮 -> MODE_SOLID（观察 2 周期常亮）
            { btn_r := 1'b1; }
            { btn_r := 1'b0; }
            _delay(2);
            _display("SOLID mode: active=%b led=%b", dut.active, dut.led);

            // 4. 按下按钮 -> 返回 MODE_OFF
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

<StudioLink target="ch03-led-fsm" title="第 3 章-A：四模式 LED 控制器 (LedModeFsm) 行为流程图与状态转移图" top="LedModeFsm" autorun="diagram" />

<StudioLink target="ch03-led-fsm" title="第 3 章-B：四模式 LED 控制器 (LedModeFsm) 带状态名波形仿真" top="LedModeFsm" autorun="sim" label="▶ 在 Web Studio 中查看模式迁移与闪烁波形" />

## 3. 状态转移图与符号状态名波形联动

1. **ACTIVITY 与 FSM 双视图**：默认 **ACTIVITY** 视图展示各 `state` 内部判断流程，点击图上方 **FSM** 按钮即可切换为 `MODE_OFF` → `MODE_SLOW` → `MODE_FAST` → `MODE_SOLID` → `MODE_OFF` 的状态转移环图；点击状态节点即可跳转至对应源码行。
2. **直接可读的状态名波形**：波形视图中的 `FSM` 行直接显示 **`MODE_OFF` → `MODE_SLOW` → `MODE_FAST` → `MODE_SOLID`** 名称，与下方 `led` 闪烁频率变化一目了然地对应。

下一章将使用过程（`proc`）与顺序块（`seq`），实现收到触发后**按步骤自动播放双闪信标图案并自动停止**的序列控制器。
