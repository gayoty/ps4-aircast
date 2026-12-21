// SPDX-License-Identifier: GPL-3.0-or-later
/* PS4 AirCast TV Launcher (OpenOrbis PS4 Homebrew App — Title ID ACST00001)
 *  - Auto-deploys background capture daemon (ps4aircast-daemon.elf),
 *    GoldHEN audio tap plugin (ps4aircast_audio_tap.prx), and Mobile Web UI.
 *  - Launches background daemon via GoldHEN BinLoader (127.0.0.1:9090).
 *  - Renders 1920x1080 60Hz PlayStation UI with large scannable QR code
 *    for iPhone Safari, VLC for iOS, and Native Apple HLS (AirPlay / PiP). */

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

extern int sysctl(const int *, unsigned int, void *, size_t *, const void *, size_t);

#include <orbis/CommonDialog.h>
#include <orbis/ImeDialog.h>
#include <orbis/MsgDialog.h>
#include <orbis/Net.h>
#include <orbis/Pad.h>
#include <orbis/Sysmodule.h>
#include <orbis/SystemService.h>
#include <orbis/UserService.h>
#include <orbis/VideoOut.h>
#include <orbis/libkernel.h>

#include "aircast_ui.h"
#include "aircast_plugins_ini.h"

#ifndef AIRCAST_VERSION
#define AIRCAST_VERSION "01.15"
#endif

#define AC_CLOUD_WEB_URL "https://ps4-aircast-production.up.railway.app"
#define AC_VIDEO_BYTES (AC_W * AC_H * 4)
#define AC_VIDEO_ALIGN 0x200000
#define AC_HTTP_PORT_BASE 8580
#define AC_HTTP_PORT_SCAN 10
#define AC_ENTER_PATH "/data/GoldHEN/ps4aircast_enter"
#define AC_BOOT_TRACE_PATH "/data/pbs/ps4/boot.txt"
#define AC_PROBLEMS_PATH "/data/pbs/ps4/problems.txt"
#define AC_CAPTURE_LOG_PATH "/data/pbs/ps4/capture.txt"
#define AC_PLUGIN_INI_PATH "/data/GoldHEN/plugins.ini"
#define AC_PLUGIN_PRX_DST "/data/GoldHEN/plugins/ps4aircast_audio_tap.prx"
#define AC_AUDIO_OPTOUT_MARK "/data/ps4aircast/audio_optout"

typedef struct {
  int handle;
  int64_t frame;
  OrbisKernelEqueue flip_queue;
  int has_flip_queue;
  void *memory;
  off_t memory_off;
  size_t memory_size;
} ac_video_t;

static ac_video_t g_video = {.handle = -1};

static uint64_t ac_now_ms(void) {
  struct timeval tv;
  gettimeofday(&tv, NULL);
  return (uint64_t)tv.tv_sec * 1000ULL + (uint64_t)(tv.tv_usec / 1000);
}

static int video_init(void) {
  g_video.handle = sceVideoOutOpen(ORBIS_VIDEO_USER_MAIN, ORBIS_VIDEO_OUT_BUS_MAIN, 0, 0);
  if (g_video.handle < 0) return -1;
  g_video.memory_size = (AC_VIDEO_BYTES * 2 + AC_VIDEO_ALIGN - 1) / AC_VIDEO_ALIGN * AC_VIDEO_ALIGN;
  if (sceKernelAllocateDirectMemory(0, sceKernelGetDirectMemorySize(), g_video.memory_size,
                                    AC_VIDEO_ALIGN, 3, &g_video.memory_off) < 0) return -1;
  if (sceKernelMapDirectMemory(&g_video.memory, g_video.memory_size, 0x33, 0,
                               g_video.memory_off, AC_VIDEO_ALIGN) < 0) return -1;
  uint32_t *px = (uint32_t *)g_video.memory;
  for (size_t i = 0; i < (size_t)AC_VIDEO_BYTES * 2 / 4; i++) px[i] = 0xFF070B16u;
  OrbisVideoOutBufferAttribute attr;
  sceVideoOutSetBufferAttribute(&attr, 0x80000000, 1, 0, AC_W, AC_H, AC_W);
  void *buffers[] = {g_video.memory, (char *)g_video.memory + AC_VIDEO_BYTES};
  if (sceVideoOutRegisterBuffers(g_video.handle, 0, buffers, 2, &attr) < 0) return -1;
  if (sceKernelCreateEqueue(&g_video.flip_queue, "aircast flip queue") == 0) {
    sceVideoOutAddFlipEvent(g_video.flip_queue, g_video.handle, 0);
    g_video.has_flip_queue = 1;
  }
  sceVideoOutSetFlipRate(g_video.handle, ORBIS_VIDEO_OUT_FLIP_60HZ);
  return 0;
}

static uint32_t *video_backbuffer(void) {
  return (uint32_t *)((char *)g_video.memory + (g_video.frame % 2) * AC_VIDEO_BYTES);
}

typedef struct {
  int32_t event_num;
  uint8_t is_system_ui_overlaid;
  uint8_t is_in_background_execution;
  uint8_t is_cpu_mode_7cpu_normal;
  uint8_t is_game_live_streaming_on_air;
  uint8_t is_out_of_vr_play_area;
  uint8_t pad[119];
} ac_sys_status_t;
typedef int32_t (*ac_sys_get_status_fn)(ac_sys_status_t *);

static void video_present_ram(const uint32_t *ram_fb) {
  int64_t fid = g_video.frame;
  if (ram_fb) memcpy(video_backbuffer(), ram_fb, AC_VIDEO_BYTES);
  if (sceVideoOutSubmitFlip(g_video.handle, (int)(fid % 2), ORBIS_VIDEO_OUT_FLIP_VSYNC, fid) == 0 &&
      g_video.has_flip_queue) {
    for (int tries = 0; tries < 4; tries++) {
      OrbisVideoOutFlipStatus fs;
      memset(&fs, 0, sizeof(fs));
      if (sceVideoOutGetFlipStatus(g_video.handle, &fs) != 0 || fs.flipArg == fid) break;
      OrbisKernelEvent evt;
      int cnt = 0;
      OrbisKernelUseconds to = 50000;
      if (sceKernelWaitEqueue(g_video.flip_queue, &evt, 1, &cnt, &to) != 0) break;
    }
  }
  g_video.frame++;
}

