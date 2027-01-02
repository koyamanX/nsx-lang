<!-- SPDX-License-Identifier: Apache-2.0 -->
# 7. テストベンチ（`simulation`）と組込み関数

この章では、`nsx sim` および `nsx test` で実行する自己検証テストベンチ（`declare ... simulation`）の書き方と、シミュレーション専用の全組込み構文・関数を解説します。

## `simulation` モジュールの基本構造と合否判定

```text
declare TbMyModule simulation { }
module TbMyModule {
    MyModule dut;
    ...
}
```

- `simulation` 修飾子を付けたモジュールは合成対象から分離され、`nsx.toml` の `[test].sources` に登録します。
- `nsx test` はパッケージ内の全 `simulation` モジュールを自動検出して並列実行し、次のように合否を判定します：
  - **PASS（合格）**: `--max-cycles` 以内に実行時エラーやメモリ書込ハザードなく `_finish()` に到達
  - **FAIL（不合格）**: `_stop()` に到達、メモリ書込ハザード発生、または `--max-cycles` 超過（タイムアウト）
- パラメータ化モジュールを検証するときは、テストベンチ内で **既定構成** と **非デフォルトパラメータ構成**（例：`Dut u_narrow(W = 4);`）を並べてインスタンス化すると網羅性が高まります。

## シミュレーション専用構文・組込み関数一覧

| 構文 / 組込み | 役割・使い方 |
| --- | --- |
| `_init { ... }` | シミュレーション開始直後に1回だけ発火する初期化ブロック（`EBNF-077`） |
| `_delay(N);` | `seq` ブロック内で正の展開時整数 `N` サイクル待機（`EBNF-078`） |
| `_display(fmt, ...);` | 書式付き文字列を改行付きで標準出力（`EBNF-075`） |
| `_write(fmt, ...);` | 書式付き文字列を改行なしで標準出力 |
| `_monitor(fmt, e1, ...);` | 監視式（1個以上必須）のいずれかが変化したときに自動表示 |
| `_finish([fmt, ...]);` | 任意メッセージを表示してテストを正常終了（PASS） |
| `_stop([fmt, ...]);` | 任意メッセージを表示して異常停止（FAIL・アサーション用途） |
| `_readmemb("f", mem);` | 2進テキストファイルから `mem` を初期化（`EBNF-076`） |
| `_readmemh("f", mem);` | 16進テキストファイルから `mem` を初期化（`EBNF-076`） |
| `_time` / `_time()` | 64ビットの現在シミュレーションサイクル値（`EBNF-096`） |
| `_random` | 32ビット疑似乱数値（再現性のある決定論的生成、`EBNF-096`） |

### 書式指定子とメモリ初期化ファイルの読み込み例

- **書式指定子**: `%b`（2進）・`%o`（8進）・`%d`（10進）・`%x` / `%h`（16進）・`%s`（文字列）・`%%`（`%` 記号）。
- **`_readmemb` / `_readmemh` の記述例**（`_init` 内で外部ファイルから ROM / RAM を初期化）:

```text
mem rom[4][8];
_init {
    _readmemh("firmware.hex", rom);
}
```

## 実行例：自己検証テストベンチ（`TbCounter4`）

`proc Bench seq { ... }` を起動時 1 回だけ立ち上げ、`_init`・`_monitor`・`_delay(2)`・`_random`・`_time()`・`_write`・`_display`・`_stop`・`_finish` をすべて実行する例です。

<!-- nsx-doc-test: id=ref06 top=TbCounter4 -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare Counter4 {
    func_in tick();
    output count[4];
}

module Counter4 {
    reg c[4] = 4'd0;

    func tick {
        c := c + 4'd1;
    }

    count = c;
}

declare TbCounter4 simulation {
}

module TbCounter4 {
    Counter4 dut;
    reg launched = 1'b0;
    reg rnd_sample[8] = 8'h00;
    proc_name Bench();

    _init {
        _monitor("mon t=%d count=%d", _time(), dut.count);
    }

    if (~launched) {
        launched := 1'b1;
        Bench();
    }

    proc Bench seq {
        rnd_sample := _random[7 : 0];
        dut.tick();
        dut.tick();
        _delay(2);
        if (dut.count != 4'd2) {
            _stop("mismatch: %d", dut.count);
        }
        _write("ok rnd=%x ", rnd_sample);
        _display("done at t=%d", _time());
        _finish();
    }
}
```

<StudioLink target="ref06" title="Ref 7: TbCounter4（simulation テストベンチと全組込み）" top="TbCounter4" autorun="sim" />

### シミュレーション・カバレッジ実行コマンド

```sh
# テストベンチを並列実行し、行・ガード・FSM 状態/遷移カバレッジを計測
nsx test --coverage

# 特定のテストベンチだけを波形（VCD / JSON）出力付きで単体実行
nsx sim --top TbCounter4 --wave tb_counter4.vcd

# 長時間テストを Verilator 経由で高速実行（SHA-256 キャッシュ付き）
nsx test --fast -j 4
```
