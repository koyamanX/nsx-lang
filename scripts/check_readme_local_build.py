# SPDX-License-Identifier: Apache-2.0
"""Verify BUILD.md and README.md local build guides stay synchronized with CI and repository configs.

Also extracts documented Ubuntu apt-get package lists and CIRCT SDK metadata from
BUILD.md (and verifies README.md's Linux build block matches BUILD.md) so
`.github/workflows/local-build.yml` exercises the exact packages and download
hashes documented for zero-dependency developer setups.
"""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import re
import shlex
import sys


REPO_ROOT = Path(__file__).resolve().parent.parent
CHECKSUM_LINE_RE = re.compile(
    r'^echo "[0-9a-f]{64}  (/tmp/[A-Za-z0-9._-]+)" \| (?:sha256sum|shasum -a 256) -c - && \\$'
)


def _read_repo_text(rel_path: str) -> str:
    return (REPO_ROOT / rel_path).read_text(encoding="utf-8")


def _require_match(pattern: str, text: str, label: str, flags: int = 0) -> re.Match[str]:
    match = re.search(pattern, text, flags)
    if match is None:
        raise ValueError(f"Missing expected pattern for {label}: {pattern}")
    return match


def _has_exact_token(text: str, token: str) -> bool:
    return re.search(re.escape(token) + r"(?![0-9A-Za-z._-])", text) is not None


def _extract_fenced_block_after(readme: str, heading: str, lang: str = "sh") -> str:
    idx = readme.find(heading)
    if idx < 0:
        raise ValueError(f"Heading not found in README.md: {heading}")
    tail = readme[idx:]
    fence = _require_match(rf"```{re.escape(lang)}\n(.*?)\n```", tail, heading, re.DOTALL)
    return fence.group(1)


def _tokenize_shell_statement(stmt: str) -> list[tuple[str, ...]]:
    lexer = shlex.shlex(stmt, posix=True, punctuation_chars=";&|")
    lexer.whitespace_split = True
    lexer.commenters = "#"
    tokens = list(lexer)
    segments: list[tuple[str, ...]] = []
    cur: list[str] = []
    for tok in tokens:
        if tok in ("&&", "||", ";", "|"):
            if cur:
                segments.append(tuple(cur))
                cur = []
            segments.append((tok,))
        else:
            cur.append(tok)
    if cur:
        segments.append(tuple(cur))
    return segments


def _extract_active_commands(block: str) -> set[tuple[str, ...]]:
    collapsed = re.sub(r"\\\n", " ", block)
    cmds: set[tuple[str, ...]] = set()
    for raw_line in collapsed.splitlines():
        stripped = raw_line.strip()
        if not stripped or stripped.startswith("#"):
            continue
        for seg in _tokenize_shell_statement(stripped):
            if seg not in (("&&",), ("||",), (";",), ("|",)):
                cmds.add(seg)
    return cmds


def _extract_first_apt_packages(block: str, label: str) -> list[str]:
    collapsed = re.sub(r"\\\n", " ", block)
    for raw_line in collapsed.splitlines():
        line = raw_line.strip()
        if line.startswith("#") or "apt-get install" not in line:
            continue
        tokens = shlex.split(line, comments=True)
        inst_idx = tokens.index("install")
        pkgs = [tok for tok in tokens[inst_idx + 1 :] if not tok.startswith("-")]
        if not pkgs:
            raise ValueError(f"No apt-get packages parsed for {label}")
        for pkg in pkgs:
            if not re.fullmatch(r"[a-z0-9][a-z0-9.+_-]*", pkg):
                raise ValueError(f"Unexpected package token {pkg!r} in {label}")
        return pkgs
    raise ValueError(f"No apt-get install command found in {label}")


