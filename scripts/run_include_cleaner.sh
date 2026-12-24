#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Run clang-include-cleaner across NSX C++ translation units using compile_commands.json.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"

BUILD_DIR="${REPO_ROOT}/build"
JOBS="$(nproc 2>/dev/null || echo 4)"
FAIL_ON_CHANGES=0
APPLY_EDITS=0
FILES=()

usage() {
  cat <<'EOF'
Usage: scripts/run_include_cleaner.sh [OPTIONS] [FILE...]

Options:
  -p, --build-dir DIR        CMake build directory containing compile_commands.json (default: build)
  -j, --jobs N               Number of parallel jobs (default: nproc)
      --edit                 Apply recommended #include edits in-place
  -e, --error, --warnings-as-errors
                             Exit with code 1 if any #include insertion/removal is recommended
  -h, --help                 Show this help message
EOF
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    -p|--build-dir)
      BUILD_DIR="$2"
      shift 2
      ;;
    -j|--jobs)
      JOBS="$2"
      shift 2
      ;;
    --edit)
      APPLY_EDITS=1
      shift
      ;;
    -e|--error|--warnings-as-errors)
      FAIL_ON_CHANGES=1
      shift
      ;;
    -h|--help)
      usage
      exit 0
      ;;
    --)
      shift
      FILES+=("$@")
      break
      ;;
    -*)
      echo "Unknown option: $1" >&2
      usage >&2
      exit 2
      ;;
    *)
      FILES+=("$1")
      shift
      ;;
  esac
done

find_cleaner() {
  if [[ -n "${CLANG_INCLUDE_CLEANER:-}" ]] && command -v "${CLANG_INCLUDE_CLEANER}" >/dev/null 2>&1; then
    command -v "${CLANG_INCLUDE_CLEANER}"
    return
  fi
  local cand
  for cand in clang-include-cleaner clang-include-cleaner-21 clang-include-cleaner-20 clang-include-cleaner-19 clang-include-cleaner-18; do
    if command -v "${cand}" >/dev/null 2>&1; then
      command -v "${cand}"
      return
    fi
  done
  return 1
}

CLEANER_BIN="$(find_cleaner)" || {
  echo "Error: clang-include-cleaner not found in PATH (e.g. apt install clang-tools)." >&2
  exit 1
}

if [[ ! -f "${BUILD_DIR}/compile_commands.json" ]]; then
  echo "Error: ${BUILD_DIR}/compile_commands.json not found." >&2
  exit 1
fi

if [[ -f "${BUILD_DIR}/CMakeCache.txt" && ! -f "${BUILD_DIR}/include/nsx/Dialect/NSX/NSX.h.inc" ]] && ! grep -Eiq '^NSX_STANDALONE_FRONTEND_ONLY:(BOOL|UNINITIALIZED)=(ON|TRUE|YES|Y|[1-9][0-9]*)$' "${BUILD_DIR}/CMakeCache.txt"; then
  cmake --build "${BUILD_DIR}" --target MLIRNSXIncGen
fi

python3 - "${CLEANER_BIN}" "${REPO_ROOT}" "${BUILD_DIR}" "${JOBS}" "${FAIL_ON_CHANGES}" "${APPLY_EDITS}" "${FILES[@]}" <<'PY'
import concurrent.futures
import json
import os
import subprocess
import sys

cleaner_bin = sys.argv[1]
repo_root = os.path.realpath(sys.argv[2])
build_dir = os.path.realpath(sys.argv[3])
jobs = max(1, int(sys.argv[4]))
fail_on_changes = int(sys.argv[5]) == 1
apply_edits = int(sys.argv[6]) == 1
req_files = [os.path.realpath(f) for f in sys.argv[7:]]

with open(os.path.join(build_dir, "compile_commands.json"), encoding="utf-8") as fh:
    cc = json.load(fh)

all_tus = sorted({
    os.path.realpath(entry["file"])
    for entry in cc
    if os.path.realpath(entry["file"]).startswith(repo_root + os.sep)
    and not os.path.realpath(entry["file"]).startswith(build_dir + os.sep)
    and (os.sep + ".tools" + os.sep) not in os.path.realpath(entry["file"])
    and (os.sep + "third_party" + os.sep) not in os.path.realpath(entry["file"])
})

if req_files:
    req_set = set(req_files)
    targets = [f for f in all_tus if f in req_set or any(f.endswith(os.sep + os.path.basename(r)) and r == f for r in req_set)]
    if not targets:
        targets = req_files
else:
    targets = all_tus

ignore_arg = r"--ignore-headers=.*\.inc"
mode_arg = "--edit" if apply_edits else "--print=changes"

def check_one(path: str):
    cmd = [
        cleaner_bin,
        "-p", build_dir,
        mode_arg,
        ignore_arg,
        "--extra-arg=-Wno-unknown-warning-option",
        path,
    ]
    res = subprocess.run(cmd, capture_output=True, text=True)
    lines = [l.rstrip() for l in res.stdout.splitlines() if l.strip()]
    return path, res.returncode, lines, res.stderr.strip()

had_changes = False
had_err = False
if apply_edits:
    results = [check_one(t) for t in targets]
else:
    with concurrent.futures.ThreadPoolExecutor(max_workers=jobs) as ex:
        results = list(ex.map(check_one, targets))

for path, rc, lines, err in results:
    rel = os.path.relpath(path, repo_root)
    if rc != 0:
        had_err = True
        sys.stderr.write(f"[ERROR] {rel} (rc={rc}):\n{err}\n")
    if lines:
        had_changes = True
        print(f"{rel}:")
        for l in lines:
            print(f"  {l}")

if had_err:
    sys.exit(2)
if fail_on_changes and had_changes:
    sys.stderr.write("Error: clang-include-cleaner reported missing or unused #includes.\n")
    sys.exit(1)
sys.exit(0)
PY
