/* renderer_game.c -- the Drakkhen engine renderer's 40 CSV game
 * functions ().
 *
 * Everything that draws at the game level: bevelled boxes, message
 * text, record sprite draws (1564), the sprite-draw dispatcher
 * (0af3), the scene/sprite draw (0f5e), lightning/sparkle effects
 * (1e21), monster sprite ticks (1f9d), particles and rain (22db),
 * grid/map draws (2435, 1c82), and the 3D scene (29f7:039e/0531/
 * 087c/08f8). The low-level primitives live in renderer.c.
 *
 * Conventions: C11, -Wall -Wextra -Werror. Every ported function
 * carries its original segment:offset in a comment. DGROUP access
 * ONLY through dk_engine_state_t fields (passed as `st`) or, where
 * no named field exists, through the dk_eng_rd_u16 / dk_eng_dgroup_ptr
 * helpers (world.c precedent). The engine never seeds its RNG:
 * random(n) is dk_eng_rand_n(n) (FUN_2429_000f). Original quirks
 * and bugs are preserved and marked with a comment.
 *
 * Cross-subsystem calls are declared in renderer.h ("Cross-
 * subsystem dependencies"); the real definitions come from their
 * owning subsystems at integration (the test file stubs them).
 * The 2c92:0006 raw file loader is implemented in
 * renderer_file_loader.c and 2c28:000f in renderer_loader.c
 * (this comment previously called 2c92 unidentified).  The BPE chunk
 * loads this file needs (0f5e's background, 11ec's travel image)
 * are done by the static helpers below; filename case is
 * resolved centrally by drak_read_file (files.c).
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "drakkhen/bpe.h"
#include "drakkhen/platform.h"
#include "drakkhen/text.h"
#include "drakkhen/types.h"
#include "renderer.h"
#include "renderer_internal.h"

/* ------------------------------------------------------------------ */
/* Static helpers                                                     */
/* ------------------------------------------------------------------ */

/* Join game_dir + name into `out` (world.c's join_game_path). */
static bool rend_join_path(char *out, size_t out_len,
                           const char *game_dir, const char *name)
{
    size_t dir_len, name_len, slash;
    if (!game_dir || !name)
        return false;
    /* The name comes from a DGROUP far pointer
     * (corrupt state / crafted data can point it at any
     * string); game files are flat basenames, so a name
     * containing a separator or drive colon -- e.g.
     * "../secret" -- must not escape the game directory,
     * matching the other renderer loaders. */
    if (!name[0] || strcmp(name, ".") == 0 ||
        strcmp(name, "..") == 0 || strchr(name, '/'))
        return false;
#ifdef _WIN32
    /* Backslash/colon are separator/drive syntax only on
     * Windows; on POSIX they are legal filename characters. */
    if (strchr(name, '\\') || strchr(name, ':'))
        return false;
#endif
    dir_len = strlen(game_dir);
    name_len = strlen(name);
    slash = (dir_len == 0 || game_dir[dir_len - 1] == '/'
#ifdef _WIN32
             || game_dir[dir_len - 1] == '\\'
#endif
             ) ? 0 : 1;
    if (dir_len + slash + name_len + 1 > out_len)
        return false;
    memcpy(out, game_dir, dir_len);
    if (slash)
        out[dir_len] = '/';
    memcpy(out + dir_len + slash, name, name_len + 1);
    return true;
}

/* Read a game file (case resolved by drak_read_file).
 * Returns a malloc'd file image, or NULL. */
static uint8_t *rend_load_game_file(const char *game_dir,
                                    const char *name, size_t *out_len)
{
    char path[DRAK_PATH_MAX];

    if (!game_dir || !name)
        return NULL;
    if (!rend_join_path(path, sizeof(path), game_dir, name))
        return NULL;
    return drak_read_file(path, out_len);
}

/* Resolve a filename far pointer (an entry of the filename table)
 * to the C string it names, copied bounded into `out` (
 * an unterminated string must not strlen past its resolved
 * end). The strings live in DGROUP. */
static bool rend_name_cstr(dk_engine_state_t *st, dk_farptr_t name_fp,
                           char *out, size_t out_len)
{
    return dk_eng_resolve_farptr_cstr(st, name_fp, out, out_len);
}

/* Clamp a draw coordinate to a range that is still far
 * off-screen: the sprite/line primitives clip to the screen,
 * so this changes no visible pixel, and the offset
 * arithmetic in the callers below (x + 14, y - height,
 * base + coord) cannot overflow int for extreme inputs. */
static int rend_clamp_coord(int v)
{
    if (v > 100000)
        return 100000;
    if (v < -100000)
        return -100000;
    return v;
}

/* Load and BPE-decode chunk `chunk` of the container file named by
 * `name_fp`. Returns a malloc'd decoded chunk, or NULL. (The
 * 2951:000a shape; the shared loader should replace this.) */
static uint8_t *rend_load_chunk_alloc(dk_engine_state_t *st,
                                      const char *game_dir,
                                      dk_farptr_t name_fp, int chunk,
                                      size_t *out_len)
{
    char name[256];
    uint8_t *file;
    size_t file_len = 0;
    uint8_t *decoded;

    if (!rend_name_cstr(st, name_fp, name, sizeof(name)))
        return NULL;
    file = rend_load_game_file(game_dir, name, &file_len);
    if (!file)
        return NULL;
    decoded = bpe_container_decode_chunk(file, file_len, chunk,
                                         out_len, NULL);
    free(file);
    return decoded;
}

/* Decode chunk `chunk` of the container file named by `name_fp`
 * into the existing buffer `dst` (at most `dst_len` bytes). (The
 * 2951:01f6 shape; the shared loader should replace this.) */
static void rend_load_chunk_into(dk_engine_state_t *st,
                                 const char *game_dir,
                                 dk_farptr_t name_fp, int chunk,
                                 uint8_t *dst, size_t dst_len)
{
    uint8_t *decoded;
    size_t len = 0;

    if (!dst || dst_len == 0)
        return;
    decoded = rend_load_chunk_alloc(st, game_dir, name_fp, chunk,
                                    &len);
    if (!decoded)
        return;
    if (len > dst_len)
        len = dst_len;
    memcpy(dst, decoded, len);
    free(decoded);
}

/* The filename table's entry `idx` (a far pointer to the filename
 * string). The table pointer is st->filename_table_ptr (-> DS:1A30);
 * falls back to st->filename_table_1 when it does not resolve. */
static dk_farptr_t rend_filename_entry(dk_engine_state_t *st, int idx)
{
    const uint8_t *tbl;
    dk_farptr_t fp;
    fp.offset = 0;
    fp.segment = 0;
    if (idx < 0 || idx >= (int)DK_FILENAME_COUNT)
        return fp;
    {
        size_t room = 0;
        tbl = dk_eng_resolve_farptr_c_len(st,
                                          st->filename_table_ptr,
                                          &room);
        if (tbl && (size_t)idx * 4 + 4 > room)
            return fp; /* Entry must lie in the table */
    }
    if (!tbl)
        tbl = (const uint8_t *)&st->filename_table_1;
    return dk_eng_farptr_from_bytes(tbl + (size_t)idx * 4);
}

/* The flags word at DGROUP 0x030A (save_globals.unk_30a plus
 * save_globals.unk_30b[0]); no named u16 field spans it. */
static uint16_t rend_flags_word(const dk_engine_state_t *st)
{
    return dk_eng_rd_u16(st, 0x030Au);
}

/* Read a far pointer out of 4 DGROUP bytes at `off`. */
static dk_farptr_t rend_farptr_dgroup(const dk_engine_state_t *st,
                                      uint16_t off)
{
    const uint8_t *p =
        (const uint8_t *)dk_eng_dgroup_ptr_c(st, off);
    dk_farptr_t fp;
    fp.offset = 0;
    fp.segment = 0;
    if (p)
        fp = dk_eng_farptr_from_bytes(p);
    return fp;
}

/* The clip-rect store at DGROUP 0x698C (st->unk_698c): entries of
 * 4 int16s (x1, x0, y1, y0) plus a -1 terminator, written by
 * 1564:0af3. At most 100 entries fit before the region ends. */
#define REND_CLIP_MAX 100

static int16_t rend_clip_get(const dk_engine_state_t *st, int entry,
                             int word)
{
    return dk_eng_rd_i16(st, (uint16_t)(0x698Cu + (entry * 4 + word) * 2));
}

static void rend_clip_set(dk_engine_state_t *st, int entry, int word,
                          int16_t v)
{
    dk_eng_wr_u16(st, (uint16_t)(0x698Cu + (entry * 4 + word) * 2),
                  (uint16_t)v);
}

/* The sorted draw list at DGROUP 0x67D4 (st->scratch_record,
 * reused as a u16 array by 1564:0aa6/0af3): entries of 2 u16s
 * (sort key, flags). */
static uint16_t rend_sort_key(const dk_engine_state_t *st, int i)
{
    return dk_eng_rd_u16(st, (uint16_t)(0x67D4u + (size_t)i * 4));
}

static uint16_t rend_sort_flags(const dk_engine_state_t *st, int i)
{
    return dk_eng_rd_u16(st, (uint16_t)(0x67D6u + (size_t)i * 4));
}

/* Draw one NPC sprite-list entry (the body shared by 0af3's two
 * loops): walk the clip store from entry 0, set the clip rect
 * from each entry, then draw the sprite (mode, x, y) via 08ff
 * when bit 0x1000 is clear. The original draws the sprite once
 * per clip entry (the clip restricts it each time); that is
 * preserved. */
static void rend_draw_npc_entry(dk_engine_state_t *st, uint16_t mode,
                                int x, int y)
{
    int e;
    for (e = 0; e < REND_CLIP_MAX; e++) {
        int16_t x1 = rend_clip_get(st, e, 0);
        int16_t x0, y1, y0;
        if (x1 == -1)
            break;
        x0 = rend_clip_get(st, e, 1);
        y1 = rend_clip_get(st, e, 2);
        y0 = rend_clip_get(st, e, 3);
        dk_eng_FUN_2ca0_016a((int)x0, (int)x1);
        dk_eng_FUN_2ca0_017d((int)y0, (int)y1);
        if ((mode & 0x1000u) == 0)
            dk_eng_FUN_1564_08ff(st, (int)mode, x, y);
    }
}

/* ------------------------------------------------------------------ */
/* Small DGROUP byte read (no named field exists)                     */
/* ------------------------------------------------------------------ */

static uint8_t rend_rd_u8(const dk_engine_state_t *st, uint16_t off)
{
    const uint8_t *p =
        (const uint8_t *)dk_eng_dgroup_ptr_c(st, off);
    return p ? *p : 0;
}

/* The NPC block for ui_char_flag, bounded.  The flag is
 * a save/zone byte and npc_record_ptrs has 32 entries, so a value
 * >= 32 must not index it; and the sprite/rect walks in 0af3/0f5e
 * must stop at the registered blob's remaining length (or the
 * DGROUP remainder for a DGROUP-resident block) instead of
 * walking to a terminator that a truncated chunk may not have.
 * Returns NULL (no NPC block) when the flag is out of range, the
 * pointer does not resolve, or fewer than the 6 header bytes
 * remain. */
static const uint8_t *rend_npc_block(dk_engine_state_t *st,
                                     size_t *rem_out)
{
    dk_farptr_t fp;
    const uint8_t *blk;
    size_t rem;
    *rem_out = 0;
    if (st->ui_char_flag >= 32)
        return NULL;
    fp = st->npc_record_ptrs[st->ui_char_flag];
    if (fp.segment == 0xA000u)
        return NULL; /* VGA was room-0/rejected before  */
    blk = dk_eng_resolve_farptr_c_len(st, fp, &rem);
    if (!blk || rem < 6)
        return NULL;
    *rem_out = rem;
    return blk;
}

