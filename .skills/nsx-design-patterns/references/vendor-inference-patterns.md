<!-- SPDX-License-Identifier: Apache-2.0 -->
# Intel / AMD / Gowin 推論準拠 IP テンプレート集（Edition 1.1）

以下のテンプレートはすべて `edition = "1.1"` で `nsx fmt --check`・`nsx check`・`nsx lint --deny-warnings`・`nsx verify --prove`・`--emit-nsl` 再コンパイル通過を確認済みのリファレンス実装です。

---

## 1. 3 ベンダ（Intel / AMD / Gowin）ハードウェア推論クイック対照表

| ハードウェア資源 | Intel (Quartus: MAX 10 / Cyclone V / Agilex) | AMD (Vivado: 7-Series / UltraScale+) | Gowin (GowinSynthesis: GW1N / GW2A / GW5A) | NSX Edition 1.1 での記述鉄則 |
|---|---|---|---|---|
| **Simple Dual-Port BRAM** | M9K / M10K / M20K (`altsyncram` SDP) | RAMB18 / RAMB36 / URAM288 | BSRAM `SDPB` | `T mem ram[DEPTH];` + **初期値なし** `T reg rdata_r;`（リセットなし FF） |
| **BRAM 出力パイプライン** | 内部 Output Register（`OUTDATA_REG_B`） | `DOA_REG=1` / `DOB_REG=1` | `READ_MODE=1`（Pipeline） | `const if (OUT_REG)` で 2 段目の **初期値なし** `T reg dout_r;` を直結 |
| **Read-During-Write 確定化** | M9K は同番地混合ポートで `OLD_DATA` / 不定になりやすい | `READ_FIRST` / `WRITE_FIRST` 切替可 | `SDPB` は同番地で `OLD_DATA` / 無効 | RAM 本体は Read-First に固定し、`const BYPASS = 1` で外側 1 エントリ Write-Forwarding FF を付与 |
| **Byte-Enable BRAM** | `byteena` ピン付き M9K/M10K/M20K | `WEA[LANES-1:0]` 付き RAMB18/36 | Byte-mask 付き BSRAM | 単一 `mem` の RMW 禁止。`SdpBram<bit<LANE_W>, DEPTH> lanes[LANES];` 配列で分割 |
| **分散 RAM（非同期読出し）** | MLAB（32/64×20bit） | LUTRAM（`RAM32M` / `RAM64M`） | SSRAM（`RAM16S4`） | `T mem ram[DEPTH];` + 組合せ読出し `rdata = ram[raddr];`（小容量 RegFile 向け） |
| **シフトレジスタ（SRL）** | `altshift_taps`（MLAB / M10K） | `SRL16E` / `SRLC32E` | SSRAM Shift Register | **初期値なし** `T reg stages[DEPTH];` の直列シフト（リセットを付けると FF 展開になる） |
| **DSP 乗算・積和（MAC）** | 18×18 / 27×27 DSP（`lpm_mult` / `mac`） | `DSP48E1/E2`（25×18 / 27×18, `AREG/BREG/MREG/PREG`） | `MULT18X18` / `MULTALU` / `ALU54D` | 入力・乗算後・累算 FF は**非同期リセットなし**、クリアは `if (clear)` の同期クリアのみ |

---

## 2. 全ベンダ推論準拠 `SdpBram<T, DEPTH, OUT_REG, BYPASS>`

- `T mem ram[DEPTH];` と初期値なし `T reg rdata_r;` により 3 ベンダすべてで SDP Block RAM へ推論される。
- `OUT_REG = 1` で BRAM 内部の 2 段目出力レジスタを吸収し Fmax を引き上げる。
- `BYPASS = 1` で同一番地同時 Read/Write に対する外側 Write-Forwarding を自動生成し、ベンダ間の Read-During-Write 挙動差を完全に吸収する。

```nsx
// SPDX-License-Identifier: Apache-2.0
pub declare SdpBram<T = bit<32>, const DEPTH = 256, const OUT_REG = 0, const BYPASS = 1> {
    const ADDR_W = if (DEPTH > 1) _clog2(DEPTH) else 1;
    input we;
    input waddr[ADDR_W];
    input T wdata;
    input re;
    input raddr[ADDR_W];
    output T rdata;
}

pub module SdpBram<T = bit<32>, const DEPTH = 256, const OUT_REG = 0, const BYPASS = 1> {
    T mem ram[DEPTH];
    T reg rdata_r;
    T wire stage1_d;

    if (we) {
        ram[waddr] := wdata;
    }
    if (re) {
        rdata_r := ram[raddr];
    }

    const if (BYPASS) {
        reg byp_v = 1'b0;
        T reg byp_d;

        if (re) {
            byp_v := we & (waddr == raddr);
            byp_d := wdata;
        }
        stage1_d = if (byp_v) byp_d else rdata_r;
    } else {
        stage1_d = rdata_r;
    }

    const if (OUT_REG) {
        T reg dout_r;
        dout_r := stage1_d;
        rdata = dout_r;
    } else {
        rdata = stage1_d;
    }
}
```

