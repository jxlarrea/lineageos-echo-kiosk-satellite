/*
 * amznaec_shim: acoustic echo cancellation for the Amazon Echo Show
 * microphone path on LineageOS.
 *
 * The Echo Show mic front end is an FPGA that delivers a 24 bit, 16 kHz
 * stream over SPI: the microphones first, then two channels that loop back
 * the DAC output, sample aligned with the microphones and exactly zero while
 * nothing plays. The Echo Show 8 (1st gen) sends 6 channels, four
 * microphones and the loopback on 4 and 5. The Echo Show 5 (2nd gen) sends
 * 4, two microphones and the loopback on 2 and 3. Amazon's audio HAL
 * blob reads that stream with tinyalsa and mixes it down to mono, and
 * nothing in the ROM ever uses the loopback channels, so every capture
 * hears the speaker at full strength.
 *
 * This library is LD_PRELOADed into android.hardware.audio.service. It
 * interposes pcm_open/pcm_read/pcm_close, recognises the microphone PCM by
 * its parameters, and rewrites the microphone channels in place with
 * WebRTC's echo canceller (plus optional noise suppression and high pass
 * filter) using the loopback channels as the far end. The blob sees the
 * same buffer layout it always did, so its own channel mixing, gain and
 * format conversion are untouched. Processing runs in 10 ms blocks, which
 * adds one block (10 ms) of latency to capture.
 *
 * Properties (read when the PCM is opened):
 *   persist.vendor.amznaec.enable     ro.vendor.amznaec.enable, else 1
 *                                         master switch (0 = pass through)
 *   persist.vendor.amznaec.aec        1   echo cancellation
 *   persist.vendor.amznaec.aec_level  ro.vendor.amznaec.aec_level, else 0
 *                                         0 low, 1 moderate, 2 high suppression. Low keeps
 *                                         the near end usable during playback (a wake word
 *                                         loses 10 dB instead of 19 dB at high), high gives
 *                                         the cleanest recording
 *   persist.vendor.amznaec.ns         ro.vendor.amznaec.ns, else 1
 *                                         noise suppression
 *   persist.vendor.amznaec.ns_level   0   0 low, 1 moderate, 2 high, 3 very high
 *   persist.vendor.amznaec.hpf        1   high pass filter
 *   persist.vendor.amznaec.delay_ms   0   reported stream delay hint
 *   persist.vendor.amznaec.extended   1   WebRTC extended filter (about 10 points of CPU)
 *   persist.vendor.amznaec.agnostic   0   WebRTC delay agnostic mode (costly)
 *   persist.vendor.amznaec.mics       1   bitmask of mic channels to process (the blob
 *                                         keeps channel 0; 15 processes all four on a
 *                                         six channel stream, 3 both on a four channel one)
 *   persist.vendor.amznaec.mute       0   debug: bitmask of mic channels to zero
 *   persist.vendor.amznaec.array      0   0 = process each selected mic on its own,
 *                                         1 = average the selected mics into channel 0
 *                                             and process that (linear, no geometry),
 *                                         2 = WebRTC beamformer over the selected mics
 *                                             into channel 0 (needs geometry)
 *   persist.vendor.amznaec.geom       ""  mic positions in metres, "x,y,z,x,y,z,...",
 *                                         one triple per selected mic; default is a
 *                                         line along x with 2 cm spacing
 *   persist.vendor.amznaec.target     90  beam target azimuth in degrees (90 = broadside)
 *   persist.vendor.amznaec.engine     ro.vendor.amznaec.engine, else 0
 *                                         0 = WebRTC (linear filter plus nonlinear
 *                                         suppression, attenuates the near end during
 *                                         double talk), 1 = Speex MDF (linear only,
 *                                         near end untouched, residual echo higher),
 *                                         2 = Speex below the split and the Echo Dot's
 *                                         pattern removal across the microphones above
 *                                         it (mic_pattern.h), needs two microphones,
 *                                         3 = Speex's linear filter, then WebRTC's
 *                                         suppression and noise reduction on what it
 *                                         leaves. The linear stage keeps the near end,
 *                                         WebRTC removes the echo of a speaker the
 *                                         loopback only partly predicts (Echo Show 8)
 *   persist.vendor.amznaec.split_hz   1000  engine 2: where the output turns from
 *                                         Speex to the pattern removal
 *   persist.vendor.amznaec.spx_stereo 1   Speex models the two loopback channels as
 *                                         two speakers (0 = mono average reference)
 *   persist.vendor.amznaec.spx_headroom_db 12  attenuation applied before Speex's 16 bit
 *                                         input and undone after; Speex stops adapting
 *                                         when its input nears full scale
 *   persist.vendor.amznaec.spx_filter_ms   64  Speex filter length in ms
 *   persist.vendor.amznaec.spx_echo_suppress        0  Speex residual echo suppression
 *                                         in dB (0 disables the preprocessor entirely).
 *                                         Speex applies it only with spx_denoise 1
 *   persist.vendor.amznaec.spx_echo_suppress_active 0  same, while the near end is active
 *   persist.vendor.amznaec.spx_denoise    0   Speex noise suppression on/off
 *   persist.vendor.amznaec.spx_noise_suppress -15  Speex noise suppression in dB
 *   persist.vendor.amznaec.gain_db    ro.vendor.amznaec.gain_db, else 20
 *                                         digital gain applied to the processed channel
 *                                         after cancellation. Pairs with the codec's analog
 *                                         mic gain at Amazon's +20 dB (audio_device.xml
 *                                         MICPGA 40); a +40 dB analog gain clips the ADC at
 *                                         loud playback. Each device sets its default in
 *                                         ro.vendor.amznaec.gain_db
 *   persist.vendor.amznaec.ref_clip   0   experimental: hard clip the loopback reference at
 *                                         this fraction of full scale (x1000, e.g. 250) so
 *                                         the filter can model an amplifier that clips
 *   persist.vendor.amznaec.null       ro.vendor.amznaec.null, else ""
 *                                         path of a speaker null calibration
 *                                         (speaker_null.h). When set, microphone 0
 *                                         loses the speakers' directions across the
 *                                         microphones before the echo canceller,
 *                                         while the speaker plays
 *   persist.vendor.amznaec.log        0   1 = log levels every 5 s, with the longest gap
 *                                         between the HAL's reads and the longest
 *                                         processing time. With processing off, only
 *                                         the gap, checked about once a second
 *   persist.vendor.amznaec.replay     ""  debug: path of a raw S24_3LE file in the stream's shape
 *                                         whose frames replace the captured ones
 *                                         (looped), so settings can be compared on
 *                                         identical audio
 *   persist.vendor.amznaec.dump       ""  debug: path prefix; the frames entering the
 *                                         processing go to <prefix>.in.raw and the
 *                                         frames returned to the blob to <prefix>.out.raw.
 *                                         Both get the frames as captured with processing
 *                                         off, except that .out.raw has persist.echo.mic's
 *                                         swap. The path is checked about once a
 *                                         second while the blob reads: the Echo Show 5
 *                                         (1st gen)'s blob opens the microphones once at
 *                                         boot and never closes them.
 *
 * The microphone the blob hears, which echo_service mic sets. Read when the
 * PCM opens and about once a second while the blob reads, with processing on
 * or off, so a change applies without a restart:
 *   persist.echo.mic                  0   the microphone swapped into channel 0, which
 *                                         the blob keeps. Microphone 0 then sits where
 *                                         that one was. With processing off the frames
 *                                         stay raw, only the order changes. 0 or a
 *                                         number past the stream's microphones leaves
 *                                         the order alone
 */

