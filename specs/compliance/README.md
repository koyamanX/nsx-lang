# NSX言語仕様の適合試験

この試験では、NSX（およびNSL互換記述）の回路を処理系が期待どおりにコンパイル・実行できるかを確かめる。`.nsx` ファイル1個が1件の試験にあたる。各ファイルには、試験する回路、対応する仕様番号、期待する結果を書く。回路の振る舞いを試す場合は、入力やクロック、リセットの操作も書き、出力値や表示内容が期待どおりかを確かめる。

試験を実行し、結果を判定するプログラム（試験ランナー）は [check.py](../tools/check.py) である。実行には Python 3.9 以降が必要である。

## 実行

`specs/compliance` で次のコマンドを実行すると、`cases` 配下のすべての `.nsx` ファイルについて、試験用コメントの書き方を確認できる。たとえば、仕様番号（`SPEC`）や期待するコンパイル結果（`EXPECT`）の書き忘れがわかる。

```sh
python3 ../tools/check.py cases --lint
```

試験ランナーと処理系をつなぐコマンドを `--adapter` に指定する（SystemVerilog 生成系は [nsx_sv_adapter.py](../tools/nsx_sv_adapter.py)、Quint 形式モデル系は [nsx_quint_adapter.py](../tools/nsx_quint_adapter.py)）。`check.py` は、アダプタが返したコンパイル結果や端子の値を、試験ファイルに書かれた期待値と比べて合否を決める。コンパイラがソース中の問題を知らせることを「診断」（例：未宣言名エラー `E4021`）と呼ぶ。

`--report result.json` は各試験の仕様番号・入力・期待値・実測結果・合否を保存し、`--engine-version dev` は処理系の版を記録する。

```sh
python3 ../tools/check.py cases --report result.json --engine-version dev --adapter python3 ../tools/nsx_sv_adapter.py
```

試験を1件だけ実行するには、その `.nsx` ファイルを指定する。

```sh
python3 ../tools/check.py cases/statements/sequences/phase-positive.nsx --adapter python3 ../tools/nsx_sv_adapter.py
```

アダプタが返したJSONを保存してあれば、試験を再実行せずに、その結果を1個の試験ファイルの期待値と比べられる。次の例では、`actual.json` を読み、コンパイルに成功したか、出力 `q` を3回読み取った値が順に `4`、`11`、`4` だったかを確かめる。`--actual -` を指定すると、同じ内容のJSONを標準入力から読む。

```sh
python3 ../tools/check.py cases/expressions/conditionals/conditional-selection.nsx --actual actual.json
```

このコマンドで使う試験ファイルの全文を示す。[conditional-selection.nsx](cases/expressions/conditionals/conditional-selection.nsx)

```nsl
// SPEC: NSX-2.2-011, NSX-2.2-012, NSX-2.3-022, NSX-6.4-022, NSX-6.4-023
// TOP: ConditionalSelection
// EXPECT: accept
// DRIVE: sel=0
// SAMPLE: q
// CHECK: q=4
// DRIVE: sel=1
// SAMPLE: q
// CHECK: q=11
// DRIVE: sel=0
// SAMPLE: q
// CHECK: q=4

declare ConditionalSelection {
    input sel;
    output q[6];
}
module ConditionalSelection {
    q = if (sel) 11 else 4;
}
```

各 `DRIVE` で入力 `sel` を設定し、続く `SAMPLE` で出力 `q` を読み取る。3回の読み取り値がそれぞれの `CHECK` と一致する場合の `actual.json` は次のようになる。

```json
{"status":"accept","diagnostics":[],"samples":[{"q":4},{"q":11},{"q":4}]}
```

`linted` は試験用コメントの書き方を確認した件数、`checked` は実際の結果を期待値と比べた試験の件数を示す。`0 failed` は、そのコマンドで失敗した件数が0件だったことを表す。

期待値と結果が異なる場合や、アダプタの応答がない場合、アダプタが異常終了した場合、制限時間を超えた場合は、`check.py` の終了コードが `0` 以外になる。コンパイルエラーを期待する試験では、アダプタが正常終了し、応答の `status` が `reject` であることを確かめる。

## 試験ファイル（.nsx）の検査項目