def extract_readme_build_specs(readme: str) -> dict[str, object]:
    sec1_ubuntu = _extract_fenced_block_after(readme, "#### Ubuntu 22.04 / 24.04・Debian")
    sec1_windows = _extract_fenced_block_after(readme, "#### Windows", lang="powershell")
    sec2_standalone = _extract_fenced_block_after(
        readme, "### 2. 軽量スタンドアロンビルド ＆ WebAssembly"
    )
    sec3_analysis = _extract_fenced_block_after(
        readme, "### 3. 静的解析・形式検証（Lean 4 / Quint）・仕様検査ツールの導入"
    )
    linux_url_match = _require_match(
        r"(https://github\.com/llvm/circt/releases/download/"
        r"(firtool-[0-9]+\.[0-9]+\.[0-9]+)/circt-full-shared-linux-x64\.tar\.gz)",
        sec1_ubuntu,
        "README Linux shared CIRCT URL",
    )
    linux_sha_match = _require_match(
        r'echo "([0-9a-f]{64})\s+/tmp/circt\.tar\.gz"\s*\|\s*sha256sum -c -',
        sec1_ubuntu,
        "README Linux shared CIRCT SHA-256",
    )
    return {
        "apt_full": _extract_first_apt_packages(sec1_ubuntu, "README §1 Ubuntu full build"),
        "apt_standalone": _extract_first_apt_packages(
            sec2_standalone, "README §2 Ubuntu standalone build"
        ),
        "apt_analysis": _extract_first_apt_packages(
            sec3_analysis, "README §3 Ubuntu/Debian analysis setup"
        ),
        "sec1_block": sec1_ubuntu,
        "sec1_windows_block": sec1_windows,
        "sec2_block": sec2_standalone,
        "sec3_block": sec3_analysis,
        "circt_linux_url": linux_url_match.group(1),
        "circt_tag": linux_url_match.group(2),
        "circt_linux_sha256": linux_sha_match.group(1),
    }


def _validate_windows_powershell_gate(
    ps_block: str, win_url: str, win_sha: str, errors: list[str]
) -> None:
    dl_match = re.search(
        rf'Invoke-WebRequest\s+-Uri\s+"{re.escape(win_url)}"\s+-OutFile\s+(\$[A-Za-z_][A-Za-z0-9_]*)',
        ps_block,
    )
    if dl_match is None:
        errors.append("Windows PowerShell block missing expected Invoke-WebRequest CIRCT download")
        return
    zip_var = dl_match.group(1)

    hash_match = re.search(
        rf'(\$[A-Za-z_][A-Za-z0-9_]*)\s*=\s*\(Get-FileHash\s+-Path\s+{re.escape(zip_var)}'
        r"\s+-Algorithm\s+SHA256\)\.Hash\.ToLowerInvariant\(\)",
        ps_block,
    )
    if hash_match is None:
        errors.append(f"Windows PowerShell block missing SHA256 Get-FileHash on {zip_var}")
        return
    actual_var = hash_match.group(1)

    guard_match = re.search(
        rf'if\s*\(\s*{re.escape(actual_var)}\s+-ne\s+"{re.escape(win_sha)}"\s*\)\s*'
        r"\{\s*throw\b[^}]*\}",
        ps_block,
    )
    extract_match = re.search(rf'7z\.exe"\s+x\s+{re.escape(zip_var)}\b', ps_block)
    if guard_match is None:
        errors.append("Windows PowerShell block missing SHA-256 mismatch 'if (... -ne ...) { throw ... }' guard")
        return
    if extract_match is None:
        errors.append(f"Windows PowerShell block missing 7z.exe extraction of {zip_var}")
        return
    if not (dl_match.start() < hash_match.start() < guard_match.start() < extract_match.start()):
        errors.append(
            "Windows PowerShell block must run Invoke-WebRequest -> Get-FileHash -> mismatch throw -> 7z.exe x in order"
        )


