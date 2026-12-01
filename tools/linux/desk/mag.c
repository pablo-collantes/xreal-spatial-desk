// See mag.h. Two halves: the fit (a thread of its own, every 2 s, over the readings kept from the
// last minute) learns how the sensor is mounted and its offset; the hold (on the IMU's thread, every
// reading) turns the world toward the heading taken when it was set.
//
// The fit: in each pose i the gyro gives R_i (sensor -> world), and the room's field F (world axes)
// is the same in every pose, so a reading m_i = b + (R_i P)^T F, P being how the sensor is mounted
// (its axes to the gyro's) and b its own offset. For a given P that's linear in b and F: least
// squares, b pulled a little toward the one before where the poses say little about it. Then the
// heading each reading gives with that b should be the same in every pose: how far it spreads is
// the test. It takes the head turned both ways (left and right, up and down) within the minute;
// looking at one display, nothing changes.
#define _GNU_SOURCE
#include "mag.h"

#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define DEG 57.29578f
#define KEEP_EVERY 16          // of the 400 readings a second, 25 kept for the fit
#define WINDOW 1500            // the last minute of them
#ifndef FIT_EVERY_US
#define FIT_EVERY_US 2000000 // (a test runs it faster)
#endif
#define MIN_TURN 0.05f         // the poses: turned about two axes this much (+-25 degrees of yaw)...
#define MIN_TILT 0.008f        // ...and about the third this much (+-9 degrees: looking up and down)
#define RIDGE 0.0001f          // just enough to solve when an axis is barely seen
#define MAX_RESIDUAL 4.0f      // uT: the field's misfit
#define MAX_SPREAD 2.5f        // degrees: the heading's spread over the poses
#define MIN_HORIZONTAL 5.0f    // uT: less, and the heading is noise
#define CLEAR 0.6f             // a way of mounting is taken once it fits this much better than any other
#define BETTER 0.85f           // a new fit replaces the one in use if its spread is this much smaller
#define KP 0.03f               // 1/s: an error closed in about a minute
#define KI (KP * KP / 4)       // and the gyro's offset about up learned too, without overshoot
#define MAX_RATE (0.15f / DEG) // rad/s: the room turns no faster than this
#define GATE (20 / DEG)        // further off than this, a reading isn't believed
#define FIELD_TOLERANCE 0.10f  // its strength against the anchor's
#define DIP_TOLERANCE (5 / DEG)
#define ANCHOR_READINGS 2000   // 5 s: the heading over the poses then, not one pose's
#define LOST_NS 10000000000ull
#define DROP_AFTER 15          // fits in a row (30 s) the offset in use doesn't fit, before it's dropped
#define SAVE_EVERY_NS 60000000000ull

typedef struct {
    float m[3], r[9];
} Kept;

static pthread_mutex_t ring_lock = PTHREAD_MUTEX_INITIALIZER;
static Kept ring[WINDOW];
static int ring_n, ring_at;

// The 24 ways a sensor can be mounted square to the gyro: its axes to the gyro's (row-major).
static float mounts[24][9];
static int mount_count;

typedef struct {
    int valid, mount;
    float b[3]; // its own offset, in its axes, uT
    int gen;
} Cal;
static pthread_mutex_t cal_lock = PTHREAD_MUTEX_INITIALIZER;
static Cal cal;
static char path[512];

// For the stats line and the view.
static pthread_mutex_t st_lock = PTHREAD_MUTEX_INITIALIZER;
static float st_turn, st_tilt, st_error, st_rate, st_spread;
static long st_used, st_left_out;
static char news[128];

// The hold: the IMU's thread only.
static int anchored, anchor_n, seen_gen = -1, kept_count;
static double anchor_c, anchor_s, anchor_field, anchor_dip;
static float ref, ref_field, ref_dip, integral;
static uint64_t last_ts, lost_since;
static atomic_int holding;

