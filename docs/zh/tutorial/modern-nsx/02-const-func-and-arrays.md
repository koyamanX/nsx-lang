<!-- SPDX-License-Identifier: Apache-2.0 -->
# 第 2 章：`const func`、`const for` 与数组（多通道 LED PWM 调光组）

在 经典语法 中，复制多通道电路通常需要结合 `#define` 与 `integer` / `generate`。现代 NSX 引入了带作用域的 **`const` 常量、纯函数 `const func`、`const if` / `const for`、通用数组、控制端口数组与运行时动态索引**，能够零周期开销地生成清晰可维护的硬件结构。

## 1. `const`、`_clog2` / `_widthof` 与纯函数 `const func`

- **`const` 与类型查询**：通过 `const CHANNELS = 4;`、`const CH_W = _clog2(CHANNELS);` 与 `_widthof(类型或信号)` 在展开期安全推导位宽和数组长度（`declare` 内的 `const` 在同名 `module` 中可直接引用）。
- **纯函数 `const func`**：抽离无寄存器、无 `:=`、无 `proc` 启动、无递归的纯计算逻辑。
  - 当所有实参均为编译期常量时在展开期常量折叠（例如 `const MAX_DUTY = max_level(DUTY_W);`）。
  - 当实参含运行时信号时内联为零周期组合逻辑（局部变量使用 `<Type> variable tmp = ...;`）。

> [!TIP]
> 含运行时信号的 `const func` 调用不能直接写在 `alt` 或循环条件中（`E4035`），请先绑定到 `wire` 或用于 `=` / `:=` 右值。

## 2. `const if` / `const for`、通用数组与动态索引

- **`const for (ch in 0 .. CHANNELS) { ... }`**（也支持闭区间 `0 ..= 3`）：绑定不可变展开期整数 `ch`，零时钟开销地展开声明、连线与控制处理器。
- **`const if (ENABLE_OPT) { ... } else { ... }`**：未选中的分支不参与名字解析与类型检查，可安全按配置裁剪端口与寄存器。
- **通用数组与控制端口数组**：
  - 使用 `bit<8> reg duty_r[CHANNELS] = 0;`（或 `reg duty_r[CHANNELS][8] = 0;`）声明数组。
  - 使用 `func_in boost_ch[CHANNELS]();` 声明控制端口数组（所绑定的数据端口数组长度必须同为 `CHANNELS`，否则报 `E4034`）。
- **运行时动态索引**：`duty_r[rd_ch]` 读取、`duty_r[sel_ch] := ...;` 仅更新单个目标元素（越界索引不修改任何元素：`NSX-8.7-005`）。

## 3. 现代 NSX 过程形参寄存器所有权约束

在现代 NSX 严格模式（`--compat=strict`）下，绑定为 `proc_name` 形参的寄存器由该过程 **独占所有权**：

- 禁止将同一寄存器重复绑定到多个 `proc_name` 形参位置。
- 除通过过程调用传参外，对 `proc_name` 独占的寄存器直接执行 `:=` 写入会在编译期立即报错 **`E4012`**。

### 编译期捕获所有权违规示例（`E4012`）

<!-- nsx-doc-test: edition=1.1 expect-compile-error=E4012 -->
```nsx
// SPDX-License-Identifier: Apache-2.0
// 【编译错误示例 E4012】对 proc_name Worker 独占的寄存器直接 := 写入
declare BadProcOwner {
    input bit<4> req_v;
    func_in start(req_v);
    func_in clobber(req_v);
    output bit<4> out_v;
}

module BadProcOwner {
    bit<4> reg arg_r = 4'd0;
    proc_name Worker(arg_r);

    func start {
        if (~Worker) {
            Worker(req_v);
        }
    }

    func clobber {
        arg_r := req_v; // Error E4012 (NSX-8.11-001): 不能直接写入 Worker 独占寄存器
    }

    proc Worker {
        finish();
    }

    out_v = arg_r;
}
```

## 4. 实战电路：4 通道 PWM LED 调光组 `LedPwmBank`

本例结合了 `const`、`_clog2`、编译期与组合逻辑 `const func`、`const for`、控制端口数组 `func_in boost_ch[CHANNELS]()`、动态数组索引，以及符合所有权约束的 `proc FadeStep`：

<!-- nsx-doc-test: edition=1.1 group=ed11-ch02-pwm path=src/LedPwmBank.nsx top=LedPwmBank verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
const CHANNELS = 4;
const CH_W = _clog2(CHANNELS);
const DUTY_W = 4;
const BOOST_STEP = 2;

const func max_level(integer bits) : integer {
    return (1 << bits) - 1;
}

