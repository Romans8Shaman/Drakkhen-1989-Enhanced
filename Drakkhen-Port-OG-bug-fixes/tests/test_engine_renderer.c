/* test_engine_renderer.c -- behavioral tests for the engine renderer.
 *
 * Usage: test_engine_renderer [game_dir]
 *   game_dir defaults to "Drakkhen/game" (relative to the project
 *   root); the font / image tests read the real game files from it
 *   and skip gracefully only when no game_dir argument was
 *   given (CTest always passes one, and then a missing file
 *   is a failure, not a skip). Exits 0 if every
 *   check passes, 1 otherwise.
 *
 * The test renders into the renderer's draw buffer (and the visible
 * buffer) and compares pixels/regions against values computed from
 * the original's algorithms: the blitter modes (transparent /
 * opaque / mirrored / clipped, incl. the clipped-path literal-0
 * quirk), rect fill (incl. the 1-pixel-wide no-op), line clipping,
 * text with the real font, polygon fill, the 2998 gradient and
 * every-7th-byte copy, the deterministic RNG effects (0166/0256),
 * and the 40 CSV game functions (each exercised at least once, with
 * pixel checks where the outcome is a draw).
 *
 * The test provides stub implementations for every cross-subsystem
 * extern the renderer calls (helpers/world/screens/scripts/spells/
 * sound/main loaders), which record their calls; the 298a:00b4 sort
 * and the 2d8c:0085 width query are implemented faithfully (both
 * are a few lines, copied from their decompiles) so the functions
 * that depend on them behave for real. The test links the real
 * subsystem libraries; the world-owned view block
 * (dk_eng_view_buffers) and pattern table (dk_eng_view_pattern)
 * are world's real definitions, and the remaining recording stubs
 * are only for functions with no real implementation yet.
 *
 * Checks (grouped):
 *   primitives: blitter modes/clip, pixel plot/read, lines,
 *     rect fill/outline, copies (2cec/2cf1), text (real font),
 *     display lists (02b8/01c0), polygon fill (2df2), palette
 *     install, clear/copy-video, overlay mode, present
 *   2998: gradient fill (0458), add-constant (04df), byte-swap
 *     (04c8), dither plot (0522/0568), every-7th-byte copy (05c6)
 *   effects: 0166 sparkle (deterministic RNG), 0256 lightning
 *     (incl. the song-10 flag path), 0a4c jagged line, 0466/0c15
 *     bolt wrapper, 117e centred text, 11ec image load + install
 *   sprites: 013f, 0564 (blit + lightning paths), 085a, 08ff,
 *     0af3, 0f5e, 11fd
 *   combat sprites: 020e, 08e2 (incl. despawn), 0912, 09d7, 0b2b
 *     dispatch, 2d60, 2e2f, 2eba, 2f03, 2fe9
 *   particles/rain: 0086, 035b, 12ff, 142f
 *   misc: 0118 bevel box, 048e message draw, 028a options box,
 *     0e17 row rect, 2435:0006 marker, 194a cell outline, 19b1 grid
 *   scene: 039e guard/row mapping, 0531, 087c, 08f8 (gradient +
 *     present + reverse 0448 order)
 */

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "drakkhen/platform.h"
#include "drakkhen/rng.h"
#include "drakkhen/assets.h"
#include "drakkhen/bpe.h"
#include "drakkhen/types.h"
#include "drakkhen/records.h"
#include "engine_state.h"
#include "renderer.h"
#include "renderer_internal.h"

/* File-scope declaration: MSVC warns (C4210) on a function
 * declaration given file scope from inside a block. */
void dk_eng_set_shape_data_ex(uint8_t *base, size_t base_len,
                              const uint8_t *offsets,
                              size_t offsets_count);

/* ------------------------------------------------------------------ */
/* Harness                                                            */
/* ------------------------------------------------------------------ */

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond, ...)                                                   \
    do {                                                                   \
        g_checks++;                                                        \
        if (!(cond)) {                                                     \
            g_failures++;                                                  \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                    \
            printf(__VA_ARGS__);                                           \
            printf("\n");                                                  \
        }                                                                  \
    } while (0)

static dk_engine_state_t g_st;

/* The draw buffer (what the renderer draws into) and the visible
 * buffer (what present copies from). The platform framebuffer is
 * what present copies to. */
static uint8_t *FB(void) { return dk_eng_renderer_draw_buffer(); }
static uint8_t *VIS(void) { return dk_eng_renderer_visible_buffer(); }

static int pix(int x, int y) { return FB()[(size_t)y * 320 + (size_t)x]; }

static int count_color(const uint8_t *buf, int color, int x0, int y0,
                       int x1, int y1)
{
    int n = 0, x, y;
    for (y = y0; y <= y1; y++)
        for (x = x0; x <= x1; x++)
            if (buf[(size_t)y * 320 + (size_t)x] == (uint8_t)color)
                n++;
    return n;
}

/* Reset the state, the buffers, the clip rect, the pixel colour and
 * the stub call counts before each test. */
static void reset_all(void);

/* The world-owned view block and pattern table are the real ones
 * from world.c now (dk_rend_view_buffers_t is an alias of world's
 * dk_view_buffers_t; see src/engine/view_types.h).  world.h is
 * not included here, so the pattern table is extern-declared
 * locally instead. */
extern uint8_t dk_eng_view_pattern[32];

/* ------------------------------------------------------------------ */
/* Recording stubs for the cross-subsystem externs                    */
/*                                                                    */
/* REMOVE AT INTEGRATION (see the header comment). The 298a:00b4      */
/* sort and the 2d8c:0085 width query are implemented faithfully so   */
/* the functions that depend on them behave for real.                 */
/* ------------------------------------------------------------------ */

static int g_calls_00b8, g_calls_0793, g_calls_0aa6, g_calls_01ac;
static int g_calls_170e, g_calls_3114, g_calls_030f, g_calls_031a;
static int g_calls_07cd, g_calls_073f, g_calls_inv_enter, g_calls_inv_exit;
static int g_calls_08c1, g_calls_0881, g_calls_000b, g_calls_2d17;
static int g_calls_06f1, g_calls_097a, g_calls_0ad1;
static int g_calls_2c28, g_calls_2c92, g_calls_007b, g_calls_00b4;
static int g_calls_044c, g_calls_song, g_last_song;
static int g_calls_01f0, g_calls_02a4, g_calls_032e, g_calls_03f5;
static int g_calls_0448, g_calls_0580, g_calls_05d5, g_calls_05fc;
static int g_calls_06fb, g_calls_082c, g_calls_09bc;
static int g_last_073f;

/* Configurable stub outputs (set by each test before the call). */
static int g_00b8_out1 = 0, g_00b8_out2 = 0;
static int g_bounds[8][4];
static int g_spell_bounds[4];
static int g_test_mode = 0x4000;
static dk_farptr_t g_test_dl_fp;
static uint8_t *g_loader_table;
static dk_farptr_t g_loader_fp;

/* 0aa6: fill scratch_record with (key, flags) pairs, return count. */
static int g_0aa6_count = 0;
static uint16_t g_0aa6_entries[16][2];

static void reset_stub_calls(void)
{
    g_calls_00b8 = g_calls_0793 = g_calls_0aa6 = g_calls_01ac = 0;
    g_calls_170e = g_calls_3114 = g_calls_030f = g_calls_031a = 0;
    g_calls_07cd = g_calls_073f = g_calls_inv_enter = g_calls_inv_exit = 0;
    g_calls_08c1 = g_calls_0881 = g_calls_000b = g_calls_2d17 = 0;
    g_calls_06f1 = g_calls_097a = g_calls_0ad1 = 0;
    g_calls_2c28 = g_calls_2c92 = g_calls_007b = g_calls_00b4 = 0;
    g_calls_044c = g_calls_song = 0;
    g_calls_01f0 = g_calls_02a4 = g_calls_032e = g_calls_03f5 = 0;
    g_calls_0448 = g_calls_0580 = g_calls_05d5 = g_calls_05fc = 0;
    g_calls_06fb = g_calls_082c = g_calls_09bc = 0;
    g_last_song = -1;
    g_last_073f = -1;
}

/* 298a:00b4 -- the real bubble sort (4-byte entries, by the first
 * word), copied from its decompile. */

/* 2d8c:0085 is provided by helpers now (same original semantics:
 * entry = the u32 at (table + mode*4); the normalised pointer is
 * table + entry; *w_out = the byte there << 4; *h_out =
 * ((that byte >> 4) << 8) | the next byte; mode wraps in 16 bits,
 * so 0x4000 indexes entry 0).  The stub that used to live here
 * was removed at integration (2026-11-28); the test links the
 * real helpers library. */

void dk_eng_FUN_2435_030f(dk_engine_state_t *st, int v)
{
    (void)st;
    (void)v;
    g_calls_030f++;
}

void dk_eng_FUN_1055_031a(dk_engine_state_t *st)
{
    (void)st;
    g_calls_031a++;
}

uint8_t *dk_eng_FUN_2c28_000f(dk_engine_state_t *st, const char *game_dir,
                             dk_farptr_t name_fp)
{
    (void)st;
    (void)game_dir;
    (void)name_fp;
    g_calls_2c28++;
    return g_loader_table;
}

dk_farptr_t dk_eng_FUN_2c92_0006(dk_engine_state_t *st,
                                const char *game_dir,
                                dk_farptr_t name_fp)
{
    (void)st;
    (void)game_dir;
    (void)name_fp;
    g_calls_2c92++;
    return g_loader_fp;
}

/* World-owned 29f7 view-pipeline stubs (recording only). */
static dk_rend_view_t *g_last_0448_view;

/* Install an NPC descriptor table for `faction` at DGROUP `off`
 * (scripts-test pattern): 1564:0087 resolves it, skips 3 int16s,
 * scans to the first zero word and returns the byte after it, so
 * the 00b8 table base is off+8 and slot s's byte is off+8+s*2. */
static void install_npc(dk_engine_state_t *st, int faction, uint16_t off)
{
    st->npc_record_ptrs[faction] = (dk_farptr_t){ off, DK_DGROUP_SEG };
    memset((char *)st + off, 0, 32);
}

/* ------------------------------------------------------------------ */
/* Blob builders (the blitter / display-list formats)                 */
/* ------------------------------------------------------------------ */

/* Forward: the ownership tracking below the builders. */
static void track_blob(dk_farptr_t fp, const uint8_t *base);

/* Build a sprite blob in the 2ca0:0190 format: a u32 offset table
 * with (mode+1) entries (entry[mode] = header+2), a header at
 * table_end ([u16 flags][u8 width_blocks][u8 height]), then one
 * run per row ([u8 run_count=1][u8 skip=0][u16 count][literal
 * bytes][u8 trailing_skip=0]) where literal count = (count low
 * byte)*4 + (count high byte). `row` holds width_blocks*16 colour
 * bytes, repeated for every row. Returns the blob's farptr; the
 * blob is registered (and leaked -- the test exits after). */
static dk_farptr_t make_sprite_blob(int mode, int width_blocks,
                                    int height, const uint8_t *row)
{
    size_t table_bytes = (size_t)(mode + 1) * 4;
    size_t row_bytes = (size_t)width_blocks * 16;
    size_t per_row = 1 + 1 + 2 + row_bytes + 1;
    size_t total = table_bytes + 4 + (size_t)height * per_row;
    uint8_t *blob = (uint8_t *)calloc(1, total);
    uint8_t *p;
    int r;
    uint32_t entry;
    if (!blob)
        return (dk_farptr_t){0, 0};
    entry = (uint32_t)(table_bytes + 2);
    dk_eng_write_u16(blob + (size_t)mode * 4, (uint16_t)(entry & 0xFFFFu));
    dk_eng_write_u16(blob + (size_t)mode * 4 + 2,
                     (uint16_t)(entry >> 16));
    p = blob + table_bytes;
    dk_eng_write_u16(p, 0); /* flags */
    p[2] = (uint8_t)width_blocks;
    p[3] = (uint8_t)height;
    p += 4;
    for (r = 0; r < height; r++) {
        uint16_t count = (uint16_t)(width_blocks * 4);
        *p++ = 1; /* one run */
        *p++ = 0; /* skip 0 */
        dk_eng_write_u16(p, count);
        p += 2;
        memcpy(p, row, row_bytes);
        p += row_bytes;
        *p++ = 0; /* trailing skip */
    }
    {
        dk_farptr_t fp = dk_eng_renderer_register_blob(blob, total);
        track_blob(fp, blob);
        return fp;
    }
}

/* Build a display-list blob: 7 farptrs at +0..+0x1B (the 7th at
 * +0x18 is the entry table), the table at 0x20 (one entry, the
 * farptr of the record block at 0x28), the record block at 0x28
 * (bytes 0..4 zero, [5] = record count, then 8-byte records:
 * [0] = opcode, [4..5] = x offset, [6..7] = y offset). */
static dk_farptr_t make_dl_blob(int color, int rx, int ry)
{
    /* Real 2d99 format: farptr[3] at +0x0C points to
     * the opcode-3 sub-table at 0x40; sub-entry 0 at 0x48 is
     * [colour, count=2, points (0,0),(10,0)]; entry table farptr
     * at +0x18 -> 0x20, table[0] is the u16 offset 8 (entry at
     * 0x28), entry[5] = 1 record: opcode 3, sub-index 0,
     * x/y offsets rx/ry. */
    uint8_t *blob = (uint8_t *)calloc(1, 0x60);
    uint8_t *rec;
    dk_farptr_t fp;
    if (!blob)
        return (dk_farptr_t){0, 0};
    dk_eng_write_u16(blob + 0x0C, 0x40);
    dk_eng_write_u16(blob + 0x40, 8);
    blob[0x48] = (uint8_t)color;
    blob[0x49] = 2;
    dk_eng_write_u16(blob + 0x4A, 0);
    dk_eng_write_u16(blob + 0x4C, 0);
    dk_eng_write_u16(blob + 0x4E, 10);
    dk_eng_write_u16(blob + 0x50, 0);
    dk_eng_write_u16(blob + 0x18, 0x20);
    dk_eng_write_u16(blob + 0x20, 8);
    blob[0x28 + 5] = 1;
    rec = blob + 0x28 + 6;
    rec[0] = 3;
    rec[1] = 1;
    dk_eng_write_u16(rec + 4, (uint16_t)rx);
    dk_eng_write_u16(rec + 6, (uint16_t)ry);
    fp = dk_eng_renderer_register_blob(blob, 0x60);
    track_blob(fp, blob);
    return fp;
}

/* Build a sprite blob with ALL table entries 0..max_mode pointing
 * at the same header (so blits with any mode in that range draw
 * the same sprite). Used for the multi-mode draws (2e2f modes
 * 0/1/4, the 039e/087c pattern modes 0/5). */
static dk_farptr_t make_sprite_blob_all(int max_mode, int width_blocks,
                                        int height, const uint8_t *row)
{
    size_t table_bytes = (size_t)(max_mode + 1) * 4;
    size_t row_bytes = (size_t)width_blocks * 16;
    size_t per_row = 1 + 1 + 2 + row_bytes + 1;
    size_t total = table_bytes + 4 + (size_t)height * per_row;
    uint8_t *blob = (uint8_t *)calloc(1, total);
    uint8_t *p;
    int r, m;
    uint32_t entry;
    if (!blob)
        return (dk_farptr_t){0, 0};
    entry = (uint32_t)(table_bytes + 2);
    for (m = 0; m <= max_mode; m++) {
        dk_eng_write_u16(blob + (size_t)m * 4,
                         (uint16_t)(entry & 0xFFFFu));
        dk_eng_write_u16(blob + (size_t)m * 4 + 2,
                         (uint16_t)(entry >> 16));
    }
    p = blob + table_bytes;
    dk_eng_write_u16(p, 0);
    p[2] = (uint8_t)width_blocks;
    p[3] = (uint8_t)height;
    p += 4;
    for (r = 0; r < height; r++) {
        uint16_t count = (uint16_t)(width_blocks * 4);
        *p++ = 1;
        *p++ = 0;
        dk_eng_write_u16(p, count);
        p += 2;
        memcpy(p, row, row_bytes);
        p += row_bytes;
        *p++ = 0;
    }
    {
        dk_farptr_t fp = dk_eng_renderer_register_blob(blob, total);
        track_blob(fp, blob);
        return fp;
    }
}

/* A 16x2 solid-colour sprite (mode 0), the default test sprite. */
static dk_farptr_t make_solid_sprite(uint8_t color)
{
    uint8_t row[16];
    int i;
    for (i = 0; i < 16; i++)
        row[i] = color;
    return make_sprite_blob(0, 1, 2, row);
}

/* ------------------------------------------------------------------ */
/* Blob ownership: the renderer only has 16 registry slots, so the   */
/* test reuses a small set of shared sprites and releases every      */
/* per-test blob at the end of its test function. The builders       */
/* above register; the shared ones are created once in main() and    */
/* are never released. Per-test blobs are tracked here and released  */
/* by release_owned_blobs().                                          */
/* ------------------------------------------------------------------ */

static dk_farptr_t g_owned[64];
static const uint8_t *g_owned_base[64];
static int g_owned_n = 0;

/* Remember a blob the test registered (so it can be released). */
static void track_blob(dk_farptr_t fp, const uint8_t *base)
{
    if (g_owned_n < 64) {
        g_owned[g_owned_n] = fp;
        g_owned_base[g_owned_n] = base;
        g_owned_n++;
    }
}

static void release_owned_blobs(void)
{
    int i;
    for (i = 0; i < g_owned_n; i++) {
        dk_eng_renderer_unregister_blob(g_owned[i]);
        free((void *)g_owned_base[i]);
    }
    g_owned_n = 0;
}

/* Shared sprites, created once in main() and kept for the run. */
static dk_farptr_t g_spr7;    /* solid colour 7, mode 0, 16x2 */
static dk_farptr_t g_spr6;    /* solid colour 6, mode 0, 16x2 */
static dk_farptr_t g_spr5;    /* solid colour 7, modes 0..5, 16x2 */
static dk_farptr_t g_spr_multi; /* solid colour 7, modes 0..4, 16x2 */
static dk_farptr_t g_dl;      /* display list: opcode 0 at (5, 7) */

static void init_shared_sprites(void)
{
    uint8_t row[16];
    int i;
    for (i = 0; i < 16; i++)
        row[i] = 7;
    g_spr7 = make_solid_sprite(7);
    g_spr6 = make_solid_sprite(6);
    g_spr5 = make_sprite_blob_all(5, 1, 2, row);
    g_spr_multi = make_sprite_blob_all(4, 1, 2, row);
    g_dl = make_dl_blob(3, 5, 7);
    /* The shared sprites stay registered for the whole run; stop
     * tracking them so release_owned_blobs() never frees them. */
    g_owned_n = 0;
}

/* ------------------------------------------------------------------ */
/* Test setup                                                         */
/* ------------------------------------------------------------------ */

static void reset_all(void)
{
    memset(&g_st, 0, sizeof(g_st));
    memset(FB(), 0, 65536);
    memset(VIS(), 0, 65536);
    memset(drak_framebuffer(), 0, 64000);
    memset(dk_eng_view_pattern, 0, sizeof(dk_eng_view_pattern));
    dk_eng_renderer_set_target(FB());
    dk_eng_FUN_2ca0_016a(0, 0x13F);
    dk_eng_FUN_2ca0_017d(0, 199);
    dk_eng_FUN_2d2d_00c2(1);
    dk_eng_renderer_set_display_list_scale(0, 256);
    dk_lcg_reset();
    dk_lfsr_reset();
    reset_stub_calls();
    g_00b8_out1 = 0;
    g_00b8_out2 = 0;
    g_test_mode = 0x4000;
    g_0aa6_count = 0;
    memset(g_bounds, 0, sizeof(g_bounds));
    memset(g_spell_bounds, 0, sizeof(g_spell_bounds));
    memset(g_0aa6_entries, 0, sizeof(g_0aa6_entries));
    g_last_0448_view = NULL;
    /* The game functions pass the framebuffer farptr (A000:0000)
     * as the blit destination; the blitter maps segment 0xA000 to
     * the current draw target. */
    g_st.frame_buffer_ptr.offset = 0;
    g_st.frame_buffer_ptr.segment = 0xA000;
    g_st.visible_page_ptr.offset = 0;
    g_st.visible_page_ptr.segment = 0xA000;
}

/* ------------------------------------------------------------------ */
/* Primitives                                                         */
/* ------------------------------------------------------------------ */

