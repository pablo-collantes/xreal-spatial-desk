// The desk's keys: every action, and what sets it off: a key, a mouse button or a turn of the wheel,
// with any of Ctrl, Alt, Shift and Super. The defaults are here; the user's own (only those changed)
// are kept in <config>/keys, written by the keys panel (K while arranging). Two kinds of action:
//
//   desk:   while arranging, in xdesk's window (app.c takes them from SDL's events).
//   global: from any window. Hyprland binds them (desk.py, from the file keys_export writes) and
//           sends each as its command through xdesk's FIFO; in xdesk's own window they work too.
#pragma once
#include <SDL3/SDL.h>

enum { MOD_CTRL = 1, MOD_ALT = 2, MOD_SHIFT = 4, MOD_SUPER = 8 };
enum { TRIG_NONE, TRIG_KEY, TRIG_BUTTON, TRIG_WHEEL_UP, TRIG_WHEEL_DOWN };

typedef struct {
    int mods, trigger;
    int code; // TRIG_KEY: an SDL keycode, as without modifiers; TRIG_BUTTON: SDL's button number
} Binding;

typedef enum {
    // While arranging.
    K_NEARER, K_FARTHER, K_ZOOM_IN, K_ZOOM_OUT, K_ZOOM_RESET,
    K_TURN_LEFT, K_TURN_RIGHT, K_TILT_UP, K_TILT_DOWN, K_ROLL_LEFT, K_ROLL_RIGHT, K_SQUARE,
    K_CURVE, K_TAKE_OUT, K_ADD_MONITOR, K_ADD_LAST_WINDOW, K_MOVE_ALL, K_CENTER_ALL, K_LAYOUTS, K_KEYS,
    K_ADD_EMPTY, K_ADD_VIRTUAL, K_SETTINGS,
    K_GLASSES_SMALLER, K_GLASSES_BIGGER, K_GLASSES_NEARER, K_GLASSES_FARTHER,
    // From any window: the ids are the FIFO's commands.
    K_ARRANGE, K_ADD_WINDOW, K_CLOSE, K_RECENTER, K_CALIBRATE, K_GRID, K_QUIT, K_DIMMER, K_BRIGHTER,
    K_FILTER, K_6DOF, K_PREDICT_DOWN, K_PREDICT_UP, K_STABILIZER, K_CATCH_DOWN, K_CATCH_UP, K_PACING, K_HEADLOCK,
    K_LENS, K_LENS_DOWN, K_LENS_UP, K_PLANE,
    K_COUNT
} Action;

/** The action's id: its name in the keys file, and a global one's command. */
const char *keys_id(Action a);
int keys_global(Action a);
/** Held, not pressed: it works while its key or button is down (moving everything). */
int keys_held(Action a);

/** The user's keys from [path] over the defaults; [runtime] is where keys_export writes for desk.py. */
void keys_init(const char *path, const char *runtime);
const Binding *keys_get(Action a);
const Binding *keys_default(Action a);
int keys_is_default(Action a);
/** [a] to [b], kept on disk. 0, or -1 with [why] said if [b] can't be [a]'s. Another action that had
 * [b] loses it; [lost] says which (K_COUNT if none). */
int keys_set(Action a, const Binding *b, Action *lost, char *why, int why_size);
void keys_reset(Action a, Action *lost);
void keys_reset_all(void);

/** A key, button or wheel event as a binding (modifiers from the event or SDL's state). */
int keys_from_event(const SDL_Event *e, Binding *out);
/** The action [b] sets off among the desk's or the global ones, K_COUNT if none. */
Action keys_match(const Binding *b, int global);
/** For the eye: "Ctrl + Wheel ↑", "Alt + Q", "—". */
void keys_text(const Binding *b, char *out, int size);

/** The global keys as Hyprland names them, one per line (command, modifiers, key), into the runtime
 * file desk.py binds from; written at start and on every change. */
void keys_export(void);
