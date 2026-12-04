// A window's own display, as HyperVNC pops a window out: a headless output sized and placed by a
// monitor rule set before it's made (so it appears where it belongs, never where "auto" would put
// it), a workspace rule with no gaps, border or rounding, and the window moved there silently and
// made fullscreen. Omarchy's bar comes up on every output, but fades out over a window Hyprland
// holds fullscreen, so the window fills its display to the edges. Not always: Hyprland puts a layer
// back over the fullscreen window when it's mapped again (a bar coming up on a new output after the
// window filled it, or the shell remaking it), so every second this asks which displays have a bar
// over their window, and fullscreens those windows again (maximized for an instant, then fullscreen:
// only a change of mode puts the layers under). Fullscreen for Hyprland only:
// the app isn't told, so it doesn't go into a fullscreen of its own (a browser keeps its tabs). The
// scale is the output's: Hyprland draws at full resolution and the app lays out in fewer, bigger
// points.
//
// Two things about this machine: a monitor without a rule of its own is placed "auto", right of the
// rightmost, so a display out to the right shoves it along; every real monitor is pinned where it is
// first. And lan-mouse puts its edge strip on any output whose left edge meets no other output's
// right edge (x alone), so xdesk lays the displays out so every left edge meets one.
//
// When xdesk quits, its displays' windows don't go onto the monitors (all at once, over what's
// there): they wait out of sight on special workspaces, which Hyprland never shows by itself. A
// window's display's own window on special:xdesk, found again by its ID; a virtual monitor's on one
// of its own (special:xdesk-v1, ...), brought onto it when it opens again. What no display takes
// back goes onto the first monitor (displays_unpark_rest).
#define _GNU_SOURCE
#include "displays.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "hypr.h"

#define MAX_DISPLAYS 16
#define MAX_OPS 64

#define KEEP_BARS_EVERY_S 1
#define CLOSE_WAIT_US 1500000

enum { OPEN, UPDATE, FILL, CLOSE, PARK, CLOSE_ALL, UNPARK_REST };

#define PARK_ALL "xdesk" // where a window's display's window waits while xdesk isn't running

typedef struct {
    int kind;
    DisplaySpec spec;
    int home_ws, close_apps;
} Op;

typedef struct {
    char name[16], address[24];
    int ws, state;
} Display;

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t wake = PTHREAD_COND_INITIALIZER, done = PTHREAD_COND_INITIALIZER;
static Op ops[MAX_OPS];
static int op_count, closed_all;
static Display displays[MAX_DISPLAYS];
static int display_count;

// Real monitors as first pinned: put back there if a reload lets them go "auto" again.
typedef struct {
    char name[32];
    int x, y, w, h;
    float hz, scale;
} Pin;
static Pin pins[8];
static int pin_count;

static int is_ours(const char *name) { return !strncmp(name, "XDESK-", 6); }

static Display *find(const char *name) {
    for (int i = 0; i < display_count; i++)
        if (!strcmp(displays[i].name, name)) return &displays[i];
    return NULL;
}

static void set_state(const char *name, const char *address, int ws, int state) {
    pthread_mutex_lock(&lock);
    Display *d = find(name);
    if (!d && display_count < MAX_DISPLAYS) d = &displays[display_count++];
    if (d) {
        snprintf(d->name, sizeof d->name, "%s", name);
        snprintf(d->address, sizeof d->address, "%s", address);
        d->ws = ws, d->state = state;
    }
    pthread_mutex_unlock(&lock);
}

static void forget(const char *name) {
    pthread_mutex_lock(&lock);
    for (int i = 0; i < display_count; i++)
        if (!strcmp(displays[i].name, name)) {
            displays[i] = displays[--display_count];
            break;
        }
    pthread_mutex_unlock(&lock);
}

static int monitors(HyprMonitor *out) { return hypr_monitors(out, HYPR_MAX_MONITORS); }

/** The workspace windows go home to when theirs is unknown: the first real monitor's. */
static int first_workspace(void) {
    HyprMonitor m[HYPR_MAX_MONITORS];
    int n = monitors(m);
    for (int i = 0; i < n; i++)
        if (!is_ours(m[i].name) && !strstr(m[i].description, "XREAL")) return m[i].workspace;
    return n > 0 ? m[0].workspace : 1;
}

