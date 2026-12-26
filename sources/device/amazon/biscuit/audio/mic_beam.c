/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 *
 * 360-degree 7-microphone time-domain beamformer for the Echo Dot (2nd gen)
 * (biscuit) and Echo (2nd gen) (radar).
 *
 * Hardware layout on TLV320AIC3101 Capture (16 kHz, 9 channels S24_3LE):
 *  - Channels 0..5 sit on a 35.5 mm-radius regular hexagon around the top rim
 *    (+X = 0 deg front opposite the power and line-out connectors, +Y = +90 deg
 *    left when facing front, -Y = -90 deg right):
 *      ch0 = +150 deg (rear-left)     ch3 =  -30 deg (front-right)
 *      ch1 = -150 deg (rear-right)    ch4 =  +30 deg (front-left)
 *      ch2 =  -90 deg (right)         ch5 =  +90 deg (left)
 *  - Channel 6 sits at the center (0, 0).
 *  - Channels 7 and 8 carry the codec's synchronous copy of the speaker output.
 *
 * Factory capsule calibration multipliers live in /proc/idme/miccal.0..6
 * (Q1.14 fixed-point integers centered at 16384 in Fire OS's asp.cfg) and are
 * normalized by their 7-capsule mean so overall digital capture gain is
 * unchanged.
 *
 * Modes (persist.biscuit.beamforming):
 *  - 1 / auto (default): rests on a phase-aligned 360-degree omnidirectional
 *    beam (all 7 capsules below 1.4 kHz blended smoothly into center ch6 above
 *    2.8 kHz so horizontal response stays flat to 7.6 kHz without the 3.7 kHz
 *    ring Bessel null), probes eight horizontal superdirective MVDR beams
 *    (0, +45, +90, +135, +180, -135, -90 and -45 deg) unconditionally at 8 kHz
 *    with ARM NEON so in_read() takes constant sub-millisecond CPU time, and
 *    crossfades over 10 ms to the clearest voice beam. Whenever the speaker is
 *    active (detected from both out_write() and loopback channels 7..8) and
 *    across Kiosk Satellite's 1.7 s echo-canceller tail, beam switching and
 *    ambient noise-floor updates freeze: short wake chimes hold the talker's
 *    directional beam, while sustained playback (>= 2.2 s) locks onto the
 *    fixed 360-degree omnidirectional beam so software echo cancellation tracks
 *    a stationary linear transfer function.
 *  - 2 / superdirective: fixed-angle 7-mic superdirective MVDR at
 *    persist.biscuit.beam_angle.
 *  - 3 / das: fixed-angle 7-mic delay-and-sum at persist.biscuit.beam_angle.
 *  - 4 / omni: fixed 360-degree 7-mic + center omnidirectional beam.
 *  - 0 / off: single raw microphone selected by persist.biscuit.mic (0..6,
 *    falling back to persist.biscuit.mic_beam_out).
 */

#define LOG_TAG "audio.biscuit_mic_beam"

#include "mic_beam.h"
#include "biscuit_pcm.h"

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#endif

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#include <cutils/properties.h>
#include <log/log.h>
#include <tinyalsa/asoundlib.h>

#define BEAM_RATE 16000
#define BEAM_CHANNELS 9
#define BEAM_MICS 7
#define BEAM_CENTER_MIC 6
#define BEAM_REF_CH0 7
#define BEAM_REF_CH1 8
#define BEAM_HOP 256 /* 16 ms */

#define IN_FIR_TAPS 64 /* 4.0 ms causal FIR at 16 kHz, 2.0 ms group delay */
#define IN_FIR_HISTORY (IN_FIR_TAPS - 1)
#define IN_FIR_CUTOFF_HZ 7600.0
#define IN_FIR_KAISER_BETA 6.0
#define IN_BEAM_NFFT 256
#define IN_SOUND_SPEED 343.0
#define IN_RING_RADIUS_M 0.0355
#define IN_LOOK_ELEV_DEG 10.0
#define IN_MICCAL_DEFAULT 16384L

#define IN_AUTO_DIR_BEAMS 8
#define IN_AUTO_OMNI_IDX IN_AUTO_DIR_BEAMS
#define IN_PROBE_TAPS 24 /* 1.5 ms voice-band probe FIR at 16 kHz */
#define IN_PROBE_DECIMATE 2 /* 8 kHz probe rate */
#define IN_PROBE_OFFSET ((IN_FIR_TAPS - IN_PROBE_TAPS) / 2)
#define IN_PROBE_CUTOFF_HZ 3500.0
#define IN_PROBE_KAISER_BETA 5.0
#define IN_XFADE_FRAMES 160 /* 10 ms raised-cosine crossfade */
#define IN_MIN_WIN 40 /* 40 * 16 ms = 640 ms sliding noise-floor window */
#define IN_AUTO_SETTLE_FRAMES 1280 /* 80 ms settle after stream open */
#define IN_AUTO_HOLD_FRAMES 22400 /* 1.4 s hold across inter-word pauses */

#define IN_SPK_HOLD_MS 1700U
#define IN_SPK_RUN_RESET_MS 400
#define IN_SPK_MEDIA_OMNI_MS 2200U

enum beam_mode {
    BEAM_OFF = 0,
    BEAM_AUTO = 1,
    BEAM_SUPERDIRECTIVE = 2,
    BEAM_DAS = 3,
    BEAM_OMNI = 4,
};

struct cpx {
    double r;
    double i;
};

static inline struct cpx cpx_make(double r, double i) {
    struct cpx z = {r, i};
    return z;
}

static inline struct cpx cpx_add(struct cpx a, struct cpx b) {
    return cpx_make(a.r + b.r, a.i + b.i);
}

static inline struct cpx cpx_sub(struct cpx a, struct cpx b) {
    return cpx_make(a.r - b.r, a.i - b.i);
}

static inline struct cpx cpx_mul(struct cpx a, struct cpx b) {
    return cpx_make(a.r * b.r - a.i * b.i, a.r * b.i + a.i * b.r);
}

static inline struct cpx cpx_conj(struct cpx a) {
    return cpx_make(a.r, -a.i);
}

static inline double cpx_abs2(struct cpx a) {
    return a.r * a.r + a.i * a.i;
}

static inline double cpx_abs(struct cpx a) {
    return sqrt(cpx_abs2(a));
}

static inline struct cpx cpx_div(struct cpx a, struct cpx b) {
    double d = cpx_abs2(b);
    if (d < 1e-30) return cpx_make(0.0, 0.0);
    return cpx_make((a.r * b.r + a.i * b.i) / d, (a.i * b.r - a.r * b.i) / d);
}

static inline struct cpx cpx_expj(double theta) {
    return cpx_make(cos(theta), sin(theta));
}

/* Measured 7-capsule coordinates in meters (+X = 0 deg front, +Y = +90 deg left). */
static const double kMicPos[BEAM_MICS][2] = {
    {-0.0307439, +0.0177500}, /* ch0: +150 deg (rear-left) */
    {-0.0307439, -0.0177500}, /* ch1: -150 deg (rear-right) */
    { 0.0000000, -0.0355000}, /* ch2:  -90 deg (right) */
    {+0.0307439, -0.0177500}, /* ch3:  -30 deg (front-right) */
    {+0.0307439, +0.0177500}, /* ch4:  +30 deg (front-left) */
    { 0.0000000, +0.0355000}, /* ch5:  +90 deg (left) */
    { 0.0000000,  0.0000000}, /* ch6: center */
};

static const int kAutoBeamAngles[IN_AUTO_DIR_BEAMS] = {
    0, 45, 90, 135, 180, -135, -90, -45,
};

static float gMicCal[BEAM_MICS] = {1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f};
static float gAutoBeamBank[IN_AUTO_DIR_BEAMS + 1][BEAM_MICS][IN_FIR_TAPS]
    __attribute__((aligned(16)));
static float gAutoProbeLo[BEAM_MICS][IN_PROBE_TAPS][4] __attribute__((aligned(16)));
static float gAutoProbeHi[BEAM_MICS][IN_PROBE_TAPS][4] __attribute__((aligned(16)));
static float gAutoXfadeWeights[IN_XFADE_FRAMES];
static pthread_once_t gTablesOnce = PTHREAD_ONCE_INIT;

struct mic_beam_model {
    uint32_t spk_active_until_ms;
    uint32_t spk_nonzero_run_ms;
    uint32_t last_spk_note_ms;
};

struct mic_beam {
    pthread_mutex_t lock;
    struct pcm* pcm;
    struct mic_beam_model* model;
    unsigned int channels;
    int default_mic;
    unsigned int mic;
    enum beam_mode beam_mode;
    int beam_angle;
    bool beam_debug;
    bool beam_loaded;
    size_t check_frames;
    float beam_fir[BEAM_MICS][IN_FIR_TAPS] __attribute__((aligned(16)));
    float auto_hist_lo[IN_AUTO_DIR_BEAMS][IN_MIN_WIN];
    float auto_hist_hi[IN_AUTO_DIR_BEAMS][IN_MIN_WIN];
    float auto_floor_lo[IN_AUTO_DIR_BEAMS];
    float auto_floor_hi[IN_AUTO_DIR_BEAMS];
    float auto_dc_state[IN_AUTO_DIR_BEAMS] __attribute__((aligned(16)));
    float auto_lp_state[IN_AUTO_DIR_BEAMS] __attribute__((aligned(16)));
    float auto_smooth_snr[IN_AUTO_DIR_BEAMS];
    int auto_hist_len;
    int auto_hist_pos;
    bool auto_floor_ready;
    size_t auto_settle_frames;
    size_t auto_hold_frames;
    int auto_active_beam;
    int auto_prev_beam;
    int auto_xfade_rem;
    uint8_t raw[BEAM_HOP * BEAM_CHANNELS * 3];
    float mic_buf[BEAM_MICS][IN_FIR_HISTORY + BEAM_HOP] __attribute__((aligned(16)));
    int16_t raw_center[BEAM_HOP];
    int16_t raw_mic[BEAM_HOP];
    int16_t raw_aux[BEAM_HOP];
    int16_t out[BEAM_HOP * 2];
    size_t out_pos;
    bool fir_primed;
    bool log_levels;
    float level_ref;
    float level_mic;
    float level_out;
    int level_hops;
    FILE* dump_in;
    FILE* dump_out;
};

static uint32_t monotonic_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)((uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L));
}

