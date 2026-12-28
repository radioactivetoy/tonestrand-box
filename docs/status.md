# Status: what is tested and what is not

Last updated 28 Dec 2026 (release 1.6.1). "Verified" means we did it on our board (one Waveshare ESP32-P4-NANO). "Inherited" means the Helrig Box project reports it and we have not repeated it on this fork.

## Verified on this fork

| What | Result |
|---|---|
| Cold build in WSL2 (Ubuntu, ESP-IDF 5.5.7, pinned stable Rust 1.100.0) | Works, about 60 s with warm downloads |
| Build of the ESP32-C6 firmware by `scripts/build.sh` | Works; rebuild from a clean tree reproduces a working image |
| Flash from Windows with `espflash` 4.7.0 (COM port) | Works |
| C6 co-processor firmware after boot | 2.12.13 (the host side is the same `esp_hosted` 2.12.13, pinned in `idf_component.yml`) |
| Wi-Fi scan | Lists networks (it was empty before the fix) |
| Join a home 2.4 GHz network | Works; the box answers on the LAN |
| Bluetooth LE | Off by default (switch, saved in the box; no stack started while off); advertises when switched on, and Wi-Fi gets slower (one run: ping 7 ms off, 48 ms on) |
| Direct mode (BOOT held 2 to 4 s) with a secured own network (18 Nov 2026, 0.2.1) | Windows joins `ToneStrand Box e7f7c4` with the password, ToneStrand connects to the HX Stomp through the box, the test page passes and live editing works with no router. A first test (0.2.0) dropped the connection while the setup page was open, because it scanned for Wi-Fi; fixed in 0.2.1 |
| Setting the box's network password from the setup page | Works |
| Box's own network with the router off, held for several minutes of editing; box rejoins the router when the client leaves; setup page scan (0.3.0) | Works |
| ToneStrand follows the box between its Wi-Fi address and `192.168.4.1` | Works (seconds) |
| Faster flashing from the page (460800, 921600) | Fails: "serial data stream stopped", and the half-written board does not boot until it is flashed again. The page stays at 115200 (about 2 minutes); `espflash` over the cable takes about 3 minutes too |
| Flashing from the browser flasher on GitHub Pages (Chrome/Edge, COM port, 18 Nov 2026) | Works; the board then ran the page's firmware |
| HX Stomp plugged into the box, edited from ToneStrand over Wi-Fi (18 Nov 2026) | Connects, the test page passes, live editing works |
| ToneStrand finds and pairs the box by itself | Works (discovery can take several seconds) |
| Release build on stable Rust 1.100.0 and `esp-idf-sys` 0.38.1, flashed with `espflash` (23 Nov 2026, 1.3.0) | Clean boot, C6 2.12.13, joins Wi-Fi, Bluetooth advertises, web API answers, works with the pedal |
| Release build 1.4.0 with audio recording (26 Dec 2026), flashed with `espflash` (app only, no erase) | Boots, `/api/relay` reports `audio` revision 2, pedal answers after the Box is power-cycled, Wi-Fi stable (0 drops), recording, live fetch and the sweep work with ToneStrand 1.2.0. Known issue: after a restart or update the pedal's editing channel can stop answering until the pedal's USB cable is replugged or all power is taken off the Box (also seen after a reset and a software restart in the 1.4.1 tests; closing ToneStrand first does not avoid it) |
| Release build 1.4.2 (26 Dec 2026, CI build 7facb2a plus docs), flashed on the test board | The Box closes the editing session after every ToneStrand session: quick reconnects open first time; software restarts with ToneStrand connected (5 in a row on the bench build) leave the pedal answering. A RESET press or a crash with ToneStrand connected can still leave it silent (replug or take all power off the Box) |
| Updates over Wi-Fi (26 Dec 2026, bench builds with the public test key, one Box, `3380faf` and `518666d`) | Cable move to the two-slot layout kept the settings and the Wi-Fi. An update over Wi-Fi was taken and confirmed after 56 to 57 s (the upload took 36 s). Refused with the Box unchanged: no token, a changed byte (`hash_mismatch`), a wrong signature (`bad_signature`), a file that is not an image (`not_an_image`, and `bad_size` for a very small one), and a recording running (`busy_pedal`). A version that aborts went back to the old one after 28 s; a version that hangs one core after 49 s (the task watchdog now resets during the trial); one that hangs the web server after 144 s (`last_trial` "web server not answering"); one that switches Wi-Fi off after 148 s ("router not joined"). A cable update after an update over Wi-Fi started the flashed version, and the full flash copy written back restored the Box. First round: a version that hung one core confirmed itself (the watchdog only warned and confirmation was a timer); fixed before this table was written (`d663c9c`). Not repeated on a second Box |
| Updates over Wi-Fi, round 3 (27 Dec 2026, bench builds with the public test key, one Box, main `386e8da` plus the update work `cbbc5db`) | Cable flash kept the settings, the token checks were right and `/raw` hello answered 5 of 5. An update over Wi-Fi: upload 35 s, the Box answered again after 13 s, confirmed after 59 s. A build whose web socket accepts any token went back to the previous version after 145 s (`last_trial` "went back, ...: web socket not answering at 120s", `startup_fault` false). Refusals left the Box unchanged. Five restarts by `espflash reset` were clean. `last_trial` stayed empty after the good update until the next restart; fixed in the code afterwards, not re-tested on a Box in that round. |
| Build 1.5.0-rc1 (27 Dec 2026, main `cec4555`, signed with the release key, cable install, one Box with an HX Stomp and ToneStrand) | Passed: the cable install, the token checks, hello 5 of 5, 10 of 10 reopens at 0 s, a write followed by a reopen, 6 load rounds, no USB drops. **Failed:** one new session 15 s after a write got no channel confirmation; the Box was then reset 5 times from a few seconds later on, and the pedal no longer answered the editing handshake until it was switched off and on. It is not known whether this is new in 1.5.0 or the known restart-during-a-connection issue. A first fix is being tested and would follow as 1.5.1. |
| Release 1.5.0 over Wi-Fi (27 Dec 2026, published release signed with the release key, one Box on 1.5.0-rc1, ToneStrand 1.3.0's update window) | The Box took the published 1.5.0 over Wi-Fi: slot `ota_1`, state valid, `last_trial` "1.5.0: confirmed after 46s" (so `last_trial` shows the result without a restart). First update with the release key and the app's window against a real Box. Not tested: the router switched off during an update, another Box. |
| Release 1.6.0 (28 Dec 2026, the finished image signed with the release key and sent over Wi-Fi from the published 1.5.0; one Box with an HX Stomp, ToneStrand 1.4.1) | Confirmed after 47 s. The log shows the Wi-Fi chip (2.12.13) left alone (`C6 image 2.12.13 embedded, 0 earlier tries: same version`, no write). 50 of 50 connect rounds, a slot read and a take complete, settings and pairing kept. Lowest free internal memory after the same 50 rounds: 121 KB on 1.5.0, 230 KB on 1.6.0. The same code as a test build (main `16eb0e7`, no chip image, public test key) also passed the old `relay_only` setting erased at start (relay only, `POST /api/relay` off answers 409), the setup commands needing the token, Bluetooth switch rounds, an update over Wi-Fi between two test builds with a rollback, a stalled client, the setup page from a factory reset, BOOT pairing and unplugging the pedal (not repeated on the final image). A pedal cable replug within about 2 to 3 seconds with ToneStrand connected left the pedal silent, as on 1.5.0 (see Known issues). |
| Build of 1.6.1's firmware (28 Dec 2026, version `1.6.0-pr33`, release key, one Box with an HX Stomp, installed over Wi-Fi from 1.6.0) | Confirmed after 47 s. Three cable pulls were counted exactly by `pedal.attached` and `pedal.gone` in `/api/diag`. The firmware source of 1.6.1 equals this build's; only the version, the docs and the release workflow differ. |

## Not tested yet

- **The cases with the router switched off** (an update sent over the Box's own network, and the router going off right after an update). Earlier tests used bench builds with a public test key and curl.
- Long editing sessions, and other pedals than the HX Stomp.
- Pairing a phone, iPad or Mac for Bluetooth MIDI, and sending MIDI to the pedal (also not on the 1.6.0 build, where the pedal's USB MIDI client now starts only while Bluetooth MIDI is on).
- Writing a blank or unreadable Wi-Fi chip (the first install on a blank board) with this version of the updater: the decisions are host-tested; no chip was written on a Box.
- An `httpd_uri handler execution failed` warning in the log: seen once, cause unknown.

## Inherited from the Helrig Box (not repeated here)

Helix LT and HX Stomp tested upstream; Bluetooth MIDI with an HX Stomp, an iPad, a Mac and an Android tablet; pairing by the BOOT button; three saved Wi-Fi networks; factory reset by holding BOOT 5 s. The measurements in [dev/measurements.md](dev/measurements.md) are upstream's.

## Known issues

- **The pedal can stay silent after a RESET press or a crash with ToneStrand connected** ("did not answer the opening handshake"). Unplug the pedal's USB cable, wait 5 seconds, and plug it in again, or take all power off the Box and switch it on. A quick replug (under about 2 to 3 seconds) with ToneStrand connected can leave the pedal silent too; this is the same on 1.5.0. Closing ToneStrand first, updates and restarts the Box makes itself do not cause it since 1.4.2. See [troubleshooting](troubleshooting.md).
- An `httpd_uri handler execution failed` warning in the log was seen once; cause unknown.

## Known limitations (read before relying on it)

Found in a code review of the changes and of the inherited firmware, 18 Nov 2026:

- **The box's Wi-Fi settings were not protected (up to 1.4.0, fixed in 1.4.1).** The setup commands (`wifi_join`, `wifi_forget`, `wifi_ap_password`, `wifi_scan` through `/api/cmd`) answered to anyone who could reach the box, and so did the catalog upload and `/ws`. From 1.4.1 they need the pairing token, except for a device on the box's own network, which may set up Wi-Fi once that network has a password (the first step of setup now). Tested on our board with a build of this code (a refused `wifi_forget` from the home network, first setup after a factory reset, a scan that drops the PC, pairing). Details: `firmware/docs/raw-relay-protocol.md`, section 12.
- **The setup page sends passwords in plain HTTP.** Both the home Wi-Fi password you type there and the box's own network password travel unencrypted on the network you are on.
- **No encryption of the editing traffic.** Same as upstream: pairing proves who may connect, it does not encrypt.
- **Bluetooth MIDI has no pairing window** (upstream; it is off by default): while switched on, anyone in range can pair with the box. The link is encrypted once paired.
- **Faster flashing from the page stalls** on this board (see above); the page stays at 115200.

## Planned

1. Test Bluetooth MIDI from a phone, iPad or Mac. A pairing window for it is not planned for now: Bluetooth stays off by default, behind a switch in ToneStrand (see above).
2. Bluetooth editing is deferred: direct mode already covers "no router" at Wi-Fi speed. Wi-Fi Direct is not possible on ESP-IDF. If it is ever built: a BLE GATT service carrying the same raw relay, bonding and a BOOT pairing window, with Bluetooth MIDI kept through separate switches.
3. A ToneStrand Box case with our own mark; a status page; other pedals and boards. (Updates over Wi-Fi: see [updates over Wi-Fi](dev/ota.md).)
