#!/usr/bin/env python3
"""Generate packaging/windows/drakkhen.ico from code.

No external artwork and no original game assets: the icon is a
simple geometric mark (a gold diamond with a red core on a dark
field, evoking a dragon's eye / gem) drawn by the pixel rule
below at 48, 32 and 16 pixels and packed as a classic
BMP-entry .ico, which both MinGW windres and MSVC rc.exe
accept.  Run from anywhere; it writes drakkhen.ico next to
itself.  Re-running it must reproduce the committed file
byte-for-byte.
"""
import pathlib
import struct
import sys

SIZES = (48, 32, 16)
BG = (16, 16, 28, 255)       # dark blue-black field
GOLD = (212, 164, 32, 255)   # outer diamond
RED = (168, 32, 32, 255)     # inner diamond
CORE = (240, 232, 200, 255)  # centre


def pixel(x, y, size):
    """Colour at (x, y) of a size x size icon (origin top-left)."""
    # Normalised diamond distance from the centre: 0 at the
    # centre, 1 at the middle of each edge.
    c = (size - 1) / 2.0
    d = (abs(x - c) + abs(y - c)) / c
    if d <= 0.18:
        return CORE
    if d <= 0.52:
        return RED
    if d <= 0.88:
        return GOLD
    return BG


def bmp_entry(size):
    """One ICO image: BITMAPINFOHEADER + BGRA XOR mask + AND mask."""
    xor = bytearray()
    for y in range(size - 1, -1, -1):  # BMP rows are bottom-up
        for x in range(size):
            r, g, b, a = pixel(x, y, size)
            xor += bytes((b, g, r, a))
    # AND mask: 1 bit per pixel, rows padded to 32 bits; all
    # zero because the XOR mask is fully opaque.
    and_row = ((size + 31) // 32) * 4
    and_mask = bytes(and_row * size)
    header = struct.pack(
        "<IiiHHIIiiII",
        40,            # biSize
        size,          # biWidth
        size * 2,      # biHeight (XOR + AND masks)
        1,             # biPlanes
        32,            # biBitCount
        0,             # biCompression (BI_RGB)
        len(xor) + len(and_mask),
        0, 0, 0, 0,
    )
    return header + bytes(xor) + and_mask


def main():
    images = [bmp_entry(size) for size in SIZES]
    out = bytearray()
    out += struct.pack("<HHH", 0, 1, len(images))  # ICONDIR
    offset = 6 + 16 * len(images)
    for size, image in zip(SIZES, images):
        out += struct.pack(
            "<BBBBHHII",
            size % 256, size % 256, 0, 0,  # w/h, colours, reserved
            1, 32,                          # planes, bit count
            len(image), offset,
        )
        offset += len(image)
    for image in images:
        out += image
    dest = pathlib.Path(__file__).resolve().parent / "drakkhen.ico"
    dest.write_bytes(bytes(out))
    print(f"wrote {dest} ({len(out)} bytes, sizes {SIZES})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
