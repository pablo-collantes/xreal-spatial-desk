// The glasses' control channel, the little of it xdesk needs. Wire format as in tools/linux/xreal.py:
// command u16 BE | length u32 BE | transaction id u32 BE (top bit set) | body, and the reply carries
// the same command and id; its body is `22 <len> <fields>`, field 1 the status, field 2 the value.
// Only these commands are sent: the size, distance and diagonal getters and the size and distance
// setters, all known and used by xreal.py and the Android app.
#define _GNU_SOURCE
#include "glasses.h"

#include <arpa/inet.h>
#include <math.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define HOST "169.254.2.1"
#define CONTROL_PORT 52999
#define GET_SCREEN_SIZE 0x289D
#define SET_SCREEN_SIZE 0x289E
#define GET_DISTANCE 0x28A0
#define SET_DISTANCE 0x28A1
#define GET_DIAGONAL_RANGE 0x28B8
#define GET_DIAGONAL 0x28B9
#define UNSUPPORTED 0xFFDE
#define POLL_S 2

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t wake = PTHREAD_COND_INITIALIZER;
static GlassesState state;
static float want_size = -1, want_distance = -1;
static uint32_t txid;
static int picture_w = 1920, picture_h = 1080;

static int dial(void) {
    int s = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(CONTROL_PORT)};
    inet_pton(AF_INET, HOST, &a.sin_addr);
    struct timeval tv = {3, 0};
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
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

static uint32_t varint(const uint8_t *p, int n, int *i) {
    uint32_t v = 0;
    for (int shift = 0; *i < n && shift < 32; shift += 7) {
        uint8_t b = p[(*i)++];
        v |= (uint32_t)(b & 0x7F) << shift;
        if (!(b & 0x80)) break;
    }
    return v;
}

typedef struct {
    int status;   // field 1, 0 when absent
    float value;  // field 2 as a float (fixed32), or the varint converted
    int has_value;
    float extra;  // field 3, a float (the range's top)
} Reply;

/** Sends [command] with [body], waits for its reply. 0, or -1 if the channel failed. */
static int transact(int s, int command, const uint8_t *body, int n, Reply *out) {
    uint8_t msg[64];
    txid = (txid + 1) & 0x7FFFFFFF;
    uint32_t len = (uint32_t)n + 4, id = txid | 0x80000000u;
    msg[0] = (uint8_t)(command >> 8), msg[1] = (uint8_t)command;
    msg[2] = (uint8_t)(len >> 24), msg[3] = (uint8_t)(len >> 16), msg[4] = (uint8_t)(len >> 8), msg[5] = (uint8_t)len;
    msg[6] = (uint8_t)(id >> 24), msg[7] = (uint8_t)(id >> 16), msg[8] = (uint8_t)(id >> 8), msg[9] = (uint8_t)id;
    memcpy(msg + 10, body, (size_t)n);
    if (write(s, msg, (size_t)(10 + n)) != 10 + n) return -1;
    uint8_t rest[4096];
    for (int tries = 0; tries < 32; tries++) {
        uint8_t h[6];
        if (read_full(s, h, 6) < 0) return -1;
        int magic = h[0] << 8 | h[1];
        uint32_t rn = (uint32_t)h[2] << 24 | h[3] << 16 | h[4] << 8 | h[5];
        if (rn > sizeof rest || read_full(s, rest, rn) < 0) return -1;
        if (magic == UNSUPPORTED && rn >= 2 && (rest[0] << 8 | rest[1]) == command) return -1;
        if (magic != command || rn < 4 || (((uint32_t)rest[0] << 24 | rest[1] << 16 | rest[2] << 8 | rest[3]) & 0x7FFFFFFF) != txid) continue;
        memset(out, 0, sizeof *out);
        const uint8_t *p = rest + 4;
        int pn = (int)rn - 4, i = 0;
        if (pn < 2 || p[0] != 0x22) return 0;
        i = 1;
        int end = (int)varint(p, pn, &i) + i;
        if (end > pn) end = pn;
        while (i < end) {
            uint32_t tag = varint(p, end, &i);
            int field = (int)(tag >> 3), kind = (int)(tag & 7);
            float f = 0;
            if (kind == 0) {
                f = (float)varint(p, end, &i);
            } else if (kind == 5 && i + 4 <= end) {
                memcpy(&f, p + i, 4);
                i += 4;
            } else if (kind == 2) {
                i += (int)varint(p, end, &i);
                continue;
            } else if (kind == 1) {
                i += 8;
                continue;
            } else {
                break;
            }
            if (field == 1) out->status = (int)f;
            if (field == 2) out->value = f, out->has_value = 1;
            if (field == 3) out->extra = f;
        }
        return 0;
    }
    return -1;
}

