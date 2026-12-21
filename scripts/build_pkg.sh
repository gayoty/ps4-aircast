#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds PS4 AirCast:
#   1. ps4aircast-daemon.elf  (PS4 hardware VCE capture + MSE + MPEG-TS + Apple HLS + Audio + RTMP)
#   2. ps4aircast_audio_tap.prx (GoldHEN game audio tap + L1+R1+Touchpad in-game overlay)
#   3. eboot.bin              (PS4 1080p Arabic/English TV UI with live scannable QR code)
#   4. PS4AirCast-v01.15.pkg  (Single self-contained installable PS4 PKG validated via PkgTool.Core)
set -euo pipefail

ROOT="/home/antigravity/ps4-aircast"
PBS_SRC="/home/antigravity/.gemini/jetski/brain/v1/default/jetski_remote_agents_3p_devbox/c7b18e58-5c20-4d09-8919-1872d210e3c7/scratch/refs/pbs-payload"
OC_SRC="/home/antigravity/.gemini/jetski/brain/v1/default/jetski_remote_agents_3p_devbox/c7b18e58-5c20-4d09-8919-1872d210e3c7/scratch/refs/orbiscast"

export OO_PS4_TOOLCHAIN="/home/antigravity/ps4-sdk/OpenOrbis/OpenOrbis/PS4Toolchain"
export PS4_PAYLOAD_SDK="/home/antigravity/ps4-sdk/ps4-payload-sdk/ps4-payload-sdk"
export GOLDHEN_SDK="/home/antigravity/ps4-sdk/GoldHEN_Plugins_SDK"
export VO_AACENC_DIR="/home/antigravity/ps4-sdk/vo-aacenc"
export DOTNET_SYSTEM_GLOBALIZATION_INVARIANT=1

VERSION="01.15"
APP_VER="$VERSION"
TITLE_ID="ACST00001"
CONTENT_ID="IV0000-${TITLE_ID}_00-PS4AIRCAST000000"
OUT_DIR="$ROOT/build"
mkdir -p "$OUT_DIR"

TMP_STAGE=$(mktemp -d)
trap 'rm -rf "$TMP_STAGE"' EXIT

echo "=== [0/5] Staging PS4 capture core + PS4 AirCast modules ==="
cp -R "$PBS_SRC/payload" "$TMP_STAGE/payload"
cp -R "$PBS_SRC/tools" "$TMP_STAGE/tools"
printf '%s\n' "$VERSION" > "$TMP_STAGE/VERSION"

mkdir -p "$TMP_STAGE/payload/src/aircast"
cp "$ROOT"/src/daemon/*.h "$ROOT"/src/daemon/*.c "$TMP_STAGE/payload/src/aircast/"
cp "$ROOT"/src/launcher/aircast_plugins_ini.h "$TMP_STAGE/payload/src/aircast/"

echo "=== [1/5] Building ps4aircast_audio_tap.prx (Safe Universal System & App Audio Tap Plugin) ==="
TC="$OO_PS4_TOOLCHAIN"
GH="$GOLDHEN_SDK"
clang -D__FINAL__=1 --target=x86_64-pc-freebsd12-elf -fPIC -funwind-tables -O0 -Wall -Wextra \
  -D__USE_PRINTF__ -D_BSD_SOURCE=1 -D__BSD_VISIBLE=1 -D__PS4__=1 -DOO=1 -D__OPENORBIS__=1 \
  -isysroot "$TC" -isystem "$TC/include" -I"$GH/include" \
  -c "$ROOT/src/plugin/ps4aircast_audio_tap.c" -o "$TMP_STAGE/audio_tap.o"
ld.lld -m elf_x86_64 -pie -e _init --script "$TC/link.x" --eh-frame-hdr \
  -L"$TC/lib" -L"$GH" "$GH/build/crtprx.o" "$TMP_STAGE/audio_tap.o" \
  -lSceLibcInternal -lGoldHEN_Hook -lkernel -lSceSysmodule \
  -o "$TMP_STAGE/audio_tap.elf"
echo "--- Verifying safe PRX invariants (no Detour_DetourFunction32, self-exclude present) ---"
llvm-nm "$TMP_STAGE/audio_tap.elf" | grep -q "Detour_DetourFunction32" && { echo "ERROR: unsafe Detour_DetourFunction32 still linked!" >&2; exit 1; } || true
strings "$TMP_STAGE/audio_tap.elf" | grep -q "ACST00001" || { echo "ERROR: ACST00001 self-exclude missing in PRX!" >&2; exit 1; }
"$TC/bin/linux/create-fself" -in "$TMP_STAGE/audio_tap.elf" --out "$TMP_STAGE/audio_tap.oelf" \
  --lib "$OUT_DIR/ps4aircast_audio_tap.prx" --paid 0x3800000000000011

python3 - "$OUT_DIR/ps4aircast_audio_tap.prx" "$TMP_STAGE/payload/src/aircast/aircast_prx_embed.h" << 'PY'
import os, sys
data = open(sys.argv[1], "rb").read()
with open(sys.argv[2], "w", encoding="utf-8") as f:
    f.write("#pragma once\n")
    f.write("static const unsigned char AC_AUDIO_PRX_DATA[] = {\n")
    for i in range(0, len(data), 16):
        chunk = data[i:i+16]
        f.write("  " + ",".join(f"0x{b:02x}" for b in chunk) + ",\n")
    f.write("};\n")
PY
cp "$OC_SRC"/src/stream_target.h "$OC_SRC"/src/stream_target.c "$TMP_STAGE/payload/src/aircast/"
cp "$OC_SRC"/src/rtmp/*.h "$OC_SRC"/src/rtmp/*.c "$TMP_STAGE/payload/src/aircast/"

# Prepare web UI with PBS's proven H264Mux inlined
python3 - "$ROOT/web/index.html" \
          "$PBS_SRC/payload/web/h264-mux.js" \
          "$ROOT/web/overlay.html" \
          "$TMP_STAGE/payload/web/h264.html" \
          "$TMP_STAGE/ac_index.html" \
          "$TMP_STAGE/ac_overlay.html" \
          "$TMP_STAGE/payload/src/aircast/aircast_pages.h" << 'PY'
import sys
idx_in, mux_in, ov_in, pbs_html_out, idx_out, ov_out, pages_h = sys.argv[1:8]
mux = open(mux_in, "r", encoding="utf-8").read()
idx = open(idx_in, "r", encoding="utf-8").read().replace("/*PBS_MUX*/", mux)
ov = open(ov_in, "r", encoding="utf-8").read()
open(pbs_html_out, "w", encoding="utf-8").write(idx)
open(idx_out, "w", encoding="utf-8").write(idx)
open(ov_out, "w", encoding="utf-8").write(ov)
def esc(t):
    return t.replace("\\", "\\\\").replace('"', '\\"').replace("\r", "").replace("\n", "\\n").replace("?", r"\?")
open(pages_h, "w", encoding="utf-8").write(
    "#pragma once\n"
    'static const char AC_OVERLAY_HTML[] = "' + esc(ov) + '";\n'
)
PY

# Patch PBS core + RTMP bridge with PS4 AirCast features and hardware-verified PS4 fixes
python3 - "$TMP_STAGE/payload/src/common/http/server.h" \
          "$TMP_STAGE/payload/src/common/http/server.c" \
          "$TMP_STAGE/payload/build.sh" \
          "$TMP_STAGE/payload/src/platform/ps4/system/kernel_write.c" \
          "$TMP_STAGE/payload/src/platform/ps4/system/layout.c" \
          "$TMP_STAGE/payload/src/platform/ps4/capture/remote.h" \
          "$TMP_STAGE/payload/src/platform/ps4/capture/remote.c" \
          "$TMP_STAGE/payload/src/platform/ps4/main.c" \
          "$TMP_STAGE/payload/src/aircast/rtmp_bridge.c" \
          "$TMP_STAGE/payload/src/aircast/rtmp_client.c" \
          "$VERSION" \
          "$VO_AACENC_DIR" << 'PY'
import os, sys
(srv_h_p, srv_c_p, bld_p, kw_p, lay_p, rem_h_p, rem_c_p, main_p, rtmp_p, rtmp_cli_p, ver, vo_dir) = sys.argv[1:13]

# 1. Default port -> 8580 in server.h
sh = open(srv_h_p, "r", encoding="utf-8").read()
assert "#define PBS_HTTP_DEFAULT_PORT 7520" in sh
sh = sh.replace("#define PBS_HTTP_DEFAULT_PORT 7520", "#define PBS_HTTP_DEFAULT_PORT 8580", 1)
open(srv_h_p, "w", encoding="utf-8").write(sh)

# 2. Rebrand RTMP bridge paths & notifications to PS4 AirCast + Railway Cloud default + larger ring + infinite auto-reconnect
rb = open(rtmp_p, "r", encoding="utf-8").read()
assert "#define RTMP_RING_SLOTS 32" in rb
rb = rb.replace("#define RTMP_RING_SLOTS 32", "#define RTMP_RING_SLOTS 128", 1)
rb = rb.replace('"/data/orbiscast"', '"/data/ps4aircast"')
rb = rb.replace('"/data/orbiscast/rtmp.cfg"', '"/data/ps4aircast/rtmp.cfg"')
rb = rb.replace('"/data/orbiscast/streaming"', '"/data/ps4aircast/rtmp_streaming"')
rb = rb.replace('"/data/GoldHEN/orbiscast_streaming"', '"/data/ps4aircast/rtmp_state_only"')
rb = rb.replace("OrbisCast", "PS4 AirCast")
# Default to user's Railway RTMP ingest when no custom rtmp.cfg exists
rb_cfg_anchor = """  FILE *f = fopen(ORBISCAST_CFG, "r");
  if (!f) {
    return;
  }"""
assert rb_cfg_anchor in rb
rb = rb.replace(
    rb_cfg_anchor,
    """  FILE *f = fopen(ORBISCAST_CFG, "r");
  if (!f) {
    snprintf(bridge.saved_url, sizeof(bridge.saved_url), "rtmp://gondola.proxy.rlwy.net:29240/live/ps4");
    return;
  }""",
    1,
)
# Infinite bounded-backoff auto-reconnect (2s..10s) so Railway cloud stream always recovers after network blips
rb_loop_anchor = "  while (attempts <= RTMP_MAX_RECONNECTS) {"
assert rb_loop_anchor in rb
rb = rb.replace(rb_loop_anchor, "  while (1) {", 1)
rb_fail1 = """      if (stop || attempts >= RTMP_MAX_RECONNECTS) {
        break;
      }
      attempts++;
      pthread_mutex_lock(&bridge.lock);
      bridge.reconnects++;
      pthread_mutex_unlock(&bridge.lock);
      ps4_rtmp_bridge_notify("PS4 AirCast · Connection lost. Reconnecting…");
      if (sleep_interruptible_ms(2000 * attempts)) {
        break;
      }"""
assert rb_fail1 in rb
rb = rb.replace(
    rb_fail1,
    """      if (stop) {
        break;
      }
      attempts++;
      pthread_mutex_lock(&bridge.lock);
      bridge.reconnects++;
      pthread_mutex_unlock(&bridge.lock);
      if (attempts == 1) ps4_rtmp_bridge_notify("PS4 AirCast · Reconnecting to Cloud...");
      int wait_ms = attempts < 5 ? 2000 * attempts : 10000;
      if (sleep_interruptible_ms(wait_ms)) {
        break;
      }""",
    1,
)
rb_fail2 = """    attempts++;
    if (attempts > RTMP_MAX_RECONNECTS) {
      break;
    }
    pthread_mutex_lock(&bridge.lock);
    bridge.reconnects++;
    bridge.head = 0;
    bridge.tail = 0;
    bridge.count = 0;
    bridge.wait_keyframe = 1;
    pthread_mutex_unlock(&bridge.lock);
    ps4_rtmp_bridge_notify("PS4 AirCast · Connection lost. Reconnecting…");
    if (sleep_interruptible_ms(2000 * attempts)) {
      break;
    }"""
assert rb_fail2 in rb
rb = rb.replace(
    rb_fail2,
    """    attempts++;
    pthread_mutex_lock(&bridge.lock);
    bridge.reconnects++;
    bridge.head = 0;
    bridge.tail = 0;
    bridge.count = 0;
    bridge.wait_keyframe = 1;
    pthread_mutex_unlock(&bridge.lock);
    if (attempts == 1) ps4_rtmp_bridge_notify("PS4 AirCast · Cloud link dropped. Reconnecting...");
    int wait_ms2 = attempts < 5 ? 2000 * attempts : 10000;
    if (sleep_interruptible_ms(wait_ms2)) {
      break;
    }""",
    1,
)
# Reset attempts counter once a session streams healthy frames
rb_sent_anchor = "      if (is_audio) {\n        bridge.audio_sent++;\n      } else {\n        bridge.frames_sent++;\n      }"
assert rb_sent_anchor in rb
rb = rb.replace(
    rb_sent_anchor,
    "      if (is_audio) {\n        bridge.audio_sent++;\n      } else {\n        bridge.frames_sent++;\n        if (attempts > 0 && bridge.frames_sent > 30) attempts = 0;\n      }",
    1,
)
# Send AVC Sequence Header immediately right after connect (alongside AAC Sequence Header),
# flush any pre-connect stale frames, reset base PTS to 0, and gate AAC data until first IDR keyframe!
rb_conn_ok = """    pthread_mutex_lock(&bridge.lock);
    if (bridge.sps_len >= 4 && bridge.pps_len > 0) {
      memcpy(client.h264.sps, bridge.sps, bridge.sps_len);
      client.h264.sps_len = bridge.sps_len;
      memcpy(client.h264.pps, bridge.pps, bridge.pps_len);
      client.h264.pps_len = bridge.pps_len;
      client.h264.config_dirty = 1;
    }
    bridge.connected = 1;
    bridge.last_error = 0;
    bridge.wait_keyframe = 1;
    if (bridge.started_ms == 0) {
      bridge.started_ms = mono_ms();
    }
    pthread_mutex_unlock(&bridge.lock);"""
