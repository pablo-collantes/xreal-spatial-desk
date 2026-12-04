// The desk's keys (keys.h). In the keys file each line is an action's id and what sets it off:
// modifiers (Ctrl+, Alt+, Shift+, Super+) before a key as SDL names it ("Q", "Left", "["), a mouse
// button (MouseLeft, MouseMiddle, MouseRight, MouseBack, MouseForward), WheelUp or WheelDown; or
// none. Only the bindings changed from the defaults are written.
#define _GNU_SOURCE
#include "keys.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

typedef struct {
    const char *id;
    int global, held;
    Binding def;
} Spec;

#define KEY(m, k) {m, TRIG_KEY, k}
#define BUTTON(m, b) {m, TRIG_BUTTON, b}
#define WHEEL(m, up) {m, (up) ? TRIG_WHEEL_UP : TRIG_WHEEL_DOWN, 0}
#define AS (MOD_ALT | MOD_SHIFT)

static const Spec SPECS[K_COUNT] = {
    [K_NEARER] = {"nearer", 0, 0, WHEEL(MOD_SHIFT, 1)},
    [K_FARTHER] = {"farther", 0, 0, WHEEL(MOD_SHIFT, 0)},
    [K_ZOOM_IN] = {"zoom-in", 0, 0, WHEEL(0, 1)},
    [K_ZOOM_OUT] = {"zoom-out", 0, 0, WHEEL(0, 0)},
    [K_ZOOM_RESET] = {"zoom-reset", 0, 0, BUTTON(0, SDL_BUTTON_MIDDLE)},
    [K_TURN_LEFT] = {"turn-left", 0, 0, KEY(0, SDLK_LEFT)},
    [K_TURN_RIGHT] = {"turn-right", 0, 0, KEY(0, SDLK_RIGHT)},
    [K_TILT_UP] = {"tilt-up", 0, 0, KEY(0, SDLK_UP)},
    [K_TILT_DOWN] = {"tilt-down", 0, 0, KEY(0, SDLK_DOWN)},
    [K_ROLL_LEFT] = {"roll-left", 0, 0, KEY(0, SDLK_Q)},
    [K_ROLL_RIGHT] = {"roll-right", 0, 0, KEY(0, SDLK_E)},
    [K_SQUARE] = {"square", 0, 0, KEY(0, SDLK_0)},
    [K_CURVE] = {"curve", 0, 0, KEY(0, SDLK_C)},
    [K_TAKE_OUT] = {"take-out", 0, 0, KEY(0, SDLK_DELETE)},
    [K_ADD_MONITOR] = {"add-monitor", 0, 0, KEY(0, SDLK_M)},
    [K_ADD_LAST_WINDOW] = {"add-last-window", 0, 0, KEY(0, SDLK_W)},
    [K_MOVE_ALL] = {"move-all", 0, 1, BUTTON(MOD_CTRL, SDL_BUTTON_LEFT)},
    [K_CENTER_ALL] = {"center-all", 0, 0, KEY(0, SDLK_A)},
    [K_LAYOUTS] = {"layouts", 0, 0, KEY(0, SDLK_L)},
    [K_KEYS] = {"keys", 0, 0, KEY(0, SDLK_K)},
    [K_ADD_EMPTY] = {"add-empty", 0, 0, KEY(MOD_ALT, SDLK_A)},
    [K_ADD_VIRTUAL] = {"add-virtual", 0, 0, KEY(MOD_ALT, SDLK_M)},
    [K_SETTINGS] = {"settings", 0, 0, KEY(0, SDLK_S)},
    [K_GLASSES_SMALLER] = {"glasses-smaller", 0, 0, WHEEL(MOD_CTRL, 0)},
    [K_GLASSES_BIGGER] = {"glasses-bigger", 0, 0, WHEEL(MOD_CTRL, 1)},
    [K_GLASSES_NEARER] = {"glasses-nearer", 0, 0, WHEEL(MOD_CTRL | MOD_SHIFT, 0)},
    [K_GLASSES_FARTHER] = {"glasses-farther", 0, 0, WHEEL(MOD_CTRL | MOD_SHIFT, 1)},
    [K_ARRANGE] = {"arrange", 1, 0, KEY(MOD_ALT, SDLK_Q)},
    [K_ADD_WINDOW] = {"add-window", 1, 0, KEY(AS, SDLK_W)},
    [K_CLOSE] = {"close", 1, 0, KEY(MOD_ALT, SDLK_W)},
    [K_RECENTER] = {"recenter", 1, 0, KEY(AS, SDLK_R)},
    [K_CALIBRATE] = {"calibrate", 1, 0, KEY(AS, SDLK_C)},
    [K_GRID] = {"grid", 1, 0, KEY(AS, SDLK_G)},
    [K_QUIT] = {"quit", 1, 0, KEY(AS, SDLK_X)},
    [K_DIMMER] = {"brightness-", 1, 0, KEY(AS, SDLK_MINUS)},
    [K_BRIGHTER] = {"brightness+", 1, 0, KEY(AS, SDLK_EQUALS)},
    [K_FILTER] = {"filter", 1, 0, KEY(AS, SDLK_F)},
    [K_6DOF] = {"6dof", 1, 0, KEY(AS, SDLK_6)},
    [K_PREDICT_DOWN] = {"predict-", 1, 0, KEY(AS, SDLK_LEFTBRACKET)},
    [K_PREDICT_UP] = {"predict+", 1, 0, KEY(AS, SDLK_RIGHTBRACKET)},
    [K_STABILIZER] = {"stabilizer", 1, 0, KEY(AS, SDLK_S)},
    [K_CATCH_DOWN] = {"catch-", 1, 0, KEY(AS, SDLK_SEMICOLON)},
    [K_CATCH_UP] = {"catch+", 1, 0, KEY(AS, SDLK_APOSTROPHE)},
    [K_PACING] = {"pacing", 1, 0, KEY(AS, SDLK_V)},
    [K_HEADLOCK] = {"headlock", 1, 0, KEY(AS, SDLK_H)},
    [K_LENS] = {"lens", 1, 0, KEY(AS, SDLK_L)},
    [K_LENS_DOWN] = {"lens-", 1, 0, KEY(AS, SDLK_COMMA)},
    [K_LENS_UP] = {"lens+", 1, 0, KEY(AS, SDLK_PERIOD)},
    [K_PLANE] = {"plane", 1, 0, KEY(AS, SDLK_D)},
};

