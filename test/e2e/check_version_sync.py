#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""End-to-end binary, workspace, legal, and build/packaging version sync tests (#15, #182)."""
from __future__ import annotations

import argparse
import ast
from collections.abc import Callable
from dataclasses import dataclass
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile


REPO_ROOT = Path(__file__).resolve().parents[2]
SEMVER_TOKEN_RE = re.compile(
    r"^[0-9]+\.[0-9]+\.[0-9]+(?:\.[0-9]+)?(?:-[0-9A-Za-z._-]+)?(?:\+[0-9A-Za-z._-]+)?$"
)
CORE_SEMVER_PREFIX_RE = re.compile(r"^([0-9]+\.[0-9]+\.[0-9]+)")
DOCKER_TAG_RE = re.compile(r"^[0-9A-Za-z_][0-9A-Za-z_.-]{0,127}$")
WORKSPACE_PACKAGE_JSONS = (
    "packages/ui/package.json",
    "wasm/package.json",
    "editors/vscode/package.json",
    "web/package.json",
    "docs/package.json",
    "packaging/ai/plugins/nsx/plugin.json",
    "packaging/ai/plugins/nsx/.claude-plugin/plugin.json",
)
STDLIB_PACKAGES = ("arbiter", "fifo", "io", "sram", "sync")
LEGAL_COMPLIANCE_FILES = (
    "LICENSE.md",
    "NOTICE.md",
    "packaging/THIRD_PARTY_NOTICES.md",
)


def read_repo_version_file(repo_root: Path) -> str:
    version_path = repo_root / "VERSION"
    assert version_path.is_file(), f"Missing top-level VERSION file: {version_path}"
    raw = version_path.read_bytes()
    assert raw.endswith(b"\n"), "VERSION file must end with LF newline"
    lines = [ln.strip() for ln in raw.decode("utf-8").splitlines() if ln.strip()]
    assert len(lines) == 1, f"VERSION file must contain exactly one version line, got {lines!r}"
    ver = lines[0]
    assert SEMVER_TOKEN_RE.fullmatch(ver) is not None, (
        f"VERSION '{ver}' must be a valid safe semantic version string"
    )
    return ver


def extract_core_semver_triplet(ver: str) -> str:
    match = CORE_SEMVER_PREFIX_RE.match(ver)
    assert match is not None, f"Could not extract MAJOR.MINOR.PATCH prefix from {ver!r}"
    return match.group(1)


def _read_toml_package_version(toml_path: Path) -> str:
    in_package = False
    for raw_line in toml_path.read_text(encoding="utf-8").splitlines():
        line = raw_line.split("#", 1)[0].strip()
        if not line:
            continue
        if line.startswith("[") and line.endswith("]"):
            in_package = line == "[package]"
            continue
        if in_package:
            match = re.fullmatch(r'version\s*=\s*"([^"]+)"', line)
            if match is not None:
                return match.group(1)
    raise AssertionError(f"Missing [package] version in {toml_path}")


def verify_workspace_and_legal_compliance(repo_root: Path, repo_ver: str) -> None:
    expected_core_ver = extract_core_semver_triplet(repo_ver)

    for rel_pkg in WORKSPACE_PACKAGE_JSONS:
        pkg_path = repo_root / rel_pkg
        assert pkg_path.is_file(), f"Missing workspace package.json: {pkg_path}"
        pkg_obj = json.loads(pkg_path.read_text(encoding="utf-8"))
        actual_ver = pkg_obj.get("version")
        assert actual_ver == expected_core_ver, (
            f"{rel_pkg} version {actual_ver!r} != expected {expected_core_ver!r}"
        )

    for std_pkg in STDLIB_PACKAGES:
        manifest_path = repo_root / "stdlib" / std_pkg / "nsx.toml"
        assert manifest_path.is_file(), f"Missing stdlib manifest: {manifest_path}"
        actual_ver = _read_toml_package_version(manifest_path)
        assert actual_ver == expected_core_ver, (
            f"stdlib/{std_pkg}/nsx.toml version {actual_ver!r} != expected {expected_core_ver!r}"
        )

    for rel_legal in LEGAL_COMPLIANCE_FILES:
        legal_path = repo_root / rel_legal
        assert legal_path.is_file(), f"Missing required legal document: {legal_path}"
        content = legal_path.read_text(encoding="utf-8").strip()
        assert len(content) > 0, f"Required legal document must be non-empty: {legal_path}"

    sync_self_test = subprocess.run(
        [sys.executable, str(repo_root / "scripts" / "sync_project.py"), "--self-test"],
        cwd=repo_root,
        capture_output=True,
        text=True,
    )
    assert sync_self_test.returncode == 0, (
        f"scripts/sync_project.py --self-test failed:\n{sync_self_test.stderr}\n{sync_self_test.stdout}"
    )


def _extract_indented_block(
    lines: list[str], start_idx: int, indent_prefix: str
) -> list[str]:
    extracted: list[str] = []
    strip_len = len(indent_prefix)
    for ln in lines[start_idx:]:
        if ln == "":
            extracted.append("")
        elif ln.startswith(indent_prefix):
            extracted.append(ln[strip_len:])
        else:
            break
    return extracted


def _extract_workflow_detect_script(wf_txt: str) -> str:
    wf_lines = wf_txt.splitlines()
    step_idx = next(
        (
            i
            for i, ln in enumerate(wf_lines)
            if ln.strip() == "- name: Detect relevant changes and package version"
        ),
        -1,
    )
    assert step_idx >= 0, "Could not locate detect step in package-and-release.yml"
    run_idx = next(
        (i for i in range(step_idx + 1, len(wf_lines)) if wf_lines[i].strip() == "run: |"),
        -1,
    )
    assert run_idx >= 0, "Could not locate run: | block in detect step"
    detect_script = "\n".join(_extract_indented_block(wf_lines, run_idx + 1, "          "))
    assert detect_script.strip(), "Extracted detect script is empty"
    return detect_script


