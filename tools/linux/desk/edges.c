// Edge strips (edges.h): layer surfaces one pixel thick on the edges app.c asks for, and the mouse's
// motion while the cursor is on one of them. A click or a wheel's turn on one is meant for what's
// under it (a bar's widget, a scroll bar): the cursor is moved a pixel in, off the strip, and it's
// done again there by a virtual pointer (wlr-virtual-pointer).
#define _GNU_SOURCE
#include "edges.h"

#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>
#include <wayland-cursor.h>

#include "relative-pointer-unstable-v1-client-protocol.h"
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#include "wlr-virtual-pointer-unstable-v1-client-protocol.h"

#define MAX_OUTPUTS 32
#define MAX_STRIPS 64
#define SETTLE_NS 200000000ull // a slow edge's pushes count only once the cursor has been on it this long

typedef struct {
    struct wl_output *o;
    uint32_t id;
    char name[32];
} Output;

typedef struct {
    struct wl_surface *s;
    struct zwlr_layer_surface_v1 *ls;
    struct wl_buffer *buf;
    char output[32];
    int edge, w, h, closed, slow;
} Strip;

static struct wl_display *dpy;
static struct wl_compositor *compositor;
static struct wl_shm *shm;
static struct zwlr_layer_shell_v1 *layer_shell;
static struct wl_seat *seat;
static struct wl_pointer *pointer;
static struct zwp_relative_pointer_manager_v1 *relative_manager;
static struct zwp_relative_pointer_v1 *relative;
static struct zwlr_virtual_pointer_manager_v1 *virtual_manager;
static struct zwlr_virtual_pointer_v1 *virtual_pointer;
static int held_button = -1, held_moved; // a button pressed on a strip, and whether it moved off since
static float ptr_x, ptr_y, held_x, held_y;  // where on the strip the pointer is, and was at the press
static struct wl_cursor_theme *cursor_theme;
static struct wl_surface *cursor_surface;
static Output outputs[MAX_OUTPUTS];
static int output_count;
static Strip strips[MAX_STRIPS];
static int strip_count;
static int wake[2] = {-1, -1};

// Shared with the main thread.
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static EdgeSpec wanted[MAX_STRIPS];
static int wanted_count;
static int on = -1; // the strip the cursor is on (the thread's own index), -1 none
static char on_output[32];
static int on_edge;
static float on_along, on_push;
static uint64_t on_since;

static uint64_t now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

// ---- strips ----

/** A buffer of [w] x [h] transparent pixels. */
static struct wl_buffer *clear_buffer(int w, int h) {
    int stride = w * 4, size = stride * h;
    int fd = memfd_create("xdesk-edge", MFD_CLOEXEC);
    if (fd < 0) return NULL;
    if (ftruncate(fd, size) < 0) {
        close(fd);
        return NULL;
    }
    struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, size);
    struct wl_buffer *b = wl_shm_pool_create_buffer(pool, 0, w, h, stride, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);
    return b;
}

static void layer_configure(void *data, struct zwlr_layer_surface_v1 *ls, uint32_t serial, uint32_t w, uint32_t h) {
    Strip *s = data;
    zwlr_layer_surface_v1_ack_configure(ls, serial);
    int vertical = s->edge == EDGE_LEFT || s->edge == EDGE_RIGHT;
    int bw = w ? (int)w : 1, bh = h ? (int)h : 1;
    if (vertical) bw = 1;
    else bh = 1;
    if (s->buf && bw == s->w && bh == s->h) {
        wl_surface_commit(s->s);
        return;
    }
    if (s->buf) wl_buffer_destroy(s->buf);
    s->buf = clear_buffer(bw, bh), s->w = bw, s->h = bh;
    if (s->buf) wl_surface_attach(s->s, s->buf, 0, 0);
    wl_surface_commit(s->s);
}

static void layer_closed(void *data, struct zwlr_layer_surface_v1 *ls) {
    (void)ls;
    ((Strip *)data)->closed = 1; // its output went; taken away at the next look
}

static const struct zwlr_layer_surface_v1_listener layer_listener = {layer_configure, layer_closed};

static struct wl_output *output_named(const char *name) {
    for (int i = 0; i < output_count; i++)
        if (!strcmp(outputs[i].name, name)) return outputs[i].o;
    return NULL;
}

