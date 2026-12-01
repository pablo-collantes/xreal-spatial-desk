#!/usr/bin/env bash
# Builds lsrcard into tools/linux/lsr/build/.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
mkdir -p "$HERE/build"
cc -O2 -Wall -Wextra -o "$HERE/build/lsrcard" "$HERE/lsrcard.c" $(pkg-config --cflags --libs sdl3 glesv2 cairo) -lm -lpthread