/* ------------------------------------------------------------------ */
/* 13ad                                                               */
/* ------------------------------------------------------------------ */

/* 13ad:0118 -- bevelled box: fill colour 0x0E, left+bottom lines
 * colour 0x0D, top+right lines colour 1. */
void dk_eng_FUN_13ad_0118(dk_engine_state_t *st, int x0, int y0,
                          int x1, int y1)
{
    (void)st;
    dk_eng_FUN_2d24_000a(x0, y0, x1, y1, 0x0E);
    dk_eng_FUN_2cf6_0004(x0, y0, x0, y1, 0x0D);
    dk_eng_FUN_2cf6_0004(x0, y1, x1, y1, 0x0D);
    dk_eng_FUN_2cf6_0004(x0, y0, x1, y0, 1);
    dk_eng_FUN_2cf6_0004(x1, y0, x1, y1, 1);
}

/* 13ad:048e -- draw message-table entry `msg_index` at (x, y) on
 * the VISIBLE page. The text is the far pointer at DGROUP
 * 0x05A8 + index*4 (st->unk_05a8, 10 far pointers); NULL-guarded.
 * The original's visible page IS the screen, so the
 * text is visible at once; the port's present copies only the
 * draw buffer to the display, so text drawn only to the visible
 * buffer never reaches the screen (the 04f8 dialog text was
 * invisible). Draw it to the visible buffer (the original's
 * behaviour, kept) AND to the current draw target, so the next
 * present shows it alongside the dialog box (which already
 * draws to the target). */
void dk_eng_FUN_13ad_048e(dk_engine_state_t *st, int x, int y,
                          int msg_index)
{
    dk_farptr_t text_fp;
    const char *text;
    size_t text_len = 0;
    uint8_t *target;
    if (!st || msg_index < 0 || msg_index > 9)
        return;
    text_fp = rend_farptr_dgroup(
        st, (uint16_t)(0x5A8u + (uint16_t)msg_index * 4));
    text = (const char *)dk_eng_resolve_farptr_c_len(st, text_fp,
                                                     &text_len);
    if (!text)
        return;
    dk_eng_FUN_2e33_001a_len(x, y, dk_eng_renderer_visible_buffer(),
                             text, text_len);
    target = dk_eng_renderer_target();
    if (target && target != dk_eng_renderer_visible_buffer())
        dk_eng_FUN_2e33_001a_len(x, y, target, text, text_len);
}

/* ------------------------------------------------------------------ */
/* 1564                                                               */
/* ------------------------------------------------------------------ */

/* 1564:013f -- random sprite flashes: iterate the 6-byte entries
 * of st->unk_59f8 (count st->unk_1d0e); per entry, if random(2)
 * == 0, blit mode = u16 at entry+2 at (byte at entry+0 + 0x40,
 * byte at entry+1 + 3) from st->unk_67a2. (The x read: the
 * decompile's `*local_6` is ambiguous between a byte and a u16
 * read; the byte read is used because 0f5e stores x and y as
 * separate bytes in the same slots -- see NOTES.md. The loop is
 * capped at the table's 8 entries.) */
void dk_eng_FUN_1564_013f(dk_engine_state_t *st)
{
    int i;
    int count;
    if (!st)
        return;
    count = (int)st->unk_1d0e;
    if (count > 8)
        count = 8;
    for (i = 0; i < count; i++) {
        const uint8_t *e = st->unk_59f8 + (size_t)i * 6;
        if (dk_eng_rand_n(2) == 0) {
            int mode = (int)dk_eng_read_u16(e + 2);
            int x = (int)e[0] + 0x40;
            int y = (int)e[1] + 3;
            dk_eng_FUN_2ca0_0190(mode, x, y, st->frame_buffer_ptr,
                                 st->unk_67a2);
        }
    }
}

/* 1564:0564 -- record sprite draw: clip, sparkle pixels, lightning
 * or blit, worn-item overlay blit, and the +0x5D lightning pair. */
void dk_eng_FUN_1564_0564(dk_engine_state_t *st, int idx, int mode,
                          int x, int y, dk_char_record_t *rec)
{
    int h;
    int yy;
    if (!st || !rec)
        return;
    x = rend_clamp_coord(x);
    y = rend_clamp_coord(y);
    yy = y;
    h = (int)dk_eng_rec_i16(rec, 0x20);
    if (h > 0) {
        int k;
        /* The 017d call runs whenever h > 0 (comma operator in
         * the decompile); only the sparkle needs h > 0x1F. */
        dk_eng_FUN_2ca0_017d(3, y - h);
        if (h > 0x1F) {
            dk_eng_FUN_2d2d_00c2(1);
            for (k = 0; k < 3; k++) {
                /* Two rand calls per pixel: r1 = rand(3) feeds
                 * the y, r2 = rand(4) feeds the x (Ghidra
                 * misattributes the second call's displayed
                 * argument). */
                int r1 = dk_eng_rand_n(3);
                int r2 = dk_eng_rand_n(4);
                dk_eng_FUN_2d2d_000d(r2 + x + 14, (y - h) - r1);
            }
        }
    }
    if (((rec->effect_flags & 2u) == 0) ||
        ((rec->effect_flags & 0x100u) != 0)) {
        /* Lightning path. */
        int y0 = y - 0x1C;
        if (y > 0x81)
            yy = 0x81;
        if (y0 < 0x82)
            dk_eng_FUN_1e21_0166(st, x + 8, y0, x + 0x18, yy, 0xF);
    } else {
        /* Blit path: sprite blob from the far-pointer table at
         * DGROUP 0x678E + idx*4 (st->portrait_dest_ptr, 4 far pointers). */
        dk_farptr_t src;
        uint8_t held;
        src.offset = dk_eng_rd_u16(
            st, (uint16_t)(0x678Eu + (uint16_t)idx * 4));
        src.segment = dk_eng_rd_u16(
            st, (uint16_t)(0x6790u + (uint16_t)idx * 4));
        dk_eng_FUN_2ca0_0190(mode, x, y, st->frame_buffer_ptr, src);
        held = rec->held_weapon_slot;
        if (held != 0x7Fu && held < DK_ITEM_SLOTS &&
            (rec->effect_flags & 0x10u) != 0) {
            /* Worn-item overlay blit. uVar3 is the DGROUP byte at
             * (item id + 0x1C39); the overlay record is
             * unk_6972 + uVar3*0x70 + table_value*4, where the
             * table value is the u16 at (rec->runtime_ptr +
             * rec->unk_3e*2). The record's mode is the u16 at
             * +0, the x/y offsets the signed bytes at +2/+3. */
            uint8_t item_id = rec->items[held].id;
            uint8_t u = rend_rd_u8(
                st, (uint16_t)(0x1C39u + item_id));
            size_t blob_room = 0, rt_room = 0;
            const uint8_t *blob6972 =
                dk_eng_resolve_farptr_c_len(st, st->unk_6972,
                                            &blob_room);
            const uint8_t *rt =
                dk_eng_resolve_farptr_c_len(st, rec->runtime_ptr,
                                            &rt_room);
            if (blob6972 && rt) {
                /* Corrupt item id/runtime can push
                 * u/tval far past the overlay table; both rooms
                 * are the resolved lengths for every segment
                 * kind (the old form assumed 672 bytes when the
                 * blob room was unknown and left a DGROUP
                 * runtime table unbounded). */
                size_t ov_off;
                uint16_t tval;
                const uint8_t *ov;
                if ((size_t)rec->unk_3e * 2 + 2 > rt_room)
                    goto overlay_done;
                tval = dk_eng_read_u16(
                    rt + (size_t)rec->unk_3e * 2);
                ov_off = (size_t)u * 0x70 + (size_t)tval * 4;
                if (ov_off + 4 > blob_room)
                    goto overlay_done;
                ov = blob6972 + ov_off;
                int omode = (int)dk_eng_read_u16(ov);
                int ox = x + (int)(int8_t)ov[2];
                int oy = y + (int)(int8_t)ov[3];
                dk_eng_FUN_2ca0_0190(omode, ox, oy,
                                     st->frame_buffer_ptr,
                                     st->unk_6758);
            overlay_done:;
            }
        }
    }
    if (rec->unk_5d[0] != 0) {
        int sx = (int)rec->sprite_x;
        int sy = (int)rec->sprite_y;
        dk_eng_FUN_1e21_0256(st, sx + 0x3E, sy - 0x1B, sx + 0x3C,
                             sy + 3, 0xB, 0, 8);
        dk_eng_FUN_1e21_0256(st, sx + 0x42, sy - 0x1B, sx + 0x44,
                             sy + 3, 0xB, 0, 9);
    }
}

/* 1564:085a -- for slots 5..7, if the slot's descriptor byte
 * (00b8) has bit 0x80, draw two horizontal lines and a rect
 * outline from the spawn-rect table (DS:0x1D90 = rects[5..7]):
 * lines (x0+0x40, 0x80)-(x1+0x40) and (x0+0x40, 0x81) colour
 * 0xC, outline (x0+0x40, 0x7F)-(x1+0x40, 0x82) colour 1.
 * The disassembly reads x0/x1 as u16 words (mov ax,
 * es:[bx] / es:[bx+4]); the port previously ORed the y-words
 * into the high half (a Ghidra int-read misreading), making x
 * huge so the clipped line primitives drew nothing -- with
 * 0087's blob resolution fixed, this was the second half of
 * the missing interior bottom box. */
void dk_eng_FUN_1564_085a(dk_engine_state_t *st)
{
    int slot;
    if (!st)
        return;
    for (slot = 5; slot < 8; slot++) {
        int out1 = 0;
        int out2 = 0;
        dk_eng_FUN_1564_00b8(st, (int)st->ui_char_flag, slot,
                             &out1, &out2);
        (void)out2;
        if ((out1 & 0x80) != 0) {
            const dk_zone_rect_t *r = &st->monster_spawn_rects[slot];
            int x0 = (int)r->x0 + 0x40;
            int x1 = (int)r->x1 + 0x40;
            dk_eng_FUN_2cf6_0238(x0, 0x80, x1, 0xC);
            dk_eng_FUN_2cf6_0238(x0, 0x81, x1, 0xC);
            dk_eng_FUN_2c9c_0008(x0, 0x7F, x1, 0x82, 1);
        }
    }
}

/* 1564:08ff -- sprite draw by mode: look the mode's low byte up
 * in the byte table at DGROUP 0x0832 (st->unk_081c). The table
 * byte is a SIGNED char promoted to a 16-bit uint, so 0xFF
 * becomes 0xFFFF (the decompile's `== 0xFFFF` test); the port
 * reproduces the 16-bit promotion explicitly. */
void dk_eng_FUN_1564_08ff(dk_engine_state_t *st, int mode, int x,
                          int y)
{
    uint8_t b;
    uint16_t u;
    if (!st)
        return;
    b = rend_rd_u8(st,
                   (uint16_t)(0x0832u + (unsigned)(mode & 0xFF)));
    u = (uint16_t)(int16_t)(int8_t)b;
    if (u == 0xFFFFu) {
        dk_eng_FUN_2ca0_0190(mode & 0x80FF, x, y,
                             st->frame_buffer_ptr, st->unk_67a2);
    } else {
        dk_eng_FUN_2ca0_0190((mode & 0x8000) | (int)u, x, y,
                             st->frame_buffer_ptr, st->unk_59f2);
    }
}

