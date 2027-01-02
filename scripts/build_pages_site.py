#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Build and verify the unified NSX 1.0 Docs + Web Studio static GitHub Pages bundle."""
from __future__ import annotations

import argparse
from html.parser import HTMLParser
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
from urllib.parse import urljoin, urlsplit

REPO_ROOT = Path(__file__).resolve().parents[1]

_BASE_DOC_HTMLS = (
    "index.html",
    "tutorial/00-hello-world.html",
    "tutorial/01-gates-and-combinational.html",
    "tutorial/02-registers-and-pipelines.html",
    "tutorial/03-state-machines.html",
    "tutorial/04-proc-and-seq.html",
    "tutorial/05-formal-verification.html",
    "reference/index.html",
    "reference/01-declarations-and-hierarchy.html",
    "reference/02-values-and-expressions.html",
    "reference/03-transfers-and-selection.html",
    "reference/04-control-fsm-and-proc.html",
    "reference/05-seq-loops-and-elaboration.html",
    "reference/06-simulation-and-verification.html",
    "reference/07-toolchain-and-cli.html",
    "reference/08-diagnostics-and-error-codes.html",
    "developer-guide/index.html",
    "contact/index.html",
)

_V1_1_DOC_HTMLS = (
    "tutorial/modern-nsx/01-types-enums-and-match.html",
    "tutorial/modern-nsx/02-const-func-and-arrays.html",
    "tutorial/modern-nsx/03-generics-protocols-and-packages.html",
    "tutorial/riscv/index.html",
    "tutorial/riscv/01-isa-and-alu.html",
    "tutorial/riscv/02-proc-pipeline.html",
    "tutorial/riscv/03-priv-csr-and-sv32-mmu.html",
    "tutorial/riscv/04-soc-verification-and-linux.html",
    "patterns/index.html",
    "reference/09-modern-nsx.html",
)

_REMOVED_DOC_HTMLS = (
    "tutorial/uart/index.html",
    "stdlib/index.html",
    "tutorial/edition-1-1/01-types-enums-and-match.html",
    "reference/09-edition-1-1.html",
)


def resolve_doc_version(raw_ver: str | None = None) -> str:
    """Resolve the active documentation SemVer from argument, env, or repo VERSION."""
    if raw_ver and raw_ver.strip():
        return raw_ver.strip()
    env_ver = os.environ.get("NSX_DOC_VERSION", "").strip()
    if env_ver:
        return env_ver
    return (REPO_ROOT / "VERSION").read_text(encoding="utf-8").strip()


def is_at_least_v1_1(raw_ver: str) -> bool:
    """Return True when SemVer (ignoring leading 'v' and '+build') is >= 1.1.0."""
    cleaned = raw_ver.strip().lstrip("vV").split("+", 1)[0]
    match = re.match(r"^(\d+)\.(\d+)\.(\d+)", cleaned)
    if not match:
        return False
    major, minor = int(match.group(1)), int(match.group(2))
    return major > 1 or (major == 1 and minor >= 1)


def expected_doc_htmls_for_version(raw_ver: str | None = None) -> tuple[str, ...]:
    """Return expected built HTML relative paths across JA/EN/ZH for the target SemVer."""
    ver = resolve_doc_version(raw_ver)
    core = _BASE_DOC_HTMLS + (_V1_1_DOC_HTMLS if is_at_least_v1_1(ver) else ())
    return tuple(
        f"{locale_prefix}{rel}"
        for locale_prefix in ("", "en/", "zh/")
        for rel in core
    )


EXPECTED_DOC_HTMLS = expected_doc_htmls_for_version()

EXPECTED_STUDIO_FILES = (
    "studio/index.html",
    "studio/app.js",
    "studio/app.css",
    "studio/editor.worker.js",
    "studio/nsx.worker.js",
    "studio/wasm/nsx_frontend.js",
    "studio/wasm/nsx_frontend.wasm",
    "studio/LICENSE.md",
    "studio/NOTICE.md",
    "studio/THIRD_PARTY_NOTICES.md",
)

SKIP_SCHEMES = ("http://", "https://", "mailto:", "tel:", "data:", "blob:", "javascript:")


class PageReferenceCollector(HTMLParser):
    """Collect href/src references, #project= Studio links, and unrendered bold markers."""

    def __init__(self) -> None:
        super().__init__()
        self.refs: list[str] = []
        self.studio_hrefs: list[str] = []
        self._code_depth = 0
        self.unrendered_bolds: list[str] = []

    def handle_starttag(self, tag: str, attrs: list[tuple[str, str | None]]) -> None:
        if tag in ("code", "pre", "script", "style"):
            self._code_depth += 1
        attr_map = {k: (v or "") for k, v in attrs}
        if tag in ("a", "link") and attr_map.get("href"):
            href = attr_map["href"]
            self.refs.append(href)
            if tag == "a" and "#project=" in href:
                self.studio_hrefs.append(href)
        elif tag in ("script", "img") and attr_map.get("src"):
            self.refs.append(attr_map["src"])

    def handle_endtag(self, tag: str) -> None:
        if tag in ("code", "pre", "script", "style") and self._code_depth > 0:
            self._code_depth -= 1

    def handle_data(self, data: str) -> None:
        if self._code_depth == 0 and "**" in data:
            self.unrendered_bolds.append(data.strip())


