---
# SPDX-License-Identifier: Apache-2.0
layout: home

hero:
  name: "NSX 1.1"
  text: "AI エージェントで、安全に回路を書く"
  tagline: "AI に Verilog を書かせると起きるラッチ混入・競合バグ・ハルシネーションを、言語設計と数学的証明で解決。仕様内蔵 MCP とテストベンチ 0 行の形式検証で AI が自己修復し、そのまま読める SystemVerilog を生成します。"
  actions:
    - theme: brand
      text: "▶ ブラウザで試す（Web Studio）"
      link: "#quickstart"
    - theme: alt
      text: "AI エージェントに繋ぐ（MCP）"
      link: "#ai-mcp"
    - theme: alt
      text: "チュートリアル →"
      link: /tutorial/00-hello-world

features:
  - title: "ハルシネーションを防ぐ仕様内蔵 MCP"
    details: "全972項目の言語仕様と適合テストをバイナリに内蔵（nsx mcp）。仕様ID付き JSON 診断と自動修正候補により、Claude Code や Codex などの AI エージェントが仕様を参照しながら自己修復できます。"
  - title: "AI のバグを数学で捕まえる自動証明"
    details: "テストベンチ 0 行で5大安全性を自動抽出し、内蔵 Bitwuzla ソルバが書き込み競合やメモリ範囲外アクセスを無限サイクルまで証明。バグがあれば最短の反例を即座に AI・開発者へ返却します。"
  - title: "AI も人間も間違えにくい簡潔な構文"
    details: "クロック・リセットを自動管理する単相同期モデル上で「動作主体」で記述。組み合わせ（=）とレジスタ（:=）、優先（alt）と並列（any）が明確に分かれ、意図しないラッチ混入を構造的に防ぎます。"
  - title: "既存現場にそのまま持ち込める SV 出力"
    details: "階層・信号・FSM状態名を1対1で保つ読みやすい SystemVerilog（-O0 --debug）と高効率な合成出力（-O2）を両立。既存の Vivado・Verilator・Verilog/SV IP とそのまま連携できます。"
  - title: "AI が書いた回路を「見て」即デバッグ"
    details: "4値（0/1/X/Z）シミュレータとブロック図・状態遷移図・手続きフロー図を標準搭載。ソース行・回路図・波形の3方向クロスプローブで、AI が生成した回路の動作も直感的にレビューできます。"
  - title: "AI の試行錯誤を止めない超高速ループ"
    details: "整形・構文検査・Lint・形式証明・カバレッジ計測・合成前の面積/段数見積もり（PPA）までを単一バイナリに統合。外部 EDA の起動待ちなしで高速に設計・検証を回せます。"
---

<script setup lang="ts">
import { withBase } from 'vitepress';
declare const __NSX_SHOW_V1_1_DOCS__: boolean | undefined;
const showV1_1 =
  typeof __NSX_SHOW_V1_1_DOCS__ === 'boolean' ? __NSX_SHOW_V1_1_DOCS__ : false;
</script>

## なぜ AI は従来の Verilog / SystemVerilog で失敗するのか？

ソフトウェア開発は AI エージェントで劇的に加速した一方、従来の HDL では「AI に書かせても壊れた回路が出やすく、検証コストが膨らむ」という壁がありました。NSX は **AI と人間が安全に協働できるハードウェア開発基盤** として設計されています。

| 課題 | 従来の Verilog / SystemVerilog + AI | NSX 1.1 + AI エージェント |
| --- | --- | --- |
| **記述の罠** | クロック・リセット・ラッチ混入の罠が多く、AI が壊れた RTL を出しやすい | **動作主体 × 単相同期**で簡潔。意図しないラッチを構造的に防止 |
| **検証の壁** | AI にテストベンチを書かせても、甘いテストしか作らず競合バグを見逃す | **テストベンチ 0 行の SMT 形式検証**が、無限サイクルまで安全性を数学証明 |
| **ハルシネーション** | 曖昧な仕様や存在しない構文を AI が捏造し、手戻りが増える | **全972項目の仕様を内蔵した `nsx mcp`** で、AI が仕様確認しながら自己修復 |
| **既存資産との接続** | 新言語は現場の EDA フローや既存 IP に持ち込めない | **1:1 デバッグ SystemVerilog** を出力し、既存の Vivado / Verilator / SV IP と即連携 |

