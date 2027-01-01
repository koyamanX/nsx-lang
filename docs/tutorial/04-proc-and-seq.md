<!-- SPDX-License-Identifier: Apache-2.0 -->
# 第4章：手続き（`proc`）と逐次動作（`seq`）（発光パターンの自動再生）

第3章の状態機械（FSM）は「常にどれか1つのモードに滞在する回路」に最適でした。一方で、カメラのセルフタイマー発光や SOS ビーコンのように、**「トリガが来たときだけ起動し、『点灯 → 消灯 → 点灯 → 完了通知 → 自動終了』のステップ列を1クロックずつ順番に実行したい」** こともあります。

これを FSM で書こうとするとステップ数だけ状態名（`STEP1, STEP2, STEP3...`）を作る必要がありますが、NSX の **手続き（`proc_name` / `proc`）** と **逐次動作（`seq`）** を使えば、上から下へ読むそのままの順番で直感的に記述できます。

## 1. 手続き `proc` の起動・並行起動・終了

手続き `proc_name P(arg_reg);` の引数には、モジュール内のレジスタを指定します。

| 書き方 | どこから呼ぶか | 次のクロックからの動作 |
| --- | --- | --- |
| `P(x);` | 通常動作や `func` 内 | `arg_reg` に `x` を受け取り、次のクロックから手続き `P` を開始する。 |
| `Q(x);` | 別の手続き `P` 内 | **リレー（引き継ぎ）**：`P` を終了し、次のクロックから `Q` にバトンタッチする。 |
| `Q.invoke(x);` | 手続き `P` や `func` 内 | **並行起動**：`P` を続けたまま、次のクロックから `Q` も同時に走らせる。 |
| `finish();` | 手続き `P` 内 | そのサイクルの動作を実行したあと、次のクロックから `P` を停止する。 |

また、式の中で手続き名 `P` をそのまま書くと、「今 `P` が実行中なら `1`、停止中なら `0`」を表す1ビット信号として使えます。

## 2. 1クロックずつ進む逐次動作 `seq`

`proc P seq { ... }` の中では、並んだ要素が **1クロックにつき1ステップずつ** 順番に進みます：

- 同じクロックで複数のレジスタ更新や呼び出しを同時に行いたいステップは、`{ stmt1; stmt2; }` のように波括弧でまとめます。
- `seq` の中では `while (cond) { ... }` や `for (...) { ... }` によるループも記述できます。

## 3. ダブルフラッシュ発光＆完了通知シーケンサ `LedPatternPlayer`

以下の `LedPatternPlayer` は、`trigger(long_tail)` が呼ばれると手続き `PlaySeq` を起動して「点灯 → 消灯 → 再点灯」の2連フラッシュを再生し、終盤で完了インジケータ用の別手続き `DoneFlash.invoke(...)` を並行起動して自動終了する回路です。

<!-- nsx-doc-test: group=ch04-led-seq path=src/LedPatternPlayer.nsx top=LedPatternPlayer verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare LedPatternPlayer {
    input long_tail;
    output led;
    output busy, done_led;
    func_in trigger(long_tail);
}

module LedPatternPlayer {
    reg tail_cfg = 1'b0;
    reg notify_tag = 1'b0;
    reg led_r = 1'b0;
    reg done_r = 1'b0;
    proc_name PlaySeq(tail_cfg), DoneFlash(notify_tag);

    // 待機中に trigger が呼ばれたら発光シーケンス PlaySeq を起動する
    func trigger {
        if (~PlaySeq & ~DoneFlash) {
            PlaySeq(long_tail);
        }
    }

    // 逐次手続き：1ブロックにつき1クロックずつ点滅パターンを再生する
    proc PlaySeq seq {
        {
            // Step 1: 1回目のフラッシュ点灯
            led_r := 1'b1;
        }
        {
            // Step 2: 消灯（ブランク）
            led_r := 1'b0;
        }
        {
            // Step 3: 2回目のフラッシュ点灯 ＆ 完了通知手続きを並行起動
            led_r := 1'b1;
            DoneFlash.invoke(tail_cfg);
        }
        {
            // Step 4: 本体シーケンスを消灯して停止
            led_r := 1'b0;
            finish();
        }
    }

    // 完了通知用サブ LED を1サイクル点灯して自動停止する手続き
    proc DoneFlash seq {
        {
            done_r := 1'b1;
        }
        {
            done_r := 1'b0;
            finish();
        }
    }

    // long_tail=1 で起動した場合は DoneFlash 稼働中もメイン LED の余韻点灯を延ばす
    led = led_r | (notify_tag & DoneFlash);
    busy = PlaySeq;
    done_led = done_r;
}
```

::: details 同梱テストベンチ（tests/TbLedPatternPlayer.nsx）
<!-- nsx-doc-test: group=ch04-led-seq path=tests/TbLedPatternPlayer.nsx -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare TbLedPatternPlayer simulation {}

module TbLedPatternPlayer {
    LedPatternPlayer dut;

    _init {
        seq {
            // 余韻あり（long_tail = 1）でダブルフラッシュ発光を起動
            dut.trigger(1'b1);
            { _display("step1: busy=%b led=%b done_led=%b", dut.busy, dut.led, dut.done_led); }
            { _display("step2: busy=%b led=%b done_led=%b", dut.busy, dut.led, dut.done_led); }
            { _display("step3: busy=%b led=%b done_led=%b", dut.busy, dut.led, dut.done_led); }
            { _display("step4: busy=%b led=%b done_led=%b", dut.busy, dut.led, dut.done_led); }
            { _display("step5: busy=%b led=%b done_led=%b", dut.busy, dut.led, dut.done_led); }
            _delay(1);
            _display("idle : busy=%b led=%b done_led=%b", dut.busy, dut.led, dut.done_led);
            _finish;
        }
    }
}
```
:::

<StudioLink target="ch04-led-seq" title="第4章-A: 発光パターン再生器 (LedPatternPlayer) の動作フロー図" top="LedPatternPlayer" autorun="diagram" />

<StudioLink target="ch04-led-seq" title="第4章-B: 発光パターン再生器 (LedPatternPlayer) のマルチサイクル波形" top="LedPatternPlayer" autorun="sim" label="▶ Web Studio で発光シーケンス波形を実行" />

## 4. 動作フロー図（`ACTIVITY`）と手続きフロー図（`FLOW`）

Web Studio の既定ビュー（**ACTIVITY**）では、`proc PlaySeq` レーンの中に `Step 1` → `next clk` → `Step 2` → `Step 3` → `Step 4` が縦一列のフローチャートとして並び、各クロックでどのレジスタ更新が走るかが一目で追えます。さらに図上部の **FLOW** ボタン（CLI では `nsx diagram --kind flow`）を押すと、`trigger` から `PlaySeq`、並行起動される `DoneFlash`、`finish()` までの手続き間の関係図も確認できます。

次章では、ここまで育ててきた Lチカ回路に潜みやすい **「自動点滅タイマと消灯ボタンが同じクロックに重なったときの競合バグ」** を、テストベンチ不要の SMT 形式検証で自動発見・数学証明します。
