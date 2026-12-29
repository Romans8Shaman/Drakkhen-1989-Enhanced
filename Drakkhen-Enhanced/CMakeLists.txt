# Drakkhen port -- CMake build.
#
# Windows 11 (first target), Linux, macOS. See the top-level README
# for the step-by-step build instructions per platform.
#
# Options:
#   DRAKKHEN_USE_STUB=ON   build with the no-op stub platform instead of
#                          SDL2 (headless, no dependencies beyond a C
#                          compiler). The harness still runs and still
#                          verifies the BPE decoding.
#   DRAKKHEN_BUILD_TESTS=ON (default) build the BPE decoder test.
#
# SDL2 discovery order (when the stub is not selected):
#   1. CMake config package (vcpkg / official SDL2 dev libraries) --
#      find_package(SDL2 CONFIG) provides SDL2::SDL2.
#   2. pkg-config (system SDL2 on Linux/macOS, e.g. brew/apt).
#   3. An optional local prefix in third_party/sdl2 (headers +
#      library extracted from the Ubuntu libsdl2-dev package; see
#      third_party/sdl2/README.md). The prefix itself is not in
#      this repo; only used if present locally.
# If none of these finds SDL2, configuration fails with instructions
# (or re-run with -DDRAKKHEN_USE_STUB=ON).

cmake_minimum_required(VERSION 3.16)

# Hostile-path guards, before project() trips over them with
# pages of misleading compiler-detection errors (proven):
# a semicolon in either path is CMake's list separator and
# breaks generation; a quote or newline in the build path
# breaks the compiler-id try_compile; a '#' in either path
# configures cleanly with a Makefile generator and then every
# build dies in cmake_check_build_system.  An in-source build
# scatters generated files (drakkhen_paths.h, Makefiles, test
# data) through the source tree, where they can be committed
# or packaged by mistake.  Fail here, plainly, instead.
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_BINARY_DIR)
  message(FATAL_ERROR
    "In-source builds are not supported; use a separate build "
    "directory, e.g. cmake -S . -B build")
endif()
foreach(_dk_path_var CMAKE_SOURCE_DIR CMAKE_BINARY_DIR)
  if("${${_dk_path_var}}" MATCHES "[;\n\r]")
    message(FATAL_ERROR
      "${_dk_path_var} '${${_dk_path_var}}' contains a semicolon "
      "or newline, which CMake cannot handle in a path; "
      "move the tree to a path without one.")
  endif()
  if(CMAKE_GENERATOR MATCHES "Makefile"
     AND "${${_dk_path_var}}" MATCHES "#")
    message(FATAL_ERROR
      "${_dk_path_var} '${${_dk_path_var}}' contains '#', which "
      "the Makefile generator cannot handle in a path; move "
      "the tree or use a different generator (e.g. Ninja).")
  endif()
endforeach()
if(CMAKE_BINARY_DIR MATCHES "\"")
  message(FATAL_ERROR
    "CMAKE_BINARY_DIR '${CMAKE_BINARY_DIR}' contains a quote, "
    "which CMake cannot handle in a build path; move the "
    "build directory to a path without one.")
endif()

project(drakkhen-port C)

# Default to Release for single-config generators: an unset
# CMAKE_BUILD_TYPE previously produced an unoptimised build with
# no -O flag and no NDEBUG, which is not what a player or a
# packager wants from a bare "cmake -S . -B build".  An explicit
# -DCMAKE_BUILD_TYPE=... (Debug, sanitizer builds, CI) always
# wins; multi-config generators (Visual Studio, Xcode) choose
# per build and are left alone.
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING
      "Build type (default Release)" FORCE)
  set_property(CACHE CMAKE_BUILD_TYPE PROPERTY STRINGS
    Debug Release RelWithDebInfo MinSizeRel)
endif()

# Packaging identity, embedded in the Windows version resource
# (see the Windows-resources block at the end of this file).
# DRAKKHEN_PACKAGE_VERSION is the port's packaging version, not
# the original game's; override it at configure time when
# cutting a release, e.g. -DDRAKKHEN_PACKAGE_VERSION=1.2.3.
set(DRAKKHEN_PRODUCT_NAME "Drakkhen Enhanced")
set(DRAKKHEN_PACKAGE_VERSION "0.1.0" CACHE STRING
    "Packaging version embedded in Windows version resources")
if(NOT DRAKKHEN_PACKAGE_VERSION MATCHES "^[0-9]+\\.[0-9]+\\.[0-9]+$")
  message(FATAL_ERROR
    "DRAKKHEN_PACKAGE_VERSION '${DRAKKHEN_PACKAGE_VERSION}' is "
    "not of the form MAJOR.MINOR.PATCH (e.g. 0.1.0).")
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

option(DRAKKHEN_USE_STUB "Use the no-op stub platform instead of SDL2" OFF)
option(DRAKKHEN_BUILD_TESTS "Build the BPE decoder test" ON)

# ---- warnings ----
# -Werror is the subsystem standard; the whole tree (both builds)
# is warning-free under GCC/MinGW, so it is enforced for the
# project's own targets.  NOTE: the global options also reach the
# vendored Nuked-OPL3 source (it is compiled into drakkhen_sound);
# it is warning-free under -Wall -Wextra, but a future compiler
# that warns on it would block the build -- exempt that one file
# then, do not drop -Werror tree-wide.  INTEGRATION-2 enabled it
# 2026-11-28 after the dead recording-stub cleanup reached 0 warnings.
if(MSVC)
  # MSVC is still untested (portability audit); these
  # options remove the known-by-inspection blockers without
  # changing code generation:
  #   /utf-8  sources are UTF-8 (em dashes in comments) with no
  #           BOM; without this MSVC reads them in the system
  #           code page (C4819 under /WX on some locales).
  #   /wd4244 /wd4267  narrowing conversions: the port truncates
  #           to u8/u16/i16 deliberately and pervasively (16-bit
  #           original); GCC -Wconversion inventories 42 distinct sites
  #           (22 production; recount),
  #           all of that shape.  Revisit if an MSVC build shows
  #           a site that is not a deliberate truncation.
  #   /wd4456-/wd4459  shadowing: a handful of test-local
  #           declarations (GCC -Wshadow inventory); production
  #           code has none.
  #   /wd4127  conditional expression is constant: the do/while(0)
  #           CHECK-macro idiom in the tests.
  # _CRT_SECURE_NO_WARNINGS / _CRT_NONSTDC_NO_WARNINGS silence
  # C4996 for the standard C library (fopen/strcpy/...) and the
  # POSIX names in tests (mkdir/rmdir/dup); the port is portable
  # C11 and does not use the MSVC-only _s variants.
  # Drop CMake's default /W3 first, else cl warns D9025
  # (overriding /W3 with /W4) on every file.
  string(REGEX REPLACE "/W[0-4]" "" CMAKE_C_FLAGS "${CMAKE_C_FLAGS}")
  add_compile_options(/W4 /WX /utf-8
    /wd4244 /wd4267 /wd4456 /wd4457 /wd4458 /wd4459 /wd4127)
  add_compile_definitions(_CRT_SECURE_NO_WARNINGS
                          _CRT_NONSTDC_NO_WARNINGS)
