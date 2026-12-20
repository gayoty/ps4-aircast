// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef PS4_AIRCAST_UI_H
#define PS4_AIRCAST_UI_H

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "aircast_gfx.h"

#define AC_QR_CLOUD 0
#define AC_QR_WEB 1
#define AC_QR_ALT 2
#define AC_QR_VLC 3
#define AC_QR_HLS 4
#define AC_QR_MODE_COUNT 5

#define AC_ROW_COUNT 6

typedef struct {
  int live;
  int standby;
  int width;
  int height;
  int fps;
  int is_pro;
  uint32_t target_kbps;
  uint32_t quality;
  int quality_fallback;
  double live_kbps;
  int clients;
  int ts_clients;
  int hls_ready;
  int audio_live;
  int audio_plugin_enabled;
  uint64_t audio_packets;
  uint64_t frames;
  uint64_t http_hits;
  int recording;
  double rec_seconds;
  int rtmp_active;
  int rtmp_connected;
  int rtmp_configured;
  char rtmp_diag[48];
  uint64_t uptime_s;
  char lan_ip[64];
  char all_ips[192];
  char fw[16];
  uint16_t port;
  uint16_t alt_port;
} ac_state_t;

typedef struct {
  int selected;
  float sel_anim;
  int qr_mode;
  int enter_cross;
  int audio_plugin_enabled;
  float toast_alpha;
  const char *toast;
  const ac_qr_t *qr;
  const char *qr_url;
  const char *version;
} ac_render_t;

static const char *ac_quality_label_ar(uint32_t tier) {
  if (tier == 2160u) return AR_QUAL_4K;
  if (tier == 1440u) return AR_QUAL_2K;
  if (tier == 720u) return AR_QUAL_720;
  return AR_QUAL_1080;
}

static const char *ac_qr_mode_label_ar(int mode) {
  if (mode == AC_QR_CLOUD) return AR_QR_MODE_CLOUD;
  if (mode == AC_QR_ALT) return AR_QR_MODE_ALT;
  if (mode == AC_QR_VLC) return AR_QR_MODE_VLC;
  if (mode == AC_QR_HLS) return AR_QR_MODE_HLS;
  return AR_QR_MODE_WEB;
}

static const char *ac_qr_mode_badge_en(int mode) {
  if (mode == AC_QR_CLOUD) return "Railway Cloud · Share Worldwide (5G / PC / iPhone)";
  if (mode == AC_QR_ALT) return "Local Wi-Fi · Alt Port 8080";
  if (mode == AC_QR_VLC) return "Local Wi-Fi · VLC / Infuse (MPEG-TS)";
  if (mode == AC_QR_HLS) return "Local Wi-Fi · Apple AirPlay (HLS)";
  return "Local Wi-Fi · Ultra-Low Latency";
}

