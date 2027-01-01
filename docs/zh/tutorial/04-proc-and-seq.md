<!-- SPDX-License-Identifier: Apache-2.0 -->
# 第 4 章：过程（`proc`）与顺序执行（`seq`）（闪烁序列播放器）

第 3 章的 FSM 适合“始终停留在某一模式”的控制器；但有时我们需要像相机自拍闪光灯或信标灯那样，**“仅在收到触发时启动，按时钟依次播放‘亮灯 → 停顿 → 再亮灯 → 完成提示 → 自动停止’的步骤序列”**。

若用 FSM 编写长序列，需要为每一拍单独定义状态名；而借助 NSX 的**过程**（`proc_name` / `proc`）与**顺序块**（`seq`），只需按时间先后从上到下直观书写即可！

## 1. 过程的启动、并行 `invoke` 与 `finish()`

过程 `proc_name P(arg_reg);` 的形参绑定至模块内已声明的寄存器：

| 调用写法 | 调用位置 | 下一时钟起的行为 |
| --- | --- | --- |
| `P(x);` | 模块主体或 `func` 内 | 将 `x` 存入 `arg_reg`，下一时钟起启动 `P`。 |
| `Q(x);` | 另一过程 `P` 内 | **控制接力**：结束 `P`，下一时钟起交由 `Q` 运行。 |
| `Q.invoke(x);` | 过程 `P` 或 `func` 内 | **并行启动**：保持 `P` 继续运行，同时在下一时钟并行启动 `Q`。 |
| `finish();` | 过程 `P` 内 | 执行完当前周期动作后，下一时钟起停止 `P`。 |

在表达式中直接写过程名 `P` 可读取其 1 位运行状态标志（运行中为 `1`，空闲为 `0`）。

## 2. 每时钟推进一步：`seq`

在 `proc P seq { ... }` 内，各子块**每时钟周期顺序推进 1 步**：

- 同一周期需并行执行多条动作时，用花括号 `{ stmt1; stmt2; }` 组合为一步。
- `seq` 内同样支持 `while (cond) { ... }` 与 `for (...) { ... }` 循环。

## 3. 双闪信标与完成提示播放器 `LedPatternPlayer`

当调用 `trigger(long_tail)` 时，`LedPatternPlayer` 启动 `PlaySeq` 播放双闪序列，并在第 3 步通过 `DoneFlash.invoke(...)` 并行点亮完成提示副灯后自动结束：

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

    // 空闲时收到 trigger 即启动闪烁序列 PlaySeq
    func trigger {
        if (~PlaySeq & ~DoneFlash) {
            PlaySeq(long_tail);
        }
    }

    // 顺序过程：每块占 1 个时钟周期依次播放
    proc PlaySeq seq {
        {
            // Step 1：第 1 次闪光点亮
            led_r := 1'b1;
        }
        {
            // Step 2：熄灭间隔
            led_r := 1'b0;
        }
        {
            // Step 3：第 2 次闪光点亮，同时并行启动完成提示过程
            led_r := 1'b1;
            DoneFlash.invoke(tail_cfg);
        }
        {
            // Step 4：主序列熄灭并停止
            led_r := 1'b0;
            finish();
        }
    }

    // 点亮完成提示副 LED 1 周期后自动停止
    proc DoneFlash seq {
        {
            done_r := 1'b1;
        }
        {
            done_r := 1'b0;
            finish();
        }
    }

    // 若以 long_tail=1 启动，则在 DoneFlash 期间延长主 LED 余晖
    led = led_r | (notify_tag & DoneFlash);
    busy = PlaySeq;
    done_led = done_r;
}
```

::: details 随附测试平台（tests/TbLedPatternPlayer.nsx）
<!-- nsx-doc-test: group=ch04-led-seq path=tests/TbLedPatternPlayer.nsx -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare TbLedPatternPlayer simulation {}

module TbLedPatternPlayer {
    LedPatternPlayer dut;

    _init {
        seq {
            // 以带余晖模式（long_tail = 1）启动双闪序列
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

<StudioLink target="ch04-led-seq" title="第 4 章-A：闪烁序列播放器 (LedPatternPlayer) 行为流程图" top="LedPatternPlayer" autorun="diagram" />

<StudioLink target="ch04-led-seq" title="第 4 章-B：闪烁序列播放器 (LedPatternPlayer) 多周期波形仿真" top="LedPatternPlayer" autorun="sim" label="▶ 在 Web Studio 中运行闪烁序列波形" />

## 4. 行为流程图（`ACTIVITY`）与过程流程图（`FLOW`）

Web Studio 默认的 **ACTIVITY** 视图纵向展示 `proc PlaySeq` 中的 `Step 1` → `next clk` → `Step 2` → `Step 3` → `Step 4`；点击图上方 **FLOW**（`nsx diagram --kind flow`）还可查看从 `trigger` 到 `PlaySeq`、并行 `DoneFlash` 及 `finish()` 的过程协作图。

下一章将使用内置 Bitwuzla SMT 形式化验证，在零测试平台下自动捕获并修复“**自动闪烁定时器与手动灭灯按钮在同一时钟重合时的并行写冲突**”！
