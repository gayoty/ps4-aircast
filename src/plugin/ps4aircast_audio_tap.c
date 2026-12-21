// SPDX-License-Identifier: GPL-3.0-or-later
/* PS4 AirCast Safe GoldHEN Universal Audio Tap Plugin (v01.09)
 *
 * Captures audio from ALL PS4 apps: games, YouTube, media/watching apps, Web Browser,
 * and PS4 Home Menu (SceShellUI), while keeping zero-crash safety:
 *  1. Skips only PS4 AirCast itself (ACST00001).
 *  2. Zero-overhead pass-through whenever PS4 AirCast is not streaming
 *     (/data/GoldHEN/ps4aircast_streaming absent).
 *  3. Audio-only hooks (sceAudioOutOpen/OpenEx/Close/Output/Outputs) — no pad/dialog hooks.
 *  4. Lazy libSceAudioOut.sprx hook retry for apps (YouTube/WebKit/media players) that
 *     load audio dynamically after launch, plus safe sceAudioOutGetPortState auto-discovery
 *     for ports opened before plugin_load (such as SceShellUI).
 *  5. Self-contained HDE64 detour engine using near-heap (+-2 GiB) or hinted RWX mmap,
 *     page-aligned checked sceKernelMprotect, and strict +-2 GiB bounds checks. */

#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <Common.h>
#include <HDE64.h>
#include <Syscall.h>
#include <orbis/Sysmodule.h>
#include <orbis/_types/audio_out.h>
#include <orbis/_types/net.h>
#include <orbis/libkernel.h>

#define AC_STATE_PATH "/data/GoldHEN/ps4aircast_streaming"
#define AC_PLUGIN_LOG "/data/GoldHEN/ps4aircast_plugin.log"

#define AC_UDP_PORT 7522
#define RING_SLOTS 64
#define MAX_PCM_FRAMES 1024
#define MAX_PCM_BYTES (MAX_PCM_FRAMES * 4)

#define SCE_NET_SOL_SOCKET_ORBIS 0xffff
#define SCE_NET_SO_NBIO_ORBIS 0x1200

#define PS4_PAGE_SIZE 0x4000ULL
#define PS4_PAGE_MASK (~(PS4_PAGE_SIZE - 1ULL))

#define ATTR_PUBLIC __attribute__((visibility("default")))
#define ATTR_HIDDEN __attribute__((weak)) __attribute__((visibility("hidden")))

ATTR_PUBLIC const char *g_pluginName = "ps4aircast_audio_tap";
ATTR_PUBLIC const char *g_pluginDesc = "PS4 AirCast universal system & app audio tap (v01.15)";
ATTR_PUBLIC const char *g_pluginAuth = "PS4 AirCast";
ATTR_PUBLIC uint32_t g_pluginVersion = 0x00010f00;

typedef int32_t (*audio_open_fn)(int32_t, int32_t, int32_t, uint32_t, uint32_t, uint32_t);
typedef int32_t (*audio_close_fn)(int32_t);
typedef int32_t (*audio_out_fn)(int32_t, const void *);
typedef int32_t (*audio_outs_fn)(OrbisAudioOutOutputParam *, uint32_t);
typedef int32_t (*audio_port_state_fn)(int32_t, OrbisAudioOutPostState *);

typedef int (*net_init_fn)(void);
typedef int (*net_socket_fn)(const char *, int, int, int);
typedef int (*net_setsockopt_fn)(int, int, int, const void *, uint32_t);
typedef int (*net_sendto_fn)(int, const void *, size_t, int, const void *, uint32_t);
typedef int (*net_close_fn)(int);

struct sockaddr_in_orbis {
  uint8_t sin_len;
  uint8_t sin_family;
  uint16_t sin_port;
  OrbisNetInAddr sin_addr;
  char sin_zero[8];
};

typedef struct {
  void *target;
  void *stub_page;    /* RWX block: [stub @ +0] [tramp @ +0x100] */
  uint8_t orig[32];
  size_t orig_len;
  int active;         /* 0=inactive, 1=mmap, 2=heap */
} ac_safe_detour_t;