/* ------------------------------------------------------------------ */
/* 1564 (continued)                                                   */
/* ------------------------------------------------------------------ */

/* 1564:0af3 -- sprite-draw dispatcher: build the sorted draw
 * list (helpers' 0aa6 fills DS:0x67D4, st->scratch_record, and
 * returns the count; 298a:00b4 sorts it by the first word),
 * interleave it with the NPC sprite list by y, draw each entry
 * with its clip rect.
 *
 * The NPC list is the block at st->npc_record_ptrs[ui_char_flag]:
 * u16 count at +0, u16 at +2, u16 packed (zone/697e) at +4,
 * sprite entries at +6 (4 bytes: mode, packed xy), and 0af3's
 * list starts at +6 + count*4. (0f5e's list starts at +6; the
 * two functions read different lists out of the same block --
 * see NOTES.md.) Entries end when the mode word is 0. */
void dk_eng_FUN_1564_0af3(dk_engine_state_t *st)
{
    int count;
    const uint8_t *blk;
    size_t blk_rem = 0;
    size_t pos = 6;
    int sorted_i = 0;
    int clip_count = 0;
    if (!st)
        return;
    count = dk_eng_FUN_1564_0aa6(st);
    dk_eng_FUN_298a_00b4(st->scratch_record,
                         count);
    blk = rend_npc_block(st, &blk_rem);
    if (blk) {
        uint16_t n0 = dk_eng_read_u16(blk);
        pos = 6 + (size_t)n0 * 4;
    }
    rend_clip_set(st, 0, 0, -1);
    for (;;) {
        if (count <= sorted_i) {
            /* Drain the remaining sprite list. */
            while (blk && pos + 4 <= blk_rem &&
                   dk_eng_read_u16(blk + pos) != 0) {
                uint16_t xy = dk_eng_read_u16(blk + pos + 2);
                uint16_t mode =
                    (uint16_t)(dk_eng_read_u16(blk + pos) - 1);
                rend_draw_npc_entry(st, mode,
                                    ((int)(xy >> 8) & 0xFF) + 0x40,
                                    (int)(xy & 0xFFu) + 3);
                pos += 4;
            }
            dk_inventory_exit_restore();
            dk_eng_FUN_1564_085a(st);
            return;
        }
        /* Interleave: draw sprites whose y is below the current
         * sorted entry's key. */
        while (blk && pos + 4 <= blk_rem &&
               dk_eng_read_u16(blk + pos) != 0) {
            uint16_t xy = dk_eng_read_u16(blk + pos + 2);
            uint16_t mode;
            if ((int)rend_sort_key(st, sorted_i) <=
                (int)(xy & 0xFFu))
                break;
            mode = (uint16_t)(dk_eng_read_u16(blk + pos) - 1);
            rend_draw_npc_entry(st, mode,
                                ((int)(xy >> 8) & 0xFF) + 0x40,
                                (int)(xy & 0xFFu) + 3);
            pos += 4;
        }
        dk_inventory_exit_restore();
        {
            /* Bounds query for the sorted entry: the four outs
             * are (centre-x, centre-y, width, height). */
            uint16_t flags = rend_sort_flags(st, sorted_i);
            int out0 = 0, out1 = 0, out2 = 0, out3 = 0;
            uint16_t h16 = 0;
            if ((flags & 0xF000u) == 0x1000u) {
                dk_eng_FUN_1564_0793(st, (int)(flags & 0xFFFu),
                                     &out0, &out1, &out2, &out3);
            } else if ((flags & 0xF000u) == 0x2000u) {
                dk_eng_FUN_1f9d_3114(st, (int)(flags & 0xFFFu),
                                     &out0, &out1, &out2, &out3);
            } else {
                /* 170e:00c4's height out is a uint16_t. */
                dk_eng_FUN_170e_00c4(st,
                                     (uint16_t)(flags & 0x3FFFu),
                                     &out0, &out1, &out2, &h16);
                out3 = (int)h16;
            }
            if (clip_count < REND_CLIP_MAX) {
                int hw = out2 >> 1;
                rend_clip_set(st, clip_count, 0,
                              (int16_t)(hw + out0));
                rend_clip_set(st, clip_count, 1,
                              (int16_t)(out0 - hw));
                rend_clip_set(st, clip_count, 2, (int16_t)out1);
                rend_clip_set(st, clip_count, 3,
                              (int16_t)(out1 - out3));
                rend_clip_set(st, clip_count + 1, 0, -1);
                clip_count++;
            }
        }
        sorted_i++;
    }
}

/* 1564:0f5e -- scene/sprite draw: swap the draw target to the
 * 42000-byte buffer (st->unk_6766), load the background chunk
 * (file entry 5, chunk = zone byte + 0x15) into st->unk_6754
 * when the zone changed, blit the background, draw the zone
 * sprites, collect the special sprites (low byte 0x7E/0x80)
 * into the st->unk_59f8 table and the zone rects into
 * st->magic_item_points, then restore the draw target. */
void dk_eng_FUN_1564_0f5e(dk_engine_state_t *st, const char *game_dir)
{
    uint8_t *saved_target;
    size_t saved_target_len;
    uint8_t *bg;
    size_t bg_len = 0;
    const uint8_t *blk;
    size_t blk_rem = 0;
    size_t pos;
    int special = 0;
    int rects = 0;
    if (!st)
        return;
    saved_target = dk_eng_renderer_target();
    saved_target_len = dk_eng_renderer_target_len();
    bg = dk_eng_resolve_farptr_len(st, st->unk_6766, &bg_len);
    if (bg)
        dk_eng_renderer_set_target_len(bg, bg_len);
    dk_inventory_exit_restore();
    blk = rend_npc_block(st, &blk_rem);
    if (blk) {
        uint16_t blk2 = dk_eng_read_u16(blk + 2);
        if ((int)st->unk_60e4 != (int)blk2) {
            /* The chunk base is the LOW byte, taken as a signed
             * char (the original stores it in a char local). */
            int8_t b = (int8_t)(blk2 & 0xFFu);
            size_t dst_len = 0;
            uint8_t *dst6754 =
                dk_eng_resolve_farptr_len(st, st->unk_6754, &dst_len);
            st->unk_60e4 = (uint16_t)(int)b;
            /* Cap by the destination's actual
             * remaining length, not the nominal 0x83D6. */
            if (dst_len > 0x83D6u)
                dst_len = 0x83D6u;
            rend_load_chunk_into(st, game_dir,
                                 rend_filename_entry(st, 5),
                                 (int)b + 0x15, dst6754, dst_len);
        }
    }
    dk_eng_FUN_2ca0_0190(0x4000, 0x40, 0x82, st->frame_buffer_ptr,
                         st->unk_6754);
    if (blk) {
        uint16_t w4 = dk_eng_read_u16(blk + 4);
        st->zone_id = (uint8_t)((w4 >> 8) & 0xFFu);
        st->unk_697e = (uint16_t)(w4 & 0xFFu);
    }
    /* monster_spawn_rects entries 1-3 get y0 = 697e-0x28,
     * y1 = 697e+2. */
    st->monster_spawn_rects[1].y0 =
        (uint16_t)(st->unk_697e - 0x28u);
    st->monster_spawn_rects[1].y1 =
        (uint16_t)(st->unk_697e + 2u);
    st->monster_spawn_rects[2].y0 =
        st->monster_spawn_rects[1].y0;
    st->monster_spawn_rects[2].y1 =
        st->monster_spawn_rects[1].y1;
    st->monster_spawn_rects[3].y0 =
        st->monster_spawn_rects[1].y0;
    st->monster_spawn_rects[3].y1 =
        st->monster_spawn_rects[1].y1;
    pos = 6;
    while (blk && pos + 4 <= blk_rem &&
           dk_eng_read_u16(blk + pos) != 0) {
        uint16_t xy = dk_eng_read_u16(blk + pos + 2);
        uint16_t mode =
            (uint16_t)(dk_eng_read_u16(blk + pos) - 1);
        uint16_t low;
        pos += 4;
        if ((mode & 0x1000u) != 0)
            continue;
        dk_eng_FUN_1564_08ff(st, (int)mode,
                             ((int)(xy >> 8) & 0xFF) + 0x40,
                             (int)(xy & 0xFFu) + 3);
        low = (uint16_t)(mode & 0xFFu);
        if ((low == 0x7Eu || low == 0x80u) && special < 8) {
            /* Entry: [0] = x byte, [1] = y byte, [2..3] = mode
             * ((low byte + 1) | mirror bit). */
            uint8_t *e = st->unk_59f8 + (size_t)special * 6;
            dk_eng_write_u16(e + 2, (uint16_t)((low + 1u) |
                                               (mode & 0x8000u)));
            e[0] = (uint8_t)((xy >> 8) & 0xFFu);
            e[1] = (uint8_t)(xy & 0xFFu);
            special++;
        }
    }
    st->zone_id = (uint8_t)(st->zone_id + special * 2);
    st->unk_1d0e = (uint16_t)special;
    /* Zone rects start 9 u16s (18 bytes) past the sprite-list
     * terminator; entries are 4 bytes (two packed u16s), the
     * list ends when the first u16 is 0. */
    pos += 18;
    while (blk && rects < 10 && pos + 4 <= blk_rem &&
           dk_eng_read_u16(blk + pos) != 0) {
        uint16_t w0 = dk_eng_read_u16(blk + pos);
        uint16_t w1 = dk_eng_read_u16(blk + pos + 2);
        uint8_t *r = st->magic_item_points + (size_t)rects * 4;
        r[0] = (uint8_t)((w0 >> 8) & 0xFFu);
        r[1] = (uint8_t)(w0 & 0xFFu);
        r[2] = (uint8_t)((w1 >> 8) & 0xFFu);
        r[3] = (uint8_t)(w1 & 0xFFu);
        rects++;
        pos += 4;
    }
    st->unk_6d7a = (uint16_t)rects;
    dk_eng_FUN_2435_030f(st, (int)st->ui_char_flag);
    if (st->unk_6d76 == 2) {
        if (st->ui_char_flag == 3 && st->event_state == 3)
            dk_eng_FUN_2d99_02b8(st, 0, 0, 0, st->unk_59de);
        if (st->ui_char_flag == 6 && st->event_state == 6)
            dk_eng_FUN_2d99_02b8(st, 1, 0, 0, st->unk_59de);
    }
    dk_eng_renderer_set_target_len(saved_target, saved_target_len);
}

/* 1564:11fd -- clear a screen zone: rect outline from the main
 * zone table (colour 9), wrapped in inventory_enter_save /
 * inventory_exit_restore. The zone index is
 * current_char_index + 1, or st->unk_6982 when nonzero (which
 * is then cleared). */
void dk_eng_FUN_1564_11fd(dk_engine_state_t *st)
{
    int idx;
    if (!st)
        return;
    dk_inventory_enter_save();
    if (st->unk_6982 == 0) {
        idx = (int)st->current_char_index + 1;
    } else {
        idx = (int)st->unk_6982;
        st->unk_6982 = 0;
    }
    if (idx >= 0 && idx < 9) {
        const dk_zone_rect_t *r = &st->main_zone_table[idx];
        dk_eng_FUN_2c9c_0008((int)r->x0, (int)r->y0, (int)r->x1,
                             (int)r->y1, 9);
    }
    dk_inventory_exit_restore();
}

