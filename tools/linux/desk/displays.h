// A window's own display: a headless output (XDESK-1, XDESK-2, ...) the window is moved onto and
// fills, so it can be shown and used apart from the monitors, at a size, shape and scale of its own.
// HyperVNC's pop-out, done the same way. Hyprland is asked on
// a thread of this file's own: every call here only queues the work.
#pragma once

typedef struct {
    char name[16];     // XDESK-n
    char address[24];  // the window's, 0x...
    int w, h;          // pixels
    float scale;
    int x, y;          // where in Hyprland's layout (logical pixels)
} DisplaySpec;

enum { DISPLAY_NONE, DISPLAY_OPENING, DISPLAY_OPEN, DISPLAY_FAILED };

/** Starts the thread; first it takes back what an earlier run left (outputs named XDESK-*). */
void displays_start(void);
/** A new display for [s]'s window: the real monitors pinned where they are (once), the output
 * made, the window moved onto it and made fullscreen there (it fills it; the bar fades out). */
void displays_open(const DisplaySpec *s);
/** A new size, scale or place for an open display. */
void displays_update(const DisplaySpec *s);
/** The window on display [name] fullscreen again (it left that). */
void displays_fill(const char *name, const char *address);
/** The window back to workspace [home_ws] (0: the first monitor's), the output removed. */
void displays_close(const char *name, const char *address, int home_ws);
/** Every display closed before this returns (exit). */
void displays_close_all(void);
/** Where display [name] is: DISPLAY_*. */
int displays_state(const char *name);
