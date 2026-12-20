// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef PS4_AIRCAST_GFX_H
#define PS4_AIRCAST_GFX_H

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "aircast_strings_ar.h"

#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wsign-conversion"
#pragma GCC diagnostic ignored "-Wdouble-promotion"
#endif
#include "stb_truetype.h"
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

#define AC_W 1920
#define AC_H 1080

static inline uint32_t ac_argb(uint8_t a, uint8_t r, uint8_t g, uint8_t b) {
  return ((uint32_t)a << 24) | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}

static inline uint32_t ac_rgb(uint8_t r, uint8_t g, uint8_t b) {
  return 0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}

static inline float ac_clampf(float v, float lo, float hi) {
  return v < lo ? lo : (v > hi ? hi : v);
}

static inline void ac_blend_px(uint32_t *dst, uint8_t sr, uint8_t sg, uint8_t sb, uint8_t sa) {
  if (sa == 0) return;
  if (sa == 255) { *dst = ac_rgb(sr, sg, sb); return; }
  uint32_t d = *dst;
  uint32_t dr = (d >> 16) & 0xFFu;
  uint32_t dg = (d >> 8) & 0xFFu;
  uint32_t db = d & 0xFFu;
  uint32_t ia = 255u - sa;
  uint32_t or_ = (sr * sa + dr * ia + 127u) / 255u;
  uint32_t og = (sg * sa + dg * ia + 127u) / 255u;
  uint32_t ob = (sb * sa + db * ia + 127u) / 255u;
  *dst = 0xFF000000u | (or_ << 16) | (og << 8) | ob;
}

static inline void ac_plot_aa(uint32_t *fb, int x, int y, uint32_t col, float cov) {
  if ((unsigned)x >= AC_W || (unsigned)y >= AC_H || cov <= 0.002f) return;
  if (cov > 1.0f) cov = 1.0f;
  uint8_t a = (uint8_t)(((col >> 24) & 0xFFu) * cov + 0.5f);
  ac_blend_px(&fb[y * AC_W + x], (uint8_t)((col >> 16) & 0xFFu),
              (uint8_t)((col >> 8) & 0xFFu), (uint8_t)(col & 0xFFu), a);
}

static inline float ac_sdf_rrect(float px, float py, float cx, float cy, float hx, float hy, float r) {
  float qx = fabsf(px - cx) - (hx - r);
  float qy = fabsf(py - cy) - (hy - r);
  float ox = qx > 0.0f ? qx : 0.0f;
  float oy = qy > 0.0f ? qy : 0.0f;
  float m = qx > qy ? qx : qy;
  return sqrtf(ox * ox + oy * oy) + (m < 0.0f ? m : 0.0f) - r;
}

