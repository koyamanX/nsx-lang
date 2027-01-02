<!-- SPDX-License-Identifier: Apache-2.0 -->
# 第2章：レジスタ・タイマと制御端子（自動点滅 Lチカ）

第0章の `BlinkLed` は外から `toggle()` を呼んだときだけ反転する手動 Lチカ、第1章はスイッチ入力を即座に反映する組み合わせ回路でした。実際のハードウェアで LED をチカチカ点滅させるには、**クロックの回数を自分で数えて、一定周期ごとに LED を反転させる「分周タイマ（カウンタ）」** が必要です。

本章では、状態を記憶するレジスタ `reg` と、制御とデータを一体でやり取りする **`func_in` / `func_out`** を使って、点滅スピードを外から変更できる自動点滅回路 `AutoBlinkLed` を作ります。

## 1. 単相同期モデル：暗黙のクロック `m_clock` とリセット `p_reset`

通常のモジュールでは、コンパイラがクロック端子 `m_clock` とリセット端子 `p_reset` を自動生成し、すべてのレジスタと子モジュールへ自動結線します。そのため、SystemVerilog の `always_ff @(posedge clk or posedge rst)` のような定型文を毎回書く必要はありません。

- **既定設定**：クロック立ち上がり同期、正論理・非同期リセット（`nsx.toml` や `nsxc` オプションで負論理・同期リセットにも一括切替可能）。
- 既存の Verilog / SystemVerilog IP や別クロック系統を明示接続したい場合のみ、`declare M interface { ... }` を使用します。

## 2. レジスタ `reg` と同期更新 `:=`

- `reg timer_r[4] = 4'd0;` は、リセット時に `0` から始まる4ビットのレジスタ（0〜15 を記憶）を宣言します。
- **同期更新 `timer_r := timer_r + 4'd1;`** は、「今のサイクルの値から `+ 1` を計算し、**次のクロック立ち上がり**で更新する」ことを表します。
- `:=` が実行されないサイクルでは、レジスタは今の値を自動的に保持し続けます。

## 3. `func_in` / `func_out` を持つ自動点滅タイマ `AutoBlinkLed`

制御端子を使うと、「いつ・どのデータで操作するか」を関数呼び出しのように直感的に表現できます：

- **`func_in set_period(new_period);`**：親回路から `dut.set_period(4'd1);` と呼ぶと、同じサイクルにデータ端子 `new_period` へ値が渡されると同時に制御線 `set_period` が `1` になります。
- **`func_out blinked(led);`**：タイマが満了して LED が切り替わった瞬間に `blinked(~led_r);` を呼ぶことで、新しい LED 状態を出力しつつ親回路へ「今反転した！」というイベントパルスを通知します。

<!-- nsx-doc-test: group=ch02-auto-blink path=src/AutoBlinkLed.nsx top=AutoBlinkLed verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare AutoBlinkLed {
    input new_period[4];
    input run_en;
    output led;
    func_in clear();
    func_in set_period(new_period);
    func_out blinked(led);
}

module AutoBlinkLed {
    reg period_r[4] = 4'd2;
    reg timer_r[4] = 4'd0;
    reg led_r = 1'b0;
    wire tick_wrap;

    // 動作許可（run_en）中にカウンタが設定周期に達したら満了
    tick_wrap = run_en & (timer_r >= period_r);

    // 点滅周期レジスタの更新（clear を優先）
    alt {
        clear : period_r := 4'd2;
        set_period : period_r := new_period;
    }

    // タイマと LED レジスタの更新
    alt {
        clear : {
            timer_r := 4'd0;
            led_r := 1'b0;
        }
        set_period : {
            timer_r := 4'd0;
        }
        tick_wrap : {
            timer_r := 4'd0;
            led_r := ~led_r;
        }
        run_en : {
            timer_r := timer_r + 4'd1;
        }
    }

    // 反転したサイクルは func_out で親へイベント通知し、通常サイクルは現在の led_r を出力
    if (~clear & ~set_period & tick_wrap) {
        blinked(~led_r);
    } else {
        led = led_r;
    }
}
```

::: details 同梱テストベンチ（tests/TbAutoBlinkLed.nsx）
<!-- nsx-doc-test: group=ch02-auto-blink path=tests/TbAutoBlinkLed.nsx -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare TbAutoBlinkLed simulation {}

module TbAutoBlinkLed {
    reg en_r = 1'b0;
    reg blink_events[4] = 4'd0;
    AutoBlinkLed dut;

    dut.run_en = en_r;

    // 子回路の func_out blinked が発火するたびに反転回数をカウント
    func dut.blinked {
        blink_events := blink_events + 4'd1;
        _display("event #%d -> led=%b", blink_events + 4'd1, dut.led);
    }

    _init {
        seq {
            // 2クロックごとに反転（period = 1: timer_r が 0 -> 1 で反転）に設定して自動点滅開始
            { dut.set_period(4'd1); en_r := 1'b1; }
            _delay(8);
            _display("total blinks=%d current led=%b", blink_events, dut.led);
            _finish;
        }
    }
}
```
:::

<StudioLink target="ch02-auto-blink" title="第2章-A: 自動点滅タイマ (AutoBlinkLed) の動作フロー図・ブロック図" top="AutoBlinkLed" autorun="diagram" />

<StudioLink target="ch02-auto-blink" title="第2章-B: 自動点滅タイマ (AutoBlinkLed) の4値波形シミュレーション" top="AutoBlinkLed" autorun="sim" label="▶ Web Studio で自動点滅の波形を実行" />

## 4. 動作フロー図と波形の読み方

1. **動作フロー図（`ACTIVITY`）とブロック図（`BLOCK`）**：既定の **ACTIVITY** では「周期レジスタ更新」「タイマ＆LED更新」「`blinked` 通知」の3レーンが毎クロック並列に評価される様子が確認できます。図上部の **BLOCK** に切り替えると、通常のデータピン（`new_period`, `run_en`, `led`）が**実線**、制御端子（`clear`, `set_period`, `blinked`）が**破線**で区別されます。
2. **テストベンチの自動分離**：`declare TbAutoBlinkLed simulation {}` を付けたモジュールはシミュレーション専用となり、`nsx build` で論理合成用 SystemVerilog を生成する際には自動的に除外されます。

次章では、ボタンを押すたびに **「消灯 → 低速点滅 → 高速点滅 → 常時点灯」** とモードが切り替わるステートマシン（FSM）へと Lチカを進化させます。
