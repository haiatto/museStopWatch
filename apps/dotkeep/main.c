/*
 * りんご (dotkeep) v3: an experiment. Can the movement of the hand be
 * worked out from the sensor well enough to keep a picture still in the
 * air (like an LED sign that is waved)?
 *
 * The picture (a big apple on a grid) is fixed in the world. The screen
 * shows it moved by the opposite of the watch's own movement. When the
 * watch stops, the picture comes back to the center.
 *
 * v15: a is the difference from the sensor value at rest: "rest" follows
 * the sensor while still and is kept as it was while moving. Gravity is
 * not worked out (no gyro). The "up" vector below is no longer used for a.
 *
 * Eight ways to get the movement (blue button changes it; PIN at start):
 *   ACC  x = -a / w^2. For a swing back and forth this is the movement
 *        itself, with no delay and no drift; it is zero when still.
 *        w (the swing's speed) is measured from a and the INT result.
 *   INT  a integrated twice, leaking back to zero (INT_TAU, v17), and
 *        set to zero when still.
 *
 *   LAP  INT, with the place where the motion started as the center: the
 *        motion comes back there once a period (PER's period), so at the
 *        start + each period the movement is set back to zero. v23.
 *   PIN  the first, simple INT (a integrated twice, both leaking back to
 *        zero in PIN_TAU = 0.8 s, set to zero when still; a is the
 *        difference from the estimated up, as the early INT: v29).
 *        v30: what is left at each period start is taken as a constant
 *        bias in a and taken off from the next period on.
 *        When the motion repeats (PER's period),
 *        the place where it started is taken as the start of each period:
 *        at the start + each period, the movement is set back to zero
 *        (only that; v28 took out v26's removal of the speed's average).
 *        The mode at start.
 *   PER  for a motion that repeats (a circle, left-right, an arc, an 8):
 *        the period is found by how well the last 1 s of a fits itself
 *        moved back (0.15 to 1.5 s); the last period of a is split into
 *        waves of 1 to 4 times the base speed, and each wave's movement
 *        is -its a / (its speed)^2. a is the difference from rest (no
 *        gravity taken out). No integration, so no drift; the center is
 *        the middle of the motion. Centered when not repeating. v21.
 *   STR  RAW with a spring that stretches more the bigger the push is:
 *        the offset is RAW's times (1 + |a_xy| / STR_G). v19 (v18's BIG,
 *        which added up big movements, is gone).
 *   MAD  like INT, but a is the sensor minus gravity, with the direction
 *        of gravity from a Madgwick filter (gyro + accelerometer, the
 *        well-known orientation filter of drones). v16.
 *   RAW  the accelerometer itself, gravity not taken out: the picture is
 *        at the center only when the screen faces up. 200 px per g at
 *        gain x1.
 *
 * Touch: slide up/down = gain, tap = center now, hold 0.7 s = learn
 * the sensor again (hold the watch still).
 *
 * The screen is sent in bands of rows (one movement for the whole
 * frame), and the sensor is read between the bands.
 * The log has, every 5 s: sensor reads per second, the swing frequency
 * and the size of the movement in both ways.
 */
#include "msw_app.h"
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define G            9.80665f
#define RAD          0.017453292519943295f
#define CX           233
#define CY           233
#define SCR          466
#define PX_PER_M     (466.0f / 0.04445f)     /* the screen is 44.45 mm across */
#define BAND_ROWS    40
#define READ_MS      5u                     /* the firmware keeps a reading for 5 ms */
#define MAX_GAP_MS   100u
#define LONG_MS      700u
#define STAT_MS      5000u

#define UP_TAU_STILL 0.15f    /* s: up follows the accelerometer when still */
#define UP_TAU_MOVE  3.0f     /* s: and only a little while moving */
#define STILL_DEV    0.015f   /* the sensor within this of its 0.25 s average (g, 3 axes) ... */
#define STILL_WDEV   0.05f    /* ... the gyro within this of its average (rad/s) ... */
#define STILL_W      0.5f     /* ... and below this, the offset taken out (rad/s) */
#define AVG_TAU      0.25f
#define INT_TAU      2.0f     /* s: INT's leak back to zero (v17; was 0.8 s up to v12) */
#define STILL_S      0.10f    /* for this long: still */
#define W_TAU        0.7f     /* s: averaging for the swing speed */
#define F_MIN        1.0f     /* Hz */
#define F_MAX        6.0f
#define F_DEFAULT    2.5f

#define BG           MSW_RGB(8, 12, 20)
#define GRID         MSW_RGB(60, 72, 96)
#define WHITE        MSW_RGB(255, 255, 255)
#define GRAY         MSW_RGB(150, 160, 176)
#define YELLOW       MSW_RGB(255, 210, 60)
#define GREEN        MSW_RGB(80, 220, 110)
#define RED          MSW_RGB(232, 60, 50)
#define LEAF         MSW_RGB(80, 200, 90)
#define STEM         MSW_RGB(120, 80, 40)
#define SHINE        MSW_RGB(255, 160, 150)

#define WORLD_GRID   160      /* px of the picture between grid lines */
#define APPLE_R      40

enum { MODE_RAW, MODE_PIN, MODE_STR, MODE_PER, MODE_LAP, MODE_ACC, MODE_INT, MODE_MAD, MODES };
static const char *const MODE_NAME[MODES] = { "RAW", "PIN", "STR", "PER", "LAP", "ACC", "INT", "MAD" };
#define STR_G        0.3f     /* g: STR stretches RAW by 2 at this push, by 4.3 at 1 g */
/* v20: the blue button goes through RAW, STR (and PER, v21) only. ACC, INT
 * and MAD stay in the code (and are still worked out); set MODE_CYCLE to
 * MODES for all. */
#define MODE_CYCLE   2    /* v26: RAW and PIN only (the rest stay in the code) */
#define PIN_TAU      0.8f     /* s: PIN's leak back to zero */