static void ac_aa_rrect(uint32_t *fb, float x, float y, float w, float h, float r,
                        uint32_t fill, float border_w, uint32_t border_col) {
  if (w <= 0.0f || h <= 0.0f) return;
  if (r > w * 0.5f) r = w * 0.5f;
  if (r > h * 0.5f) r = h * 0.5f;
  int x0 = (int)floorf(x - 1.0f), y0 = (int)floorf(y - 1.0f);
  int x1 = (int)ceilf(x + w + 1.0f), y1 = (int)ceilf(y + h + 1.0f);
  if (x0 < 0) x0 = 0;
  if (y0 < 0) y0 = 0;
  if (x1 > AC_W) x1 = AC_W;
  if (y1 > AC_H) y1 = AC_H;

  float cx = x + w * 0.5f, cy = y + h * 0.5f;
  float hx = w * 0.5f, hy = h * 0.5f;

  uint8_t fa = (uint8_t)((fill >> 24) & 0xFFu);
  uint8_t fr = (uint8_t)((fill >> 16) & 0xFFu);
  uint8_t fg = (uint8_t)((fill >> 8) & 0xFFu);
  uint8_t fbl = (uint8_t)(fill & 0xFFu);

  uint8_t ba = (uint8_t)((border_col >> 24) & 0xFFu);
  uint8_t br = (uint8_t)((border_col >> 16) & 0xFFu);
  uint8_t bg = (uint8_t)((border_col >> 8) & 0xFFu);
  uint8_t bbl = (uint8_t)(border_col & 0xFFu);

  int ix0 = (int)ceilf(x + r + border_w + 1.0f);
  int ix1 = (int)floorf(x + w - r - border_w - 1.0f);
  int iy0 = (int)ceilf(y + border_w + 1.0f);
  int iy1 = (int)floorf(y + h - border_w - 1.0f);

  for (int py = y0; py < y1; py++) {
    uint32_t *row = &fb[py * AC_W];
    float fy = (float)py + 0.5f;
    int fast_y = (py >= iy0 && py < iy1 && ix0 < ix1);
    for (int px = x0; px < x1; px++) {
      if (fast_y && px == ix0) {
        if (fa == 255) {
          uint32_t solid = ac_rgb(fr, fg, fbl);
          for (int k = ix0; k < ix1; k++) row[k] = solid;
        } else if (fa > 0) {
          for (int k = ix0; k < ix1; k++) ac_blend_px(&row[k], fr, fg, fbl, fa);
        }
        px = ix1 - 1;
        continue;
      }
      float d = ac_sdf_rrect((float)px + 0.5f, fy, cx, cy, hx, hy, r);
      if (d > 1.0f) continue;
      if (fa > 0) {
        float fcov = ac_clampf(0.5f - d, 0.0f, 1.0f);
        if (fcov > 0.002f) ac_blend_px(&row[px], fr, fg, fbl, (uint8_t)(fa * fcov + 0.5f));
      }
      if (border_w > 0.0f && ba > 0 && d > -border_w - 1.0f) {
        float outer = ac_clampf(0.5f - d, 0.0f, 1.0f);
        float inner = ac_clampf(0.5f - (d + border_w), 0.0f, 1.0f);
        float bcov = outer - inner;
        if (bcov > 0.002f) ac_blend_px(&row[px], br, bg, bbl, (uint8_t)(ba * bcov + 0.5f));
      }
    }
  }
}

static void ac_aa_disc(uint32_t *fb, float cx, float cy, float r, uint32_t col) {
  int x0 = (int)floorf(cx - r - 1.0f), y0 = (int)floorf(cy - r - 1.0f);
  int x1 = (int)ceilf(cx + r + 1.0f), y1 = (int)ceilf(cy + r + 1.0f);
  if (x0 < 0) x0 = 0;
  if (y0 < 0) y0 = 0;
  if (x1 > AC_W) x1 = AC_W;
  if (y1 > AC_H) y1 = AC_H;
  for (int y = y0; y < y1; y++) {
    float dy = (float)y + 0.5f - cy;
    for (int x = x0; x < x1; x++) {
      float dx = (float)x + 0.5f - cx;
      float d = sqrtf(dx * dx + dy * dy) - r;
      if (d < 1.0f) ac_plot_aa(fb, x, y, col, 0.5f - d);
    }
  }
}

static void ac_aa_ring(uint32_t *fb, float cx, float cy, float r, float sw, uint32_t col) {
  float half = sw * 0.5f;
  int x0 = (int)floorf(cx - r - half - 1.5f), y0 = (int)floorf(cy - r - half - 1.5f);
  int x1 = (int)ceilf(cx + r + half + 1.5f), y1 = (int)ceilf(cy + r + half + 1.5f);
  if (x0 < 0) x0 = 0;
  if (y0 < 0) y0 = 0;
  if (x1 > AC_W) x1 = AC_W;
  if (y1 > AC_H) y1 = AC_H;
  for (int y = y0; y < y1; y++) {
    float dy = (float)y + 0.5f - cy;
    for (int x = x0; x < x1; x++) {
      float dx = (float)x + 0.5f - cx;
      float d = fabsf(sqrtf(dx * dx + dy * dy) - r) - half;
      if (d < 1.0f) ac_plot_aa(fb, x, y, col, 0.5f - d);
    }
  }
}

static void ac_draw_brand_emblem(uint32_t *fb, float x, float y, float sz) {
  float cx = x + sz * 0.5f;
  float cy = y + sz * 0.5f;
  ac_aa_rrect(fb, x, y, sz, sz, sz * 0.28f, ac_argb(255, 0, 112, 209), 1.5f, ac_argb(140, 80, 210, 255));
  ac_aa_ring(fb, cx, cy, sz * 0.34f, sz * 0.065f, ac_argb(130, 140, 230, 255));
  ac_aa_ring(fb, cx, cy, sz * 0.22f, sz * 0.075f, ac_argb(220, 220, 248, 255));
  ac_aa_disc(fb, cx, cy, sz * 0.11f, ac_argb(255, 255, 255, 255));
}

