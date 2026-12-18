#!/bin/sh
# Assemble the Windows package into build-win/package/ from the
# cross-build outputs and the source copies in packaging/package/.
# Run from the repo root (or anywhere; paths are root-relative)
# after the the MinGW-w64 build build.
# Never bundles game files: game/ gets only the placeholder.
# Stage 39 hardening: every input is checked before anything is
# touched, the old package folder is removed first (stale files
# -- including any game files a previous run or a manual copy
# left in build-win/package/game -- cannot leak into a new
# package), and the result is verified to hold exactly the
# expected files with only the placeholder in game/.
set -eu
cd "$(dirname "$0")/.."
PKG=build-win/package
for f in build-win/src/engine/main/drakkhen.exe \
         build-win/src/creator/creator.exe \
         build-win/harness.exe \
         build-win/sdl2/SDL2-2.30.0/x86_64-w64-mingw32/bin/SDL2.dll \
         build-win/sdl2/SDL2-2.30.0/COPYING.txt \
         third_party/opl/LICENSE \
         "packaging/package/Play Drakkhen.bat" \
         "packaging/package/Character Creator.bat" \
         "packaging/package/Harness.bat" \
         packaging/package/README.txt \
         packaging/package/game/PLACE_YOUR_GAME_FILES_HERE.txt; do
    if [ ! -f "$f" ]; then
        echo "package-windows: missing input: $f" >&2
        echo "Build first (the MinGW-w64 build); nothing packaged." >&2
        exit 1
    fi
done
rm -rf "$PKG"
mkdir -p "$PKG/game" "$PKG/licenses"
cp build-win/src/engine/main/drakkhen.exe "$PKG/"
cp build-win/src/creator/creator.exe "$PKG/"
cp build-win/harness.exe "$PKG/"
cp build-win/sdl2/SDL2-2.30.0/x86_64-w64-mingw32/bin/SDL2.dll "$PKG/"
cp build-win/sdl2/SDL2-2.30.0/COPYING.txt \
   "$PKG/licenses/SDL2-LICENSE-zlib.txt"
cp third_party/opl/LICENSE \
   "$PKG/licenses/Nuked-OPL3-LICENSE-LGPL-2.1.txt"
cp "packaging/package/Play Drakkhen.bat" "packaging/package/Character Creator.bat" \
   "packaging/package/Harness.bat" packaging/package/README.txt "$PKG/"
cp packaging/package/game/PLACE_YOUR_GAME_FILES_HERE.txt "$PKG/game/"
# Verify: exactly 11 files, and game/ holds only the placeholder.
count=$(find "$PKG" -type f | wc -l)
if [ "$count" -ne 11 ]; then
    echo "package-windows: expected 11 files, found $count" >&2
    find "$PKG" -type f >&2
    exit 1
fi
game_count=$(find "$PKG/game" -type f | wc -l)
if [ "$game_count" -ne 1 ] || [ ! -f "$PKG/game/PLACE_YOUR_GAME_FILES_HERE.txt" ]; then
    echo "package-windows: game/ must hold only the placeholder" >&2
    exit 1
fi
echo "Packaged into $PKG:"
ls -l "$PKG" "$PKG/game" "$PKG/licenses"
