#define _GNU_SOURCE
#include "capture.h"

#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>

#include "ext-foreign-toplevel-list-v1-client-protocol.h"
#include "ext-image-capture-source-v1-client-protocol.h"
#include "ext-image-copy-capture-v1-client-protocol.h"

#define MAX_OUTPUTS 16
#define MAX_TOPLEVELS 128

struct Capture {
    char wanted[64];
    int window; // a window (by stable ID), else an output (by name)
    atomic_int stop, gone;

    pthread_mutex_t lock;
    uint8_t *pixels;
    int width, height, bgr, fresh;

    // The thread's own, for the connection it has.
    struct wl_shm *shm;
    struct ext_output_image_capture_source_manager_v1 *output_sources;
    struct ext_foreign_toplevel_image_capture_source_manager_v1 *toplevel_sources;
    struct ext_image_copy_capture_manager_v1 *copier;
    struct ext_foreign_toplevel_list_v1 *toplevel_list;
    struct output { struct wl_output *o; char name[64]; } outputs[MAX_OUTPUTS];
    int output_count;
    struct toplevel { struct ext_foreign_toplevel_handle_v1 *h; char id[64]; int closed; } toplevels[MAX_TOPLEVELS];
    int toplevel_count;
    // The session says what buffer it wants, then done; stopped when the source goes away.
    uint32_t want_w, want_h, want_format;
    int constraints_done, stopped, frame_ready, frame_failed;
    uint32_t fail_reason;
};

// wl_output: only the name matters.
static void o_geometry(void *d, struct wl_output *o, int32_t x, int32_t y, int32_t pw, int32_t ph, int32_t sp, const char *mk, const char *md, int32_t t) {
    (void)d, (void)o, (void)x, (void)y, (void)pw, (void)ph, (void)sp, (void)mk, (void)md, (void)t;
}
static void o_mode(void *d, struct wl_output *o, uint32_t f, int32_t w, int32_t h, int32_t r) { (void)d, (void)o, (void)f, (void)w, (void)h, (void)r; }
static void o_done(void *d, struct wl_output *o) { (void)d, (void)o; }
static void o_scale(void *d, struct wl_output *o, int32_t s) { (void)d, (void)o, (void)s; }
static void o_name(void *d, struct wl_output *o, const char *name) {
    (void)o;
    snprintf(((struct output *)d)->name, sizeof ((struct output *)d)->name, "%s", name);
}
static void o_description(void *d, struct wl_output *o, const char *s) { (void)d, (void)o, (void)s; }
static const struct wl_output_listener output_listener = {o_geometry, o_mode, o_done, o_scale, o_name, o_description};

// ext-foreign-toplevel: only the identifier and closing matter.
static void t_closed(void *d, struct ext_foreign_toplevel_handle_v1 *h) {
    (void)h;
    ((struct toplevel *)d)->closed = 1;
}
static void t_done(void *d, struct ext_foreign_toplevel_handle_v1 *h) { (void)d, (void)h; }
static void t_title(void *d, struct ext_foreign_toplevel_handle_v1 *h, const char *s) { (void)d, (void)h, (void)s; }
static void t_app_id(void *d, struct ext_foreign_toplevel_handle_v1 *h, const char *s) { (void)d, (void)h, (void)s; }
static void t_identifier(void *d, struct ext_foreign_toplevel_handle_v1 *h, const char *id) {
    (void)h;
    snprintf(((struct toplevel *)d)->id, sizeof ((struct toplevel *)d)->id, "%s", id);
}
static const struct ext_foreign_toplevel_handle_v1_listener toplevel_listener = {t_closed, t_done, t_title, t_app_id, t_identifier};

static void l_toplevel(void *d, struct ext_foreign_toplevel_list_v1 *l, struct ext_foreign_toplevel_handle_v1 *h) {
    (void)l;
    Capture *c = d;
    if (c->toplevel_count >= MAX_TOPLEVELS) {
        ext_foreign_toplevel_handle_v1_destroy(h);
        return;
    }
    struct toplevel *t = &c->toplevels[c->toplevel_count++];
    memset(t, 0, sizeof *t);
    t->h = h;
    ext_foreign_toplevel_handle_v1_add_listener(h, &toplevel_listener, t);
}
static void l_finished(void *d, struct ext_foreign_toplevel_list_v1 *l) { (void)d, (void)l; }
static const struct ext_foreign_toplevel_list_v1_listener list_listener = {l_toplevel, l_finished};

