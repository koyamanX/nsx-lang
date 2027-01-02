<!-- SPDX-License-Identifier: Apache-2.0 -->
# 第5章：SMT 形式検証と競合バグ検出（タイマと消灯ボタンの衝突）

Lチカ回路に「自動点滅タイマ」と「手動の強制消灯ボタン」の両方を付けたとき、ハードウェア設計で最も厄介なバグが顔を出します。それが **「普段のテストでは別々のタイミングで動く2つの条件が、たまたま同じクロックサイクルに重なり、同じ LED レジスタへ同時に別々の値を書き込んでしまう競合バグ」** です。

NSX 1.1 は数理論理ソルバ **Bitwuzla** を標準内蔵しており、**テストベンチを1行も書かずに** `nsx verify` および `nsx verify --prove` で「起こり得るすべての入力タイミングの組み合わせ」を数学的に網羅検査できます。

## 1. コンパイル時検査と SMT 形式検証の2段階防御

NSX は二重書き込みバグを2段階で防ぎます：

1. **コンパイル時の確定競合エラー（`E4031`〜`E4033`）**  
   条件分岐なしに同じ `wire` / `output`（`E4031`）、同じ `reg`（`E4032`）、または同じ定数メモリアドレス（`E4033`）へ並列に書き込むコードは、コンパイル時点で即座にエラーになります。
2. **SMT 形式検証と安全性証明（`V6001`〜`V6005`）**  
   「タイマが満了した瞬間にちょうどボタンが押されたときだけ衝突する」ような条件付きの競合は `nsx verify` が検査します。`--prove`（Web Studio の **「証明」** チェック）を付けると、20サイクルなどの範囲制限を超えて**無限サイクル先までの全到達状態**で競合が起きないことを k-帰納法で証明（`PROVED`）します。

| 診断コード | 自動検証されるハードウェア安全性 |
| --- | --- |
| `V6001` | 同じレジスタ（`reg`）への複数の書き込み条件が同サイクルに同時成立しないこと |
| `V6002` | 状態機械（FSM）で異なる状態への複数の `goto` が同時成立しないこと |
| `V6003` | 同じ有効メモリアドレスへの複数書き込みが同時成立しないこと |
| `V6004` | メモリ配列の深さ以上の範囲外アドレス（`addr >= depth`）にアクセスしないこと |
| `V6005` | 同じ `wire` / `output` に異なる値を流す複数の条件が同時成立しないこと |

### コンパイル時に即拒否される無条件二重駆動（`E4031`）の例

同じ LED 出力ピン `led` に2つのスイッチを無条件でつなぐと、コンパイル検査（`nsx check`）の時点で直ちに `E4031` として検出されます。

<!-- nsx-doc-test: expect-compile-error=E4031 -->
```nsx
// SPDX-License-Identifier: Apache-2.0
// 【コンパイルエラー例 E4031】同じ LED 出力ピンへの無条件の二重駆動
declare UnconditionalLedConflict {
    input sw_a, sw_b;
    output led;
}

module UnconditionalLedConflict {
    led = sw_a;
    led = sw_b; // Error E4031: 同じ出力端子を並列に2回駆動している
}
```

## 2. 【バグ体験】自動反転タイマと消灯ボタンの同時発火バグ（`V6001`）

では、コンパイルは通るのに特定サイクルで衝突する Lチカ回路 `BlinkTimerBuggy` を見てみましょう。4クロックごとに LED を反転する `if (run_en & (cnt == 2'd3))` と、消灯ボタン `if (off_btn)` を**2つの独立した `if` 文**として並べて書いてしまっています。

ソフトウェア（C や Python）では「下に書いた `if (off_btn)` が上書きする」と錯覚しがちですが、ハードウェアでは **2つの `if` 回路が同じクロックで並列に動く** ため、`cnt == 3` のサイクルにちょうど `off_btn == 1` になると、`led_r` への反転と消灯が正面衝突します！

<!-- nsx-doc-test: group=ch05-led-conflict path=src/BlinkTimerBuggy.nsx top=BlinkTimerBuggy expect-verify-fail=V6001 -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare BlinkTimerBuggy {
    input run_en, off_btn;
    output led;
}

module BlinkTimerBuggy {
    reg cnt[2] = 2'd0;
    reg led_r = 1'b0;

    if (run_en) {
        cnt := cnt + 2'd1;
    }