/* PER: a kept at a steady 100 Hz. */
#define PER_HZ       100
#define PER_BUF      256
#define PER_MINL     15       /* shortest period, samples (0.15 s) */
#define PER_MAXL     150      /* longest (1.5 s) */
#define PER_WIN      100      /* samples compared to find the period (1 s) */
#define PER_K        4        /* waves: 1 to 4 times the base speed */
#define PER_MIN_R    0.5f     /* below this fit: not repeating */
#define PER_MIN_A    0.5f     /* m/s^2 rms: below this: not moving */
static float per_buf[PER_BUF][3];
static int per_head, per_count, per_since;
static float per_t;
static float per_P;           /* period, samples */
static float per_r;           /* how well it fits, 0..1 */
static float per_x[3];        /* the movement, m (worked out once a frame) */
static float pin_v[3], pin_x[3];               /* PIN: speed, movement (running) */
static float pin_t, pin_next;      /* s since the motion started; the next period start */
static bool pin_moving;
static int pin_n;                  /* times set back */
/* v30: PIN's bias. At each period start the movement should be back at zero;
 * what is left is taken as a constant bias in a. pin_uv/pin_ux run a bias of 1
 * through the same integration, so left / pin_ux = the bias (leak included). */
static float pin_bias[3];          /* m/s^2, taken off a */
static float pin_uv, pin_ux;       /* the same integration for a bias of 1 */
#define PIN_BIAS_GAIN 0.5f         /* part of each period's bias that is taken */
static float lap_v[3], lap_x[3];   /* LAP: speed, movement */
static float lap_t, lap_next;      /* s since the motion started; the next return */
static bool lap_moving;
static int lap_n;                  /* returns so far */
#define MAD_BETA     0.05f    /* Madgwick: how much the accelerometer corrects the gyro */
#define RAW_PX_PER_G 200.0f   /* RAW at gain x1 */

static msw_gfx_t *fb;
static int16_t row_half[466];      /* v34: half the round screen's width, each row */
static const uint8_t *pic;         /* v31: data/pic.565's pixels in flash, or NULL */
static int pic_w, pic_h;

/* Axes: x right, y up, z toward the viewer (right-handed). */
static float up[3];            /* accelerometer at rest, in g */
static float rest[3];          /* the sensor at the last rest, g (v15) */
static float up_len = 1.0f;    /* its length at rest as the sensor reads it (not exactly 1 g) */
static float wbias[3];         /* gyro offset, rad/s */
static float acc[3];           /* movement acceleration, m/s^2 */
static float raw[3];           /* the accelerometer as read, g (RAW) */
static float v[3], x[3];       /* INT */
static float mq[4] = { 1.0f, 0.0f, 0.0f, 0.0f };  /* MAD: the Madgwick quaternion */
static float macc[3], mad_v[3], mad_x[3];               /* MAD: acceleration, speed, movement */
static float e_a, e_x;         /* mean squares for the swing speed */
static float w2 = (6.2831853f * F_DEFAULT) * (6.2831853f * F_DEFAULT);
static float still_t;
static float still_dev, still_w;   /* shown on the screen */
static float a_avg[3], w_avg[3];
static bool have_avg;
static bool still;
static bool ready;
static float cal_a[3], cal_w[3];
static int cal_n;
static uint32_t cal_t0;

static int mode = MODE_PIN;   /* v24: PIN at start */
static float gain = 1.0f;
static uint32_t last_ms;

static bool touching, touch_long, sliding;
static uint32_t touch_down_ms;
static int touch_y0;
static float touch_gain0;
/* v38: the picture's size. A slide sideways changes it (right: bigger);
 * up and down is still the movement's scale. */
static float zoom = 1.0f;
#define ZOOM_MIN 0.25f
#define ZOOM_MAX 4.0f
static int touch_x0, slide_axis;   /* 1 up/down (gain), 2 sideways (zoom) */
static float touch_zoom0;
static volatile bool blue_pressed;

static uint32_t st_t0, st_n, st_gap;
/* Frame timing (v33): frames, and CPU cycles (240 MHz) drawing and sending. */
static uint32_t st_frames;
static uint64_t st_draw_cy, st_send_cy, st_read_cy, st_tick_cy;
static inline uint32_t cycles(void)
{
    uint32_t c;
    __asm__ volatile("rsr %0, ccount" : "=a"(c));
    return c;
}
static float st_acc_max, st_int_max;

static float norm3(const float a[3]) { return sqrtf(a[0]*a[0] + a[1]*a[1] + a[2]*a[2]); }
static int irnd(float f) { return (int)(f >= 0.0f ? f + 0.5f : f - 0.5f); }

static void start_learning(uint32_t now)
{
    ready = false;
    cal_n = 0;
    cal_t0 = now;
    memset(cal_a, 0, sizeof cal_a);
    memset(cal_w, 0, sizeof cal_w);
    memset(v, 0, sizeof v);
    memset(x, 0, sizeof x);
    memset(mad_v, 0, sizeof mad_v);
    memset(mad_x, 0, sizeof mad_x);
    memset(pin_v, 0, sizeof pin_v);
    memset(pin_x, 0, sizeof pin_x);
    memset(lap_v, 0, sizeof lap_v);
    memset(lap_x, 0, sizeof lap_x);
    lap_moving = false;
    memset(acc, 0, sizeof acc);
    e_a = e_x = 0.0f;
    have_avg = false;
}

static void center_now(void)
{
    memset(v, 0, sizeof v);
    memset(x, 0, sizeof x);
    memset(mad_v, 0, sizeof mad_v);
    memset(mad_x, 0, sizeof mad_x);
    memset(pin_v, 0, sizeof pin_v);
    memset(pin_x, 0, sizeof pin_x);
    memset(lap_v, 0, sizeof lap_v);
    memset(lap_x, 0, sizeof lap_x);
    lap_moving = false;
}

static bool read_imu(float a[3], float w[3])
{
    msw_imu_t m;
    if (!msw_imu(&m))
        return false;
    a[0] = m.ax;  a[1] = -m.ay;  a[2] = m.az;                 /* g */
    w[0] = RAD * m.gx;  w[1] = -RAD * m.gy;  w[2] = RAD * m.gz;  /* rad/s */
    return isfinite(a[0]) && isfinite(a[1]) && isfinite(a[2]) &&
           isfinite(w[0]) && isfinite(w[1]) && isfinite(w[2]);
}