def _check_circt_consistency(readme: str, specs: dict[str, object], errors: list[str]) -> None:
    tag = str(specs["circt_tag"])
    linux_url = str(specs["circt_linux_url"])
    linux_sha = str(specs["circt_linux_sha256"])

    for rel in (
        "scripts/env.sh",
        "CMakeLists.txt",
        "Dockerfile",
        "docker/ci.Dockerfile",
        ".github/workflows/build-and-test.yml",
        ".github/workflows/package-and-release.yml",
        ".github/workflows/local-build.yml",
    ):
        found_tags = sorted(set(re.findall(r"firtool-[0-9]+\.[0-9]+\.[0-9]+", _read_repo_text(rel))))
        if found_tags and found_tags != [tag]:
            errors.append(f"{rel}: CIRCT tag {found_tags} != README {tag}")

    ci_docker = _read_repo_text("docker/ci.Dockerfile")
    ci_shared_url_tpl = (
        "https://github.com/llvm/circt/releases/download/"
        "${CIRCT_TAG}/circt-full-shared-linux-x64.tar.gz"
    )
    if not (_has_exact_token(ci_docker, linux_url) or ci_shared_url_tpl in ci_docker):
        errors.append(f"docker/ci.Dockerfile missing Linux CIRCT shared URL for {linux_url}")
    if not _has_exact_token(ci_docker, linux_sha):
        errors.append(f"docker/ci.Dockerfile missing README Linux CIRCT SHA-256 {linux_sha}")

    pkg = _read_repo_text(".github/workflows/package-and-release.yml")
    macos_sha = _require_match(
        r"CIRCT_STATIC_MACOS_ARM64_SHA256:\s*([0-9a-f]{64})",
        pkg,
        "package-and-release.yml macOS CIRCT SHA-256",
    ).group(1)
    win_sha = _require_match(
        r"CIRCT_STATIC_WINDOWS_X64_SHA256:\s*([0-9a-f]{64})",
        pkg,
        "package-and-release.yml Windows CIRCT SHA-256",
    ).group(1)
    linux_static_sha = _require_match(
        r"CIRCT_STATIC_LINUX_X64_SHA256=([0-9a-f]{64})",
        ci_docker,
        "docker/ci.Dockerfile Linux static CIRCT SHA-256",
    ).group(1)
    firrtl_bin_sha = _require_match(
        r"FIRRTL_BIN_LINUX_X64_SHA256=([0-9a-f]{64})",
        ci_docker,
        "docker/ci.Dockerfile Linux standalone firtool SHA-256",
    ).group(1)

    dockerfile = _read_repo_text("Dockerfile")
    if not _has_exact_token(dockerfile, linux_static_sha):
        errors.append(f"Dockerfile missing Linux static CIRCT SHA-256 {linux_static_sha}")
    if not _has_exact_token(dockerfile, firrtl_bin_sha):
        errors.append(f"Dockerfile missing Linux standalone firtool SHA-256 {firrtl_bin_sha}")

    macos_url = (
        f"https://github.com/llvm/circt/releases/download/{tag}/"
        "circt-full-static-macos-arm64.tar.gz"
    )
    win_url = (
        f"https://github.com/llvm/circt/releases/download/{tag}/"
        "circt-full-static-windows-x64.zip"
    )
    linux_static_url = (
        f"https://github.com/llvm/circt/releases/download/{tag}/"
        "circt-full-static-linux-x64.tar.gz"
    )
    firrtl_bin_url = (
        f"https://github.com/llvm/circt/releases/download/{tag}/"
        "firrtl-bin-linux-x64.tar.gz"
    )
    for item_label, needle in (
        ("macOS static CIRCT URL", macos_url),
        ("macOS static CIRCT SHA-256", macos_sha),
        ("Windows static CIRCT URL", win_url),
        ("Windows static CIRCT SHA-256", win_sha),
        ("Linux static CIRCT URL", linux_static_url),
        ("Linux static CIRCT SHA-256", linux_static_sha),
        ("Linux standalone firtool URL", firrtl_bin_url),
        ("Linux standalone firtool SHA-256", firrtl_bin_sha),
    ):
        if not _has_exact_token(readme, needle):
            errors.append(f"BUILD.md out of sync for {item_label}: expected {needle}")

    _validate_windows_powershell_gate(str(specs["sec1_windows_block"]), win_url, win_sha, errors)