static void ac_render_frame(uint32_t *fb, const uint32_t *bg, const ac_fonts_t *ft,
                            const ac_state_t *st, const ac_render_t *rp) {
  memcpy(fb, bg, (size_t)AC_W * AC_H * 4u);

  /* === 1. TOP HEADER BAR (y = 44..118) === */
  ac_draw_brand_emblem(fb, 84.0f, 48.0f, 54.0f);
  ac_draw_text(fb, ft, AC_FONT_B_34, 156.0f, 50.0f, ac_argb(255, 245, 249, 255), "PS4 AirCast", 0.0f);
  char ver_buf[32];
  snprintf(ver_buf, sizeof(ver_buf), "v%s", rp->version ? rp->version : "01.00");
  float title_w = ac_measure_text(ft, AC_FONT_B_34, "PS4 AirCast");
  ac_aa_rrect(fb, 170.0f + title_w, 56.0f, 78.0f, 30.0f, 15.0f,
              ac_argb(180, 14, 42, 82), 1.0f, ac_argb(110, 64, 180, 255));
  ac_draw_text_center(fb, ft, AC_FONT_B_18, 170.0f + title_w + 39.0f, 61.0f,
                      ac_argb(255, 140, 220, 255), ver_buf);

  /* Right header pills: Status + Viewers + Audio */
  float rx = 1836.0f;

  /* Honest Status pill: turns RED immediately if daemon stops responding */
  const char *st_txt = !st->live ? AR_STATUS_DOWN : (st->standby ? AR_STATUS_STANDBY : AR_STATUS_LIVE);
  uint32_t st_dot = !st->live ? ac_argb(255, 255, 86, 102)
                  : (st->standby ? ac_argb(255, 255, 196, 61) : ac_argb(255, 52, 232, 158));
  uint32_t st_bg = !st->live ? ac_argb(220, 82, 16, 26)
                 : (st->standby ? ac_argb(210, 66, 48, 14) : ac_argb(210, 12, 62, 46));
  uint32_t st_bd = !st->live ? ac_argb(180, 255, 92, 108)
                 : (st->standby ? ac_argb(160, 255, 196, 61) : ac_argb(160, 52, 232, 158));
  float st_w = ac_measure_text(ft, AC_FONT_B_18, st_txt) + 56.0f;
  rx -= st_w;
  ac_aa_rrect(fb, rx, 52.0f, st_w, 44.0f, 22.0f, st_bg, 1.5f, st_bd);
  ac_aa_disc(fb, rx + 22.0f, 74.0f, 6.5f, st_dot);
  ac_draw_text(fb, ft, AC_FONT_B_18, rx + 38.0f, 64.0f, ac_argb(255, 240, 255, 248), st_txt, 0.0f);

  /* Viewers pill */
  rx -= 16.0f;
  int total_viewers = st->clients + st->ts_clients;
  char view_txt[64];
  snprintf(view_txt, sizeof(view_txt), "%d  %s", total_viewers, AR_VIEWERS);
  float vw = ac_measure_text(ft, AC_FONT_R_19, view_txt) + 40.0f;
  rx -= vw;
  ac_aa_rrect(fb, rx, 52.0f, vw, 44.0f, 22.0f, ac_argb(200, 18, 28, 48), 1.0f, ac_argb(50, 140, 200, 255));
  ac_draw_text_center(fb, ft, AC_FONT_R_19, rx + vw * 0.5f, 63.0f, ac_argb(255, 210, 226, 248), view_txt);

  /* Game Audio pill */
  rx -= 16.0f;
  const char *aud_txt = st->audio_live ? AR_AUDIO_LIVE
                      : (rp->audio_plugin_enabled ? AR_AUDIO_READY : AR_AUDIO_OFF);
  float aw = ac_measure_text(ft, AC_FONT_R_19, aud_txt) + 48.0f;
  rx -= aw;
  ac_aa_rrect(fb, rx, 52.0f, aw, 44.0f, 22.0f,
              st->audio_live ? ac_argb(210, 18, 48, 86) : ac_argb(180, 18, 24, 38),
              1.0f, st->audio_live ? ac_argb(150, 64, 196, 255) : ac_argb(40, 255, 255, 255));
  ac_aa_disc(fb, rx + 20.0f, 74.0f, 5.5f,
             st->audio_live ? ac_argb(255, 64, 216, 255)
                            : (rp->audio_plugin_enabled ? ac_argb(255, 110, 195, 245) : ac_argb(255, 130, 145, 170)));
  ac_draw_text(fb, ft, AC_FONT_R_19, rx + 34.0f, 63.0f, ac_argb(255, 215, 232, 252), aud_txt, 0.0f);

  /* === 2. LEFT PANEL — HERO SUBTITLE & INTERACTIVE CONTROL CARDS (x=84..1130) === */
  const float lx = 84.0f;
  const float lw = 1046.0f;
  const float lright = lx + lw;

  ac_draw_text_right(fb, ft, AC_FONT_B_26, lright, 158.0f, ac_argb(255, 240, 247, 255), AR_SUBTITLE);

  /* Background-play highlight banner */
  ac_aa_rrect(fb, lx, 206.0f, lw, 48.0f, 14.0f,
              ac_argb(185, 10, 44, 84), 1.0f, ac_argb(95, 56, 189, 248));
  ac_draw_text_right(fb, ft, AC_FONT_R_19, lright - 22.0f, 219.0f, ac_argb(255, 166, 228, 255), AR_BG_HINT);

  /* 6 Interactive Control Rows */
  struct {
    const char *title;
    const char *sub;
    char val[96];
    uint32_t val_bg;
    uint32_t val_fg;
  } rows[AC_ROW_COUNT];
  memset(rows, 0, sizeof(rows));

  /* Row 0: QR Mode */
  rows[0].title = AR_ROW_QR_TITLE;
  rows[0].sub = (rp->qr_mode == AC_QR_CLOUD) ? AR_ROW_QR_SUB_CLOUD
               : (rp->qr_mode == AC_QR_ALT) ? AR_ROW_QR_SUB_ALT
               : (rp->qr_mode == AC_QR_VLC) ? AR_ROW_QR_SUB_VLC
               : (rp->qr_mode == AC_QR_HLS) ? AR_ROW_QR_SUB_HLS : AR_ROW_QR_SUB_WEB;
  snprintf(rows[0].val, sizeof(rows[0].val), "%s", ac_qr_mode_label_ar(rp->qr_mode));
  rows[0].val_bg = ac_argb(220, 0, 112, 209);
  rows[0].val_fg = ac_argb(255, 255, 255, 255);

  /* Row 1: Resolution tier (720p / 1080p / 2K / 4K) */
  rows[1].title = AR_ROW_QUAL_TITLE;
  rows[1].sub = st->quality_fallback ? AR_ROW_QUAL_SUB_FB : AR_ROW_QUAL_SUB;
  snprintf(rows[1].val, sizeof(rows[1].val), "%s", ac_quality_label_ar(st->quality ? st->quality : 1080u));
  rows[1].val_bg = ac_argb(210, 16, 68, 96);
  rows[1].val_fg = ac_argb(255, 130, 232, 255);

  /* Row 2: Recording */
  rows[2].title = AR_ROW_REC_TITLE;
  rows[2].sub = st->recording ? AR_ROW_REC_SUB_ON : AR_ROW_REC_SUB_OFF;
  if (st->recording) {
    int sec = (int)st->rec_seconds;
    snprintf(rows[2].val, sizeof(rows[2].val), "REC %02d:%02d", sec / 60, sec % 60);
    rows[2].val_bg = ac_argb(230, 185, 34, 46);
    rows[2].val_fg = ac_argb(255, 255, 255, 255);
  } else {
    snprintf(rows[2].val, sizeof(rows[2].val), "%s", AR_VAL_OFF);
    rows[2].val_bg = ac_argb(200, 28, 36, 54);
    rows[2].val_fg = ac_argb(255, 175, 190, 212);
  }

  /* Row 3: Instant Keyframe */
  rows[3].title = AR_ROW_KF_TITLE;
  rows[3].sub = AR_ROW_KF_SUB;
  snprintf(rows[3].val, sizeof(rows[3].val), "IDR Sync");
  rows[3].val_bg = ac_argb(200, 28, 38, 60);
  rows[3].val_fg = ac_argb(255, 180, 214, 255);

  /* Row 4: RTMP External Broadcast */
  rows[4].title = AR_ROW_RTMP_TITLE;
  rows[4].sub = st->rtmp_active ? AR_ROW_RTMP_SUB_LIVE
               : (st->rtmp_configured ? AR_ROW_RTMP_SUB_CFG : AR_ROW_RTMP_SUB_IDLE);
  if (st->rtmp_active) {
    snprintf(rows[4].val, sizeof(rows[4].val), st->rtmp_connected ? "LIVE RTMP" : "Connecting...");
    rows[4].val_bg = ac_argb(230, 190, 36, 62);
    rows[4].val_fg = ac_argb(255, 255, 255, 255);
  } else {
    snprintf(rows[4].val, sizeof(rows[4].val), st->rtmp_configured ? "Ready" : "Setup");
    rows[4].val_bg = ac_argb(200, 28, 36, 54);
    rows[4].val_fg = ac_argb(255, 175, 190, 212);
  }

  /* Row 5: Game audio plugin (automatic by default, can be switched off) */
  rows[5].title = AR_ROW_AUDIO_TITLE;
  rows[5].sub = st->audio_live ? AR_ROW_AUDIO_SUB_LIVE
               : (rp->audio_plugin_enabled ? AR_ROW_AUDIO_SUB_ON : AR_ROW_AUDIO_SUB_OFF);
  if (st->audio_live) {
    snprintf(rows[5].val, sizeof(rows[5].val), "48kHz PCM");
    rows[5].val_bg = ac_argb(215, 14, 82, 66);
    rows[5].val_fg = ac_argb(255, 120, 255, 200);
  } else if (rp->audio_plugin_enabled) {
    snprintf(rows[5].val, sizeof(rows[5].val), "%s", AR_VAL_PLUGIN_ON);
    rows[5].val_bg = ac_argb(210, 14, 64, 92);
    rows[5].val_fg = ac_argb(255, 126, 224, 255);
  } else {
    snprintf(rows[5].val, sizeof(rows[5].val), "%s", AR_VAL_PLUGIN_OFF);
    rows[5].val_bg = ac_argb(200, 28, 36, 54);
    rows[5].val_fg = ac_argb(255, 175, 190, 212);
  }

  const float list_top = 276.0f;
  const float row_h = 98.0f;
  const float row_gap = 12.0f;
  const float stride = row_h + row_gap;

  /* Smooth focus indicator highlight behind active card */
  float focus_y = list_top + rp->sel_anim * stride;
  ac_aa_rrect(fb, lx - 3.0f, focus_y - 3.0f, lw + 6.0f, row_h + 6.0f, 20.0f,
              ac_argb(40, 0, 168, 255), 2.5f, ac_argb(220, 56, 198, 255));

  for (int i = 0; i < AC_ROW_COUNT; i++) {
    float ry = list_top + (float)i * stride;
    float f = ac_clampf(1.0f - fabsf((float)i - rp->sel_anim), 0.0f, 1.0f);
    uint8_t bg_r = (uint8_t)(14.0f + 12.0f * f);
    uint8_t bg_g = (uint8_t)(21.0f + 22.0f * f);
    uint8_t bg_b = (uint8_t)(38.0f + 36.0f * f);
    uint8_t bd_a = (uint8_t)(26.0f + 54.0f * f);
    ac_aa_rrect(fb, lx, ry, lw, row_h, 18.0f,
                ac_argb(215, bg_r, bg_g, bg_b), 1.0f, ac_argb(bd_a, 140, 205, 255));

    /* Accent right strip on focused item */
    if (f > 0.1f) {
      ac_aa_rrect(fb, lright - 8.0f, ry + 18.0f, 5.0f, row_h - 36.0f, 2.5f,
                  ac_argb((uint8_t)(255.0f * f), 56, 205, 255), 0.0f, 0);
    }

    /* Value badge on the left side of card */
    float vw_pill = ac_measure_text(ft, AC_FONT_B_18, rows[i].val) + 34.0f;
    if (vw_pill < 130.0f) vw_pill = 130.0f;
    ac_aa_rrect(fb, lx + 22.0f, ry + (row_h - 40.0f) * 0.5f, vw_pill, 40.0f, 12.0f,
                rows[i].val_bg, 1.0f, ac_argb(45, 255, 255, 255));
    ac_draw_text_center(fb, ft, AC_FONT_B_18, lx + 22.0f + vw_pill * 0.5f,
                        ry + (row_h - 40.0f) * 0.5f + 10.0f, rows[i].val_fg, rows[i].val);

    /* Arabic Title & Subtitle aligned right */
    ac_draw_text_right(fb, ft, AC_FONT_B_22, lright - 26.0f, ry + 18.0f,
                       ac_argb(255, 244, 248, 255), rows[i].title);
    ac_draw_text_right(fb, ft, AC_FONT_R_16, lright - 26.0f, ry + 56.0f,
                       ac_argb(255, 152, 174, 204), rows[i].sub);
  }

  /* === 3. RIGHT PANEL — HERO SCANNABLE QR SHOWCASE CARD (x=1178..1836, y=158..934) === */
  const float qx = 1178.0f;
  const float qy = 158.0f;
  const float qw = 658.0f;
  const float qh = 776.0f;
  const float qcx = qx + qw * 0.5f;

  ac_aa_rrect(fb, qx, qy, qw, qh, 28.0f,
              ac_argb(228, 12, 20, 38), 2.0f, ac_argb(120, 48, 175, 255));

  /* Mode switcher tabs at top of QR card (5 modes: Cloud, Web 8580, Port 8080, VLC, HLS) */
  static const char *const tab_labels[5] = {"Cloud", "Web 8580", "Port 8080", "VLC App", "Apple HLS"};
  float tab_w = 112.0f;
  float tab_gap = 8.0f;
  float tabs_total = tab_w * 5.0f + tab_gap * 4.0f;
  float tx0 = qcx - tabs_total * 0.5f;
  for (int t = 0; t < 5; t++) {
    int active = (t == rp->qr_mode);
    float tx = tx0 + (float)t * (tab_w + tab_gap);
    ac_aa_rrect(fb, tx, qy + 24.0f, tab_w, 40.0f, 12.0f,
                active ? (t == AC_QR_CLOUD ? ac_argb(245, 22, 163, 74) : ac_argb(245, 0, 118, 224))
                       : ac_argb(180, 22, 32, 54),
                1.0f, active ? ac_argb(200, 134, 239, 172) : ac_argb(35, 255, 255, 255));
    ac_draw_text_center(fb, ft, AC_FONT_R_16, tx + tab_w * 0.5f, qy + 35.0f,
                        active ? ac_argb(255, 255, 255, 255) : ac_argb(255, 150, 170, 198),
                        tab_labels[t]);
  }

  /* Arabic scan heading */
  ac_draw_text_center(fb, ft, AC_FONT_B_26, qcx, qy + 82.0f, ac_argb(255, 244, 249, 255), AR_SCAN_TITLE);
  ac_draw_text_center(fb, ft, AC_FONT_R_16, qcx, qy + 120.0f,
                      rp->qr_mode == AC_QR_CLOUD ? ac_argb(255, 134, 239, 172) : ac_argb(255, 130, 198, 255),
                      ac_qr_mode_badge_en(rp->qr_mode));

  /* Crisp 388x388 White Rounded Square with ISO QR Code */
  int qr_box = 388;
  int qr_bx = (int)(qcx - (float)qr_box * 0.5f);
  int qr_by = (int)(qy + 154.0f);
  ac_aa_rrect(fb, (float)(qr_bx - 8), (float)(qr_by - 8), (float)(qr_box + 16), (float)(qr_box + 16),
              26.0f, rp->qr_mode == AC_QR_CLOUD ? ac_argb(46, 34, 197, 94) : ac_argb(38, 56, 198, 255), 0.0f, 0);
  ac_aa_rrect(fb, (float)qr_bx, (float)qr_by, (float)qr_box, (float)qr_box,
              22.0f, ac_argb(255, 255, 255, 255), 0.0f, 0);
  if (rp->qr && rp->qr->size > 0) {
    ac_draw_qr(fb, rp->qr, qr_bx, qr_by, qr_box);
  } else {
    ac_draw_text_center(fb, ft, AC_FONT_B_22, qcx, (float)(qr_by + qr_box / 2 - 12),
                        ac_argb(255, 40, 50, 70), "Waiting for Network...");
  }

  /* Direct readable URL pill under QR (auto-scales font for long HTTPS domains) */
  const char *show_url = (rp->qr_url && rp->qr_url[0]) ? rp->qr_url : "https://ps4-aircast-production.up.railway.app";
  ac_aa_rrect(fb, qx + 26.0f, qy + 566.0f, qw - 52.0f, 52.0f, 14.0f,
              ac_argb(230, 7, 13, 26), 1.5f,
              rp->qr_mode == AC_QR_CLOUD ? ac_argb(120, 34, 197, 94) : ac_argb(90, 56, 189, 248));
  int url_font = AC_FONT_B_22;
  float url_y = qy + 580.0f;
  if (ac_measure_text(ft, AC_FONT_B_22, show_url) > qw - 76.0f) {
    url_font = AC_FONT_B_18;
    url_y = qy + 582.0f;
  }
  if (ac_measure_text(ft, url_font, show_url) > qw - 76.0f) {
    url_font = AC_FONT_R_16;
    url_y = qy + 584.0f;
  }
  ac_draw_text_center(fb, ft, url_font, qcx, url_y, ac_argb(255, 118, 224, 255), show_url);

  /* Live Telemetry Mini-Grid (2 clean cells: Cloud/Ports & Live Encoder/Hit Counter) */
  float gy = qy + 634.0f;
  float gw = (qw - 84.0f) * 0.5f;
  char c1[64], c2[64];
  uint32_t c1_col = ac_argb(255, 218, 232, 250);
  if (rp->qr_mode == AC_QR_CLOUD) {
    if (st->rtmp_connected) {
      snprintf(c1, sizeof(c1), "Cloud: LIVE (Railway)");
      c1_col = ac_argb(255, 110, 242, 165);
    } else if (st->rtmp_active) {
      if (st->rtmp_diag[0]) snprintf(c1, sizeof(c1), "Cloud: %.28s", st->rtmp_diag);
      else snprintf(c1, sizeof(c1), "Cloud: Connecting...");
      c1_col = ac_argb(255, 255, 206, 92);
    } else {
      snprintf(c1, sizeof(c1), "Cloud: Offline");
      c1_col = ac_argb(255, 255, 120, 130);
    }
  } else if (st->alt_port) {
    snprintf(c1, sizeof(c1), "Ports: %u / %u", (unsigned)(st->port ? st->port : 8580), (unsigned)st->alt_port);
  } else {
    snprintf(c1, sizeof(c1), "IP: %.36s:%u", st->lan_ip[0] ? st->lan_ip : "---", (unsigned)(st->port ? st->port : 8580));
  }
  snprintf(c2, sizeof(c2), "%dp%d · %lluf · Aud:%llu",
           st->height ? st->height : 720, st->fps ? st->fps : 60,
           (unsigned long long)st->frames, (unsigned long long)st->audio_packets);

  ac_aa_rrect(fb, qx + 36.0f, gy, gw, 50.0f, 12.0f, ac_argb(180, 18, 28, 50), 1.0f, ac_argb(35, 255, 255, 255));
  ac_draw_text_center(fb, ft, AC_FONT_R_19, qx + 36.0f + gw * 0.5f, gy + 14.0f, c1_col, c1);

  ac_aa_rrect(fb, qx + 48.0f + gw, gy, gw, 50.0f, 12.0f, ac_argb(180, 18, 28, 50), 1.0f, ac_argb(35, 255, 255, 255));
  ac_draw_text_center(fb, ft, AC_FONT_R_19, qx + 48.0f + gw * 1.5f, gy + 14.0f, ac_argb(255, 126, 240, 188), c2);

  /* Bottom helper note inside QR card */
  ac_draw_text_center(fb, ft, AC_FONT_R_16, qcx, qy + 706.0f, ac_argb(255, 142, 166, 198),
                      rp->qr_mode == AC_QR_CLOUD ? AR_SCAN_SUB_CLOUD : AR_SCAN_SUB);

  /* === 4. BOTTOM CONTROLLER HINT BAR (y = 990..1052) === */
  char bar[384];
  const char *ok_btn = rp->enter_cross ? "[X]" : "[O]";
  const char *bk_btn = rp->enter_cross ? "[O]" : "[X]";
  snprintf(bar, sizeof(bar),
           "%s %s    |    [L1/R1] %s    |    [PS] %s    |    %s %s",
           ok_btn, AR_HINT_SELECT, AR_HINT_QR, AR_HINT_PS, bk_btn, AR_HINT_EXIT);
  ac_draw_text_center(fb, ft, AC_FONT_R_19, (float)AC_W * 0.5f, 1004.0f, ac_argb(255, 178, 198, 224), bar);

  /* === 5. TOAST NOTIFICATION BANNER === */
  if (rp->toast && rp->toast[0] && rp->toast_alpha > 0.02f) {
    float tw = ac_measure_text(ft, AC_FONT_B_22, rp->toast) + 64.0f;
    if (tw < 380.0f) tw = 380.0f;
    float tx = ((float)AC_W - tw) * 0.5f;
    float ty = 900.0f - (1.0f - rp->toast_alpha) * 18.0f;
    uint8_t a = (uint8_t)(240.0f * rp->toast_alpha);
    ac_aa_rrect(fb, tx, ty, tw, 58.0f, 29.0f,
                ac_argb(a, 10, 48, 86), 1.5f, ac_argb(a, 72, 210, 255));
    ac_draw_text_center(fb, ft, AC_FONT_B_22, (float)AC_W * 0.5f, ty + 16.0f,
                        ac_argb((uint8_t)(255.0f * rp->toast_alpha), 245, 252, 255), rp->toast);
  }
}

