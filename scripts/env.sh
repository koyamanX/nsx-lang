#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Source this file (supports bash and zsh) to add local user-space verification
# and compiler tools to PATH:
#   source scripts/env.sh

if [[ -n "${BASH_VERSION:-}" ]]; then
  if [[ "${BASH_SOURCE[0]}" == "${0}" ]]; then
    echo "Use 'source scripts/env.sh' instead of executing directly." >&2
    exit 1
  fi
  _NSX_SCRIPT_PATH="${BASH_SOURCE[0]}"
elif [[ -n "${ZSH_VERSION:-}" ]]; then
  case "${ZSH_EVAL_CONTEXT:-}" in
    *:file*) ;;
    *)
      echo "Use 'source scripts/env.sh' instead of executing directly." >&2
      exit 1
      ;;
  esac
  eval '_NSX_SCRIPT_PATH="${(%):-%x}"'
else
  _NSX_SCRIPT_PATH="$0"
fi

_NSX_ROOT="$(cd "$(dirname "${_NSX_SCRIPT_PATH}")/.." && pwd)"
unset _NSX_SCRIPT_PATH

if [[ "${NSX_IN_CI_CONTAINER:-0}" != "1" ]]; then
  if [[ -d "${_NSX_ROOT}/.tools/circt/firtool-1.164.0" ]]; then
    export CIRCT_SDK_DIR="${_NSX_ROOT}/.tools/circt/firtool-1.164.0"
    export PATH="${CIRCT_SDK_DIR}/bin:${PATH}"
  fi
  if [[ -d "${_NSX_ROOT}/.tools/node/bin" ]]; then
    export PATH="${_NSX_ROOT}/.tools/node/bin:${PATH}"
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
fi

unset _NSX_ROOT
