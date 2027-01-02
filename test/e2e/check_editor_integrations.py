#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Cross-editor E2E verification for VS Code, Vim/Neovim, and Emacs integrations (#60, #174)."""
from __future__ import annotations

import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile


REPO_ROOT = Path(__file__).resolve().parents[2]

EXPECTED_BUILTINS_16 = {
    "_delay",
    "_display",
    "_finish",
    "_init",
    "_int",
    "_log10",
    "_monitor",
    "_pow",
    "_random",
    "_readmemb",
    "_readmemh",
    "_real",
    "_sqrt",
    "_stop",
    "_time",
    "_write",
}


def discover_nsx_binary(repo_root: Path) -> Path | None:
    env_bin = os.environ.get("NSX_BIN", "").strip()
    if env_bin and Path(env_bin).is_file():
        return Path(env_bin).resolve()
    exe_name = "nsx.exe" if os.name == "nt" else "nsx"
    local_bin = repo_root / "build" / exe_name
    if local_bin.is_file():
        return local_bin.resolve()
    which_bin = shutil.which("nsx")
    return Path(which_bin).resolve() if which_bin else None


def load_spec_reserved_words(repo_root: Path) -> set[str]:
    csv_path = repo_root / "specs" / "reserved-words.csv"
    lines = [
        ln.strip()
        for ln in csv_path.read_text(encoding="utf-8").splitlines()
        if ln.strip()
    ]
    words = {ln.split(",", 1)[0].strip() for ln in lines[1:]}
    assert len(words) == 271, f"Expected 271 reserved words in CSV, got {len(words)}"
    return words


def extract_vscode_keywords_and_builtins(repo_root: Path) -> tuple[set[str], set[str]]:
    tm_path = repo_root / "editors" / "vscode" / "syntaxes" / "nsx.tmLanguage.json"
    grammar = json.loads(tm_path.read_text(encoding="utf-8"))
    assert grammar.get("scopeName") == "source.nsx"

    kw_patterns = grammar["repository"]["keywords"]["patterns"]
    keywords: set[str] = set()
    for entry in kw_patterns:
        raw_match = entry["match"]
        re.compile(raw_match)
        inner = raw_match.removeprefix(r"\b(?:").removesuffix(r")\b")
        keywords.update(tok for tok in inner.split("|") if tok)

    builtin_match = grammar["repository"]["builtins"]["patterns"][0]["match"]
    re.compile(builtin_match)
    b_inner = builtin_match.removeprefix(r"\b(?:").removesuffix(r")\b")
    builtins = {tok for tok in b_inner.split("|") if tok}
    return keywords, builtins


def extract_vim_keywords_and_builtins(repo_root: Path) -> tuple[set[str], set[str]]:
    vim_syn = (repo_root / "editors" / "vim" / "syntax" / "nsx.vim").read_text(
        encoding="utf-8"
    )
    assert "SPDX-License-Identifier: Apache-2.0" in vim_syn

    joined_lines: list[str] = []
    for raw in vim_syn.splitlines():
        stripped = raw.strip()
        if stripped.startswith("\\") and joined_lines:
            joined_lines[-1] += " " + stripped.lstrip("\\").strip()
        else:
            joined_lines.append(stripped)

    kw_groups = {
        "nsxDeclKeyword",
        "nsxStorageType",
        "nsxControlKeyword",
        "nsxReservedKeyword",
    }
    keywords: set[str] = set()
    builtins: set[str] = set()

    for line in joined_lines:
        if not line.startswith("syn keyword "):
            continue
        parts = line.split()
        group = parts[2]
        words = [w for w in parts[3:] if w != "contained"]
        if group in kw_groups:
            keywords.update(words)
        elif group == "nsxBuiltin":
            builtins.update(words)
    return keywords, builtins


def extract_elisp_list_constants(el_text: str) -> dict[str, set[str]]:
    pattern = re.compile(
        r"\(defconst\s+(nsx-mode-[a-z-]+)\s+'\(([^)]*)\)",
        re.MULTILINE | re.DOTALL,
    )
    out: dict[str, set[str]] = {}
    for match in pattern.finditer(el_text):
        const_name = match.group(1)
        items = set(re.findall(r'"([^"]+)"', match.group(2)))
        out[const_name] = items
    return out


