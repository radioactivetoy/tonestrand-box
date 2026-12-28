# Troubleshooting

Find what you see, then follow the steps. Everything here comes from the other guides in this folder and from the tests on our
board (a Waveshare ESP32-P4-NANO with an HX Stomp); [status](status.md) says what has and has not been verified.
The ToneStrand side of the same problems is in the app's
[troubleshooting page](https://github.com/radioactivetoy/ToneStrand/blob/main/docs/TROUBLESHOOTING.md).

The board has only a power light, so nothing blinks. Wait about 10 seconds after power-up before you judge anything.

## ToneStrand says the pedal "did not answer the opening handshake"

The pedal's editing channel is stuck. Since 1.4.2 the Box closes the session on the pedal after every ToneStrand session, so
quitting ToneStrand, updating the Box, and restarts the Box makes by itself no longer cause it. It can still happen after a **RESET
press or a crash while ToneStrand is connected**, and after installing 1.4.1 or older.

1. Unplug the pedal's USB cable from the Box, wait 5 seconds, and plug it in again, or
2. take all power off the Box (the pedal's USB port loses power too), wait about 10 seconds, switch it on.

**Known issues in 1.5.0.** Now and then a new connection to the Box fails: try again, it usually works. If the Box restarts during or right after a connection, the pedal can stop answering until the Box is switched off and on or the pedal's cable is replugged (one test on one Box saw it after five quick restarts in a row; whether it is new in 1.5.0 is not known, and a fix is being tested). A client that connects right after another one has left now waits up to 4 seconds for the Box to close the previous session.

A replug that is too quick does not free it, and can cause it: if the cable is plugged back in within about 2 to 3 seconds while ToneStrand is connected, the pedal can stay silent. With the cable out for 3.6 seconds or longer the pedal answered every time (six pulls on one HX Stomp, the same on 1.5.0). Leave the cable out for 5 seconds.

Pressing RESET does not free it. If it keeps happening, run ToneStrand's **Gig check** (connection menu): it shows crashes,
power dips and low memory.

## The Box's own network (the setup network)

| You see | What to do |
|---|---|
| No `ToneStrand Box ......` network after power-up | Wait 10 seconds. Phones keep an old list for minutes: turn Wi-Fi off and on. If the Box has joined your Wi-Fi, its own network is switched off about 45 seconds later: that is normal, use the Box's address on your network. |
| The page at `http://192.168.4.1` does not open | Your phone or computer must be on the Box's network (mobile data off). The page is plain HTTP: type `http://`. |
| The page lists no Wi-Fi networks | Only 2.4 GHz networks show. In direct mode the page does not scan at all. If a normal Box scans nothing, the Wi-Fi chip may have the wrong firmware: see [the C6 notes](dev/c6-coprocessor.md). |
| The page refuses to set up Wi-Fi | A Box whose own network is still open refuses it, so your password is not sent in the clear. Set a password for the Box's own network first (8 to 63 characters); the network restarts, so join it again with the password and open the page again. |
| The page asks you to press BOOT | You are changing Wi-Fi from your home network: press **BOOT** once on the board, briefly, within 30 seconds. On the Box's own network no press is needed. |
| Your computer loses internet | Expected while it is on the Box's own network. |
| The connection drops while you scan | A PC on the Box's own network often loses it for a few seconds during a scan. The page fetches the result when you are back; or type the network name instead of picking it. |

## The Box does not join your Wi-Fi

- The Box does **2.4 GHz only**. A phone hotspot needs its compatibility option (iPhone: *Maximize Compatibility*).
- If it cannot join any saved network for 40 seconds its own network comes back: repeat the setup.
- It remembers three networks. A fourth replaces the one it joined longest ago.
- On power-up it joins the network it used last, else the strongest saved one in range.
- After it moves to another network your phone is no longer on the same Wi-Fi, so the page cannot reach it. Put the phone on that network and open ToneStrand, or add the Box by its address.

## Wi-Fi drops or editing stalls

Weak signal is the usual cause. ToneStrand's Gig check reports the Box's signal (strong, fair, weak) and how often it dropped. Move the
Box or the router closer, or use direct mode (below). Large transfers (IR uploads, listening clips) are paced gently or take a while:
about half a megabyte per second is the ceiling on this board.

## Direct mode

Hold **BOOT for 2 to 4 seconds** and let go (count: there is no light). The Box raises its own network and stops joining Wi-Fi until it restarts.
Join it from your computer and use `192.168.4.1`. If nothing happens, you may have held too short (under 1.5 s is a pairing press) or too
long (5 seconds is a factory reset). To go back to your Wi-Fi, unplug the Box and plug it in again.

## Pairing

- **Pair** in ToneStrand, then press BOOT once, briefly, **within 30 seconds**. Don't hold it.
- "Another device is pairing": wait a minute; one pairing at a time.
- "The box did not accept the saved pairing": press **Pair** again.

## Factory reset

Hold BOOT **5 seconds** while it runs. It forgets all Wi-Fi networks, the password of its own network, the pairing token and every Bluetooth pairing,
then restarts and brings back the setup network after about 5 seconds. Every device must pair again; an iPad or Mac must forget the Box in its Bluetooth lists.
Do not hold BOOT while plugging the power in: that starts the chip's download mode instead of the firmware.

## The pedal

| You see | What to do |
|---|---|
| ToneStrand does not find the pedal | Unplug the pedal's USB cable (at the Box's USB-A port), wait 5 seconds, and plug it in again. If it is still missing, unplug the pedal's 9 V power for a moment. |
| "another computer is using the pedal through this box" | Disconnect the other ToneStrand; the Box serves one editor at a time. |
| "the box lost USB contact with the pedal" | Check the USB cable and the pedal's power. Gig check counts how often the pedal dropped off the port. |

## Updates over Wi-Fi (1.5.0 and newer)

ToneStrand's **Update the Box** window (connection menu, with the Box connected; disconnect from the pedal first) sends a release over Wi-Fi in about two minutes. Don't switch the Box off and keep the router on until it says Done.

| You see | What to do |
|---|---|
| "can only be installed with the USB cable" | **The first move to 1.5.0 needs the cable**: a Box on 1.4.x has a different flash layout and no update feature. Install 1.5.0 with the web installer or `scripts/flash.sh` (Wi-Fi, token and pairings stay; the catalog is erased). |
| The Box went back to its old version | The new version did not stay up, or the chip restarted by itself on its first start (a rare start-up fault). The window says which and offers **Send the update again**; after two start-up faults in a row switch the Box off and on, wait a minute and try later. |
| The Box refuses the file | It accepts only an image signed with the release key, refuses older versions and needs the pairing token. Pair again if needed. |
| ToneStrand cannot connect after the update | Wait a minute; if the pedal still does not answer, switch the Box off and on once. |

Details: [dev/ota.md](dev/ota.md), [OTA protocol](../firmware/docs/ota-protocol.md).

## Flashing

| You see | What to do |
|---|---|
| The flasher page does not offer a port | Use desktop Chrome or Edge. Safari, Firefox and phones cannot flash from a page. |
| No serial port | Use the board's **UART USB-C** port (not the USB-A one) and a cable that carries data. On Linux add your user to `dialout`. |
| `espflash` cannot connect | Unplug and replug; else hold **BOOT**, tap **RESET**, release **BOOT**, and run it again. Close other programs that use the port. |
| The flash stalls, or the board does not boot afterwards | Faster flashing speeds stall on this board; the page stays at 115200. Flash again at the normal speed. |
| After an update ToneStrand cannot connect | Power-cycle the Box once (see the first section). |

More in [flashing](flashing.md#troubleshooting).

## Bluetooth MIDI

Off by default since 1.5.0, also on a Box updated from an older release: switch it on in ToneStrand's Settings > Pedal, ToneStrand Boxes (the Box restarts). While it is on, anyone in range can pair and Wi-Fi gets slower. See [Bluetooth MIDI](bluetooth-midi.md#if-the-ipad-lists-the-box-but-will-not-connect). It has not been tested on this fork.

## Still stuck?

Open an [issue](https://github.com/radioactivetoy/tonestrand-box/issues) with the firmware version, what you did, and, from a browser on the Box's network, the output of
`http://<box address>/api/relay` (it holds no Wi-Fi password or token). A Box newer than 1.4.2 also has `/api/diag` (needs the pairing token; ToneStrand's Gig check reads it for you): see [diag-protocol](../firmware/docs/diag-protocol.md).
