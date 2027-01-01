<!-- SPDX-License-Identifier: Apache-2.0 -->
# 第 1 章：组合逻辑与 `alt` / `any`（开关控制与多路 LED 图案）

在第 0 章中，我们运行了翻转 1 位 LED 的最简电路 `BlinkLed`。从本章起，我们将**逐步扩展这个 LED 电路**，把它培养成一个功能完备的智能 LED 控制器。

本章将 LED 扩展为 4 颗（4 位），学习根据旋钮与开关即时改变亮灯图案的**组合逻辑**（`wire` 与 `=`），以及安全表达硬件条件分支的 **`alt`**（优先选择）与 **`any`**（并行选择）。

## 1. 多比特端口与组合驱动（LED 亮度条）

NSX 模块分为两部分编写：

1. **`declare M { ... }`（外部接口）**：声明输入输出引脚（`input`、`output`）与控制端口（`func_in`、`func_out`）。位宽用 `[4]` 指定，省略时默认为 **1 位**。
2. **`module M { ... }`（内部实现）**：先声明内部连线 `wire` 或寄存器 `reg`，随后编写行为逻辑。

我们先实现 `LedLevelBar`：接收 2 位亮度等级 `level[2]`（0〜3）与增强开关 `boost`（+1），实时点亮 4 位温度计式 LED 灯条 `led_bar[4]`：

<!-- nsx-doc-test: group=ch01-led-level path=src/LedLevelBar.nsx top=LedLevelBar verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare LedLevelBar {
    input level[2];
    input boost;
    output led_bar[4];
    output max_alert;
}

module LedLevelBar {
    wire total[3];