static void record_speaker_activity(struct mic_beam_model* model) {
    if (!model) return;
    uint32_t now_ms = monotonic_ms();
    uint32_t prev_until = __atomic_load_n(&model->spk_active_until_ms, __ATOMIC_RELAXED);
    uint32_t prev_note = __atomic_load_n(&model->last_spk_note_ms, __ATOMIC_RELAXED);
    bool gap_complete = (int32_t)(now_ms - prev_until) >= 0;

    if (gap_complete || (int32_t)(now_ms - prev_note) > IN_SPK_RUN_RESET_MS) {
        __atomic_store_n(&model->spk_nonzero_run_ms, 16U, __ATOMIC_RELAXED);
    } else {
        int32_t delta = (int32_t)(now_ms - prev_note);
        if (delta > 0) {
            if (delta > 60) delta = 60;
            uint32_t prev_run = __atomic_load_n(&model->spk_nonzero_run_ms, __ATOMIC_RELAXED);
            uint32_t next_run = prev_run + (uint32_t)delta;
            if (next_run > 600000U) next_run = 600000U;
            __atomic_store_n(&model->spk_nonzero_run_ms, next_run, __ATOMIC_RELAXED);
        }
    }
    __atomic_store_n(&model->last_spk_note_ms, now_ms, __ATOMIC_RELAXED);
    __atomic_store_n(&model->spk_active_until_ms, now_ms + IN_SPK_HOLD_MS, __ATOMIC_RELAXED);
}

void mic_beam_note_speaker_write(struct mic_beam_model* model, const int16_t* pcm, size_t samples) {
    if (!model || !pcm || samples == 0) return;
    for (size_t i = 0; i < samples; i++) {
        int s = pcm[i];
        if (s > 8 || s < -8) {
            record_speaker_activity(model);
            return;
        }
    }
}

static double bessel_i0(double x) {
    double sum = 1.0;
    double term = 1.0;
    double half_x2 = 0.25 * x * x;
    for (int k = 1; k < 24; k++) {
        term *= half_x2 / ((double)k * (double)k);
        sum += term;
        if (term < sum * 1e-15) break;
    }
    return sum;
}

static double bessel_j0(double x) {
    double sum = 1.0;
    double term = 1.0;
    double quart_x2 = 0.25 * x * x;
    for (int k = 1; k < 24; k++) {
        term *= -quart_x2 / ((double)k * (double)k);
        sum += term;
        if (fabs(term) < 1e-15) break;
    }
    return sum;
}

static void solve_7x7_cpx(const struct cpx A[BEAM_MICS][BEAM_MICS], const struct cpx d[BEAM_MICS],
                          struct cpx x[BEAM_MICS]) {
    struct cpx M[BEAM_MICS][BEAM_MICS + 1];
    for (int r = 0; r < BEAM_MICS; r++) {
        for (int c = 0; c < BEAM_MICS; c++) M[r][c] = A[r][c];
        M[r][BEAM_MICS] = d[r];
    }
    for (int k = 0; k < BEAM_MICS; k++) {
        int piv = k;
        double best = cpx_abs2(M[k][k]);
        for (int r = k + 1; r < BEAM_MICS; r++) {
            double v = cpx_abs2(M[r][k]);
            if (v > best) {
                best = v;
                piv = r;
            }
        }
        if (piv != k) {
            for (int c = k; c <= BEAM_MICS; c++) {
                struct cpx tmp = M[k][c];
                M[k][c] = M[piv][c];
                M[piv][c] = tmp;
            }
        }
        for (int r = k + 1; r < BEAM_MICS; r++) {
            struct cpx f = cpx_div(M[r][k], M[k][k]);
            for (int c = k; c <= BEAM_MICS; c++) {
                M[r][c] = cpx_sub(M[r][c], cpx_mul(f, M[k][c]));
            }
        }
    }
    for (int r = BEAM_MICS - 1; r >= 0; r--) {
        struct cpx s = M[r][BEAM_MICS];
        for (int c = r + 1; c < BEAM_MICS; c++) {
            s = cpx_sub(s, cpx_mul(M[r][c], x[c]));
        }
        x[r] = cpx_div(s, M[r][r]);
    }
}