static ac_safe_detour_t d_open;
static ac_safe_detour_t d_open_ex;
static ac_safe_detour_t d_close;
static ac_safe_detour_t d_output;
static ac_safe_detour_t d_outputs;

typedef struct {
  int32_t handle;
  uint32_t grain;
  uint32_t fmt;
  int active;         /* 0=empty, 1=tapping, -1=ignored */
} port_info_t;

static port_info_t g_ports[32];
static volatile int g_streaming = 0;
static volatile int g_running = 0;
static int g_worker_started = 0;
static OrbisPthread g_worker;

static volatile int g_audio_tapped = 0;
static int g_logged_audio_tap = 0;
static int g_logged_audio_open = 0;
static char g_title_id[32] = "";

static audio_port_state_fn p_get_port_state = NULL;
static net_init_fn p_net_init = NULL;
static net_socket_fn p_net_socket = NULL;
static net_setsockopt_fn p_net_setsockopt = NULL;
static net_sendto_fn p_net_sendto = NULL;
static net_close_fn p_net_close = NULL;
static int g_logged_sock_err = 0;

typedef struct {
  uint8_t buf[MAX_PCM_BYTES];
  uint32_t len;
} pcm_slot_t;

static pcm_slot_t g_ring[RING_SLOTS];
static volatile uint32_t g_head = 0;
static volatile uint32_t g_tail = 0;

static void try_install_audio_hooks(const char *tag);

static void ac_plugin_log(const char *fmt, ...) {
  char line[256];
  char kmsg[280];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(line, sizeof(line), fmt, ap);
  va_end(ap);
  if (n <= 0) return;
  snprintf(kmsg, sizeof(kmsg), "[PS4AirCast] %s", line);
  (void)sys_sdk_cmd(GOLDHEN_SDK_CMD_KLOG, kmsg);
  size_t len = (size_t)n >= sizeof(line) ? sizeof(line) - 1 : (size_t)n;
  int fd = sceKernelOpen(AC_PLUGIN_LOG, O_WRONLY | O_CREAT | O_APPEND, 0666);
  if (fd >= 0) {
    (void)sceKernelWrite(fd, line, len);
    sceKernelClose(fd);
  }
}

static int check_daemon_streaming(void) {
  int fd = sceKernelOpen(AC_STATE_PATH, 0, 0);
  if (fd >= 0) {
    sceKernelClose(fd);
    return 1;
  }
  return 0;
}

/* Allow ALL PS4 games, YouTube/media/watching apps, Web Browser, and PS4 Home Menu (SceShellUI).
 * Skip only PS4 AirCast itself (ACST00001). */
static int should_hook_process(void) {
  static union {
    struct proc_info pi;
    uint8_t pad[4096];
  } u;
  memset(&u, 0, sizeof(u));
  if (sys_sdk_proc_info(&u.pi) != 0) {
    snprintf(g_title_id, sizeof(g_title_id), "UNKNOWN");
    return 1;
  }
  const char *t = u.pi.titleid;
  if (t && t[0]) {
    snprintf(g_title_id, sizeof(g_title_id), "%.31s", t);
    if (strcmp(t, "ACST00001") == 0) return 0;
  } else if (u.pi.name[0]) {
    snprintf(g_title_id, sizeof(g_title_id), "%.31s", u.pi.name);
  } else {
    snprintf(g_title_id, sizeof(g_title_id), "SHELL");
  }
  return 1;
}

static int resolve_net_api(void) {
  if (p_net_sendto) return 1;
  (void)sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_NET);
  int32_t mod = sceKernelLoadStartModule("libSceNet.sprx", 0, NULL, 0, NULL, NULL);
  if (mod < 0) {
    mod = sceKernelLoadStartModule("/system/common/lib/libSceNet.sprx", 0, NULL, 0, NULL, NULL);
  }
  if (mod < 0) return 0;
  (void)sceKernelDlsym(mod, "sceNetInit", (void **)&p_net_init);
  if (sceKernelDlsym(mod, "sceNetSocket", (void **)&p_net_socket) != 0 ||
      sceKernelDlsym(mod, "sceNetSetsockopt", (void **)&p_net_setsockopt) != 0 ||
      sceKernelDlsym(mod, "sceNetSendto", (void **)&p_net_sendto) != 0 ||
      sceKernelDlsym(mod, "sceNetSocketClose", (void **)&p_net_close) != 0 ||
      !p_net_socket || !p_net_setsockopt || !p_net_sendto || !p_net_close) {
    p_net_sendto = NULL;
    return 0;
  }
  if (p_net_init) (void)p_net_init();
  return 1;
}

