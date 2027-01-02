#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""E2E verification for multi-OS installed NSX packages, VSIX archive, and Pages site (#181)."""
from __future__ import annotations

import argparse
from dataclasses import dataclass
import json
import os
from pathlib import Path
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import threading
from typing import BinaryIO
import xml.etree.ElementTree as ET
import zipfile

REPO_ROOT = Path(__file__).resolve().parents[2]
DEFAULT_LSP_TIMEOUT_SEC = 30.0


@dataclass(frozen=True)
class InstallLayout:
    """Configured CMake install directories relative to prefix (or absolute overrides)."""

    bindir: str = "bin"
    datadir: str = "share"
    docdir: str = "share/doc/nsx-lang"
    lsp_timeout_sec: float = DEFAULT_LSP_TIMEOUT_SEC

    def bin_dir(self, prefix: Path) -> Path:
        p = Path(self.bindir)
        return p if p.is_absolute() else (prefix / p)

    def nsx_share_dir(self, prefix: Path) -> Path:
        p = Path(self.datadir)
        base = p if p.is_absolute() else (prefix / p)
        return base / "nsx"

    def doc_dir(self, prefix: Path) -> Path:
        p = Path(self.docdir)
        return p if p.is_absolute() else (prefix / p)


def resolve_version(cli_ver: str | None) -> str:
    """Resolve expected NSX package version from CLI argument or top-level VERSION file."""
    if cli_ver and cli_ver.strip():
        return cli_ver.strip()
    return (REPO_ROOT / "VERSION").read_text(encoding="utf-8").strip()


def make_isolated_env(work_dir: Path) -> dict[str, str]:
    """Build a minimal OS environment without build-tree or SDK PATH entries."""
    if os.name == "nt":
        sys_root = os.environ.get("SystemRoot") or os.environ.get("WINDIR") or r"C:\Windows"
        env = {
            "SystemRoot": sys_root,
            "WINDIR": sys_root,
            "PATH": f"{sys_root}\\System32;{sys_root}",
            "PATHEXT": os.environ.get("PATHEXT", ".COM;.EXE;.BAT;.CMD"),
            "TEMP": str(work_dir),
            "TMP": str(work_dir),
            "USERPROFILE": str(work_dir),
        }
        if "COMSPEC" in os.environ:
            env["COMSPEC"] = os.environ["COMSPEC"]
        return env
    return {
        "HOME": str(work_dir),
        "PATH": "/usr/bin:/bin",
        "TMPDIR": str(work_dir),
        "LC_ALL": "C.UTF-8",
    }


def run_cmd(
    cmd: list[str], cwd: Path, env: dict[str, str] | None = None
) -> subprocess.CompletedProcess[str]:
    """Run a command capturing stdout/stderr and asserting exit code 0."""
    res = subprocess.run(cmd, cwd=cwd, env=env, capture_output=True, text=True, check=False)
    if res.returncode != 0:
        raise AssertionError(
            f"Command failed (rc={res.returncode}) in {cwd}: {' '.join(cmd)}\n"
            f"stdout:\n{res.stdout}\nstderr:\n{res.stderr}"
        )
    return res


def _write_jsonrpc_frame(stream: BinaryIO, message: dict[str, object]) -> None:
    """Serialize and flush a single LSP Content-Length JSON-RPC 2.0 frame."""
    payload = json.dumps(message, separators=(",", ":")).encode("utf-8")
    header = f"Content-Length: {len(payload)}\r\n\r\n".encode("ascii")
    stream.write(header + payload)
    stream.flush()


def _read_jsonrpc_response(
    stream: BinaryIO, expected_id: int, stderr_stream: BinaryIO | None
) -> dict[str, object]:
    """Read LSP frames until the response matching expected_id arrives."""
    while True:
        body_len = -1
        while True:
            raw_line = stream.readline()
            if not raw_line:
                err_txt = (
                    stderr_stream.read().decode("utf-8", errors="replace")
                    if stderr_stream
                    else ""
                )
                raise AssertionError(f"Unexpected EOF waiting for LSP id={expected_id}: {err_txt}")
            text_line = raw_line.decode("ascii").rstrip("\r\n")
            if not text_line:
                break
            if text_line.lower().startswith("content-length:"):
                body_len = int(text_line.split(":", 1)[1].strip())
        if body_len < 0:
            raise AssertionError("LSP frame missing Content-Length header")
        body = stream.read(body_len)
        if len(body) != body_len:
            raise AssertionError("Truncated LSP frame body")
        parsed = json.loads(body.decode("utf-8"))
        if parsed.get("id") == expected_id:
            return parsed


