> **Bluetooth MIDI is OFF by default** (releases after 1.4.2). Switch it on in ToneStrand's Settings (Box section; the box restarts), or with `POST /api/ble {"on":true}` and the box's token. While it is off the box starts no Bluetooth stack and does not advertise. Releases up to 1.4.2 always had it on; a box updated from one of them comes up with it off. While it is on, anyone within Bluetooth range can pair with the box, and the box's Wi-Fi gets slower (measured once on one box: ping 7 ms off, 48 ms on; free internal memory 223 KB off, 188 KB on).
>
> **Status:** this guide comes from the Helrig Box guide (see [PROVENANCE](../PROVENANCE.md)) and is renamed. Bluetooth MIDI has **not** been tested on this fork (the box advertises; nothing has paired with it here). The fix that makes the Bluetooth controller start is in; see [status](status.md).

# Bluetooth MIDI: switch presets from OnSong or any MIDI app

The ToneStrand Box can act as a Bluetooth MIDI device. Your setlist app sends a preset change for each song, and the box passes it to the pedal over USB.

It does the job of a Bluetooth MIDI adapter such as a WIDI Jack, with the box you already use for Wi-Fi. This is MIDI only. It switches presets. It does not edit them: editing still goes over Wi-Fi or USB, in ToneStrand.

## What it is for

**Setlist apps.** Tell OnSong which preset a song uses. When you open the song, the pedal changes. The app also sends its tempo clock, and the box passes that on too.

**Your app following the pedal.** A preset or snapshot change you make on the pedal's footswitches reaches your tablet or phone as MIDI: program changes, control changes and notes. On our bench, a snapshot change on an HX Stomp showed up in an app on an iPhone as control change 69 on channel 7. SysEx and MIDI clock from the pedal are not sent back. The HX Stomp repeats what it receives on its USB MIDI port, so the box drops that echo and your app does not hear its own messages. This needs firmware v1.2.0 or later.

**The rest of your rig.** On our bench the HX Stomp's own MIDI Thru passed the messages on to other pedals.

**Editing and switching together.** ToneStrand can edit the pedal over Wi-Fi while your app switches presets over Bluetooth. We ran both at once.

**Other apps.** AUM and the Nord app listed the box as connected. We have not tried more than that.

## What you need

- A ToneStrand Box with the Bluetooth MIDI firmware (v1.1.0 or later; v1.2.0 to get the pedal's changes back in your app). Build and flash it as in [flashing](flashing.md). A box you already have keeps its Wi-Fi networks.
- The pedal in the box's USB-A port, as usual.
- An iPad or a Mac.

This part does not go through ToneStrand: the app talks to the box directly. The pairing here is Bluetooth pairing, in your iPad's or Mac's own list. It is separate from ToneStrand's pairing, the BOOT-button step you do for editing over Wi-Fi.

## Set it up on an iPad

1. Open a list of Bluetooth MIDI devices. Apple's own list is the one apps such as AUM show.
2. Tap **ToneStrand Box**. The first time, accept the pairing request. The list can say "Not Connected" for a moment. Close it and open it again to see the new state.
3. In OnSong, pick the box as the MIDI output.

OnSong's own Bluetooth button did not connect the box in our tests. Connect it from the list in step 1 first. OnSong then shows it as connected.

## Set it up on a Mac

1. Open Audio MIDI Setup, then **Window**, **Show MIDI Studio**.
2. Click the Bluetooth icon, then **Connect** next to ToneStrand Box. Accept the pairing request.
3. The box is now a MIDI destination in every Mac app.

## What it does not do

- It does not edit presets over Bluetooth.
- From the pedal, it sends back program changes, control changes and notes only (a preset or snapshot change made on the pedal reaches your app). SysEx and MIDI clock from the pedal are not passed on.
- Anyone within Bluetooth range can pair with the box. There is no pairing window yet. Once paired, the link is encrypted.
- It has only been tried with an HX Stomp, an iPad, a Mac and an Android tablet. Windows and Linux are untried.

## If the iPad lists the box but will not connect

Turn the iPad's Bluetooth off and on, then try again. If that fails, forget the box and pair it again. On an iPad, forgetting it in the Bluetooth MIDI list (**Edit**) is not enough: also forget it in **Settings**, **Bluetooth**, under **My Devices**. Pair again after that. In our test the first connection right after a fresh pairing dropped once, and tapping the box again connected it. After pairing again, close OnSong and ToneStrand completely and open them again: neither listed the box as connected until we did.

Do the same after a factory reset (BOOT held for 5 seconds) or after flashing with **Start as a new box**. The box forgets its Bluetooth pairings, so your iPad or Mac has to forget the box too.

OnSong, WIDI and Bluetooth are trademarks of their owners. ToneStrand Box is not affiliated with Line 6 or Yamaha Guitar Group.