static float wrap(float a) {
    while (a > (float)M_PI) a -= 2 * (float)M_PI;
    while (a < -(float)M_PI) a += 2 * (float)M_PI;
    return a;
}
static float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

static void make_mounts(void) {
    static const int PERMS[6][3] = {{0, 1, 2}, {0, 2, 1}, {1, 0, 2}, {1, 2, 0}, {2, 0, 1}, {2, 1, 0}};
    static const int PARITY[6] = {1, -1, -1, 1, 1, -1};
    for (int p = 0; p < 6; p++)
        for (int s = 0; s < 8; s++) {
            int sign[3] = {s & 1 ? -1 : 1, s & 2 ? -1 : 1, s & 4 ? -1 : 1};
            if (PARITY[p] * sign[0] * sign[1] * sign[2] != 1) continue; // a mirror, not a turn
            float *P = mounts[mount_count++];
            memset(P, 0, 9 * sizeof *P);
            for (int i = 0; i < 3; i++) P[i * 3 + PERMS[p][i]] = (float)sign[i];
        }
}

/** [o] = [a] [v], 3x3 row-major. */
static void apply(const float *a, const float *v, float *o) {
    for (int i = 0; i < 3; i++) o[i] = a[i * 3] * v[0] + a[i * 3 + 1] * v[1] + a[i * 3 + 2] * v[2];
}

/** The reading in world axes: R P (m - b). */
static void world_field(const float *m, const float *r, const float *P, const float *b, float *h) {
    float v[3] = {m[0] - b[0], m[1] - b[1], m[2] - b[2]}, g[3];
    apply(P, v, g);
    apply(r, g, h);
}
// World y is up: the heading is the field's direction across it (+ to the left, as the world turns),
// the dip how far below the horizon it points.
static float heading_of(const float *h) { return atan2f(-h[2], h[0]); }
static float dip_of(const float *h) { return atan2f(-h[1], hypotf(h[0], h[2])); }

typedef struct {
    float b[3], F[3];
    float residual, spread, horizontal;
} Fit;

/** How well offset [b] with mounting [P] explains the kept readings: the room's field (their mean
 * in world axes), the misfit, the heading's spread. */
static void assess(const Kept *k, int n, const float *P, const float *b, Fit *out) {
    double F[3] = {0}, res = 0, c = 0, s = 0;
    float h[3];
    for (int i = 0; i < n; i++) {
        world_field(k[i].m, k[i].r, P, b, h);
        for (int j = 0; j < 3; j++) F[j] += h[j];
    }
    for (int j = 0; j < 3; j++) out->F[j] = (float)(F[j] / n), out->b[j] = b[j];
    float toward = heading_of(out->F);
    for (int i = 0; i < n; i++) {
        world_field(k[i].m, k[i].r, P, b, h);
        for (int j = 0; j < 3; j++) res += (double)(h[j] - out->F[j]) * (h[j] - out->F[j]);
        float a = heading_of(h) - toward;
        c += cos(a), s += sin(a);
    }
    double together = hypot(c, s) / n;
    out->residual = (float)sqrt(res / n);
    out->spread = (float)sqrt(-2 * log(fmax(together, 1e-9))) * DEG;
    out->horizontal = hypotf(out->F[0], out->F[2]);
}

static int solve3(const double *a, const double *y, float *x) {
    double d = a[0] * (a[4] * a[8] - a[5] * a[7]) - a[1] * (a[3] * a[8] - a[5] * a[6]) + a[2] * (a[3] * a[7] - a[4] * a[6]);
    if (fabs(d) < 1e-12) return 0;
    for (int c = 0; c < 3; c++) {
        double m[9];
        memcpy(m, a, sizeof m);
        for (int r = 0; r < 3; r++) m[r * 3 + c] = y[r];
        x[c] = (float)((m[0] * (m[4] * m[8] - m[5] * m[7]) - m[1] * (m[3] * m[8] - m[5] * m[6]) + m[2] * (m[3] * m[7] - m[4] * m[6])) / d);
    }
    return 1;
}

