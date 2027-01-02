#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""NSX 1.0 JSON スキーマ群（Draft 2020-12）の自己完結バリデータ、ゴールデン検査、および実バイナリ E2E 検証。"""
from __future__ import annotations

import argparse
import copy
from dataclasses import dataclass
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
from typing import Any


SPECS_DIR = Path(__file__).resolve().parents[1]
REPO_ROOT = SPECS_DIR.parent
SCHEMAS_DIR = SPECS_DIR / "schemas"
DOC_PATH = SPECS_DIR / "json-schemas.md"
DRAFT_2020_12 = "https://json-schema.org/draft/2020-12/schema"

EXPECTED_SCHEMA_FILES = (
    "core-ir.schema.json",
    "coverage.schema.json",
    "debug-map.schema.json",
    "diagram.schema.json",
    "diagnostics.schema.json",
    "lec-report.schema.json",
    "ppa-report.schema.json",
    "sim-report.schema.json",
    "sim-waveform.schema.json",
    "test-report.schema.json",
    "trace.schema.json",
    "update-report.schema.json",
    "verify-report.schema.json",
    "verify-waveform.schema.json",
)

SUPPORTED_KEYWORDS = frozenset(
    {
        "$schema",
        "$id",
        "$comment",
        "$defs",
        "$ref",
        "title",
        "description",
        "type",
        "const",
        "enum",
        "required",
        "properties",
        "additionalProperties",
        "patternProperties",
        "items",
        "minItems",
        "maxItems",
        "minLength",
        "maxLength",
        "minimum",
        "maximum",
        "pattern",
        "oneOf",
        "anyOf",
        "allOf",
    }
)


class SchemaValidationError(Exception):
    """JSON Schema 検証失敗を表す例外。"""


def _json_equals(lhs: Any, rhs: Any) -> bool:
    """Python の bool が int のサブクラスである点を除外して JSON 値の厳密一致を判定する。"""
    if type(lhs) is not type(rhs):
        if isinstance(lhs, (int, float)) and isinstance(rhs, (int, float)):
            if not isinstance(lhs, bool) and not isinstance(rhs, bool):
                return lhs == rhs
        return False
    if isinstance(lhs, list):
        return len(lhs) == len(rhs) and all(_json_equals(a, b) for a, b in zip(lhs, rhs))
    if isinstance(lhs, dict):
        return lhs.keys() == rhs.keys() and all(_json_equals(lhs[k], rhs[k]) for k in lhs)
    return lhs == rhs


def _matches_single_type(val: Any, expected: str) -> bool:
    """単一の JSON Schema 基本型に一致するか判定する。"""
    if expected == "null":
        return val is None
    if expected == "boolean":
        return isinstance(val, bool)
    if expected == "integer":
        return isinstance(val, int) and not isinstance(val, bool)
    if expected == "number":
        return isinstance(val, (int, float)) and not isinstance(val, bool)
    if expected == "string":
        return isinstance(val, str)
    if expected == "array":
        return isinstance(val, list)
    if expected == "object":
        return isinstance(val, dict)
    raise SchemaValidationError(f"未対応の type 指定です: {expected!r}")


def _resolve_json_pointer(root: dict[str, Any], ref: str) -> dict[str, Any]:
    """同一スキーマ内の JSON Pointer (#/$defs/...) を解決する。"""
    if not ref.startswith("#"):
        raise SchemaValidationError(f"外部 $ref は禁止されています: {ref!r}")
    if ref == "#":
        return root
    if not ref.startswith("#/"):
        raise SchemaValidationError(f"不正な JSON Pointer 形式です: {ref!r}")
    cur: Any = root
    for raw_token in ref[2:].split("/"):
        token = raw_token.replace("~1", "/").replace("~0", "~")
        if not isinstance(cur, dict) or token not in cur:
            raise SchemaValidationError(f"未解決の $ref ターゲットです: {ref!r}")
        cur = cur[token]
    if not isinstance(cur, dict):
        raise SchemaValidationError(f"$ref の参照先がスキーマオブジェクトではありません: {ref!r}")
    return cur


