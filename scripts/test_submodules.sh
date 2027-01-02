#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Build nsxc and run worktree-safe regression suites for turboV and rv32x_dev submodules.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
TURBOV_SRC_DIR="$REPO_ROOT/third_party/turboV"
RV32X_SRC_DIR="$REPO_ROOT/third_party/rv32x_dev"

ONLY="all"
OPT_LEVEL="${NSX_SUBMODULE_OPT_LEVEL:-O2}"
WORK_DIR="${NSX_SUBMODULE_WORK_DIR:-}"
JOBS="${NSX_SUBMODULE_JOBS:-}"
WITH_LINUX=0
SKIP_NSXC_BUILD=0
APT_ARGS=()
GIT_HTTPS_ARGS=(
  -c 'url.https://github.com/.insteadOf=git@github.com:/'
  -c 'url.https://github.com/.insteadOf=git@github.com:'
)
SHARED_LOCK_FILE="/tmp/nsx-submodule-shared.lock"

usage() {
  cat <<'EOF'
Usage: scripts/test_submodules.sh [options]

Options:
  --only <turbov|rv32x>    Run regression suite for a single submodule (default: both)
  --opt-level <O0|O1|O2>   Optimization level injected into nsxc wrapper (default: O2)
  --work-dir <DIR>         Isolated staging/build root (default: build/submodules-<OPT>)
  --jobs <N>               Max parallel build/test jobs (default: nproc)
  --with-linux             Also build and run rv32x_dev Linux + OpenSBI + BusyBox test
  --install-apt            Pass --install-apt to submodule host tool installers
  --skip-nsxc-build        Use existing build/nsxc (or $NSXC) without rebuilding
  -h, --help               Show this help message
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
    --opt-level)
      [[ $# -ge 2 ]] || { echo "ERROR: --opt-level requires an argument (O0|O1|O2)" >&2; exit 2; }
      case "$2" in
        O0|O1|O2) OPT_LEVEL="$2" ;;
        -O0|-O1|-O2) OPT_LEVEL="${2#-}" ;;
        *) echo "ERROR: invalid --opt-level '$2' (expected O0, O1, or O2)" >&2; exit 2 ;;
      esac
      shift 2
      ;;
    --work-dir)
      [[ $# -ge 2 ]] || { echo "ERROR: --work-dir requires a directory path" >&2; exit 2; }
      WORK_DIR="$2"
      shift 2
      ;;
    --jobs)
      [[ $# -ge 2 ]] || { echo "ERROR: --jobs requires a positive integer" >&2; exit 2; }
      if [[ ! "$2" =~ ^[1-9][0-9]*$ ]]; then
        echo "ERROR: invalid --jobs value '$2'" >&2
        exit 2
      fi
      JOBS="$2"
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

case "$OPT_LEVEL" in
  O0|O1|O2) ;;
  -O0|-O1|-O2) OPT_LEVEL="${OPT_LEVEL#-}" ;;
  *) echo "ERROR: invalid optimization level '$OPT_LEVEL' (expected O0, O1, or O2)" >&2; exit 2 ;;
esac

if [[ -z "$JOBS" ]]; then
  JOBS="$(nproc)"
fi
if [[ -z "$WORK_DIR" ]]; then
  WORK_DIR="$REPO_ROOT/build/submodules-${OPT_LEVEL}"
fi
mkdir -p "$WORK_DIR"
WORK_DIR="$(cd "$WORK_DIR" && pwd)"

source "$REPO_ROOT/scripts/env.sh"

if [[ $SKIP_NSXC_BUILD -eq 0 ]]; then
  echo "[nsxc] building compiler (-j${JOBS})..."
  if [[ ! -f "$REPO_ROOT/build/CMakeCache.txt" ]]; then
    cmake -S "$REPO_ROOT" -B "$REPO_ROOT/build" -G Ninja -DCMAKE_BUILD_TYPE=Release
  fi
  cmake --build "$REPO_ROOT/build" --target nsxc -j "$JOBS"
fi

REAL_NSXC="${NSXC:-$REPO_ROOT/build/nsxc}"
if [[ ! -x "$REAL_NSXC" ]]; then
  echo "ERROR: nsxc binary not found or not executable: $REAL_NSXC" >&2
  exit 1