def _assert_lsp_initialize_result(init_msg: dict[str, object], expected_version: str) -> None:
    """Validate capabilities and serverInfo in the nsxd initialize response."""
    result = init_msg.get("result")
    if not isinstance(result, dict):
        raise AssertionError(f"Missing initialize result: {init_msg!r}")
    caps = result.get("capabilities")
    if not isinstance(caps, dict):
        raise AssertionError(f"Missing server capabilities: {result!r}")
    required_caps = (
        "hoverProvider",
        "definitionProvider",
        "referencesProvider",
        "documentSymbolProvider",
        "documentFormattingProvider",
        "documentRangeFormattingProvider",
    )
    missing = [key for key in required_caps if caps.get(key) is not True]
    if missing:
        raise AssertionError(f"Missing true capability flags {missing} in {caps!r}")
    server_info = result.get("serverInfo")
    if server_info != {"name": "nsxd", "version": expected_version}:
        raise AssertionError(f"Unexpected serverInfo: {server_info!r} (expected {expected_version!r})")


def _probe_lsp_hover(
    stdin_stream: BinaryIO,
    stdout_stream: BinaryIO,
    stderr_stream: BinaryIO | None,
    cwd: Path,
) -> None:
    """Open an in-memory NSX buffer and assert resolved 8-bit hover feedback."""
    uri = (cwd / "lsp_probe.nsx").resolve().as_uri()
    _write_jsonrpc_frame(
        stdin_stream,
        {
            "jsonrpc": "2.0",
            "method": "textDocument/didOpen",
            "params": {
                "textDocument": {
                    "uri": uri,
                    "languageId": "nsx",
                    "version": 1,
                    "text": "declare P { input x[8]; output y[8]; }\nmodule P { y = x; }\n",
                }
            },
        },
    )
    _write_jsonrpc_frame(
        stdin_stream,
        {
            "jsonrpc": "2.0",
            "id": 2,
            "method": "textDocument/hover",
            "params": {
                "textDocument": {"uri": uri},
                "position": {"line": 1, "character": 11},
            },
        },
    )
    hover_msg = _read_jsonrpc_response(stdout_stream, 2, stderr_stream)
    hover_res = hover_msg.get("result")
    contents = hover_res.get("contents") if isinstance(hover_res, dict) else None
    hover_val = contents.get("value", "") if isinstance(contents, dict) else ""
    if "`8`-bit `unsigned`" not in hover_val:
        raise AssertionError(f"Unexpected hover response from installed nsxd: {hover_msg!r}")


def _terminate_process_tree(proc: subprocess.Popen[bytes]) -> None:
    """Kill proc (and its POSIX process group when started in a new session) to unblock pipe reads."""
    if proc.poll() is not None:
        return
    if os.name != "nt":
        try:
            os.killpg(proc.pid, signal.SIGKILL)
            return
        except ProcessLookupError:
            return
        except OSError:
            pass
    try:
        proc.kill()
    except OSError:
        pass


def _run_lsp_exchange(
    proc: subprocess.Popen[bytes],
    expected_version: str,
    cwd: Path,
    probe_hover: bool,
    timeout_sec: float,
) -> None:
    """Execute the initialize -> optional hover -> shutdown -> exit exchange on an active process."""
    assert proc.stdin is not None and proc.stdout is not None
    _write_jsonrpc_frame(
        proc.stdin,
        {
            "jsonrpc": "2.0",
            "id": 1,
            "method": "initialize",
            "params": {"processId": None, "rootUri": None, "capabilities": {}},
        },
    )
    _assert_lsp_initialize_result(
        _read_jsonrpc_response(proc.stdout, 1, proc.stderr), expected_version
    )
    _write_jsonrpc_frame(proc.stdin, {"jsonrpc": "2.0", "method": "initialized", "params": {}})
    if probe_hover:
        _probe_lsp_hover(proc.stdin, proc.stdout, proc.stderr, cwd)

    _write_jsonrpc_frame(proc.stdin, {"jsonrpc": "2.0", "id": 99, "method": "shutdown"})
    shut_msg = _read_jsonrpc_response(proc.stdout, 99, proc.stderr)
    if "result" not in shut_msg or shut_msg["result"] is not None:
        raise AssertionError(f"Unexpected shutdown response: {shut_msg!r}")

    _write_jsonrpc_frame(proc.stdin, {"jsonrpc": "2.0", "method": "exit"})
    rc = proc.wait(timeout=min(10.0, max(1.0, timeout_sec)))
    if rc != 0:
        raise AssertionError(f"Expected nsxd exit status 0 after shutdown+exit, got {rc}")


def verify_lsp_session(
    nsxd_cmd: list[str],
    expected_version: str,
    cwd: Path,
    env: dict[str, str] | None = None,
    probe_hover: bool = False,
    timeout_sec: float = DEFAULT_LSP_TIMEOUT_SEC,
) -> None:
    """Verify nsxd over real LSP JSON-RPC with a hard watchdog deadline on stdio reads."""
    proc = subprocess.Popen(
        nsxd_cmd,
        cwd=cwd,
        env=env,
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        start_new_session=(os.name != "nt"),
    )
    assert proc.stdin is not None and proc.stdout is not None
    timed_out = threading.Event()

    def _on_deadline() -> None:
        timed_out.set()
        _terminate_process_tree(proc)

    watchdog = threading.Timer(timeout_sec, _on_deadline)
    watchdog.daemon = True
    watchdog.start()
    try:
        _run_lsp_exchange(proc, expected_version, cwd, probe_hover, timeout_sec)
    except Exception as exc:
        if timed_out.is_set():
            raise TimeoutError(
                f"LSP stdio session timed out after {timeout_sec:.1f}s: {' '.join(nsxd_cmd)}"
            ) from exc
        raise
    finally:
        watchdog.cancel()
        if proc.poll() is None:
            _terminate_process_tree(proc)
            proc.wait(timeout=5.0)
        proc.stdin.close()
        proc.stdout.close()
        if proc.stderr:
            proc.stderr.close()
    if timed_out.is_set():
        raise TimeoutError(
            f"LSP stdio session timed out after {timeout_sec:.1f}s: {' '.join(nsxd_cmd)}"
        )