static void build_beam_fir_custom(enum beam_mode mode, int angle_deg, int fir_taps,
                                  double cutoff_hz, double kaiser_beta, float* out_fir,
                                  size_t mic_stride) {
    for (unsigned int m = 0; m < BEAM_MICS; m++) {
        memset(out_fir + (size_t)m * mic_stride, 0, (size_t)fir_taps * sizeof(float));
    }

    const int nbins = IN_BEAM_NFFT / 2 + 1;
    struct cpx* wstar = calloc((size_t)BEAM_MICS * (size_t)nbins, sizeof(*wstar));
    if (!wstar) {
        out_fir[(size_t)BEAM_CENTER_MIC * mic_stride + (size_t)(fir_taps / 2)] = 1.0f;
        return;
    }

    const double max_norm2 = (mode == BEAM_DAS) ? 0.16 : 0.65;
    const double az = (double)angle_deg * M_PI / 180.0;
    const double el = IN_LOOK_ELEV_DEG * M_PI / 180.0;
    const double ux = cos(el) * cos(az);
    const double uy = cos(el) * sin(az);
    double tau[BEAM_MICS];

    for (unsigned int m = 0; m < BEAM_MICS; m++) {
        tau[m] = -(kMicPos[m][0] * ux + kMicPos[m][1] * uy) / IN_SOUND_SPEED;
    }

    for (int k = 0; k < nbins; k++) {
        double f = (double)k * (double)BEAM_RATE / (double)IN_BEAM_NFFT;
        if (f > cutoff_hz) continue;

        if (mode == BEAM_OMNI) {
            double alpha;
            if (f <= 1400.0) {
                alpha = 0.0;
            } else if (f >= 2800.0) {
                alpha = 1.0;
            } else {
                double u = (f - 1400.0) / (2800.0 - 1400.0);
                alpha = u * u * (3.0 - 2.0 * u);
            }
            double kr = 2.0 * M_PI * f * IN_RING_RADIUS_M / IN_SOUND_SPEED;
            double j0 = bessel_j0(kr);
            double w_ring = (1.0 - alpha) / (double)BEAM_MICS;
            double w_cent = (1.0 - alpha) / (double)BEAM_MICS + alpha;
            double gain_az = fabs(w_cent + 6.0 * w_ring * j0);
            double scale = 1.0 / (gain_az > 0.25 ? gain_az : 0.25);
            for (unsigned int m = 0; m < BEAM_CENTER_MIC; m++) {
                wstar[m * nbins + k] = cpx_make(w_ring * scale, 0.0);
            }
            wstar[BEAM_CENTER_MIC * nbins + k] = cpx_make(w_cent * scale, 0.0);
            continue;
        }

        if (k == 0 || f < 60.0) {
            for (unsigned int m = 0; m < BEAM_MICS; m++) {
                wstar[m * nbins + k] = cpx_make(1.0 / (double)BEAM_MICS, 0.0);
            }
            continue;
        }

        double w = 2.0 * M_PI * f;
        struct cpx d[BEAM_MICS];
        for (unsigned int m = 0; m < BEAM_MICS; m++) {
            d[m] = cpx_expj(-w * tau[m]);
        }

        double target_norm2 = max_norm2;
        if (f < 350.0) {
            double u = (f - 60.0) / (350.0 - 60.0);
            if (u < 0.0) u = 0.0;
            u = u * u * (3.0 - 2.0 * u);
            target_norm2 = (1.0 / (double)BEAM_MICS) + u * (max_norm2 - (1.0 / (double)BEAM_MICS));
        }

        struct cpx gamma0[BEAM_MICS][BEAM_MICS];
        for (int i = 0; i < BEAM_MICS; i++) {
            for (int j = 0; j < BEAM_MICS; j++) {
                double dx = kMicPos[i][0] - kMicPos[j][0];
                double dy = kMicPos[i][1] - kMicPos[j][1];
                double kd = w * sqrt(dx * dx + dy * dy) / IN_SOUND_SPEED;
                double s3d = kd < 1e-8 ? 1.0 : sin(kd) / kd;
                double j0 = bessel_j0(kd);
                gamma0[i][j] = cpx_make(0.5 * (s3d + j0), 0.0);
            }
        }

        double lo = 1e-4;
        double hi = 100.0;
        struct cpx wm[BEAM_MICS];
        for (int m = 0; m < BEAM_MICS; m++) wm[m] = cpx_make(1.0 / (double)BEAM_MICS, 0.0);
        for (int iter = 0; iter < 28; iter++) {
            double reg = (iter == 0) ? lo : 0.5 * (lo + hi);
            struct cpx G[BEAM_MICS][BEAM_MICS];
            struct cpx ginv_d[BEAM_MICS];
            for (int i = 0; i < BEAM_MICS; i++) {
                for (int j = 0; j < BEAM_MICS; j++) {
                    G[i][j] = gamma0[i][j];
                    if (i == j) G[i][j].r += reg;
                }
            }
            solve_7x7_cpx(G, d, ginv_d);
            struct cpx denom = cpx_make(0.0, 0.0);
            for (int m = 0; m < BEAM_MICS; m++) {
                denom = cpx_add(denom, cpx_mul(cpx_conj(d[m]), ginv_d[m]));
            }
            double norm2 = 0.0;
            for (int m = 0; m < BEAM_MICS; m++) {
                wm[m] = cpx_div(ginv_d[m], denom);
                norm2 += cpx_abs2(wm[m]);
            }
            if (iter == 0 && norm2 <= target_norm2) break;
            if (norm2 > target_norm2) {
                lo = reg;
            } else {
                hi = reg;
            }
        }

        double bin_hz = (double)BEAM_RATE / (double)IN_BEAM_NFFT;
        double edge = (fabs(f - cutoff_hz) < 0.5 * bin_hz) ? 0.5 : 1.0;
        for (unsigned int m = 0; m < BEAM_MICS; m++) {
            wstar[m * nbins + k] = cpx_make(edge * wm[m].r, -edge * wm[m].i);
        }
    }

    const double tap_span = (double)(fir_taps - 1);
    const double center = 0.5 * tap_span;
    const double kaiser_denom = bessel_i0(kaiser_beta);
    const int k_max = (int)ceil(cutoff_hz * (double)IN_BEAM_NFFT / (double)BEAM_RATE) + 2;

    for (unsigned int m = 0; m < BEAM_MICS; m++) {
        const struct cpx* ws = wstar + m * nbins;
        float* dst = out_fir + (size_t)m * mic_stride;
        for (int n = 0; n < fir_taps; n++) {
            double u = 2.0 * (double)n / tap_span - 1.0;
            double rad = 1.0 - u * u;
            double win = bessel_i0(kaiser_beta * sqrt(rad > 0.0 ? rad : 0.0)) / kaiser_denom;
            double mp = (double)n - center;
            double acc = ws[0].r;
            for (int k = 1; k <= k_max && k < IN_BEAM_NFFT / 2; k++) {
                double ang = 2.0 * M_PI * (double)k * mp / (double)IN_BEAM_NFFT;
                acc += 2.0 * (ws[k].r * cos(ang) + ws[k].i * sin(ang));
            }
            dst[n] = (float)((acc / (double)IN_BEAM_NFFT) * win);
        }
    }
    free(wstar);

    /* Normalize on-axis magnitude at 1 kHz to unity (0.00 dB). */
    double w1k = 2.0 * M_PI * 1000.0;
    struct cpx h1k = cpx_make(0.0, 0.0);
    for (unsigned int m = 0; m < BEAM_MICS; m++) {
        const float* dst = out_fir + (size_t)m * mic_stride;
        double tm = (mode == BEAM_OMNI) ? 0.0 : tau[m];
        struct cpx dm = cpx_expj(-w1k * tm);
        struct cpx fm = cpx_make(0.0, 0.0);
        for (int t = 0; t < fir_taps; t++) {
            struct cpx ej = cpx_expj(w1k * (double)t / (double)BEAM_RATE);
            fm.r += (double)dst[t] * ej.r;
            fm.i += (double)dst[t] * ej.i;
        }
        h1k = cpx_add(h1k, cpx_mul(dm, fm));
    }
    double mag1k = cpx_abs(h1k);
    if (mag1k > 1e-6) {
        float scale = (float)(1.0 / mag1k);
        for (unsigned int m = 0; m < BEAM_MICS; m++) {
            float* dst = out_fir + (size_t)m * mic_stride;
            for (int t = 0; t < fir_taps; t++) {
                dst[t] *= scale;
            }
        }
    }
}

static void build_beam_fir(enum beam_mode mode, int angle_deg,
                           float out_fir[BEAM_MICS][IN_FIR_TAPS]) {
    build_beam_fir_custom(mode, angle_deg, IN_FIR_TAPS, IN_FIR_CUTOFF_HZ, IN_FIR_KAISER_BETA,
                          &out_fir[0][0], IN_FIR_TAPS);
}

