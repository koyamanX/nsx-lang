---
# SPDX-License-Identifier: Apache-2.0
layout: home

hero:
  name: "NSX 1.1"
  text: "与 AI 智能体一起，安全编写硬件电路"
  tagline: "通过语言设计与数学证明，彻底解决 AI 编写 Verilog 时常见的锁存器、写入冲突与幻觉问题。借助内置规范的 MCP 与零测试平台形式化验证，让 AI 自主修复电路并输出高可读 SystemVerilog。"
  actions:
    - theme: brand
      text: "▶ 在浏览器中体验 (Web Studio)"
      link: "#quickstart"
    - theme: alt
      text: "接入 AI 智能体 (MCP)"
      link: "#ai-mcp"
    - theme: alt
      text: "开始教程 →"
      link: /zh/tutorial/00-hello-world

features:
  - title: "内置规范的防幻觉 MCP"
    details: "二进制直接内置全部 972 条语言规范与合规测试（nsx mcp）。结合关联规范 ID 的 JSON 诊断与修复建议，让 Claude Code、Codex 等 AI 智能体零幻觉设计与自主修复。"
  - title: "用数学证明拦截 AI 电路缺陷"
    details: "零测试平台自动提取 5 大安全性，内置 Bitwuzla SMT 求解器无界证明无写入冲突与存储越界；发现缺陷时即时将最短反例返回给 AI 与开发者。"
  - title: "对 AI 与人类同样友好的简洁语法"
    details: "在自动管理时钟与复位的单相同步模型上以“行为主体”编写；组合（=）与寄存器（:=）、优先（alt）与并行（any）清晰分明，从结构上防止意外锁存器。"
  - title: "直接融入既有流程的 1:1 SV 输出"
    details: "兼顾 1:1 保留层次、信号与 FSM 状态的高可读 SystemVerilog（-O0 --debug）与高效综合输出（-O2），无缝对接既有 Vivado、Verilator 与 Verilog/SV IP。"
  - title: "可视化审查 AI 生成的电路"
    details: "内置四值（0/1/X/Z）周期仿真器与框图、状态转移图、过程流程图，支持源码、电路图与波形三向联动交叉探测，直观审查 AI 设计的硬件行为。"
  - title: "不阻塞 AI 迭代的单二进制极速闭环"
    details: "将格式化、语法检查、Lint、形式化证明、覆盖率测试与综合前 PPA 评估融于单一命令，无需等待外部 EDA 启动。"
---

<script setup lang="ts">
import { withBase } from 'vitepress';
declare const __NSX_SHOW_V1_1_DOCS__: boolean | undefined;
const showV1_1 =
  typeof __NSX_SHOW_V1_1_DOCS__ === 'boolean' ? __NSX_SHOW_V1_1_DOCS__ : false;
</script>

## 为什么 AI 智能体在传统 Verilog / SystemVerilog 上容易失败？

软件开发已因 AI 编程智能体大幅提速，但在传统 HDL 领域，AI 生成的 RTL 容易引入锁存器、竞态冲突，且 AI 自己编写的测试平台往往会漏掉关键缺陷。NSX 从底层设计为 **AI 与工程师安全协作的硬件开发基础设施**。

| 挑战 | 传统 Verilog / SystemVerilog + AI | NSX 1.1 + AI 智能体 |
| --- | --- | --- |
| **样板陷阱** | 时钟、复位与隐式锁存器陷阱多，AI 生成代码脆弱 | **行为主体 × 单相同步**简洁明了，从结构上防止意外锁存器 |
| **验证缺口** | AI 编写的测试平台容易遗漏边界条件与写入冲突 | **零测试平台 SMT 形式化验证**自动无界证明硬件安全性 |
| **规范幻觉** | AI 容易捏造无效语法或误解含糊规范 | **内置全部 972 条规范的 `nsx mcp`**，支持实时检索与自主修复 |
| **工程落地** | 新语言难以接入既有 EDA 流程与商业 IP | **1:1 可调试 SystemVerilog** 无缝接入 Vivado、Verilator 与既有 IP |

