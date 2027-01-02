<!-- SPDX-License-Identifier: Apache-2.0 -->
# 第 5 章：SMT 形式化验证与冲突检测（定时器与灭灯按钮碰撞）

当 LED 电路同时拥有**自动闪烁定时器**与**手动强制灭灯按钮**时，硬件设计最隐蔽的缺陷便容易出现：**平时测试中错开触发的两个条件，恰好在某一个时钟周期同时成立，向同一个 LED 寄存器并行写入不同值而引发冲突**。

NSX 1.1 内置 **Bitwuzla** SMT 求解器，**无需编写一行测试平台代码**，即可通过 `nsx verify` 与 `nsx verify --prove` 数学穷举所有可能的输入时机组合。

## 1. 编译期检查与 SMT 形式证明双重防护

NSX 分两层拦截双重写冲突：

1. **编译期确定性冲突错误（`E4031`〜`E4033`）**  
   无条件分支地向同一 `wire` / `output`（`E4031`）、同一 `reg`（`E4032`）或同一常量存储地址（`E4033`）并行写入的代码，在编译期立即报错。
2. **SMT 形式验证与安全性证明（`V6001`〜`V6005`）**  
   像“定时器计满瞬间恰好按下灭灯按钮”这类条件冲突由 `nsx verify` 检验。加上 `--prove`（Web Studio 勾选 **“证明”**）可通过 k-归纳法数学证明在**无限时钟周期的所有可达状态**下绝无冲突（`PROVED`）。

| 诊断代码 | 自动验证的硬件安全性属性 |
| --- | --- |
| `V6001` | 非复位期间同一寄存器（`reg`）的多个写条件不会同时成立 |
| `V6002` | FSM 跳向不同状态的多个 `goto` 条件不会同时成立 |
| `V6003` | 不会在同一周期向同一有效存储器地址发起多次写入 |
| `V6004` | 存储器读写不会访问越界地址（`addr >= depth`） |
| `V6005` | 同一 `wire` / `output` 上不会同时成立驱动不同值的多个条件 |

### 编译期直接拒绝的无条件双重驱动（`E4031`）示例

将两个开关无条件连到同一输出引脚 `led`，在 `nsxc --check` 阶段即报错 `E4031`：

<!-- nsx-doc-test: expect-compile-error=E4031 -->
```nsx
// SPDX-License-Identifier: Apache-2.0
// 【编译错误示例 E4031】对同一 LED 输出引脚的无条件双重驱动
declare UnconditionalLedConflict {
    input sw_a, sw_b;
    output led;
}

module UnconditionalLedConflict {
    led = sw_a;
    led = sw_b; // Error E4031：对同一输出端口并行驱动两次
}
```

## 2. 【缺陷演示】定时翻转与灭灯按钮同时触发冲突（`V6001`）

下面观察能通过编译但在特定周期冲突的 `BlinkTimerBuggy`：定时翻转 `if (run_en & (cnt == 2'd3))` 与灭灯按钮 `if (off_btn)` 被写成了**两条独立的 `if` 语句**。

在软件中后一条 `if` 会覆盖前一条，但在硬件中**两条 `if` 电路在同一时钟并行运行**——一旦在 `cnt == 3` 的周期按下 `off_btn == 1`，对 `led_r` 的翻转与清零就会正面冲突！

<!-- nsx-doc-test: group=ch05-led-conflict path=src/BlinkTimerBuggy.nsx top=BlinkTimerBuggy expect-verify-fail=V6001 -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare BlinkTimerBuggy {
    input run_en, off_btn;
    output led;
}

module BlinkTimerBuggy {
    reg cnt[2] = 2'd0;
    reg led_r = 1'b0;

    if (run_en) {
        cnt := cnt + 2'd1;
    }

