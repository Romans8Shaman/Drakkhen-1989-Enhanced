/* assets.c -- loaders for the game's data files (palettes, text, font).
 *
 * Portable C11; no SDL types. See assets.h for the format notes and
 * the confirmed-vs-inferred split on the font.
 */

#include "drakkhen/assets.h"

#include <stdlib.h>
#include <string.h>

#include "drakkhen/bpe.h"

/* ------------------------------------------------------------------ */
/* .AL palettes                                                        */
/* ------------------------------------------------------------------ */

bool dk_load_palette_al(const char *path, drak_color out[256]) {
    if (!path || !out)
        return false;
    size_t len = 0;
    uint8_t *raw = drak_read_file(path, &len);
    if (!raw)
        return false;
    /* At least the 256 RGB triples; trailing bytes (a variant
     * release padding the file) are ignored rather than
     * rejecting the whole palette.  Shorter is truncated and
     * still rejected. */
    if (len < 256u * 3u) {
        free(raw);
        return false;
    }
    for (int i = 0; i < 256; i++) {
        /* 6-bit VGA values -> 8-bit, the platform.h convention. */
        out[i].r = drak_vga6_to_8(raw[i * 3 + 0]);
        out[i].g = drak_vga6_to_8(raw[i * 3 + 1]);
        out[i].b = drak_vga6_to_8(raw[i * 3 + 2]);
    }
    free(raw);
    return true;
}

/* ------------------------------------------------------------------ */
/* .XT text files                                                      */
/* ------------------------------------------------------------------ */

static uint16_t read_be16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

bool dk_xt_load(const char *path, dk_xt_t *out) {
    if (!path || !out)
        return false;
    size_t len = 0;
    uint8_t *data = drak_read_file(path, &len);
    if (!data)
        return false;
    if (len < 2) {
        free(data);
        return false;
    }
    /* The first table entry doubles as the header length, so the
     * entry count is offs[0] / 2 (see text.h). */
    uint16_t header_len = read_be16(data);
    if (header_len < 2 || (header_len & 1) != 0 ||
        (size_t)header_len > len) {
        free(data);
        return false;
    }
    int count = (int)header_len / 2;
    /* Every offset must sit inside the file, at or after the header,
     * and the table must be non-decreasing. */
    uint16_t prev = header_len;
    for (int i = 0; i < count; i++) {
        uint16_t off = read_be16(data + (size_t)i * 2);
        if (off < header_len || (size_t)off > len || off < prev) {
            free(data);
            return false;
        }
        prev = off;
    }
    /* Every entry with a 5-byte header must contain a NUL in its
     * line area: dk_xt_entry hands out a C string into the file
     * image, so an unterminated (corrupt/truncated) entry would
     * read past the allocation in strlen (fuzz).  The
     * shipped files' lines are all NUL-separated. */
    for (int i = 0; i < count; i++) {
        size_t start = read_be16(data + (size_t)i * 2);
        size_t end = (i + 1 < count)
                         ? read_be16(data + (size_t)(i + 1) * 2)
                         : len;
        if (end - start >= 5 &&
            !memchr(data + start + 5, '\0', end - start - 5)) {
            free(data);
            return false;
        }
    }
    out->data = data;
    out->len = len;
    out->entry_count = count;
    return true;
}

void dk_xt_free(dk_xt_t *xt) {
    if (!xt)
        return;
    free(xt->data);
    xt->data = NULL;
    xt->len = 0;
    xt->entry_count = 0;
}

/* Byte range of entry `index`: [start, end). Returns false if the
 * index is out of range. */
static bool xt_entry_range(const dk_xt_t *xt, int index,
                           size_t *start, size_t *end) {
    if (!xt || !xt->data || index < 0 || index >= xt->entry_count)
        return false;
    /* A corrupt/hand-built struct whose entry_count
     * overstates the offset table must not read past the image
     * (dk_xt_load guarantees count*2 <= len; the accessor now
     * re-checks instead of trusting the struct). */
    if ((size_t)xt->entry_count > xt->len / 2u)
        return false;
    size_t s = read_be16(xt->data + (size_t)index * 2);
    size_t e = (index + 1 < xt->entry_count)
                   ? read_be16(xt->data + (size_t)(index + 1) * 2)
                   : xt->len;
    if (s > e || e > xt->len)
        return false;
    *start = s;
    *end = e;
    return true;
}

const char *dk_xt_entry(const dk_xt_t *xt, int index) {
    size_t start, end;
    if (!xt_entry_range(xt, index, &start, &end))
        return NULL;
    /* The first display line follows the 5-byte entry header. The
     * file's lines are NUL-separated, so it is NUL-terminated; the
     * header byte +1 gives the line count. */
    if (start + 5 > end)
        return NULL;
    /* The handed-out C string must be NUL-terminated
     * inside this entry even if the image was mutated after
     * dk_xt_load validated it. */
    if (!memchr(xt->data + start + 5, '\0', end - start - 5))
        return NULL;
    return (const char *)(xt->data + start + 5);
}

int dk_xt_entry_line_count(const dk_xt_t *xt, int index) {
    size_t start, end;
    if (!xt_entry_range(xt, index, &start, &end))
        return -1;
    if (start + 5 > end)
        return -1;
    return xt->data[start + 1];
}