def _extract_workflow_docker_tag_encoder(detect_script: str) -> Callable[[str], str]:
    tree = ast.parse(detect_script, filename="package-and-release.yml")
    fn_node = next(
        (
            node
            for node in tree.body
            if isinstance(node, ast.FunctionDef) and node.name == "encode_docker_tag"
        ),
        None,
    )
    assert fn_node is not None, (
        "package-and-release.yml detect step must define encode_docker_tag(ver)"
    )
    mod = ast.Module(body=[fn_node], type_ignores=[])
    ast.fix_missing_locations(mod)
    ns: dict[str, object] = {}
    exec(compile(mod, filename="package-and-release.yml", mode="exec"), ns)
    encoder = ns.get("encode_docker_tag")
    assert callable(encoder), "encode_docker_tag must be callable"
    return encoder  # type: ignore[return-value]


def _extract_job_first_step_lines(wf_lines: list[str], job_id: str) -> list[str]:
    job_idx = next((i for i, ln in enumerate(wf_lines) if ln == f"  {job_id}:"), -1)
    assert job_idx >= 0, f"Could not locate job '{job_id}' in package-and-release.yml"
    job_lines: list[str] = []
    for ln in wf_lines[job_idx + 1 :]:
        if ln == "" or ln.startswith("    "):
            job_lines.append(ln)
        else:
            break
    steps_idx = next((i for i, ln in enumerate(job_lines) if ln == "    steps:"), -1)
    assert steps_idx >= 0, f"Could not locate steps: in job '{job_id}'"
    first_idx = next(
        (i for i in range(steps_idx + 1, len(job_lines)) if job_lines[i].startswith("      - ")),
        -1,
    )
    assert first_idx >= 0, f"Job '{job_id}' has no steps"
    assert job_lines[first_idx] == "      - name: Validate Docker tag", (
        f"First step of '{job_id}' must be 'Validate Docker tag', got: {job_lines[first_idx]!r}"
    )
    step_lines: list[str] = []
    for ln in job_lines[first_idx + 1 :]:
        if ln.startswith("      - "):
            break
        step_lines.append(ln)
    return step_lines


def _extract_workflow_docker_validate_script(wf_txt: str, job_id: str) -> str:
    step_lines = _extract_job_first_step_lines(wf_txt.splitlines(), job_id)
    assert "        shell: python" in step_lines, (
        f"'{job_id}' Validate Docker tag step must use 'shell: python'"
    )
    assert "          NSX_DOCKER_TAG: ${{ needs.changes.outputs.docker_tag }}" in step_lines, (
        f"'{job_id}' Validate Docker tag step must pass NSX_DOCKER_TAG via env"
    )
    run_idx = next((i for i, ln in enumerate(step_lines) if ln == "        run: |"), -1)
    assert run_idx >= 0, f"Could not locate 'run: |' in '{job_id}' Validate Docker tag step"
    validate_script = "\n".join(_extract_indented_block(step_lines, run_idx + 1, "          "))
    assert validate_script.strip(), (
        f"Extracted Validate Docker tag script in '{job_id}' is empty"
    )
    return validate_script


_RUN_STEP_LINE_RE = re.compile(
    r"""^(?P<prefix>[ \t]*(?:-[ \t]+)?)(?:run|"run"|'run')\s*:(?:[ \t]*(?P<inline>.*))?$"""
)
_YAML_BLOCK_HEADER_RE = re.compile(
    r"^[|>](?:[+-]?[1-9]|[1-9][+-]?|[+-])?(?:[ \t]+#.*)?$"
)
_FORBIDDEN_RUN_INTERPOLATION_TOKENS = (
    "needs.changes.outputs.version",
    "needs.changes.outputs.docker_tag",
    "inputs.version",
)


def _assert_line_has_no_forbidden_tokens(text: str, line_no: int, kind: str) -> None:
    for tok in _FORBIDDEN_RUN_INTERPOLATION_TOKENS:
        assert tok not in text, (
            f"Direct version output interpolation ({tok}) in {kind} line {line_no}: {text}"
        )


def _assert_no_direct_version_interpolation_in_run_blocks(wf_txt: str) -> None:
    lines = wf_txt.splitlines()
    idx = 0
    while idx < len(lines):
        m = _RUN_STEP_LINE_RE.match(lines[idx])
        if m is None:
            idx += 1
            continue
        key_indent = len(m.group("prefix"))
        inline = (m.group("inline") or "").strip()
        if inline and _YAML_BLOCK_HEADER_RE.fullmatch(inline) is None:
            _assert_line_has_no_forbidden_tokens(lines[idx], idx + 1, "run")
        idx += 1
        while idx < len(lines):
            sub = lines[idx]
            if sub.strip() == "":
                idx += 1
                continue
            if len(sub) - len(sub.lstrip(" \t")) <= key_indent:
                break
            _assert_line_has_no_forbidden_tokens(sub, idx + 1, "run block")
            idx += 1


