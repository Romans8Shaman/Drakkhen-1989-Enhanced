# Vendored SDL2 (Linux build convenience)

The SDL2 prefix itself is **not included in this repo** — only this
README is. Locally it is SDL 2.30.0 headers and library, extracted from the Ubuntu 24.04
(`noble-updates`) packages `libsdl2-dev` and `libsdl2-2.0-0`, so the port
builds on a machine where SDL2 is not installed and there is no root
access. Nothing here is game code or game data; SDL2 is zlib-licensed
open-source software.

Reproduce with (no root needed):

```sh
mkdir /tmp/sdl2dl && cd /tmp/sdl2dl
apt-get download libsdl2-dev libsdl2-2.0-0
for d in *.deb; do dpkg-deb -x "$d" <repo-root>/third_party/sdl2; done
rm -rf <repo-root>/third_party/sdl2/usr/share/doc \
       <repo-root>/third_party/sdl2/usr/share/man
```

The CMake build only uses this prefix as a last resort, after a CMake
config package (vcpkg) and pkg-config. On Windows and macOS this
directory is ignored entirely -- install SDL2 there as described in
the top-level README.md.
