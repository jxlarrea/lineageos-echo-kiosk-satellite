/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Primary audio HAL for the Echo Dot (3rd gen) (donut). It drives the MT8167
 * sound card directly through TinyALSA with none of Fire OS's proprietary
 * audio libraries:
 *
 *  - Speaker playback: DL1_Playback (PCM 6) at 48 kHz stereo 16-bit over I2S
 *    to the TAS2770 amplifier.
 *  - Line-out jack: the MT8167 internal codec receives the same stream. While
 *    a plug is inserted, the jack plays and the internal speaker mutes at
 *    -127.5 dB.
 *  - 4-microphone TDM capture: TDM_Capture (PCM 1) at 16 kHz, 8 channels
 *    32-bit, where two TLV320AIC3101 stereo ADCs populate channels 0..3 on a
 *    30.0 mm-radius (60.0 mm-diameter) top ring (+X = 0 deg front opposite the
 *    power and line-out ports, +Y = +90 deg left when facing front, -Y = -90
 *    deg right):
 *      ch0 = 180 deg (rear)           ch2 =   0 deg (front)
 *      ch1 = -90 deg (right)          ch3 = +90 deg (left)
 *    Channels 4..7 are unused zero slots.
 *
 * Factory capsule sensitivity multipliers from /proc/idme/miccal.0..3 are
 * normalized by their 4-capsule mean so overall capture gain stays unchanged.
 *
 * Beamforming modes (persist.donut.beamforming):
 *  - 1 / auto (default): rests on a phase-aligned 360-degree omnidirectional
 *    beam (all 4 capsules below 1.4 kHz blended smoothly into front ch2 above
 *    2.8 kHz so horizontal response stays flat within +/-0.75 dB to 7.6 kHz
 *    without the 4.4 kHz ring Bessel null), probes eight horizontal
 *    superdirective MVDR beams (0, +45, +90, +135, +180, -135, -90 and
 *    -45 deg) unconditionally at 8 kHz with ARM NEON so in_read() takes
 *    constant sub-millisecond CPU time and crossfades over 10 ms to the
 *    clearest voice beam. While the internal speaker is active and across
 *    Kiosk Satellite's 1.7 s echo-canceller tail, beam switching and ambient
 *    noise-floor updates freeze: short wake chimes hold the talker's
 *    directional beam, while sustained playback (>= 2.2 s) locks onto the
 *    fixed 360-degree omnidirectional beam so software echo cancellation sees
 *    a stationary linear transfer function.
 *  - 2 / superdirective: fixed-angle 4-mic superdirective MVDR steered to
 *    persist.donut.beam_angle.
 *  - 3 / das: fixed-angle 4-mic delay-and-sum steered to
 *    persist.donut.beam_angle.
 *  - 4 / omni: fixed 360-degree 4-mic omnidirectional beam.
 *  - 0 / off: single raw microphone selected by persist.donut.mic (0..3).
 */

#define LOG_TAG "audio.donut"

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#endif

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#include <cutils/properties.h>
#include <hardware/audio.h>
#include <hardware/hardware.h>
#include <log/log.h>
#include <tinyalsa/asoundlib.h>

#define CARD 0
#define PCM_SPEAKER 6 /* DL1_Playback */
#define PCM_MICS 1 /* TDM_Capture */

#define OUT_RATE 48000
#define OUT_CHANNELS 2
#define OUT_PERIOD 1024
#define OUT_PERIODS 4

#define IN_RATE 16000
#define IN_CHANNELS 8 /* what the TDM link carries */
#define IN_MICS 4 /* the channels with a microphone */
#define IN_FRONT_MIC 2 /* ch2 sits at 0 deg front */
#define IN_PERIOD 320 /* 20 ms */
#define IN_PERIODS 4

#define IN_FIR_TAPS 64 /* 4.0 ms causal FIR at 16 kHz, 2.0 ms group delay */
#define IN_FIR_HISTORY (IN_FIR_TAPS - 1)
#define IN_FIR_CUTOFF_HZ 7600.0
#define IN_FIR_KAISER_BETA 6.0
#define IN_BEAM_NFFT 256
#define IN_SOUND_SPEED 343.0
#define IN_RING_RADIUS_M 0.0300
#define IN_LOOK_ELEV_DEG 10.0

#define IN_AUTO_DIR_BEAMS 8
#define IN_AUTO_OMNI_IDX IN_AUTO_DIR_BEAMS
#define IN_PROBE_TAPS 24 /* 1.5 ms voice-band probe FIR at 16 kHz */
#define IN_PROBE_DECIMATE 2 /* 8 kHz probe rate */
#define IN_PROBE_OFFSET ((IN_FIR_TAPS - IN_PROBE_TAPS) / 2)
#define IN_PROBE_CUTOFF_HZ 3500.0
#define IN_PROBE_KAISER_BETA 5.0
#define IN_XFADE_FRAMES 160 /* 10 ms raised-cosine crossfade */
#define IN_MIN_WIN 32 /* 32 * 20 ms = 640 ms sliding noise-floor window */
#define IN_AUTO_SETTLE_FRAMES 1600 /* 100 ms settle after ADC power-up zeros end */
#define IN_AUTO_HOLD_FRAMES 22400 /* 1.4 s hold across inter-word pauses */

#define IN_SPK_HOLD_MS 1700U
#define IN_SPK_RUN_RESET_MS 400
#define IN_SPK_MEDIA_OMNI_MS 2200U

/*
 * The mixer state Fire OS 6 has while it plays and listens (its
 * mixer_paths.xml, read back from a running Dot): the I2S route to the
 * amplifier, the converters' differential inputs, their 12 dB preamp
 * (24 half dB steps) and their mutes off.
 */
struct mixer_setting {
    const char* name;
    const char* text; /* an enum value, or NULL */
    int value;
};

static const struct mixer_setting kMixerSettings[] = {
        {"Playback State Device Select", NULL, 6},
        {"O03 I05 Switch", NULL, 1},
        {"O04 I06 Switch", NULL, 1},
        {"O05 I05 Switch", NULL, 1},
        {"O06 I06 Switch", NULL, 1},
        {"O09 I03 Switch", NULL, 1},
        {"O10 I04 Switch", NULL, 1},
        {"I2S O03_O04 Switch", NULL, 1},
        {"INT ADDA O03_O04 Switch", NULL, 1},
        {"MRG BT O02 Switch", NULL, 1},
        {"DAIBT Mux", "MRG", 0},
        {"Left PGA Mux", "OPEN", 0},
        {"Right PGA Mux", "OPEN", 0},
        /*
         * 12 dB of analog gain (0.5 dB steps), as Fire OS sets it. Do not
         * raise it to the Echo Dot (2nd gen)'s 36 dB: at full volume this
         * Dot's speaker already drives the microphones to full scale with
         * 12 dB, and a clipped microphone is echo no canceller can remove.
         * More gain would not make the signal cleaner either. The quiet room
         * noise rises with it almost 1 to 1 (10.5 dB for 12 dB), so the
         * microphones and the room set the noise, not the converters.
         */
        {"ADC_A MICPGA Volume Ctrl", NULL, 24},
        {"ADC_B MICPGA Volume Ctrl", NULL, 24},
        {"ADC_A DIF1_L Input Gain", NULL, 0},
        {"ADC_A DIF1_R Input Gain", NULL, 0},
        {"ADC_B DIF1_L Input Gain", NULL, 0},
        {"ADC_B DIF1_R Input Gain", NULL, 0},
        {"ADC_A Left Ip Select ADC_A DIF1_L switch", NULL, 1},
        {"ADC_A Right Ip Select ADC_A DIF1_R switch", NULL, 1},
        {"ADC_B Left Ip Select ADC_B DIF1_L switch", NULL, 1},
        {"ADC_B Right Ip Select ADC_B DIF1_R switch", NULL, 1},
        {"ADC_A Left Mute", NULL, 0},
        {"ADC_A Right Mute", NULL, 0},
        {"ADC_B Left Mute", NULL, 0},
        {"ADC_B Right Mute", NULL, 0},
};

/*
 * The line out jack. The speaker amplifier hangs on the playback stream
 * itself, so no route takes the speaker out: its digital volume does, at
 * -127.5 dB. The jack plays from the MT8167's own codec, whose headphone
 * outputs stay open until something is plugged in.
 */
