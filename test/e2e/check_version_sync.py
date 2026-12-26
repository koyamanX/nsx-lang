#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""End-to-end binary and build/packaging version synchronization tests (#15)."""
from __future__ import annotations

import argparse
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile


REPO_ROOT = Path(__file__).resolve().parents[2]
SEMVER_TOKEN_RE = re.compile(
    r"^[0-9]+\.[0-9]+\.[0-9]+(?:-[0-9A-Za-z.-]+)?(?:\+[0-9A-Za-z.-]+)?$"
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
        f"VERSION '{ver}' must be a valid semantic version string"
    )
    return ver


def verify_source_and_packaging_definitions(repo_root: Path, repo_ver: str) -> None:
    # 1. include/nsx/Version.h fallback literal must match VERSION
    ver_hdr = (repo_root / "include" / "nsx" / "Version.h").read_text(encoding="utf-8")
    m_hdr = re.search(r'#define\s+NSX_VERSION_STRING\s+"([^"]+)"', ver_hdr)
    assert m_hdr is not None, "include/nsx/Version.h missing fallback NSX_VERSION_STRING"
    assert m_hdr.group(1) == repo_ver, (
        f"Version.h fallback ({m_hdr.group(1)!r}) != VERSION ({repo_ver!r})"
    )

    # 2. CMakeLists.txt must configure-depend on VERSION and derive default NSX_PACKAGE_VERSION
    cmake_txt = (repo_root / "CMakeLists.txt").read_text(encoding="utf-8")
    assert '"${CMAKE_SOURCE_DIR}/VERSION"' in cmake_txt
    assert "CMAKE_CONFIGURE_DEPENDS" in cmake_txt
    assert 'set(NSX_PACKAGE_VERSION "" CACHE STRING' in cmake_txt
    assert "Version.h.inc.in" in cmake_txt
    assert "NSX_HAS_GENERATED_VERSION_INC=1" in cmake_txt
    assert 'set(NSX_PACKAGE_VERSION "0.1.0"' not in cmake_txt, (
        "CMakeLists.txt must not hardcode NSX_PACKAGE_VERSION default instead of VERSION"
    )

    # 3. cmake/NSXPackaging.cmake must bind CPack version and archive name to NSX_PACKAGE_VERSION
    pkg_cmake = (repo_root / "cmake" / "NSXPackaging.cmake").read_text(encoding="utf-8")
    assert 'set(CPACK_PACKAGE_VERSION "${NSX_PACKAGE_VERSION}")' in pkg_cmake
    assert 'set(CPACK_PACKAGE_FILE_NAME "nsx-${NSX_PACKAGE_VERSION}-' in pkg_cmake

    # 4. Dockerfile must default NSX_VERSION="" and resolve /src/VERSION when unset/empty
    dockerfile = (repo_root / "Dockerfile").read_text(encoding="utf-8")
    assert 'ARG NSX_VERSION=""' in dockerfile, "Dockerfile must define ARG NSX_VERSION=\"\""
    assert "/src/VERSION" in dockerfile, "Dockerfile must read /src/VERSION fallback"
    assert '-DNSX_PACKAGE_VERSION="${NSX_VER}"' in dockerfile

    # 5. .github/workflows/package-and-release.yml must watch VERSION and execute fallback cleanly
    wf_path = repo_root / ".github" / "workflows" / "package-and-release.yml"
    wf_txt = wf_path.read_text(encoding="utf-8")
    assert "- 'VERSION'" in wf_txt, "package-and-release.yml push.paths must watch VERSION"
    assert '"VERSION"' in wf_txt, "package-and-release.yml EXACT_PATHS must include VERSION"
    assert "default: ''" in wf_txt, "workflow_dispatch inputs.version default must be empty string"
    assert 'Path("VERSION")' in wf_txt, "package-and-release.yml must read VERSION file"

    # Extract and execute the actual Python `detect` script from package-and-release.yml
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

    matrix = [
        ({"EVENT_NAME": "push", "REF_TYPE": "branch", "REF_NAME": "develop"}, repo_ver),
        (
            {
                "EVENT_NAME": "workflow_dispatch",
                "REF_TYPE": "branch",
                "REF_NAME": "develop",
                "INPUT_VERSION": "",
            },
            repo_ver,
        ),
        (
            {
                "EVENT_NAME": "workflow_dispatch",
                "REF_TYPE": "branch",
                "REF_NAME": "develop",
                "INPUT_VERSION": "v1.4.2-rc.1",
            },
            "1.4.2-rc.1",
        ),
        ({"EVENT_NAME": "push", "REF_TYPE": "tag", "REF_NAME": "v2.3.0"}, "2.3.0"),
    ]
    with tempfile.TemporaryDirectory(prefix="nsx_ver_wf_") as td:
        tmp_dir = Path(td)
        for idx, (extra_env, expected_out_ver) in enumerate(matrix):
            out_file = tmp_dir / f"gh_out_{idx}.txt"
            env = os.environ.copy()
            for k in ("EVENT_NAME", "PR_NUMBER", "REF_TYPE", "REF_NAME", "INPUT_VERSION"):
                env.pop(k, None)
            env.update(extra_env)
            env["GITHUB_OUTPUT"] = str(out_file)
            proc = subprocess.run(
                [sys.executable, "-c", detect_script],
                cwd=repo_root,
                env=env,
                capture_output=True,
                text=True,
            )
            assert proc.returncode == 0, f"Workflow detect failed on {extra_env}: {proc.stderr}"
            kv = dict(
                ln.split("=", 1)
                for ln in out_file.read_text(encoding="utf-8").splitlines()
                if "=" in ln
            )
            assert kv.get("version") == expected_out_ver, (
                f"Workflow detect {extra_env} produced {kv.get('version')!r}, "
                f"expected {expected_out_ver!r}"
            )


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


def verify_build_artifacts_and_vcd(
    tested_bins: dict[str, Path],
    expected_ver: str,
) -> None:
    first_exe = next(iter(tested_bins.values()))
    build_dir = first_exe.resolve().parent

    gen_inc = build_dir / "include" / "nsx" / "Version.h.inc"
    if gen_inc.is_file():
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


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--expected-version", default=None)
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
    verify_build_artifacts_and_vcd(tested_bins, expected_ver)

    summary = ", ".join(f"{k}={v}" for k, v in observed.items())
    print(f"[version-sync-e2e] OK ({summary})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
