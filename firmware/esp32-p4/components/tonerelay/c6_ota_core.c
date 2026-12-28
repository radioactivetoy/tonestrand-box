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

c6_ota_verdict_t c6_ota_decide(c6_ver_t reported, c6_ver_t embedded, uint32_t tries, bool app_on_trial)
{
    if (is_zero(embedded)) {
        return C6_OTA_NO_NO_IMAGE; /* nothing to write */
    }
    c6_ota_verdict_t want;
    if (is_zero(reported)) {
        want = tries >= C6_OTA_MAX_TRIES ? C6_OTA_NO_GAVE_UP : C6_OTA_YES_BLANK;
    } else {
        int c = c6_ver_cmp(reported, embedded);
        if (c == 0) {
            return C6_OTA_NO_SAME;
        }
        if (c > 0) {
            return C6_OTA_NO_NEWER;
        }
        return C6_OTA_NO_OLDER; /* a chip with a readable version is left alone, as in 1.5.0 */
    }
    if (c6_ota_verdict_writes(want) && app_on_trial) {
        return C6_OTA_NO_ON_TRIAL;
    }
    return want;
}

bool c6_ota_verdict_writes(c6_ota_verdict_t v)
{
    return v == C6_OTA_YES_BLANK;
}

const char *c6_ota_verdict_name(c6_ota_verdict_t v)
{
    switch (v) {
    case C6_OTA_NO_SAME: return "same version";
    case C6_OTA_NO_NEWER: return "chip is newer, not going back";
    case C6_OTA_NO_GAVE_UP: return "blank, but already tried twice";
    case C6_OTA_NO_NO_IMAGE: return "no embedded version known";
    case C6_OTA_YES_BLANK: return "chip reports 0.0.0 or cannot be read";
    case C6_OTA_NO_OLDER: return "chip is older than the image, left alone";
    case C6_OTA_NO_ON_TRIAL: return "write due, but this version is still on trial";
    }
    return "unknown";
}
