// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef __FreeBSD__
#define _DEFAULT_SOURCE
#endif
#include "aircast_mpegts.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define TS_PACKET_SIZE 188u
#define TS_PID_PAT 0x0000u
#define TS_PID_PMT 0x1000u
#define TS_PID_VIDEO 0x0100u
#define TS_PID_AUDIO 0x0101u

#define TS_RING_SLOTS 128
#define TS_MAX_CHUNK_BYTES (1024u * 1024u)

#define HLS_RING_SLOTS 6
#define HLS_TARGET_FRAMES 60u       /* ~1.0s at 60fps; rotates on next IDR >= 1.0s */
#define HLS_MAX_SEG_BYTES (4u * 1024u * 1024u)

#define AAC_PTS_STEP_90K 1920u      /* 1024 samples / 48000 Hz * 90000 Hz */
#define AUDIO_QUEUE_SLOTS 64
#define AUDIO_MAX_ADTS 1536u

/* Verified ISO 48 kHz stereo AAC-LC silent frame (6 raw bytes). */
static const uint8_t k_aac_silence_raw[6] = {0x21, 0x10, 0x04, 0x60, 0x8c, 0x1c};

typedef struct {
  uint8_t *data;
  size_t len;
  size_t cap;
  uint64_t seq;
  int is_key;
} ts_chunk_t;

typedef struct {
  uint8_t *data;
  size_t len;
  size_t cap;
  uint64_t seq;
  double duration;
  int valid;
} hls_seg_t;

typedef struct {
  uint8_t data[AUDIO_MAX_ADTS];
  size_t len;
} aac_slot_t;

static struct {
  pthread_mutex_t lock;
  pthread_cond_t cond;
  int running;
  int fps;
  uint64_t generation;

  uint8_t sps[128];
  size_t sps_len;
  uint8_t pps[128];
  size_t pps_len;

  uint8_t cc_pat;
  uint8_t cc_pmt;
  uint8_t cc_vid;
  uint8_t cc_aud;

  uint64_t video_count;
  uint64_t last_video_pts90k;
  int has_pts_clock;
  uint32_t prev_raw_pts;
  uint64_t pts_epoch;
  uint64_t audio_pts90k;
  uint64_t last_real_audio_ms;

  /* Pending real AAC frames queued from audio thread */
  aac_slot_t audio_q[AUDIO_QUEUE_SLOTS];
  size_t aq_head;
  size_t aq_tail;
  size_t aq_count;

  /* Live /stream.ts ring buffer */
  ts_chunk_t ring[TS_RING_SLOTS];
  uint64_t chunk_seq;
  int ts_clients;

  /* Scratch assembly buffer for one video frame's TS packets */
  uint8_t *scratch;
  size_t scratch_len;
  size_t scratch_cap;

  /* Active HLS segment being built + completed ring */
  uint8_t *hls_cur;
  size_t hls_cur_len;
  size_t hls_cur_cap;
  uint32_t hls_cur_frames;
  int hls_cur_has_key;
  hls_seg_t hls_ring[HLS_RING_SLOTS];
  uint64_t hls_next_seq;
} ts = {
    .lock = PTHREAD_MUTEX_INITIALIZER,
    .cond = PTHREAD_COND_INITIALIZER,
    .fps = 60,
};

static uint64_t ts_mono_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (uint64_t)t.tv_sec * 1000ULL + (uint64_t)(t.tv_nsec / 1000000ULL);
}

static uint32_t mpeg2_crc32(const uint8_t *data, size_t len) {
  uint32_t crc = 0xFFFFFFFFu;
  for (size_t i = 0; i < len; i++) {
    crc ^= (uint32_t)data[i] << 24;
    for (int b = 0; b < 8; b++) {
      if (crc & 0x80000000u)
        crc = (crc << 1) ^ 0x04C11DB7u;
      else
        crc <<= 1;
    }
  }
  return crc;
}

static int buf_reserve(uint8_t **buf, size_t *cap, size_t need) {
  if (need <= *cap) return 0;
  size_t next = *cap ? *cap : 32768u;
  while (next < need) {
    if (next > SIZE_MAX / 2u) return -1;
    next *= 2u;
  }
  uint8_t *p = (uint8_t *)realloc(*buf, next);
  if (!p) return -1;
  *buf = p;
  *cap = next;
  return 0;
}

