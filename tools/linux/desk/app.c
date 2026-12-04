// The spatial desk: the part of xdesk that isn't head tracking. Monitors and windows float around
// the viewer, each mirrored from Hyprland. A window in the space gets a display of its own (see
// displays.c): it leaves the monitors, keeps its own shape, size and scale, and is used where it
// floats. When its window closes, the display stays, empty: drawn black with a white outline, at the
// same place, shape and scale, for the next app opened with the cursor on it to fill (its monitor is
// focused while the cursor is there, so Hyprland opens new windows on it). A virtual monitor is a
// display with a desktop of its own: windows open and tile on it as on any monitor. The mouse works
// two ways, and a third between them:
//
//   use (always, but while arranging): the real cursor is on a real monitor or a window's display
//          and works as it always does; the item shows it, or whatever nearer item is drawn over
//          where it is. At an item's edge it goes on to the next item that way, across the gap
//          between them (with the metaspace, only a window being dragged does: see below).
//   the space (the metaspace; the settings' "Off an item's edge", on from the start): pushed on
//          past an item's edge (edges.h sees the push where Hyprland stops the cursor), the cursor
//          goes into the space, as far as the push took it and as fast as it went on the item:
//          arranging, by the mouse alone, and the way from one item to another. Under each item
//          near it a bar moves it (Shift: freely; else it stands upright on the wall, snapped to
//          its neighbours: snap_move), its corners size it, the dot by the bar opens its menu
//          (where its bar can be made to turn and tilt it instead), the wheel over them brings it
//          nearer; a drag across empty space draws a new empty display, Alt+M makes a virtual
//          monitor, Alt+A an empty display. Onto an item and it's in use there again; a key typed
//          goes back where the cursor left (Alt+Q: arranging, with its keys). A window dragged
//          (Hyprland's move) is taken across to the next item, or held against an edge with
//          nothing beyond, gets an empty display made for it there (drag_out).
//   arrange (Alt+Q, again or Esc to go back): the cursor is xdesk's own and lives in the world (the
//          real one is locked under xdesk's window on the glasses' output). Drag an item to move it,
//          drag a corner to size it (and a side, once its shape is free); right click for its
//          resolution, scale, brightness and curve; double click: back to use, there. The rest is on keys of the
//          user's choosing (keys.c; K opens the panel that changes them): by default Shift+wheel
//          brings an item closer or pushes it away, the wheel zooms (in host render the space, see
//          scale_space), the arrows turn and tilt it, Q and E roll it (Shift: a degree at a time),
//          0 squares it, C curves it, Del takes it out, M adds a monitor, W the window used last,
//          Alt+A an empty display, Alt+M a virtual monitor, Ctrl+drag moves everything, A centres
//          everything where the viewer looks, L opens the saved layouts, S the settings.
//
// From any window, Alt+W closes what the cursor is on, display and all: a window's app and its
// display, or a virtual monitor and its apps (or, as the settings have it, its apps go to a monitor).
// Alt+Shift+- and Alt+Shift+= make what the cursor is on dimmer or brighter, kept with it in the layout.
// Alt+Shift+F changes how every picture is sampled into the frame: trilinear (as it was), XRealDesk's
// sharp filter (the default: bicubic up close, a Catmull-Rom shrink at 1.2 to 3.2 picture pixels a
// frame pixel), or sharp+ (that and a clamped sharpen); kept in the settings file (window-filter).
//
// The keys panel, the layouts panel and the settings hang in the room where they were opened (panels
// below), drawn into a picture of their own and shown like an item. The settings: where new things
// are put (at the cursor or where the viewer looks), the resolution and scale a window's new display
// and a new virtual monitor get, what closing a virtual monitor does with its apps, and how far
// bright pictures are dimmed (each picture's mean light is measured as it comes in: a white page is
// dimmed, a dark one left alone); kept in <config>/xreal-desk/settings.
//
// Every item sits on a sphere around the head, facing it: a direction (yaw right of ahead, pitch
// above the horizon, degrees), a distance and a width (metres, along the curve if it's curved: then
// it bends round the line straight up through the eyes, as everything curved does, so a row of them
// is one cylinder, or tilted one cone, however wide each), then turned, tilted and rolled about its
// own centre, if it has been (degrees from facing the viewer; curved, only tilted). Moved and
// snapped, it goes onto its row's curve, or starts a row over or under one, facing the eyes
// (snap_move); a row tilts as one (tilt_row). New ones are curved. The glasses show one picture to both
// eyes, so a nearer item doesn't look nearer to the eyes, only bigger. The layout is kept in
// <state>/layout, with the glasses' picture size and distance for the desk, and each window's
// shape and scale: the next run puts the windows it finds back where they were (one not found in
// time becomes an empty display). Layouts saved by name are the same lines in <state>/layouts/;
// opening one puts its windows back, starting the apps of those not open (apps.c).
#define _GNU_SOURCE
#include "app.h"

#include <GLES3/gl3.h>
#include <dirent.h>
#include <glib.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "apps.h"
#include "capture.h"
#include "displays.h"
#include "edges.h"
#include "glasses.h"
#include "handview.h"
#include "hypr.h"
#include "keys.h"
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
#define LAUNCH_NS 30000000000ull  // and after a saved layout is opened, while their apps start
#define UNPARK_AFTER_NS 2000000000ull // and then a little later, what's still out of sight onto the monitors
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
#define PIXEL_STEP 30         // a free shape's display is kept to these, so most scales divide it
#define CURVE_STEPS 48
#define TURN_STEP 5.0f        // arrows, Q and E: degrees per press (1 with Shift)
#define MAX_TURN 75.0f        // turned or tilted further, it would be seen nearly edge on
#define BRIGHTNESS_MIN 0.2f
#define BRIGHTNESS_STEP 0.1f
#define DIM_DOWN_S 0.02f      // the dimming follows a brighter picture this quickly (time constant)
#define DIM_UP_S 0.6f         // and a darker one this slowly, so scrolling doesn't flicker
// The metaspace (the settings' "Off an edge"): pushed this far on past an item's edge with nothing
// next to it, the cursor goes into the space; pushes further apart than PUSH_RESET_NS don't add up.
#define PUSH_PIXELS 40.0f
#define PUSH_RESET_NS 500000000ull
#define DRAG_OUT_NS 450000000ull // a window dragged against an edge with nothing that way this long: a display for it there
#define BACK_DEGREES 0.4f     // in the space, this far onto an item and the cursor is in use there again
#define OUT_DEGREES 1.2f      // and coming off one, it starts as far past the edge as the push took it, to this
#define SNAP_DEGREES 1.2f     // a moved item's edges and middle snap to another's this near
#define SNAP_GAP 0.8f         // side by side, snapped this far apart (a neighbour)
#define SNAP_GAP_BELOW 2.2f   // one under another: room for the upper one's bar
#define BAR_GAP 0.9f          // an item's bar (it moves the item): this far under its bottom edge,
#define BAR_TALL 0.55f        // this tall, a fifth of the item wide (4 to 12 degrees)
#define DOT_DEGREES 1.1f      // and right of it the dot that opens its menu, this wide
#define DEG 57.29578f

static const float ACCENT[4] = {79 / 255.0f, 195 / 255.0f, 247 / 255.0f, 1};
// A window's display, by the right-click menu.
static const struct {
    int w, h;
    const char *note;
} RESOLUTIONS[] = {{1280, 720, "720p"},   {1920, 1080, "1080p"},     {1920, 1200, "16:10"}, {2560, 1440, "1440p"},
                   {2560, 1600, "16:10"}, {3440, 1440, "ultrawide"}, {3840, 2160, "4K"}};
#define RESOLUTION_COUNT ((int)(sizeof RESOLUTIONS / sizeof *RESOLUTIONS))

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

// A display's scale must leave it a whole number of points each way, in 120ths (as Wayland's
// fractional scale has them): Hyprland picks a nearby one otherwise. These are the ones from 0.5 to 3
// for [w] x [h] pixels, smallest first.
#define MAX_STOPS 301
static int scale_stops(int w, int h, float *out) {
    int n = 0;
    for (int k = 60; k <= 360; k++)
        if ((w * 120) % k == 0 && (h * 120) % k == 0) out[n++] = (float)k / 120;
    return n;
}

/** The scale for [w] x [h] nearest [s] (as a ratio). */
static float clean_scale(int w, int h, float s) {
    float stops[MAX_STOPS], best = 1;
    int n = scale_stops(w, h, stops);
    for (int i = 0; i < n; i++)
        if (fabsf(logf(stops[i] / s)) < fabsf(logf(best / s))) best = stops[i];
    return best;
}

// ---- the layout ----

// A monitor mirrored, a window on a display of its own (or that display empty), a virtual monitor.
enum { OUTPUT, WINDOW, VIRTUAL };

typedef struct {
    int kind;
    char key[64];          // the output's name, or the window's stable ID
    char cls[64];          // a window's class: finds it again when its ID is gone (another session)
    char title[64];        // and its title then, to choose among windows of one class
    float yaw, pitch;      // its centre, degrees
    float width, distance; // metres; along the curve if curved
    float turn, tilt, roll; // degrees, about its centre: from facing the viewer
    int curved;
    float brightness;      // the user's, 0.2 to 1: its picture's values times this
    int dormant;           // a window from the layout not found (yet): kept, not shown
    uint64_t seek_until;   // looked for until then
    int empty;             // a window's display with no window: the next opened on it fills it
    // A window's own display, or a virtual monitor's (displays.c).
    int px_w, px_h;        // its pixels
    float scale;           // asked of Hyprland
    int free_shape;        // its corners and sides change its shape (and pixels), not only its size
    char disp[16];         // XDESK-n, "" while it has none
    int disp_state;        // DISPLAY_*, as last seen
    int home_ws;           // where its window goes back to, 0 for the first monitor's
    int sent_x, sent_y, sent_w, sent_h;
    float sent_scale;
    uint64_t mismatch_since, opened_at, unfilled_since, away_since;
    int fill_tries;        // times its window was made fullscreen again since its display opened
    int jump_in;           // the cursor onto it once it's open (2: only if a window is still being dragged)
    float jump_u, jump_v;  // where on it
    // Live.
    Capture *cap;
    GLuint tex;
    int tex_w, tex_h, bgr;
    int mips, mipmapped;   // its mipmaps are of the picture now; it's sampled through them (draw_picture)
    float light;           // its picture's mean light (linear, 0 black to 1 all white), -1 before one
    float dim;             // the settings' dimming of it now, as it follows its light (0: not yet)
    int x, y, w, h;        // where Hyprland has it (layout pixels)
    int bar;               // the height of the bar along its top (its sides don't cross there)
    int present, reachable; // Hyprland has it; the cursor can be put on it
    int vacant;            // a window's display without its window on it: drawn empty
    char address[24];
    char name[128];        // the monitor's model, or the window's title
    uint64_t missing_since;
    float shape;           // width over height while a drag changes it, else 0
    float bar_alpha;       // how much of its bar is shown now (it fades in and out)
} Item;

static Item items[MAX_ITEMS];
static int item_count;
static char layout_path[512], layouts_dir[512], mirror_name[64] = "HDMI-A-1";
static float saved_size, saved_distance; // the glasses' size and distance for the desk, 0 if none yet
static float space_zoom = 1;             // host render: how far the space has been zoomed (scale_space)
static int glasses_applied, dirty;
static uint64_t dirty_at, started_at;
static int testing; // XDESK_TEST: offscreen, with someone's desk perhaps running: no displays, no apps

// The settings (S): where new things go, a new display's pixels and scale (a window's, empty or not,
// and a virtual monitor's), whether closing a virtual monitor closes its apps or moves them, and how
// far bright pictures are dimmed.
typedef struct {
    int w, h;
    float scale;
} Shape;
static int place_at_cursor = 1, close_moves_apps;
// The metaspace: off an item's edge into the space, to arrange by the mouse alone (no Alt+Q).
static int metaspace = 1;
// Bright pictures dimmed: white is hard on the eyes in the glasses, dark pictures aren't. Each display
// gives off at most as much light, on average, as a white one shown at DIM_WHITE (a pixel value); a
// darker picture is left alone, a brighter one dimmed to it. Off, gentle, medium, strong.
static const float DIM_WHITE[] = {1, 0.8f, 0.65f, 0.5f};
static const char *DIM_NAMES[] = {"off", "gentle", "medium", "strong"};
#define DIM_LEVELS 4
static int dim_level = 2;
// How a window's or monitor's picture is sampled into the frame (Alt+Shift+F, command filter):
// trilinear, as it always was; XRealDesk's filter, chosen per pixel by how many of the picture's
// pixels fall on it (draw_picture); or that and a sharpen clamped to the pixels around (no halos).
enum { WF_TRILINEAR, WF_SHARP, WF_SHARP_PLUS, WF_COUNT };
static const char *FILTER_IDS[WF_COUNT] = {"trilinear", "sharp", "sharp+"};
static int window_filter = WF_SHARP;
static Shape new_window = {1920, 1200, 1.5f}, new_virtual = {1920, 1200, 1.5f};
static char settings_path[512];

static void load_settings(void) {
    FILE *f = fopen(settings_path, "r");
    if (!f) return;
    char line[256], word[32];
    Shape sh;
    while (fgets(line, sizeof line, f)) {
        if (sscanf(line, "place %31s", word) == 1) place_at_cursor = strcmp(word, "gaze") != 0;
        else if (sscanf(line, "close-virtual %31s", word) == 1) close_moves_apps = !strcmp(word, "move");
        else if (sscanf(line, "off-edge %31s", word) == 1) metaspace = strcmp(word, "stops") != 0;
        else if (sscanf(line, "dim-bright %31s", word) == 1) {
            for (int k = 0; k < DIM_LEVELS; k++)
                if (!strcmp(word, DIM_NAMES[k])) dim_level = k;
        }
        else if (sscanf(line, "window-filter %31s", word) == 1) {
            for (int k = 0; k < WF_COUNT; k++)
                if (!strcmp(word, FILTER_IDS[k])) window_filter = k;
        }
        else if (sscanf(line, "%31s %d %d %f", word, &sh.w, &sh.h, &sh.scale) == 4 && (!strcmp(word, "window") || !strcmp(word, "virtual"))) {
            sh.w = (int)clampf((float)sh.w, 320, 7680) & ~1, sh.h = (int)clampf((float)sh.h, 240, 4320) & ~1;
            sh.scale = clean_scale(sh.w, sh.h, clampf(sh.scale, 0.5f, 3));
            *(word[0] == 'w' ? &new_window : &new_virtual) = sh;
        }
    }
    fclose(f);
}

static void save_settings(void) {
    char dir[512], tmp[600];
    snprintf(dir, sizeof dir, "%s", settings_path);
    char *slash = strrchr(dir, '/');
    if (slash) *slash = 0, mkdir(dir, 0755);
    snprintf(tmp, sizeof tmp, "%s.tmp", settings_path);
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    fprintf(f, "# xdesk settings (the S panel while arranging)\n"
               "place %s\nwindow %d %d %.4g\nvirtual %d %d %.4g\nclose-virtual %s\ndim-bright %s\nwindow-filter %s\noff-edge %s\n",
            place_at_cursor ? "cursor" : "gaze", new_window.w, new_window.h, new_window.scale, new_virtual.w, new_virtual.h, new_virtual.scale,
            close_moves_apps ? "move" : "apps", DIM_NAMES[dim_level], FILTER_IDS[window_filter], metaspace ? "space" : "stops");
    fclose(f);
    rename(tmp, settings_path);
}

/** A display of its own (a window's, empty or not, or a virtual monitor), its pixels and scale ours. */
static int has_display(const Item *it) { return it->kind != OUTPUT; }

static float aspect_of(const Item *it) {
    if (it->shape > 0) return it->shape;
    if (has_display(it) && it->px_w > 0 && it->px_h > 0) return (float)it->px_w / (float)it->px_h;
    if (it->tex_w > 0 && it->tex_h > 0) return (float)it->tex_w / (float)it->tex_h;
    if (it->w > 0 && it->h > 0) return (float)it->w / (float)it->h;
    return 16.0f / 9.0f;
}

/** What the settings' dimming makes of [it] as its picture is now: a gain on its pixel values that
 * keeps the light it gives off within a white one's at the level (a value v gives off about v^2.2 of
 * white's light). Its own brightness goes on top, so each step of that is seen. */
static float dim_target(const Item *it) {
    float cap = powf(DIM_WHITE[dim_level], 2.2f);
    return it->light > cap ? powf(cap / it->light, 1 / 2.2f) : 1;
}

/** What [it]'s picture's values are multiplied by now: its brightness, and the dimming. */
static float gain_of(const Item *it) { return it->brightness * (it->dim > 0 ? it->dim : 1); }

/** A curved item's radius: its middle's distance from the line straight up through the eyes, which
 * everything curved bends round (so a row of them at one distance is one curve, however wide each). */
static float radius_of(const Item *it) { return it->curved ? it->distance * cosf((it->pitch + home) / DEG) : it->distance; }

/** An item in the world: its centre, its right, up and facing (unit; the facing points away from the
 * viewer), the level way out from the line up through the eyes to its centre, half its width and
 * height, and the curve's radius (metres). */
typedef struct {
    float c[3], r[3], u[3], n[3], o[3];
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
    s->o[0] = sinf(it->yaw / DEG), s->o[1] = 0, s->o[2] = -cosf(it->yaw / DEG);
    cross3(s->r, s->n, s->u);
    // About its centre: turned on its up (+: its right edge away), then tilted on its right (+: its
    // top away), then rolled on its facing (+: clockwise as seen). Curved, only tilted: its middle's
    // up stays in the upright plane through the eyes, to be swept round them.
    if (it->turn != 0 && !it->curved) turn_pair(s->r, s->n, it->turn);
    if (it->tilt != 0) turn_pair(s->u, s->n, it->tilt);
    if (it->roll != 0 && !it->curved) turn_pair(s->u, s->r, it->roll);
    s->hw = it->width / 2, s->hh = s->hw / aspect_of(it), s->distance = radius_of(it), s->curved = it->curved;
}

/** The world point [x] across (along the curve, if curved) and [y] up from the centre, metres; and
 * the surface's right there (the curve's tangent). Curved, it's the line up its middle (as tilted)
 * swept [x] round the line up through the eyes: a cylinder, or tilted a cone, whatever its size. */
static void surface_point(const Surface *s, float x, float y, float *p, float *right) {
    if (!s->curved) {
        for (int i = 0; i < 3; i++) {
            p[i] = s->c[i] + x * s->r[i] + y * s->u[i];
            if (right) right[i] = s->r[i];
        }
        return;
    }
    float th = x / s->distance, cs = cosf(th), sn = sinf(th), q[3];
    for (int i = 0; i < 3; i++) q[i] = s->c[i] + y * s->u[i];
    float out = dot3(q, s->o), side = dot3(q, s->r);
    for (int i = 0; i < 3; i++) {
        float o = cs * s->o[i] + sn * s->r[i], r = cs * s->r[i] - sn * s->o[i];
        p[i] = out * o + side * r + (i == 1 ? q[1] : 0);
        if (right) right[i] = r;
    }
}

/** Where ray [d] (unit, from the middle of the head) meets the surface: metres across (along the
 * curve) and up from its centre, and how far along the ray. */
