// xdesk: a head-tracked desk on the XREAL One or 1S, rendered on Linux.
//
// The glasses sit in Follow mode and show whatever arrives, head-locked; this program turns the
// head with the picture instead. It tracks the head from the glasses' IMU (TCP 52998, 1000 Hz,
// the same filter as the Android app's HeadTracker; the yaw held by the magnetometer, mag.c), learns
// when the glasses take each frame from their frame clock (TCP 52996, one message per incoming DP
// frame, on the IMU's clock), and draws a world-locked space of monitors and windows mirrored from
// Hyprland, on black: the glasses light no black pixel, so the items alone are seen, in the room (the
// command grid shows an angle grid). The space itself (what's in it, the mouse that arranges it, the
// glasses' picture size) is app.c.
//
// Two pacings, the command pacing to switch (Alt+Shift+V):
//   vsync: swap every vblank; the pose is predicted [predict] ms past the moment of drawing.
//   late:  wait until [margin] ms before the glasses' next frame, read the pose then, predicted
//          [predict] ms past that frame's start. Less time between the IMU and the photons.
// Tune [predict] by eye (predict+ and predict-, Alt+Shift+[ and ]) until the grid stays put while
// the head turns: the value that holds still is the real motion-to-photon time.
//
// Commands, one per line, from any window through the FIFO $XDG_RUNTIME_DIR/xdesk.cmd: recenter,
// calibrate (the glasses lying still on the desk), pacing, headlock (tracking off: a head-locked
// test), predict+, predict- (1 ms; the stabilizer's tau while it's on), catch+, catch- (its catch-up,
// a degree), relearn (the head's axes), grid, lens, lens+, lens-, plane, 6dof, stab-on, stab-off, quit, and the space's:
// arrange, add-window, close (the window or virtual monitor the cursor is on, display and all),
// brightness- and brightness+ (of what the cursor is on), filter (how windows are sampled: trilinear,
// sharp, sharp+),
// add-monitor, zoom-reset, toast <text>. Hyprland sends them from the keys the user chose (keys.c:
// xdesk writes them out, desk.py binds them); in xdesk's own window, which has the keyboard while
// arranging, the same keys work too, and Ctrl+Q quits, - and = move the late pacing's margin by
// 0.5 ms. Stats go to stdout every 2 s; each change is shown in view for 3 s.
//
// With the glasses' stabilizer on (desk.py --stabilizer, or stab-on), the X1 eases its picture
// toward the head by itself; xdesk then draws from that eased pose (see STAB) and [ ] tune its
// time constant instead of the prediction; catch+ and catch- how much faster it goes when far behind.
//
// With --host-render 1 (desk.py --lsr) the glasses hold the picture still themselves (hostrender.h):
// each frame carries the pose it was drawn from, xdesk streams every IMU sample's pose to the
// glasses, and the X1 turns each strip of the frame to the head as it lights up. The picture then
// spans the displays' own angle (desk.py passes it from the factory calibration), at 60 Hz with
// vsync pacing; the prediction only moves the picture's edges, and the stabilizer isn't used. The
// record puts the warp's plane far away, as XREAL's SDK does, so the X1 only turns the picture; the
// command plane (Alt+Shift+D) switches to the 1.6 m the desk sent before 2026-12-04, to compare.
//
// With --lens (desk.py passes the factory grid), every frame can be drawn a margin bigger into a
// texture and bent the opposite way to the glasses' optics on its way to the window (lens.h): commands
// lens (on and off; off from the start unless --lens-on 1: never checked in the glasses; the Mac port's
// fix for the same sway was the warp plane above, with no lens pass of its own), lens+ and lens- (its
// strength, a quarter at a time: 1 as measured, below 0 the other way round).
//
// Build: tools/linux/desk/build.sh. Run through desk.py, which puts the glasses in the right mode.
#define _GNU_SOURCE
#include <SDL3/SDL.h>
#include "app.h"
#include "glasses.h"
#include "hostrender.h"
#include "lens.h"
#include "mag.h"
#include <arpa/inet.h>
#include <errno.h>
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
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define HOST "169.254.2.1"
#define SENSOR_PORT 52998
#define FRAME_PORT 52996
#define SENSOR_MAGIC 0x2836
#define SENSOR_MAGIC_ALT 0x2736
#define FRAME_MAGIC 0x2731
#define IMU_REPORT 0x0B
#define MAG_REPORT 0x04

// HeadTracker's constants, unchanged.
#define STILL_RATE 0.08f
#define STILL_SAMPLES 500
#define LOOK_RATE 0.25f
#define LOOK_ANGLE 0.3f
#define LOOK_QUIET_SAMPLES 400
#define LOOK_TIMEOUT_NS 12000000000ll
#define CALM_RATE 0.05f
#define TABLE_RATE 0.03f
#define TABLE_SHAKE 0.3f
#define TABLE_SAMPLES 4000
#define PICK_UP_RATE 0.6f
#define GRAVITY 9.81f
#define GRAVITY_TOLERANCE 0.8f
#define GRAVITY_GAIN 0.4f

// Not HeadTracker's. The gyro's offset is only ever learned from things that can't be the head
// turning: lying on the desk, or a recenter. (HeadTracker also learned it whenever the head was
// calm, which takes a slow turn, such as following a picture that drifts, for the offset: the
// drift then feeds itself.)
#define AUTO_SPREAD 2.0f        // set down: the gyro's spread at most this times the desk calibration's
#define AUTO_SHIFT 0.02f        // and its mean within this of the offset in use (rad/s)
#define LEARN_MIN_NS 30000000000ull // a recenter learns only after this long
#define LEARN_MAX_YAW 0.35f     // and when the world moved less than this (rad): more is on purpose
#define LEARN_MAX_RATE 0.035f   // or faster than this (rad/s)
#define LEARN_HALF_S 60.0f      // trust in a recenter: secs / (secs + this)

static uint64_t now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

static void sleep_until(uint64_t t) {
    struct timespec ts = {(time_t)(t / 1000000000ull), (long)(t % 1000000000ull)};
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL) == EINTR) {}
}

static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t le64(const uint8_t *p) { return le32(p) | (uint64_t)le32(p + 4) << 32; }
static float lef(const uint8_t *p) {
    uint32_t u = le32(p);
    float f;
    memcpy(&f, &u, 4);
    return f;
}

/** A stream from the glasses. Reads time out after 3 s: when the glasses go (asleep, unplugged) the
 * link vanishes without a reset, and a read with no timeout would wait for it forever. */
static int dial(int port) {
    int s = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(port)};
    inet_pton(AF_INET, HOST, &a.sin_addr);
    struct timeval tv = {3, 0};
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv); // connect too
    if (connect(s, (struct sockaddr *)&a, sizeof a) < 0) {
        close(s);
        return -1;
    }
    int one = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    return s;
}

static int read_full(int s, void *buf, size_t n) {
    size_t got = 0;
    while (got < n) {
        ssize_t r = read(s, (char *)buf + got, n - got);
        if (r <= 0) return -1;
        got += (size_t)r;
    }
    return 0;
}

/** One message: magic u16 BE | length u32 BE | body. Returns the length, or -1. */
static int read_message(int s, uint8_t *body, int cap, int *magic) {
    uint8_t h[6];
    if (read_full(s, h, 6) < 0) return -1;
    *magic = h[0] << 8 | h[1];
    uint32_t n = (uint32_t)h[2] << 24 | h[3] << 16 | h[4] << 8 | h[5];
    if (n > (uint32_t)cap) return -1;
    if (read_full(s, body, n) < 0) return -1;
    return (int)n;
}

// ---- vectors and quaternions (w, x, y, z), as in HeadTracker ----

typedef struct { float w, x, y, z; } quat;

