// SPDX-License-Identifier: GPL-3.0-or-later
#define _POSIX_C_SOURCE 200809L

#include "aircast_audio.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdint.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#ifdef AIRCAST_HAS_VO_AACENC
#include <cmnMemory.h>
#include <voAAC.h>
#endif

#define AAC_FRAME_SAMPLES 1024u
#define AAC_FRAME_BYTES (AAC_FRAME_SAMPLES * AIRCAST_AUDIO_CHANNELS * 2u)

static struct {
  int fd;
  int running;
  pthread_t thread;
  pthread_mutex_t lock;
  aircast_pcm_f32_cb pcm_cb;
  aircast_aac_raw_cb aac_cb;
  uint8_t pcm_accum[AAC_FRAME_BYTES];
  size_t accum_len;
  uint64_t packets_rx;
  uint64_t aac_frames;
  uint64_t total_samples;
  uint64_t last_rx_ms;
#ifdef AIRCAST_HAS_VO_AACENC
  VO_AUDIO_CODECAPI api;
  VO_HANDLE handle;
  int enc_ready;
#endif
} g_aud = {
    .fd = -1,
    .lock = PTHREAD_MUTEX_INITIALIZER,
};

static uint64_t aud_mono_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (uint64_t)t.tv_sec * 1000ULL + (uint64_t)(t.tv_nsec / 1000000ULL);
}

static void write_plugin_state(int on) {
  if (on) {
    mkdir("/data/GoldHEN", 0755);
    int fd = open(AIRCAST_PLUGIN_STATE_PATH, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd >= 0) {
      ssize_t r = write(fd, "1\n", 2);
      (void)r;
      close(fd);
      (void)chmod(AIRCAST_PLUGIN_STATE_PATH, 0666);
    }
  } else {
    unlink(AIRCAST_PLUGIN_STATE_PATH);
  }
}

static void enc_ensure_locked(void) {
#ifdef AIRCAST_HAS_VO_AACENC
  if (g_aud.enc_ready) return;
  VO_MEM_OPERATOR memop;
  VO_CODEC_INIT_USERDATA ud;
  memset(&g_aud.api, 0, sizeof(g_aud.api));
  memset(&memop, 0, sizeof(memop));
  memset(&ud, 0, sizeof(ud));

  voGetAACEncAPI(&g_aud.api);
  memop.Alloc = cmnMemAlloc;
  memop.Copy = cmnMemCopy;
  memop.Free = cmnMemFree;
  memop.Set = cmnMemSet;
  memop.Check = cmnMemCheck;
  ud.memflag = VO_IMF_USERMEMOPERATOR;
  ud.memData = &memop;

  if (g_aud.api.Init(&g_aud.handle, VO_AUDIO_CodingAAC, &ud) != VO_ERR_NONE) {
    return;
  }
  AACENC_PARAM params;
  memset(&params, 0, sizeof(params));
  params.sampleRate = AIRCAST_AUDIO_RATE;
  params.bitRate = 128000;
  params.nChannels = AIRCAST_AUDIO_CHANNELS;
  params.adtsUsed = 0; /* Raw AAC; TS/HLS adds ADTS, RTMP uses raw */
  g_aud.api.SetParam(g_aud.handle, VO_PID_AAC_ENCPARAM, &params);
  g_aud.enc_ready = 1;
#endif
}