#define LOG_TAG "amznaec"

#include <dlfcn.h>
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <string>
#include <vector>

#include <cutils/properties.h>
#include <log/log.h>
#include <tinyalsa/asoundlib.h>

#include "webrtc/modules/audio_processing/include/audio_processing.h"
#include "webrtc/modules/include/module_common_types.h"
#include "speex/speex_echo.h"
#include "speex/speex_preprocess.h"

#include "mic_pattern.h"
#include "speaker_null.h"

namespace {

constexpr int kRate = 16000;
constexpr int kMics = 4;     /* the most microphones a stream has */
constexpr int kBlock = 160;  /* 10 ms at 16 kHz, what WebRTC wants */

typedef struct pcm* (*pcm_open_t)(unsigned, unsigned, unsigned, struct pcm_config*);
typedef int (*pcm_read_t)(struct pcm*, void*, unsigned);
typedef int (*pcm_close_t)(struct pcm*);

pcm_open_t real_pcm_open;
pcm_read_t real_pcm_read;
pcm_close_t real_pcm_close;

struct Settings {
    bool enable, aec, ns, hpf, log, extended, agnostic;
    int aec_level, ns_level, delay_ms, mics, mute, array, target_deg;
    int engine, spx_filter_ms, spx_echo_suppress, spx_echo_suppress_active, spx_denoise, spx_noise_suppress, spx_stereo;
    int spx_headroom_db, gain_db, ref_clip, split_hz;
    char geom[PROPERTY_VALUE_MAX];
    char replay[PROPERTY_VALUE_MAX];
    char dump[PROPERTY_VALUE_MAX];
    char null_path[PROPERTY_VALUE_MAX];
};

struct State {
    pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    struct pcm* pcm = nullptr;
    Settings s{};
    /* The open stream's shape: microphones, then the two loopback channels. */
    int mics = kMics;
    unsigned frame_bytes = (kMics + 2) * 3;
    unsigned block_bytes = kBlock * (kMics + 2) * 3;
    webrtc::AudioProcessing* apm[kMics] = {}; /* array 0: one per selected mic; else apm[0] */
    int mode = 0;                              /* validated array mode */
    int nsel = 0;                              /* selected mics */
    int sel[kMics] = {};
    std::vector<webrtc::Point> geometry;
    SpeexEchoState* spx = nullptr;          /* engine 1 */
    SpeexPreprocessState* spx_pp = nullptr;
    MicPattern* pattern = nullptr;          /* engine 2 */
    SpeakerNull* null = nullptr;            /* ahead of any engine, see speaker_null.h */
    float null_out[kBlock];
    float linear[kBlock];
    float hpf_x1 = 0, hpf_y1 = 0;           /* engine 1 high pass state */
    FILE* replay = nullptr;    /* debug replay source, see the header */
    FILE* dump_in = nullptr;   /* debug dumps, see the header */
    FILE* dump_out = nullptr;
    /* The microphone PCM while processing is off, and its dump. */
    struct pcm* raw = nullptr;
    FILE* raw_in = nullptr;
    FILE* raw_out = nullptr;
    char raw_path[PROPERTY_VALUE_MAX] = "";
    int64_t raw_checked_ns = 0;
    bool raw_log = false;
    int64_t raw_logged_ns = 0;
    std::vector<uint8_t> in;   /* raw frames waiting for a full block */
    std::vector<uint8_t> out;  /* processed frames waiting to be returned */
    float near_[kMics][kBlock];
    float mix[kBlock];
    float outbuf[kBlock];
    float ref[kBlock];
    float refl[kBlock], refr[kBlock];  /* the two loopback channels separately */
    /* stats */
    double e_ref = 0, e_in = 0, e_out = 0;
    unsigned blocks = 0;
    /* persist.echo.mic, the microphone swapped into channel 0 */
    int mic = 0;
    int64_t mic_checked_ns = 0;
    /* read timing, to tell a stalled HAL from a stalled app */
    int64_t last_read_ns = 0;
    double max_gap_ms = 0, max_proc_ms = 0;
};

State g;

/* The blob reaches libtinyalsa through hw_get_module's dlopen, a local
 * group that RTLD_NEXT does not walk, so look the symbols up on the library
 * itself. dlopen returns the instance the blob already holds. */
void resolve() {
    if (real_pcm_open) return;
    void* h = dlopen("libtinyalsa.so", RTLD_NOW | RTLD_NOLOAD);
    if (!h) h = dlopen("libtinyalsa.so", RTLD_NOW);
    if (h) {
        real_pcm_open = (pcm_open_t)dlsym(h, "pcm_open");
        real_pcm_read = (pcm_read_t)dlsym(h, "pcm_read");
        real_pcm_close = (pcm_close_t)dlsym(h, "pcm_close");
    }
    if (!real_pcm_open) real_pcm_open = (pcm_open_t)dlsym(RTLD_NEXT, "pcm_open");
    if (!real_pcm_read) real_pcm_read = (pcm_read_t)dlsym(RTLD_NEXT, "pcm_read");
    if (!real_pcm_close) real_pcm_close = (pcm_close_t)dlsym(RTLD_NEXT, "pcm_close");
    if (!real_pcm_open || !real_pcm_read || !real_pcm_close)
        LOG_ALWAYS_FATAL("failed to resolve tinyalsa symbols: open=%p read=%p close=%p (%s)",
                         real_pcm_open, real_pcm_read, real_pcm_close, dlerror());
}

Settings read_settings() {
    Settings s;
    s.enable = property_get_bool("persist.vendor.amznaec.enable",
                                 property_get_bool("ro.vendor.amznaec.enable", true));
    s.aec = property_get_bool("persist.vendor.amznaec.aec", true);
    s.ns = property_get_bool("persist.vendor.amznaec.ns",
                             property_get_bool("ro.vendor.amznaec.ns", true));
    s.hpf = property_get_bool("persist.vendor.amznaec.hpf", true);
    s.log = property_get_bool("persist.vendor.amznaec.log", false);
    s.aec_level = property_get_int32("persist.vendor.amznaec.aec_level",
                                     property_get_int32("ro.vendor.amznaec.aec_level", 0));
    s.ns_level = property_get_int32("persist.vendor.amznaec.ns_level", 0);
    s.delay_ms = property_get_int32("persist.vendor.amznaec.delay_ms", 0);
    s.extended = property_get_bool("persist.vendor.amznaec.extended", true);
    s.agnostic = property_get_bool("persist.vendor.amznaec.agnostic", false);
    s.mics = property_get_int32("persist.vendor.amznaec.mics", 0x1) & 0xf;
    s.mute = property_get_int32("persist.vendor.amznaec.mute", 0) & 0xf;
    s.array = property_get_int32("persist.vendor.amznaec.array", 0);
    s.target_deg = property_get_int32("persist.vendor.amznaec.target", 90);
    property_get("persist.vendor.amznaec.geom", s.geom, "");
    property_get("persist.vendor.amznaec.replay", s.replay, "");
    property_get("persist.vendor.amznaec.dump", s.dump, "");
    char null_default[PROPERTY_VALUE_MAX];
    property_get("ro.vendor.amznaec.null", null_default, "");
    property_get("persist.vendor.amznaec.null", s.null_path, null_default);
    s.engine = property_get_int32("persist.vendor.amznaec.engine",
                                  property_get_int32("ro.vendor.amznaec.engine", 0));
    s.split_hz = property_get_int32("persist.vendor.amznaec.split_hz", 1000);
    s.spx_filter_ms = property_get_int32("persist.vendor.amznaec.spx_filter_ms", 64);
    s.spx_echo_suppress = property_get_int32("persist.vendor.amznaec.spx_echo_suppress", 0);
    s.spx_echo_suppress_active = property_get_int32("persist.vendor.amznaec.spx_echo_suppress_active", 0);
    s.spx_denoise = property_get_int32("persist.vendor.amznaec.spx_denoise", 0);
    s.spx_noise_suppress = property_get_int32("persist.vendor.amznaec.spx_noise_suppress", -15);
    s.spx_stereo = property_get_int32("persist.vendor.amznaec.spx_stereo", 1);
    s.spx_headroom_db = property_get_int32("persist.vendor.amznaec.spx_headroom_db", 12);
    s.gain_db = property_get_int32("persist.vendor.amznaec.gain_db",
                                   property_get_int32("ro.vendor.amznaec.gain_db", 20));
    s.ref_clip = property_get_int32("persist.vendor.amznaec.ref_clip", 0);
    return s;
}

webrtc::AudioProcessing* make_apm(const Settings& s, int in_channels, bool beamform) {
    /* The FPGA delivers the loopback in the same frame as the microphones,
     * so the far end is already aligned and the plain filter with a fixed
     * delay converges fine. The robust modes are kept as options. */
    webrtc::Config cfg;
    cfg.Set<webrtc::ExtendedFilter>(new webrtc::ExtendedFilter(s.extended));
    cfg.Set<webrtc::DelayAgnostic>(new webrtc::DelayAgnostic(s.agnostic));
    if (beamform) {
        float az = (float)s.target_deg * (float)M_PI / 180.f;
        cfg.Set<webrtc::Beamforming>(new webrtc::Beamforming(
            true, g.geometry, webrtc::SphericalPointf(az, 0.f, 1.f)));
    }
    webrtc::AudioProcessing* apm = webrtc::AudioProcessing::Create(cfg);
    if (!apm) return nullptr;
    const webrtc::ProcessingConfig pc = {
        {{kRate, (size_t)in_channels}, {kRate, 1}, {kRate, 1}, {kRate, 1}}};
    if (apm->Initialize(pc) != 0) {
        ALOGE("AudioProcessing::Initialize failed");
        delete apm;
        return nullptr;
    }
    apm->high_pass_filter()->Enable(s.hpf);
    if (s.aec) {
        webrtc::EchoCancellation* ec = apm->echo_cancellation();
        ec->enable_drift_compensation(false);
        ec->set_suppression_level(
            s.aec_level <= 0 ? webrtc::EchoCancellation::kLowSuppression
            : s.aec_level == 1 ? webrtc::EchoCancellation::kModerateSuppression
                               : webrtc::EchoCancellation::kHighSuppression);
        ec->Enable(true);
    }
    if (s.ns) {
        webrtc::NoiseSuppression* ns = apm->noise_suppression();
        ns->set_level(s.ns_level <= 0 ? webrtc::NoiseSuppression::kLow
                      : s.ns_level == 1 ? webrtc::NoiseSuppression::kModerate
                      : s.ns_level == 2 ? webrtc::NoiseSuppression::kHigh
                                        : webrtc::NoiseSuppression::kVeryHigh);
        ns->Enable(true);
    }
    return apm;
}

void teardown_l() {
    for (int i = 0; i < kMics; i++) {
        delete g.apm[i];
        g.apm[i] = nullptr;
    }
    g.pcm = nullptr;
    if (g.spx_pp) { speex_preprocess_state_destroy(g.spx_pp); g.spx_pp = nullptr; }
    if (g.spx) { speex_echo_state_destroy(g.spx); g.spx = nullptr; }
    if (g.pattern) { mic_pattern_free(g.pattern); g.pattern = nullptr; }
    if (g.null) { speaker_null_free(g.null); g.null = nullptr; }
    g.hpf_x1 = g.hpf_y1 = 0;
    g.in.clear();
    g.out.clear();
    g.geometry.clear();
    if (g.replay) { fclose(g.replay); g.replay = nullptr; }
    if (g.dump_in) { fclose(g.dump_in); g.dump_in = nullptr; }
    if (g.dump_out) { fclose(g.dump_out); g.dump_out = nullptr; }
}

int64_t now_ns() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

void close_raw_dump_l() {
    if (g.raw_in) { fclose(g.raw_in); g.raw_in = nullptr; }
    if (g.raw_out) { fclose(g.raw_out); g.raw_out = nullptr; }
    if (g.raw_path[0]) ALOGW("stopped dumping to %s.{in,out}.raw", g.raw_path);
    g.raw_path[0] = 0;
}

/* persist.echo.mic, checked at most once a second from the read path. */
void check_mic_l(int64_t now, bool force) {
    if (!force && now - g.mic_checked_ns < 1000000000LL) return;
    g.mic_checked_ns = now;
    int mic = property_get_int32("persist.echo.mic", 0);
    if (mic < 0 || mic >= g.mics) mic = 0;
    if (mic != g.mic || (force && mic != 0)) ALOGI("the microphone in channel 0 is microphone %d", mic);
    g.mic = mic;
}

/* Swaps the chosen microphone with channel 0 in every frame. The samples
 * are only moved, never changed. */
void use_mic_l(uint8_t* buf, unsigned count) {
    if (g.mic <= 0 || count % g.frame_bytes) return;
    for (unsigned off = 0; off < count; off += g.frame_bytes) {
        uint8_t* a = buf + off;
        uint8_t* b = a + g.mic * 3;
        uint8_t t[3] = {a[0], a[1], a[2]};
        a[0] = b[0]; a[1] = b[1]; a[2] = b[2];
        b[0] = t[0]; b[1] = t[1]; b[2] = t[2];
    }
}

/* Processing is off: the frames go to the dump as captured, while
 * persist.vendor.amznaec.dump names one, and with persist.vendor.amznaec.log
 * the longest gap between the blob's reads is logged every 5 s. */
void raw_read_l(void* data, unsigned count, int64_t start) {
    if (g.last_read_ns) {
        double gap = (start - g.last_read_ns) / 1e6;
        if (gap > g.max_gap_ms) g.max_gap_ms = gap;
        if (gap > 250) ALOGW("the HAL did not read the microphones for %.0f ms", gap);
    }
    g.last_read_ns = start;
    int64_t now = now_ns();
    if (g.raw_log && now - g.raw_logged_ns >= 5000000000LL) {
        if (g.raw_logged_ns) ALOGI("5s: processing off, longest read gap %.0f ms", g.max_gap_ms);
        g.raw_logged_ns = now;
        g.max_gap_ms = 0;
    }
    if (now - g.raw_checked_ns >= 1000000000LL) {
        g.raw_checked_ns = now;
        bool log = property_get_bool("persist.vendor.amznaec.log", false);
        if (log != g.raw_log) {
            g.raw_log = log;
            g.raw_logged_ns = 0;
            g.max_gap_ms = 0;
        }
        char path[PROPERTY_VALUE_MAX];
        property_get("persist.vendor.amznaec.dump", path, "");
        if (strcmp(path, g.raw_path)) {
            close_raw_dump_l();
            if (path[0]) {
                std::string a = std::string(path) + ".in.raw", b = std::string(path) + ".out.raw";
                g.raw_in = fopen(a.c_str(), "wb");
                g.raw_out = fopen(b.c_str(), "wb");
                strlcpy(g.raw_path, path, sizeof(g.raw_path));
                ALOGW("dumping the unprocessed microphones to %s.{in,out}.raw: %s", path,
                      (g.raw_in && g.raw_out) ? "ok" : "open failed");
            }
        }
    }
    check_mic_l(now, false);
    if (g.raw_in) fwrite(data, 1, count, g.raw_in);
    use_mic_l((uint8_t*)data, count);
    if (g.raw_out) fwrite(data, 1, count, g.raw_out);
}

inline int32_t s24(const uint8_t* p) {
    int32_t v = p[0] | (p[1] << 8) | (p[2] << 16);
    return (v & 0x800000) ? v - (1 << 24) : v;
}

inline void put24(uint8_t* p, int32_t v) {
    if (v > 0x7fffff) v = 0x7fffff;
    if (v < -0x800000) v = -0x800000;
    p[0] = v & 0xff;
    p[1] = (v >> 8) & 0xff;
    p[2] = (v >> 16) & 0xff;
}

/* Parse "x,y,z,..." metres for nsel mics; fall back to a 2 cm line along x. */
void build_geometry(const Settings& s) {
    g.geometry.clear();
    std::vector<float> v;
    const char* p = s.geom;
    while (*p) {
        char* end;
        float f = strtof(p, &end);
        if (end == p) break;
        v.push_back(f);
        p = (*end == ',') ? end + 1 : end;
    }
    bool ok = v.size() == (size_t)g.nsel * 3;
    if (ok) {
        for (int i = 0; i < g.nsel; i++)
            g.geometry.push_back(webrtc::Point(v[3 * i], v[3 * i + 1], v[3 * i + 2]));
        /* the beamformer divides by the minimum spacing */
        for (int i = 0; i < g.nsel && ok; i++)
            for (int j = i + 1; j < g.nsel; j++) {
                float dx = v[3 * i] - v[3 * j], dy = v[3 * i + 1] - v[3 * j + 1],
                      dz = v[3 * i + 2] - v[3 * j + 2];
                if (dx * dx + dy * dy + dz * dz < 0.005f * 0.005f) ok = false;
            }
    }
    if (!ok) {
        if (s.geom[0]) ALOGW("ignoring persist.vendor.amznaec.geom \"%s\"", s.geom);
        g.geometry.clear();
        for (int i = 0; i < g.nsel; i++)
            g.geometry.push_back(webrtc::Point(((float)i - ((float)g.nsel - 1) / 2.f) * 0.02f, 0.f, 0.f));
    }
}

inline float s24f(const uint8_t* p) { return (float)s24(p) / 8388608.f; }

inline void putf(uint8_t* p, float v) {
    if (v > 0.9999999f) v = 0.9999999f;
    if (v < -1.f) v = -1.f;
    put24(p, (int32_t)(v * 8388608.f));
}

void run_apm(webrtc::AudioProcessing* apm, const float* const* src, int in_channels, float* dst) {
    const float* rev[1] = {g.ref};
    apm->AnalyzeReverseStream(rev, kBlock, kRate, webrtc::AudioProcessing::kMono);
    apm->set_stream_delay_ms(g.s.delay_ms);
    float* out[1] = {dst};
    if (apm->ProcessStream(src, webrtc::StreamConfig(kRate, in_channels),
                           webrtc::StreamConfig(kRate, 1), out) != 0)
        memcpy(dst, src[0], sizeof(float) * kBlock);
}

/* Speex path: linear MDF canceller on one float block, optional preprocessor. */
void run_speex(const float* src, float* dst) {
    int16_t near16[kBlock], ref16[kBlock * 2], out16[kBlock];
    /* first order high pass at ~80 Hz, keeps the DC and rumble out of the filter */
    const float a = 0.969f;
    const float sc = 32768.f * powf(10.f, -(float)g.s.spx_headroom_db / 20.f);
    for (int i = 0; i < kBlock; i++) {
        float x = src[i];
        float y = a * (g.hpf_y1 + x - g.hpf_x1);
        g.hpf_x1 = x; g.hpf_y1 = y;
        float v = g.s.hpf ? y : x;
        near16[i] = (int16_t)fmaxf(-32768.f, fminf(32767.f, v * sc));
        if (g.s.spx_stereo) {
            ref16[2 * i] = (int16_t)fmaxf(-32768.f, fminf(32767.f, g.refl[i] * sc));
            ref16[2 * i + 1] = (int16_t)fmaxf(-32768.f, fminf(32767.f, g.refr[i] * sc));
        } else {
            ref16[i] = (int16_t)fmaxf(-32768.f, fminf(32767.f, g.ref[i] * sc));
        }
    }
    speex_echo_cancellation(g.spx, near16, ref16, out16);
    if (g.spx_pp) speex_preprocess_run(g.spx_pp, out16);
    for (int i = 0; i < kBlock; i++) dst[i] = out16[i] / sc;
}

bool make_speex(const Settings& s) {
    int taps = (s.spx_filter_ms * kRate / 1000 / kBlock) * kBlock;
    if (taps < kBlock * 2) taps = kBlock * 2;
    g.spx = s.spx_stereo ? speex_echo_state_init_mc(kBlock, taps, 1, 2)
                         : speex_echo_state_init(kBlock, taps);
    if (!g.spx) return false;
    int rate = kRate;
    speex_echo_ctl(g.spx, SPEEX_ECHO_SET_SAMPLING_RATE, &rate);
    if (s.spx_echo_suppress != 0 || s.spx_denoise) {
        g.spx_pp = speex_preprocess_state_init(kBlock, kRate);
        if (!g.spx_pp) return false;
        int on = s.spx_denoise ? 1 : 0, off = 0;
        speex_preprocess_ctl(g.spx_pp, SPEEX_PREPROCESS_SET_DENOISE, &on);
        speex_preprocess_ctl(g.spx_pp, SPEEX_PREPROCESS_SET_AGC, &off);
        speex_preprocess_ctl(g.spx_pp, SPEEX_PREPROCESS_SET_DEREVERB, &off);
        int ns = s.spx_noise_suppress;
        speex_preprocess_ctl(g.spx_pp, SPEEX_PREPROCESS_SET_NOISE_SUPPRESS, &ns);
        if (s.spx_echo_suppress != 0) {
            speex_preprocess_ctl(g.spx_pp, SPEEX_PREPROCESS_SET_ECHO_STATE, g.spx);
            int es = s.spx_echo_suppress, esa = s.spx_echo_suppress_active;
            speex_preprocess_ctl(g.spx_pp, SPEEX_PREPROCESS_SET_ECHO_SUPPRESS, &es);
            speex_preprocess_ctl(g.spx_pp, SPEEX_PREPROCESS_SET_ECHO_SUPPRESS_ACTIVE, &esa);
        }
    }
    return true;
}

/* Process one 10 ms block of raw frames in place. */
void process_block_l(uint8_t* frames) {
    double e_ref = 0, e_in = 0, e_out = 0;
    for (int f = 0; f < kBlock; f++) {
        const uint8_t* fr = frames + f * g.frame_bytes;
        for (int m = 0; m < g.mics; m++) g.near_[m][f] = s24f(fr + m * 3);
        g.refl[f] = s24f(fr + g.mics * 3);
        g.refr[f] = s24f(fr + (g.mics + 1) * 3);
        if (g.s.ref_clip > 0) {
            float c = (float)g.s.ref_clip / 1000.f;
            g.refl[f] = fmaxf(-c, fminf(c, g.refl[f]));
            g.refr[f] = fmaxf(-c, fminf(c, g.refr[f]));
        }
        g.ref[f] = (g.refl[f] + g.refr[f]) * 0.5f;
        e_ref += (double)g.ref[f] * g.ref[f];
        e_in += (double)g.near_[g.sel[0]][f] * g.near_[g.sel[0]][f];
    }

    if (g.null) {
        const float* mics[kMics];
        for (int m = 0; m < g.mics; m++) mics[m] = g.near_[m];
        speaker_null_process(g.null, mics, g.ref, g.null_out);
        memcpy(g.near_[0], g.null_out, sizeof(g.null_out));
    }

    if (g.spx && g.apm[g.sel[0]] && g.mode == 0) {
        /* engine 3: Speex's linear filter, then WebRTC on what it leaves */
        run_speex(g.near_[g.sel[0]], g.linear);
        const float* src[1] = {g.linear};
        run_apm(g.apm[g.sel[0]], src, 1, g.outbuf);
        memcpy(g.near_[g.sel[0]], g.outbuf, sizeof(g.outbuf));
    } else if (g.spx && g.pattern && g.mode == 0) {
        const float* mics[kMics];
        for (int m = 0; m < g.mics; m++) mics[m] = g.near_[m];
        run_speex(g.near_[0], g.linear);
        mic_pattern_process(g.pattern, g.linear, mics, g.ref, kBlock, g.outbuf);
        memcpy(g.near_[0], g.outbuf, sizeof(g.outbuf));
    } else if (g.spx && g.mode == 0) {
        run_speex(g.near_[g.sel[0]], g.outbuf);
        memcpy(g.near_[g.sel[0]], g.outbuf, sizeof(g.outbuf));
    } else if (g.spx && g.mode == 1) {
        float scale = 1.f / (float)g.nsel;
        for (int f = 0; f < kBlock; f++) {
            float a = 0;
            for (int k = 0; k < g.nsel; k++) a += g.near_[g.sel[k]][f];
            g.mix[f] = a * scale;
        }
        run_speex(g.mix, g.outbuf);
        memcpy(g.near_[0], g.outbuf, sizeof(g.outbuf));
    } else if (g.mode == 0) {
        for (int k = 0; k < g.nsel; k++) {
            int m = g.sel[k];
            if (!g.apm[m]) continue;
            const float* src[1] = {g.near_[m]};
            run_apm(g.apm[m], src, 1, g.outbuf);
            memcpy(g.near_[m], g.outbuf, sizeof(g.outbuf));
        }
    } else if (g.mode == 1) {
        float scale = 1.f / (float)g.nsel;
        for (int f = 0; f < kBlock; f++) {
            float a = 0;
            for (int k = 0; k < g.nsel; k++) a += g.near_[g.sel[k]][f];
            g.mix[f] = a * scale;
        }
        const float* src[1] = {g.mix};
        run_apm(g.apm[0], src, 1, g.outbuf);
        memcpy(g.near_[0], g.outbuf, sizeof(g.outbuf));
    } else {
        const float* src[kMics];
        for (int k = 0; k < g.nsel; k++) src[k] = g.near_[g.sel[k]];
        run_apm(g.apm[0], src, g.nsel, g.outbuf);
        memcpy(g.near_[0], g.outbuf, sizeof(g.outbuf));
    }

    const float gain = powf(10.f, (float)g.s.gain_db / 20.f);
    for (int f = 0; f < kBlock; f++) {
        uint8_t* fr = frames + f * g.frame_bytes;
        for (int m = 0; m < g.mics; m++) {
            bool processed = (g.mode == 0) ? (g.apm[m] != nullptr || (g.spx && m == g.sel[0])) : (m == 0);
            if (g.s.mute & (1 << m))
                put24(fr + m * 3, 0);
            else if (processed)
                putf(fr + m * 3, g.near_[m][f] * gain);
        }
        int o = (g.mode == 0) ? g.sel[0] : 0;
        e_out += (double)g.near_[o][f] * g.near_[o][f];
    }

    g.e_ref += e_ref;
    g.e_in += e_in;
    g.e_out += e_out;
    if (++g.blocks % 500 == 0 && g.s.log) {
        double n = 500.0 * kBlock;
        auto dbf = [n](double e) { return e > 0 ? 10.0 * log10(e / n) : -120.0; };
        webrtc::AudioProcessing* a0 = (g.mode == 0) ? g.apm[g.sel[0]] : g.apm[0];
        ALOGI("5s: ref %.1f dBFS, mic in %.1f dBFS, out %.1f dBFS, echo %s, mode %d, engine %s, pattern %.2f, "
              "longest read gap %.0f ms, longest processing %.1f ms",
              dbf(g.e_ref), dbf(g.e_in), dbf(g.e_out),
              a0 ? (a0->echo_cancellation()->stream_has_echo() ? "yes" : "no") : "n/a", g.mode,
              g.pattern ? "speex+pattern" : g.spx && a0 ? "speex+webrtc" : g.spx ? "speex" : "webrtc",
              g.pattern ? mic_pattern_mix(g.pattern) : 0.0f, g.max_gap_ms, g.max_proc_ms);
        g.e_ref = g.e_in = g.e_out = 0;
        g.max_gap_ms = g.max_proc_ms = 0;
    }
}

bool is_mic_pcm(unsigned device, unsigned flags, const struct pcm_config* c) {
    if (!(flags & PCM_IN) || !c) return false;
    /* Recognise the FPGA stream by shape rather than by device number, so a
     * renumbered card cannot make this touch the wrong stream: four or six
     * channels, the microphones and the two loopback channels. */
    return (c->channels == 4 || c->channels == 6) && c->rate == (unsigned)kRate &&
           c->format == PCM_FORMAT_S24_3LE && device < 64;
}

}  // namespace

