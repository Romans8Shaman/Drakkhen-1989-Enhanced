#!/bin/sh
# Assemble the Windows package into build-win/package/ from the
# cross-build outputs and the source copies in packaging/package/.
# Run from the repo root (or anywhere; paths are root-relative)
# after the docs/WINDOWS_BUILD.md section 1 build.
# Never bundles game files: game/ gets only the placeholder.
# Hardening: every input is checked before anything is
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
        echo "Build first (docs/WINDOWS_BUILD.md section 1); nothing packaged." >&2
        exit 1
    fi
done
# Reject symlinked or empty inputs: a symlinked placeholder
# copied its target's bytes into game/ (the package then held
# a game file under the placeholder name), and zero-byte
# executables/DLL/licenses packaged as a valid 11-file set.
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
    if [ -L "$f" ]; then
        echo "package-windows: input is a symlink: $f" >&2
        exit 1
    fi
    if [ ! -s "$f" ]; then
        echo "package-windows: input is empty: $f" >&2
        exit 1
    fi
done
# Executables and the DLL must at least be PE images.
for f in build-win/src/engine/main/drakkhen.exe \
         build-win/src/creator/creator.exe \
         build-win/harness.exe \
         build-win/sdl2/SDL2-2.30.0/x86_64-w64-mingw32/bin/SDL2.dll; do
    if [ "$(head -c 2 "$f")" != "MZ" ]; then
        echo "package-windows: input is not a PE image: $f" >&2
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
link_count=$(find "$PKG" -type l | wc -l)
if [ "$link_count" -ne 0 ]; then
    echo "package-windows: package contains symlinks" >&2
    exit 1
fi
game_count=$(find "$PKG/game" -type f | wc -l)
if [ "$game_count" -ne 1 ] || [ ! -f "$PKG/game/PLACE_YOUR_GAME_FILES_HERE.txt" ]; then
    echo "package-windows: game/ must hold only the placeholder" >&2
    exit 1
fi
echo "Packaged into $PKG:"
ls -l "$PKG" "$PKG/game" "$PKG/licenses"