/* Hold still for 1 s: up and the gyro offset. */
static void learn(const float a[3], const float w[3], uint32_t now)
{
    if (fabsf(norm3(a) - 1.0f) > 0.05f || norm3(w) > 0.15f) {
        start_learning(now);
        return;
    }
    ++cal_n;
    float k = 1.0f / (float)cal_n;
    for (int i = 0; i < 3; ++i) {
        cal_a[i] += k * (a[i] - cal_a[i]);
        cal_w[i] += k * (w[i] - cal_w[i]);
    }
    if ((uint32_t)(now - cal_t0) < 1000u || cal_n < 50)
        return;
    memcpy(up, cal_a, sizeof up);
    up_len = norm3(cal_a);
    memcpy(rest, cal_a, sizeof rest);
    {   /* MAD: start with the sensor's up as the world's up */
        float n = norm3(cal_a), ax = cal_a[0] / n, ay = cal_a[1] / n, az = cal_a[2] / n;
        float q[4] = { 1.0f + az, ay, -ax, 0.0f };
        float qn = sqrtf(q[0]*q[0] + q[1]*q[1] + q[2]*q[2]);
        if (qn < 1e-3f) { q[0] = 0.0f; q[1] = 1.0f; q[2] = 0.0f; qn = 1.0f; }
        for (int i = 0; i < 4; ++i) mq[i] = q[i] / qn;
    }
    memcpy(wbias, cal_w, sizeof wbias);
    still = true;
    still_t = STILL_S;
    ready = true;
    msw_log("learned: up %.3f %.3f %.3f g, gyro offset %.2f %.2f %.2f dps",
            up[0], up[1], up[2], wbias[0] / RAD, wbias[1] / RAD, wbias[2] / RAD);
}

/* Madgwick's IMU filter (gyro rad/s, accelerometer any unit). */
static void madgwick(float gx, float gy, float gz, float ax, float ay, float az, float dt)
{
    float q0 = mq[0], q1 = mq[1], q2 = mq[2], q3 = mq[3];
    float d0 = 0.5f * (-q1 * gx - q2 * gy - q3 * gz);
    float d1 = 0.5f * (q0 * gx + q2 * gz - q3 * gy);
    float d2 = 0.5f * (q0 * gy - q1 * gz + q3 * gx);
    float d3 = 0.5f * (q0 * gz + q1 * gy - q2 * gx);
    float an = sqrtf(ax * ax + ay * ay + az * az);
    if (an > 1e-6f) {
        ax /= an; ay /= an; az /= an;
        float q0q0 = q0 * q0, q1q1 = q1 * q1, q2q2 = q2 * q2, q3q3 = q3 * q3;
        float s0 = 4.0f * q0 * q2q2 + 2.0f * q2 * ax + 4.0f * q0 * q1q1 - 2.0f * q1 * ay;
        float s1 = 4.0f * q1 * q3q3 - 2.0f * q3 * ax + 4.0f * q0q0 * q1 - 2.0f * q0 * ay - 4.0f * q1
                 + 8.0f * q1 * q1q1 + 8.0f * q1 * q2q2 + 4.0f * q1 * az;
        float s2 = 4.0f * q0q0 * q2 + 2.0f * q0 * ax + 4.0f * q2 * q3q3 - 2.0f * q3 * ay - 4.0f * q2
                 + 8.0f * q2 * q1q1 + 8.0f * q2 * q2q2 + 4.0f * q2 * az;
        float s3 = 4.0f * q1q1 * q3 - 2.0f * q1 * ax + 4.0f * q2q2 * q3 - 2.0f * q2 * ay;
        float sn = sqrtf(s0 * s0 + s1 * s1 + s2 * s2 + s3 * s3);
        if (sn > 1e-9f) {
            d0 -= MAD_BETA * s0 / sn;
            d1 -= MAD_BETA * s1 / sn;
            d2 -= MAD_BETA * s2 / sn;
            d3 -= MAD_BETA * s3 / sn;
        }
    }
    q0 += d0 * dt; q1 += d1 * dt; q2 += d2 * dt; q3 += d3 * dt;
    float qn = sqrtf(q0 * q0 + q1 * q1 + q2 * q2 + q3 * q3);
    mq[0] = q0 / qn; mq[1] = q1 / qn; mq[2] = q2 / qn; mq[3] = q3 / qn;
}

static const float *per_at(int back)            /* back 0 = newest */
{
    return per_buf[(per_head - 1 - back + 2 * PER_BUF) % PER_BUF];
}

/* The period: the shift that makes the last PER_WIN samples fit best. */
static void per_find(void)
{
    if (per_count < PER_WIN + PER_MAXL + 2) {
        per_r = 0.0f;
        return;
    }
    float e0 = 0.0f;
    for (int j = 0; j < PER_WIN; ++j) {
        const float *p = per_at(j);
        e0 += p[0] * p[0] + p[1] * p[1] + p[2] * p[2];
    }
    if (e0 / PER_WIN < PER_MIN_A * PER_MIN_A) {
        per_r = 0.0f;
        return;
    }
    static float r[PER_MAXL + 2];
    float maxr = -1.0f;
    for (int L = PER_MINL - 1; L <= PER_MAXL + 1; ++L) {
        float s = 0.0f, e1 = 0.0f;
        for (int j = 0; j < PER_WIN; ++j) {
            const float *p = per_at(j), *q = per_at(j + L);
            s += p[0] * q[0] + p[1] * q[1] + p[2] * q[2];
            e1 += q[0] * q[0] + q[1] * q[1] + q[2] * q[2];
        }
        r[L] = s / sqrtf(e0 * e1 + 1e-12f);
        if (L >= PER_MINL && L <= PER_MAXL && r[L] > maxr)
            maxr = r[L];
    }
    /* The first peak near the best one (not twice the period). */
    int bl = 0;
    for (int L = PER_MINL; L <= PER_MAXL; ++L)
        if (r[L] >= r[L - 1] && r[L] >= r[L + 1] && r[L] >= 0.85f * maxr) {
            bl = L;
            break;
        }
    if (!bl) {
        per_r = 0.0f;
        return;
    }
    float y0 = r[bl - 1], y1 = r[bl], y2 = r[bl + 1];
    float den = y0 - 2.0f * y1 + y2;
    float off = den < -1e-6f ? 0.5f * (y0 - y2) / den : 0.0f;
    if (off > 0.5f) off = 0.5f;
    if (off < -0.5f) off = -0.5f;
    per_P = (float)bl + off;
    per_r = y1;
}