assert rb_conn_ok in rb
rb = rb.replace(
    rb_conn_ok,
    """    extern int ps4_rtmp_send_avc_seq_header(ps4_rtmp_t *ctx);
    extern void ps4_rtmp_set_diag_note(const char *msg);
    pthread_mutex_lock(&bridge.lock);
    if (bridge.sps_len >= 4 && bridge.pps_len > 0) {
      memcpy(client.h264.sps, bridge.sps, bridge.sps_len);
      client.h264.sps_len = bridge.sps_len;
      memcpy(client.h264.pps, bridge.pps, bridge.pps_len);
      client.h264.pps_len = bridge.pps_len;
      client.h264.config_dirty = 1;
    }
    pthread_mutex_unlock(&bridge.lock);
    if (ps4_rtmp_send_avc_seq_header(&client) != 0) {
      ps4_rtmp_set_diag_note("avc_hdr_err");
      ps4_rtmp_close(&client);
      attempts++;
      if (sleep_interruptible_ms(attempts < 5 ? 2000 * attempts : 10000)) break;
      continue;
    }
    pthread_mutex_lock(&bridge.lock);
    bridge.head = 0;
    bridge.tail = 0;
    bridge.count = 0;
    bridge.has_base_pts = 0;
    bridge.video_origin_ms = 0;
    bridge.connected = 1;
    bridge.last_error = 0;
    bridge.wait_keyframe = 1;
    if (bridge.started_ms == 0) {
      bridge.started_ms = mono_ms();
    }
    pthread_mutex_unlock(&bridge.lock);""",
    1,
)
rb_send_err = """        pthread_mutex_lock(&bridge.lock);
        bridge.last_error = -2;
        bridge.connected = 0;
        pthread_mutex_unlock(&bridge.lock);"""
assert rb_send_err in rb
rb = rb.replace(
    rb_send_err,
    """        ps4_rtmp_set_diag_note(is_audio ? "tx_aud_drop" : "tx_vid_drop");
        pthread_mutex_lock(&bridge.lock);
        bridge.last_error = -2;
        bridge.connected = 0;
        pthread_mutex_unlock(&bridge.lock);""",
    1,
)
rb_aac_gate = "  if (!bridge.active || bridge.stopping || !bridge.connected || bridge.audio_rate <= 0) {"
assert rb_aac_gate in rb
rb = rb.replace(
    rb_aac_gate,
    "  if (!bridge.active || bridge.stopping || !bridge.connected || bridge.wait_keyframe || bridge.audio_rate <= 0) {",
    1,
)
open(rtmp_p, "w", encoding="utf-8").write(rb)

# 2b. Upgrade rtmp_client.c: pure-POSIX UDP DNS (1.1.1.1/8.8.8.8/9.9.9.9 + getaddrinfo fallback),
#     multi-IP 8s connect, 450ms drain timeout, and live connect stage diagnostics (ps4_rtmp_last_diag).
rc_src = open(rtmp_cli_p, "r", encoding="utf-8").read()
assert ".tv_usec = 150000" in rc_src
rc_src = rc_src.replace(".tv_usec = 150000", ".tv_usec = 450000", 1)

rc_hs_anchor = """static int rtmp_handshake(int fd) {
  uint8_t c0c1[1 + 1536];
  uint8_t s0s1s2[1 + 1536 + 1536];
  memset(c0c1, 0, sizeof(c0c1));
  c0c1[0] = 0x03;
  for (size_t i = 9; i < sizeof(c0c1); i++) {
    c0c1[i] = (uint8_t)((i * 73 + 19) & 0xff);
  }
  if (send_all(fd, c0c1, sizeof(c0c1)) != 0) {
    return -1;
  }
  if (recv_all(fd, s0s1s2, sizeof(s0s1s2)) != 0) {
    return -1;
  }
  if (s0s1s2[0] != 0x03) {
    return -1;
  }
  if (send_all(fd, s0s1s2 + 1, 1536) != 0) {
    return -1;
  }
  return 0;
}

static int tcp_connect_host(const char *host, uint16_t port) {
  char port_str[16];
  snprintf(port_str, sizeof(port_str), "%u", (unsigned)port);
  struct addrinfo hints;
  struct addrinfo *res = NULL;
  memset(&hints, 0, sizeof(hints));
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_STREAM;
  if (getaddrinfo(host, port_str, &hints, &res) != 0 || !res) {
    return -1;
  }
  int fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
  if (fd < 0) {
    freeaddrinfo(res);
    return -1;
  }
  struct timeval tv = {.tv_sec = 5, .tv_usec = 0};
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
  int one = 1;
  setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
  if (connect(fd, res->ai_addr, res->ai_addrlen) != 0) {
    close(fd);
    freeaddrinfo(res);
    return -1;
  }
  freeaddrinfo(res);
  return fd;
}"""
assert rc_hs_anchor in rc_src

rc_hs_upgraded = """static char g_rtmp_diag[48] = "init";
static uint16_t g_dns_txid = 0x4143u;

static void ac_rtmp_set_diag(const char *msg) {
  if (!msg) return;
  size_t i = 0;
  for (; msg[i] && i + 1 < sizeof(g_rtmp_diag); i++) g_rtmp_diag[i] = msg[i];
  g_rtmp_diag[i] = '\\0';
}

void ps4_rtmp_last_diag(char *out, size_t cap) {
  if (!out || cap == 0) return;
  size_t i = 0;
  for (; g_rtmp_diag[i] && i + 1 < cap; i++) out[i] = g_rtmp_diag[i];
  out[i] = '\\0';
}

static size_t ac_dns_skip_name(const uint8_t *buf, size_t len, size_t pos) {
  int steps = 0;
  while (pos < len && steps++ < 64) {
    uint8_t b = buf[pos];
    if (b == 0) return pos + 1;
    if ((b & 0xc0u) == 0xc0u) return (pos + 2 <= len) ? pos + 2 : len + 1;
    if (b > 63u || pos + 1u + b > len) return len + 1;
    pos += 1u + b;
  }
  return len + 1;
}

static int ac_dns_query_server(const char *dns_ip, const char *host, uint32_t *ips, int max_ips) {
  uint8_t q[320];
  memset(q, 0, sizeof(q));
  uint16_t txid = ++g_dns_txid;
  q[0] = (uint8_t)(txid >> 8);
  q[1] = (uint8_t)(txid & 0xffu);
  q[2] = 0x01; /* RD = 1 */
  q[5] = 0x01; /* QDCOUNT = 1 */

  size_t pos = 12;
  const char *p = host;
  while (*p) {
    const char *dot = strchr(p, '.');
    size_t lab = dot ? (size_t)(dot - p) : strlen(p);
    if (lab == 0 || lab > 63u || pos + 1u + lab + 5u > sizeof(q)) return 0;
    q[pos++] = (uint8_t)lab;
    memcpy(q + pos, p, lab);
    pos += lab;
    if (!dot) break;
    p = dot + 1;
  }
  q[pos++] = 0x00;
  q[pos++] = 0x00; q[pos++] = 0x01; /* QTYPE = A */
  q[pos++] = 0x00; q[pos++] = 0x01; /* QCLASS = IN */

  int fd = socket(AF_INET, SOCK_DGRAM, 0);
  if (fd < 0) return 0;
  struct timeval tv = {.tv_sec = 1, .tv_usec = 800000};
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

  struct sockaddr_in dst;
  memset(&dst, 0, sizeof(dst));
  dst.sin_family = AF_INET;
  dst.sin_port = htons(53);
  if (inet_pton(AF_INET, dns_ip, &dst.sin_addr) != 1 ||
      connect(fd, (struct sockaddr *)&dst, sizeof(dst)) != 0) {
    close(fd);
    return 0;
  }

  int found = 0;
  for (int attempt = 0; attempt < 2 && found == 0; attempt++) {
    if (send(fd, q, pos, 0) != (ssize_t)pos) continue;
    uint8_t resp[512];
    ssize_t rn = recv(fd, resp, sizeof(resp), 0);
    if (rn < 12) continue;
    size_t rlen = (size_t)rn;
    if (resp[0] != q[0] || resp[1] != q[1]) continue;
    if ((resp[2] & 0x80u) == 0 || (resp[3] & 0x0fu) != 0) continue;
    uint16_t qd = (uint16_t)((resp[4] << 8) | resp[5]);
    uint16_t an = (uint16_t)((resp[6] << 8) | resp[7]);
    size_t off = 12;
    for (uint16_t i = 0; i < qd && off <= rlen; i++) {
      off = ac_dns_skip_name(resp, rlen, off);
      if (off + 4 <= rlen) off += 4;
      else off = rlen + 1;
    }
    for (uint16_t i = 0; i < an && off <= rlen && found < max_ips; i++) {
      off = ac_dns_skip_name(resp, rlen, off);
      if (off + 10 > rlen) break;
      uint16_t rtype = (uint16_t)((resp[off] << 8) | resp[off + 1]);
      uint16_t rclass = (uint16_t)((resp[off + 2] << 8) | resp[off + 3]);
      uint16_t rdlen = (uint16_t)((resp[off + 8] << 8) | resp[off + 9]);
      off += 10;
      if (off + rdlen > rlen) break;
      if (rtype == 1u && rclass == 1u && rdlen == 4u) {
        uint32_t ip4 = 0;
        memcpy(&ip4, resp + off, 4);
        if (ip4 != 0) ips[found++] = ip4;
      }
      off += rdlen;
    }
  }
  close(fd);
  return found;
}

static int ac_resolve_ipv4_multi(const char *host, uint16_t port, uint32_t *ips, int max_ips) {
  struct in_addr direct;
  if (inet_pton(AF_INET, host, &direct) == 1) {
    ips[0] = direct.s_addr;
    return 1;
  }
  static const char *const resolvers[] = {"1.1.1.1", "8.8.8.8", "9.9.9.9"};
  for (size_t i = 0; i < sizeof(resolvers) / sizeof(resolvers[0]); i++) {
    int n = ac_dns_query_server(resolvers[i], host, ips, max_ips);
    if (n > 0) return n;
  }
  char port_str[16];
  snprintf(port_str, sizeof(port_str), "%u", (unsigned)port);
  struct addrinfo hints;
  struct addrinfo *res = NULL;
  memset(&hints, 0, sizeof(hints));
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_STREAM;
  int found = 0;
  if (getaddrinfo(host, port_str, &hints, &res) == 0 && res) {
    for (struct addrinfo *it = res; it && found < max_ips; it = it->ai_next) {
      if (it->ai_family == AF_INET && it->ai_addr && it->ai_addrlen >= sizeof(struct sockaddr_in)) {
        const struct sockaddr_in *sin = (const struct sockaddr_in *)it->ai_addr;
        ips[found++] = sin->sin_addr.s_addr;
      }
    }
    freeaddrinfo(res);
  }
  return found;
}

static int rtmp_handshake(int fd) {
  uint8_t c0c1[1 + 1536];
  uint8_t s0s1s2[1 + 1536 + 1536];
  memset(c0c1, 0, sizeof(c0c1));
  c0c1[0] = 0x03;
  for (size_t i = 9; i < sizeof(c0c1); i++) {
    c0c1[i] = (uint8_t)((i * 73 + 19) & 0xff);
  }
  ac_rtmp_set_diag("hs_tx");
  if (send_all(fd, c0c1, sizeof(c0c1)) != 0) {
    char d[48]; snprintf(d, sizeof(d), "hs_tx:%d", errno); ac_rtmp_set_diag(d);
    return -1;
  }
  ac_rtmp_set_diag("hs_rx");
  if (recv_all(fd, s0s1s2, sizeof(s0s1s2)) != 0) {
    char d[48]; snprintf(d, sizeof(d), "hs_rx:%d", errno); ac_rtmp_set_diag(d);
    return -1;
  }
  if (s0s1s2[0] != 0x03) {
    char d[48]; snprintf(d, sizeof(d), "hs_s0:%u", (unsigned)s0s1s2[0]); ac_rtmp_set_diag(d);
    return -1;
  }
  if (send_all(fd, s0s1s2 + 1, 1536) != 0) {
    char d[48]; snprintf(d, sizeof(d), "hs_c2:%d", errno); ac_rtmp_set_diag(d);
    return -1;
  }
  return 0;
}

static int tcp_connect_host(const char *host, uint16_t port) {
  ac_rtmp_set_diag("dns...");
  uint32_t ips[4] = {0};
  int n_ips = ac_resolve_ipv4_multi(host, port, ips, 4);
  if (n_ips <= 0) {
    char d[48]; snprintf(d, sizeof(d), "dns_err:%d", errno); ac_rtmp_set_diag(d);
    return -1;
  }
  int last_err = 0;
  for (int i = 0; i < n_ips; i++) {
    ac_rtmp_set_diag("tcp...");
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) { last_err = errno; continue; }
    struct timeval tv = {.tv_sec = 8, .tv_usec = 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    struct sockaddr_in sin;
    memset(&sin, 0, sizeof(sin));
    sin.sin_family = AF_INET;
    sin.sin_port = htons(port);
    sin.sin_addr.s_addr = ips[i];
    if (connect(fd, (struct sockaddr *)&sin, sizeof(sin)) == 0) {
      return fd;
    }
    last_err = errno;
    close(fd);
  }
  char d[48]; snprintf(d, sizeof(d), "tcp_err:%d", last_err); ac_rtmp_set_diag(d);
  return -1;
}"""

