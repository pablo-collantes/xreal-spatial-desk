#define _GNU_SOURCE
#include "hypr.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

static struct sockaddr_un address = {.sun_family = AF_UNIX};

int hypr_init(void) {
    const char *runtime = getenv("XDG_RUNTIME_DIR"), *sig = getenv("HYPRLAND_INSTANCE_SIGNATURE");
    char dir[64], newest[256] = "";
    snprintf(dir, sizeof dir, "%.50s/hypr", runtime ? runtime : "/tmp");
    if (!sig) {
        // As desk.py does: the most recently started instance.
        DIR *d = opendir(dir);
        time_t best = 0;
        for (struct dirent *e; d && (e = readdir(d));) {
            if (e->d_name[0] == '.') continue;
            char p[sizeof dir + sizeof e->d_name + 1];
            struct stat st;
            snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
            if (stat(p, &st) == 0 && st.st_mtime >= best) best = st.st_mtime, memcpy(newest, e->d_name, sizeof newest);
        }
        if (d) closedir(d);
        sig = newest;
    }
    if (snprintf(address.sun_path, sizeof address.sun_path, "%s/%s/.socket.sock", dir, sig) >= (int)sizeof address.sun_path) return -1;
    return access(address.sun_path, F_OK) == 0 ? 0 : -1;
}

/** One request; the reply in [out] (NUL-terminated), its length or -1. */
static int request(const char *req, char *out, int cap) {
    int s = socket(AF_UNIX, SOCK_STREAM, 0);
    struct timeval tv = {1, 0};
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    if (connect(s, (struct sockaddr *)&address, sizeof address) < 0 || write(s, req, strlen(req)) < 0) {
        close(s);
        return -1;
    }
    int n = 0;
    for (ssize_t r; n < cap - 1 && (r = read(s, out + n, (size_t)(cap - 1 - n))) > 0;) n += (int)r;
    out[n] = 0;
    close(s);
    return n;
}

int hypr_cursor(int *x, int *y) {
    char buf[64];
    if (request("cursorpos", buf, sizeof buf) <= 0) return -1;
    return sscanf(buf, "%d, %d", x, y) == 2 ? 0 : -1;
}

/** The value after "key: " on [line], or NULL. */
static const char *field(const char *line, const char *key) {
    while (*line == '\t' || *line == ' ') line++;
    size_t n = strlen(key);
    return strncmp(line, key, n) == 0 && line[n] == ':' ? line + n + (line[n + 1] == ' ' ? 2 : 1) : NULL;
}

static void copy(char *dst, size_t cap, const char *src) {
    snprintf(dst, cap, "%.*s", (int)strcspn(src, "\n"), src);
}

int hypr_monitors(HyprMonitor *out, int cap) {
    enum { SIZE = 65536 };
    char *buf = malloc(SIZE);
    if (request("monitors", buf, SIZE) <= 0) {
        free(buf);
        return -1;
    }
    int n = -1;
    for (char *line = buf, *next; line && *line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        const char *v;
        if (!strncmp(line, "Monitor ", 8)) {
            if (n + 1 >= cap) break;
            memset(&out[++n], 0, sizeof *out);
            sscanf(line + 8, "%31s (ID %d)", out[n].name, &out[n].id);
        } else if (n < 0) {
            continue;
        } else if (line[0] == '\t' && strchr(line, '@') && strstr(line, " at ") && !out[n].w) {
            float hz;
            int pw, ph;
            if (sscanf(line + 1, "%dx%d@%f at %dx%d", &pw, &ph, &hz, &out[n].x, &out[n].y) == 5)
                out[n].w = out[n].px_w = pw, out[n].h = out[n].px_h = ph, out[n].hz = hz, out[n].scale = 1;
        } else if ((v = field(line, "description"))) {
            copy(out[n].description, sizeof out[n].description, v);
        } else if ((v = field(line, "model"))) {
            copy(out[n].model, sizeof out[n].model, v);
        } else if ((v = field(line, "active workspace"))) {
            out[n].workspace = atoi(v);
        } else if ((v = field(line, "special workspace"))) {
            out[n].special = atoi(v);
        } else if ((v = field(line, "focused"))) {
            out[n].focused = !strncmp(v, "yes", 3);
        } else if ((v = field(line, "reserved"))) {
            sscanf(v, "%*d %d", &out[n].reserved_top);
        } else if ((v = field(line, "scale"))) {
            // Layout coordinates are the mode divided by the scale.
            float s = strtof(v, NULL);
            if (s > 0.1f) out[n].w = (int)(out[n].px_w / s + 0.5f), out[n].h = (int)(out[n].px_h / s + 0.5f), out[n].scale = s;
        }
    }
    free(buf);
    return n + 1;
}

/** A layer that's always there, under or beside what's opened over it. */
static int always_there(const char *ns) {
    size_t n = strlen(ns);
    return (n >= 3 && !strcmp(ns + n - 3, "bar")) || (n >= 5 && !strcmp(ns + n - 5, "-dock")) || strstr(ns, "background") ||
           strstr(ns, "wallpaper") || strstr(ns, "notification");
}

