// Host render: the record in each frame, and the poses to the glasses' remote tracker. The formats
// were checked against the glasses on the 1S by tools/linux/lsr/lsrcard.c, which this follows.
#define _GNU_SOURCE
#include "hostrender.h"

#include <GLES3/gl3.h>
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define HOST "169.254.2.1"
#define CONTROL_PORT 52999
#define DEVICE_MESSAGE 0x2AF8
#define PERCEPTION 0x10 // the device message's category for the perception plugins
#define REMOTE "nr_perception_head_tracking_remote"
#define DEF_3DOF 1 // the remote tracker's 3DoF consumer: poses in ns on the IMU's clock
#define GUID_HIGH 0x5844455300000001ull // any; its low part (field 5) is the definition
#define MAX_W 3840
#define RECORD_ROWS 2
#define PIXELS_PER_BYTE 9
#define FRAMING 4
#define MAGIC 0x5AF48B7Bu
#define MAGIC_LOW 0xB2DCF8E6u
#define WARP_PLANE 2
// The warp's plane, m ahead. XREAL's SDK sends 100 km: the warp turns the picture and nothing else.
// At 1.6 m (as lsrcard sent it) the glasses also shift each eye's half for a plane that near, which a
// picture drawn once from between the eyes doesn't match: screens folded toward the wearer as the
// head moved. Found by xreal-spaces, the desk's Mac port (2026-12-01), where 100 km "fixed it a lot".
#define PLANE_FAR 100000.0f
#define PLANE_NEAR 1.6f
#define FED_NS 100000000ull

static float plane_m = PLANE_FAR;

static uint64_t now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

// ---- protobuf, as much as the two messages need ----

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

static void rotation(Buf *o, const float q[4]) {
    pfloat(o, 1, q[0]), pfloat(o, 2, q[1]), pfloat(o, 3, q[2]), pfloat(o, 4, q[3]);
}

// ---- the poses ----

static pthread_mutex_t link_lock = PTHREAD_MUTEX_INITIALIZER;
static int link_fd = -1;
static atomic_ulong sent, failed;
static atomic_ullong last_sent;

static int dial(void) {
    int s = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(CONTROL_PORT)};
    inet_pton(AF_INET, HOST, &a.sin_addr);
    struct timeval tv = {3, 0};
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv); // connect
    if (connect(s, (struct sockaddr *)&a, sizeof a) < 0) {
        close(s);
        return -1;
    }
    int one = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    return s;
}

static int read_full(int s, uint8_t *buf, size_t n) {
    for (size_t got = 0; got < n;) {
        ssize_t r = read(s, buf + got, n - got);
        if (r <= 0) return -1;
        got += (size_t)r;
    }
    return 0;
}

/** Holds the connection; reads what the glasses send on it (a pose request now and then), so it
 * never backs up. A failed send shuts it, which ends the read here, and it's dialled again. */
static void *link_thread(void *arg) {
    (void)arg;
    static uint8_t body[65536];
    for (int said = 0;;) {
        int s = dial();
        if (s < 0) {
            if (!said++) printf("host render: no control connection for the poses yet\n");
            sleep(1);
            continue;
        }
        pthread_mutex_lock(&link_lock);
        link_fd = s;
        pthread_mutex_unlock(&link_lock);
        printf("host render: streaming the head's poses to the glasses\n");
        said = 0;
        uint8_t h[6];
        while (read_full(s, h, 6) == 0) {
            uint32_t n = (uint32_t)h[2] << 24 | (uint32_t)h[3] << 16 | (uint32_t)h[4] << 8 | h[5];
            if (n > sizeof body || read_full(s, body, n) < 0) break;
        }
        pthread_mutex_lock(&link_lock);
        link_fd = -1;
        pthread_mutex_unlock(&link_lock);
        close(s);
        printf("host render: the poses' connection closed; dialling again\n");
        sleep(1);
    }
    return NULL;
}

void hr_start(void) {
    pthread_t t;
    pthread_create(&t, NULL, link_thread, NULL);
    pthread_detach(t);
}

/*
 * Device message 0x2AF8: a 32-byte header (category, the description's length at +16, the
 * message's at +28; little endian), the description naming the tracker, then PerceptionMsg
 * {1: GUID, 3: definition, 4: DevicePose {1: {1: position, 2: rotation}, 2: time}}; type (field 2)
 * 0 is a pose.
 */
void hr_pose(const float q[4], uint64_t ts) {
    Buf rot = {0}, transform = {0}, empty = {0}, pose = {0}, msg = {0}, guid = {0};
    rotation(&rot, q);
    pmessage(&transform, 1, &empty), pmessage(&transform, 2, &rot);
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
    int ok = 0;
    pthread_mutex_lock(&link_lock);
    if (link_fd >= 0) {
        ssize_t n = send(link_fd, out, 6 + total, MSG_DONTWAIT | MSG_NOSIGNAL);
        ok = n == (ssize_t)(6 + total);
        // Nothing sent for a full buffer leaves the stream whole; part of one, or an error, doesn't.
        if (!ok && (n >= 0 || (errno != EAGAIN && errno != EWOULDBLOCK))) shutdown(link_fd, SHUT_RDWR);
    }
    pthread_mutex_unlock(&link_lock);
    if (ok) {
        sent++;
        last_sent = now_ns();
    } else {
        failed++;
    }
}