class Draft202012Validator:
    """外部依存ゼロの JSON Schema Draft 2020-12 サブセット検証器。"""

    def __init__(self, root_schema: dict[str, Any]) -> None:
        self.root = root_schema

    def validate(self, instance: Any) -> None:
        self._validate_node(instance, self.root, "$")

    def _validate_node(self, val: Any, schema: dict[str, Any], path: str) -> None:
        if "$ref" in schema:
            target = _resolve_json_pointer(self.root, schema["$ref"])
            self._validate_node(val, target, path)
        self._check_type_and_value(val, schema, path)
        self._check_scalar_constraints(val, schema, path)
        if isinstance(val, list):
            self._check_array_constraints(val, schema, path)
        if isinstance(val, dict):
            self._check_object_constraints(val, schema, path)
        self._check_combinators(val, schema, path)

    def _check_type_and_value(self, val: Any, schema: dict[str, Any], path: str) -> None:
        if "type" in schema:
            spec = schema["type"]
            allowed = [spec] if isinstance(spec, str) else list(spec)
            if not any(_matches_single_type(val, t) for t in allowed):
                raise SchemaValidationError(f"{path}: 型不一致 expected={spec!r}, actual={type(val).__name__}")
        if "const" in schema and not _json_equals(val, schema["const"]):
            raise SchemaValidationError(f"{path}: const 不一致 expected={schema['const']!r}, actual={val!r}")
        if "enum" in schema and not any(_json_equals(val, item) for item in schema["enum"]):
            raise SchemaValidationError(f"{path}: enum 値違反 allowed={schema['enum']!r}, actual={val!r}")

    def _check_scalar_constraints(self, val: Any, schema: dict[str, Any], path: str) -> None:
        if isinstance(val, (int, float)) and not isinstance(val, bool):
            if "minimum" in schema and val < schema["minimum"]:
                raise SchemaValidationError(f"{path}: minimum({schema['minimum']}) 未満の値 {val}")
            if "maximum" in schema and val > schema["maximum"]:
                raise SchemaValidationError(f"{path}: maximum({schema['maximum']}) 超過の値 {val}")
        if isinstance(val, str):
            if "minLength" in schema and len(val) < schema["minLength"]:
                raise SchemaValidationError(f"{path}: minLength({schema['minLength']}) 未満の文字列長")
            if "maxLength" in schema and len(val) > schema["maxLength"]:
                raise SchemaValidationError(f"{path}: maxLength({schema['maxLength']}) 超過の文字列長")
            if "pattern" in schema and re.search(schema["pattern"], val) is None:
                raise SchemaValidationError(f"{path}: pattern {schema['pattern']!r} に不一致 ({val!r})")

    def _check_array_constraints(self, val: list[Any], schema: dict[str, Any], path: str) -> None:
        if "minItems" in schema and len(val) < schema["minItems"]:
            raise SchemaValidationError(f"{path}: 要素数 {len(val)} が minItems({schema['minItems']}) 未満")
        if "maxItems" in schema and len(val) > schema["maxItems"]:
            raise SchemaValidationError(f"{path}: 要素数 {len(val)} が maxItems({schema['maxItems']}) 超過")
        if "items" in schema:
            item_schema = schema["items"]
            for idx, elem in enumerate(val):
                self._validate_node(elem, item_schema, f"{path}[{idx}]")

    def _check_object_constraints(self, val: dict[str, Any], schema: dict[str, Any], path: str) -> None:
        for req_key in schema.get("required", ()):
            if req_key not in val:
                raise SchemaValidationError(f"{path}: 必須プロパティ {req_key!r} が欠落しています")
        props = schema.get("properties", {})
        pat_props = schema.get("patternProperties", {})
        add_props = schema.get("additionalProperties", True)
        for key, subval in val.items():
            matched = False
            if key in props:
                matched = True
                self._validate_node(subval, props[key], f"{path}.{key}")
            for pat, pat_schema in pat_props.items():
                if re.search(pat, key) is not None:
                    matched = True
                    self._validate_node(subval, pat_schema, f"{path}.{key}")
            if not matched:
                self._check_additional_property(key, subval, add_props, path)

    def _check_additional_property(self, key: str, subval: Any, add_props: Any, path: str) -> None:
        if add_props is False:
            raise SchemaValidationError(f"{path}: 未定義の追加プロパティ {key!r} は許可されません")
        if isinstance(add_props, dict):
            self._validate_node(subval, add_props, f"{path}.{key}")

    def _check_combinators(self, val: Any, schema: dict[str, Any], path: str) -> None:
        if "allOf" in schema:
            for sub in schema["allOf"]:
                self._validate_node(val, sub, path)
        if "anyOf" in schema:
            if not any(self._matches_quietly(val, sub, path) for sub in schema["anyOf"]):
                raise SchemaValidationError(f"{path}: anyOf のいずれの候補にも一致しません")
        if "oneOf" in schema:
            errors: list[str] = []
            matched = 0
            for idx, sub in enumerate(schema["oneOf"]):
                try:
                    self._validate_node(val, sub, path)
                    matched += 1
                except SchemaValidationError as exc:
                    errors.append(f"[候補{idx}] {exc}")
            if matched != 1:
                detail = "; ".join(errors[:3])
                raise SchemaValidationError(f"{path}: oneOf 一致数が {matched} 件です ({detail})")

    def _matches_quietly(self, val: Any, sub: dict[str, Any], path: str) -> bool:
        try:
            self._validate_node(val, sub, path)
            return True
        except SchemaValidationError:
            return False


def _audit_schema_tree(root: dict[str, Any], node: Any, loc: str) -> None:
    """スキーマ定義自体に未知キーワードや壊れた $ref がないか再帰検査する。"""
    if not isinstance(node, dict):
        raise SchemaValidationError(f"{loc}: スキーマノードがオブジェクトではありません")
    unknown = set(node.keys()) - SUPPORTED_KEYWORDS
    if unknown:
        raise SchemaValidationError(f"{loc}: 未サポートの JSON Schema キーワード {sorted(unknown)}")
    if "$ref" in node:
        _resolve_json_pointer(root, node["$ref"])
    for map_key in ("$defs", "properties", "patternProperties"):
        for k, sub in node.get(map_key, {}).items():
            _audit_schema_tree(root, sub, f"{loc}.{map_key}.{k}")
    if isinstance(node.get("additionalProperties"), dict):
        _audit_schema_tree(root, node["additionalProperties"], f"{loc}.additionalProperties")
    if isinstance(node.get("items"), dict):
        _audit_schema_tree(root, node["items"], f"{loc}.items")
    for comb in ("oneOf", "anyOf", "allOf"):
        for idx, sub in enumerate(node.get(comb, ())):
            _audit_schema_tree(root, sub, f"{loc}.{comb}[{idx}]")


def load_and_audit_schemas() -> dict[str, Draft202012Validator]:
    """specs/schemas/*.schema.json をすべて読み込み、メタ構造を検証する。"""
    if not SCHEMAS_DIR.is_dir():
        raise SchemaValidationError(f"スキーマディレクトリが存在しません: {SCHEMAS_DIR}")
    found = tuple(sorted(p.name for p in SCHEMAS_DIR.glob("*.schema.json")))
    missing = sorted(set(EXPECTED_SCHEMA_FILES) - set(found))
    if missing:
        raise SchemaValidationError(f"必須スキーマファイルが不足しています: {missing}")

    validators: dict[str, Draft202012Validator] = {}
    for fname in found:
        path = SCHEMAS_DIR / fname
        raw = json.loads(path.read_text(encoding="utf-8"))
        if raw.get("$schema") != DRAFT_2020_12:
            raise SchemaValidationError(f"{fname}: $schema が Draft 2020-12 ではありません")
        if "Apache-2.0" not in str(raw.get("$comment", "")):
            raise SchemaValidationError(f"{fname}: SPDX ライセンス識別子 ($comment) がありません")
        for meta_key in ("$id", "title", "description"):
            if not isinstance(raw.get(meta_key), str) or not raw[meta_key].strip():
                raise SchemaValidationError(f"{fname}: {meta_key} が空または未設定です")
        _audit_schema_tree(raw, raw, fname)
        validators[fname] = Draft202012Validator(raw)
    return validators


def _assert_rejected(validator: Draft202012Validator, payload: Any, label: str) -> None:
    """不正な JSON ペイロードが確実に棄却されることを確認する。"""
    try:
        validator.validate(payload)
    except SchemaValidationError:
        return
    raise AssertionError(f"不正ペイロードが誤って受理されました: {label}")