static int strip_add(const char *output, int edge) {
    struct wl_output *o = output_named(output);
    if (!o || strip_count >= MAX_STRIPS) return 0;
    Strip *s = &strips[strip_count];
    memset(s, 0, sizeof *s);
    snprintf(s->output, sizeof s->output, "%.31s", output);
    s->edge = edge;
    s->s = wl_compositor_create_surface(compositor);
    s->ls = zwlr_layer_shell_v1_get_layer_surface(layer_shell, s->s, o, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "xdesk-edge");
    static const uint32_t ANCHOR[4] = {
        ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM,
        ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT | ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM,
        ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT,
        ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT,
    };
    zwlr_layer_surface_v1_set_anchor(s->ls, ANCHOR[edge]);
    zwlr_layer_surface_v1_set_size(s->ls, edge <= EDGE_RIGHT ? 1 : 0, edge <= EDGE_RIGHT ? 0 : 1);
    zwlr_layer_surface_v1_set_exclusive_zone(s->ls, -1); // on the very edge, over a bar's zone
    zwlr_layer_surface_v1_add_listener(s->ls, &layer_listener, s);
    wl_surface_commit(s->s);
    strip_count++;
    return 1;
}

static void strip_remove(int k) {
    Strip *s = &strips[k];
    zwlr_layer_surface_v1_destroy(s->ls);
    wl_surface_destroy(s->s);
    if (s->buf) wl_buffer_destroy(s->buf);
    pthread_mutex_lock(&lock);
    if (on == k) on = -1;
    else if (on > k) on--;
    pthread_mutex_unlock(&lock);
    // The listeners hold pointers into the array: the ones after move down, so they're given anew.
    for (int i = k; i + 1 < strip_count; i++) {
        strips[i] = strips[i + 1];
        zwlr_layer_surface_v1_set_user_data(strips[i].ls, &strips[i]);
    }
    strip_count--;
}

/** The strips as wanted now: the ones not wanted (or whose output went) taken away, the missing made. */
static void reconcile(void) {
    EdgeSpec want[MAX_STRIPS];
    pthread_mutex_lock(&lock);
    int n = wanted_count;
    memcpy(want, wanted, sizeof *want * (size_t)n);
    pthread_mutex_unlock(&lock);
    for (int k = strip_count - 1; k >= 0; k--) {
        int keep = !strips[k].closed && output_named(strips[k].output);
        if (keep) {
            keep = 0;
            for (int i = 0; i < n && !keep; i++)
                if (!strcmp(want[i].output, strips[k].output) && (want[i].edges >> strips[k].edge & 1)) keep = 1;
        }
        if (!keep) strip_remove(k);
    }
    for (int i = 0; i < n; i++)
        for (int e = 0; e < 4; e++) {
            if (!(want[i].edges >> e & 1)) continue;
            int have = 0;
            for (int k = 0; k < strip_count && !have; k++)
                if (strips[k].edge == e && !strcmp(strips[k].output, want[i].output)) have = 1, strips[k].slow = want[i].slow >> e & 1;
            if (!have && strip_add(want[i].output, e)) strips[strip_count - 1].slow = want[i].slow >> e & 1;
        }
}

// ---- the pointer ----

static int strip_of(struct wl_surface *surface) {
    for (int k = 0; k < strip_count; k++)
        if (strips[k].s == surface) return k;
    return -1;
}

static void set_along(int k, wl_fixed_t sx, wl_fixed_t sy) {
    const Strip *s = &strips[k];
    float a = s->edge <= EDGE_RIGHT ? (float)wl_fixed_to_double(sy) / (float)(s->h > 1 ? s->h : 1)
                                    : (float)wl_fixed_to_double(sx) / (float)(s->w > 1 ? s->w : 1);
    on_along = a < 0 ? 0 : a > 1 ? 1 : a;
}

