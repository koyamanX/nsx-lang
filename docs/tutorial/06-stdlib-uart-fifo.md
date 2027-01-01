<!-- SPDX-License-Identifier: Apache-2.0 -->
# 第6章：標準ライブラリ連携（コマンドキュー＆UART 通知付き LED コントローラ）

「Lチカを育てる」チュートリアルの最終章では、これまで1つのモジュール内で作ってきた LED 回路を **階層設計**（複数モジュールの接続）へと広げます。

NSX 1.0 には、すべて `nsx lint --deny-warnings` と `nsx verify --prove`（安全性証明）を通過した標準コア IP ライブラリ **`nsx-std 1.0`（`stdlib/`）** が同梱されています。ここでは標準の同期 FIFO **`SyncFifo`** とシリアル送信器 **`UartTx`** を組み合わせて、**「ホストから連続で送られてくる点灯パターンコマンドを FIFO に蓄え、4ビット LED を更新しながら適用結果を UART でシリアル通知する `SmartLedController`」** を構築します。

## 1. `nsx.toml` での標準パッケージ参照

ローカルプロジェクトから `stdlib/` を使う場合は、`nsx.toml` の `[dependencies]` に使用する標準パッケージを指定し、`#include` でヘッダファイル（`.nsxh`）を読み込みます。

```text
smart_led/
├── nsx.toml
├── stdlib/
│   ├── fifo/
│   └── io/
├── src/
│   └── SmartLedController.nsx
└── tests/
    └── tb_smart_led.nsx
```

```toml
[package]
name = "smart_led"
version = "0.1.0"
edition = "1.0"

[build]
sources = ["src/SmartLedController.nsx"]
top = "SmartLedController"

[test]
sources = ["tests/tb_smart_led.nsx"]

[dependencies]
nsx_std_fifo = { path = "stdlib/fifo" }
nsx_std_io = { path = "stdlib/io" }
```

## 2. `SyncFifo` と `UartTx` を使ったスマート LED コントローラ

接続する2つの標準部品の役割は次のとおりです（一覧は[標準ライブラリ](../stdlib/index.md)を参照）：

- **`SyncFifo(DATA_W = 8, ADDR_W = 2)`**：最大4件の8ビットコマンドを蓄える First-Word-Fall-Through（先頭データ常時出力）方式の同期 FIFO です。`empty == 0` なら先頭コマンドがすでに `rdata` に出ており、`deq = 1` で取り出せます。
- **`UartTx(CLKS_PER_BIT = 2, DIV_W = 4)`**：8N1 形式の UART シリアル送信器です。待機中（`busy == 0`）に `start = 1` と `tx_data` を与えると1バイトずつシリアル送信します。

`~cmd_q.empty & ~status_tx.busy`（キューにコマンドがあり、かつ UART が送信待機中）が成立したサイクルに、**① FIFO からコマンドを取り出し、② 下位4ビットで `leds_r` を更新し、③ 同時に UART で適用完了ログ文字を送出** します。

<!-- nsx-doc-test: group=ch06-smart-led path=src/SmartLedController.nsx stdlib=fifo,io top=SmartLedController verify-prove -->
```nsx [src/SmartLedController.nsx]
// SPDX-License-Identifier: Apache-2.0
#include "../stdlib/fifo/include/fifo.nsxh"
#include "../stdlib/io/include/io.nsxh"

declare SmartLedController {
    input cmd_push;
    input cmd_byte[8];
    output leds[4];
    output uart_tx;
    output fifo_full, fifo_empty, tx_busy, ack_done;
    output queued_count[3];
}

module SmartLedController {
    reg leds_r[4] = 4'b0000;
    wire apply_cmd;
    SyncFifo cmd_q(DATA_W = 8, ADDR_W = 2);
    UartTx status_tx(CLKS_PER_BIT = 2, DIV_W = 4);

    // キューにコマンドがあり、UART 送信器が空いていれば即座に次の点灯コマンドを適用
    apply_cmd = ~cmd_q.empty & ~status_tx.busy;

    if (apply_cmd) {
        leds_r := cmd_q.rdata[3:0];
    }

    cmd_q.enq = cmd_push;
    cmd_q.deq = apply_cmd;
    cmd_q.wdata = cmd_byte;

    status_tx.start = apply_cmd;
    status_tx.tx_data = cmd_q.rdata;

    leds = leds_r;
    uart_tx = status_tx.tx;
    fifo_full = cmd_q.full;
    fifo_empty = cmd_q.empty;
    tx_busy = status_tx.busy;
    ack_done = status_tx.done;
    queued_count = cmd_q.count;
}
```

