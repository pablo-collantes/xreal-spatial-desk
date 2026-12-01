// The spatial desk: the part of xdesk that isn't head tracking. Monitors and windows float around
// the viewer, each mirrored from Hyprland. A window in the space gets a display of its own (see
// displays.c): it leaves the monitors, keeps its own shape, size and scale, and is used where it
// floats. The mouse works two ways:
//
//   use (always, but while arranging): the real cursor is on a real monitor or a window's display
//          and works as it always does; the item shows it. At an item's edge it goes on to the
//          next item that way, across the gap between them, or onto whatever nearer item is drawn
//          over where it is. Nothing to click to get in or out.
//   arrange (Alt+L, again or Esc to go back): the cursor is xdesk's own and lives in the world (the
//          real one is locked under xdesk's window on the glasses' output). Drag an item to move it,
//          drag a corner to size it (and a side, once its shape is free), Shift+wheel to bring it
//          closer or push it away, the wheel to zoom the view, Ctrl+wheel for the glasses' picture
//          size, Ctrl+Shift+wheel for their distance. Right click: an item's shape, scale, curve.
//          C curves or flattens, Del takes an item out, M adds a monitor, W the window used last.
//          The arrows turn and tilt the item under the cursor, Q and E roll it (Shift: a degree at
//          a time), 0 squares it to the viewer again. Double click: back to use, there.
//          In host render the wheel zooms the space instead (see scale_space).
//
// Every item sits on a sphere around the head, facing it: a direction (yaw right of ahead, pitch
// above the horizon, degrees), a distance and a width (metres, along the curve if it's curved:
// then it bends around the eye, every column as far away), then turned, tilted and rolled about its
// own centre, if it has been (degrees from facing the viewer). The glasses show one picture to both
// eyes, so a nearer item doesn't look nearer to the eyes, only bigger. The layout is kept in
// <state>/layout, with the glasses' picture size and distance for the desk, and each window's
// shape and scale: the next run puts the windows it finds back where they were.
#define _GNU_SOURCE
#include "app.h"

#include <GLES3/gl3.h>
#include <glib.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "capture.h"
#include "displays.h"
#include "glasses.h"
#include "hypr.h"
#include "text.h"

#define MAX_ITEMS 16
#define MIN_DISTANCE 0.3f
#define MAX_DISTANCE 10.0f
#define DEFAULT_DISTANCE 1.0f
#define MIN_DEGREES 8.0f      // an item's width at its distance
#define MAX_DEGREES 160.0f
#define MAX_PITCH 80.0f
#define CORNER_DEGREES 2.2f   // how near a corner (or a free item's side) the cursor grabs it
#define DRAG_PIXELS 5.0f      // moved further than this between press and release: a drag, not a click
#define DOUBLE_CLICK_NS 400000000ull
#define ZOOM_MIN 0.4f
#define ZOOM_MAX 4.0f
#define ZOOM_STEP 1.1f
#define NEAR_STEP 1.08f       // Shift+wheel, per notch
#define SIZE_STEP 0.05f       // Ctrl+wheel: the glasses' size factor, per notch
#define GLASSES_STEP 0.5f     // Ctrl+Shift+wheel: the glasses' distance, metres per notch
#define MISSING_NS 3000000000ull
#define RESTORE_NS 15000000000ull // after the start, windows from the layout are looked for this long
#define LAYOUT_POLL_NS 250000000ull
#define CURSOR_POLL_US 8000
#define WARP_DELAY_NS 20000000ull
#define WARP_GRACE_NS 300000000ull
#define FOCUS_CHECK_NS 200000000ull
#define MISMATCH_NS 1500000000ull
#define TOAST_NS 3000000000ull
#define CROSS_DEGREES 0.3f    // how far past an edge the cursor comes out on the next item
#define SIDEWAYS_DEGREES 20.0f // the next item may be this far off to the side of the way it went
#define DISPLAY_GAP 1000      // layout pixels between displays, so the cursor can't step from one to the next
#define DISPLAY_W 1920        // a new window's display: 16:10
#define DISPLAY_H 1200
#define PIXEL_STEP 30         // display sizes are kept to these, so 0.75, 1.25, 1.5 and 2 divide them
#define CURVE_STEPS 48
#define TURN_STEP 5.0f        // arrows, Q and E: degrees per press (1 with Shift)
#define MAX_TURN 75.0f        // turned or tilted further, it would be seen nearly edge on
#define DEG 57.29578f

static const float ACCENT[4] = {79 / 255.0f, 195 / 255.0f, 247 / 255.0f, 1};
static const float SCALES[] = {0.75f, 1, 1.25f, 1.5f, 2};

static uint64_t now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

// ---- vectors: world x right, y up, z behind, so ahead is -z ----

static float dot3(const float *a, const float *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
static void norm3(float *a) {
    float n = sqrtf(dot3(a, a));
    if (n > 1e-9f) a[0] /= n, a[1] /= n, a[2] /= n;
}
static void cross3(const float *a, const float *b, float *o) {
    float x = a[1] * b[2] - a[2] * b[1], y = a[2] * b[0] - a[0] * b[2], z = a[0] * b[1] - a[1] * b[0];
    o[0] = x, o[1] = y, o[2] = z;
}
// Pitches are the desk's, which sits [home] degrees from level: where the displays point, against the
// horizon, while the head is held as when xdesk learned its axes (app_home_pitch). The world is level;
// only the heights move with it, so the layout stays where it was arranged.
static float home;
static void direction(float yaw, float pitch, float *out) {
    float y = yaw / DEG, p = fmaxf(-89.9f, fminf(89.9f, pitch + home)) / DEG;
    out[0] = cosf(p) * sinf(y), out[1] = sinf(p), out[2] = -cosf(p) * cosf(y);
}
static float yaw_of(const float *d) { return atan2f(d[0], -d[2]) * DEG; }
static float pitch_of(const float *d) { return asinf(fmaxf(-1, fminf(1, d[1]))) * DEG - home; }
static float wrap(float yaw) {
    yaw = fmodf(yaw, 360);
    return yaw > 180 ? yaw - 360 : yaw < -180 ? yaw + 360 : yaw;
}
static float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }
static int round_to(float v, int step) { return (int)fmaxf((float)step, roundf(v / (float)step) * (float)step); }

// ---- the layout ----

enum { OUTPUT, WINDOW };

typedef struct {
    int kind;
    char key[64];          // the output's name, or the window's stable ID
    char cls[64];          // a window's class: finds it again when its ID is gone (another session)
    char title[64];        // and its title then, to choose among windows of one class
    float yaw, pitch;      // its centre, degrees
    float width, distance; // metres; along the curve if curved
    float turn, tilt, roll; // degrees, about its centre: from facing the viewer
    int curved;
    int dormant;           // a window from the layout not found (yet): kept, not shown
    // A window's own display (displays.c).
    int px_w, px_h;        // its pixels
    float scale;           // asked of Hyprland
    int free_shape;        // its corners and sides change its shape (and pixels), not only its size
    char disp[16];         // XDESK-n, "" while it has none
    int disp_state;        // DISPLAY_*, as last seen
    int home_ws;           // where its window goes back to, 0 for the first monitor's
    int sent_x, sent_y, sent_w, sent_h;
    float sent_scale;
    uint64_t mismatch_since, opened_at;
    int jump_in;           // the cursor onto it once it's open
    // Live.
    Capture *cap;
    GLuint tex;
    int tex_w, tex_h, bgr;
    int x, y, w, h;        // where Hyprland has it (layout pixels)
    int bar;               // the height of the bar along its top (its sides don't cross there)
    int present, reachable; // Hyprland has it; the cursor can be put on it
    char address[24];
    char name[128];        // the monitor's model, or the window's title
    uint64_t missing_since;
    float shape;           // width over height while a drag changes it, else 0
} Item;

static Item items[MAX_ITEMS];
static int item_count;
static char layout_path[512], mirror_name[64] = "HDMI-A-1";
static float saved_size, saved_distance; // the glasses' size and distance for the desk, 0 if none yet
static float space_zoom = 1;             // host render: how far the space has been zoomed (scale_space)
static int glasses_applied, dirty;
static uint64_t dirty_at, started_at;

static float aspect_of(const Item *it) {
    if (it->shape > 0) return it->shape;
    if (it->kind == WINDOW && it->px_w > 0 && it->px_h > 0) return (float)it->px_w / (float)it->px_h;
    if (it->tex_w > 0 && it->tex_h > 0) return (float)it->tex_w / (float)it->tex_h;
    if (it->w > 0 && it->h > 0) return (float)it->w / (float)it->h;
    return 16.0f / 9.0f;
}

/** An item in the world: its centre, its right, up and facing (unit; the facing points away from the
 * viewer), half its width and height, and the curve's radius (metres). */
typedef struct {
    float c[3], r[3], u[3], n[3];
    float hw, hh, distance;
    int curved;
} Surface;

/** [a] and [b] turned by [degrees] in their plane, [a] toward [b]. */
static void turn_pair(float *a, float *b, float degrees) {
    float cs = cosf(degrees / DEG), sn = sinf(degrees / DEG);
    for (int i = 0; i < 3; i++) {
        float x = a[i], y = b[i];
        a[i] = cs * x + sn * y, b[i] = cs * y - sn * x;
    }
}

static void surface_of(const Item *it, Surface *s) {
    direction(it->yaw, it->pitch, s->n);
    for (int i = 0; i < 3; i++) s->c[i] = s->n[i] * it->distance;
    s->r[0] = cosf(it->yaw / DEG), s->r[1] = 0, s->r[2] = sinf(it->yaw / DEG);
    cross3(s->r, s->n, s->u);
    // About its centre: turned on its up (+: its right edge away), then tilted on its right (+: its
    // top away), then rolled on its facing (+: clockwise as seen).
    if (it->turn != 0) turn_pair(s->r, s->n, it->turn);
    if (it->tilt != 0) turn_pair(s->u, s->n, it->tilt);
    if (it->roll != 0) turn_pair(s->u, s->r, it->roll);
    s->hw = it->width / 2, s->hh = s->hw / aspect_of(it), s->distance = it->distance, s->curved = it->curved;
}

/** The world point [x] across (along the curve, if curved) and [y] up from the centre, metres; and
 * the surface's right there (the curve's tangent). */
static void surface_point(const Surface *s, float x, float y, float *p, float *right) {
    float th = s->curved ? x / s->distance : 0, cs = cosf(th), sn = sinf(th);
    float across = s->curved ? s->distance * sn : x, nearer = s->curved ? s->distance * (1 - cs) : 0;
    for (int i = 0; i < 3; i++) {
        p[i] = s->c[i] + across * s->r[i] + y * s->u[i] - nearer * s->n[i];
        if (right) right[i] = cs * s->r[i] - sn * s->n[i];
    }
}

/** Where ray [d] (unit, from the middle of the head) meets the surface: metres across (along the
 * curve) and up from its centre, and how far along the ray. */
static int surface_hit(const Surface *s, const float *d, float *x, float *y, float *t) {
    float dr = dot3(d, s->r), du = dot3(d, s->u), dn = dot3(d, s->n), along;
    if (!s->curved) {
        float cn = dot3(s->c, s->n);
        if (dn < 1e-3f || cn <= 0) return 0;
        along = cn / dn;
        float q[3] = {d[0] * along - s->c[0], d[1] * along - s->c[1], d[2] * along - s->c[2]};
        *x = dot3(q, s->r), *y = dot3(q, s->u);
    } else {
        // A cylinder about the item's up through o, the middle of the head while the item faces it.
        // The ray meets it twice at most: of the hits ahead, the nearer on the item, else the one
        // nearer the item's middle.
        float o[3], R = s->distance, best = 1e9f, th = 0;
        int on_it = 0;
        for (int i = 0; i < 3; i++) o[i] = s->c[i] - R * s->n[i];
        float orr = -dot3(o, s->r), ou = -dot3(o, s->u), on = -dot3(o, s->n);
        float a = dr * dr + dn * dn, b = 2 * (orr * dr + on * dn), k = orr * orr + on * on - R * R, disc = b * b - 4 * a * k;
        if (a < 1e-6f || disc < 0) return 0;
        along = -1;
        for (int sign = -1; sign <= 1; sign += 2) {
            float ti = (-b + (float)sign * sqrtf(disc)) / (2 * a), thi = atan2f(orr + ti * dr, on + ti * dn);
            if (ti <= 0) continue;
            int inside = fabsf(thi * R) <= s->hw && fabsf(ou + ti * du) <= s->hh;
            if (inside > on_it || (inside == on_it && (inside ? ti < along : fabsf(thi) < best)))
                on_it = inside, best = fabsf(thi), along = ti, th = thi;
        }
        if (along < 0 || best > 3.0f) return 0;
        *x = th * R, *y = ou + along * du;
    }
    if (t) *t = along;
    return 1;
}

