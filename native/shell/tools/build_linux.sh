#!/usr/bin/env bash
# Squash VR native shell: the Linux test build (a Node addon: build-linux/shell.node), on Mesa's OpenGL ES.
#   build_linux.sh <deps (fetch_deps.sh)> [build dir]
set -euo pipefail
HERE="$(cd "$(dirname "$0")/.." && pwd)"
DEPS="$(cd "$1" && pwd)"; B="${2:-$HERE/../build-linux}"
NODE_INC="$(dirname "$(dirname "$(command -v node)")")/include/node"
cmake -S "$HERE" -B "$B" -G Ninja -DSHELL_LINUX_TEST=ON -DSHELL_DEPS="$DEPS" -DNODE_INCLUDE="$NODE_INC"
cmake --build "$B" -j "$(nproc)"
ls -la "$B/shell.node"