static int scratch_append(const uint8_t *pkt, size_t n) {
  if (ts.scratch_len + n > TS_MAX_CHUNK_BYTES) return -1;
  if (buf_reserve(&ts.scratch, &ts.scratch_cap, ts.scratch_len + n) != 0) return -1;
  memcpy(ts.scratch + ts.scratch_len, pkt, n);
  ts.scratch_len += n;
  return 0;
}

static void emit_pat(void) {
  uint8_t pkt[TS_PACKET_SIZE];
  memset(pkt, 0xFF, sizeof(pkt));
  pkt[0] = 0x47;
  pkt[1] = 0x40; /* PUSI=1, PID=0x0000 */
  pkt[2] = 0x00;
  pkt[3] = (uint8_t)(0x10u | (ts.cc_pat++ & 0x0Fu));
  pkt[4] = 0x00; /* pointer_field */

  uint8_t *sec = pkt + 5;
  sec[0] = 0x00; /* table_id = PAT */
  sec[1] = 0xB0; /* section_syntax_indicator=1, section_length high=0 */
  sec[2] = 13;   /* 5 header + 4 program + 4 CRC = 13 */
  sec[3] = 0x00;
  sec[4] = 0x01; /* transport_stream_id = 1 */
  sec[5] = 0xC1; /* version=0, current_next=1 */
  sec[6] = 0x00; /* section_number */
  sec[7] = 0x00; /* last_section_number */
  /* Program 1 -> PMT PID 0x1000 */
  sec[8] = 0x00;
  sec[9] = 0x01;
  sec[10] = (uint8_t)(0xE0u | ((TS_PID_PMT >> 8) & 0x1Fu));
  sec[11] = (uint8_t)(TS_PID_PMT & 0xFFu);
  uint32_t crc = mpeg2_crc32(sec, 12);
  sec[12] = (uint8_t)((crc >> 24) & 0xFFu);
  sec[13] = (uint8_t)((crc >> 16) & 0xFFu);
  sec[14] = (uint8_t)((crc >> 8) & 0xFFu);
  sec[15] = (uint8_t)(crc & 0xFFu);

  (void)scratch_append(pkt, TS_PACKET_SIZE);
}

static void emit_pmt(void) {
  uint8_t pkt[TS_PACKET_SIZE];
  memset(pkt, 0xFF, sizeof(pkt));
  pkt[0] = 0x47;
  pkt[1] = (uint8_t)(0x40u | ((TS_PID_PMT >> 8) & 0x1Fu));
  pkt[2] = (uint8_t)(TS_PID_PMT & 0xFFu);
  pkt[3] = (uint8_t)(0x10u | (ts.cc_pmt++ & 0x0Fu));
  pkt[4] = 0x00; /* pointer_field */

  uint8_t *sec = pkt + 5;
  sec[0] = 0x02; /* table_id = PMT */
  sec[1] = 0xB0;
  sec[2] = 23;   /* 9 header + 5 video + 5 audio + 4 CRC = 23 */
  sec[3] = 0x00;
  sec[4] = 0x01; /* program_number = 1 */
  sec[5] = 0xC1; /* version=0, current_next=1 */
  sec[6] = 0x00;
  sec[7] = 0x00;
  /* PCR PID = Video PID */
  sec[8] = (uint8_t)(0xE0u | ((TS_PID_VIDEO >> 8) & 0x1Fu));
  sec[9] = (uint8_t)(TS_PID_VIDEO & 0xFFu);
  sec[10] = 0xF0;
  sec[11] = 0x00; /* program_info_length = 0 */

  /* Stream 1: H.264 Video (0x1B) on PID 0x0100 */
  sec[12] = 0x1B;
  sec[13] = (uint8_t)(0xE0u | ((TS_PID_VIDEO >> 8) & 0x1Fu));
  sec[14] = (uint8_t)(TS_PID_VIDEO & 0xFFu);
  sec[15] = 0xF0;
  sec[16] = 0x00;

  /* Stream 2: ADTS AAC Audio (0x0F) on PID 0x0101 */
  sec[17] = 0x0F;
  sec[18] = (uint8_t)(0xE0u | ((TS_PID_AUDIO >> 8) & 0x1Fu));
  sec[19] = (uint8_t)(TS_PID_AUDIO & 0xFFu);
  sec[20] = 0xF0;
  sec[21] = 0x00;

  uint32_t crc = mpeg2_crc32(sec, 22);
  sec[22] = (uint8_t)((crc >> 24) & 0xFFu);
  sec[23] = (uint8_t)((crc >> 16) & 0xFFu);
  sec[24] = (uint8_t)((crc >> 8) & 0xFFu);
  sec[25] = (uint8_t)(crc & 0xFFu);

  (void)scratch_append(pkt, TS_PACKET_SIZE);
}

