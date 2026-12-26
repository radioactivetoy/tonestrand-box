#pragma once

/*
 * The Box's health report (GET /api/diag, used by ToneStrand's Gig check): one small JSON object with what is known without touching the pedal.
 * Plain C with no ESP-IDF headers, so test/diag_core_test.c runs on a PC. diag.c collects the numbers and serves the answer.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t uptime_s;
    int reset_code;    /* esp_reset_reason() of this boot */
    uint32_t boot_id;  /* random number chosen at each boot: a client that sees another one knows the Box has restarted */
    bool sta_up;       /* joined the router */
    int rssi, channel; /* of the router link; 0 when not joined */
    uint32_t wifi_disconnects;
    int wifi_last_reason;
    uint32_t wifi_last_s_ago;
    uint32_t heap_free, heap_min, psram_free;
    bool pedal_present, pedal_claimed;
    uint32_t usb_enum_gen; /* how often the pedal has appeared on the USB port since boot */
    uint32_t usb_drops;
    const char *built; /* compile date and time: tells two builds apart, as the Box has no version number of its own */
} diag_in_t;

/* The name of esp_reset_reason()'s value (ESP_RST_*), as plain words; "unknown" for a value this list does not have. */
const char *diag_reset_name(int code);
/* True when the chip restarted on its own because something went wrong (crash, watchdog, power dip), not because of power-on, the RESET
 * button or a restart the firmware asked for. */
bool diag_reset_unexpected(int code);

/* Writes the whole answer, `{"ok":true,...}`. `extra` is a ready JSON fragment such as `"editing_probe":{...}` (no leading comma), or NULL.
 * Returns the length; if the buffer is too small, the answer is cut and still ends in `}` where it can, never longer than cap - 1. */
int diag_json(char *out, size_t cap, const diag_in_t *in, const char *extra);

#ifdef __cplusplus
}
#endif