/* Pre-render deep PlayStation midnight navy + cyan/blue ambient backdrop */
static void ac_render_static_bg(uint32_t *bg) {
  for (int y = 0; y < AC_H; y++) {
    uint32_t *row = &bg[y * AC_W];
    float ny = (float)y / (float)AC_H;
    for (int x = 0; x < AC_W; x++) {
      float nx = (float)x / (float)AC_W;
      /* Base dark midnight gradient */
      float r = 7.0f + 5.0f * (1.0f - ny);
      float g = 11.0f + 9.0f * (1.0f - ny);
      float b = 22.0f + 16.0f * (1.0f - ny);

      /* Top-left PlayStation blue glow */
      float dx1 = (nx - 0.18f) * 1.6f;
      float dy1 = (ny - 0.14f);
      float g1 = expf(-(dx1 * dx1 + dy1 * dy1) * 3.8f);
      r += g1 * 8.0f;
      g += g1 * 48.0f;
      b += g1 * 115.0f;

      /* Right QR showcase cyan/violet aura */
      float dx2 = (nx - 0.80f) * 1.5f;
      float dy2 = (ny - 0.48f);
      float g2 = expf(-(dx2 * dx2 + dy2 * dy2) * 4.5f);
      r += g2 * 10.0f;
      g += g2 * 56.0f;
      b += g2 * 96.0f;

      /* Subtle bottom-left violet depth */
      float dx3 = (nx - 0.10f) * 1.4f;
      float dy3 = (ny - 0.92f);
      float g3 = expf(-(dx3 * dx3 + dy3 * dy3) * 4.2f);
      r += g3 * 24.0f;
      g += g3 * 16.0f;
      b += g3 * 64.0f;

      if (r > 255.0f) r = 255.0f;
      if (g > 255.0f) g = 255.0f;
      if (b > 255.0f) b = 255.0f;
      row[x] = ac_rgb((uint8_t)r, (uint8_t)g, (uint8_t)b);
    }
  }
  /* Subtle large decorative broadcast wave rings on far right */
  ac_aa_ring(bg, 1510.0f, 520.0f, 440.0f, 1.5f, ac_argb(18, 80, 190, 255));
  ac_aa_ring(bg, 1510.0f, 520.0f, 540.0f, 1.5f, ac_argb(12, 80, 190, 255));
  /* Crisp header & footer dividers */
  for (int x = 80; x < AC_W - 80; x++) {
    ac_blend_px(&bg[132 * AC_W + x], 160, 200, 255, 22);
    ac_blend_px(&bg[972 * AC_W + x], 160, 200, 255, 22);
  }
}

/* ============================================================================
 * Glyph Atlas Cache (ASCII + exact shaped Arabic codepoints)
 * ============================================================================ */

enum {
  AC_FONT_B_34 = 0,
  AC_FONT_B_26 = 1,
  AC_FONT_B_22 = 2,
  AC_FONT_B_18 = 3,
  AC_FONT_R_22 = 4,
  AC_FONT_R_19 = 5,
  AC_FONT_R_16 = 6,
  AC_FONT_COUNT = 7
};

#define AC_MAX_GLYPHS (95 + AIRCAST_EXTRA_CP_COUNT + 8)

typedef struct {
  uint32_t cp;
  int w, h, xoff, yoff;
  float adv;
  uint8_t *bmp;
} ac_glyph_t;

typedef struct {
  int ascent;
  int line_h;
  int count;
  ac_glyph_t glyphs[AC_MAX_GLYPHS];
} ac_font_face_t;

typedef struct {
  unsigned char *reg_ttf;
  unsigned char *bold_ttf;
  ac_font_face_t faces[AC_FONT_COUNT];
  int ready;
} ac_fonts_t;

static unsigned char *ac_load_file(const char *path) {
  FILE *f = fopen(path, "rb");
  if (!f) return NULL;
  if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
  long sz = ftell(f);
  if (sz <= 0 || sz > 8 * 1024 * 1024) { fclose(f); return NULL; }
  rewind(f);
  unsigned char *buf = (unsigned char *)malloc((size_t)sz);
  if (!buf) { fclose(f); return NULL; }
  if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) { free(buf); fclose(f); return NULL; }
  fclose(f);
  return buf;
}