def normalize_base_path(raw: str | None) -> str:
    """Normalize a Pages base URL prefix to '/' or '/<segment>/.../'."""
    cleaned = (raw or "").strip()
    if not cleaned or cleaned == "/":
        return "/"
    leading = cleaned if cleaned.startswith("/") else f"/{cleaned}"
    return leading if leading.endswith("/") else f"{leading}/"


def run_checked(
    cmd: list[str], cwd: Path, extra_env: dict[str, str] | None = None
) -> None:
    """Execute a build subprocess and fail immediately with context on non-zero exit."""
    env = os.environ.copy()
    if extra_env:
        env.update(extra_env)
    proc = subprocess.run(cmd, cwd=cwd, env=env, check=False)
    if proc.returncode != 0:
        raise RuntimeError(f"Command failed (rc={proc.returncode}): {' '.join(cmd)}")


def ensure_npm_packages(repo_root: Path, force_ci: bool) -> str:
    """Ensure npm dependencies are installed in packages/ui, wasm, web, and docs."""
    npm_bin = shutil.which("npm")
    if not npm_bin:
        raise RuntimeError("npm executable not found on PATH")
    for sub in ("packages/ui", "wasm", "web", "docs"):
        pkg_dir = repo_root / sub
        if force_ci or not (pkg_dir / "node_modules").is_dir():
            run_checked([npm_bin, "--prefix", str(pkg_dir), "ci"], repo_root)
    return npm_bin


def build_wasm_engine(repo_root: Path, skip_wasm_build: bool, jobs: int) -> None:
    """Compile nsx_frontend.{js,wasm} via Emscripten unless prebuilt artifacts are used."""
    prebuilt_candidates = (
        repo_root / "build-wasm" / "nsx_frontend.wasm",
        repo_root / "wasm" / "dist" / "wasm" / "nsx_frontend.wasm",
    )
    if skip_wasm_build:
        if not any(p.is_file() for p in prebuilt_candidates):
            raise RuntimeError(
                "--skip-wasm-build passed, but neither build-wasm/ nor wasm/dist/wasm/ has nsx_frontend.wasm"
            )
        return
    emcmake_bin = shutil.which("emcmake")
    cmake_bin = shutil.which("cmake")
    if not emcmake_bin or not cmake_bin:
        raise RuntimeError(
            "emcmake and cmake must be on PATH to build @nsx/wasm (or pass --skip-wasm-build)"
        )
    build_wasm_dir = repo_root / "build-wasm"
    run_checked(
        [
            emcmake_bin,
            cmake_bin,
            "-S",
            str(repo_root),
            "-B",
            str(build_wasm_dir),
            "-G",
            "Ninja",
            "-DCMAKE_BUILD_TYPE=Release",
            "-DNSX_STANDALONE_FRONTEND_ONLY=ON",
        ],
        repo_root,
    )
    run_checked(
        [cmake_bin, "--build", str(build_wasm_dir), "-j", str(jobs)],
        repo_root,
    )


def build_web_and_docs(
    repo_root: Path, npm_bin: str, base_path: str, skip_wasm_build: bool
) -> tuple[Path, Path]:
    """Build @nsx/ui, @nsx/wasm, Web Studio (web/dist), and VitePress (docs/.vitepress/dist)."""
    run_checked([npm_bin, "--prefix", str(repo_root / "packages" / "ui"), "run", "build"], repo_root)
    has_build_wasm = (repo_root / "build-wasm" / "nsx_frontend.wasm").is_file()
    has_dist_wasm = (repo_root / "wasm" / "dist" / "wasm" / "nsx_frontend.wasm").is_file()
    if has_build_wasm or not (skip_wasm_build and has_dist_wasm):
        run_checked([npm_bin, "--prefix", str(repo_root / "wasm"), "run", "build"], repo_root)
    run_checked([npm_bin, "--prefix", str(repo_root / "web"), "run", "build"], repo_root)
    run_checked(
        [npm_bin, "--prefix", str(repo_root / "docs"), "run", "build"],
        repo_root,
        extra_env={"NSX_PAGES_BASE": base_path},
    )
    docs_dist = repo_root / "docs" / ".vitepress" / "dist"
    web_dist = repo_root / "web" / "dist"
    if not docs_dist.is_dir() or not web_dist.is_dir():
        raise RuntimeError("Missing docs/.vitepress/dist or web/dist after build")
    return docs_dist, web_dist


