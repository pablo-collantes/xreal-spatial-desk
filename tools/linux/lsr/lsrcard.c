// lsrcard: a test picture for the glasses' own late warp (scene mode 1 + LSR). lsr.py runs it.
//
// The glasses' 3D input is 3840x1080, one 1920x1080 half per eye; lsrcard draws the same picture
// into both halves, or, on a 2D input (the 1S's 1920x1200 at 60 Hz), one picture for both eyes: two flat "displays" side by side, 1.6 m ahead, with a grid and lines of small
// text to judge by. Into the top row of each half goes the record the X1 reads, FrameEmbeddedInfo,
// written as a black and white pixel code (docs/spatial-desk.md has the format). It holds
// the pose the picture was drawn for, the picture's field of view and the plane it lies on. The
// glasses then turn the picture from that pose to their own head pose as it lights up.
//
// What the X1 warps against in this mode is not its own tracker: entering it switches the glasses
// to their "remote" head tracker (perception type 100), which the host feeds, as XREAL's SDK does
// (docs/research/notes-lsr-host-render.md). So lsrcard tracks the head too, from the glasses' IMU
// (gyro only, from where you look at the start), and streams each pose to that tracker over the
// control port (device message 0x2AF8, a perception.PerceptionMsg, 3DoF definition 1), on the IMU's
// own clock. The glasses carry the newest pose forward with their own IMU to the moment each 32-line
// strip of the display lights up, and warp the picture from the pose in its record to that one.
// The record names the tracker to use (its GUID, fields 4 and 5); without one the remote tracker
// answers with no rotation at all, and the picture stays on the head.
//
// The picture is drawn from the newest pose, the same one its record carries. The arrow keys turn
// the drawn pose away from the head: if the X1 does the warp, the displays stay where they are in
// the room and only the picture's edges move.
//
// Keys: arrows turn the drawn pose by 5 degrees (yaw, pitch), 0 back on the head, G the glasses
// fed and told (on) or not (off: the picture stays on the head), N record off/on, P plane on/off,
// Esc or Q quit.
//
// Build: tools/linux/lsr/build.sh.
#define _GNU_SOURCE
#include <SDL3/SDL.h>
#include <GLES3/gl3.h>
#include <arpa/inet.h>
#include <cairo.h>
#include <math.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define HOST "169.254.2.1"
#define CONTROL_PORT 52999
#define SENSOR_PORT 52998
#define DEVICE_MESSAGE 0x2AF8
#define PERCEPTION 0x10 // the device message's category for the perception plugins
#define REMOTE "nr_perception_head_tracking_remote"
#define DEF_3DOF 1 // the remote tracker's 3DoF consumer: poses in ns on the IMU's clock
#define GUID_HIGH 0x5844455300000001ull // any; its low part (field 5) is the definition
#define IMU_REPORT 0x0B
#define EYE_W 1920 // the widest row drawn: one eye's half, or the whole 2D picture
#define RECORD_ROWS 2
#define PIXELS_PER_BYTE 9
#define FRAMING 4
#define MAGIC 0x5AF48B7Bu
#define MAGIC_LOW 0xB2DCF8E6u
#define WARP_PLANE 2
#define STEREO 1
#define PANEL_W 960
#define PANEL_H 640

// ---- the glasses' clock and the head, from the IMU stream ----

static _Atomic int64_t clock_offset; // host monotonic minus the glasses' clock, ns
static atomic_int clock_known;
static atomic_int feeding = 1; // the remote tracker fed, and named in the record
static pthread_mutex_t head_lock = PTHREAD_MUTEX_INITIALIZER;
static float head_q[4] = {0, 0, 0, 1}; // head -> world, x y z w, GL axes (x right, y up, z back)
static float gyro_bias[3];           // rad/s, the IMU's axes (xdesk's gyro-bias-1s)
static int control = -1;             // our own connection to the control port, for the poses
static unsigned long poses_sent, poses_failed;

