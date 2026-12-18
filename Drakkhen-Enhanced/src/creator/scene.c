/* scene.c -- the packed scene-data decoder (15e5:01b8).
 *
 * This is the portrait "materialize" effect used by the stat-roll
 * animation (0ba4): each frame it decodes a portrait sprite into a
 * one-sprite blob whose sprite 0 is a progressively revealed version
 * of the portrait -- fewer rows and fewer pixels per row in early
 * frames, filling in over 15 frames.  The caller draws sprite 0 of
 * the produced blob, sliding it in from the upper right.
 *
 * The Ghidra decompile of this function is garbled (unrecovered
 * jump table at 15e5:0156), so this port is written from the
 * disassembly (unpacked/DRAKM.00.bin, file offset 0x6A08) and the
 * three tables that drive it:
 *
 *   - frame masks at 15e5:0174 (16 u16): which rows are drawn at
 *     each frame.  Frame f's mask has f+1 bits set (f = 0..14);
 *     frame 15's mask (0x0001) is never used by the creator.
 *   - row masks at 15e5:0192 (16 u16): 1 << (row & 0xF).
 *   - the jump table at 15e5:0156 (16 u16): one decimation pattern
 *     per frame.  Each pattern copies frame+1 pixels out of every
 *     16-pixel block of a row, compacted to the front of the row.
 *     The kept column offsets per block (decoded from the 16 jump
 *     targets at file offsets 0x6C2E..0x6D3D) are:
 *
 *       frame  0: {6}
 *       frame  1: {6,14}
 *       frame  2: {4,9,14}
 *       frame  3: {2,6,10,14}
 *       frame  4: {1,4,8,11,14}
 *       frame  5: {0,3,6,9,11,13}
 *       frame  6: {0,2,4,6,9,11,13}
 *       frame  7: {0,2,4,6,8,10,12,14}
 *       frame  8: {0,2,4,6,8,9,11,12,14}
 *       frame  9: {0,1,3,5,6,8,9,11,12,14}
 *       frame 10: {1,2,4,5,6,8,9,10,12,13,14}
 *       frame 11: {0,1,2,4,5,6,8,9,10,12,13,14}
 *       frame 12: {0,1,2,3,4,5,6,8,9,10,12,13,14}
 *       frame 13: {0,1,2,3,4,5,6,8,9,10,11,12,13,14}
 *       frame 14: {0,1,2,3,4,5,6,8,9,10,11,12,13,14,15}
 *
 * The output blob is: [u32 6] (table entry 0, so sprite 0's header
 * sits at offset 4) [u16 flags = 0] [u8 partial width in 16px
 * blocks] [u8 height = number of rows actually drawn, patched in
 * at the end] [RLE rows in the 1558:018e sprite format].
 *
 * The partial width grows with the frame: partial_blocks =
 * ((frame+1) * wblocks + 15) >> 4 (for a 32-wide portrait: 16px
 * for frames 0..7, 32px for frames 8..14).
 *
 * The row test uses the REMAINING row count (height, height-1, ...,
 * 1), not the row index: row i (0-based, top first) is drawn iff
 * frame_mask has bit ((height - i) & 0xF) set.
 *
 * The RLE encoder is a direct translation of the disassembly,
 * including its literal-scan off-by-one: when a literal run
 * extends exactly to the end of the scanned row, the unconditional
 * repnz-scas correction undershoots by one pixel, the last pixel
 * is lost, and the trailing skip comes out as 1 instead of 0
 * (shifting the following rows one pixel right).  That can only
 * happen when the kept pixels exactly fill the partial width
 * (frame 7 for a 32-wide portrait) AND the row's kept pixels are
 * all nonzero -- a one-frame cosmetic glitch in the original,
 * reproduced here rather than "fixed".
 */

#include "creator_state.h"

#include <string.h>

/* Frame masks (15e5:0174). */
static const uint16_t dk_scene_frame_masks[16] = {
    0x0200, 0x0202, 0x0842, 0x2222, 0x4892, 0x9254, 0xCC54, 0xAAAA,
    0xAADA, 0xD6DA, 0x6EEE, 0xEEEE, 0xFEEE, 0xFEFE, 0xFEFF, 0x0001
};

/* Kept column offsets within each 16-pixel block, per frame
 * (decoded from the 15e5:0156 jump targets).  Frame f keeps f+1
 * pixels per block. */
