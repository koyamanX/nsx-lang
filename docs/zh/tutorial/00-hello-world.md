<!-- SPDX-License-Identifier: Apache-2.0 -->
# 第 0 章：初识 NSX（Hello World）

欢迎来到 NSX！在进入多比特运算之前，本章先用 5 秒钟运行第一个 **“Hello World”**，再编写硬件设计最经典的入门电路 **“LED 闪烁（点灯：`BlinkLed`）”**，直观体验 NSX 的基本语法、行为流程图、波形仿真与形式化证明。

即使尚未在本地安装工具，只需点击各代码下方的 **“▶ 在 Web Studio 中...”** 按钮即可直接在浏览器中运行。

## 1. 最小 Hello World（控制台输出）

先像编写软件一样，运行一个在控制台输出 `"Hello, NSX World!"` 并结束的最简程序。

用于测试与打印的模块需加上 `simulation` 修饰符，在启动时执行一次的 `_init` 与按时钟逐拍推进的 `seq` 中编写 `_display(...)` 与 `_finish;`：

<!-- nsx-doc-test: group=ch00-hello path=tests/hello.nsx top=HelloWorld -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare HelloWorld simulation {}

module HelloWorld {
    _init {
        seq {
            _display("Hello, NSX World!");
            _finish;
        }
    }
}
```

<StudioLink target="ch00-hello" title="第 0 章-A：最简 Hello, NSX World!" top="HelloWorld" autorun="sim" label="▶ 在 Web Studio 中运行 Hello World" />

打开 Web Studio 后会自动运行仿真，并在底部控制台显示 `Hello, NSX World!` 与 `PASSED`。

## 2. 硬件世界的 Hello World：LED 闪烁电路（`BlinkLed`）

在硬件描述语言（HDL）中，真正的 Hello World 是控制 1 位 LED 亮灭切换的 **“LED 闪烁电路（`BlinkLed`）”**。

软件程序是“从上到下逐行顺序执行的指令”，而 NSX 描述的是 **“跟随同一基准时钟每周期一齐并行运作的硬件单元”**。通过最简电路 `BlinkLed` 即可了解 NSX 的四大基本要素：

<!-- nsx-doc-test: group=ch00-blink path=src/BlinkLed.nsx top=BlinkLed verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare BlinkLed {
    output led;
    func_in toggle();
}

module BlinkLed {
    reg led_r = 1'b0;

    led = led_r;

    func toggle {
        led_r := ~led_r;
    }
}
```

- **`declare` 与 `module`**：`declare` 定义对外可见的输入输出引脚与控制端口（接口），`module` 定义内部实现。时钟与复位连线由编译器自动生成，无需手写样板代码。
- **`reg led_r = 1'b0;`**：保存状态的 1 位寄存器，复位时初始值为 `0`（熄灭）。
- **`led = led_r;`（组合连接 `=`）**：将寄存器当前值实时驱动至输出引脚 `led`。
- **`func_in toggle()` 与 `:=`（寄存器更新）**：在外部调用控制端口 `toggle()` 的周期，预约在下一个时钟上升沿将值取反（`~led_r`：`0 → 1` 或 `1 → 0`）；未调用的周期自动保持原值。

### 配合测试平台查看流程图、波形与形式证明

配合下方调用 3 次 `dut.toggle()` 的测试平台 `TbBlinkLed`，观察 `led` 依次切换为 `0 → 1 → 0 → 1` 的过程：

::: details 随附测试平台（tests/TbBlinkLed.nsx）
<!-- nsx-doc-test: group=ch00-blink path=tests/TbBlinkLed.nsx -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare TbBlinkLed simulation {}

module TbBlinkLed {
    BlinkLed dut;

    _init {
        seq {
            _display("init: led=%b", dut.led);
            dut.toggle();
            _display("toggle 1 -> led=%b", dut.led);
            dut.toggle();
            _display("toggle 2 -> led=%b", dut.led);
            dut.toggle();
            _display("toggle 3 -> led=%b", dut.led);
            _finish;
        }
    }
}
```
:::

<StudioLink target="ch00-blink" title="第 0 章-B：BlinkLed 行为流程图" top="BlinkLed" autorun="diagram" label="▶ 在 Web Studio 中查看行为流程图" />

<StudioLink target="ch00-blink" title="第 0 章-C：BlinkLed 波形仿真" top="BlinkLed" autorun="sim" label="▶ 在 Web Studio 中运行 LED 闪烁波形" />

在 Web Studio 中打开后，还可以体验以下三项核心功能：

1. **行为流程图（ACTIVITY）**：直观展示 `always (= comb)` 的 `led = led_r` 与 `func toggle` 的 `led_r := ~led_r` 从并行横条分叉运行；点击任意方框即可高亮对应源码行。
2. **形式验证 (SMT)**：勾选顶部 **“证明”** 并点击 **“形式验证 (SMT)”**，无需测试平台也能数学证明无双重写冲突（`PROVED`）。
3. **SystemVerilog (-O0)**：切换至右上 **“SystemVerilog (-O0)”** 标签，即可实时查看生成的标准可综合 SystemVerilog 代码。

## 3. 使用本地 `nsx` 命令行运行

若已在本地安装 `nsx`，只需在终端执行以下命令即可完成从新建项目到形式证明与生成 SystemVerilog 的全流程：

```sh
# 1. 新建项目
nsx new blink_led
cd blink_led

# 2. 将 src/main.nsx 替换为上方 BlinkLed，执行语法检查与静态 Lint
nsx check
nsx lint --deny-warnings

# 3. 运行零测试平台 SMT 安全性证明
nsx verify --prove --top BlinkLed

# 4. 生成可综合 SystemVerilog 至 target/blink_led.sv
nsx build
```

熟悉基本运行流程后，接下来从第 1 章起，我们将**逐步扩展这颗 1 位 LED 闪烁电路**，依次加入多路 LED 组合控制（`alt` / `any`）、自动闪烁定时器、点灯模式状态机、闪烁序列播放器（`proc` / `seq`）、SMT 冲突证明与标准库（`SyncFifo` + `UartTx`）集成！
