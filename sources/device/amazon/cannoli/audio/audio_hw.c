/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Primary audio HAL for the Echo Dot (5th gen) (cannoli).
 *
 * Drives the MT8519 AFE sound card (mtsndcard, card 0) directly:
 *  - Speaker playback: DLM Playback (PCM 0) at 48 kHz stereo S16_LE, routed
 *    through hardware GASRC2 to ETDM2_OUT (96 kHz S32_LE) for either the
 *    TI TAS2764 or Maxim MAX98396 speaker amplifier populated on the board.
 *  - Microphone capture: UL9 Capture (PCM 9) at 96 kHz 4-channel S32_LE from
 *    ETDM1_IN for either the TI TLV320ADC5140 or AKM AK5704 3-mic ADC,
 *    combined across all three factory-calibrated top microphones and
 *    decimated 6:1 to 16 kHz S16_LE through a stateful 3 x 384-tap
 *    superdirective MVDR and Kaiser anti-aliasing FIR filter bank.
 *    persist.cannoli.beamforming selects automatic 360-degree 8-beam voice
 *    tracking with playback-locked 3-mic omni for echo cancellation (1,
 *    default), fixed-angle superdirective MVDR (2), fixed-angle delay-and-sum
 *    (3), omnidirectional 3-mic sum (4) or a single raw mic (0, selected by
 *    persist.cannoli.mic). persist.cannoli.beam_angle sets the horizontal
 *    look direction in degrees for the fixed-angle modes.
 */

#define LOG_TAG "audio.cannoli"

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
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#endif

#include <cutils/properties.h>
#include <hardware/audio.h>
#include <hardware/hardware.h>
#include <log/log.h>
#include <tinyalsa/asoundlib.h>

#define CARD 0
#define PCM_SPEAKER 0 /* DLM Playback (via hardware GASRC2 -> ETDM2_OUT) */
#define PCM_MICS 9    /* UL9 Capture (from ETDM1_IN at 96 kHz S32_LE) */

#define OUT_RATE 48000
#define OUT_CHANNELS 2
#define OUT_PERIOD 1024
#define OUT_PERIODS 4

#define IN_RATE 16000
#define IN_HW_RATE 96000
#define IN_DECIMATE (IN_HW_RATE / IN_RATE) /* 6:1 */
#define IN_HW_CHANNELS 4
#define IN_MICS 3
#define IN_PERIOD 320                        /* 20 ms at 16 kHz */
#define IN_HW_PERIOD (IN_PERIOD * IN_DECIMATE) /* 1920 frames (20 ms at 96 kHz) */
#define IN_PERIODS 4

struct mixer_setting {
    const char* name;
    const char* text;
    int value;
};

/* Base MT8519 AFE routing: DLM -> GASRC2 -> ETDM2_OUT, and disconnect the
 * unused HiFi5 VA DSP mux from UL9 so UL9 Capture runs directly. */
static const struct mixer_setting kBaseSettings[] = {
    {"CM0_Bypass_Switch", NULL, 0},
    {"VA_IN Mux", "OPEN", 0},
    {"VA_IN_IO Mux", "OPEN", 0},
    {"GASRC0 Input Mux", "Gasrc_4ch", 0},
    {"GASRC0 Output Mux", "Gasrc_4ch", 0},
    {"GASRC1 Input Mux", "Gasrc_4ch", 0},
    {"GASRC1 Output Mux", "Gasrc_4ch", 0},
    {"GASRC2 Input Mux", "Gasrc_2ch", 0},
    {"GASRC2 Output Mux", "Gasrc_2ch", 0},
    {"GASRC3 Input Mux", "Gasrc_2ch", 0},
    {"GASRC3 Output Mux", "Gasrc_2ch", 0},
    /* Connect ETDM1_IN (I42..I45) to GASRC0,1 (O42..O45) for mic capture. */
    {"O42 I42 Switch", NULL, 1},
    {"O43 I43 Switch", NULL, 1},
    {"O44 I44 Switch", NULL, 1},
    {"O45 I45 Switch", NULL, 1},
    /* Connect DLM (I22..I25) to GASRC2,3 (O46..O49) -> ETDM2_OUT (O04..O05). */
    {"O46 I22 Switch", NULL, 1},
    {"O47 I23 Switch", NULL, 1},
    {"O48 I24 Switch", NULL, 1},
    {"O49 I25 Switch", NULL, 1},
    {"O04 I36 Switch", NULL, 1},
    {"O05 I37 Switch", NULL, 1},
    {"O04 I40 Switch", NULL, 1},
    {"O05 I41 Switch", NULL, 1},
    {"PCM_DL2_IO Switch", NULL, 1},
    {"BE_DL2_IO Switch", NULL, 1},
    /* Keep echo-ref channels off O29..O32 so UL9 carries raw mic channels. */
    {"O29 I36 Switch", NULL, 0},
    {"O30 I37 Switch", NULL, 0},
    {"O29 I40 Switch", NULL, 0},
    {"O30 I41 Switch", NULL, 0},
};

/* TI TAS2764 speaker amplifier (mixer_paths.xml normal-playback speaker-ti). */
static const struct mixer_setting kSpeakerTiSettings[] = {
    {"Speaker Volume", NULL, 201},
    {"Amp Gain Volume", NULL, 12},
    {"Woofer Irq Handler", NULL, 1},
};

/* Maxim MAX98396 speaker amplifier (mixer_paths.xml normal-playback speaker-maxim). */
static const struct mixer_setting kSpeakerMaximSettings[] = {
    {"Speaker Safe Mode A", NULL, 0},
    {"Speaker Volume A", NULL, 10},
    {"Digital Volume A", NULL, 126},
    {"DC Blocker Switch A", NULL, 1},
    {"Woofer Irq Handler", NULL, 1},
    {"IRQ CTRL", NULL, 1},
    {"INT EN1", NULL, 255},
    {"INT EN2", NULL, 255},
};

/* TI TLV320ADC5140 3-mic ADC (mixer_paths.xml normal-capture builtin-mic-ti).
 * 25 dB of analog preamp gain places quiet room noise around -73 dBFS (the
 * same raw level as the Echo Dot 3rd gen, so Kiosk Satellite uses a 19 dB
 * base gain) while keeping full-scale playback at volume 15 just under 0 dBFS
 * (-0.8 dBFS peak, -7.7 dBFS at volume 12) without clipping the ADC. */
static const struct mixer_setting kMicTiSettings[] = {
    {"O26 I32 Switch", NULL, 1},
    {"O27 I33 Switch", NULL, 1},
    {"O28 I34 Switch", NULL, 1},
    {"ADC Reset A", NULL, 1},
    {"Ch1 Slot Offset A", NULL, 1},
    {"Ch2 Slot Offset A", NULL, 0},
    {"Ch3 Slot Offset A", NULL, 2},
    {"Ch4 Slot Offset A", NULL, 3},
    {"Ch1 Gain A", NULL, 25},
    {"Ch2 Gain A", NULL, 25},
    {"Ch3 Gain A", NULL, 25},
    {"Ch4 Gain A", NULL, 14},
    {"Ch1 Digital Capture Vol A", NULL, 201},
    {"Ch2 Digital Capture Vol A", NULL, 201},
    {"Ch3 Digital Capture Vol A", NULL, 201},
    {"Ch4 Digital Capture Vol A", NULL, 0},
};

/* AKM AK5704 3-mic ADC (mixer_paths.xml normal-capture builtin-mic-ak),
 * lifted by the same +11 dB (22 half-dB steps, 150 -> 172). */
static const struct mixer_setting kMicAkSettings[] = {
    {"O26 I34 Switch", NULL, 1},
    {"O27 I35 Switch", NULL, 1},
    {"O28 I33 Switch", NULL, 1},
    {"AK5704 Pull-down Disable bits PSW0N", NULL, 1},
    {"AK5704 Pull-down Disable bits PSW1N", NULL, 1},
    {"AK5704 Pull-down Disable bits PSW2N", NULL, 1},
    {"AK5704 Clock Mode Select", "MKCI PLL Mode", 0},
    {"AK5704 SDTO Data Length", "32-bit Linear", 0},
    {"AK5704 TDM Mode Select", "TDM128", 0},
    {"AK5704 ADC1A Enable", "On", 0},
    {"AK5704 ADC1B Enable", "On", 0},
    {"AK5704 ADC2A Enable", "On", 0},
    {"AK5704 ADC2B Enable", "On", 0},
    {"AK5704 SDTO1 MUX", "ADC1", 0},
    {"AK5704 SDTO2 MUX", "ADC2", 0},
    {"AK5704 MIC Amp Gain 1A", NULL, 1},
    {"AK5704 MIC Amp Gain 1B", NULL, 1},
    {"AK5704 MIC Amp Gain 2A", NULL, 1},
    {"AK5704 MIC Amp Gain 2B", NULL, 1},
    {"AK5704 Input Digital Volume 1A", NULL, 172},
    {"AK5704 Input Digital Volume 1B", NULL, 172},
    {"AK5704 Input Digital Volume 2A", NULL, 172},
    {"AK5704 Input Digital Volume 2B", NULL, 172},
};

#define SETTINGS(x) (x), (sizeof(x) / sizeof((x)[0]))

enum speaker_amp_kind {
    SPK_AMP_NONE = 0,
    SPK_AMP_TI,
    SPK_AMP_MAXIM,
};

static enum speaker_amp_kind gSpeakerAmp = SPK_AMP_NONE;

