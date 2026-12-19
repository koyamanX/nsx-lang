#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Build nsxc and run automated regression suites for turboV and rv32x_dev submodules.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
TURBOV_DIR="$REPO_ROOT/third_party/turboV"
RV32X_DIR="$REPO_ROOT/third_party/rv32x_dev"

ONLY="all"
WITH_LINUX=0
SKIP_NSXC_BUILD=0
APT_ARGS=()
GIT_HTTPS_ARGS=(
  -c 'url.https://github.com/.insteadOf=git@github.com:/'
  -c 'url.https://github.com/.insteadOf=git@github.com:'
)

usage() {
  cat <<'EOF'
Usage: scripts/test_submodules.sh [options]

Options:
  --only <turbov|rv32x>  Run regression suite for a single submodule (default: both)
  --with-linux           Also build and run rv32x_dev Linux + OpenSBI + BusyBox test
  --install-apt          Pass --install-apt to submodule host tool installers
  --skip-nsxc-build      Use existing build/nsxc (or $NSXC) without rebuilding
  -h, --help             Show this help message
EOF
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --only)
      [[ $# -ge 2 ]] || { echo "ERROR: --only requires an argument (turbov|rv32x)" >&2; exit 2; }
      case "$2" in
        turbov|rv32x) ONLY="$2" ;;
        *) echo "ERROR: invalid --only value '$2' (expected turbov or rv32x)" >&2; exit 2 ;;
      esac
      shift 2
      ;;
    --with-linux)
      WITH_LINUX=1
      shift
      ;;
    --install-apt)
      APT_ARGS=(--install-apt)
      shift
      ;;
    --skip-nsxc-build)
      SKIP_NSXC_BUILD=1
      shift
      ;;
    -h|--help)
      usage
      exit 0
      ;;
    *)
      echo "ERROR: unknown option '$1'" >&2
      usage >&2
      exit 2
      ;;
  esac
done

source "$REPO_ROOT/scripts/env.sh"

if [[ $SKIP_NSXC_BUILD -eq 0 ]]; then
  echo "[nsxc] building compiler..."
  if [[ ! -f "$REPO_ROOT/build/CMakeCache.txt" ]]; then
    cmake -S "$REPO_ROOT" -B "$REPO_ROOT/build" -G Ninja -DCMAKE_BUILD_TYPE=Release
  fi
  cmake --build "$REPO_ROOT/build" --target nsxc
fi

export NSXC="${NSXC:-$REPO_ROOT/build/nsxc}"
if [[ ! -x "$NSXC" ]]; then
  echo "ERROR: nsxc binary not found or not executable: $NSXC" >&2
  exit 1
fi
echo "[nsxc] using $NSXC"

RAN_SUITES=()

ensure_rv32_musl_source() {
  if [[ -f /tmp/rv32-musl/lib/libc.a && -f /tmp/rv32-musl/lib/musl-gcc.specs ]]; then
    return 0
  fi
  if [[ -d /tmp/linux_build/musl/.git ]]; then
    return 0
  fi

  local musl_ver="1.2.5"
  local musl_sha256="a9a118bbe84d8764da0ea0d28b3ab3fae8477fc7e4085d90102b8596fc7c75e4"
  local musl_urls=(
    "https://deb.debian.org/debian/pool/main/m/musl/musl_${musl_ver}.orig.tar.gz"
    "https://archive.ubuntu.com/ubuntu/pool/universe/m/musl/musl_${musl_ver}.orig.tar.gz"
    "http://archive.ubuntu.com/ubuntu/pool/universe/m/musl/musl_${musl_ver}.orig.tar.gz"
    "https://musl.libc.org/releases/musl-${musl_ver}.tar.gz"
  )
  local tarball
  tarball="$(mktemp "/tmp/musl-${musl_ver}.XXXXXX.tar.gz")"
  local fetched=0
  local url
  for url in "${musl_urls[@]}"; do
    echo "[rv32x_dev] fetching musl-${musl_ver} source from ${url}..."
    if curl -fsSL --connect-timeout 10 --retry 2 -o "${tarball}" "${url}"; then
      if echo "${musl_sha256}  ${tarball}" | sha256sum -c - >/dev/null 2>&1; then
        fetched=1
        break
      fi
      echo "[rv32x_dev] SHA-256 mismatch from ${url}, trying next mirror..." >&2
    fi
  done

  if [[ "${fetched}" -ne 1 ]]; then
    rm -f "${tarball}"
    echo "ERROR: failed to download and verify musl-${musl_ver} source tarball." >&2
    return 1
  fi

  rm -rf /tmp/linux_build/musl "/tmp/linux_build/musl-${musl_ver}"
  mkdir -p /tmp/linux_build
  tar -xzf "${tarball}" -C /tmp/linux_build
  rm -f "${tarball}"
  mv "/tmp/linux_build/musl-${musl_ver}" /tmp/linux_build/musl

  # Initialize .git with tag v1.2.5 so install_host_tools.sh skips git.musl-libc.org
  # and musl's tools/version.sh resolves version 1.2.5 cleanly.
  git -C /tmp/linux_build/musl init -q
  git -C /tmp/linux_build/musl -c user.name=nsx -c user.email=nsx@localhost \
    commit -q --allow-empty -m "musl ${musl_ver}"
  git -C /tmp/linux_build/musl tag "v${musl_ver}"
}