/* The movement now from the last period: each wave's a / (its speed)^2. */
static void per_position(void)
{
    if (per_r < PER_MIN_R || per_P < (float)PER_MINL) {
        memset(per_x, 0, sizeof per_x);
        return;
    }
    int n = (int)(per_P + 0.5f);
    float ws = 6.2831853f / per_P;                 /* rad per sample */
    float omega = ws * (float)PER_HZ;              /* rad/s */
    float out[3] = { 0.0f, 0.0f, 0.0f };
    for (int k = 1; k <= PER_K; ++k) {
        float c[3] = { 0.0f, 0.0f, 0.0f };
        /* cos(k ws j) by turning a unit vector, not cosf each time */
        float cr = cosf(k * ws), sr = sinf(k * ws), cj = 1.0f, sj = 0.0f;
        for (int j = 0; j < n; ++j) {
            const float *p = per_at(j);
            c[0] += p[0] * cj;
            c[1] += p[1] * cj;
            c[2] += p[2] * cj;
            float nc = cj * cr - sj * sr;
            sj = sj * cr + cj * sr;
            cj = nc;
        }
        float kw = (float)k * omega;
        float f = -2.0f / ((float)n * kw * kw);
        for (int i = 0; i < 3; ++i)
            out[i] += c[i] * f;
    }
    memcpy(per_x, out, sizeof per_x);
}

static void track(const float a[3], const float w0[3], float dt)
{
    float w[3] = { w0[0] - wbias[0], w0[1] - wbias[1], w0[2] - wbias[2] };

    /* Up is fixed in the world: in the watch's axes it turns by -w. */
    float c[3] = { w[1]*up[2] - w[2]*up[1], w[2]*up[0] - w[0]*up[2], w[0]*up[1] - w[1]*up[0] };
    for (int i = 0; i < 3; ++i)
        up[i] -= c[i] * dt;

    /* Still: the sensor hardly changes. v10 used the difference from up,
     * but a wrong gyro offset keeps up a little off; then it was never
     * still, and the offset was never learned again (d stayed 0.025 g on
     * a desk). Now: the change from the readings' own 0.25 s average. */
    float an = norm3(a), wn = norm3(w);
    if (!have_avg) {
        memcpy(a_avg, a, sizeof a_avg);
        memcpy(w_avg, w0, sizeof w_avg);
        have_avg = true;
    }
    float kavg = dt / (AVG_TAU + dt);
    float da[3], dw[3];
    for (int i = 0; i < 3; ++i) {
        a_avg[i] += kavg * (a[i] - a_avg[i]);
        w_avg[i] += kavg * (w0[i] - w_avg[i]);
        da[i] = a[i] - a_avg[i];
        dw[i] = w0[i] - w_avg[i];
    }
    still_dev = norm3(da);
    still_w = norm3(dw);
    bool quiet = still_dev < STILL_DEV && still_w < STILL_WDEV && wn < STILL_W;
    still_t = quiet ? still_t + dt : 0.0f;
    still = still_t >= STILL_S;

    /* Pull up to the accelerometer; strongly when still. */
    float tau = still ? UP_TAU_STILL : UP_TAU_MOVE;
    float k = dt / (tau + dt);
    if (fabsf(an - 1.0f) < 0.3f)
        for (int i = 0; i < 3; ++i)
            up[i] += k * (a[i] - up[i]);
    /* v12: keep the length the sensor shows at rest. v11 made it exactly
     * 1 g; the sensor reads about 0.99 to 1.01 g, and the difference was
     * a false acceleration along gravity that INT moved the picture by. */
    if (still)
        up_len += (dt / (1.0f + dt)) * (an - up_len);
    float un = norm3(up);
    if (un > 0.5f)
        for (int i = 0; i < 3; ++i)
            up[i] *= up_len / un;

    /* The gyro offset, slowly, when still. */
    if (still)
        for (int i = 0; i < 3; ++i)
            wbias[i] += (dt / (2.0f + dt)) * (w0[i] - wbias[i]);

    /* The movement's acceleration: the difference from the sensor at
     * rest (v15). While still, rest follows the sensor (0.15 s); while
     * moving, it stays. */
    if (still)
        for (int i = 0; i < 3; ++i)
            rest[i] += (dt / (0.15f + dt)) * (a[i] - rest[i]);
    for (int i = 0; i < 3; ++i)
        acc[i] = (a[i] - rest[i]) * G;

    /* INT: twice integrated, with a weak leak back to zero (v17: INT_TAU;
     * v13 had none, v12 had 0.8 s). */
    float leak = dt / INT_TAU;
    for (int i = 0; i < 3; ++i) {
        v[i] += acc[i] * dt;
        v[i] -= v[i] * leak;
        x[i] += v[i] * dt;
        x[i] -= x[i] * leak;
    }
    if (still) {
        float d = dt / (0.15f + dt);
        for (int i = 0; i < 3; ++i) {
            v[i] = 0.0f;
            x[i] -= x[i] * d;
        }
    }

    /* MAD: gravity from the Madgwick filter, taken out; then as INT. */
    madgwick(w[0], w[1], w[2], a[0], a[1], a[2], dt);
    {
        float q0 = mq[0], q1 = mq[1], q2 = mq[2], q3 = mq[3];
        float gv[3] = { 2.0f * (q1 * q3 - q0 * q2), 2.0f * (q0 * q1 + q2 * q3),
                        q0 * q0 - q1 * q1 - q2 * q2 + q3 * q3 };   /* the world's up, in the watch's axes */
        for (int i = 0; i < 3; ++i) {
            macc[i] = (a[i] - up_len * gv[i]) * G;
            mad_v[i] += macc[i] * dt;
            mad_x[i] += mad_v[i] * dt;
        }
        if (still) {
            float d = dt / (0.15f + dt);
            for (int i = 0; i < 3; ++i) {
                mad_v[i] = 0.0f;
                mad_x[i] -= mad_x[i] * d;
            }
        }
    }

    /* LAP: as INT; back to zero at the start + each period. */
    for (int i = 0; i < 3; ++i) {
        lap_v[i] += acc[i] * dt;
        lap_v[i] -= lap_v[i] * leak;
        lap_x[i] += lap_v[i] * dt;
        lap_x[i] -= lap_x[i] * leak;
    }
    if (still) {
        float d = dt / (0.15f + dt);
        for (int i = 0; i < 3; ++i) {
            lap_v[i] = 0.0f;
            lap_x[i] -= lap_x[i] * d;
        }
        lap_moving = false;
    } else {
        if (!lap_moving) {          /* the motion starts here */
            lap_moving = true;
            lap_t = 0.0f;
            lap_next = 0.0f;
            lap_n = 0;
        }
        lap_t += dt;
        if (per_r >= PER_MIN_R && per_P >= (float)PER_MINL) {
            float P = per_P / (float)PER_HZ;
            if (lap_next <= 0.0f)   /* the first return we know of */
                lap_next = P * floorf(lap_t / P + 1.0f);
            if (lap_t >= lap_next) {
                memset(lap_x, 0, sizeof lap_x);
                lap_next += P;
                ++lap_n;
            }
        }
    }

    /* PIN: the first, simple INT (leak PIN_TAU). */
    float pleak = dt / PIN_TAU;
    for (int i = 0; i < 3; ++i) {
        float pa = (a[i] - up[i]) * G - pin_bias[i];   /* v29: estimated up; v30: bias off */
        pin_v[i] += pa * dt;
        pin_v[i] -= pin_v[i] * pleak;
        pin_x[i] += pin_v[i] * dt;
        pin_x[i] -= pin_x[i] * pleak;
    }
    pin_uv += dt;                   /* v30: the same, for a bias of 1 */
    pin_uv -= pin_uv * pleak;
    pin_ux += pin_uv * dt;
    pin_ux -= pin_ux * pleak;
    if (still) {
        float d = dt / (0.15f + dt);
        for (int i = 0; i < 3; ++i) {
            pin_v[i] = 0.0f;
            pin_x[i] -= pin_x[i] * d;
        }
        pin_uv = pin_ux = 0.0f;
        pin_moving = false;
    } else {
        if (!pin_moving) {          /* the motion starts here: a period starts */
            pin_moving = true;
            pin_t = 0.0f;
            pin_next = 0.0f;
            pin_n = 0;
            memset(pin_bias, 0, sizeof pin_bias);
            pin_uv = pin_ux = 0.0f;
        }
        pin_t += dt;
        if (per_r >= PER_MIN_R && per_P >= (float)PER_MINL) {
            float P = per_P / (float)PER_HZ;
            if (pin_next <= 0.0f)   /* the first period start we know of */
                pin_next = P * floorf(pin_t / P + 1.0f);
            if (pin_t >= pin_next) {
                /* v30: what is left after a full period is the bias's part.
                 * The first set back comes after a part of a period: skip it. */
                if (pin_n > 0 && pin_ux > 1e-4f)
                    for (int i = 0; i < 3; ++i)
                        pin_bias[i] += PIN_BIAS_GAIN * pin_x[i] / pin_ux;
                memset(pin_x, 0, sizeof pin_x);
                pin_ux = 0.0f;
                pin_next += P;
                ++pin_n;
            }
        }
    }

    /* PER: keep a at 100 Hz; look for the period every 0.1 s. */
    per_t += dt;
    while (per_t >= 1.0f / PER_HZ) {
        per_t -= 1.0f / PER_HZ;
        memcpy(per_buf[per_head], acc, sizeof per_buf[0]);
        per_head = (per_head + 1) % PER_BUF;
        if (per_count < PER_BUF)
            ++per_count;
        if (++per_since >= PER_HZ / 10) {
            per_since = 0;
            per_find();
        }
    }

    /* The swing speed: w^2 = |a| / |x| on average. */
    float ka = dt / (W_TAU + dt);
    e_a += ka * ((acc[0]*acc[0] + acc[1]*acc[1]) - e_a);
    e_x += ka * ((x[0]*x[0] + x[1]*x[1]) - e_x);
    if (e_a > 0.5f * 0.5f && e_x > 1e-8f) {
        float wmin = 6.2831853f * F_MIN, wmax = 6.2831853f * F_MAX;
        float ww = sqrtf(sqrtf(e_a / e_x));
        if (ww < wmin) ww = wmin;
        if (ww > wmax) ww = wmax;
        w2 += ka * (ww * ww - w2);
    }
}