static Binding now[K_COUNT];
static char file_path[512], runtime_path[512];

const char *keys_id(Action a) { return SPECS[a].id; }
int keys_global(Action a) { return SPECS[a].global; }
int keys_held(Action a) { return SPECS[a].held; }
const Binding *keys_get(Action a) { return &now[a]; }
const Binding *keys_default(Action a) { return &SPECS[a].def; }

static int same(const Binding *a, const Binding *b) {
    return a->trigger == b->trigger && a->mods == b->mods && (a->trigger != TRIG_KEY && a->trigger != TRIG_BUTTON ? 1 : a->code == b->code);
}

int keys_is_default(Action a) { return same(&now[a], &SPECS[a].def) || (now[a].trigger == TRIG_NONE && SPECS[a].def.trigger == TRIG_NONE); }

static const char *BUTTONS[] = {NULL, "MouseLeft", "MouseMiddle", "MouseRight", "MouseBack", "MouseForward"};

/** As the keys file has it. */
static void file_text(const Binding *b, char *out, int size) {
    int n = 0;
    out[0] = 0;
    if (b->trigger == TRIG_NONE) {
        snprintf(out, (size_t)size, "none");
        return;
    }
    const char *mod[] = {"Ctrl+", "Alt+", "Shift+", "Super+"};
    for (int i = 0; i < 4; i++)
        if (b->mods & (1 << i)) n += snprintf(out + n, (size_t)(size - n), "%s", mod[i]);
    if (b->trigger == TRIG_KEY) snprintf(out + n, (size_t)(size - n), "%s", SDL_GetKeyName((SDL_Keycode)b->code));
    else if (b->trigger == TRIG_BUTTON) snprintf(out + n, (size_t)(size - n), "%s", b->code >= 1 && b->code <= 5 ? BUTTONS[b->code] : "MouseLeft");
    else snprintf(out + n, (size_t)(size - n), "%s", b->trigger == TRIG_WHEEL_UP ? "WheelUp" : "WheelDown");
}

