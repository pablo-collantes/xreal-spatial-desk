// Hyprland's IPC socket: where the cursor is, the outputs and windows, and moving the cursor or the
// focus. One short connection per request, as hyprctl does; plain-text replies, parsed line by line.
// Safe from more than one thread.
#pragma once

#define HYPR_MAX_MONITORS 8
#define HYPR_MAX_WINDOWS 64

typedef struct {
    int id;
    char name[32];
    char description[96];
    char model[64];
    int x, y, w, h;       // layout coordinates (logical pixels)
    int px_w, px_h;       // the mode
    float hz, scale;
    int reserved_top;     // what a bar keeps for itself along the top
    int workspace;        // the one it shows
    int special;          // a special workspace shown over it, 0 if none
} HyprMonitor;

typedef struct {
    char address[24];     // 0x..., what dispatchers take
    char stable[24];      // the stable ID, the same as ext-foreign-toplevel's identifier
    char cls[64];
    char title[128];
    int x, y, w, h;
    int workspace, monitor;
    int mapped, hidden, focus_history; // focus_history 0 = focused now, 1 = the one before, ...
    int visible;          // Hyprland's flag, which is 1 on hidden workspaces too: see the monitors' workspaces
    int fullscreen;       // as Hyprland holds it: 0 no, 1 maximized, 2 fullscreen
} HyprWindow;

/** 0 if Hyprland's socket was found (HYPRLAND_INSTANCE_SIGNATURE, or the newest instance). */
int hypr_init(void);
/** The cursor's position in layout coordinates; 0 on success. */
int hypr_cursor(int *x, int *y);
int hypr_monitors(HyprMonitor *out, int cap);
int hypr_windows(HyprWindow *out, int cap);
/** A dispatcher in Lua, e.g. "hl.dsp.cursor.move({ x = 1, y = 2 })"; 0 if Hyprland said ok. */
int hypr_dispatch(const char *lua);
/** Lua run as config, e.g. a monitor rule (hyprctl eval); 0 if Hyprland said ok. */
int hypr_eval(const char *lua);
/** A plain request, e.g. "output create headless XDESK-1"; 0 if Hyprland said ok. */
int hypr_ask(const char *req);
void hypr_move_cursor(int x, int y);
void hypr_focus_window(const char *address);
