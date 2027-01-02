<!-- SPDX-License-Identifier: Apache-2.0 -->
# 9. 诊断与错误代码参考

本章完整整理 NSX（基础语法与现代 NSX）编译器（`nsxc`）、工程工具（`nsx`）、语言服务器（`nsxd`）与 AI 服务器（`nsx mcp`）输出的**全部 65 个诊断代码**、CLI 退出码、Diagnostic 1.0 JSON 格式、各验证状态值以及可执行的修复前后示例。

## 诊断代码体系与退出码

### 编号规则

所有诊断代码均采用 **`<类别字母><4 位数字>`** 格式，首字母表示严重级别/类别，千位表示检查阶段：

| 代码范围 | 严重级别 | 阶段 / 来源 |
| --- | --- | --- |
| `E1000`〜`E1012` | Error | 工程清单 / 文件 I/O（`nsxd`）、词法分析（`lex`）、预处理（`preprocess`） |
| `W1010` / `I1010` / `H1010` | Warning / Info / Hint | `#pragma nsx warning\|info\|hint` 自定义诊断（`preprocess`） |
| `E2001`〜`E2003` | Error | EBNF 语法解析（`parse`） |
| `E3001`〜`E3016` | Error | `generate` 结构展开与展开期 `integer` 变量（`sema`） |
| `E4001`、`E4010`〜`E4021` | Error | 语义分析、位宽、类型、结构体字面量、层次与声明解析（`sema`） |
| `E4030`〜`E4038` | Error | 编译期确定性组合环路、无条件双写/双驱动冲突，以及 现代 NSX 扩展（属性、`enum`/`match`、控制数组、`const func`、泛型、协议、`import`）检查（`sema`） |
| `E5001`〜`E5003` | Error | `--target synth` / `simulation` 限制、`_init` 与 `_readmem*`（`sema`） |
| `W5001`〜`W5005` | Warning | 静态质量检查 `nsx lint`（`lint`） |
| `V6000`〜`V6005` | Warning / Error | Bitwuzla SMT 形式化安全验证 `nsx verify`（`verify`） |
| `V6100`〜`V6103` | Warning / Error | 两电路逻辑等价验证 `nsx lec <LHS> <RHS>`（`verify`） |
| `V6201`〜`V6203` | Error | 生成 SystemVerilog 翻译等价验证 `nsx lec --codegen`（`verify`） |

### CLI 退出码（所有子命令通用）

| 退出码 | 含义 | 常见情形 |
| --- | --- | --- |
| `0` | 成功 / 通过 | 无错误、`fmt --check` 无差异、`lint` 通过、`verify`/`lec` 安全或已证明、`sim`/`test` 通过 |
| `1` | 检查不通过 / 检出违例 | 编译错误、`fmt --check` 有差异、`lint --deny-warnings` 检出警告、`verify`/`lec` 违例或未定、`sim`/`test` 失败（`_stop`、超时、存储写冲突） |
| `2` | 无法执行 / 环境错误 | `fmt`/`lint`/`verify`/`sim`/`test`/`lec`/`diagram`/`ppa`/`mcp` 中的非法 CLI 选项、`nsx.toml` 错误/缺失、I/O 错误或外部工具缺失（`new`/`check`/`build`/`nsxc` 在 CLI/环境错误时返回 `1`） |

### Diagnostic 1.0 JSON 与报告状态值

`--diagnostics-json FILE`、各 `--json` 报告的 `diagnostics` 字段与 `nsx mcp` 统一输出 `schema_version: "1.0"` 结构（`nsx mcp` 响应将 `schema_version` 置于顶层，且每条诊断还包含 `spec_id` 与 `message` 字段）：

```json
[
  {
    "schema_version": "1.0",
    "severity": "warning",
    "code": "W5001",
    "stage": "lint",
    "req_id": "CLI-1.3-001",
    "file": "src/main.nsx",
    "line": 6,
    "column": 8,
    "end_line": 6,
    "end_column": 14,
    "reason": "unused wire 'tmp'",
    "fixits": []
  }
]
```