static int parse(const char *s, Binding *b) {
    memset(b, 0, sizeof *b);
    const struct { const char *name; int mod; } MODS[] = {{"Ctrl+", MOD_CTRL}, {"Alt+", MOD_ALT}, {"Shift+", MOD_SHIFT}, {"Super+", MOD_SUPER}};
    for (int again = 1; again;) {
        again = 0;
        for (int i = 0; i < 4; i++)
            if (!strncasecmp(s, MODS[i].name, strlen(MODS[i].name)) && s[strlen(MODS[i].name)]) {
                b->mods |= MODS[i].mod, s += strlen(MODS[i].name), again = 1;
            }
    }
    if (!strcasecmp(s, "none")) return b->mods == 0;
    if (!strcasecmp(s, "WheelUp") || !strcasecmp(s, "WheelDown")) {
        b->trigger = tolower((unsigned char)s[5]) == 'u' ? TRIG_WHEEL_UP : TRIG_WHEEL_DOWN;
        return 1;
    }
    for (int i = 1; i <= 5; i++)
        if (!strcasecmp(s, BUTTONS[i])) {
            b->trigger = TRIG_BUTTON, b->code = i;
            return 1;
        }
    SDL_Keycode k = SDL_GetKeyFromName(s);
    if (k == SDLK_UNKNOWN) return 0;
    b->trigger = TRIG_KEY, b->code = (int)k;
    return 1;
}

/** The X keysym name Hyprland binds [code] by, or NULL. */
static const char *xkb_name(int code) {
    static char one[2];
    if ((code >= 'a' && code <= 'z') || (code >= '0' && code <= '9')) {
        one[0] = (char)(code >= 'a' ? code - 32 : code), one[1] = 0;
        return one;
    }
    static const struct { int code; const char *name; } NAMES[] = {
        {SDLK_LEFTBRACKET, "bracketleft"}, {SDLK_RIGHTBRACKET, "bracketright"}, {SDLK_SEMICOLON, "semicolon"},
        {SDLK_APOSTROPHE, "apostrophe"}, {SDLK_COMMA, "comma"}, {SDLK_PERIOD, "period"}, {SDLK_SLASH, "slash"},
        {SDLK_BACKSLASH, "backslash"}, {SDLK_MINUS, "minus"}, {SDLK_EQUALS, "equal"}, {SDLK_GRAVE, "grave"},
        {SDLK_SPACE, "space"}, {SDLK_RETURN, "Return"}, {SDLK_TAB, "Tab"}, {SDLK_BACKSPACE, "BackSpace"},
        {SDLK_DELETE, "Delete"}, {SDLK_INSERT, "Insert"}, {SDLK_HOME, "Home"}, {SDLK_END, "End"},
        {SDLK_PAGEUP, "Prior"}, {SDLK_PAGEDOWN, "Next"}, {SDLK_LEFT, "Left"}, {SDLK_RIGHT, "Right"},
        {SDLK_UP, "Up"}, {SDLK_DOWN, "Down"}, {SDLK_F1, "F1"}, {SDLK_F2, "F2"}, {SDLK_F3, "F3"}, {SDLK_F4, "F4"},
        {SDLK_F5, "F5"}, {SDLK_F6, "F6"}, {SDLK_F7, "F7"}, {SDLK_F8, "F8"}, {SDLK_F9, "F9"}, {SDLK_F10, "F10"},
        {SDLK_F11, "F11"}, {SDLK_F12, "F12"},
    };
    for (size_t i = 0; i < sizeof NAMES / sizeof *NAMES; i++)
        if (NAMES[i].code == code) return NAMES[i].name;
    return NULL;
}

static void mkdirs(const char *path) {
    char dir[512];
    snprintf(dir, sizeof dir, "%s", path);
    for (char *p = dir + 1; *p; p++)
        if (*p == '/') {
            *p = 0;
            mkdir(dir, 0755);
            *p = '/';
        }
}

static void save(void) {
    if (!file_path[0]) return;
    mkdirs(file_path);
    char tmp[600];
    snprintf(tmp, sizeof tmp, "%s.tmp", file_path);
    FILE *f = fopen(tmp, "w");
    if (!f) {
        printf("keys: can't write %s: %s\n", tmp, strerror(errno));
        return;
    }
    fprintf(f, "# xdesk's keys changed from the defaults (the keys panel, K while arranging, writes this).\n"
               "# An action, then Ctrl+ Alt+ Shift+ Super+ and a key as SDL names it, MouseMiddle, MouseBack,\n"
               "# MouseForward, MouseLeft (with a modifier), WheelUp, WheelDown; or none.\n");
    for (int a = 0; a < K_COUNT; a++) {
        if (keys_is_default((Action)a)) continue;
        char t[96];
        file_text(&now[a], t, sizeof t);
        fprintf(f, "%s %s\n", SPECS[a].id, t);
    }
    fclose(f);
    rename(tmp, file_path);
}

