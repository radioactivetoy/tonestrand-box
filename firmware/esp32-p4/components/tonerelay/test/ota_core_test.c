#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "ota_core.h"

static void image(uint8_t *h, uint16_t chip, const char *ver, const char *proj)
{
    memset(h, 0, OTA_HEAD_BYTES);
    h[0] = 0xE9;
    h[12] = (uint8_t)(chip & 0xff);
    h[13] = (uint8_t)(chip >> 8);
    uint32_t m = 0xABCD5432u;
    memcpy(h + 32, &m, 4); /* little-endian host assumed by the test */
    strncpy((char *)h + 32 + 16, ver, 32);
    strncpy((char *)h + 32 + 48, proj, 32);
}

int main(void)
{
    uint8_t h[OTA_HEAD_BYTES];
    ota_head_t o;

    image(h, OTA_CHIP_ESP32P4, "1.5.0", "hxbridge-p4");
    assert(ota_check_head(h, sizeof(h), "hxbridge-p4", &o) == OTA_HEAD_OK);
    assert(strcmp(o.version, "1.5.0") == 0 && strcmp(o.project, "hxbridge-p4") == 0);
    assert(ota_check_head(h, sizeof(h) - 1, "hxbridge-p4", &o) == OTA_HEAD_SHORT);
    assert(ota_check_head(h, sizeof(h), "other", &o) == OTA_HEAD_OTHER_APP);
    h[0] = 0x00;
    assert(ota_check_head(h, sizeof(h), "hxbridge-p4", &o) == OTA_HEAD_NOT_IMAGE);
    image(h, 0x0005, "1.5.0", "hxbridge-p4"); /* ESP32-C6 */
    assert(ota_check_head(h, sizeof(h), "hxbridge-p4", &o) == OTA_HEAD_WRONG_CHIP);
    image(h, OTA_CHIP_ESP32P4, "1.5.0", "hxbridge-p4");
    h[32] ^= 1;
    assert(ota_check_head(h, sizeof(h), "hxbridge-p4", &o) == OTA_HEAD_NO_APP_DESC);
    image(h, OTA_CHIP_ESP32P4, "1\"5\\0\x01", "hxbridge-p4"); /* quotes and control characters never reach a JSON answer */
    assert(ota_check_head(h, sizeof(h), NULL, &o) == OTA_HEAD_OK);
    assert(strchr(o.version, '"') == NULL && strchr(o.version, '\\') == NULL);

    assert(ota_version_cmp("1.5.0", "1.4.2") == 1);
    assert(ota_version_cmp("1.4.2", "1.4.2") == 0);
    assert(ota_version_cmp("1.4.1", "1.4.2") == -1);
    assert(ota_version_cmp("v1.10.0", "1.9.9") == 1);
    assert(ota_version_cmp("2", "1.9.9") == 1);
    assert(ota_version_cmp("1.5.0-rc1", "1.5.0") == 0);
    assert(ota_version_cmp("garbage", "0.0.0-ci.abc") == 0);
    assert(ota_version_cmp("", "0.1.0") == -1);
    assert(ota_version_is_prerelease("1.5.0-rc1") && !ota_version_is_prerelease("1.5.0"));

    uint8_t b[4];
    assert(ota_hex_len("00ff") == 4 && ota_hex_len("00fg") == 0 && ota_hex_len("") == 0);
    assert(ota_hex_decode("00FfA5c3", b, 4) && b[0] == 0 && b[1] == 0xff && b[2] == 0xa5 && b[3] == 0xc3);
    assert(!ota_hex_decode("00ff", b, 4) && !ota_hex_decode("00ff00ff0", b, 4));

    /* the trial */
    ota_trial_t t = {0};
    assert(ota_trial_step(&t, true, 5) == OTA_TRIAL_WAIT);
    assert(ota_trial_step(&t, true, 10) == OTA_TRIAL_WAIT);
    assert(ota_trial_step(&t, true, 15) == OTA_TRIAL_WAIT); /* healthy but too early */
    assert(ota_trial_step(&t, true, 45) == OTA_TRIAL_CONFIRM);
    t = (ota_trial_t){0};
    for (uint32_t s = 5; s < 45; s += 5) {
        assert(ota_trial_step(&t, s != 35, s) == OTA_TRIAL_WAIT); /* a bad report at 35 starts the count again */
    }
    assert(ota_trial_step(&t, true, 45) == OTA_TRIAL_WAIT); /* 40 and 45: two in a row */
    assert(ota_trial_step(&t, true, 50) == OTA_TRIAL_CONFIRM);
    t = (ota_trial_t){0};
    assert(ota_trial_step(&t, false, 100) == OTA_TRIAL_WAIT); /* never healthy: waits, then gives up */
    assert(ota_trial_step(&t, false, OTA_GIVE_UP_S - 1) == OTA_TRIAL_WAIT);
    assert(ota_trial_step(&t, false, OTA_GIVE_UP_S) == OTA_TRIAL_ROLLBACK);
    t = (ota_trial_t){0};
    assert(ota_trial_step(&t, true, 100) == OTA_TRIAL_WAIT && ota_trial_step(&t, true, 105) == OTA_TRIAL_WAIT && ota_trial_step(&t, true, 110) == OTA_TRIAL_CONFIRM);
    assert(ota_healthy(true, true, true) && ota_healthy(true, false, false) && !ota_healthy(true, true, false) && !ota_healthy(false, false, true));

    /* a start-up fault: the failed version left no trace and the reset was a fault */
    assert(ota_startup_fault("1.5.1", "1.5.0", "", true));
    assert(ota_startup_fault("1.5.1", "1.5.0", "1.5.0: confirmed after 57s", true)); /* an older note about another version */
    assert(!ota_startup_fault("1.5.1", "1.5.0", "1.5.1: started, on trial", true));  /* it started, so it really failed */
    assert(!ota_startup_fault("1.5.1", "1.5.0", "went back, 1.5.1: web socket not answering at 120s", true));
    assert(!ota_startup_fault("1.5.1", "1.5.0", "", false)); /* a power cut or a request is not a fault */
    assert(!ota_startup_fault("1.5.0", "1.5.0", "", true));  /* the running version is not the failed one */
    assert(!ota_startup_fault("", "1.5.0", "", true));
    {
        char n[12];
        ota_note_copy(n, sizeof(n), "ab\"c\\d\n");
        assert(strcmp(n, "ab_c_d_") == 0);
        ota_note_copy(n, sizeof(n), "0123456789abcdef"); /* cut, still ended */
        assert(strlen(n) == 11);
        char m[8] = "x\"y";
        ota_note_copy(m, sizeof(m), m); /* in place */
        assert(strcmp(m, "x_y") == 0);
    }
    puts("ota_core: ok");
    return 0;
}
