# Audio capture protocol (version 1, revision 3)

How a client (ToneStrand) asks the Box to record a short clip of the pedal's USB audio and fetches it over Wi-Fi. The clip is for analysis (levels, frequency response, tone matching): it is a few seconds at most, nobody listens live, and delay does not matter, but the clip must be complete. Status: in the Box firmware since 1.4.0 (`audio.revision` 2); the bench tests behind it are in `docs/dev/audio-test.md`.

## What the Box does

- The Box is a second USB client of the pedal: it takes the pedal's audio streaming interfaces only while it records, and does not disturb the editing interface: while no editing session is open, a recording reads and discards the editing channel so it is not left unread. Editing through the Box keeps working during a recording (bench result: 88 editing packets in, 86 out, no loss beyond 2 lost 125 µs slots in 10 s).
- During a recording the Box also runs the pedal's playback stream with silence. The HX Stomp only streams its recording side that way (recording interface switched on before playback). Nothing audible is sent and nothing is written to the pedal.
- The clip is kept in the Box's RAM (up to 10 s of all 8 channels, about 15 MB) until it is discarded, the next recording starts, or the Box restarts.
- One recording at a time. Wi-Fi is shared with editing: fetch the clip in small pieces (below), not in one transfer.

## Is it there?

`GET /api/relay` (the existing endpoint) carries `"audio":{"version":1,"revision":3,"max_seconds":10,"rate":48000,"signals":["none","sweep"],"signal_max_level_db":-24,"live_fetch":true,"channel_select":true,"levels_optional":true,"meter":true,"meter_block_ms":100}` (the last four are revision 3) when the firmware can record. **A missing `audio` field means it cannot.** `revision` 2 is the first with correct samples in every fetch (live pieces and the whole clip are the same bytes, also for quiet clips); a firmware without `revision` has bugs in the sample bytes and a client should ask the person to update the Box. Every other call below answers 404 on such a firmware.

## Calls

All calls need the same `Authorization: Bearer <token>` as `/raw` and `/api/relay`. Plain HTTP, like the rest of the Box.

### Start: `POST /api/audio/record?seconds=5&signal=none`

`seconds` is 1 to 10 (default 5). `signal` says what the Box plays into the pedal's USB 5/6 while it records: `none` (silence, the default) or `sweep`; the capability's `signals` list says which values a firmware accepts, any other value answers `bad_request`.

**`signal=sweep&level_db=-34`:** `seconds` must be at least 6. `level_db` (default -34) is clamped by the Box to `signal_max_level_db` (-24), never an error; a value below -90 or not a number is `bad_request`. The signal is exactly ToneStrand's sweep (core/src/ears/signal.rs): 1.0 s silence, then 4.0 s of a logarithmic sweep from 60 to 14000 Hz (`A*ramp*sin(2*pi*f1*T/k*(exp(t*k/T)-1))`, T = 4, k = ln(14000/60), A = 10^(level_db/20), raised-cosine fades of 0.25 s at both ends), then silence until the recording ends; the same samples on USB channels 5 and 6, nothing on the others. Playback starts a few ms before the first recorded sample; clients align by correlation. Samples are sent right-justified in the 4-byte slots, like the pedal sends its own, so a pedal that read them left-justified would play it 48 dB quieter, not louder. The client, which owns the editing connection, asks the person for approval and switches and restores the Input block (USB 5/6), exactly as over USB; the Box only plays what it is told, up to its hard limit.

**Silence:** the signal ends with the recording; any error ends it; `POST /api/audio/stop` ends it (and the recording) at once; and the Box mutes it when it has seen no authorised request for 6 s, so a client must poll `status` at least every 2 s while a sweep records.

Answers at once, the recording runs on in the background (about `seconds` + 1 s):

```json
{"ok":true,"id":7,"seconds":5}
```

`id` names this recording; each start makes a new one and drops the previous clip.

