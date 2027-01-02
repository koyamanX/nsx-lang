<!-- SPDX-License-Identifier: Apache-2.0 -->
# NSX コード雛形・Edition 1.0 / 1.1 比較

## 1. 共有レジスタの `func_self` + 末尾 `alt` 集約パターン

複数経路から更新されるレジスタは `func_self` でイベントを発火し、モジュール末尾の単一 `alt` に優先順位付きで集約することで `E4032` / `V6001` を構造的に排除する。

```nsx
// SPDX-License-Identifier: Apache-2.0
declare SatAccum {
    param_int W = 8;
    input step[W];
    func_in clear();
    func_in add_step(step);
    output value[W];
}

module SatAccum {
    reg acc[W] = 0;
    wire req_step[W];
    func_self do_clear();
    func_self do_add(req_step);

    func clear {
        do_clear();
    }

    func add_step {
        do_add(step);
    }

    alt {
        do_clear:
        acc := 0;
        do_add: {
            wire wide_sum[W + 1];
            wire sat_max[W];
            wide_sum = (W + 1)'(acc) + (W + 1)'(req_step);
            sat_max = ~W'(0);
            acc := if (wide_sum[W]) sat_max else wide_sum[W - 1 : 0];
        }
    }

    value = acc;
}
```

## 2. `Struct reg` パイプライン `proc` とステージ内 `state` サブFSM

- パイプラインレジスタは `struct` と `Struct reg` で定義し、`proc_name` へ渡す（`wire` は禁止：`NSX-5.3-027`）。
- `func_self` は次値の計算・`return` のみ行い、次段 `proc(...)` / `finish()` は必ず `proc` 本体から直接呼ぶ（`NSX-4.2-014`）。
- `goto` を含む状態遷移分岐には `alt` の `else:` ではなく `if / else` を使う（`W5004` 対策）。

```nsx
// SPDX-License-Identifier: Apache-2.0
struct PipeReg {
    pc[16];
    op[8];
};

declare PipeCore {
    input start_pc[16];
    input start_op[8];
    input mem_ack;
    func_in kick(start_pc, start_op);
    output busy;
    output last_pc[16];
}

module PipeCore {
    PipeReg reg ex_reg = { 16'd0, 8'd0 };
    reg pc_out[16] = 16'd0;
    wire npc_arg[16];
    wire npc_ret[16];
    func_self calc_next_pc(npc_arg): npc_ret;
    proc_name Exec(ex_reg);

    func calc_next_pc {
        return npc_arg + 16'd4;
    }

    func kick {
        PipeReg wire init_pkt;
        init_pkt = { start_pc, start_op };
        Exec(init_pkt);
    }

    proc Exec {
        state_name ST_WAIT;
        state_name ST_DONE;
        first_state ST_WAIT;

        state ST_WAIT {
            if (mem_ack) {
                pc_out := calc_next_pc(ex_reg.pc);
                goto ST_DONE;
            }
        }

        state ST_DONE {
            if (ex_reg.op == 8'h00) {
                goto ST_WAIT;
                finish();
            } else {
                pc_out := ex_reg.pc;
                goto ST_WAIT;
                finish();
            }
        }
    }

    busy = Exec;
    last_pc = pc_out;
}
```

## 3. Block RAM 推論向け 1R1W 同期 `mem`（明示インデックス + Write-First）

- 上位ビットを含むバスアドレスから `ADDR_W` 幅の `wire` を明示的に切り出してから添字に使い、`W5003`（暗黙幅切り詰め）と `V6004`（範囲外アクセス）を防ぐ。
- リセットなし `mem` と同期レジスタ読出しで Block RAM 推論に乗せ、同一アドレス同時読み書きは `if (we & (w_idx == r_idx))` で決定論的にバイパスする。