static void load_mic_calibration(void) {
    long raw[BEAM_MICS];
    double sum = 0.0;
    bool any_from_idme = false;

    for (unsigned int m = 0; m < BEAM_MICS; m++) {
        char path[40];
        char buf[32] = {0};
        long val = IN_MICCAL_DEFAULT;
        snprintf(path, sizeof(path), "/proc/idme/miccal.%u", m);
        int fd = open(path, O_RDONLY | O_CLOEXEC);
        if (fd >= 0) {
            ssize_t n = read(fd, buf, sizeof(buf) - 1);
            close(fd);
            if (n > 0) {
                char* end = NULL;
                long parsed = strtol(buf, &end, 10);
                if (end != buf && parsed >= 4096L && parsed <= 65536L) {
                    val = parsed;
                    any_from_idme = true;
                }
            }
        }
        raw[m] = val;
        sum += (double)val;
    }

    double mean = sum / (double)BEAM_MICS;
    if (mean > 1.0) {
        for (unsigned int m = 0; m < BEAM_MICS; m++) {
            gMicCal[m] = (float)((double)raw[m] / mean);
        }
    }
    if (any_from_idme) {
        ALOGI("loaded 7-mic factory calibration: %.3f %.3f %.3f %.3f %.3f %.3f %.3f",
              gMicCal[0], gMicCal[1], gMicCal[2], gMicCal[3], gMicCal[4], gMicCal[5], gMicCal[6]);
    }
}

static void init_beam_tables(void) {
    load_mic_calibration();

    float probe_fir[BEAM_MICS][IN_PROBE_TAPS];
    for (int b = 0; b < IN_AUTO_DIR_BEAMS; b++) {
        build_beam_fir(BEAM_SUPERDIRECTIVE, kAutoBeamAngles[b], gAutoBeamBank[b]);
        build_beam_fir_custom(BEAM_SUPERDIRECTIVE, kAutoBeamAngles[b], IN_PROBE_TAPS,
                              IN_PROBE_CUTOFF_HZ, IN_PROBE_KAISER_BETA, &probe_fir[0][0],
                              IN_PROBE_TAPS);
        for (unsigned int m = 0; m < BEAM_MICS; m++) {
            for (int t = 0; t < IN_PROBE_TAPS; t++) {
                if (b < 4) {
                    gAutoProbeLo[m][t][b] = probe_fir[m][t];
                } else {
                    gAutoProbeHi[m][t][b - 4] = probe_fir[m][t];
                }
            }
        }
    }
    build_beam_fir(BEAM_OMNI, 0, gAutoBeamBank[IN_AUTO_OMNI_IDX]);
    for (int i = 0; i < IN_XFADE_FRAMES; i++) {
        gAutoXfadeWeights[i] =
            0.5f - 0.5f * cosf((float)M_PI * (float)(i + 1) / (float)IN_XFADE_FRAMES);
    }
}

static enum beam_mode parse_beam_mode(const char* prop) {
    if (!prop[0] || !strcmp(prop, "1") || !strcasecmp(prop, "on") || !strcasecmp(prop, "auto") ||
        !strcasecmp(prop, "adaptive")) {
        return BEAM_AUTO;
    }
    if (!strcmp(prop, "2") || !strcasecmp(prop, "fixed") || !strcasecmp(prop, "superdirective") ||
        !strcasecmp(prop, "mvdr")) {
        return BEAM_SUPERDIRECTIVE;
    }
    if (!strcmp(prop, "3") || !strcasecmp(prop, "das")) {
        return BEAM_DAS;
    }
    if (!strcmp(prop, "4") || !strcasecmp(prop, "omni")) {
        return BEAM_OMNI;
    }
    if (!strcmp(prop, "0") || !strcasecmp(prop, "off")) {
        return BEAM_OFF;
    }
    ALOGW("unknown persist.biscuit.beamforming \"%s\", using auto", prop);
    return BEAM_AUTO;
}

static const char* beam_mode_name(enum beam_mode mode) {
    switch (mode) {
        case BEAM_OFF:
            return "off";
        case BEAM_AUTO:
            return "auto";
        case BEAM_SUPERDIRECTIVE:
            return "superdirective";
        case BEAM_DAS:
            return "das";
        case BEAM_OMNI:
            return "omni";
    }
    return "auto";
}

static const char* auto_beam_label(int idx) {
    static const char* const kLabels[IN_AUTO_DIR_BEAMS + 1] = {
        "+0deg", "+45deg", "+90deg", "+135deg", "+180deg", "-135deg", "-90deg", "-45deg", "omni",
    };
    if (idx < 0 || idx > IN_AUTO_OMNI_IDX) return "omni";
    return kLabels[idx];
}

static void reset_auto_beam_state(struct mic_beam* beam) {
    memset(beam->auto_hist_lo, 0, sizeof(beam->auto_hist_lo));
    memset(beam->auto_hist_hi, 0, sizeof(beam->auto_hist_hi));
    memset(beam->auto_floor_lo, 0, sizeof(beam->auto_floor_lo));
    memset(beam->auto_floor_hi, 0, sizeof(beam->auto_floor_hi));
    memset(beam->auto_dc_state, 0, sizeof(beam->auto_dc_state));
    memset(beam->auto_lp_state, 0, sizeof(beam->auto_lp_state));
    for (int b = 0; b < IN_AUTO_DIR_BEAMS; b++) {
        beam->auto_smooth_snr[b] = 1.0f;
    }
    beam->auto_hist_len = 0;
    beam->auto_hist_pos = 0;
    beam->auto_floor_ready = false;
    beam->auto_settle_frames = 0;
    beam->auto_hold_frames = 0;
    beam->auto_active_beam = IN_AUTO_OMNI_IDX;
    beam->auto_prev_beam = IN_AUTO_OMNI_IDX;
    beam->auto_xfade_rem = 0;
}

static void mic_beam_load_props(struct mic_beam* beam, bool force) {
    char prop[PROPERTY_VALUE_MAX];
    property_get("persist.biscuit.beamforming", prop, "");
    enum beam_mode mode = parse_beam_mode(prop);

    char mic_prop[PROPERTY_VALUE_MAX];
    int raw_mic = beam->default_mic;
    if (property_get("persist.biscuit.mic", mic_prop, "") > 0) {
        raw_mic = atoi(mic_prop);
    } else if (property_get("persist.biscuit.mic_beam_out", mic_prop, "") > 0) {
        raw_mic = atoi(mic_prop);
    }
    unsigned int mic = (unsigned int)((raw_mic % (int)BEAM_MICS + (int)BEAM_MICS) % (int)BEAM_MICS);
    int angle = property_get_int32("persist.biscuit.beam_angle", 0) % 360;
    if (angle > 180) angle -= 360;
    if (angle <= -180) angle += 360;
    bool debug = property_get_bool("persist.biscuit.beam_debug", false);

    beam->beam_debug = debug;
    beam->log_levels = property_get_bool("persist.biscuit.audio_levels", false);
    if (!force && beam->beam_loaded && mode == beam->beam_mode && angle == beam->beam_angle &&
        mic == beam->mic) {
        return;
    }

    enum beam_mode prev_mode = beam->beam_mode;
    beam->beam_mode = mode;
    beam->beam_angle = angle;
    beam->mic = mic;
    beam->beam_loaded = true;
    if (mode == BEAM_AUTO) {
        if (force || prev_mode != BEAM_AUTO) {
            reset_auto_beam_state(beam);
        }
    } else if (mode != BEAM_OFF) {
        build_beam_fir(mode, angle, beam->beam_fir);
    }
    ALOGI("microphone capture: beamforming=%s angle=%ddeg mic=%u", beam_mode_name(mode), angle,
          mic);
}