def _verify_installed_files(
    prefix: Path,
    exe_sfx: str,
    require_firtool: bool,
    layout: InstallLayout,
) -> bool:
    """Verify installed bindir, datadir/nsx, and docdir layout."""
    bin_dir = layout.bin_dir(prefix)
    missing_bins = [
        str(bin_dir / f"{tool}{exe_sfx}")
        for tool in ("nsx", "nsxc", "nsxd", "nsx-opt")
        if not (bin_dir / f"{tool}{exe_sfx}").is_file()
    ]
    if missing_bins:
        raise AssertionError(f"Missing installed binaries: {missing_bins}")
    has_bundled_firtool = (bin_dir / f"firtool{exe_sfx}").is_file()
    if require_firtool and not has_bundled_firtool:
        raise AssertionError(f"Missing bundled firtool binary: {bin_dir / f'firtool{exe_sfx}'}")

    nsx_share = layout.nsx_share_dir(prefix)
    editors_dir = nsx_share / "editors"
    for rel_editor in ("vim/syntax/nsx.vim", "emacs/nsx-mode.el"):
        if not (editors_dir / rel_editor).is_file():
            raise AssertionError(f"Missing packaged editor integration file: {editors_dir / rel_editor}")
    for rel_ai in (
        "skills/nsx-design/SKILL.md",
        "skills/nsx-design/references/syntax-and-patterns.md",
        "skills/nsx-design/references/diagnostics-and-mcp.md",
        "plugins/nsx/plugin.json",
        "plugins/nsx/.claude-plugin/plugin.json",
        "plugins/nsx/.mcp.json",
        "plugins/nsx/mcp_config.json",
        "plugins/nsx/skills/nsx-design/SKILL.md",
        "plugins/nsx/skills/nsx-design/references/syntax-and-patterns.md",
        "plugins/nsx/skills/nsx-design/references/diagnostics-and-mcp.md",
    ):
        if not (nsx_share / rel_ai).is_file():
            raise AssertionError(f"Missing packaged AI integration file: {nsx_share / rel_ai}")

    doc_dir = layout.doc_dir(prefix)
    missing_docs = [
        name
        for name in ("LICENSE.md", "NOTICE.md", "README.md", "THIRD_PARTY_NOTICES.md")
        if not (doc_dir / name).is_file()
    ]
    if missing_docs:
        raise AssertionError(f"Missing installed legal/doc files in {doc_dir}: {missing_docs}")
    notices = (doc_dir / "THIRD_PARTY_NOTICES.md").read_text(encoding="utf-8")
    if "](../LICENSE.md)" in notices or "](../NOTICE.md)" in notices:
        raise AssertionError("Installed THIRD_PARTY_NOTICES.md still contains ../ relative links")
    required_tokens = ("](LICENSE.md)", "](NOTICE.md)", "`nsxd`", "`vscode-nsx`", "VitePress")
    missing_tokens = [tok for tok in required_tokens if tok not in notices]
    if missing_tokens:
        raise AssertionError(f"Installed THIRD_PARTY_NOTICES.md missing tokens: {missing_tokens}")
    return has_bundled_firtool