static void global(void *d, struct wl_registry *r, uint32_t id, const char *iface, uint32_t version) {
    Capture *c = d;
    if (!strcmp(iface, wl_shm_interface.name)) {
        c->shm = wl_registry_bind(r, id, &wl_shm_interface, 1);
    } else if (!strcmp(iface, wl_output_interface.name) && !c->window && c->output_count < MAX_OUTPUTS && version >= 4) {
        struct output *out = &c->outputs[c->output_count++];
        out->o = wl_registry_bind(r, id, &wl_output_interface, 4);
        wl_output_add_listener(out->o, &output_listener, out);
    } else if (!strcmp(iface, ext_output_image_capture_source_manager_v1_interface.name) && !c->window) {
        c->output_sources = wl_registry_bind(r, id, &ext_output_image_capture_source_manager_v1_interface, 1);
    } else if (!strcmp(iface, ext_foreign_toplevel_image_capture_source_manager_v1_interface.name) && c->window) {
        c->toplevel_sources = wl_registry_bind(r, id, &ext_foreign_toplevel_image_capture_source_manager_v1_interface, 1);
    } else if (!strcmp(iface, ext_foreign_toplevel_list_v1_interface.name) && c->window) {
        c->toplevel_list = wl_registry_bind(r, id, &ext_foreign_toplevel_list_v1_interface, 1);
        ext_foreign_toplevel_list_v1_add_listener(c->toplevel_list, &list_listener, c);
    } else if (!strcmp(iface, ext_image_copy_capture_manager_v1_interface.name)) {
        c->copier = wl_registry_bind(r, id, &ext_image_copy_capture_manager_v1_interface, 1);
    }
}
static void global_remove(void *d, struct wl_registry *r, uint32_t id) { (void)d, (void)r, (void)id; }
static const struct wl_registry_listener registry_listener = {global, global_remove};

static void s_size(void *d, struct ext_image_copy_capture_session_v1 *s, uint32_t w, uint32_t h) {
    (void)s;
    Capture *c = d;
    c->want_w = w, c->want_h = h;
}
static void s_shm_format(void *d, struct ext_image_copy_capture_session_v1 *s, uint32_t f) {
    (void)s;
    Capture *c = d;
    // XRGB/ARGB first (B, G, R in memory); XBGR/ABGR if that's all there is.
    if (f == WL_SHM_FORMAT_XRGB8888 || (f == WL_SHM_FORMAT_ARGB8888 && c->want_format != WL_SHM_FORMAT_XRGB8888)) c->want_format = f;
    else if ((f == WL_SHM_FORMAT_XBGR8888 || f == WL_SHM_FORMAT_ABGR8888) && c->want_format == UINT32_MAX) c->want_format = f;
}
static void s_dmabuf_device(void *d, struct ext_image_copy_capture_session_v1 *s, struct wl_array *a) { (void)d, (void)s, (void)a; }
static void s_dmabuf_format(void *d, struct ext_image_copy_capture_session_v1 *s, uint32_t f, struct wl_array *m) { (void)d, (void)s, (void)f, (void)m; }
static void s_done(void *d, struct ext_image_copy_capture_session_v1 *s) {
    (void)s;
    ((Capture *)d)->constraints_done = 1;
}
static void s_stopped(void *d, struct ext_image_copy_capture_session_v1 *s) {
    (void)s;
    ((Capture *)d)->stopped = 1;
}
static const struct ext_image_copy_capture_session_v1_listener session_listener = {
    s_size, s_shm_format, s_dmabuf_device, s_dmabuf_format, s_done, s_stopped,
};

static void f_transform(void *d, struct ext_image_copy_capture_frame_v1 *f, uint32_t t) { (void)d, (void)f, (void)t; }
static void f_damage(void *d, struct ext_image_copy_capture_frame_v1 *f, int32_t x, int32_t y, int32_t w, int32_t h) { (void)d, (void)f, (void)x, (void)y, (void)w, (void)h; }
static void f_time(void *d, struct ext_image_copy_capture_frame_v1 *f, uint32_t hi, uint32_t lo, uint32_t ns) { (void)d, (void)f, (void)hi, (void)lo, (void)ns; }
static void f_ready(void *d, struct ext_image_copy_capture_frame_v1 *f) {
    (void)f;
    ((Capture *)d)->frame_ready = 1;
}
static void f_failed(void *d, struct ext_image_copy_capture_frame_v1 *f, uint32_t reason) {
    (void)f;
    Capture *c = d;
    c->frame_failed = 1, c->fail_reason = reason;
}
static const struct ext_image_copy_capture_frame_v1_listener frame_listener = {f_transform, f_damage, f_time, f_ready, f_failed};