static void send_pose(const float q[4], uint64_t ts);

static uint64_t now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

static int read_full(int s, void *buf, size_t n) {
    for (size_t got = 0; got < n;) {
        ssize_t r = recv(s, (uint8_t *)buf + got, n - got, 0);
        if (r <= 0) return -1;
        got += (size_t)r;
    }
    return 0;
}

static void *imu_thread(void *arg) {
    (void)arg;
    uint8_t head[6], body[4096];
    for (;;) {
        int s = socket(AF_INET, SOCK_STREAM, 0);
        struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(SENSOR_PORT)};
        inet_pton(AF_INET, HOST, &a.sin_addr);
        if (connect(s, (struct sockaddr *)&a, sizeof a) < 0) {
            close(s);
            sleep(1);
            continue;
        }
        int64_t block_min = INT64_MAX, prev_min = INT64_MAX;
        uint64_t block_start = 0;
        while (read_full(s, head, 6) == 0) {
            uint32_t n = (uint32_t)head[2] << 24 | (uint32_t)head[3] << 16 | (uint32_t)head[4] << 8 | head[5];
            if (n > sizeof body || read_full(s, body, n) < 0) break;
            uint64_t t_recv = now_ns();
            int magic = head[0] << 8 | head[1];
            if ((magic != 0x2836 && magic != 0x2736) || n < 0x48) continue;
            uint32_t type;
            uint64_t ts;
            memcpy(&type, body + 0x18, 4);
            memcpy(&ts, body + 0x08, 8);
            if (type != IMU_REPORT) continue;
            // The gyro, from the IMU's axes (x right, y down, z forward) to GL's.
            float g[3];
            memcpy(g, body + 0x1C, 12);
            float w[3] = {g[0] - gyro_bias[0], -(g[1] - gyro_bias[1]), -(g[2] - gyro_bias[2])};
            static uint64_t last_ts;
            double dt = last_ts ? (double)(int64_t)(ts - last_ts) / 1e9 : 0;
            last_ts = ts;
            float q[4];
            pthread_mutex_lock(&head_lock);
            if (dt > 0 && dt < 0.05) {
                // q <- q * exp(w dt / 2)
                float a = sqrtf(w[0] * w[0] + w[1] * w[1] + w[2] * w[2]) * (float)dt / 2, k = a > 1e-9f ? sinf(a) / (a * 2 / (float)dt) : (float)dt / 2;
                float d[4] = {w[0] * k, w[1] * k, w[2] * k, cosf(a)}, *h = head_q;
                float r[4] = {h[3] * d[0] + h[0] * d[3] + h[1] * d[2] - h[2] * d[1], h[3] * d[1] - h[0] * d[2] + h[1] * d[3] + h[2] * d[0],
                              h[3] * d[2] + h[0] * d[1] - h[1] * d[0] + h[2] * d[3], h[3] * d[3] - h[0] * d[0] - h[1] * d[1] - h[2] * d[2]};
                float n = sqrtf(r[0] * r[0] + r[1] * r[1] + r[2] * r[2] + r[3] * r[3]);
                for (int i = 0; i < 4; i++) head_q[i] = r[i] / n;
            }
            memcpy(q, head_q, sizeof q);
            pthread_mutex_unlock(&head_lock);
            if (feeding) send_pose(q, ts);
            // The quickest delivery in the last 1-2 s.
            int64_t d = (int64_t)(t_recv - ts);
            if (d < block_min) block_min = d;
            if (ts - block_start > 1000000000ull) prev_min = block_min, block_min = d, block_start = ts;
            clock_offset = block_min < prev_min ? block_min : prev_min;
            clock_known = 1;
        }
        close(s);
        sleep(1);
    }
    return NULL;
}

// ---- the record: protobuf, then the pixel code ----

typedef struct {
    uint8_t b[512];
    int n;
} Buf;

