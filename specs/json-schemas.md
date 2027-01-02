<!-- SPDX-License-Identifier: Apache-2.0 -->
# NSX 1.0 JSONスキーマ仕様

本書は、コンパイラ `nsxc` およびプロジェクトツール `nsx` が出力するすべての機械可読 JSON 形式（`schema_version: "1.0"`）のスキーマ契約、互換性規則、および `specs/schemas/*.schema.json` との対応を定める。[NSX CLI仕様](cli.md) および [NSX言語仕様](nsx-language-specification.md) の補助参照仕様として位置付ける。

## 1. 概要とバージョニング方針

NSX 1.0 ツールチェーンが出力する構造化 JSON ペイロードはすべて JSON（RFC 8259、UTF-8 エンコーディング）であり、`specs/schemas/` 配下の JSON Schema Draft 2020-12（`$schema: "https://json-schema.org/draft/2020-12/schema"`）によって機械検証可能な契約として凍結される。

### 1.1 `schema_version: "1.0"` の配置規則

- ルートが JSON オブジェクトである形式（CoreIR、トレーサビリティ、デバッグシンボルマップ、カバレッジ、形式検証レポート・反例波形、シミュレーションレポート・波形、パッケージテストレポート、等価検証レポート・差分反例波形、回路構造図、早期 PPA レポート、自己更新レポート）は、ルートオブジェクト直下に `"schema_version": "1.0"` を持つ。
- ルートが JSON 配列である診断出力（`--diagnostics-json FILE`）は、配列の各要素オブジェクト（Diagnostic 1.0 オブジェクト）直下に `"schema_version": "1.0"` を持つ。また、他レポートの `"diagnostics"` フィールドに埋め込まれる診断配列の各要素も同じ Diagnostic 1.0 オブジェクト構造に従う。

### 1.2 後方互換性と凍結規則

`schema_version: "1.0"` が付与された JSON 出力には、次の互換性規則を適用する。

1. **破壊的変更の禁止**　同一メジャーバージョン `"1.0"` の範囲内では、各スキーマで `required` に指定された必須プロパティの削除・改名・型変更、および定義済み列挙値の意味変更を行わない。
2. **厳密検証**　`specs/schemas/*.schema.json` は固定構造オブジェクトに `"additionalProperties": false` を設定し、未定義プロパティの混入や必須フィールドの欠落を `specs/tools/check_json_schemas.py` で自動的に検出する。
3. **非互換変更時の版更新**　必須プロパティの削除・型変更・ルート構造の変更など後方互換性を破る変更が必要になった場合は、`schema_version` のメジャー番号を更新し、新旧スキーマを識別可能にする。

### 1.3 共通データ構造

複数のスキーマで共有される基本構造は次のとおりである。

- **ソース位置（`sourceLoc`）**　`{"file": string, "line": integer, "column": integer}` で表す。`line` および `column` は1始まりの行・列番号とし、暗黙生成端子など対応ソース位置を持たない合成要素では `0` を許容する。
- **4値ビット列・16進表記**　シミュレーションおよび反例波形の信号値では、2進文字列（`^[01xXzZ]+$`）および小文字16進文字列（`^[0-9a-fA-FxXzZ]+$`）をサイクル順配列またはスナップショットとして格納する。
- **Diagnostic 1.0 要素**　`diagnostics.schema.json` の `$defs/diagnostic` と同一構造の診断オブジェクト配列として、`verify-report`・`sim-report`・`test-report`・`lec-report` の `"diagnostics"` フィールドに格納する。

---

## 2. スキーマ一覧と CLI・仕様番号の対応