::: tip 実戦規模の検証事例：約 1,300 行で Linux が起動する RISC-V SoC（chibiV）
NSX の表現力と形式検証は、小さなカウンタだけにとどまりません。RV32IMA + Sv32 MMU を備え Linux が起動する実用 RISC-V SoC **[chibiV](https://github.com/nsx-lang/chibiV)** も約 1,300 行の NSX で記述され、`nsx verify` で安全性が証明されています。<span v-if="showV1_1">段階的に学べる <a :href="withBase('/tutorial/riscv/')">RISC-V CPU 制作チュートリアル</a> も用意しています。</span>
:::

## 1クリックで NSX 1.1 を体験する {#quickstart}

例題は、上限 `255`（`0xFF`）に達すると `0` に巻き戻らず **`255` で止まる（飽和する）8ビット飽和カウンタ**（音声・画像のクランプ処理や計測カウンタの基本回路）です。

**「▶ Web Studio で開く」** を押すと、インストール不要でブラウザ上から回路図・SMT 形式検証・波形・生成 SystemVerilog をその場で操作できます。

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

::: details 同梱テストベンチ（tests/TbSaturatingCounter.nsx — Web Studio で波形実行可能）
<!-- nsx-doc-test: group=home-quickstart path=tests/TbSaturatingCounter.nsx -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare TbSaturatingCounter simulation {}

module TbSaturatingCounter {
    SaturatingCounter dut;

    _init {
        seq {
            // 100 を3回加算 -> 100, 200, 255（0 に巻き戻らず 255 で飽和）-> clear で 0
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

<StudioLink target="home-quickstart" title="NSX 1.1 クイックスタート: 8ビット飽和カウンタ" top="SaturatingCounter" autorun="diagram" />

::: details 初めて HDL（ハードウェア記述言語）を触るソフトウェアエンジニアの方へ
回路は上から1行ずつではなく、**全要素が1つのクロックに揃って毎サイクル並列に動作**（**単相同期**）します。NSX は配線ではなく「**どの操作を起動するか**（**動作主体**）」で書けるため、次の4点だけで読めます：

- **`declare` / `module`**：外部公開ヘッダ（ピン `input` / `output` と操作端子 `func_in`）と内部実装。
- **`wire` と `=`**：値を保持せず、そのサイクル中に即座に計算される信号線（`9'(...)` は桁上がり判定用の9ビット拡張）。
- **`reg` と `:=`**：状態を保持するレジスタ。`:=` は「次のクロック立ち上がりで更新する」予約。
- **`alt { ... }`**：`if / else if` に相当する優先分岐。`clear` と `add_step` が同時に来ても上の `clear` が優先され、二重書き込み競合を防ぎます。
:::

## インストール

[GitHub Releases](https://github.com/nsx-lang/nsx-lang/releases) からお使いの OS 向け配布パッケージをダウンロードして導入できます。各パッケージには `nsx`・`nsxc`・`nsxd`（LSP サーバ）・`firtool`、および Vim / Neovim / Emacs 用エディタプラグイン（`share/nsx/editors/`）が一式同梱されています。

::: code-group

```sh [Linux]
# Ubuntu / Debian (.deb パッケージ)
curl -fLO https://github.com/nsx-lang/nsx-lang/releases/download/v1.1.0/nsx-lang_1.1.0_amd64.deb
sudo apt install ./nsx-lang_1.1.0_amd64.deb

# Fedora / RHEL / Rocky Linux (.rpm パッケージ)
curl -fLO https://github.com/nsx-lang/nsx-lang/releases/download/v1.1.0/nsx-1.1.0-linux-x86_64.rpm
sudo dnf install ./nsx-1.1.0-linux-x86_64.rpm

# 任意の Linux ディストリビューション (.tar.gz アーカイブ)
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

:::: details ソースコードからローカルビルドする場合
CIRCT SDK（`firtool-1.164.0`）を配置して CMake + Ninja でビルドできます（Bitwuzla SMT ソルバは初回自動取得。詳細は [BUILD.md](https://github.com/nsx-lang/nsx-lang/blob/develop/BUILD.md) を参照）：

::: code-group

```sh [Linux]
# Ubuntu 22.04 / 24.04・Debian (x86_64)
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

## エディタサポート

ツールチェーンに同梱される Language Server **`nsxd`** により、主要エディタでリアルタイム構文/意味診断・Lint 警告・解決済みビット幅ホバー表示・定義ジャンプ・参照検索・シンボルリネーム・保存時コード整形（`nsx fmt`）を利用できます。さらに **VS Code 拡張（`vscode-nsx`）** では、1クリック検証/シミュレーション CodeLens、対話型ブロック図/FSM/フロー図・4値波形ビューア、および3方向クロスプローブがエディタ内に統合されます。

::: code-group

```sh [VS Code]
# GitHub Releases から .vsix をダウンロードして VS Code に導入
curl -fLO https://github.com/nsx-lang/nsx-lang/releases/download/v1.1.0/vscode-nsx-1.1.0.vsix
code --install-extension ./vscode-nsx-1.1.0.vsix
```

```lua [Neovim (lazy.nvim)]
-- lua/plugins/nsx.lua (lazy.nvim + Neovim 0.11+ vim.lsp.config)
return {
  dir = "/usr/share/nsx/editors/vim",
  -- (.tar.gz を ~/.local に展開した場合: dir = vim.fn.expand("~/.local/share/nsx/editors/vim"),)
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
# パッケージ同梱の Vim プラグインを ~/.vim/pack にシンボリックリンク
mkdir -p ~/.vim/pack/nsx/start
ln -s /usr/share/nsx/editors/vim ~/.vim/pack/nsx/start/vim-nsx
# (.tar.gz を ~/.local に展開した場合: ln -s ~/.local/share/nsx/editors/vim ~/.vim/pack/nsx/start/vim-nsx)
```

```elisp [Emacs]
;; パッケージ同梱の nsx-mode.el を読み込み eglot (nsxd --stdio) と連携
(use-package nsx-mode
  :load-path "/usr/share/nsx/editors/emacs"
  ;; (.tar.gz を ~/.local に展開した場合: :load-path "~/.local/share/nsx/editors/emacs")
  :mode ("\\.nsx\\'" "\\.nsl\\'")
  :hook (nsx-mode . eglot-ensure))
```

:::

## AI エージェント連携（Skills / MCP） {#ai-mcp}

`nsx` バイナリ内蔵の MCP サーバ（`nsx mcp`）と、パッケージ同梱の RTL 設計スキル（`nsx-design`）を主要 AI コーディングエージェントへワンライナーで導入できます。

::: code-group

```sh [Claude Code]
# nsx mcp サーバの登録と nsx-design スキルの導入（ワンライナー）
claude mcp add --scope user nsx -- nsx mcp && mkdir -p ~/.claude/skills && ln -sfn /usr/share/nsx/skills/nsx-design ~/.claude/skills/nsx-design
# (.tar.gz を ~/.local に展開した場合: ~/.local/share/nsx/skills/nsx-design)
# (Windows PowerShell: claude mcp add --scope user nsx -- nsx mcp; New-Item -ItemType Directory -Force "$HOME\.claude\skills" | Out-Null; Copy-Item -Recurse -Force "$HOME\nsx\share\nsx\skills\nsx-design" "$HOME\.claude\skills\nsx-design")
```

```sh [Codex]
# nsx mcp サーバの登録と nsx-design スキルの導入（ワンライナー）
codex mcp add nsx -- nsx mcp && mkdir -p ~/.agents/skills && ln -sfn /usr/share/nsx/skills/nsx-design ~/.agents/skills/nsx-design
# (.tar.gz を ~/.local に展開した場合: ~/.local/share/nsx/skills/nsx-design)
# (Windows PowerShell: codex mcp add nsx -- nsx mcp; New-Item -ItemType Directory -Force "$HOME\.agents\skills" | Out-Null; Copy-Item -Recurse -Force "$HOME\nsx\share\nsx\skills\nsx-design" "$HOME\.agents\skills\nsx-design")
```

```sh [Antigravity (agy)]
# 同梱プラグイン1本で nsx mcp と nsx-design スキルを一括有効化（ワンライナー）
mkdir -p ~/.gemini/config/plugins && ln -sfn /usr/share/nsx/plugins/nsx ~/.gemini/config/plugins/nsx
# (.tar.gz を ~/.local に展開した場合: ~/.local/share/nsx/plugins/nsx)
# (Windows PowerShell: New-Item -ItemType Directory -Force "$HOME\.gemini\config\plugins" | Out-Null; Copy-Item -Recurse -Force "$HOME\nsx\share\nsx\plugins\nsx" "$HOME\.gemini\config\plugins\nsx")
```

:::

::: details `nsx mcp` が提供する 7 つの内蔵ツール
`nsx mcp` は外部ランタイム不要の JSON-RPC 2.0（stdio）MCP サーバとして以下の7ツールを AI エージェントへ提供します：

- **`nsx_spec_lookup`**：全972項目の NSX 言語仕様・EBNF・CLI 仕様をハルシネーションなしで即時検索
- **`nsx_check`**：構文・意味・ビット幅・確定競合を検査し、`spec_id` と自動修正候補（Fix-it）を返却
- **`nsx_lint`**：静的品質警告（`W5001`〜`W5005`）と修正候補を返却
- **`nsx_verify`**：内蔵 Bitwuzla による BMC / k-帰納法安全性証明と反例 JSON の生成
- **`nsx_test`**：内蔵4値シミュレータでテストベンチを実行し、カバレッジ結果を返却
- **`nsx_diagram`**：ブロック図（`block`）・状態遷移図（`fsm`）・手続きフロー図（`flow`）を生成
- **`nsx_ppa`**：Yosys 連携による合成前のゲート面積・FF/メモリビット数・論理段数見積もり
:::

## CLI クイックスタート

インストールが完了したら、プロジェクト作成から静的品質検査、非有界 SMT 安全性証明、テスト実行、SystemVerilog 生成までを一貫したコマンド体系で実行できます。

```sh
# 1. 新規プロジェクトの作成（nsx.toml と src/main.nsx を生成）
nsx new my_counter
cd my_counter

# 2. コード整形・構文/意味検査・静的品質検査（W5001〜W5005）
nsx fmt --check
nsx check
nsx lint --deny-warnings

# 3. Bitwuzla SMT による暗黙安全性5項目の k-帰納法証明（テストベンチ不要）
nsx verify --prove

# 4. simulation モジュールの並列テスト & カバレッジ計測
nsx test --coverage

# 5. SystemVerilog の生成（target/my_counter.sv）
nsx build
```

::: details `nsx` コマンドの使い方（サブコマンド一覧）
`nsx <サブコマンド> [オプション]` で実行します（`nsx.toml` プロジェクト内、または単体 `.nsx` / `.nsl` ファイルを直接指定）：

| サブコマンド | 用途・主なオプション |
| --- | --- |
| `nsx new <NAME>` | 新規プロジェクト（`nsx.toml`・`src/main.nsx`）を作成 |
| `nsx fmt` | コードを標準スタイルに整形（`--check` で差分検査） |
| `nsx check` | コード生成なしで構文・意味・幅・確定競合を高速検査 |
| `nsx lint` | 静的品質検査 `W5001`〜`W5005`（`--deny-warnings` で厳格化） |
| `nsx verify` | SMT 形式検証（`--prove` で k-帰納法証明、`--wave` で反例波形出力） |
| `nsx sim` | 4値（`0/1/X/Z`）シミュレーション実行（`--wave` 波形、`--fast` Verilator 高速実行） |
| `nsx test` | `simulation` テストベンチを並列実行（`--coverage` カバレッジ計測） |
| `nsx build` | SystemVerilog を `target/<name>.sv` に生成（`-O2` 合成 / `-O0 --debug` 1:1 デバッグ） |
| `nsx diagram` | 回路構造図を出力（`--kind block\|fsm\|flow`、`--format svg\|mermaid\|json`） |
| `nsx lec` | 2回路（`<old> <new>`）の論理等価性証明、または生成 SV の翻訳検証（`--codegen`） |
| `nsx ppa` | Yosys 連携で合成前のゲート面積・FF/メモリビット数・論理段数を見積もり |
| `nsx mcp` | AI エージェント連携用の MCP（JSON-RPC 2.0 / stdio）サーバを起動 |
| `nsx update` | 導入種別（`deb`/`rpm`/`archive`/`source`）を自動判定し、最新リリースを SHA-256 検証付きで更新（`--check`, `--version TAG`, `--json`） |
:::

::: details `nsx new` で生成されるプロジェクト構成
`nsx new my_counter` で最小構成のディレクトリと雛形ファイルが生成されます：

```text
my_counter/
├── nsx.toml       # パッケージ設定・対象ソース・依存ライブラリ定義
├── src/main.nsx   # 合成対象の初期 RTL モジュール
├── (tests/)       # nsx test 用の simulation テストベンチ置場（任意）
└── (target/)      # nsx build 実行時の SystemVerilog 出力先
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

::: details 構文・意味検査（`nsx check`）と診断コードの見方
コード生成を行わずにフロントエンド検査を高速実行します（`cargo check` に相当）。診断コードの先頭文字は種類（**`E`** = エラー / **`W`** = Lint 警告 / **`V`** = 形式検証違反）、千の位は検査段階を表します：

- **`E1xxx`（字句・プリプロセス）**：不正リテラル、`#include` 未検出、マクロ展開エラー
- **`E2xxx`（構文解析）**：EBNF 文法違反（括弧・セミコロン・宣言順序の誤り）
- **`E3xxx`（`generate` 展開）**：ループ上限超過（`E3001`）や条件への実行時信号混入（`E3002`）
- **`E4xxx`（意味・幅・確定二重書き込み）**：重複宣言（`E4020`）・未宣言参照（`E4021`）・ビット幅不整合、および条件分岐なしの確定二重書き込み（**`E4031`**：`wire`/`output`、**`E4032`**：`reg`、**`E4033`**：同一メモリアドレス）
:::

::: details 静的品質検査（`nsx lint`）とは？
論理合成や実機で問題になりやすい5項目を静的検査します（`--deny-warnings` で CI 品質ゲート化可能）：

- **`W5001`（未使用シンボル）**：一度も参照されない `wire`・`reg`・`mem`・`proc_name`・`state_name` 等
- **`W5002`（未駆動・未書き込み）**：駆動されない `wire` / `output`、または更新（`:=`）されない `reg`
- **`W5003`（暗黙の幅切り捨て・符号混在）**：広い幅から狭い信号への暗黙切り捨てや符号付き/なしの混在
- **`W5004`（FSM の到達不能・脱出不能状態）**：初期状態から到達できない状態、または遷移先のないデッドロック状態
- **`W5005`（組み合わせ論理ループ）**：レジスタを介さず信号が自身へ循環する組み合わせループ
:::

::: details SMT 安全性証明（`nsx verify --prove`）とは？
内蔵 Bitwuzla ソルバで「起こり得る全入力の組み合わせ」を数理検査します。既定は指定サイクルまでの有界検査（BMC）、`--prove` は **k-帰納法** によりテストベンチ 0 行で**無限サイクル先まで**次の5項目を証明します（違反時は最短の反例波形を出力）：

- **`V6001`（レジスタ同時書き込み）**：同サイクルに同じ `reg` へ複数の書き込み条件が同時成立しないこと
- **`V6002`（FSM 二重遷移）**：同サイクルに異なる状態への複数の `goto` が同時成立しないこと
- **`V6003`（メモリ書き込み衝突）**：同サイクルに同一メモリアドレスへ複数書き込みしないこと
- **`V6004`（メモリ範囲外アクセス）**：深さ以上のアドレス（`addr >= depth`）にアクセスしないこと
- **`V6005`（組み合わせ多重駆動）**：同じ `wire` / `output` に異なる値を駆動する複数条件が同時成立しないこと
:::

::: details 並列テスト & カバレッジ計測（`nsx test --coverage`）とは？
`declare ... simulation` の全テストベンチを内蔵 4値（`0/1/X/Z`）シミュレータで並列実行（`_finish` で PASS、`_stop` や上限超過で FAIL）し、`--coverage` 指定時は次の4指標を集約します（`--coverage-json` で JSON 出力可）：

- **行カバレッジ（Line）**：各動作行が1回以上実行されたか（未到達行も特定）
- **条件ガードカバレッジ（Guard）**：`if`・`alt`・`any`・`func`・`proc` の各条件が真になった回数
- **FSM 状態カバレッジ（State）**：全 `state_name` の訪問済み・未訪問状態
- **FSM 遷移カバレッジ（Transition）**：各状態遷移辺（`from -> to`）の通過回数
:::

## ドキュメント構成

<DocStructureTable />

## コミュニティ & お問い合わせ

- **ディスカッション・質問・提案**：NSX の使い方に関する質問、設計の相談、機能要望やフィードバックは **[GitHub Discussions](https://github.com/nsx-lang/nsx-lang/discussions)** へお寄せください。
- **メール・個別のお問い合わせ**：[お問い合わせページ](./contact/index.md)（`contact@nsx-lang.org`）
