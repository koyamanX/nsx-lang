#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Source this file to add local user-space verification and compiler tools to PATH:
#   source scripts/env.sh

if [[ "${BASH_SOURCE[0]}" == "${0}" ]]; then
  echo "Use 'source scripts/env.sh' instead of executing directly." >&2
  exit 1
fi

_NSX_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

if [[ -d "${_NSX_ROOT}/.tools/circt/firtool-1.164.0" ]]; then
  export CIRCT_SDK_DIR="${_NSX_ROOT}/.tools/circt/firtool-1.164.0"
  export PATH="${CIRCT_SDK_DIR}/bin:${PATH}"
fi
if [[ -d "${HOME}/.elan/bin" ]]; then
  export PATH="${HOME}/.elan/bin:${PATH}"
fi
if [[ -d "${_NSX_ROOT}/.tools/quint/node_modules/.bin" ]]; then
  export PATH="${_NSX_ROOT}/.tools/quint/node_modules/.bin:${PATH}"
fi
if [[ -d "${_NSX_ROOT}/.tools/jre/bin" ]]; then
  export JAVA_HOME="${_NSX_ROOT}/.tools/jre"
  export PATH="${JAVA_HOME}/bin:${PATH}"
fi
if [[ -d "${_NSX_ROOT}/.tools/lizard-venv/bin" ]]; then
  export PATH="${_NSX_ROOT}/.tools/lizard-venv/bin:${PATH}"
fi
if [[ -d "${_NSX_ROOT}/.tools/venv/bin" ]]; then
  export PATH="${_NSX_ROOT}/.tools/venv/bin:${PATH}"
fi
if [[ -d "${_NSX_ROOT}/.tools/jscpd/node_modules/.bin" ]]; then
  export PATH="${_NSX_ROOT}/.tools/jscpd/node_modules/.bin:${PATH}"
fi
if [[ -d "${_NSX_ROOT}/.tools/iwyu/usr/bin" ]]; then
  export PATH="${_NSX_ROOT}/.tools/iwyu/usr/bin:${PATH}"
fi

unset _NSX_ROOT