| 項目 | 必須？ | 意味 |
|---|---|---|
| `SPEC` | 必須 | `SPEC` には、[NSX言語仕様](../nsx-language-specification.md)と[NSL互換性ガイド](../COMPATIBILITY_GUIDE.md)にある仕様番号（`NSX-…`）や文法規則の番号（`EBNF-…`）を書く。各試験ファイルに1行必要で、複数の番号はカンマで区切る。 |
| `TOP` | 任意 | 実行するトップモジュール。構文だけを調べるケースでは省略できる。 |
| `EXPECT` | 必須 | `accept` はコンパイルの成功、`reject` はコンパイルエラーを期待する。実行結果の正しさは `CHECK` などで別に確認する。コンパイルエラーを期待する場合は、`DRIVE` や `SAMPLE` などの操作は記述しない。 |
| `DIAG` | 任意 | 診断番号は、処理系が報告する問題の種類を示す記号。期待する診断番号を、処理系が報告する順に書く。複数ある場合は空白で区切るか、複数の `DIAG` 行に分ける。報告された番号が過不足なく、書いた順に並んでいれば合格とする。 |
| `RESET` | 任意 | `positive`（既定）または `negative`。外部から与えるリセットの極性を選ぶ。 |
| `DRIVE` | 任意 | `a=0 b=3` のように、入力端子や双方向端子に外部から値を同時に与え、組合せ回路が安定するまで待つ。値は非負の十進整数または `z`。指定しなかった端子には直前の値を与え続ける。 |
| `RESET-ON`、`RESET-OFF` | 任意 | `RESET-ON` は外部リセット（既定の端子名は `p_reset`）を有効にし、`RESET-OFF` は解除する。極性は `RESET` の指定に従う。クロックを進めずに、リセットによる信号の変化を反映する。 |
| `TICK` | 任意 | レジスタが値を取り込むタイミングまでクロックを1回進める。既定ではクロックの立ち上がり（`0` から `1` に変わる瞬間）にあたる。レジスタの更新と、それに伴う組合せ回路の変化を反映してから次の操作に移る。 |
| `SAMPLE` | 任意 | トップモジュールの外部端子を指定し、その時点の値を同時に読み取る。シミュレーション時刻は進まない。クロックによる更新前の値を読むには `TICK` の前に、更新後の値を読むには `TICK` の後に置く。 |
| `CHECK` | 条件付き（各 `SAMPLE` の後に必須） | `SAMPLE` の直後に、端子ごとの期待値を書く。たとえば `q=4` は、読み取った `q` の値が `4` なら合格する。`q=x` は値が不明のとき、`q=z` はハイインピーダンスのときに合格する。`q=*` は、`q` の値を読み取れれば、その値が何であっても合格する。`q=msb(N)` は、読み取った値が正の整数で、最も上位の `1` が下から `N` 番目（最下位を `0` 番目とする）にあれば合格する。 |
| `DIAG-SET` | 任意 | 指定した診断番号を順不同で、個数まで照合する。`DIAG: none` は診断が0件の期待を表す。 |
| `DIAG-SUBSET` | 任意 | 指定した番号のうち1件以上が報告されることを確かめる。順序は問わない。指定外の番号や、指定した個数を超える報告があれば不一致とする。 |
| `CHECK-DETAIL`、`NO-DIAGNOSTIC-AT` | 任意 | 前者は1件の診断について指定したファイル、行、列、番号、段階、理由等を照合する。後者は、指定した行に診断が1件でもあれば不合格とする。指定例は下の診断試験を参照。 |
| `CHECK-PORTS` | 任意 | トップの全外部端子を `{"端子名":["input",4]}` の形式で照合する。方向は `input`、`output`、`inout`。 |
| `CHECK-EVENTS` | 任意 | 表示やシミュレーションの終了など、試験中に起きるはずのことを書く。記述例は表の下に示す。 |
| `RESET-MODE`、`CLOCK-NAME`、`RESET-NAME` | 任意 | リセット方式（`sync` または `async`）、外部クロックとリセットの名前を指定する。試験の既定は非同期。 |
| `CLOCK-PERIOD-NS`、`FIRST-EDGE-NS` | 任意 | クロックの周期と、最初にレジスタが値を取り込むタイミング（既定では最初の立ち上がり）の時刻をナノ秒で指定する。 |
| `MEMORY-FILE` | 任意 | `data.mem 0a 0e` のように、ケース内で読むファイル名と語を指定する。ランナーは各語を1行とした内容をアダプタに渡す。 |