def _check_toolchain_versions(readme: str, specs: dict[str, object], errors: list[str]) -> None:
    ci_docker = _read_repo_text("docker/ci.Dockerfile")
    bitwuzla_cmake = _read_repo_text("cmake/Bitwuzla.cmake")
    lean_tc = _read_repo_text("specs/lean/lean-toolchain").strip()
    web_lock = json.loads(_read_repo_text("web/package-lock.json"))
    pw_ver = web_lock["packages"]["node_modules/playwright"]["version"]

    quint_pkg = _require_match(r"@informalsystems/quint@[0-9.]+", ci_docker, "Quint npm version").group(0)
    quint_eval_url = _require_match(
        r"https://github\.com/quint-co/quint/releases/download/evaluator/v[0-9.]+/"
        r"quint_evaluator-x86_64-unknown-linux-gnu\.tar\.gz",
        ci_docker,
        "Quint evaluator URL",
    ).group(0)
    quint_eval_sha = _require_match(
        r"QUINT_EVAL_SHA256=([0-9a-f]{64})",
        ci_docker,
        "Quint evaluator SHA-256",
    ).group(1)
    lizard_pkg = _require_match(r"lizard==[0-9.]+", ci_docker, "lizard version").group(0)
    jscpd_pkg = _require_match(r"jscpd@[0-9.]+", ci_docker, "jscpd version").group(0)
    emsdk_ver = _require_match(
        r"EMSDK_VERSION=([0-9.]+)",
        ci_docker,
        "emsdk version",
    ).group(1)
    lark_pkg = _require_match(r"lark==[0-9.]+", ci_docker, "lark version").group(0)
    bzla_ver = _require_match(
        r"bitwuzla/archive/refs/tags/([0-9.]+)\.tar\.gz",
        bitwuzla_cmake,
        "Bitwuzla version",
    ).group(1)
    cadical_ver = _require_match(
        r"cadical/archive/rel-([0-9.]+)\.tar\.gz",
        bitwuzla_cmake,
        "CaDiCaL version",
    ).group(1)

    if f"LEAN_TOOLCHAIN={lean_tc}" not in ci_docker:
        errors.append(f"docker/ci.Dockerfile LEAN_TOOLCHAIN out of sync with specs/lean/lean-toolchain ({lean_tc})")
    if f"PLAYWRIGHT_VERSION={pw_ver}" not in ci_docker:
        errors.append(f"docker/ci.Dockerfile PLAYWRIGHT_VERSION out of sync with web/package-lock.json ({pw_ver})")

    expected_tokens = [
        ("Quint npm package", quint_pkg),
        ("Quint evaluator URL", quint_eval_url),
        ("Quint evaluator SHA-256", quint_eval_sha),
        ("lizard package", lizard_pkg),
        ("jscpd package", jscpd_pkg),
        ("emsdk install version", f"emsdk install {emsdk_ver}"),
        ("emsdk activate version", f"emsdk activate {emsdk_ver}"),
        ("lark package", lark_pkg),
        ("Lean 4 toolchain", lean_tc),
        ("Bitwuzla version", f"Bitwuzla {bzla_ver}"),
        ("CaDiCaL version", f"CaDiCaL {cadical_ver}"),
    ]
    for label, token in expected_tokens:
        if not _has_exact_token(readme, token):
            errors.append(f"README.md missing expected exact token for {label}: {token}")

    node_shas = re.findall(r'echo "([0-9a-f]{64})  /tmp/node\.tar\.xz"', readme)
    if len(node_shas) != 2 or len(set(node_shas)) != 1:
        errors.append(
            f"Expected 2 identical Node.js SHA-256 digests in README.md (§2 and §3), got: {node_shas}"
        )

    apt_analysis = list(specs["apt_analysis"])
    if "python3-venv" not in apt_analysis:
        errors.append("README §3 apt-get prerequisites must include 'python3-venv'")
    if "openjdk-21-jre-headless" in apt_analysis:
        errors.append(
            "README §3 apt-get prerequisites must not include 'openjdk-21-jre-headless' "
            "(unavailable in Debian 12 bookworm default repos; use portable .tools/jre)"
        )


def _extract_flag_arg(seg: tuple[str, ...], flags: tuple[str, ...]) -> str | None:
    for idx, tok in enumerate(seg):
        if tok in flags and idx + 1 < len(seg):
            return seg[idx + 1]
    return None


def _extract_tar_archive_arg(seg: tuple[str, ...]) -> str | None:
    for idx, tok in enumerate(seg[1:], start=1):
        if tok.startswith("-") and "f" in tok and idx + 1 < len(seg):
            return seg[idx + 1]
    return None


def _validate_archive_path_binding(
    segs: list[tuple[str, ...]], chk_idx: int, stmt: str, errors: list[str]
) -> None:
    curl_paths = [
        _extract_flag_arg(seg, ("-o", "--output"))
        for seg in segs[:chk_idx]
        if seg and seg[0] == "curl"
    ]
    curl_path = next((p for p in curl_paths if p), None)
    chk_path: str | None = None
    if chk_idx >= 2 and segs[chk_idx - 1] == ("|",) and segs[chk_idx - 2][0] == "echo":
        echo_arg = segs[chk_idx - 2][1] if len(segs[chk_idx - 2]) > 1 else ""
        m = re.fullmatch(r"[0-9a-f]{64}  (/tmp/[A-Za-z0-9._-]+)", echo_arg)
        if m:
            chk_path = m.group(1)
    tar_paths = [
        _extract_tar_archive_arg(seg)
        for seg in segs[chk_idx + 1 :]
        if seg and seg[0] == "tar"
    ]
    tar_path = next((p for p in tar_paths if p), None)
    if not curl_path or not chk_path or not tar_path or len({curl_path, chk_path, tar_path}) != 1:
        errors.append(
            f"Mismatched archive paths across curl ({curl_path}), checksum ({chk_path}), "
            f"and tar ({tar_path}) in: {stmt}"
        )


