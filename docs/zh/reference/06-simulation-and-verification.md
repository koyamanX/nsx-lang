<!-- SPDX-License-Identifier: Apache-2.0 -->
# 7. 测试平台（`simulation`）与仿真内建

本章介绍 `declare ... simulation` 自检测试平台编写规范与全部仿真专用内建要素。

## `simulation` 测试平台与判定规则

- 将测试平台配置在 `nsx.toml` 的 `[test].sources` 下，与综合源码分离。
- `nsx test` 并行执行所有包内 `simulation` 模块：在 `--max-cycles` 内无错误到达 `_finish()` 为 **PASS**；命中 `_stop()`、发生存储器写冲突或超时为 **FAIL**。

## 仿真内建要素一览

| 构文 / 内建 | 语义 |
| --- | --- |
| `_init { ... }` | 仿真启动后仅触发一次的初始化块（`EBNF-077`） |
| `_delay(N);` | 在 `seq` 内等待 `N` 个正整数周期（`EBNF-078`） |
| `_display(fmt, ...);` / `_write(fmt, ...);` | 格式化输出（换行 / 不换行，`%b`/`%o`/`%d`/`%x`/`%h`/`%s`/`%%`） |
| `_monitor(fmt, e1, ...);` | 任一监视表达式变化时自动打印 |
| `_finish([fmt, ...]);` / `_stop([fmt, ...]);` | 正常通过退出（PASS） / 断言失败停止（FAIL） |
| `_readmemb("f", mem);` / `_readmemh("f", mem);` | 从二进制/十六进制文件加载 `mem`（`EBNF-076`） |
| `_time` / `_time()` / `_random` | 64 位当前仿真周期计数 / 确定性 32 位伪随机数 |

```text
mem rom[4][8];
_init {
    _readmemh("firmware.hex", rom);
}
```

## 示例：自检测试平台（`TbCounter4`）

<!-- nsx-doc-test: id=ref06 top=TbCounter4 -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare Counter4 {
    func_in tick();
    output count[4];
}

module Counter4 {
    reg c[4] = 4'd0;

    func tick {
        c := c + 4'd1;
    }

    count = c;
}

declare TbCounter4 simulation {
}

module TbCounter4 {
    Counter4 dut;
    reg launched = 1'b0;
    reg rnd_sample[8] = 8'h00;
    proc_name Bench();

    _init {
        _monitor("mon t=%d count=%d", _time(), dut.count);
    }

    if (~launched) {
        launched := 1'b1;
        Bench();
    }

    proc Bench seq {
        rnd_sample := _random[7 : 0];
        dut.tick();
        dut.tick();
        _delay(2);
        if (dut.count != 4'd2) {
            _stop("mismatch: %d", dut.count);
        }
        _write("ok rnd=%x ", rnd_sample);
        _display("done at t=%d", _time());
        _finish();
    }
}
```

<StudioLink target="ref06" title="Ref 7: TbCounter4（simulation 测试平台与内建）" top="TbCounter4" autorun="sim" />

### 仿真与覆盖率命令

```sh
nsx test --coverage                         # 并行测试 + 行/守卫/FSM 覆盖率
nsx sim --top TbCounter4 --wave tb.vcd      # 单体运行并导出 VCD / JSON 波形
nsx test --fast -j 4                        # Verilator 加速模式（带 SHA-256 缓存）
```