static int ac_bake_one(ac_font_face_t *face, const stbtt_fontinfo *fi, float scale, uint32_t cp) {
  if (face->count >= AC_MAX_GLYPHS) return -1;
  ac_glyph_t *g = &face->glyphs[face->count++];
  memset(g, 0, sizeof(*g));
  g->cp = cp;
  int gi = stbtt_FindGlyphIndex(fi, (int)cp);
  int adv = 0, lsb = 0;
  stbtt_GetGlyphHMetrics(fi, gi, &adv, &lsb);
  g->adv = (float)adv * scale;
  int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
  stbtt_GetGlyphBitmapBox(fi, gi, scale, scale, &x0, &y0, &x1, &y1);
  int w = x1 - x0, h = y1 - y0;
  if (w > 0 && h > 0) {
    g->bmp = (uint8_t *)malloc((size_t)(w * h));
    if (g->bmp) {
      stbtt_MakeGlyphBitmap(fi, g->bmp, w, h, w, scale, scale, gi);
      g->w = w; g->h = h; g->xoff = x0; g->yoff = y0;
    }
  }
  return 0;
}

static int ac_bake_face(ac_font_face_t *face, const unsigned char *ttf, float px) {
  stbtt_fontinfo fi;
  if (!stbtt_InitFont(&fi, ttf, stbtt_GetFontOffsetForIndex(ttf, 0))) return -1;
  float scale = stbtt_ScaleForPixelHeight(&fi, px);
  int asc = 0, desc = 0, gap = 0;
  stbtt_GetFontVMetrics(&fi, &asc, &desc, &gap);
  face->ascent = (int)roundf((float)asc * scale);
  face->line_h = (int)roundf((float)(asc - desc + gap) * scale);
  face->count = 0;
  for (uint32_t cp = 0x20; cp <= 0x7E; cp++) ac_bake_one(face, &fi, scale, cp);
  for (int i = 0; i < AIRCAST_EXTRA_CP_COUNT; i++) ac_bake_one(face, &fi, scale, k_aircast_extra_cps[i]);
  return 0;
}

static int ac_fonts_init(ac_fonts_t *ft, const char *reg_path, const char *bold_path) {
  memset(ft, 0, sizeof(*ft));
  ft->reg_ttf = ac_load_file(reg_path);
  ft->bold_ttf = ac_load_file(bold_path);
  if (!ft->reg_ttf || !ft->bold_ttf) return -1;
  static const struct { int id; int bold; float px; } specs[AC_FONT_COUNT] = {
      {AC_FONT_B_34, 1, 34.0f},
      {AC_FONT_B_26, 1, 26.0f},
      {AC_FONT_B_22, 1, 22.0f},
      {AC_FONT_B_18, 1, 18.0f},
      {AC_FONT_R_22, 0, 22.0f},
      {AC_FONT_R_19, 0, 19.0f},
      {AC_FONT_R_16, 0, 16.0f},
  };
  for (int i = 0; i < AC_FONT_COUNT; i++) {
    const unsigned char *ttf = specs[i].bold ? ft->bold_ttf : ft->reg_ttf;
    if (ac_bake_face(&ft->faces[specs[i].id], ttf, specs[i].px) != 0) return -1;
  }
  ft->ready = 1;
  return 0;
}

static uint32_t ac_utf8_next(const char **sp) {
  const unsigned char *s = (const unsigned char *)(*sp);
  if (*s == 0) return 0;
  if (*s < 0x80) { (*sp)++; return *s; }
  if ((*s & 0xE0) == 0xC0 && s[1]) {
    uint32_t cp = ((uint32_t)(s[0] & 0x1F) << 6) | (uint32_t)(s[1] & 0x3F);
    *sp += 2;
    return cp;
  }
  if ((*s & 0xF0) == 0xE0 && s[1] && s[2]) {
    uint32_t cp = ((uint32_t)(s[0] & 0x0F) << 12) | ((uint32_t)(s[1] & 0x3F) << 6) | (uint32_t)(s[2] & 0x3F);
    *sp += 3;
    return cp;
  }
  (*sp)++;
  return '?';
}

static const ac_glyph_t *ac_find_glyph(const ac_font_face_t *face, uint32_t cp) {
  if (cp >= 0x20 && cp <= 0x7E) return &face->glyphs[cp - 0x20];
  /* Binary search in sorted extra glyphs (index 95..count-1) */
  int lo = 95, hi = face->count - 1;
  while (lo <= hi) {
    int mid = lo + (hi - lo) / 2;
    if (face->glyphs[mid].cp == cp) return &face->glyphs[mid];
    if (face->glyphs[mid].cp < cp) lo = mid + 1;
    else hi = mid - 1;
  }
  return &face->glyphs['?' - 0x20];
}