static void video_present(void) { video_present_ram(NULL); }

static int copy_file(const char *src, const char *dst) {
  int in = open(src, O_RDONLY);
  if (in < 0) return -1;
  char tmp[512];
  if (snprintf(tmp, sizeof(tmp), "%s.tmp", dst) >= (int)sizeof(tmp)) {
    close(in);
    return -1;
  }
  int out = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0755);
  if (out < 0) { close(in); return -1; }
  char buf[32768];
  ssize_t n;
  while ((n = read(in, buf, sizeof(buf))) > 0) {
    ssize_t off = 0;
    while (off < n) {
      ssize_t w = write(out, buf + off, (size_t)(n - off));
      if (w <= 0) { close(in); close(out); unlink(tmp); return -1; }
      off += w;
    }
  }
  close(in);
  close(out);
  if (n < 0 || rename(tmp, dst) != 0) { unlink(tmp); return -1; }
  return 0;
}

static void write_enter_assign_file(int enter_cross) {
  int fd = open(AC_ENTER_PATH, O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (fd >= 0) {
    const char *v = enter_cross ? "cross" : "circle";
    (void)write(fd, v, strlen(v));
    close(fd);
    (void)chmod(AC_ENTER_PATH, 0644);
  }
}

static int install_audio_plugin(void) {
  mkdir("/data/GoldHEN", 0755);
  mkdir("/data/GoldHEN/plugins", 0755);
  if (copy_file("/app0/ps4aircast_audio_tap.prx", AC_PLUGIN_PRX_DST) != 0) {
    return -1;
  }
  return ac_plugins_ini_enable_entry(AC_PLUGIN_INI_PATH, AC_PLUGIN_PRX_DST);
}

static int uninstall_audio_plugin(void) {
  int rc = ac_plugins_ini_uninstall(AC_PLUGIN_INI_PATH, AC_PLUGIN_PRX_DST);
  int fd = open(AC_AUDIO_OPTOUT_MARK, O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (fd >= 0) {
    (void)write(fd, "off\n", 4);
    close(fd);
  }
  return rc;
}

static void send_launcher_notify(const char *text) {
  OrbisNotificationRequest req;
  memset(&req, 0, sizeof(req));
  req.type = NotificationRequest;
  req.useIconImageUri = 1;
  req.targetId = -1;
  snprintf(req.message, sizeof(req.message), "%s", text);
  snprintf(req.iconUri, sizeof(req.iconUri), "cxml://psnotification/tex_icon_system");
  (void)sceKernelSendNotificationRequest(0, &req, sizeof(req), 0);
}

/* Returns 1 if user selects YES (Retry), 0 if user selects NO (Exit). */
static int show_retry_dialog(int32_t user_id, const char *text) {
  sceSysmoduleLoadModule(ORBIS_SYSMODULE_MESSAGE_DIALOG);
  if (sceMsgDialogInitialize() < 0) return 0;
  OrbisMsgDialogUserMessageParam umsg;
  memset(&umsg, 0, sizeof(umsg));
  umsg.buttonType = ORBIS_MSG_DIALOG_BUTTON_TYPE_YESNO;
  umsg.msg = text;

  OrbisMsgDialogParam param;
  memset(&param, 0, sizeof(param));
  param.baseParam.size = (uint32_t)sizeof(param.baseParam);
  param.baseParam.magic = (uint32_t)(ORBIS_COMMON_DIALOG_MAGIC_NUMBER + (uint64_t)(uintptr_t)&param.baseParam);
  param.size = sizeof(param);
  param.mode = ORBIS_MSG_DIALOG_MODE_USER_MSG;
  param.userMsgParam = &umsg;
  param.userId = user_id;

  int retry = 0;
  if (sceMsgDialogOpen(&param) >= 0) {
    while (sceMsgDialogUpdateStatus() == ORBIS_COMMON_DIALOG_STATUS_RUNNING) {
      video_present();
      usleep(16667);
    }
    OrbisMsgDialogResult res;
    memset(&res, 0, sizeof(res));
    if (sceMsgDialogGetResult(&res) == 0 && res.buttonId == ORBIS_MSG_DIALOG_BUTTON_ID_YES) {
      retry = 1;
    }
    sceMsgDialogClose();
  }
  sceMsgDialogTerminate();
  return retry;
}

static int ac_ime_prompt(int32_t user_id, const char *title, const char *placeholder,
                         char *out, size_t cap, const uint32_t *ram_fb) {
  if (!out || cap == 0) return -1;
  out[0] = '\0';
  sceSysmoduleLoadModule(ORBIS_SYSMODULE_IME_DIALOG);
  uint16_t title16[64], ph16[64], buf16[256];
  memset(title16, 0, sizeof(title16));
  memset(ph16, 0, sizeof(ph16));
  memset(buf16, 0, sizeof(buf16));
  for (size_t i = 0; title && title[i] && i + 1 < 64; i++) title16[i] = (uint8_t)title[i];
  for (size_t i = 0; placeholder && placeholder[i] && i + 1 < 64; i++) ph16[i] = (uint8_t)placeholder[i];

  OrbisImeDialogSetting p;
  memset(&p, 0, sizeof(p));
  p.userId = user_id;
  p.type = ORBIS_TYPE_DEFAULT;
  p.title = title16;
  p.placeholder = ph16;
  p.inputTextBuffer = buf16;
  p.maxTextLength = 240;
  p.posx = 1920.0f / 2.0f;
  p.posy = 1080.0f / 2.0f;
  p.horizontalAlignment = ORBIS_H_CENTER;
  p.verticalAlignment = ORBIS_V_CENTER;

  if (sceImeDialogInit(&p, NULL) < 0) return -1;
  while (sceImeDialogGetStatus() == ORBIS_DIALOG_STATUS_RUNNING) {
    video_present_ram(ram_fb);
    usleep(16667);
  }
  OrbisDialogResult res;
  memset(&res, 0, sizeof(res));
  sceImeDialogGetResult(&res);
  sceImeDialogTerm();

  if (res.endstatus != ORBIS_DIALOG_OK) return 0;
  size_t o = 0;
  for (size_t i = 0; i < 256 && buf16[i] && o + 1 < cap; i++) {
    if (buf16[i] < 128) out[o++] = (char)buf16[i];
  }
  out[o] = '\0';
  return 1;
}

static int http_request(uint16_t port, const char *method, const char *path,
                        const char *post_body, char *body, size_t body_cap) {
  if (body && body_cap > 0) body[0] = '\0';
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) return -1;
  struct timeval tv = {.tv_sec = 1, .tv_usec = 500000};
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
  struct sockaddr_in a;
  memset(&a, 0, sizeof(a));
  a.sin_family = AF_INET;
  a.sin_port = htons(port);
  inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
  if (connect(fd, (struct sockaddr *)&a, sizeof(a)) != 0) {
    close(fd);
    return -1;
  }
  size_t blen = post_body ? strlen(post_body) : 0;
  char req[512];
  int rn = snprintf(req, sizeof(req),
                    "%s %s HTTP/1.0\r\nHost: 127.0.0.1\r\n"
                    "Content-Type: text/plain\r\nContent-Length: %zu\r\n\r\n",
                    method, path, blen);
  if (rn > 0) (void)send(fd, req, (size_t)rn, 0);
  if (blen > 0) (void)send(fd, post_body, blen, 0);

  char resp[4096];
  size_t got = 0;
  while (got + 1 < sizeof(resp)) {
    ssize_t n = recv(fd, resp + got, sizeof(resp) - 1 - got, 0);
    if (n <= 0) break;
    got += (size_t)n;
  }
  resp[got] = '\0';
  close(fd);
  if (got == 0) return -1;
  const char *sep = strstr(resp, "\r\n\r\n");
  if (body && body_cap > 0) {
    snprintf(body, body_cap, "%s", sep ? sep + 4 : resp);
  }
  return strstr(resp, " 200 ") != NULL ? 0 : -1;
}

static int probe_daemon_port(uint16_t port, int *version_match) {
  if (version_match) *version_match = 1;
  char resp[1536];
  if (http_request(port, "GET", "/aircast/status", NULL, resp, sizeof(resp)) != 0) return 0;
  if (strstr(resp, "\"aircast\":true") == NULL) return 0;
  if (version_match) {
    char needle[64];
    snprintf(needle, sizeof(needle), "\"version\":\"%s\"", AIRCAST_VERSION);
    *version_match = (strstr(resp, needle) != NULL);
  }
  return 1;
}

static uint16_t find_daemon_port(int *version_match) {
  for (uint16_t p = AC_HTTP_PORT_BASE; p < AC_HTTP_PORT_BASE + AC_HTTP_PORT_SCAN; p++) {
    if (probe_daemon_port(p, version_match)) return p;
  }
  return 0;
}

typedef struct {
  int binloader_ok;
  int version_match;
  int copy_elf_rc;
  int copy_elf_errno;
  int loader_port;       /* 9021 or 9090 */
  char loader_mode[16];  /* "elf", "bin", or "bin+elf" */
  int open_errno;
  int connect_errno;
  int send_errno;
  long payload_size;
  long bytes_sent;
  char fw_str[40];
} ac_launch_diag_t;

static void ac_detect_fw_str(char *out, size_t cap) {
  if (!out || cap == 0) return;
  snprintf(out, cap, "unknown");
  OrbisKernelSwVersion sw;
  memset(&sw, 0, sizeof(sw));
  sw.Size = sizeof(sw);
  if (sceKernelGetSystemSwVersion(&sw) == 0 && sw.Version != 0) {
    const char *s = sw.VersionString;
    while (*s == ' ') s++;
    if (*s) {
      snprintf(out, cap, "%s (0x%08x)", s, (unsigned)sw.Version);
    } else {
      snprintf(out, cap, "%x.%02x (0x%08x)",
               (unsigned)((sw.Version >> 24) & 0xffu),
               (unsigned)((sw.Version >> 16) & 0xffu),
               (unsigned)sw.Version);
    }
    return;
  }
  int mib[2] = {1, 38};
  uint32_t ver = 0;
  size_t sz = sizeof(ver);
  if (sysctl(mib, 2, &ver, &sz, NULL, 0) == 0 && ver != 0) {
    snprintf(out, cap, "%x.%02x (0x%08x)",
             (unsigned)((ver >> 24) & 0xffu),
             (unsigned)((ver >> 16) & 0xffu),
             (unsigned)ver);
  }
}

static int file_exists_nonempty(const char *path) {
  struct stat st;
  return (stat(path, &st) == 0 && st.st_size > 0);
}

static int read_last_nonempty_line(const char *path, char *out, size_t cap) {
  if (!out || cap == 0) return 0;
  FILE *f = fopen(path, "r");
  if (!f) return 0;
  char line[256], last[256];
  last[0] = '\0';
  while (fgets(line, sizeof(line), f)) {
    size_t len = strlen(line);
    while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = '\0';
    if (len > 0) snprintf(last, sizeof(last), "%s", line);
  }
  fclose(f);
  if (!last[0]) return 0;
  snprintf(out, cap, "%s", last);
  return 1;
}

static int read_capture_error_line(char *out, size_t cap) {
  if (!out || cap == 0) return 0;
  FILE *f = fopen(AC_CAPTURE_LOG_PATH, "r");
  if (!f) return 0;
  char line[256], best[256] = "", last[256] = "";
  while (fgets(line, sizeof(line), f)) {
    size_t len = strlen(line);
    while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = '\0';
    if (len == 0) continue;
    snprintf(last, sizeof(last), "%s", line);
    if (strstr(line, "failed") || strstr(line, "refused") || strstr(line, "rejected") ||
        strstr(line, "mismatch") || strstr(line, "unexpected") || strstr(line, "active") ||
        strstr(line, "missing") || strstr(line, "WARNING") || strstr(line, "timeout") ||
        strstr(line, "Init attempt")) {
      snprintf(best, sizeof(best), "%s", line);
    }
  }
  fclose(f);
  if (best[0]) { snprintf(out, cap, "%s", best); return 1; }
  if (last[0]) { snprintf(out, cap, "%s", last); return 1; }
  return 0;
}

static int read_problem_detail(char *out, size_t cap, int *is_terminal) {
  if (is_terminal) *is_terminal = 0;
  if (!out || cap == 0) return 0;
  out[0] = '\0';
  FILE *f = fopen(AC_PROBLEMS_PATH, "r");
  if (!f) return 0;
  char line[320], crash[256] = "", problem[256] = "", summary[256] = "";
  while (fgets(line, sizeof(line), f)) {
    size_t len = strlen(line);
    while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = '\0';
    if (strncmp(line, "CRASH ", 6) == 0) {
      snprintf(crash, sizeof(crash), "%s", line);
      if (is_terminal) *is_terminal = 1;
    } else if (strncmp(line, "PROBLEM ", 8) == 0) {
      if (!problem[0] || strstr(line, "sev=fatal") || strstr(line, "sev=fail")) {
        snprintf(problem, sizeof(problem), "%s", line);
      }
    } else if (strncmp(line, "FATAL ", 6) == 0) {
      snprintf(problem, sizeof(problem), "%s", line);
    } else if (strncmp(line, "SUMMARY ", 8) == 0) {
      snprintf(summary, sizeof(summary), "%s", line);
      if (is_terminal) *is_terminal = 1;
    }
  }
  fclose(f);
  if (crash[0]) { snprintf(out, cap, "%s", crash); return 1; }
  if (problem[0]) { snprintf(out, cap, "%s", problem); return 1; }
  if (summary[0]) { snprintf(out, cap, "%s", summary); return 1; }
  return 0;
}

/* Returns: 1 = connected & sent bytes, 0 = connect failed, -1 = file open/stat failed */
static int send_payload_to_port(const char *path, uint16_t port, ac_launch_diag_t *d) {
  int in = open(path, O_RDONLY);
  if (in < 0) {
    d->open_errno = errno;
    return -1;
  }
  off_t end_off = lseek(in, 0, SEEK_END);
  (void)lseek(in, 0, SEEK_SET);
  long fsize = (end_off > 0) ? (long)end_off : 0;
  if (fsize <= 0) {
    close(in);
    d->open_errno = EINVAL;
    return -1;
  }

  int fd = socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) {
    d->connect_errno = errno;
    close(in);
    return 0;
  }
  struct timeval tv = {.tv_sec = 2, .tv_usec = 0};
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

  struct sockaddr_in a;
  memset(&a, 0, sizeof(a));
  a.sin_family = AF_INET;
  a.sin_port = htons(port);
  inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);

  if (connect(fd, (struct sockaddr *)&a, sizeof(a)) != 0) {
    d->connect_errno = errno;
    close(fd);
    close(in);
    return 0;
  }

  d->payload_size = fsize;
  d->bytes_sent = 0;
  d->send_errno = 0;

  char buf[32768];
  ssize_t n;
  while ((n = read(in, buf, sizeof(buf))) > 0) {
    ssize_t off = 0;
    while (off < n) {
      ssize_t w = send(fd, buf + off, (size_t)(n - off), 0);
      if (w < 0 && errno == EINTR) continue;
      if (w <= 0) {
        d->send_errno = errno;
        break;
      }
      off += w;
      d->bytes_sent += (long)w;
    }
    if (d->send_errno) break;
  }
  (void)shutdown(fd, SHUT_WR);
  close(fd);
  close(in);
  return d->bytes_sent > 0 ? 1 : 0;
}