| 命令 | 状态字段 | 可选值 |
| --- | --- | --- |
| `nsx verify --json` | `overall_status` | `SAFE`（有界安全）、`PROVED`（k-归纳法已证明）、`VIOLATED`（检出反例）、`INCONCLUSIVE`（深度不足）、`COMPILE_ERROR` |
| `nsx lec --json` | `status` | `EQUIVALENT`、`PROVED`、`NOT_EQUIVALENT`、`PORT_MISMATCH`、`INCONCLUSIVE`、`COMPILE_ERROR`（`--codegen` 还包含 `PARSE_ERROR`、`CODEGEN_ERROR`、`TOOL_UNAVAILABLE`、`MANIFEST_ERROR`、`CLI_ERROR`、`IO_ERROR`） |
| `nsx sim --json` | `stop_reason` | `finish`、`stop`、`max_cycles`、`mem_hazard`、`stimulus_done`、`runtime_error`、`COMPILE_ERROR` |

---

## 1. 清单、I/O、词法与预处理（`1xxx`）

| 代码 | 严重级别 | 阶段 | 触发原因 | 修复方法 |
| --- | --- | --- | --- | --- |
| `E1000` | Error | `manifest` / `io` | LSP 工作区中 `nsx.toml` 解析/依赖失败，或源码读取失败 | 检查 `nsx.toml` 字段、路径、依赖及文件权限 |
| `E1001` | Error | `lex` | 非法或截断的 UTF-8 字节序列，或无效 Unicode 码点（`NSX-1.1-017`） | 将源码重新保存为有效 UTF-8 编码 |
| `E1002` | Error | `lex` | 注释外的非法字符、标识符内非法字符，或未闭合字符串字面量（`NSX-A.2-002`、`NSX-1.1-012`） | 删除非法符号并在同行闭合 `"..."` 字符串 |
| `E1003` | Error | `lex` | 标识符包含连续双下划线 `__`（`NSX-1.1-005`） | 改为单个 `_`（`__` 保留给编译器内部生成名称） |
| `E1004` | Error | `lex` | 用户标识符以 `_` 开头（`NSX-1.1-004`） | 改为字母开头（前导 `_` 专用于 `_finish`、`_pow` 等内建名） |
| `E1005` | Error | `lex` | 块注释 `/* ... */` 到文件结尾仍未闭合（`NSX-1.1-010`） | 补全 `*/`（块注释不支持嵌套） |
| `E1006` | Error | `lex` | 带基数字面量（`8'b...`、`8'h...`）含非法数字、缺少数字或 `_` 后无数字 | 仅使用对应基数的合法数字并去除多余 `_` |
| `E1007` | Error | `lex` | 字面量位宽（`0'b0`）或位宽强转（`0'(x)` / `0#(x)`）指定为 `0`（`NSX-2.1-018`） | 指定 `>= 1` 的正整数位宽 |
| `E1008` | Error | `lex` | 实数字面量小数/指数缺位，或十进制整数/实数后缀与分隔符非法（`NSX-2.1-016`） | 使用 `1.5`、`1.0e-3`、`8'd42` 等合法字面量格式 |
| `E1009` | Error | `lex` | `'` 或 `#` 后紧邻缺失基数或 `(expr)`（如 `8' (x)` 中间有空格：`NSX-A.2-014`） | 去掉 `'` / `#` 后的空白，写作 `8'(x)`、`8#(x)`、`8'hFF` |
| `E1011` | Error | `preprocess` | `#include` 文件名格式错误、找不到文件，或包含层数超限 | 检查路径与 `-I DIR`，循环包含处添加 `#pragma once` 或宏保护 |
| `E1012` | Error | `preprocess` | `#define`/`#undef`/`#if`/`#elif`/`#else`/`#endif` 语法错、宏参数个数不符、`#if` 除零或漏写 `#endif` | 检查指令配对与宏参数，可用 `nsxc -E` 查看展开结果 |
| `W1010` | Warning | `preprocess` | `#pragma nsx warning <消息>` 触发的自定义警告 | 检查对应预处理条件与提示信息 |
| `I1010` | Info | `preprocess` | `#pragma nsx info <消息>` 触发的自定义信息 | 仅提示信息，不影响编译 |
| `H1010` | Hint | `preprocess` | `#pragma nsx hint <消息>` 触发的自定义建议 | 仅辅助建议，不影响编译 |

---

## 2. 语法解析（`2xxx`）