| スキーマファイル | 対象出力 | 生成コマンド・オプション | ルート型 | 関連仕様番号 |
| --- | --- | --- | --- | --- |
| [`core-ir.schema.json`](schemas/core-ir.schema.json) | 確定済み CoreIR | `nsxc --emit-core-ir FILE` | `object` | `CLI-2.0-009` |
| [`trace.schema.json`](schemas/trace.schema.json) | 要件トレーサビリティ | `nsxc --emit-trace FILE` | `object` | `CLI-2.0-009`、`NSX-A.3-001`、`NSX-A.3-002` |
| [`debug-map.schema.json`](schemas/debug-map.schema.json) | デバッグシンボルマップ | `nsxc --emit-debug-map FILE`、`nsxc --debug`、`nsx build --emit-debug-map FILE` | `object` | `CLI-1.0-006`、`CLI-2.0-009`、`CLI-2.0-012` |
| [`diagnostics.schema.json`](schemas/diagnostics.schema.json) | Diagnostic 1.0 診断配列 | `nsxc --diagnostics-json FILE`、`nsx lint --diagnostics-json FILE` | `array` | `CLI-1.3-003`、`CLI-1.4-003`、`CLI-2.0-009` |
| [`coverage.schema.json`](schemas/coverage.schema.json) | 機能・行・FSM カバレッジ | `nsx test --coverage-json FILE` | `object` | `CLI-1.5-008` |
| [`verify-report.schema.json`](schemas/verify-report.schema.json) | 形式検証レポート | `nsx verify --json` | `object` | `CLI-1.4-004` |
| [`verify-waveform.schema.json`](schemas/verify-waveform.schema.json) | 形式検証反例波形 | `nsx verify --wave FILE.json` | `object` | `CLI-1.4-003` |
| [`sim-report.schema.json`](schemas/sim-report.schema.json) | シミュレーションレポート | `nsx sim --json` | `object` | `CLI-1.5-002`、`CLI-1.5-009` |
| [`sim-waveform.schema.json`](schemas/sim-waveform.schema.json) | シミュレーション波形 | `nsx sim --wave FILE.json` | `object` | `CLI-1.5-002`、`CLI-1.5-009` |
| [`test-report.schema.json`](schemas/test-report.schema.json) | パッケージテスト集計レポート | `nsx test --json` | `object` | `CLI-1.5-006`、`CLI-1.5-008`、`CLI-1.5-009` |
| [`lec-report.schema.json`](schemas/lec-report.schema.json) | 論理等価検証レポート・差分反例波形 | `nsx lec --json`、`nsx lec --wave FILE.json`、`nsx lec --codegen --json` | `object` | `CLI-1.6-002`、`CLI-1.6-003`、`CLI-1.6-005` |
| [`diagram.schema.json`](schemas/diagram.schema.json) | ELK 互換回路構造図グラフ | `nsx diagram --kind block\|fsm\|flow --format json` | `object` | `CLI-1.7-002`、`CLI-1.7-003` |
| [`ppa-report.schema.json`](schemas/ppa-report.schema.json) | 早期 PPA 見積もりレポート | `nsx ppa --json` | `object` | `CLI-1.8-002`、`CLI-1.8-003` |
| [`update-report.schema.json`](schemas/update-report.schema.json) | 自己更新レポート | `nsx update --json` | `object` | `CLI-1.10-002` |

---

## 3. 各スキーマの構造定義と正規出力例

### 3.1 CoreIR（`core-ir.schema.json`）

型検査・階層平坦化後の対象モジュールを表現する中間表現 JSON である。`nsxc --emit-core-ir FILE` は単一モジュールオブジェクト（`$defs/coreModule`）を出力する（複数モジュール一括出力用の `$defs/coreProgram` も `oneOf` で定義する）。

- **必須プロパティ**：`schema_version`、`module`、`interface`、`is_simulation`、`config`、`ports`、`wires`、`registers`、`memories`、`outputs`、`inouts`、`has_external_instances`、`requirements`
- **条件付きプロパティ**：`sim_tasks`（`--target sim` 等でシミュレーションタスクが存在する場合に出力）
- **式木（`$defs/expr`）**：`op`（`const`・`input`・`wire`・`reg`・`resize`・`slice`・`bit_sel`・`concat`・`add`・`sub`・`mul`・`and`・`or`・`xor`・`not`・`shl`・`shr`・`cmp`・`reduce`・`mux`・`mem_read`・`resolve`）、ビット幅 `width`、ソース位置 `loc`、および関連仕様番号 `req_ids` を持つ。