/* ------------------------------------------------------------------ */
/* 1a4a                                                               */
/* ------------------------------------------------------------------ */

/* 1a4a:0241 -- string_draw: draw `text` at (x, y) on the current
 * draw target (2e33:001a). */
void dk_eng_FUN_1a4a_0241(dk_engine_state_t *st, int x, int y,
                          const char *text)
{
    (void)st;
    if (!text)
        return;
    dk_eng_FUN_2e33_001a(x, y, dk_eng_renderer_target(), text);
}

/* 1a4a:028a -- draw the options screen's panel background
 * (rectangle (0x57,0x8F)-(0xE8,0xBC), colour 0xD1). Declared by
 * sound_game.h as dk_draw_options_box; defined here. */
void dk_draw_options_box(void)
{
    dk_eng_FUN_2d24_000a(0x57, 0x8F, 0xE8, 0xBC, 0xD1);
}

/* ------------------------------------------------------------------ */
/* 1c82                                                               */
/* ------------------------------------------------------------------ */

/* 1c82:0e17 -- draw one list row: rect (zone5.x0+2, idx*0xE +
 * zone5.y0+3)-(zone5.x0+0x3A, idx*0xE + zone5.y0+0xB), colour
 * 0xC9. zone5 is main_zone_table[5] (0x1E14/0x1E16). (screens.h
 * declares a 4-argument form (st, idx, x, y); the decompile takes
 * only the index and reads the origin from the zone table.) */
void dk_eng_FUN_1c82_0e17(dk_engine_state_t *st, int idx)
{
    const dk_zone_rect_t *z;
    int y;
    if (!st)
        return;
    z = &st->main_zone_table[5];
    /* idx * 0xE overflowed int for an extreme row index;
     * rows this far out are off-screen either way. */
    idx = rend_clamp_coord(idx);
    y = idx * 0xE + (int)z->y0;
    dk_eng_FUN_2d24_000a((int)z->x0 + 2, y + 3, (int)z->x0 + 0x3A,
                         y + 0xB, 0xC9);
}

/* ------------------------------------------------------------------ */
/* 1e21                                                               */
/* ------------------------------------------------------------------ */

/* 1e21:0166 -- random-dot/sparkle effect in the rect
 * (x1, y1)-(x2, y2): `count` plots in colour 1, each sometimes
 * with its 4 neighbours. (The decompile's `random(iVar2, iVar3)`
 * second arguments are Ghidra misattributions; random takes one
 * argument. The 4-argument 2d2d:000d call in the decompile is
 * really the 2-argument plot.) */
/* Clamp an int64 coordinate to int for the plot/line
 * primitives (only reachable past int range from corrupt
 * extreme endpoints, where the segment is off-screen anyway). */
static int rend_clamp_i64(int64_t v)
{
    if (v > 2147483647)
        return 2147483647;
    if (v < -2147483647 - 1)
        return -2147483647 - 1;
    return (int)v;
}

void dk_eng_FUN_1e21_0166(dk_engine_state_t *st, int x1, int y1,
                          int x2, int y2, int count)
{
    int64_t w, h;
    int i;
    (void)st;
    if (count <= 0)
        return;
    /* Int64 extents (x2 - x1 overflowed for extreme
     * endpoints) and a count cap (legit counts are <= ~50; a
     * corrupt count near INT_MAX hung the frame plotting
     * clipped dots).  The cap only truncates the effect. */
    if (count > 100000)
        count = 100000;
    w = (int64_t)x2 - x1 - 2;
    h = (int64_t)y2 - y1 - 2;
    if (w <= 0 || h <= 0)
        return;
    if (w > 2147483647)
        w = 2147483647;
    if (h > 2147483647)
        h = 2147483647;
    dk_eng_FUN_2d2d_00c2(1);
    for (i = 0; i < count; i++) {
        int64_t px = (int64_t)dk_eng_rand_n((int)w) + x1 + 1;
        int64_t py = (int64_t)dk_eng_rand_n((int)h) + y1 + 1;
        dk_eng_FUN_2d2d_000d(rend_clamp_i64(px),
                             rend_clamp_i64(py));
        if (dk_eng_rand_n(2) == 0) {
            dk_eng_FUN_2d2d_000d(rend_clamp_i64(px - 1),
                                 rend_clamp_i64(py));
            dk_eng_FUN_2d2d_000d(rend_clamp_i64(px + 1),
                                 rend_clamp_i64(py));
            dk_eng_FUN_2d2d_000d(rend_clamp_i64(px),
                                 rend_clamp_i64(py - 1));
            dk_eng_FUN_2d2d_000d(rend_clamp_i64(px),
                                 rend_clamp_i64(py + 1));
        }
    }
}

/* 1e21:0256 -- jagged lightning-bolt line from (x1, y1) to
 * (x2, y2) in `color` with `splits` segments, drawn twice (the
 * second line colour 0xB, offset -1). If `flag` is nonzero, plays
 * song 10 when st->unk_0cd6 is nonzero and adds 6 extra random
 * short lines. (The decompile's extra arguments on the abs()
 * calls are phantoms; abs takes one argument.) */
void dk_eng_FUN_1e21_0256(dk_engine_state_t *st, int x1, int y1,
                          int x2, int y2, int color, int flag,
                          int splits)
{
    /* Int64 geometry (x2 - x1 and the accumulating
     * cx/cy + jitter overflowed for extreme endpoints) and a
     * splits cap (legit splits are 8/9; a corrupt count near
     * INT_MAX hung the frame drawing clipped segments). */
    int64_t dx, dy, stepx, stepy, ax, ay;
    int sign, seg;
    int64_t cx = x1, cy = y1;
    int64_t ex = x2, ey = y2;
    if (!st)
        return;
    /* The original divides by splits unguarded; a zero split
     * count would fault, so the port returns instead. */
    if (splits < 1)
        return;
    if (splits > 100000)
        splits = 100000;
    dx = (int64_t)x2 - x1;
    dy = (int64_t)y2 - y1;
    stepx = dx / splits;
    stepy = dy / splits;
    sign = dk_eng_rand_n(2) == 0 ? 1 : -1;
    ax = dx < 0 ? -dx : dx;
    ay = dy < 0 ? -dy : dy;
    for (seg = 0; seg < splits; seg++) {
        int jitter;
        ex = cx + stepx;
        ey = cy + stepy;
        jitter = dk_eng_rand_n(8) * sign;
        if (seg == splits - 1) {
            ex = x2;
            ey = y2;
            jitter = 0;
        }
        if (ay < ax) {
            ey += jitter;
            dk_eng_FUN_2cf6_0004(rend_clamp_i64(cx),
                                 rend_clamp_i64(cy),
                                 rend_clamp_i64(ex),
                                 rend_clamp_i64(ey), color);
            dk_eng_FUN_2cf6_0004(rend_clamp_i64(cx),
                                 rend_clamp_i64(cy - 1),
                                 rend_clamp_i64(ex),
                                 rend_clamp_i64(ey), 0xB);
        } else {
            ex += jitter;
            dk_eng_FUN_2cf6_0004(rend_clamp_i64(cx),
                                 rend_clamp_i64(cy),
                                 rend_clamp_i64(ex),
                                 rend_clamp_i64(ey), color);
            dk_eng_FUN_2cf6_0004(rend_clamp_i64(cx - 1),
                                 rend_clamp_i64(cy),
                                 rend_clamp_i64(ex),
                                 rend_clamp_i64(ey), 0xB);
        }
        cx = ex;
        cy = ey;
        sign = -sign;
    }
    if (flag != 0) {
        int k;
        if (st->unk_0cd6 != 0)
            dk_sound_play_song(st, 10);
        for (k = 0; k < 6; k++) {
            int64_t sx, sy, ex2, ey2;
            if (dk_eng_rand_n(4) == 0) {
                sx = ex;
                sy = ey;
            } else {
                sx = x2;
                sy = y2;
            }
            ex2 = dk_eng_rand_n(0x29) + sx - 0x14;
            ey2 = dk_eng_rand_n(0x29) + sy - 0x14;
            dk_eng_FUN_2cf6_0004(rend_clamp_i64(sx),
                                 rend_clamp_i64(sy),
                                 rend_clamp_i64(ex2),
                                 rend_clamp_i64(ey2), 0xB);
            dk_eng_FUN_2cf6_0004(rend_clamp_i64(sx + 1),
                                 rend_clamp_i64(sy),
                                 rend_clamp_i64(ex2),
                                 rend_clamp_i64(ey2 + 1), 9);
        }
    }
}

/* 1e21:0466 -- lightning-bolt wrapper: for each monster record
 * whose +0x3B matches the target record's +0x3B (target = the
 * far pointer at DGROUP 0x57F6, st->dispel_target_ptr) and whose
 * +0x51 is nonzero, draw a 0256 bolt; then decrement
 * st->unk_0cd8. */
void dk_eng_FUN_1e21_0466(dk_engine_state_t *st)
{
    dk_farptr_t target_fp;
    const dk_char_record_t *target;
    int i;
    if (!st)
        return;
    target_fp = st->dispel_target_ptr;
    {
        size_t target_len = 0;
        const uint8_t *resolved =
            dk_eng_resolve_farptr_c_len(st, target_fp, &target_len);
        /* Fields read reach +0x3B; a shorter resolved
         * record is not a record. */
        target = target_len >= 0x3Cu
                     ? dk_eng_char_record_c(st, target_fp, resolved)
                     : NULL;
    }
    if (target) {
        for (i = 0; i < 4; i++) {
            const dk_char_record_t *m = &st->monster_records[i];
            if (dk_eng_rec_u8(m, 0x3B) ==
                    dk_eng_rec_u8(target, 0x3B) &&
                dk_eng_rec_u8(m, 0x51) != 0) {
                dk_eng_FUN_1e21_0256(st,
                                     (int)target->sprite_x + 0x40,
                                     (int)target->sprite_y - 0x11,
                                     (int)m->sprite_x + 0x40,
                                     (int)m->sprite_y - 7, 9, 1, 8);
            }
        }
    }
    st->unk_0cd8 = (uint16_t)(st->unk_0cd8 - 1u);
}

/* 1e21:0a4c -- jagged line draw: 8 segments of (dx/8, dy/8),
 * each split into 1,3,5,...,15 sub-lines with jitter, colour 9
 * or 11. (dx >> 3 on a negative dx is an arithmetic shift in
 * both the original (SAR) and this port (gcc).) */
void dk_eng_FUN_1e21_0a4c(dk_engine_state_t *st, int x1, int y1,
                          int x2, int y2)
{
    /* Int64 geometry (x2 - x1 overflowed for
     * extreme endpoints; the >> 3 stays arithmetic). */
    int64_t dx, dy, ax, ay, cx, cy;
    int n, seg, sub;
    if (!st)
        return;
    dx = (int64_t)x2 - x1;
    dy = (int64_t)y2 - y1;
    ax = dx < 0 ? -dx : dx;
    ay = dy < 0 ? -dy : dy;
    cx = x1;
    cy = y1;
    n = 1;
    for (seg = 0; seg < 8; seg++) {
        int64_t nx = cx + (dx >> 3);
        int64_t ny = cy + (dy >> 3);
        for (sub = 0; sub < n; sub++) {
            int j1 = dk_eng_rand_n(10);
            int j2 = dk_eng_rand_n(n) - (n >> 1);
            int jx, jy;
            if (ay < ax) {
                jx = dx < 0 ? -j1 : j1;
                jy = j2;
            } else {
                jx = j2;
                jy = dy < 0 ? -j1 : j1;
            }
            dk_eng_FUN_2cf6_0004(rend_clamp_i64(cx),
                                 rend_clamp_i64(cy),
                                 rend_clamp_i64(nx + jx),
                                 rend_clamp_i64(ny + jy),
                                 dk_eng_rand_n(2) * 2 + 9);
        }
        n += 2;
        cx = nx;
        cy = ny;
    }
}