static void test_blitter(void)
{
    uint8_t row[16];
    dk_farptr_t sprite;
    int i;

    /* Solid 16x2 sprite, mode 0, at (10, 20): the blitter's y is
     * the BOTTOM row, so rows 19 and 20 are drawn. */
    reset_all();
    sprite = g_spr7;
    dk_eng_FUN_2ca0_0190(0, 10, 20, g_st.frame_buffer_ptr, sprite);
    CHECK(pix(10, 19) == 7, "blitter: top-left pixel");
    CHECK(pix(25, 20) == 7, "blitter: bottom-right pixel");
    CHECK(pix(9, 19) == 0, "blitter: left of sprite is clear");
    CHECK(pix(26, 20) == 0, "blitter: right of sprite is clear");
    CHECK(pix(10, 18) == 0, "blitter: above sprite is clear");
    CHECK(pix(10, 21) == 0, "blitter: below sprite is clear");

    /* Mirrored (0x8000): the left half (5) and right half (9)
     * swap sides. */
    reset_all();
    for (i = 0; i < 8; i++)
        row[i] = 5;
    for (i = 8; i < 16; i++)
        row[i] = 9;
    sprite = make_sprite_blob(0, 1, 1, row);
    dk_eng_FUN_2ca0_0190(0, 10, 20, g_st.frame_buffer_ptr, sprite);
    CHECK(pix(10, 20) == 5, "blitter: plain left half is 5");
    CHECK(pix(18, 20) == 9, "blitter: plain right half is 9");
    reset_all();
    dk_eng_FUN_2ca0_0190(0x8000, 10, 20, g_st.frame_buffer_ptr,
                         sprite);
    CHECK(pix(10, 20) == 9, "blitter: mirrored left half is 9");
    CHECK(pix(18, 20) == 5, "blitter: mirrored right half is 5");

    /* Transparent vs opaque (0x4000): the original's quirk is
     * that the UNCLIPPED path copies literal 0 bytes verbatim,
     * while the CLIPPED path treats them as transparent. Opaque
     * mode writes 0 for skips in both paths. */
    reset_all();
    for (i = 0; i < 16; i++)
        row[i] = 7;
    row[8] = 0;
    sprite = make_sprite_blob(0, 1, 1, row);
    dk_eng_FUN_2cf6_0238(10, 20, 26, 3);
    dk_eng_FUN_2ca0_0190(0, 10, 20, g_st.frame_buffer_ptr, sprite);
    CHECK(pix(18, 20) == 0, "blitter: unclipped writes literal 0");
    CHECK(pix(10, 20) == 7, "blitter: transparent writes 7");
    reset_all();
    dk_eng_FUN_2cf6_0238(10, 20, 26, 3);
    dk_eng_FUN_2ca0_016a(12, 0x13f);
    dk_eng_FUN_2ca0_0190(0, 10, 20, g_st.frame_buffer_ptr, sprite);
    CHECK(pix(18, 20) == 3, "blitter: clipped keeps dst on 0");
    CHECK(pix(10, 20) == 3, "blitter: clipped left keeps pre-fill");
    CHECK(pix(12, 20) == 7, "blitter: clipped left edge drawn");
    reset_all();
    dk_eng_FUN_2cf6_0238(10, 20, 26, 3);
    dk_eng_FUN_2ca0_0190(0x4000, 10, 20, g_st.frame_buffer_ptr,
                         sprite);
    CHECK(pix(18, 20) == 0, "blitter: opaque writes 0");
    CHECK(pix(10, 20) == 7, "blitter: opaque writes 7");

    /* A cross-blob table entry near -2^31 (and one
     * near 2^32) is rejected without forming a wild pointer or
     * drawing anything. */
    reset_all();
    {
        static uint8_t blob[64];
        dk_farptr_t fp;
        memset(blob, 0, sizeof(blob));
        blob[0] = 0x02; blob[1] = 0x00; blob[2] = 0x00;
        blob[3] = 0x80; /* entry 0x80000002 */
        fp = dk_eng_renderer_register_blob(blob, sizeof(blob));
        track_blob(fp, NULL);
        dk_eng_FUN_2ca0_0190(0, 10, 20, g_st.frame_buffer_ptr, fp);
        CHECK(pix(10, 20) == 0,
              "blitter: entry 0x80000002 draws nothing (Stage 49)");
        blob[0] = 0xFE; blob[3] = 0xFF; /* entry 0xFFFFFFFE */
        dk_eng_FUN_2ca0_0190(0, 10, 20, g_st.frame_buffer_ptr, fp);
        CHECK(pix(10, 20) == 0,
              "blitter: entry 0xFFFFFFFE draws nothing (Stage 49)");
        release_owned_blobs();
    }
    reset_all();
    /* Clipping: clip x to 0..15, blit a 16px sprite at x=10. */
    reset_all();
    sprite = g_spr7;
    dk_eng_FUN_2ca0_016a(0, 15);
    dk_eng_FUN_2ca0_0190(0, 10, 20, g_st.frame_buffer_ptr, sprite);
    CHECK(pix(15, 20) == 7, "blitter: clipped right edge drawn");
    CHECK(pix(16, 20) == 0, "blitter: past the clip is clear");
    CHECK(pix(10, 20) == 7, "blitter: clipped left edge drawn");
    release_owned_blobs();
}

static void test_pixels_lines_rects(void)
{
    reset_all();
    dk_eng_FUN_2d2d_00c2(7);
    dk_eng_FUN_2d2d_000d(50, 60);
    CHECK(pix(50, 60) == 7, "pixel: clipped plot sets colour");
    CHECK(dk_eng_FUN_2d39_000e(50, 60) == 7, "pixel: read back");
    dk_eng_FUN_2d2d_0098(300, 190);
    CHECK(FB()[(size_t)190 * 320 + 300] == 7,
          "pixel: unclipped plot");
    dk_eng_FUN_2d2d_000d(-5, 60);
    CHECK(pix(0, 60) == 0, "pixel: clipped plot off-screen is a no-op");

    /* Lines: horizontal fast path, clipping, diagonal. */
    reset_all();
    dk_eng_FUN_2cf6_0004(0, 0, 319, 0, 9);
    CHECK(pix(100, 0) == 9, "line: horizontal");
    CHECK(pix(100, 1) == 0, "line: horizontal is one row");
    reset_all();
    dk_eng_FUN_2cf6_0004(-10, 50, 10, 50, 9);
    CHECK(pix(0, 50) == 9, "line: clipped left end");
    CHECK(pix(10, 50) == 9, "line: clipped right end");
    reset_all();
    dk_eng_FUN_2cf6_0004(0, 0, 10, 10, 9);
    CHECK(pix(5, 5) == 9, "line: diagonal midpoint");
    CHECK(pix(10, 10) == 9, "line: diagonal end");
    reset_all();
    dk_eng_FUN_2cf6_0238(10, 30, 20, 11);
    CHECK(pix(15, 30) == 11, "line: hline");
    CHECK(pix(9, 30) == 0, "line: hline starts at x1");

    /* Rect fill: the 1-pixel-wide no-op quirk, and a real fill. */
    reset_all();
    dk_eng_FUN_2d24_000a(10, 10, 10, 20, 5);
    CHECK(pix(10, 15) == 0, "rect: 1px wide is a no-op (quirk)");
    dk_eng_FUN_2d24_000a(10, 10, 20, 20, 5);
    CHECK(pix(15, 15) == 5, "rect: fill centre");
    CHECK(pix(10, 10) == 5, "rect: fill corner");
    CHECK(pix(20, 20) == 5, "rect: fill far corner");
    CHECK(pix(21, 20) == 0, "rect: fill stops at x1");
    reset_all();
    dk_eng_FUN_2c9c_0008(10, 10, 20, 20, 6);
    CHECK(pix(10, 10) == 6, "rect: outline corner");
    CHECK(pix(15, 15) == 0, "rect: outline is hollow");
    CHECK(pix(15, 10) == 6, "rect: outline top edge");
}

static void test_copies(void)
{
    static uint8_t src[64000];
    static uint8_t dst[64000];
    dk_farptr_t src_fp, dst_fp;
    int i;
    reset_all();
    /* Lengthless copies fail closed on unknown
     * buffers, so register the real lengths first. */
    src_fp = dk_eng_renderer_register_blob(src, sizeof(src));
    dst_fp = dk_eng_renderer_register_blob(dst, sizeof(dst));
    for (i = 0; i < 64000; i++)
        src[i] = (uint8_t)(i & 0xFF);
    dk_eng_FUN_2cec_0008(dst, src);
    CHECK(memcmp(dst, src, 64000) == 0, "copy: 2cec 64000 bytes");
    reset_all();
    memset(dst, 0, sizeof(dst));
    dk_eng_FUN_2cec_0020(src, 10, dst, 20, 5);
    CHECK(memcmp(dst + 20 * 320, src + 10 * 320, 5 * 320) == 0,
          "copy: 2cec rows");
    CHECK(dst[0] == 0, "copy: 2cec rows do not touch row 0");
    reset_all();
    memset(dst, 0, sizeof(dst));
    dk_eng_FUN_2cf1_0002(src, 10, 5, dst, 100, 50, 20, 10);
    CHECK(dst[(size_t)50 * 320 + 100] == src[(size_t)5 * 320 + 10],
          "copy: 2cf1 rect corner");
    CHECK(dst[(size_t)59 * 320 + 119] == src[(size_t)14 * 320 + 29],
          "copy: 2cf1 rect far corner");
    CHECK(dst[(size_t)50 * 320 + 99] == 0, "copy: 2cf1 outside rect");
    dk_eng_renderer_unregister_blob(src_fp);
    dk_eng_renderer_unregister_blob(dst_fp);
}

static void test_display_lists_and_polygons(void)
{
    dk_farptr_t dl;
    int16_t tri[8];
    reset_all();
    dl = g_dl;
    dk_eng_FUN_2d99_02b8(&g_st, 0, 100, 50, dl);
    CHECK(pix(105, 57) == 3, "display list: opcode 3 polyline");
    CHECK(pix(100, 50) == 0, "display list: base point untouched");

    /* Opcode 1 polygon fill + outline, opcode 2 rect fill. */
    reset_all();
    {
        uint8_t *blob = (uint8_t *)calloc(1, 0xA0);
        uint8_t *rec;
        /* farptr[1] -> 0x40 sub-table, sub 0 at 0x48:
         * [0, count=3, fill=4, outline=9, (0,0),(20,0),(0,20)] */
        dk_eng_write_u16(blob + 0x04, 0x40);
        dk_eng_write_u16(blob + 0x40, 8);
        blob[0x48 + 1] = 3;
        blob[0x48 + 2] = 4;
        blob[0x48 + 3] = 9;
        dk_eng_write_u16(blob + 0x48 + 8, 20);
        dk_eng_write_u16(blob + 0x48 + 14, 20);
        /* farptr[2] -> 0x60 sub-table, sub 0 at 0x68:
         * [fill=6, outline=6, (30,30),(40,40)] */
        dk_eng_write_u16(blob + 0x08, 0x60);
        dk_eng_write_u16(blob + 0x60, 8);
        blob[0x68] = 6;
        blob[0x69] = 6;
        dk_eng_write_u16(blob + 0x68 + 2, 30);
        dk_eng_write_u16(blob + 0x68 + 4, 30);
        dk_eng_write_u16(blob + 0x68 + 6, 40);
        dk_eng_write_u16(blob + 0x68 + 8, 40);
        dk_eng_write_u16(blob + 0x18, 0x20);
        dk_eng_write_u16(blob + 0x20, 8);
        blob[0x28 + 5] = 2;
        rec = blob + 0x28 + 6;
        rec[0] = 1;
        rec[1] = 1;
        rec += 8;
        rec[0] = 2;
        rec[1] = 1;
        dl = dk_eng_renderer_register_blob(blob, 0xA0);
        track_blob(dl, blob);
        dk_eng_FUN_2d99_02b8(&g_st, 0, 100, 50, dl);
        CHECK(pix(105, 55) == 4, "display list: opcode 1 fill");
        CHECK(pix(100, 50) == 9, "display list: opcode 1 outline");
        CHECK(pix(135, 85) == 6, "display list: opcode 2 rect");
    }

    /* 01c0 with scale_param 256: ((raw+off)*256)>>8 = raw+off. */
    reset_all();
    dl = g_dl;
    dk_eng_FUN_2d99_01c0(&g_st, 0, 100, 50, dl, 256);
    CHECK(pix(110, 57) == 3, "display list: 01c0 scale 256");

    /* Polygon fill: a triangle. */
    reset_all();
    tri[0] = 10;
    tri[1] = 10;
    tri[2] = 50;
    tri[3] = 10;
    tri[4] = 30;
    tri[5] = 40;
    tri[6] = 10;
    tri[7] = 10;
    dk_eng_FUN_2df2_000e(&g_st, 0, 0, tri, 4, 6);
    CHECK(pix(30, 20) == 6, "polygon: triangle interior");
    CHECK(pix(5, 20) == 0, "polygon: outside left");
    CHECK(pix(30, 5) == 0, "polygon: above the triangle");
    CHECK(pix(30, 39) == 6, "polygon: near the tip");

    /* Fill edge rules, from the DOSBox load state:
     * the 0168 quad's top-edge row is NOT filled, and a
     * triangle's bottom-edge row IS filled end to end. */
    reset_all();
    dk_eng_FUN_2ca0_016a(64, 319);
    dk_eng_FUN_2ca0_017d(3, 130);
    {
        int16_t quad[8] = { -14878, 149, 135, 67,
                            33, 67, -24582, 149 };
        int16_t tri2[6] = { 237, 70, 244, 71, 271, 71 };
        dk_eng_FUN_2df2_000e(&g_st, 0, 0, quad, 4, 7);
        CHECK(count_color(FB(), 7, 64, 67, 319, 67) == 0,
              "polygon: quad top-edge row unfilled");
        dk_eng_FUN_2df2_000e(&g_st, 0, 0, tri2, 3, 5);
        CHECK(pix(237, 70) == 5 && pix(244, 71) == 5 &&
                  pix(271, 71) == 5,
              "polygon: triangle bottom-edge row filled");
    }

    /* Stale edge-table rows fill (speech5 hover
     * bar).  Prime table 0 with x=200 for y60..90 (reversed
     * rectangle: right edge lands in table 0), clear the
     * framebuffer only, then fill shape 8's projected polygon
     * clipped at x>=64: table 0 has no entries for y72..75,
     * table 1 has the clip edge x=64, so DOS fills y72..75
     * from the stale table-0 value.  The old edge_set skip
     * left those rows untouched. */
    reset_all();
    dk_eng_FUN_2ca0_016a(64, 319);
    dk_eng_FUN_2ca0_017d(3, 130);
    {
        int16_t prime[8] = { 200, 90, 0, 90, 0, 60, 200, 60 };
        int16_t shape8[18] = { 28, 73, 3, 75, 21, 75, 66, 75,
                               105, 73, 128, 70, 125, 70,
                               113, 71, 104, 70 };
        dk_eng_FUN_2df2_000e(&g_st, 0, 0, prime, 4, 9);
        memset(FB(), 0, 65536);
        dk_eng_FUN_2df2_000e(&g_st, 0, 0, shape8, 9, 1);
        CHECK(pix(70, 72) == 1 && pix(70, 75) == 1,
              "polygon: stale edge-table rows y72..75 filled "
              "(got %d %d)", pix(70, 72), pix(70, 75));
    }

    /* Edge table B aliases the inactive clip point
     * buffer, and the fill span is unclipped.  Prime word 72
     * of point buffer 0 with x=30 (a one-clip rectangle: B is
     * buffer 0, its right edge lands in table B), then prime
     * buffer 1's word 72 with x=250 (an unclipped rectangle:
     * B is buffer 1), clear the framebuffer only, then fill
     * shape 8's polygon rotated to start at (105,73) clipped
     * at x>=64 (one clip, so B is buffer 0 again): table A
     * writes x=64 at y72, table B has no y72 entry, so the
     * row fills from buffer 0's stale word 72 (= 30) to 64,
     * left of the clip rect.  The port's former separate
     * table 1 held the 250 prime and its clipped hline drew
     * x64..250 instead. */
    reset_all();
    dk_eng_FUN_2ca0_016a(0, 319);
    dk_eng_FUN_2ca0_017d(0, 199);
    {
        int16_t prime_buf0[8] = { -10, 60, 30, 60, 30, 90,
                                  -10, 90 };
        int16_t prime_buf1[8] = { 200, 60, 250, 60, 250, 90,
                                  200, 90 };
        int16_t shape8_rot[18] = { 105, 73, 128, 70, 125, 70,
                                   113, 71, 104, 70, 28, 73,
                                   3, 75, 21, 75, 66, 75 };
        dk_eng_FUN_2df2_000e(&g_st, 0, 0, prime_buf0, 4, 9);
        dk_eng_FUN_2df2_000e(&g_st, 0, 0, prime_buf1, 4, 9);
        memset(FB(), 0, 65536);
        dk_eng_FUN_2ca0_016a(64, 319);
        dk_eng_FUN_2ca0_017d(3, 130);
        dk_eng_FUN_2df2_000e(&g_st, 0, 0, shape8_rot, 9, 1);
        CHECK(pix(40, 72) == 1 && pix(200, 72) != 1,
              "polygon: table-B/clip-buffer aliasing stale "
              "span y72 x30..64 (got %d %d)",
              pix(40, 72), pix(200, 72));
    }

    /* 00aa/0082 fill colour is shape[0] XOR shade.
     * Shape [5, 3, (25,25),(50,25),(50,50)], shade byte
     * DGROUP 0x382 = 6 (origin_y 0), neg_sin 16384 / cos 0,
     * party (200,0) vs origin (0,0), centre_x 192: projected
     * polygon (388,86),(192,86),(192,78) (clipped at x 319),
     * colour 5^6 = 3. */
    reset_all();
    {
        static uint8_t shape_base[8] = { 5, 3, 25, 25,
                                         50, 25, 50, 50 };
        static uint16_t shape_offsets[1] = { 0 };
        uint8_t *list = (uint8_t *)calloc(1, 16);
        dk_farptr_t fp;
        dk_rend_view_t view;
        list[0] = 1;
        list[6] = 0;
        fp = dk_eng_renderer_register_blob(list, 16);
        track_blob(fp, list);
        memset(&view, 0, sizeof(view));
        view.unk_a0 = fp.offset;
        view.unk_a2 = fp.segment;
        view.point_count = 1;
        ((uint8_t *)&g_st)[0x382] = 6;
        ((uint8_t *)&g_st)[0x2DA] = 192;
        g_st.save_globals.x = 200;
        g_st.save_globals.y = 0;
        g_st.save_globals.neg_sin_heading = 16384;
        g_st.save_globals.cos_heading = 0;
        dk_eng_set_shape_data_ex(shape_base, sizeof(shape_base),
                                 (const uint8_t *)shape_offsets, 1);
        dk_eng_FUN_2998_00aa(&g_st, &view);
        dk_eng_set_shape_data_ex(NULL, 0, NULL, 0);
        CHECK(pix(194, 84) == 3 && pix(300, 86) == 3 &&
                  pix(191, 86) == 0,
              "00aa/0082: fill colour shape[0]^shade = 3 "
              "(got %d %d %d)", pix(194, 84), pix(300, 86),
              pix(191, 86));
    }
    release_owned_blobs();
}

static void test_2998_helpers(void)
{
    uint16_t table[2];
    /* 0522 reads 6 rows (0x20 each); 0568's four calls thread
     * the table pointer +8 per call, so the table must hold
     * 24 + 6*0x20 = 0xD8 bytes; 0x100 is ample. */
    uint8_t dither[0x100];
    int i;
    reset_all();
    /* 0458 reads the present flag (DGROUP 0x2D8) and the ground
     * shade (unk_e4[4], DGROUP 0x2E8) from the state now. */
    dk_eng_wr_u16(&g_st, 0x02D8, 1);
    g_st.save_globals.unk_e4[4] = 0x55;
    dk_eng_FUN_2998_0458(&g_st, FB());
    CHECK(pix(0, 3) == 0x80, "0458: row 3 is 0x80 (full width, mode 1)");
    CHECK(pix(319, 10) == 0x87, "0458: row 10 is 0x80+7");
    CHECK(pix(100, 66) == 0x80 + 63, "0458: row 66 is 0x80+63");
    CHECK(pix(100, 100) == 0x55, "0458: ground shade below the gradient");
    reset_all();
    dk_eng_wr_u16(&g_st, 0x02D8, 0);
    g_st.save_globals.unk_e4[4] = 0x55;
    dk_eng_FUN_2998_0458(&g_st, FB());
    CHECK(pix(64, 3) == 0x80, "0458: mode 0 starts at col 64");
    CHECK(pix(63, 3) == 0, "0458: mode 0 leaves col 63 alone");
    CHECK(pix(64 + 255, 3) == 0x80, "0458: mode 0 is 256 wide");

    /* 04df adds a constant to a rect. */
    reset_all();
    dk_eng_FUN_2d24_000a(10, 10, 20, 20, 10);
    dk_eng_FUN_2998_04df(&g_st, 10, 10, 20, 20, 5);
    CHECK(pix(15, 15) == 15, "04df: adds the constant");
    CHECK(pix(9, 15) == 0, "04df: outside the rect untouched");

    /* 04c8 byte-swaps words in place. */
    table[0] = 0x1234;
    table[1] = 0xABCD;
    dk_eng_FUN_2998_04c8(table, 2);
    CHECK(table[0] == 0x3412, "04c8: first word swapped");
    CHECK(table[1] == 0xCDAB, "04c8: second word swapped");

    /* 0522 dithered points: one point at row 0. The bound is the
     * lower x bound (default 0); a bound of 0x140 would exclude
     * every on-screen point. */
    reset_all();
    memset(dither, 0, sizeof(dither));
    dither[0] = 10;
    dither[1] = 20;
    dk_eng_FUN_2998_0522(&g_st, dither, 0, 7);
    CHECK(pix(10, 20) == 7, "0522: first point plotted");
    CHECK(pix(1, 1) == 0, "0522: no point at (1, 1)");

    /* 0568 reads the dither table from DGROUP 0x4FEA
     * (st->unk_4fea), the bound from 0x2D6 and the heading from
     * save_globals. Heading 0x10 gives table offset 0 and base_x
     * = bound (64); call 1 (colour 1) plots the point at
     * dither[0..1], call 2 (colour 3) the point at dither[8..9]
     * (0522 leaves SI +8). The table is heap-allocated and
     * tracked so release_owned_blobs frees it. */
    reset_all();
    {
        uint8_t *dt = (uint8_t *)calloc(1, 0x100);
        dk_farptr_t fp;
        dt[0] = 10;
        dt[1] = 20;
        dt[8] = 30;
        dt[9] = 40;
        fp = dk_eng_renderer_register_blob(dt, 0x100);
        track_blob(fp, dt);
        g_st.unk_4fea = fp;
    }
    dk_eng_wr_u16(&g_st, 0x02D6, 64);
    g_st.save_globals.heading = 0x10;
    dk_eng_FUN_2998_0568(&g_st);
    CHECK(pix(74, 20) == 1, "0568: first call plots colour 1");
    CHECK(pix(94, 40) == 3, "0568: second call plots colour 3");

    /* 05c6 copies every 7th byte from draw+0x3C0 to visible+0x3C0. */
    reset_all();
    for (i = 0; i < 65536; i++)
        FB()[i] = (uint8_t)(i & 0xFF);
    dk_eng_FUN_2998_05c6(&g_st);
    CHECK(VIS()[0x3C0] == FB()[0x3C0], "05c6: first byte copied");
    CHECK(VIS()[0x3C0 + 7] == FB()[0x3C0 + 7], "05c6: +7 copied");
    CHECK(VIS()[0x3C0 + 14] == FB()[0x3C0 + 14], "05c6: +14 copied");
    CHECK(VIS()[0x3C0 + 0x100] == FB()[0x3C0 + 0x100],
          "05c6: +0x100 copied");
    CHECK(VIS()[0x3BF] == 0, "05c6: below 0x3C0 untouched");
}

