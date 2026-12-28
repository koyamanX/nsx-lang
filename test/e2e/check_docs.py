#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""公式ドキュメント (docs/) 内の全 .nsx コードブロックと Web Studio #project= リンクを自動検証する E2E テスト。"""
from __future__ import annotations

import argparse
import base64
from dataclasses import dataclass, field
from html.parser import HTMLParser
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import zlib

REPO_ROOT = Path(__file__).resolve().parents[2]

REQUIRED_DOC_PAGES = (
    "index.md",
    "tutorial/01-gates-and-combinational.md",
    "tutorial/02-registers-and-pipelines.md",
    "tutorial/03-state-machines.md",
    "tutorial/04-proc-and-seq.md",
    "tutorial/05-formal-verification.md",
    "tutorial/06-stdlib-uart-fifo.md",
    "patterns/ready-valid-pipelines.md",
    "patterns/conflict-free-design.md",
    "patterns/structs-and-hierarchy.md",
    "reference/language-spec.md",
    "reference/cli-and-manifest.md",
    "reference/nsl-migration.md",
    "reference/stdlib.md",
    "reference/editors-and-mcp.md",
)

STDLIB_PKG_MAP = {
    "fifo": ("nsx_std_fifo", "stdlib/fifo"),
    "arbiter": ("nsx_std_arbiter", "stdlib/arbiter"),
    "sram": ("nsx_std_sram", "stdlib/sram"),
    "sync": ("nsx_std_sync", "stdlib/sync"),
    "io": ("nsx_std_io", "stdlib/io"),
}

DIRECTIVE_RE = re.compile(r"<!--\s*nsx-doc-test:\s*(.*?)-->")
FENCE_OPEN_RE = re.compile(r"^(`{3,}|~{3,})\s*([A-Za-z0-9_-]+)(?:\s+.*)?$")
SIM_DECL_RE = re.compile(r"\bdeclare\s+([A-Za-z][A-Za-z0-9_]*)\s+simulation\b")
B64URL_UNPADDED_RE = re.compile(r"^[A-Za-z0-9_-]+$")
VALID_AUTORUNS = {"verify", "sim", "diagram", "analyze"}


@dataclass(frozen=True)
class ToolBins:
    nsx: Path
    nsxc: Path
    repo_root: Path


@dataclass
class VirtualSnippet:
    rel_path: str
    content: str
    line_no: int


@dataclass
class DocCompilationUnit:
    md_file: Path
    label: str
    snippets: list[VirtualSnippet] = field(default_factory=list)
    stdlib: list[str] = field(default_factory=list)
    compat: str = "strict"
    top: str = ""
    expect_compile_error: str = ""
    expect_verify_fail: str = ""
    verify_prove: bool = False


@dataclass(frozen=True)
class StudioLinkRecord:
    html_file: Path
    href: str
    payload_b64: str
    expect_verify: str


class StudioAnchorExtractor(HTMLParser):
    """生成 HTML から #project= リンク付きアンカーと Shiki コードブロック有無を抽出する。"""

    def __init__(self) -> None:
        super().__init__()
        self.links: list[tuple[str, str]] = []
        self.has_shiki_code = False

    def handle_starttag(self, tag: str, attrs: list[tuple[str, str | None]]) -> None:
        attr_map = {k: (v or "") for k, v in attrs}
        if tag == "pre" and "shiki" in attr_map.get("class", ""):
            self.has_shiki_code = True
        if tag != "a":
            return
        href = attr_map.get("href", "")
        if "#project=" in href:
            self.links.append((href, attr_map.get("data-expect-verify", "")))


def parse_directive_map(raw: str) -> dict[str, str]:
    """HTML コメント内の key=value またはフラグ指定を辞書へ変換する。"""
    parsed: dict[str, str] = {}
    for token in raw.strip().split():
        if "=" in token:
            key, val = token.split("=", 1)
            parsed[key] = val
        else:
            parsed[token] = "true"
    return parsed


def run_tool(cmd: list[str], cwd: Path) -> subprocess.CompletedProcess[str]:
    """指定ディレクトリで外部コマンドを実行し標準出力・標準エラーを取得する。"""
    return subprocess.run(cmd, cwd=cwd, capture_output=True, text=True, check=False)


