#!/bin/bash
# Remove VR Pixel Refresher: the Steam library entry and the files the release installed.
# Anything else in the folder is left alone, and the folder is removed only when it ends up empty.
set -euo pipefail
DEST="$(cd "$(dirname "$(readlink -f "$0")")" && pwd)"
[ -x "$DEST/vr-pixel-refresher" ] || { echo "$DEST is not a vr-pixel-refresher install."; exit 1; }
python3 -I "$DEST/scripts/steam-setup.py" remove ||
  echo "The Steam library entry was not removed (see the message above). Remove it by hand in Steam."
cd "$DEST"
rm -f vr-pixel-refresher libopenxr_loader.so.1 launch.sh last-run.log LICENSE LICENSE.openxr-loader README.md
rm -f art/cover.png art/wide.png art/hero.png art/logo.png art/icon.png scripts/steamcef.py scripts/steam-setup.py
rm -rf scripts/__pycache__
rm -f uninstall.sh
rmdir art scripts 2>/dev/null || true
cd /
if rmdir "$DEST" 2>/dev/null; then echo "Removed $DEST"; else echo "Removed the app. $DEST still holds other files and was kept."; fi