def run_validator_self_tests() -> None:
    """バリデータの全キーワードに対する正例・負例自己試験を実行する。"""
    test_schema: dict[str, Any] = {
        "$schema": DRAFT_2020_12,
        "allOf": [{"required": ["ver"]}],
        "type": "object",
        "additionalProperties": False,
        "required": ["ver", "count", "ratio", "tag", "nullable", "arr", "choice"],
        "properties": {
            "ver": {"type": "string", "const": "1.0"},
            "count": {"type": "integer", "minimum": 1, "maximum": 10},
            "ratio": {"type": "number", "minimum": 0.0, "maximum": 1.0},
            "tag": {"type": "string", "enum": ["A", "B"], "minLength": 1},
            "nullable": {"type": ["string", "null"], "pattern": "^ok_[0-9]+$"},
            "arr": {"type": "array", "minItems": 1, "maxItems": 3, "items": {"$ref": "#/$defs/item"}},
            "choice": {
                "oneOf": [
                    {"type": "string", "pattern": "^x"},
                    {"type": "string", "pattern": "y$"},
                ]
            },
            "either": {"anyOf": [{"type": "integer"}, {"type": "boolean"}]},
        },
        "patternProperties": {"^meta_[a-z]+$": {"type": "integer", "minimum": 0}},
        "$defs": {
            "item": {
                "type": "object",
                "additionalProperties": False,
                "required": ["id"],
                "properties": {"id": {"type": "integer", "minimum": 0}},
            }
        },
    }
    validator = Draft202012Validator(test_schema)
    base = {
        "ver": "1.0",
        "count": 3,
        "ratio": 0.5,
        "tag": "A",
        "nullable": None,
        "arr": [{"id": 1}],
        "choice": "x_one",
        "either": True,
        "meta_ok": 7,
    }
    validator.validate(base)
    validator.validate({**base, "nullable": "ok_42"})

    bad_cases: list[tuple[str, Any]] = [
        ("const_mismatch", {**base, "ver": "2.0"}),
        ("bool_as_integer", {**base, "count": True}),
        ("bool_as_number", {**base, "ratio": False}),
        ("below_minimum", {**base, "count": 0}),
        ("above_maximum", {**base, "ratio": 1.5}),
        ("enum_violation", {**base, "tag": "C"}),
        ("nullable_wrong_type", {**base, "nullable": 123}),
        ("pattern_violation", {**base, "nullable": "bad_val"}),
        ("min_items_violation", {**base, "arr": []}),
        ("max_items_violation", {**base, "arr": [{"id": 1}, {"id": 2}, {"id": 3}, {"id": 4}]}),
        ("ref_nested_violation", {**base, "arr": [{"id": -1}]}),
        ("additional_prop", {**base, "unexpected": 1}),
        ("pattern_prop_bad_val", {**base, "meta_bad": -3}),
        ("missing_required", {k: v for k, v in base.items() if k != "tag"}),
        ("oneof_zero_match", {**base, "choice": "neither"}),
        ("oneof_ambiguous_two_match", {**base, "choice": "xy"}),
        ("anyof_zero_match", {**base, "either": "str"}),
    ]
    for label, bad_payload in bad_cases:
        _assert_rejected(validator, bad_payload, label)


def _loc(line: int = 1, col: int = 1) -> dict[str, Any]:
    return {"file": "src/main.nsx", "line": line, "column": col}


def _sample_diag() -> dict[str, Any]:
    return {
        "schema_version": "1.0",
        "severity": "error",
        "code": "E4021",
        "stage": "sema",
        "req_id": "NSX-2.1-001",
        "file": "src/main.nsx",
        "line": 2,
        "column": 5,
        "end_line": 2,
        "end_column": 12,
        "reason": "undeclared identifier 'x'",
        "fixits": [
            {
                "file": "src/main.nsx",
                "line": 2,
                "column": 5,
                "end_line": 2,
                "end_column": 12,
                "replacement": "din",
                "description": "replace with 'din'",
            }
        ],
    }


def _sample_coverage() -> dict[str, Any]:
    metric = {"covered": 1, "total": 1, "percent": 100.0}
    return {
        "schema_version": "1.0",
        "summary": {
            "guards": metric,
            "lines": metric,
            "fsm_states": metric,
            "fsm_transitions": metric,
        },
        "files": [
            {
                "file": "src/main.nsx",
                "guards_covered": 1,
                "guards_total": 1,
                "guard_percent": 100.0,
                "lines_covered": 1,
                "lines_total": 1,
                "line_percent": 100.0,
                "covered_lines": [10],
                "uncovered_lines": [],
                "guards": [{"line": 10, "column": 5, "kind": "reg", "target": "acc", "hits": 3}],
            }
        ],
        "fsms": [
            {
                "name": "Top",
                "file": "src/main.nsx",
                "line": 8,
                "column": 3,
                "states_covered": 1,
                "states_total": 1,
                "state_percent": 100.0,
                "visited_states": ["IDLE"],
                "unvisited_states": [],
                "states": [{"name": "IDLE", "hits": 4}],
                "transitions_covered": 1,
                "transitions_total": 1,
                "transition_percent": 100.0,
                "transitions": [
                    {
                        "from_state": "IDLE",
                        "to_state": "IDLE",
                        "line": 12,
                        "column": 7,
                        "hits": 2,
                        "loc": _loc(12, 7),
                    }
                ],
            }
        ],
    }


def _build_core_and_trace_goldens() -> dict[str, list[Any]]:
    """CoreIR および Trace のゴールデン例を構築する。"""
    const_expr = {
        "op": "const",
        "width": 1,
        "loc": _loc(),
        "req_ids": [],
        "hex_val": "1",
        "z_mask_hex": "0",
        "has_z": False,
        "x_mask_hex": "0",
        "has_x": False,
    }
    core_mod = {
        "schema_version": "1.0",
        "module": "Top",
        "interface": False,
        "is_simulation": False,
        "config": {
            "clock_edge": "rising",
            "reset_polarity": "active-high",
            "reset_mode": "async",
            "target": "synth",
            "opt_level": "O2",
            "debug": False,
            "clock_name": "m_clock",
            "reset_name": "p_reset",
        },
        "ports": [{"name": "q", "dir": "output", "width": 1, "implicit": False, "role": ""}],
        "wires": [],
        "registers": [],
        "memories": [],
        "outputs": [
            {
                "name": "q",
                "width": 1,
                "drives": [{"guard": const_expr, "value": const_expr, "loc": _loc(4, 3)}],
                "req_ids": ["NSX-2.1-001"],
            }
        ],
        "inouts": [],
        "has_external_instances": False,
        "requirements": ["NSX-2.1-001"],
    }
    trace = {
        "schema_version": "1.0",
        "module": "Top",
        "sv_file": "Top.sv",
        "source_files": ["src/main.nsx"],
        "applied_requirements": ["NSX-2.1-001"],
        "sv_elements": [
            {
                "kind": "port",
                "name": "q",
                "width": 1,
                "present_in_sv": True,
                "sv_line": 2,
                "loc": _loc(2, 10),
                "requirements": ["NSX-2.1-001"],
            },
            {
                "kind": "always",
                "name": "seq_0",
                "present_in_sv": True,
                "sv_line": 10,
                "sv_end_line": 16,
                "targets": ["acc"],
                "requirements": [],
            },
        ],
    }
    return {
        "core-ir.schema.json": [core_mod, {"schema_version": "1.0", "modules": [core_mod]}],
        "trace.schema.json": [trace],
    }


