#pragma once

/*
 * The checks of an update image that need no ESP-IDF: which version it carries, whether it is older than the running one, whether its first
 * bytes look like an ESP32-P4 application, and whether a hex string is what it should be. Plain C so test/ota_core_test.c runs on a PC.
 * ota.c does the receiving, the signature and the flash.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* An application image starts with a 24-byte header, an 8-byte segment header, then the app description (256 bytes). The first 288 bytes are enough. */
#define OTA_HEAD_BYTES 288
#define OTA_CHIP_ESP32P4 0x0012

typedef enum {
    OTA_HEAD_OK = 0,
    OTA_HEAD_SHORT,       /* fewer than OTA_HEAD_BYTES bytes */
    OTA_HEAD_NOT_IMAGE,   /* does not start with the image magic 0xE9 */
    OTA_HEAD_WRONG_CHIP,  /* built for another chip */
    OTA_HEAD_NO_APP_DESC, /* no application description where it belongs: not an application */
    OTA_HEAD_OTHER_APP,   /* another project than the running one */
} ota_head_result_t;

typedef struct {
    char version[33];
    char project[33];
} ota_head_t;

/* Reads `head` (the first bytes of an image). `running_project` is the name the running firmware has; the image must carry the same. */
ota_head_result_t ota_check_head(const uint8_t *head, size_t len, const char *running_project, ota_head_t *out);

/* Parses "1.5.0", "v1.5.0" or "1.5.0-rc1" (the part after the third number is ignored). False when it does not start with a number. */
bool ota_version_parse(const char *s, uint32_t out[3]);

/* -1 when `candidate` is older than `running`, 0 when equal, 1 when newer. A version that does not parse counts as 0.0.0. */
int ota_version_cmp(const char *candidate, const char *running);

/* A pre-release or a CI build ("1.5.0-rc1", "0.0.0-ci.abc1234") is not a release. */
bool ota_version_is_prerelease(const char *s);

/* `hex` holds exactly 2 * n hex digits (either case); writes n bytes. */
bool ota_hex_decode(const char *hex, uint8_t *out, size_t n);

/* How many hex digits `hex` has when all of its characters are hex digits (0 for an empty or invalid string). */
size_t ota_hex_len(const char *hex);

/* The trial of a new version. It confirms itself only when it has been healthy, not merely when it has been running: every few seconds the caller
 * reports whether the Box is healthy (ota_healthy) and asks what to do. Confirm after OTA_CONFIRM_AFTER_S seconds with OTA_GOOD_IN_A_ROW healthy
 * reports in a row; go back to the old version when it still has not got there after OTA_GIVE_UP_S (long enough for a slow Wi-Fi). */
#define OTA_CONFIRM_AFTER_S 45
#define OTA_GIVE_UP_S 120
#define OTA_GOOD_IN_A_ROW 3

typedef struct {
    uint32_t good_in_a_row;
} ota_trial_t;

typedef enum { OTA_TRIAL_WAIT = 0, OTA_TRIAL_CONFIRM, OTA_TRIAL_ROLLBACK } ota_trial_verdict_t;

ota_trial_verdict_t ota_trial_step(ota_trial_t *t, bool healthy, uint32_t elapsed_s);

/* Healthy: the web server's own task ran a job we queued (`http_ok`), and the Wi-Fi is joined whenever the old version had it joined when the update
 * was taken (`sta_was_up`): a router that is simply off during the update does not count against a good version. */
bool ota_healthy(bool http_ok, bool sta_was_up, bool sta_up);

/* Did the version that the bootloader marked bad (failed_version) die at its very first start, before any of our code ran? Yes when: it is not the
 * running version, the trial note holds no trace of it (a version that really failed wrote "started" or its own verdict), and the last reset was
 * a fault (panic, watchdog, brown-out), not a power-on or a request. */
/* Copies a note into dst (cap bytes, always ended), turning every character that cannot go into a JSON string into '_'. src may be dst. */
void ota_note_copy(char *dst, size_t cap, const char *src);

bool ota_startup_fault(const char *failed_version, const char *running_version, const char *note, bool reset_was_fault);

#ifdef __cplusplus
}
#endif