def _build_bad_interpolation_snippets(expr: str) -> tuple[str, ...]:
    return (
        f'      - name: Inline plain run\n        run: echo "{expr}"\n',
        f'      - name: Block plain run\n        run: |\n          echo "{expr}"\n',
        f'      - run: echo "{expr}"\n',
        f'      - run: |\n          echo "ok"\n          echo "{expr}"\n',
        f'      - run: |\n         echo "{expr}"\n',
        f'      - run: echo "ok" &&\n          echo "{expr}"\n',
        f'      - name: Inline double-quoted run\n        "run": echo "{expr}"\n',
        f'      - name: Block double-quoted run\n        "run" : |\n          echo "{expr}"\n',
        f'      - name: Inline single-quoted run\n        \'run\': echo "{expr}"\n',
        f'      - name: Block single-quoted run\n        \'run\': |\n          echo "{expr}"\n',
        f'      - "run": echo "{expr}"\n',
        f'      - "run": |\n          echo "{expr}"\n',
        f'      - \'run\': echo "{expr}"\n',
        f'      - \'run\': |\n          echo "ok"\n          echo "{expr}"\n',
    )


def _verify_run_interpolation_guard_self_tests() -> None:
    safe_snippet = (
        "jobs:\n"
        "  demo:\n"
        "    steps:\n"
        '      - run: echo "${NSX_PKG_VERSION} ${NSX_DOCKER_TAG} ${INPUT_VERSION}"\n'
        "        env:\n"
        "          NSX_PKG_VERSION: ${{ needs.changes.outputs.version }}\n"
        "          NSX_DOCKER_TAG: ${{ needs.changes.outputs.docker_tag }}\n"
        "          INPUT_VERSION: ${{ inputs.version }}\n"
        "      - run: |\n"
        '          echo "${NSX_PKG_VERSION}"\n'
        '          echo "${NSX_DOCKER_TAG}"\n'
        "        env:\n"
        "          NSX_PKG_VERSION: ${{ needs.changes.outputs.version }}\n"
        "      - \"run\": echo \"${NSX_PKG_VERSION}\"\n"
        "        env:\n"
        "          NSX_PKG_VERSION: ${{ needs.changes.outputs.version }}\n"
        "      - name: Safe single-quoted block run\n"
        "        'run': |\n"
        '          echo "${NSX_DOCKER_TAG}"\n'
        "        env:\n"
        "          NSX_DOCKER_TAG: ${{ needs.changes.outputs.docker_tag }}\n"
    )
    _assert_no_direct_version_interpolation_in_run_blocks(safe_snippet)

    for tok in _FORBIDDEN_RUN_INTERPOLATION_TOKENS:
        expr = "${{ " + tok + " }}"
        for bad_yaml in _build_bad_interpolation_snippets(expr):
            caught = False
            try:
                _assert_no_direct_version_interpolation_in_run_blocks(bad_yaml)
            except AssertionError as exc:
                assert tok in str(exc), f"Expected {tok!r} in guard error, got: {exc}"
                caught = True
            assert caught, f"Expected guard to reject {tok!r} in:\n{bad_yaml}"


def _verify_static_cmake_and_docker_defs(repo_root: Path) -> str:
    ver_hdr = (repo_root / "include" / "nsx" / "Version.h").read_text(encoding="utf-8")
    assert re.search(r"#define\s+NSX_VERSION_STRING\b", ver_hdr) is None, (
        "include/nsx/Version.h must not hardcode a duplicate NSX_VERSION_STRING fallback literal"
    )
    assert '#include "nsx/Version.h.inc"' in ver_hdr
    assert "#error" in ver_hdr

    cmake_txt = (repo_root / "CMakeLists.txt").read_text(encoding="utf-8")
    for req_tok in (
        '"${CMAKE_SOURCE_DIR}/VERSION"',
        "CMAKE_CONFIGURE_DEPENDS",
        'set(NSX_PACKAGE_VERSION "" CACHE STRING',
        "Version.h.inc.in",
        "NSX_HAS_GENERATED_VERSION_INC=1",
    ):
        assert req_tok in cmake_txt, f"CMakeLists.txt missing {req_tok}"
    assert re.search(r'set\((?:NSX_PACKAGE_VERSION|_nsx_num_ver)\s+"0\.1\.0"', cmake_txt) is None, (
        "CMakeLists.txt must not hardcode 0.1.0 instead of deriving from VERSION"
    )

    test_cmake_txt = (repo_root / "test" / "CMakeLists.txt").read_text(encoding="utf-8")
    assert 'ENVIRONMENT "NSX_EXPECTED_VERSION=${NSX_PACKAGE_VERSION}"' in test_cmake_txt, (
        "test/CMakeLists.txt must pass NSX_EXPECTED_VERSION=${NSX_PACKAGE_VERSION} to nsx_wasm_smoke_test"
    )

    pkg_cmake = (repo_root / "cmake" / "NSXPackaging.cmake").read_text(encoding="utf-8")
    assert 'set(CPACK_PACKAGE_VERSION "${NSX_PACKAGE_VERSION}")' in pkg_cmake
    assert 'set(CPACK_PACKAGE_FILE_NAME "nsx-${NSX_PACKAGE_VERSION}-' in pkg_cmake

    dockerfile = (repo_root / "Dockerfile").read_text(encoding="utf-8")
    assert 'ARG NSX_VERSION=""' in dockerfile, 'Dockerfile must define ARG NSX_VERSION=""'
    assert "/src/VERSION" in dockerfile, "Dockerfile must read /src/VERSION fallback"
    assert '-DNSX_PACKAGE_VERSION="${NSX_VER}"' in dockerfile

    wf_txt = (repo_root / ".github" / "workflows" / "package-and-release.yml").read_text(
        encoding="utf-8"
    )
    for req_wf in (
        "- 'VERSION'",
        '"VERSION"',
        "default: ''",
        'Path("VERSION")',
        "NSX_PKG_VERSION: ${{ needs.changes.outputs.version }}",
        "docker_tag: ${{ steps.detect.outputs.docker_tag }}",
        "NSX_DOCKER_TAG: ${{ needs.changes.outputs.docker_tag }}",
        "tags: ${{ steps.meta.outputs.image }}:${{ needs.changes.outputs.docker_tag }}",
    ):
        assert req_wf in wf_txt, f"package-and-release.yml missing {req_wf}"
    assert "tags: ${{ steps.meta.outputs.image }}:${{ needs.changes.outputs.version }}" not in wf_txt
    assert wf_txt.count("${NSX_PKG_VERSION%%+*}") >= 2
    return wf_txt