else()
  # Only GNU/Clang-family compilers understand these
  # spellings; other non-MSVC compilers (Intel, PGI, TinyCC)
  # rejected the build outright.  They now build flag-free.
  if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    add_compile_options(-Wall -Wextra -Werror)
  endif()
  if(MINGW)
    # %zu and friends (28 sites) need MinGW's ANSI
    # stdio; msvcrt printf does not support them and
    # -Werror=format rejects them at compile time.
    add_compile_definitions(__USE_MINGW_ANSI_STDIO=1)
  endif()
  # Cast-align audit: all 38 sites (plus the
  # hidden void*-source sites) were rewritten to memcpy accessors,
  # aligned locals, typed overlays or byte-pointer APIs.  A
  # syntax-only sweep of all 100 SDL-build translation units --
  # including vendored Nuked-OPL3 -- is clean under
  # -Wcast-align=strict, so keep it that way on GNU/MinGW.
  # Clang 18 rejects -Wcast-align=strict (unknown warning
  # option; Clang's flag is plain -Wcast-align with no =strict
  # spelling), so Clang gets -Wcast-align instead.
  # MSVC has no equivalent flag and stays on /W4 above.
  if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
      add_compile_options(-Wcast-align=strict)
    else()
      add_compile_options(-Wcast-align)
    endif()
    # Aliasing audit: the tree is clean under
    # -Wstrict-aliasing=1 (the only same-function incompatible
    # non-char overlap, effect-slot vs mover, became a union;
    # remaining packed overlays are documented/bounded in
    # types.h).  Keep it that way.  GCC-only flag spelling;
    # Clang accepts -Wstrict-aliasing without a level.
    if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
      add_compile_options(-Wstrict-aliasing=1)
    else()
      add_compile_options(-Wstrict-aliasing)
    endif()
  endif()
endif()

# ---- default data directories (the harness/test fall back to these) ----
# Defaults assume the repo root lives next to the game files:
#   ../Drakkhen/game/   the user's original game files
#../unpacked/         reference outputs
# Override with -DDRAKKHEN_GAME_DIR=... -DDRAKKHEN_UNPACKED_DIR=...
# CACHE STRING, not PATH: a PATH cache entry splits a value
# containing a semicolon (legal in POSIX and Windows directory
# names) into a list and absolutises each piece, silently
# turning one directory into a different, wrong path.  A
# relative value is made absolute against the source tree
# here instead, preserving semicolons.
set(DRAKKHEN_GAME_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../Drakkhen/game"
    CACHE STRING "Directory holding the original Drakkhen game files")
set(DRAKKHEN_UNPACKED_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../unpacked"
    CACHE STRING "Directory holding unpacked reference files")
