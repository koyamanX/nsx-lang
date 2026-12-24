#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Run clang-tidy in parallel over NSX C++ translation units using compile_commands.json.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"

BUILD_DIR="${REPO_ROOT}/build"
JOBS="$(nproc 2>/dev/null || echo 4)"
QUIET=1
COMPLEXITY_MODE=0
COMPLEXITY_THRESHOLD=25
WARNINGS_AS_ERRORS=0
EXTRA_FLAGS=()
FILE_PATTERNS=()

usage() {
  cat <<'EOF'
Usage: scripts/run_clang_tidy.sh [OPTIONS] [FILE_REGEX...]

Options:
  -p, --build-dir DIR          CMake build directory containing compile_commands.json (default: build)
  -j, --jobs N                 Number of parallel clang-tidy jobs (default: nproc)
      --complexity [THRESHOLD] Measure Cognitive Complexity sorted descending (default threshold: 25, 0 for all)
      --fix                    Apply suggested fixes in-place
      --warnings-as-errors     Treat all clang-tidy warnings as errors
      --verbose                Show full clang-tidy runner output
  -h, --help                   Show this help message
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
    --complexity)
      COMPLEXITY_MODE=1
      if [[ $# -ge 2 && "$2" =~ ^[0-9]+$ ]]; then
        COMPLEXITY_THRESHOLD="$2"
        shift 2
      else
        shift
      fi
      ;;
    --fix)
      EXTRA_FLAGS+=("-fix")
      shift
      ;;
    --warnings-as-errors)
      WARNINGS_AS_ERRORS=1
      EXTRA_FLAGS+=("-warnings-as-errors=*")
      shift
      ;;
    --verbose)
      QUIET=0
      shift
      ;;
    -h|--help)
      usage
      exit 0
      ;;
    --)
      shift
      FILE_PATTERNS+=("$@")
      break
      ;;
    -*)
      echo "Unknown option: $1" >&2
      usage >&2
      exit 2
      ;;
    *)
      FILE_PATTERNS+=("$1")
      shift
      ;;
  esac
done

find_tool() {
  local env_val="$1"
  shift
  if [[ -n "${env_val}" ]]; then
    command -v "${env_val}"
    return
  fi
  local cand
  for cand in "$@"; do
    if command -v "${cand}" >/dev/null 2>&1; then
      command -v "${cand}"
      return
    fi
  done
  return 1
}

RUN_CLANG_TIDY_BIN="$(find_tool "${RUN_CLANG_TIDY:-}" \
  run-clang-tidy run-clang-tidy-21 run-clang-tidy-20 run-clang-tidy-19 run-clang-tidy-18)" || {
  echo "Error: run-clang-tidy not found in PATH. Install clang-tidy (e.g. apt install clang-tidy)." >&2
  exit 1
}

CLANG_TIDY_BIN="$(find_tool "${CLANG_TIDY:-}" \
  clang-tidy clang-tidy-21 clang-tidy-20 clang-tidy-19 clang-tidy-18)" || {
  echo "Error: clang-tidy not found in PATH. Install clang-tidy (e.g. apt install clang-tidy)." >&2
  exit 1
}

if [[ ! -f "${BUILD_DIR}/compile_commands.json" ]]; then
  echo "Error: ${BUILD_DIR}/compile_commands.json not found." >&2
  echo "Run CMake first to generate it, for example:" >&2
  echo "  source scripts/env.sh && cmake -S . -B ${BUILD_DIR} -G Ninja" >&2
  exit 1
fi

# Ensure TableGen headers (.inc) exist before static analysis runs.
if [[ -f "${BUILD_DIR}/CMakeCache.txt" && ! -f "${BUILD_DIR}/include/nsx/Dialect/NSX/NSX.h.inc" ]] && ! grep -Eiq '^NSX_STANDALONE_FRONTEND_ONLY:(BOOL|UNINITIALIZED)=(ON|TRUE|YES|Y|[1-9][0-9]*)$' "${BUILD_DIR}/CMakeCache.txt"; then
  cmake --build "${BUILD_DIR}" --target MLIRNSXIncGen
fi

if [[ ${#FILE_PATTERNS[@]} -eq 0 ]]; then
  FILE_PATTERNS=("(^|/)(lib|tools|test)/")
fi

RUNNER_ARGS=(
  "-clang-tidy-binary" "${CLANG_TIDY_BIN}"
  "-p" "${BUILD_DIR}"
  "-j" "${JOBS}"
)
if [[ "${QUIET}" -eq 1 ]]; then
  RUNNER_ARGS+=("-quiet")
fi
RUNNER_ARGS+=("${EXTRA_FLAGS[@]}")

if [[ "${COMPLEXITY_MODE}" -eq 1 ]]; then
  RUNNER_ARGS+=(
    "-checks=-*,readability-function-cognitive-complexity"
    "-config={CheckOptions: {readability-function-cognitive-complexity.Threshold: ${COMPLEXITY_THRESHOLD}, readability-function-cognitive-complexity.DescribeBasicIncrements: false}}"
  )
  RAW_OUT="$("${RUN_CLANG_TIDY_BIN}" "${RUNNER_ARGS[@]}" "${FILE_PATTERNS[@]}" 2>&1 || true)"
  RANKED="$(printf '%s\n' "${RAW_OUT}" \
    | sed -nE "s|^${REPO_ROOT}/||; s|^(.+:[0-9]+):[0-9]+: warning: function '([^']+)' has cognitive complexity of ([0-9]+).*|\3\t\2\t\1|p; s|^(.+:[0-9]+):[0-9]+: error: function '([^']+)' has cognitive complexity of ([0-9]+).*|\3\t\2\t\1|p" \
    | sort -u \
    | sort -t$'\t' -k1,1rn -k3,3)"
  EXCEED_COUNT=0
  if [[ -n "${RANKED}" ]]; then
    EXCEED_COUNT="$(printf '%s\n' "${RANKED}" | wc -l | tr -d ' ')"
  fi
  printf '%s' "${RANKED}" \
    | awk -F'\t' 'BEGIN { printf "%-8s %-36s %s\n", "SCORE", "FUNCTION", "LOCATION"; printf "%-8s %-36s %s\n", "-----", "--------", "--------" } NF >= 3 { printf "%-8s %-36s %s\n", $1, $2, $3 }'
  printf '\nTotal functions exceeding threshold (%s): %d\n' "${COMPLEXITY_THRESHOLD}" "${EXCEED_COUNT}"
  if [[ "${WARNINGS_AS_ERRORS}" -eq 1 && "${EXCEED_COUNT}" -gt 0 ]]; then
    exit 1
  fi
  exit 0
fi

if [[ "${QUIET}" -eq 1 ]]; then
  # Filter suppressed external-header counters ("NNNNN warnings generated.")
  # that clang-tidy prints on stderr even when 0 user diagnostics remain.
  "${RUN_CLANG_TIDY_BIN}" "${RUNNER_ARGS[@]}" "${FILE_PATTERNS[@]}" 2>&1 \
    | sed -u -E '/^[0-9]+ warnings? generated\.$/d; /^$/d'
  exit 0
fi

exec "${RUN_CLANG_TIDY_BIN}" "${RUNNER_ARGS[@]}" "${FILE_PATTERNS[@]}"