```json
{
  "schema_version": "1.0",
  "module": "Counter",
  "interface": false,
  "is_simulation": false,
  "config": {
    "clock_edge": "rising",
    "reset_polarity": "active-high",
    "reset_mode": "async",
    "target": "synth",
    "opt_level": "O2",
    "debug": false,
    "clock_name": "m_clock",
    "reset_name": "p_reset"
  },
  "ports": [
    {"name": "m_clock", "dir": "input", "width": 1, "implicit": true, "role": "clock"},
    {"name": "p_reset", "dir": "input", "width": 1, "implicit": true, "role": "reset"},
    {"name": "q", "dir": "output", "width": 8, "implicit": false, "role": ""}
  ],
  "wires": [],
  "registers": [],
  "memories": [],
  "outputs": [],
  "inouts": [],
  "has_external_instances": false,
  "requirements": ["NSX-2.1-001"]
}
```

### 3.2 要件トレーサビリティ（`trace.schema.json`）

NSX ソースファイル、コンパイル中に適用された仕様番号集合、および生成 SystemVerilog 内の各構成要素・行番号を対応付ける。

- **必須プロパティ**：`schema_version`、`module`、`sv_file`、`source_files`、`applied_requirements`、`sv_elements`
- **`sv_elements` の要素種別（`kind`）**：`port`、`mem`、`reg`（`always_sv_line` 付き）、`wire`、`assign`、`always`（`sv_end_line`・`targets` 付き）、`instance`（`module_name` 付き）

```json
{
  "schema_version": "1.0",
  "module": "Counter",
  "sv_file": "target/counter.sv",
  "source_files": ["src/main.nsx"],
  "applied_requirements": ["NSX-2.1-001", "NSX-3.2-001"],
  "sv_elements": [
    {
      "kind": "port",
      "name": "q",
      "width": 8,
      "present_in_sv": true,
      "sv_line": 4,
      "loc": {"file": "src/main.nsx", "line": 2, "column": 10},
      "requirements": ["NSX-2.1-001"]
    }
  ]
}
```

### 3.3 デバッグシンボルマップ（`debug-map.schema.json`）

NSX 上の論理シンボル（端子・内部配線・レジスタ・メモリ・状態機械・構造体・サブモジュール階層）と生成 SystemVerilog 上の識別子を対応付ける。通常の CoreIR デバッグマップ出力および Debug-SV 出力併用時（`structs`・`state_encoding`・階層 `logical_path`／`sv_path` を含む拡張出力）の双方を単一スキーマで規定する。

- **必須プロパティ**：`schema_version`、`module`、`opt_level`（`O0`／`O1`／`O2`）、`debug`、`instances`、`ports`、`wires`、`registers`、`memories`、`fsm_states`、`signals`
- **省略可能プロパティ**：`structs`（構造体型レイアウト定義の配列）
- **最適化で消去された配線の表現**：SystemVerilog に出力されない内部配線は `"emitted": false` かつ `"sv_name": null`（および `"sv_path": null`）とする。

### 3.4 Diagnostic 1.0 診断配列（`diagnostics.schema.json`）

構文解析・意味解析・静的品質検査（`nsx lint`）・形式検証（`nsx verify`）・等価検証（`nsx lec`）が生成する診断の統一フォーマットである。ルートは0個以上の診断オブジェクトからなる JSON 配列とする。