---

## 3. 3 ベンダ確定推論 `ByteEnableSdpBram<LANES, LANE_W, DEPTH>`

- 単一 `mem` への Read-Modify-Write を避け、`SdpBram<bit<LANE_W>, DEPTH, OUT_REG, BYPASS> lanes[LANES];` サブモジュール配列と `const for` でレーン単位の独立書込みに分解する。
- CPU の D-Cache データアレイ・オンチップ SRAM・AXI/Wishbone メモリで 3 ベンダすべてにおいて確実に Block RAM 推論に乗る。

```nsx
// SPDX-License-Identifier: Apache-2.0
pub declare ByteEnableSdpBram<const LANES = 4, const LANE_W = 8, const DEPTH = 256, const OUT_REG = 0, const BYPASS = 0> {
    const ADDR_W = if (DEPTH > 1) _clog2(DEPTH) else 1;
    const DATA_W = LANES * LANE_W;
    input we[LANES];
    input waddr[ADDR_W];
    input wdata[DATA_W];
    input re;
    input raddr[ADDR_W];
    output rdata[DATA_W];
}

pub module ByteEnableSdpBram<const LANES = 4, const LANE_W = 8, const DEPTH = 256, const OUT_REG = 0, const BYPASS = 0> {
    SdpBram<bit<LANE_W>, DEPTH, OUT_REG, BYPASS> lanes[LANES];
    variable out_word[DATA_W];

    out_word = DATA_W'(0);
    const for (b in 0..LANES) {
        lanes[b].we = we[b];
        lanes[b].waddr = waddr;
        lanes[b].wdata = wdata[(b + 1) * LANE_W - 1 : b * LANE_W];
        lanes[b].re = re;
        lanes[b].raddr = raddr;
        out_word[(b + 1) * LANE_W - 1 : b * LANE_W] = lanes[b].rdata;
    }

    rdata = out_word;
}
```

---

## 4. 0 サイクル Show-Ahead（FWFT）`BramFifo<T, DEPTH>`

- 記憶本体を `SdpBram<T, DEPTH, 0, 0>` に置き、出口に 2 エントリのプリフェッチ段（`head_d` + `skid_d`）を設けることで、BRAM の 1 サイクル読出し遅延を隠蔽する。
- 利用側は `~empty` のサイクルに即座に `rdata` を参照でき、100% Block RAM 推論と 1 item/cycle スループットを両立する。