static void pointer_enter(void *d, struct wl_pointer *p, uint32_t serial, struct wl_surface *surface, wl_fixed_t sx, wl_fixed_t sy) {
    (void)d;
    int k = strip_of(surface);
    // The cursor as it is anywhere: a surface under it that sets none could leave it hidden.
    if (k >= 0 && cursor_theme && cursor_surface) {
        struct wl_cursor *c = wl_cursor_theme_get_cursor(cursor_theme, "default");
        if (!c) c = wl_cursor_theme_get_cursor(cursor_theme, "left_ptr");
        if (c && c->image_count) {
            struct wl_cursor_image *im = c->images[0];
            wl_pointer_set_cursor(p, serial, cursor_surface, (int32_t)im->hotspot_x, (int32_t)im->hotspot_y);
            wl_surface_attach(cursor_surface, wl_cursor_image_get_buffer(im), 0, 0);
            wl_surface_damage(cursor_surface, 0, 0, (int32_t)im->width, (int32_t)im->height);
            wl_surface_commit(cursor_surface);
        }
    }
    ptr_x = (float)wl_fixed_to_double(sx), ptr_y = (float)wl_fixed_to_double(sy);
    pthread_mutex_lock(&lock);
    on = k, on_push = 0, on_since = now_ns();
    if (k >= 0) {
        snprintf(on_output, sizeof on_output, "%s", strips[k].output);
        on_edge = strips[k].edge;
        set_along(k, sx, sy);
    }
    pthread_mutex_unlock(&lock);
}

static void pointer_leave(void *d, struct wl_pointer *p, uint32_t serial, struct wl_surface *surface) {
    (void)d, (void)p, (void)serial, (void)surface;
    pthread_mutex_lock(&lock);
    on = -1, on_push = 0;
    pthread_mutex_unlock(&lock);
}

static void pointer_motion(void *d, struct wl_pointer *p, uint32_t time, wl_fixed_t sx, wl_fixed_t sy) {
    (void)d, (void)p, (void)time;
    ptr_x = (float)wl_fixed_to_double(sx), ptr_y = (float)wl_fixed_to_double(sy);
    if (held_button >= 0 && (ptr_x - held_x) * (ptr_x - held_x) + (ptr_y - held_y) * (ptr_y - held_y) > 9) held_moved = 1;
    pthread_mutex_lock(&lock);
    if (on >= 0) set_along(on, sx, sy);
    pthread_mutex_unlock(&lock);
}

/** The cursor a pixel off strip [k], inward: onto what's under it. */
static void step_in(int k, uint32_t time) {
    int e = strips[k].edge;
    zwlr_virtual_pointer_v1_motion(virtual_pointer, time, wl_fixed_from_int(e == EDGE_LEFT ? 1 : e == EDGE_RIGHT ? -1 : 0),
                                   wl_fixed_from_int(e == EDGE_TOP ? 1 : e == EDGE_BOTTOM ? -1 : 0));
    zwlr_virtual_pointer_v1_frame(virtual_pointer);
}

static void pointer_button(void *d, struct wl_pointer *p, uint32_t serial, uint32_t time, uint32_t button, uint32_t state) {
    (void)d, (void)p, (void)serial;
    pthread_mutex_lock(&lock);
    int k = on;
    pthread_mutex_unlock(&lock);
    if (state == WL_POINTER_BUTTON_STATE_PRESSED) {
        if (k >= 0 && held_button < 0) held_button = (int)button, held_moved = 0, held_x = ptr_x, held_y = ptr_y;
        return;
    }
    if ((int)button != held_button) return;
    held_button = -1;
    // Let go where it was pressed: a click on what's under the strip, done again there.
    if (k < 0 || held_moved || !virtual_pointer) return;
    step_in(k, time);
    zwlr_virtual_pointer_v1_button(virtual_pointer, time, button, WL_POINTER_BUTTON_STATE_PRESSED);
    zwlr_virtual_pointer_v1_frame(virtual_pointer);
    zwlr_virtual_pointer_v1_button(virtual_pointer, time, button, WL_POINTER_BUTTON_STATE_RELEASED);
    zwlr_virtual_pointer_v1_frame(virtual_pointer);
}

static void pointer_axis(void *d, struct wl_pointer *p, uint32_t time, uint32_t axis, wl_fixed_t value) {
    (void)d, (void)p;
    pthread_mutex_lock(&lock);
    int k = on;
    pthread_mutex_unlock(&lock);
    if (k < 0 || !virtual_pointer || held_button >= 0) return;
    step_in(k, time);
    zwlr_virtual_pointer_v1_axis_source(virtual_pointer, WL_POINTER_AXIS_SOURCE_WHEEL);
    zwlr_virtual_pointer_v1_axis(virtual_pointer, time, axis, value);
    zwlr_virtual_pointer_v1_frame(virtual_pointer);
}

static const struct wl_pointer_listener pointer_listener = {
    .enter = pointer_enter, .leave = pointer_leave, .motion = pointer_motion, .button = pointer_button, .axis = pointer_axis};

