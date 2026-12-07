#!/bin/sh

set -eu

SCRIPT_DIR="$(CDPATH= cd -- "$(dirname "$0")" && pwd)"
ROOT_DIR="$(CDPATH= cd -- "${SCRIPT_DIR}/.." && pwd)"

if [ "$(uname -s)" != "Darwin" ]; then
  echo "Error: scripts/install-dev.sh currently supports macOS only."
  exit 1
fi

. "${ROOT_DIR}/scripts/lib/common.sh"
BUILD_DIR="$(dev_build_dir)"
sh "${ROOT_DIR}/scripts/build-ae-plugin.sh"
MOMENTUM_PLUGIN_SOURCE="${BUILD_DIR}/Debug/Momentum.plugin" sh "${ROOT_DIR}/scripts/install.sh"
