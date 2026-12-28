#!/usr/bin/env bash
# The firmware's plain-C parts, built and run on the PC (no ESP-IDF needed). CI runs this before it builds the firmware.
set -euo pipefail
python3 "$(dirname "$0")/check-ws-handshake.py"
cd "$(dirname "$0")/../firmware/esp32-p4/components/tonerelay/test"
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT
cc -std=gnu11 -Wall -Wextra -Werror -I.. -o "$tmp/audcap_core_test" audcap_core_test.c ../audcap_core.c -lm
"$tmp/audcap_core_test"
cc -std=gnu11 -Wall -Wextra -Werror -I.. -o "$tmp/diag_core_test" diag_core_test.c ../diag_core.c
"$tmp/diag_core_test"
cc -std=gnu11 -Wall -Wextra -Werror -I.. -o "$tmp/blemidi_test" blemidi_test.c ../blemidi.c
"$tmp/blemidi_test"
cc -std=gnu11 -Wall -Wextra -Werror -I.. -o "$tmp/c6_ota_core_test" c6_ota_core_test.c ../c6_ota_core.c
"$tmp/c6_ota_core_test"
cc -std=gnu11 -Wall -Wextra -Werror -I.. -o "$tmp/ota_core_test" ota_core_test.c ../ota_core.c
"$tmp/ota_core_test"
# The signature check needs mbedTLS (libmbedtls-dev); a machine without it skips this one (CI installs it).
if [[ -f /usr/include/mbedtls/pk.h || -f /usr/local/include/mbedtls/pk.h || -n "${MBEDTLS_INCLUDE:-}" ]]; then
  cc -std=gnu11 -Wall -Wextra -Werror -I.. ${MBEDTLS_INCLUDE:+-I"$MBEDTLS_INCLUDE"} -o "$tmp/ota_sig_test" ota_sig_test.c ../ota_sig.c -lmbedcrypto -lmbedx509 ${MBEDTLS_LIB:+-L"$MBEDTLS_LIB"}
  "$tmp/ota_sig_test"
else
  echo "ota_sig: skipped (no mbedTLS headers)"
fi
