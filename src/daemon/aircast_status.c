// SPDX-License-Identifier: GPL-3.0-or-later
#define _POSIX_C_SOURCE 200809L

#include "aircast_status.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef __FreeBSD__
typedef unsigned int u_int;
#endif
#include <ifaddrs.h>

#ifndef IFF_UP
#define IFF_UP 0x1u
#endif
#ifndef IFF_LOOPBACK
#define IFF_LOOPBACK 0x8u
#endif
#ifndef IFF_RUNNING
#define IFF_RUNNING 0x40u
#endif

static pthread_mutex_t g_br_lock = PTHREAD_MUTEX_INITIALIZER;
static uint32_t g_br_current = AIRCAST_DEFAULT_BITRATE_KBPS;
static uint32_t g_br_pending = 0;
static int g_br_has_pending = 0;
static int g_br_loaded = 0;

static pthread_mutex_t g_q_lock = PTHREAD_MUTEX_INITIALIZER;
static uint32_t g_q_current = AIRCAST_DEFAULT_QUALITY;
static uint32_t g_q_pending = 0;
static int g_q_has_pending = 0;
static int g_q_loaded = 0;
static int g_q_fell_back = 0;

static int is_usable_lan_ip(const char *ip) {
  if (!ip || !ip[0]) return 0;
  if (strcmp(ip, "0.0.0.0") == 0) return 0;
  if (strncmp(ip, "127.", 4) == 0) return 0;
  if (strncmp(ip, "169.254.", 8) == 0) return 0;
  return 1;
}

static int is_rfc1918_ip(const char *ip) {
  if (strncmp(ip, "192.168.", 8) == 0) return 1;
  if (strncmp(ip, "10.", 3) == 0) return 1;
  if (strncmp(ip, "172.", 4) == 0) {
    unsigned long second = strtoul(ip + 4, NULL, 10);
    if (second >= 16 && second <= 31) return 1;
  }
  return 0;
}

static int try_probe_route_ip(const char *dst_ip, char *out, size_t cap) {
  int fd = socket(AF_INET, SOCK_DGRAM, 0);
  if (fd < 0) return -1;
  struct sockaddr_in dst;
  memset(&dst, 0, sizeof(dst));
  dst.sin_family = AF_INET;
  dst.sin_port = htons(53);
  inet_pton(AF_INET, dst_ip, &dst.sin_addr);
  int ok = -1;
  if (connect(fd, (struct sockaddr *)&dst, sizeof(dst)) == 0) {
    struct sockaddr_in loc;
    socklen_t len = sizeof(loc);
    if (getsockname(fd, (struct sockaddr *)&loc, &len) == 0) {
      char buf[INET_ADDRSTRLEN];
      if (inet_ntop(AF_INET, &loc.sin_addr, buf, sizeof(buf)) && is_usable_lan_ip(buf)) {
        snprintf(out, cap, "%s", buf);
        ok = 0;
      }
    }
  }
  close(fd);
  return ok;
}

static int try_ifaddrs_ip(char *out, size_t cap) {
  struct ifaddrs *iflist = NULL;
  if (getifaddrs(&iflist) != 0 || !iflist) return -1;
  char fallback[INET_ADDRSTRLEN] = "";
  int found = 0;
  for (struct ifaddrs *ifa = iflist; ifa; ifa = ifa->ifa_next) {
    if (!ifa->ifa_addr || ifa->ifa_addr->sa_family != AF_INET) continue;
    if (!(ifa->ifa_flags & IFF_UP) || (ifa->ifa_flags & IFF_LOOPBACK)) continue;
    const struct sockaddr_in *sin = (const struct sockaddr_in *)ifa->ifa_addr;
    char buf[INET_ADDRSTRLEN];
    if (!inet_ntop(AF_INET, &sin->sin_addr, buf, sizeof(buf))) continue;
    if (!is_usable_lan_ip(buf)) continue;
    if ((ifa->ifa_flags & IFF_RUNNING) && is_rfc1918_ip(buf)) {
      snprintf(out, cap, "%s", buf);
      found = 1;
      break;
    }
    if (!fallback[0]) snprintf(fallback, sizeof(fallback), "%s", buf);
  }
  freeifaddrs(iflist);
  if (found) return 0;
  if (fallback[0]) {
    snprintf(out, cap, "%s", fallback);
    return 0;
  }
  return -1;
}

