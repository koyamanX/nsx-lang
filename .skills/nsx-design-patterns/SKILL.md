---
name: nsx-design-patterns
description: モダン NSX（Edition 1.1）でパラメータ化 IP・標準ライブラリ・CPU・バス・ストリーム回路をアーキテクチャ設計・実装・リファクタリングするとき、および Intel (Quartus) / AMD (Vivado) / Gowin (GowinSynthesis) の BRAM・Byte-Enable・LUTRAM・SRL・DSP・CDC ハードウェア推論に乗せる設計パターンを選ぶときに使う。
---
<!-- SPDX-License-Identifier: Apache-2.0 -->

# モダン NSX（Edition 1.1）アーキテクチャ＆FPGA推論デザインパターン

このスキルは、**Edition 1.1 の完全パラメータ化設計（`<T, const ...>` / プロトコル注入）** と **3 ベンダ FPGA（Intel / AMD / Gowin）のハードウェア推論** を両立させるための設計パターン集です。

---

## 1. パターン選択マトリクス

| 設計課題 | 適用パターン | 主な NSX Edition 1.1 構文 |
|---|---|---|
| 状態を持たないデコード・算術・ビット操作 | 純粋組合せ `const func` | `pub const func f<const W>(bit<W> x) : bit<W>` + `T variable` |
| モジュール境界・内部の単一サイクル要求/応答 | 型安全な制御ハンドシェイク境界 | `pub struct` + `pub enum` + `#[exhaustive] match` + `func_in` / `func_out` / `func_self`（構造体 `wire` 束縛） |
| 複数ステージ・複数ポートからの共有レジスタ更新 | 単一箇所 `alt` 集約（Single-Point Mutation） | `func_self` イベント発火 → モジュール末尾の単一 `alt { ... }` |
| Ready（バックプレッシャ）の組合せ連鎖切断 | 弾性ストリーム `SkidBuffer<T>` | 2 エントリ（Main + Skid）で Valid / Ready を両方 FF 切断 |
| 大容量かつ 0 サイクル読出し（Show-Ahead）キュー | `BramFifo<T, DEPTH>`（FWFT プリフェッチ） | `SdpBram` + 2 エントリ出力スキッド段で 1cyc RAM 遅延を隠蔽 |
| 多段パイプラインと例外的なマルチサイクル処理 | `proc` リレー ＋ 局所 `state` サブ FSM | `proc_name stage(stage_reg);` + `proc` 内 `state_name` / `first_state` |
| 調停器・メモリ等の実装差し替え | モジュールプロトコル注入（DI） | `declare M<T, Arb : ArbiterProto<N> = RoundRobinArbiter<N>>` |
| 縮退ケースやレーン数・ポート数のゼロコスト生成 | コンパイル時構造生成 | `const if` + `const for (i in 0..N)` + `_clog2` / `_widthof` |
| Intel / AMD / Gowin の BRAM / SRL / DSP 推論 | 3 ベンダ推論準拠テンプレート | リセットなし `T reg`（`NSX-6.1-014`）+ `T mem` + レーン分割配列 |

---

## 2. コア・アーキテクチャ 7 パターン

### Pattern 1: 型安全な制御ハンドシェイク境界
- 複数信号を裸のビット列で並べる代わりに `pub struct` でパケット型を定義し、`func_in issue(req) : resp;` のように境界の意味を型で固定する。
- 状態分岐は `pub enum` と `#[exhaustive] match (x) { Pat: expr, }` で網羅性をコンパイル時検査する（アーム区切りは `:`）。
- モジュール内部の共通変換には構造体型 `wire` を束縛した `Pkt wire req_w; Pkt wire resp_w; func_self xform(req_w) : resp_w;` を使う（`NSX-1.3-019` / `NSX-1.5-019`。ドット付きメンバ `s.field` の直接バインドは不可）。
- 状態を持たない純粋演算は `pub const func` に切り出し、ローカル変数には未初期化 `wire` ではなく `T variable v = expr;` を使う。