def _validate_checksum_statement(stmt: str, errors: list[str]) -> None:
    segs = _tokenize_shell_statement(stmt)
    if ("||",) in segs or (";",) in segs:
        errors.append(f"Checksum/extraction chain must not contain '||' or ';': {stmt}")
        return
    chk_indices = [
        idx
        for idx, seg in enumerate(segs)
        if seg in (("sha256sum", "-c", "-"), ("shasum", "-a", "256", "-c", "-"))
    ]
    tar_indices = [
        idx for idx, seg in enumerate(segs) if seg and seg[0] == "tar" and any("x" in a for a in seg[1:])
    ]
    if not chk_indices:
        if tar_indices:
            errors.append(f"Archive extraction must be preceded by '&&'-gated checksum check: {stmt}")
        return
    for chk_idx in chk_indices:
        if chk_idx + 1 >= len(segs) or segs[chk_idx + 1] != ("&&",):
            errors.append(f"Checksum verification must connect directly to '&&': {stmt}")
        _validate_archive_path_binding(segs, chk_idx, stmt, errors)
    if tar_indices and min(tar_indices) < max(chk_indices):
        errors.append(f"Archive extraction appears before checksum verification: {stmt}")


def _check_checksum_and_security_rules(readme: str, errors: list[str]) -> None:
    for raw_line in readme.splitlines():
        stripped = raw_line.strip()
        if not stripped or stripped.startswith("#"):
            continue
        if ("sha256sum" in stripped or "shasum" in stripped) and not CHECKSUM_LINE_RE.fullmatch(
            stripped
        ):
            errors.append(
                "Checksum line must strictly match "
                '\'echo "<sha256>  /tmp/<file>" | sha256sum -c - && \\\\\': '
                f"{stripped}"
            )
        if re.search(r"(?:curl|wget)\b.*\|\s*sudo\b", stripped):
            errors.append(f"Disallowed privileged pipe-to-shell in README.md: {stripped}")

    if "--dearmor" in readme:
        errors.append(
            "README.md must export only the single pinned PGP fingerprint via 'gpg --export', "
            "not '--dearmor' an entire downloaded bundle"
        )
    if re.search(r"#\s*\)\s*&&", readme):
        errors.append("Subshell in README.md must not sit on LHS of '&&' (disables bash set -e)")

    for block in re.findall(r"```sh\n(.*?)\n```", readme, flags=re.DOTALL):
        collapsed = re.sub(r"\\\n", " ", block)
        for raw_stmt in collapsed.splitlines():
            stmt = raw_stmt.strip()
            if not stmt or stmt.startswith("#"):
                continue
            if "sha256sum" in stmt or "shasum" in stmt or ("/tmp/" in stmt and "tar " in stmt):
                _validate_checksum_statement(stmt, errors)


def _check_rtm_and_commands(readme: str, specs: dict[str, object], errors: list[str]) -> None:
    rtm = json.loads(_read_repo_text("specs/traceability/rtm.json"))
    summary = rtm["summary"]
    expected_rtm = (
        f"全{summary['total_ids']}項目"
        f"（`NSX-*` {summary['nsx_ids']}件・`EBNF-*` {summary['ebnf_ids']}件・`CLI-*` {summary['cli_ids']}件）"
    )
    if expected_rtm not in readme:
        errors.append(f"README.md RTM summary mismatch: expected {expected_rtm}")

    sec1_cmds = _extract_active_commands(str(specs["sec1_block"]))
    for cmd in (
        "source scripts/env.sh",
        "cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release",
        "cmake --build build",
        "ctest --test-dir build --output-on-failure",
    ):
        expected_tuple = tuple(shlex.split(cmd))
        if expected_tuple not in sec1_cmds:
            errors.append(f"README §1 Ubuntu block missing exact command: {cmd}")

    sec2_cmds = _extract_active_commands(str(specs["sec2_block"]))
    for cmd in (
        "cmake -S . -B build-standalone -G Ninja -DCMAKE_BUILD_TYPE=Release -DNSX_STANDALONE_FRONTEND_ONLY=ON",
        "cmake --build build-standalone",
        "ctest --test-dir build-standalone --output-on-failure -E nsx_standalone_compliance_check",
    ):
        expected_tuple = tuple(shlex.split(cmd))
        if expected_tuple not in sec2_cmds:
            errors.append(f"README §2 standalone block missing exact command: {cmd}")

    _check_checksum_and_security_rules(readme, errors)