static inline int32_t decode_s24_int(const uint8_t* p) {
    int32_t v = (int32_t)(p[0] | (p[1] << 8) | (p[2] << 16));
    if (v & 0x800000) v -= 1 << 24;
    return v;
}

static inline int16_t clamp_s16_long(long v) {
    if (v > 32767L) return 32767;
    if (v < -32768L) return -32768;
    return (int16_t)v;
}

static void steer_auto_beam(struct mic_beam* beam, int next_beam, float score, const char* reason) {
    if (next_beam == beam->auto_active_beam) return;
    int old_beam = beam->auto_active_beam;
    beam->auto_prev_beam = old_beam;
    beam->auto_active_beam = next_beam;
    beam->auto_xfade_rem = IN_XFADE_FRAMES;
    if (beam->beam_debug) {
        ALOGI("adaptive beam (%s): %s -> %s (score=%.1fdB)", reason, auto_beam_label(old_beam),
              auto_beam_label(next_beam), 10.0 * log10((double)score + 1e-9));
    }
}

/*
 * Evaluate the 8-beam 8 kHz probe bank unconditionally on every 16 ms hop so
 * mic_beam_read() takes identical sub-millisecond time across idle capture and
 * loud playback, keeping CaptureClock's echo-reference slack rock-steady.
 */
static void probe_auto_beams(struct mic_beam* beam, float elo[IN_AUTO_DIR_BEAMS],
                             float ehi[IN_AUTO_DIR_BEAMS]) {
    const size_t probe_frames = BEAM_HOP / IN_PROBE_DECIMATE;
    const float inv_frames = 1.0f / (float)probe_frames;

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
    float32x4_t dc0 = vld1q_f32(&beam->auto_dc_state[0]);
    float32x4_t dc1 = vld1q_f32(&beam->auto_dc_state[4]);
    float32x4_t lp0 = vld1q_f32(&beam->auto_lp_state[0]);
    float32x4_t lp1 = vld1q_f32(&beam->auto_lp_state[4]);
    float32x4_t sq_lo0 = vdupq_n_f32(0.0f);
    float32x4_t sq_lo1 = vdupq_n_f32(0.0f);
    float32x4_t sq_hi0 = vdupq_n_f32(0.0f);
    float32x4_t sq_hi1 = vdupq_n_f32(0.0f);

    for (size_t o = 0; o < BEAM_HOP; o += IN_PROBE_DECIMATE) {
        size_t idx = o + IN_PROBE_OFFSET;
        const float* p0 = beam->mic_buf[0] + idx;
        const float* p1 = beam->mic_buf[1] + idx;
        const float* p2 = beam->mic_buf[2] + idx;
        const float* p3 = beam->mic_buf[3] + idx;
        const float* p4 = beam->mic_buf[4] + idx;
        const float* p5 = beam->mic_buf[5] + idx;
        const float* p6 = beam->mic_buf[6] + idx;
        float32x4_t y0 = vdupq_n_f32(0.0f);
        float32x4_t y1 = vdupq_n_f32(0.0f);
        for (int t = 0; t < IN_PROBE_TAPS; t++) {
            float s0 = p0[t], s1 = p1[t], s2 = p2[t], s3 = p3[t];
            float s4 = p4[t], s5 = p5[t], s6 = p6[t];
            y0 = vmlaq_n_f32(y0, vld1q_f32(gAutoProbeLo[0][t]), s0);
            y1 = vmlaq_n_f32(y1, vld1q_f32(gAutoProbeHi[0][t]), s0);
            y0 = vmlaq_n_f32(y0, vld1q_f32(gAutoProbeLo[1][t]), s1);
            y1 = vmlaq_n_f32(y1, vld1q_f32(gAutoProbeHi[1][t]), s1);
            y0 = vmlaq_n_f32(y0, vld1q_f32(gAutoProbeLo[2][t]), s2);
            y1 = vmlaq_n_f32(y1, vld1q_f32(gAutoProbeHi[2][t]), s2);
            y0 = vmlaq_n_f32(y0, vld1q_f32(gAutoProbeLo[3][t]), s3);
            y1 = vmlaq_n_f32(y1, vld1q_f32(gAutoProbeHi[3][t]), s3);
            y0 = vmlaq_n_f32(y0, vld1q_f32(gAutoProbeLo[4][t]), s4);
            y1 = vmlaq_n_f32(y1, vld1q_f32(gAutoProbeHi[4][t]), s4);
            y0 = vmlaq_n_f32(y0, vld1q_f32(gAutoProbeLo[5][t]), s5);
            y1 = vmlaq_n_f32(y1, vld1q_f32(gAutoProbeHi[5][t]), s5);
            y0 = vmlaq_n_f32(y0, vld1q_f32(gAutoProbeLo[6][t]), s6);
            y1 = vmlaq_n_f32(y1, vld1q_f32(gAutoProbeHi[6][t]), s6);
        }
        dc0 = vmlaq_n_f32(vmulq_n_f32(dc0, 0.85f), y0, 0.15f);
        dc1 = vmlaq_n_f32(vmulq_n_f32(dc1, 0.85f), y1, 0.15f);
        float32x4_t v0 = vsubq_f32(y0, dc0);
        float32x4_t v1 = vsubq_f32(y1, dc1);
        lp0 = vmlaq_n_f32(vmulq_n_f32(lp0, 0.42f), v0, 0.58f);
        lp1 = vmlaq_n_f32(vmulq_n_f32(lp1, 0.42f), v1, 0.58f);
        float32x4_t hi0 = vsubq_f32(v0, lp0);
        float32x4_t hi1 = vsubq_f32(v1, lp1);
        sq_lo0 = vmlaq_f32(sq_lo0, lp0, lp0);
        sq_lo1 = vmlaq_f32(sq_lo1, lp1, lp1);
        sq_hi0 = vmlaq_f32(sq_hi0, hi0, hi0);
        sq_hi1 = vmlaq_f32(sq_hi1, hi1, hi1);
    }

    vst1q_f32(&beam->auto_dc_state[0], dc0);
    vst1q_f32(&beam->auto_dc_state[4], dc1);
    vst1q_f32(&beam->auto_lp_state[0], lp0);
    vst1q_f32(&beam->auto_lp_state[4], lp1);
    float32x4_t ones = vdupq_n_f32(1.0f);
    vst1q_f32(&elo[0], vmlaq_n_f32(ones, sq_lo0, inv_frames));
    vst1q_f32(&elo[4], vmlaq_n_f32(ones, sq_lo1, inv_frames));
    vst1q_f32(&ehi[0], vmlaq_n_f32(ones, sq_hi0, inv_frames));
    vst1q_f32(&ehi[4], vmlaq_n_f32(ones, sq_hi1, inv_frames));
#else
    float sq_lo[IN_AUTO_DIR_BEAMS] = {0};
    float sq_hi[IN_AUTO_DIR_BEAMS] = {0};
    for (size_t o = 0; o < BEAM_HOP; o += IN_PROBE_DECIMATE) {
        size_t idx = o + IN_PROBE_OFFSET;
        for (int b = 0; b < IN_AUTO_DIR_BEAMS; b++) {
            float y = 0.0f;
            if (b < 4) {
                for (int t = 0; t < IN_PROBE_TAPS; t++) {
                    for (unsigned int m = 0; m < BEAM_MICS; m++) {
                        y += beam->mic_buf[m][idx + (size_t)t] * gAutoProbeLo[m][t][b];
                    }
                }
            } else {
                int bh = b - 4;
                for (int t = 0; t < IN_PROBE_TAPS; t++) {
                    for (unsigned int m = 0; m < BEAM_MICS; m++) {
                        y += beam->mic_buf[m][idx + (size_t)t] * gAutoProbeHi[m][t][bh];
                    }
                }
            }
            float dc = 0.85f * beam->auto_dc_state[b] + 0.15f * y;
            float v = y - dc;
            float lp = 0.42f * beam->auto_lp_state[b] + 0.58f * v;
            float hi = v - lp;
            beam->auto_dc_state[b] = dc;
            beam->auto_lp_state[b] = lp;
            sq_lo[b] += lp * lp;
            sq_hi[b] += hi * hi;
        }
    }
    for (int b = 0; b < IN_AUTO_DIR_BEAMS; b++) {
        elo[b] = sq_lo[b] * inv_frames + 1.0f;
        ehi[b] = sq_hi[b] * inv_frames + 1.0f;
    }
#endif
}

