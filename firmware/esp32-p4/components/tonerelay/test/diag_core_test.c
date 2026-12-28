#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "diag_core.h"

int main(void)
{
    /* reset reasons: the ones that mean "the Box fell over" are flagged, a power-on, the RESET button and a planned restart are not */
    assert(diag_reset_unexpected(4) && diag_reset_unexpected(5) && diag_reset_unexpected(6) && diag_reset_unexpected(7));
    assert(diag_reset_unexpected(9) && diag_reset_unexpected(15));
    assert(!diag_reset_unexpected(0) && !diag_reset_unexpected(1) && !diag_reset_unexpected(2) && !diag_reset_unexpected(3));
    assert(!diag_reset_unexpected(8) && !diag_reset_unexpected(99) && !diag_reset_unexpected(-1));
    assert(strcmp(diag_reset_name(1), "power on") == 0);
    assert(strcmp(diag_reset_name(4), "crash") == 0);
    assert(strcmp(diag_reset_name(99), "unknown") == 0);

    diag_in_t d;
    memset(&d, 0, sizeof(d));
    d.uptime_s = 3600;
    d.reset_code = 4;
    d.boot_id = 0xabc123u;
    d.sta_up = true;
    d.rssi = -61;
    d.channel = 6;
    d.wifi_disconnects = 2;
    d.wifi_last_reason = 200;
    d.wifi_last_s_ago = 17;
    d.heap_free = 140000;
    d.heap_min = 61600;
    d.psram_free = 20000000;
    d.pedal_present = true;
    d.usb_enum_gen = 1;
    d.usb_attached = 1;
    d.built = "Dec 26 2026 12:00:00";
    char out[1024];
    int n = diag_json(out, sizeof(out), &d, "\"editing_probe\":{\"runs\":1}");
    assert(n == (int)strlen(out));
    assert(strstr(out, "\"boot_id\":\"00abc123\""));
    assert(strstr(out, "\"reset\":{\"code\":4,\"name\":\"crash\",\"unexpected\":true}"));
    assert(strstr(out, "\"wifi\":{\"joined\":true,\"rssi\":-61,\"channel\":6,\"disconnects\":2,\"last_reason\":200,\"last_s_ago\":17}"));
    assert(strstr(out, "\"internal_min\":61600"));
    assert(strstr(out, "\"pedal\":{\"present\":true,\"claimed\":false,\"appeared\":1,\"attached\":1,\"gone\":0,\"usb_drops\":0},\"editing_probe\":{\"runs\":1}}"));
    assert(out[0] == '{' && out[n - 1] == '}');

    /* cable drops: the start-up list and the host's own announcement report the same pedal twice: one arrival */
    pedal_count_t c = {0};
    pedal_count_attach(&c, false, true);
    pedal_count_attach(&c, true, true);
    assert(c.attached == 1 && c.gone == 0);
    /* an unplug and replug with a session open: the gone event, then the arrival */
    pedal_count_gone(&c, true);
    pedal_count_attach(&c, false, false);
    assert(c.attached == 2 && c.gone == 1);
    /* the same unplug reported a second time does not count again */
    pedal_count_gone(&c, true);
    pedal_count_gone(&c, false);
    assert(c.gone == 2);
    /* an unplug while idle that was never noticed: the arrival at the same address counts the drop too */
    pedal_count_attach(&c, true, false);
    assert(c.attached == 3 && c.gone == 3);
    /* a count in the report */
    d.usb_attached = c.attached;
    d.usb_gone = c.gone;
    diag_json(out, sizeof(out), &d, NULL);
    assert(strstr(out, "\"attached\":3,\"gone\":3,"));

    /* no extra fragment: no stray comma */
    n = diag_json(out, sizeof(out), &d, NULL);
    assert(strstr(out, "\"usb_drops\":0}}") && out[n - 1] == '}');
    n = diag_json(out, sizeof(out), &d, "");
    assert(strstr(out, "\"usb_drops\":0}}"));

    /* a buffer that is too small cuts the answer inside the buffer and ends the string */
    char small[40];
    memset(small, 'x', sizeof(small));
    n = diag_json(small, sizeof(small), &d, NULL);
    assert(n == (int)sizeof(small) - 1 && small[sizeof(small) - 1] == 0);
    assert(diag_json(small, 0, &d, NULL) == 0);

    printf("diag_core ok\n");
    return 0;
}
