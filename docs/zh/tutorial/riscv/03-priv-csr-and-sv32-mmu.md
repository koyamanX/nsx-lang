<!-- SPDX-License-Identifier: Apache-2.0 -->
# 第3章：支撑操作系统的机制：特权模式、防冲突 `alt` 与虚拟内存 MMU

只会算术的简易 CPU 与能够启动 Linux 的 CPU，核心差距在于两项硬件机制：

1. **特权模式与异常/中断（权限保护）**：普通应用运行在受限的 **User（`U`）模式**，防止程序错误破坏内核；操作系统内核运行在 **Supervisor（`S`）模式**，启动固件运行在 **Machine（`M`）模式**。当定时器到点或应用发起系统调用（`ecall`）时，CPU 会把当前 `PC` 与原因记入专用控制寄存器（**CSR**）并跳转到内核处理入口。
2. **虚拟内存（`Sv32` MMU 与 TLB）**：为了让每个应用都看到独立的内存空间，硬件会通过内存中的两级目录表（**页表**）把 **虚拟地址** 自动翻译为真实的 **物理内存地址**，并把近期翻译结果缓存到高速表（**TLB**）中。

本章介绍如何用 NSX 的 `struct`、`alt` 与 `proc` 内嵌 `state` 将这两部分写得清晰且零写入冲突。

## 1. 用 `struct` 与纯组合 `const func` 整理特权 CSR

M 模式与 S 模式各自拥有结构完全相同的 6 个异常 CSR（入口地址 `tvec`、返回地址 `epc`、原因 `cause`、附加信息 `tval` 等）。`chibiV` 将其封装为 `struct TrapBank`（实例化为 `m_trap` 与 `s_trap`），并把进出异常时的 `mstatus` 位域更新提取为纯组合 `const func`：

```text
// 节选自 chibiV/src/isa.nsx：集中描述进入/退出异常时的 mstatus 位更新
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

## 2. 将多处改写的共享状态汇总到末尾 `alt` 根除冲突

特权级、`mstatus`、各类 CSR、TLB 有效位（`tlb_valid`）与原子保留标志（`lr_valid`）都可能被多个阶段修改。若分散在各处直接写 `:=`，极易出现 CPU 设计中最难排查的同周期多源写冲突（`V6001`）。

在 NSX 中，各阶段只需触发具名 `func_self` 事件（`fill_tlb`、`flush_tlb` 等），把所有共享寄存器的更新按优先级汇总到 **模块末尾的单一 `alt { ... }` 块**：

```text
// 节选自 chibiV/src/cpu.nsx：按优先级单点聚合共享寄存器更新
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

将“TLB 刷新优先于填充”“异常提交优先于 CSR 写”按顺序写下后，`nsx verify --prove` 即可在所有周期上数学证明零冲突。

## 3. 在 `proc` 内部嵌套状态机（`state`）遍历两级页表

RISC-V 的 32 位虚拟内存（**`Sv32`**）将 32 位虚拟地址划分为“高 10 位一级索引 + 中 10 位二级索引 + 低 12 位 4 KiB 页内偏移”（也支持只查一级目录的 4 MiB 大页）。

NSX 允许直接在 `proc xlat_stage` 内部嵌套一个 5 状态 FSM，使地址翻译逻辑自成一体：

1. **`XL_REQ`**：检查分页是否开启（`satp[31] == 1` 且非 M 模式）；未开启时直通物理地址，开启时进入 `XL_TLB`。
2. **`XL_TLB`**：接收同步缓存 `tlb_mem` 的读出表项并进入 `XL_CHK`。
3. **`XL_CHK`**：调用纯函数 `sv32_xlat` 一次性检查缓存命中与读写执行权限：
   - **命中且权限合法**：返回物理地址并结束。
   - **权限违例**（如写只读页）：抛出缺页异常。
   - **缓存缺失**：向内存读取一级页表项并进入 `PTW_L1`。
4. **`PTW_L1`**：若为指针项则继续读取二级页表进入 `PTW_L0`；若为有效的 4 MiB 大页则写入 TLB（`fill_tlb`）并返回 `XL_REQ` 重试。
5. **`PTW_L0`**：若为有效的 4 KiB 叶表项则写入 TLB 并返回 `XL_REQ`，否则抛出缺页异常。

