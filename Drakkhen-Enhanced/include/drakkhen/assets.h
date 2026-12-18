/* assets.h -- loaders for the game's data files (palettes, text, font).
 *
 * Portable C11; no SDL types. These sit on top of the BPE loader
 * (bpe.h) and the whole-file reader (drak_read_file in platform.h).
 * All loaders read the user's own original game files at runtime;
 * nothing is redistributed.
 *
 * Formats are documented in include/drakkhen/text.h and in
 * include/drakkhen/README.md. The font format below is new in
 * Stage 2b part 1 -- see the comment on dk_font_t.
 */

#ifndef DRAKKHEN_ASSETS_H
#define DRAKKHEN_ASSETS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "drakkhen/platform.h" /* drak_color */

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ */
/* .AL palettes (GAME.7AL, END.8AL, ...).                              */
/*   768 bytes: 256 entries x (R, G, B), 6-bit values (0..63).          */
/* ------------------------------------------------------------------ */

/* Load a .AL palette file into `out`, scaling each 6-bit channel to
 * 8 bits by bit replication (the platform.h convention). The file
 * must be
 * exactly 768 bytes; returns false otherwise (or on read failure
 * or out of memory), leaving `out` untouched. */
bool dk_load_palette_al(const char *path, drak_color out[256]);

/* ------------------------------------------------------------------ */
/* .XT text files (0.7XT, 1.7XT, 2.7XT).                               */
/*   Big-endian u16 offset table (entry_count = offs[0] / 2), then     */
/*   per entry a 5-byte header (see dk_xt_entry_header_t in text.h)    */
/*   followed by NUL-separated display lines of plain ASCII.           */
/* ------------------------------------------------------------------ */

typedef struct {
    uint8_t *data;   /* whole file image, owned (free with dk_xt_free) */
    size_t len;      /* file size in bytes */
    int entry_count; /* entries in the offset table */
} dk_xt_t;

/* Load and validate a .XT file. Returns false on read failure or if
 * the offset table is malformed (bad count, offsets out of order or
 * past end of file). On failure `out` is left untouched. */
bool dk_xt_load(const char *path, dk_xt_t *out);

/* Release a loaded .XT file. Safe on a zeroed struct. */
void dk_xt_free(dk_xt_t *xt);

/* First display line of entry `index` (NUL-terminated plain ASCII),
 * or NULL if the index is out of range. The pointer stays valid
 * until dk_xt_free; subsequent lines of the same entry follow it,
 * each NUL-terminated (see the header's line_count byte). */
const char *dk_xt_entry(const dk_xt_t *xt, int index);

/* Number of display lines in entry `index` (header byte +1), or -1
 * if the index is out of range. */
int dk_xt_entry_line_count(const dk_xt_t *xt, int index);

/* ------------------------------------------------------------------ */
/* The normal text font (character creator + engine).                  */
/*                                                                     */
/* CONFIRMED (Stage 2b part 1, from the creator decompile + the        */
/* decoded data -- see port/README.md "Font" for the evidence trail):  */
/*                                                                     */
/*   - The font lives in SPOC_VGA.6C0 (a bare .C0 BPE chunk). The      */
/*     creator's main loads filename-table entry 12 ("spoc_vga.6c0"), */
/*     decodes it (56,080 bytes), and copies 614 bytes from the        */
/*     THIRD far pointer of the decoded file's leading pointer table   */
/*     into a 700-byte buffer, then installs it as the font. The       */
/*     engine does the same 614-byte copy. The decoded file's table    */
/*     reads (0x0010, 0x54E0, 0xD8A0, 0x0000), so the font is the      */
/*     blob at decoded offset 0xD8A0 (624 bytes run to end of file;    */
/*     the last 10 are zero padding).                                  */
/*   - 614-byte layout:                                                */
/*       bytes 0-1   u16 0x7F11 (low byte 0x11 feeds the table-        */
/*                            address computation; see below)          */
/*       byte 2      8  -- line height (glyph cell height)             */
/*       byte 3      48 -- bitmap row stride, in bytes                 */
/*       bytes 4-5   0                                                 */
/*       bytes 6-7   u16 0x8801, read byte-swapped as 0x0188 = 392     */
/*       bytes 8..357  glyph bitmaps: 7 rows x 48 bytes, row-planar    */
/*                     (all glyphs' row 0, then all glyphs' row 1,    */
/*                     ...), MSB-first within each byte                */
/*       bytes 358..613  glyph table: 128 u16 entries, one per char    */
/*                     code 0..127, each read byte-swapped: width =    */
/*                     high nibble (0 = space, advance 2 px), bit     */
/*                     offset = low 12 bits into the bitmap            */
/*     The glyph-table address (358) is exactly what the install       */
/*     routine computes: font + swap(bytes 6-7) - 2 * (byte 0) =       */
/*     font + 392 - 34, and 358 + 128*2 = 614 = the font size.         */
/*   - The layout is PROVEN by rendering: with a 48-byte row stride,   */
/*     'H' renders as a textbook H, and 'A', 'B', 'M', 'W', '0',       */
/*     '2', '?', '!', '.', 'g', 'y', 'p' (descenders included) all     */
/*     render correctly.                                               */
/*                                                                     */
/* INFERRED (plausible, not load-bearing for the loader):              */
/*   - Byte 0's low nibble / w0 high byte 0x7F may be a first/last     */
/*     char range; the loader does not depend on it.                   */
/*   - The original draw routine's row count, row-table base and       */
/*     framebuffer offset are 0x1234 immediates patched at runtime     */
/*     (not MZ relocations); the 7-row / 48-byte-stride reading comes  */
/*     from the data, not from those immediates.                       */
/*                                                                     */
/* The same format also describes the 5x5 RUNE font for spell/phial   */
/* names in RESI_VGA.6C0 entry 3 (decoded offset 36208; see DK_RUNE_* */
/* in text.h): header bytes 'A','Y',5,16, table end 88, so the glyph  */
/* table starts at font+88 for 'A' and runs 25 entries.  Stage 2g     */
/* generalised dk_font_t to the header fields (first/last char, row   */
/* count, row stride, table end) after DOSBox comparison showed the   */
/* port drawing spell names in Latin because 2e33:00df rejected the   */
/* rune header.  00df itself only patches 001a's row-count/stride/    */
/* table-base immediates from the header; it does not copy the font.  */
/* ------------------------------------------------------------------ */

