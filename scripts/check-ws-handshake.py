#!/usr/bin/env python3
"""ESP-IDF 5.5.5+ does not call a websocket URI handler for the handshake request. Every is_websocket URI must set
ws_post_handshake_cb (where origin, token and setup checks live) and the Kconfig option must be on, or those checks are skipped."""
import pathlib, re, sys

root = pathlib.Path(__file__).resolve().parent.parent / "firmware" / "esp32-p4"
bad = []
for f in sorted((root / "components").rglob("*.c")) + sorted((root / "src").rglob("*.c")):
    text = f.read_text(errors="replace")
    for m in re.finditer(r"const\s+httpd_uri_t\s+\w+\s*=\s*\{(.*?)\};", text, re.S):
        body = m.group(1)
        if re.search(r"\.is_websocket\s*=\s*true", body) and "ws_post_handshake_cb" not in body:
            bad.append(f"{f.relative_to(root)}: websocket URI without ws_post_handshake_cb")
cfg = (root / "sdkconfig.defaults").read_text()
if not re.search(r"^CONFIG_HTTPD_WS_POST_HANDSHAKE_CB_SUPPORT=y", cfg, re.M):
    bad.append("sdkconfig.defaults: CONFIG_HTTPD_WS_POST_HANDSHAKE_CB_SUPPORT=y missing")
if bad:
    print("\n".join(bad))
    sys.exit(1)
print("websocket handshake check ok")