fi
REAL_NSXC="$(cd "$(dirname "$REAL_NSXC")" && pwd)/$(basename "$REAL_NSXC")"

WRAP_BIN_DIR="$WORK_DIR/bin"
RV_BIN_DIR="$WORK_DIR/rv-tools/bin"
RV32_BIN_DIR="$WORK_DIR/rv-tools/rv32-bin"
mkdir -p "$WRAP_BIN_DIR" "$RV_BIN_DIR" "$RV32_BIN_DIR"

cat > "$WRAP_BIN_DIR/nsxc" <<EOF
#!/usr/bin/env bash
set -euo pipefail
filtered=()
for arg in "\$@"; do
  case "\$arg" in
    -O0|-O1|-O2) ;;
    *) filtered+=("\$arg") ;;
  esac
done
exec "$REAL_NSXC" "-${OPT_LEVEL}" \${filtered[@]+"\${filtered[@]}"}
EOF
chmod +x "$WRAP_BIN_DIR/nsxc"

export NSXC="$WRAP_BIN_DIR/nsxc"
export PATH="$WRAP_BIN_DIR:$RV_BIN_DIR:$PATH"
echo "[nsxc] using wrapper $NSXC -> $REAL_NSXC (-${OPT_LEVEL}), work-dir=$WORK_DIR, jobs=$JOBS"

run_with_shared_lock() {
  if command -v flock >/dev/null 2>&1; then
    (
      flock -x 9
      "$@"
    ) 9>"$SHARED_LOCK_FILE"
  else
    "$@"
  fi
}

download_and_verify_sha256() {
  local label="$1"
  local dest="$2"
  local expected_sha="$3"
  shift 3
  local urls=("$@")
  local tmp_dl
  tmp_dl="$(mktemp "${dest}.XXXXXX")"
  local url
  for url in "${urls[@]}"; do
    echo "[download] fetching ${label} from ${url}..."
    if curl -fsSL --connect-timeout 15 --retry 2 -o "$tmp_dl" "$url"; then
      if echo "${expected_sha}  ${tmp_dl}" | sha256sum -c - >/dev/null 2>&1; then
        mv -f "$tmp_dl" "$dest"
        return 0
      fi
      echo "[download] SHA-256 mismatch for ${label} from ${url}, trying next mirror..." >&2
    fi
  done
  rm -f "$tmp_dl"
  echo "ERROR: failed to download and verify ${label} (expected SHA-256 ${expected_sha})." >&2
  return 1
}

ensure_rv32_musl_source() {
  if [[ -f /tmp/rv32-musl/lib/libc.a && -f /tmp/rv32-musl/lib/musl-gcc.specs && -f /tmp/rv32-musl/include/linux/version.h ]]; then
    return 0
  fi
  if [[ -f /tmp/linux_build/musl/configure ]]; then
    rm -rf /tmp/linux_build/musl/.git
    return 0
  fi

  local musl_ver="1.2.5"
  local musl_sha256="a9a118bbe84d8764da0ea0d28b3ab3fae8477fc7e4085d90102b8596fc7c75e4"
  local tarball="$WORK_DIR/musl-${musl_ver}.tar.gz"
  download_and_verify_sha256 \
    "musl-${musl_ver}" \
    "$tarball" \
    "$musl_sha256" \
    "https://deb.debian.org/debian/pool/main/m/musl/musl_${musl_ver}.orig.tar.gz" \
    "https://archive.ubuntu.com/ubuntu/pool/universe/m/musl/musl_${musl_ver}.orig.tar.gz" \
    "http://archive.ubuntu.com/ubuntu/pool/universe/m/musl/musl_${musl_ver}.orig.tar.gz" \
    "https://musl.libc.org/releases/musl-${musl_ver}.tar.gz"

  rm -rf /tmp/linux_build/musl "/tmp/linux_build/musl-${musl_ver}"
  mkdir -p /tmp/linux_build
  tar -xzf "$tarball" -C /tmp/linux_build
  rm -f "$tarball"
  mv "/tmp/linux_build/musl-${musl_ver}" /tmp/linux_build/musl
}