static int get(int s, int command, Reply *r) {
    static const uint8_t GET[] = {0x18, 0x00};
    return transact(s, command, GET, sizeof GET, r);
}

/** A float setter; the status in [status]. */
static int set_float(int s, int command, float v, int *status) {
    uint8_t body[7] = {0x1A, 0x05, 0x0D};
    memcpy(body + 3, &v, 4);
    Reply r;
    if (transact(s, command, body, sizeof body, &r) < 0) return -1;
    *status = r.status;
    return 0;
}

static void *thread(void *arg) {
    (void)arg;
    txid = (uint32_t)time(NULL) & 0xFFFF;
    for (;;) {
        pthread_mutex_lock(&lock);
        float size = want_size, distance = want_distance;
        want_size = -1, want_distance = -1;
        pthread_mutex_unlock(&lock);
        char error[96] = "";
        int s = dial();
        if (s < 0) {
            snprintf(error, sizeof error, "no control channel");
        } else {
            int status;
            // Distance before size: on the 1S a new distance keeps the inches and moves the size factor.
            if (distance > 0 && set_float(s, SET_DISTANCE, distance, &status) == 0 && status)
                snprintf(error, sizeof error, "the glasses refused distance %.1f m (status %d)", distance, status);
            if (size > 0 && set_float(s, SET_SCREEN_SIZE, size, &status) == 0 && status)
                snprintf(error, sizeof error, "the glasses refused size %.2f (status %d)", size, status);
            Reply rs, rd, rg, rr;
            if (get(s, GET_SCREEN_SIZE, &rs) == 0 && get(s, GET_DISTANCE, &rd) == 0 && get(s, GET_DIAGONAL, &rg) == 0 &&
                get(s, GET_DIAGONAL_RANGE, &rr) == 0 && rs.value > 0 && rd.value > 0 && rg.value > 0) {
                GlassesState g = {.known = 1, .size = rs.value, .distance = rd.value, .diagonal = rg.value};
                float per = rg.value / rs.value; // inches per unit of the factor, here
                g.size_min = rr.value / per, g.size_max = rr.extra / per;
                // The width is w/hypot(w, h) of the diagonal: 16:9 on the One, 16:10 on the 1S.
                g.tan_x = g.diagonal * 0.0254f / 2 / g.distance * (float)picture_w / hypotf((float)picture_w, (float)picture_h);
                g.degrees = 2 * atanf(g.tan_x) * 57.29578f;
                memcpy(g.error, error, sizeof error);
                pthread_mutex_lock(&lock);
                state = g;
                pthread_mutex_unlock(&lock);
                error[0] = 0;
            } else if (!error[0]) {
                snprintf(error, sizeof error, "the glasses gave no size");
            }
            close(s);
        }
        pthread_mutex_lock(&lock);
        if (error[0]) memcpy(state.error, error, sizeof error);
        // Until the next poll, or sooner if a change is asked for.
        if (want_size < 0 && want_distance < 0) {
            struct timespec until;
            clock_gettime(CLOCK_REALTIME, &until);
            until.tv_sec += POLL_S;
            pthread_cond_timedwait(&wake, &lock, &until);
        }
        pthread_mutex_unlock(&lock);
    }
    return NULL;
}

void glasses_picture(int width, int height) {
    if (width > 0 && height > 0) picture_w = width, picture_h = height;
}

void glasses_start(void) {
    pthread_t t;
    pthread_create(&t, NULL, thread, NULL);
    pthread_detach(t);
}

void glasses_state(GlassesState *out) {
    pthread_mutex_lock(&lock);
    *out = state;
    pthread_mutex_unlock(&lock);
}

void glasses_set_size(float factor) {
    pthread_mutex_lock(&lock);
    want_size = factor;
    pthread_cond_signal(&wake);
    pthread_mutex_unlock(&lock);
}

void glasses_set_distance(float metres) {
    pthread_mutex_lock(&lock);
    want_distance = fminf(GLASSES_MAX_DISTANCE, fmaxf(GLASSES_MIN_DISTANCE, metres));
    pthread_cond_signal(&wake);
    pthread_mutex_unlock(&lock);
}