/** Where ray [d] (unit) meets the item's plane, or its curve: fractions across and down, how far. */
static int hit_item(const Item *it, const float *d, float *u, float *v, float *t) {
    Surface s;
    float x, y;
    surface_of(it, &s);
    if (!surface_hit(&s, d, &x, &y, t)) return 0;
    *u = x / (2 * s.hw) + 0.5f, *v = 0.5f - y / (2 * s.hh);
    return 1;
}

/** The world point at fractions [u], [v] of the item, and its right there (the curve's tangent). */
static void point_at(const Item *it, float u, float v, float *p, float *right) {
    Surface s;
    surface_of(it, &s);
    surface_point(&s, (u - 0.5f) * 2 * s.hw, -(v - 0.5f) * 2 * s.hh, p, right);
}
static void point_on(const Item *it, float u, float v, float *p) { point_at(it, u, v, p, NULL); }

/** Its width as an angle at the eye, radians; and the width that makes an angle, at a distance. */
static float angle_wide(const Item *it) {
    return it->curved ? it->width / it->distance : 2 * atanf(it->width / 2 / it->distance);
}
static float width_for(int curved, float radians, float distance) {
    return curved ? radians * distance : 2 * distance * tanf(radians / 2);
}
static float degrees_wide(const Item *it) { return angle_wide(it) * DEG; }
static float degrees_tall(const Item *it) { return 2 * atanf(it->width / 2 / aspect_of(it) / it->distance) * DEG; }

static void touch(void) {
    if (!dirty) dirty_at = now_ns();
    dirty = 1;
}

static void sanitize(char *s) {
    for (; *s; s++)
        if (*s == ' ' || *s == '\t' || *s == '\n') *s = '_';
}

static void save_layout(void) {
    char tmp[600];
    snprintf(tmp, sizeof tmp, "%s.tmp", layout_path);
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    fprintf(f, "# xdesk layout (degrees, metres). output: name yaw pitch width distance curved turn tilt roll\n"
               "# window: stableID class title yaw pitch width distance curved pixels-wide pixels-high scale free-shape turn tilt roll\n");
    if (saved_size > 0) fprintf(f, "glasses %.3f %.2f\n", saved_size, saved_distance);
    if (space_zoom != 1) fprintf(f, "zoom %.4f\n", space_zoom);
    for (int i = 0; i < item_count; i++) {
        Item *it = &items[i];
        if (it->kind == OUTPUT) {
            fprintf(f, "output %s %.2f %.2f %.3f %.3f %d %.1f %.1f %.1f\n", it->key, it->yaw, it->pitch, it->width, it->distance, it->curved,
                    it->turn, it->tilt, it->roll);
        } else {
            fprintf(f, "window %s %s %s %.2f %.2f %.3f %.3f %d %d %d %.3g %d %.1f %.1f %.1f\n", it->key, it->cls[0] ? it->cls : "-",
                    it->title[0] ? it->title : "-", it->yaw, it->pitch, it->width, it->distance, it->curved, it->px_w, it->px_h,
                    it->scale, it->free_shape, it->turn, it->tilt, it->roll);
        }
    }
    fclose(f);
    rename(tmp, layout_path);
    dirty = 0;
}

static Item *add_item(int kind, const char *key, const char *cls) {
    if (item_count >= MAX_ITEMS) {
        app_toast("16 items is the most the space holds");
        return NULL;
    }
    Item *it = &items[item_count++];
    memset(it, 0, sizeof *it);
    it->kind = kind;
    snprintf(it->key, sizeof it->key, "%s", key);
    snprintf(it->cls, sizeof it->cls, "%s", cls ? cls : "");
    it->distance = DEFAULT_DISTANCE;
    it->width = width_for(0, 50 / DEG, DEFAULT_DISTANCE);
    it->px_w = DISPLAY_W, it->px_h = DISPLAY_H, it->scale = 1;
    // A monitor is mirrored from the start; a window once it has its display.
    if (kind == OUTPUT) it->cap = capture_output(key);
    return it;
}

static void forget_index(int i);
static void close_display(Item *it);

static void remove_item(int i) {
    Item *it = &items[i];
    close_display(it);
    if (it->cap) capture_stop(it->cap);
    if (it->tex) glDeleteTextures(1, &it->tex);
    memmove(&items[i], &items[i + 1], sizeof *items * (size_t)(item_count - i - 1));
    item_count--;
    forget_index(i);
    touch();
}

static void load_layout(void) {
    FILE *f = fopen(layout_path, "r");
    if (!f) {
        // The first run: the mirrored monitor ahead, 50 degrees wide, a little below the eyes.
        Item *it = add_item(OUTPUT, mirror_name, NULL);
        if (it) it->pitch = -4;
        return;
    }
    char line[512];
    while (fgets(line, sizeof line, f)) {
        char kind[16], key[64], cls[64], title[64];
        float yaw, pitch, width, distance, size, metres, scale = 1, turn = 0, tilt = 0, roll = 0, z;
        int curved = 0, pw = DISPLAY_W, ph = DISPLAY_H, free_shape = 0;
        if (sscanf(line, "glasses %f %f", &size, &metres) == 2) {
            saved_size = size, saved_distance = metres;
            continue;
        }
        if (sscanf(line, "zoom %f", &z) == 1) {
            space_zoom = clampf(z, ZOOM_MIN, ZOOM_MAX);
            continue;
        }
        int n = sscanf(line, "%15s %63s", kind, key);
        if (n < 2 || kind[0] == '#') continue;
        Item *it = NULL;
        if (!strcmp(kind, "output") &&
            sscanf(line, "%*s %*s %f %f %f %f %d %f %f %f", &yaw, &pitch, &width, &distance, &curved, &turn, &tilt, &roll) >= 4) {
            it = add_item(OUTPUT, key, NULL);
        } else if (!strcmp(kind, "window") && sscanf(line, "%*s %*s %63s %63s %f %f %f %f %d %d %d %f %d %f %f %f", cls, title, &yaw, &pitch,
                                                     &width, &distance, &curved, &pw, &ph, &scale, &free_shape, &turn, &tilt, &roll) >= 11) {
            it = add_item(WINDOW, key, strcmp(cls, "-") ? cls : NULL);
            if (it && strcmp(title, "-")) snprintf(it->title, sizeof it->title, "%s", title);
        } else if (!strcmp(kind, "window") && sscanf(line, "%*s %*s %63s %f %f %f %f", cls, &yaw, &pitch, &width, &distance) == 5) {
            it = add_item(WINDOW, key, strcmp(cls, "-") ? cls : NULL); // before windows had displays
        }
        if (!it) continue;
        it->yaw = wrap(yaw), it->pitch = clampf(pitch, -MAX_PITCH, MAX_PITCH);
        it->distance = clampf(distance, MIN_DISTANCE, MAX_DISTANCE), it->width = fmaxf(0.02f, width);
        it->turn = clampf(turn, -MAX_TURN, MAX_TURN), it->tilt = clampf(tilt, -MAX_TURN, MAX_TURN), it->roll = wrap(roll);
        it->curved = curved != 0;
        if (it->kind == WINDOW) {
            it->dormant = 1; // until its window is found
            it->px_w = round_to(clampf((float)pw, 320, 7680), PIXEL_STEP), it->px_h = round_to(clampf((float)ph, 240, 4320), PIXEL_STEP);
            it->scale = clampf(scale, 0.5f, 3), it->free_shape = free_shape != 0;
        }
    }
    fclose(f);
    printf("layout from %s: %d items\n", layout_path, item_count);
}

// ---- Hyprland: polled on a thread of its own; the cursor every 8 ms, the rest every 250 ms ----

static pthread_mutex_t hy_lock = PTHREAD_MUTEX_INITIALIZER;
static HyprMonitor hy_monitors[HYPR_MAX_MONITORS];
static HyprWindow hy_windows[HYPR_MAX_WINDOWS];
static int hy_monitor_count, hy_window_count, hy_layout_ok, hy_cursor_x, hy_cursor_y, hy_cursor_ok;
static uint64_t hy_layout_at;
// Asked of the thread: focus a window, then put the cursor somewhere.
static char want_focus[24];
static int want_warp, want_warp_x, want_warp_y;
static uint64_t want_warp_at;

static void *hypr_thread(void *arg) {
    (void)arg;
    static HyprMonitor mons[HYPR_MAX_MONITORS];
    static HyprWindow wins[HYPR_MAX_WINDOWS];
    uint64_t next_layout = 0;
    int hands_off = getenv("XDESK_TEST") != NULL; // offscreen tests: the real cursor is someone's
    for (;;) {
        pthread_mutex_lock(&hy_lock);
        char focus[24];
        memcpy(focus, want_focus, sizeof focus);
        want_focus[0] = 0;
        int warp = want_warp && now_ns() >= want_warp_at, wx = want_warp_x, wy = want_warp_y;
        if (warp) want_warp = 0;
        pthread_mutex_unlock(&hy_lock);
        if (focus[0] && !hands_off) hypr_focus_window(focus);
        if (warp && !hands_off) hypr_move_cursor(wx, wy);
        if (focus[0] || warp) next_layout = 0; // what that changed, at once
        int x, y, ok = hypr_cursor(&x, &y) == 0;
        int nm = -1, nw = -1;
        if (now_ns() >= next_layout) {
            nm = hypr_monitors(mons, HYPR_MAX_MONITORS);
            nw = hypr_windows(wins, HYPR_MAX_WINDOWS);
            next_layout = now_ns() + LAYOUT_POLL_NS;
        }
        pthread_mutex_lock(&hy_lock);
        if (ok) hy_cursor_x = x, hy_cursor_y = y;
        hy_cursor_ok = ok;
        if (nm >= 0 && nw >= 0) {
            memcpy(hy_monitors, mons, sizeof *mons * (size_t)nm), hy_monitor_count = nm;
            memcpy(hy_windows, wins, sizeof *wins * (size_t)nw), hy_window_count = nw;
            hy_layout_ok = 1, hy_layout_at = now_ns();
        }
        pthread_mutex_unlock(&hy_lock);
        usleep(CURSOR_POLL_US);
    }
    return NULL;
}

// The main thread's copy, taken each frame.
static HyprMonitor monitors[HYPR_MAX_MONITORS];
static HyprWindow windows[HYPR_MAX_WINDOWS];
static int monitor_count, window_count, layout_ok, cursor_x, cursor_y, cursor_ok;
static uint64_t layout_at;
static HyprMonitor glasses_monitor; // xdesk's own output
static int glasses_monitor_known;

static int is_display(const char *name) { return !strncmp(name, "XDESK-", 6); }
static int is_real(const HyprMonitor *m) { return !is_display(m->name) && !strstr(m->description, "XREAL"); }

static const HyprWindow *window_by_stable(const char *id) {
    for (int i = 0; i < window_count; i++)
        if (!strcmp(windows[i].stable, id)) return &windows[i];
    return NULL;
}

static const HyprMonitor *monitor_named(const char *name) {
    for (int i = 0; i < monitor_count; i++)
        if (!strcmp(monitors[i].name, name)) return &monitors[i];
    return NULL;
}

static int in_space(int kind, const char *key) {
    for (int i = 0; i < item_count; i++)
        if (items[i].kind == kind && !items[i].dormant && !strcmp(items[i].key, key)) return 1;
    return 0;
}

static void window_fields(Item *it, const HyprWindow *w) {
    snprintf(it->address, sizeof it->address, "%s", w->address);
    snprintf(it->name, sizeof it->name, "%s", w->title);
    if (!it->cls[0]) snprintf(it->cls, sizeof it->cls, "%s", w->cls), sanitize(it->cls);
    char title[64];
    snprintf(title, sizeof title, "%.48s", w->title);
    sanitize(title);
    if (strcmp(title, it->title)) snprintf(it->title, sizeof it->title, "%s", title), touch();
}

// ---- windows' displays: XDESK-n, laid out right of the monitors in a staircase ----

/** Where the item's window goes home to: where it was, unless that's behind xdesk. */
static int home_of(const HyprWindow *w) {
    if (glasses_monitor_known && w->workspace == glasses_monitor.workspace) return 0;
    for (int i = 0; i < monitor_count; i++)
        if (monitors[i].workspace == w->workspace && is_display(monitors[i].name)) return 0;
    return w->workspace > 0 ? w->workspace : 0;
}

static void name_display(Item *it) {
    for (int n = 1; n <= MAX_ITEMS; n++) {
        char name[16];
        snprintf(name, sizeof name, "XDESK-%d", n);
        int used = 0;
        for (int i = 0; i < item_count; i++)
            if (&items[i] != it && !strcmp(items[i].disp, name)) used = 1;
        if (!used) {
            snprintf(it->disp, sizeof it->disp, "%s", name);
            return;
        }
    }
}

/** Each display's place: the first one's left edge on the monitors' right edge (lan-mouse puts no
 * strip on a left edge that meets a right edge), each next one's on the one before's, and each
 * lower than the one before by a gap, so no two share an edge the cursor could cross by itself. */
