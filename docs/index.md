---
# SPDX-License-Identifier: Apache-2.0
layout: home

hero:
  name: "NSX 1.0"
  text: "形式検証ファーストのハードウェア記述言語"
  tagline: "制御とデータパスを統合した簡潔なRTL記述、Bitwuzla SMT によるテストベンチ不要の安全性証明、1対1デバッグSystemVerilog生成、ゼロインストール Web Studio、AIネイティブ MCP サーバを単一ツールチェーンに統合。"
  actions:
    - theme: brand
      text: "チュートリアルを始める →"
      link: /tutorial/01-gates-and-combinational
    - theme: alt
      text: "言語仕様ガイド"
      link: /reference/language-spec
    - theme: alt
      text: "CLI & マニフェスト"
      link: /reference/cli-and-manifest

features:
  - title: "テストベンチ不要の SMT 形式検証"
    details: "Bitwuzla を静的内蔵した nsx verify / --prove により、レジスタ同時書き込み競合（V6001）・FSM遷移競合（V6002）・メモリ衝突/範囲外アクセス（V6003/V6004）・異値多重駆動（V6005）を k-帰納法で非有界証明し、違反時は最短反例波形を即時出力します。"
  - title: "1:1 -O0 デバッグ SystemVerilog 生成"
    details: "CIRCT 連携の高効率合成出力（-O2）に加え、-O0 --debug モードでは NSX の階層・信号・構造体メンバ・FSM状態を1対1で保持した可読 SystemVerilog とシンボルマップ（.debug.json）を出力します。"
  - title: "4値ネイティブSim & 3ビュー構造図"
    details: "4値（0/1/X/Z）サイクルシミュレータと階層ブロック図（block）・状態遷移図（fsm）・手続きフロー図（flow）を標準搭載。ソース行・構造図・波形の3方向クロスプローブで直感的にデバッグできます。"
  - title: "ゼロインストール Web Studio"
    details: "WebAssembly 版フロントエンド（@nsx/wasm）により、ブラウザだけで構文/意味検査・Lint・SMT形式検証・4値波形シミュレーション・構造図表示が完結。全チュートリアルを1クリックで起動できます。"
  - title: "AIネイティブ nsx mcp サーバ"
    details: "全898項目の言語・EBNF・CLI仕様をバイナリ内蔵した Model Context Protocol サーバ（nsx mcp）により、AIエージェントが仕様検索・静的検査・SMT証明・シミュレーション・PPA見積もりを自律実行できます。"
  - title: "NSL 資産の段階的移行と LEC 証明"
    details: "--compat=nsl 後方互換モードによる既存 NSL 回路の無改変コンパイルと、nsx lec <old.nsl> <new.nsx> --prove によるリファクタリング前後の数学的等価性証明を提供します。"
---

## 1クリックで NSX 1.0 を体験する

以下の回路は、制御入力端子 `func_in` とレジスタ同期書き込み `:=` を用いた8ビット飽和カウンタです。**「▶ Web Studio で開く」** をクリックすると、ブラウザ上の **NSX Web Studio** が起動し、階層ブロック図とリアルタイム解析をその場で操作できます。

<!-- nsx-doc-test: id=home-quickstart path=src/main.nsx top=SaturatingCounter verify-prove -->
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

<StudioLink target="home-quickstart" title="NSX 1.0 クイックスタート: 8ビット飽和カウンタ" top="SaturatingCounter" autorun="diagram" />

## CLI クイックスタート

ローカル環境に `nsx` および `nsxc` を導入すると、プロジェクト作成から静的品質検査、非有界 SMT 安全性証明、テスト実行、SystemVerilog 生成までを一貫したコマンド体系で実行できます。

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

## アーキテクチャ概要

```mermaid
flowchart LR
    Src["NSX / NSL ソース (.nsx / .nsl)"] --> FE["NSXFrontend (構文・意味解析 / 幅決定 T・V・S)"]
    FE --> CoreIR["CoreIR & StructuredIR"]
    CoreIR --> Verify["NSXVerify (Bitwuzla BMC / k-帰納法 / LEC)"]
    CoreIR --> Sim["NSXSim (4値サイクルSim & カバレッジ)"]
    CoreIR --> Diag["NSXDiagram (Block / FSM / Flow 図)"]
    CoreIR --> CodeGen["NSXCodeGen (CIRCT / -O0 Debug SV)"]
    CodeGen --> SV["SystemVerilog (.sv + .debug.json)"]
    SV --> PPA["nsx ppa (Yosys 面積・論理段数見積もり)"]
```

## ドキュメント構成

| セクション | 内容 |
| --- | --- |
| [段階的チュートリアル](./tutorial/01-gates-and-combinational.md) | 組み合わせ回路・レジスタ・`func_in`・FSM・`proc`/`seq`・SMT形式検証・標準IP連携までを全6章の実行可能な回路と Web Studio リンクで学びます。 |
| [デザインパターン集](./patterns/ready-valid-pipelines.md) | Ready/Valid Skid Buffer、Verify & Lint 完全準拠の競合フリー設計、`struct`・パラメータ階層・`-O0 --debug` 観測性の実践定石を解説します。 |
| [リファレンス & NSL 移行](./reference/language-spec.md) | 言語仕様全章マップ、CLI 12サブコマンド & `nsx.toml`、`--compat=nsl` 移行ガイド、`nsx-std 1.0` 標準IP API、VS Code / Vim / Emacs / `nsx mcp` 設定を網羅します。 |