/** The offset that best explains the kept readings mounted as [P] (and the room's field with it),
 * pulled toward [b0] where the poses say little about it. [SR]: the sum of the poses' rotations. */
static void fit(const Kept *k, int n, const double *SR, const float *P, const float *b0, Fit *out) {
    double SA[9] = {0}, Sm[3] = {0}, SAm[3] = {0};
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 3; c++)
            for (int t = 0; t < 3; t++) SA[r * 3 + c] += SR[r * 3 + t] * P[t * 3 + c];
    for (int i = 0; i < n; i++) {
        float g[3], h[3];
        apply(P, k[i].m, g);
        apply(k[i].r, g, h);
        for (int j = 0; j < 3; j++) Sm[j] += k[i].m[j], SAm[j] += h[j];
    }
    // With F = (SAm - SA b) / n put back: ((n + w) I - SA^T SA / n) b = Sm + w b0 - SA^T SAm / n.
    double w = RIDGE * n, K[9], y[3];
    for (int r = 0; r < 3; r++) {
        double t = 0;
        for (int c = 0; c < 3; c++) {
            double s = 0;
            for (int j = 0; j < 3; j++) s += SA[j * 3 + r] * SA[j * 3 + c];
            K[r * 3 + c] = (r == c ? n + w : 0) - s / n;
        }
        for (int j = 0; j < 3; j++) t += SA[j * 3 + r] * SAm[j];
        y[r] = Sm[r] + w * b0[r] - t / n;
    }
    float b[3] = {b0[0], b0[1], b0[2]};
    solve3(K, y, b);
    assess(k, n, P, b, out);
}

/** The eigenvalues of symmetric [a], smallest first. */
static void eigen3(const double *a, double *e) {
    double p1 = a[1] * a[1] + a[2] * a[2] + a[5] * a[5], q = (a[0] + a[4] + a[8]) / 3;
    if (p1 < 1e-15) {
        e[0] = a[0], e[1] = a[4], e[2] = a[8];
    } else {
        double p2 = (a[0] - q) * (a[0] - q) + (a[4] - q) * (a[4] - q) + (a[8] - q) * (a[8] - q) + 2 * p1, p = sqrt(p2 / 6), B[9];
        for (int i = 0; i < 9; i++) B[i] = (a[i] - (i % 4 == 0 ? q : 0)) / p;
        double r = (B[0] * (B[4] * B[8] - B[5] * B[7]) - B[1] * (B[3] * B[8] - B[5] * B[6]) + B[2] * (B[3] * B[7] - B[4] * B[6])) / 2;
        double phi = acos(fmax(-1, fmin(1, r))) / 3;
        e[2] = q + 2 * p * cos(phi), e[0] = q + 2 * p * cos(phi + 2 * M_PI / 3), e[1] = 3 * q - e[0] - e[2];
    }
    for (int i = 0; i < 2; i++)
        for (int j = i + 1; j < 3; j++)
            if (e[j] < e[i]) {
                double t = e[i];
                e[i] = e[j], e[j] = t;
            }
}

static void save(const Cal *c, const Fit *f) {
    FILE *out = fopen(path, "w");
    if (!out) return;
    const float *P = mounts[c->mount];
    fprintf(out, "# xdesk: the magnetometer's mounting (its axes to the gyro's), its own offset (uT, its axes), the field where it was learned\n");
    fprintf(out, "mount %g %g %g %g %g %g %g %g %g offset %.2f %.2f %.2f field %.1f dip %.1f\n", P[0], P[1], P[2], P[3], P[4], P[5], P[6],
            P[7], P[8], c->b[0], c->b[1], c->b[2], hypotf(hypotf(f->F[0], f->F[1]), f->F[2]), dip_of(f->F) * DEG);
    fclose(out);
}

static void say(const char *text) {
    pthread_mutex_lock(&st_lock);
    snprintf(news, sizeof news, "%s", text);
    pthread_mutex_unlock(&st_lock);
}