static const struct mixer_setting kJackInSettings[] = {
        {"HPOUT Mux", "AUDIO_AMP", 0},
        {"HP Ext Amp Switch", NULL, 1},
        {"PCM Playback Volume", NULL, 0},
};

static const struct mixer_setting kJackOutSettings[] = {
        {"PCM Playback Volume", NULL, 255},
        {"HP Ext Amp Switch", NULL, 0},
        {"HPOUT Mux", "OPEN", 0},
};

static void apply_mixer_settings(const struct mixer_setting* settings, size_t count) {
    struct mixer* mixer = mixer_open(CARD);
    size_t i;

    if (!mixer) {
        ALOGE("cannot open the mixer of card %d", CARD);
        return;
    }
    for (i = 0; i < count; i++) {
        const struct mixer_setting* s = &settings[i];
        struct mixer_ctl* ctl = mixer_get_ctl_by_name(mixer, s->name);
        unsigned int n;
        int ret = 0;

        if (!ctl) {
            ALOGW("no mixer control \"%s\"", s->name);
            continue;
        }
        if (s->text) {
            ret = mixer_ctl_set_enum_by_string(ctl, s->text);
        } else {
            for (n = 0; n < mixer_ctl_get_num_values(ctl) && ret == 0; n++) {
                ret = mixer_ctl_set_value(ctl, n, s->value);
            }
        }
        if (ret != 0) ALOGW("cannot set \"%s\": %d", s->name, ret);
    }
    mixer_close(mixer);
}

#define SETTINGS(x) (x), sizeof(x) / sizeof((x)[0])

/* The kernel's jack detection: 0 with nothing plugged in. */
#define JACK_STATE "/sys/class/switch/h2w/state"

static bool jack_plugged(void) {
    char state = '0';
    int fd = open(JACK_STATE, O_RDONLY | O_CLOEXEC);

    if (fd < 0) return false;
    if (read(fd, &state, 1) != 1) state = '0';
    close(fd);
    return state != '0';
}

/* Follows the jack for as long as the audio service runs. */
static void* jack_thread(void* arg __unused) {
    bool plugged = false;

    for (;;) {
        bool now = jack_plugged();

        if (now != plugged) {
            ALOGI("line out %s", now ? "plugged in, the speaker is off" : "unplugged");
            if (now) {
                apply_mixer_settings(SETTINGS(kJackInSettings));
            } else {
                apply_mixer_settings(SETTINGS(kJackOutSettings));
            }
            plugged = now;
        }
        usleep(500000);
    }
    return NULL;
}

static uint32_t monotonic_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)((uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L));
}

static bool buffer_has_audio(const int16_t* pcm, size_t samples) {
    for (size_t i = 0; i < samples; i++) {
        int s = pcm[i];
        if (s > 8 || s < -8) return true;
    }
    return false;
}

struct donut_device {
    struct audio_hw_device device;
    pthread_mutex_t lock;
    bool mic_muted;
    uint32_t spk_active_until_ms;
    uint32_t spk_nonzero_run_ms;
};

/* The speaker ------------------------------------------------------------ */

struct donut_stream_out {
    struct audio_stream_out stream;
    struct donut_device* adev;
    pthread_mutex_t lock;
    struct pcm* pcm;
    uint64_t frames_written;
    uint64_t standby_frames;
    uint32_t nonzero_run_ms;
    uint32_t last_nonzero_ms;
};

#define OUT(s) ((struct donut_stream_out*)(s))

static const struct pcm_config kOutConfig = {
        .channels = OUT_CHANNELS,
        .rate = OUT_RATE,
        .period_size = OUT_PERIOD,
        .period_count = OUT_PERIODS,
        .format = PCM_FORMAT_S16_LE,
        .start_threshold = OUT_PERIOD * 2,
};

static uint32_t out_get_sample_rate(const struct audio_stream* stream __unused) {
    return OUT_RATE;
}

static int out_set_sample_rate(struct audio_stream* stream __unused, uint32_t rate __unused) {
    return -ENOSYS;
}

static size_t out_get_buffer_size(const struct audio_stream* stream __unused) {
    return OUT_PERIOD * OUT_CHANNELS * sizeof(int16_t);
}

static audio_channel_mask_t out_get_channels(const struct audio_stream* stream __unused) {
    return AUDIO_CHANNEL_OUT_STEREO;
}

static audio_format_t out_get_format(const struct audio_stream* stream __unused) {
    return AUDIO_FORMAT_PCM_16_BIT;
}

static int out_set_format(struct audio_stream* stream __unused, audio_format_t format __unused) {
    return -ENOSYS;
}

static int out_standby(struct audio_stream* stream) {
    struct donut_stream_out* out = OUT(stream);

    pthread_mutex_lock(&out->lock);
    if (out->pcm) {
        pcm_close(out->pcm);
        out->pcm = NULL;
    }
    out->nonzero_run_ms = 0;
    if (out->adev) {
        __atomic_store_n(&out->adev->spk_nonzero_run_ms, 0U, __ATOMIC_RELAXED);
    }
    pthread_mutex_unlock(&out->lock);
    return 0;
}

static int out_dump(const struct audio_stream* stream __unused, int fd __unused) {
    return 0;
}

static audio_devices_t out_get_device(const struct audio_stream* stream __unused) {
    return AUDIO_DEVICE_OUT_SPEAKER;
}

static int out_set_device(struct audio_stream* stream __unused, audio_devices_t device __unused) {
    return 0;
}

static int out_set_parameters(struct audio_stream* stream __unused, const char* kv __unused) {
    return 0;
}

static char* out_get_parameters(const struct audio_stream* stream __unused,
                                const char* keys __unused) {
    return strdup("");
}

static int out_add_audio_effect(const struct audio_stream* stream __unused,
                                effect_handle_t effect __unused) {
    return 0;
}

static int out_remove_audio_effect(const struct audio_stream* stream __unused,
                                   effect_handle_t effect __unused) {
    return 0;
}

static uint32_t out_get_latency(const struct audio_stream_out* stream __unused) {
    return OUT_PERIOD * OUT_PERIODS * 1000 / OUT_RATE;
}

static ssize_t out_write(struct audio_stream_out* stream, const void* buffer, size_t bytes) {
    struct donut_stream_out* out = OUT(stream);
    size_t frames = bytes / (OUT_CHANNELS * sizeof(int16_t));
    int ret = 0;

    pthread_mutex_lock(&out->lock);
    if (!out->pcm) {
        /* tinyalsa writes the period it got back into the config. */
        struct pcm_config config = kOutConfig;
        out->standby_frames = out->frames_written;
        out->pcm = pcm_open(CARD, PCM_SPEAKER, PCM_OUT | PCM_MONOTONIC, &config);
        if (!out->pcm || !pcm_is_ready(out->pcm)) {
            ALOGE("cannot open the speaker: %s", out->pcm ? pcm_get_error(out->pcm) : "no memory");
            if (out->pcm) pcm_close(out->pcm);
            out->pcm = NULL;
            ret = -ENODEV;
        }
    }
    if (out->pcm) {
        bool active = buffer_has_audio((const int16_t*)buffer, frames * OUT_CHANNELS);
        ret = pcm_write(out->pcm, buffer, bytes);
        if (ret != 0) {
            ALOGW("speaker write failed: %s", pcm_get_error(out->pcm));
        } else if (out->adev) {
            uint32_t now_ms = monotonic_ms();
            if (active) {
                uint32_t dur_ms = (uint32_t)(frames * 1000ULL / OUT_RATE);
                if (dur_ms == 0) dur_ms = 1;
                if (out->nonzero_run_ms == 0 ||
                    (int32_t)(now_ms - out->last_nonzero_ms) > IN_SPK_RUN_RESET_MS) {
                    out->nonzero_run_ms = dur_ms;
                } else if (out->nonzero_run_ms < 600000U) {
                    out->nonzero_run_ms += dur_ms;
                }
                out->last_nonzero_ms = now_ms;
                __atomic_store_n(&out->adev->spk_nonzero_run_ms, out->nonzero_run_ms,
                                 __ATOMIC_RELAXED);
                __atomic_store_n(&out->adev->spk_active_until_ms, now_ms + IN_SPK_HOLD_MS,
                                 __ATOMIC_RELAXED);
            } else if (out->nonzero_run_ms > 0 &&
                       (int32_t)(now_ms - out->last_nonzero_ms) > IN_SPK_RUN_RESET_MS) {
                out->nonzero_run_ms = 0;
                __atomic_store_n(&out->adev->spk_nonzero_run_ms, 0U, __ATOMIC_RELAXED);
            }
        }
    }
    if (ret == 0) out->frames_written += frames;
    pthread_mutex_unlock(&out->lock);

    /* Keep AudioFlinger's pace when the card does not take the audio. */
    if (ret != 0) usleep(frames * 1000000ULL / OUT_RATE);
    return bytes;
}

