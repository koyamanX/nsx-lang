<!-- SPDX-License-Identifier: Apache-2.0 -->
# NSX 仕様検証・要件トレーサビリティ・証明アーキテクチャ

本文書は、[NSX言語仕様](nsx-language-specification.md)・[NSL互換性ガイド](COMPATIBILITY_GUIDE.md)・[NSX CLI仕様](cli.md)（全849項目：`NSX-*` 731件・`EBNF-*` 86件・`CLI-*` 32件）から、生成される SystemVerilog（`.sv`）および適合判定までを一貫して要件トレース（Requirement Tracing）し、**Quint** と **Lean 4** で形式検証するための全体設計と進行計画を定める。

## 1. 全体構成とツールごとの役割分担

| 層 | 使用ツール・場所 | 責務 |
| --- | --- | --- |
| **仕様正本** | [nsx-language-specification.md](nsx-language-specification.md)・[COMPATIBILITY_GUIDE.md](COMPATIBILITY_GUIDE.md)・[cli.md](cli.md) | 言語規則（`NSX-*`）、EBNF文法（`EBNF-*`）、CLI要件（`CLI-*`）、適合試験（[specs/compliance/cases/](compliance/cases/)・[check_cli.py](tools/check_cli.py)）の唯一の正本 |
| **ゴールデンモデル＆仕様証明** | **Quint** + **Apalache**（[specs/quint/](quint/)） | 実行可能な言語意味論モデル、`quint test` による単体シナリオ検証、`quint verify`（SMT記号モデル検査）による仕様自体の無矛盾性・決定性・不変条件の証明、および **ITF（Informal Trace Format）** ゴールデントレース出力 |
| **コンパイラ** | **C++** + **MLIR/CIRCT**（`nsx` / `nsxc` / `nsx-opt` / `firtool`） | `.nsx`/`.nsl` の構文・意味・幅推論・展開・`nsx` MLIR方言生成・CIRCT（`hw`/`comb`/`seq`/`sv`）変換・`.sv` 出力、およびデバッグ位置・適用規則トレース（`FusedLoc`・`.sv`コメント・行単位`.trace.json`）付与 |
| **コード生成証明・翻訳検証** | **Lean 4**（[specs/lean/](lean/)） | `NSX.CoreIR` 意味論と Quint ITF トレースの一致確認（`nsx-itf-check`）、任意ビット幅に対するLowering変換規則の普遍定理証明（`Items/NSX_*.lean`）、および `firtool` 実出力 `.sv` に対する翻訳検証（`nsx-tv` + `bv_decide`） |
| **要件トレース基盤** | [specs/tools/](tools/)・[specs/traceability/rtm.json](traceability/rtm.json) | 仕様原文のヘッダー自動同期（`sync_spec_headers.py`）、849項目RTM生成・検証（`rtm.py`）、適合試験ランナー（`check.py`・`check_cli.py`） |

```mermaid
flowchart TD
    Spec["NSX言語仕様・互換性ガイド・CLI仕様\n(NSX-* 731件 / EBNF-* 86件 / CLI-* 32件)"]
    Cases["適合試験 1,376件 (.nsx) + CLI適合試験"]

    subgraph QuintLayer["Quint層: ゴールデンモデル & 仕様自体の証明 (specs/quint/)"]
        QModel["Quint 実行可能ゴールデンモデル"]
        QProof["quint test / quint verify (Apalache)"]
        ITF["ITF ゴールデントレース (.itf.json)"]
    end

    subgraph CompilerLayer["C++コンパイラ層: nsxc / nsx-opt / CIRCT"]
        FE["C++ Frontend -> Core NSX IR (JSON)"]
        MLIR["NSX MLIR Dialect -> CIRCT"]
        SV["生成 SystemVerilog (.sv) + .trace.json"]
    end

    subgraph LeanLayer["Lean 4層: IR意味論・普遍Lowering・生成コード翻訳検証 (specs/lean/)"]
        LCore["Lean NSX.CoreIR (nsx-itf-check)"]
        LLower["汎用Lowering健全性証明 (Items/NSX_*.lean)"]
        LTV["生成SV翻訳検証 (nsx-tv + bv_decide)"]
    end

    Spec -->|"sync_spec_headers.py & rtm.py"| QModel
    Spec -->|"rtm.py (@req)"| FE
    Spec -->|"sync_spec_headers.py & rtm.py"| LLower
    QModel --> QProof
    QModel --> ITF
    ITF -->|"意味論一致検証"| LCore
    Cases <-->|"--adapter"| QModel
    Cases <-->|"--adapter"| SV
    FE --> MLIR --> SV
    FE --> LCore
    SV --> LTV
    LCore <--> LTV
```