rc_src = rc_src.replace(rc_hs_anchor, rc_hs_upgraded, 1)
assert "  ctx->connected = 1;\n  return 0;" in rc_src
rc_src = rc_src.replace(
    "  ctx->connected = 1;\n  return 0;",
    """  if (audio_rate > 0) {
    uint8_t aseq[4];
    size_t aseq_len = ps4_flv_build_aac_seq_header(audio_rate, audio_channels, aseq, sizeof(aseq));
    if (aseq_len > 0) {
      if (rtmp_send_chunked(ctx->fd, 5, 8, 1, 0, aseq, aseq_len) != 0) {
        ac_rtmp_set_diag("aac_hdr_err");
        ps4_rtmp_close(ctx);
        return -1;
      }
      ctx->audio_header_sent = 1;
    }
  }
  ac_rtmp_set_diag("ok");
  ctx->connected = 1;
  return 0;""",
    1,
)
assert "  if (rtmp_handshake(ctx->fd) != 0) {" in rc_src
rc_src = rc_src.replace(
    "  if (rtmp_handshake(ctx->fd) != 0) {\n    ps4_rtmp_close(ctx);\n    return -1;\n  }",
    '  if (rtmp_handshake(ctx->fd) != 0) {\n    ps4_rtmp_close(ctx);\n    return -1;\n  }\n  ac_rtmp_set_diag("pub...");',
    1,
)
rc_src = rc_src + """
void ps4_rtmp_set_diag_note(const char *msg) {
  ac_rtmp_set_diag(msg);
}

int ps4_rtmp_send_avc_seq_header(ps4_rtmp_t *ctx) {
  if (!ctx || !ctx->connected) return -1;
  if (ctx->h264.sps_len < 4 || ctx->h264.pps_len == 0) return 0;
  uint8_t seq[600];
  size_t seq_len = ps4_flv_build_avc_seq_header(&ctx->h264, seq, sizeof(seq));
  if (seq_len == 0) return 0;
  if (rtmp_send_chunked(ctx->fd, 6, 9, 1, 0, seq, seq_len) != 0) return -1;
  ctx->h264.config_dirty = 0;
  return 0;
}
"""
open(rtmp_cli_p, "w", encoding="utf-8").write(rc_src)

# 3. FW 9.00 verified SDK copyin fallback in kernel_write.c
kw = open(kw_p, "r", encoding="utf-8").read()
kw_anchor = """  if (find_copyin(&real, &seen, log)) {
    if (log)
      fprintf(log, "kwrite: copyin discovery failed near copyout=%p (%u prologues)\\n",
              (void *)KERNEL_ADDRESS_COPYOUT, seen);
    return -1;
  }"""
assert kw_anchor in kw
kw_fix = """  if (find_copyin(&real, &seen, log)) {
    unsigned char sdk_buf[0x100];
    int has_movsq = 0;
    if (seen == 0 && KERNEL_ADDRESS_COPYIN && kernel_copyout(KERNEL_ADDRESS_COPYIN, sdk_buf, sizeof sdk_buf) == 0) {
      for (size_t j = 0; j + sizeof rep_movsq <= sizeof sdk_buf; ++j) {
        if (!memcmp(sdk_buf + j, rep_movsq, sizeof rep_movsq)) { has_movsq = 1; break; }
      }
    }
    if (has_movsq) {
      if (log) fprintf(log, "kwrite: verified SDK copyin (+%lx)\\n", (long)(KERNEL_ADDRESS_COPYIN - KERNEL_ADDRESS_IMAGE_BASE));
      ready = 1;
      return 0;
    }
    if (log)
      fprintf(log, "kwrite: copyin discovery failed near copyout=%p (%u prologues)\\n",
              (void *)KERNEL_ADDRESS_COPYOUT, seen);
    return -1;
  }"""
kw = kw.replace(kw_anchor, kw_fix, 1)
open(kw_p, "w", encoding="utf-8").write(kw)

# 4. Harden PS4 runtime layout discovery in layout.c
lay = open(lay_p, "r", encoding="utf-8").read()
acmgr_anchor = '  if (!memcmp(stub,"\\xb0\\x01\\xc3",3)) return 3;\n'
assert acmgr_anchor in lay
lay = lay.replace(acmgr_anchor, acmgr_anchor + '  if (!memcmp(stub,"\\xb8\\x01\\x00\\x00\\x00\\xc3",6)) return 6;\n', 1)

allow_anchor = '_Static_assert(sizeof allow_mask == sizeof allow_pattern, "allow signature mask");\n'
assert allow_anchor in lay
allow_nop_def = """static const unsigned char allow_nop[] =
  "\\x83\\xf8\\x2a\\x77\\x1c\\x48\\xb8\\x36\\x10\\x00\\x00\\x7e\\x02\\x00\\x00"
  "\\x4c\\x0f\\xa3\\xe0\\x0f\\x83\\x02\\x02\\x00\\x00\\x85\\xdb\\x90\\x90\\x90\\x90\\x90\\x90"
  "\\x4c\\x8b\\xb5\\xb8\\xfe\\xff\\xff\\x49\\x8b\\x46\\x08\\x48\\x8b\\x78\\x40\\xe8\\x49\\xc4\\x04\\x00";
static const char allow_nop_mask[] =
  "xxx??xxxxxxxxxxxxxxxx????xxxxxxxxxxx????xxxxxxxxx????";
_Static_assert(sizeof allow_nop == sizeof allow_pattern, "allow NOP signature");
_Static_assert(sizeof allow_nop_mask == sizeof allow_nop, "allow NOP mask");
"""
lay = lay.replace(allow_anchor, allow_anchor + allow_nop_def, 1)
sig_anchor = '  {allow_pattern, allow_mask, sizeof allow_pattern-1, PBS_PS4_LAYOUT_GENERIC},\n'
assert sig_anchor in lay
lay = lay.replace(sig_anchor, sig_anchor + '  {allow_nop, allow_nop_mask, sizeof allow_nop-1, PBS_PS4_LAYOUT_GENERIC},\n', 1)
caps_anchor = "  out->worker_caps=PBS_PS4_WORKER_CAVE_LEGACY;\n"
assert caps_anchor in lay
lay = lay.replace(caps_anchor, "  out->worker_caps=PBS_PS4_WORKER_CAVE_EXEC | PBS_PS4_WORKER_MMAP;\n", 1)
open(lay_p, "w", encoding="utf-8").write(lay)

# 5. Add in-place Remote Play standby reacquire
rem_h = open(rem_h_p, "r", encoding="utf-8").read()
rem_h_anchor = "int pbs_ps4_remote_status(unsigned char *status);"
assert rem_h_anchor in rem_h
rem_h = rem_h.replace(rem_h_anchor, rem_h_anchor + "\nint pbs_ps4_remote_reacquire(void);", 1)
open(rem_h_p, "w", encoding="utf-8").write(rem_h)

rem_c = open(rem_c_p, "r", encoding="utf-8").read()
rem_c_anchor = "int pbs_ps4_remote_status(unsigned char *status) {"
assert rem_c_anchor in rem_c
rem_reacquire = """int pbs_ps4_remote_reacquire(void) {
  if (!remote_ready() || !fn_init) return -1;
  intptr_t fn_set = pbs_resolve_in(ctx.pid, "libSceAvcap.sprx", "sceVshAvcapSetStaticInfo");
  if (!fn_set) return -1;
  long init_rc = pbs_inject_call_fast(&ctx, fn_init, (uint64_t[6]){0});
  fprintf(report, "Standby reacquire Init -> %08lx\\n", (unsigned long)init_rc);
  if (init_rc == PBS_CALL_TIMEOUT) return -1;
  uint32_t flags = 3;
  if (pbs_inject_write_at(&ctx, ctx.scratch + PBS_PS4R_STATIC_OFF, &flags, sizeof flags)) return -1;
  long set_rc = pbs_inject_call_fast(
      &ctx, fn_set,
      (uint64_t[6]){0x15, (uint64_t)(ctx.scratch + PBS_PS4R_STATIC_OFF), sizeof flags, 0, 0, 0});
  fprintf(report, "Standby reacquire SetStaticInfo(3) -> %08lx\\n", (unsigned long)set_rc);
  if (set_rc == PBS_CALL_TIMEOUT || (int32_t)set_rc < 0) return -1;
  return 0;
}

"""
rem_c = rem_c.replace(rem_c_anchor, rem_reacquire + rem_c_anchor, 1)
open(rem_c_p, "w", encoding="utf-8").write(rem_c)

# 6. Wire MPEG-TS, Apple HLS, Always-On Audio, Bitrate Switcher, VLC M3U, AirCast Status, RTMP into server.c
srv = open(srv_c_p, "r", encoding="utf-8").read()
assert "#define KEYFRAME_INTERVAL_MS 2000u" in srv
srv = srv.replace("#define KEYFRAME_INTERVAL_MS 2000u", "#define KEYFRAME_INTERVAL_MS 1500u", 1)

inc_anchor = '#include "common/http/recording_storage.h"'
assert inc_anchor in srv
helpers = """
#include "aircast/aircast_mpegts.h"
#include "aircast/aircast_audio.h"
#include "aircast/aircast_status.h"
#include "aircast/aircast_plugin_mgr.h"
static volatile int ac_alt_listener = -1;
static volatile int ac_alt_port = 0;
static pthread_t ac_alt_thread;
static int ac_alt_valid = 0;
static uint64_t ac_ext_hits = 0;

#include "aircast/aircast_pages.h"
#include "aircast/stream_target.h"
#include "aircast/rtmp_bridge.h"
#include <fcntl.h>
#ifdef PBS_PS4
#include <ps4/kernel.h>
#endif

static int reply(int fd, const char *type, const void *data, size_t size);

static size_t ac_urldecode(const char *src, char *dst, size_t cap) {
  size_t di = 0;
  for (size_t si = 0; src[si] && di + 1 < cap; si++) {
    if (src[si] == '%' && src[si + 1] && src[si + 2]) {
      char hx[3] = {src[si + 1], src[si + 2], 0};
      dst[di++] = (char)strtol(hx, NULL, 16);
      si += 2;
    } else if (src[si] == '+') {
      dst[di++] = ' ';
    } else {
      dst[di++] = src[si];
    }
  }
  dst[di] = '\\0';
  return di;
}

static int ac_read_post_body(int fd, const char *request, size_t used,
                             char *out, size_t cap, size_t *out_len) {
  const char *headers_end = strstr(request, "\\r\\n\\r\\n");
  if (!headers_end || cap == 0) return -1;
  size_t content_len = 0;
  int has_len = 0;
  const char *line = strstr(request, "\\r\\n");
  while (line && line + 2 < headers_end) {
    line += 2;
    const char *end = strstr(line, "\\r\\n");
    if (!end || end > headers_end) return -1;
    if (!strncasecmp(line, "Content-Length:", 15)) {
      const char *v = line + 15;
      while (v < end && (*v == ' ' || *v == '\\t')) v++;
      size_t val = (size_t)strtoull(v, NULL, 10);
      if (val >= cap) return -1;
      content_len = val;
      has_len = 1;
    }
    line = end;
  }
  if (!has_len) { out[0] = '\\0'; if (out_len) *out_len = 0; return 1; }
  const char *body_start = headers_end + 4;
  size_t hdr_bytes = (size_t)(body_start - request);
  size_t have = used > hdr_bytes ? used - hdr_bytes : 0;
  if (have > content_len) have = content_len;
  if (have > 0) memcpy(out, body_start, have);
  while (have < content_len) {
    ssize_t got = recv(fd, out + have, content_len - have, 0);
    if (got <= 0) return -1;
    have += (size_t)got;
  }
  out[content_len] = '\\0';
  if (out_len) *out_len = content_len;
  return 0;
}

static void ac_reply_web(int fd, const char *disk_path, const char *ctype,
                         const char *fallback, size_t fallback_len) {
  FILE *f = fopen(disk_path, "rb");
  if (f) {
    if (fseek(f, 0, SEEK_END) == 0) {
      long sz = ftell(f);
      if (sz > 0 && sz <= 262144L && fseek(f, 0, SEEK_SET) == 0) {
        char *buf = malloc((size_t)sz);
        if (buf) {
          size_t got = fread(buf, 1, (size_t)sz, f);
          fclose(f);
          if (got == (size_t)sz) {
            reply(fd, ctype, buf, got);
            free(buf);
            return;
          }
          free(buf);
          reply(fd, ctype, fallback, fallback_len);
          return;
        }
      }
    }
    fclose(f);
  }
  reply(fd, ctype, fallback, fallback_len);
}
"""
srv = srv.replace(inc_anchor, inc_anchor + helpers, 1)

