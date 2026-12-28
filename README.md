<!-- SPDX-License-Identifier: Apache-2.0 -->
# nsx-lang

nsx-lang は、ハードウェア記述言語 **NSX（Next Synthesis eXtended）** とそのコンパイラ・形式検証・シミュレーション・統合開発環境ツールチェーン（現行リリース: **NSX 1.0.0**）を独立に開発するプロジェクトです。NSXはNSLとの後方互換性を目指しています。[公式ドキュメント・チュートリアル (docs/)](docs/)・[NSX Web Studio 1.0 (web/)](web/)・[標準コアIPライブラリ nsx-std 1.0 (stdlib/)](stdlib/README.md)・[NSX言語仕様](specs/nsx-language-specification.md)・[JSON出力スキーマ仕様](specs/json-schemas.md)・[互換性ガイド](specs/COMPATIBILITY_GUIDE.md)・[検証アーキテクチャ](specs/verification-architecture.md)

## リポジトリ構成

| 場所 | 内容 |
| --- | --- |
| [include/](include/)・[lib/](lib/)・[tools/](tools/) | 純フロントエンド（`NSXFrontend`）・CIRCT/構造保持デバッグコード生成/トレース（`NSXCodeGen`）・整形（`NSXFormat`）・静的品質検査（`NSXLint`）・Bitwuzla内蔵形式検証/等価検証（`NSXVerify`）・4値サイクルシミュレータ（`NSXSim`）・回路図/状態遷移図/フロー図生成（`NSXDiagram`）・Language Server（`NSXLSP`）・共通ドライバ/マニフェスト（`NSXDriver`）・方言/変換パス（`NSXDialect` / `NSXToCIRCT`）、およびツール（`nsx`・`nsxc`・`nsxd`・`nsx-opt`・`nsx-frontend-standalone`・`nsx-wasm`） |
| [stdlib/](stdlib/README.md) | 標準コアIPライブラリ `nsx-std 1.0`（`fifo`・`arbiter`・`sram`・`sync`・`io`、形式検証・4値シミュレーション試験済み） |
| [packages/ui/](packages/ui/README.md) | VS Code 拡張・Web Studio 共通の対話型ブロック図/FSM/フロー図レンダラ・4値波形ビューア・3方向クロスプローブ UI コンポーネント（`@nsx/ui`） |
| [wasm/](wasm/README.md) | 単一バンドル Emscripten WebAssembly エンジンおよび非ブロッキング WebWorker TypeScript SDK（`@nsx/wasm`） |
| [web/](web/README.md) | サーバレス統合開発環境 **NSX Web Studio 1.0**（`@nsx/web-studio`：Monaco Editor・`@nsx/wasm`・`@nsx/ui`・`-O0` SystemVerilog プレビュー・サンプルギャラリー・URL共有） |
| [docs/](docs/) | VitePress による公式ドキュメントおよび 1 クリック Web Studio 連携インタラクティブチュートリアル（`@nsx/docs`） |
| [editors/](editors/) | エディタ統合（VS Code 拡張 [`vscode-nsx`](editors/vscode/README.md)、[Vim / Neovim](editors/vim/README.md)、[Emacs `nsx-mode`](editors/emacs/README.md)） |
| [cmake/](cmake/)・[packaging/](packaging/)・[Dockerfile](Dockerfile) | `install` / CPack パッケージング設定、Bitwuzla 静的ビルド設定（[Bitwuzla.cmake](cmake/Bitwuzla.cmake)）、第三者ライセンス表記（[THIRD_PARTY_NOTICES.md](packaging/THIRD_PARTY_NOTICES.md)）、OCI コンテナ定義 |
| [specs/](specs/)・[specs/schemas/](specs/schemas/) | NSX言語仕様とEBNF、[用語集](specs/Glossary.md)、[要求タグの表記](specs/RFC_2119.md)、[CLI仕様（nsx・nsxc）](specs/cli.md)、[JSON出力スキーマ仕様](specs/json-schemas.md) および JSON Schema Draft 2020-12 定義（13種） |
| [specs/quint/](specs/quint/) | Quint ゴールデンモデルと仕様不変条件・ITFトレース検証（`specs/quint/items.txt`） |
| [specs/lean/](specs/lean/) | Lean 4 ライブラリ（`NSX.*`）・仕様項目普遍証明（`Items.*`）・`nsx-itf-check`・翻訳検証器 `nsx-tv` |
| [specs/traceability/](specs/traceability/) | 仕様・EBNF・CLI 全898項目（`NSX-*` 731件・`EBNF-*` 86件・`CLI-*` 81件）の要件トレーサビリティマトリクス（[rtm.json](specs/traceability/rtm.json)） |
| [specs/compliance/](specs/compliance/README.md) | 適合試験の手引き、[試験回路 1,377件](specs/compliance/cases/)、[CLI適合試験](specs/tools/check_cli.py)、[仕様番号と試験の対応表](specs/compliance/coverage.csv) |
| [specs/tools/](specs/tools/README.md) | 仕様・適合試験・RTMの検査（`check.py`・`rtm.py`）、トリプルアダプタ（`nsx_sv_adapter.py`・`nsx_quint_adapter.py`・`nsx_sim_adapter.py`）、仕様ヘッダー同期（`sync_spec_headers.py`） |
| [test/](test/) | CMake/CTest統合テスト（[test/CMakeLists.txt](test/CMakeLists.txt)）、C++単体テスト（`nsx-unit-tests`）、複数ファイル・Verilator実行時検証（`test/multifile/`・`test/sim_runtime/`） |
| [scripts/env.sh](scripts/env.sh)・[scripts/check_readme_local_build.py](scripts/check_readme_local_build.py) | ローカル導入済みの CIRCT SDK（`firtool` / `circt-verilog`）・Node.js・Lean 4・Quint・Python 仮想環境のパス設定（`bash` / `zsh` 両対応）、および `README.md` ローカルビルド手順・チェックサム同期検査 |
| [scripts/test_submodules.sh](scripts/test_submodules.sh) | `nsxc` ビルドからサブモジュール（`turboV`・`rv32x_dev`）の回帰試験までを一括実行するスクリプト |
| [.clang-tidy](.clang-tidy)・[.jscpd.json](.jscpd.json)・[cmake/nsx.imp](cmake/nsx.imp)・[scripts/run_clang_tidy.sh](scripts/run_clang_tidy.sh)・[scripts/run_cppcheck.sh](scripts/run_cppcheck.sh)・[scripts/run_lizard.sh](scripts/run_lizard.sh)・[scripts/run_jscpd.sh](scripts/run_jscpd.sh)・[scripts/run_include_cleaner.sh](scripts/run_include_cleaner.sh)・[scripts/run_iwyu.sh](scripts/run_iwyu.sh) | C++・Python 静的解析・複雑度・重複コード・`#include` 適正化検査（`clang-tidy`・`cppcheck`・`lizard`・`jscpd`・`clang-include-cleaner`・`include-what-you-use`）設定および並列検査スクリプト |
| [.skills/](.skills/) | 仕様書のレビュー・編集に使うスキル |
| [.github/workflows/](.github/workflows/) | 仕様の自動検査、ビルド・形式検証・適合試験・サブモジュール回帰試験、クリーン環境ローカルビルド検証（[local-build.yml](.github/workflows/local-build.yml)）、配布パッケージ＆NSLSamplesリリースゲート、貢献ルールの確認、緊急修正の開発ブランチへの反映 |
| [third_party/circt](third_party/circt) | CIRCTのGitサブモジュール |
| [third_party/turboV](third_party/turboV)・[third_party/rv32x_dev](third_party/rv32x_dev) | 回帰検証対象の NSL RISC-V 実装サブモジュール |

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