/* 1e21:0c15 -- if st->unk_0cd8 is nonzero, call 0466. */
void dk_eng_FUN_1e21_0c15(dk_engine_state_t *st)
{
    if (!st)
        return;
    if (st->unk_0cd8 != 0)
        dk_eng_FUN_1e21_0466(st);
}

/* 1e21:117e -- centred text draw: screens' 11dc:073f(word at
 * DGROUP 0x0D38 + msg*2), then the message from
 * st->msg_base_ptr_1[msg] at (0x68 - width/2, y). (0x0D38 is
 * inside st->unk_0cfd; no named field covers it.) */
void dk_eng_FUN_1e21_117e(dk_engine_state_t *st, int msg, int y)
{
    uint16_t w;
    const uint8_t *tbl;
    dk_farptr_t text_fp;
    const char *text;
    int width;
    if (!st || msg < 0 || msg > 4096)
        return;
    w = dk_eng_rd_u16(st, (uint16_t)(0x0D38u + (uint16_t)msg * 2));
    dk_11dc_073f((int)w);
    {
        size_t room = 0;
        tbl = dk_eng_resolve_farptr_c_len(st, st->msg_base_ptr_1,
                                          &room);
        if (!tbl)
            return;
        /* Msg table entry must lie inside the
         * resolved length for every segment kind. */
        if ((size_t)msg * 4 + 4 > room)
            return;
    }
    text_fp = dk_eng_farptr_from_bytes(tbl + (size_t)msg * 4);
    {
        size_t text_len = 0;
        text = (const char *)dk_eng_resolve_farptr_c_len(
            st, text_fp, &text_len);
        if (!text)
            return;
        width = dk_eng_FUN_2e33_0137_len(text, text_len);
        dk_eng_FUN_2e33_001a_len(0x68 - (width >> 1), y,
                                 dk_eng_renderer_target(), text,
                                 text_len);
    }
}

/* 1e21:11ec -- image load + blit (called from the travel driver):
 * load resi_vga's pointer table (file entry 1, 2c28:000f) and
 * gardevga chunk 3 (file entry 0), blit the full-screen image,
 * allocate the 42000-byte buffer, install the sprite-blob
 * pointers.  (The Wave 2b report called this "pers_vga's pointer
 * table (file entry 2)"; the disassembly passes entry 1,
 * resi_vga.6c0 -- entry 2 is pers_vga.7c1, a .C1 container the
 * .C0 loader must refuse.)
 *
 * The dataext.6in load (2c92:0006) is the real raw file loader
 * (renderer_file_loader.c); the gardevga
 * chunk load is the static BPE helper above.  The 42000-byte
 * buffer is over-allocated to 65536 so wrapped 16-bit offsets
 * stay in-bounds (same rationale as the draw buffer); the
 * original allocates exactly 42000. */
static dk_farptr_t g_11ec_prev_tbl_fp, g_11ec_prev_buf_fp;
static const uint8_t *g_11ec_prev_tbl, *g_11ec_prev_buf;

void dk_eng_FUN_1e21_11ec(dk_engine_state_t *st,
                          const char *game_dir)
{
    uint8_t *table;
    uint8_t *img;
    size_t img_len = 0;
    dk_farptr_t old_font_fp;
    const uint8_t *old_font;
    dk_farptr_t tbl_fp;
    if (!st)
        return;
    dk_eng_renderer_set_game_dir(game_dir);
    /* Slot-neutral on repeat calls: the original
     * calls 11ec once per program run, but the port's resume
     * path and tests call it per fresh state while the blob
     * registry is process-global.  Release the previous call's
     * resi table / 6766 buffer registrations (only if still
     * registered to the same buffers -- tests may have freed
     * them already) so repeated resumes do not exhaust the
     * 16-slot registry and change behaviour between runs. */
    if (g_11ec_prev_tbl &&
        dk_eng_renderer_registered_blob(g_11ec_prev_tbl_fp) ==
            g_11ec_prev_tbl) {
        dk_eng_renderer_unregister_blob(g_11ec_prev_tbl_fp);
        free((void *)g_11ec_prev_tbl);
    }
    if (g_11ec_prev_buf &&
        dk_eng_renderer_registered_blob(g_11ec_prev_buf_fp) ==
            g_11ec_prev_buf) {
        dk_eng_renderer_unregister_blob(g_11ec_prev_buf_fp);
        free((void *)g_11ec_prev_buf);
    }
    g_11ec_prev_tbl = NULL;
    g_11ec_prev_buf = NULL;
    table = dk_eng_FUN_2c28_000f(st, game_dir,
                                 rend_filename_entry(st, 1));
    if (table) {
        /* 2c28:000f registers the decoded buffer (full length)
         * and relocates its table to farptrs into that
         * registration; reuse it for unk_4962, so the font and
         * exit-table entries resolve through dk_eng_resolve_farptr
         * (which bounds-checks the offset against the registered
         * length -- a 28-byte registration would fail them).  A
         * table the loader did not register (test stubs) is
         * registered here as before, 28 bytes. */
        dk_farptr_t first = dk_eng_farptr_from_bytes(table);
        if (dk_eng_renderer_registered_blob(
                (dk_farptr_t){ 0, first.segment }) == table) {
            /* 11ec reads seven entries (28 bytes) from
             * this table, but 2c28 only guarantees a nonzero
             * entry count -- a corrupt resi file with 1..6
             * entries decoded fine and the reads at table+4..24
             * ran past the allocation.  Require the full table. */
            if (dk_eng_renderer_blob_remaining(
                    (dk_farptr_t){ 0, first.segment }) < 28) {
                dk_eng_renderer_unregister_blob(
                    (dk_farptr_t){ 0, first.segment });
                free(table);
                table = NULL;
                st->unk_4962 = (dk_farptr_t){ 0, 0 };
            } else {
                st->unk_4962 = (dk_farptr_t){ 0, first.segment };
            }
        } else {
            st->unk_4962 = dk_eng_renderer_register_blob(table, 28);
        }
    } else {
        st->unk_4962 = (dk_farptr_t){ 0, 0 };
    }
    g_11ec_prev_tbl = table;
    g_11ec_prev_tbl_fp = st->unk_4962;
    img = rend_load_chunk_alloc(st, game_dir,
                                rend_filename_entry(st, 0), 3,
                                &img_len);
    if (img) {
        dk_farptr_t img_fp = dk_eng_renderer_register_blob(
            img, img_len ? img_len : 1);
        st->unk_6766 = img_fp;
        dk_eng_FUN_2ca0_016a(0, 0x13F);
        dk_eng_FUN_2ca0_017d(0, 199);
        dk_eng_FUN_2ca0_0190(0x4000, 0, 199, st->frame_buffer_ptr,
                             img_fp);
        dk_eng_renderer_unregister_blob(img_fp);
        free(img);
        img = NULL;
    }
    img = (uint8_t *)malloc(65536);
    if (img) {
        memset(img, 0, 65536);
        st->unk_6766 = dk_eng_renderer_register_blob(img, 65536);
        g_11ec_prev_buf = img;
        g_11ec_prev_buf_fp = st->unk_6766;
    } else {
        st->unk_6766.offset = 0;
        st->unk_6766.segment = 0;
    }
    dk_eng_FUN_11dc_07cd(st);
    /* dataext.6in (file entry 16) is opened here as an existence
     * check in the original; the 2c92 load keeps the result. */
    st->unk_696e = dk_eng_FUN_2c92_0006(st, game_dir,
                                       rend_filename_entry(st, 16));
    /* Free the old font table, then install the new one: the
     * first far pointer of the resi_vga table goes across
     * (unk_59d8, unk_59da). Only free when the old far pointer
     * is exactly a registered blob's base (offset 0); a far
     * pointer into the middle of another blob (e.g. the old
     * pointer table) must not free that blob. */
    old_font_fp.offset = st->unk_59d8;
    old_font_fp.segment = st->unk_59da;
    /* Only a farmalloc-owned blob may be freed here;
     * a state-derived pointer at a static buffer's base (or at
     * the just-registered new table after slot reuse) must not
     * be freed. */
    old_font = dk_eng_renderer_blob_owned(old_font_fp)
                   ? dk_eng_renderer_registered_blob(old_font_fp)
                   : NULL;
    if (old_font) {
        dk_eng_renderer_unregister_blob(old_font_fp);
        free((void *)old_font);
    }
    if (table) {
        tbl_fp = dk_eng_farptr_from_bytes(table);
        st->unk_59d8 = tbl_fp.offset;
        st->unk_59da = tbl_fp.segment;
    }
    dk_11dc_073f(0xB);
    if (table) {
        st->unk_67a6 = dk_eng_farptr_from_bytes(table + 4);
        /* puVar1[2] is a far pointer stored across the two u16
         * fields (unk_6786, unk_6788); puVar1[3] across
         * (unk_6762, unk_6764). */
        tbl_fp = dk_eng_farptr_from_bytes(table + 8);
        st->unk_6786 = tbl_fp.offset;
        st->unk_6788 = tbl_fp.segment;
        tbl_fp = dk_eng_farptr_from_bytes(table + 12);
        st->unk_6762 = tbl_fp.offset;
        st->unk_6764 = tbl_fp.segment;
        st->unk_6758 = dk_eng_farptr_from_bytes(table + 16);
        st->unk_67cc = dk_eng_farptr_from_bytes(table + 20);
        st->unk_6972 = dk_eng_farptr_from_bytes(table + 24);
    }
    /* 298a:007b byte-swaps the 0xA8 word-pairs at the 0x6972 table
     * (table+24: six 112-byte sprite records, read by 1564:0564
     * with stride 0x70 -- not an "exit table"). */
    {
        /* 007b touches 0xA8 word-pairs (672 bytes); only swap
         * when that much is known to remain. */
        size_t room = 0;
        uint8_t *exit_tbl = st->unk_6972.segment == 0xA000u
                                ? NULL
                                : dk_eng_resolve_farptr_len(
                                      st, st->unk_6972, &room);
        if (exit_tbl != NULL && room >= 0xA8u * 4u)
            dk_eng_FUN_298a_007b(exit_tbl, 0xA8);
    }
    st->unk_59e6 = 0;
    st->unk_59e4 = 0;
}

/* ------------------------------------------------------------------ */
/* 1f9d                                                               */
/* ------------------------------------------------------------------ */

/* 1f9d:020e -- sprite draw via the display list: if rec+0x197
 * (unk_194[3]) != 0x17 or st->unk_0d5c == 0, draw
 * 2d99:01c0(rec->unk_3e, rec x/y + offsets, blob from helpers'
 * 1f9d:000b, scale = DGROUP 0x53E6).  The scale is the word
 * 020e pushes BEFORE the 000b call (push [0x53E6]; push rec;
 * call 000b; add sp,4): the cleanup removes only the record
 * pointer, leaving 0x53E6 on the stack as 01c0's 6th argument
 * ([bp+0x10]).  Ghidra mis-attributed it to 000b (which reads
 * only its far-pointer argument) and showed the blob segment
 * as in_DX.  0x53E6 is the monster grow-in scale: 0658 zeroes
 * it (target unk_599c = random(0x11)*8 + 0x44, or 0x100 for
 * kind-table +6 == 0x0A) and 00be adds 0x14 per tick until it
 * reaches the target. */
