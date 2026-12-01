// A window's own display: a headless output (XDESK-1, XDESK-2, ...) the window is moved onto and
// fills, so it can be shown and used apart from the monitors, at a size, shape and scale of its own.
// HyperVNC's pop-out, done the same way. One may be empty, for
// the next app opened on it to fill; or a desktop (a virtual monitor), whose windows are laid out
// there as on any monitor. Hyprland is asked on a thread of this file's own: every call here only
// queues the work.
#pragma once

typedef struct {
    char name[16];     // XDESK-n
    char address[24];  // the window's, 0x...
    int w, h;          // pixels
    float scale;
    int x, y;          // where in Hyprland's layout (logical pixels)
    int desktop;       // a virtual monitor: gaps, borders and its bar as on any monitor
} DisplaySpec;

enum { DISPLAY_NONE, DISPLAY_OPENING, DISPLAY_OPEN, DISPLAY_FAILED };

/** Starts the thread; first it takes back what an earlier run left (outputs named XDESK-*). */
void displays_start(void);
/** A new display for [s]'s window: the real monitors pinned where they are (once), the output
 * made, the window moved onto it and made fullscreen there (it fills it; the bar fades out, and is
 * kept under it). No window (address ""): the display is made empty. */
void displays_open(const DisplaySpec *s);
/** A new size, scale or place for an open display. */
void displays_update(const DisplaySpec *s);
/** Window [address] is display [name]'s (again, or a new one opened on it): fullscreen there. ""
 * when it has none now (its window closed or went elsewhere). */
void displays_fill(const char *name, const char *address);
/** The output removed, its window back to workspace [home_ws] (0: the first monitor's), and any
 * other window on it onto the first monitor. [close_apps]: its windows are asked to close first
 * (those that don't, as one asking to save, go to the first monitor). */
void displays_close(const char *name, const char *address, int home_ws, int close_apps);
/** Every display closed before this returns (exit). */
void displays_close_all(void);
/** Where display [name] is: DISPLAY_*. */
int displays_state(const char *name);