def _build_debug_and_diag_goldens() -> dict[str, list[Any]]:
    """DebugMap および Diagnostics のゴールデン例を構築する。"""
    debug_map = {
        "schema_version": "1.0",
        "module": "Top",
        "opt_level": "O0",
        "debug": True,
        "instances": [{"logical_path": "Top", "sv_path": "Top", "module": "Top"}],
        "ports": [
            {
                "name": "q",
                "sv_name": "q",
                "dir": "output",
                "width": 1,
                "implicit": False,
                "role": "",
                "loc": _loc(2, 10),
            }
        ],
        "wires": [{"name": "w__tmp", "sv_name": None, "emitted": False, "width": 1, "loc": _loc(3, 8)}],
        "registers": [],
        "memories": [],
        "fsm_states": [],
        "signals": [
            {
                "kind": "port",
                "logical_name": "q",
                "sv_name": "q",
                "emitted": True,
                "width": 1,
                "loc": _loc(2, 10),
            }
        ],
    }
    return {
        "debug-map.schema.json": [debug_map],
        "diagnostics.schema.json": [[], [_sample_diag()]],
    }


def _build_verify_goldens() -> dict[str, list[Any]]:
    """形式検証レポートおよび反例波形のゴールデン例を構築する。"""
    prop_meta = {
        "kind": "reg_write_conflict",
        "req_id": "NSX-3.2-018",
        "code": "V6001",
        "target": "r",
        "description": "simultaneous register write conflict on 'r'",
        "violation_cycle": 0,
        "primary_loc": _loc(6, 5),
        "secondary_loc": _loc(7, 5),
    }
    clk = {"name": "m_clock", "edge": "rising"}
    rst = {"name": "p_reset", "polarity": "active-high"}
    sig = {
        "name": "r",
        "display_name": "r",
        "kind": "reg",
        "width": 8,
        "values_bin": ["00000000"],
        "values_hex": ["0"],
    }
    v_exec = {
        "schema_version": "1.0",
        "module": "Top",
        "mode": "k-induction",
        "bound": 4,
        "overall_status": "PROVED",
        "passed": True,
        "properties": [{**prop_meta, "status": "PROVED", "bound_checked": 4, "induction_depth": 1}],
        "diagnostics": [],
    }
    v_err = {
        "schema_version": "1.0",
        "passed": False,
        "overall_status": "COMPILE_ERROR",
        "properties": [],
        "diagnostics": [_sample_diag()],
    }
    v_wave = {
        "schema_version": "1.0",
        "module": "Bad",
        "overall_status": "VIOLATED",
        "violation_cycle": 0,
        "violated_property": prop_meta,
        "num_cycles": 1,
        "clock": clk,
        "reset": rst,
        "signals": [sig],
        "memory_writes": [],
        "violations": [
            {
                "property": prop_meta,
                "num_cycles": 1,
                "clock": clk,
                "reset": rst,
                "signals": [sig],
                "memory_writes": [],
            }
        ],
    }
    return {
        "verify-report.schema.json": [v_exec, v_err],
        "verify-waveform.schema.json": [v_wave],
    }


def _build_lec_goldens() -> dict[str, list[Any]]:
    """回路間・コード生成等価検証レポートおよび差分反例波形のゴールデン例を構築する。"""
    clk = {"name": "m_clock", "edge": "rising"}
    rst = {"name": "p_reset", "polarity": "active-high"}
    sig = {
        "name": "y",
        "display_name": "y",
        "kind": "output",
        "width": 1,
        "values_bin": ["1"],
        "values_hex": ["1"],
    }
    lec_clean = {
        "schema_version": "1.0",
        "lhs_module": "A",
        "rhs_module": "B",
        "mode": "bmc",
        "bound": 10,
        "bound_checked": 10,
        "induction_depth": 0,
        "status": "EQUIVALENT",
        "passed": True,
        "diverged_outputs": [],
        "diagnostics": [],
    }
    lec_div = {
        **lec_clean,
        "status": "NOT_EQUIVALENT",
        "passed": False,
        "diverged_outputs": [
            {"name": "y", "width": 1, "lhs_bin": "0", "lhs_hex": "0", "rhs_bin": "1", "rhs_hex": "1"}
        ],
        "violation_cycle": 0,
        "num_cycles": 1,
        "clock": clk,
        "reset": rst,
        "miter_diff": ["1"],
        "shared_inputs": [],
        "lhs_signals": [sig],
        "rhs_signals": [sig],
        "signals": [{**sig, "name": "miter_diff", "display_name": "miter_diff", "kind": "miter"}],
    }
    lec_cg = {
        "schema_version": "1.0",
        "mode": "codegen",
        "backend": "smt",
        "module": "Top",
        "passed": True,
        "status": "PROVED",
        "checked_outputs": 1,
        "checked_registers": 1,
        "checked_memories": 0,
        "mismatches": [],
        "diagnostics": [],
    }
    lec_cg_port_mismatch = {
        **lec_cg,
        "passed": False,
        "status": "NOT_EQUIVALENT",
        "mismatches": [
            {"kind": "port", "name": "out_y", "width": 8, "core_bin": "", "core_hex": "", "sv_bin": "", "sv_hex": "", "witness": {}},
            {"kind": "output", "name": "out_z", "width": 4, "core_bin": "0001", "core_hex": "1", "sv_bin": "0010", "sv_hex": "2", "witness": {"in_a": "3"}},
        ],
    }
    return {"lec-report.schema.json": [lec_clean, lec_div, lec_cg, lec_cg_port_mismatch]}