static void encode_pts(uint8_t out[5], uint64_t pts) {
  uint64_t p = pts & 0x1FFFFFFFFULL;
  out[0] = (uint8_t)(0x21u | (((p >> 30) & 0x07u) << 1));
  out[1] = (uint8_t)((p >> 22) & 0xFFu);
  out[2] = (uint8_t)(0x01u | (((p >> 15) & 0x7Fu) << 1));
  out[3] = (uint8_t)((p >> 7) & 0xFFu);
  out[4] = (uint8_t)(0x01u | ((p & 0x7Fu) << 1));
}

static void encode_pcr(uint8_t out[6], uint64_t pcr_base) {
  uint64_t b = pcr_base & 0x1FFFFFFFFULL;
  out[0] = (uint8_t)((b >> 25) & 0xFFu);
  out[1] = (uint8_t)((b >> 17) & 0xFFu);
  out[2] = (uint8_t)((b >> 9) & 0xFFu);
  out[3] = (uint8_t)((b >> 1) & 0xFFu);
  out[4] = (uint8_t)(((b & 1u) << 7) | 0x7Eu);
  out[5] = 0x00;
}

static void emit_pes_packets(uint16_t pid, uint8_t *cc,
                             const uint8_t *pes, size_t pes_len,
                             int with_pcr, uint64_t pcr_base, int random_access) {
  size_t off = 0;
  int first = 1;
  while (off < pes_len) {
    uint8_t pkt[TS_PACKET_SIZE];
    pkt[0] = 0x47;
    pkt[1] = (uint8_t)((first ? 0x40u : 0x00u) | ((pid >> 8) & 0x1Fu));
    pkt[2] = (uint8_t)(pid & 0xFFu);

    size_t rem = pes_len - off;
    int need_pcr = first && with_pcr;
    /* Minimum adaptation payload if PCR or random_access requested: 1 flag + 6 PCR = 7 bytes (+1 len byte = 8) */
    size_t af_min = need_pcr ? 8u : ((first && random_access) ? 2u : 0u);
    size_t max_payload = TS_PACKET_SIZE - 4u - af_min;

    if (af_min > 0 || rem < 184u) {
      size_t payload = rem < max_payload ? rem : max_payload;
      size_t af_total = (TS_PACKET_SIZE - 4u) - payload; /* >= 1 */
      pkt[3] = (uint8_t)(0x30u | ((*cc)++ & 0x0Fu));
      pkt[4] = (uint8_t)(af_total - 1u);
      size_t pos = 5;
      if (af_total > 1u) {
        uint8_t flags = 0;
        if (first && random_access) flags |= 0x40u;
        if (need_pcr) flags |= 0x10u;
        pkt[pos++] = flags;
        if (need_pcr) {
          encode_pcr(pkt + pos, pcr_base);
          pos += 6;
        }
        while (pos < 4u + af_total) pkt[pos++] = 0xFF;
      }
      memcpy(pkt + 4u + af_total, pes + off, payload);
      off += payload;
    } else {
      pkt[3] = (uint8_t)(0x10u | ((*cc)++ & 0x0Fu));
      memcpy(pkt + 4, pes + off, 184u);
      off += 184u;
    }
    first = 0;
    if (scratch_append(pkt, TS_PACKET_SIZE) != 0) break;
  }
}