static void ac_render_loading_frame(uint32_t *fb, const uint32_t *bg, const ac_fonts_t *ft,
                                    const char *version, const char *title_ar,
                                    const char *sub_ar, const char *stage_en) {
  memcpy(fb, bg, (size_t)AC_W * AC_H * 4u);
  const float cx = (float)AC_W * 0.5f;
  const float cw = 980.0f, ch = 360.0f;
  const float x0 = cx - cw * 0.5f, y0 = ((float)AC_H - ch) * 0.5f;

  ac_aa_rrect(fb, x0, y0, cw, ch, 28.0f,
              ac_argb(232, 12, 22, 42), 2.0f, ac_argb(145, 56, 189, 248));
  ac_draw_brand_emblem(fb, cx - 27.0f, y0 + 38.0f, 54.0f);

  char hdr[64];
  snprintf(hdr, sizeof(hdr), "PS4 AirCast  v%s", version ? version : "01.07");
  ac_draw_text_center(fb, ft, AC_FONT_B_26, cx, y0 + 112.0f, ac_argb(255, 130, 218, 255), hdr);

  if (title_ar && title_ar[0]) {
    ac_draw_text_center(fb, ft, AC_FONT_B_34, cx, y0 + 166.0f, ac_argb(255, 245, 250, 255), title_ar);
  }
  if (sub_ar && sub_ar[0]) {
    ac_draw_text_center(fb, ft, AC_FONT_R_19, cx, y0 + 226.0f, ac_argb(255, 168, 192, 224), sub_ar);
  }
  if (stage_en && stage_en[0]) {
    ac_aa_rrect(fb, cx - 260.0f, y0 + 276.0f, 520.0f, 44.0f, 22.0f,
                ac_argb(210, 14, 42, 76), 1.0f, ac_argb(120, 64, 190, 255));
    ac_draw_text_center(fb, ft, AC_FONT_B_18, cx, y0 + 288.0f, ac_argb(255, 145, 230, 255), stage_en);
  }
}

#endif /* PS4_AIRCAST_UI_H */