status_fn_anchor = "static void status(int fd) {"
assert status_fn_anchor in srv
status_helpers = """static void ac_request_keyframe_cb(void) {
  pthread_mutex_lock(&live.lock);
  live.key_request = 1;
  pthread_mutex_unlock(&live.lock);
}

static void ac_serve_status(int fd) {
  char lan_ip[64], all_ips[192];
  aircast_detect_lan_ip(lan_ip, sizeof(lan_ip));
  aircast_list_lan_ips(all_ips, sizeof(all_ips));
  int ts_clients = 0, hls_ready = 0;
  uint64_t hls_seq = 0;
  aircast_ts_stats(&ts_clients, &hls_ready, &hls_seq);
  int aud_live = 0;
  uint64_t aud_pkts = 0, aud_aac = 0;
  aircast_audio_stats(&aud_live, &aud_pkts, &aud_aac);
  int aud_plug = aircast_plugin_is_enabled();

  char rtmp_j[512];
  (void)ps4_rtmp_bridge_status_json(rtmp_j, sizeof(rtmp_j));
  int rtmp_active = strstr(rtmp_j, "\\"active\\":true") != NULL;
  int rtmp_conn = strstr(rtmp_j, "\\"connected\\":true") != NULL;
  int rtmp_cfg = strstr(rtmp_j, "\\"configured\\":true") != NULL;
  int standby = ps4_rtmp_bridge_is_standby();

  uint32_t fw_v = 0;
#ifdef PBS_PS4
  fw_v = kernel_get_fw_version();
#endif
  char fw_str[24];
  snprintf(fw_str, sizeof(fw_str), "%x.%02x",
           (unsigned)((fw_v >> 24) & 0xffu), (unsigned)((fw_v >> 16) & 0xffu));

  pthread_mutex_lock(&live.lock);
  double secs = (milliseconds() - live.started) / 1000.0;
  double live_kbps = secs > 0 ? (double)live.bytes * 8.0 / secs / 1000.0 : 0.0;
  int w = live.width, h = live.height, f = live.fps, port = live.port, clients = live.clients;
  int rec = (live.rec || live.rec_pending) ? 1 : 0;
  double rec_sec = live.fps > 0 ? (double)live.rec_frames / live.fps : 0.0;
  uint64_t uptime_s = (uint64_t)(secs > 0 ? secs : 0);
  uint64_t frames = live.seq;
  uint64_t ext_hits = ac_ext_hits;
  pthread_mutex_unlock(&live.lock);

  char plog[160] = "";
  {
    FILE *pf = fopen("/data/GoldHEN/ps4aircast_plugin.log", "r");
    if (pf) {
      char line[160];
      while (fgets(line, sizeof(line), pf)) {
        size_t o = 0;
        for (size_t i = 0; line[i] && o + 1 < sizeof(plog); i++) {
          unsigned char c = (unsigned char)line[i];
          if (c == '\\r' || c == '\\n') break;
          if (c == '"' || c == '\\\\') plog[o++] = ' ';
          else if (c >= 32 && c < 127) plog[o++] = (char)c;
        }
        if (o > 0) plog[o] = '\\0';
      }
      fclose(pf);
    }
  }

  extern void ps4_rtmp_last_diag(char *out, size_t cap);
  char rdiag[48] = "";
  ps4_rtmp_last_diag(rdiag, sizeof(rdiag));

  char body[1920];
  int n = snprintf(body, sizeof(body),
                   "{\\"aircast\\":true,\\"version\\":\\"" AIRCAST_VERSION "\\",\\"lan_ip\\":\\"%s\\","
                   "\\"port\\":%d,\\"alt_port\\":%d,\\"all_ips\\":\\"%s\\",\\"is_pro\\":%s,\\"fw\\":\\"%s\\",\\"width\\":%d,\\"height\\":%d,\\"fps\\":%d,"
                   "\\"target_kbps\\":%u,\\"quality\\":%u,\\"quality_fallback\\":%s,\\"live_kbps\\":%.1f,\\"clients\\":%d,\\"ts_clients\\":%d,"
                   "\\"hls_ready\\":%s,\\"hls_seq\\":%llu,\\"audio_live\\":%s,\\"audio_plugin_enabled\\":%s,\\"audio_packets\\":%llu,\\"plugin_log\\":\\"%s\\","
                   "\\"recording\\":%s,\\"recording_seconds\\":%.1f,\\"standby\\":%s,"
                   "\\"rtmp_active\\":%s,\\"rtmp_connected\\":%s,\\"rtmp_configured\\":%s,\\"rtmp_diag\\":\\"%s\\",\\"frames\\":%llu,\\"http_hits\\":%llu,\\"uptime_s\\":%llu}",
                   lan_ip, port, (int)ac_alt_port, all_ips, aircast_console_is_pro() ? "true" : "false", fw_str, w, h, f,
                   (unsigned)aircast_bitrate_current(), (unsigned)aircast_quality_current(),
                   aircast_quality_fell_back() ? "true" : "false", live_kbps, clients, ts_clients,
                   hls_ready ? "true" : "false", (unsigned long long)hls_seq,
                   aud_live ? "true" : "false", aud_plug ? "true" : "false", (unsigned long long)aud_pkts, plog,
                   rec ? "true" : "false", rec_sec, standby ? "true" : "false",
                   rtmp_active ? "true" : "false", rtmp_conn ? "true" : "false",
                   rtmp_cfg ? "true" : "false", rdiag, (unsigned long long)frames, (unsigned long long)ext_hits, (unsigned long long)uptime_s);
  if (n > 0 && (size_t)n < sizeof(body)) reply(fd, "application/json", body, (size_t)n);
}

"""
srv = srv.replace(status_fn_anchor, status_helpers + status_fn_anchor, 1)

# Discontinuity -> notify TS/HLS
disc_anchor = "void pbs_h264_discontinuity(void) {\n  pthread_mutex_lock(&live.lock);"
assert disc_anchor in srv
srv = srv.replace(disc_anchor, disc_anchor + "\n  aircast_ts_discontinuity();", 1)

# Publish -> feed MPEG-TS/HLS + RTMP
pub_anchor = "    } else { live.rec_frames++; live.rec_bytes += length; }\n  }\n  pthread_cond_broadcast(&live.changed);\n  pthread_mutex_unlock(&live.lock);"
assert pub_anchor in srv
srv = srv.replace(
    pub_anchor,
    "    } else { live.rec_frames++; live.rec_bytes += length; }\n"
    "  }\n"
    "  aircast_ts_feed_video((const uint8_t *)data, length, pts, frame->key);\n"
    "  ps4_rtmp_bridge_feed_video(data, length, pts, frame->key);\n"
    "  pthread_cond_broadcast(&live.changed);\n"
    "  pthread_mutex_unlock(&live.lock);",
    1,
)

# Stop -> stop TS/HLS, audio, RTMP
stop_anchor = "void pbs_h264_server_stop(void) {"
assert stop_anchor in srv
srv = srv.replace(stop_anchor, stop_anchor + "\n  aircast_ts_stop();\n  aircast_audio_stop();\n  ps4_rtmp_bridge_stop();", 1)

# Server start -> init TS/HLS & set SPS/PPS
start_anchor = "    memcpy(live.sps, sps, sps_len); live.sps_len = sps_len;\n    memcpy(live.pps, pps, pps_len); live.pps_len = pps_len;\n    live.generation++;"
assert start_anchor in srv
srv = srv.replace(start_anchor, start_anchor + "\n    aircast_ts_set_sps_pps(sps, sps_len, pps, pps_len, fps);", 1)

start_anchor2 = "  memcpy(live.sps, sps, sps_len); live.sps_len = sps_len;\n  memcpy(live.pps, pps, pps_len); live.pps_len = pps_len;"
assert start_anchor2 in srv
srv = srv.replace(start_anchor2, start_anchor2 + "\n  aircast_ts_init(fps);\n  aircast_ts_set_sps_pps(sps, sps_len, pps, pps_len, fps);", 1)

# Extract Host header alongside Range header for /vlc.m3u
range_anchor = '  char range[128]="";\n  for (const char *line=strstr(request,"\\r\\n");line && line[2];line=strstr(line+2,"\\r\\n")) {'
assert range_anchor in srv
srv = srv.replace(
    range_anchor,
    '  char range[128]="", host_hdr[128]="";\n'
    '  for (const char *line=strstr(request,"\\r\\n");line && line[2];line=strstr(line+2,"\\r\\n")) {\n'
    '    if (!strncasecmp(line+2,"Host:",5)) {\n'
    '      const char *s=line+7; while (*s==\' \' || *s==\'\\t\') s++;\n'
    '      const char *e=strstr(s,"\\r\\n"); if (e && (size_t)(e-s)<sizeof host_hdr) { memcpy(host_hdr,s,(size_t)(e-s)); host_hdr[e-s]=0; }\n'
    '    }'
    '    if (host_hdr[0] && strncmp(host_hdr, "127.0.0.1", 9) != 0 && strncmp(host_hdr, "localhost", 9) != 0) { pthread_mutex_lock(&live.lock); ac_ext_hits++; pthread_mutex_unlock(&live.lock); }',
    1,
)

# Media client cap: allow up to 12 concurrent media streams and include /stream.ts
mc_anchor = '  if (!strcmp(path, "/frames") || !strcmp(path, "/audio") || !strcmp(path, "/video.h264") ||\n      !strcmp(path, "/audio.wav") || rtp_port) {\n    pthread_mutex_lock(&live.lock);\n    media = live.media_clients < 8;'
assert mc_anchor in srv
srv = srv.replace(
    mc_anchor,
    '  if (!strcmp(path, "/frames") || !strcmp(path, "/audio") || !strcmp(path, "/video.h264") ||\n'
    '      !strcmp(path, "/audio.wav") || !strcmp(path, "/stream.ts") || rtp_port) {\n'
    '    pthread_mutex_lock(&live.lock);\n'
    '    media = live.media_clients < 12;',
    1,
)

# Relax /audio drop threshold from 4 packets (~21ms) to 32 packets (~170ms) for smooth Wi-Fi streaming
aud_drop_anchor = 'if (live.audio_seq - next >= 4) { next = live.audio_seq; continue; }'
assert aud_drop_anchor in srv
srv = srv.replace(aud_drop_anchor, 'if (live.audio_seq - next >= 32) { next = live.audio_seq; continue; }', 1)

# Root route -> serve updated disk HTML or embedded HTML
root_anchor = '  if (!strcmp(method, "GET") && !strcmp(path, "/")) reply(fd, "text/html; charset=utf-8", PBS_H264_HTML, sizeof PBS_H264_HTML - 1);'
assert root_anchor in srv
srv = srv.replace(
    root_anchor,
    '  if ((!strcmp(method, "GET") || !strcmp(method, "HEAD")) && (!strcmp(path, "/") || !strncmp(path, "/?", 2) || !strcmp(path, "/index.html"))) { if (!strcmp(method, "HEAD")) { const char h[]="HTTP/1.1 200 OK\\r\\nContent-Type: text/html; charset=utf-8\\r\\nConnection: close\\r\\n\\r\\n"; send_all(fd,h,sizeof h - 1); } else ac_reply_web(fd, "/data/ps4aircast/web/index.html", "text/html; charset=utf-8", PBS_H264_HTML, sizeof PBS_H264_HTML - 1); }',
    1,
)

