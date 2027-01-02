<!-- SPDX-License-Identifier: Apache-2.0 -->
# 第1章：型安全な信号・`enum`・`#[exhaustive] match`（RGB LED コマンドデコーダ）

NSX 1.1 では、従来の NSX 1.0 との完全互換を保ちながら、大規模な RTL を型安全かつ簡潔に書ける **モダン NSX** が導入されました。本章では、RGB LED 制御コマンドをデコードする回路を通じて、モダン NSX の核となる **型システムとパターンマッチ** を学びます。

## 1. モダン NSX を有効にする

`nsx new` で作成したプロジェクトの `nsx.toml` は、NSX 1.1 以降では既定で `edition = "1.1"` になります。既存の従来構文プロジェクトを移行する場合は、`nsx.toml` の `[package]` セクションで指定します。

```toml
[package]
name = "rgb_led_demo"
version = "0.1.0"
edition = "1.1"
```

> [!TIP]
> 単体コンパイラ `nsxc` や `nsx sim` / `nsx diagram` / `nsx lec` を直接実行する場合は `--edition 1.1` を指定します。

## 2. `bit` / `bit<W>`・`enum`・第一級 `struct` と型付きメモリ

モダン NSX では、ビット幅を前置型 `bit`（1ビット）・`bit<W>`（`W` ビット）として書けるほか、列挙型 `enum` や構造体 `struct` を入出力端子・メモリ・`func_self` の型としてそのまま扱えます。

- **`bit` / `bit<W>` と明示キャスト**：`input bit<4> ch;` は `input ch[4];` と同義です。明示的な幅変換には `bit<8>'(expr)`（ゼロ拡張・切り詰め）や `bit<8>#(expr)`（符号拡張）も使えます。
- **`enum` と符号化属性**：
  - 既定は最小ビット幅の `#[encoding(binary)]`、ワンホットは `#[encoding(onehot)]`、隣接遷移が 1 ビット差のグレイコードは `#[encoding(gray)]` を指定できます。
  - 異なる `enum` 同士や通常のビット列との暗黙の混用はエラー（`E4031`）で防がれ、明示変換 `LedCmd'(raw_bits)` だけを受け付けます。
- **第一級 `struct`・名前付きリテラル・型付き `T mem`**：
  - `output RgbColor rgb_out;` のように構造体を直接ポートにでき、`RgbColor { r = 4'hF, g = 4'h0, b = 4'h0 }` の名前付きリテラルでフィールドの欠落・重複・型不一致をコンパイル時に検出します（`E4001`・`E4033`）。
  - `RgbColor mem palette[4] = { ... };` のように構造体や `enum` を要素型に持つメモリも宣言でき、`func_self` の引数・戻り値にも `struct` 型 `wire` を直接バインドできます。

## 3. `match` と `#[exhaustive]` 網羅性検査

`match (対象) { パターン : 本体, ... }` は、値式としても動作文としても使え、以下のパターンを組み合わせて記述できます（アーム末尾には必ずワイルドカード `_` が必要です）：

| パターン構文 | 意味 | 例 |
| --- | --- | --- |
| `Enum::Variant` | 列挙バリアント一致 | `LedCmd::Boost` |
| `P1 \| P2` | OR パターン | `LedCmd::Warm \| LedCmd::Cool` |
| `lo ..= hi` | 閉区間範囲（定数） | `4'd0 ..= 4'd3` |
| `4'b10??` | ドントケア `?` 付きビット列 | `4'b11??` |
| `_` | 末尾ワイルドカード（必須） | `_ : 1'b0` |

> [!IMPORTANT]
> `match` の `_` を除く先行アーム同士が互いに素なら並列選択（`any` 相当）、重なりがある場合は記述順の優先選択（`alt` 相当）へ自動変換されます（`NSX-8.4-006`）。さらに **`#[exhaustive]`** を付けると、末尾の `_` を除いた先行アームだけで全バリアント／全ビット値が網羅されているかをコンパイル時に検査します。

### コンパイル時に網羅漏れを検出する例（`E4032`）

新しい `enum` バリアントを追加して `match` の更新を忘れた場合でも、`#[exhaustive]` を付けていれば `nsx check` の時点で即座にエラー `E4032` として検出されます。

<!-- nsx-doc-test: edition=1.1 expect-compile-error=E4032 -->
```nsx
// SPDX-License-Identifier: Apache-2.0
// 【コンパイルエラー例 E4032】#[exhaustive] match で LedMode::Solid が未網羅
enum LedMode {
    Off,
    Blink,
    Solid,
}

declare MissingModeCase {
    input LedMode mode;
    output bit active;
}

module MissingModeCase {
    #[exhaustive]
    active = match (mode) {
        LedMode::Off : 1'b0,
        LedMode::Blink : 1'b1,
        _ : 1'b0,
    };
}
```

## 4. 実践回路：RGB LED コマンドデコーダ `RgbCmdDecoder`

ワンホット符号化の `enum`（`LedCmd`）、構造体ポート（`RgbColor`）、型付きパレットメモリ（`RgbColor mem`）、構造体 `wire` を使う `func_self`、および `#[exhaustive] match`（式形式・文形式）を統合した RGB LED コントローラです。

