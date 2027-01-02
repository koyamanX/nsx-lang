<!-- SPDX-License-Identifier: Apache-2.0 -->
# コア＆パイプライン実装テンプレート集（Edition 1.1）

以下のテンプレートはすべて `edition = "1.1"` で `nsx fmt --check`・`nsx check`・`nsx lint --deny-warnings`・`nsx verify --prove`・`--emit-nsl` 再コンパイル通過を確認済みのリファレンス実装です。

---

## 1. 型安全ハンドシェイク ＋ `const func` ＋ 構造体 `wire` `func_self` ＋ 末尾 `alt` 集約

- `pub enum` + `#[exhaustive] match`（区切りは `:`）で全演算を網羅分岐
- 状態を持たない変換は `pub const func`（ローカルは `T variable`）
- モジュール内部の共通パケット変換は構造体型 `wire` を束縛した `func_self`（`NSX-1.3-019`）
- 共有レジスタ `last_pkt` の更新は `func_self` イベント経由で末尾の単一 `alt` に集約（`E4032` / `V6001` 排除）

```nsx
// SPDX-License-Identifier: Apache-2.0
pub enum FilterOp: bit<2> {
    Pass = 0,
    Inc = 1,
    Invert = 2,
    Drop = 3,
}

pub struct Packet<const DATA_W = 16> {
    valid;
    tag[4];
    data[DATA_W];
};

pub const func apply_data_op<const DATA_W = 16>(FilterOp op, bit<DATA_W> x): bit<DATA_W> {
    bit<DATA_W> variable inc_x = x + DATA_W'(1);
    #[exhaustive]
    return match (op) {
        FilterOp::Pass: x,
        FilterOp::Inc: inc_x,
        FilterOp::Invert: ~x,
        FilterOp::Drop: DATA_W'(0),
        _: DATA_W'(0),
    };
}

pub declare PacketFilter<const DATA_W = 16> {
    input FilterOp op;
    input Packet<DATA_W> in_pkt;
    func_in clear();
    func_in push(op, in_pkt);
    output Packet<DATA_W> out_pkt;
}

pub module PacketFilter<const DATA_W = 16> {
    Packet<DATA_W> reg last_pkt = 0;

    FilterOp wire xf_op;
    Packet<DATA_W> wire xf_in;
    Packet<DATA_W> wire xf_out;
    func_self transform(xf_op, xf_in): xf_out;

    Packet<DATA_W> wire upd_pkt;
    func_self do_clear();
    func_self do_update(upd_pkt);

    func transform {
        wire keep;
        keep = match (xf_op) {
            FilterOp::Drop: 1'b0,
            _: xf_in.valid,
        };
        return Packet::<DATA_W> {
            valid = keep,
            tag = xf_in.tag,
            data = apply_data_op::<DATA_W>(xf_op, xf_in.data),
        };
    }

    func clear {
        do_clear();
    }

    func push {
        do_update(transform(op, in_pkt));
    }

    alt {
        do_clear:
        last_pkt := Packet::<DATA_W> {
            valid = 1'b0,
            tag = 4'd0,
            data = DATA_W'(0),
        };
        do_update:
        last_pkt := upd_pkt;
    }

    out_pkt = last_pkt;
}
```

---

## 2. Ready バックプレッシャ完全切断 `SkidBuffer<T>`

- Carloni の 2 エントリ（`main_data` + `skid_data`）弾性バッファ。
- `in_ready = ~skid_valid`、`out_valid = main_valid`、`out_data = main_data` がすべてレジスタ出力のため、前方 `valid`・データと後方 `ready` の両方向で組合せパスを完全切断しつつ、スループット 1 item/cycle を維持する。
- ペイロード `main_data` / `skid_data` はリセットなし `T reg`、制御 `main_valid` / `skid_valid` はリセット付き `= 1'b0`。

```nsx
// SPDX-License-Identifier: Apache-2.0
pub declare SkidBuffer<T = bit<32>> {
    input in_valid;
    input T in_data;
    output in_ready;
    output out_valid;
    output T out_data;
    input out_ready;
}

pub module SkidBuffer<T = bit<32>> {
    reg main_valid = 1'b0;
    reg skid_valid = 1'b0;
    T reg main_data;
    T reg skid_data;

    wire accept_in;
    wire fire_out;
    wire stall_out;

    in_ready = ~skid_valid;
    out_valid = main_valid;
    out_data = main_data;

    accept_in = in_valid & ~skid_valid;
    fire_out = main_valid & out_ready;
    stall_out = main_valid & ~out_ready;

    if (skid_valid) {
        if (out_ready) {
            main_valid := 1'b1;
            main_data := skid_data;
            skid_valid := 1'b0;
        }
    } else if (accept_in) {
        if (stall_out) {
            skid_valid := 1'b1;
            skid_data := in_data;
        } else {
            main_valid := 1'b1;
            main_data := in_data;
        }
    } else if (fire_out) {
        main_valid := 1'b0;
    }
}
```