static float dot3(const float *a, const float *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
static float len3(const float *a) { return sqrtf(dot3(a, a)); }
static void norm3(float *a) {
    float n = len3(a);
    if (n > 1e-9f) a[0] /= n, a[1] /= n, a[2] /= n;
}
static void cross3(const float *a, const float *b, float *o) {
    float x = a[1] * b[2] - a[2] * b[1], y = a[2] * b[0] - a[0] * b[2], z = a[0] * b[1] - a[1] * b[0];
    o[0] = x, o[1] = y, o[2] = z;
}

static quat qmul(quat a, quat b) {
    return (quat){
        a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z,
        a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
        a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
        a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
    };
}
static quat qnorm(quat q) {
    float n = sqrtf(q.w * q.w + q.x * q.x + q.y * q.y + q.z * q.z);
    return (quat){q.w / n, q.x / n, q.y / n, q.z / n};
}
/** Row-major rotation matrix of a unit quaternion. */
static void qmat(quat q, float *m) {
    float w = q.w, x = q.x, y = q.y, z = q.z;
    m[0] = 1 - 2 * (y * y + z * z), m[1] = 2 * (x * y - w * z), m[2] = 2 * (x * z + w * y);
    m[3] = 2 * (x * y + w * z), m[4] = 1 - 2 * (x * x + z * z), m[5] = 2 * (y * z - w * x);
    m[6] = 2 * (x * z - w * y), m[7] = 2 * (y * z + w * x), m[8] = 1 - 2 * (x * x + y * y);
}
/** Unit quaternion of a row-major rotation matrix. */
static quat matq(const float *m) {
    float t = m[0] + m[4] + m[8], s;
    quat q;
    if (t > 0) {
        s = sqrtf(t + 1) * 2;
        q = (quat){s / 4, (m[7] - m[5]) / s, (m[2] - m[6]) / s, (m[3] - m[1]) / s};
    } else if (m[0] > m[4] && m[0] > m[8]) {
        s = sqrtf(1 + m[0] - m[4] - m[8]) * 2;
        q = (quat){(m[7] - m[5]) / s, s / 4, (m[1] + m[3]) / s, (m[2] + m[6]) / s};
    } else if (m[4] > m[8]) {
        s = sqrtf(1 + m[4] - m[0] - m[8]) * 2;
        q = (quat){(m[2] - m[6]) / s, (m[1] + m[3]) / s, s / 4, (m[5] + m[7]) / s};
    } else {
        s = sqrtf(1 + m[8] - m[0] - m[4]) * 2;
        q = (quat){(m[3] - m[1]) / s, (m[2] + m[6]) / s, (m[5] + m[7]) / s, s / 4};
    }
    return qnorm(q);
}

// ---- head tracking: HeadTracker's phases, without the table calibration ----

enum { CONNECTING, HOLD_STILL, LOOK_UP, READY, TABLE, PICK_UP };
static const char *PHASES[] = {"connecting", "hold still", "look up once", "tracking", "lying still on the desk", "calibrated: put them on"};

static atomic_int phase = CONNECTING;
static atomic_int recenter_wanted, relearn_wanted, table_wanted;
// STAB: the glasses' stabilizer is on (Follow mode). It eases its picture toward the head, on the
// glasses, with no delay to speak of; xdesk then draws from the same eased pose, so the X1 covers
// the fast motion and xdesk only the slow. Off: the glasses glue the picture to the face and xdesk
// covers everything. The X1's ease (q_tracking_filter, tools/linux/nraxr/FINDINGS.md §6) goes per
// axis at a rate k_base·e + k_square·e·|e|: faster the further behind it is. So does xdesk's:
// tau_ms is the time constant when close (1/k_base), catch_deg how far behind it goes twice as
// fast (k_base/k_square), 0 for a plain ease; both tuned by eye until the room holds still.
static atomic_int stab_on, tau_ms = 150, catch_deg = 5;
static int host_render; // the glasses hold the picture (hostrender.h)

/** The stabilizer's ease over [dt] s from [s] toward [target], per axis of [s] (see STAB). */
static quat stab_step(quat s, quat target, float dt) {
    quat d = qmul((quat){s.w, -s.x, -s.y, -s.z}, target); // target = s * d
    if (d.w < 0) d = (quat){-d.w, -d.x, -d.y, -d.z};
    float sn = sqrtf(d.x * d.x + d.y * d.y + d.z * d.z);
    if (sn < 1e-9f) return s;
    float angle = 2 * atan2f(sn, d.w), e[3] = {d.x / sn * angle, d.y / sn * angle, d.z / sn * angle};
    float base = dt * 1000.0f / (float)tau_ms, far = (float)catch_deg / 57.29578f, step[3];
    for (int i = 0; i < 3; i++) step[i] = e[i] * (1 - expf(-base * (1 + (far > 0 ? fabsf(e[i]) / far : 0))));
    float a = sqrtf(step[0] * step[0] + step[1] * step[1] + step[2] * step[2]);
    if (a < 1e-12f) return s;
    float k = sinf(a / 2) / a;
    return qnorm(qmul(s, (quat){cosf(a / 2), step[0] * k, step[1] * k, step[2] * k}));
}
static atomic_llong clock_offset; // host monotonic minus glasses clock, the smallest seen lately
static atomic_int offset_known;

/** Head axes in sensor coordinates: columns right, up, back of a row-major head -> sensor matrix. */
static float axes[9];
static atomic_int axes_known;
// The displays' axes, the same way, from the factory calibration (desk.py --display-q). The picture
// is drawn from these: a camera turned from the displays by R turns the world by H R H^-1 as the
// head turns H, so the room swims with the head; the head axes (gravity while looking ahead, and a
// look up) were 13 degrees off the 1S's displays, which swam 5 degrees over a 40 degree turn. The
// head axes then only give the height the desk is at (home_pitch): where the displays point,
// against the horizon, when the head is level.
static float view[9];
static int view_known;

/** The axes the picture is drawn with: the displays' when known, else the head's. */
static const float *camera(void) { return view_known ? view : axes; }

/** Degrees the displays point above the horizon with the head held as when its axes were learned. */
static float home_pitch(void) {
    if (!view_known || !axes_known) return 0;
    float up[3] = {axes[1], axes[4], axes[7]}, fwd[3] = {-view[2], -view[5], -view[8]};
    return asinf(fmaxf(-1, fminf(1, dot3(fwd, up)))) * 57.29578f;
}
static char state_path[512], bias_path[512];

typedef struct {
    quat q;          // sensor -> world
    quat qs;         // the same, eased as the glasses' stabilizer eases its picture (see STAB)
    float rate[3];   // turn rate, sensor coordinates, rad/s
    uint64_t t_host; // when the sample was taken, on the host's clock
} Pose;
static Pose pose;
static int pose_valid;
static pthread_mutex_t pose_lock = PTHREAD_MUTEX_INITIALIZER;

// Delivery: how long after the glasses took a sample it got here (sum, count, max, in ns).
static pthread_mutex_t stat_lock = PTHREAD_MUTEX_INITIALIZER;
static double age_sum;
static long age_n, imu_n;
static int64_t age_max;
// Drift: the turn rate about up while the head is calm, which is mostly the gyro's offset error.
static double drift_sum;
static long drift_n;

static void head_axes(const float *right, const float *up, float *m) {
    float back[3];
    cross3(right, up, back);
    float c[9] = {right[0], up[0], back[0], right[1], up[1], back[1], right[2], up[2], back[2]};
    memcpy(m, c, sizeof c);
}

static void load_axes(void) {
    FILE *f = fopen(state_path, "r");
    if (!f) return;
    float r[3], u[3];
    if (fscanf(f, "right %f %f %f up %f %f %f", &r[0], &r[1], &r[2], &u[0], &u[1], &u[2]) == 6) {
        head_axes(r, u, axes);
        axes_known = 1;
        printf("head axes from %s\n", state_path);
    }
    fclose(f);
}

static void save_axes(const float *r, const float *u) {
    char dir[512];
    snprintf(dir, sizeof dir, "%s", state_path);
    char *slash = strrchr(dir, '/');
    if (slash) *slash = 0, mkdir(dir, 0755);
    FILE *f = fopen(state_path, "w");
    if (!f) return;
    fprintf(f, "right %f %f %f up %f %f %f\n", r[0], r[1], r[2], u[0], u[1], u[2]);
    fclose(f);
}

/** The gyro's offset from a desk calibration, kept between runs: hold-still on the head is rougher.
 * [noise] is the gyro's spread (rad/s) lying still in the last desk calibration, 0 if none yet:
 * it tells a set-down from a head. */
static float bias[3], noise;
static int bias_known;

// The factory's gyro offset at each temperature (desk.py --gyro-temp, gyro_bias_temp_data): its own
// values aren't the stream's offset, but how they change as the glasses warm is the sensor's. So the
// offset taken off the gyro is [bias], measured here (on the desk, held still, set down, a recenter)
// at [bias_temp], moved by the table's change from then to the IMU's temperature now.
#define MAX_TEMPS 64
static float temp_at[MAX_TEMPS], temp_bias[MAX_TEMPS][3];
static int temp_count;
static float bias_temp = NAN; // the IMU's temperature when [bias] was measured; NAN if unknown
static float imu_temp = NAN;  // now (the record's 0x40, C), smoothed over 5 s
static float used[3];         // what's taken off the gyro

/** The factory's offset at [t]: between its two nearest temperatures, the end ones outside them. */
static void factory_bias(float t, float *out) {
    int k = 0;
    while (k < temp_count && temp_at[k] <= t) k++;
    if (k == 0 || k == temp_count) {
        memcpy(out, temp_bias[k ? temp_count - 1 : 0], 3 * sizeof *out);
        return;
    }
    float f = (t - temp_at[k - 1]) / (temp_at[k] - temp_at[k - 1]);
    for (int i = 0; i < 3; i++) out[i] = temp_bias[k - 1][i] * (1 - f) + temp_bias[k][i] * f;
}

/** --gyro-temp: "temp:x,y,z/temp:x,y,z/...", coolest first. */
static void read_temps(const char *p) {
    float t, x, y, z;
    int n;
    temp_count = 0;
    while (temp_count < MAX_TEMPS && sscanf(p, "%f:%f,%f,%f%n", &t, &x, &y, &z, &n) == 4) {
        if (temp_count && t <= temp_at[temp_count - 1]) break;
        temp_at[temp_count] = t, temp_bias[temp_count][0] = x, temp_bias[temp_count][1] = y, temp_bias[temp_count][2] = z;
        temp_count++;
        p += n;
        if (*p++ != '/') break;
    }
}

static void update_offset(void) {
    memcpy(used, bias, sizeof used);
    if (temp_count < 2 || isnan(imu_temp) || isnan(bias_temp)) return;
    float now[3], then[3];
    factory_bias(imu_temp, now), factory_bias(bias_temp, then);
    for (int i = 0; i < 3; i++) used[i] += now[i] - then[i];
}

/** [bias] was just measured: at the temperature now. */
static void measured_now(void) {
    bias_temp = imu_temp;
    update_offset();
}

static void load_bias(void) {
    FILE *f = fopen(bias_path, "r");
    if (!f) return;
    if (fscanf(f, "bias %f %f %f", &bias[0], &bias[1], &bias[2]) == 3) {
        bias_known = 1;
        if (fscanf(f, " noise %f", &noise) != 1) noise = 0;
        if (fscanf(f, " temp %f", &bias_temp) != 1) bias_temp = NAN;
        update_offset();
        printf("gyro offset from %s: %.5f %.5f %.5f, %s\n", bias_path, bias[0], bias[1], bias[2],
               noise > 0 ? "re-measured whenever they lie still on the desk" : "press C once to re-measure it on every set-down");
    }
    fclose(f);
}

static void save_bias(void) {
    FILE *f = fopen(bias_path, "w");
    if (!f) return;
    fprintf(f, "bias %f %f %f noise %f", bias[0], bias[1], bias[2], noise);
    if (!isnan(bias_temp)) fprintf(f, " temp %.2f", bias_temp);
    fprintf(f, "\n");
    fclose(f);
}

/** Lying still: every sample under TABLE_RATE and gravity steady, for TABLE_SAMPLES in a row. */
typedef struct {
    double sum[3], sq[3];
    float accel[3];
    int n;
} Still;

/** 1 once [s] holds a full window; a touch starts it over. */
static int still_add(Still *s, float gx, float gy, float gz, float ax, float ay, float az) {
    int moved = s->n > 0 && (fabsf(ax - s->accel[0]) > TABLE_SHAKE || fabsf(ay - s->accel[1]) > TABLE_SHAKE ||
                             fabsf(az - s->accel[2]) > TABLE_SHAKE);
    if (fabsf(gx) > TABLE_RATE || fabsf(gy) > TABLE_RATE || fabsf(gz) > TABLE_RATE || moved) {
        s->n = 0;
        return 0;
    }
    if (s->n == 0) {
        memset(s, 0, sizeof *s);
        s->accel[0] = ax, s->accel[1] = ay, s->accel[2] = az;
    }
    float g[3] = {gx, gy, gz};
    for (int i = 0; i < 3; i++) s->sum[i] += g[i], s->sq[i] += (double)g[i] * g[i];
    return ++s->n >= TABLE_SAMPLES;
}

/** The window's mean, and its largest spread on any axis. */
static float still_result(const Still *s, float *mean) {
    float spread = 0;
    for (int i = 0; i < 3; i++) {
        double m = s->sum[i] / s->n, sd = sqrt(fmax(0, s->sq[i] / s->n - m * m));
        mean[i] = (float)m;
        if (sd > spread) spread = (float)sd;
    }
    return spread;
}

// Tracker thread only.
static quat q = {1, 0, 0, 0}, qs = {1, 0, 0, 0};
static float up[3], turned[3], gyro_sum[3], accel_sum[3];
static int still_count, quiet_samples;
static float motion;
static uint64_t look_started, last_ts;
static Still table_still, set_down;
static int set_down_done;
// The last time yaw was zeroed (the start or a recenter), when the head faced the desk's front.
static uint64_t centered_at;
static int centered;

// The head's orientation, out to other programs on this machine: a camera on the glasses (the hand
// tracker, tools/linux/hands/handmouse.py) sees everything move as the head turns, and takes the
// turn back out with this. UDP to 127.0.0.1:[pose_out_port] (--pose-out, 0: off), every
// POSE_OUT_EVERY-th IMU sample: "XDH1" | the sample's time on the glasses' clock, ns u64 | on the
// host's (monotonic), ns u64 | sensor -> world w x y z, f32; little-endian, 36 bytes.
#define POSE_OUT_EVERY 4
static int pose_out_port = 47995, pose_out_sock = -1;
static struct sockaddr_in pose_out_addr;
static unsigned pose_out_n;

static void publish(const float *rate, uint64_t t_host) {
    pthread_mutex_lock(&pose_lock);
    pose.q = q;
    pose.qs = qs;
    memcpy(pose.rate, rate, sizeof pose.rate);
    pose.t_host = t_host;
    pose_valid = 1;
    pthread_mutex_unlock(&pose_lock);
    if (pose_out_sock >= 0 && pose_out_n++ % POSE_OUT_EVERY == 0) {
        uint8_t b[36];
        uint64_t ts = t_host - (uint64_t)clock_offset;
        float f[4] = {q.w, q.x, q.y, q.z};
        memcpy(b, "XDH1", 4), memcpy(b + 4, &ts, 8), memcpy(b + 12, &t_host, 8), memcpy(b + 20, f, 16);
        sendto(pose_out_sock, b, sizeof b, MSG_DONTWAIT, (struct sockaddr *)&pose_out_addr, sizeof pose_out_addr);
    }
}

/** The orientation from gravity, with yaw zero where the head faces. */
static void align(const float *up_now, uint64_t t_host) {
    const float *a = camera();
    float back[3] = {a[2], a[5], a[8]}, fwd[3] = {-back[0], -back[1], -back[2]};
    float along = dot3(fwd, up_now);
    float level[3] = {fwd[0] - along * up_now[0], fwd[1] - along * up_now[1], fwd[2] - along * up_now[2]};
    if (len3(level) < 0.1f) {
        float right[3] = {a[0], a[3], a[6]};
        cross3(up_now, right, level);
    }
    norm3(level);
    float zw[3] = {-level[0], -level[1], -level[2]}, xw[3];
    cross3(up_now, zw, xw);
    float m[9] = {xw[0], xw[1], xw[2], up_now[0], up_now[1], up_now[2], zw[0], zw[1], zw[2]};
    q = matq(m);
    qs = q;
    float zero[3] = {0};
    publish(zero, t_host);
    centered_at = t_host, centered = 1;
    mag_reset();
}

/** sensor -> world [ahead] seconds past the pose, the head turning on as it was. */
static quat predicted(const Pose *p, float ahead) {
    float wx = p->rate[0], wy = p->rate[1], wz = p->rate[2];
    float speed = sqrtf(wx * wx + wy * wy + wz * wz);
    if (speed * fabsf(ahead) <= 1e-6f) return p->q;
    float half = speed * ahead / 2, s = sinf(half) / speed;
    return qmul(p->q, (quat){cosf(half), wx * s, wy * s, wz * s});
}

/** head -> world (row-major), [ahead] seconds past the pose. */
static void head_to_world(const Pose *p, float ahead, float *out) {
    float r[9];
    const float *a = camera();
    qmat(predicted(p, ahead), r);
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++)
            out[i * 3 + j] = r[i * 3] * a[j] + r[i * 3 + 1] * a[3 + j] + r[i * 3 + 2] * a[6 + j];
}

