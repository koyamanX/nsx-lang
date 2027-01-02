<!-- SPDX-License-Identifier: Apache-2.0 -->
# 开发者指南

本页简要介绍 `nsx-lang` 仓库的目录结构以及参与开发和提交贡献的规则。完整政策请参阅 [CONTRIBUTION.md](https://github.com/koyamanX/nsx-lang/blob/develop/CONTRIBUTION.md)。

## 仓库目录结构

```text
nsx-lang/
├── include/nsx/        # C++ 公共头文件（Frontend / Lint / Verify / Sim / Diagram / LSP / Driver）
├── lib/                # C++ 核心库实现（解析、语义分析、CIRCT/Debug SV 生成、Bitwuzla 验证等）
├── tools/              # 可执行工具（nsx / nsxc / nsxd / nsx-opt / nsx-wasm）
├── stdlib/             # 标准硬件 IP 库（fifo / arbiter / sram / sync / io）
├── packages/ui/        # 公共可视化组件（@nsx/ui：电路图、波形、三向交叉探测）
├── wasm/               # 浏览器端 WebAssembly 引擎（@nsx/wasm）
├── web/                # 免安装 Web Studio（@nsx/web-studio）
├── docs/               # VitePress 多语言官方文档（@nsx/docs：JA / EN / ZH）
├── editors/            # 编辑器插件（VS Code vscode-nsx / Vim / Neovim / Emacs）
├── .skills/            # AI 代理技能定义（nsx-design / nsx-spec-review）
├── cmake/ & packaging/ # CMake / CPack 打包配置、AI 插件包与第三方许可声明
├── specs/              # 语言/CLI/JSON 规范、Quint 模型、Lean 4 证明、合规用例与 RTM
├── test/               # CTest 单元、集成与端到端测试套件
└── scripts/            # 开发环境脚本（env.sh）、Pages 构建与子模块回归脚本
```

## 贡献流程（`CONTRIBUTION.md` 摘要）

包括代码、测试、规范与文档在内的所有修改，均需按以下步骤提交：

1. **关联 Issue**：复用已有的对应 Issue，或在发起 PR 前先创建新 Issue。
2. **确认合规并签署（`git commit -s`）**：由人类提交者亲自核对修改内容，确认符合 [LICENSE.md](https://github.com/koyamanX/nsx-lang/blob/develop/LICENSE.md)（Apache-2.0）与 [NOTICE.md](https://github.com/koyamanX/nsx-lang/blob/develop/NOTICE.md)（独立洁净室实现声明），并为每个提交附上本人的 `Signed-off-by: 姓名 <邮箱>`。
3. **发起 Pull Request**：在 PR 描述中注明 `関連 #123`（或自动关闭时写 `Closes #123`），并附上改动要点与验证结果。
4. **通过必选检查与评审**：通过 `NSX contribution policy`、`NSX specification` 与 `NSX build and tests` 全部检查，并按规定获得最新提交的评审批准后合并。

## 分支管理与保护规则

- **`master`**：发布分支（含补丁版本在内的发布标签均打在 `master` 上）。
- **`develop`**：开发集成分支。
- **工作分支**：从目标分支切出 `feature/<Issue编号>-<简述>` 或 `fix/<Issue编号>-<简述>`（每个 PR 一条分支，合并后删除）。
- 禁止任何人向 `master` 和 `develop` 直接 push、强制 push 或删除分支。

```text
feature/<id>-<slug>  ──(功能 PR)──▶  develop  ──(发布 PR)──▶  master
fix/<id>-<slug>      ──(常规修复)──▶  develop
fix/<id>-<slug>      ──(紧急修复)──────────────────────────▶  master
                                      develop ◀──(自动同步)─  master
```

## 使用 AI 工具的提交规范

欢迎在实现、测试、文档编写和评审中使用 AI，但提交前必须由人类提交者亲自审阅内容并承担最终责任。

每个提交标题（第 1 行）开头须按 **`[AI: 模型名]`** 格式注明所用模型（多模型用逗号分隔 `[AI: 模型A, 模型B]`，完全由人类编写时写 **`[AI: none]`**）：

| AI 参与情况 | 提交标题前缀 |
| --- | --- |
| 仅对人类编写的改动发表了 AI 评审意见 | 保持 `[AI: none]` |
| AI 指出问题，但由人类自行构思并编写修复代码 | `[AI: none]` |
| 采纳了 AI 给出的具体修复方案、代码、测试或文案 | `[AI: 模型名]` |

### 本地构建与测试命令

```sh
source scripts/env.sh
cmake --build build -j 2
ctest --test-dir build --output-on-failure
```

完整本地环境搭建与各层测试命令请参阅 [GitHub 上的 README.md](https://github.com/koyamanX/nsx-lang/blob/develop/README.md)。