static void place_displays(void) {
    int right = 0, bottom = 0;
    for (int i = 0; i < monitor_count; i++)
        if (!is_display(monitors[i].name)) {
            right = monitors[i].x + monitors[i].w > right ? monitors[i].x + monitors[i].w : right;
            bottom = monitors[i].y + monitors[i].h > bottom ? monitors[i].y + monitors[i].h : bottom;
        }
    int x = right, y = bottom + DISPLAY_GAP;
    for (int i = 0; i < item_count; i++) {
        Item *it = &items[i];
        if (it->kind != WINDOW || it->dormant || !it->disp[0]) continue;
        int lw = (int)roundf((float)it->px_w / it->scale), lh = (int)roundf((float)it->px_h / it->scale);
        DisplaySpec s = {.w = it->px_w, .h = it->px_h, .scale = it->scale, .x = x, .y = y};
        snprintf(s.name, sizeof s.name, "%s", it->disp);
        snprintf(s.address, sizeof s.address, "%s", it->address);
        x += lw, y += lh + DISPLAY_GAP;
        if (!s.address[0]) continue;
        if (it->disp_state == DISPLAY_NONE) {
            it->disp_state = DISPLAY_OPENING, it->opened_at = now_ns();
            displays_open(&s);
        } else if (s.x != it->sent_x || s.y != it->sent_y || s.w != it->sent_w || s.h != it->sent_h || s.scale != it->sent_scale) {
            if (it->disp_state == DISPLAY_OPEN) displays_update(&s);
            else continue; // opening: sent with what it had; looked at again once open
        } else {
            continue;
        }
        it->sent_x = s.x, it->sent_y = s.y, it->sent_w = s.w, it->sent_h = s.h, it->sent_scale = s.scale;
    }
}

static void close_display(Item *it) {
    if (it->kind != WINDOW || !it->disp[0]) return;
    if (it->cap) capture_stop(it->cap), it->cap = NULL;
    displays_close(it->disp, it->present ? it->address : "", it->home_ws);
    it->disp[0] = 0, it->disp_state = DISPLAY_NONE, it->reachable = 0;
    it->sent_x = it->sent_y = it->sent_w = it->sent_h = 0, it->sent_scale = 0;
}

/** A window found for item [it]: its display asked for. */
static void give_display(Item *it, const HyprWindow *w) {
    window_fields(it, w);
    it->dormant = 0, it->missing_since = 0;
    it->home_ws = home_of(w);
    name_display(it);
    it->disp_state = DISPLAY_NONE;
}

/** Windows from the layout, looked for by their ID and then by class (and title) for a while. */
static void find_dormant(void) {
    if (now_ns() - started_at > RESTORE_NS) return;
    for (int i = 0; i < item_count; i++) {
        Item *it = &items[i];
        if (it->kind != WINDOW || !it->dormant) continue;
        const HyprWindow *w = window_by_stable(it->key);
        if (!w && it->cls[0]) {
            for (int pass = 0; pass < 2 && !w; pass++)
                for (int k = 0; k < window_count && !w; k++) {
                    char cls[64], title[64];
                    snprintf(cls, sizeof cls, "%s", windows[k].cls), sanitize(cls);
                    snprintf(title, sizeof title, "%.48s", windows[k].title), sanitize(title);
                    if (strcmp(cls, it->cls) || in_space(WINDOW, windows[k].stable) || !windows[k].mapped) continue;
                    if (pass == 0 && strcmp(title, it->title)) continue;
                    w = &windows[k];
                }
        }
        if (!w || in_space(WINDOW, w->stable)) continue;
        if (strcmp(w->stable, it->key)) printf("layout: window %s is now %s (%s)\n", it->key, w->stable, it->cls);
        snprintf(it->key, sizeof it->key, "%s", w->stable);
        give_display(it, w);
        touch();
    }
}

/** Hyprland's news into the items: where each is, whether it can be used; closed windows leave. */
static void sync_items(void) {
    pthread_mutex_lock(&hy_lock);
    monitor_count = hy_monitor_count, window_count = hy_window_count, layout_ok = hy_layout_ok, layout_at = hy_layout_at;
    memcpy(monitors, hy_monitors, sizeof *monitors * (size_t)monitor_count);
    memcpy(windows, hy_windows, sizeof *windows * (size_t)window_count);
    cursor_x = hy_cursor_x, cursor_y = hy_cursor_y, cursor_ok = hy_cursor_ok;
    pthread_mutex_unlock(&hy_lock);
    if (!layout_ok) return;
    glasses_monitor_known = 0;
    for (int i = 0; i < monitor_count; i++)
        if (strstr(monitors[i].description, "XREAL")) glasses_monitor = monitors[i], glasses_monitor_known = 1;
    find_dormant();
    uint64_t now = now_ns();
    for (int i = item_count - 1; i >= 0; i--) {
        Item *it = &items[i];
        it->present = 0, it->reachable = 0;
        if (it->kind == OUTPUT) {
            const HyprMonitor *m = monitor_named(it->key);
            if (m) {
                it->x = m->x, it->y = m->y, it->w = m->w, it->h = m->h, it->present = 1, it->reachable = 1, it->bar = m->reserved_top;
                snprintf(it->name, sizeof it->name, "%.63s (%.31s)", m->model[0] ? m->model : m->description, m->name);
            }
            continue;
        }
        if (it->dormant) continue;
        const HyprWindow *w = window_by_stable(it->key);
        if (w) {
            it->present = 1, it->missing_since = 0;
            window_fields(it, w);
        } else if (!it->missing_since) {
            it->missing_since = now;
        }
        if (it->missing_since && now - it->missing_since > MISSING_NS) {
            printf("window %s closed: out of the space\n", it->key);
            remove_item(i);
            continue;
        }
        if (!it->disp[0]) continue;
        int state = displays_state(it->disp);
        if (it->disp_state == DISPLAY_OPENING && state == DISPLAY_NONE) state = DISPLAY_OPENING; // queued
        if (state == DISPLAY_FAILED) {
            app_toast("Hyprland wouldn't give that window a display of its own");
            it->disp[0] = 0, it->disp_state = DISPLAY_NONE;
            remove_item(i);
            continue;
        }
        if (state == DISPLAY_OPEN && it->disp_state != DISPLAY_OPEN) {
            if (it->cap) capture_stop(it->cap);
            it->cap = capture_output(it->disp);
        }
        it->disp_state = state;
        const HyprMonitor *m = monitor_named(it->disp);
        if (m && state == DISPLAY_OPEN) {
            it->x = m->x, it->y = m->y, it->w = m->w, it->h = m->h, it->bar = m->reserved_top;
            it->reachable = w && w->monitor == m->id;
            // Not where it was put (a config reload undoes rules): put again, after a while.
            int off = m->x != it->sent_x || m->y != it->sent_y || m->px_w != it->sent_w || m->px_h != it->sent_h;
            if (!off) it->mismatch_since = 0;
            else if (!it->mismatch_since) it->mismatch_since = now;
            else if (now - it->mismatch_since > MISMATCH_NS) {
                printf("displays: %s isn't where it was put: again\n", it->disp);
                it->sent_w = 0, it->mismatch_since = 0;
            }
        } else if (!m && state == DISPLAY_OPEN && now - it->opened_at > MISMATCH_NS) {
            // Its output went away (removed by someone else): a new one.
            printf("displays: %s is gone: a new one\n", it->disp);
            if (it->cap) capture_stop(it->cap), it->cap = NULL;
            displays_close(it->disp, "", 0);
            it->disp_state = DISPLAY_NONE, it->opened_at = now;
        }
    }
    place_displays();
}

// ---- the view ----

static SDL_Window *window;
static float base_tan_x = 0.4063f, zoom = 1;
static float head[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1}; // the latest drawn
// The eyes, moved from the middle by the head (xdesk's 6DoF); the items stay put, so they are seen
// from there. Labels follow; the arranging cursor still aims from the middle.
static float eye[3];

void app_eye(const float *e) { memcpy(eye, e, sizeof eye); }
static int view_w = 1920, view_h = 1080;
static GlassesState glasses;

void app_home_pitch(float degrees) { home = degrees; }

// Host render: the glasses show each pixel where the record says it is, so the picture spans the
// displays' own angle; a zoom or another size would only move its edges.
static int host_render;

void app_host_render(void) { host_render = 1; }

float app_tan_x(void) { return host_render ? base_tan_x : (glasses.known ? glasses.tan_x : base_tan_x) / zoom; }

/** Screen pixel of world direction [d], with the head as last drawn; 0 if behind or off screen. */
static int project(const float *d, float *px, float *py) {
    float tx = app_tan_x(), ty = tx * (float)view_h / (float)view_w;
    float vx = head[0] * d[0] + head[3] * d[1] + head[6] * d[2];
    float vy = head[1] * d[0] + head[4] * d[1] + head[7] * d[2];
    float vz = head[2] * d[0] + head[5] * d[1] + head[8] * d[2];
    if (vz > -0.02f) return 0;
    *px = (vx / -vz / tx + 1) / 2 * (float)view_w, *py = (1 - vy / -vz / ty) / 2 * (float)view_h;
    return *px >= 0 && *px < view_w && *py >= 0 && *py < view_h;
}

static void gaze(float *d) { d[0] = -head[2], d[1] = -head[5], d[2] = -head[8]; }

// ---- the mouse ----

enum { USE, ARRANGE };
enum { NONE, PRESS, MOVE, RESIZE };
enum { LEFT, RIGHT, TOP, BOTTOM };
static int mode = USE;
static float cursor_yaw, cursor_pitch; // the world cursor, degrees
static int hover = -1, hover_corner = -1, hover_side = -1; // under the world cursor; which corner (0-3) or side
static int drag = NONE, drag_item = -1;
static float drag_px;
static uint64_t last_click_at;
static int last_click_item = -1;
static float offset_yaw, offset_pitch;
// A resize keeps the opposite corner (or side) where it was, on the item as it was at the press.
static Surface drag_frame;
static float drag_fx, drag_fy, drag_hw, drag_hh, drag_width0;
static int drag_sx, drag_sy, drag_px_w0;
// Use: the item the real cursor is on and where.
static int desk_item = -1, warp_item = -1, prev_ok, prev_x, prev_y, focus_item = -1;
static float desk_u = 0.5f, desk_v = 0.5f;
static uint64_t warp_at, focus_at, rescued_at;
// The right-click menu.
enum { M_NONE, M_SHAPE, M_SCALE, M_CURVE, M_SQUARE, M_OUT };
typedef struct {
    char text[160];
    int action;
    float value;
} Row;
static Row menu[16];
static int menu_rows, menu_item = -1, menu_hover = -1;
static float menu_anchor[3], menu_rect[16][4];

/** Item [i] left: the indices that pointed at it point nowhere, the ones after it move down. */
static void forget_index(int i) {
    int *refs[] = {&hover, &drag_item, &desk_item, &warp_item, &menu_item, &last_click_item, &focus_item};
    for (int k = 0; k < 7; k++) {
        if (*refs[k] == i) *refs[k] = -1;
        else if (*refs[k] > i) (*refs[k])--;
    }
    if (drag_item < 0) drag = NONE;
    if (menu_item < 0) menu_rows = 0;
}

static void cursor_dir(float *d) { direction(cursor_yaw, cursor_pitch, d); }
static void set_cursor_dir(const float *d) { cursor_yaw = yaw_of(d), cursor_pitch = pitch_of(d); }

static int rect_has(const Item *it, int x, int y) { return x >= it->x && x < it->x + it->w && y >= it->y && y < it->y + it->h; }

/** The nearest item under world direction [d]: its index, the corner (0-3) or free side near it. */
static int item_at(const float *d, int *corner, int *side, float *u_out, float *v_out) {
    int best = -1;
    float best_t = 1e9f, grab = CORNER_DEGREES / zoom;
    *corner = -1, *side = -1;
    for (int i = 0; i < item_count; i++) {
        float u, v, t;
        if (items[i].dormant || !hit_item(&items[i], d, &u, &v, &t) || t >= best_t) continue;
        // The corners can be grabbed from a little outside.
        int near = -1, edge = -1;
        for (int k = 0; k < 4; k++) {
            float p[3];
            point_on(&items[i], (float)(k & 1), (float)(k >> 1), p);
            norm3(p);
            if (acosf(fminf(1, dot3(p, d))) * DEG < grab) near = k;
        }
        float gu = grab / degrees_wide(&items[i]), gv = grab / degrees_tall(&items[i]);
        if (near < 0 && items[i].kind == WINDOW && items[i].free_shape) {
            if (v > 0 && v < 1 && fabsf(u) < gu) edge = LEFT;
            else if (v > 0 && v < 1 && fabsf(u - 1) < gu) edge = RIGHT;
            else if (u > 0 && u < 1 && fabsf(v) < gv) edge = TOP;
            else if (u > 0 && u < 1 && fabsf(v - 1) < gv) edge = BOTTOM;
        }
        if (near < 0 && edge < 0 && (u < 0 || u > 1 || v < 0 || v > 1)) continue;
        best = i, best_t = t, *corner = near, *side = edge;
        if (u_out) *u_out = u, *v_out = v;
    }
    return best;
}