static size_t build_adts_frame(uint8_t *out, const uint8_t *raw_aac, size_t raw_len) {
  size_t total = 7u + raw_len;
  /* MPEG-4, Layer 0, no CRC, AAC-LC (profile=1), 48000 Hz (idx=3), stereo (ch=2) */
  out[0] = 0xFF;
  out[1] = 0xF1;
  out[2] = (uint8_t)((1u << 6) | (3u << 2) | ((2u >> 2) & 0x01u));
  out[3] = (uint8_t)(((2u & 0x03u) << 6) | ((total >> 11) & 0x03u));
  out[4] = (uint8_t)((total >> 3) & 0xFFu);
  out[5] = (uint8_t)(((total & 0x07u) << 5) | 0x1Fu);
  out[6] = 0xFC;
  memcpy(out + 7, raw_aac, raw_len);
  return total;
}

static void emit_audio_adts_pes(const uint8_t *adts, size_t adts_len, uint64_t pts90k) {
  uint8_t pes[14 + AUDIO_MAX_ADTS];
  if (adts_len > AUDIO_MAX_ADTS) return;
  size_t body_len = 8u + adts_len; /* 3 PES opt hdr + 5 PTS + payload */
  pes[0] = 0x00;
  pes[1] = 0x00;
  pes[2] = 0x01;
  pes[3] = 0xC0; /* Audio stream 0 */
  pes[4] = (uint8_t)((body_len >> 8) & 0xFFu);
  pes[5] = (uint8_t)(body_len & 0xFFu);
  pes[6] = 0x80;
  pes[7] = 0x80; /* PTS only */
  pes[8] = 0x05;
  encode_pts(pes + 9, pts90k);
  memcpy(pes + 14, adts, adts_len);
  emit_pes_packets(TS_PID_AUDIO, &ts.cc_aud, pes, 14u + adts_len, 0, 0, 1);
}

static int au_starts_with_sps(const uint8_t *buf, size_t len) {
  size_t lim = len < 64u ? len : 64u;
  for (size_t i = 0; i + 4 < lim; i++) {
    if (buf[i] == 0 && buf[i + 1] == 0 && buf[i + 2] == 1 && (buf[i + 3] & 0x1Fu) == 7)
      return 1;
  }
  return 0;
}

static void hls_finalize_current_locked(void) {
  if (!ts.hls_cur_has_key || ts.hls_cur_len == 0 || ts.hls_cur_frames == 0) return;
  uint64_t seq = ts.hls_next_seq++;
  hls_seg_t *slot = &ts.hls_ring[seq % HLS_RING_SLOTS];
  if (buf_reserve(&slot->data, &slot->cap, ts.hls_cur_len) == 0) {
    memcpy(slot->data, ts.hls_cur, ts.hls_cur_len);
    slot->len = ts.hls_cur_len;
    slot->seq = seq;
    slot->duration = (double)ts.hls_cur_frames / (double)(ts.fps > 0 ? ts.fps : 60);
    if (slot->duration < 0.2) slot->duration = 0.2;
    slot->valid = 1;
  }
  ts.hls_cur_len = 0;
  ts.hls_cur_frames = 0;
  ts.hls_cur_has_key = 0;
}

static void hls_append_locked(const uint8_t *data, size_t len, int is_key) {
  if (is_key) {
    if (ts.hls_cur_has_key &&
        (ts.hls_cur_frames >= HLS_TARGET_FRAMES || ts.hls_cur_len >= HLS_MAX_SEG_BYTES / 2u)) {
      hls_finalize_current_locked();
    }
    if (!ts.hls_cur_has_key) {
      ts.hls_cur_len = 0;
      ts.hls_cur_frames = 0;
      ts.hls_cur_has_key = 1;
    }
  }
  if (!ts.hls_cur_has_key) return;
  if (ts.hls_cur_len + len > HLS_MAX_SEG_BYTES) {
    hls_finalize_current_locked();
    return;
  }
  if (buf_reserve(&ts.hls_cur, &ts.hls_cur_cap, ts.hls_cur_len + len) == 0) {
    memcpy(ts.hls_cur + ts.hls_cur_len, data, len);
    ts.hls_cur_len += len;
    ts.hls_cur_frames++;
  }
}

void aircast_ts_init(int fps) {
  pthread_mutex_lock(&ts.lock);
  ts.running = 1;
  ts.fps = (fps == 30 || fps == 60) ? fps : 60;
  ts.generation++;
  ts.has_pts_clock = 0;
  ts.video_count = 0;
  ts.hls_cur_len = 0;
  ts.hls_cur_frames = 0;
  ts.hls_cur_has_key = 0;
  pthread_cond_broadcast(&ts.cond);
  pthread_mutex_unlock(&ts.lock);
}

