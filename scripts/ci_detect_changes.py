#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Centralized PR changed-file component detection for NSX GitHub Actions workflows."""
from __future__ import annotations

import argparse
import json
import os
import subprocess
import sys

CI_INFRA_EXACT = frozenset({
    "docker/ci.Dockerfile",
    ".github/actions/setup-ci-container/action.yml",
    "scripts/ci_docker_run.sh",
    "scripts/ci_detect_changes.py",
})

WORKFLOW_RULES: dict[str, dict[str, tuple[frozenset[str], tuple[str, ...]]]] = {
    "build-and-test": {
        "core": (
            frozenset({
                "CMakeLists.txt",
                "VERSION",
                "LICENSE.md",
                "NOTICE.md",
                "README.md",
                "BUILD.md",
                "Dockerfile",
                ".jscpd.json",
                "packages/ui/package.json",
                "editors/vscode/package.json",
                "web/package.json",
                "docs/package.json",
                ".github/workflows/build-and-test.yml",
                ".github/workflows/package-and-release.yml",
            }) | CI_INFRA_EXACT,
            (
                "include/",
                "lib/",
                "tools/",
                "test/",
                "specs/",
                "scripts/",
                "cmake/",
                "packaging/",
                ".skills/",
                "editors/",
                "wasm/",
            ),
        ),
        "cpp": (
            frozenset({"CMakeLists.txt", "VERSION", ".clang-tidy", ".jscpd.json", ".github/workflows/build-and-test.yml"}) | CI_INFRA_EXACT,
            ("include/", "lib/", "tools/", "test/", "specs/tools/", "scripts/", "cmake/"),
        ),
        "submodules": (
            frozenset({"CMakeLists.txt", ".gitmodules", ".github/workflows/build-and-test.yml", "scripts/test_submodules.sh", "third_party"}) | CI_INFRA_EXACT,
            ("include/", "lib/", "tools/", "scripts/", "cmake/", "third_party/"),
        ),
        "ui": (
            frozenset({".github/workflows/build-and-test.yml"}) | CI_INFRA_EXACT,
            ("packages/ui/",),
        ),
        "editors": (
            frozenset({".github/workflows/build-and-test.yml", "specs/reserved-words.csv", "test/e2e/check_editor_integrations.py"}) | CI_INFRA_EXACT,
            ("editors/", "packages/ui/", "tools/nsx/", "tools/nsxd/", "lib/LSP/", "include/nsx/LSP/"),
        ),
        "docs": (
            frozenset({".github/workflows/build-and-test.yml", "editors/vscode/syntaxes/nsx.tmLanguage.json", "test/e2e/check_docs.py"}) | CI_INFRA_EXACT,
            ("docs/", "specs/"),
        ),
        "web": (
            frozenset({
                "CMakeLists.txt",
                "VERSION",
                "LICENSE.md",
                "NOTICE.md",
                "packaging/THIRD_PARTY_NOTICES.md",
                "specs/reserved-words.csv",
                ".github/workflows/build-and-test.yml",
            }) | CI_INFRA_EXACT,
            (
                "web/",
                "wasm/",
                "packages/ui/",
                "cmake/",
                "tools/nsx-wasm/",
                "lib/Driver/",
                "include/nsx/Driver/",
                "lib/Frontend/",
                "include/nsx/Frontend/",
                "lib/Diagram/",
                "include/nsx/Diagram/",
                "lib/Sim/",
                "include/nsx/Sim/",
                "lib/Verify/",
                "include/nsx/Verify/",
                "lib/Format/",
                "include/nsx/Format/",
                "lib/Lint/",
                "include/nsx/Lint/",
            ),
        ),
    },
    "specification": {
        "run": (
            frozenset({"CMakeLists.txt", ".github/workflows/specification.yml"}) | CI_INFRA_EXACT,
            ("specs/", "include/", "lib/", "tools/", "test/", "scripts/"),
        ),
    },
    "local-build": {
        "build": (
            frozenset({
                "README.md",
                "BUILD.md",
                "CMakeLists.txt",
                "VERSION",
                "scripts/env.sh",
                "scripts/check_readme_local_build.py",
                "specs/compliance/cases/syntax/statements/main-book-Acc.nsx",
                ".github/workflows/local-build.yml",
            }) | CI_INFRA_EXACT,
            ("cmake/",),
        ),
        "docs": (
            frozenset({
                "README.md",
                "BUILD.md",
                "CMakeLists.txt",
                "VERSION",
                "Dockerfile",
                "scripts/env.sh",
                "scripts/check_readme_local_build.py",
                "specs/compliance/cases/syntax/statements/main-book-Acc.nsx",
                "specs/lean/lean-toolchain",
                "specs/traceability/rtm.json",
                "web/package-lock.json",
                ".github/workflows/local-build.yml",
                ".github/workflows/build-and-test.yml",
                ".github/workflows/package-and-release.yml",
                ".github/workflows/specification.yml",
            }) | CI_INFRA_EXACT,
            ("cmake/",),
        ),
    },
}