void dk_eng_FUN_1f9d_020e(dk_engine_state_t *st,
                          dk_char_record_t *rec)
{
    dk_farptr_t blob;
    if (!st || !rec)
        return;
    if ((dk_eng_rec_u8(rec, 0x197) != 0x17) || (st->unk_0d5c == 0)) {
        blob = dk_eng_FUN_1f9d_000b(st, rec);
        dk_eng_FUN_2d99_01c0(st, (int)rec->unk_3e,
                             (int)dk_eng_rec_i16(rec, 0x1C) +
                                 (int)rec->sprite_x + 0x40,
                             (int)dk_eng_rec_i16(rec, 0x1E) +
                                 (int)rec->sprite_y + 3,
                             blob, (int)st->unk_53e6);
    }
}

/* 1f9d:08e2 -- monster sprite draw: compute the screen coords
 * (1e21:08c1), blit while the timer is < 4, advance the timer by
 * 6, despawn (1f9d:06f1) when it passes 0x28. */
void dk_eng_FUN_1f9d_08e2(dk_engine_state_t *st,
                          dk_char_record_t *rec)
{
    int16_t timer;
    if (!st || !rec)
        return;
    timer = dk_eng_sprite_timer(st, (int)rec->unk_4e);
    dk_eng_FUN_1e21_08c1(st, rec, (int)timer);
    if (timer < 4) {
        dk_farptr_t src;
        src.offset = st->unk_6786;
        src.segment = st->unk_6788;
        dk_eng_FUN_2ca0_0190((int)timer,
                             (int)st->unk_580a +
                                 (int)st->delta_58be - 0x10,
                             (int)st->unk_580c +
                                 (int)st->delta_58c0 * -2 + 0x10,
                             st->frame_buffer_ptr, src);
    }
    timer = (int16_t)(timer + 6);
    if (timer > 0x28) {
        timer = -1;
        dk_eng_FUN_1f9d_06f1(st, rec);
    }
    dk_eng_set_sprite_timer(st, (int)rec->unk_4e, timer);
}

/* 1f9d:0912 -- caseD_0: the switch-case twin of 08e2, with the
 * blit mode taken from the caller's persistent local instead of
 * the timer. Returns the mode for the caller to keep (the
 * function does not change it). The decompile also writes
 * AX>>8 (the mode's high byte) to [BX-1] twice (LOCK/UNLOCK
 * duplicate); that destination is unresolved and is not
 * reproduced -- see NOTES.md. */
int dk_eng_FUN_1f9d_0912(dk_engine_state_t *st, dk_char_record_t *rec,
                         int mode)
{
    int16_t timer;
    if (!st || !rec)
        return mode;
    timer = dk_eng_sprite_timer(st, (int)rec->unk_4e);
    dk_eng_FUN_1e21_08c1(st, rec, (int)timer);
    if (timer < 4) {
        dk_farptr_t src;
        src.offset = st->unk_6786;
        src.segment = st->unk_6788;
        dk_eng_FUN_2ca0_0190(mode,
                             (int)st->unk_580a +
                                 (int)st->delta_58be - 0x10,
                             (int)st->unk_580c +
                                 (int)st->delta_58c0 * -2 + 0x10,
                             st->frame_buffer_ptr, src);
    }
    timer = (int16_t)(timer + 6);
    if (timer > 0x28) {
        timer = -1;
        dk_eng_FUN_1f9d_06f1(st, rec);
    }
    dk_eng_set_sprite_timer(st, (int)rec->unk_4e, timer);
    return mode;
}

/* 1f9d:09d7 -- monster sprite draw with sparkle: blit, then a
 * 1e21:0166 sparkle band across the sprite's width; advance the
 * timer by 2, despawn when it passes `frame_limit`. (The width
 * for the band is the 2d8c:0085 width out-parameter; see NOTES.md
 * for the out-parameter order evidence.) */
void dk_eng_FUN_1f9d_09d7(dk_engine_state_t *st, dk_char_record_t *rec,
                          int mode, int x, int y, int frame_limit)
{
    int16_t timer;
    dk_farptr_t sprite;
    int width = 0;
    uint16_t hword = 0;
    if (!st || !rec)
        return;
    x = rend_clamp_coord(x);
    y = rend_clamp_coord(y);
    timer = dk_eng_sprite_timer(st, (int)rec->unk_4e);
    dk_eng_FUN_1e21_0881(st, 3, y - (int)timer);
    sprite = dk_eng_FUN_1f9d_000b(st, rec);
    dk_eng_FUN_2ca0_0190(mode, x, y, st->frame_buffer_ptr, sprite);
    dk_eng_FUN_1e21_0881(st, 0, 0x82);
    dk_eng_FUN_2d8c_0085(st, mode, sprite, &width, &hword);
    (void)hword;
    if (x < 0x42)
        x = 0x42;
    if (0x13D < x + width)
        width = 0x13D - x;
    dk_eng_FUN_1e21_0166(st, x, (y - (int)timer) - 1, x + width,
                         y, (int)timer);
    timer = (int16_t)(timer + 2);
    if (frame_limit < (int)timer) {
        timer = -1;
        dk_eng_FUN_1f9d_06f1(st, rec);
    }
    dk_eng_set_sprite_timer(st, (int)rec->unk_4e, timer);
}

/* 1f9d:0b2b -- monster sprite draw driver: dispatch on rec+0x22
 * (10 -> 08e2, 11 -> 09d7, 12 -> 0ad1, 13 -> 097a), then
 * inventory_exit_restore(). (The 09d7 call pushes 0x1F9D as its
 * first word; that constant is passed as the frame limit --
 * see NOTES.md.) */
void dk_eng_FUN_1f9d_0b2b(dk_engine_state_t *st, dk_char_record_t *rec,
                          int mode, int x, int y)
{
    int state;
    if (!st || !rec)
        return;
    state = (int)(int8_t)dk_eng_rec_u8(rec, 0x22);
    if (state == 10) {
        dk_eng_FUN_1f9d_08e2(st, rec);
    } else if (state == 11) {
        dk_eng_FUN_1f9d_09d7(st, rec, mode, x, y, 0x1F9D);
    } else if (state == 12) {
        dk_eng_FUN_1f9d_0ad1(st, rec, x, y);
    } else if (state == 13) {
        dk_eng_FUN_1f9d_097a(st, rec);
    }
    dk_inventory_exit_restore();
}

/* 1f9d:2d60 -- monster bounds + draw: compute the sprite's
 * screen position and width, then blit directly (state < 10)
 * or via 0b2b. Writes the screen x/y/width/height through the
 * out-pointers (x/y are the raw sprite position, before the
 * centring and +0x1C/+0x1E adjustments the blit uses). */
void dk_eng_FUN_1f9d_2d60(dk_engine_state_t *st, dk_char_record_t *rec,
                          int *out_x, int *out_y, int *out_w, int *out_h)
{
    int mode, x, y, width = 0, state;
    uint16_t hword = 0;
    dk_farptr_t sprite;
    if (!st || !rec)
        return;
    mode = dk_eng_FUN_1f9d_2d17(st, rec);
    x = (int)rec->sprite_x + 0x40;
    if (out_x)
        *out_x = x;
    y = (int)rec->sprite_y + (int)dk_eng_rec_i16(rec, 0x20) + 3;
    if (out_y)
        *out_y = y;
    sprite = dk_eng_FUN_1f9d_000b(st, rec);
    dk_eng_FUN_2d8c_0085(st, mode, sprite, &width, &hword);
    if (out_w)
        *out_w = width;
    if (out_h)
        *out_h = (int)hword;
    x = (x - (width >> 1)) + (int)dk_eng_rec_i16(rec, 0x1C);
    y = y + (int)dk_eng_rec_i16(rec, 0x1E);
    state = (int)(int8_t)dk_eng_rec_u8(rec, 0x22);
    if (state < 10) {
        sprite = dk_eng_FUN_1f9d_000b(st, rec);
        dk_eng_FUN_2ca0_0190(mode, x, y, st->frame_buffer_ptr,
                             sprite);
    } else {
        dk_eng_FUN_1f9d_0b2b(st, rec, mode, x, y);
    }
}

/* 1f9d:2e2f -- blit wrapper: draw the three sprites of the
 * 6-byte coordinate table `coords` (3 (x, y) byte pairs,
 * relative to (base_x, base_y)) with modes 0, mode1, mode2.
 * (The coordinate bytes are signed chars in the original.) */
void dk_eng_FUN_1f9d_2e2f(dk_engine_state_t *st, int mode1, int mode2,
                          const uint8_t *coords, int base_x,
                          int base_y, dk_farptr_t sprite)
{
    if (!st || !coords)
        return;
    base_x = rend_clamp_coord(base_x);
    base_y = rend_clamp_coord(base_y);
    dk_eng_FUN_2ca0_0190(0, (int)(int8_t)coords[0] + base_x,
                         (int)(int8_t)coords[1] + base_y,
                         st->frame_buffer_ptr, sprite);
    dk_eng_FUN_2ca0_0190(mode1, (int)(int8_t)coords[2] + base_x,
                         (int)(int8_t)coords[3] + base_y,
                         st->frame_buffer_ptr, sprite);
    dk_eng_FUN_2ca0_0190(mode2, (int)(int8_t)coords[4] + base_x,
                         (int)(int8_t)coords[5] + base_y,
                         st->frame_buffer_ptr, sprite);
}

/* 1f9d:2eba -- blit driver: 2e2f(1, 4, coords at DGROUP 0x1840 +
 * idx*10, base_x, base_y, sprite). (0x1840 is inside
 * st->frame_dxdy_table.) */
void dk_eng_FUN_1f9d_2eba(dk_engine_state_t *st, int idx, int base_x,
                          int base_y, dk_farptr_t sprite)
{
    const uint8_t *coords;
    int64_t off;
    if (!st)
        return;
    /* The whole 6-byte coordinate entry must lie
     * before the stack-alias region; the wrapped offset
     * could land at its edge and the blit read past it. */
    off = 0x1840 + (int64_t)idx * 10;
    if (off < 0 || off + 6 > 0x70F0)
        return;
    coords = (const uint8_t *)dk_eng_dgroup_ptr_c(st, (uint16_t)off);
    if (!coords)
        return;
    dk_eng_FUN_1f9d_2e2f(st, 1, 4, coords, base_x, base_y, sprite);
}

/* 1f9d:2f03 -- monster sprite draw: 2e2f with the modes from
 * the 10-byte behaviour table at DGROUP 0x1840 +
 * (rec+0x196-10)*10 (or 0b2b when the state is >= 10); plus a
 * 2d99:01c0 draw when the state is 2. */