static void update_auto_beam(struct mic_beam* beam) {
    float probe_elo[IN_AUTO_DIR_BEAMS];
    float probe_ehi[IN_AUTO_DIR_BEAMS];
    probe_auto_beams(beam, probe_elo, probe_ehi);

    uint32_t now_ms = monotonic_ms();
    uint32_t until_ms = beam->model
                            ? __atomic_load_n(&beam->model->spk_active_until_ms, __ATOMIC_RELAXED)
                            : now_ms;
    uint32_t run_ms =
        beam->model ? __atomic_load_n(&beam->model->spk_nonzero_run_ms, __ATOMIC_RELAXED) : 0U;
    bool spk_active = (int32_t)(until_ms - now_ms) > 0;

    if (spk_active) {
        if (run_ms >= IN_SPK_MEDIA_OMNI_MS && beam->auto_active_beam != IN_AUTO_OMNI_IDX) {
            beam->auto_hold_frames = 0;
            steer_auto_beam(beam, IN_AUTO_OMNI_IDX, 1.0f, "media-omni");
        }
        return;
    }

    if (beam->auto_settle_frames < IN_AUTO_SETTLE_FRAMES) {
        beam->auto_settle_frames += BEAM_HOP;
        return;
    }

    int cur_len = beam->auto_hist_len < IN_MIN_WIN ? beam->auto_hist_len + 1 : IN_MIN_WIN;
    bool all_stationary = (cur_len >= IN_MIN_WIN);

    for (int b = 0; b < IN_AUTO_DIR_BEAMS; b++) {
        float elo = probe_elo[b];
        float ehi = probe_ehi[b];
        beam->auto_hist_lo[b][beam->auto_hist_pos] = elo;
        beam->auto_hist_hi[b][beam->auto_hist_pos] = ehi;

        float min_lo = 1e30f, max_lo = 0.0f;
        float min_hi = 1e30f, max_hi = 0.0f;
        for (int i = 0; i < cur_len; i++) {
            float vlo = beam->auto_hist_lo[b][i];
            float vhi = beam->auto_hist_hi[b][i];
            if (vlo < min_lo) min_lo = vlo;
            if (vlo > max_lo) max_lo = vlo;
            if (vhi < min_hi) min_hi = vhi;
            if (vhi > max_hi) max_hi = vhi;
        }

        float est_lo = min_lo * 2.20f;
        float est_hi = min_hi * 2.20f;
        bool stat_lo = (cur_len >= IN_MIN_WIN) && (max_lo < min_lo * 6.5f + 24.0f);
        bool stat_hi = (cur_len >= IN_MIN_WIN) && (max_hi < min_hi * 6.5f + 24.0f);
        if (!stat_lo || !stat_hi) all_stationary = false;

        if (!beam->auto_floor_ready) {
            beam->auto_floor_lo[b] = elo * 1.35f;
            beam->auto_floor_hi[b] = ehi * 1.35f;
            beam->auto_smooth_snr[b] = 1.0f;
        } else {
            if (est_lo <= beam->auto_floor_lo[b] || stat_lo) {
                beam->auto_floor_lo[b] = est_lo;
            } else {
                beam->auto_floor_lo[b] *= 1.008f;
            }
            if (est_hi <= beam->auto_floor_hi[b] || stat_hi) {
                beam->auto_floor_hi[b] = est_hi;
            } else {
                beam->auto_floor_hi[b] *= 1.008f;
            }
            float snr_lo = elo / (beam->auto_floor_lo[b] + 12.0f);
            float snr_hi = ehi / (beam->auto_floor_hi[b] + 12.0f);
            float snr = snr_lo > snr_hi ? snr_lo : snr_hi;
            beam->auto_smooth_snr[b] = 0.65f * beam->auto_smooth_snr[b] + 0.35f * snr;
        }
    }
    beam->auto_floor_ready = true;
    if (beam->auto_hist_len < IN_MIN_WIN) beam->auto_hist_len++;
    beam->auto_hist_pos = (beam->auto_hist_pos + 1) % IN_MIN_WIN;
    if (cur_len < 10) return;

    int best_b = 0;
    float best_score = 0.0f;
    float min_lobe = 1e30f;
    float min_floor = 1e30f;
    float lobe_score[IN_AUTO_DIR_BEAMS];
    for (int b = 0; b < IN_AUTO_DIR_BEAMS; b++) {
        int bl = (b + IN_AUTO_DIR_BEAMS - 1) % IN_AUTO_DIR_BEAMS;
        int br = (b + 1) % IN_AUTO_DIR_BEAMS;
        lobe_score[b] = 0.60f * beam->auto_smooth_snr[b] + 0.20f * beam->auto_smooth_snr[bl] +
                        0.20f * beam->auto_smooth_snr[br];
        if (lobe_score[b] > best_score) {
            best_score = lobe_score[b];
            best_b = b;
        }
        if (lobe_score[b] < min_lobe) min_lobe = lobe_score[b];
        float fl = beam->auto_floor_lo[b] + beam->auto_floor_hi[b];
        if (fl < min_floor) min_floor = fl;
    }

    bool aimed_at_noise =
        (beam->auto_active_beam < IN_AUTO_DIR_BEAMS) &&
        ((beam->auto_floor_lo[beam->auto_active_beam] +
          beam->auto_floor_hi[beam->auto_active_beam]) > min_floor * 1.4f);
    bool directional = best_score >= min_lobe * 1.45f;

    if (all_stationary && aimed_at_noise && best_score < 1.8f) {
        beam->auto_hold_frames = 0;
        steer_auto_beam(beam, IN_AUTO_OMNI_IDX, best_score, "stationary-release");
    } else if (best_score >= 2.4f && directional) {
        if (beam->auto_active_beam == IN_AUTO_OMNI_IDX) {
            steer_auto_beam(beam, best_b, best_score, "voice-onset");
        } else if (best_b != beam->auto_active_beam &&
                   best_score > lobe_score[beam->auto_active_beam] * 1.60f) {
            steer_auto_beam(beam, best_b, best_score, "voice-track");
        }
        beam->auto_hold_frames = IN_AUTO_HOLD_FRAMES;
    } else if (beam->auto_hold_frames > 0) {
        if (beam->auto_hold_frames <= BEAM_HOP) {
            beam->auto_hold_frames = 0;
            steer_auto_beam(beam, IN_AUTO_OMNI_IDX, best_score, "idle-omni");
        } else {
            beam->auto_hold_frames -= BEAM_HOP;
        }
    }
}

