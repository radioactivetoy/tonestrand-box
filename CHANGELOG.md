# Changelog

Changes since the fork from the [Helrig Box](https://github.com/maveric1977/helrig-box) (see [PROVENANCE.md](PROVENANCE.md)). Dates are 2026.

## Unreleased

- **New: updates over Wi-Fi.** ToneStrand sends the new software to the Box, which keeps the old version in a second slot and goes back to it by itself if the new one does not start or does not stay healthy (the web server answering, the router joined if it was before). The Box accepts only an image signed with the release key (a token alone cannot replace the firmware), refuses older versions, and closes the pedal's session before it restarts. `GET /api/relay` now reports `fw` (the version) and `update`. Protocol: `firmware/docs/ota-protocol.md`; design, key handling and what happens if the key is lost: `docs/dev/ota.md`. Not tried on a Box yet.
- **Update notes (one-time, by cable).** This needs a new flash layout (two 4 MB app slots instead of one 6 MB slot) and a new bootloader, so a Box on 1.4.x is updated once with the web installer or `scripts/flash.sh`; its Wi-Fi, token and pairings stay. **Its catalog (the Line 6 files for the Box's own editor, which ToneStrand never uses) is erased** and has to be copied in again if it was used. Every cable update now also blanks the slot record (`otadata`), and the espflash command needs `--bootloader bootloader.bin` (docs/flashing.md). The way back is flashing 1.4.2 by cable.
- The release carries `update.json` and `tonestrand-box-app-<version>.bin` (what ToneStrand sends) and `bootloader.bin`; the workflow signs with the secret `OTA_SIGNING_KEY` and refuses to publish with the public test key.
- Updates over Wi-Fi: the trial also checks the web socket (a good token is answered, a wrong one is not), and a version that went back because the chip restarted by itself at its first start (esp-idf issue 19369) is reported as `startup_fault` in `GET /api/update` so the app can offer to send it again.
- USB host library: `espressif/usb` 1.7.0 replaces the copy bundled with ESP-IDF (`idf_component.yml`). One test run on one Box: 3.8 dropouts per 10 s take on average against 10.5 before (0 to 19 within a build, so probably noise), 0 Wi-Fi or USB drops, pedal answering afterwards.
- Build with ESP-IDF v5.5.7 instead of v5.5.3 (CI, `.cargo/config.toml`, docs). One test run on one Box: ten 10 s takes, 0 Wi-Fi or USB drops, pedal answering afterwards; minimum internal heap 127 KB against 143 KB with 5.5.3 in that run (not explained yet). A bootloader built with 5.5.7 is only used after a cable flash of the bootloader; an app-only update keeps the old one.
- Audio revision 3 (`/api/relay` says `"revision":3`; revision 2 clients keep working unchanged):
  - **Faster listening.** `POST /api/audio/record` takes `channels=1256` (keep only those channels: half the memory and a shorter ready time) and `levels=0` (skip the Box's own level measurement over the whole clip, which ToneStrand never uses). Without them a recording behaves exactly as before. `/api/audio/status` lists the kept `channels` and the `pairs` that can be fetched; a channel that was not kept answers `bad_request` on fetch. `pair=8` (channel 8 alone) is allowed now.
  - **Live level meter.** `POST /api/audio/meter` starts a measurement with no clip: peak and level per 100 ms for the chosen channels; `GET /api/audio/meter?id=N&since=S` reads the finished blocks. It ends with `POST /api/audio/stop`, after 6 s with no request, or after 30 minutes. Not tested on a pedal yet.
  - Host tests for the channel choice and the meter blocks (same numbers as the whole-clip levels).
- **Bluetooth MIDI is now a switch and OFF by default.** Releases up to 1.4.2 always had it on (the box advertised over Bluetooth and anyone in range could pair). From this version it is off: no Bluetooth stack is started and the box does not advertise, **also on a box updated from an earlier release** (the saved setting is absent, which means off). Switch it on in ToneStrand's Settings (the box restarts; the app disconnects from the pedal first) or with `POST /api/ble {"on":true}` and the token; `GET /api/ble` shows `enabled` and `running`. While it is on, anyone within range can pair. Saved Bluetooth pairings are kept. Turning it on makes the Box's Wi-Fi slower (one run on one Box, Bluetooth off against on: ping 7 ms against 48 ms on average, 20 small downloads 147 ms against 302 ms each, free internal memory 223 KB against 188 KB). The Wi-Fi chip is not touched.
- Fix: a factory reset now also erases the saved Bluetooth pairings when Bluetooth MIDI is switched off.
- New: `GET /api/diag`, a health report for ToneStrand's Gig check: why the Box last started (crash, watchdog, power dip, power on), a boot id, Wi-Fi signal and drops, lowest free memory, how often the pedal appeared on the USB port, and the last check of the pedal's editing channel. It never opens the pedal. `/api/relay` reports `"diag":1`. Docs: `firmware/docs/diag-protocol.md`.
- CI: the firmware's plain-C tests (`scripts/host-tests.sh`) now run before the release build, which did not run them before.

## 1.4.2 (26 Dec 2026): the Box closes the pedal's editing session

- **The Box now closes the editing session on the pedal.** ToneStrand never ends a session with a close, so the pedal kept the old session open; a restart, or a USB bus reset, with such a session open left the pedal's editing channel silent ("did not answer the opening handshake") until the pedal was replugged. About half a second after a client leaves, the Box now opens the pedal itself, sends the opening handshake and the close for the control, events and data channels, and lets go. A client that connects meanwhile is not refused: the check stops and gives way (the app may wait up to ~0.3 s). Before a restart the Box starts itself (factory reset by holding BOOT 5 s) it drops the connected client, refuses new ones, closes the session the same way, waits 3 s for the pedal to finish and restarts; the restart happens within 10 s in any case.
- **Known issue (this replaces the 1.4.1 note):** closing ToneStrand first now avoids the silent pedal after a restart or a factory reset. A RESET press or a crash while ToneStrand is connected cannot be covered by the Box and can still leave the pedal silent: unplug the pedal's USB cable and plug it in again, or take all power off the Box (its USB port loses power too) and switch it on. Found by testing on a Box with an HX Stomp: sessions closed this way were followed by working restarts (5 in a row with ToneStrand connected); sessions left open were followed by silent pedals in every run.
- Bench build only: `/api/audio/tidy` switches, the start-up close, a frame log of the check (`tidy` in `/api/audio/status`). Releases report a short `tidy` (counts and the last result) next to `editing_probe`.

## 1.4.1 (26 Dec 2026): the Wi-Fi settings need the token

**Update notes.** ToneStrand 1.2.0 (and every released ToneStrand) keeps working: it uses only `/api/relay`, `/api/pair`, `/raw` and `/api/audio/*`, never `/api/cmd`, `/ws` or the catalog upload, which are what the token rule changes. The token lives in the Box's settings area, which an app-only update keeps, so **nobody has to pair again after updating**, and the saved Wi-Fi stays. People only meet the new rules when they change the Box's Wi-Fi from a device that is not on the Box's own network (the setup page asks for a BOOT press), or after a factory reset (first setup now asks for a password for the Box's own network first). A factory reset also forgets the token, so the app pairs again then, as before.

- Security: `POST /api/cmd`, `/ws` and the catalog upload no longer answer to anyone on the network. They need the pairing token (`Authorization: Bearer`), except that a device on the Box's own Wi-Fi network may run `wifi_scan`, `wifi_scan_last`, `wifi_join`, `wifi_forget` and `wifi_ap_password`, and anyone may run `ping` and `wifi_status`. `/api/cmd` also requires `Content-Type: application/json`, and all three refuse a request that names a foreign `Origin` (a web page from elsewhere driving the Box through a visitor's browser). Details: `firmware/docs/raw-relay-protocol.md`, section 12. Checked on a Box: `wifi_forget` from the home network without the token is refused and the Box keeps its Wi-Fi.
- First-time setup changes: the setup page asks for a password for the Box's own network first, and the Box refuses to scan, join or forget Wi-Fi networks while its own network is open. Your home Wi-Fi name and password are then never sent over an open network. After setting the password the page loses its connection (the Box restarts its network): join the Box's network again with the new password, open the page again, then pick your Wi-Fi.
- The setup page copes with a scan that drops your connection (a PC on the Box's own network often loses it for a few seconds): the Box keeps the result and the page fetches it when the connection is back. You can also type the network name instead of picking it.
- Changing the Wi-Fi of a Box that is already on your network: the setup page asks you to press BOOT once on the board (the same press as pairing), then does it.
- The Box no longer checks the pedal's editing channel by itself after start-up (`CONFIG_TONERELAY_AUDIO_BOOT_PROBE`, off in releases, on in the audio test build). The check wrote a handshake and a close frame to the pedal at every start, in an order ToneStrand never sends. `POST /api/audio/probe` still does it on request.
- The alignment pass over a recording runs only in the bench build; audio fetch copies bytes directly; a newer USB packet can no longer overtake parked ones.
- Documentation: the README has a section on listening; the docs were corrected against the code.
- **Known issue (corrected):** after the Box restarts or is updated, the pedal's editing channel may stop answering (ToneStrand says the pedal "did not answer the opening handshake"). Unplug the pedal's USB cable and plug it in again, or take all power off the Box and switch it on. Closing ToneStrand first does not avoid it: it showed up after a reset and after a software restart in our tests. Cause unknown. This replaces the 1.4.0 advice, which only mentioned switching the Box off and on.

## 1.4.0 (26 Dec 2026): the Box can record the pedal's audio

- New: `/api/audio/*` (docs: `firmware/docs/audio-capture-protocol.md`). ToneStrand can ask the Box to record up to 10 s of the HX Stomp's USB audio, fetch it over Wi-Fi in pieces (also while the recording runs) and, for a measurement, play a test sweep into the pedal's USB input (hard limit -24 dBFS). `/api/relay` reports the capability as `audio` (`version` 1, `revision` 2).
- The audio samples are decoded as the top three bytes of each 4-byte slot, the same way for live pieces, the whole clip and the levels (quiet clips used to read as loud noise in earlier test builds).
- Recording and fetching are built into the normal firmware (`sdkconfig.audio.defaults`); nothing runs until a client asks. The TCP window is 32 KB for faster clip transfers.
- A 10 s take is ready about 11 s after the request (the levels are computed in integers: the P4 has no double-precision FPU).
- The Box checks the pedal's editing channel about 9 s after it starts and reports it as `editing_probe` in `/api/audio/status`; `POST /api/audio/probe` repeats it. It writes nothing to the pedal.
- Wi-Fi: the Box logs why it dropped (reason code), keeps power save off after joining.
- Known issue: after a restart of the Box that leaves the pedal powered, the pedal's editing channel has stopped answering once or twice, and ToneStrand reports that the pedal did not answer the opening handshake. Switching the Box's power off and on, or replugging the pedal's USB cable, fixes it. After updating the Box, switch its power off and on once if ToneStrand cannot connect to the pedal. Cause unknown; it came back after an install on the test board.
- The bench tools (restart, USB reset, recovery steps, speed test) stay in the audio test build (`audio-test.yml`) and are not in this release. The Wi-Fi chip (C6) firmware is not changed: it is only updated when it reports 0.0.0.

## 1.3.0 (23 Nov 2026): stable Rust

Numbered 1.3.0 because tags v1.0.0 to v1.2.0 came over from the Helrig Box history.

- Rust toolchain: stable `1.100.0` instead of `nightly-2026-07-01` (`scripts/build.sh` sets `RUSTC_BOOTSTRAP=1` for `build-std`).
- `esp-idf-sys` 0.36.1 → 0.38.1 (supports ESP-IDF 5.5, so the "not officially supported" build warning is gone), `embuild` 0.33.5 → 0.33.7.
- Verified on the test board with a local release build: clean boot, C6 2.12.13, joins Wi-Fi, Bluetooth MIDI advertises, web API answers, works with the pedal.

## 0.3.0 (18 Nov 2026): the first release

- Forked; ToneRelay imported into `firmware/` with its history; single repository, no submodule.
- Renamed the box: `ToneStrand Box`, `tonestrandbox`, `_tonestrandbox`; wordmark and accent colour on the setup page.
- Fix: the ESP32-C6 firmware is built and embedded by `scripts/build.sh` (empty Wi-Fi scan on the P4 board).
- Fix: Bluetooth MIDI starts the ESP-Hosted Bluetooth controller before NimBLE (BLE was dead after a C6 update).
- Pinned the Rust toolchain to `nightly-2026-07-01`.
- `build-c6-slave.sh` stops with a clear message if ESP-IDF is not sourced.
- Browser flasher on GitHub Pages (`web/`): Helrig artwork, Vercel setup, docs generator and analytics removed; `brand/` deleted. `scripts/package-web.sh` finds the bootloader where esp-idf-sys now puts it.
- New: direct mode (hold BOOT 2 to 4 s): own network on, no Wi-Fi joining until restart; reported as `direct` in `/api/relay`. Pairing press is now under 1.5 s. Published as `0.2.0-dev.direct` (a release build, the first on the flasher).
- Fix (found testing direct mode): the setup page scanned for Wi-Fi on load, which takes the radio off the box's own network for seconds, so the connection dropped and the box stopped answering. In direct mode the box no longer scans. New: a "Password for the box's own network" field on the setup page (the op existed, the page had no way to use it). Published as `0.2.1-dev.direct`.
- Verified: direct mode with a password, HX Stomp, test page and live editing over the box's own network.
- The flasher's faster speed options (added and removed the same day) stalled the flash on the test board and left it unbootable until reflashed over the cable; the page stays at 115200.
- Removed the 3D case files (the lid carried the Helrig mark); `hardware/README.md` points to the Helrig Box's files.
- Code review fixes: a press of BOOT held 1.5 to 5 s while a pairing window is open now confirms the pairing instead of starting direct mode; direct mode also wins over a join that was already under way (the join is let go again and the own network is not switched off). Known limitations are listed in `docs/status.md`.
- Fix: while someone is connected to the box's own network, the box no longer scans for a saved Wi-Fi network in the background (a scan takes the radio off the own network's channel and dropped the client every few seconds when the router was off). It looks again when the client leaves. First-time setup is not affected: with no saved network the background retries never run, and the setup page's own Scan and Connect always work.
- GitHub Actions: releases are built in the cloud (`release.yml`, on a tag), and the flasher page serves the firmware of the latest full release (`pages.yml`); `web/firmware` is no longer committed. Development stays local.
- Docs rewritten for the fork: provenance, status, WSL2/Windows build, C6 co-processor notes.
- Verified on one board: cold build in about 60 s, flash with `espflash` 4.7.0 from Windows, C6 2.12.13, Wi-Fi scan and join, BLE advertising.
- Verified: the board flashed from the GitHub Pages flasher works.
- Verified with an HX Stomp: ToneStrand connects through the box over Wi-Fi, the test page passes and live editing works.
