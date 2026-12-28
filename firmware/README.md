# ToneRelay (the firmware of the ToneStrand Box)

This folder is the firmware of the ToneStrand Box, which started as [ToneRelay](https://github.com/maveric1977/ToneRelay) by Mark Peskett and maveric1977 (MIT, see
[LICENSE](LICENSE)). The box is an ESP32-P4 board that plugs into a Line 6 pedal over USB and carries the pedal's USB transfers to ToneStrand over Wi-Fi.
It does not interpret them. Everything about building, flashing and using it is in the [docs](../docs/) of this repository; the contracts are here:

| Document | What it is |
|---|---|
| [docs/raw-relay-protocol.md](docs/raw-relay-protocol.md) | The relay: `/raw`, the token, `/api/relay`, what needs the token |
| [docs/audio-capture-protocol.md](docs/audio-capture-protocol.md) | Recording the pedal's USB audio |
| [docs/ota-protocol.md](docs/ota-protocol.md) | Updates over Wi-Fi |
| [docs/diag-protocol.md](docs/diag-protocol.md) | `GET /api/diag` |
| [docs/ble-midi.md](docs/ble-midi.md) | Bluetooth MIDI |
| [docs/hardware/](docs/hardware/) | The board and its pin map |
| [esp32-p4/README.md](esp32-p4/README.md) | The P4 firmware |

Until 1.5.x the firmware also carried a web editor of its own and a session mode in which the box itself spoke the pedal's protocol (a Raspberry Pi
version of it came before that). Both are gone: the editor is ToneStrand. They remain in this repository's history.

## Disclaimer

The firmware is an independent project. It is not affiliated with, authorized, endorsed, or sponsored by Line 6 or Yamaha Guitar Group. "Line 6", "Helix",
"HX", and "HX Edit" are trademarks of their respective owners and are used here only to identify the hardware the box talks to.

The software is provided "as is", without warranty of any kind. You assume all risk. Back up your presets before you write to the device.

## Acknowledgements

ToneRelay stands on work that other people published first. Thank you.

- [TonePush](https://github.com/crmne/tonepush) (MIT) was the USB engine of the earlier session mode. Its crates (`hx-proto`, `hx-usb`, `hx-catalog`) were
  bundled here until that mode was removed; they remain in this repository's history, with their licence.
- [openhx](https://github.com/allansomensi/openhx) was the first USB stack in this tree.
- [helix_usb](https://github.com/kempline/helix_usb) is a Python reference for HX USB framing, against which captures were checked.

## License

MIT. See [LICENSE](LICENSE).

Lab notes on the editing-channel check are in [docs/dev-notes-probe.md](docs/dev-notes-probe.md). A KiCad packet for a battery-powered ESP32-P4 gadget
(USB HS host + C6 radio) is in [docs/hardware/README.md](docs/hardware/README.md).