| 代码 | 严重级别 | 阶段 | 触发原因 | 修复方法 |
| --- | --- | --- | --- | --- |
| `E2001` | Error | `parse` | 通用 EBNF 语法错误（缺 `;`/括号、声明未置于块首、`alt`/`any` 空分支或重复/前置 `else:`、空循环体、位置参数与命名参数混用、给 `finish()` 传参等） | 将所有声明置于块首并核对分号（含 `struct { ... };` 末尾分号） |
| `E2002` | Error | `parse` | 将保留字（附录 A.2 的 271 个关键字，以及 现代 NSX 新增的 `match`、`pub`、`in`）用作标识符（`NSX-A.2-004`、`NSX-8.1-002`） | 更换为非保留字标识符 |
| `E2003` | Error | `parse` | 传输语句左侧使用了普通拼接 `{a, b} = expr;`（`NSX-3.1-027`） | 多目标拆包赋值须使用点号拼接语法 `.{a, b} = expr;` |

---

## 3. `generate` 展开与编译期 `integer`（`3xxx`）

| 代码 | 严重级别 | 阶段 | 触发原因 | 修复方法 |
| --- | --- | --- | --- | --- |
| `E3001` | Error | `sema` | `generate` 循环超过 `10,000` 次迭代上限（`NSX-5.3-010`） | 检查循环终止条件与自增/自减方向 |
| `E3002` | Error | `sema` | `generate` 条件包含运行期信号，或循环更新目标非 `integer`/更新式非法 | 条件与更新仅使用 `integer`、`param_int` 和编译期常量表达式 |
| `E3015` | Error | `sema` | `integer` 赋值右侧不是展开期整数常量 | 右侧仅使用编译期可求值的整数常量表达式 |
| `E3016` | Error | `sema` | 读取了尚未赋值的 `integer` 变量 | 在读取前为该 `integer` 提供初值或赋值语句 |

---

## 4. 语义、位宽、层次与确定性冲突（`4xxx`）