**Revision 3 options** (each only when the capability above lists it; an older Box ignores them and records everything): `channels=1256` keeps only the listed channels (digits 1 to 8, any order; anything else is `bad_request`). The clip then takes half the memory and the Box finishes sooner; fetching a channel or pair that was not kept answers `bad_request`. `levels=0` leaves out the Box's own measurement over the whole clip (`levels` in the status is then empty). If none of the listed channels exist on the pedal, everything is kept.

### Status: `GET /api/audio/status`

```json
{"ok":true,"version":1,"state":"ready","id":7,"seconds":5,"rate":48000,"format":"s24le",
 "frames":240150,"pairs":["12","34","56","78"],"channels":[1,2,3,4,5,6,7,8],
 "quality":{"audio_ms":5003,"wall_ms":5004,"missing_ms":1,"dropouts":0,"longest_dropout_us":125,"editing_session_open":true},
 "levels":[{"channel":1,"peak_db":-7.6,"rms_db":-22.2,"clipped":0}, "... eight entries ..."],
 "error":null}
```

- `state`: `idle` (nothing yet or discarded), `recording`, `ready` (clip complete enough to fetch), `error`.
- `levels` are the Box's own measurement in dBFS over the whole clip (silence is -200). `quality.dropouts` counts gaps of one or more missing 125 µs slots; `missing_ms` is the audio shorter than the clock time. A clip with `dropouts` above 0 is still returned: the client decides.
- `wifi` is a diagnostic: how often the Box lost its router since it started (`disconnects`), the reason code of the last time (`last_reason`) and how long ago (`last_s_ago`), the router link's signal in dBm (`rssi`, 0 when the Box is not on a router) and its `channel`, and the radio's power-save mode (`ps`: 0 none, 1 minimum, 2 maximum modem, -1 unknown). `heap` is `internal_free` and `internal_min` (free internal memory now and the lowest since start, in bytes) and `uptime_s`. A client may ignore both.
- While `recording`, `frames` grows and `quality`/`levels` are absent. In `error`, `error` is `{"code":"...","message":"..."}` (codes below) and a partial clip can exist (then `frames` is above 0).
- Which pair is which (processed, dry) is the client's knowledge of the pedal (HX Stomp: 1/2 processed, 5/6 dry guitar). The Box does not interpret.

### Fetch a piece: `GET /api/audio/chunk?id=7&pair=12&offset=0&frames=2048`

