#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Verify an installed or packaged NSX distribution (.tar.gz, .zip, .deb, .rpm,
# Docker image, or extracted prefix) in a clean environment by building and
# simulating ip-arch/NSLSamples.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
SUITE_RUNNER="${SCRIPT_DIR}/run_nslsamples_suite.py"
NSLSAMPLES_COMMIT="86f963adcc132de8bb2242754139c662dfa8dd86"

TARBALL=""
ZIPFILE=""
DEBFILE=""
RPMFILE=""
DOCKER_IMAGE=""
PREFIX_DIR=""
SAMPLES_DIR="/tmp/NSLSamples-${NSLSAMPLES_COMMIT:0:8}"
MODE="full"
SIMULATOR="auto"
JOBS=""
SUMMARY_JSON=""
EXTRA_SUITE_ARGS=()

usage() {
  cat <<'EOF'
Usage: scripts/test_package_nslsamples.sh [target] [options]

Targets (specify exactly one):
  --tarball PATH        Extract and test a .tar.gz release archive
  --zip PATH            Extract and test a .zip release archive
  --deb PATH            Install and test a .deb package in clean ubuntu:24.04 container
  --rpm PATH            Install and test a .rpm package in clean fedora:41 container
  --docker-image IMAGE  Test an OCI container image (e.g. ghcr.io/.../nsx-lang:1.0.0)
  --prefix DIR          Test an already-extracted/installed package prefix directory

Options:
  --samples-dir DIR     Directory for pinned ip-arch/NSLSamples clone
  --mode MODE           'full' (compile + simulate, default) or 'compile-only'
  --simulator SIM       'auto' (default), 'verilator', or 'iverilog'
  --jobs N              Parallel worker count
  --suite NAME          Filter to specific suite(s) (repeatable)
  --summary-json PATH   Write JSON verification report
  -h, --help            Show this help
EOF
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --tarball) TARBALL="$2"; shift 2 ;;
    --zip) ZIPFILE="$2"; shift 2 ;;
    --deb) DEBFILE="$2"; shift 2 ;;
    --rpm) RPMFILE="$2"; shift 2 ;;
    --docker-image) DOCKER_IMAGE="$2"; shift 2 ;;
    --prefix) PREFIX_DIR="$2"; shift 2 ;;
    --samples-dir) SAMPLES_DIR="$2"; shift 2 ;;
    --mode) MODE="$2"; shift 2 ;;
    --simulator) SIMULATOR="$2"; shift 2 ;;
    --jobs) JOBS="$2"; shift 2 ;;
    --suite) EXTRA_SUITE_ARGS+=("--suite" "$2"); shift 2 ;;
    --summary-json) SUMMARY_JSON="$2"; shift 2 ;;
    -h|--help) usage; exit 0 ;;
    *) echo "error: unknown argument: $1" >&2; usage >&2; exit 2 ;;
  esac
done

TARGET_COUNT=0
for t in "$TARBALL" "$ZIPFILE" "$DEBFILE" "$RPMFILE" "$DOCKER_IMAGE" "$PREFIX_DIR"; do
  if [[ -n "$t" ]]; then
    TARGET_COUNT=$((TARGET_COUNT + 1))
  fi
done
if [[ "$TARGET_COUNT" -ne 1 ]]; then
  echo "error: specify exactly one package target (--tarball, --zip, --deb, --rpm, --docker-image, or --prefix)" >&2
  usage >&2
  exit 2
fi

PYTHON_BIN=""
for cand in python3 python; do
  if command -v "$cand" >/dev/null 2>&1; then
    PYTHON_BIN="$(command -v "$cand")"
    break
  fi
done
if [[ -z "$PYTHON_BIN" ]]; then
  echo "error: python3 not found on PATH" >&2
  exit 2
fi