ensure_rv32_musl_complete() {
  if [[ -f /tmp/rv32-musl/lib/libc.a ]]; then
    mkdir -p /tmp/rv32-musl/lib
    cat > /tmp/rv32-musl/lib/musl-gcc.specs <<'EOF'
%rename cpp_options old_cpp_options

*cpp_options:
-nostdinc -isystem /tmp/rv32-musl/include -isystem include%s %(old_cpp_options)

*cc1:
%(cc1_cpu) -nostdinc -isystem /tmp/rv32-musl/include -isystem include%s

*link_libgcc:
-L/tmp/rv32-musl/lib -L .%s

*libgcc:
libgcc.a%s %:if-exists(libgcc_eh.a%s)

*lib:
-lc

*startfile:
%{!shared: /tmp/rv32-musl/lib/crt1.o} /tmp/rv32-musl/lib/crti.o crtbegin.o%s

*endfile:
crtend.o%s /tmp/rv32-musl/lib/crtn.o

*link:
-melf32lriscv -dynamic-linker /tmp/rv32-musl/lib/ld-musl-riscv32.so.1 -nostdlib %{shared:-shared} %{static:-static} %{rdynamic:-export-dynamic}

*esp_link:


*esp_options:


*esp_cpp_options:


EOF
  fi

  if [[ $WITH_LINUX -eq 1 && -d /tmp/rv32-musl/include && ! -f /tmp/rv32-musl/include/linux/version.h ]]; then
    local uapi_inc=""
    if [[ -f /usr/riscv64-linux-gnu/include/linux/version.h ]]; then
      uapi_inc="/usr/riscv64-linux-gnu/include"
    else
      if [[ ! -f /tmp/host-tools/root/usr/riscv64-linux-gnu/include/linux/version.h ]]; then
        mkdir -p /tmp/host-tools/debs /tmp/host-tools/root
        (
          cd /tmp/host-tools/debs
          rm -f linux-libc-dev-riscv64-cross_*.deb
          apt download linux-libc-dev-riscv64-cross
          for deb in ./linux-libc-dev-riscv64-cross_*.deb; do
            dpkg-deb -x "$deb" /tmp/host-tools/root
          done
        )
      fi
      if [[ -f /tmp/host-tools/root/usr/riscv64-linux-gnu/include/linux/version.h ]]; then
        uapi_inc="/tmp/host-tools/root/usr/riscv64-linux-gnu/include"
      fi
    fi
    if [[ -n "$uapi_inc" ]]; then
      local hdr_dir
      for hdr_dir in asm asm-generic linux mtd; do
        if [[ -d "$uapi_inc/$hdr_dir" ]]; then
          cp -a "$uapi_inc/$hdr_dir" /tmp/rv32-musl/include/
        fi
      done
    fi
  fi
}

ensure_busybox_source() {
  if [[ -f /tmp/linux_build/busybox/_install/bin/busybox || -f /tmp/linux_build/busybox/Makefile ]]; then
    return 0
  fi
  local bb_ver="1.36.1"
  local bb_sha256="b8cc24c9574d809e7279c3be349795c5d5ceb6fdf19ca709f80cde50e47de314"
  local tarball="$WORK_DIR/busybox-${bb_ver}.tar.bz2"
  download_and_verify_sha256 \
    "busybox-${bb_ver}" \
    "$tarball" \
    "$bb_sha256" \
    "https://busybox.net/downloads/busybox-${bb_ver}.tar.bz2" \
    "https://mirrors.kernel.org/gentoo/distfiles/4f/busybox-${bb_ver}.tar.bz2" || return $?

  rm -rf /tmp/linux_build/busybox "/tmp/linux_build/busybox-${bb_ver}"
  mkdir -p /tmp/linux_build
  tar -xjf "$tarball" -C /tmp/linux_build
  rm -f "$tarball"
  mv "/tmp/linux_build/busybox-${bb_ver}" /tmp/linux_build/busybox
}

