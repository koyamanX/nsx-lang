#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Run lizard code metrics (Cyclomatic Complexity, function length, parameter count) on NSX C++ sources.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"

CCN_LIMIT=40
LENGTH_LIMIT=120
ARG_LIMIT=6
JOBS="$(nproc 2>/dev/null || echo 4)"
WARNINGS_ONLY=0
FAIL_ON_WARN=0
CSV_MODE=0
SORT_FIELD=""
TARGETS=()

usage() {
  cat <<'EOF'
Usage: scripts/run_lizard.sh [OPTIONS] [PATH...]

Options:
  -C, --ccn N              Cyclomatic Complexity threshold (default: 40)
  -L, --length N           Function line-length threshold (default: 120)
  -a, --arguments N        Parameter count threshold (default: 6)
  -j, --jobs N             Number of parallel worker threads (default: nproc)
  -w, --warnings-only      Print only functions exceeding thresholds
      --error              Exit non-zero if any function exceeds thresholds
      --warnings-as-errors Alias for --warnings-only --error
      --csv                Emit CSV metrics output
  -s, --sort FIELD         Sort functions by field (e.g. cyclomatic_complexity, nloc, parameter_count)
  -h, --help               Show this help message
EOF
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    -C|--ccn)
      CCN_LIMIT="$2"
      shift 2
      ;;
    -L|--length)
      LENGTH_LIMIT="$2"
      shift 2
      ;;
    -a|--arguments)
      ARG_LIMIT="$2"
      shift 2
      ;;
    -j|--jobs)
      JOBS="$2"
      shift 2
      ;;
    -w|--warnings-only)
      WARNINGS_ONLY=1
      shift
      ;;
    --error)
      FAIL_ON_WARN=1
      shift
      ;;
    --warnings-as-errors)
      WARNINGS_ONLY=1
      FAIL_ON_WARN=1
      shift
      ;;
    --csv)
      CSV_MODE=1
      shift
      ;;
    -s|--sort)
      SORT_FIELD="$2"
      shift 2
      ;;
    -h|--help)
      usage
      exit 0
      ;;
    --)
      shift
      TARGETS+=("$@")
      break
      ;;
    -*)
      echo "Unknown option: $1" >&2
      usage >&2
      exit 2
      ;;
    *)
      TARGETS+=("$1")
      shift
      ;;
  esac
done

find_lizard() {
  if [[ -n "${LIZARD:-}" ]] && command -v "${LIZARD}" >/dev/null 2>&1; then
    command -v "${LIZARD}"
    return
  fi
  local cand
  for cand in \
    lizard \
    "${REPO_ROOT}/.tools/venv/bin/lizard" \
    "${REPO_ROOT}/.tools/lizard-venv/bin/lizard"; do
    if command -v "${cand}" >/dev/null 2>&1; then
      command -v "${cand}"
      return
    fi
  done
  return 1
}

LIZARD_BIN="$(find_lizard)" || {
  echo "Error: lizard not found. Install it via: pip install lizard" >&2
  exit 1
}

if [[ ${#TARGETS[@]} -eq 0 ]]; then
  TARGETS=(
    "${REPO_ROOT}/include"
    "${REPO_ROOT}/lib"
    "${REPO_ROOT}/tools"
    "${REPO_ROOT}/test/unit"
  )
fi

ARGS=(
  "-l" "cpp"
  "-t" "${JOBS}"
  "-C" "${CCN_LIMIT}"
  "-L" "${LENGTH_LIMIT}"
  "-a" "${ARG_LIMIT}"
)
if [[ "${WARNINGS_ONLY}" -eq 1 ]]; then
  ARGS+=("-w")
fi
if [[ "${CSV_MODE}" -eq 1 ]]; then
  ARGS+=("--csv")
fi
if [[ -n "${SORT_FIELD}" ]]; then
  ARGS+=("-s" "${SORT_FIELD}")
fi

set +e
"${LIZARD_BIN}" "${ARGS[@]}" "${TARGETS[@]}"
RC=$?
set -e

if [[ "${FAIL_ON_WARN}" -eq 1 ]]; then
  exit "${RC}"
fi
exit 0
