#include "diag_core.h"

#include <stdio.h>
#include <string.h>

/* The numbers are esp_reset_reason_t (esp_system.h); diag.c checks them against the real enum at compile time. */
const char *diag_reset_name(int code)
{
    switch (code) {
    case 0: return "unknown";
    case 1: return "power on";
    case 2: return "reset button or pin";
    case 3: return "restart asked for by the firmware";
    case 4: return "crash";
    case 5: return "watchdog (interrupt)";
    case 6: return "watchdog (task)";
    case 7: return "watchdog";
    case 8: return "wake from deep sleep";
    case 9: return "power dip (brownout)";
    case 10: return "SDIO reset";
    case 11: return "USB reset";
    case 12: return "debugger reset";
    case 13: return "eFuse error";
    case 14: return "power glitch";
    case 15: return "CPU lock-up";
    default: return "unknown";
    }
}

bool diag_reset_unexpected(int code)
{
    switch (code) {
    case 4: case 5: case 6: case 7: case 9: case 13: case 14: case 15:
        return true;
    default:
        return false;
    }
}

void pedal_count_attach(pedal_count_t *c, bool same_device_known, bool in_startup_window)
{
    if (same_device_known) {
        if (in_startup_window) {
            return;
        }
        c->gone++;
    }
    c->attached++;
}

void pedal_count_gone(pedal_count_t *c, bool was_present)
{
    if (was_present) {
        c->gone++;
    }
}

int diag_json(char *out, size_t cap, const diag_in_t *in, const char *extra)
{
    if (cap == 0) {
        return 0;
    }
    int n = snprintf(out, cap,
                     "{\"ok\":true,\"version\":1,\"built\":\"%s\",\"uptime_s\":%lu,\"boot_id\":\"%08lx\","
                     "\"reset\":{\"code\":%d,\"name\":\"%s\",\"unexpected\":%s},"
                     "\"wifi\":{\"joined\":%s,\"rssi\":%d,\"channel\":%d,\"disconnects\":%lu,\"last_reason\":%d,\"last_s_ago\":%lu},"
                     "\"memory\":{\"internal_free\":%lu,\"internal_min\":%lu,\"psram_free\":%lu},"
                     "\"pedal\":{\"present\":%s,\"claimed\":%s,\"appeared\":%lu,\"attached\":%lu,\"gone\":%lu,\"usb_drops\":%lu}%s%s}",
                     in->built ? in->built : "", (unsigned long)in->uptime_s, (unsigned long)in->boot_id, in->reset_code,
                     diag_reset_name(in->reset_code), diag_reset_unexpected(in->reset_code) ? "true" : "false", in->sta_up ? "true" : "false",
                     in->rssi, in->channel, (unsigned long)in->wifi_disconnects, in->wifi_last_reason, (unsigned long)in->wifi_last_s_ago,
                     (unsigned long)in->heap_free, (unsigned long)in->heap_min, (unsigned long)in->psram_free,
                     in->pedal_present ? "true" : "false", in->pedal_claimed ? "true" : "false", (unsigned long)in->usb_enum_gen,
                     (unsigned long)in->usb_attached, (unsigned long)in->usb_gone, (unsigned long)in->usb_drops, extra && extra[0] ? "," : "", extra && extra[0] ? extra : "");
    if (n < 0) {
        return 0;
    }
    if ((size_t)n >= cap) {
        out[cap - 1] = 0;
        return (int)cap - 1;
    }
    return n;
}
