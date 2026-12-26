# Update signing keys

`test-signing-key.pem` is a **throwaway test key, deliberately public**. Builds made for the bench (CI runs of this branch) embed its public half
(`components/tonerelay/ota_pubkey.pem`) and are signed with it, so the whole update path can be tried without the release key. A Box running such a
build accepts updates signed with this public key: **never put a test build on a Box that is not on the bench**. The release workflow refuses to
publish while `ota_pubkey.pem` is this key.

The release key is made on the maintainer's PC and its private half goes straight into the GitHub secret `OTA_SIGNING_KEY`: see `docs/dev/ota.md`.
