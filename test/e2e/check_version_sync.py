#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""End-to-end binary and build/packaging version synchronization tests (#15)."""
from __future__ import annotations

import argparse
import ast
from collections.abc import Callable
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
DOCKER_TAG_RE = re.compile(r"^[0-9A-Za-z_][0-9A-Za-z_.-]{0,127}$")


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
        (
            i
            for i in range(step_idx + 1, len(wf_lines))
            if wf_lines[i].strip() == "run: |"
        ),
        -1,
    )
    assert run_idx >= 0, "Could not locate run: | block in detect step"
    script_lines: list[str] = []
    for ln in wf_lines[run_idx + 1 :]:
        if ln == "":
            script_lines.append("")
        elif ln.startswith("          "):
            script_lines.append(ln[10:])
        else:
            break
    detect_script = "\n".join(script_lines)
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


def _extract_workflow_docker_validate_script(wf_txt: str, job_id: str) -> str:
    wf_lines = wf_txt.splitlines()
    job_idx = next(
        (i for i, ln in enumerate(wf_lines) if ln == f"  {job_id}:"),
        -1,
    )
    assert job_idx >= 0, f"Could not locate job '{job_id}' in package-and-release.yml"
    job_lines: list[str] = []
    for ln in wf_lines[job_idx + 1 :]:
        if ln == "" or ln.startswith("    "):
            job_lines.append(ln)
        else:
            break
    steps_idx = next(
        (i for i, ln in enumerate(job_lines) if ln == "    steps:"),
        -1,
    )
    assert steps_idx >= 0, f"Could not locate steps: in job '{job_id}'"
    first_step_idx = next(
        (
            i
            for i in range(steps_idx + 1, len(job_lines))
            if job_lines[i].startswith("      - ")
        ),
        -1,
    )
    assert first_step_idx >= 0, f"Job '{job_id}' has no steps"
    assert job_lines[first_step_idx] == "      - name: Validate Docker tag", (
        f"First step of '{job_id}' must be 'Validate Docker tag', "
        f"got: {job_lines[first_step_idx]!r}"
    )
    step_lines: list[str] = []
    for ln in job_lines[first_step_idx + 1 :]:
        if ln.startswith("      - "):
            break
        step_lines.append(ln)
    assert "        shell: python" in step_lines, (
        f"'{job_id}' Validate Docker tag step must use 'shell: python'"
    )
    assert (
        "          NSX_DOCKER_TAG: ${{ needs.changes.outputs.docker_tag }}"
        in step_lines
    ), (
        f"'{job_id}' Validate Docker tag step must pass NSX_DOCKER_TAG via env"
    )
    run_idx = next(
        (i for i, ln in enumerate(step_lines) if ln == "        run: |"),
        -1,
    )
    assert run_idx >= 0, (
        f"Could not locate 'run: |' in '{job_id}' Validate Docker tag step"
    )
    script_lines: list[str] = []
    for ln in step_lines[run_idx + 1 :]:
        if ln == "":
            script_lines.append("")
        elif ln.startswith("          "):
            script_lines.append(ln[10:])
        else:
            break
    validate_script = "\n".join(script_lines)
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
            for tok in _FORBIDDEN_RUN_INTERPOLATION_TOKENS:
                assert tok not in inline, (
                    f"Direct version output interpolation ({tok}) in run line {idx + 1}: {lines[idx]}"
                )
        idx += 1
        while idx < len(lines):
            sub = lines[idx]
            if sub.strip() == "":
                idx += 1
                continue
            sub_indent = len(sub) - len(sub.lstrip(" \t"))
            if sub_indent <= key_indent:
                break
            for tok in _FORBIDDEN_RUN_INTERPOLATION_TOKENS:
                assert tok not in sub, (
                    f"Direct version output interpolation ({tok}) in run block line {idx + 1}: {sub}"
                )
            idx += 1