void aircast_ts_stop(void) {
  pthread_mutex_lock(&ts.lock);
  ts.running = 0;
  ts.generation++;
  pthread_cond_broadcast(&ts.cond);
  pthread_mutex_unlock(&ts.lock);
}

void aircast_ts_set_sps_pps(const uint8_t *sps, size_t sps_len,
                            const uint8_t *pps, size_t pps_len,
                            int fps) {
  if (!sps || !pps || sps_len == 0 || sps_len > sizeof(ts.sps) ||
      pps_len == 0 || pps_len > sizeof(ts.pps)) {
    return;
  }
  pthread_mutex_lock(&ts.lock);
  memcpy(ts.sps, sps, sps_len);
  ts.sps_len = sps_len;
  memcpy(ts.pps, pps, pps_len);
  ts.pps_len = pps_len;
  if (fps == 30 || fps == 60) ts.fps = fps;
  pthread_mutex_unlock(&ts.lock);
}

void aircast_ts_discontinuity(void) {
  pthread_mutex_lock(&ts.lock);
  ts.generation++;
  ts.hls_cur_len = 0;
  ts.hls_cur_frames = 0;
  ts.hls_cur_has_key = 0;
  ts.aq_head = ts.aq_tail = ts.aq_count = 0;
  for (int i = 0; i < HLS_RING_SLOTS; i++) ts.hls_ring[i].valid = 0;
  pthread_cond_broadcast(&ts.cond);
  pthread_mutex_unlock(&ts.lock);
}

void aircast_ts_feed_audio_aac(const uint8_t *raw_aac, size_t len) {
  if (!raw_aac || len == 0 || len + 7u > AUDIO_MAX_ADTS) return;
  pthread_mutex_lock(&ts.lock);
  if (!ts.running) {
    pthread_mutex_unlock(&ts.lock);
    return;
  }
  if (ts.aq_count >= AUDIO_QUEUE_SLOTS) {
    /* Drop oldest audio frame if queue full */
    ts.aq_tail = (ts.aq_tail + 1u) % AUDIO_QUEUE_SLOTS;
    ts.aq_count--;
  }
  aac_slot_t *s = &ts.audio_q[ts.aq_head];
  s->len = build_adts_frame(s->data, raw_aac, len);
  ts.aq_head = (ts.aq_head + 1u) % AUDIO_QUEUE_SLOTS;
  ts.aq_count++;
  ts.last_real_audio_ms = ts_mono_ms();
  pthread_mutex_unlock(&ts.lock);
}

