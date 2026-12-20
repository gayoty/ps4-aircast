// SPDX-License-Identifier: GPL-3.0-or-later
/* Safe, atomic GoldHEN plugins.ini management for PS4 AirCast.
 * Preserves every existing user section, comment, and plugin entry verbatim. */
#ifndef PS4_AIRCAST_PLUGINS_INI_H
#define PS4_AIRCAST_PLUGINS_INI_H

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define AC_PLUGIN_BASENAME "ps4aircast_audio_tap.prx"

static int ac_ini_is_section_header(const char *line, size_t len, const char *section) {
  while (len > 0 && (*line == ' ' || *line == '\t')) { line++; len--; }
  while (len > 0 && (line[len - 1] == '\r' || line[len - 1] == '\n' ||
                     line[len - 1] == ' ' || line[len - 1] == '\t')) {
    len--;
  }
  size_t slen = strlen(section);
  return (len == slen && strncmp(line, section, slen) == 0);
}

static int ac_ini_is_managed_header(const char *line, size_t len) {
  return ac_ini_is_section_header(line, len, "[default]") ||
         ac_ini_is_section_header(line, len, "[SceShellUI]");
}

static int ac_ini_is_blank(const char *line, size_t len) {
  for (size_t i = 0; i < len; i++) {
    char c = line[i];
    if (c != ' ' && c != '\t' && c != '\r' && c != '\n') return 0;
  }
  return 1;
}

static int ac_ini_line_has_our_plugin(const char *line, size_t len, int active_only) {
  const char *p = line;
  size_t rem = len;
  while (rem > 0 && (*p == ' ' || *p == '\t')) { p++; rem--; }
  if (active_only && rem > 0 && (*p == ';' || *p == '#')) return 0;
  /* Search within bounded slice */
  const char *needle = AC_PLUGIN_BASENAME;
  size_t nlen = strlen(needle);
  if (rem < nlen) return 0;
  for (size_t i = 0; i + nlen <= rem; i++) {
    if (memcmp(p + i, needle, nlen) == 0) return 1;
  }
  return 0;
}