def verify_required_pages(docs_dir: Path) -> list[Path]:
    """仕様で要求される全ドキュメントページが存在することを確認し、全 .md 一覧を返す。"""
    for rel in REQUIRED_DOC_PAGES:
        target = docs_dir / rel
        if not target.is_file():
            raise AssertionError(f"必須ドキュメントページが見つかりません: {target}")
    md_files = sorted(
        p for p in docs_dir.rglob("*.md") if "node_modules" not in p.parts
    )
    if not md_files:
        raise AssertionError(f"{docs_dir} 配下に Markdown ファイルが存在しません")
    return md_files


def _apply_meta_to_unit(unit: DocCompilationUnit, meta: dict[str, str]) -> None:
    """ディレクティブ属性をコンパイル単位の設定へ反映する。"""
    if "stdlib" in meta:
        for pkg in meta["stdlib"].split(","):
            clean = pkg.strip()
            if clean and clean not in unit.stdlib:
                unit.stdlib.append(clean)
    if meta.get("compat"):
        unit.compat = meta["compat"]
    if meta.get("top"):
        unit.top = meta["top"]
    if meta.get("expect-compile-error"):
        unit.expect_compile_error = meta["expect-compile-error"]
    if meta.get("expect-verify-fail"):
        unit.expect_verify_fail = meta["expect-verify-fail"]
    if meta.get("verify-prove") == "true":
        unit.verify_prove = True


def extract_units_from_markdown(md_path: Path) -> tuple[list[DocCompilationUnit], int]:
    """1つの Markdown ファイルから全 nsx/nsl コードブロックを漏れなく抽出する。"""
    lines = md_path.read_text(encoding="utf-8").splitlines()
    units: list[DocCompilationUnit] = []
    groups: dict[str, DocCompilationUnit] = {}
    pending_meta: dict[str, str] = {}
    idx = 0
    block_count = 0

    while idx < len(lines):
        dir_match = DIRECTIVE_RE.search(lines[idx])
        if dir_match:
            pending_meta = parse_directive_map(dir_match.group(1))
            idx += 1
            continue
        fence_match = FENCE_OPEN_RE.match(lines[idx].strip())
        if not fence_match:
            if lines[idx].strip():
                pending_meta = {}
            idx += 1
            continue
        marker, lang = fence_match.group(1), fence_match.group(2)
        start_line = idx + 1
        idx += 1
        body_lines: list[str] = []
        while idx < len(lines) and not lines[idx].strip().startswith(marker):
            body_lines.append(lines[idx])
            idx += 1
        idx += 1
        if lang != "nsx" and not (lang == "nsl" and pending_meta):
            pending_meta = {}
            continue
        block_count += 1
        group_name = pending_meta.get("group", "")
        label = group_name or pending_meta.get("id", f"line-{start_line}")
        if group_name and group_name in groups:
            unit = groups[group_name]
        else:
            unit = DocCompilationUnit(md_file=md_path, label=label)
            units.append(unit)
            if group_name:
                groups[group_name] = unit
        default_rel = (
            "src/main.nsx"
            if not unit.snippets
            else f"src/part_{len(unit.snippets) + 1}.nsx"
        )
        rel_path = pending_meta.get("path", default_rel)
        unit.snippets.append(
            VirtualSnippet(
                rel_path=rel_path,
                content="\n".join(body_lines) + "\n",
                line_no=start_line,
            )
        )
        _apply_meta_to_unit(unit, pending_meta)
        pending_meta = {}
    return units, block_count