void aircast_ts_feed_video(const uint8_t *annexb, size_t len, uint32_t pts90k, int is_key) {
  if (!annexb || len == 0 || len > 0x180000u) return;

  static uint8_t *pes_buf = NULL;
  static size_t pes_cap = 0;

  pthread_mutex_lock(&ts.lock);
  if (!ts.running) {
    pthread_mutex_unlock(&ts.lock);
    return;
  }

  /* Unwrap 32-bit 90 kHz PTS monotonically */
  if (!ts.has_pts_clock) {
    ts.has_pts_clock = 1;
    ts.prev_raw_pts = pts90k;
    ts.pts_epoch = 0;
    ts.audio_pts90k = pts90k;
  } else {
    if (pts90k < ts.prev_raw_pts && (ts.prev_raw_pts - pts90k) > 0x80000000u) {
      ts.pts_epoch += (1ULL << 32);
    }
    ts.prev_raw_pts = pts90k;
  }
  uint64_t full_pts = ts.pts_epoch + (uint64_t)pts90k;
  ts.last_video_pts90k = full_pts;

  ts.scratch_len = 0;

  /* Emit PAT + PMT before every keyframe so late-joining VLC & HLS segments lock immediately */
  if (is_key) {
    emit_pat();
    emit_pmt();
  }

  /* Build Video PES: 14-byte PES header + 6-byte AUD + optional SPS/PPS + Annex-B AU */
  int insert_sps_pps = is_key && ts.sps_len > 0 && ts.pps_len > 0 && !au_starts_with_sps(annexb, len);
  size_t need = 14u + 6u + (insert_sps_pps ? (8u + ts.sps_len + ts.pps_len) : 0u) + len;
  if (buf_reserve(&pes_buf, &pes_cap, need) != 0) {
    pthread_mutex_unlock(&ts.lock);
    return;
  }
  size_t p = 0;
  pes_buf[p++] = 0x00;
  pes_buf[p++] = 0x00;
  pes_buf[p++] = 0x01;
  pes_buf[p++] = 0xE0; /* Video stream 0 */
  pes_buf[p++] = 0x00; /* Unbounded length (standard for MPEG-TS video) */
  pes_buf[p++] = 0x00;
  pes_buf[p++] = 0x80;
  pes_buf[p++] = 0x80; /* PTS only */
  pes_buf[p++] = 0x05;
  encode_pts(pes_buf + p, full_pts);
  p += 5;

  /* H.264 Access Unit Delimiter (required by Apple HLS & strict TS decoders) */
  static const uint8_t aud[6] = {0x00, 0x00, 0x00, 0x01, 0x09, 0xF0};
  memcpy(pes_buf + p, aud, sizeof(aud));
  p += sizeof(aud);

  if (insert_sps_pps) {
    static const uint8_t sc[4] = {0x00, 0x00, 0x00, 0x01};
    memcpy(pes_buf + p, sc, 4); p += 4;
    memcpy(pes_buf + p, ts.sps, ts.sps_len); p += ts.sps_len;
    memcpy(pes_buf + p, sc, 4); p += 4;
    memcpy(pes_buf + p, ts.pps, ts.pps_len); p += ts.pps_len;
  }
  memcpy(pes_buf + p, annexb, len);
  p += len;

  int send_pcr = is_key || ((ts.video_count % 5u) == 0u);
  emit_pes_packets(TS_PID_VIDEO, &ts.cc_vid, pes_buf, p, send_pcr, full_pts, is_key);
  ts.video_count++;

  /* Interleave Audio PES frames:
   * 1. Drain any real game AAC frames from the audio tap.
   * 2. If no real game audio arrived recently (e.g. XMB menu), synthesize silent AAC frames
   *    at exact 1920-tick (21.33 ms) cadence so Safari HLS & VLC never stall waiting for audio! */
  uint64_t now_ms = ts_mono_ms();
  int real_audio_live = (ts.last_real_audio_ms > 0 && (now_ms - ts.last_real_audio_ms) < 120u);

  if (ts.audio_pts90k + 45000ULL < full_pts || ts.audio_pts90k > full_pts + 45000ULL) {
    /* Re-anchor audio PTS to video clock if it drifted by > 500ms */
    ts.audio_pts90k = full_pts;
  }

  if (ts.aq_count > 0) {
    while (ts.aq_count > 0) {
      aac_slot_t *s = &ts.audio_q[ts.aq_tail];
      emit_audio_adts_pes(s->data, s->len, ts.audio_pts90k);
      ts.audio_pts90k += AAC_PTS_STEP_90K;
      ts.aq_tail = (ts.aq_tail + 1u) % AUDIO_QUEUE_SLOTS;
      ts.aq_count--;
    }
  } else if (!real_audio_live) {
    uint8_t sil_adts[32];
    size_t sil_len = build_adts_frame(sil_adts, k_aac_silence_raw, sizeof(k_aac_silence_raw));
    int guard = 0;
    while (ts.audio_pts90k <= full_pts && guard++ < 4) {
      emit_audio_adts_pes(sil_adts, sil_len, ts.audio_pts90k);
      ts.audio_pts90k += AAC_PTS_STEP_90K;
    }
  }

  /* Publish chunk into live /stream.ts ring and append into active HLS segment */
  if (ts.scratch_len > 0) {
    uint64_t seq = ts.chunk_seq + 1u;
    ts_chunk_t *slot = &ts.ring[seq % TS_RING_SLOTS];
    if (buf_reserve(&slot->data, &slot->cap, ts.scratch_len) == 0) {
      memcpy(slot->data, ts.scratch, ts.scratch_len);
      slot->len = ts.scratch_len;
      slot->seq = seq;
      slot->is_key = is_key;
      ts.chunk_seq = seq;
    }
    hls_append_locked(ts.scratch, ts.scratch_len, is_key);
    pthread_cond_broadcast(&ts.cond);
  }
  pthread_mutex_unlock(&ts.lock);
}