- **各診断要素の必須プロパティ**：`schema_version`（`"1.0"`）、`severity`（`error`／`warning`／`info`／`hint`）、`code`、`stage`、`req_id`、`file`、`line`、`column`、`end_line`、`end_column`、`reason`、`fixits`
- **自動修正候補（`fixits`）**：各要素は置換範囲（`file`・`line`・`column`・`end_line`・`end_column`）、置換文字列 `replacement`、および説明 `description` を持つ。

```json
[
  {
    "schema_version": "1.0",
    "severity": "warning",
    "code": "W5001",
    "stage": "lint",
    "req_id": "CLI-1.3-001",
    "file": "src/main.nsx",
    "line": 6,
    "column": 8,
    "end_line": 6,
    "end_column": 14,
    "reason": "unused wire 'unused'",
    "fixits": []
  }
]
```

### 3.5 カバレッジレポート（`coverage.schema.json`）

`nsx test --coverage-json FILE` が出力する機能カバレッジ JSON（および `nsx test --coverage --json` の `"coverage"` フィールド値）を定める。

- **必須プロパティ**：`schema_version`、`summary`、`files`、`fsms`
- **`summary`**：`guards`・`lines`・`fsm_states`・`fsm_transitions` の4指標について、それぞれ `{"covered": integer, "total": integer, "percent": number}` を持つ。
- **`files`**：ファイル単位のガード発火数・到達行配列 `covered_lines`・未到達行配列 `uncovered_lines`・および各ガード（`wire`・`output`・`inout`・`reg`・`mem`・`fsm_transition`）のヒット数を格納する。
- **`fsms`**：状態機械ごとの訪問済み状態 `visited_states`・未訪問状態 `unvisited_states`・状態別ヒット数 `states`・および遷移別ヒット数 `transitions` を格納する。

### 3.6 形式検証レポートと反例波形（`verify-report.schema.json`・`verify-waveform.schema.json`）

- **`verify-report.schema.json`（`nsx verify --json`）**
  - **検証実行時**：`schema_version`、`module`、`mode`（`bmc`／`k-induction`）、`bound`、`overall_status`（`SAFE`／`PROVED`／`INCONCLUSIVE`／`VIOLATED`）、`passed`、暗黙安全性プロパティ結果配列 `properties`（`status` は `UNSAT`／`PROVED`／`INCONCLUSIVE`／`SAT`）、および `diagnostics` を必須とする。
  - **コンパイルエラー時**：`schema_version`、`passed`（`false`）、`overall_status`（`"COMPILE_ERROR"`）、空配列 `properties`、および `diagnostics` を出力する。
- **`verify-waveform.schema.json`（`nsx verify --wave FILE.json`）**
  - 安全性プロパティ違反時に出力され、最短違反プロパティ（`violation_cycle`、`violated_property`、`num_cycles`、`clock`、`reset`、`signals`、`memory_writes`）と、全違反プロパティ一覧 `violations`（1件以上）を含む。

### 3.7 シミュレーション・パッケージテストレポートと波形（`sim-report.schema.json`・`sim-waveform.schema.json`・`test-report.schema.json`）

- **`sim-report.schema.json`（`nsx sim --json`）**
  - **実行完了／実行時停止時**：`schema_version`、`module`、`passed`、`stop_reason`（`running`・`max_cycles`・`finish`・`stop`・`mem_hazard`・`stimulus_done`・`runtime_error`）、`cycles_executed`、`stdout`、`warnings`、`errors`、終了時信号値マップ `final_samples`、スティミュラス標本配列 `scripted_samples`、およびイベント配列 `events` を持つ。
  - **コンパイルエラー時**：`stop_reason` を `"COMPILE_ERROR"`、`passed` を `false` とし、`diagnostics` を含む。
- **`sim-waveform.schema.json`（`nsx sim --wave FILE.json`）**
  - `num_samples`、`clock`、`reset`、階層スコープおよび制御種別メタデータ付きの4値信号波形配列 `signals`、サイクル別ガード活動統計 `control_activity`、および `events` を持つ。