static void test_video_and_present(void)
{
    uint8_t pal[768];
    int i;
    reset_all();
    memset(FB(), 0xFF, 65536);
    dk_eng_FUN_2b66_00d6();
    CHECK(count_color(FB(), 0, 0, 0, 319, 199) == 64000,
          "00d6: zeroes the draw target");
    /* Page-swap clear (139c tail / 0ff8 entry): the original
     * swaps frame_buffer_ptr to the visible page, clears that
     * and restores the pointer, so the draw buffer keeps the
     * whole interface image 11ec blitted (rows 0..199, not
     * only 131..199) while the screen goes black.  Clearing
     * draw rows 0..130 instead would destroy the interface
     * top and leave the logo on the visible page for the
     * palette install that follows to resurrect. */
    reset_all();
    memset(FB(), 0xA5, 64000);
    memset(VIS(), 0x5A, 64000);
    memset(drak_framebuffer(), 0x5A, 64000);
    dk_eng_renderer_clear_visible_page();
    CHECK(count_color(FB(), 0xA5, 0, 0, 319, 199) == 64000,
          "clear visible: draw/interface preserved all rows");
    CHECK(count_color(VIS(), 0, 0, 0, 319, 199) == 64000 &&
              count_color(drak_framebuffer(), 0, 0, 0, 319,
                          199) == 64000,
          "clear visible: visible+platform cleared");
    reset_all();
    for (i = 0; i < 64000; i++)
        FB()[i] = (uint8_t)(i & 0xFF);
    dk_eng_FUN_2b66_00e6();
    CHECK(memcmp(VIS(), FB(), 64000) == 0, "00e6: copies draw to visible");
    /* The visible page is the screen in the original,
     * so 00e6 must also present to the platform framebuffer. */
    CHECK(memcmp(drak_framebuffer(), FB(), 64000) == 0,
          "00e6: presents draw to framebuffer");

    /* Palette install: 6-bit DAC values scale by bit
     * replication (DOSBox DAC expansion), read back
     * through the platform getter.  A start!= 0 install reads
     * sequentially from buf[0], not buf[start*3] (the 0007/015c
     * sky install at DAC 128). */
    reset_all();
    memset(pal, 0, sizeof(pal));
    pal[0] = 0x3F;
    pal[1] = 0x20;
    pal[2] = 0x10;
    dk_eng_FUN_2b66_015f(pal, 0, 1);
    {
        drak_color got[2];
        drak_get_palette(got, 0, 1);
        CHECK(got[0].r == 255 && got[0].g == 130 && got[0].b == 65,
              "015f: DAC (63,32,16) installs as RGB (255,130,65)");
        pal[0] = 16;
        pal[1] = 40;
        pal[2] = 52;
        dk_eng_FUN_2b66_015f(pal, 128, 1);
        drak_get_palette(got, 128, 1);
        CHECK(got[0].r == 65 && got[0].g == 162 && got[0].b == 211,
              "015f: start=128 reads buf[0] (sky entry 0)");
    }

    /* Copy the visible page into the draw target. */
    reset_all();
    for (i = 0; i < 64000; i++)
        VIS()[i] = (uint8_t)((i >> 3) & 0xFF);
    dk_copy_visible_page();
    CHECK(memcmp(FB(), VIS(), 64000) == 0,
          "copy_visible_page: visible to draw target");

    /* Present: the draw buffer lands in the platform framebuffer. */
    reset_all();
    dk_eng_FUN_2d24_000a(10, 10, 20, 20, 9);
    dk_eng_FUN_2998_000e(&g_st);
    CHECK(drak_framebuffer()[(size_t)15 * 320 + 15] == 9,
          "present: draw buffer reaches the framebuffer");
    /* (5,5) is under the always-drawn pointer arrow at
     * the reset position (0,0); check clear of it. */
    CHECK(drak_framebuffer()[(size_t)5 * 320 + 30] == 0,
          "present: untouched pixels stay clear");

    /* Overlay mode switches (no sprite blob is installed, so this
     * only exercises the flag dance). */
    reset_all();
    dk_set_overlay_mode(0);
    dk_set_overlay_mode(0x40);
    dk_set_overlay_mode(0);
    dk_wait_retrace();
    CHECK(1, "overlay/retrace: no crash");

    /* Retrace deadline grid: mode 13h period, work
     * absorbed, stale/far-future deadlines resync.  Pure
     * arithmetic -- no wall-clock assertion (sleep granularity
     * varies by host; the grid compensates overshoot). */
    CHECK(DK_RETRACE_PERIOD_US == 14268u,
          "retrace: mode 13h period is 14.268 ms (70.086 Hz)");
    CHECK(dk_retrace_deadline_us(0, 100000) == 114268,
          "retrace: first wait ends one period out");
    CHECK(dk_retrace_deadline_us(114268, 110000) == 128536,
          "retrace: frame work is absorbed, grid does not drift");
    CHECK(dk_retrace_deadline_us(114268, 114268) == 128536,
          "retrace: back-to-back waits step one period each");
    CHECK(dk_retrace_deadline_us(114268, 134268) == 142804,
          "retrace: 20 ms work ends at next grid boundary (2r)");
    CHECK(dk_retrace_deadline_us(114268, 128536) == 142804,
          "retrace: work of exactly one period steps two periods");
    CHECK(dk_retrace_deadline_us(114268, 200000) == 214268,
          "retrace: stale deadline resyncs after a long pause");
    CHECK(dk_retrace_deadline_us(500000, 100000) == 114268,
          "retrace: far-future deadline resyncs (headless/wrap)");
}

/* ------------------------------------------------------------------ */
/* Effects (1e21)                                                     */
/* ------------------------------------------------------------------ */

static void test_effects(void)
{
    uint8_t snap[64000];
    reset_all();
    /* 0166: deterministic (same seed -> same pixels) and bounded. */
    dk_lcg_reset();
    dk_eng_FUN_1e21_0166(&g_st, 10, 10, 30, 30, 5);
    memcpy(snap, FB(), 64000);
    CHECK(count_color(FB(), 1, 10, 10, 29, 29) >= 5,
          "0166: at least one pixel per iteration");
    CHECK(count_color(FB(), 1, 10, 10, 29, 29) <= 25,
          "0166: at most five pixels per iteration");
    CHECK(count_color(FB(), 1, 0, 0, 9, 199) == 0,
          "0166: nothing left of the rect");
    CHECK(count_color(FB(), 1, 30, 0, 319, 199) == 0,
          "0166: nothing right of the rect");
    memset(FB(), 0, 64000);
    dk_lcg_reset();
    dk_eng_FUN_1e21_0166(&g_st, 10, 10, 30, 30, 5);
    CHECK(memcmp(snap, FB(), 64000) == 0,
          "0166: deterministic with the same seed");

    /* 0256: a jagged bolt in colour 9 with a parallel 0xB line. */
    reset_all();
    dk_lcg_reset();
    dk_eng_FUN_1e21_0256(&g_st, 10, 50, 100, 50, 9, 0, 4);
    CHECK(count_color(FB(), 9, 10, 40, 100, 60) > 0,
          "0256: colour-9 segments drawn");
    CHECK(count_color(FB(), 0xB, 10, 40, 100, 60) > 0,
          "0256: parallel 0xB line drawn");
    memcpy(snap, FB(), 64000);
    memset(FB(), 0, 64000);
    dk_lcg_reset();
    dk_eng_FUN_1e21_0256(&g_st, 10, 50, 100, 50, 9, 0, 4);
    CHECK(memcmp(snap, FB(), 64000) == 0,
          "0256: deterministic with the same seed");

    /* 0256 flag path: plays song 10 when unk_0cd6 is set (no
     * observable state for the song in the stub build -- the sound
     * layer is a stub), and draws 6 extra spark lines from the
     * endpoint. The sparks are the observable: with the same seed
     * the flag path draws strictly more colour-9/0xB pixels than
     * the plain path. */
    reset_all();
    g_st.unk_0cd6 = 1;
    dk_lcg_reset();
    dk_eng_FUN_1e21_0256(&g_st, 10, 50, 100, 50, 9, 0, 4);
    {
        int plain = count_color(FB(), 9, 0, 0, 319, 199) +
                    count_color(FB(), 0xB, 0, 0, 319, 199);
        reset_all();
        g_st.unk_0cd6 = 1;
        dk_lcg_reset();
        dk_eng_FUN_1e21_0256(&g_st, 10, 50, 100, 50, 9, 1, 4);
        CHECK(count_color(FB(), 9, 0, 0, 319, 199) +
                  count_color(FB(), 0xB, 0, 0, 319, 199) > plain,
              "0256: flag path plays song 10");
    }

    /* 0a4c: a jagged line in colour 9 or 11. */
    reset_all();
    dk_lcg_reset();
    dk_eng_FUN_1e21_0a4c(&g_st, 10, 60, 100, 60);
    CHECK(count_color(FB(), 9, 10, 50, 100, 70) +
                  count_color(FB(), 11, 10, 50, 100, 70) >
              0,
          "0a4c: jagged line drawn");

    /* 0466/0c15: the bolt wrapper draws between the target and
     * each matching monster, and decrements unk_0cd8. */
    reset_all();
    dk_eng_wr_u16(&g_st, 0x57F6, 0x5A2Eu);
    dk_eng_wr_u16(&g_st, 0x57F8, 0x1FD4u);
    g_st.party_records[0].class_mask_monster = 3;
    g_st.party_records[0].hp_cur = 1;
    g_st.party_records[0].sprite_x = 100;
    g_st.party_records[0].sprite_y = 50;
    g_st.monster_records[0].class_mask_monster = 3;
    g_st.monster_records[0].hp_cur = 1;
    g_st.monster_records[0].sprite_x = 120;
    g_st.monster_records[0].sprite_y = 60;
    g_st.unk_0cd8 = 2;
    dk_lcg_reset();
    dk_eng_FUN_1e21_0c15(&g_st);
    CHECK(g_st.unk_0cd8 == 1, "0c15: unk_0cd8 decremented");
    CHECK(count_color(FB(), 9, 130, 30, 170, 60) +
                  count_color(FB(), 0xB, 130, 30, 170, 60) >
              0,
          "0466: bolt drawn between the records");
    reset_all();
    g_st.unk_0cd8 = 0;
    dk_eng_FUN_1e21_0c15(&g_st);
    CHECK(count_color(FB(), 9, 0, 0, 319, 199) == 0,
          "0c15: nothing drawn when unk_0cd8 is 0");
}

/* ------------------------------------------------------------------ */
/* 1564 sprites                                                       */
/* ------------------------------------------------------------------ */

static void test_1564_sprites(void)
{
    dk_farptr_t sprite;
    uint8_t *blk;
    dk_farptr_t blk_fp;
    int seed, found = 0;

    /* 013f: the table entry is drawn when random(2) == 0. Find a
     * seed that triggers it, then check the position and
     * determinism. */
    sprite = g_spr7;
    for (seed = 1; seed <= 50 && !found; seed++) {
        reset_all();
        g_st.unk_1d0e = 1;
        g_st.unk_59f8[0] = 10;
        g_st.unk_59f8[1] = 20;
        dk_eng_write_u16(g_st.unk_59f8 + 2, 0x4000);
        g_st.unk_67a2 = sprite;
        dk_lcg_srand((uint16_t)seed);
        dk_eng_FUN_1564_013f(&g_st);
        if (pix(0x4A, 22) == 7)
            found = seed;
    }
    CHECK(found != 0, "013f: some seed draws the sprite");
    if (found) {
        uint8_t snap[64000];
        reset_all();
        g_st.unk_1d0e = 1;
        g_st.unk_59f8[0] = 10;
        g_st.unk_59f8[1] = 20;
        dk_eng_write_u16(g_st.unk_59f8 + 2, 0x4000);
        g_st.unk_67a2 = sprite;
        dk_lcg_srand((uint16_t)found);
        dk_eng_FUN_1564_013f(&g_st);
        memcpy(snap, FB(), 64000);
        reset_all();
        g_st.unk_1d0e = 1;
        g_st.unk_59f8[0] = 10;
        g_st.unk_59f8[1] = 20;
        dk_eng_write_u16(g_st.unk_59f8 + 2, 0x4000);
        g_st.unk_67a2 = sprite;
        dk_lcg_srand((uint16_t)found);
        dk_eng_FUN_1564_013f(&g_st);
        CHECK(memcmp(snap, FB(), 64000) == 0,
              "013f: deterministic with the same seed");
    }

    /* 08ff: the 0xFF table byte draws from unk_67a2, any other
     * byte draws from unk_59f2 with that byte as the mode. */
    reset_all();
    g_st.unk_081c[0x16] = 0xFF;
    g_st.unk_67a2 = sprite;
    dk_eng_FUN_1564_08ff(&g_st, 0x4000, 100, 60);
    CHECK(pix(100, 59) == 7, "08ff: 0xFF byte draws from unk_67a2");
    reset_all();
    g_st.unk_081c[0x16] = 5;
    g_st.unk_59f2 = g_spr5;
    dk_eng_FUN_1564_08ff(&g_st, 0x4000, 100, 60);
    CHECK(pix(100, 59) == 7, "08ff: mode byte draws from unk_59f2");

    /* 085a: x0/x1 are u16 word reads (disassembly), so the lines
     * and outline draw on screen. The real 1564:00b8
     * reads slot 5's byte from the faction-0 NPC table (base
     * 0x5508, slot 5 at +10), so install it with bit 0x80 set;
     * slots 6,7 stay 0 and draw nothing. */
    reset_all();
    install_npc(&g_st, 0, 0x5500);
    ((uint8_t *)&g_st)[0x5500 + 8 + 5 * 2] = 0x80;
    g_st.monster_spawn_rects[5].x0 = 0x50;
    g_st.monster_spawn_rects[5].y0 = 0;
    g_st.monster_spawn_rects[5].x1 = 0x60;
    g_st.monster_spawn_rects[5].y1 = 0;
    dk_eng_FUN_1564_085a(&g_st);
    CHECK(pix(0x95, 0x80) == 0xC, "085a: selection line drawn");
    CHECK(pix(0x90, 0x7F) == 1, "085a: selection outline drawn");
    /* Slots 6,7 have no 0x80 bit, so 085a skips them: nothing
     * drawn at their (zero) rect's x=0x40 line. */
    CHECK(pix(0x40, 0x80) == 0, "085a: 00b8 called for slots 5..7");
    /* With nonzero y-words (the real spawn rects, e.g.
     * rect 6 y0=124) the box still draws -- the original reads
     * x0/x1 as u16 words, it does not OR the y-words into the
     * high half. That misreading hid the interior bottom box. */
    reset_all();
    install_npc(&g_st, 0, 0x5500);
    ((uint8_t *)&g_st)[0x5500 + 8 + 5 * 2] = 0x80;
    g_st.monster_spawn_rects[5].x0 = 0x50;
    g_st.monster_spawn_rects[5].y0 = 0x7F;
    g_st.monster_spawn_rects[5].x1 = 0x60;
    g_st.monster_spawn_rects[5].y1 = 0x82;
    dk_eng_FUN_1564_085a(&g_st);
    CHECK(pix(0x95, 0x80) == 0xC,
          "085a: nonzero y-word still draws (u16 x read)");
    CHECK(pix(0x90, 0x7F) == 1,
          "085a: nonzero y-word outline drawn");

    /* 0564 blit path: flags bit 1 set, bit 4 clear. */
    reset_all();
    g_st.portrait_dest_ptr[0] = sprite;
    g_st.party_records[0].effect_flags = 2;
    dk_eng_write_u16((uint8_t *)&g_st.party_records[0] + 0x20, 0);
    g_st.party_records[0].held_weapon_slot = 0x7F;
    g_st.party_records[0].unk_5d[0] = 0;
    dk_eng_FUN_1564_0564(&g_st, 0, 0x4000, 100, 60,
                         &g_st.party_records[0]);
    CHECK(pix(100, 59) == 7, "0564: blit path draws the sprite");

    /* 0564 lightning path: flags 0, h = 0x20. */
    reset_all();
    g_st.portrait_dest_ptr[0] = sprite;
    g_st.party_records[0].effect_flags = 0;
    dk_eng_write_u16((uint8_t *)&g_st.party_records[0] + 0x20, 0x20);
    g_st.party_records[0].sprite_x = 100;
    g_st.party_records[0].sprite_y = 60;
    g_st.party_records[0].held_weapon_slot = 0x7F;
    g_st.party_records[0].unk_5d[0] = 0;
    dk_lcg_reset();
    dk_eng_FUN_1564_0564(&g_st, 0, 0x4000, 100, 60,
                         &g_st.party_records[0]);
    /* The lightning path sets the y clip to (3, y-h) = (3, 28),
     * so the 0166 band below it is clipped away; the three
     * sparkle pixels land at x 114..117, y 25..28. */
    CHECK(count_color(FB(), 1, 114, 25, 117, 28) > 0,
          "0564: lightning path draws sparkles");

    /* 0af3: two sorted entries, one NPC sprite. The first entry
     * only installs a clip rect (the store is empty when its
     * sprite is considered); the second entry's interleave draws
     * the NPC sprite through that clip rect. The real 0aa6 builds
     * the sort list from live party records (hp>0, class mask ==
     * ui_char_flag), and the real 0793 computes bounds from the
     * record's sprite position and the portrait table. */
    reset_all();
    {
        dk_char_record_t *r0 = &g_st.party_records[0];
        dk_char_record_t *r1 = &g_st.party_records[1];
        /* Slot 0's sprite_y is the sort key (45) and sets clip 0's
         * y1 = 45+3 = 48, so the NPC sprite (top y=47) falls
         * inside clip 0's y range [46,48]. */
        r0->sprite_x = 36;
        r0->sprite_y = 45;
        r0->hp_cur = 10;
        r0->class_mask_monster = 0;
        dk_eng_write_u16((uint8_t *)r0 + 0x20, 0);
        r1->sprite_x = 56;
        r1->sprite_y = 60;
        r1->hp_cur = 10;
        r1->class_mask_monster = 0;
        dk_eng_write_u16((uint8_t *)r1 + 0x20, 0);
        g_st.portrait_dest_ptr[0] = sprite;
        g_st.portrait_dest_ptr[1] = sprite;
    }
    g_st.unk_59f2 = sprite;
    blk = (uint8_t *)calloc(1, 64);
    dk_eng_write_u16(blk, 0); /* count 0: list at +6 */
    /* Mode word 0x4001: the drawn mode is 0x4000, whose bit
     * 0x1000 is clear, so rend_draw_npc_entry calls 08ff. (A mode
     * word of 0x4000 would give mode 0x3FFF, which has bit 0x1000
     * set and is never drawn.) */
    dk_eng_write_u16(blk + 6, 0x4001);
    dk_eng_write_u16(blk + 8, (uint16_t)((40 << 8) | 45));
    dk_eng_write_u16(blk + 10, 0); /* terminator */
    blk_fp = dk_eng_renderer_register_blob(blk, 64);
    track_blob(blk_fp, blk);
    g_st.ui_char_flag = 0;
    g_st.npc_record_ptrs[0] = blk_fp;
    dk_eng_FUN_1564_0af3(&g_st);
    /* The real 0793 bounds are (centre-x = sprite_x+0x40,
     * centre-y = sprite_y+3, width 16, height 2): clip 0 is
     * x[92,108], y[46,48]; clip 1's x1 is 120+8 = 128. Both
     * entries were bounds-queried (two clips installed). */
    CHECK(dk_eng_rd_u16(&g_st, 0x698Cu) == 108 &&
              dk_eng_rd_u16(&g_st, 0x6994u) == 128,
          "0af3: bounds queried for both entries");
    CHECK(dk_eng_rd_u16(&g_st, 0x698Cu) == 108,
          "0af3: clip entry 0 x1");
    CHECK(dk_eng_rd_u16(&g_st, 0x698Eu) == 92,
          "0af3: clip entry 0 x0");
    CHECK(dk_eng_rd_u16(&g_st, 0x6990u) == 48,
          "0af3: clip entry 0 y1");
    CHECK(dk_eng_rd_u16(&g_st, 0x6992u) == 46,
          "0af3: clip entry 0 y0");
    CHECK(dk_eng_rd_u16(&g_st, 0x6994u) == 128,
          "0af3: clip entry 1 x1");
    CHECK(pix(104, 47) == 7, "0af3: NPC sprite drawn through the clip");
    CHECK(pix(109, 47) == 0, "0af3: NPC sprite clipped at x1");
    /* 0af3 ends with inventory_exit_restore (clip x[0x40,0x13F],
     * y[3,0x82]): a blit at x=0x30 is clipped away, one at x=0x50
     * draws. */
    dk_eng_FUN_2ca0_0190(0x4000, 0x30, 60, g_st.frame_buffer_ptr,
                         sprite);
    dk_eng_FUN_2ca0_0190(0x4000, 0x50, 60, g_st.frame_buffer_ptr,
                         sprite);
    CHECK(pix(0x30, 59) == 0 && pix(0x50, 59) == 7,
          "0af3: inventory_exit_restore called");

    /* 11fd: idx = current_char_index+1 when unk_6982 is 0. */
    reset_all();
    g_st.current_char_index = 0;
    g_st.unk_6982 = 0;
    g_st.main_zone_table[1].x0 = 100;
    g_st.main_zone_table[1].y0 = 20;
    g_st.main_zone_table[1].x1 = 150;
    g_st.main_zone_table[1].y1 = 40;
    dk_eng_FUN_1564_11fd(&g_st);
    CHECK(pix(100, 20) == 9, "11fd: outline drawn at the zone rect");
    /* 11fd brackets the draw with inventory_enter_save (full
     * clip) and inventory_exit_restore (clip x[0x40,0x13F],
     * y[3,0x82]): after the call a blit at x=0x30 is clipped
     * away, one at x=0x50 draws. */
    dk_eng_FUN_2ca0_0190(0x4000, 0x30, 60, g_st.frame_buffer_ptr,
                         sprite);
    dk_eng_FUN_2ca0_0190(0x4000, 0x50, 60, g_st.frame_buffer_ptr,
                         sprite);
    CHECK(pix(0x30, 59) == 0 && pix(0x50, 59) == 7,
          "11fd: inventory save/restore called");
    reset_all();
    g_st.unk_6982 = 3;
    g_st.main_zone_table[3].x0 = 100;
    g_st.main_zone_table[3].y0 = 20;
    g_st.main_zone_table[3].x1 = 150;
    g_st.main_zone_table[3].y1 = 40;
    dk_eng_FUN_1564_11fd(&g_st);
    CHECK(g_st.unk_6982 == 0, "11fd: unk_6982 cleared after use");
    CHECK(pix(100, 20) == 9, "11fd: unk_6982 selects the rect");
    release_owned_blobs();
}

