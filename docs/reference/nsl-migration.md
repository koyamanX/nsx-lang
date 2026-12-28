<!-- SPDX-License-Identifier: Apache-2.0 -->
# NSL 移行ガイド & `--compat=nsl` 互換リファレンス

NSX（Next Synthesis eXtended）は、既存の NSL（Next Synthesis Language）資産との後方互換性を重視して独立に設計・実装された言語およびツールチェーンです（プロジェクトの独立性と参照資料の位置付けについてはリポジトリ直下の `NOTICE.md` を参照してください）。

既存の `.nsl` 資産は、**第1ステップとして `--compat=nsl` で無改変ビルド＆シミュレーション確認**を行い、**第2ステップとして `nsx lec --prove` で等価性を数学的に保証しながら厳格な NSX 1.0（`--compat=strict`）へ段階移行**できます。

## 1. `--compat=nsl` 後方互換モードの有効化

- **`nsxc` / `nsx sim` / `nsx diagram` / `nsx ppa`**：`--compat=nsl`（または `--compat nsl`）を指定します。なお、`nsx lec` および `nsx ppa` では入力ファイルがすべて `.nsl` 拡張子の場合、`--compat` 省略時にも自動的に `nsl` 互換モードが選択されます（`CLI-1.6-001`、`CLI-1.8-001`）。
- **`nsx.toml` でプロジェクト全体に適用する場合**：
  ```toml
  [build]
  sources = ["src/legacy_core.nsl"]
  top = "LegacyCore"
  options = ["--compat", "nsl"]
  ```

## 2. `--compat=strict` と `--compat=nsl` の仕様差分一覧

`specs/COMPATIBILITY_GUIDE.md` に定められた両モードの差異は次の4項目に整理されます。

| 項目 | `--compat=strict`（NSX 1.0 既定） | `--compat=nsl`（後方互換モード） | NSX 1.0 への推奨書き換え |
| --- | --- | --- | --- |
| **Verilog / SystemVerilog 追加予約語（231語）** | `do`, `int`, `byte`, `bit`, `logic`, `priority`, `final` 等の231語も識別子として禁止（`NSX-1.1-020`, `NSX-A.2-004`） | NSL 本来の予約語40語のみ禁止し、残り231語は識別子として受理（SV 出力時に `\do ` のように IEEE 1800 エスケープ識別子化） | `do_exec`, `byte_val`, `prio` などの予約語でない識別子へ改名する |
| **構造体型キャスト `(StructT)(expr)`** | エラー | 構造体 `StructT` の MSB 先頭パック配置へのビット列再解釈として受理（直後の `.member` 参照も可） | `StructT wire view; view = expr;` で構造体型 `wire` に一度受けてメンバを参照する（`NSX-1.5-019`, `NSX-1.5-021`） |
| **制御端子呼び出し直後の信号選択 `f(x).sig` / `u.f(x).port`** | エラー | 制御端子を起動しつつ同一サイクルに `sig` または `u.port` を読む式として受理 | `func_in f(x) : ret_port;` の戻り値宣言を使うか、`u.f(x); y = u.port;` のように呼び出し文と信号参照を分ける |
| **旧 NSL 補助記法** | 厳格な NSX 1.0 文法を適用 | ① `for (r := a, b)` 範囲反復<br>② `for ({a := 0; b := 1;}; ...)` ブロック初期化<br>③ `.{a, b} := expr;` 同期分配<br>④ 演算項中の括弧なし `if (...) ... else ...`<br>⑤ `(W)'b...` 括弧付き幅基数リテラル<br>⑥ 外部 `declare` 子の暗黙クロック接続<br>⑦ `_init` からの手続き起動 | ① `for (r := a; r <= b; r++)`<br>② `for (a := 0, b := 1; ...)`（`NSX-3.3-040`）<br>③ `wire` に `.{w1, w2} = expr;` で分配して `:=` する<br>④ `(if (c) t else f)` と丸括弧で囲む |

