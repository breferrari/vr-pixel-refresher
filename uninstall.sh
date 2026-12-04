#!/bin/bash
# Remove VR Pixel Refresher: the Steam library entry and the install folder. Nothing else was ever changed.
set -euo pipefail
DEST="$(cd "$(dirname "$(readlink -f "$0")")" && pwd)"
[ -x "$DEST/vr-pixel-refresher" ] || { echo "$DEST is not a vr-pixel-refresher install."; exit 1; }
python3 -I "$DEST/scripts/steam-setup.py" remove || echo "Steam was not reachable. Remove the library entry by hand."
rm -rf "$DEST"
echo "Removed $DEST"
