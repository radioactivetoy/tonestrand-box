/* Workaround for a start-up "Store access fault" on ESP32-P4 chip v3.x (esp-idf issue 19369).
 *
 * Espressif confirmed in that issue: with the L1 data cache's undocumented arbitration field (CACHE_L1_DCACHE_CTRL_REG bits 15:8,
 * "l1_dcache_undef_op") at 1, 2 or 3 the chip can livelock or fault; 0 (round-robin, hold the bus until the fetch completes) avoids it.
 * ESP-IDF 6.1 writes 2 ("arbitrary") for speed in cache_hal_init(); ESP-IDF 5.5.x never writes the field, so whatever the ROM or
 * bootloader left in it stays. This sets it to 0 early (before ESP-Hosted's constructor, the scheduler and the first task stacks) and
 * logs the value found and the value now. Remove it when the ESP-IDF this project builds with contains Espressif's own fix.
 * Only for chip revision v3 and later: older chips have a different register layout. */
#include <stdbool.h>
#include <stdint.h>
#include "esp_log.h"
#include "hal/efuse_hal.h"
#include "soc/soc.h"

#define TAG "cache_arb"
#define L1_DCACHE_CTRL_REG (DR_REG_CACHE_BASE + 0x4)
#define UNDEF_OP_SHIFT 8
#define UNDEF_OP_MASK (0xffu << UNDEF_OP_SHIFT)

static uint32_t s_found = 0xffffffffu;
static bool s_applied;

static void __attribute__((constructor(101))) cache_arb_early(void)
{
    if (efuse_hal_get_major_chip_version() < 3) {
        return;
    }
    uint32_t v = REG_READ(L1_DCACHE_CTRL_REG);
    s_found = (v & UNDEF_OP_MASK) >> UNDEF_OP_SHIFT;
    REG_WRITE(L1_DCACHE_CTRL_REG, v & ~UNDEF_OP_MASK);
    s_applied = true;
    ESP_LOGI(TAG, "L1 D-cache arbitration field was 0x%02x, set to 0x%02x", (unsigned)s_found,
             (unsigned)((REG_READ(L1_DCACHE_CTRL_REG) & UNDEF_OP_MASK) >> UNDEF_OP_SHIFT));
}

/* Called from tonerelay_start so this file is always linked; logs the field again once the system is up. */
void tonerelay_cache_arb_report(void)
{
    ESP_LOGI(TAG, "%s; L1 D-cache arbitration field now 0x%02x (found 0x%02x at start)", s_applied ? "active" : "not applied (chip older than v3)",
             (unsigned)((REG_READ(L1_DCACHE_CTRL_REG) & UNDEF_OP_MASK) >> UNDEF_OP_SHIFT), (unsigned)s_found);
}
