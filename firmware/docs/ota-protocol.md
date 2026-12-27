# Updates over Wi-Fi (protocol)

Firmware 1.5.0 and newer. `GET /api/relay` carries `"update":1` and `"fw":"<version>"` when the Box can take one.

## `GET /api/update`

Needs `Authorization: Bearer <token>`. Answers `{"ok":true,"version":1,"fw":"1.5.0","slot":"ota_0","state":"valid","pending":false,"max_bytes":4194304,"can_update":true,"signed":true}`. `state` is the running slot's record: `undefined` (flashed by cable), `pending` (on trial), `valid` (confirmed), `aborted`, `invalid`, or `new`, which after an update means the Box was flashed with a bootloader that has no rollback. `last_trial` says how the last trial of a new version ended, in words ("1.5.0: confirmed after 56s", or "went back, 1.5.0: web server not answering at 120s"), and `last_failed_version` is the version the bootloader marked bad after a trial that did not confirm (also a crash or a reset). Both are kept in the settings area, so the version that runs afterwards reports them. `pending` is true while a new version is on trial (it confirms itself after at least 45 s if it has stayed healthy, see docs/dev/ota.md; otherwise the Box goes back to the old version after at most about 2 minutes). `can_update` is false while a client holds the pedal, a recording or check runs, or a restart is on its way.

## `POST /api/update`

Headers: `Authorization: Bearer <token>`, `Content-Length` (the image's size), `X-Image-Sha256` (64 hex digits), `X-Signature` (hex of the DER ECDSA P-256 signature of that digest, made with the release key). Body: the application image, the file the web installer writes at 0x10000 (`tonestrand-box-app-<version>.bin` in a release, listed with checksum and signature in `update.json`).

Answer 200 `{"ok":true,"restarting":true}` after the image was received, checked and made the next boot slot; the Box restarts about a second later. Otherwise `{"ok":false,"error":"..."}` and nothing was changed:

| Status | error | Meaning |
|---|---|---|
| 401 | `unauthorized` | no or wrong token |
| 403 | `origin_not_allowed` | the request names a foreign Origin |
| 409 | `busy` / `busy_pedal` / `restarting` | another update; a client or recording has the pedal; a restart is on its way |
| 503 | `low_memory` | less than 48 KB internal memory free |
| 400 | `no_hash` / `no_signature` / `bad_size` | missing or malformed header, or an image under 288 bytes |
| 413 | `too_large` | larger than the slot |
| 422 | `not_an_image` / `wrong_chip` / `other_app` | not an ESP32-P4 application of this project |
| 422 | `older_version` | older than the running version (downgrades are done by cable) |
| 422 | `hash_mismatch` | the received bytes do not have the announced SHA-256 |
| 422 | `bad_signature` | the signature is not valid for that digest under the built-in key |
| 422 | `image_invalid` | the image's own checksum or hash failed |
| 500 | `no_slot` / `begin_failed` / `write_failed` / `switch_failed` | flash problem; the running version is untouched |

If the connection breaks while the body is sent, nothing is changed. After a 200 the client should wait for the Box to go quiet and come back, read `fw` from `GET /api/relay`, and wait: a version that is not healthy within about 2 minutes of starting is replaced by the old one. (ToneStrand watches for one minute, then reports; `GET /api/update` shows `state` `pending` until the version has confirmed itself.)

## Start-up fault after an update

The chip sometimes panics about 50 ms after a start, before any firmware code runs (esp-idf issue 19369). On the first start of a new image the bootloader then goes back to the old version. The old version recognises this (the slot marked bad has no "started" note and the last reset was a fault) and `GET /api/update` says so: `"startup_fault":true`, and `last_trial` reads `<version>: restarted by itself before the new software started (reset <n>)`. A version that really fails after it started has its own note ("started, on trial", or "went back, ...: <reason>") and `startup_fault` stays false. A client may offer to send the same update again; it should stop after two in a row.
