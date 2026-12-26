#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Run include-what-you-use (iwyu) across NSX C++ translation units using compile_commands.json.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"

BUILD_DIR="${REPO_ROOT}/build"
JOBS="$(nproc 2>/dev/null || echo 4)"
MAPPING_FILE="${REPO_ROOT}/cmake/nsx.imp"
FAIL_ON_WARN=0
FILES=()

usage() {
  cat <<'EOF'
Usage: scripts/run_iwyu.sh [OPTIONS] [FILE...]

Options:
  -p, --build-dir DIR        CMake build directory containing compile_commands.json (default: build)
  -j, --jobs N               Number of parallel jobs (default: nproc)
  -m, --mapping-file FILE    IWYU mapping file (default: cmake/nsx.imp)
  -e, --error, --warnings-as-errors
                             Exit with code 1 if any #include addition/removal is suggested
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
    -m|--mapping-file)
      MAPPING_FILE="$2"
      shift 2
      ;;
    -e|--error|--warnings-as-errors)
      FAIL_ON_WARN=1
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

LOCAL_IWYU_ROOT="${REPO_ROOT}/.tools/iwyu"
if [[ -d "${LOCAL_IWYU_ROOT}/usr/bin" ]]; then
  export PATH="${LOCAL_IWYU_ROOT}/usr/bin:${PATH}"
  export LD_LIBRARY_PATH="${LOCAL_IWYU_ROOT}/usr/lib/x86_64-linux-gnu:${LOCAL_IWYU_ROOT}/usr/lib/llvm-19/lib:${LD_LIBRARY_PATH:-}"
fi

find_iwyu_tool() {
  local cand
  for cand in "${IWYU_TOOL:-}" iwyu_tool iwyu_tool.py; do
    if [[ -n "${cand}" ]] && command -v "${cand}" >/dev/null 2>&1; then
      command -v "${cand}"
      return
    fi
  done
  return 1
}

IWYU_TOOL_BIN="$(find_iwyu_tool)" || {
  echo "Error: iwyu_tool / include-what-you-use not found in PATH (e.g. apt install iwyu)." >&2
  exit 1
}

if [[ ! -f "${BUILD_DIR}/compile_commands.json" ]]; then
  echo "Error: ${BUILD_DIR}/compile_commands.json not found." >&2
  exit 1
fi

if [[ -f "${BUILD_DIR}/CMakeCache.txt" && ! -f "${BUILD_DIR}/include/nsx/Dialect/NSX/NSX.h.inc" ]] && ! grep -Eiq '^NSX_STANDALONE_FRONTEND_ONLY:(BOOL|UNINITIALIZED)=(ON|TRUE|YES|Y|[1-9][0-9]*)$' "${BUILD_DIR}/CMakeCache.txt"; then
  cmake --build "${BUILD_DIR}" --target MLIRNSXIncGen
fi

EXTRA_CLANG_ARGS=("-Wno-unknown-warning-option")
# When running a user-space extracted iwyu (.tools/iwyu or .tools/usr-tools) where /usr/lib/llvm-19 is not installed
# system-wide, explicitly point clang at the extracted builtin include directory (or a system fallback).
IWYU_BIN_PATH="$(command -v include-what-you-use 2>/dev/null || true)"
IWYU_ROOT_PREFIX=""
if [[ -n "${IWYU_BIN_PATH}" ]]; then
  IWYU_ROOT_PREFIX="$(cd "$(dirname "${IWYU_BIN_PATH}")/../.." 2>/dev/null && pwd || true)"
fi
if [[ -z "${IWYU_ROOT_PREFIX}" || "${IWYU_ROOT_PREFIX}" == "/" ]] && [[ -d "${LOCAL_IWYU_ROOT}/usr/bin" ]]; then
  IWYU_ROOT_PREFIX="${LOCAL_IWYU_ROOT}"
fi
if [[ -n "${IWYU_ROOT_PREFIX}" && "${IWYU_ROOT_PREFIX}" != "/" ]] && [[ ! -f "/usr/lib/llvm-19/lib/clang/19/include/stddef.h" ]]; then
  LOCAL_STDDEF="$(compgen -G "${IWYU_ROOT_PREFIX}/usr/lib/llvm-19/lib/clang/*/include/stddef.h" | head -n 1 || true)"
  if [[ -z "${LOCAL_STDDEF}" ]]; then
    LOCAL_STDDEF="$(compgen -G "${IWYU_ROOT_PREFIX}/usr/lib/llvm-*/lib/clang/*/include/stddef.h" | head -n 1 || true)"
  fi
  if [[ -n "${LOCAL_STDDEF}" ]]; then
    EXTRA_CLANG_ARGS+=("-isystem" "$(dirname "${LOCAL_STDDEF}")")
  else
    SYS_STDDEF="$(find /usr/lib -path '*/clang/*/include/stddef.h' 2>/dev/null | sort -V | tail -n 1 || true)"
    if [[ -n "${SYS_STDDEF}" ]]; then
      EXTRA_CLANG_ARGS+=("-isystem" "$(dirname "${SYS_STDDEF}")")
    fi
  fi
fi

IWYU_ERROR_FLAG=("-Xiwyu" "--error=1")
if [[ "${FAIL_ON_WARN}" -eq 0 ]]; then
  IWYU_ERROR_FLAG=("-Xiwyu" "--error=0")
fi

set +e
OUTPUT="$(python3 "${IWYU_TOOL_BIN}" \
  -j "${JOBS}" \
  -p "${BUILD_DIR}" \
  "${FILES[@]}" \
  -- \
  "${IWYU_ERROR_FLAG[@]}" \
  -Xiwyu --no_fwd_decls \
  -Xiwyu --cxx17ns \
  -Xiwyu --no_comments \
  -Xiwyu "--mapping_file=${MAPPING_FILE}" \
  "${EXTRA_CLANG_ARGS[@]}" 2>&1)"
RC=$?
set -e

printf '%s\n' "${OUTPUT}"

if [[ "${RC}" -ne 0 ]]; then
  exit "${RC}"
fi

if [[ "${FAIL_ON_WARN}" -eq 1 ]]; then
  if grep -q -E "(should add these lines:|should remove these lines:|[[:space:]]error:|Assertion failed:)" <<<"${OUTPUT}"; then
    echo "Error: include-what-you-use reported #include issues." >&2
    exit 1
  fi
fi
exit 0