| 代码 | 严重级别 | 阶段 | 触发原因 | 修复方法 |
| --- | --- | --- | --- | --- |
| `E4001` | Error | `sema` | 现代 NSX 命名结构体字面量 `S { ... }` 中的未知字段、重复字段或缺失字段（`NSX-8.6-004`） | 按 `S` 展开后的全部字段不重不漏地给出初始化项 |
| `E4010` | Error | `sema` | 非常量或非正位宽/数组长度、`reg` 初值使用了强转或非常量、参数类型不匹配、负/非常量 `_delay` | 位宽与数组长度使用正整数常量，`reg` 初值直接写常量字面量（如 `8'd0`） |
| `E4011` | Error | `sema` | 非法赋值左值（无下标写整个 `mem`、对 `reg`/`mem`/`output` 做部分位/切片写入 `r[3:0] := ...`、`.{...} =` 目标非法） | 存储器必须带下标 `m[addr] := v;`；寄存器部分更新应整宽拼接 `r := {r[7:4], v};` |
| `E4012` | Error | `sema` | 语法结构上下文错误（对 `reg`/`mem` 用 `=`、对 `wire`/`output` 用 `:=`、`proc` 外调用 `finish()`、`state` 外用 `goto`、`func` 外用 `return`、现代 NSX 中 `proc_name` 形参寄存器重复绑定或直接 `:=` 写入：`NSX-8.11-001`） | 时序元件用 `:=`、组合信号用 `=`，且 `proc_name` 独占寄存器仅通过过程启动传参更新 |
| `E4013` | Error | `sema` | 端口方向或未赋值变量错误（写入本模块 `input` 或子模块 `output`、内部调用 `func_in` 或外部调用 `func_out`、读取未赋值 `variable`） | 检查端口/控制端口方向，并在读取 `variable` 前完成赋值 |
| `E4014` | Error | `sema` | `func`/`proc`/实例参数个数不符、未知或重复命名参数、位置参数与命名参数混用 | 按 `declare`/`proc_name` 签名统一使用位置参数或命名参数 |
| `E4015` | Error | `sema` | 位选择/切片越界、`msb < lsb`，或子模块数组/结构体数组下标非常量或越界 | 保持位下标在 `[W-1:0]` 且 `msb >= lsb`，数组实例下标为 `[0..N-1]` 常量 |
| `E4016` | Error | `sema` | 类型/维度/成员不匹配（对标量取下标、省略 `mem`/数组实例/结构体数组下标、未知结构体字段或子端口、对整个结构体做算术运算） | 核对数组维度、结构体成员名及子模块 `declare` 端口 |
| `E4017` | Error | `sema` | 对 1 位信号使用归约一元运算符（`&`, `|`, `^`, `~&`, `~|`, `~^`：`NSX-2.3-010`） | 归约运算符仅适用于位宽 `>= 2` 的信号，1 位信号直接使用 `x` 或 `~x` |
| `E4018` | Error | `sema` | 位宽无法推导（无位宽整数字面量位于左操作数无法从右侧推导、`if-else` 两分支均无位宽等：`NSX-2.2-008`） | 补全显式位宽（如 `8'd1` 或 `8'(expr)`） |
| `E4019` | Error | `sema` | 常量求值或数学内建定义域错误（除零/模零、负移位量、`_sqrt`/`_log10`/`_pow`/`_int` 越界或 IEEE-754 溢出） | 保证除数非零、移位量非负且数值在合法有限范围内 |
| `E4020` | Error | `sema` | 同作用域内重复或冲突声明（信号、`declare`、`module`、`struct` 成员、`state_name`、标签等） | 删除重复声明或重命名，并保持 `declare` 与 `module` 一致 |
| `E4021` | Error | `sema` | 引用未声明的标识符/类型/`state_name`/`proc_name`/模块、`module` 前缺少 `declare`、未找到 `--top` 或存在递归实例化环 | 提前声明或 `#include` 对应头文件，并确保实例化层次无环 |
| `E4030` | Error | `sema` | 编译期即确定的无条件组合逻辑反馈环路（`NSX-5.3-024`），或 现代 NSX 未定义/非法 `#[...]` 属性（`NSX-8.1-006`） | 在环路中插入 `reg`（`:=`），或核对属性名、参数与作用目标 |
| `E4031` | Error | `sema` | 对同一 `wire`/`output` 的无条件并行双驱动（`NSX-5.3-017`），或 现代 NSX 的 `enum` 定义/编码违规、异类型 `enum`/`struct` 隐式混用或 `match` 模式类型/位宽不匹配（`NSX-8.3`、`8.4`、`8.6`） | 用 `alt`/`if-else` 仲裁驱动，跨类型转换使用显式 `E'(...)` |
| `E4032` | Error | `sema` | 对同一 `reg` 的无条件双写或 FSM 无条件多跳转（`NSX-5.3-018`），或 现代 NSX 的 `match` 缺末尾 `_`、`#[exhaustive]` 未完备、不可达分支（`NSX-8.4-003`〜`005`） | 汇聚至单个 `alt`，补全末尾 `_` 与遗漏变体并删除不可达分支 |
| `E4033` | Error | `sema` | 对同一 `mem` 常量地址的无条件双写（`NSX-5.3-019`），或 现代 NSX 结构体字面量字段类型/位宽不匹配（`NSX-8.6-004`） | 用 `alt`/`if-else` 仲裁同地址写，并对齐结构体各字段类型与位宽 |
| `E4034` | Error | `sema` | 现代 NSX 控制端口数组（`func_in`/`func_out`/`func_self f[N]`）所绑定的参数或返回端口数组长度与 `N` 不一致（`NSX-8.7-002`） | 将所有绑定的参数和返回端口均声明为长度相同的 `N` 元数组 |
| `E4035` | Error | `sema` | 现代 NSX `const func` 纯度/全路径 `return`/守卫直写违规（`NSX-8.8`），或泛型形参/实参/`::<...>` 类型或语法错误（`NSX-8.9`） | 保持 `const func` 纯组合且全路径返回，对齐泛型实参类别与 `::<...>` 写法 |
| `E4036` | Error | `sema` | 现代 NSX 泛型单态化循环依赖或展开深度超限（`NSX-8.9-003`） | 消除自递归或互递归的泛型实例化链 |
| `E4037` | Error | `sema` | 传入 现代 NSX 协议约束 `M : Proto` 的实参模块不符合 `Proto` 接口（`NSX-8.9-006`） | 使用 `module Impl : Proto` 显式继承，或保证端口/控制端口名、方向、类型与绑定完全一致 |
| `E4038` | Error | `sema` | 现代 NSX 包 `import` 错误：未知包或符号、跨包访问非 `pub` 私有符号，或导入命名冲突（`NSX-8.10-002`〜`004`） | 为导出符号添加 `pub`，检查 `nsx.toml` 的 `[dependencies]` 并消除重名冲突 |