def matches_rule(path: str, exact: frozenset[str], prefixes: tuple[str, ...]) -> bool:
    """Return True if path matches exact paths or directory prefixes."""
    return path in exact or path.startswith(prefixes)


def evaluate_workflow(workflow: str, changed_paths: list[str] | None) -> dict[str, bool]:
    """Compute boolean output flags for workflow given changed paths (None means run all)."""
    rules = WORKFLOW_RULES[workflow]
    if changed_paths is None:
        return {key: True for key in rules}
    return {
        key: any(matches_rule(p, exact, prefixes) for p in changed_paths)
        for key, (exact, prefixes) in rules.items()
    }


def fetch_pr_changed_paths(repo: str, pr_number: str) -> list[str] | None:
    """Query GitHub API for all changed/renamed file paths in a PR."""
    try:
        raw = subprocess.check_output(
            ["gh", "api", "--paginate", "--slurp", f"repos/{repo}/pulls/{pr_number}/files?per_page=100"],
            text=True,
        )
        pages = json.loads(raw)
        files = [item for page in pages for item in page]
        if len(files) >= 3000:
            return None
        return [
            p
            for item in files
            for p in (item.get("filename", ""), item.get("previous_filename", ""))
            if p
        ]
    except Exception as exc:
        print(f"::warning::Failed to detect PR changed files ({exc}); running full checks.")
        return None


def write_github_outputs(outputs: dict[str, bool], output_path: str | None) -> None:
    """Write key=true/false lines to GITHUB_OUTPUT (or stdout if unset)."""
    lines = [f"{key}={'true' if val else 'false'}\n" for key, val in outputs.items()]
    if output_path:
        with open(output_path, "a", encoding="utf-8") as fh:
            fh.writelines(lines)
    else:
        sys.stdout.writelines(lines)


def run_self_test() -> int:
    """Run built-in unit assertions on workflow path rules."""
    assert evaluate_workflow("build-and-test", None) == {k: True for k in WORKFLOW_RULES["build-and-test"]}
    docs_only = evaluate_workflow("build-and-test", ["docs/index.md"])
    assert docs_only["docs"] is True and docs_only["core"] is False and docs_only["web"] is False
    ci_infra = evaluate_workflow("build-and-test", ["docker/ci.Dockerfile"])
    assert all(ci_infra.values())
    assert evaluate_workflow("specification", ["docs/index.md"]) == {"run": False}
    assert evaluate_workflow("specification", ["specs/nsx-language-specification.md"]) == {"run": True}
    assert evaluate_workflow("specification", ["docker/ci.Dockerfile"]) == {"run": True}
    assert evaluate_workflow("local-build", ["lib/Frontend/Lexer.cpp"]) == {"build": False, "docs": False}
    assert evaluate_workflow("local-build", ["web/package-lock.json"]) == {"build": False, "docs": True}
    assert evaluate_workflow("local-build", ["README.md"]) == {"build": True, "docs": True}
    assert evaluate_workflow("local-build", ["BUILD.md"]) == {"build": True, "docs": True}
    assert evaluate_workflow("local-build", ["docker/ci.Dockerfile"]) == {"build": True, "docs": True}
    assert evaluate_workflow("build-and-test", [".skills/nsx-design/SKILL.md"])["core"] is True
    assert evaluate_workflow("build-and-test", ["packaging/ai/plugins/nsx/plugin.json"])["core"] is True
    assert evaluate_workflow("build-and-test", ["LICENSE.md"])["core"] is True
    assert evaluate_workflow("build-and-test", ["LICENSE.md"])["web"] is True
    assert evaluate_workflow("build-and-test", ["editors/vim/syntax/nsx.vim"])["core"] is True
    assert evaluate_workflow("build-and-test", ["lib/Driver/Manifest.cpp"])["web"] is True
    assert evaluate_workflow("build-and-test", ["docs/package.json"])["core"] is True
    print("[ci_detect_changes] self-test passed")
    return 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--workflow", choices=sorted(WORKFLOW_RULES.keys()))
    parser.add_argument("--self-test", action="store_true")
    args = parser.parse_args(argv)

    if args.self_test:
        return run_self_test()
    if not args.workflow:
        parser.error("specify --workflow or --self-test")

    changed: list[str] | None = None
    if os.environ.get("EVENT_NAME") == "pull_request":
        repo = os.environ.get("GITHUB_REPOSITORY", "")
        pr = os.environ.get("PR_NUMBER", "")
        if repo and pr:
            changed = fetch_pr_changed_paths(repo, pr)
    outputs = evaluate_workflow(args.workflow, changed)
    write_github_outputs(outputs, os.environ.get("GITHUB_OUTPUT"))
    return 0


if __name__ == "__main__":
    sys.exit(main())
