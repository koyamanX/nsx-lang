<!-- SPDX-License-Identifier: Apache-2.0 -->
# 6. 逐次動作（`seq`）・反復・構造展開（`generate`）

この章では、複数サイクルの処理手順を 1 ステップ＝1 クロックで書く `seq`・位置ラベル `label_name`・実行時ループ（`for` / `while`）と、コンパイル時に回路構造を複製・配線する `integer`・`variable`・`generate` を解説します。

## 逐次ブロック `seq { ... }`

- `seq { ... }` 内に並んだ各文は **1文＝1クロックサイクル** で上から順番に実行されます。
- 同じサイクルに複数の動作を同時実行したい場合は、そのステップを並列ブロック `{ a := 1; b := 2; }` で括ります。1サイクル待機するだけのステップは空文 `;` を書きます。
- **再入の制御**: モジュール直下に裸で書いた `seq { ... }` は毎サイクル先頭ステップへ再突入します。1回だけ起動したいシーケンサは `func` または `proc` の本体へ `seq { ... }` を置き、実行中ガード（`if (~Runner) { Runner(); }` 等）で二重起動を防ぎます。
- **モダン NSX の 1 ステップ要素**: `edition = "1.1"` では `seq` 直下の `match` 文（`NSX-8.4-007`）および動的添字配列書込み `arr[idx] := v;`（`NSX-8.7-005`）はいずれも全体で 1 実行ステップを消費します。

## 位置ラベル `label_name` と `seq` 内ジャンプ `goto`

```text
proc Runner seq {
    label_name L_DONE;      // seq ブロック先頭でのみ宣言可能（E4012）
    ...
    if (abort_req) {
        goto L_DONE;
    }
    ...
    L_DONE:
    finish();
}
```

- `label_name` は `seq` ブロックの先頭に宣言し、`ラベル名:` を置いたステップへ `goto ラベル名;` で直接ジャンプできます（`EBNF-017`・`EBNF-089`）。

## 実行時ループ（`for`・`while`）

`seq` ブロック内で複数サイクルにわたる反復制御を簡潔に記述できます（`EBNF-018`〜`EBNF-022`）。

- **`for (初期化; 条件; 更新) { 本体 }`**:
  - 初期化部には `i := 0` などの同期書込みをカンマ区切りで複数並べられ、ループ進入クロックで並列評価されます。
  - 条件を省略すると常に真、更新部を省略すると更新なしになります。セミコロンなしの `for (i := 0) { ... }` は全項を初期化として扱います。
  - 更新部には `i++`・`i--`・`i := 式` を指定できます（`EBNF-092`）。
- **`while (条件) { 本体 }`**:
  - 条件が真である間、本体ステップをくり返します。条件が偽になったサイクルでループ後の次ステップへ抜けます。

## 展開時の変数（`integer` / `variable`）と構造展開 `generate`

コンパイル時に回路構造を複製・ビット配線するためのメタ構文です。

- **`integer k;`**: 展開時専用の整数カウンタ（`k = 0;` のようにソース順に計算）。
- **`variable rev_v[4];`**: 展開時に部分代入（`rev_v[k] = ...;` や `rev_v[h : l] = ...;`）でビットベクタを組み立てる変数（`EBNF-072`）。
- **`generate (k = 0; k < N; k++) { ... }`**: 初期化・継続条件・更新（`k++` / `k--` / `k = 式`）の3欄すべてを展開時整数式で指定し、本体を静的に複製展開します（`EBNF-073`・`EBNF-088`）。子モジュール配列 `Child lane[N];` の一括配線やビット反転・ツリー演算の記述に用います。
- **モダン NSX の展開構文（`const`・`const if`・`const for`・`const func`）**: `edition = "1.1"` では `integer` / `generate` に代わり、`const N = 4;`、`const if (cond) { ... } else { ... }`（未選択分岐は名前解決除外）、`const for (k in 0 .. N) { ... }`（`..=` で閉区間）、および定数畳み込みと 0 サイクル組合せ展開を兼ねる純粋関数 `const func` を使えます（`NSX-8.2`・`NSX-8.8`）。

## 実行例：`generate` ビット反転と `proc` + `seq` + `for` / `while`（`SeqGenDemo`）

<!-- nsx-doc-test: id=ref05 top=SeqGenDemo verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare SeqGenDemo {
    input vec_in[4];
    input abort_req;
    input hold_wait;
    func_in run();
    output rev_out[4];
    output cnt_out[4];
    output running;
}

module SeqGenDemo {
    reg step_i[4] = 4'd0;
    integer k;
    variable rev_v[4];
    proc_name Runner();

    generate (k = 0; k < 4; k++) {
        rev_v[k] = vec_in[3 - k];
    }
    rev_out = rev_v;
    cnt_out = step_i;
    running = Runner;

    func run {
        if (~Runner) {
            Runner();
        }
    }

    proc Runner seq {
        label_name L_DONE;
        for (step_i := 4'd0; step_i < 4'd3; step_i++) {
            if (abort_req) {
                goto L_DONE;
            }
        }
        while (hold_wait) {
            ;
        }
        L_DONE:
        finish();
    }
}
```

<StudioLink target="ref05" title="Ref 6: SeqGenDemo（seq / for / while / generate）" top="SeqGenDemo" autorun="verify" />

### 設計上のポイント

- `func run` の中で `if (~Runner)` ガードを置いているため、ループ実行中（`step_i++`）に外部から再起動されて `step_i := 4'd0` と衝突するバグ（`V6001`）が構造的に防止され、`nsx verify --prove` が `PROVED` になります。
