// SPDX-License-Identifier: GPL-3.0-or-later
/* Root-privileged GoldHEN audio plugin manager (runs inside ps4aircast-daemon.elf).
 * Because the background daemon runs outside the app sandbox as uid 0, it can always
 * create/update /data/GoldHEN/plugins/ps4aircast_audio_tap.prx and safely edit
 * /data/GoldHEN/plugins.ini without EACCES permission failures. */
#ifndef PS4_AIRCAST_PLUGIN_MGR_H
#define PS4_AIRCAST_PLUGIN_MGR_H

#ifdef __cplusplus
extern "C" {
#endif

#define AIRCAST_GOLDHEN_DIR "/data/GoldHEN"
#define AIRCAST_GOLDHEN_PLUGINS_DIR "/data/GoldHEN/plugins"
#define AIRCAST_GOLDHEN_INI "/data/GoldHEN/plugins.ini"
#define AIRCAST_GOLDHEN_PRX "/data/GoldHEN/plugins/ps4aircast_audio_tap.prx"
#define AIRCAST_AUDIO_OPTOUT "/data/ps4aircast/audio_optout"

/* Automatically installs & registers the embedded PRX unless the user opted out.
 * Returns: 1 = newly created/repaired, 0 = already present or opted out, -1 = error. */
int aircast_plugin_ensure_auto(void);

/* Explicitly enables audio plugin (clears opt-out, writes PRX, adds plugins.ini entry). */
int aircast_plugin_enable(void);

/* Explicitly disables audio plugin (sets opt-out, removes ONLY our plugins.ini entry + PRX). */
int aircast_plugin_disable(void);

/* Returns 1 if PRX exists and is actively enabled in plugins.ini, 0 otherwise. */
int aircast_plugin_is_enabled(void);

#ifdef __cplusplus
}
#endif

#endif /* PS4_AIRCAST_PLUGIN_MGR_H */