/* Read the sensor and move the estimate on. */
static void sample(void)
{
    uint32_t now = msw_millis();
    uint32_t el = now - last_ms;
    if (el < READ_MS)
        return;
    last_ms = now;
    float a[3], w[3];
    if (!read_imu(a, w))
        return;
    memcpy(raw, a, sizeof raw);

    if (st_n == 0u) {
        st_t0 = now;
        st_gap = 0u;
        st_acc_max = st_int_max = 0.0f;
    }
    ++st_n;
    if (el > st_gap)
        st_gap = el;

    if (!ready)
        learn(a, w, now);
    else if (el <= MAX_GAP_MS)
        track(a, w, (float)el * 0.001f);

    float xa = hypotf(acc[0], acc[1]) / w2, xi = hypotf(x[0], x[1]);
    if (xa > st_acc_max) st_acc_max = xa;
    if (xi > st_int_max) st_int_max = xi;

    if ((uint32_t)(now - st_t0) >= STAT_MS) {
        msw_log("%lu reads/s, gap %lu ms, %s x%.2f, period %.2f s fit %.2f, up %.4f g",
                (unsigned long)(st_n * 1000u / (now - st_t0)), (unsigned long)st_gap,
                MODE_NAME[mode], gain, per_P / PER_HZ, per_r, up_len);
        msw_log("PIN bias %+.3f %+.3f %+.3f m/s2", pin_bias[0], pin_bias[1], pin_bias[2]);
        if (st_frames)
            msw_log("%lu.%lu fps, draw %.1f, send %.1f, read %.1f, tick %.1f ms a frame",
                    (unsigned long)(st_frames * 1000u / (now - st_t0)),
                    (unsigned long)(st_frames * 10000u / (now - st_t0) % 10u),
                    (double)st_draw_cy / st_frames / 240000.0, (double)st_send_cy / st_frames / 240000.0,
                    (double)st_read_cy / st_frames / 240000.0, (double)st_tick_cy / st_frames / 240000.0);
        st_frames = 0u;
        st_draw_cy = st_send_cy = st_read_cy = st_tick_cy = 0u;
        st_n = 0u;
    }
}