static void apply_settings_on_mixer(struct mixer* mixer, const struct mixer_setting* settings,
                                    size_t count) {
    for (size_t i = 0; i < count; i++) {
        const struct mixer_setting* s = &settings[i];
        struct mixer_ctl* ctl = mixer_get_ctl_by_name(mixer, s->name);
        int ret = 0;
        if (!ctl) continue;
        if (s->text) {
            ret = mixer_ctl_set_enum_by_string(ctl, s->text);
        } else {
            unsigned int num = mixer_ctl_get_num_values(ctl);
            for (unsigned int n = 0; n < num && ret == 0; n++) {
                ret = mixer_ctl_set_value(ctl, n, s->value);
            }
        }
        if (ret != 0) ALOGW("cannot set mixer \"%s\": %d", s->name, ret);
    }
}

/* Sets the speaker amplifier's hardware gain relative to Fire OS's baseline
 * (17 dBV on TAS2764, 14 dBV on MAX98396). Fire OS already sets the output
 * stage right at the 12.2 V PVDD H-bridge supply ceiling into the 4 Ohm
 * driver, so equalizer headroom is kept in the digital pad instead of raising
 * the analog rail gain automatically. */
static void apply_speaker_gain(int gain_db) {
    struct mixer* mixer;
    struct mixer_setting settings[2];

    if (gSpeakerAmp == SPK_AMP_NONE) return;
    mixer = mixer_open(CARD);
    if (!mixer) {
        ALOGE("cannot open mixer on card %d for speaker gain", CARD);
        return;
    }
    if (gSpeakerAmp == SPK_AMP_TI) {
        /* Amp Gain Volume: 11 to 21 dBV in 0.5 dB steps (0 to 20, base 12).
         * Speaker Volume: -100 to 0 dB in 0.5 dB steps (0 to 201, base 201). */
        int amp = 12 + gain_db * 2;
        int dvc = 201;
        if (amp > 20) amp = 20;
        if (amp < 0) {
            dvc += amp;
            amp = 0;
        }
        if (dvc < 0) dvc = 0;
        settings[0] = (struct mixer_setting){"Amp Gain Volume", NULL, amp};
        settings[1] = (struct mixer_setting){"Speaker Volume", NULL, dvc};
        apply_settings_on_mixer(mixer, settings, 2);
    } else if (gSpeakerAmp == SPK_AMP_MAXIM) {
        /* Speaker Volume A: 4 to 21 dBV in 1 dB steps (0 to 17, base 10).
         * Digital Volume A: -63 to 0 dB in 0.5 dB steps (0 to 126, base 126). */
        int spk = 10 + gain_db;
        int dig = 126;
        if (spk > 17) spk = 17;
        if (spk < 0) {
            dig += spk * 2;
            spk = 0;
        }
        if (dig < 0) dig = 0;
        settings[0] = (struct mixer_setting){"Speaker Volume A", NULL, spk};
        settings[1] = (struct mixer_setting){"Digital Volume A", NULL, dig};
        apply_settings_on_mixer(mixer, settings, 2);
    }
    mixer_close(mixer);
}

static void configure_board_mixer(void) {
    struct mixer* mixer = mixer_open(CARD);
    if (!mixer) {
        ALOGE("cannot open mixer on card %d", CARD);
        return;
    }

    apply_settings_on_mixer(mixer, SETTINGS(kBaseSettings));

    if (mixer_get_ctl_by_name(mixer, "Speaker Volume")) {
        ALOGI("Detected TI TAS2764 speaker amplifier");
        gSpeakerAmp = SPK_AMP_TI;
        apply_settings_on_mixer(mixer, SETTINGS(kSpeakerTiSettings));
    } else if (mixer_get_ctl_by_name(mixer, "Digital Volume A")) {
        ALOGI("Detected Maxim MAX98396 speaker amplifier");
        gSpeakerAmp = SPK_AMP_MAXIM;
        apply_settings_on_mixer(mixer, SETTINGS(kSpeakerMaximSettings));
    } else {
        ALOGW("No known speaker amplifier controls found on card %d", CARD);
    }

    if (mixer_get_ctl_by_name(mixer, "Ch1 Digital Capture Vol A")) {
        ALOGI("Detected TI TLV320ADC5140 microphone ADC");
        apply_settings_on_mixer(mixer, SETTINGS(kMicTiSettings));
    } else if (mixer_get_ctl_by_name(mixer, "AK5704 Clock Mode Select")) {
        ALOGI("Detected AKM AK5704 microphone ADC");
        apply_settings_on_mixer(mixer, SETTINGS(kMicAkSettings));
    } else {
        ALOGW("No known microphone ADC controls found on card %d", CARD);
    }

    mixer_close(mixer);
}

/* Holds adaptive beam steering and ambient noise-floor updates across active
 * speaker output plus Kiosk Satellite's 1.5 s SoftwareEcho tail (plus 85 ms
 * ALSA buffer drain and margin) so the echo canceller always sees a static
 * speaker-to-microphone transfer function. */
#define IN_SPK_HOLD_MS 1700U
#define IN_SPK_RUN_RESET_MS 400
#define IN_SPK_MEDIA_OMNI_MS 2200U

static uint32_t monotonic_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)((uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L));
}

struct cannoli_device {
    struct audio_hw_device device;
    pthread_mutex_t lock;
    bool mic_muted;
    uint32_t spk_active_until_ms;
    uint32_t spk_nonzero_run_ms;
};

/* Speaker tuning --------------------------------------------------------- */

/*
 * Linear time-invariant speaker equalizer for the Echo Dot (5th gen)'s 44 mm
 * full-range driver and spherical fabric shell, fitted to a 30 cm on-axis
 * sweep:
 *
 *  - A 2nd order high-pass at 68 Hz (Q 0.85, persist.cannoli.spk_hpf_hz) keeps
 *    sub-bass the small cone cannot radiate from bottoming it out at full
 *    volume.
 *  - Six fixed biquads shape the tonal balance: a +5.5 dB low shelf at 175 Hz
 *    for warmth below 200 Hz, +4.4 dB at 620 Hz to fill the lower-midrange
 *    valley, -2.8 dB at 1.62 kHz and -12 dB at 3.16 kHz to take out the broad
 *    cone breakup hump, +4.5 dB at 5.7 kHz to restore treble softened by the
 *    fabric grille and -7.7 dB at 8.72 kHz to cut the narrow dome breakup peak.
 *  - Every stage stays strictly linear and time-invariant (no per-beat gain
 *    follower and no soft-clipper nonlinearity) so Kiosk Satellite's adaptive
 *    Kalman and GTCRN echo canceller models the speaker path cleanly during
 *    bass-heavy music.
 *  - Digital headroom (t->pad) scales the equalized output by the combined
 *    filter peak plus 0.5 dB of transient margin while keeping the TAS2764 or
 *    MAX98396 output stage at Fire OS's 12.2 V PVDD rail ceiling, so full-scale
 *    chimes and bass drops never clip digitally or hit the H-bridge rail.
 *
 * persist.cannoli.spk_correction replaces all six filters with up to eight of
 * its own as "hz:dB:Q,..." (optional l or h prefix for a shelf) and 0 turns
 * them off. persist.cannoli.spk_gain_db shifts the hardware amplifier gain
 * from -12 to +4 dB. Any change applies within a second while audio runs.
 */
#define SPK_CORRECTION_MAX 8
#define SPK_DEFAULT_HPF_HZ 68
#define SPK_HPF_Q 0.85f
#define SPK_PEAK_STEPS 120
#define SPK_TRANSIENT_HEADROOM 1.06f /* ~0.5 dB margin for step transients */
#define SPK_GAIN_MIN_DB (-12)
#define SPK_GAIN_MAX_DB 4
#define SPK_IDLE_ZERO_FLUSH_PERIODS 64

struct biquad {
    float b0, b1, b2, a1, a2;
    float z1, z2;
};

struct tone_filter {
    char type; /* 'p' peak, 'l' low shelf or 'h' high shelf */
    float hz, db, q;
};

static const struct tone_filter kSpeakerCorrection[] = {
    {'l', 175.0f, 5.5f, 0.7071f},
    {'p', 620.0f, 4.4f, 0.7f},
    {'p', 1620.0f, -2.8f, 1.3f},
    {'p', 3160.0f, -12.0f, 1.7f},
    {'p', 5700.0f, 4.5f, 2.1f},
    {'p', 8720.0f, -7.7f, 3.9f},
};

struct speaker_tuning {
    bool loaded;
    bool hpf_on;
    struct biquad hpf;
    struct biquad correction[SPK_CORRECTION_MAX];
    int correction_count;
    float pad;
    float pad_db;
    int hpf_hz;
    int gain_db;
    char correction_prop[PROPERTY_VALUE_MAX];
    unsigned int zero_periods;
    int16_t* scratch;
    size_t scratch_bytes;
};

static void biquad_highpass(struct biquad* bq, float rate, float hz, float q) {
    float w0 = 2.0f * (float)M_PI * hz / rate;
    float cosw = cosf(w0);
    float alpha = sinf(w0) / (2.0f * q);
    float a0 = 1.0f + alpha;

    bq->b0 = (1.0f + cosw) / 2.0f / a0;
    bq->b1 = -(1.0f + cosw) / a0;
    bq->b2 = bq->b0;
    bq->a1 = -2.0f * cosw / a0;
    bq->a2 = (1.0f - alpha) / a0;
    bq->z1 = 0.0f;
    bq->z2 = 0.0f;
}

static void biquad_peak(struct biquad* bq, float rate, float hz, float q, float db) {
    float w0 = 2.0f * (float)M_PI * hz / rate;
    float cosw = cosf(w0);
    float alpha = sinf(w0) / (2.0f * q);
    float a = powf(10.0f, db / 40.0f);
    float a0 = 1.0f + alpha / a;

    bq->b0 = (1.0f + alpha * a) / a0;
    bq->b1 = -2.0f * cosw / a0;
    bq->b2 = (1.0f - alpha * a) / a0;
    bq->a1 = bq->b1;
    bq->a2 = (1.0f - alpha / a) / a0;
    bq->z1 = 0.0f;
    bq->z2 = 0.0f;
}

