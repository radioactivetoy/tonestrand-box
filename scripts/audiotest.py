#!/usr/bin/env python3
"""Drives the Box's USB audio capture TEST (docs/dev/audio-test.md). Standard library only.

  audiotest.py HOST --token TOKEN [--seconds 5] [--play] [--label idle] [--out DIR]
  audiotest.py HOST --pair            (press BOOT on the box when asked; prints the token)

HOST is tonestrandbox.local or the box's IP address. Records on the box, prints what it counted, and saves
<label>-ch12.wav (processed sound) and <label>-ch56.wav (dry guitar) plus <label>.json in DIR.
"""
import argparse, json, os, sys, time, urllib.error, urllib.request


def call(host, path, token=None, method="GET", timeout=30):
    req = urllib.request.Request(f"http://{host}{path}", method=method, data=b"" if method == "POST" else None)
    if token:
        req.add_header("Authorization", f"Bearer {token}")
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            return r.read()
    except urllib.error.HTTPError as e:
        return e.read()


def jcall(*a, **k):
    return json.loads(call(*a, **k))


def pair(host):
    r = jcall(host, "/api/pair", method="POST")
    if not r.get("ok"):
        sys.exit(f"pairing refused: {r}")
    print(f"Press the BOOT button on the box now (within {r['seconds']} s) ...")
    nonce = r["nonce"]
    for _ in range(40):
        time.sleep(1)
        r = jcall(host, f"/api/pair?nonce={nonce}")
        if r.get("token"):
            print("token:", r["token"])
            return
        if not r.get("pairing"):
            break
    sys.exit("no button press seen")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("host")
    ap.add_argument("--token")
    ap.add_argument("--pair", action="store_true")
    ap.add_argument("--seconds", type=int, default=5)
    ap.add_argument("--play", action="store_true", help="also run the playback stream (only if nothing arrives without it)")
    ap.add_argument("--label", default="run")
    ap.add_argument("--out", default=".")
    a = ap.parse_args()
    if a.pair:
        return pair(a.host)
    if not a.token:
        sys.exit("--token is needed (or run with --pair, or type `token` on the box's serial console)")
    r = jcall(a.host, f"/api/audiotest/start?seconds={a.seconds}&play={int(a.play)}", a.token, "POST")
    if not r.get("ok"):
        sys.exit(f"start refused: {r}")
    print(f"recording {a.seconds} s on the box ... (move things on the pedal now if this is the 'editing' run)")
    st = {}
    for _ in range(a.seconds * 4 + 60):
        time.sleep(0.5)
        st = jcall(a.host, "/api/audiotest/status", a.token)
        if st.get("state") != "running":
            break
    os.makedirs(a.out, exist_ok=True)
    with open(os.path.join(a.out, f"{a.label}.json"), "w") as f:
        json.dump(st, f, indent=2)
    if st.get("state") not in ("done", "error"):
        sys.exit(f"unexpected: {st}")
    if st.get("error"):
        print("NOTE:", st["error"])
    if "frames" in st and "gap_events" in st:
        print(f"audio {st['audio_ms']} ms of {st['wall_ms']} ms on the clock; missing {st['missing_ms']} ms")
        print(f"microframes: {st['packets']} seen, {st['good']} with audio, {st['empty']} empty, {st['not_received']} not received")
        print(f"dropouts: {st['gap_events']} (longest {st['max_gap_microframes']} microframes = {st['max_gap_microframes'] * 0.125:.3f} ms)", end="")
        print("  at ms:", [g["at_ms"] for g in st["gaps"]] if st["gaps"] else "none")
        print(f"editing: session open={st['editing_session_open']}, pedal packets during the recording in={st['editing_in_packets']} out={st['editing_out_packets']}")
        print(f"host: callbacks {st['callbacks']}, longest gap between them {st['max_callback_gap_us']} us, fewest transfers queued {st['min_transfers_in_flight']}")
        for l in st["levels"]:
            print(f"  channel {l['channel']}: peak {l['peak_db']} dBFS, rms {l['rms_db']} dBFS, clipped {l['clipped']}")
        print("sample alignment:", st["alignment"])
        for pair_, name in ((12, "ch12"), (56, "ch56")):
            data = call(a.host, f"/api/audiotest/wav?pair={pair_}", a.token, timeout=120)
            path = os.path.join(a.out, f"{a.label}-{name}.wav")
            with open(path, "wb") as f:
                f.write(data)
            print("saved", path, len(data), "bytes")
    else:
        print(json.dumps(st, indent=2))


main()
