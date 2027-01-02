<!-- SPDX-License-Identifier: Apache-2.0 -->
# 第3章：OS を動かす仕組み：特権モード・競合を防ぐ `alt`・仮想メモリ MMU

電卓のように計算できるだけの CPU と、Linux のような本格 OS が動く CPU には、大きく 2 つの違いがあります。

1. **特権モードとトラップ（権限保護と割り込み）**：一般アプリは制限付きの **User（`U`）モード**、OS カーネルは **Supervisor（`S`）モード**、起動ファームウェアは **Machine（`M`）モード** で動きます。タイマ割り込みやシステムコール（`ecall`）が起きると、CPU は今の `PC` と原因を専用の制御レジスタ（**CSR**）に記録して OS のハンドラへジャンプします。
2. **仮想メモリ（`Sv32` MMU と TLB）**：各アプリに独立したメモリ空間を見せるため、アプリが使う **仮想アドレス** をメモリ上の変換表（**ページテーブル**）を引いて **物理アドレス** へ自動変換し、直近の結果を高速キャッシュ（**TLB**）に覚えておきます。

本章では、この 2 つを NSX の `struct`・`alt`・`proc` 内 `state` でどう明快かつ競合ゼロに設計するかを紹介します。

## 1. 特権トラップ設定を `struct` と `const func` でスッキリまとめる

M モードと S モードは「ジャンプ先（`tvec`）・戻り先（`epc`）・原因（`cause`）・付加情報（`tval`）」など同じ構成の CSR を 1 組ずつ持ちます。`chibiV` ではこれを `struct TrapBank` にまとめて `m_trap` / `s_trap` として宣言し、トラップ突入・復帰時のステータス更新（`mstatus`）も純粋関数 `const func` へ切り出しています：

```text
// chibiV/src/isa.nsx 抜粋：トラップ突入・復帰時の mstatus ビット更新を 1 箇所に集約
const func mstatus_on_trap(bit to_s, bit<2> cur_priv, bit<32> ms): bit<32> {
    // S-mode trap: SPP=cur_priv[0], SPIE=SIE, SIE=0; M-mode trap: MPP=cur_priv, MPIE=MIE, MIE=0
    return if (to_s) {
        ms[31 : 9], cur_priv[0], ms[7 : 6], ms[MSTATUS_SIE_BIT], ms[4 : 2], 1'b0, ms[0]
    } else {
        ms[31 : 13], cur_priv, ms[10 : 8], ms[MSTATUS_MIE_BIT], ms[6 : 4], 1'b0, ms[2 : 0]
    };
}

const func mstatus_on_xret(bit is_m, bit<32> ms): bit<32> {
    // MRET: MIE=MPIE, MPIE=1, MPP=PRIV_U; SRET: SIE=SPIE, SPIE=1, SPP=0, MPRV=0
    return if (is_m) {
        ms[31 : 18], (ms[MSTATUS_MPP_HI : MSTATUS_MPP_LO] == PRIV_M) & ms[MSTATUS_MPRV_BIT],
        ms[16 : 13], PRIV_U, ms[10 : 8], 1'b1, ms[6 : 4], ms[MSTATUS_MPIE_BIT], ms[2 : 0]
    } else {
        ms[31 : 18], 1'b0, ms[16 : 9], 1'b0, ms[7 : 6], 1'b1, ms[4 : 2], ms[MSTATUS_SPIE_BIT],
        ms[0]
    };
}
```

## 2. 複数箇所から触る共有状態は末尾の `alt` 1 箇所に集めてバグを根絶

特権状態（`priv_mode`・`mstatus`・各 CSR）や TLB の有効フラグ（`tlb_valid`）、アトミック予約フラグ（`lr_valid`）は、CPU 内のあちこちのステージから書き換え要求が飛びます。各ステージで直接 `:=` すると、「同じクロックに 2 箇所から書き込んで値が壊れる」という CPU 設計で最もデバッグしにくいバグ（`V6001`）が起きやすくなります。

NSX では、各ステージは `func_self` のイベント（`fill_tlb`・`flush_tlb` 等）を鳴らすだけにとどめ、実際のレジスタ更新を **モジュール末尾の `alt { ... }` 1 箇所に優先順位順で並べる** ことで解決します：