def _check_slim_readme_sync(readme: str, specs: dict[str, object], errors: list[str]) -> None:
    if "[BUILD.md](BUILD.md)" not in readme:
        errors.append("README.md must link to [BUILD.md](BUILD.md) for non-Linux and advanced builds")
    for forbidden in ("#### macOS", "#### Windows", "emsdk", "elan-init"):
        if forbidden in readme:
            errors.append(f"README.md must stay Linux-only; move {forbidden!r} details to BUILD.md")

    linux_block = _extract_fenced_block_after(readme, "### Ubuntu 22.04 / 24.04・Debian")
    readme_apt = _extract_first_apt_packages(linux_block, "README Linux full build")
    if readme_apt != list(specs["apt_full"]):
        errors.append(f"README.md Ubuntu apt packages {readme_apt} != BUILD.md {specs['apt_full']}")
    for label, key in (("CIRCT Linux URL", "circt_linux_url"), ("CIRCT Linux SHA-256", "circt_linux_sha256")):
        expected = str(specs[key])
        if not _has_exact_token(linux_block, expected):
            errors.append(f"README.md Linux build block out of sync with BUILD.md for {label}: {expected}")

    readme_cmds = _extract_active_commands(linux_block)
    for cmd in (
        "source scripts/env.sh",
        "cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release",
        "cmake --build build",
        "ctest --test-dir build --output-on-failure",
    ):
        if tuple(shlex.split(cmd)) not in readme_cmds:
            errors.append(f"README.md Linux build block missing exact command: {cmd}")
    _check_checksum_and_security_rules(readme, errors)


def run_all_checks() -> int:
    build_md = _read_repo_text("BUILD.md")
    readme = _read_repo_text("README.md")
    specs = extract_readme_build_specs(build_md)
    errors: list[str] = []
    _check_circt_consistency(build_md, specs, errors)
    _check_toolchain_versions(build_md, specs, errors)
    _check_rtm_and_commands(build_md, specs, errors)
    _check_slim_readme_sync(readme, specs, errors)
    if errors:
        for err in errors:
            print(f"[FAIL] {err}", file=sys.stderr)
        return 1
    print(
        "[OK] BUILD.md and README.md local build instructions, checksums, tool versions, and RTM counts match CI."
    )
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--check",
        action="store_true",
        help="Run all README vs CI drift and safety checks (default action).",
    )
    parser.add_argument(
        "--print-apt-packages",
        choices=("standalone", "full"),
        help="Print space-separated Ubuntu apt-get packages documented in README.md.",
    )
    parser.add_argument(
        "--print-circt-tag",
        action="store_true",
        help="Print the CIRCT release tag documented in README.md.",
    )
    parser.add_argument(
        "--print-circt-url-linux",
        action="store_true",
        help="Print the Linux shared CIRCT download URL documented in README.md.",
    )
    parser.add_argument(
        "--print-circt-sha256-linux",
        action="store_true",
        help="Print the Linux shared CIRCT SHA-256 documented in README.md.",
    )
    args = parser.parse_args()

    specs = extract_readme_build_specs(_read_repo_text("BUILD.md"))
    if args.print_apt_packages == "standalone":
        print(" ".join(specs["apt_standalone"]))
        return 0
    if args.print_apt_packages == "full":
        print(" ".join(specs["apt_full"]))
        return 0
    if args.print_circt_tag:
        print(specs["circt_tag"])
        return 0
    if args.print_circt_url_linux:
        print(specs["circt_linux_url"])
        return 0
    if args.print_circt_sha256_linux:
        print(specs["circt_linux_sha256"])
        return 0
    return run_all_checks()


if __name__ == "__main__":
    sys.exit(main())
