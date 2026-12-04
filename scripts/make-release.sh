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
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
SRC="$WORK/src"
STAGE="$WORK/vr-pixel-refresher"
mkdir -p "$SRC" "$STAGE/scripts" dist

git archive HEAD | tar -x -C "$SRC"
# Reuse the OpenXR SDK download of the normal build folder when there is one.
OPENXR_SRC="$WORK/build/_deps/openxr-src"
FETCH=()
if [ -d build/_deps/openxr-src ]; then
  OPENXR_SRC="$ROOT/build/_deps/openxr-src"
  FETCH=(-DFETCHCONTENT_SOURCE_DIR_OPENXR="$OPENXR_SRC")
fi
cmake -S "$SRC" -B "$WORK/build" -G Ninja -DCMAKE_BUILD_TYPE=Release "${FETCH[@]}" >/dev/null
cmake --build "$WORK/build" >/dev/null

# The version comes from the program that was just built, so the archive name can't disagree with it.
VERSION="$("$WORK/build/bin/vr-pixel-refresher" --version)"
case "$VERSION" in [0-9]*.[0-9]*.[0-9]*) ;; *) echo "The build reports no usable version: '$VERSION'"; exit 1;; esac
NAME="vr-pixel-refresher-v$VERSION-steamos-arm64"

cp "$WORK/build/bin/vr-pixel-refresher" "$STAGE/"
cp "$WORK/build/bin/libopenxr_loader.so.1" "$STAGE/"       # follows the symlink: one real file
strip "$STAGE/vr-pixel-refresher" "$STAGE/libopenxr_loader.so.1"
# The program must look for the loader next to itself and nowhere else (no build folder left in it).
RUNPATH="$(readelf -d "$STAGE/vr-pixel-refresher" | sed -n 's/.*(RUNPATH).*\[\(.*\)\]/\1/p')"
[ "$RUNPATH" = '$ORIGIN' ] || { echo "Unexpected library search path in the binary: '$RUNPATH'"; exit 1; }
cp "$SRC/launch.sh" "$SRC/uninstall.sh" "$SRC/LICENSE" "$SRC/README.md" "$STAGE/"
cp "$SRC/scripts/steamcef.py" "$SRC/scripts/steam-setup.py" "$STAGE/scripts/"
cp -r "$SRC/art" "$STAGE/art"
cp "$OPENXR_SRC/LICENSE" "$STAGE/LICENSE.openxr-loader"
chmod +x "$STAGE/launch.sh" "$STAGE/uninstall.sh" "$STAGE/vr-pixel-refresher"

# Same bytes for the same commit: fixed order, owner and time.
tar --sort=name --owner=0 --group=0 --numeric-owner --mtime="$(git log -1 --format=%cI)" \
    -C "$WORK" -cf - vr-pixel-refresher | gzip -n > "dist/$NAME.tar.gz"
(cd dist && sha256sum "$NAME.tar.gz" > "$NAME.tar.gz.sha256")
echo "dist/$NAME.tar.gz  ($(stat -c %s "dist/$NAME.tar.gz") bytes)"
cat "dist/$NAME.tar.gz.sha256"
