<!-- SPDX-License-Identifier: Apache-2.0 -->
# nsx-lang — NSX 1.1

![CodeRabbit Pull Request Reviews](https://img.shields.io/coderabbit/prs/github/nsx-lang/nsx-lang?utm_source=oss&utm_medium=github&utm_campaign=nsx-lang%2Fnsx-lang&labelColor=171717&color=FF570A&link=https%3A%2F%2Fcoderabbit.ai&label=CodeRabbit+Reviews)

**動作主体で書く、形式検証・AIネイティブ HDL（Next Synthesis eXtended）**

従来の「レジスタ主体」から **「動作主体」の単相同期設計** へ。100%のサイクル精度を保ったまま簡潔に記述し、テストベンチなしで安全性を数学的に証明して、そのまま読める SystemVerilog や純粋 NSL（`--emit-nsl`）を生成します。NSL 後方互換を保ちつつ、**モダン NSX（Edition 1.1）** では `bit<W>`・`enum`・`#[exhaustive] match`・`const func`・`const if`/`const for`・ジェネリクス＆プロトコル適合・`pub`/`import` パッケージを提供します。

- **公式ドキュメント & チュートリアル**: https://nsx-lang.org/
- **ゼロインストール NSX Web Studio**: https://nsx-lang.org/studio/
- **仕様・設計文書**: [NSX言語仕様](specs/nsx-language-specification.md)・[CLI仕様](specs/cli.md)・[JSON出力スキーマ仕様](specs/json-schemas.md)・[互換性ガイド](specs/COMPATIBILITY_GUIDE.md)

## 主な特徴

- **「動作主体 × 単相同期」の明快な RTL**：クロック・リセット自動管理のもと、制御起動（`func_in`）・手続き（`proc`）・逐次動作（`seq`）で直感的に記述でき、意図しないラッチを防ぎます。
- **テストベンチ 0 行の形式証明**：内蔵 Bitwuzla ソルバが 5 大安全性（書き込み競合・FSM 二重遷移・メモリ範囲外等）を無限サイクルまで証明し、違反時は最短反例波形（VCD）を出力します。
- **1:1 デバッグ SV & 高効率合成**：読みやすい 1:1 デバッグ SystemVerilog（`-O0 --debug`）、最適化合成出力（`-O2`）、および純粋 NSL 出力（`--emit-nsl`）を両立します。
- **4値シミュレータ & 3ビュー構造図**：4値サイクルシミュレータ（`nsx sim` / `nsx test --coverage`）とブロック図・FSM図・フロー図（`nsx diagram`）を標準搭載しています。
- **仕様内蔵の AI ネイティブ MCP**：全 972 項目の言語仕様と適合テストをバイナリに内蔵（`nsx mcp`）し、仕様 ID 付き JSON 診断により AI が正確に設計・自己修復できます。
- **単一バイナリで完結する高速ループ**：整形・構文検査・Lint・形式証明・等価検証（`nsx lec`）・面積/段数見積もり（`nsx ppa`）を 1 コマンドに統合しています。

## クイックデモ & CLI

上限 `255`（`0xFF`）に達すると `0` に巻き戻らず **`255` で止まる（飽和する）8ビット飽和カウンタ**：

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

```sh
nsx new my_counter && cd my_counter
nsx fmt --check && nsx check && nsx lint --deny-warnings
nsx verify --prove        # Bitwuzla SMT による 5 大安全性の k-帰納法証明
nsx test --coverage       # 4値シミュレータ並列テスト & カバレッジ計測
nsx build                 # SystemVerilog 生成（target/my_counter.sv）
```

## インストール & 開発環境連携

[GitHub Releases](https://github.com/nsx-lang/nsx-lang/releases) から Linux（`.deb` / `.rpm` / `.tar.gz`）・macOS（`arm64`）・Windows（`x86_64`）向け配布パッケージと VS Code 拡張（`.vsix`）を導入できます（各OS手順は [公式ドキュメント](https://nsx-lang.org/) を参照）。

```sh
# Ubuntu / Debian (.deb)
curl -fLO https://github.com/nsx-lang/nsx-lang/releases/download/v1.1.0/nsx-lang_1.1.0_amd64.deb
sudo apt install ./nsx-lang_1.1.0_amd64.deb

# 最新リリースへの自動更新（確認のみ: nsx update --check）
nsx update

# VS Code 拡張（Language Server: nsxd）
curl -fLO https://github.com/nsx-lang/nsx-lang/releases/download/v1.1.0/vscode-nsx-1.1.0.vsix && code --install-extension ./vscode-nsx-1.1.0.vsix
```

- **エディタ（`nsxd`）**：VS Code のほか [Vim / Neovim](editors/vim/README.md)・[Emacs](editors/emacs/README.md) 向け定義をパッケージ同梱（`/usr/share/nsx/editors/`）
- **AI エージェント（`nsx mcp` / `nsx-design`）**：
  - **Claude Code**: `claude mcp add --scope user nsx -- nsx mcp && mkdir -p ~/.claude/skills && ln -sfn /usr/share/nsx/skills/nsx-design ~/.claude/skills/nsx-design`
  - **Codex**: `codex mcp add nsx -- nsx mcp && mkdir -p ~/.agents/skills && ln -sfn /usr/share/nsx/skills/nsx-design ~/.agents/skills/nsx-design`
  - **Antigravity (`agy`)**: `mkdir -p ~/.gemini/config/plugins && ln -sfn /usr/share/nsx/plugins/nsx ~/.gemini/config/plugins/nsx`

## ソースからのビルド（Linux）

### Ubuntu 22.04 / 24.04・Debian（`x86_64`）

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
git clone https://github.com/nsx-lang/nsx-lang.git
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

macOS / Windows でのビルド、スタンドアロン・WebAssembly ビルド、静的解析・形式検証（Lean 4 / Quint）環境および全テストスイートの実行手順は **[BUILD.md](BUILD.md)** を参照してください。

## 貢献・ライセンス

- **貢献ガイド・ブランチ運用・署名規約**：[CONTRIBUTION.md](CONTRIBUTION.md) / [AGENTS.md](AGENTS.md)
- **ライセンス**：Apache License, Version 2.0（[LICENSE.md](LICENSE.md)・第三者ライセンス表記：[packaging/THIRD_PARTY_NOTICES.md](packaging/THIRD_PARTY_NOTICES.md)）
- **独立実装・商標および生成 HDL の権利関係に関する通知**：[NOTICE.md](NOTICE.md)
