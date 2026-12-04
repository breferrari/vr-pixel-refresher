#!/bin/bash
# Build the release archive that install.sh downloads.
#
#   scripts/make-release.sh
#
# Builds from the committed state (git archive HEAD) on an aarch64 SteamOS machine, such as the Frame itself.
# Writes dist/vr-pixel-refresher-v<version>-steamos-arm64.tar.gz and its .sha256.
# Then: tag v<version> and upload both files to that release.
set -euo pipefail

ROOT="$(cd "$(dirname "$(readlink -f "$0")")/.." && pwd)"
cd "$ROOT"
[ "$(uname -m)" = aarch64 ] || { echo "Build this on an aarch64 machine."; exit 1; }
VERSION="$(sed -n 's/^project(vr-pixel-refresher VERSION \([0-9.]*\).*/\1/p' CMakeLists.txt)"
NAME="vr-pixel-refresher-v$VERSION-steamos-arm64"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
SRC="$WORK/src"
STAGE="$WORK/vr-pixel-refresher"
mkdir -p "$SRC" "$STAGE/scripts" dist

git archive HEAD | tar -x -C "$SRC"
# Reuse the OpenXR SDK download of the normal build folder when there is one.
[ -d build/_deps/openxr-src ] && FETCH=(-DFETCHCONTENT_SOURCE_DIR_OPENXR="$ROOT/build/_deps/openxr-src") || FETCH=()
cmake -S "$SRC" -B "$WORK/build" -G Ninja -DCMAKE_BUILD_TYPE=Release "${FETCH[@]}" >/dev/null
cmake --build "$WORK/build" >/dev/null

cp "$WORK/build/bin/vr-pixel-refresher" "$STAGE/"
cp "$WORK/build/bin/libopenxr_loader.so.1" "$STAGE/"       # follows the symlink: one real file
strip "$STAGE/vr-pixel-refresher" "$STAGE/libopenxr_loader.so.1"
cp "$SRC/launch.sh" "$SRC/uninstall.sh" "$SRC/LICENSE" "$SRC/README.md" "$STAGE/"
cp "$SRC/scripts/steamcef.py" "$SRC/scripts/steam-setup.py" "$STAGE/scripts/"
cp -r "$SRC/art" "$STAGE/art"
cp "$WORK/build/_deps/openxr-src/LICENSE" "$STAGE/LICENSE.openxr-loader" 2>/dev/null ||
  cp "$ROOT/build/_deps/openxr-src/LICENSE" "$STAGE/LICENSE.openxr-loader"
chmod +x "$STAGE/launch.sh" "$STAGE/uninstall.sh" "$STAGE/vr-pixel-refresher"

# Same bytes for the same commit: fixed order, owner and time.
tar --sort=name --owner=0 --group=0 --numeric-owner --mtime="$(git log -1 --format=%cI)" \
    -C "$WORK" -cf - vr-pixel-refresher | gzip -n > "dist/$NAME.tar.gz"
(cd dist && sha256sum "$NAME.tar.gz" > "$NAME.tar.gz.sha256")
echo "dist/$NAME.tar.gz  ($(stat -c %s "dist/$NAME.tar.gz") bytes)"
cat "dist/$NAME.tar.gz.sha256"