/* ------------------------------------------------------------------ */
/* The text font (SPOC_VGA.6C0, decoded blob 2)                        */
/* ------------------------------------------------------------------ */

/* The decoded SPOC file starts with a far-pointer table: the first
 * u16 (16) is the table size in bytes, so 4 entries of (u16 offset,
 * u16 segment). The font is entry 2. */
#define DK_SPOC_TABLE_BYTES 16u
#define DK_SPOC_FONT_BLOB 2u

static uint16_t read_le16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

/* Font header (2e33:00df): byte 0 = first char, byte 1 = last
 * char, byte 2 = bitmap rows, byte 3 = row stride, bytes 6-7
 * byte-swapped = table_end.  The glyph-table entry for char c is
 * at font + table_end + 2*(c-first) (00df computes the table base
 * as font + table_end - 2*first).  QUETE: first 0x11, last 0x7F,
 * rows 8, stride 48, table_end 392, copy length 614.  Rune font:
 * first 'A', last 'Y', rows 5, stride 16, table_end 88, copy
 * length 138. */
static bool font_parse_header(const uint8_t *font, size_t len,
                              dk_font_t *out)
{
    size_t need;
    uint8_t first, last, rows, stride;
    uint16_t table_end;
    if (!font || !out || len < DK_FONT_BITMAP_OFF)
        return false;
    if (font[0] > font[1] || font[2] == 0 || font[2] > 16 ||
        font[3] == 0)
        return false;
    first = font[0];
    last = font[1];
    rows = font[2];
    stride = font[3];
    table_end = (uint16_t)(((uint16_t)font[6] << 8) | font[7]);
    if (table_end < DK_FONT_BITMAP_OFF + (size_t)rows * stride)
        return false;
    need = (size_t)table_end + 2u * ((size_t)last - first + 1u);
    if (need > len || need > DK_FONT_SIZE)
        return false;
    memset(out->data, 0, sizeof(out->data));
    memcpy(out->data, font, need);
    out->len = (uint16_t)need;
    out->table_end = table_end;
    out->first = first;
    out->last = last;
    out->rows = rows;
    out->stride = stride;
    return true;
}

bool dk_font_from_raw(const uint8_t *font, size_t len,
                      dk_font_t *out)
{
    return font_parse_header(font, len, out);
}

bool dk_font_from_spoc_decoded(const uint8_t *decoded, size_t len,
                               dk_font_t *out) {
    if (!decoded || len < DK_SPOC_TABLE_BYTES)
        return false;
    /* Table size word: 16 bytes = 4 far pointers. */
    if (read_le16(decoded) != DK_SPOC_TABLE_BYTES)
        return false;
    /* Font blob offset = entry 2's offset word. (The segment words
     * are zero on disk; the original relocates them to the buffer's
     * segment at load time.) */
    uint16_t font_off =
        read_le16(decoded + DK_SPOC_FONT_BLOB * 4u);
    if ((size_t)font_off >= len)
        return false;
    return dk_font_from_raw(decoded + font_off, len - font_off, out);
}

bool dk_font_load_spoc(const char *path, dk_font_t *out) {
    if (!path || !out)
        return false;
    size_t len = 0;
    uint8_t *decoded = bpe_load_bare_chunk(path, &len, NULL);
    if (!decoded)
        return false;
    bool ok = dk_font_from_spoc_decoded(decoded, len, out);
    free(decoded);
    return ok;
}

/* One glyph-table entry, byte-swapped: width = high nibble, bit
 * offset = low 12 bits.  Entry address follows 00df's table base
 * (font + table_end - 2*first) plus 2*c. */
static uint16_t font_table_entry(const dk_font_t *font, int c) {
    size_t off = (size_t)font->table_end +
                 2u * (size_t)(c - (int)font->first);
    const uint8_t *p;
    /* A corrupt/hand-built font (table_end/len past
     * the fixed data array) must not read outside it; parsed
     * fonts always satisfy off + 2 <= len <= DK_FONT_SIZE. */
    if (off + 2u > (size_t)font->len || off + 2u > DK_FONT_SIZE)
        return 0;
    p = font->data + off;
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

int dk_font_glyph_width(const dk_font_t *font, int c) {
    if (!font || font->len == 0 || c < (int)font->first ||
        c > (int)font->last)
        return 0;
    return (int)(font_table_entry(font, c) >> 12);
}

bool dk_font_glyph_bit(const dk_font_t *font, int c, int row, int col) {
    if (!font || font->len == 0 || c < (int)font->first ||
        c > (int)font->last || row < 0 || row >= (int)font->rows ||
        col < 0)
        return false;
    uint16_t e = font_table_entry(font, c);
    int width = (int)(e >> 12);
    if (col >= width)
        return false;
    /* Row-planar bitmap, MSB-first: glyph row r starts at bit
     * (bit_offset + r * stride_bits). */
    size_t bit = (size_t)(e & 0x0FFFu) +
                 (size_t)row * ((size_t)font->stride * 8u) +
                 (size_t)col;
    size_t byte = DK_FONT_BITMAP_OFF + bit / 8u;
    if (byte >= font->len || byte >= DK_FONT_SIZE)
        return false; /* Cap a corrupt len at the array */
    return (font->data[byte] >> (7u - (bit % 8u)) & 1u) != 0;
}