def assemble_site_bundle(
    repo_root: Path, docs_dist: Path, web_dist: Path, out_dir: Path
) -> None:
    """Assemble VitePress docs at root, Web Studio at studio/, .nojekyll, and legal notices."""
    if out_dir.exists():
        shutil.rmtree(out_dir)
    out_dir.parent.mkdir(parents=True, exist_ok=True)
    shutil.copytree(docs_dist, out_dir)
    shutil.copytree(web_dist, out_dir / "studio")
    (out_dir / ".nojekyll").write_text("", encoding="utf-8")

    for legal_name in ("LICENSE.md", "NOTICE.md"):
        shutil.copy2(repo_root / legal_name, out_dir / legal_name)
    notices_txt = (repo_root / "packaging" / "THIRD_PARTY_NOTICES.md").read_text(encoding="utf-8")
    flat_notices = notices_txt.replace("](../LICENSE.md)", "](LICENSE.md)").replace(
        "](../NOTICE.md)", "](NOTICE.md)"
    )
    (out_dir / "THIRD_PARTY_NOTICES.md").write_text(flat_notices, encoding="utf-8")


def _resolve_site_path(out_dir: Path, base_path: str, url_path: str) -> Path | None:
    """Map an absolute URL path under base_path to an existing file inside out_dir."""
    if not url_path.startswith(base_path):
        return None
    rel_part = url_path[len(base_path) :]
    candidate = (out_dir / rel_part).resolve() if rel_part else out_dir.resolve()
    out_resolved = out_dir.resolve()
    if candidate != out_resolved and out_resolved not in candidate.parents:
        return None
    if candidate.is_dir():
        idx = candidate / "index.html"
        return idx if idx.is_file() else None
    if candidate.is_file():
        return candidate
    html_fallback = candidate.with_suffix(".html")
    return html_fallback if html_fallback.is_file() else None


def _verify_page_references(
    out_dir: Path, base_path: str, html_file: Path
) -> int:
    """Verify all internal links and StudioLink #project= anchors on a single built HTML page."""
    rel_posix = html_file.relative_to(out_dir).as_posix()
    page_url = f"https://pages.local{base_path}{rel_posix}"
    collector = PageReferenceCollector()
    collector.feed(html_file.read_text(encoding="utf-8"))
    if collector.unrendered_bolds:
        raise AssertionError(
            f"Unrendered '**' Markdown bold in {rel_posix}: {collector.unrendered_bolds[0]!r}"
        )

    for raw_ref in collector.refs:
        trimmed = raw_ref.strip()
        if not trimmed or trimmed.startswith(("#", *SKIP_SCHEMES)):
            continue
        resolved = urljoin(page_url, trimmed)
        parsed = urlsplit(resolved)
        if parsed.netloc and parsed.netloc != "pages.local":
            continue
        if _resolve_site_path(out_dir, base_path, parsed.path) is None:
            raise AssertionError(
                f"Broken internal link in {rel_posix}: {raw_ref!r} -> {parsed.path!r} (base={base_path!r})"
            )

    expected_studio_path = f"{base_path}studio/"
    for studio_href in collector.studio_hrefs:
        resolved = urljoin(page_url, studio_href)
        parsed = urlsplit(resolved)
        if parsed.path != expected_studio_path:
            raise AssertionError(
                f"StudioLink in {rel_posix} resolved to {parsed.path!r}, expected {expected_studio_path!r}"
            )
        if not parsed.fragment.startswith("project=") or len(parsed.fragment) <= len("project="):
            raise AssertionError(f"Empty #project= payload in {rel_posix}: {studio_href!r}")

    local_rel = rel_posix
    for loc_prefix in ("en/", "zh/"):
        if local_rel.startswith(loc_prefix):
            local_rel = local_rel[len(loc_prefix) :]
            break
    expects_studio = (
        local_rel == "index.html"
        or (local_rel.startswith("tutorial/0") and local_rel.endswith(".html"))
        or (local_rel.startswith("tutorial/modern-nsx/") and local_rel.endswith(".html"))
        or (local_rel.startswith("tutorial/riscv/") and local_rel.endswith(".html"))
    )
    if expects_studio and not collector.studio_hrefs:
        raise AssertionError(f"Expected at least one <StudioLink> #project= anchor in {rel_posix}")
    return len(collector.studio_hrefs)