/** Into use: the real cursor onto item [i] at [u], [v] (then a window's focus is checked). */
static void send_cursor(int i, float u, float v) {
    Item *it = &items[i];
    if (!it->reachable || it->w < 8 || it->h < 8) return;
    int x = it->x + (int)clampf(roundf(u * (float)(it->w - 1)), 2, (float)(it->w - 3));
    int y = it->y + (int)clampf(roundf(v * (float)(it->h - 1)), 2, (float)(it->h - 3));
    pthread_mutex_lock(&hy_lock);
    want_warp = 1, want_warp_x = x, want_warp_y = y, want_warp_at = now_ns();
    pthread_mutex_unlock(&hy_lock);
    desk_item = i, desk_u = u, desk_v = v, warp_item = i, warp_at = now_ns(), prev_ok = 0;
    focus_item = i, focus_at = now_ns() + FOCUS_CHECK_NS;
}

/** The window under layout point [x], [y] on a workspace being shown (the one used last, if more). */
static const HyprWindow *window_under(int x, int y) {
    const HyprWindow *best = NULL;
    for (int k = 0; k < window_count; k++) {
        const HyprWindow *w = &windows[k];
        if (!w->mapped || w->hidden || x < w->x || x >= w->x + w->w || y < w->y || y >= w->y + w->h) continue;
        int shown = 0;
        for (int i = 0; i < monitor_count; i++)
            if (monitors[i].workspace == w->workspace || (monitors[i].special && monitors[i].special == w->workspace)) shown = 1;
        if (shown && (!best || w->focus_history < best->focus_history)) best = w;
    }
    return best;
}

/** The world direction the real cursor is at on its item. */
static int desk_dir(float *d) {
    if (desk_item < 0 || desk_item >= item_count) return 0;
    point_on(&items[desk_item], clampf(desk_u, 0, 1), clampf(desk_v, 0, 1), d);
    norm3(d);
    return 1;
}

/** An item's extent as angles about its centre, and the centre's yaw relative to [yaw0]. */
static void box_of(const Item *it, float yaw0, float *y_lo, float *y_hi, float *p_lo, float *p_hi) {
    float c = wrap(it->yaw - yaw0), hw = degrees_wide(it) / 2, hh = degrees_tall(it) / 2;
    *y_lo = c - hw, *y_hi = c + hw, *p_lo = it->pitch - hh, *p_hi = it->pitch + hh;
}

/** Off item [i] through [edge], [along] it (0-1): onto the next item that way, across any gap
 * (and a little to the side, going left or right; up or down only onto one straight above or
 * below, so a throw up to the bar stays on the bar). 1 if there was one. */
static int cross(int i, int edge, float along) {
    Item *from = &items[i];
    float p[3];
    float u = edge == LEFT ? 0 : edge == RIGHT ? 1 : clampf(along, 0, 1), v = edge == TOP ? 0 : edge == BOTTOM ? 1 : clampf(along, 0, 1);
    point_on(from, u, v, p);
    norm3(p);
    float yaw0 = yaw_of(p), pitch0 = pitch_of(p), best = 1e9f, to_yaw = 0, to_pitch = 0;
    int to = -1;
    for (int k = 0; k < item_count; k++) {
        Item *it = &items[k];
        if (k == i || !it->reachable || it->dormant) continue;
        float ylo, yhi, plo, phi, gap, side, ty, tp, m = CROSS_DEGREES;
        box_of(it, yaw0, &ylo, &yhi, &plo, &phi);
        float py = clampf(pitch0, plo + m, phi - m), yy = clampf(0, ylo + m, yhi - m);
        float off_p = pitch0 < plo ? plo - pitch0 : pitch0 > phi ? pitch0 - phi : 0, off_y = 0 < ylo ? ylo : 0 > yhi ? -yhi : 0;
        if (edge == LEFT) {
            if (ylo > -m) continue;
            gap = fmaxf(0, -yhi), side = off_p, ty = fminf(-m, yhi - m), tp = py;
        } else if (edge == RIGHT) {
            if (yhi < m) continue;
            gap = fmaxf(0, ylo), side = off_p, ty = fmaxf(m, ylo + m), tp = py;
        } else if (edge == TOP) {
            if (phi < pitch0 + m) continue;
            gap = fmaxf(0, plo - pitch0), side = off_y, ty = yy, tp = fmaxf(pitch0 + m, plo + m);
        } else {
            if (plo > pitch0 - m) continue;
            gap = fmaxf(0, pitch0 - phi), side = off_y, ty = yy, tp = fminf(pitch0 - m, phi - m);
        }
        if (side > gap + SIDEWAYS_DEGREES || (edge >= TOP && side > 0)) continue;
        float score = gap + 2 * side + it->distance * 0.01f; // a tie: the nearer, as it's drawn over
        if (score < best) best = score, to = k, to_yaw = yaw0 + ty, to_pitch = tp;
    }
    if (to < 0) return 0;
    float d[3], tu, tv, t;
    direction(to_yaw, to_pitch, d);
    if (!hit_item(&items[to], d, &tu, &tv, &t)) tu = 0.5f, tv = 0.5f;
    send_cursor(to, clampf(tu, 0, 1), clampf(tv, 0, 1));
    return 1;
}

/** An item drawn nearer over item [i] at [u], [v]: its index and where, or -1. */
static int covering(int i, float u, float v, float *cu, float *cv) {
    float p[3], t_self;
    point_on(&items[i], u, v, p);
    t_self = sqrtf(dot3(p, p));
    norm3(p);
    int best = -1;
    float best_t = t_self - 0.01f;
    for (int k = 0; k < item_count; k++) {
        float tu, tv, t;
        if (k == i || !items[k].reachable || items[k].dormant || !hit_item(&items[k], p, &tu, &tv, &t)) continue;
        if (t < best_t && tu >= 0 && tu <= 1 && tv >= 0 && tv <= 1) best = k, best_t = t, *cu = tu, *cv = tv;
    }
    return best;
}

/** Where the cursor mustn't stay in use: xdesk's own output, or a display no item owns. */
static int trapped(int x, int y) {
    for (int i = 0; i < monitor_count; i++) {
        const HyprMonitor *m = &monitors[i];
        if (x < m->x || x >= m->x + m->w || y < m->y || y >= m->y + m->h) continue;
        if (strstr(m->description, "XREAL")) return 1;
        if (is_display(m->name)) return 1; // its item would have had it
    }
    return 0;
}

static int nearest_to_gaze(void) {
    float g[3], best = -2;
    gaze(g);
    int found = -1;
    for (int i = 0; i < item_count; i++) {
        if (!items[i].reachable || items[i].dormant) continue;
        float d[3];
        direction(items[i].yaw, items[i].pitch, d);
        if (dot3(d, g) > best) best = dot3(d, g), found = i;
    }
    return found;
}

/** Use: follows the real cursor onto items, across their edges, and back off xdesk's output. */
static void follow_real_cursor(void) {
    if (mode != USE || !layout_ok || !cursor_ok) return;
    uint64_t now = now_ns();
    int x = cursor_x, y = cursor_y;
    // Just sent onto an item: until the cursor is seen there.
    if (warp_item >= 0) {
        Item *t = warp_item < item_count ? &items[warp_item] : NULL;
        if (t && rect_has(t, x, y)) warp_item = -1;
        else if (now - warp_at < WARP_GRACE_NS) return;
        else warp_item = -1;
    }
    // The keyboard doesn't always follow a warp: then the window under the cursor gets it, and the
    // cursor is put back where it was.
    if (focus_item >= 0 && now >= focus_at && layout_at > focus_at) {
        Item *it = &items[focus_item];
        const HyprWindow *w = window_under(x, y);
        if (w && w->focus_history != 0 && rect_has(it, x, y) && strcmp(w->cls, "xdesk")) {
            printf("use: focus to %s, which the cursor is on\n", w->stable);
            pthread_mutex_lock(&hy_lock);
            snprintf(want_focus, sizeof want_focus, "%s", w->address);
            want_warp = 1, want_warp_x = x, want_warp_y = y, want_warp_at = now + WARP_DELAY_NS;
            pthread_mutex_unlock(&hy_lock);
            warp_item = focus_item, warp_at = now;
        }
        focus_item = -1;
    }
    int in = -1;
    for (int i = 0; i < item_count && in < 0; i++)
        if (items[i].reachable && !items[i].dormant && rect_has(&items[i], x, y)) in = i;
    if (in >= 0) {
        if (in != desk_item) desk_item = in, prev_ok = 0;
        Item *it = &items[in];
        desk_u = ((float)(x - it->x) + 0.5f) / (float)it->w, desk_v = ((float)(y - it->y) + 0.5f) / (float)it->h;
        if (prev_ok) {
            // Not sideways off the bar's strip: a throw into its corners is for its widgets.
            int edge = -1, in_bar = y < it->y + it->bar;
            if (x <= it->x && prev_x > it->x && !in_bar) edge = LEFT;
            else if (x >= it->x + it->w - 1 && prev_x < it->x + it->w - 1 && !in_bar) edge = RIGHT;
            else if (y <= it->y && prev_y > it->y) edge = TOP;
            else if (y >= it->y + it->h - 1 && prev_y < it->y + it->h - 1) edge = BOTTOM;
            if (edge >= 0 && cross(in, edge, edge == LEFT || edge == RIGHT ? desk_v : desk_u)) return;
        }
        prev_x = x, prev_y = y, prev_ok = 1;
        float cu, cv;
        int over = covering(in, desk_u, desk_v, &cu, &cv);
        if (over >= 0) send_cursor(over, cu, cv);
        return;
    }
    if (trapped(x, y)) {
        if (desk_item >= 0 && desk_item < item_count && items[desk_item].reachable) {
            // Off its item by Hyprland's own edge (onto xdesk's output): as if at that edge.
            Item *it = &items[desk_item];
            int over[4] = {it->x - x, x - (it->x + it->w - 1), it->y - y, y - (it->y + it->h - 1)}, edge = 0;
            for (int k = 1; k < 4; k++)
                if (over[k] > over[edge]) edge = k;
            float along = edge <= RIGHT ? ((float)(y - it->y) + 0.5f) / (float)it->h : ((float)(x - it->x) + 0.5f) / (float)it->w;
            int in_bar = edge <= RIGHT && y < it->y + it->bar;
            if (in_bar || !cross(desk_item, edge, along)) {
                // Nothing that way: back just inside.
                float u = edge == LEFT ? 0 : edge == RIGHT ? 1 : clampf(along, 0, 1), v = edge == TOP ? 0 : edge == BOTTOM ? 1 : clampf(along, 0, 1);
                send_cursor(desk_item, u, v);
            }
        } else if (now - rescued_at > 1000000000ull) {
            // Onto xdesk's own output from nowhere in particular: onto what the viewer looks at.
            int i = nearest_to_gaze();
            if (i >= 0) send_cursor(i, 0.5f, 0.5f);
            rescued_at = now;
        }
        return;
    }
    desk_item = -1, prev_ok = 0; // on a monitor that isn't in the space
}

static void enter_arrange(const char *why) {
    if (mode == ARRANGE) return;
    mode = ARRANGE;
    drag = NONE, menu_rows = 0;
    float d[3], x, y;
    if (!desk_dir(d)) gaze(d);
    set_cursor_dir(d);
    if (!project(d, &x, &y)) gaze(d), set_cursor_dir(d);
    if (glasses_monitor_known) {
        pthread_mutex_lock(&hy_lock);
        want_warp = 1, want_warp_x = glasses_monitor.x + glasses_monitor.w / 2, want_warp_y = glasses_monitor.y + glasses_monitor.h / 2;
        want_warp_at = now_ns();
        pthread_mutex_unlock(&hy_lock);
    }
    SDL_SetWindowRelativeMouseMode(window, true);
    printf("arrange (%s)\n", why);
}

/** Back to use, on the item under the world cursor (or the nearest to it). */
static void leave_arrange(void) {
    if (mode != ARRANGE) return;
    mode = USE;
    drag = NONE, menu_rows = 0;
    SDL_SetWindowRelativeMouseMode(window, false);
    float d[3], u = 0.5f, v = 0.5f;
    int corner, side;
    cursor_dir(d);
    int i = item_at(d, &corner, &side, &u, &v);
    if (i < 0 || !items[i].reachable) {
        float best = -2;
        i = -1, u = 0.5f, v = 0.5f;
        for (int k = 0; k < item_count; k++) {
            float c[3];
            if (!items[k].reachable) continue;
            direction(items[k].yaw, items[k].pitch, c);
            if (dot3(c, d) > best) best = dot3(c, d), i = k;
        }
    }
    if (i >= 0) send_cursor(i, clampf(u, 0, 1), clampf(v, 0, 1));
    printf("use%s\n", i >= 0 ? "" : " (nothing to put the cursor on)");
}

