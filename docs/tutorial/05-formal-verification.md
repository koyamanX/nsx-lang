<!-- SPDX-License-Identifier: Apache-2.0 -->
# 第5章：SMT 形式検証と競合バグ検出

ハードウェア設計で最も厄介なバグの一つが、**「普段のテストベクタでは同時に `1` にならない2つの制御条件が、実運用のあるコーナーケースで同時に成立し、同一レジスタや状態機械に競合書き込みを起こすバグ」** です。

NSX 1.0 は SMT ソルバ **Bitwuzla** を標準内蔵しており、**テストベンチを1行も書かずに** `nsx verify` および `nsx verify --prove`（k-帰納法）で回路の暗黙安全性5項目を数学的に検証できます（`CLI-1.4-001`〜`CLI-1.4-006`）。

## 1. コンパイル時静的検査と SMT 形式検証の2段階防御

NSX ツールチェーンは、書き込み競合を2段階で捕捉します：

1. **コンパイル時の確定競合エラー（`E4031`〜`E4033`）**  
   条件分岐なしに同じ `wire` / `output`（`E4031`：`NSX-5.3-017`）、同じ `reg`（`E4032`：`NSX-5.3-018`）、または同じ定数メモリアドレス（`E4033`：`NSX-5.3-019`）へ並列に書き込む回路は、コンパイル時点で即座にエラーとして拒否されます。
2. **有界モデル検査と k-帰納法による SMT 形式検証（`V6001`〜`V6005`）**  
   独立した入力や内部状態の組み合わせによって「実行時に同時成立し得るか」が非自明な条件付き書き込みは、コンパイルを通過した上で `nsx verify` が検証します。既定の `nsx verify` はリセット後20サイクル（`--bound 20`）までの有界モデル検査を実行するため、`SAFE` 判定は指定サイクル数以内の無違反を示しますが、それ以降のサイクルで到達する競合までは除外しません。一方、`nsx verify --prove` で `PROVED` が得られれば、全到達状態にわたって競合が発生しないことが証明されます。

| 診断コード | 対応仕様番号 | 検証する安全性プロパティ |
| --- | --- | --- |
| `V6001` | `NSX-3.2-018` | 非リセット時に同一レジスタの複数書き込みガードが同時成立しないこと |
| `V6002` | `NSX-4.3-015` | 非リセット時に FSM の異なる状態への複数遷移ガードが同時成立しないこと |
| `V6003` | `NSX-5.3-031` | 非リセット時に同一有効メモリアドレスへの複数書き込みが同時成立しないこと |
| `V6004` | `NSX-1.4-021` | 評価到達可能なメモリ読み書きで範囲外アドレス（`addr >= depth`）にアクセスしないこと |
| `V6005` | `NSX-5.3-017` | `wire` / `output` に対し異なる値を駆動する複数ガードが同時成立しないこと |

### コンパイル時に拒否される無条件並列駆動（`E4031`）の例

次のように同じ出力端子 `out_y` を並列に2回駆動する記述は、SMT 検証に進む前の `nsxc --check` で直ちに `E4031` となります。

<!-- nsx-doc-test: expect-compile-error=E4031 -->
```nsx
// SPDX-License-Identifier: Apache-2.0
// 【コンパイルエラー例 E4031】同一出力端子への無条件並列書き込み
declare UnconditionalConflict {
    input a[8], b[8];
    output out_y[8];
}

module UnconditionalConflict {
    out_y = a;
    out_y = b; // Error E4031 (NSX-5.3-017)
}
```

## 2. 【バグ体験】`any` によるレジスタ同時書き込み競合（`V6001`）

次に、コンパイルと Lint は通過するものの、特定サイクル後に2つのチャネル要求が衝突するパケットクレジット管理回路 `CreditTrackerBuggy` を見てみましょう。`any` ブロック内で `alloc_req` と `free_req` が独立にレジスタ `credits` を更新しています。

<!-- nsx-doc-test: id=ch05-conflict path=src/main.nsx top=CreditTrackerBuggy expect-verify-fail=V6001 -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare CreditTrackerBuggy {
    input alloc_req, free_req;
    output credits_out[4];
}

module CreditTrackerBuggy {
    reg credits[4] = 4'd8;

    // バグ：alloc_req と free_req が同じサイクルに両方 1 になると、
    // 同一レジスタ credits への2つの同期書き込みが同時に有効になる！(V6001)
    any {
        alloc_req & (credits != 4'd0) : credits := credits - 4'd1;
        free_req & (credits != 4'd8) : credits := credits + 4'd1;
    }

    credits_out = credits;
}
```

下のボタンをクリックして **Web Studio** を開くと、`autorun: "verify"` によりブラウザ内の Bitwuzla SMT エンジンが即座に `VIOLATED (V6001)` を報告し、`alloc_req == 1` かつ `free_req == 1` となる最短反例波形を表示します。

<StudioLink target="ch05-conflict" title="第5章-A: 【反例検出デモ】レジスタ同時書き込み競合 (V6001)" top="CreditTrackerBuggy" autorun="verify" expect-verify="VIOLATED:V6001" label="▶ Web Studio で V6001 反例波形を確認" />

> [!WARNING]
> 4値シミュレーション（`NSX-3.2-018`、`NSX-3.2-019`）では、独立した条件付き書き込みが同一レジスタで競合した次のクロック立ち上がり直後、レジスタの全ビットが不定値 `X` に崩壊します。`nsx verify` は手書きテストベクタに依存せず指定境界内（既定20サイクル）の全入力組み合わせを網羅検査し、さらに `nsx verify --prove` で帰納証明が成功（`PROVED`）すればサイクル境界に依存せず全到達状態での無競合を保証できます。

## 3. 【修正と非有界証明】`alt` と同時発火ケースの明示（`PROVED`）

競合を解消するには、「割り当て（`alloc`）と解放（`free`）が同サイクルに両方要求された場合はクレジット数を維持し、片方のみのときに減算または加算する」という設計意図を **`alt`（優先選択）** で排他的に記述します。

<!-- nsx-doc-test: id=ch05-proved path=src/main.nsx top=CreditTrackerSafe verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
declare CreditTrackerSafe {
    input alloc_req, free_req;
    output credits_out[4];
}

module CreditTrackerSafe {
    reg credits[4] = 4'd8;
    wire can_alloc, can_free;

    can_alloc = alloc_req & (credits != 4'd0);
    can_free = free_req & (credits != 4'd8);

    // alt により全ケースが互いに排他となり、同時要求時は上下限（0・8）を含め常に値を保持する
    alt {
        alloc_req & free_req : credits := credits;
        can_alloc : credits := credits - 4'd1;
        can_free : credits := credits + 4'd1;
    }

    credits_out = credits;
}
```

<StudioLink target="ch05-proved" title="第5章-B: 【k-帰納法 PROVED】競合フリーなクレジット管理回路" top="CreditTrackerSafe" autorun="verify" expect-verify="PROVED" label="▶ Web Studio で SMT 安全性証明を確認" />

ローカル CLI で `--prove` を付けると、20サイクルなどの有界範囲だけでなく、**初期リセットから無限サイクル先までの全到達状態**にわたって `V6001`〜`V6005` が一切発生しないことが k-帰納法で数学的に証明されます：

```sh
nsx verify --prove --top CreditTrackerSafe src/main.nsx
# => nsx verify: module 'CreditTrackerSafe' PROVED (mode=k-induction, bound=20, properties=1)
```

次章（チュートリアル最終章）では、`nsx-std 1.0` 標準ライブラリの `SyncFifo` と `UartTx` を組み合わせて検証済みバッファ付き UART 送信器を構築します。
