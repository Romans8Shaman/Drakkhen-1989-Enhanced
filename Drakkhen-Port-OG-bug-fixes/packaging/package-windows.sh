#!/bin/sh
# Assemble the Windows package into build-win/package/ from the
# cross-build outputs and the source copies in packaging/package/.
# Run from the repo root (or anywhere; paths are root-relative)
# after the Windows cross-build (see the top-level README).
# Never bundles game files: game/ gets only the placeholder.
# Hardening: every input is checked (existence, symlink, empty,
# PE structure incl. DLL/exe kind, console subsystem
# and section bounds, expected launcher/license/placeholder
# content)
# before anything is touched; the package is assembled and
# verified in a staging folder and only then swapped into place,
# so a failed run cannot leave a half-written package and stale
# files -- including any game files a previous run or a manual
# copy left in build-win/package/game -- cannot leak into a new
# package.  The result is verified to hold exactly the expected
# files with only the placeholder in game/.
set -eu
# Resolve this script's real location first: invoked through a
# symlink or found on PATH, dirname "$0" pointed at the link's
# folder (or the caller's folder) and the script then looked for
# build-win/ in the wrong tree.
_script=$0
case $_script in
  */*) ;;
  *) _found=$(command -v "$_script" || true)
     if [ -n "$_found" ]; then _script=$_found; fi ;;
esac
_hops=0
while [ -L "$_script" ]; do
  _hops=$((_hops + 1))
  if [ "$_hops" -gt 40 ]; then
    echo "package-windows: too many symlinks resolving $_script" >&2
    exit 1
  fi
  _dir=$(dirname "$_script")
  _target=$(readlink "$_script")
  case $_target in
    /*) _script=$_target ;;
    *) _script=$_dir/$_target ;;
  esac
done
cd "$(dirname "$_script")/.."
PKG=build-win/package
# Interrupt/kill safety for the swap at the end: whatever
# point a run stops at, the previous package is put back if
# the new one is not in place, and staging/lock are removed.
# (The old trap only removed staging and then let the script
# carry on; a kill between the two swap moves left no
# package at all, only a hidden .package-old.<pid> folder.)
STAGING=
OLD_PKG=
LOCK=
cleanup() {
    if [ -n "$OLD_PKG" ] && [ ! -e "$PKG" ] && [ ! -L "$PKG" ] \
       && [ -d "$OLD_PKG" ] && [ ! -L "$OLD_PKG" ]; then
        mv "$OLD_PKG" "$PKG" 2>/dev/null || true
    elif [ -n "$OLD_PKG" ] && [ -e "$PKG" ]; then
        rm -rf "$OLD_PKG"
    fi
    if [ -n "$STAGING" ]; then
        rm -rf "$STAGING"
    fi
    if [ -n "$LOCK" ]; then
        rm -rf "$LOCK"
    fi
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
SRC=packaging/package
set -- build-win/src/engine/main/drakkhen.exe \
       build-win/src/creator/creator.exe \
       build-win/harness.exe \
       build-win/sdl2/SDL2-2.30.0/x86_64-w64-mingw32/bin/SDL2.dll \
       build-win/sdl2/SDL2-2.30.0/COPYING.txt \
       third_party/opl/LICENSE \
       "$SRC/Play Drakkhen.bat" \
       "$SRC/Character Creator.bat" \
       "$SRC/Harness.bat" \
       "$SRC/README.txt" \
       "$SRC/game/PLACE_YOUR_GAME_FILES_HERE.txt"
for f in "$@"; do
    if [ ! -f "$f" ]; then
        echo "package-windows: missing input: $f" >&2
        echo "Build first (see the top-level README); nothing packaged." >&2
        exit 1
    fi
    # Reject symlinked or empty inputs: a symlinked placeholder
    # copied its target's bytes into game/ (the package then held
    # a game file under the placeholder name), and zero-byte
    # executables/DLL/licenses packaged as a valid 11-file set.
    if [ -L "$f" ]; then
        echo "package-windows: input is a symlink: $f" >&2
        exit 1
    fi
    if [ ! -s "$f" ]; then
        echo "package-windows: input is empty: $f" >&2
        exit 1
    fi
done
# The source game/ folder must hold only the placeholder; extra
# files there (game files copied into the repo tree by mistake)
# were silently ignored, leaving them sitting in the tree.
# Count every entry, not only regular files: a symlinked
# extra file in the source game/ folder was not counted and
# was silently left sitting in the tree.
src_game_count=$(find "$SRC/game" -mindepth 1 -exec printf 'x%.0s' {} + | wc -c)
src_game_count=$(printf %s "$src_game_count" | tr -d ' ')
if [ "$src_game_count" -ne 1 ]; then
    echo "package-windows: $SRC/game must hold only the placeholder" >&2
    find "$SRC/game" -type f >&2
    exit 1
fi
# Content checks: non-empty was not enough -- arbitrary bytes
# packaged as the placeholder (a game file under that name), as
# a launcher, or as a license.  The placeholder must match its
# known text exactly (line endings aside); launchers must name
# the executable they run; licenses must be the expected texts.
_placeholder=$(tr -d '\r' < "$SRC/game/PLACE_YOUR_GAME_FILES_HERE.txt")
_expected='Place your own Drakkhen game files in this folder.
The port bundles no game files; it reads your original files at runtime.'
if [ "$_placeholder" != "$_expected" ]; then
    echo "package-windows: placeholder content changed: $SRC/game/PLACE_YOUR_GAME_FILES_HERE.txt" >&2
    exit 1
fi
check_contains() {
    if ! grep -q "$2" "$1"; then
        echo "package-windows: $1 does not contain '$2'" >&2
        exit 1
    fi
}
# Launchers must be exactly the expected script (line
# endings aside).  Containing the expected command line was
# not enough: an extra command before or after it -- the one
# file in the package a user double-clicks -- packaged and
# would have run (proven).  Same exact-match rule as the
# placeholder above.
check_bat_exact() {
    _bat=$(tr -d '\r' < "$1")
    if [ "$_bat" != "$2" ]; then
        echo "package-windows: launcher content changed: $1" >&2
        exit 1
    fi
}
check_bat_exact "$SRC/Play Drakkhen.bat" '@echo off
REM Play Drakkhen -- double-click this file.
REM Runs the ported game using the original game files in the game\ folder.
"%~dp0drakkhen.exe" --game-dir "%~dp0game"
set RC=%ERRORLEVEL%
if not "%RC%"=="0" echo Exited with an error -- see the message above.
pause
exit /b %RC%'
check_bat_exact "$SRC/Character Creator.bat" '@echo off
REM Character Creator -- double-click this file.
REM Creates a new starting party and saves it into the game\ folder.
"%~dp0creator.exe" --game-dir "%~dp0game" --out-dir "%~dp0game"
set RC=%ERRORLEVEL%
if not "%RC%"=="0" echo Exited with an error -- see the message above.
pause
exit /b %RC%'
check_bat_exact "$SRC/Harness.bat" '@echo off
REM Harness -- self-test: decodes game\DRAKM.CC1 and shows a test pattern.
REM Exit code 0 means the files decoded correctly.
"%~dp0harness.exe" "%~dp0game\DRAKM.CC1"
set RC=%ERRORLEVEL%
if not "%RC%"=="0" echo Harness FAILED -- check the game\ folder contents.
pause
exit /b %RC%'
check_contains "$SRC/README.txt" 'Drakkhen port for Windows'
check_contains build-win/sdl2/SDL2-2.30.0/COPYING.txt \
    'Simple DirectMedia Layer'
check_contains third_party/opl/LICENSE \
    'GNU LESSER GENERAL PUBLIC LICENSE'
# Executables and the DLL must be real PE32+ x86-64 images, not
# merely start with "MZ": a 2-byte "MZ" file, a truncated build
# output, or a 32-bit/ARM build all packaged as valid before.
# Checks: MZ magic, e_lfanew within the file, PE signature,
# machine 0x8664 (x86-64), optional-header magic 0x20b (PE32+),
# DLL characteristic matching the slot, console subsystem for
# executables, and section table/raw data inside the file.
check_pe() {
    _f=$1
    _want_dll=$2
    _size=$(wc -c < "$_f" | tr -d ' ')
    if [ "$_size" -lt 64 ]; then
        echo "package-windows: input is not a PE image: $_f" >&2
        exit 1
    fi
    set -- $(od -An -tu1 -N 2 "$_f")
    if [ "$1" -ne 77 ] || [ "$2" -ne 90 ]; then
        echo "package-windows: input is not a PE image: $_f" >&2
        exit 1
    fi
    set -- $(od -An -tu1 -j 60 -N 4 "$_f")
    _off=$(($1 + $2 * 256 + $3 * 65536 + $4 * 16777216))
    if [ "$_off" -lt 64 ] || [ $((_off + 26)) -gt "$_size" ]; then
        echo "package-windows: input is not a PE image: $_f" >&2
        exit 1
    fi
    set -- $(od -An -tu1 -j "$_off" -N 4 "$_f")
    if [ "$1" -ne 80 ] || [ "$2" -ne 69 ] || [ "$3" -ne 0 ] \
       || [ "$4" -ne 0 ]; then
        echo "package-windows: input is not a PE image: $_f" >&2
        exit 1
    fi
    set -- $(od -An -tu1 -j $((_off + 4)) -N 2 "$_f")
    if [ $(($1 + $2 * 256)) -ne 34404 ]; then
        echo "package-windows: input is not x86-64 PE: $_f" >&2
        exit 1
    fi
    set -- $(od -An -tu1 -j $((_off + 24)) -N 2 "$_f")
    if [ $(($1 + $2 * 256)) -ne 523 ]; then
        echo "package-windows: input is not PE32+: $_f" >&2
        exit 1
    fi
    # A DLL in an .exe slot (or the reverse) is still a valid
    # PE32+ x86-64 image; the COFF characteristics DLL bit
    # (0x2000) tells them apart.  Executables must also be
    # console subsystem (3): a GUI-subsystem build hides the
    # usage/missing-file messages the launchers rely on.
    set -- $(od -An -tu1 -j $((_off + 22)) -N 2 "$_f")
    _chars=$(($1 + $2 * 256))
    if [ "$_want_dll" -eq 1 ]; then
        if [ $((_chars & 8192)) -eq 0 ]; then
            echo "package-windows: input is not a DLL: $_f" >&2
            exit 1
        fi
    elif [ $((_chars & 8192)) -ne 0 ]; then
        echo "package-windows: input is a DLL, not an exe: $_f" >&2
        exit 1
    fi
    set -- $(od -An -tu1 -j $((_off + 20)) -N 2 "$_f")
    _opt_size=$(($1 + $2 * 256))
    if [ "$_opt_size" -lt 112 ] \
       || [ $((_off + 24 + _opt_size)) -gt "$_size" ]; then
        echo "package-windows: truncated optional header: $_f" >&2
        exit 1
    fi
    if [ "$_want_dll" -eq 0 ]; then
        set -- $(od -An -tu1 -j $((_off + 24 + 68)) -N 2 "$_f")
        if [ $(($1 + $2 * 256)) -ne 3 ]; then
            echo "package-windows: exe is not console subsystem: $_f" >&2
            exit 1
        fi
    fi
    # Section table and raw section data must lie inside the
    # file, with at least one section carrying data: a
    # header-only file (or a truncated build output) passed
    # the magic/machine checks above.
    set -- $(od -An -tu1 -j $((_off + 6)) -N 2 "$_f")
    _nsec=$(($1 + $2 * 256))
    _sec_off=$((_off + 24 + _opt_size))
    if [ "$_nsec" -lt 1 ] || [ "$_nsec" -gt 96 ] \
       || [ $((_sec_off + _nsec * 40)) -gt "$_size" ]; then
        echo "package-windows: bad section table: $_f" >&2
        exit 1
    fi
    _have_data=0
    _max_end=0
    _i=0
    while [ "$_i" -lt "$_nsec" ]; do
        _sh=$((_sec_off + _i * 40))
        set -- $(od -An -tu1 -j $((_sh + 16)) -N 4 "$_f")
        _raw_size=$(($1 + $2 * 256 + $3 * 65536 + $4 * 16777216))
        set -- $(od -An -tu1 -j $((_sh + 20)) -N 4 "$_f")
        _raw_ptr=$(($1 + $2 * 256 + $3 * 65536 + $4 * 16777216))
        if [ "$_raw_size" -gt 0 ]; then
            _have_data=1
            if [ "$_raw_ptr" -lt $((_sec_off + _nsec * 40)) ] \
               || [ $((_raw_ptr + _raw_size)) -gt "$_size" ]; then
                echo "package-windows: section data outside file: $_f" >&2
                exit 1
            fi
            if [ $((_raw_ptr + _raw_size)) -gt "$_max_end" ]; then
                _max_end=$((_raw_ptr + _raw_size))
            fi
        fi
        _i=$((_i + 1))
    done
    if [ "$_have_data" -ne 1 ]; then
        echo "package-windows: PE image has no section data: $_f" >&2
        exit 1
    fi
    # No trailing overlay: bytes past the last section are not
    # part of the image the linker produced, and appended data
    # (a game file, a build path) packaged invisibly inside an
    # .exe/.dll before (proven).  The one legitimate overlay,
    # an Authenticode certificate table (data directory 4,
    # whose address is a file offset), must account for the
    # trailing bytes exactly.
    if [ "$_size" -gt "$_max_end" ]; then
        # MinGW also appends the COFF symbol table and string
        # table after the sections; allow them only when they
        # start exactly at the section end and account for
        # every trailing byte.
        set -- $(od -An -tu1 -j $((_off + 12)) -N 4 "$_f")
        _sym_off=$(($1 + $2 * 256 + $3 * 65536 + $4 * 16777216))
        set -- $(od -An -tu1 -j $((_off + 16)) -N 4 "$_f")
        _sym_count=$(($1 + $2 * 256 + $3 * 65536 + $4 * 16777216))
        if [ "$_sym_off" -eq "$_max_end" ] && [ "$_sym_count" -gt 0 ]; then
            _str_off=$((_sym_off + _sym_count * 18))
            if [ $((_str_off + 4)) -le "$_size" ]; then
                set -- $(od -An -tu1 -j "$_str_off" -N 4 "$_f")
                _str_size=$(($1 + $2 * 256 + $3 * 65536 + $4 * 16777216))
                if [ "$_str_size" -ge 4 ] && \
                   [ $((_str_off + _str_size)) -eq "$_size" ]; then
                    return 0
                fi
            fi
        fi
        _cert_off=0
        _cert_size=0
        if [ "$_opt_size" -ge 152 ]; then
            set -- $(od -An -tu1 -j $((_off + 24 + 144)) -N 4 "$_f")
            _cert_off=$(($1 + $2 * 256 + $3 * 65536 + $4 * 16777216))
            set -- $(od -An -tu1 -j $((_off + 24 + 148)) -N 4 "$_f")
            _cert_size=$(($1 + $2 * 256 + $3 * 65536 + $4 * 16777216))
        fi
        if [ "$_cert_off" -ne "$_max_end" ] || [ "$_cert_size" -lt 1 ] \
           || [ $((_cert_off + _cert_size)) -ne "$_size" ]; then
            echo "package-windows: PE image has trailing overlay data: $_f" >&2
            exit 1
        fi
    fi
}
for f in build-win/src/engine/main/drakkhen.exe \
         build-win/src/creator/creator.exe \
         build-win/harness.exe; do
    check_pe "$f" 0
done
check_pe build-win/sdl2/SDL2-2.30.0/x86_64-w64-mingw32/bin/SDL2.dll 1
# Assemble in staging, verify, then swap.  Count with printf
# (one x per file), not wc -l, so a filename containing a
# newline cannot inflate the count.
# One packaging run at a time: two concurrent runs raced the
# swap and could nest one package inside the other.  The lock
# is a mkdir (atomic); a lock whose pid is dead is stale
# (killed run) and is taken over.
LOCK=build-win/.package-lock
if ! mkdir "$LOCK" 2>/dev/null; then
    _lock_pid=$(cat "$LOCK/pid" 2>/dev/null || true)
    case $_lock_pid in
        ''|*[!0-9]*) _lock_pid= ;;
    esac
    if [ -n "$_lock_pid" ] && kill -0 "$_lock_pid" 2>/dev/null; then
        echo "package-windows: another packaging run is active (pid $_lock_pid)" >&2
        LOCK=
        exit 1
    fi
    rm -rf "$LOCK"
    if ! mkdir "$LOCK" 2>/dev/null; then
        echo "package-windows: cannot take packaging lock" >&2
        LOCK=
        exit 1
    fi
fi
printf %s $$ > "$LOCK/pid"
# Recover from a killed run: a leftover staging folder is
# discarded, and a leftover old package is put back when no
# package is in place (then replaced by this run as usual),
# instead of sitting hidden in build-win/ forever -- it can
# hold game files the user had copied into package/game.
for _stale in build-win/.package-stage.* build-win/.package-old.*; do
    if [ ! -e "$_stale" ] && [ ! -L "$_stale" ]; then
        continue
    fi
    case $_stale in
        *.package-old.*)
            if [ ! -e "$PKG" ] && [ ! -L "$PKG" ] \
               && [ -d "$_stale" ] && [ ! -L "$_stale" ]; then
                mv "$_stale" "$PKG"
                continue
            fi
            ;;
    esac
    rm -rf "$_stale"
done
STAGING=build-win/.package-stage.$$
rm -rf "$STAGING"
mkdir -p "$STAGING/game" "$STAGING/licenses"
cp build-win/src/engine/main/drakkhen.exe "$STAGING/"
cp build-win/src/creator/creator.exe "$STAGING/"
cp build-win/harness.exe "$STAGING/"
cp build-win/sdl2/SDL2-2.30.0/x86_64-w64-mingw32/bin/SDL2.dll "$STAGING/"
cp build-win/sdl2/SDL2-2.30.0/COPYING.txt \
   "$STAGING/licenses/SDL2-LICENSE-zlib.txt"
cp third_party/opl/LICENSE \
   "$STAGING/licenses/Nuked-OPL3-LICENSE-LGPL-2.1.txt"
cp "$SRC/Play Drakkhen.bat" "$SRC/Character Creator.bat" \
   "$SRC/Harness.bat" "$SRC/README.txt" "$STAGING/"
cp "$SRC/game/PLACE_YOUR_GAME_FILES_HERE.txt" "$STAGING/game/"
# Verify: exactly 11 files, no symlinks, game/ holds only the
# placeholder, and every staged file is byte-identical to its
# checked input (a truncated copy cannot slip through).
count=$(find "$STAGING" -type f -exec printf 'x%.0s' {} + | wc -c)
count=$(printf %s "$count" | tr -d ' ')
if [ "$count" -ne 11 ]; then
    echo "package-windows: expected 11 files, found $count" >&2
    find "$STAGING" -type f >&2
    exit 1
fi
link_count=$(find "$STAGING" -type l -exec printf 'x%.0s' {} + | wc -c)
link_count=$(printf %s "$link_count" | tr -d ' ')
if [ "$link_count" -ne 0 ]; then
    echo "package-windows: package contains symlinks" >&2
    exit 1
fi
game_count=$(find "$STAGING/game" -type f -exec printf 'x%.0s' {} + | wc -c)
game_count=$(printf %s "$game_count" | tr -d ' ')
if [ "$game_count" -ne 1 ] || [ ! -f "$STAGING/game/PLACE_YOUR_GAME_FILES_HERE.txt" ]; then
    echo "package-windows: game/ must hold only the placeholder" >&2
    exit 1
fi
check_same() {
    if ! cmp -s "$1" "$2"; then
        echo "package-windows: staged copy differs: $2" >&2
        exit 1
    fi
}
check_same build-win/src/engine/main/drakkhen.exe "$STAGING/drakkhen.exe"
check_same build-win/src/creator/creator.exe "$STAGING/creator.exe"
check_same build-win/harness.exe "$STAGING/harness.exe"
check_same build-win/sdl2/SDL2-2.30.0/x86_64-w64-mingw32/bin/SDL2.dll \
    "$STAGING/SDL2.dll"
check_same build-win/sdl2/SDL2-2.30.0/COPYING.txt \
    "$STAGING/licenses/SDL2-LICENSE-zlib.txt"
check_same third_party/opl/LICENSE \
    "$STAGING/licenses/Nuked-OPL3-LICENSE-LGPL-2.1.txt"
check_same "$SRC/Play Drakkhen.bat" "$STAGING/Play Drakkhen.bat"
check_same "$SRC/Character Creator.bat" "$STAGING/Character Creator.bat"
check_same "$SRC/Harness.bat" "$STAGING/Harness.bat"
check_same "$SRC/README.txt" "$STAGING/README.txt"
check_same "$SRC/game/PLACE_YOUR_GAME_FILES_HERE.txt" \
    "$STAGING/game/PLACE_YOUR_GAME_FILES_HERE.txt"
# Swap without a window where no package exists, and put
# the old package back if the move fails.
OLD_PKG=build-win/.package-old.$$
rm -rf "$OLD_PKG"
if [ -e "$PKG" ] || [ -L "$PKG" ]; then
    mv "$PKG" "$OLD_PKG"
fi
if ! mv "$STAGING" "$PKG"; then
    echo "package-windows: could not move package into place" >&2
    if [ -e "$OLD_PKG" ]; then
        mv "$OLD_PKG" "$PKG" || true
    fi
    exit 1
fi
rm -rf "$OLD_PKG"
OLD_PKG=
STAGING=
echo "Packaged into $PKG:"
ls -l "$PKG" "$PKG/game" "$PKG/licenses"