---

## 3. `Struct reg` パイプライン `proc` リレー ＋ 局所 `state` サブ FSM

- ステージ間データは `PipeStage<W>` 構造体レジスタで受け渡す（`proc_name` 仮引数に `wire` は不可：`NSX-5.3-027`）。
- 通常演算（`is_slow == 0`）は 1 サイクルで次段 `Commit` へリレーし、多サイクル処理（`is_slow == 1`）だけを `Exec` 内の局所 `state` FSM で待つ。
- `func_self` は次値の計算・`return` のみ行い、次段 `proc(...)` / `finish()` は必ず `proc` 本体から直接呼ぶ（`NSX-4.2-014`）。
- `goto` を含む状態遷移分岐には `if / else` を使う（`W5004` 対策）。

```nsx
// SPDX-License-Identifier: Apache-2.0
pub struct PipeStage<const W = 32> {
    is_slow;
    val[W];
};

pub declare PipeEngine<const W = 32> {
    input is_slow;
    input val_in[W];
    input slow_ack;
    input slow_res[W];
    func_in issue(is_slow, val_in);
    output busy;
    output done_valid;
    output done_val[W];
}

pub module PipeEngine<const W = 32> {
    PipeStage<W> reg ex_reg = 0;
    PipeStage<W> reg wb_reg = 0;
    reg out_v = 1'b0;
    reg out_d[W] = 0;

    PipeStage<W> wire fast_arg;
    PipeStage<W> wire fast_ret;
    func_self eval_fast(fast_arg): fast_ret;

    proc_name Exec(ex_reg);
    proc_name Commit(wb_reg);

    func eval_fast {
        return PipeStage::<W> {
            is_slow = 1'b0,
            val = fast_arg.val + W'(1),
        };
    }

    func issue {
        Exec(PipeStage::<W> {
            is_slow = is_slow,
            val = val_in,
        });
    }

    proc Exec {
        state_name ST_RUN;
        state_name ST_WAIT_SLOW;
        first_state ST_RUN;

        state ST_RUN {
            if (ex_reg.is_slow) {
                goto ST_WAIT_SLOW;
            } else {
                Commit(eval_fast(ex_reg));
            }
        }

        state ST_WAIT_SLOW {
            if (slow_ack) {
                goto ST_RUN;
                Commit(PipeStage::<W> {
                    is_slow = 1'b0,
                    val = slow_res,
                });
            }
        }
    }

    proc Commit {
        out_v := 1'b1;
        out_d := wb_reg.val;
        finish();
    }

    if (~Commit) {
        out_v := 1'b0;
    }

    busy = Exec | Commit;
    done_valid = out_v;
    done_val = out_d;
}
```

---

## 4. モジュールプロトコル注入（DI）＋ `const for` による N ポート調停・ワンホット選択

- `declare ArbiterProto<const N>` で構造的プロトコル境界を定義し、上位モジュール `MuxedCollector<T, N, Arb : ArbiterProto<N> = FixedPriArb<N>>` が調停アルゴリズムを差し替え可能にする。
- 選択結果のワンホット `gnt` を `const for (i in 0..N)` で AND-OR 還元（`OneHotMux` パターン）し、不要な優先度エンコーダ段を省いて LUT 段数を抑える。

```nsx
// SPDX-License-Identifier: Apache-2.0
pub declare ArbiterProto<const N = 4> {
    input req[N];
    output gnt[N];
    output valid;
}

pub declare FixedPriArb<const N = 4> {
    input req[N];
    output gnt[N];
    output valid;
}

pub module FixedPriArb<const N = 4> {
    wire neg_req[N];
    wire lsb_gnt[N];

    neg_req = ~req + N'(1);
    lsb_gnt = req & neg_req;
    gnt = lsb_gnt;
    valid = | req;
}

pub declare MuxedCollector<T = bit<16>, const N = 4, Arb: ArbiterProto<N> = FixedPriArb<N>> {
    input req[N];
    input T data_in[N];
    output gnt[N];
    output out_valid;
    output T out_data;
}

pub module MuxedCollector<T = bit<16>, const N = 4, Arb: ArbiterProto<N> = FixedPriArb<N>> {
    const W = _widthof(T);
    Arb arb;
    variable acc[W];

    arb.req = req;
    gnt = arb.gnt;
    out_valid = arb.valid;

    acc = W'(0);
    const for (i in 0..N) {
        if (arb.gnt[i]) {
            acc = acc | W'(data_in[i]);
        }
    }
    out_data = T'(acc);
}
```