/** The turn about up (rad) that brings the head's forward back to yaw 0: minus the head's yaw. */
static float yaw_to_face(void) {
    Pose p = {.q = q};
    float out[9];
    head_to_world(&p, 0, out);
    return atan2f(-out[2], out[8]);
}

/** The stabilizer's eased pose [ahead] seconds past [p], as a still pose: it eases on toward
 * where the head is halfway there. */
static Pose eased(const Pose *p, float ahead) {
    Pose e = *p;
    if (ahead > 0) e.q = stab_step(p->qs, predicted(p, ahead / 2), ahead);
    else e.q = p->qs;
    memset(e.rate, 0, sizeof e.rate);
    return e;
}

/** Turns the world about up so the head's forward is yaw 0 again. */
static void turn_world_to_face(float yaw) {
    quat turn = {cosf(yaw / 2), 0, sinf(yaw / 2), 0};
    q = qnorm(qmul(turn, q));
    qs = qnorm(qmul(turn, qs));
}

/** A recenter, with the head facing the desk's front as at the last one: the turn it takes is how
 * far the world drifted since, and that over the time between is the gyro's offset error about up.
 * Trusted more the longer it had to build up. */
static void learn_from_recenter(float yaw, uint64_t t_host) {
    if (!centered) return;
    float secs = (float)(t_host - centered_at) / 1e9f, rate = yaw / secs;
    const char *way = yaw < 0 ? "right" : "left";
    if (t_host - centered_at < LEARN_MIN_NS || fabsf(yaw) > LEARN_MAX_YAW || fabsf(rate) > LEARN_MAX_RATE) {
        printf("recenter: the desk had moved %.1f deg %s in %.0f s; not learned from (%s)\n", fabsf(yaw) * 57.29578f, way, secs,
               t_host - centered_at < LEARN_MIN_NS ? "too soon after the last" : "too far: on purpose?");
        return;
    }
    // Computed w = true w - e, so the world turns at e . up: e . up = yaw / secs.
    float r[9], trust = secs / (secs + LEARN_HALF_S);
    qmat(q, r);
    for (int i = 0; i < 3; i++) bias[i] -= trust * rate * r[3 + i];
    if (isnan(bias_temp)) bias_temp = imu_temp; // what it learned is right at the temperature now
    update_offset();
    save_bias();
    printf("recenter: the desk had drifted %.1f deg %s in %.0f s (%.3f deg/s); %.0f%% of that taken off the gyro offset, saved\n",
           fabsf(yaw) * 57.29578f, way, secs, fabsf(rate) * 57.29578f, trust * 100);
}