def _classify_repo_docker_tag(
    wf_encode_docker_tag: Callable[[str], str], ver: str
) -> tuple[str, bool]:
    expected_tag = (
        ver
        if "+" not in ver
        else "meta-" + ver.replace("_", "_u").replace("+", "_p")
    )
    assert wf_encode_docker_tag(ver) == expected_tag
    is_docker_valid = (
        len(expected_tag) <= 128 and DOCKER_TAG_RE.fullmatch(expected_tag) is not None
    )
    return expected_tag, is_docker_valid


def _verify_docker_tag_collisions(wf_encode_docker_tag: Callable[[str], str]) -> None:
    collision_inputs = (
        "1.2.3-rc_1",
        "1.2.3-rc_u1",
        "1.2.3-rc_p1",
        "1.2.3-rc-1",
        "1.2.3+build.4",
        "1.2.3-build.4",
        "1.2.3-rc+1",
        "1.2.3-rc_1+build.4",
        "1.2.3-rc_u1+build.4",
        "1.2.3-rc+1_pbuild.4",
    )
    expected_tags = [
        "1.2.3-rc_1",
        "1.2.3-rc_u1",
        "1.2.3-rc_p1",
        "1.2.3-rc-1",
        "meta-1.2.3_pbuild.4",
        "1.2.3-build.4",
        "meta-1.2.3-rc_p1",
        "meta-1.2.3-rc_u1_pbuild.4",
        "meta-1.2.3-rc_uu1_pbuild.4",
        "meta-1.2.3-rc_p1_upbuild.4",
    ]
    actual = [wf_encode_docker_tag(v) for v in collision_inputs]
    assert actual == expected_tags, f"Unexpected Docker tag encoding: {actual!r}"
    assert len(set(actual)) == len(collision_inputs)
    assert "latest" not in actual


@dataclass(frozen=True)
class WorkflowHarness:
    repo_root: Path
    detect_script: str
    wf_encode_docker_tag: Callable[[str], str]
    docker_validate_scripts: dict[str, str]

    def run_detect(
        self, cwd_path: Path, out_path: Path, extra_env: dict[str, str]
    ) -> subprocess.CompletedProcess[str]:
        env = os.environ.copy()
        for k in ("EVENT_NAME", "PR_NUMBER", "REF_TYPE", "REF_NAME", "INPUT_VERSION"):
            env.pop(k, None)
        env.update(extra_env)
        env["GITHUB_OUTPUT"] = str(out_path)
        return subprocess.run(
            [sys.executable, "-c", self.detect_script],
            cwd=cwd_path,
            env=env,
            capture_output=True,
            text=True,
        )

    def assert_docker_tag_validation(self, tag: str, *, expect_valid: bool) -> None:
        for job_id, val_script in self.docker_validate_scripts.items():
            val_env = os.environ.copy()
            val_env["NSX_DOCKER_TAG"] = tag
            val_proc = subprocess.run(
                [sys.executable, "-c", val_script],
                cwd=self.repo_root,
                env=val_env,
                capture_output=True,
                text=True,
            )
            if expect_valid:
                assert val_proc.returncode == 0, (
                    f"{job_id} Validate Docker tag rejected valid tag {tag!r}: {val_proc.stderr}"
                )
            else:
                assert val_proc.returncode != 0 and "Invalid Docker tag" in val_proc.stderr, (
                    f"Expected {job_id} rejection for {tag!r}, rc={val_proc.returncode}"
                )

    def assert_detect_and_docker_case(
        self,
        cwd_path: Path,
        out_file: Path,
        extra_env: dict[str, str],
        expected_ver: str,
        expected_tag: str,
        *,
        expect_valid: bool,
    ) -> str:
        proc = self.run_detect(cwd_path, out_file, extra_env)
        assert proc.returncode == 0, f"Workflow detect failed on {extra_env}: {proc.stderr}"
        kv = dict(
            ln.split("=", 1)
            for ln in out_file.read_text(encoding="utf-8").splitlines()
            if "=" in ln
        )
        assert kv.get("version") == expected_ver, (
            f"Detect {extra_env} version={kv.get('version')!r}, expected {expected_ver!r}"
        )
        assert kv.get("docker_tag") == expected_tag, (
            f"Detect {extra_env} docker_tag={kv.get('docker_tag')!r}, expected {expected_tag!r}"
        )
        self.assert_docker_tag_validation(kv["docker_tag"], expect_valid=expect_valid)
        return kv["docker_tag"]


def _dispatch_env(input_ver: str) -> dict[str, str]:
    return {
        "EVENT_NAME": "workflow_dispatch",
        "REF_TYPE": "branch",
        "REF_NAME": "develop",
        "INPUT_VERSION": input_ver,
    }


