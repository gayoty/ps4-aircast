// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef PS4_AIRCAST_MPEGTS_H
#define PS4_AIRCAST_MPEGTS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Initialize / shutdown the shared MPEG-TS & HLS streaming engine. */
void aircast_ts_init(int fps);
void aircast_ts_stop(void);

/* Update active SPS/PPS (raw NAL units without 00 00 00 01 start code) and FPS. */
void aircast_ts_set_sps_pps(const uint8_t *sps, size_t sps_len,
                            const uint8_t *pps, size_t pps_len,
                            int fps);

/* Notify encoder discontinuity (e.g. bitrate change or standby resume). */
void aircast_ts_discontinuity(void);

/* Feed one Annex-B H.264 access unit at 90 kHz PTS. */
void aircast_ts_feed_video(const uint8_t *annexb, size_t len, uint32_t pts90k, int is_key);

/* Feed one raw AAC-LC frame (without ADTS header, 48 kHz stereo, 1024 samples). */
void aircast_ts_feed_audio_aac(const uint8_t *raw_aac, size_t len);

/* Serve continuous live MPEG-TS stream over an accepted HTTP client socket (GET /stream.ts).
 * Requests an IDR keyframe via keyframe_cb if provided. */
void aircast_ts_serve_stream(int fd, void (*request_keyframe_cb)(void));

/* Serve Apple HLS live playlist (GET /live.m3u8). */
void aircast_hls_serve_playlist(int fd);

/* Serve an Apple HLS .ts segment by sequence number (GET /hls/<seq>.ts). */
void aircast_hls_serve_segment(int fd, uint64_t seq);

/* Snapshot counters for telemetry JSON. */
void aircast_ts_stats(int *out_ts_clients, int *out_hls_ready, uint64_t *out_hls_seq);

#ifdef __cplusplus
}
#endif

#endif /* PS4_AIRCAST_MPEGTS_H */