void keys_export(void) {
    if (!runtime_path[0]) return;
    char tmp[600];
    snprintf(tmp, sizeof tmp, "%s.tmp", runtime_path);
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    for (int a = 0; a < K_COUNT; a++) {
        const Binding *b = &now[a];
        const char *key = b->trigger == TRIG_KEY ? xkb_name(b->code) : NULL;
        if (!SPECS[a].global || !key) continue;
        char mods[48] = "";
        const char *name[] = {"CTRL", "ALT", "SHIFT", "SUPER"};
        for (int i = 0; i < 4; i++)
            if (b->mods & (1 << i)) snprintf(mods + strlen(mods), sizeof mods - strlen(mods), "%s%s", mods[0] ? " + " : "", name[i]);
        fprintf(f, "%s\t%s\t%s\n", SPECS[a].id, mods, key);
    }
    fclose(f);
    rename(tmp, runtime_path);
}

void keys_init(const char *path, const char *runtime) {
    for (int a = 0; a < K_COUNT; a++) now[a] = SPECS[a].def;
    snprintf(file_path, sizeof file_path, "%s", path ? path : "");
    snprintf(runtime_path, sizeof runtime_path, "%s", runtime ? runtime : "");
    FILE *f = path ? fopen(path, "r") : NULL;
    if (f) {
        char line[256];
        int n = 0;
        while (fgets(line, sizeof line, f)) {
            line[strcspn(line, "\r\n")] = 0;
            char id[48];
            int at;
            if (line[0] == '#' || sscanf(line, "%47s %n", id, &at) < 1) continue;
            int a = 0;
            while (a < K_COUNT && strcmp(SPECS[a].id, id)) a++;
            Binding b;
            if (a == K_COUNT || !parse(line + at, &b)) {
                printf("keys: line not understood: %s\n", line);
                continue;
            }
            now[a] = b, n++;
        }
        fclose(f);
        printf("keys: %d of your own from %s\n", n, path);
    }
    keys_export();
}

int keys_set(Action a, const Binding *b, Action *lost, char *why, int size) {
    *lost = K_COUNT;
    why[0] = 0;
    char t[96];
    if (b->trigger == TRIG_KEY && b->code == SDLK_ESCAPE) {
        snprintf(why, (size_t)size, "Esc is kept for going back");
        return -1;
    }
    if (b->trigger == TRIG_KEY && b->code == SDLK_Q && b->mods == MOD_CTRL) {
        snprintf(why, (size_t)size, "Ctrl+Q quits xdesk");
        return -1;
    }
    if (b->trigger == TRIG_BUTTON && !b->mods && (b->code == SDL_BUTTON_LEFT || b->code == SDL_BUTTON_RIGHT)) {
        snprintf(why, (size_t)size, "The left and right buttons alone drag and open the menu: add Ctrl, Alt or Shift");
        return -1;
    }
    if (SPECS[a].global && b->trigger != TRIG_NONE) {
        if (b->trigger != TRIG_KEY || !(b->mods & (MOD_CTRL | MOD_ALT | MOD_SUPER))) {
            snprintf(why, (size_t)size, "From any window it takes a key with Alt, Ctrl or Super");
            return -1;
        }
        if (!xkb_name(b->code)) {
            snprintf(why, (size_t)size, "Hyprland can't be given that key: a letter, digit, F key, arrow or punctuation");
            return -1;
        }
    }
    if (SPECS[a].held && (b->trigger == TRIG_WHEEL_UP || b->trigger == TRIG_WHEEL_DOWN)) {
        snprintf(why, (size_t)size, "This one is held: a key or a mouse button, not the wheel");
        return -1;
    }
    Action other = K_COUNT;
    for (int k = 0; k < K_COUNT && b->trigger != TRIG_NONE; k++)
        if (k != (int)a && same(&now[k], b)) other = (Action)k;
    if (other == K_KEYS || other == K_ARRANGE) {
        keys_text(b, t, sizeof t);
        snprintf(why, (size_t)size, "%s %s: give that another first", t, other == K_KEYS ? "opens this panel" : "arranges the space");
        return -1;
    }
    int exported = SPECS[a].global;
    if (other != K_COUNT) {
        now[other].trigger = TRIG_NONE, now[other].mods = 0, now[other].code = 0;
        exported |= SPECS[other].global;
        *lost = other;
    }
    now[a] = *b;
    save();
    if (exported) keys_export();
    return 0;
}