static inline float eval_7mic_fir(const struct mic_beam* beam, size_t offset,
                                  const float fir[BEAM_MICS][IN_FIR_TAPS]) {
    const float* p0 = beam->mic_buf[0] + offset;
    const float* p1 = beam->mic_buf[1] + offset;
    const float* p2 = beam->mic_buf[2] + offset;
    const float* p3 = beam->mic_buf[3] + offset;
    const float* p4 = beam->mic_buf[4] + offset;
    const float* p5 = beam->mic_buf[5] + offset;
    const float* p6 = beam->mic_buf[6] + offset;
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
    float32x4_t v0 = vdupq_n_f32(0.0f);
    float32x4_t v1 = vdupq_n_f32(0.0f);
    float32x4_t v2 = vdupq_n_f32(0.0f);
    float32x4_t v3 = vdupq_n_f32(0.0f);
    for (size_t t = 0; t < IN_FIR_TAPS; t += 4) {
        v0 = vmlaq_f32(v0, vld1q_f32(p0 + t), vld1q_f32(fir[0] + t));
        v1 = vmlaq_f32(v1, vld1q_f32(p1 + t), vld1q_f32(fir[1] + t));
        v2 = vmlaq_f32(v2, vld1q_f32(p2 + t), vld1q_f32(fir[2] + t));
        v3 = vmlaq_f32(v3, vld1q_f32(p3 + t), vld1q_f32(fir[3] + t));
        v0 = vmlaq_f32(v0, vld1q_f32(p4 + t), vld1q_f32(fir[4] + t));
        v1 = vmlaq_f32(v1, vld1q_f32(p5 + t), vld1q_f32(fir[5] + t));
        v2 = vmlaq_f32(v2, vld1q_f32(p6 + t), vld1q_f32(fir[6] + t));
    }
    float32x4_t vsum = vaddq_f32(vaddq_f32(v0, v1), vaddq_f32(v2, v3));
    float32x2_t vp = vadd_f32(vget_low_f32(vsum), vget_high_f32(vsum));
    return vget_lane_f32(vpadd_f32(vp, vp), 0);
#else
    float acc = 0.0f;
    for (size_t t = 0; t < IN_FIR_TAPS; t++) {
        acc += p0[t] * fir[0][t] + p1[t] * fir[1][t] + p2[t] * fir[2][t] + p3[t] * fir[3][t] +
               p4[t] * fir[4][t] + p5[t] * fir[5][t] + p6[t] * fir[6][t];
    }
    return acc;
#endif
}

static void beam_hop(struct mic_beam* beam) {
    beam->check_frames += BEAM_HOP;
    if (beam->check_frames >= BEAM_RATE) {
        beam->check_frames = 0;
        mic_beam_load_props(beam, false);
    }

    const unsigned int sel_mic = beam->mic % BEAM_MICS;
    const unsigned int aux_mic = (sel_mic + 1U) % BEAM_MICS;
    bool ref_nonzero = false;
    float ref_power = 0.0f;
    float mic_power = 0.0f;

    for (unsigned int m = 0; m < BEAM_MICS; m++) {
        float cal = gMicCal[m] * (1.0f / 256.0f);
        float* work = beam->mic_buf[m];
        if (!beam->fir_primed) {
            float first = (float)decode_s24_int(&beam->raw[m * 3]) * cal;
            for (size_t k = 0; k < IN_FIR_HISTORY; k++) {
                work[k] = first;
            }
        }
        float* cur = work + IN_FIR_HISTORY;
        for (size_t n = 0; n < BEAM_HOP; n++) {
            cur[n] = (float)decode_s24_int(&beam->raw[(n * BEAM_CHANNELS + m) * 3]) * cal;
        }
    }

    for (size_t n = 0; n < BEAM_HOP; n++) {
        const uint8_t* frame_p = &beam->raw[n * BEAM_CHANNELS * 3];
        int32_t r0 = decode_s24_int(&frame_p[BEAM_REF_CH0 * 3]) >> 8;
        int32_t r1 = decode_s24_int(&frame_p[BEAM_REF_CH1 * 3]) >> 8;
        if (r0 > 8 || r0 < -8 || r1 > 8 || r1 < -8) ref_nonzero = true;

        int32_t sm = decode_s24_int(&frame_p[sel_mic * 3]) >> 8;
        int32_t sa = decode_s24_int(&frame_p[aux_mic * 3]) >> 8;
        int32_t sc = decode_s24_int(&frame_p[BEAM_CENTER_MIC * 3]) >> 8;
        beam->raw_mic[n] = clamp_s16_long(sm);
        beam->raw_aux[n] = clamp_s16_long(sa);
        beam->raw_center[n] = clamp_s16_long(sc);

        if (beam->log_levels) {
            float rf = (float)r1 * (1.0f / 32768.0f);
            float mf = (float)sm * (1.0f / 32768.0f);
            ref_power += rf * rf;
            mic_power += mf * mf;
        }
    }

    if (ref_nonzero) {
        record_speaker_activity(beam->model);
    }

    /* Run the 8-beam NEON probe unconditionally regardless of mode so CPU time
     * per hop never shifts mid-stream. */
    update_auto_beam(beam);

    unsigned int ch = beam->channels;
    if (beam->beam_mode == BEAM_OFF) {
        for (size_t i = 0; i < BEAM_HOP; i++) {
            beam->out[i * ch] = beam->raw_mic[i];
            if (ch == 2) beam->out[i * 2 + 1] = beam->raw_aux[i];
        }
    } else if (beam->beam_mode == BEAM_AUTO) {
        const float (*cur_fir)[IN_FIR_TAPS] = gAutoBeamBank[beam->auto_active_beam];
        const float (*prev_fir)[IN_FIR_TAPS] = gAutoBeamBank[beam->auto_prev_beam];
        for (size_t i = 0; i < BEAM_HOP; i++) {
            float y = eval_7mic_fir(beam, i, cur_fir);
            if (beam->auto_xfade_rem > 0) {
                float y_prev = eval_7mic_fir(beam, i, prev_fir);
                float w = gAutoXfadeWeights[IN_XFADE_FRAMES - beam->auto_xfade_rem];
                y = (1.0f - w) * y_prev + w * y;
                beam->auto_xfade_rem--;
            }
            beam->out[i * ch] = clamp_s16_long(lrintf(y));
            if (ch == 2) beam->out[i * 2 + 1] = beam->raw_center[i];
        }
    } else {
        for (size_t i = 0; i < BEAM_HOP; i++) {
            float y = eval_7mic_fir(beam, i, beam->beam_fir);
            beam->out[i * ch] = clamp_s16_long(lrintf(y));
            if (ch == 2) beam->out[i * 2 + 1] = beam->raw_center[i];
        }
    }

    for (unsigned int m = 0; m < BEAM_MICS; m++) {
        memmove(beam->mic_buf[m], beam->mic_buf[m] + BEAM_HOP, IN_FIR_HISTORY * sizeof(float));
    }
    beam->fir_primed = true;
    beam->out_pos = 0;

    if (beam->log_levels) {
        float out_power = 0.0f;
        for (size_t i = 0; i < BEAM_HOP; i++) {
            float y = (float)beam->out[i * ch] * (1.0f / 32768.0f);
            out_power += y * y;
        }
        beam->level_ref += ref_power / (float)BEAM_HOP;
        beam->level_mic += mic_power / (float)BEAM_HOP;
        beam->level_out += out_power / (float)BEAM_HOP;
        if (++beam->level_hops == BEAM_RATE / BEAM_HOP) {
            ALOGI("levels: speaker reference %.1f dBFS, microphone %u %.1f dBFS, output %.1f dBFS, "
                  "beam %s",
                  10.0f * log10f(beam->level_ref / (float)beam->level_hops + 1e-12f), sel_mic,
                  10.0f * log10f(beam->level_mic / (float)beam->level_hops + 1e-12f),
                  10.0f * log10f(beam->level_out / (float)beam->level_hops + 1e-12f),
                  beam->beam_mode == BEAM_AUTO ? auto_beam_label(beam->auto_active_beam)
                                               : beam_mode_name(beam->beam_mode));
            beam->level_ref = beam->level_mic = beam->level_out = 0.0f;
            beam->level_hops = 0;
        }
    }
}

struct mic_beam_model* mic_beam_model_create(void) {
    pthread_once(&gTablesOnce, init_beam_tables);
    return calloc(1, sizeof(struct mic_beam_model));
}

void mic_beam_model_free(struct mic_beam_model* model) {
    free(model);
}

