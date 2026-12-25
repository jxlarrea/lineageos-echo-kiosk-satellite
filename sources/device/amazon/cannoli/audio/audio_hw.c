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
 *    decimated 6:1 to 16 kHz S16_LE for Android. persist.cannoli.mic selects
 *    the primary microphone (0 to 2).
 */

#define LOG_TAG "audio.cannoli"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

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

struct cannoli_device {
    struct audio_hw_device device;
    pthread_mutex_t lock;
    bool mic_muted;
};

/* Speaker tuning --------------------------------------------------------- */

/*
 * Speaker equalizer for the Echo Dot (5th gen)'s 44 mm full-range driver and
 * spherical fabric shell, fitted to a 30 cm on-axis sweep:
 *
 *  - A 2nd order high-pass at 68 Hz (Q 0.85, persist.cannoli.spk_hpf_hz) keeps
 *    sub-bass the small cone cannot radiate from bottoming it out at full
 *    volume.
 *  - Five peak filters from 620 Hz to 8.72 kHz fill the lower-midrange dip
 *    around 620 Hz, take 12 dB out of the broad 1.5 to 4 kHz cone breakup
 *    hump, restore treble softened by the fabric grille around 5.7 kHz and cut
 *    the narrow metallic dome breakup peak at 8.72 kHz.
 *  - A low shelf of +8 dB at 175 Hz follows the bass level. Quiet playback
 *    gets the full warmth below 200 Hz while loud bass fades the lift out
 *    above persist.cannoli.spk_bass_limit_db (-8 dBFS unless set) without
 *    running a fast multiband compressor that would disturb Kiosk Satellite's
 *    echo canceller.
 *  - Digital headroom (t->pad) scales the equalized output by the combined
 *    0 dBFS filter peak plus 0.5 dB of transient margin while keeping the
 *    TAS2764 or MAX98396 output stage at Fire OS's 12.2 V PVDD rail ceiling,
 *    so full-scale chimes never clip the Class-D H-bridge at 100% volume.
 *
 * persist.cannoli.spk_correction replaces all six filters with up to eight of
 * its own as "hz:dB:Q,..." (optional l or h prefix for a shelf) and 0 turns
 * them off. persist.cannoli.spk_gain_db shifts the hardware amplifier gain
 * from -12 to +4 dB. Any change applies within a second while audio runs.
 */
#define SPK_CORRECTION_MAX 8
#define SPK_DEFAULT_HPF_HZ 68
#define SPK_HPF_Q 0.85f
#define SPK_BASS_LIMIT_DEFAULT_DB (-8)
#define SPK_BASS_ATTACK_MS 5.0f
#define SPK_BASS_RELEASE_MS 200.0f
#define SPK_PEAK_STEPS 120
#define SPK_TRANSIENT_HEADROOM 1.06f /* ~0.5 dB margin for step transients */
#define SPK_SOFT_CLIP_KNEE 0.94f     /* -0.54 dBFS smooth ceiling guard */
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
    {'l', 175.0f, 8.0f, 0.7071f},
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
    bool bass_dynamic;
    struct biquad bass_shelf;
    struct biquad bass_detect;
    float bass_full;
    float bass_limit;
    float bass_env;
    float bass_attack;
    float bass_release;
    struct biquad correction[SPK_CORRECTION_MAX];
    int correction_count;
    float pad;
    float pad_db;
    int hpf_hz;
    int bass_limit_db;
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