void dk_eng_FUN_1f9d_2f03(dk_engine_state_t *st,
                          dk_char_record_t *rec)
{
    int x0, y0, y1, state, entry_off, mode3, mode4;
    const uint8_t *entry;
    dk_farptr_t sprite;
    if (!st || !rec)
        return;
    x0 = (int)rec->sprite_x + 0x40 +
         (int)dk_eng_rec_i16(rec, 0x1C);
    y0 = (int)rec->sprite_y + (int)dk_eng_rec_i16(rec, 0x20);
    entry_off = ((int)dk_eng_rec_u8(rec, 0x196) - 10) * 10 + 0x1840;
    entry = (const uint8_t *)dk_eng_dgroup_ptr_c(
        st, (uint16_t)entry_off);
    if (!entry)
        return;
    mode3 = (int)(int8_t)entry[8];
    mode4 = (int)(int8_t)entry[9];
    sprite = dk_eng_FUN_1f9d_000b(st, rec);
    y1 = y0 + 3 + (int)dk_eng_rec_i16(rec, 0x1E);
    state = (int)(int8_t)dk_eng_rec_u8(rec, 0x22);
    if (state < 10) {
        dk_eng_FUN_1f9d_2e2f(st, mode3, mode4, entry, x0, y1,
                             sprite);
    } else {
        dk_eng_FUN_1f9d_0b2b(st, rec, 0, x0, y1);
    }
    if (state == 2) {
        dk_eng_FUN_2d99_01c0(st, 0, x0, y0 + 1, st->unk_4fda,
                             (int)st->unk_5998);
    }
}

/* 1f9d:2fe9 -- monster sprite draw with sparkle: blit centred
 * on the sprite width, reset the y clip, then a 1e21:0166
 * sparkle band; the timer counts down by 2 (and is set to -1
 * when it goes below 0). */
void dk_eng_FUN_1f9d_2fe9(dk_engine_state_t *st,
                          dk_char_record_t *rec)
{
    int mode, x, y, width = 0, x0, x1;
    uint16_t hword = 0;
    int16_t timer;
    dk_farptr_t sprite;
    if (!st || !rec)
        return;
    x = (int)rec->sprite_x + 0x40;
    y = (int)rec->sprite_y + 3;
    mode = dk_eng_FUN_1f9d_2d17(st, rec);
    timer = dk_eng_sprite_timer(st, (int)rec->unk_4e);
    dk_eng_FUN_1e21_0881(st, 3, y - (int)timer);
    sprite = dk_eng_FUN_1f9d_000b(st, rec);
    dk_eng_FUN_2d8c_0085(st, mode, sprite, &width, &hword);
    (void)hword;
    dk_eng_FUN_2ca0_0190(mode, x - (width >> 1), y,
                         st->frame_buffer_ptr, sprite);
    dk_eng_FUN_2ca0_017d(0, 0x82);
    x0 = x - (width >> 1);
    x1 = x0 + width;
    if (x0 < 0x42)
        x0 = 0x42;
    if (0x13D < x1)
        x1 = 0x13D;
    dk_eng_FUN_1e21_0166(st, x0, (y - (int)timer) - 1, x1, y,
                         (int)timer);
    timer = (int16_t)(timer - 2);
    if (timer < 0)
        timer = -1;
    dk_eng_set_sprite_timer(st, (int)rec->unk_4e, timer);
}

/* ------------------------------------------------------------------ */
/* 22db                                                               */
/* ------------------------------------------------------------------ */

/* 22db:0086 -- particle tick: advance the 20-entry particle table
 * at DGROUP 0x58C2 (st->unk_58c2, 4 i16s per entry: x, y, dx,
 * dy): x += dx, y += dy, dy += 2; kill particles that leave the
 * bounds; draw a short random line (colour 9) for each live one.
 * Gated by st->unk_58b8 != -1; when 19 of the 20 entries are
 * dead, st->unk_58b8 is set to -1.
 *
 * The line's endpoints are Ghidra-mangled (only the first
 * argument survives in the decompile); the reconstruction here
 * keeps the four rand(2) calls per live particle per tick (the
 * RNG consumption is what matters for determinism) and uses the
 * phantom second arguments as the endpoint recipe: the caller
 * computes y1 = r1+y, x2 = r2+x, y2 = r3+y in registers, and the
 * line's first argument is x1 = r4+x. See NOTES.md. */
void dk_eng_FUN_22db_0086(dk_engine_state_t *st)
{
    int i, dead = 0;
    if (!st || st->unk_58b8 == 0xFFFFu)
        return;
    for (i = 0; i < 20; i++) {
        uint8_t *e = st->unk_58c2 + (size_t)i * 8;
        int16_t x = dk_eng_read_i16(e);
        int16_t y = dk_eng_read_i16(e + 2);
        int16_t dx = dk_eng_read_i16(e + 4);
        int16_t dy = dk_eng_read_i16(e + 6);
        if (x == -1) {
            dead++;
            continue;
        }
        x = (int16_t)(x + dx);
        y = (int16_t)(y + dy);
        dy = (int16_t)(dy + 2);
        dk_eng_write_u16(e, (uint16_t)x);
        dk_eng_write_u16(e + 2, (uint16_t)y);
        dk_eng_write_u16(e + 6, (uint16_t)dy);
        if (x < 0x41 || x > 0x13E || y < 4 || y > 0x81 || dy > 9) {
            dk_eng_write_u16(e, 0xFFFFu);
        } else {
            int r1 = dk_eng_rand_n(2);
            int r2 = dk_eng_rand_n(2);
            int r3 = dk_eng_rand_n(2);
            int r4 = dk_eng_rand_n(2);
            dk_eng_FUN_2cf6_0004(r4 + (int)x, r1 + (int)y,
                                 r2 + (int)x, r3 + (int)y, 9);
        }
    }
    if (dead == 0x13)
        st->unk_58b8 = 0xFFFFu;
}

/* 22db:035b -- rain/sparkle tick: the 10-entry drop tables at
 * DGROUP 0x5822/0x5836/0x584A/0x585E; drops that pass the bottom
 * draw 3 horizontal lines on the 42000-byte buffer (st->unk_6766),
 * others plot 2 pixels in colour 4 or 9 (chosen by the byte at
 * (rec+0x197)*0x1C + 0xD69 of the record at st->unk_5994, where
 * rec+0x197 is unk_194[3]). */
void dk_eng_FUN_22db_035b(dk_engine_state_t *st)
{
    const dk_char_record_t *rec;
    int c, color, i, dead = 0;
    if (!st)
        return;
    {
        size_t rec_len = 0;
        const uint8_t *resolved =
            dk_eng_resolve_farptr_c_len(st, st->unk_5994, &rec_len);
        /* Unk_194[3] is at +0x197. */
        rec = rec_len >= 0x198u
                  ? dk_eng_char_record_c(st, st->unk_5994, resolved)
                  : NULL;
    }
    if (!rec)
        return;
    c = (int)(int8_t)rend_rd_u8(
        st, (uint16_t)(0x0D69u +
                       (unsigned)rec->unk_194[3] * 0x1Cu));
    color = c == 7 ? 4 : 9;
    dk_eng_FUN_2d2d_00c2(color);
    for (i = 0; i < 10; i++) {
        if (st->unk_5822[i] == 0) {
            dead++;
            continue;
        }
        {
            int nx, ny, r;
            uint8_t *saved_target;
            size_t saved_target_len;
            st->unk_5836[i] =
                (uint16_t)(st->unk_5836[i] + 1u);
            nx = (int)st->unk_584a[i] + (int)st->unk_5822[i];
            ny = (int)st->unk_585e[i] + (int)st->unk_5836[i];
            r = dk_eng_rand_n(10);
            if (r + 0x78 < ny) {
                size_t buf_len = 0;
                uint8_t *buf6766 = dk_eng_resolve_farptr_len(
                    st, st->unk_6766, &buf_len);
                saved_target = dk_eng_renderer_target();
                saved_target_len = dk_eng_renderer_target_len();
                if (buf6766)
                    dk_eng_renderer_set_target_len(buf6766, buf_len);
                if (c == 7) {
                    dk_eng_FUN_2cf6_0238(nx - 4, r + 0x68, nx + 4,
                                         color);
                    dk_eng_FUN_2cf6_0238(nx - 6, r + 0x69, nx + 6,
                                         color);
                    dk_eng_FUN_2cf6_0238(nx - 4, r + 0x6A, nx + 4,
                                         color);
                } else {
                    dk_eng_FUN_2cf6_0238(nx - 1, r + 0x68, nx + 1,
                                         color);
                    dk_eng_FUN_2cf6_0238(nx - 3, r + 0x69, nx + 3,
                                         color);
                    dk_eng_FUN_2cf6_0238(nx - 1, r + 0x6A, nx + 1,
                                         color);
                }
                dk_eng_renderer_set_target_len(saved_target,
                                              saved_target_len);
                st->unk_5822[i] = 0;
            } else {
                dk_eng_FUN_2d2d_000d(nx, ny - 0xF);
                dk_eng_FUN_2d2d_000d(nx, ny - 0xE);
            }
            st->unk_584a[i] = (uint16_t)nx;
            st->unk_585e[i] = (uint16_t)ny;
        }
    }
    if (dead > 8)
        st->unk_5964 = 0;
}

/* 22db:12ff -- one rain-column draw: a horizontal line and a
 * sprite blit for column `idx` (flag 0 = forward, 1 = reverse
 * pass; see 142f). The u16 arrays at DGROUP 0x5878/0x5898 and
 * the byte table at 0x5956 overlap named fields; they are read
 * raw (world.c precedent). */
void dk_eng_FUN_22db_12ff(dk_engine_state_t *st, int idx, int flag)
{
    int i2, i3, local_4 = 300, local_6;
    /* Columns are 0..14; an extreme index overflowed
     * unk_5876 + idx before any table read. */
    if (!st || idx < 0 || idx > 100000)
        return;
    i2 = (int)st->unk_5876 + idx;
    i3 = i2 - 15;
    if (i3 > -1) {
        if (st->unk_5876 > 5) {
            int8_t b = (int8_t)rend_rd_u8(
                st, (uint16_t)(0x5956u + (unsigned)i2));
            int u = (int)dk_eng_rd_u16(
                st, (uint16_t)(0x5898u + (uint16_t)idx * 2));
            int i1 = (int)b *
                         (i3 - (0x80 - ((u + 0x20) >> 3))) >>
                     4;
            if (i1 > -1) {
                int cx = (int)dk_eng_rd_u16(
                    st, (uint16_t)(0x5878u + (uint16_t)idx * 2));
                if (flag == 0) {
                    local_4 =
                        ((int)st->unk_58ba + 0x41) - (15 - idx);
                } else {
                    local_4 = ((int)st->unk_58ba - idx) + 0x50;
                }
                dk_eng_FUN_2cf6_0238(cx - i1, local_4 - 15,
                                     cx + i1, 0);
            }
        }
        {
            int8_t b = (int8_t)rend_rd_u8(
                st, (uint16_t)(0x5956u + (unsigned)i2));
            int cx = (int)dk_eng_rd_u16(
                st, (uint16_t)(0x5878u + (uint16_t)idx * 2));
            int x = cx - (int)b;
            local_6 = (int)dk_eng_rd_u16(
                          st, (uint16_t)(0x5898u +
                                         (uint16_t)idx * 2)) +
                      i3;
            if (local_4 < local_6)
                local_6 = local_4;
            if (i3 < 15) {
                dk_eng_FUN_2ca0_0190(i3, x, local_6 - 15,
                                     st->frame_buffer_ptr,
                                     st->unk_581c);
            } else {
                dk_farptr_t src;
                src.offset = dk_eng_rd_u16(st, 0x5872u);
                src.segment = dk_eng_rd_u16(st, 0x5874u);
                dk_eng_FUN_2ca0_0190(3, x, local_6 - 15,
                                     st->frame_buffer_ptr, src);
            }
        }
    }
}

/* 22db:142f -- rain driver: flag 0 draws columns 0..14 forward,
 * nonzero draws 14..0 in reverse (an unsigned countdown from
 * 0xE while < 0x8000). */