static void raw(Buf *o, uint64_t v) {
    while (v & ~0x7Full) o->b[o->n++] = (uint8_t)(v & 0x7F) | 0x80, v >>= 7;
    o->b[o->n++] = (uint8_t)v;
}

// Proto3: zero values are left out, as the glasses' parser expects.
static void pvarint(Buf *o, int field, uint64_t v) {
    if (!v) return;
    raw(o, (uint64_t)field << 3);
    raw(o, v);
}

static void pfloat(Buf *o, int field, float v) {
    uint32_t bits;
    memcpy(&bits, &v, 4);
    if (!bits) return;
    raw(o, (uint64_t)field << 3 | 5);
    memcpy(o->b + o->n, &bits, 4);
    o->n += 4;
}

static void pmessage(Buf *o, int field, const Buf *m) {
    raw(o, (uint64_t)field << 3 | 2);
    raw(o, (uint64_t)m->n);
    memcpy(o->b + o->n, m->b, (size_t)m->n);
    o->n += m->n;
}

/*
 * The record for a picture drawn with the head at [q] (x, y, z, w: head -> world, x right, y up,
 * z back), both eyes from the head's centre through the half-angle tangents [tan_x] x [tan_y], the
 * warp plane [plane_m] ahead (0: no plane), the pose holding at [pose_ns] on the glasses' clock
 * (they use it for their latency statistics only).
 */
static int payload(const float q[4], float tan_x, float tan_y, float plane_m, uint64_t pose_ns, uint64_t frame, int eyes, int named, uint8_t *out) {
    Buf rotation = {0}, pose = {0}, empty = {0}, fov = {0}, point = {0}, normal = {0}, body = {0};
    pfloat(&rotation, 1, q[0]), pfloat(&rotation, 2, q[1]), pfloat(&rotation, 3, q[2]), pfloat(&rotation, 4, q[3]);
    pmessage(&pose, 1, &empty), pmessage(&pose, 2, &rotation);
    // Signed tangents, left < 0 < right and bottom < 0 < top (the glasses build a glFrustum from
    // them), for the whole picture: they skip the record's two rows themselves (hide_metadata_lines).
    pfloat(&fov, 1, -tan_x), pfloat(&fov, 2, tan_x), pfloat(&fov, 3, tan_y), pfloat(&fov, 4, -tan_y);
    pfloat(&point, 3, -plane_m);
    pfloat(&normal, 3, 1.0f);
    // Buffer mode 1: side by side, an entry per eye; 0: one picture and one entry, for both eyes.
    pvarint(&body, 3, WARP_PLANE), pvarint(&body, 6, eyes == 2 ? STEREO : 0), pvarint(&body, 7, pose_ns);
    // The GUID: the glasses hand it to the remote tracker, whose low part picks its consumer.
    if (named) pvarint(&body, 4, GUID_HIGH), pvarint(&body, 5, DEF_3DOF);
    for (int eye = 0; eye < eyes; eye++) {
        Buf m = {0};
        pvarint(&m, 1, (uint64_t)eye);
        pmessage(&m, 2, &pose), pmessage(&m, 3, &fov);
        if (plane_m > 0) pmessage(&m, 4, &point), pmessage(&m, 5, &normal);
        pmessage(&body, 8, &m);
    }
    pvarint(&body, 9, frame);
    uint32_t magic = MAGIC, low = MAGIC_LOW, len = htonl((uint32_t)body.n);
    memcpy(out, &magic, 4), memcpy(out + 4, &len, 4), memcpy(out + 8, &low, 4);
    memcpy(out + 12, body.b, (size_t)body.n);
    return 12 + body.n;
}

static void white(uint8_t *row, int px) { row[px * 4] = row[px * 4 + 1] = row[px * 4 + 2] = 255; }

/*
 * [p] as RGBA from x = 0 of a row [width] wide, black after it: 9 pixels a byte, bit 0 leftmost,
 * then a parity pixel, white when the byte has an even number of ones; framed as [len lo][len hi]
 * [lo + hi + 0x3F] payload [sum]. 0 if it doesn't fit.
 */
