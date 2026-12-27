#!/usr/bin/env bash
# Builds the ToneStrand Box firmware: ToneRelay's ESP32-P4 firmware with this repository's profile (names, setup page, defaults).
#
#   scripts/build.sh            debug build (what the bench uses)
#   scripts/build.sh --release  release build
#
# Needs ESP-IDF's environment (source its export.sh, so IDF_PATH is set), a rustup toolchain for esp-idf-sys, and ToneRelay's source in
# firmware/ (ToneRelay's source, imported into this repository) or wherever TONERELAY_DIR points.
set -euo pipefail

HERE="$(cd "$(dirname "$0")/.." && pwd)"
TONERELAY_DIR="${TONERELAY_DIR:-$HERE/firmware}"
if [[ ! -d "$TONERELAY_DIR/esp32-p4" ]]; then
  echo "ToneRelay's source is not at $TONERELAY_DIR (or set TONERELAY_DIR)." >&2; exit 1
fi
if [[ -z "${IDF_PATH:-}" ]]; then
  echo "IDF_PATH is not set: source ESP-IDF's export.sh first." >&2; exit 1
fi

export TONERELAY_PROFILE_DIR="$HERE/profile"
# The toolchain is a stable release (firmware/esp32-p4/rust-toolchain.toml); building std for the ESP32-P4 target (build-std)
# is a nightly-only cargo feature, which this unlocks on the stable compiler.
export RUSTC_BOOTSTRAP=1
# Bluetooth MIDI (ToneRelay's sdkconfig.midi.defaults): the box also shows up as a Bluetooth MIDI device. The link has to be encrypted.
# Recording the pedal's USB audio for the app (sdkconfig.audio.defaults): /api/audio/*, see firmware/docs/audio-capture-protocol.md.
export ESP_IDF_SDKCONFIG_DEFAULTS="${ESP_IDF_SDKCONFIG_DEFAULTS:-sdkconfig.defaults;sdkconfig.midi.defaults;sdkconfig.audio.defaults}"
cd "$TONERELAY_DIR/esp32-p4"
# The version the Box reports and compares for updates over Wi-Fi: BOX_VERSION (the release workflow sets it), else 0.0.0-dev.
printf 'CONFIG_APP_PROJECT_VER_FROM_CONFIG=y\nCONFIG_APP_PROJECT_VER="%s"\n' "${BOX_VERSION:-0.0.0-dev}" > sdkconfig.version.defaults
# Bench only: BOX_OTA_BROKEN=1 (see below) builds a version that fails 8 s after it starts, to try the way back after an update.
# 1 = abort, 2 = one core hangs, 3 = the web server's task hangs, 4 = Wi-Fi switched off. Any other value stops the build (a mode that is silently ignored once gave a build that was not broken).
if [[ -n "${BOX_OTA_BROKEN:-}" ]]; then
  [[ "$BOX_OTA_BROKEN" =~ ^[1-5]$ ]] || { echo "BOX_OTA_BROKEN must be 1, 2, 3, 4 or 5 (got '$BOX_OTA_BROKEN')" >&2; exit 1; }
  printf 'CONFIG_TONERELAY_OTA_BROKEN_TEST=%s\n' "$BOX_OTA_BROKEN" >> sdkconfig.version.defaults
  echo "OTA broken test mode $BOX_OTA_BROKEN is on in this build"
fi
export ESP_IDF_SDKCONFIG_DEFAULTS="$ESP_IDF_SDKCONFIG_DEFAULTS;sdkconfig.version.defaults"
# The profile is read when the C component is configured; touching this file makes cargo rebuild it, so switching profile takes effect.
touch sdkconfig.defaults
cargo build "$@"

# The onboard C6 runs ESP-Hosted slave firmware that the P4 embeds and updates over the air. Without network_adapter.bin the
# update is skipped and a board with the factory C6 firmware has no Wi-Fi scan. It is built from the ESP-Hosted sources the first
# build downloads, so build once, make it, and build again.
SLAVE="$TONERELAY_DIR/esp32-p4/components/tonerelay/slave_fw/network_adapter.bin"
if [[ ! -f "$SLAVE" ]]; then
  echo "No C6 image yet: building it (needs ESP-IDF for esp32c6), then building the box again."
  "$TONERELAY_DIR/esp32-p4/build-c6-slave.sh"
  touch sdkconfig.defaults
  cargo build "$@"
fi

KIND=debug
for a in "$@"; do [[ "$a" == "--release" ]] && KIND=release; done
echo "built: $TONERELAY_DIR/esp32-p4/target/riscv32imafc-esp-espidf/$KIND/hxbridge-p4 (profile: $TONERELAY_PROFILE_DIR)"
