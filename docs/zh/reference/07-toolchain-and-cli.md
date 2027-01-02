<!-- SPDX-License-Identifier: Apache-2.0 -->
# 8. 工具链 CLI 与 `nsx.toml` 参考

本章汇总 `nsx.toml` 工程清单、`nsx` 全部子命令、`nsxc` 独立编译器、`nsxd` 语言服务器、`nsx mcp` AI 服务器与诊断代码体系。

## 工程清单 `nsx.toml`

| 键 | 类型 | 说明 |
| --- | --- | --- |
| `package.name` | 字符串（必填） | 包名，决定 `target/<name>.sv` 名称及依赖标识 |
| `package.version` / `edition` | 字符串（可选） | 版本（默认 `"0.1.0"`）/ 语言版本（`"1.0"` 或 `"1.1"`，省略默认 `"1.0"`，`nsx new` 默认生成 `"1.1"`） |
| `build.sources` | 字符串数组（必填） | 可综合 `.nsx` 源码列表（按顺序编译） |
| `build.top` | 字符串（可选） | 默认顶层模块名 |
| `build.options` | 字符串数组（可选） | 允许 10 项电路与构建选项：`--clock-edge`、`--reset-polarity`、`--reset-mode`、`--clock-name`、`--reset-name`、`--target`、`--compat`、`--edition`、`-O0`/`-O1`/`-O2`、`--debug` |
| `test.sources` | 字符串数组（可选） | 测试平台 `.nsx` 源码列表 |
| `dependencies.<pkg>` | 内联表（可选） | `{ path = "../dir" }` 或 `{ git = "URL", tag = "v1.1.0" }` / `{ git = "URL", rev = "SHA" }`（现代 NSX 使用 `pub` / `import` 引用） |

```toml
[package]
name = "my_acc"
version = "0.1.0"
edition = "1.1"

[build]
sources = ["src/step_acc.nsx"]
top = "StepAcc"
options = ["--reset-polarity", "active-low", "--reset-mode", "sync"]

[test]
sources = ["tests/tb_step_acc.nsx"]
```

## 工程工具 `nsx` 全子命令

| 子命令 | 常用选项 | 用途与退出码 |
| --- | --- | --- |
| `nsx new <NAME>` | — | 创建新工程目录（`edition = "1.1"` 的 `nsx.toml` + `src/main.nsx`） |
| `nsx fmt` | `--check`, `--build-only`, `--lines START:END [FILE]` | 格式化源码（`--build-only` 仅格式化 `build.sources`；`--check`：`0`=无差异、`1`=有差异、`2`=错误） |
| `nsx check` | `-O0`, `-O1`, `-O2`, `--debug` | 不生成代码，高速执行语法、位宽与确定性冲突检查 |
| `nsx lint` | `--deny-warnings`, `--diagnostics-json FILE` | 静态质量检查 `W5001`〜`W5005` |
| `nsx verify` | `--top`, `--bound K`, `--prove`, `--wave FILE`, `--emit-smt2 FILE`, `--json` | Bitwuzla 有界 / k-归纳法安全证明（`0`=安全/已证、`1`=违例/未定、`2`=执行错误） |
| `nsx sim` | `--top`, `--max-cycles`, `--reset-cycles`, `--sim-stim`, `--wave`, `--fast`, `--json` | 四值周期仿真（支持 `.vcd`/`.json` 波形与 `--fast` Verilator 加速） |
| `nsx test` | `--filter`, `--max-cycles`, `-j N`, `--coverage`, `--coverage-json`, `--fast`, `--json` | 并行运行全部 `simulation` 测试平台并汇总覆盖率 |
| `nsx build` | `-O0`, `-O1`, `-O2`（默认）, `--debug`, `--emit-debug-map FILE`, `--emit-nsl [FILE]` | 输出至 `target/<package.name>.sv`（附加 `--emit-nsl` 时同步输出纯 NSL 源码） |
| `nsx lec` | `<LHS> <RHS> [--prove] [--wave FILE]`, `--codegen [--backend smt\|lean]` | 两电路逻辑等价证明（重构/NSL 迁移）或代码生成翻译验证 |
| `nsx diagram` | `--kind block\|fsm\|flow`, `--format json\|svg\|mermaid`, `--top`, `-o` / `--output FILE` | 生成框图、FSM 状态图或过程流程图 |
| `nsx ppa` | `--top`, `--yosys PATH`, `-O0\|-O1\|-O2\|--debug`, `--keep-dsp`, `--json` | 通过 Yosys 估算门数、DSP 数（`--keep-dsp`）、FF/存储位宽与关键路径逻辑深度 |
| `nsx mcp` | `--help` | 启动面向 AI 编程代理的 MCP（JSON-RPC 2.0 / stdio）服务器 |
| `nsx update` | `--check`, `--yes` / `-y`, `--version TAG`, `--install-type TYPE`, `--json` | 自动识别安装方式（`deb`/`rpm`/`archive`/`source`），校验 SHA-256 并从发布版本自动升级（`0`=成功/已是最新、`1`=拒绝/校验失败、`2`=执行错误） |

