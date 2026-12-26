#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "ota_sig.h"
#include "ota_sig_fixture.h"

/* The public test key the firmware embeds while no release key exists (components/tonerelay/ota_pubkey.pem). */
static const char PEM[] =
    "-----BEGIN PUBLIC KEY-----\n"
    "MFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAEmt2FWHWtcwMqUvHllF0svdbSoPv+\n"
    "dhHBcj+bQfHm8OLwRtWUktTXDiwa5c9qUz74sMEl7iIvTNvEDE9ezcWU8A==\n"
    "-----END PUBLIC KEY-----\n";

int main(void)
{
    uint8_t d[32], s[sizeof(FIX_SIG)];
    assert(ota_signature_ok(PEM, sizeof(PEM), FIX_DIGEST, FIX_SIG, sizeof(FIX_SIG)));

    memcpy(d, FIX_DIGEST, 32);
    d[5] ^= 1; /* another image */
    assert(!ota_signature_ok(PEM, sizeof(PEM), d, FIX_SIG, sizeof(FIX_SIG)));

    memcpy(s, FIX_SIG, sizeof(s));
    s[sizeof(s) - 3] ^= 0x40; /* a damaged signature */
    assert(!ota_signature_ok(PEM, sizeof(PEM), FIX_DIGEST, s, sizeof(s)));
    assert(!ota_signature_ok(PEM, sizeof(PEM), FIX_DIGEST, FIX_SIG, sizeof(FIX_SIG) - 1));
    assert(!ota_signature_ok(PEM, sizeof(PEM), FIX_DIGEST, FIX_SIG, 0));

    /* another key's signature is not accepted: change one character of the key and it no longer parses or verifies */
    char other[sizeof(PEM)];
    memcpy(other, PEM, sizeof(PEM));
    other[40] = other[40] == 'A' ? 'B' : 'A';
    assert(!ota_signature_ok(other, sizeof(other), FIX_DIGEST, FIX_SIG, sizeof(FIX_SIG)));

    assert(!ota_signature_ok("not a key\n", 11, FIX_DIGEST, FIX_SIG, sizeof(FIX_SIG)));
    assert(!ota_signature_ok(NULL, 0, FIX_DIGEST, FIX_SIG, sizeof(FIX_SIG)));

    puts("ota_sig: ok");
    return 0;
}
