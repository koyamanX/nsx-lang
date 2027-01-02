<!-- SPDX-License-Identifier: Apache-2.0 -->
# 10. モダン NSX 言語拡張リファレンス

この章では、`nsx.toml` に `edition = "1.1"`（または CLI に `--edition 1.1`）を指定したコンパイル単位で利用できる **モダン NSX** の全拡張機能（仕様第8章 `NSX-8.1`〜`NSX-8.11`・`EBNF-100`〜`EBNF-113`）と、従来構文との対照表・実行例をまとめます。

## 従来構文 / モダン NSX 機能対照表

| 目的 | 従来構文（`edition = "1.0"`） | モダン NSX（`edition = "1.1"`） | 関連仕様 |
| --- | --- | --- | --- |
| ビット幅指定 | `input a[8];` / `reg r[8];` | `input bit<8> a;` / `bit<8> reg r;`（1ビットは `bit`、`[W]` も併用可） | `NSX-8.6-007` |
| 定数・展開制御 | `#define`・`integer`・`generate` | `const`・`const if`・`const for (i in lo .. hi)`（`..=` 可）・`_clog2`・`_widthof` | `NSX-8.2`, `NSX-8.6-005`〜`006` |
| 状態・タグ符号化 | `reg s[2]` + 定数マクロ | `enum E [: bit<W>] { ... }` + `#[encoding(binary\|onehot\|gray)]` | `NSX-8.3` |
| 多岐選択・デコード | `alt` / `any` / `if-else` | `match (x) { pat : body, ..., _ : default }`・`#[exhaustive]` 網羅検査 | `NSX-8.4` |
| 構造体とメモリ | `struct` 内部変数・`mem m[D][W]` | `struct` ポート・名前付きリテラル `S { ... }`・`T mem m[D]`・`func_self` の `struct wire` | `NSX-8.6-001`〜`004` |
| 配列と動的参照 | 定数添字のみ・制御端子は単一 | `[N][W]` / `T x[N]`・`func_in/out/self f[N]`・動的添字 `arr[idx]` / `arr[idx] := v;` | `NSX-8.7` |
| 純粋組合せ関数 | 戻り値付き `func_self` | `const func f(args) : Ret { ... }`（定数畳み込み + 0サイクル組合せ展開） | `NSX-8.8` |
| パラメータ化・多態 | `param_int` / `param_str` | `<T, const N = 4, M : Proto>` 単相化・`::<...>`・`module M : Proto` 継承/構造的適合 | `NSX-8.9` |
| モジュール共有 | `#include "*.nsxh"` | `pub` 公開修飾子・`import pkg::{Sym, ...};`・パッケージ名前空間 | `NSX-8.10` |
| `proc` 引数安全性 | 実行時 SMT（`V6001`）で検出 | `proc_name` 仮引数レジスタの重複束縛・直接 `:=` をコンパイル時拒否（`E4012`） | `NSX-8.11-001` |
| NSL 資産連携 | `--compat nsl` で読込み | `nsx build --emit-nsl` / `nsxc --emit-nsl` で純粋 NSL へ完全還元 | `NSX-8.5-001` |

## 1. 字句・予約語・属性（§8.1）

- **追加予約語（`--compat=strict`）**: 付録 A.2 の 271 語に加え、`match`・`pub`・`in` が予約語となります（`E2002`）。
- **追加トークン**: `::`・`..=`・`..`・`#[`・単独の `_`（`match` パターン専用）。十進数字列直後の `..` は実数ではなく整数 + `..` / `..=` として分割されます。
- **属性 `#[...]`**: 行頭 `#[` はプリプロセッサ指令ではなく属性として扱われます（`NSX-8.1-003`）。対応属性は `enum` 向けの `#[encoding(binary|onehot|gray)]` と、`match` 向けの `#[exhaustive]` です（未定義・不正対象は `E4030` / `E2001`）。

## 2. `const`・`const if`・`const for`・型クエリ（§8.2・§8.6）

- `const NAME = expr;` はトップレベル・`declare` 内・`module` 内に宣言でき、`declare` 内の `const` は同名 `module` から再宣言なしで参照できます（`NSX-8.2-002`）。
- `const if (cond) { ... } else const if (...) { ... } else { ... }` は `struct`・`declare`・`module` 宣言部・動作文のすべてで使用でき、未選択分岐は名前解決・型検査の対象外になります（`NSX-8.2-004`）。
- `const for (i in lo .. hi)`（`lo <= i < hi`）および `const for (i in lo ..= hi)`（`lo <= i <= hi`）はクロックを消費せず静的に展開されます。
- `_clog2(N)`（`N == 1` のとき `0`、`N >= 2` のとき `ceil(log2(N))`）と `_widthof(型または信号・定数式)` で幅を展開時整数として取得できます。

## 3. `enum`・`match`・第一級 `struct`・`bit<W>`（§8.3・§8.4・§8.6）

- **列挙型**: `enum E [: bit | : bit<W>] { V0 [= e0], ... }`。`#[encoding(onehot)]` / `#[encoding(gray)]` 指定時はバリアント明示値と併用不可（`E4031`）。異種型との暗黙混用は禁止され、明示変換 `E'(expr)`・`bit<W>'(expr)` を使います。
- **パターンマッチ**: `match (target) { P1 : body1, ..., _ : default }`。`Enum::V`・リテラル・`?` ドントケアビット列・`lo ..= hi`・`P1 | P2`・`(P1, P2)` タプル・必須末尾 `_` をサポートします。先行アームが互いに素なら `any`、重なりがあれば記述順優先の `alt` として展開され、`seq` 直下では 1 ステップを消費します。`#[exhaustive]` を文頭に置くと `_` 以外の先行アームで全値網羅を検証します（未網羅・末尾 `_` 欠落・到達不能アームは `E4032`）。
- **構造体・型付きメモリ**: `struct` メンバに `bit<W>`・`enum`・入れ子 `struct` を指定でき、`input/output/inout` ポート・`T mem ram[DEPTH]`・`func_self` の `struct wire`・名前付きリテラル `S { f1 = e1, f2 }` が利用できます（欠落/未知/重複メンバは `E4001`、型幅不一致は `E4033`）。