static void *udp_worker(void *arg) {
  (void)arg;
  int sock = -1;
  struct sockaddr_in_orbis dst;
  memset(&dst, 0, sizeof(dst));
  dst.sin_len = (uint8_t)sizeof(dst);
  dst.sin_family = ORBIS_NET_AF_INET;
  dst.sin_port = __builtin_bswap16((uint16_t)AC_UDP_PORT);
  dst.sin_addr.s_addr = __builtin_bswap32(0x7f000001u);

  uint32_t tick = 0;
  uint32_t lazy_tick = 0;
  while (g_running) {
    if ((tick++ & 63u) == 0) {
      g_streaming = check_daemon_streaming();
      /* Keep retrying lazily (~every 2s) if any core audio hook isn't active yet so
       * media/watching apps that load libSceAudioOut when pressing Play are always caught. */
      if ((!d_open.active || !d_output.active || !d_outputs.active) &&
          (lazy_tick < 20u || (lazy_tick % 6u) == 0u)) {
        try_install_audio_hooks("lazy");
      }
      lazy_tick++;
      if (g_streaming && sock < 0 && resolve_net_api()) {
        int s = p_net_socket("ac_audio_tap", ORBIS_NET_AF_INET, ORBIS_NET_SOCK_DGRAM, 0);
        if (s >= 0) {
          int nbio = 1;
          (void)p_net_setsockopt(s, SCE_NET_SOL_SOCKET_ORBIS, SCE_NET_SO_NBIO_ORBIS, &nbio, sizeof(nbio));
          sock = s;
        } else if (!g_logged_sock_err) {
          g_logged_sock_err = 1;
          ac_plugin_log("audio(%s): net socket failed rc=0x%08x\n", g_title_id, (unsigned)s);
        }
      }
    }
    int sent_any = 0;
    while (g_tail != g_head) {
      uint32_t idx = g_tail % RING_SLOTS;
      if (g_streaming && sock >= 0 && p_net_sendto && g_ring[idx].len > 0) {
        int sr = p_net_sendto(sock, g_ring[idx].buf, g_ring[idx].len, 0, &dst, sizeof(dst));
        if (!g_logged_audio_tap && g_audio_tapped) {
          g_logged_audio_tap = 1;
          ac_plugin_log("audio(%s): first UDP PCM sent len=%u rc=%d\n", g_title_id, (unsigned)g_ring[idx].len, sr);
        }
      }
      g_tail++;
      sent_any = 1;
    }
    if (!sent_any) sceKernelUsleep(5000);
  }
  if (sock >= 0 && p_net_close) p_net_close(sock);
  return NULL;
}