def _verify_installed_multipackage_workflow(
    nsx_exe: Path, work_dir: Path, env: dict[str, str]
) -> None:
    """Test installed nsx Edition 1.1 multi-package resolution, verify --prove, and test."""
    lib_dir = work_dir / "lib_delay"
    (lib_dir / "src").mkdir(parents=True)
    (lib_dir / "nsx.toml").write_text(
        "# SPDX-License-Identifier: Apache-2.0\n"
        '[package]\nname = "lib_delay"\nversion = "0.1.0"\nedition = "1.1"\n\n'
        '[build]\nsources = ["src/delay.nsx"]\ntop = "Pipe2FF"\n',
        encoding="utf-8",
    )
    (lib_dir / "src" / "delay.nsx").write_text(
        "// SPDX-License-Identifier: Apache-2.0\n"
        "pub declare Pipe2FF<T = bit<8>> {\n"
        "    input T d;\n"
        "    output T q;\n"
        "}\n"
        "pub module Pipe2FF<T = bit<8>> {\n"
        "    T reg s0 = T'(0);\n"
        "    T reg s1 = T'(0);\n"
        "    s0 := d;\n"
        "    s1 := s0;\n"
        "    q = s1;\n"
        "}\n",
        encoding="utf-8",
    )
    run_cmd([str(nsx_exe), "fmt"], lib_dir, env=env)
    run_cmd([str(nsx_exe), "fmt", "--check"], lib_dir, env=env)
    run_cmd([str(nsx_exe), "lint", "--deny-warnings"], lib_dir, env=env)
    run_cmd([str(nsx_exe), "verify", "--prove"], lib_dir, env=env)

    consumer_dir = work_dir / "delay_consumer"
    (consumer_dir / "src").mkdir(parents=True)
    (consumer_dir / "tests").mkdir(parents=True)
    lib_path_toml = lib_dir.resolve().as_posix()
    (consumer_dir / "nsx.toml").write_text(
        "# SPDX-License-Identifier: Apache-2.0\n"
        '[package]\nname = "delay_consumer"\nversion = "0.1.0"\nedition = "1.1"\n\n'
        '[build]\nsources = ["src/top.nsx"]\ntop = "DelayWrap"\n\n'
        '[test]\nsources = ["tests/tb.nsx"]\n\n'
        f'[dependencies]\nlib_delay = {{ path = "{lib_path_toml}" }}\n',
        encoding="utf-8",
    )
    (consumer_dir / "src" / "top.nsx").write_text(
        "// SPDX-License-Identifier: Apache-2.0\n"
        "import lib_delay::Pipe2FF;\n\n"
        "declare DelayWrap { input din[8]; output dout[8]; }\n"
        "module DelayWrap {\n"
        "    Pipe2FF<bit<8>> u;\n"
        "    u.d = din;\n"
        "    dout = u.q;\n"
        "}\n",
        encoding="utf-8",
    )
    (consumer_dir / "tests" / "tb.nsx").write_text(
        "// SPDX-License-Identifier: Apache-2.0\n"
        "declare TbDelayWrap simulation {}\n"
        "module TbDelayWrap {\n"
        "    DelayWrap dut;\n"
        "    reg cyc[4] = 4'd0;\n"
        "    dut.din = 8'hA5;\n"
        "    cyc := cyc + 4'd1;\n"
        "    if (cyc == 4'd4) {\n"
        "        if (dut.dout != 8'hA5) _stop();\n"
        "        _finish();\n"
        "    }\n"
        "}\n",
        encoding="utf-8",
    )
    run_cmd([str(nsx_exe), "check"], consumer_dir, env=env)
    run_cmd([str(nsx_exe), "verify", "--prove"], consumer_dir, env=env)
    run_cmd([str(nsx_exe), "test"], consumer_dir, env=env)
    if (lib_dir / "target").exists():
        raise AssertionError("Consumer build polluted dependency lib_delay with target/")


def _is_executable_self_contained(exe_path: Path, env: dict[str, str]) -> bool:
    """Return True if exe_path --version succeeds in the isolated environment."""
    if not exe_path.is_file():
        return False
    probe = subprocess.run(
        [str(exe_path), "--version"], capture_output=True, text=True, env=env, check=False
    )
    return probe.returncode == 0


def verify_installed_prefix(
    prefix: Path,
    expected_version: str,
    require_firtool: bool = False,
    can_build_sv: bool = False,
    layout: InstallLayout = InstallLayout(),
    startup_only: bool = False,
) -> None:
    """Verify an installed NSX prefix end-to-end in an isolated clean environment."""
    exe_sfx = ".exe" if os.name == "nt" else ""
    has_bundled_firtool = _verify_installed_files(prefix, exe_sfx, require_firtool, layout)

    bin_dir = layout.bin_dir(prefix)
    nsx_exe = bin_dir / f"nsx{exe_sfx}"
    nsxc_exe = bin_dir / f"nsxc{exe_sfx}"
    nsxd_exe = bin_dir / f"nsxd{exe_sfx}"
    nsx_opt_exe = bin_dir / f"nsx-opt{exe_sfx}"
    firtool_exe = bin_dir / f"firtool{exe_sfx}"

    with tempfile.TemporaryDirectory(prefix="nsx_pkg_work_") as td:
        work_dir = Path(td)
        env = make_isolated_env(work_dir)

        for tool_name, exe_path in (("nsx", nsx_exe), ("nsxc", nsxc_exe), ("nsxd", nsxd_exe)):
            ver_out = run_cmd([str(exe_path), "--version"], work_dir, env=env).stdout.strip()
            if ver_out != f"{tool_name} {expected_version}":
                raise AssertionError(
                    f"Unexpected {tool_name} --version: {ver_out!r} != '{tool_name} {expected_version}'"
                )
        run_cmd([str(nsx_opt_exe), "--help"], work_dir, env=env)
        if require_firtool or (has_bundled_firtool and startup_only):
            run_cmd([str(firtool_exe), "--version"], work_dir, env=env)

        if startup_only:
            verify_lsp_session(
                [str(nsxd_exe), "--stdio"],
                expected_version=expected_version,
                cwd=work_dir,
                env=env,
                probe_hover=False,
                timeout_sec=layout.lsp_timeout_sec,
            )
            return

        run_cmd([str(nsx_exe), "new", "demo"], work_dir, env=env)
        demo_dir = work_dir / "demo"
        run_cmd([str(nsx_exe), "check"], demo_dir, env=env)
        run_cmd([str(nsx_exe), "fmt", "--check"], demo_dir, env=env)
        should_test_sv = (
            require_firtool
            or (has_bundled_firtool and _is_executable_self_contained(firtool_exe, env))
            or (not has_bundled_firtool and can_build_sv)
        )
        if should_test_sv:
            run_cmd([str(nsx_exe), "build"], demo_dir, env=env)
            sv_txt = (demo_dir / "target" / "demo.sv").read_text(encoding="utf-8")
            if "module main" not in sv_txt:
                raise AssertionError("Expected 'module main' in generated target/demo.sv")

        _verify_installed_multipackage_workflow(nsx_exe, work_dir, env)
        verify_lsp_session(
            [str(nsxd_exe), "--stdio"],
            expected_version=expected_version,
            cwd=work_dir,
            env=env,
            probe_hover=True,
            timeout_sec=layout.lsp_timeout_sec,
        )


