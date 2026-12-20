// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef PS4_AIRCAST_STATUS_H
#define PS4_AIRCAST_STATUS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define AIRCAST_DATA_DIR "/data/ps4aircast"
#define AIRCAST_BITRATE_CFG "/data/ps4aircast/bitrate.cfg"
#define AIRCAST_QUALITY_CFG "/data/ps4aircast/quality.cfg"
#define AIRCAST_QUALITY_TRY "/data/ps4aircast/quality.trying"
#define AIRCAST_PRO_CFG "/data/ps4aircast/is_pro"
#define AIRCAST_DEFAULT_QUALITY 720u
#define AIRCAST_DEFAULT_BITRATE_KBPS 10000u
#define AIRCAST_MIN_BITRATE_KBPS 2000u
#define AIRCAST_MAX_BITRATE_KBPS 15000u

/* Detect console LAN IPv4 address without sending network traffic. */
void aircast_detect_lan_ip(char *out, size_t cap);
/* Comma-separated list of all active non-loopback IPv4 addresses on the console. */
void aircast_list_lan_ips(char *out, size_t cap);
/* Returns 1 on PS4 Pro (Neo, supports native 1080p60 profile 20), 0 on Fat/Slim (720p60 profile 19). */
int aircast_console_is_pro(void);

/* Bitrate persistence & runtime switching state. */
uint32_t aircast_bitrate_load(void);
int aircast_bitrate_request(uint32_t kbps);
uint32_t aircast_bitrate_current(void);
int aircast_bitrate_take_pending(uint32_t *out_kbps);

/* Quality tiers: 720 (720p60), 1080 (1080p60, default), 1440 ("2K") and 2160 ("4K").
 * The PS4 hardware H.264 encoder (Avcap / RemotePlay) tops out at 1080p60, so the
 * 2K and 4K tiers capture the 1080p60 profile at the highest bitrates the encoder
 * accepts (14 / 15 Mbps). Tiers above 720p are crash-guarded: if the previous
 * attempt never produced a frame the daemon falls back to 720p on the next start. */
uint32_t aircast_quality_load(void);
int aircast_quality_request(uint32_t tier);
uint32_t aircast_quality_current(void);
int aircast_quality_take_pending(uint32_t *out_tier);
int aircast_quality_capture_height(uint32_t tier);
uint32_t aircast_quality_bitrate(uint32_t tier);
void aircast_quality_mark_trying(void);
void aircast_quality_mark_ok(void);
void aircast_quality_open_failed(void);
int aircast_quality_fell_back(void);

/* Build M3U playlist body for VLC / Infuse / nPlayer pointing to /stream.ts. */
size_t aircast_build_vlc_m3u(const char *host_hdr, int port, char *out, size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* PS4_AIRCAST_STATUS_H */