def _verify_run_interpolation_guard_self_tests() -> None:
    safe_snippet = (
        "jobs:\n"
        "  demo:\n"
        "    steps:\n"
        "      - run: echo \"${NSX_PKG_VERSION} ${NSX_DOCKER_TAG} ${INPUT_VERSION}\"\n"
        "        env:\n"
        "          NSX_PKG_VERSION: ${{ needs.changes.outputs.version }}\n"
        "          NSX_DOCKER_TAG: ${{ needs.changes.outputs.docker_tag }}\n"
        "          INPUT_VERSION: ${{ inputs.version }}\n"
        "      - run: |\n"
        "          echo \"${NSX_PKG_VERSION}\"\n"
        "          echo \"${NSX_DOCKER_TAG}\"\n"
        "        env:\n"
        "          NSX_PKG_VERSION: ${{ needs.changes.outputs.version }}\n"
        "          NSX_DOCKER_TAG: ${{ needs.changes.outputs.docker_tag }}\n"
        "          INPUT_VERSION: ${{ inputs.version }}\n"
        "      - \"run\": echo \"${NSX_PKG_VERSION}\"\n"
        "        env:\n"
        "          NSX_PKG_VERSION: ${{ needs.changes.outputs.version }}\n"
        "      - name: Safe single-quoted block run\n"
        "        'run': |\n"
        "          echo \"${NSX_DOCKER_TAG}\"\n"
        "        env:\n"
        "          NSX_DOCKER_TAG: ${{ needs.changes.outputs.docker_tag }}\n"
    )
    _assert_no_direct_version_interpolation_in_run_blocks(safe_snippet)

    for tok in _FORBIDDEN_RUN_INTERPOLATION_TOKENS:
        expr = "${{ " + tok + " }}"
        bad_snippets = (
            f"      - name: Inline plain run\n        run: echo \"{expr}\"\n",
            f"      - name: Block plain run\n        run: |\n          echo \"{expr}\"\n",
            f"      - run: echo \"{expr}\"\n",
            f"      - run: |\n          echo \"ok\"\n          echo \"{expr}\"\n",
            f"      - run: |\n         echo \"{expr}\"\n",
            f"      - run: echo \"ok\" &&\n          echo \"{expr}\"\n",
            f"      - name: Inline double-quoted run\n        \"run\": echo \"{expr}\"\n",
            f"      - name: Block double-quoted run\n        \"run\" : |\n          echo \"{expr}\"\n",
            f"      - name: Inline single-quoted run\n        'run': echo \"{expr}\"\n",
            f"      - name: Block single-quoted run\n        'run': |\n          echo \"{expr}\"\n",
            f"      - \"run\": echo \"{expr}\"\n",
            f"      - \"run\": |\n          echo \"{expr}\"\n",
            f"      - 'run': echo \"{expr}\"\n",
            f"      - 'run': |\n          echo \"ok\"\n          echo \"{expr}\"\n",
        )
        for bad_yaml in bad_snippets:
            caught = False
            try:
                _assert_no_direct_version_interpolation_in_run_blocks(bad_yaml)
            except AssertionError as exc:
                assert tok in str(exc), f"Expected {tok!r} in guard error, got: {exc}"
                caught = True
            assert caught, (
                f"Expected interpolation guard to reject {tok!r} in YAML snippet:\n{bad_yaml}"
            )