```sh
# 常用完整验证流水线
nsx fmt --check && nsx check && nsx lint --deny-warnings && nsx verify --prove && nsx test --coverage
nsx build
nsx lec old_ctrl.nsl new_ctrl.nsx --prove
nsx diagram --kind fsm --format mermaid --top FsmProcDemo
nsx ppa --top StepAcc
```

## 独立编译器 `nsxc`、语言服务器 `nsxd` 与 `nsx mcp`

- **`nsxc`**：支持 `--check`、`-E`（仅预处理）、`-I` / `-D` / `-U`、`--compat strict|nsl`、`--edition 1.0|1.1`、`--emit-nsl FILE`、`--target synth|sim`、`-O0`〜`-O2`、`--debug`、`--diagnostics-json`。
- **`nsxd`**：LSP 3.17 语言服务器（`nsxd --stdio` / `--log-stderr`），为 VS Code / Neovim / Vim / Emacs 提供实时诊断、悬停位宽、跳转与格式化。
- **`nsx mcp`**：暴露 7 个工具（`nsx_spec_lookup`、`nsx_check`、`nsx_lint`、`nsx_verify`、`nsx_test`、`nsx_diagram`、`nsx_ppa`），支持 `manifest_dir`、`path`、`source` 与 `files` 输入。

## 诊断代码与修复指南

完整的 65 个诊断与错误代码（`E1000`〜`E5003`、`W1010`/`I1010`/`H1010`、`W5001`〜`W5005`、`V6000`〜`V6203`）、CLI 退出码、Diagnostic 1.0 JSON 格式以及可执行修复示例请参阅 **[第 9 章：诊断与错误代码参考](./08-diagnostics-and-error-codes.md)**。

| 代码范围 | 阶段 | 常见原因与修复 |
| --- | --- | --- |
| `E1xxx` / `E2xxx` / `E3xxx` | 词法 / 语法 / `generate` | 字面量、缺失 `#include`、保留字（`E2002`）、循环超限（`E3001`） |
| `E4xxx` | 语义 / 位宽 / 确定性冲突 | `reg` 初值强转（`E4010`）、未声明（`E4021`）、无条件双写（`E4031`/`E4032`/`E4033`） |
| `W5001`〜`W5005` | 静态 Lint | 未使用（`W5001`）、未驱动（`W5002`）、隐式截断（`W5003`）、FSM 不可达/死锁（`W5004`）、组合环路（`W5005`） |
| `V6001`〜`V6005` | SMT 形式验证 | 寄存器冲突（`V6001`）、FSM 双跳转（`V6002`）、存储写冲突（`V6003`）、越界（`V6004`）、组合多驱动（`V6005`） |
