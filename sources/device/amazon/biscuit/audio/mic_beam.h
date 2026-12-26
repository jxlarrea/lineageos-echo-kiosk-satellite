/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef BISCUIT_MIC_BEAM_H
#define BISCUIT_MIC_BEAM_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

/*
 * Reads the Echo Dot (2nd gen) and Echo (2nd gen) 7-microphone array directly
 * at 16 kHz and steers across eight 360-degree superdirective MVDR beams while
 * freezing beam switching during speaker playback for software echo
 * cancellation. See mic_beam.c.
 */

struct mic_beam_model;
struct mic_beam;

struct mic_beam_model* mic_beam_model_create(void);
void mic_beam_model_free(struct mic_beam_model* model);

/* Notes active PCM16 playback frames written to the output stream so beam
 * switching and ambient noise tracking freeze across speaker output and the
 * software echo canceller's tail. */
void mic_beam_note_speaker_write(struct mic_beam_model* model, const int16_t* pcm, size_t samples);

/* Opens 1-channel capture on the microphone array PCM (used by offline tools),
 * using default_mic (0 to 6) when persist.biscuit.mic is unset in raw mode. */
struct mic_beam* mic_beam_open(struct mic_beam_model* model, int default_mic);

/* Opens 1-channel or 2-channel 16 kHz capture on the microphone array PCM. */
struct mic_beam* mic_beam_open_stream(struct mic_beam_model* model, unsigned int channels,
                                      int default_mic);

/* Fills out with frames (1 or 2 channels of 16 kHz PCM16). Returns frames read
 * or a negative errno. */
ssize_t mic_beam_read(struct mic_beam* beam, int16_t* out, size_t frames);

/* Reports the monotonic capture timestamp and frame count on AudioFlinger's
 * stream timeline. */
int mic_beam_get_capture_position(struct mic_beam* beam, uint64_t stream_frames_read,
                                  int64_t* frames, int64_t* time_ns);

/* Writes live beamforming state to dumpsys media.audio_flinger. */
void mic_beam_dump(struct mic_beam* beam, int fd);

void mic_beam_close(struct mic_beam* beam);

#endif
