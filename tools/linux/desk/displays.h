// A window's own display: a headless output (XDESK-1, XDESK-2, ...) the window is moved onto and
// fills, so it can be shown and used apart from the monitors, at a size, shape and scale of its own.
// HyperVNC's pop-out, done the same way. One may be empty, for
// the next app opened on it to fill; or a desktop (a virtual monitor), whose windows are laid out
// there as on any monitor. When xdesk quits, the windows on its displays wait out of sight, on
// special workspaces (special:xdesk, and a virtual monitor's its own), not on the monitors; the
// next run brings them back. Hyprland is asked on a thread of this file's own: every call here only
// queues the work.
#pragma once

typedef struct {
    char name[16];     // XDESK-n
    char address[24];  // the window's, 0x...
    int w, h;          // pixels
    float scale;
    int x, y;          // where in Hyprland's layout (logical pixels)
    int desktop;       // a virtual monitor: gaps, borders and its bar as on any monitor
    char park[24];     // a virtual monitor's special workspace (xdesk-v1, ...): what waits there comes onto it
} DisplaySpec;

enum { DISPLAY_NONE, DISPLAY_OPENING, DISPLAY_OPEN, DISPLAY_FAILED };

/** Starts the thread; first it takes back what an earlier run left (outputs named XDESK-*: their
 * windows onto special:xdesk, out of sight, for this run to find). */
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
/** The output removed, its windows out of sight on special workspace [park] (xdesk quits; the next
 * run brings them back). */
void displays_park(const char *name, const char *park);
/** Every display closed before this returns (exit); any not parked, parked on special:xdesk. */
void displays_close_all(void);
/** Windows still waiting out of sight (special:xdesk...) that no display took back: onto the first
 * monitor. */
void displays_unpark_rest(void);
/** Where display [name] is: DISPLAY_*. */
int displays_state(const char *name);