static void process_s16le_packet(const uint8_t *pcm, size_t len) {
  if (!pcm || len < 4u) return;
  size_t aligned = len & ~3u; /* 4 bytes per stereo s16 frame */
  size_t frames = aligned / 4u;

  /* 1. Publish converted float32 stereo 48 kHz PCM to browser Web Audio (/audio & /audio.wav) */
  if (g_aud.pcm_cb) {
    float f32[2048]; /* up to 1024 stereo frames = 4096 s16 bytes */
    const int16_t *src = (const int16_t *)pcm;
    size_t samples = aligned / 2u;
    size_t pos = 0;
    while (pos < samples) {
      size_t n = samples - pos;
      if (n > 2048u) n = 2048u;
      for (size_t i = 0; i < n; i++) {
        f32[i] = (float)src[pos + i] * (1.0f / 32768.0f);
      }
      uint32_t pts = (uint32_t)((g_aud.total_samples * 90000ULL) / AIRCAST_AUDIO_RATE);
      (void)g_aud.pcm_cb(f32, n * sizeof(float), pts);
      g_aud.total_samples += n / AIRCAST_AUDIO_CHANNELS;
      pos += n;
    }
  } else {
    g_aud.total_samples += frames;
  }

  /* 2. Accumulate 1024 stereo samples & encode 128 kbps AAC-LC for MPEG-TS, HLS, and RTMP */
  pthread_mutex_lock(&g_aud.lock);
  g_aud.packets_rx++;
  g_aud.last_rx_ms = aud_mono_ms();
  enc_ensure_locked();

  size_t off = 0;
  while (off < aligned) {
    size_t take = AAC_FRAME_BYTES - g_aud.accum_len;
    if (take > aligned - off) take = aligned - off;
    memcpy(g_aud.pcm_accum + g_aud.accum_len, pcm + off, take);
    g_aud.accum_len += take;
    off += take;
    if (g_aud.accum_len == AAC_FRAME_BYTES) {
      g_aud.accum_len = 0;
#ifdef AIRCAST_HAS_VO_AACENC
      if (g_aud.enc_ready) {
        uint8_t aac_out[2048];
        VO_CODECBUFFER in_buf = {.Buffer = g_aud.pcm_accum, .Length = AAC_FRAME_BYTES, .Time = 0};
        VO_CODECBUFFER out_buf = {.Buffer = aac_out, .Length = sizeof(aac_out), .Time = 0};
        VO_AUDIO_OUTPUTINFO out_info;
        memset(&out_info, 0, sizeof(out_info));
        g_aud.api.SetInputData(g_aud.handle, &in_buf);
        if (g_aud.api.GetOutputData(g_aud.handle, &out_buf, &out_info) == VO_ERR_NONE &&
            out_buf.Length > 0) {
          g_aud.aac_frames++;
          aircast_aac_raw_cb cb = g_aud.aac_cb;
          size_t out_len = (size_t)out_buf.Length;
          pthread_mutex_unlock(&g_aud.lock);
          if (cb) cb(aac_out, out_len);
          pthread_mutex_lock(&g_aud.lock);
        }
      }
#endif
    }
  }
  pthread_mutex_unlock(&g_aud.lock);
}

static void *audio_loop(void *arg) {
  (void)arg;
  uint8_t pkt[4096];
  while (g_aud.running) {
    ssize_t n = recv(g_aud.fd, pkt, sizeof(pkt), 0);
    if (n <= 0) continue;
    process_s16le_packet(pkt, (size_t)n);
  }
  return NULL;
}

int aircast_audio_start(uint16_t port, aircast_pcm_f32_cb pcm_cb, aircast_aac_raw_cb aac_cb) {
  if (g_aud.running) return 0;
  int fd = socket(AF_INET, SOCK_DGRAM, 0);
  if (fd < 0) return -1;

  int one = 1;
  setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
  struct timeval tv = {.tv_sec = 0, .tv_usec = 250000};
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

  struct sockaddr_in addr;
  memset(&addr, 0, sizeof(addr));
  addr.sin_family = AF_INET;
  addr.sin_port = htons(port);
  inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
  if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
    close(fd);
    return -1;
  }

  g_aud.fd = fd;
  g_aud.pcm_cb = pcm_cb;
  g_aud.aac_cb = aac_cb;
  g_aud.running = 1;
  write_plugin_state(1);

  if (pthread_create(&g_aud.thread, NULL, audio_loop, NULL) != 0) {
    g_aud.running = 0;
    write_plugin_state(0);
    close(fd);
    g_aud.fd = -1;
    return -1;
  }
  return 0;
}

void aircast_audio_stop(void) {
  write_plugin_state(0);
  if (g_aud.running) {
    g_aud.running = 0;
    pthread_join(g_aud.thread, NULL);
    if (g_aud.fd >= 0) {
      close(g_aud.fd);
      g_aud.fd = -1;
    }
  }
  pthread_mutex_lock(&g_aud.lock);
  g_aud.accum_len = 0;
#ifdef AIRCAST_HAS_VO_AACENC
  if (g_aud.enc_ready) {
    g_aud.api.Uninit(g_aud.handle);
    g_aud.handle = NULL;
    g_aud.enc_ready = 0;
  }
#endif
  pthread_mutex_unlock(&g_aud.lock);
}

void aircast_audio_stats(int *out_live, uint64_t *out_packets, uint64_t *out_aac_frames) {
  pthread_mutex_lock(&g_aud.lock);
  uint64_t now = aud_mono_ms();
  if (out_live) *out_live = (g_aud.last_rx_ms > 0 && (now - g_aud.last_rx_ms) < 800u) ? 1 : 0;
  if (out_packets) *out_packets = g_aud.packets_rx;
  if (out_aac_frames) *out_aac_frames = g_aud.aac_frames;
  pthread_mutex_unlock(&g_aud.lock);
}