```nsx
// SPDX-License-Identifier: Apache-2.0
declare SyncSram1R1W {
    param_int DATA_W = 32;
    param_int ADDR_W = 4;
    input we;
    input waddr_raw[ADDR_W + 2];
    input wdata[DATA_W];
    input re;
    input raddr_raw[ADDR_W + 2];
    output rdata[DATA_W];
}

module SyncSram1R1W {
    mem ram[1 << ADDR_W][DATA_W];
    reg rdata_r[DATA_W] = 0;
    wire w_idx[ADDR_W];
    wire r_idx[ADDR_W];

    w_idx = waddr_raw[ADDR_W - 1 : 0];
    r_idx = raddr_raw[ADDR_W - 1 : 0];

    if (we) {
        ram[w_idx] := wdata;
    }
    if (re) {
        rdata_r := if (we & (w_idx == r_idx)) wdata else ram[r_idx];
    }

    rdata = rdata_r;
}
```

## 4. 自己検証 `simulation` テストベンチと `nsx.toml`

- デフォルト構成と非デフォルトパラメータ構成を両方インスタンス化して検証する。
- 期待値不一致は `_stop(...)`、全項目通過時は `_finish()` で終了する。

```nsx
// SPDX-License-Identifier: Apache-2.0
declare TbSatAccum simulation {
}

module TbSatAccum {
    SatAccum dut_def;
    SatAccum dut_narrow(W = 4);
    reg cyc[4] = 4'd0;

    cyc := cyc + 4'd1;

    if (cyc == 4'd0) {
        dut_def.add_step(8'd200);
        dut_narrow.add_step(4'd10);
    } else if (cyc == 4'd1) {
        dut_def.add_step(8'd100);
        dut_narrow.add_step(4'd10);
    } else if (cyc == 4'd2) {
        if (dut_def.value != 8'd255) {
            _stop("dut_def saturation mismatch: %d", dut_def.value);
        }
        if (dut_narrow.value != 4'd15) {
            _stop("dut_narrow saturation mismatch: %d", dut_narrow.value);
        }
        dut_def.clear();
        dut_def.add_step(8'd5);
        dut_narrow.clear();
    } else if (cyc == 4'd3) {
        if (dut_def.value != 8'd0) {
            _stop("clear priority mismatch: %d", dut_def.value);
        }
        if (dut_narrow.value != 4'd0) {
            _stop("narrow clear mismatch: %d", dut_narrow.value);
        }
        _display("TbSatAccum PASS");
        _finish();
    }
}
```

```toml
[package]
name = "my_rtl"
version = "0.1.0"
edition = "1.0"

[build]
sources = ["src/sat_accum.nsx"]
top = "SatAccum"

[test]
sources = ["tests/tb_sat_accum.nsx"]
```

## 5. Edition 1.0 と Edition 1.1 の構文対照表

> **NSX 1.0.x 環境の注意**: `nsx --version` が `1.0.*` のツールチェーンは **`Edition 1.0` 列（`edition = "1.0"`）のみをサポート**します。`Edition 1.1` 列の構文は NSX 1.1+ かつ `edition = "1.1"` のプロジェクトでのみ使用してください。

| 目的 | Edition 1.0（`edition = "1.0"`） | Edition 1.1（`edition = "1.1"` / NSX 1.1+） |
| --- | --- | --- |
| モジュールパラメータ | `declare M { param_int W = 32; ... }`、`M u(W = 16);` | `declare M<const W = 32> { ... }`、`M<16> u;` |
| 型付きビット幅・メモリ | `reg r[W] = 0;`、`mem m[D][W];` | `bit<W> reg r = 0;`、`T mem m[D];` |
| 幅導出・コンパイル時定数 | `param_int` + 定数式（`1 << ADDR_W` 等） | `const PTR_W = if (DEPTH > 1) _clog2(DEPTH) else 1;` |
| 純粋組合せ関数 | 戻り値付き `func_self f(a): r;` または中間 `wire` | `const func f(bit<W> x) : bit<W> { bit<W> variable t = x; ... }` |
| 列挙型・網羅分岐 | 定数 + `alt` / `any` / `if-else` | `enum Op : bit<2> { ... }` + `match (op) { ... }` |
| 宣言の共有・名前空間 | `#include "pkg.nsxh"` | `pub` 宣言 + `import pkg::Sym;` |
| 純粋 NSL 出力 | N/A（そのまま NSL 互換サブセット） | `nsx build --emit-nsl` / `nsxc --emit-nsl out.nsl <input.nsx>` |