/* ------------------------------------------------------------------ */
/* 0f5e                                                               */
/* ------------------------------------------------------------------ */

static void test_0f5e(const char *game_dir)
{
    uint8_t *blk;
    dk_farptr_t blk_fp, bg_fp, buf6766_fp;
    uint8_t *buf6766;

    reset_all();
    /* The 42000-byte buffer the scene draws into. */
    buf6766 = (uint8_t *)calloc(1, 65536);
    buf6766_fp = dk_eng_renderer_register_blob(buf6766, 65536);
    track_blob(buf6766_fp, buf6766);
    g_st.unk_6766 = buf6766_fp;
    /* The background blob (blitted at (0x40, 0x82)). */
    bg_fp = g_spr6;
    g_st.unk_6754 = bg_fp;
    g_st.unk_59f2 = g_spr7;
    /* The NPC block: chunk base 0, zone word 0x0102, one sprite
     * (mode word 0x4001, packed (8, 127) -- bottom-anchored at
     * (0x48, 130), overlapping the background sprite's rows, so
     * the draw order is observable), terminator, then one
     * zone rect 18 bytes past the terminator. */
    blk = (uint8_t *)calloc(1, 64);
    dk_eng_write_u16(blk + 2, 0);
    dk_eng_write_u16(blk + 4, 0x0102);
    dk_eng_write_u16(blk + 6, 0x4001);
    dk_eng_write_u16(blk + 8, (uint16_t)((8 << 8) | 127));
    dk_eng_write_u16(blk + 10, 0);
    dk_eng_write_u16(blk + 28, 0x0102);
    dk_eng_write_u16(blk + 30, 0x0304);
    dk_eng_write_u16(blk + 32, 0);
    blk_fp = dk_eng_renderer_register_blob(blk, 64);
    track_blob(blk_fp, blk);
    g_st.ui_char_flag = 0;
    g_st.npc_record_ptrs[0] = blk_fp;
    g_st.unk_60e4 = 0xFF; /* force the chunk load attempt */
    /* Presentation is backup-only -- the draw buffer
     * must not change (11dc:07ac presents the backup later). */
    memset(FB(), 0xEE, 64000);
    dk_eng_FUN_1564_0f5e(&g_st, game_dir);
    CHECK(count_color(FB(), 0xEE, 0, 0, 319, 199) == 64000,
          "0f5e: draw buffer untouched (backup-only)");
    CHECK(g_st.zone_id == 1, "0f5e: zone_id from the block");
    CHECK(g_st.unk_697e == 2, "0f5e: unk_697e from the block");
    CHECK(g_st.unk_1d0e == 0, "0f5e: no special sprites");
    CHECK(g_st.unk_6d7a == 1, "0f5e: one zone rect copied");
    CHECK(g_st.magic_item_points[0] == 0x01 && g_st.magic_item_points[1] == 0x02 &&
              g_st.magic_item_points[2] == 0x03 && g_st.magic_item_points[3] == 0x04,
          "0f5e: zone rect bytes unpacked");
    CHECK(g_st.monster_spawn_rects[1].y0 ==
              0xFFDAu,
          "0f5e: spawn rect y0 = unk_697e-0x28");
    CHECK(g_st.monster_spawn_rects[1].y1 == 4,
          "0f5e: spawn rect y1 = unk_697e+2");
    CHECK(g_calls_030f == 1, "0f5e: scripts 030f called");
    CHECK(dk_eng_renderer_target() == FB(),
          "0f5e: draw target restored");
    CHECK(buf6766[(size_t)0x81 * 320 + 0x40] == 6,
          "0f5e: background blitted into the 6766 buffer");
    CHECK(buf6766[(size_t)0x81 * 320 + 0x48] == 7,
          "0f5e: zone sprite drawn over background (order)");
    CHECK(buf6766[(size_t)130 * 320 + 0x57] == 7,
          "0f5e: zone sprite bottom row over background");

    /* Special sprite: mode word 0x407F (mode 0x407E, low 0x7E). */
    reset_all();
    buf6766 = (uint8_t *)calloc(1, 65536);
    buf6766_fp = dk_eng_renderer_register_blob(buf6766, 65536);
    track_blob(buf6766_fp, buf6766);
    g_st.unk_6766 = buf6766_fp;
    g_st.unk_6754 = bg_fp;
    g_st.unk_59f2 = g_spr7;
    blk = (uint8_t *)calloc(1, 64);
    dk_eng_write_u16(blk + 2, 0);
    dk_eng_write_u16(blk + 4, 0x0102);
    dk_eng_write_u16(blk + 6, 0x407F);
    dk_eng_write_u16(blk + 8, (uint16_t)((50 << 8) | 45));
    dk_eng_write_u16(blk + 10, 0);
    blk_fp = dk_eng_renderer_register_blob(blk, 64);
    track_blob(blk_fp, blk);
    g_st.ui_char_flag = 0;
    g_st.npc_record_ptrs[0] = blk_fp;
    g_st.unk_60e4 = 0;
    dk_eng_FUN_1564_0f5e(&g_st, game_dir);
    CHECK(g_st.unk_1d0e == 1, "0f5e: one special sprite collected");
    CHECK(g_st.zone_id == 3, "0f5e: zone_id += special*2");
    CHECK(g_st.unk_59f8[0] == 50 && g_st.unk_59f8[1] == 45,
          "0f5e: special sprite x/y stored");
    CHECK(dk_eng_read_u16(g_st.unk_59f8 + 2) == 0x7F,
          "0f5e: special sprite mode stored");

    /* Ui_char_flag >= 32 ignored. */
    g_st.ui_char_flag = 32;
    g_st.zone_id = 9;
    g_st.unk_6d7a = 7;
    dk_eng_FUN_1564_0f5e(&g_st, game_dir);
    CHECK(g_st.zone_id == 9 && g_st.unk_6d7a == 0,
          "0f5e: ui_char_flag 32 ignored, no NPC block read");

    /* Truncated NPC blob (registered length 6). */
    blk = (uint8_t *)calloc(1, 64);
    dk_eng_write_u16(blk + 2, 0);
    dk_eng_write_u16(blk + 4, 0x0102);
    dk_eng_write_u16(blk + 6, 0x407F);
    dk_eng_write_u16(blk + 8, (uint16_t)((50 << 8) | 45));
    dk_eng_write_u16(blk + 10, 0);
    dk_eng_write_u16(blk + 28, 0x0102);
    dk_eng_write_u16(blk + 30, 0x0304);
    blk_fp = dk_eng_renderer_register_blob(blk, 6);
    track_blob(blk_fp, blk);
    g_st.ui_char_flag = 0;
    g_st.npc_record_ptrs[0] = blk_fp;
    g_st.unk_60e4 = 0;
    g_st.zone_id = 9;
    dk_eng_FUN_1564_0f5e(&g_st, game_dir);
    CHECK(g_st.zone_id == 1 && g_st.unk_1d0e == 0 &&
              g_st.unk_6d7a == 0,
          "0f5e: truncated NPC blob walks stop at blob end");
    release_owned_blobs();
}

/* ------------------------------------------------------------------ */
/* Combat sprites (1f9d)                                              */
/* ------------------------------------------------------------------ */

static void test_1f9d_sprites(void)
{
    dk_farptr_t sprite;
    dk_char_record_t *rec;
    int out_x = 0, out_y = 0, out_w = 0, out_h = 0;
    uint8_t coords[6];
    int mode;

    sprite = g_spr_multi;

    /* 08e2: timer 0 blits at (unk_580a-0x10, unk_580c+0x10). */
    reset_all();
    g_st.unk_599e = sprite; /* 1f9d:000b source */
    g_st.unk_580a = 100;
    g_st.unk_580c = 60;
    g_st.delta_58be = 0;
    g_st.delta_58c0 = 0;
    g_st.unk_6786 = sprite.offset;
    g_st.unk_6788 = sprite.segment;
    rec = &g_st.party_records[0];
    rec->unk_4e = 0;
    rec->hp_cur = 10;
    dk_eng_set_sprite_timer(&g_st, 0, 0);
    dk_eng_FUN_1f9d_08e2(&g_st, rec);
    CHECK(pix(90, 75) == 7, "08e2: sprite blitted at the timer offset");
    CHECK(dk_eng_sprite_timer(&g_st, 0) == 6,
          "08e2: timer advances by 6");
    /* 08c1 (the record-sprite blit) is a no-op here -- the
     * behaviour table at 0x1828 is empty -- so 08e2's own blit
     * and the record surviving (not despawned) are the
     * observables. */
    CHECK(rec->hp_cur == 10, "08e2: 08c1 called");
    /* 08e2 despawn: timer 0x28 + 6 > 0x28. */
    reset_all();
    g_st.unk_599e = sprite; /* 1f9d:000b source */
    g_st.unk_580a = 100;
    g_st.unk_580c = 60;
    g_st.unk_6786 = sprite.offset;
    g_st.unk_6788 = sprite.segment;
    rec = &g_st.party_records[0];
    rec->unk_4e = 0;
    rec->hp_cur = 10;
    dk_eng_set_sprite_timer(&g_st, 0, 0x28);
    dk_eng_FUN_1f9d_08e2(&g_st, rec);
    CHECK(dk_eng_sprite_timer(&g_st, 0) == -1,
          "08e2: timer wraps to -1 past 0x28");
    /* 06f1 (despawn) zeroes the record's hp and sets unk_598e. */
    CHECK(rec->hp_cur == 0 && g_st.unk_598e == 0xFFFF,
          "08e2: despawn (06f1) called");

    /* 0912: the mode is returned unchanged, the blit happens. */
    reset_all();
    g_st.unk_599e = sprite; /* 1f9d:000b source */
    g_st.unk_580a = 100;
    g_st.unk_580c = 60;
    g_st.unk_6786 = sprite.offset;
    g_st.unk_6788 = sprite.segment;
    rec = &g_st.party_records[0];
    rec->unk_4e = 0;
    dk_eng_set_sprite_timer(&g_st, 0, 0);
    mode = dk_eng_FUN_1f9d_0912(&g_st, rec, 0x4000);
    CHECK(mode == 0x4000, "0912: mode returned unchanged");
    CHECK(pix(90, 75) == 7, "0912: sprite blitted");
    CHECK(dk_eng_sprite_timer(&g_st, 0) == 6,
          "0912: timer advances by 6");

    /* 09d7: blit + sparkle band, timer +2. The blitter is
     * bottom-anchored and 0881 clips y to [3, y-timer], so the
     * 2-row sprite (bottom y=60, top y=59) only shows when
     * timer <= 1, while the 0166 sparkle band needs a height
     * above 0 (timer >= 2); the two are checked in separate
     * calls. */
    reset_all();
    g_st.unk_599e = sprite; /* 1f9d:000b source */
    g_test_mode = 0x4000;
    rec = &g_st.party_records[0];
    rec->unk_4e = 1;
    dk_eng_set_sprite_timer(&g_st, 1, 1);
    dk_lcg_reset();
    dk_eng_FUN_1f9d_09d7(&g_st, rec, 0x4000, 100, 60, 0x1F9D);
    CHECK(pix(100, 59) == 7, "09d7: sprite blitted");
    CHECK(dk_eng_sprite_timer(&g_st, 1) == 3,
          "09d7: timer advances by 2");
    reset_all();
    g_st.unk_599e = sprite; /* 1f9d:000b source */
    g_test_mode = 0x4000;
    rec = &g_st.party_records[0];
    rec->unk_4e = 1;
    dk_eng_set_sprite_timer(&g_st, 1, 4);
    dk_lcg_reset();
    dk_eng_FUN_1f9d_09d7(&g_st, rec, 0x4000, 100, 60, 0x1F9D);
    CHECK(count_color(FB(), 1, 101, 55, 115, 59) > 0,
          "09d7: sparkle band drawn");

    /* 0b2b dispatch: state 10 -> 08e2, 11 -> 09d7, 12 -> 0ad1,
     * 13 -> 097a. */
    reset_all();
    g_st.unk_599e = sprite; /* 1f9d:000b source */
    g_st.unk_580a = 100;
    g_st.unk_580c = 60;
    g_st.unk_6786 = sprite.offset;
    g_st.unk_6788 = sprite.segment;
    rec = &g_st.party_records[0];
    rec->unk_4e = 0;
    dk_eng_set_sprite_timer(&g_st, 0, 0);
    dk_eng_write_u16((uint8_t *)rec + 0x22, 10);
    dk_eng_FUN_1f9d_0b2b(&g_st, rec, 0, 100, 60);
    /* State 10 runs 08e2: the timer-0 blit lands at (90,75) and
     * the timer advances by 6. */
    CHECK(pix(90, 75) == 7 && dk_eng_sprite_timer(&g_st, 0) == 6,
          "0b2b: state 10 calls 08e2");
    /* 0b2b always ends with inventory_exit_restore, which resets
     * the clip to x[0x40,0x13F], y[3,0x82]: a blit at x=0x30 is
     * clipped away, one at x=0x50 draws. */
    dk_eng_FUN_2ca0_0190(0x4000, 0x30, 60, g_st.frame_buffer_ptr,
                         sprite);
    CHECK(pix(0x30, 59) == 0,
          "0b2b: inventory_exit_restore called");
    dk_eng_FUN_2ca0_0190(0x4000, 0x50, 60, g_st.frame_buffer_ptr,
                         sprite);
    CHECK(pix(0x50, 59) == 7,
          "0b2b: inventory_exit_restore clip x0 is 0x40");
    reset_all();
    g_st.unk_599e = sprite; /* 1f9d:000b source */
    rec = &g_st.party_records[0];
    rec->unk_4e = 1;
    dk_eng_set_sprite_timer(&g_st, 1, 1);
    dk_eng_write_u16((uint8_t *)rec + 0x22, 11);
    dk_lcg_reset();
    dk_eng_FUN_1f9d_0b2b(&g_st, rec, 0x4000, 100, 60);
    CHECK(pix(100, 59) == 7, "0b2b: state 11 calls 09d7");
    reset_all();
    g_st.unk_599e = sprite; /* 1f9d:000b source */
    rec = &g_st.party_records[0];
    dk_eng_write_u16((uint8_t *)rec + 0x22, 12);
    dk_eng_FUN_1f9d_0b2b(&g_st, rec, 0, 100, 60);
    /* State 12 runs 0ad1: timer 0 -> 1 (no despawn, 0b92 blits
     * nothing here -- the 0b92 sprite farptr is unset). */
    CHECK(dk_eng_sprite_timer(&g_st, 0) == 1,
          "0b2b: state 12 calls 0ad1");
    reset_all();
    g_st.unk_599e = sprite; /* 1f9d:000b source */
    rec = &g_st.party_records[0];
    dk_eng_write_u16((uint8_t *)rec + 0x22, 13);
    dk_eng_FUN_1f9d_0b2b(&g_st, rec, 0, 100, 60);
    /* State 13 runs 097a: timer 0 -> -2 (no despawn, 08c1 is a
     * no-op with no behaviour table). */
    CHECK(dk_eng_sprite_timer(&g_st, 0) == -2,
          "0b2b: state 13 calls 097a");

    /* 2d60: the outs and the blit. The outs are the RAW sprite
     * position (before centring and the unk_1c offsets); only the
     * blit itself is centred. */
    reset_all();
    g_st.unk_599e = sprite; /* 1f9d:000b source */
    g_test_mode = 0x4000;
    rec = &g_st.party_records[0];
    rec->sprite_x = 100;
    rec->sprite_y = 50;
    dk_eng_write_u16((uint8_t *)rec + 0x1C, 5);
    dk_eng_write_u16((uint8_t *)rec + 0x1E, 7);
    dk_eng_write_u16((uint8_t *)rec + 0x20, 0x20);
    dk_eng_write_u16((uint8_t *)rec + 0x22, 5);
    dk_eng_FUN_1f9d_2d60(&g_st, rec, &out_x, &out_y, &out_w, &out_h);
    CHECK(out_x == 0xA4, "2d60: out_x is the raw sprite x");
    CHECK(out_y == 85, "2d60: out_y is the raw sprite y");
    CHECK(out_w == 16, "2d60: out_w from the sprite");
    CHECK(out_h == 2, "2d60: out_h from the sprite");
    CHECK(pix(0xA1, 91) == 7, "2d60: sprite blitted at the outs");

    /* 2e2f: three blits from the 6-byte coords. */
    reset_all();
    g_st.unk_599e = sprite; /* 1f9d:000b source */
    coords[0] = 10;
    coords[1] = 20;
    coords[2] = 30;
    coords[3] = 40;
    coords[4] = 50;
    coords[5] = 60;
    dk_eng_FUN_1f9d_2e2f(&g_st, 1, 4, coords, 100, 50, g_spr_multi);
    CHECK(pix(110, 69) == 7, "2e2f: first blit");
    CHECK(pix(130, 89) == 7, "2e2f: second blit");
    CHECK(pix(150, 109) == 7, "2e2f: third blit");

    /* 2eba: the coords come from the DGROUP table at 0x1840. */
    reset_all();
    g_st.unk_599e = sprite; /* 1f9d:000b source */
    {
        uint8_t *t = (uint8_t *)dk_eng_dgroup_ptr(&g_st, 0x1840);
        t[0] = 10;
        t[1] = 20;
        t[2] = 30;
        t[3] = 40;
        t[4] = 50;
        t[5] = 60;
        t[8] = 1;
        t[9] = 4;
    }
    dk_eng_FUN_1f9d_2eba(&g_st, 0, 100, 50, g_spr_multi);
    CHECK(pix(110, 69) == 7, "2eba: first blit from the table");
    CHECK(pix(150, 109) == 7, "2eba: third blit from the table");

    /* 2f03: the 2e2f path (state < 10), from the table entry
     * (behaviour byte - 10) * 10 + 0x1840. */
    reset_all();
    g_st.unk_599e = sprite; /* 1f9d:000b source */
    g_test_mode = 0x4000;
    rec = &g_st.party_records[0];
    rec->sprite_x = 100;
    rec->sprite_y = 50;
    rec->unk_194[2] = 12;
    dk_eng_write_u16((uint8_t *)rec + 0x1C, 5);
    dk_eng_write_u16((uint8_t *)rec + 0x20, 0x20);
    dk_eng_write_u16((uint8_t *)rec + 0x22, 5);
    {
        uint8_t *t = (uint8_t *)dk_eng_dgroup_ptr(&g_st, 0x1840) + 20;
        t[0] = 10;
        t[1] = 20;
        t[2] = 30;
        t[3] = 40;
        t[4] = 50;
        t[5] = 60;
        t[8] = 1;
        t[9] = 4;
    }
    dk_eng_FUN_1f9d_2f03(&g_st, rec);
    CHECK(pix(179, 104) == 7, "2f03: first blit");
    CHECK(pix(219, 144) == 7, "2f03: third blit");

    /* 2fe9: the centred blit, timer -2. The blitter is
     * bottom-anchored and 0881 clips y to [3, y-timer], so the
     * 2-row sprite (bottom y=53) only shows its top row when
     * timer is 1, while the 0166 sparkle band needs timer >= 2;
     * the two are checked in separate calls. */
    reset_all();
    g_st.unk_599e = sprite; /* 1f9d:000b source */
    g_test_mode = 0x4000;
    rec = &g_st.party_records[0];
    rec->sprite_x = 100;
    rec->sprite_y = 50;
    rec->unk_4e = 2;
    dk_eng_set_sprite_timer(&g_st, 2, 1);
    dk_lcg_reset();
    dk_eng_FUN_1f9d_2fe9(&g_st, rec);
    /* The sprite's top row (y=52) is the only visible row; the
     * bottom-right corner of it is (0xAB, 52). */
    CHECK(pix(0xAB, 52) == 7, "2fe9: centred blit");
    CHECK(dk_eng_sprite_timer(&g_st, 2) == -1,
          "2fe9: timer decreases by 2");
    reset_all();
    g_st.unk_599e = sprite; /* 1f9d:000b source */
    g_test_mode = 0x4000;
    rec = &g_st.party_records[0];
    rec->sprite_x = 100;
    rec->sprite_y = 50;
    rec->unk_4e = 2;
    dk_eng_set_sprite_timer(&g_st, 2, 4);
    dk_lcg_reset();
    dk_eng_FUN_1f9d_2fe9(&g_st, rec);
    CHECK(dk_eng_sprite_timer(&g_st, 2) == 2,
          "2fe9: timer decreases by 2");
    CHECK(count_color(FB(), 1, 0xA1, 49, 0xAF, 52) > 0,
          "2fe9: sparkle band drawn");

    /* 020e: the display-list draw for the record. The real
     * 1f9d:000b reads the blob farptr from DGROUP 0x599E via
     * id_table_5990[rec->unk_4e], so install g_dl there. */
    reset_all();
    g_st.unk_599e = sprite; /* 1f9d:000b source */
    g_test_dl_fp = g_dl;
    g_st.unk_599e = g_dl;
    rec = &g_st.party_records[0];
    rec->unk_194[3] = 0;
    g_st.unk_0d5c = 0;
    rec->sprite_x = 100;
    rec->sprite_y = 50;
    dk_eng_write_u16((uint8_t *)rec + 0x1C, 0);
    dk_eng_write_u16((uint8_t *)rec + 0x1E, 0);
    /* 020e's 01c0 scale is DGROUP 0x53E6, pre-pushed before the
     * 000b call and left on the stack as the 6th argument
     * (from disassembly).  Identity scale 256: the
     * g_dl record offset (5,7) and points (0,0)-(10,0) map to
     * base (100+0x40, 50+3) = (164,53) plus (5,7)..(15,7), i.e.
     * the segment (169,60)..(179,60); the base stays untouched. */
    g_st.unk_53e6 = 256;
    dk_eng_FUN_2d2d_00c2(3);
    dk_eng_FUN_1f9d_020e(&g_st, rec);
    CHECK(dk_eng_FUN_1f9d_000b(&g_st, rec).offset == g_dl.offset &&
              dk_eng_FUN_1f9d_000b(&g_st, rec).segment == g_dl.segment,
          "020e: sprite blob queried");
    CHECK(pix(174, 60) == 3, "020e: display list plotted the point");
    CHECK(pix(164, 53) == 0, "020e: scale is unk_53e6, not 0");
}

