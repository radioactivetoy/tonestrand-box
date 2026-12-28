#include "tonerelay.h"
#include "c6_ota_core.h"

#include <stdint.h>
#include <string.h>

#include "esp_hosted.h"
#include "esp_hosted_api_types.h"
#include "esp_hosted_ota.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"

#define TAG "tr_c6"
#define CHUNK 1400

#ifndef TONERELAY_C6_IMAGE_MAJOR
#define TONERELAY_C6_IMAGE_MAJOR 0
#define TONERELAY_C6_IMAGE_MINOR 0
#define TONERELAY_C6_IMAGE_PATCH 0
#endif

/* Earlier unsuccessful writes while the chip stayed on one version (NVS), so a chip that refuses an update is not written on every boot. */
static uint32_t tries_get(c6_ver_t seen)
{
    nvs_handle_t h;
    uint32_t v = 0, n = 0;
    if (nvs_open("tr_c6", NVS_READONLY, &h) != ESP_OK) {
        return 0;
    }
    if (nvs_get_u32(h, "seen", &v) == ESP_OK && v == ((seen.major << 20) | (seen.minor << 10) | seen.patch)) {
        (void)nvs_get_u32(h, "tries", &n);
    }
    nvs_close(h);
    return n;
}

static void tries_set(c6_ver_t seen, uint32_t n)
{
    nvs_handle_t h;
    if (nvs_open("tr_c6", NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    (void)nvs_set_u32(h, "seen", (seen.major << 20) | (seen.minor << 10) | seen.patch);
    (void)nvs_set_u32(h, "tries", n);
    (void)nvs_commit(h);
    nvs_close(h);
}

#if defined(TONERELAY_HAS_SLAVE_FW)
extern const uint8_t network_adapter_bin_start[] asm("_binary_network_adapter_bin_start");
extern const uint8_t network_adapter_bin_end[] asm("_binary_network_adapter_bin_end");
#endif

void tonerelay_c6_sync(void)
{
    /* One failed read must not look like a blank chip: ask up to three times, a second apart (the chip may still be starting). A chip that
     * stays unreadable counts as blank, as on a first install, but is written at most twice (c6_ota_decide). */
    esp_hosted_coprocessor_fwver_t ver = {0};
    int rc = ESP_FAIL;
    for (int attempt = 0; attempt < 3; attempt++) {
        memset(&ver, 0, sizeof(ver));
        rc = esp_hosted_get_coprocessor_fwversion(&ver);
        if (rc == ESP_OK) {
            break;
        }
        ESP_LOGW(TAG, "C6 version unread (%d), try %d of 3", rc, attempt + 1);
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
    c6_ver_t reported = {0, 0, 0};
    if (rc == ESP_OK) {
        reported.major = ver.major1;
        reported.minor = ver.minor1;
        reported.patch = ver.patch1;
        ESP_LOGI(TAG, "C6 firmware %lu.%lu.%lu", (unsigned long)reported.major, (unsigned long)reported.minor, (unsigned long)reported.patch);
    } else {
        ESP_LOGW(TAG, "C6 version unreadable after 3 tries; treating as 0.0.0 (blank)");
    }
    c6_ver_t embedded = {TONERELAY_C6_IMAGE_MAJOR, TONERELAY_C6_IMAGE_MINOR, TONERELAY_C6_IMAGE_PATCH};
    /* A new application installed over Wi-Fi is on trial until it confirms itself; the restart after a write would roll it back. */
    esp_ota_img_states_t st = ESP_OTA_IMG_UNDEFINED;
    const esp_partition_t *run = esp_ota_get_running_partition();
    bool on_trial = run && esp_ota_get_state_partition(run, &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY;
    uint32_t tries = tries_get(reported);
    c6_ota_verdict_t verdict = c6_ota_decide(reported, embedded, tries, on_trial);
    ESP_LOGI(TAG, "C6 image %lu.%lu.%lu embedded, %u earlier tries: %s", (unsigned long)embedded.major, (unsigned long)embedded.minor,
             (unsigned long)embedded.patch, (unsigned)tries, c6_ota_verdict_name(verdict));
    if (!c6_ota_verdict_writes(verdict)) {
        if (verdict == C6_OTA_NO_SAME && tries != 0) {
            tries_set(reported, 0);
        }
        return;
    }
    /* Counted before the write, so an update that crashes half way or is refused still counts. */
    tries_set(reported, tries + 1);

#if !defined(TONERELAY_HAS_SLAVE_FW)
    ESP_LOGW(TAG, "C6 needs an update but no network_adapter.bin was built in");
    return;
#else
    const uint8_t *fw = network_adapter_bin_start;
    size_t len = (size_t)(network_adapter_bin_end - network_adapter_bin_start);
    if (len < 256) {
        ESP_LOGE(TAG, "embedded C6 image too small (%u)", (unsigned)len);
        return;
    }
    ESP_LOGW(TAG, "C6 update (%s): writing %u-byte hosted slave image", c6_ota_verdict_name(verdict), (unsigned)len);

    esp_err_t err = esp_hosted_slave_ota_begin();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "C6 OTA begin failed: %s", esp_err_to_name(err));
        return;
    }
    size_t off = 0;
    uint8_t chunk[CHUNK];
    while (off < len) {
        size_t n = len - off;
        if (n > CHUNK) {
            n = CHUNK;
        }
        memcpy(chunk, fw + off, n);
        err = esp_hosted_slave_ota_write(chunk, (uint32_t)n);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "C6 OTA write failed at %u: %s", (unsigned)off, esp_err_to_name(err));
            (void)esp_hosted_slave_ota_end();
            return;
        }
        off += n;
    }
    err = esp_hosted_slave_ota_end();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "C6 OTA end failed: %s", esp_err_to_name(err));
        return;
    }
    err = esp_hosted_slave_ota_activate();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "C6 OTA activate: %s (ok on old slave)", esp_err_to_name(err));
    }
    ESP_LOGI(TAG, "C6 OTA done; restarting host");
    vTaskDelay(pdMS_TO_TICKS(500));
/* No session to close here: this restart is part of the start-up, before any client has the pedal. */
    esp_restart();
#endif
}