typedef struct {
  uint32_t *ram_fb;
  const uint32_t *bg_buf;
  const ac_fonts_t *fonts;
} ac_boot_ui_t;

static void boot_ui_show(const ac_boot_ui_t *ui, const char *sub_ar, const char *stage_en) {
  if (!ui || !ui->ram_fb || !ui->bg_buf || !ui->fonts) return;
  ac_render_loading_frame(ui->ram_fb, ui->bg_buf, ui->fonts, AIRCAST_VERSION, AR_BOOT_TITLE, sub_ar, stage_en);
  video_present_ram(ui->ram_fb);
}

static uint16_t wait_for_daemon(int max_steps, int *version_match, int *early_failed,
                                const ac_boot_ui_t *ui, const char *label) {
  if (early_failed) *early_failed = 0;
  for (int i = 0; i < max_steps; i++) {
    uint16_t port = find_daemon_port(version_match);
    if (port) return port;
    if ((i & 1) == 1) {
      char tmp[64];
      int term = 0;
      if (read_problem_detail(tmp, sizeof(tmp), &term) && term) {
        if (early_failed) *early_failed = 1;
        return 0;
      }
      char st_line[96] = "";
      (void)read_last_nonempty_line(AC_BOOT_TRACE_PATH, st_line, sizeof(st_line));
      char pill[128];
      int secs = (i + 1) / 4;
      if (st_line[0]) snprintf(pill, sizeof(pill), "%s · %s (%ds)", label ? label : "Boot", st_line, secs);
      else snprintf(pill, sizeof(pill), "%s... (%ds)", label ? label : "Starting engine", secs);
      boot_ui_show(ui, AR_BOOT_SUB_WAIT, pill);
    }
    usleep(250000);
  }
  return 0;
}