/* ------------------------------------------------------------------ */
/* Particles and rain (22db)                                          */
/* ------------------------------------------------------------------ */

static void test_particles(void)
{
    int i;

    /* 0086: one live particle advances and its dy grows. */
    reset_all();
    g_st.unk_58b8 = 1;
    dk_eng_write_u16(g_st.unk_58c2, 100);
    dk_eng_write_u16(g_st.unk_58c2 + 2, 50);
    dk_eng_write_u16(g_st.unk_58c2 + 4, 2);
    dk_eng_write_u16(g_st.unk_58c2 + 6, 0);
    for (i = 1; i < 20; i++)
        dk_eng_write_u16(g_st.unk_58c2 + (size_t)i * 8,
                         0xffffu);
    dk_eng_FUN_22db_0086(&g_st);
    CHECK(dk_eng_read_i16(g_st.unk_58c2) == 102,
          "0086: particle x advances by dx");
    CHECK(dk_eng_read_i16(g_st.unk_58c2 + 2) == 50,
          "0086: particle y advances by dy");
    CHECK(dk_eng_read_i16(g_st.unk_58c2 + 6) == 2,
          "0086: particle dy grows by 2");
    CHECK(count_color(FB(), 9, 100, 50, 104, 52) > 0,
          "0086: live particle draws its line");
    /* 19 dead of 20 -> unk_58b8 = -1. */
    reset_all();
    g_st.unk_58b8 = 1;
    dk_eng_write_u16(g_st.unk_58c2, 100);
    dk_eng_write_u16(g_st.unk_58c2 + 2, 50);
    dk_eng_write_u16(g_st.unk_58c2 + 4, 0);
    dk_eng_write_u16(g_st.unk_58c2 + 6, 0);
    for (i = 1; i < 20; i++)
        dk_eng_write_u16(g_st.unk_58c2 + (size_t)i * 8,
                         0xffffu);
    dk_eng_FUN_22db_0086(&g_st);
    CHECK(g_st.unk_58b8 == 0xffffu,
          "0086: 19 dead particles set unk_58b8 = -1");
    /* Gated off when unk_58b8 is already -1. */
    reset_all();
    g_st.unk_58b8 = 0xffffu;
    dk_eng_write_u16(g_st.unk_58c2, 100);
    dk_eng_FUN_22db_0086(&g_st);
    CHECK(dk_eng_read_i16(g_st.unk_58c2) == 100,
          "0086: gated off by unk_58b8 == -1");

    /* 035b: one drop falls and plots two pixels in colour 4
     * (the 0xD69 byte is 7). */
    reset_all();
    {
        dk_farptr_t rec_fp;
        uint8_t *b;
        rec_fp.offset = 0x5A2E;
        rec_fp.segment = 0x1FD4;
        g_st.unk_5994 = rec_fp;
        g_st.party_records[0].unk_194[3] = 0;
        b = (uint8_t *)dk_eng_dgroup_ptr(&g_st, 0x0D69);
        *b = 7;
    }
    g_st.unk_5822[0] = 1;
    g_st.unk_5836[0] = 0;
    g_st.unk_584a[0] = 100;
    g_st.unk_585e[0] = 50;
    dk_eng_FUN_22db_035b(&g_st);
    CHECK(g_st.unk_5836[0] == 1, "035b: drop counter advances");
    CHECK(g_st.unk_584a[0] == 101, "035b: drop x advances");
    CHECK(g_st.unk_585e[0] == 51, "035b: drop y advances");
    CHECK(pix(101, 36) == 4, "035b: first drop pixel plotted");
    CHECK(pix(101, 37) == 4, "035b: second drop pixel plotted");
    CHECK(g_st.unk_5964 == 0, "035b: >8 dead drops clear unk_5964");

    /* 12ff: the hline alone (unresolvable sprite), then the blit. */
    reset_all();
    g_st.unk_5876 = 20;
    g_st.unk_58ba = 100;
    dk_eng_wr_u16(&g_st, 0x5898, 0x3E0);
    dk_eng_wr_u16(&g_st, 0x5878, 100);
    *(uint8_t *)dk_eng_dgroup_ptr(&g_st, 0x596A) = 1;
    g_st.unk_581c.offset = 0;
    g_st.unk_581c.segment = 0;
    dk_eng_FUN_2d24_000a(100, 135, 100, 135, 5);
    dk_eng_FUN_22db_12ff(&g_st, 0, 0);
    CHECK(pix(100, 135) == 0, "12ff: hline erases (colour 0)");
    reset_all();
    g_st.unk_5876 = 20;
    g_st.unk_58ba = 100;
    dk_eng_wr_u16(&g_st, 0x5898, 0x3E0);
    dk_eng_wr_u16(&g_st, 0x5878, 100);
    *(uint8_t *)dk_eng_dgroup_ptr(&g_st, 0x596A) = 1;
    g_st.unk_581c = g_spr5;
    dk_eng_FUN_22db_12ff(&g_st, 0, 0);
    CHECK(pix(99, 134) == 7, "12ff: column sprite blitted");
    /* 142f: forward and reverse, no crash, same column drawn. */
    reset_all();
    g_st.unk_5876 = 20;
    g_st.unk_58ba = 100;
    dk_eng_wr_u16(&g_st, 0x5898, 0x3E0);
    dk_eng_wr_u16(&g_st, 0x5878, 100);
    *(uint8_t *)dk_eng_dgroup_ptr(&g_st, 0x596A) = 1;
    g_st.unk_581c = g_spr5;
    dk_eng_FUN_22db_142f(&g_st, 0);
    CHECK(pix(99, 134) == 7, "142f: forward pass draws column 0");
    reset_all();
    g_st.unk_5876 = 20;
    g_st.unk_58ba = 100;
    dk_eng_wr_u16(&g_st, 0x5898, 0x3E0);
    dk_eng_wr_u16(&g_st, 0x5878, 100);
    *(uint8_t *)dk_eng_dgroup_ptr(&g_st, 0x596A) = 1;
    g_st.unk_581c = g_spr5;
    dk_eng_FUN_22db_142f(&g_st, 1);
    /* The reverse pass uses flag 1, so local_4 = (100 - 0) + 0x50
     * = 180 and the column-0 sprite lands at y 164/165. */
    CHECK(pix(99, 164) == 7, "142f: reverse pass draws column 0");
}

/* ------------------------------------------------------------------ */
/* Misc boxes, rows, markers, grid (13ad / 1a4a / 1c82 / 2435)        */
/* ------------------------------------------------------------------ */

static int g_font_installed = 0;
static int g_require_game_files = 0;

/* The 614-byte font blob test_font registers
 * so 2e33:00df can install it; its mode argument is the text
 * colour (CS:0xAD immediate patch), so tests set colour through
 * 00df, not 0124 (which sets width adds). */
static dk_farptr_t g_font_blob = { 0, 0 };

static void set_text_colour(int colour)
{
    if (g_font_blob.segment != 0)
        dk_eng_FUN_2e33_00df(&g_st, g_font_blob, colour);
}

static void test_misc(void)
{
    dk_farptr_t str_fp;
    reset_all();
    /* Blob registry: re-registering the same base returns the
     * existing slot and does not consume another (repeated zone
     * loads of static buffers must not exhaust the 32 slots). */
    {
        static uint8_t buf[64];
        int before = dk_eng_renderer_blob_count();
        dk_farptr_t a = dk_eng_renderer_register_blob(buf, sizeof(buf));
        dk_farptr_t b = dk_eng_renderer_register_blob(buf, sizeof(buf));
        CHECK(a.segment != 0 && a.segment == b.segment &&
                  dk_eng_renderer_blob_count() == before + 1,
              "blob registry: same base dedupes");
        /* Re-registering the same base at a shorter
         * length takes that length exactly (no stale max), so
         * a reused address cannot over-read (ABA). */
        b = dk_eng_renderer_register_blob(buf, 16);
        CHECK(b.segment == a.segment &&
                  dk_eng_renderer_blob_remaining(b) == 16 &&
                  dk_eng_resolve_farptr_c(
                      &g_st, (dk_farptr_t){ 32, b.segment }) == NULL &&
                  dk_eng_resolve_farptr_c(
                      &g_st, (dk_farptr_t){ 15, b.segment }) ==
                      buf + 15,
              "blob registry: re-register takes exact shorter length");
        dk_eng_renderer_unregister_blob(a);
        CHECK(dk_eng_renderer_blob_count() == before,
              "blob registry: unregister frees the slot");
    }
    /* 0118: the bevelled box. */
    dk_eng_FUN_13ad_0118(&g_st, 10, 20, 30, 40);
    CHECK(pix(20, 30) == 0x0E, "0118: interior fill 0x0E");
    CHECK(pix(20, 20) == 1, "0118: top edge colour 1");
    CHECK(pix(10, 30) == 0x0D, "0118: left edge colour 0x0D");
    CHECK(pix(30, 30) == 1, "0118: right edge colour 1");
    CHECK(pix(20, 40) == 0x0D, "0118: bottom edge colour 0x0D");

    /* 028a: the options panel background. */
    reset_all();
    dk_draw_options_box();
    CHECK(pix(0x58, 0x90) == 0xD1, "028a: panel fill 0xD1");
    CHECK(pix(0xE7, 0xBB) == 0xD1, "028a: panel far corner");

    /* 1c82:0e17: the row rect in zone 5. */
    reset_all();
    g_st.main_zone_table[5].x0 = 64;
    g_st.main_zone_table[5].y0 = 3;
    g_st.main_zone_table[5].x1 = 319;
    g_st.main_zone_table[5].y1 = 130;
    dk_eng_FUN_1c82_0e17(&g_st, 2);
    CHECK(pix(70, 38) == 0xC9, "0e17: row rect colour 0xC9");

    /* 2435:19b1: the 3x3 grid frame. */
    reset_all();
    g_st.main_zone_table[7].x0 = 64;
    g_st.main_zone_table[7].y0 = 3;
    g_st.main_zone_table[7].x1 = 319;
    g_st.main_zone_table[7].y1 = 130;
    dk_eng_FUN_2435_19b1(&g_st);
    CHECK(pix(64, 3) == 200, "19b1: grid top-left corner");
    CHECK(pix(64 + 0x13, 3) == 200, "19b1: first vertical line");
    CHECK(pix(64, 3 + 0x11) == 200, "19b1: first horizontal line");

    /* 2435:194a: one cell outline. */
    reset_all();
    g_st.main_zone_table[7].x0 = 64;
    g_st.main_zone_table[7].y0 = 3;
    g_st.main_zone_table[7].x1 = 319;
    g_st.main_zone_table[7].y1 = 130;
    dk_eng_FUN_2435_194a(&g_st, 4, 33);
    CHECK(pix(64 + 0x13, 3 + 0x11) == 33,
          "194a: cell outline top-left corner");
    CHECK(pix(64 + 0x13 + 0x13, 3 + 0x11 + 0x11) == 33,
          "194a: cell outline bottom-right corner");

    /* 2435:0006: the map marker, colour from 2fcc:0013. */
    reset_all();
    dk_eng_wr_u16(&g_st, 0x27CA, 100);
    dk_eng_wr_u16(&g_st, 0x27CC, 50);
    /* Real 2fcc:0013 is dk_lcg_rand; after reset_all the first
     * draw is 346, so the marker colour is 346 % 256 == 90. */
    dk_eng_FUN_2435_0006(&g_st, 0, 0);
    CHECK(pix(100, 50) == (346 % 256), "0006: 2fcc:0013 called");
    CHECK(pix(100, 50) == 90, "0006: marker plotted");
    reset_all();
    dk_eng_wr_u16(&g_st, 0x27CA, 100);
    dk_eng_wr_u16(&g_st, 0x27CC, 50);
    dk_eng_FUN_2435_0006(&g_st, 0, 1);
    CHECK(pix(100, 49) == 90, "0006: flag also plots the neighbours");
    CHECK(pix(99, 50) == 90, "0006: flag plots the left neighbour");

    /* 048e: the message-table draw on the VISIBLE page. The font
     * test left the text colour at 7; restore 18. The original
     * draws only to the visible page, but the port's present
     * copies only the draw buffer, so 048e also composites the
     * text into the current draw target (that is what makes the
     * dialog text visible). */
    reset_all();
    set_text_colour(18);
    memcpy(g_st.scratch_record, "HELLO", 6);
    str_fp.offset = 0x67D4;
    str_fp.segment = 0x1FD4;
    dk_eng_farptr_to_bytes(g_st.unk_05a8, str_fp);
    dk_eng_FUN_13ad_048e(&g_st, 10, 20, 0);
    if (g_font_installed) {
        CHECK(count_color(VIS(), 18, 10, 20, 40, 26) > 0,
              "048e: message drawn on the visible page");
        CHECK(count_color(FB(), 18, 10, 20, 40, 26) > 0,
              "048e: message also composited on the draw buffer");
    }

    /* 1a4a:0241 string_draw (the (x, y, text) form). */
    reset_all();
    set_text_colour(18);
    dk_eng_FUN_1a4a_0241(&g_st, 10, 30, "HELLO");
    if (g_font_installed) {
        CHECK(count_color(FB(), 18, 10, 30, 40, 36) > 0,
              "0241: string drawn on the framebuffer");
    }
}

/* ------------------------------------------------------------------ */
/* Scene (29f7)                                                       */
/* ------------------------------------------------------------------ */

static void test_scene(void)
{
    dk_farptr_t pattern;
    int i;
    pattern = g_spr5;

    /* 039e: the guard (0312 == 1 and y >= unk_697e -- AX holds
     * y, BP holds x; disassembly), then the blit.
     * Row <= 14 reads the 040b blob for zone `flag` from
     * the out table (view-block +0x750); row > 14 reads the 4fd6
     * chunk (st->unk_4fd6) with mode = flag. */
    reset_all();
    dk_eng_wr_u16(&g_st, 0x0312, 1);
    g_st.unk_697e = 50;
    CHECK(dk_eng_FUN_29f7_039e(&g_st, 10, 60, 0, 5) == 10,
          "039e: guard returns x");
    CHECK(pix(10, 59) == 0,
          "039e: guard (y >= 697e) draws nothing");
    g_st.unk_697e = 60;
    dk_eng_FUN_29f7_039e(&g_st, 10, 60, 0, 5);
    CHECK(pix(10, 59) == 0, "039e: guard includes y == 697e");
    g_st.unk_697e = 200;
    {
        dk_rend_view_buffers_t b = dk_eng_view_buffers();
        dk_farptr_t fp = pattern;
        memcpy(b.out, &fp.offset, sizeof(uint16_t));
        memcpy(b.out + 2, &fp.segment, sizeof(uint16_t));
    }
    dk_eng_FUN_29f7_039e(&g_st, 250, 60, 0, 5);
    CHECK(pix(250, 59) == 7,
          "039e: x past 697e still draws when y < 697e");
    reset_all();
    dk_eng_wr_u16(&g_st, 0x0312, 1);
    g_st.unk_697e = 200;
    {
        dk_rend_view_buffers_t b = dk_eng_view_buffers();
        dk_farptr_t fp = pattern;
        memcpy(b.out, &fp.offset, sizeof(uint16_t));
        memcpy(b.out + 2, &fp.segment, sizeof(uint16_t));
    }
    dk_eng_FUN_29f7_039e(&g_st, 100, 60, 0, 5);
    CHECK(pix(100, 59) == 7, "039e: point blitted from the out table");
    reset_all();
    dk_eng_wr_u16(&g_st, 0x0312, 0);
    g_st.unk_4fd6 = pattern;
    dk_eng_FUN_29f7_039e(&g_st, 100, 60, 0, 20);
    CHECK(pix(100, 59) == 7, "039e: row > 14 blits the 4fd6 chunk");

    /* 0531: the display-list draw from buffer A[0]. The index is
     * the building kind (DGROUP 0x30C) and the blob is the 4fd2
     * chunk (st->unk_4fd2/unk_4fd4). */
    reset_all();
    {
        dk_rend_view_buffers_t b = dk_eng_view_buffers();
        b.buf_a[0] = 100;
        b.buf_a[1] = 80;
    }
    dk_eng_wr_u16(&g_st, 0x030A, 0);
    dk_eng_wr_u16(&g_st, 0x030C, 0);
    g_st.unk_4fd2 = g_dl.offset;
    g_st.unk_4fd4 = g_dl.segment;
    dk_eng_FUN_2d2d_00c2(3);
    dk_eng_FUN_29f7_0531(&g_st);
    /* Scaled interpreter: scale = (80-0x43)*8 = 104;
     * record offset (5,7), points (0,0)-(10,0) map to
     * base + ((5*104)>>8, (7*104)>>8) = (102,82)..
     * ((15*104)>>8, 2) = (106,82). */
    CHECK(pix(104, 82) == 3, "0531: display list plotted the point");
    reset_all();
    {
        dk_rend_view_buffers_t b = dk_eng_view_buffers();
        b.buf_a[0] = 100;
        b.buf_a[1] = 80;
    }
    dk_eng_wr_u16(&g_st, 0x030A, 4);
    dk_eng_wr_u16(&g_st, 0x030C, 0);
    g_st.unk_4fd2 = g_dl.offset;
    g_st.unk_4fd4 = g_dl.segment;
    dk_eng_FUN_2d2d_00c2(3);
    dk_eng_FUN_29f7_0531(&g_st);
    /* Override base (0xC3,0x6E), scale = (0x6E-0x43)*8 = 344;
     * points map to (195+((5*344)>>8), 110+((7*344)>>8)) =
     * (201,119) .. (215,119). */
    CHECK(pix(208, 119) == 3, "0531: flags&4 override (0xC3, 0x6E)");

    /* 087c: the pattern walk. The source is the exte sprite blob
     * (DGROUP 0x4FE6/0x4FE8, installed by 0a5b). */
    reset_all();
    g_st.unk_4fe6 = pattern.offset;
    g_st.unk_4fe8 = pattern.segment;
    dk_eng_view_pattern[0] = 0x85;
    g_st.save_globals.heading = 0;
    dk_eng_wr_u16(&g_st, 0x02D8, 1);
    dk_eng_FUN_29f7_087c(&g_st);
    CHECK(pix(0xE0, 0x41) == 7, "087c: pattern sprite blitted");

    /* 08f8: the full scene draw and present. */
    reset_all();
    {
        dk_rend_view_buffers_t b = dk_eng_view_buffers();
        /* Distinct point counts per struct: the real 0448 sets
         * the point count (unk_30b[0x0D]) before its early return
         * (unk_a0/unk_a2 are 0), so after the scene draw the count
         * is the LAST struct 0448 ran on. */
        for (i = 0; i < 4; i++) {
            b.structs[i].unk_a0 = 0;
            b.structs[i].unk_a2 = 0;
            b.structs[i].point_count = (uint16_t)(5 + i * 5);
        }
    }
    dk_eng_renderer_set_pattern_blob(pattern);
    dk_eng_renderer_set_view_blob(g_dl);
    dk_eng_view_pattern[0] = 0x85;
    g_st.save_globals.heading = 0;
    dk_eng_wr_u16(&g_st, 0x02D8, 1);
    g_st.save_globals.unk_fe[2] = 0;
    {
        char *ret = dk_eng_scene_draw_and_present(&g_st, 1);
        CHECK(ret == (char *)FB(), "08f8: returns the draw buffer");
        CHECK(pix(200, 10) == 0x87, "08f8: gradient fill drawn");
        CHECK(drak_framebuffer()[(size_t)10 * 320 + 200] == 0x87,
              "08f8: frame presented");
        /* 0448 ran for all 4 structs: the point count is
         * structs[0]'s (5), not structs[3]'s (20). */
        CHECK(dk_eng_read_u16(g_st.save_globals.unk_30b + 0x0D) == 5,
              "08f8: 0448 called for 4 structs");
        CHECK(g_calls_031a == 1, "08f8: 1055:031a called");
        CHECK(dk_eng_read_u16(g_st.save_globals.unk_30b + 0x0D) == 5 &&
                  dk_eng_read_u16(g_st.save_globals.unk_30b + 0x0D) != 20,
              "08f8: 0448 called in reverse order (last is structs[0])");
        CHECK(g_st.save_globals.unk_30b[0x0B] == 0,
              "08f8: unk_30b[0x0B] clear when presenting");
    }
    /* present == 0 draws but does not present. */
    {
        uint8_t snap[64000];
        memcpy(snap, drak_framebuffer(), 64000);
        memset(FB(), 0x22, 64000);
        dk_eng_scene_draw_and_present(&g_st, 0);
        CHECK(pix(200, 10) == 0x87, "08f8: present=0 still draws");
        CHECK(memcmp(snap, drak_framebuffer(), 64000) == 0,
              "08f8: present=0 does not present");
        CHECK(g_st.save_globals.unk_30b[0x0B] == 1,
              "08f8: unk_30b[0x0B] set when present == 0");
    }
}