## コンパイラとSystemVerilog生成

`build/nsx` はプロジェクトの作成・ビルド・構文/意味検査・整形・静的品質検査・形式検証・4値シミュレーション・並列テスト（カバレッジ計測付き）・論理等価検証・回路図生成・PPA見積もり・MCPサーバ（全12サブコマンド：`new` / `build` / `check` / `fmt` / `lint` / `verify` / `sim` / `test` / `lec` / `diagram` / `ppa` / `mcp`）を提供する統合 CLI です。`build/nsxd` はエラー回復付きフロントエンドと意味インデックスを備えた LSP 3.17 Language Server です。`build/nsxc` は `.nsx` / `.nsl` を入力として構文解析・意味解析・ビット幅推論を行い、`NSX.CoreIR`（`.core.json`）や適用仕様IDトレース（`.trace.json`）を出力するとともに、最適化レベルに応じて `-O0`（`--debug` 同等：信号名・階層を 1:1 保持する構造保持デバッグ SystemVerilog および `.debug.json` マップ生成）または `-O1` / `-O2`（`nsx` MLIR方言から CIRCT `hw` / `comb` / `seq` / `sv` および `firtool` 最適化パイプラインを経由した合成向け SystemVerilog 生成）を切り替えます。`build/nsx-opt` は展開とビット幅決定を終えた `nsx` 方言の `.mlir` を `--lower-nsx-to-circt` で CIRCT 方言へ変換します。

開発ツールチェーン環境（`source scripts/env.sh`）を有効にしたうえで、リポジトリのルートでビルドと試験、`nsxc` / `nsx-opt` の実行を行います。

```sh
source scripts/env.sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure

# C++・Python静的解析・複雑度・重複コード検査（compile_commands.json / lizard / jscpd を使用）
cmake --build build --target clang-tidy
cmake --build build --target clang-tidy-complexity
cmake --build build --target cppcheck
cmake --build build --target lizard
cmake --build build --target jscpd
cmake --build build --target include-cleaner
cmake --build build --target iwyu

# .nsx からのコンパイル（CoreIR・仕様トレース・SystemVerilog生成と構文検査）
build/nsxc --emit-core-ir build/Acc.core.json --emit-trace build/Acc.trace.json \
  --output build/Acc.sv specs/compliance/cases/syntax/statements/main-book-Acc.nsx
circt-verilog --parse-only build/Acc.sv
```