static void *fit_thread(void *arg) {
    (void)arg;
    static Kept k[WINDOW];
    int chosen = -1, said_unclear = 0, misfits = 0;
    uint64_t saved_at = 0, now = 0;
    pthread_mutex_lock(&cal_lock);
    if (cal.valid) chosen = cal.mount;
    pthread_mutex_unlock(&cal_lock);
    for (;;) {
        usleep(FIT_EVERY_US);
        now += FIT_EVERY_US * 1000ull;
        pthread_mutex_lock(&ring_lock);
        int n = ring_n;
        for (int i = 0; i < n; i++) k[i] = ring[(ring_at - n + i + WINDOW) % WINDOW];
        pthread_mutex_unlock(&ring_lock);
        if (n < WINDOW / 2) continue;
        // How far the poses turned: 1 - the mean rotation's length, about each of three axes.
        double SR[9] = {0}, D[9], e[3];
        for (int i = 0; i < n; i++)
            for (int j = 0; j < 9; j++) SR[j] += k[i].r[j];
        for (int r = 0; r < 3; r++)
            for (int c = 0; c < 3; c++) {
                double s = 0;
                for (int j = 0; j < 3; j++) s += SR[j * 3 + r] * SR[j * 3 + c];
                D[r * 3 + c] = (r == c) - s / ((double)n * n);
            }
        eigen3(D, e);
        pthread_mutex_lock(&st_lock);
        st_turn = (float)e[1], st_tilt = (float)e[0];
        pthread_mutex_unlock(&st_lock);
        if (e[1] < MIN_TURN || e[0] < MIN_TILT) continue;

        pthread_mutex_lock(&cal_lock);
        Cal in_use = cal;
        pthread_mutex_unlock(&cal_lock);
        float b0[3] = {0, 0, 0};
        if (in_use.valid) memcpy(b0, in_use.b, sizeof b0);
        Fit best = {.residual = 1e9f}, second = {.residual = 1e9f}, f;
        int best_m = -1;
        for (int m = 0; m < mount_count; m++) {
            if (chosen >= 0 && m != chosen) continue;
            fit(k, n, SR, mounts[m], b0, &f);
            if (f.residual < best.residual) second = best, best = f, best_m = m;
            else if (f.residual < second.residual) second = f;
        }
        int good = best.residual <= MAX_RESIDUAL && best.spread <= MAX_SPREAD && best.horizontal >= MIN_HORIZONTAL;
        pthread_mutex_lock(&st_lock);
        st_spread = best.spread;
        pthread_mutex_unlock(&st_lock);
        if (chosen < 0) {
            if (!good || best.residual > CLEAR * second.residual) {
                if (!said_unclear++)
                    printf("mag: not sure yet how it's mounted (best fits to %.1f uT, the next to %.1f; heading spread %.1f deg)\n",
                           best.residual, second.residual, best.spread);
                continue;
            }
            chosen = best_m;
            const float *P = mounts[chosen];
            printf("mag: mounted [%g %g %g; %g %g %g; %g %g %g] to the gyro (fits to %.1f uT, the next way to %.1f)\n", P[0], P[1], P[2], P[3],
                   P[4], P[5], P[6], P[7], P[8], best.residual, second.residual);
        }
        Fit current = {0};
        if (in_use.valid) assess(k, n, mounts[in_use.mount], in_use.b, &current);
        misfits = in_use.valid && current.spread > 2 * MAX_SPREAD ? misfits + 1 : 0;
        if (!good) {
            // And the one in use: still right in these poses (not just for a moment)?
            if (misfits >= DROP_AFTER) {
                pthread_mutex_lock(&cal_lock);
                cal.valid = 0, cal.gen++;
                pthread_mutex_unlock(&cal_lock);
                chosen = -1, said_unclear = 0, misfits = 0;
                printf("mag: its offset no longer fits (heading spread %.1f deg): yaw not held until it's learned again\n", current.spread);
                say("Magnetometer: learning again (turn your head around)");
            }
            continue;
        }
        if (in_use.valid && in_use.mount == chosen && current.spread <= MAX_SPREAD && best.spread > BETTER * current.spread) continue;
        pthread_mutex_lock(&cal_lock);
        cal.valid = 1, cal.mount = chosen, cal.gen++;
        memcpy(cal.b, best.b, sizeof cal.b);
        Cal now_cal = cal;
        pthread_mutex_unlock(&cal_lock);
        printf("mag: offset %.1f %.1f %.1f uT; the room's field %.1f uT, %.0f deg below the horizon, %.1f across; heading spread %.2f deg, misfit %.1f uT\n",
               best.b[0], best.b[1], best.b[2], hypotf(hypotf(best.F[0], best.F[1]), best.F[2]), dip_of(best.F) * DEG, best.horizontal, best.spread,
               best.residual);
        if (!in_use.valid) say("Magnetometer: holding the room's yaw");
        if (!saved_at || now - saved_at >= SAVE_EVERY_NS) save(&now_cal, &best), saved_at = now;
    }
    return NULL;
}

