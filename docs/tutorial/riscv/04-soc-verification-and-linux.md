<!-- SPDX-License-Identifier: Apache-2.0 -->
# 第4章：タイマと UART をつないで SoC を完成させる（形式証明と Linux 起動）

CPU コア単体では外の世界とやり取りできません。画面へ文字を出したり、一定時間ごとに OS を起こしてマルチタスクを動かしたりするには、CPU に周辺機器（ペリフェラル）を繋いで **SoC（System-on-Chip）** に仕上げます。

## 1. CPU が外の世界と会話する仕組み：メモリマップド I/O（MMIO）

RISC-V では、シリアル出力やタイマのために特別な専用命令を用意する代わりに、**通常のメモリアクセス命令（`lw` / `sw`）の番地によって接続先を切り替える「メモリマップド I/O（MMIO）」** を使います：

- `0x8000_0000` 番地台 → メインメモリ（RAM）
- `0x1000_0000` 番地台 → シリアル入出力（**`Uart8250`**）：ここに `'A'` を書き込むとコンソールに文字が出る
- `0x1100_0000` 番地台 → 64 ビットタイマ（**`Clint`**）：時刻 `mtime` が設定値 `mtimecmp` を超えるとタイマ割り込みが発生する
- `0x1110_0000` 番地台 → 電源制御（**`syscon`**）：`0x5555` を書き込むとシャットダウン完了を通知する

## 2. 制御端子コールバックで配線いらずの SoC バス（`src/soc.nsx`）

NSX では、CPU が出す読み書き要求を `func_out bus_read` / `func_out bus_write` として定義し、親モジュール `ChibiVSoc` の中で **イベントハンドラのように `func cpu.bus_read { ... }` / `func cpu.bus_write { ... }` を書くだけ** で全周辺機器を配線できます：

```text
// chibiV/src/soc.nsx 抜粋
rbus_dev = bus_decode::<RAM_ADDR_W>(cpu.bus_raddr);
wbus_dev = bus_decode::<RAM_ADDR_W>(cpu.bus_waddr);
cpu.bus_rdata = if (resp_dev == BusDev::DEV_RAM) ram_rdata else mmio_rdata;

func cpu.bus_read {
    resp_dev := rbus_dev;
    mmio_rdata := match (rbus_dev) {
        BusDev::DEV_UART: uart.read_reg(cpu.bus_raddr[2 : 0]),
        BusDev::DEV_CLINT: clint.read_reg(cpu.bus_raddr[15 : 0]),
        _: 32'd0
    };
}

func cpu.bus_write {
    match (wbus_dev) {
        BusDev::DEV_UART: uart.write_reg(cpu.bus_waddr[2 : 0], cpu.bus_wdata[7 : 0]),
        BusDev::DEV_CLINT: clint.write_reg(cpu.bus_waddr[15 : 0], cpu.bus_wdata),
        _:;
    }
}
```

- **RAM と MMIO の応答タイミングを 1 サイクルに統一**：読み出し要求を受けた瞬間に「どのデバイスを読んだか（`resp_dev`）」と MMIO の読み出し値をレジスタへ保存するため、外部 RAM（1 サイクル後に返る）とまったく同じ手続きで扱えます。
- **タイマもシリアル受信 FIFO も `alt` で競合ゼロ**：`Clint` では CPU からの時刻書き換えと自動カウントアップを、`Uart8250` では「キーボード入力が来た瞬間に CPU が前の 1 文字を読み出す」同時アクセスをそれぞれ `alt` 1 箇所にまとめており、データ破損が起きないことを `nsx verify --prove` で証明済みです。

## 3. 実践回路：`Clint`＋`Uart8250` MMIO サブシステムを動かす（`ChibiVMmioSubsys`）

以下は `chibiV/src/soc.nsx` の `Clint`・`Uart8250`・`bus_decode` をそのまま組み合わせた MMIO サブシステムです。テストベンチでは **UART の初期設定 → `'O'`/`'K'` の文字送信 → 受信 FIFO への同時 push / pop → タイマ割込みとソフト割込みの発火** を一通り確認します。

<!-- nsx-doc-test: edition=1.1 group=rv-ch04-soc path=src/ChibiVMmioSubsys.nsx top=ChibiVMmioSubsys verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
// chibiV src/soc.nsx の Clint・Uart8250・bus_decode を統合した MMIO サブシステム