```nsl
// CHECK-EVENTS: [{"tick":2,"kind":"display","text":"A\n"}]
```

この例では、2回目のクロックの立ち上がりで `A` と改行が1回表示されれば合格する。表示が欠けたり、指定していない表示や終了があったりすると不合格になる。

同じ回に複数の項目を書いた場合、その順序は問わない。`"min_count": 2` を指定すると、同じ内容が2回以上あればよい。`time_ns` を指定した場合は、時刻も確かめる。

通常モジュールの `q = p_reset;` は、その時点のリセット端子の値を出力する。`RESET-ON` は試験側からその端子を有効にする操作である。言語が不定と定めた箇所には特定の値を要求しない。

## アダプタの入出力

アダプタは、ランナーからNSLのソースと操作手順を受け取る。NSL処理系でコンパイルし、その成否と、処理系が報告した診断番号を返す。端子を読み取る操作があれば、実際に読み取った値も返す。期待値と比べて合否を決めるのはランナーである。ランナーは試験ごとにアダプタを1回起動する。

| | データの流れ | 内容 |
|---|---|---|
| 入力 | ランナー → アダプタ | NSLのファイル名と本文（`source_name`、`source`）、トップモジュール名（`top`）、リセットの極性（`reset`）、操作の手順（`actions`）を、標準入力にUTF-8のJSONで1行渡す。 |
| 出力 | アダプタ → ランナー | コンパイルの結果（`status`）、報告された診断番号（`diagnostics`）、読み取った端子の値（`samples`）を、標準出力にUTF-8のJSONで1行返す。ログは標準エラー出力に書く。 |

次の入力例では、入力端子 `a` に `1` を与え、出力端子 `q` を読み取る。`source` は検査用のコメントを空行に置き換えたNSL原文で、元の行番号を保つ。`TOP` の指定がなければ `top` は `null` になる。ランナーは期待するコンパイル結果、診断番号、端子の値をアダプタに渡さない。

```json
{"source_name":"select.nsx","source":"declare T { input a; output q; }\nmodule T { q = a; }\n","top":"T","reset":"positive","actions":[{"op":"drive","signals":{"a":1}},{"op":"sample","signals":["q"]}]}
```

アダプタは `actions` に書かれた操作を順に実行する。リセットを有効にする操作は `{"op":"reset","active":true}`、解除する操作は `{"op":"reset","active":false}`、クロックを1回進める操作は `{"op":"tick"}` で表す。上の例でコンパイルに成功し、診断がなく、`q` が `1` なら、アダプタは次の1行を返す。

```json
{"status":"accept","diagnostics":[],"samples":[{"q":1}]}
```

`samples` は `sample` 操作と同数の配列とし、各要素には要求された端子だけを含める。値にはJSONの整数または小文字の `"x"`・`"z"` を使う。コンパイルエラー時の応答例は `{"status":"reject","diagnostics":["E4021"],"samples":[]}`。この場合もアダプタは終了コード `0` で結果を返す。終了コードが `0` 以外なら、ランナーは試験を失敗とする。タイムアウトは1ケース10秒で、`--timeout` に秒数を指定できる。

通常のクロック試験では、入力を0にし、初期リセット中に立ち上がりを1回与える。`TICK` による更新を回路に反映してから、次の立ち上がりまでのクロックが `0` の間に、入力を変更し、リセットを解除する。開始時の値や再リセットの動作を調べる場合など、試験で別のタイミングを指定しているときは、その手順に従う。終了イベントに到達した実行系は後続の操作を実行しない。

試験によっては、入力に追加設定（`config`）、使用するファイル（`files`）、追加で報告する項目（`observe`）が加わる。アダプタは `ports`、`events`、`details` のうち、`observe` に指定された項目だけを通常の出力に加える。`events` の各要素は `{"tick":2,"kind":"display","text":"A\n"}` の形式で、`tick` は試験開始からその事象が起きるまでにクロックを進めた回数を表す。既定では立ち上がりを数え、リセット中の分も含める。実時刻を照合する試験では各事象に実測した整数の `time_ns` を返す。`kind` は `display`、`write`、`monitor`、`finish`、`stop`、`hazard`、`error-stop` を使う。表示・監視の改行は `text` に含め、終了・一時停止はメッセージ本体、競合・エラー停止は空文字を用いる。設計の外で発行した監視ログは事象に含めない。

