#include "c6_ota_core.h"

int c6_ver_cmp(c6_ver_t a, c6_ver_t b)
{
    if (a.major != b.major) {
        return a.major < b.major ? -1 : 1;
    }
    if (a.minor != b.minor) {
        return a.minor < b.minor ? -1 : 1;
    }
    if (a.patch != b.patch) {
        return a.patch < b.patch ? -1 : 1;
    }
    return 0;
}

static bool is_zero(c6_ver_t v)
{
    return v.major == 0 && v.minor == 0 && v.patch == 0;
}

c6_ota_verdict_t c6_ota_decide(c6_ver_t reported, c6_ver_t embedded, uint32_t tries)
{
    if (is_zero(reported)) {
        /* As before: a chip with nothing usable always gets the image (the first install on a blank board). */
        return C6_OTA_YES_BLANK;
    }
    if (is_zero(embedded)) {
        return C6_OTA_NO_NO_IMAGE;
    }
    int c = c6_ver_cmp(reported, embedded);
    if (c == 0) {
        return C6_OTA_NO_SAME;
    }
    if (c > 0) {
        return C6_OTA_NO_NEWER;
    }
    return tries >= C6_OTA_MAX_TRIES ? C6_OTA_NO_GAVE_UP : C6_OTA_YES_OLDER;
}

bool c6_ota_verdict_writes(c6_ota_verdict_t v)
{
    return v == C6_OTA_YES_BLANK || v == C6_OTA_YES_OLDER;
}

const char *c6_ota_verdict_name(c6_ota_verdict_t v)
{
    switch (v) {
    case C6_OTA_NO_SAME: return "same version";
    case C6_OTA_NO_NEWER: return "chip is newer, not going back";
    case C6_OTA_NO_GAVE_UP: return "older, but already tried twice";
    case C6_OTA_NO_NO_IMAGE: return "no embedded version known";
    case C6_OTA_YES_BLANK: return "chip reports 0.0.0";
    case C6_OTA_YES_OLDER: return "chip is older than the image";
    }
    return "unknown";
}