void aircast_detect_lan_ip(char *out, size_t cap) {
  if (!out || cap == 0) return;
  out[0] = '\0';
  /* 1. UDP connect() consults the kernel routing table (sends zero packets) and picks the
   *    active default-route interface even after switching Wi-Fi / hotspot networks. */
  static const char *const probes[] = {
      "1.1.1.1",     "192.168.1.1", "192.168.0.1", "192.168.8.1",
      "192.168.100.1", "192.168.43.1", "172.20.10.1", "10.0.0.1"
  };
  for (size_t i = 0; i < sizeof(probes) / sizeof(probes[0]); i++) {
    if (try_probe_route_ip(probes[i], out, cap) == 0) return;
  }
  /* 2. Fallback: scan active non-loopback IPv4 interfaces directly (works with no default route). */
  (void)try_ifaddrs_ip(out, cap);
}

void aircast_list_lan_ips(char *out, size_t cap) {
  if (!out || cap == 0) return;
  out[0] = '\0';
  struct ifaddrs *iflist = NULL;
  if (getifaddrs(&iflist) != 0 || !iflist) return;
  size_t used = 0;
  for (struct ifaddrs *ifa = iflist; ifa; ifa = ifa->ifa_next) {
    if (!ifa->ifa_addr || ifa->ifa_addr->sa_family != AF_INET) continue;
    if (!(ifa->ifa_flags & IFF_UP) || (ifa->ifa_flags & IFF_LOOPBACK)) continue;
    const struct sockaddr_in *sin = (const struct sockaddr_in *)ifa->ifa_addr;
    char buf[INET_ADDRSTRLEN];
    if (!inet_ntop(AF_INET, &sin->sin_addr, buf, sizeof(buf))) continue;
    if (!is_usable_lan_ip(buf)) continue;
    if (strstr(out, buf) != NULL) continue;
    int n = snprintf(out + used, cap - used, "%s%s", used ? "," : "", buf);
    if (n <= 0 || (size_t)n >= cap - used) break;
    used += (size_t)n;
  }
  freeifaddrs(iflist);
}

int aircast_console_is_pro(void) {
  static int s_cached = -1;
  if (s_cached >= 0) return s_cached;
  int pro = 0;
  FILE *f = fopen(AIRCAST_PRO_CFG, "r");
  if (f) {
    char buf[16];
    if (fgets(buf, sizeof(buf), f) && buf[0] == '1') pro = 1;
    fclose(f);
  }
  s_cached = pro;
  return pro;
}

static uint32_t clamp_bitrate(uint32_t kbps) {
  if (kbps < AIRCAST_MIN_BITRATE_KBPS) return AIRCAST_MIN_BITRATE_KBPS;
  if (kbps > AIRCAST_MAX_BITRATE_KBPS) return AIRCAST_MAX_BITRATE_KBPS;
  return kbps;
}

uint32_t aircast_bitrate_load(void) {
  pthread_mutex_lock(&g_br_lock);
  if (!g_br_loaded) {
    g_br_loaded = 1;
    FILE *f = fopen(AIRCAST_BITRATE_CFG, "r");
    if (f) {
      char buf[32];
      if (fgets(buf, sizeof(buf), f)) {
        unsigned long v = strtoul(buf, NULL, 10);
        if (v >= AIRCAST_MIN_BITRATE_KBPS && v <= AIRCAST_MAX_BITRATE_KBPS) {
          g_br_current = (uint32_t)v;
        }
      }
      fclose(f);
    }
  }
  uint32_t cur = g_br_current;
  pthread_mutex_unlock(&g_br_lock);
  return cur;
}

