# Update signing keys

`test-signing-key.pem` is a **throwaway test key, deliberately public**, and `test-pubkey.pem` is its public half. A manual run of the Release workflow with `testkey` = `true` builds with the public test key and signs with this one, so the whole update path can be tried on the bench. A Box running such a build trusts a key everyone can read: **never put a test build on a Box that is not on the bench**. The workflow refuses to build a tag with it.

The real key's public half is `components/tonerelay/ota_pubkey.pem`. Its private half is never in this repository: see `docs/dev/ota.md`.
