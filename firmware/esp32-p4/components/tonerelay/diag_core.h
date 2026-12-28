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
    uint32_t usb_enum_gen; /* attach events + gone events since boot; kept for older ToneStrand, which reads it as "appeared" */
    uint32_t usb_attached; /* how often the pedal was seen arriving on the USB port since boot (1 is normal) */
    uint32_t usb_gone;     /* how often it was seen leaving: the number of cable drops */
    uint32_t usb_drops;
    const char *built; /* compile date and time: tells two builds apart, as the Box has no version number of its own */
} diag_in_t;

/* Counts of the pedal arriving on and leaving the USB port. usb.c feeds it; kept here so the rules run in a host test. */
typedef struct {
    uint32_t attached;
    uint32_t gone;
} pedal_count_t;

/* The pedal was noted on the USB port. `same_device_known`: the Box already thought a pedal was present at that address, so either the
 * start-up list and the host's own announcement both reported the same pedal (`in_startup_window`: not a new arrival), or the pedal
 * was unplugged and plugged back in without the unplug being noticed (count both the drop and the arrival). */
void pedal_count_attach(pedal_count_t *c, bool same_device_known, bool in_startup_window);
/* The pedal left the port. `was_present`: the Box thought it was there; a second report of the same unplug does not count. */
void pedal_count_gone(pedal_count_t *c, bool was_present);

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