int aircast_bitrate_request(uint32_t kbps) {
  if (kbps < AIRCAST_MIN_BITRATE_KBPS || kbps > AIRCAST_MAX_BITRATE_KBPS) return -1;
  uint32_t target = clamp_bitrate(kbps);
  mkdir(AIRCAST_DATA_DIR, 0755);
  FILE *f = fopen(AIRCAST_BITRATE_CFG ".tmp", "w");
  if (f) {
    fprintf(f, "%u\n", target);
    fclose(f);
    rename(AIRCAST_BITRATE_CFG ".tmp", AIRCAST_BITRATE_CFG);
  }
  pthread_mutex_lock(&g_br_lock);
  g_br_loaded = 1;
  if (target != g_br_current) {
    g_br_pending = target;
    g_br_has_pending = 1;
  }
  pthread_mutex_unlock(&g_br_lock);
  return 0;
}

uint32_t aircast_bitrate_current(void) {
  pthread_mutex_lock(&g_br_lock);
  uint32_t v = g_br_current;
  pthread_mutex_unlock(&g_br_lock);
  return v;
}

int aircast_bitrate_take_pending(uint32_t *out_kbps) {
  pthread_mutex_lock(&g_br_lock);
  int had = g_br_has_pending;
  if (had) {
    g_br_current = g_br_pending;
    g_br_has_pending = 0;
    if (out_kbps) *out_kbps = g_br_current;
  }
  pthread_mutex_unlock(&g_br_lock);
  return had;
}

static int quality_valid(uint32_t t) { return t == 720u || t == 1080u || t == 1440u || t == 2160u; }

static void write_small_cfg(const char *path, uint32_t v) {
  char tmp[160];
  snprintf(tmp, sizeof(tmp), "%s.tmp", path);
  mkdir(AIRCAST_DATA_DIR, 0755);
  FILE *f = fopen(tmp, "w");
  if (f) {
    fprintf(f, "%u\n", v);
    fclose(f);
    rename(tmp, path);
  }
}

/* Profile 20 (native 1080p60) requires PS4 Pro (Neo) hardware + 37.9 MiB direct Venc pool.
 * On Fat/Slim PS4s (24 MiB pool), attempting profile 20 fails and can poison the Avcap slot
 * until reboot, so Fat/Slim always stays on proven profile 19 (720p60) while still scaling
 * encoder bitrate up to 12/14/15 Mbps for the 1080p/2K/4K quality tiers. */
int aircast_quality_capture_height(uint32_t tier) {
  if (!aircast_console_is_pro()) return 720;
  return tier == 720u ? 720 : 1080;
}

uint32_t aircast_quality_bitrate(uint32_t tier) {
  switch (tier) {
    case 720u: return 6000u;
    case 1080u: return 9000u;
    case 1440u: return 12000u;
    case 2160u: return AIRCAST_MAX_BITRATE_KBPS;
    default: return 6000u;
  }
}

uint32_t aircast_quality_load(void) {
  pthread_mutex_lock(&g_q_lock);
  if (!g_q_loaded) {
    g_q_loaded = 1;
    /* One-time v01.11 migration: enforce proven 720p60 @ 6 Mbps default for rock-solid LAN & Cloud streaming. */
    int mfd = open("/data/ps4aircast/v0111_q720_default", O_RDONLY);
    if (mfd < 0) {
      mkdir(AIRCAST_DATA_DIR, 0755);
      int cfd = open("/data/ps4aircast/v0111_q720_default", O_WRONLY | O_CREAT | O_TRUNC, 0644);
      if (cfd >= 0) close(cfd);
      unlink(AIRCAST_QUALITY_TRY);
      g_q_current = AIRCAST_DEFAULT_QUALITY;
      write_small_cfg(AIRCAST_QUALITY_CFG, AIRCAST_DEFAULT_QUALITY);
      write_small_cfg(AIRCAST_BITRATE_CFG, AIRCAST_DEFAULT_BITRATE_KBPS);
    } else {
      close(mfd);
      FILE *f = fopen(AIRCAST_QUALITY_CFG, "r");
      if (f) {
        char buf[32];
        if (fgets(buf, sizeof(buf), f)) {
          unsigned long v = strtoul(buf, NULL, 10);
          if (quality_valid((uint32_t)v)) g_q_current = (uint32_t)v;
        }
        fclose(f);
      }
    }
    /* A leftover marker means the last >720p attempt never produced a frame. */
    int try_fd = open(AIRCAST_QUALITY_TRY, O_RDONLY);
    if (try_fd >= 0) {
      close(try_fd);
      unlink(AIRCAST_QUALITY_TRY);
      if (g_q_current != 720u) {
        g_q_current = 720u;
        g_q_fell_back = 1;
        write_small_cfg(AIRCAST_QUALITY_CFG, 720u);
        write_small_cfg(AIRCAST_BITRATE_CFG, aircast_quality_bitrate(720u));
      }
    }
  }
  uint32_t cur = g_q_current;
  pthread_mutex_unlock(&g_q_lock);
  return cur;
}

