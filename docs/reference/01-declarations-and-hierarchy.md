<!-- SPDX-License-Identifier: Apache-2.0 -->
# 2. 内部宣言・記憶素子・構造体・階層化

この章では `module` 内部で宣言する配線（`wire`）・レジスタ（`reg`）・メモリ（`mem`）・構造体（`struct`）・自己制御端子（`func_self`）・パラメータ（`param_int` / `param_str`）・子モジュール階層化を解説します。

## 内部配線 `wire`

```text
wire flag;
wire bus[8];
```

- 同一サイクル内の組合せ計算結果を伝える信号線です。
- 複数ブロックで共有する配線だけを `module` 先頭に置き、単一の `func`・`proc`・`state`・`{ ... }` 内でしか使わない一時配線はそのブロック先頭へ最小スコープで宣言します。

## レジスタ `reg`（リセットあり / リセットなし）

```text
reg counter[8] = 8'd0;   // リセット初期値あり（p_reset 時に 8'd0 へ初期化）
reg pipe_data[8];        // 初期値なし（リセット非接続、データパス FF 向け）
```

- 初期値を指定した `reg` はリセット時にその定数へ初期化されます。初期値には幅変換キャスト式（例：`8'(0)`）ではなく、整数定数式またはビットリテラルを直接書きます（`E4010`）。
- 初期値を省略した `reg` はリセット配線を持たない純粋なデータパス FF となり、パイプライン段の面積・配線コストを抑えられます。

## メモリ `mem`

```text
mem ram[256][32];                                  // 深さ 256 × 幅 32 ビット
mem bits[16];                                      // 幅省略時は 1 ビット × 深さ 16
mem gain_lut[4][6] = { 6'd1, 6'd2, 6'd4, 6'd8 };   // 初期値列付きテーブル / ROM
```

- **読出し**: `gain_lut[idx]` は同一サイクルに値を取得します。語内ビットスライス `gain_lut[idx][3 : 0]` も直接記述できます。
- **書込み**: `gain_lut[idx] := wdata;` で次のクロック立ち上がりに同期書込みを行います。
- **合成と安全性**: 添字には `wire idx[ADDR_W];` のように明示幅の信号を使うと暗黙切り捨て（`W5003`）と範囲外アクセス（`V6004`）を防げます。大容量記憶を Block RAM 推論に乗せる場合は、読出し結果を `reg` へ同期ラッチする構成にします。
- **モダン NSX の拡張（`bit<W>`・一般化配列・型付きメモリ）**: `edition = "1.1"` では `bit<8> wire bus;`・`bit<8> reg cnt = 8'd0;` の前置型、配列宣言 `reg arr[N][W] = 0;` / `T reg arr[N] = 0;` と実行時動的添字 `arr[idx]` / `arr[idx] := val;`（`NSX-8.7`）、および構造体・列挙型を要素とする `T mem ram[DEPTH];`（`NSX-8.6-003`）が使えます。

## 構造体 `struct` と構造体変数

```text
struct Packet {
    tag[2];
    payload[6];
};

Packet reg cur_pkt = { 2'd0, 6'd0 };   // メンバ順の波括弧初期化（または 0 で全ビット0）
Packet wire next_pkt;                  // 構造体型の内部配線
Packet reg queue[4] = 0;               // 構造体レジスタ配列（edition = "1.1"・配列初期値はスカラー定数のみ）
```

- `struct` 定義の末尾にはセミコロン **`};`** が必須です（`EBNF-054`）。
- メンバは宣言順に上位ビット（MSB）から下位ビット（LSB）へ隙間なくパックされます。
- **構造体全体への代入** `next_pkt = { in_tag, val };` や `cur_pkt := next_pkt;`、個別メンバ参照 `cur_pkt.tag`、個別メンバ書込み `cur_pkt.tag := 2'd1;` のいずれも記述可能です。
- **モダン NSX の第一級 `struct` と名前付きリテラル**: `edition = "1.1"` では `struct` メンバに `bit<W>`・`enum`・入れ子 `struct` を指定でき、入出力ポートへの直接配置や名前付きリテラル `Packet { tag = 2'd1, payload = val }`（欠落・重複は `E4001`、型幅不一致は `E4033`）が使えます。