static int out_get_render_position(const struct audio_stream_out* stream __unused,
                                   uint32_t* dsp_frames __unused) {
    return -ENOSYS;
}

static int out_get_presentation_position(const struct audio_stream_out* stream, uint64_t* frames,
                                         struct timespec* timestamp) {
    struct donut_stream_out* out = (struct donut_stream_out*)stream;
    unsigned int avail;
    int ret = -ENODATA;

    pthread_mutex_lock(&out->lock);
    if (out->pcm && pcm_get_htimestamp(out->pcm, &avail, timestamp) == 0) {
        int64_t queued = (int64_t)pcm_get_buffer_size(out->pcm) - avail;
        int64_t played = (int64_t)out->frames_written - queued;

        if (played >= 0 && (played > (int64_t)out->standby_frames || out->standby_frames == 0)) {
            *frames = (uint64_t)played;
            ret = 0;
        }
    }
    pthread_mutex_unlock(&out->lock);
    return ret;
}

static int adev_open_output_stream(struct audio_hw_device* dev, audio_io_handle_t handle __unused,
                                   audio_devices_t devices __unused,
                                   audio_output_flags_t flags __unused, struct audio_config* config,
                                   struct audio_stream_out** stream_out,
                                   const char* address __unused) {
    struct donut_stream_out* out = calloc(1, sizeof(*out));
    struct audio_stream_out* s;

    if (!out) return -ENOMEM;
    pthread_mutex_init(&out->lock, NULL);
    out->adev = (struct donut_device*)dev;
    config->sample_rate = OUT_RATE;
    config->channel_mask = AUDIO_CHANNEL_OUT_STEREO;
    config->format = AUDIO_FORMAT_PCM_16_BIT;

    s = &out->stream;
    s->common.get_sample_rate = out_get_sample_rate;
    s->common.set_sample_rate = out_set_sample_rate;
    s->common.get_buffer_size = out_get_buffer_size;
    s->common.get_channels = out_get_channels;
    s->common.get_format = out_get_format;
    s->common.set_format = out_set_format;
    s->common.standby = out_standby;
    s->common.dump = out_dump;
    s->common.get_device = out_get_device;
    s->common.set_device = out_set_device;
    s->common.set_parameters = out_set_parameters;
    s->common.get_parameters = out_get_parameters;
    s->common.add_audio_effect = out_add_audio_effect;
    s->common.remove_audio_effect = out_remove_audio_effect;
    s->get_latency = out_get_latency;
    s->write = out_write;
    s->get_render_position = out_get_render_position;
    s->get_presentation_position = out_get_presentation_position;
    *stream_out = s;
    return 0;
}

static void adev_close_output_stream(struct audio_hw_device* dev __unused,
                                     struct audio_stream_out* stream) {
    out_standby(&stream->common);
    free(stream);
}

/* The 4-microphone beamformer -------------------------------------------- */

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

/* Measured 4-capsule coordinates in meters (+X = 0 deg front, +Y = +90 deg left). */
static const double kMicPos[IN_MICS][2] = {
        {-IN_RING_RADIUS_M, 0.0}, /* ch0: 180 deg (rear) */
        {0.0, -IN_RING_RADIUS_M}, /* ch1: -90 deg (right) */
        {+IN_RING_RADIUS_M, 0.0}, /* ch2:   0 deg (front) */
        {0.0, +IN_RING_RADIUS_M}, /* ch3: +90 deg (left) */
};

static const int kAutoBeamAngles[IN_AUTO_DIR_BEAMS] = {
        0, 45, 90, 135, 180, -135, -90, -45,
};

static float gMicCal[IN_MICS] = {1.0f, 1.0f, 1.0f, 1.0f};
static float gAutoBeamBank[IN_AUTO_DIR_BEAMS + 1][IN_MICS][IN_FIR_TAPS]
        __attribute__((aligned(16)));
static float gAutoProbeLo[IN_MICS][IN_PROBE_TAPS][4] __attribute__((aligned(16)));
static float gAutoProbeHi[IN_MICS][IN_PROBE_TAPS][4] __attribute__((aligned(16)));
static float gAutoXfadeWeights[IN_XFADE_FRAMES];
static pthread_once_t gTablesOnce = PTHREAD_ONCE_INIT;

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

static void solve_4x4_cpx(const struct cpx A[IN_MICS][IN_MICS], const struct cpx d[IN_MICS],
                          struct cpx x[IN_MICS]) {
    struct cpx M[IN_MICS][IN_MICS + 1];
    for (int r = 0; r < IN_MICS; r++) {
        for (int c = 0; c < IN_MICS; c++) M[r][c] = A[r][c];
        M[r][IN_MICS] = d[r];
    }
    for (int k = 0; k < IN_MICS; k++) {
        int piv = k;
        double best = cpx_abs2(M[k][k]);
        for (int r = k + 1; r < IN_MICS; r++) {
            double v = cpx_abs2(M[r][k]);
            if (v > best) {
                best = v;
                piv = r;
            }
        }
        if (piv != k) {
            for (int c = k; c <= IN_MICS; c++) {
                struct cpx tmp = M[k][c];
                M[k][c] = M[piv][c];
                M[piv][c] = tmp;
            }
        }
        for (int r = k + 1; r < IN_MICS; r++) {
            struct cpx f = cpx_div(M[r][k], M[k][k]);
            for (int c = k; c <= IN_MICS; c++) {
                M[r][c] = cpx_sub(M[r][c], cpx_mul(f, M[k][c]));
            }
        }
    }
    for (int r = IN_MICS - 1; r >= 0; r--) {
        struct cpx s = M[r][IN_MICS];
        for (int c = r + 1; c < IN_MICS; c++) {
            s = cpx_sub(s, cpx_mul(M[r][c], x[c]));
        }
        x[r] = cpx_div(s, M[r][r]);
    }
}