int aircast_quality_request(uint32_t tier) {
  if (!quality_valid(tier)) return -1;
  aircast_quality_load();
  write_small_cfg(AIRCAST_QUALITY_CFG, tier);
  pthread_mutex_lock(&g_q_lock);
  if (tier != g_q_current) {
    g_q_pending = tier;
    g_q_has_pending = 1;
    g_q_fell_back = 0;
  }
  pthread_mutex_unlock(&g_q_lock);
  /* Each tier carries its own bitrate; a later /capture/bitrate call may still fine-tune it. */
  return aircast_bitrate_request(aircast_quality_bitrate(tier));
}

uint32_t aircast_quality_current(void) {
  aircast_quality_load();
  pthread_mutex_lock(&g_q_lock);
  uint32_t v = g_q_current;
  pthread_mutex_unlock(&g_q_lock);
  return v;
}

int aircast_quality_take_pending(uint32_t *out_tier) {
  pthread_mutex_lock(&g_q_lock);
  int had = g_q_has_pending;
  if (had) {
    g_q_current = g_q_pending;
    g_q_has_pending = 0;
    if (out_tier) *out_tier = g_q_current;
  }
  pthread_mutex_unlock(&g_q_lock);
  return had;
}

void aircast_quality_mark_trying(void) {
  uint32_t cur = aircast_quality_current();
  if (cur == 720u) return;
  mkdir(AIRCAST_DATA_DIR, 0755);
  int fd = open(AIRCAST_QUALITY_TRY, O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (fd >= 0) close(fd);
}

void aircast_quality_mark_ok(void) { unlink(AIRCAST_QUALITY_TRY); }

void aircast_quality_open_failed(void) {
  pthread_mutex_lock(&g_q_lock);
  int high = (g_q_current != 720u);
  if (high) { g_q_current = 720u; g_q_fell_back = 1; }
  pthread_mutex_unlock(&g_q_lock);
  unlink(AIRCAST_QUALITY_TRY);
  if (high) {
    write_small_cfg(AIRCAST_QUALITY_CFG, 720u);
    write_small_cfg(AIRCAST_BITRATE_CFG, aircast_quality_bitrate(720u));
  }
}

int aircast_quality_fell_back(void) {
  pthread_mutex_lock(&g_q_lock);
  int v = g_q_fell_back;
  pthread_mutex_unlock(&g_q_lock);
  return v;
}

size_t aircast_build_vlc_m3u(const char *host_hdr, int port, char *out, size_t cap) {
  if (!out || cap == 0) return 0;
  char host_clean[128] = "";
  if (host_hdr && host_hdr[0]) {
    size_t i = 0;
    while (host_hdr[i] && host_hdr[i] != '\r' && host_hdr[i] != '\n' && i + 1 < sizeof(host_clean)) {
      host_clean[i] = host_hdr[i];
      i++;
    }
    host_clean[i] = '\0';
  }
  if (!host_clean[0]) {
    char ip[64];
    aircast_detect_lan_ip(ip, sizeof(ip));
    snprintf(host_clean, sizeof(host_clean), "%s:%d", ip[0] ? ip : "127.0.0.1", port > 0 ? port : 8580);
  }
  int n = snprintf(out, cap,
                   "#EXTM3U\n"
                   "#EXTINF:-1,PS4 AirCast Live (1080p60 + Audio)\n"
                   "http://%s/stream.ts\n",
                   host_clean);
  if (n < 0) { out[0] = '\0'; return 0; }
  return (size_t)n >= cap ? cap - 1u : (size_t)n;
}