def extract_emacs_keywords_and_builtins(repo_root: Path) -> tuple[set[str], set[str]]:
    el_path = repo_root / "editors" / "emacs" / "nsx-mode.el"
    el_text = el_path.read_text(encoding="utf-8")
    assert "SPDX-License-Identifier: Apache-2.0" in el_text
    consts = extract_elisp_list_constants(el_text)

    keywords = (
        consts.get("nsx-mode-declaration-keywords", set())
        | consts.get("nsx-mode-type-keywords", set())
        | consts.get("nsx-mode-control-keywords", set())
        | consts.get("nsx-mode-reserved-keywords", set())
    )
    builtins = consts.get("nsx-mode-builtins", set())
    return keywords, builtins


def verify_keyword_synchronization(repo_root: Path) -> None:
    spec_words = load_spec_reserved_words(repo_root)
    allowed_type_aliases = {"bool"}

    vscode_kw, vscode_builtins = extract_vscode_keywords_and_builtins(repo_root)
    vim_kw, vim_builtins = extract_vim_keywords_and_builtins(repo_root)
    emacs_kw, emacs_builtins = extract_emacs_keywords_and_builtins(repo_root)

    for editor_name, kw_set, b_set in (
        ("VS Code", vscode_kw, vscode_builtins),
        ("Vim", vim_kw, vim_builtins),
        ("Emacs", emacs_kw, emacs_builtins),
    ):
        missing = sorted(spec_words - kw_set)
        unexpected = sorted(kw_set - spec_words - allowed_type_aliases)
        assert not missing, f"{editor_name} missing reserved words: {missing}"
        assert not unexpected, f"{editor_name} unexpected keywords: {unexpected}"
        assert b_set == EXPECTED_BUILTINS_16, (
            f"{editor_name} built-in mismatch: {sorted(b_set)}"
        )


def verify_vscode_manifest_and_configs(repo_root: Path) -> None:
    vscode_dir = repo_root / "editors" / "vscode"
    expected_ver = (repo_root / "VERSION").read_text(encoding="utf-8").strip()
    pkg = json.loads((vscode_dir / "package.json").read_text(encoding="utf-8"))
    assert pkg["name"] == "vscode-nsx"
    assert pkg["version"] == expected_ver
    assert pkg["license"] == "Apache-2.0"

    bound_prop = pkg["contributes"]["configuration"]["properties"]["nsx.verify.bound"]
    assert bound_prop["minimum"] == 1
    assert bound_prop["maximum"] == 10000

    for rel in (
        "language-configuration.json",
        "nsx-toml.language-configuration.json",
        "syntaxes/nsx.tmLanguage.json",
        "syntaxes/nsx-toml.tmLanguage.json",
    ):
        target = vscode_dir / rel
        assert target.is_file(), f"Missing VS Code file: {target}"
        json.loads(target.read_text(encoding="utf-8"))


def check_balanced_elisp_parens(src: str) -> None:
    depth = 0
    idx = 0
    n = len(src)
    while idx < n:
        ch = src[idx]
        if ch == ";":
            while idx < n and src[idx] != "\n":
                idx += 1
            continue
        if ch == "?":
            idx += 3 if (idx + 1 < n and src[idx + 1] == "\\") else 2
            continue
        if ch == '"':
            idx += 1
            while idx < n:
                if src[idx] == "\\":
                    idx += 2
                elif src[idx] == '"':
                    idx += 1
                    break
                else:
                    idx += 1
            continue
        if ch == "(":
            depth += 1
        elif ch == ")":
            depth -= 1
            assert depth >= 0, f"Unmatched ')' in nsx-mode.el near offset {idx}"
        idx += 1
    assert depth == 0, f"Unbalanced parentheses in nsx-mode.el (remaining depth={depth})"