/** Set down for TABLE_SAMPLES and as quiet as the desk calibration: measure the offset again. */
static void check_set_down(float gx, float gy, float gz, float ax, float ay, float az) {
    if (set_down_done) {
        if (sqrtf(gx * gx + gy * gy + gz * gz) > PICK_UP_RATE) set_down_done = 0;
        return;
    }
    if (noise <= 0 || !still_add(&set_down, gx, gy, gz, ax, ay, az)) return;
    float mean[3], spread = still_result(&set_down, mean), shift = 0;
    set_down.n = 0;
    for (int i = 0; i < 3; i++) shift = fmaxf(shift, fabsf(mean[i] - used[i]));
    if (spread > AUTO_SPREAD * noise || shift > AUTO_SHIFT) return;
    memcpy(bias, mean, sizeof bias);
    measured_now();
    save_bias();
    set_down_done = 1;
    centered = 0; // the drift so far was the old offset's: the next recenter only sets the front
    printf("lying still: gyro offset re-measured %.5f %.5f %.5f (moved %.3f deg/s, spread %.5f), saved\n",
           bias[0], bias[1], bias[2], shift * 57.29578f, spread);
}

static void start_holding(void) {
    still_count = 0;
    memset(gyro_sum, 0, sizeof gyro_sum);
    memset(accel_sum, 0, sizeof accel_sum);
    phase = HOLD_STILL;
}

static void finish_axes(const float *right_guess, int guessed) {
    float along = dot3(right_guess, up);
    float r[3] = {right_guess[0] - along * up[0], right_guess[1] - along * up[1], right_guess[2] - along * up[2]};
    norm3(r);
    head_axes(r, up, axes);
    axes_known = 1;
    printf("head axes: right %.3f %.3f %.3f up %.3f %.3f %.3f%s\n", r[0], r[1], r[2], up[0], up[1], up[2], guessed ? " (guessed)" : "");
    if (!guessed) save_axes(r, up);
}

static void track(float gx, float gy, float gz, float ax, float ay, float az, float dt, uint64_t t_host) {
    float wx = gx - used[0], wy = gy - used[1], wz = gz - used[2];
    motion += (sqrtf(wx * wx + wy * wy + wz * wz) - motion) * 0.02f;
    float rate[3] = {wx, wy, wz};
    if (motion < CALM_RATE) {
        float r[9];
        qmat(q, r);
        pthread_mutex_lock(&stat_lock);
        drift_sum += wx * r[3] + wy * r[4] + wz * r[5], drift_n++;
        pthread_mutex_unlock(&stat_lock);
    }
    float g = sqrtf(ax * ax + ay * ay + az * az);
    if (fabsf(g - GRAVITY) < GRAVITY_TOLERANCE) {
        float r[9];
        qmat(q, r);
        float ux = r[3], uy = r[4], uz = r[5], mx = ax / g, my = ay / g, mz = az / g;
        wx += GRAVITY_GAIN * (my * uz - mz * uy);
        wy += GRAVITY_GAIN * (mz * ux - mx * uz);
        wz += GRAVITY_GAIN * (mx * uy - my * ux);
    }
    float h = dt / 2;
    q = qnorm(qmul(q, (quat){1, wx * h, wy * h, wz * h}));
    qs = stab_step(qs, q, dt);
    if (recenter_wanted) {
        recenter_wanted = 0;
        float yaw = yaw_to_face();
        // While the magnetometer holds the yaw, the room hasn't drifted: the turn is the viewer's.
        if (mag_holding()) printf("recenter: turned %.1f deg; the magnetometer held the yaw, so not learned from\n", yaw * 57.29578f);
        else learn_from_recenter(yaw, t_host);
        turn_world_to_face(yaw);
        mag_turned(yaw);
        centered_at = t_host, centered = 1;
    }
    publish(rate, t_host);
    check_set_down(gx, gy, gz, ax, ay, az);
}

/** A magnetometer reading: the world turned toward the heading it holds (mag.c). */
static void magnetic(const float *m, uint64_t ts) {
    float r[9];
    qmat(q, r);
    float turn = mag_sample(m, r, ts);
    if (turn != 0) turn_world_to_face(turn);
}

/** Host render: the head as the picture is drawn (the displays' axes, xdesk's world) to the
 * glasses, at [ts] on their clock. */
static void feed(uint64_t ts) {
    Pose p = {.q = q};
    float m[9];
    head_to_world(&p, 0, m);
    quat h = matq(m);
    float x[4] = {h.x, h.y, h.z, h.w};
    hr_pose(x, ts);
}

static void sample(uint64_t ts, uint64_t t_host, float gx, float gy, float gz, float ax, float ay, float az, float temp) {
    float dt = (last_ts == 0 || ts <= last_ts || ts - last_ts > 50000000ull) ? 0.001f : (float)(ts - last_ts) / 1e9f;
    last_ts = ts;
    if (isfinite(temp) && temp > -20 && temp < 100) {
        static int tick;
        imu_temp = isnan(imu_temp) ? temp : imu_temp + (temp - imu_temp) * fminf(1, dt / 5);
        if (bias_known && isnan(bias_temp)) {
            bias_temp = imu_temp;
            printf("gyro offset: the temperature it was measured at isn't known; taken as now, %.1f C\n", imu_temp);
        }
        if (++tick % 100 == 0) update_offset(); // ten times a second: the temperature moves slowly
    }
    if (relearn_wanted) {
        relearn_wanted = 0;
        axes_known = 0;
        start_holding();
    }
    if (table_wanted) {
        table_wanted = 0;
        table_still.n = 0;
        phase = TABLE;
        printf("calibrating: leave the glasses lying still on the desk for 4 s\n");
    }
    switch (phase) {
    case TABLE: {
        // Any touch (a turn, or gravity moving) starts over.
        if (!still_add(&table_still, gx, gy, gz, ax, ay, az)) return;
        float before[3] = {bias[0], bias[1], bias[2]};
        noise = still_result(&table_still, bias);
        bias_known = 1;
        measured_now();
        save_bias();
        printf("gyro offset from the desk: %.5f %.5f %.5f (was %.5f %.5f %.5f), spread %.5f, saved; put the glasses on\n",
               bias[0], bias[1], bias[2], before[0], before[1], before[2], noise);
        phase = PICK_UP;
        return;
    }
    case PICK_UP:
        if (sqrtf(gx * gx + gy * gy + gz * gz) > PICK_UP_RATE) start_holding();
        return;
    case CONNECTING: start_holding(); break;
    case HOLD_STILL:
        if (fabsf(gx) > STILL_RATE || fabsf(gy) > STILL_RATE || fabsf(gz) > STILL_RATE) {
            start_holding();
            return;
        }
        gyro_sum[0] += gx, gyro_sum[1] += gy, gyro_sum[2] += gz;
        accel_sum[0] += ax, accel_sum[1] += ay, accel_sum[2] += az;
        if (++still_count < STILL_SAMPLES) return;
        // Without a desk calibration, the offset is what the gyro read while the head held still.
        if (!bias_known) {
            for (int i = 0; i < 3; i++) bias[i] = gyro_sum[i] / still_count;
            measured_now();
        }
        memcpy(up, accel_sum, sizeof up);
        norm3(up);
        printf("gyro offset %.5f %.5f %.5f (%s), up %.3f %.3f %.3f\n", bias[0], bias[1], bias[2],
               bias_known ? "from the desk" : "held still: press C with them on the desk for a better one", up[0], up[1], up[2]);
        if (axes_known) {
            align(up, t_host);
            phase = READY;
            motion = 0;
        } else if (view_known) {
            // The picture's axes are the displays': the head's only need up, which this was.
            float right[3] = {view[0], view[3], view[6]};
            finish_axes(right, 0);
            align(up, t_host);
            phase = READY;
            motion = 0;
        } else {
            memset(turned, 0, sizeof turned);
            look_started = now_ns(), quiet_samples = 0;
            phase = LOOK_UP;
            printf("look up once, then straight ahead again\n");
        }
        break;
    case LOOK_UP: {
        float w[3] = {gx - used[0], gy - used[1], gz - used[2]};
        if ((long long)(now_ns() - look_started) > LOOK_TIMEOUT_NS) {
            float guess[3] = {1, 0, 0};
            finish_axes(guess, 1);
            align(up, t_host);
            phase = READY;
            motion = 0;
            return;
        }
        if (len3(w) < LOOK_RATE) {
            if (++quiet_samples > LOOK_QUIET_SAMPLES) memset(turned, 0, sizeof turned);
            return;
        }
        quiet_samples = 0;
        turned[0] += w[0] * dt, turned[1] += w[1] * dt, turned[2] += w[2] * dt;
        float angle = len3(turned);
        if (angle < LOOK_ANGLE) return;
        float along = dot3(turned, up);
        float across[3] = {turned[0] - along * up[0], turned[1] - along * up[1], turned[2] - along * up[2]};
        if (len3(across) < 0.8f * angle) {
            memset(turned, 0, sizeof turned); // a turn to the side
            return;
        }
        norm3(across);
        finish_axes(across, 0);
        float now_up[3] = {ax, ay, az};
        norm3(now_up);
        align(now_up, t_host);
        phase = READY;
        motion = 0;
        break;
    }
    case READY:
        track(gx, gy, gz, ax, ay, az, dt, t_host);
        if (host_render) feed(ts);
        break;
    }
}