<!-- nsx-doc-test: edition=1.1 group=ed11-ch01-rgb path=src/RgbCmdDecoder.nsx top=RgbCmdDecoder verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
#[encoding(onehot)]
enum LedCmd {
    Off,
    Preset,
    Warm,
    Boost,
}

struct RgbColor {
    bit<4> r;
    bit<4> g;
    bit<4> b;
};

declare RgbCmdDecoder {
    input LedCmd cmd;
    input bit<2> preset_idx;
    input bit<4> level;
    func_in apply(cmd, preset_idx, level);
    output RgbColor rgb_out;
    output bit high_power;
}

module RgbCmdDecoder {
    RgbColor reg cur_rgb = RgbColor { r = 4'h0, g = 4'h0, b = 4'h0 };
    RgbColor mem palette[4] = {
        RgbColor { r = 4'hF, g = 4'h2, b = 4'h2 },
        RgbColor { r = 4'h2, g = 4'hF, b = 4'h4 },
        RgbColor { r = 4'h2, g = 4'h6, b = 4'hF },
        RgbColor { r = 4'hF, g = 4'hD, b = 4'h6 }
    };
    RgbColor wire dim_in;
    RgbColor wire dim_out;
    func_self half_bright(dim_in) : dim_out;

    func half_bright {
        return RgbColor {
            r = { 1'b0, dim_in.r[3:1] },
            g = { 1'b0, dim_in.g[3:1] },
            b = { 1'b0, dim_in.b[3:1] },
        };
    }

    func apply {
        RgbColor wire base_col;
        RgbColor wire next_col;

        base_col = palette[preset_idx];

        #[exhaustive]
        match (cmd) {
            LedCmd::Off : next_col = RgbColor { r = 4'h0, g = 4'h0, b = 4'h0 },
            LedCmd::Preset : next_col = if (level < 4'd8) half_bright(base_col) else base_col,
            LedCmd::Warm : next_col = RgbColor { r = 4'hF, g = 4'h8, b = 4'h2 },
            LedCmd::Boost : next_col = RgbColor { r = 4'hF, g = 4'hF, b = 4'hF },
            _ : next_col = RgbColor { r = 4'h0, g = 4'h0, b = 4'h0 },
        }

        cur_rgb := next_col;
    }

    rgb_out = cur_rgb;

    high_power = match (cur_rgb.r) {
        4'd0 ..= 4'd7 : 1'b0,
        4'b11?? : 1'b1,
        _ : 1'b0,
    };
}
```

::: details 同梱テストベンチ（tests/TbRgbCmdDecoder.nsx）
<!-- nsx-doc-test: edition=1.1 group=ed11-ch01-rgb path=tests/TbRgbCmdDecoder.nsx -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare TbRgbCmdDecoder simulation {}

module TbRgbCmdDecoder {
    RgbCmdDecoder dut;

    _init {
        seq {
            dut.apply(LedCmd::Preset, 2'd0, 4'd12);
            _delay(1);
            if ((dut.rgb_out.r != 4'hF) | (dut.high_power != 1'b1)) {
                _stop("Preset full failed");
            }
            _display("Preset full -> r=%x g=%x b=%x hp=%b", dut.rgb_out.r, dut.rgb_out.g, dut.rgb_out.b, dut.high_power);

            dut.apply(LedCmd::Preset, 2'd0, 4'd4);
            _delay(1);
            if ((dut.rgb_out.r != 4'h7) | (dut.high_power != 1'b0)) {
                _stop("Preset dimmed failed");
            }
            _display("Preset dim  -> r=%x g=%x b=%x hp=%b", dut.rgb_out.r, dut.rgb_out.g, dut.rgb_out.b, dut.high_power);

            dut.apply(LedCmd::Boost, 2'd0, 4'd0);
            _delay(1);
            if ((dut.rgb_out.r != 4'hF) | (dut.rgb_out.b != 4'hF)) {
                _stop("Boost failed");
            }
            _display("Boost       -> r=%x g=%x b=%x hp=%b", dut.rgb_out.r, dut.rgb_out.g, dut.rgb_out.b, dut.high_power);

            dut.apply(LedCmd::Off, 2'd0, 4'd0);
            _delay(1);
            if (dut.rgb_out.r != 4'h0) {
                _stop("Off failed");
            }
            _finish;
        }
    }
}
```
:::

<StudioLink target="ed11-ch01-rgb" edition="1.1" title="モダン NSX 第1章-A: RgbCmdDecoder（SMT 形式証明 PROVED）" top="RgbCmdDecoder" autorun="verify" expect-verify="PROVED" label="▶ Web Studio で SMT 安全性証明を確認" />

<StudioLink target="ed11-ch01-rgb" edition="1.1" title="モダン NSX 第1章-B: RgbCmdDecoder（4値シミュレーション波形）" top="RgbCmdDecoder" autorun="sim" label="▶ Web Studio でシミュレーション波形を確認" />

[次章](./02-const-func-and-arrays.md)では、`const`・純粋関数 `const func`・`const for` 展開、一般化配列・制御端子配列・動的インデックス、およびモダン NSX の手続きレジスタ所有制約を学びます。