def _build_valid_workflow_matrix() -> list[tuple[dict[str, str], str, str]]:
    max_plus = "a" * 116
    heavy_pre = "1.2.3-rc_" + ("_" * 60)
    dispatch_cases = (
        ("v1.4.2-rc.1", "1.4.2-rc.1", "1.4.2-rc.1"),
        ("1.2.3.4", "1.2.3.4", "1.2.3.4"),
        ("v1.2.3+build.4", "1.2.3+build.4", "meta-1.2.3_pbuild.4"),
        ("v1.2.3-build.4", "1.2.3-build.4", "1.2.3-build.4"),
        ("1.2.3-rc+build.4", "1.2.3-rc+build.4", "meta-1.2.3-rc_pbuild.4"),
        ("1.2.3-rc-build.4", "1.2.3-rc-build.4", "1.2.3-rc-build.4"),
        ("1.2.3-rc_1", "1.2.3-rc_1", "1.2.3-rc_1"),
        ("1.2.3-rc_u1", "1.2.3-rc_u1", "1.2.3-rc_u1"),
        ("1.2.3-rc_pbuild.4", "1.2.3-rc_pbuild.4", "1.2.3-rc_pbuild.4"),
        ("1.2.3-rc_ubuild.4", "1.2.3-rc_ubuild.4", "1.2.3-rc_ubuild.4"),
        ("1.2.3.4-rc_1+build-5", "1.2.3.4-rc_1+build-5", "meta-1.2.3.4-rc_u1_pbuild-5"),
        ("1.2.3.4-rc_u1+build-5", "1.2.3.4-rc_u1+build-5", "meta-1.2.3.4-rc_uu1_pbuild-5"),
        (heavy_pre, heavy_pre, heavy_pre),
        (f"1.2.3+{max_plus}", f"1.2.3+{max_plus}", f"meta-1.2.3_p{max_plus}"),
    )
    matrix = [(_dispatch_env(inp), ver, tag) for inp, ver, tag in dispatch_cases]
    matrix.append(
        ({"EVENT_NAME": "push", "REF_TYPE": "tag", "REF_NAME": "v2.3.0"}, "2.3.0", "2.3.0")
    )
    return matrix


def _verify_valid_and_overlong_matrices(
    harness: WorkflowHarness, tmp_dir: Path, repo_ver: str
) -> None:
    repo_tag, repo_valid = _classify_repo_docker_tag(harness.wf_encode_docker_tag, repo_ver)
    repo_defaults = (
        ({"EVENT_NAME": "push", "REF_TYPE": "branch", "REF_NAME": "develop"}, repo_ver, repo_tag),
        (_dispatch_env(""), repo_ver, repo_tag),
    )
    observed: dict[str, str] = {}
    for idx, (env, exp_ver, exp_tag) in enumerate(repo_defaults):
        observed[exp_ver] = harness.assert_detect_and_docker_case(
            harness.repo_root,
            tmp_dir / f"gh_repo_out_{idx}.txt",
            env,
            exp_ver,
            exp_tag,
            expect_valid=repo_valid,
        )
    for idx, (env, exp_ver, exp_tag) in enumerate(_build_valid_workflow_matrix()):
        observed[exp_ver] = harness.assert_detect_and_docker_case(
            harness.repo_root,
            tmp_dir / f"gh_out_{idx}.txt",
            env,
            exp_ver,
            exp_tag,
            expect_valid=True,
        )
    assert len(observed) == len(set(observed.values())), (
        f"Distinct package versions produced colliding docker_tag values: {observed!r}"
    )

    overlong_cases = (
        ("1.2.3+" + ("a" * 117), "meta-1.2.3_p" + ("a" * 117)),
        ("1.2.3-rc." + ("a" * 120), "1.2.3-rc." + ("a" * 120)),
    )
    for idx, (ov_ver, ov_tag) in enumerate(overlong_cases):
        harness.assert_detect_and_docker_case(
            harness.repo_root,
            tmp_dir / f"gh_overlong_{idx}.txt",
            _dispatch_env(ov_ver),
            ov_ver,
            ov_tag,
            expect_valid=False,
        )


def _verify_overlong_and_invalid_repos(harness: WorkflowHarness, tmp_dir: Path) -> None:
    overlong_repo = tmp_dir / "overlong_repo"
    overlong_repo.mkdir()
    ov_ver = "1.2.3+" + ("a" * 117)
    (overlong_repo / "VERSION").write_text(f"{ov_ver}\n", encoding="utf-8", newline="\n")
    assert read_repo_version_file(overlong_repo) == ov_ver
    ov_tag, ov_valid = _classify_repo_docker_tag(harness.wf_encode_docker_tag, ov_ver)
    assert ov_tag == "meta-1.2.3_p" + ("a" * 117) and len(ov_tag) == 129 and not ov_valid

    repo_cases = (
        ({"EVENT_NAME": "push", "REF_TYPE": "branch", "REF_NAME": "develop"}, ov_ver, ov_tag, False),
        (_dispatch_env(""), ov_ver, ov_tag, False),
        (_dispatch_env("1.2.4"), "1.2.4", "1.2.4", True),
        ({"EVENT_NAME": "push", "REF_TYPE": "tag", "REF_NAME": "v1.2.4"}, "1.2.4", "1.2.4", True),
    )
    for idx, (env, exp_ver, exp_tag, exp_ok) in enumerate(repo_cases):
        harness.assert_detect_and_docker_case(
            overlong_repo,
            tmp_dir / f"gh_overlong_repo_{idx}.txt",
            env,
            exp_ver,
            exp_tag,
            expect_valid=exp_ok,
        )

    for bad_tag in ("", "-1.2.3", ".1.2.3", "1.2.3+build.4", "a" * 129):
        harness.assert_docker_tag_validation(bad_tag, expect_valid=False)

    invalid_envs = [
        _dispatch_env(bad)
        for bad in ("1.2.3; echo injected", "1.2.3$(id)", "1.2", "1.2.3.4.5", "1.2.3+")
    ]
    invalid_envs.append({"EVENT_NAME": "push", "REF_TYPE": "tag", "REF_NAME": 'v1.0.0"bad'})
    for idx, bad_env in enumerate(invalid_envs):
        out_file = tmp_dir / f"gh_bad_{idx}.txt"
        proc = harness.run_detect(harness.repo_root, out_file, bad_env)
        assert proc.returncode != 0 and "Invalid package version string" in proc.stderr
        assert not out_file.exists()

    bad_repo = tmp_dir / "bad_repo"
    bad_repo.mkdir()
    (bad_repo / "VERSION").write_text("0.1.0; id\n", encoding="utf-8", newline="\n")
    proc = harness.run_detect(
        bad_repo,
        tmp_dir / "gh_bad_repo.txt",
        {"EVENT_NAME": "push", "REF_TYPE": "branch", "REF_NAME": "develop"},
    )
    assert proc.returncode != 0 and "Invalid package version string:" in proc.stderr