def _verify_vsix_manifest_xml(vsix_xml: str, expected_manifest_ver: str) -> None:
    """Parse extension.vsixmanifest XML and validate Metadata/Identity attributes."""
    try:
        root = ET.fromstring(vsix_xml)
    except ET.ParseError as exc:
        raise AssertionError(f"Malformed XML in extension.vsixmanifest: {exc}") from exc
    identity = root.find("./{*}Metadata/{*}Identity")
    if identity is None:
        identity = root.find("./Metadata/Identity")
    if identity is None:
        raise AssertionError("Missing Metadata/Identity element in extension.vsixmanifest")
    actual_id = identity.attrib.get("Id")
    actual_ver = identity.attrib.get("Version")
    if actual_id != "vscode-nsx" or actual_ver != expected_manifest_ver:
        raise AssertionError(
            f"Unexpected VSIX Identity attributes: Id={actual_id!r}, "
            f"Version={actual_ver!r} (expected Id='vscode-nsx', Version={expected_manifest_ver!r})"
        )


def verify_vsix_archive(vsix_path: Path, expected_version: str) -> None:
    """Verify a packaged vscode-nsx .vsix OPC archive and its stamped metadata."""
    if not vsix_path.is_file():
        raise AssertionError(f"VSIX archive not found: {vsix_path}")
    m = re.match(r"^(\d+\.\d+\.\d+)", expected_version)
    if not m:
        raise AssertionError(f"Expected MAJOR.MINOR.PATCH prefix in {expected_version!r}")
    expected_manifest_ver = m.group(1)

    required_entries = (
        "[Content_Types].xml",
        "extension.vsixmanifest",
        "extension/package.json",
        "extension/README.md",
        "extension/LICENSE.md",
        "extension/NOTICE.md",
        "extension/THIRD_PARTY_NOTICES.md",
        "extension/language-configuration.json",
        "extension/nsx-toml.language-configuration.json",
        "extension/syntaxes/nsx.tmLanguage.json",
        "extension/syntaxes/nsx-toml.tmLanguage.json",
        "extension/dist/extension.js",
        "extension/dist/webview.js",
        "extension/dist/webview.css",
    )
    with zipfile.ZipFile(vsix_path, "r") as zf:
        names = set(zf.namelist())
        for req in required_entries:
            if req not in names:
                raise AssertionError(f"Missing required entry in {vsix_path.name}: {req}")
        for entry in names:
            if "node_modules/" in entry:
                raise AssertionError(f"Unexpected node_modules bloat in VSIX: {entry}")
        pkg_data = json.loads(zf.read("extension/package.json").decode("utf-8"))
        if pkg_data.get("name") != "vscode-nsx" or pkg_data.get("version") != expected_manifest_ver:
            raise AssertionError(
                f"Unexpected VSIX package.json metadata: name={pkg_data.get('name')!r}, "
                f"version={pkg_data.get('version')!r} (expected {expected_manifest_ver!r})"
            )
        _verify_vsix_manifest_xml(zf.read("extension.vsixmanifest").decode("utf-8"), expected_manifest_ver)
        notices = zf.read("extension/THIRD_PARTY_NOTICES.md").decode("utf-8")
        if "](../LICENSE.md)" in notices or "](LICENSE.md)" not in notices:
            raise AssertionError("extension/THIRD_PARTY_NOTICES.md links were not rewritten flat")


