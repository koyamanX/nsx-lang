<!-- SPDX-License-Identifier: Apache-2.0 -->
# 5. 制御端子・状態機械（FSM）・手続き（`proc`）

この章では NSX の高水準な制御構造である `func`（制御端子本体・`return`）、`state`（有限状態機械）、および `proc`（パイプライン段・多サイクル手続き）を解説します。

## 制御端子本体 `func` と値返却 `return`

- **動作定義と応答**: `func_in` または `func_self` の動作本体を `func 名前 { ... }` で記述します。戻り値端子を持つ制御端子では `return 式;` で同一サイクルに結果を返します（`EBNF-063`・`EBNF-064`）。
- **位置引数と名前付き引数**: 呼出し側は `u.op(x, y)` の位置指定に加え、仮引数名を指定する **`u.op(b = y, a = x)`** も使えます（`EBNF-062`）。
- **起動フラグとしての参照**: 制御端子名を式中で参照すると「現サイクルに呼ばれているか」を表す 1 ビット真偽値として読めます（例：`if (start) { ... }`）。
- **子モジュール `func_out` の受信ハンドラ**: 子インスタンス `u` が宣言した `func_out done(res);` に対し、親側で `func u.done { ... }` と書くと、子が `done(...)` を発火したサイクルに親側処理が自動連動します。
- **モダン NSX の制御端子配列**: `edition = "1.1"` では `func_in f[N](arg): ret;`・`func_out`・`func_self` を配列化でき、`const for (k in 0 .. N) { func f[k] { ... } }` のように定数添字で定義・呼び出しできます（`NSX-8.7-002`〜`003`・`E4034`）。また `enum` と `#[encoding(onehot|gray)]` により状態・モード符号化を型安全に指定できます。

## 有限状態機械（`state_name`・`first_state`・`state`・`goto`）

```text
state_name ST_IDLE;
state_name ST_WAIT;
first_state ST_IDLE;   // 省略時は最初に宣言した状態が初期状態

state ST_IDLE {
    if (start) {
        goto ST_WAIT;  // 状態呼出し形式 ST_WAIT(); も同義（EBNF-095）
    }
}
state ST_WAIT {
    if (ack) {
        goto ST_IDLE;
    }
}
```

- **遷移タイミングと検査**: `goto Next;` は現サイクルのクロック立ち上がりで状態を更新します。同サイクルに異なる状態へ複数 `goto` が同時成立すると **`V6002`** 違反となります。また、到達不能・脱出不能状態は **`nsx lint`** の **`W5004`** で検出されます（`goto` を含む分岐は `alt` の `else:` ではなく `if / else if / else` で書いてください）。
- **所有スコープ**:
  - **モジュール直下**: モジュール全体の主 FSM。
  - **`proc` 本体内部**: その手続きが実行中の間だけ動くステージ内サブ FSM。
  - **`func` 本体内部**: 制御端子専用の FSM（モジュール/`proc` 所有の `state` 本体には直接 `seq` を置けませんが、`func` 所有の `state` では `seq` を起動できます：`EBNF-091`）。

## 手続き `proc`（パイプライン段・多サイクル処理リレー）

```text
reg work_reg[8] = 8'd0;
proc_name Worker(work_reg);   // 仮引数は reg または Struct reg（wire は禁止: NSX-5.3-027）

// 起動（次サイクルから活性になり、同時に work_reg := req_val が取り込まれる）
Worker(req_val);              // モジュール直下・並列 func では起動、proc 内では自 proc 終了を伴う制御リレー
Worker.invoke(req_val);       // proc 内でも呼び出し元 proc を終了せずに並列フォーク起動（逐次 func からの起動にも必須）

// 活性状態の参照（1ビット信号）
busy = Worker;

// 終了方法（EBNF-068）
finish();                     // 実行中の自手続きを終了（finish; も可）
Worker.finish();              // 指定手続きを外部から終了（finish Worker; も同義）
```

- **リレー（`Q(x);`）と並列フォーク（`Q.invoke(x);`）の違い（`NSX-4.2-014`〜`017`・`NSX-4.2-030`）**:
  - 手続き `P` の本体から別手続きを **`Q(next_reg);`** で直接呼ぶと、次サイクルに `Q` を起動しつつサイクル末尾で **`P` が自動終了（制御リレー）** します。
  - **`Q.invoke(next_reg);`** を使うと、`P` を終了させずに `Q` を **並列フォーク起動** できます（逐次 `func` からの `proc` 起動でも `.invoke(...)` を使用します）。
- **`func` 経由の注意点**: `func` 本体の中では呼び出し元 `proc` の文脈が切れるため、`func_self` 内で `Q(...)` を呼んでも `P` は終了しません。`func_self` は次値を `return` するだけにとどめ、`Q(...)` / `finish()` は必ず `proc` 本体から直接呼び出してください。
- **モダン NSX の仮引数レジスタ所有制約（`NSX-8.11-001`）**: `edition = "1.1"` の厳格モード（`--compat=strict`）では、同一レジスタを複数箇所の `proc_name` 仮引数へ重複束縛すること、および `proc_name` に束縛されたレジスタへ手続き起動以外から直接 `:=` 書込みすることがコンパイルエラー（`E4012`）として拒否されます。

## 実行例：FSM と `proc` パイプラインの連携（`FsmProcDemo`）

`func_in`・`func_out`・`func_self` + `return`・`state_name`/`state`/`goto`・`proc_name`/`proc`/`finish()` を組み合わせた例です。

<!-- nsx-doc-test: id=ref04 top=FsmProcDemo verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare FsmProcDemo {
    input req_val[8];
    input ack;
    func_in start(req_val);
    func_out done(res_out);
    output res_out[8];
    output busy;
}

module FsmProcDemo {
    reg work_reg[8] = 8'd0;
    wire nv_in[8];
    wire nv_out[8];
    func_self next_val(nv_in): nv_out;
    proc_name Worker(work_reg);
    state_name ST_IDLE;
    state_name ST_WAIT;
    first_state ST_IDLE;

    func next_val {
        return nv_in + 8'd1;
    }

    state ST_IDLE {
        if (start) {
            Worker(req_val);
            goto ST_WAIT;
        }
    }

    state ST_WAIT {
        if (ack) {
            goto ST_IDLE;
        }
    }

    proc Worker {
        if (ack) {
            done(next_val(work_reg));
            finish();
        }
    }

    busy = Worker;
}
```

<StudioLink target="ref04" title="Ref 5: FsmProcDemo（func / state FSM / proc）" top="FsmProcDemo" autorun="verify" />

### 状態遷移図・手続きフロー図の生成

```sh
nsx diagram --kind fsm  --format mermaid --top FsmProcDemo
nsx diagram --kind flow --format svg     --top FsmProcDemo --output flow.svg
```