# Ensure pinned NSLSamples checkout exists on the host (with detached HEAD == commit)
# so container tests can bind-mount it read-only without network access.
prepare_host_samples() {
  if [[ -f "${SAMPLES_DIR}/.git/HEAD" ]] && [[ "$(tr -d '[:space:]' < "${SAMPLES_DIR}/.git/HEAD")" == "${NSLSAMPLES_COMMIT}" ]]; then
    return
  fi
  echo "[package-gate] Fetching ip-arch/NSLSamples @ ${NSLSAMPLES_COMMIT:0:12} into ${SAMPLES_DIR}"
  mkdir -p "${SAMPLES_DIR}"
  if [[ ! -d "${SAMPLES_DIR}/.git" ]]; then
    git init "${SAMPLES_DIR}" >/dev/null
    git -C "${SAMPLES_DIR}" remote add origin "https://github.com/ip-arch/NSLSamples.git"
  fi
  git -C "${SAMPLES_DIR}" fetch --depth 1 origin "${NSLSAMPLES_COMMIT}"
  git -C "${SAMPLES_DIR}" checkout --force FETCH_HEAD
}

verify_prefix_layout() {
  local pfx="$1"
  local exe_ext=""
  if [[ -f "${pfx}/bin/nsxc.exe" ]]; then
    exe_ext=".exe"
  fi
  for tool in nsx nsxc nsxd nsx-opt firtool; do
    if [[ ! -f "${pfx}/bin/${tool}${exe_ext}" ]]; then
      echo "error: missing expected binary in package prefix: ${pfx}/bin/${tool}${exe_ext}" >&2
      exit 1
    fi
  done
  if [[ ! -f "${pfx}/share/nsx/stdlib/README.md" || ! -f "${pfx}/share/nsx/stdlib/sync/nsx.toml" ]]; then
    echo "error: missing packaged stdlib in package prefix: ${pfx}/share/nsx/stdlib" >&2
    exit 1
  fi
  for doc in LICENSE.md NOTICE.md README.md THIRD_PARTY_NOTICES.md; do
    if [[ ! -f "${pfx}/share/doc/nsx-lang/${doc}" ]]; then
      echo "error: missing required legal/doc file in package prefix: ${pfx}/share/doc/nsx-lang/${doc}" >&2
      exit 1
    fi
  done
  if [[ -z "$exe_ext" ]]; then
    if command -v ldd >/dev/null 2>&1; then
      for tool in nsx nsxc nsxd nsx-opt firtool; do
        if ldd "${pfx}/bin/${tool}" 2>&1 | grep -q "not found"; then
          echo "error: missing shared library dependency for ${pfx}/bin/${tool}:" >&2
          ldd "${pfx}/bin/${tool}" >&2 || true
          exit 1
        fi
      done
    fi
    if command -v readelf >/dev/null 2>&1; then
      for tool in nsx nsxc nsxd nsx-opt; do
        if readelf -d "${pfx}/bin/${tool}" 2>/dev/null | grep -E '(RPATH|RUNPATH)' | grep -qE '(/home/runner|/home/ci|/opt/|/build)'; then
          echo "error: embedded build/container RPATH detected in ${pfx}/bin/${tool}" >&2
          exit 1
        fi
      done
    fi
  fi
}

to_native_path() {
  if command -v cygpath >/dev/null 2>&1; then
    cygpath -m "$1"
  else
    printf '%s\n' "$1"
  fi
}

run_on_host_prefix() {
  local pfx="$1"
  verify_prefix_layout "$pfx"
  prepare_host_samples

  local exe_ext=""
  if [[ -f "${pfx}/bin/nsxc.exe" ]]; then
    exe_ext=".exe"
  fi

  local suite_py nsxc_arg nsx_arg samples_arg
  suite_py="$(to_native_path "${SUITE_RUNNER}")"
  nsxc_arg="$(to_native_path "${pfx}/bin/nsxc${exe_ext}")"
  nsx_arg="$(to_native_path "${pfx}/bin/nsx${exe_ext}")"
  samples_arg="$(to_native_path "${SAMPLES_DIR}")"

  local py_args=(
    "${suite_py}"
    "--verify-installed"
    "--nsxc" "${nsxc_arg}"
    "--nsx" "${nsx_arg}"
    "--samples-dir" "${samples_arg}"
    "--commit" "${NSLSAMPLES_COMMIT}"
    "--mode" "${MODE}"
    "--simulator" "${SIMULATOR}"
  )
  if [[ -n "${JOBS}" ]]; then
    py_args+=("--jobs" "${JOBS}")
  fi
  if [[ -n "${SUMMARY_JSON}" ]]; then
    py_args+=("--summary-json" "$(to_native_path "${SUMMARY_JSON}")")
  fi
  py_args+=("${EXTRA_SUITE_ARGS[@]}")

  # Strip build-tree variables and run with clean standard system PATH so the
  # packaged nsx/nsxc binaries must resolve bundled firtool relocatably.
  if [[ -z "$exe_ext" ]]; then
    local py_dir
    py_dir="$(dirname "${PYTHON_BIN}")"
    local clean_path="${py_dir}:/opt/homebrew/bin:/usr/local/bin:/usr/bin:/bin"
    env -i \
      HOME="${HOME:-/tmp}" \
      TMPDIR="${TMPDIR:-/tmp}" \
      PATH="${clean_path}" \
      "${PYTHON_BIN}" "${py_args[@]}"
  else
    unset CIRCT_SDK_DIR NSX_FIRTOOL MLIR_DIR LLVM_DIR
    "${PYTHON_BIN}" "${py_args[@]}"
  fi
}

