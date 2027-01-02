<!-- SPDX-License-Identifier: Apache-2.0 -->
# 4. 転送・並列ブロック・分岐と競合回避

この章では NSX の中核である単相同期1サイクルの並列動作、組合せ転送 `=`・分割束縛 `.{ ... } =`・同期書込み `:=`、並列ブロック `{ ... }`、および3種類の条件分岐（`if` / `alt` / `any`）と競合回避パターンを解説します。

## 単相同期1サイクルの並列実行モデル

`module` 本体や `{ ... }` ブロック内に書かれた動作文は、記述順ではなく **1つの基準クロック `m_clock` に合わせて毎サイクル並列に実行** されます。

1. **サイクル中（組合せ評価）**: 現在のレジスタ値と入力ピンから、すべての `=` 転送・`wire`・`output`・制御端子呼出し・分岐条件が即座に決まります。
2. **クロック立ち上がり（同期更新）**: 成立した `:=` 書き込み・状態遷移 `goto`・手続き起動/終了が一斉に記憶素子へ反映されます。

## 組合せ転送 `=` と分割束縛 `.{ a, b } = expr;`

```text
y = a + b;            // 単一ターゲットへの組合せ駆動
.{ hi, lo } = din;    // 上位ビットから下位ビットへ複数ターゲットへ同時分割
```

- 駆動対象は `wire`、`output`、`inout`、構造体 `wire`（およびメンバ）、子モジュールの `input` です。
- 複数箇所から条件なしで同一信号へ `=` 駆動するとコンパイルエラー **`E4031`**、複数条件が同時成立して異なる値を駆動し得る場合は形式検証 **`V6005`** で検出されます。
- 分割束縛 `.{ hi, lo } = din;`（`EBNF-057`）を使うと、右辺ベクタを MSB 側から左辺各ターゲットのビット幅ごとに一括分配できます。

## 同期書き込み `:=` と自動保持

```text
acc := next_val;           // reg の次サイクル更新
pkt.tag := 2'd3;           // 構造体レジスタの部分更新
ram[waddr] := wdata;       // メモリの同期書き込み
```

- `:=` がどの条件でも発火しないサイクルでは、レジスタは直前の値を自動的に保持します（書き忘れによる意図しないラッチは発生しません）。
- 無条件の二重書込みはコンパイル時に **`E4032`**（`reg`）・**`E4033`**（同一 `mem` アドレス）として即座に拒否され、条件付きで同時成立し得る二重書込みは **`nsx verify --prove`** が **`V6001`**・**`V6003`** として反例波形付きで検出します。

## 並列ブロック `{ ... }` と空文 `;`

- `{ ... }` は複数の動作文を1つの並列グループにまとめます。ブロック先頭に `wire` / `reg` などのローカル宣言を置けます（`EBNF-012`）。
- 単独の `;` は何もしない空動作文です（`seq` や `while` での1サイクル待機にも使います）。

## 3種類の条件分岐：`if / else`・`alt`・`any`

| 構文 | 評価の意味論 | 競合の扱い・使い分け |
| --- | --- | --- |
| `if (c1) s1 else if (c2) s2 else s3` | 排他2分岐・優先連鎖 | 一般的な条件分岐、FSM の `goto` 遷移（`W5004` 到達性検査対応） |
| `alt { c1: s1 c2: s2 else: s3 }` | **記述順の優先順位付き選択**（先頭の真条件のみ実行） | 複数イベントが同時成立し得る共有レジスタの更新調停（`V6001` を構造的に防止） |
| `any { c1: s1 c2: s2 else: s3 }` | **全条件を並列独立に評価**（`else:` は全条件偽のとき実行） | 互いに排他なデコーダ・ワンホット選択（優先度チェーンを作らず高速） |

- **多ビット条件式の真偽判定**: `if (x)` は非ゼロ判定（`x != 0`）を行う一方、`alt` / `any` のガード条件式は最下位ビット（`x[0]`）を判定します（`NSX-3.3-004`）。多ビット値を条件にする場合は `mode == 2'd1` や `|mask` のように明示的に 1 ビット式で書いてください。
- **モダン NSX の `match` / `#[exhaustive] match`（`NSX-8.4`）**: `edition = "1.1"` では `match (target) { P1 : stmt1, P2 | P3 : stmt2, _ : default }` が式・文の双方で使えます。`Enum::V`・`lo ..= hi`・`?` ドントケアビット列・タプル `(a, b)`・必須末尾 `_` をサポートし、先行アームが互いに素なら `any`、重なりがあれば記述順優先の `alt` として動作します。文頭に `#[exhaustive]` を付けると `_` を除く全値網羅をコンパイル時に検査します（`E4032`）。

### 実践パターン：共有レジスタの `func_self` + 末尾 `alt` 集約

複数の `proc` や `state` から同じ `reg` へ直接 `:=` を書くと競合（`V6001`）を招きやすくなります。各箇所からは `func_self` イベントを発火させ、モジュール末尾の **単一 `alt { ... }`** に優先順位付きで更新を集約すると、`nsx verify --prove` で確実に `PROVED` を得られます。

## 実行例：分割束縛・`alt` 優先調停・`any` 排他デコード（`TransferSelect`）

<!-- nsx-doc-test: id=ref03 top=TransferSelect verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare TransferSelect {
    input din[8];
    input clr_req;
    input inc_req;
    input mode_sel[2];
    output hi_nib[4];
    output lo_nib[4];
    output acc_out[8];
    output mode_val[8];
}

module TransferSelect {
    reg acc[8] = 8'd0;

    .{ hi_nib, lo_nib } = din;

    alt {
        clr_req:
        acc := 8'd0;
        inc_req: {
            wire next_acc[8];
            next_acc = acc + din;
            acc := next_acc;
        }
        else:
        acc := acc;
    }

    any {
        mode_sel == 2'd0:
        mode_val = { 4'h0, hi_nib };
        mode_sel == 2'd1:
        mode_val = { 4'h0, lo_nib };
        else:
        mode_val = 8'h00;
    }

    acc_out = acc;
}
```

<StudioLink target="ref03" title="Ref 4: TransferSelect（.{hi,lo}= / alt / any）" top="TransferSelect" autorun="verify" />

### 競合検査コマンド

```sh
nsx verify --prove --wave cex.vcd   # 違反時は最短反例を VCD / JSON 波形として保存
```
