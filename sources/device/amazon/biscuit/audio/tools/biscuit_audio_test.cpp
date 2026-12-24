/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Plays a tone or a file, or records, through Android's audio stack, the
 * way an app does, to test the whole path down to the Fire OS HAL.
 *
 *   biscuit_audio_test play [seconds] [hz] [level 0-1]
 *   biscuit_audio_test wav <file>
 *   biscuit_audio_test record [seconds] [source]
 *
 * wav plays a 16-bit PCM WAV file, mono or stereo, at its own sample rate:
 * a sweep or noise made elsewhere to measure the speaker with.
 *
 * record prints the level of what it got. Source 6 is VOICE_RECOGNITION,
 * the capture Kiosk Satellite's wake word uses, which reads the microphone
 * array with the speaker removed. Source 1 is MIC.
 */

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <media/AudioRecord.h>
#include <media/AudioTrack.h>
#include <system/audio.h>
#include <utils/Errors.h>
#include <utils/String16.h>
#include <utils/StrongPointer.h>

using android::AudioRecord;
using android::AudioTrack;
using android::sp;
using android::status_t;
using android::String16;

static int play(int seconds, double hz, double level) {
    const uint32_t rate = 48000;
    size_t min_frames = 0;
    status_t ret = AudioTrack::getMinFrameCount(&min_frames, AUDIO_STREAM_MUSIC, rate);

    if (ret != android::NO_ERROR) {
        fprintf(stderr, "getMinFrameCount failed: %d\n", ret);
        return 1;
    }
    sp<AudioTrack> track = new AudioTrack(AUDIO_STREAM_MUSIC, rate, AUDIO_FORMAT_PCM_16_BIT,
                                          AUDIO_CHANNEL_OUT_STEREO, min_frames * 2,
                                          AUDIO_OUTPUT_FLAG_NONE, nullptr, nullptr, 0,
                                          AUDIO_SESSION_ALLOCATE, AudioTrack::TRANSFER_SYNC);
    if ((ret = track->initCheck()) != android::NO_ERROR) {
        fprintf(stderr, "AudioTrack init failed: %d\n", ret);
        return 1;
    }
    if ((ret = track->start()) != android::NO_ERROR) {
        fprintf(stderr, "AudioTrack start failed: %d\n", ret);
        return 1;
    }

    const size_t frames = 1024;
    int16_t buf[frames * 2];
    const int total = rate * seconds;
    int written = 0;

    while (written < total) {
        size_t todo = total - written < (int)frames ? total - written : frames;
        for (size_t i = 0; i < todo; i++) {
            double s = sin(2.0 * M_PI * hz * (written + i) / rate) * level * 32767.0;
            buf[i * 2] = buf[i * 2 + 1] = (int16_t)s;
        }
        ssize_t n = track->write(buf, todo * 2 * sizeof(int16_t), true);
        if (n < 0) {
            fprintf(stderr, "AudioTrack write failed: %zd\n", n);
            return 1;
        }
        written += n / (2 * sizeof(int16_t));
    }
    usleep(300000);
    track->stop();
    printf("played %d frames at %.0f Hz\n", written, hz);
    return 0;
}

static int record(int seconds, audio_source_t source) {
    const uint32_t rate = 16000;
    size_t min_frames = 0;
    status_t ret = AudioRecord::getMinFrameCount(&min_frames, rate, AUDIO_FORMAT_PCM_16_BIT,
                                                 AUDIO_CHANNEL_IN_MONO);

    if (ret != android::NO_ERROR) {
        fprintf(stderr, "getMinFrameCount failed: %d\n", ret);
        return 1;
    }
    sp<AudioRecord> rec = new AudioRecord(source, rate, AUDIO_FORMAT_PCM_16_BIT,
                                          AUDIO_CHANNEL_IN_MONO, String16("com.android.shell"),
                                          min_frames * 2, nullptr, nullptr, 0,
                                          AUDIO_SESSION_ALLOCATE, AudioRecord::TRANSFER_SYNC);
    if ((ret = rec->initCheck()) != android::NO_ERROR) {
        fprintf(stderr, "AudioRecord init failed: %d\n", ret);
        return 1;
    }
    if ((ret = rec->start()) != android::NO_ERROR) {
        fprintf(stderr, "AudioRecord start failed: %d\n", ret);
        return 1;
    }

    int16_t buf[1024];
    const int total = rate * seconds;
    int got = 0;
    int peak = 0;
    double sum = 0;

    while (got < total) {
        ssize_t n = rec->read(buf, sizeof(buf));
        if (n < 0) {
            fprintf(stderr, "AudioRecord read failed: %zd\n", n);
            return 1;
        }
        for (ssize_t i = 0; i < n / (ssize_t)sizeof(int16_t); i++) {
            int a = abs(buf[i]);
            if (a > peak) peak = a;
            sum += (double)buf[i] * buf[i];
        }
        got += n / sizeof(int16_t);
    }
    rec->stop();
    double rms = sqrt(sum / got);
    printf("recorded %d samples from source %d: rms=%.0f (%.1f dBFS) peak=%d\n", got,
           (int)source, rms, rms > 0 ? 20.0 * log10(rms / 32768.0) : -INFINITY, peak);
    return 0;
}