## 3. 書き換え実例（`--compat=nsl` から `--compat=strict` へ）

### 移行前（`--compat=nsl` でそのまま受理される記述）

以下の回路は、SystemVerilog 予約語 `byte` を端子名に使い、構造体型キャスト `(FrameHdr)(raw_in).tag` を用いた既存 NSL スタイルの記述です（`--compat=nsl` でコンパイルを通過します）。

<!-- nsx-doc-test: id=mig-legacy-nsl compat=nsl top=LegacyDecoder -->
```nsx
// SPDX-License-Identifier: Apache-2.0
struct FrameHdr {
    tag[3];
    len[5];
};

declare LegacyDecoder {
    input byte[8];
    output out_tag[3];
    output out_len[5];
}

module LegacyDecoder {
    out_tag = (FrameHdr)(byte).tag;
    out_len = (FrameHdr)(byte).len;
}
```

### 移行後（厳格な NSX 1.0 `--compat=strict` 準拠記述）

予約語 `byte` を `in_byte`（外部インターフェースを維持して等価検証する場合は端子名のみ揃えるかラッパを置く）に改め、構造体型 `wire` を介してメンバを参照します。

<!-- nsx-doc-test: id=mig-modern-nsx top=ModernDecoder verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
struct FrameHdr {
    tag[3];
    len[5];
};

declare ModernDecoder {
    input in_byte[8];
    output out_tag[3];
    output out_len[5];
}

module ModernDecoder {
    FrameHdr wire hdr;

    hdr = in_byte;
    out_tag = hdr.tag;
    out_len = hdr.len;
}
```

## 4. `func_self` と `proc_name` の仮引数制約の確認

NSX 1.0 の厳格仕様では、ハードウェア上の信号責務を明確にするため次の制約を定めています（`specs/COMPATIBILITY_GUIDE.md`）：

1. **`func_self` の仮引数・戻り値**には、自モジュールで宣言した **`wire` のみ**を指定します（`NSX-1.3-019`）。`output` や `inout` を直接 `func_self` の仮引数に置いていた既存コードは、内部 `wire` を仮引数にして出力端子へ転送するよう整理します。
2. **`proc_name` の仮引数**には、自モジュールで宣言した **`reg`（通常のレジスタまたは構造体型レジスタ）のみ**を指定します（`NSX-1.4-012`、`NSX-4.2-002`）。構造体型の `wire` を仮引数にしていた場合は `StructT reg arg_r;` に変更します。

## 5. `nsx lec --prove` によるリファクタリング前後の数学的等価検証

外部端子名を保ったまま内部記述を `--compat=nsl` から NSX 1.0（`--compat=strict`）へリファクタリングした際は、`nsx lec --prove` を使うことで、k-帰納法が成立（`PROVED`、終了コード `0`）した場合に**全入力パターン・非有界サイクルにわたってすべての外部出力（`output`）および双方向端子（`inout`）が完全一致すること**を証明できます（内部レジスタ対は帰納法の候補不変条件としてのみ利用されます。なお、帰納ステップが未確定 `INCONCLUSIVE` となった場合は等価性は証明されず終了コード `1` を返します：`CLI-1.6-001`、`CLI-1.6-002`、`CLI-1.6-006`）：

```sh
# 左辺 legacy.nsl (--compat=nsl 自動適用) と 右辺 refactored.nsx (--compat=strict) の非有界等価証明
nsx lec legacy.nsl refactored.nsx --top MyCore --rhs-top MyCore --prove

# --prove を省略した場合は有界等価検査（既定 --bound 20 サイクルまで探索、それ以降のサイクルで初めて生じる差分は未検出）を実行し、
# 境界内で出力不一致が見つかれば最短差分反例波形を VCD/JSON に出力（必要に応じて --bound K を増やすか --prove を併用）
nsx lec legacy.nsl refactored.nsx --top MyCore --rhs-top MyCore --bound 50 --wave diff_cex.vcd
```