static int ts_send_all(int fd, const void *data, size_t size) {
  const uint8_t *p = (const uint8_t *)data;
  while (size > 0) {
    ssize_t n = send(fd, p, size, 0);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) return -1;
    p += n;
    size -= (size_t)n;
  }
  return 0;
}

static int ts_wait_chunk_locked(int fd, uint64_t gen) {
  struct timespec dl;
  clock_gettime(CLOCK_REALTIME, &dl);
  dl.tv_sec += 1;
  pthread_cond_timedwait(&ts.cond, &ts.lock, &dl);
  char b;
  ssize_t n = recv(fd, &b, 1, MSG_PEEK | MSG_DONTWAIT);
  return ts.running && gen == ts.generation &&
         !(n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR));
}

void aircast_ts_serve_stream(int fd, void (*request_keyframe_cb)(void)) {
  const char hdr[] =
      "HTTP/1.1 200 OK\r\n"
      "Content-Type: video/mp2t\r\n"
      "Cache-Control: no-store, no-cache\r\n"
      "Access-Control-Allow-Origin: *\r\n"
      "Connection: close\r\n\r\n";
  if (ts_send_all(fd, hdr, sizeof(hdr) - 1u) != 0) return;

  uint8_t *copy = NULL;
  size_t copy_cap = 0;

  pthread_mutex_lock(&ts.lock);
  ts.ts_clients++;
  uint64_t next = ts.chunk_seq + 1u;
  uint64_t gen = ts.generation;
  int synced = 0;
  uint64_t last_kf = ts_mono_ms();
  pthread_mutex_unlock(&ts.lock);

  if (request_keyframe_cb) request_keyframe_cb();

  pthread_mutex_lock(&ts.lock);
  while (ts.running && gen == ts.generation) {
    uint64_t now = ts_mono_ms();
    if (!synced && now - last_kf >= 1500u && request_keyframe_cb) {
      last_kf = now;
      pthread_mutex_unlock(&ts.lock);
      request_keyframe_cb();
      pthread_mutex_lock(&ts.lock);
    }
    int alive = 1;
    while (alive && ts.running && gen == ts.generation && next > ts.chunk_seq) {
      alive = ts_wait_chunk_locked(fd, gen);
    }
    if (!alive || !ts.running || gen != ts.generation) break;
    if (ts.chunk_seq - next >= TS_RING_SLOTS) {
      next = ts.chunk_seq;
      synced = 0;
    }
    ts_chunk_t *c = &ts.ring[next % TS_RING_SLOTS];
    next++;
    if (c->seq != next - 1u || (!synced && !c->is_key)) continue;
    synced = 1;

    size_t sz = c->len;
    if (buf_reserve(&copy, &copy_cap, sz) != 0) break;
    memcpy(copy, c->data, sz);
    pthread_mutex_unlock(&ts.lock);
    int err = ts_send_all(fd, copy, sz);
    pthread_mutex_lock(&ts.lock);
    if (err != 0) break;
  }
  ts.ts_clients--;
  pthread_mutex_unlock(&ts.lock);
  free(copy);
}