### Pattern 2: 単一箇所 `alt` 集約（Single-Point Mutation）
- カウンタ・ステータス・テーブル・CSR のように複数要因から更新される共有 `reg` には、各 `proc` や `func` から直接 `:=` しない（`E4032` / `V6001` 競合の原因）。
- 各発生源からは `func_self` イベントを発火するだけにとどめ、モジュール末尾の **単一 `alt { ... }`** に優先順位順で `:=` を集約する。
- 実行時 `const func` 呼び出しは `alt` やループのガード条件に直接書けない（`E4035`）ため、事前に `wire` へ束縛してからガードに使う。

### Pattern 3: 弾性ストリーム＆Ready パス切断（`SkidBuffer` / FWFT `BramFifo`）
- 通常のパイプラインレジスタは `valid`（前方）だけを FF 切断し、`ready`（後方）は組合せ連結のまま残るため、多段接続で Fmax が急落する。
- **Carloni 2 エントリ `SkidBuffer<T>`** を挿入すると、前方 `valid` と後方 `ready` の両方がレジスタ出力になり、スループット 1 item/cycle を保ったままタイミングを完全分離できる。
- 大容量 FIFO は `SdpBram<T, DEPTH>` の出力に 2 エントリのプリフェッチ段を重ね、BRAM の 1 サイクル読出し遅延を隠蔽した **0 サイクル Show-Ahead（FWFT）** として提供する。

### Pattern 4: `proc` パイプラインリレーと同期 RAM 境界分割
- ステージ間の受け渡しデータは `Struct reg` にまとめ、`proc_name stage(stage_reg);` で明示的にリレーする（`proc_name` の仮引数に `wire` は禁止：`NSX-5.3-027`）。
- 同期 RAM の読出しデータ `rdata` を同一サイクル内でデコード・アドレス計算して次段 RAM アドレスへ戻さない。高 Fmax が必要な境界では `proc` パイプライン段または `SkidBuffer` を 1 段挟む。
- **重要（`NSX-4.2-014`）**: `func` 本体では呼び出し元 `proc` のコンテキストが切れるため、`func` 内で次段 `proc(...)` や `finish()` を呼んでも呼び出し元 `proc` は終了しない。次段遷移と `finish()` は必ず `proc` 本体から直接呼ぶ。

### Pattern 5: `proc` 内局所 `state` サブ FSM
- キャッシュミス補充・ページテーブルウォーク・反復除算のような低頻度マルチサイクル処理だけを該当 `proc` 内の `state_name` / `first_state` / `state` に閉じ込める。
- 通常ヒット経路は 1 サイクルで次段 `proc(...)` へリレーし、全体の IPC と制御見通しを保つ。
- `nsx lint` の FSM 到達性検査（`W5004`）は `alt` の `else:` 枝内の `goto` を追跡しないため、`goto` を含む状態遷移分岐には `if / else if / else` を使う。

### Pattern 6: 完全パラメータ化ジェネリクス＆プロトコル注入（DI）
- 再利用するすべての `declare` / `module` / `struct` / `const func` にはデフォルト値付きジェネリクス（`<T = bit<32>, const DEPTH = 16>` 等）を与える。これにより外部ラッパなしで単体 `nsx lint`・`nsx verify --prove`・`nsx build` が完結する。
- アドレス幅やカウンタ幅は必ず `const ADDR_W = if (DEPTH > 1) _clog2(DEPTH) else 1;`、`const CNT_W = _clog2(DEPTH + 1);` で導出し、リテラルは `ADDR_W'(0)` のように幅から生成する。
- 調停器や記憶素子など差し替えたい下位部品は、プロトコル `declare` を制約に持つモジュールパラメータ `<Arb : ArbiterProto<N> = RoundRobinArbiter<N>>` で注入（DI）する。

### Pattern 7: コンパイル時構造生成（`const if` / `const for`）
- `DEPTH == 1` の縮退実装、出力パイプライン段 `OUT_REG` の有無、Write-Forwarding `BYPASS` の有無は `const if` でゼロコストに分岐する。
- 複数ポートの制御端子配列 `func_in req[N](...)`、並列比較器、バイトイネーブルレーン配列 `SdpBram<...> lanes[LANES];` は `const for (i in 0..N)` で展開する。

---

## 3. Intel / AMD / Gowin 3ベンダ推論の鉄則