`details` は各診断の `file`、`line`、`column`（1始まり）、`reason` を含む配列で、コードや段階を照合するケースでは `code` や `stage`（構文解析は `parse`）も返す。行の除外検査ではすべての診断番号と位置を対応させる。リクエストの `config` は明示した `reset_mode`、`clock_name`、`reset_name`、`clock_period_ns`、`first_edge_ns` を格納し、`files` はケース内の仮想作業ディレクトリ `.` を基準とするファイル名と内容の対応を格納する。[診断位置の例](cases/elaboration/diagnostics/diagnostic-line-column.nsx)・[実時刻の例](cases/simulation/timing/finish-at-15ns.nsx)

### ランナーがアダプタに渡す項目

| JSON項目 | いつ渡すか | 内容 |
|---|---|---|
| `source_name`、`source` | 常に必須 | 試験ファイルの名前と、コンパイルするNSLの本文。 |
| `top` | 常に必須 | トップモジュール名。`TOP` を省略した場合は `null`。 |
| `reset` | 常に必須 | 外部リセットの極性。`RESET` を省略した場合は `"positive"`。 |
| `actions` | 常に必須 | 実行する操作を順に並べる。操作がなければ `[]`。 |
| `op` | `actions` の各操作に必須 | 操作の種類。`drive`、`sample`、`reset`、`tick` のいずれか。 |
| `signals` | `drive`、`sample` のときに必須 | `drive` では端子名と値（例 `{"a":1}`）、`sample` では読み取る端子名（例 `["q"]`）。 |
| `active` | `reset` 操作のときに必須 | `true` でリセットを有効にし、`false` で解除する。 |
| `config` | 試験で設定を指定したとき | `reset_mode` はリセット方式、`clock_name` と `reset_name` は端子名、`clock_period_ns` はクロック周期、`first_edge_ns` は最初にクロックで更新する時刻。時間の単位はナノ秒。指定した項目だけを渡す。 |
| `files` | `MEMORY-FILE` があるとき | 試験で使用するファイルの名前と内容。 |
| `observe` | 追加で報告する項目があるとき | `ports`、`events`、`details` のうち、アダプタに返してほしい項目名を並べる。 |

### アダプタがランナーに返す項目

| JSON項目 | 出力の要否 | 試験で何を確かめるか |
|---|---|---|
| `status` | 常に必須 | コンパイル結果が `EXPECT` の指定（`accept` または `reject`）と一致するか。 |
| `diagnostics` | 常に必須。診断がなければ `[]` | `DIAG` は番号と順序を、`DIAG-SET` は番号ごとの件数を照合する。`DIAG-SUBSET` は指定した番号の一部または全部が報告されたかを照合する。いずれも省略した場合、期待する診断番号は指定されない。 |
| `samples` | 常に必須。`SAMPLE` がなければ `[]` | `SAMPLE` ごとに、指定した端子の値が続く `CHECK` の条件を満たすか。 |
| `ports` | `observe` に `ports` があるときだけ必須 | トップモジュールの全外部端子について、名前・方向・ビット幅が `CHECK-PORTS` の指定と一致するか。 |
| `events` | `observe` に `events` があるときだけ必須 | 表示や終了などが、`CHECK-EVENTS` で指定したタイミングに、指定した内容・回数で起きたか。 |
| `details` | `observe` に `details` があるときだけ必須 | `CHECK-DETAIL` の条件を満たす診断があるか。`NO-DIAGNOSTIC-AT` があれば、指定行に診断が出ていないか。 |

### `events` と `details` に含める項目

| JSON項目 | 出力の要否 | 内容と判定条件 |
|---|---|---|
| `events` の `tick`、`kind`、`text` | 各要素に必須 | その時点までにクロックを進めた回数、出来事の種類、表示内容などの文字列を期待値と比べる。 |
| `events` の `time_ns` | 任意。試験が時刻を指定した場合は合格に必要 | 出来事が起きたシミュレーション時刻をナノ秒で返す。試験に時刻の指定がある場合だけ比べる。 |
| `details` の `file`、`line`、`column`、`reason` | 各要素に必須 | 診断の対象ファイル、行、列、理由。行と列は `1` から数える。`CHECK-DETAIL` では指定した条件を確かめる。 |
| `details` の `code` | `CHECK-DETAIL` で番号を指定した場合と、`NO-DIAGNOSTIC-AT` を使う場合に必要 | 診断番号。`NO-DIAGNOSTIC-AT` を使う場合は、`diagnostics` に返したすべての診断に番号と位置を付ける。 |
| `details` の `stage` | `CHECK-DETAIL` で段階を指定した場合に必要 | 問題が見つかった処理段階。たとえば `parse` は構文解析。 |

