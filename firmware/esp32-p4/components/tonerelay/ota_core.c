#include "ota_core.h"

#include <string.h>

#define APP_DESC_OFFSET 32
#define APP_DESC_MAGIC 0xABCD5432u

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void copy_name(char *dst, const uint8_t *src)
{
    size_t i = 0;
    for (; i < 32 && src[i]; i++) {
        unsigned char c = src[i];
        dst[i] = (c < 0x20 || c > 0x7e || c == '"' || c == '\\') ? '_' : (char)c;
    }
    dst[i] = 0;
}

ota_head_result_t ota_check_head(const uint8_t *head, size_t len, const char *running_project, ota_head_t *out)
{
    if (!head || len < OTA_HEAD_BYTES) {
        return OTA_HEAD_SHORT;
    }
    if (head[0] != 0xE9) {
        return OTA_HEAD_NOT_IMAGE;
    }
    uint16_t chip = (uint16_t)(head[12] | (head[13] << 8));
    if (chip != OTA_CHIP_ESP32P4) {
        return OTA_HEAD_WRONG_CHIP;
    }
    const uint8_t *d = head + APP_DESC_OFFSET;
    if (rd32(d) != APP_DESC_MAGIC) {
        return OTA_HEAD_NO_APP_DESC;
    }
    ota_head_t h;
    copy_name(h.version, d + 16);
    copy_name(h.project, d + 48);
    if (out) {
        *out = h;
    }
    if (running_project && strcmp(h.project, running_project) != 0) {
        return OTA_HEAD_OTHER_APP;
    }
    return OTA_HEAD_OK;
}

bool ota_version_parse(const char *s, uint32_t out[3])
{
    out[0] = out[1] = out[2] = 0;
    if (!s) {
        return false;
    }
    if (*s == 'v' || *s == 'V') {
        s++;
    }
    if (*s < '0' || *s > '9') {
        return false;
    }
    for (int i = 0; i < 3; i++) {
        uint32_t v = 0;
        int digits = 0;
        while (*s >= '0' && *s <= '9') {
            if (digits++ < 6) {
                v = v * 10 + (uint32_t)(*s - '0');
            }
            s++;
        }
        out[i] = v;
        if (i < 2) {
            if (*s != '.') {
                break;
            }
            s++;
            if (*s < '0' || *s > '9') {
                break;
            }
        }
    }
    return true;
}

int ota_version_cmp(const char *candidate, const char *running)
{
    uint32_t a[3], b[3];
    (void)ota_version_parse(candidate, a);
    (void)ota_version_parse(running, b);
    for (int i = 0; i < 3; i++) {
        if (a[i] != b[i]) {
            return a[i] < b[i] ? -1 : 1;
        }
    }
    return 0;
}

bool ota_version_is_prerelease(const char *s)
{
    return s && strchr(s, '-') != NULL;
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

size_t ota_hex_len(const char *hex)
{
    size_t n = 0;
    if (!hex) {
        return 0;
    }
    for (; hex[n]; n++) {
        if (hexval(hex[n]) < 0) {
            return 0;
        }
    }
    return n;
}

ota_trial_verdict_t ota_trial_step(ota_trial_t *t, bool healthy, uint32_t elapsed_s)
{
    t->good_in_a_row = healthy ? t->good_in_a_row + 1 : 0;
    if (elapsed_s >= OTA_CONFIRM_AFTER_S && t->good_in_a_row >= OTA_GOOD_IN_A_ROW) {
        return OTA_TRIAL_CONFIRM;
    }
    return elapsed_s >= OTA_GIVE_UP_S ? OTA_TRIAL_ROLLBACK : OTA_TRIAL_WAIT;
}

bool ota_healthy(bool http_ok, bool sta_was_up, bool sta_up)
{
    return http_ok && (!sta_was_up || sta_up);
}

bool ota_hex_decode(const char *hex, uint8_t *out, size_t n)
{
    if (!hex || ota_hex_len(hex) != 2 * n) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        out[i] = (uint8_t)((hexval(hex[2 * i]) << 4) | hexval(hex[2 * i + 1]));
    }
    return true;
}

bool ota_startup_fault(const char *failed_version, const char *running_version, const char *note, bool reset_was_fault)
{
    if (!failed_version || !failed_version[0] || !running_version || !note || !reset_was_fault) {
        return false;
    }
    if (strcmp(failed_version, running_version) == 0) {
        return false;
    }
    return strstr(note, failed_version) == NULL;
}

void ota_note_copy(char *dst, size_t cap, const char *src)
{
    if (!dst || cap == 0) {
        return;
    }
    size_t i = 0;
    for (; src && src[i] && i + 1 < cap; i++) {
        unsigned char ch = (unsigned char)src[i];
        dst[i] = (ch == '"' || ch == '\\' || ch < 0x20) ? '_' : (char)ch;
    }
    dst[i] = 0;
}