static void biquad_shelf(struct biquad* bq, float rate, float hz, float q, float db, bool high) {
    float w0 = 2.0f * (float)M_PI * hz / rate;
    float cosw = high ? -cosf(w0) : cosf(w0);
    float sign = high ? -1.0f : 1.0f;
    float a = powf(10.0f, db / 40.0f);
    float beta = 2.0f * sqrtf(a) * sinf(w0) / (2.0f * q);
    float a0 = (a + 1.0f) + (a - 1.0f) * cosw + beta;

    bq->b0 = a * ((a + 1.0f) - (a - 1.0f) * cosw + beta) / a0;
    bq->b1 = sign * 2.0f * a * ((a - 1.0f) - (a + 1.0f) * cosw) / a0;
    bq->b2 = a * ((a + 1.0f) - (a - 1.0f) * cosw - beta) / a0;
    bq->a1 = sign * -2.0f * ((a - 1.0f) + (a + 1.0f) * cosw) / a0;
    bq->a2 = ((a + 1.0f) + (a - 1.0f) * cosw - beta) / a0;
    bq->z1 = 0.0f;
    bq->z2 = 0.0f;
}

static float biquad_gain(const struct biquad* bq, float w) {
    float c1 = cosf(w), s1 = sinf(w), c2 = cosf(2.0f * w), s2 = sinf(2.0f * w);
    float nr = bq->b0 + bq->b1 * c1 + bq->b2 * c2;
    float ni = bq->b1 * s1 + bq->b2 * s2;
    float dr = 1.0f + bq->a1 * c1 + bq->a2 * c2;
    float di = bq->a1 * s1 + bq->a2 * s2;

    return sqrtf((nr * nr + ni * ni) / (dr * dr + di * di));
}

static inline float biquad_run(struct biquad* sections, int count, float x) {
    for (int s = 0; s < count; s++) {
        struct biquad* bq = &sections[s];
        float y = bq->b0 * x + bq->z1;
        bq->z1 = bq->b1 * x - bq->a1 * y + bq->z2;
        bq->z2 = bq->b2 * x - bq->a2 * y;
        x = y;
    }
    return x;
}

static int parse_tone_filters(const char* value, struct tone_filter* filters, int max, float rate) {
    const char* p = value;
    int count = 0;

    while (*p) {
        char* end;
        struct tone_filter f;

        if (count == max) return -1;
        f.type = 'p';
        if (*p == 'l' || *p == 'h') f.type = *p++;
        f.hz = strtof(p, &end);
        if (end == p || *end != ':') return -1;
        p = end + 1;
        f.db = strtof(p, &end);
        if (end == p || *end != ':') return -1;
        p = end + 1;
        f.q = strtof(p, &end);
        if (end == p || (*end != ',' && *end != '\0')) return -1;
        if (!(f.hz >= 20.0f && f.hz <= rate / 2.2f) || !(f.db >= -12.0f && f.db <= 12.0f) ||
            !(f.q >= 0.3f && f.q <= 10.0f)) {
            return -1;
        }
        filters[count++] = f;
        p = *end ? end + 1 : end;
    }
    return count;
}

static int speaker_gain_db(void) {
    int gain = property_get_int32("persist.cannoli.spk_gain_db", 0);
    if (gain < SPK_GAIN_MIN_DB) gain = SPK_GAIN_MIN_DB;
    if (gain > SPK_GAIN_MAX_DB) gain = SPK_GAIN_MAX_DB;
    return gain;
}

static bool speaker_tuning_load(struct speaker_tuning* t, bool force) {
    int hpf_hz = property_get_int32("persist.cannoli.spk_hpf_hz", SPK_DEFAULT_HPF_HZ);
    int gain_db = speaker_gain_db();
    char correction[PROPERTY_VALUE_MAX];
    struct tone_filter filters[SPK_CORRECTION_MAX];
    int count;
    float peak = 1.0f;

    property_get("persist.cannoli.spk_correction", correction, "");
    if (hpf_hz < 0) hpf_hz = 0;
    if (hpf_hz > 400) hpf_hz = 400;

    if (!force && t->loaded && hpf_hz == t->hpf_hz && gain_db == t->gain_db &&
        !strcmp(correction, t->correction_prop)) {
        return false;
    }

    bool filter_changed = force || !t->loaded || hpf_hz != t->hpf_hz ||
                          strcmp(correction, t->correction_prop) != 0;

    if (filter_changed) {
        if (!strcmp(correction, "0") || !strcmp(correction, "off")) {
            count = 0;
        } else {
            count = correction[0]
                        ? parse_tone_filters(correction, filters, SPK_CORRECTION_MAX, OUT_RATE)
                        : -1;
            if (count < 0) {
                if (correction[0]) {
                    ALOGW("persist.cannoli.spk_correction \"%s\" is not hz:dB:Q,...", correction);
                }
                count = sizeof(kSpeakerCorrection) / sizeof(kSpeakerCorrection[0]);
                memcpy(filters, kSpeakerCorrection, sizeof(kSpeakerCorrection));
            }
        }

        t->hpf_on = hpf_hz >= 20;
        if (t->hpf_on) {
            biquad_highpass(&t->hpf, OUT_RATE, (float)hpf_hz, SPK_HPF_Q);
        }

        for (int i = 0; i < count; i++) {
            if (filters[i].type == 'p') {
                biquad_peak(&t->correction[i], OUT_RATE, filters[i].hz, filters[i].q,
                            filters[i].db);
            } else {
                biquad_shelf(&t->correction[i], OUT_RATE, filters[i].hz, filters[i].q,
                             filters[i].db, filters[i].type == 'h');
            }
        }
        t->correction_count = count;

        for (int n = 0; n <= SPK_PEAK_STEPS; n++) {
            float w = 2.0f * (float)M_PI * 20.0f * powf(2.0f, n / 12.0f) / OUT_RATE;
            float g = 1.0f;
            if (w >= (float)M_PI) break;
            if (t->hpf_on) g = biquad_gain(&t->hpf, w);
            for (int i = 0; i < count; i++) g *= biquad_gain(&t->correction[i], w);
            if (g > peak) peak = g;
        }
        if (t->correction_count > 0 || t->hpf_on) {
            float needed = peak > 1.0f ? peak * SPK_TRANSIENT_HEADROOM : 1.0f;
            t->pad = 1.0f / needed;
            t->pad_db = 20.0f * log10f(needed);
        } else {
            t->pad = 1.0f;
            t->pad_db = 0.0f;
        }
        t->zero_periods = 0;
    }

    t->loaded = true;
    t->hpf_hz = hpf_hz;
    t->gain_db = gain_db;
    strlcpy(t->correction_prop, correction, sizeof(t->correction_prop));
    apply_speaker_gain(gain_db);
    ALOGI("speaker tuning: hpf=%dHz filters=%d pad=%.1fdB gain=%+ddB", hpf_hz, t->correction_count,
          t->pad_db, gain_db);
    return true;
}

static bool buffer_is_zero(const void* buffer, size_t bytes) {
    const uint32_t* words = buffer;
    size_t count = bytes / sizeof(uint32_t);
    for (size_t i = 0; i < count; i++) {
        if (words[i] != 0) return false;
    }
    const uint8_t* tail = (const uint8_t*)(words + count);
    for (size_t i = 0; i < (bytes % sizeof(uint32_t)); i++) {
        if (tail[i] != 0) return false;
    }
    return true;
}

static void speaker_tuning_reset_state(struct speaker_tuning* t) {
    t->hpf.z1 = t->hpf.z2 = 0.0f;
    for (int i = 0; i < t->correction_count; i++) {
        t->correction[i].z1 = t->correction[i].z2 = 0.0f;
    }
}

/* Mixes stereo to mono so neither channel is lost on the single TDM slot the
 * mono amplifier reads, then runs the linear high-pass and speaker equalizer.
 * Passes silent idle buffers straight through once filter states ring down. */
static const void* speaker_tuning_process(struct speaker_tuning* t, const void* buffer,
                                          size_t bytes) {
    const int16_t* in = buffer;
    size_t frames = bytes / (OUT_CHANNELS * sizeof(int16_t));

    if (buffer_is_zero(buffer, bytes)) {
        if (t->zero_periods >= SPK_IDLE_ZERO_FLUSH_PERIODS) {
            return buffer;
        }
        t->zero_periods++;
        if (t->zero_periods == SPK_IDLE_ZERO_FLUSH_PERIODS) {
            speaker_tuning_reset_state(t);
            return buffer;
        }
    } else {
        t->zero_periods = 0;
    }

    if (bytes > t->scratch_bytes) {
        int16_t* grown = realloc(t->scratch, bytes);
        if (!grown) return buffer;
        t->scratch = grown;
        t->scratch_bytes = bytes;
    }

    for (size_t f = 0; f < frames; f++) {
        float mono = ((float)in[f * 2] + (float)in[f * 2 + 1]) * (0.5f / 32768.0f);
        if (t->hpf_on) mono = biquad_run(&t->hpf, 1, mono);
        if (t->correction_count > 0) {
            mono = biquad_run(t->correction, t->correction_count, mono);
        }
        float y = mono * t->pad * 32768.0f;
        if (y > 32767.0f) y = 32767.0f;
        if (y < -32768.0f) y = -32768.0f;
        int16_t sample = (int16_t)lrintf(y);
        t->scratch[f * 2] = sample;
        t->scratch[f * 2 + 1] = sample;
    }
    return t->scratch;
}

/* Speaker output --------------------------------------------------------- */

struct cannoli_stream_out {
    struct audio_stream_out stream;
    struct cannoli_device* adev;
    pthread_mutex_t lock;
    struct pcm* pcm;
    uint64_t frames_written;
    uint64_t standby_frames;
    size_t check_frames;
    uint32_t last_nonzero_ms;
    uint32_t nonzero_run_ms;
    struct speaker_tuning tuning;
};

