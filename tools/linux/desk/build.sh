#!/usr/bin/env bash
# Builds xdesk into tools/linux/desk/build/, with the Wayland capture protocols generated there.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
OUT="$HERE/build"
P=/usr/share/wayland-protocols/staging
mkdir -p "$OUT/proto"
for x in ext-image-capture-source/ext-image-capture-source-v1 ext-image-copy-capture/ext-image-copy-capture-v1 ext-foreign-toplevel-list/ext-foreign-toplevel-list-v1; do
  name=$(basename "$x")
  wayland-scanner client-header "$P/$x.xml" "$OUT/proto/$name-client-protocol.h"
  wayland-scanner private-code "$P/$x.xml" "$OUT/proto/$name-protocol.c"
done
cc -O2 -Wall -Wextra -I"$OUT/proto" -o "$OUT/xdesk" "$HERE"/{xdesk,app,apps,capture,displays,glasses,handview,hostrender,hypr,keys,lens,mag,text}.c "$OUT"/proto/*-protocol.c \
  $(pkg-config --cflags --libs sdl3 glesv2 wayland-client pangocairo) -lm -lpthread