## 4. 实战电路：独立运行 Sv32 TLB 与页表遍历器（`Sv32MmuDemo`）

下面是从 `chibiV` 中提取的独立 MMU 模块，测试平台依次验证：**冷缺失两级 4 KiB 页表遍历 → 再次访问 TLB 命中 → 只读页写触发 Store Page Fault（`15`） → 4 MiB 大页翻译 → `SFENCE.VMA` 清空 TLB 后重新遍历**。

<!-- nsx-doc-test: edition=1.1 group=rv-ch03-mmu path=src/Sv32MmuDemo.nsx top=Sv32MmuDemo verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
// 从 chibiV 提炼的参数化 Sv32 TLB + 5 状态硬件页表遍历器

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

    // 用单一 alt 块保证 TLB 有效位无写入冲突
    alt {
        sfence_vma | flush_tlb: tlb_valid := TLB_ENTRIES'(0);
        fill_tlb: tlb_valid := tlb_valid | (TLB_ENTRIES'(1) << fill_idx);
    }
}

// 4 表项 TLB 顶层封装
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

::: details 配套测试平台（tests/TbSv32MmuDemo.nsx）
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

    // 开启 Sv32 (mode=1)，根一级页表位于 PA 0x8000_2000 (PPN = 0x080002)
    dut.satp = 32'h8008_0002;
    dut.mstatus_sum = 1'b0;
    dut.mstatus_mxr = 1'b0;

    cyc := cyc + 10'd1;
    if (cyc == 10'd200) {
        _stop("TbSv32MmuDemo timeout");
    }

    // 模拟 1 周期延迟的页表存储器
    if (dut.ptw_read) {
        ptw_pend := 1'b1;
        ptw_cnt := ptw_cnt + 8'd1;
        ptw_buf := match (dut.ptw_raddr) {
            // L1[0x100]: 指向 PA 0x8000_3000 二级页表的指针 PTE (V=1)
            32'h8000_2400: 32'h2000_0C01,
            // L0[0x001]: 4 KiB 只读叶表项 PA 0x8000_5000 (V=1, R=1, W=0, A=1)
            32'h8000_3004: 32'h2000_1443,
            // L1[0x101]: 4 MiB 大页叶表项 PA 0x8040_0000 (V=1, R=1, W=1, A=1, D=1)
            32'h8000_2404: 32'h2010_00C7,
            _: 32'd0
        };
    } else {
        ptw_pend := 1'b0;
    }

    if (ptw_pend) {
        dut.ptw_valid(ptw_buf);
    }

    // Test 1: 冷缺失两级 4 KiB 页表遍历 (VA 0x4000_1800 -> PA 0x8000_5800)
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

    // Test 2: 同页二次访问 -> 不增加 PTW 次数，直接 TLB 命中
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

    // Test 3: 向只读页发起 STORE -> 触发 Store Page Fault (cause = 15)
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

    // Test 4: 4 MiB 大页 (VA 0x4041_2345 -> PA 0x8041_2345，仅一次 L1 读取)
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

    // Test 5: SFENCE.VMA 清空 TLB 后重新发起页表遍历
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

<StudioLink target="rv-ch03-mmu" edition="1.1" title="RISC-V 第3章-A: Sv32MmuDemo（SMT 形式化证明 PROVED）" top="Sv32MmuDemo" autorun="verify" expect-verify="PROVED" label="▶ 在 Web Studio 中验证 Sv32 MMU SMT 证明" />

<StudioLink target="rv-ch03-mmu" edition="1.1" title="RISC-V 第3章-B: Sv32MmuDemo（两级遍历与缺页波形）" top="Sv32MmuDemo" autorun="sim" label="▶ 在 Web Studio 中查看 Sv32 页表遍历波形" />

[最后一章](./04-soc-verification-and-linux.md)将讲解把 `Clint`、`Uart8250`、`syscon` 与外部 RAM 集成起来的 `ChibiVSoc` 总线设计、全芯片 SMT 证明以及 Verilator 上的未修改 Linux 5.11 启动流程。