static int launch_daemon_smart(ac_launch_diag_t *d, const ac_boot_ui_t *ui) {
  d->binloader_ok = 0;
  d->version_match = 1;
  snprintf(d->loader_mode, sizeof(d->loader_mode), "none");

  boot_ui_show(ui, AR_BOOT_SUB_CONNECT, "Checking live engine (8580)...");
  uint16_t existing = find_daemon_port(&d->version_match);
  if (existing) {
    d->binloader_ok = 1;
    return (int)existing;
  }

  /* Clear stale logs only when launching a fresh daemon instance */
  (void)unlink(AC_BOOT_TRACE_PATH);
  (void)unlink(AC_PROBLEMS_PATH);

  const char *elf_path = "/app0/ps4aircast-daemon.elf";
  const char *bin_path = "/app0/ps4aircast-daemon.bin";

  /* 1. Try elfldr on port 9021 first if running (native PIE ELF loader). */
  int rc9021 = send_payload_to_port(elf_path, 9021, d);
  if (rc9021 == 1) {
    d->binloader_ok = 1;
    d->loader_port = 9021;
    snprintf(d->loader_mode, sizeof(d->loader_mode), "elf");
    int failed = 0;
    uint16_t port = wait_for_daemon(40, &d->version_match, &failed, ui, "elfldr 9021");
    return (int)port;
  }

  /* 2. Try GoldHEN BinLoader on port 9090 with flat .bin bootstrapper FIRST. */
  boot_ui_show(ui, AR_BOOT_SUB_CONNECT, "Sending engine to BinLoader (9090)...");
  int rc9090 = send_payload_to_port(bin_path, 9090, d);
  if (rc9090 == 1) {
    d->binloader_ok = 1;
    d->loader_port = 9090;
    snprintf(d->loader_mode, sizeof(d->loader_mode), "bin");
    int failed = 0;
    /* Wait up to 8.0s first while showing live boot stage progress. */
    uint16_t port = wait_for_daemon(32, &d->version_match, &failed, ui, "BinLoader");
    if (port || failed) return (int)port;

    if (file_exists_nonempty(AC_BOOT_TRACE_PATH) || file_exists_nonempty(AC_PROBLEMS_PATH)) {
      /* Daemon entered main() and is waiting for SceRemotePlay / Avcap — wait up to +12s. */
      port = wait_for_daemon(48, &d->version_match, &failed, ui, "Init Avcap");
      return (int)port;
    }

    /* 3. Completely silent after 8s -> fall back to sending PIE .elf directly to 9090. */
    boot_ui_show(ui, AR_BOOT_SUB_CONNECT, "Trying ELF fallback on BinLoader (9090)...");
    int rcelf = send_payload_to_port(elf_path, 9090, d);
    if (rcelf == 1) {
      snprintf(d->loader_mode, sizeof(d->loader_mode), "bin+elf");
      port = wait_for_daemon(40, &d->version_match, &failed, ui, "ELF 9090");
      return (int)port;
    }
    return 0;
  }

  return 0;
}