/* The watch's movement now, in m (x right, y up). */
/* z is only shown as a number (the picture uses x and y). */
static void movement(float *mx, float *my, float *mz)
{
    if (mode == MODE_ACC) {
        *mx = -acc[0] / w2;
        *my = -acc[1] / w2;
        *mz = -acc[2] / w2;
    } else if (mode == MODE_LAP) {
        *mx = lap_x[0];
        *my = lap_x[1];
        *mz = lap_x[2];
    } else if (mode == MODE_PIN) {
        *mx = pin_x[0];
        *my = pin_x[1];
        *mz = pin_x[2];
    } else if (mode == MODE_PER) {
        *mx = per_x[0];
        *my = per_x[1];
        *mz = per_x[2];
    } else if (mode == MODE_STR) {
        float k = RAW_PX_PER_G / PX_PER_M;
        float s = 1.0f + hypotf(raw[0], raw[1]) / STR_G;
        *mx = -raw[0] * s * k;
        *my = -raw[1] * s * k;
        *mz = -raw[2] * k;
    } else if (mode == MODE_MAD) {
        *mx = mad_x[0];
        *my = mad_x[1];
        *mz = mad_x[2];
    } else if (mode == MODE_INT) {
        *mx = x[0];
        *my = x[1];
        *mz = x[2];
    } else {
        /* RAW: the accelerometer itself, gravity left in. The picture
         * moves RAW_PX_PER_G px per g, the same way as ACC (with a). */
        *mx = -raw[0] * (RAW_PX_PER_G / PX_PER_M);
        *my = -raw[1] * (RAW_PX_PER_G / PX_PER_M);
        *mz = -raw[2] * (RAW_PX_PER_G / PX_PER_M);
    }
}

/* ---- drawing, one band of rows at a time ---------------------------------- */

static int band_y0, band_y1;

static void hspan(int x0, int x1, int y, uint16_t c)
{
    if (y < band_y0 || y >= band_y1) return;
    if (x0 < 0) x0 = 0;
    if (x1 > SCR) x1 = SCR;
    if (x1 > x0) msw_gfx_fill_rect(fb, x0, y, x1 - x0, 1, c);
}

static void disc(float cx, float cy, float r, uint16_t c)
{
    int y0 = (int)floorf(cy - r), y1 = (int)ceilf(cy + r);
    if (y0 < band_y0) y0 = band_y0;
    if (y1 > band_y1) y1 = band_y1;
    for (int y = y0; y < y1; ++y) {
        float dy = (float)y + 0.5f - cy;
        float d = r * r - dy * dy;
        if (d <= 0.0f) continue;
        float h = sqrtf(d);
        hspan(irnd(cx - h), irnd(cx + h), y, c);
    }
}

static void band_text(int y, const char *s, uint16_t c, int size)
{
    if (y + 20 <= band_y0 || y >= band_y1) return;
    msw_gfx_text(fb, CX - msw_text_width(s, size) / 2, y, s, c, size);
}

/* One frame is drawn with the movement taken at its start, so the
 * bands of a frame fit together (v5: each band had its own, and the
 * picture broke into pieces while moving). */
static float fr_mx, fr_my, fr_mz, fr_ax, fr_ay, fr_dev, fr_w;
static bool fr_still;
static float fr_P, fr_r;

static void band_texts(void);

static void draw_band(int y0, int y1)
{
    band_y0 = y0;
    band_y1 = y1;
    if (!ready && mode != MODE_RAW && mode != MODE_STR) {   /* RAW and STR need no learning */
        msw_gfx_fill_rect(fb, 0, y0, SCR, y1 - y0, BG);
        band_text(180, "じっとしていて", WHITE, 0);
        char s[32];
        snprintf(s, sizeof s, "%d / 1000 ms", (int)(msw_millis() - cal_t0));
        band_text(210, s, GRAY, 16);
        return;
    }

    float mx = fr_mx, my = fr_my;
    float S = PX_PER_M * gain;
    float ox = (float)CX - mx * S;     /* the picture's center on the screen */
    float oy = (float)CY + my * S;

    /* v34: each row only inside the round screen, and each pixel once: the
     * picture where it is, the background and grid only around it. */
    int px0 = irnd(ox) - pic_w / 2, py0 = irnd(oy) - pic_h / 2;
    int gx0 = irnd(ox) - (int)floorf(ox / WORLD_GRID) * WORLD_GRID;   /* a grid line x */
    for (int y = y0; y < y1; ++y) {
        int L = CX - row_half[y], R = CX + row_half[y];
        int ia = R, ib = R;                  /* the picture's part of the row */
        int py = y - py0;
        if (pic && py >= 0 && py < pic_h) {
            ia = px0 > L ? px0 : L;
            ib = px0 + pic_w < R ? px0 + pic_w : R;
            if (ib <= ia) ia = ib = R;
            else memcpy(&fb->px[y * fb->stride + ia], pic + ((size_t)py * pic_w + (ia - px0)) * 2u,
                        (size_t)(ib - ia) * 2u);
        }
        float fy = ((float)y - oy) / WORLD_GRID;
        float fr = fy - floorf(fy);
        bool line = fr * WORLD_GRID < 1.5f || (1.0f - fr) * WORLD_GRID < 1.5f;
        for (int part = 0; part < 2; ++part) {
            int a = part ? ib : L, b = part ? R : ia;
            if (b <= a) continue;
            uint16_t *row = &fb->px[y * fb->stride];
            if (line) { for (int x = a; x < b; ++x) row[x] = GRID; continue; }
            for (int x = a; x < b; ++x) row[x] = BG;
            int g = a - ((a - gx0) % WORLD_GRID + WORLD_GRID) % WORLD_GRID;   /* a line at or left of a */
            for (; g - 1 < b; g += WORLD_GRID)
                for (int x = g - 1; x <= g + 1; ++x)
                    if (x >= a && x < b) row[x] = GRID;
        }
    }

    if (!pic) for (int y = y0; y < y1; ++y) {
        float dy = (float)y - (oy - APPLE_R * 1.15f);
        if (dy >= 0.0f && dy < APPLE_R * 0.45f)
            hspan(irnd(ox - APPLE_R * 0.07f + dy * 0.1f), irnd(ox + APPLE_R * 0.07f + dy * 0.1f), y, STEM);
    }
    if (!pic) {
        disc(ox + APPLE_R * 0.45f, oy - APPLE_R * 1.05f, APPLE_R * 0.30f, LEAF);
        disc(ox, oy, APPLE_R, RED);
        disc(ox - APPLE_R * 0.35f, oy - APPLE_R * 0.35f, APPLE_R * 0.22f, SHINE);
    }

    /* The movement's acceleration, fixed on the screen (1 g = 90 px). */
    disc((float)CX + fr_ax / G * 90.0f, (float)CY - fr_ay / G * 90.0f, 7.0f, YELLOW);

    band_texts();
}