def _build_sim_and_test_goldens() -> dict[str, list[Any]]:
    """シミュレーション・波形・パッケージテスト・カバレッジのゴールデン例を構築する。"""
    cov = _sample_coverage()
    sim_rep = {
        "schema_version": "1.0",
        "module": "Tb",
        "passed": True,
        "stop_reason": "finish",
        "cycles_executed": 3,
        "stdout": "ok\n",
        "warnings": [],
        "errors": [],
        "final_samples": {"q": {"width": 8, "bin": "00000101", "hex": "05", "uint": 5}},
        "scripted_samples": [],
        "events": [{"cycle": 3, "kind": "finish", "text": ""}],
    }
    sim_wave = {
        "schema_version": "1.0",
        "module": "Tb",
        "passed": True,
        "stop_reason": "finish",
        "cycles_executed": 2,
        "num_samples": 2,
        "clock": {"name": "m_clock", "edge": "rising"},
        "reset": {"name": "p_reset", "polarity": "active-high"},
        "stdout": "",
        "warnings": [],
        "errors": [],
        "signals": [
            {
                "name": "q",
                "display_name": "Tb.q",
                "local_name": "q",
                "scope": ["Tb"],
                "kind": "reg",
                "width": 1,
                "is_control": False,
                "values_bin": ["0", "1"],
                "values_hex": ["0", "1"],
            }
        ],
        "control_activity": [{"cycle": 0, "active_guards": 1, "total_guards": 1, "fired_controls": []}],
        "events": [],
    }
    test_rep = {
        "schema_version": "1.0",
        "passed": True,
        "total": 1,
        "passed_count": 1,
        "failed_count": 0,
        "max_cycles": 1000,
        "reset_cycles": 1,
        "jobs": 1,
        "duration_ms": 2,
        "tests": [
            {
                "module": "Tb",
                "passed": True,
                "status": "PASS",
                "stop_reason": "finish",
                "cycles_executed": 3,
                "duration_ms": 1,
                "stdout": "",
                "warnings": [],
                "errors": [],
            }
        ],
        "coverage": cov,
    }
    return {
        "coverage.schema.json": [cov],
        "sim-report.schema.json": [sim_rep],
        "sim-waveform.schema.json": [sim_wave],
        "test-report.schema.json": [test_rep],
    }


def _build_diagram_and_ppa_goldens() -> dict[str, list[Any]]:
    """回路構造図および早期 PPA レポートのゴールデン例を構築する。"""
    diagram = {
        "schema_version": "1.0",
        "id": "root",
        "kind": "fsm",
        "module": "Top",
        "base_module": "Top",
        "loc": _loc(),
        "width": 240,
        "height": 120,
        "layoutOptions": {"elk.algorithm": "layered", "elk.direction": "RIGHT"},
        "children": [],
        "nodes": [],
        "edges": [],
    }
    ppa = {
        "schema_version": "1.0",
        "top_module": "Top",
        "yosys_version": "Yosys 0.33",
        "summary": {"gate_cells": 8, "comb_cells": 6, "ff_bits": 2, "memory_bits": 0, "max_logic_depth": 3},
        "critical_path": {
            "logic_depth": 3,
            "startpoint": {"nsx_name": "a[0]", "sv_name": "a", "bit": 0, "kind": "input", "file": "m.nsx", "line": 2},
            "endpoint": {"nsx_name": "r[0]", "sv_name": "r", "bit": 0, "kind": "reg", "file": "m.nsx", "line": 5},
        },
        "modules": [
            {"module": "Top", "gate_cells": 8, "comb_cells": 6, "ff_bits": 2, "memory_bits": 0, "max_logic_depth": 3}
        ],
    }
    update_check = {
        "schema_version": "1.0",
        "status": "update_available",
        "check_only": True,
        "update_available": True,
        "updated": False,
        "install_type": "deb",
        "os": "linux",
        "arch": "x86_64",
        "current_version": "1.1.0",
        "target_version": "1.2.0",
        "release_tag": "v1.2.0",
        "install_path": "/usr/bin/nsx",
        "asset_name": "nsx-lang_1.2.0_amd64.deb",
        "asset_sha256": "",
    }
    update_done = {
        "schema_version": "1.0",
        "status": "updated",
        "check_only": False,
        "update_available": True,
        "updated": True,
        "install_type": "archive",
        "os": "linux",
        "arch": "x86_64",
        "current_version": "1.1.0",
        "target_version": "1.2.0",
        "release_tag": "v1.2.0",
        "install_path": "/usr/local",
        "asset_name": "nsx-1.2.0-linux-x86_64.tar.gz",
        "asset_sha256": "a" * 64,
    }
    return {
        "diagram.schema.json": [diagram],
        "ppa-report.schema.json": [ppa],
        "update-report.schema.json": [update_check, update_done],
    }


def run_golden_and_mutation_checks(validators: dict[str, Draft202012Validator]) -> int:
    """全13スキーマに対するゴールデン検証と破壊的ミューテーション負例検証を実行する。"""
    goldens: dict[str, list[Any]] = {}
    for builder in (
        _build_core_and_trace_goldens,
        _build_debug_and_diag_goldens,
        _build_verify_goldens,
        _build_lec_goldens,
        _build_sim_and_test_goldens,
        _build_diagram_and_ppa_goldens,
    ):
        goldens.update(builder())

    checked = 0
    for schema_name, validator in sorted(validators.items()):
        samples = goldens.get(schema_name)
        if not samples:
            raise AssertionError(f"{schema_name}: ゴールデンフィクスチャが未登録です")
        for sample in samples:
            validator.validate(sample)
            checked += 1

        # 各スキーマが不正なバージョンや未知プロパティを確実に拒否することを検証する。
        primary = copy.deepcopy(samples[-1])
        if isinstance(primary, dict):
            bad_ver = {**primary, "schema_version": "9.9"}
            bad_prop = {**primary, "__unexpected_extra_field__": True}
            _assert_rejected(validator, bad_ver, f"{schema_name}:bad_version")
            _assert_rejected(validator, bad_prop, f"{schema_name}:extra_prop")
        elif isinstance(primary, list) and primary:
            bad_elem = [{**primary[0], "schema_version": "0.9"}]
            bad_extra = [{**primary[0], "__unexpected_extra_field__": 1}]
            _assert_rejected(validator, bad_elem, f"{schema_name}:bad_elem_version")
            _assert_rejected(validator, bad_extra, f"{schema_name}:bad_elem_extra")
    return checked