// What the desk last asked of the glasses, and when: steps go on from there while they catch up.
static float asked_size, asked_distance;
static uint64_t asked_at;
#define ASKED_NS 1000000000ull

static void glasses_size_by(float notches) {
    if (!glasses.known) {
        app_toast("The glasses haven't said their size yet");
        return;
    }
    float from = now_ns() - asked_at < ASKED_NS && asked_size > 0 ? asked_size : glasses.size;
    float s = clampf(roundf((from + SIZE_STEP * notches) / SIZE_STEP) * SIZE_STEP, glasses.size_min, glasses.size_max);
    glasses_set_size(s);
    asked_size = s, asked_distance = 0, asked_at = now_ns();
    saved_size = s, saved_distance = glasses.distance;
    touch();
    char t[96];
    snprintf(t, sizeof t, "Glasses picture size %.2f (%.2f to %.2f)", s, glasses.size_min, glasses.size_max);
    app_toast(t);
}

static void glasses_distance_by(float notches) {
    if (!glasses.known) {
        app_toast("The glasses haven't said their distance yet");
        return;
    }
    float from = now_ns() - asked_at < ASKED_NS && asked_distance > 0 ? asked_distance : glasses.distance;
    float d = clampf(roundf((from + GLASSES_STEP * notches) * 2) / 2, GLASSES_MIN_DISTANCE, GLASSES_MAX_DISTANCE);
    glasses_set_distance(d);
    asked_distance = d, asked_size = 0, asked_at = now_ns();
    saved_size = glasses.size, saved_distance = d;
    touch();
    char t[64];
    snprintf(t, sizeof t, "Glasses picture distance %.1f m", d);
    app_toast(t);
}

// Host render: the glasses put every pixel at its true angle, so a zoom of the view would only move
// the picture's edges. The space is zoomed instead, about straight ahead: every item's direction
// and angle times [f], as if the viewer stepped back (or closer), each item kept as wide in metres
// unless that would take it past the nearest or farthest.
static void scale_space(float f) {
    for (int i = 0; i < item_count; i++) {
        Item *it = &items[i];
        float a = clampf(angle_wide(it) * f, MIN_DEGREES / DEG, MAX_DEGREES / DEG);
        float d = it->curved ? it->width / a : it->width / 2 / tanf(a / 2);
        it->yaw = clampf(it->yaw * f, -179, 179), it->pitch = clampf(it->pitch * f, -MAX_PITCH, MAX_PITCH);
        it->distance = clampf(d, MIN_DISTANCE, MAX_DISTANCE);
        if (it->distance != d) it->width = width_for(it->curved, a, it->distance);
    }
    cursor_yaw = clampf(cursor_yaw * f, -179, 179), cursor_pitch = clampf(cursor_pitch * f, -MAX_PITCH, MAX_PITCH);
    touch();
}

static void zoom_by(float notches) {
    float now = host_render ? space_zoom : zoom, z = now * powf(ZOOM_STEP, notches);
    if ((now < 1 && z > 1) || (now > 1 && z < 1)) z = 1; // stops at 1x on the way through
    z = clampf(z, ZOOM_MIN, ZOOM_MAX);
    char t[96];
    if (host_render) {
        scale_space(z / space_zoom);
        space_zoom = z;
        snprintf(t, sizeof t, z == 1 ? "The space at 1x" : "The space at %.2fx: as if %.2fx as far (middle click: 1x)", z, 1 / z);
    } else {
        zoom = z;
        snprintf(t, sizeof t, zoom == 1 ? "Zoom 1x: true size" : "Zoom %.2fx (middle click: 1x)", zoom);
    }
    app_toast(t);
}

static void zoom_reset(void) {
    if (host_render) {
        if (space_zoom != 1) scale_space(1 / space_zoom);
        space_zoom = 1;
        app_toast("The space at 1x");
    } else {
        zoom = 1;
        app_toast("Zoom 1x: true size");
    }
}

enum { TURN, TILT, ROLL };

static void orient_toast(const Item *it) {
    char t[128];
    snprintf(t, sizeof t, "Turned %.0f° · tilted %.0f° · rolled %.0f°   (0: square to you)", it->turn, it->tilt, it->roll);
    app_toast(t);
}

/** Item [i] turned on its up, tilted on its right or rolled on its facing by [degrees]. */
static void orient_by(int i, int axis, float degrees) {
    Item *it = &items[i];
    float *a = axis == TURN ? &it->turn : axis == TILT ? &it->tilt : &it->roll;
    *a = axis == ROLL ? wrap(*a + degrees) : clampf(*a + degrees, -MAX_TURN, MAX_TURN);
    if (fabsf(*a) < 0.05f) *a = 0;
    touch();
    orient_toast(it);
}

static void square_up(int i) {
    items[i].turn = items[i].tilt = items[i].roll = 0;
    touch();
    app_toast("Square to you");
}

/** Not so near that it would wrap past the widest. */
static void keep_in_bounds(Item *it) {
    if (degrees_wide(it) > MAX_DEGREES) {
        float a = MAX_DEGREES / DEG;
        it->distance = it->curved ? it->width / a : it->width / 2 / tanf(a / 2);
    }
}

static void distance_by(int i, float notches) {
    Item *it = &items[i];
    it->distance = clampf(it->distance * powf(NEAR_STEP, -notches), MIN_DISTANCE, MAX_DISTANCE);
    keep_in_bounds(it);
    touch();
    char t[96];
    snprintf(t, sizeof t, "%.2f m away, %.0f degrees wide", it->distance, degrees_wide(it));
    app_toast(t);
}

static void toggle_curve(int i) {
    Item *it = &items[i];
    float a = angle_wide(it);
    it->curved = !it->curved;
    it->width = width_for(it->curved, a, it->distance);
    keep_in_bounds(it);
    touch();
    app_toast(it->curved ? "Curved around you" : "Flat");
}

/** Out of the space: a window goes back to the monitors. */
static void take_out(int i) {
    char t[200];
    snprintf(t, sizeof t, "Out of the space: %.80s", items[i].name[0] ? items[i].name : items[i].key);
    remove_item(i);
    app_toast(t);
}

/** A window into the space where the viewer looks, on a display of its own; or out again: the last
 * one used outside xdesk. */
static void toggle_window(void) {
    if (!layout_ok) {
        app_toast("Hyprland hasn't been read yet: try again");
        return;
    }
    const HyprWindow *w = NULL;
    for (int k = 0; k < window_count; k++) {
        const HyprWindow *c = &windows[k];
        if (strcmp(c->cls, "xdesk") && c->mapped && (!w || c->focus_history < w->focus_history)) w = c;
    }
    if (!w || !w->stable[0]) {
        app_toast("No window to add");
        return;
    }
    for (int i = 0; i < item_count; i++)
        if (items[i].kind == WINDOW && !items[i].dormant && !strcmp(items[i].key, w->stable)) {
            take_out(i);
            return;
        }
    Item *it = add_item(WINDOW, w->stable, w->cls);
    if (!it) return;
    sanitize(it->cls);
    give_display(it, w);
    it->jump_in = mode == USE;
    float d[3];
    gaze(d);
    it->yaw = yaw_of(d), it->pitch = clampf(pitch_of(d), -60, 60);
    // In front of whatever is there already.
    for (int i = 0; i < item_count - 1; i++) {
        float u, v, t;
        if (!items[i].dormant && hit_item(&items[i], d, &u, &v, &t) && u >= 0 && u <= 1 && v >= 0 && v <= 1)
            it->distance = fminf(it->distance, clampf(items[i].distance * 0.85f, MIN_DISTANCE, MAX_DISTANCE));
    }
    // One display pixel per glasses pixel at its centre.
    float per_degree = (float)view_w / (2 * atanf(app_tan_x() * zoom) * DEG);
    it->width = width_for(0, clampf((float)it->px_w / per_degree, MIN_DEGREES, 100) / DEG, it->distance);
    touch();
    char t[200];
    snprintf(t, sizeof t, "In the space on a display of its own: %.80s", w->title);
    app_toast(t);
}

/** M: the next monitor not in the space yet (never the glasses' own, nor a window's display). */
static void add_monitor(void) {
    for (int k = 0; k < monitor_count; k++) {
        if (!is_real(&monitors[k]) || in_space(OUTPUT, monitors[k].name)) continue;
        Item *it = add_item(OUTPUT, monitors[k].name, NULL);
        if (!it) return;
        float d[3];
        gaze(d);
        it->yaw = yaw_of(d), it->pitch = clampf(pitch_of(d), -60, 60);
        it->w = monitors[k].w, it->h = monitors[k].h;
        touch();
        char t[96];
        snprintf(t, sizeof t, "In the space: monitor %.31s", monitors[k].name);
        app_toast(t);
        return;
    }
    app_toast("Every monitor is in the space");
}

// ---- arranging ----

static void resize_to(const float *d) {
    Item *it = &items[drag_item];
    float x, y;
    if (!surface_hit(&drag_frame, d, &x, &y, NULL)) return;
    float a = aspect_of(it), w = 2 * drag_hw, h = 2 * drag_hh;
    float lo = width_for(it->curved, MIN_DEGREES / DEG, it->distance), hi = width_for(it->curved, MAX_DEGREES / DEG, it->distance);
    int free_shape = it->kind == WINDOW && it->free_shape;
    if (drag_sx && drag_sy && !free_shape) {
        w = clampf(fmaxf((x - drag_fx) * (float)drag_sx, (y - drag_fy) * (float)drag_sy * a), lo, hi), h = w / a;
    } else {
        if (drag_sx) w = clampf((x - drag_fx) * (float)drag_sx, lo, hi);
        if (drag_sy) h = clampf((y - drag_fy) * (float)drag_sy, w / 5, w * 4);
        w = fmaxf(w, h / 4);
        it->shape = w / h;
    }
    float cx = drag_sx ? drag_fx + (float)drag_sx * w / 2 : 0, cy = drag_sy ? drag_fy + (float)drag_sy * h / 2 : 0, c[3];
    surface_point(&drag_frame, cx, cy, c, NULL);
    norm3(c);
    it->width = w, it->yaw = yaw_of(c), it->pitch = clampf(pitch_of(c), -MAX_PITCH, MAX_PITCH);
    touch();
}

/** A free shape, once dragged: the display gets the pixels for it, as many per metre as before. */
static void reshape_display(Item *it) {
    if (it->kind != WINDOW || it->shape <= 0) return;
    float per_metre = (float)drag_px_w0 / drag_width0;
    it->px_w = round_to(clampf(it->width * per_metre, 320, 7680), PIXEL_STEP);
    it->px_h = round_to(clampf(it->width / it->shape * per_metre, 240, 4320), PIXEL_STEP);
    it->shape = 0;
    touch();
}

static void space_motion(float dx, float dy) {
    float d[3], x, y;
    cursor_dir(d);
    if (drag == NONE && !project(d, &x, &y)) {
        gaze(d); // lost out of view: it starts again where the viewer looks
        set_cursor_dir(d);
    }
    float per_px = 2 * atanf(app_tan_x()) * DEG / (float)view_w;
    float stretch = 1 / fmaxf(0.2f, cosf((cursor_pitch + home) / DEG)); // a degree of yaw is shorter away from the horizon
    cursor_yaw = wrap(cursor_yaw + dx * per_px * stretch);
    cursor_pitch = clampf(cursor_pitch - dy * per_px, -MAX_PITCH, MAX_PITCH);
    drag_px += sqrtf(dx * dx + dy * dy);
    cursor_dir(d);
    if (drag == PRESS && drag_px > DRAG_PIXELS) drag = MOVE;
    if (drag == MOVE) {
        Item *it = &items[drag_item];
        it->yaw = wrap(cursor_yaw + offset_yaw), it->pitch = clampf(cursor_pitch + offset_pitch, -MAX_PITCH, MAX_PITCH);
        touch();
    } else if (drag == RESIZE) {
        resize_to(d);
    } else {
        hover = item_at(d, &hover_corner, &hover_side, NULL, NULL);
    }
    menu_hover = -1;
    if (menu_rows && project(d, &x, &y))
        for (int k = 0; k < menu_rows; k++)
            if (menu[k].action != M_NONE && x >= menu_rect[k][0] && x < menu_rect[k][0] + menu_rect[k][2] && y >= menu_rect[k][1] &&
                y < menu_rect[k][1] + menu_rect[k][3])
                menu_hover = k;
}