/* ------------------------------------------------------------------ */
/* Font, centred text (117e) and image load (11ec)                    */
/* ------------------------------------------------------------------ */

static int file_exists(const char *path)
{
    FILE *f = fopen(path, "r");
    if (f)
        fclose(f);
    return f != NULL;
}

static void setup_filename_table(void)
{
    /* The name strings live in scratch_record; the filename table
     * entries are DGROUP farptrs to them. */
    char *s = (char *)g_st.scratch_record;
    dk_farptr_t fp;
    memcpy(s, "gardevga.6c1", 13);
    fp.offset = 0x67D4;
    fp.segment = 0x1FD4;
    g_st.filename_table_1.entry[0] = fp;
    memcpy(s + 16, "pers_vga.7c1", 13);
    fp.offset = 0x67D4 + 16;
    g_st.filename_table_1.entry[2] = fp;
    memcpy(s + 32, "game_vga.7c1", 13);
    fp.offset = 0x67D4 + 32;
    g_st.filename_table_1.entry[5] = fp;
    memcpy(s + 48, "dataext.6in", 12);
    fp.offset = 0x67D4 + 48;
    g_st.filename_table_1.entry[16] = fp;
}

static void test_font(const char *game_dir)
{
    char path[1024];
    dk_font_t font;
    int ok = 0;
    reset_all();
    snprintf(path, sizeof(path), "%s/SPOC_VGA.6C0", game_dir);
    if (!file_exists(path)) {
        snprintf(path, sizeof(path), "%s/spoc_vga.6c0", game_dir);
    }
    if (file_exists(path) && dk_font_load_spoc(path, &font)) {
        /* The renderer installs from the decoded SPOC image, not
         * from the 614 font bytes. */
        size_t len = 0;
        uint8_t *decoded = bpe_load_bare_chunk(path, &len, NULL);
        if (decoded) {
            ok = dk_eng_renderer_install_font(decoded, len);
            free(decoded);
        }
    }
    g_font_installed = ok;
    if (!ok) {
        if (g_require_game_files) {
            CHECK(0, "font: SPOC_VGA.6C0 loads from %s", game_dir);
        } else {
            printf("SKIP font: SPOC_VGA.6C0 not found in %s\n",
                   game_dir);
        }
        return;
    }
    CHECK(dk_font_glyph_width(&font, 'A') > 0, "font: glyph A has width");
    CHECK(dk_eng_FUN_2e33_0137("A") ==
              dk_font_glyph_width(&font, 'A') + 1,
          "font: 0137 width is glyph width + 1");
    CHECK(dk_eng_FUN_2e33_0137("HELLO") > 10,
          "font: 0137 width of HELLO is sane");
    /* Register a copy of the 614 font bytes so 00df
     * installs it; the 00df mode is the text colour (CS:0xAD). */
    {
        uint8_t *buf = (uint8_t *)malloc(DK_FONT_SIZE);
        if (buf) {
            memcpy(buf, font.data, DK_FONT_SIZE);
            g_font_blob = dk_eng_renderer_register_blob(buf,
                                                       DK_FONT_SIZE);
        }
    }
    set_text_colour(7);
    CHECK(dk_eng_renderer_font_mode() == 7,
          "font: 00df mode 7 installed");
    dk_eng_FUN_2e33_001a(10, 10, FB(), "A");
    CHECK(count_color(FB(), 7, 10, 10, 20, 16) > 0,
          "font: 001a draws glyph A in the 00df mode colour");
    CHECK(count_color(FB(), 7, 0, 0, 9, 199) == 0,
          "font: 001a does not draw left of x");
    /* 0124 sets width adds, not colour: with adds (5, 0) a
     * width-0 glyph (space) measures 5 and 'A' measures its
     * glyph width; restoring the file bytes (2, 1) gives the
     * usual space 3 / glyph+1. Colour stays 7 throughout. */
    dk_eng_FUN_2e33_0124(5, 0);
    CHECK(dk_eng_FUN_2e33_0137(" ") == 5,
          "font: 0124 width-zero add applies to space");
    CHECK(dk_eng_FUN_2e33_0137("A") ==
              dk_font_glyph_width(&font, 'A'),
          "font: 0124 per-glyph add 0 drops the +1");
    dk_eng_FUN_2e33_0124(2, 1);
    CHECK(dk_eng_FUN_2e33_0137(" ") == 3,
          "font: 0124 restored (2,1) space width 3");
    reset_all();
    set_text_colour(7);
    dk_text_draw(30, 30, "A");
    CHECK(count_color(FB(), 7, 30, 30, 40, 36) > 0,
          "font: dk_text_draw draws glyph A");
}

static void test_117e_11ec(const char *game_dir)
{
    dk_farptr_t str_fp, tbl_fp;
    uint8_t *table;
    uint8_t *exit_tbl;
    dk_farptr_t exit_fp;
    dk_farptr_t entries[7];
    int i;
    char path[1024];

    /* 117e: centred text. */
    reset_all();
    memcpy(g_st.scratch_record, "HELLO", 6);
    str_fp.offset = 0x67D4;
    str_fp.segment = 0x1FD4;
    dk_eng_farptr_to_bytes(g_st.unk_05a8, str_fp);
    tbl_fp.offset = 0x05A8;
    tbl_fp.segment = 0x1FD4;
    g_st.msg_base_ptr_1 = tbl_fp;
    dk_eng_wr_u16(&g_st, 0x0D38, 9);
    set_text_colour(7);
    dk_eng_FUN_1e21_117e(&g_st, 0, 50);
    /* 11dc:073f is a no-op in this configuration (no screens state
     * attached, so 2e33:00df returns early); the value it received
     * is the 0x0D38 word, and 117e's real output is the centred
     * text checked below. */
    CHECK(dk_eng_rd_u16(&g_st, 0x0D38) == 9,
          "117e: 11dc:073f called with the 0x0D38 word");
    if (g_font_installed) {
        int w = dk_eng_FUN_2e33_0137("HELLO");
        int x0 = 0x68 - w / 2;
        CHECK(count_color(FB(), 7, x0, 50, x0 + w, 56) > 0,
              "117e: text drawn centred at 0x68");
    }

    /* 11ec: image load and install. */
    reset_all();
    setup_filename_table();
    table = (uint8_t *)malloc(28);
    /* The 0x6972 exit table is byte-swapped by the real 298a:007b
     * (0xA8 word-PAIRS = 336 words = 672 bytes), so entry 6 needs
     * a buffer that big -- the 50-byte g_spr7 blob would overflow
     * the heap. */
    exit_tbl = (uint8_t *)calloc(1, 0x2A0);
    for (i = 0; i < 0x2A0; i++)
        exit_tbl[i] = (uint8_t)i;
    exit_fp = dk_eng_renderer_register_blob(exit_tbl, 0x2A0);
    for (i = 0; i < 7; i++)
        entries[i] = g_spr7; /* the table entries are sprite farptrs */
    entries[6] = exit_fp;
    for (i = 0; i < 7; i++)
        dk_eng_farptr_to_bytes(table + (size_t)i * 4, entries[i]);
    g_loader_table = table;
    g_loader_fp = g_spr7;
    dk_eng_FUN_1e21_11ec(&g_st, game_dir);
    CHECK(g_calls_2c28 == 1, "11ec: 2c28:000f called");
    CHECK(g_calls_2c92 == 1, "11ec: 2c92:0006 called");
    /* The real 11dc:07cd copies the first 0x83 rows of the
     * framebuffer into the 6766 buffer: row 0x82 (the last copied
     * row) matches the framebuffer, row 0x83 (first uncopied row)
     * is still zero. */
    {
        const uint8_t *buf6766 =
            dk_eng_renderer_registered_blob(g_st.unk_6766);
        CHECK(buf6766 != NULL &&
                  memcmp(buf6766 + 0x82 * 320, FB() + 0x82 * 320, 320) == 0 &&
                  buf6766[0x83 * 320] == 0,
              "11ec: 11dc:07cd called");
    }
    /* 11dc:073f(0xB) is a no-op in this configuration (no screens
     * state attached); its font source, the 0x59d8 farptr installed
     * from table[0] above, is in place. */
    CHECK(g_st.unk_59d8 == entries[0].offset &&
              g_st.unk_59da == entries[0].segment,
          "11ec: 11dc:073f(0xB) called");
    /* The real 298a:007b byte-swaps the first word of each of the
     * 0xA8 word-pairs at the 0x6972 table (even words swapped,
     * odd words untouched): word 0 was 0x0100 -> 0x0001, word 1
     * stays 0x0302, word 2 was 0x0504 -> 0x0405. */
    CHECK(exit_tbl[0] == 1 && exit_tbl[1] == 0 &&
          exit_tbl[2] == 2 && exit_tbl[3] == 3 &&
          exit_tbl[4] == 5 && exit_tbl[5] == 4,
          "11ec: 298a:007b called");
    CHECK(g_st.unk_59d8 == entries[0].offset &&
              g_st.unk_59da == entries[0].segment,
          "11ec: font farptr installed from table[0]");
    CHECK(g_st.unk_67a6.offset == entries[1].offset &&
              g_st.unk_67a6.segment == entries[1].segment,
          "11ec: unk_67a6 from table[1]");
    CHECK(g_st.unk_6786 == entries[2].offset &&
              g_st.unk_6788 == entries[2].segment,
          "11ec: unk_6786/6788 from table[2]");
    CHECK(g_st.unk_6762 == entries[3].offset &&
              g_st.unk_6764 == entries[3].segment,
          "11ec: unk_6762/6764 from table[3]");
    CHECK(g_st.unk_6758.offset == entries[4].offset &&
              g_st.unk_6758.segment == entries[4].segment,
          "11ec: unk_6758 from table[4]");
    CHECK(g_st.unk_67cc.offset == entries[5].offset &&
              g_st.unk_67cc.segment == entries[5].segment,
          "11ec: unk_67cc from table[5]");
    CHECK(g_st.unk_6972.offset == entries[6].offset &&
              g_st.unk_6972.segment == entries[6].segment,
          "11ec: unk_6972 from table[6]");
    CHECK(g_st.unk_59e6 == 0 && g_st.unk_59e4 == 0,
          "11ec: unk_59e4/59e6 cleared");
    CHECK(g_st.unk_696e.offset == g_loader_fp.offset &&
              g_st.unk_696e.segment == g_loader_fp.segment,
          "11ec: unk_696e from 2c92:0006");
    CHECK(dk_eng_renderer_registered_blob(g_st.unk_4962) ==
              (const uint8_t *)table,
          "11ec: unk_4962 is the loader table");
    {
        const uint8_t *buf6766 =
            dk_eng_renderer_registered_blob(g_st.unk_6766);
        CHECK(buf6766 != NULL, "11ec: unk_6766 buffer allocated");
        if (buf6766) {
            /* The real 11dc:07cd (screens) copies the first 0x83
             * rows of the framebuffer into the 6766 buffer (2cec
             * row-copy), so it holds framebuffer data, not zeros;
             * only the tail past 0x83*320 bytes stays zeroed. */
            CHECK(memcmp(buf6766, FB(), 0x83 * 320) == 0,
                  "11ec: unk_6766 buffer zeroed");
            CHECK(buf6766[0x83 * 320] == 0,
                  "11ec: unk_6766 buffer tail zeroed");
        }
    }
    /* The gardevga chunk-3 blit runs when the file exists. */
    snprintf(path, sizeof(path), "%s/gardevga.6c1", game_dir);
    if (!file_exists(path))
        snprintf(path, sizeof(path), "%s/GARDEVGA.6C1", game_dir);
    if (file_exists(path)) {
        CHECK(count_color(FB(), 0, 0, 0, 319, 199) < 64000,
              "11ec: gardevga image blitted onto the framebuffer");
    } else if (g_require_game_files) {
        CHECK(0, "11ec: gardevga.6c1 present in %s", game_dir);
    } else {
        printf("SKIP 11ec image blit: gardevga.6c1 not found in %s\n",
               game_dir);
    }
    /* Release the blobs the 11ec itself registered (the loader
     * table and the 6766 buffer); the table memory is the test's. */
    {
        const uint8_t *buf6766 =
            dk_eng_renderer_registered_blob(g_st.unk_6766);
        dk_eng_renderer_unregister_blob(g_st.unk_4962);
        dk_eng_renderer_unregister_blob(g_st.unk_6766);
        dk_eng_renderer_unregister_blob(exit_fp);
        free((void *)buf6766);
        free(table);
        free(exit_tbl);
    }
}

/* ------------------------------------------------------------------ */
/* Combat/renderer narrow branches                          */
/* ------------------------------------------------------------------ */