def run_batch_emacs_checks(emacs_bin: str, el_path: Path, nsx_bin: Path | None) -> None:
    with tempfile.TemporaryDirectory(prefix="nsx_emacs_check_") as td:
        work = Path(td)
        tmp_el = work / "nsx-mode.el"
        shutil.copy2(el_path, tmp_el)
        bc = subprocess.run(
            [
                emacs_bin,
                "-Q",
                "--batch",
                "--eval",
                "(setq byte-compile-error-on-warn t)",
                "-f",
                "batch-byte-compile",
                str(tmp_el),
            ],
            capture_output=True,
            text=True,
        )
        assert bc.returncode == 0, f"Emacs byte-compile failed:\n{bc.stderr}\n{bc.stdout}"

        indent_el = work / "check-indent.el"
        nsx_exe_str = str(nsx_bin).replace("\\", "/") if nsx_bin else ""
        indent_el.write_bytes(
            (
                "(with-temp-buffer\n"
                '  (insert "module M {\\ninput a[4];\\n}\\n")\n'
                "  (nsx-mode)\n"
                "  (indent-region (point-min) (point-max))\n"
                "  (goto-char (point-min)) (forward-line 1)\n"
                "  (unless (= (current-indentation) 4) (kill-emacs 2))\n"
                "  (forward-line 1)\n"
                "  (unless (= (current-indentation) 0) (kill-emacs 3)))\n"
                + (
                    f'(setq nsx-executable "{nsx_exe_str}")\n'
                    "(find-file \"src/main.nsx\")\n"
                    "(nsx-format-buffer)\n"
                    '(unless (string-match-p "y = a;" (buffer-string)) (kill-emacs 4))\n'
                    if nsx_bin
                    else ""
                )
            ).encode("utf-8")
        )
        if nsx_bin:
            (work / "nsx.toml").write_bytes(
                b'[package]\nname = "emcheck"\n\n[build]\nsources = ["src/main.nsx"]\n'
            )
            (work / "src").mkdir(exist_ok=True)
            (work / "src" / "main.nsx").write_bytes(
                b"declare M { input a; output y; }\nmodule M { y=a; }\n"
            )
        ind_res = subprocess.run(
            [emacs_bin, "-Q", "--batch", "-l", str(tmp_el), "-l", str(indent_el)],
            cwd=str(work),
            capture_output=True,
            text=True,
        )
        assert ind_res.returncode == 0, (
            f"Emacs headless check failed (rc={ind_res.returncode}):\n{ind_res.stderr}"
        )


def verify_elisp_parentheses_and_byte_compile(repo_root: Path) -> None:
    el_path = repo_root / "editors" / "emacs" / "nsx-mode.el"
    src = el_path.read_text(encoding="utf-8")
    assert "(define-derived-mode nsx-mode prog-mode" in src
    assert '("\\\\.nsx\\\\\'" . nsx-mode)' in src
    assert '("\\\\.nsl\\\\\'" . nsx-mode)' in src
    assert "eglot-server-programs" in src
    assert '"^[ \\t]*[]})]"' in src
    assert '"--lines"' in src
    check_balanced_elisp_parens(src)

    emacs_bin = shutil.which("emacs")
    if emacs_bin is not None:
        run_batch_emacs_checks(emacs_bin, el_path, discover_nsx_binary(repo_root))


def build_vim_syntax_and_indent_fixtures(work: Path) -> None:
    (work / "sample.nsx").write_bytes(
        b"module M { /* ports */\n"
        b"#ifdef FEATURE\n"
        b"input a;\n"
        b"#else\n"
        b"output y[8];\n"
        b"#endif\n"
        b"}\n"
    )
    (work / "legacy.nsl").write_bytes(b"declare Legacy { input a; }\n")
    (work / "syncheck.nsx").write_bytes(
        b"// module Commented\n"
        b"/* block */\n"
        b"#define MAC %splice% \\\n"
        b"    1\n"
        b"wire a = 8'hFF + 4'b1010 + 0x9A + 42;\n"
        b"wire b = 8'(a) + '0 | '1;\n"
        b"reg r;\n"
        b"r := 12.5;\n"
    )


def build_vim_check_script(include_fmt_test: bool) -> bytes:
    script = (
        "filetype off\n"
        "set runtimepath^=./vim_rtp\n"
        "filetype plugin indent on\n"
        "syntax enable\n"
        "set shiftwidth=4 expandtab hidden\n"
        "edit! sample.nsx\n"
        "normal! gg=G\n"
        "let g:out = [&filetype, get(b:, 'current_syntax', ''), &commentstring, &l:formatprg, string(exists(':NsxFormat'))]\n"
        "call extend(g:out, [string(indent(1)), string(indent(2)), string(indent(3)), string(indent(4)), string(indent(5)), string(indent(6)), string(indent(7))])\n"
        "edit! syncheck.nsx\n"
        "function! SynAt(lnum, col) abort\n"
        "  return synIDattr(synID(a:lnum, a:col, 1), 'name')\n"
        "endfunction\n"
        "call extend(g:out, [SynAt(1, 1), SynAt(1, 5), SynAt(2, 1), SynAt(2, 5)])\n"
        "call extend(g:out, [SynAt(3, 1), SynAt(3, 13), SynAt(3, 22)])\n"
        "call extend(g:out, [SynAt(5, 10), SynAt(5, 14), SynAt(5, 18), SynAt(5, 28), SynAt(5, 35)])\n"
        "call extend(g:out, [SynAt(6, 10), SynAt(6, 18), SynAt(6, 21), SynAt(6, 23)])\n"
        "call extend(g:out, [SynAt(8, 3), SynAt(8, 6), SynAt(8, 8), SynAt(8, 9)])\n"
        "edit! legacy.nsl\n"
        "call add(g:out, &filetype)\n"
    )
    if include_fmt_test:
        script += (
            "edit! fmtproj/src/main.nsx\n"
            "NsxFormat\n"
            "let g:fmt_all = join(getline(1, '$'), ' ')\n"
            "call add(g:out, g:fmt_all =~# 'y = a;' ? 'fmt-ok' : 'fmt-bad:' . g:fmt_all)\n"
        )
    script += "call writefile(g:out, 'vim_report.txt')\nqall!\n"
    return script.encode("utf-8")