static void open_menu(int i) {
    Item *it = &items[i];
    menu_item = i, menu_rows = 0, menu_hover = -1;
    cursor_dir(menu_anchor);
    char *name = g_markup_escape_text(it->name[0] ? it->name : it->key, -1);
    Row *r = &menu[menu_rows++];
    snprintf(r->text, sizeof r->text, "<b>%.70s</b>", name);
    r->action = M_NONE;
    g_free(name);
    if (it->kind == WINDOW) {
        r = &menu[menu_rows++];
        snprintf(r->text, sizeof r->text, "<span foreground='#a8b0c0'>its display %d × %d, scale %.3g</span>", it->px_w, it->px_h, it->scale);
        r->action = M_NONE;
        int is169 = !it->free_shape && abs(it->px_w * 9 - it->px_h * 16) < 16 * PIXEL_STEP;
        int is1610 = !it->free_shape && abs(it->px_w * 10 - it->px_h * 16) < 16 * PIXEL_STEP;
        const struct { const char *text; float value; int on; } shapes[] = {
            {"Shape 16:9", 16.0f / 9, is169}, {"Shape 16:10", 1.6f, is1610}, {"Shape free: drag corners and sides", 0, it->free_shape}};
        for (int k = 0; k < 3; k++) {
            r = &menu[menu_rows++];
            snprintf(r->text, sizeof r->text, "%s  %s", shapes[k].on ? "●" : "○", shapes[k].text);
            r->action = M_SHAPE, r->value = shapes[k].value;
        }
        for (int k = 0; k < 5; k++) {
            r = &menu[menu_rows++];
            snprintf(r->text, sizeof r->text, "%s  Scale %.3g×%s", fabsf(it->scale - SCALES[k]) < 0.01f ? "●" : "○", SCALES[k],
                     SCALES[k] > 1 ? "  (bigger text)" : SCALES[k] < 1 ? "  (more room)" : "");
            r->action = M_SCALE, r->value = SCALES[k];
        }
    }
    r = &menu[menu_rows++];
    snprintf(r->text, sizeof r->text, "%s  Curved around you", it->curved ? "●" : "○");
    r->action = M_CURVE;
    if (it->turn != 0 || it->tilt != 0 || it->roll != 0) {
        r = &menu[menu_rows++];
        snprintf(r->text, sizeof r->text, "Square to you  <span foreground='#a8b0c0'>(turned %.0f°, tilted %.0f°, rolled %.0f°)</span>", it->turn,
                 it->tilt, it->roll);
        r->action = M_SQUARE;
    }
    r = &menu[menu_rows++];
    snprintf(r->text, sizeof r->text, "%s", it->kind == WINDOW ? "Back to the monitor" : "Out of the space");
    r->action = M_OUT;
}

static void menu_do(int k) {
    int i = menu_item;
    menu_rows = 0;
    if (i < 0 || i >= item_count) return;
    Item *it = &items[i];
    switch (menu[k].action) {
    case M_SHAPE:
        if (menu[k].value > 0) {
            it->free_shape = 0;
            it->px_h = round_to((float)it->px_w / menu[k].value, PIXEL_STEP);
            app_toast(menu[k].value > 1.7f ? "Shape 16:9" : "Shape 16:10");
        } else {
            it->free_shape = 1;
            app_toast("Shape free: drag a corner or a side to change it");
        }
        touch();
        break;
    case M_SCALE: {
        it->scale = menu[k].value;
        touch();
        char t[96];
        snprintf(t, sizeof t, "Scale %.3g×: the window lays out %d × %d", it->scale, (int)roundf((float)it->px_w / it->scale),
                 (int)roundf((float)it->px_h / it->scale));
        app_toast(t);
        break;
    }
    case M_CURVE: toggle_curve(i); break;
    case M_SQUARE: square_up(i); break;
    case M_OUT: take_out(i); break;
    }
}

static void space_press(int button) {
    float d[3], u = 0.5f, v = 0.5f;
    cursor_dir(d);
    hover = item_at(d, &hover_corner, &hover_side, &u, &v);
    if (menu_rows) {
        if (button == SDL_BUTTON_LEFT && menu_hover >= 0) {
            menu_do(menu_hover);
            return;
        }
        menu_rows = 0;
        if (button == SDL_BUTTON_LEFT) return;
    }
    if (button == SDL_BUTTON_MIDDLE) {
        zoom_reset();
        return;
    }
    if (button == SDL_BUTTON_RIGHT) {
        if (hover >= 0) open_menu(hover);
        return;
    }
    if (button != SDL_BUTTON_LEFT || hover < 0) return;
    Item *it = &items[hover];
    drag_item = hover, drag_px = 0;
    printf("press: yaw %.1f pitch %.1f on %s at %.2f,%.2f%s%s\n", cursor_yaw, cursor_pitch, it->key, u, v,
           hover_corner >= 0 ? ", a corner" : "", hover_side >= 0 ? ", a side" : "");
    if (hover_corner >= 0 || hover_side >= 0) {
        surface_of(it, &drag_frame);
        float hw = drag_frame.hw, hh = drag_frame.hh;
        if (hover_corner >= 0) drag_sx = (hover_corner & 1) ? 1 : -1, drag_sy = (hover_corner >> 1) ? -1 : 1;
        else drag_sx = hover_side == LEFT ? -1 : hover_side == RIGHT ? 1 : 0, drag_sy = hover_side == TOP ? 1 : hover_side == BOTTOM ? -1 : 0;
        drag_fx = -(float)drag_sx * hw, drag_fy = -(float)drag_sy * hh, drag_hw = hw, drag_hh = hh;
        drag_width0 = it->width, drag_px_w0 = it->px_w;
        drag = RESIZE;
    } else {
        offset_yaw = wrap(it->yaw - cursor_yaw), offset_pitch = it->pitch - cursor_pitch;
        drag = PRESS;
    }
}

static void space_release(int button) {
    if (button != SDL_BUTTON_LEFT) return;
    int was = drag;
    drag = NONE;
    if (drag_item < 0 || drag_item >= item_count) return;
    Item *it = &items[drag_item];
    if (was == PRESS) {
        // Twice on the same item: use it, there.
        uint64_t now = now_ns();
        if (last_click_item == drag_item && now - last_click_at < DOUBLE_CLICK_NS) {
            last_click_item = -1;
            leave_arrange();
        } else {
            last_click_item = drag_item, last_click_at = now;
        }
    } else if (was == MOVE || was == RESIZE) {
        if (was == RESIZE) reshape_display(it);
        char text[128];
        if (it->kind == WINDOW)
            snprintf(text, sizeof text, "%.0f degrees wide, %.2f m away, display %d × %d", degrees_wide(it), it->distance, it->px_w, it->px_h);
        else
            snprintf(text, sizeof text, "%.0f degrees wide, %.2f m away", degrees_wide(it), it->distance);
        app_toast(text);
    }
}

static void space_wheel(float notches) {
    SDL_Keymod mods = SDL_GetModState();
    static float whole; // the glasses go in steps: fine-grained wheels add up to one first
    if ((mods & SDL_KMOD_CTRL) && host_render) {
        app_toast("The glasses hold the picture at their displays' own angle: the wheel zooms the space");
    } else if (mods & SDL_KMOD_CTRL) {
        whole += notches;
        float step = whole >= 1 ? 1 : whole <= -1 ? -1 : 0;
        whole -= step;
        if (step != 0 && (mods & SDL_KMOD_SHIFT)) glasses_distance_by(step);
        else if (step != 0) glasses_size_by(step);
    } else if (mods & SDL_KMOD_SHIFT) {
        int i = drag != NONE ? drag_item : hover;
        if (i >= 0 && i < item_count) distance_by(i, notches);
        else app_toast("Shift+wheel: point at an item first");
    } else zoom_by(notches);
}

int app_event(const SDL_Event *e) {
    switch (e->type) {
    case SDL_EVENT_WINDOW_MOUSE_ENTER:
        if (mode == ARRANGE) SDL_SetWindowRelativeMouseMode(window, true);
        return 1;
    case SDL_EVENT_WINDOW_MOUSE_LEAVE:
        // Arranging without the lock (Hyprland refused it): the cursor went off onto a monitor.
        if (mode == ARRANGE && !SDL_GetWindowRelativeMouseMode(window)) mode = USE, desk_item = -1, menu_rows = 0, drag = NONE;
        return 1;
    case SDL_EVENT_MOUSE_MOTION:
        if (mode == ARRANGE) space_motion(e->motion.xrel, e->motion.yrel);
        return 1;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (mode == ARRANGE) space_press(e->button.button);
        return 1;
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (mode == ARRANGE) space_release(e->button.button);
        return 1;
    case SDL_EVENT_MOUSE_WHEEL: {
        float n = e->wheel.y != 0 ? e->wheel.y : e->wheel.x; // Shift turns some wheels sideways
        if (e->wheel.direction == SDL_MOUSEWHEEL_FLIPPED) n = -n;
        if (mode == ARRANGE && n != 0) space_wheel(n);
        return 1;
    }
    case SDL_EVENT_KEY_DOWN:
        if (mode != ARRANGE) return 0;
        switch (e->key.key) {
        case SDLK_ESCAPE:
            if (menu_rows) menu_rows = 0;
            else if (drag != NONE) drag = NONE;
            else leave_arrange();
            return 1;
        case SDLK_L:
            if (e->key.mod & SDL_KMOD_ALT) leave_arrange();
            return 1;
        case SDLK_DELETE:
        case SDLK_BACKSPACE:
            if (hover >= 0 && hover < item_count) take_out(hover);
            return 1;
        case SDLK_C:
            if (hover >= 0 && hover < item_count) toggle_curve(hover);
            return 1;
        case SDLK_M: add_monitor(); return 1;
        case SDLK_W: toggle_window(); return 1;
        case SDLK_Z: zoom_reset(); return 1;
        case SDLK_LEFT:
        case SDLK_RIGHT:
        case SDLK_UP:
        case SDLK_DOWN:
        case SDLK_Q:
        case SDLK_E: {
            int i = drag != NONE ? drag_item : hover;
            SDL_Keycode k = e->key.key;
            float step = (e->key.mod & SDL_KMOD_SHIFT) ? 1 : TURN_STEP;
            if (e->key.mod & SDL_KMOD_CTRL) return 0; // Ctrl+Q is xdesk's quit
            if (i < 0 || i >= item_count) app_toast("Point at an item first: the arrows turn and tilt it, Q and E roll it");
            else if (k == SDLK_LEFT || k == SDLK_RIGHT) orient_by(i, TURN, k == SDLK_RIGHT ? step : -step);
            else if (k == SDLK_UP || k == SDLK_DOWN) orient_by(i, TILT, k == SDLK_UP ? step : -step);
            else orient_by(i, ROLL, k == SDLK_E ? step : -step);
            return 1;
        }
        case SDLK_0:
            if (hover >= 0 && hover < item_count) square_up(hover);
            return 1;
        }
        return 0;
    }
    return 0;
}

// ---- commands from the FIFO, run on the main thread ----

static pthread_mutex_t cmd_lock = PTHREAD_MUTEX_INITIALIZER;
static char cmd_queue[8][64];
static int cmd_count;

void app_command(const char *line) {
    pthread_mutex_lock(&cmd_lock);
    if (cmd_count < 8) snprintf(cmd_queue[cmd_count++], sizeof cmd_queue[0], "%s", line);
    pthread_mutex_unlock(&cmd_lock);
}

static void run_command(const char *c) {
    if (!strcmp(c, "arrange") || !strcmp(c, "space")) {
        // Alt+L: into arranging, or out of it onto what the cursor points at.
        if (mode == USE) enter_arrange("asked");
        else leave_arrange();
    } else if (!strcmp(c, "add-window")) {
        toggle_window();
    } else if (!strcmp(c, "add-monitor")) {
        add_monitor();
    } else if (!strcmp(c, "zoom-reset")) {
        zoom_reset();
    } else if (!strncmp(c, "size ", 5)) {
        glasses_set_size(strtof(c + 5, NULL));
    } else {
        printf("unknown command '%s'\n", c);
    }
}

// ---- text: labels drawn with Pango, kept while in use ----

typedef struct {
    char key[600];
    GLuint tex;
    int w, h;
    uint64_t used;
} Label;
#define MAX_LABELS 48
static Label labels[MAX_LABELS];

static const Label *label(const char *markup, float px, int wrap_px) {
    char key[600];
    snprintf(key, sizeof key, "%.0f|%d|%s", px, wrap_px, markup);
    Label *free_slot = &labels[0];
    for (int i = 0; i < MAX_LABELS; i++) {
        if (labels[i].tex && !strcmp(labels[i].key, key)) {
            labels[i].used = now_ns();
            return &labels[i];
        }
        if (labels[i].used < free_slot->used) free_slot = &labels[i];
    }
    TextImage img;
    if (text_render(markup, px, wrap_px, &img) != 0) return NULL;
    Label *l = free_slot;
    if (!l->tex) glGenTextures(1, &l->tex);
    glBindTexture(GL_TEXTURE_2D, l->tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, img.w, img.h, 0, GL_RGBA, GL_UNSIGNED_BYTE, img.bgra);
    snprintf(l->key, sizeof l->key, "%s", key);
    l->w = img.w, l->h = img.h, l->used = now_ns();
    text_free(&img);
    return l;
}