/* The two lines of text (into the bands set in band_y0 .. band_y1). */
static void band_texts(void)
{
    char s[64];
    snprintf(s, sizeof s, "%s x%+d y%+d z%+d mm", MODE_NAME[mode],
             irnd(fr_mx * 1000.0f), irnd(fr_my * 1000.0f), irnd(fr_mz * 1000.0f));
    band_text(70, s, WHITE, 16);
    if (pic) {                        /* v38 */
        snprintf(s, sizeof s, "zoom x%.2f", zoom);
        band_text(96, s, GRAY, 14);
    }
    if (mode == MODE_LAP || mode == MODE_PIN)
        snprintf(s, sizeof s, "period %.2fs fit %.2f%s back %d", fr_P / PER_HZ, fr_r,
                 fr_r < PER_MIN_R ? " (no)" : "", mode == MODE_PIN ? pin_n : lap_n);
    else if (mode == MODE_PER)
        snprintf(s, sizeof s, "period %.2fs  fit %.2f%s  x%.2f", fr_P / PER_HZ, fr_r,
                 fr_r < PER_MIN_R ? " (no)" : "", gain);
    else
        snprintf(s, sizeof s, "%.1fHz x%.2f %s d%.3fg w%.2f", sqrtf(w2) / 6.2831853f, gain,
                 fr_still ? "STILL" : "MOVE", fr_dev, fr_w);
    /* PIN: green while the period is found (v27) */
    band_text(380, s, mode == MODE_PIN && fr_r >= PER_MIN_R ? GREEN : YELLOW, 14);
}

/* v37: with a picture, the rows go to the screen straight from it
 * (msw_fb_present_rows, API 6): the picture, the grid around it and the
 * yellow dot are made row by row; the text is drawn into the frame buffer
 * once a frame and its pixels taken from there. All in whole pixels, worked
 * out once a frame, as the row function runs on the screen's send task. */
#define TEXT_Y0 68
#define TEXT_Y1 (TEXT_Y0 + 50)   /* v38: and the zoom line below */
#define TEXT2_Y0 378
#define TEXT2_Y1 (TEXT2_Y0 + 24)
#define DOT_R 7
static struct {
    int px0, py0;          /* the picture's top left on the screen */
    int dw, dh;            /* v38: its size on the screen (zoom) */
    int32_t inv;           /* v38: picture pixels per screen pixel, 16.16 */
    int gx0, gy0;          /* a grid line's x and y */
    int dx, dy;            /* the yellow dot's center */
} rw;
static int8_t dot_half[2 * DOT_R + 1];

static void fill_row(uint16_t *row, int y, int x, int w, void *user)
{
    (void)user;
    int x2 = x + w;
    int ia = x2, ib = x2;                      /* the picture's part of the row */
    int sy = y - rw.py0;
    if (sy >= 0 && sy < rw.dh) {
        ia = rw.px0 > x ? rw.px0 : x;
        ib = rw.px0 + rw.dw < x2 ? rw.px0 + rw.dw : x2;
        if (ib <= ia) {
            ia = ib = x2;
        } else if (rw.inv == 65536) {          /* x1: a straight copy */
            memcpy(row + (ia - x), pic + ((size_t)sy * pic_w + (ia - rw.px0)) * 2u, (size_t)(ib - ia) * 2u);
        } else {                               /* v38: the nearest picture pixel */
            int py = (int)(((int64_t)sy * rw.inv) >> 16);
            if (py >= pic_h) py = pic_h - 1;
            const uint8_t *src = pic + (size_t)py * pic_w * 2u;
            uint32_t u = (uint32_t)(ia - rw.px0) * (uint32_t)rw.inv;
            uint16_t *out = row + (ia - x);
            if (((uintptr_t)src & 1u) == 0) {
                const uint16_t *s16 = (const uint16_t *)src;
                for (int i = ia; i < ib; ++i, u += (uint32_t)rw.inv) {
                    int px = (int)(u >> 16);
                    *out++ = s16[px < pic_w ? px : pic_w - 1];
                }
            } else {
                for (int i = ia; i < ib; ++i, u += (uint32_t)rw.inv) {
                    int px = (int)(u >> 16);
                    if (px >= pic_w) px = pic_w - 1;
                    *out++ = (uint16_t)(src[px * 2] | src[px * 2 + 1] << 8);
                }
            }
        }
    }
    int d = ((y - rw.gy0) % WORLD_GRID + WORLD_GRID) % WORLD_GRID;
    bool line = d <= 1 || d >= WORLD_GRID - 1;
    for (int part = 0; part < 2; ++part) {
        int a = part ? ib : x, b = part ? x2 : ia;
        if (b <= a) continue;
        if (line) { for (int i = a; i < b; ++i) row[i - x] = GRID; continue; }
        for (int i = a; i < b; ++i) row[i - x] = BG;
        int g = a - ((a - rw.gx0) % WORLD_GRID + WORLD_GRID) % WORLD_GRID;
        for (; g - 1 < b; g += WORLD_GRID)
            for (int i = g - 1; i <= g + 1; ++i)
                if (i >= a && i < b) row[i - x] = GRID;
    }
    int dyy = y - rw.dy;
    if (dyy >= -DOT_R && dyy <= DOT_R) {
        int h = dot_half[dyy + DOT_R];
        for (int i = rw.dx - h; i <= rw.dx + h; ++i)
            if (i >= x && i < x2) row[i - x] = YELLOW;
    }
    if ((y >= TEXT_Y0 && y < TEXT_Y1) || (y >= TEXT2_Y0 && y < TEXT2_Y1)) {
        const uint16_t *t = &fb->px[y * fb->stride];
        for (int i = x; i < x2; ++i)
            if (t[i] != BG) row[i - x] = t[i];
    }
}