    // 显式位宽转换 3'(...) 扩展为 3 位相加，保留进位
    total = 3'(level) + 3'(boost);
    max_alert = (total >= 3'd3);

    // 通过条件表达式按等级实时点亮 LED 灯条
    led_bar =
        if (total == 3'd0) 4'b0000
        else if (total == 3'd1) 4'b0001
        else if (total == 3'd2) 4'b0011
        else if (total == 3'd3) 4'b0111
        else 4'b1111;
}
```

::: details 随附测试平台（tests/TbLedLevelBar.nsx）
<!-- nsx-doc-test: group=ch01-led-level path=tests/TbLedLevelBar.nsx -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare TbLedLevelBar simulation {}

module TbLedLevelBar {
    reg lv_r[2] = 2'd0;
    reg bst_r = 1'b0;
    LedLevelBar dut;

    dut.level = lv_r;
    dut.boost = bst_r;

    _init {
        seq {
            { lv_r := 2'd0; bst_r := 1'b0; }
            { _display("lv=0 boost=0 -> bar=%b alert=%b", dut.led_bar, dut.max_alert); lv_r := 2'd1; bst_r := 1'b1; }
            { _display("lv=1 boost=1 -> bar=%b alert=%b", dut.led_bar, dut.max_alert); lv_r := 2'd3; bst_r := 1'b1; }
            _delay(1);
            _display("lv=3 boost=1 -> bar=%b alert=%b", dut.led_bar, dut.max_alert);
            _finish;
        }
    }
}
```
:::

<StudioLink target="ch01-led-level" title="第 1 章-A：4 位 LED 亮度等级条 (LedLevelBar)" top="LedLevelBar" autorun="diagram" />

### 位宽与组合连接 `=` 要点

- **组合连接 `dst = expr;`** 无需等待时钟沿，在输入变化的同一周期内即刻驱动结果。
- **数值字面量**支持 `4'b0011`（二进制）、`8'hFF`（十六进制）、`3'd3`（十进制）或 `0b0011` / `0xFF` 等写法。
- **内部连线 `wire`** 不记忆状态，组合输出请覆盖 `else` 等全部条件以避免产生不定值 `X`。

## 2. 优先选择 `alt` 与并行选择 `any`

当 LED 面板配有多个控制开关时，“两个开关同时按下时听谁的？”必须明确。NSX 提供两类选择语句：

| 语法 | 名称 | 多个条件同时为真时的行为 | LED 控制典型场景 |
| --- | --- | --- | --- |
| `alt { c1: A c2: B else: C }` | **优先级选择** | 从上到下判断，**仅执行最先成立的一条分支** | “紧急灭灯”优先于“全亮测试”驱动同一组 LED |
| `any { c1: A c2: B else: C }` | **并行选择** | **同时执行所有成立的分支** | 独立状态指示灯的并行译码、互斥独热码选择 |

> [!IMPORTANT]
> 若 `any` 中多条分支同时成立并向同一 `wire` 或 `output` 驱动不同值，会触发多驱动冲突（`V6005`）。按优先级驱动单一输出请使用 `alt`。

### 使用 `alt` 实现带优先级开关的 LED 控制器

以下 `LedPriorityCtrl` 利用 `alt` 为“紧急灭灯 `force_off`”、“全亮测试 `lamp_test`”、“反相显示 `invert`”赋予严格优先级：

<!-- nsx-doc-test: group=ch01-led-alt path=src/LedPriorityCtrl.nsx top=LedPriorityCtrl verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare LedPriorityCtrl {
    input pattern[4];
    input force_off, lamp_test, invert;
    output leds[4];
    output any_lit, all_lit;
}

module LedPriorityCtrl {
    wire active_leds[4];

    // alt（优先选择）：即使 force_off 与 lamp_test 同时按下，force_off 始终优先
    alt {
        force_off : active_leds = 4'b0000;
        lamp_test : active_leds = 4'b1111;
        invert : active_leds = ~pattern;
        else : active_leds = pattern;
    }

    leds = active_leds;

    // 归约运算：任一亮灯时 any_lit=1，全部亮灯时 all_lit=1
    any_lit = |active_leds;
    all_lit = &active_leds;
}
```

::: details 随附测试平台（tests/TbLedPriorityCtrl.nsx）
<!-- nsx-doc-test: group=ch01-led-alt path=tests/TbLedPriorityCtrl.nsx -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare TbLedPriorityCtrl simulation {}

module TbLedPriorityCtrl {
    reg off_r = 1'b0;
    reg test_r = 1'b0;
    reg inv_r = 1'b0;
    LedPriorityCtrl dut;

    dut.pattern = 4'b1010;
    dut.force_off = off_r;
    dut.lamp_test = test_r;
    dut.invert = inv_r;

    _init {
        seq {
            { off_r := 1'b0; test_r := 1'b0; inv_r := 1'b0; }
            { _display("NORMAL -> leds=%b any=%b all=%b", dut.leds, dut.any_lit, dut.all_lit); inv_r := 1'b1; }
            { _display("INVERT -> leds=%b any=%b all=%b", dut.leds, dut.any_lit, dut.all_lit); test_r := 1'b1; }
            { _display("LAMP_TEST -> leds=%b any=%b all=%b", dut.leds, dut.any_lit, dut.all_lit); off_r := 1'b1; }
            _delay(1);
            _display("FORCE_OFF+TEST -> leds=%b any=%b all=%b", dut.leds, dut.any_lit, dut.all_lit);
            _finish;
        }
    }
}
```
:::

<StudioLink target="ch01-led-alt" title="第 1 章-B：带优先级开关的 LED 图案控制 (LedPriorityCtrl)" top="LedPriorityCtrl" autorun="diagram" />

### 使用 `any` 并行译码状态指示 LED

当对多颗状态指示灯（运行灯、故障灯、待机灯）并行译码时适合使用 `any`：

<!-- nsx-doc-test: group=ch01-led-any path=src/LedStatusDecoder.nsx top=LedStatusDecoder verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare LedStatusDecoder {
    input pwr_ok;
    input mode_code[2];
    output led_run, led_err, led_standby;
}

module LedStatusDecoder {
    wire is_run, is_err;

    is_run = pwr_ok & (mode_code == 2'b01);
    is_err = pwr_ok & (mode_code == 2'b10);

    led_run = if (is_run) 1'b1 else 1'b0;
    led_err = if (is_err) 1'b1 else 1'b0;

    any {
        is_run : led_standby = 1'b0;
        is_err : led_standby = 1'b0;
        else : led_standby = 1'b1;
    }
}
```

::: details 随附测试平台（tests/TbLedStatusDecoder.nsx）
<!-- nsx-doc-test: group=ch01-led-any path=tests/TbLedStatusDecoder.nsx -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare TbLedStatusDecoder simulation {}

module TbLedStatusDecoder {
    reg pwr_r = 1'b0;
    reg code_r[2] = 2'b00;
    LedStatusDecoder dut;

    dut.pwr_ok = pwr_r;
    dut.mode_code = code_r;

    _init {
        seq {
            { pwr_r := 1'b1; code_r := 2'b01; }
            { _display("RUN -> standby=%b run=%b err=%b", dut.led_standby, dut.led_run, dut.led_err); pwr_r := 1'b1; code_r := 2'b10; }
            { _display("ERR -> standby=%b run=%b err=%b", dut.led_standby, dut.led_run, dut.led_err); pwr_r := 1'b0; code_r := 2'b00; }
            _delay(1);
            _display("OFF -> standby=%b run=%b err=%b", dut.led_standby, dut.led_run, dut.led_err);
            _finish;
        }
    }
}
```
:::

<StudioLink target="ch01-led-any" title="第 1 章-C：采用 any 并行选择的状态指示 LED 译码器" top="LedStatusDecoder" autorun="diagram" />

下一章将加入计数定时寄存器 `reg` 与控制端口 `func_in` / `func_out`，使 LED **按可配置周期自动持续闪烁**！