static void *imu_thread(void *arg) {
    (void)arg;
    uint8_t body[4096];
    int64_t block_min = INT64_MAX, prev_min = INT64_MAX;
    uint64_t block_start = 0;
    for (;;) {
        int s = dial(SENSOR_PORT);
        if (s < 0) {
            phase = CONNECTING;
            sleep(1);
            continue;
        }
        int magic, n;
        while ((n = read_message(s, body, sizeof body, &magic)) >= 0) {
            uint64_t t_recv = now_ns();
            if ((magic != SENSOR_MAGIC && magic != SENSOR_MAGIC_ALT) || n < 0x48) continue;
            uint32_t kind = le32(body + 0x18);
            if (kind == MAG_REPORT && phase == READY) {
                float m[3] = {lef(body + 0x34), lef(body + 0x38), lef(body + 0x3C)};
                magnetic(m, le64(body + 0x08));
            }
            if (kind != IMU_REPORT) continue;
            uint64_t ts = le64(body + 0x08);
            // The glasses' clock against ours: the quickest delivery seen in the last 1-2 s.
            int64_t d = (int64_t)(t_recv - ts);
            if (d < block_min) block_min = d;
            if (ts - block_start > 1000000000ull) {
                prev_min = block_min, block_min = d, block_start = ts;
            }
            int64_t off = block_min < prev_min ? block_min : prev_min;
            clock_offset = off;
            offset_known = 1;
            pthread_mutex_lock(&stat_lock);
            int64_t age = d - off;
            age_sum += (double)age, age_n++, imu_n++;
            if (age > age_max) age_max = age;
            pthread_mutex_unlock(&stat_lock);
            sample(ts, ts + (uint64_t)off,
                   lef(body + 0x1C), lef(body + 0x20), lef(body + 0x24),
                   lef(body + 0x28), lef(body + 0x2C), lef(body + 0x30), lef(body + 0x40));
        }
        close(s);
        printf("IMU stream dropped; reconnecting\n");
        phase = CONNECTING;
        sleep(1);
    }
    return NULL;
}

// ---- the glasses' frame clock (52996): a line fitted through the last frames' stamps ----

#define RING 128
static pthread_mutex_t vb_lock = PTHREAD_MUTEX_INITIALIZER;
static double vb_period, vb_ref; // ns; vb_ref = the newest frame's start, glasses clock
static double vb_residual;       // ns, RMS of the stamps around the line
static int vb_known;

static void *frame_thread(void *arg) {
    (void)arg;
    uint8_t body[256];
    uint64_t ts[RING];
    uint32_t cnt[RING];
    for (;;) {
        int s = dial(FRAME_PORT);
        if (s < 0) {
            sleep(1);
            continue;
        }
        int n, magic, filled = 0, at = 0;
        while ((n = read_message(s, body, sizeof body, &magic)) >= 0) {
            if (magic != FRAME_MAGIC || n < 0x14) continue;
            ts[at] = le64(body + 0x08), cnt[at] = le32(body + 0x10);
            int newest = at;
            at = (at + 1) % RING;
            if (filled < RING) filled++;
            if (filled < 16) continue;
            // Least squares: stamp = ref + period * (count - newest count).
            double sx = 0, sy = 0, sxx = 0, sxy = 0;
            for (int i = 0; i < filled; i++) {
                double x = (double)(int32_t)(cnt[i] - cnt[newest]), y = (double)(int64_t)(ts[i] - ts[newest]);
                sx += x, sy += y, sxx += x * x, sxy += x * y;
            }
            double k = filled, period = (k * sxy - sx * sy) / (k * sxx - sx * sx), ref = (sy - period * sx) / k;
            double rss = 0;
            for (int i = 0; i < filled; i++) {
                double x = (double)(int32_t)(cnt[i] - cnt[newest]), y = (double)(int64_t)(ts[i] - ts[newest]);
                rss += (y - ref - period * x) * (y - ref - period * x);
            }
            pthread_mutex_lock(&vb_lock);
            vb_period = period, vb_ref = (double)ts[newest] + ref, vb_residual = sqrt(rss / k), vb_known = 1;
            pthread_mutex_unlock(&vb_lock);
        }
        close(s);
        pthread_mutex_lock(&vb_lock);
        vb_known = 0;
        pthread_mutex_unlock(&vb_lock);
        sleep(1);
    }
    return NULL;
}

/** The host time of the first glasses frame start after [after], or 0 if unknown; [period_out] in ns. */
static uint64_t next_frame(uint64_t after, double *period_out) {
    pthread_mutex_lock(&vb_lock);
    int known = vb_known && offset_known;
    double period = vb_period, ref = vb_ref;
    pthread_mutex_unlock(&vb_lock);
    if (!known || period < 1e6) return 0;
    *period_out = period;
    double off = (double)clock_offset, g = (double)after - off;
    double k = ceil((g - ref) / period);
    return (uint64_t)(ref + k * period + off);
}

// ---- 6DoF: the head's position from xvio (tools/linux/vio), over UDP ----
//
// xvio tracks the glasses in 6DoF from the XREAL Eye's camera and this same IMU (OpenVINS on the
// host; the glasses keep their own 6DoF to themselves) and sends, at the IMU's rate, the IMU's pose
// in its world: z up, yaw wherever it started. xdesk keeps turning the world from its own filter,
// which answers in a millisecond; from xvio it takes only where the eyes are, moved since the
// anchor (the start, or a recenter), into its own world through the two orientations of the same
// IMU. Items are drawn from there: lean in and a window grows, step aside and the near ones move
// against the far ones, as things in the room do. The command 6dof turns it off and on.

#define VIO_STALE_NS 300000000ull // older than this, the eyes stay where they last were
#define VIO_JUMP_M 0.3f           // a step this big between datagrams is xvio starting over: anchor again
#define VIO_TURN_S 2.0f           // the two worlds' turn between them, eased over this
#define VIO_MAX_M 3.0f            // no farther than this from the anchor

typedef struct {
    quat q;           // IMU -> xvio's world
    float p[3], v[3]; // the IMU in that world (m); its velocity in the IMU's axes (m/s)
    uint64_t t_host;
} Vio;
static Vio vio;
static int vio_valid, vio_port;
static long vio_n;
static pthread_mutex_t vio_lock = PTHREAD_MUTEX_INITIALIZER;
static float eye_in_imu[3]; // the eyes (the displays' middle) in the IMU's axes, m (desk.py --eye)
static atomic_int vio_on = 1, vio_anchor_wanted = 1;

static void *vio_thread(void *arg) {
    (void)arg;
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons((uint16_t)vio_port)};
    inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
    if (s < 0 || bind(s, (struct sockaddr *)&a, sizeof a) < 0) {
        fprintf(stderr, "6dof: can't listen on UDP %d: %s\n", vio_port, strerror(errno));
        return NULL;
    }
    uint8_t b[64];
    for (;;) {
        ssize_t n = recv(s, b, sizeof b, 0);
        if (n < 52 || memcmp(b, "XVP1", 4) || !offset_known) continue;
        Vio v;
        float f[10]; // orientation x y z w, position, velocity (xvio.cpp, PoseOut)
        memcpy(f, b + 12, sizeof f);
        v.q = qnorm((quat){f[3], f[0], f[1], f[2]});
        memcpy(v.p, f + 4, 12), memcpy(v.v, f + 7, 12);
        v.t_host = le64(b + 4) + (uint64_t)clock_offset;
        pthread_mutex_lock(&vio_lock);
        vio = v, vio_valid = 1, vio_n++;
        pthread_mutex_unlock(&vio_lock);
    }
    return NULL;
}

