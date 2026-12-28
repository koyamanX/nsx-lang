<!-- SPDX-License-Identifier: Apache-2.0 -->
# 第4章：手続き（`proc`）と逐次動作（`seq`）

状態機械（FSM）が「常にどれか1つの状態に滞在する単一の制御器」を表すのに対し、**手続き（`proc_name` / `proc`）** は「必要になったときに引数レジスタを伴って起動し、別の手続きへ制御を引き渡したり（リレー）、並行起動（`invoke`）して終了（`finish`）できる制御単位」を表します（`NSX-4.2-001`〜`NSX-4.2-032`）。さらに **逐次動作（`seq`）** を組み合わせると、マルチサイクルのステップ列を直感的に記述できます（`NSX-3.3-001`〜`NSX-3.3-044`）。

## 1. 手続きのライフサイクル：`Q(x)`・`Q.invoke(x)`・`finish()`

手続き `proc_name Q(arg_reg);` の仮引数には、同じモジュールで宣言済みのレジスタ（または構造体型レジスタ）を指定します（`NSX-4.2-002`）。

| 呼び出し記述 | 呼び出し元の位置 | サイクル `N` → `N+1` の動作 |
| --- | --- | --- |
| `Q(x);` | 共通動作または `func` | `N` の末尾で `arg_reg` に `x` を取り込み、`N+1` から `Q` を起動する（`NSX-4.2-005`、`NSX-4.2-012`）。 |
| `Q(x);` | 別の手続き `P` の本体内 | **制御の移行（リレー）**：`N` の末尾で `P` を終了し、`N+1` から `Q` を開始する（`NSX-4.2-014`、`NSX-4.2-015`）。 |
| `Q.invoke(x);` | 手続き `P` または `func` 内 | **並行起動**：`P` を終了せずに継続したまま、`N+1` から `Q` も並行に開始する（`NSX-4.2-016`、`NSX-4.2-017`）。 |
| `finish();` | 手続き `P` の本体内 | `N` の動作を反映した上で、`N+1` から `P` を停止する（`NSX-4.2-018`、`NSX-4.2-019`）。 |

また、式中で手続き名 `P` を括弧なしで書くと、「現在 `P` が起動中であれば `1`、停止中であれば `0`」を表す1ビット信号として参照できます（`NSX-4.2-029`）。

## 2. 逐次動作 `seq` の実行ステップ規則

`proc Q seq { ... }` や `func f seq { ... }` の内部では、直下の各動作文が **1クロックにつき1実行ステップずつ** 順番に進行します（`NSX-3.3-003`、`NSX-3.3-005`）：

- 同じサイクルに複数の動作を同時実行したいステップは、波括弧 `{ stmt1; stmt2; }` の**並列ブロック**で囲みます（全体で1実行ステップ：`NSX-3.3-007`）。
- 1サイクル何もしない待機ステップは単独の `;` で表せます（`NSX-3.3-018`）。
- `seq` の内部では `while (cond) { ... }` や `for (init; cond; update) { ... }` によるサイクル反復も記述できます（`NSX-3.3-022`〜`NSX-3.3-037`）。

## 3. バースト読出し＆監査ロガー手続きの実装例

以下の `BurstFetcher` は、制御入力 `start_burst(base_addr)` を受けると手続き `FetchSeq` を起動して内蔵4語 ROM から連続する2語を順に加算し、第2ステップで `AuditLog.invoke(acc + lut[ptr])` を並行起動したのち、最終（第3）ステップで完了通知パルスを出力して終了する回路です。

<!-- nsx-doc-test: id=ch04-proc-seq path=src/main.nsx top=BurstFetcher verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare BurstFetcher {
    input base_addr[2];
    output sum_out[8];
    output busy, done_pulse, audit_active;
    func_in start_burst(base_addr);
}

module BurstFetcher {
    mem lut[4][8] = {8'd10, 8'd20, 8'd30, 8'd40};
    reg ptr[2] = 2'd0;
    reg acc[8] = 8'd0;
    reg snapped_sum[8] = 8'd0;
    reg done_r = 1'b0;
    proc_name FetchSeq(ptr), AuditLog(snapped_sum);

    // アイドル中に start_burst が呼ばれたら FetchSeq を起動する
    func start_burst {
        if (~FetchSeq) {
            FetchSeq(base_addr);
        }
    }

    // 逐次手続き：3ステップで2語を加算し、監査手続きを並行起動して終了する
    proc FetchSeq seq {
        {
            acc := lut[ptr];
            ptr := ptr + 2'd1;
            done_r := 1'b0;
        }
        {
            acc := acc + lut[ptr];
            AuditLog.invoke(acc + lut[ptr]);
        }
        {
            done_r := 1'b1;
            finish();
        }
    }

    // AuditLog は FetchSeq 終了サイクルと並行に1サイクル稼働して自動終了する
    proc AuditLog {
        finish();
    }

    // FetchSeq 停止後は done_r を 0 に戻す
    if (~FetchSeq & done_r) {
        done_r := 1'b0;
    }

    sum_out = snapped_sum;
    busy = FetchSeq;
    done_pulse = done_r;
    audit_active = AuditLog;
}

declare TbBurstFetcher simulation {}

module TbBurstFetcher {
    BurstFetcher dut;

    _init {
        seq {
            // アドレス 1 (20) と アドレス 2 (30) のバースト合算 -> 50
            dut.start_burst(2'd1);
            _delay(5);
            _display("sum_out=%d done=%d", dut.sum_out, dut.done_pulse);
            _finish;
        }
    }
}
```

<StudioLink target="ch04-proc-seq" title="第4章-A: 手続きリレー・逐次フロー構造図 (BurstFetcher)" top="BurstFetcher" autorun="diagram" />

<StudioLink target="ch04-proc-seq" title="第4章-B: BurstFetcher のマルチサイクル波形シミュレーション" top="TbBurstFetcher" autorun="sim" label="▶ Web Studio で proc/seq シミュレーションを実行" />

## 4. 手続きフロー図（`--kind flow`）による可視化

CLI の `nsx diagram --kind flow --format mermaid` または Web Studio の **FLOW** ビューに切り替えると、`start_burst` から `FetchSeq` の各 `seq` ステップ進行、`AuditLog.invoke(...)` による並行起動辺、`finish()` 終端ノードまでがフローグラフとして可視化されます。

次章では、手書きテストベンチでは見落としやすい「特定入力の同時成立による書き込み競合」を、Bitwuzla SMT 形式検証（`nsx verify` / `--prove`）で自動的に発見・証明する手法を学びます。