static const uint8_t dk_scene_keep[15][15] = {
    { 6 },
    { 6, 14 },
    { 4, 9, 14 },
    { 2, 6, 10, 14 },
    { 1, 4, 8, 11, 14 },
    { 0, 3, 6, 9, 11, 13 },
    { 0, 2, 4, 6, 9, 11, 13 },
    { 0, 2, 4, 6, 8, 10, 12, 14 },
    { 0, 2, 4, 6, 8, 9, 11, 12, 14 },
    { 0, 1, 3, 5, 6, 8, 9, 11, 12, 14 },
    { 1, 2, 4, 5, 6, 8, 9, 10, 12, 13, 14 },
    { 0, 1, 2, 4, 5, 6, 8, 9, 10, 12, 13, 14 },
    { 0, 1, 2, 3, 4, 5, 6, 8, 9, 10, 12, 13, 14 },
    { 0, 1, 2, 3, 4, 5, 6, 8, 9, 10, 11, 12, 13, 14 },
    { 0, 1, 2, 3, 4, 5, 6, 8, 9, 10, 11, 12, 13, 14, 15 }
};

/* Decode one sprite-format row from *src (advanced past the row)
 * into row[] (width pixels, zero-filled for skips). */
static void decode_row(const uint8_t **src, const uint8_t *end,
                       uint8_t *row, size_t width)
{
    const uint8_t *p = *src;
    size_t x = 0;
    int runs, i;

    memset(row, 0, width);
    if (p >= end)
        return;
    runs = *p++;
    for (i = 0; i < runs && p < end; i++) {
        uint8_t skip = *p++;
        uint16_t count;
        size_t lit, j;
        if ((size_t)(end - p) < 2)
            break;
        count = (uint16_t)(p[0] | (p[1] << 8));
        p += 2;
        x += skip;
        lit = (size_t)(count & 0xFF) * 4 + (count >> 8);
        for (j = 0; j < lit && p < end; j++) {
            if (x < width)
                row[x] = *p;
            p++;
            x++;
        }
    }
    if (p < end)
        p++; /* trailing skip byte */
    *src = p;
}

/* Skip one sprite-format row in *src (advance past it). */
static void skip_row(const uint8_t **src, const uint8_t *end)
{
    const uint8_t *p = *src;
    int runs, i;

    if (p >= end)
        return;
    runs = *p++;
    for (i = 0; i < runs && p < end; i++) {
        uint16_t count;
        size_t lit;
        p++; /* skip byte */
        if ((size_t)(end - p) < 2)
            break;
        count = (uint16_t)(p[0] | (p[1] << 8));
        p += 2;
        lit = (size_t)(count & 0xFF) * 4 + (count >> 8);
        p = (lit > (size_t)(end - p)) ? end : p + lit;
    }
    if (p < end)
        p++; /* trailing skip byte */
    *src = p;
}

/* Encode one row (width pixels, from row[]) into the output at
 * out[off..], in the 1558:018e sprite format.  Returns the new
 * write offset.  This is a direct translation of the encoder at
 * file offsets 0x6B31..0x6C09: the scans simulate repz/repnz scas
 * exactly (each comparison advances the scan position, even the
 * failing one), including the literal-scan off-by-one described
 * in the header comment. */