def verify_source_and_packaging_definitions(repo_root: Path, repo_ver: str) -> None:
    verify_workspace_and_legal_compliance(repo_root, repo_ver)
    wf_txt = _verify_static_cmake_and_docker_defs(repo_root)
    _verify_run_interpolation_guard_self_tests()
    _assert_no_direct_version_interpolation_in_run_blocks(wf_txt)

    detect_script = _extract_workflow_detect_script(wf_txt)
    wf_encode_docker_tag = _extract_workflow_docker_tag_encoder(detect_script)
    _verify_docker_tag_collisions(wf_encode_docker_tag)

    harness = WorkflowHarness(
        repo_root=repo_root,
        detect_script=detect_script,
        wf_encode_docker_tag=wf_encode_docker_tag,
        docker_validate_scripts={
            job_id: _extract_workflow_docker_validate_script(wf_txt, job_id)
            for job_id in ("package-docker", "publish-docker")
        },
    )
    with tempfile.TemporaryDirectory(prefix="nsx_ver_wf_") as td:
        tmp_dir = Path(td)
        _verify_valid_and_overlong_matrices(harness, tmp_dir, repo_ver)
        _verify_overlong_and_invalid_repos(harness, tmp_dir)


def _read_cmake_cache_toolchain_args(build_dir: Path) -> list[str]:
    cache_file = build_dir / "CMakeCache.txt"
    if not cache_file.is_file():
        return ["-G", "Ninja"] if shutil.which("ninja") else []
    entries: dict[str, str] = {}
    for ln in cache_file.read_text(encoding="utf-8", errors="replace").splitlines():
        if not ln or ln.startswith(("#", "//")) or "=" not in ln:
            continue
        lhs, val = ln.split("=", 1)
        entries[lhs.split(":", 1)[0]] = val

    args: list[str] = []
    gen = entries.get("CMAKE_GENERATOR", "")
    if gen:
        args.extend(["-G", gen])
    elif shutil.which("ninja"):
        args.extend(["-G", "Ninja"])
    for key in ("CMAKE_MAKE_PROGRAM", "CMAKE_C_COMPILER", "CMAKE_CXX_COMPILER"):
        val = entries.get(key, "")
        if val:
            args.append(f"-D{key}={val}")
    return args


def _setup_version_probe_project(
    repo_root: Path, root: Path, cmake_exe: str, tc_args: list[str]
) -> tuple[Path, Path, Path]:
    src = root / "src"
    bld = root / "build"
    (src / "include" / "nsx").mkdir(parents=True)
    shutil.copy2(repo_root / "CMakeLists.txt", src / "CMakeLists.txt")
    shutil.copy2(repo_root / "VERSION", src / "VERSION")
    shutil.copy2(repo_root / "include" / "nsx" / "Version.h", src / "include" / "nsx" / "Version.h")
    shutil.copy2(
        repo_root / "include" / "nsx" / "Version.h.inc.in",
        src / "include" / "nsx" / "Version.h.inc.in",
    )
    probe_cpp = src / "probe.cpp"
    probe_cpp.write_text(
        '#include "nsx/Version.h"\n'
        "#include <iostream>\n"
        "int main() {\n"
        '  std::cout << "nsx-version-probe " << nsx::getNsxVersionString() << "\\n";\n'
        "  return 0;\n"
        "}\n",
        encoding="utf-8",
        newline="\n",
    )
    cfg_cmd = [
        cmake_exe,
        "-S",
        str(src),
        "-B",
        str(bld),
        *tc_args,
        "-DNSX_VERSION_CONFIGURE_TEST_ONLY=ON",
        f"-DNSX_VERSION_PROBE_SOURCE={probe_cpp.as_posix()}",
    ]
    cfg_res = subprocess.run(cfg_cmd, capture_output=True, text=True)
    assert cfg_res.returncode == 0, f"Probe CMake configure failed:\n{cfg_res.stderr}"
    bld_res = subprocess.run([cmake_exe, "--build", str(bld)], capture_output=True, text=True)
    assert bld_res.returncode == 0, f"Probe CMake build failed:\n{bld_res.stderr}"
    exe_name = "nsx-version-probe.exe" if os.name == "nt" else "nsx-version-probe"
    return src, bld, bld / exe_name