    // 缺陷：当定时器计满（cnt == 2'd3）的同一周期按下 off_btn 时，
    // 两条独立的 if 同时写入 led_r 引发冲突！(V6001)
    if (run_en & (cnt == 2'd3)) {
        led_r := ~led_r;
    }
    if (off_btn) {
        led_r := 1'b0;
    }

    led = led_r;
}
```

::: details 随附测试平台（tests/TbBlinkTimerBuggy.nsx — 四值仿真观察不定值 X）
<!-- nsx-doc-test: group=ch05-led-conflict path=tests/TbBlinkTimerBuggy.nsx -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare TbBlinkTimerBuggy simulation {}

module TbBlinkTimerBuggy {
    reg en_r = 1'b0;
    reg off_r = 1'b0;
    BlinkTimerBuggy dut;

    dut.run_en = en_r;
    dut.off_btn = off_r;

    _init {
        seq {
            // 让 cnt 推进至 3，并在计满同一周期按下 off_btn
            { en_r := 1'b1; off_r := 1'b0; }
            _delay(2);
            { en_r := 1'b1; off_r := 1'b1; }
            { en_r := 1'b0; off_r := 1'b0; }
            _delay(1);
            _display("after conflict: led=%b", dut.led);
            _finish;
        }
    }
}
```
:::

点击下方按钮打开 **Web Studio**，SMT 求解器会立即报告 `VIOLATED (V6001)` 并**自动切换至反例波形界面**，用红线标出 `cnt == 3` 与 `off_btn == 1` 重合的最短违例周期；切换至“流程 / 电路图”还能直观看到两条并行 `if` 分支同时写入 `led_r :=`！

<StudioLink target="ch05-led-conflict" title="第 5 章-A：【反例检测演示】定时器计满与灭灯按钮写冲突 (V6001)" top="BlinkTimerBuggy" autorun="verify" expect-verify="VIOLATED:V6001" label="▶ 在 Web Studio 中查看 V6001 反例波形" />

> [!WARNING]
> 在 Web Studio 中点击“波形仿真 (Sim)”也可观察到：冲突发生的下一时钟起，`led` 会坍缩为红色网格标示的不定值 **`X`**。

## 3. 【修复与安全性证明】用 `alt` 明确灭灯最高优先级（`PROVED`）

只需用第 1 章学到的 **`alt`（优先级选择）** 将逻辑合并，明确规定“同时触发时 `off_btn` 灭灯优先”即可彻底消除冲突：

<!-- nsx-doc-test: group=ch05-led-proved path=src/BlinkTimerSafe.nsx top=BlinkTimerSafe verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare BlinkTimerSafe {
    input run_en, off_btn;
    output led;
}

module BlinkTimerSafe {
    reg cnt[2] = 2'd0;
    reg led_r = 1'b0;

    // alt 保证灭灯按钮始终具有最高优先级，任意周期按下均绝无双重写冲突
    alt {
        off_btn : {
            cnt := 2'd0;
            led_r := 1'b0;
        }
        run_en & (cnt == 2'd3) : {
            cnt := 2'd0;
            led_r := ~led_r;
        }
        run_en : {
            cnt := cnt + 2'd1;
        }
    }

    led = led_r;
}
```

::: details 随附测试平台（tests/TbBlinkTimerSafe.nsx）
<!-- nsx-doc-test: group=ch05-led-proved path=tests/TbBlinkTimerSafe.nsx -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare TbBlinkTimerSafe simulation {}

module TbBlinkTimerSafe {
    reg en_r = 1'b0;
    reg off_r = 1'b0;
    BlinkTimerSafe dut;

    dut.run_en = en_r;
    dut.off_btn = off_r;

    _init {
        seq {
            { en_r := 1'b1; off_r := 1'b0; }
            _delay(3);
            // 即使计满周期同时按下 off_btn 也能安全熄灭（0）
            { en_r := 1'b1; off_r := 1'b1; }
            { en_r := 1'b0; off_r := 1'b0; }
            _delay(1);
            _display("safe after simultaneous off_btn: led=%b", dut.led);
            _finish;
        }
    }
}
```
:::

<StudioLink target="ch05-led-proved" title="第 5 章-B：【PROVED】无冲突优先灭灯闪烁定时器" top="BlinkTimerSafe" autorun="verify" expect-verify="PROVED" label="▶ 在 Web Studio 中验证 SMT 安全性证明" />

```sh
nsx verify --prove --top BlinkTimerSafe src/BlinkTimerSafe.nsx
# => nsx verify: module 'BlinkTimerSafe' PROVED (mode=k-induction, bound=20, properties=2)
```

恭喜！从最简 1 位 LED 闪烁电路出发，你已完成“NSX 基础”全部 6 章（第 0 章〜第 5 章：组合逻辑、自动闪烁定时器、模式切换 FSM、闪烁序列播放器与 SMT 安全性证明）的学习。

<script setup lang="ts">
import { withBase } from 'vitepress';
const showV1_1 = __NSX_SHOW_V1_1_DOCS__;
</script>

## 下一步

- <a v-if="showV1_1" :href="withBase('/zh/tutorial/modern-nsx/01-types-enums-and-match.html')"><strong>教程：现代 NSX</strong></a><span v-if="showV1_1"> — 学习 <code>bit&lt;W&gt;</code>、<code>enum</code>、<code>match</code>、泛型等 NSX 1.1 扩展语法</span>
- <a v-if="showV1_1" :href="withBase('/zh/tutorial/riscv/')"><strong>教程：RISC-V</strong></a><span v-if="showV1_1"> — 通过 5 章深入剖析可启动未修改 Linux 5.11 的 RISC-V SoC“chibiV”</span>
- **[语言参考手册](../reference/index.md)** — 完整语法、CLI 与全部 65 个诊断代码查询