## 3. 連続コマンド投入テストベンチ

2つの点灯コマンド（`'A' = 8'h41` → 下位4ビット `0001` 点灯、続いて `'F' = 8'h46` → 下位4ビット `0110` 点灯）を2クロック連続でバースト送信し、LED パターンが順番に切り替わりながら2フレーム分の UART シリアル応答が完了するまでをシミュレーションします。

::: details 同梱テストベンチ（tests/tb_smart_led.nsx）
<!-- nsx-doc-test: group=ch06-smart-led path=tests/tb_smart_led.nsx -->
```nsx [tests/tb_smart_led.nsx]
// SPDX-License-Identifier: Apache-2.0
declare TbSmartLedController simulation {}

module TbSmartLedController {
    reg push_r = 1'b0;
    reg cmd_r[8] = 8'h00;
    reg ack_cnt[2] = 2'd0;
    SmartLedController dut;

    dut.cmd_push = push_r;
    dut.cmd_byte = cmd_r;

    if (dut.ack_done) {
        ack_cnt := ack_cnt + 2'd1;
        _display("UART ack #%d done -> leds=%b", ack_cnt + 2'd1, dut.leds);
    }

    _init {
        seq {
            // 2サイクル連続で 'A' (0x41 -> LED 0001) と 'F' (0x46 -> LED 0110) をバースト投入
            { push_r := 1'b1; cmd_r := 8'h41; }
            { push_r := 1'b1; cmd_r := 8'h46; }
            { push_r := 1'b0; cmd_r := 8'h00; }
            // 2フレーム分の 8N1 UART シリアル送信完了まで待機
            _delay(50);
            _display(
                "final leds=%b ack_cnt=%d fifo_empty=%b",
                dut.leds,
                ack_cnt,
                dut.fifo_empty
            );
            if ((ack_cnt == 2'd2) & dut.fifo_empty & (dut.leds == 4'b0110)) {
                _finish;
            } else {
                _stop;
            }
        }
    }
}
```
:::

## 4. Web Studio で階層ブロック図・SMT 証明・UART 波形を確認する

以下のリンクには `stdlib/fifo` と `stdlib/io` の全ファイルが同梱されています。Web Studio を開いて図上部の **BLOCK** ボタンを押すと、親モジュール内部で `cmd_q : SyncFifo` から `status_tx : UartTx` へ信号がつながる**階層ブロック図**も確認できます。

<StudioLink target="ch06-smart-led" title="第6章-A: SmartLedController + SyncFifo + UartTx の階層 SMT 安全性証明" top="SmartLedController" active-file="src/SmartLedController.nsx" autorun="verify" expect-verify="PROVED" label="▶ Web Studio で階層全体の SMT 証明を実行" />

<StudioLink target="ch06-smart-led" title="第6章-B: SmartLedController の LED 切替＆UART シリアル送信波形" top="SmartLedController" active-file="src/SmartLedController.nsx" autorun="sim" label="▶ Web Studio で LED 切替＆UART 波形を確認" />

お疲れさまでした！最小の 1ビット Lチカから出発して、組み合わせ回路・分周タイマ・モード切替 FSM・発光シーケンサ・SMT 形式証明・標準 IP 連携まで、「NSX 基礎」の全7章（第0章〜第6章）が完了です。