static char toast_text[256];
static uint64_t toast_until;

void app_toast(const char *text) {
    char *escaped = g_markup_escape_text(text, -1);
    snprintf(toast_text, sizeof toast_text, "%s", escaped);
    g_free(escaped);
    toast_until = now_ns() + TOAST_NS;
    printf("%s\n", text);
}

// ---- drawing ----

static const char *SKY_VERTEX =
    "#version 300 es\n"
    "out vec2 uv;\n"
    "void main() {\n"
    "  vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));\n"
    "  uv = p * 2.0 - 1.0;\n"
    "  gl_Position = vec4(uv, 0.0, 1.0);\n"
    "}\n";

// Every pixel is a ray from the eye through the head's rotation into the world. Without the grid it
// is black: the glasses light no black pixel, so only the items are seen, in the room. With it, a
// sky and its angle grid (degrees; yaw 0 ahead, positive to the right). Layer 1 is the head-locked
// sign shown over everything before tracking starts: blue ring = hold still, yellow arrow = look up.
static const char *SKY_FRAGMENT =
    "#version 300 es\n"
    "precision highp float;\n"
    "in vec2 uv;\n"
    "uniform mat3 headToWorld;\n"
    "uniform vec2 tanXY;\n"
    "uniform float grid, home;\n"
    "uniform int phase, layer;\n"
    "out vec4 color;\n"
    "float line(float a, float step, float width) {\n"
    "  float f = abs(fract(a / step + 0.5) - 0.5) * step;\n"
    "  float px = max(fwidth(a), 1e-4);\n"
    "  return 1.0 - smoothstep(width * 0.5, width * 0.5 + px, f);\n"
    "}\n"
    "void main() {\n"
    "  if (layer == 1) {\n"
    "    vec2 s = vec2(uv.x * tanXY.x / tanXY.y, uv.y);\n"
    "    float r = length(s);\n"
    "    vec4 c = vec4(0.0, 0.0, 0.0, 0.7);\n"
    "    if (phase == 0 && abs(r - 0.3) < 0.03) c = vec4(0.8, 0.2, 0.2, 1.0);\n"
    "    if (phase == 1 && abs(r - 0.3) < 0.03) c = vec4(0.3, 0.5, 1.0, 1.0);\n"
    "    if (phase == 2 && s.y > -0.3 && s.y < 0.4 && abs(s.x) < 0.4 - s.y && abs(s.x) > 0.25 - s.y) c = vec4(1.0, 0.8, 0.2, 1.0);\n"
    "    if (phase == 4 && abs(r - 0.3) < 0.03) c = vec4(0.2, 0.9, 0.4, 1.0);\n"
    "    if (phase == 5 && r < 0.3) c = vec4(0.2, 0.9, 0.4, 1.0);\n"
    "    color = c;\n"
    "    return;\n"
    "  }\n"
    "  if (grid < 0.5) {\n"
    "    color = vec4(0.0, 0.0, 0.0, 1.0);\n"
    "    return;\n"
    "  }\n"
    "  vec3 d = normalize(headToWorld * vec3(uv.x * tanXY.x, uv.y * tanXY.y, -1.0));\n"
    "  float yaw = degrees(atan(d.x, -d.z)), pitch = degrees(asin(clamp(d.y, -1.0, 1.0))) - home;\n"
    "  vec3 c = mix(vec3(0.02, 0.03, 0.06), vec3(0.05, 0.07, 0.12), smoothstep(-40.0, 40.0, pitch));\n"
    "  float px = max(fwidth(yaw), fwidth(pitch));\n"
    "  c += vec3(0.10) * max(line(yaw, 10.0, px), line(pitch, 10.0, px));\n"
    "  c += vec3(0.25) * max(line(yaw, 30.0, 2.0 * px), line(pitch, 30.0, 2.0 * px));\n"
    "  c += vec3(0.0, 0.5, 0.6) * line(pitch, 360.0, 3.0 * px);\n"
    "  c += vec3(0.7, 0.2, 0.2) * line(yaw, 360.0, 3.0 * px);\n"
    "  color = vec4(c, 1.0);\n"
    "}\n";

static const char *QUAD_VERTEX =
    "#version 300 es\n"
    "layout(location = 0) in vec3 pos;\n"
    "layout(location = 1) in vec2 uv0;\n"
    "uniform mat4 mvp;\n"
    "out vec2 uv;\n"
    "void main() {\n"
    "  uv = uv0;\n"
    "  gl_Position = mvp * vec4(pos, 1.0);\n"
    "}\n";

// Mode 0: a mirrored picture, opaque. 1: a flat colour. 2: text (premultiplied BGRA). 3: the
// cursor, a white disc with a dark rim. Everything comes out premultiplied.
static const char *QUAD_FRAGMENT =
    "#version 300 es\n"
    "precision highp float;\n"
    "in vec2 uv;\n"
    "uniform sampler2D tex;\n"
    "uniform int mode;\n"
    "uniform float bgr;\n"
    "uniform vec4 tint;\n"
    "out vec4 color;\n"
    "void main() {\n"
    "  if (mode == 0) {\n"
    "    vec3 c = texture(tex, uv).rgb;\n"
    "    color = vec4((bgr > 0.5 ? c.bgr : c) * tint.rgb, 1.0);\n"
    "  } else if (mode == 1) {\n"
    "    color = vec4(tint.rgb * tint.a, tint.a);\n"
    "  } else if (mode == 2) {\n"
    "    vec4 c = texture(tex, uv);\n"
    "    color = vec4(c.bgr, c.a) * tint.a;\n"
    "  } else {\n"
    "    float r = length(uv * 2.0 - 1.0);\n"
    "    float a = 1.0 - smoothstep(0.85, 1.0, r);\n"
    "    vec3 c = mix(vec3(1.0), vec3(0.05), smoothstep(0.5, 0.65, r));\n"
    "    color = vec4(c * a, a);\n"
    "  }\n"
    "}\n";

static GLuint sky_prog, quad_prog, vao, vbo;
static GLint u_sky_rot, u_sky_tan, u_sky_grid, u_sky_home, u_sky_phase, u_sky_layer;
static GLint u_mvp, u_mode, u_bgr, u_tint;
static float anisotropy;

static GLuint compile(GLenum type, const char *src) {
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, NULL);
    glCompileShader(s);
    GLint ok;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[2048];
        glGetShaderInfoLog(s, sizeof log, NULL, log);
        fprintf(stderr, "shader: %s\n", log);
        exit(1);
    }
    return s;
}

static GLuint program(const char *vertex, const char *fragment) {
    GLuint p = glCreateProgram();
    glAttachShader(p, compile(GL_VERTEX_SHADER, vertex));
    glAttachShader(p, compile(GL_FRAGMENT_SHADER, fragment));
    glLinkProgram(p);
    return p;
}

static void draw_strip(const float *mvp, const float *v, int count, int mode_, const float *tint, float bgr) {
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(sizeof(float) * 5 * (size_t)count), v, GL_STREAM_DRAW);
    glUniformMatrix4fv(u_mvp, 1, GL_TRUE, mvp);
    glUniform1i(u_mode, mode_);
    glUniform1f(u_bgr, bgr);
    static const float WHITE[4] = {1, 1, 1, 1};
    glUniform4fv(u_tint, 1, tint ? tint : WHITE);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, count);
}

/** A quad from its corners (top-left, top-right, bottom-left, bottom-right), [mvp] row-major. */
static void draw_quad(const float *mvp, const float c[4][3], int mode_, const float *tint, float bgr) {
    static const float UV[4][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 1}};
    static const int STRIP[4] = {0, 2, 1, 3};
    float v[4 * 5];
    for (int k = 0; k < 4; k++) {
        int i = STRIP[k];
        memcpy(&v[k * 5], c[i], sizeof c[i]);
        v[k * 5 + 3] = UV[i][0], v[k * 5 + 4] = UV[i][1];
    }
    draw_strip(mvp, v, 4, mode_, tint, bgr);
}

/** The item's surface, flat or curved, grown by [grow] metres all round. */
static void draw_surface(const float *mvp, const Item *it, float grow, int mode_, const float *tint, float bgr) {
    Surface s;
    surface_of(it, &s);
    int steps = it->curved ? CURVE_STEPS : 1;
    float v[(CURVE_STEPS + 1) * 2 * 5], w = s.hw + grow, h = s.hh + grow;
    for (int j = 0; j <= steps; j++) {
        float f = (float)j / (float)steps;
        for (int k = 0; k < 2; k++) {
            float *o = &v[(j * 2 + k) * 5];
            surface_point(&s, (f - 0.5f) * 2 * w, k ? -h : h, o, NULL);
            o[3] = f, o[4] = (float)k;
        }
    }
    draw_strip(mvp, v, (steps + 1) * 2, mode_, tint, bgr);
}

/** The corners of a rectangle centred on [c] in the plane of [r], [u], half [hw] x [hh]. */
static void corners(const float *c, const float *r, const float *u, float hw, float hh, float out[4][3]) {
    for (int i = 0; i < 3; i++) {
        out[0][i] = c[i] - r[i] * hw + u[i] * hh, out[1][i] = c[i] + r[i] * hw + u[i] * hh;
        out[2][i] = c[i] - r[i] * hw - u[i] * hh, out[3][i] = c[i] + r[i] * hw - u[i] * hh;
    }
}

/** Pixel rectangle [x, y, w, h] (top-left origin) as corners, for the screen matrix. */
static void pixel_corners(float x, float y, float w, float h, float out[4][3]) {
    float c[4][3] = {{x, y, 0}, {x + w, y, 0}, {x, y + h, 0}, {x + w, y + h, 0}};
    memcpy(out, c, sizeof c);
}

static void draw_label_px(const float *screen, const Label *l, float x, float y, float alpha) {
    if (!l) return;
    float c[4][3], tint[4] = {1, 1, 1, alpha};
    pixel_corners(roundf(x), roundf(y), (float)l->w, (float)l->h, c);
    glBindTexture(GL_TEXTURE_2D, l->tex);
    draw_quad(screen, c, 2, tint, 0);
}

static void upload(void *ctx, const uint8_t *px, int w, int h, int bgr) {
    Item *it = ctx;
    if (!it->tex) {
        glGenTextures(1, &it->tex);
        glBindTexture(GL_TEXTURE_2D, it->tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        if (anisotropy > 1) glTexParameterf(GL_TEXTURE_2D, 0x84FE /* MAX_ANISOTROPY */, anisotropy);
    }
    glBindTexture(GL_TEXTURE_2D, it->tex);
    if (w != it->tex_w || h != it->tex_h) glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
    else glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px);
    glGenerateMipmap(GL_TEXTURE_2D);
    it->tex_w = w, it->tex_h = h, it->bgr = bgr;
}

void app_init(SDL_Window *win, const char *mirror, float tan_x, const char *state_dir) {
    window = win;
    base_tan_x = tan_x;
    started_at = now_ns();
    if (mirror && strcmp(mirror, "none")) snprintf(mirror_name, sizeof mirror_name, "%s", mirror);
    snprintf(layout_path, sizeof layout_path, "%s/layout", state_dir);
    sky_prog = program(SKY_VERTEX, SKY_FRAGMENT);
    u_sky_rot = glGetUniformLocation(sky_prog, "headToWorld"), u_sky_tan = glGetUniformLocation(sky_prog, "tanXY");
    u_sky_grid = glGetUniformLocation(sky_prog, "grid"), u_sky_phase = glGetUniformLocation(sky_prog, "phase");
    u_sky_home = glGetUniformLocation(sky_prog, "home");
    u_sky_layer = glGetUniformLocation(sky_prog, "layer");
    quad_prog = program(QUAD_VERTEX, QUAD_FRAGMENT);
    u_mvp = glGetUniformLocation(quad_prog, "mvp"), u_mode = glGetUniformLocation(quad_prog, "mode");
    u_bgr = glGetUniformLocation(quad_prog, "bgr"), u_tint = glGetUniformLocation(quad_prog, "tint");
    glUseProgram(quad_prog);
    glUniform1i(glGetUniformLocation(quad_prog, "tex"), 0);
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glGenBuffers(1, &vbo);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 5 * sizeof(float), (void *)0);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 5 * sizeof(float), (void *)(3 * sizeof(float)));
    glEnableVertexAttribArray(0);
    glEnableVertexAttribArray(1);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    const char *ext = (const char *)glGetString(GL_EXTENSIONS);
    if (ext && strstr(ext, "GL_EXT_texture_filter_anisotropic")) {
        glGetFloatv(0x84FF /* MAX_TEXTURE_MAX_ANISOTROPY */, &anisotropy);
        anisotropy = fminf(anisotropy, 8);
    }
    load_layout();
    // Offscreen tests leave the glasses to the desk; in host render their picture size isn't used.
    if (!getenv("XDESK_TEST") && !host_render) glasses_start();
    if (hypr_init() == 0) {
        displays_start();
        pthread_t t;
        pthread_create(&t, NULL, hypr_thread, NULL);
        pthread_detach(t);
    } else {
        printf("no Hyprland socket: the mouse can't use or arrange the space\n");
    }
}