static void pin_monitor(const Pin *p) {
    char lua[256];
    snprintf(lua, sizeof lua, "hl.monitor({ output = \"%s\", mode = \"%dx%d@%.5g\", position = \"%dx%d\", scale = %.4g })", p->name,
             p->w, p->h, p->hz, p->x, p->y, p->scale);
    if (hypr_eval(lua) == 0) printf("displays: %s pinned at %d,%d\n", p->name, p->x, p->y);
}

/** Every real monitor but the glasses' (desk.py pins that) held where it was when first seen. */
static void pin_real(void) {
    HyprMonitor m[HYPR_MAX_MONITORS];
    int n = monitors(m);
    for (int i = 0; i < n; i++) {
        if (is_ours(m[i].name) || strstr(m[i].description, "XREAL")) continue;
        Pin *p = NULL;
        for (int k = 0; k < pin_count; k++)
            if (!strcmp(pins[k].name, m[i].name)) p = &pins[k];
        if (!p) {
            if (pin_count >= 8) continue;
            p = &pins[pin_count++];
            snprintf(p->name, sizeof p->name, "%s", m[i].name);
            p->x = m[i].x, p->y = m[i].y, p->w = m[i].px_w, p->h = m[i].px_h, p->hz = m[i].hz, p->scale = m[i].scale;
            pin_monitor(p);
        } else if (p->x != m[i].x || p->y != m[i].y) {
            pin_monitor(p); // a reload let it go
        }
    }
}

static int rule(const DisplaySpec *s) {
    char lua[256];
    snprintf(lua, sizeof lua, "hl.monitor({ output = \"%s\", mode = \"%dx%d@60\", position = \"%dx%d\", scale = %.4g })", s->name, s->w,
             s->h, s->x, s->y, s->scale);
    return hypr_eval(lua);
}

static int fullscreen(const char *address, int on) {
    char lua[160];
    snprintf(lua, sizeof lua, "hl.dsp.window.fullscreen_state({ internal = %d, client = 0, window = \"address:%.23s\" })", on ? 2 : 0, address);
    return hypr_dispatch(lua);
}

static int close_window(const char *address) {
    char lua[128];
    snprintf(lua, sizeof lua, "hl.dsp.window.close({ window = \"address:%.23s\" })", address);
    return hypr_dispatch(lua);
}

static int move_window(const char *address, int ws) {
    char lua[160];
    snprintf(lua, sizeof lua, "hl.dsp.window.move({ window = \"address:%.23s\", workspace = %d, silent = true })", address, ws);
    return hypr_dispatch(lua);
}

/** Window [address] out of sight, onto special workspace [park]. */
static int park_window(const char *address, const char *park) {
    char lua[160];
    snprintf(lua, sizeof lua, "hl.dsp.window.move({ window = \"address:%.23s\", workspace = \"special:%.23s\", silent = true })", address, park);
    return hypr_dispatch(lua);
}

/** No gaps, border or rounding on [ws] (or back to normal): kept in a Lua global between evals. */
static void bare_workspace(int ws, int on) {
    char lua[400];
    if (on)
        snprintf(lua, sizeof lua,
                 "XDESK_WSRULES = XDESK_WSRULES or {} local r = XDESK_WSRULES[%d] if r then r:set_enabled(true) else "
                 "XDESK_WSRULES[%d] = hl.workspace_rule({ workspace = \"%d\", gaps_in = 0, gaps_out = 0, no_border = true, "
                 "no_rounding = true }) end",
                 ws, ws, ws);
    else
        snprintf(lua, sizeof lua, "local r = XDESK_WSRULES and XDESK_WSRULES[%d] if r then r:set_enabled(false) end", ws);
    hypr_eval(lua);
}

/** The output [name] as Hyprland has it; 0 if it has none. */
static int output(const char *name, HyprMonitor *out) {
    HyprMonitor m[HYPR_MAX_MONITORS];
    int n = monitors(m);
    for (int i = 0; i < n; i++)
        if (!strcmp(m[i].name, name)) {
            *out = m[i];
            return 1;
        }
    return 0;
}

