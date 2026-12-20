#!/usr/bin/env python3
"""Pre-shapes Arabic UI labels into visual LTR Arabic Presentation Forms-B
so stb_truetype on PS4 renders crisp connected Arabic typography without HarfBuzz."""
import os
import sys
import arabic_reshaper
from bidi.algorithm import get_display

STRINGS = {
    "AR_SUBTITLE": "بث شاشة البلايستيشن 4 مباشرة إلى الآيفون والجوال أثناء اللعب وتصفح القوائم",
    "AR_BG_HINT": "اضغط زر PS وشغّل أي لعبة أو تطبيق — البث يستمر تلقائياً بالخلفية بدون تقطيع",
    "AR_SCAN_TITLE": "امسح الباركود بكاميرا الآيفون",
    "AR_SCAN_SUB": "تأكد أن الجوال والبلايستيشن على نفس شبكة الواي فاي",
    "AR_SCAN_SUB_CLOUD": "يعمل من أي شبكة أو 5G — أرسل الرابط لأي شخص في أي مدينة!",
    "AR_BOOT_TITLE": "جاري تشغيل محرك البث — لحظات...",
    "AR_BOOT_SUB_CONNECT": "جاري الاتصال بـ GoldHEN BinLoader وتشغيل البث بالخلفية",
    "AR_BOOT_SUB_WAIT": "جاري تجهيز كرت الفيديو والشبكة — لا تغلق التطبيق",

    "AR_QR_MODE_CLOUD": "الرابط السحابي (مشاركة)",
    "AR_QR_MODE_WEB": "واي فاي محلي (8580)",
    "AR_QR_MODE_ALT": "واي فاي بديل (8080)",
    "AR_QR_MODE_VLC": "تطبيق VLC للآيفون",
    "AR_QR_MODE_HLS": "بث آيفون الأصلي (AirPlay)",

    "AR_ROW_QR_TITLE": "نوع الباركود ورابط المشاهدة",
    "AR_ROW_QR_SUB_CLOUD": "يعمل على كل الشبكات و5G — امسحه أو أرسله لأي شخص في أي مدينة بصوت وصورة",
    "AR_ROW_QR_SUB_WEB": "يفتح صفحة البث المحلي على نفس الواي فاي بأقل تأخير في سفاري الآيفون",
    "AR_ROW_QR_SUB_ALT": "نفس صفحة البث المحلي على المنفذ البديل 8080",
    "AR_ROW_QR_SUB_VLC": "رابط MPEG-TS مباشر بالصوت والصورة لتطبيق VLC أو Infuse أو OBS",
    "AR_ROW_QR_SUB_HLS": "بث Apple HLS المحلي يدعم AirPlay وصورة داخل صورة",

    "AR_ROW_QUAL_TITLE": "دقة وجودة البث (720p / 1080p / 2K / 4K)",
    "AR_ROW_QUAL_SUB": "اضغط للتبديل — PS4 Pro: 1080p60 · العادي/سليم: 720p60 ثابت بأعلى بت ريت",
    "AR_ROW_QUAL_SUB_FB": "رجع البث تلقائياً إلى 720p لأن الجهاز لم يقبل الدقة العالية — اضغط للمحاولة من جديد",
    "AR_QUAL_720": "720p · 10 Mbps",
    "AR_QUAL_1080": "1080p · 12 Mbps",
    "AR_QUAL_2K": "2K · 14 Mbps",
    "AR_QUAL_4K": "4K · 15 Mbps",
    "AR_QUAL_15": "فائقة 15 Mbps",
    "AR_QUAL_12": "عالية 12 Mbps",
    "AR_QUAL_10": "قياسية 10 Mbps",
    "AR_QUAL_8": "متوازنة 8 Mbps",
    "AR_QUAL_5": "سريعة 5 Mbps",

    "AR_ROW_REC_TITLE": "تسجيل اللعب على البلايستيشن",
    "AR_ROW_REC_SUB_OFF": "احفظ مقاطع اللعب مباشرة على الجهاز وحمّلها على الآيفون من المتصفح",
    "AR_ROW_REC_SUB_ON": "جاري التسجيل الآن — اضغط لإيقاف وحفظ المقطع",
    "AR_VAL_ON": "شغال",
    "AR_VAL_OFF": "متوقف",

    "AR_ROW_KF_TITLE": "تحديث فوري لإطار الصورة (Keyframe)",
    "AR_ROW_KF_SUB": "يرسل إطاراً جديداً فورياً لجميع الأجهزة المتصلة في حال ضعف الشبكة",

    "AR_ROW_RTMP_TITLE": "البث السحابي (الاستضافة / RTMP)",
    "AR_ROW_RTMP_SUB_IDLE": "اضغط لتشغيل البث على موقع الاستضافة أو اضغط مربع لتغيير رابط RTMP",
    "AR_ROW_RTMP_SUB_LIVE": "متصل بموقع الاستضافة الآن — يمدي أي شخص يفتح الرابط من أي مدينة",
    "AR_ROW_RTMP_SUB_CFG": "رابط الاستضافة محفوظ — اضغط لتشغيل البث السحابي أو مربع للتعديل",

    "AR_ROW_AUDIO_TITLE": "الصوت الشامل (النظام والألعاب والتطبيقات)",
    "AR_ROW_AUDIO_SUB_OFF": "متوقف يدوياً — اضغط لإعادة تفعيل الصوت الشامل في كل التطبيقات",
    "AR_ROW_AUDIO_SUB_ON": "مفعّل تلقائياً لقوائم السوني والألعاب ويوتيوب وتطبيقات المشاهدة (اضغط للإيقاف)",
    "AR_ROW_AUDIO_SUB_LIVE": "الصوت متصل الآن 48kHz ستيريو — مدمج في البث السحابي والمحلي",
    "AR_VAL_PLUGIN_ON": "تلقائي",
    "AR_VAL_PLUGIN_OFF": "متوقف",

    "AR_STATUS_LIVE": "البث شغال الآن",
    "AR_STATUS_STANDBY": "توقف مؤقت (Remote Play)",
    "AR_STATUS_DOWN": "المحرك متوقف!",
    "AR_AUDIO_LIVE": "الصوت: شغال",
    "AR_AUDIO_READY": "الصوت: جاهز",
    "AR_AUDIO_OFF": "الصوت: متوقف",
    "AR_VIEWERS": "المشاهدون",

    "AR_HINT_SELECT": "تحديد / تغيير",
    "AR_HINT_QR": "تبديل الباركود",
    "AR_HINT_PS": "العودة للألعاب (البث مستمر)",
    "AR_HINT_EXIT": "إخفاء الواجهة",

    "AR_TOAST_KF": "تم إرسال إطار تحديث فوري لجميع الأجهزة",
    "AR_TOAST_REC_ON": "بدأ تسجيل الفيديو على البلايستيشن",
    "AR_TOAST_REC_OFF": "تم حفظ التسجيل — يمكنك تحميله من صفحة الآيفون",
    "AR_TOAST_BR_OK": "تم تحديث جودة البث — جاري إعادة ضبط الصورة...",
    "AR_TOAST_BR_ERR": "أوقف التسجيل أولاً قبل تغيير الجودة",
    "AR_TOAST_Q_OK": "جاري تغيير الدقة — ثواني وترجع الصورة...",
    "AR_TOAST_QR_SW": "تم تبديل رمز الباركود",
    "AR_TOAST_RTMP_SAVED": "تم حفظ رابط RTMP على البلايستيشن",
    "AR_TOAST_RTMP_ON": "بدأ البث المباشر عبر RTMP",
    "AR_TOAST_RTMP_OFF": "تم إيقاف بث RTMP",
    "AR_TOAST_RTMP_ERR": "تعذر بدء بث RTMP — تأكد من الرابط والشبكة",
    "AR_TOAST_AUDIO_ON": "تم تفعيل صوت الألعاب تلقائياً — أعد فتح اللعبة مرة وحدة ليشتغل الصوت",
    "AR_TOAST_AUDIO_OFF": "تم إيقاف صوت الألعاب وحذف الإضافة من plugins.ini",
    "AR_TOAST_AUDIO_ERR": "تعذر تعديل plugins.ini — تحقق من صلاحيات /data/GoldHEN",
}


