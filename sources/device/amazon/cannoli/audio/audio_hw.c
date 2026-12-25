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

static void configure_board_mixer(void) {
    struct mixer* mixer = mixer_open(CARD);
    if (!mixer) {
        ALOGE("cannot open mixer on card %d", CARD);
        return;
    }

    apply_settings_on_mixer(mixer, SETTINGS(kBaseSettings));

    if (mixer_get_ctl_by_name(mixer, "Speaker Volume")) {
        ALOGI("Detected TI TAS2764 speaker amplifier");
        apply_settings_on_mixer(mixer, SETTINGS(kSpeakerTiSettings));
    } else if (mixer_get_ctl_by_name(mixer, "Digital Volume A")) {
        ALOGI("Detected Maxim MAX98396 speaker amplifier");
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

/* Speaker output --------------------------------------------------------- */

struct cannoli_stream_out {
    struct audio_stream_out stream;
    pthread_mutex_t lock;
    struct pcm* pcm;
    uint64_t frames_written;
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
    int ret = 0;

    pthread_mutex_lock(&out->lock);
    if (!out->pcm) {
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
    }
    if (out->pcm) {
        ret = pcm_write(out->pcm, buffer, bytes);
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