if [[ "$ONLY" == "all" || "$ONLY" == "turbov" ]]; then
  if [[ ! -f "$TURBOV_DIR/CMakeLists.txt" ]]; then
    git -C "$REPO_ROOT" "${GIT_HTTPS_ARGS[@]}" submodule update --init third_party/turboV
  fi
  echo "[turboV] checking host tools..."
  "$TURBOV_DIR/scripts/nsx/install_host_tools.sh" ${APT_ARGS[@]+"${APT_ARGS[@]}"}
  echo "[turboV] regenerating SystemVerilog with nsxc and running CTest suite..."
  rm -rf "$TURBOV_DIR/build/simulator/turboVSim.sv" "$TURBOV_DIR/build/src/turboV.sv" \
    "$TURBOV_DIR/build/simulator/turboVSim.v" "$TURBOV_DIR"/build/src/*/*.v \
    "$TURBOV_DIR/build/simulator/obj_dir"
  "$TURBOV_DIR/scripts/nsx/run_tests.sh"
  RAN_SUITES+=("turboV(ctest)")
fi

if [[ "$ONLY" == "all" || "$ONLY" == "rv32x" ]]; then
  if [[ ! -f "$RV32X_DIR/simulation/Makefile" ]]; then
    git -C "$REPO_ROOT" "${GIT_HTTPS_ARGS[@]}" submodule update --init third_party/rv32x_dev
  fi
  if [[ ! -d "$RV32X_DIR/integration/mmcspi/src" ]]; then
    git -C "$RV32X_DIR" "${GIT_HTTPS_ARGS[@]}" submodule update --init integration/mmcspi
  fi
  if [[ ! -f "$RV32X_DIR/software/riscv-tests/isa/Makefile" ]]; then
    git -C "$RV32X_DIR" "${GIT_HTTPS_ARGS[@]}" submodule update --init --recursive software/riscv-tests
  fi
  if [[ $WITH_LINUX -eq 1 && ! -f "$RV32X_DIR/software/opensbi/Makefile" ]]; then
    git -C "$RV32X_DIR" "${GIT_HTTPS_ARGS[@]}" submodule update --init software/opensbi
  fi
  echo "[rv32x_dev] checking host tools..."
  ensure_rv32_musl_source
  "$RV32X_DIR/scripts/nsx/install_host_tools.sh" ${APT_ARGS[@]+"${APT_ARGS[@]}"}
  echo "[rv32x_dev] regenerating SystemVerilog with nsxc and running riscv-tests..."
  rm -rf "$RV32X_DIR/simulation/out/rv32x_simulation.sv" "$RV32X_DIR/simulation/out/rv32x_simulation.v" \
    "$RV32X_DIR/simulation/obj_dir" "$RV32X_DIR/simulation/rv32x_simulation"
  "$RV32X_DIR/scripts/nsx/run_riscv_tests.sh"
  RAN_SUITES+=("rv32x_dev(riscv-tests)")
  echo "[rv32x_dev] regenerating FPGA BRAM SystemVerilog with nsxc..."
  make -C "$RV32X_DIR/FPGA" clean synth_sv RAM=BRAM
  if command -v circt-verilog >/dev/null 2>&1; then
    echo "[rv32x_dev] checking generated FPGA BRAM SystemVerilog with circt-verilog..."
    circt-verilog --parse-only \
      "$RV32X_DIR/FPGA/synth/rv32x.sv" \
      "$RV32X_DIR/FPGA/synth/bootrom_bram.sv" \
      "$RV32X_DIR/FPGA/synth/mainmem.sv"
  fi
  RAN_SUITES+=("rv32x_dev(fpga-synth-sv)")
  if [[ $WITH_LINUX -eq 1 ]]; then
    echo "[rv32x_dev] building and verifying Linux + OpenSBI + BusyBox..."
    "$RV32X_DIR/scripts/nsx/build_and_run_linux.sh"
    RAN_SUITES+=("rv32x_dev(linux-busybox)")
  fi
fi

echo "[PASS] Submodule regression checks passed: ${RAN_SUITES[*]}"
