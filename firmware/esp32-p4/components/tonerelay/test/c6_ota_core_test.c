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
    assert(c6_ota_decide(V(2, 12, 13), emb, 0) == C6_OTA_NO_SAME);
    assert(c6_ota_decide(V(2, 12, 13), emb, 99) == C6_OTA_NO_SAME);
    /* A chip that is newer (or reports a bigger number than we know) is left alone. */
    assert(c6_ota_decide(V(2, 12, 14), emb, 0) == C6_OTA_NO_NEWER);
    assert(c6_ota_decide(V(2, 13, 0), emb, 0) == C6_OTA_NO_NEWER);
    assert(c6_ota_decide(V(3, 0, 0), emb, 0) == C6_OTA_NO_NEWER);
    /* The host's own version is lower than the chip's (the docs mention host 2.12.0): still nothing. */
    assert(c6_ota_decide(V(2, 12, 13), V(2, 12, 0), 0) == C6_OTA_NO_NEWER);
    /* Older chips are updated, but only twice. */
    assert(c6_ota_decide(V(2, 12, 12), emb, 0) == C6_OTA_YES_OLDER);
    assert(c6_ota_decide(V(2, 11, 99), emb, 1) == C6_OTA_YES_OLDER);
    assert(c6_ota_decide(V(1, 99, 99), emb, 2) == C6_OTA_NO_GAVE_UP);
    /* 0.0.0 behaves as before. */
    assert(c6_ota_decide(V(0, 0, 0), emb, 0) == C6_OTA_YES_BLANK);
    assert(c6_ota_decide(V(0, 0, 0), emb, 50) == C6_OTA_YES_BLANK);
    /* No embedded version known: a chip that reports something is never written. */
    assert(c6_ota_decide(V(0, 0, 0), V(0, 0, 0), 0) == C6_OTA_YES_BLANK); /* unchanged from before */
    assert(c6_ota_decide(V(2, 12, 1), V(0, 0, 0), 0) == C6_OTA_NO_NO_IMAGE);

    assert(c6_ota_verdict_writes(C6_OTA_YES_BLANK) && c6_ota_verdict_writes(C6_OTA_YES_OLDER));
    assert(!c6_ota_verdict_writes(C6_OTA_NO_SAME) && !c6_ota_verdict_writes(C6_OTA_NO_NEWER));
    assert(!c6_ota_verdict_writes(C6_OTA_NO_GAVE_UP) && !c6_ota_verdict_writes(C6_OTA_NO_NO_IMAGE));
    assert(c6_ver_cmp(V(2, 12, 13), V(2, 12, 13)) == 0 && c6_ver_cmp(V(2, 9, 99), V(2, 12, 0)) < 0);
    assert(strlen(c6_ota_verdict_name(C6_OTA_NO_SAME)) > 0);
    puts("c6_ota_core_test: ok");
    return 0;
}