def _materialize_unit_workspace(
    ws_dir: Path, unit: DocCompilationUnit, repo_root: Path
) -> tuple[list[str], list[str], list[str]]:
    """一時ディレクトリへスニペット群・stdlib コピー・nsx.toml を展開する。"""
    synth_files: list[str] = []
    test_files: list[str] = []
    stdlib_nsx_files: list[str] = []

    for pkg in unit.stdlib:
        if pkg not in STDLIB_PKG_MAP:
            raise AssertionError(f"未知の stdlib 指定 '{pkg}' ({unit.md_file})")
        _, rel_pkg_dir = STDLIB_PKG_MAP[pkg]
        src_pkg = repo_root / rel_pkg_dir
        dst_pkg = ws_dir / rel_pkg_dir
        dst_pkg.parent.mkdir(parents=True, exist_ok=True)
        shutil.copytree(src_pkg, dst_pkg)
        stdlib_nsx_files.append(str(dst_pkg / "src" / f"{pkg}.nsx"))

    for snip in unit.snippets:
        dst = ws_dir / snip.rel_path
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_text(snip.content, encoding="utf-8")
        if snip.rel_path.startswith("tests/"):
            test_files.append(snip.rel_path)
        else:
            synth_files.append(snip.rel_path)

    manifest_lines = [
        "[package]",
        'name = "doc_snippet"',
        'version = "0.1.0"',
        'edition = "1.0"',
        "",
        "[build]",
        f"sources = {json.dumps(synth_files)}",
    ]
    if unit.top:
        manifest_lines.append(f'top = "{unit.top}"')
    if unit.compat == "nsl":
        manifest_lines.append('options = ["--compat", "nsl"]')
    if test_files:
        manifest_lines.extend(["", "[test]", f"sources = {json.dumps(test_files)}"])
    if unit.stdlib:
        manifest_lines.extend(["", "[dependencies]"])
        for pkg in unit.stdlib:
            dep_key, rel_pkg_dir = STDLIB_PKG_MAP[pkg]
            manifest_lines.append(f'{dep_key} = {{ path = "{rel_pkg_dir}" }}')

    (ws_dir / "nsx.toml").write_text("\n".join(manifest_lines) + "\n", encoding="utf-8")
    return stdlib_nsx_files, synth_files, test_files


def _verify_expected_compile_error(
    bins: ToolBins, ws_dir: Path, unit: DocCompilationUnit, compile_inputs: list[str]
) -> None:
    """意図的なコンパイルエラー例が期待どおり拒否され、指定エラーコードを返すことを検証する。"""
    cmd = [str(bins.nsxc), "--check", f"--compat={unit.compat}", *compile_inputs]
    res = run_tool(cmd, ws_dir)
    if res.returncode == 0:
        raise AssertionError(
            f"{unit.md_file}:{unit.label} はエラー {unit.expect_compile_error} が期待されましたが成功しました"
        )
    if unit.expect_compile_error != "true" and unit.expect_compile_error not in res.stderr:
        raise AssertionError(
            f"{unit.md_file}:{unit.label} の診断に {unit.expect_compile_error} が含まれません:\n{res.stderr}"
        )


def _verify_positive_unit(
    bins: ToolBins,
    ws_dir: Path,
    unit: DocCompilationUnit,
    compile_inputs: list[str],
    all_inputs: list[str],
) -> None:
    """通常コードブロックに対して nsxc --check・nsx lint --deny-warnings・sim・verify を検証する。"""
    top_args = ["--top", unit.top] if unit.top else []
    chk = run_tool(
        [str(bins.nsxc), "--check", f"--compat={unit.compat}", *top_args, *compile_inputs],
        ws_dir,
    )
    if chk.returncode != 0:
        raise AssertionError(
            f"nsxc --check 失敗 ({unit.md_file}:{unit.label}):\n{chk.stderr}"
        )

    lint = run_tool([str(bins.nsx), "lint", "--deny-warnings"], ws_dir)
    if lint.returncode != 0:
        raise AssertionError(
            f"nsx lint --deny-warnings 失敗 ({unit.md_file}:{unit.label}):\n{lint.stderr}"
        )

    has_sim_mod = any(SIM_DECL_RE.search(s.content) for s in unit.snippets)
    if has_sim_mod:
        sim_chk = run_tool(
            [str(bins.nsxc), "--target", "sim", "--check", f"--compat={unit.compat}", *all_inputs],
            ws_dir,
        )
        if sim_chk.returncode != 0:
            raise AssertionError(
                f"nsxc --target sim --check 失敗 ({unit.md_file}:{unit.label}):\n{sim_chk.stderr}"
            )
        test_res = run_tool([str(bins.nsx), "test", "--max-cycles", "5000"], ws_dir)
        if test_res.returncode != 0:
            raise AssertionError(
                f"nsx test 失敗 ({unit.md_file}:{unit.label}):\n{test_res.stdout}\n{test_res.stderr}"
            )

    if unit.expect_verify_fail:
        ver_bad = run_tool([str(bins.nsx), "verify", "--json", *top_args], ws_dir)
        if ver_bad.returncode == 0:
            raise AssertionError(
                f"nsx verify 違反が期待されましたが SAFE となりました ({unit.md_file}:{unit.label})"
            )
        combined = ver_bad.stdout + "\n" + ver_bad.stderr
        if unit.expect_verify_fail not in combined:
            raise AssertionError(
                f"期待した違反コード {unit.expect_verify_fail} が報告されませんでした:\n{combined}"
            )
    elif unit.verify_prove:
        ver_ok = run_tool([str(bins.nsx), "verify", "--prove", *top_args], ws_dir)
        if ver_ok.returncode != 0:
            raise AssertionError(
                f"nsx verify --prove 失敗 ({unit.md_file}:{unit.label}):\n{ver_ok.stdout}\n{ver_ok.stderr}"
            )


