<!-- SPDX-License-Identifier: Apache-2.0 -->
# 第2章：レジスタ・パイプラインと制御端子

NSX の大きな特長は、煩雑なクロック・リセット配線のボイラープレートを省略しつつ、**制御端子（`func_in` / `func_out`）** によって「どのサイクルにどの引数で動作を起動するか」を直接ハードウェアとして記述できる点にあります。

## 1. 暗黙のクロック `m_clock` とリセット `p_reset`

通常のモジュール（`interface` 修飾子を付けないモジュール）では、コンパイラがクロック端子 `m_clock` とリセット端子 `p_reset` を自動生成し、モジュール内のすべてのレジスタおよび通常の子インスタンス（`interface` 修飾子を持たない子モジュール）へ自動結線します。一方、`interface` 子インスタンスでは暗黙端子の自動生成・自動結線が抑制されるため、クロックやリセットを使用する場合は明示的に端子を宣言・接続します（親とは異なるクロックやリセット信号を接続することも可能です：`NSX-1.2-016`〜`NSX-1.2-021`、`NSX-6.1-001`〜`NSX-6.1-005`）。

- 既定設定：クロック立ち上がり同期（`--clock-edge rising`）、正論理・非同期リセット（`--reset-polarity active-high --reset-mode async`）。
- 回路設定は `nsx.toml` の `build.options` または `nsxc` オプションで設計全体に一括適用できます（例：負論理・同期リセットへの切り替え）。

## 2. レジスタ `reg` と同期書き込み `:=`

- `reg acc[16] = 16'd0;` は初期値 `0` を持つ16ビットのレジスタを宣言します（`NSX-1.4-004`）。
- **同期書き込み `acc := expr;`** は、現サイクル `N` の更新前の値から `expr` を計算し、サイクル `N` の末尾（クロック立ち上がり）で取り込みます。次のサイクル `N+1` から新しい値が読み出されます（`NSX-3.1-008`〜`NSX-3.1-010`）。
- 同期書き込みが有効でないサイクルでは、レジスタは現在の値を自動保持します（`NSX-3.1-011`）。

## 3. 制御端子 `func_in` / `func_out` によるデータパス起動

制御端子は1ビットの起動信号と引数・戻り値のデータ端子を結び付けます（`NSX-1.3-005`〜`NSX-1.3-028`、`NSX-4.1-001`〜`NSX-4.1-013`）：

- **`func_in push(sample);`**：外部（親モジュール）から `u.push(x)` と呼ぶと、同じサイクルに仮引数 `sample` へ `x` が駆動され、`push` が `1` となって `func push { ... }` 本体が実行されます。
- **`func_out valid_out(result);`**：自モジュール内から `valid_out(y)` と呼ぶと、出力端子 `result` に `y` を駆動すると同時に親側の制御出力 `valid_out` を `1` にします。

以下の回路は、積和演算（MAC: Multiply-Accumulate）を2段パイプラインで実行する `MacPipeline` と、その動作を検証する `simulation` テストベンチ `TbMacPipeline` です。

<!-- nsx-doc-test: id=ch02-mac-pipe path=src/main.nsx top=MacPipeline verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare MacPipeline {
    input x[8], w[8];
    output acc_out[16];
    func_in clear();
    func_in feed(x, w);
    func_out ready_sample(acc_out);
}

module MacPipeline {
    // Stage 1: 乗算結果と有効フラグ
    reg prod_s1[16] = 16'd0;
    reg valid_s1 = 1'b0;
    // Stage 2: 累積加算レジスタと出力パルスフラグ
    reg acc_s2[16] = 16'd0;
    reg valid_s2 = 1'b0;

    // 制御入力 feed(x, w) 起動時に 8bit × 8bit -> 16bit 全精度積を Stage 1 に取り込む (NSX-2.3-006)
    func feed {
        prod_s1 := x * w;
    }

    // Stage 1 の有効フラグ更新（clear 時はパイプラインをフラッシュ）
    alt {
        clear : valid_s1 := 1'b0;
        feed : valid_s1 := 1'b1;
        else : valid_s1 := 1'b0;
    }

    // Stage 2 の累積更新（clear を最優先）
    alt {
        clear : {
            acc_s2 := 16'd0;
            valid_s2 := 1'b0;
        }
        valid_s1 : {
            acc_s2 := acc_s2 + prod_s1;
            valid_s2 := 1'b1;
        }
        else : {
            valid_s2 := 1'b0;
        }
    }

    // Stage 2 更新完了サイクルに func_out で親へ結果を通知する
    if (valid_s2) {
        ready_sample(acc_s2);
    } else {
        acc_out = acc_s2;
    }
}

declare TbMacPipeline simulation {}

module TbMacPipeline {
    reg step[3] = 3'd0;
    MacPipeline dut;

    _init {
        seq {
            // (3 * 4) + (5 * 6) + (2 * 10) = 12 + 30 + 20 = 62
            { dut.feed(8'd3, 8'd4); step := 3'd1; }
            { dut.feed(8'd5, 8'd6); step := 3'd2; }
            { dut.feed(8'd2, 8'd10); step := 3'd3; }
            _delay(3);
            _display("step=%d acc_out=%d", step, dut.acc_out);
            _finish;
        }
    }
}
```

<StudioLink target="ch02-mac-pipe" title="第2章-A: 2段 MAC パイプラインの構造図 (Block Diagram)" top="MacPipeline" autorun="diagram" />

<StudioLink target="ch02-mac-pipe" title="第2章-B: 2段 MAC パイプラインの4値サイクルシミュレーション" top="TbMacPipeline" autorun="sim" label="▶ Web Studio で波形シミュレーションを実行" />

## 4. パイプライン動作のポイント

1. **実線と破線の視覚的区別**：構造図（`nsx diagram --kind block` / Web Studio の **BLOCK** ビュー）では、通常のデータ端子（`x`, `w`, `acc_out`）が**実線**、制御端子（`clear`, `feed`, `ready_sample`）が**破線**で描画され、制御フローとデータパスを一目で把握できます（`CLI-1.7-002`）。
2. **`simulation` モジュールの分離**：`declare TbMacPipeline simulation {}` を付けたテストベンチは、シミュレーション時（`nsx sim` / `nsx test` / `nsxc --target sim`）にのみ実行され、論理合成用 SystemVerilog 出力（`nsx build` / `nsxc --target synth`）からは自動的に除外されます（`NSX-6.3-001`）。

次章では、`state_name` と `goto` を用いた状態機械（FSM）の設計と、状態遷移図・状態名デコード付き波形の活用方法を学びます。