static void ensure_worker_started(void) {
  int expected = 0;
  if (!__atomic_compare_exchange_n(&g_worker_started, &expected, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) return;
  g_running = 1;
  if (scePthreadCreate(&g_worker, NULL, udp_worker, NULL, "ac_audio_tap") != 0) {
    g_running = 0;
    __atomic_store_n(&g_worker_started, 0, __ATOMIC_RELEASE);
  }
}

static inline int16_t clamp_s16(int32_t v) {
  if (v > 32767) return 32767;
  if (v < -32768) return -32768;
  return (int16_t)v;
}

static inline int16_t clamp_f32_to_s16(float v) {
  if (v > 1.0f) v = 1.0f;
  if (v < -1.0f) v = -1.0f;
  return (int16_t)(v * 32767.0f);
}

static void register_audio_port(int32_t h, int32_t type, uint32_t len, uint32_t freq, uint32_t param) {
  /* Capture ALL TV/HDMI port types (MAIN=0, BGM=1, VOICE=2, PERSONAL=3, AUX=127); skip only PADSPK=4 */
  if (h <= 0 || type == 4) return;
  uint32_t fmt = param & 0xffu;
  uint32_t grain = len & 0xffffu;
  if (!g_logged_audio_open) {
    g_logged_audio_open = 1;
    ac_plugin_log("audio(%s): open h=%d type=%d grain=%u freq=%u fmt=%u\n", g_title_id, h, type, grain, freq, fmt);
  }
  if (fmt <= 7u) {
    for (int i = 0; i < 32; i++) {
      if (g_ports[i].active == 0 || g_ports[i].handle == h) {
        g_ports[i].handle = h;
        g_ports[i].grain = grain ? grain : 256;
        g_ports[i].fmt = fmt;
        g_ports[i].active = 1;
        break;
      }
    }
    ensure_worker_started();
  }
}

static int auto_discover_port(int32_t handle, uint32_t *out_grain, uint32_t *out_fmt) {
  if (handle <= 0) return 0;
  uint32_t fmt = 1u;
  uint32_t ch = 2u;
  if (p_get_port_state) {
    OrbisAudioOutPostState ps;
    memset(&ps, 0, sizeof(ps));
    if (p_get_port_state(handle, &ps) == 0) {
      ch = ps.channel;
      if (ps.channel == 1u) fmt = 0u;
      else if (ps.channel == 2u) fmt = 1u;
      else if (ps.channel == 8u) fmt = 2u; /* 7.1 surround downmixed cleanly to stereo */
    }
  }
  for (int i = 0; i < 32; i++) {
    if (g_ports[i].active == 0 || g_ports[i].handle == handle) {
      g_ports[i].handle = handle;
      g_ports[i].grain = 256u;
      g_ports[i].fmt = fmt;
      g_ports[i].active = 1;
      break;
    }
  }
  ac_plugin_log("audio(%s): auto-port h=%d ch=%u fmt=%u\n", g_title_id, handle, ch, fmt);
  *out_grain = 256u;
  *out_fmt = fmt;
  ensure_worker_started();
  return 1;
}

static void tap_buffer(int32_t handle, const void *ptr) {
  if (!ptr || !g_streaming) return;
  uint32_t grain = 256, fmt = 1;
  int state = 0;
  for (int i = 0; i < 32; i++) {
    if (g_ports[i].active != 0 && g_ports[i].handle == handle) {
      state = g_ports[i].active;
      grain = g_ports[i].grain ? g_ports[i].grain : 256;
      fmt = g_ports[i].fmt;
      break;
    }
  }
  if (state < 0) return;
  if (state == 0) {
    if (!auto_discover_port(handle, &grain, &fmt)) return;
  }
  if (fmt > 7u) return;

  uint32_t offset = 0;
  while (offset < grain) {
    uint32_t frames = grain - offset;
    if (frames > MAX_PCM_FRAMES) frames = MAX_PCM_FRAMES;
    if ((g_head - g_tail) >= RING_SLOTS) return;
    uint32_t idx = g_head % RING_SLOTS;
    int16_t *dst = (int16_t *)g_ring[idx].buf;

    if (fmt == 0u) {
      const int16_t *src = (const int16_t *)ptr + offset;
      for (uint32_t i = 0; i < frames; i++) {
        dst[i * 2u] = src[i];
        dst[i * 2u + 1u] = src[i];
      }
    } else if (fmt == 1u) {
      const int16_t *src = (const int16_t *)ptr + offset * 2u;
      memcpy(dst, src, frames * 4u);
    } else if (fmt == 2u || fmt == 6u) {
      const int16_t *src = (const int16_t *)ptr + offset * 8u;
      for (uint32_t i = 0; i < frames; i++) {
        const int16_t *f = src + i * 8u;
        int32_t l = (int32_t)f[0] + ((int32_t)f[2] * 7) / 10 + (int32_t)f[4] / 2 + (int32_t)f[6] / 2;
        int32_t r = (int32_t)f[1] + ((int32_t)f[2] * 7) / 10 + (int32_t)f[5] / 2 + (int32_t)f[7] / 2;
        dst[i * 2u] = clamp_s16(l);
        dst[i * 2u + 1u] = clamp_s16(r);
      }
    } else if (fmt == 3u) {
      const float *src = (const float *)ptr + offset;
      for (uint32_t i = 0; i < frames; i++) {
        int16_t s = clamp_f32_to_s16(src[i]);
        dst[i * 2u] = s;
        dst[i * 2u + 1u] = s;
      }
    } else if (fmt == 4u) {
      const float *src = (const float *)ptr + offset * 2u;
      for (uint32_t i = 0; i < frames * 2u; i++) {
        dst[i] = clamp_f32_to_s16(src[i]);
      }
    } else {
      const float *src = (const float *)ptr + offset * 8u;
      for (uint32_t i = 0; i < frames; i++) {
        const float *f = src + i * 8u;
        float l = f[0] + 0.707f * f[2] + 0.5f * f[4] + 0.5f * f[6];
        float r = f[1] + 0.707f * f[2] + 0.5f * f[5] + 0.5f * f[7];
        dst[i * 2u] = clamp_f32_to_s16(l);
        dst[i * 2u + 1u] = clamp_f32_to_s16(r);
      }
    }

    g_ring[idx].len = frames * 4u;
    g_head++;
    g_audio_tapped = 1;
    offset += frames;
  }
}

static int32_t hook_audio_open(int32_t user_id, int32_t type, int32_t index, uint32_t len, uint32_t freq, uint32_t param) {
  audio_open_fn orig = (audio_open_fn)d_open.stub_page;
  int32_t h = orig(user_id, type, index, len, freq, param);
  register_audio_port(h, type, len, freq, param);
  return h;
}

static int32_t hook_audio_open_ex(int32_t user_id, int32_t type, int32_t index, uint32_t len, uint32_t freq, uint32_t param) {
  audio_open_fn orig = (audio_open_fn)d_open_ex.stub_page;
  int32_t h = orig(user_id, type, index, len, freq, param);
  register_audio_port(h, type, len, freq, param);
  return h;
}

static int32_t hook_audio_close(int32_t handle) {
  audio_close_fn orig = (audio_close_fn)d_close.stub_page;
  int32_t rc = orig(handle);
  for (int i = 0; i < 32; i++) {
    if (g_ports[i].active != 0 && g_ports[i].handle == handle) {
      g_ports[i].active = 0;
      break;
    }
  }
  return rc;
}

static int32_t hook_audio_output(int32_t handle, const void *ptr) {
  audio_out_fn orig = (audio_out_fn)d_output.stub_page;
  int32_t rc = orig(handle, ptr);
  if (rc >= 0) tap_buffer(handle, ptr);
  return rc;
}

static int32_t hook_audio_outputs(OrbisAudioOutOutputParam *param, uint32_t num) {
  audio_outs_fn orig = (audio_outs_fn)d_outputs.stub_page;
  int32_t rc = orig(param, num);
  if (rc >= 0 && param && num > 0) {
    for (uint32_t i = 0; i < num; i++) tap_buffer(param[i].handle, param[i].pointer);
  }
  return rc;
}

static int find_loaded_symbol(const char *sym, void **out_addr) {
  OrbisKernelModule list[256];
  size_t count = 0;
  *out_addr = NULL;
  if (orbis_syscall(592, list, (size_t)256, &count) != 0 || count == 0) {
    if (sceKernelGetModuleList(list, 256, &count) != 0 || count == 0) return 0;
  }
  if (count > 256) count = 256;
  for (size_t i = 0; i < count; i++) {
    void *a = NULL;
    if (sceKernelDlsym(list[i], sym, &a) == 0 && a) { *out_addr = a; return 1; }
    a = NULL;
    if (sys_dynlib_dlsym((int)list[i], sym, &a) == 0 && a) { *out_addr = a; return 1; }
  }
  return 0;
}

static int mprotect_range_rwx(void *addr, size_t len) {
  uint64_t start = (uint64_t)(uintptr_t)addr & PS4_PAGE_MASK;
  uint64_t end = ((uint64_t)(uintptr_t)addr + (uint64_t)len + PS4_PAGE_SIZE - 1ULL) & PS4_PAGE_MASK;
  return sceKernelMprotect((void *)(uintptr_t)start, (size_t)(end - start), VM_PROT_ALL);
}

static void write_jmp64(uint8_t *dst, uint64_t abs_target) {
  dst[0] = 0xFF;
  dst[1] = 0x25;
  dst[2] = 0x00;
  dst[3] = 0x00;
  dst[4] = 0x00;
  dst[5] = 0x00;
  memcpy(dst + 6, &abs_target, sizeof(abs_target));
}

static int in_rel32_range(uint64_t from_next, uint64_t to) {
  int64_t diff = (int64_t)(to - from_next);
  return (diff >= -0x7FFF0000LL && diff <= 0x7FFF0000LL);
}

static void *alloc_rwx_near(void *target, int *out_is_heap) {
  *out_is_heap = 0;

  /* 1. Try heap allocation first (lives within +-2 GiB on PS4). */
  void *heap = malloc(512);
  if (heap) {
    if (in_rel32_range((uint64_t)(uintptr_t)target + 5ULL, (uint64_t)(uintptr_t)heap + 0x100ULL) &&
        mprotect_range_rwx(heap, 512) == 0) {
      *out_is_heap = 1;
      return heap;
    }
    free(heap);
  }

  /* 2. Try hinted sceKernelMmap within +-2 GiB. */
  uint64_t base = (uint64_t)(uintptr_t)target & PS4_PAGE_MASK;
  static const int64_t k_offsets[] = {
      0x01000000LL, -0x01000000LL,
      0x04000000LL, -0x04000000LL,
      0x10000000LL, -0x10000000LL,
      0x20000000LL, -0x20000000LL,
  };
  for (size_t i = 0; i < sizeof(k_offsets) / sizeof(k_offsets[0]); i++) {
    int64_t cand = (int64_t)base + k_offsets[i];
    if (cand <= 0x100000LL) continue;
    void *mem = NULL;
    if (sceKernelMmap((void *)(uintptr_t)cand, (size_t)PS4_PAGE_SIZE, VM_PROT_ALL, 0x1000 | 0x2, -1, 0, &mem) == 0 && mem) {
      if (in_rel32_range((uint64_t)(uintptr_t)target + 5ULL, (uint64_t)(uintptr_t)mem + 0x100ULL)) {
        return mem;
      }
      sceKernelMunmap(mem, (size_t)PS4_PAGE_SIZE);
    }
  }

  /* 3. Fallback: unhinted sceKernelMmap (uses 14-byte jmp64 only if target prologue allows). */
  void *mem = NULL;
  if (sceKernelMmap(NULL, (size_t)PS4_PAGE_SIZE, VM_PROT_ALL, 0x1000 | 0x2, -1, 0, &mem) == 0 && mem) {
    return mem;
  }
  return NULL;
}

static void free_rwx_near(void *mem, int is_heap) {
  if (!mem) return;
  if (is_heap) free(mem);
  else sceKernelMunmap(mem, (size_t)PS4_PAGE_SIZE);
}

static int install_safe_detour(ac_safe_detour_t *od, const char *name, void *target, void *hook) {
  if (!target || !hook || od->active) return 0;
  memset(od, 0, sizeof(*od));

  int is_heap = 0;
  void *page = alloc_rwx_near(target, &is_heap);
  if (!page) {
    ac_plugin_log("hook: skip %s (alloc failed)\n", name);
    return 0;
  }

  uint8_t *stub = (uint8_t *)page;
  uint8_t *tramp = (uint8_t *)page + 0x100;
  int can_e9 = in_rel32_range((uint64_t)(uintptr_t)target + 5ULL, (uint64_t)(uintptr_t)tramp);
  size_t need_bytes = can_e9 ? 5u : 14u;

  const uint8_t *fn = (const uint8_t *)target;
  size_t off = 0;
  int has_tail_e9 = 0;
  size_t e9_off = 0;
  uint64_t e9_target = 0;
  int has_rip_rel = 0;
  size_t rip_disp_off = 0;
  size_t rip_insn_end_off = 0;
  uint64_t rip_abs_addr = 0;

  while (off < need_bytes) {
    hde64s hs;
    memset(&hs, 0, sizeof(hs));
    unsigned int len = hde64_disasm(fn + off, &hs);
    if ((hs.flags & F_ERROR) || len == 0 || off + len > sizeof(od->orig)) {
      free_rwx_near(page, is_heap);
      ac_plugin_log("hook: skip %s (disasm/len)\n", name);
      return 0;
    }
    if (hs.opcode == 0xC3 || hs.opcode == 0xC2 || hs.opcode == 0xEB) {
      free_rwx_near(page, is_heap);
      ac_plugin_log("hook: skip %s (short fn op=%02x)\n", name, (unsigned)hs.opcode);
      return 0;
    }
    if (hs.opcode == 0xE9 && len == 5) {
      if (off + len < need_bytes) {
        free_rwx_near(page, is_heap);
        ac_plugin_log("hook: skip %s (early e9 before %u)\n", name, (unsigned)need_bytes);
        return 0;
      }
      int32_t rel = 0;
      memcpy(&rel, fn + off + 1, sizeof(rel));
      has_tail_e9 = 1;
      e9_off = off;
      e9_target = (uint64_t)(uintptr_t)(fn + off + 5) + (int64_t)rel;
      off += len;
      break;
    }
    if ((hs.flags & F_MODRM) && hs.modrm_mod == 0 && hs.modrm_rm == 5 && (hs.flags & F_DISP32) && !has_rip_rel) {
      unsigned int imm_bytes = (hs.flags & F_IMM64) ? 8u
                             : (hs.flags & F_IMM32) ? 4u
                             : (hs.flags & F_IMM16) ? 2u
                             : (hs.flags & F_IMM8)  ? 1u : 0u;
      if (len >= 4u + imm_bytes) {
        has_rip_rel = 1;
        rip_disp_off = off + (len - 4u - imm_bytes);
        rip_insn_end_off = off + len;
        rip_abs_addr = (uint64_t)(uintptr_t)(fn + off + len) + (int64_t)(int32_t)hs.disp.disp32;
        off += len;
        continue;
      }
    }
    if ((hs.flags & F_RELATIVE) || ((hs.flags & F_MODRM) && hs.modrm_mod == 0 && hs.modrm_rm == 5)) {
      free_rwx_near(page, is_heap);
      ac_plugin_log("hook: skip %s (rel_insn op=%02x off=%u)\n", name, (unsigned)hs.opcode, (unsigned)off);
      return 0;
    }
    off += len;
  }

  memcpy(stub, fn, off);
  if (has_rip_rel) {
    uint64_t stub_insn_end = (uint64_t)(uintptr_t)(stub + rip_insn_end_off);
    if (!in_rel32_range(stub_insn_end, rip_abs_addr)) {
      free_rwx_near(page, is_heap);
      ac_plugin_log("hook: skip %s (rip_rel out of +-2GB)\n", name);
      return 0;
    }
    int32_t new_disp = (int32_t)(int64_t)(rip_abs_addr - stub_insn_end);
    memcpy(stub + rip_disp_off, &new_disp, sizeof(new_disp));
  }
  if (has_tail_e9) {
    write_jmp64(stub + e9_off, e9_target);
  } else {
    write_jmp64(stub + off, (uint64_t)(uintptr_t)(fn + off));
  }

  if (mprotect_range_rwx(target, off) != 0) {
    free_rwx_near(page, is_heap);
    ac_plugin_log("hook: skip %s (mprotect failed)\n", name);
    return 0;
  }

  memcpy(od->orig, fn, off);
  od->orig_len = off;
  od->target = target;
  od->stub_page = page;
  od->active = is_heap ? 2 : 1;

  uint8_t patch[32];
  memset(patch, 0x90, off);
  if (can_e9) {
    write_jmp64(tramp, (uint64_t)(uintptr_t)hook);
    int32_t rel = (int32_t)((int64_t)(uintptr_t)tramp - (int64_t)((uintptr_t)target + 5ULL));
    patch[0] = 0xE9;
    memcpy(patch + 1, &rel, sizeof(rel));
  } else {
    write_jmp64(patch, (uint64_t)(uintptr_t)hook);
  }
  memcpy(target, patch, off);
  return 1;
}

static void remove_safe_detour(ac_safe_detour_t *od) {
  if (!od->active) return;
  if (od->target && od->orig_len > 0 && mprotect_range_rwx(od->target, od->orig_len) == 0) {
    memcpy(od->target, od->orig, od->orig_len);
  }
  if (od->stub_page) {
    free_rwx_near(od->stub_page, od->active == 2);
    od->stub_page = NULL;
  }
  od->active = 0;
}

static void try_install_audio_hooks(const char *tag) {
  void *fn_open = NULL, *fn_open_ex = NULL, *fn_close = NULL, *fn_out = NULL, *fn_outs = NULL;
  void *fn_state = NULL;
  int installed = 0;

  if (!p_get_port_state && find_loaded_symbol("sceAudioOutGetPortState", &fn_state)) {
    p_get_port_state = (audio_port_state_fn)fn_state;
  }
  if (!d_open.active && find_loaded_symbol("sceAudioOutOpen", &fn_open))
    installed += install_safe_detour(&d_open, "sceAudioOutOpen", fn_open, (void *)hook_audio_open);
  if (!d_open_ex.active && find_loaded_symbol("sceAudioOutOpenEx", &fn_open_ex))
    installed += install_safe_detour(&d_open_ex, "sceAudioOutOpenEx", fn_open_ex, (void *)hook_audio_open_ex);
  if (!d_close.active && find_loaded_symbol("sceAudioOutClose", &fn_close))
    installed += install_safe_detour(&d_close, "sceAudioOutClose", fn_close, (void *)hook_audio_close);
  if (!d_output.active && find_loaded_symbol("sceAudioOutOutput", &fn_out))
    installed += install_safe_detour(&d_output, "sceAudioOutOutput", fn_out, (void *)hook_audio_output);
  if (!d_outputs.active && find_loaded_symbol("sceAudioOutOutputs", &fn_outs))
    installed += install_safe_detour(&d_outputs, "sceAudioOutOutputs", fn_outs, (void *)hook_audio_outputs);

  if (installed > 0 || strcmp(tag, "init") == 0) {
    ac_plugin_log("v01.15 %s: title=%s mode=%d/%d/%d/%d/%d stream=%d\n",
                  tag, g_title_id,
                  d_open.active, d_open_ex.active, d_close.active, d_output.active, d_outputs.active,
                  g_streaming);
  }
}

int32_t ATTR_PUBLIC plugin_load(int32_t argc, const char *argv[]) {
  (void)argc;
  (void)argv;
  static int s_loaded = 0;
  if (s_loaded) return 0;
  s_loaded = 1;

  if (!should_hook_process()) return 0;
  g_streaming = check_daemon_streaming();

  try_install_audio_hooks("init");
  ensure_worker_started();
  return 0;
}

int32_t ATTR_PUBLIC plugin_unload(int32_t argc, const char *argv[]) {
  (void)argc;
  (void)argv;
  if (g_running) {
    g_running = 0;
    if (__atomic_load_n(&g_worker_started, __ATOMIC_ACQUIRE) == 1) {
      scePthreadJoin(g_worker, NULL);
      __atomic_store_n(&g_worker_started, 0, __ATOMIC_RELEASE);
    }
  }
  remove_safe_detour(&d_outputs);
  remove_safe_detour(&d_output);
  remove_safe_detour(&d_close);
  remove_safe_detour(&d_open_ex);
  remove_safe_detour(&d_open);
  return 0;
}

int32_t ATTR_HIDDEN module_start(int64_t argc, const void *args) { (void)argc; (void)args; return 0; }
int32_t ATTR_HIDDEN module_stop(int64_t argc, const void *args) { (void)argc; (void)args; return 0; }
