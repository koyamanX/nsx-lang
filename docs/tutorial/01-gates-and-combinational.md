<!-- SPDX-License-Identifier: Apache-2.0 -->
# 第1章：組み合わせ回路と `alt` / `any`（スイッチ操作と複数 LED パターン）

第0章では、1ビットの LED を反転させる最小の Lチカ `BlinkLed` を動かしました。ここからは、この LED 回路を少しずつ実用的な **LED コントローラ** へと育てていきます。

第1章では、LED を4個（4ビット）に増やし、つまみやスイッチの入力に応じて即座に点灯パターンを変える **組み合わせ回路（`wire` と `=`）** と、ハードウェアの条件分岐を安全に書くための **`alt`（優先選択）**・**`any`（並列選択）** を学びます。

## 1. 複数ビットの端子と組み合わせ回路（LED レベルメータ）

NSX のモジュールは次の2つに分けて記述します：

1. **`declare M { ... }`（外部インターフェース）**：入出力ピン（`input`、`output`）や制御端子（`func_in`、`func_out`）を宣言します。ピンのビット幅は `[4]` のように指定し、省略すると **1ビット** になります。
2. **`module M { ... }`（内部実装）**：内部配線 `wire` やレジスタ `reg` を先頭で宣言し、その後に動作を書きます。

まずは、2ビットの明るさレベル `level[2]`（0〜3）とブーストスイッチ `boost`（+1）を受け取り、4個の LED バー `led_bar[4]` を段階的に点灯させる `LedLevelBar` を作ってみましょう。

<!-- nsx-doc-test: group=ch01-led-level path=src/LedLevelBar.nsx top=LedLevelBar verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare LedLevelBar {
    input level[2];
    input boost;
    output led_bar[4];
    output max_alert;
}

module LedLevelBar {
    wire total[3];