static void draw_rows(void)
{
    float S = PX_PER_M * gain;
    float ox = (float)CX - fr_mx * S, oy = (float)CY + fr_my * S;
    rw.dw = irnd((float)pic_w * zoom);
    rw.dh = irnd((float)pic_h * zoom);
    if (rw.dw < 1) rw.dw = 1;
    if (rw.dh < 1) rw.dh = 1;
    rw.inv = zoom == 1.0f ? 65536 : (int32_t)(65536.0f / zoom);
    rw.px0 = irnd(ox) - rw.dw / 2;
    rw.py0 = irnd(oy) - rw.dh / 2;
    rw.gx0 = irnd(ox);
    rw.gy0 = irnd(oy);
    rw.dx = irnd((float)CX + fr_ax / G * 90.0f);
    rw.dy = irnd((float)CY - fr_ay / G * 90.0f);
    uint32_t c0 = cycles();
    msw_gfx_fill_rect(fb, 0, TEXT_Y0, SCR, TEXT_Y1 - TEXT_Y0, BG);
    msw_gfx_fill_rect(fb, 0, TEXT2_Y0, SCR, TEXT2_Y1 - TEXT2_Y0, BG);
    band_y0 = 0;
    band_y1 = SCR;
    band_texts();
    st_draw_cy += cycles() - c0;
    for (int y = 0; y < SCR; y += BAND_ROWS) {
        int h = SCR - y < BAND_ROWS ? SCR - y : BAND_ROWS;
        uint32_t cs = cycles();
        sample();
        uint32_t c1 = cycles();
        st_read_cy += c1 - cs;
        int near = y + h <= CY ? y + h - 1 : y >= CY ? y : CY;
        int half = row_half[near];
        msw_fb_present_rows(CX - half, y, 2 * half, h, fill_row, NULL);
        st_send_cy += cycles() - c1;
    }
}

static void draw(void)
{
    sample();
    if (mode == MODE_PER)
        per_position();
    movement(&fr_mx, &fr_my, &fr_mz);
    fr_ax = mode == MODE_MAD ? macc[0] : acc[0];
    fr_ay = mode == MODE_MAD ? macc[1] : acc[1];
    fr_dev = still_dev;
    fr_w = still_w;
    fr_still = still;
    fr_P = per_P;
    fr_r = per_r;
    if (pic && (ready || mode == MODE_RAW || mode == MODE_STR)) {
        draw_rows();
        ++st_frames;
        return;
    }
    for (int y = 0; y < SCR; y += BAND_ROWS) {
        int h = SCR - y < BAND_ROWS ? SCR - y : BAND_ROWS;
        uint32_t cs = cycles();
        sample();
        uint32_t c0 = cycles();
        st_read_cy += c0 - cs;
        draw_band(y, y + h);
        uint32_t c1 = cycles();
        int near = y + h <= CY ? y + h - 1 : y >= CY ? y : CY;
        int half = row_half[near];
        msw_fb_present_rect(CX - half, y, 2 * half, h);
        st_draw_cy += c1 - c0;
        st_send_cy += cycles() - c1;
    }
    ++st_frames;
}

static void button(int b, bool down, void *user)
{
    (void)user;
    if (b == MSW_BUTTON_BLUE && down)
        blue_pressed = true;
}

static void tick(uint32_t dt_ms, void *user)
{
    (void)dt_ms;
    (void)user;
    uint32_t now = msw_millis();
    uint32_t tc0 = cycles();

    int tx, ty;
    bool t = msw_touch(&tx, &ty);
    if (t && !touching) {
        touch_down_ms = now;
        touch_long = false;
        sliding = false;
        touch_y0 = ty;
        touch_gain0 = gain;
        touch_x0 = tx;
        touch_zoom0 = zoom;
        slide_axis = 0;
    }
    if (t) {
        int ddx = tx - touch_x0, ddy = ty - touch_y0;
        if (!sliding && (ddx > 10 || ddx < -10 || ddy > 10 || ddy < -10)) {
            sliding = true;
            slide_axis = (ddx > 0 ? ddx : -ddx) > (ddy > 0 ? ddy : -ddy) ? 2 : 1;
        }
        if (sliding && slide_axis == 1) {
            float g = touch_gain0 * expf((float)(touch_y0 - ty) * 0.006f);
            gain = g < 0.1f ? 0.1f : g > 4.0f ? 4.0f : g;
        } else if (sliding) {
            float z = touch_zoom0 * expf((float)ddx * 0.006f);
            zoom = z < ZOOM_MIN ? ZOOM_MIN : z > ZOOM_MAX ? ZOOM_MAX : z;
        } else if (!touch_long && (uint32_t)(now - touch_down_ms) >= LONG_MS) {
            touch_long = true;
            start_learning(now);
        }
    }
    if (!t && touching && !touch_long && !sliding)
        center_now();
    touching = t;

    if (blue_pressed) {
        blue_pressed = false;
        mode = (mode + 1) % MODE_CYCLE;
        msw_log("mode %s", MODE_NAME[mode]);
    }

    draw();
    st_tick_cy += cycles() - tc0;   /* the whole tick */
}

int app_main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    fb = msw_fb();
    for (int i = -DOT_R; i <= DOT_R; ++i)   /* v37 */
        dot_half[i + DOT_R] = (int8_t)sqrtf((float)(DOT_R * DOT_R - i * i));
    for (int y = 0; y < SCR; ++y) {       /* v34 */
        float dy = (float)y + 0.5f - (float)CY;
        int h = (int)sqrtf(233.0f * 233.0f - dy * dy) + 2;
        row_half[y] = (int16_t)(h > CX ? CX : h);
    }
    {
        size_t n = 0;
        const uint8_t *d = (const uint8_t *)msw_app_data("pic.565", &n);   /* not always aligned */
        if (d && n >= 4) {
            int w = d[0] | d[1] << 8, h = d[2] | d[3] << 8;
            if (w > 0 && h > 0 && n >= 4u + (size_t)w * (size_t)h * 2u) {
                pic = d + 4; pic_w = w; pic_h = h;
                /* v35: a copy in PSRAM (faster to read than flash); the
                 * runtime frees it when the app ends. */
                size_t bytes = (size_t)w * (size_t)h * 2u;
                uint8_t *m = malloc(bytes);
                if (m) { memcpy(m, pic, bytes); pic = m; }
                msw_log("picture %dx%d in %s", w, h, m ? "PSRAM" : "flash");
            }
        }
    }
    if (!fb)
        return -1;
    int tx, ty;
    touching = msw_touch(&tx, &ty);
    touch_long = touching;
    last_ms = msw_millis();
    start_learning(last_ms);
    msw_set_fps(60);
    msw_on_button(button, NULL);
    msw_on_tick(tick, NULL);
    return 0;
}