void mag_init(const char *file) {
    snprintf(path, sizeof path, "%s", file);
    make_mounts();
    FILE *f = fopen(path, "r");
    if (f) {
        char line[512];
        float P[9], b[3];
        while (fgets(line, sizeof line, f))
            if (sscanf(line, "mount %f %f %f %f %f %f %f %f %f offset %f %f %f", &P[0], &P[1], &P[2], &P[3], &P[4], &P[5], &P[6], &P[7], &P[8],
                       &b[0], &b[1], &b[2]) == 12)
                for (int m = 0; m < mount_count; m++)
                    if (!memcmp(mounts[m], P, sizeof P)) {
                        cal.valid = 1, cal.mount = m, cal.gen = 1;
                        memcpy(cal.b, b, sizeof b);
                        printf("mag: offset %.1f %.1f %.1f uT from %s (checked again as the head turns)\n", b[0], b[1], b[2], path);
                    }
        fclose(f);
    }
    pthread_t t;
    pthread_create(&t, NULL, fit_thread, NULL);
    pthread_detach(t);
}

static void reset_anchor(void) {
    anchored = 0, anchor_n = 0, anchor_c = anchor_s = anchor_field = anchor_dip = 0;
    lost_since = 0;
    holding = 0;
}

void mag_turned(float yaw) {
    float c = cosf(yaw), s = sinf(yaw);
    pthread_mutex_lock(&ring_lock);
    for (int i = 0; i < ring_n; i++) {
        float *r = ring[(ring_at - ring_n + i + WINDOW) % WINDOW].r;
        for (int j = 0; j < 3; j++) {
            float x = r[j], z = r[6 + j];
            r[j] = c * x + s * z, r[6 + j] = c * z - s * x;
        }
    }
    pthread_mutex_unlock(&ring_lock);
    reset_anchor();
}

void mag_reset(void) {
    pthread_mutex_lock(&ring_lock);
    ring_n = 0;
    pthread_mutex_unlock(&ring_lock);
    reset_anchor();
    integral = 0; // the gyro's offset may have been measured again (on the desk)
}

int mag_holding(void) { return holding; }

/** Every KEEP_EVERY'th reading kept for the fit. */
static void keep(const float *m, const float *r) {
    if (++kept_count % KEEP_EVERY) return;
    pthread_mutex_lock(&ring_lock);
    memcpy(ring[ring_at].m, m, sizeof ring[ring_at].m);
    memcpy(ring[ring_at].r, r, sizeof ring[ring_at].r);
    ring_at = (ring_at + 1) % WINDOW;
    if (ring_n < WINDOW) ring_n++;
    pthread_mutex_unlock(&ring_lock);
}

