#pragma once

/*
 * Whether the start-up should write the embedded image to the Wi-Fi chip (ESP32-C6), decided from version numbers only.
 * Plain C with no ESP-IDF headers, so test/c6_ota_core_test.c runs on a PC.
 *
 * The rule: write only when the chip reports 0.0.0 or its version cannot be read at all (nothing usable on it: the first install on a blank
 * board), or when its version is strictly OLDER than the image built into this firmware, and then at most C6_OTA_MAX_TRIES times in a row
 * (the blank case too). Never write when the chip is equal or newer, and never from an application that is still on trial after an update
 * over Wi-Fi: the restart that follows a write would send it back to the old version. It writes at a later start, once confirmed.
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
    C6_OTA_NO_ON_TRIAL, /* a write is due, but this application has not confirmed itself yet: wait for a later start */
} c6_ota_verdict_t;

/* -1, 0 or 1 as a is older than, equal to or newer than b. */
int c6_ver_cmp(c6_ver_t a, c6_ver_t b);
/* `embedded` 0.0.0 means "unknown". `tries` counts earlier unsuccessful writes while the chip stayed on the version it reports now (for a chip that
 * is blank or unreadable: on 0.0.0). `reported` is 0.0.0 for a chip that reported that or whose version could not be read (after the retries).
 * `app_on_trial`: this application is a new version that has not confirmed itself yet. */
c6_ota_verdict_t c6_ota_decide(c6_ver_t reported, c6_ver_t embedded, uint32_t tries, bool app_on_trial);
bool c6_ota_verdict_writes(c6_ota_verdict_t v);
const char *c6_ota_verdict_name(c6_ota_verdict_t v);

#ifdef __cplusplus
}
#endif