static void open_display(const DisplaySpec *s) {
    set_state(s->name, s->address, 0, DISPLAY_OPENING);
    pin_real();
    HyprMonitor m;
    int made = 0;
    if (rule(s) != 0) goto failed;
    if (!output(s->name, &m)) {
        char req[64];
        snprintf(req, sizeof req, "output create headless %s", s->name);
        if (hypr_ask(req) != 0) goto failed;
        made = 1;
        for (int i = 0; i < 40 && !output(s->name, &m); i++) usleep(25000);
        if (!output(s->name, &m)) goto failed;
    }
    if (!s->desktop) bare_workspace(m.workspace, 1);
    if (s->park[0]) {
        // What waited for it while xdesk wasn't running.
        static HyprWindow w[HYPR_MAX_WINDOWS];
        char special[40];
        int nw = hypr_windows(w, HYPR_MAX_WINDOWS), back = 0;
        snprintf(special, sizeof special, "special:%s", s->park);
        for (int k = 0; k < nw; k++)
            if (!strcmp(w[k].ws_name, special) && move_window(w[k].address, m.workspace) == 0) back++;
        if (back) printf("displays: %d window%s back on %s from %s\n", back, back == 1 ? "" : "s", s->name, special);
    }
    if (s->address[0]) {
        fullscreen(s->address, 0); // not on the monitor it leaves
        if (move_window(s->address, m.workspace) != 0) goto failed;
        fullscreen(s->address, 1);
    }
    set_state(s->name, s->address, m.workspace, DISPLAY_OPEN);
    if (s->address[0])
        printf("displays: window %s on %s, %dx%d at scale %.4g, workspace %d\n", s->address, s->name, s->w, s->h, s->scale, m.workspace);
    else
        printf("displays: %s %s, %dx%d at scale %.4g, workspace %d\n", s->desktop ? "virtual monitor" : "empty display", s->name, s->w, s->h,
               s->scale, m.workspace);
    return;
failed:
    if (s->address[0]) printf("displays: couldn't give window %s a display of its own\n", s->address);
    else printf("displays: couldn't make %s %s\n", s->desktop ? "virtual monitor" : "empty display", s->name);
    if (made) {
        char req[64];
        snprintf(req, sizeof req, "output remove %s", s->name);
        hypr_ask(req);
    }
    set_state(s->name, s->address, 0, DISPLAY_FAILED);
}

/** The windows on output [name] now, into [out]; how many. */
static int windows_on(const char *name, HyprWindow *out, int cap) {
    HyprMonitor m;
    static HyprWindow w[HYPR_MAX_WINDOWS];
    if (!output(name, &m)) return 0;
    int nw = hypr_windows(w, HYPR_MAX_WINDOWS), n = 0;
    for (int k = 0; k < nw && n < cap; k++)
        if (w[k].monitor == m.id) out[n++] = w[k];
    return n;
}

/** Display [name] closed: its windows home (its own to [home_ws]), or with [park], out of sight there. */
static void close_display(const char *name, const char *address, int home_ws, int close_apps, const char *park) {
    pthread_mutex_lock(&lock);
    Display *d = find(name);
    int ws = d ? d->ws : 0;
    pthread_mutex_unlock(&lock);
    static HyprWindow on[HYPR_MAX_WINDOWS];
    int n = windows_on(name, on, HYPR_MAX_WINDOWS), asked = n;
    if (close_apps && n) {
        for (int k = 0; k < n; k++) close_window(on[k].address);
        for (int waited = 0; waited < CLOSE_WAIT_US && (n = windows_on(name, on, HYPR_MAX_WINDOWS)) > 0; waited += 100000) usleep(100000);
        printf("displays: %s: %d window%s asked to close, %d still open\n", name, asked, asked == 1 ? "" : "s", n);
    }
    // Its own window home; the rest (a virtual monitor's, one that wouldn't close) onto the first
    // monitor. Parked, all out of sight.
    int first = park && park[0] ? 0 : first_workspace();
    for (int k = 0; k < n; k++) {
        fullscreen(on[k].address, 0);
        if (park && park[0]) park_window(on[k].address, park);
        else move_window(on[k].address, !strcmp(on[k].address, address) && home_ws > 0 ? home_ws : first);
    }
    if (ws > 0) bare_workspace(ws, 0);
    char req[64];
    snprintf(req, sizeof req, "output remove %s", name);
    hypr_ask(req);
    forget(name);
    if (park && park[0]) printf("displays: %s closed, %d window%s waiting on special:%s\n", name, n, n == 1 ? "" : "s", park);
    else printf("displays: %s closed, %d window%s moved off it\n", name, n, n == 1 ? "" : "s");
}