void aircast_hls_serve_playlist(int fd) {
  uint64_t start_wait = ts_mono_ms();
  hls_seg_t snap[HLS_RING_SLOTS];
  int count = 0;

  pthread_mutex_lock(&ts.lock);
  for (;;) {
    count = 0;
    if (ts.hls_next_seq > 0) {
      uint64_t latest = ts.hls_next_seq - 1u;
      uint64_t first = latest >= 3u ? latest - 3u : 0u;
      for (uint64_t s = first; s <= latest; s++) {
        hls_seg_t *slot = &ts.hls_ring[s % HLS_RING_SLOTS];
        if (slot->valid && slot->seq == s) {
          snap[count].seq = slot->seq;
          snap[count].duration = slot->duration;
          snap[count].valid = 1;
          count++;
        }
      }
    }
    if (count > 0 || !ts.running || ts_mono_ms() - start_wait >= 2500u) break;
    struct timespec dl;
    clock_gettime(CLOCK_REALTIME, &dl);
    dl.tv_nsec += 200000000L;
    if (dl.tv_nsec >= 1000000000L) { dl.tv_sec++; dl.tv_nsec -= 1000000000L; }
    pthread_cond_timedwait(&ts.cond, &ts.lock, &dl);
  }
  pthread_mutex_unlock(&ts.lock);

  if (count == 0) {
    const char retry[] =
        "HTTP/1.1 503 Service Unavailable\r\n"
        "Retry-After: 1\r\n"
        "Content-Type: text/plain\r\n"
        "Content-Length: 21\r\n"
        "Connection: close\r\n\r\n"
        "HLS stream warming up";
    ts_send_all(fd, retry, sizeof(retry) - 1u);
    return;
  }

  /* RFC 8216: EXT-X-TARGETDURATION must stay constant across playlist reloads for iOS AVPlayer */
  int target_dur = 4;
  for (int i = 0; i < count; i++) {
    int d = (int)(snap[i].duration + 0.999);
    if (d > target_dur) target_dur = d;
  }

  char body[1024];
  int n = snprintf(body, sizeof(body),
                   "#EXTM3U\n"
                   "#EXT-X-VERSION:3\n"
                   "#EXT-X-TARGETDURATION:%d\n"
                   "#EXT-X-MEDIA-SEQUENCE:%llu\n",
                   target_dur, (unsigned long long)snap[0].seq);
  for (int i = 0; i < count && n > 0 && (size_t)n < sizeof(body) - 64u; i++) {
    n += snprintf(body + n, sizeof(body) - (size_t)n,
                  "#EXTINF:%.3f,\n/hls/%llu.ts\n",
                  snap[i].duration, (unsigned long long)snap[i].seq);
  }

  char hdr[256];
  int hn = snprintf(hdr, sizeof(hdr),
                    "HTTP/1.1 200 OK\r\n"
                    "Content-Type: application/vnd.apple.mpegurl\r\n"
                    "Content-Length: %d\r\n"
                    "Cache-Control: no-store, no-cache\r\n"
                    "Access-Control-Allow-Origin: *\r\n"
                    "Connection: close\r\n\r\n",
                    n);
  if (hn > 0) (void)ts_send_all(fd, hdr, (size_t)hn);
  if (n > 0) (void)ts_send_all(fd, body, (size_t)n);
}

void aircast_hls_serve_segment(int fd, uint64_t seq) {
  uint8_t *copy = NULL;
  size_t len = 0;

  pthread_mutex_lock(&ts.lock);
  hls_seg_t *slot = &ts.hls_ring[seq % HLS_RING_SLOTS];
  if (slot->valid && slot->seq == seq && slot->len > 0) {
    copy = (uint8_t *)malloc(slot->len);
    if (copy) {
      memcpy(copy, slot->data, slot->len);
      len = slot->len;
    }
  }
  pthread_mutex_unlock(&ts.lock);

  if (!copy || len == 0) {
    const char nf[] =
        "HTTP/1.1 404 Not Found\r\n"
        "Content-Length: 0\r\n"
        "Cache-Control: no-store\r\n"
        "Connection: close\r\n\r\n";
    ts_send_all(fd, nf, sizeof(nf) - 1u);
    free(copy);
    return;
  }

  char hdr[256];
  int hn = snprintf(hdr, sizeof(hdr),
                    "HTTP/1.1 200 OK\r\n"
                    "Content-Type: video/mp2t\r\n"
                    "Content-Length: %zu\r\n"
                    "Cache-Control: public, max-age=10\r\n"
                    "Access-Control-Allow-Origin: *\r\n"
                    "Connection: close\r\n\r\n",
                    len);
  if (hn > 0 && ts_send_all(fd, hdr, (size_t)hn) == 0) {
    (void)ts_send_all(fd, copy, len);
  }
  free(copy);
}

void aircast_ts_stats(int *out_ts_clients, int *out_hls_ready, uint64_t *out_hls_seq) {
  pthread_mutex_lock(&ts.lock);
  if (out_ts_clients) *out_ts_clients = ts.ts_clients;
  if (out_hls_ready) *out_hls_ready = (ts.hls_next_seq > 0) ? 1 : 0;
  if (out_hls_seq) *out_hls_seq = ts.hls_next_seq;
  pthread_mutex_unlock(&ts.lock);
}
