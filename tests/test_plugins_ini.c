// SPDX-License-Identifier: GPL-3.0-or-later
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../src/launcher/aircast_plugins_ini.h"

static void write_str(const char *path, const char *s) {
  FILE *f = fopen(path, "wb");
  assert(f != NULL);
  fwrite(s, 1, strlen(s), f);
  fclose(f);
}

static char *read_str(const char *path) {
  size_t len = 0;
  char *b = ac_ini_read_all(path, &len);
  assert(b != NULL);
  return b;
}

int main(void) {
  const char *ini = "/tmp/test_ac_plugins.ini";
  const char *prx = "/tmp/test_ps4aircast_audio_tap.prx";
  unlink(ini);
  unlink(prx);

  /* Case 1: Fresh install when plugins.ini doesn't exist yet */
  write_str(prx, "FAKEPRX");
  assert(ac_plugins_ini_is_installed(ini, prx) == 0);
  assert(ac_plugins_ini_enable_entry(ini, prx) == 0);
  assert(ac_plugins_ini_is_installed(ini, prx) == 1);
  const char *expected_fresh =
      "[default]\n/tmp/test_ps4aircast_audio_tap.prx\n\n"
      "[SceShellUI]\n/tmp/test_ps4aircast_audio_tap.prx\n";
  char *s1 = read_str(ini);
  assert(strcmp(s1, expected_fresh) == 0);
  free(s1);

  /* Idempotent enable */
  assert(ac_plugins_ini_enable_entry(ini, prx) == 0);
  s1 = read_str(ini);
  assert(strcmp(s1, expected_fresh) == 0);
  free(s1);

  /* Uninstall removes prx and empty [default] */
  assert(ac_plugins_ini_uninstall(ini, prx) == 0);
  assert(ac_plugins_ini_is_installed(ini, prx) == 0);
  struct stat st;
  assert(stat(prx, &st) != 0);
  s1 = read_str(ini);
  assert(strcmp(s1, "") == 0);
  free(s1);

  /* Case 2: Existing user plugins.ini with [default] + [CUSA12345] */
  const char *user_ini =
      "[default]\n"
      "/data/GoldHEN/plugins/game_patch.prx\n"
      "; user comment\n"
      "\n"
      "[CUSA12345]\n"
      "/data/GoldHEN/plugins/fps_unlock.prx\n";
  write_str(ini, user_ini);
  write_str(prx, "FAKEPRX");

  assert(ac_plugins_ini_enable_entry(ini, prx) == 0);
  assert(ac_plugins_ini_is_installed(ini, prx) == 1);
  char *s2 = read_str(ini);
  assert(strstr(s2, "game_patch.prx") != NULL);
  assert(strstr(s2, "fps_unlock.prx") != NULL);
  assert(strstr(s2, "; user comment") != NULL);
  assert(strstr(s2, prx) != NULL);
  /* Should NOT have created a duplicate [default] */
  char *first_def = strstr(s2, "[default]");
  assert(first_def != NULL && strstr(first_def + 9, "[default]") == NULL);
  free(s2);

  /* Uninstall must restore the EXACT original user plugins.ini byte-for-byte! */
  assert(ac_plugins_ini_uninstall(ini, prx) == 0);
  char *s3 = read_str(ini);
  assert(strcmp(s3, user_ini) == 0);
  free(s3);

  /* Case 3: Legacy v01.00 appended duplicate [default]\n/data/GoldHEN/plugins/ps4aircast_audio_tap.prx */
  const char *legacy_ini =
      "[default]\n"
      "/data/GoldHEN/plugins/afr.prx\n"
      "\n"
      "[default]\n"
      "/data/GoldHEN/plugins/ps4aircast_audio_tap.prx\n";
  write_str(ini, legacy_ini);
  write_str(prx, "FAKEPRX");
  assert(ac_plugins_ini_uninstall(ini, prx) == 0);
  char *s4 = read_str(ini);
  assert(strcmp(s4, "[default]\n/data/GoldHEN/plugins/afr.prx\n") == 0);
  free(s4);

  /* Case 4: User has only [CUSA00001] without [default] */
  const char *cusa_only = "[CUSA00001]\n/data/GoldHEN/plugins/cheat.prx\n";
  write_str(ini, cusa_only);
  write_str(prx, "FAKEPRX");
  assert(ac_plugins_ini_enable_entry(ini, prx) == 0);
  assert(ac_plugins_ini_is_installed(ini, prx) == 1);
  assert(ac_plugins_ini_uninstall(ini, prx) == 0);
  char *s5 = read_str(ini);
  assert(strcmp(s5, cusa_only) == 0);
  free(s5);

  unlink(ini);
  unlink(prx);
  printf("ALL plugins.ini SAFETY TESTS PASSED!\n");
  return 0;
}