#define DK_FONT_SIZE 614u        /* bytes copied by the original */
#define DK_FONT_GLYPH_COUNT 128u /* table entries, char codes 0..127 */
#define DK_FONT_ROWS 7u          /* bitmap rows per glyph */
#define DK_FONT_LINE_HEIGHT 8u   /* header byte 2: cell/line height */
#define DK_FONT_ROW_STRIDE 48u   /* header byte 3: bitmap row stride */
#define DK_FONT_BITMAP_OFF 8u    /* bitmap starts here */
#define DK_FONT_TABLE_OFF 358u   /* glyph table starts here */

typedef struct {
    uint8_t data[DK_FONT_SIZE]; /* owned copy of the font bytes */
    uint16_t len;               /* valid bytes in data */
    uint16_t table_end;         /* swap(header bytes 6-7) */
    uint8_t first;              /* header byte 0: first char code */
    uint8_t last;               /* header byte 1: last char code */
    uint8_t rows;               /* header byte 2: bitmap rows */
    uint8_t stride;             /* header byte 3: row stride bytes */
} dk_font_t;

/* Load the text font from a SPOC_VGA.6C0 file: BPE-decode it, read
 * blob 2 from its leading pointer table, and copy the 614 font
 * bytes. Validates the decoded size, the pointer table, and the
 * font header (line height 8, row stride 48, table offset 358);
 * returns false on any failure (including out of memory),
 * leaving `out` untouched. The same holds for
 * dk_font_from_spoc_decoded / dk_font_from_raw. */
bool dk_font_load_spoc(const char *path, dk_font_t *out);

/* Same extraction from an already-decoded SPOC_VGA image (e.g. one
 * decoded with bpe_load_bare_chunk). */
bool dk_font_from_spoc_decoded(const uint8_t *decoded, size_t len,
                               dk_font_t *out);

/* Validate and copy a RAW font (QUETE.FNT, the resi font table, or
 * the resi rune font): the bytes ARE the font header.  The glyph
 * table entry for char c sits at table_end + 2*(c-first), where
 * table_end = swap(header bytes 6-7); the copy length is
 * table_end + 2*(last-first+1) (614 for QUETE, 138 for runes).
 * This is what 2e33:00df needs.  (dk_font_from_spoc_decoded
 * requires the SPOC pointer-table preamble first; raw fonts have
 * none, so 00df using it silently never installed the font —
 * Stage 2c fix, 2026-11-28.) */
bool dk_font_from_raw(const uint8_t *font, size_t len,
                      dk_font_t *out);

/* Glyph width in pixels for char code `c` (0..127); 0 for space and
 * for out-of-range codes. */
int dk_font_glyph_width(const dk_font_t *font, int c);

/* True if pixel (row, col) of glyph `c` is set. Rows 0..6, columns
 * 0..width-1; anything out of range reads false. */
bool dk_font_glyph_bit(const dk_font_t *font, int c, int row, int col);

#ifdef __cplusplus
}
#endif

#endif /* DRAKKHEN_ASSETS_H */
