<!-- SPDX-License-Identifier: Apache-2.0 -->
# 第2章：`const func`・`const for` と配列（マルチチャネル LED 調光バンク）

複数チャネルの PWM LED やパイプラインレーンを記述するとき、従来構文ではプリプロセッサマクロ `#define` と `integer` / `generate` を組み合わせていました。モダン NSX では、**`const` 定数・`const func`・`const if` / `const for`・一般化配列・制御端子配列・動的インデックス**により、型とスコープを保ったままゼロオーバーヘッドで回路構造を生成できます。

## 1. `const`・`_clog2` / `_widthof` と `const func`

- **`const` と型クエリ**：`const CHANNELS = 4;`、`const CH_W = _clog2(CHANNELS);`、`_widthof(T_or_signal)` により、ビット幅や配列長をコンパイル時に安全に計算できます（`declare` 内の `const` は対応する `module` から再宣言なしで参照可能です）。
- **純粋関数 `const func`**：記憶素子や副作用（`:=`、`proc` 起動、再帰など）を持たない純粋な計算を切り出します。
  - 実引数がすべて定数なら **展開時に定数畳み込み** されます（`const MAX_DUTY = clamp_u8(200);` のように使用可能）。
  - 実引数に実行時信号が含まれる場合は、クロックサイクルを消費しない **0サイクルの組合せ論理** として展開されます。ローカル変数には `<Type> variable tmp = ...;` を使います。

> [!TIP]
> 実行時信号を渡す `const func` 呼び出しは、`alt` やループのガード条件へ直接置けません（`E4035`）。判定結果を使いたい場合は `wire` に一度受けてから分岐条件に指定してください。

## 2. `const if` / `const for` と一般化配列・動的インデックス

- **`const for (ch in 0 .. CHANNELS) { ... }`**（閉区間 `0 ..= 3` も可）：従来構文の `integer k; generate (k = 0; k < 4; k++)` に代わり、不変な展開時整数 `ch` で宣言・配線・制御端子定義を一括展開します。クロックは一切消費しません。
- **`const if (ENABLE_GAMMA) { ... } else { ... }`**：選択されなかった分岐は名前解決・型検査の対象外となるため、オプション機能に応じたポートやレジスタの有無を安全に切り替えられます。
- **一般化配列と制御端子配列**：
  - `bit<8> reg duty_r[CHANNELS] = 0;`（または `reg duty_r[CHANNELS][8] = 0;`）のように配列を簡潔に宣言できます。
  - `func_in set_ch[CHANNELS](ch_val);` のように制御端子自体も配列化できます（引数・戻り値ポートも同一長 `CHANNELS` の配列である必要があります：`E4034`）。
- **実行時動的インデックス**：`duty_r[sel_ch]` で実行時信号 `sel_ch` による読出し、`duty_r[sel_ch] := new_val;` で該当 1 要素だけの同期更新ができます（添字が配列長以上のときは何も更新されません：`NSX-8.7-005`）。

## 3. モダン NSX の手続き仮引数レジスタ所有制約

モダン NSX の厳格モード（`--compat=strict`）では、`proc_name` の仮引数に束縛したレジスタは **その手続きに専有所有** されます。

- 同じレジスタを複数の `proc_name` 仮引数へ重複束縛することは禁止されます。
- `proc_name` に所有されたレジスタへ、手続き起動の実引数渡し以外の直接 `:=` 書込みを行うと、コンパイルエラー **`E4012`** で即座に拒否されます。

### コンパイル時に所有制約違反を検出する例（`E4012`）

<!-- nsx-doc-test: edition=1.1 expect-compile-error=E4012 -->
```nsx
// SPDX-License-Identifier: Apache-2.0
// 【コンパイルエラー例 E4012】proc_name 仮引数に束縛したレジスタへの直接 := 書込み
declare BadProcOwner {
    input bit<4> req_v;
    func_in start(req_v);
    func_in clobber(req_v);
    output bit<4> out_v;
}

module BadProcOwner {
    bit<4> reg arg_r = 4'd0;
    proc_name Worker(arg_r);

    func start {
        if (~Worker) {
            Worker(req_v);
        }
    }

    func clobber {
        arg_r := req_v; // Error E4012 (NSX-8.11-001): Worker 所有レジスタへ直接 := できない
    }

    proc Worker {
        finish();
    }

    out_v = arg_r;
}
```

## 4. 実践回路：4チャネル PWM LED 調光バンク `LedPwmBank`

`const`・`_clog2`・`const func`（定数畳み込みと組合せ展開の双方）・`const for`・制御端子配列 `func_in boost_ch[CHANNELS]()`・動的配列インデックス `duty_r[sel_ch]`・および所有制約を満たす `proc FadeStep` を組み合わせた 4 チャネル調光回路です。

<!-- nsx-doc-test: edition=1.1 group=ed11-ch02-pwm path=src/LedPwmBank.nsx top=LedPwmBank verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
const CHANNELS = 4;
const CH_W = _clog2(CHANNELS);
const DUTY_W = 4;
const BOOST_STEP = 2;