enum BusDev {
    DEV_RAM,
    DEV_UART,
    DEV_CLINT,
    DEV_SYSCON,
    DEV_NONE
}

enum ClintReg: bit<16> {
    MSIP = 16'h0000,
    MTIMECMP_LO = 16'h4000,
    MTIMECMP_HI = 16'h4004,
    MTIME_LO = 16'hBFF8,
    MTIME_HI = 16'hBFFC
}

enum UartReg: bit<3> {
    RBR_THR_DLL = 3'd0,
    IER_DLM = 3'd1,
    IIR_FCR = 3'd2,
    LCR = 3'd3,
    MCR = 3'd4,
    LSR = 3'd5,
    MSR = 3'd6,
    SCR = 3'd7
}

const bit<11> MMIO_UART_PAGE = 11'h100;
const bit<11> MMIO_CLINT_PAGE = 11'h110;
const bit<11> MMIO_SYSCON_PAGE = 11'h111;
const bit<64> CLINT_MTIMECMP_INIT = 64'hFFFF_FFFF_FFFF_FFFF;

const UART_LCR_DLAB_BIT = 7;
const UART_IER_RDI_BIT = 0;
const UART_IER_THRI_BIT = 1;
const bit<8> UART_IIR_NO_INT = 8'h01;
const bit<8> UART_IIR_THRI = 8'h02;
const bit<8> UART_IIR_RDI = 8'h04;
const bit<8> UART_LSR_TX_IDLE = 8'h60;
const bit<8> UART_MSR_READY = 8'hB0;
const bit<12> SYSCON_CTRL_OFS = 12'h000;

const func inc64(bit<64> val): bit<64> {
    return { val[63 : 32] + 32'(val[31 : 0] == 32'hFFFF_FFFF), val[31 : 0] + 32'd1 };
}