# Add all AirCast routes after /status.json
route_anchor = '  else if (!strcmp(method, "GET") && !strcmp(path, "/status.json")) status(fd);'
assert route_anchor in srv
aircast_routes = route_anchor + """
  else if (!strcmp(method, "GET") && !strcmp(path, "/favicon.ico")) { const char nc[]="HTTP/1.1 204 No Content\\r\\nConnection: close\\r\\n\\r\\n"; send_all(fd, nc, sizeof nc - 1); }
  else if (!strcmp(method, "GET") && !strcmp(path, "/aircast/status")) ac_serve_status(fd);
  else if (!strcmp(method, "GET") && !strcmp(path, "/stream.ts")) aircast_ts_serve_stream(fd, ac_request_keyframe_cb);
  else if (!strcmp(method, "GET") && (!strcmp(path, "/live.m3u8") || !strncmp(path, "/live.m3u8?", 11))) aircast_hls_serve_playlist(fd);
  else if (!strcmp(method, "GET") && !strncmp(path, "/hls/", 5)) {
    unsigned long long seg_seq = 0;
    if (sscanf(path + 5, "%llu.ts", &seg_seq) == 1) aircast_hls_serve_segment(fd, (uint64_t)seg_seq);
    else reply(fd, "text/plain", "Bad segment", 11);
  }
  else if (!strcmp(method, "GET") && !strcmp(path, "/vlc.m3u")) {
    char m3u[512];
    size_t mn = aircast_build_vlc_m3u(host_hdr, live.port, m3u, sizeof(m3u));
    reply(fd, "audio/x-mpegurl", m3u, mn);
  }
  else if (!strcmp(method, "POST") && !strncmp(path, "/capture/bitrate?kbps=", 22)) {
    unsigned long kbps = strtoul(path + 22, NULL, 10);
    pthread_mutex_lock(&live.lock);
    int rec_busy = (live.rec || live.rec_pending);
    pthread_mutex_unlock(&live.lock);
    if (rec_busy) {
      reply(fd, "application/json", "{\\"ok\\":false,\\"error\\":\\"Stop recording first\\"}", 43);
    } else if (aircast_bitrate_request((uint32_t)kbps) == 0) {
      pthread_mutex_lock(&live.lock); live.restart_request = 1; pthread_mutex_unlock(&live.lock);
      char okb[64];
      int okn = snprintf(okb, sizeof(okb), "{\\"ok\\":true,\\"kbps\\":%lu}", kbps);
      reply(fd, "application/json", okb, (size_t)okn);
    } else {
      reply(fd, "application/json", "{\\"ok\\":false,\\"error\\":\\"Invalid bitrate\\"}", 38);
    }
  }
  else if (!strcmp(method, "POST") && !strncmp(path, "/capture/quality?q=", 19)) {
    unsigned long q = strtoul(path + 19, NULL, 10);
    pthread_mutex_lock(&live.lock);
    int rec_busy_q = (live.rec || live.rec_pending);
    pthread_mutex_unlock(&live.lock);
    if (rec_busy_q) {
      reply(fd, "application/json", "{\\"ok\\":false,\\"error\\":\\"Stop recording first\\"}", 43);
    } else if (aircast_quality_request((uint32_t)q) == 0) {
      pthread_mutex_lock(&live.lock); live.restart_request = 1; pthread_mutex_unlock(&live.lock);
      char okq[64];
      int oqn = snprintf(okq, sizeof(okq), "{\\"ok\\":true,\\"quality\\":%lu}", q);
      reply(fd, "application/json", okq, (size_t)oqn);
    } else {
      reply(fd, "application/json", "{\\"ok\\":false,\\"error\\":\\"Invalid quality\\"}", 38);
    }
  }
  else if (!strcmp(method, "POST") && !strcmp(path, "/audio/plugin/enable")) {
    int rc = aircast_plugin_enable();
    int en = aircast_plugin_is_enabled();
    if (rc == 0 && en) reply(fd, "application/json", "{\\"ok\\":true,\\"enabled\\":true}", 26);
    else reply(fd, "application/json", "{\\"ok\\":false,\\"enabled\\":false}", 28);
  }
  else if (!strcmp(method, "POST") && !strcmp(path, "/audio/plugin/disable")) {
    int rc = aircast_plugin_disable();
    int en = aircast_plugin_is_enabled();
    if (rc == 0 && !en) reply(fd, "application/json", "{\\"ok\\":true,\\"enabled\\":false}", 27);
    else reply(fd, "application/json", "{\\"ok\\":false,\\"enabled\\":true}", 27);
  }
  else if (!strcmp(method, "GET") && (!strcmp(path, "/overlay") || !strncmp(path, "/overlay?", 9))) {
    int afd = open("/data/GoldHEN/ps4aircast_overlay_alive", O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (afd >= 0) { ssize_t r = write(afd, "1", 1); (void)r; close(afd); (void)chmod("/data/GoldHEN/ps4aircast_overlay_alive", 0666); }
    ac_reply_web(fd, "/data/ps4aircast/web/overlay.html", "text/html; charset=utf-8", AC_OVERLAY_HTML, sizeof(AC_OVERLAY_HTML) - 1);
  }
  else if (!strcmp(method, "POST") && !strcmp(path, "/overlay/close")) {
    int tfd = open("/data/GoldHEN/ps4aircast_trigger_close", O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (tfd >= 0) { ssize_t r = write(tfd, "1", 1); (void)r; close(tfd); (void)chmod("/data/GoldHEN/ps4aircast_trigger_close", 0666); }
    reply(fd, "application/json", "{\\"ok\\":true}", 11);
  }
  else if (!strcmp(method, "GET") && !strcmp(path, "/rtmp/status")) {
    char j[512];
    size_t jn = ps4_rtmp_bridge_status_json(j, sizeof(j));
    reply(fd, "application/json", j, jn);
  }
  else if (!strcmp(method, "POST") && (!strcmp(path, "/rtmp/config") || !strncmp(path, "/rtmp/config?url=", 17))) {
    char decoded[512] = {0};
    if (!strncmp(path, "/rtmp/config?url=", 17)) ac_urldecode(path + 17, decoded, sizeof(decoded));
    else {
      char raw[512]; size_t rlen = 0;
      if (ac_read_post_body(fd, request, used, raw, sizeof(raw), &rlen) == 0 && rlen > 0) {
        while (rlen > 0 && (raw[rlen-1]=='\\r'||raw[rlen-1]=='\\n'||raw[rlen-1]==' ')) raw[--rlen]=0;
        if (!strncmp(raw, "url=", 4)) ac_urldecode(raw + 4, decoded, sizeof(decoded));
        else snprintf(decoded, sizeof(decoded), "%s", raw);
      }
    }
    int rc = decoded[0] ? ps4_rtmp_bridge_set_config(decoded) : -1;
    reply(fd, "application/json", rc == 0 ? "{\\"ok\\":true}" : "{\\"ok\\":false}", rc == 0 ? 11 : 12);
  }
  else if (!strcmp(method, "POST") && (!strcmp(path, "/rtmp/start") || !strncmp(path, "/rtmp/start?url=", 16))) {
    char decoded[512] = {0};
    if (!strncmp(path, "/rtmp/start?url=", 16)) ac_urldecode(path + 16, decoded, sizeof(decoded));
    else {
      char raw[512]; size_t rlen = 0;
      if (ac_read_post_body(fd, request, used, raw, sizeof(raw), &rlen) == 0 && rlen > 0) {
        while (rlen > 0 && (raw[rlen-1]=='\\r'||raw[rlen-1]=='\\n'||raw[rlen-1]==' ')) raw[--rlen]=0;
        if (!strncmp(raw, "url=", 4)) ac_urldecode(raw + 4, decoded, sizeof(decoded));
        else snprintf(decoded, sizeof(decoded), "%s", raw);
      }
    }
    int w = 1280, h = 720, f = 60;
    unsigned char sps[128], pps[128]; size_t sps_len = 0, pps_len = 0;
    pthread_mutex_lock(&live.lock);
    if (live.width > 0) w = live.width;
    if (live.height > 0) h = live.height;
    if (live.fps > 0) f = live.fps;
    if (live.sps_len > 0 && live.sps_len <= sizeof sps) { memcpy(sps, live.sps, live.sps_len); sps_len = live.sps_len; }
    if (live.pps_len > 0 && live.pps_len <= sizeof pps) { memcpy(pps, live.pps, live.pps_len); pps_len = live.pps_len; }
    live.key_request = 1;
    pthread_mutex_unlock(&live.lock);
    if (sps_len && pps_len) ps4_rtmp_bridge_set_sps_pps(sps, sps_len, pps, pps_len);
    unlink("/data/ps4aircast/cloud_off");
    int rc = ps4_rtmp_bridge_start(decoded[0] ? decoded : NULL, w, h, f, AIRCAST_AUDIO_RATE, AIRCAST_AUDIO_CHANNELS);
    reply(fd, "application/json", rc == 0 ? "{\\"ok\\":true}" : "{\\"ok\\":false}", rc == 0 ? 11 : 12);
  }
  else if (!strcmp(method, "POST") && !strcmp(path, "/rtmp/stop")) {
    int cfd = open("/data/ps4aircast/cloud_off", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (cfd >= 0) close(cfd);
    ps4_rtmp_bridge_stop();
    reply(fd, "application/json", "{\\"ok\\":true}", 11);
  }"""
srv = srv.replace(route_anchor, aircast_routes, 1)

# Remove /stop route so accidental HTTP stop never leaves SceRemotePlay crashed
stop_route = """  } else if (!strcmp(method, "POST") && !strcmp(path, "/stop")) {
    reply(fd, "application/json", "{}", 2);
    pbs_h264_server_stop();
"""
assert stop_route in srv
srv = srv.replace(stop_route, "", 1)

# Harden accept_thread: never die on Safari aborted handshakes (ECONNABORTED/ECONNRESET) or Wi-Fi changes (ENETDOWN/ENETRESET)!
# Also raise listen backlog to 32 and auto-rebind if listener fd becomes invalid after network switch.
listen_anchor = 'if (!bind(probe, (struct sockaddr *)&addr, sizeof addr) && !listen(probe, 8))'
assert listen_anchor in srv
srv = srv.replace(listen_anchor, 'if (!bind(probe, (struct sockaddr *)&addr, sizeof addr) && !listen(probe, 32))', 1)

acc_anchor = """  while (pbs_h264_server_running()) {
    int fd = accept(live.listener, NULL, NULL);
    if (fd < 0) { if (errno == EINTR) continue; break; }"""
assert acc_anchor in srv
acc_fixed = """  while (pbs_h264_server_running()) {
    int lfd = live.listener;
    int fd = lfd >= 0 ? accept(lfd, NULL, NULL) : -1;
    if (fd < 0) {
      int err = errno;
      if (!pbs_h264_server_running()) break;
      if (err == EINTR || err == ECONNABORTED || err == ECONNRESET ||
          err == EAGAIN || err == EWOULDBLOCK || err == EPROTO ||
          err == ENETDOWN || err == ENETRESET || err == EHOSTUNREACH) {
        usleep(10000);
        continue;
      }
      if (err == EMFILE || err == ENFILE || err == ENOBUFS || err == ENOMEM) {
        usleep(100000);
        continue;
      }
      /* Listener socket invalidated (e.g., network stack reset): re-bind on the same port! */
      pthread_mutex_lock(&live.lock);
      int cur_port = live.port;
      int old_lfd = live.listener;
      live.listener = -1;
      pthread_mutex_unlock(&live.lock);
      if (old_lfd >= 0) close(old_lfd);
      int rebound = -1;
      for (int tries = 0; tries < 20 && pbs_h264_server_running(); ++tries) {
        usleep(250000);
        int probe = socket(AF_INET, SOCK_STREAM, 0);
        if (probe < 0) continue;
        int yes = 1;
        setsockopt(probe, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);
        struct sockaddr_in addr = {.sin_family = AF_INET, .sin_port = htons(cur_port),
                                   .sin_addr.s_addr = htonl(INADDR_ANY)};
        if (!bind(probe, (struct sockaddr *)&addr, sizeof addr) && !listen(probe, 32)) {
          rebound = probe;
          break;
        }
        close(probe);
      }
      if (rebound >= 0) {
        pthread_mutex_lock(&live.lock);
        if (live.running) live.listener = rebound;
        else { close(rebound); rebound = -1; }
        pthread_mutex_unlock(&live.lock);
        if (rebound >= 0) continue;
      }
      /* Never leave a zombie daemon holding Avcap with no HTTP listener. */
      pthread_mutex_lock(&live.lock);
      live.running = 0;
      pthread_cond_broadcast(&live.changed);
      pthread_mutex_unlock(&live.lock);
      break;
    }"""
srv = srv.replace(acc_anchor, acc_fixed, 1)


# Add CORS header to reply() so any browser/viewer works cleanly
reply_anchor = 'Cache-Control: no-store\\r\\nConnection: close\\r\\n\\r\\n'
assert reply_anchor in srv
srv = srv.replace(reply_anchor, 'Access-Control-Allow-Origin: *\\r\\nCache-Control: no-store\\r\\nConnection: close\\r\\n\\r\\n', 1)

# Add secondary port 8080 listener thread (fallback for routers/profiles that filter 8580)
alt_wait_anchor = 'void pbs_h264_server_wait(void) {'
assert alt_wait_anchor in srv
alt_acceptor_code = """static void *ac_alt_accept_thread(void *arg) {
  (void)arg;
  while (pbs_h264_server_running()) {
    int lfd = ac_alt_listener;
    int fd = lfd >= 0 ? accept(lfd, NULL, NULL) : -1;
    if (fd < 0) {
      int err = errno;
      if (!pbs_h264_server_running()) break;
      if (err == EINTR || err == ECONNABORTED || err == ECONNRESET ||
          err == EAGAIN || err == EWOULDBLOCK || err == EPROTO ||
          err == ENETDOWN || err == ENETRESET || err == EHOSTUNREACH ||
          err == EMFILE || err == ENFILE || err == ENOBUFS || err == ENOMEM) {
        usleep(20000);
        continue;
      }
      int cur_port = ac_alt_port;
      int old_lfd = ac_alt_listener;
      ac_alt_listener = -1;
      if (old_lfd >= 0) close(old_lfd);
      int rebound = -1;
      for (int tries = 0; tries < 20 && pbs_h264_server_running(); ++tries) {
        usleep(250000);
        int probe = socket(AF_INET, SOCK_STREAM, 0);
        if (probe < 0) continue;
        int yes = 1;
        setsockopt(probe, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);
        struct sockaddr_in addr = {.sin_family = AF_INET, .sin_port = htons(cur_port),
                                   .sin_addr.s_addr = htonl(INADDR_ANY)};
        if (!bind(probe, (struct sockaddr *)&addr, sizeof addr) && !listen(probe, 32)) {
          rebound = probe;
          break;
        }
        close(probe);
      }
      if (rebound >= 0) { ac_alt_listener = rebound; continue; }
      break;
    }
    pthread_mutex_lock(&live.lock);
    int slot = -1;
    for (int i = 0; i < 16; ++i) if (!live.worker_active[i]) { slot = i; break; }
    int allowed = slot >= 0 && live.running;
    if (allowed) { live.clients++; live.worker_active[slot] = 1; live.worker_fd[slot] = fd; }
    pthread_mutex_unlock(&live.lock);
    if (!allowed) { close(fd); continue; }
    if (live.worker_valid[slot]) { pthread_join(live.workers[slot], NULL); live.worker_valid[slot] = 0; }
    client_arg_t *value = malloc(sizeof *value);
    if (value) *value = (client_arg_t){fd, slot};
    if (!value || pthread_create(&live.workers[slot], NULL, client_thread, value)) {
      free(value);
      pthread_mutex_lock(&live.lock);
      close(fd); live.worker_fd[slot] = -1;
      live.clients--; live.worker_active[slot] = 0;
      pthread_mutex_unlock(&live.lock);
    } else live.worker_valid[slot] = 1;
  }
  int lfd = ac_alt_listener;
  ac_alt_listener = -1;
  if (lfd >= 0) close(lfd);
  return NULL;
}
static void ac_alt_server_start(void) {
  if (ac_alt_valid) return;
  for (int candidate = 8080; candidate < 8090; ++candidate) {
    if (candidate == live.port) continue;
    int probe = socket(AF_INET, SOCK_STREAM, 0);
    if (probe < 0) break;
    int yes = 1;
    setsockopt(probe, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_port = htons(candidate),
                               .sin_addr.s_addr = htonl(INADDR_ANY)};
    if (!bind(probe, (struct sockaddr *)&addr, sizeof addr) && !listen(probe, 32)) {
      ac_alt_listener = probe;
      ac_alt_port = candidate;
      if (pthread_create(&ac_alt_thread, NULL, ac_alt_accept_thread, NULL) == 0) {
        ac_alt_valid = 1;
      } else {
        close(probe);
        ac_alt_listener = -1;
        ac_alt_port = 0;
      }
      return;
    }
    close(probe);
  }
}
void pbs_h264_server_wait(void) {
  if (ac_alt_valid) { pthread_join(ac_alt_thread, NULL); ac_alt_valid = 0; }"""
