# Editing-channel probe (diagnostic, audio builds)

`POST /api/audio/probe` (bearer token) opens the pedal's editing interface like ToneStrand does, sends the opening handshake on the control
channel, waits up to 1.5 s for an answer, sends ToneStrand's closing message and releases the interface. Nothing is written to the pedal.
It answers 409 `busy` while a client, a recording or another probe has the pedal. The result is also in `/api/audio/status` as
`editing_probe` (`runs`, `answered`, `last{answered, ms, bytes, head, open, closed, boot, at_s}`). In the audio test build (`CONFIG_TONERELAY_AUDIO_BOOT_PROBE`) one probe also runs by itself about 6 s after
the pedal appears at start-up (`boot: true`); releases after 1.4.0 do not, because it writes to the pedal at every start. `answered: false` with `open: 0` is the stuck state ToneStrand reports as "the pedal did not
answer the opening handshake".