static float ac_measure_text(const ac_fonts_t *ft, int font_id, const char *text) {
  if (!ft || !ft->ready || !text) return 0.0f;
  const ac_font_face_t *face = &ft->faces[font_id];
  float w = 0.0f;
  const char *p = text;
  while (*p) w += ac_find_glyph(face, ac_utf8_next(&p))->adv;
  return w;
}

static void ac_draw_text(uint32_t *fb, const ac_fonts_t *ft, int font_id,
                         float x, float y, uint32_t col, const char *text, float max_w) {
  if (!ft || !ft->ready || !text) return;
  const ac_font_face_t *face = &ft->faces[font_id];
  uint8_t ca = (uint8_t)((col >> 24) & 0xFFu);
  uint8_t cr = (uint8_t)((col >> 16) & 0xFFu);
  uint8_t cg = (uint8_t)((col >> 8) & 0xFFu);
  uint8_t cb = (uint8_t)(col & 0xFFu);
  if (ca == 0) return;

  float pen_x = x;
  int baseline = (int)roundf(y) + face->ascent;
  const char *p = text;
  while (*p) {
    const ac_glyph_t *g = ac_find_glyph(face, ac_utf8_next(&p));
    if (max_w > 0.0f && (pen_x - x) + g->adv > max_w) break;
    if (g->bmp && g->w > 0 && g->h > 0) {
      int gx0 = (int)roundf(pen_x) + g->xoff;
      int gy0 = baseline + g->yoff;
      for (int row = 0; row < g->h; row++) {
        int dy = gy0 + row;
        if ((unsigned)dy >= AC_H) continue;
        uint32_t *dst_row = &fb[dy * AC_W];
        const uint8_t *src_row = &g->bmp[row * g->w];
        for (int ci = 0; ci < g->w; ci++) {
          uint8_t gv = src_row[ci];
          if (!gv) continue;
          int dx = gx0 + ci;
          if ((unsigned)dx >= AC_W) continue;
          uint8_t a = (ca == 255) ? gv : (uint8_t)((gv * ca + 127u) / 255u);
          ac_blend_px(&dst_row[dx], cr, cg, cb, a);
        }
      }
    }
    pen_x += g->adv;
  }
}

static void ac_draw_text_right(uint32_t *fb, const ac_fonts_t *ft, int font_id,
                               float right_x, float y, uint32_t col, const char *text) {
  float w = ac_measure_text(ft, font_id, text);
  ac_draw_text(fb, ft, font_id, right_x - w, y, col, text, 0.0f);
}

static void ac_draw_text_center(uint32_t *fb, const ac_fonts_t *ft, int font_id,
                                float center_x, float y, uint32_t col, const char *text) {
  float w = ac_measure_text(ft, font_id, text);
  ac_draw_text(fb, ft, font_id, center_x - w * 0.5f, y, col, text, 0.0f);
}

/* ============================================================================
 * ISO/IEC 18004 QR Code Encoder (Versions 2/3 ECC-M & Version 4 ECC-L, up to 78 ASCII bytes)
 * ============================================================================ */

typedef struct {
  int size; /* 25, 29, or 33; 0 if invalid */
  uint8_t mod[33][33];
} ac_qr_t;