srv = srv.replace(alt_wait_anchor, alt_acceptor_code, 1)

alt_stop_anchor = 'void pbs_h264_server_stop(void) {'
assert alt_stop_anchor in srv
srv = srv.replace(alt_stop_anchor, alt_stop_anchor + '\n  if (ac_alt_listener >= 0) { int af = ac_alt_listener; ac_alt_listener = -1; shutdown(af, SHUT_RDWR); close(af); } ac_alt_port = 0;', 1)

alt_start_anchor = '  live.acceptor_valid = 1;'
assert alt_start_anchor in srv
srv = srv.replace(alt_start_anchor, '  live.acceptor_valid = 1;\n  ac_alt_server_start();', 1)

open(srv_c_p, "w", encoding="utf-8").write(srv)

# 7. Wire AirCast sources + vo-aacenc into payload/build.sh
bld = open(bld_p, "r", encoding="utf-8").read()
src_anchor = '"$root/src/common/http/server.c"'
assert src_anchor in bld
bld = bld.replace(
    src_anchor,
    src_anchor +
    ' "$root/src/aircast/aircast_mpegts.c"'
    ' "$root/src/aircast/aircast_audio.c"'
    ' "$root/src/aircast/aircast_status.c"'
    ' "$root/src/aircast/aircast_plugin_mgr.c"'
    ' "$root/src/aircast/stream_target.c"'
    ' "$root/src/aircast/amf0.c"'
    ' "$root/src/aircast/h264_flv.c"'
    ' "$root/src/aircast/rtmp_client.c"'
    ' "$root/src/aircast/rtmp_bridge.c"'
    f' "{vo_dir}/lib/libvo-aacenc.a"',
)
bld = bld.replace(
    'includes=(-I"$root/src" -I"$root/build/generated")',
    f'includes=(-I"$root/src" -I"$root/build/generated" -I"{vo_dir}/include" -DAIRCAST_HAS_VO_AACENC=1 -DAIRCAST_HAS_EMBEDDED_PRX=1 -DORBISCAST_PS4_NOTIFY=1 -DAIRCAST_VERSION=\\"{ver}\\" -DORBISCAST_VERSION=\\"{ver}\\")',
    1,
)
open(bld_p, "w", encoding="utf-8").write(bld)


# 7b. Patch platform/ps4/system/control.c:
#     - Retry pbs_inject_begin_preferred("SceRemotePlay") up to 5 times (handles Wi-Fi switch / fresh boot)
#     - Handle sceVshAvcapInit() already-initialized (-1 / 0x80a70001) gracefully when native RemotePlay is inactive!
ctrl_p = os.path.join(os.path.dirname(main_p), "system", "control.c")
ctrl = open(ctrl_p, "r", encoding="utf-8").read()

# Include <unistd.h> for usleep if not present
if "#include <unistd.h>" not in ctrl:
    ctrl = ctrl.replace("#include <string.h>", "#include <string.h>\n#include <unistd.h>", 1)

att_anchor = """  if (!reused) {
    if (pbs_inject_begin_preferred("SceRemotePlay", ctx, last_scratch)) {
      fprintf(log, "RemotePlay attach failed stage=%s errno=%d pid=%d\\n",
              ctx->call_stage ? ctx->call_stage : "find-process", ctx->call_errno,
              (int)ctx->pid);
      goto done;
    }
    control_ctx_owned = 1;
  }"""
assert att_anchor in ctrl
att_fixed = """  if (!reused) {
    int att_rc = -1;
    for (int att_try = 0; att_try < 6; ++att_try) {
      att_rc = pbs_inject_begin_preferred("SceRemotePlay", ctx, last_scratch);
      if (att_rc == 0) break;
      fprintf(log, "RemotePlay attach attempt %d/6 failed stage=%s errno=%d pid=%d\\n",
              att_try + 1, ctx->call_stage ? ctx->call_stage : "find-process",
              ctx->call_errno, (int)ctx->pid);
      fflush(log);
      if (att_try + 1 < 6) usleep(500000);
    }
    if (att_rc != 0) goto done;
    control_ctx_owned = 1;
  }"""
ctrl = ctrl.replace(att_anchor, att_fixed, 1)

init_rej_anchor = """    if ((int32_t)rc < 0) {
      /* Genuine Avcap reject (rax=rc), not a timeout. Attribute the failing
       * call so the report names it instead of a bare restore/result=-1.
       * A plain -1 (vs a 0x80a7xxxx code) most often means the client is
       * already initialized in this process (native RemotePlay or a prior
       * PBS attach): the !initialized guard above is PBS-process-local. */
      fprintf(log, "RemotePlay Init rejected rc=%08lx stage=%s errno=%d (already-init or bad arg)\\n",
              (unsigned long)rc, ctx->call_stage ? ctx->call_stage : "unavailable",
              ctx->call_errno);
      goto done;
    }"""
assert init_rej_anchor in ctrl
init_rej_fixed = """    if ((int32_t)rc == -1 || (uint32_t)rc == 0x80a70001u) {
      /* capture.c already confirmed native RemotePlay is NOT active.
       * A -1 / 0x80a70001 return means libSceAvcap is already initialized inside
       * SceRemotePlay (e.g., from a prior session or Wi-Fi restart): reuse it safely
       * without calling Term (remote_init_this_call stays 0). */
      fprintf(log, "RemotePlay Init already-initialized rc=%08lx; reusing existing Avcap client\\n",
              (unsigned long)rc);
      fflush(log);
      initialized = 1;
      remote_owner_pid = ctx->pid;
      remote_owner_epoch = current_epoch;
      remote_init_this_call = 0;
    } else if ((int32_t)rc < 0) {
      fprintf(log, "RemotePlay Init rejected rc=%08lx stage=%s errno=%d\\n",
              (unsigned long)rc, ctx->call_stage ? ctx->call_stage : "unavailable",
              ctx->call_errno);
      fflush(log);
      goto done;
    }"""
ctrl = ctrl.replace(init_rej_anchor, init_rej_fixed, 1)

# Only set initialized=1 / remote_init_this_call=1 on fresh success (else already set above)
init_ok_anchor = """    initialized = 1;
    remote_owner_pid = ctx->pid;
    remote_owner_epoch = current_epoch;
    remote_init_this_call = 1;"""
assert init_ok_anchor in ctrl
ctrl = ctrl.replace(init_ok_anchor, """    if (!initialized) {
      initialized = 1;
      remote_owner_pid = ctx->pid;
      remote_owner_epoch = current_epoch;
      remote_init_this_call = 1;
    }""", 1)

open(ctrl_p, "w", encoding="utf-8").write(ctrl)

# 8. Patch platform/ps4/main.c: boot tracer, crash handler, notifications, always-on audio tap, dynamic bitrate, standby recovery, clean shutdown
m = open(main_p, "r", encoding="utf-8").read()
m_inc = '#include <ps4/kernel.h>'
assert m_inc in m
m = m.replace(m_inc, m_inc + """
#include <fcntl.h>
#include <signal.h>
#include <ucontext.h>
#include "common/process/inject.h"
#include "platform/ps4/capture/remote.h"
#include "platform/ps4/system/credentials.h"
#include "aircast/aircast_audio.h"
#include "aircast/aircast_mpegts.h"
#include "aircast/aircast_status.h"
#include "aircast/aircast_plugin_mgr.h"
#include "aircast/rtmp_bridge.h"

static volatile sig_atomic_t ac_shutdown_requested = 0;

static void ac_boot_stage(const char *stage) {
  if (!stage) return;
  mkdir("/data/ps4aircast", 0777);
  (void)chmod("/data/ps4aircast", 0777);
  mkdir("/data/pbs", 0777);
  mkdir("/data/pbs/ps4", 0777);
  int fd = open("/data/pbs/ps4/boot.txt", O_WRONLY | O_CREAT | O_TRUNC, 0666);
  if (fd >= 0) {
    (void)write(fd, stage, strlen(stage));
    (void)write(fd, "\\n", 1);
    close(fd);
    (void)chmod("/data/pbs/ps4/boot.txt", 0666);
  }
}

static void ac_crash_handler(int sig, siginfo_t *info, void *context) {
  char line[] = "CRASH sig=00 rip=0000000000000000 address=0000000000000000\\n";
  const char digits[] = "0123456789abcdef";
  uint64_t rip = context ? ((ucontext_t *)context)->uc_mcontext.mc_rip : 0;
  uint64_t address = info ? (uintptr_t)info->si_addr : 0;
  line[10] = digits[(sig >> 4) & 15];
  line[11] = digits[sig & 15];
  for (int i = 0; i < 16; ++i) {
    line[17 + i] = digits[(rip >> ((15 - i) * 4)) & 15];
    line[42 + i] = digits[(address >> ((15 - i) * 4)) & 15];
  }
  pbs_problem_raw(line, (unsigned)(sizeof(line) - 1));
  int fd = open("/data/ps4aircast/boot.txt", O_WRONLY | O_CREAT | O_TRUNC, 0666);
  if (fd >= 0) {
    (void)write(fd, line, sizeof(line) - 1);
    close(fd);
  }
  struct sigaction dfl;
  memset(&dfl, 0, sizeof(dfl));
  dfl.sa_handler = SIG_DFL;
  sigemptyset(&dfl.sa_mask);
  sigaction(sig, &dfl, NULL);
  if (sig == SIGABRT) abort();
}

static uint64_t ac_last_real_aac_ms = 0;
static uint64_t ac_last_rtmp_aac_ms = 0;
static const uint8_t ac_aac_silence_raw[6] = {0x21, 0x10, 0x04, 0x60, 0x8c, 0x1c};

static uint64_t ac_mono_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (uint64_t)t.tv_sec * 1000ULL + (uint64_t)(t.tv_nsec / 1000000ULL);
}

static void ac_on_aac_raw(const uint8_t *aac, size_t len) {
  aircast_ts_feed_audio_aac(aac, len);
  if (ps4_rtmp_bridge_is_active()) {
    uint64_t now = ac_mono_ms();
    ac_last_real_aac_ms = now;
    ac_last_rtmp_aac_ms = now;
    ps4_rtmp_bridge_feed_aac(aac, len, 0);
  }
}

static void ac_rtmp_aac_silence_tick(void) {
  if (!ps4_rtmp_bridge_is_active()) return;
  uint64_t now = ac_mono_ms();
  if (now - ac_last_real_aac_ms >= 120ULL && now - ac_last_rtmp_aac_ms >= 21ULL) {
    ac_last_rtmp_aac_ms = now;
    ps4_rtmp_bridge_feed_aac(ac_aac_silence_raw, sizeof(ac_aac_silence_raw), 0);
  }
}

static void ac_handle_signal(int sig) { (void)sig; ac_shutdown_requested = 1; }
static void ac_install_signals(void) {
  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_handler = ac_handle_signal;
  sigemptyset(&sa.sa_mask);
  sigaction(SIGTERM, &sa, NULL);
  sigaction(SIGINT, &sa, NULL);
  sigaction(SIGHUP, &sa, NULL);

  struct sigaction ca;
  memset(&ca, 0, sizeof(ca));
  ca.sa_sigaction = ac_crash_handler;
  ca.sa_flags = SA_SIGINFO;
  sigemptyset(&ca.sa_mask);
  sigaction(SIGSEGV, &ca, NULL);
  sigaction(SIGBUS, &ca, NULL);
  sigaction(SIGILL, &ca, NULL);
  sigaction(SIGABRT, &ca, NULL);
}
static int ac_check_shutdown(FILE *log) {
  (void)log;
  return ac_shutdown_requested ? 1 : 0;
}
""", 1)

m_entry = '  mkdir(PBS_PS4_DATA_ROOT, 0777); mkdir(PBS_PS4_CAPTURE_DIR, 0777);'
assert m_entry in m
m = m.replace(m_entry, '  ac_boot_stage("01_main_enter");\n' + m_entry, 1)

m_start = '  fprintf(log, "PBS PS4 startup argc=%d argv=%p\\n", argc, (void *)argv);'
assert m_start in m
m = m.replace(m_start, m_start + '\n  ac_install_signals();\n  uint32_t ac_quality = aircast_quality_load();\n  int ac_q_ok_done = 1;\n  uint32_t ac_bitrate_kbps = aircast_bitrate_load();\n  int ac_intentional_reopen = 0;\n  int ac_1080_retried = 0;\n  int ac_plugin_auto = aircast_plugin_ensure_auto();\n  fprintf(log, "Root audio plugin ensure_auto -> %d (enabled=%d)\\n", ac_plugin_auto, aircast_plugin_is_enabled());\n  { char st[64]; snprintf(st, sizeof(st), "01_startup fw=%08x br=%u q=%u", kernel_get_fw_version(), (unsigned)ac_bitrate_kbps, (unsigned)ac_quality); ac_boot_stage(st); }', 1)

m_fw_fail = """  if (!firmware) {
    fprintf(log, "PS4 kernel layout unavailable or unsupported; no capture or kernel patches attempted\\n");"""
assert m_fw_fail in m
m = m.replace(
    m_fw_fail,
    """  if (!firmware) {
    { char st[64]; snprintf(st, sizeof(st), "02_layout_fail fw=%08x", kernel_get_fw_version()); ac_boot_stage(st); }
    ps4_rtmp_bridge_notify_startup_error(OC_START_ERR_LAYOUT, kernel_get_fw_version(), 0, 0, 0);
    fprintf(log, "PS4 kernel layout unavailable or unsupported; no capture or kernel patches attempted\\n");""",
    1,
)