static void relative_motion(void *d, struct zwp_relative_pointer_v1 *r, uint32_t hi, uint32_t lo, wl_fixed_t dx, wl_fixed_t dy,
                            wl_fixed_t dx_raw, wl_fixed_t dy_raw) {
    (void)d, (void)r, (void)hi, (void)lo, (void)dx_raw, (void)dy_raw;
    pthread_mutex_lock(&lock);
    // Not while a button is held (a press on the strip, or dragging from it), nor on a slow edge
    // until the cursor has been on it a moment (what's left of a throw up to a bar isn't a push).
    if (on >= 0 && held_button < 0 && (!strips[on].slow || now_ns() - on_since >= SETTLE_NS)) {
        float x = (float)wl_fixed_to_double(dx), y = (float)wl_fixed_to_double(dy);
        float out = on_edge == EDGE_LEFT ? -x : on_edge == EDGE_RIGHT ? x : on_edge == EDGE_TOP ? -y : y;
        on_push = on_push + out > 0 ? on_push + out : 0;
    }
    pthread_mutex_unlock(&lock);
}

static const struct zwp_relative_pointer_v1_listener relative_listener = {relative_motion};

static void seat_capabilities(void *d, struct wl_seat *s, uint32_t caps) {
    (void)d;
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !pointer) {
        pointer = wl_seat_get_pointer(s);
        wl_pointer_add_listener(pointer, &pointer_listener, NULL);
        if (relative_manager) {
            relative = zwp_relative_pointer_manager_v1_get_relative_pointer(relative_manager, pointer);
            zwp_relative_pointer_v1_add_listener(relative, &relative_listener, NULL);
        }
    }
}
static void seat_name(void *d, struct wl_seat *s, const char *name) { (void)d, (void)s, (void)name; }
static const struct wl_seat_listener seat_listener = {seat_capabilities, seat_name};

// ---- outputs and globals ----

static void output_geometry(void *d, struct wl_output *o, int32_t x, int32_t y, int32_t pw, int32_t ph, int32_t sub, const char *make,
                            const char *model, int32_t transform) {
    (void)d, (void)o, (void)x, (void)y, (void)pw, (void)ph, (void)sub, (void)make, (void)model, (void)transform;
}
static void output_mode(void *d, struct wl_output *o, uint32_t flags, int32_t w, int32_t h, int32_t refresh) {
    (void)d, (void)o, (void)flags, (void)w, (void)h, (void)refresh;
}
static void output_done(void *d, struct wl_output *o) { (void)d, (void)o; }
static void output_scale(void *d, struct wl_output *o, int32_t f) { (void)d, (void)o, (void)f; }
static void output_name(void *d, struct wl_output *o, const char *name) {
    (void)o;
    snprintf(((Output *)d)->name, sizeof((Output *)d)->name, "%s", name);
}
static void output_description(void *d, struct wl_output *o, const char *desc) { (void)d, (void)o, (void)desc; }
static const struct wl_output_listener output_listener = {output_geometry, output_mode, output_done, output_scale, output_name, output_description};

static void global(void *d, struct wl_registry *r, uint32_t id, const char *iface, uint32_t version) {
    (void)d;
    if (!strcmp(iface, wl_compositor_interface.name)) {
        compositor = wl_registry_bind(r, id, &wl_compositor_interface, 4);
    } else if (!strcmp(iface, wl_shm_interface.name)) {
        shm = wl_registry_bind(r, id, &wl_shm_interface, 1);
    } else if (!strcmp(iface, zwlr_layer_shell_v1_interface.name)) {
        layer_shell = wl_registry_bind(r, id, &zwlr_layer_shell_v1_interface, 1);
    } else if (!strcmp(iface, zwlr_virtual_pointer_manager_v1_interface.name)) {
        virtual_manager = wl_registry_bind(r, id, &zwlr_virtual_pointer_manager_v1_interface, 1);
    } else if (!strcmp(iface, zwp_relative_pointer_manager_v1_interface.name)) {
        relative_manager = wl_registry_bind(r, id, &zwp_relative_pointer_manager_v1_interface, 1);
    } else if (!strcmp(iface, wl_seat_interface.name) && !seat) {
        // Version 4 at most: its pointer then sends no frame or axis-source events (listened to none).
        seat = wl_registry_bind(r, id, &wl_seat_interface, version < 4 ? version : 4);
        wl_seat_add_listener(seat, &seat_listener, NULL);
    } else if (!strcmp(iface, wl_output_interface.name) && version >= 4 && output_count < MAX_OUTPUTS) {
        // Packed: compacting the array on removal would move the listeners' data from under them.
        Output *out = NULL;
        for (int i = 0; i < output_count && !out; i++)
            if (!outputs[i].o) out = &outputs[i];
        if (!out) out = &outputs[output_count++];
        memset(out, 0, sizeof *out);
        out->id = id;
        out->o = wl_registry_bind(r, id, &wl_output_interface, 4);
        wl_output_add_listener(out->o, &output_listener, out);
    }
}

