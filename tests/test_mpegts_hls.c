// Host integration test for aircast_mpegts.c: feeds real Annex-B H.264 + AAC frames,
// dumps /stream.ts and /live.m3u8 + /hls/*.ts via socketpair(), so ffprobe/ffmpeg can verify them.
#define _DEFAULT_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "daemon/aircast_mpegts.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static uint8_t *read_all(const char *path, size_t *out_len) {
  FILE *f = fopen(path, "rb");
  if (!f) return NULL;
  fseek(f, 0, SEEK_END);
  long sz = ftell(f);
  fseek(f, 0, SEEK_SET);
  uint8_t *buf = (uint8_t *)malloc((size_t)sz);
  *out_len = fread(buf, 1, (size_t)sz, f);
  fclose(f);
  return buf;
}

typedef struct {
  int fd;
  const char *out_path;
} reader_arg_t;

static void *read_http_body_to_file(void *arg) {
  reader_arg_t *ra = (reader_arg_t *)arg;
  FILE *out = fopen(ra->out_path, "wb");
  uint8_t buf[16384];
  int hdr_done = 0;
  char hdr[4096];
  size_t hlen = 0;
  ssize_t n;
  while ((n = recv(ra->fd, buf, sizeof(buf), 0)) > 0) {
    if (!hdr_done) {
      size_t prev_hlen = hlen;
      size_t take = (size_t)n;
      if (hlen + take >= sizeof(hdr)) take = sizeof(hdr) - 1 - hlen;
      memcpy(hdr + hlen, buf, take);
      hlen += take;
      hdr[hlen] = '\0';
      char *sep = strstr(hdr, "\r\n\r\n");
      if (sep) {
        hdr_done = 1;
        size_t hdr_bytes = (size_t)((sep + 4) - hdr);
        size_t skip_in_buf = hdr_bytes > prev_hlen ? (hdr_bytes - prev_hlen) : 0;
        if ((size_t)n > skip_in_buf) {
          fwrite(buf + skip_in_buf, 1, (size_t)n - skip_in_buf, out);
        }
      }
    } else {
      fwrite(buf, 1, (size_t)n, out);
    }
  }
  fclose(out);
  close(ra->fd);
  return NULL;
}

static void *serve_ts_thread(void *arg) {
  int fd = *(int *)arg;
  aircast_ts_serve_stream(fd, NULL);
  close(fd);
  return NULL;
}

static int dump_socket_resp(void (*fn)(int), const char *out_path) {
  int sp[2];
  if (socketpair(AF_UNIX, SOCK_STREAM, 0, sp) != 0) return -1;
  reader_arg_t ra = {.fd = sp[0], .out_path = out_path};
  pthread_t rt;
  pthread_create(&rt, NULL, read_http_body_to_file, &ra);
  fn(sp[1]);
  shutdown(sp[1], SHUT_WR);
  close(sp[1]);
  pthread_join(rt, NULL);
  return 0;
}

static uint64_t g_seg_seq = 0;
static void serve_seg_wrap(int fd) { aircast_hls_serve_segment(fd, g_seg_seq); }

