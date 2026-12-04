// Edge strips: where an item's output ends and Hyprland has nothing beyond, the cursor stops at the
// edge and moves no further, so pushing on past it can't be seen in where the cursor is. A strip one
// pixel thick lies along each such edge instead, over everything (wlr-layer-shell's overlay layer,
// transparent): Hyprland tells the surface under the cursor how far the mouse moved, stopped at the
// edge or not (relative-pointer). app.c takes the cursor into the space once it has been pushed far
// enough. A Wayland connection of its own, on a thread of its own.
#pragma once

enum { EDGE_LEFT, EDGE_RIGHT, EDGE_TOP, EDGE_BOTTOM }; // as app.c's LEFT, RIGHT, TOP, BOTTOM

typedef struct {
    char output[32];
    int edges; // 1 << EDGE_* for each edge that gets a strip
    int slow;  // and those whose pushes count only once the cursor has stayed a moment (along a bar)
} EdgeSpec;

/** Its connection and thread: 0 if the compositor has what it takes (layer shell, relative pointer). */
int edges_start(void);
/** The strips wanted now, all of them (any thread); the same again changes nothing. */
void edges_set(const EdgeSpec *specs, int n);
/** The strip the cursor is on: its output and edge, how far along it (0 to 1, left to right or top
 * to bottom), and how far the mouse has pushed outward since the cursor came onto it (pixels, as the
 * cursor would have moved; pulling back takes off). 0 if it's on none. */
int edges_on(char *output, int cap, int *edge, float *along, float *push);