- **`test-report.schema.json`（`nsx test --json`）**
  - **テスト集計時**：`schema_version`、`passed`、`total`、`passed_count`、`failed_count`、`max_cycles`、`reset_cycles`、`jobs`、`duration_ms`、`tests`、および `--coverage`／`--coverage-json` 併用時の省略可能な `coverage` オブジェクトを持つ。
  - **コンパイルエラー時**：`status` を `"COMPILE_ERROR"`、`passed` を `false` とし、`diagnostics` を含む。

### 3.8 論理等価検証レポートと差分反例波形（`lec-report.schema.json`）

`nsx lec` の回路間等価検証レポート、不一致時の `--wave FILE.json` 差分反例波形、および `--codegen` 翻訳等価検証レポートを `oneOf` の4バリアントで規定する。

1. **回路間等価・未確定・端子不一致レポート**（`status`: `EQUIVALENT`／`PROVED`／`INCONCLUSIVE`／`PORT_MISMATCH`）：`lhs_module`、`rhs_module`、`mode`（`bmc`／`k-induction`）、`bound`、`bound_checked`、`induction_depth`、`status`、`passed`、`diverged_outputs`、`diagnostics` を持つ。
2. **回路間不一致レポートおよび差分反例波形**（`status`: `"NOT_EQUIVALENT"`、`nsx lec --json` および `nsx lec --wave FILE.json` 共通）：上記フィールドに加え、`violation_cycle`、`num_cycles`、`clock`、`reset`、`miter_diff`、`shared_inputs`、`lhs_signals`、`rhs_signals`、および統合信号配列 `signals` を必須とする。
3. **回路間コンパイルエラーレポート**（`status`: `"COMPILE_ERROR"`）：`schema_version`、`passed`（`false`）、`status`、`diverged_outputs`（空配列）、`diagnostics` を持つ。
4. **コード生成翻訳等価検証レポート**（`mode`: `"codegen"`）：`backend`（`smt`／`lean`）、`module`、`passed`、`status`（`PROVED`・`NOT_EQUIVALENT`・`INCONCLUSIVE`・`PARSE_ERROR`・`COMPILE_ERROR`・`CODEGEN_ERROR`・`TOOL_UNAVAILABLE`・`MANIFEST_ERROR`・`CLI_ERROR`・`IO_ERROR`）、検証済み要素数（`checked_outputs`・`checked_registers`・`checked_memories`）、不一致詳細 `mismatches`、省略可能な `error`、および `diagnostics` を持つ。

### 3.9 回路構造図グラフ（`diagram.schema.json`）

`nsx diagram --kind block|fsm|flow --format json` が出力する ELK（Eclipse Layout Kernel）互換の有向グラフ JSON を定める。

- **必須プロパティ**：`schema_version`、`id`（`"root"`）、`kind`（`block`／`fsm`／`flow`）、`module`、`base_module`、`loc`、`width`、`height`、`layoutOptions`（`elk.algorithm`・`elk.direction`）、`children`、`nodes`、`edges`
- **ノード（`$defs/diagramNode`）**：座標・寸法（`x`・`y`・`width`・`height`）、種別 `kind`、端子配列 `ports`、ELK プロパティ `properties`、およびソース位置 `loc` を持つ。
- **辺（`$defs/diagramEdge`）**：始点・終点（`sources`・`targets`・`source_node`・`source_port`・`target_node`・`target_port`）、種別 `edge_kind`（`data`・`control`・`transition`・`flow`）、線種 `style`（`solid`／`dashed`）、ビット幅 `bit_width`、およびソース位置 `loc` を持つ。

### 3.10 早期 PPA 見積もりレポート（`ppa-report.schema.json`）

`nsx ppa --json` が Yosys 論理合成結果から抽出する面積・最大論理段数レポートを定める。