```text
// chibiV/src/cpu.nsx 抜粋：共有状態の更新を優先順位付き alt に 1 箇所集約
alt {
    flush_tlb | (csr_stage & csr_req.we & (csr_req.addr == CsrAddr::SATP)): tlb_valid := TLB_ENTRIES'(0);
    fill_tlb: tlb_valid := tlb_valid | (TLB_ENTRIES'(1) << fill_idx);
}

alt {
    trap_commit | xret_stage | clear_lr: lr_valid := 1'b0;
    acquire_lr: {
        lr_valid := 1'b1;
        lr_paddr := lr_addr_w;
    }
}

alt {
    trap_commit: { ... }
    xret_stage:  { ... }
    csr_stage & csr_req.we: { match (csr_req.addr) { ... } }
}
```

「TLB フラッシュはリフィルより優先」「トラップ突入は CSR 書き込みより優先」というルールをそのまま上から書くだけで、`nsx verify --prove` が全サイクルにわたって競合ゼロを数学的に証明してくれます。

## 3. `proc` の中に状態機械（`state`）を入れて 2 段ページテーブルを辿る

RISC-V の 32 ビット仮想メモリ（**`Sv32`**）は、32 ビットの仮想アドレスを「上位 10 ビット（L1 目次）＋中位 10 ビット（L0 目次）＋下位 12 ビット（4 KiB ページ内オフセット）」に分けて 2 段階で物理アドレスを引きます（L1 だけで完結する 4 MiB 大ページ（メガページ）もあります）。

NSX では、`proc xlat_stage` の **中に小さな 5 状態 FSM をそのまま閉じ込められる** ため、アドレス変換の細かい手順が CPU 全体の制御と混ざりません：

1. **`XL_REQ`**：MMU が有効（`satp[31] == 1` かつ M モード以外）かを確認。無効なら変換せずバイパス、有効なら TLB 確認（`XL_TLB`）へ。
2. **`XL_TLB`**：キャッシュ `tlb_mem` から同期読出ししたエントリを受け取り `XL_CHK` へ。
3. **`XL_CHK`**：純粋関数 `sv32_xlat` で「キャッシュに当たったか？」「読取り・書込み・実行の権限があるか？」を一括判定。
   - **ヒット＆権限 OK**：物理アドレスを返して完了。
   - **権限違反**（例：読取専用ページへの書き込み）：ページフォルト例外を発生。
   - **キャッシュミス**：メモリから L1 目次を読みに行って `PTW_L1` へ。
4. **`PTW_L1`**：読んだ L1 エントリが次段へのポインタなら L0 目次を読みに行って `PTW_L0` へ、4 MiB 大ページなら TLB に登録（`fill_tlb`）して `XL_REQ` でやり直し。
5. **`PTW_L0`**：読んだ L0 エントリの権限が正しければ TLB に登録して `XL_REQ` へ、不正ならページフォルト。

## 4. 実践回路：Sv32 TLB＋2 段ページウォーカーを単体で動かす（`Sv32MmuDemo`）

以下は `chibiV` の仮想メモリ部を抜き出した単体モジュールです。テストベンチでは **初回ミス時の 2 段テーブル探索 → 2 回目の高速 TLB ヒット → 読取専用ページへの書込み違反検出（Store Page Fault = 15） → 4 MiB 大ページ変換 → `SFENCE.VMA` による TLB 全消去後の再探索** をすべて確認できます。

<!-- nsx-doc-test: edition=1.1 group=rv-ch03-mmu path=src/Sv32MmuDemo.nsx top=Sv32MmuDemo verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
// chibiV から抽出したパラメータ化 Sv32 TLB + 5 状態ハードウェアページウォーカー

enum AccKind: bit<2> {
    FETCH = 2'd0,
    LOAD = 2'd1,
    STORE = 2'd2
}

const bit<2> PRIV_U = 2'b00;
const bit<2> PRIV_M = 2'b11;
const SATP_MODE_SV32_BIT = 31;