## 2. 2軸の Requirement Tracing 設計

### 2.1 軸1：言語・CLI仕様全体（849項目）の Meta-RTM

[specs/tools/rtm.py](tools/rtm.py) が仕様書から全849項目を抽出し、次の6カテゴリに分類して [specs/traceability/rtm.json](traceability/rtm.json) を生成・検査します。

| カテゴリ | 対象範囲 | 主な仕様項目 |
| --- | --- | --- |
| `G`（構文・字句） | `EBNF-*`, `NSX-1.1-*`, `NSX-3.4-*`, `NSX-A.1-*`, `NSX-A.2-001..014`, `NSX-A.2-025..028` | 字句規則、予約語排他、EBNF生成規則、演算子優先順位・結合性 |
| `S`（静的検査・展開） | `NSX-1.2〜1.5`, `NSX-2.2`, `NSX-5.1〜5.3`, `NSX-A.2-015..024` | 名前解決、幅決定 `(T,V,S)`、構造展開（`integer`/`variable`/`generate`）、診断 `E3xxx`/`E4xxx` |
| `D`（動的RTL意味論） | `NSX-2.1`, `NSX-2.3〜2.5`, `NSX-3.1〜3.3`, `NSX-4.1〜4.3`, `NSX-6.1〜6.2` | 4状態演算、`=`/`:=`、`mem`、`alt`/`any`、`seq`/`for`/`while`、`func`/`proc`/`state`、リセット |
| `T`（シミュレーション専用） | `NSX-1.2-022`, `NSX-6.3-*` | `simulation` 修飾、`_display`/`_monitor`/`_finish`/`_init`/`_delay` |
| `M`（適合条件・規範シナリオ） | `NSX-0.1-*`, `NSX-6.4-*`, `NSX-6.5-*`, `NSX-7.1-*`, `NSX-A.3-*` | 規範回路例（`Acc` 等）と波形条件・適合記録要件 |
| `C`（CLI・プロジェクト管理） | `CLI-*` | `nsx` サブコマンド（`new`/`fmt`/`check`/`build`）・`nsxc` CLIオプション・終了コード |

- **仕様ヘッダー同期**: `sync_spec_headers.py` により、対象とする仕様項目の原文を Quint（`// BEGIN NSX SPEC`〜`// END NSX SPEC`）および Lean（`-- BEGIN NSX SPEC`〜`-- END NSX SPEC`）に自動埋め込みし、仕様書の改訂時に古い証明が見過ごされないよう CI で `--check` します。
- **実装コード上の `@req` タグ**: Quint（`// @req NSX-...`）、C++（`// @req NSX-...` / `// @req CLI-...`）、Lean（`-- @req NSX-...`）に付与したタグを `rtm.py` が収集し、存在しない仕様番号の混入や未カバー項目を検出します。

### 2.2 軸2：コンパイル個体トレース（`.nsx` → Core IR → CIRCT → `.sv` → 証明証人）

1. **Canonical Core NSX IR（JSON）**:
   C++フロントエンド・Quintゴールデンモデル・Lean `NSX.CoreIR` が共通に解釈する正規化回路表現。各 `module` / `port` / `wire` / `reg` / `stmt` / `expr` ノードが元ソース位置 `loc` と適用仕様番号配列 `reqs` を保持する。
