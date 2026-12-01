#!/usr/bin/env bash
# Builds xvio into tools/linux/vio/build/ (OpenVINS from external/open_vins; needs eigen, opencv,
# boost, ceres-solver and ffmpeg from pacman).
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
cmake -S "$HERE" -B "$HERE/build" -DCMAKE_BUILD_TYPE=Release >/dev/null
cmake --build "$HERE/build" -j"$(nproc)"