1. **データパス FF は「初期値なし `T reg r;`」、制御 FF は「初期値あり `reg v = 1'b0;`」で厳密に分離する**
   - NSX では初期値なしの `T reg r;` はリセット句を持たない `always_ff` を生成する（`NSX-6.1-014`）。`T mem ram[DEPTH];` もメモリ本体をリセットせず書込みイネーブルのみをリセットマスクする。
   - BRAM 出力レジスタ（Intel M9K/M10K/M20K `DO_REG`、AMD RAMB18/36 `DOA_REG`、Gowin BSRAM `READ_MODE=1`）、シフトレジスタ（AMD `SRL16E`/`SRLC32E`、Intel `altshift_taps`）、DSP パイプライン FF（AMD `DSP48E1/E2` `AREG/BREG/MREG/PREG`、Intel 18×18/27×27 DSP、Gowin `MULT18X18`/`MULTALU`）に吸収させる `reg` に初期値 `= 0` を付けると、ベンダ合成器がハードマクロへのパックを諦めて大規模 LUT/FF 展開にフォールバックする。
   - 一方、`valid`・ポインタ・カウンタ・FSM 状態などの制御レジスタには必ず初期値 `= 0` を付与し、`nsx verify --prove` の初期状態不定を防ぐ。
2. **Byte-Enable BRAM は Read-Modify-Write 禁止、レーン別サブモジュール配列で分割する**
   - 単一 `mem` への `ram[a] := (ram[a] & ~mask) | ...;` は非同期読出し経路を生むため 3 ベンダすべてで BRAM 推論が崩れる。
   - `SdpBram<bit<LANE_W>, DEPTH, OUT_REG, BYPASS> lanes[LANES];` と `const for (b in 0..LANES)` に分割することで、Quartus・Vivado・Gowin すべてで確定的に Byte-Enable Block RAM へ推論させる。
3. **Read-During-Write（同一番地同時 Read/Write）のベンダ差は外側バイパスで吸収する**
   - 物理 SDP BRAM の同一番地衝突時出力はベンダごとに異なる（Intel M9K `OLD_DATA`/不定、AMD `READ_FIRST`/`WRITE_FIRST`、Gowin `SDPB` `OLD_DATA`/無効）。
   - RAM 本体は全ベンダで最も確実に推論される Read-First（リセットなし `rdata_r := ram[raddr];`）に統一し、確定 Write-First が必要な場合は `const BYPASS = 1` で外側に 1 エントリ Write-Forwarding FF（`bypass_v` + リセットなし `bypass_d`）を自動付加する。
4. **DSP 推論は入力・乗算後・累算段をリセットなし（または同期クリアのみ）で直結する**
   - 18×18 以下の積和は `IN_REG -> * -> M_REG -> ACC_REG` を直結し、`clear` は非同期リセットではなく `if (clear) acc_r := ...` の同期クリアで記述する。32×32 以上は 16/17bit 部分積分割＋次段加算パイプラインで 100 MHz+ を確保する。
5. **CDC（異クロック境界）は多ビット直接同期を禁止する**
   - 単ビット制御は 2〜3 段 FF、ポインタは Gray コード（`bin_to_gray` / `gray_to_bin`）、多ビット構造体は閉ループ Req/Ack ハンドシェイクまたは異クロック FIFO で受け渡す。

---

## 4. 形式検証駆動チェックリスト（Design for Verification）

新しいパターン・IP を実装したら、デフォルト特殊化と非デフォルトパラメータの両方で以下を完走させる：

```sh
nsx fmt && nsx fmt --check
nsx check
nsx lint --deny-warnings
nsx verify --prove --top <ModuleName>
nsx build --emit-nsl
nsx test --coverage
```

---

## 5. コンパイル・形式証明済みテンプレート集（References）

- パターン 1〜7 の実装テンプレート（ハンドシェイク・`alt` 集約・`SkidBuffer`・`proc`+`state`・DI プロトコル）:
  [コア＆パイプライン実装テンプレート集](./references/core-and-pipeline-patterns.md)
- Intel / AMD / Gowin 推論条件比較表と実装テンプレート（`SdpBram`・`ByteEnableSdpBram`・`BramFifo`・`ShiftRegSrl`・`DspMac`）:
  [Intel / AMD / Gowin 推論準拠 IP テンプレート集](./references/vendor-inference-patterns.md)
