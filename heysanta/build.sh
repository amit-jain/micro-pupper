#!/usr/bin/env bash
# Build the HeySanta firmware in Espressif's ESP-IDF v5.4.1 image (needs only Docker).
# Usage: heysanta/build.sh [idf.py args...]   (default: build)
set -euo pipefail
cd "$(dirname "$0")/.."
args=("$@")
[ ${#args[@]} -eq 0 ] && args=(build)
docker run --rm -v "$PWD":/project -w /project \
  -e HOST_UID="$(id -u)" -e HOST_GID="$(id -g)" \
  espressif/idf:v5.4.1 \
  bash -c 'git config --global --add safe.directory "*"
           # Each container starts clean; reconfigure reinstalls the Python packages
           # that the eye-animation packing step needs.
           if [ -f sdkconfig ]; then idf.py reconfigure >/dev/null; else idf.py set-target esp32s3; fi
           idf.py "$@"; rc=$?
           chown -R "$HOST_UID:$HOST_GID" /project
           exit $rc' _ "${args[@]}"
