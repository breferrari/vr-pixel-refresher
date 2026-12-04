#!/bin/bash
# Install or update VR Pixel Refresher on a Steam Frame (run in Desktop Mode, in Konsole):
#
#   curl -fsSL https://raw.githubusercontent.com/breferrari/vr-pixel-refresher/main/install.sh | bash
#
# Downloads the latest release, unpacks it into ~/.local/share/vr-pixel-refresher (nothing system-wide, no sudo)
# and adds "VR Pixel Refresher" to the Steam library. Nothing is restarted.
#   VPR_HOME=/path      install somewhere else
#   VPR_ARCHIVE=/path   install from a local release archive instead of downloading (for development)
set -euo pipefail

REPO="breferrari/vr-pixel-refresher"
DEST="${VPR_HOME:-$HOME/.local/share/vr-pixel-refresher}"

[ "$(uname -m)" = aarch64 ] || { echo "The release is built for the Steam Frame (ARM64). On other machines, build from source: see the README."; exit 1; }
for tool in curl tar python3 sha256sum; do
  command -v "$tool" >/dev/null || { echo "Missing program: $tool."; exit 1; }
done

WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

if [ -n "${VPR_ARCHIVE:-}" ]; then
  cp "$VPR_ARCHIVE" "$WORK/release.tar.gz"
else
  echo "== looking up the latest release"
  # The "latest" address redirects to the release's tag, which gives the version without needing the GitHub API.
  TAG="$(curl -fsSLI -o /dev/null -w '%{url_effective}' "https://github.com/$REPO/releases/latest" | sed 's|.*/tag/||')"
  case "$TAG" in v[0-9]*) ;; *) echo "Could not find a release of $REPO."; exit 1;; esac
  NAME="vr-pixel-refresher-$TAG-steamos-arm64.tar.gz"
  echo "== downloading $NAME"
  curl -fsSL -o "$WORK/release.tar.gz" "https://github.com/$REPO/releases/download/$TAG/$NAME"
  curl -fsSL -o "$WORK/release.sha256" "https://github.com/$REPO/releases/download/$TAG/$NAME.sha256"
  echo "$(cut -d' ' -f1 "$WORK/release.sha256")  $WORK/release.tar.gz" | sha256sum -c --quiet - ||
    { echo "The download does not match its checksum. Nothing was installed."; exit 1; }
fi

echo "== installing to $DEST"
tar -xzf "$WORK/release.tar.gz" -C "$WORK"
[ -x "$WORK/vr-pixel-refresher/vr-pixel-refresher" ] || { echo "The archive is not a vr-pixel-refresher release."; exit 1; }
mkdir -p "$DEST"
# Replace files instead of writing into them, so updating works while the app is running.
cp -a --remove-destination "$WORK/vr-pixel-refresher/." "$DEST/"

echo "== adding to Steam"
python3 -I "$DEST/scripts/steam-setup.py" add "$DEST" ||
  echo "The Steam step did not finish (see the message above). If \"VR Pixel Refresher\" is not in the library,
add it by hand: Steam > Add a Non-Steam Game > $DEST/launch.sh"

echo
echo "Done: $("$DEST/vr-pixel-refresher" --version). Open \"VR Pixel Refresher\" from the Steam library, in the headset."
echo "Uninstall: bash $DEST/uninstall.sh"
