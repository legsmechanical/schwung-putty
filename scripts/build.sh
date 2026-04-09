#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO_ROOT="$(dirname "$SCRIPT_DIR")"
IMAGE_NAME="putty-builder"

if [ -z "${CROSS_PREFIX:-}" ] && [ ! -f "/.dockerenv" ]; then
  if command -v docker >/dev/null 2>&1; then
    if ! docker image inspect "$IMAGE_NAME" >/dev/null 2>&1; then
      docker build -t "$IMAGE_NAME" -f "$SCRIPT_DIR/Dockerfile" "$REPO_ROOT"
    fi
    docker run --rm \
      -v "$REPO_ROOT:/build" \
      -u "$(id -u):$(id -g)" \
      -w /build \
      "$IMAGE_NAME" \
      ./scripts/build.sh
    exit 0
  fi
fi

CROSS_PREFIX="${CROSS_PREFIX:-aarch64-linux-gnu-}"
if ! command -v "${CROSS_PREFIX}gcc" >/dev/null 2>&1; then
  echo "Compiler ${CROSS_PREFIX}gcc not found; falling back to host gcc"
  CROSS_PREFIX=""
fi

cd "$REPO_ROOT"
mkdir -p build dist/putty

echo "=== Building Putty ==="

"${CROSS_PREFIX}gcc" -std=c11 -O3 -g -shared -fPIC \
  src/dsp/putty_plugin.c \
  -o build/dsp.so \
  -Isrc \
  -Isrc/dsp \
  -lm

cp src/module.json dist/putty/module.json
cp src/ui.js dist/putty/ui.js
cp build/dsp.so dist/putty/dsp.so

(
  cd dist
  tar -czf putty-module.tar.gz putty
)

echo "Build complete: dist/putty and dist/putty-module.tar.gz"