void dk_eng_FUN_22db_142f(dk_engine_state_t *st, int flag)
{
    int i;
    unsigned u;
    if (!st)
        return;
    if (flag == 0) {
        for (i = 0; i < 15; i++)
            dk_eng_FUN_22db_12ff(st, i, 0);
    } else {
        for (u = 0xEu; u < 0x8000u; u--)
            dk_eng_FUN_22db_12ff(st, (int)u, 1);
    }
}

/* ------------------------------------------------------------------ */
/* 2435                                                               */
/* ------------------------------------------------------------------ */

/* 2435:0006 -- map marker draw: plot the point from the table at
 * DGROUP 0x27CA + idx*4 (8 entries of (x, y) u16s) in the colour
 * 2fcc:0013(x, y) % 256 (plus the 4 neighbours when `flag` is
 * nonzero). */
void dk_eng_FUN_2435_0006(dk_engine_state_t *st, int idx, int flag)
{
    int x, y, c;
    if (!st || idx < 0 || idx > 7)
        return;
    x = (int)dk_eng_rd_u16(st,
                           (uint16_t)(0x27CAu + (uint16_t)idx * 4));
    y = (int)dk_eng_rd_u16(st,
                           (uint16_t)(0x27CCu + (uint16_t)idx * 4));
    c = dk_eng_FUN_2fcc_0013() % 256;
    dk_eng_FUN_2d2d_00c2(c);
    dk_eng_FUN_2d2d_0098(x, y);
    if (flag != 0) {
        dk_eng_FUN_2d2d_0098(x, y - 1);
        dk_eng_FUN_2d2d_0098(x + 1, y);
        dk_eng_FUN_2d2d_0098(x, y + 1);
        dk_eng_FUN_2d2d_0098(x - 1, y);
    }
}

/* 2435:194a -- rect draw in the 3x3 grid: outline cell `cell`
 * (0x13 wide, 0x11 high, origin main_zone_table[7]) in `color`. */
void dk_eng_FUN_2435_194a(dk_engine_state_t *st, int cell, int color)
{
    const dk_zone_rect_t *z;
    int x, y;
    if (!st)
        return;
    z = &st->main_zone_table[7];
    x = (cell % 3) * 0x13;
    /* (cell / 3) * 0x11 overflowed int for an extreme
     * cell; such a cell is far off-screen either way. */
    y = rend_clamp_coord(rend_clamp_i64((int64_t)(cell / 3) * 0x11));
    dk_eng_FUN_2c9c_0008((int)z->x0 + x, (int)z->y0 + y,
                         (int)z->x0 + x + 0x13,
                         (int)z->y0 + y + 0x11, color);
}

/* 2435:19b1 -- 3x3 grid line draws: the grid frame (colour 200)
 * around main_zone_table[7]'s origin. */
void dk_eng_FUN_2435_19b1(dk_engine_state_t *st)
{
    const dk_zone_rect_t *z;
    int x, y;
    if (!st)
        return;
    z = &st->main_zone_table[7];
    x = (int)z->x0;
    y = (int)z->y0;
    dk_eng_FUN_2cf6_0238(x, y, x + 0x38, 200);
    dk_eng_FUN_2cf6_0238(x, y + 0x11, x + 0x38, 200);
    dk_eng_FUN_2cf6_0238(x, y + 0x22, x + 0x38, 200);
    dk_eng_FUN_2cf6_0238(x, y + 0x33, x + 0x38, 200);
    dk_eng_FUN_2cf6_0004(x, y, x, y + 0x33, 200);
    dk_eng_FUN_2cf6_0004(x + 0x13, y, x + 0x13, y + 0x33, 200);
    dk_eng_FUN_2cf6_0004(x + 0x26, y, x + 0x26, y + 0x33, 200);
    dk_eng_FUN_2cf6_0004(x + 0x39, y, x + 0x39, y + 0x33, 200);
}

/* ------------------------------------------------------------------ */
/* 29f7                                                               */
/* ------------------------------------------------------------------ */

/* 29f7:039e -- draw one projected point: if the centred-point
 * guard (save_globals word at DGROUP 0x0312, i.e.
 * unk_30b[7], == 1 and st->unk_674E <= x) holds, return x
 * without drawing; if row > 14, row = flag >> 8 (the flag's
 * high byte -- 0 for the byte flags the caller passes); then
 * blit the point sprite. Returns x.
 *
 * The blit's source blob is NOT recovered from the decompile
 * (the call's other arguments are register-passed): the pattern
 * blob (DAT_2ac6_0156) is used, the only known blitter blob in
 * the view pipeline. See NOTES.md. */
/* 29f7:039e -- draw one projected point's sprite. Guard: if
 * DGROUP 0x0312 == 1 and y >= unk_697e (DGROUP 0x697E, signed
 * 16-bit cmp), return without drawing. (the guard
 * compares AX, which 0448 loads with the point's y -- BP holds
 * x; the port previously compared unk_697e >= x, which dropped
 * the 41px point sprite at x79..90,y74..78 from the 0bc5
 * backup scene in the 0d1e loop.) Row > 14: the sprite comes
 * from the 4fd6
 * chunk (DGROUP 0x4FD6/0x4FD8, loaded by 04dd) with mode =
 * flag. Row <= 14: the sprite comes from the 040b blob for zone
 * `flag` (the out table at view-block +0x750, one farptr per
 * zone, installed by 04dd) with mode = row. Dst is
 * frame_buffer_ptr. (rewrite: the old code guarded on
 * unk_674e vs x with the comparison inverted, passed row as the
 * mode and the never-installed pattern blob as the source.) */
int dk_eng_FUN_29f7_039e(dk_engine_state_t *st, int x, int y, int flag,
                         int row)
{
    dk_farptr_t src;
    int mode;
    if (!st)
        return x;
    if (dk_eng_rd_u16(st, 0x0312u) == 1 &&
        y >= (int)(int16_t)st->unk_697e)
        return x;
    if (row > 14) {
        src = st->unk_4fd6;
        mode = flag;
    } else {
        dk_rend_view_buffers_t vb = dk_eng_view_buffers();
        const uint8_t *t;
        if (flag < 0 || flag > 7)
            return x;
        t = vb.out;
        if (!t)
            return x;
        memcpy(&src.offset, t + (size_t)flag * 4, sizeof(uint16_t));
        memcpy(&src.segment, t + (size_t)flag * 4 + 2,
               sizeof(uint16_t));
        mode = row;
    }
    dk_eng_FUN_2ca0_0190(mode, x, y, st->frame_buffer_ptr, src);
    return x;
}

/* 29f7:0531 -- draw the current-object sprite: from buffer A[0]
 * (or (0xC3, 0x6E) when the flags word's bit 0x0004 is set),
 * via the display list (blob = the 4fd2 chunk, DGROUP 0x4FD2/
 * 0x4FD4, loaded by 04dd). The index is the building kind
 * (DGROUP 0x30C, set by 0633). The 6th word is (y - 0x43) * 8;
 * the draw runs only when it is >= 0. (fix: the old
 * code passed save_globals.unk_e4[5] as the index and the
 * never-installed view blob as the source.) */
void dk_eng_FUN_29f7_0531(dk_engine_state_t *st)
{
    dk_rend_view_buffers_t b;
    int x, y, scale_param;
    dk_farptr_t blob;
    if (!st)
        return;
    b = dk_eng_view_buffers();
    x = (int)b.buf_a[0];
    y = (int)b.buf_a[1];
    if ((rend_flags_word(st) & 4u) != 0) {
        x = 0xC3;
        y = 0x6E;
    }
    scale_param = (y - 0x43) * 8;
    if (scale_param > -1) {
        blob.offset = st->unk_4fd2;
        blob.segment = st->unk_4fd4;
        dk_eng_FUN_2d99_01c0(st, (int)dk_eng_rd_u16(st, 0x030Cu), x,
                             y, blob, scale_param);
    }
}

/* 29f7:087c -- pattern blits: walk dk_eng_view_pattern from the
 * heading-derived start index, blitting each set pattern byte's
 * sprite at the stepping x position, y 0x42. The start x is
 * 0x20 when the word at DGROUP 0x02D8 is 1, else 0x40, minus
 * ((heading & 7) << 3). The source is the exte sprite blob
 * (DGROUP 0x4FE6/0x4FE8, installed by 0a5b), not the
 * never-installed pattern blob. The destination far pointer
 * (uRam00029bc6) is unresolved; the current draw target is
 * used. */
void dk_eng_FUN_29f7_087c(dk_engine_state_t *st)
{
    int x, idx;
    dk_farptr_t src;
    if (!st)
        return;
    src.offset = st->unk_4fe6;
    src.segment = st->unk_4fe8;
    x = (dk_eng_rd_u16(st, 0x02D8u) == 1 ? 0x20 : 0x40) -
        (int)((st->save_globals.heading & 7u) << 3);
    idx = (int)((st->save_globals.heading >> 3) - 3);
    while (x < 0x140) {
        uint8_t b = dk_eng_view_pattern[(unsigned)(idx & 0x1F)];
        if ((b & 0x80u) != 0) {
            dk_eng_FUN_2ca0_0190((int)(b & 0x7Fu), x, 0x42,
                                 st->frame_buffer_ptr, src);
        }
        x += 0x40;
        idx = (idx & 0x1F) + 1;
    }
}

/* 29f7:08f8 -- scene_draw_and_present: draw the 3D view
 * (gradient fill, two quads, the dither points when
 * save_globals.unk_fe[2] == 2, main's 1055:031a, the pattern
 * blits, the 4 view structs via 00aa, then via 0448 in reverse
 * order) and present the frame when `present` is nonzero.
 * Returns the draw buffer.  The two 0168 calls' BL values are
 * unk_e4[2] and unk_e4[3] (set by 1055:05ad; at the start
 * position 1 and -1, so only the first quad draws).  unk_e4[3]
 * is stored unsigned (0xFF = -1), so it is cast through int8_t. */
char *dk_eng_scene_draw_and_present(dk_engine_state_t *st, int present)
{
    dk_rend_view_buffers_t b;
    int i;
    if (!st)
        return (char *)dk_eng_renderer_draw_buffer();
    st->save_globals.unk_30b[0x0B] = 0;
    if (present == 0 || st->save_globals.unk_fe[2] != 0 ||
        (rend_flags_word(st) & 0x1000u) != 0)
        st->save_globals.unk_30b[0x0B] = 1;
    /* The gradient fills frame_buffer_ptr, i.e. the
     * current draw target -- not always the draw buffer.  0bc5
     * swaps the target to the 6766 backup before calling here,
     * and the whole scene (gradient included) must land there
     * for 07ac to restore it each interior frame. */
    dk_eng_FUN_2998_0458(st, dk_eng_renderer_target());
    dk_eng_FUN_2998_0168(st, (int)st->save_globals.unk_e4[2]);
    dk_eng_FUN_2998_0168(st, (int)(int8_t)st->save_globals.unk_e4[3]);
    if (st->save_globals.unk_fe[2] == 2)
        dk_eng_FUN_2998_0568(st);
    dk_eng_FUN_1055_031a(st);
    dk_eng_FUN_29f7_087c(st);
    b = dk_eng_view_buffers();
    for (i = 0; i < 4; i++)
        dk_eng_FUN_2998_00aa(st, &b.structs[i]);
    for (i = 3; i >= 0; i--)
        dk_eng_FUN_29f7_0448(st, &b.structs[i]);
    if (present != 0)
        return dk_eng_FUN_2998_000e(st);
    return (char *)dk_eng_renderer_draw_buffer();
}