const func sat_add4(bit<DUTY_W> cur, bit<DUTY_W> delta) : bit<DUTY_W> {
    bit<5> variable wide = bit<5>'(cur) + bit<5>'(delta);
    return if (wide[4]) 4'hF else wide[3:0];
}

declare LedPwmBank {
    const MAX_DUTY = max_level(DUTY_W);
    input bit<CH_W> sel_ch;
    input bit<CH_W> rd_ch;
    input bit<DUTY_W> new_duty;
    func_in write_duty(sel_ch, new_duty);
    func_in boost_ch[CHANNELS]();
    func_in fade_one(sel_ch);
    output bit leds[CHANNELS];
    output bit<DUTY_W> cur_duty;
    output bit fading;
}

module LedPwmBank {
    bit<DUTY_W> reg pwm_cnt = 4'd0;
    bit<DUTY_W> reg duty_r[CHANNELS] = 0;
    bit<CH_W> reg fade_ch_r = 2'd0;
    bit<DUTY_W> wire target_duty;
    bit wire any_boost;
    proc_name FadeStep(fade_ch_r);

    pwm_cnt := pwm_cnt + 4'd1;
    any_boost = boost_ch[0] | boost_ch[1] | boost_ch[2] | boost_ch[3];

    func fade_one {
        if (~FadeStep) {
            FadeStep(sel_ch);
        }
    }

    target_duty = duty_r[fade_ch_r];

    // 将共享数组 duty_r 的全部写入汇集至单一 alt 块，保证零写冲突证明通过
    alt {
        FadeStep : {
            if (target_duty != 4'd0) {
                duty_r[fade_ch_r] := target_duty - 4'd1;
            }
        }
        write_duty : {
            duty_r[sel_ch] := if (new_duty > bit<DUTY_W>'(MAX_DUTY)) bit<DUTY_W>'(MAX_DUTY) else new_duty;
        }
        any_boost : {
            const for (ch in 0 .. CHANNELS) {
                if (boost_ch[ch]) {
                    duty_r[ch] := sat_add4(duty_r[ch], bit<DUTY_W>'(BOOST_STEP));
                }
            }
        }
    }

    proc FadeStep {
        finish();
    }

    const for (ch in 0 .. CHANNELS) {
        leds[ch] = (pwm_cnt < duty_r[ch]);
    }

    cur_duty = duty_r[rd_ch];
    fading = FadeStep;
}
```

::: details 随附测试平台（tests/TbLedPwmBank.nsx）
<!-- nsx-doc-test: edition=1.1 group=ed11-ch02-pwm path=tests/TbLedPwmBank.nsx -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare TbLedPwmBank simulation {}

module TbLedPwmBank {
    bit<2> reg probe_ch = 2'd0;
    LedPwmBank dut;

    dut.rd_ch = probe_ch;

    _init {
        seq {
            // 向通道 1 动态写入占空比 13
            { dut.write_duty(2'd1, 4'd13); probe_ch := 2'd1; }
            _delay(1);
            if (dut.cur_duty != 4'd13) {
                _stop("write_duty mismatch");
            }
            _display("ch1 after write=%d", dut.cur_duty);

            // 通过控制端口数组 boost_ch[1]() 加 2 -> 饱和至 15
            dut.boost_ch[1]();
            _delay(1);
            if (dut.cur_duty != 4'd15) {
                _stop("boost_ch saturate mismatch");
            }
            _display("ch1 after boost=%d", dut.cur_duty);

            // FadeStep 过程将 15 递减至 14
            dut.fade_one(2'd1);
            _delay(2);
            if (dut.cur_duty != 4'd14) {
                _stop("fade_one mismatch");
            }
            _display("ch1 after fade=%d leds0=%b leds1=%b", dut.cur_duty, dut.leds[0], dut.leds[1]);
            _finish;
        }
    }
}
```
:::

<StudioLink target="ed11-ch02-pwm" edition="1.1" title="现代 NSX 第 2 章-A：LedPwmBank（SMT 形式化证明 PROVED）" top="LedPwmBank" autorun="verify" expect-verify="PROVED" label="▶ 在 Web Studio 中验证 SMT 安全性证明" />

<StudioLink target="ed11-ch02-pwm" edition="1.1" title="现代 NSX 第 2 章-B：LedPwmBank（四值波形仿真）" top="LedPwmBank" autorun="sim" label="▶ 在 Web Studio 中查看调光组波形" />

[第 3 章](./03-generics-protocols-and-packages.md)将介绍 **泛型（单态化）、协议适配、多包 `pub` / `import` 管理**，以及通过 **`--emit-nsl`** 还原为纯 NSL 的方法。