struct mic_beam* mic_beam_open_stream(struct mic_beam_model* model, unsigned int channels,
                                      int default_mic) {
    struct pcm_config config = {
        .channels = BEAM_CHANNELS,
        .rate = BEAM_RATE,
        .period_size = BEAM_HOP,
        .period_count = 4,
        .format = PCM_FORMAT_S24_3LE,
    };
    struct mic_beam* beam;
    int device;

    if (!model || (channels != 1 && channels != 2)) return NULL;
    beam = calloc(1, sizeof(*beam));
    if (!beam) return NULL;
    pthread_mutex_init(&beam->lock, NULL);

    device = biscuit_find_pcm(BISCUIT_MIC_PCM_NAME, true);
    if (device < 0) {
        ALOGW("there is no \"%s\" PCM", BISCUIT_MIC_PCM_NAME);
        pthread_mutex_destroy(&beam->lock);
        free(beam);
        return NULL;
    }
    beam->pcm = pcm_open(BISCUIT_CARD, device, PCM_IN | PCM_MONOTONIC, &config);
    if (!beam->pcm || !pcm_is_ready(beam->pcm)) {
        if (beam->pcm) pcm_close(beam->pcm);
        beam->pcm = pcm_open(BISCUIT_CARD, device, PCM_IN, &config);
    }
    if (!beam->pcm || !pcm_is_ready(beam->pcm)) {
        ALOGW("cannot open the microphone PCM: %s",
              beam->pcm ? pcm_get_error(beam->pcm) : "no memory");
        if (beam->pcm) pcm_close(beam->pcm);
        pthread_mutex_destroy(&beam->lock);
        free(beam);
        return NULL;
    }
    if (default_mic < 0 || default_mic >= BEAM_MICS) default_mic = 0;
    beam->model = model;
    beam->channels = channels;
    beam->default_mic = default_mic;
    beam->out_pos = BEAM_HOP;
    beam->fir_primed = false;
    reset_auto_beam_state(beam);
    mic_beam_load_props(beam, true);

    char dump[PROPERTY_VALUE_MAX];
    if (property_get("persist.biscuit.mic_beam_dump", dump, "") > 0) {
        char path[PROPERTY_VALUE_MAX + 16];
        snprintf(path, sizeof(path), "%s.in.raw", dump);
        beam->dump_in = fopen(path, "wb");
        snprintf(path, sizeof(path), "%s.out.raw", dump);
        beam->dump_out = fopen(path, "wb");
        ALOGW("dumping to %s.{in,out}.raw: %s", dump,
              beam->dump_in && beam->dump_out ? "ok" : "open failed");
    }
    return beam;
}

struct mic_beam* mic_beam_open(struct mic_beam_model* model, int default_mic) {
    return mic_beam_open_stream(model, 1, default_mic);
}

ssize_t mic_beam_read(struct mic_beam* beam, int16_t* out, size_t frames) {
    size_t done = 0;

    if (!beam || !out) return -EINVAL;
    pthread_mutex_lock(&beam->lock);
    unsigned int ch = beam->channels;
    while (done < frames) {
        size_t n;
        if (beam->out_pos >= BEAM_HOP) {
            if (pcm_read(beam->pcm, beam->raw, sizeof(beam->raw)) != 0) {
                ALOGE("microphone PCM read failed: %s", pcm_get_error(beam->pcm));
                pthread_mutex_unlock(&beam->lock);
                return -EIO;
            }
            if (beam->dump_in) fwrite(beam->raw, 1, sizeof(beam->raw), beam->dump_in);
            beam_hop(beam);
            if (beam->dump_out) fwrite(beam->out, sizeof(int16_t), BEAM_HOP * ch, beam->dump_out);
        }
        n = BEAM_HOP - beam->out_pos;
        if (n > frames - done) n = frames - done;
        memcpy(out + done * ch, beam->out + beam->out_pos * ch, n * ch * sizeof(int16_t));
        beam->out_pos += n;
        done += n;
    }
    pthread_mutex_unlock(&beam->lock);
    return (ssize_t)done;
}

int mic_beam_get_capture_position(struct mic_beam* beam, uint64_t stream_frames_read,
                                  int64_t* frames, int64_t* time_ns) {
    struct timespec now_ts, hw_ts;
    unsigned int avail = 0;

    if (!beam || !frames || !time_ns) return -EINVAL;
    clock_gettime(CLOCK_MONOTONIC, &now_ts);
    int64_t now_ns = (int64_t)now_ts.tv_sec * 1000000000LL + (int64_t)now_ts.tv_nsec;

    pthread_mutex_lock(&beam->lock);
    int64_t buffered = (beam->out_pos < BEAM_HOP) ? (int64_t)(BEAM_HOP - beam->out_pos) : 0;
    if (beam->pcm && pcm_get_htimestamp(beam->pcm, &avail, &hw_ts) == 0 &&
        (hw_ts.tv_sec != 0 || hw_ts.tv_nsec != 0)) {
        int64_t hw_ns = (int64_t)hw_ts.tv_sec * 1000000000LL + (int64_t)hw_ts.tv_nsec;
        if (llabs(hw_ns - now_ns) < 5000000000LL) {
            *frames = (int64_t)stream_frames_read + buffered + (int64_t)avail;
            *time_ns = hw_ns;
            pthread_mutex_unlock(&beam->lock);
            return 0;
        }
    }
    *frames = (int64_t)stream_frames_read + buffered;
    *time_ns = now_ns;
    pthread_mutex_unlock(&beam->lock);
    return 0;
}

void mic_beam_dump(struct mic_beam* beam, int fd) {
    if (!beam) return;
    pthread_mutex_lock(&beam->lock);
    uint32_t now_ms = monotonic_ms();
    uint32_t until_ms = beam->model
                            ? __atomic_load_n(&beam->model->spk_active_until_ms, __ATOMIC_RELAXED)
                            : now_ms;
    uint32_t run_ms =
        beam->model ? __atomic_load_n(&beam->model->spk_nonzero_run_ms, __ATOMIC_RELAXED) : 0U;
    bool spk_active = (int32_t)(until_ms - now_ms) > 0;

    dprintf(fd,
            "  biscuit mic: mode=%s active_beam=%s angle=%ddeg mic=%u spk_active=%d spk_run_ms=%u hold_frames=%zu\n",
            beam_mode_name(beam->beam_mode),
            beam->beam_mode == BEAM_AUTO ? auto_beam_label(beam->auto_active_beam)
                                         : beam_mode_name(beam->beam_mode),
            beam->beam_angle, beam->mic, spk_active ? 1 : 0, run_ms, beam->auto_hold_frames);
    if (beam->beam_mode == BEAM_AUTO && beam->auto_floor_ready) {
        dprintf(fd, "  biscuit auto snr(dB):");
        for (int b = 0; b < IN_AUTO_DIR_BEAMS; b++) {
            dprintf(fd, " %+d:%.1f", kAutoBeamAngles[b],
                    10.0 * log10((double)beam->auto_smooth_snr[b] + 1e-9));
        }
        dprintf(fd, "\n  biscuit auto floor(dB):");
        for (int b = 0; b < IN_AUTO_DIR_BEAMS; b++) {
            double fl = (double)beam->auto_floor_lo[b] + (double)beam->auto_floor_hi[b];
            dprintf(fd, " %+d:%.1f", kAutoBeamAngles[b], 10.0 * log10(fl + 1e-6));
        }
        dprintf(fd, "\n");
    }
    pthread_mutex_unlock(&beam->lock);
}

void mic_beam_close(struct mic_beam* beam) {
    if (!beam) return;
    pcm_close(beam->pcm);
    if (beam->dump_in) fclose(beam->dump_in);
    if (beam->dump_out) fclose(beam->dump_out);
    pthread_mutex_destroy(&beam->lock);
    free(beam);
}