static size_t encode_row(uint8_t *out, size_t out_len, size_t off,
                         const uint8_t *row, size_t width)
{
    size_t count_pos = off; /* reserved run-count byte */
    size_t w = off + 1;
    size_t i = 0;           /* scan position in the row (di) */
    size_t remaining = width; /* pixels left to scan (cx) */
    unsigned runs = 0;      /* run count (dl) */

    if (w >= out_len)
        return off;
    for (;;) {
        size_t start, scanned;
        /* Scan leading zeros (repz scas: each comparison
         * advances i, even the failing one). */
        start = i;
        while (remaining > 0) {
            uint8_t v = row[i];
            i++;
            remaining--;
            if (v != 0)
                break;
        }
        scanned = i - start;
        if (remaining == 0) {
            /* All remaining pixels consumed: trailing skip. */
            if (runs == 0) {
                /* All-zero row: a dummy [skip 0][count 0] run. */
                if (w + 3 > out_len)
                    break;
                out[w++] = 0;
                out[w++] = 0;
                out[w++] = 0;
                runs++;
            }
            if (w >= out_len)
                break;
            out[w++] = (uint8_t)scanned;
            break;
        }
        /* A nonzero was found: the overshoot correction (dec bx,
         * dec di, inc cx) backs up to it. */
        scanned--;
        i--;
        remaining++;
        /* Write the skip byte. */
        if (w >= out_len)
            break;
        out[w++] = (uint8_t)scanned;
        /* Scan the literal run (repnz scas). */
        start = i;
        while (remaining > 0) {
            uint8_t v = row[i];
            i++;
            remaining--;
            if (v == 0)
                break;
        }
        scanned = i - start;
        /* Unconditional overshoot correction: if the run hit the
         * end of the row this undershoots by one pixel, and the
         * next iteration emits the trailing skip of 1 (the last
         * pixel is lost) -- the original's off-by-one, kept. */
        scanned--;
        i--;
        remaining++;
        {
            size_t lit = scanned;
            /* Count encoding: low byte = lit/4, high = lit%4
             * (the ror/shr sequence at 0x6B5B..0x6B6B). */
            uint16_t count = (uint16_t)((lit >> 2) | ((lit & 3) << 8));
            size_t j;
            if (w + 2 > out_len)
                break;
            out[w++] = (uint8_t)(count & 0xFF);
            out[w++] = (uint8_t)(count >> 8);
            for (j = 0; j < lit && w < out_len; j++)
                out[w++] = row[start + j];
            runs++;
        }
        /* The correction guarantees remaining >= 1, so the loop
         * always continues to the zero-scan; the row always ends
         * with a trailing skip byte. */
    }
    out[count_pos] = (uint8_t)runs;
    return w;
}

unsigned dk_creator_scene_decode(int item, int frame,
                                 const uint8_t *blob, size_t blob_len,
                                 uint8_t *out, size_t out_len)
{
    const uint8_t *hdr;
    const uint8_t *src;
    const uint8_t *end;
    uint32_t entry;
    unsigned wblocks, height, partial_blocks, partial_px;
    unsigned rows_drawn = 0;
    unsigned remaining_rows;
    size_t w;
    /* Scratch row: the decoded row (max 320 px) + 16 zero bytes
     * of tail padding, mirroring the original's rep stos. */
    uint8_t row[320 + 32];
    uint8_t decimated[320 + 32];

    if (!blob || !out || out_len < 8 || frame < 0 || frame > 14)
        return 0;
    if (item < 0 || item == 2147483647 || ((size_t)item + 1) * 4 > blob_len)
        return 0;
    entry = (uint32_t)blob[item * 4] |
            ((uint32_t)blob[item * 4 + 1] << 8) |
            ((uint32_t)blob[item * 4 + 2] << 16) |
            ((uint32_t)blob[item * 4 + 3] << 24);
    if (entry < 2 || (uint64_t)entry - 2 + 4 > blob_len)
        return 0;
    hdr = blob + entry - 2;
    wblocks = hdr[2];
    height = hdr[3];
    if (wblocks == 0 || height == 0 || wblocks * 16 > 320)
        return 0;
    src = hdr + 4;
    end = blob + blob_len;

    partial_blocks = ((unsigned)(frame + 1) * wblocks + 15) >> 4;
    partial_px = partial_blocks * 16;

    /* Output blob header: [u32 6][u16 flags][u8 partial blocks]
     * [u8 height, patched at the end]. */
    out[0] = 6;
    out[1] = 0;
    out[2] = 0;
    out[3] = 0;
    out[4] = 0;
    out[5] = 0;
    out[6] = (uint8_t)partial_blocks;
    out[7] = 0;
    w = 8;

    for (remaining_rows = height; remaining_rows > 0; remaining_rows--) {
        if ((dk_scene_frame_masks[frame] &
             (uint16_t)(1u << (remaining_rows & 0xF))) != 0) {
            size_t kept = 0, b, k;
            /* Active row: decode, decimate, encode. */
            decode_row(&src, end, row, wblocks * 16);
            memset(decimated, 0, sizeof(decimated));
            for (b = 0; b < wblocks; b++) {
                for (k = 0; k < (size_t)(frame + 1); k++) {
                    decimated[kept++] =
                        row[b * 16 + dk_scene_keep[frame][k]];
                }
            }
            /* The rep stos: 16 zero bytes after the kept pixels
             * (decimated[] is already zero-filled). */
            w = encode_row(out, out_len, w, decimated, partial_px);
            rows_drawn++;
        } else {
            /* Inactive row: skip it in the source. */
            skip_row(&src, end);
        }
    }

    out[7] = (uint8_t)rows_drawn;
    return (unsigned)(w & 0xF);
}
