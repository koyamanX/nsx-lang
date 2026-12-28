<!-- SPDX-License-Identifier: Apache-2.0 -->
# 標準コア IP ライブラリ（`nsx-std 1.0`）リファレンス

`stdlib/` ディレクトリには、厳格な NSX 1.0（`edition = "1.0"`）で記述された合成可能コア IP ライブラリ **`nsx-std 1.0`** が収録されています。全5パッケージ・**全9モジュール**はすべて `nsx fmt --check`、`nsx lint --deny-warnings`、`nsx test`、`nsx build`、および Bitwuzla SMT k-帰納法による非有界安全性証明 **`nsx verify --prove`**（`V6001`〜`V6005` 完全証明）を通過しています。

## 1. パッケージ一覧と導入方法

| パッケージディレクトリ | `package.name`（`nsx.toml` キー） | ヘッダ（`include/`） | 提供モジュール（計9個） |
| --- | --- | --- | --- |
| `stdlib/fifo` | `nsx_std_fifo` | `fifo.nsxh` | `SyncFifo` |
| `stdlib/arbiter` | `nsx_std_arbiter` | `arbiter.nsxh` | `FixedArbiter`, `RoundRobinArbiter` |
| `stdlib/sram` | `nsx_std_sram` | `sram.nsxh` | `Sram1RW`, `Sram1R1W` |
| `stdlib/sync` | `nsx_std_sync` | `sync.nsxh` | `Sync2FF`, `Sync2FFBus` |
| `stdlib/io` | `nsx_std_io` | `io.nsxh` | `UartTx`, `UartRx`, `SpiMaster` |

### `nsx.toml` での依存指定

```toml
[dependencies]
nsx_std_fifo = { path = "../stdlib/fifo" }
nsx_std_arbiter = { path = "../stdlib/arbiter" }
nsx_std_sram = { path = "../stdlib/sram" }
nsx_std_sync = { path = "../stdlib/sync" }
nsx_std_io = { path = "../stdlib/io" }
```

`nsx check` / `nsx build` / `nsx verify` / `nsx test` 実行時、依存パッケージの `build.sources` がトポロジカル順で先に解決されるため（`CLI-1.1-009`）、利用側ソースからそのまま `SyncFifo u(DATA_W = 16, ADDR_W = 4);` のようにインスタンス化できます（単体ファイル単位で `nsxc` にかける場合は対応する `.nsxh` を `#include` します）。

> **配布パッケージ同梱パス**：公式配布アーカイブ（`.tar.gz` / `.zip`）、Linux パッケージ（`.deb` / `.rpm`）、および公式 Docker コンテナには `<prefix>/share/nsx/stdlib/<pkg>`（例：`.deb`/`.rpm` では `/usr/share/nsx/stdlib/fifo`、Docker では `/usr/local/share/nsx/stdlib/fifo`）として `stdlib/` 一式が同梱されています。

---

## 2. `nsx_std_fifo`（`stdlib/fifo`）

### `SyncFifo` — Show-Ahead（FWFT）同期 FIFO

<!-- nsx-doc-test: stdlib=fifo top=SyncFifo -->
```nsx
// Header: stdlib/fifo/include/fifo.nsxh
declare SyncFifo {
    param_int DATA_W = 8;
    param_int ADDR_W = 2;
    input enq, deq;
    input wdata[DATA_W];
    output rdata[DATA_W];
    output full, empty;
    output count[ADDR_W + 1];
}
```

- **記憶容量**：深さ `1 << ADDR_W` 語 × 幅 `DATA_W` ビット（既定：4語 × 8ビット）。`count` は `0`〜`1 << ADDR_W` を表す `ADDR_W + 1` ビット出力です。
- **サイクル動作**：
  - First-Word-Fall-Through（Show-ahead）方式：`empty == 0` のサイクルには、読み出しポインタ先頭の語がすでに組み合わせ出力 `rdata` に現れています。
  - **同時 `enq` + `deq` 対応**：非空時（**`full == 1` の状態を含む**）に `enq == 1` と `deq == 1` を同時に与えると、先頭語をポップすると同時に空いたスロットへ `wdata` をプッシュし、`count` を維持したまま1語/サイクルで連続ストリーミングできます。
  - 保護動作：`empty == 1` 時の `deq` は無視され、`full == 1` かつ `deq == 0` 時の `enq` は無視されます。

---

## 3. `nsx_std_arbiter`（`stdlib/arbiter`）

### `FixedArbiter` — 固定優先度ワンホット調停器

<!-- nsx-doc-test: stdlib=arbiter top=FixedArbiter -->
```nsx
// Header: stdlib/arbiter/include/arbiter.nsxh
declare FixedArbiter {
    param_int N = 4;
    input req[N];
    output gnt[N];
    output valid;
}
```