2. **MLIR `FusedLoc`・`firtool` デバッグ情報・サイドカー `.trace.json`**:
   `nsxc` は Core NSX IR から NSX MLIR 方言を構築する際に `FusedLoc` へ仕様番号とソース位置を保持し、`firtool` 出力 `.sv` にもソース位置および `NameLoc` 仕様番号コメントを残す。その後、対象モジュール本体（`module`〜`endmodule`）を行単位で解析し、`port`・`mem`・`reg`・`wire`・`assign`・`always`（`sv_end_line` 含む）・`instance` ごとの1始まりSV行番号（`sv_line` / `always_sv_line`）と適用仕様を `<out>.trace.json`（`sv_elements` および `applied_requirements`）へ記録する。
3. **Lean 翻訳検証 `nsx-tv`**:
   `(input.core.json, output.sv, output.trace.json)` を検証し、`.trace.json` のトレース網羅性と、`output.sv` の1サイクル動作が `input.core.json`（および Quint ゴールデンモデル）と全入力・全状態で等価であることを Lean 4 カーネル（`bv_decide`）で証明する。

## 3. Quint 対話レビュー計画（Units Q1〜Q7）

Quint モデルは一度に全体を生成せず、以下の単位ごとにレビュー・理解しながら段階的に構築する。

- **Unit Q1（導入）**: レジスタのスナップショット評価・クロックエッジ取り込み・非書き込み保持・並列交換（`NSX-3.1-009`〜`011`）— [register_update.qnt](quint/common/register_update.qnt)・[NSX_3_1_009.qnt](quint/items/NSX_3_1_009.qnt)・[NSX_3_1_010.qnt](quint/items/NSX_3_1_010.qnt)・[NSX_3_1_011.qnt](quint/items/NSX_3_1_011.qnt)
- **Unit Q2**: 4状態ビット列（`0`/`1`/`X`/`Z`）、算術・論理・ビット演算、スライス（逆順含む）・連結・符号/ゼロ拡張・双方向解決（`values4.qnt`）
- **Unit Q3**: 幅3つ組 `W(E) = (T, V, S)` と文脈依存幅伝播・整数式優先順位（`width.qnt`）
- **Unit Q4**: 1サイクルRTL評価・並列ブロック順序非依存性・条件付き転送・同期/非同期リセット・付録A.3 `Acc` 回路（`rtl_cycle.qnt`、`NSX-A.3-001`〜`002`）
- **Unit Q5**: `alt`/`any` 選択文・メモリ非同期読出し/同期書込み・動的書込みハザード停止（`NSX-3.2-*`, `NSX-5.3-031`〜`034`）
- **Unit Q6**: `seq`・`for`/`while`/`goto`・`func`・`proc`（`invoke`/`finish`/同時要求）・`state_name`（`NSX-3.3`, `NSX-4.1`〜`4.3`）
- **Unit Q7**: 構造展開（`integer`/`variable`/`generate`）・静的検査述語・シミュレーション専用タスク（`NSX-5.*`, `NSX-6.3`）

## 4. フェーズ別ロードマップ（Phases 0〜5）

- **Phase 0**: `develop` 環境整備、仕様ヘッダー同期（Quint/Lean両対応）、RTM 基盤構築（全849項目対応）
- **Phase 1**: Quint Units Q1〜Q4 完了後、付録Aサブセットを C++（`nsxc` / `nsx-opt` / `firtool`）＋ Lean 4（`NSX.CoreIR` / `nsx-itf-check` / 普遍Lowering証明 / `nsx-tv`）で垂直貫通
- **Phase 2**: 4状態値・全幅推論 `(T,V,S)`・`alt`/`any`・`mem`・階層・構造体（Quint Unit Q5 ＋ C++ ＋ Lean）
- **Phase 3**: `seq`・反復・`func`・`proc`・`state_name` 制御オートマトン（Quint Unit Q6 ＋ C++ ＋ Lean）
- **Phase 4**: 構造展開・全静的検査診断・リセット構成・シミュレーション専用動作（Quint Unit Q7 ＋ C++ ＋ Lean）
- **Phase 5**: 全849項目 RTM 100% 達成、全適合試験の Quint / SV 両アダプタおよび CLI 適合試験合格、CI リリースゲート統合