extern "C" struct pcm* pcm_open(unsigned int card, unsigned int device, unsigned int flags,
                                struct pcm_config* config) {
    resolve();
    struct pcm* pcm = real_pcm_open(card, device, flags, config);
    if (!pcm || !is_mic_pcm(device, flags, config)) return pcm;

    pthread_mutex_lock(&g.lock);
    teardown_l();
    close_raw_dump_l();
    g.raw = nullptr;
    g.s = read_settings();
    g.mics = (int)config->channels - 2;
    g.frame_bytes = config->channels * 3;
    g.block_bytes = kBlock * g.frame_bytes;
    check_mic_l(now_ns(), true);
    if (!g.s.enable) {
        g.raw = pcm;
        g.last_read_ns = 0;
        ALOGI("mic PCM %u:%u opened, processing disabled by property", card, device);
        pthread_mutex_unlock(&g.lock);
        return pcm;
    }
    g.nsel = 0;
    for (int i = 0; i < g.mics; i++)
        if (g.s.mics & (1 << i)) g.sel[g.nsel++] = i;
    if (g.nsel == 0) { g.sel[0] = 0; g.nsel = 1; }
    g.mode = g.s.array;
    if (g.mode < 0 || g.mode > 2 || (g.mode != 0 && g.nsel < 2)) g.mode = 0;
    build_geometry(g.s);
    bool ok = true;
    if (g.s.engine == 3 && g.mode == 0) {
        ok = make_speex(g.s);
        if (ok) {
            g.apm[g.sel[0]] = make_apm(g.s, 1, false);
            ok = g.apm[g.sel[0]] != nullptr;
        }
    } else if ((g.s.engine == 1 || g.s.engine == 2) && g.mode != 2) {
        ok = make_speex(g.s);
        /* The pattern removal needs microphone 0 as the output and a second
         * microphone. Without them this is engine 1. */
        if (ok && g.s.engine == 2 && g.mode == 0 && g.mics >= 2 && g.sel[0] == 0) {
            g.pattern = mic_pattern_create(g.mics, g.s.split_hz);
            if (!g.pattern) ALOGW("pattern removal unavailable, running Speex alone");
        }
    } else if (g.mode == 0) {
        for (int k = 0; k < g.nsel && ok; k++) {
            g.apm[g.sel[k]] = make_apm(g.s, 1, false);
            ok = g.apm[g.sel[k]] != nullptr;
        }
    } else {
        g.apm[0] = make_apm(g.s, g.mode == 2 ? g.nsel : 1, g.mode == 2);
        ok = g.apm[0] != nullptr;
    }
    if (ok && g.s.null_path[0]) {
        /* The null replaces microphone 0, so it needs microphone 0 as the
         * output and the others to compare with. */
        if (g.mics >= 2 && g.sel[0] == 0) g.null = speaker_null_load(g.s.null_path, g.mics);
        if (!g.null) ALOGW("no speaker null from %s, running without it", g.s.null_path);
    }
    if (!ok) {
        ALOGE("could not create the audio processors, passing audio through");
        teardown_l();
    } else {
        g.pcm = pcm;
        if (g.s.replay[0]) {
            g.replay = fopen(g.s.replay, "rb");
            ALOGW("replaying %s instead of the microphones: %s", g.s.replay, g.replay ? "ok" : "open failed");
        }
        if (g.s.dump[0]) {
            std::string a = std::string(g.s.dump) + ".in.raw", b = std::string(g.s.dump) + ".out.raw";
            g.dump_in = fopen(a.c_str(), "wb");
            g.dump_out = fopen(b.c_str(), "wb");
            ALOGW("dumping to %s.{in,out}.raw: %s", g.s.dump, (g.dump_in && g.dump_out) ? "ok" : "open failed");
        }
        g.in.reserve(4 * g.block_bytes);
        g.out.assign(g.block_bytes, 0); /* one block of priming silence */
        std::string geom;
        for (auto& pt : g.geometry) {
            char b[48];
            snprintf(b, sizeof(b), "%s(%.3f,%.3f,%.3f)", geom.empty() ? "" : " ", pt.x(), pt.y(), pt.z());
            geom += b;
        }
        ALOGI("mic PCM %u:%u opened: %u ch %u Hz period %u; aec=%d(level %d) ns=%d(level %d) "
              "hpf=%d delay=%dms extended=%d agnostic=%d mics=0x%x mute=0x%x array=%d target=%d "
              "geometry %s; engine %s (filter %d ms, echo suppress %d/%d dB, denoise %d/%d dB, stereo %d); gain %d dB; "
              "speaker null %s",
              card, device, config->channels, config->rate, config->period_size,
              g.s.aec, g.s.aec_level, g.s.ns, g.s.ns_level, g.s.hpf, g.s.delay_ms,
              g.s.extended, g.s.agnostic, g.s.mics, g.s.mute, g.mode, g.s.target_deg, geom.c_str(),
              g.pattern ? "speex+pattern" : g.spx && g.apm[g.sel[0]] ? "speex+webrtc" : g.spx ? "speex" : "webrtc", g.s.spx_filter_ms, g.s.spx_echo_suppress,
              g.s.spx_echo_suppress_active, g.s.spx_denoise, g.s.spx_noise_suppress, g.s.spx_stereo, g.s.gain_db,
              g.null ? g.s.null_path : "off");
    }
    pthread_mutex_unlock(&g.lock);
    return pcm;
}