float mag_sample(const float *m, const float *r, uint64_t ts) {
    if (!isfinite(m[0]) || !isfinite(m[1]) || !isfinite(m[2])) return 0;
    float dt = last_ts && ts > last_ts && ts - last_ts < 50000000ull ? (float)(ts - last_ts) / 1e9f : 0;
    last_ts = ts;
    pthread_mutex_lock(&cal_lock);
    Cal c = cal;
    pthread_mutex_unlock(&cal_lock);
    if (!c.valid) {
        keep(m, r);
        if (anchored || anchor_n) reset_anchor();
        return 0;
    }
    if (c.gen != seen_gen) seen_gen = c.gen, reset_anchor(); // a new offset: the heading taken again with it
    float h[3];
    world_field(m, r, mounts[c.mount], c.b, h);
    float strength = sqrtf(h[0] * h[0] + h[1] * h[1] + h[2] * h[2]), dip = dip_of(h), psi = heading_of(h);
    if (!anchored) {
        // The heading to hold, and the field's strength and dip here to tell a disturbed one by.
        keep(m, r);
        anchor_c += cos(psi), anchor_s += sin(psi), anchor_field += strength, anchor_dip += dip;
        if (++anchor_n < ANCHOR_READINGS) return 0;
        ref = (float)atan2(anchor_s, anchor_c), ref_field = (float)(anchor_field / anchor_n), ref_dip = (float)(anchor_dip / anchor_n);
        anchored = 1, holding = 1;
        printf("mag: holding the heading (field %.1f uT, %.0f deg below the horizon)\n", ref_field, ref_dip * DEG);
        return 0;
    }
    float e = wrap(psi - ref);
    if (fabsf(strength - ref_field) > FIELD_TOLERANCE * ref_field || fabsf(dip - ref_dip) > DIP_TOLERANCE || fabsf(e) > GATE) {
        pthread_mutex_lock(&st_lock);
        st_left_out++;
        pthread_mutex_unlock(&st_lock);
        if (!lost_since) {
            lost_since = ts;
        } else if (ts - lost_since > LOST_NS) {
            printf("mag: the field has looked different for 10 s (%.0f deg off, %.1f uT): its heading taken again\n", e * DEG, strength);
            reset_anchor();
        }
        return 0;
    }
    lost_since = 0;
    keep(m, r); // the fit learns only from readings believed: not from the phone put down by the glasses
    integral = clampf(integral + e * dt, -MAX_RATE / KI, MAX_RATE / KI);
    float rate = clampf(KP * e + KI * integral, -MAX_RATE, MAX_RATE);
    pthread_mutex_lock(&st_lock);
    st_error += (e - st_error) * fminf(1, dt / 2), st_rate = rate, st_used++; // the error over the last 2 s or so
    pthread_mutex_unlock(&st_lock);
    return -rate * dt;
}

void mag_status(char *out, int size) {
    pthread_mutex_lock(&st_lock);
    long used = st_used, left = st_left_out;
    st_used = st_left_out = 0;
    float error = st_error, rate = st_rate, turn = st_turn, tilt = st_tilt;
    pthread_mutex_unlock(&st_lock);
    pthread_mutex_lock(&cal_lock);
    int valid = cal.valid;
    pthread_mutex_unlock(&cal_lock);
    if (!valid)
        snprintf(out, size, "mag learning: turned %.0f%%, tilted %.0f%%", fminf(100, turn / MIN_TURN * 100), fminf(100, tilt / MIN_TILT * 100));
    else if (!holding)
        snprintf(out, size, "mag: taking the heading");
    else
        snprintf(out, size, "mag holds yaw: %+.1f deg off, turning %+.3f deg/s, %.0f%% left out", error * DEG, -rate * DEG,
                 used + left ? 100.0 * (double)left / (double)(used + left) : 0.0);
}

int mag_news(char *out, int size) {
    pthread_mutex_lock(&st_lock);
    int any = news[0] != 0;
    if (any) snprintf(out, size, "%s", news), news[0] = 0;
    pthread_mutex_unlock(&st_lock);
    return any;
}