static int encode(const uint8_t *p, int n, int width, uint8_t *row) {
    for (int i = 0; i < width; i++) row[i * 4] = row[i * 4 + 1] = row[i * 4 + 2] = 0, row[i * 4 + 3] = 255;
    if (n > width / PIXELS_PER_BYTE - FRAMING) return 0;
    uint8_t framed[300];
    int k = 0, sum = 0;
    framed[k++] = (uint8_t)n, framed[k++] = (uint8_t)(n >> 8), framed[k++] = (uint8_t)((n + (n >> 8) + 0x3F) & 0xFF);
    for (int i = 0; i < n; i++) framed[k++] = p[i], sum += p[i];
    framed[k++] = (uint8_t)sum;
    for (int i = 0; i < k; i++) {
        int ones = 0;
        for (int bit = 0; bit < 8; bit++)
            if (framed[i] >> bit & 1) white(row, i * PIXELS_PER_BYTE + bit), ones++;
        if (ones % 2 == 0) white(row, i * PIXELS_PER_BYTE + 8);
    }
    return 1;
}

// ---- the poses, to the glasses' remote tracker ----

static int dial(int port) {
    int s = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(port)};
    inet_pton(AF_INET, HOST, &a.sin_addr);
    if (connect(s, (struct sockaddr *)&a, sizeof a) < 0) {
        close(s);
        return -1;
    }
    int one = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    return s;
}

/* What the glasses send on our control connection: read so it never backs up; device messages shown. */
static void *drain_thread(void *arg) {
    (void)arg;
    uint8_t head6[6], body[65536];
    int shown = 0;
    while (read_full(control, head6, 6) == 0) {
        uint32_t n = (uint32_t)head6[2] << 24 | (uint32_t)head6[3] << 16 | (uint32_t)head6[4] << 8 | head6[5];
        if (n > sizeof body || read_full(control, body, n) < 0) break;
        int type = head6[0] << 8 | head6[1];
        if (type == DEVICE_MESSAGE && shown++ < 10) {
            printf("from the glasses: device message, %u bytes:", n);
            for (uint32_t i = 0; i < n && i < 96; i++) printf(" %02x", body[i]);
            printf("\n");
        }
    }
    printf("the control connection for the poses closed\n");
    return NULL;
}

/*
 * One pose for the remote tracker: device message 0x2AF8, a 32-byte header (category, the
 * description's length at +16, the message's at +28; little endian), the description naming the
 * tracker, then PerceptionMsg {3: definition, 4: DevicePose {1: {1: position, 2: rotation},
 * 2: time ns on the IMU's clock}}. Type (field 2) 0 is a pose.
 */
static void send_pose(const float q[4], uint64_t ts) {
    if (control < 0) return;
    Buf rotation = {0}, transform = {0}, empty = {0}, pose = {0}, msg = {0}, guid = {0};
    pfloat(&rotation, 1, q[0]), pfloat(&rotation, 2, q[1]), pfloat(&rotation, 3, q[2]), pfloat(&rotation, 4, q[3]);
    pmessage(&transform, 1, &empty), pmessage(&transform, 2, &rotation);
    pmessage(&pose, 1, &transform), pvarint(&pose, 2, ts);
    pvarint(&guid, 1, GUID_HIGH), pvarint(&guid, 2, DEF_3DOF);
    pmessage(&msg, 1, &guid), pvarint(&msg, 3, DEF_3DOF), pmessage(&msg, 4, &pose);
    uint8_t out[6 + 32 + sizeof REMOTE + sizeof msg.b];
    size_t desc = sizeof REMOTE - 1, total = 32 + desc + (size_t)msg.n;
    out[0] = DEVICE_MESSAGE >> 8, out[1] = DEVICE_MESSAGE & 0xFF;
    uint32_t be = htonl((uint32_t)total);
    memcpy(out + 2, &be, 4);
    uint8_t *h = out + 6;
    memset(h, 0, 32);
    uint64_t category = PERCEPTION;
    uint32_t dl = (uint32_t)desc, ml = (uint32_t)msg.n;
    memcpy(h, &category, 8), memcpy(h + 16, &dl, 4), memcpy(h + 28, &ml, 4);
    memcpy(h + 32, REMOTE, desc);
    memcpy(h + 32 + desc, msg.b, (size_t)msg.n);
    if (send(control, out, 6 + total, MSG_NOSIGNAL) == (ssize_t)(6 + total)) poses_sent++;
    else poses_failed++;
}