### 試験ファイルに期待条件として書く項目

| JSON項目 | 指定する場所 | 意味 |
|---|---|---|
| `min_count` | `CHECK-EVENTS` | 同じ出来事が最低何回あれば合格かを指定する。 |
| `mentions` | `CHECK-DETAIL` | 診断の `reason` に含まれてほしい語を指定する。 |
| `has_reason` | `CHECK-DETAIL` | `true` を指定すると、診断の `reason` に理由が書かれていることを確かめる。 |

この3項目は試験ファイルだけで使う。アダプタの出力には含めない。

## 対象範囲

下の表は、何を確かめる試験かによって、試験ファイルをディレクトリ別にまとめたものである。判定の基準は、NSLとの互換性に関する規則とNSX独自の規則を含む、NSX言語仕様である。公式NSLリファレンスの各項目と試験との対応は、この表では示していない。[NSX言語仕様](../nsx-language-specification.md)

| ディレクトリ | 試験対象 |
|---|---|
| [syntax](cases/syntax/) | 字句、予約語、EBNFの各生成規則、付録Aの文脈制約 |
| [declarations](cases/declarations/) | モジュール、名前解決、端子、記憶、階層とパラメータ |
| [expressions](cases/expressions/) | リテラル、演算子、条件式、幅、選択と変換 |
| [statements](cases/statements/) | 転送、分岐、逐次の実行ステップ、ループ |
| [control](cases/control/) | ファンクション、手続き、状態機械 |
| [elaboration](cases/elaboration/) | 展開時の値、回路生成、静的検査と診断 |
| [simulation](cases/simulation/) | クロックとリセット、クロックによる更新前後の値、シミュレーション用タスク |

**式のビット幅**とは、式の結果を何ビットで表すかをいう。たとえば、9ビットと3ビットの信号をつなぐと、結果は12ビットになる。`expressions/width` では、式に入力値を与え、結果のビット幅がNSX言語仕様第2.2節の規則に合うかを確かめる。[試験例](cases/expressions/width/combinations/suite001.nsx)

**予約語**とは、`if` のように、利用者が信号やモジュールの名前として使えない語をいう。NSXでは、NSL、Verilog HDL、SystemVerilogの予約語を対象とする。各語を名前として使うとコンパイルエラーになることを確かめる。大文字と小文字を変えた名前や、末尾に数字を付けた名前も試す。[予約語一覧](../reserved-words.csv)

**仕様番号と試験ファイルの対応表**では、言語仕様と互換性ガイドの各項目をどの試験で確かめるかを、仕様番号から探せる。対応する試験がない項目についても、確認方法や未確認の範囲を記している。[対応表](coverage.csv)

## 試験の追加方法

1. 言語仕様または互換性ガイドで、確かめたい規則とその仕様番号を確認する。`cases` 配下の試験内容に合うディレクトリに、UTF-8の `.nsx` ファイルを1個作る。
2. ファイルに回路と試験用コメントを書く。コメントは `// 項目名: 値` の形で、1行に1項目を書く。`SPEC` には仕様番号を、`EXPECT` には `accept`（コンパイル成功）または `reject`（コンパイルエラー）を、それぞれ1回書く。仕様番号が複数ある場合は、1行の `SPEC` にカンマで区切って書く。
3. 回路の出力を確かめる場合は、操作を実行する順に書く。たとえば `// DRIVE: sel=0` で入力を設定し、`// SAMPLE: q` で出力を読み取り、続く `// CHECK: q=4` で期待値を指定する。コンパイルエラーを期待する場合は、回路を動かす操作を省く。[試験ファイルの例](cases/expressions/conditionals/conditional-selection.nsx)
4. `specs/compliance` で `python3 ../tools/check.py cases --lint` を実行し、コメントの書き方を確認する。次に、追加した `.nsx` ファイルと `--adapter` を指定して試験を実行する。
5. `python3 -B ../tools/coverage.py > coverage.csv` を実行し、仕様番号と試験ファイルの対応表を更新する。
