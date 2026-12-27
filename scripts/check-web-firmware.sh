#!/usr/bin/env bash
# Checks a folder with the flasher's firmware (what the zip of a release holds, or web/firmware on the Pages site): manifest.json is there, and
# every file it lists is there with the size and SHA-256 it states. The web installer refuses a file that fails this, so a release that fails it
# would install nothing. Usage: scripts/check-web-firmware.sh <folder>
set -euo pipefail
[[ $# -eq 1 && -f "$1/manifest.json" ]] || { echo "usage: $0 <folder with manifest.json>" >&2; exit 2; }
python3 -I - "$1" <<'PY'
import hashlib, json, os, sys
d = sys.argv[1]
m = json.load(open(os.path.join(d, "manifest.json")))
bad = []
parts = m.get("parts") or []
if not parts:
    bad.append("the manifest lists no files")
for p in parts:
    f = os.path.join(d, p["file"])
    if not os.path.isfile(f):
        bad.append(f"{p['file']}: listed in the manifest but missing")
        continue
    data = open(f, "rb").read()
    if len(data) != p["size"]:
        bad.append(f"{p['file']}: {len(data)} bytes, the manifest says {p['size']}")
    elif hashlib.sha256(data).hexdigest() != p["sha256"]:
        bad.append(f"{p['file']}: its SHA-256 is not the manifest's")
if bad:
    print("The firmware folder does not match its manifest:\n  " + "\n  ".join(bad), file=sys.stderr)
    sys.exit(1)
print(f"{d}: {len(parts)} files match the manifest (version {m.get('version')})")
PY