`pair` is `12`, `34`, `56` or `78` (stereo), or a channel number `1` to `8` for that channel alone (mono, 3 bytes a frame; the pedal's dry guitar 5 and 6 are identical, so `pair=5` halves the transfer). `offset` and `frames` count audio frames from the start of the clip; `frames` is at most the whole clip (480000), so a clip can come in **one request**: the Box sends it in 12 KB blocks as one chunked answer (no `Content-Length`; `X-Audio-Bytes` has the length). The answer is the bytes only, `application/octet-stream`: **24-bit signed little-endian samples, interleaved left, right, 3 bytes each** (6 bytes a frame, full scale is plus/minus 8388607), with these headers:

`X-Audio-Id`, `X-Audio-Offset`, `X-Audio-Frames` (frames in this answer, fewer than asked at the end of the clip), `X-Audio-Total`, `X-Audio-Bytes`, `X-Audio-Rate: 48000`, `X-Audio-Format: s24le`.

An `offset` equal to the total answers 200 with no body and `X-Audio-Frames: 0`. The pieces can be fetched in any order and again; a failed piece is repeated with the same offset. Advice: one request at a time; the whole mono dry channel (`pair=5`, 10 s = 1.4 MB) in one request with a timeout of 30 s, or pieces of 24000 frames (1 s) with the connection kept open; no pauses needed; a failed piece is repeated with the same offset. **Live fetch** (capability `live_fetch: true`): while the state is `recording`, a piece whose frames are all captured already (`offset+frames` at most the status `frames`) is served, with the same rules; anything beyond answers 409 `not_yet` (not an error state: ask again shortly). A live piece has exactly the same samples as the same frames fetched after the recording ended (the HX Stomp's 24 bits are the top three bytes of each 4-byte slot; checked sample by sample on a real take). `X-Audio-Total` is the planned length while recording. Without the flag, fetching while `recording` answers `busy`.

### Live level meter (revision 3): `POST /api/audio/meter?channels=1256`, `GET /api/audio/meter?id=7&since=0`

For a meter that follows the playing, with no clip and nothing to fetch. The start answers `{"ok":true,"id":8,"block_ms":100}` (errors as for a recording: `busy`, `no_pedal`, `bad_request`). The Box measures blocks of 4800 frames (100 ms) of the chosen channels (default all) and keeps the last 32. The read answers

```json
{"ok":true,"id":8,"running":true,"block_ms":100,"seq":57,"lost":0,"channels":[1,2,5,6],
 "blocks":[{"seq":55,"peak":[-12.3,-12.1,-30.0,-30.0],"rms":[-24.0,-23.9,-41.2,-41.0]}],"error":null}
```

`seq` is the number of the next block to come; ask again with `since` set to the last `seq` you got plus one (at most 16 blocks come at once). `lost` counts blocks that were gone from the ring when you asked (you asked less than every 3 s). Levels are dBFS (-200 for silence), peak and RMS as in the status levels. `channels` is empty until the first read after the pedal's audio has started. `running:false` with `error:null` means it ended (stopped, or nobody asked for 6 s); an `error` object has the codes of a failed recording. Every authorised request keeps the meter going: ask at least every 2 s. A meter and a recording exclude each other (`busy`); `POST /api/audio/stop` ends the meter.

### Free it: `POST /api/audio/discard?id=7`

Frees the memory. `{"ok":true}`. A client should call it when it has the clip. Unknown `id`: `no_such_recording`.

## Errors

Every failure is `{"ok":false,"error":"<code>","message":"<text for a person>"}` with the HTTP status below.

| status | code | meaning |
|---|---|---|
| 401 | `unauthorized` | missing or wrong token |
| 400 | `bad_request` | a parameter is missing or out of range |
| 404 | `no_such_recording` | `id` is not the current clip, or there is none |
| 409 | `busy` | a recording is running (a new start, or a firmware without `live_fetch`) |
| 409 | `not_yet` | live fetch: those frames are not captured yet |
| 409 | `no_pedal` | no pedal on the Box's USB port |
| 409 | `restart_needed` | an earlier recording left USB transfers behind; restart the Box |
| 500 | `no_memory` | the clip does not fit |

Failures that happen during the recording appear as `state: "error"` in the status with these codes: `no_pedal`, `pedal_no_audio` (the pedal sent nothing), `usb_failed`, `device_gone`, `no_memory`, `restart_needed`.

### Stop: `POST /api/audio/stop`

Ends a running recording and its signal at once. What was recorded stays; the status then shows `state: "error"` with code `stopped`. Does nothing when nothing runs. Answers `{"ok":true}`.

### Status during and after, signal part

`"signal":{"kind":"sweep","level_db":-34.0,"played":true,"muted":false}`: the level actually used (at most -24), whether the sweep has started, whether the dead-man switch or a stop muted it. `{"kind":"none","played":false}` without a signal.

## Not in version 1

Playing into a pair other than 5/6 (a Helix re-amp input), other signals, a live stream, anything but 48 kHz. The bench endpoints `/api/audiotest/*` exist only in test builds and are not part of this protocol.

## Known issue: the editing channel can stop answering

ToneStrand never closes its editing session, and a restart or a USB bus reset with that session still open on the pedal can leave its editing channel silent (ToneStrand: "the pedal did not answer the opening handshake"); the audio is not affected. The Box now closes the session itself: after every client it sends the handshake and the close for the control, events and data channels (the pedal answers the handshake only when no old session talks over it), and before a restart it starts itself (factory reset) it does the same, refusing clients meanwhile. A RESET press or a crash with ToneStrand connected is not covered: replug the pedal's USB cable, or take all power off the Box (its USB port loses power too) and switch it on. The result of the last check is in `/api/audio/status` as `editing_probe` (`answered`, `ms`, `closed`, `boot` false for these) and, counted, in `tidy`; `POST /api/audio/probe` repeats the check on request.