/* Minimal JSON helpers */
static const char *j_find(const char *j, const char *key) {
  char pat[64];
  int plen = snprintf(pat, sizeof(pat), "\"%s\"", key);
  if (plen <= 0) return NULL;
  const char *p = j;
  while ((p = strstr(p, pat)) != NULL) {
    p += plen;
    while (*p == ' ' || *p == '\t') p++;
    if (*p == ':') { p++; while (*p == ' ' || *p == '\t') p++; return p; }
  }
  return NULL;
}

static int j_bool(const char *j, const char *key, int def) {
  const char *p = j_find(j, key);
  if (!p) return def;
  if (strncmp(p, "true", 4) == 0) return 1;
  if (strncmp(p, "false", 5) == 0) return 0;
  return def;
}

static double j_num(const char *j, const char *key, double def) {
  const char *p = j_find(j, key);
  if (!p || (*p != '-' && (*p < '0' || *p > '9'))) return def;
  return strtod(p, NULL);
}

static void j_str(const char *j, const char *key, char *out, size_t cap) {
  if (!out || cap == 0) return;
  out[0] = '\0';
  const char *p = j_find(j, key);
  if (!p || *p != '"') return;
  p++;
  size_t i = 0;
  while (*p && *p != '"' && i + 1 < cap) {
    if (*p == '\\' && p[1]) p++;
    out[i++] = *p++;
  }
  out[i] = '\0';
}

typedef struct {
  pthread_mutex_t mu;
  ac_state_t st;
  uint16_t port;
  volatile int stop;
  volatile int wake;
} ac_poller_t;

static int poll_once(uint16_t port, ac_state_t *st) {
  char resp[2048];
  if (http_request(port, "GET", "/aircast/status", NULL, resp, sizeof(resp)) != 0) return -1;
  st->live = 1;
  st->port = port;
  st->alt_port = (uint16_t)j_num(resp, "alt_port", 0);
  st->is_pro = j_bool(resp, "is_pro", 0);
  st->standby = j_bool(resp, "standby", 0);
  st->width = (int)j_num(resp, "width", 1280);
  st->height = (int)j_num(resp, "height", 720);
  st->fps = (int)j_num(resp, "fps", 60);
  st->target_kbps = (uint32_t)j_num(resp, "target_kbps", 6000);
  st->quality = (uint32_t)j_num(resp, "quality", 720);
  st->quality_fallback = j_bool(resp, "quality_fallback", 0);
  st->live_kbps = j_num(resp, "live_kbps", 0.0);
  st->clients = (int)j_num(resp, "clients", 0);
  st->ts_clients = (int)j_num(resp, "ts_clients", 0);
  st->hls_ready = j_bool(resp, "hls_ready", 0);
  st->audio_live = j_bool(resp, "audio_live", 0);
  st->audio_plugin_enabled = j_bool(resp, "audio_plugin_enabled", st->audio_plugin_enabled);
  st->audio_packets = (uint64_t)j_num(resp, "audio_packets", 0);
  st->frames = (uint64_t)j_num(resp, "frames", 0);
  st->http_hits = (uint64_t)j_num(resp, "http_hits", 0);
  st->recording = j_bool(resp, "recording", 0);
  st->rec_seconds = j_num(resp, "recording_seconds", 0.0);
  st->rtmp_active = j_bool(resp, "rtmp_active", 0);
  st->rtmp_connected = j_bool(resp, "rtmp_connected", 0);
  st->rtmp_configured = j_bool(resp, "rtmp_configured", 0);
  j_str(resp, "rtmp_diag", st->rtmp_diag, sizeof(st->rtmp_diag));
  st->uptime_s = (uint64_t)j_num(resp, "uptime_s", 0);
  j_str(resp, "lan_ip", st->lan_ip, sizeof(st->lan_ip));
  j_str(resp, "all_ips", st->all_ips, sizeof(st->all_ips));
  j_str(resp, "fw", st->fw, sizeof(st->fw));
  return 0;
}

static void *poller_main(void *arg) {
  ac_poller_t *p = (ac_poller_t *)arg;
  int fail_streak = 0;
  while (!p->stop) {
    ac_state_t tmp;
    pthread_mutex_lock(&p->mu);
    tmp = p->st;
    uint16_t cur_port = p->port;
    pthread_mutex_unlock(&p->mu);

    if (poll_once(cur_port, &tmp) == 0) {
      fail_streak = 0;
    } else if (++fail_streak >= 3) {
      int vm = 1;
      uint16_t found = find_daemon_port(&vm);
      if (found) {
        pthread_mutex_lock(&p->mu);
        p->port = found;
        pthread_mutex_unlock(&p->mu);
        if (poll_once(found, &tmp) == 0) fail_streak = 0;
        else tmp.live = 0;
      } else {
        /* Be honest on the TV UI: NEVER show a fake green status if the daemon exited! */
        tmp.live = 0;
      }
    }

    pthread_mutex_lock(&p->mu);
    p->st = tmp;
    pthread_mutex_unlock(&p->mu);

    for (int i = 0; i < 10 && !p->stop && !p->wake; i++) usleep(100000);
    p->wake = 0;
  }
  return NULL;
}