- **サイクル動作**：純粋組み合わせ回路（0サイクル遅延）。`req[0]` を最優先、`req[N - 1]` を最低優先度として2の補数アイソレーション `req & (~req + 1)` により最大1ビットのみが `1` となるワンホット `gnt` を出力します。いずれかの要求があれば `valid == 1` となります。

### `RoundRobinArbiter` — 飢餓ゼロ・サーモメータマスク方式ラウンドロビン調停器

<!-- nsx-doc-test: stdlib=arbiter top=RoundRobinArbiter -->
```nsx
// Header: stdlib/arbiter/include/arbiter.nsxh
declare RoundRobinArbiter {
    param_int N = 4;
    input req[N];
    input ack;
    output gnt[N];
    output valid;
}
```

- **サイクル動作**：
  - **ストール中のグラント保持**：許可されたリクエスタが `req` を維持したまま下流がストール（`ack == 0`）しているサイクルでは、現在のワンホット `gnt` を安定保持します。
  - **優先度ローテーション**：`ack & valid` が成立したクロック立ち上がりで優先度マスクを現在のグラント位置の次へ回転させ、全リクエスタの飢餓（Starvation）ゼロを保証します。

---

## 4. `nsx_std_sram`（`stdlib/sram`）

### `Sram1RW` — シングルポート同期 SRAM ラッパ

<!-- nsx-doc-test: stdlib=sram top=Sram1RW -->
```nsx
// Header: stdlib/sram/include/sram.nsxh
declare Sram1RW {
    param_int DATA_W = 8;
    param_int ADDR_W = 4;
    input ce, we;
    input addr[ADDR_W];
    input wdata[DATA_W];
    output rdata[DATA_W];
}
```

- **記憶容量**：深さ `1 << ADDR_W` 語 × 幅 `DATA_W` ビット（既定：16語 × 8ビット、FPGA BRAM 推論対応）。
- **サイクル動作**：`ce == 1` のとき動作し、`we == 1` ではメモリ書き込みと同時に `rdata` レジスタへ `wdata` を取り込む **Write-First 同期読み出し**、`we == 0` では `ram[addr]` を `rdata` レジスタへ取り込みます。`ce == 0` のサイクルは `rdata` を保持します。

### `Sram1R1W` — シンプルデュアルポート（1Read / 1Write）同期 SRAM ラッパ

<!-- nsx-doc-test: stdlib=sram top=Sram1R1W -->
```nsx
// Header: stdlib/sram/include/sram.nsxh
declare Sram1R1W {
    param_int DATA_W = 8;
    param_int ADDR_W = 4;
    input we, re;
    input waddr[ADDR_W];
    input wdata[DATA_W];
    input raddr[ADDR_W];
    output rdata[DATA_W];
}
```

- **記憶容量**：深さ `1 << ADDR_W` 語 × 幅 `DATA_W` ビット。
- **サイクル動作**：独立した書き込みポート（`we`, `waddr`, `wdata`）と読み出しポート（`re`, `raddr`, `rdata`）を持ちます。同一サイクルに `we == 1`、`re == 1`、かつ `waddr == raddr` となった場合は、決定論的な **Write-First フォワーディング** により次サイクルの `rdata` に `wdata` が現れます。`re == 0` の間は `rdata` を保持します。

---

## 5. `nsx_std_sync`（`stdlib/sync`）

### `Sync2FF` / `Sync2FFBus` — 2段フリップフロップ CDC シンクロナイザ

<!-- nsx-doc-test: stdlib=sync top=Sync2FFBus -->
```nsx
// Header: stdlib/sync/include/sync.nsxh
declare Sync2FF {
    input d;
    output q;
}

declare Sync2FFBus {
    param_int WIDTH = 8;
    input d[WIDTH];
    output q[WIDTH];
}
```

- **`Sync2FF`**：1ビット信号をリセット初期値 `0` の2段レジスタで受ける正確な2サイクル遅延シンクロナイザです。
- **`Sync2FFBus`**：`WIDTH` ビット幅の2段レジスタシンクロナイザです（非同期 FIFO のグレイコードポインタや準静的設定バスの受け渡し向け）。

---

## 6. `nsx_std_io`（`stdlib/io`）

### `UartTx` — 8N1 UART シリアルトランスミッタ

<!-- nsx-doc-test: stdlib=io top=UartTx -->
```nsx
// Header: stdlib/io/include/io.nsxh
declare UartTx {
    param_int CLKS_PER_BIT = 4;
    param_int DIV_W = 16;
    input start;
    input tx_data[8];
    output tx;
    output busy, done;
}
```

- **パラメータ制約**：`CLKS_PER_BIT >= 1`、`DIV_W >= 1`、かつ `CLKS_PER_BIT <= (1 << DIV_W)`（展開時に検証）。
- **サイクル動作**：アイドル High（`tx == 1`）、スタートビット1（Low）、データ8ビット（LSB ファースト）、ストップビット1（High）の 8N1 フレームを送出します。ストップビット完了時に `done` を1サイクルパルス出力し `busy` を `0` にして `TX_IDLE` へ戻るため、連続フレーム送信時はフレーム間に1クロックの `TX_IDLE`（High）を挟む `10 * CLKS_PER_BIT + 1` クロック周期で動作します。

