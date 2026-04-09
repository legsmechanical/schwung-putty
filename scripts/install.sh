#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO_ROOT="$(dirname "$SCRIPT_DIR")"

cd "$REPO_ROOT"

if [ ! -d dist/putty ]; then
  echo "dist/putty missing; run ./scripts/build.sh first"
  exit 1
fi

TARGET="/data/UserData/schwung/modules/sound_generators/putty"
ssh ableton@move.local "mkdir -p $TARGET"
scp -r dist/putty/* ableton@move.local:"$TARGET/"
ssh ableton@move.local "chmod -R a+rw $TARGET"

echo "Installed Putty module to $TARGET"