def _exercise_probe_overrides(
    cmake_exe: str, bld: Path, probe_exe: Path, bumped_ver: str
) -> None:
    for override_ver, expected_cmake_proj_ver in (
        ("1.2.3-rc.1", "1.2.3"),
        ("1.2.3.4", "1.2.3.4"),
        ("1.2.3+build.4", "1.2.3"),
    ):
        ov_cfg = subprocess.run(
            [cmake_exe, str(bld), f"-DNSX_PACKAGE_VERSION={override_ver}"],
            capture_output=True,
            text=True,
        )
        assert ov_cfg.returncode == 0, f"Override configure ({override_ver}) failed:\n{ov_cfg.stderr}"
        ov_bld = subprocess.run([cmake_exe, "--build", str(bld)], capture_output=True, text=True)
        assert ov_bld.returncode == 0, f"Override build ({override_ver}) failed:\n{ov_bld.stderr}"
        assert query_binary_version("nsx-version-probe", probe_exe) == override_ver
        ov_cache = (bld / "CMakeCache.txt").read_text(encoding="utf-8")
        assert f"CMAKE_PROJECT_VERSION:STATIC={expected_cmake_proj_ver}\n" in ov_cache

    clr_cfg = subprocess.run(
        [cmake_exe, str(bld), "-DNSX_PACKAGE_VERSION="], capture_output=True, text=True
    )
    assert clr_cfg.returncode == 0, f"Clear override configure failed:\n{clr_cfg.stderr}"
    clr_bld = subprocess.run([cmake_exe, "--build", str(bld)], capture_output=True, text=True)
    assert clr_bld.returncode == 0, f"Clear override build failed:\n{clr_bld.stderr}"
    assert query_binary_version("nsx-version-probe", probe_exe) == bumped_ver


def verify_version_bump_and_override_e2e(
    repo_root: Path, parent_build_dir: Path, initial_ver: str
) -> None:
    cmake_exe = shutil.which("cmake")
    assert cmake_exe is not None, "cmake executable not found in PATH"
    tc_args = _read_cmake_cache_toolchain_args(parent_build_dir)

    with tempfile.TemporaryDirectory(prefix="nsx_ver_bump_") as td:
        src, bld, probe_exe = _setup_version_probe_project(
            repo_root, Path(td), cmake_exe, tc_args
        )
        assert query_binary_version("nsx-version-probe", probe_exe) == initial_ver
        cache_txt = (bld / "CMakeCache.txt").read_text(encoding="utf-8")
        assert "NSX_PACKAGE_VERSION:STRING=\n" in cache_txt

        bumped_ver = "0.2.0" if initial_ver != "0.2.0" else "0.3.0"
        (src / "VERSION").write_text(f"{bumped_ver}\n", encoding="utf-8", newline="\n")
        assert read_repo_version_file(src) == bumped_ver

        rebuild_res = subprocess.run([cmake_exe, "--build", str(bld)], capture_output=True, text=True)
        assert rebuild_res.returncode == 0, f"Probe rebuild failed:\n{rebuild_res.stderr}"
        assert query_binary_version("nsx-version-probe", probe_exe) == bumped_ver
        gen_inc = (bld / "include" / "nsx" / "Version.h.inc").read_text(encoding="utf-8")
        assert f'#define NSX_VERSION_STRING "{bumped_ver}"' in gen_inc

        _exercise_probe_overrides(cmake_exe, bld, probe_exe, bumped_ver)

        multi_cfg_dir = bld / "Release"
        multi_cfg_dir.mkdir(exist_ok=True)
        multi_cfg_exe = multi_cfg_dir / probe_exe.name
        shutil.copy2(probe_exe, multi_cfg_exe)
        assert resolve_build_dir({"nsx-version-probe": multi_cfg_exe}, bld) == bld.resolve()
        assert resolve_build_dir({"nsx-version-probe": multi_cfg_exe}, None) == bld.resolve()


def query_binary_version(tool_label: str, exe_path: Path) -> str:
    assert exe_path.is_file(), f"Missing {tool_label} executable: {exe_path}"
    proc = subprocess.run([str(exe_path), "--version"], capture_output=True, text=True)
    assert proc.returncode == 0, (
        f"{tool_label} --version exited with {proc.returncode}: {proc.stderr}"
    )
    assert proc.stderr == "", (
        f"{tool_label} --version must not write to stderr, got: {proc.stderr!r}"
    )
    m = re.fullmatch(rf"{re.escape(tool_label)} (\S+)\n", proc.stdout)
    assert m is not None, (
        f"{tool_label} --version output {proc.stdout!r} did not match '{tool_label} <version>\\n'"
    )
    return m.group(1)


def resolve_build_dir(
    tested_bins: dict[str, Path], explicit_build_dir: Path | None
) -> Path:
    if explicit_build_dir is not None:
        return explicit_build_dir.resolve()
    first_exe = next(iter(tested_bins.values()))
    cand = first_exe.resolve().parent
    if not (cand / "include" / "nsx" / "Version.h.inc").is_file() and (
        cand.parent / "include" / "nsx" / "Version.h.inc"
    ).is_file():
        return cand.parent
    return cand


def _verify_safety_vcd_version(
    tested_bins: dict[str, Path], work: Path, expected_vcd_ver: str
) -> None:
    bad_nsx = work / "conflict.nsx"
    bad_nsx.write_text(
        "declare Conflict {\n"
        "    input c1, c2;\n"
        "    output y[4];\n"
        "}\n"
        "module Conflict {\n"
        "    if (c1) y = 4'd1;\n"
        "    if (c2) y = 4'd2;\n"
        "}\n",
        encoding="utf-8",
        newline="\n",
    )
    vcd_out = work / "cex.vcd"
    if "nsx" in tested_bins:
        cmd = [str(tested_bins["nsx"]), "verify", "--bound", "1", "--wave", str(vcd_out), str(bad_nsx)]
    elif "nsxc" in tested_bins:
        cmd = [str(tested_bins["nsxc"]), "--verify", "--bound", "1", "--wave", str(vcd_out), str(bad_nsx)]
    elif "nsx-frontend-standalone" in tested_bins:
        cmd = [
            str(tested_bins["nsx-frontend-standalone"]),
            "--verify",
            "--bound",
            "1",
            "--wave",
            str(vcd_out),
            str(bad_nsx),
        ]
    else:
        raise AssertionError(
            "Safety VCD version check requires nsx, nsxc, or nsx-frontend-standalone; "
            f"got {sorted(tested_bins)!r}"
        )
    v_proc = subprocess.run(cmd, cwd=work, capture_output=True, text=True)
    assert v_proc.returncode == 1 and vcd_out.is_file(), (
        f"Expected violation VCD from {cmd}: rc={v_proc.returncode} stderr={v_proc.stderr}"
    )
    vcd_txt = vcd_out.read_text(encoding="utf-8")
    assert expected_vcd_ver in vcd_txt, (
        f"Expected VCD version block {expected_vcd_ver!r} in generated verify VCD"
    )