    // 明示幅変換 3'(...) で3ビットに揃えて足し算し、桁上がりを保持する
    total = 3'(level) + 3'(boost);
    max_alert = (total >= 3'd3);

    // 条件式 if (...) ... else ... でレベルに応じた LED バーを点灯
    led_bar =
        if (total == 3'd0) 4'b0000
        else if (total == 3'd1) 4'b0001
        else if (total == 3'd2) 4'b0011
        else if (total == 3'd3) 4'b0111
        else 4'b1111;
}
```

::: details 同梱テストベンチ（tests/TbLedLevelBar.nsx）
<!-- nsx-doc-test: group=ch01-led-level path=tests/TbLedLevelBar.nsx -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare TbLedLevelBar simulation {}

module TbLedLevelBar {
    reg lv_r[2] = 2'd0;
    reg bst_r = 1'b0;
    LedLevelBar dut;

    dut.level = lv_r;
    dut.boost = bst_r;

    _init {
        seq {
            { lv_r := 2'd0; bst_r := 1'b0; }
            { _display("lv=0 boost=0 -> bar=%b alert=%b", dut.led_bar, dut.max_alert); lv_r := 2'd1; bst_r := 1'b1; }
            { _display("lv=1 boost=1 -> bar=%b alert=%b", dut.led_bar, dut.max_alert); lv_r := 2'd3; bst_r := 1'b1; }
            _delay(1);
            _display("lv=3 boost=1 -> bar=%b alert=%b", dut.led_bar, dut.max_alert);
            _finish;
        }
    }
}
```
:::

<StudioLink target="ch01-led-level" title="第1章-A: 4ビット LED レベルメータ (LedLevelBar)" top="LedLevelBar" autorun="diagram" />

### ビット幅と組み合わせ接続 `=` のポイント

- **組み合わせ接続 `dst = expr;`** は、クロックを待たずに入力が変わった同じサイクル中に即座に計算結果を流します。
- **数値リテラル**は `4'b0011`（2進）・`8'hFF`（16進）・`3'd3`（10進）のように「ビット幅 + 基数 + 値」で明快に書けます（`0b0011` や `0xFF` 形式も利用可能）。
- **内部配線 `wire`** は値を記憶しない信号線です。どの条件でも値が決まらないサイクルがあると不定値（`X`）になるため、出力ピンは `else` まで含めて常に駆動するのが基本です。

## 2. 優先選択 `alt` と並列選択 `any`

LED コントローラに複数のスイッチが付くと、「もし2つのスイッチが同時に押されたらどうするか？」を決める必要があります。NSX には意図を明確に区別できる2つの分岐構文があります：

| 構文 | 名称 | 複数条件が同時に真のときの動作 | LED 制御での使いどころ |
| --- | --- | --- | --- |
| `alt { c1: A c2: B else: C }` | **優先選択** | 上から順に評価し、**最初に成立した1つだけ**を実行 | 「非常消灯スイッチ」を「全点灯テスト」より優先して単一の LED バスを決める |
| `any { c1: A c2: B else: C }` | **並列選択** | 成立した**すべての枝を同時に**実行 | 独立したステータス LED 群の並列デコード、排他条件でのワンホット選択 |

> [!IMPORTANT]
> `any` で複数の条件が同時に成立し、同じ `wire` や `output` に別々の値を流そうとすると多重駆動競合（`V6005`）になります。1つの出力先を優先順位付きで切り替えるときは `alt` を使います。

### `alt` による優先スイッチ付き LED コントローラ

以下の `LedPriorityCtrl` は、通常パターン `pattern[4]` に対して「強制消灯 `force_off`」「全点灯ランプテスト `lamp_test`」「白黒反転 `invert`」の3スイッチを `alt` で優先順位付けした回路です。

<!-- nsx-doc-test: group=ch01-led-alt path=src/LedPriorityCtrl.nsx top=LedPriorityCtrl verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare LedPriorityCtrl {
    input pattern[4];
    input force_off, lamp_test, invert;
    output leds[4];
    output any_lit, all_lit;
}

module LedPriorityCtrl {
    wire active_leds[4];

    // alt（優先選択）：force_off と lamp_test が同時に押されても force_off が必ず優先される
    alt {
        force_off : active_leds = 4'b0000;
        lamp_test : active_leds = 4'b1111;
        invert : active_leds = ~pattern;
        else : active_leds = pattern;
    }

    leds = active_leds;

    // リダクション演算：1つでも点灯していれば any_lit=1、全点灯なら all_lit=1
    any_lit = |active_leds;
    all_lit = &active_leds;
}
```

::: details 同梱テストベンチ（tests/TbLedPriorityCtrl.nsx）
<!-- nsx-doc-test: group=ch01-led-alt path=tests/TbLedPriorityCtrl.nsx -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare TbLedPriorityCtrl simulation {}

module TbLedPriorityCtrl {
    reg off_r = 1'b0;
    reg test_r = 1'b0;
    reg inv_r = 1'b0;
    LedPriorityCtrl dut;

    dut.pattern = 4'b1010;
    dut.force_off = off_r;
    dut.lamp_test = test_r;
    dut.invert = inv_r;

    _init {
        seq {
            { off_r := 1'b0; test_r := 1'b0; inv_r := 1'b0; }
            { _display("NORMAL -> leds=%b any=%b all=%b", dut.leds, dut.any_lit, dut.all_lit); inv_r := 1'b1; }
            { _display("INVERT -> leds=%b any=%b all=%b", dut.leds, dut.any_lit, dut.all_lit); test_r := 1'b1; }
            { _display("LAMP_TEST -> leds=%b any=%b all=%b", dut.leds, dut.any_lit, dut.all_lit); off_r := 1'b1; }
            _delay(1);
            _display("FORCE_OFF+TEST -> leds=%b any=%b all=%b", dut.leds, dut.any_lit, dut.all_lit);
            _finish;
        }
    }
}
```
:::

<StudioLink target="ch01-led-alt" title="第1章-B: alt 優先スイッチ付き LED パターン制御 (LedPriorityCtrl)" top="LedPriorityCtrl" autorun="diagram" />

Web Studio の動作フロー図（**ACTIVITY**）を見ると、`force_off ?` → `No` → `lamp_test ?` → `No` → `invert ?` と上から下へひし形が連なる優先チェーンとして可視化されます。

### `any` によるステータス LED デコーダ

一方、互いに重ならない条件や独立したインジケータ LED を並列に判定するときは `any` が適しています。以下の `LedStatusDecoder` では、動作中（緑 LED）・エラー（赤 LED）・待機中（黄 LED）を並列にデコードします。

<!-- nsx-doc-test: group=ch01-led-any path=src/LedStatusDecoder.nsx top=LedStatusDecoder verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare LedStatusDecoder {
    input pwr_ok;
    input mode_code[2];
    output led_run, led_err, led_standby;
}

module LedStatusDecoder {
    wire is_run, is_err;

    is_run = pwr_ok & (mode_code == 2'b01);
    is_err = pwr_ok & (mode_code == 2'b10);

    led_run = if (is_run) 1'b1 else 1'b0;
    led_err = if (is_err) 1'b1 else 1'b0;

    any {
        is_run : led_standby = 1'b0;
        is_err : led_standby = 1'b0;
        else : led_standby = 1'b1;
    }
}
```

::: details 同梱テストベンチ（tests/TbLedStatusDecoder.nsx）
<!-- nsx-doc-test: group=ch01-led-any path=tests/TbLedStatusDecoder.nsx -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare TbLedStatusDecoder simulation {}

module TbLedStatusDecoder {
    reg pwr_r = 1'b0;
    reg code_r[2] = 2'b00;
    LedStatusDecoder dut;

    dut.pwr_ok = pwr_r;
    dut.mode_code = code_r;

    _init {
        seq {
            { pwr_r := 1'b1; code_r := 2'b01; }
            { _display("RUN -> standby=%b run=%b err=%b", dut.led_standby, dut.led_run, dut.led_err); pwr_r := 1'b1; code_r := 2'b10; }
            { _display("ERR -> standby=%b run=%b err=%b", dut.led_standby, dut.led_run, dut.led_err); pwr_r := 1'b0; code_r := 2'b00; }
            _delay(1);
            _display("OFF -> standby=%b run=%b err=%b", dut.led_standby, dut.led_run, dut.led_err);
            _finish;
        }
    }
}
```
:::

<StudioLink target="ch01-led-any" title="第1章-C: any 並列選択によるステータス LED デコーダ" top="LedStatusDecoder" autorun="diagram" />

Web Studio で `LedStatusDecoder` の動作フロー図を開くと、`alt` の縦チェーンとは対照的に、横の並列バー（`══ any`）から各条件が横並びで一斉に分岐する様子が確認できます。

次章では、クロックを数えるタイマレジスタ `reg` と制御端子 `func_in` / `func_out` を使って、指定した間隔で**自動的に点滅し続けるタイマ付き Lチカ**へ拡張します。
