<!-- SPDX-License-Identifier: Apache-2.0 -->
# 第2章：バトンリレーで動く CPU パイプラインと除算器（`proc` と `.invoke`）

命令の解読と計算関数が揃ったら、次はそれをクロックに合わせて順番に動かす **CPU の制御部（パイプライン）** を作ります。

## 1. 普通の HDL で CPU 制御が複雑になりがちな理由と NSX の解決策

実際の CPU では、命令ごとに必要なクロック数がバラバラです：

- 足し算（`add`）は 1 サイクルで終わる
- 掛け算（`mul`）は配線を短くするため 3 サイクルに分けたい
- 割り算（`div`）は 1 ビットずつ計算するので 30 サイクル以上かかる
- メモリの読み書き（`lw` / `sw`）はバスの応答を待つ必要がある

これを手動の「状態番号」と `valid` / `busy` / `stall` フラグで管理すると、フラグの消し忘れひとつで 2 つの命令が同じレジスタへ同時書き込みする難解なバグが起きます。

NSX では、各ステージを **専用レジスタを引数に持つ手続き（`proc_name`）** として宣言し、リレー走のようにバトンを渡すだけでこの問題を解消します：

```text
// chibiV/src/cpu.nsx 抜粋：各 proc_name が自身のステージレジスタを 1 対 1 で所有
proc_name fetch_stage(pc);
proc_name if_wait_stage();
proc_name decode_stage(id_insn);
proc_name reg_stage(rr_insn, rr_imm);
proc_name exec_stage(ex_reg);
proc_name mul_stage(mul_reg);
proc_name mul_add_stage(mul_add);
proc_name mul_fin_stage(mul_fin);
proc_name div_stage(div_rd);
proc_name xlat_stage(xreq);
proc_name mem_stage(mem_req);
proc_name mem_done_stage(mem_done);
proc_name wb_stage(wb_rd, wb_val, wb_npc, wb_ret);
```

- ある `proc` の中から `wb_stage(rd, alu_out, pc_plus4, 1'b1)` と次のステージを呼ぶと、**次段のレジスタへデータが引き渡されると同時に、現段の `proc` がサイクル末尾で自動停止** します。
- 命令が割り算なら `div_stage(ex_rd)`、掛け算なら `mul_stage(...)`、メモリ参照なら `xlat_stage(...)` へバトン先を切り替えるだけなので、手動の `valid` 管理は一切不要です。

### 32 本のレジスタファイルを `mem` 2 バンクで持つ理由

RISC-V 命令は 1 回で 2 本のレジスタ（`rs1` と `rs2`）を同時に読みます。`Rv32Core` では 32 本×32 ビットのレジスタファイルを 2 つのメモリ `mem rf_a[32][32]`・`mem rf_b[32][32]` に複製して同じ値を書き込み、読出しを 2 ポート同時に行います：

```text
// chibiV/src/cpu.nsx 抜粋
rf_rs1_raw := rf_a[id_insn[19 : 15]];
rf_rs2_raw := rf_b[id_insn[24 : 20]];
...
proc wb_stage {
    if (wb_rd != REG_ZERO) {
        rf_a[wb_rd] := wb_val;
        rf_b[wb_rd] := wb_val;
    }
    minstret := if (wb_ret) inc64(minstret) else minstret;
    fetch_stage(wb_npc);
}
```

- `decode_stage` でアドレスを出し、次の `reg_stage` で読み出した値を受け取ります（`x0` は仕様上つねに `0` なので、番号が `REG_ZERO` のときだけ `32'd0` に置き換えます）。
- 32 本の通常 `reg` 配列ではなく `mem` を使うことで、FPGA 上でフリップフロップを大量消費せず内蔵 RAM ブロックへ綺麗に収まります。

### 呼び出し元を止めない `.invoke(...)` と 3 段掛け算パイプライン

- **`.invoke(...)` でバス読出しを並行起動する**：命令フェッチやメモリアクセスでバス読出しを依頼するときは `bus_rd.invoke(addr)` と書きます。通常の `proc` 呼び出しと違って **呼び出し元を終了させずに別の `proc` を起動できる** ため、呼び出し元はそのまま `if (bus_resp) { ... }` で応答を待てます。
- **3 段掛け算パイプライン**：32×32 ビットの乗算をそのまま 1 サイクルで計算すると回路が遅くなるため、`mul_stage`（16×16 の部分積 4 本）→ `mul_add_stage`（加算）→ `mul_fin_stage`（符号調整）の 3 つの `proc` に分けるだけで簡単にパイプライン化できます。

## 2. 筆算そのままに書ける多サイクル除算器 `IntDiv<const W = 32>`（`src/div32.nsx`）