```nsx
// SPDX-License-Identifier: Apache-2.0
pub declare BramFifo<T = bit<32>, const DEPTH = 64> {
    const CNT_W = _clog2(DEPTH + 3);
    input enq;
    input T wdata;
    input deq;
    output full;
    output empty;
    output T rdata;
    output count[CNT_W];
}

pub module BramFifo<T = bit<32>, const DEPTH = 64> {
    const PTR_W = if (DEPTH > 1) _clog2(DEPTH) else 1;

    SdpBram<T, DEPTH, 0, 0> mem_u;

    reg wr_ptr[PTR_W] = 0;
    reg rd_ptr[PTR_W] = 0;
    reg mem_cnt[CNT_W] = 0;
    reg ram_rd_v = 1'b0;

    reg head_v = 1'b0;
    reg skid_v = 1'b0;
    T reg head_d;
    T reg skid_d;

    wire mem_full;
    wire do_enq;
    wire do_deq;
    wire can_fetch;
    wire ram_out_ready;
    wire bypass_to_head;
    wire bypass_to_skid;
    wire wr_to_mem;
    wire total_cnt[CNT_W];

    mem_full = (mem_cnt == CNT_W'(DEPTH));
    do_enq = enq & ~mem_full;
    do_deq = deq & head_v;

    bypass_to_head = do_enq & (mem_cnt == CNT_W'(0)) & ~ram_rd_v & (~head_v | do_deq);
    bypass_to_skid = do_enq & (mem_cnt == CNT_W'(0)) & ~ram_rd_v & head_v & ~do_deq & ~skid_v;
    wr_to_mem = do_enq & ~bypass_to_head & ~bypass_to_skid;

    can_fetch = (mem_cnt != CNT_W'(0)) & ~ram_rd_v & (~head_v | ~skid_v | do_deq);
    ram_out_ready = ram_rd_v;

    mem_u.we = wr_to_mem;
    mem_u.waddr = wr_ptr;
    mem_u.wdata = wdata;
    mem_u.re = can_fetch;
    mem_u.raddr = rd_ptr;

    if (wr_to_mem) {
        wr_ptr := if (wr_ptr == PTR_W'(DEPTH - 1)) PTR_W'(0) else wr_ptr + PTR_W'(1);
    }
    if (can_fetch) {
        rd_ptr := if (rd_ptr == PTR_W'(DEPTH - 1)) PTR_W'(0) else rd_ptr + PTR_W'(1);
    }
    if (wr_to_mem & ~can_fetch) {
        mem_cnt := mem_cnt + CNT_W'(1);
    } else if (~wr_to_mem & can_fetch) {
        mem_cnt := mem_cnt - CNT_W'(1);
    }
    ram_rd_v := can_fetch;

    if (bypass_to_head) {
        head_v := 1'b1;
        head_d := wdata;
    } else if (bypass_to_skid) {
        skid_v := 1'b1;
        skid_d := wdata;
    } else if (do_deq) {
        if (skid_v) {
            head_v := 1'b1;
            head_d := skid_d;
            if (ram_out_ready) {
                skid_v := 1'b1;
                skid_d := mem_u.rdata;
            } else {
                skid_v := 1'b0;
            }
        } else if (ram_out_ready) {
            head_v := 1'b1;
            head_d := mem_u.rdata;
        } else {
            head_v := 1'b0;
        }
    } else if (ram_out_ready) {
        if (~head_v) {
            head_v := 1'b1;
            head_d := mem_u.rdata;
        } else if (~skid_v) {
            skid_v := 1'b1;
            skid_d := mem_u.rdata;
        }
    }

    total_cnt = mem_cnt + CNT_W'(ram_rd_v) + CNT_W'(head_v) + CNT_W'(skid_v);
    full = mem_full;
    empty = ~head_v;
    rdata = head_d;
    count = total_cnt;
}
```

---

## 5. SRL / シフトレジスタ推論 `ShiftRegSrl<T, DEPTH>`

- `T reg stages[DEPTH];` を**初期値なし（リセットなし）**で宣言することで、Vivado では `SRL16E` / `SRLC32E`、Quartus では `altshift_taps` へ自動推論される。

```nsx
// SPDX-License-Identifier: Apache-2.0
pub declare ShiftRegSrl<T = bit<16>, const DEPTH = 16> {
    const TAP_W = if (DEPTH > 1) _clog2(DEPTH) else 1;
    input en;
    input T din;
    input tap[TAP_W];
    output T dout;
    output T tail;
}

pub module ShiftRegSrl<T = bit<16>, const DEPTH = 16> {
    T reg stages[DEPTH];

    if (en) {
        stages[0] := din;
        const for (i in 1..DEPTH) {
            stages[i] := stages[i - 1];
        }
    }

    dout = stages[tap];
    tail = stages[DEPTH - 1];
}
```

---

## 6. 3 ベンダ DSP ブロック直結 `DspMac<A_W, B_W, ACC_W>`

- `a_r` / `b_r`（入力 FF）・`prod_r`（M レジスタ）・`acc_r`（P アキュムレータ）のすべてを**初期値なし（非同期リセットなし）**とし、`clear` のみ同期クリアとすることで、AMD `DSP48E1/E2`・Intel 18×18/27×27 DSP・Gowin `MULTALU` の内部レジスタへ丸ごとパックされる。

```nsx
// SPDX-License-Identifier: Apache-2.0
pub declare DspMac<const A_W = 18, const B_W = 18, const ACC_W = 48> {
    input en;
    input clear;
    input a[A_W];
    input b[B_W];
    output acc[ACC_W];
}

pub module DspMac<const A_W = 18, const B_W = 18, const ACC_W = 48> {
    const PROD_W = A_W + B_W;

    reg a_r[A_W];
    reg b_r[B_W];
    reg prod_r[PROD_W];
    reg acc_r[ACC_W];
    reg en_d1 = 1'b0;
    reg en_d2 = 1'b0;
    reg clr_d1 = 1'b0;
    reg clr_d2 = 1'b0;

    wire prod_ext[ACC_W];

    a_r := a;
    b_r := b;
    en_d1 := en;
    clr_d1 := clear;

    prod_r := a_r * b_r;
    en_d2 := en_d1;
    clr_d2 := clr_d1;

    prod_ext = ACC_W'(prod_r);
    if (clr_d2) {
        acc_r := if (en_d2) prod_ext else ACC_W'(0);
    } else if (en_d2) {
        acc_r := acc_r + prod_ext;
    }

    acc = acc_r;
}
```