void keys_reset(Action a, Action *lost) {
    char why[160];
    if (keys_set(a, &SPECS[a].def, lost, why, sizeof why) != 0) printf("keys: %s back to its default: %s\n", SPECS[a].id, why);
}

void keys_reset_all(void) {
    for (int a = 0; a < K_COUNT; a++) now[a] = SPECS[a].def;
    save();
    keys_export();
}

static int mods_of(SDL_Keymod m) {
    return (m & SDL_KMOD_CTRL ? MOD_CTRL : 0) | (m & SDL_KMOD_ALT ? MOD_ALT : 0) | (m & SDL_KMOD_SHIFT ? MOD_SHIFT : 0) |
           (m & SDL_KMOD_GUI ? MOD_SUPER : 0);
}

int keys_from_event(const SDL_Event *e, Binding *out) {
    memset(out, 0, sizeof *out);
    switch (e->type) {
    case SDL_EVENT_KEY_DOWN: {
        // As without modifiers: Shift+[ is still [, a Shift away.
        SDL_Keycode k = SDL_GetKeyFromScancode(e->key.scancode, SDL_KMOD_NONE, false);
        if (k == SDLK_UNKNOWN) k = e->key.key;
        if (k == SDLK_LCTRL || k == SDLK_RCTRL || k == SDLK_LSHIFT || k == SDLK_RSHIFT || k == SDLK_LALT || k == SDLK_RALT ||
            k == SDLK_LGUI || k == SDLK_RGUI || k == SDLK_CAPSLOCK || k == SDLK_MODE || k == SDLK_UNKNOWN)
            return 0;
        out->trigger = TRIG_KEY, out->code = (int)k, out->mods = mods_of(e->key.mod);
        return 1;
    }
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        out->trigger = TRIG_BUTTON, out->code = e->button.button, out->mods = mods_of(SDL_GetModState());
        return 1;
    case SDL_EVENT_MOUSE_WHEEL: {
        float n = e->wheel.y != 0 ? e->wheel.y : e->wheel.x; // Shift turns some wheels sideways
        if (e->wheel.direction == SDL_MOUSEWHEEL_FLIPPED) n = -n;
        if (n == 0) return 0;
        out->trigger = n > 0 ? TRIG_WHEEL_UP : TRIG_WHEEL_DOWN, out->mods = mods_of(SDL_GetModState());
        return 1;
    }
    }
    return 0;
}

Action keys_match(const Binding *b, int global) {
    for (int a = 0; a < K_COUNT; a++)
        if (SPECS[a].global == global && now[a].trigger != TRIG_NONE && same(&now[a], b)) return (Action)a;
    return K_COUNT;
}

void keys_text(const Binding *b, char *out, int size) {
    if (b->trigger == TRIG_NONE) {
        snprintf(out, (size_t)size, "—");
        return;
    }
    int n = 0;
    const char *mod[] = {"Ctrl", "Alt", "Shift", "Super"};
    for (int i = 0; i < 4; i++)
        if (b->mods & (1 << i)) n += snprintf(out + n, (size_t)(size - n), "%s + ", mod[i]);
    const char *t = NULL;
    if (b->trigger == TRIG_WHEEL_UP) t = "Wheel ↑";
    else if (b->trigger == TRIG_WHEEL_DOWN) t = "Wheel ↓";
    else if (b->trigger == TRIG_BUTTON) {
        static const char *NAMES[] = {"Button", "Left click", "Middle click", "Right click", "Back button", "Forward button"};
        t = NAMES[b->code >= 1 && b->code <= 5 ? b->code : 0];
    } else {
        switch (b->code) {
        case SDLK_LEFT: t = "←"; break;
        case SDLK_RIGHT: t = "→"; break;
        case SDLK_UP: t = "↑"; break;
        case SDLK_DOWN: t = "↓"; break;
        case SDLK_DELETE: t = "Del"; break;
        case SDLK_RETURN: t = "Enter"; break;
        default: t = SDL_GetKeyName((SDL_Keycode)b->code);
        }
    }
    snprintf(out + n, (size_t)(size - n), "%s", t && t[0] ? t : "?");
}