## 4. 配列・制御端子配列・動的インデックス（§8.7）

- **信号配列**: 前置型付きの `T x[N]` または前置型なしの `x[N][W]`（`T` 付きで 2 段 `[N][W]` は不可）。
- **制御端子配列**: `func_in f[N](arg) : ret;`・`func_out`・`func_self` すべて配列化でき、各仮引数・戻り値も長さ `N` の配列である必要があります（不一致は `E4034`）。入出力ポート配列および制御端子配列の添字は展開時定数のみ許可されます。
- **動的インデックス**: 内部 `wire` / `reg` 配列に対する実行時添字 `arr[idx]`（読出し）および `arr[idx] = v;` / `arr[idx] := v;`（書込み）では `idx` と右辺が高々1回評価され、`idx >= N` の書込みは全要素不変となります（`seq` 直下では 1 ステップ）。

## 5. `const func`・ジェネリクス・パッケージ・`proc` 所有制約（§8.8〜§8.11）

- **`const func`**: 記憶素子・`:=`・`++`/`--`・`seq`/`for`/`while`・再帰・制御呼出し禁止、全到達経路で `return` 必須（違反は `E4035`）。定数引数なら展開時評価、実行時引数なら 0 サイクル組合せ展開されます（実行時呼出しは `alt` / ループガードへ直置き不可）。
- **ジェネリクスとプロトコル**: `struct`・`enum`・`const func`・`declare`・`module` に `<T = Default, const N = 8, M : Proto = Impl>` を定義可能。式中ではターボフィッシュ `Name::<...>` を使います。`module Impl : Proto` 明示継承と構造的適合の双方をサポートし、循環単相化は `E4036`、プロトコル不適合は `E4037` となります。
- **`pub` と `import`**: トップレベル宣言に `pub` を付けてパッケージ外へ公開し、`import pkg::Sym;`・`import pkg::{A, B};`・`import pkg::*;` で導入します（非公開参照・未知名・衝突は `E4038`）。
- **`proc_name` 所有制約（`NSX-8.11-001`）**: モダン NSX の `--compat=strict` では、`proc_name` の仮引数に束縛したレジスタを他仮引数へ重複束縛すること、および手続き起動以外で直接 `:=` 書込みすることがコンパイルエラー `E4012` となります。

## 実行例：モダン NSX 統合リファレンス回路（`ModernNsxShowcase`）

`#[encoding(gray)] enum`・`struct` ポート・名前付きリテラル・`const` / `_clog2` / `_widthof`・`const func`・`const for`・ジェネリック `declare` / `module`・`#[exhaustive] match` をすべて 1 モジュール群へ収めた形式証明済みサンプルです。

<!-- nsx-doc-test: edition=1.1 id=ref09 top=ModernNsxShowcase verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
#[encoding(gray)]
enum OpKind {
    Pass,
    Inc,
    Dec,
    Zero,
}

struct Frame<const W = 8> {
    OpKind op;
    bit<W> data;
};

const func apply_op<const W>(OpKind op, bit<W> v) : bit<W> {
    #[exhaustive]
    return match (op) {
        OpKind::Pass : v,
        OpKind::Inc : v + bit<W>'(1),
        OpKind::Dec : v - bit<W>'(1),
        OpKind::Zero : bit<W>'(0),
        _ : bit<W>'(0),
    };
}

declare LaneProto<const W> {
    input Frame<W> req;
    output bit<W> resp;
}

module AluLane<const W = 8> : LaneProto<W> {
    resp = apply_op::<W>(req.op, req.data);
}

declare ModernNsxShowcase {
    const LANES = 2;
    const DATA_W = 8;
    const TOTAL_W = _widthof(Frame<DATA_W>);
    const LANE_SEL_W = _clog2(LANES);

    input Frame<DATA_W> in_frames[LANES];
    input bit<LANE_SEL_W> sel;
    output bit<DATA_W> lane_out[LANES];
    output bit<DATA_W> selected_out;
    output bit<8> frame_bits;
}

module ModernNsxShowcase {
    AluLane<DATA_W> u_lane[LANES];
    bit<DATA_W> reg out_r[LANES] = 0;

    const for (i in 0 .. LANES) {
        u_lane[i].req = in_frames[i];
        out_r[i] := u_lane[i].resp;
        lane_out[i] = out_r[i];
    }

    selected_out = out_r[sel];
    frame_bits = 8'(TOTAL_W);
}
```

<StudioLink target="ref09" edition="1.1" title="Ref 10: ModernNsxShowcase（モダン NSX 統合リファレンス）" top="ModernNsxShowcase" autorun="verify" expect-verify="PROVED" />

### 純粋 NSL 出力と等価性確認コマンド

```sh
nsxc --edition 1.1 --top ModernNsxShowcase --emit-nsl out.nsl src/main.nsx
nsx lec --edition 1.1 --rhs-edition 1.0 --rhs-compat nsl --prove src/main.nsx out.nsl
```