    // バグ：タイマ満了（cnt == 2'd3）と同じサイクルに off_btn が押されると、
    // 2つの独立した if が同時に led_r へ書き込んで競合する！(V6001)
    if (run_en & (cnt == 2'd3)) {
        led_r := ~led_r;
    }
    if (off_btn) {
        led_r := 1'b0;
    }

    led = led_r;
}
```

::: details 同梱テストベンチ（tests/TbBlinkTimerBuggy.nsx — 4値Simでの不定値 X 崩壊確認用）
<!-- nsx-doc-test: group=ch05-led-conflict path=tests/TbBlinkTimerBuggy.nsx -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare TbBlinkTimerBuggy simulation {}

module TbBlinkTimerBuggy {
    reg en_r = 1'b0;
    reg off_r = 1'b0;
    BlinkTimerBuggy dut;

    dut.run_en = en_r;
    dut.off_btn = off_r;

    _init {
        seq {
            // cnt を 0 -> 1 -> 2 -> 3 まで進め、満了サイクルにちょうど off_btn を同時に 1 にする
            { en_r := 1'b1; off_r := 1'b0; }
            _delay(2);
            { en_r := 1'b1; off_r := 1'b1; }
            { en_r := 1'b0; off_r := 1'b0; }
            _delay(1);
            _display("after conflict: led=%b", dut.led);
            _finish;
        }
    }
}
```
:::

下のボタンを押して **Web Studio** を開くと、テストベンチを実行しなくても SMT ソルバが即座に `VIOLATED (V6001)` を検出し、**自動的に反例波形画面へ切り替わって** `cnt == 3` と `off_btn == 1` が重なる最短のバグ発生サイクル（赤線）を表示します。また「フロー・回路図」タブを見ると、2つの `if` が横バーから別々の並列レーンに分かれて両方とも `led_r :=` を書き込んでいることが視覚的にも確認できます。

<StudioLink target="ch05-led-conflict" title="第5章-A: 【反例検出デモ】タイマ満了と消灯ボタンの同時書き込み競合 (V6001)" top="BlinkTimerBuggy" autorun="verify" expect-verify="VIOLATED:V6001" label="▶ Web Studio で V6001 反例波形を確認" />

> [!WARNING]
> 4値シミュレーション（Web Studio の「波形実行 (Sim)」）でも動かしてみてください。競合が起きた次のクロックから、`led` の値が `0` でも `1` でもない **赤い網掛けの不定値 `X`** に壊れてしまう様子が確認できます。

## 3. 【修正と安全性証明】`alt` で消灯ボタン最優先を明示する（`PROVED`）

バグを直すには、「消灯ボタン `off_btn` とタイマ満了が同時に来たら、**消灯ボタンを最優先にする**」という設計意図を第1章で学んだ **`alt`（優先選択）** で1つのブロックにまとめます。

<!-- nsx-doc-test: group=ch05-led-proved path=src/BlinkTimerSafe.nsx top=BlinkTimerSafe verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare BlinkTimerSafe {
    input run_en, off_btn;
    output led;
}

module BlinkTimerSafe {
    reg cnt[2] = 2'd0;
    reg led_r = 1'b0;

    // alt によって消灯ボタンが常に最優先となり、どのサイクルに押されても二重書き込みが起きない
    alt {
        off_btn : {
            cnt := 2'd0;
            led_r := 1'b0;
        }
        run_en & (cnt == 2'd3) : {
            cnt := 2'd0;
            led_r := ~led_r;
        }
        run_en : {
            cnt := cnt + 2'd1;
        }
    }

    led = led_r;
}
```

::: details 同梱テストベンチ（tests/TbBlinkTimerSafe.nsx）
<!-- nsx-doc-test: group=ch05-led-proved path=tests/TbBlinkTimerSafe.nsx -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare TbBlinkTimerSafe simulation {}

module TbBlinkTimerSafe {
    reg en_r = 1'b0;
    reg off_r = 1'b0;
    BlinkTimerSafe dut;

    dut.run_en = en_r;
    dut.off_btn = off_r;

    _init {
        seq {
            { en_r := 1'b1; off_r := 1'b0; }
            _delay(3);
            // タイマ反転後に満了タイミングと off_btn が重なっても安全に消灯（0）になる
            { en_r := 1'b1; off_r := 1'b1; }
            { en_r := 1'b0; off_r := 1'b0; }
            _delay(1);
            _display("safe after simultaneous off_btn: led=%b", dut.led);
            _finish;
        }
    }
}
```
:::

<StudioLink target="ch05-led-proved" title="第5章-B: 【PROVED】競合フリーな優先消灯付き Lチカタイマ" top="BlinkTimerSafe" autorun="verify" expect-verify="PROVED" label="▶ Web Studio で SMT 安全性証明を確認" />

ローカル CLI でも `--prove` を付けるだけで、この規模の回路であれば何億クロック動かし続けても競合バグが絶対に起きないことが一瞬で証明されます：

```sh
nsx verify --prove --top BlinkTimerSafe src/BlinkTimerSafe.nsx
# => nsx verify: module 'BlinkTimerSafe' PROVED (mode=k-induction, bound=20, properties=2)
```

お疲れさまでした！最小の1ビット Lチカから出発して、組み合わせ回路・自動点滅タイマ・モード切替 FSM・発光シーケンサ・SMT 安全性証明まで、「NSX 基礎」の全6章（第0章〜第5章）が完了です。

<script setup lang="ts">
import { withBase } from 'vitepress';
const showV1_1 = __NSX_SHOW_V1_1_DOCS__;
</script>

## 次のステップ

- <a v-if="showV1_1" :href="withBase('/tutorial/modern-nsx/01-types-enums-and-match.html')"><strong>チュートリアル：モダン NSX</strong></a><span v-if="showV1_1"> — <code>bit&lt;W&gt;</code>・<code>enum</code>・<code>match</code>・ジェネリクスなど NSX 1.1 の拡張構文を学ぶ</span>
- <a v-if="showV1_1" :href="withBase('/tutorial/riscv/')"><strong>チュートリアル：RISC-V</strong></a><span v-if="showV1_1"> — 未改変 Linux 5.11 が起動する RISC-V SoC「chibiV」を 5 章で学ぶ</span>
- **[言語リファレンス](../reference/index.md)** — 全構文・CLI・全 65 件の診断コードを引く