compute_rv32x_linux_payload_stamp() {
  sha256sum \
    "$SCRIPT_DIR/test_submodules.sh" \
    "$RV32X_SRC_DIR/scripts/nsx/build_and_run_linux.sh" \
    "$RV32X_SRC_DIR/scripts/nsx/patches/opensbi-rv32xsoc.patch" \
    "$RV32X_SRC_DIR/software/bootrom/rv32xsoc.dts" | sha256sum | awk '{print $1}'
}

discover_host_toolchain_paths() {
  RV64_GCC_BIN="$(command -v riscv64-unknown-elf-gcc || true)"
  if [[ -z "$RV64_GCC_BIN" && -n "${NSX_HOST_TOOLS_ROOT:-}" && -x "${NSX_HOST_TOOLS_ROOT}/usr/bin/riscv64-unknown-elf-gcc" ]]; then
    RV64_GCC_BIN="${NSX_HOST_TOOLS_ROOT}/usr/bin/riscv64-unknown-elf-gcc"
    export PATH="${NSX_HOST_TOOLS_ROOT}/usr/bin:$PATH"
  fi
  RV64_BIN_DIR="/usr/bin"
  if [[ -n "$RV64_GCC_BIN" ]]; then
    RV64_BIN_DIR="$(cd "$(dirname "$RV64_GCC_BIN")" && pwd)"
  fi

  PICOLIBC_ROOT="/usr/lib/picolibc/riscv64-unknown-elf"
  BFD_H="/usr/include/bfd.h"
  EXTRA_USR_ROOT=""
  local cand_root
  for cand_root in "${NSX_HOST_TOOLS_ROOT:-}" "$(cd "$RV64_BIN_DIR/../.." 2>/dev/null && pwd || true)" "/tmp/host-tools/root"; do
    [[ -n "$cand_root" && -d "$cand_root/usr" ]] || continue
    if [[ ! -d "$PICOLIBC_ROOT/include" && -d "$cand_root/usr/lib/picolibc/riscv64-unknown-elf/include" ]]; then
      PICOLIBC_ROOT="$cand_root/usr/lib/picolibc/riscv64-unknown-elf"
    fi
    if [[ ! -f "$BFD_H" && -f "$cand_root/usr/include/bfd.h" ]]; then
      BFD_H="$cand_root/usr/include/bfd.h"
      EXTRA_USR_ROOT="$cand_root"
    fi
  done

  if [[ -n "$EXTRA_USR_ROOT" ]]; then
    local multi_lib="$EXTRA_USR_ROOT/usr/lib/x86_64-linux-gnu"
    export LD_LIBRARY_PATH="${multi_lib}:$EXTRA_USR_ROOT/usr/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
  fi
}

stage_clean_submodule_tree() {
  local src_dir="$1"
  local dst_dir="$2"
  mkdir -p "$dst_dir"
  if command -v rsync >/dev/null 2>&1; then
    rsync -a --delete --delete-excluded \
      --exclude='.git' \
      --exclude='build' \
      --exclude='simulation/out' \
      --exclude='simulation/obj_dir' \
      --exclude='simulation/rv32x_simulation' \
      --exclude='simulation/bootrom.hex' \
      --exclude='simulation/failed' \
      --exclude='simulation/logs' \
      --exclude='FPGA/synth' \
      "$src_dir/" "$dst_dir/"
  else
    rm -rf "$dst_dir"
    cp -a "$src_dir" "$dst_dir"
    find "$dst_dir" -name '.git' -exec rm -rf {} +
    rm -rf "$dst_dir/build" "$dst_dir/simulation/out" "$dst_dir/simulation/obj_dir" \
      "$dst_dir/simulation/rv32x_simulation" "$dst_dir/simulation/bootrom.hex" \
      "$dst_dir/simulation/failed" "$dst_dir/simulation/logs" "$dst_dir/FPGA/synth"
  fi
}