- **必須プロパティ**：`schema_version`、`top_module`、`yosys_version`、`summary`、`critical_path`、`modules`
- **面積・段数指標（`$defs/ppaMetrics`）**：`gate_cells`、`comb_cells`、`ff_bits`、`memory_bits`、`max_logic_depth`（いずれも0以上の整数）
- **クリティカルパス（`critical_path`）**：`logic_depth` と、NSX 論理信号名およびソース位置に逆対応付けされた `startpoint`・`endpoint`（`nsx_name`・`sv_name`・`bit`・`kind`・`file`・`line`）を持つ。

```json
{
  "schema_version": "1.0",
  "top_module": "Top",
  "yosys_version": "Yosys 0.33",
  "summary": {
    "gate_cells": 42,
    "comb_cells": 34,
    "ff_bits": 8,
    "memory_bits": 0,
    "max_logic_depth": 5
  },
  "critical_path": {
    "logic_depth": 5,
    "startpoint": {"nsx_name": "din[0]", "sv_name": "din", "bit": 0, "kind": "input", "file": "src/main.nsx", "line": 2},
    "endpoint": {"nsx_name": "acc[7]", "sv_name": "acc", "bit": 7, "kind": "reg", "file": "src/main.nsx", "line": 8}
  },
  "modules": [
    {
      "module": "Top",
      "gate_cells": 42,
      "comb_cells": 34,
      "ff_bits": 8,
      "memory_bits": 0,
      "max_logic_depth": 5
    }
  ]
}
```

### 3.11 自己更新レポート（`update-report.schema.json`）

`nsx update --json` が出力するツールチェーン導入種別・リリース比較・更新結果レポートを定める。

- **必須プロパティ**：`schema_version`、`status`（`up_to_date`・`update_available`・`updated`・`unsupported_source_build`・`failed`）、`check_only`、`update_available`、`updated`、`install_type`（`deb`・`rpm`・`archive`・`source`）、`os`（`linux`・`macos`・`windows`）、`arch`（`x86_64`・`arm64`）、`current_version`、`target_version`、`release_tag`、`install_path`、`asset_name`、`asset_sha256`（空文字列または64桁の小文字16進 SHA-256 ダイジェスト）

```json
{
  "schema_version": "1.0",
  "status": "update_available",
  "check_only": true,
  "update_available": true,
  "updated": false,
  "install_type": "deb",
  "os": "linux",
  "arch": "x86_64",
  "current_version": "1.1.0",
  "target_version": "1.2.0",
  "release_tag": "v1.2.0",
  "install_path": "/usr/bin/nsx",
  "asset_name": "nsx-lang_1.2.0_amd64.deb",
  "asset_sha256": ""
}
```

---

## 4. 自動スキーマ検証

`specs/tools/check_json_schemas.py` は、外部ライブラリに依存しない Draft 2020-12 バリデータを用いて以下を一括検査する。

1. **スキーマ定義検査**：`specs/schemas/*.schema.json` 全ファイルのメタデータ、サポートキーワード、および `$ref` 参照解決の整合性を確認する。
2. **バリデータ負例自己試験およびゴールデン検証**：型不一致・必須キー欠落・未知キー混入・列挙値違反・数値境界違反・`oneOf` 曖昧一致などの不正入力が確実に棄却されることを確認した上で、全スキーマの正規フィクスチャ（通常系およびエラー系バリアントを含む）を検証する。
3. **実バイナリ E2E 検証**：`--nsx` および `--nsxc` が指定された場合（または `build/` 配下に検出された場合）、実際の NSX 設計から全 JSON 形式をライブ生成して `specs/schemas/*.schema.json` と照合する。

```sh
# スキーマ定義・負例自己試験・ゴールデンフィクスチャ検証（バイナリ不要）
python3 specs/tools/check_json_schemas.py --schemas-only

# nsx / nsxc 実バイナリを用いた全形式ライブ E2E スキーマ検証
python3 specs/tools/check_json_schemas.py --nsx build/nsx --nsxc build/nsxc
```