def verify_repo_pages_and_workflow_configs(repo_root: Path) -> None:
    """Verify VitePress base/StudioLink settings, Pages workflow, and link verifier self-test."""
    vp_cfg = (repo_root / "docs" / ".vitepress" / "config.mts").read_text(encoding="utf-8")
    if "NSX_PAGES_BASE" not in vp_cfg or "'./studio/'" not in vp_cfg:
        raise AssertionError("docs/.vitepress/config.mts must support NSX_PAGES_BASE and default './studio/'")
    studio_vue = (
        repo_root / "docs" / ".vitepress" / "theme" / "components" / "StudioLink.vue"
    ).read_text(encoding="utf-8")
    if "'../studio/'" in studio_vue:
        raise AssertionError("StudioLink.vue must not default to parent-escaping '../studio/'")

    deploy_wf = (repo_root / ".github" / "workflows" / "deploy-pages.yml").read_text(encoding="utf-8")
    for req_token in (
        "SPDX-License-Identifier: Apache-2.0",
        "scripts/build_pages_site.py",
        "actions/upload-pages-artifact@v4",
        "actions/deploy-pages@v4",
        "--verify-playwright",
    ):
        if req_token not in deploy_wf:
            raise AssertionError(f"deploy-pages.yml missing required token: {req_token}")

    sys.path.insert(0, str(repo_root / "scripts"))
    import build_pages_site  # type: ignore[import-not-found]

    assert build_pages_site.normalize_base_path("") == "/"
    assert build_pages_site.normalize_base_path("nsx-lang") == "/nsx-lang/"
    assert build_pages_site.normalize_base_path("/nsx-lang/") == "/nsx-lang/"

    with tempfile.TemporaryDirectory(prefix="nsx_pages_selftest_") as td:
        site = Path(td) / "_site"
        for rel in (
            ".nojekyll",
            "LICENSE.md",
            "NOTICE.md",
            *build_pages_site.EXPECTED_STUDIO_FILES,
        ):
            p = site / rel
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_text("ok\n", encoding="utf-8")
        flat_notice = "[LICENSE.md](LICENSE.md) and [NOTICE.md](NOTICE.md)\n"
        (site / "THIRD_PARTY_NOTICES.md").write_text(flat_notice, encoding="utf-8")
        (site / "studio" / "THIRD_PARTY_NOTICES.md").write_text(flat_notice, encoding="utf-8")

        for doc_rel in build_pages_site.EXPECTED_DOC_HTMLS:
            html_p = site / doc_rel
            html_p.parent.mkdir(parents=True, exist_ok=True)
            depth = doc_rel.count("/")
            prefix = "../" * depth if depth > 0 else "./"
            html_p.write_text(
                f'<html><body><a class="nsx-studio-btn" href="{prefix}studio/#project=abc">Open</a>'
                f'<a href="/nsx-lang/index.html">Home</a></body></html>\n',
                encoding="utf-8",
            )

        pages, links = build_pages_site.verify_assembled_site(site, "/nsx-lang/")
        expected_n = len(build_pages_site.EXPECTED_DOC_HTMLS)
        assert pages == expected_n and links == expected_n

        # Version gating guard: v1.0.x hides Modern NSX/RISC-V/patterns (54 pages); v1.1+ exposes them (84 pages) while keeping stdlib unpublished.
        assert len(build_pages_site.expected_doc_htmls_for_version("1.0.0")) == 54
        v1_1_htmls = build_pages_site.expected_doc_htmls_for_version("1.1.0")
        assert len(v1_1_htmls) == 84
        assert "stdlib/index.html" not in v1_1_htmls
        leaked_caught = False
        try:
            build_pages_site.verify_assembled_site(site, "/nsx-lang/", doc_version="1.0.0")
        except AssertionError as exc:
            assert "Unexpected HTML page emitted for version '1.0.0'" in str(exc), (
                f"Unexpected leak error: {exc}"
            )
            leaked_caught = True
        if not leaked_caught:
            raise AssertionError("verify_assembled_site failed to reject v1.1-only page on 1.0.0")

        # Unpublished stdlib guard: stdlib/index.html MUST be rejected even on v1.1.0.
        leaked_stdlib = site / "stdlib" / "index.html"
        leaked_stdlib.parent.mkdir(parents=True, exist_ok=True)
        leaked_stdlib.write_text("<html><body>leaked stdlib</body></html>\n", encoding="utf-8")
        stdlib_caught = False
        try:
            build_pages_site.verify_assembled_site(site, "/nsx-lang/", doc_version="1.1.0")
        except AssertionError as exc:
            assert "stdlib/index.html" in str(exc), f"Unexpected stdlib leak error: {exc}"
            stdlib_caught = True
        finally:
            leaked_stdlib.unlink(missing_ok=True)
        if not stdlib_caught:
            raise AssertionError("verify_assembled_site failed to reject unpublished stdlib page on 1.1.0")

        # Regression guard: '../studio/' on root index.html escapes '/nsx-lang/' and MUST fail!
        (site / "index.html").write_text(
            '<html><body><a class="nsx-studio-btn" href="../studio/#project=abc">Bad</a></body></html>\n',
            encoding="utf-8",
        )
        caught = False
        try:
            build_pages_site.verify_assembled_site(site, "/nsx-lang/")
        except AssertionError as exc:
            assert "StudioLink in index.html resolved to" in str(exc) or "Broken internal link" in str(exc), (
                f"Unexpected base-escape error: {exc}"
            )
            caught = True
        if not caught:
            raise AssertionError("verify_assembled_site failed to catch root '../studio/' base-escape bug")