static void build_beam_fir_custom(enum beam_mode mode, int angle_deg, int fir_taps,
                                  double cutoff_hz, double kaiser_beta, float* out_fir,
                                  size_t mic_stride) {
    for (unsigned int m = 0; m < IN_MICS; m++) {
        memset(out_fir + (size_t)m * mic_stride, 0, (size_t)fir_taps * sizeof(float));
    }

    const int nbins = IN_BEAM_NFFT / 2 + 1;
    struct cpx* wstar = calloc((size_t)IN_MICS * (size_t)nbins, sizeof(*wstar));
    if (!wstar) {
        out_fir[(size_t)IN_FRONT_MIC * mic_stride + (size_t)(fir_taps / 2)] = 1.0f;
        return;
    }

    const double max_norm2 = (mode == BEAM_DAS) ? 0.26 : 0.65;
    const double az = (double)angle_deg * M_PI / 180.0;
    const double el = IN_LOOK_ELEV_DEG * M_PI / 180.0;
    const double ux = cos(el) * cos(az);
    const double uy = cos(el) * sin(az);
    double tau[IN_MICS];

    for (unsigned int m = 0; m < IN_MICS; m++) {
        tau[m] = -(kMicPos[m][0] * ux + kMicPos[m][1] * uy) / IN_SOUND_SPEED;
    }

    for (int k = 0; k < nbins; k++) {
        double f = (double)k * (double)IN_RATE / (double)IN_BEAM_NFFT;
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
            double w_base[IN_MICS];
            for (unsigned int m = 0; m < IN_MICS; m++) {
                w_base[m] = (1.0 - alpha) / (double)IN_MICS;
            }
            w_base[IN_FRONT_MIC] += alpha;

            double w = 2.0 * M_PI * f;
            double g2_sum = 0.0;
            for (int a = 0; a < 36; a++) {
                double ar = (double)a * (2.0 * M_PI / 36.0);
                double ca = cos(ar);
                double sa = sin(ar);
                struct cpx acc_az = cpx_make(0.0, 0.0);
                for (unsigned int m = 0; m < IN_MICS; m++) {
                    double t_az = -(kMicPos[m][0] * ca + kMicPos[m][1] * sa) / IN_SOUND_SPEED;
                    struct cpx e = cpx_expj(-w * t_az);
                    acc_az.r += w_base[m] * e.r;
                    acc_az.i += w_base[m] * e.i;
                }
                g2_sum += cpx_abs2(acc_az);
            }
            double rms_gain = sqrt(g2_sum / 36.0);
            double scale = 1.0 / (rms_gain > 0.25 ? rms_gain : 0.25);
            for (unsigned int m = 0; m < IN_MICS; m++) {
                wstar[m * nbins + k] = cpx_make(w_base[m] * scale, 0.0);
            }
            continue;
        }

        if (k == 0 || f < 60.0) {
            for (unsigned int m = 0; m < IN_MICS; m++) {
                wstar[m * nbins + k] = cpx_make(1.0 / (double)IN_MICS, 0.0);
            }
            continue;
        }

        double w = 2.0 * M_PI * f;
        struct cpx d[IN_MICS];
        for (unsigned int m = 0; m < IN_MICS; m++) {
            d[m] = cpx_expj(-w * tau[m]);
        }

        double target_norm2 = max_norm2;
        if (f < 350.0) {
            double u = (f - 60.0) / (350.0 - 60.0);
            if (u < 0.0) u = 0.0;
            u = u * u * (3.0 - 2.0 * u);
            target_norm2 = (1.0 / (double)IN_MICS) + u * (max_norm2 - (1.0 / (double)IN_MICS));
        }

        struct cpx gamma0[IN_MICS][IN_MICS];
        for (int i = 0; i < IN_MICS; i++) {
            for (int j = 0; j < IN_MICS; j++) {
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
        struct cpx wm[IN_MICS];
        for (int m = 0; m < IN_MICS; m++) wm[m] = cpx_make(1.0 / (double)IN_MICS, 0.0);
        for (int iter = 0; iter < 28; iter++) {
            double reg = (iter == 0) ? lo : 0.5 * (lo + hi);
            struct cpx G[IN_MICS][IN_MICS];
            struct cpx ginv_d[IN_MICS];
            for (int i = 0; i < IN_MICS; i++) {
                for (int j = 0; j < IN_MICS; j++) {
                    G[i][j] = gamma0[i][j];
                    if (i == j) G[i][j].r += reg;
                }
            }
            solve_4x4_cpx(G, d, ginv_d);
            struct cpx denom = cpx_make(0.0, 0.0);
            for (int m = 0; m < IN_MICS; m++) {
                denom = cpx_add(denom, cpx_mul(cpx_conj(d[m]), ginv_d[m]));
            }
            double norm2 = 0.0;
            for (int m = 0; m < IN_MICS; m++) {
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

        double bin_hz = (double)IN_RATE / (double)IN_BEAM_NFFT;
        double edge = (fabs(f - cutoff_hz) < 0.5 * bin_hz) ? 0.5 : 1.0;
        for (unsigned int m = 0; m < IN_MICS; m++) {
            wstar[m * nbins + k] = cpx_make(edge * wm[m].r, -edge * wm[m].i);
        }
    }

    const double tap_span = (double)(fir_taps - 1);
    const double center = 0.5 * tap_span;
    const double kaiser_denom = bessel_i0(kaiser_beta);
    const int k_max = (int)ceil(cutoff_hz * (double)IN_BEAM_NFFT / (double)IN_RATE) + 2;

    for (unsigned int m = 0; m < IN_MICS; m++) {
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
    for (unsigned int m = 0; m < IN_MICS; m++) {
        const float* dst = out_fir + (size_t)m * mic_stride;
        double tm = (mode == BEAM_OMNI) ? 0.0 : tau[m];
        struct cpx dm = cpx_expj(-w1k * tm);
        struct cpx fm = cpx_make(0.0, 0.0);
        for (int t = 0; t < fir_taps; t++) {
            struct cpx ej = cpx_expj(w1k * (double)t / (double)IN_RATE);
            fm.r += (double)dst[t] * ej.r;
            fm.i += (double)dst[t] * ej.i;
        }
        h1k = cpx_add(h1k, cpx_mul(dm, fm));
    }
    double mag1k = cpx_abs(h1k);
    if (mag1k > 1e-6) {
        float scale = (float)(1.0 / mag1k);
        for (unsigned int m = 0; m < IN_MICS; m++) {
            float* dst = out_fir + (size_t)m * mic_stride;
            for (int t = 0; t < fir_taps; t++) {
                dst[t] *= scale;
            }
        }
    }
}

static void build_beam_fir(enum beam_mode mode, int angle_deg,
                           float out_fir[IN_MICS][IN_FIR_TAPS]) {
    build_beam_fir_custom(mode, angle_deg, IN_FIR_TAPS, IN_FIR_CUTOFF_HZ, IN_FIR_KAISER_BETA,
                          &out_fir[0][0], IN_FIR_TAPS);
}

static void load_mic_calibration(void) {
    long long raw[IN_MICS] = {0};
    bool valid[IN_MICS] = {false};
    double valid_sum = 0.0;
    unsigned int valid_count = 0;

    for (unsigned int m = 0; m < IN_MICS; m++) {
        char path[40];
        char buf[32] = {0};
        snprintf(path, sizeof(path), "/proc/idme/miccal.%u", m);
        int fd = open(path, O_RDONLY | O_CLOEXEC);
        if (fd >= 0) {
            ssize_t n = read(fd, buf, sizeof(buf) - 1);
            close(fd);
            if (n > 0) {
                char* end = NULL;
                long long parsed = strtoll(buf, &end, 10);
                if (end != buf && parsed >= 4096LL && parsed <= 2147483647LL) {
                    raw[m] = parsed;
                    valid[m] = true;
                    valid_sum += (double)parsed;
                    valid_count++;
                }
            }
        }
    }

    if (valid_count > 0) {
        double mean = valid_sum / (double)valid_count;
        if (mean > 1.0) {
            for (unsigned int m = 0; m < IN_MICS; m++) {
                gMicCal[m] = valid[m] ? (float)((double)raw[m] / mean) : 1.0f;
            }
        }
        ALOGI("loaded 4-mic factory calibration (%u/%u): %.3f %.3f %.3f %.3f", valid_count, IN_MICS,
              gMicCal[0], gMicCal[1], gMicCal[2], gMicCal[3]);
    }
}

static void init_beam_tables(void) {
    load_mic_calibration();

    float probe_fir[IN_MICS][IN_PROBE_TAPS];
    for (int b = 0; b < IN_AUTO_DIR_BEAMS; b++) {
        build_beam_fir(BEAM_SUPERDIRECTIVE, kAutoBeamAngles[b], gAutoBeamBank[b]);
        build_beam_fir_custom(BEAM_SUPERDIRECTIVE, kAutoBeamAngles[b], IN_PROBE_TAPS,
                              IN_PROBE_CUTOFF_HZ, IN_PROBE_KAISER_BETA, &probe_fir[0][0],
                              IN_PROBE_TAPS);
        for (unsigned int m = 0; m < IN_MICS; m++) {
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
    ALOGW("unknown persist.donut.beamforming \"%s\", using auto", prop);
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
            "+0deg", "+45deg", "+90deg", "+135deg", "+180deg", "-135deg", "-90deg", "-45deg",
            "omni",
    };
    if (idx < 0 || idx > IN_AUTO_OMNI_IDX) return "omni";
    return kLabels[idx];
}

/* The microphones -------------------------------------------------------- */

struct donut_stream_in {
    struct audio_stream_in stream;
    struct donut_device* adev;
    pthread_mutex_t lock;
    struct pcm* pcm;
    unsigned int channels; /* what Android reads: 1 or 2 */
    unsigned int mic;
    enum beam_mode beam_mode;
    int beam_angle;
    bool beam_debug;
    bool beam_loaded;
    size_t check_frames;
    float beam_fir[IN_MICS][IN_FIR_TAPS] __attribute__((aligned(16)));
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
    int32_t raw[IN_PERIOD * IN_CHANNELS];
    float mic_buf[IN_MICS][IN_FIR_HISTORY + IN_PERIOD] __attribute__((aligned(16)));
    int16_t raw_front[IN_PERIOD];
    int16_t raw_mic[IN_PERIOD];
    int16_t raw_aux[IN_PERIOD];
    int16_t hop_out[IN_PERIOD * 2];
    size_t hop_pos;
    bool adc_awake;
    bool fir_primed;
    uint64_t frames_read;
};

#define IN(s) ((struct donut_stream_in*)(s))

static const struct pcm_config kInConfig = {
        .channels = IN_CHANNELS,
        .rate = IN_RATE,
        .period_size = IN_PERIOD,
        .period_count = IN_PERIODS,
        .format = PCM_FORMAT_S32_LE,
};

static void reset_auto_beam_state(struct donut_stream_in* in) {
    memset(in->auto_hist_lo, 0, sizeof(in->auto_hist_lo));
    memset(in->auto_hist_hi, 0, sizeof(in->auto_hist_hi));
    memset(in->auto_floor_lo, 0, sizeof(in->auto_floor_lo));
    memset(in->auto_floor_hi, 0, sizeof(in->auto_floor_hi));
    memset(in->auto_dc_state, 0, sizeof(in->auto_dc_state));
    memset(in->auto_lp_state, 0, sizeof(in->auto_lp_state));
    for (int b = 0; b < IN_AUTO_DIR_BEAMS; b++) {
        in->auto_smooth_snr[b] = 1.0f;
    }
    in->auto_hist_len = 0;
    in->auto_hist_pos = 0;
    in->auto_floor_ready = false;
    in->auto_settle_frames = 0;
    in->auto_hold_frames = 0;
    in->auto_active_beam = IN_AUTO_OMNI_IDX;
    in->auto_prev_beam = IN_AUTO_OMNI_IDX;
    in->auto_xfade_rem = 0;
}

static void in_load_beam_props(struct donut_stream_in* in, bool force) {
    char prop[PROPERTY_VALUE_MAX];
    property_get("persist.donut.beamforming", prop, "");
    enum beam_mode mode = parse_beam_mode(prop);

    int raw_mic = property_get_int32("persist.donut.mic", 0);
    unsigned int mic = (unsigned int)((raw_mic % (int)IN_MICS + (int)IN_MICS) % (int)IN_MICS);
    int angle = property_get_int32("persist.donut.beam_angle", 0) % 360;
    if (angle > 180) angle -= 360;
    if (angle <= -180) angle += 360;
    bool debug = property_get_bool("persist.donut.beam_debug", false);

    in->beam_debug = debug;
    if (!force && in->beam_loaded && mode == in->beam_mode && angle == in->beam_angle &&
        mic == in->mic) {
        return;
    }

    enum beam_mode prev_mode = in->beam_mode;
    in->beam_mode = mode;
    in->beam_angle = angle;
    in->mic = mic;
    in->beam_loaded = true;
    if (mode == BEAM_AUTO) {
        if (force || prev_mode != BEAM_AUTO) {
            reset_auto_beam_state(in);
        }
    } else if (mode != BEAM_OFF) {
        build_beam_fir(mode, angle, in->beam_fir);
    }
    ALOGI("microphone capture: beamforming=%s angle=%ddeg mic=%u", beam_mode_name(mode), angle,
          mic);
}

static inline int16_t clamp_s16_long(long v) {
    if (v > 32767L) return 32767;
    if (v < -32768L) return -32768;
    return (int16_t)v;
}

static void steer_auto_beam(struct donut_stream_in* in, int next_beam, float score,
                            const char* reason) {
    if (next_beam == in->auto_active_beam) return;
    int old_beam = in->auto_active_beam;
    in->auto_prev_beam = old_beam;
    in->auto_active_beam = next_beam;
    in->auto_xfade_rem = IN_XFADE_FRAMES;
    if (in->beam_debug) {
        ALOGI("adaptive beam (%s): %s -> %s (score=%.1fdB)", reason, auto_beam_label(old_beam),
              auto_beam_label(next_beam), 10.0 * log10((double)score + 1e-9));
    }
}

/*
 * Run the 8-beam 8 kHz NEON probe unconditionally on every 20 ms capture
 * period so in_read() takes identical sub-millisecond CPU time across idle
 * listening and loud playback, keeping CaptureClock's echo-reference slack
 * completely steady.
 */
static void probe_auto_beams(struct donut_stream_in* in, float elo[IN_AUTO_DIR_BEAMS],
                             float ehi[IN_AUTO_DIR_BEAMS]) {
    const size_t probe_frames = IN_PERIOD / IN_PROBE_DECIMATE;
    const float inv_frames = 1.0f / (float)probe_frames;

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
    float32x4_t dc0 = vld1q_f32(&in->auto_dc_state[0]);
    float32x4_t dc1 = vld1q_f32(&in->auto_dc_state[4]);
    float32x4_t lp0 = vld1q_f32(&in->auto_lp_state[0]);
    float32x4_t lp1 = vld1q_f32(&in->auto_lp_state[4]);
    float32x4_t sq_lo0 = vdupq_n_f32(0.0f);
    float32x4_t sq_lo1 = vdupq_n_f32(0.0f);
    float32x4_t sq_hi0 = vdupq_n_f32(0.0f);
    float32x4_t sq_hi1 = vdupq_n_f32(0.0f);

    for (size_t o = 0; o < IN_PERIOD; o += IN_PROBE_DECIMATE) {
        size_t idx = o + IN_PROBE_OFFSET;
        const float* p0 = in->mic_buf[0] + idx;
        const float* p1 = in->mic_buf[1] + idx;
        const float* p2 = in->mic_buf[2] + idx;
        const float* p3 = in->mic_buf[3] + idx;
        float32x4_t y0 = vdupq_n_f32(0.0f);
        float32x4_t y1 = vdupq_n_f32(0.0f);
        for (int t = 0; t < IN_PROBE_TAPS; t++) {
            float s0 = p0[t], s1 = p1[t], s2 = p2[t], s3 = p3[t];
            y0 = vmlaq_n_f32(y0, vld1q_f32(gAutoProbeLo[0][t]), s0);
            y1 = vmlaq_n_f32(y1, vld1q_f32(gAutoProbeHi[0][t]), s0);
            y0 = vmlaq_n_f32(y0, vld1q_f32(gAutoProbeLo[1][t]), s1);
            y1 = vmlaq_n_f32(y1, vld1q_f32(gAutoProbeHi[1][t]), s1);
            y0 = vmlaq_n_f32(y0, vld1q_f32(gAutoProbeLo[2][t]), s2);
            y1 = vmlaq_n_f32(y1, vld1q_f32(gAutoProbeHi[2][t]), s2);
            y0 = vmlaq_n_f32(y0, vld1q_f32(gAutoProbeLo[3][t]), s3);
            y1 = vmlaq_n_f32(y1, vld1q_f32(gAutoProbeHi[3][t]), s3);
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

    vst1q_f32(&in->auto_dc_state[0], dc0);
    vst1q_f32(&in->auto_dc_state[4], dc1);
    vst1q_f32(&in->auto_lp_state[0], lp0);
    vst1q_f32(&in->auto_lp_state[4], lp1);
    float32x4_t ones = vdupq_n_f32(1.0f);
    vst1q_f32(&elo[0], vmlaq_n_f32(ones, sq_lo0, inv_frames));
    vst1q_f32(&elo[4], vmlaq_n_f32(ones, sq_lo1, inv_frames));
    vst1q_f32(&ehi[0], vmlaq_n_f32(ones, sq_hi0, inv_frames));
    vst1q_f32(&ehi[4], vmlaq_n_f32(ones, sq_hi1, inv_frames));
#else
    float sq_lo[IN_AUTO_DIR_BEAMS] = {0};
    float sq_hi[IN_AUTO_DIR_BEAMS] = {0};
    for (size_t o = 0; o < IN_PERIOD; o += IN_PROBE_DECIMATE) {
        size_t idx = o + IN_PROBE_OFFSET;
        for (int b = 0; b < IN_AUTO_DIR_BEAMS; b++) {
            float y = 0.0f;
            if (b < 4) {
                for (int t = 0; t < IN_PROBE_TAPS; t++) {
                    for (unsigned int m = 0; m < IN_MICS; m++) {
                        y += in->mic_buf[m][idx + (size_t)t] * gAutoProbeLo[m][t][b];
                    }
                }
            } else {
                int bh = b - 4;
                for (int t = 0; t < IN_PROBE_TAPS; t++) {
                    for (unsigned int m = 0; m < IN_MICS; m++) {
                        y += in->mic_buf[m][idx + (size_t)t] * gAutoProbeHi[m][t][bh];
                    }
                }
            }
            float dc = 0.85f * in->auto_dc_state[b] + 0.15f * y;
            float v = y - dc;
            float lp = 0.42f * in->auto_lp_state[b] + 0.58f * v;
            float hi = v - lp;
            in->auto_dc_state[b] = dc;
            in->auto_lp_state[b] = lp;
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

static void update_auto_beam(struct donut_stream_in* in) {
    float probe_elo[IN_AUTO_DIR_BEAMS];
    float probe_ehi[IN_AUTO_DIR_BEAMS];
    probe_auto_beams(in, probe_elo, probe_ehi);

    uint32_t now_ms = monotonic_ms();
    uint32_t until_ms =
            in->adev ? __atomic_load_n(&in->adev->spk_active_until_ms, __ATOMIC_RELAXED) : now_ms;
    uint32_t run_ms =
            in->adev ? __atomic_load_n(&in->adev->spk_nonzero_run_ms, __ATOMIC_RELAXED) : 0U;
    bool spk_active = (int32_t)(until_ms - now_ms) > 0;

    if (spk_active) {
        if (run_ms >= IN_SPK_MEDIA_OMNI_MS && in->auto_active_beam != IN_AUTO_OMNI_IDX) {
            in->auto_hold_frames = 0;
            steer_auto_beam(in, IN_AUTO_OMNI_IDX, 1.0f, "media-omni");
        }
        return;
    }

    /* Wait until the two TLV320AIC3101 ADCs finish their ~100 ms power-up
     * silent ramp before seeding the noise-floor history. */
    if (!in->adc_awake) {
        return;
    }
    if (in->auto_settle_frames < IN_AUTO_SETTLE_FRAMES) {
        in->auto_settle_frames += IN_PERIOD;
        return;
    }

    int cur_len = in->auto_hist_len < IN_MIN_WIN ? in->auto_hist_len + 1 : IN_MIN_WIN;
    bool all_stationary = (cur_len >= IN_MIN_WIN);

    for (int b = 0; b < IN_AUTO_DIR_BEAMS; b++) {
        float elo = probe_elo[b];
        float ehi = probe_ehi[b];
        in->auto_hist_lo[b][in->auto_hist_pos] = elo;
        in->auto_hist_hi[b][in->auto_hist_pos] = ehi;

        float min_lo = 1e30f, max_lo = 0.0f;
        float min_hi = 1e30f, max_hi = 0.0f;
        for (int i = 0; i < cur_len; i++) {
            float vlo = in->auto_hist_lo[b][i];
            float vhi = in->auto_hist_hi[b][i];
            if (vlo < min_lo) min_lo = vlo;
            if (vlo > max_lo) max_lo = vlo;
            if (vhi < min_hi) min_hi = vhi;
            if (vhi > max_hi) max_hi = vhi;
        }

        float est_lo = min_lo * 2.20f;
        float est_hi = min_hi * 2.20f;
        bool stat_lo = (cur_len >= IN_MIN_WIN) && (max_lo < min_lo * 6.0f + 8.0f);
        bool stat_hi = (cur_len >= IN_MIN_WIN) && (max_hi < min_hi * 6.0f + 8.0f);
        if (!stat_lo || !stat_hi) all_stationary = false;

        if (!in->auto_floor_ready) {
            in->auto_floor_lo[b] = elo * 1.35f;
            in->auto_floor_hi[b] = ehi * 1.35f;
            in->auto_smooth_snr[b] = 1.0f;
        } else {
            if (est_lo <= in->auto_floor_lo[b] || stat_lo) {
                in->auto_floor_lo[b] = est_lo;
            } else {
                in->auto_floor_lo[b] *= 1.008f;
            }
            if (est_hi <= in->auto_floor_hi[b] || stat_hi) {
                in->auto_floor_hi[b] = est_hi;
            } else {
                in->auto_floor_hi[b] *= 1.008f;
            }
            float snr_lo = elo / (in->auto_floor_lo[b] + 3.0f);
            float snr_hi = ehi / (in->auto_floor_hi[b] + 3.0f);
            float snr = snr_lo > snr_hi ? snr_lo : snr_hi;
            in->auto_smooth_snr[b] = 0.65f * in->auto_smooth_snr[b] + 0.35f * snr;
        }
    }
    in->auto_floor_ready = true;
    if (in->auto_hist_len < IN_MIN_WIN) in->auto_hist_len++;
    in->auto_hist_pos = (in->auto_hist_pos + 1) % IN_MIN_WIN;
    if (cur_len < 10) return;

    int best_b = 0;
    float best_score = 0.0f;
    float min_lobe = 1e30f;
    float min_floor = 1e30f;
    float lobe_score[IN_AUTO_DIR_BEAMS];
    for (int b = 0; b < IN_AUTO_DIR_BEAMS; b++) {
        int bl = (b + IN_AUTO_DIR_BEAMS - 1) % IN_AUTO_DIR_BEAMS;
        int br = (b + 1) % IN_AUTO_DIR_BEAMS;
        lobe_score[b] = 0.60f * in->auto_smooth_snr[b] + 0.20f * in->auto_smooth_snr[bl] +
                        0.20f * in->auto_smooth_snr[br];
        if (lobe_score[b] > best_score) {
            best_score = lobe_score[b];
            best_b = b;
        }
        if (lobe_score[b] < min_lobe) min_lobe = lobe_score[b];
        float fl = in->auto_floor_lo[b] + in->auto_floor_hi[b];
        if (fl < min_floor) min_floor = fl;
    }

    bool aimed_at_noise =
            (in->auto_active_beam < IN_AUTO_DIR_BEAMS) &&
            ((in->auto_floor_lo[in->auto_active_beam] +
              in->auto_floor_hi[in->auto_active_beam]) > min_floor * 1.4f);
    bool directional = best_score >= min_lobe * 1.45f;

    if (all_stationary && aimed_at_noise && best_score < 1.8f) {
        in->auto_hold_frames = 0;
        steer_auto_beam(in, IN_AUTO_OMNI_IDX, best_score, "stationary-release");
    } else if (best_score >= 2.4f && directional) {
        if (in->auto_active_beam == IN_AUTO_OMNI_IDX) {
            steer_auto_beam(in, best_b, best_score, "voice-onset");
        } else if (!all_stationary && best_b != in->auto_active_beam &&
                   best_score > lobe_score[in->auto_active_beam] * 1.60f) {
            steer_auto_beam(in, best_b, best_score, "voice-track");
        }
        in->auto_hold_frames = IN_AUTO_HOLD_FRAMES;
    } else if (in->auto_hold_frames > 0) {
        if (in->auto_hold_frames <= IN_PERIOD) {
            in->auto_hold_frames = 0;
            steer_auto_beam(in, IN_AUTO_OMNI_IDX, best_score, "idle-omni");
        } else {
            in->auto_hold_frames -= IN_PERIOD;
        }
    }
}

static inline float eval_4mic_fir(const struct donut_stream_in* in, size_t offset,
                                  const float fir[IN_MICS][IN_FIR_TAPS]) {
    const float* p0 = in->mic_buf[0] + offset;
    const float* p1 = in->mic_buf[1] + offset;
    const float* p2 = in->mic_buf[2] + offset;
    const float* p3 = in->mic_buf[3] + offset;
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
    }
    float32x4_t vsum = vaddq_f32(vaddq_f32(v0, v1), vaddq_f32(v2, v3));
    float32x2_t vp = vadd_f32(vget_low_f32(vsum), vget_high_f32(vsum));
    return vget_lane_f32(vpadd_f32(vp, vp), 0);
#else
    float acc = 0.0f;
    for (size_t t = 0; t < IN_FIR_TAPS; t++) {
        acc += p0[t] * fir[0][t] + p1[t] * fir[1][t] + p2[t] * fir[2][t] + p3[t] * fir[3][t];
    }
    return acc;
#endif
}

static void process_capture_hop(struct donut_stream_in* in) {
    in->check_frames += IN_PERIOD;
    if (in->check_frames >= IN_RATE) {
        in->check_frames = 0;
        in_load_beam_props(in, false);
    }

    if (!in->adc_awake) {
        for (size_t n = 0; n < IN_PERIOD && !in->adc_awake; n++) {
            const int32_t* frame = in->raw + n * IN_CHANNELS;
            if (frame[0] != 0 || frame[1] != 0 || frame[2] != 0 || frame[3] != 0) {
                in->adc_awake = true;
            }
        }
    }

    const unsigned int sel_mic = in->mic % IN_MICS;
    const unsigned int aux_mic = (sel_mic + 1U) % IN_MICS;

    for (unsigned int m = 0; m < IN_MICS; m++) {
        float cal = gMicCal[m] * (1.0f / 65536.0f);
        float* work = in->mic_buf[m];
        if (!in->fir_primed) {
            float first = (float)in->raw[m] * cal;
            for (size_t k = 0; k < IN_FIR_HISTORY; k++) {
                work[k] = first;
            }
        }
        float* cur = work + IN_FIR_HISTORY;
        for (size_t n = 0; n < IN_PERIOD; n++) {
            cur[n] = (float)in->raw[n * IN_CHANNELS + m] * cal;
        }
    }

    for (size_t n = 0; n < IN_PERIOD; n++) {
        const int32_t* frame = in->raw + n * IN_CHANNELS;
        in->raw_mic[n] = (int16_t)(frame[sel_mic] >> 16);
        in->raw_aux[n] = (int16_t)(frame[aux_mic] >> 16);
        in->raw_front[n] = (int16_t)(frame[IN_FRONT_MIC] >> 16);
    }

    /* Evaluate the 8-beam NEON probe unconditionally regardless of mode so CPU
     * time per hop stays constant. */
    update_auto_beam(in);

    unsigned int ch = in->channels;
    if (in->adev->mic_muted) {
        memset(in->hop_out, 0, IN_PERIOD * ch * sizeof(int16_t));
    } else if (in->beam_mode == BEAM_OFF) {
        for (size_t i = 0; i < IN_PERIOD; i++) {
            in->hop_out[i * ch] = in->raw_mic[i];
            if (ch == 2) in->hop_out[i * 2 + 1] = in->raw_aux[i];
        }
    } else if (in->beam_mode == BEAM_AUTO) {
        const float (*cur_fir)[IN_FIR_TAPS] = gAutoBeamBank[in->auto_active_beam];
        const float (*prev_fir)[IN_FIR_TAPS] = gAutoBeamBank[in->auto_prev_beam];
        for (size_t i = 0; i < IN_PERIOD; i++) {
            float y = eval_4mic_fir(in, i, cur_fir);
            if (in->auto_xfade_rem > 0) {
                float y_prev = eval_4mic_fir(in, i, prev_fir);
                float w = gAutoXfadeWeights[IN_XFADE_FRAMES - in->auto_xfade_rem];
                y = (1.0f - w) * y_prev + w * y;
                in->auto_xfade_rem--;
            }
            in->hop_out[i * ch] = clamp_s16_long(lrintf(y));
            if (ch == 2) in->hop_out[i * 2 + 1] = in->raw_front[i];
        }
    } else {
        for (size_t i = 0; i < IN_PERIOD; i++) {
            float y = eval_4mic_fir(in, i, in->beam_fir);
            in->hop_out[i * ch] = clamp_s16_long(lrintf(y));
            if (ch == 2) in->hop_out[i * 2 + 1] = in->raw_front[i];
        }
    }

    for (unsigned int m = 0; m < IN_MICS; m++) {
        memmove(in->mic_buf[m], in->mic_buf[m] + IN_PERIOD, IN_FIR_HISTORY * sizeof(float));
    }
    if (in->adc_awake) {
        in->fir_primed = true;
    }
    in->hop_pos = 0;
}

static uint32_t in_get_sample_rate(const struct audio_stream* stream __unused) {
    return IN_RATE;
}

static int in_set_sample_rate(struct audio_stream* stream __unused, uint32_t rate __unused) {
    return -ENOSYS;
}

static size_t in_get_buffer_size(const struct audio_stream* stream) {
    return IN_PERIOD * ((const struct donut_stream_in*)stream)->channels * sizeof(int16_t);
}

static audio_channel_mask_t in_get_channels(const struct audio_stream* stream) {
    return ((const struct donut_stream_in*)stream)->channels == 2 ? AUDIO_CHANNEL_IN_STEREO
                                                                  : AUDIO_CHANNEL_IN_MONO;
}

static audio_format_t in_get_format(const struct audio_stream* stream __unused) {
    return AUDIO_FORMAT_PCM_16_BIT;
}

static int in_set_format(struct audio_stream* stream __unused, audio_format_t format __unused) {
    return -ENOSYS;
}

static int in_standby(struct audio_stream* stream) {
    struct donut_stream_in* in = IN(stream);

    pthread_mutex_lock(&in->lock);
    if (in->pcm) {
        pcm_close(in->pcm);
        in->pcm = NULL;
    }
    in->hop_pos = IN_PERIOD;
    in->adc_awake = false;
    in->fir_primed = false;
    reset_auto_beam_state(in);
    pthread_mutex_unlock(&in->lock);
    return 0;
}

static int in_dump(const struct audio_stream* stream, int fd) {
    struct donut_stream_in* in = (struct donut_stream_in*)stream;

    pthread_mutex_lock(&in->lock);
    uint32_t now_ms = monotonic_ms();
    uint32_t until_ms =
            in->adev ? __atomic_load_n(&in->adev->spk_active_until_ms, __ATOMIC_RELAXED) : now_ms;
    uint32_t run_ms =
            in->adev ? __atomic_load_n(&in->adev->spk_nonzero_run_ms, __ATOMIC_RELAXED) : 0U;
    bool spk_active = (int32_t)(until_ms - now_ms) > 0;

    dprintf(fd,
            "  donut mic: mode=%s active_beam=%s angle=%ddeg mic=%u spk_active=%d spk_run_ms=%u "
            "hold_frames=%zu\n",
            beam_mode_name(in->beam_mode),
            in->beam_mode == BEAM_AUTO ? auto_beam_label(in->auto_active_beam)
                                       : beam_mode_name(in->beam_mode),
            in->beam_angle, in->mic, spk_active ? 1 : 0, run_ms, in->auto_hold_frames);
    if (in->beam_mode == BEAM_AUTO && in->auto_floor_ready) {
        dprintf(fd, "  donut auto snr(dB):");
        for (int b = 0; b < IN_AUTO_DIR_BEAMS; b++) {
            dprintf(fd, " %+d:%.1f", kAutoBeamAngles[b],
                    10.0 * log10((double)in->auto_smooth_snr[b] + 1e-9));
        }
        dprintf(fd, "\n  donut auto floor(dB):");
        for (int b = 0; b < IN_AUTO_DIR_BEAMS; b++) {
            double fl = (double)in->auto_floor_lo[b] + (double)in->auto_floor_hi[b];
            dprintf(fd, " %+d:%.1f", kAutoBeamAngles[b], 10.0 * log10(fl + 1e-6));
        }
        dprintf(fd, "\n");
    }
    pthread_mutex_unlock(&in->lock);
    return 0;
}

static audio_devices_t in_get_device(const struct audio_stream* stream __unused) {
    return AUDIO_DEVICE_IN_BUILTIN_MIC;
}

static int in_set_device(struct audio_stream* stream __unused, audio_devices_t device __unused) {
    return 0;
}

static int in_set_parameters(struct audio_stream* stream __unused, const char* kv __unused) {
    return 0;
}

static char* in_get_parameters(const struct audio_stream* stream __unused,
                               const char* keys __unused) {
    return strdup("");
}

static int in_add_audio_effect(const struct audio_stream* stream __unused,
                               effect_handle_t effect __unused) {
    return 0;
}

static int in_remove_audio_effect(const struct audio_stream* stream __unused,
                                  effect_handle_t effect __unused) {
    return 0;
}

static int in_set_gain(struct audio_stream_in* stream __unused, float gain __unused) {
    return 0;
}

static ssize_t in_read(struct audio_stream_in* stream, void* buffer, size_t bytes) {
    struct donut_stream_in* in = IN(stream);
    int16_t* dst = buffer;
    unsigned int ch = in->channels;
    size_t frames = bytes / (ch * sizeof(int16_t));
    size_t done = 0;
    int ret = 0;

    pthread_mutex_lock(&in->lock);
    if (!in->pcm) {
        struct pcm_config config = kInConfig;
        in->hop_pos = IN_PERIOD;
        in->adc_awake = false;
        in->fir_primed = false;
        reset_auto_beam_state(in);
        in_load_beam_props(in, true);
        in->pcm = pcm_open(CARD, PCM_MICS, PCM_IN | PCM_MONOTONIC, &config);
        if (!in->pcm || !pcm_is_ready(in->pcm)) {
            ALOGE("cannot open the microphones: %s",
                  in->pcm ? pcm_get_error(in->pcm) : "no memory");
            if (in->pcm) pcm_close(in->pcm);
            in->pcm = NULL;
            ret = -ENODEV;
        }
    }
    while (ret == 0 && done < frames) {
        if (in->hop_pos >= IN_PERIOD) {
            ret = pcm_read(in->pcm, in->raw, sizeof(in->raw));
            if (ret != 0) {
                ALOGW("microphone read failed: %s", pcm_get_error(in->pcm));
                break;
            }
            process_capture_hop(in);
        }
        size_t n = IN_PERIOD - in->hop_pos;
        if (n > frames - done) n = frames - done;
        memcpy(dst + done * ch, in->hop_out + in->hop_pos * ch, n * ch * sizeof(int16_t));
        in->hop_pos += n;
        done += n;
    }
    if (ret == 0) {
        in->frames_read += frames;
    } else {
        memset(buffer, 0, bytes);
    }
    pthread_mutex_unlock(&in->lock);

    if (ret != 0) usleep(frames * 1000000ULL / IN_RATE);
    return bytes;
}

static uint32_t in_get_input_frames_lost(struct audio_stream_in* stream __unused) {
    return 0;
}

static int in_get_capture_position(const struct audio_stream_in* stream, int64_t* frames,
                                   int64_t* time) {
    struct donut_stream_in* in = (struct donut_stream_in*)stream;
    struct timespec ts;
    unsigned int avail;
    int ret = -ENODATA;

    if (!frames || !time) return -EINVAL;
    pthread_mutex_lock(&in->lock);
    if (in->pcm && pcm_get_htimestamp(in->pcm, &avail, &ts) == 0) {
        int64_t buffered = (in->hop_pos < IN_PERIOD) ? (int64_t)(IN_PERIOD - in->hop_pos) : 0;
        *frames = (int64_t)in->frames_read + buffered + (int64_t)avail;
        *time = ts.tv_sec * 1000000000LL + ts.tv_nsec;
        ret = 0;
    }
    pthread_mutex_unlock(&in->lock);
    return ret;
}

static int adev_open_input_stream(struct audio_hw_device* dev, audio_io_handle_t handle __unused,
                                  audio_devices_t devices __unused, struct audio_config* config,
                                  struct audio_stream_in** stream_in,
                                  audio_input_flags_t flags __unused, const char* address __unused,
                                  audio_source_t source __unused) {
    unsigned int channels = audio_channel_count_from_in_mask(config->channel_mask);
    struct donut_stream_in* in;
    struct audio_stream_in* s;

    /* One format: Android converts from it when an app asks for another. */
    if (config->sample_rate != IN_RATE || config->format != AUDIO_FORMAT_PCM_16_BIT ||
        (channels != 1 && channels != 2)) {
        config->sample_rate = IN_RATE;
        config->format = AUDIO_FORMAT_PCM_16_BIT;
        if (channels != 1 && channels != 2) config->channel_mask = AUDIO_CHANNEL_IN_MONO;
        return -EINVAL;
    }

    pthread_once(&gTablesOnce, init_beam_tables);

    in = calloc(1, sizeof(*in));
    if (!in) return -ENOMEM;
    pthread_mutex_init(&in->lock, NULL);
    in->adev = (struct donut_device*)dev;
    in->channels = channels;
    in->hop_pos = IN_PERIOD;
    reset_auto_beam_state(in);
    in_load_beam_props(in, true);

    s = &in->stream;
    s->common.get_sample_rate = in_get_sample_rate;
    s->common.set_sample_rate = in_set_sample_rate;
    s->common.get_buffer_size = in_get_buffer_size;
    s->common.get_channels = in_get_channels;
    s->common.get_format = in_get_format;
    s->common.set_format = in_set_format;
    s->common.standby = in_standby;
    s->common.dump = in_dump;
    s->common.get_device = in_get_device;
    s->common.set_device = in_set_device;
    s->common.set_parameters = in_set_parameters;
    s->common.get_parameters = in_get_parameters;
    s->common.add_audio_effect = in_add_audio_effect;
    s->common.remove_audio_effect = in_remove_audio_effect;
    s->set_gain = in_set_gain;
    s->read = in_read;
    s->get_input_frames_lost = in_get_input_frames_lost;
    s->get_capture_position = in_get_capture_position;
    *stream_in = s;
    return 0;
}

static void adev_close_input_stream(struct audio_hw_device* dev __unused,
                                    struct audio_stream_in* stream) {
    in_standby(&stream->common);
    free(stream);
}

/* The device ------------------------------------------------------------- */

static int adev_init_check(const struct audio_hw_device* dev __unused) {
    return 0;
}

static int adev_set_voice_volume(struct audio_hw_device* dev __unused, float volume __unused) {
    return -ENOSYS;
}

static int adev_set_mode(struct audio_hw_device* dev __unused, audio_mode_t mode __unused) {
    return 0;
}

static int adev_set_mic_mute(struct audio_hw_device* dev, bool state) {
    ((struct donut_device*)dev)->mic_muted = state;
    return 0;
}

static int adev_get_mic_mute(const struct audio_hw_device* dev, bool* state) {
    if (!state) return -EINVAL;
    *state = ((const struct donut_device*)dev)->mic_muted;
    return 0;
}

static int adev_set_parameters(struct audio_hw_device* dev __unused, const char* kv __unused) {
    return 0;
}

static char* adev_get_parameters(const struct audio_hw_device* dev __unused,
                                 const char* keys __unused) {
    return strdup("");
}

static size_t adev_get_input_buffer_size(const struct audio_hw_device* dev __unused,
                                         const struct audio_config* config) {
    unsigned int channels = audio_channel_count_from_in_mask(config->channel_mask);

    return IN_PERIOD * (channels == 2 ? 2 : 1) * sizeof(int16_t);
}

static int adev_dump(const struct audio_hw_device* dev __unused, int fd __unused) {
    return 0;
}

static int adev_close(struct hw_device_t* device) {
    free(device);
    return 0;
}

static int adev_open(const struct hw_module_t* module, const char* name,
                     struct hw_device_t** device) {
    struct donut_device* adev;
    struct audio_hw_device* d;

    if (strcmp(name, AUDIO_HARDWARE_INTERFACE) != 0) return -EINVAL;

    pthread_once(&gTablesOnce, init_beam_tables);

    adev = calloc(1, sizeof(*adev));
    if (!adev) return -ENOMEM;
    pthread_mutex_init(&adev->lock, NULL);

    d = &adev->device;
    d->common.tag = HARDWARE_DEVICE_TAG;
    /* 2.0: Android routes by stream parameters, with no audio patches. */
    d->common.version = AUDIO_DEVICE_API_VERSION_2_0;
    d->common.module = (struct hw_module_t*)module;
    d->common.close = adev_close;
    d->init_check = adev_init_check;
    d->set_voice_volume = adev_set_voice_volume;
    d->set_mode = adev_set_mode;
    d->set_mic_mute = adev_set_mic_mute;
    d->get_mic_mute = adev_get_mic_mute;
    d->set_parameters = adev_set_parameters;
    d->get_parameters = adev_get_parameters;
    d->get_input_buffer_size = adev_get_input_buffer_size;
    d->open_output_stream = adev_open_output_stream;
    d->close_output_stream = adev_close_output_stream;
    d->open_input_stream = adev_open_input_stream;
    d->close_input_stream = adev_close_input_stream;
    d->dump = adev_dump;

    apply_mixer_settings(SETTINGS(kMixerSettings));
    apply_mixer_settings(SETTINGS(kJackOutSettings));
    {
        pthread_t thread;

        if (pthread_create(&thread, NULL, jack_thread, NULL) == 0) {
            pthread_detach(thread);
        } else {
            ALOGW("cannot follow the line out jack");
        }
    }
    *device = &d->common;
    return 0;
}

static struct hw_module_methods_t hal_module_methods = {
        .open = adev_open,
};

struct audio_module HAL_MODULE_INFO_SYM = {
        .common =
                {
                        .tag = HARDWARE_MODULE_TAG,
                        .module_api_version = AUDIO_MODULE_API_VERSION_0_1,
                        .hal_api_version = HARDWARE_HAL_API_VERSION,
                        .id = AUDIO_HARDWARE_MODULE_ID,
                        .name = "Echo Dot (3rd gen) audio HAL",
                        .author = "The LineageOS Project",
                        .methods = &hal_module_methods,
                },
};
