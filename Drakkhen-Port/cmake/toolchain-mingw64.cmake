# MinGW-w64 cross-compile toolchain for Windows x86-64.
#
# Produces 64-bit Windows binaries from a Linux (or macOS) host.
# Tested 2026-11-28 with Ubuntu 24.04's gcc-mingw-w64-x86-64-posix
# (GCC 13.2) extracted without root into a local prefix, plus the
# official SDL2-devel-2.30.0-mingw.tar.gz. See docs/WINDOWS_BUILD.md
# for the full steps.
#
# Usage (from the repo root):
#   cmake -B build-win -S . \
#     --toolchain cmake/toolchain-mingw64.cmake \
#     -DMINGW_PREFIX=<path to the extracted mingw prefix, e.g. /usr> \
#     -DCMAKE_PREFIX_PATH=<path to SDL2-2.30.0/x86_64-w64-mingw32> \
#     -DCMAKE_BUILD_TYPE=Release
#   cmake --build build-win --config Release
#
# MINGW_PREFIX is the directory that contains bin/<triple>-gcc and
# <triple>/lib (for a system install that is /usr; for the no-root
# .deb extraction it is the directory the .debs were unpacked into).
# If MINGW_PREFIX is not given, the compiler is taken from PATH.
# SDL2 is found through CMAKE_PREFIX_PATH (the official SDL2 dev
# archive ships a CMake config package) -- see the root CMakeLists.txt
# discovery step 1.

set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR x86_64)

set(MINGW_TRIPLE x86_64-w64-mingw32 CACHE STRING
  "MinGW-w64 target triple")
set(MINGW_PREFIX "" CACHE STRING
  "Prefix holding bin/<triple>-gcc (e.g. /usr, or a local .deb extraction)")

if(NOT MINGW_TRIPLE MATCHES "^[A-Za-z0-9][A-Za-z0-9_.-]*$")
  message(FATAL_ERROR
    "MINGW_TRIPLE '${MINGW_TRIPLE}' is not a plain target triple "
    "(expected e.g. x86_64-w64-mingw32).")
endif()
if(MINGW_PREFIX AND NOT IS_ABSOLUTE "${MINGW_PREFIX}")
  # A relative prefix was resolved against the build directory,
  # not the directory cmake was invoked from, and failed with a
  # generic compiler-not-found error.
  message(FATAL_ERROR
    "MINGW_PREFIX must be an absolute path (got "
    "'${MINGW_PREFIX}'); pass e.g. -DMINGW_PREFIX=/usr or the "
    "absolute path of the extracted MinGW prefix.")
endif()
if(MINGW_PREFIX MATCHES "[;\n\r]")
  message(FATAL_ERROR
    "MINGW_PREFIX must not contain ';' or a newline "
    "(got '${MINGW_PREFIX}').")
endif()
if(MINGW_PREFIX
   AND NOT EXISTS "${MINGW_PREFIX}/bin/${MINGW_TRIPLE}-gcc")
  message(FATAL_ERROR
    "MinGW compiler not found: "
    "${MINGW_PREFIX}/bin/${MINGW_TRIPLE}-gcc -- check "
    "MINGW_PREFIX and MINGW_TRIPLE.")
endif()
if(MINGW_PREFIX
   AND NOT EXISTS "${MINGW_PREFIX}/bin/${MINGW_TRIPLE}-windres")
  message(FATAL_ERROR
    "MinGW resource compiler not found: "
    "${MINGW_PREFIX}/bin/${MINGW_TRIPLE}-windres -- check "
    "MINGW_PREFIX and MINGW_TRIPLE.")
endif()
if(NOT MINGW_PREFIX)
  # Drop any cached result: reconfiguring with a different
  # MINGW_TRIPLE reused the previous triple's compiler path
  # and passed this check with the new compiler absent.
  unset(_dk_mingw_gcc CACHE)
  find_program(_dk_mingw_gcc NAMES "${MINGW_TRIPLE}-gcc")
  if(NOT _dk_mingw_gcc)
    message(FATAL_ERROR
      "${MINGW_TRIPLE}-gcc not found on PATH; install MinGW-w64 "
      "or pass -DMINGW_PREFIX=<absolute prefix>.")
  endif()
endif()

if(MINGW_PREFIX)
  set(CMAKE_C_COMPILER "${MINGW_PREFIX}/bin/${MINGW_TRIPLE}-gcc")
  set(CMAKE_RC_COMPILER "${MINGW_PREFIX}/bin/${MINGW_TRIPLE}-windres")
  set(CMAKE_FIND_ROOT_PATH "${MINGW_PREFIX}" "${MINGW_PREFIX}/${MINGW_TRIPLE}")
else()
  set(CMAKE_C_COMPILER "${MINGW_TRIPLE}-gcc")
  set(CMAKE_RC_COMPILER "${MINGW_TRIPLE}-windres")
endif()

# The target environment is the sysroot for library/header lookup;
# programs (e.g. the compiler itself) run on the host.
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
# BOTH (not ONLY): CMAKE_PREFIX_PATH entries -- e.g. the unpacked
# SDL2 dev archive -- must stay searchable for find_package(SDL2
# CONFIG). With ONLY, a prefix path outside the find root is
# re-rooted and the SDL2 config package is not found.
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE BOTH)
