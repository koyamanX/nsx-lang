<!-- SPDX-License-Identifier: Apache-2.0 -->
# 競合フリー設計（`nsx verify --prove` & `nsx lint --deny-warnings` 完全準拠）

NSX 1.0 の標準品質ゲートは、静的品質検査 `nsx lint --deny-warnings`（`W5001`〜`W5005` ゼロ）と非有界形式証明 `nsx verify --prove`（`V6001`〜`V6005` ゼロ）の両立です。本ページでは、実プロジェクトで両ゲートを確実に一発通過させる5つの設計原則をまとめます。

## 1. 5つの競合・品質ルール早見表

| 対象要素 | 避けるべきパターン | 推奨する競合フリー定石 | 関連診断 |
| --- | --- | --- | --- |
| 単一レジスタ更新 | 独立条件の複数 `if` や `any` で同一 `reg` に `:=` する | 同一 `reg` への書き込みは **1つの `alt` または `if / else if`** に集約する | `V6001`, `E4032` |
| 組み合わせ出力・`wire` | 条件成立時のみ `output` を駆動し非成立時を放置する、または `any` で同一 `wire` を駆動する | **条件式 `if (c) a else b`** または `else:` 付き `alt` で全サイクル駆動する | `V6005`, `E4031`, `W5002` |
| FSM 状態遷移 | `state` の外と中の両方から `goto` を呼ぶ、または終端状態で `goto` を省く | 遷移は各 `state` ブロック内の排他分岐に限定し、完了状態から待機状態へ戻す | `V6002`, `W5004` |
| メモリ（`mem`） | 非2べき深さ `mem m[3][8];` を2ビットアドレスで直接索引する、または複数ポートから無調停で書き込む | 深さを `1 << ADDR_W` に揃えるか明示境界ガード `addr < DEPTH` を置き、書き込みポートを `alt` で調停する | `V6003`, `V6004`, `E4033` |
| ビット幅変換 | 広い式を狭い信号へ暗黙切り捨て代入する（`narrow = wide_expr;`） | **`W'(expr)`**、**`W#(expr)`**、またはスライス **`sig[W-1:0]`** で明示する | `W5003` |

## 2. マルチチャネル・メモリ調停コントローラの実践例

以下の `SafeDualChannelMem` は、深さ6語（非2べき深さ！）の統計カウンタメモリに対し、2つの更新チャネル（`ch0_req`, `ch1_req`）と1つの読み出しポートを持つ回路です。

- **優先調停（`V6001` / `V6003` 回避）**：`ch0` と `ch1` が同時要求したときは `ch0` を受け付け、`ch1_grant` を `0` にして書き込みポートを1つに絞ります。
- **アドレス境界ガード（`V6004` 回避）**：深さ `6` に対して3ビットアドレス（`0..7`）が入力されるため、`addr < 3'd6` の境界検証を通過したアクセスのみメモリへ通します。
- **明示幅変換（`W5003` 回避）**：9ビット加算結果の飽和判定後に `wide_next[7:0]` スライスで8ビット語へ書き戻します。

<!-- nsx-doc-test: id=pat-conflict-free path=src/main.nsx top=SafeDualChannelMem verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare SafeDualChannelMem {
    input ch0_req;
    input ch0_addr[3];
    input ch0_inc[8];
    input ch1_req;
    input ch1_addr[3];
    input ch1_inc[8];
    input rd_addr[3];
    output ch0_grant, ch1_grant, addr_oob;
    output rd_data[8];
}

module SafeDualChannelMem {
    // 非2べき深さ（6エントリ × 8ビット）のメモリ
    mem stats[6][8] = {8'd0, 8'd0, 8'd0, 8'd0, 8'd0, 8'd0};
    reg oob_sticky = 1'b0;

    wire ch0_in_range, ch1_in_range, rd_in_range;
    wire ch0_ok, ch1_ok;
    wire sel_addr[3];
    wire sel_inc[8];
    wire cur_val[8];
    wire wide_next[9];
    wire sat_next[8];

    // 範囲外アクセス (addr >= 6) を事前にガードして V6004 を完全に防止する
    ch0_in_range = (ch0_addr < 3'd6);
    ch1_in_range = (ch1_addr < 3'd6);
    rd_in_range = (rd_addr < 3'd6);

    ch0_ok = ch0_req & ch0_in_range;
    ch1_ok = ch1_req & ch1_in_range & ~ch0_ok;

    ch0_grant = ch0_ok;
    ch1_grant = ch1_ok;

    // 選択された単一書き込みポートのアドレスと加算値
    sel_addr = if (ch0_ok) ch0_addr else if (ch1_ok) ch1_addr else 3'd0;
    sel_inc = if (ch0_ok) ch0_inc else ch1_inc;

    cur_val = stats[sel_addr];
    wide_next = 9'(cur_val) + 9'(sel_inc);
    sat_next = if (wide_next[8]) 8'hFF else wide_next[7:0];

    // 単一の条件付きメモリ書き込み（V6003 競合ゼロ & V6004 境界内保証）
    if (ch0_ok | ch1_ok) {
        stats[sel_addr] := sat_next;
    }

    // 範囲外要求が来た場合はエラーフラグをラッチする
    if ((ch0_req & ~ch0_in_range) | (ch1_req & ~ch1_in_range)) {
        oob_sticky := 1'b1;
    }

    addr_oob = oob_sticky;
    // 読み出し側も条件式でガードし、選択されない枝のメモリ評価を抑止する (NSX-2.3-025)
    rd_data = if (rd_in_range) stats[rd_addr] else 8'h00;
}
```

<StudioLink target="pat-conflict-free" title="デザインパターン: 非2べきメモリ境界保護 & マルチポート調停回路" top="SafeDualChannelMem" autorun="verify" expect-verify="PROVED" label="▶ Web Studio で k-帰納法 SMT 検証を実行" />

## 3. 条件式の選択的評価（`NSX-2.3-025`）の活用

上の `rd_data = if (rd_in_range) stats[rd_addr] else 8'h00;` に注目してください。NSX の言語仕様 `NSX-2.3-025` により、**条件式 `if (c) t else f` は選ばれた側の式に含まれる動作のみを有効にします**。したがって `rd_in_range`（`rd_addr < 3'd6`）が偽のとき `stats[rd_addr]` は有効なアクセスとは見なされず、Bitwuzla SMT 検証（`V6004`）でも安全（`PROVED`）と判定されます。