def verify_assembled_site(
    out_dir: Path, base_path: str, doc_version: str | None = None
) -> tuple[int, int]:
    """Verify required files, version-gated routes, flat legal links, internal URLs, and StudioLinks."""
    norm_base = normalize_base_path(base_path)
    resolved_ver = resolve_doc_version(doc_version)
    expected_docs = expected_doc_htmls_for_version(resolved_ver)
    for req_rel in (
        ".nojekyll",
        "LICENSE.md",
        "NOTICE.md",
        "THIRD_PARTY_NOTICES.md",
        *expected_docs,
        *EXPECTED_STUDIO_FILES,
    ):
        if not (out_dir / req_rel).is_file():
            raise AssertionError(f"Missing required Pages bundle file: {out_dir / req_rel}")

    forbidden_rels = list(_REMOVED_DOC_HTMLS)
    if not is_at_least_v1_1(resolved_ver):
        forbidden_rels.extend(_V1_1_DOC_HTMLS)
    for locale_prefix in ("", "en/", "zh/"):
        for rel in forbidden_rels:
            leaked = out_dir / f"{locale_prefix}{rel}"
            if leaked.exists():
                raise AssertionError(
                    f"Unexpected HTML page emitted for version {resolved_ver!r}: {leaked}"
                )

    for notice_rel in ("THIRD_PARTY_NOTICES.md", "studio/THIRD_PARTY_NOTICES.md"):
        notice_txt = (out_dir / notice_rel).read_text(encoding="utf-8")
        if "](../LICENSE.md)" in notice_txt or "](../NOTICE.md)" in notice_txt:
            raise AssertionError(f"Unrewritten parent relative link in {notice_rel}")
        if "](LICENSE.md)" not in notice_txt or "](NOTICE.md)" not in notice_txt:
            raise AssertionError(f"Missing flat LICENSE.md / NOTICE.md links in {notice_rel}")

    studio_root = (out_dir / "studio").resolve()
    docs_htmls = sorted(
        p
        for p in out_dir.rglob("*.html")
        if studio_root not in p.resolve().parents
    )
    total_studio_links = 0
    for html_file in docs_htmls:
        total_studio_links += _verify_page_references(out_dir, norm_base, html_file)
    if total_studio_links == 0:
        raise AssertionError("No <StudioLink> #project= links found across assembled docs HTMLs")
    return len(docs_htmls), total_studio_links


def run_playwright_verification(repo_root: Path, out_dir: Path, base_path: str) -> None:
    """Run headless Chromium E2E verification across Docs -> 1-click Web Studio navigation."""
    node_bin = shutil.which("node")
    if not node_bin:
        raise RuntimeError("node executable not found on PATH for --verify-playwright")
    verifier = repo_root / "scripts" / "verify_pages_e2e.mjs"
    run_checked(
        [node_bin, str(verifier), "--site-dir", str(out_dir), "--base", base_path],
        repo_root,
    )


def parse_args(argv: list[str]) -> argparse.Namespace:
    """Parse CLI options for building and verifying the unified Pages bundle."""
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--base", default="/", help="Deployment URL base prefix (e.g. '/' or '/nsx-lang/')")
    ap.add_argument(
        "--out-dir",
        default=str(REPO_ROOT / "build-pages" / "_site"),
        help="Output directory for assembled static site",
    )
    ap.add_argument(
        "--skip-wasm-build",
        action="store_true",
        help="Reuse prebuilt build-wasm/ or wasm/dist/wasm/ artifacts",
    )
    ap.add_argument(
        "--install-npm",
        action="store_true",
        help="Force clean 'npm ci' in packages/ui, wasm, web, and docs",
    )
    ap.add_argument(
        "--verify-only",
        action="store_true",
        help="Verify an already-assembled --out-dir without rebuilding",
    )
    ap.add_argument(
        "--verify-playwright",
        action="store_true",
        help="Run headless Chromium E2E verification on the assembled bundle",
    )
    ap.add_argument("-j", "--jobs", type=int, default=2, help="Parallel build jobs for Emscripten CMake")
    return ap.parse_args(argv)


def main(argv: list[str] | None = None) -> int:
    """Entry point for unified GitHub Pages static site builder."""
    args = parse_args(argv if argv is not None else sys.argv[1:])
    base_path = normalize_base_path(args.base)
    out_dir = Path(args.out_dir).resolve()

    if not args.verify_only:
        npm_bin = ensure_npm_packages(REPO_ROOT, args.install_npm)
        build_wasm_engine(REPO_ROOT, args.skip_wasm_build, max(1, args.jobs))
        docs_dist, web_dist = build_web_and_docs(
            REPO_ROOT, npm_bin, base_path, args.skip_wasm_build
        )
        assemble_site_bundle(REPO_ROOT, docs_dist, web_dist, out_dir)

    page_count, link_count = verify_assembled_site(out_dir, base_path)
    print(
        f"[build-pages-site] Verified {page_count} HTML pages and {link_count} StudioLink URLs "
        f"at base={base_path!r} -> {out_dir}"
    )
    if args.verify_playwright:
        run_playwright_verification(REPO_ROOT, out_dir, base_path)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