static int ac_ini_write_atomic(const char *ini_path, const char *data, size_t len) {
  char tmp[512];
  if (snprintf(tmp, sizeof(tmp), "%s.tmp", ini_path) >= (int)sizeof(tmp)) return -1;
  int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (fd < 0) return -1;
  size_t off = 0;
  while (off < len) {
    ssize_t w = write(fd, data + off, len - off);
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
  if (rename(tmp, ini_path) != 0) {
    unlink(tmp);
    return -1;
  }
  (void)chmod(ini_path, 0644);
  return 0;
}

static char *ac_ini_read_all(const char *ini_path, size_t *out_len) {
  *out_len = 0;
  int fd = open(ini_path, O_RDONLY);
  if (fd < 0) return NULL;
  size_t cap = 4096, got = 0;
  char *buf = (char *)malloc(cap + 1);
  if (!buf) {
    close(fd);
    return NULL;
  }
  for (;;) {
    if (got >= 262144) {
      free(buf);
      close(fd);
      return NULL;
    }
    if (got == cap) {
      size_t ncap = cap * 2;
      if (ncap > 262144) ncap = 262144;
      char *nb = (char *)realloc(buf, ncap + 1);
      if (!nb) {
        free(buf);
        close(fd);
        return NULL;
      }
      buf = nb;
      cap = ncap;
    }
    ssize_t r = read(fd, buf + got, cap - got);
    if (r < 0 && errno == EINTR) continue;
    if (r < 0) {
      free(buf);
      close(fd);
      return NULL;
    }
    if (r == 0) break;
    got += (size_t)r;
  }
  close(fd);
  buf[got] = '\0';
  *out_len = got;
  return buf;
}

static int ac_plugins_ini_is_installed(const char *ini_path, const char *prx_path) {
  struct stat st;
  if (stat(prx_path, &st) != 0 || st.st_size <= 0) return 0;
  size_t sz = 0;
  char *buf = ac_ini_read_all(ini_path, &sz);
  if (!buf) return 0;
  int found = 0;
  size_t pos = 0;
  while (pos < sz) {
    size_t start = pos;
    while (pos < sz && buf[pos] != '\n') pos++;
    if (pos < sz && buf[pos] == '\n') pos++;
    if (ac_ini_line_has_our_plugin(buf + start, pos - start, 1)) {
      found = 1;
      break;
    }
  }
  free(buf);
  return found;
}

/* Removes ONLY ps4aircast_audio_tap.prx entries from plugins.ini (plus any orphaned
 * empty [default] section we left behind) and deletes prx_path. Returns 0 on success. */
static int ac_plugins_ini_uninstall(const char *ini_path, const char *prx_path) {
  (void)unlink(prx_path);

  size_t sz = 0;
  char *buf = ac_ini_read_all(ini_path, &sz);
  if (!buf) return 0; /* No plugins.ini -> already clean */

  typedef struct { const char *ptr; size_t len; int keep; int removed_after; } line_t;
  size_t cap = 64, cnt = 0;
  line_t *lines = (line_t *)malloc(cap * sizeof(line_t));
  if (!lines) { free(buf); return -1; }

  size_t pos = 0;
  int removed_any = 0;
  while (pos < sz) {
    size_t start = pos;
    while (pos < sz && buf[pos] != '\n') pos++;
    if (pos < sz && buf[pos] == '\n') pos++;
    if (cnt == cap) {
      cap *= 2;
      line_t *nl = (line_t *)realloc(lines, cap * sizeof(line_t));
      if (!nl) { free(lines); free(buf); return -1; }
      lines = nl;
    }
    int is_ours = ac_ini_line_has_our_plugin(buf + start, pos - start, 0);
    lines[cnt].ptr = buf + start;
    lines[cnt].len = pos - start;
    lines[cnt].keep = is_ours ? 0 : 1;
    lines[cnt].removed_after = 0;
    if (is_ours) {
      removed_any = 1;
      /* Mark the nearest preceding managed section header if no other non-blank line sits between them */
      for (size_t k = cnt; k > 0; k--) {
        if (!lines[k - 1].keep) continue;
        if (ac_ini_is_blank(lines[k - 1].ptr, lines[k - 1].len)) continue;
        if (ac_ini_is_managed_header(lines[k - 1].ptr, lines[k - 1].len)) {
          lines[k - 1].removed_after = 1;
        }
        break;
      }
    }
    cnt++;
  }

  if (!removed_any) {
    free(lines);
    free(buf);
    return 0;
  }

  /* Drop any managed header ([default] or [SceShellUI]) that ONLY contained our now-removed plugin */
  for (size_t i = 0; i < cnt; i++) {
    if (!lines[i].keep || !lines[i].removed_after) continue;
    int has_other_entry = 0;
    for (size_t j = i + 1; j < cnt; j++) {
      if (!lines[j].keep) continue;
      if (ac_ini_is_blank(lines[j].ptr, lines[j].len)) continue;
      const char *p = lines[j].ptr;
      size_t rem = lines[j].len;
      while (rem > 0 && (*p == ' ' || *p == '\t')) { p++; rem--; }
      if (rem > 0 && *p == '[') break;
      has_other_entry = 1;
      break;
    }
    if (!has_other_entry) {
      lines[i].keep = 0;
      if (i > 0 && lines[i - 1].keep && ac_ini_is_blank(lines[i - 1].ptr, lines[i - 1].len)) {
        lines[i - 1].keep = 0;
      }
    }
  }

  char *out = (char *)malloc(sz + 1);
  if (!out) { free(lines); free(buf); return -1; }
  size_t out_len = 0;
  for (size_t i = 0; i < cnt; i++) {
    if (!lines[i].keep) continue;
    memcpy(out + out_len, lines[i].ptr, lines[i].len);
    out_len += lines[i].len;
  }
  int rc = ac_ini_write_atomic(ini_path, out, out_len);
  free(out);
  free(lines);
  free(buf);
  return rc;
}

static int ac_ini_enable_in_section(const char *ini_path, const char *section, const char *prx_path) {
  size_t sz = 0;
  char *buf = ac_ini_read_all(ini_path, &sz);

  size_t entry_len = strlen(prx_path);
  size_t sec_len = strlen(section);
  if (!buf || sz == 0) {
    free(buf);
    char fresh[512];
    int n = snprintf(fresh, sizeof(fresh), "%s\n%s\n", section, prx_path);
    if (n <= 0 || (size_t)n >= sizeof(fresh)) return -1;
    return ac_ini_write_atomic(ini_path, fresh, (size_t)n);
  }

  /* Scan sections: check if already active inside target section, and record section header end */
  int in_target = 0;
  size_t insert_at = (size_t)-1;
  size_t pos = 0;
  while (pos < sz) {
    size_t start = pos;
    while (pos < sz && buf[pos] != '\n') pos++;
    if (pos < sz && buf[pos] == '\n') pos++;
    const char *line = buf + start;
    size_t len = pos - start;

    const char *p = line;
    size_t rem = len;
    while (rem > 0 && (*p == ' ' || *p == '\t')) { p++; rem--; }
    if (rem > 0 && *p == '[') {
      in_target = ac_ini_is_section_header(line, len, section);
      if (in_target && insert_at == (size_t)-1) insert_at = pos;
      continue;
    }
    if (in_target && ac_ini_line_has_our_plugin(line, len, 1)) {
      free(buf);
      return 0;
    }
  }

  size_t extra = entry_len + sec_len + 32;
  char *out = (char *)malloc(sz + extra);
  if (!out) { free(buf); return -1; }
  size_t out_len = 0;

  if (insert_at != (size_t)-1) {
    memcpy(out, buf, insert_at);
    out_len = insert_at;
    if (out_len > 0 && out[out_len - 1] != '\n') out[out_len++] = '\n';
    memcpy(out + out_len, prx_path, entry_len);
    out_len += entry_len;
    out[out_len++] = '\n';
    memcpy(out + out_len, buf + insert_at, sz - insert_at);
    out_len += sz - insert_at;
  } else {
    memcpy(out, buf, sz);
    out_len = sz;
    if (out_len > 0 && out[out_len - 1] != '\n') out[out_len++] = '\n';
    out[out_len++] = '\n';
    memcpy(out + out_len, section, sec_len);
    out_len += sec_len;
    out[out_len++] = '\n';
    memcpy(out + out_len, prx_path, entry_len);
    out_len += entry_len;
    out[out_len++] = '\n';
  }

  int rc = ac_ini_write_atomic(ini_path, out, out_len);
  free(out);
  free(buf);
  return rc;
}

/* Cleanly adds prx_path under both [default] (all games & media/watching apps) and
 * [SceShellUI] (PS4 Home Menu / system sounds) without duplicates. */
static int ac_plugins_ini_enable_entry(const char *ini_path, const char *prx_path) {
  if (ac_ini_enable_in_section(ini_path, "[default]", prx_path) != 0) return -1;
  return ac_ini_enable_in_section(ini_path, "[SceShellUI]", prx_path);
}

#endif /* PS4_AIRCAST_PLUGINS_INI_H */