int app_prepare(int w, int h) {
    view_w = w, view_h = h;
    char queued[8][64];
    pthread_mutex_lock(&cmd_lock);
    int n = cmd_count;
    memcpy(queued, cmd_queue, sizeof queued);
    cmd_count = 0;
    pthread_mutex_unlock(&cmd_lock);
    sync_items();
    for (int i = 0; i < n; i++) run_command(queued[i]);
    // A window just given its display: the cursor onto it, if it's in use.
    for (int i = 0; i < item_count; i++)
        if (items[i].jump_in && items[i].reachable) {
            items[i].jump_in = 0;
            if (mode == USE) send_cursor(i, 0.5f, 0.5f);
        }
    follow_real_cursor();
    float before = glasses.known ? glasses.tan_x : 0;
    glasses_state(&glasses);
    if (glasses.known) {
        // The desk's own size and distance, once the glasses can be asked.
        if (!glasses_applied) {
            glasses_applied = 1;
            asked_at = now_ns();
            // Distance first: the 1S keeps the picture's inches when the distance changes, so its size
            // factor moves with it, and the size after puts the factor back. The One keeps the factor.
            int moved = saved_distance > 0 && fabsf(saved_distance - glasses.distance) > 0.05f;
            if (moved) glasses_set_distance(saved_distance);
            if (saved_size > 0 && (moved || fabsf(saved_size - glasses.size) > 0.005f)) glasses_set_size(clampf(saved_size, glasses.size_min, glasses.size_max));
            if (saved_size <= 0) saved_size = glasses.size, saved_distance = glasses.distance, touch();
        }
        int ours = now_ns() - asked_at < ASKED_NS;
        if (glasses_applied > 1 && !ours && (fabsf(glasses.size - saved_size) > 0.005f || fabsf(glasses.distance - saved_distance) > 0.05f)) {
            saved_size = glasses.size, saved_distance = glasses.distance;
            touch();
        }
        if (glasses_applied == 1 && now_ns() - asked_at > ASKED_NS) glasses_applied = 2;
        if (before > 0 && fabsf(before - glasses.tan_x) > 1e-4f) {
            char t[96];
            snprintf(t, sizeof t, "The glasses' picture is %.1f degrees wide now (size %.2f, %.1f m)", glasses.degrees, glasses.size, glasses.distance);
            app_toast(t);
        } else if (before == 0) {
            printf("glasses: size %.2f (%.2f to %.2f), %.1f m, %.1f in, %.1f degrees wide\n", glasses.size, glasses.size_min,
                   glasses.size_max, glasses.distance, glasses.diagonal, glasses.degrees);
        }
    }
    if (dirty && now_ns() - dirty_at > 500000000ull) save_layout();
    int taken = 0;
    for (int i = 0; i < item_count; i++)
        if (items[i].cap) taken += capture_take(items[i].cap, upload, &items[i]);
    return taken;
}

static void mat_mul(const float *a, const float *b, float *o) {
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) {
            float s = 0;
            for (int k = 0; k < 4; k++) s += a[i * 4 + k] * b[k * 4 + j];
            o[i * 4 + j] = s;
        }
}

void app_draw(const float *rot, int ready, int phase, int grid, int w, int h) {
    memcpy(head, rot, sizeof head);
    view_w = w, view_h = h;
    float tx = app_tan_x(), ty = tx * (float)h / (float)w;
    glViewport(0, 0, w, h);
    glDisable(GL_BLEND);
    glUseProgram(sky_prog);
    glBindVertexArray(vao);
    glUniformMatrix3fv(u_sky_rot, 1, GL_TRUE, rot);
    glUniform2f(u_sky_tan, tx, ty);
    glUniform1f(u_sky_grid, (float)grid);
    glUniform1f(u_sky_home, home);
    glUniform1i(u_sky_phase, phase);
    glUniform1i(u_sky_layer, 0);
    glDrawArrays(GL_TRIANGLES, 0, 3);

    // World -> head is the rotation's transpose, about the eyes; then the glasses' frustum.
    const float n = 0.05f, f = 100;
    float view[16] = {rot[0], rot[3], rot[6], -(rot[0] * eye[0] + rot[3] * eye[1] + rot[6] * eye[2]),
                      rot[1], rot[4], rot[7], -(rot[1] * eye[0] + rot[4] * eye[1] + rot[7] * eye[2]),
                      rot[2], rot[5], rot[8], -(rot[2] * eye[0] + rot[5] * eye[1] + rot[8] * eye[2]),
                      0, 0, 0, 1};
    float proj[16] = {1 / tx, 0, 0, 0, 0, 1 / ty, 0, 0, 0, 0, -(f + n) / (f - n), -2 * f * n / (f - n), 0, 0, -1, 0};
    float world[16], screen[16] = {2.0f / (float)w, 0, 0, -1, 0, -2.0f / (float)h, 0, 1, 0, 0, 1, 0, 0, 0, 0, 1};
    mat_mul(proj, view, world);
    glUseProgram(quad_prog);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glActiveTexture(GL_TEXTURE0);

    // Farthest first, so nearer items cover them.
    int order[MAX_ITEMS];
    for (int i = 0; i < item_count; i++) order[i] = i;
    for (int i = 1; i < item_count; i++)
        for (int k = i; k > 0 && items[order[k]].distance > items[order[k - 1]].distance; k--) {
            int t = order[k];
            order[k] = order[k - 1], order[k - 1] = t;
        }
    int busy = mode == ARRANGE ? (drag == MOVE || drag == RESIZE ? drag_item : menu_rows ? menu_item : hover) : -1;
    for (int k = 0; k < item_count; k++) {
        int i = order[k];
        Item *it = &items[i];
        if (it->dormant) continue;
        if (i == busy) draw_surface(world, it, it->distance * tanf(0.2f / DEG) / zoom, 1, ACCENT, 0);
        if (it->tex) {
            glBindTexture(GL_TEXTURE_2D, it->tex);
            draw_surface(world, it, 0, 0, NULL, (float)it->bgr);
        } else {
            static const float WAITING[4] = {0.11f, 0.11f, 0.13f, 1};
            draw_surface(world, it, 0, 1, WAITING, 0);
        }
        if (i == busy) {
            // The corners that size it (a little bigger under the cursor), and a free shape's sides.
            int free_shape = it->kind == WINDOW && it->free_shape;
            for (int k2 = 0; k2 < (free_shape ? 8 : 4); k2++) {
                static const float AT[8][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 1}, {0, 0.5f}, {1, 0.5f}, {0.5f, 0}, {0.5f, 1}};
                int big = (k2 < 4 && (k2 == hover_corner || (drag == RESIZE && drag_sx && drag_sy))) || (k2 >= 4 && k2 - 4 == hover_side);
                float p[3], r[3], q[4][3], s = it->distance * tanf((big ? 1.1f : 0.7f) / DEG) / zoom;
                Surface sf;
                surface_of(it, &sf);
                point_at(it, AT[k2][0], AT[k2][1], p, r);
                corners(p, r, sf.u, s, s, q);
                draw_quad(world, q, 1, ACCENT, 0);
            }
        }
    }
    // What's in the space and where, by each item, while arranging.
    if (mode == ARRANGE) {
        for (int i = 0; i < item_count; i++) {
            Item *it = &items[i];
            if (it->dormant) continue;
            char *name = g_markup_escape_text(it->name[0] ? it->name : it->key, -1), markup[512], extra[96] = "", turned[96] = "";
            if (it->kind == WINDOW && it->disp_state != DISPLAY_OPEN) snprintf(extra, sizeof extra, "  <span foreground='#f0b060'>(getting its display)</span>");
            else if (it->kind == WINDOW && it->scale != 1) snprintf(extra, sizeof extra, " · scale %.3g", it->scale);
            if (it->turn != 0 || it->tilt != 0 || it->roll != 0)
                snprintf(turned, sizeof turned, " · turned %.0f° tilted %.0f° rolled %.0f°", it->turn, it->tilt, it->roll);
            snprintf(markup, sizeof markup, "<b>%.60s</b>  %.2f m · %.0f°%s%s%s", name, it->distance, degrees_wide(it), it->curved ? " · curved" : "",
                     turned, extra);
            g_free(name);
            const Label *l = label(markup, i == busy ? 22 : 18, 0);
            float top[3], x, y;
            point_on(it, 0.5f, 0, top);
            for (int c = 0; c < 3; c++) top[c] -= eye[c];
            norm3(top);
            if (l && project(top, &x, &y)) draw_label_px(screen, l, x - (float)l->w / 2, y - (float)l->h - 6, i == busy ? 1 : 0.75f);
        }
        // The menu, hung where it was opened.
        float ax, ay;
        if (menu_rows && project(menu_anchor, &ax, &ay)) {
            float y = ay;
            for (int k = 0; k < menu_rows; k++) {
                const Label *l = label(menu[k].text, 21, 0);
                if (!l) continue;
                menu_rect[k][0] = ax + 14, menu_rect[k][1] = y, menu_rect[k][2] = (float)l->w, menu_rect[k][3] = (float)l->h;
                if (k == menu_hover) {
                    float q[4][3], tint[4] = {ACCENT[0], ACCENT[1], ACCENT[2], 0.55f};
                    pixel_corners(ax + 10, y - 2, (float)l->w + 8, (float)l->h + 4, q);
                    draw_quad(screen, q, 1, tint, 0);
                }
                draw_label_px(screen, l, ax + 14, y, 1);
                y += (float)l->h + 2;
            }
        }
        // The cursor.
        float d[3], x, y;
        cursor_dir(d);
        if (project(d, &x, &y)) {
            float s = 18, q[4][3];
            pixel_corners(x - s / 2, y - s / 2, s, s, q);
            draw_quad(screen, q, 3, NULL, 0);
        }
    }
    if (!ready) {
        glUseProgram(sky_prog);
        glUniform2f(u_sky_tan, tx, ty);
        glUniform1i(u_sky_layer, 1);
        glUniform1i(u_sky_phase, phase);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glUseProgram(quad_prog);
    }
    // Head-locked text, inside what the optics show: a picture bigger than size 1 is cut at the edges.
    float shown = glasses.known && glasses.size > 1 ? 1 / glasses.size : 1;
    float left = (float)w * (1 - shown) / 2 + 40, top = (float)h * (1 - shown) / 2 + 40, bottom = (float)h * (1 + shown) / 2 - 60;
    if (mode == ARRANGE) {
        char markup[900];
        if (host_render)
            snprintf(markup, sizeof markup,
                     "<b>Arranging</b>   the glasses hold the picture, %.0f° wide   space %.2gx\n"
                     "<span size='80%%' foreground='#a8b0c0'>drag: move · corner: size · right click: shape, scale, curve · Shift+wheel: nearer/farther\n"
                     "wheel: zoom the space · ←→ turn · ↑↓ tilt · Q E roll · 0 square (Shift: 1°) · C curve · Del out · M monitor · W window\n"
                     "double click, Esc or Alt+L: back to using it</span>",
                     2 * atanf(app_tan_x()) * DEG, space_zoom);
        else if (glasses.known)
            snprintf(markup, sizeof markup,
                     "<b>Arranging</b>   glasses picture %.0f° wide (size %.2f, %.1f m)   zoom %.2gx\n"
                     "<span size='80%%' foreground='#a8b0c0'>drag: move · corner: size · right click: shape, scale, curve · Shift+wheel: nearer/farther\n"
                     "wheel: zoom · Ctrl+wheel: glasses size · Ctrl+Shift+wheel: glasses distance · C curve · Del out · M monitor · W window\n"
                     "←→ turn · ↑↓ tilt · Q E roll · 0 square (Shift: 1°) · double click, Esc or Alt+L: back to using it</span>",
                     glasses.degrees, glasses.size, glasses.distance, zoom);
        else
            snprintf(markup, sizeof markup, "<b>Arranging</b>   asking the glasses for their picture size…");
        draw_label_px(screen, label(markup, 20, 0), left, top, 0.9f);
    }
    if (now_ns() < toast_until && toast_text[0]) {
        const Label *l = label(toast_text, 26, 0);
        if (l) draw_label_px(screen, l, (float)w / 2 - (float)l->w / 2, bottom - (float)l->h, 1);
    }
    glDisable(GL_BLEND);
}

void app_quit(void) {
    // The windows back onto the monitors, each where it came from.
    for (int i = 0; i < item_count; i++)
        if (items[i].kind == WINDOW && items[i].disp[0]) {
            if (items[i].cap) capture_stop(items[i].cap), items[i].cap = NULL;
            displays_close(items[i].disp, items[i].present ? items[i].address : "", items[i].home_ws);
        }
    displays_close_all();
    if (dirty) save_layout();
    SDL_SetWindowRelativeMouseMode(window, false);
}