def _detect_build_sv_capability(build_dir: Path) -> tuple[bool, bool]:
    """Inspect CMakeCache.txt to determine if firtool is bundled or embedded in dev binaries."""
    cache_file = build_dir / "CMakeCache.txt"
    if not cache_file.is_file():
        return False, False
    txt = cache_file.read_text(encoding="utf-8", errors="replace")
    bundled = "NSX_BUNDLE_FIRTOOL:BOOL=ON" in txt
    embedded = "NSX_EMBED_BUILD_PATHS:BOOL=ON" in txt
    has_firtool = False
    for line in txt.splitlines():
        if line.startswith("NSX_FIRTOOL_EXE:FILEPATH="):
            val = line.split("=", 1)[1].strip()
            has_firtool = bool(val and "NOTFOUND" not in val and Path(val).is_file())
    return bundled, (embedded and has_firtool and os.name != "nt")


def parse_args(argv: list[str]) -> argparse.Namespace:
    """Parse CLI arguments."""
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--cmake", default="cmake", help="Path to cmake executable")
    ap.add_argument("--build-dir", default="", help="CMake build directory to install and verify")
    ap.add_argument("--installed-prefix", default="", help="Pre-installed NSX package prefix to verify")
    ap.add_argument("--bindir", default="bin", help="Configured CMAKE_INSTALL_BINDIR")
    ap.add_argument("--datadir", default="share", help="Configured CMAKE_INSTALL_DATADIR")
    ap.add_argument("--docdir", default="share/doc/nsx-lang", help="Configured CMAKE_INSTALL_DOCDIR")
    ap.add_argument("--lsp-timeout", type=float, default=DEFAULT_LSP_TIMEOUT_SEC, help="LSP session timeout in seconds")
    ap.add_argument("--require-firtool", action="store_true", help="Require bundled firtool in bindir")
    ap.add_argument(
        "--startup-only",
        action="store_true",
        help="Verify installed layout, binary --version/--help startup, and nsxd LSP handshake only",
    )
    ap.add_argument("--verify-vsix", default="", help="Path to vscode-nsx .vsix archive to verify")
    ap.add_argument("--expected-version", default="", help="Expected NSX package version string")
    ap.add_argument(
        "--lsp-cmd",
        nargs=argparse.REMAINDER,
        default=None,
        help="Command and arguments launching nsxd over stdio (must be the final option)",
    )
    return ap.parse_args(argv)


def verify_packaging_cmake_guards(cmake_exe: str, repo_root: Path) -> None:
    """Verify NSXPackaging.cmake rejects shared SDKs and non-portable bundled firtool binaries when NSX_EMBED_BUILD_PATHS=OFF."""
    pkg_cmake = (repo_root / "cmake" / "NSXPackaging.cmake").resolve().as_posix()
    with tempfile.TemporaryDirectory(prefix="nsx_pkg_guard_test_") as td:
        work = Path(td)

        # Case 1: Shared LLVM/MLIR/CIRCT SDK with NSX_EMBED_BUILD_PATHS=OFF MUST fail at configure time.
        src_shared = work / "src_shared"
        src_shared.mkdir()
        (src_shared / "CMakeLists.txt").write_text(
            "cmake_minimum_required(VERSION 3.20)\n"
            "project(nsx_pkg_guard_shared LANGUAGES NONE)\n"
            "set(CMAKE_INSTALL_LIBDIR lib)\n"
            "include(GNUInstallDirs)\n"
            f'set(CMAKE_SOURCE_DIR "{repo_root.as_posix()}")\n'
            'set(NSX_PACKAGE_VERSION "1.1.0")\n'
            "set(NSX_EMBED_BUILD_PATHS OFF)\n"
            "set(NSX_BUNDLE_FIRTOOL OFF)\n"
            "set(CIRCT_DIR \"/fake/shared-circt\")\n"
            "set(LLVM_ENABLE_SHARED_LIBS ON)\n"
            "add_library(LLVMSupport SHARED IMPORTED)\n"
            f'include("{pkg_cmake}")\n',
            encoding="utf-8",
        )
        res_shared = subprocess.run(
            [cmake_exe, "-S", str(src_shared), "-B", str(work / "build_shared")],
            capture_output=True,
            text=True,
            check=False,
        )
        if res_shared.returncode == 0:
            raise AssertionError(
                "Expected NSXPackaging.cmake to reject shared CIRCT/LLVM SDK when NSX_EMBED_BUILD_PATHS=OFF"
            )
        shared_err_norm = " ".join(res_shared.stderr.split())
        if "NSX_EMBED_BUILD_PATHS is OFF" not in shared_err_norm:
            raise AssertionError(f"Unexpected CMake stderr for shared SDK guard:\n{res_shared.stderr}")

        # Case 2 (Linux with readelf + C compiler): Bundled firtool dynamically linking libz3/libCIRCT MUST fail.
        if sys.platform.startswith("linux") and shutil.which("readelf"):
            cc = shutil.which("clang") or shutil.which("cc") or shutil.which("gcc")
            if cc:
                fake_so = work / "libCIRCTFakeGuard.so"
                fake_bin = work / "fake_firtool"
                (work / "lib.c").write_text("int nsx_guard_sym(void) { return 42; }\n", encoding="utf-8")
                (work / "main.c").write_text(
                    "extern int nsx_guard_sym(void);\nint main(void) { return nsx_guard_sym(); }\n",
                    encoding="utf-8",
                )
                run_cmd([cc, "-shared", "-fPIC", str(work / "lib.c"), "-o", str(fake_so)], work)
                run_cmd(
                    [cc, str(work / "main.c"), f"-L{work}", "-lCIRCTFakeGuard", "-o", str(fake_bin)],
                    work,
                )
                src_dyn_ft = work / "src_dyn_ft"
                src_dyn_ft.mkdir()
                (src_dyn_ft / "CMakeLists.txt").write_text(
                    "cmake_minimum_required(VERSION 3.20)\n"
                    "project(nsx_pkg_guard_firtool LANGUAGES NONE)\n"
                    "set(CMAKE_INSTALL_LIBDIR lib)\n"
                    "include(GNUInstallDirs)\n"
                    f'set(CMAKE_SOURCE_DIR "{repo_root.as_posix()}")\n'
                    'set(NSX_PACKAGE_VERSION "1.1.0")\n'
                    "set(NSX_EMBED_BUILD_PATHS OFF)\n"
                    "set(NSX_BUNDLE_FIRTOOL ON)\n"
                    f'set(NSX_BUNDLE_FIRTOOL_PATH "{fake_bin.as_posix()}")\n'
                    "set(LLVM_ENABLE_SHARED_LIBS OFF)\n"
                    "add_library(LLVMSupport STATIC IMPORTED)\n"
                    f'include("{pkg_cmake}")\n',
                    encoding="utf-8",
                )
                res_ft = subprocess.run(
                    [cmake_exe, "-S", str(src_dyn_ft), "-B", str(work / "build_dyn_ft")],
                    capture_output=True,
                    text=True,
                    check=False,
                )
                if res_ft.returncode == 0:
                    raise AssertionError(
                        "Expected NSXPackaging.cmake to reject dynamically linked bundled firtool when NSX_EMBED_BUILD_PATHS=OFF"
                    )
                ft_err_norm = " ".join(res_ft.stderr.split())
                if "dynamically links non-base library" not in ft_err_norm:
                    raise AssertionError(
                        f"Unexpected CMake stderr for bundled firtool guard:\n{res_ft.stderr}"
                    )