int main(int argc, char **argv) {
  if (argc < 4) {
    fprintf(stderr, "Usage: %s <input.h264> <input.aac> <out_dir>\n", argv[0]);
    return 1;
  }
  size_t h264_len = 0, aac_len = 0;
  uint8_t *h264 = read_all(argv[1], &h264_len);
  uint8_t *aac = read_all(argv[2], &aac_len);
  if (!h264 || !aac) { fprintf(stderr, "Failed to read inputs\n"); return 1; }

  /* Split Annex-B H.264 into NAL units (both 3-byte and 4-byte start codes) */
  size_t nal_off[4096], nal_len[4096], nal_sc[4096];
  int nal_count = 0;
  for (size_t i = 0; i + 3 < h264_len && nal_count < 4096; ) {
    if (i + 4 < h264_len && h264[i] == 0 && h264[i+1] == 0 && h264[i+2] == 0 && h264[i+3] == 1) {
      if (nal_count > 0) nal_len[nal_count - 1] = i - nal_off[nal_count - 1];
      nal_off[nal_count] = i;
      nal_sc[nal_count++] = 4;
      i += 4;
    } else if (h264[i] == 0 && h264[i+1] == 0 && h264[i+2] == 1) {
      if (nal_count > 0) nal_len[nal_count - 1] = i - nal_off[nal_count - 1];
      nal_off[nal_count] = i;
      nal_sc[nal_count++] = 3;
      i += 3;
    } else {
      i++;
    }
  }
  if (nal_count > 0) nal_len[nal_count - 1] = h264_len - nal_off[nal_count - 1];

  const uint8_t *sps = NULL, *pps = NULL;
  size_t sps_len = 0, pps_len = 0;
  for (int i = 0; i < nal_count; i++) {
    uint8_t nt = h264[nal_off[i] + nal_sc[i]] & 0x1F;
    if (nt == 7 && !sps) { sps = h264 + nal_off[i] + nal_sc[i]; sps_len = nal_len[i] - nal_sc[i]; }
    if (nt == 8 && !pps) { pps = h264 + nal_off[i] + nal_sc[i]; pps_len = nal_len[i] - nal_sc[i]; }
  }
  if (!sps || !pps) { fprintf(stderr, "Missing SPS/PPS\n"); return 1; }

  aircast_ts_init(60);
  aircast_ts_set_sps_pps(sps, sps_len, pps, pps_len, 60);

  /* Start a live /stream.ts client thread */
  int sp[2];
  socketpair(AF_UNIX, SOCK_STREAM, 0, sp);
  char ts_path[512];
  snprintf(ts_path, sizeof(ts_path), "%s/live_stream.ts", argv[3]);
  reader_arg_t ra = {.fd = sp[0], .out_path = ts_path};
  pthread_t rt, st;
  pthread_create(&rt, NULL, read_http_body_to_file, &ra);
  pthread_create(&st, NULL, serve_ts_thread, &sp[1]);
  usleep(50000);

  /* Feed frames: first half silence fallback, second half real AAC audio! */
  size_t aac_off = 0;
  uint64_t frame_idx = 0;
  for (int i = 0; i < nal_count; i++) {
    uint8_t nt = h264[nal_off[i] + nal_sc[i]] & 0x1F;
    if (nt != 1 && nt != 5) continue;
    int is_key = (nt == 5);
    /* Second half: feed real AAC frames from input.aac */
    if (frame_idx >= 90 && aac_off + 7 < aac_len) {
      for (int k = 0; k < 2 && aac_off + 7 < aac_len; k++) {
        size_t flen = ((size_t)(aac[aac_off+3] & 0x03) << 11) |
                      ((size_t)aac[aac_off+4] << 3) |
                      ((size_t)(aac[aac_off+5] & 0xE0) >> 5);
        if (flen <= 7 || aac_off + flen > aac_len) break;
        aircast_ts_feed_audio_aac(aac + aac_off + 7, flen - 7);
        aac_off += flen;
      }
    }
    aircast_ts_feed_video(h264 + nal_off[i], nal_len[i], (uint32_t)(frame_idx * 1500u), is_key);
    frame_idx++;
    usleep(2000);
  }

  /* Dump HLS playlist and completed segments */
  int tc = 0, hls_ready = 0;
  uint64_t hls_seq = 0;
  aircast_ts_stats(&tc, &hls_ready, &hls_seq);
  printf("Fed %llu video frames, ts_clients=%d, hls_ready=%d, hls_next_seq=%llu\n",
         (unsigned long long)frame_idx, tc, hls_ready, (unsigned long long)hls_seq);

  char m3u8_path[512];
  snprintf(m3u8_path, sizeof(m3u8_path), "%s/live.m3u8", argv[3]);
  dump_socket_resp(aircast_hls_serve_playlist, m3u8_path);

  if (hls_seq > 0) {
    char seg_path[512];
    for (uint64_t s = 0; s < hls_seq; s++) {
      g_seg_seq = s;
      snprintf(seg_path, sizeof(seg_path), "%s/seg_%llu.ts", argv[3], (unsigned long long)s);
      dump_socket_resp(serve_seg_wrap, seg_path);
    }
  }

  aircast_ts_stop();
  pthread_join(st, NULL);
  pthread_join(rt, NULL);
  free(h264);
  free(aac);
  return 0;
}