int hypr_layers_up(HyprMonitor *m, int n) {
    enum { SIZE = 65536 };
    char *buf = malloc(SIZE);
    if (request("layers", buf, SIZE) <= 0) {
        free(buf);
        return -1;
    }
    for (int i = 0; i < n; i++) m[i].layer_up = 0, m[i].edges_taken = 0;
    HyprMonitor *at = NULL;
    int level = 0;
    for (char *line = buf, *next; line && *line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        char name[32];
        const char *ns;
        if (sscanf(line, "Monitor %31[^:]:", name) == 1) {
            at = NULL;
            for (int i = 0; i < n; i++)
                if (!strcmp(m[i].name, name)) at = &m[i];
        } else if (sscanf(line, " Layer level %d", &level) == 1) {
        } else if (at && (ns = strstr(line, "namespace: "))) {
            char space[96];
            const char *box = strstr(line, "xywh: ");
            int x, y, w, h;
            snprintf(space, sizeof space, "%.*s", (int)strcspn(ns + 11, ","), ns + 11);
            if (level >= 2 && !always_there(space)) at->layer_up = 1;
            if (box && sscanf(box + 6, "%d %d %d %d", &x, &y, &w, &h) == 4 && strcmp(space, "xdesk-edge")) {
                if (w <= 2 && x == at->x) at->edges_taken |= 1;
                if (w <= 2 && x + w == at->x + at->w) at->edges_taken |= 2;
                if (h <= 2 && y == at->y) at->edges_taken |= 4;
                if (h <= 2 && y + h == at->y + at->h) at->edges_taken |= 8;
            }
        }
    }
    free(buf);
    return 0;
}

/** The windows in a reply as "clients" gives them (in place). */
static int parse_windows(char *buf, HyprWindow *out, int cap) {
    int n = -1;
    for (char *line = buf, *next; line && *line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        const char *v;
        if (!strncmp(line, "Window ", 7)) {
            if (n + 1 >= cap) break;
            memset(&out[++n], 0, sizeof *out);
            snprintf(out[n].address, sizeof out[n].address, "0x%.*s", (int)strcspn(line + 7, " "), line + 7);
            out[n].focus_history = 99;
        } else if (n < 0) {
            continue;
        } else if ((v = field(line, "mapped"))) {
            out[n].mapped = atoi(v);
        } else if ((v = field(line, "hidden"))) {
            out[n].hidden = atoi(v);
        } else if ((v = field(line, "visible"))) {
            out[n].visible = atoi(v);
        } else if ((v = field(line, "at"))) {
            sscanf(v, "%d,%d", &out[n].x, &out[n].y);
        } else if ((v = field(line, "size"))) {
            sscanf(v, "%d,%d", &out[n].w, &out[n].h);
        } else if ((v = field(line, "workspace"))) {
            out[n].workspace = atoi(v);
            const char *name = strchr(v, '(');
            if (name) snprintf(out[n].ws_name, sizeof out[n].ws_name, "%.*s", (int)strcspn(name + 1, ")\n"), name + 1);
        } else if ((v = field(line, "monitor"))) {
            out[n].monitor = atoi(v);
        } else if ((v = field(line, "class"))) {
            copy(out[n].cls, sizeof out[n].cls, v);
        } else if ((v = field(line, "title"))) {
            copy(out[n].title, sizeof out[n].title, v);
        } else if ((v = field(line, "fullscreen"))) {
            out[n].fullscreen = atoi(v);
        } else if ((v = field(line, "focusHistoryID"))) {
            out[n].focus_history = atoi(v);
        } else if ((v = field(line, "stableID"))) {
            copy(out[n].stable, sizeof out[n].stable, v);
        } else if ((v = field(line, "floating"))) {
            out[n].floating = atoi(v);
        }
    }
    return n + 1;
}

int hypr_windows(HyprWindow *out, int cap) {
    enum { SIZE = 1 << 18 };
    char *buf = malloc(SIZE);
    if (request("clients", buf, SIZE) <= 0) {
        free(buf);
        return -1;
    }
    int n = parse_windows(buf, out, cap);
    free(buf);
    return n;
}

int hypr_active(HyprWindow *out) {
    char buf[4096];
    if (request("activewindow", buf, sizeof buf) <= 0) return -1;
    return parse_windows(buf, out, 1) == 1 ? 0 : -1;
}

int hypr_ask(const char *req) {
    char reply[256];
    if (request(req, reply, sizeof reply) < 0) return -1;
    if (strncmp(reply, "ok", 2) != 0) {
        printf("hyprland: %.200s -> %s\n", req, reply);
        return -1;
    }
    return 0;
}

int hypr_repl(const char *lua, char *out, int cap) {
    char req[2048];
    snprintf(req, sizeof req, "repl %s", lua);
    return request(req, out, cap);
}

int hypr_dispatch(const char *lua) {
    char req[1024];
    snprintf(req, sizeof req, "dispatch %s", lua);
    return hypr_ask(req);
}

int hypr_eval(const char *lua) {
    char req[1024];
    snprintf(req, sizeof req, "eval %s", lua);
    return hypr_ask(req);
}

void hypr_move_cursor(int x, int y) {
    char lua[96];
    snprintf(lua, sizeof lua, "hl.dsp.cursor.move({ x = %d, y = %d })", x, y);
    hypr_dispatch(lua);
}

void hypr_focus_window(const char *address) {
    char lua[96];
    snprintf(lua, sizeof lua, "hl.dsp.focus({ window = \"address:%s\" })", address);
    hypr_dispatch(lua);
}

void hypr_focus_monitor(const char *name) {
    char lua[96];
    snprintf(lua, sizeof lua, "hl.dsp.focus({ monitor = \"%.31s\" })", name);
    hypr_dispatch(lua);
}