## 自己制御端子 `func_self`

```text
wire mix_a[6];
wire mix_b[6];
wire mix_y[6];
func_self mix_fn(mix_a, mix_b): mix_y;

func mix_fn {
    return mix_a + mix_b;
}
```

- モジュール内部専用の組合せ関数・イベントトリガです。
- 引数および戻り値（`: mix_y`）には、自モジュールで宣言した平坦な `wire` をバインドします（構造体メンバや外部端子は不可：`NSX-1.3-019`。なおモダン NSX では `Packet wire arg;` のような構造体型 `wire` や制御端子配列 `func_self f[N](arg): ret;` も使用できます）。

## パラメータ（`param_int` / `param_str`）と子モジュール階層化

```text
declare ScaleCell {
    param_int BIAS = 1;
    input din[6];
    output dout[6];
}

// 親モジュール内でのインスタンス化
ScaleCell u_default;            // 既定値（BIAS = 1）
ScaleCell u_scale(BIAS = 2);    // 名前付きパラメータ上書き（位置指定 ScaleCell u_scale(2); も可）
ScaleCell lane[4];              // インスタンス配列（lane[0]..lane[3]、generate で配線）
```

- `param_int`（展開時整数）と `param_str`（展開時文字列）は `declare` 内およびファイルトップレベルで宣言できます。モダン NSX ではこれに加えて、値型・定数・プロトコル制約付きモジュールを単相化するジェネリクス `<T, const N = 4, M : Proto>` と `: Proto` 継承/構造的適合が利用できます（`NSX-8.9`）。
- 親からは `u_scale.din = in_payload;` で入力を駆動し、`u_scale.dout` で出力を読みます。子が `func_in` を持つ場合は `u_child.step(val)` のようにメソッド形式で呼び出せます。

## 実行例：構造体・メモリ・`func_self`・子モジュール階層（`PacketStage`）

`struct`、リセットあり `reg`（`cur_pkt`）、リセットなし `reg`（`raw_tap`）、初期値付き `mem`（`gain_lut`）、`func_self`、およびパラメータ上書き子モジュール `ScaleCell u_scale(BIAS = 2)` を統合した例です。

<!-- nsx-doc-test: id=ref01 top=PacketStage verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
struct Packet {
    tag[2];
    payload[6];
};

declare ScaleCell {
    param_int BIAS = 1;
    input din[6];
    output dout[6];
}

module ScaleCell {
    dout = din + 6'(BIAS);
}

declare PacketStage {
    input in_tag[2];
    input in_payload[6];
    input wr_lut;
    input lut_idx[2];
    input lut_wdata[6];
    func_in push(in_tag, in_payload);
    output out_tag[2];
    output out_payload[6];
    output tap_out[6];
}

module PacketStage {
    ScaleCell u_scale(BIAS = 2);
    Packet reg cur_pkt = { 2'd0, 6'd0 };
    reg raw_tap[6];
    mem gain_lut[4][6] = { 6'd1, 6'd2, 6'd4, 6'd8 };
    wire mix_a[6];
    wire mix_b[6];
    wire mix_y[6];
    func_self mix_fn(mix_a, mix_b): mix_y;

    func mix_fn {
        return mix_a + mix_b;
    }

    if (wr_lut) {
        gain_lut[lut_idx] := lut_wdata;
    }

    u_scale.din = in_payload;

    func push {
        Packet wire next_pkt;
        wire lut_val[6];
        lut_val = gain_lut[in_tag];
        next_pkt = { in_tag, mix_fn(u_scale.dout, lut_val) };
        cur_pkt := next_pkt;
        raw_tap := in_payload;
    }

    out_tag = cur_pkt.tag;
    out_payload = cur_pkt.payload;
    tap_out = raw_tap;
}
```

<StudioLink target="ref01" title="Ref 2: PacketStage（struct / reg / mem / func_self / 階層化）" top="PacketStage" autorun="verify" />

### ツールでの構造図確認

```sh
nsx diagram --kind block --format svg --top PacketStage --output packet_stage.svg
```
