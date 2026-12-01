// Mirrors Hyprland outputs and windows through ext-image-copy-capture-v1 into shared memory, the
// pointer painted in, every time the source shows a new frame. Each capture has its own Wayland
// connection and thread; the render thread takes the newest frame with capture_take.
#pragma once
#include <stdint.h>

typedef struct Capture Capture;

/** An output by name (HDMI-A-1). Tried again every 2 s while it isn't there. */
Capture *capture_output(const char *name);
/** A window by its stable ID: ext-foreign-toplevel's identifier, Hyprland's stableID. */
Capture *capture_window(const char *stable_id);
/** Ends [c]; it must not be used after. */
void capture_stop(Capture *c);
/** If a frame came since the last call, [fn] gets its pixels (under the capture's lock); 1 then. */
int capture_take(Capture *c, void (*fn)(void *ctx, const uint8_t *px, int w, int h, int bgr), void *ctx);
/** The size of the newest frame, 0 x 0 before the first. */
void capture_size(Capture *c, int *w, int *h);
/** 1 once the source is gone for good: the window closed. */
int capture_gone(Capture *c);