def c_escape_utf8(s: str) -> str:
    b = s.encode("utf-8")
    out = []
    for byte in b:
        if 32 <= byte <= 126 and byte not in (34, 92):
            out.append(chr(byte))
        else:
            out.append(f"\\x{byte:02x}")
    return "".join(out)


def main():
    out_path = sys.argv[1] if len(sys.argv) > 1 else "/home/antigravity/ps4-aircast/src/launcher/aircast_strings_ar.h"
    os.makedirs(os.path.dirname(out_path), exist_ok=True)
    used_cps = set()
    lines = [
        "/* Auto-generated pre-shaped Arabic strings (Presentation Forms-B, visual LTR) */",
        "#pragma once",
        "",
    ]
    for key, text in STRINGS.items():
        shaped = get_display(arabic_reshaper.reshape(text))
        for ch in shaped:
            if ord(ch) > 0x7E:
                used_cps.add(ord(ch))
        lines.append(f'/* {text} */')
        lines.append(f'#define {key} "{c_escape_utf8(shaped)}"')
        lines.append("")

    # Also emit the exact sorted table of non-ASCII codepoints used so the PS4 font
    # baker only bakes the exact glyphs needed (fast boot, minimal RAM!).
    extra_cps = sorted(used_cps | {
        0x00B7, 0x2014, 0x2026, 0x203A, 0x00D7, 0x25CB, 0x25B3, 0x25A1, 0x2605, 0x266A
    })
    lines.append(f"static const uint32_t k_aircast_extra_cps[{len(extra_cps)}] = {{")
    row = []
    for cp in extra_cps:
        row.append(f"0x{cp:04X}u")
        if len(row) == 10:
            lines.append("    " + ", ".join(row) + ",")
            row = []
    if row:
        lines.append("    " + ", ".join(row) + ",")
    lines.append("};")
    lines.append(f"#define AIRCAST_EXTRA_CP_COUNT {len(extra_cps)}")
    lines.append("")

    with open(out_path, "w", encoding="utf-8") as f:
        f.write("\n".join(lines))
    print(f"Generated {out_path} with {len(STRINGS)} Arabic strings and {len(extra_cps)} extra glyphs.")


if __name__ == "__main__":
    main()
