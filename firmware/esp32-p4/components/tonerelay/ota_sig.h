#pragma once

/* The signature check of an update image, apart from the rest of ota.c so test/ota_sig_test.c can run it on a PC (it needs mbedTLS only). */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* True when `sig` (DER, as `openssl dgst -sha256 -sign` writes it) is a valid ECDSA signature of the 32-byte `digest` under the public key in
 * `pem` (`pem_len` counts the terminating NUL, as mbedTLS wants it). Any parse or verify error is false. */
bool ota_signature_ok(const char *pem, size_t pem_len, const uint8_t digest[32], const uint8_t *sig, size_t sig_len);

#ifdef __cplusplus
}
#endif