2 進数の割り算は、学校で習う筆算と同じように「1 ビット下ろして引けるか試す」を 32 回繰り返すことで小さな回路として実装できます。`chibiV/src/div32.nsx` は、これを **たった 80 行・幅パラメータ付き** で実装したモジュールです：

- **ジェネリック幅 `<const W = 32>`**：`_clog2(W + 1)` でカウンタ幅を自動計算するため、同じコードのまま 8 ビット・16 ビット・32 ビット除算器として使い回せます。
- **RISC-V 特有の例外なしルールも 1 サイクルで処理**：RISC-V では 0 で割っても例外を投げず全ビット 1（`-1`）を返し、最小負数 ÷ `-1` のオーバーフローも最小負数を返す決まりです。`func start` の先頭でこの 2 ケースだけ 1 サイクルで `emit_result(...)` へ直行させます。
- **3 段 `proc` リレー**：通常ケースは `run_step`（`W` サイクルの 1 ビット減算ループ）→ `neg_step`（符号復元）→ `emit_result`（`done(out_reg); finish();`）と流すだけで完了します。
- **再起動ガード**：`if (~(run_step | neg_step | emit_result))` の 1 行により、計算中に二重起動されてもレジスタが壊れないことが `nsx verify --prove` で即座に証明されます。

以下は `chibiV/src/div32.nsx` 本体（＋最上位ラッパ `IntDiv32`）と、符号付き `DIV`/`REM`・ゼロ除算・オーバーフロー・8 ビット版 `IntDiv<8>` を検証するテストベンチです。

<!-- nsx-doc-test: edition=1.1 group=rv-ch02-div path=src/IntDiv.nsx top=IntDiv32 verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
// Parameterized W-bit RISC-V M-extension divider/remainder using func_in, func_out, and proc relay

declare IntDiv<const W = 32> {
    input dividend[W];
    input divisor[W];
    input is_signed;
    input is_rem;
    output result[W];
    func_in start(dividend, divisor, is_signed, is_rem);
    func_out done(result);
}

module IntDiv<const W = 32> {
    const CNT_W = _clog2(W + 1);
    const bit<W> SIGN_MIN = W'(1) << (W - 1);
    const bit<W> ALL_ONES = ~W'(0);

    reg step_cnt[CNT_W] = 0;
    reg quot_reg[W] = 0;
    reg rem_reg[W] = 0;
    reg div_reg[W] = 0;
    reg res_neg = 1'b0;
    reg rem_sel = 1'b0;
    reg neg_val[W] = 0;
    reg neg_sign = 1'b0;
    reg out_reg[W] = 0;

    proc_name run_step(step_cnt, quot_reg, rem_reg, div_reg, res_neg, rem_sel);
    proc_name neg_step(neg_val, neg_sign);
    proc_name emit_result(out_reg);