---

## 5. 目标模式与仿真专用限制（`5xxx` 错误）

| 代码 | 严重级别 | 阶段 | 触发原因 | 修复方法 |
| --- | --- | --- | --- | --- |
| `E5001` | Error | `sema` | 在 `--target synth`（如 `nsx build`）下使用了 `simulation` 专用元素（`_init`、`_delay`、`_display`、`_write`、`_monitor`、`_finish`、`_stop`、`_time`、`_random`、`_readmem*`）或以 `simulation` 模块作为综合顶层 | 将测试平台移至 `[test].sources`，使用 `nsx sim` / `nsx test` 或 `--target sim` 运行 |
| `E5002` | Error | `sema` | 在 `_init` 块中调用过程 `proc(...)` 进行控制转移 | 改为在常规同步逻辑、`func` 或 `state` 内启动 `proc` |
| `E5003` | Error | `sema` | `_readmemh` / `_readmemb` 目标不是 `mem`、文件名非法、无法打开文件或数据格式/长度错误 | 确认目标为已声明 `mem`，并核对文件路径与十六进制/二进制格式 |

---

## 6. 静态质量检查 `nsx lint`（`W5xxx`）

| 代码 | 严重级别 | 阶段 | 触发原因 | 修复方法 |
| --- | --- | --- | --- | --- |
| `W5001` | Warning | `lint` | 未使用的符号（模块内从未被读取/引用的 `wire`、`reg`、`mem`、`func_self`、`proc_name`、`state_name`） | 删除冗余声明或将其连接到有效逻辑/输出 |
| `W5002` | Warning | `lint` | 未驱动的 `wire`/`output`，或从未通过 `:=` 写入的 `reg` | 为所有 `wire`/`output` 提供驱动；常量型 `reg` 改用 `wire` 或 `param_int` |
| `W5003` | Warning | `lint` | 隐式位宽截断，或负有符号常量到无符号目标的隐式转换 | 使用 `expr[W-1:0]`、`W'(expr)` 或 `W#(expr)` 显式说明位宽与符号转换 |
| `W5004` | Warning | `lint` | FSM 中从 `first_state` 不可达的状态，或无任何迁出边的死锁状态 | 修正状态迁移；含 `goto` 的分支请使用 `if / else if / else` |
| `W5005` | Warning | `lint` | 模块内部组合逻辑环路（含经由条件分支形成的环路） | 插入 `reg`（`:=`）打断组合反馈 |

---

## 7. SMT 形式化安全验证 `nsx verify`（`V60xx`）

| 代码 | 严重级别 | 阶段 | 触发原因 | 修复方法 |
| --- | --- | --- | --- | --- |
| `V6000` | Warning | `verify` | `--prove`（k-归纳法）在深度 `K` 内未发现反例但归纳步未收敛（`INCONCLUSIVE`） | 增大 `--bound K`（如 `--bound 40`）或收紧状态编码与控制条件 |
| `V6001` | Error | `verify` | 寄存器并行写冲突：非复位可达状态下同一 `reg` 的多条写守卫同时成立（`NSX-3.2-018`） | 使用 `--wave` 查看冲突周期，将更新汇聚至单个 `alt` 或互斥 `if / else if` |
| `V6002` | Error | `verify` | FSM 异状态同时跳转冲突：同周期指向不同状态的多个 `goto` 同时成立（`NSX-4.3-015`） | 将各状态跳转条件改为互斥分支 |
| `V6003` | Error | `verify` | 存储器同有效地址并行写冲突：`addr < depth` 同地址同时写入（`NSX-5.3-031`） | 用 `alt` 或地址保护仲裁多写口 |
| `V6004` | Error | `verify` | 存储器越界访问：可达读写地址满足 `addr >= depth`（`NSX-1.4-021`） | 对非 2 的幂深度存储器增加 `if (addr < DEPTH)` 保护或上限钳位 |
| `V6005` | Error | `verify` | 组合信号异值多驱动冲突：同一 `wire`/`output` 同时被驱动为不同值（`NSX-5.3-017`） | 将所有驱动合并进单个 `alt` 或 `if / else` |

