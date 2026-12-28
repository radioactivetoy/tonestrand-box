# Health report (version 1)

`GET /api/diag` answers what the Box knows about itself, in one small JSON object. ToneStrand's Gig check reads it. It only reads counters the Box keeps anyway: it does not open the pedal, so it is safe to ask at any time, also while a client is connected or a recording runs. Needs the same `Authorization: Bearer <token>` as `/api/relay` (POST) and `/api/audio/*`; without it: 401 `unauthorized`.

`GET /api/relay` carries `"diag":1` when the firmware has this call. A firmware without the field answers 404 to `/api/diag` (Box 1.4.2 and older): a client can fall back to `/api/audio/status`, which has `wifi`, `heap` (with `uptime_s`) and `editing_probe` since 1.4.0, but no reset reason and no boot id.

```json
{"ok":true,"version":1,"built":"Dec 26 2026 18:30:00","uptime_s":3600,"boot_id":"00abc123",
 "reset":{"code":1,"name":"power on","unexpected":false},
 "wifi":{"joined":true,"rssi":-61,"channel":6,"disconnects":0,"last_reason":0,"last_s_ago":0},
 "memory":{"internal_free":140000,"internal_min":61600,"psram_free":20000000},
 "pedal":{"present":true,"claimed":false,"appeared":1,"attached":1,"gone":0,"usb_drops":0},
 "editing_probe":{"runs":1,"answered":1,"last":{"answered":true,"ms":12,"...":"..."}}}
```

- `boot_id`: a random number chosen at each start. A client that remembers it knows, the next time, whether the Box has restarted in between.
- `reset`: why the chip started this time (ESP-IDF `esp_reset_reason()`): `code`, plain `name`, and `unexpected`, which is true for a crash, a watchdog, a power dip, an eFuse error or a CPU lock-up, and false for power on, the RESET button and a restart the firmware asked for itself.
- `wifi`: `joined` (on the router now), `rssi` in dBm (0 when not joined), the router's `channel`, how many times the router link was lost since boot, the ESP-IDF reason code of the last loss and how many seconds ago it was.
- `memory`: internal RAM now and the lowest it has been since boot (the number to watch: below about 30 KB the Box gets unstable), and free PSRAM.
- `pedal`: on the USB port now, a client holds it, `attached`: how many times it arrived on the port since boot (1 is normal), `gone`: how many times it left, which is the number of cable drops (an unplug and replug counts once, with or without a session open; the pedal reported twice at start-up counts as one arrival). `appeared` is the older counter (arrivals plus departures, so one drop adds 1 or 2); kept for ToneStrand 1.4.x, new clients should use `attached` and `gone`. `usb_drops`: USB read failures. `attached` and `gone` exist since Box 1.6.1; a firmware without them has only `appeared`, from which a client can tell at least ceil((appeared - 2) / 2) drops.
- `editing_probe`: the last check of the pedal's editing channel, the same object as in `/api/audio/status` (the Box does one after every client leaves, and `POST /api/audio/probe` does one on request). Left out on a firmware that cannot record.
- `built`: compile date and time. The Box has no version number of its own in the firmware; this tells two builds apart.
