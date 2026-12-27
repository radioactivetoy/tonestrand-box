#!/usr/bin/env bash
# Signs the application image for updates over Wi-Fi and writes the file ToneStrand reads next to it.
#
#   scripts/sign-update.sh <app.bin> <private-key.pem> <version> <out-dir>
#
# Writes <out-dir>/tonestrand-box-app-<version>.bin and <out-dir>/update.json: {"version", "file", "size", "sha256", "signature"}.
# The signature is ECDSA P-256 over the SHA-256 of the image (hex, DER), checked here against the public key built into the firmware
# (firmware/esp32-p4/components/tonerelay/ota_pubkey.pem) so a wrong key fails the build and not a Box. Needs openssl and python3.
set -euo pipefail
[[ $# -eq 4 ]] || { sed -n 2,8p "$0" | sed 's/^# \{0,1\}//'; exit 1; }
APP="$1"; KEY="$2"; VERSION="$3"; OUT="$4"
HERE="$(cd "$(dirname "$0")/.." && pwd)"
PUB="$HERE/firmware/esp32-p4/components/tonerelay/ota_pubkey.pem"
mkdir -p "$OUT"
FILE="tonestrand-box-app-$VERSION.bin"
cp "$APP" "$OUT/$FILE"
SIG_BIN="$(mktemp)"; trap 'rm -f "$SIG_BIN"' EXIT
openssl dgst -sha256 -sign "$KEY" -out "$SIG_BIN" "$OUT/$FILE"
openssl dgst -sha256 -verify "$PUB" -signature "$SIG_BIN" "$OUT/$FILE" >/dev/null \
  || { echo "The signing key does not match firmware/esp32-p4/components/tonerelay/ota_pubkey.pem: not publishing an update the Boxes would refuse." >&2; exit 2; }
python3 -I - "$OUT/$FILE" "$SIG_BIN" "$VERSION" "$OUT/update.json" <<'PY'
import hashlib, json, sys
img, sig, version, out = sys.argv[1:5]
d = open(img, 'rb').read()
json.dump({"version": version, "file": img.rsplit('/', 1)[-1], "size": len(d), "sha256": hashlib.sha256(d).hexdigest(),
           "signature": open(sig, 'rb').read().hex()}, open(out, 'w'), indent=2)
open(out, 'a').write("\n")
PY
echo "signed $FILE"
