# Updates over Wi-Fi

How a Box updates itself from ToneStrand, what protects it, and what the maintainer has to keep safe. The wire protocol is in [firmware/docs/ota-protocol.md](../../firmware/docs/ota-protocol.md).

## Flash layout (16 MB)

| Part | Offset | Size |
|---|---|---|
| nvs (Wi-Fi, token, pairings) | 0x9000 | 24 KB |
| phy_init | 0xf000 | 4 KB |
| ota_0 | 0x10000 | 4 MB |
| ota_1 | 0x410000 | 4 MB |
| otadata (which slot runs, and whether the new one is confirmed) | 0x810000 | 8 KB |
| catalog (LittleFS, not used: kept so the layout does not change) | 0x820000 | 7.875 MB |

Up to 1.4.x there was one 6 MB `factory` slot and an 8 MB catalog. The app image is 3.3 MB (the `hxbridge-p4` file in a release is the bigger ELF with debug information, not what runs), so two 4 MB slots fit and the catalog partition (once used for Line 6 model files for the Box's own web editor, which is gone; ToneStrand never read them) keeps almost all of its 8 MB, unused.

## The move to the new layout (once, by cable)

A Box on 1.4.x cannot be moved over Wi-Fi, because the update needs the second slot and a new bootloader. Install the first version with updates by cable (web installer or `scripts/flash.sh`). The installer writes the bootloader, the partition table, the app and a blank `otadata`; it does **not** touch the settings (0x9000), so Wi-Fi, token and pairings stay.

The catalog is lost: it now starts at another place and is 128 KB smaller, so the old file system does not mount and the Box formats it at the first start. Nothing of value was in it: ToneStrand never used it.

Way back: flash release 1.4.2 by cable with its own `partitions.csv` (the old layout). Settings stay.

Every later cable update must also blank `otadata` (the web installer and `scripts/flash.sh` do), otherwise a Box that was updated over Wi-Fi would keep starting the version in the second slot.

## What happens in an update

1. ToneStrand reads `update.json` from the newest Box release, downloads the image, checks its SHA-256, and sends it (`POST /api/update`) with the pairing token.
2. The Box refuses unless: the token is right; no client or recording uses the pedal; memory is not low; the image is an ESP32-P4 application of this project; its version is not older; it fits the slot.
3. It writes the image to the slot that is not running, hashing as it goes. Only then it checks the SHA-256, the image's own checksum (`esp_ota_end`) and the signature. Until all hold, the running slot is untouched.
4. It closes the session on the pedal (as every restart the Box starts itself does), switches the boot slot and restarts.
5. The new version is "on trial". It confirms itself only when it has been healthy: after at least 45 s, three checks in a row (every 5 s) must pass: the web server's own task runs a job queued to it, the web socket upgrade at `/ws` works (the Box opens one to itself with its own token, which does not touch the pedal), and the router is joined if it was joined when the update was taken (a router that is simply off during the update does not count against a good version). If it is still not healthy after 120 s it marks itself bad and the Box goes back to the old version. **If the Box was joined to the router when it took the update and the router goes off right after, a good version is sent back to the old one after 120 s.** That is safe (nothing is lost, the old version runs, the update can be repeated when the router is on), and it is the price of telling a stuck Wi-Fi from an absent router. The other way round, an update sent over the Box's own network while the router is already off, is accepted and confirms, because the old version was not joined either. During the trial the task watchdog also resets the Box when a core hangs (20 s; in normal running it only warns). A crash or power loss before it confirms also returns to the old slot. ToneStrand watches for a minute and says which of the two happened.

## Who may install what

The Box accepts an image only if it is signed with the key whose public half is built into the firmware (`components/tonerelay/ota_pubkey.pem`): ECDSA P-256 over the SHA-256 of the image. Having the token is not enough. This is not hardware secure boot (that burns eFuses for good and is not used). A person with physical access can still flash anything by cable.

Downgrades over Wi-Fi are refused (`older_version`). Going back to an older release is done by cable, with the installer or `espflash`; that always works.

## The signing key: steps for the maintainer

The release key is made on your own PC. Where the private half lives: **in two places**, the file on your PC (with a backup) and the GitHub secret `OTA_SIGNING_KEY`, which is a second copy that the release workflow uses to sign. Nobody can read a secret back from GitHub, but the workflow can use it, so anyone who can change the workflows of this repository can sign with it. Keep the repository's write access small.

In PowerShell (Windows 10 and later have `openssl` via Git for Windows; any `openssl` works), in a folder outside any repository:

```
openssl ecparam -name prime256v1 -genkey -noout -out ota-signing-key.pem
openssl pkey -in ota-signing-key.pem -pubout -out ota_pubkey.pem
Get-Content -Raw ota-signing-key.pem | gh secret set OTA_SIGNING_KEY --repo radioactivetoy/tonestrand-box
```

(In Git Bash or Linux the last line is `gh secret set OTA_SIGNING_KEY --repo radioactivetoy/tonestrand-box < ota-signing-key.pem`. PowerShell has no `<` redirect, which is why it needs `Get-Content`. The secret may end up with Windows line endings; the workflow removes them.)

1. Copy `ota-signing-key.pem` to a backup that is not the PC (a password manager's secure note, or a USB stick kept elsewhere). Do not commit it, mail it or paste it in a chat.
2. Commit `ota_pubkey.pem` (public) as `firmware/esp32-p4/components/tonerelay/ota_pubkey.pem`.
3. Before the long build, the `key-check` job of the release workflow checks that the secret is the private half of that file and stops if it is not, or if the file is the public test key. It never prints the secret. The `sign` job signs the image with it, and `scripts/sign-update.sh` checks the finished signature against the same file. The build job never sees the secret.

**If the key is lost:** nothing breaks on the Boxes, but no new update can be signed for the Boxes that exist. Make a new key, put its public half in the firmware, and release; every Box needs that one release by cable, after which updates over Wi-Fi work again with the new key.

**If the key leaks:** whoever has it can sign an image, but the Box still wants the pairing token and a connection to the Box's network, so the risk is small and local. Do the same as for a lost key (new key, one release by cable), and say so in the release notes. Until a Box has been updated by cable it still trusts the old key.

## Try-out builds

Bench-only broken modes (workflow input `broken`, never for a tag): 1 crash, 2 a core hangs, 3 the web server hangs, 4 Wi-Fi off, 5 the web socket accepts any token (the trial's web socket check must see it and send the Box back).

`firmware/esp32-p4/ota/test-signing-key.pem` is a public throwaway key and `ota/test-pubkey.pem` is its public half. For the bench, run the Release workflow by hand ("Run workflow") with `testkey` set to `true`: it then builds with the test public key instead of the release one and signs with the test private key (optionally also `version`, and `broken` = `1` or `2` for a build that fails on purpose, to try the way back). Such a build trusts a key everyone can read: never put it on a Box that is not on the bench. A tag can never use the test key, and the workflow refuses a tag build whose `ota_pubkey.pem` is the test key. A run without `testkey` uses the release key and needs the secret.

## Open points

- Tested on a Box: see [status](../status.md).
- Only the application is updated. The C6's Wi-Fi firmware (embedded in the app) is not part of this. At start-up the app writes it only when the chip is blank or unreadable (reports 0.0.0), at most twice, and not while the new application is still on trial (see [the C6 co-processor](c6-coprocessor.md)). Raising the pinned `esp_hosted` version does not update a chip that already reports a version: updating an older chip is a separate decision.