static int surface_hit(const Surface *s, const float *d, float *x, float *y, float *t) {
    float along;
    if (!s->curved) {
        float cn = dot3(s->c, s->n), dn = dot3(d, s->n);
        if (dn < 1e-3f || cn <= 0) return 0;
        along = cn / dn;
        float q[3] = {d[0] * along - s->c[0], d[1] * along - s->c[1], d[2] * along - s->c[2]};
        *x = dot3(q, s->r), *y = dot3(q, s->u);
    } else {
        // Swept round the line up through the eyes, which the ray starts on: in the upright plane
        // through the ray and that line, the ray and the item's middle line cross once.
        float dh = hypotf(d[0], d[2]), cr = dot3(s->c, s->o), ur = dot3(s->u, s->o), det = ur * d[1] - dh * s->u[1];
        if (fabsf(det) < 1e-6f) return 0;
        along = (ur * s->c[1] - cr * s->u[1]) / det;
        float th = atan2f(d[0] * s->r[0] + d[2] * s->r[2], d[0] * s->o[0] + d[2] * s->o[2]);
        if (along <= 0 || fabsf(th) > 3.0f) return 0;
        *x = th * s->distance, *y = (dh * s->c[1] - d[1] * cr) / det;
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

/** Its width as an angle at the eye, radians (curved, about: its arc over its distance); and the
 * width that makes an angle, at a distance. */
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

/** The items and the zoom, as the layout file has them. */
static void write_items(FILE *f) {
    fprintf(f, "# xdesk layout (degrees, metres). output: name yaw pitch width distance curved turn tilt roll brightness\n"
               "# window: stableID class title yaw pitch width distance curved pixels-wide pixels-high scale free-shape turn tilt roll brightness home-workspace\n"
               "# empty (a window's display, empty) and virtual (a virtual monitor): as a window, from yaw on\n");
    if (space_zoom != 1) fprintf(f, "zoom %.4f\n", space_zoom);
    for (int i = 0; i < item_count; i++) {
        Item *it = &items[i];
        if (it->kind == OUTPUT) {
            fprintf(f, "output %s %.2f %.2f %.3f %.3f %d %.1f %.1f %.1f %.2f\n", it->key, it->yaw, it->pitch, it->width, it->distance, it->curved,
                    it->turn, it->tilt, it->roll, it->brightness);
        } else if (it->kind == VIRTUAL || (it->empty && !it->cls[0])) {
            // An empty one that came from a window not found keeps its class: its app is looked for next time.
            fprintf(f, "%s %.2f %.2f %.3f %.3f %d %d %d %.4g %d %.1f %.1f %.1f %.2f\n", it->kind == VIRTUAL ? "virtual" : "empty", it->yaw, it->pitch,
                    it->width, it->distance, it->curved, it->px_w, it->px_h, it->scale, it->free_shape, it->turn, it->tilt, it->roll, it->brightness);
        } else {
            fprintf(f, "window %s %s %s %.2f %.2f %.3f %.3f %d %d %d %.4g %d %.1f %.1f %.1f %.2f %d\n", it->key, it->cls[0] ? it->cls : "-",
                    it->title[0] ? it->title : "-", it->yaw, it->pitch, it->width, it->distance, it->curved, it->px_w, it->px_h,
                    it->scale, it->free_shape, it->turn, it->tilt, it->roll, it->brightness, it->home_ws);
        }
    }
}

static void save_layout(void) {
    char tmp[600];
    snprintf(tmp, sizeof tmp, "%s.tmp", layout_path);
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    if (saved_size > 0) fprintf(f, "glasses %.3f %.2f\n", saved_size, saved_distance);
    write_items(f);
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
    it->distance = DEFAULT_DISTANCE, it->brightness = 1, it->light = -1, it->curved = 1; // round the eyes, as all of a row
    it->width = width_for(it->curved, 50 / DEG, DEFAULT_DISTANCE);
    const Shape *shape = kind == VIRTUAL ? &new_virtual : &new_window;
    it->px_w = shape->w, it->px_h = shape->h, it->scale = clean_scale(shape->w, shape->h, shape->scale);
    // A monitor is mirrored from the start; a window once it has its display.
    if (kind == OUTPUT) it->cap = capture_output(key);
    return it;
}

static void forget_index(int i);
static void close_display(Item *it, int close_apps);
static const char *kt(Action a);

/** Item [i] out of the space; its display's windows asked to close first if [close_apps]. */
static void remove_item_closing(int i, int close_apps) {
    Item *it = &items[i];
    close_display(it, close_apps);
    if (it->cap) capture_stop(it->cap);
    if (it->tex) glDeleteTextures(1, &it->tex);
    memmove(&items[i], &items[i + 1], sizeof *items * (size_t)(item_count - i - 1));
    item_count--;
    forget_index(i);
    touch();
}

static void remove_item(int i) { remove_item_closing(i, 0); }

/** A layout file's item line into [it] (zeroed first; a window is dormant until found): 1, else 0. */
static int parse_item(const char *line, Item *it) {
    char kind[16], key[64], cls[64] = "-", title[64] = "-";
    float yaw, pitch, width, distance, scale = 1, turn = 0, tilt = 0, roll = 0, bright = 1;
    int curved = 0, pw = DISPLAY_W, ph = DISPLAY_H, free_shape = 0, home_ws = 0;
    memset(it, 0, sizeof *it);
    if (sscanf(line, "%15s", kind) < 1 || kind[0] == '#') return 0;
    if ((!strcmp(kind, "empty") || !strcmp(kind, "virtual")) &&
        sscanf(line, "%*s %f %f %f %f %d %d %d %f %d %f %f %f %f", &yaw, &pitch, &width, &distance, &curved, &pw, &ph, &scale, &free_shape, &turn,
               &tilt, &roll, &bright) >= 9) {
        it->kind = kind[0] == 'v' ? VIRTUAL : WINDOW, it->empty = kind[0] == 'e';
        snprintf(key, sizeof key, "%s", "");
    } else if (sscanf(line, "%15s %63s", kind, key) < 2) {
        return 0;
    } else if (!strcmp(kind, "output") &&
        sscanf(line, "%*s %*s %f %f %f %f %d %f %f %f %f", &yaw, &pitch, &width, &distance, &curved, &turn, &tilt, &roll, &bright) >= 4) {
        it->kind = OUTPUT;
    } else if (!strcmp(kind, "window") && sscanf(line, "%*s %*s %63s %63s %f %f %f %f %d %d %d %f %d %f %f %f %f %d", cls, title, &yaw, &pitch, &width,
                                                 &distance, &curved, &pw, &ph, &scale, &free_shape, &turn, &tilt, &roll, &bright, &home_ws) >= 11) {
        it->kind = WINDOW, it->dormant = 1, it->home_ws = home_ws > 0 ? home_ws : 0;
    } else if (!strcmp(kind, "window") && sscanf(line, "%*s %*s %63s %f %f %f %f", cls, &yaw, &pitch, &width, &distance) == 5) {
        it->kind = WINDOW, it->dormant = 1; // before windows had displays
        snprintf(title, sizeof title, "-");
    } else {
        return 0;
    }
    snprintf(it->key, sizeof it->key, "%s", key);
    if (strcmp(cls, "-") && !it->empty) snprintf(it->cls, sizeof it->cls, "%s", cls);
    if (strcmp(title, "-") && !it->empty) snprintf(it->title, sizeof it->title, "%s", title);
    it->yaw = wrap(yaw), it->pitch = clampf(pitch, -MAX_PITCH, MAX_PITCH);
    it->distance = clampf(distance, MIN_DISTANCE, MAX_DISTANCE), it->width = fmaxf(0.02f, width);
    it->turn = clampf(turn, -MAX_TURN, MAX_TURN), it->tilt = clampf(tilt, -MAX_TURN, MAX_TURN), it->roll = wrap(roll);
    it->curved = curved != 0, it->brightness = clampf(bright, BRIGHTNESS_MIN, 1), it->light = -1;
    it->px_w = (int)clampf((float)pw, 320, 7680) & ~1, it->px_h = (int)clampf((float)ph, 240, 4320) & ~1;
    it->scale = clean_scale(it->px_w, it->px_h, clampf(scale, 0.5f, 3)), it->free_shape = free_shape != 0;
    return 1;
}

/** Where [from] is and how it's shaped, onto [it]. */
static void place_as(Item *it, const Item *from) {
    it->yaw = from->yaw, it->pitch = from->pitch, it->width = from->width, it->distance = from->distance;
    it->turn = from->turn, it->tilt = from->tilt, it->roll = from->roll, it->curved = from->curved, it->brightness = from->brightness;
    if (has_display(it)) it->px_w = from->px_w, it->px_h = from->px_h, it->scale = from->scale, it->free_shape = from->free_shape;
}

/** An item from a layout file into the space. */
static Item *adopt(const Item *from) {
    Item *it = add_item(from->kind, from->key, from->cls[0] ? from->cls : NULL);
    if (!it) return NULL;
    snprintf(it->title, sizeof it->title, "%s", from->title);
    place_as(it, from);
    it->dormant = from->dormant, it->empty = from->empty, it->home_ws = from->home_ws;
    return it;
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
        float size, metres, z;
        Item parsed;
        if (sscanf(line, "glasses %f %f", &size, &metres) == 2) saved_size = size, saved_distance = metres;
        else if (sscanf(line, "zoom %f", &z) == 1) space_zoom = clampf(z, ZOOM_MIN, ZOOM_MAX);
        else if (parse_item(line, &parsed)) {
            Item *it = adopt(&parsed);
            if (it) it->seek_until = started_at + RESTORE_NS;
        }
    }
    fclose(f);
    printf("layout from %s: %d items\n", layout_path, item_count);
}

// ---- Hyprland: polled on a thread of its own; the cursor every 8 ms, the focused window every 32 ms
// (with the cursor then: a window being dragged goes with it), the rest every 250 ms ----

static pthread_mutex_t hy_lock = PTHREAD_MUTEX_INITIALIZER;
static HyprMonitor hy_monitors[HYPR_MAX_MONITORS];
static HyprWindow hy_windows[HYPR_MAX_WINDOWS];
static int hy_monitor_count, hy_window_count, hy_layout_ok, hy_cursor_x, hy_cursor_y, hy_cursor_ok;
static uint64_t hy_layout_at;
static HyprWindow hy_active;
static int hy_active_cx, hy_active_cy, hy_active_seq; // the cursor when it was read, and which reading
// Asked of the thread: focus a window (or a monitor), then put the cursor somewhere.
static char want_focus[24], want_focus_monitor[16];
static int want_warp, want_warp_x, want_warp_y;
static uint64_t want_warp_at;

static void *hypr_thread(void *arg) {
    (void)arg;
    static HyprMonitor mons[HYPR_MAX_MONITORS];
    static HyprWindow wins[HYPR_MAX_WINDOWS];
    uint64_t next_layout = 0;
    int hands_off = getenv("XDESK_TEST") != NULL; // offscreen tests: the real cursor is someone's
    for (unsigned turn = 0;; turn++) {
        pthread_mutex_lock(&hy_lock);
        char focus[24], focus_monitor[16];
        memcpy(focus, want_focus, sizeof focus);
        memcpy(focus_monitor, want_focus_monitor, sizeof focus_monitor);
        want_focus[0] = want_focus_monitor[0] = 0;
        int warp = want_warp && now_ns() >= want_warp_at, wx = want_warp_x, wy = want_warp_y;
        if (warp) want_warp = 0;
        pthread_mutex_unlock(&hy_lock);
        if (focus[0] && !hands_off) hypr_focus_window(focus);
        if (focus_monitor[0] && !hands_off) hypr_focus_monitor(focus_monitor);
        if (warp && !hands_off) hypr_move_cursor(wx, wy);
        if (focus[0] || focus_monitor[0] || warp) next_layout = 0; // what that changed, at once
        int x, y, ok = hypr_cursor(&x, &y) == 0;
        HyprWindow active;
        int got_active = ok && turn % 4 == 0 && hypr_active(&active) == 0;
        int nm = -1, nw = -1;
        if (now_ns() >= next_layout) {
            nm = hypr_monitors(mons, HYPR_MAX_MONITORS);
            nw = hypr_windows(wins, HYPR_MAX_WINDOWS);
            if (nm > 0) hypr_layers_up(mons, nm);
            next_layout = now_ns() + LAYOUT_POLL_NS;
        }
        pthread_mutex_lock(&hy_lock);
        if (ok) hy_cursor_x = x, hy_cursor_y = y;
        hy_cursor_ok = ok;
        if (got_active) hy_active = active, hy_active_cx = x, hy_active_cy = y, hy_active_seq++;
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
        if (items[i].kind == kind && !items[i].dormant && !items[i].empty && !strcmp(items[i].key, key)) return 1;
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

/** Where item [it]'s display's windows wait out of sight while xdesk isn't running: a virtual
 * monitor's on one of its own, by its place among them (the layout keeps their order). */
static void park_of(const Item *it, char *out, size_t cap) {
    int k = 0;
    for (const Item *o = items; o <= it; o++) k += o->kind == VIRTUAL;
    if (it->kind == VIRTUAL) snprintf(out, cap, "xdesk-v%d", k);
    else snprintf(out, cap, "xdesk");
}

/** Each display's place: the first one's left edge on the monitors' right edge (lan-mouse puts no
 * strip on a left edge that meets a right edge), each next one's on the one before's, and each
 * lower than the one before by a gap, so no two share an edge the cursor could cross by itself.
 * An empty display and a virtual monitor are opened without a window. */
static void place_displays(void) {
    if (testing) return;
    int right = 0, bottom = 0;
    for (int i = 0; i < monitor_count; i++)
        if (!is_display(monitors[i].name)) {
            right = monitors[i].x + monitors[i].w > right ? monitors[i].x + monitors[i].w : right;
            bottom = monitors[i].y + monitors[i].h > bottom ? monitors[i].y + monitors[i].h : bottom;
        }
    int x = right, y = bottom + DISPLAY_GAP;
    for (int i = 0; i < item_count; i++) {
        Item *it = &items[i];
        if (!has_display(it) || it->dormant) continue;
        if (!it->disp[0] && (it->empty || it->kind == VIRTUAL)) name_display(it), it->disp_state = DISPLAY_NONE;
        if (!it->disp[0]) continue;
        int lw = (int)roundf((float)it->px_w / it->scale), lh = (int)roundf((float)it->px_h / it->scale);
        DisplaySpec s = {.w = it->px_w, .h = it->px_h, .scale = it->scale, .x = x, .y = y, .desktop = it->kind == VIRTUAL};
        snprintf(s.name, sizeof s.name, "%s", it->disp);
        snprintf(s.address, sizeof s.address, "%s", it->empty ? "" : it->address);
        if (it->kind == VIRTUAL) park_of(it, s.park, sizeof s.park); // its windows from the last run
        x += lw, y += lh + DISPLAY_GAP;
        if (!s.address[0] && it->kind == WINDOW && !it->empty) continue;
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

static void close_display(Item *it, int close_apps) {
    if (!has_display(it) || !it->disp[0]) return;
    if (it->cap) capture_stop(it->cap), it->cap = NULL;
    // A virtual monitor's windows go to the first monitor, unless closed.
    if (!testing) displays_close(it->disp, it->present && !it->empty ? it->address : "", it->kind == VIRTUAL ? 0 : it->home_ws, close_apps);
    it->disp[0] = 0, it->disp_state = DISPLAY_NONE, it->reachable = 0;
    it->sent_x = it->sent_y = it->sent_w = it->sent_h = 0, it->sent_scale = 0;
}

/** A window found for item [it]: its display asked for. */
static void give_display(Item *it, const HyprWindow *w) {
    window_fields(it, w);
    it->dormant = 0, it->missing_since = 0;
    int home = home_of(w);
    if (home > 0 || w->workspace >= 0) it->home_ws = home; // found waiting out of sight: its home from the layout
    name_display(it);
    it->disp_state = DISPLAY_NONE;
}

/** Windows from the layout, looked for by their ID and then by class (and title) for a while; one not
 * found by then is an empty display, where it was (its class kept: looked for again next run). */
static void find_dormant(void) {
    uint64_t now = now_ns();
    for (int i = 0; i < item_count; i++) {
        Item *it = &items[i];
        if (it->kind != WINDOW || !it->dormant) continue;
        if (now > it->seek_until) {
            printf("layout: no window for %s (%s): an empty display there\n", it->key, it->cls[0] ? it->cls : "?");
            it->dormant = 0, it->empty = 1, it->disp_state = DISPLAY_NONE;
            continue;
        }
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

/** A window's display with no window now (it closed, or went elsewhere): empty, for the next. */
static void make_empty(Item *it) {
    it->empty = 1, it->vacant = 1;
    it->key[0] = it->cls[0] = it->title[0] = it->address[0] = 0;
    it->missing_since = it->away_since = it->unfilled_since = 0, it->fill_tries = 0, it->home_ws = 0;
    snprintf(it->name, sizeof it->name, "Empty");
    if (!testing && it->disp[0]) displays_fill(it->disp, "");
    touch();
}

/** A window on display [m] that no item has (opened there): the one used last, or NULL. */
static const HyprWindow *newcomer(const HyprMonitor *m) {
    const HyprWindow *best = NULL;
    for (int k = 0; k < window_count; k++) {
        const HyprWindow *w = &windows[k];
        if (w->monitor != m->id || w->workspace != m->workspace || !w->mapped || w->hidden || !w->stable[0] || !strcmp(w->cls, "xdesk")) continue;
        if (!in_space(WINDOW, w->stable) && (!best || w->focus_history < best->focus_history)) best = w;
    }
    return best;
}

/** Window [w], opened on item [it]'s display, is its window now: it fills the display. */
static void fill_with(Item *it, const HyprWindow *w) {
    printf("%s: window %s (%s) opened on it fills it\n", it->disp, w->stable, w->cls);
    snprintf(it->key, sizeof it->key, "%s", w->stable);
    it->cls[0] = it->title[0] = 0;
    window_fields(it, w);
    it->empty = 0, it->vacant = 0, it->present = 1;
    it->missing_since = it->away_since = it->unfilled_since = 0, it->fill_tries = 0, it->home_ws = 0;
    if (!testing) displays_fill(it->disp, w->address);
    char t[200];
    snprintf(t, sizeof t, "On its display: %.80s", w->title[0] ? w->title : w->cls);
    app_toast(t);
    touch();
}

// A window being dragged (Hyprland's move: Super and the mouse, or its title bar). Hyprland doesn't
// say so: the focused window is seen going where the cursor goes, and it's let go when the cursor
// moves without it, or it moves alone (Hyprland put it back in its tiles), or another is focused.
static int window_dragged;
static HyprWindow seen_active;
static int seen_cx, seen_cy, seen_seq;

static void watch_drag(const HyprWindow *w, int cx, int cy, int seq) {
    if (seq == seen_seq) return;
    int same = seen_seq && w->address[0] && !strcmp(w->address, seen_active.address), was = window_dragged;
    int dcx = cx - seen_cx, dcy = cy - seen_cy, dwx = w->x - seen_active.x, dwy = w->y - seen_active.y;
    if (!same || (window_dragged && !w->floating)) window_dragged = 0;
    else if (abs(dcx) + abs(dcy) >= 6) window_dragged = abs(dwx - dcx) <= 12 && abs(dwy - dcy) <= 12; // Hyprland's own snapping, a little
    else if (abs(dwx) + abs(dwy) >= 3) window_dragged = 0;
    if (window_dragged != was) printf("%s\n", window_dragged ? "a window dragged" : "the window let go");
    seen_active = *w, seen_cx = cx, seen_cy = cy, seen_seq = seq;
}

/** Hyprland's news into the items: where each is, whether it can be used; closed windows leave
 * their displays empty, and a window opened on an empty one fills it. */
static void sync_items(void) {
    pthread_mutex_lock(&hy_lock);
    monitor_count = hy_monitor_count, window_count = hy_window_count, layout_ok = hy_layout_ok, layout_at = hy_layout_at;
    memcpy(monitors, hy_monitors, sizeof *monitors * (size_t)monitor_count);
    memcpy(windows, hy_windows, sizeof *windows * (size_t)window_count);
    cursor_x = hy_cursor_x, cursor_y = hy_cursor_y, cursor_ok = hy_cursor_ok;
    HyprWindow active = hy_active;
    int active_cx = hy_active_cx, active_cy = hy_active_cy, active_seq = hy_active_seq;
    pthread_mutex_unlock(&hy_lock);
    watch_drag(&active, active_cx, active_cy, active_seq);
    if (!layout_ok) return;
    glasses_monitor_known = 0;
    for (int i = 0; i < monitor_count; i++)
        if (strstr(monitors[i].description, "XREAL")) glasses_monitor = monitors[i], glasses_monitor_known = 1;
    find_dormant();
    uint64_t now = now_ns();
    static int unparked;
    if (!unparked && now > started_at + RESTORE_NS + UNPARK_AFTER_NS && !testing) {
        unparked = 1;
        displays_unpark_rest(); // what waited out of sight since the last run and nothing took back
    }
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
        const HyprWindow *w = it->kind == WINDOW && !it->empty ? window_by_stable(it->key) : NULL;
        if (it->kind == VIRTUAL) {
            snprintf(it->name, sizeof it->name, "Virtual monitor%s%s", it->disp[0] ? " " : "", it->disp);
        } else if (it->empty) {
            snprintf(it->name, sizeof it->name, "Empty");
        } else if (w) {
            it->present = 1, it->missing_since = 0;
            window_fields(it, w);
        } else if (!it->missing_since) {
            it->missing_since = now;
        }
        if (!it->empty && it->missing_since && now - it->missing_since > MISSING_NS) {
            if (it->disp_state != DISPLAY_OPEN) {
                printf("window %s closed: out of the space\n", it->key);
                remove_item(i);
                continue;
            }
            printf("window %s closed: its display stays, empty\n", it->key);
            make_empty(it);
        }
        it->vacant = it->kind == WINDOW && (it->empty || !w);
        if (!it->disp[0]) continue;
        int state = displays_state(it->disp);
        if (it->disp_state == DISPLAY_OPENING && state == DISPLAY_NONE) state = DISPLAY_OPENING; // queued
        if (state == DISPLAY_FAILED) {
            app_toast(it->kind == WINDOW && !it->empty ? "Hyprland wouldn't give that window a display of its own" : "Hyprland wouldn't make that display");
            it->disp[0] = 0, it->disp_state = DISPLAY_NONE;
            remove_item(i);
            continue;
        }
        if (state == DISPLAY_OPEN && it->disp_state != DISPLAY_OPEN) {
            if (it->cap) capture_stop(it->cap);
            it->cap = capture_output(it->disp);
            it->fill_tries = 0, it->unfilled_since = 0;
        }
        it->disp_state = state;
        const HyprMonitor *m = monitor_named(it->disp);
        if (m && state == DISPLAY_OPEN) {
            it->present = 1, it->reachable = 1;
            it->x = m->x, it->y = m->y, it->w = m->w, it->h = m->h, it->bar = m->reserved_top;
            if (it->kind == WINDOW) {
                int on = w && w->monitor == m->id;
                // No window of its own on it, and one opened there (the cursor on it, an app started):
                // that one fills it.
                const HyprWindow *n = on ? NULL : newcomer(m);
                if (n) fill_with(it, n), w = n, on = 1;
                // Its window moved off it by hand, and not back after a while: no longer the display's.
                if (w && !on) {
                    if (!it->away_since) it->away_since = now;
                    else if (now - it->away_since > MISSING_NS) {
                        printf("window %s moved off %s: the display stays, empty\n", it->key, it->disp);
                        make_empty(it);
                        w = NULL;
                    }
                } else {
                    it->away_since = 0;
                }
                it->vacant = !on;
                // Its window fullscreen there, over the bar (which fades out); made so again if it left
                // that (a few times: not a fight with someone who wants it otherwise).
                int filled = on && w->fullscreen == 2;
                if (filled || !on) it->bar = 0;
                if (filled || !on) it->unfilled_since = 0;
                else if (!it->unfilled_since) it->unfilled_since = now;
                else if (now - it->unfilled_since > MISMATCH_NS && it->fill_tries < 3) {
                    displays_fill(it->disp, it->address);
                    it->fill_tries++, it->unfilled_since = 0;
                }
            }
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
            displays_close(it->disp, "", 0, 0);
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
static int lens_pad; // how far past the picture's edges the frame is drawn, px (app_pad)
static GlassesState glasses;

void app_home_pitch(float degrees) { home = degrees; }

// Host render: the glasses show each pixel where the record says it is, so the picture spans the
// displays' own angle; a zoom or another size would only move its edges.
static int host_render;

void app_host_render(void) { host_render = 1; }

float app_tan_x(void) { return host_render ? base_tan_x : (glasses.known ? glasses.tan_x : base_tan_x) / zoom; }

/** Screen pixel of world direction [d], with the head as last drawn, on the picture or past its
 * edges; 0 if not ahead. */
static int project_ahead(const float *d, float *px, float *py) {
    float tx = app_tan_x(), ty = tx * (float)view_h / (float)view_w;
    float vx = head[0] * d[0] + head[3] * d[1] + head[6] * d[2];
    float vy = head[1] * d[0] + head[4] * d[1] + head[7] * d[2];
    float vz = head[2] * d[0] + head[5] * d[1] + head[8] * d[2];
    if (vz > -0.02f) return 0;
    *px = (vx / -vz / tx + 1) / 2 * (float)view_w, *py = (1 - vy / -vz / ty) / 2 * (float)view_h;
    return 1;
}

/** Screen pixel of world direction [d]; 0 if behind or off screen. */
static int project(const float *d, float *px, float *py) {
    return project_ahead(d, px, py) && *px >= 0 && *px < view_w && *py >= 0 && *py < view_h;
}

static void gaze(float *d) { d[0] = -head[2], d[1] = -head[5], d[2] = -head[8]; }

/** World direction [d] brought into view, if it isn't: onto the picture's edge nearest it, [margin]
 * pixels in (where the viewer looks, if it's behind). */
static void into_view(float *d, float margin) {
    float x, y;
    if (project(d, &x, &y)) return;
    if (!project_ahead(d, &x, &y)) {
        gaze(d);
        return;
    }
    float tx = app_tan_x(), ty = tx * (float)view_h / (float)view_w;
    x = clampf(x, margin, (float)view_w - margin), y = clampf(y, margin, (float)view_h - margin);
    float vx = (2 * x / (float)view_w - 1) * tx, vy = (1 - 2 * y / (float)view_h) * ty, vz = -1;
    // Head to world: the rotation (row-major) times the head's direction.
    d[0] = head[0] * vx + head[1] * vy + head[2] * vz;
    d[1] = head[3] * vx + head[4] * vy + head[5] * vz;
    d[2] = head[6] * vx + head[7] * vy + head[8] * vz;
    float n = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    for (int k = 0; k < 3; k++) d[k] /= n;
}

// ---- the mouse ----

enum { USE, ARRANGE };
enum { NONE, PRESS, MOVE, RESIZE, MOVE_ALL, SLIDE, PANEL_MOVE, DRAW, ORIENT };
enum { LEFT, RIGHT, TOP, BOTTOM };
static int mode = USE;
static float cursor_yaw, cursor_pitch; // the world cursor, degrees
static int hover = -1, hover_corner = -1, hover_side = -1; // under the world cursor; which corner (0-3) or side
static int drag = NONE, drag_item = -1;
static float drag_px;
static uint64_t last_click_at;
static int last_click_item = -1;
static float offset_yaw, offset_pitch;
static Binding held;   // what holds MOVE_ALL: letting it go ends it
// A resize keeps the opposite corner (or side) where it was, on the item as it was at the press.
static Surface drag_frame;
static float drag_fx, drag_fy, drag_hw, drag_hh, drag_width0;
static int drag_sx, drag_sy, drag_px_w0;
// The metaspace: arranging because the cursor went off item [space_from] at [space_from_u, _v], by
// the mouse alone; back in use as soon as it's on an item again.
static int in_meta, space_from = -1, edges_ready, space_hinted;
static float space_from_u, space_from_v;
static float trap_push, trap_along; // pushes onto xdesk's own output past an item's edge, added up
static uint64_t trap_push_at;
static int trap_edge;
static int bar_hover = -1, dot_hover = -1; // the item whose bar or dot is under the world cursor
static int orienting = -1;   // the item whose bar turns and tilts it, not moves it (its menu)
static int snap_x = -1, snap_y = -1; // what a moved item snapped to, across and up and down
static float draw_yaw0, draw_pitch0, draw_distance; // a new display being drawn: where it started
static float space_rate; // degrees the world cursor goes per pixel the mouse does: as on the item it came off
// Use: the item the real cursor is on and where.
static int desk_item = -1, warp_item = -1, prev_ok, prev_x, prev_y, focus_item = -1;
static float desk_u = 0.5f, desk_v = 0.5f;
static uint64_t warp_at, focus_at, rescued_at, monitor_focus_at;
// The right-click menu: pages of rows, hung where it was opened.
enum { PAGE_MAIN, PAGE_RESOLUTION, PAGE_SCALE, PAGE_BRIGHTNESS };
enum { M_NONE, M_PAGE, M_BACK, M_RESOLUTION, M_FREE, M_SCALE_HEAD, M_SLIDER, M_CURVE, M_SQUARE, M_OUT, M_BRIGHTNESS, M_ORIENT, M_WALL };
#define MAX_ROWS 20
typedef struct {
    char text[200];
    int action, value;
} Row;
static Row menu[MAX_ROWS];
static int menu_rows, menu_item = -1, menu_hover = -1, menu_page;
static float menu_anchor[3], menu_rect[MAX_ROWS][4];
static float slide_scale, slider_x0, slider_w; // the scale page: its value while dragged; the track, screen pixels
static void slide_motion(void);
// The panels: the keys or the saved layouts, one at a time (panels below).
enum { P_NONE, P_KEYS, P_LAYOUTS, P_SETTINGS };
static int panel_kind;
static Item panel_item; // where it hangs, and its shape: drawn and aimed at as an item is
static int panel_at(const float *d);
static void panel_press(void);
static void panel_open(int kind);
static void panel_close(void);
static int panel_key(const SDL_Event *e);
static void panel_text(const char *text);
static void (*command_handler)(const char *);

void app_set_command_handler(void (*handler)(const char *)) { command_handler = handler; }

/** Item [i] left: the indices that pointed at it point nowhere, the ones after it move down. */
static void forget_index(int i) {
    int *refs[] = {&hover, &drag_item, &desk_item, &warp_item, &menu_item, &last_click_item, &focus_item,
                   &space_from, &orienting, &bar_hover, &dot_hover, &snap_x, &snap_y};
    for (int k = 0; k < (int)(sizeof refs / sizeof *refs); k++) {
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
        if (near < 0 && has_display(&items[i]) && items[i].free_shape) {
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
 * below, so a throw up to the bar stays on the bar). 1 if there was one. With the metaspace, only a
 * window being dragged goes across so (it goes with the cursor); the cursor goes through the space. */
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

// ---- the metaspace: off an item's edge into the space, arranging by the mouse alone ----

static void enter_space(int i, int edge, float along);
static void space_motion(float dx, float dy);

static float smooth(float e0, float e1, float x) {
    float t = clampf((x - e0) / (e1 - e0), 0, 1);
    return t * t * (3 - 2 * t);
}

/** The output an item is seen on: a monitor's own, or a window's display (or a virtual monitor). */
static const char *output_of(const Item *it) { return it->kind == OUTPUT ? it->key : it->disp; }

/** The item on output [name] (the one in use, if it's that), or -1. */
static int item_on_output(const char *name) {
    if (desk_item >= 0 && desk_item < item_count && !strcmp(output_of(&items[desk_item]), name)) return desk_item;
    for (int i = 0; i < item_count; i++)
        if (items[i].reachable && !items[i].dormant && !strcmp(output_of(&items[i]), name)) return i;
    return -1;
}

/** 1 if another output meets monitor [m] along its [edge] in Hyprland's layout: the cursor goes on there. */
static int next_to(const HyprMonitor *m, int edge) {
    for (int k = 0; k < monitor_count; k++) {
        const HyprMonitor *o = &monitors[k];
        if (o == m) continue;
        int across = o->y < m->y + m->h && o->y + o->h > m->y, updown = o->x < m->x + m->w && o->x + o->w > m->x;
        if ((edge == LEFT && across && o->x + o->w == m->x) || (edge == RIGHT && across && o->x == m->x + m->w) ||
            (edge == TOP && updown && o->y + o->h == m->y) || (edge == BOTTOM && updown && o->y == m->y + m->h))
            return 1;
    }
    return 0;
}

/** The output beyond monitor [m]'s [edge] in Hyprland's layout (its description), or "". */
static const char *monitor_next_to(const HyprMonitor *m, int edge) {
    for (int k = 0; k < monitor_count; k++) {
        const HyprMonitor *o = &monitors[k];
        if (o == m) continue;
        int across = o->y < m->y + m->h && o->y + o->h > m->y, updown = o->x < m->x + m->w && o->x + o->w > m->x;
        if ((edge == LEFT && across && o->x + o->w == m->x) || (edge == RIGHT && across && o->x == m->x + m->w) ||
            (edge == TOP && updown && o->y + o->h == m->y) || (edge == BOTTOM && updown && o->y == m->y + m->h))
            return o->description;
    }
    return "";
}

/** The edge strips the metaspace needs (edges.h): every edge of an item's output with nothing next to
 * it in Hyprland's layout, where the cursor stops, but where another program has a strip already
 * (lan-mouse's, to another computer). Along a bar at the top it's slow: what's left of a throw up to
 * the bar's widgets isn't a push (and a click on the strip is the bar's, edges.c). */
static int edges_wanted(EdgeSpec *want) {
    memset(want, 0, sizeof *want * MAX_ITEMS);
    int n = 0;
    for (int i = 0; metaspace && layout_ok && i < item_count; i++) {
        const Item *it = &items[i];
        const char *out = output_of(it);
        const HyprMonitor *m = out[0] ? monitor_named(out) : NULL;
        if (!it->reachable || it->dormant || !m) continue;
        int edges = 0;
        for (int e = LEFT; e <= BOTTOM; e++)
            if (!(m->edges_taken >> e & 1) && !next_to(m, e)) edges |= 1 << e;
        if (!edges) continue;
        snprintf(want[n].output, sizeof want[n].output, "%.31s", out);
        want[n].slow = it->bar ? 1 << TOP : 0;
        want[n++].edges = edges;
    }
    return n;
}

static void want_edges(void) {
    EdgeSpec want[MAX_ITEMS];
    if (edges_ready) edges_set(want, edges_wanted(want));
}

/** An item's bar (it moves the item) and dot (its menu), in its surface's metres from its centre (x
 * across, y up): the bar's middle, half its width and height; the dot's middle and radius; and a
 * degree there, in metres. */
typedef struct {
    float bx, by, bhw, bhh, dx, dy, dr, deg;
} Handles;

static void handles_of(const Item *it, const Surface *s, Handles *h) {
    h->deg = it->distance * tanf(1 / DEG) / zoom;
    h->bhw = clampf(0.1f * degrees_wide(it) * zoom, 2, 6) * h->deg, h->bhh = BAR_TALL / 2 * h->deg;
    h->bx = 0, h->by = -s->hh - (BAR_GAP + BAR_TALL / 2) * h->deg;
    h->dr = DOT_DEGREES / 2 * h->deg, h->dx = h->bhw + 0.8f * h->deg + h->dr, h->dy = h->by;
}

/** The nearest item whose bar or dot is under world direction [d]: into [bar] or [dot], the other -1. */
static void handle_at(const float *d, int *bar, int *dot) {
    float best = 1e9f;
    *bar = *dot = -1;
    for (int i = 0; i < item_count; i++) {
        const Item *it = &items[i];
        Surface s;
        Handles h;
        float x, y, t;
        if (it->dormant) continue;
        surface_of(it, &s);
        if (!surface_hit(&s, d, &x, &y, &t) || t >= best) continue;
        handles_of(it, &s, &h);
        float pad = 0.35f * h.deg; // a little round them grabs them too
        if (fabsf(x - h.bx) < h.bhw + pad && fabsf(y - h.by) < h.bhh + 1.5f * pad) *bar = i, *dot = -1, best = t;
        else if (hypotf(x - h.dx, y - h.dy) < h.dr + pad) *dot = i, *bar = -1, best = t;
    }
}

/** How much of item [it]'s bar shows with the world cursor where it is: all of it near the bar, none
 * from 7 degrees away. */
static float bar_near(const Item *it) {
    Surface s;
    Handles h;
    float d[3], x, y;
    direction(cursor_yaw, cursor_pitch, d);
    surface_of(it, &s);
    if (!surface_hit(&s, d, &x, &y, NULL)) return 0;
    handles_of(it, &s, &h);
    float off = hypotf(fmaxf(0, fabsf(x - h.bx) - h.bhw), fmaxf(0, fabsf(y - h.by) - h.bhh)) / h.deg;
    return 1 - smooth(1.5f, 7, off);
}

/** What of the space is under the world cursor in the metaspace: an item's bar or dot, or a corner
 * (or a free shape's side) to size it by. Its item in hover, else -1. */
static void space_hover(const float *d) {
    handle_at(d, &bar_hover, &dot_hover);
    int corner, side, k = item_at(d, &corner, &side, NULL, NULL);
    hover = bar_hover >= 0 ? bar_hover : dot_hover, hover_corner = hover_side = -1;
    if (hover < 0 && k >= 0 && (corner >= 0 || side >= 0)) hover = k, hover_corner = corner, hover_side = side;
}

/** A candidate snap [delta] degrees away, to [who]: kept in [best], [out] and [snap] if it's the nearest yet. */
static void try_snap(float delta, int who, float *best, float *out, int *snap) {
    if (fabsf(delta) < *best) *best = fabsf(delta), *out = delta, *snap = who;
}

// The curve: whatever is curved bends round the line straight up through the eyes, so everything as
// far from that line and tilted alike is on one cylinder (tilted, one cone), and a row of them
// curves as one, however wide each is. A moved item goes onto the curve of the one it's moved beside
// (its row's), or starts a row of its own over or under one: its edge along that one's, a bar's room
// away, tilted to face the eyes. Every edge is then a circle round the eyes, so every gap is even
// all along, and a row tilts as one (tilt_row).

/** Item [k] as the curve sees it: the middles of its top and bottom edges, out from the line up
 * through the eyes and up (metres), and the yaws of its sides from [yaw0], along its middle. */
typedef struct {
    float top[2], bottom[2], lo, hi;
} Profile;

static void profile_of(const Item *k, float yaw0, Profile *f) {
    float p[3];
    point_on(k, 0.5f, 0, p), f->top[0] = hypotf(p[0], p[2]), f->top[1] = p[1];
    point_on(k, 0.5f, 1, p), f->bottom[0] = hypotf(p[0], p[2]), f->bottom[1] = p[1];
    point_on(k, 0, 0.5f, p), f->lo = wrap(yaw_of(p) - yaw0);
    point_on(k, 1, 0.5f, p), f->hi = wrap(yaw_of(p) - yaw0);
    if (f->lo > f->hi) {
        float t = f->lo;
        f->lo = f->hi, f->hi = t;
    }
}

/** Its middle, and the way up it (unit), out and up. */
static void line_of(const Profile *f, float *mid, float *up) {
    float d[2] = {f->top[0] - f->bottom[0], f->top[1] - f->bottom[1]}, len = fmaxf(1e-4f, hypotf(d[0], d[1]));
    mid[0] = (f->top[0] + f->bottom[0]) / 2, mid[1] = (f->top[1] + f->bottom[1]) / 2, up[0] = d[0] / len, up[1] = d[1] / len;
}

/** The pitch a point [q] (out from the line up through the eyes, and up) is seen at. */
static float pitch_at(const float *q) { return atan2f(q[1], q[0]) * DEG - home; }

/** How far up the line through [at] going [up] (out and up) is seen at [pitch]: metres. */
static float up_to(const float *at, const float *up, float pitch) {
    float t = tanf(clampf(pitch + home, -85, 85) / DEG), den = up[1] - t * up[0];
    return fabsf(den) < 1e-4f ? 0 : (t * at[0] - at[1]) / den;
}

/** The middle and the way up of an item [hh] metres half as tall whose bottom edge is at [edge]
 * (top, if [dir] is -1), tilted to face the eyes. */
static void facing_off(const float *edge, float hh, int dir, float *mid, float *up) {
    float w = atan2f(edge[1], edge[0]);
    for (int k = 0; k < 8; k++) {
        up[0] = -sinf(w), up[1] = cosf(w);
        mid[0] = edge[0] + (float)dir * hh * up[0], mid[1] = edge[1] + (float)dir * hh * up[1];
        w = atan2f(mid[1], mid[0]);
    }
}

/** [it] at [yaw], its middle at [mid] (out from the line up through the eyes, and up) and its up
 * along [up]: on the curve that line swept round the eyes makes (flat, touching it). */
static void onto_curve(Item *it, float yaw, const float *mid, const float *up) {
    it->yaw = wrap(yaw), it->pitch = clampf(pitch_at(mid), -MAX_PITCH, MAX_PITCH);
    it->distance = clampf(hypotf(mid[0], mid[1]), MIN_DISTANCE, MAX_DISTANCE);
    float slope = atan2f(-up[0], up[1]) * DEG; // +: its top toward the eyes
    it->turn = it->roll = 0, it->tilt = clampf(it->pitch + home - slope, -MAX_TURN, MAX_TURN);
}

/** Whether [g]'s middle line is the line through [at] going [up]: the same curve. */
static int on_line(const Profile *g, const float *at, const float *up) {
    float m[2], u[2];
    line_of(g, m, u);
    return fabsf(u[0] * up[1] - u[1] * up[0]) < 0.01f && fabsf((m[0] - at[0]) * up[1] - (m[1] - at[1]) * up[0]) < 0.005f * hypotf(at[0], at[1]);
}

// Where a moved item could go up or down its row's curve: how far up it, to whom, whether lined up
// with one of that row, and which edges lined up (-1 bottoms, 1 tops, else 0).
typedef struct {
    float s;
    int who, own, edge;
} Spot;

static int tidying; // curve_all: a row over the eyes lines up its bottoms, one under them its tops

static void keep_in_bounds(Item *it);
// A moved item's width to the eye and its distance at the press: kept as wide on any curve, and as
// far while there's nothing near.
static float drag_angle, drag_far;

/** A moved item onto the curve, kept as wide to the eye. Up and down: onto the curve of the nearest
 * it's level with (its row, however far round), its top, bottom or middle lined up with one's nearby
 * or with the eyes' level, or a bar's room over or under one, if near; else a row of its own over or
 * under one (8 degrees or nearer), a bar's room away, if near; else facing the eyes, as far out as
 * the nearest. Across: its sides and middle onto another's nearby (or straight ahead), side by side
 * a little apart, or lined up. Only items marked in [among] count (NULL: all); it snaps [range]
 * degrees at most. What it snapped to in snap_x and snap_y (-2: ahead or level). */
static void snap_move(int i, const unsigned char *among, float range) {
    Item *it = &items[i];
    static Profile f[MAX_ITEMS];
    // Half its height a metre away, at the width to the eye it keeps.
    float per_m = (it->curved ? drag_angle / 2 : tanf(drag_angle / 2)) / aspect_of(it), hw0 = degrees_wide(it) / 2, hh0 = degrees_tall(it) / 2;
    float bottom0 = it->pitch - hh0, top0 = it->pitch + hh0, row_gap = 360, stack_gap = 8, near_gap = 8;
    int row = -1, stack = -1, nearest = -1;
    for (int k = 0; k < item_count; k++) {
        if (k == i || items[k].dormant || (among && !among[k])) continue;
        profile_of(&items[k], it->yaw, &f[k]);
        float bottom = pitch_at(f[k].bottom), top = pitch_at(f[k].top), middle = (bottom + top) / 2;
        float gx = fmaxf(0, fmaxf(f[k].lo - hw0, -hw0 - f[k].hi)), gy = fmaxf(0, fmaxf(bottom - top0, bottom0 - top));
        int level = (it->pitch >= bottom && it->pitch <= top) || (middle >= bottom0 && middle <= top0);
        if (level && gx < row_gap) row_gap = gx, row = k;
        if (!level && gx == 0 && gy < stack_gap) stack_gap = gy, stack = k;
        if (fmaxf(gx, gy) < near_gap) near_gap = fmaxf(gx, gy), nearest = k;
    }
    // Up and down, a few times over: how tall it is depends on how far it ends up.
    float mid[2], up[2], far = it->distance, hh = 0;
    for (int pass = 0; pass < 3; pass++, far = hypotf(mid[0], mid[1])) {
        float best = range, s;
        hh = per_m * far, snap_y = -1;
        if (row >= 0) {
            // Onto its row's curve; up or down it, lined up with one of that row if near (the row kept
            // even), else with one nearby, the eyes' level, or a bar's room over or under one; never
            // nearer than that to one it's over or under.
            static Spot spots[MAX_ITEMS * 5 + 1];
            float at[2];
            int n = 0;
            line_of(&f[row], at, up);
            s = up_to(at, up, it->pitch);
            spots[n++] = (Spot){up_to(at, up, 0), -2, 0, 0};
            for (int k = 0; k < item_count; k++) {
                if (k == i || items[k].dormant || (among && !among[k]) || f[k].lo > hw0 + 30 || f[k].hi < -hw0 - 30) continue;
                float bottom = pitch_at(f[k].bottom), top = pitch_at(f[k].top);
                int own = on_line(&f[k], at, up);
                spots[n++] = (Spot){up_to(at, up, top) - hh, k, own, 1};
                spots[n++] = (Spot){up_to(at, up, bottom) + hh, k, own, -1};
                spots[n++] = (Spot){up_to(at, up, (bottom + top) / 2), k, own, 0};
                if (f[k].lo < hw0 && f[k].hi > -hw0) { // over or under it
                    spots[n++] = (Spot){up_to(at, up, top + SNAP_GAP_BELOW) + hh, k, 0, 0};
                    spots[n++] = (Spot){up_to(at, up, bottom - SNAP_GAP_BELOW) - hh, k, 0, 0};
                }
            }
            int edge = it->pitch > hh0 ? -1 : it->pitch < -hh0 ? 1 : 0;
            for (int tier = tidying && edge ? 2 : 1; tier >= 0 && snap_y == -1; tier--)
                for (int j = 0; j < n; j++) {
                    if (spots[j].own < (tier > 0) || (tier == 2 && spots[j].edge != edge)) continue;
                    float b[2] = {at[0] + (spots[j].s - hh) * up[0], at[1] + (spots[j].s - hh) * up[1]};
                    float t[2] = {at[0] + (spots[j].s + hh) * up[0], at[1] + (spots[j].s + hh) * up[1]};
                    float m[2] = {at[0] + spots[j].s * up[0], at[1] + spots[j].s * up[1]};
                    float pb = pitch_at(b), pt = pitch_at(t), pm = pitch_at(m), d = fabsf(pm - it->pitch);
                    if (d >= best) continue;
                    int clear = 1;
                    for (int k = 0; k < item_count && clear; k++) {
                        if (k == i || items[k].dormant || (among && !among[k]) || f[k].lo >= hw0 || f[k].hi <= -hw0 || on_line(&f[k], at, up)) continue;
                        float kb = pitch_at(f[k].bottom), kt = pitch_at(f[k].top);
                        clear = (kb + kt) / 2 < pm ? pb >= kt + SNAP_GAP_BELOW - 0.05f : pt <= kb - SNAP_GAP_BELOW + 0.05f;
                    }
                    if (clear) best = d, s = spots[j].s, snap_y = spots[j].who;
                }
            mid[0] = at[0] + s * up[0], mid[1] = at[1] + s * up[1];
        } else {
            // Facing the eyes, as far out as the nearest (else as far as it was); level with the eyes, or
            // lined up with one nearby, if near; or a row of its own over or under one.
            float out = drag_far * cosf((it->pitch + home) / DEG), pitch = it->pitch, dp = 0;
            if (nearest >= 0) out = (f[nearest].top[0] + f[nearest].bottom[0]) / 2;
            try_snap(-it->pitch, -2, &best, &dp, &snap_y);
            for (int k = 0; k < item_count; k++) {
                if (k == i || items[k].dormant || (among && !among[k]) || f[k].lo > hw0 + 30 || f[k].hi < -hw0 - 30) continue;
                float bottom = pitch_at(f[k].bottom), top = pitch_at(f[k].top);
                try_snap(top - top0, k, &best, &dp, &snap_y);
                try_snap(bottom - bottom0, k, &best, &dp, &snap_y);
                try_snap((bottom + top) / 2 - it->pitch, k, &best, &dp, &snap_y);
            }
            pitch += dp;
            float e = (pitch + home) / DEG;
            mid[0] = out, mid[1] = out * tanf(e), up[0] = -sinf(e), up[1] = cosf(e);
            if (stack >= 0) {
                for (int dir = -1; dir <= 1; dir += 2) {
                    const float *rim = dir > 0 ? f[stack].top : f[stack].bottom;
                    float at = (pitch_at(rim) + (float)dir * SNAP_GAP_BELOW + home) / DEG, edge[2] = {rim[0], rim[0] * tanf(at)}, m[2], u[2];
                    facing_off(edge, hh, dir, m, u);
                    float d = fabsf(pitch_at(m) - it->pitch);
                    if (d < best) best = d, snap_y = stack, memcpy(mid, m, sizeof m), memcpy(up, u, sizeof u);
                }
            }
        }
    }
    // Across, at the width it'll have there.
    float hw = width_for(it->curved, drag_angle, far) / 2;
    float half = (it->curved ? hw / mid[0] : atanf(hw / mid[0])) * DEG, bx = range, dx = 0;
    float bottom1 = pitch_at((float[2]){mid[0] - hh * up[0], mid[1] - hh * up[1]});
    float top1 = pitch_at((float[2]){mid[0] + hh * up[0], mid[1] + hh * up[1]});
    snap_x = -1;
    try_snap(-wrap(it->yaw), -2, &bx, &dx, &snap_x);
    for (int k = 0; k < item_count; k++) {
        if (k == i || items[k].dormant || (among && !among[k]) || fabsf(f[k].lo + f[k].hi) / 2 > 90) continue;
        float lo = f[k].lo, hi = f[k].hi, bottom = pitch_at(f[k].bottom), top = pitch_at(f[k].top);
        if (bottom < top1 + 0.5f && top > bottom1 - 0.5f) {
            try_snap(lo - SNAP_GAP - half, k, &bx, &dx, &snap_x);
            try_snap(hi + SNAP_GAP + half, k, &bx, &dx, &snap_x);
        }
        if (bottom < top1 + 25 && top > bottom1 - 25) {
            try_snap(lo + half, k, &bx, &dx, &snap_x);
            try_snap(hi - half, k, &bx, &dx, &snap_x);
            try_snap((lo + hi) / 2, k, &bx, &dx, &snap_x);
        }
    }
    onto_curve(it, it->yaw + dx, mid, up);
    it->width = width_for(it->curved, drag_angle, it->distance);
    keep_in_bounds(it);
}

/** Item [i] tilted [degrees] more (+: its top away); curved, the rest of its row with it (curved,
 * on its curve), all about its edge nearer the eyes' level (its middle, across it), so the row keeps
 * its gap to the one it's over or under, and its gaps across (each as wide to the eye). How many. */
static int tilt_row(int i, float degrees) {
    Item *it = &items[i];
    if (!it->curved) {
        it->tilt = clampf(it->tilt + degrees, -MAX_TURN, MAX_TURN);
        return 1;
    }
    Profile f;
    float mid[2], up[2], hinge[2], hh0 = degrees_tall(it) / 2;
    profile_of(it, it->yaw, &f);
    line_of(&f, mid, up);
    int side = it->pitch > hh0 ? -1 : it->pitch < -hh0 ? 1 : 0; // the hinge: its bottom, top or middle
    memcpy(hinge, side < 0 ? f.bottom : side > 0 ? f.top : mid, sizeof hinge);
    float w = atan2f(-up[0], up[1]) * DEG, to = clampf(w - degrees, it->pitch + home - MAX_TURN, it->pitch + home + MAX_TURN) / DEG;
    float up2[2] = {-sinf(to), cosf(to)}, far = hypotf(hinge[0], hinge[1]);
    int row[MAX_ITEMS], n = 0;
    for (int k = 0; k < item_count; k++) {
        if (items[k].dormant || !items[k].curved) continue;
        Profile g;
        float m[2], u[2];
        profile_of(&items[k], items[k].yaw, &g);
        line_of(&g, m, u);
        float off = (m[0] - hinge[0]) * up[1] - (m[1] - hinge[1]) * up[0];
        if (k == i || (fabsf(u[0] * up[1] - u[1] * up[0]) < 0.01f && fabsf(off) < 0.005f * far)) row[n++] = k;
    }
    // Each as wide round the eyes as it was (its sides where they were), so a little bigger or smaller,
    // its edge on the hinge's side as far along the line as it was.
    for (int j = 0; j < n; j++) {
        Item *k = &items[row[j]];
        Profile g;
        float m[2], u[2], m2[2], scale = 1;
        profile_of(k, k->yaw, &g);
        line_of(&g, m, u);
        float hh = hypotf(g.top[0] - g.bottom[0], g.top[1] - g.bottom[1]) / 2;
        float edge = (m[0] - hinge[0]) * up[0] + (m[1] - hinge[1]) * up[1] + (float)side * hh;
        for (int pass = 0; pass < 4; pass++) {
            float s = edge - (float)side * hh * scale;
            m2[0] = hinge[0] + s * up2[0], m2[1] = hinge[1] + s * up2[1], scale = m2[0] / m[0];
        }
        k->width *= scale;
        onto_curve(k, k->yaw, m2, up2);
    }
    touch();
    return n;
}

/** Everything curved round the eyes, onto item [i]'s curve: [i] facing the eyes where it is, then
 * the rest at its distance, nearest it first, each snapped (4 degrees at most) as if moved there,
 * onto what's done; then each again onto all the rest. */
static void curve_all(int i) {
    unsigned char done[MAX_ITEMS] = {0};
    int order[MAX_ITEMS], n = 0;
    float far = items[i].distance;
    for (int k = 0; k < item_count; k++) {
        Item *it = &items[k];
        float a = angle_wide(it);
        it->curved = 1, it->turn = it->roll = 0, it->tilt = k == i ? 0 : it->tilt;
        it->width = width_for(1, a, it->distance);
        if (k != i && !it->dormant) order[n++] = k;
    }
    for (int a = 0; a < n; a++) // nearest first
        for (int b = a + 1; b < n; b++) {
            const Item *x = &items[order[a]], *y = &items[order[b]];
            if (hypotf(wrap(y->yaw - items[i].yaw), y->pitch - items[i].pitch) < hypotf(wrap(x->yaw - items[i].yaw), x->pitch - items[i].pitch)) {
                int t = order[a];
                order[a] = order[b], order[b] = t;
            }
        }
    // Twice round: the second time each against all the rest, so a row's first lines up with its later ones.
    done[i] = 1, tidying = 1;
    for (int pass = 0; pass < 2; pass++)
        for (int a = 0; a < n; a++) {
            Item *it = &items[order[a]];
            drag_angle = angle_wide(it), drag_far = far;
            snap_move(order[a], done, 4);
            done[order[a]] = 1;
        }
    snap_x = snap_y = -1, tidying = 0;
    touch();
    char t[128];
    snprintf(t, sizeof t, "Everything curved round you, %.2f m away: rows line up and tilt as one", far);
    app_toast(t);
}

/** The display being drawn across empty space (the metaspace), as an item, [wide] by [tall] degrees
 * (a degree of yaw is shorter away from the horizon); 0 while it's too small. */
static int drawn(Item *out, float *wide, float *tall) {
    float dyaw = wrap(cursor_yaw - draw_yaw0), h = fabsf(cursor_pitch - draw_pitch0);
    float w = fabsf(dyaw) * cosf(((draw_pitch0 + cursor_pitch) / 2 + home) / DEG);
    if (wide) *wide = w, *tall = h;
    memset(out, 0, sizeof *out);
    out->kind = WINDOW, out->empty = out->vacant = 1, out->brightness = 1, out->light = -1, out->curved = 1;
    out->yaw = wrap(draw_yaw0 + dyaw / 2), out->pitch = (draw_pitch0 + cursor_pitch) / 2, out->distance = draw_distance;
    out->width = width_for(1, fmaxf(w, 0.5f) / DEG, draw_distance);
    out->shape = out->width / (2 * draw_distance * tanf(fmaxf(h, 0.5f) / 2 / DEG));
    return w >= MIN_DEGREES && h >= MIN_DEGREES / 2;
}

/** The edge of item [it] the real cursor at [x], [y] is against (a few pixels in counts: it's put
 * back there when it goes over), if Hyprland has nothing beyond it; else -1. */
static int pinned_edge(const Item *it, int x, int y) {
    const HyprMonitor *m = monitor_named(output_of(it));
    int edge = x <= it->x + 3 ? LEFT : x >= it->x + it->w - 4 ? RIGHT : y <= it->y + 3 ? TOP : y >= it->y + it->h - 4 ? BOTTOM : -1;
    return edge >= 0 && m && next_to(m, edge) && !strstr(monitor_next_to(m, edge), "XREAL") ? -1 : edge;
}

// A window dragged against an edge with nothing beyond: which, since when.
static int drag_edge_item = -1, drag_edge_side = -1;
static uint64_t drag_edge_since;

/** A window being dragged, the real cursor at [x], [y] against [edge] of item [i] (-1: none): held
 * there DRAG_OUT_NS, an empty display is made beside that edge on the item's wall, and the cursor (the
 * window with it) goes onto it once it's open, to be let go there. Onto the item that way, if there
 * is one. */
static void drag_out(int i, int edge, int x, int y) {
    uint64_t now = now_ns();
    if (!window_dragged || edge < 0 || i != drag_edge_item || edge != drag_edge_side) {
        int on = window_dragged && edge >= 0;
        drag_edge_item = on ? i : -1, drag_edge_side = on ? edge : -1, drag_edge_since = now;
        return;
    }
    for (int k = 0; k < item_count; k++)
        if (items[k].jump_in == 2 && !items[k].reachable) return; // one being made
    if (now - drag_edge_since < DRAG_OUT_NS) return;
    drag_edge_item = -1;
    Item *from = &items[i];
    float along = edge <= RIGHT ? ((float)(y - from->y) + 0.5f) / (float)from->h : ((float)(x - from->x) + 0.5f) / (float)from->w;
    along = clampf(along, 0.05f, 0.95f);
    if (cross(i, edge, along)) return;
    Item *it = add_item(WINDOW, "", NULL);
    if (!it) return;
    from = &items[i];
    it->empty = 1;
    snprintf(it->name, sizeof it->name, "Empty");
    // As tall as the item it came off: beside it on its curve a snap's gap away, or a row of its own
    // over or under it, a bar's room away, facing the eyes (as moved ones snap).
    Profile f;
    float mid[2], up[2];
    profile_of(from, from->yaw, &f);
    line_of(&f, mid, up);
    float hh = fmaxf(0.05f, hypotf(f.top[0] - f.bottom[0], f.top[1] - f.bottom[1]) / 2), yaw = from->yaw + (f.lo + f.hi) / 2;
    if (edge == TOP || edge == BOTTOM) {
        int dir = edge == TOP ? 1 : -1;
        const float *rim = dir > 0 ? f.top : f.bottom;
        float at = (pitch_at(rim) + (float)dir * SNAP_GAP_BELOW + home) / DEG, rim2[2] = {rim[0], rim[0] * tanf(at)};
        facing_off(rim2, hh, dir, mid, up);
    }
    it->width = 2 * hh * aspect_of(it);
    float half = (it->curved ? it->width / 2 / mid[0] : atanf(it->width / 2 / mid[0])) * DEG;
    if (edge == LEFT) yaw = from->yaw + f.lo - SNAP_GAP - half;
    else if (edge == RIGHT) yaw = from->yaw + f.hi + SNAP_GAP + half;
    onto_curve(it, yaw, mid, up);
    // In from the side it came, where it left the other.
    it->jump_in = 2;
    it->jump_u = edge == LEFT ? 0.95f : edge == RIGHT ? 0.05f : along, it->jump_v = edge == TOP ? 0.95f : edge == BOTTOM ? 0.05f : along;
    touch();
    printf("drag out: an empty display %s %s\n", edge == LEFT ? "left of" : edge == RIGHT ? "right of" : edge == TOP ? "over" : "under", from->key);
    app_toast("A display for the window you're dragging: let it go there");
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
    // The metaspace: pushed on past an edge with nothing next to it (edges.h): into the space there.
    char strip_out[32];
    int strip_edge;
    float strip_along, strip_push;
    int on_strip = metaspace && edges_ready && edges_on(strip_out, sizeof strip_out, &strip_edge, &strip_along, &strip_push);
    // Hyprland tells no one how the mouse moves while it drags a window: a push seen, and none is.
    if (on_strip && strip_push > 0 && window_dragged) window_dragged = 0, printf("the window let go (the mouse pushes on an edge)\n");
    if (on_strip && strip_push >= PUSH_PIXELS) {
        int i = item_on_output(strip_out);
        // Not sideways off a bar: a throw into its corners is for its widgets.
        if (i >= 0 && strip_edge <= RIGHT && strip_along * (float)items[i].h < (float)items[i].bar) i = -1;
        if (i >= 0) {
            enter_space(i, strip_edge, strip_along);
            return;
        }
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
            // With the metaspace the cursor goes across through the space, but a window being dragged
            // goes with it, so it's taken straight across.
            if (edge >= 0 && (!metaspace || window_dragged) && cross(in, edge, edge == LEFT || edge == RIGHT ? desk_v : desk_u)) return;
            // No strips to push on (the compositor has none): off the edge is into the space, at once.
            if (edge >= 0 && metaspace && !edges_ready && !window_dragged && !(edge == TOP && it->bar)) {
                enter_space(in, edge, edge == LEFT || edge == RIGHT ? desk_v : desk_u);
                return;
            }
        }
        prev_x = x, prev_y = y, prev_ok = 1;
        if (metaspace) drag_out(in, pinned_edge(it, x, y), x, y);
        float cu, cv;
        int over = covering(in, desk_u, desk_v, &cu, &cv);
        if (over >= 0) {
            send_cursor(over, cu, cv);
            return;
        }
        // On an empty display, or a virtual monitor's desktop: its monitor focused (a warp onto it
        // doesn't), so what's opened now opens there; the cursor put back where it was.
        const HyprMonitor *m = it->disp[0] && (it->vacant || it->kind == VIRTUAL) ? monitor_named(it->disp) : NULL;
        if (m && !m->focused && !window_under(x, y) && now >= monitor_focus_at && layout_at > monitor_focus_at) {
            printf("use: focus to %s, which the cursor is on\n", it->disp);
            pthread_mutex_lock(&hy_lock);
            snprintf(want_focus_monitor, sizeof want_focus_monitor, "%s", it->disp);
            want_warp = 1, want_warp_x = x, want_warp_y = y, want_warp_at = now + WARP_DELAY_NS;
            pthread_mutex_unlock(&hy_lock);
            warp_item = in, warp_at = now, monitor_focus_at = now + FOCUS_CHECK_NS;
        }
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
            if (in_bar || ((metaspace && !window_dragged) || !cross(desk_item, edge, along))) {
                // A window dragged that way: held against the edge, a display is made for it there.
                if (metaspace && window_dragged && !in_bar) drag_out(desk_item, edge, x, y);
                // The metaspace: pushed on far enough (each push onto xdesk's output added up), into
                // the space there.
                else if (metaspace && !in_bar) {
                    trap_push = (now - trap_push_at < PUSH_RESET_NS ? trap_push : 0) + (float)over[edge];
                    trap_push_at = now, trap_edge = edge, trap_along = along;
                    if (trap_push >= PUSH_PIXELS) {
                        trap_push = 0;
                        enter_space(desk_item, edge, along);
                        return;
                    }
                }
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

/** The mouse to xdesk: its own cursor, in the world at [at] (where the viewer looks, if that's out of
 * view); the real one locked under its window on the glasses' output. */
static void take_mouse(const float *at, const char *why) {
    mode = ARRANGE;
    drag = NONE, menu_rows = 0;
    // As fast as the real cursor went on the item it was on (Hyprland's acceleration and all: the
    // mouse's own motion, app_init's hint); else a glasses pixel per pixel.
    space_rate = 0;
    if (desk_item >= 0 && desk_item < item_count && items[desk_item].w > 0) space_rate = degrees_wide(&items[desk_item]) / (float)items[desk_item].w;
    float d[3] = {at[0], at[1], at[2]}, x, y;
    if (in_meta) into_view(d, 40); // off an edge out of view: from the picture's edge nearest it
    else if (!project(d, &x, &y)) gaze(d);
    set_cursor_dir(d);
    // The keyboard to xdesk's own window at once: the cursor put under it alone moves the keyboard
    // only once the mouse moves.
    const HyprWindow *own = NULL;
    for (int k = 0; k < window_count && !own; k++)
        if (!strcmp(windows[k].cls, "xdesk")) own = &windows[k];
    pthread_mutex_lock(&hy_lock);
    if (own) snprintf(want_focus, sizeof want_focus, "%s", own->address);
    if (glasses_monitor_known) {
        want_warp = 1, want_warp_x = glasses_monitor.x + glasses_monitor.w / 2, want_warp_y = glasses_monitor.y + glasses_monitor.h / 2;
        want_warp_at = now_ns();
    }
    pthread_mutex_unlock(&hy_lock);
    SDL_SetWindowRelativeMouseMode(window, true);
    printf("arrange (%s)\n", why);
}

static void enter_arrange(const char *why) {
    if (mode == ARRANGE) {
        // In the metaspace: arranging from here, with its keys.
        if (in_meta) in_meta = 0, printf("arrange (%s)\n", why);
        return;
    }
    float d[3];
    if (!desk_dir(d)) gaze(d);
    take_mouse(d, why);
}

/** Off item [i] through [edge], [along] it (0-1): the cursor into the space just past it, to arrange
 * by the mouse alone (the metaspace). */
static void enter_space(int i, int edge, float along) {
    if (mode != USE || i < 0 || i >= item_count) return;
    Item *it = &items[i];
    float u = edge == LEFT ? 0 : edge == RIGHT ? 1 : clampf(along, 0, 1), v = edge == TOP ? 0 : edge == BOTTOM ? 1 : clampf(along, 0, 1);
    // As far past the edge as the push would have taken the cursor on it.
    float out = clampf(PUSH_PIXELS * degrees_wide(it) / (float)fmaxf(1, (float)it->w), 0.5f, OUT_DEGREES);
    float ou = out / degrees_wide(it), ov = out / degrees_tall(it), d[3];
    point_on(it, u + (edge == LEFT ? -ou : edge == RIGHT ? ou : 0), v + (edge == TOP ? -ov : edge == BOTTOM ? ov : 0), d);
    norm3(d);
    in_meta = 1, space_from = i, space_from_u = u, space_from_v = v;
    take_mouse(d, "off an edge: the metaspace");
    space_motion(0, 0); // what's under it
    if (!space_hinted) {
        space_hinted = 1;
        app_toast("In the space: drag the bar under an item to move it, a corner to size it; its dot opens its menu · drag across empty "
                  "space for a new display, Alt+M a virtual monitor · onto an item to use it again");
    }
}

/** Back to use: the real cursor onto item [i] at [u], [v] (none if -1). */
static void use_at(int i, float u, float v) {
    mode = USE, in_meta = 0;
    drag = NONE, menu_rows = 0;
    panel_close();
    SDL_SetWindowRelativeMouseMode(window, false);
    if (i >= 0 && i < item_count) send_cursor(i, clampf(u, 0, 1), clampf(v, 0, 1));
}

/** Out of the metaspace back where the cursor left its item (Esc, or typing). */
static void back_from_space(void) {
    if (space_from >= 0 && space_from < item_count && items[space_from].reachable) use_at(space_from, space_from_u, space_from_v);
    else use_at(nearest_to_gaze(), 0.5f, 0.5f);
    printf("use (back from the space)\n");
}

/** Back to use, on the item under the world cursor (or the nearest to it). */
static void leave_arrange(void) {
    if (mode != ARRANGE) return;
    mode = USE, in_meta = 0, orienting = -1;
    drag = NONE, menu_rows = 0;
    panel_close();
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

static int row_tilted = 1; // how many the last tilt_row tilted

static void orient_toast(const Item *it) {
    char t[128];
    if (it->curved && row_tilted > 1)
        snprintf(t, sizeof t, "Tilted %.0f° from facing you, with its row (%d)", it->tilt, row_tilted);
    else if (it->curved)
        snprintf(t, sizeof t, "Tilted %.0f° from facing you", it->tilt);
    else
        snprintf(t, sizeof t, "Turned %.0f° · tilted %.0f° · rolled %.0f°   (0: square to you)", it->turn, it->tilt, it->roll);
    app_toast(t);
}

/** Item [i] turned on its up, tilted on its right or rolled on its facing by [degrees]; curved,
 * only tilted, with its row. */
static void orient_by(int i, int axis, float degrees) {
    Item *it = &items[i];
    if (it->curved) {
        if (axis != TILT) {
            app_toast("Curved round you, it's only tilted (with its row): make it flat to turn or roll it");
            return;
        }
        row_tilted = tilt_row(i, degrees);
        orient_toast(it);
        return;
    }
    float *a = axis == TURN ? &it->turn : axis == TILT ? &it->tilt : &it->roll;
    *a = axis == ROLL ? wrap(*a + degrees) : clampf(*a + degrees, -MAX_TURN, MAX_TURN);
    if (fabsf(*a) < 0.05f) *a = 0;
    touch();
    orient_toast(it);
}

static void square_up(int i) {
    if (items[i].curved) {
        // Its row with it.
        row_tilted = tilt_row(i, -items[i].tilt);
        items[i].tilt = 0;
        app_toast(row_tilted > 1 ? "Facing you, its row with it" : "Facing you");
        return;
    }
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
    if (it->curved) it->turn = it->roll = 0; // round the eyes, it's only tilted
    it->width = width_for(it->curved, a, it->distance);
    keep_in_bounds(it);
    touch();
    app_toast(it->curved ? "Curved around you" : "Flat");
}

/** Out of the space: a window goes back to the monitors (a virtual monitor's windows too). */
static void take_out(int i) {
    char t[200];
    if (items[i].kind == WINDOW && items[i].empty) snprintf(t, sizeof t, "Empty display taken out");
    else snprintf(t, sizeof t, "Out of the space: %.80s", items[i].name[0] ? items[i].name : items[i].key);
    remove_item(i);
    app_toast(t);
}

/** Alt+W: what the cursor is on (the world cursor's, while arranging) closed, display and all: a
 * window's app and its display, or a virtual monitor and its apps (or, as the settings have it,
 * they go to the first monitor). */
static void close_here(void) {
    int i = mode == ARRANGE ? hover : desk_item;
    if (i < 0 || i >= item_count) {
        app_toast("Point at a window's display or a virtual monitor to close it");
        return;
    }
    Item *it = &items[i];
    char t[200];
    if (it->kind == OUTPUT) {
        snprintf(t, sizeof t, "%.80s is a monitor: %s takes it out of the space", it->name, kt(K_TAKE_OUT));
        app_toast(t);
        return;
    }
    int apps = it->kind == WINDOW || !close_moves_apps;
    if (it->kind == VIRTUAL) snprintf(t, sizeof t, "Closed the virtual monitor%s", apps ? " and its apps" : "; its apps went to your monitor");
    else if (it->empty || !it->present) snprintf(t, sizeof t, "Closed the empty display");
    else snprintf(t, sizeof t, "Closed %.80s, display and all", it->name);
    printf("close: %s (%s)%s\n", it->disp[0] ? it->disp : "no display", it->name, apps ? ", its apps too" : "");
    remove_item_closing(i, apps);
    app_toast(t);
}

static void brightness_toast(const Item *it) {
    char t[200];
    const char *name = it->name[0] ? it->name : it->kind == VIRTUAL ? "Virtual monitor" : "Display";
    float now = it->brightness * dim_target(it);
    if (now < it->brightness - 0.005f)
        snprintf(t, sizeof t, "%.80s: brightness %.0f%%   (%.0f%% while its picture is this bright)", name, it->brightness * 100, now * 100);
    else
        snprintf(t, sizeof t, "%.80s: brightness %.0f%%", name, it->brightness * 100);
    app_toast(t);
}

static void set_brightness(Item *it, float b) {
    it->brightness = clampf(roundf(b / BRIGHTNESS_STEP) * BRIGHTNESS_STEP, BRIGHTNESS_MIN, 1);
    touch();
    brightness_toast(it);
}

/** Alt+Shift+- and =: the brightness of what the cursor is on, a step down ([dir] < 0) or up. */
static void brightness_here(int dir) {
    int i = mode == ARRANGE ? hover : desk_item;
    if (i < 0 || i >= item_count) {
        app_toast("Point at a display to change its brightness");
        return;
    }
    set_brightness(&items[i], items[i].brightness + (float)dir * BRIGHTNESS_STEP);
}

/** Where a new item goes: at the world cursor while arranging, if the settings say so; else where
 * the viewer looks. */
static void new_place(float *d) {
    if (place_at_cursor && mode == ARRANGE) cursor_dir(d);
    else gaze(d);
}

/** New item [it] (the last) where new things go: in front of whatever is there already, as wide as
 * one display pixel per glasses pixel at its centre. */
static void place_new(Item *it) {
    float d[3];
    new_place(d);
    it->yaw = yaw_of(d), it->pitch = clampf(pitch_of(d), -60, 60);
    for (int i = 0; i < item_count - 1; i++) {
        float u, v, t;
        if (!items[i].dormant && hit_item(&items[i], d, &u, &v, &t) && u >= 0 && u <= 1 && v >= 0 && v <= 1)
            it->distance = fminf(it->distance, clampf(items[i].distance * 0.85f, MIN_DISTANCE, MAX_DISTANCE));
    }
    float per_degree = (float)view_w / (2 * atanf(app_tan_x() * zoom) * DEG);
    it->width = width_for(it->curved, clampf((float)it->px_w / per_degree, MIN_DEGREES, 100) / DEG, it->distance);
    touch();
}

/** A window into the space where new things go, on a display of its own; or out again: the last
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
        if (items[i].kind == WINDOW && !items[i].dormant && !items[i].empty && !strcmp(items[i].key, w->stable)) {
            take_out(i);
            return;
        }
    Item *it = add_item(WINDOW, w->stable, w->cls);
    if (!it) return;
    sanitize(it->cls);
    give_display(it, w);
    it->jump_in = mode == USE, it->jump_u = it->jump_v = 0.5f;
    place_new(it);
    char t[200];
    snprintf(t, sizeof t, "In the space on a display of its own: %.80s", w->title);
    app_toast(t);
}

/** Alt+A: an empty display where new things go, for an app to fill; Alt+M: a virtual monitor. */
static void add_display(int kind) {
    Item *it = add_item(kind, "", NULL);
    if (!it) return;
    it->empty = kind == WINDOW;
    snprintf(it->name, sizeof it->name, "%s", kind == WINDOW ? "Empty" : "Virtual monitor");
    place_new(it);
    char t[200];
    if (kind == WINDOW)
        snprintf(t, sizeof t, "An empty display, %d × %d at %.4g×: put the cursor on it and open an app", it->px_w, it->px_h, it->scale);
    else
        snprintf(t, sizeof t, "A virtual monitor, %d × %d at %.4g×: its windows lay out in %d × %d", it->px_w, it->px_h, it->scale,
                 (int)roundf((float)it->px_w / it->scale), (int)roundf((float)it->px_h / it->scale));
    app_toast(t);
}

/** M: the next monitor not in the space yet (never the glasses' own, nor a window's display). */
static void add_monitor(void) {
    for (int k = 0; k < monitor_count; k++) {
        if (!is_real(&monitors[k]) || in_space(OUTPUT, monitors[k].name)) continue;
        Item *it = add_item(OUTPUT, monitors[k].name, NULL);
        if (!it) return;
        it->w = monitors[k].w, it->h = monitors[k].h;
        float d[3];
        new_place(d);
        it->yaw = yaw_of(d), it->pitch = clampf(pitch_of(d), -60, 60);
        touch();
        char t[96];
        snprintf(t, sizeof t, "In the space: monitor %.31s", monitors[k].name);
        app_toast(t);
        return;
    }
    app_toast("Every monitor is in the space");
}

/** Everything turned [dyaw] degrees about up and lifted [dpitch], together. */
static void move_all_by(float dyaw, float dpitch) {
    for (int i = 0; i < item_count; i++) {
        items[i].yaw = wrap(items[i].yaw + dyaw);
        items[i].pitch = clampf(items[i].pitch + dpitch, -MAX_PITCH, MAX_PITCH);
    }
    if (item_count) touch();
}

/** Everything moved together so its middle is where the viewer looks: across, the items' mean
 * direction (each counted by its width); up, halfway between the lowest bottom and highest top. */
static void center_all(void) {
    float sx = 0, sz = 0, lo = 1e9f, hi = -1e9f, g[3];
    int n = 0;
    for (int i = 0; i < item_count; i++) {
        Item *it = &items[i];
        if (it->dormant) continue;
        float w = angle_wide(it), half = degrees_tall(it) / 2;
        sx += sinf(it->yaw / DEG) * w, sz += cosf(it->yaw / DEG) * w;
        lo = fminf(lo, it->pitch - half), hi = fmaxf(hi, it->pitch + half);
        n++;
    }
    if (!n) {
        app_toast("Nothing in the space to center");
        return;
    }
    gaze(g);
    move_all_by(wrap(yaw_of(g) - atan2f(sx, sz) * DEG), clampf(pitch_of(g), -60, 60) - (lo + hi) / 2);
    app_toast("Everything centred where you look");
}

static void start_move_all(const Binding *b) {
    drag = MOVE_ALL, drag_item = -1, held = *b, menu_rows = 0;
    printf("moving everything\n");
}

static void end_move_all(void) {
    drag = NONE;
    app_toast("Moved everything together");
}

// ---- arranging ----

static void resize_to(const float *d) {
    Item *it = &items[drag_item];
    float x, y;
    if (!surface_hit(&drag_frame, d, &x, &y, NULL)) return;
    float a = aspect_of(it), w = 2 * drag_hw, h = 2 * drag_hh;
    float lo = width_for(it->curved, MIN_DEGREES / DEG, it->distance), hi = width_for(it->curved, MAX_DEGREES / DEG, it->distance);
    int free_shape = has_display(it) && it->free_shape;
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
    float far = sqrtf(dot3(c, c)), slope = it->pitch + home - it->tilt;
    norm3(c);
    it->width = w, it->yaw = yaw_of(c), it->pitch = clampf(pitch_of(c), -MAX_PITCH, MAX_PITCH);
    // Curved, its middle stays on its curve, as tilted against the level as it was (its row's).
    if (it->curved) it->distance = clampf(far, MIN_DISTANCE, MAX_DISTANCE), it->tilt = clampf(it->pitch + home - slope, -MAX_TURN, MAX_TURN);
    touch();
}

/** A free shape, once dragged: the display gets the pixels for it, as many per metre as before. */
static void reshape_display(Item *it) {
    if (!has_display(it) || it->shape <= 0) return;
    float per_metre = (float)drag_px_w0 / drag_width0;
    it->px_w = round_to(clampf(it->width * per_metre, 320, 7680), PIXEL_STEP);
    it->px_h = round_to(clampf(it->width / it->shape * per_metre, 240, 4320), PIXEL_STEP);
    it->scale = clean_scale(it->px_w, it->px_h, it->scale);
    it->shape = 0;
    touch();
}

/** The menu row under world direction [d], as last drawn. */
static void find_menu_hover(const float *d) {
    float x, y;
    menu_hover = -1;
    if (menu_rows && project(d, &x, &y))
        for (int k = 0; k < menu_rows; k++)
            if (menu[k].action != M_NONE && menu[k].action != M_SCALE_HEAD && x >= menu_rect[k][0] && x < menu_rect[k][0] + menu_rect[k][2] &&
                y >= menu_rect[k][1] && y < menu_rect[k][1] + menu_rect[k][3])
                menu_hover = k;
}

static void space_motion(float dx, float dy) {
    float d[3], x, y;
    cursor_dir(d);
    if (drag == NONE && !project(d, &x, &y)) {
        // Lost out of view: it starts again where the viewer looks (in the metaspace, at the edge of
        // the picture nearest it, so it doesn't land on whatever is looked at).
        if (in_meta) into_view(d, 40);
        else gaze(d);
        set_cursor_dir(d);
    }
    float per_px = space_rate > 0 ? space_rate : 2 * atanf(app_tan_x()) * DEG / (float)view_w;
    float stretch = 1 / fmaxf(0.2f, cosf((cursor_pitch + home) / DEG)); // a degree of yaw is shorter away from the horizon
    float was_yaw = cursor_yaw, was_pitch = cursor_pitch;
    cursor_yaw = wrap(cursor_yaw + dx * per_px * stretch);
    cursor_pitch = clampf(cursor_pitch - dy * per_px, -MAX_PITCH, MAX_PITCH);
    drag_px += sqrtf(dx * dx + dy * dy);
    cursor_dir(d);
    if (drag == PRESS && drag_px > DRAG_PIXELS) {
        drag = MOVE;
        drag_angle = angle_wide(&items[drag_item]), drag_far = items[drag_item].distance;
    }
    if (drag == MOVE) {
        Item *it = &items[drag_item];
        it->yaw = wrap(cursor_yaw + offset_yaw), it->pitch = clampf(cursor_pitch + offset_pitch, -MAX_PITCH, MAX_PITCH);
        snap_x = snap_y = -1;
        if (!(SDL_GetModState() & SDL_KMOD_SHIFT)) snap_move(drag_item, NULL, SNAP_DEGREES / zoom); // Shift: placed freely
        touch();
    } else if (drag == ORIENT) {
        // Its bar dragged across turns it (its front goes the way the cursor does), up and down tilts it
        // (curved, with its row).
        Item *it = &items[drag_item];
        if (!it->curved) it->turn = clampf(it->turn + 1.5f * wrap(cursor_yaw - was_yaw), -MAX_TURN, MAX_TURN);
        row_tilted = tilt_row(drag_item, 1.5f * (cursor_pitch - was_pitch));
        touch();
    } else if (drag == DRAW) {
        // drawn from the cursor (drawn())
    } else if (drag == RESIZE) {
        resize_to(d);
    } else if (drag == MOVE_ALL) {
        move_all_by(wrap(cursor_yaw - was_yaw), cursor_pitch - was_pitch);
    } else if (drag == SLIDE) {
        slide_motion();
    } else if (drag == PANEL_MOVE) {
        panel_item.yaw = wrap(cursor_yaw + offset_yaw), panel_item.pitch = clampf(cursor_pitch + offset_pitch, -MAX_PITCH, MAX_PITCH);
    } else if (panel_at(d)) {
        hover = -1, hover_corner = hover_side = -1; // the panel is over whatever is behind it
    } else if (in_meta) {
        space_hover(d);
    } else {
        hover = item_at(d, &hover_corner, &hover_side, NULL, NULL);
    }
    find_menu_hover(d);
    // The metaspace: onto an item (and not onto a handle of one), and it's in use there.
    if (in_meta && drag == NONE && !menu_rows && !panel_kind && hover < 0) {
        int corner, side;
        float u, v;
        int i = item_at(d, &corner, &side, &u, &v);
        if (i >= 0 && items[i].reachable && corner < 0 && side < 0) {
            float mu = BACK_DEGREES / degrees_wide(&items[i]), mv = BACK_DEGREES / degrees_tall(&items[i]);
            if (u > mu && u < 1 - mu && v > mv && v < 1 - mv) {
                printf("use (onto %s from the space)\n", items[i].key);
                use_at(i, u, v);
            }
        }
    }
}

static void add_row(const char *text, int action, int value) {
    if (menu_rows >= MAX_ROWS) return;
    Row *r = &menu[menu_rows++];
    snprintf(r->text, sizeof r->text, "%.199s", text);
    r->action = action, r->value = value;
}

/** Item [i]'s menu at [page]; hung where the cursor is when it opens. */
static void open_menu(int i, int page) {
    Item *it = &items[i];
    if (menu_item != i || !menu_rows) cursor_dir(menu_anchor);
    menu_item = i, menu_rows = 0, menu_hover = -1, menu_page = page;
    char t[256], *name = g_markup_escape_text(it->name[0] ? it->name : it->key, -1);
    int lw = (int)roundf((float)it->px_w / it->scale), lh = (int)roundf((float)it->px_h / it->scale);
    if (page == PAGE_RESOLUTION) {
        snprintf(t, sizeof t, "‹  <b>Resolution</b>  <span foreground='#a8b0c0'>%.60s</span>", name);
        add_row(t, M_BACK, 0);
        int preset = 0;
        for (int k = 0; k < RESOLUTION_COUNT; k++) {
            int on = !it->free_shape && it->px_w == RESOLUTIONS[k].w && it->px_h == RESOLUTIONS[k].h;
            preset |= on;
            snprintf(t, sizeof t, "%s  %d × %d   <span foreground='#a8b0c0'>%s</span>", on ? "●" : "○", RESOLUTIONS[k].w, RESOLUTIONS[k].h,
                     RESOLUTIONS[k].note);
            add_row(t, M_RESOLUTION, k);
        }
        if (it->free_shape || !preset)
            snprintf(t, sizeof t, "●  Free: drag its corners and sides   <span foreground='#a8b0c0'>now %d × %d</span>", it->px_w, it->px_h);
        else
            snprintf(t, sizeof t, "○  Free: drag its corners and sides");
        add_row(t, M_FREE, 0);
    } else if (page == PAGE_SCALE) {
        add_row("‹  <b>Scale</b>   <span foreground='#a8b0c0'>drag along it, or turn the wheel over it</span>", M_BACK, 0);
        add_row("", M_SCALE_HEAD, 0); // drawn from slide_scale
        add_row("", M_SLIDER, 0);
        slide_scale = it->scale;
    } else if (page == PAGE_BRIGHTNESS) {
        snprintf(t, sizeof t, "‹  <b>Brightness</b>  <span foreground='#a8b0c0'>%.60s   (%s and %s with the cursor on it)</span>", name,
                 kt(K_DIMMER), kt(K_BRIGHTER));
        add_row(t, M_BACK, 0);
        int at = (int)roundf(it->brightness / BRIGHTNESS_STEP);
        for (int k = (int)roundf(1 / BRIGHTNESS_STEP); k >= (int)roundf(BRIGHTNESS_MIN / BRIGHTNESS_STEP); k--) {
            snprintf(t, sizeof t, "%s  %.0f%%", k == at ? "●" : "○", (float)k * BRIGHTNESS_STEP * 100);
            add_row(t, M_BRIGHTNESS, k);
        }
    } else {
        snprintf(t, sizeof t, "<b>%.70s</b>", name);
        add_row(t, M_NONE, 0);
        if (has_display(it)) {
            snprintf(t, sizeof t, "Resolution   <b>%d × %d</b>%s   ›", it->px_w, it->px_h, it->free_shape ? "  (free)" : "");
            add_row(t, M_PAGE, PAGE_RESOLUTION);
            snprintf(t, sizeof t, "Scale   <b>%.4g×</b>   <span foreground='#a8b0c0'>lays out %d × %d</span>   ›", it->scale, lw, lh);
            add_row(t, M_PAGE, PAGE_SCALE);
        }
        float g = it->brightness * dim_target(it);
        if (g < it->brightness - 0.005f)
            snprintf(t, sizeof t, "Brightness   <b>%.0f%%</b>   <span foreground='#a8b0c0'>%.0f%% while its picture is this bright</span>   ›",
                     it->brightness * 100, g * 100);
        else
            snprintf(t, sizeof t, "Brightness   <b>%.0f%%</b>   ›", it->brightness * 100);
        add_row(t, M_PAGE, PAGE_BRIGHTNESS);
        snprintf(t, sizeof t, "%s  Curved around you", it->curved ? "●" : "○");
        add_row(t, M_CURVE, 0);
        if (in_meta && it->curved) {
            snprintf(t, sizeof t, "%s  Its bar tilts its row   <span foreground='#a8b0c0'>drag up and down</span>", orienting == i ? "●" : "○");
            add_row(t, M_ORIENT, 0);
        } else if (in_meta) {
            snprintf(t, sizeof t, "%s  Its bar turns and tilts it   <span foreground='#a8b0c0'>drag across: turn · up and down: tilt</span>",
                     orienting == i ? "●" : "○");
            add_row(t, M_ORIENT, 0);
        }
        add_row("Everything on this one's curve   <span foreground='#a8b0c0'>rows line up and tilt as one</span>", M_WALL, 0);
        if (it->turn != 0 || it->tilt != 0 || it->roll != 0) {
            snprintf(t, sizeof t, "Square to you  <span foreground='#a8b0c0'>(turned %.0f°, tilted %.0f°, rolled %.0f°)</span>", it->turn, it->tilt,
                     it->roll);
            add_row(t, M_SQUARE, 0);
        }
        add_row(it->kind == VIRTUAL  ? "Take it out (its windows go to your monitor)"
                : it->kind == OUTPUT ? "Out of the space"
                : it->empty          ? "Take it out"
                                     : "Back to the monitor",
                M_OUT, 0);
    }
    g_free(name);
}

static void scale_toast(const Item *it, const char *what) {
    char t[200];
    snprintf(t, sizeof t, "%s%d × %d at %.4g×: the window lays out %d × %d", what, it->px_w, it->px_h, it->scale,
             (int)roundf((float)it->px_w / it->scale), (int)roundf((float)it->px_h / it->scale));
    app_toast(t);
}

/** A window's display at scale [s], or the nearest its pixels take. */
static void set_scale(Item *it, float s) {
    s = clean_scale(it->px_w, it->px_h, s);
    if (s == it->scale) return;
    it->scale = s;
    touch();
    scale_toast(it, "Scale: ");
}

/** A window's display at [w] x [h] pixels: as wide in the room as before, its height from the shape;
 * the scale the nearest that divides it. */
static void set_resolution(Item *it, int w, int h) {
    it->px_w = w, it->px_h = h, it->free_shape = 0, it->shape = 0;
    it->scale = clean_scale(w, h, it->scale);
    keep_in_bounds(it);
    touch();
    scale_toast(it, "Resolution ");
}

/** The scale page's slider: the value under screen x [x]. Along it the scale goes as its log. */
static float slider_value(float x) {
    Item *it = &items[menu_item];
    float f = clampf((x - slider_x0) / slider_w, 0, 1);
    return clean_scale(it->px_w, it->px_h, expf(logf(0.5f) + f * (logf(3) - logf(0.5f))));
}

static void slide_motion(void) {
    float d[3], x, y;
    cursor_dir(d);
    if (menu_item >= 0 && menu_item < item_count && project(d, &x, &y)) slide_scale = slider_value(x);
}

/** The wheel over the slider: the next scale up or down. */
static void slide_step(int up) {
    Item *it = &items[menu_item];
    float stops[MAX_STOPS];
    int n = scale_stops(it->px_w, it->px_h, stops), at = 0;
    for (int k = 0; k < n; k++)
        if (fabsf(stops[k] - it->scale) < fabsf(stops[at] - it->scale)) at = k;
    at = up ? (at + 1 < n ? at + 1 : at) : (at > 0 ? at - 1 : 0);
    if (n) set_scale(it, stops[at]);
    slide_scale = it->scale;
}

static void menu_do(int k) {
    int i = menu_item;
    if (i < 0 || i >= item_count) {
        menu_rows = 0;
        return;
    }
    Item *it = &items[i];
    switch (menu[k].action) {
    case M_PAGE: open_menu(i, menu[k].value); return;
    case M_BACK: open_menu(i, PAGE_MAIN); return;
    case M_RESOLUTION: set_resolution(it, RESOLUTIONS[menu[k].value].w, RESOLUTIONS[menu[k].value].h); break;
    case M_FREE:
        it->free_shape = 1;
        touch();
        app_toast("Shape free: drag a corner or a side to change it (its pixels follow)");
        break;
    case M_CURVE: toggle_curve(i); break;
    case M_SQUARE: square_up(i); break;
    case M_WALL: curve_all(i); break;
    case M_ORIENT:
        orienting = orienting == i ? -1 : i;
        app_toast(orienting != i            ? "Its bar moves it again"
                  : items[i].curved ? "Its bar tilts its row now: drag it up and down"
                                    : "Its bar turns and tilts it now: drag it across or up and down");
        break;
    case M_OUT: take_out(i); break;
    case M_BRIGHTNESS:
        set_brightness(it, (float)menu[k].value * BRIGHTNESS_STEP);
        open_menu(i, PAGE_BRIGHTNESS); // kept open, to try the next
        return;
    default: return;
    }
    menu_rows = 0;
}

/** A left or right press, while arranging: the menu, a panel, or an item. */
static void space_press(int button) {
    float d[3], u = 0.5f, v = 0.5f;
    cursor_dir(d);
    if (menu_rows) {
        if (button == SDL_BUTTON_LEFT && menu_hover >= 0) {
            if (menu[menu_hover].action == M_SLIDER) {
                drag = SLIDE;
                slide_motion();
            } else {
                menu_do(menu_hover);
                // The metaspace: back by the handles it was opened from, not dropped onto the item.
                if (in_meta && !menu_rows) set_cursor_dir(menu_anchor), space_motion(0, 0);
            }
            return;
        }
        menu_rows = 0;
        if (button == SDL_BUTTON_LEFT) return;
    }
    if (panel_at(d)) {
        if (button == SDL_BUTTON_LEFT) panel_press();
        return;
    }
    if (in_meta) {
        // The metaspace: an item's dot opens its menu, its bar moves it (or turns and tilts it), a
        // corner sizes it (below); a drag across empty space draws a new display.
        space_hover(d);
        int on = dot_hover >= 0 ? dot_hover : bar_hover;
        if (on >= 0 && (dot_hover >= 0 || button == SDL_BUTTON_RIGHT)) {
            open_menu(on, PAGE_MAIN);
            return;
        }
        if (button != SDL_BUTTON_LEFT) return;
        if (bar_hover >= 0) {
            Item *it = &items[bar_hover];
            drag_item = bar_hover, drag_px = 0;
            offset_yaw = wrap(it->yaw - cursor_yaw), offset_pitch = it->pitch - cursor_pitch;
            drag = orienting == bar_hover ? ORIENT : PRESS;
            return;
        }
        if (hover < 0) {
            // As far away as the item nearest where it starts, else the usual.
            float best = -2;
            draw_distance = DEFAULT_DISTANCE;
            for (int k = 0; k < item_count; k++) {
                float c[3];
                if (items[k].dormant) continue;
                direction(items[k].yaw, items[k].pitch, c);
                if (dot3(c, d) > best) best = dot3(c, d), draw_distance = items[k].distance;
            }
            draw_yaw0 = cursor_yaw, draw_pitch0 = cursor_pitch, drag = DRAW, drag_item = -1, drag_px = 0;
            return;
        }
    }
    hover = item_at(d, &hover_corner, &hover_side, &u, &v);
    if (button == SDL_BUTTON_RIGHT) {
        if (hover >= 0) open_menu(hover, PAGE_MAIN);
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
    if (drag == MOVE_ALL && held.trigger == TRIG_BUTTON && held.code == button) {
        end_move_all();
        return;
    }
    if (button != SDL_BUTTON_LEFT) return;
    int was = drag;
    drag = NONE;
    if (was == SLIDE) {
        if (menu_item >= 0 && menu_item < item_count) {
            set_scale(&items[menu_item], slide_scale);
            open_menu(menu_item, PAGE_SCALE);
        }
        return;
    }
    if (was == PANEL_MOVE || was == MOVE_ALL) return;
    snap_x = snap_y = -1;
    if (was == DRAW) {
        // A new empty display, as drawn: the settings' height in pixels for a window's, as wide as drawn.
        Item band, *it;
        if (!drawn(&band, NULL, NULL) || !(it = add_item(WINDOW, "", NULL))) return;
        it->empty = 1, it->free_shape = 1;
        snprintf(it->name, sizeof it->name, "Empty");
        it->yaw = band.yaw, it->pitch = clampf(band.pitch, -MAX_PITCH, MAX_PITCH), it->distance = band.distance;
        it->width = width_for(it->curved, angle_wide(&band), band.distance);
        it->px_h = round_to(clampf((float)new_window.h, 240, 4320), PIXEL_STEP);
        it->px_w = round_to(clampf((float)it->px_h * band.shape, 320, 7680), PIXEL_STEP);
        it->scale = clean_scale(it->px_w, it->px_h, new_window.scale);
        touch();
        char t[200];
        snprintf(t, sizeof t, "An empty display, %d × %d at %.4g×: put the cursor on it and open an app", it->px_w, it->px_h, it->scale);
        app_toast(t);
        return;
    }
    if (drag_item < 0 || drag_item >= item_count) return;
    Item *it = &items[drag_item];
    if (was == ORIENT) {
        orient_toast(it);
        return;
    }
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
        if (has_display(it))
            snprintf(text, sizeof text, "%.0f degrees wide, %.2f m away, display %d × %d", degrees_wide(it), it->distance, it->px_w, it->px_h);
        else
            snprintf(text, sizeof text, "%.0f degrees wide, %.2f m away", degrees_wide(it), it->distance);
        app_toast(text);
    }
}

/** The glasses' picture size or distance by a wheel's turn: they go in steps, so a fine-grained
 * wheel adds up to a whole one first. */
static void glasses_step(Action a, float amount) {
    static float whole[4];
    if (host_render) {
        app_toast("The glasses hold the picture at their displays' own angle: its size and distance aren't used");
        return;
    }
    int k = (int)(a - K_GLASSES_SMALLER);
    whole[k] += amount;
    if (whole[k] < 1) return;
    whole[k] = fminf(whole[k] - 1, 0.99f);
    float step = a == K_GLASSES_SMALLER || a == K_GLASSES_NEARER ? -1 : 1;
    if (a == K_GLASSES_SMALLER || a == K_GLASSES_BIGGER) glasses_size_by(step);
    else glasses_distance_by(step);
}

/** Keys that go on while held. */
static int repeats(Action a) {
    return (a >= K_NEARER && a <= K_ZOOM_OUT) || (a >= K_TURN_LEFT && a <= K_ROLL_RIGHT) || (a >= K_GLASSES_SMALLER && a <= K_GLASSES_FARTHER);
}

/** Desk action [a], [amount] times (a wheel's notches), [fine] for a degree at a time. */
static void do_action(Action a, float amount, int fine) {
    int i = drag == MOVE || drag == RESIZE ? drag_item : hover;
    int on = i >= 0 && i < item_count;
    float step = (fine ? 1 : TURN_STEP) * amount;
    if (!on && ((a >= K_NEARER && a <= K_FARTHER) || (a >= K_TURN_LEFT && a <= K_TAKE_OUT))) {
        app_toast("Point at an item first");
        return;
    }
    switch (a) {
    case K_NEARER: distance_by(i, amount); break;
    case K_FARTHER: distance_by(i, -amount); break;
    case K_ZOOM_IN: zoom_by(amount); break;
    case K_ZOOM_OUT: zoom_by(-amount); break;
    case K_ZOOM_RESET: zoom_reset(); break;
    case K_TURN_LEFT: orient_by(i, TURN, -step); break;
    case K_TURN_RIGHT: orient_by(i, TURN, step); break;
    case K_TILT_UP: orient_by(i, TILT, step); break;
    case K_TILT_DOWN: orient_by(i, TILT, -step); break;
    case K_ROLL_LEFT: orient_by(i, ROLL, -step); break;
    case K_ROLL_RIGHT: orient_by(i, ROLL, step); break;
    case K_SQUARE: square_up(i); break;
    case K_CURVE: toggle_curve(i); break;
    case K_TAKE_OUT: take_out(i); break;
    case K_ADD_MONITOR: add_monitor(); break;
    case K_ADD_LAST_WINDOW: toggle_window(); break;
    case K_CENTER_ALL: center_all(); break;
    case K_LAYOUTS:
        if (panel_kind == P_LAYOUTS) panel_close();
        else panel_open(P_LAYOUTS);
        break;
    case K_KEYS:
        if (panel_kind == P_KEYS) panel_close();
        else panel_open(P_KEYS);
        break;
    case K_ADD_EMPTY: add_display(WINDOW); break;
    case K_ADD_VIRTUAL: add_display(VIRTUAL); break;
    case K_SETTINGS:
        if (panel_kind == P_SETTINGS) panel_close();
        else panel_open(P_SETTINGS);
        break;
    case K_GLASSES_SMALLER:
    case K_GLASSES_BIGGER:
    case K_GLASSES_NEARER:
    case K_GLASSES_FARTHER: glasses_step(a, amount); break;
    default: break;
    }
}

/** Esc: out of whatever is open, one thing at a time, and then out of arranging. */
static void escape(void) {
    if (menu_rows) menu_rows = 0;
    else if (drag != NONE) drag = NONE;
    else if (panel_kind) panel_close();
    else if (in_meta) back_from_space();
    else leave_arrange();
}

/** A key, button or wheel while arranging: what it's bound to. 1 if taken. */
static int arrange_input(const SDL_Event *e) {
    int key = e->type == SDL_EVENT_KEY_DOWN, repeat = key && e->key.repeat;
    if (panel_key(e)) return 1; // a name being typed, or new keys awaited
    if (key && e->key.key == SDLK_ESCAPE) {
        if (!repeat) escape();
        return 1;
    }
    Binding b;
    int bound = keys_from_event(e, &b);
    // The metaspace is the mouse's: typing goes back where the cursor came from (that key lost), for
    // the ones after it. The keys from any window work here (Alt+Q: arranging, with its keys), and
    // arranging's keys held with Alt or Ctrl (Alt+M: a virtual monitor, Alt+A: an empty display).
    if (in_meta && key && !panel_kind) {
        SDL_Keycode k = e->key.key;
        int modifier = k == SDLK_LSHIFT || k == SDLK_RSHIFT || k == SDLK_LCTRL || k == SDLK_RCTRL || k == SDLK_LALT || k == SDLK_RALT ||
                       k == SDLK_LGUI || k == SDLK_RGUI;
        int held_key = bound && (b.mods & (MOD_ALT | MOD_CTRL)) && keys_match(&b, 0) != K_COUNT;
        if (!modifier && !held_key && !(bound && keys_match(&b, 1) != K_COUNT)) {
            if (!repeat) back_from_space();
            return 1;
        }
    }
    if (!bound) return !key;
    float amount = 1;
    if (e->type == SDL_EVENT_MOUSE_WHEEL) {
        float d[3];
        cursor_dir(d);
        find_menu_hover(d); // the menu may have changed under a still cursor
        amount = fabsf(e->wheel.y != 0 ? e->wheel.y : e->wheel.x);
        if (menu_rows && menu_hover >= 0 && menu[menu_hover].action == M_SLIDER && !b.mods) {
            slide_step(b.trigger == TRIG_WHEEL_UP);
            return 1;
        }
        // The metaspace: the wheel over an item's bar, dot or corner brings it nearer or pushes it away.
        if (in_meta && !b.mods) {
            if (hover >= 0 && !menu_rows) distance_by(hover, b.trigger == TRIG_WHEEL_UP ? amount : -amount);
            return 1;
        }
    }
    int click = e->type == SDL_EVENT_MOUSE_BUTTON_DOWN && (b.code == SDL_BUTTON_LEFT || b.code == SDL_BUTTON_RIGHT);
    if (click && !b.mods) {
        space_press(b.code);
        return 1;
    }
    Action a = keys_match(&b, 0);
    int fine = 0;
    if (a == K_COUNT && (b.mods & MOD_SHIFT)) {
        // Shift with turn, tilt or roll: a degree at a time.
        Binding plain = b;
        plain.mods &= ~MOD_SHIFT;
        Action p = keys_match(&plain, 0);
        if (p >= K_TURN_LEFT && p <= K_ROLL_RIGHT) a = p, fine = 1;
    }
    if (a != K_COUNT) {
        if (repeat && !repeats(a)) return 1;
        if (keys_held(a)) {
            if (!repeat) start_move_all(&b);
        } else {
            do_action(a, amount, fine);
        }
        return 1;
    }
    // The ones from any window, when Hyprland didn't take them first.
    Action g = keys_match(&b, 1);
    if (g != K_COUNT) {
        if (!repeat && command_handler) command_handler(keys_id(g));
        return 1;
    }
    if (click) {
        space_press(b.code); // with a modifier nothing has
        return 1;
    }
    return !key;
}

int app_event(const SDL_Event *e) {
    switch (e->type) {
    case SDL_EVENT_WINDOW_MOUSE_ENTER:
        if (mode == ARRANGE) SDL_SetWindowRelativeMouseMode(window, true);
        return 1;
    case SDL_EVENT_WINDOW_MOUSE_LEAVE:
        // Arranging without the lock (Hyprland refused it): the cursor went off onto a monitor.
        if (mode == ARRANGE && !SDL_GetWindowRelativeMouseMode(window)) {
            mode = USE, in_meta = 0, desk_item = -1, menu_rows = 0, drag = NONE;
            panel_close();
        }
        return 1;
    case SDL_EVENT_TEXT_INPUT:
        if (mode == ARRANGE) panel_text(e->text.text);
        return 1;
    case SDL_EVENT_MOUSE_MOTION:
        if (mode == ARRANGE) space_motion(e->motion.xrel, e->motion.yrel);
        return 1;
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (mode == ARRANGE) space_release(e->button.button);
        return 1;
    case SDL_EVENT_KEY_UP:
        if (mode == ARRANGE && drag == MOVE_ALL && held.trigger == TRIG_KEY &&
            (int)SDL_GetKeyFromScancode(e->key.scancode, SDL_KMOD_NONE, false) == held.code) {
            end_move_all();
            return 1;
        }
        return 0;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_WHEEL:
        if (mode == ARRANGE) arrange_input(e);
        return 1;
    case SDL_EVENT_KEY_DOWN:
        return mode == ARRANGE ? arrange_input(e) : 0;
    }
    return 0;
}

// ---- commands from the FIFO, run on the main thread ----

#define MAX_COMMANDS 16
static pthread_mutex_t cmd_lock = PTHREAD_MUTEX_INITIALIZER;
static char cmd_queue[MAX_COMMANDS][256];
static int cmd_count;

void app_command(const char *line) {
    pthread_mutex_lock(&cmd_lock);
    if (cmd_count < MAX_COMMANDS) snprintf(cmd_queue[cmd_count++], sizeof cmd_queue[0], "%s", line);
    pthread_mutex_unlock(&cmd_lock);
}

static void cycle_filter(void);

static void run_command(const char *c) {
    if (!strcmp(c, "arrange") || !strcmp(c, "space")) {
        // Alt+Q: into arranging, or out of it onto what the cursor points at.
        if (mode == USE || in_meta) enter_arrange("asked");
        else leave_arrange();
    } else if (!strcmp(c, "add-window")) {
        toggle_window();
    } else if (!strcmp(c, "close")) {
        close_here();
    } else if (!strcmp(c, "brightness-") || !strcmp(c, "brightness+")) {
        brightness_here(c[10] == '+' ? 1 : -1);
    } else if (!strcmp(c, "filter")) {
        cycle_filter();
    } else if (!strcmp(c, "add-monitor")) {
        add_monitor();
    } else if (!strcmp(c, "zoom-reset")) {
        zoom_reset();
    } else if (!strncmp(c, "size ", 5)) {
        glasses_set_size(strtof(c + 5, NULL));
    } else if (!strncmp(c, "toast ", 6)) {
        app_toast(c + 6); // desk.py's news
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
#define MAX_LABELS 256
static Label labels[MAX_LABELS];

/** [markup] at [px], wrapped at [wrap_px] (0: not), on its dark box if [box]. */
static const Label *label_box(const char *markup, float px, int wrap_px, int box) {
    char key[600];
    snprintf(key, sizeof key, "%.0f|%d|%d|%s", px, wrap_px, box, markup);
    Label *free_slot = &labels[0];
    for (int i = 0; i < MAX_LABELS; i++) {
        if (labels[i].tex && !strcmp(labels[i].key, key)) {
            labels[i].used = now_ns();
            return &labels[i];
        }
        if (labels[i].used < free_slot->used) free_slot = &labels[i];
    }
    TextImage img;
    if (text_render(markup, px, wrap_px, box, &img) != 0) return NULL;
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

static const Label *label(const char *markup, float px, int wrap_px) { return label_box(markup, px, wrap_px, 1); }

/** [a]'s keys as markup, for the eye; good for 32 calls at once. */
static const char *kt(Action a) {
    static char out[32][96];
    static int at;
    char t[64], *e, *o = out[at++ % 32];
    keys_text(keys_get(a), t, sizeof t);
    e = g_markup_escape_text(t, -1);
    snprintf(o, sizeof out[0], "%s", e);
    g_free(e);
    return o;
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
// cursor, a white disc with a dark rim. 4: an empty display, black with a rounded white line inside
// its edge (tint: its width over its height, then the line's width, the corners' radius and how far
// in, as fractions of its height). 5: a disc of the tint's colour. 6: a line, the tint's colour, its
// long edges (v 0 and 1) smoothed. 7: a pill (a bar with round ends) of the tint's colour, along u,
// [bgr] times as long as it's thick. Everything comes out premultiplied.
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
    "  } else if (mode == 4) {\n"
    "    vec2 p = (uv - 0.5) * vec2(tint.x, 1.0);\n"
    "    vec2 q = abs(p) - (vec2(tint.x, 1.0) * 0.5 - tint.w) + tint.z;\n"
    "    float d = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - tint.z;\n"
    "    float w = fwidth(d);\n"
    "    float a = 1.0 - smoothstep(tint.y * 0.5 - w, tint.y * 0.5 + w, abs(d));\n"
    "    color = vec4(vec3(0.92 * a), 1.0);\n"
    "  } else if (mode == 5) {\n"
    "    float r = length(uv * 2.0 - 1.0);\n"
    "    float a = (1.0 - smoothstep(1.0 - 2.0 * fwidth(r), 1.0, r)) * tint.a;\n"
    "    color = vec4(tint.rgb * a, a);\n"
    "  } else if (mode == 6) {\n"
    "    float r = abs(uv.y * 2.0 - 1.0);\n"
    "    float a = (1.0 - smoothstep(1.0 - 2.0 * fwidth(r), 1.0, r)) * tint.a;\n"
    "    color = vec4(tint.rgb * a, a);\n"
    "  } else if (mode == 7) {\n"
    "    vec2 p = (uv - 0.5) * vec2(bgr, 1.0);\n"
    "    float d = length(vec2(max(abs(p.x) - (bgr * 0.5 - 0.5), 0.0), p.y)) - 0.5;\n"
    "    float w = fwidth(d);\n"
    "    float a = (1.0 - smoothstep(-w, w, d)) * tint.a;\n"
    "    color = vec4(tint.rgb * a, a);\n"
    "  } else {\n"
    "    float r = length(uv * 2.0 - 1.0);\n"
    "    float a = 1.0 - smoothstep(0.85, 1.0, r);\n"
    "    vec3 c = mix(vec3(1.0), vec3(0.05), smoothstep(0.5, 0.65, r));\n"
    "    color = vec4(c * a, a);\n"
    "  }\n"
    "}\n";

// A window's or monitor's picture through XRealDesk's filter (MIT; its RendererShaders.swift,
// shadeScreen, catmullRom, crShrink), picked per pixel by the footprint: how many of the picture's
// pixels one pixel of the frame covers. Under 1.2, Catmull-Rom bicubic from 9 bilinear taps (eased to
// bilinear from 0.9), so edges stay crisp between pixels; to 3.2, a Catmull-Rom shrink [scale] picture
// pixels a unit of its kernel (0.75 x the footprint), clamped to the pixels within one unit (no
// halos), so text doesn't shimmer as its phase drifts; past that, the mipmaps, anisotropic. [sharpen]
// above 0: an unsharp mask one frame pixel wide, clamped to its four neighbours. Values are filtered as
// they come (gamma-encoded, as the trilinear mode does), times [tint], opaque.
//
// One change from XRealDesk: its shrink is always 6 x 6 pixels, so its scale stops at 1.5 (a footprint
// of 2), and from 2 to 3.2 it aliases: offscreen, small text at 2.5 and 3 came out 4 to 5 dB further
// from a Lanczos shrink than trilinear's, strokes broken. Past scale 1.5 it's 10 x 10 here
// (crShrinkWide), so the scale keeps to 0.75 x the footprint up to 3.2: then it beats trilinear at
// every footprint measured (docs/spatial-desk.md, section 11).
static const char *WINDOW_FRAGMENT =
    "#version 300 es\n"
    "precision highp float;\n"
    "precision highp int;\n"
    "in vec2 uv;\n"
    "uniform sampler2D tex;\n"
    "uniform float bgr, sharpen;\n"
    "uniform vec4 tint;\n"
    "out vec4 color;\n"
    "vec3 catmullRom(vec2 p, vec2 size) {\n"
    "  vec2 at = p * size;\n"
    "  vec2 t1 = floor(at - 0.5) + 0.5;\n"
    "  vec2 f = at - t1;\n"
    "  vec2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));\n"
    "  vec2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);\n"
    "  vec2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));\n"
    "  vec2 w3 = f * f * (-0.5 + 0.5 * f);\n"
    "  vec2 w12 = w1 + w2;\n"
    "  vec2 t0 = (t1 - 1.0) / size, t3 = (t1 + 2.0) / size, t12 = (t1 + w2 / w12) / size;\n"
    "  vec3 r = textureLod(tex, vec2(t0.x, t0.y), 0.0).rgb * w0.x * w0.y;\n"
    "  r += textureLod(tex, vec2(t12.x, t0.y), 0.0).rgb * w12.x * w0.y;\n"
    "  r += textureLod(tex, vec2(t3.x, t0.y), 0.0).rgb * w3.x * w0.y;\n"
    "  r += textureLod(tex, vec2(t0.x, t12.y), 0.0).rgb * w0.x * w12.y;\n"
    "  r += textureLod(tex, vec2(t12.x, t12.y), 0.0).rgb * w12.x * w12.y;\n"
    "  r += textureLod(tex, vec2(t3.x, t12.y), 0.0).rgb * w3.x * w12.y;\n"
    "  r += textureLod(tex, vec2(t0.x, t3.y), 0.0).rgb * w0.x * w3.y;\n"
    "  r += textureLod(tex, vec2(t12.x, t3.y), 0.0).rgb * w12.x * w3.y;\n"
    "  r += textureLod(tex, vec2(t3.x, t3.y), 0.0).rgb * w3.x * w3.y;\n"
    "  return clamp(r, 0.0, 1.0);\n"
    "}\n"
    "float crWeight(float x) {\n"
    "  x = abs(x);\n"
    "  if (x < 1.0) return (1.5 * x - 2.5) * x * x + 1.0;\n"
    "  if (x < 2.0) return ((-0.5 * x + 2.5) * x - 4.0) * x + 2.0;\n"
    "  return 0.0;\n"
    "}\n"
    "vec3 crShrink(vec2 p, ivec2 size, float scale) {\n"
    "  vec2 at = p * vec2(size) - 0.5;\n"
    "  vec2 base = floor(at);\n"
    "  vec2 f = at - base;\n"
    "  float wx[6], wy[6];\n"
    "  float sx = 0.0, sy = 0.0;\n"
    "  for (int k = 0; k < 6; k++) {\n"
    "    wx[k] = crWeight((float(k - 2) - f.x) / scale);\n"
    "    wy[k] = crWeight((float(k - 2) - f.y) / scale);\n"
    "    sx += wx[k];\n"
    "    sy += wy[k];\n"
    "  }\n"
    "  ivec2 b = ivec2(base) - 2, last = size - 1;\n"
    "  vec3 acc = vec3(0.0), lo = vec3(1.0), hi = vec3(0.0);\n"
    "  for (int j = 0; j < 6; j++) {\n"
    "    int ty = clamp(b.y + j, 0, last.y);\n"
    "    vec3 row = vec3(0.0);\n"
    "    for (int i = 0; i < 6; i++) {\n"
    "      vec3 c = texelFetch(tex, ivec2(clamp(b.x + i, 0, last.x), ty), 0).rgb;\n"
    "      row += c * wx[i];\n"
    "      if (i >= 1 && i <= 4 && j >= 1 && j <= 4 && abs(float(i - 2) - f.x) <= scale && abs(float(j - 2) - f.y) <= scale) {\n"
    "        lo = min(lo, c);\n"
    "        hi = max(hi, c);\n"
    "      }\n"
    "    }\n"
    "    acc += row * wy[j];\n"
    "  }\n"
    "  return clamp(acc / max(sx * sy, 1e-4), lo, hi);\n"
    "}\n"
    "vec3 crShrinkWide(vec2 p, ivec2 size, float scale) {\n"
    "  vec2 at = p * vec2(size) - 0.5;\n"
    "  vec2 base = floor(at);\n"
    "  vec2 f = at - base;\n"
    "  float wx[10], wy[10];\n"
    "  float sx = 0.0, sy = 0.0;\n"
    "  for (int k = 0; k < 10; k++) {\n"
    "    wx[k] = crWeight((float(k - 4) - f.x) / scale);\n"
    "    wy[k] = crWeight((float(k - 4) - f.y) / scale);\n"
    "    sx += wx[k];\n"
    "    sy += wy[k];\n"
    "  }\n"
    "  ivec2 b = ivec2(base) - 4, last = size - 1;\n"
    "  vec3 acc = vec3(0.0), lo = vec3(1.0), hi = vec3(0.0);\n"
    "  for (int j = 0; j < 10; j++) {\n"
    "    int ty = clamp(b.y + j, 0, last.y);\n"
    "    vec3 row = vec3(0.0);\n"
    "    for (int i = 0; i < 10; i++) {\n"
    "      vec3 c = texelFetch(tex, ivec2(clamp(b.x + i, 0, last.x), ty), 0).rgb;\n"
    "      row += c * wx[i];\n"
    "      if (abs(float(i - 4) - f.x) <= scale && abs(float(j - 4) - f.y) <= scale) {\n"
    "        lo = min(lo, c);\n"
    "        hi = max(hi, c);\n"
    "      }\n"
    "    }\n"
    "    acc += row * wy[j];\n"
    "  }\n"
    "  return clamp(acc / max(sx * sy, 1e-4), lo, hi);\n"
    "}\n"
    "void main() {\n"
    "  ivec2 isize = textureSize(tex, 0);\n"
    "  vec2 size = vec2(isize), dx = dFdx(uv), dy = dFdy(uv);\n"
    "  float footprint = max(length(dx * size), length(dy * size));\n"
    "  vec2 p = clamp(uv, 0.0, 1.0);\n"
    "  vec3 c;\n"
    "  if (footprint < 1.2) {\n"
    "    c = mix(catmullRom(p, size), textureLod(tex, p, 0.0).rgb, smoothstep(0.9, 1.2, footprint));\n"
    "  } else if (footprint < 3.2) {\n"
    "    float scale = clamp(footprint * 0.75, 1.0, 2.4);\n"
    "    c = scale <= 1.5 ? crShrink(p, isize, scale) : crShrinkWide(p, isize, scale);\n"
    "  } else {\n"
    "    c = textureGrad(tex, p, dx, dy).rgb;\n"
    "  }\n"
    "  if (sharpen > 0.001 && footprint < 3.2) {\n"
    "    vec3 n = textureLod(tex, p + dy, 0.0).rgb, s = textureLod(tex, p - dy, 0.0).rgb;\n"
    "    vec3 e = textureLod(tex, p + dx, 0.0).rgb, w = textureLod(tex, p - dx, 0.0).rgb;\n"
    "    vec3 blur = (n + s + e + w) * 0.25;\n"
    "    c = clamp(c + (c - blur) * (sharpen * 1.6), min(c, min(min(n, s), min(e, w))), max(c, max(max(n, s), max(e, w))));\n"
    "  }\n"
    "  color = vec4((bgr > 0.5 ? c.bgr : c) * tint.rgb, 1.0);\n"
    "}\n";

static GLuint sky_prog, quad_prog, win_prog, vao, vbo;
static GLint u_sky_rot, u_sky_tan, u_sky_grid, u_sky_home, u_sky_phase, u_sky_layer;
static GLint u_mvp, u_mode, u_bgr, u_tint;
static GLint u_win_mvp, u_win_bgr, u_win_tint, u_win_sharpen;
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

/** The item's surface, flat or curved, grown by [grow] metres all round, as a triangle strip (a
 * position and a uv each) into [v]: how many vertices. */
static int surface_strip(const Item *it, float grow, float v[(CURVE_STEPS + 1) * 2 * 5]) {
    Surface s;
    surface_of(it, &s);
    int steps = it->curved ? CURVE_STEPS : 1;
    float w = s.hw + grow, h = s.hh + grow;
    for (int j = 0; j <= steps; j++) {
        float f = (float)j / (float)steps;
        for (int k = 0; k < 2; k++) {
            float *o = &v[(j * 2 + k) * 5];
            surface_point(&s, (f - 0.5f) * 2 * w, k ? -h : h, o, NULL);
            o[3] = f, o[4] = (float)k;
        }
    }
    return (steps + 1) * 2;
}

/** The item's surface, flat or curved, grown by [grow] metres all round. */
static void draw_surface(const float *mvp, const Item *it, float grow, int mode_, const float *tint, float bgr) {
    float v[(CURVE_STEPS + 1) * 2 * 5];
    draw_strip(mvp, v, surface_strip(it, grow, v), mode_, tint, bgr);
}

/** The part of surface [s] from [x0] to [x1] across and [y0] to [y1] up (metres from its centre,
 * along the curve if curved; past its edges too), as one flat quad, short enough not to need more,
 * drawn in [mode_] (the quad shader's) with [param] as its bgr; its u runs across, or up if [upright]. */
static void draw_shape(const float *mvp, const Surface *s, float x0, float x1, float y0, float y1, int upright, int mode_, const float *tint,
                       float param) {
    float q[4][3];
    if (upright) {
        surface_point(s, x0, y0, q[0], NULL), surface_point(s, x0, y1, q[1], NULL);
        surface_point(s, x1, y0, q[2], NULL), surface_point(s, x1, y1, q[3], NULL);
    } else {
        surface_point(s, x0, y1, q[0], NULL), surface_point(s, x1, y1, q[1], NULL);
        surface_point(s, x0, y0, q[2], NULL), surface_point(s, x1, y0, q[3], NULL);
    }
    draw_quad(mvp, q, mode_, tint, param);
}

/** A flat colour on that part of surface [s]. */
static void draw_patch(const float *mvp, const Surface *s, float x0, float x1, float y0, float y1, const float *tint) {
    draw_shape(mvp, s, x0, x1, y0, y1, 0, 1, tint, 0);
}

/** A pill on surface [s] centred at [cx], [cy], [half_len] long each way (up, if [upright]) and
 * [half_thick] thick. */
static void draw_pill(const float *mvp, const Surface *s, float cx, float cy, float half_len, float half_thick, int upright, const float *tint) {
    if (upright) draw_shape(mvp, s, cx - half_thick, cx + half_thick, cy - half_len, cy + half_len, 1, 7, tint, half_len / half_thick);
    else draw_shape(mvp, s, cx - half_len, cx + half_len, cy - half_thick, cy + half_thick, 0, 7, tint, half_len / half_thick);
}

/** Item [i]'s bar and dot (the metaspace's), as much of them as its bar_alpha. */
static void draw_handles(const float *mvp, int i) {
    const Item *it = &items[i];
    float a = it->bar_alpha;
    if (a < 0.01f || it->dormant) return;
    static const float GREY[3] = {0.6f, 0.63f, 0.68f}, LIT[3] = {0.93f, 0.95f, 0.98f}, TURNING[3] = {0.96f, 0.69f, 0.25f};
    Surface s;
    Handles h;
    surface_of(it, &s);
    handles_of(it, &s, &h);
    int held = mode == ARRANGE && drag_item == i && (drag == MOVE || drag == PRESS || drag == ORIENT);
    const float *c = orienting == i ? TURNING : held ? ACCENT : bar_hover == i ? LIT : GREY;
    float bar[4] = {c[0], c[1], c[2], a * 0.9f};
    draw_pill(mvp, &s, h.bx, h.by, h.bhw, h.bhh, 0, bar);
    // The dot, with three dark ones in it: its menu.
    const float *dc = menu_rows && menu_item == i ? ACCENT : dot_hover == i ? LIT : GREY;
    float dot[4] = {dc[0], dc[1], dc[2], a * 0.9f}, dark[4] = {0.07f, 0.08f, 0.1f, a * 0.9f};
    draw_shape(mvp, &s, h.dx - h.dr, h.dx + h.dr, h.dy - h.dr, h.dy + h.dr, 0, 5, dot, 0);
    for (int k = -1; k <= 1; k++) {
        float x = h.dx + (float)k * 0.28f * h.deg, r = 0.085f * h.deg;
        draw_shape(mvp, &s, x - r, x + r, h.dy - r, h.dy + r, 0, 5, dark, 0);
    }
}

/** The mouse pushing on past item [it]'s [edge] (the metaspace): a light just outside it there,
 * brighter and thicker as [f] goes to 1, where the cursor goes through. */
static void draw_push(const float *mvp, const Item *it, int edge, float along, float f) {
    Surface s;
    surface_of(it, &s);
    float deg = it->distance * tanf(1 / DEG) / zoom, t = (0.12f + 0.18f * f) * deg, gap = 0.15f * deg;
    float tint[4] = {ACCENT[0], ACCENT[1], ACCENT[2], 0.35f + 0.6f * f};
    if (edge <= RIGHT) {
        float half = fminf(0.2f * s.hh, 4 * deg), y = clampf((0.5f - along) * 2 * s.hh, -s.hh + half, s.hh - half);
        draw_pill(mvp, &s, (edge == RIGHT ? 1 : -1) * (s.hw + gap + t), y, half, t, 1, tint);
    } else {
        float half = fminf(0.2f * s.hw, 4 * deg), x = clampf((along - 0.5f) * 2 * s.hw, -s.hw + half, s.hw - half);
        draw_pill(mvp, &s, x, (edge == TOP ? 1 : -1) * (s.hh + gap + t), half, t, 0, tint);
    }
}

/** Label [l] on surface [s], centred [y] metres up from its middle, [per_px] metres a label pixel. */
static void draw_label_on(const float *mvp, const Surface *s, const Label *l, float y, float per_px) {
    if (!l) return;
    float w = (float)l->w * per_px / 2, h = (float)l->h * per_px / 2, q[4][3];
    static const float WHITE[4] = {1, 1, 1, 1};
    surface_point(s, -w, y + h, q[0], NULL), surface_point(s, w, y + h, q[1], NULL);
    surface_point(s, -w, y - h, q[2], NULL), surface_point(s, w, y - h, q[3], NULL);
    glBindTexture(GL_TEXTURE_2D, l->tex);
    draw_quad(mvp, q, 2, WHITE, 0);
}

/** A display with nothing of its own to show: black, a rounded white line inside its edge, [title]
 * in the middle and [hint] under it. */
static void draw_blank(const float *mvp, const Item *it, const char *title, const char *hint) {
    Surface s;
    surface_of(it, &s);
    float params[4] = {aspect_of(it), 0.006f, 0.05f, 0.03f};
    draw_surface(mvp, it, 0, 4, params, 0);
    float per_px = 2 * s.hh * 0.085f / 96; // the title's letters about a twelfth of its height
    const Label *big = label_box(title, 96, 0, 0), *small = hint ? label_box(hint, 40, 0, 0) : NULL;
    draw_label_on(mvp, &s, big, small ? 2 * s.hh * 0.03f : 0, per_px);
    if (small) draw_label_on(mvp, &s, small, -2 * s.hh * 0.06f, per_px);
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

/** A picture's mean light, linear (0 black, 1 all white), from about 16k of its [w] x [h] pixels (4
 * bytes each, blue first if [bgr]). */
static float mean_light(const uint8_t *px, int w, int h, int bgr) {
    static float lin[256];
    if (lin[255] == 0)
        for (int k = 0; k < 256; k++) lin[k] = powf((float)k / 255, 2.2f);
    int step = (int)fmaxf(1, sqrtf((float)w * (float)h / 16384)), r = bgr ? 2 : 0, b = bgr ? 0 : 2, n = 0;
    float sum = 0;
    for (int y = step / 2; y < h; y += step) {
        const uint8_t *row = px + (size_t)y * (size_t)w * 4;
        float line = 0;
        for (int x = step / 2; x < w; x += step, n++) {
            const uint8_t *p = row + (size_t)x * 4;
            line += 0.2126f * lin[p[r]] + 0.7152f * lin[p[1]] + 0.0722f * lin[p[b]];
        }
        sum += line;
    }
    return n ? sum / (float)n : 0;
}

/** A new picture for [it]. Drawn through its mipmaps last time, it gets them now, before the frame is
 * drawn (made in the middle of drawing, each cost 0.4 ms more: the driver makes them by drawing).
 * Else none: draw_picture makes them if it's now drawn small enough to use them, and switches the
 * filter only then (Mesa redoes the texture on each switch). */
static void upload(void *ctx, const uint8_t *px, int w, int h, int bgr) {
    Item *it = ctx;
    it->light = mean_light(px, w, h, bgr);
    if (!it->tex) {
        glGenTextures(1, &it->tex);
        glBindTexture(GL_TEXTURE_2D, it->tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        if (anisotropy > 1) glTexParameterf(GL_TEXTURE_2D, 0x84FE /* MAX_ANISOTROPY */, anisotropy);
        it->mipmapped = 0;
    }
    glBindTexture(GL_TEXTURE_2D, it->tex);
    if (w != it->tex_w || h != it->tex_h) glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
    else glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px);
    it->mips = it->mipmapped;
    if (it->mips) glGenerateMipmap(GL_TEXTURE_2D);
    it->tex_w = w, it->tex_h = h, it->bgr = bgr;
}

// Mipmaps cost a pass over each new picture, so they're made only for pictures drawn small enough to
// use them (upload, draw_picture): trilinear samples them past one picture pixel to a frame pixel,
// XRealDesk's filter only past 3.2 (each with a margin for the estimate below).
static const float MIPS_FROM[WF_COUNT] = {0.75f, 2.8f, 2.8f};
#define WINDOW_SHARPEN 0.35f // sharp+: XRealDesk's default strength

/** The most picture pixels one frame pixel covers anywhere on [it], drawn through [mvp] (row-major) on
 * a frame [fw] x [fh] pixels: the footprint as the window shader takes it (the longer of the picture's
 * steps for one frame pixel across and one down), at 3 x 3 points over it. 0 if none is ahead. */
static float picture_footprint(const float *mvp, const Item *it, int fw, int fh) {
    if (it->tex_w <= 0 || it->tex_h <= 0) return 0;
    Surface s;
    surface_of(it, &s);
    const float step = 4; // picture pixels
    float most = 0, su = 2 * s.hw / (float)it->tex_w * step, sv = 2 * s.hh / (float)it->tex_h * step;
    for (int j = 0; j < 3; j++)
        for (int i = 0; i < 3; i++) {
            float x = (float)(i - 1) * s.hw, y = (float)(1 - j) * s.hh;
            float pts[3][2] = {{x, y}, {x + (i == 2 ? -su : su), y}, {x, y + (j == 0 ? -sv : sv)}}, at[3][2];
            int ok = 1;
            for (int k = 0; k < 3 && ok; k++) {
                float p[3], c[4];
                surface_point(&s, pts[k][0], pts[k][1], p, NULL);
                for (int r = 0; r < 4; r++) c[r] = mvp[r * 4] * p[0] + mvp[r * 4 + 1] * p[1] + mvp[r * 4 + 2] * p[2] + mvp[r * 4 + 3];
                if (c[3] < 1e-3f) ok = 0;
                else at[k][0] = c[0] / c[3] * (float)fw / 2, at[k][1] = c[1] / c[3] * (float)fh / 2;
            }
            if (!ok) continue;
            // Frame pixels per picture pixel along its rows (a, c) and down its columns (b, d); turned
            // round, picture pixels per frame pixel: (d, -c) across and (-b, a) down, over the determinant.
            float a = (at[1][0] - at[0][0]) / step, c = (at[1][1] - at[0][1]) / step;
            float b = (at[2][0] - at[0][0]) / step, d = (at[2][1] - at[0][1]) / step, det = fabsf(a * d - b * c);
            most = fmaxf(most, det < 1e-6f ? 1e6f : fmaxf(hypotf(d, c), hypotf(b, a)) / det);
        }
    return most;
}

/** [it]'s picture on its surface through the window filter chosen, its values times [tint]. */
static void draw_picture(const float *mvp, Item *it, const float *tint, int fw, int fh) {
    int need = picture_footprint(mvp, it, fw, fh) > MIPS_FROM[window_filter];
    glBindTexture(GL_TEXTURE_2D, it->tex);
    if (need && !it->mips) glGenerateMipmap(GL_TEXTURE_2D), it->mips = 1;
    if (need != it->mipmapped) {
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, need ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR);
        it->mipmapped = need;
    }
    if (window_filter == WF_TRILINEAR) {
        draw_surface(mvp, it, 0, 0, tint, (float)it->bgr);
        return;
    }
    float v[(CURVE_STEPS + 1) * 2 * 5];
    int count = surface_strip(it, 0, v);
    glUseProgram(win_prog);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(sizeof(float) * 5 * (size_t)count), v, GL_STREAM_DRAW);
    glUniformMatrix4fv(u_win_mvp, 1, GL_TRUE, mvp);
    glUniform1f(u_win_bgr, (float)it->bgr);
    glUniform4fv(u_win_tint, 1, tint);
    glUniform1f(u_win_sharpen, window_filter == WF_SHARP_PLUS ? WINDOW_SHARPEN : 0);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, count);
    glUseProgram(quad_prog);
}

/** Alt+Shift+F: the next way of sampling the pictures, kept in the settings. */
static void cycle_filter(void) {
    static const char *SAID[WF_COUNT] = {
        "Window filter: trilinear (as before: mipmaps, one sample a pixel)",
        "Window filter: XRealDesk sharp (bicubic up close, a 6×6 to 10×10 Catmull-Rom when shrunk)",
        "Window filter: XRealDesk sharp+ (sharp, and a sharpen clamped to the pixels around)",
    };
    window_filter = (window_filter + 1) % WF_COUNT;
    save_settings();
    app_toast(SAID[window_filter]);
}


// ---- panels: the keys and the saved layouts, hung in the room where they were opened ----
//
// A panel is drawn into a picture of its own, a pixel to a pixel of the glasses where it opened, and
// shown flat, facing the viewer, as an item is. Its controls are laid out as it's drawn: hits[] has
// where each one was, in its pixels, for the cursor's ray to find. Drag it by anywhere else.

enum { H_CLOSE = 1, H_CHIP, H_RESET, H_RESET_ALL, H_OPEN, H_OVER, H_DELETE, H_YES, H_NO, H_NEW, H_NAME_SAVE, H_NAME_CANCEL,
       H_PLACE, H_RES, H_SCALE, H_CLOSE_APPS, H_DIM, H_EDGE };
#define HIT(kind, index) ((kind) << 8 | (index))
#define PANEL_DISTANCE 1.0f
#define CONFIRM_NS 4000000000ull
typedef struct {
    float x, y, w, h;
    int id;
} Hit;
static Hit hits[160];
static int hit_count, panel_hover = -1, panel_w, panel_h;
static float pm[16]; // the panel's pixel matrix while it's drawn
static GLuint panel_fbo, panel_tex;
static int panel_tex_w, panel_tex_h;
static int capturing = -1;         // the keys panel: the action whose new keys are awaited
static uint64_t reset_all_at;      // Reset all, clicked once: again before CONFIRM_NS to do it
static int confirm = -1, confirm_kind; // the layouts panel: the row asking Yes or No, and for what
static int typing, typed_fresh;    // a name being typed (fresh: the first key replaces it)
static char typed[48];

// The keys panel's rows: what they do, their one or two actions, and where.
enum { DESK_ROWS, GLOBAL_ROWS, TUNING_ROWS };
#define NOT_HOST 8
#define HOST_ONLY 16
typedef struct {
    const char *text;
    Action a, b;
    int where;
} KeyRow;
static const KeyRow KEY_ROWS[] = {
    {"Nearer · farther", K_NEARER, K_FARTHER, DESK_ROWS},
    {"Zoom in · out", K_ZOOM_IN, K_ZOOM_OUT, DESK_ROWS},
    {"Zoom back to 1×", K_ZOOM_RESET, K_COUNT, DESK_ROWS},
    {"Turn left · right", K_TURN_LEFT, K_TURN_RIGHT, DESK_ROWS},
    {"Tilt up · down", K_TILT_UP, K_TILT_DOWN, DESK_ROWS},
    {"Roll left · right", K_ROLL_LEFT, K_ROLL_RIGHT, DESK_ROWS},
    {"Square it to you", K_SQUARE, K_COUNT, DESK_ROWS},
    {"Curve it or flatten it", K_CURVE, K_COUNT, DESK_ROWS},
    {"Take it out of the space", K_TAKE_OUT, K_COUNT, DESK_ROWS},
    {"Add a monitor", K_ADD_MONITOR, K_COUNT, DESK_ROWS},
    {"Add the window used last", K_ADD_LAST_WINDOW, K_COUNT, DESK_ROWS},
    {"Add an empty display, for an app", K_ADD_EMPTY, K_COUNT, DESK_ROWS},
    {"Add a virtual monitor", K_ADD_VIRTUAL, K_COUNT, DESK_ROWS},
    {"Move everything (hold it, move the mouse)", K_MOVE_ALL, K_COUNT, DESK_ROWS},
    {"Center everything where you look", K_CENTER_ALL, K_COUNT, DESK_ROWS},
    {"Layouts", K_LAYOUTS, K_COUNT, DESK_ROWS},
    {"Keys (this panel)", K_KEYS, K_COUNT, DESK_ROWS},
    {"Settings", K_SETTINGS, K_COUNT, DESK_ROWS},
    {"Glasses picture smaller · bigger", K_GLASSES_SMALLER, K_GLASSES_BIGGER, DESK_ROWS | NOT_HOST},
    {"Glasses picture nearer · farther", K_GLASSES_NEARER, K_GLASSES_FARTHER, DESK_ROWS | NOT_HOST},
    {"Arrange the space, and back", K_ARRANGE, K_COUNT, GLOBAL_ROWS},
    {"The window used last in or out", K_ADD_WINDOW, K_COUNT, GLOBAL_ROWS},
    {"Close what the cursor is on, display and all", K_CLOSE, K_COUNT, GLOBAL_ROWS},
    {"Brightness of what the cursor is on − · +", K_DIMMER, K_BRIGHTER, GLOBAL_ROWS},
    {"Window filter: trilinear · sharp · sharp+", K_FILTER, K_COUNT, GLOBAL_ROWS},
    {"Recenter (face your front)", K_RECENTER, K_COUNT, GLOBAL_ROWS},
    {"Calibrate (glasses lying still)", K_CALIBRATE, K_COUNT, GLOBAL_ROWS},
    {"Angle grid", K_GRID, K_COUNT, GLOBAL_ROWS},
    {"Quit the desk", K_QUIT, K_COUNT, GLOBAL_ROWS},
    {"6DoF on and off", K_6DOF, K_COUNT, TUNING_ROWS},
    {"Prediction − · +", K_PREDICT_DOWN, K_PREDICT_UP, TUNING_ROWS},
    {"Pacing: vsync or late", K_PACING, K_COUNT, TUNING_ROWS},
    {"Head-locked test", K_HEADLOCK, K_COUNT, TUNING_ROWS},
    {"Lens correction on and off", K_LENS, K_COUNT, TUNING_ROWS},
    {"Lens correction − · +", K_LENS_DOWN, K_LENS_UP, TUNING_ROWS},
    {"Warp plane: far (turns only) or 1.6 m", K_PLANE, K_COUNT, TUNING_ROWS | HOST_ONLY},
    {"Stabilizer", K_STABILIZER, K_COUNT, TUNING_ROWS | NOT_HOST},
    {"Stabilizer catch-up − · +", K_CATCH_DOWN, K_CATCH_UP, TUNING_ROWS | NOT_HOST},
};
#define KEY_ROW_COUNT ((int)(sizeof KEY_ROWS / sizeof *KEY_ROWS))
#define KP_W 1400
#define KP_TOP 150
#define KP_ROW 36
#define LP_W 1000
#define LP_H 800
#define LP_TOP 168
#define LP_ROW 74
#define LP_SHOWN 6
#define SP_W 1180
#define SP_H 1010

static int shown_row(int k) { return host_render ? !(KEY_ROWS[k].where & NOT_HOST) : !(KEY_ROWS[k].where & HOST_ONLY); }

static const char *row_text(int k) {
    if (KEY_ROWS[k].a == K_ZOOM_IN && host_render) return "Zoom the space in · out";
    return KEY_ROWS[k].text;
}

static const char *action_name(Action a) {
    for (int k = 0; k < KEY_ROW_COUNT; k++)
        if (KEY_ROWS[k].a == a || KEY_ROWS[k].b == a) return row_text(k);
    return keys_id(a);
}

// ---- saved layouts: <state>/layouts/<name>.layout, a "name" line, then the layout's ----

typedef struct {
    char path[600], name[64];
    int monitors, windows;
    char apps[160];        // its windows: each one's class, resolution and scale
    time_t at;
} Saved;
static Saved saved[32];
static int saved_count;

static int newest_first(const void *a, const void *b) {
    time_t x = ((const Saved *)a)->at, y = ((const Saved *)b)->at;
    return x < y ? 1 : x > y ? -1 : 0;
}

static void list_layouts(void) {
    saved_count = 0;
    DIR *dir = opendir(layouts_dir);
    if (!dir) return;
    struct dirent *e;
    while ((e = readdir(dir)) && saved_count < 32) {
        size_t n = strlen(e->d_name);
        if (n < 8 || strcmp(e->d_name + n - 7, ".layout")) continue;
        Saved *sv = &saved[saved_count];
        snprintf(sv->path, sizeof sv->path, "%.300s/%.255s", layouts_dir, e->d_name);
        FILE *f = fopen(sv->path, "r");
        if (!f) continue;
        snprintf(sv->name, sizeof sv->name, "%.*s", (int)(n - 7), e->d_name);
        sv->monitors = sv->windows = 0, sv->apps[0] = 0;
        char line[512];
        Item it;
        while (fgets(line, sizeof line, f)) {
            if (!strncmp(line, "name ", 5)) {
                line[strcspn(line, "\r\n")] = 0;
                snprintf(sv->name, sizeof sv->name, "%.63s", line + 5);
            } else if (parse_item(line, &it)) {
                if (it.kind == OUTPUT) {
                    sv->monitors++;
                    continue;
                }
                if (it.kind == VIRTUAL) sv->monitors++;
                else sv->windows++;
                char one[96], at[24] = "";
                if (it.scale != 1) snprintf(at, sizeof at, " at %.4g×", it.scale);
                snprintf(one, sizeof one, "%s%.40s %d×%d%s", sv->apps[0] ? " · " : "",
                         it.kind == VIRTUAL ? "virtual monitor" : it.empty ? "empty" : it.cls[0] ? it.cls : "window", it.px_w, it.px_h, at);
                size_t used = strlen(sv->apps);
                if (used + strlen(one) < sizeof sv->apps) snprintf(sv->apps + used, sizeof sv->apps - used, "%s", one);
                else if (used + 6 < sizeof sv->apps && !strstr(sv->apps, " …")) snprintf(sv->apps + used, sizeof sv->apps - used, " …");
            }
        }
        fclose(f);
        struct stat st;
        sv->at = stat(sv->path, &st) == 0 ? st.st_mtime : 0;
        saved_count++;
    }
    closedir(dir);
    qsort(saved, (size_t)saved_count, sizeof *saved, newest_first);
}

/** The space as it is, kept as [name]: in [path], or a new file named after it. */
static void save_named(const char *name, const char *path) {
    char file[600], tmp[620];
    mkdir(layouts_dir, 0755);
    if (path) {
        snprintf(file, sizeof file, "%s", path);
    } else {
        char slug[48];
        int n = 0;
        for (const char *c = name; *c && n < 40; c++) {
            char ch = (char)((*c >= 'A' && *c <= 'Z') ? *c + 32 : *c);
            int ok = (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9');
            if (ok) slug[n++] = ch;
            else if (n && slug[n - 1] != '-') slug[n++] = '-';
        }
        while (n && slug[n - 1] == '-') n--;
        slug[n] = 0;
        if (!n) snprintf(slug, sizeof slug, "layout");
        for (int k = 1;; k++) {
            if (k == 1) snprintf(file, sizeof file, "%s/%s.layout", layouts_dir, slug);
            else snprintf(file, sizeof file, "%s/%s-%d.layout", layouts_dir, slug, k);
            if (access(file, F_OK) != 0) break;
        }
    }
    snprintf(tmp, sizeof tmp, "%s.tmp", file);
    FILE *f = fopen(tmp, "w");
    if (!f) {
        app_toast("Couldn't write the layout");
        return;
    }
    char clean[64];
    snprintf(clean, sizeof clean, "%s", name);
    clean[strcspn(clean, "\r\n")] = 0;
    fprintf(f, "name %s\n", clean);
    write_items(f);
    fclose(f);
    rename(tmp, file);
    list_layouts();
    int monitors = 0, windows = 0;
    for (int i = 0; i < item_count; i++) items[i].kind == WINDOW ? windows++ : monitors++;
    char t[200];
    snprintf(t, sizeof t, "Saved “%.40s”: %d monitor%s, %d window%s", clean, monitors, monitors == 1 ? "" : "s", windows, windows == 1 ? "" : "s");
    app_toast(t);
    printf("layout saved to %s\n", file);
}

/** An open window not in the space for an item: by its ID, then its class and title, then class. */
static const HyprWindow *free_window(const char *key, const char *cls, const char *want_title) {
    const HyprWindow *w = window_by_stable(key);
    if (w && !in_space(WINDOW, w->stable)) return w;
    for (int pass = 0; pass < 2 && cls[0]; pass++)
        for (int k = 0; k < window_count; k++) {
            char c[64], title[64];
            snprintf(c, sizeof c, "%s", windows[k].cls), sanitize(c);
            snprintf(title, sizeof title, "%.48s", windows[k].title), sanitize(title);
            if (strcmp(c, cls) || in_space(WINDOW, windows[k].stable) || !windows[k].mapped) continue;
            if (pass == 0 && strcmp(title, want_title)) continue;
            return &windows[k];
        }
    return NULL;
}

/** Saved layout [index] into the space. What it shares with the space stays (moved where the
 * layout has it): the same monitors, the same windows or ones of their class. The rest of the
 * space leaves (windows back to the monitors); the rest of the layout comes in, its windows found
 * among the open ones or their apps started and the windows looked for while they start. */
static void open_saved(int index) {
    if (!layout_ok) {
        app_toast("Hyprland hasn't been read yet: try again");
        return;
    }
    FILE *f = fopen(saved[index].path, "r");
    if (!f) {
        app_toast("Couldn't read that layout");
        return;
    }
    static Item want[MAX_ITEMS];
    int n = 0, of[MAX_ITEMS], taken[MAX_ITEMS] = {0};
    float z = 1, zz;
    char line[512];
    while (fgets(line, sizeof line, f)) {
        if (sscanf(line, "zoom %f", &zz) == 1) z = clampf(zz, ZOOM_MIN, ZOOM_MAX);
        else if (n < MAX_ITEMS && parse_item(line, &want[n])) n++;
    }
    fclose(f);
    // The same output or window first, then a window of the same class (and title, first).
    for (int k = 0; k < n; k++) {
        of[k] = -1;
        for (int i = 0; i < item_count && of[k] < 0; i++)
            if (!taken[i] && items[i].kind == want[k].kind && items[i].empty == want[k].empty && !strcmp(items[i].key, want[k].key))
                of[k] = i, taken[i] = 1;
    }
    for (int pass = 0; pass < 2; pass++)
        for (int k = 0; k < n; k++)
            for (int i = 0; i < item_count && of[k] < 0 && want[k].kind == WINDOW && want[k].cls[0]; i++)
                if (!taken[i] && items[i].kind == WINDOW && !items[i].empty && !strcmp(items[i].cls, want[k].cls) &&
                    (pass || !strcmp(items[i].title, want[k].title)))
                    of[k] = i, taken[i] = 1;
    uint64_t now = now_ns();
    for (int k = 0; k < n; k++)
        if (of[k] >= 0) {
            place_as(&items[of[k]], &want[k]);
            items[of[k]].seek_until = now + LAUNCH_NS;
        }
    for (int i = item_count - 1; i >= 0; i--)
        if (!taken[i]) remove_item(i);
    for (int k = 0; k < n; k++)
        if (of[k] < 0) {
            Item *it = adopt(&want[k]);
            if (it) it->seek_until = now + LAUNCH_NS;
        }
    // Windows not found: an open one now, else their apps started.
    char started[160] = "";
    for (int i = 0; i < item_count; i++) {
        Item *it = &items[i];
        if (it->kind != WINDOW || !it->dormant) continue;
        const HyprWindow *w = free_window(it->key, it->cls, it->title);
        if (w) {
            snprintf(it->key, sizeof it->key, "%s", w->stable);
            give_display(it, w);
        } else if (it->cls[0] && apps_launch(it->cls) && strlen(started) + strlen(it->cls) + 3 < sizeof started) {
            snprintf(started + strlen(started), sizeof started - strlen(started), "%s%s", started[0] ? ", " : "", it->cls);
        }
    }
    space_zoom = z;
    touch();
    char t[300];
    snprintf(t, sizeof t, "Layout “%.40s”: %d monitor%s, %d window%s%s%s", saved[index].name, saved[index].monitors, saved[index].monitors == 1 ? "" : "s",
             saved[index].windows, saved[index].windows == 1 ? "" : "s", started[0] ? "; starting " : "", started);
    app_toast(t);
    printf("layout opened from %s\n", saved[index].path);
    panel_close();
}

static void delete_saved(int index) {
    char t[160];
    snprintf(t, sizeof t, "Deleted “%.40s”", saved[index].name);
    if (unlink(saved[index].path) == 0) app_toast(t);
    list_layouts();
}

static void stop_typing(void) {
    if (typing) SDL_StopTextInput(window);
    typing = 0;
}

static void start_typing(void) {
    typing = 1, typed_fresh = 1;
    snprintf(typed, sizeof typed, "Layout %d", saved_count + 1);
    SDL_StartTextInput(window);
}

static void save_typed(void) {
    char *t = typed;
    while (*t == ' ') t++;
    for (int n = (int)strlen(t); n > 0 && t[n - 1] == ' '; n--) t[n - 1] = 0;
    if (!*t) snprintf(typed, sizeof typed, "Layout %d", saved_count + 1), t = typed;
    char name[48];
    snprintf(name, sizeof name, "%s", t);
    stop_typing();
    save_named(name, NULL);
}

static void panel_text(const char *text) {
    if (!typing) return;
    if (typed_fresh) typed[0] = 0, typed_fresh = 0;
    for (const char *c = text; *c; c++)
        if ((unsigned char)*c >= 0x20 && strlen(typed) + 1 < sizeof typed - 4) {
            size_t n = strlen(typed);
            typed[n] = *c, typed[n + 1] = 0;
        }
}

/** Typing a name, or new keys awaited: every key is for that. 1 if taken. */
static int panel_key(const SDL_Event *e) {
    if (typing) {
        if (e->type != SDL_EVENT_KEY_DOWN) return 0;
        SDL_Keycode k = e->key.key;
        if (k == SDLK_ESCAPE) stop_typing();
        else if (k == SDLK_RETURN || k == SDLK_KP_ENTER) save_typed();
        else if (k == SDLK_BACKSPACE && typed_fresh) typed[0] = 0, typed_fresh = 0;
        else if (k == SDLK_BACKSPACE) {
            size_t n = strlen(typed);
            while (n > 0 && ((unsigned char)typed[n - 1] & 0xC0) == 0x80) n--; // a whole UTF-8 letter
            if (n > 0) n--;
            typed[n] = 0;
        }
        return 1;
    }
    if (capturing < 0) return 0;
    if (e->type == SDL_EVENT_KEY_DOWN && e->key.key == SDLK_ESCAPE) {
        capturing = -1;
        app_toast("Keys as they were");
        return 1;
    }
    if (e->type == SDL_EVENT_KEY_DOWN && e->key.repeat) return 1;
    Binding b;
    if (!keys_from_event(e, &b)) return e->type == SDL_EVENT_KEY_DOWN; // a modifier alone: the rest is coming
    if (b.trigger == TRIG_BUTTON && b.code == SDL_BUTTON_LEFT && !b.mods) {
        capturing = -1; // a click elsewhere: as it was, and the click goes on
        return 0;
    }
    Action lost, a = (Action)capturing;
    char why[200], t[300], keys[64];
    if (keys_set(a, &b, &lost, why, sizeof why) != 0) {
        app_toast(why);
        return 1;
    }
    keys_text(&b, keys, sizeof keys);
    if (lost != K_COUNT) snprintf(t, sizeof t, "%s: %s   (it was “%s”'s, which has none now)", action_name(a), keys, action_name(lost));
    else snprintf(t, sizeof t, "%s: %s%s", action_name(a), keys, keys_global(a) ? "   (from any window)" : "");
    app_toast(t);
    capturing = -1;
    return 1;
}

static int panel_rows(int where) {
    int n = 0;
    for (int k = 0; k < KEY_ROW_COUNT; k++) n += (KEY_ROWS[k].where & 3) == where && shown_row(k);
    return n;
}

static void panel_open(int kind) {
    panel_close();
    panel_kind = kind;
    if (kind == P_KEYS) {
        int left = panel_rows(DESK_ROWS), right = panel_rows(GLOBAL_ROWS) + panel_rows(TUNING_ROWS) + 2;
        panel_w = KP_W, panel_h = KP_TOP + 40 + (left > right ? left : right) * KP_ROW + 90;
    } else if (kind == P_LAYOUTS) {
        list_layouts();
        panel_w = LP_W, panel_h = LP_H;
    } else {
        panel_w = SP_W, panel_h = SP_H;
    }
    // Where the viewer looks, a panel pixel to a glasses pixel there.
    float g[3], per_degree = (float)view_w / (2 * atanf(app_tan_x()) * DEG);
    gaze(g);
    memset(&panel_item, 0, sizeof panel_item);
    panel_item.yaw = yaw_of(g), panel_item.pitch = clampf(pitch_of(g), -60, 60), panel_item.distance = PANEL_DISTANCE;
    panel_item.width = width_for(0, (float)panel_w / per_degree / DEG, PANEL_DISTANCE);
    panel_item.shape = (float)panel_w / (float)panel_h;
    menu_rows = 0;
    set_cursor_dir(g);
    printf("panel: %s\n", kind == P_KEYS ? "keys" : kind == P_LAYOUTS ? "layouts" : "settings");
}

static void panel_close(void) {
    if (!panel_kind) return;
    panel_kind = P_NONE, panel_hover = -1, capturing = -1, confirm = -1, reset_all_at = 0;
    if (drag == PANEL_MOVE) drag = NONE;
    stop_typing();
}

/** 1 if world direction [d] is on the panel; what's there in panel_hover. */
static int panel_at(const float *d) {
    float u, v, t;
    panel_hover = -1;
    if (!panel_kind || !hit_item(&panel_item, d, &u, &v, &t) || u < 0 || u > 1 || v < 0 || v > 1) return 0;
    float x = u * (float)panel_w, y = v * (float)panel_h;
    for (int k = hit_count - 1; k >= 0 && panel_hover < 0; k--)
        if (x >= hits[k].x && x < hits[k].x + hits[k].w && y >= hits[k].y && y < hits[k].y + hits[k].h) panel_hover = hits[k].id;
    return 1;
}

static void reset_row(int k) {
    Action lost = K_COUNT, also = K_COUNT;
    keys_reset(KEY_ROWS[k].a, &lost);
    if (KEY_ROWS[k].b != K_COUNT) keys_reset(KEY_ROWS[k].b, &also);
    char t[200];
    if (lost == K_COUNT) lost = also;
    if (lost != K_COUNT) snprintf(t, sizeof t, "%s: back to its keys   (“%s” has none now)", row_text(k), action_name(lost));
    else snprintf(t, sizeof t, "%s: back to its keys", row_text(k));
    app_toast(t);
}

/** A left press on the panel, on what panel_at found. */
static void panel_press(void) {
    int id = panel_hover, kind = id >> 8, index = id & 0xFF;
    if (id < 0) {
        drag = PANEL_MOVE, offset_yaw = wrap(panel_item.yaw - cursor_yaw), offset_pitch = panel_item.pitch - cursor_pitch;
        return;
    }
    if (kind != H_YES && kind != H_NO) confirm = -1;
    switch (kind) {
    case H_CLOSE: panel_close(); break;
    case H_CHIP: {
        capturing = index;
        char t[200];
        snprintf(t, sizeof t, "%s: press the new keys, click a mouse button or turn the wheel   (Esc: as it was)", action_name((Action)index));
        app_toast(t);
        break;
    }
    case H_RESET: reset_row(index); break;
    case H_RESET_ALL:
        if (reset_all_at && now_ns() - reset_all_at < CONFIRM_NS) {
            keys_reset_all();
            reset_all_at = 0;
            app_toast("Every key back to its default");
        } else {
            reset_all_at = now_ns();
            app_toast("Click Reset all again to put every key back");
        }
        break;
    case H_OPEN: open_saved(index); break;
    case H_OVER:
    case H_DELETE: confirm = index, confirm_kind = kind; break;
    case H_YES:
        if (confirm_kind == H_OVER) save_named(saved[index].name, saved[index].path);
        else delete_saved(index);
        confirm = -1;
        break;
    case H_NO: confirm = -1; break;
    case H_NEW: start_typing(); break;
    case H_NAME_SAVE: save_typed(); break;
    case H_NAME_CANCEL: stop_typing(); break;
    case H_PLACE:
        place_at_cursor = index == 0;
        save_settings();
        app_toast(place_at_cursor ? "New things go where the cursor is (while arranging)" : "New things go where you look");
        break;
    case H_RES:
    case H_SCALE: {
        Shape *sh = (index >> 4) ? &new_virtual : &new_window;
        if (kind == H_RES) {
            sh->w = RESOLUTIONS[index & 15].w, sh->h = RESOLUTIONS[index & 15].h;
            sh->scale = clean_scale(sh->w, sh->h, sh->scale);
        } else {
            float stops[MAX_STOPS];
            int n = scale_stops(sh->w, sh->h, stops), at = 0;
            for (int k = 0; k < n; k++)
                if (fabsf(stops[k] - sh->scale) < fabsf(stops[at] - sh->scale)) at = k;
            at = (index & 1) ? (at + 1 < n ? at + 1 : at) : (at > 0 ? at - 1 : 0);
            if (n) sh->scale = stops[at];
        }
        save_settings();
        char t[200];
        snprintf(t, sizeof t, "A new %s: %d × %d at %.4g×, laid out in %d × %d", (index >> 4) ? "virtual monitor" : "window's display", sh->w, sh->h,
                 sh->scale, (int)roundf((float)sh->w / sh->scale), (int)roundf((float)sh->h / sh->scale));
        app_toast(t);
        break;
    }
    case H_EDGE: {
        metaspace = index == 0;
        save_settings();
        want_edges();
        char t[200];
        if (metaspace) snprintf(t, sizeof t, "Off an item's edge, the cursor goes into the space: arrange there by the mouse alone");
        else snprintf(t, sizeof t, "The cursor stops at an item's edge: arrange with %s", kt(K_ARRANGE));
        app_toast(t);
        break;
    }
    case H_CLOSE_APPS:
        close_moves_apps = index == 1;
        save_settings();
        app_toast(close_moves_apps ? "Closing a virtual monitor moves its apps to your monitor" : "Closing a virtual monitor closes its apps");
        break;
    case H_DIM: {
        dim_level = index;
        save_settings();
        char t[160];
        if (dim_level) snprintf(t, sizeof t, "Bright screens dimmed: a white one shown at %.0f%%", DIM_WHITE[dim_level] * 100);
        else snprintf(t, sizeof t, "Bright screens not dimmed");
        app_toast(t);
        break;
    }
    }
}

// Drawing, in the panel's pixels (top-left 0, 0).

static void p_rect(float x, float y, float w, float h, const float *rgba) {
    float c[4][3];
    pixel_corners(x, y, w, h, c);
    draw_quad(pm, c, 1, rgba, 0);
}

static void add_hit(float x, float y, float w, float h, int id) {
    if (hit_count < (int)(sizeof hits / sizeof *hits)) hits[hit_count++] = (Hit){x, y, w, h, id};
}

/** Text with its glyphs' top-left at [x], [y] (its box's padding before it); its label. */
static const Label *p_text(const char *markup, float px, float x, float y, int wrap) {
    const Label *l = label_box(markup, px, wrap, 0);
    float pad = ceilf(px * 0.45f);
    if (l) draw_label_px(pm, l, x - pad, y - pad, 1);
    return l;
}

/** A button: its box (lit, or brighter under the cursor), its text in the middle, its hit. */
static void p_button(const char *markup, float x, float y, float w, float h, int id, int lit) {
    float base[4] = {0.17f, 0.19f, 0.25f, 1}, under[4] = {ACCENT[0] * 0.5f, ACCENT[1] * 0.5f, ACCENT[2] * 0.5f, 1},
          on[4] = {ACCENT[0] * 0.85f, ACCENT[1] * 0.85f, ACCENT[2] * 0.85f, 1};
    p_rect(x, y, w, h, lit ? on : panel_hover == id ? under : base);
    const Label *l = label_box(markup, 17, 0, 0);
    if (l) draw_label_px(pm, l, roundf(x + w / 2 - (float)l->w / 2), roundf(y + h / 2 - (float)l->h / 2), 1);
    add_hit(x, y, w, h, id);
}

static void p_title(const char *title) {
    p_text(title, 30, 28, 22, 0);
    p_button("✕", (float)panel_w - 28 - 44, 20, 44, 40, HIT(H_CLOSE, 0), 0);
}

static void draw_keys_panel(void) {
    p_title("<b>Keys</b>");
    p_button(reset_all_at && now_ns() - reset_all_at < CONFIRM_NS ? "<b>Click again: reset all</b>" : "Reset all", (float)panel_w - 28 - 44 - 16 - 250,
             20, 250, 40, HIT(H_RESET_ALL, 0), reset_all_at && now_ns() - reset_all_at < CONFIRM_NS);
    p_text("<span foreground='#c8d0e0'>Click a key, then press the new one: a key, a mouse button or a turn of the wheel, with any of "
           "Ctrl, Alt, Shift and Super. Esc leaves it as it was; ↺ puts a row back. The ones from any window need Alt, Ctrl or Super.</span>",
           17, 28, 82, panel_w - 56);
    const float col_w = 655, chip_w = 168, chip_h = 30, dim[4] = {0.12f, 0.13f, 0.17f, 1};
    for (int col = 0; col < 2; col++) {
        float x = 28 + (float)col * (col_w + 34), y = KP_TOP;
        for (int where = col ? GLOBAL_ROWS : DESK_ROWS; where <= (col ? TUNING_ROWS : DESK_ROWS); where++) {
            static const char *HEADS[] = {"While arranging", "From any window", "Tuning"};
            char head[96];
            snprintf(head, sizeof head, "<b><span foreground='#4fc3f7'>%s</span></b>", HEADS[where]);
            p_text(head, 19, x, y + 4, 0);
            y += 40;
            for (int k = 0; k < KEY_ROW_COUNT; k++) {
                const KeyRow *r = &KEY_ROWS[k];
                if ((r->where & 3) != where || !shown_row(k)) continue;
                if ((int)((y - KP_TOP) / KP_ROW) % 2) p_rect(x - 8, y - 3, col_w + 16, KP_ROW, dim);
                p_text(row_text(k), 18, x, y + 5, 0);
                int changed = !keys_is_default(r->a) || (r->b != K_COUNT && !keys_is_default(r->b));
                float cx = x + col_w - 40 - chip_w;
                for (int c = r->b != K_COUNT ? 1 : 0; c >= 0; c--) {
                    Action a = c ? r->b : r->a;
                    char t[128];
                    if (capturing == (int)a) snprintf(t, sizeof t, "<b>press…</b>");
                    else snprintf(t, sizeof t, "%s", kt(a));
                    p_button(t, cx, y, chip_w, chip_h, HIT(H_CHIP, a), capturing == (int)a);
                    cx -= chip_w + 8;
                }
                if (changed) p_button("↺", x + col_w - 34, y, 34, chip_h, HIT(H_RESET, k), 0);
                y += KP_ROW;
            }
            y += 14;
        }
    }
    char foot[400];
    snprintf(foot, sizeof foot,
             "<span foreground='#a8b0c0'>Always: drag an item to move it, a corner to size it · right click: its menu · double click: use it there · "
             "Esc: out of this, then back · Shift with turn, tilt or roll: 1° at a time. Kept in ~/.config/xreal-desk/keys.</span>");
    p_text(foot, 16, 28, (float)panel_h - 62, panel_w - 56);
}

static void draw_layouts_panel(void) {
    p_title("<b>Layouts</b>");
    p_text("<span foreground='#c8d0e0'>The space as it is now, kept under a name: its monitors, virtual monitors, windows and empty "
           "displays, where each one is, each one's resolution and scale, and the zoom, around the front you face when you recenter. "
           "Opening one puts it back: windows come from the open ones, or their apps are started.</span>",
           17, 28, 82, panel_w - 56);
    float y = LP_TOP;
    const float dim[4] = {0.12f, 0.13f, 0.17f, 1};
    if (!saved_count) p_text("<span foreground='#a8b0c0'>Nothing saved yet.</span>", 19, 28, y + 12, 0);
    for (int k = 0; k < saved_count && k < LP_SHOWN; k++, y += LP_ROW) {
        Saved *sv = &saved[k];
        if (k % 2) p_rect(20, y - 4, (float)panel_w - 40, LP_ROW, dim);
        char t[300], when[48], *name = g_markup_escape_text(sv->name, -1);
        strftime(when, sizeof when, "%e %b %H:%M", localtime(&sv->at));
        snprintf(t, sizeof t, "<b>%.40s</b>   <span size='85%%' foreground='#a8b0c0'>%d monitor%s · %d window%s · %s</span>", name, sv->monitors,
                 sv->monitors == 1 ? "" : "s", sv->windows, sv->windows == 1 ? "" : "s", when);
        g_free(name);
        p_text(t, 20, 32, y + 6, 0);
        if (sv->apps[0]) {
            char *apps = g_markup_escape_text(sv->apps, -1);
            snprintf(t, sizeof t, "<span foreground='#a8b0c0'>%.250s</span>", apps);
            g_free(apps);
            p_text(t, 16, 32, y + 40, 0);
        }
        float bx = (float)panel_w - 28;
        if (confirm == k) {
            bx -= 90, p_button("No", bx, y + 2, 90, 38, HIT(H_NO, k), 0);
            bx -= 10 + 200, p_button(confirm_kind == H_OVER ? "<b>Save over it?</b>" : "<b>Delete it?</b>", bx, y + 2, 200, 38, HIT(H_YES, k), 1);
        } else {
            bx -= 100, p_button("Delete", bx, y + 2, 100, 38, HIT(H_DELETE, k), 0);
            bx -= 10 + 130, p_button("Save over", bx, y + 2, 130, 38, HIT(H_OVER, k), 0);
            bx -= 10 + 100, p_button("<b>Open</b>", bx, y + 2, 100, 38, HIT(H_OPEN, k), 0);
        }
    }
    if (saved_count > LP_SHOWN) {
        char t[96];
        snprintf(t, sizeof t, "<span foreground='#a8b0c0'>and %d older</span>", saved_count - LP_SHOWN);
        p_text(t, 16, 32, y + 4, 0);
    }
    y = (float)panel_h - 150;
    if (typing) {
        char t[200], *name = g_markup_escape_text(typed, -1);
        if (typed_fresh) snprintf(t, sizeof t, "Name:  <span background='#2a6f8f'>%s</span>▏", name);
        else snprintf(t, sizeof t, "Name:  %s▏", name);
        g_free(name);
        const float field[4] = {0.03f, 0.04f, 0.06f, 1};
        p_rect(28, y, (float)panel_w - 56 - 250, 48, field);
        p_text(t, 21, 42, y + 12, 0);
        p_button("<b>Save</b>", (float)panel_w - 28 - 240, y + 4, 120, 40, HIT(H_NAME_SAVE, 0), 1);
        p_button("Cancel", (float)panel_w - 28 - 110, y + 4, 110, 40, HIT(H_NAME_CANCEL, 0), 0);
    } else {
        p_button("+   Save the space as a new layout", 28, y, (float)panel_w - 56, 48, HIT(H_NEW, 0), 0);
    }
    char foot[300];
    snprintf(foot, sizeof foot,
             "<span foreground='#a8b0c0'>Before saving: %s moves everything together, %s centers it where you look. Typing a name: Enter "
             "saves, Esc doesn't.</span>",
             kt(K_MOVE_ALL), kt(K_CENTER_ALL));
    p_text(foot, 16, 28, (float)panel_h - 70, panel_w - 56);
}

/** One of the settings' shapes: its resolution chips and its scale, at [y]; [which] 0 a window's, 1 a
 * virtual monitor's. */
static void draw_shape_setting(const Shape *sh, int which, float y) {
    float x = 28, w = ((float)panel_w - 56 - (RESOLUTION_COUNT - 1) * 10) / RESOLUTION_COUNT;
    for (int k = 0; k < RESOLUTION_COUNT; k++, x += w + 10) {
        char t[160];
        int on = sh->w == RESOLUTIONS[k].w && sh->h == RESOLUTIONS[k].h;
        snprintf(t, sizeof t, "<b>%d × %d</b>\n<span size='85%%' foreground='%s'>%s</span>", RESOLUTIONS[k].w, RESOLUTIONS[k].h,
                 on ? "#e8f4ff" : "#a8b0c0", RESOLUTIONS[k].note);
        p_button(t, x, y, w, 56, HIT(H_RES, which << 4 | k), on);
    }
    y += 72;
    p_text("Scale", 19, 28, y + 9, 0);
    p_button("<b>−</b>", 104, y, 48, 40, HIT(H_SCALE, which << 4 | 0), 0);
    char t[160];
    snprintf(t, sizeof t, "<b>%.4g×</b>", sh->scale);
    const Label *l = label_box(t, 21, 0, 0);
    if (l) draw_label_px(pm, l, roundf(104 + 48 + 50 - (float)l->w / 2), y + 20 - (float)l->h / 2, 1);
    p_button("<b>+</b>", 252, y, 48, 40, HIT(H_SCALE, which << 4 | 1), 0);
    snprintf(t, sizeof t, "<span foreground='#a8b0c0'>its windows lay out in %d × %d   (%s)</span>", (int)roundf((float)sh->w / sh->scale),
             (int)roundf((float)sh->h / sh->scale), sh->scale > 1 ? "bigger text" : sh->scale < 1 ? "more room" : "a point a pixel");
    p_text(t, 18, 324, y + 10, 0);
}

static void draw_settings_panel(void) {
    p_title("<b>Settings</b>");
    p_text("<span foreground='#c8d0e0'>Where new things go, the resolution and scale they're made at, and how bright screens are shown. "
           "Something already in the space: right click it for its own.</span>",
           17, 28, 82, panel_w - 56);
    char t[300];
    float y = 140, half = ((float)panel_w - 56 - 12) / 2;
    snprintf(t, sizeof t, "<b><span foreground='#4fc3f7'>New things go</span></b>   <span foreground='#a8b0c0'>%s, %s, %s, %s while arranging</span>",
             kt(K_ADD_EMPTY), kt(K_ADD_VIRTUAL), kt(K_ADD_MONITOR), kt(K_ADD_LAST_WINDOW));
    p_text(t, 19, 28, y, 0);
    p_button("Where the cursor is", 28, y + 36, half, 44, HIT(H_PLACE, 0), place_at_cursor);
    p_button("Where you look", 28 + half + 12, y + 36, half, 44, HIT(H_PLACE, 1), !place_at_cursor);
    y += 110;
    snprintf(t, sizeof t, "<b><span foreground='#4fc3f7'>A window's new display</span></b>   <span foreground='#a8b0c0'>%s, %s, %s</span>",
             kt(K_ADD_LAST_WINDOW), kt(K_ADD_WINDOW), kt(K_ADD_EMPTY));
    p_text(t, 19, 28, y, 0);
    draw_shape_setting(&new_window, 0, y + 36);
    y += 176;
    snprintf(t, sizeof t, "<b><span foreground='#4fc3f7'>A new virtual monitor</span></b>   <span foreground='#a8b0c0'>%s</span>", kt(K_ADD_VIRTUAL));
    p_text(t, 19, 28, y, 0);
    draw_shape_setting(&new_virtual, 1, y + 36);
    y += 176;
    snprintf(t, sizeof t, "<b><span foreground='#4fc3f7'>Closing a virtual monitor</span></b>   <span foreground='#a8b0c0'>%s with the cursor on it</span>",
             kt(K_CLOSE));
    p_text(t, 19, 28, y, 0);
    p_button("Closes its apps too", 28, y + 36, half, 44, HIT(H_CLOSE_APPS, 0), !close_moves_apps);
    p_button("Moves its apps to your monitor", 28 + half + 12, y + 36, half, 44, HIT(H_CLOSE_APPS, 1), close_moves_apps);
    y += 110;
    snprintf(t, sizeof t, "<b><span foreground='#4fc3f7'>Off an item's edge</span></b>   <span foreground='#a8b0c0'>where nothing is next to it, "
             "pushed on past it</span>");
    p_text(t, 19, 28, y, 0);
    p_button("Into the space: arrange by the mouse", 28, y + 36, half, 44, HIT(H_EDGE, 0), metaspace);
    snprintf(t, sizeof t, "The cursor stops: arrange with %s", kt(K_ARRANGE));
    p_button(t, 28 + half + 12, y + 36, half, 44, HIT(H_EDGE, 1), !metaspace);
    y += 110;
    snprintf(t, sizeof t, "<b><span foreground='#4fc3f7'>Bright screens</span></b>   <span foreground='#a8b0c0'>dimmed as they fill with white; "
             "dark ones left alone. One display's own: %s and %s</span>", kt(K_DIMMER), kt(K_BRIGHTER));
    p_text(t, 19, 28, y, 0);
    float quarter = ((float)panel_w - 56 - 3 * 12) / DIM_LEVELS;
    for (int k = 0; k < DIM_LEVELS; k++) {
        if (k) snprintf(t, sizeof t, "%s   <span foreground='%s'>white at %.0f%%</span>", k == 1 ? "Gentle" : k == 2 ? "Medium" : "Strong",
                        k == dim_level ? "#e8f4ff" : "#a8b0c0", DIM_WHITE[k] * 100);
        else snprintf(t, sizeof t, "Not dimmed");
        p_button(t, 28 + (float)k * (quarter + 12), y + 36, quarter, 44, HIT(H_DIM, k), k == dim_level);
    }
    p_text("<span foreground='#a8b0c0'>A window's display closes with its app (an app asking to save goes to your monitor instead). "
           "Kept in ~/.config/xreal-desk/settings.</span>",
           16, 28, (float)panel_h - 62, panel_w - 56);
}

/** The panel's picture, drawn again (its hover, the keys, the names change as it's used). */
static void panel_render(void) {
    GLint prev, vp[4];
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prev);
    glGetIntegerv(GL_VIEWPORT, vp);
    if (!panel_fbo) glGenFramebuffers(1, &panel_fbo), glGenTextures(1, &panel_tex);
    if (panel_tex_w != panel_w || panel_tex_h != panel_h) {
        glBindTexture(GL_TEXTURE_2D, panel_tex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, panel_w, panel_h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        if (anisotropy > 1) glTexParameterf(GL_TEXTURE_2D, 0x84FE /* MAX_ANISOTROPY */, anisotropy);
        glBindFramebuffer(GL_FRAMEBUFFER, panel_fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, panel_tex, 0);
        panel_tex_w = panel_w, panel_tex_h = panel_h;
    }
    glBindFramebuffer(GL_FRAMEBUFFER, panel_fbo);
    glViewport(0, 0, panel_w, panel_h);
    glUseProgram(quad_prog);
    glBindVertexArray(vao);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glActiveTexture(GL_TEXTURE0);
    // Pixel y down the panel is up its picture's rows: row 0 is its top, as an item's is.
    float m[16] = {2.0f / (float)panel_w, 0, 0, -1, 0, 2.0f / (float)panel_h, 0, -1, 0, 0, 1, 0, 0, 0, 0, 1};
    memcpy(pm, m, sizeof pm);
    const float edge[4] = {ACCENT[0] * 0.6f, ACCENT[1] * 0.6f, ACCENT[2] * 0.6f, 1}, back[4] = {0.07f, 0.08f, 0.11f, 1};
    p_rect(0, 0, (float)panel_w, (float)panel_h, edge);
    p_rect(3, 3, (float)panel_w - 6, (float)panel_h - 6, back);
    hit_count = 0;
    if (panel_kind == P_KEYS) draw_keys_panel();
    else if (panel_kind == P_LAYOUTS) draw_layouts_panel();
    else draw_settings_panel();
    glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)prev);
    glViewport(vp[0], vp[1], vp[2], vp[3]);
    glBindTexture(GL_TEXTURE_2D, panel_tex);
    glGenerateMipmap(GL_TEXTURE_2D);
    glDisable(GL_BLEND);
}

void app_init(SDL_Window *win, const char *mirror, float tan_x, const char *state_dir) {
    window = win;
    base_tan_x = tan_x;
    started_at = now_ns();
    testing = getenv("XDESK_TEST") != NULL;
    // The mouse while arranging moves as the cursor does on a monitor, with Hyprland's acceleration
    // (SDL's relative mode gives the bare motion otherwise): space_rate.
    SDL_SetHint(SDL_HINT_MOUSE_RELATIVE_SYSTEM_SCALE, "1");
    if (mirror && strcmp(mirror, "none")) snprintf(mirror_name, sizeof mirror_name, "%s", mirror);
    snprintf(layout_path, sizeof layout_path, "%s/layout", state_dir);
    snprintf(layouts_dir, sizeof layouts_dir, "%s/layouts", state_dir);
    // The keys: the user's own in <config>/xreal-desk/keys; the global ones for desk.py to bind.
    char keys_path[512], binds_path[512];
    const char *config = getenv("XDG_CONFIG_HOME"), *user_home = getenv("HOME"), *runtime = getenv("XDG_RUNTIME_DIR");
    if (config) snprintf(keys_path, sizeof keys_path, "%s/xreal-desk/keys", config);
    else snprintf(keys_path, sizeof keys_path, "%s/.config/xreal-desk/keys", user_home ? user_home : ".");
    if (testing) snprintf(binds_path, sizeof binds_path, "%s/xdesk.binds", state_dir);
    else snprintf(binds_path, sizeof binds_path, "%s/xdesk.binds", runtime ? runtime : "/tmp");
    keys_init(keys_path, binds_path);
    if (config) snprintf(settings_path, sizeof settings_path, "%s/xreal-desk/settings", config);
    else snprintf(settings_path, sizeof settings_path, "%s/.config/xreal-desk/settings", user_home ? user_home : ".");
    load_settings();
    sky_prog = program(SKY_VERTEX, SKY_FRAGMENT);
    u_sky_rot = glGetUniformLocation(sky_prog, "headToWorld"), u_sky_tan = glGetUniformLocation(sky_prog, "tanXY");
    u_sky_grid = glGetUniformLocation(sky_prog, "grid"), u_sky_phase = glGetUniformLocation(sky_prog, "phase");
    u_sky_home = glGetUniformLocation(sky_prog, "home");
    u_sky_layer = glGetUniformLocation(sky_prog, "layer");
    quad_prog = program(QUAD_VERTEX, QUAD_FRAGMENT);
    u_mvp = glGetUniformLocation(quad_prog, "mvp"), u_mode = glGetUniformLocation(quad_prog, "mode");
    u_bgr = glGetUniformLocation(quad_prog, "bgr"), u_tint = glGetUniformLocation(quad_prog, "tint");
    win_prog = program(QUAD_VERTEX, WINDOW_FRAGMENT);
    u_win_mvp = glGetUniformLocation(win_prog, "mvp"), u_win_bgr = glGetUniformLocation(win_prog, "bgr");
    u_win_tint = glGetUniformLocation(win_prog, "tint"), u_win_sharpen = glGetUniformLocation(win_prog, "sharpen");
    glUseProgram(win_prog);
    glUniform1i(glGetUniformLocation(win_prog, "tex"), 0);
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
    handview_init(testing ? 0 : 47996); // the hand mouse's hand, which a test leaves to the running desk
    if (hypr_init() == 0) {
        if (!testing) displays_start(); // it takes back XDESK-n outputs: a running desk's, in a test
        // The metaspace's edge strips; without them, off an edge is into the space at once.
        if (!testing) edges_ready = edges_start() == 0;
        printf("edge strips: %s\n", edges_ready ? "on" : testing ? "not in a test" : "none (the compositor lacks them)");
        pthread_t t;
        pthread_create(&t, NULL, hypr_thread, NULL);
        pthread_detach(t);
    } else {
        printf("no Hyprland socket: the mouse can't use or arrange the space\n");
    }
}

int app_prepare(int w, int h) {
    view_w = w, view_h = h;
    char queued[MAX_COMMANDS][256];
    pthread_mutex_lock(&cmd_lock);
    int n = cmd_count;
    memcpy(queued, cmd_queue, sizeof queued);
    cmd_count = 0;
    pthread_mutex_unlock(&cmd_lock);
    sync_items();
    want_edges();
    for (int i = 0; i < n; i++) run_command(queued[i]);
    // A window just given its display: the cursor onto it, if it's in use.
    for (int i = 0; i < item_count; i++)
        if (items[i].jump_in && items[i].reachable) {
            int only_dragged = items[i].jump_in == 2;
            items[i].jump_in = 0;
            if (mode == USE && (!only_dragged || window_dragged)) send_cursor(i, items[i].jump_u, items[i].jump_v);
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

/** The scale page's slider at screen [x], [y]: a track along the scales from 0.5 to 3 (as their
 * logs), a tick at each the display's pixels take, the knob at the one chosen. */
static void draw_slider(const float *screen, float x, float y) {
    if (menu_item < 0 || menu_item >= item_count) return;
    const Item *it = &items[menu_item];
    float stops[MAX_STOPS], q[4][3], lo = logf(0.5f), span = logf(3) - lo;
    int n = scale_stops(it->px_w, it->px_h, stops);
    const float box[4] = {0.05f, 0.06f, 0.09f, 0.82f}, track[4] = {0.45f, 0.48f, 0.55f, 1}, tick[4] = {0.7f, 0.72f, 0.78f, 1};
    slider_x0 = x + 26, slider_w = 480;
    pixel_corners(x, y, slider_w + 52, 70, q);
    draw_quad(screen, q, 1, box, 0);
    pixel_corners(slider_x0, y + 24, slider_w, 4, q);
    draw_quad(screen, q, 1, track, 0);
    for (int k = 0; k < n; k++) {
        pixel_corners(roundf(slider_x0 + (logf(stops[k]) - lo) / span * slider_w) - 1, y + 17, 2, 18, q);
        draw_quad(screen, q, 1, tick, 0);
    }
    static const float MARKS[] = {0.5f, 0.75f, 1, 1.5f, 2, 3};
    for (int k = 0; k < 6; k++) {
        char t[16];
        snprintf(t, sizeof t, "%g×", MARKS[k]);
        const Label *l = label_box(t, 14, 0, 0);
        if (l) draw_label_px(screen, l, roundf(slider_x0 + (logf(MARKS[k]) - lo) / span * slider_w - (float)l->w / 2), y + 36, 0.9f);
    }
    float kx = slider_x0 + (logf(slide_scale) - lo) / span * slider_w;
    pixel_corners(roundf(kx) - 7, y + 12, 14, 28, q);
    draw_quad(screen, q, 1, ACCENT, 0);
}

// ---- the hand mouse's hand (handview.h) ----

#define HAND_FRESH_NS 250000000ull     // an older hand has moved on: not drawn where it was
#define HAND_SHOWN_NS 3000000000ull    // the line at the bottom stays this long after the hand mouse's last word
#define HAND_LEGEND_NS 12000000000ull  // and the gestures over it, from when it starts
#define HAND_CLICK_NS 400000000ull     // "Click" said this long after a press let go

static const int HAND_BONES[][2] = {{0, 1},   {1, 2},   {2, 3},   {3, 4},   {0, 5},   {5, 6},   {6, 7},   {7, 8},
                                    {0, 9},   {9, 10},  {10, 11}, {11, 12}, {0, 13},  {13, 14}, {14, 15}, {15, 16},
                                    {0, 17},  {17, 18}, {18, 19}, {19, 20}, {5, 9},   {9, 13},  {13, 17}};
// By the gesture (HAND_*): none, pointing, left button, right button, scrolling, too low.
static const float HAND_COLOURS[][4] = {{0.6f, 0.6f, 0.65f, 0.6f}, {0.8f, 0.92f, 1, 0.9f}, {0.35f, 1, 0.5f, 1},
                                        {1, 0.68f, 0.25f, 1},      {0.72f, 0.58f, 1, 1},   {0.55f, 0.57f, 0.62f, 0.45f}};
static const char *HAND_HEX[] = {"#9aa0aa", "#cce9ff", "#5aff80", "#ffad40", "#b894ff", "#8c919e"};

/** A line [width] px wide from [x0], [y0] to [x1], [y1] (screen pixels). */
static void draw_line_px(const float *screen, float x0, float y0, float x1, float y1, float width, const float *tint) {
    float dx = x1 - x0, dy = y1 - y0, l = sqrtf(dx * dx + dy * dy);
    if (l < 0.5f) return;
    float nx = -dy / l * width / 2, ny = dx / l * width / 2;
    float q[4][3] = {{x0 + nx, y0 + ny, 0}, {x1 + nx, y1 + ny, 0}, {x0 - nx, y0 - ny, 0}, {x1 - nx, y1 - ny, 0}};
    draw_quad(screen, q, 6, tint, 0);
}

static void draw_disc_px(const float *screen, float x, float y, float r, const float *tint) {
    float q[4][3];
    pixel_corners(x - r, y - r, 2 * r, 2 * r, q);
    draw_quad(screen, q, 5, tint, 0);
}

/** What the hand mouse makes of the hand: its joints over the real hand, coloured by the gesture; the
 * thumb's lines to the index and middle fingertips, lighting up as a pinch nears; the gesture's name
 * by the wrist; and at [left], [bottom], the gesture in words wherever the hand is (the camera sees
 * much more than the picture shows), with the gestures listed for the first seconds. */
static void draw_hand(const float *screen, int ready, float left, float bottom) {
    static uint64_t since, click_until;
    static int was_state, was_held;
    static const char *click;
    uint64_t t = now_ns();
    const HandView *hv = handview_latest(t, HAND_SHOWN_NS);
    if (!hv) {
        since = 0, was_state = HAND_NONE;
        return;
    }
    if (!since) since = t;
    int st = hv->state < HAND_OFF ? hv->state : HAND_NONE, held = (hv->flags & HAND_PRESS_HELD) != 0;
    // A press let go before the hand moved was a click.
    if (st != was_state && (was_state == HAND_LEFT || was_state == HAND_RIGHT) && was_held)
        click = was_state == HAND_LEFT ? "Click" : "Right click", click_until = t + HAND_CLICK_NS;
    was_state = st, was_held = held;
    const char *what = st == HAND_POINT    ? "Pointing"
                       : st == HAND_LEFT   ? (held ? "Pressed: let go to click, move to drag" : "Dragging")
                       : st == HAND_RIGHT  ? "Right click"
                       : st == HAND_SCROLL ? "Scrolling: move the hand up and down"
                       : st == HAND_LOW    ? "Hand low: ignored"
                                           : "No hand seen";
    if (st == HAND_POINT && t < click_until) what = click;

    int fresh = ready && (hv->flags & HAND_SEEN) && (hv->flags & HAND_IN_WORLD) && t - hv->at < HAND_FRESH_NS, in_view = 0;
    float px[21][2];
    int ahead[21] = {0};
    for (int k = 0; fresh && k < 21; k++) {
        ahead[k] = project_ahead(hv->joints[k], &px[k][0], &px[k][1]);
        in_view |= ahead[k] && px[k][0] >= 0 && px[k][0] < view_w && px[k][1] >= 0 && px[k][1] < view_h;
    }
    if (in_view) {
        // Dark under the lines first: over a bright window, it's what makes them stand out.
        const float *c = HAND_COLOURS[st], SHADE[4] = {0, 0, 0, 0.55f};
        float bone[4] = {c[0], c[1], c[2], c[3] * 0.85f};
        for (int pass = 0; pass < 2; pass++) {
            for (size_t b = 0; b < sizeof HAND_BONES / sizeof *HAND_BONES; b++) {
                int i = HAND_BONES[b][0], j = HAND_BONES[b][1];
                if (ahead[i] && ahead[j]) draw_line_px(screen, px[i][0], px[i][1], px[j][0], px[j][1], pass ? 6 : 11, pass ? bone : SHADE);
            }
            for (int k = 0; !pass && k < 21; k++)
                if (ahead[k]) draw_disc_px(screen, px[k][0], px[k][1], k && k % 4 == 0 ? 10 : 8, SHADE);
        }
        for (int m = 0; m < 2; m++) {
            int tip = m ? 12 : 8, pressed = st == (m ? HAND_RIGHT : HAND_LEFT);
            float pinch = m ? hv->pinch_m : hv->pinch_i, far = hv->pinch_off * 1.75f;
            float near = pressed ? 1 : clampf((far - pinch) / fmaxf(far - hv->pinch_on, 1e-3f), 0, 1);
            if (near <= 0 || !ahead[4] || !ahead[tip]) continue;
            const float *pc = HAND_COLOURS[m ? HAND_RIGHT : HAND_LEFT];
            float lc[4] = {pc[0], pc[1], pc[2], 0.25f + 0.75f * near};
            draw_line_px(screen, px[4][0], px[4][1], px[tip][0], px[tip][1], pressed ? 5 : 3, lc);
            if (pressed) draw_disc_px(screen, (px[4][0] + px[tip][0]) / 2, (px[4][1] + px[tip][1]) / 2, 13, lc);
        }
        for (int k = 0; k < 21; k++)
            if (ahead[k]) draw_disc_px(screen, px[k][0], px[k][1], k && k % 4 == 0 ? 7 : 5, c);
        // The gesture's name beside the wrist, away from the thumb.
        if (ahead[0]) {
            char markup[160];
            snprintf(markup, sizeof markup, "<span foreground='%s'><b>%s</b></span>", HAND_HEX[st], what);
            const Label *l = label(markup, 20, 0);
            int thumb_left = !ahead[4] || px[4][0] < px[0][0];
            float x = thumb_left ? px[0][0] + 28 : px[0][0] - 28 - (float)(l ? l->w : 0);
            if (l) draw_label_px(screen, l, x, fminf(px[0][1] - (float)l->h / 2, bottom - 2.5f * (float)l->h), 0.95f);
        }
    }

    char markup[400];
    const char *where = st == HAND_NONE                     ? ""
                        : !(hv->flags & HAND_IN_WORLD)      ? "   <span foreground='#a8b0c0'>no head poses from the desk: it isn't drawn</span>"
                        : fresh && !in_view && st != HAND_LOW ? "   <span foreground='#a8b0c0'>outside the picture</span>"
                                                              : "";
    snprintf(markup, sizeof markup, "<span foreground='%s'>● <b>%s</b></span>%s%s", HAND_HEX[st], what, where,
             hv->flags & HAND_DRY_RUN ? "   <span foreground='#a8b0c0'>(dry run: the mouse isn't moved)</span>" : "");
    const Label *l = label(markup, 22, 0);
    if (!l) return;
    draw_label_px(screen, l, left, bottom - (float)l->h, 0.95f);
    if (t - since < HAND_LEGEND_NS) {
        const Label *g = label("<span foreground='#a8b0c0'>Hand mouse: move the hand to move the cursor · pinch thumb and index to click, hold "
                               "the pinch and move to drag\nthumb and middle: right click · index and middle up together, the others "
                               "curled: scroll · drop the hand and raise it: lift the mouse</span>",
                               17, 0);
        if (g) draw_label_px(screen, g, left, bottom - (float)l->h - (float)g->h - 6, 0.9f);
    }
}

void app_pad(int px) { lens_pad = px > 0 ? px : 0; }

void app_draw(const float *rot, int ready, int phase, int grid, int w, int h) {
    memcpy(head, rot, sizeof head);
    view_w = w, view_h = h;
    float tx = app_tan_x(), ty = tx * (float)h / (float)w;
    if (panel_kind && mode == ARRANGE) panel_render();
    // With a margin for the lens pass the frustum reaches as far past the picture's edges; [screen]
    // still counts the picture's own pixels.
    int fw = w + 2 * lens_pad, fh = h + 2 * lens_pad;
    float ftx = tx * (float)fw / (float)w, fty = ty * (float)fh / (float)h;
    glViewport(0, 0, fw, fh);
    glDisable(GL_BLEND);
    glUseProgram(sky_prog);
    glBindVertexArray(vao);
    glUniformMatrix3fv(u_sky_rot, 1, GL_TRUE, rot);
    glUniform2f(u_sky_tan, ftx, fty);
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
    float proj[16] = {1 / ftx, 0, 0, 0, 0, 1 / fty, 0, 0, 0, 0, -(f + n) / (f - n), -2 * f * n / (f - n), 0, 0, -1, 0};
    float world[16], screen[16] = {2.0f / (float)fw, 0, 0, -1 + 2.0f * (float)lens_pad / (float)fw, 0, -2.0f / (float)fh, 0, 1 - 2.0f * (float)lens_pad / (float)fh,
                                   0, 0, 1, 0, 0, 0, 0, 1};
    mat_mul(proj, view, world);
    glUseProgram(quad_prog);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glActiveTexture(GL_TEXTURE0);

    // The dimming follows each picture's light: down quickly as it brightens, up slowly as it darkens.
    static uint64_t last_frame;
    uint64_t t_now = now_ns();
    float dt = last_frame ? fminf(0.25f, (float)(t_now - last_frame) * 1e-9f) : 0;
    last_frame = t_now;
    for (int i = 0; i < item_count; i++) {
        Item *it = &items[i];
        float target = dim_target(it);
        if (it->dim <= 0) it->dim = target;
        else it->dim += (target - it->dim) * (1 - expf(-dt / (target < it->dim ? DIM_DOWN_S : DIM_UP_S)));
    }
    // The metaspace's bars, faded in and out: in use, the bar of the item the cursor is on as it nears
    // its bottom; in the space, each one near the cursor, and all of one being dragged.
    for (int i = 0; i < item_count; i++) {
        Item *it = &items[i];
        float target = 0;
        if (metaspace && !it->dormant) {
            if (mode == USE) target = desk_item == i ? smooth(0.8f, 0.97f, desk_v) : 0;
            else if (in_meta && drag_item == i && (drag == MOVE || drag == PRESS || drag == ORIENT)) target = 1;
            else if (in_meta && (drag == NONE || drag == RESIZE)) target = bar_near(it);
        }
        it->bar_alpha += (target - it->bar_alpha) * (1 - expf(-dt / 0.08f));
    }

    // Farthest first, so nearer items cover them.
    int order[MAX_ITEMS];
    for (int i = 0; i < item_count; i++) order[i] = i;
    for (int i = 1; i < item_count; i++)
        for (int k = i; k > 0 && items[order[k]].distance > items[order[k - 1]].distance; k--) {
            int t = order[k];
            order[k] = order[k - 1], order[k - 1] = t;
        }
    // Outlined only where it's sized from: with a corner (or a free shape's side) under the cursor, or
    // while it's sized. Not while moved or tilted: the gaps it snaps to stay in sight.
    int busy = mode != ARRANGE                                                      ? -1
               : drag == RESIZE                                                     ? drag_item
               : drag == NONE && !menu_rows && (hover_corner >= 0 || hover_side >= 0) ? hover
                                                                                    : -1;
    // Named larger (arranging, out of the metaspace): the one moved, sized, tilted, its menu's, or under the cursor.
    int named = mode == ARRANGE ? (drag == MOVE || drag == RESIZE || drag == ORIENT ? drag_item : menu_rows ? menu_item : hover) : -1;
    int cursor_on_blank = -1;
    for (int k = 0; k < item_count; k++) {
        int i = order[k];
        Item *it = &items[i];
        if (it->dormant) continue;
        if (i == busy) draw_surface(world, it, it->distance * tanf(0.2f / DEG) / zoom, 1, ACCENT, 0);
        // An empty display shows what's opened over it (a launcher, a menu), else its own picture.
        const HyprMonitor *dm = it->vacant && it->disp[0] ? monitor_named(it->disp) : NULL;
        if (it->vacant && !(dm && dm->layer_up && it->tex)) {
            draw_blank(world, it, "Empty", "<span foreground='#9aa0aa'>put the cursor here and open an app</span>");
            if (mode == USE && desk_item == i) cursor_on_blank = i;
        } else if (it->tex) {
            float g = gain_of(it), tint[4] = {g, g, g, 1};
            draw_picture(world, it, tint, fw, fh);
        } else if (it->kind == VIRTUAL) {
            draw_blank(world, it, "Virtual monitor", "<span foreground='#9aa0aa'>opening…</span>");
        } else {
            static const float WAITING[4] = {0.11f, 0.11f, 0.13f, 1};
            draw_surface(world, it, 0, 1, WAITING, 0);
        }
        if (i == busy) {
            // Where it's grabbed to size it: its outline thicker along each corner, and along the
            // middle of a free shape's sides; thicker and brighter under the cursor, or dragged.
            static const float LIT[4] = {0.75f, 0.92f, 1, 1};
            int free_shape = has_display(it) && it->free_shape;
            int held_corner = drag == RESIZE && drag_sx && drag_sy ? (drag_sx > 0) | (drag_sy < 0) << 1 : -1;
            int held_side = drag == RESIZE && !(drag_sx && drag_sy) ? (drag_sx < 0 ? LEFT : drag_sx > 0 ? RIGHT : drag_sy > 0 ? TOP : BOTTOM) : -1;
            Surface sf;
            surface_of(it, &sf);
            float degree = it->distance * tanf(1 / DEG) / zoom, arm = fminf(CORNER_DEGREES * degree, 0.4f * fminf(sf.hw, sf.hh));
            for (int k2 = 0; k2 < (free_shape ? 8 : 4); k2++) {
                int lit = k2 < 4 ? (held_corner >= 0 ? k2 == held_corner : k2 == hover_corner)
                                 : (held_side >= 0 ? k2 - 4 == held_side : k2 - 4 == hover_side);
                float t = (lit ? 0.55f : 0.42f) * degree;
                const float *tint = lit ? LIT : ACCENT;
                if (k2 < 4) {
                    // An L round the corner, outside the picture: along the top or bottom, then the side.
                    float sx = (k2 & 1) ? 1 : -1, sy = (k2 >> 1) ? -1 : 1, x = sx * sf.hw, y = sy * sf.hh;
                    draw_patch(world, &sf, x - sx * arm, x + sx * t, y, y + sy * t, tint);
                    draw_patch(world, &sf, x, x + sx * t, y - sy * arm, y, tint);
                } else if (k2 - 4 <= RIGHT) {
                    float x = (k2 - 4 == RIGHT ? 1 : -1) * sf.hw;
                    draw_patch(world, &sf, x, x + (k2 - 4 == RIGHT ? t : -t), -arm, arm, tint);
                } else {
                    float y = (k2 - 4 == TOP ? 1 : -1) * sf.hh;
                    draw_patch(world, &sf, -arm, arm, y, y + (k2 - 4 == TOP ? t : -t), tint);
                }
            }
        }
    }
    // The real cursor on an empty display, which shows nothing of its own (the cursor neither).
    if (cursor_on_blank >= 0 && cursor_ok && rect_has(&items[cursor_on_blank], cursor_x, cursor_y)) {
        float p[3], x, y, q[4][3];
        point_on(&items[cursor_on_blank], desk_u, desk_v, p);
        for (int c = 0; c < 3; c++) p[c] -= eye[c];
        norm3(p);
        if (project(p, &x, &y)) {
            pixel_corners(x - 7, y - 7, 14, 14, q);
            draw_quad(screen, q, 3, NULL, 0);
        }
    }
    // The metaspace: the bars and dots, a push on past an edge, a new display being drawn.
    for (int i = 0; i < item_count; i++) draw_handles(world, i);
    if (mode == USE && metaspace && desk_item >= 0 && desk_item < item_count && !items[desk_item].dormant) {
        const Item *it = &items[desk_item];
        char o[32];
        int e = 0;
        float along = 0, push = 0;
        if (!(edges_ready && edges_on(o, sizeof o, &e, &along, &push) && !strcmp(o, output_of(it)))) push = 0;
        if (push <= 0 && t_now - trap_push_at < PUSH_RESET_NS) push = trap_push, e = trap_edge, along = trap_along;
        if (push > 1) draw_push(world, it, e, along, fminf(1, push / PUSH_PIXELS));
        // A window dragged against an edge: the glow fills as its display is about to be made.
        if (window_dragged && drag_edge_item == desk_item && drag_edge_side >= 0) {
            float a = drag_edge_side <= RIGHT ? desk_v : desk_u;
            draw_push(world, it, drag_edge_side, clampf(a, 0.05f, 0.95f), fminf(1, (float)(t_now - drag_edge_since) / (float)DRAG_OUT_NS));
        }
    }
    if (mode == ARRANGE && drag == DRAW) {
        Item band;
        char title[96];
        float wide, tall;
        int big = drawn(&band, &wide, &tall);
        snprintf(title, sizeof title, "%.0f° × %.0f°", wide, tall);
        draw_blank(world, &band, title, big ? "<span foreground='#9aa0aa'>let go for a new display here</span>"
                                            : "<span foreground='#9aa0aa'>drag on: too small for a display</span>");
    }
    // The open panel, over everything in the space.
    if (panel_kind && mode == ARRANGE) {
        glBindTexture(GL_TEXTURE_2D, panel_tex);
        draw_surface(world, &panel_item, 0, 0, NULL, 0);
    }
    // What's in the space and where, by each item, while arranging.
    if (mode == ARRANGE) {
        // The panel's box on the picture (none if it isn't open, or not all in view).
        float panel_box[4] = {1, 1, 0, 0};
        for (int c = 0; panel_kind && c < 4; c++) {
            float p[3], x, y;
            point_on(&panel_item, (float)(c & 1), (float)(c >> 1), p);
            for (int k = 0; k < 3; k++) p[k] -= eye[k];
            norm3(p);
            if (!project(p, &x, &y)) {
                panel_box[0] = 1, panel_box[2] = 0;
                break;
            }
            if (!c) panel_box[0] = panel_box[2] = x, panel_box[1] = panel_box[3] = y;
            panel_box[0] = fminf(panel_box[0], x), panel_box[1] = fminf(panel_box[1], y);
            panel_box[2] = fmaxf(panel_box[2], x), panel_box[3] = fmaxf(panel_box[3], y);
        }
        for (int i = 0; i < item_count && !in_meta; i++) { // the metaspace keeps to the items themselves
            Item *it = &items[i];
            if (it->dormant) continue;
            char *name = g_markup_escape_text(it->name[0] ? it->name : it->key, -1), markup[512], extra[96] = "", turned[96] = "";
            if (has_display(it) && it->disp_state != DISPLAY_OPEN) snprintf(extra, sizeof extra, "  <span foreground='#f0b060'>(getting its display)</span>");
            else if (has_display(it) && it->scale != 1) snprintf(extra, sizeof extra, " · %d×%d at %.4g×", it->px_w, it->px_h, it->scale);
            else if (has_display(it)) snprintf(extra, sizeof extra, " · %d×%d", it->px_w, it->px_h);
            if (it->turn != 0 || it->tilt != 0 || it->roll != 0)
                snprintf(turned, sizeof turned, " · turned %.0f° tilted %.0f° rolled %.0f°", it->turn, it->tilt, it->roll);
            snprintf(markup, sizeof markup, "<b>%.60s</b>  %.2f m · %.0f°%s%s%s", name, it->distance, degrees_wide(it), it->curved ? " · curved" : "",
                     turned, extra);
            g_free(name);
            const Label *l = label(markup, i == named ? 22 : 18, 0);
            float top[3], x, y;
            point_on(it, 0.5f, 0, top);
            for (int c = 0; c < 3; c++) top[c] -= eye[c];
            norm3(top);
            if (!l || !project(top, &x, &y)) continue;
            float lx = x - (float)l->w / 2, ly = y - (float)l->h - 6;
            // Not over the open panel, which is over everything else.
            if (lx < panel_box[2] && lx + (float)l->w > panel_box[0] && ly < panel_box[3] && ly + (float)l->h > panel_box[1]) continue;
            draw_label_px(screen, l, lx, ly, i == named ? 1 : 0.75f);
        }
        // The menu, hung where it was opened.
        float ax, ay;
        if (menu_rows && project(menu_anchor, &ax, &ay)) {
            // Right of where it was opened, or left if it would go off the picture there.
            float wide = menu_page == PAGE_SCALE ? 532 : 0, y = ay;
            for (int k = 0; k < menu_rows; k++) {
                const Label *l = menu[k].action == M_SLIDER || menu[k].action == M_SCALE_HEAD ? NULL : label(menu[k].text, 21, 0);
                if (l) wide = fmaxf(wide, (float)l->w);
            }
            if (ax + 14 + wide > (float)w && ax - 14 - wide >= 0) ax -= 28 + wide;
            for (int k = 0; k < menu_rows; k++) {
                if (menu[k].action == M_SLIDER) {
                    draw_slider(screen, ax + 14, y);
                    menu_rect[k][0] = slider_x0 - 12, menu_rect[k][1] = y, menu_rect[k][2] = slider_w + 24, menu_rect[k][3] = 70;
                    y += 74;
                    continue;
                }
                char head[200];
                if (menu[k].action == M_SCALE_HEAD && menu_item >= 0 && menu_item < item_count) {
                    const Item *it = &items[menu_item];
                    snprintf(head, sizeof head, "<b>%.4g×</b>   lays out %d × %d   <span foreground='#a8b0c0'>%s</span>", slide_scale,
                             (int)roundf((float)it->px_w / slide_scale), (int)roundf((float)it->px_h / slide_scale),
                             slide_scale > 1 ? "bigger text" : slide_scale < 1 ? "more room" : "a point a pixel");
                    snprintf(menu[k].text, sizeof menu[k].text, "%s", head);
                }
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
        glUniform2f(u_sky_tan, ftx, fty);
        glUniform1i(u_sky_layer, 1);
        glUniform1i(u_sky_phase, phase);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glUseProgram(quad_prog);
    }
    // Head-locked text, inside what the optics show: a picture bigger than size 1 is cut at the edges.
    float shown = glasses.known && glasses.size > 1 ? 1 / glasses.size : 1;
    float left = (float)w * (1 - shown) / 2 + 40, top = (float)h * (1 - shown) / 2 + 40, bottom = (float)h * (1 + shown) / 2 - 60;
    if (mode == ARRANGE && !in_meta) {
        char markup[1600], state[160];
        if (host_render) snprintf(state, sizeof state, "the glasses hold the picture, %.0f° wide   space %.2gx", 2 * atanf(app_tan_x()) * DEG, space_zoom);
        else if (glasses.known)
            snprintf(state, sizeof state, "glasses picture %.0f° wide (size %.2f, %.1f m)   zoom %.2gx", glasses.degrees, glasses.size, glasses.distance, zoom);
        else snprintf(state, sizeof state, "asking the glasses for their picture size…");
        // The keys as they are now (the keys panel changes them).
        snprintf(markup, sizeof markup,
                 "<b>Arranging</b>   %s\n"
                 "<span size='80%%' foreground='#a8b0c0'>drag: move · corner: size · right click: resolution, scale, curve · %s %s: nearer, farther · %s %s: zoom\n"
                 "%s %s turn · %s %s tilt · %s %s roll · %s square · %s curve · %s out · %s close\n"
                 "%s monitor · %s window · %s empty display · %s virtual monitor · %s: move everything · %s: center it\n"
                 "%s: layouts · %s: keys · %s: settings · double click, Esc or %s: back to using it</span>",
                 state, kt(K_NEARER), kt(K_FARTHER), kt(K_ZOOM_IN), kt(K_ZOOM_OUT), kt(K_TURN_LEFT), kt(K_TURN_RIGHT), kt(K_TILT_UP), kt(K_TILT_DOWN),
                 kt(K_ROLL_LEFT), kt(K_ROLL_RIGHT), kt(K_SQUARE), kt(K_CURVE), kt(K_TAKE_OUT), kt(K_CLOSE), kt(K_ADD_MONITOR), kt(K_ADD_LAST_WINDOW),
                 kt(K_ADD_EMPTY), kt(K_ADD_VIRTUAL), kt(K_MOVE_ALL), kt(K_CENTER_ALL), kt(K_LAYOUTS), kt(K_KEYS), kt(K_SETTINGS), kt(K_ARRANGE));
        draw_label_px(screen, label(markup, 20, 0), left, top, 0.9f);
    }
    if (now_ns() < toast_until && toast_text[0]) {
        const Label *l = label(toast_text, 26, 0);
        if (l) draw_label_px(screen, l, (float)w / 2 - (float)l->w / 2, bottom - (float)l->h, 1);
    }
    draw_hand(screen, ready, left, bottom);
    glDisable(GL_BLEND);
}

void app_quit(void) {
    // The displays' windows out of sight, not onto the monitors: the next run brings them back.
    int parked = 0;
    for (int i = 0; i < item_count; i++)
        if (has_display(&items[i]) && items[i].disp[0]) {
            char park[24];
            if (items[i].cap) capture_stop(items[i].cap), items[i].cap = NULL;
            park_of(&items[i], park, sizeof park);
            displays_park(items[i].disp, park);
            parked++;
        }
    displays_close_all();
    if (parked) printf("quit: %d display%s' windows wait out of sight (special:xdesk...) for the next run\n", parked, parked == 1 ? "" : "s");
    if (dirty) save_layout();
    SDL_SetWindowRelativeMouseMode(window, false);
}