def main(argv: list[str] | None = None) -> int:
    """Entry point for multi-OS packaging, VSIX, LSP, and Pages E2E checks."""
    args = parse_args(argv if argv is not None else sys.argv[1:])
    expected_ver = resolve_version(args.expected_version)
    layout = InstallLayout(
        bindir=args.bindir,
        datadir=args.datadir,
        docdir=args.docdir,
        lsp_timeout_sec=args.lsp_timeout,
    )
    ran_any = False

    if args.lsp_cmd:
        cmd = [c for c in args.lsp_cmd if c != "--"]
        if not cmd:
            raise AssertionError("--lsp-cmd requires a command to execute")
        with tempfile.TemporaryDirectory(prefix="nsx_lsp_smoke_") as td:
            verify_lsp_session(cmd, expected_ver, Path(td), probe_hover=False, timeout_sec=args.lsp_timeout)
        print(f"[packaging-e2e] OK: verified LSP stdio session ({' '.join(cmd)})")
        ran_any = True

    if args.verify_vsix:
        vsix_p = Path(args.verify_vsix).resolve()
        verify_vsix_archive(vsix_p, expected_ver)
        print(f"[packaging-e2e] OK: verified VSIX archive {vsix_p.name}")
        ran_any = True

    if args.installed_prefix:
        pfx = Path(args.installed_prefix).resolve()
        verify_installed_prefix(
            pfx,
            expected_version=expected_ver,
            require_firtool=args.require_firtool,
            can_build_sv=args.require_firtool,
            layout=layout,
            startup_only=args.startup_only,
        )
        print(f"[packaging-e2e] OK: verified installed package prefix {pfx}")
        ran_any = True

    if args.build_dir:
        bdir = Path(args.build_dir).resolve()
        bundled_firtool, can_build_sv = _detect_build_sv_capability(bdir)
        with tempfile.TemporaryDirectory(prefix="nsx_cmake_install_") as td:
            install_pfx = Path(td) / "prefix"
            run_cmd([args.cmake, "--install", str(bdir), "--prefix", str(install_pfx)], bdir)
            verify_installed_prefix(
                install_pfx,
                expected_version=expected_ver,
                require_firtool=args.require_firtool or bundled_firtool,
                can_build_sv=can_build_sv,
                layout=layout,
            )
        verify_packaging_cmake_guards(args.cmake, REPO_ROOT)
        verify_repo_pages_and_workflow_configs(REPO_ROOT)
        print("[packaging-e2e] OK: verified cmake --install layout, packaging guards, multi-package, nsxd LSP, and Pages config")
        ran_any = True

    if not ran_any:
        raise AssertionError(
            "Specify at least one of --build-dir, --installed-prefix, --verify-vsix, or --lsp-cmd"
        )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