def verify_source_and_packaging_definitions(repo_root: Path, repo_ver: str) -> None:
    # 1. include/nsx/Version.h must not hardcode a duplicate NSX_VERSION_STRING literal
    ver_hdr = (repo_root / "include" / "nsx" / "Version.h").read_text(encoding="utf-8")
    assert re.search(r"#define\s+NSX_VERSION_STRING\b", ver_hdr) is None, (
        "include/nsx/Version.h must not hardcode a duplicate NSX_VERSION_STRING fallback literal"
    )
    assert '#include "nsx/Version.h.inc"' in ver_hdr
    assert "#error" in ver_hdr

    # 2. CMakeLists.txt must configure-depend on VERSION and keep cache default empty
    cmake_txt = (repo_root / "CMakeLists.txt").read_text(encoding="utf-8")
    assert '"${CMAKE_SOURCE_DIR}/VERSION"' in cmake_txt
    assert "CMAKE_CONFIGURE_DEPENDS" in cmake_txt
    assert 'set(NSX_PACKAGE_VERSION "" CACHE STRING' in cmake_txt
    assert "Version.h.inc.in" in cmake_txt
    assert "NSX_HAS_GENERATED_VERSION_INC=1" in cmake_txt
    assert re.search(r'set\((?:NSX_PACKAGE_VERSION|_nsx_num_ver)\s+"0\.1\.0"', cmake_txt) is None, (
        "CMakeLists.txt must not hardcode 0.1.0 instead of deriving from VERSION"
    )

    # 3. test/CMakeLists.txt must pass NSX_EXPECTED_VERSION to nsx_wasm_smoke_test in Emscripten CTest
    test_cmake_txt = (repo_root / "test" / "CMakeLists.txt").read_text(encoding="utf-8")
    assert 'ENVIRONMENT "NSX_EXPECTED_VERSION=${NSX_PACKAGE_VERSION}"' in test_cmake_txt, (
        "test/CMakeLists.txt must pass NSX_EXPECTED_VERSION=${NSX_PACKAGE_VERSION} to nsx_wasm_smoke_test"
    )

    # 4. cmake/NSXPackaging.cmake must bind CPack version and archive name to NSX_PACKAGE_VERSION
    pkg_cmake = (repo_root / "cmake" / "NSXPackaging.cmake").read_text(encoding="utf-8")
    assert 'set(CPACK_PACKAGE_VERSION "${NSX_PACKAGE_VERSION}")' in pkg_cmake
    assert 'set(CPACK_PACKAGE_FILE_NAME "nsx-${NSX_PACKAGE_VERSION}-' in pkg_cmake

    # 5. Dockerfile must default NSX_VERSION="" and resolve /src/VERSION when unset/empty
    dockerfile = (repo_root / "Dockerfile").read_text(encoding="utf-8")
    assert 'ARG NSX_VERSION=""' in dockerfile, "Dockerfile must define ARG NSX_VERSION=\"\""
    assert "/src/VERSION" in dockerfile, "Dockerfile must read /src/VERSION fallback"
    assert '-DNSX_PACKAGE_VERSION="${NSX_VER}"' in dockerfile

    # 6. .github/workflows/package-and-release.yml must watch VERSION, pass version via env, and validate format
    wf_path = repo_root / ".github" / "workflows" / "package-and-release.yml"
    wf_txt = wf_path.read_text(encoding="utf-8")
    assert "- 'VERSION'" in wf_txt, "package-and-release.yml push.paths must watch VERSION"
    assert '"VERSION"' in wf_txt, "package-and-release.yml EXACT_PATHS must include VERSION"
    assert "default: ''" in wf_txt, "workflow_dispatch inputs.version default must be empty string"
    assert 'Path("VERSION")' in wf_txt, "package-and-release.yml must read VERSION file"
    assert "NSX_PKG_VERSION: ${{ needs.changes.outputs.version }}" in wf_txt
    assert "docker_tag: ${{ steps.detect.outputs.docker_tag }}" in wf_txt
    assert "NSX_DOCKER_TAG: ${{ needs.changes.outputs.docker_tag }}" in wf_txt
    assert "tags: ${{ steps.meta.outputs.image }}:${{ needs.changes.outputs.docker_tag }}" in wf_txt
    assert "tags: ${{ steps.meta.outputs.image }}:${{ needs.changes.outputs.version }}" not in wf_txt
    assert wf_txt.count("${NSX_PKG_VERSION%%+*}") >= 2, (
        "package-and-release.yml must strip +build metadata before prerelease hyphen checks"
    )
    _verify_run_interpolation_guard_self_tests()
    _assert_no_direct_version_interpolation_in_run_blocks(wf_txt)

    detect_script = _extract_workflow_detect_script(wf_txt)
    wf_encode_docker_tag = _extract_workflow_docker_tag_encoder(detect_script)
    docker_validate_scripts = {
        job_id: _extract_workflow_docker_validate_script(wf_txt, job_id)
        for job_id in ("package-docker", "publish-docker")
    }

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
    collision_docker_tags = [wf_encode_docker_tag(v) for v in collision_inputs]
    assert collision_docker_tags == [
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
    ], f"Unexpected Docker tag encoding for collision inputs: {collision_docker_tags!r}"
    assert len(set(collision_docker_tags)) == len(collision_inputs), (
        f"Expected {len(collision_inputs)} distinct docker_tag outputs for {collision_inputs!r}, "
        f"got {collision_docker_tags!r}"
    )
    assert "latest" not in collision_docker_tags

    def _classify_repo_docker_tag(ver: str) -> tuple[str, bool]:
        expected_tag = (
            ver
            if "+" not in ver
            else "meta-" + ver.replace("_", "_u").replace("+", "_p")
        )
        assert wf_encode_docker_tag(ver) == expected_tag
        is_docker_valid = (
            len(expected_tag) <= 128
            and DOCKER_TAG_RE.fullmatch(expected_tag) is not None
        )
        return expected_tag, is_docker_valid

    expected_repo_docker_tag, repo_docker_valid = _classify_repo_docker_tag(repo_ver)
    max_valid_plus_suffix = "a" * 116
    underscore_heavy_prerelease = "1.2.3-rc_" + ("_" * 60)
    repo_default_matrix = [
        (
            {"EVENT_NAME": "push", "REF_TYPE": "branch", "REF_NAME": "develop"},
            repo_ver,
            expected_repo_docker_tag,
        ),
        (
            {
                "EVENT_NAME": "workflow_dispatch",
                "REF_TYPE": "branch",
                "REF_NAME": "develop",
                "INPUT_VERSION": "",
            },
            repo_ver,
            expected_repo_docker_tag,
        ),
    ]
    valid_matrix = [
        (
            {
                "EVENT_NAME": "workflow_dispatch",
                "REF_TYPE": "branch",
                "REF_NAME": "develop",
                "INPUT_VERSION": "v1.4.2-rc.1",
            },
            "1.4.2-rc.1",
            "1.4.2-rc.1",
        ),
        (
            {
                "EVENT_NAME": "workflow_dispatch",
                "REF_TYPE": "branch",
                "REF_NAME": "develop",
                "INPUT_VERSION": "1.2.3.4",
            },
            "1.2.3.4",
            "1.2.3.4",
        ),
        (
            {
                "EVENT_NAME": "workflow_dispatch",
                "REF_TYPE": "branch",
                "REF_NAME": "develop",
                "INPUT_VERSION": "v1.2.3+build.4",
            },
            "1.2.3+build.4",
            "meta-1.2.3_pbuild.4",
        ),
        (
            {
                "EVENT_NAME": "workflow_dispatch",
                "REF_TYPE": "branch",
                "REF_NAME": "develop",
                "INPUT_VERSION": "v1.2.3-build.4",
            },
            "1.2.3-build.4",
            "1.2.3-build.4",
        ),
        (
            {
                "EVENT_NAME": "workflow_dispatch",
                "REF_TYPE": "branch",
                "REF_NAME": "develop",
                "INPUT_VERSION": "1.2.3-rc+build.4",
            },
            "1.2.3-rc+build.4",
            "meta-1.2.3-rc_pbuild.4",
        ),
        (
            {
                "EVENT_NAME": "workflow_dispatch",
                "REF_TYPE": "branch",
                "REF_NAME": "develop",
                "INPUT_VERSION": "1.2.3-rc-build.4",
            },
            "1.2.3-rc-build.4",
            "1.2.3-rc-build.4",
        ),
        (
            {
                "EVENT_NAME": "workflow_dispatch",
                "REF_TYPE": "branch",
                "REF_NAME": "develop",
                "INPUT_VERSION": "1.2.3-rc_1",
            },
            "1.2.3-rc_1",
            "1.2.3-rc_1",
        ),
        (
            {
                "EVENT_NAME": "workflow_dispatch",
                "REF_TYPE": "branch",
                "REF_NAME": "develop",
                "INPUT_VERSION": "1.2.3-rc_u1",
            },
            "1.2.3-rc_u1",
            "1.2.3-rc_u1",
        ),
        (
            {
                "EVENT_NAME": "workflow_dispatch",
                "REF_TYPE": "branch",
                "REF_NAME": "develop",
                "INPUT_VERSION": "1.2.3-rc_pbuild.4",
            },
            "1.2.3-rc_pbuild.4",
            "1.2.3-rc_pbuild.4",
        ),
        (
            {
                "EVENT_NAME": "workflow_dispatch",
                "REF_TYPE": "branch",
                "REF_NAME": "develop",
                "INPUT_VERSION": "1.2.3-rc_ubuild.4",
            },
            "1.2.3-rc_ubuild.4",
            "1.2.3-rc_ubuild.4",
        ),
        (
            {
                "EVENT_NAME": "workflow_dispatch",
                "REF_TYPE": "branch",
                "REF_NAME": "develop",
                "INPUT_VERSION": "1.2.3.4-rc_1+build-5",
            },
            "1.2.3.4-rc_1+build-5",
            "meta-1.2.3.4-rc_u1_pbuild-5",
        ),
        (
            {
                "EVENT_NAME": "workflow_dispatch",
                "REF_TYPE": "branch",
                "REF_NAME": "develop",
                "INPUT_VERSION": "1.2.3.4-rc_u1+build-5",
            },
            "1.2.3.4-rc_u1+build-5",
            "meta-1.2.3.4-rc_uu1_pbuild-5",
        ),
        (
            {
                "EVENT_NAME": "workflow_dispatch",
                "REF_TYPE": "branch",
                "REF_NAME": "develop",
                "INPUT_VERSION": underscore_heavy_prerelease,
            },
            underscore_heavy_prerelease,
            underscore_heavy_prerelease,
        ),
        (
            {
                "EVENT_NAME": "workflow_dispatch",
                "REF_TYPE": "branch",
                "REF_NAME": "develop",
                "INPUT_VERSION": f"1.2.3+{max_valid_plus_suffix}",
            },
            f"1.2.3+{max_valid_plus_suffix}",
            f"meta-1.2.3_p{max_valid_plus_suffix}",
        ),
        (
            {"EVENT_NAME": "push", "REF_TYPE": "tag", "REF_NAME": "v2.3.0"},
            "2.3.0",
            "2.3.0",
        ),
    ]
    # Valid SAFE_VERSION_RE versions whose Docker tag exceeds 128 chars must pass
    # the shared changes job (so native Linux/macOS/Windows jobs proceed) and fail
    # only in the Docker jobs' Validate Docker tag step.
    overlong_docker_only_matrix = [
        (
            {
                "EVENT_NAME": "workflow_dispatch",
                "REF_TYPE": "branch",
                "REF_NAME": "develop",
                "INPUT_VERSION": "1.2.3+" + ("a" * 117),
            },
            "1.2.3+" + ("a" * 117),
            "meta-1.2.3_p" + ("a" * 117),
        ),
        (
            {
                "EVENT_NAME": "workflow_dispatch",
                "REF_TYPE": "branch",
                "REF_NAME": "develop",
                "INPUT_VERSION": "1.2.3-rc." + ("a" * 120),
            },
            "1.2.3-rc." + ("a" * 120),
            "1.2.3-rc." + ("a" * 120),
        ),
    ]
    invalid_matrix = [
        {
            "EVENT_NAME": "workflow_dispatch",
            "REF_TYPE": "branch",
            "REF_NAME": "develop",
            "INPUT_VERSION": "1.2.3; echo injected",
        },
        {
            "EVENT_NAME": "workflow_dispatch",
            "REF_TYPE": "branch",
            "REF_NAME": "develop",
            "INPUT_VERSION": "1.2.3$(id)",
        },
        {
            "EVENT_NAME": "workflow_dispatch",
            "REF_TYPE": "branch",
            "REF_NAME": "develop",
            "INPUT_VERSION": "1.2",
        },
        {
            "EVENT_NAME": "workflow_dispatch",
            "REF_TYPE": "branch",
            "REF_NAME": "develop",
            "INPUT_VERSION": "1.2.3.4.5",
        },
        {
            "EVENT_NAME": "workflow_dispatch",
            "REF_TYPE": "branch",
            "REF_NAME": "develop",
            "INPUT_VERSION": "1.2.3+",
        },
        {
            "EVENT_NAME": "push",
            "REF_TYPE": "tag",
            "REF_NAME": 'v1.0.0"bad',
        },
    ]

    def _run_detect(
        cwd_path: Path,
        out_path: Path,
        extra_env: dict[str, str],
    ) -> subprocess.CompletedProcess[str]:
        env = os.environ.copy()
        for k in ("EVENT_NAME", "PR_NUMBER", "REF_TYPE", "REF_NAME", "INPUT_VERSION"):
            env.pop(k, None)
        env.update(extra_env)
        env["GITHUB_OUTPUT"] = str(out_path)
        return subprocess.run(
            [sys.executable, "-c", detect_script],
            cwd=cwd_path,
            env=env,
            capture_output=True,
            text=True,
        )

    def _assert_docker_tag_validation(tag: str, *, expect_valid: bool) -> None:
        for job_id, val_script in docker_validate_scripts.items():
            val_env = os.environ.copy()
            val_env["NSX_DOCKER_TAG"] = tag
            val_proc = subprocess.run(
                [sys.executable, "-c", val_script],
                cwd=repo_root,
                env=val_env,
                capture_output=True,
                text=True,
            )
            if expect_valid:
                assert val_proc.returncode == 0, (
                    f"{job_id} Validate Docker tag rejected valid tag "
                    f"{tag!r}: {val_proc.stderr}"
                )
            else:
                assert val_proc.returncode != 0 and "Invalid Docker tag" in val_proc.stderr, (
                    f"Expected {job_id} Validate Docker tag to reject {tag!r}, "
                    f"got rc={val_proc.returncode} stderr={val_proc.stderr!r}"
                )

    def _assert_detect_and_docker_case(
        cwd_path: Path,
        out_file: Path,
        extra_env: dict[str, str],
        expected_out_ver: str,
        expected_docker_tag: str,
        *,
        expect_valid: bool,
    ) -> str:
        proc = _run_detect(cwd_path, out_file, extra_env)
        assert proc.returncode == 0, f"Workflow detect failed on {extra_env}: {proc.stderr}"
        kv = dict(
            ln.split("=", 1)
            for ln in out_file.read_text(encoding="utf-8").splitlines()
            if "=" in ln
        )
        assert kv.get("version") == expected_out_ver, (
            f"Workflow detect {extra_env} produced version={kv.get('version')!r}, "
            f"expected {expected_out_ver!r}"
        )
        assert kv.get("docker_tag") == expected_docker_tag, (
            f"Workflow detect {extra_env} produced docker_tag={kv.get('docker_tag')!r}, "
            f"expected {expected_docker_tag!r}"
        )
        _assert_docker_tag_validation(kv["docker_tag"], expect_valid=expect_valid)
        return kv["docker_tag"]

    with tempfile.TemporaryDirectory(prefix="nsx_ver_wf_") as td:
        tmp_dir = Path(td)
        observed_ver_to_tag: dict[str, str] = {}
        for idx, (extra_env, expected_out_ver, expected_docker_tag) in enumerate(
            repo_default_matrix
        ):
            observed_ver_to_tag[expected_out_ver] = _assert_detect_and_docker_case(
                repo_root,
                tmp_dir / f"gh_repo_out_{idx}.txt",
                extra_env,
                expected_out_ver,
                expected_docker_tag,
                expect_valid=repo_docker_valid,
            )

        for idx, (extra_env, expected_out_ver, expected_docker_tag) in enumerate(valid_matrix):
            observed_ver_to_tag[expected_out_ver] = _assert_detect_and_docker_case(
                repo_root,
                tmp_dir / f"gh_out_{idx}.txt",
                extra_env,
                expected_out_ver,
                expected_docker_tag,
                expect_valid=True,
            )

        assert len(observed_ver_to_tag) == len(set(observed_ver_to_tag.values())), (
            f"Distinct package versions produced colliding docker_tag values: {observed_ver_to_tag!r}"
        )

        for idx, (extra_env, expected_out_ver, expected_docker_tag) in enumerate(
            overlong_docker_only_matrix
        ):
            _assert_detect_and_docker_case(
                repo_root,
                tmp_dir / f"gh_overlong_{idx}.txt",
                extra_env,
                expected_out_ver,
                expected_docker_tag,
                expect_valid=False,
            )

        # Verify a checked-out VERSION that passes SAFE_VERSION_RE but encodes to a
        # 129-char Docker tag: branch and empty-dispatch detect succeed while Docker
        # validation rejects the oversized tag, and short manual override / release
        # tag runs pass both detect and Docker validation.
        overlong_repo = tmp_dir / "overlong_repo"
        overlong_repo.mkdir()
        overlong_repo_ver = "1.2.3+" + ("a" * 117)
        (overlong_repo / "VERSION").write_text(
            f"{overlong_repo_ver}\n", encoding="utf-8", newline="\n"
        )
        assert read_repo_version_file(overlong_repo) == overlong_repo_ver
        overlong_repo_tag, overlong_repo_docker_valid = _classify_repo_docker_tag(
            overlong_repo_ver
        )
        assert overlong_repo_tag == "meta-1.2.3_p" + ("a" * 117)
        assert len(overlong_repo_tag) == 129
        assert not overlong_repo_docker_valid
        overlong_repo_cases = (
            (
                {"EVENT_NAME": "push", "REF_TYPE": "branch", "REF_NAME": "develop"},
                overlong_repo_ver,
                overlong_repo_tag,
                overlong_repo_docker_valid,
            ),
            (
                {
                    "EVENT_NAME": "workflow_dispatch",
                    "REF_TYPE": "branch",
                    "REF_NAME": "develop",
                    "INPUT_VERSION": "",
                },
                overlong_repo_ver,
                overlong_repo_tag,
                overlong_repo_docker_valid,
            ),
            (
                {
                    "EVENT_NAME": "workflow_dispatch",
                    "REF_TYPE": "branch",
                    "REF_NAME": "develop",
                    "INPUT_VERSION": "1.2.4",
                },
                "1.2.4",
                "1.2.4",
                True,
            ),
            (
                {"EVENT_NAME": "push", "REF_TYPE": "tag", "REF_NAME": "v1.2.4"},
                "1.2.4",
                "1.2.4",
                True,
            ),
        )
        for idx, (
            extra_env,
            expected_out_ver,
            expected_docker_tag,
            expect_docker_ok,
        ) in enumerate(overlong_repo_cases):
            _assert_detect_and_docker_case(
                overlong_repo,
                tmp_dir / f"gh_overlong_repo_{idx}.txt",
                extra_env,
                expected_out_ver,
                expected_docker_tag,
                expect_valid=expect_docker_ok,
            )

        for bad_docker_tag in ("", "-1.2.3", ".1.2.3", "1.2.3+build.4", "a" * 129):
            _assert_docker_tag_validation(bad_docker_tag, expect_valid=False)

        for idx, bad_env in enumerate(invalid_matrix):
            out_file = tmp_dir / f"gh_bad_{idx}.txt"
            proc = _run_detect(repo_root, out_file, bad_env)
            assert proc.returncode != 0, f"Expected workflow detect to reject {bad_env}"
            assert "Invalid package version string" in proc.stderr, (
                f"Expected invalid version error on {bad_env}, got: {proc.stderr!r}"
            )
            assert not out_file.exists(), f"Malformed version must not emit GITHUB_OUTPUT: {bad_env}"

        # Also verify malformed VERSION file itself is rejected by detect
        bad_repo = tmp_dir / "bad_repo"
        bad_repo.mkdir()
        (bad_repo / "VERSION").write_text("0.1.0; id\n", encoding="utf-8", newline="\n")
        bad_repo_out = tmp_dir / "gh_bad_repo.txt"
        proc = _run_detect(
            bad_repo,
            bad_repo_out,
            {"EVENT_NAME": "push", "REF_TYPE": "branch", "REF_NAME": "develop"},
        )
        assert proc.returncode != 0 and "Invalid package version string:" in proc.stderr, (
            f"Expected malformed VERSION file rejection, got rc={proc.returncode} stderr={proc.stderr!r}"
        )


