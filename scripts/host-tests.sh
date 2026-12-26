#!/usr/bin/env bash
# The firmware's plain-C parts, built and run on the PC (no ESP-IDF needed). CI runs this before it builds the firmware.
set -euo pipefail
cd "$(dirname "$0")/../firmware/esp32-p4/components/tonerelay/test"
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT
cc -std=gnu11 -Wall -Wextra -Werror -I.. -o "$tmp/audcap_core_test" audcap_core_test.c ../audcap_core.c -lm
"$tmp/audcap_core_test"
cc -std=gnu11 -Wall -Wextra -Werror -I.. -o "$tmp/diag_core_test" diag_core_test.c ../diag_core.c
"$tmp/diag_core_test"
cc -std=gnu11 -Wall -Wextra -Werror -I.. -o "$tmp/c6_ota_core_test" c6_ota_core_test.c ../c6_ota_core.c
"$tmp/c6_ota_core_test"