def verify_all_markdown_blocks(bins: ToolBins, md_files: list[Path]) -> tuple[int, int]:
    """全 Markdown ファイルのコードブロックを抽出しコンパイル・Lint・形式検証を実行する。"""
    total_blocks = 0
    total_units = 0
    for md_path in md_files:
        units, count = extract_units_from_markdown(md_path)
        total_blocks += count
        for unit in units:
            total_units += 1
            with tempfile.TemporaryDirectory(prefix="nsx_doc_unit_") as td:
                ws_dir = Path(td)
                stdlib_files, synth_rel, test_rel = _materialize_unit_workspace(
                    ws_dir, unit, bins.repo_root
                )
                synth_abs = [*stdlib_files, *(str(ws_dir / r) for r in synth_rel)]
                all_abs = [*synth_abs, *(str(ws_dir / r) for r in test_rel)]
                if unit.expect_compile_error:
                    _verify_expected_compile_error(bins, ws_dir, unit, synth_abs)
                else:
                    _verify_positive_unit(bins, ws_dir, unit, synth_abs, all_abs)
    if total_blocks == 0:
        raise AssertionError("検証対象の .nsx コードブロックが1件も見つかりませんでした")
    return total_blocks, total_units


def _validate_virtual_file_entry(entry: object, context: str) -> str:
    """#project JSON 内の単一 files 要素のスキーマと相対パスの安全性を検証する。"""
    if not isinstance(entry, dict):
        raise AssertionError(f"files 要素がオブジェクトではありません ({context})")
    rel_p, content = entry.get("path"), entry.get("content")
    if not isinstance(rel_p, str) or not rel_p or not isinstance(content, str):
        raise AssertionError(f"files 要素の path/content が不正です ({context})")
    norm = Path(rel_p)
    if norm.is_absolute() or ".." in norm.parts:
        raise AssertionError(f"危険な仮想ファイルパスが含まれています ({context}): {rel_p}")
    return rel_p


def decode_studio_payload(payload_b64: str, context: str) -> dict[str, object]:
    """パディングなし Base64URL + Raw DEFLATE (wbits=-15) の #project ペイロードを復号・検証する。"""
    if not payload_b64 or "=" in payload_b64 or not B64URL_UNPADDED_RE.fullmatch(payload_b64):
        raise AssertionError(f"不正な Base64URL ペイロード形式です ({context}): {payload_b64!r}")
    pad_len = (4 - (len(payload_b64) % 4)) % 4
    compressed = base64.urlsafe_b64decode(payload_b64 + ("=" * pad_len))
    obj = json.loads(zlib.decompress(compressed, -15).decode("utf-8"))
    if not isinstance(obj, dict) or obj.get("v") != 1:
        raise AssertionError(f"#project JSON のバージョン v=1 が不正です ({context}): {obj!r}")
    files = obj.get("files")
    if not isinstance(files, list) or not files:
        raise AssertionError(f"#project JSON の files 配列が空です ({context})")
    file_paths = [_validate_virtual_file_entry(entry, context) for entry in files]
    active = obj.get("activeFile")
    if not isinstance(active, str) or active not in file_paths:
        raise AssertionError(f"activeFile={active!r} が files 内に存在しません ({context})")
    autorun = obj.get("autorun")
    if autorun is not None and autorun not in VALID_AUTORUNS:
        raise AssertionError(f"未知の autorun={autorun!r} が指定されています ({context})")
    return obj


