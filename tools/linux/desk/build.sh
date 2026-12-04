#!/usr/bin/env bash
# Builds xdesk into tools/linux/desk/build/, with the Wayland capture protocols generated there.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
OUT="$HERE/build"
P=/usr/share/wayland-protocols/staging
mkdir -p "$OUT/proto"
# The edge strips' (edges.c): relative-pointer, and wlr-layer-shell (kept here, as wayland-protocols
# hasn't it), whose popups are xdg-shell's.
U=/usr/share/wayland-protocols/unstable
for xml in "$P"/ext-image-capture-source/ext-image-capture-source-v1.xml "$P"/ext-image-copy-capture/ext-image-copy-capture-v1.xml \
  "$P"/ext-foreign-toplevel-list/ext-foreign-toplevel-list-v1.xml "$U"/relative-pointer/relative-pointer-unstable-v1.xml \
  /usr/share/wayland-protocols/stable/xdg-shell/xdg-shell.xml "$HERE"/proto/wlr-layer-shell-unstable-v1.xml \
  "$HERE"/proto/wlr-virtual-pointer-unstable-v1.xml; do
  name=$(basename "$xml" .xml)
  wayland-scanner client-header "$xml" "$OUT/proto/$name-client-protocol.h"
  wayland-scanner private-code "$xml" "$OUT/proto/$name-protocol.c"
done
cc -O2 -Wall -Wextra -I"$OUT/proto" -o "$OUT/xdesk" "$HERE"/{xdesk,app,apps,capture,displays,edges,glasses,handview,hostrender,hypr,keys,lens,mag,text}.c "$OUT"/proto/*-protocol.c \
  $(pkg-config --cflags --libs sdl3 glesv2 wayland-client wayland-cursor pangocairo) -lm -lpthread