def check_markdown_examples(validators: dict[str, Draft202012Validator]) -> int:
    """specs/json-schemas.md 内の JSON コード例が該当見出しのスキーマに適合するか検証する。"""
    if not DOC_PATH.is_file():
        raise SchemaValidationError(f"仕様ドキュメントが存在しません: {DOC_PATH}")
    text = DOC_PATH.read_text(encoding="utf-8")
    heading_re = re.compile(r"^###\s+3\.\d+\s+.*?`([a-z0-9-]+\.schema\.json)`")
    active_schema: str | None = None
    in_json = False
    buf: list[str] = []
    checked = 0

    for line in text.splitlines():
        stripped = line.strip()
        if not in_json:
            if stripped.startswith("#"):
                m = heading_re.match(stripped)
                active_schema = m.group(1) if m else None
            elif stripped == "```json":
                in_json = True
                buf = []
            continue
        if stripped == "```":
            in_json = False
            if active_schema:
                payload = json.loads("\n".join(buf))
                validators[active_schema].validate(payload)
                checked += 1
        else:
            buf.append(line)
    if in_json:
        raise SchemaValidationError(f"{DOC_PATH}: 未終了の JSON コードフェンスがあります")
    if checked == 0:
        raise SchemaValidationError(f"{DOC_PATH}: 検証対象の JSON コード例が見つかりません")
    return checked


@dataclass
class LiveContext:
    """実バイナリ E2E 検証の実行コンテキスト。"""

    nsx: Path
    nsxc: Path
    firtool: str | None
    yosys: str | None
    work: Path
    env: dict[str, str]
    validators: dict[str, Draft202012Validator]
    validated_count: int = 0

    def check_payload(self, schema_name: str, payload: Any, label: str) -> None:
        try:
            self.validators[schema_name].validate(payload)
        except SchemaValidationError as exc:
            raise SchemaValidationError(f"[LIVE {label} -> {schema_name}] {exc}") from exc
        self.validated_count += 1

    def check_file(self, schema_name: str, json_path: Path, label: str) -> None:
        if not json_path.is_file():
            raise AssertionError(f"[LIVE {label}] JSON ファイルが生成されていません: {json_path}")
        self.check_payload(schema_name, json.loads(json_path.read_text(encoding="utf-8")), label)


LIVE_MAIN_NSX = """\
struct Packet {
  data[8];
  tag[2];
};

declare AdderChild {
  input a[8];
  output y[8];
  func_in calc(a) : y;
}

module AdderChild {
  func calc {
    return a + 8'h01;
  }
}

declare TopUnit {
  input din[8];
  output dout[8];
  func_in kick(din);
  func_out finished(dout);
}

module TopUnit {
  AdderChild adder;
  reg acc[8] = 0;
  mem lut[4][8] = {8'h10, 8'h20, 8'h30, 8'h40};
  Packet reg pkt;
  wire stepped[8];
  state_name IDLE, RUN;
  proc_name emit_proc(acc);

  stepped = adder.calc(din);
  dout = acc;

  state IDLE {
    if (kick) {
      acc := stepped + lut[din[1:0]];
      pkt.data := din;
      pkt.tag := din[1:0];
      lut[din[1:0]] := din;
      goto RUN;
    }
  }
  state RUN {
    emit_proc(acc);
    goto IDLE;
  }
  proc emit_proc {
    seq {
      {
        finished(acc);
      }
      {
        finish;
      }
    }
  }
}
"""

LIVE_TB_NSX = """\
declare TbTopUnit simulation {}

module TbTopUnit {
  TopUnit dut;
  reg cyc[4] = 0;
  cyc := cyc + 1;
  if (cyc == 1) {
    dut.kick(8'h03);
  }
  if (cyc == 5) {
    _display("dout=%d", dut.dout);
    _finish();
  }
}
"""


def _stage_live_files(work: Path) -> None:
    """ライブ E2E 検証用の一時 NSX パッケージおよび補助設計ファイルを配置する。"""
    (work / "src").mkdir()
    (work / "tests").mkdir()
    (work / "src" / "main.nsx").write_text(LIVE_MAIN_NSX, encoding="utf-8")
    (work / "tests" / "tb.nsx").write_text(LIVE_TB_NSX, encoding="utf-8")
    (work / "nsx.toml").write_text(
        '[package]\nname = "schema_e2e"\nversion = "0.1.0"\nedition = "1.0"\n'
        '[build]\nsources = ["src/main.nsx"]\ntop = "TopUnit"\n'
        '[test]\nsources = ["tests/tb.nsx"]\n',
        encoding="utf-8",
    )
    (work / "safe.nsx").write_text(
        "declare SafeM { input en; output y[4]; }\n"
        "module SafeM { reg r[4] = 0; y = r; if (en) { r := 4'h1; } }\n",
        encoding="utf-8",
    )
    (work / "rhs_diff.nsx").write_text(
        "declare SafeM { input en; output y[4]; }\n"
        "module SafeM { reg r[4] = 0; y = r + 4'h1; if (en) { r := 4'h1; } }\n",
        encoding="utf-8",
    )
    (work / "violated.nsx").write_text(
        "declare BadM { input a; input b; output y[4]; }\n"
        "module BadM { reg r[4] = 0; y = r; if (a) { r := 4'h1; } if (b) { r := 4'h2; } }\n",
        encoding="utf-8",
    )
    (work / "lint_warn.nsx").write_text(
        "declare LintM { input a; output y; }\n"
        "module LintM { wire unused_w; y = a; }\n",
        encoding="utf-8",
    )
    (work / "broken.nsx").write_text(
        "declare BrokenM { input a; }\nmodule BrokenM { missing_target = a; }\n",
        encoding="utf-8",
    )


def _run_cmd(cmd: list[str], cwd: Path, env: dict[str, str], expected_rc: int | None = 0) -> subprocess.CompletedProcess[str]:
    proc = subprocess.run(cmd, cwd=cwd, env=env, capture_output=True, text=True)
    if expected_rc is not None and proc.returncode != expected_rc:
        raise AssertionError(
            f"コマンド終了コード不一致 cmd={cmd!r} expected={expected_rc} actual={proc.returncode}\n"
            f"stdout={proc.stdout}\nstderr={proc.stderr}"
        )
    return proc