#define OUT(s) ((struct cannoli_stream_out*)(s))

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
    struct cannoli_stream_out* out = OUT(stream);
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
    static const int16_t kSilence[OUT_PERIOD * OUT_CHANNELS];
    struct cannoli_stream_out* out = OUT(stream);
    size_t frames = bytes / (OUT_CHANNELS * sizeof(int16_t));
    const void* out_buf;
    int ret = 0;

    pthread_mutex_lock(&out->lock);
    if (!out->pcm) {
        speaker_tuning_load(&out->tuning, true);
        out->check_frames = 0;
        out->standby_frames = out->frames_written;
        struct pcm_config config = kOutConfig;
        out->pcm = pcm_open(CARD, PCM_SPEAKER, PCM_OUT | PCM_MONOTONIC, &config);
        if (!out->pcm || !pcm_is_ready(out->pcm)) {
            ALOGE("cannot open speaker PCM %d: %s", PCM_SPEAKER,
                  out->pcm ? pcm_get_error(out->pcm) : "no memory");
            if (out->pcm) pcm_close(out->pcm);
            out->pcm = NULL;
            ret = -ENODEV;
        } else {
            /* Prime start_threshold with two silent periods so ETDM2_OUT,
             * GASRC2 ratio calibration and the speaker amplifier power up on
             * zeros before the first real audio frame arrives. */
            if (pcm_write(out->pcm, kSilence, sizeof(kSilence)) == 0 &&
                pcm_write(out->pcm, kSilence, sizeof(kSilence)) == 0) {
                usleep(25000);
            }
        }
    } else {
        out->check_frames += frames;
        if (out->check_frames >= OUT_RATE) {
            out->check_frames = 0;
            speaker_tuning_load(&out->tuning, false);
        }
    }
    if (out->pcm) {
        bool silent = buffer_is_zero(buffer, bytes);
        out_buf = speaker_tuning_process(&out->tuning, buffer, bytes);
        ret = pcm_write(out->pcm, out_buf, bytes);
        if (ret != 0) {
            ALOGW("speaker write failed: %s", pcm_get_error(out->pcm));
        } else if (out->adev) {
            uint32_t now_ms = monotonic_ms();
            if (!silent) {
                uint32_t dur_ms = (uint32_t)(frames * 1000ULL / OUT_RATE);
                if (dur_ms == 0) dur_ms = 1;
                if (out->nonzero_run_ms == 0 ||
                    (int32_t)(now_ms - out->last_nonzero_ms) > IN_SPK_RUN_RESET_MS) {
                    out->nonzero_run_ms = dur_ms;
                } else if (out->nonzero_run_ms < 60000U) {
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

    if (ret != 0) usleep(frames * 1000000ULL / OUT_RATE);
    return bytes;
}

static int out_get_render_position(const struct audio_stream_out* stream __unused,
                                   uint32_t* dsp_frames __unused) {
    return -ENOSYS;
}

static int out_get_presentation_position(const struct audio_stream_out* stream, uint64_t* frames,
                                         struct timespec* timestamp) {
    struct cannoli_stream_out* out = (struct cannoli_stream_out*)stream;
    unsigned int avail;
    int ret = -ENODATA;

    pthread_mutex_lock(&out->lock);
    if (out->pcm && pcm_get_htimestamp(out->pcm, &avail, timestamp) == 0) {
        int64_t queued = (int64_t)pcm_get_buffer_size(out->pcm) - avail;
        int64_t played = (int64_t)out->frames_written - queued;
        if (played > (int64_t)out->standby_frames) {
            *frames = (uint64_t)played;
            ret = 0;
        }
    }
    pthread_mutex_unlock(&out->lock);
    return ret;
}

static int adev_open_output_stream(struct audio_hw_device* dev,
                                   audio_io_handle_t handle __unused,
                                   audio_devices_t devices __unused,
                                   audio_output_flags_t flags __unused,
                                   struct audio_config* config,
                                   struct audio_stream_out** stream_out,
                                   const char* address __unused) {
    struct cannoli_stream_out* out = calloc(1, sizeof(*out));
    if (!out) return -ENOMEM;

    pthread_mutex_init(&out->lock, NULL);
    out->adev = (struct cannoli_device*)dev;
    config->sample_rate = OUT_RATE;
    config->channel_mask = AUDIO_CHANNEL_OUT_STEREO;
    config->format = AUDIO_FORMAT_PCM_16_BIT;

    struct audio_stream_out* s = &out->stream;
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
    free(OUT(stream)->tuning.scratch);
    free(stream);
}

/* Microphone capture ----------------------------------------------------- */

/*
 * UL9 Capture stays at 96 kHz because ETDM1_IN is a sibling DPCM back-end on
 * mtsndcard, so opening UL9 at 16 kHz leaves GASRC0's hardware anti-aliasing
 * IIR disabled and point-samples the 96 kHz bus without filtering.
 *
 * All three top microphones arrive sample-synchronously on UL9 channels 0 to 2
 * (remapped identically in the AFE crossbar for both the TI TLV320ADC5140 and
 * AKM AK5704 codecs):
 *  - ch0 (front-right) and ch1 (front-left) form a symmetric 31.82 mm pair
 *    above the front-firing speaker (equidistant from the internal driver).
 *  - ch2 sits at the rear apex 15.91 mm behind the ch0-ch1 baseline (22.50 mm
 *    from ch0 and ch1), opposite the front speaker.
 *
 * A stateful 3 x 384-tap spatio-temporal FIR filter bank combines the three
 * factory-calibrated 96 kHz channels (trimmed from /proc/idme/miccal.0..2) and
 * decimates 6:1 to 16 kHz in one pass per output frame:
 *  - Automatic 360-degree mode (persist.cannoli.beamforming=1, default) rests
 *    on a calibrated 3-mic omnidirectional beam so wake words from any angle
 *    around the Dot start with zero blind spot, probes eight precomputed
 *    superdirective MVDR beams spaced every 45 degrees (0, 45, 90, 135, 180,
 *    -135, -90 and -45 degrees) against a stationarity-gated minimum-statistics
 *    noise floor and crossfades over 10 ms (160 samples, identical 191.5-tap
 *    group delay across all beams) to the beam with the highest voice
 *    signal-to-interference-plus-noise ratio. Whenever the internal speaker is
 *    active (plus Kiosk Satellite's 1.5 s SoftwareEcho tail), beam switching
 *    and ambient floor updates freeze: a short wake chime holds the talker's
 *    steered beam across the chime and command, while sustained media playback
 *    locks onto the 360-degree 3-mic omnidirectional beam so Kiosk Satellite's
 *    Kalman and GTCRN echo canceller sees a static transfer function and voice
 *    barge-in works from every angle.
 *  - Fixed-angle superdirective MVDR (2), fixed-angle delay-and-sum (3) and
 *    fixed omnidirectional 3-mic sum (4) hold one spatial filter at all times,
 *    steered in degrees by persist.cannoli.beam_angle (0 front, 90 left, -90
 *    right and 180 rear), while 0 selects a single raw capsule via
 *    persist.cannoli.mic (0 to 2).
 *  - Stopband 8.0 to 48.0 kHz is attenuated by > 69 dB across all azimuths.
 */
#define IN_FIR_TAPS 384
#define IN_FIR_HISTORY (IN_FIR_TAPS - IN_DECIMATE)
#define IN_FIR_CUTOFF_HZ 7460.0
#define IN_FIR_KAISER_BETA 6.4
#define IN_BEAM_NFFT 4096
#define IN_SOUND_SPEED 343.0
#define IN_DOME_DIFFRACTION 1.084
#define IN_LOOK_ELEV_DEG 12.0

#define IN_AUTO_DIR_BEAMS 8
#define IN_AUTO_OMNI_IDX IN_AUTO_DIR_BEAMS
#define IN_PROBE_TAPS 64
#define IN_PROBE_DECIMATE 2
#define IN_PROBE_OFFSET ((IN_FIR_TAPS - IN_PROBE_TAPS) / 2)
#define IN_PROBE_CUTOFF_HZ 3500.0
#define IN_PROBE_KAISER_BETA 5.0
#define IN_MIN_WIN 22
#define IN_XFADE_FRAMES 160
#define IN_AUTO_SETTLE_FRAMES (12 * IN_PERIOD)
#define IN_AUTO_HOLD_FRAMES (45 * IN_PERIOD)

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
    return (struct cpx){r, i};
}
static inline struct cpx cpx_conj(struct cpx a) {
    return (struct cpx){a.r, -a.i};
}
static inline struct cpx cpx_add(struct cpx a, struct cpx b) {
    return (struct cpx){a.r + b.r, a.i + b.i};
}
static inline struct cpx cpx_sub(struct cpx a, struct cpx b) {
    return (struct cpx){a.r - b.r, a.i - b.i};
}
static inline struct cpx cpx_mul(struct cpx a, struct cpx b) {
    return (struct cpx){a.r * b.r - a.i * b.i, a.r * b.i + a.i * b.r};
}
static inline struct cpx cpx_div(struct cpx a, struct cpx b) {
    double d = b.r * b.r + b.i * b.i + 1e-30;
    return (struct cpx){(a.r * b.r + a.i * b.i) / d, (a.i * b.r - a.r * b.i) / d};
}
static inline double cpx_abs2(struct cpx a) {
    return a.r * a.r + a.i * a.i;
}
static inline double cpx_abs(struct cpx a) {
    return sqrt(cpx_abs2(a));
}
static inline struct cpx cpx_expj(double phi) {
    return (struct cpx){cos(phi), sin(phi)};
}

/* Effective 3-mic positions in meters around the array centroid (+X front
 * speaker axis, +Y left), scaled for grazing diffraction over the top dome. */
static const double kMicPos[IN_MICS][2] = {
    {+0.005303 * IN_DOME_DIFFRACTION, -0.015910 * IN_DOME_DIFFRACTION},
    {+0.005303 * IN_DOME_DIFFRACTION, +0.015910 * IN_DOME_DIFFRACTION},
    {-0.010607 * IN_DOME_DIFFRACTION, 0.000000},
};

static const int kAutoBeamAngles[IN_AUTO_DIR_BEAMS] = {0, 45, 90, 135, 180, -135, -90, -45};

static float gMicDecimFir[IN_FIR_TAPS] __attribute__((aligned(16)));
static float gMicCal[IN_MICS] = {1.0f, 1.0f, 1.0f};
static float gAutoBeamBank[IN_AUTO_DIR_BEAMS + 1][IN_MICS][IN_FIR_TAPS]
    __attribute__((aligned(16)));
static float gAutoProbeLo[IN_MICS][IN_PROBE_TAPS][4] __attribute__((aligned(16)));
static float gAutoProbeHi[IN_MICS][IN_PROBE_TAPS][4] __attribute__((aligned(16)));
static float gAutoXfadeWeights[IN_XFADE_FRAMES];
static pthread_once_t gMicFirOnce = PTHREAD_ONCE_INIT;

static void build_beam_fir_custom(enum beam_mode mode, int angle_deg, unsigned int single_mic,
                                  int fir_taps, double cutoff_hz, double kaiser_beta,
                                  float* out_fir, size_t mic_stride);
static void build_beam_fir(enum beam_mode mode, int angle_deg, unsigned int single_mic,
                           float out_fir[IN_MICS][IN_FIR_TAPS]);

static double bessel_i0(double x) {
    double sum = 1.0;
    double term = 1.0;
    for (int k = 1; k < 30; k++) {
        term *= (x * x) / (4.0 * (double)k * (double)k);
        sum += term;
        if (term < 1e-12 * sum) break;
    }
    return sum;
}

static void load_factory_mic_cal(void) {
    double raw_cal[IN_MICS];
    double sum = 0.0;
    bool all_valid = true;

    for (unsigned int m = 0; m < IN_MICS; m++) {
        char path[64];
        char buf[64];
        int fd;
        ssize_t n;

        snprintf(path, sizeof(path), "/proc/idme/miccal.%u", m);
        fd = open(path, O_RDONLY | O_CLOEXEC);
        if (fd < 0) {
            all_valid = false;
            break;
        }
        n = read(fd, buf, sizeof(buf) - 1);
        close(fd);
        if (n <= 0) {
            all_valid = false;
            break;
        }
        buf[n] = '\0';
        char* end = NULL;
        long val = strtol(buf, &end, 10);
        /* Factory IDME miccal values are Q2.30 linear sensitivity multipliers
         * centered at 2^30 (1073741824 = 1.0). */
        double gain = (double)val / (double)(1L << 30);
        if (end == buf || !(gain >= 0.5 && gain <= 2.0)) {
            all_valid = false;
            break;
        }
        raw_cal[m] = gain;
        sum += gain;
    }

    if (all_valid && sum > 0.0) {
        double mean = sum / (double)IN_MICS;
        for (unsigned int m = 0; m < IN_MICS; m++) {
            gMicCal[m] = (float)(raw_cal[m] / mean);
        }
        ALOGI("loaded factory mic calibration: %.4f, %.4f, %.4f", gMicCal[0], gMicCal[1],
              gMicCal[2]);
    } else {
        for (unsigned int m = 0; m < IN_MICS; m++) gMicCal[m] = 1.0f;
    }
}

static void init_mic_decim_fir(void) {
    const double m = (double)(IN_FIR_TAPS - 1);
    const double denom = bessel_i0(IN_FIR_KAISER_BETA);
    double taps[IN_FIR_TAPS];
    double sum = 0.0;

    for (int n = 0; n < IN_FIR_TAPS; n++) {
        double u = 2.0 * (double)n / m - 1.0;
        double rad = 1.0 - u * u;
        double win = bessel_i0(IN_FIR_KAISER_BETA * sqrt(rad > 0.0 ? rad : 0.0)) / denom;
        double x = (double)n - m * 0.5;
        double sinc = fabs(x) < 1e-9
                          ? (2.0 * IN_FIR_CUTOFF_HZ / (double)IN_HW_RATE)
                          : (sin(2.0 * M_PI * IN_FIR_CUTOFF_HZ * x / (double)IN_HW_RATE) /
                             (M_PI * x));
        taps[n] = sinc * win;
        sum += taps[n];
    }
    for (int n = 0; n < IN_FIR_TAPS; n++) {
        gMicDecimFir[n] = (float)(taps[n] / sum);
    }
    load_factory_mic_cal();

    for (int b = 0; b < IN_AUTO_DIR_BEAMS; b++) {
        float probe_fir[IN_MICS][IN_PROBE_TAPS];
        build_beam_fir(BEAM_SUPERDIRECTIVE, kAutoBeamAngles[b], 0, gAutoBeamBank[b]);
        build_beam_fir_custom(BEAM_SUPERDIRECTIVE, kAutoBeamAngles[b], 0, IN_PROBE_TAPS,
                              IN_PROBE_CUTOFF_HZ, IN_PROBE_KAISER_BETA, &probe_fir[0][0],
                              IN_PROBE_TAPS);
        for (unsigned int mic = 0; mic < IN_MICS; mic++) {
            for (int t = 0; t < IN_PROBE_TAPS; t++) {
                if (b < 4) {
                    gAutoProbeLo[mic][t][b] = probe_fir[mic][t];
                } else {
                    gAutoProbeHi[mic][t][b - 4] = probe_fir[mic][t];
                }
            }
        }
    }
    build_beam_fir(BEAM_OMNI, 0, 0, gAutoBeamBank[IN_AUTO_OMNI_IDX]);
    for (int i = 0; i < IN_XFADE_FRAMES; i++) {
        gAutoXfadeWeights[i] =
            0.5f - 0.5f * cosf((float)M_PI * (float)(i + 1) / (float)IN_XFADE_FRAMES);
    }
}

static void solve_3x3_cpx(const struct cpx A[3][3], const struct cpx d[3], struct cpx x[3]) {
    struct cpx M[3][4];
    for (int r = 0; r < 3; r++) {
        for (int c = 0; c < 3; c++) M[r][c] = A[r][c];
        M[r][3] = d[r];
    }
    for (int k = 0; k < 3; k++) {
        int piv = k;
        double best = cpx_abs2(M[k][k]);
        for (int r = k + 1; r < 3; r++) {
            double v = cpx_abs2(M[r][k]);
            if (v > best) {
                best = v;
                piv = r;
            }
        }
        if (piv != k) {
            for (int c = k; c < 4; c++) {
                struct cpx tmp = M[k][c];
                M[k][c] = M[piv][c];
                M[piv][c] = tmp;
            }
        }
        for (int r = k + 1; r < 3; r++) {
            struct cpx f = cpx_div(M[r][k], M[k][k]);
            for (int c = k; c < 4; c++) {
                M[r][c] = cpx_sub(M[r][c], cpx_mul(f, M[k][c]));
            }
        }
    }
    for (int r = 2; r >= 0; r--) {
        struct cpx s = M[r][3];
        for (int c = r + 1; c < 3; c++) {
            s = cpx_sub(s, cpx_mul(M[r][c], x[c]));
        }
        x[r] = cpx_div(s, M[r][r]);
    }
}

static void build_beam_fir_custom(enum beam_mode mode, int angle_deg, unsigned int single_mic,
                                  int fir_taps, double cutoff_hz, double kaiser_beta,
                                  float* out_fir, size_t mic_stride) {
    for (unsigned int m = 0; m < IN_MICS; m++) {
        memset(out_fir + (size_t)m * mic_stride, 0, (size_t)fir_taps * sizeof(float));
    }

    if (mode == BEAM_OFF && fir_taps == IN_FIR_TAPS) {
        memcpy(out_fir + (size_t)(single_mic % IN_MICS) * mic_stride, gMicDecimFir,
               sizeof(gMicDecimFir));
        return;
    }
    if (mode == BEAM_OMNI && fir_taps == IN_FIR_TAPS) {
        for (unsigned int m = 0; m < IN_MICS; m++) {
            float* dst = out_fir + (size_t)m * mic_stride;
            for (int t = 0; t < IN_FIR_TAPS; t++) {
                dst[t] = gMicDecimFir[t] * (1.0f / 3.0f);
            }
        }
        return;
    }

    const int nbins = IN_BEAM_NFFT / 2 + 1;
    struct cpx* wstar = calloc((size_t)IN_MICS * (size_t)nbins, sizeof(*wstar));
    if (!wstar) {
        if (fir_taps == IN_FIR_TAPS) {
            for (unsigned int m = 0; m < IN_MICS; m++) {
                float* dst = out_fir + (size_t)m * mic_stride;
                for (int t = 0; t < IN_FIR_TAPS; t++) {
                    dst[t] = gMicDecimFir[t] * (1.0f / 3.0f);
                }
            }
        }
        return;
    }

    const double max_norm2 = (mode == BEAM_DAS) ? 0.34 : 1.00;
    const double spk_weight = (mode == BEAM_DAS) ? 0.00 : 0.10;
    const double az = (double)angle_deg * M_PI / 180.0;
    const double el = IN_LOOK_ELEV_DEG * M_PI / 180.0;
    const double ux = cos(el) * cos(az);
    const double uy = cos(el) * sin(az);
    const double tau_spk[IN_MICS] = {0.0, 0.0, 7.15 / (double)IN_HW_RATE};
    const double amp_spk[IN_MICS] = {1.0, 1.0, 0.586};
    double tau[IN_MICS];

    for (unsigned int m = 0; m < IN_MICS; m++) {
        tau[m] = -(kMicPos[m][0] * ux + kMicPos[m][1] * uy) / IN_SOUND_SPEED;
    }

    for (int k = 0; k < nbins; k++) {
        double f = (double)k * (double)IN_HW_RATE / (double)IN_BEAM_NFFT;
        if (f > cutoff_hz) continue;
        if (k == 0 || f < 50.0) {
            for (unsigned int m = 0; m < IN_MICS; m++) {
                wstar[m * nbins + k] = cpx_make(1.0 / 3.0, 0.0);
            }
            continue;
        }

        double w = 2.0 * M_PI * f;
        struct cpx d[IN_MICS];
        struct cpx d_spk[IN_MICS];
        for (unsigned int m = 0; m < IN_MICS; m++) {
            d[m] = cpx_expj(-w * tau[m]);
            struct cpx es = cpx_expj(-w * tau_spk[m]);
            d_spk[m] = cpx_make(amp_spk[m] * es.r, amp_spk[m] * es.i);
        }

        double target_norm2 = max_norm2;
        if (f < 300.0) {
            double u = (f - 50.0) / (300.0 - 50.0);
            if (u < 0.0) u = 0.0;
            u = u * u * (3.0 - 2.0 * u);
            target_norm2 = (1.0 / 3.0) + u * (max_norm2 - (1.0 / 3.0));
        }

        struct cpx gamma0[3][3];
        for (int i = 0; i < 3; i++) {
            for (int j = 0; j < 3; j++) {
                double dx = kMicPos[i][0] - kMicPos[j][0];
                double dy = kMicPos[i][1] - kMicPos[j][1];
                double kd = w * sqrt(dx * dx + dy * dy) / IN_SOUND_SPEED;
                double s3d = kd < 1e-8 ? 1.0 : sin(kd) / kd;
                double j0 = 1.0;
                double term = 1.0;
                for (int r = 1; r < 16; r++) {
                    term *= -(kd * kd) / (4.0 * (double)r * (double)r);
                    j0 += term;
                }
                struct cpx spk_cov = cpx_mul(d_spk[i], cpx_conj(d_spk[j]));
                gamma0[i][j] = cpx_make(0.5 * (s3d + j0) + spk_weight * spk_cov.r,
                                        spk_weight * spk_cov.i);
            }
        }

        double lo = 1e-5;
        double hi = 100.0;
        struct cpx wm[3] = {cpx_make(1.0 / 3.0, 0.0), cpx_make(1.0 / 3.0, 0.0),
                            cpx_make(1.0 / 3.0, 0.0)};
        for (int iter = 0; iter < 32; iter++) {
            double reg = (iter == 0) ? lo : 0.5 * (lo + hi);
            struct cpx G[3][3];
            struct cpx ginv_d[3];
            for (int i = 0; i < 3; i++) {
                for (int j = 0; j < 3; j++) {
                    G[i][j] = gamma0[i][j];
                    if (i == j) G[i][j].r += reg;
                }
            }
            solve_3x3_cpx(G, d, ginv_d);
            struct cpx denom = cpx_make(0.0, 0.0);
            for (int m = 0; m < 3; m++) {
                denom = cpx_add(denom, cpx_mul(cpx_conj(d[m]), ginv_d[m]));
            }
            double norm2 = 0.0;
            for (int m = 0; m < 3; m++) {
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

        double bin_hz = (double)IN_HW_RATE / (double)IN_BEAM_NFFT;
        double edge = (fabs(f - cutoff_hz) < 0.5 * bin_hz) ? 0.5 : 1.0;
        for (unsigned int m = 0; m < IN_MICS; m++) {
            wstar[m * nbins + k] = cpx_make(edge * wm[m].r, -edge * wm[m].i);
        }
    }

    const double tap_span = (double)(fir_taps - 1);
    const double center = 0.5 * tap_span;
    const double kaiser_denom = bessel_i0(kaiser_beta);
    const int k_max = (int)ceil(cutoff_hz * (double)IN_BEAM_NFFT / (double)IN_HW_RATE) + 2;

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
        struct cpx dm = cpx_expj(-w1k * tau[m]);
        struct cpx fm = cpx_make(0.0, 0.0);
        for (int t = 0; t < fir_taps; t++) {
            struct cpx ej = cpx_expj(w1k * (double)t / (double)IN_HW_RATE);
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

static void build_beam_fir(enum beam_mode mode, int angle_deg, unsigned int single_mic,
                           float out_fir[IN_MICS][IN_FIR_TAPS]) {
    build_beam_fir_custom(mode, angle_deg, single_mic, IN_FIR_TAPS, IN_FIR_CUTOFF_HZ,
                          IN_FIR_KAISER_BETA, &out_fir[0][0], IN_FIR_TAPS);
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
    ALOGW("unknown persist.cannoli.beamforming \"%s\", using auto", prop);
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

struct cannoli_stream_in {
    struct audio_stream_in stream;
    struct cannoli_device* adev;
    pthread_mutex_t lock;
    struct pcm* pcm;
    unsigned int channels;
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
    float auto_dc_state[IN_AUTO_DIR_BEAMS];
    float auto_lp_state[IN_AUTO_DIR_BEAMS];
    float auto_smooth_snr[IN_AUTO_DIR_BEAMS];
    int auto_hist_len;
    int auto_hist_pos;
    bool auto_floor_ready;
    size_t auto_settle_frames;
    size_t auto_hold_frames;
    int auto_active_beam;
    int auto_prev_beam;
    int auto_xfade_rem;
    int32_t* raw;
    float* mic_buf[IN_MICS];
    size_t raw_hw_frames;
    bool fir_primed;
    uint64_t frames_read;
};

static void reset_auto_beam_state(struct cannoli_stream_in* in) {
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

static void mic_beam_load(struct cannoli_stream_in* in, bool force) {
    char prop[PROPERTY_VALUE_MAX];
    property_get("persist.cannoli.beamforming", prop, "");
    enum beam_mode mode = parse_beam_mode(prop);
    int raw_mic = property_get_int32("persist.cannoli.mic", 0);
    unsigned int mic = (unsigned int)((raw_mic % (int)IN_MICS + (int)IN_MICS) % (int)IN_MICS);
    int angle = property_get_int32("persist.cannoli.beam_angle", 0) % 360;
    if (angle > 180) angle -= 360;
    if (angle <= -180) angle += 360;
    bool debug = property_get_bool("persist.cannoli.beam_debug", false);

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
    } else {
        build_beam_fir(mode, angle, mic, in->beam_fir);
    }
    ALOGI("microphone capture: beamforming=%s angle=%ddeg mic=%u", beam_mode_name(mode), angle,
          mic);
}

#define IN(s) ((struct cannoli_stream_in*)(s))

static const struct pcm_config kInConfig = {
    .channels = IN_HW_CHANNELS,
    .rate = IN_HW_RATE,
    .period_size = IN_HW_PERIOD,
    .period_count = IN_PERIODS,
    .format = PCM_FORMAT_S32_LE,
};

static uint32_t in_get_sample_rate(const struct audio_stream* stream __unused) {
    return IN_RATE;
}

static int in_set_sample_rate(struct audio_stream* stream __unused, uint32_t rate __unused) {
    return -ENOSYS;
}

static size_t in_get_buffer_size(const struct audio_stream* stream) {
    return IN_PERIOD * ((const struct cannoli_stream_in*)stream)->channels * sizeof(int16_t);
}

static audio_channel_mask_t in_get_channels(const struct audio_stream* stream) {
    return ((const struct cannoli_stream_in*)stream)->channels == 2 ? AUDIO_CHANNEL_IN_STEREO
                                                                    : AUDIO_CHANNEL_IN_MONO;
}

static audio_format_t in_get_format(const struct audio_stream* stream __unused) {
    return AUDIO_FORMAT_PCM_16_BIT;
}

static int in_set_format(struct audio_stream* stream __unused, audio_format_t format __unused) {
    return -ENOSYS;
}

static int in_standby(struct audio_stream* stream) {
    struct cannoli_stream_in* in = IN(stream);
    pthread_mutex_lock(&in->lock);
    if (in->pcm) {
        pcm_close(in->pcm);
        in->pcm = NULL;
    }
    in->fir_primed = false;
    reset_auto_beam_state(in);
    pthread_mutex_unlock(&in->lock);
    return 0;
}

static int in_dump(const struct audio_stream* stream, int fd) {
    struct cannoli_stream_in* in = (struct cannoli_stream_in*)stream;
    pthread_mutex_lock(&in->lock);
    uint32_t now_ms = monotonic_ms();
    uint32_t until_ms =
        in->adev ? __atomic_load_n(&in->adev->spk_active_until_ms, __ATOMIC_RELAXED) : now_ms;
    uint32_t run_ms =
        in->adev ? __atomic_load_n(&in->adev->spk_nonzero_run_ms, __ATOMIC_RELAXED) : 0U;
    bool spk_active = (int32_t)(until_ms - now_ms) > 0;

    dprintf(fd, "  cannoli mic: mode=%s active_beam=%s angle=%ddeg mic=%u spk_active=%d spk_run_ms=%u hold_frames=%zu\n",
            beam_mode_name(in->beam_mode),
            in->beam_mode == BEAM_AUTO ? auto_beam_label(in->auto_active_beam)
                                       : beam_mode_name(in->beam_mode),
            in->beam_angle, in->mic, spk_active ? 1 : 0, run_ms, in->auto_hold_frames);
    if (in->beam_mode == BEAM_AUTO && in->auto_floor_ready) {
        dprintf(fd, "  cannoli auto snr(dB):");
        for (int b = 0; b < IN_AUTO_DIR_BEAMS; b++) {
            dprintf(fd, " %+d:%.1f", kAutoBeamAngles[b],
                    10.0 * log10((double)in->auto_smooth_snr[b] + 1e-9));
        }
        dprintf(fd, "\n  cannoli auto floor(dB):");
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

static void prepare_mic_buffers(struct cannoli_stream_in* in, size_t hw_frames, bool prime) {
    for (unsigned int m = 0; m < IN_MICS; m++) {
        float cal = gMicCal[m];
        float* work = in->mic_buf[m];
        if (prime) {
            float first = (float)(in->raw[m] >> 16) * cal;
            for (size_t k = 0; k < IN_FIR_HISTORY; k++) {
                work[k] = first;
            }
        }
        float* cur = work + IN_FIR_HISTORY;
        for (size_t k = 0; k < hw_frames; k++) {
            cur[k] = (float)(in->raw[k * IN_HW_CHANNELS + m] >> 16) * cal;
        }
    }
}

static void decimate_single_fir(const float* work, const float* fir, size_t out_frames,
                                int16_t* dst, unsigned int dst_stride) {
    for (size_t i = 0; i < out_frames; i++) {
        const float* p = work + i * IN_DECIMATE;
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
        float32x4_t vacc = vdupq_n_f32(0.0f);
        for (size_t t = 0; t < IN_FIR_TAPS; t += 4) {
            vacc = vmlaq_f32(vacc, vld1q_f32(p + t), vld1q_f32(fir + t));
        }
        float32x2_t vp = vadd_f32(vget_low_f32(vacc), vget_high_f32(vacc));
        float acc = vget_lane_f32(vpadd_f32(vp, vp), 0);
#else
        float acc = 0.0f;
        for (size_t t = 0; t < IN_FIR_TAPS; t++) {
            acc += p[t] * fir[t];
        }
#endif
        long v = lrintf(acc);
        if (v > 32767) v = 32767;
        if (v < -32768) v = -32768;
        dst[i * dst_stride] = (int16_t)v;
    }
}

static void steer_auto_beam(struct cannoli_stream_in* in, int next_beam, float score,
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
 * Run the 8-beam 8 kHz NEON probe on every capture period even while the
 * speaker is active so in_read() takes the exact same sub-millisecond time
 * across idle listening, silent lead-in and loud playback. Skipping a heavy
 * probe only when spk_active flipped true shifted in_read() return timing by
 * 3 ms mid-stream and starved CaptureClock's 2 ms echo-reference slack.
 */
static void probe_auto_beams(struct cannoli_stream_in* in, size_t out_frames,
                             float elo[IN_AUTO_DIR_BEAMS], float ehi[IN_AUTO_DIR_BEAMS]) {
    const float* w0 = in->mic_buf[0];
    const float* w1 = in->mic_buf[1];
    const float* w2 = in->mic_buf[2];
    size_t probe_frames = (out_frames + IN_PROBE_DECIMATE - 1) / IN_PROBE_DECIMATE;
    float inv_frames = probe_frames > 0 ? (1.0f / (float)probe_frames) : 1.0f;

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
    float32x4_t dc0 = vld1q_f32(&in->auto_dc_state[0]);
    float32x4_t dc1 = vld1q_f32(&in->auto_dc_state[4]);
    float32x4_t lp0 = vld1q_f32(&in->auto_lp_state[0]);
    float32x4_t lp1 = vld1q_f32(&in->auto_lp_state[4]);
    float32x4_t sq_lo0 = vdupq_n_f32(0.0f);
    float32x4_t sq_lo1 = vdupq_n_f32(0.0f);
    float32x4_t sq_hi0 = vdupq_n_f32(0.0f);
    float32x4_t sq_hi1 = vdupq_n_f32(0.0f);

    for (size_t o = 0; o < out_frames; o += IN_PROBE_DECIMATE) {
        size_t idx = o * IN_DECIMATE + IN_PROBE_OFFSET;
        const float* p0 = w0 + idx;
        const float* p1 = w1 + idx;
        const float* p2 = w2 + idx;
        float32x4_t y0 = vdupq_n_f32(0.0f);
        float32x4_t y1 = vdupq_n_f32(0.0f);
        for (int t = 0; t < IN_PROBE_TAPS; t++) {
            float s0 = p0[t];
            float s1 = p1[t];
            float s2 = p2[t];
            y0 = vmlaq_n_f32(y0, vld1q_f32(gAutoProbeLo[0][t]), s0);
            y1 = vmlaq_n_f32(y1, vld1q_f32(gAutoProbeHi[0][t]), s0);
            y0 = vmlaq_n_f32(y0, vld1q_f32(gAutoProbeLo[1][t]), s1);
            y1 = vmlaq_n_f32(y1, vld1q_f32(gAutoProbeHi[1][t]), s1);
            y0 = vmlaq_n_f32(y0, vld1q_f32(gAutoProbeLo[2][t]), s2);
            y1 = vmlaq_n_f32(y1, vld1q_f32(gAutoProbeHi[2][t]), s2);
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
    for (size_t o = 0; o < out_frames; o += IN_PROBE_DECIMATE) {
        size_t idx = o * IN_DECIMATE + IN_PROBE_OFFSET;
        const float* p0 = w0 + idx;
        const float* p1 = w1 + idx;
        const float* p2 = w2 + idx;
        for (int b = 0; b < IN_AUTO_DIR_BEAMS; b++) {
            float y = 0.0f;
            if (b < 4) {
                for (int t = 0; t < IN_PROBE_TAPS; t++) {
                    y += p0[t] * gAutoProbeLo[0][t][b] + p1[t] * gAutoProbeLo[1][t][b] +
                         p2[t] * gAutoProbeLo[2][t][b];
                }
            } else {
                int bh = b - 4;
                for (int t = 0; t < IN_PROBE_TAPS; t++) {
                    y += p0[t] * gAutoProbeHi[0][t][bh] + p1[t] * gAutoProbeHi[1][t][bh] +
                         p2[t] * gAutoProbeHi[2][t][bh];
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

static void update_auto_beam(struct cannoli_stream_in* in, size_t out_frames) {
    float probe_elo[IN_AUTO_DIR_BEAMS];
    float probe_ehi[IN_AUTO_DIR_BEAMS];
    probe_auto_beams(in, out_frames, probe_elo, probe_ehi);

    uint32_t now_ms = monotonic_ms();
    uint32_t until_ms =
        in->adev ? __atomic_load_n(&in->adev->spk_active_until_ms, __ATOMIC_RELAXED) : now_ms;
    uint32_t run_ms =
        in->adev ? __atomic_load_n(&in->adev->spk_nonzero_run_ms, __ATOMIC_RELAXED) : 0U;
    bool spk_active = (int32_t)(until_ms - now_ms) > 0;

    if (spk_active) {
        /* Freeze directional switching and noise-floor updates whenever the
         * speaker is active or Kiosk Satellite's SoftwareEcho tail is draining.
         * A short ready chime keeps the talker's directional beam locked across
         * the chime and voice command, while sustained media playback settles
         * onto the 360-degree 3-mic omnidirectional beam. */
        if (run_ms >= IN_SPK_MEDIA_OMNI_MS && in->auto_active_beam != IN_AUTO_OMNI_IDX) {
            in->auto_hold_frames = 0;
            steer_auto_beam(in, IN_AUTO_OMNI_IDX, 1.0f, "media-omni");
        }
        return;
    }

    if (in->auto_settle_frames < IN_AUTO_SETTLE_FRAMES) {
        in->auto_settle_frames += out_frames;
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

        float est_lo = min_lo * 1.45f;
        float est_hi = min_hi * 1.45f;
        bool stat_lo = (cur_len >= IN_MIN_WIN) && (max_lo < min_lo * 3.2f + 4.0f);
        bool stat_hi = (cur_len >= IN_MIN_WIN) && (max_hi < min_hi * 3.2f + 4.0f);
        if (!stat_lo || !stat_hi) all_stationary = false;

        if (!in->auto_floor_ready) {
            in->auto_floor_lo[b] = elo * 1.2f;
            in->auto_floor_hi[b] = ehi * 1.2f;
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
            float snr_lo = elo / (in->auto_floor_lo[b] + 2.0f);
            float snr_hi = ehi / (in->auto_floor_hi[b] + 2.0f);
            float snr = snr_lo > snr_hi ? snr_lo : snr_hi;
            in->auto_smooth_snr[b] = 0.50f * in->auto_smooth_snr[b] + 0.50f * snr;
        }
    }
    in->auto_floor_ready = true;
    if (in->auto_hist_len < IN_MIN_WIN) in->auto_hist_len++;
    in->auto_hist_pos = (in->auto_hist_pos + 1) % IN_MIN_WIN;

    int best_b = 0;
    float best_score = 0.0f;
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
        float fl = in->auto_floor_lo[b] + in->auto_floor_hi[b];
        if (fl < min_floor) min_floor = fl;
    }

    bool aimed_at_noise =
        (in->auto_active_beam < IN_AUTO_DIR_BEAMS) &&
        ((in->auto_floor_lo[in->auto_active_beam] + in->auto_floor_hi[in->auto_active_beam]) >
         min_floor * 1.6f);

    if (all_stationary && aimed_at_noise && best_score < 1.6f) {
        in->auto_hold_frames = 0;
        steer_auto_beam(in, IN_AUTO_OMNI_IDX, best_score, "stationary-release");
    } else if (best_score >= 2.0f) {
        if (in->auto_active_beam == IN_AUTO_OMNI_IDX) {
            steer_auto_beam(in, best_b, best_score, "voice-onset");
        } else if (best_b != in->auto_active_beam &&
                   best_score > lobe_score[in->auto_active_beam] * 1.25f) {
            steer_auto_beam(in, best_b, best_score, "voice-track");
        }
        in->auto_hold_frames = IN_AUTO_HOLD_FRAMES;
    } else if (in->auto_hold_frames > 0) {
        if (in->auto_hold_frames <= out_frames) {
            in->auto_hold_frames = 0;
            steer_auto_beam(in, IN_AUTO_OMNI_IDX, best_score, "idle-omni");
        } else {
            in->auto_hold_frames -= out_frames;
        }
    }
}

static inline float eval_3mic_fir(const float* p0, const float* p1, const float* p2,
                                  const float fir[IN_MICS][IN_FIR_TAPS]) {
    const float* f0 = fir[0];
    const float* f1 = fir[1];
    const float* f2 = fir[2];
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
    float32x4_t v0 = vdupq_n_f32(0.0f);
    float32x4_t v1 = vdupq_n_f32(0.0f);
    float32x4_t v2 = vdupq_n_f32(0.0f);
    for (size_t t = 0; t < IN_FIR_TAPS; t += 4) {
        v0 = vmlaq_f32(v0, vld1q_f32(p0 + t), vld1q_f32(f0 + t));
        v1 = vmlaq_f32(v1, vld1q_f32(p1 + t), vld1q_f32(f1 + t));
        v2 = vmlaq_f32(v2, vld1q_f32(p2 + t), vld1q_f32(f2 + t));
    }
    float32x4_t vsum = vaddq_f32(vaddq_f32(v0, v1), v2);
    float32x2_t vp = vadd_f32(vget_low_f32(vsum), vget_high_f32(vsum));
    return vget_lane_f32(vpadd_f32(vp, vp), 0);
#else
    float acc0 = 0.0f;
    float acc1 = 0.0f;
    float acc2 = 0.0f;
    for (size_t t = 0; t < IN_FIR_TAPS; t++) {
        acc0 += p0[t] * f0[t];
        acc1 += p1[t] * f1[t];
        acc2 += p2[t] * f2[t];
    }
    return acc0 + acc1 + acc2;
#endif
}

static void decimate_beam_fir(struct cannoli_stream_in* in, size_t out_frames, int16_t* dst,
                              unsigned int dst_stride) {
    if (in->beam_mode == BEAM_OFF) {
        unsigned int m = in->mic % IN_MICS;
        decimate_single_fir(in->mic_buf[m], gMicDecimFir, out_frames, dst, dst_stride);
        return;
    }

    const float* w0 = in->mic_buf[0];
    const float* w1 = in->mic_buf[1];
    const float* w2 = in->mic_buf[2];

    if (in->beam_mode == BEAM_AUTO) {
        update_auto_beam(in, out_frames);
        const float (*cur_fir)[IN_FIR_TAPS] = gAutoBeamBank[in->auto_active_beam];
        const float (*prev_fir)[IN_FIR_TAPS] = gAutoBeamBank[in->auto_prev_beam];

        for (size_t i = 0; i < out_frames; i++) {
            size_t base = i * IN_DECIMATE;
            const float* p0 = w0 + base;
            const float* p1 = w1 + base;
            const float* p2 = w2 + base;
            float y = eval_3mic_fir(p0, p1, p2, cur_fir);
            if (in->auto_xfade_rem > 0) {
                float y_prev = eval_3mic_fir(p0, p1, p2, prev_fir);
                float w = gAutoXfadeWeights[IN_XFADE_FRAMES - in->auto_xfade_rem];
                y = (1.0f - w) * y_prev + w * y;
                in->auto_xfade_rem--;
            }
            long v = lrintf(y);
            if (v > 32767) v = 32767;
            if (v < -32768) v = -32768;
            dst[i * dst_stride] = (int16_t)v;
        }
        return;
    }

    for (size_t i = 0; i < out_frames; i++) {
        size_t base = i * IN_DECIMATE;
        float y = eval_3mic_fir(w0 + base, w1 + base, w2 + base, in->beam_fir);
        long v = lrintf(y);
        if (v > 32767) v = 32767;
        if (v < -32768) v = -32768;
        dst[i * dst_stride] = (int16_t)v;
    }
}

static void advance_mic_buffers(struct cannoli_stream_in* in, size_t hw_frames) {
    for (unsigned int m = 0; m < IN_MICS; m++) {
        memmove(in->mic_buf[m], in->mic_buf[m] + hw_frames, IN_FIR_HISTORY * sizeof(float));
    }
}

static ssize_t in_read(struct audio_stream_in* stream, void* buffer, size_t bytes) {
    struct cannoli_stream_in* in = IN(stream);
    int16_t* dst = buffer;
    size_t out_frames = bytes / (in->channels * sizeof(int16_t));
    size_t hw_frames = out_frames * IN_DECIMATE;
    int ret = 0;

    if (out_frames == 0) return 0;

    pthread_mutex_lock(&in->lock);
    if (!in->pcm) {
        struct pcm_config config = kInConfig;
        in->fir_primed = false;
        in->check_frames = 0;
        reset_auto_beam_state(in);
        mic_beam_load(in, false);
        in->pcm = pcm_open(CARD, PCM_MICS, PCM_IN | PCM_MONOTONIC, &config);
        if (!in->pcm || !pcm_is_ready(in->pcm)) {
            ALOGE("cannot open microphone PCM %d: %s", PCM_MICS,
                  in->pcm ? pcm_get_error(in->pcm) : "no memory");
            if (in->pcm) pcm_close(in->pcm);
            in->pcm = NULL;
            ret = -ENODEV;
        }
    } else {
        in->check_frames += out_frames;
        if (in->check_frames >= IN_RATE) {
            in->check_frames = 0;
            mic_beam_load(in, false);
        }
    }
    if (in->pcm && hw_frames > in->raw_hw_frames) {
        int32_t* raw = realloc(in->raw, hw_frames * IN_HW_CHANNELS * sizeof(int32_t));
        bool ok = raw != NULL;
        if (raw) in->raw = raw;
        for (unsigned int m = 0; m < IN_MICS && ok; m++) {
            float* mb = realloc(in->mic_buf[m], (IN_FIR_HISTORY + hw_frames) * sizeof(float));
            if (mb) {
                in->mic_buf[m] = mb;
            } else {
                ok = false;
            }
        }
        if (ok) {
            in->raw_hw_frames = hw_frames;
        } else {
            ret = -ENOMEM;
        }
    }
    if (in->pcm && ret == 0) {
        ret = pcm_read(in->pcm, in->raw, hw_frames * IN_HW_CHANNELS * sizeof(int32_t));
        if (ret != 0) ALOGW("microphone read failed: %s", pcm_get_error(in->pcm));
    }
    if (ret == 0 && !in->adev->mic_muted) {
        prepare_mic_buffers(in, hw_frames, !in->fir_primed);
        decimate_beam_fir(in, out_frames, dst, in->channels);
        if (in->channels == 2) {
            unsigned int aux_mic =
                (in->beam_mode == BEAM_OFF) ? ((in->mic + 1) % IN_MICS) : (IN_MICS - 1);
            decimate_single_fir(in->mic_buf[aux_mic], gMicDecimFir, out_frames, dst + 1, 2);
        }
        advance_mic_buffers(in, hw_frames);
        in->fir_primed = true;
    } else {
        in->fir_primed = false;
        memset(buffer, 0, bytes);
    }
    if (ret == 0) in->frames_read += out_frames;
    pthread_mutex_unlock(&in->lock);

    if (ret != 0) usleep(out_frames * 1000000ULL / IN_RATE);
    return bytes;
}

static uint32_t in_get_input_frames_lost(struct audio_stream_in* stream __unused) {
    return 0;
}

static int in_get_capture_position(const struct audio_stream_in* stream, int64_t* frames,
                                   int64_t* time) {
    struct cannoli_stream_in* in = (struct cannoli_stream_in*)stream;
    struct timespec ts;
    unsigned int avail;
    int ret = -ENODATA;

    if (!frames || !time) return -EINVAL;
    pthread_mutex_lock(&in->lock);
    if (in->pcm && pcm_get_htimestamp(in->pcm, &avail, &ts) == 0) {
        *frames = (int64_t)in->frames_read + (avail / IN_DECIMATE);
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
    if (config->sample_rate != IN_RATE || config->format != AUDIO_FORMAT_PCM_16_BIT ||
        (channels != 1 && channels != 2)) {
        config->sample_rate = IN_RATE;
        config->format = AUDIO_FORMAT_PCM_16_BIT;
        if (channels != 1 && channels != 2) config->channel_mask = AUDIO_CHANNEL_IN_MONO;
        return -EINVAL;
    }

    pthread_once(&gMicFirOnce, init_mic_decim_fir);

    struct cannoli_stream_in* in = calloc(1, sizeof(*in));
    if (!in) return -ENOMEM;
    pthread_mutex_init(&in->lock, NULL);
    in->adev = (struct cannoli_device*)dev;
    in->channels = channels;
    mic_beam_load(in, true);

    struct audio_stream_in* s = &in->stream;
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
    struct cannoli_stream_in* in = IN(stream);
    in_standby(&stream->common);
    for (unsigned int m = 0; m < IN_MICS; m++) {
        free(in->mic_buf[m]);
    }
    free(in->raw);
    free(stream);
}

/* Device ----------------------------------------------------------------- */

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
    ((struct cannoli_device*)dev)->mic_muted = state;
    return 0;
}

static int adev_get_mic_mute(const struct audio_hw_device* dev, bool* state) {
    if (!state) return -EINVAL;
    *state = ((const struct cannoli_device*)dev)->mic_muted;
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
    if (strcmp(name, AUDIO_HARDWARE_INTERFACE) != 0) return -EINVAL;

    struct cannoli_device* adev = calloc(1, sizeof(*adev));
    if (!adev) return -ENOMEM;
    pthread_mutex_init(&adev->lock, NULL);
    adev->spk_active_until_ms = monotonic_ms();
    adev->spk_nonzero_run_ms = 0U;

    struct audio_hw_device* d = &adev->device;
    d->common.tag = HARDWARE_DEVICE_TAG;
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

    configure_board_mixer();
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
            .name = "Echo Dot (5th gen) audio HAL",
            .author = "The LineageOS Project",
            .methods = &hal_module_methods,
        },
};
