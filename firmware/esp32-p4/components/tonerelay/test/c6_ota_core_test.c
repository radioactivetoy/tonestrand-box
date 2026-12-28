#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "c6_ota_core.h"

static c6_ver_t V(uint32_t a, uint32_t b, uint32_t c)
{
    c6_ver_t v = {a, b, c};
    return v;
}

int main(void)
{
    c6_ver_t emb = V(2, 12, 13);

    /* the maintainer's Box: the chip reports 2.12.13 and the image is 2.12.13: never written, with any number of earlier tries. */
    assert(c6_ota_decide(V(2, 12, 13), emb, 0, false) == C6_OTA_NO_SAME);
    assert(c6_ota_decide(V(2, 12, 13), emb, 99, false) == C6_OTA_NO_SAME);
    assert(c6_ota_decide(V(2, 12, 13), emb, 0, true) == C6_OTA_NO_SAME); /* on trial changes nothing when nothing is due */
    /* A chip that is newer (or reports a bigger number than we know) is left alone. */
    assert(c6_ota_decide(V(2, 12, 14), emb, 0, false) == C6_OTA_NO_NEWER);
    assert(c6_ota_decide(V(2, 13, 0), emb, 0, false) == C6_OTA_NO_NEWER);
    assert(c6_ota_decide(V(3, 0, 0), emb, 0, false) == C6_OTA_NO_NEWER);
    /* The host's own version is lower than the chip's: still nothing. */
    assert(c6_ota_decide(V(2, 12, 13), V(2, 12, 0), 0, false) == C6_OTA_NO_NEWER);
    /* A chip that reports any readable version older than the image is left alone (as in 1.5.0), with any number of earlier tries and on trial or not. */
    assert(c6_ota_decide(V(2, 12, 12), emb, 0, false) == C6_OTA_NO_OLDER);
    assert(c6_ota_decide(V(2, 11, 99), emb, 1, false) == C6_OTA_NO_OLDER);
    assert(c6_ota_decide(V(1, 99, 99), emb, 2, false) == C6_OTA_NO_OLDER);
    assert(c6_ota_decide(V(0, 0, 1), emb, 0, false) == C6_OTA_NO_OLDER);
    assert(c6_ota_decide(V(2, 12, 12), emb, 0, true) == C6_OTA_NO_OLDER);
    /* A blank or unreadable chip (0.0.0) gets the image on a first install, and also only twice: a read that fails at every start cannot loop. */
    assert(c6_ota_decide(V(0, 0, 0), emb, 0, false) == C6_OTA_YES_BLANK);
    assert(c6_ota_decide(V(0, 0, 0), emb, 1, false) == C6_OTA_YES_BLANK);
    assert(c6_ota_decide(V(0, 0, 0), emb, 2, false) == C6_OTA_NO_GAVE_UP);
    assert(c6_ota_decide(V(0, 0, 0), emb, 50, false) == C6_OTA_NO_GAVE_UP);
    /* No embedded version known: nothing to write, blank chip or not. */
    assert(c6_ota_decide(V(0, 0, 0), V(0, 0, 0), 0, false) == C6_OTA_NO_NO_IMAGE);
    assert(c6_ota_decide(V(2, 12, 1), V(0, 0, 0), 0, false) == C6_OTA_NO_NO_IMAGE);
    /* An application on trial (a new version installed over Wi-Fi) never writes: the restart after a write would send it back. */
    assert(c6_ota_decide(V(0, 0, 0), emb, 0, true) == C6_OTA_NO_ON_TRIAL);
    assert(c6_ota_decide(V(0, 0, 0), emb, 2, true) == C6_OTA_NO_GAVE_UP);
    assert(!c6_ota_verdict_writes(C6_OTA_NO_ON_TRIAL));

    assert(c6_ota_verdict_writes(C6_OTA_YES_BLANK) && !c6_ota_verdict_writes(C6_OTA_NO_OLDER));
    assert(!c6_ota_verdict_writes(C6_OTA_NO_SAME) && !c6_ota_verdict_writes(C6_OTA_NO_NEWER));
    assert(!c6_ota_verdict_writes(C6_OTA_NO_GAVE_UP) && !c6_ota_verdict_writes(C6_OTA_NO_NO_IMAGE));
    assert(c6_ver_cmp(V(2, 12, 13), V(2, 12, 13)) == 0 && c6_ver_cmp(V(2, 9, 99), V(2, 12, 0)) < 0);
    assert(strlen(c6_ota_verdict_name(C6_OTA_NO_SAME)) > 0);
    puts("c6_ota_core_test: ok");
    return 0;
}