def _read_cmake_cache_toolchain_args(build_dir: Path) -> list[str]:
    cache_file = build_dir / "CMakeCache.txt"
    if not cache_file.is_file():
        return ["-G", "Ninja"] if shutil.which("ninja") else []
    entries: dict[str, str] = {}
    for ln in cache_file.read_text(encoding="utf-8", errors="replace").splitlines():
        if not ln or ln.startswith(("#", "//")) or "=" not in ln:
            continue
        lhs, val = ln.split("=", 1)
        key = lhs.split(":", 1)[0]
        entries[key] = val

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


def verify_version_bump_and_override_e2e(
    repo_root: Path,
    parent_build_dir: Path,
    initial_ver: str,
) -> None:
    cmake_exe = shutil.which("cmake")
    assert cmake_exe is not None, "cmake executable not found in PATH"
    tc_args = _read_cmake_cache_toolchain_args(parent_build_dir)

    with tempfile.TemporaryDirectory(prefix="nsx_ver_bump_") as td:
        root = Path(td)
        src = root / "src"
        bld = root / "build"
        (src / "include" / "nsx").mkdir(parents=True)
        shutil.copy2(repo_root / "CMakeLists.txt", src / "CMakeLists.txt")
        shutil.copy2(repo_root / "VERSION", src / "VERSION")
        shutil.copy2(
            repo_root / "include" / "nsx" / "Version.h",
            src / "include" / "nsx" / "Version.h",
        )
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
        probe_exe = bld / exe_name
        assert query_binary_version("nsx-version-probe", probe_exe) == initial_ver

        cache_txt = (bld / "CMakeCache.txt").read_text(encoding="utf-8")
        assert "NSX_PACKAGE_VERSION:STRING=\n" in cache_txt, (
            "Default CMakeCache.txt entry for NSX_PACKAGE_VERSION must remain empty"
        )

        # Bump ONLY VERSION on the reused build directory (no Version.h edit, no manual reconfigure)
        bumped_ver = "0.2.0" if initial_ver != "0.2.0" else "0.3.0"
        (src / "VERSION").write_text(f"{bumped_ver}\n", encoding="utf-8", newline="\n")
        assert read_repo_version_file(src) == bumped_ver

        rebuild_res = subprocess.run([cmake_exe, "--build", str(bld)], capture_output=True, text=True)
        assert rebuild_res.returncode == 0, (
            f"Probe rebuild after VERSION-only bump failed:\n{rebuild_res.stderr}"
        )
        assert query_binary_version("nsx-version-probe", probe_exe) == bumped_ver
        gen_inc = (bld / "include" / "nsx" / "Version.h.inc").read_text(encoding="utf-8")
        assert f'#define NSX_VERSION_STRING "{bumped_ver}"' in gen_inc

        # Explicit overrides covering prerelease, 4-part numeric X.Y.Z.W, and +build metadata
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
            assert ov_cfg.returncode == 0, (
                f"Override configure ({override_ver}) failed:\n{ov_cfg.stderr}"
            )
            ov_bld = subprocess.run(
                [cmake_exe, "--build", str(bld)],
                capture_output=True,
                text=True,
            )
            assert ov_bld.returncode == 0, (
                f"Override build ({override_ver}) failed:\n{ov_bld.stderr}"
            )
            assert query_binary_version("nsx-version-probe", probe_exe) == override_ver
            ov_cache = (bld / "CMakeCache.txt").read_text(encoding="utf-8")
            assert f"CMAKE_PROJECT_VERSION:STATIC={expected_cmake_proj_ver}\n" in ov_cache, (
                f"Expected CMAKE_PROJECT_VERSION={expected_cmake_proj_ver} for {override_ver}"
            )

        # Clearing -DNSX_PACKAGE_VERSION= restores the bumped VERSION file value
        clr_cfg = subprocess.run(
            [cmake_exe, str(bld), "-DNSX_PACKAGE_VERSION="],
            capture_output=True,
            text=True,
        )
        assert clr_cfg.returncode == 0, f"Clear override configure failed:\n{clr_cfg.stderr}"
        clr_bld = subprocess.run([cmake_exe, "--build", str(bld)], capture_output=True, text=True)
        assert clr_bld.returncode == 0, f"Clear override build failed:\n{clr_bld.stderr}"
        assert query_binary_version("nsx-version-probe", probe_exe) == bumped_ver

        # Multi-config layout check (<build>/Release/<exe>): both explicit --build-dir and parent.parent fallback
        multi_cfg_dir = bld / "Release"
        multi_cfg_dir.mkdir(exist_ok=True)
        multi_cfg_exe = multi_cfg_dir / exe_name
        shutil.copy2(probe_exe, multi_cfg_exe)
        assert resolve_build_dir({"nsx-version-probe": multi_cfg_exe}, bld) == bld.resolve()
        assert resolve_build_dir({"nsx-version-probe": multi_cfg_exe}, None) == bld.resolve()