/** Dispatches what arrives within [ms]; -1 if the connection failed. Lets the thread see stop. */
static int dispatch_for(struct wl_display *d, int ms) {
    while (wl_display_prepare_read(d) != 0)
        if (wl_display_dispatch_pending(d) < 0) return -1;
    if (wl_display_flush(d) < 0) {
        wl_display_cancel_read(d);
        return -1;
    }
    struct pollfd p = {wl_display_get_fd(d), POLLIN, 0};
    int r = poll(&p, 1, ms);
    if (r <= 0) {
        wl_display_cancel_read(d);
        return r < 0 ? -1 : 0;
    }
    if (wl_display_read_events(d) < 0) return -1;
    return wl_display_dispatch_pending(d) < 0 ? -1 : 0;
}

struct shm_buffer {
    struct wl_buffer *buffer;
    uint8_t *data;
    size_t size;
    int width, height;
};

static int make_buffer(Capture *c, struct shm_buffer *b) {
    int stride = (int)c->want_w * 4;
    b->width = (int)c->want_w, b->height = (int)c->want_h, b->size = (size_t)stride * c->want_h;
    int fd = memfd_create("xdesk-capture", MFD_CLOEXEC);
    if (fd < 0 || ftruncate(fd, (off_t)b->size) < 0) return -1;
    b->data = mmap(NULL, b->size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (b->data == MAP_FAILED) return -1;
    struct wl_shm_pool *pool = wl_shm_create_pool(c->shm, fd, (int32_t)b->size);
    b->buffer = wl_shm_pool_create_buffer(pool, 0, b->width, b->height, stride, c->want_format);
    wl_shm_pool_destroy(pool);
    close(fd);
    return 0;
}

static void free_buffer(struct shm_buffer *b) {
    if (b->buffer) wl_buffer_destroy(b->buffer);
    if (b->data && b->data != MAP_FAILED) munmap(b->data, b->size);
    memset(b, 0, sizeof *b);
}

/** The source to capture on this connection, or NULL (printed why). */
static struct ext_image_capture_source_v1 *find_source(Capture *c, struct wl_display *display, int quiet) {
    if (c->window) {
        if (!c->toplevel_list || !c->toplevel_sources) {
            printf("capture: the compositor can't capture windows\n");
            return NULL;
        }
        wl_display_roundtrip(display); // the toplevels' identifiers
        for (int i = 0; i < c->toplevel_count; i++)
            if (!strcmp(c->toplevels[i].id, c->wanted) && !c->toplevels[i].closed)
                return ext_foreign_toplevel_image_capture_source_manager_v1_create_source(c->toplevel_sources, c->toplevels[i].h);
        printf("capture: no window %s\n", c->wanted);
        return NULL;
    }
    struct wl_output *output = NULL;
    for (int i = 0; i < c->output_count; i++)
        if (!strcmp(c->outputs[i].name, c->wanted)) output = c->outputs[i].o;
    if (!c->output_sources || !output) {
        if (!quiet) {
            printf("capture: %s\n", !output ? "no such output" : "the compositor lacks ext-image-copy-capture-v1");
            for (int i = 0; i < c->output_count; i++) printf("  output %s\n", c->outputs[i].name);
        }
        return NULL;
    }
    return ext_output_image_capture_source_manager_v1_create_source(c->output_sources, output);
}

/** One session until the source stops, the connection fails or [stop]: 1 if it mirrored, 0 if it
 * couldn't start (try again later), -1 to give up. */
static int run(Capture *c, int quiet) {
    struct wl_display *display = wl_display_connect(NULL);
    if (!display) {
        printf("capture: no Wayland display\n");
        return -1;
    }
    c->output_count = 0, c->toplevel_count = 0;
    c->shm = NULL, c->output_sources = NULL, c->toplevel_sources = NULL, c->copier = NULL, c->toplevel_list = NULL;
    struct wl_registry *registry = wl_display_get_registry(display);
    wl_registry_add_listener(registry, &registry_listener, c);
    wl_display_roundtrip(display);
    wl_display_roundtrip(display); // the outputs' names, the toplevels
    struct ext_image_capture_source_v1 *source = c->shm && c->copier ? find_source(c, display, quiet) : NULL;
    if (!source) {
        wl_display_disconnect(display);
        return c->window ? -1 : 0;
    }
    struct ext_image_copy_capture_session_v1 *session = ext_image_copy_capture_manager_v1_create_session(
        c->copier, source, EXT_IMAGE_COPY_CAPTURE_MANAGER_V1_OPTIONS_PAINT_CURSORS);
    c->constraints_done = 0, c->stopped = 0, c->want_format = UINT32_MAX;
    ext_image_copy_capture_session_v1_add_listener(session, &session_listener, c);
    int failed = 0;
    while (!c->constraints_done && !c->stopped && !c->stop && !failed) failed = dispatch_for(display, 100) < 0;
    struct shm_buffer buf = {0};
    int result = 0;
    if (c->stop || failed) goto done;
    if (c->stopped || c->want_format == UINT32_MAX || make_buffer(c, &buf) < 0) {
        printf("capture: %s offered no usable buffer\n", c->wanted);
        result = c->window ? -1 : 0;
        goto done;
    }
    printf("capture: mirroring %s %s, %dx%d\n", c->window ? "window" : "output", c->wanted, buf.width, buf.height);
    result = 1;
    while (!c->stop) {
        if (c->constraints_done && ((int)c->want_w != buf.width || (int)c->want_h != buf.height)) {
            free_buffer(&buf);
            if (make_buffer(c, &buf) < 0) break;
        }
        struct ext_image_copy_capture_frame_v1 *frame = ext_image_copy_capture_session_v1_create_frame(session);
        c->frame_ready = 0, c->frame_failed = 0;
        ext_image_copy_capture_frame_v1_add_listener(frame, &frame_listener, c);
        ext_image_copy_capture_frame_v1_attach_buffer(frame, buf.buffer);
        ext_image_copy_capture_frame_v1_damage_buffer(frame, 0, 0, buf.width, buf.height);
        ext_image_copy_capture_frame_v1_capture(frame);
        // The compositor answers once the source has something new to show.
        while (!c->frame_ready && !c->frame_failed && !c->stopped && !c->stop && !failed) failed = dispatch_for(display, 100) < 0;
        ext_image_copy_capture_frame_v1_destroy(frame);
        if (failed) break;
        if (c->frame_ready) {
            pthread_mutex_lock(&c->lock);
            if (!c->pixels || c->width != buf.width || c->height != buf.height) {
                free(c->pixels);
                c->pixels = malloc(buf.size);
            }
            memcpy(c->pixels, buf.data, buf.size);
            c->width = buf.width, c->height = buf.height, c->fresh = 1;
            c->bgr = c->want_format == WL_SHM_FORMAT_XRGB8888 || c->want_format == WL_SHM_FORMAT_ARGB8888;
            pthread_mutex_unlock(&c->lock);
        } else if (c->stopped || c->fail_reason == EXT_IMAGE_COPY_CAPTURE_FRAME_V1_FAILURE_REASON_STOPPED) {
            result = c->window ? -1 : 0;
            break;
        } else if (c->fail_reason == EXT_IMAGE_COPY_CAPTURE_FRAME_V1_FAILURE_REASON_BUFFER_CONSTRAINTS) {
            c->constraints_done = 0;
            while (!c->constraints_done && !c->stopped && !c->stop && !failed) failed = dispatch_for(display, 100) < 0;
        }
    }
done:
    free_buffer(&buf);
    ext_image_copy_capture_session_v1_destroy(session);
    ext_image_capture_source_v1_destroy(source);
    wl_display_disconnect(display);
    return result;
}

static void *thread(void *arg) {
    Capture *c = arg;
    for (int quiet = 0; !c->stop;) {
        int r = run(c, quiet);
        if (r < 0) {
            c->gone = 1;
            break;
        }
        if (!c->stop && !quiet) printf("capture: %s %s; trying again every 2 s\n", c->wanted, r ? "stopped" : "isn't there");
        quiet = !r;
        for (int i = 0; i < 20 && !c->stop; i++) usleep(100000);
    }
    // Gone: the owner still holds [c] until it stops it.
    while (!c->stop) usleep(100000);
    pthread_mutex_destroy(&c->lock);
    free(c->pixels);
    free(c);
    return NULL;
}

static Capture *start(const char *wanted, int window) {
    Capture *c = calloc(1, sizeof *c);
    snprintf(c->wanted, sizeof c->wanted, "%s", wanted);
    c->window = window;
    pthread_mutex_init(&c->lock, NULL);
    pthread_t t;
    pthread_create(&t, NULL, thread, c);
    pthread_detach(t);
    return c;
}

Capture *capture_output(const char *name) { return start(name, 0); }
Capture *capture_window(const char *stable_id) { return start(stable_id, 1); }
void capture_stop(Capture *c) { c->stop = 1; }
int capture_gone(Capture *c) { return c->gone; }

int capture_take(Capture *c, void (*fn)(void *ctx, const uint8_t *px, int w, int h, int bgr), void *ctx) {
    pthread_mutex_lock(&c->lock);
    int fresh = c->fresh;
    if (fresh) fn(ctx, c->pixels, c->width, c->height, c->bgr), c->fresh = 0;
    pthread_mutex_unlock(&c->lock);
    return fresh;
}

void capture_size(Capture *c, int *w, int *h) {
    pthread_mutex_lock(&c->lock);
    *w = c->width, *h = c->height;
    pthread_mutex_unlock(&c->lock);
}
