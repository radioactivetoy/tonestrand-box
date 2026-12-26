#pragma once

/*
 * Whether the start-up should write the embedded image to the Wi-Fi chip (ESP32-C6), decided from version numbers only.
 * Plain C with no ESP-IDF headers, so test/c6_ota_core_test.c runs on a PC.
 *
 * The rule: write only when the chip reports 0.0.0 (nothing usable on it, as before), or when its version is strictly OLDER than the image
 * built into this firmware, and then at most C6_OTA_MAX_TRIES times in a row. Never write when the chip is equal or newer.
 */

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define C6_OTA_MAX_TRIES 2

typedef struct {
    uint32_t major, minor, patch;
} c6_ver_t;

typedef enum {
    C6_OTA_NO_SAME,    /* same version: nothing to do */
    C6_OTA_NO_NEWER,   /* the chip is newer than the embedded image: never go back */
    C6_OTA_NO_GAVE_UP, /* older, but already tried C6_OTA_MAX_TRIES times without the version changing */
    C6_OTA_NO_NO_IMAGE, /* no usable embedded version (not built in or unparsed) */
    C6_OTA_YES_BLANK,  /* the chip reports 0.0.0 */
    C6_OTA_YES_OLDER,  /* the chip is older than the embedded image */
} c6_ota_verdict_t;

/* -1, 0 or 1 as a is older than, equal to or newer than b. */
int c6_ver_cmp(c6_ver_t a, c6_ver_t b);
/* `embedded` 0.0.0 means "unknown". `tries` counts earlier unsuccessful writes while the chip stayed on the version it reports now. */
c6_ota_verdict_t c6_ota_decide(c6_ver_t reported, c6_ver_t embedded, uint32_t tries);
bool c6_ota_verdict_writes(c6_ota_verdict_t v);
const char *c6_ota_verdict_name(c6_ota_verdict_t v);

#ifdef __cplusplus
}
#endif