static void global_remove(void *d, struct wl_registry *r, uint32_t id) {
    (void)d, (void)r;
    for (int i = 0; i < output_count; i++)
        if (outputs[i].o && outputs[i].id == id) {
            wl_output_release(outputs[i].o);
            outputs[i].o = NULL, outputs[i].name[0] = 0;
        }
}

static const struct wl_registry_listener registry_listener = {global, global_remove};

// ---- the thread ----

static void *run(void *arg) {
    (void)arg;
    int fd = wl_display_get_fd(dpy);
    for (;;) {
        reconcile();
        while (wl_display_prepare_read(dpy) != 0) wl_display_dispatch_pending(dpy);
        wl_display_flush(dpy);
        struct pollfd p[2] = {{fd, POLLIN, 0}, {wake[0], POLLIN, 0}};
        if (poll(p, 2, 1000) > 0 && (p[0].revents & POLLIN)) {
            if (wl_display_read_events(dpy) < 0) break;
        } else {
            wl_display_cancel_read(dpy);
        }
        if (p[0].revents & (POLLERR | POLLHUP)) break;
        if (p[1].revents & POLLIN) {
            char b[64];
            while (read(wake[0], b, sizeof b) > 0) {
            }
        }
        if (wl_display_dispatch_pending(dpy) < 0) break;
    }
    fprintf(stderr, "edges: the Wayland connection ended\n");
    pthread_mutex_lock(&lock);
    on = -1;
    pthread_mutex_unlock(&lock);
    return NULL;
}

int edges_start(void) {
    dpy = wl_display_connect(NULL);
    if (!dpy) return -1;
    struct wl_registry *registry = wl_display_get_registry(dpy);
    wl_registry_add_listener(registry, &registry_listener, NULL);
    wl_display_roundtrip(dpy); // the globals
    wl_display_roundtrip(dpy); // the outputs' names, the seat's pointer
    if (!compositor || !shm || !layer_shell || !relative_manager || !pointer || !relative) {
        fprintf(stderr, "edges: the compositor lacks %s\n", !layer_shell ? "wlr-layer-shell" : !relative_manager ? "relative-pointer" : "a pointer");
        wl_display_disconnect(dpy);
        dpy = NULL;
        return -1;
    }
    // Without it a click on a strip goes nowhere, as it always did.
    if (virtual_manager) virtual_pointer = zwlr_virtual_pointer_manager_v1_create_virtual_pointer(virtual_manager, seat);
    else fprintf(stderr, "edges: no wlr-virtual-pointer: clicks on the strips are lost\n");
    const char *theme = getenv("XCURSOR_THEME"), *size = getenv("XCURSOR_SIZE");
    cursor_theme = wl_cursor_theme_load(theme, size && atoi(size) > 0 ? atoi(size) : 24, shm);
    if (cursor_theme) cursor_surface = wl_compositor_create_surface(compositor);
    if (pipe2(wake, O_CLOEXEC | O_NONBLOCK) < 0) return -1;
    pthread_t t;
    if (pthread_create(&t, NULL, run, NULL)) return -1;
    pthread_detach(t);
    return 0;
}

void edges_set(const EdgeSpec *specs, int n) {
    if (!dpy) return;
    if (n > MAX_STRIPS) n = MAX_STRIPS;
    pthread_mutex_lock(&lock);
    int same = n == wanted_count && !memcmp(specs, wanted, sizeof *specs * (size_t)n);
    if (!same) memcpy(wanted, specs, sizeof *specs * (size_t)n), wanted_count = n;
    pthread_mutex_unlock(&lock);
    if (!same && write(wake[1], "", 1) < 0) {
    }
}

int edges_on(char *output, int cap, int *edge, float *along, float *push) {
    pthread_mutex_lock(&lock);
    int got = on >= 0;
    if (got) snprintf(output, (size_t)cap, "%s", on_output), *edge = on_edge, *along = on_along, *push = on_push;
    pthread_mutex_unlock(&lock);
    return got;
}
