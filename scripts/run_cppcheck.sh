#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Run cppcheck across NSX C++ translation units using compile_commands.json.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"

BUILD_DIR="${REPO_ROOT}/build"
JOBS="$(nproc 2>/dev/null || echo 4)"
ERROR_EXITCODE=0
QUIET_FLAG=("--quiet")
FILE_FILTERS=()

usage() {
  cat <<'EOF'
Usage: scripts/run_cppcheck.sh [OPTIONS] [FILE...]

Options:
  -p, --build-dir DIR        CMake build directory containing compile_commands.json (default: build)
  -j, --jobs N               Number of parallel cppcheck jobs (default: nproc)
      --error-exitcode[=N]   Exit with code N (default: 1) when any finding is reported
      --warnings-as-errors   Alias for --error-exitcode=1
      --verbose              Show cppcheck progress messages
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
    --error-exitcode)
      if [[ $# -ge 2 && "$2" =~ ^[0-9]+$ ]]; then
        ERROR_EXITCODE="$2"
        shift 2
      else
        ERROR_EXITCODE=1
        shift
      fi
      ;;
    --error-exitcode=*)
      ERROR_EXITCODE="${1#*=}"
      shift
      ;;
    --warnings-as-errors)
      ERROR_EXITCODE=1
      shift
      ;;
    --verbose)
      QUIET_FLAG=()
      shift
      ;;
    -h|--help)
      usage
      exit 0
      ;;
    --)
      shift
      for f in "$@"; do
        FILE_FILTERS+=("--file-filter=*${f}")
      done
      break
      ;;
    -*)
      echo "Unknown option: $1" >&2
      usage >&2
      exit 2
      ;;
    *)
      FILE_FILTERS+=("--file-filter=*${1}")
      shift
      ;;
  esac
done

CPPCHECK_BIN="${CPPCHECK:-$(command -v cppcheck || true)}"
if [[ -z "${CPPCHECK_BIN}" ]]; then
  echo "Error: cppcheck not found in PATH. Install cppcheck (e.g. apt install cppcheck)." >&2
  exit 1
fi

if [[ ! -f "${BUILD_DIR}/compile_commands.json" ]]; then
  echo "Error: ${BUILD_DIR}/compile_commands.json not found." >&2
  echo "Run CMake first to generate it, for example:" >&2
  echo "  source scripts/env.sh && cmake -S . -B ${BUILD_DIR} -G Ninja" >&2
  exit 1
fi
BUILD_DIR="$(cd "${BUILD_DIR}" && pwd)"

if [[ -f "${BUILD_DIR}/CMakeCache.txt" && ! -f "${BUILD_DIR}/include/nsx/Dialect/NSX/NSX.h.inc" ]] && ! grep -Eiq '^NSX_STANDALONE_FRONTEND_ONLY:(BOOL|UNINITIALIZED)=(ON|TRUE|YES|Y|[1-9][0-9]*)$' "${BUILD_DIR}/CMakeCache.txt"; then
  cmake --build "${BUILD_DIR}" --target MLIRNSXIncGen
fi

CACHE_DIR="${BUILD_DIR}/cppcheck-cache"
mkdir -p "${CACHE_DIR}"

exec "${CPPCHECK_BIN}" \
  --project="${BUILD_DIR}/compile_commands.json" \
  --cppcheck-build-dir="${CACHE_DIR}" \
  -j "${JOBS}" \
  --std=c++17 \
  -D"MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(X)=" \
  --enable=warning,style,performance,portability \
  --inline-suppr \
  --error-exitcode="${ERROR_EXITCODE}" \
  --suppress=missingIncludeSystem \
  --suppress=unmatchedSuppression \
  --suppress=useStlAlgorithm \
  --suppress="*:/usr/*" \
  --suppress="*:.tools/*" \
  --suppress="*:*/.tools/*" \
  --suppress="*:build/*" \
  --suppress="*:${BUILD_DIR}/*" \
  --suppress="*:third_party/*" \
  --suppress="*:*/third_party/*" \
  --template="{file}:{line}:{column}: [{severity}:{id}] {message}" \
  "${QUIET_FLAG[@]}" \
  "${FILE_FILTERS[@]}"