def _run_live_nsxc_checks(ctx: LiveContext) -> None:
    """nsxc の CoreIR・DebugMap（通常および Debug-SV）・Trace・Diagnostics 出力を検証する。"""
    w = ctx.work
    main_src = str(w / "src" / "main.nsx")
    tb_src = str(w / "tests" / "tb.nsx")

    _run_cmd(
        [
            str(ctx.nsxc),
            "--check",
            "--debug",
            "--emit-core-ir",
            str(w / "synth.core.json"),
            "--emit-debug-map",
            str(w / "standalone.debug.json"),
            "--diagnostics-json",
            str(w / "clean.diag.json"),
            main_src,
        ],
        w,
        ctx.env,
        0,
    )
    ctx.check_file("core-ir.schema.json", w / "synth.core.json", "nsxc --emit-core-ir (synth)")
    ctx.check_file("debug-map.schema.json", w / "standalone.debug.json", "nsxc --emit-debug-map (standalone)")
    ctx.check_file("diagnostics.schema.json", w / "clean.diag.json", "nsxc --diagnostics-json (clean)")

    _run_cmd(
        [str(ctx.nsxc), "--check", "--target", "sim", "--emit-core-ir", str(w / "sim.core.json"), main_src, tb_src],
        w,
        ctx.env,
        0,
    )
    ctx.check_file("core-ir.schema.json", w / "sim.core.json", "nsxc --target sim --emit-core-ir")

    _run_cmd(
        [
            str(ctx.nsxc),
            "--debug",
            "--emit-debug-sv",
            str(w / "dbg.sv"),
            "--emit-debug-map",
            str(w / "dbgsv.debug.json"),
            main_src,
        ],
        w,
        ctx.env,
        0,
    )
    ctx.check_file("debug-map.schema.json", w / "dbgsv.debug.json", "nsxc --emit-debug-sv --emit-debug-map")

    _run_cmd(
        [str(ctx.nsxc), "--check", "--diagnostics-json", str(w / "broken.diag.json"), str(w / "broken.nsx")],
        w,
        ctx.env,
        1,
    )
    ctx.check_file("diagnostics.schema.json", w / "broken.diag.json", "nsxc --diagnostics-json (error)")

    if ctx.firtool:
        _run_cmd(
            [
                str(ctx.nsxc),
                "--firtool",
                ctx.firtool,
                "--output",
                str(w / "top.sv"),
                "--emit-trace",
                str(w / "top.trace.json"),
                main_src,
            ],
            w,
            ctx.env,
            0,
        )
        ctx.check_file("trace.schema.json", w / "top.trace.json", "nsxc --emit-trace")


def _run_live_verify_and_lint_checks(ctx: LiveContext) -> None:
    """nsx lint および nsx verify（SAFE・PROVED・VIOLATED・反例波形・コンパイルエラー）を検証する。"""
    w = ctx.work
    _run_cmd([str(ctx.nsx), "lint", "--diagnostics-json", str(w / "pkg_lint.diag.json")], w, ctx.env, 0)
    ctx.check_file("diagnostics.schema.json", w / "pkg_lint.diag.json", "nsx lint --diagnostics-json")

    r_safe = _run_cmd([str(ctx.nsx), "verify", "--bound", "5", "--json"], w, ctx.env, 0)
    ctx.check_payload("verify-report.schema.json", json.loads(r_safe.stdout), "nsx verify --json (SAFE)")

    r_proved = _run_cmd(
        [str(ctx.nsx), "verify", "--prove", "--bound", "4", "--json", str(w / "safe.nsx")], w, ctx.env, 0
    )
    ctx.check_payload("verify-report.schema.json", json.loads(r_proved.stdout), "nsx verify --prove --json (PROVED)")

    wave_path = w / "verify_cex.json"
    r_viol = _run_cmd(
        [str(ctx.nsx), "verify", "--json", "--wave", str(wave_path), str(w / "violated.nsx")], w, ctx.env, 1
    )
    ctx.check_payload("verify-report.schema.json", json.loads(r_viol.stdout), "nsx verify --json (VIOLATED)")
    ctx.check_file("verify-waveform.schema.json", wave_path, "nsx verify --wave FILE.json")

    r_verr = _run_cmd([str(ctx.nsx), "verify", "--json", str(w / "broken.nsx")], w, ctx.env, 1)
    ctx.check_payload("verify-report.schema.json", json.loads(r_verr.stdout), "nsx verify --json (COMPILE_ERROR)")


def _run_live_sim_and_test_checks(ctx: LiveContext) -> None:
    """nsx sim（レポート・波形・エラー）および nsx test（通常・カバレッジ併用）を検証する。"""
    w = ctx.work
    sim_wave = w / "sim_wave.json"
    r_sim = _run_cmd([str(ctx.nsx), "sim", "--json", "--wave", str(sim_wave)], w, ctx.env, 0)
    ctx.check_payload("sim-report.schema.json", json.loads(r_sim.stdout), "nsx sim --json")
    ctx.check_file("sim-waveform.schema.json", sim_wave, "nsx sim --wave FILE.json")

    r_serr = _run_cmd([str(ctx.nsx), "sim", "--json", str(w / "broken.nsx")], w, ctx.env, 1)
    ctx.check_payload("sim-report.schema.json", json.loads(r_serr.stdout), "nsx sim --json (COMPILE_ERROR)")

    r_test_plain = _run_cmd([str(ctx.nsx), "test", "--json"], w, ctx.env, 0)
    ctx.check_payload("test-report.schema.json", json.loads(r_test_plain.stdout), "nsx test --json")

    cov_path = w / "cov.json"
    r_test_cov = _run_cmd(
        [str(ctx.nsx), "test", "--json", "--coverage", "--coverage-json", str(cov_path)], w, ctx.env, 0
    )
    ctx.check_payload("test-report.schema.json", json.loads(r_test_cov.stdout), "nsx test --coverage --json")
    ctx.check_file("coverage.schema.json", cov_path, "nsx test --coverage-json FILE.json")