// ---- drawing ----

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

static GLuint program(const char *vs, const char *fs) {
    GLuint p = glCreateProgram();
    glAttachShader(p, compile(GL_VERTEX_SHADER, vs));
    glAttachShader(p, compile(GL_FRAGMENT_SHADER, fs));
    glBindAttribLocation(p, 0, "corner");
    glLinkProgram(p);
    return p;
}

/* A panel's picture: a border, a grid, a big letter and lines of small text, for reading. */
static GLuint panel_texture(const char *letter) {
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, PANEL_W, PANEL_H);
    cairo_t *c = cairo_create(s);
    cairo_set_source_rgb(c, 0.10, 0.13, 0.20);
    cairo_paint(c);
    cairo_set_source_rgb(c, 0.25, 0.30, 0.42);
    cairo_set_line_width(c, 2);
    for (int x = 64; x < PANEL_W; x += 64) cairo_move_to(c, x, 0), cairo_line_to(c, x, PANEL_H);
    for (int y = 64; y < PANEL_H; y += 64) cairo_move_to(c, 0, y), cairo_line_to(c, PANEL_W, y);
    cairo_stroke(c);
    cairo_set_source_rgb(c, 0.95, 0.95, 0.95);
    cairo_set_line_width(c, 8);
    cairo_rectangle(c, 4, 4, PANEL_W - 8, PANEL_H - 8);
    cairo_stroke(c);
    cairo_select_font_face(c, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
    cairo_set_font_size(c, 150);
    cairo_move_to(c, 40, 170);
    cairo_show_text(c, letter);
    cairo_select_font_face(c, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
    for (int i = 0; i < 12; i++) {
        char line[128];
        cairo_set_font_size(c, i < 6 ? 26 : 20);
        snprintf(line, sizeof line, "%s%02d  The quick brown fox jumps over the lazy dog 0123456789", letter, i + 1);
        cairo_move_to(c, 40, 240 + i * 33);
        cairo_show_text(c, line);
    }
    cairo_surface_flush(s);
    GLuint t;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    // Cairo's ARGB32 is BGRA in memory; swizzled in the shader.
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, PANEL_W, PANEL_H, 0, GL_RGBA, GL_UNSIGNED_BYTE, cairo_image_surface_get_data(s));
    glGenerateMipmap(GL_TEXTURE_2D);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    cairo_destroy(c);
    cairo_surface_destroy(s);
    return t;
}

static void mat_mul(const float *a, const float *b, float *o) { // column-major 4x4: o = a b
    for (int c = 0; c < 4; c++)
        for (int r = 0; r < 4; r++) {
            float s = 0;
            for (int k = 0; k < 4; k++) s += a[k * 4 + r] * b[c * 4 + k];
            o[c * 4 + r] = s;
        }
}

/* q (x, y, z, w) as a column-major 4x4 rotation. */
static void quat_mat(const float q[4], float *m) {
    float x = q[0], y = q[1], z = q[2], w = q[3];
    float r[16] = {1 - 2 * (y * y + z * z), 2 * (x * y + z * w), 2 * (x * z - y * w), 0,
                   2 * (x * y - z * w), 1 - 2 * (x * x + z * z), 2 * (y * z + x * w), 0,
                   2 * (x * z + y * w), 2 * (y * z - x * w), 1 - 2 * (x * x + y * y), 0,
                   0, 0, 0, 1};
    memcpy(m, r, sizeof r);
}