static void rotate(quat q, const float *v, float *out) {
    float m[9];
    qmat(q, m);
    for (int i = 0; i < 3; i++) out[i] = m[i * 3] * v[0] + m[i * 3 + 1] * v[1] + m[i * 3 + 2] * v[2];
}

static quat slerp_to(quat a, quat b, float t) {
    float d = a.w * b.w + a.x * b.x + a.y * b.y + a.z * b.z;
    if (d < 0) b = (quat){-b.w, -b.x, -b.y, -b.z}, d = -d;
    return qnorm((quat){a.w + (b.w - a.w) * t, a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t});
}

// Main thread only.
static float eye_world[3], eye_anchor[3], eye_last[3];
static quat vio_turn; // xvio's world -> xdesk's, eased
static int vio_anchored;
static uint64_t vio_turn_at;
static char vio_state[64] = "6dof: waiting for xvio";

/** Where the eyes are in xdesk's world at [target] (host ns), from the anchor; 0 0 0 without xvio. */
static void eye_offset(const Pose *head, uint64_t target, float *out) {
    pthread_mutex_lock(&vio_lock);
    Vio v = vio;
    int valid = vio_valid;
    pthread_mutex_unlock(&vio_lock);
    uint64_t now = now_ns();
    if (!vio_port || !vio_on) {
        memset(out, 0, 12);
        return;
    }
    if (!valid || now - v.t_host > VIO_STALE_NS) {
        snprintf(vio_state, sizeof vio_state, valid ? "6dof: xvio stopped, holding" : "6dof: waiting for xvio");
        memcpy(out, eye_last, 12);
        return;
    }
    // The eyes in xvio's world, carried on to the frame's moment at the speed they had.
    float e[3], vel[3], ahead = (float)((int64_t)(target - v.t_host)) / 1e9f;
    ahead = fmaxf(0, fminf(ahead, 0.1f));
    rotate(v.q, eye_in_imu, e);
    rotate(v.q, v.v, vel);
    for (int i = 0; i < 3; i++) e[i] += v.p[i] + vel[i] * ahead;
    // xvio's world into xdesk's: the same IMU's orientation in each. Eased, so the two filters'
    // jitter doesn't shake the eyes; at once at an anchor.
    quat turn = qmul(head->q, (quat){v.q.w, -v.q.x, -v.q.y, -v.q.z});
    int jump = vio_anchored && (fabsf(e[0] - eye_world[0]) + fabsf(e[1] - eye_world[1]) + fabsf(e[2] - eye_world[2])) > VIO_JUMP_M;
    if (jump) printf("6dof: xvio jumped %.2f m: starting over from here\n", sqrtf((e[0] - eye_world[0]) * (e[0] - eye_world[0]) + (e[1] - eye_world[1]) * (e[1] - eye_world[1]) + (e[2] - eye_world[2]) * (e[2] - eye_world[2])));
    if (atomic_exchange(&vio_anchor_wanted, 0) || !vio_anchored || jump) {
        memcpy(eye_anchor, e, 12);
        vio_turn = turn, vio_turn_at = now, vio_anchored = 1;
    } else {
        float dt = (float)(now - vio_turn_at) / 1e9f;
        vio_turn = slerp_to(vio_turn, turn, 1 - expf(-dt / VIO_TURN_S));
        vio_turn_at = now;
    }
    memcpy(eye_world, e, 12);
    float d[3] = {e[0] - eye_anchor[0], e[1] - eye_anchor[1], e[2] - eye_anchor[2]};
    rotate(vio_turn, d, out);
    float len = sqrtf(out[0] * out[0] + out[1] * out[1] + out[2] * out[2]);
    if (len > VIO_MAX_M) for (int i = 0; i < 3; i++) out[i] *= VIO_MAX_M / len;
    memcpy(eye_last, out, 12);
    snprintf(vio_state, sizeof vio_state, "6dof %+.2f %+.2f %+.2f m", out[0], out[1], out[2]);
}

// ---- commands from any window: one per line into the FIFO $XDG_RUNTIME_DIR/xdesk.cmd ----

static const char *mirror_output = "HDMI-A-1";
static char fifo_path[512];
static atomic_int cmd_pacing, cmd_headlock, cmd_grid, cmd_predict, cmd_catch, cmd_quit, cmd_recentered, cmd_stab, cmd_vio, cmd_lens, cmd_lens_nudge, cmd_plane;

static void command(const char *c) {
    if (!strcmp(c, "recenter")) {
        recenter_wanted = 1;
        cmd_recentered = 1;
    } else if (!strcmp(c, "stab-on") || !strcmp(c, "stab-off")) {
        stab_on = !strcmp(c, "stab-on") && !host_render; // in host render the glasses' trackers stop
        cmd_stab = 1;
    }
    else if (!strcmp(c, "calibrate")) table_wanted = 1;
    else if (!strcmp(c, "relearn")) relearn_wanted = 1;
    else if (!strcmp(c, "pacing")) cmd_pacing++;
    else if (!strcmp(c, "headlock")) cmd_headlock++;
    else if (!strcmp(c, "grid")) cmd_grid++;
    else if (!strcmp(c, "lens")) cmd_lens++;
    else if (!strcmp(c, "lens+")) cmd_lens_nudge++;
    else if (!strcmp(c, "lens-")) cmd_lens_nudge--;
    else if (!strcmp(c, "plane")) cmd_plane++;
    else if (!strcmp(c, "predict+")) cmd_predict++;
    else if (!strcmp(c, "predict-")) cmd_predict--;
    else if (!strcmp(c, "catch+")) cmd_catch++;
    else if (!strcmp(c, "catch-")) cmd_catch--;
    else if (!strcmp(c, "quit")) cmd_quit = 1;
    else if (!strcmp(c, "6dof")) cmd_vio++;
    else if (*c) app_command(c); // the space's: app.c
}

static void *fifo_thread(void *arg) {
    (void)arg;
    char line[256];
    for (;;) {
        FILE *f = fopen(fifo_path, "r"); // blocks until a writer comes
        if (!f) return NULL;
        while (fgets(line, sizeof line, f)) {
            line[strcspn(line, "\r\n")] = 0;
            command(line);
        }
        fclose(f);
    }
}

/** [ and ]: the stabilizer's tau while STAB is on, else the prediction. */
static void nudge(float *predict, int steps) {
    char text[64];
    if (stab_on) {
        int t = tau_ms + 25 * steps;
        tau_ms = t < 25 ? 25 : t > 1000 ? 1000 : t;
        snprintf(text, sizeof text, "Stabilizer tau %d ms (catch-up %d°)", (int)tau_ms, (int)catch_deg);
    } else {
        *predict += (float)steps;
        snprintf(text, sizeof text, "Prediction %+.0f ms", *predict);
    }
    app_toast(text);
}

/** Alt+Shift+; and ': how far behind the stabilizer's ease goes twice as fast; 0 is never. */
static void nudge_catch(int steps) {
    int c = catch_deg + steps;
    catch_deg = c < 0 ? 0 : c > 30 ? 30 : c;
    char text[96];
    if (catch_deg) snprintf(text, sizeof text, "Stabilizer catch-up: twice as fast %d° behind (tau %d ms)", (int)catch_deg, (int)tau_ms);
    else snprintf(text, sizeof text, "Stabilizer catch-up off: a plain ease (tau %d ms)", (int)tau_ms);
    app_toast(text);
}