int hr_fed(void) {
    uint64_t t = last_sent;
    return t && now_ns() - t < FED_NS;
}

void hr_stats(unsigned long *s, unsigned long *f) {
    *s = atomic_exchange(&sent, 0);
    *f = atomic_exchange(&failed, 0);
}

float hr_plane_toggle(void) {
    plane_m = plane_m == PLANE_FAR ? PLANE_NEAR : PLANE_FAR;
    return plane_m;
}

// ---- the record: protobuf, then a pixel code ----

/*
 * FrameEmbeddedInfo for one picture for both eyes (buffer mode 0): the pose [q] from the head's
 * centre, the half-angle tangents, signed (left < 0 < right, bottom < 0 < top: the glasses build a
 * frustum from them) for the whole picture, as the glasses skip the record's rows themselves.
 */
static int payload(const float q[4], float tan_x, float tan_y, uint64_t pose_ns, uint64_t frame, int named, uint8_t *out) {
    Buf rot = {0}, pose = {0}, empty = {0}, fov = {0}, point = {0}, normal = {0}, eye = {0}, body = {0};
    rotation(&rot, q);
    pmessage(&pose, 1, &empty), pmessage(&pose, 2, &rot);
    pfloat(&fov, 1, -tan_x), pfloat(&fov, 2, tan_x), pfloat(&fov, 3, tan_y), pfloat(&fov, 4, -tan_y);
    pfloat(&point, 3, -plane_m);
    pfloat(&normal, 3, 1.0f);
    pvarint(&body, 3, WARP_PLANE), pvarint(&body, 7, pose_ns);
    // The GUID: the glasses hand it to the remote tracker, whose low part picks its consumer.
    if (named) pvarint(&body, 4, GUID_HIGH), pvarint(&body, 5, DEF_3DOF);
    pmessage(&eye, 2, &pose), pmessage(&eye, 3, &fov), pmessage(&eye, 4, &point), pmessage(&eye, 5, &normal);
    pmessage(&body, 8, &eye);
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
    uint8_t framed[MAX_W / PIXELS_PER_BYTE];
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

static GLuint prog, vao, vbo, tex;
static int tex_w;
static uint64_t frames;

static GLuint compile(GLenum type, const char *src) {
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, NULL);
    glCompileShader(s);
    GLint ok;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[1024];
        glGetShaderInfoLog(s, sizeof log, NULL, log);
        fprintf(stderr, "host render shader: %s\n", log);
    }
    return s;
}

void hr_init(void) {
    prog = glCreateProgram();
    glAttachShader(prog, compile(GL_VERTEX_SHADER,
                                 "#version 300 es\n"
                                 "layout(location = 0) in vec2 corner; out vec2 uv;\n"
                                 "void main() { uv = corner; gl_Position = vec4(corner * 2.0 - 1.0, 0.0, 1.0); }\n"));
    glAttachShader(prog, compile(GL_FRAGMENT_SHADER,
                                 "#version 300 es\n"
                                 "precision mediump float; in vec2 uv; uniform sampler2D tex; out vec4 color;\n"
                                 "void main() { color = texture(tex, uv); }\n"));
    glLinkProgram(prog);
    static const float corners[] = {0, 0, 1, 0, 0, 1, 1, 1};
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glGenBuffers(1, &vbo);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof corners, corners, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, 0);
    glEnableVertexAttribArray(0);
    glBindVertexArray(0);
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}

void hr_draw_record(const float q[4], float tan_x, float tan_y, uint64_t pose_ns, int named, int w, int h) {
    static uint8_t row[MAX_W * 4], bytes[MAX_W / PIXELS_PER_BYTE];
    static int last_size;
    int width = w < MAX_W ? w : MAX_W;
    int size = payload(q, tan_x, tan_y, pose_ns, ++frames, named, bytes);
    if (!encode(bytes, size, width, row)) {
        if (size != last_size) fprintf(stderr, "host render: a %d-byte record doesn't fit a %d-pixel row\n", size, width);
        last_size = size;
        return;
    }
    // One texel per pixel, over the top two rows.
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, tex);
    if (width != tex_w) {
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, row);
        tex_w = width;
    } else {
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, 1, GL_RGBA, GL_UNSIGNED_BYTE, row);
    }
    glDisable(GL_BLEND);
    glViewport(0, h - RECORD_ROWS, width, RECORD_ROWS);
    glUseProgram(prog);
    glBindVertexArray(vao);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glBindVertexArray(0);
    glViewport(0, 0, w, h);
}