def _verify_single_studio_project(
    bins: ToolBins, rec: StudioLinkRecord, payload: dict[str, object]
) -> None:
    """復号した Web Studio マルチファイルプロジェクトを nsxc / nsx verify / nsx sim で実機検証する。"""
    context = f"{rec.html_file.name} ({payload.get('title', '')})"
    top_name = str(payload.get("top") or "")
    autorun = str(payload.get("autorun") or "")
    files = payload["files"]
    assert isinstance(files, list)

    with tempfile.TemporaryDirectory(prefix="nsx_studio_link_") as td:
        ws_dir = Path(td)
        entry_nsx: list[str] = []
        for item in files:
            assert isinstance(item, dict)
            rel_p = str(item["path"])
            dst = ws_dir / rel_p
            dst.parent.mkdir(parents=True, exist_ok=True)
            dst.write_text(str(item["content"]), encoding="utf-8")
            if rel_p.endswith((".nsx", ".nsl")):
                entry_nsx.append(str(dst))

        if not entry_nsx:
            raise AssertionError(f"#project 内に .nsx/.nsl ファイルがありません ({context})")
        target_mode = "sim" if autorun == "sim" else "synth"
        top_args = ["--top", top_name] if top_name else []
        chk = run_tool(
            [str(bins.nsxc), "--target", target_mode, "--check", *top_args, *entry_nsx],
            ws_dir,
        )
        if chk.returncode != 0:
            raise AssertionError(f"Studio リンクのコンパイル失敗 ({context}):\n{chk.stderr}")

        if autorun == "verify":
            _check_studio_autorun_verify(bins, ws_dir, rec, top_args, entry_nsx, context)
        elif autorun == "sim":
            sim_res = run_tool(
                [str(bins.nsx), "sim", *top_args, "--max-cycles", "5000", *entry_nsx],
                ws_dir,
            )
            if sim_res.returncode != 0:
                raise AssertionError(
                    f"Studio リンクの sim 実行失敗 ({context}):\n{sim_res.stdout}\n{sim_res.stderr}"
                )


def _check_studio_autorun_verify(
    bins: ToolBins,
    ws_dir: Path,
    rec: StudioLinkRecord,
    top_args: list[str],
    entry_nsx: list[str],
    context: str,
) -> None:
    """autorun='verify' の Studio リンクについて期待される VIOLATED または SAFE/PROVED を検証する。"""
    expect = rec.expect_verify
    if expect.startswith("VIOLATED"):
        expected_code = expect.split(":", 1)[1] if ":" in expect else ""
        res = run_tool([str(bins.nsx), "verify", "--json", *top_args, *entry_nsx], ws_dir)
        if res.returncode == 0:
            raise AssertionError(f"Studio verify リンクで違反が期待されましたが成功しました ({context})")
        if expected_code and expected_code not in (res.stdout + res.stderr):
            raise AssertionError(
                f"Studio verify リンクで期待コード {expected_code} が未検出 ({context}):\n{res.stdout}"
            )
        return
    extra = ["--prove"] if expect == "PROVED" else []
    res = run_tool([str(bins.nsx), "verify", *extra, *top_args, *entry_nsx], ws_dir)
    if res.returncode != 0:
        raise AssertionError(
            f"Studio verify リンクが失敗しました ({context}):\n{res.stdout}\n{res.stderr}"
        )


def resolve_dist_directory(
    docs_dir: Path, explicit_dist: str | None, check_build: bool, skip_dist: bool
) -> Path | None:
    """オプションと docs/node_modules の導入状態に応じて検証対象の dist ディレクトリを解決する。"""
    if explicit_dist:
        dist_path = Path(explicit_dist).resolve()
        if not dist_path.is_dir():
            raise AssertionError(f"指定された --dist ディレクトリが存在しません: {dist_path}")
        return dist_path
    if skip_dist:
        return None
    default_dist = docs_dir / ".vitepress" / "dist"
    has_node_modules = (docs_dir / "node_modules").is_dir()
    if not check_build and not has_node_modules:
        return None
    if default_dist.is_dir():
        return default_dist
    npm_bin = shutil.which("npm")
    if not npm_bin:
        if check_build:
            raise AssertionError("--check-build が指定されましたが npm が PATH に見つかりません")
        return None
    build_res = run_tool([npm_bin, "--prefix", str(docs_dir), "run", "build"], docs_dir.parent)
    if build_res.returncode != 0 or not default_dist.is_dir():
        raise AssertionError(
            f"VitePress ビルドに失敗しました:\n{build_res.stdout}\n{build_res.stderr}"
        )
    return default_dist


