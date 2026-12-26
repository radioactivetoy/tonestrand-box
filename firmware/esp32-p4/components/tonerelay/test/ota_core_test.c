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

    puts("ota_core: ok");
    return 0;
}