rewrite_staged_tree_for_isolation() {
  local staged_dir="$1"
  discover_host_toolchain_paths
  local bfd_inc_dir
  bfd_inc_dir="$(dirname "$BFD_H")"

  python3 - "$staged_dir" "$RV_BIN_DIR" "$RV32_BIN_DIR" "$RV64_BIN_DIR" "$PICOLIBC_ROOT" "$BFD_H" "$bfd_inc_dir" "$EXTRA_USR_ROOT" "$JOBS" <<'PY'
from pathlib import Path
import re
import sys

staged = Path(sys.argv[1])
rv_bin, rv32_bin, rv64_bin, pico_root, bfd_h, bfd_inc, extra_root, jobs = sys.argv[2:10]

for p in staged.rglob("*"):
    if not p.is_file():
        continue
    if p.name not in ("CMakeLists.txt", "Makefile") and p.suffix != ".sh":
        continue
    try:
        txt = p.read_text(encoding="utf-8")
    except UnicodeDecodeError:
        continue
    orig = txt
    txt = txt.replace("/tmp/rv32-bin", rv32_bin)
    txt = txt.replace("/tmp/bin", rv_bin)
    txt = txt.replace("/usr/bin/riscv64-unknown-elf-", f"{rv64_bin}/riscv64-unknown-elf-")
    txt = txt.replace("/usr/lib/picolibc/riscv64-unknown-elf", pico_root)
    txt = txt.replace("/usr/include/bfd.h", bfd_h)
    txt = txt.replace("! -d /tmp/linux_build/musl/.git", "! -f /tmp/linux_build/musl/configure")
    txt = txt.replace(
        "if [[ ! -f /tmp/rv32-musl/lib/libc.a || ! -f /tmp/rv32-musl/lib/musl-gcc.specs ]]; then",
        "if [[ ! -f /tmp/rv32-musl/lib/libc.a ]]; then",
    )
    txt = txt.replace('! -d "$BUILD_ROOT/busybox/.git"', '! -f "$BUILD_ROOT/busybox/Makefile"')
    txt = txt.replace('! -d "$BUILD_ROOT/linux/.git"', '! -f "$BUILD_ROOT/linux/Makefile"')
    txt = txt.replace(
        '--elf "$FW_PAYLOAD" --log "$BUILD_ROOT/boot.log"',
        '--elf "$FW_PAYLOAD" --timeout "${NSX_LINUX_BOOT_TIMEOUT:-900}" --log "$BUILD_ROOT/boot.log"',
    )
    txt = txt.replace(
        "-e 's/^CONFIG_HWCLOCK=y$/# CONFIG_HWCLOCK is not set/' .config",
        "-e 's/^CONFIG_HWCLOCK=y$/# CONFIG_HWCLOCK is not set/' "
        "-e 's/^CONFIG_TC=y$/# CONFIG_TC is not set/' "
        "-e 's/^CONFIG_SHA1_HWACCEL=y$/# CONFIG_SHA1_HWACCEL is not set/' "
        "-e 's/^CONFIG_SHA256_HWACCEL=y$/# CONFIG_SHA256_HWACCEL is not set/' .config",
    )
    txt = txt.replace('yes "" | PATH=', '(yes "" || true) | PATH=')
    if extra_root and p.as_posix().endswith("tools/disasm/CMakeLists.txt"):
        txt = txt.replace(
            'include_directories("/usr/include")',
            f'include_directories("{bfd_inc}" "{extra_root}/usr/include/x86_64-linux-gnu")\n'
            f'link_directories("{extra_root}/usr/lib/x86_64-linux-gnu" "{extra_root}/usr/lib")',
        )
    if p.as_posix().endswith("simulation/elfloader/Makefile"):
        inc_flags = bfd_inc
        if extra_root:
            inc_flags = f"{bfd_inc} -I{extra_root}/usr/include/x86_64-linux-gnu"
        txt = txt.replace("INCLUDE=/usr/include", f"INCLUDE={inc_flags}")
    if extra_root and p.as_posix().endswith("simulation/Makefile"):
        txt = txt.replace(
            "-L../elfloader -lelfloader",
            f"-L../elfloader -L{extra_root}/usr/lib/x86_64-linux-gnu -L{extra_root}/usr/lib -lelfloader",
        )
        txt = txt.replace(
            '-CFLAGS "-O2 -DFAST_SIM',
            f'-CFLAGS "-O2 -I{bfd_inc} -I{extra_root}/usr/include/x86_64-linux-gnu -DFAST_SIM',
        )
    txt = txt.replace('-j"$(nproc)"', f"-j{jobs}")
    txt = txt.replace("-j$$(nproc)", f"-j{jobs}")
    txt = re.sub(r"(?<!\S)-j\s*8\b", f"-j{jobs}", txt)
    if txt != orig:
        p.write_text(txt, encoding="utf-8")
PY

  if [[ -f "$staged_dir/tests/CMakeLists.txt" && -f "$RV32X_SRC_DIR/software/riscv-tests/isa/Makefile" ]]; then
    python3 - "$staged_dir/tests/CMakeLists.txt" "$RV32X_SRC_DIR/software/riscv-tests" "$WORK_DIR/turbov-riscv-tests-src" <<'PY'
from pathlib import Path
import shutil
import sys

cmake_p = Path(sys.argv[1])
local_src = Path(sys.argv[2])
staged_rt = Path(sys.argv[3])
if not staged_rt.is_dir():
    shutil.copytree(
        local_src,
        staged_rt,
        ignore=shutil.ignore_patterns(".git"),
    )
txt = cmake_p.read_text(encoding="utf-8")
old_blk = (
    "    GIT_REPOSITORY https://github.com/riscv-software-src/riscv-tests\n"
    "    GIT_TAG 7530d52174988076c182a9e6cd43eca7a574925f"
)
if old_blk in txt:
    txt = txt.replace(old_blk, f'    SOURCE_DIR "{staged_rt.as_posix()}"\n    DOWNLOAD_COMMAND ""', 1)
    cmake_p.write_text(txt, encoding="utf-8")
PY
  fi
}