CLEANUP_DIRS=()
cleanup() {
  for d in "${CLEANUP_DIRS[@]:-}"; do
    if [[ -n "$d" && -d "$d" ]]; then
      rm -rf "$d"
    fi
  done
}
trap cleanup EXIT

if [[ -n "$PREFIX_DIR" ]]; then
  run_on_host_prefix "$(cd "$PREFIX_DIR" && pwd)"
  exit 0
fi

if [[ -n "$TARBALL" ]]; then
  if [[ ! -f "$TARBALL" ]]; then
    echo "error: tarball not found: $TARBALL" >&2
    exit 1
  fi
  EXTRACT_DIR="$(mktemp -d /tmp/nsx-pkg-tgz.XXXXXX)"
  CLEANUP_DIRS+=("$EXTRACT_DIR")
  tar -xzf "$TARBALL" -C "$EXTRACT_DIR" --strip-components=1
  run_on_host_prefix "$EXTRACT_DIR"
  exit 0
fi

if [[ -n "$ZIPFILE" ]]; then
  if [[ ! -f "$ZIPFILE" ]]; then
    echo "error: zip archive not found: $ZIPFILE" >&2
    exit 1
  fi
  EXTRACT_DIR="$(mktemp -d "${TMPDIR:-/tmp}/nsx-pkg-zip.XXXXXX")"
  CLEANUP_DIRS+=("$EXTRACT_DIR")
  ZIP_ROOT="$("${PYTHON_BIN}" -c '
import pathlib, sys, zipfile
zpath, dest = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2])
with zipfile.ZipFile(zpath) as zf:
    zf.extractall(dest)