### `UartRx` — 2FF 同期・ビット中央サンプル＆グリッチ除去付き 8N1 UART レシーバ

<!-- nsx-doc-test: stdlib=io top=UartRx -->
```nsx
// Header: stdlib/io/include/io.nsxh
declare UartRx {
    param_int CLKS_PER_BIT = 4;
    param_int DIV_W = 16;
    input rx;
    output rx_data[8];
    output rx_valid, busy, frame_err;
}
```

- **パラメータ制約**：`CLKS_PER_BIT >= 2`、`DIV_W >= 1`、かつ `CLKS_PER_BIT <= (1 << DIV_W)`（展開時に検証）。
- **サイクル動作**：入力 `rx` を内部2段 FF で同期化した上で、立ち下がり検出から半ビット周期（`(CLKS_PER_BIT / 2) - 1`）でスタートビット中央を再確認し、単発グリッチなら `RX_IDLE` へ復帰します。正常スタート確認後は `CLKS_PER_BIT` 周期ごとに各ビット中央をサンプルし、ストップビットが High なら `rx_data` を確定して `rx_valid` を1サイクル出力、Low ならフレーミングエラー `frame_err` を1サイクル出力します。

### `SpiMaster` — SPI Mode 0 全二重 8ビットマスタ

<!-- nsx-doc-test: stdlib=io top=SpiMaster -->
```nsx
// Header: stdlib/io/include/io.nsxh
declare SpiMaster {
    param_int CLK_DIV = 2;
    param_int DIV_W = 8;
    input start;
    input tx_data[8];
    input miso;
    output rx_data[8];
    output busy, done;
    output cs_n, sclk, mosi;
}
```

- **パラメータ制約**：`CLK_DIV >= 1`、`DIV_W >= 1`、かつ `CLK_DIV <= (1 << DIV_W)`（展開時に検証）。
- **サイクル動作**：SPI Mode 0（`CPOL = 0, CPHA = 0`）・MSB ファースト・半周期クロック分周 `CLK_DIV` の全二重マスタです。`SPI_IDLE` で `start == 1` を受けると `cs_n` を Low に下げて最上位ビット `tx_data[7]` を `mosi` に出し、`sclk` 立ち上がりで `miso` をサンプル、立ち下がりで次ビットへシフトします。8ビット完了後、半周期の `SPI_HOLD` を経て `cs_n` を High に戻し、`rx_data` を確定させた状態で `done` を1サイクル出力します。

---

## 7. 標準モジュール組み合わせ例（`RoundRobinArbiter` + `Sram1R1W`）

以下の `SharedScratchpad` は、4ポートからの書き込み要求を `RoundRobinArbiter` で公平に調停し、`Sram1R1W` へ書き込む共有スクラッチパッドメモリの完全な実装例です。

<!-- nsx-doc-test: id=ref-stdlib-arb-sram stdlib=arbiter,sram top=SharedScratchpad verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
#include "../stdlib/arbiter/include/arbiter.nsxh"
#include "../stdlib/sram/include/sram.nsxh"

declare SharedScratchpad {
    input wr_req[4];
    input wr_addr0[4], wr_addr1[4], wr_addr2[4], wr_addr3[4];
    input wr_data0[8], wr_data1[8], wr_data2[8], wr_data3[8];
    input rd_en;
    input rd_addr[4];
    output wr_gnt[4];
    output rd_data[8];
}

module SharedScratchpad {
    RoundRobinArbiter arb(N = 4);
    Sram1R1W mem_core(DATA_W = 8, ADDR_W = 4);
    wire mux_waddr[4];
    wire mux_wdata[8];

    arb.req = wr_req;
    // SRAM は毎サイクル書き込みを受け付けられるため ack = 1'b1 で毎サイクル公平ローテーション
    arb.ack = 1'b1;
    wr_gnt = arb.gnt;

    mux_waddr =
        if (arb.gnt[0]) wr_addr0
        else if (arb.gnt[1]) wr_addr1
        else if (arb.gnt[2]) wr_addr2
        else wr_addr3;

    mux_wdata =
        if (arb.gnt[0]) wr_data0
        else if (arb.gnt[1]) wr_data1
        else if (arb.gnt[2]) wr_data2
        else wr_data3;

    mem_core.we = arb.valid;
    mem_core.waddr = mux_waddr;
    mem_core.wdata = mux_wdata;
    mem_core.re = rd_en;
    mem_core.raddr = rd_addr;

    rd_data = mem_core.rdata;
}
```

<StudioLink target="ref-stdlib-arb-sram" title="標準ライブラリ統合例: RoundRobinArbiter + Sram1R1W 共有メモリ" top="SharedScratchpad" autorun="diagram" />