m_var = "  unsigned retries = 0;"
assert m_var in m
m = m.replace(m_var, '  ac_boot_stage("02_layout_ok");\n  unsigned retries = 0;\n  int rp_standby = 0;\n  int startup_notified = 0;', 1)

m_begin_fail = """  if (pbs_ps4_capture_begin(log)) {
    pbs_problem_record(log, PBS_PROBLEM_FATAL, "ownership", 0, 0,"""
assert m_begin_fail in m
m = m.replace(
    m_begin_fail,
    """  if (pbs_ps4_capture_begin(log)) {
    ac_boot_stage("03_ownership_fail");
    ps4_rtmp_bridge_notify_startup_error(OC_START_ERR_OWNERSHIP, 0, 0, 0, 0);
    startup_notified = 1;
    pbs_problem_record(log, PBS_PROBLEM_FATAL, "ownership", 0, 0,""",
    1,
)

m_init_call = '  int rc = pbs_ps4_init();\n  fprintf(log, "Init -> %08x\\n", rc);'
assert m_init_call in m
m = m.replace(
    m_init_call,
    """  {
    int rp_wait = 0;
    for (int w = 0; w < 40 && pbs_find_pid("SceRemotePlay") <= 0; ++w) {
      if (w == 0) ac_boot_stage("03_wait_remoteplay");
      rp_wait = 1;
      usleep(250000);
    }
    if (rp_wait && pbs_find_pid("SceRemotePlay") > 0) usleep(500000);
  }
  int rc = -1;
  for (int itry = 0; itry < 6; ++itry) {
    { char st[64]; snprintf(st, sizeof(st), "04_init_try_%d", itry + 1); ac_boot_stage(st); }
    rc = pbs_ps4_init();
    fprintf(log, "Init attempt %d/6 -> %08x\\n", itry + 1, rc);
    fflush(log);
    if (rc >= 0) break;
    if (pbs_ps4_control_ownership_uncertain()) break;
    if (itry + 1 < 6) usleep(1500000);
  }""",
    1,
)

m_init_fail = """  if (rc < 0) {
    pbs_problem_record(log, PBS_PROBLEM_FATAL, "init", rc, 0, "Avcap Init failed before any Open");"""
assert m_init_fail in m
m = m.replace(
    m_init_fail,
    """  if (rc < 0) {
    { char st[64]; snprintf(st, sizeof(st), "04_init_fail rc=%08x", (unsigned)rc); ac_boot_stage(st); }
    ps4_rtmp_bridge_notify_startup_error(OC_START_ERR_INIT, 0, rc, 0, 0);
    startup_notified = 1;
    pbs_problem_record(log, PBS_PROBLEM_FATAL, "init", rc, 0, "Avcap Init failed before any Open");""",
    1,
)

m_init_ok = "  initialized = 1;"
assert m_init_ok in m
m = m.replace(m_init_ok, """  initialized = 1;
  ac_boot_stage("04_init_ok");
  {
    pbs_inject_t *wctx = pbs_ps4_control_ctx();
    if (wctx && wctx->worker && !wctx->attached) {
      int g_rc = pbs_ps4_control_gates_pending() ? pbs_ps4_control_restore_gates(log) : 0;
      int c_rc = pbs_ps4_cred_restore(log);
      fprintf(log, "Worker active; restored kernel gates rc=%d host ucred rc=%d\\n", g_rc, c_rc);
    }
  }""", 1)

# Runtime-selected quality tier: capture height comes from the persisted tier (default 1080p60)
q_h = """  int height = PBS_PS4_CAPTURE_HEIGHT;
  int width = height == 1080 ? 1920 : 1280;"""
assert q_h in m
m = m.replace(q_h, """  int height = aircast_quality_capture_height(aircast_quality_load());
  int width = height == 1080 ? 1920 : 1280;""", 1)

q_fail = '    fprintf(log, "OpenVideoEx failure quarantined; not reopening an unknown capture slot\\n");'
assert q_fail in m
m = m.replace(q_fail, '    if (height > 720) { fprintf(log, "1080p open failed; next start falls back to 720p\\n"); aircast_quality_open_failed(); }\n' + q_fail, 1)

q_ok = '      ++overall_packets; overall_bytes += rc;'
assert q_ok in m
m = m.replace(q_ok, q_ok + '\n      if (!ac_q_ok_done) { ac_q_ok_done = 1; aircast_quality_mark_ok(); }', 1)


# Extend initial OpenVideoEx 0x80a70008 busy retry window from 2016ms -> 5000ms (fresh GoldHEN boot)
assert "milliseconds() - open_began < 2016u" in m
m = m.replace("milliseconds() - open_began >= 2016u", "milliseconds() - open_began >= 5000u", 1)
m = m.replace("milliseconds() - open_began < 2016u", "milliseconds() - open_began < 5000u", 1)

# Raise ReadVideo stall timeout 3000ms -> 8000ms so game launches / HDR switches do not trigger false reopens
assert "milliseconds() - last_frame > 3000" in m
m = m.replace("milliseconds() - last_frame > 3000", "milliseconds() - last_frame > 8000", 1)
m = m.replace("ReadVideo stalled >3000ms", "ReadVideo stalled >8000ms", 1)
zf_anchor = '      if (milliseconds() - last_frame > 8000) {'
assert zf_anchor in m
m = m.replace(
    zf_anchor,
    """      if (count == 0 && (height > 720 || ac_bitrate_kbps > 6000u) && milliseconds() - began > 4000) {
        fprintf(log, "Zero frames in 4s at %dp/%u kbps; falling back to proven 720p60 6Mbps\\n",
                height, (unsigned)ac_bitrate_kbps);
        aircast_quality_open_failed();
        ac_quality = 720u;
        height = 720;
        width = 1280;
        ac_bitrate_kbps = 6000u;
        ac_intentional_reopen = 1;
        needs_restart = 1;
        break;
      }
      if (milliseconds() - last_frame > 8000) {""",
    1,
)

# Reset retries=0 after 60 healthy frames so transient switches never accumulate and kill the stream!
assert "++count; total += rc; last_frame = milliseconds();" in m
m = m.replace(
    "++count; total += rc; last_frame = milliseconds();",
    "++count; total += rc; last_frame = milliseconds();\n      if (count == 60 && retries > 0) retries = 0;",
    1,
)

# Raise max consecutive recovery attempts from 3 -> 8 (done after m_retry patch below)

# Use runtime-selected bitrate in OpenVideoEx request
req_anchor = """  if (pbs_ps4_make_video_request_at_rate(params, (unsigned)height, PBS_PS4_CAPTURE_USAGE,
                                 PBS_PS4_IMAGE_PASTE, PBS_PS4_CAPTURE_FPS)) {"""
assert req_anchor in m
m = m.replace(
    req_anchor,
    """  ac_boot_stage("05_open_try");
  ac_q_ok_done = (height <= 720);
  if (height > 720) aircast_quality_mark_trying();
  if (pbs_ps4_make_video_request_at_bitrate(params, (unsigned)height, PBS_PS4_CAPTURE_USAGE,
                                    PBS_PS4_IMAGE_PASTE, ac_bitrate_kbps)) {""",
    1,
)

# Remote Play standby handling on OpenVideoEx + bitrate fallback
m_open = """  if (rc < 0 || !handle) {
    /* libSceAvcap may reserve its capture-ID bitmap before the IPC open"""
assert m_open in m
m = m.replace(m_open, """  if (((uint32_t)rc == 0x80a70008u || (rp_standby && (uint32_t)rc == 0x80a7000au)) && !handle && server_ready && pbs_h264_server_running()) {
    if (!rp_standby) {
      fprintf(log, "Avcap busy (%08x); entering Remote Play standby\\n", (unsigned)rc);
      ps4_rtmp_bridge_set_standby(1);
      rp_standby = 1;
    }
    for (int w = 0; w < 10 && pbs_h264_server_running() && !ac_shutdown_requested; w++) {
      if (ac_check_shutdown(log)) break;
      usleep(200000);
    }
    if (pbs_h264_server_running() && !ac_shutdown_requested) goto capture_open;
    ps4_rtmp_bridge_set_standby(0);
    goto cleanup;
  }
  if ((rc < 0 || !handle) && !handle && height > 720 && !ac_1080_retried) {
    fprintf(log, "1080p OpenVideoEx failed (rc=%08x); falling back to 720p60 immediately\\n", (unsigned)rc);
    ac_boot_stage("05_open_1080_fallback_720");
    aircast_quality_open_failed();
    ac_quality = 720u;
    height = 720;
    width = 1280;
    ac_bitrate_kbps = aircast_quality_bitrate(720u);
    ac_1080_retried = 1;
    usleep(250000);
    goto capture_open;
  }
  if (rc < 0 || !handle) {
    { char st[64]; snprintf(st, sizeof(st), "05_open_fail rc=%08x", (unsigned)rc); ac_boot_stage(st); }
    if (!server_ready && !startup_notified) {
      ps4_rtmp_bridge_notify_startup_error(OC_START_ERR_OPEN, 0, rc, 0, 0);
      startup_notified = 1;
    }
    /* libSceAvcap may reserve its capture-ID bitmap before the IPC open""", 1)

m_start_ok = "  started = 1;"
assert m_start_ok in m
m = m.replace(m_start_ok, '  started = 1;\n  ac_boot_stage("07_start_ok");', 1)

# Enable live 48 kHz stereo game audio bridge instead of "none"
aud_anchor = '  pbs_audio_configure("none", 0, 0);'
assert aud_anchor in m
m = m.replace(
    aud_anchor,
    '  pbs_audio_configure("pcm_f32le", AIRCAST_AUDIO_CHANNELS, AIRCAST_AUDIO_RATE);\n'
    '  (void)aircast_audio_start(AIRCAST_AUDIO_UDP_PORT, pbs_audio_publish, ac_on_aac_raw);',
    1,
)

m_http_fail = """  if (pbs_h264_server_start_at_rate(port, width, height, PBS_PS4_CAPTURE_FPS, sps, sps_len, pps, pps_len)) {
    fprintf(log, "HTTP server failed on ports %d-%d errno=%d\\n","""
assert m_http_fail in m
m = m.replace(
    m_http_fail,
    """  if (pbs_h264_server_start_at_rate(port, width, height, PBS_PS4_CAPTURE_FPS, sps, sps_len, pps, pps_len)) {
    { char st[64]; snprintf(st, sizeof(st), "08_http_fail errno=%d", errno); ac_boot_stage(st); }
    if (!server_ready && !startup_notified) {
      ps4_rtmp_bridge_notify_startup_error(OC_START_ERR_HTTP, 0, 0, port, port + PBS_H264_PORT_SCAN - 1);
      startup_notified = 1;
    }
    fprintf(log, "HTTP server failed on ports %d-%d errno=%d\\n",""",
    1,
)

# Ready notification + auto-start Railway Cloud RTMP + clear standby
m_ready = "  server_ready = 1;"
assert m_ready in m
m = m.replace(m_ready, """  if (sps_len && pps_len) ps4_rtmp_bridge_set_sps_pps(sps, sps_len, pps, pps_len);
  if (!server_ready) {
    char ip[64], nmsg[220], bst[64];
    aircast_detect_lan_ip(ip, sizeof(ip));
    snprintf(bst, sizeof(bst), "08_http_ok port=%d ip=%s", pbs_h264_server_port(), ip[0] ? ip : "?");
    ac_boot_stage(bst);
    int cloud_off_fd = open("/data/ps4aircast/cloud_off", O_RDONLY);
    if (cloud_off_fd >= 0) {
      close(cloud_off_fd);
    } else if (!ps4_rtmp_bridge_is_active()) {
      int crc = ps4_rtmp_bridge_start(NULL, width, height, PBS_PS4_CAPTURE_FPS,
                                      AIRCAST_AUDIO_RATE, AIRCAST_AUDIO_CHANNELS);
      fprintf(log, "Auto-start Railway Cloud RTMP -> rc=%d\\n", crc);
    }
    snprintf(nmsg, sizeof(nmsg), "PS4 AirCast LIVE! https://ps4-aircast-production.up.railway.app");
    ps4_rtmp_bridge_notify(nmsg);
    if (ac_plugin_auto == 1) {
      ps4_rtmp_bridge_notify("PS4 AirCast: Universal audio plugin installed! Reboot once for full sound.");
    }
  }
  server_ready = 1;
  ac_intentional_reopen = 0;
  if (rp_standby) {
    fprintf(log, "Remote Play ended; Avcap resumed\\n");
    rp_standby = 0;
    retries = 0;
    ps4_rtmp_bridge_set_standby(0);
    int cloud_off_fd = open("/data/ps4aircast/cloud_off", O_RDONLY);
    if (cloud_off_fd >= 0) close(cloud_off_fd);
    else if (!ps4_rtmp_bridge_is_active()) {
      (void)ps4_rtmp_bridge_start(NULL, width, height, PBS_PS4_CAPTURE_FPS,
                                  AIRCAST_AUDIO_RATE, AIRCAST_AUDIO_CHANNELS);
    }
  }""", 1)

m_cleanup = """cleanup:
  fprintf(log, "total packets=%llu bytes=%llu reopen=%u\\n","""
assert m_cleanup in m
m = m.replace(
    m_cleanup,
    """cleanup:
  if (!server_ready && !startup_notified && status != 0) {
    ps4_rtmp_bridge_notify_startup_error(OC_START_ERR_GENERIC, 0, 0, 0, 0);
    startup_notified = 1;
  }
  fprintf(log, "total packets=%llu bytes=%llu reopen=%u\\n",""",
    1,
)