/* Yaw about +y (left), then pitch about +x (up): head -> world. */
static void yaw_pitch(float yaw_deg, float pitch_deg, float q[4]) {
    float a = yaw_deg * (float)M_PI / 360, b = pitch_deg * (float)M_PI / 360;
    float cy = cosf(a), sy = sinf(a), cp = cosf(b), sp = sinf(b);
    q[0] = cy * sp, q[1] = sy * cp, q[2] = -sy * sp, q[3] = cy * cp;
}

int main(int argc, char **argv) {
    float tan_x = 0.3855f, plane_m = 1.6f, predict_ms = 20, distance = 1.6f, width_m = 0.5f, apart_deg = 22;
    const char *display = "XREAL";
    for (int i = 1; i + 1 < argc; i += 2) {
        if (!strcmp(argv[i], "--tan-x")) tan_x = strtof(argv[i + 1], NULL);
        else if (!strcmp(argv[i], "--display")) display = argv[i + 1];
        else if (!strcmp(argv[i], "--predict")) predict_ms = strtof(argv[i + 1], NULL);
        else if (!strcmp(argv[i], "--distance")) distance = plane_m = strtof(argv[i + 1], NULL);
        else if (!strcmp(argv[i], "--apart")) apart_deg = strtof(argv[i + 1], NULL);
        else {
            fprintf(stderr, "usage: lsrcard [--tan-x T] [--display NAME] [--predict MS] [--distance M] [--apart DEG]\n");
            return 2;
        }
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    const char *home = getenv("HOME");
    char bias_path[512];
    snprintf(bias_path, sizeof bias_path, "%s/.local/state/xreal-desk/gyro-bias-1s", home ? home : ".");
    FILE *bf = fopen(bias_path, "r");
    if (bf && fscanf(bf, "bias %f %f %f", &gyro_bias[0], &gyro_bias[1], &gyro_bias[2]) == 3)
        printf("gyro offset %.5f %.5f %.5f (%s)\n", gyro_bias[0], gyro_bias[1], gyro_bias[2], bias_path);
    if (bf) fclose(bf);
    control = dial(CONTROL_PORT);
    if (control < 0) fprintf(stderr, "no control connection: the glasses' tracker gets no poses\n");
    pthread_t t;
    if (control >= 0) pthread_create(&t, NULL, drain_thread, NULL);
    pthread_create(&t, NULL, imu_thread, NULL);
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        fprintf(stderr, "SDL: %s\n", SDL_GetError());
        return 1;
    }
    int n = 0;
    SDL_DisplayID *ids = SDL_GetDisplays(&n), id = 0;
    for (int i = 0; i < n; i++) {
        const char *name = SDL_GetDisplayName(ids[i]);
        if (!id && name && strcasestr(name, display)) id = ids[i];
    }
    SDL_free(ids);
    if (!id) {
        fprintf(stderr, "no display named like '%s'\n", display);
        return 1;
    }
    SDL_Rect b;
    SDL_GetDisplayBounds(id, &b);
    printf("display %s: %dx%d\n", SDL_GetDisplayName(id), b.w, b.h);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
    SDL_PropertiesID props = SDL_CreateProperties();
    SDL_SetStringProperty(props, SDL_PROP_WINDOW_CREATE_TITLE_STRING, "lsrcard");
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_X_NUMBER, SDL_WINDOWPOS_CENTERED_DISPLAY(id));
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_Y_NUMBER, SDL_WINDOWPOS_CENTERED_DISPLAY(id));
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, b.w);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, b.h);
    SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_OPENGL_BOOLEAN, true);
    SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_FULLSCREEN_BOOLEAN, true);
    SDL_Window *win = SDL_CreateWindowWithProperties(props);
    if (!win) {
        fprintf(stderr, "window: %s\n", SDL_GetError());
        return 1;
    }
    SDL_GLContext gl = SDL_GL_CreateContext(win);
    if (!gl) {
        fprintf(stderr, "GL: %s\n", SDL_GetError());
        return 1;
    }
    SDL_HideCursor();
    SDL_GL_SetSwapInterval(1);

    GLuint scene = program(
        "#version 300 es\n"
        "in vec2 corner; uniform mat4 mvp; out vec2 uv;\n"
        "void main() { uv = vec2(corner.x, 1.0 - corner.y); gl_Position = mvp * vec4(corner - 0.5, 0.0, 1.0); }\n",
        "#version 300 es\n"
        "precision mediump float; in vec2 uv; uniform sampler2D tex; out vec4 color;\n"
        "void main() { color = vec4(texture(tex, uv).bgr, 1.0); }\n");
    GLuint blit = program(
        "#version 300 es\n"
        "in vec2 corner; out vec2 uv;\n"
        "void main() { uv = corner; gl_Position = vec4(corner * 2.0 - 1.0, 0.0, 1.0); }\n",
        "#version 300 es\n"
        "precision mediump float; in vec2 uv; uniform sampler2D tex; out vec4 color;\n"
        "void main() { color = texture(tex, uv); }\n");
    static const float corners[] = {0, 0, 1, 0, 0, 1, 1, 1};
    GLuint vbo;
    glGenBuffers(1, &vbo);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof corners, corners, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, 0);
    GLuint panels[2] = {panel_texture("A"), panel_texture("B")};
    GLuint record_tex;
    glGenTextures(1, &record_tex);
    glBindTexture(GL_TEXTURE_2D, record_tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, EYE_W, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);

    int w, h;
    SDL_GetWindowSizeInPixels(win, &w, &h);
    int eyes = w >= 2 * EYE_W ? 2 : 1, eye_w = w / eyes;
    if (eyes == 1) printf("the window is %dx%d: one picture for both eyes (buffer mode 0)\n", w, h);
    float tan_y = tan_x * (float)h / (float)eye_w;
    float yaw = 0, pitch = 0;
    int record_on = 1, plane_on = 1;
    uint64_t frame = 0, stats_at = now_ns(), frames = 0;
    uint8_t row[EYE_W * 4], bytes[300];
    int last_size = 0;
    printf("drawing: %d eye(s) of %dx%d, tan %.4f x %.4f, the displays %.1f m ahead, %.0f degrees apart\n", eyes, eye_w, h, tan_x, tan_y, distance, apart_deg);

    for (int running = 1; running;) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_EVENT_QUIT) running = 0;
            if (e.type != SDL_EVENT_KEY_DOWN) continue;
            switch (e.key.key) {
            case SDLK_ESCAPE: case SDLK_Q: running = 0; break;
            case SDLK_LEFT: yaw += 5; break;
            case SDLK_RIGHT: yaw -= 5; break;
            case SDLK_UP: pitch += 5; break;
            case SDLK_DOWN: pitch -= 5; break;
            case SDLK_0: yaw = pitch = 0; break;
            case SDLK_N: record_on = !record_on; printf("record %s\n", record_on ? "on" : "off"); break;
            case SDLK_G: feeding = !feeding; printf("%s\n", feeding ? "the glasses' tracker fed and named: the room should hold still" : "the glasses' tracker not named: the picture should stay on the head"); break;
            case SDLK_P: plane_on = !plane_on; printf("plane %s\n", plane_on ? "on" : "off"); break;
            }
            if (e.key.key == SDLK_LEFT || e.key.key == SDLK_RIGHT || e.key.key == SDLK_UP || e.key.key == SDLK_DOWN || e.key.key == SDLK_0)
                printf("drawn pose: yaw %+.0f pitch %+.0f\n", yaw, pitch);
        }
        // The newest head pose, turned by the arrow keys' offset.
        float hq[4], o[4], q[4];
        pthread_mutex_lock(&head_lock);
        memcpy(hq, head_q, sizeof hq);
        pthread_mutex_unlock(&head_lock);
        yaw_pitch(yaw, pitch, o);
        q[0] = hq[3] * o[0] + hq[0] * o[3] + hq[1] * o[2] - hq[2] * o[1];
        q[1] = hq[3] * o[1] - hq[0] * o[2] + hq[1] * o[3] + hq[2] * o[0];
        q[2] = hq[3] * o[2] + hq[0] * o[1] - hq[1] * o[0] + hq[2] * o[3];
        q[3] = hq[3] * o[3] - hq[0] * o[0] - hq[1] * o[1] - hq[2] * o[2];
        if (!feeding) memcpy(q, o, sizeof q); // not fed: drawn from straight ahead, as a head-locked test
        // The view: the inverse of head -> world.
        float qi[4] = {-q[0], -q[1], -q[2], q[3]}, view[16], proj[16] = {0}, pv[16];
        quat_mat(qi, view);
        float near = 0.05f, far = 100;
        proj[0] = 1 / tan_x, proj[5] = 1 / tan_y, proj[10] = -(far + near) / (far - near), proj[11] = -1, proj[14] = -2 * far * near / (far - near);
        mat_mul(proj, view, pv);

        int have_record = 0;
        if (record_on && clock_known) {
            uint64_t pose_ns = now_ns() - (uint64_t)clock_offset + (uint64_t)(predict_ms * 1e6f);
            int size = payload(q, tan_x, tan_y, plane_on ? plane_m : 0, pose_ns, ++frame, eyes, feeding, bytes);
            have_record = encode(bytes, size, eye_w, row);
            if (size != last_size) printf("record: %d bytes%s\n", size, have_record ? "" : ", too long for the row"), last_size = size;
        }
        glViewport(0, 0, w, h);
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        for (int eye = 0; eye < eyes; eye++) {
            glViewport(eye * eye_w, 0, eye_w, h);
            glUseProgram(scene);
            for (int i = 0; i < 2; i++) {
                // Panel i, facing the viewer, [apart_deg] / 2 left or right of straight ahead.
                float a = (i ? -1 : 1) * apart_deg / 2 * (float)M_PI / 180, ca = cosf(a), sa = sinf(a);
                float height_m = width_m * PANEL_H / PANEL_W;
                float model[16] = {width_m * ca, 0, -width_m * sa, 0, 0, height_m, 0, 0, sa, 0, ca, 0,
                                   -distance * sa, 0, -distance * ca, 1};
                float mvp[16];
                mat_mul(pv, model, mvp);
                glUniformMatrix4fv(glGetUniformLocation(scene, "mvp"), 1, GL_FALSE, mvp);
                glBindTexture(GL_TEXTURE_2D, panels[i]);
                glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
            }
            if (have_record) {
                // The record's rows: one texel per pixel, at the top of this eye's half.
                glViewport(eye * eye_w, h - RECORD_ROWS, eye_w, RECORD_ROWS);
                glUseProgram(blit);
                glBindTexture(GL_TEXTURE_2D, record_tex);
                glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, eye_w < EYE_W ? eye_w : EYE_W, 1, GL_RGBA, GL_UNSIGNED_BYTE, row);
                glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
            }
        }
        SDL_GL_SwapWindow(win);
        frames++;
        uint64_t now = now_ns();
        if (now - stats_at >= 5000000000ull) {
            printf("%.1f fps, record %s, clock %s, %lu poses sent (%lu failed)\n", frames * 1e9 / (double)(now - stats_at),
                   have_record ? "drawn" : "not drawn", clock_known ? "known" : "not yet", poses_sent, poses_failed);
            poses_sent = poses_failed = 0;
            frames = 0, stats_at = now;
        }
    }
    SDL_GL_DestroyContext(gl);
    SDL_DestroyWindow(win);
    SDL_Quit();
    return 0;
}