::: tip 实战级验证案例：约 1,300 行可启动 Linux 的 RISC-V SoC（chibiV）
NSX 的表达力与形式化验证远不止于小型计数器。具备 RV32IMA + Sv32 MMU、可启动 Linux 的实用 RISC-V SoC **[chibiV](https://github.com/nsx-lang/chibiV)** 仅用约 1,300 行 NSX 编写，并通过 `nsx verify` 完成安全性证明。<span v-if="showV1_1">欢迎查阅循序渐进的 <a :href="withBase('/zh/tutorial/riscv/')">RISC-V CPU 实战教程</a>。</span>
:::

## 一键体验 NSX 1.1 {#quickstart}

示例电路是一个**8 位饱和计数器**（常用于音视频钳位与性能计数）：达到上限 `255`（`0xFF`）时不会溢出回绕到 `0`，而是**保持在 `255`（饱和）**。

点击 **“▶ 在 Web Studio 中打开”**，无需安装即可在浏览器中操作电路图、SMT 形式化验证、波形与生成的 SystemVerilog。

<!-- nsx-doc-test: group=home-quickstart path=src/main.nsx top=SaturatingCounter verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare SaturatingCounter {
    input step[8];
    output count[8];
    output saturated;
    func_in add_step(step);
    func_in clear();
}

module SaturatingCounter {
    reg acc[8] = 8'd0;
    wire wide_sum[9];
    wire will_overflow;

    wide_sum = 9'(acc) + 9'(step);
    will_overflow = wide_sum[8];

    alt {
        clear : acc := 8'd0;
        add_step : acc := if (will_overflow) 8'hFF else wide_sum[7:0];
    }

    count = acc;
    saturated = (acc == 8'hFF);
}
```

::: details 随附仿真测试平台（tests/TbSaturatingCounter.nsx — 可在 Web Studio 中运行波形）
<!-- nsx-doc-test: group=home-quickstart path=tests/TbSaturatingCounter.nsx -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare TbSaturatingCounter simulation {}

module TbSaturatingCounter {
    SaturatingCounter dut;

    _init {
        seq {
            // 连续三次加 100 -> 100, 200, 255（保持饱和不回绕）-> clear 清零
            dut.add_step(8'd100);
            dut.add_step(8'd100);
            dut.add_step(8'd100);
            _delay(1);
            _display("saturated=%d count=%d", dut.saturated, dut.count);
            dut.clear();
            _delay(1);
            _display("after clear: count=%d", dut.count);
            _finish;
        }
    }
}
```
:::

<StudioLink target="home-quickstart" title="NSX 1.1 快速开始：8 位饱和计数器" top="SaturatingCounter" autorun="diagram" />

::: details 面向首次接触 HDL（硬件描述语言）的软件工程师指南
电路并非从上到下逐行执行，而是**所有单元围绕同一时钟每周期并行运行**（**单相同步**）。NSX 以“**何时启动何种操作**（**行为主体**）”编写电路，只需以下 4 点即可读懂：

- **`declare` / `module`**：对外接口头文件（引脚 `input` / `output` 与触发端口 `func_in`）与内部实现。
- **`wire` 与 `=`**：不保存状态、在当周期即时计算的信号线（`9'(...)` 为检测进位的 9 位扩展）。
- **`reg` 与 `:=`**：保存状态的寄存器；`:=` 表示预约在下一时钟上升沿更新。
- **`alt { ... }`**：相当于 `if / else if` 的优先分支；即使 `clear` 与 `add_step` 同时到来也由排在前面的 `clear` 优先执行，避免双重写冲突。
:::

## 安装 {#安装}

可从 [GitHub Releases](https://github.com/nsx-lang/nsx-lang/releases) 下载对应操作系统的发布包进行安装。每个发行包均完整包含 `nsx`、`nsxc`、`nsxd`（LSP 服务器）、`firtool` 以及 Vim / Neovim / Emacs 编辑器插件（`share/nsx/editors/`）。

::: code-group

```sh [Linux]
# Ubuntu / Debian (.deb 安装包)
curl -fLO https://github.com/nsx-lang/nsx-lang/releases/download/v1.1.0/nsx-lang_1.1.0_amd64.deb
sudo apt install ./nsx-lang_1.1.0_amd64.deb

# Fedora / RHEL / Rocky Linux (.rpm 安装包)
curl -fLO https://github.com/nsx-lang/nsx-lang/releases/download/v1.1.0/nsx-1.1.0-linux-x86_64.rpm
sudo dnf install ./nsx-1.1.0-linux-x86_64.rpm

# 通用 Linux 发行版 (.tar.gz 压缩包)
curl -fLO https://github.com/nsx-lang/nsx-lang/releases/download/v1.1.0/nsx-1.1.0-linux-x86_64.tar.gz
mkdir -p ~/.local
tar -xzf nsx-1.1.0-linux-x86_64.tar.gz -C ~/.local --strip-components=1
export PATH="$HOME/.local/bin:$PATH"

nsx --version
```

```sh [macOS]
# macOS (Apple Silicon / arm64)
curl -fLO https://github.com/nsx-lang/nsx-lang/releases/download/v1.1.0/nsx-1.1.0-macos-arm64.tar.gz
mkdir -p ~/.local
tar -xzf nsx-1.1.0-macos-arm64.tar.gz -C ~/.local --strip-components=1
export PATH="$HOME/.local/bin:$PATH"

nsx --version
```

```powershell [Windows]
# Windows (x86_64 / PowerShell)
Invoke-WebRequest `
  -Uri "https://github.com/nsx-lang/nsx-lang/releases/download/v1.1.0/nsx-1.1.0-windows-x86_64.zip" `
  -OutFile "nsx-1.1.0-windows-x86_64.zip"

Expand-Archive -Path "nsx-1.1.0-windows-x86_64.zip" -DestinationPath "$HOME\nsx-temp" -Force
New-Item -ItemType Directory -Force -Path "$HOME\nsx" | Out-Null
Copy-Item -Path "$HOME\nsx-temp\nsx-1.1.0-windows-x86_64\*" -Destination "$HOME\nsx" -Recurse -Force
Remove-Item "$HOME\nsx-temp" -Recurse -Force

$env:Path = "$HOME\nsx\bin;$env:Path"
nsx --version
```

:::

:::: details 从源码本地编译构建
配置 CIRCT SDK（`firtool-1.164.0`）后通过 CMake + Ninja 构建（首次运行自动获取 Bitwuzla；详见 [BUILD.md](https://github.com/nsx-lang/nsx-lang/blob/develop/BUILD.md)）：

::: code-group

```sh [Linux]
# Ubuntu 22.04 / 24.04 & Debian (x86_64)
sudo apt-get update && sudo apt-get install -y --no-install-recommends \
  git ca-certificates curl tar xz-utils build-essential clang lld cmake ninja-build \
  python3 verilator z3 libz3-dev zlib1g-dev libxml2-dev

git clone https://github.com/nsx-lang/nsx-lang.git && cd nsx-lang
curl -fsSL -o /tmp/circt.tar.gz \
  https://github.com/llvm/circt/releases/download/firtool-1.164.0/circt-full-shared-linux-x64.tar.gz && \
mkdir -p .tools/circt && tar -xzf /tmp/circt.tar.gz -C .tools/circt && rm -f /tmp/circt.tar.gz

source scripts/env.sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
cmake --install build --prefix ~/.local
```

```sh [macOS]
# macOS (Apple Silicon / arm64, Xcode Command Line Tools + Homebrew)
brew install git curl cmake ninja python verilator z3

git clone https://github.com/nsx-lang/nsx-lang.git && cd nsx-lang
curl -fsSL -o /tmp/circt-static.tar.gz \
  https://github.com/llvm/circt/releases/download/firtool-1.164.0/circt-full-static-macos-arm64.tar.gz && \
mkdir -p .tools/circt && tar -xzf /tmp/circt-static.tar.gz -C .tools/circt && rm -f /tmp/circt-static.tar.gz

source scripts/env.sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
cmake --install build --prefix ~/.local
```

```powershell [Windows]
# Windows (x86_64 / Visual Studio 2022 C++ Build Tools + CMake + Ninja + 7-Zip)
git clone https://github.com/nsx-lang/nsx-lang.git; Set-Location nsx-lang
Invoke-WebRequest -Uri "https://github.com/llvm/circt/releases/download/firtool-1.164.0/circt-full-static-windows-x64.zip" -OutFile "$env:TEMP\circt.zip"
New-Item -ItemType Directory -Path ".tools/circt" -Force | Out-Null
& "C:\Program Files\7-Zip\7z.exe" x "$env:TEMP\circt.zip" "-o.tools/circt" -y

$vsPath = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
& "$vsPath\Common7\Tools\Launch-VsDevShell.ps1" -Arch amd64 -HostArch amd64 -SkipAutomaticLocation

$env:PATH = "$PWD\.tools\circt\firtool-1.164.0\bin;$env:PATH"
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=cl -DCMAKE_CXX_COMPILER=cl -DCMAKE_PREFIX_PATH="$PWD/.tools/circt/firtool-1.164.0"
cmake --build build --target nsx nsxc nsxd nsx-opt
cmake --install build --prefix "$HOME\nsx"
```

:::
::::

## 编辑器支持

工具链内置的语言服务器 **`nsxd`** 为主流编辑器提供实时语法/语义诊断、Lint 警告、已解析位宽悬停提示、跳转定义、查找引用、符号重命名与保存时自动格式化（`nsx fmt`）。**VS Code 扩展（`vscode-nsx`）** 还进一步集成了单键验证/仿真 CodeLens、交互式框图/FSM/流程图、四值波形查看器以及三向联动交叉探测。

::: code-group

```sh [VS Code]
# 从 GitHub Releases 下载 .vsix 并安装至 VS Code
curl -fLO https://github.com/nsx-lang/nsx-lang/releases/download/v1.1.0/vscode-nsx-1.1.0.vsix
code --install-extension ./vscode-nsx-1.1.0.vsix
```

```lua [Neovim (lazy.nvim)]
-- lua/plugins/nsx.lua (lazy.nvim + Neovim 0.11+ vim.lsp.config)
return {
  dir = "/usr/share/nsx/editors/vim",
  -- (若将 .tar.gz 解压至 ~/.local: dir = vim.fn.expand("~/.local/share/nsx/editors/vim"),)
  name = "nsx.vim",
  ft = { "nsx" },
  config = function()
    vim.lsp.config("nsxd", {
      cmd = { "nsxd", "--stdio" },
      filetypes = { "nsx" },
      root_markers = { "nsx.toml", ".git" },
    })
    vim.lsp.enable("nsxd")
  end,
}
```

```sh [Vim]
# 将安装包内置的 Vim 插件软链接至 ~/.vim/pack
mkdir -p ~/.vim/pack/nsx/start
ln -s /usr/share/nsx/editors/vim ~/.vim/pack/nsx/start/vim-nsx
# (若将 .tar.gz 解压至 ~/.local: ln -s ~/.local/share/nsx/editors/vim ~/.vim/pack/nsx/start/vim-nsx)
```

```elisp [Emacs]
;; 加载安装包内置的 nsx-mode.el 并连接 eglot (nsxd --stdio)
(use-package nsx-mode
  :load-path "/usr/share/nsx/editors/emacs"
  ;; (若将 .tar.gz 解压至 ~/.local: :load-path "~/.local/share/nsx/editors/emacs")
  :mode ("\\.nsx\\'" "\\.nsl\\'")
  :hook (nsx-mode . eglot-ensure))
```

:::

## AI 智能体集成（Skills / MCP） {#ai-mcp}

只需一行命令，即可将 `nsx` 二进制内置的 MCP 服务器（`nsx mcp`）与随包附带的 RTL 设计技能（`nsx-design`）接入主流 AI 编程智能体：

::: code-group

```sh [Claude Code]
# 注册 nsx mcp 服务器并安装 nsx-design 技能（单行命令）
claude mcp add --scope user nsx -- nsx mcp && mkdir -p ~/.claude/skills && ln -sfn /usr/share/nsx/skills/nsx-design ~/.claude/skills/nsx-design
# (.tar.gz 解压至 ~/.local: ~/.local/share/nsx/skills/nsx-design)
# (Windows PowerShell: claude mcp add --scope user nsx -- nsx mcp; New-Item -ItemType Directory -Force "$HOME\.claude\skills" | Out-Null; Copy-Item -Recurse -Force "$HOME\nsx\share\nsx\skills\nsx-design" "$HOME\.claude\skills\nsx-design")
```

```sh [Codex]
# 注册 nsx mcp 服务器并安装 nsx-design 技能（单行命令）
codex mcp add nsx -- nsx mcp && mkdir -p ~/.agents/skills && ln -sfn /usr/share/nsx/skills/nsx-design ~/.agents/skills/nsx-design
# (.tar.gz 解压至 ~/.local: ~/.local/share/nsx/skills/nsx-design)
# (Windows PowerShell: codex mcp add nsx -- nsx mcp; New-Item -ItemType Directory -Force "$HOME\.agents\skills" | Out-Null; Copy-Item -Recurse -Force "$HOME\nsx\share\nsx\skills\nsx-design" "$HOME\.agents\skills\nsx-design")
```

```sh [Antigravity (agy)]
# 通过随包插件一次性同时启用 nsx mcp 与 nsx-design 技能（单行命令）
mkdir -p ~/.gemini/config/plugins && ln -sfn /usr/share/nsx/plugins/nsx ~/.gemini/config/plugins/nsx
# (.tar.gz 解压至 ~/.local: ~/.local/share/nsx/plugins/nsx)
# (Windows PowerShell: New-Item -ItemType Directory -Force "$HOME\.gemini\config\plugins" | Out-Null; Copy-Item -Recurse -Force "$HOME\nsx\share\nsx\plugins\nsx" "$HOME\.gemini\config\plugins\nsx")
```

:::

::: details `nsx mcp` 内置提供的 7 项工具
`nsx mcp` 是零外部运行时依赖的 JSON-RPC 2.0（stdio）MCP 服务器，向 AI 智能体提供以下 7 项工具：

- **`nsx_spec_lookup`**：无幻觉检索全部 972 条 NSX 语言、EBNF 与 CLI 规范
- **`nsx_check`**：语法、语义、位宽与确定性冲突检查，返回 `spec_id` 与自动修复建议（Fix-it）
- **`nsx_lint`**：静态质量检查（`W5001`〜`W5005`）与修复建议
- **`nsx_verify`**：内置 Bitwuzla BMC / k-归纳法安全性证明与反例输出
- **`nsx_test`**：内置四值仿真器运行测试平台并汇总覆盖率指标
- **`nsx_diagram`**：生成结构框图（`block`）、状态转移图（`fsm`）与过程流程图（`flow`）
- **`nsx_ppa`**：联动 Yosys 进行综合前门面积、触发器/存储位数与关键路径级数估算
:::

## CLI 快速开始

安装完成后，可通过统一命令行完成创建项目、静态质量检查、无界 SMT 安全性证明、测试覆盖率运行及 SystemVerilog 生成：

```sh
# 1. 创建新项目（自动生成 nsx.toml 与 src/main.nsx）
nsx new my_counter
cd my_counter

# 2. 代码格式检查、语法/语义检查与静态质量检查（W5001-W5005）
nsx fmt --check
nsx check
nsx lint --deny-warnings

# 3. 基于 Bitwuzla SMT 的 5 项隐式安全性 k-归纳法证明（无需测试平台）
nsx verify --prove

# 4. 并行运行 simulation 测试模块并统计覆盖率
nsx test --coverage

# 5. 生成 SystemVerilog（target/my_counter.sv）
nsx build
```

::: details `nsx` 命令用法（子命令一览）
在 `nsx.toml` 项目内执行 `nsx <子命令> [选项]`，或直接指定 `.nsx` / `.nsl` 文件：

| 子命令 | 用途与常用选项 |
| --- | --- |
| `nsx new <NAME>` | 创建新项目（`nsx.toml` 与 `src/main.nsx`） |
| `nsx fmt` | 自动格式化代码（`--check` 仅检查差异） |
| `nsx check` | 不生成代码，高速检查语法、语义、位宽与确定性冲突 |
| `nsx lint` | 静态质量检查 `W5001`〜`W5005`（`--deny-warnings` 作为 CI 门禁） |
| `nsx verify` | SMT 形式化验证（`--prove` k-归纳法证明，`--wave` 反例波形） |
| `nsx sim` | 四值（`0/1/X/Z`）仿真（`--wave` 波形，`--fast` Verilator 加速） |
| `nsx test` | 并行运行 `simulation` 测试平台（`--coverage` 统计覆盖率） |
| `nsx build` | 生成 SystemVerilog 至 `target/<name>.sv`（`-O2` 综合 / `-O0 --debug` 1:1 调试） |
| `nsx diagram` | 导出结构图（`--kind block\|fsm\|flow`，`--format svg\|mermaid\|json`） |
| `nsx lec` | 证明两设计（`<old> <new>`）逻辑等价或验证生成 SV（`--codegen`） |
| `nsx ppa` | 联动 Yosys 评估综合前面积、FF/存储位数与逻辑级数 |
| `nsx mcp` | 启动面向 AI 智能体的 MCP（JSON-RPC 2.0 / stdio）服务器 |
| `nsx update` | 自动识别安装方式（`deb`/`rpm`/`archive`/`source`），校验 SHA-256 并从发布版本自动升级（`--check`、`--version TAG`、`--json`） |
:::

::: details `nsx new` 生成的项目目录结构
执行 `nsx new my_counter` 生成开箱即用的最小项目：

```text
my_counter/
├── nsx.toml       # 包配置、源码列表与依赖定义
├── src/main.nsx   # 可综合初始 RTL 模块
├── (tests/)       # nsx test 用的 simulation 测试平台目录（可选）
└── (target/)      # nsx build 生成的 SystemVerilog 输出目录
```

```toml
# nsx.toml
[package]
name = "my_counter"
edition = "1.1"

[build]
sources = ["src/main.nsx"]
```

```text
// src/main.nsx
declare main {
    input a[8];
    output y[8];
}
module main {
    y = a;
}
```
:::

::: details 语法与语义检查（`nsx check`）及诊断代码说明
不执行代码生成而高速运行前端检查（类似 `cargo check`）。诊断代码首字母表示类别（**`E`** = 错误 / **`W`** = Lint 警告 / **`V`** = 形式化违例），千位表示阶段：

- **`E1xxx`（词法 / 预处理）**：非法字面量、缺失 `#include`、宏展开错误
- **`E2xxx`（语法分析）**：EBNF 文法错误（括号、分号、声明顺序）
- **`E3xxx`（`generate` 展开）**：循环超限（`E3001`）或循环条件依赖运行时信号（`E3002`）
- **`E4xxx`（语义 / 位宽 / 确定性双重写）**：重复声明（`E4020`）、未声明引用（`E4021`）、位宽不匹配及无条件双重写（**`E4031`**：`wire`/`output`、**`E4032`**：`reg`、**`E4033`**：同一存储地址）
:::

::: details 什么是静态质量检查（`nsx lint`）？
在仿真前检查 5 类易导致综合或上板故障的隐患（`--deny-warnings` 可作 CI 门禁）：

- **`W5001`（未使用符号）**：从未引用的 `wire`、`reg`、`mem`、`proc_name`、`state_name` 等
- **`W5002`（未驱动 / 未写入）**：未驱动的 `wire` / `output` 或未更新（`:=`）的 `reg`
- **`W5003`（隐式截断 / 符号混用）**：宽向窄隐式截断或有符号/无符号混算
- **`W5004`（FSM 不可达 / 死锁状态）**：无法从初始态到达或无出边的状态
- **`W5005`（组合逻辑环路）**：未经过寄存器而信号自我循环依赖
:::

::: details 什么是 SMT 安全性证明（`nsx verify --prove`）？
利用内置 Bitwuzla 穷举检验**所有可能输入组合**。默认为有界检验（BMC），`--prove` 通过 **k-归纳法** 零测试平台证明**无限周期内**以下 5 项安全（违例时输出最短反例波形）：

- **`V6001`（寄存器并行写冲突）**：同周期对同一 `reg` 多个写条件同时成立
- **`V6002`（FSM 双重转移）**：同周期跳向不同状态的多个 `goto` 同时成立
- **`V6003`（存储器写碰撞）**：同周期向同一存储地址多次写入
- **`V6004`（存储器越界访问）**：访问 `addr >= depth`
- **`V6005`（组合多驱动冲突）**：同一 `wire` / `output` 被同时驱动不同值
:::

::: details 什么是并行测试与覆盖率（`nsx test --coverage`）？
在内置四值（`0/1/X/Z`）仿真器上并行运行所有 `declare ... simulation` 测试平台（`_finish` 为 PASS，`_stop` 或超时为 FAIL），`--coverage` 汇总 4 项指标（`--coverage-json` 输出 JSON）：

- **行覆盖率（Line）**：各行为语句是否至少执行一次（列出未覆盖行）
- **条件守卫覆盖率（Guard）**：`if`、`alt`、`any`、`func`、`proc` 各条件触发次数
- **FSM 状态覆盖率（State）**：全部 `state_name` 的已访问与未访问状态
- **FSM 转移覆盖率（Transition）**：各转移边（`from -> to`）通过次数
:::

## 文档结构

<DocStructureTable />

## 社区与联系我们

- **讨论、提问与建议**：关于 NSX 的使用疑问、电路设计交流、功能建议与反馈，欢迎前往 **[GitHub Discussions](https://github.com/nsx-lang/nsx-lang/discussions)**。
- **邮件与个别咨询**：[联系我们页面](./contact/index.md)（`contact@nsx-lang.org`）
