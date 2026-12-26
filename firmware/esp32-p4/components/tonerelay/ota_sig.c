#include "ota_sig.h"

#include "mbedtls/md.h"
#include "mbedtls/pk.h"

bool ota_signature_ok(const char *pem, size_t pem_len, const uint8_t digest[32], const uint8_t *sig, size_t sig_len)
{
    if (!pem || pem_len < 2 || !digest || !sig || sig_len == 0) {
        return false;
    }
    mbedtls_pk_context pk;
    mbedtls_pk_init(&pk);
    bool ok = false;
    if (mbedtls_pk_parse_public_key(&pk, (const unsigned char *)pem, pem_len) == 0 && mbedtls_pk_can_do(&pk, MBEDTLS_PK_ECDSA)) {
        ok = mbedtls_pk_verify(&pk, MBEDTLS_MD_SHA256, digest, 32, sig, sig_len) == 0;
    }
    mbedtls_pk_free(&pk);
    return ok;
}