/** Windows waiting out of sight that no display took back: onto the first monitor. */
static void unpark_rest(void) {
    static HyprWindow w[HYPR_MAX_WINDOWS];
    int nw = hypr_windows(w, HYPR_MAX_WINDOWS), first = first_workspace(), n = 0;
    for (int k = 0; k < nw; k++)
        if (!strncmp(w[k].ws_name, "special:" PARK_ALL, 8 + strlen(PARK_ALL)) && move_window(w[k].address, first) == 0) n++;
    if (n) printf("displays: %d window%s left waiting out of sight, no display for %s: onto the first monitor\n", n, n == 1 ? "" : "s",
                  n == 1 ? "it" : "them");
}

/** Windows fullscreen on a display with a bar or dock put back over them: fullscreen again. */
static void keep_bars_down(void) {
    static const char *LUA =
        "local fs = {} for _, w in ipairs(hl.get_windows()) do if w.monitor and w.fullscreen == 2 then fs[w.monitor.name] = 1 end end "
        "local out, seen = {}, {} for _, l in ipairs(hl.get_layers()) do local m = l.monitor "
        "if m and l.layer == 2 and l.above_fullscreen and fs[m.name] and m.name:sub(1, 6) == \"XDESK-\" and not seen[m.name] then "
        "seen[m.name] = 1 out[#out + 1] = m.name end end return table.concat(out, \" \")";
    char reply[512];
    if (hypr_repl(LUA, reply, sizeof reply) <= 0 || !strncmp(reply, "error", 5)) return;
    char *at = NULL;
    for (char *name = strtok_r(reply, " \n", &at); name; name = strtok_r(NULL, " \n", &at)) {
        pthread_mutex_lock(&lock);
        Display *d = find(name);
        char address[24] = "";
        if (d && d->state == DISPLAY_OPEN) snprintf(address, sizeof address, "%s", d->address);
        pthread_mutex_unlock(&lock);
        if (!address[0]) continue;
        char lua[400];
        snprintf(lua, sizeof lua,
                 "hl.dispatch(hl.dsp.window.fullscreen_state({ internal = 1, client = 0, window = \"address:%.23s\" })) "
                 "hl.dispatch(hl.dsp.window.fullscreen_state({ internal = 2, client = 0, window = \"address:%.23s\" }))",
                 address, address);
        hypr_eval(lua);
        printf("displays: the bar came back over %s's window: under it again\n", name);
    }
}

/** What an earlier run left (it didn't quit): its windows out of sight, for this run to find (what
 * it doesn't goes onto the first monitor), its outputs removed. */
static void take_back_leftovers(void) {
    HyprMonitor m[HYPR_MAX_MONITORS];
    static HyprWindow w[HYPR_MAX_WINDOWS];
    int n = monitors(m), nw = hypr_windows(w, HYPR_MAX_WINDOWS);
    for (int i = 0; i < n; i++) {
        if (!is_ours(m[i].name)) continue;
        for (int k = 0; k < nw; k++)
            if (w[k].monitor == m[i].id) fullscreen(w[k].address, 0), park_window(w[k].address, PARK_ALL);
        bare_workspace(m[i].workspace, 0);
        char req[64];
        snprintf(req, sizeof req, "output remove %s", m[i].name);
        hypr_ask(req);
        printf("displays: took back %s, left by an earlier run\n", m[i].name);
    }
}