foreach(_dk_dir_var DRAKKHEN_GAME_DIR DRAKKHEN_UNPACKED_DIR)
  # An empty value (e.g. -DDRAKKHEN_GAME_DIR= from an unset shell
  # variable) absolutised to the source tree itself, so tests ran
  # against the wrong directory instead of failing at configure.
  if("${${_dk_dir_var}}" STREQUAL "")
    message(FATAL_ERROR
      "${_dk_dir_var} must not be empty; pass "
      "-D${_dk_dir_var}=/path/to/dir or remove it from the cache.")
  endif()
  # The value embedded in shipped binaries is the one as given:
  # a relative value (packaging passes "game") must stay relative
  # so no build-machine path is baked into the executable, while
  # tests use the absolutised form below.
  set(${_dk_dir_var}_EMBED "${${_dk_dir_var}}")
  if(NOT IS_ABSOLUTE "${${_dk_dir_var}}")
    get_filename_component(${_dk_dir_var} "${${_dk_dir_var}}"
      ABSOLUTE BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
  endif()
endforeach()

# Reference save fixture: stored base64-encoded in the repo
# (tests/data/PERSO.SAV.b64) so no binary save is committed
# (unified on all branches; main previously shipped
# the .b64 without this decode step, so its structs/creator/
# engine_main/engine_playthrough/headless_cli_load_save tests
# failed on a fresh checkout, and enhanced/qol tracked the raw
# binary).  Decode into the build tree at configure time when
# Python3 is available; otherwise fall back to a manually
# decoded tests/data/PERSO.SAV (gitignored).
set(DRAKKHEN_REFERENCE_SAVE
    "${CMAKE_CURRENT_BINARY_DIR}/tests/data/PERSO.SAV")
if(DRAKKHEN_BUILD_TESTS)
  find_package(Python3 COMPONENTS Interpreter QUIET)
  if(Python3_Interpreter_FOUND)
    # configure_file registers the encoded fixture as a configure
    # input, so editing it re-runs this decode; without it a build
    # after a fixture change silently kept testing the stale save
    # decoded by the previous configure.
    configure_file(
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/data/PERSO.SAV.b64"
      "${CMAKE_CURRENT_BINARY_DIR}/tests/data/PERSO.SAV.b64" COPYONLY)
    execute_process(
      COMMAND "${Python3_EXECUTABLE}" -c
        # Explicit check, not assert: PYTHONOPTIMIZE in the
        # configure environment strips asserts and would
        # write an unverified fixture.
        "import base64,hashlib,sys; raw=b''.join(open(sys.argv[1],'rb').read().split()); d=base64.b64decode(raw,validate=True); (len(d)==1994 and hashlib.sha256(d).hexdigest()=='c26ceb89deadb2ac8262cd13b5abf28603fa038fa8bcf1051efc01446a429f1c') or sys.exit('reference save fixture hash mismatch'); open(sys.argv[2],'wb').write(d)"
        "${CMAKE_CURRENT_BINARY_DIR}/tests/data/PERSO.SAV.b64"
        "${DRAKKHEN_REFERENCE_SAVE}"
      RESULT_VARIABLE _dk_b64_result)
    if(NOT _dk_b64_result EQUAL 0)
      message(FATAL_ERROR "Failed to decode tests/data/PERSO.SAV.b64")
    endif()
  elseif(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/data/PERSO.SAV")
    # Same stale-fixture guard for the manually decoded save:
    # copy it into the build tree as a tracked configure input.
    configure_file(
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/data/PERSO.SAV"
      "${DRAKKHEN_REFERENCE_SAVE}" COPYONLY)
  else()
    message(FATAL_ERROR
      "Python3 not found to decode tests/data/PERSO.SAV.b64. "
      "Decode it manually (base64 -d tests/data/PERSO.SAV.b64 > "
      "tests/data/PERSO.SAV) or install Python3.")
  endif()
endif()

# Default paths are embedded via a generated
# header, not compile definitions.  Escaped backslash
# and quote for -D string literals, but a semicolon in a path
# (legal on POSIX and Windows, e.g. a game/build directory
# named "a;b") still split the definition into two shell
# words and broke the build with an unterminated-quote error
# (proven -DDRAKKHEN_GAME_DIR='/tmp/a\;b/game').
# A header carries any path CMake itself can hold; backslash,
# quote and newline are C-escaped here.
foreach(_dk_var DRAKKHEN_GAME_DIR_EMBED DRAKKHEN_UNPACKED_DIR_EMBED
                DRAKKHEN_REFERENCE_SAVE)
  string(REPLACE "\\" "\\\\" ${_dk_var}_C "${${_dk_var}}")
  string(REPLACE "\"" "\\\"" ${_dk_var}_C "${${_dk_var}_C}")
  string(REPLACE "\n" "\\n" ${_dk_var}_C "${${_dk_var}_C}")
  string(REPLACE "\r" "\\r" ${_dk_var}_C "${${_dk_var}_C}")
  string(REPLACE "\t" "\\t" ${_dk_var}_C "${${_dk_var}_C}")
  # A path containing a trigraph (e.g. "a??/b") was converted
  # by the compiler and rejected under -Werror=trigraphs;
  # \? is the same character with no trigraph formed.
  string(REPLACE "?" "\\?" ${_dk_var}_C "${${_dk_var}_C}")
endforeach()
# APPEND with quoted arguments: a list/CONCAT round-trip
# would eat the semicolons this header exists to preserve.
set(_dk_paths_h "/* Generated by CMake: build-time default paths. */\n")
string(APPEND _dk_paths_h
  "#define DRAKKHEN_DEFAULT_GAME_DIR \"${DRAKKHEN_GAME_DIR_EMBED_C}\"\n")
string(APPEND _dk_paths_h
  "#define DRAKKHEN_DEFAULT_UNPACKED_DIR \"${DRAKKHEN_UNPACKED_DIR_EMBED_C}\"\n")
string(APPEND _dk_paths_h
  "#define DRAKKHEN_REFERENCE_SAVE \"${DRAKKHEN_REFERENCE_SAVE_C}\"\n")
# Write only on change, so re-configuring does not rebuild
# every consumer of the header.
set(_dk_paths_old "")
if(EXISTS "${CMAKE_CURRENT_BINARY_DIR}/drakkhen_paths.h")
  file(READ "${CMAKE_CURRENT_BINARY_DIR}/drakkhen_paths.h"
       _dk_paths_old)
endif()
if(NOT _dk_paths_old STREQUAL _dk_paths_h)
  file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/drakkhen_paths.h"
       "${_dk_paths_h}")
endif()

# ---- platform implementation selection ----
set(PLATFORM_SOURCES src/files.c)
if(DRAKKHEN_USE_STUB)
  list(APPEND PLATFORM_SOURCES src/platform_stub.c)
  message(STATUS "Platform: stub (no SDL2)")
else()
  set(SDL2_FOUND FALSE)

  # 1. CMake config package (vcpkg, official dev libraries).
  # Keep the console subsystem on Windows: SDL2's MinGW config
  # adds -mwindows (GUI subsystem) by default, which would hide
  # all stdout/stderr output (usage text, missing-game-file
  # errors, headless-mode progress) -- the game must be able to
  # tell the user why it did not start. SDL2_NO_MWINDOWS removes
  # it; harmless on MSVC/vcpkg, whose config does not add it.
  # (Windows build, 2026-11-28.)
  set(SDL2_NO_MWINDOWS ON)
  find_package(SDL2 CONFIG QUIET)
  if(SDL2_FOUND AND NOT TARGET SDL2::SDL2 AND NOT SDL2_LIBRARIES)
    # A config package that exports neither the target nor
    # library variables cannot be linked or included; treating
    # it as found configured successfully and then failed the
    # build with a missing SDL.h.  Fall through to the other
    # discovery steps (and the clean not-found error).
    message(STATUS
      "SDL2 config package exports no target/libraries; ignoring")
    set(SDL2_FOUND FALSE)
  endif()
  if(SDL2_FOUND)
    # A config package whose library/include paths do not exist
    # (stale prefix, half-deleted install) also cannot be built
    # against; treat it like the no-target case above instead of
    # configuring successfully and failing on a missing SDL.h.
    set(_dk_sdl2_bad "")
    if(TARGET SDL2::SDL2)
      foreach(_dk_prop IMPORTED_LOCATION IMPORTED_IMPLIB
          IMPORTED_LOCATION_RELEASE IMPORTED_IMPLIB_RELEASE
          IMPORTED_LOCATION_DEBUG IMPORTED_IMPLIB_DEBUG
          IMPORTED_LOCATION_RELWITHDEBINFO
          IMPORTED_LOCATION_MINSIZEREL)
        get_target_property(_dk_loc SDL2::SDL2 ${_dk_prop})
        if(_dk_loc AND NOT _dk_loc MATCHES "^\\$<"
           AND NOT EXISTS "${_dk_loc}")
          set(_dk_sdl2_bad "${_dk_loc}")
        endif()
      endforeach()
      get_target_property(_dk_incs SDL2::SDL2
        INTERFACE_INCLUDE_DIRECTORIES)
      if(_dk_incs)
        foreach(_dk_inc IN LISTS _dk_incs)
          if(NOT _dk_inc MATCHES "\\$<" AND NOT EXISTS "${_dk_inc}")
            set(_dk_sdl2_bad "${_dk_inc}")
          endif()
        endforeach()
      endif()
    endif()
    foreach(_dk_lib IN LISTS SDL2_LIBRARIES)
      if(_dk_lib MATCHES "[/\\\\]" AND NOT _dk_lib MATCHES "^\\$<"
         AND NOT EXISTS "${_dk_lib}")
        set(_dk_sdl2_bad "${_dk_lib}")
      endif()
    endforeach()
    foreach(_dk_inc IN LISTS SDL2_INCLUDE_DIRS)
      if(NOT EXISTS "${_dk_inc}")
        set(_dk_sdl2_bad "${_dk_inc}")
      endif()
    endforeach()
    if(_dk_sdl2_bad)
      message(STATUS
        "SDL2 config package points at missing ${_dk_sdl2_bad}; "
        "ignoring")
      set(SDL2_FOUND FALSE)
    endif()
  endif()
  if(SDL2_FOUND)
    message(STATUS "Platform: SDL2 via CMake config package (vcpkg)")
  else()
    # 2. pkg-config (system install).
    if(NOT CMAKE_CROSSCOMPILING)
      find_package(PkgConfig QUIET)
    endif()
    if(PkgConfig_FOUND AND NOT CMAKE_CROSSCOMPILING)
      pkg_check_modules(SDL2_PC QUIET sdl2)
    endif()
    if(SDL2_PC_FOUND)
      foreach(_dk_inc IN LISTS SDL2_PC_INCLUDE_DIRS)
        if(NOT EXISTS "${_dk_inc}")
          message(STATUS
            "pkg-config SDL2 include dir missing: ${_dk_inc}; "
            "ignoring")
          set(SDL2_PC_FOUND FALSE)
        endif()
      endforeach()
    endif()
    if(SDL2_PC_FOUND)
      set(SDL2_FOUND TRUE)
      message(STATUS "Platform: SDL2 via pkg-config (${SDL2_PC_VERSION})")
    elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64")
      # 3. Vendored prefix in third_party/sdl2.  Linux/x86-64 only
      # (Ubuntu packages): never offer it on macOS/Windows, where
      # find_library could still match the ELF libSDL2.so and the
      # build would fail at link time with a confusing error
      # instead of the clean "SDL2 not found" below.
      find_path(SDL2_VENDORED_INCLUDE_DIR
        NAMES SDL.h
        PATHS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/sdl2/usr/include/SDL2"
        NO_DEFAULT_PATH)
      find_library(SDL2_VENDORED_LIBRARY
        NAMES SDL2
        PATHS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/sdl2/usr/lib/x86_64-linux-gnu"
              "${CMAKE_CURRENT_SOURCE_DIR}/third_party/sdl2/usr/lib"
        NO_DEFAULT_PATH)
      if(SDL2_VENDORED_INCLUDE_DIR AND SDL2_VENDORED_LIBRARY)
        # Name matches alone accepted a placeholder SDL.h and a
        # text file named libSDL2.so at configure time.  Require
        # the real header (declares SDL_Init, ships SDL_version.h)
        # and an ELF64 x86-64 library (magic + class + machine).
        file(READ "${SDL2_VENDORED_INCLUDE_DIR}/SDL.h"
             _dk_sdl_h LIMIT 262144)
        string(FIND "${_dk_sdl_h}" "SDL_Init" _dk_sdl_init_pos)
        file(READ "${SDL2_VENDORED_LIBRARY}" _dk_elf LIMIT 20 HEX)
        string(SUBSTRING "${_dk_elf}" 0 10 _dk_elf_magic)
        string(SUBSTRING "${_dk_elf}" 36 4 _dk_elf_machine)
        if(_dk_sdl_init_pos EQUAL -1
           OR NOT EXISTS "${SDL2_VENDORED_INCLUDE_DIR}/SDL_version.h"
           OR NOT _dk_elf_magic STREQUAL "7f454c4602"
           OR NOT _dk_elf_machine STREQUAL "3e00")
          message(STATUS
            "Vendored third_party/sdl2 prefix is incomplete or "
            "not SDL2 for Linux x86-64; ignoring")
        else()
          set(SDL2_FOUND TRUE)
          message(STATUS "Platform: SDL2 via vendored prefix third_party/sdl2")
        endif()
      endif()
    endif()
  endif()

  if(NOT SDL2_FOUND)
    message(FATAL_ERROR
      "SDL2 not found. Either install it (see README.md -- vcpkg on "
      "Windows, libsdl2-dev on Linux, SDL2 via Homebrew on macOS), "
      "or configure with -DDRAKKHEN_USE_STUB=ON for a headless build "
      "with no dependencies.")
  endif()

  # Minimum SDL2 version.  The platform layer uses
  # SDL_GetDisplayUsableBounds / SDL_SetWindowInputFocus (2.0.5)
  # unguarded, SDL_SetTextureScaleMode behind a 2.0.12 guard and
  # SDL_ResetHint behind a 2.24 guard, and the platform test
  # uses virtual joysticks behind a 2.0.14 guard; 2.0.14 (2020)
  # is the supported floor.  Older SDL2 previously failed deep
  # in compilation with missing-symbol errors instead of one
  # clear configure-time message.  The version is taken from
  # the package variables when present and otherwise parsed
  # from SDL_version.h; if neither yields a version the build
  # continues with a warning rather than rejecting an exotic
  # but possibly fine install.
  set(DRAKKHEN_MIN_SDL2_VERSION "2.0.14")
  set(_dk_sdl2_version "")
  if(SDL2_VERSION)
    set(_dk_sdl2_version "${SDL2_VERSION}")
  elseif(SDL2_PC_VERSION)
    set(_dk_sdl2_version "${SDL2_PC_VERSION}")
  endif()
  if(NOT _dk_sdl2_version)
    set(_dk_sdl2_incs "")
    if(TARGET SDL2::SDL2)
      get_target_property(_dk_sdl2_incs SDL2::SDL2
        INTERFACE_INCLUDE_DIRECTORIES)
    endif()
    list(APPEND _dk_sdl2_incs ${SDL2_INCLUDE_DIRS}
         ${SDL2_PC_INCLUDE_DIRS} "${SDL2_VENDORED_INCLUDE_DIR}")
    foreach(_dk_inc IN LISTS _dk_sdl2_incs)
      foreach(_dk_hdr "${_dk_inc}/SDL_version.h"
                      "${_dk_inc}/SDL2/SDL_version.h")
        if(NOT _dk_sdl2_version AND EXISTS "${_dk_hdr}")
          file(STRINGS "${_dk_hdr}" _dk_ver_lines
            REGEX "^#define SDL_(MAJOR_VERSION|MINOR_VERSION|PATCHLEVEL)[ \t]+[0-9]+")
          set(_dk_major "")
          set(_dk_minor "")
          set(_dk_patch "")
          foreach(_dk_line IN LISTS _dk_ver_lines)
            if(_dk_line MATCHES "SDL_MAJOR_VERSION[ \t]+([0-9]+)")
              set(_dk_major "${CMAKE_MATCH_1}")
            elseif(_dk_line MATCHES "SDL_MINOR_VERSION[ \t]+([0-9]+)")
              set(_dk_minor "${CMAKE_MATCH_1}")
            elseif(_dk_line MATCHES "SDL_PATCHLEVEL[ \t]+([0-9]+)")
              set(_dk_patch "${CMAKE_MATCH_1}")
            endif()
          endforeach()
          if(_dk_major AND _dk_minor AND _dk_patch)
            set(_dk_sdl2_version
                "${_dk_major}.${_dk_minor}.${_dk_patch}")
          endif()
        endif()
      endforeach()
    endforeach()
  endif()
  if(_dk_sdl2_version)
    if(_dk_sdl2_version VERSION_LESS DRAKKHEN_MIN_SDL2_VERSION)
      message(FATAL_ERROR
        "SDL2 ${_dk_sdl2_version} is too old: this port needs "
        "SDL2 ${DRAKKHEN_MIN_SDL2_VERSION} or newer. Upgrade "
        "SDL2, or configure with -DDRAKKHEN_USE_STUB=ON for a "
        "headless build with no dependencies.")
    endif()
    message(STATUS
      "SDL2 version ${_dk_sdl2_version} "
      "(minimum ${DRAKKHEN_MIN_SDL2_VERSION})")
  else()
    message(WARNING
      "Could not determine the SDL2 version to check it against "
      "the ${DRAKKHEN_MIN_SDL2_VERSION} minimum; continuing.")
  endif()

  list(APPEND PLATFORM_SOURCES src/platform_sdl2.c)
endif()

# ---- core library: BPE decoder + platform layer + asset loaders ----
# rng.c lives here (moved from the subsystems at integration,
# 2026-11-28: every subsystem compiled its own copy, duplicating
# the dk_lcg_*/dk_lfsr_* symbols whenever two of them linked
# together).
add_library(drakkhen_core STATIC
  src/bpe.c
  src/assets.c
  src/rng.c
  src/script_input.c
  src/engine_run.c
  src/qol_settings.c
  src/qol_controls.c
  src/qol_map.c
  src/qol_status.c
  src/qol_info.c
  src/qol_log.c
  src/qol_pause.c
  src/qol_saves.c
  src/qol_rules.c
  src/qol_av.c
  src/qol_inventory.c
  src/qol_panels.c
  src/qol_help.c
  src/qol_wiring.c
  src/qol_interface.c
  ${PLATFORM_SOURCES}
)
target_include_directories(drakkhen_core
  PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
# CommandLineToArgvW (UTF-8 argv) lives in shell32;
# MinGW does not link it by default.
if(WIN32)
  target_link_libraries(drakkhen_core PUBLIC shell32)
endif()

if(NOT DRAKKHEN_USE_STUB)
  if(TARGET SDL2::SDL2)
    target_link_libraries(drakkhen_core PUBLIC SDL2::SDL2)
  elseif(SDL2_LIBRARIES)
    # Older SDL2 config packages export variables
    # only (no SDL2::SDL2 target); discovery reported SDL2
    # found but nothing was linked, failing the build.
    if(SDL2_INCLUDE_DIRS)
      target_include_directories(drakkhen_core SYSTEM PUBLIC
        ${SDL2_INCLUDE_DIRS})
    endif()
    target_link_libraries(drakkhen_core PUBLIC ${SDL2_LIBRARIES})
  elseif(SDL2_PC_FOUND)
    target_include_directories(drakkhen_core SYSTEM PUBLIC ${SDL2_PC_INCLUDE_DIRS})
    target_link_libraries(drakkhen_core PUBLIC ${SDL2_PC_LIBRARIES})
    target_link_directories(drakkhen_core PUBLIC ${SDL2_PC_LIBRARY_DIRS})
  elseif(SDL2_VENDORED_INCLUDE_DIR)
    # Debian's SDL_config.h includes <SDL2/_real_SDL_config.h>, which
    # lives in the multiarch include dir, so add that too.
    target_include_directories(drakkhen_core
      PUBLIC "${SDL2_VENDORED_INCLUDE_DIR}"
             "${CMAKE_CURRENT_SOURCE_DIR}/third_party/sdl2/usr/include/x86_64-linux-gnu")
    target_link_libraries(drakkhen_core PUBLIC ${SDL2_VENDORED_LIBRARY})
    # The vendored shared library lives outside the system library path;
    # bake its directory into the executables' rpath so they run without
    # LD_LIBRARY_PATH. (This branch is Linux-only; see discovery step 3.)
    get_filename_component(SDL2_VENDORED_LIBDIR
      "${SDL2_VENDORED_LIBRARY}" DIRECTORY)
    set(CMAKE_BUILD_RPATH "${SDL2_VENDORED_LIBDIR}")
    set(CMAKE_INSTALL_RPATH "${SDL2_VENDORED_LIBDIR}")
  endif()
  # SDL2 on Linux needs libdl/libm/pthread via its own link interface;
  # the shared library carries those itself. Nothing extra needed here.
endif()

# ---- harness ----
add_executable(harness src/harness.c)
target_link_libraries(harness PRIVATE drakkhen_core)
target_include_directories(harness PRIVATE
  "${CMAKE_CURRENT_BINARY_DIR}")

# ---- tests ----
if(DRAKKHEN_BUILD_TESTS)
  enable_testing()
  add_executable(test_bpe tests/test_bpe.c)
  target_link_libraries(test_bpe PRIVATE drakkhen_core)
  target_include_directories(test_bpe PRIVATE
    "${CMAKE_CURRENT_BINARY_DIR}")
  add_test(NAME bpe_decode
    COMMAND test_bpe "${DRAKKHEN_GAME_DIR}" "${DRAKKHEN_UNPACKED_DIR}")
  add_executable(test_assets tests/test_assets.c)
  target_link_libraries(test_assets PRIVATE drakkhen_core)
  target_include_directories(test_assets PRIVATE
    "${CMAKE_CURRENT_BINARY_DIR}")
  add_test(NAME asset_loaders
    COMMAND test_assets "${DRAKKHEN_GAME_DIR}")
  add_executable(test_structs tests/test_structs.c)
  target_link_libraries(test_structs PRIVATE drakkhen_core)
  add_test(NAME structs
    COMMAND test_structs "${DRAKKHEN_REFERENCE_SAVE}")
  add_executable(test_engine_state tests/test_engine_state.c)
  target_link_libraries(test_engine_state PRIVATE drakkhen_core)
  target_include_directories(test_engine_state PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src/engine")
  add_test(NAME engine_state
    COMMAND test_engine_state "${DRAKKHEN_UNPACKED_DIR}/DRAKM.01.bin")
  # Platform input/window behaviour: scripted input in
  # both builds; real SDL event injection (dummy drivers) in the
  # SDL2 build.
  add_executable(test_platform_input tests/test_platform_input.c)
  target_link_libraries(test_platform_input PRIVATE drakkhen_core)
  if(NOT DRAKKHEN_USE_STUB)
    target_compile_definitions(test_platform_input PRIVATE
      DRAKKHEN_TEST_HAVE_SDL2)
  endif()
  add_test(NAME platform_input COMMAND test_platform_input)
  # The SDL2 build's event-injection and present-readback
  # checks need the dummy drivers; without this a local CTest
  # run opened a real window or silently skipped readback.
  set_tests_properties(platform_input PROPERTIES
    ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_AUDIODRIVER=dummy")

  # QoL 0-16 (qol branch only): settings/controls, map/status,
  # spell/item info + log, pause/save slots, inventory/panels,
  # graphics/sound options, movement/difficulty/accessibility.
  foreach(_qol settings map info saves inventory panels av rules help wiring interface)
    add_executable(test_qol_${_qol} tests/test_qol_${_qol}.c)
    target_link_libraries(test_qol_${_qol} PRIVATE drakkhen_core)
    add_test(NAME qol_${_qol} COMMAND test_qol_${_qol})
  endforeach()
  # A hang must fail the test, not stall CTest (or a CI
  # job) indefinitely; 300 s is far above the slowest
  # observed run (~12 s, Release) even under sanitizers.
  set_tests_properties(bpe_decode asset_loaders structs engine_state
    platform_input qol_settings qol_map qol_info qol_saves
    qol_inventory qol_panels qol_av qol_rules qol_help
    qol_wiring qol_interface
    PROPERTIES TIMEOUT 300)
endif()

# ---- character creator () ----
# Must come after drakkhen_core and enable_testing(): src/creator
# defines the drakkhen_creator library, the creator executable, and
# the test_creator CTest target.
add_subdirectory(src/creator)

# ---- sound () ----
# Defines the drakkhen_sound library (IFGM + PC-speaker sequencers,
# sound engine, Nuked-OPL3 core) and the test_sound CTest target.
# The link line is REQUIRED: the platform layer (platform_sdl2.c /
# platform_stub.c) includes sound_engine.h and drives the engine,
# so drakkhen_core needs the sound headers + library (PUBLIC
# include dirs on drakkhen_sound supply both).
add_subdirectory(src/sound)
target_link_libraries(drakkhen_core PUBLIC drakkhen_sound)
# QoL captions/settings: sound_game.c reads qol_settings/qol_log in
# drakkhen_core, while the platform in core drives drakkhen_sound.
# The static-library cycle is intentional; CMake repeats the pair.
target_link_libraries(drakkhen_sound PUBLIC drakkhen_core)

# ---- engine subsystems () ----
# Each defines drakkhen_engine_<subsystem> and a test_engine_<subsystem>
# CTest target. Wired at integration (2026-11-28); the subsystem
# CMakeLists link each test against all seven engine libraries so the
# cross-subsystem externs resolve to the real implementations.
add_subdirectory(src/engine/helpers)
add_subdirectory(src/engine/combat)
add_subdirectory(src/engine/screens)
add_subdirectory(src/engine/renderer)
add_subdirectory(src/engine/scripts)
add_subdirectory(src/engine/spells)
add_subdirectory(src/engine/world)
add_subdirectory(src/engine/main)

# Integration (2026-11-28): the seven engine libraries call each other
# cyclically (world -> renderer/screens, screens -> world/renderer/
# combat/scripts, combat -> renderer/world, spells -> world/renderer/
# screens, scripts -> world/screens, helpers -> renderer/world/screens,
# renderer -> world/helpers).  A single left-to-right static link pass
# cannot resolve that cycle, so each library PUBLIC-links the other six;
# CMake repeats the cycle members on every link line as needed.  (This
# is also what makes a future main executable link cleanly.)
# Executables also wrap the cycle in -Wl,--start-group where the
# linker supports it: GNU ld does, including MinGW (PLATFORM_ID is
# Windows there, so keying the flag off the platform alone broke
# the MinGW test links); MSVC and Apple ld64 do not, and rely on
# the repetition above.
foreach(_sub helpers combat screens renderer scripts spells world)
  foreach(_other helpers combat screens renderer scripts spells world)
    if(NOT _sub STREQUAL _other)
      target_link_libraries(drakkhen_engine_${_sub} PUBLIC drakkhen_engine_${_other})
    endif()
  endforeach()
endforeach()

# Main-stubs archive: one definition per name no single subsystem
# owns under the caller's name (main-module functions, DOS/platform
# calls, unowned loaders, forwarding adapters -- see
# src/engine/main_stubs/README.md for the four entry classes).
# One file per entry, so the archive pulls only what a link needs:
# a test-local recording stub shadows its entry without colliding
# with the rest.  This archive IS linked into the production
# executable as well as the subsystem tests; entries shadowed by a
# real definition serve the tests, unshadowed entries are what
# production runs (coverage audit).
add_library(drakkhen_engine_main_stubs STATIC
  src/engine/main_stubs/dk_eng_FUN_1055_00fe.c
  src/engine/main_stubs/dk_eng_FUN_1055_015c.c
  src/engine/main_stubs/dk_eng_FUN_1055_031a.c
  src/engine/main_stubs/dk_eng_FUN_1055_040b.c
  src/engine/main_stubs/dk_eng_FUN_1055_0633.c
  src/engine/main_stubs/dk_eng_FUN_1055_0875.c
  src/engine/main_stubs/dk_eng_FUN_1055_0a0b.c
  src/engine/main_stubs/dk_eng_FUN_1055_0bc5.c
  src/engine/main_stubs/dk_eng_FUN_1055_0d1e.c
  src/engine/main_stubs/dk_eng_FUN_1055_0f1e.c
  src/engine/main_stubs/dk_eng_FUN_1055_0f53.c
  src/engine/main_stubs/dk_eng_FUN_1055_12b9.c
  src/engine/main_stubs/dk_eng_FUN_13ad_048d.c
  src/engine/main_stubs/dk_eng_FUN_13ad_0749.c
  src/engine/main_stubs/dk_eng_FUN_13ad_1137.c
  src/engine/main_stubs/dk_eng_FUN_13ad_1448.c
  src/engine/main_stubs/dk_eng_FUN_13ad_16a4.c
  src/engine/main_stubs/dk_eng_FUN_1a4a_0646.c
  src/engine/main_stubs/dk_eng_FUN_1f9d_25f2.c
  src/engine/main_stubs/dk_eng_FUN_2435_00a2.c
  src/engine/main_stubs/dk_eng_FUN_2435_030f.c
  src/engine/main_stubs/dk_eng_FUN_2435_0bd2.c
  src/engine/main_stubs/dk_eng_FUN_2645_0e18.c
  src/engine/main_stubs/dk_eng_FUN_28f9_0009.c
  src/engine/main_stubs/dk_eng_FUN_28f9_0108.c
  src/engine/main_stubs/dk_eng_FUN_28f9_01f8.c
  src/engine/main_stubs/dk_eng_FUN_28f9_022a.c
  src/engine/main_stubs/dk_eng_FUN_2998_0216.c
  src/engine/main_stubs/dk_eng_FUN_2998_0316.c
  src/engine/main_stubs/dk_eng_FUN_2998_038a.c
  src/engine/main_stubs/dk_eng_FUN_29f7_0fb4.c
  src/engine/main_stubs/dk_eng_FUN_2a9f_0047.c
  src/engine/main_stubs/dk_eng_FUN_2aac_000b.c
  src/engine/main_stubs/dk_eng_FUN_2b27_01ef.c
  src/engine/main_stubs/dk_eng_FUN_2bf3_002f.c
  src/engine/main_stubs/dk_eng_FUN_2bf3_022e.c
  src/engine/main_stubs/dk_eng_FUN_2c84_0008.c
  src/engine/main_stubs/dk_eng_FUN_2c84_0065.c
  src/engine/main_stubs/dk_eng_FUN_2efc_000c.c
  src/engine/main_stubs/dk_eng_FUN_2f44_0037.c
  src/engine/main_stubs/dk_eng_FUN_2fcc_0013.c
  src/engine/main_stubs/dk_eng_blit.c
  src/engine/main_stubs/dk_eng_clear_effects.c
  src/engine/main_stubs/dk_eng_dialogue_grid_dispatch.c
  src/engine/main_stubs/dk_eng_draw_lightning.c
  src/engine/main_stubs/dk_eng_npc_table_bytes.c
  src/engine/main_stubs/dk_eng_script_objet_data.c
  src/engine/main_stubs/dk_eng_sound_event.c
  src/engine/main_stubs/dk_input_pump.c
  src/engine/main_stubs/dk_input_pump_passive.c
)
target_include_directories(drakkhen_engine_main_stubs PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/src/engine"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/engine/helpers"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/engine/combat"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/engine/screens"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/engine/renderer"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/engine/scripts"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/engine/spells"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/engine/world"
)
target_link_libraries(drakkhen_engine_main_stubs PUBLIC drakkhen_core)

# ---- game-free test variants (CI) ----
# test_creator and test_engine_renderer already skip their
# game-file checks when given no game directory (Port
# build: creator 215 checks, renderer 371 checks with game
# checks reported as
# SKIP), so register those forms explicitly: CI can then run
# creator/renderer logic with no original game files present,
# which the full creator/engine_renderer tests cannot.
# Separate working directories: both tests write fixture
# folders into their working directory, and the full and
# game-free forms must not race under parallel CTest.
# test_sound has no such mode (it refuses to start without
# the music/intro chunks), so sound is compile-covered in CI
# and run-covered only locally; see the CI workflow header.
if(DRAKKHEN_BUILD_TESTS AND TARGET test_creator)
  file(MAKE_DIRECTORY
    "${CMAKE_CURRENT_BINARY_DIR}/creator_gamefree_work")
  add_test(NAME creator_gamefree
    COMMAND test_creator "${DRAKKHEN_REFERENCE_SAVE}"
    WORKING_DIRECTORY
      "${CMAKE_CURRENT_BINARY_DIR}/creator_gamefree_work")
  set_tests_properties(creator_gamefree PROPERTIES TIMEOUT 300)
endif()
if(DRAKKHEN_BUILD_TESTS AND TARGET test_engine_renderer)
  file(MAKE_DIRECTORY
    "${CMAKE_CURRENT_BINARY_DIR}/engine_renderer_gamefree_work")
  add_test(NAME engine_renderer_gamefree
    COMMAND test_engine_renderer
    WORKING_DIRECTORY
      "${CMAKE_CURRENT_BINARY_DIR}/engine_renderer_gamefree_work")
  set_tests_properties(engine_renderer_gamefree PROPERTIES
    TIMEOUT 300
    ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_AUDIODRIVER=dummy")
endif()

# ---- Windows icon / version resource / DPI manifest ----
# Every shipped executable gets the same generated icon
# (packaging/windows/drakkhen.ico; regenerate it with
# packaging/windows/make-icon.py -- drawn from code, no
# external artwork and no original game assets), a version
# resource naming this version of the port, and an application
# manifest declaring PerMonitorV2 DPI awareness (without it
# Windows bitmap-stretches the window on scaled displays),
# supported Windows versions and long-path awareness.  The
# .rc is generated per executable into the build tree.
# MinGW/windres and MSVC/rc.exe both compile it; for MSVC the
# linker's own default manifest is disabled (/MANIFEST:NO) so
# the manifest in the .rc is the only one embedded (two
# manifests are a link error, CVT1100).  The executables stay
# console-subsystem: the launchers and error messages need
# stdout/stderr.  Nothing here signs the binaries -- that
# needs a code-signing certificate, which the project does
# not have; Windows SmartScreen will say "unknown publisher".
if(WIN32)
  enable_language(RC)
  set(_dk_winres_dir
      "${CMAKE_CURRENT_SOURCE_DIR}/packaging/windows")
  foreach(_dk_res_file drakkhen.ico drakkhen.manifest)
    if(NOT EXISTS "${_dk_winres_dir}/${_dk_res_file}")
      message(FATAL_ERROR
        "Missing ${_dk_winres_dir}/${_dk_res_file}; it is part "
        "of the source tree (see packaging/windows/).")
    endif()
  endforeach()
  file(TO_CMAKE_PATH "${_dk_winres_dir}/drakkhen.ico" _dk_icon)
  file(TO_CMAKE_PATH "${_dk_winres_dir}/drakkhen.manifest"
       _dk_manifest)
  string(REPLACE "." "," _dk_version_csv
         "${DRAKKHEN_PACKAGE_VERSION}")
  if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    set(_dk_file_flags "0x1L")  # VS_FF_DEBUG
  else()
    set(_dk_file_flags "0x0L")
  endif()
  foreach(_dk_target drakkhen creator harness)
    if(TARGET ${_dk_target})
      if(_dk_target STREQUAL "drakkhen")
        set(_dk_description "${DRAKKHEN_PRODUCT_NAME}")
      elseif(_dk_target STREQUAL "creator")
        set(_dk_description
            "${DRAKKHEN_PRODUCT_NAME} -- Character Creator")
      else()
        set(_dk_description
            "${DRAKKHEN_PRODUCT_NAME} -- Harness (self-test)")
      endif()
      set(_dk_rc
          "${CMAKE_CURRENT_BINARY_DIR}/windows/${_dk_target}.rc")
      file(WRITE "${_dk_rc}"
"/* Generated by CMake: Windows resources for ${_dk_target}.exe. */\n"
"1 ICON \"${_dk_icon}\"\n"
"1 24 \"${_dk_manifest}\"\n"
"1 VERSIONINFO\n"
"FILEVERSION ${_dk_version_csv},0\n"
"PRODUCTVERSION ${_dk_version_csv},0\n"
"FILEFLAGSMASK 0x3fL\n"
"FILEFLAGS ${_dk_file_flags}\n"
"FILEOS 0x40004L\n"
"FILETYPE 0x1L\n"
"FILESUBTYPE 0x0L\n"
"BEGIN\n"
"  BLOCK \"StringFileInfo\"\n"
"  BEGIN\n"
"    BLOCK \"040904b0\"\n"
"    BEGIN\n"
"      VALUE \"CompanyName\", \"Drakkhen port project\"\n"
"      VALUE \"FileDescription\", \"${_dk_description}\"\n"
"      VALUE \"FileVersion\", \"${DRAKKHEN_PACKAGE_VERSION}.0\"\n"
"      VALUE \"InternalName\", \"${_dk_target}\"\n"
"      VALUE \"OriginalFilename\", \"${_dk_target}.exe\"\n"
"      VALUE \"ProductName\", \"${DRAKKHEN_PRODUCT_NAME}\"\n"
"      VALUE \"ProductVersion\", \"${DRAKKHEN_PACKAGE_VERSION}.0\"\n"
"    END\n"
"  END\n"
"  BLOCK \"VarFileInfo\"\n"
"  BEGIN\n"
"    VALUE \"Translation\", 0x0409, 0x04b0\n"
"  END\n"
"END\n")
      set_source_files_properties("${_dk_rc}" PROPERTIES
        GENERATED TRUE
        OBJECT_DEPENDS
          "${_dk_winres_dir}/drakkhen.ico;${_dk_winres_dir}/drakkhen.manifest")
      target_sources(${_dk_target} PRIVATE "${_dk_rc}")
      if(MSVC)
        target_link_options(${_dk_target} PRIVATE /MANIFEST:NO)
      endif()
    endif()
  endforeach()
endif()
