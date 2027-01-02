<!-- SPDX-License-Identifier: Apache-2.0 -->
# nsx-lang — NSX 1.0

![CodeRabbit Pull Request Reviews](https://img.shields.io/coderabbit/prs/github/koyamanX/nsx-lang?utm_source=oss&utm_medium=github&utm_campaign=koyamanX%2Fnsx-lang&labelColor=171717&color=FF570A&link=https%3A%2F%2Fcoderabbit.ai&label=CodeRabbit+Reviews)

**動作主体で書く、形式検証・AIネイティブ HDL（Next Synthesis eXtended）**

従来の「レジスタ主体」から **「動作主体」の単相同期設計** へ。100%のサイクル精度を保ったまま簡潔に記述し、テストベンチなしで安全性を数学的に証明して、そのまま読める SystemVerilog を生成します。

- **公式ドキュメント & チュートリアル**: https://koyamanx.github.io/nsx-lang/ （ソース: [docs/](docs/)）
- **ゼロインストール NSX Web Studio**: https://koyamanx.github.io/nsx-lang/studio/ （ソース: [web/](web/)）
- **仕様・設計文書**: [NSX言語仕様](specs/nsx-language-specification.md)・[CLI仕様](specs/cli.md)・[JSON出力スキーマ仕様](specs/json-schemas.md)・[標準ライブラリ nsx-std 1.0](stdlib/README.md)・[互換性ガイド](specs/COMPATIBILITY_GUIDE.md)・[検証アーキテクチャ](specs/verification-architecture.md)

## 主な特徴

- **「動作主体 × 単相同期」の明快な RTL**：クロック・リセットを自動管理する単相同期モデルの上で、「いつ・何を動かすか」を制御起動（`func_in`）・手続き（`proc`）・逐次動作（`seq`）で直感的に記述。組み合わせ（`=`）とレジスタ（`:=`）、優先（`alt`）と並列（`any`）も明確に分かれ、意図しないラッチを防ぎます。
- **テストベンチ 0 行の形式証明**：単相同期の厳密な意味モデルから5大安全性を自動抽出し、内蔵 Bitwuzla ソルバが書き込み競合やメモリ範囲外アクセスを無限サイクルまで証明。バグがあれば最短の反例波形を即座に出力します。
- **1:1 デバッグ SV & 既存資産連携**：階層・信号・FSM状態名を1対1で保つ読みやすい SystemVerilog（`-O0 --debug`）と高効率な合成出力（`-O2`）を両立。`interface` による既存 Verilog/SV IP 接続や、NSL 資産の等価証明付き移行も容易です。
- **4値シミュレータ & 3ビュー構造図**：4値（`0/1/X/Z`）サイクルシミュレータと、ブロック図・状態遷移図・手続きフロー図を標準搭載。ソース行・回路図・波形の3方向クロスプローブで動作の流れを直感的に追えます。
- **仕様内蔵の AI ネイティブ MCP**：全898項目の言語仕様と適合テストをバイナリに内蔵（`nsx mcp`）。動作主体の簡潔な構文と仕様ID付き JSON 診断により、AI がハルシネーションなく回路を設計・自己修復できます。
- **単一バイナリで完結する高速ループ**：整形・構文検査・Lint・形式証明・カバレッジ計測・合成前の面積/段数見積もり（PPA）までを1つのコマンドに統合。外部 EDA の起動待ちなしに高速に試行錯誤できます。

## クイックデモ：8ビット飽和カウンタ

上限 `255`（`0xFF`）に達すると `0` に巻き戻らず **`255` で止まる（飽和する）8ビット飽和カウンタ**の例です。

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

<details>
<summary><strong>シミュレーション用テストベンチ（tests/TbSaturatingCounter.nsx）</strong></summary>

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

</details>

<details>
<summary><strong>初めて HDL（ハードウェア記述言語）を触るソフトウェアエンジニアの方へ</strong></summary>

回路は上から1行ずつではなく、**全要素が1つのクロックに揃って毎サイクル並列に動作**（**単相同期**）します。NSX は配線ではなく「**どの操作を起動するか**（**動作主体**）」で書けるため、次の4点だけで読めます：

- **`declare` / `module`**：外部公開ヘッダ（ピン `input` / `output` と操作端子 `func_in`）と内部実装。
- **`wire` と `=`**：値を保持せず、そのサイクル中に即座に計算される信号線（`9'(...)` は桁上がり判定用の9ビット拡張）。
- **`reg` と `:=`**：状態を保持するレジスタ。`:=` は「次のクロック立ち上がりで更新する」予約。
- **`alt { ... }`**：`if / else if` に相当する優先分岐。`clear` と `add_step` が同時に来ても上の `clear` が優先され、二重書き込み競合を防ぎます。

</details>

## インストール（配布パッケージ）

[GitHub Releases](https://github.com/koyamanX/nsx-lang/releases) から OS 別の配布パッケージを導入できます。各パッケージには `nsx`・`nsxc`・`nsxd`（LSP サーバ）・`firtool`、標準ライブラリ `nsx-std`（`share/nsx/stdlib/`）、および Vim / Neovim / Emacs 用エディタ定義（`share/nsx/editors/`）が同梱されています。

- **Linux（`x86_64`）**
  ```sh
  # Ubuntu / Debian (.deb)
  curl -fLO https://github.com/koyamanX/nsx-lang/releases/download/v1.0.0/nsx-1.0.0-linux-x86_64.deb
  sudo apt install ./nsx-1.0.0-linux-x86_64.deb

  # Fedora / RHEL / Rocky Linux (.rpm)
  curl -fLO https://github.com/koyamanX/nsx-lang/releases/download/v1.0.0/nsx-1.0.0-linux-x86_64.rpm
  sudo dnf install ./nsx-1.0.0-linux-x86_64.rpm

  # 任意の Linux (.tar.gz)
  curl -fLO https://github.com/koyamanX/nsx-lang/releases/download/v1.0.0/nsx-1.0.0-linux-x86_64.tar.gz
  mkdir -p ~/.local && tar -xzf nsx-1.0.0-linux-x86_64.tar.gz -C ~/.local --strip-components=1
  export PATH="$HOME/.local/bin:$PATH"
  ```
- **macOS（Apple Silicon / `arm64`）**
  ```sh
  curl -fLO https://github.com/koyamanX/nsx-lang/releases/download/v1.0.0/nsx-1.0.0-macos-arm64.tar.gz
  mkdir -p ~/.local && tar -xzf nsx-1.0.0-macos-arm64.tar.gz -C ~/.local --strip-components=1
  export PATH="$HOME/.local/bin:$PATH"
  ```
- **Windows（`x86_64` / PowerShell）**
  ```powershell
  Invoke-WebRequest -Uri "https://github.com/koyamanX/nsx-lang/releases/download/v1.0.0/nsx-1.0.0-windows-x86_64.zip" -OutFile "nsx-1.0.0-windows-x86_64.zip"
  Expand-Archive -Path "nsx-1.0.0-windows-x86_64.zip" -DestinationPath "$HOME\nsx-temp" -Force
  New-Item -ItemType Directory -Force -Path "$HOME\nsx" | Out-Null
  Copy-Item -Path "$HOME\nsx-temp\nsx-1.0.0-windows-x86_64\*" -Destination "$HOME\nsx" -Recurse -Force
  Remove-Item "$HOME\nsx-temp" -Recurse -Force
  $env:Path = "$HOME\nsx\bin;$env:Path"
  ```

## エディタサポート

同梱の Language Server **`nsxd`** により、リアルタイム診断・Lint 警告・解決済みビット幅ホバー・定義ジャンプ・参照検索・シンボルリネーム・コード整形（`nsx fmt`）を利用できます。

- **VS Code（`vscode-nsx`）**: `curl -fLO https://github.com/koyamanX/nsx-lang/releases/download/v1.0.0/vscode-nsx-1.0.0.vsix && code --install-extension ./vscode-nsx-1.0.0.vsix`
- **Neovim（`lazy.nvim` + Neovim 0.11+）**: `dir = "/usr/share/nsx/editors/vim"`（`.tar.gz` 展開時は `~/.local/share/nsx/editors/vim`）を指定し、`vim.lsp.config("nsxd", { cmd = { "nsxd", "--stdio" }, filetypes = { "nsx" }, root_markers = { "nsx.toml", ".git" } })` を有効化（詳細: [editors/vim/README.md](editors/vim/README.md)）
- **Vim**: `mkdir -p ~/.vim/pack/nsx/start && ln -s /usr/share/nsx/editors/vim ~/.vim/pack/nsx/start/vim-nsx`
- **Emacs**: `/usr/share/nsx/editors/emacs` の `nsx-mode.el` を読み込み `eglot-ensure` と連携（詳細: [editors/emacs/README.md](editors/emacs/README.md)）

## AI エージェント連携（Skills / MCP）

`nsx` バイナリ内蔵の MCP サーバ（`nsx mcp`：`nsx_spec_lookup` / `nsx_check` / `nsx_lint` / `nsx_verify` / `nsx_test` / `nsx_diagram` / `nsx_ppa` の7ツール）とパッケージ同梱の RTL 設計スキル（`nsx-design`）をワンライナーで導入できます（`.tar.gz` を `~/.local` へ展開した場合は `/usr/share/nsx` を `~/.local/share/nsx` に、Homebrew は `/opt/homebrew/share/nsx` に読み替えてください）。

- **Claude Code**: `claude mcp add --scope user nsx -- nsx mcp && mkdir -p ~/.claude/skills && ln -sfn /usr/share/nsx/skills/nsx-design ~/.claude/skills/nsx-design`
- **Codex**: `codex mcp add nsx -- nsx mcp && mkdir -p ~/.agents/skills && ln -sfn /usr/share/nsx/skills/nsx-design ~/.agents/skills/nsx-design`
- **Antigravity (`agy`)**: `mkdir -p ~/.gemini/config/plugins && ln -sfn /usr/share/nsx/plugins/nsx ~/.gemini/config/plugins/nsx`（同梱プラグイン1本で `nsx mcp` と `nsx-design` を一括有効化）

## CLI クイックスタート

```sh
# 1. 新規プロジェクトの作成（nsx.toml と src/main.nsx を生成）
nsx new my_counter && cd my_counter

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

<details>
<summary><strong>nsx サブコマンド一覧と診断コードの見方（展開）</strong></summary>

- **全12サブコマンド**：`new`（雛形作成）/ `fmt`（整形）/ `check`（高速構文・意味・幅・確定競合検査）/ `lint`（静的品質検査 `W5001`〜`W5005`）/ `verify`（Bitwuzla SMT 形式検証・`--prove` k-帰納法）/ `sim`（4値サイクルSim）/ `test`（並列テスト・`--coverage` で行/条件ガード/FSM状態/FSM遷移の4指標計測）/ `build`（`-O2` 合成SV・`-O0 --debug` 1:1デバッグSV出力）/ `diagram`（`block`/`fsm`/`flow` 構造図）/ `lec`（論理等価性証明・翻訳検証）/ `ppa`（Yosys 面積・段数見積もり）/ `mcp`（仕様内蔵 AI 用 MCP サーバ）
- **診断コード体系**（先頭文字が種類、千の位が段階）：
  - **`E1xxx`**（字句・プリプロセス）、**`E2xxx`**（EBNF 構文）、**`E3xxx`**（`generate` 展開）、**`E4xxx`**（意味・ビット幅・確定二重書き込み：`E4031`=`wire`/`output`、`E4032`=`reg`、`E4033`=同一メモリアドレス）
  - **`W5001`〜`W5005`**（`nsx lint`：未使用シンボル・未駆動/未書き込み・暗黙切り捨て/符号混在・FSM到達不能/脱出不能・組み合わせループ）
  - **`V6001`〜`V6005`**（`nsx verify`：レジスタ同時書き込み・FSM二重遷移・メモリ書き込み衝突・メモリ範囲外・組み合わせ多重駆動）

</details>

## ローカルビルド手順（依存関係ゼロの初期開発環境から）

開発ツールやライブラリが未導入のクリーンな環境から、必要なすべての依存パッケージを導入してローカルビルド・テストを実行する手順です。

> **SMT ソルバ依存について**: 形式検証エンジン（`nsx verify`）が使用する **Bitwuzla 0.8.2**・**CaDiCaL 2.1.2**・**SymFPU** は、CMake の `FetchContent`（[cmake/Bitwuzla.cmake](cmake/Bitwuzla.cmake)）と内蔵の多倍長整数互換層（`nsx_bigint_gmp`）により初回 `cmake` 実行時に自動取得・静的リンクされます。外部の GMP や SMT ソルバを別途インストールする必要はありません（初回構成時のみネットワーク接続が必要です）。

### 1. フルツールチェーンのビルド（`nsx`・`nsxc`・`nsxd`・`nsx-opt`）

SystemVerilog 生成（CIRCT / `firtool`）および Verilator シミュレーション検証を含む全ツールをビルドする手順です。

#### Ubuntu 22.04 / 24.04・Debian（`x86_64`）

```sh
# 1. OS 基本開発ツール・コンパイラ・CMake/Ninja・Python・Verilator の導入
#    （VCD 反例波形を GUI で閲覧する場合は任意で gtkwave も追加してください）
sudo apt-get update
sudo apt-get install -y --no-install-recommends \
  git ca-certificates curl tar xz-utils \
  build-essential clang lld cmake ninja-build \
  python3 python3-venv python3-pip \
  verilator z3 libz3-dev zlib1g-dev libxml2-dev

# 2. リポジトリの取得
git clone https://github.com/koyamanX/nsx-lang.git
cd nsx-lang

# 3. CIRCT SDK（firtool-1.164.0）の導入（SHA-256 検証成功時のみ展開）
curl -fsSL -o /tmp/circt.tar.gz \
  https://github.com/llvm/circt/releases/download/firtool-1.164.0/circt-full-shared-linux-x64.tar.gz && \
echo "8bc16060f8a2d6af249b37b3f68705a4acc5a448f5776a28b6d97f13577e074e  /tmp/circt.tar.gz" | sha256sum -c - && \
mkdir -p .tools/circt && \
tar -xzf /tmp/circt.tar.gz -C .tools/circt && \
rm -f /tmp/circt.tar.gz

# 4. 環境有効化・ビルド・統合テスト実行
source scripts/env.sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

#### macOS（Apple Silicon / `arm64`）

```sh
# 1. Xcode Command Line Tools と Homebrew（未導入の場合）の導入
xcode-select --install
# Homebrew 未導入の場合（https://brew.sh の公式手順を確認のうえ導入）:
# https://github.com/Homebrew/brew/releases から最新の .pkg インストーラを取得して導入

# 2. ビルド・シミュレーション依存ツールの導入
brew install git curl cmake ninja python verilator z3

# 3. リポジトリの取得と CIRCT SDK（firtool-1.164.0）の導入（SHA-256 検証成功時のみ展開）
git clone https://github.com/koyamanX/nsx-lang.git
cd nsx-lang
curl -fsSL -o /tmp/circt-static.tar.gz \
  https://github.com/llvm/circt/releases/download/firtool-1.164.0/circt-full-static-macos-arm64.tar.gz && \
echo "c241f859e374db2d398a138f57f9a14b9ed764d0a83cf8b57505c9e9911fd94b  /tmp/circt-static.tar.gz" | shasum -a 256 -c - && \
mkdir -p .tools/circt && \
tar -xzf /tmp/circt-static.tar.gz -C .tools/circt && \
rm -f /tmp/circt-static.tar.gz

# 4. 環境有効化（macOS 標準の zsh および bash 両対応）・ビルド・統合テスト実行
source scripts/env.sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

#### Windows（`x86_64` / PowerShell）

```powershell
# 1. Visual Studio 2022 C++ Build Tools・Git・CMake・Ninja・Python・7-Zip の導入
winget install --id Git.Git -e
winget install --id Kitware.CMake -e
winget install --id Ninja-build.Ninja -e
winget install --id Python.Python.3.12 -e
winget install --id 7zip.7zip -e
winget install --id Microsoft.VisualStudio.2022.BuildTools -e `
  --override "--passive --wait --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended"

# 導入直後の同一セッションで git / cmake / ninja 等を解決できるよう PATH を再読み込み
# （または新しい PowerShell セッションを開いてから以降の手順を実行してください）
$env:PATH = [System.Environment]::GetEnvironmentVariable("Path", "Machine") + ";" + `
  [System.Environment]::GetEnvironmentVariable("Path", "User")

# 2. リポジトリの取得と静的 CIRCT SDK（firtool-1.164.0）の導入（SHA-256 検証付き）
git clone https://github.com/koyamanX/nsx-lang.git
Set-Location nsx-lang
$zipPath = Join-Path $env:TEMP "circt-static-windows-x64.zip"
Invoke-WebRequest -Uri "https://github.com/llvm/circt/releases/download/firtool-1.164.0/circt-full-static-windows-x64.zip" -OutFile $zipPath
$actual = (Get-FileHash -Path $zipPath -Algorithm SHA256).Hash.ToLowerInvariant()
if ($actual -ne "cd7815326dba8c20e435315cea629941801c75fb74a8be67f90216287dc69243") { throw "SHA256 mismatch: $actual" }
New-Item -ItemType Directory -Path ".tools/circt" -Force | Out-Null
& "C:\Program Files\7-Zip\7z.exe" x $zipPath "-o.tools/circt" -y
if ($LASTEXITCODE -ne 0) { throw "7-Zip extraction failed ($LASTEXITCODE)" }
Remove-Item $zipPath -Force

# 3. 同一 PowerShell セッションに Visual Studio 2022 x64 C++ ビルド環境を読み込んでビルド＆テスト
#    （または "x64 Native Tools Command Prompt for VS 2022" を開いた場合は、その中で `powershell` を起動し、
#     リポジトリ直下へ `Set-Location <path-to>\nsx-lang` してから以下のコマンドを実行してください）
$vsPath = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" `
  -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vsPath) { throw "Visual Studio 2022 C++ Build Tools (VCTools) not found" }
& "$vsPath\Common7\Tools\Launch-VsDevShell.ps1" -Arch amd64 -HostArch amd64 -SkipAutomaticLocation

$env:PATH = "$PWD\.tools\circt\firtool-1.164.0\bin;$env:PATH"
cmake -S . -B build -G Ninja `
  -DCMAKE_BUILD_TYPE=Release `
  -DCMAKE_C_COMPILER=cl `
  -DCMAKE_CXX_COMPILER=cl `
  -DCMAKE_PREFIX_PATH="$PWD/.tools/circt/firtool-1.164.0"
cmake --build build --target nsx nsxc nsxd nsx-opt nsx-unit-tests
ctest --test-dir build --output-on-failure
```

### 2. 軽量スタンドアロンビルド ＆ WebAssembly（CIRCT / LLVM 不要）

SystemVerilog コード生成（CIRCT / LLVM / MLIR）を使わず、構文・意味検査（`--check`）、コード整形（`--format`）、静的品質検査（`--lint`）、および Bitwuzla 内蔵の形式検証・反例波形生成（`--verify` / `--prove` / `--wave` / `--emit-smt2`）のみを最小依存で高速ビルドできます。

```sh
# Ubuntu/Debian 最小依存（C++17 コンパイラ・CMake 3.20+・Ninja・Python 3 のみ）
sudo apt-get update
sudo apt-get install -y --no-install-recommends git ca-certificates cmake ninja-build clang python3

cmake -S . -B build-standalone -G Ninja -DCMAKE_BUILD_TYPE=Release -DNSX_STANDALONE_FRONTEND_ONLY=ON
cmake --build build-standalone
ctest --test-dir build-standalone --output-on-failure -E nsx_standalone_compliance_check

# Emscripten WebAssembly（nsx_frontend.js / nsx_frontend.wasm）をビルドする場合
# （追加パッケージ curl・xz-utils、公式 Node.js v22.14.0 バイナリの SHA-256 検証導入、および emsdk 4.0.6）
sudo apt-get update
sudo apt-get install -y --no-install-recommends curl xz-utils
curl -fsSL -o /tmp/node.tar.xz \
  https://nodejs.org/dist/v22.14.0/node-v22.14.0-linux-x64.tar.xz && \
echo "69b09dba5c8dcb05c4e4273a4340db1005abeafe3927efda2bc5b249e80437ec  /tmp/node.tar.xz" | sha256sum -c - && \
mkdir -p .tools/node && \
tar -xJf /tmp/node.tar.xz -C .tools/node --strip-components=1 && \
rm -f /tmp/node.tar.xz
source scripts/env.sh

git clone https://github.com/emscripten-core/emsdk.git .tools/emsdk
.tools/emsdk/emsdk install 4.0.6
.tools/emsdk/emsdk activate 4.0.6
source .tools/emsdk/emsdk_env.sh

emcmake cmake -S . -B build-wasm -G Ninja -DCMAKE_BUILD_TYPE=Release -DNSX_STANDALONE_FRONTEND_ONLY=ON
cmake --build build-wasm
node test/standalone/wasm_smoke_test.mjs build-wasm/nsx_frontend.js
```

### 3. 静的解析・形式検証（Lean 4 / Quint）・仕様検査ツールの導入（開発・CI 同等環境）

CI と同一の静的解析 6 種・EBNF 文法検査・Lean 4 普遍証明・Quint ゴールデンモデル検査をローカルで実行するための追加依存導入手順（Ubuntu 24.04 `x86_64` 推奨、Ubuntu 22.04 / Debian 12 対応注記付き）です。[scripts/env.sh](scripts/env.sh) が `.tools/` および `~/.elan` 配下のパスを自動認識します。

```sh
# 1. C++ 静的解析ツール・Python 仮想環境・アーカイブ展開ツールの導入
sudo apt-get update
sudo apt-get install -y --no-install-recommends \
  ca-certificates curl tar xz-utils gnupg python3 python3-venv \
  clang-tidy clang-tools cppcheck iwyu

# 【Ubuntu 22.04 (jammy) / Debian 12 (bookworm) の場合の補足】
# 標準の clang-tools が LLVM 14 のため clang-include-cleaner が含まれません。
# 一時 GNUPGHOME に公式 LLVM APT 署名鍵を取り込み、フィンガープリントを検証した単一鍵のみを書き出して
# clang-tools-18（clang-include-cleaner-18）を導入してください:
#   sudo apt-get install -y --no-install-recommends ca-certificates curl gnupg lsb-release
#   (
#     set -uo pipefail
#     GNUPGHOME="$(mktemp -d)" && \
#     trap 'rm -rf "$GNUPGHOME" /tmp/llvm-snapshot.gpg.key' EXIT && \
#     curl -fsSL -o /tmp/llvm-snapshot.gpg.key https://apt.llvm.org/llvm-snapshot.gpg.key && \
#     gpg --homedir "$GNUPGHOME" --batch --import /tmp/llvm-snapshot.gpg.key && \
#     gpg --homedir "$GNUPGHOME" --batch --with-colons \
#       --fingerprint 6084F3CF814B57C1CF12EFD515CF4D18AF4F7421 | \
#       grep -q '^fpr:::::::::6084F3CF814B57C1CF12EFD515CF4D18AF4F7421:' && \
#     gpg --homedir "$GNUPGHOME" --batch \
#       --export 6084F3CF814B57C1CF12EFD515CF4D18AF4F7421 > "$GNUPGHOME/llvm-archive-keyring.gpg" && \
#     gpg --homedir "$GNUPGHOME" --batch --no-default-keyring \
#       --keyring "$GNUPGHOME/llvm-archive-keyring.gpg" --with-colons --list-keys | \
#       awk -F: '$1=="pub"{c++} END{exit(c!=1)}' && \
#     sudo install -m 0644 "$GNUPGHOME/llvm-archive-keyring.gpg" /usr/share/keyrings/llvm-archive-keyring.gpg && \
#     echo "deb [arch=$(dpkg --print-architecture) signed-by=/usr/share/keyrings/llvm-archive-keyring.gpg] https://apt.llvm.org/$(lsb_release -cs)/ llvm-toolchain-$(lsb_release -cs)-18 main" | \
#       sudo tee /etc/apt/sources.list.d/llvm-18.list >/dev/null && \
#     sudo apt-get update && \
#     sudo apt-get install -y --no-install-recommends clang-tools-18
#   )

# 2. Eclipse Temurin JRE 21（Quint 実行用）および Node.js v22.14.0 のユーザー領域導入（SHA-256 検証＆一時ディレクトリ展開後に原子的配置）
if [ ! -x .tools/jre/bin/java ]; then
  curl -fsSL -o /tmp/temurin-jre21.tar.gz \
    https://github.com/adoptium/temurin21-binaries/releases/download/jdk-21.0.13.1%2B2/OpenJDK21U-jre_x64_linux_hotspot_21.0.13.1_2.tar.gz && \
  echo "18f44fab9065217f3ba61d0eef8a7b5f3c3713aa7293001b0d4ac10ede3850f0  /tmp/temurin-jre21.tar.gz" | sha256sum -c - && \
  rm -rf .tools/jre.tmp && \
  mkdir -p .tools/jre.tmp && \
  tar -xzf /tmp/temurin-jre21.tar.gz -C .tools/jre.tmp --strip-components=1 && \
  rm -rf .tools/jre && \
  mv .tools/jre.tmp .tools/jre && \
  rm -f /tmp/temurin-jre21.tar.gz
fi
if [ ! -x .tools/node/bin/node ]; then
  curl -fsSL -o /tmp/node.tar.xz \
    https://nodejs.org/dist/v22.14.0/node-v22.14.0-linux-x64.tar.xz && \
  echo "69b09dba5c8dcb05c4e4273a4340db1005abeafe3927efda2bc5b249e80437ec  /tmp/node.tar.xz" | sha256sum -c - && \
  rm -rf .tools/node.tmp && \
  mkdir -p .tools/node.tmp && \
  tar -xJf /tmp/node.tar.xz -C .tools/node.tmp --strip-components=1 && \
  rm -rf .tools/node && \
  mv .tools/node.tmp .tools/node && \
  rm -f /tmp/node.tar.xz
fi
source scripts/env.sh

# 3. Python 仮想環境（EBNF 文法検査用 lark / 複雑度検査用 lizard）および重複検査用 jscpd
python3 -m venv .tools/venv
.tools/venv/bin/pip install --no-cache-dir lark==1.3.1
python3 -m venv .tools/lizard-venv
.tools/lizard-venv/bin/pip install --no-cache-dir lizard==1.26.2
npm install --prefix .tools/jscpd --no-audit --no-fund jscpd@5.4.4

# 4. Lean 4 ツールチェーン管理 elan v4.5.0（SHA-256 検証付き -> leanprover/lean4:v4.19.0）
curl -fsSL -o /tmp/elan.tar.gz \
  https://github.com/leanprover/elan/releases/download/v4.5.0/elan-x86_64-unknown-linux-gnu.tar.gz && \
echo "797beeb1244d07a6887942f85b32b5c03339c5a69adbb24ffa6ca747eb6bd5e4  /tmp/elan.tar.gz" | sha256sum -c - && \
mkdir -p /tmp/elan-unpack && \
tar -xzf /tmp/elan.tar.gz -C /tmp/elan-unpack && \
/tmp/elan-unpack/elan-init -y --default-toolchain none && \
rm -rf /tmp/elan.tar.gz /tmp/elan-unpack

# 5. Quint 0.35.0 および Rust evaluator v0.8.0（SHA-256 検証成功時のみ展開）
npm install --prefix .tools/quint --no-audit --no-fund @informalsystems/quint@0.35.0
curl -fsSL -o /tmp/quint_evaluator.tar.gz \
  https://github.com/quint-co/quint/releases/download/evaluator/v0.8.0/quint_evaluator-x86_64-unknown-linux-gnu.tar.gz && \
echo "774020b648a887f511d040fd564a8223c62a996b80f8dc50ea24d8630235be51  /tmp/quint_evaluator.tar.gz" | sha256sum -c - && \
mkdir -p "$HOME/.quint/rust-evaluator-v0.8.0" && \
tar -xzf /tmp/quint_evaluator.tar.gz -C "$HOME/.quint/rust-evaluator-v0.8.0" && \
chmod +x "$HOME/.quint/rust-evaluator-v0.8.0/quint_evaluator" && \
rm -f /tmp/quint_evaluator.tar.gz
```

## コンパイラ・ツールチェーンのテスト方法

ローカルビルド後、`source scripts/env.sh` を有効化した状態で以下の各レイヤのテストを実行できます。

### 1. CTest 統合テスト・E2E バイナリ検証

フロントエンド・形式検証（Bitwuzla BMC / k-帰納法 / LEC）・4値シミュレータ・カバレッジ・LSP（`nsxd`）・MCP（`nsx mcp`）・標準ライブラリ `nsx-std`・デバッグ/合成 SystemVerilog 生成の全統合テストを一括実行します。

```sh
source scripts/env.sh

# 全 CTest スイートの実行（失敗時に詳細ログを表示）
ctest --test-dir build --output-on-failure

# 特定のテスト群のみ絞り込んで実行（例：verify / lsp / mcp / docs / packaging）
ctest --test-dir build -R "verify|lsp|mcp" --output-on-failure

# 単体回路からの CoreIR・仕様適用トレース・SystemVerilog 生成と構文検証
build/nsxc --emit-core-ir build/Acc.core.json --emit-trace build/Acc.trace.json \
  --output build/Acc.sv specs/compliance/cases/syntax/statements/main-book-Acc.nsx
circt-verilog --parse-only build/Acc.sv

# ドキュメント内全コードブロック & パッケージング/Pages 構成の E2E 検査
python3 test/e2e/check_docs.py --nsx build/nsx --nsxc build/nsxc --skip-dist
python3 test/e2e/check_packaging_and_pages.py --build-dir build --expected-version 1.0.0
```

### 2. 言語仕様・CLI 適合試験スイート（1,377 ケース）と形式検証・RTM 検査

仕様正本から 4値ネイティブシミュレータ、生成 SystemVerilog（Verilator）、Quint ゴールデンモデル、Lean 4 普遍証明・翻訳検証器（`nsx-tv`）、および 898 項目の要件トレーサビリティマトリクス（RTM）までを一貫して検証できます。

```sh
source scripts/env.sh

# 1. 仕様タグ・ヘッダー同期・EBNF 文法検査・CLI 適合試験
python3 specs/tools/check_spec_tags.py
python3 specs/tools/sync_spec_headers.py --check
python3 specs/tools/check_syntax.py --syntax-only
python3 specs/tools/check_cli.py --nsx build/nsx --nsxc build/nsxc

# 2. トリプル適合試験（4値ネイティブSim / SystemVerilog生成 / Quintゴールデンモデル）
python3 specs/tools/check.py -j "$(nproc)" --timeout 60 specs/compliance/cases --adapter python3 specs/tools/nsx_sim_adapter.py
python3 specs/tools/check.py -j "$(nproc)" --timeout 60 specs/compliance/cases --adapter python3 specs/tools/nsx_sv_adapter.py
python3 specs/tools/check.py -j "$(nproc)" --timeout 60 specs/compliance/cases --adapter python3 specs/tools/nsx_quint_adapter.py

# 3. Lean 4 普遍証明ビルド・ITF トレース検証・SystemVerilog 翻訳検証（nsx-tv）
(cd specs/lean && lake build)
specs/lean/.lake/build/bin/nsx-itf-check build/Acc.core.json build/Acc_accComplianceTraceTest_0.itf.json
specs/lean/.lake/build/bin/nsx-tv --prove build/Acc.core.json build/Acc.sv build/Acc.trace.json --out-lean build/TV_Acc.lean

# 4. 898項目 要件トレーサビリティマトリクス（RTM）および README 同期検査
python3 specs/tools/rtm.py --check --require-phase 5
python3 scripts/check_readme_local_build.py --check
```

### 3. C++ / Python 静的解析・複雑度・重複コード検査

```sh
source scripts/env.sh
cmake --build build --target clang-tidy
cmake --build build --target clang-tidy-complexity
cmake --build build --target cppcheck
cmake --build build --target lizard
cmake --build build --target jscpd
cmake --build build --target include-cleaner
cmake --build build --target iwyu
```

### 4. 実規模 RISC-V サブモジュール回帰試験（`turboV`・`rv32x_dev`）と配布パッケージ検証

```sh
# RISC-V サブモジュール取得と回帰試験（turboV 53 CTest / rv32x_dev riscv-tests 131件）
git submodule update --init --recursive
./scripts/test_submodules.sh --install-apt   # 初回のみ RISC-V クロスツールチェーン等も導入する場合
./scripts/test_submodules.sh                 # 通常実行（--with-linux で Linux 5.11 + BusyBox 起動検証も実行）

# 配布パッケージ（.tar.gz / .deb / Docker）生成と ip-arch/NSLSamples 全11スイート検証
cmake -S . -B build-pkg -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DNSX_EMBED_BUILD_PATHS=OFF -DNSX_BUNDLE_FIRTOOL=ON
cmake --build build-pkg --target nsx nsxc nsxd nsx-opt
cpack --config build-pkg/CPackConfig.cmake -G "TGZ;DEB" -B dist
./scripts/test_package_nslsamples.sh --tarball dist/nsx-*.tar.gz
./scripts/test_package_nslsamples.sh --deb dist/nsx-*.deb
```

## リポジトリ構成

| 場所 | 内容 |
| --- | --- |
| [include/](include/)・[lib/](lib/)・[tools/](tools/) | フロントエンド（`NSXFrontend`）・CIRCT/1:1デバッグコード生成（`NSXCodeGen`）・整形（`NSXFormat`）・静的品質検査（`NSXLint`）・Bitwuzla内蔵形式検証/等価検証（`NSXVerify`）・4値サイクルシミュレータ（`NSXSim`）・構造図生成（`NSXDiagram`）・Language Server（`NSXLSP`）・共通ドライバ（`NSXDriver`）・方言/変換パス（`NSXDialect` / `NSXToCIRCT`）、およびツール（`nsx`・`nsxc`・`nsxd`・`nsx-opt`・`nsx-frontend-standalone`・`nsx-wasm`） |
| [stdlib/](stdlib/README.md) | 標準コアIPライブラリ `nsx-std 1.0`（`fifo`・`arbiter`・`sram`・`sync`・`io`、形式検証・4値シミュレーション試験済み） |
| [packages/ui/](packages/ui/README.md)・[wasm/](wasm/README.md)・[web/](web/README.md)・[docs/](docs/) | 共通 UI コンポーネント（`@nsx/ui`）・WebAssembly エンジン（`@nsx/wasm`）・ゼロインストール Web Studio（`@nsx/web-studio`）・VitePress 多言語公式ドキュメント（`@nsx/docs`） |
| [editors/](editors/) | エディタ統合（VS Code 拡張 [`vscode-nsx`](editors/vscode/README.md)、[Vim / Neovim](editors/vim/README.md)、[Emacs `nsx-mode`](editors/emacs/README.md)） |
| [cmake/](cmake/)・[packaging/](packaging/)・[Dockerfile](Dockerfile) | `install` / CPack パッケージング設定、Bitwuzla 静的ビルド設定（[Bitwuzla.cmake](cmake/Bitwuzla.cmake)）、第三者ライセンス表記（[THIRD_PARTY_NOTICES.md](packaging/THIRD_PARTY_NOTICES.md)）、OCI コンテナ定義 |
| [specs/](specs/)・[specs/quint/](specs/quint/)・[specs/lean/](specs/lean/) | NSX言語仕様とEBNF、[用語集](specs/Glossary.md)、[CLI仕様](specs/cli.md)、[JSON出力スキーマ仕様](specs/json-schemas.md)、Quint ゴールデンモデル、Lean 4 普遍証明・翻訳検証器 `nsx-tv` |
| [specs/traceability/](specs/traceability/)・[specs/compliance/](specs/compliance/README.md) | 仕様・EBNF・CLI 全898項目（`NSX-*` 731件・`EBNF-*` 86件・`CLI-*` 81件）の要件トレーサビリティマトリクス（[rtm.json](specs/traceability/rtm.json)）および適合試験回路 1,377件 |
| [test/](test/)・[scripts/](scripts/) | CMake/CTest 統合・E2E テストスイート、ツールチェーン環境設定（[scripts/env.sh](scripts/env.sh)）、サブモジュール回帰試験（[scripts/test_submodules.sh](scripts/test_submodules.sh)）、Pages ビルド・検証スクリプト |

## 貢献・ブランチ運用・Push / PR ルール

コード、テスト、仕様書、ドキュメントを含むすべての変更の提出は **[貢献ガイド（CONTRIBUTION.md）](CONTRIBUTION.md)** および **[AGENTS.md](AGENTS.md)** に従ってください。

- **保護ブランチと作業ブランチの Push**：`master`（リリース用）および `develop`（開発統合用）への直接 push・強制 push・ブランチ削除は禁止されています。変更前に必ず対応する Issue を用意し、`develop`（緊急修正時は `master`）から `feature/<Issue番号>-<概要>` または `fix/<Issue番号>-<概要>` ブランチを作成して push のうえ、Pull Request（本文に `関連 #123` または `Closes #123` を明記）を作成してください。
- **AI モデル表記・人間担当者によるサインオフ・GPG 署名**：
  - 各コミットの件名（1行目）の先頭には、変更の作成に用いた AI モデルを `[AI: モデル名]`（複数の場合はカンマ区切り、人間が独自に作成した変更は AI レビューを受けた場合も `[AI: none]`）の形式で必ず記載します。
  - 作業完了時には人間の担当者本人がすべての変更内容および [LICENSE.md](LICENSE.md)・[NOTICE.md](NOTICE.md) への準拠を確認し（準拠の最終責任は人間の担当者が負います）、DCO サインオフ（`-s`：`Signed-off-by: 氏名 <メールアドレス>`）および GPG 署名（`-S`）を付与してコミットしてください（`git commit -s -S`）。
  - 新規・変更ソースや設定ファイルには SPDX ライセンス識別子（`SPDX-License-Identifier: Apache-2.0`）を記載します。
- **必須チェックとマージ承認**：PR のマージには必須 CI チェック（`NSX contribution policy`・`NSX specification`・`NSX build and tests`）の通過が必要です（`@koyamanX` 以外の作成者による PR は最新コミットに対する `@koyamanX` の承認が必要、追加 push 後は再承認が必要です）。

## ライセンスと独立実装に関する通知（LICENSE / NOTICE）

本プロジェクトで行うすべての活動および成果物は **[LICENSE.md](LICENSE.md)**（Apache License, Version 2.0）および **[NOTICE.md](NOTICE.md)** に従います（配布パッケージや Web Studio に同梱される第三者ソフトウェアのライセンス表記は **[packaging/THIRD_PARTY_NOTICES.md](packaging/THIRD_PARTY_NOTICES.md)** を参照してください）。

- **本体ライセンス（[LICENSE.md](LICENSE.md)）**：NSX コンパイラ・ツールチェーンおよび標準ライブラリ `nsx-std` は **Apache License 2.0**（`Apache-2.0`）の下で公開されています。本プロジェクトの開発自体は非商用活動として運営されていますが、適用されるライセンス条件および法令に従う限り、**利用者による NSX の商用・非商用利用を制限しません**。
- **独立クリーンルーム実装と商標・権利関係（[NOTICE.md](NOTICE.md)）**：
  - `nsx-lang` は一般に公開されている技術資料とブラックボックス動作確認を基に独自に仕様策定・実装された**非公式の独立プロジェクト**であり、`NSL Core` 等のソースコードやバイナリを派生元としていません。また、公式資料の文章・図表・サンプルコードの転載や流用は一切行っていません。
  - オーバートーン株式会社その他の NSL 関連製品の権利者との提携関係はなく、公式な承認・認定・推奨・支援を受けていません（第三者の名称・商標に関する権利は各権利者に帰属します）。
- **NSX が生成した HDL / SystemVerilog の取り扱い（[NOTICE.md 第7節](NOTICE.md)）**：NSX を使用して SystemVerilog 等の成果物を生成したという事実のみを理由として、生成物に NSX 本体のライセンスが適用されることはありません。入力ソースコードおよび組み込んだ外部 IP・ライブラリの権利条件に従い、商用製品への組み込みを含め利用できます。