static void print_stats(double secs, uint64_t frames, uint64_t missed, unsigned long mirrored, int late, float predict_ms, float margin_ms) {
    pthread_mutex_lock(&stat_lock);
    double age_avg = age_n ? age_sum / (double)age_n / 1e6 : 0, age_top = (double)age_max / 1e6;
    long imu = imu_n;
    double drift = drift_n ? drift_sum / (double)drift_n * 57.29578 : 0, calm = (double)drift_n / 1000.0;
    age_sum = 0, age_n = 0, age_max = 0, imu_n = 0, drift_sum = 0, drift_n = 0;
    pthread_mutex_unlock(&stat_lock);
    pthread_mutex_lock(&vb_lock);
    double period = vb_period / 1e6, resid = vb_residual / 1e6;
    pthread_mutex_unlock(&vb_lock);
    float rot[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    pthread_mutex_lock(&pose_lock);
    Pose p = pose;
    int valid = pose_valid;
    pthread_mutex_unlock(&pose_lock);
    if (valid && axes_known) head_to_world(&p, 0, rot);
    // Where the head faces: forward is minus the third column.
    float yaw = atan2f(-rot[2], rot[8]) * 57.29578f, pitch = asinf(fmaxf(-1, fminf(1, -rot[5]))) * 57.29578f;
    char drifting[48] = "drift: head not still";
    if (calm > 0.5) snprintf(drifting, sizeof drifting, "drift %+.2f deg/s over %.1f s still", drift, calm);
    char stab[48] = "";
    if (stab_on) snprintf(stab, sizeof stab, " | stabilizer tau %d ms, catch-up %d deg", (int)tau_ms, (int)catch_deg);
    char six[96] = "";
    if (vio_port) {
        pthread_mutex_lock(&vio_lock);
        long n = vio_n;
        vio_n = 0;
        pthread_mutex_unlock(&vio_lock);
        snprintf(six, sizeof six, " | %s%s, xvio %.0f/s", vio_on ? "" : "(off) ", vio_state, (double)n / secs);
    }
    char mag[96], warm[80] = "imu temperature: none";
    mag_status(mag, sizeof mag);
    if (!isnan(imu_temp)) {
        // Read from the tracker's thread unlocked: a stale float in a stats line at worst.
        float moved = sqrtf((used[0] - bias[0]) * (used[0] - bias[0]) + (used[1] - bias[1]) * (used[1] - bias[1]) + (used[2] - bias[2]) * (used[2] - bias[2]));
        if (temp_count < 2) snprintf(warm, sizeof warm, "imu %.1f C, no factory table", imu_temp);
        else snprintf(warm, sizeof warm, "imu %.1f C, offset moved %.3f deg/s for it", imu_temp, moved * 57.29578f);
    }
    char host[80] = "";
    if (host_render) {
        unsigned long sent, unsent;
        hr_stats(&sent, &unsent);
        snprintf(host, sizeof host, " | host render: %.0f poses/s, %lu not sent%s", (double)sent / secs, unsent, hr_fed() ? "" : ", none now");
    }
    printf("%s | %.1f fps, %lu late, mirror %.0f fps | glasses frame %.3f ms (stamps +-%.2f) | predict %+.0f ms, margin %.1f | imu %.0f Hz, delivery avg %.2f max %.2f ms | yaw %+.1f pitch %+.1f | %s | %s | %s | %s | fov %.1f deg%s%s%s\n",
           late ? "late " : "vsync", (double)frames / secs, (unsigned long)missed, (double)mirrored / secs, period, resid,
           predict_ms, margin_ms, (double)imu / secs, age_avg, age_top, yaw, pitch, drifting, warm, mag, PHASES[phase],
           2 * atanf(app_tan_x()) * 57.29578f, stab, six, host);
}

static SDL_DisplayID pick_display(const char *want) {
    int n = 0;
    SDL_DisplayID *ids = SDL_GetDisplays(&n), found = 0;
    for (int i = 0; i < n; i++) {
        const char *name = SDL_GetDisplayName(ids[i]);
        SDL_Rect b;
        SDL_GetDisplayBounds(ids[i], &b);
        printf("display %u: %s %dx%d at %d,%d\n", ids[i], name ? name : "?", b.w, b.h, b.x, b.y);
        if (!found && name && strcasestr(name, want)) found = ids[i];
    }
    SDL_free(ids);
    return found;
}

static void toggle_pacing(int *late) {
    *late = !*late;
    SDL_GL_SetSwapInterval(*late ? 0 : 1);
    printf("pacing: %s\n", *late ? "late" : "vsync");
    app_toast(*late ? "Pacing: late" : "Pacing: vsync");
}

int main(int argc, char **argv) {
    float tan_x = 0.4063f; // 16:9 at size 1.0: the One's own 50 degrees diagonal, until the glasses say
    const char *display = "XREAL";
    // The head axes and gyro offset are the glasses' own: "-1s" for the 1S's files, none for the One's.
    const char *unit = "";
    int headless = 0, picture_w = 1920, picture_h = 1080, lens_on = -1;
    const char *lens_path = NULL;
    for (int i = 1; i + 1 < argc; i += 2) {
        if (!strcmp(argv[i], "--tan-x")) tan_x = strtof(argv[i + 1], NULL);
        else if (!strcmp(argv[i], "--display")) display = argv[i + 1];
        else if (!strcmp(argv[i], "--picture")) sscanf(argv[i + 1], "%dx%d", &picture_w, &picture_h);
        else if (!strcmp(argv[i], "--unit")) unit = strchr(argv[i + 1], '/') ? "" : argv[i + 1];
        else if (!strcmp(argv[i], "--mirror")) mirror_output = argv[i + 1];
        else if (!strcmp(argv[i], "--headless")) headless = atoi(argv[i + 1]);
        else if (!strcmp(argv[i], "--stab")) stab_on = atoi(argv[i + 1]);
        else if (!strcmp(argv[i], "--tau")) tau_ms = atoi(argv[i + 1]) > 0 ? atoi(argv[i + 1]) : 150;
        else if (!strcmp(argv[i], "--catch")) catch_deg = atoi(argv[i + 1]) >= 0 ? atoi(argv[i + 1]) : 5;
        else if (!strcmp(argv[i], "--vio")) vio_port = atoi(argv[i + 1]);
        else if (!strcmp(argv[i], "--pose-out")) pose_out_port = atoi(argv[i + 1]);
        else if (!strcmp(argv[i], "--host-render")) host_render = atoi(argv[i + 1]);
        else if (!strcmp(argv[i], "--lens")) lens_path = argv[i + 1];
        else if (!strcmp(argv[i], "--lens-on")) lens_on = atoi(argv[i + 1]);
        else if (!strcmp(argv[i], "--gyro-temp")) read_temps(argv[i + 1]);
        else if (!strcmp(argv[i], "--eye")) sscanf(argv[i + 1], "%f,%f,%f", &eye_in_imu[0], &eye_in_imu[1], &eye_in_imu[2]);
        else if (!strcmp(argv[i], "--display-q")) {
            // display -> IMU, x y z w; the displays' axes are a camera's: x right, y down, z forward.
            quat d;
            if (sscanf(argv[i + 1], "%f,%f,%f,%f", &d.x, &d.y, &d.z, &d.w) == 4 && d.w * d.w + d.x * d.x + d.y * d.y + d.z * d.z > 0.5f) {
                float r[9];
                qmat(qnorm(d), r);
                for (int k = 0; k < 3; k++) view[k * 3] = r[k * 3], view[k * 3 + 1] = -r[k * 3 + 1], view[k * 3 + 2] = -r[k * 3 + 2];
                view_known = 1;
            }
        } else {
            fprintf(stderr, "usage: xdesk [--tan-x T] [--picture WxH] [--unit SUFFIX] [--display-q X,Y,Z,W] [--display NAME] [--mirror OUTPUT|none] [--stab 0|1] [--tau MS] [--catch DEG] [--vio PORT] [--pose-out PORT] [--eye X,Y,Z] [--host-render 0|1] [--lens GRID] [--lens-on 0|1] [--gyro-temp T:X,Y,Z/...] [--headless SECONDS]\n");
            return 2;
        }
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    const char *state = getenv("XDG_STATE_HOME"), *home = getenv("HOME");
    if (state) snprintf(state_path, sizeof state_path, "%s/xreal-desk/head-axes%s", state, unit);
    else snprintf(state_path, sizeof state_path, "%s/.local/state/xreal-desk/head-axes%s", home ? home : ".", unit);
    int dir_len = (int)(strrchr(state_path, '/') - state_path);
    snprintf(bias_path, sizeof bias_path, "%.*s/gyro-bias%s", dir_len, state_path, unit);
    glasses_picture(picture_w, picture_h);
    char state_dir[512];
    snprintf(state_dir, sizeof state_dir, "%.*s", dir_len, state_path);
    mkdir(state_dir, 0755);
    load_axes();
    load_bias();
    char mag_path[600];
    snprintf(mag_path, sizeof mag_path, "%.*s/magnetometer%s", dir_len, state_path, unit);
    mag_init(mag_path);
    const char *runtime = getenv("XDG_RUNTIME_DIR");
    snprintf(fifo_path, sizeof fifo_path, "%s/xdesk.cmd", runtime ? runtime : "/tmp");
    unlink(fifo_path);
    if (mkfifo(fifo_path, 0600) == 0) {
        pthread_t ft;
        pthread_create(&ft, NULL, fifo_thread, NULL);
    }

    if (host_render) {
        stab_on = 0;
        hr_start();
    }
    if (pose_out_port > 0 && (pose_out_sock = socket(AF_INET, SOCK_DGRAM, 0)) >= 0) {
        pose_out_addr = (struct sockaddr_in){.sin_family = AF_INET, .sin_port = htons((uint16_t)pose_out_port)};
        inet_pton(AF_INET, "127.0.0.1", &pose_out_addr.sin_addr);
    }
    pthread_t t;
    pthread_create(&t, NULL, imu_thread, NULL);
    pthread_create(&t, NULL, frame_thread, NULL);
    if (vio_port) {
        pthread_create(&t, NULL, vio_thread, NULL);
        printf("6dof: the head's position from xvio on UDP %d (the command 6dof turns it off and on)\n", vio_port);
    }
    if (headless) {
        // Tracking and timing, no window: stats every 2 s for [headless] seconds.
        for (int i = 0; i < headless / 2; i++) {
            sleep(2);
            print_stats(2, 0, 0, 0, 1, 0, 0);
        }
        unlink(fifo_path);
        return 0;
    }

    if (!SDL_Init(SDL_INIT_VIDEO)) {
        fprintf(stderr, "SDL: %s\n", SDL_GetError());
        return 1;
    }
    SDL_DisplayID id = pick_display(display);
    if (!id) {
        fprintf(stderr, "no display named like '%s'\n", display);
        return 1;
    }
    SDL_Rect b;
    SDL_GetDisplayBounds(id, &b);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
    SDL_PropertiesID props = SDL_CreateProperties();
    SDL_SetStringProperty(props, SDL_PROP_WINDOW_CREATE_TITLE_STRING, "xdesk");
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
    if (host_render) app_host_render();
    app_init(win, mirror_output, tan_x, state_dir);
    app_set_command_handler(command);
    if (host_render) hr_init();
    if (lens_path && lens_load(lens_path) == 0) lens_init(lens_on > 0);
    if (view_known) printf("drawing with the displays' axes from the factory calibration; the desk %+.1f deg from level\n", home_pitch());
    unsigned long shown = 0;

    // Host render: every frame whole, whenever it's ready; the glasses take the timing from there.
    int late = !host_render, grid = 0, tracking = 1;
    float predict_ms = 8, margin_ms = 3, vsync_predict_ms = 20;
    SDL_GL_SetSwapInterval(late ? 0 : 1);
    uint64_t stats_at = now_ns(), frames = 0, missed = 0, last_target = 0;
    printf("pacing: %s (the command pacing switches)\n", late ? "late" : "vsync");
    if (host_render) printf("host render: the glasses hold the picture, %.1f degrees wide\n", 2 * atanf(tan_x) * 57.29578f);
    if (stab_on) printf("stabilizer on: drawing from its eased pose, tau %d ms, catch-up %d deg ([ ] and ; ' change them)\n", (int)tau_ms, (int)catch_deg);

    for (int running = 1; running;) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_EVENT_QUIT) running = 0;
            if (app_event(&e) || e.type != SDL_EVENT_KEY_DOWN) continue;
            // The keyboard reaches xdesk while arranging only, where letters are easy to hit: the
            // space's keys are app.c's (and the user's choice); what's left here can't stop
            // tracking, and quitting takes Ctrl+Q.
            switch (e.key.key) {
            case SDLK_Q: if (e.key.mod & SDL_KMOD_CTRL) running = 0; break;
            case SDLK_MINUS: margin_ms = fmaxf(0.5f, margin_ms - 0.5f); printf("margin %.1f ms\n", margin_ms); break;
            case SDLK_EQUALS: margin_ms += 0.5f; printf("margin %.1f ms\n", margin_ms); break;
            }
        }

        if (cmd_quit) running = 0;
        for (int n = atomic_exchange(&cmd_pacing, 0); n > 0; n--) toggle_pacing(&late);
        if (atomic_exchange(&cmd_grid, 0) % 2) {
            grid = !grid;
            app_toast(grid ? "Grid on" : "Grid off");
        }
        if (atomic_exchange(&cmd_lens, 0) % 2) {
            if (!lens_loaded()) app_toast("No lens grid (desk.py passes it from the factory calibration)");
            else app_toast(lens_toggle() ? "Lens correction on" : "Lens correction off");
        }
        if (atomic_exchange(&cmd_plane, 0) % 2) {
            if (!host_render) app_toast("The warp plane is host render's (desk.py --lsr)");
            else {
                float m = hr_plane_toggle();
                printf("warp plane: %s\n", m > 10 ? "far away (the warp turns only)" : "1.6 m ahead");
                app_toast(m > 10 ? "Warp plane far away: turns only (XREAL's SDK, xreal-spaces)" : "Warp plane 1.6 m ahead (the old way)");
            }
        }
        int dl = atomic_exchange(&cmd_lens_nudge, 0);
        if (dl) {
            float strength = 0;
            for (int k = 0; k < abs(dl); k++) strength = lens_nudge(dl);
            char said[64];
            snprintf(said, sizeof said, "Lens correction %.0f%%%s", strength * 100, lens_loaded() ? "" : " (no grid)");
            app_toast(said);
        }
        if (atomic_exchange(&cmd_headlock, 0) % 2) {
            tracking = !tracking;
            printf("%s\n", tracking ? "tracking on" : "head-locked test: tracking off; the picture should stay fixed to your head");
            app_toast(tracking ? "Tracking on" : "Head-locked test: tracking off");
        }
        int dp = atomic_exchange(&cmd_predict, 0), dc = atomic_exchange(&cmd_catch, 0);
        if (dc) nudge_catch(dc);
        if (dp) nudge(late ? &predict_ms : &vsync_predict_ms, dp);
        if (atomic_exchange(&cmd_recentered, 0)) {
            vio_anchor_wanted = 1; // the eyes back to the middle, where the head is now
            app_toast("Recentered");
        }
        char mag_said[128];
        if (mag_news(mag_said, sizeof mag_said)) app_toast(mag_said);
        if (atomic_exchange(&cmd_vio, 0) % 2 && vio_port) {
            vio_on = !vio_on;
            vio_anchor_wanted = 1;
            printf("%s\n", vio_on ? "6dof on: the eyes move with the head" : "6dof off: the eyes stay in the middle");
            app_toast(vio_on ? "6DoF on" : "6DoF off (turning only)");
        }
        if (atomic_exchange(&cmd_stab, 0)) {
            printf("%s\n", stab_on ? "stabilizer on: drawing from its eased pose" : "stabilizer off: drawing from the head");
            app_toast(stab_on ? "Stabilizer on" : "Stabilizer off");
        }
        int w, h;
        SDL_GetWindowSizeInPixels(win, &w, &h);
        shown += (unsigned long)app_prepare(w, h);

        // When the picture will be seen: late pacing aims at the glasses' next frame.
        uint64_t target = 0;
        if (late) {
            double period = 0;
            uint64_t margin = (uint64_t)(margin_ms * 1e6f), frame = next_frame(now_ns() + margin, &period);
            if (frame) {
                if (last_target && frame - last_target > (uint64_t)(1.5 * period)) missed++;
                last_target = frame;
                sleep_until(frame - margin);
                target = frame + (uint64_t)(predict_ms * 1e6f);
            } else {
                usleep(8000); // no frame clock (the glasses gone): don't spin
            }
        }
        if (!target) target = now_ns() + (uint64_t)((late ? predict_ms : vsync_predict_ms) * 1e6f);

        float rot[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
        pthread_mutex_lock(&pose_lock);
        Pose p = pose;
        int valid = pose_valid;
        pthread_mutex_unlock(&pose_lock);
        float ahead = (float)((int64_t)(target - p.t_host)) / 1e9f;
        if (valid && axes_known && tracking) {
            if (stab_on) {
                Pose e = eased(&p, ahead);
                head_to_world(&e, 0, rot);
            } else {
                head_to_world(&p, ahead, rot);
            }
        }
        int ready = phase == READY && valid && axes_known;
        float eye[3] = {0, 0, 0};
        if (valid && tracking && ready) eye_offset(&p, target, eye);
        app_eye(eye);
        app_home_pitch(home_pitch());
        app_pad(lens_begin(w, h));
        app_draw(rot, ready, ready ? 3 : phase, grid, w, h);
        lens_end(w, h);
        if (host_render) {
            // The pose drawn from, for the glasses to turn from; unless they have our poses to turn to,
            // no turn at all, so they show it as drawn (they then turn to none).
            int named = valid && axes_known && tracking && ready && hr_fed();
            quat d = named ? matq(rot) : (quat){1, 0, 0, 0};
            float x[4] = {d.x, d.y, d.z, d.w}, tx = app_tan_x();
            uint64_t pose_ns = offset_known ? target - (uint64_t)clock_offset : 0;
            hr_draw_record(x, tx, tx * (float)h / (float)w, pose_ns, named, w, h);
        }
        SDL_GL_SwapWindow(win);
        frames++;

        uint64_t now = now_ns();
        if (now - stats_at >= 2000000000ull) {
            print_stats((double)(now - stats_at) / 1e9, frames, missed, shown, late, late ? predict_ms : vsync_predict_ms, margin_ms);
            frames = 0, missed = 0, shown = 0, stats_at = now;
        }
    }
    app_quit();
    unlink(fifo_path);
    SDL_GL_DestroyContext(gl);
    SDL_DestroyWindow(win);
    SDL_Quit();
    return 0;
}