static int ac_qr_encode(const char *text, ac_qr_t *out) {
  memset(out, 0, sizeof(*out));
  if (!text) return -1;
  size_t len = strlen(text);
  if (len == 0 || len > 78) return -1;
  for (size_t i = 0; i < len; i++) {
    if ((unsigned char)text[i] > 127) return -1;
  }
  int ver, size, dc, ec, ap, ecc_bits;
  if (len <= 26) {
    ver = 2; size = 25; dc = 28; ec = 16; ap = 18; ecc_bits = 0; /* ECC-M */
  } else if (len <= 42) {
    ver = 3; size = 29; dc = 44; ec = 26; ap = 22; ecc_bits = 0; /* ECC-M */
  } else {
    ver = 4; size = 33; dc = 80; ec = 20; ap = 26; ecc_bits = 1; /* ECC-L (1 RS block) */
  }
  (void)ver;

  uint8_t exp_t[512], log_t[256];
  int v = 1;
  for (int i = 0; i < 255; i++) {
    exp_t[i] = (uint8_t)v;
    log_t[v] = (uint8_t)i;
    v = (v << 1) ^ ((v & 128) ? 0x11d : 0);
  }
  for (int i = 255; i < 512; i++) exp_t[i] = exp_t[i - 255];

  uint8_t gen[32] = {1};
  int glen = 1;
  for (int i = 0; i < ec; i++) {
    uint8_t ng[32];
    memset(ng, 0, sizeof(ng));
    for (int j = 0; j < glen; j++) {
      ng[j] ^= gen[j];
      if (gen[j]) ng[j + 1] ^= exp_t[log_t[gen[j]] + i];
    }
    memcpy(gen, ng, (size_t)(glen + 1));
    glen++;
  }

  uint8_t bits[768];
  int blen = 0;
  #define QR_PUSH(val, n) do { for (int _b = (n) - 1; _b >= 0; _b--) bits[blen++] = (uint8_t)(((val) >> _b) & 1); } while (0)
  QR_PUSH(4, 4);
  QR_PUSH((int)len, 8);
  for (size_t i = 0; i < len; i++) QR_PUSH((unsigned char)text[i], 8);
  for (int i = 0; i < 4 && blen < dc * 8; i++) bits[blen++] = 0;
  while (blen & 7) bits[blen++] = 0;
  #undef QR_PUSH

  uint8_t cw[112];
  int dlen = 0;
  for (int i = 0; i < blen; i += 8) {
    uint8_t b = 0;
    for (int j = 0; j < 8; j++) b = (uint8_t)((b << 1) | bits[i + j]);
    cw[dlen++] = b;
  }
  static const uint8_t pad[2] = {0xec, 0x11};
  for (int i = 0; dlen < dc; i++) cw[dlen++] = pad[i & 1];

  uint8_t rem[32];
  memset(rem, 0, sizeof(rem));
  for (int i = 0; i < dc; i++) {
    uint8_t f = cw[i] ^ rem[0];
    for (int j = 0; j < ec - 1; j++) rem[j] = rem[j + 1];
    rem[ec - 1] = 0;
    if (f) {
      for (int j = 0; j < ec; j++) {
        if (gen[j + 1]) rem[j] ^= exp_t[log_t[f] + log_t[gen[j + 1]]];
      }
    }
  }
  for (int i = 0; i < ec; i++) cw[dc + i] = rem[i];

  uint8_t base[33][33], res[33][33];
  memset(base, 0, sizeof(base));
  memset(res, 0, sizeof(res));

  #define QR_SET(r, c, val) do { if ((r) >= 0 && (r) < size && (c) >= 0 && (c) < size) { base[r][c] = (uint8_t)((val) ? 1 : 0); res[r][c] = 1; } } while (0)
  int finders[3][2] = {{0, 0}, {0, size - 7}, {size - 7, 0}};
  for (int f = 0; f < 3; f++) {
    for (int dr = -1; dr <= 7; dr++) {
      for (int dc0 = -1; dc0 <= 7; dc0++) {
        int d = abs(dr - 3) > abs(dc0 - 3) ? abs(dr - 3) : abs(dc0 - 3);
        QR_SET(finders[f][0] + dr, finders[f][1] + dc0, d != 2 && d != 4);
      }
    }
  }
  for (int dr = -2; dr <= 2; dr++) {
    for (int dc0 = -2; dc0 <= 2; dc0++) {
      int d = abs(dr) > abs(dc0) ? abs(dr) : abs(dc0);
      QR_SET(ap + dr, ap + dc0, d != 1);
    }
  }
  for (int i = 8; i < size - 8; i++) {
    QR_SET(6, i, !(i & 1));
    QR_SET(i, 6, !(i & 1));
  }
  QR_SET(size - 8, 8, 1);
  #undef QR_SET

  for (int i = 0; i < 9; i++) {
    if (i != 6) { res[8][i] = 1; res[i][8] = 1; }
  }
  for (int i = 0; i < 8; i++) { res[8][size - 1 - i] = 1; res[size - 1 - i][8] = 1; }

  int bi = 0, dir = -1, total_bits = (dc + ec) * 8;
  for (int col = size - 1; col > 0; col -= 2) {
    if (col == 6) col--;
    for (int step = 0; step < size; step++) {
      int row = dir < 0 ? size - 1 - step : step;
      for (int k = 0; k < 2; k++) {
        int cc = col - k;
        if (!res[row][cc]) {
          base[row][cc] = (bi < total_bits) ? (uint8_t)((cw[bi >> 3] >> (7 - (bi & 7))) & 1) : 0;
          bi++;
        }
      }
    }
    dir = -dir;
  }

  int best_score = 1000000000;
  for (int mask = 0; mask < 8; mask++) {
    uint8_t m[33][33];
    for (int i = 0; i < size; i++) {
      for (int j = 0; j < size; j++) {
        int inv = 0;
        if (!res[i][j]) {
          if (mask == 0) inv = !((i + j) % 2);
          else if (mask == 1) inv = !(i % 2);
          else if (mask == 2) inv = !(j % 3);
          else if (mask == 3) inv = !((i + j) % 3);
          else if (mask == 4) inv = !(((i >> 1) + (j / 3)) % 2);
          else if (mask == 5) inv = ((i * j) % 2 + (i * j) % 3) == 0;
          else if (mask == 6) inv = !(((i * j) % 2 + (i * j) % 3) % 2);
          else inv = !(((i + j) % 2 + (i * j) % 3) % 2);
        }
        m[i][j] = (uint8_t)(base[i][j] ^ inv);
      }
    }
    int data5 = (ecc_bits << 3) | mask;
    int r0 = data5 << 10;
    for (int i = 14; i >= 10; i--) { if ((r0 >> i) & 1) r0 ^= 0x537 << (i - 10); }
    int fmt = ((data5 << 10) | r0) ^ 0x5412;
    for (int i = 0; i < 6; i++) m[i][8] = (uint8_t)((fmt >> i) & 1);
    m[7][8] = (uint8_t)((fmt >> 6) & 1);
    m[8][8] = (uint8_t)((fmt >> 7) & 1);
    m[8][7] = (uint8_t)((fmt >> 8) & 1);
    for (int i = 9; i < 15; i++) m[8][14 - i] = (uint8_t)((fmt >> i) & 1);
    for (int i = 0; i < 8; i++) m[8][size - 1 - i] = (uint8_t)((fmt >> i) & 1);
    for (int i = 8; i < 15; i++) m[size - 15 + i][8] = (uint8_t)((fmt >> i) & 1);

    int sc = 0, dark = 0;
    for (int i = 0; i < size; i++) {
      int r_run = 1, c_run = 1;
      for (int j = 0; j < size; j++) {
        dark += m[i][j];
        if (j) {
          if (m[i][j] == m[i][j - 1]) { r_run++; if (r_run == 5) sc += 3; else if (r_run > 5) sc++; } else r_run = 1;
          if (m[j][i] == m[j - 1][i]) { c_run++; if (c_run == 5) sc += 3; else if (c_run > 5) sc++; } else c_run = 1;
        }
        if (i && j && m[i][j] == m[i - 1][j] && m[i][j] == m[i][j - 1] && m[i][j] == m[i - 1][j - 1]) sc += 3;
      }
    }
    sc += (abs(dark * 20 - size * size * 10) / (size * size)) * 10;
    if (sc < best_score) { best_score = sc; memcpy(out->mod, m, sizeof(m)); }
  }
  out->size = size;
  return 0;
}

static void ac_draw_qr(uint32_t *fb, const ac_qr_t *qr, int box_x, int box_y, int box_size) {
  if (!qr || qr->size <= 0) return;
  /* Crisp 4-module quiet zone guaranteed inside white box */
  int pad = 20;
  int inner = box_size - pad * 2;
  int cell = inner / qr->size;
  if (cell < 4) cell = 4;
  int grid = cell * qr->size;
  int ox = box_x + (box_size - grid) / 2;
  int oy = box_y + (box_size - grid) / 2;
  uint32_t dark = ac_rgb(8, 12, 22);
  for (int r = 0; r < qr->size; r++) {
    for (int c = 0; c < qr->size; c++) {
      if (!qr->mod[r][c]) continue;
      int y0 = oy + r * cell;
      int x0 = ox + c * cell;
      for (int y = y0; y < y0 + cell; y++) {
        if ((unsigned)y >= AC_H) continue;
        uint32_t *row = &fb[y * AC_W];
        for (int x = x0; x < x0 + cell; x++) {
          if ((unsigned)x < AC_W) row[x] = dark;
        }
      }
    }
  }
}

#endif /* PS4_AIRCAST_GFX_H */
