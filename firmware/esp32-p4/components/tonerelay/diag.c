/* GET /api/diag: the Box's health in one answer, for ToneStrand's Gig check (docs: firmware/docs/diag-protocol.md).
 * It only reads counters the Box keeps anyway: it does not open the pedal, so it is safe to ask at any time, also during a session. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_random.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_timer.h"

#include "diag_core.h"
#include "tonerelay.h"

bool tonerelay_relay_token_ok(httpd_req_t *req);

_Static_assert(ESP_RST_POWERON == 1 && ESP_RST_EXT == 2 && ESP_RST_SW == 3 && ESP_RST_PANIC == 4 && ESP_RST_INT_WDT == 5 &&
                   ESP_RST_TASK_WDT == 6 && ESP_RST_WDT == 7 && ESP_RST_DEEPSLEEP == 8 && ESP_RST_BROWNOUT == 9 && ESP_RST_SDIO == 10,
               "diag_core.c names esp_reset_reason_t values");

static uint32_t s_boot_id;

/* TEST BUILD ONLY (memory tuning): the least free stack, in bytes, each known task has had since it started, and the largest free internal block. */
static int stacks_json(char *out, size_t cap)
{
    static const char *const names[] = {"main", "httpd", "usb-op", "cat-load", "pthread", "usb_lib", "usb_cli", "audcap", "console", "tiT", "sdio_read", "sdio_write", "wifi", "ble_rst"};
    int n = snprintf(out, cap, "\"stacks\":{\"largest_internal_block\":%u", (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]) && n > 0 && (size_t)n < cap; i++) {
        TaskHandle_t t = xTaskGetHandle(names[i]);
        if (t) {
            n += snprintf(out + n, cap - (size_t)n, ",\"%s\":%u", names[i], (unsigned)uxTaskGetStackHighWaterMark(t));
        }
    }
    if (n > 0 && (size_t)n + 2 < cap) {
        n += snprintf(out + n, cap - (size_t)n, "}");
    }
    return n;
}

static esp_err_t diag_api(httpd_req_t *req)
{
    httpd_resp_set_type(req, "application/json");
    if (!tonerelay_relay_token_ok(req)) {
        httpd_resp_set_status(req, "401 Unauthorized");
        return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"unauthorized\"}");
    }
    diag_in_t d = {0};
    d.uptime_s = (uint32_t)(esp_timer_get_time() / 1000000);
    d.reset_code = (int)esp_reset_reason();
    d.boot_id = s_boot_id;
    d.sta_up = tonerelay_wifi_sta_up();
    d.rssi = tonerelay_wifi_rssi(&d.channel);
    tonerelay_wifi_diag(&d.wifi_disconnects, &d.wifi_last_reason, &d.wifi_last_s_ago);
    d.heap_free = (uint32_t)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    d.heap_min = (uint32_t)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    d.psram_free = (uint32_t)heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    d.pedal_present = helix_usb_present();
    d.pedal_claimed = helix_usb_claimed();
    d.usb_enum_gen = helix_usb_enum_gen();
    uint32_t in_ok, tx_ok, parked, queued;
    int32_t last_n, last_st;
    helix_usb_stats(&d.usb_drops, &in_ok, &tx_ok, &last_n, &last_st, &parked, &queued);
    d.built = __DATE__ " " __TIME__;
    char probe[1024];
    int pn = tonerelay_audcap_probe_json(probe, sizeof(probe));
    if (pn <= 0 || (size_t)pn >= sizeof(probe) - 1) {
        probe[0] = 0;
    }
    char stacks[360];
    int sn = stacks_json(stacks, sizeof(stacks));
    if (sn > 0 && (size_t)sn < sizeof(stacks) && strlen(probe) + (size_t)sn + 2 < sizeof(probe)) {
        if (probe[0]) {
            strcat(probe, ",");
        }
        strcat(probe, stacks);
    }
    char *out = malloc(1536);
    if (!out) {
        httpd_resp_set_status(req, "500 Internal Server Error");
        return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"no_memory\"}");
    }
    diag_json(out, 1536, &d, probe);
    esp_err_t e = httpd_resp_sendstr(req, out);
    free(out);
    return e;
}

void tonerelay_diag_register(void *handle)
{
    s_boot_id = esp_random();
    const httpd_uri_t diag = {.uri = "/api/diag", .method = HTTP_GET, .handler = diag_api};
    httpd_register_uri_handler((httpd_handle_t)handle, &diag);
}