def _run_live_lec_diagram_ppa_checks(ctx: LiveContext) -> None:
    """nsx lec（等価・証明・不一致波形・codegen）、nsx diagram（3種）、nsx ppa を検証する。"""
    w = ctx.work
    safe_f = str(w / "safe.nsx")
    diff_f = str(w / "rhs_diff.nsx")

    r_eq = _run_cmd([str(ctx.nsx), "lec", safe_f, safe_f, "--bound", "4", "--json"], w, ctx.env, 0)
    ctx.check_payload("lec-report.schema.json", json.loads(r_eq.stdout), "nsx lec --json (EQUIVALENT)")

    r_pr = _run_cmd([str(ctx.nsx), "lec", safe_f, safe_f, "--prove", "--bound", "4", "--json"], w, ctx.env, 0)
    ctx.check_payload("lec-report.schema.json", json.loads(r_pr.stdout), "nsx lec --prove --json (PROVED)")

    lec_wave = w / "lec_diff.json"
    r_neq = _run_cmd(
        [str(ctx.nsx), "lec", safe_f, diff_f, "--json", "--wave", str(lec_wave)], w, ctx.env, 1
    )
    ctx.check_payload("lec-report.schema.json", json.loads(r_neq.stdout), "nsx lec --json (NOT_EQUIVALENT)")
    ctx.check_file("lec-report.schema.json", lec_wave, "nsx lec --wave FILE.json")

    r_lerr = _run_cmd([str(ctx.nsx), "lec", str(w / "broken.nsx"), safe_f, "--json"], w, ctx.env, 1)
    ctx.check_payload("lec-report.schema.json", json.loads(r_lerr.stdout), "nsx lec --json (COMPILE_ERROR)")

    if ctx.firtool:
        r_cg = _run_cmd([str(ctx.nsx), "lec", "--codegen", "--json"], w, ctx.env, 0)
        ctx.check_payload("lec-report.schema.json", json.loads(r_cg.stdout), "nsx lec --codegen --json")

    for kind in ("block", "fsm", "flow"):
        r_diag = _run_cmd([str(ctx.nsx), "diagram", "--kind", kind, "--format", "json"], w, ctx.env, 0)
        ctx.check_payload("diagram.schema.json", json.loads(r_diag.stdout), f"nsx diagram --kind {kind}")

    if ctx.firtool and ctx.yosys:
        r_ppa = _run_cmd([str(ctx.nsx), "ppa", "--json"], w, ctx.env, 0)
        ctx.check_payload("ppa-report.schema.json", json.loads(r_ppa.stdout), "nsx ppa --json")

    update_api = w / "mock_releases"
    update_api.mkdir()
    mock_assets = [
        {
            "name": asset_name,
            "browser_download_url": (update_api / asset_name).as_uri(),
        }
        for asset_name in (
            "nsx-99.0.0-linux-x86_64.tar.gz",
            "nsx-99.0.0-macos-arm64.tar.gz",
            "nsx-99.0.0-windows-x86_64.zip",
            "nsx-lang_99.0.0_amd64.deb",
            "nsx-lang-99.0.0-1.x86_64.rpm",
        )
    ]
    (update_api / "latest").write_text(
        json.dumps(
            {
                "tag_name": "v99.0.0",
                "draft": False,
                "prerelease": False,
                "assets": mock_assets,
            }
        ),
        encoding="utf-8",
    )
    upd_env = dict(ctx.env)
    upd_env["NSX_UPDATE_API_URL"] = update_api.as_uri()
    r_upd = _run_cmd([str(ctx.nsx), "update", "--check", "--json"], w, upd_env, 0)
    ctx.check_payload("update-report.schema.json", json.loads(r_upd.stdout), "nsx update --check --json")


def run_live_e2e_suite(
    nsx_bin: Path,
    nsxc_bin: Path,
    validators: dict[str, Draft202012Validator],
    *,
    firtool_override: Path | None,
    without_firtool: bool,
) -> int:
    """実バイナリを用いて全 JSON 出力形式を生成・検証する。"""
    env = os.environ.copy()
    env["NSXC"] = str(nsxc_bin)
    firtool_exe: str | None = None
    if not without_firtool:
        if firtool_override is not None:
            firtool_exe = str(firtool_override.resolve())
            env["NSX_FIRTOOL"] = firtool_exe
        elif env.get("NSX_FIRTOOL") and Path(env["NSX_FIRTOOL"]).is_file():
            firtool_exe = env["NSX_FIRTOOL"]
        else:
            firtool_exe = shutil.which("firtool", path=env.get("PATH"))

    yosys_exe = env.get("YOSYS", "").strip()
    if not (yosys_exe and Path(yosys_exe).is_file()):
        yosys_exe = shutil.which("yosys", path=env.get("PATH"))

    with tempfile.TemporaryDirectory(prefix="nsx_json_schemas_") as tmp:
        ctx = LiveContext(
            nsx=nsx_bin,
            nsxc=nsxc_bin,
            firtool=firtool_exe,
            yosys=yosys_exe,
            work=Path(tmp),
            env=env,
            validators=validators,
        )
        _stage_live_files(ctx.work)
        _run_live_nsxc_checks(ctx)
        _run_live_verify_and_lint_checks(ctx)
        _run_live_sim_and_test_checks(ctx)
        _run_live_lec_diagram_ppa_checks(ctx)
        return ctx.validated_count


def _resolve_binaries(args: argparse.Namespace) -> tuple[Path, Path] | None:
    """コマンドライン指定または build/ 既定パスから nsx / nsxc バイナリを解決する。"""
    if args.schemas_only:
        return None
    if (args.nsx is None) != (args.nsxc is None):
        raise ValueError("--nsx と --nsxc は両方同時に指定してください")
    if args.nsx is not None and args.nsxc is not None:
        nsx_p = args.nsx.resolve()
        nsxc_p = args.nsxc.resolve()
        if not nsx_p.is_file() or not nsxc_p.is_file():
            raise FileNotFoundError(f"指定されたバイナリが存在しません: nsx={nsx_p}, nsxc={nsxc_p}")
        return nsx_p, nsxc_p

    suffix = ".exe" if os.name == "nt" else ""
    cand_nsx = REPO_ROOT / "build" / f"nsx{suffix}"
    cand_nsxc = REPO_ROOT / "build" / f"nsxc{suffix}"
    if cand_nsx.is_file() and cand_nsxc.is_file():
        return cand_nsx.resolve(), cand_nsxc.resolve()
    return None


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--nsx", type=Path, default=None, help="nsx 実行ファイルのパス")
    parser.add_argument("--nsxc", type=Path, default=Path(os.environ["NSXC"]) if "NSXC_CHECK_DEFAULT" in os.environ else None, help="nsxc 実行ファイルのパス")
    parser.add_argument("--firtool", type=Path, default=None, help="firtool 実行ファイルのパス")
    parser.add_argument("--without-firtool", action="store_true", help="firtool を要するライブ検査を省略する")
    parser.add_argument("--schemas-only", action="store_true", help="スキーマ定義とゴールデン検査のみを実行する")
    args = parser.parse_args()

    validators = load_and_audit_schemas()
    run_validator_self_tests()
    golden_count = run_golden_and_mutation_checks(validators)
    doc_count = check_markdown_examples(validators)

    binaries = _resolve_binaries(args)
    live_count = 0
    if binaries is not None:
        live_count = run_live_e2e_suite(
            binaries[0],
            binaries[1],
            validators,
            firtool_override=args.firtool,
            without_firtool=args.without_firtool,
        )

    mode = "live-e2e" if binaries is not None else "schemas-only"
    print(
        f"[check_json_schemas] OK ({mode}): schemas={len(validators)}, "
        f"goldens={golden_count}, doc_examples={doc_count}, live_outputs={live_count}"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