EXPECTED_VIM_REPORT_BASE = [
    "nsx",
    "nsx",
    "// %s",
    "",
    "2",
    "0",
    "0",
    "4",
    "0",
    "4",
    "0",
    "0",
    "nsxLineComment",
    "nsxLineComment",
    "nsxBlockComment",
    "nsxBlockComment",
    "nsxPreProc",
    "nsxMacroSplice",
    "nsxPreProc",
    "nsxBasedNumber",
    "nsxBasedNumber",
    "nsxBasedNumber",
    "nsxZeroBasedNumber",
    "nsxDecimalNumber",
    "nsxWidthCast",
    "nsxUnsizedBit",
    "nsxOperator",
    "nsxUnsizedBit",
    "nsxSyncAssign",
    "nsxFloatNumber",
    "nsxFloatNumber",
    "nsxFloatNumber",
    "nsx",
]


def verify_headless_vim(repo_root: Path) -> None:
    vim_dir = repo_root / "editors" / "vim"
    for rel in (
        "ftdetect/nsx.vim",
        "syntax/nsx.vim",
        "indent/nsx.vim",
        "ftplugin/nsx.vim",
        "README.md",
    ):
        assert (vim_dir / rel).is_file(), f"Missing Vim integration file: {vim_dir / rel}"

    readme_txt = (vim_dir / "README.md").read_text(encoding="utf-8")
    assert ":!nsx fmt %" not in readme_txt
    assert "--lines" in readme_txt

    vim_bin = shutil.which("vim")
    if vim_bin is None:
        return

    nsx_bin = discover_nsx_binary(repo_root)
    with tempfile.TemporaryDirectory(prefix="nsx_vim_check_") as td:
        work = Path(td)
        shutil.copytree(vim_dir, work / "vim_rtp")
        build_vim_syntax_and_indent_fixtures(work)

        env = dict(os.environ)
        if nsx_bin is not None:
            env["PATH"] = f"{nsx_bin.parent}{os.pathsep}{env.get('PATH', '')}"
            proj = work / "fmtproj"
            (proj / "src").mkdir(parents=True, exist_ok=True)
            (proj / "nsx.toml").write_bytes(
                b'[package]\nname = "vimfmt"\n\n[build]\nsources = ["src/main.nsx"]\n'
            )
            (proj / "src" / "main.nsx").write_bytes(
                b"declare M { input a; output y; }\nmodule M {y=a;}\n"
            )

        (work / "check.vim").write_bytes(build_vim_check_script(nsx_bin is not None))
        res = subprocess.run(
            [vim_bin, "--clean", "-n", "-es", "-V1vim_err.log", "-S", "check.vim"],
            cwd=str(work),
            env=env,
            capture_output=True,
            text=True,
            timeout=20,
        )
        err_log = (
            (work / "vim_err.log").read_text(encoding="utf-8", errors="replace")
            if (work / "vim_err.log").is_file()
            else ""
        )
        assert res.returncode == 0, (
            f"Headless Vim failed: rc={res.returncode} stderr={res.stderr} log={err_log}"
        )

        expected = list(EXPECTED_VIM_REPORT_BASE)
        if nsx_bin is not None:
            expected.append("fmt-ok")
        lines = (work / "vim_report.txt").read_text(encoding="utf-8").splitlines()
        assert lines == expected, (
            f"Unexpected Vim headless verification output:\ngot: {lines}\nexp: {expected}"
        )


def main() -> int:
    verify_keyword_synchronization(REPO_ROOT)
    verify_vscode_manifest_and_configs(REPO_ROOT)
    verify_elisp_parentheses_and_byte_compile(REPO_ROOT)
    verify_headless_vim(REPO_ROOT)
    print("[editor-integrations-e2e] OK (VS Code + Vim/Neovim + Emacs 100% synced)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
