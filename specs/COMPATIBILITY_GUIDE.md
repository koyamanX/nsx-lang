# NSL互換性ガイド

NSXは、NSL（Next Synthesis Language）との後方互換性を目標とする。このガイドでは、既存のNSL回路をNSXで動かしたときに、外部から見た振る舞いが保たれるかを確認する。比較に使うNSLの処理系を「参照処理系」と呼ぶ。本プロジェクトでのNSL Coreの使用範囲は[NOTICE 第3節](../NOTICE.md)に示す。

8進数の `0o` 表記、実数の定数関数、モジュールの外でのパラメータ宣言は公式チュートリアルの第3章と第14章に記載されている。[NSLチュートリアル 第3章](https://www.overtone.co.jp/wp-content/uploads/2024/05/NSLTUT20161201.pdf#page=12)・[第14章](https://www.overtone.co.jp/wp-content/uploads/2024/05/NSLTUT20161201.pdf#page=55)

## 回路のどこを比較するか

- <a id="nsx-0.1-003"></a>**NSX-0.1-003** `[SHALL]` 各外部端子の方向（入力・出力・双方向）が参照処理系と一致することを確認しなければならない。
- <a id="nsx-0.1-004"></a>**NSX-0.1-004** `[SHALL]` 各外部端子のビット幅が一致することを確認しなければならない。
- <a id="nsx-0.1-005"></a>**NSX-0.1-005** `[SHALL]` 互換性を試験する際は、両処理系に同じ入力を同じタイミングで与え、NSLで値が規定されている外部出力を同じ時点で読み取り、その値が一致することを確認しなければならない。
- <a id="nsx-0.1-006"></a>**NSX-0.1-006** `[SHALL]` 同じ入力条件で、各制御端子が同じサイクルに起動することを確認しなければならない。
- <a id="nsx-0.1-007"></a>**NSX-0.1-007** `[MAY]` 各処理系は、内部表現、内部信号名、回路の分割を独自に選んでもよい。

## 比較の手順と記録

- <a id="nsx-7.1-002"></a>**NSX-7.1-002** `[SHALL]` 同じ回路のソースをNSXと参照処理系に与えなければならない。
- <a id="nsx-7.1-003"></a>**NSX-7.1-003** `[SHALL]` 波形を比較するときは、両処理系に同じ順序とタイミングで入力を与えなければならない。
- <a id="nsx-7.1-007"></a>**NSX-7.1-007** `[SHALL]` 同じソースに対するコンパイルの成否または診断の内容が異なる場合、互換性試験ではその差を記録しなければならない。
- <a id="nsx-6.4-003"></a>**NSX-6.4-003** `[SHALL]` 参照処理系の実測値を示す場合は、使用した処理系の版を記載しなければならない。
- <a id="nsx-7.1-009"></a>**NSX-7.1-009** `[SHALL]` 実測結果を基に仕様の規則を定めるときは、その仕様番号に、根拠となる入力・実行条件・観測結果を対応付けなければならない。

- <a id="nsx-7.1-006"></a>**NSX-7.1-006** `[SHALL]` NSX 独自の拡張と診断番号の判定には対応する NSX の規則を用いなければならない。
- <a id="nsx-7.1-008"></a>**NSX-7.1-008** `[SHALL NOT]` NSL が値または順序を規定しない箇所には単一の期待値を置いてはならない。

試験ファイルの書式と実行方法は[適合試験の手引き](compliance/README.md)に示す。

### クロック端子とリセット端子の参照

NSL Core 20250428 build 101 で、1ビット出力 `q` に `m_clock` または `p_reset` を接続する回路を個別にコンパイルした。結果は次のとおりである。[言語仕様 第1.2節](nsx-language-specification.md#nsx-1.2-018)

| モジュールと入力宣言 | `q = m_clock;` | `q = p_reset;` |
|---|---|---|
| 通常モジュール、入力宣言なし | [受理](compliance/cases/simulation/clock-reset/implicit-clock-name.nsx) | [受理](compliance/cases/simulation/clock-reset/implicit-reset-name.nsx) |
| `interface`、参照する入力を宣言 | [受理](compliance/cases/simulation/clock-reset/g01-iface_clk_explicit.nsx) | [受理](compliance/cases/simulation/clock-reset/explicit-reset-port.nsx) |
| `interface`、参照する入力を省略 | [未定義エラー `L8008`](compliance/cases/simulation/clock-reset/g01-iface_clk_unknown.nsx) | [未定義エラー `L8008`](compliance/cases/simulation/clock-reset/g01-iface_reset_unknown.nsx) |

受理した4件の生成回路を Icarus Verilog 12.0 でシミュレーションした。参照する入力を `0 → 1 → 0` と変えると、4件とも `q` は `0 → 1 → 0` となった。

### 手続きと自己制御端子の仮引数

NSL Core 20250428 build 101 とNSX仕様では、次の宣言の受理条件が異なる。

| 仮引数に指定する信号 | NSX仕様 | 参照処理系の実測 |
|---|---|---|
| 手続きの仮引数に構造体型の `wire` | エラー | [受理](compliance/cases/control/procedures/g08-structarg-wire.nsx) |
| `func_self` の仮引数に `output` | エラー | [受理（本体での出力端子の読み出しに警告）](compliance/cases/declarations/ports/g02-self_arg_output.nsx) |
| `func_self` の仮引数に `inout` | エラー | [受理](compliance/cases/declarations/ports/g02-self_arg_inout.nsx) |

## NSXで追加・明文化した項目

回路を移植するときは、使っている構文の仕様番号を参照できる。各リンクはNSXが定める動作、制約、または対応する試験条件を示す。

| 対象 | 言語仕様の項目 |
|---|---|
| 字句と文の境界 | [1.1-017](nsx-language-specification.md#nsx-1.1-017)、[1.1-018](nsx-language-specification.md#nsx-1.1-018)、[1.1-019](nsx-language-specification.md#nsx-1.1-019)、[1.1-020](nsx-language-specification.md#nsx-1.1-020)、[1.1-021](nsx-language-specification.md#nsx-1.1-021)、[1.1-022](nsx-language-specification.md#nsx-1.1-022)、[1.1-023](nsx-language-specification.md#nsx-1.1-023)、[1.1-024](nsx-language-specification.md#nsx-1.1-024)、[1.1-025](nsx-language-specification.md#nsx-1.1-025)、[1.1-026](nsx-language-specification.md#nsx-1.1-026)、[1.1-027](nsx-language-specification.md#nsx-1.1-027)、[1.1-028](nsx-language-specification.md#nsx-1.1-028)、[1.1-029](nsx-language-specification.md#nsx-1.1-029) |
| モジュール、名前、宣言順 | [1.2-013](nsx-language-specification.md#nsx-1.2-013)、[1.2-014](nsx-language-specification.md#nsx-1.2-014)、[1.2-015](nsx-language-specification.md#nsx-1.2-015)、[1.2-021](nsx-language-specification.md#nsx-1.2-021)、[1.2-024](nsx-language-specification.md#nsx-1.2-024)、[1.2-025](nsx-language-specification.md#nsx-1.2-025) |
| 階層、パラメータ、構造体 | [1.5-012](nsx-language-specification.md#nsx-1.5-012)、[1.5-014](nsx-language-specification.md#nsx-1.5-014)、[1.5-016](nsx-language-specification.md#nsx-1.5-016)、[1.5-024](nsx-language-specification.md#nsx-1.5-024)、[1.5-025](nsx-language-specification.md#nsx-1.5-025) |
| 値、定数、ビット位置 | [2.1-007](nsx-language-specification.md#nsx-2.1-007)、[2.1-017](nsx-language-specification.md#nsx-2.1-017)、[2.1-018](nsx-language-specification.md#nsx-2.1-018)、[2.1-019](nsx-language-specification.md#nsx-2.1-019)、[2.1-020](nsx-language-specification.md#nsx-2.1-020)、[2.1-021](nsx-language-specification.md#nsx-2.1-021)、[2.1-023](nsx-language-specification.md#nsx-2.1-023) |
| 幅の決定 | [2.2-009](nsx-language-specification.md#nsx-2.2-009)、[2.2-019](nsx-language-specification.md#nsx-2.2-019) |
| 信号演算 | [2.3-029](nsx-language-specification.md#nsx-2.3-029)、[2.3-030](nsx-language-specification.md#nsx-2.3-030)、[2.3-031](nsx-language-specification.md#nsx-2.3-031)、[2.3-032](nsx-language-specification.md#nsx-2.3-032) |
| 選択、連結、明示的な幅変換 | [2.4-017](nsx-language-specification.md#nsx-2.4-017)、[2.4-022](nsx-language-specification.md#nsx-2.4-022)、[2.4-024](nsx-language-specification.md#nsx-2.4-024) |
| 更新を伴う式と定数関数 | [2.5-009](nsx-language-specification.md#nsx-2.5-009)、[2.5-011](nsx-language-specification.md#nsx-2.5-011)、[2.5-012](nsx-language-specification.md#nsx-2.5-012) |
| サイクルと転送 | [3.1-024](nsx-language-specification.md#nsx-3.1-024)、[3.1-026](nsx-language-specification.md#nsx-3.1-026)、[3.1-027](nsx-language-specification.md#nsx-3.1-027)、[3.1-035](nsx-language-specification.md#nsx-3.1-035)、[3.1-036](nsx-language-specification.md#nsx-3.1-036) |
| 並列動作と分岐 | [3.2-011](nsx-language-specification.md#nsx-3.2-011)、[3.2-012](nsx-language-specification.md#nsx-3.2-012)、[3.2-014](nsx-language-specification.md#nsx-3.2-014) |
| 逐次動作と反復 | [3.3-038](nsx-language-specification.md#nsx-3.3-038)、[3.3-039](nsx-language-specification.md#nsx-3.3-039)、[3.3-040](nsx-language-specification.md#nsx-3.3-040)、[3.3-041](nsx-language-specification.md#nsx-3.3-041)、[3.3-042](nsx-language-specification.md#nsx-3.3-042)、[3.3-043](nsx-language-specification.md#nsx-3.3-043) |
| 制御端子の起動と応答 | [4.1-008](nsx-language-specification.md#nsx-4.1-008) |
| 手続きの寿命と引数 | [4.2-028](nsx-language-specification.md#nsx-4.2-028)、[4.2-029](nsx-language-specification.md#nsx-4.2-029)、[4.2-030](nsx-language-specification.md#nsx-4.2-030) |
| 状態機械 | [4.3-011](nsx-language-specification.md#nsx-4.3-011)、[4.3-012](nsx-language-specification.md#nsx-4.3-012)、[4.3-013](nsx-language-specification.md#nsx-4.3-013) |
| 展開時に決まる値 | [5.1-008](nsx-language-specification.md#nsx-5.1-008)、[5.1-022](nsx-language-specification.md#nsx-5.1-022) |
| 静的検査 | [5.3-001](nsx-language-specification.md#nsx-5.3-001)、[5.3-002](nsx-language-specification.md#nsx-5.3-002)、[5.3-003](nsx-language-specification.md#nsx-5.3-003)、[5.3-004](nsx-language-specification.md#nsx-5.3-004)、[5.3-005](nsx-language-specification.md#nsx-5.3-005)、[5.3-010](nsx-language-specification.md#nsx-5.3-010)、[5.3-011](nsx-language-specification.md#nsx-5.3-011)、[5.3-012](nsx-language-specification.md#nsx-5.3-012)、[5.3-013](nsx-language-specification.md#nsx-5.3-013)、[5.3-017](nsx-language-specification.md#nsx-5.3-017)、[5.3-018](nsx-language-specification.md#nsx-5.3-018)、[5.3-019](nsx-language-specification.md#nsx-5.3-019)、[5.3-023](nsx-language-specification.md#nsx-5.3-023)、[5.3-024](nsx-language-specification.md#nsx-5.3-024)、[5.3-031](nsx-language-specification.md#nsx-5.3-031)、[5.3-032](nsx-language-specification.md#nsx-5.3-032)、[5.3-033](nsx-language-specification.md#nsx-5.3-033)、[5.3-034](nsx-language-specification.md#nsx-5.3-034) |
| シミュレーション専用の動作 | [6.3-018](nsx-language-specification.md#nsx-6.3-018)、[6.3-032](nsx-language-specification.md#nsx-6.3-032)、[6.3-033](nsx-language-specification.md#nsx-6.3-033)、[6.3-034](nsx-language-specification.md#nsx-6.3-034)、[6.3-036](nsx-language-specification.md#nsx-6.3-036) |
| 適合を判定する入力と期待値 | [6.4-012](nsx-language-specification.md#nsx-6.4-012)、[6.4-021](nsx-language-specification.md#nsx-6.4-021)、[6.4-038](nsx-language-specification.md#nsx-6.4-038)、[6.4-062](nsx-language-specification.md#nsx-6.4-062)、[6.4-063](nsx-language-specification.md#nsx-6.4-063)、[6.4-064](nsx-language-specification.md#nsx-6.4-064)、[6.4-065](nsx-language-specification.md#nsx-6.4-065)、[6.4-066](nsx-language-specification.md#nsx-6.4-066)、[6.4-067](nsx-language-specification.md#nsx-6.4-067)、[6.4-097](nsx-language-specification.md#nsx-6.4-097)、[6.4-100](nsx-language-specification.md#nsx-6.4-100)、[6.4-101](nsx-language-specification.md#nsx-6.4-101) |
| 字句と文脈条件 | [A.2-004](nsx-language-specification.md#nsx-a.2-004)、[A.2-012](nsx-language-specification.md#nsx-a.2-012)、[A.2-028](nsx-language-specification.md#nsx-a.2-028) |

識別子の移植では、NSL由来の40語と、出力先のVerilog HDL・SystemVerilogに由来する予約語を確認する。各語の出典は[予約語の対応表](reserved-words.csv)、NSXで使えない名前の一覧は[言語仕様の付録A.2](nsx-language-specification.md#reserved-identifiers)に示す。

## NSL後方互換モード（`--compat=nsl`）

既存のNSL資産をソース無改変でコンパイル・シミュレーションする必要がある場合、[CLI仕様](cli.md#cli-2.0-011)に定める `--compat nsl`（または `--compat=nsl`、`nsx.toml` の `build.options` でも指定可）を有効にできる。既定の `--compat strict` では[NSX言語仕様](nsx-language-specification.md)の全制約を適用し、`--compat=nsl` 指定時のみ次の後方互換規則を有効にする。

| 対象 | `--compat=strict`（既定） | `--compat=nsl` |
|---|---|---|
| Verilog HDL・SystemVerilog由来の予約語（`do`、`int` など [reserved-words.csv](reserved-words.csv) で `NSL=0` の231語） | 予約語としてエラー（[A.2-004](nsx-language-specification.md#nsx-a.2-004)） | 識別子として受理し、SystemVerilog出力では IEEE 1800 エスケープ識別子（`\do ` など）として出力（`NSL=1` の40語は引き続き予約語として拒否） |
| 構造体型キャスト `(StructType)(expr)`（および後続の `.member`・選択） | エラー | 宣言済み構造体のMSB先頭パック配置へのビット列再解釈として受理 |
| 制御端子呼出しに続く信号選択 `f(args).sig`・`u.f(args).port` | エラー | 制御端子を起動しつつ、同一モジュールの信号 `sig` または子モジュールの端子 `u.port` を同サイクルに読み出す式として受理 |
| 旧NSL補助記法 | エラー（`for (r := a, b)` は [3.3-042](nsx-language-specification.md#nsx-3.3-042) に従い初期化部の二項として扱う） | `for (r := a, b)` の範囲反復（`a` から `b` まで反復して終了）、`for ({a := 0; b := 1;}; ...)` の並列ブロック初期化部、同期書き込みへの左辺分配 `.{a, b} := expr;`、演算項位置の条件式 `if (...) ... else ...`、括弧付き幅の基数リテラル `(W)'b...`、外部 `declare` 子モジュールの暗黙クロック・リセット端子接続、および `_init` からの手続き起動を受理 |
