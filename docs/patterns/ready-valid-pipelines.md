<!-- SPDX-License-Identifier: Apache-2.0 -->
# Ready/Valid パイプラインと Skid Buffer

AXI-Stream やオンチップ・データフロー回路で標準的に使われる **Ready/Valid ハンドシェイク**では、下流の `out_ready` を上流の `in_ready` へ組み合わせ回路のまま直結すると、パイプライン段数が増えるにつれて逆方向の `ready` パスが長大なクリティカルパスになります。

本ページでは、**ゼロバブル（1語/サイクルの最大スループット）**を維持したまま、`in_ready` と `out_valid` の両方をレジスタ出力に分離する **Skid Buffer（1段エラスティックバッファ）** の NSX 設計パターンを示します。

## 1. Skid Buffer の状態構造

Skid Buffer は「主データレジスタ `main_data`（`main_valid`）」と「退避レジスタ `skid_data`（`skid_valid`）」の2語分を持ちます：

1. **通常転送時（`skid_valid == 0`）**：`in_ready` は `1` です。下流が `out_ready == 1` で引き取っている間は、上流からの入力を毎サイクル `main_data` に直接更新し、バブルなしで転送します。
2. **ストール発生サイクル（`main_valid == 1` かつ `out_ready == 0`）**：このサイクルに上流から到着したデータを `skid_data` に退避し、`skid_valid := 1'b1` として次サイクル以降の `in_ready` を `0` に下げます（組み合わせパスなしでバックプレッシャを切断）。
3. **ストール解消サイクル（`skid_valid == 1` かつ `out_ready == 1`）**：退避していた `skid_data` を `main_data` に移し、`skid_valid := 1'b0` に戻して再び `in_ready == 1` を開きます。

```mermaid
stateDiagram-v2
    [*] --> Empty : Reset
    Empty --> Flow : in_valid
    Flow --> Flow : in_valid & out_ready
    Flow --> Empty : ~in_valid & out_ready
    Flow --> SkidFull : in_valid & ~out_ready
    SkidFull --> Flow : out_ready
```

## 2. `nsx verify --prove` 証明済みの Skid Buffer 実装

以下の `SkidBuffer` と、それを用いた2段演算パイプライン `ScaledStreamPipe` は、すべてのレジスタ更新を `alt` で排他制御しており、`nsx lint --deny-warnings` と `nsx verify --prove`（k-帰納法）を警告ゼロで通過します。

<!-- nsx-doc-test: id=pat-skid-buffer path=src/main.nsx top=ScaledStreamPipe verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare SkidBuffer {
    param_int DATA_W = 16;
    input in_valid;
    input in_data[DATA_W];
    output in_ready;
    output out_valid;
    output out_data[DATA_W];
    input out_ready;
}

module SkidBuffer {
    reg main_data[DATA_W] = 0;
    reg main_valid = 1'b0;
    reg skid_data[DATA_W] = 0;
    reg skid_valid = 1'b0;
    wire accept_in, drain_out;

    // in_ready が skid_valid の反転のみで決まるため、out_ready からの組み合わせ伝播を完全に遮断できる
    in_ready = ~skid_valid;
    out_valid = main_valid;
    out_data = main_data;

    accept_in = in_valid & ~skid_valid;
    drain_out = main_valid & out_ready;

    alt {
        // 退避データ保持中に下流が引き取った場合：退避データを主レジスタへ昇格
        skid_valid & out_ready : {
            main_data := skid_data;
            main_valid := 1'b1;
            skid_valid := 1'b0;
        }
        // 主レジスタが有効で下流がストール中に新規入力が到着した場合：Skid レジスタへ退避
        main_valid & ~out_ready & accept_in : {
            skid_data := in_data;
            skid_valid := 1'b1;
        }
        // 空状態、または下流引き取りと同時に新規入力が到着した場合：ゼロバブルで主レジスタ更新
        (~main_valid | drain_out) & accept_in : {
            main_data := in_data;
            main_valid := 1'b1;
        }
        // 新規入力なしで下流が引き取った場合：空状態へ遷移
        drain_out & ~accept_in : {
            main_valid := 1'b0;
        }
    }
}

declare ScaledStreamPipe {
    input s_valid;
    input s_data[16];
    output s_ready;
    output m_valid;
    output m_data[16];
    input m_ready;
}

module ScaledStreamPipe {
    SkidBuffer stage_in(DATA_W = 16);
    SkidBuffer stage_out(DATA_W = 16);
    wire transformed[16];

    stage_in.in_valid = s_valid;
    stage_in.in_data = s_data;
    s_ready = stage_in.in_ready;

    // Stage 1 -> Stage 2 間のデータパス変換（2倍＋オフセット加算）
    transformed = (stage_in.out_data << 1) + 16'd1;

    stage_out.in_valid = stage_in.out_valid;
    stage_out.in_data = transformed;
    stage_in.out_ready = stage_out.in_ready;

    m_valid = stage_out.out_valid;
    m_data = stage_out.out_data;
    stage_out.out_ready = m_ready;
}
```

<StudioLink target="pat-skid-buffer" title="デザインパターン: Zero-Bubble Skid Buffer 2段ストリームパイプライン" top="ScaledStreamPipe" autorun="diagram" />

## 3. 設計チェックリスト

- **組み合わせループ（`E4030` / `W5005`）の回避**：`out_ready` を参照して `in_ready` を組み合わせ駆動する単純パイプラインでもループは生じませんが、多段接続時のタイミング収束（`nsx ppa` の最大論理段数）を抑えるには2〜3段ごとに `SkidBuffer` を挿入するのが効果的です。
- **排他分岐の網羅性**：`skid_valid == 1` の間は `accept_in == 0` が不変条件として成り立ち、`nsx verify --prove` の k-帰納法がこの到達不変条件も含めて書き込み競合ゼロ（`V6001`〜`V6005`）を自動証明します。