static uint32_t next_quality_tier(uint32_t cur) {
  if (cur == 720u) return 1080u;
  if (cur == 1080u) return 1440u;
  if (cur == 1440u) return 2160u;
  return 720u;
}

static void write_pro_flag_file(void) {
  int is_pro = (sceKernelIsAuthenticNeo() == 1 || sceKernelHasNeoMode() == 1) ? 1 : 0;
  int fd = open("/data/ps4aircast/is_pro", O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (fd >= 0) {
    const char *v = is_pro ? "1\n" : "0\n";
    (void)write(fd, v, 2);
    close(fd);
    (void)chmod("/data/ps4aircast/is_pro", 0644);
  }
}

int main(void) {
  (void)sceCommonDialogInitialize();
  sceUserServiceInitialize(NULL);

  int32_t enter_assign = 0;
  (void)sceSystemServiceParamGetInt(1000, &enter_assign);
  int enter_cross = (enter_assign == 1);

  mkdir("/data/ps4aircast", 0755);
  mkdir("/data/ps4aircast/web", 0755);

  write_pro_flag_file();
  write_enter_assign_file(enter_cross);
  (void)copy_file("/app0/ac_index.html", "/data/ps4aircast/web/index.html");
  (void)copy_file("/app0/ac_overlay.html", "/data/ps4aircast/web/overlay.html");

  int32_t user_id = 0;
  sceUserServiceGetInitialUser(&user_id);
  if (video_init() < 0) {
    send_launcher_notify("PS4 AirCast: Display init failed. Stream is still live on port 8580.");
    sceSystemServiceLoadExec("exit", NULL);
    return 0;
  }

  uint32_t *bg_buf = (uint32_t *)malloc(AC_VIDEO_BYTES);
  uint32_t *ram_fb = (uint32_t *)malloc(AC_VIDEO_BYTES);
  ac_fonts_t fonts;
  if (!bg_buf || !ram_fb || ac_fonts_init(&fonts, "/app0/font_reg.ttf", "/app0/font_bold.ttf") != 0) {
    send_launcher_notify("PS4 AirCast: Failed to load UI fonts.");
    sceSystemServiceLoadExec("exit", NULL);
    return 0;
  }
  ac_render_static_bg(bg_buf);
  ac_boot_ui_t boot_ui = {.ram_fb = ram_fb, .bg_buf = bg_buf, .fonts = &fonts};
  boot_ui_show(&boot_ui, AR_BOOT_SUB_CONNECT, "Starting PS4 AirCast v" AIRCAST_VERSION "...");
  sceSystemServiceHideSplashScreen();

  ac_launch_diag_t diag;
  int daemon_port = 0;
  int auto_retries = 0;
  for (;;) {
    memset(&diag, 0, sizeof(diag));
    ac_detect_fw_str(diag.fw_str, sizeof(diag.fw_str));
    diag.copy_elf_rc = copy_file("/app0/ps4aircast-daemon.elf", "/data/ps4aircast/ps4aircast-daemon.elf");
    diag.copy_elf_errno = diag.copy_elf_rc < 0 ? errno : 0;

    daemon_port = launch_daemon_smart(&diag, &boot_ui);
    if (daemon_port) break;

    if (diag.binloader_ok && auto_retries < 1) {
      auto_retries++;
      boot_ui_show(&boot_ui, AR_BOOT_SUB_WAIT, "Retrying automatically (2/2)...");
      usleep(1200000);
      continue;
    }

    char msg[1024];
    if (!diag.binloader_ok) {
      snprintf(msg, sizeof(msg),
               "PS4 AirCast v" AIRCAST_VERSION " could not connect to BinLoader (9090) or elfldr (9021).\n\n"
               "If you just changed Wi-Fi or rebooted, re-enable 'BinLoader Server' in:\n"
               "GoldHEN Settings -> Server Settings -> Enable BinLoader Server\n\n"
               "Press YES to retry now, or NO to exit.\n"
               "Diag: FW=%s | open_err=%d | conn_err=%d",
               diag.fw_str, diag.open_errno, diag.connect_errno);
    } else {
      char boot_line[160] = "none (did not reach main)";
      char detail[260] = "";
      char cap_line[260] = "";
      int term = 0;
      (void)read_last_nonempty_line(AC_BOOT_TRACE_PATH, boot_line, sizeof(boot_line));
      (void)read_problem_detail(detail, sizeof(detail), &term);
      (void)read_capture_error_line(cap_line, sizeof(cap_line));
      snprintf(msg, sizeof(msg),
               "PS4 AirCast v" AIRCAST_VERSION " engine did not start yet.\n\n"
               "FW: %s | Loader: %d (%s) | Sent: %ld/%ld B\n"
               "Stage: %s\n"
               "Log: %s\n"
               "Detail: %s\n\n"
               "Press YES to retry now, or NO to exit.",
               diag.fw_str,
               diag.loader_port,
               diag.loader_mode[0] ? diag.loader_mode : "unknown",
               diag.bytes_sent, diag.payload_size,
               boot_line,
               cap_line[0] ? cap_line : "none",
               detail[0] ? detail : "no log written");
    }
    if (!show_retry_dialog(user_id, msg)) {
      sceSystemServiceLoadExec("exit", NULL);
      return 0;
    }
    usleep(500000);
  }

  if (daemon_port && !diag.version_match) {
    send_launcher_notify("PS4 AirCast v" AIRCAST_VERSION " installed. Reboot once to activate updated daemon.");
  }

  (void)scePadInit();
  int32_t pad_handle = scePadOpen(user_id, ORBIS_PAD_PORT_TYPE_STANDARD, 0, NULL);
  uint32_t enter_mask = enter_cross ? ORBIS_PAD_BUTTON_CROSS : ORBIS_PAD_BUTTON_CIRCLE;
  uint32_t cancel_mask = enter_cross ? ORBIS_PAD_BUTTON_CIRCLE : ORBIS_PAD_BUTTON_CROSS;

  ac_poller_t poller;
  memset(&poller, 0, sizeof(poller));
  pthread_mutex_init(&poller.mu, NULL);
  poller.port = (uint16_t)daemon_port;
  (void)poll_once((uint16_t)daemon_port, &poller.st);

  pthread_t poll_th;
  int poll_th_ok = (pthread_create(&poll_th, NULL, poller_main, &poller) == 0);

  int selected = 0;
  float sel_anim = 0.0f;
  int qr_mode = AC_QR_CLOUD;
  int audio_plugin_enabled = poller.st.audio_plugin_enabled ||
                             ac_plugins_ini_is_installed(AC_PLUGIN_INI_PATH, AC_PLUGIN_PRX_DST);
  char qr_url[128] = "";
  ac_qr_t qr;
  memset(&qr, 0, sizeof(qr));

  char toast[256] = "";
  uint64_t toast_until = 0;
  float toast_alpha = 0.0f;

  uint32_t prev_btn = 0;
  int prev_dir = 0;
  uint64_t next_dir_ms = 0;
  uint64_t prev_frame_ms = ac_now_ms();

  ac_state_t prev_st;
  memset(&prev_st, 0, sizeof(prev_st));
  int force_redraw = 2;

  for (;;) {
    ac_sys_status_t sys_st;
    memset(&sys_st, 0, sizeof(sys_st));
    if (((ac_sys_get_status_fn)(void *)sceSystemServiceGetStatus)(&sys_st) == 0 &&
        sys_st.is_in_background_execution) {
      usleep(100000);
      prev_frame_ms = ac_now_ms();
      force_redraw = 2;
      continue;
    }

    uint64_t now = ac_now_ms();
    float dt = (float)(now - prev_frame_ms) / 1000.0f;
    prev_frame_ms = now;
    if (dt < 0.004f) dt = 0.004f;
    if (dt > 0.050f) dt = 0.050f;

    ac_state_t st;
    pthread_mutex_lock(&poller.mu);
    st = poller.st;
    daemon_port = (int)poller.port;
    pthread_mutex_unlock(&poller.mu);
    if (st.live) audio_plugin_enabled = st.audio_plugin_enabled;

    /* Update QR code whenever Cloud/IP, port, or QR mode changes */
    {
      char want[128] = "";
      if (qr_mode == AC_QR_CLOUD) {
        snprintf(want, sizeof(want), "%s", AC_CLOUD_WEB_URL);
      } else if (st.lan_ip[0]) {
        unsigned use_port = (qr_mode == AC_QR_ALT) ? (unsigned)(st.alt_port ? st.alt_port : 8080) : (unsigned)daemon_port;
        const char *suffix = (qr_mode == AC_QR_VLC) ? "/stream.ts"
                           : (qr_mode == AC_QR_HLS) ? "/live.m3u8" : "";
        snprintf(want, sizeof(want), "http://%s:%u%s", st.lan_ip, use_port, suffix);
      }
      if (want[0] && strcmp(want, qr_url) != 0) {
        if (ac_qr_encode(want, &qr) == 0) {
          snprintf(qr_url, sizeof(qr_url), "%s", want);
          force_redraw = 2;
        }
      }
    }

    OrbisPadData pad;
    memset(&pad, 0, sizeof(pad));
    if (pad_handle >= 0 && scePadReadState(pad_handle, &pad) == 0) {
      uint32_t btn = pad.buttons;
      uint32_t pressed = btn & ~prev_btn;
      prev_btn = btn;

      int dir = 0;
      if ((btn & ORBIS_PAD_BUTTON_UP) || pad.leftStick.y < 72) dir = 1;
      else if ((btn & ORBIS_PAD_BUTTON_DOWN) || pad.leftStick.y > 184) dir = 2;

      int fire_dir = 0;
      if (dir != 0) {
        if (dir != prev_dir) { fire_dir = dir; next_dir_ms = now + 220; }
        else if (now >= next_dir_ms) { fire_dir = dir; next_dir_ms = now + 110; }
      }
      prev_dir = dir;

      if (fire_dir == 1 && selected > 0) { selected--; force_redraw = 2; }
      else if (fire_dir == 2 && selected + 1 < AC_ROW_COUNT) { selected++; force_redraw = 2; }

      if (pressed & ORBIS_PAD_BUTTON_L1) {
        qr_mode = (qr_mode + AC_QR_MODE_COUNT - 1) % AC_QR_MODE_COUNT;
        snprintf(toast, sizeof(toast), "%s", AR_TOAST_QR_SW);
        toast_until = now + 2500;
        force_redraw = 2;
      } else if (pressed & ORBIS_PAD_BUTTON_R1) {
        qr_mode = (qr_mode + 1) % AC_QR_MODE_COUNT;
        snprintf(toast, sizeof(toast), "%s", AR_TOAST_QR_SW);
        toast_until = now + 2500;
        force_redraw = 2;
      }

      if (pressed & cancel_mask) {
        send_launcher_notify("PS4 AirCast stays LIVE in the background! Launch any game or app.");
        break;
      }

      if (pressed & ORBIS_PAD_BUTTON_SQUARE && selected == 4) {
        char url[256] = "";
        if (ac_ime_prompt(user_id, "RTMP Server URL + Stream Key", "rtmp://a.rtmp.youtube.com/live2/KEY",
                          url, sizeof(url), ram_fb) == 1 && url[0]) {
          char resp[256];
          int ok = (http_request((uint16_t)daemon_port, "POST", "/rtmp/config", url, resp, sizeof(resp)) == 0 &&
                    strstr(resp, "\"ok\":true") != NULL);
          snprintf(toast, sizeof(toast), "%s", ok ? AR_TOAST_RTMP_SAVED : AR_TOAST_RTMP_ERR);
          toast_until = now + 4000;
          poller.wake = 1;
          force_redraw = 2;
        }
      }

      if (pressed & enter_mask) {
        char resp[512];
        force_redraw = 2;
        if (selected == 0) {
          qr_mode = (qr_mode + 1) % AC_QR_MODE_COUNT;
          snprintf(toast, sizeof(toast), "%s", AR_TOAST_QR_SW);
          toast_until = now + 2500;
        } else if (selected == 1) {
          uint32_t next_q = next_quality_tier(st.quality ? st.quality : 1080u);
          if (st.quality_fallback) next_q = 1080u;
          char path[64];
          snprintf(path, sizeof(path), "/capture/quality?q=%u", (unsigned)next_q);
          int rc = http_request((uint16_t)daemon_port, "POST", path, NULL, resp, sizeof(resp));
          snprintf(toast, sizeof(toast), "%s", (rc == 0 && strstr(resp, "\"ok\":true")) ? AR_TOAST_Q_OK : AR_TOAST_BR_ERR);
          toast_until = now + 3500;
          poller.wake = 1;
        } else if (selected == 2) {
          (void)http_request((uint16_t)daemon_port, "POST", st.recording ? "/record/stop" : "/record/start",
                             NULL, resp, sizeof(resp));
          snprintf(toast, sizeof(toast), "%s", st.recording ? AR_TOAST_REC_OFF : AR_TOAST_REC_ON);
          toast_until = now + 3500;
          poller.wake = 1;
        } else if (selected == 3) {
          (void)http_request((uint16_t)daemon_port, "POST", "/video/keyframe", NULL, resp, sizeof(resp));
          snprintf(toast, sizeof(toast), "%s", AR_TOAST_KF);
          toast_until = now + 2800;
        } else if (selected == 4) {
          if (st.rtmp_active) {
            (void)http_request((uint16_t)daemon_port, "POST", "/rtmp/stop", NULL, resp, sizeof(resp));
            snprintf(toast, sizeof(toast), "%s", AR_TOAST_RTMP_OFF);
            toast_until = now + 3500;
            poller.wake = 1;
          } else if (st.rtmp_configured) {
            int rc = http_request((uint16_t)daemon_port, "POST", "/rtmp/start", NULL, resp, sizeof(resp));
            snprintf(toast, sizeof(toast), "%s",
                     (rc == 0 && strstr(resp, "\"ok\":true")) ? AR_TOAST_RTMP_ON : AR_TOAST_RTMP_ERR);
            toast_until = now + 3500;
            poller.wake = 1;
          } else {
            char url[256] = "";
            if (ac_ime_prompt(user_id, "RTMP Server URL + Stream Key", "rtmp://a.rtmp.youtube.com/live2/KEY",
                              url, sizeof(url), ram_fb) == 1 && url[0]) {
              int ok = (http_request((uint16_t)daemon_port, "POST", "/rtmp/config", url, resp, sizeof(resp)) == 0 &&
                        strstr(resp, "\"ok\":true") != NULL);
              snprintf(toast, sizeof(toast), "%s", ok ? AR_TOAST_RTMP_SAVED : AR_TOAST_RTMP_ERR);
              toast_until = now + 4000;
              poller.wake = 1;
            }
          }
        } else if (selected == 5) {
          if (audio_plugin_enabled) {
            int ok = (http_request((uint16_t)daemon_port, "POST", "/audio/plugin/disable", NULL, resp, sizeof(resp)) == 0 &&
                      strstr(resp, "\"ok\":true") != NULL);
            if (!ok) ok = (uninstall_audio_plugin() == 0);
            if (ok) audio_plugin_enabled = 0;
            snprintf(toast, sizeof(toast), "%s", ok ? AR_TOAST_AUDIO_OFF : AR_TOAST_AUDIO_ERR);
            toast_until = now + 4000;
            poller.wake = 1;
          } else {
            int ok = (http_request((uint16_t)daemon_port, "POST", "/audio/plugin/enable", NULL, resp, sizeof(resp)) == 0 &&
                      strstr(resp, "\"ok\":true") != NULL);
            if (!ok) {
              unlink(AC_AUDIO_OPTOUT_MARK);
              ok = (install_audio_plugin() == 0 &&
                    ac_plugins_ini_is_installed(AC_PLUGIN_INI_PATH, AC_PLUGIN_PRX_DST));
            }
            if (ok) audio_plugin_enabled = 1;
            snprintf(toast, sizeof(toast), "%s", ok ? AR_TOAST_AUDIO_ON : AR_TOAST_AUDIO_ERR);
            toast_until = now + 4500;
            poller.wake = 1;
          }
        }
      }
    }

    float k = 1.0f - expf(-20.0f * dt);
    sel_anim += ((float)selected - sel_anim) * k;
    if (fabsf((float)selected - sel_anim) < 0.002f) sel_anim = (float)selected;

    float t_target = (toast[0] && now < toast_until) ? 1.0f : 0.0f;
    toast_alpha += (t_target - toast_alpha) * k;
    if (t_target == 0.0f && toast_alpha < 0.02f) { toast_alpha = 0.0f; toast[0] = '\0'; }

    ac_render_t rp;
    memset(&rp, 0, sizeof(rp));
    rp.selected = selected;
    rp.sel_anim = sel_anim;
    rp.qr_mode = qr_mode;
    rp.enter_cross = enter_cross;
    rp.audio_plugin_enabled = audio_plugin_enabled;
    rp.toast_alpha = toast_alpha;
    rp.toast = toast;
    rp.qr = qr.size > 0 ? &qr : NULL;
    rp.qr_url = qr_url;
    rp.version = AIRCAST_VERSION;

    int animating = (fabsf((float)selected - sel_anim) > 0.002f || fabsf(t_target - toast_alpha) > 0.005f);
    int changed = (memcmp(&st, &prev_st, sizeof(st)) != 0);
    if (animating || changed || force_redraw > 0) {
      ac_render_frame(ram_fb, bg_buf, &fonts, &st, &rp);
      video_present_ram(ram_fb);
      prev_st = st;
      if (force_redraw > 0) force_redraw--;
    }

    uint64_t elapsed = ac_now_ms() - now;
    if (elapsed < 16ULL) usleep((useconds_t)((16ULL - elapsed) * 1000ULL));
  }

  poller.stop = 1;
  if (poll_th_ok) pthread_join(poll_th, NULL);
  if (pad_handle >= 0) scePadClose(pad_handle);
  sceSystemServiceLoadExec("exit", NULL);
  return 0;
}