## 仕様の検証と要件トレーサビリティ

仕様正本から Quint ゴールデンモデル、Lean 4 証明、コンパイラ実装、生成 `.sv` までの整合性および適合試験を次の手順で検証できます。

```sh
source scripts/env.sh

# 1. 仕様タグ・ヘッダー同期・EBNF構文検査
python3 specs/tools/check_spec_tags.py
python3 specs/tools/sync_spec_headers.py --check
python3 specs/tools/check_syntax.py --syntax-only

# 2. Lean 4 ライブラリ・普遍証明・ITFチェック・SystemVerilog翻訳検証（nsx-tv）
(cd specs/lean && lake build)
specs/lean/.lake/build/bin/nsx-itf-check build/Acc.core.json build/Acc_accComplianceTraceTest_0.itf.json
specs/lean/.lake/build/bin/nsx-tv --prove build/Acc.core.json build/Acc.sv build/Acc.trace.json --out-lean build/TV_Acc.lean

# 3. デュアル適合試験（SystemVerilog生成系 ＆ Quintゴールデンモデル系）
python3 specs/tools/check.py -j "$(nproc)" --timeout 60 specs/compliance/cases --adapter python3 specs/tools/nsx_sv_adapter.py
python3 specs/tools/check.py -j "$(nproc)" --timeout 60 specs/compliance/cases --adapter python3 specs/tools/nsx_quint_adapter.py

# 4. 898項目 要件トレーサビリティマトリクス（RTM）検査
python3 specs/tools/rtm.py --check --require-phase 5
```

## サブモジュール回帰テスト（turboV・rv32x_dev）

[scripts/test_submodules.sh](scripts/test_submodules.sh) を使うと、`nsxc` のビルドから `turboV`・`rv32x_dev` の SystemVerilog 生成・Verilator ビルド・実テスト実行までを一括で確認できます（初回実行時はサブモジュール取得と `--install-apt` による RISC-V クロスツールチェーン等の導入を行えます）。

```sh
git submodule update --init --recursive

# 初回のみ RISC-V クロスコンパイラ等のホスト依存パッケージも導入して一括実行する場合（Ubuntu/Debian）
./scripts/test_submodules.sh --install-apt

# nsxc のビルドから turboV (53 CTest) / rv32x_dev (riscv-tests 131件) の生成・検証まで一括実行
./scripts/test_submodules.sh

# Linux 5.11 + BusyBox UART 起動・対話シェル検証も含める場合
./scripts/test_submodules.sh --with-linux
```

## パッケージ生成とコンテナ・リリース可否検証

静的 CIRCT SDK を用いて配布用アーカイブ（`.tar.gz` / `.zip`）・Linux パッケージ（`.deb` / `.rpm`）・OCI コンテナイメージを生成できます。CI/CD（[package-and-release.yml](.github/workflows/package-and-release.yml)）では Tier 1 環境（Linux `x86_64`・macOS `arm64`・Windows `x86_64`・Docker/GHCR）向けにパッケージを生成した上で、インストール後の配布バイナリのみを用いて `ip-arch/NSLSamples` 全11スイートのビルドおよびシミュレーション検証（[scripts/test_package_nslsamples.sh](scripts/test_package_nslsamples.sh) / [scripts/run_nslsamples_suite.py](scripts/run_nslsamples_suite.py)）を実行し、全検証の合格を GitHub Release 公開および GHCR コンテナ公開の必須ゲートとしています。

```sh
# 配布用パッケージ生成（ビルド環境のRPATHを埋め込まず firtool を同梱）
cmake -S . -B build-pkg -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DNSX_EMBED_BUILD_PATHS=OFF -DNSX_BUNDLE_FIRTOOL=ON
cmake --build build-pkg --target nsx nsxc nsxd nsx-opt
cpack --config build-pkg/CPackConfig.cmake -G "TGZ;DEB" -B dist

# 生成したパッケージをインストール環境に展開し、ip-arch/NSLSamples 全11スイートをビルド＆シミュレーション検証
./scripts/test_package_nslsamples.sh --tarball dist/nsx-*.tar.gz
./scripts/test_package_nslsamples.sh --deb dist/nsx-*.deb

# OCI コンテナイメージビルドと NSLSamples ビルド＆シミュレーション検証
docker build -t nsx-lang:local .
docker run --rm nsx-lang:local nsx --version
./scripts/test_package_nslsamples.sh --docker-image nsx-lang:local
```

## 貢献

変更内容を確認した担当者本人が、各コミットに `git commit -s` でサインオフしてください。件名には変更の作成に使ったモデルをすべて `[AI: モデル名]` の形式で列挙します。人間が作成し、AIをレビューだけに使った変更には `[AI: none]` を使います。[貢献ガイド](CONTRIBUTION.md)

## ライセンス

[Apache License 2.0](LICENSE.md) · [NOTICE](NOTICE.md)