def query_binary_version(tool_label: str, exe_path: Path) -> str:
    assert exe_path.is_file(), f"Missing {tool_label} executable: {exe_path}"
    proc = subprocess.run(
        [str(exe_path), "--version"],
        capture_output=True,
        text=True,
    )
    assert proc.returncode == 0, (
        f"{tool_label} --version exited with {proc.returncode}: {proc.stderr}"
    )
    assert proc.stderr == "", (
        f"{tool_label} --version must not write to stderr, got: {proc.stderr!r}"
    )
    m = re.fullmatch(rf"{re.escape(tool_label)} (\S+)\n", proc.stdout)
    assert m is not None, (
        f"{tool_label} --version output {proc.stdout!r} did not match "
        f"'{tool_label} <version>\\n'"
    )
    return m.group(1)


def resolve_build_dir(
    tested_bins: dict[str, Path],
    explicit_build_dir: Path | None,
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

    # E2E VCD counterexample header check against an actual compiled binary
    with tempfile.TemporaryDirectory(prefix="nsx_ver_vcd_") as td:
        work = Path(td)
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
        else:
            cmd = [
                str(tested_bins["nsx-frontend-standalone"]),
                "--verify",
                "--bound",
                "1",
                "--wave",
                str(vcd_out),
                str(bad_nsx),
            ]
        v_proc = subprocess.run(cmd, cwd=work, capture_output=True, text=True)
        assert v_proc.returncode == 1 and vcd_out.is_file(), (
            f"Expected violation VCD from {cmd}: rc={v_proc.returncode} stderr={v_proc.stderr}"
        )
        vcd_txt = vcd_out.read_text(encoding="utf-8")
        expected_vcd_ver = f"$version\n   NSX Verify {expected_ver}\n$end\n"
        assert expected_vcd_ver in vcd_txt, (
            f"Expected VCD version block {expected_vcd_ver!r} in generated VCD"
        )
    return build_dir


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--expected-version", default=None)
    ap.add_argument("--build-dir", type=Path, default=None)
    ap.add_argument("--nsx", type=Path, default=None)
    ap.add_argument("--nsxc", type=Path, default=None)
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

    tested_bins: dict[str, Path] = {}
    if args.nsx is not None:
        tested_bins["nsx"] = args.nsx.resolve()
    if args.nsxc is not None:
        tested_bins["nsxc"] = args.nsxc.resolve()
    if args.standalone is not None:
        st_resolved = args.standalone.resolve()
        if args.require_standalone or st_resolved.is_file():
            tested_bins["nsx-frontend-standalone"] = st_resolved

    assert tested_bins, "At least one compiled NSX binary must be supplied for E2E verification"

    observed: dict[str, str] = {}
    for label, bin_path in tested_bins.items():
        ver = query_binary_version(label, bin_path)
        assert ver == expected_ver, (
            f"{label} reported version {ver!r}, expected {expected_ver!r}"
        )
        observed[label] = ver

    assert len(set(observed.values())) == 1, f"Mismatched binary versions: {observed}"
    build_dir = verify_build_artifacts_and_vcd(tested_bins, expected_ver, args.build_dir)
    verify_version_bump_and_override_e2e(REPO_ROOT, build_dir, repo_ver)

    summary = ", ".join(f"{k}={v}" for k, v in observed.items())
    print(f"[version-sync-e2e] OK ({summary})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