static uint32_t le32(const uint8_t* p) {
    return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int play_wav(const char* path) {
    FILE* f = fopen(path, "rb");
    uint8_t head[12], chunk[8], fmt[16];
    uint32_t rate = 0, data = 0;
    int channels = 0;

    if (!f) {
        fprintf(stderr, "cannot open %s\n", path);
        return 1;
    }
    if (fread(head, 1, 12, f) != 12 || memcmp(head, "RIFF", 4) || memcmp(head + 8, "WAVE", 4)) {
        fprintf(stderr, "%s is not a WAV file\n", path);
        return 1;
    }
    while (fread(chunk, 1, 8, f) == 8) {
        uint32_t size = le32(chunk + 4);

        if (!memcmp(chunk, "fmt ", 4) && size >= 16) {
            if (fread(fmt, 1, 16, f) != 16) break;
            if ((fmt[0] | (fmt[1] << 8)) != 1 || (fmt[14] | (fmt[15] << 8)) != 16) {
                fprintf(stderr, "%s is not 16-bit PCM\n", path);
                return 1;
            }
            channels = fmt[2] | (fmt[3] << 8);
            rate = le32(fmt + 4);
            fseek(f, size - 16 + (size & 1), SEEK_CUR);
        } else if (!memcmp(chunk, "data", 4)) {
            data = size;
            break;
        } else {
            fseek(f, size + (size & 1), SEEK_CUR);
        }
    }
    if (!data || !rate || channels < 1 || channels > 2) {
        fprintf(stderr, "%s: needs a fmt chunk, 1 or 2 channels and a data chunk\n", path);
        return 1;
    }

    size_t min_frames = 0;
    status_t ret = AudioTrack::getMinFrameCount(&min_frames, AUDIO_STREAM_MUSIC, rate);
    if (ret != android::NO_ERROR) {
        fprintf(stderr, "getMinFrameCount failed: %d\n", ret);
        return 1;
    }
    sp<AudioTrack> track = new AudioTrack(
            AUDIO_STREAM_MUSIC, rate, AUDIO_FORMAT_PCM_16_BIT,
            channels == 2 ? AUDIO_CHANNEL_OUT_STEREO : AUDIO_CHANNEL_OUT_MONO, min_frames * 2,
            AUDIO_OUTPUT_FLAG_NONE, nullptr, nullptr, 0, AUDIO_SESSION_ALLOCATE,
            AudioTrack::TRANSFER_SYNC);
    if ((ret = track->initCheck()) != android::NO_ERROR) {
        fprintf(stderr, "AudioTrack init failed: %d\n", ret);
        return 1;
    }
    if ((ret = track->start()) != android::NO_ERROR) {
        fprintf(stderr, "AudioTrack start failed: %d\n", ret);
        return 1;
    }

    const size_t frame = channels * sizeof(int16_t);
    uint8_t buf[4096];
    uint32_t left = data, played = 0;

    while (left >= frame) {
        size_t want = left < sizeof(buf) ? left - left % frame : sizeof(buf);
        size_t got = fread(buf, 1, want, f);

        got -= got % frame;
        if (!got) break;
        ssize_t n = track->write(buf, got, true);
        if (n < 0) {
            fprintf(stderr, "AudioTrack write failed: %zd\n", n);
            return 1;
        }
        played += n / frame;
        left -= got;
    }
    usleep(500000);
    track->stop();
    printf("played %u frames at %u Hz, %d channel%s\n", played, rate, channels,
           channels == 1 ? "" : "s");
    return 0;
}

int main(int argc, char** argv) {
    int ret;

    if (argc > 1 && !strcmp(argv[1], "play")) {
        ret = play(argc > 2 ? atoi(argv[2]) : 2, argc > 3 ? atof(argv[3]) : 880.0,
                   argc > 4 ? atof(argv[4]) : 0.35);
    } else if (argc > 2 && !strcmp(argv[1], "wav")) {
        ret = play_wav(argv[2]);
    } else if (argc > 1 && !strcmp(argv[1], "record")) {
        ret = record(argc > 2 ? atoi(argv[2]) : 3,
                     (audio_source_t)(argc > 3 ? atoi(argv[3]) : AUDIO_SOURCE_VOICE_RECOGNITION));
    } else {
        fprintf(stderr,
                "usage: %s play [seconds] [hz] [level] | wav <file> | record [seconds] [source]\n",
                argv[0]);
        return 2;
    }
    fflush(stdout);
    /* Skip the AudioTrack and AudioRecord destructors, which tear down the
     * binder threads of a short-lived shell tool badly. */
    _exit(ret);
}
