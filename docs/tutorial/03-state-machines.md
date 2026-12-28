<!-- SPDX-License-Identifier: Apache-2.0 -->
# 第3章：状態機械（FSM）と波形可視化

プロトコル処理やシリアル通信制御など、サイクルごとに状態を遷移させる制御回路は、NSX の組み込み状態機械構文（`state_name`、`first_state`、`state`、`goto`）で簡潔かつ安全に記述できます（`NSX-4.3-001`〜`NSX-4.3-015`）。

## 1. FSM の構成要素

- **`state_name ST_IDLE, ST_HDR, ST_PAYLOAD, ST_CHECK;`**  
  1つの状態機械に属する状態名を宣言します（`NSX-1.4-013`、`NSX-4.3-001`）。
- **`first_state ST_IDLE;`**  
  リセット時の初期状態を明示します（省略時は最初に宣言した状態名が初期状態になります：`NSX-1.4-014`、`NSX-4.3-012`）。
- **`state ST_IDLE { ... }`**  
  現在の状態が `ST_IDLE` のサイクルにのみ有効になる動作本体を定義します（`NSX-4.3-006`）。
- **`goto ST_HDR;`**（または `ST_HDR();`）  
  サイクル `N` で有効になると、次のサイクル `N+1` の状態を `ST_HDR` に遷移させます。遷移要求がないサイクルでは現在の状態を維持します（`NSX-4.3-007`、`NSX-4.3-008`、`NSX-4.3-013`）。

> [!TIP]
> `nsx lint` の静的検査（`W5004`）は、状態遷移グラフ上の**構造的検査**として、初期状態から遷移辺が存在しない到達不能状態や、他状態への遷移（`goto` 等）を1つも持たない状態を検出します（遷移ガード条件が実行時に真になり得るかどうかの意味的充足性までは判定しません）。完了状態からは `goto ST_IDLE;` で待機状態へ戻す設計を徹底しましょう。

## 2. パケットフレーム検査 FSM の実装例

以下の `PacketReceiver` は、先頭マーカー `8'hA5` に続いて指定長（1〜4バイト）のペイロードと XOR チェックサムを受信し、整合性を判定して `frame_ok` または `frame_err` を1サイクル出力する FSM です。

<!-- nsx-doc-test: id=ch03-packet-fsm path=src/main.nsx top=PacketReceiver verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare PacketReceiver {
    input rx_valid;
    input rx_byte[8];
    output busy, frame_ok, frame_err;
    output last_sum[8];
}

module PacketReceiver {
    reg rem_len[3] = 3'd0;
    reg checksum[8] = 8'h00;
    reg busy_r = 1'b0;
    reg ok_pulse = 1'b0;
    reg err_pulse = 1'b0;
    state_name ST_IDLE, ST_LEN, ST_DATA, ST_VERIFY;
    first_state ST_IDLE;

    state ST_IDLE {
        ok_pulse := 1'b0;
        err_pulse := 1'b0;
        if (rx_valid & (rx_byte == 8'hA5)) {
            checksum := 8'h00;
            busy_r := 1'b1;
            goto ST_LEN;
        } else {
            busy_r := 1'b0;
        }
    }

    state ST_LEN {
        if (rx_valid) {
            if ((rx_byte >= 8'd1) & (rx_byte <= 8'd4)) {
                rem_len := rx_byte[2:0];
                checksum := rx_byte;
                goto ST_DATA;
            } else {
                busy_r := 1'b0;
                err_pulse := 1'b1;
                goto ST_IDLE;
            }
        }
    }

    state ST_DATA {
        if (rx_valid) {
            checksum := checksum ^ rx_byte;
            if (rem_len == 3'd1) {
                goto ST_VERIFY;
            } else {
                rem_len := rem_len - 3'd1;
            }
        }
    }

    state ST_VERIFY {
        if (rx_valid) {
            busy_r := 1'b0;
            if (rx_byte == checksum) {
                ok_pulse := 1'b1;
            } else {
                err_pulse := 1'b1;
            }
            goto ST_IDLE;
        }
    }

    busy = busy_r;
    frame_ok = ok_pulse;
    frame_err = err_pulse;
    last_sum = checksum;
}

declare TbPacketReceiver simulation {}

module TbPacketReceiver {
    reg valid_r = 1'b0;
    reg data_r[8] = 8'h00;
    PacketReceiver dut;

    dut.rx_valid = valid_r;
    dut.rx_byte = data_r;

    _init {
        seq {
            // フレーム送信: Sync=0xA5, Len=2, Data=0x12, 0x34, Checksum=(0x02 ^ 0x12 ^ 0x34)=0x24
            { valid_r := 1'b1; data_r := 8'hA5; }
            { valid_r := 1'b1; data_r := 8'h02; }
            { valid_r := 1'b1; data_r := 8'h12; }
            { valid_r := 1'b1; data_r := 8'h34; }
            { valid_r := 1'b1; data_r := 8'h24; }
            { valid_r := 1'b0; data_r := 8'h00; }
            _delay(2);
            _display("frame_ok=%d frame_err=%d sum=0x%x", dut.frame_ok, dut.frame_err, dut.last_sum);
            _finish;
        }
    }
}
```

<StudioLink target="ch03-packet-fsm" title="第3章-A: PacketReceiver の状態遷移図・構造図" top="PacketReceiver" autorun="diagram" />

<StudioLink target="ch03-packet-fsm" title="第3章-B: PacketReceiver の状態ラベル付き波形シミュレーション" top="TbPacketReceiver" autorun="sim" label="▶ Web Studio で FSM 波形を表示" />

## 3. FSM 状態遷移図と状態名波形のクロスプローブ

Web Studio または VS Code 拡張（`vscode-nsx`）で上記プロジェクトを開くと、次の機能を利用できます：

1. **FSM ビュー（`nsx diagram --kind fsm`）**：初期状態 `ST_IDLE` から各状態への遷移辺と条件ガードが自動レイアウトされます。状態ノードや遷移矢印をクリックすると、対応する `state` / `goto` のソース行へ即座にジャンプします。
2. **状態ラベル付き4値波形**：数値エンコーディング（`0, 1, 2, 3`）ではなく、`ST_IDLE` → `ST_LEN` → `ST_DATA` → `ST_VERIFY` → `ST_IDLE` のようにシンボリックな状態名で波形トラックが描画されます。
3. **状態機械の名前空間**：状態名（`ST_IDLE` など）はその状態機械の `first_state`・`state`・`goto`（および遷移記法 `ST_LEN();`）でのみ解決されます（`NSX-1.2-011`）。外部へビジー状態を出力する場合は、上の `busy_r` レジスタのように状態遷移に合わせてレジスタ出力を更新します。

次章では、複数の処理をリレーまたは並行起動できる手続き（`proc_name` / `proc`）と、1行ずつサイクルを進める逐次動作（`seq`）を学びます。