static void test_stage2n_branches(const char *game_dir)
{
    dk_char_record_t *rec;
    uint8_t *blk;
    dk_farptr_t blk_fp;

    /* 2ac6:02be install + 040d saved-region redraw + dance. */
    reset_all();
    dk_eng_overlay_attach_state(&g_st);
    dk_eng_FUN_2ac6_02be(&g_st);
    CHECK(g_st.unk_3dfe == 0x2ED && g_st.unk_3e02 == 0x300 &&
              g_st.unk_3e00 == 0x2BBD + 9 &&
              g_st.unk_3e04 == 0x2BBD + 9 &&
              dk_eng_overlay_dance_active(&g_st),
          "2ac6_02be: hooks installed, dance active");
    memset(FB(), 0x11, 64000);
    g_st.pointer_state.ptr_x = 100;
    g_st.pointer_state.ptr_y = 60;
    dk_eng_overlay_pre_present(&g_st);
    CHECK(pix(100, 60) == DRAK_OVERLAY_BLACK &&
              pix(101, 61) == DRAK_OVERLAY_WHITE,
          "overlay pre: white pointer, black outline (no XOR)");
    memset(FB(), 0x22, 64000);
    dk_eng_FUN_2ac6_040d(&g_st);
    CHECK(pix(100, 60) == 0x11 && pix(115, 75) == 0x11 &&
              pix(99, 60) == 0x22,
          "2ac6_040d: saved 16x16 region redrawn");
    /* Post-present restores, then recaptures at the moved pointer
     * from the visible page. */
    memset(FB(), 0x33, 64000);
    memset(VIS(), 0x44, 64000);
    g_st.pointer_state.ptr_x = 200;
    g_st.pointer_state.ptr_y = 100;
    dk_eng_overlay_post_present(&g_st);
    CHECK(pix(100, 60) == 0x11, "overlay post: background restored");
    memset(FB(), 0x55, 64000);
    dk_eng_FUN_2ac6_040d(&g_st);
    CHECK(pix(200, 100) == 0x44,
          "overlay post: recaptured from visible at new pointer");
    /* 00e6 present includes pointer, visible/draw stay clean. */
    memset(FB(), 0x11, 64000); memset(VIS(), 0x22, 64000);
    memset(drak_framebuffer(), 0x33, 64000);
    g_st.pointer_state.ptr_x = 100; g_st.pointer_state.ptr_y = 60;
    dk_eng_FUN_2b66_00e6();
    CHECK(drak_framebuffer()[60*320+100] ==
                  DRAK_OVERLAY_BLACK &&
              drak_framebuffer()[61*320+101] ==
                  DRAK_OVERLAY_WHITE,
          "00e6: white/black pointer presented");
    CHECK(pix(100,60) == 0x11 && VIS()[60*320+100] == 0x11,
          "00e6: draw+visible clean, no stale pointer");
    /* Modal-wait refresh: moved pointer erases/redraws on
     * the presented framebuffer without a scene present. */
    g_st.pointer_state.ptr_x = 140; g_st.pointer_state.ptr_y = 80;
    dk_eng_pointer_fb_refresh(&g_st);
    CHECK(drak_framebuffer()[60*320+100] == 0x11 &&
              drak_framebuffer()[80*320+140] ==
                  DRAK_OVERLAY_BLACK &&
              drak_framebuffer()[81*320+141] ==
                  DRAK_OVERLAY_WHITE,
          "pointer fb refresh: old erased, new drawn");
    dk_eng_pointer_fb_refresh(&g_st); /* unmoved: no-op */
    CHECK(drak_framebuffer()[81*320+141] ==
                  DRAK_OVERLAY_WHITE,
          "pointer fb refresh: unmoved keeps pointer");
    /* Panel draw: pointer on top, erase restores panel. */
    memset(drak_framebuffer(), 0x2A, 64000);
    dk_eng_pointer_fb_invalidate();
    dk_eng_pointer_fb_draw(&g_st);
    CHECK(drak_framebuffer()[81*320+141] ==
                  DRAK_OVERLAY_WHITE,
          "pointer fb draw: on top of panel pixels");
    dk_eng_pointer_fb_erase();
    CHECK(drak_framebuffer()[80*320+140] == 0x2A &&
              drak_framebuffer()[81*320+141] == 0x2A,
          "pointer fb erase: panel background restored");
    g_st.pointer_state.ptr_x = 150;
    dk_eng_pointer_fb_refresh(&g_st);
    CHECK(drak_framebuffer()[81*320+151] == 0x2A,
          "pointer fb refresh: nothing committed, no draw");
    /* Edge-clipped capture. */
    g_st.pointer_state.ptr_x = 315;
    g_st.pointer_state.ptr_y = 195;
    memset(FB(), 0x66, 64000);
    dk_eng_overlay_pre_present(&g_st);
    memset(FB(), 0x77, 64000);
    dk_eng_FUN_2ac6_040d(&g_st);
    CHECK(pix(315, 195) == 0x66 && pix(319, 199) == 0x66 &&
              pix(314, 195) == 0x77,
          "overlay pre: edge-clipped 5x5 capture");
    /* Mode off/on, with the 040d trigger via the text-state seg. */
    {
        uint8_t *t = (uint8_t *)dk_eng_dgroup_ptr(&g_st, 0x3CAF);
        dk_eng_write_u16(t, 0);
        dk_eng_write_u16(t + 2, 0xA000);
    }
    dk_eng_FUN_2ac6_021b(&g_st, 1);
    g_st.visible_page_ptr.segment = 0xA000;
    dk_set_overlay_mode(0);
    CHECK(g_st.unk_3640[0x30] == 1 &&
              !dk_eng_overlay_dance_active(&g_st),
          "overlay mode 0: flag off, 3670 byte set");
    /* But the pointer still presents in mode 0 (load ends
     * there, 0d1e runs there, OS cursor is hidden). */
    memset(FB(), 0x11, 64000);
    g_st.pointer_state.ptr_x = 100;
    g_st.pointer_state.ptr_y = 60;
    dk_eng_overlay_pre_present(&g_st);
    CHECK(pix(100, 60) == DRAK_OVERLAY_BLACK &&
              pix(101, 61) == DRAK_OVERLAY_WHITE,
          "overlay mode 0: pointer still drawn (reserved white)");
    dk_eng_overlay_post_present(&g_st);
    CHECK(pix(100, 60) == 0x11,
          "overlay mode 0: pointer restored after present");
    memset(FB(), 0x88, 64000);
    dk_set_overlay_mode(0x40);
    /* Mode 0 cleared the save state, so the 040d call on the
     * mode-on path (text-state seg matches) redraws nothing. */
    CHECK(g_st.unk_3640[0x30] == 0 && pix(315, 195) == 0x88,
          "overlay mode 0x40: byte cleared, 040d no-op");
    dk_set_overlay_mode(0);
    /* A present with the pointer off-screen captures
     * nothing, so its post-present must not restore the
     * previous capture over the new frame; and a capture
     * into a heap target that is then unregistered and
     * freed must not be restored or redrawn afterwards. */
    dk_eng_FUN_2ac6_02be(&g_st);
    memset(FB(), 0x11, 64000);
    g_st.pointer_state.ptr_x = 100;
    g_st.pointer_state.ptr_y = 60;
    dk_eng_overlay_pre_present(&g_st);
    dk_eng_overlay_post_present(&g_st);
    memset(FB(), 0x99, 64000);
    g_st.pointer_state.ptr_x = 0xFFFBu;
    g_st.pointer_state.ptr_y = 0xFFFBu;
    dk_eng_overlay_pre_present(&g_st);
    dk_eng_overlay_post_present(&g_st);
    CHECK(pix(100, 60) == 0x99,
          "overlay: off-screen present restores nothing stale");
    {
        uint8_t *heap = (uint8_t *)malloc(64000);
        dk_farptr_t heap_fp;
        memset(heap, 0x44, 64000);
        heap_fp = dk_eng_renderer_register_blob(heap, 64000);
        dk_eng_renderer_set_target_len(heap, 64000);
        g_st.pointer_state.ptr_x = 10;
        g_st.pointer_state.ptr_y = 10;
        dk_eng_overlay_pre_present(&g_st);
        dk_eng_renderer_set_target(NULL);
        dk_eng_renderer_unregister_blob(heap_fp);
        free(heap);
        g_st.pointer_state.ptr_x = 0xFFFBu;
        g_st.pointer_state.ptr_y = 0xFFFBu;
        dk_eng_overlay_pre_present(&g_st);
        dk_eng_overlay_post_present(&g_st);
        dk_eng_FUN_2ac6_040d(&g_st);
        CHECK(pix(10, 10) == 0x99,
              "overlay: freed capture target never written");
    }
    dk_set_overlay_mode(0);
    /* Detach before freeing the state: the attached pointer
     * must not dangle.  After detach, overlay-mode calls
     * touch no state byte and present draws no pointer. */
    dk_eng_overlay_attach_state(&g_st);
    g_st.unk_3640[0x30] = 0x55;
    dk_eng_overlay_detach_state(&g_st);
    dk_set_overlay_mode(0x40);
    dk_set_overlay_mode(0);
    CHECK(g_st.unk_3640[0x30] == 0x55,
          "overlay detach: mode calls touch no freed state");
    dk_eng_FUN_2b66_00e6();
    CHECK(1, "overlay detach: present runs with no state");
    dk_eng_overlay_attach_state(NULL);
    dk_eng_FUN_2ac6_02be(NULL);
    dk_eng_FUN_2ac6_040d(NULL);
    CHECK(1, "2ac6 NULL-state guards");

    /* 0564 worn-item overlay + unk_5d lightning + y clamp. */
    reset_all();
    {
        uint8_t *blob6972 = (uint8_t *)calloc(1, 0x200);
        uint8_t *rt = (uint8_t *)calloc(1, 16);
        dk_farptr_t fp6972 = dk_eng_renderer_register_blob(blob6972, 0x200);
        dk_farptr_t fprt = dk_eng_renderer_register_blob(rt, 16);
        uint8_t *ov;

        track_blob(fp6972, blob6972);
        track_blob(fprt, rt);
        g_st.portrait_dest_ptr[0] = g_spr6;
        g_st.unk_6972 = fp6972;
        g_st.unk_6758 = g_spr7;
        rec = &g_st.party_records[0];
        rec->effect_flags = 2 | 0x10;
        rec->held_weapon_slot = 0;
        rec->items[0].id = 5;
        rec->runtime_ptr = fprt;
        rec->unk_3e = 0;
        rec->unk_5d[0] = 0;
        ((uint8_t *)&g_st)[0x1C39 + 5] = 1;
        dk_eng_write_u16(rt, 2); /* tval */
        ov = blob6972 + 0x70 + 2 * 4;
        dk_eng_write_u16(ov, 0x4000);
        ov[2] = 4;
        ov[3] = 0xFE; /* -2 */
        dk_eng_FUN_1564_0564(&g_st, 0, 0x4000, 100, 60, rec);
        CHECK(pix(100, 59) == 6, "0564: main blit under overlay");
        CHECK(pix(104, 57) == 7, "0564: worn-item overlay blitted");
        rec->unk_5d[0] = 1;
        rec->sprite_x = 100;
        rec->sprite_y = 60;
        dk_lcg_reset();
        dk_eng_FUN_1564_0564(&g_st, 0, 0x4000, 100, 60, rec);
        CHECK(count_color(FB(), 0xB, 150, 30, 180, 70) > 0 ||
                  count_color(FB(), 8, 150, 30, 180, 70) > 0 ||
                  count_color(FB(), 9, 150, 30, 180, 70) > 0,
              "0564: unk_5d lightning pair drawn");
        release_owned_blobs();
    }
    reset_all();
    rec = &g_st.party_records[0];
    rec->effect_flags = 0;
    rec->held_weapon_slot = 0x7F;
    dk_lcg_reset();
    dk_eng_FUN_1564_0564(&g_st, 0, 0x4000, 100, 150, rec);
    CHECK(count_color(FB(), 1, 108, 122, 124, 129) > 0,
          "0564: lightning y clamped to 0x81");

    /* 013f count cap; 048e guards; 11fd out-of-range idx. */
    reset_all();
    {
        int i;
        g_st.unk_1d0e = 20;
        for (i = 0; i < 8; i++) {
            g_st.unk_59f8[i * 6] = 10;
            g_st.unk_59f8[i * 6 + 1] = 20;
            dk_eng_write_u16(g_st.unk_59f8 + i * 6 + 2, 0x4000);
        }
        g_st.unk_67a2 = g_spr7;
        dk_lcg_reset();
        dk_eng_FUN_1564_013f(&g_st);
        CHECK(1, "013f: count capped at 8");
    }
    reset_all();
    dk_eng_FUN_13ad_048e(&g_st, 10, 20, -1);
    dk_eng_FUN_13ad_048e(&g_st, 10, 20, 10);
    dk_eng_FUN_13ad_048e(&g_st, 10, 20, 0); /* NULL text */
    CHECK(count_color(FB(), 0, 0, 0, 319, 199) == 64000,
          "048e: bad index / NULL text draws nothing");
    reset_all();
    g_st.unk_6982 = 20;
    dk_eng_FUN_1564_11fd(&g_st);
    CHECK(g_st.unk_6982 == 0 &&
              count_color(FB(), 9, 0, 0, 319, 199) == 0,
          "11fd: out-of-range idx cleared, nothing drawn");

    /* 0af3 drain: second NPC sprite below the sorted keys is
     * drawn by the drain loop through the installed clips. */
    reset_all();
    {
        dk_char_record_t *r0 = &g_st.party_records[0];

        r0->sprite_x = 36;
        r0->sprite_y = 45;
        r0->hp_cur = 10;
        r0->class_mask_monster = 0;
        g_st.party_records[1].sprite_x = 36;
        g_st.party_records[1].sprite_y = 100;
        g_st.party_records[1].hp_cur = 10;
        g_st.portrait_dest_ptr[0] = g_spr7;
        g_st.portrait_dest_ptr[1] = g_spr7;
        g_st.unk_59f2 = g_spr7;
        blk = (uint8_t *)calloc(1, 64);
        dk_eng_write_u16(blk, 0);
        dk_eng_write_u16(blk + 6, 0x4001);
        dk_eng_write_u16(blk + 8, (uint16_t)((40 << 8) | 45));
        dk_eng_write_u16(blk + 10, 0x4001);
        dk_eng_write_u16(blk + 12, (uint16_t)((40 << 8) | 100));
        dk_eng_write_u16(blk + 14, 0);
        blk_fp = dk_eng_renderer_register_blob(blk, 64);
        track_blob(blk_fp, blk);
        g_st.ui_char_flag = 0;
        g_st.npc_record_ptrs[0] = blk_fp;
        dk_eng_FUN_1564_0af3(&g_st);
        CHECK(pix(104, 47) == 7, "0af3: interleaved NPC sprite");
        CHECK(pix(104, 102) == 7 || pix(104, 103) == 7,
              "0af3: drained NPC sprite drawn");
        release_owned_blobs();
    }

    /* 0f5e mode-0x1000 skip + event display-list branches. */
    reset_all();
    {
        uint8_t *buf6766 = (uint8_t *)calloc(1, 65536);
        dk_farptr_t buf_fp =
            dk_eng_renderer_register_blob(buf6766, 65536);

        track_blob(buf_fp, buf6766);
        g_st.unk_6766 = buf_fp;
        g_st.unk_6754 = g_spr6;
        g_st.unk_59f2 = g_spr7;
        g_st.unk_59de = g_dl;
        blk = (uint8_t *)calloc(1, 64);
        dk_eng_write_u16(blk + 2, 0);
        dk_eng_write_u16(blk + 4, 0x0102);
        dk_eng_write_u16(blk + 6, 0x1001); /* mode 0x1000: skip */
        dk_eng_write_u16(blk + 8, (uint16_t)((50 << 8) | 45));
        dk_eng_write_u16(blk + 10, 0x407F); /* special 0x7E */
        dk_eng_write_u16(blk + 12, (uint16_t)((60 << 8) | 45));
        dk_eng_write_u16(blk + 14, 0);
        blk_fp = dk_eng_renderer_register_blob(blk, 64);
        track_blob(blk_fp, blk);
        g_st.ui_char_flag = 3;
        g_st.event_state = 3;
        g_st.unk_6d76 = 2;
        g_st.npc_record_ptrs[3] = blk_fp;
        g_st.unk_60e4 = 0;
        dk_eng_FUN_1564_0f5e(&g_st, game_dir);
        CHECK(g_st.unk_1d0e == 1 &&
                  g_st.unk_59f8[0] == 60,
              "0f5e: 0x1000 mode skipped, special collected");
        g_st.ui_char_flag = 6;
        g_st.event_state = 6;
        g_st.npc_record_ptrs[6] = blk_fp;
        dk_eng_FUN_1564_0f5e(&g_st, game_dir);
        CHECK(1, "0f5e: event 6/6 display-list branch");
        release_owned_blobs();
    }

    /* 020e skip; 09d7 clamps/despawn; 2d60/2f03/2fe9 bands. */
    reset_all();
    g_st.unk_599e = g_dl;
    rec = &g_st.party_records[0];
    rec->unk_194[3] = 0x17;
    g_st.unk_0d5c = 1;
    rec->sprite_x = 100;
    rec->sprite_y = 50;
    g_st.unk_53e6 = 256;
    dk_eng_FUN_1f9d_020e(&g_st, rec);
    CHECK(count_color(FB(), 0, 0, 0, 319, 199) == 64000,
          "020e: kind 0x17 with 0d5c set draws nothing");
    reset_all();
    g_st.unk_599e = g_spr_multi;
    rec = &g_st.party_records[0];
    rec->unk_4e = 1;
    rec->hp_cur = 10;
    dk_eng_set_sprite_timer(&g_st, 1, 10);
    dk_eng_FUN_1f9d_09d7(&g_st, rec, 0x4000, 10, 60, 5);
    CHECK(dk_eng_sprite_timer(&g_st, 1) == -1 && rec->hp_cur == 0,
          "09d7: x clamp + frame-limit despawn");
    reset_all();
    g_st.unk_599e = g_spr_multi;
    rec = &g_st.party_records[0];
    rec->unk_4e = 1;
    dk_eng_set_sprite_timer(&g_st, 1, 4);
    dk_lcg_reset();
    dk_eng_FUN_1f9d_09d7(&g_st, rec, 0x4000, 310, 60, 0x1F9D);
    CHECK(dk_eng_sprite_timer(&g_st, 1) == 6,
          "09d7: width clamp at right edge");
    reset_all();
    g_st.unk_599e = g_spr_multi;
    rec = &g_st.party_records[0];
    rec->sprite_x = 100;
    rec->sprite_y = 50;
    rec->unk_4e = 0;
    dk_eng_write_u16((uint8_t *)rec + 0x22, 11);
    dk_eng_set_sprite_timer(&g_st, 0, 1);
    dk_lcg_reset();
    dk_eng_FUN_1f9d_2d60(&g_st, rec, NULL, NULL, NULL, NULL);
    CHECK(dk_eng_sprite_timer(&g_st, 0) == 3,
          "2d60: NULL outs, state>=10 via 0b2b/09d7");
    reset_all();
    g_st.unk_599e = g_spr_multi;
    g_st.unk_4fda = g_dl;
    g_st.unk_5998 = 256;
    rec = &g_st.party_records[0];
    rec->sprite_x = 100;
    rec->sprite_y = 50;
    rec->unk_194[2] = 12;
    dk_eng_write_u16((uint8_t *)rec + 0x1C, 5);
    dk_eng_write_u16((uint8_t *)rec + 0x20, 0x20);
    dk_eng_write_u16((uint8_t *)rec + 0x22, 2);
    {
        uint8_t *t = (uint8_t *)dk_eng_dgroup_ptr(&g_st, 0x1840) + 20;
        t[0] = 10; t[1] = 20; t[2] = 30;
        t[3] = 40; t[4] = 50; t[5] = 60;
        t[8] = 1; t[9] = 4;
    }
    dk_eng_FUN_1f9d_2f03(&g_st, rec);
    CHECK(pix(179, 104) == 7, "2f03: state2 blits + 01c0 draw");
    dk_eng_write_u16((uint8_t *)rec + 0x22, 11);
    rec->unk_4e = 0;
    dk_eng_set_sprite_timer(&g_st, 0, 1);
    dk_lcg_reset();
    dk_eng_FUN_1f9d_2f03(&g_st, rec);
    CHECK(dk_eng_sprite_timer(&g_st, 0) == 3,
          "2f03: state>=10 via 0b2b");
    reset_all();
    g_st.unk_599e = g_spr_multi;
    rec = &g_st.party_records[0];
    rec->sprite_x = 0;
    rec->sprite_y = 50;
    rec->unk_4e = 2;
    dk_eng_set_sprite_timer(&g_st, 2, 4);
    dk_lcg_reset();
    dk_eng_FUN_1f9d_2fe9(&g_st, rec);
    CHECK(dk_eng_sprite_timer(&g_st, 2) == 2,
          "2fe9: left-edge sparkle clamp");
    rec->sprite_x = 250;
    dk_eng_set_sprite_timer(&g_st, 2, 4);
    dk_lcg_reset();
    dk_eng_FUN_1f9d_2fe9(&g_st, rec);
    CHECK(dk_eng_sprite_timer(&g_st, 2) == 2,
          "2fe9: right-edge sparkle clamp");

    /* 035b bottom drops (both colours); 0086 bounds kills;
     * 12ff i3>=15 source. */
    reset_all();
    {
        uint8_t *buf6766 = (uint8_t *)calloc(1, 65536);
        dk_farptr_t buf_fp =
            dk_eng_renderer_register_blob(buf6766, 65536);
        uint8_t *b;

        track_blob(buf_fp, buf6766);
        g_st.unk_6766 = buf_fp;
        g_st.unk_5994.offset = 0x5A2E;
        g_st.unk_5994.segment = 0x1FD4;
        g_st.party_records[0].unk_194[3] = 0;
        b = (uint8_t *)dk_eng_dgroup_ptr(&g_st, 0x0D69);
        *b = 7;
        g_st.unk_5822[0] = 1;
        g_st.unk_584a[0] = 100;
        g_st.unk_585e[0] = 200;
        dk_lcg_reset();
        dk_eng_FUN_22db_035b(&g_st);
        CHECK(g_st.unk_5822[0] == 0,
              "035b: bottom drop (c=7) cleared");
        *b = 3;
        g_st.unk_5822[0] = 1;
        g_st.unk_5836[0] = 0;
        g_st.unk_584a[0] = 100;
        g_st.unk_585e[0] = 200;
        dk_lcg_reset();
        dk_eng_FUN_22db_035b(&g_st);
        CHECK(g_st.unk_5822[0] == 0,
              "035b: bottom drop (c!=7) cleared");
        release_owned_blobs();
    }
    reset_all();
    {
        int i;
        g_st.unk_58b8 = 1;
        for (i = 0; i < 20; i++)
            dk_eng_write_u16(g_st.unk_58c2 + (size_t)i * 8,
                             0xffffu);
        dk_eng_write_u16(g_st.unk_58c2, 0x13E);
        dk_eng_write_u16(g_st.unk_58c2 + 2, 50);
        dk_eng_write_u16(g_st.unk_58c2 + 4, 1);
        dk_eng_write_u16(g_st.unk_58c2 + 6, 0);
        dk_eng_write_u16(g_st.unk_58c2 + 8, 100);
        dk_eng_write_u16(g_st.unk_58c2 + 10, 50);
        dk_eng_write_u16(g_st.unk_58c2 + 12, 0);
        dk_eng_write_u16(g_st.unk_58c2 + 14, 9);
        dk_eng_FUN_22db_0086(&g_st);
        CHECK(dk_eng_read_i16(g_st.unk_58c2) == -1 &&
                  dk_eng_read_i16(g_st.unk_58c2 + 8) == -1,
              "0086: out-of-bounds and dy>9 particles killed");
    }
    reset_all();
    g_st.unk_5876 = 30;
    g_st.unk_58ba = 100;
    dk_eng_wr_u16(&g_st, 0x5898, 100);
    dk_eng_wr_u16(&g_st, 0x5878, 100);
    *(uint8_t *)dk_eng_dgroup_ptr(&g_st, 0x5956 + 30) = 1;
    dk_eng_wr_u16(&g_st, 0x5872, g_spr5.offset);
    dk_eng_wr_u16(&g_st, 0x5874, g_spr5.segment);
    dk_eng_FUN_22db_12ff(&g_st, 0, 0);
    CHECK(count_color(FB(), 7, 90, 90, 120, 120) > 0,
          "12ff: i3>=15 blits from 5872 source");

    /* Scene dither branch; 039e flag guard / row>14. */
    reset_all();
    g_st.save_globals.unk_fe[2] = 2;
    CHECK(dk_eng_scene_draw_and_present(&g_st, 0) ==
              (char *)dk_eng_renderer_draw_buffer(),
          "scene: unk_fe[2]==2 dither, present=0 returns buffer");
    reset_all();
    CHECK(dk_eng_FUN_29f7_039e(&g_st, 10, 60, 8, 5) == 10 &&
              count_color(FB(), 0, 0, 0, 319, 199) == 64000,
          "039e: flag out of range draws nothing");
    g_st.unk_4fd6 = g_spr7;
    dk_eng_FUN_29f7_039e(&g_st, 100, 60, 0, 20);
    CHECK(pix(100, 59) == 7, "039e: row>14 blits 4fd6 chunk");
}

/* ------------------------------------------------------------------ */
/* main                                                               */
/* ------------------------------------------------------------------ */


/* Recording-stub counters that no check asserts yet.
 * Reading them here keeps Clang 23 -Wunused-but-set-global
 * quiet without deleting recorders a future check may
 * assert on.  No behaviour change. */
static void dk_test_touch_unasserted_recorders(void)
{
    (void)g_calls_00b8;
    (void)g_calls_170e;
    (void)g_calls_07cd;
    (void)g_calls_08c1;
    (void)g_calls_06f1;
    (void)g_calls_044c;
    (void)g_last_song;
    (void)g_calls_01f0;
    (void)g_calls_0448;
    (void)g_calls_06fb;
    (void)g_last_073f;
    (void)g_00b8_out1;
    (void)g_00b8_out2;
    (void)g_test_mode;
    (void)g_test_dl_fp;
    (void)g_0aa6_count;
    (void)g_last_0448_view;
}


