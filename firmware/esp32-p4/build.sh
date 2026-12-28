#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
# shellcheck disable=SC1091
. /home/admin/esp/esp-idf-v5.5.3/export.sh
cd "$ROOT/esp32-p4"
# Stable toolchain (rust-toolchain.toml); build-std needs this on it.
export RUSTC_BOOTSTRAP=1
exec cargo build --release "$@"