extern "C" int pcm_read(struct pcm* pcm, void* data, unsigned int count) {
    resolve();
    int64_t start = now_ns();
    int rc = real_pcm_read(pcm, data, count);
    if (rc == 0 && pcm && pcm == g.raw && count) {
        pthread_mutex_lock(&g.lock);
        if (pcm == g.raw) raw_read_l(data, count, start);
        pthread_mutex_unlock(&g.lock);
        return rc;
    }
    if (rc != 0 || pcm != g.pcm || count == 0 || (count % g.frame_bytes) != 0) return rc;

    pthread_mutex_lock(&g.lock);
    if (pcm == g.pcm) {
        int64_t read = now_ns();
        if (g.last_read_ns) {
            double gap = (start - g.last_read_ns) / 1e6;
            if (gap > g.max_gap_ms) g.max_gap_ms = gap;
            if (gap > 250) ALOGW("the HAL did not read the microphones for %.0f ms", gap);
        }
        g.last_read_ns = start;
        uint8_t* buf = (uint8_t*)data;
        if (g.replay) {
            size_t got = fread(buf, 1, count, g.replay);
            if (got < count) { rewind(g.replay); fread(buf + got, 1, count - got, g.replay); }
        }
        if (g.dump_in) fwrite(buf, 1, count, g.dump_in);
        check_mic_l(read, false);
        use_mic_l(buf, count);
        g.in.insert(g.in.end(), buf, buf + count);
        size_t off = 0;
        while (g.in.size() - off >= g.block_bytes) {
            process_block_l(g.in.data() + off);
            g.out.insert(g.out.end(), g.in.begin() + off, g.in.begin() + off + g.block_bytes);
            off += g.block_bytes;
        }
        if (off) g.in.erase(g.in.begin(), g.in.begin() + off);
        /* By construction out always holds at least count bytes here: it was
         * primed with one block and every call adds as much as it removes. */
        if (g.out.size() >= count) {
            memcpy(buf, g.out.data(), count);
            g.out.erase(g.out.begin(), g.out.begin() + count);
            if (g.dump_out) fwrite(buf, 1, count, g.dump_out);
        } else {
            ALOGW("output underrun (%zu < %u), returning unprocessed audio", g.out.size(), count);
        }
        double proc = (now_ns() - read) / 1e6;
        if (proc > g.max_proc_ms) g.max_proc_ms = proc;
    }
    pthread_mutex_unlock(&g.lock);
    return rc;
}

extern "C" int pcm_close(struct pcm* pcm) {
    resolve();
    pthread_mutex_lock(&g.lock);
    if (pcm == g.raw) {
        close_raw_dump_l();
        g.raw = nullptr;
        g.last_read_ns = 0;
    }
    if (pcm == g.pcm) {
        ALOGI("mic PCM closed after %u blocks", g.blocks);
        teardown_l();
        g.blocks = 0;
        g.last_read_ns = 0;
    }
    pthread_mutex_unlock(&g.lock);
    return real_pcm_close(pcm);
}