    func start {
        wire dividend_neg;
        wire divisor_neg;
        dividend_neg = is_signed & dividend[W - 1];
        divisor_neg = is_signed & divisor[W - 1];

        if (~(run_step | neg_step | emit_result)) {
            if ((divisor == W'(0)) | (is_signed & (dividend == SIGN_MIN) & (divisor == ALL_ONES))) {
                emit_result(if (divisor == W'(0))(if (is_rem) dividend else ALL_ONES)
                    else(if (is_rem) W'(0) else SIGN_MIN));
            } else {
                run_step(CNT_W'(W),
                    if (dividend_neg)(W'(0) - dividend) else dividend,
                    W'(0),
                    if (divisor_neg)(W'(0) - divisor) else divisor,
                    if (is_rem) dividend_neg else(dividend_neg ^ divisor_neg),
                    is_rem);
            }
        }
    }

    proc run_step {
        wire trial_rem[W + 1];
        wire trial_diff[W + 1];
        wire next_rem[W];
        wire next_quot[W];

        trial_rem = { 1'b0, rem_reg[W - 2 : 0], quot_reg[W - 1] };
        trial_diff = trial_rem - { 1'b0, div_reg };
        next_rem = if (~trial_diff[W]) trial_diff[W - 1 : 0] else trial_rem[W - 1 : 0];
        next_quot = { quot_reg[W - 2 : 0], ~trial_diff[W] };

        if (step_cnt == CNT_W'(1)) {
            neg_step(if (rem_sel) next_rem else next_quot, res_neg);
        } else {
            run_step(step_cnt - CNT_W'(1), next_quot, next_rem, div_reg, res_neg, rem_sel);
        }
    }

    proc neg_step {
        emit_result(if (neg_sign)(W'(0) - neg_val) else neg_val);
    }

    proc emit_result {
        done(out_reg);
        finish();
    }
}

// 32 ビット構成を最上位モジュールとして実体化（Web Studio / SMT 検証用トップ）
declare IntDiv32 {
    input dividend[32];
    input divisor[32];
    input is_signed;
    input is_rem;
    output result[32];
    func_in start(dividend, divisor, is_signed, is_rem);
    func_out done(result);
}

module IntDiv32 {
    IntDiv<32> u_div;

    func start {
        u_div.start(dividend, divisor, is_signed, is_rem);
    }

    func u_div.done {
        done(u_div.result);
    }
}
```

::: details 同梱テストベンチ（tests/TbIntDiv.nsx — 32bit 境界ケース＋非デフォルト IntDiv&lt;8&gt;）
<!-- nsx-doc-test: edition=1.1 group=rv-ch02-div path=tests/TbIntDiv.nsx -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare TbIntDiv simulation {}

module TbIntDiv {
    IntDiv32 dut32;
    IntDiv<8> dut8;
    reg cyc[10] = 10'd0;

    state_name S_DIV_START;
    state_name S_DIV_WAIT;
    state_name S_REM_START;
    state_name S_REM_WAIT;
    state_name S_ZERO_START;
    state_name S_ZERO_WAIT;
    state_name S_OVF_START;
    state_name S_OVF_WAIT;
    state_name S_W8_START;
    state_name S_W8_WAIT;
    first_state S_DIV_START;

    cyc := cyc + 10'd1;
    if (cyc == 10'd300) {
        _stop("TbIntDiv timeout");
    }

    // 1. 符号付き DIV: -100 / 7 == -14 (0xFFFF_FFF2)
    state S_DIV_START {
        dut32.start(32'hFFFF_FF9C, 32'd7, 1'b1, 1'b0);
        goto S_DIV_WAIT;
    }
    state S_DIV_WAIT {
        if (dut32.done) {
            if (dut32.result != 32'hFFFF_FFF2) _stop("DIV mismatch: 0x%x", dut32.result);
            goto S_REM_START;
        }
    }

    // 2. 符号付き REM: -100 % 7 == -2 (0xFFFF_FFFE)
    state S_REM_START {
        dut32.start(32'hFFFF_FF9C, 32'd7, 1'b1, 1'b1);
        goto S_REM_WAIT;
    }
    state S_REM_WAIT {
        if (dut32.done) {
            if (dut32.result != 32'hFFFF_FFFE) _stop("REM mismatch: 0x%x", dut32.result);
            goto S_ZERO_START;
        }
    }

    // 3. ゼロ除算（1 サイクル即答）: 123 / 0 == 0xFFFF_FFFF
    state S_ZERO_START {
        dut32.start(32'd123, 32'd0, 1'b0, 1'b0);
        goto S_ZERO_WAIT;
    }
    state S_ZERO_WAIT {
        if (dut32.done) {
            if (dut32.result != 32'hFFFF_FFFF) _stop("DIV0 mismatch: 0x%x", dut32.result);
            goto S_OVF_START;
        }
    }

    // 4. 符号付きオーバーフロー（1 サイクル即答）: 0x8000_0000 / -1 == 0x8000_0000
    state S_OVF_START {
        dut32.start(32'h8000_0000, 32'hFFFF_FFFF, 1'b1, 1'b0);
        goto S_OVF_WAIT;
    }
    state S_OVF_WAIT {
        if (dut32.done) {
            if (dut32.result != 32'h8000_0000) _stop("OVF mismatch: 0x%x", dut32.result);
            goto S_W8_START;
        }
    }

    // 5. 非デフォルト幅 IntDiv<8>: 200 / 13 == 15
    state S_W8_START {
        dut8.start(8'd200, 8'd13, 1'b0, 1'b0);
        goto S_W8_WAIT;
    }
    state S_W8_WAIT {
        if (dut8.done) {
            if (dut8.result != 8'd15) _stop("IntDiv<8> mismatch: %d", dut8.result);
            _display("TbIntDiv PASS (cycles=%d)", cyc);
            _finish();
        }
    }
}
```
:::

<StudioLink target="rv-ch02-div" edition="1.1" title="RISC-V 第2章-A: IntDiv32（SMT 形式証明 PROVED）" top="IntDiv32" autorun="verify" expect-verify="PROVED" label="▶ Web Studio で IntDiv の SMT 安全性証明を確認" />

<StudioLink target="rv-ch02-div" edition="1.1" title="RISC-V 第2章-B: IntDiv32（除算リレー波形）" top="IntDiv32" autorun="sim" label="▶ Web Studio で M 拡張除算器の波形を確認" />

[次章](./03-priv-csr-and-sv32-mmu.md)では、Linux 起動の核心となる `M / S / U` 特権モード・CSR 競合集約、および `proc xlat_stage` の中に埋め込まれた `Sv32` 2 段ハードウェアページウォーカーを解説します。