const bit<4> PTE_PTR_RWXV = 4'b0001;
const PTE_V_BIT = 0;
const PTE_R_BIT = 1;
const PTE_W_BIT = 2;
const PTE_X_BIT = 3;
const PTE_U_BIT = 4;
const PTE_A_BIT = 6;
const PTE_D_BIT = 7;

const bit<32> EXC_INST_PAGE_FAULT = 32'd12;
const bit<32> EXC_LOAD_PAGE_FAULT = 32'd13;
const bit<32> EXC_STORE_PAGE_FAULT = 32'd15;

struct WalkReq {
    AccKind acc;
    priv[2];
    vaddr[32];
};

const func sv32_perm_ok(AccKind acc, bit<2> eff_priv, bit sum, bit mxr, bit<8> flags): bit {
    bit variable priv_ok = if (eff_priv == PRIV_U) flags[PTE_U_BIT]
        else if (acc == AccKind::FETCH)(~flags[PTE_U_BIT])
        else((~flags[PTE_U_BIT]) | sum);
    bit variable acc_ok = match (acc) {
        AccKind::FETCH: flags[PTE_X_BIT],
        AccKind::LOAD: flags[PTE_R_BIT] | (mxr & flags[PTE_X_BIT]),
        _: flags[PTE_R_BIT] & flags[PTE_W_BIT]
    };
    bit variable rw_valid = ~((~flags[PTE_R_BIT]) & flags[PTE_W_BIT]);
    bit variable ad_ok = flags[PTE_A_BIT] & ((acc != AccKind::STORE) | flags[PTE_D_BIT]);
    return flags[PTE_V_BIT] & rw_valid & priv_ok & acc_ok & ad_ok;
}

const func sv32_xlat<const TAG_W = 18>(bit mmu_en, bit vbit, bit<1 + TAG_W + 30> entry,
    bit<32> vaddr, AccKind acc, bit<2> priv, bit sum, bit mxr): bit<34> {
    bit variable hit = vbit & (entry[29 + TAG_W : 30] == vaddr[31 : 32 - TAG_W]);
    bit<32> variable paddr = if (~mmu_en) vaddr
        else if (~vbit) 32'd0
        else if (entry[30 + TAG_W]) { entry[27 : 18], vaddr[21 : 0] }
        else { entry[27 : 8], vaddr[11 : 0] };
    return { paddr, mmu_en & (~hit),
        mmu_en & hit & (~sv32_perm_ok(acc, priv, sum, mxr, entry[7 : 0])) };
}

const func pf_cause(AccKind acc): bit<32> {
    return match (acc) {
        AccKind::FETCH: EXC_INST_PAGE_FAULT,
        AccKind::LOAD: EXC_LOAD_PAGE_FAULT,
        _: EXC_STORE_PAGE_FAULT
    };
}

declare Sv32Mmu<const TLB_ENTRIES = 4> {
    input satp[32];
    input mstatus_sum;
    input mstatus_mxr;
    input req_vaddr[32];
    input AccKind req_acc;
    input req_priv[2];
    input ptw_rdata[32];
    output ptw_raddr[32];
    output resp_paddr[32];
    output resp_fault;
    output resp_cause[32];
    func_in translate(req_vaddr, req_acc, req_priv);
    func_in sfence_vma();
    func_in ptw_valid(ptw_rdata);
    func_out ptw_read(ptw_raddr);
    func_out xlat_done(resp_paddr, resp_fault, resp_cause);
}

module Sv32Mmu<const TLB_ENTRIES = 4> {
    const TLB_IDX_W = _clog2(TLB_ENTRIES);
    const TLB_TAG_W = 20 - TLB_IDX_W;
    const TLB_DATA_W = 1 + TLB_TAG_W + 30;

    mem tlb_mem[TLB_ENTRIES][TLB_DATA_W];
    reg tlb_rd_raw[TLB_DATA_W] = 0;
    reg tlb_rd_r[TLB_DATA_W] = 0;
    reg tlb_valid[TLB_ENTRIES] = 0;
    reg tlb_v_raw = 1'b0;
    reg tlb_v_r = 1'b0;

