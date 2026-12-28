<!-- SPDX-License-Identifier: Apache-2.0 -->
# 構造体・階層設計と `-O0 --debug` 観測性

大規模な SoC やプロセッサパイプラインを可読性高く設計するには、関連する信号をひとまとまりにする **構造体（`struct`）**、再利用可能な **パラメータ化モジュール（`param_int`）と `generate` 展開**、クロックドメイン境界を明示する **`interface` モジュール**、そして生成 SystemVerilog 上での波形デバッグを容易にする **`-O0 --debug` 1対1出力モード**を組み合わせます。

## 1. MSB 先頭パック構造体（`struct`）の規則

トップレベルで定義する `struct` は、宣言順に最上位ビット（MSB）から下位ビット（LSB）へ隙間なくパックされます（`NSX-1.5-017`〜`NSX-1.5-025`）：

- `struct PacketHdr { valid_bit; op_code[3]; payload[12]; };` は合計16ビットとなり、`valid_bit` がビット15、`op_code` がビット14〜12、`payload` がビット11〜0を占めます。
- **波括弧初期化**：`PacketHdr reg stage_r = {1'b0, 3'd0, 12'h000};` のようにメンバ順の初期値列を指定できます（`NSX-1.5-024`）。
- **メンバ別並列更新**：異なる構造体メンバへの同時書き込み（`hdr.op_code := ...;` と `hdr.payload := ...;`）は互いに独立した書き込み先として扱われ、競合になりません（`NSX-5.3-022`）。
- **ベクトル相互転送**：構造体全体と同一ビット幅のベクトル（16ビットの `input` / `output` / `wire`）の間でそのまま転送できます（`NSX-1.5-021`）。

## 2. パラメータ化子配列と `generate` 展開の実践例

以下の回路では、構造体 `LaneEntry`、`param_int` によるビット幅パラメータ化、`FilterLane lanes[4];` 子インスタンス配列、および `generate` 構造展開（`NSX-5.2-001`〜`NSX-5.2-009`）を組み合わせて4レーン並列パケットフィルタを構成しています。

<!-- nsx-doc-test: id=pat-struct-hier path=src/main.nsx top=QuadPacketSwitch verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
struct PacketFrame {
    valid_flag;
    dest_id[2];
    data_word[8];
};

declare FilterLane {
    param_int TARGET_ID = 0;
    input raw_frame[11];
    output matched;
    output out_word[8];
}

module FilterLane {
    PacketFrame wire view;
    PacketFrame reg latched = {1'b0, 2'd0, 8'h00};
    wire hit;

    // 11ビット入力ベクトルを構造体ビューへそのまま展開 (NSX-1.5-021)
    view = raw_frame;
    hit = view.valid_flag & (view.dest_id == 2'(TARGET_ID));

    if (hit) {
        latched.valid_flag := 1'b1;
        latched.dest_id := view.dest_id;
        latched.data_word := view.data_word;
    } else {
        latched.valid_flag := 1'b0;
    }

    matched = latched.valid_flag;
    out_word = latched.data_word;
}

declare QuadPacketSwitch {
    input in_frame[11];
    output hit_mask[4];
    output lane0_data[8], lane1_data[8], lane2_data[8], lane3_data[8];
}

module QuadPacketSwitch {
    FilterLane lane0(TARGET_ID = 0);
    FilterLane lane1(TARGET_ID = 1);
    FilterLane lane2(TARGET_ID = 2);
    FilterLane lane3(TARGET_ID = 3);

    lane0.raw_frame = in_frame;
    lane1.raw_frame = in_frame;
    lane2.raw_frame = in_frame;
    lane3.raw_frame = in_frame;

    hit_mask = {lane3.matched, lane2.matched, lane1.matched, lane0.matched};
    lane0_data = lane0.out_word;
    lane1_data = lane1.out_word;
    lane2_data = lane2.out_word;
    lane3_data = lane3.out_word;
}
```

<StudioLink target="pat-struct-hier" title="デザインパターン: struct パック構造体 & パラメータ化4レーン階層回路" top="QuadPacketSwitch" autorun="diagram" />

### `generate` と `variable` によるビット並列展開

同一モジュール内でビットスライスや子インスタンス配列 `Child u[N];` を一括配線するときは、展開用整数 `integer` と一時端子 `variable` を `generate` ループで組み合わせます（展開時にすべて並列回路へ解決され、クロックサイクルを一切消費しません：`NSX-5.2-009`）。

<!-- nsx-doc-test: id=pat-generate-array path=src/main.nsx top=ByteBitReverser verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare BitCell interface {
    input d_in;
    output d_out;
}

module BitCell {
    d_out = d_in;
}

declare ByteBitReverser {
    input in_byte[8];
    output rev_byte[8];
}

module ByteBitReverser {
    integer i;
    variable packed_rev[8];
    BitCell cells[8];

    generate (i = 0; i < 8; i++) {
        cells[i].d_in = in_byte[7 - i];
        packed_rev[i] = cells[i].d_out;
    }

    rev_byte = packed_rev;
}
```

<StudioLink target="pat-generate-array" title="デザインパターン: interface モジュール配列と generate 並列展開" top="ByteBitReverser" autorun="diagram" />

> [!NOTE]
> `BitCell` に付けた **`interface` 修飾子**（`NSX-1.2-019`〜`NSX-1.2-021`）は、暗黙の `m_clock` と `p_reset` の自動生成を抑制します。純粋な組み合わせセルや、異なるクロックドメイン（CDC）・外部 SystemVerilog IP の明示クロック結線ラッパには `interface` を使用します。

## 3. `-O0 --debug` とデバッグシンボルマップによる RTL 観測性

通常のリリースビルド（既定の `-O2`）では CIRCT 最適化によって中間 `wire` の畳み込みが行われますが、外部 SystemVerilog シミュレータ（Verilator / VCS / Xcelium 等）や波形ビューア（GTKWave / Surfer）で NSX の内部信号・構造体メンバ・FSM 状態をそのまま観測したい場合は **`--debug`**（または `-O0`）を指定します（`CLI-1.0-006`、`CLI-2.0-012`）：

```sh
# -O0 1:1 デバッグ SystemVerilog とシンボル対応表 (.debug.json) を同時出力
nsx build --debug --emit-debug-map target/quad_switch.debug.json

# 単体ファイルで nsxc を直接呼ぶ場合（quad_switch.sv と quad_switch.debug.json を出力）
nsxc --debug --output build/quad_switch.sv src/main.nsx
```

| 最適化フラグ | 主な用途 | 生成 SystemVerilog の特徴 |
| --- | --- | --- |
| `-O2`（既定） | FPGA / ASIC 論理合成リリース出力 | CIRCT 最適化パスをフル適用したコンパクトな合成向け RTL |
| `-O1` | 軽量最適化ビルド | 階層と主要構造を保ちつつ冗長な中間式を簡約化 |
| `-O0` / `--debug` | RTL 波形デバッグ・カバレッジ照合・LEC 対照 | NSX の `wire`・`reg`・`struct` メンバ・FSM 状態名を1対1で保持し、`.debug.json` にソース行番号との双方向マップを出力 |