# Main loop: check shutdown + AAC silence keepalive + standby preemption + intentional bitrate reopen
m_loop = "  while (pbs_h264_server_running() && (!deadline || milliseconds() < deadline)) {"
assert m_loop in m
m = m.replace(m_loop, """  uint64_t next_sd_check = began + 500;
  while (pbs_h264_server_running() && !ac_shutdown_requested && (!deadline || milliseconds() < deadline)) {
    ac_rtmp_aac_silence_tick();
    if (milliseconds() >= next_sd_check) {
      if (ac_check_shutdown(log)) break;
      next_sd_check = milliseconds() + 500;
    }""", 1)

m_read = """    if (rc < 0) {
      fprintf(log, "Remote ReadVideo failed rc=%08x; ending capture before further target calls\\n","""
assert m_read in m
m = m.replace(m_read, """    if ((uint32_t)rc == 0x80a70008u) {
      fprintf(log, "Avcap preempted by Remote Play; entering standby\\n");
      ps4_rtmp_bridge_stop();
      ps4_rtmp_bridge_set_standby(1);
      rp_standby = 1;
      needs_restart = 1;
      break;
    }
""" + m_read, 1)

m_rst = """    if (pbs_h264_take_restart_request()) {
      fprintf(log, "Restart requested by HTTP client\\n");
      needs_restart = 1;
      break;
    }"""
assert m_rst in m
m = m.replace(m_rst, """    if (pbs_h264_take_restart_request()) {
      uint32_t new_br = 0, new_q = 0;
      if (aircast_quality_take_pending(&new_q)) {
        ac_quality = new_q;
        ac_1080_retried = 0;
        height = aircast_quality_capture_height(new_q);
        width = height == 1080 ? 1920 : 1280;
        ac_intentional_reopen = 1;
        fprintf(log, "Quality change requested -> tier %u (%dx%d)\\n", (unsigned)new_q, width, height);
      }
      if (aircast_bitrate_take_pending(&new_br)) {
        ac_bitrate_kbps = new_br;
        ac_intentional_reopen = 1;
        fprintf(log, "Bitrate change requested -> %u kbps\\n", (unsigned)ac_bitrate_kbps);
      } else {
        fprintf(log, "Restart requested by HTTP client\\n");
      }
      needs_restart = 1;
      break;
    }""", 1)

m_retry = """  if ((server_ready && !pbs_h264_server_running()) || retries >= 3 ||
      (deadline && milliseconds() >= deadline)) {"""
assert m_retry in m
m = m.replace(m_retry, """  if (ac_shutdown_requested) {
    status = 0;
    goto cleanup;
  }
  if (rp_standby) {
    pbs_h264_discontinuity();
    while (pbs_h264_server_running() && !ac_shutdown_requested && (!deadline || milliseconds() < deadline)) {
      if (ac_check_shutdown(log)) break;
      unsigned char native_rp = 1;
      if (pbs_ps4_remoteplay_status(&native_rp) >= 0 && native_rp == 0) {
        for (int w = 0; w < 5 && pbs_h264_server_running() && !ac_shutdown_requested; w++) usleep(200000);
        if (!pbs_h264_server_running() || ac_shutdown_requested) break;
        if (pbs_ps4_remote_reacquire() == 0) goto capture_open;
      }
      for (int w = 0; w < 5 && pbs_h264_server_running() && !ac_shutdown_requested; w++) usleep(200000);
    }
    ps4_rtmp_bridge_set_standby(0);
    goto cleanup;
  }
  if (ac_intentional_reopen) {
    retries = 0;
  }
""" + m_retry, 1)

assert "retries >= 3 ||" in m
m = m.replace("retries >= 3 ||", "retries >= 8 ||", 1)
m = m.replace("Avcap reopen attempt %u/3", "Avcap reopen attempt %u/8", 1)

# Do not kill the HTTP server on a transient Remote ReadVideo error: trigger a clean reopen instead!
read_kill = """      publish_failed = 1;
      break;
    }
#endif"""
assert read_kill in m
m = m.replace(read_kill, """      needs_restart = 1;
      break;
    }
#endif""", 1)

open(main_p, "w", encoding="utf-8").write(m)
print("All PS4 AirCast daemon patches applied cleanly!")
PY

echo "=== [2/5] Building ps4aircast-daemon.elf + flat .bin fallback ==="
bash "$TMP_STAGE/payload/build.sh" ps4 stream
cp "$TMP_STAGE/payload/build/ps4/pbs-remote-stream.elf" "$OUT_DIR/ps4aircast-daemon.elf"

echo "--- Verifying FW 5.05..14.04 kernel support & exported symbols ---"
llvm-objdump -d --disassemble-symbols=__kernel_init "$OUT_DIR/ps4aircast-daemon.elf" > "$TMP_STAGE/kinit.dis"
for fw in 0x13520000 0x14000000 0x14020000 0x14040000; do
  grep -qi "$fw" "$TMP_STAGE/kinit.dis" || { echo "ERROR: missing $fw in __kernel_init" >&2; exit 1; }
done
llvm-nm -u "$OUT_DIR/ps4aircast-daemon.elf" | grep -qw fscanf && { echo "ERROR: unexpected fscanf symbol!" >&2; exit 1; } || true
llvm-nm "$OUT_DIR/ps4aircast-daemon.elf" | grep -E "aircast_ts_serve_stream|aircast_hls_serve_playlist|aircast_audio_start|voGetAACEncAPI|ps4_rtmp_bridge_start"

echo "--- Building flat-binary ELF bootstrapper (ps4aircast-daemon.bin) for older GoldHEN BinLoader ---"
python3 - "$OUT_DIR/ps4aircast-daemon.elf" "$TMP_STAGE/daemon_elf_embed.h" << 'PY'
import sys
data = open(sys.argv[1], "rb").read()
with open(sys.argv[2], "w", encoding="utf-8") as f:
    f.write("static const unsigned char ps4aircast_daemon_elf[] = {\n")
    for i in range(0, len(data), 16):
        chunk = data[i:i+16]
        f.write("  " + ",".join(f"0x{b:02x}" for b in chunk) + ",\n")
    f.write("};\n")
PY
clang --target=x86_64-pc-freebsd12-elf -fPIC -ffreestanding -fno-builtin -nostdlib \
  -fno-stack-protector -mstackrealign -O2 -Wall -Wextra \
  -I"$TMP_STAGE" -c "$ROOT/src/bootstrap/bootstrap_bin.c" -o "$TMP_STAGE/bootstrap_bin.o"
ld.lld -m elf_x86_64 -T "$ROOT/src/bootstrap/bin_x86_64.x" \
  -o "$TMP_STAGE/bootstrap_bin.elf" "$TMP_STAGE/bootstrap_bin.o"
llvm-objcopy -O binary --only-section=.text "$TMP_STAGE/bootstrap_bin.elf" "$OUT_DIR/ps4aircast-daemon.bin"
python3 - "$OUT_DIR/ps4aircast-daemon.bin" "$OUT_DIR/ps4aircast-daemon.elf" << 'PY'
import sys
b = open(sys.argv[1], "rb").read()
e = open(sys.argv[2], "rb").read()
assert b[0] == 0x55, f"Expected _start prologue (0x55) at offset 0, got 0x{b[0]:02x}"
assert e in b, "Embedded ELF payload missing from ps4aircast-daemon.bin"
print(f"Verified ps4aircast-daemon.bin: {len(b)} bytes, _start at offset 0, embeds full {len(e)}-byte ELF")
PY

echo "=== [3/5] Generating Arabic UI header & building eboot.bin (PS4 TV Launcher) ==="
python3 "$ROOT/scripts/gen_arabic_strings.py" "$ROOT/src/launcher/aircast_strings_ar.h"
clang --target=x86_64-pc-freebsd12-elf -fPIC -funwind-tables -O2 -Wall -Wextra \
  -DAIRCAST_VERSION=\"$VERSION\" \
  -isysroot "$TC" -isystem "$TC/include" \
  -c "$ROOT/src/launcher/main.c" -o "$TMP_STAGE/launcher.o"
ld.lld -m elf_x86_64 -pie --script "$TC/link.x" --eh-frame-hdr \
  -L"$TC/lib" "$TMP_STAGE/launcher.o" "$TC/lib/crt1.o" \
  -lc -lm -lkernel -lSceNet -lSceImeDialog -lScePad -lSceUserService \
  -lSceSystemService -lSceSysmodule -lSceCommonDialog -lSceMsgDialog -lSceVideoOut \
  -o "$TMP_STAGE/launcher.elf"

STAGE="$TMP_STAGE/pkg_stage"
mkdir -p "$STAGE/sce_sys/about" "$STAGE/sce_module"
"$TC/bin/linux/create-fself" -in "$TMP_STAGE/launcher.elf" --out "$TMP_STAGE/launcher.oelf" \
  --eboot "$STAGE/eboot.bin" --paid 0x3800000000000011
cp "$STAGE/eboot.bin" "$OUT_DIR/eboot.bin"

echo "=== [4/5] Building param.sfo & packaging PS4AirCast-v${VERSION}.pkg ==="
PKGT="/home/antigravity/ps4-sdk/pkgtool-net10/PkgTool.Core"
"$PKGT" sfo_new "$STAGE/sce_sys/param.sfo"
"$PKGT" sfo_setentry "$STAGE/sce_sys/param.sfo" APP_TYPE --type Integer --maxsize 4 --value 1
"$PKGT" sfo_setentry "$STAGE/sce_sys/param.sfo" APP_VER --type Utf8 --maxsize 8 --value "$APP_VER"
"$PKGT" sfo_setentry "$STAGE/sce_sys/param.sfo" ATTRIBUTE --type Integer --maxsize 4 --value 0
"$PKGT" sfo_setentry "$STAGE/sce_sys/param.sfo" CATEGORY --type Utf8 --maxsize 4 --value gd
"$PKGT" sfo_setentry "$STAGE/sce_sys/param.sfo" CONTENT_ID --type Utf8 --maxsize 48 --value "$CONTENT_ID"
"$PKGT" sfo_setentry "$STAGE/sce_sys/param.sfo" DOWNLOAD_DATA_SIZE --type Integer --maxsize 4 --value 0
"$PKGT" sfo_setentry "$STAGE/sce_sys/param.sfo" SYSTEM_VER --type Integer --maxsize 4 --value 0
"$PKGT" sfo_setentry "$STAGE/sce_sys/param.sfo" TITLE --type Utf8 --maxsize 128 --value "PS4 AirCast"
"$PKGT" sfo_setentry "$STAGE/sce_sys/param.sfo" TITLE_ID --type Utf8 --maxsize 12 --value "$TITLE_ID"
"$PKGT" sfo_setentry "$STAGE/sce_sys/param.sfo" VERSION --type Utf8 --maxsize 8 --value "$APP_VER"

cp "$ROOT/assets/icon0.png" "$STAGE/sce_sys/icon0.png"
cp "$ROOT/assets/pic1.png" "$STAGE/sce_sys/pic1.png"
cp "$TC/src/modules/libc.prx" "$STAGE/sce_module/libc.prx"
cp "$TC/src/modules/libSceFios2.prx" "$STAGE/sce_module/libSceFios2.prx"
cp "$TC/samples/dialogs/sce_sys/about/right.sprx" "$STAGE/sce_sys/about/right.sprx"
cp "$ROOT/assets/font_reg.ttf" "$STAGE/font_reg.ttf"
cp "$ROOT/assets/font_bold.ttf" "$STAGE/font_bold.ttf"
cp "$TMP_STAGE/ac_index.html" "$STAGE/ac_index.html"
cp "$TMP_STAGE/ac_overlay.html" "$STAGE/ac_overlay.html"
cp "$OUT_DIR/ps4aircast-daemon.elf" "$STAGE/ps4aircast-daemon.elf"
cp "$OUT_DIR/ps4aircast-daemon.bin" "$STAGE/ps4aircast-daemon.bin"
cp "$OUT_DIR/ps4aircast_audio_tap.prx" "$STAGE/ps4aircast_audio_tap.prx"

"$TC/bin/linux/create-gp4" -out "$STAGE/pkg.gp4" --content-id="$CONTENT_ID" \
  --files "eboot.bin sce_sys/param.sfo sce_sys/icon0.png sce_sys/pic1.png sce_sys/about/right.sprx sce_module/libc.prx sce_module/libSceFios2.prx ps4aircast-daemon.elf ps4aircast-daemon.bin ps4aircast_audio_tap.prx font_reg.ttf font_bold.ttf ac_index.html ac_overlay.html"

(cd "$STAGE" && "$PKGT" pkg_build "$STAGE/pkg.gp4" "$OUT_DIR")
mv "$OUT_DIR/${CONTENT_ID}.pkg" "$OUT_DIR/PS4AirCast-v${VERSION}.pkg"

echo "=== [5/5] Validating final PS4 PKG with PkgTool.Core ==="
"$PKGT" pkg_validate "$OUT_DIR/PS4AirCast-v${VERSION}.pkg"
"$PKGT" pkg_listentries "$OUT_DIR/PS4AirCast-v${VERSION}.pkg" | head -n 40
sha256sum "$OUT_DIR/PS4AirCast-v${VERSION}.pkg" > "$OUT_DIR/SHA256SUMS.txt"
ls -lh "$OUT_DIR/PS4AirCast-v${VERSION}.pkg" "$OUT_DIR/ps4aircast-daemon.elf" "$OUT_DIR/ps4aircast-daemon.bin" "$OUT_DIR/ps4aircast_audio_tap.prx" "$OUT_DIR/eboot.bin"
cat "$OUT_DIR/SHA256SUMS.txt"
