#!/usr/bin/env bash
# Prints the text of a release page: the CHANGELOG.md section of the version (a version with a dash, like 1.5.0-rc1, uses the section of 1.5.0),
# then a line on where to install it and what is tested. Used by the Release workflow; run it by hand to see the text: scripts/release-notes.sh 1.5.0
set -euo pipefail
cd "$(dirname "$0")/.."
VER="${1:?usage: release-notes.sh VERSION}"
CORE="${VER%%-*}"
SECTION="$(awk -v v="$CORE" '
  /^## / { if (found) exit; if (index($0, "## " v " ") == 1 || $0 == "## " v) { found = 1; next } }
  found { print }
' CHANGELOG.md  | sed '/./,$!d')"
if [[ -n "$SECTION" ]]; then
  printf '%s\n\n' "$SECTION"
else
  echo "(CHANGELOG.md has no section for $CORE.)"
  echo
fi
echo "Built by GitHub Actions from this tag. Install: https://radioactivetoy.github.io/tonestrand-box/ or flash hxbridge-p4 with espflash (see docs/flashing.md). All changes: CHANGELOG.md. What is tested: docs/status.md."