const func max_level(integer bits) : integer {
    return (1 << bits) - 1;
}

const func sat_add4(bit<DUTY_W> cur, bit<DUTY_W> delta) : bit<DUTY_W> {
    bit<5> variable wide = bit<5>'(cur) + bit<5>'(delta);
    return if (wide[4]) 4'hF else wide[3:0];
}

declare LedPwmBank {
    const MAX_DUTY = max_level(DUTY_W);
    input bit<CH_W> sel_ch;
    input bit<CH_W> rd_ch;
    input bit<DUTY_W> new_duty;
    func_in write_duty(sel_ch, new_duty);
    func_in boost_ch[CHANNELS]();
    func_in fade_one(sel_ch);
    output bit leds[CHANNELS];
    output bit<DUTY_W> cur_duty;
    output bit fading;
}

module LedPwmBank {
    bit<DUTY_W> reg pwm_cnt = 4'd0;
    bit<DUTY_W> reg duty_r[CHANNELS] = 0;
    bit<CH_W> reg fade_ch_r = 2'd0;
    bit<DUTY_W> wire target_duty;
    bit wire any_boost;
    proc_name FadeStep(fade_ch_r);

    pwm_cnt := pwm_cnt + 4'd1;
    any_boost = boost_ch[0] | boost_ch[1] | boost_ch[2] | boost_ch[3];

    func fade_one {
        if (~FadeStep) {
            FadeStep(sel_ch);
        }
    }

    target_duty = duty_r[fade_ch_r];

    // 共有配列 duty_r への更新は alt 1 箇所へ集約し、全チャネルの競合ゼロを証明する
    alt {
        FadeStep : {
            if (target_duty != 4'd0) {
                duty_r[fade_ch_r] := target_duty - 4'd1;
            }
        }
        write_duty : {
            duty_r[sel_ch] := if (new_duty > bit<DUTY_W>'(MAX_DUTY)) bit<DUTY_W>'(MAX_DUTY) else new_duty;
        }
        any_boost : {
            const for (ch in 0 .. CHANNELS) {
                if (boost_ch[ch]) {
                    duty_r[ch] := sat_add4(duty_r[ch], bit<DUTY_W>'(BOOST_STEP));
                }
            }
        }
    }

    proc FadeStep {
        finish();
    }

    const for (ch in 0 .. CHANNELS) {
        leds[ch] = (pwm_cnt < duty_r[ch]);
    }

    cur_duty = duty_r[rd_ch];
    fading = FadeStep;
}
```

::: details 同梱テストベンチ（tests/TbLedPwmBank.nsx）
<!-- nsx-doc-test: edition=1.1 group=ed11-ch02-pwm path=tests/TbLedPwmBank.nsx -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare TbLedPwmBank simulation {}

module TbLedPwmBank {
    bit<2> reg probe_ch = 2'd0;
    LedPwmBank dut;

    dut.rd_ch = probe_ch;

    _init {
        seq {
            // チャネル 1 に 13 を動的書込み
            { dut.write_duty(2'd1, 4'd13); probe_ch := 2'd1; }
            _delay(1);
            if (dut.cur_duty != 4'd13) {
                _stop("write_duty mismatch");
            }
            _display("ch1 after write=%d", dut.cur_duty);

            // 制御端子配列 boost_ch[1]() で +2 -> 15（飽和）
            dut.boost_ch[1]();
            _delay(1);
            if (dut.cur_duty != 4'd15) {
                _stop("boost_ch saturate mismatch");
            }
            _display("ch1 after boost=%d", dut.cur_duty);

            // FadeStep 手続きで 15 -> 14 へ 1 段減光
            dut.fade_one(2'd1);
            _delay(2);
            if (dut.cur_duty != 4'd14) {
                _stop("fade_one mismatch");
            }
            _display("ch1 after fade=%d leds0=%b leds1=%b", dut.cur_duty, dut.leds[0], dut.leds[1]);
            _finish;
        }
    }
}
```
:::

<StudioLink target="ed11-ch02-pwm" edition="1.1" title="モダン NSX 第2章-A: LedPwmBank（SMT 形式証明 PROVED）" top="LedPwmBank" autorun="verify" expect-verify="PROVED" label="▶ Web Studio で SMT 安全性証明を確認" />

<StudioLink target="ed11-ch02-pwm" edition="1.1" title="モダン NSX 第2章-B: LedPwmBank（4値シミュレーション波形）" top="LedPwmBank" autorun="sim" label="▶ Web Studio で調光バンクの波形を確認" />

[次章](./03-generics-protocols-and-packages.md)では、型・定数・プロトコル制約付きモジュールの3種を扱う **ジェネリクス（単相化）**、**`pub` / `import` による複数パッケージ構成**、および **`--emit-nsl` による純粋 NSL 出力** を学びます。
