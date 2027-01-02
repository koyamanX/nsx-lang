# SPDX-License-Identifier: Apache-2.0
# Multi-stage Linux CI toolchain image for NSX GitHub Actions workflows.
# Stages:
#   - base      : Ubuntu 26.04 + Clang/CMake/Ninja/Python/zsh + shared CIRCT SDK
#   - analysis  : base + clang-tidy, clang-tools, cppcheck, iwyu, lark, lizard, jscpd
#   - formal    : base + Verilator, Yosys, Z3, Temurin JRE 21, Quint + evaluator, Lean 4
#   - web       : base + Node 22, Emscripten 4.0.6, Playwright Chromium, Vim, Emacs
#   - riscv     : base + Verilator + RISC-V 64/32 cross toolchain & Linux build tools
#   - pkg-linux : Clean Ubuntu 24.04 + static CIRCT SDK + firtool + rpm/dpkg-dev + simulators

FROM ubuntu:26.04 AS node-provider

ARG NODE_VERSION=v22.14.0
ARG NODE_LINUX_X64_SHA256=69b09dba5c8dcb05c4e4273a4340db1005abeafe3927efda2bc5b249e80437ec

ENV DEBIAN_FRONTEND=noninteractive

RUN apt-get update && apt-get install -y --no-install-recommends \
    ca-certificates \
    curl \
    xz-utils \
  && rm -rf /var/lib/apt/lists/* \
  && curl -fsSL -o /tmp/node.tar.xz \
      "https://nodejs.org/dist/${NODE_VERSION}/node-${NODE_VERSION}-linux-x64.tar.xz" \
  && echo "${NODE_LINUX_X64_SHA256}  /tmp/node.tar.xz" | sha256sum -c - \
  && mkdir -p /opt/node \
  && tar -xJf /tmp/node.tar.xz -C /opt/node --strip-components=1 \
  && rm -f /tmp/node.tar.xz

# ------------------------------------------------------------------------------
FROM ubuntu:26.04 AS base

ARG CIRCT_TAG=firtool-1.164.0
ARG CIRCT_SHARED_LINUX_X64_SHA256=8bc16060f8a2d6af249b37b3f68705a4acc5a448f5776a28b6d97f13577e074e

ENV DEBIAN_FRONTEND=noninteractive

RUN apt-get update && apt-get install -y --no-install-recommends \
    ca-certificates \
    curl \
    git \
    tar \
    xz-utils \
    bzip2 \
    unzip \
    patch \
    file \
    procps \
    build-essential \
    clang \
    lld \
    cmake \
    ninja-build \
    pkg-config \
    python3 \
    python3-venv \
    zsh \
    libz3-dev \
    zlib1g-dev \
    libxml2-dev \
  && rm -rf /var/lib/apt/lists/*

RUN groupadd -f -g 1001 runner \
  && (id -u 1001 >/dev/null 2>&1 || useradd -u 1001 -g 1001 -d /home/ci -m -s /bin/bash runner) \
  && mkdir -p /home/ci/.npm \
  && chown -R 1001:1001 /home/ci \
  && chmod -R 0777 /home/ci \
  && git config --system --add safe.directory '*'

RUN curl -fsSL -o /tmp/circt.tar.gz \
      "https://github.com/llvm/circt/releases/download/${CIRCT_TAG}/circt-full-shared-linux-x64.tar.gz" \
  && echo "${CIRCT_SHARED_LINUX_X64_SHA256}  /tmp/circt.tar.gz" | sha256sum -c - \
  && mkdir -p /opt/circt \
  && tar -xzf /tmp/circt.tar.gz -C /opt/circt \
  && rm -f /tmp/circt.tar.gz

ENV HOME=/home/ci \
    CIRCT_SDK_DIR="/opt/circt/${CIRCT_TAG}" \
    PATH="/opt/circt/${CIRCT_TAG}/bin:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin"

# ------------------------------------------------------------------------------
FROM base AS analysis

RUN apt-get update && apt-get install -y --no-install-recommends \
    clang-tidy \
    clang-tools \
    cppcheck \
    iwyu \
  && rm -rf /var/lib/apt/lists/*

COPY --from=node-provider /opt/node /opt/node

RUN python3 -m venv /opt/py-tools \
  && /opt/py-tools/bin/pip install --no-cache-dir \
      lark==1.3.1 \
      lizard==1.26.2 \
  && PATH="/opt/node/bin:${PATH}" npm install --cache /tmp/npm-build-cache --prefix /opt/jscpd --no-audit --no-fund jscpd@5.4.4 \
  && rm -rf /tmp/npm-build-cache \
  && chmod -R a+rX /opt/py-tools /opt/jscpd

ENV PATH="/opt/py-tools/bin:/opt/jscpd/node_modules/.bin:/opt/node/bin:${PATH}"

# ------------------------------------------------------------------------------
FROM base AS formal

ARG TEMURIN_JRE_URL=https://github.com/adoptium/temurin21-binaries/releases/download/jdk-21.0.13.1%2B2/OpenJDK21U-jre_x64_linux_hotspot_21.0.13.1_2.tar.gz
ARG TEMURIN_JRE_SHA256=18f44fab9065217f3ba61d0eef8a7b5f3c3713aa7293001b0d4ac10ede3850f0
ARG QUINT_EVAL_URL=https://github.com/quint-co/quint/releases/download/evaluator/v0.8.0/quint_evaluator-x86_64-unknown-linux-gnu.tar.gz
ARG QUINT_EVAL_SHA256=774020b648a887f511d040fd564a8223c62a996b80f8dc50ea24d8630235be51
ARG ELAN_URL=https://github.com/leanprover/elan/releases/download/v4.5.0/elan-x86_64-unknown-linux-gnu.tar.gz
ARG ELAN_SHA256=797beeb1244d07a6887942f85b32b5c03339c5a69adbb24ffa6ca747eb6bd5e4
ARG LEAN_TOOLCHAIN=leanprover/lean4:v4.19.0

RUN apt-get update && apt-get install -y --no-install-recommends \
    verilator \
    yosys \
    z3 \
  && rm -rf /var/lib/apt/lists/*

COPY --from=node-provider /opt/node /opt/node

RUN curl -fsSL -o /tmp/temurin-jre21.tar.gz "${TEMURIN_JRE_URL}" \
  && echo "${TEMURIN_JRE_SHA256}  /tmp/temurin-jre21.tar.gz" | sha256sum -c - \
  && mkdir -p /opt/jre \
  && tar -xzf /tmp/temurin-jre21.tar.gz -C /opt/jre --strip-components=1 \
  && rm -f /tmp/temurin-jre21.tar.gz

RUN PATH="/opt/node/bin:${PATH}" npm install --cache /tmp/npm-build-cache --prefix /opt/quint --no-audit --no-fund @informalsystems/quint@0.35.0 \
  && rm -rf /tmp/npm-build-cache \
  && curl -fsSL -o /tmp/quint_evaluator.tar.gz "${QUINT_EVAL_URL}" \
  && echo "${QUINT_EVAL_SHA256}  /tmp/quint_evaluator.tar.gz" | sha256sum -c - \
  && mkdir -p /opt/quint-evaluator /home/ci/.quint/rust-evaluator-v0.8.0 /root/.quint/rust-evaluator-v0.8.0 \
  && tar -xzf /tmp/quint_evaluator.tar.gz -C /opt/quint-evaluator \
  && chmod 0755 /opt/quint-evaluator/quint_evaluator \
  && cp /opt/quint-evaluator/quint_evaluator /home/ci/.quint/rust-evaluator-v0.8.0/quint_evaluator \
  && ln -sfn /opt/quint-evaluator/quint_evaluator /root/.quint/rust-evaluator-v0.8.0/quint_evaluator \
  && chmod -R 0777 /home/ci/.quint \
  && chmod 0755 /home/ci/.quint/rust-evaluator-v0.8.0/quint_evaluator \
  && rm -f /tmp/quint_evaluator.tar.gz

ENV ELAN_HOME=/opt/elan

RUN curl -fsSL -o /tmp/elan.tar.gz "${ELAN_URL}" \
  && echo "${ELAN_SHA256}  /tmp/elan.tar.gz" | sha256sum -c - \
  && mkdir -p /tmp/elan-unpack \
  && tar -xzf /tmp/elan.tar.gz -C /tmp/elan-unpack \
  && /tmp/elan-unpack/elan-init -y --no-modify-path --default-toolchain "${LEAN_TOOLCHAIN}" \
  && /opt/elan/bin/lean --version \
  && /opt/elan/bin/lake --version \
  && chmod -R a+rX /opt/elan \
  && ln -sfn /opt/elan /home/ci/.elan \
  && rm -rf /tmp/elan.tar.gz /tmp/elan-unpack

ENV JAVA_HOME=/opt/jre \
    PATH="/opt/elan/bin:/opt/quint/node_modules/.bin:/opt/jre/bin:/opt/node/bin:${PATH}"

# ------------------------------------------------------------------------------
FROM base AS web

ARG EMSDK_VERSION=4.0.6
ARG PLAYWRIGHT_VERSION=1.66.1

RUN apt-get update && apt-get install -y --no-install-recommends \
    vim \
    emacs-nox \
  && rm -rf /var/lib/apt/lists/*

COPY --from=node-provider /opt/node /opt/node

RUN git clone --depth 1 --branch "${EMSDK_VERSION}" https://github.com/emscripten-core/emsdk.git /opt/emsdk \
  && /opt/emsdk/emsdk install "${EMSDK_VERSION}" \
  && /opt/emsdk/emsdk activate "${EMSDK_VERSION}" \
  && rm -rf /opt/emsdk/.git

ENV EMSDK=/opt/emsdk \
    EM_CACHE=/opt/emsdk-cache \
    PLAYWRIGHT_BROWSERS_PATH=/opt/ms-playwright \
    PATH="/opt/emsdk:/opt/emsdk/upstream/emscripten:/opt/node/bin:${PATH}"

RUN mkdir -p /opt/emsdk-cache \
  && printf '#include <emscripten/bind.h>\n#include <string>\n#include <vector>\nint main(){return 0;}\n' > /tmp/warm.cpp \
  && em++ -std=c++17 -O3 --bind /tmp/warm.cpp -o /tmp/warm.js \
  && rm -f /tmp/warm.cpp /tmp/warm.js /tmp/warm.wasm \
  && chmod -R 0777 /opt/emsdk-cache /opt/emsdk/upstream/emscripten/cache

RUN npm install --cache /tmp/npm-build-cache --prefix /opt/playwright --no-audit --no-fund "playwright@${PLAYWRIGHT_VERSION}" \
  && /opt/playwright/node_modules/.bin/playwright install --with-deps chromium \
  && rm -rf /tmp/npm-build-cache /var/lib/apt/lists/* \
  && mkdir -p /opt/ms-playwright \
  && chmod -R a+rX /opt/ms-playwright

# ------------------------------------------------------------------------------
FROM base AS riscv

RUN apt-get update && apt-get install -y --no-install-recommends \
    make \
    g++ \
    verilator \
    gcc-riscv64-unknown-elf \
    binutils-riscv64-unknown-elf \
    binutils-riscv64-linux-gnu \
    picolibc-riscv64-unknown-elf \
    linux-libc-dev-riscv64-cross \
    binutils-multiarch \
    binutils-multiarch-dev \
    libiberty-dev \
    zlib1g-dev \
    libzstd-dev \
    nlohmann-json3-dev \
    bison \
    flex \
    libfl-dev \
    m4 \
    device-tree-compiler \
    cpio \
    libssl-dev \
    libelf-dev \
    rsync \
    bc \
    patch \
  && rm -rf /var/lib/apt/lists/* \
  && mkdir -p /opt/riscv-host-tools/root/usr/bin \
              /opt/riscv-host-tools/root/usr/include \
              /opt/riscv-host-tools/root/usr/share \
              /opt/riscv-host-tools/root/usr/lib \
  && for b in riscv64-linux-gnu-ld.bfd bison flex m4 dtc; do \
       ln -sfn "/usr/bin/${b}" "/opt/riscv-host-tools/root/usr/bin/${b}"; \
     done \
  && ln -sfn /usr/include/nlohmann /opt/riscv-host-tools/root/usr/include/nlohmann \
  && ln -sfn /usr/share/bison /opt/riscv-host-tools/root/usr/share/bison \
  && ln -sfn /usr/lib/x86_64-linux-gnu /opt/riscv-host-tools/root/usr/lib/x86_64-linux-gnu \
  && if [ -d /usr/lib/riscv64-linux-gnu ]; then \
       ln -sfn /usr/lib/riscv64-linux-gnu /opt/riscv-host-tools/root/usr/lib/riscv64-linux-gnu; \
     fi

# ------------------------------------------------------------------------------
FROM ubuntu:24.04 AS pkg-linux

ARG CIRCT_TAG=firtool-1.164.0
ARG CIRCT_STATIC_LINUX_X64_SHA256=bfc4ac67ade0a5fab88b73d20ecf98374a78efb21784e5737b721af5c43f32ea
ARG FIRRTL_BIN_LINUX_X64_SHA256=f6a59900c75cadb790880492f7328e569ca0dec56bda72bd2ca48613ac23162a

ENV DEBIAN_FRONTEND=noninteractive

RUN apt-get update && apt-get install -y --no-install-recommends \
    ca-certificates \
    curl \
    git \
    tar \
    xz-utils \
    file \
    binutils \
    build-essential \
    clang \
    lld \
    cmake \
    ninja-build \
    libz3-dev \
    zlib1g-dev \
    libxml2-dev \
    python3 \
    rpm \
    dpkg-dev \
    verilator \
    iverilog \
    perl \
  && rm -rf /var/lib/apt/lists/*

RUN groupadd -f -g 1001 runner \
  && (id -u 1001 >/dev/null 2>&1 || useradd -u 1001 -g 1001 -d /home/ci -m -s /bin/bash runner) \
  && mkdir -p /home/ci/.npm \
  && chown -R 1001:1001 /home/ci \
  && chmod -R 0777 /home/ci \
  && git config --system --add safe.directory '*'

RUN curl -fsSL -o /tmp/circt-static.tar.gz \
      "https://github.com/llvm/circt/releases/download/${CIRCT_TAG}/circt-full-static-linux-x64.tar.gz" \
  && echo "${CIRCT_STATIC_LINUX_X64_SHA256}  /tmp/circt-static.tar.gz" | sha256sum -c - \
  && mkdir -p /opt/circt-static \
  && tar -xzf /tmp/circt-static.tar.gz -C /opt/circt-static \
  && rm -f /tmp/circt-static.tar.gz \
  && curl -fsSL -o /tmp/firrtl-bin.tar.gz \
      "https://github.com/llvm/circt/releases/download/${CIRCT_TAG}/firrtl-bin-linux-x64.tar.gz" \
  && echo "${FIRRTL_BIN_LINUX_X64_SHA256}  /tmp/firrtl-bin.tar.gz" | sha256sum -c - \
  && mkdir -p /opt/firtool-bin \
  && tar -xzf /tmp/firrtl-bin.tar.gz -C /opt/firtool-bin \
  && rm -f /tmp/firrtl-bin.tar.gz

ENV HOME=/home/ci \
    NSX_STATIC_CIRCT_DIR="/opt/circt-static/${CIRCT_TAG}" \
    NSX_STATIC_FIRTOOL_BIN="/opt/firtool-bin/${CIRCT_TAG}/bin/firtool"
