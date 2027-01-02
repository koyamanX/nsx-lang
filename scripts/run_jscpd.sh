#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Run jscpd duplicate/clone detection across NSX C++ and Python sources.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"

CONFIG_FILE="${REPO_ROOT}/.jscpd.json"
MIN_LINES=""
MIN_TOKENS=""
THRESHOLD=""
FAIL_ON_DUP=0
EXTRA_ARGS=()
TARGETS=()

usage() {
  cat <<'EOF'
Usage: scripts/run_jscpd.sh [OPTIONS] [PATH...]

Default configuration (.jscpd.json):
  Formats          : cpp (.cpp, .h), python (.py)
  Min clone lines  : 10
  Min clone tokens : 80
  Default paths    : include/ lib/ tools/ test/ specs/tools/

Options:
  -c, --config FILE          Path to jscpd JSON config (default: .jscpd.json)
  -l, --min-lines N          Override minimum clone line count
  -k, --min-tokens N         Override minimum clone token count
  -t, --threshold PERCENT    Fail when duplicated line percentage exceeds PERCENT
  -e, --error, --warnings-as-errors
                             Fail if any duplicate clone is detected (--threshold 0)
      --reporters LIST       Comma-separated jscpd reporters (e.g. console,json)
  -o, --output DIR           Output directory for file reporters (e.g. json/html)
  -h, --help                 Show this help message
EOF
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    -c|--config)
      CONFIG_FILE="$2"
      shift 2
      ;;
    -l|--min-lines)
      MIN_LINES="$2"
      shift 2
      ;;
    -k|--min-tokens)
      MIN_TOKENS="$2"
      shift 2
      ;;
    -t|--threshold)
      THRESHOLD="$2"
      FAIL_ON_DUP=1
      shift 2
      ;;
    -e|--error|--warnings-as-errors)
      THRESHOLD="0"
      FAIL_ON_DUP=1
      shift
      ;;
    --reporters)
      EXTRA_ARGS+=("--reporters" "$2")
      shift 2
      ;;
    -o|--output)
      EXTRA_ARGS+=("--output" "$2")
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

find_jscpd() {
  if [[ -n "${JSCPD:-}" ]] && command -v "${JSCPD}" >/dev/null 2>&1; then
    command -v "${JSCPD}"
    return
  fi
  local cand
  for cand in \
    jscpd \
    "${REPO_ROOT}/.tools/jscpd/node_modules/.bin/jscpd"; do
    if command -v "${cand}" >/dev/null 2>&1; then
      command -v "${cand}"
      return
    fi
  done
  return 1
}

JSCPD_BIN="$(find_jscpd)" || {
  echo "Error: jscpd not found. Install it via: npm install --prefix .tools/jscpd jscpd" >&2
  exit 1
}

if [[ ${#TARGETS[@]} -eq 0 ]]; then
  TARGETS=(
    "${REPO_ROOT}/include"
    "${REPO_ROOT}/lib"
    "${REPO_ROOT}/tools"
    "${REPO_ROOT}/test"
    "${REPO_ROOT}/specs/tools"
    "${REPO_ROOT}/scripts"
  )
fi

ARGS=("--config" "${CONFIG_FILE}")
if [[ -n "${MIN_LINES}" ]]; then
  ARGS+=("--min-lines" "${MIN_LINES}")
fi
if [[ -n "${MIN_TOKENS}" ]]; then
  ARGS+=("--min-tokens" "${MIN_TOKENS}")
fi
if [[ -n "${THRESHOLD}" ]]; then
  ARGS+=("--threshold" "${THRESHOLD}")
fi
ARGS+=("${EXTRA_ARGS[@]}")

set +e
"${JSCPD_BIN}" "${ARGS[@]}" "${TARGETS[@]}" 2>&1 | \
  grep -v -E '^(💡 Auto-refactor|🎩 New:|💖 Support jscpd)'
RC="${PIPESTATUS[0]}"
set -e

if [[ "${FAIL_ON_DUP}" -eq 1 ]]; then
  exit "${RC}"
fi
exit 0
