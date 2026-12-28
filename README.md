# ToneStrand Box

A small box that puts your Helix or HX pedal on Wi-Fi, so [ToneStrand](https://github.com/radioactivetoy/ToneStrand) can edit it without a cable to your computer. Where there is no Wi-Fi at all, it makes its own network and you edit over that.

> **This is a fork.** It starts from the [Helrig Box](https://github.com/maveric1977/helrig-box) by maveric1977 (Yashar Moradi), and its firmware is
> [ToneRelay](https://github.com/maveric1977/ToneRelay) by Mark Peskett and maveric1977. Almost all of the hard work is theirs.
> What we changed, and what is still theirs, is written down in [PROVENANCE.md](PROVENANCE.md). This project is not Helrig, is not made by
> Helrig, and is not endorsed by them.

The pedal plugs into the box by USB. The box joins your Wi-Fi, or makes its own network. ToneStrand finds it and edits the pedal as it would over a cable.
For editing, the box only passes the pedal's USB signal along; it never reads or changes your presets. Since 1.4.0 it can also **record the pedal's USB audio** for ToneStrand's assistant (see [Listening](#listening-the-pedals-audio-since-140)). Bluetooth MIDI (a setlist
app such as OnSong changing presets on the pedal) is built in but **off by default**: switch it on in ToneStrand's Settings. While it is on, anyone within Bluetooth range can pair with the box.

Hardware: a [Waveshare ESP32-P4-NANO](https://www.waveshare.com/esp32-p4-nano.htm?sku=29026) (an ESP32-P4 that talks to the pedal over USB-A, plus an ESP32-C6
that does Wi-Fi and Bluetooth).

**Latest release: [1.6.1](https://github.com/radioactivetoy/tonestrand-box/releases/latest)** (cable drops are counted once for Gig check; 1.6.0: the Box's own editor mode is gone and the firmware is 15.6% smaller; a Box on 1.5.0 takes it over Wi-Fi; 1.5.0: updates over Wi-Fi, the first move to 1.5.0 needs the USB cable; 1.4.2: the Box closes the pedal's editing session, so a restart no longer leaves the pedal silent; 1.4.1: the Wi-Fi settings need the token; 1.4.0 added recording the pedal's audio for ToneStrand's assistant: [see Listening](#listening-the-pedals-audio-since-140)). Install it from your browser at
**https://radioactivetoy.github.io/tonestrand-box/** (desktop Chrome or Edge, about 2 minutes), or with `espflash` ([flashing](docs/flashing.md)).

## What is different from the Helrig Box

| | Helrig Box | ToneStrand Box |
|---|---|---|
| Names | `Helrig Box xxxxxx`, `helrigbox.local` | `ToneStrand Box xxxxxx`, `tonestrandbox.local`, mDNS service `_tonestrandbox` |
| Wi-Fi scan on the P4 board | Empty list unless the C6 radio was flashed by hand | **Fixed**: `scripts/build.sh` builds and embeds the C6 firmware |
| Bluetooth MIDI after a C6 update | Dead (controller never started) | **Fixed**: the Bluetooth controller is started before NimBLE |
| No Wi-Fi available | Setup network only, for setup | **Direct mode**: hold BOOT 2 to 4 s and the box keeps its own network up (with a password you set) and stops looking for a router, for editing with none ([setup](docs/setup.md#direct-mode-no-wi-fi-at-all)) |
| Own network while a client is on it | Background scans for the router could drop the client | The box waits until the client leaves |
| Rust toolchain | Floating `nightly` (breaks with time) | **Pinned stable release** (`1.100.0`) |
| Build | macOS notes | macOS notes **plus Windows/WSL2**, one repository (no submodule) |
| Releases | Built on a maintainer's machine | Built by GitHub Actions on a tag; development is built locally |
| Audio | none | **Records the pedal's USB audio** (1.4.0) so ToneStrand's assistant can listen over Wi-Fi: [protocol](firmware/docs/audio-capture-protocol.md) |
| Editing client | Helrig | ToneStrand |
| Web flasher | box.helrig.com | [GitHub Pages](https://radioactivetoy.github.io/tonestrand-box/), no analytics |

Editing over Bluetooth is deferred: direct mode already covers "no router" at Wi-Fi speed. See [docs/status.md](docs/status.md).

## Listening: the pedal's audio (since 1.4.0)

The box can record a short clip of the pedal's USB audio and hand it to ToneStrand over Wi-Fi, so the assistant can **listen to your preset without a cable to the computer**. It is for measuring, not for monitoring: nobody hears it live.

- **What it records:** up to 10 seconds, 48 kHz, 24 bits, all of the HX Stomp's 8 channels (1/2 the processed sound, 5/6 the dry guitar). A 10 s take is ready about 11 s after the request.
- **Two uses:** a riff you play (ToneStrand shows a countdown, then "play now"), and a quiet test sweep the box plays into the pedal's USB input (hard limit -24 dBFS; ToneStrand asks you first and switches the Input block and back). ToneStrand fetches the clip in pieces while the box is still recording, and measures loudness, frequency response, dynamics, noise and distortion. The assistant gets numbers, never the audio.
- **Editing keeps working** during a recording; nothing is written to the pedal and your presets are not touched.
- **You need:** box firmware 1.4.0 or newer and ToneStrand 1.2.0 or newer. It is on in the normal firmware, but nothing runs until ToneStrand asks. Tried on one board with an HX Stomp; other pedals are not tested.
- **After updating the box, check that ToneStrand reaches the pedal**; if it does not, see the known issue below.
- Protocol for developers: [audio-capture-protocol.md](firmware/docs/audio-capture-protocol.md); bench tests: [audio-test.md](docs/dev/audio-test.md). How to use it in the app: ToneStrand's [docs/EARS.md](https://github.com/radioactivetoy/ToneStrand/blob/main/docs/EARS.md).

## Status, honestly

Latest check (26 Dec 2026, 1.4.2): every connection worked first time with an HX Stomp and ToneStrand; a RESET press or crash with ToneStrand connected can still need a cable replug. First verified on 18 Nov 2026: the firmware builds from a cold start and flashes (from the browser page and with `espflash`),
the C6 reports firmware 2.12.13, the Wi-Fi scan lists networks, the box joins Wi-Fi, ToneStrand finds and pairs it, the test page passes and live editing works, over
your Wi-Fi **and over the box's own network (direct mode, with a password)**, and ToneStrand follows the box between the two.

**Known issue (1.4.0, 1.4.1; 1.4.2 closes the session on the pedal itself):** after the Box restarts or is updated, the pedal's editing channel can stop answering. Unplug the pedal's USB cable, wait 5 seconds, and plug it in again, or take all power off the Box (its USB port loses power too) and switch it on. In 1.4.2 closing ToneStrand first avoids it; a RESET press or a crash with ToneStrand connected can still cause it; see [status](docs/status.md).

**Not tested:** Bluetooth MIDI from a phone, tablet or Mac (off by default; nothing has paired with it on this fork), other pedals than the HX Stomp, other boards.
Guides inherited from the Helrig Box and not yet repeated on this fork say so. There are also known security limitations (the setup page uses plain HTTP, and the editing traffic is not encrypted): read [docs/status.md](docs/status.md) before relying on it.

## Get one running

1. **Get the parts.** The board, a USB-C cable that carries data, a USB-C power source, and the cable you use to connect your pedal to a computer.
   A 3D-printed case is optional (this repository has none; [where to get one](hardware/README.md)). [Full list](docs/flashing.md#what-you-need).
2. **Flash the firmware** from your browser at **https://radioactivetoy.github.io/tonestrand-box/**, or build it yourself with `scripts/build.sh` and flash it with `espflash`.
   [Flashing](docs/flashing.md) · [Build from source (Windows/WSL2, macOS, Linux)](docs/dev/build.md).
3. **Set it up.** Join the Wi-Fi network the box makes (`ToneStrand Box` plus six characters), open `http://192.168.4.1` and pick your home Wi-Fi. The same page lets
   you set a password for the box's own network. [Setup and factory reset](docs/setup.md).
4. **Use it.** Plug the pedal into the box's **USB-A** port, open ToneStrand and pick the box (it is found automatically). The first time, press **Pair** and then **BOOT** on the board once.
5. **No Wi-Fi where you play?** Hold **BOOT** for 2 to 4 seconds: the box raises its own network, you join it from the computer, and ToneStrand finds the box there. Unplug and replug the
   box to go back to your Wi-Fi. [Direct mode](docs/setup.md#direct-mode-no-wi-fi-at-all).
6. **Switch presets from a setlist app** over Bluetooth MIDI, once you switch it on: [Bluetooth MIDI](docs/bluetooth-midi.md) (inherited, not yet tested on this fork).
7. **Let the assistant listen** (optional): switch on the assistant's ears in ToneStrand's Settings and it records your playing through the box. See [Listening](#listening-the-pedals-audio-since-140).

The box works on 2.4 GHz Wi-Fi only and remembers up to three networks. Pairing does not encrypt the traffic, so use the box on a network you trust.

## Documentation

- [PROVENANCE.md](PROVENANCE.md): where the project comes from, who did what, what we changed
- [NOTICE.md](NOTICE.md): licences and credits for everything included
- [CHANGELOG.md](CHANGELOG.md): changes since the fork
- [docs/troubleshooting.md](docs/troubleshooting.md): what to do when the pedal does not answer, Wi-Fi drops, setup, direct mode, flashing
- [docs/status.md](docs/status.md): what is tested, what is not, known limitations, what is planned
- [docs/flashing.md](docs/flashing.md) · [docs/setup.md](docs/setup.md) · [docs/bluetooth-midi.md](docs/bluetooth-midi.md)
- Developers: [architecture](docs/dev/architecture.md) · [build](docs/dev/build.md) · [the C6 co-processor](docs/dev/c6-coprocessor.md) · [releasing](docs/dev/releasing.md) · [measurements](docs/dev/measurements.md) · [audio test build](docs/dev/audio-test.md) · [audio protocol](firmware/docs/audio-capture-protocol.md) · [setup page](docs/dev/setup-page.md)

## Licence

Code and docs are MIT ([LICENSE](LICENSE), copyright Yashar Moradi; the imported firmware in `firmware/` keeps its own MIT licence). The Helrig name and artwork are not ours and not covered; we removed them, and the 3D case files with them (see [NOTICE.md](NOTICE.md)). Not affiliated with Line 6 or Yamaha Guitar Group.
