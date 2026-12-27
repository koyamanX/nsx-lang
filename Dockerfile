# SPDX-License-Identifier: Apache-2.0
FROM ubuntu:24.04 AS builder

ARG NSX_VERSION=""
ARG CIRCT_TAG=firtool-1.164.0
ARG CIRCT_STATIC_SHA256=bfc4ac67ade0a5fab88b73d20ecf98374a78efb21784e5737b721af5c43f32ea
ARG FIRRTL_BIN_SHA256=f6a59900c75cadb790880492f7328e569ca0dec56bda72bd2ca48613ac23162a

ENV DEBIAN_FRONTEND=noninteractive

RUN apt-get update && apt-get install -y --no-install-recommends \
    ca-certificates \
    curl \
    ninja-build \
    cmake \
    clang \
    lld \
    libz3-dev \
    zlib1g-dev \
    libxml2-dev \
    python3 \
  && rm -rf /var/lib/apt/lists/*

WORKDIR /opt/circt-sdk
RUN curl -fsSL -o /tmp/circt-static.tar.gz \
      "https://github.com/llvm/circt/releases/download/${CIRCT_TAG}/circt-full-static-linux-x64.tar.gz" \
  && echo "${CIRCT_STATIC_SHA256}  /tmp/circt-static.tar.gz" | sha256sum -c - \
  && tar -xzf /tmp/circt-static.tar.gz -C /opt/circt-sdk \
  && rm -f /tmp/circt-static.tar.gz \
  && curl -fsSL -o /tmp/firrtl-bin.tar.gz \
      "https://github.com/llvm/circt/releases/download/${CIRCT_TAG}/firrtl-bin-linux-x64.tar.gz" \
  && echo "${FIRRTL_BIN_SHA256}  /tmp/firrtl-bin.tar.gz" | sha256sum -c - \
  && mkdir -p /opt/firtool-bin \
  && tar -xzf /tmp/firrtl-bin.tar.gz -C /opt/firtool-bin \
  && rm -f /tmp/firrtl-bin.tar.gz

WORKDIR /src
COPY . .

RUN NSX_VER="${NSX_VERSION:-$(head -n 1 /src/VERSION | tr -d '[:space:]')}" \
  && test -n "${NSX_VER}" \
  && cmake -S /src -B /src/build -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_C_COMPILER=clang \
    -DCMAKE_CXX_COMPILER=clang++ \
    -DCMAKE_PREFIX_PATH="/opt/circt-sdk/${CIRCT_TAG}" \
    -DNSX_PACKAGE_VERSION="${NSX_VER}" \
    -DNSX_EMBED_BUILD_PATHS=OFF \
    -DNSX_BUNDLE_FIRTOOL=ON \
    -DNSX_BUNDLE_FIRTOOL_PATH="/opt/firtool-bin/${CIRCT_TAG}/bin/firtool" \
  && cmake --build /src/build --target nsx nsxc nsxd nsx-opt \
  && cmake --install /src/build --prefix /opt/nsx-stage --strip

FROM ubuntu:24.04 AS runtime

ENV DEBIAN_FRONTEND=noninteractive

RUN apt-get update && apt-get install -y --no-install-recommends \
    ca-certificates \
    libstdc++6 \
    zlib1g \
  && rm -rf /var/lib/apt/lists/*

COPY --from=builder /opt/nsx-stage/ /usr/local/

LABEL org.opencontainers.image.source="https://github.com/koyamanX/nsx-lang" \
      org.opencontainers.image.licenses="Apache-2.0" \
      org.opencontainers.image.description="NSX hardware description language toolchain"

WORKDIR /workspace
CMD ["nsx", "--help"]
