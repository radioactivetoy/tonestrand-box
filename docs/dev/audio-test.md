# USB audio capture test (bench firmware)

**What it answers:** can the Box record the HX Stomp's USB audio, and does the recording stay complete while the pedal is being edited? It started as a test. Recording and `/api/audio/*` are in the normal firmware since 1.4.0 ([protocol](../../firmware/docs/audio-capture-protocol.md)); this page covers the bench build (`audio-test.yml`), which adds `/api/audiotest/*` and the bench endpoints (restart, USB reset). It has run on hardware (see [status](../status.md)).

**What it does:** after one request it records 1 to 10 seconds (default 5) of the pedal's recording stream into the Box's PSRAM: all 8 channels, 48 kHz, 24 bits in 4-byte slots. It counts every 125 µs microframe that delivered no audio, then serves the result over Wi-Fi: a JSON report and WAV files for channel pairs (1/2 is the processed sound, 5/6 is the dry guitar). It touches only the pedal's audio streaming interface; the editing interface, presets and MIDI are not involved, and nothing is written to the pedal. Unless you start a recording, the firmware behaves like the normal one.

## What is known about the pedal (read from the descriptor, see the Box thread)

USB Audio Class 2.0, VID 0E41, PID 4246. Recording is interface 3, alternate setting 1: 8 channels, endpoint 0x83 IN, isochronous, asynchronous with implicit feedback, 224 bytes per microframe, interval 1. 48 kHz × 32 bytes is 192 bytes per microframe on average, which only fits High Speed, so the link is High Speed. Alternate setting 0 has no endpoint, so nothing flows until the alternate setting is selected. ESP-IDF's host library allocates the endpoints when an interface is claimed but does **not** send `SET_INTERFACE`; this test sends it itself, and sends alternate setting 0 again at the end.

## Flash it, and go back

You need espflash (the same one as in [flashing](../flashing.md), 4.7.0) and the board's **UART USB-C** port.

1. **Get the build.** GitHub > Actions > "Audio test build" > the latest run on branch `claude/project-thread-9bgixf` > Artifacts > `tonestrand-box-audiotest-…` (a zip with `hxbridge-p4`, `partitions.csv` and `audiotest.py`). It is built by the cloud, from the branch, with `sdkconfig.audiotest.defaults`.
2. **Flash it** (same command as a normal flash; the saved Wi-Fi networks and pairings are kept):
   ```
   espflash flash -p COM5 --chip esp32p4 --partition-table partitions.csv --partition-table-offset 0x8000 hxbridge-p4
   ```
   Replace `COM5` with your port. Do **not** add anything that clears the saved settings.
3. **Check it is the test build.** In a serial monitor the log shows `AUDIO TEST build: /api/audiotest/* is available`.
4. **Go back to the current firmware** whenever you like: open **https://radioactivetoy.github.io/tonestrand-box/** in desktop Chrome or Edge and install the latest release (1.4.0). That writes the bootloader, partition table and app only, so Wi-Fi and pairings stay. Or flash the release's `hxbridge-p4` and `partitions.csv` with the same espflash command.

If the test firmware misbehaves (does not start, loses Wi-Fi), go back with step 4; nothing it does is stored on the pedal or in the Box's settings.

## Run it

The test needs the Box's token. Either type `token` on the Box's serial console, or run `python audiotest.py HOST --pair` and press BOOT on the board when asked. HOST is `tonestrandbox.local` or the Box's IP address. Python 3 only; no packages.

1. **Editing idle** (ToneStrand not connected, or connected and untouched). Play a few seconds on the guitar and run:
   `python audiotest.py HOST --token TOKEN --label idle --out results`
2. **Editing running:** connect ToneStrand through the Box, start the recording, and keep editing on the pedal for the whole 5 seconds (move knobs, switch blocks, change snapshots). **Do not save presets.**
   `python audiotest.py HOST --token TOKEN --label editing --out results`
3. **Start-up variants** (`/api/audiotest/start?seconds=5&play=0|1&clock=0|1|2&recfirst=0|1&settle=<ms>`): `clock=1` first reads the pedal's clock (sampling frequency and validity, what Linux's driver does before it starts a stream) and `clock=2` also sets 48000; `recfirst=1` selects the recording alternate setting before the playback one; `settle` waits that many milliseconds after the SET_INTERFACE requests. What the pedal answered to each request is in the report under `setup`. Linux's driver also treats the HX Stomp specially: it does not support the clock's range request, so Linux takes 48 kHz as fixed.
4. If the report says the pedal sent no audio, repeat with `--play`: some devices only stream once the playback stream runs too. The Box then sends silence on the pedal's playback stream.

Send back the two `.json` files, and the `.wav` files if the sound is of interest (also the first sentence of any `NOTE:` line the script prints).

## Reading the report

- `audio_ms` against `wall_ms`: the audio recorded against the time that passed. They should be within a few milliseconds; `missing_ms` is the difference.
- `gap_events`: how many times one or more consecutive microframes delivered nothing. `gaps` lists where (in ms from the start) and how long. **This is the dropout count.** Zero with editing running is the result we hope for.
- `empty` (the pedal sent nothing) and `not_received` (the host controller skipped the microframe: the Box was too slow or the bus was busy) say which side lost it.
- `packet_status` and `transfer_status` count each microframe and each whole transfer by outcome, in the order `completed, error, timed_out, canceled, stall, overflow, skipped, no_device`. All microframes `completed` but `empty` means the pedal sends nothing; many `skipped` or `error` means the Box's USB host did not receive them. These counts are also in the report when no audio arrived.
- `max_callback_gap_us`, `min_transfers_in_flight`: how close the Box came to running out of queued transfers. Four transfers of 4 ms each are queued; a callback gap near 16 ms would mean a loss was near.
- `editing_in_packets` / `editing_out_packets`: pedal editing packets that went through the Box during the recording. If they are 0 in the "editing" run, nothing was edited through the Box and the run does not count.
- `levels`: peak and RMS per channel in dBFS. 1/2 and 5/6 should show the guitar. `alignment` says how the 24 bits sit in the 4-byte slot; the WAV files are corrected to 32-bit left-justified.

## Limits of this test

- Not tested on hardware at all. Several things could stop it: the host library may not schedule this endpoint as expected, the pedal may need another request first, or the recording may drop while Wi-Fi is busy. The report is meant to show which.
- One recording at a time; only 1 to 10 s (up to about 15 MB of PSRAM). Do not start another while a WAV is downloading.
- The Box does not try to keep time with the pedal: it records what arrives. That is enough to analyse a clip, which is the goal.
- Sending a test signal into the pedal (USB 5/6) is not part of this. `--play` only sends silence.
- The status and WAV are protected by the Box's token, as the relay is; the traffic itself is plain HTTP like the rest of the Box.

## Code

`components/tonerelay/audcap.c` (USB and HTTP, built only with `CONFIG_TONERELAY_AUDIO_TEST`), `audcap_core.c` (counting, storing, levels, WAV; runs on a PC: `components/tonerelay/test/audcap_core_test.c`), `scripts/audiotest.py`, `.github/workflows/audio-test.yml`.

## The feature built from it

The app's interface (`/api/audio/*`, chunked fetch, same token as editing) is described in [firmware/docs/audio-capture-protocol.md](../../firmware/docs/audio-capture-protocol.md). It is built from the same `audcap.c` with `CONFIG_TONERELAY_AUDIO` (`sdkconfig.audio.defaults`), which the test build includes; it is not in the normal firmware yet. The Box also logs why its Wi-Fi drops now (reason code), shown with the uptime in the test report.