def _verify_lec_vcd_version(
    nsx_bin: Path, work: Path, expected_vcd_ver: str
) -> None:
    a_nsx = work / "a.nsx"
    b_nsx = work / "b.nsx"
    a_nsx.write_text(
        "declare A { input x[4]; output y[4]; }\nmodule A { y = x + 4'd1; }\n",
        encoding="utf-8",
        newline="\n",
    )
    b_nsx.write_text(
        "declare B { input x[4]; output y[4]; }\nmodule B { y = x + 4'd2; }\n",
        encoding="utf-8",
        newline="\n",
    )
    lec_vcd = work / "lec_cex.vcd"
    cmd = [
        str(nsx_bin),
        "lec",
        "--bound",
        "1",
        "--wave",
        str(lec_vcd),
        str(a_nsx),
        str(b_nsx),
    ]
    lec_proc = subprocess.run(cmd, cwd=work, capture_output=True, text=True)
    assert lec_proc.returncode == 1 and lec_vcd.is_file(), (
        f"Expected counterexample VCD from {cmd}: rc={lec_proc.returncode} stderr={lec_proc.stderr}"
    )
    lec_vcd_txt = lec_vcd.read_text(encoding="utf-8")
    assert expected_vcd_ver in lec_vcd_txt, (
        f"Expected VCD version block {expected_vcd_ver!r} in generated LEC VCD"
    )


def verify_build_artifacts_and_vcd(
    tested_bins: dict[str, Path],
    expected_ver: str,
    explicit_build_dir: Path | None = None,
) -> Path:
    build_dir = resolve_build_dir(tested_bins, explicit_build_dir)

    gen_inc = build_dir / "include" / "nsx" / "Version.h.inc"
    assert gen_inc.is_file(), f"Expected generated Version.h.inc in build directory: {gen_inc}"
    inc_txt = gen_inc.read_text(encoding="utf-8")
    assert f'#define NSX_VERSION_STRING "{expected_ver}"' in inc_txt, (
        f"Generated {gen_inc} did not match {expected_ver!r}: {inc_txt!r}"
    )

    cpack_cfg = build_dir / "CPackConfig.cmake"
    if cpack_cfg.is_file():
        cpack_txt = cpack_cfg.read_text(encoding="utf-8")
        assert f'set(CPACK_PACKAGE_VERSION "{expected_ver}")' in cpack_txt, (
            f"CPackConfig.cmake CPACK_PACKAGE_VERSION did not match {expected_ver!r}"
        )

    expected_vcd_ver = f"$version\n   NSX Verify {expected_ver}\n$end\n"
    with tempfile.TemporaryDirectory(prefix="nsx_ver_vcd_") as td:
        work = Path(td)
        _verify_safety_vcd_version(tested_bins, work, expected_vcd_ver)
        if "nsx" in tested_bins:
            _verify_lec_vcd_version(tested_bins["nsx"], work, expected_vcd_ver)
    return build_dir


def _collect_tested_binaries(args: argparse.Namespace) -> dict[str, Path]:
    tested_bins: dict[str, Path] = {}
    if args.nsx is not None:
        tested_bins["nsx"] = args.nsx.resolve()
    if args.nsxc is not None:
        tested_bins["nsxc"] = args.nsxc.resolve()
    if args.nsxd is not None:
        tested_bins["nsxd"] = args.nsxd.resolve()
    if args.standalone is not None:
        st_resolved = args.standalone.resolve()
        if args.require_standalone or st_resolved.is_file():
            tested_bins["nsx-frontend-standalone"] = st_resolved
    assert tested_bins, "At least one compiled NSX binary must be supplied for E2E verification"
    return tested_bins


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--expected-version", default=None)
    ap.add_argument("--build-dir", type=Path, default=None)
    ap.add_argument("--nsx", type=Path, default=None)
    ap.add_argument("--nsxc", type=Path, default=None)
    ap.add_argument("--nsxd", type=Path, default=None)
    ap.add_argument("--standalone", type=Path, default=None)
    ap.add_argument("--require-standalone", action="store_true")
    args = ap.parse_args()

    repo_ver = read_repo_version_file(REPO_ROOT)
    verify_source_and_packaging_definitions(REPO_ROOT, repo_ver)

    expected_ver = (
        (args.expected_version or "").strip()
        or os.environ.get("NSX_EXPECTED_VERSION", "").strip()
        or repo_ver
    )
    tested_bins = _collect_tested_binaries(args)

    observed: dict[str, str] = {}
    for label, bin_path in tested_bins.items():
        ver = query_binary_version(label, bin_path)
        assert ver == expected_ver, f"{label} reported version {ver!r}, expected {expected_ver!r}"
        observed[label] = ver

    assert len(set(observed.values())) == 1, f"Mismatched binary versions: {observed}"
    build_dir = verify_build_artifacts_and_vcd(tested_bins, expected_ver, args.build_dir)
    verify_version_bump_and_override_e2e(REPO_ROOT, build_dir, repo_ver)

    summary = ", ".join(f"{k}={v}" for k, v in observed.items())
    print(f"[version-sync-e2e] OK ({summary})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
