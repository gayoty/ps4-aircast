# PS4 AirCast

تطبيق بث شاشة وصوت **PlayStation 4 (GoldHEN)** مباشرة إلى **الآيفون (Safari / Apple HLS / AirPlay / VLC)** وأي متصفح بجودة عالية وتأخير منخفض، مع باركود QR كبير على شاشة التلفزيون وواجهة عربية/إنجليزية كاملة.

**PS4 AirCast** is a self-contained jailbroken PS4 (GoldHEN) homebrew PKG (`ACST00001`) that streams PS4 gameplay, menus, YouTube, and media apps at 60 FPS with live universal 48 kHz stereo audio directly to iPhone Safari, Apple HLS/AirPlay, VLC, and external RTMP servers (YouTube / Twitch / Kick / custom VPS).

## المميزات الرئيسية / Key Features
- **بث فوري منخفض التأخير (MSE / ManagedMediaSource):** يشتغل مباشرة في سفاري الآيفون وأي متصفح بدون تطبيقات إضافية.
- **وضع آيفون الأصلي (Apple HLS + AirPlay + PiP):** بث H.264 + AAC مدمج مع دعم AirPlay وصورة داخل صورة.
- **دعم VLC / Infuse / OBS (`/stream.ts` & `/vlc.m3u`):** بث MPEG-TS متواصل بصوت AAC 48 kHz.
- **صوت شامل في كل مكان (`ps4aircast_audio_tap.prx`):** يلتقط الصوت من قوائم السوني (`[SceShellUI]`) والألعاب ويوتيوب وتطبيقات المشاهدة عبر GoldHEN مع تثبيت تلقائي وآمن.
- **جودات متعددة + تحكم بالبت ريت:** `720p60` / `1080p60` / `2K` / `4K` (مع حماية تلقائية لأجهزة PS4 العادية وPS4 Slim مقابل PS4 Pro) وبت ريت من `4` إلى `15 Mbps`.
- **بث خارجي RTMP مدمج:** بث مباشر إلى YouTube / Twitch / Kick أو أي سيرفر RTMP خاص.
- **باركود QR فوري + منفذان (`8580` و`8080`):** مسح مباشر بكاميرا الآيفون بدون الحاجة لكتابة IP يدوياً.

## هيكل المشروع / Repository Structure
- `src/launcher/` — PS4 1920×1080 TV Launcher (`eboot.bin`, OpenOrbis SDK, live Arabic/English UI + QR code).
- `src/daemon/` — Background capture & streaming modules (MPEG-TS/HLS muxer, UDP PCM → Web Audio & AAC-LC bridge, root GoldHEN plugin manager, LAN IP/quality/bitrate status).
- `src/plugin/ps4aircast_audio_tap.c` — Safe self-contained HDE64 GoldHEN universal audio tap PRX.
- `src/bootstrap/` — Flat-binary ELF bootstrapper for older GoldHEN BinLoader versions.
- `web/` — Mobile/desktop web player (`index.html` with `AudioBufferSourceNode` + iOS `navigator.audioSession` playback mode) and in-game overlay (`overlay.html`).
- `scripts/` — End-to-end PKG build & validation script (`build_pkg.sh`) and Arabic glyph generator (`gen_arabic_strings.py`).
- `tests/` — Host unit & render verification suites (`test_plugins_ini.c`, `test_mpegts_hls.c`, `render_tv_preview.c`).

## الترخيص والإسناد / License & Credits
Licensed under **GPL-3.0-or-later**. See [`NOTICE`](NOTICE) for full third-party open-source attributions (`PBS-Payload`, `orbiscast`, `vo-aacenc`, `OpenOrbis`, `ps4-payload-sdk`, `GoldHEN_Plugins_SDK`).