static void *thread(void *arg) {
    (void)arg;
    take_back_leftovers();
    for (;;) {
        pthread_mutex_lock(&lock);
        while (!op_count) {
            struct timespec until;
            clock_gettime(CLOCK_REALTIME, &until);
            until.tv_sec += KEEP_BARS_EVERY_S;
            if (pthread_cond_timedwait(&wake, &lock, &until) != 0 && !op_count) {
                int any = 0;
                for (int i = 0; i < display_count; i++) any |= displays[i].state == DISPLAY_OPEN && displays[i].address[0];
                pthread_mutex_unlock(&lock);
                if (any) keep_bars_down();
                pthread_mutex_lock(&lock);
            }
        }
        Op op = ops[0];
        memmove(&ops[0], &ops[1], sizeof *ops * (size_t)--op_count);
        pthread_mutex_unlock(&lock);
        switch (op.kind) {
        case OPEN: open_display(&op.spec); break;
        case UPDATE:
            pin_real();
            rule(&op.spec);
            break;
        case FILL: {
            pthread_mutex_lock(&lock);
            Display *d = find(op.spec.name);
            int changed = d && strcmp(d->address, op.spec.address);
            if (d) snprintf(d->address, sizeof d->address, "%s", op.spec.address);
            pthread_mutex_unlock(&lock);
            if (op.spec.address[0]) fullscreen(op.spec.address, 1);
            if (!op.spec.address[0]) printf("displays: %s is empty\n", op.spec.name);
            else printf("displays: window %s fills %s%s\n", op.spec.address, op.spec.name, changed ? "" : " again");
            break;
        }
        case CLOSE: close_display(op.spec.name, op.spec.address, op.home_ws, op.close_apps, NULL); break;
        case PARK: close_display(op.spec.name, "", 0, 0, op.spec.park); break;
        case UNPARK_REST: unpark_rest(); break;
        case CLOSE_ALL:
            for (;;) {
                pthread_mutex_lock(&lock);
                Display d = display_count ? displays[0] : (Display){0};
                int any = display_count > 0;
                pthread_mutex_unlock(&lock);
                if (!any) break;
                close_display(d.name, d.state == DISPLAY_OPEN ? d.address : "", op.home_ws, 0, PARK_ALL);
            }
            pthread_mutex_lock(&lock);
            closed_all = 1;
            pthread_cond_broadcast(&done);
            pthread_mutex_unlock(&lock);
            break;
        }
    }
    return NULL;
}

static void queue(int kind, const DisplaySpec *s, int home_ws, int close_apps) {
    pthread_mutex_lock(&lock);
    // A newer update for the same display replaces one not yet sent.
    if (kind == UPDATE)
        for (int i = 0; i < op_count; i++)
            if (ops[i].kind == UPDATE && !strcmp(ops[i].spec.name, s->name)) {
                ops[i].spec = *s;
                pthread_mutex_unlock(&lock);
                return;
            }
    if (op_count < MAX_OPS) {
        static const DisplaySpec NO_SPEC;
        ops[op_count++] = (Op){.kind = kind, .spec = s ? *s : NO_SPEC, .home_ws = home_ws, .close_apps = close_apps};
        if (kind == OPEN) {
            // Opening as of now, before the thread gets to it.
            Display *d = find(s->name);
            if (!d && display_count < MAX_DISPLAYS) d = &displays[display_count++];
            if (d) *d = (Display){.ws = 0, .state = DISPLAY_OPENING}, snprintf(d->name, sizeof d->name, "%s", s->name),
                   snprintf(d->address, sizeof d->address, "%s", s->address);
        }
    }
    pthread_cond_signal(&wake);
    pthread_mutex_unlock(&lock);
}

static int started;

void displays_start(void) {
    if (started) return;
    started = 1;
    pthread_t t;
    pthread_create(&t, NULL, thread, NULL);
    pthread_detach(t);
}

void displays_open(const DisplaySpec *s) { queue(OPEN, s, 0, 0); }
void displays_update(const DisplaySpec *s) { queue(UPDATE, s, 0, 0); }

void displays_fill(const char *name, const char *address) {
    DisplaySpec s = {0};
    snprintf(s.name, sizeof s.name, "%s", name);
    snprintf(s.address, sizeof s.address, "%s", address);
    queue(FILL, &s, 0, 0);
}

void displays_close(const char *name, const char *address, int home_ws, int close_apps) {
    DisplaySpec s = {0};
    snprintf(s.name, sizeof s.name, "%s", name);
    snprintf(s.address, sizeof s.address, "%s", address);
    queue(CLOSE, &s, home_ws, close_apps);
}

void displays_park(const char *name, const char *park) {
    DisplaySpec s = {0};
    snprintf(s.name, sizeof s.name, "%s", name);
    snprintf(s.park, sizeof s.park, "%s", park);
    queue(PARK, &s, 0, 0);
}

void displays_unpark_rest(void) { queue(UNPARK_REST, NULL, 0, 0); }

void displays_close_all(void) {
    if (!started) return;
    queue(CLOSE_ALL, NULL, 0, 0);
    struct timespec until;
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_sec += 4;
    pthread_mutex_lock(&lock);
    while (!closed_all && pthread_cond_timedwait(&done, &lock, &until) == 0) {
    }
    pthread_mutex_unlock(&lock);
}

int displays_state(const char *name) {
    pthread_mutex_lock(&lock);
    Display *d = find(name);
    int s = d ? d->state : DISPLAY_NONE;
    pthread_mutex_unlock(&lock);
    return s;
}