static void biquad_lowpass(struct biquad* bq, float rate, float hz, float q) {
    float w0 = 2.0f * (float)M_PI * hz / rate;
    float cosw = cosf(w0);
    float alpha = sinf(w0) / (2.0f * q);
    float a0 = 1.0f + alpha;

    bq->b0 = (1.0f - cosw) / 2.0f / a0;
    bq->b1 = (1.0f - cosw) / a0;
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

static void biquad_complex_gain(const struct biquad* bq, float w, float* out_re, float* out_im) {
    float c1 = cosf(w), s1 = sinf(w), c2 = cosf(2.0f * w), s2 = sinf(2.0f * w);
    float nr = bq->b0 + bq->b1 * c1 + bq->b2 * c2;
    float ni = -(bq->b1 * s1 + bq->b2 * s2);
    float dr = 1.0f + bq->a1 * c1 + bq->a2 * c2;
    float di = -(bq->a1 * s1 + bq->a2 * s2);
    float den = dr * dr + di * di;

    *out_re = (nr * dr + ni * di) / den;
    *out_im = (ni * dr - nr * di) / den;
}

static float biquad_gain(const struct biquad* bq, float w) {
    float re, im;
    biquad_complex_gain(bq, w, &re, &im);
    return sqrtf(re * re + im * im);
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

static inline float speaker_bass_lift(struct speaker_tuning* t, float x) {
    float level = fabsf(biquad_run(&t->bass_detect, 1, x));
    float lifted = biquad_run(&t->bass_shelf, 1, x);
    float env, boost = t->bass_full;

    t->bass_env += (level - t->bass_env) * (level > t->bass_env ? t->bass_attack : t->bass_release);
    env = t->bass_env;
    /* Catch sudden full-scale bass attacks on the first half-cycle without
     * adding steady-state ripple (2 / pi = 0.6366 is a sine's mean/peak). */
    if (level * 0.6366f > env) env = level * 0.6366f;
    if (env * boost > t->bass_limit) {
        boost = t->bass_limit / env;
        if (boost < 1.0f) boost = 1.0f;
    }
    return x + (lifted - x) * (boost - 1.0f) / (t->bass_full - 1.0f);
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
    int bass_limit_db =
        property_get_int32("persist.cannoli.spk_bass_limit_db", SPK_BASS_LIMIT_DEFAULT_DB);
    int gain_db = speaker_gain_db();
    char correction[PROPERTY_VALUE_MAX];
    struct tone_filter filters[SPK_CORRECTION_MAX];
    int count;
    float peak = 1.0f;

    property_get("persist.cannoli.spk_correction", correction, "");
    if (hpf_hz < 0) hpf_hz = 0;
    if (hpf_hz > 400) hpf_hz = 400;
    if (bass_limit_db < -40) bass_limit_db = -40;
    if (bass_limit_db > 0) bass_limit_db = 0;

    if (!force && t->loaded && hpf_hz == t->hpf_hz && bass_limit_db == t->bass_limit_db &&
        gain_db == t->gain_db && !strcmp(correction, t->correction_prop)) {
        return false;
    }

    bool filter_changed = force || !t->loaded || hpf_hz != t->hpf_hz ||
                          bass_limit_db != t->bass_limit_db ||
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

        t->bass_dynamic = false;
        for (int i = 0; i < count; i++) {
            float detect_hz = filters[i].hz * 2.0f;
            if (filters[i].type != 'l' || filters[i].db < 0.5f) continue;
            if (detect_hz > OUT_RATE / 4.0f) detect_hz = OUT_RATE / 4.0f;
            biquad_shelf(&t->bass_shelf, OUT_RATE, filters[i].hz, filters[i].q, filters[i].db,
                         false);
            biquad_lowpass(&t->bass_detect, OUT_RATE, detect_hz, 0.7071f);
            t->bass_full = powf(10.0f, filters[i].db / 20.0f);
            t->bass_limit = powf(10.0f, bass_limit_db / 20.0f);
            t->bass_attack = 1.0f - expf(-1.0f / (SPK_BASS_ATTACK_MS / 1000.0f * OUT_RATE));
            t->bass_release = 1.0f - expf(-1.0f / (SPK_BASS_RELEASE_MS / 1000.0f * OUT_RATE));
            t->bass_env = 0.0f;
            t->bass_dynamic = true;
            memmove(&filters[i], &filters[i + 1], (count - i - 1) * sizeof(filters[0]));
            count--;
            break;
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
            float gh = 1.0f, g;
            if (w >= (float)M_PI) break;
            if (t->hpf_on) gh = biquad_gain(&t->hpf, w);
            g = gh;
            for (int i = 0; i < count; i++) g *= biquad_gain(&t->correction[i], w);
            if (t->bass_dynamic) {
                float env0 = (2.0f / (float)M_PI) * biquad_gain(&t->bass_detect, w) * gh;
                float boost = t->bass_full;
                float sr, si, alpha, dr, di;
                if (env0 * boost > t->bass_limit) {
                    boost = env0 > 1e-6f ? t->bass_limit / env0 : 1.0f;
                    if (boost < 1.0f) boost = 1.0f;
                }
                alpha = (boost - 1.0f) / (t->bass_full - 1.0f);
                biquad_complex_gain(&t->bass_shelf, w, &sr, &si);
                dr = 1.0f + (sr - 1.0f) * alpha;
                di = si * alpha;
                g *= sqrtf(dr * dr + di * di);
            }
            if (g > peak) peak = g;
        }
        if (t->correction_count > 0 || t->bass_dynamic || t->hpf_on) {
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
    t->bass_limit_db = bass_limit_db;
    t->gain_db = gain_db;
    strlcpy(t->correction_prop, correction, sizeof(t->correction_prop));
    apply_speaker_gain(gain_db);
    ALOGI("speaker tuning: hpf=%dHz filters=%d dynamic_bass=%d limit=%ddB pad=%.1fdB gain=%+ddB",
          hpf_hz, t->correction_count, t->bass_dynamic ? 1 : 0, bass_limit_db, t->pad_db, gain_db);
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
    t->bass_shelf.z1 = t->bass_shelf.z2 = 0.0f;
    t->bass_detect.z1 = t->bass_detect.z2 = 0.0f;
    t->bass_env = 0.0f;
    for (int i = 0; i < t->correction_count; i++) {
        t->correction[i].z1 = t->correction[i].z2 = 0.0f;
    }
}

/* Mixes stereo to mono so neither channel is lost on the single TDM slot the
 * mono amplifier reads, then runs the high-pass, dynamic bass shelf and
 * speaker equalizer. Passes silent idle buffers straight through once filter
 * states have rung down. */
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
        if (t->bass_dynamic) mono = speaker_bass_lift(t, mono);
        if (t->correction_count > 0) {
            mono = biquad_run(t->correction, t->correction_count, mono);
        }
        mono *= t->pad;
        if (mono > SPK_SOFT_CLIP_KNEE) {
            const float head = 1.0f - SPK_SOFT_CLIP_KNEE;
            mono = SPK_SOFT_CLIP_KNEE + head * tanhf((mono - SPK_SOFT_CLIP_KNEE) / head);
        } else if (mono < -SPK_SOFT_CLIP_KNEE) {
            const float head = 1.0f - SPK_SOFT_CLIP_KNEE;
            mono = -SPK_SOFT_CLIP_KNEE + head * tanhf((mono + SPK_SOFT_CLIP_KNEE) / head);
        }
        float y = mono * 32768.0f;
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
    pthread_mutex_t lock;
    struct pcm* pcm;
    uint64_t frames_written;
    size_t check_frames;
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
        out_buf = speaker_tuning_process(&out->tuning, buffer, bytes);
        ret = pcm_write(out->pcm, out_buf, bytes);
        if (ret != 0) ALOGW("speaker write failed: %s", pcm_get_error(out->pcm));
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
        if (played < 0 && out->frames_written > 0) played = 0;
        if (played >= 0) {
            *frames = (uint64_t)played;
            ret = 0;
        }
    }
    pthread_mutex_unlock(&out->lock);
    return ret;
}

static int adev_open_output_stream(struct audio_hw_device* dev __unused,
                                   audio_io_handle_t handle __unused,
                                   audio_devices_t devices __unused,
                                   audio_output_flags_t flags __unused,
                                   struct audio_config* config,
                                   struct audio_stream_out** stream_out,
                                   const char* address __unused) {
    struct cannoli_stream_out* out = calloc(1, sizeof(*out));
    if (!out) return -ENOMEM;

    pthread_mutex_init(&out->lock, NULL);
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

struct cannoli_stream_in {
    struct audio_stream_in stream;
    struct cannoli_device* adev;
    pthread_mutex_t lock;
    struct pcm* pcm;
    unsigned int channels;
    unsigned int mic;
    int32_t* raw;
    size_t raw_hw_frames;
    uint64_t frames_read;
};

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
    pthread_mutex_unlock(&in->lock);
    return 0;
}

static int in_dump(const struct audio_stream* stream __unused, int fd __unused) {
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

static inline int16_t decimate_channel(const int32_t* block, unsigned int ch) {
    int32_t sum = 0;
    for (size_t k = 0; k < IN_DECIMATE; k++) {
        sum += (block[k * IN_HW_CHANNELS + ch] >> 16);
    }
    int32_t avg = sum / (int32_t)IN_DECIMATE;
    if (avg > 32767) avg = 32767;
    if (avg < -32768) avg = -32768;
    return (int16_t)avg;
}

static ssize_t in_read(struct audio_stream_in* stream, void* buffer, size_t bytes) {
    struct cannoli_stream_in* in = IN(stream);
    int16_t* dst = buffer;
    size_t out_frames = bytes / (in->channels * sizeof(int16_t));
    size_t hw_frames = out_frames * IN_DECIMATE;
    int ret = 0;

    pthread_mutex_lock(&in->lock);
    if (!in->pcm) {
        struct pcm_config config = kInConfig;
        in->pcm = pcm_open(CARD, PCM_MICS, PCM_IN | PCM_MONOTONIC, &config);
        if (!in->pcm || !pcm_is_ready(in->pcm)) {
            ALOGE("cannot open microphone PCM %d: %s", PCM_MICS,
                  in->pcm ? pcm_get_error(in->pcm) : "no memory");
            if (in->pcm) pcm_close(in->pcm);
            in->pcm = NULL;
            ret = -ENODEV;
        }
    }
    if (in->pcm && hw_frames > in->raw_hw_frames) {
        int32_t* raw = realloc(in->raw, hw_frames * IN_HW_CHANNELS * sizeof(int32_t));
        if (raw) {
            in->raw = raw;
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
        unsigned int mic0 = in->mic;
        unsigned int mic1 = (in->mic + 1) % IN_MICS;
        for (size_t i = 0; i < out_frames; i++) {
            const int32_t* block = in->raw + i * IN_DECIMATE * IN_HW_CHANNELS;
            dst[i * in->channels] = decimate_channel(block, mic0);
            if (in->channels == 2) {
                dst[i * 2 + 1] = decimate_channel(block, mic1);
            }
        }
    } else {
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

    struct cannoli_stream_in* in = calloc(1, sizeof(*in));
    if (!in) return -ENOMEM;
    pthread_mutex_init(&in->lock, NULL);
    in->adev = (struct cannoli_device*)dev;
    in->channels = channels;
    in->mic = (unsigned int)property_get_int32("persist.cannoli.mic", 0) % IN_MICS;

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
    in_standby(&stream->common);
    free(IN(stream)->raw);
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
