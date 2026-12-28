<!-- SPDX-License-Identifier: Apache-2.0 -->
# 第6章：標準ライブラリ連携（`SyncFifo` + `UartTx`）

NSX 1.0 には、すべて `nsx lint --deny-warnings` と `nsx verify --prove`（k-帰納法による非有界安全性証明）を通過した標準コア IP ライブラリ **`nsx-std 1.0`（`stdlib/`）** が同梱されています。本章では、`nsx_std_fifo` の同期 FIFO（`SyncFifo`）と `nsx_std_io` の 8N1 シリアル送信器（`UartTx`）を組み合わせて、バースト書き込みを受け付けるバッファ付き UART トランスミッタを構築します。

## 1. `nsx.toml` での標準パッケージ参照

ローカルプロジェクトから `stdlib/` を利用する場合は、プロジェクト直下に `stdlib/`（使用するパッケージ群、またはシンボリックリンク）を配置した以下のディレクトリ構成を前提として、`nsx.toml` の `[dependencies]` テーブルと `#include` パスを揃えます（`CLI-1.1-008`、`CLI-1.1-009`）。

```text
buffered_uart/
├── nsx.toml
├── stdlib/
│   ├── fifo/
│   └── io/
├── src/
│   └── BufferedUartTx.nsx
└── tests/
    └── tb_buffered_uart.nsx
```

```toml
[package]
name = "buffered_uart"
version = "0.1.0"
edition = "1.0"

[build]
sources = ["src/BufferedUartTx.nsx"]
top = "BufferedUartTx"

[test]
sources = ["tests/tb_buffered_uart.nsx"]

[dependencies]
nsx_std_fifo = { path = "stdlib/fifo" }
nsx_std_io = { path = "stdlib/io" }
```

## 2. `SyncFifo` と `UartTx` の接続設計

組み合わせる2つの標準モジュールのインターフェースは次のとおりです（詳細は[標準コア IP ライブラリ リファレンス](../reference/stdlib.md)を参照）：

- **`SyncFifo(DATA_W = 8, ADDR_W = 2)`**：深さ `1 << ADDR_W = 4` 語の First-Word-Fall-Through（FWFT / Show-ahead）同期 FIFO。`empty == 0` のサイクルには先頭データがすでに `rdata` に現れており、`deq == 1` でポップされます。
- **`UartTx(CLKS_PER_BIT = 2, DIV_W = 4)`**：アイドル High・スタート1ビット・LSBファースト8データビット・ストップ1ビットの 8N1 送信器。`busy == 0` のサイクルに `start == 1` と `tx_data` を与えると送信を開始します。

FWFT 方式の `SyncFifo` であるため、**`~tx_q.empty & ~phy.busy` が成立した同じサイクルに `tx_q.deq` と `phy.start` を同時に `1` に駆動するだけ**で、余分な中継レジスタなしにゼロレイテンシで FIFO から UART PHY へ1バイトを引き渡せます。

<!-- nsx-doc-test: group=ch06-uart path=src/BufferedUartTx.nsx stdlib=fifo,io top=BufferedUartTx verify-prove -->
```nsx [src/BufferedUartTx.nsx]
// SPDX-License-Identifier: Apache-2.0
#include "../stdlib/fifo/include/fifo.nsxh"
#include "../stdlib/io/include/io.nsxh"

declare BufferedUartTx {
    input push;
    input push_data[8];
    output tx;
    output fifo_full, fifo_empty, tx_busy, byte_done;
    output queued_count[3];
}

module BufferedUartTx {
    wire launch_byte;
    SyncFifo tx_q(DATA_W = 8, ADDR_W = 2);
    UartTx phy(CLKS_PER_BIT = 2, DIV_W = 4);

    // FIFO にデータがあり、かつ UART PHY が待機中なら即座に1バイト送出＆デキュー
    launch_byte = ~tx_q.empty & ~phy.busy;

    tx_q.enq = push;
    tx_q.deq = launch_byte;
    tx_q.wdata = push_data;

    phy.start = launch_byte;
    phy.tx_data = tx_q.rdata;

    tx = phy.tx;
    fifo_full = tx_q.full;
    fifo_empty = tx_q.empty;
    tx_busy = phy.busy;
    byte_done = phy.done;
    queued_count = tx_q.count;
}
```

## 3. シミュレーション用テストベンチ

続いて、2バイト（`'N' = 8'h4E`、`'X' = 8'h58`）を連続バースト投入し、FIFO から UART へ自動送出されて両フレームの `byte_done` が完了するまでを検証する `simulation` テストベンチを記述します。

<!-- nsx-doc-test: group=ch06-uart path=tests/tb_buffered_uart.nsx -->
```nsx [tests/tb_buffered_uart.nsx]
// SPDX-License-Identifier: Apache-2.0
declare TbBufferedUartTx simulation {}

module TbBufferedUartTx {
    reg push_r = 1'b0;
    reg data_r[8] = 8'h00;
    reg done_frames[2] = 2'd0;
    BufferedUartTx dut;

    dut.push = push_r;
    dut.push_data = data_r;

    if (dut.byte_done) {
        done_frames := done_frames + 2'd1;
    }

    _init {
        seq {
            // 2サイクル連続で 'N' (0x4E) と 'X' (0x58) を FIFO にバースト書き込み
            { push_r := 1'b1; data_r := 8'h4E; }
            { push_r := 1'b1; data_r := 8'h58; }
            { push_r := 1'b0; data_r := 8'h00; }
            // 2フレーム分の 8N1 シリアル送信完了（約 2 * (10 * 2 + 1) = 42 サイクル）を待機
            _delay(50);
            _display(
                "done_frames=%d fifo_empty=%d tx=%d",
                done_frames,
                dut.fifo_empty,
                dut.tx
            );
            if ((done_frames == 2'd2) & dut.fifo_empty) {
                _finish;
            } else {
                _stop;
            }
        }
    }
}
```

## 4. Web Studio でマルチファイル標準 IP プロジェクトを実行する

以下の Web Studio リンクには、`stdlib/fifo`（`fifo.nsxh` / `fifo.nsx`）と `stdlib/io`（`io.nsxh` / `io.nsx`）の実コードを含む全ファイルがバンドルされており、クリック一つでブラウザ上での階層ブロック図確認・k-帰納法 SMT 検証・シリアル波形シミュレーションを実行できます。

<StudioLink target="ch06-uart" exclude-tests="true" title="第6章-A: BufferedUartTx + SyncFifo + UartTx の階層 SMT 形式検証" top="BufferedUartTx" active-file="src/BufferedUartTx.nsx" autorun="verify" expect-verify="PROVED" label="▶ Web Studio で階層全体の SMT 検証を実行" />

<StudioLink target="ch06-uart" title="第6章-B: BufferedUartTx の2バイト連続送信シミュレーション波形" top="TbBufferedUartTx" active-file="src/BufferedUartTx.nsx" autorun="sim" label="▶ Web Studio で UART シリアル送信波形を確認" />

以上で全6章の段階的チュートリアルは完了です。続いて、[デザインパターン集](../patterns/ready-valid-pipelines.md)で実践的なパイプライン・競合フリー設計・構造体階層の定石を確認しましょう。
