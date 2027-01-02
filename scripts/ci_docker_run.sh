#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Execute a command inside the prepared NSX CI Docker container with matching
# workspace path, /tmp cache mount, non-root UID/GID, and forwarded NSX_* envs.
set -euo pipefail

if [[ $# -lt 1 ]]; then
  echo "Usage: scripts/ci_docker_run.sh <command> [args...]" >&2
  exit 2
fi

: "${NSX_CI_IMAGE:?NSX_CI_IMAGE must be set (run ./.github/actions/setup-ci-container first)}"

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"

ENV_ARGS=(
  -e HOME=/home/ci
  -e npm_config_cache=/tmp/nsx-npm-cache
  -e NSX_IN_CI_CONTAINER=1
)
while IFS= read -r var_name; do
  case "${var_name}" in
    NSX_CI_IMAGE|NSX_IN_CI_CONTAINER|CIRCT_SDK_DIR|NSX_STATIC_CIRCT_DIR|NSX_STATIC_FIRTOOL_BIN)
      ;;
    CI|TERM|NSX_*|PAGES_*|CIRCT_*|NSLSAMPLES_*)
      ENV_ARGS+=(-e "${var_name}")
      ;;
  esac
done < <(compgen -v)

exec docker run --rm --init \
  --user "$(id -u):$(id -g)" \
  "${ENV_ARGS[@]}" \
  -v "${REPO_ROOT}:${REPO_ROOT}" \
  -v /tmp:/tmp \
  -w "${PWD}" \
  "${NSX_CI_IMAGE}" \
  "$@"