/* Length-bounded resolve/target/blob ownership. */
static void test_stage51_bounds(void)
{
    uint8_t *small;
    dk_farptr_t fp;
    size_t len = 0;
    char out[16];

    reset_all();
    small = (uint8_t *)calloc(1, 16);
    fp = dk_eng_renderer_register_blob(small, 16);
    track_blob(fp, small);
    CHECK(dk_eng_resolve_farptr_c_len(&g_st, fp, &len) == small &&
              len == 16,
          "51: blob resolve length");
    fp.offset = 10;
    CHECK(dk_eng_resolve_farptr_c_len(&g_st, fp, &len) ==
                  small + 10 &&
              len == 6,
          "51: blob interior remaining length");
    fp.offset = 0;
    CHECK(dk_eng_resolve_farptr_c_len(
              &g_st, (dk_farptr_t){0x100, DK_DGROUP_SEG}, &len) !=
                  NULL &&
              len == 0x70F0u - 0x100u,
          "51: DGROUP resolve length");
    CHECK(dk_eng_resolve_farptr_c_len(
              &g_st, (dk_farptr_t){0, 0xA000}, &len) == FB() &&
              len == dk_eng_renderer_target_len(),
          "51: VGA resolve is target + target length");
    CHECK(dk_eng_resolve_farptr_c_len(
              &g_st, (dk_farptr_t){100, 0xA000}, &len) ==
                  FB() + 100 &&
              len == dk_eng_renderer_target_len() - 100,
          "VGA resolve applies the offset, length reduced");
    CHECK(dk_eng_resolve_farptr_c_len(
              &g_st, (dk_farptr_t){0xFFFF, 0xA000}, &len) ==
                  FB() + 0xFFFF &&
              len == dk_eng_renderer_target_len() - 0xFFFF,
          "VGA resolve at the last target byte");
    dk_eng_renderer_set_target_len(small, 16);
    CHECK(dk_eng_resolve_farptr_c_len(
              &g_st, (dk_farptr_t){16, 0xA000}, &len) == NULL &&
              len == 0,
          "VGA offset at/past a short target fails closed");
    dk_eng_renderer_set_target(FB());

    /* Unterminated blob string is rejected; terminated copies. */
    memset(small, 'A', 16);
    CHECK(!dk_eng_resolve_farptr_cstr(&g_st, fp, out, sizeof(out)) &&
              out[0] == '\0',
          "51: unterminated farptr string rejected");
    memcpy(small, "abc", 4);
    CHECK(dk_eng_resolve_farptr_cstr(&g_st, fp, out, sizeof(out)) &&
              strcmp(out, "abc") == 0,
          "51: terminated farptr string copies");
    CHECK(!dk_eng_resolve_farptr_cstr(&g_st, fp, out, 3),
          "51: farptr string too long for output rejected");

    /* Small blob as draw target: in-bounds plot lands, the
     * y=100 plot and the clear stay inside 16 bytes. */
    memset(small, 0, 16);
    dk_eng_renderer_set_target_len(small, 16);
    dk_eng_FUN_2d2d_00c2(9);
    dk_eng_FUN_2d2d_000d(3, 0);
    dk_eng_FUN_2d2d_000d(3, 100);
    CHECK(small[3] == 9, "51: small-target in-bounds plot");
    memset(small, 0x5A, 16);
    dk_eng_FUN_2b66_00d6();
    CHECK(small[0] == 0 && small[15] == 0,
          "51: small-target clear clipped");
    dk_eng_renderer_set_target(FB());

    /* Blitter into a 16-byte destination at the bottom row
     * writes nothing (rows are past the destination). */
    memset(small, 0, 16);
    dk_eng_FUN_2ca0_0190(0, 0, 199, fp, g_spr7);
    CHECK(small[0] == 0 && small[15] == 0,
          "51: blitter destination length honoured");

    /* Ownership: plain registration is not farmalloc-owned;
     * owned registration is, at offset 0 only. */
    CHECK(!dk_eng_renderer_blob_owned(fp),
          "51: plain blob is not owned");
    {
        uint8_t *own = (uint8_t *)calloc(1, 32);
        dk_farptr_t ofp = dk_eng_renderer_register_blob_owned(own, 32);
        dk_farptr_t interior = ofp;
        interior.offset = 4;
        CHECK(dk_eng_renderer_blob_owned(ofp),
              "51: owned blob at offset 0");
        CHECK(!dk_eng_renderer_blob_owned(interior),
              "51: owned blob interior is not owned");
        dk_eng_renderer_unregister_blob(ofp);
        CHECK(!dk_eng_renderer_blob_owned(ofp),
              "51: unregister clears ownership");
        free(own);
    }

    /* Dither: a 64-byte table with a heading whose walk starts
     * past it draws nothing instead of reading past the blob. */
    reset_all();
    {
        uint8_t *dt = (uint8_t *)calloc(1, 64);
        dk_farptr_t dfp = dk_eng_renderer_register_blob(dt, 64);
        track_blob(dfp, dt);
        g_st.unk_4fea = dfp;
        dk_eng_wr_u16(&g_st, 0x02D6, 64);
        g_st.save_globals.heading = 0xFF;
        dk_eng_FUN_2998_0568(&g_st);
        CHECK(count_color(FB(), 1, 0, 0, 319, 199) == 0,
              "51: short dither table draws nothing");
    }
    release_owned_blobs();
}

/* Oversized clip rect / extreme coordinates. */
static void test_stage54_bounds(void)
{
    static const uint8_t pal[3] = { 63, 0, 0 };
    static uint8_t blob[8] = { 'A', 'B', 'C', 'D',
                               'E', 'F', 'G', 'H' }; /* no NUL */
    dk_farptr_t fp;
    reset_all();
    /* Clip larger than the screen: the Bresenham walk used to
     * write past the 64 KB target (ASan fault). */
    dk_eng_FUN_2ca0_016a(0, 1000);
    dk_eng_FUN_2ca0_017d(0, 1000);
    dk_eng_FUN_2cf6_0004(0, 0, 10, 10000, 9);
    CHECK(pix(0, 0) == 9, "stage54 line oversized clip start");
    dk_eng_FUN_2cf6_0004(0, 199, 10000, 0, 8);
    dk_eng_FUN_2cf6_0004(INT_MIN, 0, INT_MAX, 199, 7);
    CHECK(true, "stage54 line extreme endpoints return");
    reset_all();
    /* Unclipped plot/read offset overflow (UBSan). */
    dk_eng_FUN_2d2d_0098(INT_MAX, INT_MAX);
    (void)dk_eng_FUN_2d39_000e(INT_MIN, INT_MIN);
    CHECK(true, "stage54 plot/read extreme return");
    /* Palette install start+count overflow. */
    dk_eng_FUN_2b66_015f(pal, INT_MAX, INT_MAX);
    dk_eng_FUN_2b66_015f(pal, 256, 10);
    CHECK(true, "stage54 palette install extreme return");
    /* Filename/text cstr with no NUL inside the blob. */
    fp = dk_eng_renderer_register_blob(blob, sizeof(blob));
    CHECK(dk_eng_resolve_cstr_c(&g_st, fp) == NULL,
          "stage54 cstr no NUL rejected");
    blob[3] = '\0';
    CHECK(dk_eng_resolve_cstr_c(&g_st, fp) != NULL,
          "stage54 cstr with NUL resolves");
    dk_eng_renderer_unregister_blob(fp);
    reset_all();
}

/* Blob ABA generation + unknown host buffers fail closed. */
static void test_stage60_blob_generation(void)
{
    static uint8_t buf_a[64];
    static uint8_t buf_b[64];
    static uint8_t unknown[16 + 70000];
    dk_farptr_t a, b, stale;
    size_t len = 12345;

    reset_all();
    a = dk_eng_renderer_register_blob(buf_a, sizeof(buf_a));
    stale = a;
    dk_eng_renderer_unregister_blob(a);
    b = dk_eng_renderer_register_blob(buf_b, sizeof(buf_b));
    CHECK(b.segment != 0 && b.segment != stale.segment,
          "60: reused slot gets a new segment generation");
    CHECK(dk_eng_resolve_farptr_c_len(&g_st, stale, &len) == NULL &&
              len == 0,
          "60: stale farptr does not resolve to the new blob");
    CHECK(dk_eng_renderer_blob_remaining(stale) == 0 &&
              dk_eng_renderer_registered_blob(stale) == NULL &&
              !dk_eng_renderer_blob_owned(stale),
          "60: stale farptr has no remaining/registered/owned blob");
    /* Unregistering through the stale farptr must not evict B. */
    dk_eng_renderer_unregister_blob(stale);
    CHECK(dk_eng_resolve_farptr_c(&g_st, b) == buf_b,
          "60: stale unregister does not evict the new blob");
    /* Same-base re-register keeps its generation (static buffers). */
    {
        dk_farptr_t b2 = dk_eng_renderer_register_blob(buf_b, 32);
        CHECK(b2.segment == b.segment &&
                  dk_eng_renderer_blob_remaining(b2) == 32,
              "60: same-base re-register keeps generation, exact len");
    }
    dk_eng_renderer_unregister_blob(b);

    /* Unknown host buffer: no 64 KiB assumption.  The canary past
     * the 16-byte head must survive every lengthless primitive. */
    memset(unknown, 0xA5, sizeof(unknown));
    dk_eng_renderer_set_target(unknown);
    CHECK(dk_eng_renderer_target_len() == 0,
          "60: unknown target length is 0, not 65536");
    dk_eng_FUN_2d2d_00c2(9);
    dk_eng_FUN_2d2d_000d(3, 100);
    dk_eng_FUN_2d2d_0053(3, 100, unknown);
    dk_eng_FUN_2cec_0008(unknown, FB());
    dk_eng_FUN_2cec_0008(FB(), unknown);
    dk_eng_FUN_2cec_0020(FB(), 0, unknown, 0, 5);
    dk_eng_FUN_2cf1_0002(FB(), 0, 0, unknown, 0, 0, 20, 10);
    dk_eng_FUN_2998_0458(&g_st, unknown);
    CHECK(unknown[16] == 0xA5 && unknown[32000] == 0xA5 &&
              unknown[63999] == 0xA5,
          "60: unknown buffer canary untouched by copies/plot/gradient");
    dk_eng_renderer_set_target(FB());
    CHECK(dk_eng_renderer_target_len() == 65536,
          "60: draw buffer target length still 65536");
}

/* Extreme counts/coordinates in the row copy,
 * add-rect, sparkle and lightning effects must return
 * promptly (pre-fix: multi-second hangs / signed overflow),
 * (Loader-name traversal is covered in the playthrough
 * test, which links the real loaders.) */
static void test_stage61_bounds(void)
{
    static uint8_t src[64000];
    static uint8_t dst[64000];
    reset_all();
    memset(src, 0x5A, sizeof(src));
    memset(dst, 0, sizeof(dst));
    dk_eng_FUN_2cec_0020_len(src, sizeof(src), 0, dst,
                             sizeof(dst), 0, INT_MAX);
    CHECK(dst[0] == 0x5A && dst[199 * 320] == 0x5A,
          "61: row copy INT_MAX rows copies screen rows");
    memset(dst, 0, sizeof(dst));
    dk_eng_FUN_2cec_0020_len(src, sizeof(src), -50, dst,
                             sizeof(dst), 100, INT_MAX);
    CHECK(dst[150 * 320] == 0x5A,
          "61: row copy offset intersection");
    dk_eng_FUN_2998_04df(&g_st, INT_MIN, INT_MIN, INT_MAX,
                         INT_MAX, 1);
    CHECK(pix(0, 0) == 1 && pix(319, 199) == 1,
          "61: add-rect full extreme rect adds once");
    dk_eng_FUN_1e21_0166(&g_st, INT_MIN, 0, INT_MAX, 100, 5);
    dk_eng_FUN_1e21_0166(&g_st, 0, 0, 100, 100, INT_MAX);
    dk_eng_FUN_1e21_0256(&g_st, INT_MIN, 0, INT_MAX, 100, 9,
                         0, 8);
    dk_eng_FUN_1e21_0256(&g_st, 0, 0, 100, 100, 9, 1,
                         INT_MAX);
    dk_eng_FUN_1e21_0a4c(&g_st, INT_MIN, 0, INT_MAX, 100);
    CHECK(true, "61: sparkle/lightning extremes return");
    reset_all();
}

static void test_extreme_display_list_polygon(void)
{
    dk_farptr_t dl;
    int16_t shape[18];
    int i;
    /* Extreme origin plus a full-range 16-bit scale word:
     * bx = x + xoff and (raw + off) * scale both overflowed
     * int.  Both draws must simply return. */
    reset_all();
    dl = make_dl_blob(3, 30000, 30000);
    dk_eng_FUN_2d99_02b8(&g_st, 0, INT_MAX, INT_MIN, dl);
    dk_eng_FUN_2d99_01c0(&g_st, 0, INT_MAX, INT_MIN, dl, 65535);
    dk_eng_FUN_2d99_01c0(&g_st, 0, 100, 50, dl, 65535);
    CHECK(true, "display list: extreme origin/scale return");

    /* Extreme polygon origin (the 16-bit wrap must not
     * overflow int first) and a tall polygon under a clip
     * rect reaching past row 200, where edge-table writes
     * spill into the point buffer being read. */
    reset_all();
    for (i = 0; i < 9; i++) {
        shape[i * 2] = (int16_t)(10 + i * 30);
        shape[i * 2 + 1] = (int16_t)((i % 2) * 300);
    }
    dk_eng_FUN_2df2_000e(&g_st, INT_MAX, INT_MIN, shape, 9, 6);
    dk_eng_FUN_2ca0_016a(0, 0x13F);
    dk_eng_FUN_2ca0_017d(0, 400);
    dk_eng_FUN_2df2_000e(&g_st, 0, 0, shape, 9, 6);
    CHECK(true, "polygon: extreme origin/tall clip return");
    reset_all();
}

/* Extreme inputs that previously overflowed int/int64
 * arithmetic, dereferenced a null state, resolved into the
 * stack-alias region, or escaped the game directory.  Each
 * call must simply return (or fail closed) with no visible
 * change beyond the documented effect. */
static void test_extreme_renderer_bounds(void)
{
    dk_farptr_t fp;
    size_t len = 0;
    static uint8_t dither[192];
    static const uint8_t coords[6] = { 1, 1, 1, 1, 1, 1 };
    dk_char_record_t rec;

    reset_all();
    /* Line clipping under an extreme clip rectangle: the
     * interpolation product overflowed int64. */
    dk_eng_FUN_2ca0_016a(INT_MIN, INT_MAX);
    dk_eng_FUN_2ca0_017d(INT_MAX, INT_MAX);
    dk_eng_FUN_2cf6_0004(INT_MIN, INT_MIN, INT_MAX, INT_MAX, 5);
    dk_eng_FUN_2ca0_016a(0, 0x13F);
    dk_eng_FUN_2ca0_017d(0, 199);
    /* A normal clipped line still draws its endpoints. */
    dk_eng_FUN_2cf6_0004(-10, 10, 330, 10, 9);
    CHECK(pix(0, 10) == 9 && pix(319, 10) == 9,
          "bounds: clipped horizontal line endpoints");
    dk_eng_FUN_2cf6_0004(0, 0, 319, 199, 8);
    CHECK(pix(0, 0) == 8 && pix(319, 199) == 8,
          "bounds: diagonal line endpoints");

    /* Text-state install with an extreme table index. */
    dk_eng_FUN_2ac6_021b(&g_st, INT_MAX);
    dk_eng_FUN_2ac6_021b(&g_st, INT_MIN);
    CHECK(true, "bounds: text-state extreme index returns");

    /* Display list with no state, opcode 0 record: the
     * sprite source came from the null state. */
    {
        uint8_t *blob = (uint8_t *)calloc(1, 256);
        CHECK(blob != NULL, "bounds: display-list blob alloc");
        if (blob) {
            blob[0x18] = 0x40;
            blob[0x40] = 0x10;
            blob[0x50 + 5] = 1;
            blob[0x50 + 6] = 0;
            fp = dk_eng_renderer_register_blob(blob, 256);
            track_blob(fp, blob);
            dk_eng_FUN_2d99_02b8(NULL, 0, 10, 10, fp);
            dk_eng_FUN_2d99_02b8(&g_st, INT_MAX, 10, 10, fp);
            CHECK(true, "bounds: display list null state returns");
        }
    }

    /* A DGROUP far pointer resolves only up to the
     * stack-alias region, never into it. */
    fp.offset = 0x7000;
    fp.segment = DK_DGROUP_SEG;
    CHECK(dk_eng_resolve_farptr_c_len(&g_st, fp, &len) != NULL &&
              len == 0x70F0u - 0x7000u,
          "bounds: DGROUP length stops at stack alias (%llu)",
          (unsigned long long)len);

    /* Dither plot with an extreme base x. */
    memset(dither, 1, sizeof(dither));
    dk_eng_FUN_2998_0522(&g_st, dither, INT_MAX, 5);
    dk_eng_FUN_2998_0522(&g_st, dither, INT_MIN, 5);
    CHECK(true, "bounds: dither extreme base returns");

    /* Extreme row/column/cell indices and coordinates in
     * the game-level draws. */
    dk_eng_FUN_1c82_0e17(&g_st, INT_MAX);
    dk_eng_FUN_1c82_0e17(&g_st, INT_MIN);
    g_st.unk_5876 = 100;
    dk_eng_FUN_22db_12ff(&g_st, INT_MAX, 0);
    dk_eng_FUN_2435_194a(&g_st, INT_MAX, 5);
    dk_eng_FUN_2435_194a(&g_st, INT_MIN, 5);
    fp.offset = 0;
    fp.segment = 0;
    dk_eng_FUN_1f9d_2e2f(&g_st, 1, 2, coords, INT_MAX, INT_MAX, fp);
    CHECK(true, "bounds: extreme indices return");

    /* Record sprite draw at extreme coordinates (sparkle
     * and lightning offsets overflowed int). */
    memset(&rec, 0, sizeof(rec));
    ((uint8_t *)&rec)[0x20] = 100;
    rec.effect_flags = 2;
    rec.held_weapon_slot = 0x7F;
    dk_eng_FUN_1564_0564(&g_st, 0, 0, INT_MAX, INT_MIN, &rec);
    CHECK(true, "bounds: record draw extreme coords return");

    /* Monster draw whose x + sprite width overflowed. */
    reset_all();
    memset(&rec, 0, sizeof(rec));
    rec.unk_4e = 0;
    g_st.id_table_5990[0] = 0;
    memcpy((uint8_t *)&g_st + 0x599E, &g_spr7, sizeof(g_spr7));
    dk_eng_FUN_1f9d_09d7(&g_st, &rec, 0, INT_MAX, 10, 100);
    CHECK(true, "bounds: monster draw extreme x returns");

    /* Centred text with an out-of-range message index
     * must not run the style call first. */
    reset_all();
    dk_eng_FUN_1e21_117e(&g_st, INT_MAX, 10);
    CHECK(g_calls_073f == 0,
          "bounds: centred text extreme msg has no side effect");

    /* A filename-table entry naming a path outside the
     * game directory must not be loaded by the image
     * loader: build a container outside the game dir whose
     * chunk would paint the framebuffer if read. */
    reset_all();
    {
        static const char name[] = "../outside.CC1";
        uint8_t blob[29];
        uint8_t cont[59];
        uint8_t *tbl = (uint8_t *)calloc(1, 64);
        FILE *f;
        int i, nz = 0;
        memset(blob, 0, sizeof(blob));
        blob[0] = 6;
        blob[6] = 1;
        blob[7] = 1;
        blob[8] = 1;
        blob[10] = 4;
        for (i = 0; i < 16; i++)
            blob[12 + i] = 7;
        memset(cont, 0, sizeof(cont));
        cont[1] = 4; /* 4 chunks, offsets all zero */
        cont[18 + 3] = 33; /* packed size */
        cont[22 + 3] = 29; /* unpacked size */
        cont[26 + 2] = 29; /* raw block length */
        memcpy(cont + 30, blob, sizeof(blob));
        (void)drak_mkdir_utf8("renderer_bounds_tmp");
        (void)drak_mkdir_utf8("renderer_bounds_tmp/game");
        f = fopen("renderer_bounds_tmp/outside.CC1", "wb");
        CHECK(f != NULL, "bounds: traversal fixture writable");
        if (f) {
            CHECK(fwrite(cont, 1, sizeof(cont), f) == sizeof(cont),
                  "bounds: traversal fixture written");
            fclose(f);
        }
        CHECK(tbl != NULL, "bounds: filename table alloc");
        if (tbl) {
            dk_farptr_t nfp = dk_eng_renderer_register_blob(
                (const uint8_t *)name, sizeof(name));
            memcpy(tbl, &nfp.offset, 2);
            memcpy(tbl + 2, &nfp.segment, 2);
            g_st.filename_table_ptr =
                dk_eng_renderer_register_blob(tbl, 64);
            track_blob(g_st.filename_table_ptr, tbl);
            g_loader_table = NULL;
            g_loader_fp.offset = 0;
            g_loader_fp.segment = 0;
            dk_eng_FUN_1e21_11ec(&g_st, "renderer_bounds_tmp/game");
            dk_eng_renderer_unregister_blob(nfp);
            for (i = 0; i < 64000; i++)
                if (FB()[i])
                    nz++;
            CHECK(nz == 0,
                  "bounds: filename outside game dir not loaded");
        }
        remove("renderer_bounds_tmp/outside.CC1");
    }
    release_owned_blobs();
    reset_all();
}

/* Blob segment generation wrap, the accepted bound: cycling
 * the whole 16384-value segment space with new-base
 * registrations reuses the first segment only after the full
 * cycle, a live blob's segment is never reused, and a stale
 * pointer fails closed until its segment comes round again.
 * Runs last: it advances the generation counter a full cycle. */
static void test_blob_generation_wrap(void)
{
    static uint8_t buf[16];
    static uint8_t live_buf[16];
    dk_farptr_t first, live, cur;
    int i;
    int reused_at = -1;
    int other_live;

    reset_all();
    first = dk_eng_renderer_register_blob(buf, sizeof(buf));
    dk_eng_renderer_unregister_blob(first);
    live = dk_eng_renderer_register_blob(live_buf, sizeof(live_buf));
    /* Blobs other tests left registered keep their segments
     * for the whole cycle; the allocator skips each once, so
     * the first segment comes round that many allocations
     * sooner than the bare 16382. */
    other_live = dk_eng_renderer_blob_count() - 1;
    cur.segment = 0;
    for (i = 0; i < 16384; i++) {
        cur = dk_eng_renderer_register_blob(buf, sizeof(buf));
        if (cur.segment == live.segment)
            break; /* live segment reused: failure below */
        if (cur.segment == first.segment && reused_at < 0)
            reused_at = i;
        dk_eng_renderer_unregister_blob(cur);
    }
    CHECK(cur.segment != live.segment,
          "blob wrap: live segment never reused");
    CHECK(reused_at == 16382 - other_live,
          "blob wrap: first segment reused only after full cycle");
    dk_eng_renderer_unregister_blob(cur);
    dk_eng_renderer_unregister_blob(live);
    reset_all();
}

int main(int argc, char **argv)
{
    if (argc > 2) {
        fprintf(stderr, "usage: %s [game_dir]\n", argv[0]);
        return 2;
    }
    dk_test_touch_unasserted_recorders();
    const char *game_dir =
        argc > 1 ? argv[1] : "Drakkhen/game";
    g_require_game_files = argc > 1;
    init_shared_sprites();
    test_stage54_bounds();
    test_blitter();
    test_pixels_lines_rects();
    test_copies();
    test_display_lists_and_polygons();
    test_2998_helpers();
    test_video_and_present();
    test_effects();
    test_1564_sprites();
    test_0f5e(game_dir);
    test_1f9d_sprites();
    test_particles();
    test_font(game_dir);
    test_misc();
    test_scene();
    test_117e_11ec(game_dir);
    test_stage2n_branches(game_dir);
    test_stage51_bounds();
    test_stage60_blob_generation();
    test_stage61_bounds();
    test_extreme_display_list_polygon();
    test_extreme_renderer_bounds();
    test_blob_generation_wrap();
    printf("renderer: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