---

## 8. 逻辑等价与翻译验证 `nsx lec`（`V61xx` / `V62xx`）

| 代码 | 严重级别 | 阶段 | 触发原因 | 修复方法 |
| --- | --- | --- | --- | --- |
| `V6100` | Warning | `verify` | 因建模限制导致等价性未定（`INCONCLUSIVE`：归纳深度不足、外部黑盒 `interface`、多时钟、时钟作数据等） | 增大 `--bound K` 或拆分为单相同步子模块分别验证 |
| `V6101` | Error | `verify` | 对比两模块的外部端口缺失/多余或方向不匹配（`PORT_MISMATCH`：`NSX-0.1-003`） | 对齐两侧 `declare` 中的端口名与方向 |
| `V6102` | Error | `verify` | 对比两模块的同名外部端口位宽不一致（`PORT_MISMATCH`：`NSX-0.1-003`） | 对齐同名端口位宽 |
| `V6103` | Error | `verify` | 检出导致外部输出或次态不一致的输入序列（`NOT_EQUIVALENT`） | 配合 `--wave diff.vcd`（或 `.json`）查看最短分歧波形定位差异 |
| `V6201` | Error | `verify` | `nsx lec --codegen`：生成 SV 中缺少目标模块，或端口名/方向/位宽与 CoreIR 不符 | 检查 `--top` 与构建选项（若可复现请提交编译器 Issue） |
| `V6202` | Error | `verify` | `nsx lec --codegen`：生成 SV 的组合输出（`output`/`inout`）与 CoreIR 不一致 | 对比 `-O0 --debug` 与 `-O2` 输出并最小化复现 |
| `V6203` | Error | `verify` | `nsx lec --codegen`：生成 SV 的时序元件（`reg`/`mem` 次态、维度或复位敏感性）与 CoreIR 不一致 | 检查所报存储元件的初值、复位设置及优化等级 |

---

## 实战调试示例（修复前 / 修复后）

### 示例 1：编译期即检出的无条件双写（`E4032`）

对同一寄存器 `r` 无条件编写两条 `:=` 时，`nsx check` 会立即报 `E4032`：

<!-- nsx-doc-test: expect-compile-error=E4032 -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare UncondRegConflict {
    input a[8];
    input b[8];
    output q[8];
}

module UncondRegConflict {
    reg r[8] = 8'd0;
    r := a;
    r := b; // Error E4032: 同一寄存器无条件并行双写
    q = r;
}
```

### 示例 2：SMT 检出存储器越界（`V6004`）并修复至 `PROVED`

深度为 `6` 的存储器 `mem lut[6][8];` 直接使用 3 位地址 `addr[3]`（范围 `0..7`）索引时，编译可通过，但 `nsx verify` 会检出 `addr == 6, 7` 时的越界访问（`V6004`）：

<!-- nsx-doc-test: top=UnsafeLut6 expect-verify-fail=V6004 -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare UnsafeLut6 {
    input addr[3];
    input wdata[8];
    output rdata[8];
    func_in write(addr, wdata);
}

module UnsafeLut6 {
    mem lut[6][8];
    if (write) {
        lut[addr] := wdata; // V6004: addr == 6, 7 越界写
    }
    rdata = lut[addr]; // V6004: addr == 6, 7 越界读
}
```

通过 `in_range = (addr < 3'd6);` 同时保护读写后，`nsx verify --prove` 可将全部 5 项安全性证明为 `PROVED`：

<!-- nsx-doc-test: id=ref08 top=SafeLut6 verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare SafeLut6 {
    input addr[3];
    input wdata[8];
    output rdata[8];
    output addr_err;
    func_in write(addr, wdata);
}

module SafeLut6 {
    mem lut[6][8];
    wire in_range;
    in_range = (addr < 3'd6);

    if (write & in_range) {
        lut[addr] := wdata;
    }
    if (in_range) {
        rdata = lut[addr];
    } else {
        rdata = 8'd0;
    }
    addr_err = ~in_range;
}
```

<StudioLink target="ref08" title="Ref 9: SafeLut6（V6004 越界保护 -> PROVED）" top="SafeLut6" autorun="verify" />