    WalkReq reg wreq = WalkReq'(0);
    proc_name xlat_stage(wreq);

    wire fill_vaddr[32];
    wire fill_pte[32];
    wire fill_super;
    func_self fill_tlb(fill_vaddr, fill_pte, fill_super);
    func_self flush_tlb();

    wire tlb_ridx[TLB_IDX_W];
    wire fill_idx[TLB_IDX_W];

    tlb_ridx = wreq.vaddr[11 + TLB_IDX_W : 12];
    fill_idx = fill_vaddr[11 + TLB_IDX_W : 12];
    tlb_rd_raw := if (tlb_valid[tlb_ridx]) tlb_mem[tlb_ridx] else TLB_DATA_W'(0);
    tlb_v_raw := tlb_valid[tlb_ridx];

    func translate {
        if (~xlat_stage) {
            xlat_stage(WalkReq { acc = req_acc, priv = req_priv, vaddr = req_vaddr });
        }
    }

    func fill_tlb {
        tlb_mem[fill_idx] := {
            fill_super, fill_vaddr[31 : 12 + TLB_IDX_W], fill_pte[31 : 10], fill_pte[7 : 0]
        };
    }

    proc xlat_stage {
        state_name XL_REQ;
        state_name XL_TLB;
        state_name XL_CHK;
        state_name PTW_L1;
        state_name PTW_L0;
        first_state XL_REQ;

        state XL_REQ {
            if (~(satp[SATP_MODE_SV32_BIT] & (wreq.priv != PRIV_M))) {
                goto XL_CHK;
            } else {
                goto XL_TLB;
            }
        }

        state XL_TLB {
            tlb_rd_r := tlb_rd_raw;
            tlb_v_r := tlb_v_raw;
            goto XL_CHK;
        }

        state XL_CHK {
            wire xlat[34];
            xlat = sv32_xlat::<TLB_TAG_W>(satp[SATP_MODE_SV32_BIT] & (wreq.priv != PRIV_M),
                tlb_v_r, tlb_rd_r, wreq.vaddr, wreq.acc, wreq.priv, mstatus_sum, mstatus_mxr);

            if (xlat[1]) {
                ptw_read({ satp[19 : 0], wreq.vaddr[31 : 22], 2'b00 });
                goto PTW_L1;
            } else {
                goto XL_REQ;
                if (xlat[0]) {
                    flush_tlb();
                    xlat_done(32'd0, 1'b1, pf_cause(wreq.acc));
                } else {
                    xlat_done(xlat[33 : 2], 1'b0, 32'd0);
                }
                finish();
            }
        }

        state PTW_L1 {
            if (ptw_valid) {
                if (ptw_rdata[3 : 0] == PTE_PTR_RWXV) {
                    ptw_read({ ptw_rdata[29 : 10], wreq.vaddr[21 : 12], 2'b00 });
                    goto PTW_L0;
                } else if ((ptw_rdata[19 : 10] == 10'd0) &
                    sv32_perm_ok(wreq.acc, wreq.priv, mstatus_sum, mstatus_mxr, ptw_rdata[7 : 0])) {
                    fill_tlb(wreq.vaddr, ptw_rdata, 1'b1);
                    goto XL_REQ;
                } else {
                    goto XL_REQ;
                    xlat_done(32'd0, 1'b1, pf_cause(wreq.acc));
                    finish();
                }
            }
        }

        state PTW_L0 {
            if (ptw_valid) {
                goto XL_REQ;
                if (sv32_perm_ok(wreq.acc, wreq.priv, mstatus_sum, mstatus_mxr, ptw_rdata[7 : 0])) {
                    fill_tlb(wreq.vaddr, ptw_rdata, 1'b0);
                } else {
                    xlat_done(32'd0, 1'b1, pf_cause(wreq.acc));
                    finish();
                }
            }
        }
    }

    // 競合不在を保証する TLB 有効ビットの alt 集約
    alt {
        sfence_vma | flush_tlb: tlb_valid := TLB_ENTRIES'(0);
        fill_tlb: tlb_valid := tlb_valid | (TLB_ENTRIES'(1) << fill_idx);
    }
}

// 4 エントリ TLB 構成の最上位ラッパ
declare Sv32MmuDemo {
    input satp[32];
    input mstatus_sum;
    input mstatus_mxr;
    input req_vaddr[32];
    input AccKind req_acc;
    input req_priv[2];
    input ptw_rdata[32];
    output ptw_raddr[32];
    output resp_paddr[32];
    output resp_fault;
    output resp_cause[32];
    func_in translate(req_vaddr, req_acc, req_priv);
    func_in sfence_vma();
    func_in ptw_valid(ptw_rdata);
    func_out ptw_read(ptw_raddr);
    func_out xlat_done(resp_paddr, resp_fault, resp_cause);
}

module Sv32MmuDemo {
    Sv32Mmu<4> u_mmu;

    u_mmu.satp = satp;
    u_mmu.mstatus_sum = mstatus_sum;
    u_mmu.mstatus_mxr = mstatus_mxr;

    func translate {
        u_mmu.translate(req_vaddr, req_acc, req_priv);
    }
    func sfence_vma {
        u_mmu.sfence_vma();
    }
    func ptw_valid {
        u_mmu.ptw_valid(ptw_rdata);
    }
    func u_mmu.ptw_read {
        ptw_read(u_mmu.ptw_raddr);
    }
    func u_mmu.xlat_done {
        xlat_done(u_mmu.resp_paddr, u_mmu.resp_fault, u_mmu.resp_cause);
    }
}
```

::: details 同梱テストベンチ（tests/TbSv32MmuDemo.nsx）
<!-- nsx-doc-test: edition=1.1 group=rv-ch03-mmu path=tests/TbSv32MmuDemo.nsx -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare TbSv32MmuDemo simulation {}

module TbSv32MmuDemo {
    Sv32MmuDemo dut;

    reg ptw_pend = 1'b0;
    reg ptw_buf[32] = 32'd0;
    reg ptw_cnt[8] = 8'd0;
    reg cyc[10] = 10'd0;

    state_name T1_REQ;
    state_name T1_WAIT;
    state_name T2_HIT_REQ;
    state_name T2_HIT_WAIT;
    state_name T3_FAULT_REQ;
    state_name T3_FAULT_WAIT;
    state_name T4_SUPER_REQ;
    state_name T4_SUPER_WAIT;
    state_name T5_FLUSH;
    state_name T5_REWALK_REQ;
    state_name T5_REWALK_WAIT;
    first_state T1_REQ;

    // Sv32 有効 (mode=1), ルート L1 テーブル PA = 0x8000_2000 (PPN = 0x080002)
    dut.satp = 32'h8008_0002;
    dut.mstatus_sum = 1'b0;
    dut.mstatus_mxr = 1'b0;

    cyc := cyc + 10'd1;
    if (cyc == 10'd200) {
        _stop("TbSv32MmuDemo timeout");
    }

    // モックページテーブルメモリ応答（1 サイクル遅延）
    if (dut.ptw_read) {
        ptw_pend := 1'b1;
        ptw_cnt := ptw_cnt + 8'd1;
        ptw_buf := match (dut.ptw_raddr) {
            // L1[0x100]: L0 テーブル (PA 0x8000_3000) へのポインタ PTE (V=1)
            32'h8000_2400: 32'h2000_0C01,
            // L0[0x001]: 4 KiB リーフ PA 0x8000_5000 (V=1, R=1, W=0, A=1)
            32'h8000_3004: 32'h2000_1443,
            // L1[0x101]: 4 MiB メガページリーフ PA 0x8040_0000 (V=1, R=1, W=1, A=1, D=1)
            32'h8000_2404: 32'h2010_00C7,
            _: 32'd0
        };
    } else {
        ptw_pend := 1'b0;
    }

    if (ptw_pend) {
        dut.ptw_valid(ptw_buf);
    }

    // Test 1: コールドミス 4 KiB 2 段ウォーク (VA 0x4000_1800 -> PA 0x8000_5800)
    state T1_REQ {
        dut.translate(32'h4000_1800, AccKind::LOAD, 2'b01);
        goto T1_WAIT;
    }
    state T1_WAIT {
        if (dut.xlat_done) {
            if (dut.resp_fault | (dut.resp_paddr != 32'h8000_5800) | (ptw_cnt != 8'd2)) {
                _stop("T1 4KiB walk mismatch: pa=0x%x ptw=%d", dut.resp_paddr, ptw_cnt);
            }
            goto T2_HIT_REQ;
        }
    }

    // Test 2: 同一ページの 2 回目アクセス -> PTW を増やさず TLB ヒット
    state T2_HIT_REQ {
        dut.translate(32'h4000_1804, AccKind::LOAD, 2'b01);
        goto T2_HIT_WAIT;
    }
    state T2_HIT_WAIT {
        if (dut.xlat_done) {
            if (dut.resp_fault | (dut.resp_paddr != 32'h8000_5804) | (ptw_cnt != 8'd2)) {
                _stop("T2 TLB hit mismatch: pa=0x%x ptw=%d", dut.resp_paddr, ptw_cnt);
            }
            goto T3_FAULT_REQ;
        }
    }

    // Test 3: 読取専用ページへの STORE -> Store Page Fault (cause = 15)
    state T3_FAULT_REQ {
        dut.translate(32'h4000_1800, AccKind::STORE, 2'b01);
        goto T3_FAULT_WAIT;
    }
    state T3_FAULT_WAIT {
        if (dut.xlat_done) {
            if ((~dut.resp_fault) | (dut.resp_cause != EXC_STORE_PAGE_FAULT)) {
                _stop("T3 store fault mismatch: fault=%d cause=%d", dut.resp_fault, dut.resp_cause);
            }
            goto T4_SUPER_REQ;
        }
    }

    // Test 4: 4 MiB メガページ (VA 0x4041_2345 -> PA 0x8041_2345, L1 のみ 1 回ウォーク)
    state T4_SUPER_REQ {
        dut.translate(32'h4041_2345, AccKind::STORE, 2'b01);
        goto T4_SUPER_WAIT;
    }
    state T4_SUPER_WAIT {
        if (dut.xlat_done) {
            if (dut.resp_fault | (dut.resp_paddr != 32'h8041_2345) | (ptw_cnt != 8'd3)) {
                _stop("T4 superpage mismatch: pa=0x%x ptw=%d", dut.resp_paddr, ptw_cnt);
            }
            goto T5_FLUSH;
        }
    }

    // Test 5: SFENCE.VMA で TLB 全フラッシュ後、再ウォークが走ることを確認
    state T5_FLUSH {
        dut.sfence_vma();
        goto T5_REWALK_REQ;
    }
    state T5_REWALK_REQ {
        dut.translate(32'h4041_2345, AccKind::LOAD, 2'b01);
        goto T5_REWALK_WAIT;
    }
    state T5_REWALK_WAIT {
        if (dut.xlat_done) {
            if (dut.resp_fault | (dut.resp_paddr != 32'h8041_2345) | (ptw_cnt != 8'd4)) {
                _stop("T5 rewalk after sfence mismatch: ptw=%d", ptw_cnt);
            }
            _display("TbSv32MmuDemo PASS (ptw_reads=%d)", ptw_cnt);
            _finish();
        }
    }
}
```
:::

<StudioLink target="rv-ch03-mmu" edition="1.1" title="RISC-V 第3章-A: Sv32MmuDemo（SMT 形式証明 PROVED）" top="Sv32MmuDemo" autorun="verify" expect-verify="PROVED" label="▶ Web Studio で Sv32 MMU の SMT 安全性証明を確認" />

<StudioLink target="rv-ch03-mmu" edition="1.1" title="RISC-V 第3章-B: Sv32MmuDemo（2段ウォーク・メガページ・フォルト波形）" top="Sv32MmuDemo" autorun="sim" label="▶ Web Studio で Sv32 ページウォーク波形を確認" />

[次章](./04-soc-verification-and-linux.md)では、`Clint`・`Uart8250`・外部 RAM を統合する `ChibiVSoc` のバス設計、SoC 全体の SMT 形式証明、および Verilator 上での未改変 Linux 5.11 ブート手順を学びます。
