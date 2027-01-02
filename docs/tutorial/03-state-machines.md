<!-- SPDX-License-Identifier: Apache-2.0 -->
# 第3章：状態機械（FSM）と波形可視化（LED 点灯モード切替）

懐中電灯やスマート家電の LED インジケータでは、ボタンを1回押すごとに **「消灯（OFF）→ 低速点滅（SLOW）→ 高速点滅（FAST）→ 常時点灯（SOLID）→ 消灯…」** のように動作モードが順番に切り替わります。

このような「今どのモード（状態）にいるかによって動きが変わり、条件に応じて次のモードへ移る回路」は、NSX の状態機械構文（`state_name`、`first_state`、`state`、`goto`）で驚くほどすっきりと安全に記述できます。

## 1. FSM の4つのキーワード

- **`state_name MODE_OFF, MODE_SLOW, MODE_FAST, MODE_SOLID;`**  
  回路が取り得る状態（モード）の名前を宣言します。
- **`first_state MODE_OFF;`**  
  リセット直後の初期状態を指定します（省略時は最初の状態名になります）。
- **`state MODE_SLOW { ... }`**  
  現在の状態が `MODE_SLOW` のサイクルにだけ実行される動作を書きます。
- **`goto MODE_FAST;`**  
  次のクロック立ち上がりで状態を `MODE_FAST` に遷移させます。`goto` が実行されないサイクルでは今の状態を維持します。

> [!TIP]
> `nsx lint` の静的検査（`W5004`）は、初期状態から絶対に到達できない状態や、一度入ると他へ遷移する `goto` が1つもない行き止まり状態を自動検出してくれます。最終モード（`MODE_SOLID`）からも `goto MODE_OFF;` で先頭へ戻す循環設計にしましょう。

## 2. 4モード切替 LED コントローラ `LedModeFsm`

ボタン入力 `mode_btn` が `1` になるたびに、4つの点灯モードを順番に巡回する `LedModeFsm` を実装してみましょう。

<!-- nsx-doc-test: group=ch03-led-fsm path=src/LedModeFsm.nsx top=LedModeFsm verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare LedModeFsm {
    input mode_btn;
    output led;
    output active;
}

module LedModeFsm {
    reg div_cnt[2] = 2'd0;
    reg led_r = 1'b0;
    reg active_r = 1'b0;
    state_name MODE_OFF, MODE_SLOW, MODE_FAST, MODE_SOLID;
    first_state MODE_OFF;

    // モード0：消灯待機
    state MODE_OFF {
        div_cnt := 2'd0;
        if (mode_btn) {
            led_r := 1'b1;
            active_r := 1'b1;
            goto MODE_SLOW;
        } else {
            led_r := 1'b0;
            active_r := 1'b0;
        }
    }

    // モード1：低速点滅（2クロックごとに反転）
    state MODE_SLOW {
        if (mode_btn) {
            div_cnt := 2'd0;
            led_r := 1'b1;
            goto MODE_FAST;
        } else if (div_cnt == 2'd1) {
            div_cnt := 2'd0;
            led_r := ~led_r;
        } else {
            div_cnt := div_cnt + 2'd1;
        }
    }

    // モード2：高速点滅（毎クロック反転）
    state MODE_FAST {
        if (mode_btn) {
            led_r := 1'b1;
            goto MODE_SOLID;
        } else {
            led_r := ~led_r;
        }
    }

    // モード3：常時点灯
    state MODE_SOLID {
        if (mode_btn) {
            led_r := 1'b0;
            active_r := 1'b0;
            goto MODE_OFF;
        } else {
            led_r := 1'b1;
        }
    }

    led = led_r;
    active = active_r;
}
```

::: details 同梱テストベンチ（tests/TbLedModeFsm.nsx）
<!-- nsx-doc-test: group=ch03-led-fsm path=tests/TbLedModeFsm.nsx -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare TbLedModeFsm simulation {}

module TbLedModeFsm {
    reg btn_r = 1'b0;
    LedModeFsm dut;

    dut.mode_btn = btn_r;

    _init {
        seq {
            // 1. ボタン押下 -> MODE_SLOW（低速点滅を4サイクル観察）
            { btn_r := 1'b1; }
            { btn_r := 1'b0; }
            _delay(4);
            _display("SLOW mode: active=%b led=%b", dut.active, dut.led);

            // 2. ボタン押下 -> MODE_FAST（高速点滅を3サイクル観察）
            { btn_r := 1'b1; }
            { btn_r := 1'b0; }
            _delay(3);
            _display("FAST mode: active=%b led=%b", dut.active, dut.led);

            // 3. ボタン押下 -> MODE_SOLID（常時点灯を2サイクル観察）
            { btn_r := 1'b1; }
            { btn_r := 1'b0; }
            _delay(2);
            _display("SOLID mode: active=%b led=%b", dut.active, dut.led);

            // 4. ボタン押下 -> MODE_OFF（消灯へ戻る）
            { btn_r := 1'b1; }
            { btn_r := 1'b0; }
            _delay(1);
            _display("OFF mode: active=%b led=%b", dut.active, dut.led);
            _finish;
        }
    }
}
```
:::

<StudioLink target="ch03-led-fsm" title="第3章-A: 4モード切替 LED (LedModeFsm) の動作フロー図・状態遷移図" top="LedModeFsm" autorun="diagram" />

<StudioLink target="ch03-led-fsm" title="第3章-B: 4モード切替 LED (LedModeFsm) の状態ラベル付き波形" top="LedModeFsm" autorun="sim" label="▶ Web Studio でモード遷移と点滅波形を表示" />

## 3. FSM 状態遷移図とシンボリック状態名波形の連動

Web Studio で上のプロジェクトを開くと、FSM ならではの可視化が働きます：

1. **ACTIVITY と FSM の2種類の図**：既定の **ACTIVITY** では4つの `state` 内部の分岐ロジックが並び、図上部の **FSM** ボタンを押すと `MODE_OFF` → `MODE_SLOW` → `MODE_FAST` → `MODE_SOLID` → `MODE_OFF` のきれいな状態遷移図に切り替わります。状態ノードをクリックすると該当の `state` 行へ即座にジャンプします。
2. **状態名がそのまま読める波形**：波形画面の `FSM` 行には、`0, 1, 2, 3` のような生の数値ではなく **`MODE_OFF` → `MODE_SLOW` → `MODE_FAST` → `MODE_SOLID`** と状態名が直接表示され、その下の `led` 信号の点滅速度が変わる様子と一目で照らし合わせられます。

次章では、「トリガが来たら『パッ・パッ・ピーッ』のような決まった発光パターンを1ステップずつ再生して自動停止する」回路を、手続き（`proc`）と逐次動作（`seq`）で記述します。