const func bus_decode<const RAM_ADDR_W = 26>(bit<32> addr): BusDev {
    return if (addr[31])(if ((addr[30 : 0] >> RAM_ADDR_W) == 31'd0) BusDev::DEV_RAM
        else BusDev::DEV_NONE)
        else if (addr[30 : 20] == MMIO_UART_PAGE) BusDev::DEV_UART
        else if (addr[30 : 20] == MMIO_CLINT_PAGE) BusDev::DEV_CLINT
        else if (addr[30 : 20] == MMIO_SYSCON_PAGE) BusDev::DEV_SYSCON
        else BusDev::DEV_NONE;
}

declare Clint<const MTIME_DIV = 4> {
    input raddr[16];
    input waddr[16];
    input wdata[32];
    output rdata[32];
    output irq_timer;
    output irq_soft;
    output mtime_out[64];
    func_in read_reg(raddr): rdata;
    func_in write_reg(waddr, wdata);
}

module Clint<const MTIME_DIV = 4> {
    const DIV_W = if (MTIME_DIV > 1) _clog2(MTIME_DIV) else 1;

    reg prescaler[DIV_W] = 0;
    reg mtime[64] = 64'd0;
    reg mtimecmp[64] = CLINT_MTIMECMP_INIT;
    reg msip = 1'b0;
    reg irq_timer_r = 1'b0;

    prescaler := if (prescaler == DIV_W'(MTIME_DIV - 1)) DIV_W'(0) else(prescaler + DIV_W'(1));
    irq_timer_r := (mtime[63 : 32] > mtimecmp[63 : 32]) |
        ((mtime[63 : 32] == mtimecmp[63 : 32]) & (mtime[31 : 0] >= mtimecmp[31 : 0]));
    irq_timer = irq_timer_r;
    irq_soft = msip;
    mtime_out = mtime;

    func read_reg {
        return match (ClintReg'(raddr)) {
            ClintReg::MSIP: 32'(msip),
            ClintReg::MTIMECMP_LO: mtimecmp[31 : 0],
            ClintReg::MTIMECMP_HI: mtimecmp[63 : 32],
            ClintReg::MTIME_LO: mtime[31 : 0],
            ClintReg::MTIME_HI: mtime[63 : 32],
            _: 32'd0
        };
    }

    func write_reg {
        match (ClintReg'(waddr)) {
            ClintReg::MSIP: msip := wdata[0],
            ClintReg::MTIMECMP_LO: mtimecmp := { mtimecmp[63 : 32], wdata },
            ClintReg::MTIMECMP_HI: mtimecmp := { wdata, mtimecmp[31 : 0] },
            _:;
        }
    }

    alt {
        write_reg & (ClintReg'(waddr) == ClintReg::MTIME_LO): mtime := { mtime[63 : 32], wdata };
        write_reg & (ClintReg'(waddr) == ClintReg::MTIME_HI): mtime := { wdata, mtime[31 : 0] };
        prescaler == DIV_W'(MTIME_DIV - 1): mtime := inc64(mtime);
    }
}

declare Uart8250<const RX_DEPTH = 4> {
    input raddr[3];
    input waddr[3];
    input wdata[8];
    input rx_byte[8];
    output rdata[32];
    output tx_byte[8];
    output rx_full;
    func_in read_reg(raddr): rdata;
    func_in write_reg(waddr, wdata);
    func_in rx_push(rx_byte);
    func_out tx_send(tx_byte);
}

module Uart8250<const RX_DEPTH = 4> {
    const PTR_W = _clog2(RX_DEPTH);
    const CNT_W = _clog2(RX_DEPTH + 1);

    reg ier[8] = 8'd0;
    reg lcr[8] = 8'd0;
    reg mcr[8] = 8'd0;
    reg scr[8] = 8'd0;
    reg dll[8] = 8'd0;
    reg dlm[8] = 8'd0;
    reg rx_fifo[RX_DEPTH][8] = 0;
    reg rx_wptr[PTR_W] = 0;
    reg rx_rptr[PTR_W] = 0;
    reg rx_count[CNT_W] = 0;

    wire rx_is_full;
    wire rx_empty;
    wire rx_head[8];
    func_self pop_rx();

    rx_is_full = (rx_count == CNT_W'(RX_DEPTH));
    rx_empty = (rx_count == CNT_W'(0));
    rx_head = rx_fifo[rx_rptr];
    rx_full = rx_is_full;

    func read_reg {
        wire dlab;
        wire reg_byte[8];

        dlab = lcr[UART_LCR_DLAB_BIT];
        reg_byte = match (UartReg'(raddr)) {
            UartReg::RBR_THR_DLL: if (dlab) dll else if (rx_empty) 8'd0 else rx_head,
            UartReg::IER_DLM: if (dlab) dlm else ier,
            UartReg::IIR_FCR: if (ier[UART_IER_RDI_BIT] & (~rx_empty)) UART_IIR_RDI
            else if (ier[UART_IER_THRI_BIT]) UART_IIR_THRI else UART_IIR_NO_INT,
            UartReg::LCR: lcr,
            UartReg::MCR: mcr,
            UartReg::LSR: UART_LSR_TX_IDLE | 8'(~rx_empty),
            UartReg::MSR: UART_MSR_READY,
            UartReg::SCR: scr,
            _: 8'd0
        };

        if ((UartReg'(raddr) == UartReg::RBR_THR_DLL) & (~dlab) & (~rx_empty)) {
            rx_rptr := if (rx_rptr == PTR_W'(RX_DEPTH - 1)) PTR_W'(0) else(rx_rptr + PTR_W'(1));
            pop_rx();
        }
        return 4{ reg_byte };
    }

    func write_reg {
        match (UartReg'(waddr), lcr[UART_LCR_DLAB_BIT]) {
            (UartReg::RBR_THR_DLL, 1'b1): dll := wdata,
            (UartReg::RBR_THR_DLL, 1'b0): tx_send(wdata),
            (UartReg::IER_DLM, 1'b1): dlm := wdata,
            (UartReg::IER_DLM, 1'b0): ier := wdata,
            (UartReg::LCR, _): lcr := wdata,
            (UartReg::MCR, _): mcr := wdata,
            (UartReg::SCR, _): scr := wdata,
            _:;
        }
    }

    func rx_push {
        if (~rx_is_full) {
            rx_fifo[rx_wptr] := rx_byte;
            rx_wptr := if (rx_wptr == PTR_W'(RX_DEPTH - 1)) PTR_W'(0) else(rx_wptr + PTR_W'(1));
        }
    }

    alt {
        (rx_push & (~rx_is_full)) & (~pop_rx): rx_count := rx_count + CNT_W'(1);
        (~(rx_push & (~rx_is_full))) & pop_rx: rx_count := rx_count - CNT_W'(1);
    }
}

declare ChibiVMmioSubsys {
    input raddr[32];
    input waddr[32];
    input wdata[32];
    input uart_rx_data[8];
    output rdata[32];
    output uart_tx_valid;
    output uart_tx_data[8];
    output uart_rx_full;
    output irq_timer;
    output irq_soft;
    output mtime_lo[32];
    output syscon_valid;
    output syscon_data[32];
    func_in bus_read(raddr);
    func_in bus_write(waddr, wdata);
    func_in uart_rx_push(uart_rx_data);
}

module ChibiVMmioSubsys {
    const RAM_ADDR_W = 26;
    const MTIME_DIV = 4;
    const UART_RX_DEPTH = 4;
    Clint<MTIME_DIV> clint;
    Uart8250<UART_RX_DEPTH> uart;

    reg mmio_rdata[32] = 32'd0;
    BusDev wire rbus_dev;
    BusDev wire wbus_dev;

    rbus_dev = bus_decode::<RAM_ADDR_W>(raddr);
    wbus_dev = bus_decode::<RAM_ADDR_W>(waddr);

    rdata = mmio_rdata;
    uart_tx_valid = uart.tx_send;
    uart_tx_data = uart.tx_byte;
    uart_rx_full = uart.rx_full;
    irq_timer = clint.irq_timer;
    irq_soft = clint.irq_soft;
    mtime_lo = clint.mtime_out[31 : 0];
    syscon_valid = bus_write & (wbus_dev == BusDev::DEV_SYSCON) &
        (waddr[11 : 0] == SYSCON_CTRL_OFS);
    syscon_data = wdata;

    func uart_rx_push {
        uart.rx_push(uart_rx_data);
    }

    func bus_read {
        mmio_rdata := match (rbus_dev) {
            BusDev::DEV_UART: uart.read_reg(raddr[2 : 0]),
            BusDev::DEV_CLINT: clint.read_reg(raddr[15 : 0]),
            _: 32'd0
        };
    }

    func bus_write {
        match (wbus_dev) {
            BusDev::DEV_UART: uart.write_reg(waddr[2 : 0], wdata[7 : 0]),
            BusDev::DEV_CLINT: clint.write_reg(waddr[15 : 0], wdata),
            _:;
        }
    }
}
```

::: details 同梱テストベンチ（tests/TbChibiVMmioSubsys.nsx）
<!-- nsx-doc-test: edition=1.1 group=rv-ch04-soc path=tests/TbChibiVMmioSubsys.nsx -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare TbChibiVMmioSubsys simulation {}

module TbChibiVMmioSubsys {
    ChibiVMmioSubsys dut;
    reg tx_seen[2] = 2'd0;

    if (dut.uart_tx_valid) {
        if (dut.uart_tx_data == 8'h4F) {
            tx_seen := tx_seen | 2'b01;
        } else if (dut.uart_tx_data == 8'h4B) {
            tx_seen := tx_seen | 2'b10;
        }
    }

    _init {
        seq {
            // 1. UART DLAB 設定 (LCR=0x80 -> DLL=0x1A -> LCR=0x03) と 'O','K' 送信
            dut.bus_write(32'h1000_0003, 32'h0000_0080);
            dut.bus_write(32'h1000_0000, 32'h0000_001A);
            dut.bus_read(32'h1000_0000);
            _delay(1);
            if (dut.rdata[7 : 0] != 8'h1A) _stop("UART DLL readback mismatch");

            dut.bus_write(32'h1000_0003, 32'h0000_0003);
            dut.bus_write(32'h1000_0000, 32'h0000_004F); // 'O'
            dut.bus_write(32'h1000_0000, 32'h0000_004B); // 'K'

            // 2. UART RX push と CPU RBR 読出しの同時実行
            dut.uart_rx_push(8'h41); // 'A'
            {
                dut.uart_rx_push(8'h42); // 'B' を同時 push
                dut.bus_read(32'h1000_0000); // 'A' を同時 pop
            }
            _delay(1);
            if (dut.rdata[7 : 0] != 8'h41) _stop("UART RBR first byte mismatch");
            dut.bus_read(32'h1000_0000); // 残りの 'B' を確認
            _delay(1);
            if (dut.rdata[7 : 0] != 8'h42) _stop("UART RBR second byte mismatch");

            // 3. CLINT MSIP (ソフト割込み) と MTIMECMP (タイマ割込み)
            dut.bus_write(32'h1100_0000, 32'd1);
            dut.bus_write(32'h1100_4004, 32'd0); // mtimecmp_hi = 0
            dut.bus_write(32'h1100_4000, 32'd1); // mtimecmp_lo = 1
            _delay(8);
            if ((~dut.irq_soft) | (~dut.irq_timer) | (tx_seen != 2'b11)) {
                _stop("CLINT/UART assertion failed: soft=%d timer=%d tx=0x%x",
                    dut.irq_soft, dut.irq_timer, tx_seen);
            }

            _display("TbChibiVMmioSubsys PASS (mtime_lo=%d)", dut.mtime_lo);
            _finish();
        }
    }
}
```
:::

<StudioLink target="rv-ch04-soc" edition="1.1" title="RISC-V 第4章-A: ChibiVMmioSubsys（SMT 形式証明 PROVED）" top="ChibiVMmioSubsys" autorun="verify" expect-verify="PROVED" label="▶ Web Studio で Clint + Uart8250 の SMT 安全性証明を確認" />

<StudioLink target="rv-ch04-soc" edition="1.1" title="RISC-V 第4章-B: ChibiVMmioSubsys（UART / CLINT 波形）" top="ChibiVMmioSubsys" autorun="sim" label="▶ Web Studio で MMIO ペリフェラル波形を確認" />

## 4. chibiV 全体を形式証明して Linux 5.11 を動かしてみよう！

ここまでの 4 モジュールを統合した完全版 SoC は [nsx-lang/chibiV](https://github.com/nsx-lang/chibiV) で公開されています。手元の環境で `nsx`（1.1+）と Docker を用意すれば、形式証明から Linux 5.11 シェル起動までをそのまま再現できます。

### ステップ 1：完全版 SoC の整形・Lint・SMT 形式証明・32 項目テスト

```sh
git clone https://github.com/nsx-lang/chibiV.git
cd chibiV

# 1. nsx fmt --check / nsx check / nsx lint --deny-warnings / nsx verify --prove / nsx test を一括実行
make verify

# 2. SystemVerilog 生成 (target/chibiv.sv)
make build

# （任意）モダン NSX の chibiV 全体を純粋 NSL (target/chibiv.nsl) へ還元出力
nsx build --emit-nsl
```

`make verify` では、`ChibiVSoc`・`Rv32Core`・`IntDiv`・`Clint`・`Uart8250` 全体にわたる **全 1,035 件の安全性プロパティが `PROVED`** となり、続けて 32 項目の自己検査テストベンチ `TbChibiVSoc`（ブート・シフト・乗除算・アトミック命令・特権モード・仮想メモリ・タイマ・UART）が `PASS` します。

### ステップ 2：Verilator 上で未改変 OpenSBI ＋ Linux 5.11 ＋ BusyBox を起動

`chibiV` は起動直後に `Rv32Core` がデバイスツリー（ハードウェア構成表）のアドレスを `a1`（`x11`）レジスタへ自動セットして `0x8000_0000` から動き出し、未改変の OpenSBI と Linux 5.11（`Sv32`）へ制御を引き渡します。

```sh
# 1. Verilator + RV32 ツールチェーン + 静的 RV32 musl 入りコンテナを構築
./image/build.sh

# 2. 自動スモークテスト（OpenSBI -> Linux 5.11 -> BusyBox ash -> poweroff -f で終了コード 0）
./run.sh make linux-test

# 3. 対話型 Linux シェルを起動（終了は `poweroff -f` または Ctrl-C）
./run.sh make linux
```

> [!TIP]
> `./run.sh` はホストの `PATH` に `nsx` が入っていればコンテナ内へ読み取り専用で自動マウントし、`scripts/build_software.sh` が上流リポジトリを一切改変せずにアウトオブツリーで DTB・BusyBox・Linux 5.11・OpenSBI をビルドします。

> [!NOTE]
> **実機 FPGA ボードへ載せる場合のメモ**：`ChibiVSoc` は 64 MiB メインメモリ用の `ram_*` ポートとバイト単位の UART ポートを外部に公開しています。FPGA 実機で Linux を起動するには、ボード上の **SDRAM / DDR メモリコントローラ**（必要に応じて待機ハンドシェイク変換）とシリアル物理層（ボーレート送受信回路）を別途接続してください。小さなベアメタルプログラムであれば FPGA 内蔵 Block RAM に直接接続して動かすこともできます。

以上で **チュートリアル：RISC-V（chibiV）** 全 5 章は完了です。モダン NSX の各構文の厳密な仕様は [リファレンス（第 10 章：モダン NSX 言語拡張リファレンス）](../../reference/09-modern-nsx.md) を参照してください。