def verify_built_dist_links(bins: ToolBins, dist_dir: Path) -> int:
    """生成済み静的 HTML 群の Shiki ハイライト出力と全 #project= リンクを検査する。"""
    html_files = sorted(dist_dir.rglob("*.html"))
    if not html_files:
        raise AssertionError(f"{dist_dir} 配下に生成 HTML ファイルが存在しません")

    records: list[StudioLinkRecord] = []
    shiki_pages = 0
    tutorial_htmls = sorted((dist_dir / "tutorial").glob("*.html"))
    if len(tutorial_htmls) < 6:
        raise AssertionError(
            f"チュートリアル HTML 生成数が不足しています (期待 >= 6, 実際 {len(tutorial_htmls)})"
        )

    for html_path in html_files:
        parser = StudioAnchorExtractor()
        parser.feed(html_path.read_text(encoding="utf-8"))
        if parser.has_shiki_code:
            shiki_pages += 1
        if html_path.parent.name == "tutorial" and not parser.links:
            raise AssertionError(f"チュートリアルページに #project= リンクがありません: {html_path}")
        for href, expect_ver in parser.links:
            payload_b64 = href.split("#project=", 1)[1]
            records.append(
                StudioLinkRecord(
                    html_file=html_path,
                    href=href,
                    payload_b64=payload_b64,
                    expect_verify=expect_ver,
                )
            )

    if shiki_pages == 0:
        raise AssertionError("Shiki 構文ハイライト済みのコードブロックが生成 HTML に見当たりません")
    if not records:
        raise AssertionError("生成 HTML 内に #project= Web Studio リンクが1件も見つかりません")

    for rec in records:
        payload = decode_studio_payload(rec.payload_b64, str(rec.html_file))
        _verify_single_studio_project(bins, rec, payload)
    return len(records)


def parse_cli_args(argv: list[str]) -> argparse.Namespace:
    """コマンドライン引数を解析する。"""
    ap = argparse.ArgumentParser(description="Verify docs/ .nsx blocks and Web Studio links.")
    ap.add_argument("--nsx", required=True, help="Path to nsx executable")
    ap.add_argument("--nsxc", required=True, help="Path to nsxc executable")
    ap.add_argument("--docs-dir", default=str(REPO_ROOT / "docs"), help="Path to docs/ directory")
    ap.add_argument("--dist", default=None, help="Path to built VitePress dist directory")
    ap.add_argument(
        "--check-build",
        action="store_true",
        help="Build VitePress site if dist is missing and verify all #project= links",
    )
    ap.add_argument(
        "--skip-dist",
        action="store_true",
        help="Verify Markdown code blocks only without checking VitePress HTML output",
    )
    return ap.parse_args(argv)


def main(argv: list[str] | None = None) -> int:
    """ドキュメント検証のエントリポイント。"""
    args = parse_cli_args(argv if argv is not None else sys.argv[1:])
    nsx_bin = Path(args.nsx).resolve()
    nsxc_bin = Path(args.nsxc).resolve()
    docs_dir = Path(args.docs_dir).resolve()
    if not nsx_bin.is_file():
        raise AssertionError(f"nsx 実行ファイルが見つかりません: {nsx_bin}")
    if not nsxc_bin.is_file():
        raise AssertionError(f"nsxc 実行ファイルが見つかりません: {nsxc_bin}")

    bins = ToolBins(nsx=nsx_bin, nsxc=nsxc_bin, repo_root=REPO_ROOT)
    md_files = verify_required_pages(docs_dir)
    block_count, unit_count = verify_all_markdown_blocks(bins, md_files)

    dist_dir = resolve_dist_directory(docs_dir, args.dist, args.check_build, args.skip_dist)
    if dist_dir is not None:
        link_count = verify_built_dist_links(bins, dist_dir)
        print(
            f"OK: verified {len(md_files)} docs pages, {block_count} .nsx blocks "
            f"({unit_count} units), and {link_count} Web Studio #project= links."
        )
    else:
        print(
            f"OK: verified {len(md_files)} docs pages and {block_count} .nsx blocks "
            f"({unit_count} units) [dist HTML check skipped]."
        )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
