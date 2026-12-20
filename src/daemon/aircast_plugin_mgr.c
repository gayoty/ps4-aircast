// SPDX-License-Identifier: GPL-3.0-or-later
#define _POSIX_C_SOURCE 200809L

#include "aircast_plugin_mgr.h"
#include "aircast_status.h"
#include "aircast_plugins_ini.h"

#ifdef AIRCAST_HAS_EMBEDDED_PRX
#include "aircast_prx_embed.h"
#endif

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static pthread_mutex_t g_pm_lock = PTHREAD_MUTEX_INITIALIZER;

static int file_exists_fd(const char *path) {
  int fd = open(path, O_RDONLY);
  if (fd < 0) return 0;
  close(fd);
  return 1;
}

static int write_prx_atomic(void) {
#ifdef AIRCAST_HAS_EMBEDDED_PRX
  mkdir(AIRCAST_GOLDHEN_DIR, 0755);
  mkdir(AIRCAST_GOLDHEN_PLUGINS_DIR, 0755);

  /* Skip rewriting only if the file on disk is already byte-for-byte identical. */
  struct stat st;
  if (stat(AIRCAST_GOLDHEN_PRX, &st) == 0 && (size_t)st.st_size == sizeof(AC_AUDIO_PRX_DATA)) {
    int rfd = open(AIRCAST_GOLDHEN_PRX, O_RDONLY);
    if (rfd >= 0) {
      unsigned char buf[4096];
      size_t pos = 0;
      int same = 1;
      while (pos < sizeof(AC_AUDIO_PRX_DATA)) {
        size_t chunk = sizeof(AC_AUDIO_PRX_DATA) - pos;
        if (chunk > sizeof(buf)) chunk = sizeof(buf);
        ssize_t n = read(rfd, buf, chunk);
        if (n <= 0 || memcmp(buf, AC_AUDIO_PRX_DATA + pos, (size_t)n) != 0) {
          same = 0;
          break;
        }
        pos += (size_t)n;
      }
      close(rfd);
      if (same) {
        (void)chmod(AIRCAST_GOLDHEN_PRX, 0755);
        return 0;
      }
    }
  }

  const char *tmp = AIRCAST_GOLDHEN_PRX ".tmp";
  int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0755);
  if (fd < 0) return -1;
  size_t off = 0;
  while (off < sizeof(AC_AUDIO_PRX_DATA)) {
    ssize_t w = write(fd, AC_AUDIO_PRX_DATA + off, sizeof(AC_AUDIO_PRX_DATA) - off);
    if (w < 0 && errno == EINTR) continue;
    if (w <= 0) {
      close(fd);
      unlink(tmp);
      return -1;
    }
    off += (size_t)w;
  }
  if (close(fd) != 0) {
    unlink(tmp);
    return -1;
  }
  if (rename(tmp, AIRCAST_GOLDHEN_PRX) != 0) {
    unlink(tmp);
    return -1;
  }
  (void)chmod(AIRCAST_GOLDHEN_PRX, 0755);
  return 0;
#else
  struct stat st;
  return (stat(AIRCAST_GOLDHEN_PRX, &st) == 0 && st.st_size > 0) ? 0 : -1;
#endif
}

int aircast_plugin_is_enabled(void) {
  pthread_mutex_lock(&g_pm_lock);
  int enabled = ac_plugins_ini_is_installed(AIRCAST_GOLDHEN_INI, AIRCAST_GOLDHEN_PRX);
  pthread_mutex_unlock(&g_pm_lock);
  return enabled;
}

int aircast_plugin_ensure_auto(void) {
  pthread_mutex_lock(&g_pm_lock);
  if (file_exists_fd(AIRCAST_AUDIO_OPTOUT)) {
    pthread_mutex_unlock(&g_pm_lock);
    return 0;
  }
  int was_installed = ac_plugins_ini_is_installed(AIRCAST_GOLDHEN_INI, AIRCAST_GOLDHEN_PRX);
  if (write_prx_atomic() != 0) {
    pthread_mutex_unlock(&g_pm_lock);
    return -1;
  }
  if (ac_plugins_ini_enable_entry(AIRCAST_GOLDHEN_INI, AIRCAST_GOLDHEN_PRX) != 0) {
    pthread_mutex_unlock(&g_pm_lock);
    return -1;
  }
  pthread_mutex_unlock(&g_pm_lock);
  return was_installed ? 0 : 1;
}

int aircast_plugin_enable(void) {
  pthread_mutex_lock(&g_pm_lock);
  unlink(AIRCAST_AUDIO_OPTOUT);
  if (write_prx_atomic() != 0) {
    pthread_mutex_unlock(&g_pm_lock);
    return -1;
  }
  int rc = ac_plugins_ini_enable_entry(AIRCAST_GOLDHEN_INI, AIRCAST_GOLDHEN_PRX);
  pthread_mutex_unlock(&g_pm_lock);
  return rc;
}

int aircast_plugin_disable(void) {
  pthread_mutex_lock(&g_pm_lock);
  mkdir(AIRCAST_DATA_DIR, 0755);
  int fd = open(AIRCAST_AUDIO_OPTOUT, O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (fd >= 0) {
    ssize_t r = write(fd, "off\n", 4);
    (void)r;
    close(fd);
  }
  int rc = ac_plugins_ini_uninstall(AIRCAST_GOLDHEN_INI, AIRCAST_GOLDHEN_PRX);
  pthread_mutex_unlock(&g_pm_lock);
  return rc;
}
