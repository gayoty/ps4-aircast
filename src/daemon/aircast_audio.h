// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef PS4_AIRCAST_AUDIO_H
#define PS4_AIRCAST_AUDIO_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define AIRCAST_AUDIO_UDP_PORT 7522
#define AIRCAST_AUDIO_RATE 48000
#define AIRCAST_AUDIO_CHANNELS 2
#define AIRCAST_PLUGIN_STATE_PATH "/data/GoldHEN/ps4aircast_streaming"

/* Callback for publishing converted float32 stereo 48kHz PCM to HTTP (/audio, /audio.wav). */
typedef int (*aircast_pcm_f32_cb)(const void *data, size_t len, uint32_t pts);

/* Callback for publishing raw encoded AAC-LC frames (no ADTS) to TS/HLS/RTMP. */
typedef void (*aircast_aac_raw_cb)(const uint8_t *aac, size_t len);

/* Start/stop the always-on loopback UDP audio tap receiver + AAC encoder. */
int aircast_audio_start(uint16_t port, aircast_pcm_f32_cb pcm_cb, aircast_aac_raw_cb aac_cb);
void aircast_audio_stop(void);

/* Live audio stats for /aircast/status telemetry. */
void aircast_audio_stats(int *out_live, uint64_t *out_packets, uint64_t *out_aac_frames);

#ifdef __cplusplus
}
#endif

#endif /* PS4_AIRCAST_AUDIO_H */
