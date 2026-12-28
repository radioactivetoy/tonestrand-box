# The P4 firmware (Waveshare ESP32-P4-NANO)

USB-host firmware: it claims the pedal's editing interface for one WebSocket client at a time (`/raw`, the relay) and serves the Wi-Fi setup page over its own
network (SoftAP) and the home network (STA). The editor is ToneStrand. The box does not speak the pedal's protocol (see
[docs/raw-relay-protocol.md](../docs/raw-relay-protocol.md)).

The P4 talks to the pedal on the **USB-A** OTG high-speed port. The onboard **ESP32-C6-MINI-1** provides Wi-Fi 6 and Bluetooth 5 over SDIO (CLK 18, CMD 19,
D0-D3 14-17, RESET 54). Wi-Fi credentials and the hotspot password are stored in NVS only. They are never compiled in.

Most of the firmware is C (`components/tonerelay/`). A small Rust part (`src/main.rs`) starts it and answers `POST /api/cmd` and `/ws`: `ping`, `info`, the Wi-Fi
setup operations, and the rule about who may send which of them (the token).

## Build and flash

See [docs/dev/build.md](../../docs/dev/build.md) and [docs/flashing.md](../../docs/flashing.md). The partition table (`partitions.csv`) has two app slots for updates
over Wi-Fi; flash it with the app.

## First-time setup

First boot raises an **open** SoftAP named after the profile ("ToneStrand Box" plus the box's id). The setup page (`http://192.168.4.1`) asks first for a
password for that network, then lists the 2.4 GHz networks the C6 can see. See [docs/setup.md](../../docs/setup.md).

### Serial (USB-C UART)

```
wifi MyNetwork mypassword
wifi "Name With Spaces" mypassword
wifi-forget
```

The password is not logged. The box keeps up to three networks, the one joined last first: each `wifi` command (and each join from the setup page) adds one, and when
there are three the one joined longest ago is dropped. At power-up with more than one saved, the box looks for them and joins the one joined last if it is in range,
else the strongest of the others. `wifi-forget` clears **all** saved networks. It does not remove the hotspot password. A hidden network is only joined when it is
the only one saved.

### Factory reset (BOOT button)

Hold the board's **BOOT** button for 5 seconds while the firmware is running. The box forgets the home network, the hotspot password **and** its token, restarts,
and raises its open setup network again, as a new box does. Do not hold BOOT while the board powers up or resets: that starts the chip's download mode instead.
The NANO has only a power LED, so nothing blinks; the setup network reappearing about 5 seconds after the restart is the sign.

To do the same from a computer, `scripts/provision.sh -p /dev/ttyACM0` writes an empty settings partition (NVS) to the board and nothing else; `--dry-run` shows what
it would write. It needs ESP-IDF's tools (`IDF_PATH`) and `espflash`.

## Custom PCB

A KiCad handoff for a battery-powered board that keeps this firmware's SDIO/USB pin map is in [docs/hardware/README.md](../docs/hardware/README.md).

## Products built on ToneRelay

A product with its own names, setup page and defaults keeps its **profile** in its own repository and builds the firmware with it:
see [components/tonerelay/profiles/README.md](components/tonerelay/profiles/README.md).
