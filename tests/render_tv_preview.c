// Renders the exact PS4 1920x1080 TV UI framebuffer to a raw RGBA/PPM file for visual & QR verification.
#include "launcher/aircast_ui.h"
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv) {
  const char *reg = argc > 1 ? argv[1] : "/home/antigravity/ps4-aircast/assets/font_reg.ttf";
  const char *bold = argc > 2 ? argv[2] : "/home/antigravity/ps4-aircast/assets/font_bold.ttf";
  const char *out_ppm = argc > 3 ? argv[3] : "/tmp/tv_preview.ppm";

  uint32_t *bg = (uint32_t *)malloc((size_t)AC_W * AC_H * 4u);
  uint32_t *fb = (uint32_t *)malloc((size_t)AC_W * AC_H * 4u);
  ac_fonts_t ft;
  if (ac_fonts_init(&ft, reg, bold) != 0) {
    fprintf(stderr, "Font init failed\n");
    return 1;
  }
  ac_render_static_bg(bg);

  ac_state_t st;
  memset(&st, 0, sizeof(st));
  st.live = 1;
  st.width = 1920;
  st.height = 1080;
  st.fps = 60;
  st.target_kbps = 12000;
  st.quality = 1080;
  st.live_kbps = 9840.0;
  st.clients = 1;
  st.ts_clients = 1;
  st.hls_ready = 1;
  st.rtmp_active = 1;
  st.rtmp_connected = 1;
  st.rtmp_configured = 1;
  st.audio_live = 1;
  st.audio_packets = 1840;
  st.port = 8580;
  st.alt_port = 8080;
  st.frames = 1420;
  st.http_hits = 3;
  snprintf(st.lan_ip, sizeof(st.lan_ip), "192.168.1.42");

  const char *url = "https://ps4-aircast-production.up.railway.app";
  ac_qr_t qr;
  if (ac_qr_encode(url, &qr) != 0) {
    fprintf(stderr, "QR encode failed\n");
    return 1;
  }

  ac_render_t rp;
  memset(&rp, 0, sizeof(rp));
  rp.selected = 0;
  rp.sel_anim = 0.0f;
  rp.qr_mode = AC_QR_CLOUD;
  rp.enter_cross = 1;
  rp.audio_plugin_enabled = 1;
  rp.qr = &qr;
  rp.qr_url = url;
  rp.version = "01.10";

  ac_render_frame(fb, bg, &ft, &st, &rp);

  FILE *f = fopen(out_ppm, "wb");
  fprintf(f, "P6\n%d %d\n255\n", AC_W, AC_H);
  unsigned char *rgb = (unsigned char *)malloc((size_t)AC_W * 3u);
  for (int y = 0; y < AC_H; y++) {
    for (int x = 0; x < AC_W; x++) {
      uint32_t px = fb[y * AC_W + x];
      rgb[x * 3 + 0] = (unsigned char)((px >> 16) & 0xFFu);
      rgb[x * 3 + 1] = (unsigned char)((px >> 8) & 0xFFu);
      rgb[x * 3 + 2] = (unsigned char)(px & 0xFFu);
    }
    fwrite(rgb, 1, (size_t)AC_W * 3u, f);
  }
  fclose(f);
  free(rgb);
  free(fb);
  free(bg);
  printf("Rendered %dx%d TV UI preview to %s (QR size=%d)\n", AC_W, AC_H, out_ppm, qr.size);
  return 0;
}