entries = [p for p in dest.iterdir() if not p.name.startswith(".")]
root = entries[0] if len(entries) == 1 and entries[0].is_dir() else dest
print(root.as_posix())
' "$(to_native_path "$ZIPFILE")" "$(to_native_path "$EXTRACT_DIR")" | tr -d '\r')"
  if [[ -d "${ZIP_ROOT}/bin" ]]; then
    chmod +x "${ZIP_ROOT}"/bin/* 2>/dev/null || true
  fi
  run_on_host_prefix "$ZIP_ROOT"
  exit 0
fi

prepare_host_samples
SAMPLES_ABS="$(cd "${SAMPLES_DIR}" && pwd)"

CONTAINER_EXTRA_ARGS=("--mode" "${MODE}" "--simulator" "${SIMULATOR}")
if [[ -n "${JOBS}" ]]; then
  CONTAINER_EXTRA_ARGS+=("--jobs" "${JOBS}")
fi
CONTAINER_EXTRA_ARGS+=("${EXTRA_SUITE_ARGS[@]}")

SUMMARY_MOUNT=()
if [[ -n "${SUMMARY_JSON}" ]]; then
  mkdir -p "$(dirname "${SUMMARY_JSON}")"
  SUMMARY_DIR_ABS="$(cd "$(dirname "${SUMMARY_JSON}")" && pwd)"
  SUMMARY_BASE="$(basename "${SUMMARY_JSON}")"
  SUMMARY_MOUNT=("-v" "${SUMMARY_DIR_ABS}:/report")
  CONTAINER_EXTRA_ARGS+=("--summary-json" "/report/${SUMMARY_BASE}")
fi

if [[ -n "$DEBFILE" ]]; then
  if [[ ! -f "$DEBFILE" ]]; then
    echo "error: .deb package not found: $DEBFILE" >&2
    exit 1
  fi
  DEB_ABS="$(cd "$(dirname "$DEBFILE")" && pwd)/$(basename "$DEBFILE")"
  SIM_PKGS=""
  if [[ "$MODE" == "full" ]]; then
    SIM_PKGS="verilator g++ make perl"
  fi
  docker run --rm \
    -v "${DEB_ABS}:/pkg/nsx.deb:ro" \
    -v "${SUITE_RUNNER}:/scripts/run_nslsamples_suite.py:ro" \
    -v "${SAMPLES_ABS}:/samples:ro" \
    "${SUMMARY_MOUNT[@]}" \
    ubuntu:24.04 bash -ec "
      set -euo pipefail
      export DEBIAN_FRONTEND=noninteractive
      rm -f /etc/dpkg/dpkg.cfg.d/excludes
      apt-get update -qq
      apt-get install -y -qq --no-install-recommends /pkg/nsx.deb python3 ${SIM_PKGS}
      test -f /usr/share/doc/nsx-lang/THIRD_PARTY_NOTICES.md
      test -f /usr/share/nsx/stdlib/README.md
      test -x /usr/bin/nsxd
      test -x /usr/bin/firtool
      python3 /scripts/run_nslsamples_suite.py \
        --verify-installed \
        --nsxc /usr/bin/nsxc \
        --nsx /usr/bin/nsx \
        --samples-dir /samples \
        --commit ${NSLSAMPLES_COMMIT} \
        ${CONTAINER_EXTRA_ARGS[*]}
    "
  exit 0
fi

if [[ -n "$RPMFILE" ]]; then
  if [[ ! -f "$RPMFILE" ]]; then
    echo "error: .rpm package not found: $RPMFILE" >&2
    exit 1
  fi
  RPM_ABS="$(cd "$(dirname "$RPMFILE")" && pwd)/$(basename "$RPMFILE")"
  SIM_PKGS=""
  if [[ "$MODE" == "full" ]]; then
    SIM_PKGS="verilator gcc-c++ make perl which findutils"
  fi
  docker run --rm \
    -v "${RPM_ABS}:/pkg/nsx.rpm:ro" \
    -v "${SUITE_RUNNER}:/scripts/run_nslsamples_suite.py:ro" \
    -v "${SAMPLES_ABS}:/samples:ro" \
    "${SUMMARY_MOUNT[@]}" \
    fedora:41 bash -ec "
      set -euo pipefail
      dnf install -y -q --setopt=tsflags= /pkg/nsx.rpm python3 ${SIM_PKGS}
      test -f /usr/share/doc/nsx-lang/THIRD_PARTY_NOTICES.md
      test -f /usr/share/nsx/stdlib/README.md
      test -x /usr/bin/nsxd
      test -x /usr/bin/firtool
      python3 /scripts/run_nslsamples_suite.py \
        --verify-installed \
        --nsxc /usr/bin/nsxc \
        --nsx /usr/bin/nsx \
        --samples-dir /samples \
        --commit ${NSLSAMPLES_COMMIT} \
        ${CONTAINER_EXTRA_ARGS[*]}
    "
  exit 0
fi

if [[ -n "$DOCKER_IMAGE" ]]; then
  SIM_PKGS=""
  if [[ "$MODE" == "full" ]]; then
    SIM_PKGS="verilator g++ make perl"
  fi
  docker run --rm --user root \
    -v "${SUITE_RUNNER}:/scripts/run_nslsamples_suite.py:ro" \
    -v "${SAMPLES_ABS}:/samples:ro" \
    "${SUMMARY_MOUNT[@]}" \
    "${DOCKER_IMAGE}" bash -ec "
      set -euo pipefail
      export DEBIAN_FRONTEND=noninteractive
      apt-get update -qq
      apt-get install -y -qq --no-install-recommends python3 ${SIM_PKGS}
      test -f /usr/local/share/doc/nsx-lang/THIRD_PARTY_NOTICES.md
      test -f /usr/local/share/nsx/stdlib/README.md
      test -x /usr/local/bin/nsxd
      test -x /usr/local/bin/firtool
      python3 /scripts/run_nslsamples_suite.py \
        --verify-installed \
        --nsxc /usr/local/bin/nsxc \
        --nsx /usr/local/bin/nsx \
        --samples-dir /samples \
        --commit ${NSLSAMPLES_COMMIT} \
        ${CONTAINER_EXTRA_ARGS[*]}
    "
  exit 0
fi
