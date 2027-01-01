<!-- SPDX-License-Identifier: Apache-2.0 -->
# 第0章：はじめての NSX（Hello World）

NSX の世界へようこそ！この章では、複雑な回路に入る前に、**まずは5秒で最初のコードを動かす「Hello World」** と、ハードウェア設計の定番である **「Lチカ（LED の点滅回路）」** を通じて、NSX の基本の書き方とツールの使い方を体験します。

インストール前でも、各コード下の **「▶ Web Studio で...」** ボタンを押すだけでブラウザ上でそのまま実行できます。

## 1. 最小の Hello World（コンソール出力）

まずはソフトウェアと同じように、画面に `"Hello, NSX World!"` と表示して終了する最小のプログラムを動かしてみましょう。

テストや画面表示を行うモジュールには `simulation` を付け、開始時に1回走る `_init` と、1クロックずつ順番に進む `seq` の中に表示命令 `_display(...)` と終了命令 `_finish;` を書きます。

<!-- nsx-doc-test: group=ch00-hello path=tests/hello.nsx top=HelloWorld -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare HelloWorld simulation {}

module HelloWorld {
    _init {
        seq {
            _display("Hello, NSX World!");
            _finish;
        }
    }
}
```

<StudioLink target="ch00-hello" title="第0章-A: 最小の Hello, NSX World!" top="HelloWorld" autorun="sim" label="▶ Web Studio で Hello World を実行" />

Web Studio が開くと自動的にシミュレーションが走り、画面下部のコンソールに `Hello, NSX World!` と `PASSED` が表示されます。

## 2. ハードウェアの Hello World（Lチカ回路：`BlinkLed`）

ハードウェア記述言語（HDL）における本当の Hello World は、1ビットの LED を ON / OFF させる **「Lチカ（LED 点滅回路）」** です。

ソフトウェアが「上から1行ずつ順番に実行される命令列」を作るのに対し、NSX では **「1つの基準クロックに合わせて毎サイクル一斉に動く回路部品」** を記述します。最小の回路 `BlinkLed` で、NSX の4つの基本要素を見てみましょう。

<!-- nsx-doc-test: group=ch00-blink path=src/BlinkLed.nsx top=BlinkLed verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare BlinkLed {
    output led;
    func_in toggle();
}

module BlinkLed {
    reg led_r = 1'b0;

    led = led_r;

    func toggle {
        led_r := ~led_r;
    }
}
```

- **`declare` と `module`**：`declare` は外から見える入出力ピンと操作端子（インターフェース）、`module` は回路の中身です。クロックとリセットの配線はコンパイラが自動生成するため書く必要はありません。
- **`reg led_r = 1'b0;`**：値を覚えておく1ビットの記憶素子（レジスタ）です。リセット時は `0`（消灯）から始まります。
- **`led = led_r;`（組み合わせ接続 `=`）**：レジスタの値を常時そのまま出力ピン `led` に流します。
- **`func_in toggle()` と `:=`（レジスタ更新）**：外から操作端子 `toggle()` が呼ばれたサイクルに、次のクロック立ち上がりで値を反転（`~led_r`：`0 → 1` または `1 → 0`）するよう予約します。呼ばれないサイクルでは今の値を自動で保持します。

### テストベンチで動かして「図・波形・証明」を見る

`BlinkLed` の `toggle()` を3回呼び出して、LED が `0 → 1 → 0 → 1` と切り替わる様子を確かめるテストベンチ `TbBlinkLed` を添えて実行してみましょう。

::: details 同梱テストベンチ（tests/TbBlinkLed.nsx）
<!-- nsx-doc-test: group=ch00-blink path=tests/TbBlinkLed.nsx -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare TbBlinkLed simulation {}

module TbBlinkLed {
    BlinkLed dut;

    _init {
        seq {
            _display("init: led=%b", dut.led);
            dut.toggle();
            _display("toggle 1 -> led=%b", dut.led);
            dut.toggle();
            _display("toggle 2 -> led=%b", dut.led);
            dut.toggle();
            _display("toggle 3 -> led=%b", dut.led);
            _finish;
        }
    }
}
```
:::

<StudioLink target="ch00-blink" title="第0章-B: Lチカ回路 (BlinkLed) の動作フロー図" top="BlinkLed" autorun="diagram" label="▶ Web Studio で動作フロー図を見る" />

<StudioLink target="ch00-blink" title="第0章-C: Lチカ回路 (BlinkLed) の波形シミュレーション" top="BlinkLed" autorun="sim" label="▶ Web Studio で LED 点滅波形を実行" />

Web Studio で開いたら、ぜひ次の3つも試してみてください：

1. **動作フロー図（ACTIVITY）**：`always (= comb)` の `led = led_r` と、`func toggle` の `led_r := ~led_r` が横バーから並列に分かれて表示されます。箱をクリックすると左のコード行がハイライトされます。
2. **形式検証 (SMT)**：上部の **「証明」** にチェックを入れて **「形式検証 (SMT)」** を押すと、テストベンチなしでも二重書き込み等のバグが一切起きないことが数学的に証明（`PROVED`）されます。
3. **SystemVerilog (-O0)**：右上のタブを **「SystemVerilog (-O0)」** に切り替えると、`BlinkLed` から生成された標準的な SystemVerilog コードをリアルタイムに確認できます。

## 3. ローカルの `nsx` コマンドで動かす場合

PC に `nsx` をインストール済みの方は、ターミナルから以下の5コマンドでプロジェクト作成から形式証明・テスト・SystemVerilog 生成までを一通り実行できます：

```sh
# 1. 新規プロジェクトを作成
nsx new blink_led
cd blink_led

# 2. src/main.nsx を上の BlinkLed に書き換えて構文・意味検査と静的 Lint を実行
nsx check
nsx lint --deny-warnings

# 3. テストベンチ不要の SMT 安全性証明を実行
nsx verify --prove --top BlinkLed

# 4. 論理合成用の SystemVerilog を target/blink_led.sv に出力
nsx build
```

NSX の動かし方がつかめたところで、次章（第1章）からはこの **1ビットの Lチカ回路を少しずつ機能拡張** しながら、複数 LED の点灯パターン制御（組み合わせ回路と `alt` / `any`）、自動点滅タイマ、モード切替ステートマシン、発光シーケンス再生、SMT 形式検証、標準ライブラリ連携まで順番に育てていきましょう！