RAN_SUITES=()

if [[ "$ONLY" == "all" || "$ONLY" == "turbov" ]]; then
  if [[ ! -f "$TURBOV_SRC_DIR/CMakeLists.txt" ]]; then
    git -C "$REPO_ROOT" "${GIT_HTTPS_ARGS[@]}" submodule update --init third_party/turboV
  fi
  STAGED_TURBOV="$WORK_DIR/turboV"
  echo "[turboV] staging clean submodule copy into $STAGED_TURBOV..."
  stage_clean_submodule_tree "$TURBOV_SRC_DIR" "$STAGED_TURBOV"
  rewrite_staged_tree_for_isolation "$STAGED_TURBOV"

  echo "[turboV] checking host tools (-${OPT_LEVEL})..."
  run_with_shared_lock "$STAGED_TURBOV/scripts/nsx/install_host_tools.sh" ${APT_ARGS[@]+"${APT_ARGS[@]}"}
  echo "[turboV] building SystemVerilog (-${OPT_LEVEL}) and running CTest suite..."
  "$STAGED_TURBOV/scripts/nsx/run_tests.sh"
  RAN_SUITES+=("turboV(${OPT_LEVEL},ctest)")
fi

if [[ "$ONLY" == "all" || "$ONLY" == "rv32x" ]]; then
  if [[ ! -f "$RV32X_SRC_DIR/simulation/Makefile" ]]; then
    git -C "$REPO_ROOT" "${GIT_HTTPS_ARGS[@]}" submodule update --init third_party/rv32x_dev
  fi
  if [[ ! -d "$RV32X_SRC_DIR/integration/mmcspi/src" ]]; then
    git -C "$RV32X_SRC_DIR" "${GIT_HTTPS_ARGS[@]}" submodule update --init integration/mmcspi
  fi
  if [[ ! -f "$RV32X_SRC_DIR/software/riscv-tests/isa/Makefile" ]]; then
    git -C "$RV32X_SRC_DIR" "${GIT_HTTPS_ARGS[@]}" submodule update --init --recursive software/riscv-tests
  fi
  if [[ $WITH_LINUX -eq 1 && ! -f "$RV32X_SRC_DIR/software/opensbi/Makefile" ]]; then
    git -C "$RV32X_SRC_DIR" "${GIT_HTTPS_ARGS[@]}" submodule update --init software/opensbi
  fi

  STAGED_RV32X="$WORK_DIR/rv32x_dev"
  echo "[rv32x_dev] staging clean submodule copy into $STAGED_RV32X..."
  stage_clean_submodule_tree "$RV32X_SRC_DIR" "$STAGED_RV32X"
  rewrite_staged_tree_for_isolation "$STAGED_RV32X"

  echo "[rv32x_dev] checking host tools (-${OPT_LEVEL})..."
  run_with_shared_lock ensure_rv32_musl_source
  run_with_shared_lock "$STAGED_RV32X/scripts/nsx/install_host_tools.sh" ${APT_ARGS[@]+"${APT_ARGS[@]}"}
  run_with_shared_lock ensure_rv32_musl_complete

  echo "[rv32x_dev] building SystemVerilog (-${OPT_LEVEL}) and running riscv-tests..."
  "$STAGED_RV32X/scripts/nsx/run_riscv_tests.sh"
  RAN_SUITES+=("rv32x_dev(${OPT_LEVEL},riscv-tests)")

  echo "[rv32x_dev] regenerating FPGA BRAM SystemVerilog (-${OPT_LEVEL})..."
  make -C "$STAGED_RV32X/FPGA" clean synth_sv RAM=BRAM
  if command -v circt-verilog >/dev/null 2>&1; then
    echo "[rv32x_dev] checking generated FPGA BRAM SystemVerilog with circt-verilog..."
    circt-verilog --parse-only \
      "$STAGED_RV32X/FPGA/synth/rv32x.sv" \
      "$STAGED_RV32X/FPGA/synth/bootrom_bram.sv" \
      "$STAGED_RV32X/FPGA/synth/mainmem.sv"
  fi
  RAN_SUITES+=("rv32x_dev(${OPT_LEVEL},fpga-synth-sv)")

  if [[ $WITH_LINUX -eq 1 ]]; then
    echo "[rv32x_dev] verifying Linux + OpenSBI + BusyBox (-${OPT_LEVEL})..."
    LINUX_BOOT_TIMEOUT=900
    if [[ "$OPT_LEVEL" == "O0" ]]; then
      LINUX_BOOT_TIMEOUT=2700
    fi
    export NSX_LINUX_BOOT_TIMEOUT="$LINUX_BOOT_TIMEOUT"
    rm -f "$STAGED_RV32X/simulation/rv32x_simulation" "$STAGED_RV32X/simulation/obj_dir/rv32x_simulation.o"
    FW_PAYLOAD="/tmp/linux_build/opensbi/build/platform/rv32xsoc/firmware/fw_payload.elf"
    FW_STAMP_FILE="/tmp/linux_build/opensbi/.nsx_fw_payload.sha256"
    EXPECTED_FW_STAMP="$(compute_rv32x_linux_payload_stamp)"
    if [[ -f "$FW_PAYLOAD" && ( ! -f "$FW_STAMP_FILE" || "$(cat "$FW_STAMP_FILE")" != "$EXPECTED_FW_STAMP" ) ]]; then
      echo "[rv32x_dev] invalidating stale OpenSBI/DTB payload (input provenance changed)..."
      rm -rf /tmp/linux_build/opensbi/build /tmp/linux_build/rv32xsoc.dtb "$FW_STAMP_FILE"
    fi
    if [[ -f "$FW_PAYLOAD" ]]; then
      make -C "$STAGED_RV32X/simulation" obj_dir SIMOPT=-DKERNEL_START_ADDR=0x80400000
      make -C "$STAGED_RV32X/simulation" rv32x_simulation SIMOPT=-DKERNEL_START_ADDR=0x80400000 -j"$JOBS"
      python3 "$STAGED_RV32X/scripts/nsx/run_linux_busybox_test.py" \
        --elf "$FW_PAYLOAD" \
        --timeout "$LINUX_BOOT_TIMEOUT" \
        --log "$WORK_DIR/linux-boot-${OPT_LEVEL}.log"
    else
      run_with_shared_lock ensure_busybox_source
      run_with_shared_lock "$STAGED_RV32X/scripts/nsx/build_and_run_linux.sh"
      if [[ -d /tmp/linux_build/opensbi ]]; then
        printf '%s\n' "$EXPECTED_FW_STAMP" > "$FW_STAMP_FILE"
      fi
    fi
    RAN_SUITES+=("rv32x_dev(${OPT_LEVEL},linux-busybox)")
  fi
fi

echo "[PASS] Submodule regression checks passed (-${OPT_LEVEL}): ${RAN_SUITES[*]}"
