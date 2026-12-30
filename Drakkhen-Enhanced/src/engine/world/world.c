/* world.c -- world subsystem: zones, movement, travel, view computation.
 *
 * Port of the 62 world functions of the Drakkhen engine (segments
 * 1564, 1e21, 1f9d, 22db, 29f7, 2d3d), per logs/engine_subsystems.csv.
 * See world.h for the function list and NOTES.md for the checklist,
 * the scene-decoder table verdict, divergences and open items.
 *
 * Reading guide: each function carries its original segment:offset
 * and, where Ghidra renamed it, its FUN_ name.  DGROUP fields are
 * accessed through dk_engine_state_t; the few reads that span
 * unnamed/overlapping regions use dk_eng_dgroup_ptr() with a
 * comment and a NOTES.md entry (the coordinator owns the renames).
 *
 * RNG: the engine never seeds (RNG_SEEDING.md).  random(n) is the
 * LCG rand() % n with an n<1 guard that consumes NO random number;
 * the LFSR is only used by scripts, never here.  Use dk_lcg_rand()
 * from drakkhen/rng.h, never libc rand().
 */

#include "world.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "drakkhen/bpe.h"
#include "drakkhen/engine_run.h" /* quit flag / frame cap (0c21 waits) */
#include "drakkhen/platform.h"
#include "drakkhen/qol_settings.h"
#include "drakkhen/rng.h"
#include "drakkhen/text.h"

/* Water/moat probe (screens.c): sets flags bit 0x10 when the
 * centred view is over hazardous water. */
void dk_eng_FUN_11dc_1825(dk_engine_state_t *st);

/* ------------------------------------------------------------------ */
/* Static helpers.                                                     */
/* ------------------------------------------------------------------ */

/* Unaligned little-endian u16/i16 access for packed regions. */
static uint16_t rd_u16(const uint8_t *p)
{
    uint16_t v;
    memcpy(&v, p, 2);
    return v;
}

static int16_t rd_i16(const uint8_t *p)
{
    int16_t v;
    memcpy(&v, p, 2);
    return v;
}

static void wr_u16(uint8_t *p, uint16_t v)
{
    memcpy(p, &v, 2);
}

static void wr_i16(uint8_t *p, int16_t v)
{
    memcpy(p, &v, 2);
}

/* The 1e21:0c21 code-entry waits block on input state only
 * dk_input_pump updates; a quit request (window close) or a
 * reached frame cap produces no key, so those waits test the
 * same flags as every other engine loop instead of spinning
 * with the Close ignored. */
static bool world_modal_exit_requested(void)
{
    return dk_engine_quit_requested() ||
           dk_engine_frame_cap_reached();
}

/* random(n) -- FUN_2429_000f: LCG rand() % n; n < 1 returns 0
 * WITHOUT consuming a random number. */
static int eng_random(int n)
{
    if (n < 1)
        return 0;
    return (int)dk_lcg_rand() % n;
}

/* --- character-record byte fields without named struct members ---
 * (records.h keeps them as unk_* arrays; the accessors below name
 * the offsets these functions use.  Proposed renames are in
 * NOTES.md.) */

static int16_t rec_i16_20(const dk_char_record_t *rec)
{
    return rd_i16(&rec->unk_1c[4]); /* +0x20: i16 countdown/timer */
}

static uint8_t rec_half_w(const dk_char_record_t *rec)
{
    return rec->unk_32[2]; /* +0x34: sprite half-width */
}

static uint8_t rec_half_h(const dk_char_record_t *rec)
{
    return rec->unk_32[3]; /* +0x35: sprite half-height */
}

static uint8_t rec_anim_prev(const dk_char_record_t *rec)
{
    return rec->unk_3c[0]; /* +0x3C: previous animation frame */
}

static void set_rec_anim_prev(dk_char_record_t *rec, uint8_t v)
{
    rec->unk_3c[0] = v;
}

static uint8_t rec_anim_cur(const dk_char_record_t *rec)
{
    return rec->unk_3c[1]; /* +0x3D: current animation frame */
}

static uint8_t rec_frame_idx(const dk_char_record_t *rec)
{
    return rec->unk_3e; /* +0x3E: frame-list index */
}

static void set_rec_frame_idx(dk_char_record_t *rec, uint8_t v)
{
    rec->unk_3e = v;
}

static uint8_t rec_anim_state(const dk_char_record_t *rec)
{
    return rec->unk_3f[0]; /* +0x3F: animation state */
}

static void set_rec_anim_state(dk_char_record_t *rec, uint8_t v)
{
    rec->unk_3f[0] = v;
}

static uint8_t rec_anim_count(const dk_char_record_t *rec)
{
    return rec->unk_3f[1]; /* +0x40: animation counter */
}

static void set_rec_anim_count(dk_char_record_t *rec, uint8_t v)
{
    rec->unk_3f[1] = v;
}

static uint8_t rec_anim_flags(const dk_char_record_t *rec)
{
    return rec->unk_3f[2]; /* +0x41: animation flags */
}

static uint8_t rec_sprite_id(const dk_char_record_t *rec)
{
    return rec->unk_4e; /* +0x4E: sprite id (0x57FA table, 000b) */
}

static void set_rec_b5f(dk_char_record_t *rec, uint8_t v)
{
    rec->unk_5d[2] = v; /* +0x5F */
}

static int16_t rec_room(const dk_char_record_t *rec)
{
    return rd_i16(&rec->unk_194[0]); /* +0x194: zone/room index */
}

static void set_rec_room(dk_char_record_t *rec, int16_t v)
{
    wr_i16(&rec->unk_194[0], v);
}

static uint8_t rec_behaviour(const dk_char_record_t *rec)
{
    return rec->unk_194[2]; /* +0x196: behaviour code 0..16 */
}

static uint8_t rec_b197(const dk_char_record_t *rec)
{
    return rec->unk_194[3]; /* +0x197 */
}

static uint8_t rec_b199(const dk_char_record_t *rec)
{
    return rec->unk_194[5]; /* +0x199 */
}

/* --- save-globals words that span the struct's u8 fields ---
 * (dk_save_globals_t splits them; the original accesses them as
 * words.  Proposed renames/splits are in NOTES.md.) */

/* The flags word at DS:0x030A (unk_30a + unk_30b[0]).
 * Bits: 0x0001 centred-point flag (set by 0448), 0x0004 sprite
 * override (tested by 0531/039e path), 0x0010 set by 1055:0d1e,
 * 0x0040 centred flag-7 point (set by 0448), 0x0800 blocks
 * backward movement (tested by 0104), 0x1000 tested by
 * scene_draw_and_present. */
static uint16_t flags_word(const dk_engine_state_t *st)
{
    return rd_u16(&st->save_globals.unk_30a);
}

static void set_flags_word(dk_engine_state_t *st, uint16_t v)
{
    wr_u16(&st->save_globals.unk_30a, v);
}

/* The point count at DS:0x0318 (unk_30b[0xD..0xE]). */
static uint16_t point_count(const dk_engine_state_t *st)
{
    return rd_u16(&st->save_globals.unk_30b[0x0D]);
}

static void set_point_count(dk_engine_state_t *st, uint16_t v)
{
    wr_u16(&st->save_globals.unk_30b[0x0D], v);
}

/* The clipped count at DS:0x031A (unk_30b[0xF..0x10]). */
static uint16_t clipped_count(const dk_engine_state_t *st)
{
    return rd_u16(&st->save_globals.unk_30b[0x0F]);
}

static void set_clipped_count(dk_engine_state_t *st, uint16_t v)
{
    wr_u16(&st->save_globals.unk_30b[0x0F], v);
}

/* The view code at DS:0x02EA (unk_e4[6]) and the previous view
 * code at DS:0x02DD (flag_dd). */
static uint8_t view_code(const dk_engine_state_t *st)
{
    return st->save_globals.unk_e4[6];
}

static void set_view_code(dk_engine_state_t *st, uint8_t v)
{
    st->save_globals.unk_e4[6] = v;
}

/* The move direction at DS:0x02DC (unk_00): 1 forward, 0xFF
 * backward, 0 stopped. */
static int8_t move_dir(const dk_engine_state_t *st)
{
    return (int8_t)st->save_globals.unk_00;
}

static void set_move_dir(dk_engine_state_t *st, uint8_t v)
{
    st->save_globals.unk_00 = v;
}

/* The turn step at DS:0x02DE (unk_02[0]) and the movement shift
 * at DS:0x02DF (unk_02[1]). */
static uint8_t turn_step(const dk_engine_state_t *st)
{
    return st->save_globals.unk_02[0];
}

static uint8_t move_shift(const dk_engine_state_t *st)
{
    return st->save_globals.unk_02[1];
}

/* The sine table (DS:0x0094, FIRST table -- the 29f7 code reads
 * CS:0x5E64, which is DGROUP 0x0094).  The index is a byte and
 * wraps mod 256; entry 256 is never read by this subsystem. */
static int16_t sin_lookup(const dk_engine_state_t *st, uint8_t idx)
{
    return (int16_t)st->sin_table[idx];
}

/* The perspective table at DS:0x496C (inside unk_496c): 600 u16
 * entries, table[i] = 65536 / (i + 30), filled at runtime by
 * FUN_1055_0ee5 (main).  The table is BSS (past the 0x4960
 * initial-data image), so a fresh state reads 0 until main
 * fills it. */
static uint16_t persp_table(const dk_engine_state_t *st, int idx)
{
    /* 600 entries; a corrupt clipped point's y would read past
     * the table.  Scale 0 projects to the centre. */
    if (idx < 0 || idx >= 600)
        return 0;
    return rd_u16(&st->unk_496c[idx * 2]);
}

/* The direction tables at DS:0x0D21 (x) and DS:0x0D29 (y), inside
 * unk_0cfd: 8 int8 entries each, indexed by direction 0..7.
 *   x: -2 -4 -3 -1 1 3 4 2
 *   y: 0 -1 -2 -3 -3 -2 -1 0 */
static int8_t dir_table_x(const dk_engine_state_t *st, int dir)
{
    return (int8_t)st->unk_0cfd[0x24 + dir];
}

static int8_t dir_table_y(const dk_engine_state_t *st, int dir)
{
    return (int8_t)st->unk_0cfd[0x2C + dir];
}

/* The four u16 bit patterns at DS:0x03C6..0x03CC, inside
 * unk_032c (0x032C).  The 082c disassembly reads them in the
 * order CS:0x6196, CS:0x619A, CS:0x6198, CS:0x619C -- i.e. DGROUP
 * 0x03C6, 0x03CA, 0x03C8, 0x03CC.  The two pairs are interleaved,
 * NOT consecutive: the first loop's (high-bit, 4/5) pair is
 * (0x03C6, 0x03CA) and the second loop's is (0x03C8, 0x03CC).
 * (An earlier version read unk_3640[0x586], i.e. DGROUP 0x3CC6
 * -- the wrong base entirely; the test caught it.) */
static uint16_t bit_pattern(const dk_engine_state_t *st, int idx)
{
    /* Offsets within unk_032c (0x032C): 0x03C6, 0x03CA, 0x03C8,
     * 0x03CC. */
    static const uint16_t off[4] = { 0x9A, 0x9E, 0x9C, 0xA0 };

    return rd_u16(&st->unk_032c[off[idx]]);
}

/* The per-sprite-id timer table at DS:0x57FA (int16 entries,
 * indexed by rec+0x4E).  Indices 0..3 are monster_anim_counter;
 * larger indices spill into the u16 fields at 0x5802..0x5812,
 * so it is read through dk_eng_dgroup_ptr(). */
static int16_t sprite_timer(const dk_engine_state_t *st, int idx)
{
    const uint8_t *p = dk_eng_dgroup_ptr_c(st, (uint16_t)(0x57FA + idx * 2));
    return rd_i16(p);
}

static void set_sprite_timer(dk_engine_state_t *st, int idx, int16_t v)
{
    uint8_t *p = dk_eng_dgroup_ptr(st, (uint16_t)(0x57FA + idx * 2));
    wr_i16(p, v);
}

/* ------------------------------------------------------------------ */
/* The view block (0x818 bytes) and the shape data.                    */
/* ------------------------------------------------------------------ */

/* The view block, laid out exactly as FUN_1055_0979 carves the
 * farmalloc'd block: structs at +0x1F4, buffer A at +0x514,
 * buffer B at +0x614, flag bytes at +0x714, line output at +0x750.
 * The first 0x1F4 bytes belong to the renderer (087c's line data)
 * and are not touched here.  Static storage: the block is live
 * for the whole run, exactly as in the original (allocated once
 * at startup, freed once at exit). */
typedef struct {
    uint8_t head[0x1F4];          /* renderer line data */
    dk_view_struct_t structs[4];  /* +0x1F4 */
    int16_t buf_a[128];           /* +0x514 */
    int16_t buf_b[128];           /* +0x614 */
    uint8_t flags[0x3C];          /* +0x714 */
    uint8_t out[0xC8];            /* +0x750 */
} dk_view_block_t;

DK_STATIC_ASSERT(sizeof(dk_view_block_t) == 0x818, "view block size");
DK_STATIC_ASSERT(offsetof(dk_view_block_t, structs) == 0x1F4,
                 "view block structs offset");
DK_STATIC_ASSERT(offsetof(dk_view_block_t, buf_a) == 0x514,
                 "view block buf_a offset");
DK_STATIC_ASSERT(offsetof(dk_view_block_t, buf_b) == 0x614,
                 "view block buf_b offset");
DK_STATIC_ASSERT(offsetof(dk_view_block_t, flags) == 0x714,
                 "view block flags offset");
DK_STATIC_ASSERT(offsetof(dk_view_block_t, out) == 0x750,
                 "view block out offset");

static dk_view_block_t g_view_block;

dk_view_buffers_t dk_eng_view_buffers(void)
{
    dk_view_buffers_t b;
    b.buf_a = g_view_block.buf_a;
    b.buf_b = g_view_block.buf_b;
    b.flags = g_view_block.flags;
    b.structs = g_view_block.structs;
    b.out = g_view_block.out;
    return b;
}

/* The shape data installed by dk_eng_set_shape_data (flat pointers
 * into a loaded file; NULL when nothing is loaded).  The base is
 * mutable: 05d5 increments bytes in place. */
static uint8_t *g_shape_base;
static const uint8_t *g_shape_offsets;
static size_t g_shape_base_len;
static size_t g_shape_offsets_count;

void dk_eng_set_shape_data_ex(uint8_t *base, size_t base_len,
                              const uint8_t *offsets,
                              size_t offsets_count)
{
    g_shape_base = base;
    g_shape_offsets = offsets;
    g_shape_base_len = base ? base_len : 0;
    g_shape_offsets_count = offsets ? offsets_count : 0;
}
/* The legacy dk_eng_set_shape_data(base, offsets)
 * wrapper assumed a fake 64 KiB base / 32768 offsets; it is
 * gone -- every caller supplies the real lengths via _ex
 * (NULL, 0, NULL, 0 clears). */

/* The 32-byte view pattern table (29f7:0024, code-segment data). */
uint8_t dk_eng_view_pattern[32];

/* ------------------------------------------------------------------ */
/* File loading (FUN_2951_000a: file load + BPE decode).               */
/* ------------------------------------------------------------------ */

/* Join game_dir + '/' + name into out.  '/' works on Windows too.
 * (Mirrors sound_game.c's join_game_path.) */
static bool join_game_path(char *out, size_t out_len, const char *game_dir,
                           const char *name)
{
    size_t dir_len, name_len, slash;
    if (!game_dir || !name)
        return false;
    /* The name can come from the live filename table, so it
     * must be a plain basename (see helpers.c); backslash and
     * colon are separator/drive syntax only on Windows, and a
     * trailing backslash in game_dir is part of the directory
     * name on POSIX, not a separator. */
    if (!name[0] || strcmp(name, ".") == 0 ||
        strcmp(name, "..") == 0 || strchr(name, '/') != NULL)
        return false;
#ifdef _WIN32
    if (strchr(name, '\\') != NULL || strchr(name, ':') != NULL)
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

/* Read a game file (dk_filenames[] holds lowercase names but
 * the shipped files are uppercase 8.3; drak_read_file resolves
 * the basename case-insensitively -- files.c).  Returns a
 * malloc'd buffer (free with free()) or NULL. */
static uint8_t *load_game_file(const char *game_dir, const char *name,
                               size_t *out_len)
{
    char path[DRAK_PATH_MAX];

    if (!game_dir || !name)
        return NULL;
    if (!join_game_path(path, sizeof(path), game_dir, name))
        return NULL;
    return drak_read_file(path, out_len);
}

/* Load a game file by dk_filenames[] index and BPE-decode its
 * chunk `chunk` (FUN_2951_000a's job: load file, decode chunk).
 * Returns a malloc'd decoded buffer (free with free()) or NULL. */
static uint8_t *load_file_chunk(const char *game_dir, int file_index,
                                int chunk, size_t *out_len)
{
    const char *name;
    uint8_t *file;
    size_t file_len = 0;
    uint8_t *decoded;

    if (file_index < 0 || file_index >= (int)DK_FILENAME_COUNT)
        return NULL;
    name = dk_filenames[file_index];
    file = load_game_file(game_dir, name, &file_len);
    if (!file)
        return NULL;
    decoded = bpe_container_decode_chunk(file, file_len, chunk, out_len,
                                         NULL);
    free(file);
    return decoded;
}

/* ------------------------------------------------------------------ */
/* Segment 2d3d: the packed scene-data decoder (FUN_2d3d_01bc).        */
/*                                                                     */
/* Tables verified byte-identical to the creator's 15e5:01b8 decoder   */
/* (see NOTES.md): frame masks 2d3d:0178, row masks 2d3d:0196, and     */
/* the 15 decimation patterns at the 2d3d:015A jump targets           */
/* (0x03E2..0x04E6), decoded from the disassembly.  The code below    */
/* mirrors port/src/creator/scene.c (dk_creator_scene_decode),       */
/* including the RLE encoder's literal-scan off-by-one.               */
/* ------------------------------------------------------------------ */

/* Frame masks (2d3d:0178). */
static const uint16_t dk_scene_frame_masks[16] = {
    0x0200, 0x0202, 0x0842, 0x2222, 0x4892, 0x9254, 0xCC54, 0xAAAA,
    0xAADA, 0xD6DA, 0x6EEE, 0xEEEE, 0xFEEE, 0xFEFE, 0xFEFF, 0x0001
};

/* Kept column offsets within each 16-pixel block, per frame
 * (decoded from the 2d3d:015A jump targets).  Frame f keeps f+1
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
static void scene_decode_row(const uint8_t **src, const uint8_t *end,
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
static void scene_skip_row(const uint8_t **src, const uint8_t *end)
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
 * write offset.  Direct translation of the encoder, including its
 * literal-scan off-by-one (see the header comment in
 * port/src/creator/scene.c). */
static size_t scene_encode_row(uint8_t *out, size_t out_len, size_t off,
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
            /* Count encoding: low byte = lit/4, high = lit%4. */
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

/* 2d3d:01bc -- the packed scene-data decoder.
 * Ghidra: uint FUN_2d3d_01bc(int item, int frame, blob farptr,
 * out farptr).  The port takes flat pointers plus lengths (the
 * original trusted its inputs; the port bounds-checks and returns
 * 0 on a bad input instead of running off the buffer -- see
 * NOTES.md).  Returns the number of bytes written at `out` (the
 * original's DX:AX next-out far pointer, as a byte count from
 * `out`); the caller 040b advances its decode pointer by it.
 * Frame 15 is never used by the engine (its jump table entry,
 * 0x0200, points mid-instruction) or by the creator; the port
 * rejects frames > 14 (the creator's port would read past its
 * decimation table if frame 15 were ever passed). */
unsigned int dk_eng_FUN_2d3d_01bc(int item, int frame, const uint8_t *blob,
                                  size_t blob_len, uint8_t *out,
                                  size_t out_len)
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
    /* Cast before +1 (item == INT_MAX overflowed int)
     * and compare the entry in 64 bits (entry near 2^32 wrapped
     * entry - 2 + 4 back inside the blob and the header read
     * segfaulted; the creator decoder already had both). */
    if (item < 0 || ((size_t)item + 1) * 4 > blob_len)
        return 0;
    entry = (uint32_t)blob[item * 4] |
            ((uint32_t)blob[item * 4 + 1] << 8) |
            ((uint32_t)blob[item * 4 + 2] << 16) |
            ((uint32_t)blob[item * 4 + 3] << 24);
    if (entry < 2 || (uint64_t)entry - 2 + 4 > (uint64_t)blob_len)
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
            scene_decode_row(&src, end, row, wblocks * 16);
            memset(decimated, 0, sizeof(decimated));
            for (b = 0; b < wblocks; b++) {
                for (k = 0; k < (size_t)(frame + 1); k++) {
                    decimated[kept++] =
                        row[b * 16 + dk_scene_keep[frame][k]];
                }
            }
            /* The rep stos: 16 zero bytes after the kept pixels
             * (decimated[] is already zero-filled). */
            w = scene_encode_row(out, out_len, w, decimated, partial_px);
            rows_drawn++;
        } else {
            /* Inactive row: skip it in the source. */
            scene_skip_row(&src, end);
        }
    }

    out[7] = (uint8_t)rows_drawn;
    /* Fix (2026-11-28): the original returns the next out
     * position as a far pointer in DX:AX (2d3d:01bc's caller 040b
     * advances its decode pointer by it). The port used to return
     * w & 0xF (the low nibble of the write offset) — the Ghidra
     * reading — which is only correct when fewer than 16 bytes were
     * written. Return the full byte count w (0 on bad input). */
    return (unsigned)w;
}

/* ------------------------------------------------------------------ */
/* Segment 29f7: view computation.                                     */
/*                                                                     */
/* The 29f7 code addresses its state CS-relative (CS:0x60xx), which   */
/* aliases DGROUP 0x02xx (CS_off - 0x5DD0 = DGROUP_off): heading      */
/* CS:0x60B3 = DS:0x02E3, cos CS:0x60BC = DS:0x02EC, -sin CS:0x60BE   */
/* = DS:0x02EE, X CS:0x60C0 = DS:0x02F0, Y CS:0x60C2 = DS:0x02F2,     */
/* view code CS:0x60BA = DS:0x02EA, move dir CS:0x60AC = DS:0x02DC,   */
/* turn step CS:0x60AE = DS:0x02DE, shift CS:0x60AF = DS:0x02DF,      */
/* prev view code CS:0x60AD = DS:0x02DD, flags CS:0x60DA = DS:0x030A, */
/* point count CS:0x60E8 = DS:0x0318, clipped count CS:0x60EA =      */
/* DS:0x031A, centre-x CS:0x60AA = DS:0x02DA, dir bits CS:0x9BA0 =    */
/* DS:0x3DD0.  The sine lookup CS:0x5E64 is the FIRST sine table     */
/* (DS:0x0094).  All verified from the disassembly; see NOTES.md.     */
/* ------------------------------------------------------------------ */

/* 29f7:0046 -- view_code_compute.
 * code = (uint8_t)(heading+0x10)>>5; if (X&0x100) |=8; if (Y&0x100)
 * |=0x10; |= (uint8_t)(heading-0x20)&0xC0.  If the code changed vs
 * the previous code (DS:0x02DD), store it and call FUN_1055_0633. */
void dk_eng_view_code_compute(dk_engine_state_t *st)
{
    uint8_t heading = st->save_globals.heading;
    uint8_t code = (uint8_t)((uint8_t)(heading + 0x10) >> 5);
    if ((st->save_globals.x & 0x100) != 0)
        code = (uint8_t)(code | 0x08);
    if ((st->save_globals.y & 0x100) != 0)
        code = (uint8_t)(code | 0x10);
    code = (uint8_t)(code | ((uint8_t)(heading - 0x20) & 0xC0));
    set_view_code(st, code);
    if (st->save_globals.flag_dd != code) {
        st->save_globals.flag_dd = code;
        dk_eng_FUN_1055_0633(st);
    }
}

/* 29f7:016c -- movement_handler.
 * If the move direction (DS:0x02DC) is 0, does not move.  Else
 * steps by (cos,-sin) >> shift (DS:0x02DF): forward (dir > 0,
 * signed) adds -sin>>shift to Y and subtracts cos>>shift from X;
 * backward (dir < 0, i.e. 0xFF) negates both deltas first.  The
 * shifts are arithmetic (SAR).  Then calls view_code_compute. */
void dk_eng_movement_handler(dk_engine_state_t *st)
{
    int8_t dir = move_dir(st);
    qol_movement_state_t qol_move = qol_movement_state_current();
    if (dir != 0 || qol_move.strafe != 0) {
        /* The 8086 SAR uses CL mod 32; mask the shift byte the
         * same way so a hostile save value cannot make the C
         * shift undefined.  The shift is 0x0B in practice. */
        unsigned shift = (unsigned)move_shift(st) & 31u;
        int16_t dx = (int16_t)(st->save_globals.neg_sin_heading >> shift);
        int16_t dy = (int16_t)(st->save_globals.cos_heading >> shift);
        {
            int forward_x = -dy;
            int forward_y = dx;
            int step_x = 0;
            int step_y = 0;
            if (dir > 0) {
                step_x += forward_x;
                step_y += forward_y;
            } else if (dir < 0) {
                step_x -= forward_x;
                step_y -= forward_y;
            }
            if (qol_move.strafe != 0) {
                /* Right of forward (north -> east): (-Fy, Fx). */
                step_x += qol_move.strafe * -forward_y;
                step_y += qol_move.strafe * forward_x;
            }
            if (qol_move.run_active && dir != 0) {
                step_x += step_x / 2;
                step_y += step_y / 2;
            }
            st->save_globals.y =
                (int16_t)(st->save_globals.y + step_y);
            st->save_globals.x =
                (int16_t)(st->save_globals.x + step_x);
        }
    }
    dk_eng_view_code_compute(st);
}

/* Refresh cos/-sin from the sine table for the current heading.
 * Shared by turning_handler and 0104: cos = sin[heading],
 * -sin = sin[(heading+64)&0xFF]. */
static void refresh_cos_sin(dk_engine_state_t *st)
{
    uint8_t heading = st->save_globals.heading;
    st->save_globals.cos_heading = sin_lookup(st, heading);
    st->save_globals.neg_sin_heading =
        sin_lookup(st, (uint8_t)(heading + 0x40));
}

/* 29f7:01a0 -- turning_handler.
 * Refreshes cos/-sin for the current heading, then calls
 * view_code_compute. */
void dk_eng_turning_handler(dk_engine_state_t *st)
{
    refresh_cos_sin(st);
    dk_eng_view_code_compute(st);
}

/* 29f7:0104 -- per-tick input handler.
 * Reads pointer_state.dir_bits: bit 0 (up) sets move dir 1, bit 1
 * (down) sets move dir 0xFF unless flags bit 0x800 is set (which
 * blocks backward movement); bit 2 (left) turns by -turn_step,
 * bit 3 (right) by +turn_step.  Turning updates the heading byte
 * (wrapping), refreshes cos/-sin, then calls movement_handler
 * (which moves and recomputes the view code). */
void dk_eng_FUN_29f7_0104(dk_engine_state_t *st)
{
    uint8_t dir_bits = st->pointer_state.dir_bits;
    uint8_t move = 0;
    int turn = 0;

    if ((dir_bits & DK_DIR_UP) != 0)
        move = 1;
    if ((dir_bits & DK_DIR_DOWN) != 0) {
        if ((flags_word(st) & 0x0800) == 0)
            move = 0xFF;
    }
    set_move_dir(st, move);
    {
        int step = qol_settings_current()->movement.turn_speed;
        if (step <= 0) step = (int)turn_step(st);
        /* Precision (Shift): half-step turning for fine aim. */
        {
            qol_movement_state_t move_state =
                qol_movement_state_current();
            step = qol_movement_turn_step(&move_state, step);
        }
        /* Alt+Left/Right is strafe when enabled, not turning. */
        if (qol_movement_state_current().strafe == 0) {
            if ((dir_bits & DK_DIR_LEFT) != 0)
                turn = -step;
            if ((dir_bits & DK_DIR_RIGHT) != 0)
                turn = step;
        }
    }
    if (turn != 0) {
        /* The original adds the (byte) turn to the heading with
         * 8-bit wraparound, then reloads the heading as a
         * zero-extended byte for the table lookups. */
        st->save_globals.heading =
            (uint8_t)(st->save_globals.heading + (uint8_t)turn);
        refresh_cos_sin(st);
    }
    /* Enhanced arrow travel: three movement steps per
     * tick (forward/back/strafe; turning unchanged), so
     * holding an arrow crosses the world at a modern pace.
     * The steps are taken one at a time with the scene
     * projection (present=0, no retrace wait) between
     * them, NOT as one triple step: the centred-point
     * blocker flag (0448, during the scene draw) is only
     * set within a narrow position window, and a single
     * 24-unit step jumps clean over it -- the party walked
     * through the blocked road east of the start.  If the
     * flag sets mid-tick, stop stepping; the top loop's
     * dispatch then runs the 09bc push-back as usual.
     * Scripted walks (09bc) call the handler directly and
     * stay 1x. */
    if (move == 0 && qol_movement_state_current().strafe == 0) {
        dk_eng_movement_handler(st);
    } else {
        /* Precision (Shift, unless run is enabled): one
         * original step per tick instead of three, so a tap
         * nudges 8 units instead of 24 and holding Shift
         * creeps at the original pace for doorways, talking
         * range and blocker edges. */
        qol_movement_state_t move_state =
            qol_movement_state_current();
        int substeps = qol_movement_travel_substeps(&move_state);
        int sub;
        for (sub = 0; sub < substeps; sub++) {
            dk_eng_movement_handler(st);
            if (sub == substeps - 1 ||
                (flags_word(st) & 0x0001u) != 0)
                break;
            (void)dk_eng_scene_draw_and_present(st, 0);
            /* Bridge/moat precision: probe water after every
             * 8-unit substep, not only every 16 frames.  At
             * 3x travel the old cadence let the party run up
             * to 384 units into a moat before deploying;
             * stopping here bounds overshoot to one substep
             * and deploys at the edge.  Centred bridge
             * travel never sets the bit. */
            if ((flags_word(st) & 0x0010u) == 0)
                dk_eng_FUN_11dc_1825(st);
            if ((flags_word(st) & 0x0011u) != 0)
                break;
        }
    }
}

/* 29f7:01f0 -- rotate `count` points from src to dst.
 * Per point: x_s = -((x<<2) - param_3), y_s = (y<<2) - param_4
 * (16-bit wraparound at each step); rot_x = (x_s*(-sin) -
 * y_s*cos) >> 14; rot_y = (x_s*cos + y_s*(-sin)) >> 14.  The
 * >>14 is the original's shl/rcl extraction: (value>>14)&0xFFFF
 * as a 16-bit result.  Appends a copy of the first rotated point
 * after the last (the epilogue's movsw pair, which copies within
 * the shared heap segment).  The original patches self-modifying
 * immediates with param_3/param_4/cos/-sin; the port uses locals.
 * count comes from DS:0x0318 (point_count). */
void dk_eng_FUN_29f7_01f0(dk_engine_state_t *st, const int16_t *src,
                          int16_t *dst, int param_3, int param_4)
{
    int count = point_count(st);
    /* Port guard: src view points[32] / dst buf_a hold 32 points;
     * corrupt save globals can set a larger count (original read
     * flat DOS memory).  Legit counts never exceed 32. */
    if (count > 32) count = 32;
    int16_t negsin = st->save_globals.neg_sin_heading;
    int16_t cosv = st->save_globals.cos_heading;
    int i;

    for (i = 0; i < count; i++) {
        /* * 4, not << 2: same 16-bit-truncated result, but
         * left-shifting a negative point is UB in C. */
        int16_t x_s = (int16_t)-(int16_t)((int16_t)(src[i * 2] * 4) -
                                          (int16_t)param_3);
        int16_t y_s = (int16_t)((int16_t)(src[i * 2 + 1] * 4) -
                                (int16_t)param_4);
        int32_t vx = (int32_t)x_s * (int32_t)negsin -
                     (int32_t)y_s * (int32_t)cosv;
        int32_t vy = (int32_t)x_s * (int32_t)cosv +
                     (int32_t)y_s * (int32_t)negsin;
        dst[i * 2] = (int16_t)(((uint32_t)vx >> 14) & 0xFFFFu);
        dst[i * 2 + 1] = (int16_t)(((uint32_t)vy >> 14) & 0xFFFFu);
    }
    if (count > 0) {
        dst[count * 2] = dst[0];
        dst[count * 2 + 1] = dst[1];
    }
}

/* 29f7:02a4 -- load a packed point list into a view struct.
 * src layout: [0] = header length, [1] = point count (byte),
 * data at +6+[0]: array1 (count flag bytes) then array2 (2*count
 * point bytes).  If view-code bit 0x40 is set, both arrays start
 * 3*count bytes later.  If view-code bit 0x80 is set, the flags
 * and points are copied FORWARD (bytes widened to int16 words);
 * else they are copied in REVERSE order.  The point count is
 * stored at DS:0x0318. */
void dk_eng_FUN_29f7_02a4(dk_engine_state_t *st, const uint8_t *src,
                          dk_view_struct_t *dst)
{
    const uint8_t *arr1;
    const uint8_t *arr2;
    int count;
    int i;

    count = src[1];
    /*  (G2): dst holds 32 points/flags, but count is a
     * byte from the shape data (0..255); a corrupt EXTE_VGA
     * file can carry a larger count and write past the 200-byte
     * view struct. Same 32-cap as the F3 siblings (01f0 etc.);
     * shipped shapes max exactly 32. Capping here also bounds
     * the arr1/arr2 pointer arithmetic below. */
    if (count > 32) count = 32;
    set_point_count(st, (uint16_t)count);
    arr1 = src + 6 + src[0];
    arr2 = arr1 + count;
    if ((view_code(st) & 0x40) != 0) {
        arr1 += 3 * count;
        arr2 += 3 * count;
    }
    if ((view_code(st) & 0x80) != 0) {
        for (i = 0; i < count; i++)
            dst->flags[i] = arr1[i];
        for (i = 0; i < count; i++) {
            dst->points[i][0] = (int16_t)arr2[i * 2];
            dst->points[i][1] = (int16_t)arr2[i * 2 + 1];
        }
    } else {
        for (i = 0; i < count; i++)
            dst->flags[i] = arr1[count - 1 - i];
        for (i = 0; i < count; i++) {
            dst->points[i][0] = (int16_t)arr2[(count - 1 - i) * 2];
            dst->points[i][1] = (int16_t)arr2[(count - 1 - i) * 2 + 1];
        }
    }
}

/* 29f7:032e -- frustum clip.
 * Copies points from buffer A to buffer B, keeping those with
 * 0 < y < 0x258 and |x| <= 0x100, and copies the matching flag
 * bytes (from view->flags) to the flag buffer.  Sets the clipped
 * count (DS:0x031A).  The point count comes from DS:0x0318. */
void dk_eng_FUN_29f7_032e(dk_engine_state_t *st, dk_view_struct_t *view)
{
    dk_view_buffers_t b = dk_eng_view_buffers();
    int count = point_count(st);
    /*  (mirrors 01f0): corrupt save globals can set a
     * larger count; legit counts never exceed 32. */
    if (count > 32) count = 32;
    int kept = 0;
    int i;

    for (i = 0; i < count; i++) {
        int16_t x = b.buf_a[i * 2];
        int16_t y = b.buf_a[i * 2 + 1];
        int16_t ax = (int16_t)(x < 0 ? -x : x);
        if (y > 0 && y < 0x258 && ax <= 0x100) {
            b.buf_b[kept * 2] = x;
            b.buf_b[kept * 2 + 1] = y;
            b.flags[kept] = view->flags[i];
            kept++;
        }
    }
    set_clipped_count(st, (uint16_t)kept);
}

/* 29f7:03f5 -- perspective projection.
 * Projects the clipped points (buffer B) into buffer A:
 *   scale = persp_table[y]  (y = the point's depth, 0..0x257)
 *   out.x = (int16)((x * scale) >> 8) + centre_x (DS:0x02DA)
 *   out.y = ((uint16)(scale * 10) >> 8) + 0x43
 * Sets point_count = clipped_count.  The original also appends a
 * copy of the first projected point after the last (the
 * closing-point movsw pair; restored in the verification
 * fix after wrongly deleted it as dead code -- the
 * engine_world tests check buf_a[count*2] == buf_a[0]).
 * (The original is a do-while/LOOP over the clipped count; with
 * count 0 it would run 65536 times.  The only caller, 0448,
 * guards count!= 0; the port uses a counted loop -- see
 * NOTES.md.) */
void dk_eng_FUN_29f7_03f5(dk_engine_state_t *st)
{
    dk_view_buffers_t b = dk_eng_view_buffers();
    int count = clipped_count(st);
    /*  (mirrors 01f0): corrupt save globals can set a
     * larger count; legit counts never exceed 32. */
    if (count > 32) count = 32;
    /* The centre-x addend: the u16 at DS:0x02DA, inside
     * unk_0296 (offset 0x44).  Value 0x00C0 (192). */
    int16_t centre_x = (int16_t)rd_u16(&st->unk_0296[0x44]);
    int i;

    set_point_count(st, (uint16_t)count);
    for (i = 0; i < count; i++) {
        int16_t x = b.buf_b[i * 2];
        int16_t y = b.buf_b[i * 2 + 1];
        int16_t scale = (int16_t)persp_table(st, y);
        int16_t out_x = (int16_t)((((int32_t)x * (int32_t)scale) >> 8) +
                                  (int32_t)centre_x);
        uint16_t scaled10 = (uint16_t)((uint16_t)scale * 10u);
        int16_t out_y = (int16_t)((scaled10 >> 8) + 0x43);
        b.buf_a[i * 2] = out_x;
        b.buf_a[i * 2 + 1] = out_y;
    }
    /* Append a copy of the first projected point after the last
     * (the original's movsw pair; same shape as 01f0 above).
     * Deleted this write as dead code, but it is
     * observable: the engine_world tests check buf_a[count*2]
     * == buf_a[0], and the closing edge is the original's
     * behaviour.  Restored in the verification fix. */
    if (count > 0) {
        b.buf_a[count * 2] = b.buf_a[0];
        b.buf_a[count * 2 + 1] = b.buf_a[1];
    }
}

/* 29f7:0580 -- alternate (division-based) projector.
 * Projects the clipped points (buffer B) into buffer A:
 *   d = y + 0x1E (if d == 0, use y + 0x1F = 1 instead)
 *   out.x = (x << 8) / d + centre_x (DS:0x02DA)
 *   out.y = 0xA00 / d + 0x43
 * Sets point_count = clipped_count.  The original also appends a
 * copy of the first projected point after the last (same
 * closing-point movsw pair as 03f5/01f0).
 * (Same 0-count note as 03f5; the callers do not guard it --
 * see NOTES.md.)
 *
 * Fix: the dividend is the 32-bit (x << 8), NOT a
 * 16-bit byte-swap of x.  Disassembly: cwd sign-extends x into
 * DX:AX, then dl = ah, ah = al, al = 0, which builds DX:AX =
 * x << 8 before idiv d.  The two agree only for -128 <= x <
 * 128 (where byteswap(x) as i16 equals x << 8); ground-polygon
 * points routinely exceed that, so the old form flipped the
 * sign/magnitude of projected x and smeared the 00aa/0168
 * ground polygons across the view.  See renderer NOTES
 * Ground. */
void dk_eng_FUN_29f7_0580(dk_engine_state_t *st)
{
    dk_view_buffers_t b = dk_eng_view_buffers();
    int count = clipped_count(st);
    /*  (mirrors 01f0): corrupt save globals can set a
     * larger count; legit counts never exceed 32. */
    if (count > 32) count = 32;
    /* The centre-x addend: the u16 at DS:0x02DA, inside
     * unk_0296 (offset 0x44).  Value 0x00C0 (192). */
    int16_t centre_x = (int16_t)rd_u16(&st->unk_0296[0x44]);
    int i;

    set_point_count(st, (uint16_t)count);
    for (i = 0; i < count; i++) {
        int16_t x = b.buf_b[i * 2];
        int16_t y = b.buf_b[i * 2 + 1];
        int d = (int)y + 0x1E;
        if (d == 0)
            d = (int)y + 0x1F;
        /* x * 256, not x << 8: identical value for int16 x
         * (the original's DX:AX dividend), but left-shifting a
         * negative x is UB in C (UBSan shift). */
        b.buf_a[i * 2] =
            (int16_t)(((int32_t)x * 256) / d + (int32_t)centre_x);
        b.buf_a[i * 2 + 1] = (int16_t)(0xA00 / d + 0x43);
    }
    /* Append a copy of the first projected point after the last
     * (the original's movsw pair; same shape as 03f5/01f0).
     * Deleted this write as dead code, but it is
     * observable: the engine_world tests check buf_a[count*2]
     * == buf_a[0].  Restored in the verification fix. */
    if (count > 0) {
        b.buf_a[count * 2] = b.buf_a[0];
        b.buf_a[count * 2 + 1] = b.buf_a[1];
    }
}

/* 29f7:05d5 -- increments the first byte of shapes 0x46..0x55 in
 * the shape data (base + offsets[shape]).  No-op when no shape
 * data is installed. */
void dk_eng_FUN_29f7_05d5(dk_engine_state_t *st)
{
    int i;
    (void)st;
    if (!g_shape_base || !g_shape_offsets)
        return;
    for (i = 0x46; i < 0x56; i++) {
        size_t off;
        if ((size_t)i >= g_shape_offsets_count)
            continue;
        off = dk_load_u16(g_shape_offsets + 2*i);
        if (off >= g_shape_base_len)
            continue; /* Corrupt EXTE guard */
        g_shape_base[off] = (uint8_t)(g_shape_base[off] + 1);
    }
}

/* 29f7:05fc -- loads shape `shape_id`'s point list into buffer A.
 * The shape's bytes are: [0] -> DS:0x02E9, [1] = point count ->
 * DS:0x0318, then [2..] = byte (x, y) pairs widened to int16
 * words.  No-op when no shape data is installed. */
void dk_eng_FUN_29f7_05fc(dk_engine_state_t *st, int shape_id)
{
    dk_view_buffers_t b = dk_eng_view_buffers();
    const uint8_t *shape;
    int count;
    int i;

    if (!g_shape_base || !g_shape_offsets || shape_id < 0 ||
        (size_t)shape_id >= g_shape_offsets_count)
        return;
    {
        size_t off = dk_load_u16(g_shape_offsets + 2*shape_id);
        if (off + 2 > g_shape_base_len)
            return;
        shape = g_shape_base + off;
        count = shape[1];
        if (count > 63 || off + 2 + (size_t)count * 2 > g_shape_base_len)
            return; /* Buf_a holds 63 points + closing copy */
    }
    st->save_globals.unk_e4[5] = shape[0];
    set_point_count(st, (uint16_t)count);
    for (i = 0; i < count; i++) {
        b.buf_a[i * 2] = (int16_t)shape[2 + i * 2];
        b.buf_a[i * 2 + 1] = (int16_t)shape[2 + i * 2 + 1];
    }
}

/* 29f7:06fb -- near-plane clip.
 * Clips the polygon in buffer A against y = 0 into buffer B.
 * Points with y > 0 are kept; edges crossing y = 0 gain an
 * interpolated point (x = x0 - y0*(x1-x0)/(y1-y0), y = 1).  The
 * loop processes point_count edges, reading point[count] (the
 * appended copy of point[0]) as the closing edge.  Sets the
 * clipped count (DS:0x031A). */
void dk_eng_FUN_29f7_06fb(dk_engine_state_t *st)
{
    dk_view_buffers_t b = dk_eng_view_buffers();
    int count = point_count(st);
    /*  (mirrors 01f0): corrupt save globals can set a
     * larger count; legit counts never exceed 32. */
    if (count > 32) count = 32;
    int16_t x0, y0;
    int prev_vis;
    int kept = 0;
    int i;

    if (count <= 0) {
        set_clipped_count(st, 0);
        return;
    }
    x0 = b.buf_a[0];
    y0 = b.buf_a[1];
    prev_vis = (y0 > 0) ? 1 : 0;
    for (i = 1; i <= count; i++) {
        int16_t x1 = b.buf_a[i * 2];
        int16_t y1 = b.buf_a[i * 2 + 1];
        int cur_vis = (y1 > 0) ? 1 : 0;
        int vis = prev_vis | (cur_vis << 1);
        if ((vis & 1) != 0) {
            b.buf_b[kept * 2] = x0;
            b.buf_b[kept * 2 + 1] = y0;
            kept++;
        }
        if (vis == 1 || vis == 2) {
            /* Exactly one endpoint visible: interpolate the
             * y = 0 crossing.  The deltas are 16-bit (the SUBs
             * wrap), the product is the 16x16->32 imul, and the
             * division is idiv (truncation toward zero, as in
             * C); y1 != y0 here because exactly one is > 0.
             * Quotient overflow would trap (#DE) on hardware;
             * the port truncates to int16 (see NOTES.md). */
            int16_t dx = (int16_t)(x1 - x0);
            int16_t dy = (int16_t)(y1 - y0);
            int32_t q = (int32_t)y0 * (int32_t)dx / (int32_t)dy;
            b.buf_b[kept * 2] = (int16_t)((int32_t)x0 - q);
            b.buf_b[kept * 2 + 1] = 1;
            kept++;
        }
        x0 = x1;
        y0 = y1;
        prev_vis = cur_vis;
    }
    set_clipped_count(st, (uint16_t)kept);
}

/* 29f7:082c -- builds the 32-byte view pattern table from the
 * four u16 bit patterns at DS:0x03C6..0x03CC.  Two 16-byte runs:
 * each iteration shifts a (pattern, pattern) pair right by one
 * (the low bit of the first enters the top of the output byte
 * via RCR) and ORs 4 or 5 by the low bit of the second. */
void dk_eng_FUN_29f7_082c(dk_engine_state_t *st)
{
    uint16_t p0 = bit_pattern(st, 0);
    uint16_t p1 = bit_pattern(st, 1);
    uint16_t p2 = bit_pattern(st, 2);
    uint16_t p3 = bit_pattern(st, 3);
    int i;

    for (i = 0; i < 16; i++) {
        uint8_t out = 0;
        /* shr p0; rcr out: the bit shifted out of p0 enters
         * out's top bit. */
        out = (uint8_t)((p0 & 1u) << 7);
        p0 = (uint16_t)(p0 >> 1);
        out = (uint8_t)(out | (((p1 & 1u) != 0) ? 5u : 4u));
        p1 = (uint16_t)(p1 >> 1);
        dk_eng_view_pattern[i] = out;
    }
    for (i = 0; i < 16; i++) {
        uint8_t out = (uint8_t)((p2 & 1u) << 7);
        p2 = (uint16_t)(p2 >> 1);
        out = (uint8_t)(out | (((p3 & 1u) != 0) ? 5u : 4u));
        p3 = (uint16_t)(p3 >> 1);
        dk_eng_view_pattern[16 + i] = out;
    }
}

/* 29f7:0448 -- draws one view struct.
 * Stores the struct's point count at DS:0x0318; returns early if
 * both +0xA0 and +0xA2 are zero.  Rotates (01f0) with deltas
 * (party_X - origin_X, party_Y - origin_Y), clips (032e), and
 * returns if the clipped count is 0.  Projects (03f5).  If the
 * struct's +0xAC flag is set, calls the renderer's 0531 instead
 * of the point scan (when DS:0x02F8 is nonzero).  Else scans the
 * projected points: row = min((y-0x43)>>2, 15); for points with
 * row > 15 (i.e. y >= 131) and x in (0x82, 0xD2): flag 7 sets
 * flags bit 0x40, flag 7 or flag < 2 sets flags bit 0x01.  Points
 * with x in (-44, 319) are passed to the renderer's 039e. */
void dk_eng_FUN_29f7_0448(dk_engine_state_t *st, dk_view_struct_t *view)
{
    dk_view_buffers_t b = dk_eng_view_buffers();
    int count;
    int i;

    set_point_count(st, view->point_count);
    if (view->unk_a0 == 0 && view->unk_a2 == 0)
        return;
    dk_eng_FUN_29f7_01f0(st, &view->points[0][0], b.buf_a,
        (int)st->save_globals.x - (int)view->origin_x,
        (int)st->save_globals.y - (int)view->origin_y);
    dk_eng_FUN_29f7_032e(st, view);
    if (clipped_count(st) == 0)
        return;
    dk_eng_FUN_29f7_03f5(st);
    count = point_count(st);
    if (view->unk_ac != 0) {
        if (st->save_globals.unk_f8 != 0)
            dk_eng_FUN_29f7_0531(st);
        return;
    }
    for (i = 0; i < count; i++) {
        int16_t x = b.buf_a[i * 2];
        int16_t y = b.buf_a[i * 2 + 1];
        uint8_t flag = b.flags[i];
        int row = ((int)y - 0x43) >> 2;
        if (row > 15) {
            row = 15;
            if (x > 0x82 && x < 0xD2) {
                if (flag == 7) {
                    set_flags_word(st,
                                   (uint16_t)(flags_word(st) | 0x0040));
                    set_flags_word(st,
                                   (uint16_t)(flags_word(st) | 0x0001));
                } else if ((int8_t)flag < 2) {
                    set_flags_word(st,
                                   (uint16_t)(flags_word(st) | 0x0001));
                }
            }
        }
        if (x > -0x2C && x < 0x13F)
            (void)dk_eng_FUN_29f7_039e(st, (int)x, (int)y, (int)flag, row);
    }
}

/* 29f7:09bc -- walks the party backward 4 steps with a redraw
 * after each step; then, if flags bit 0x40 is set, calls
 * FUN_1055_0d1e(0xB); clears flags bits 0x40 and 0x01.
 * (The original pushes a phantom 1 before the loop that
 * movement_handler ignores and scene_draw_and_present reads as
 * its argument; the port passes 1 explicitly.) */
void dk_eng_FUN_29f7_09bc(dk_engine_state_t *st)
{
    int i;
    for (i = 0; i < 4; i++) {
        set_move_dir(st, 0xFF);
        dk_eng_movement_handler(st);
        (void)dk_eng_scene_draw_and_present(st, 1);
    }
    if ((flags_word(st) & 0x0040) != 0)
        dk_eng_FUN_1055_0d1e(st, 0x0B);
    set_flags_word(st, (uint16_t)(flags_word(st) & 0xFFBE));
}

/* ------------------------------------------------------------------ */
/* Segment 1f9d: sprite timers.                                        */
/*                                                                     */
/* Both functions use the per-sprite-id timer table at DS:0x57FA     */
/* (int16 entries, indexed by rec+0x4E), reached through the         */
/* sprite_timer() accessor (no named field exists; see NOTES.md).    */
/* ------------------------------------------------------------------ */

/* 1f9d:097a -- sprite timer tick (state 13 in the 0b2b
 * dispatcher): draws the sprite via 1e21:08c1 with the current
 * timer value, decrements the timer by 2, and despawns the
 * record (combat's 1f9d:06f1) when it falls below -10 (storing
 * -1). */
void dk_eng_FUN_1f9d_097a(dk_engine_state_t *st, dk_char_record_t *rec)
{
    int timer = sprite_timer(st, rec_sprite_id(rec));
    dk_eng_FUN_1e21_08c1(st, rec, timer);
    timer -= 2;
    if (timer < -10) {
        timer = -1;
        dk_eng_FUN_1f9d_06f1(st, rec);
    }
    set_sprite_timer(st, rec_sprite_id(rec), (int16_t)timer);
}

/* 1f9d:0ad1 -- sprite timer tick (state 12 in the 0b2b
 * dispatcher): when the timer reaches 10, despawns the record
 * (combat's 1f9d:06f1) and keeps the timer at 10; otherwise
 * blits the sprite via helpers' 1e21:0b92(x, y, timer) and
 * increments the timer. */
void dk_eng_FUN_1f9d_0ad1(dk_engine_state_t *st, dk_char_record_t *rec,
                          int x, int y)
{
    int timer = sprite_timer(st, rec_sprite_id(rec));
    if (timer == 10) {
        dk_eng_FUN_1f9d_06f1(st, rec);
        timer = 10;
    } else {
        dk_eng_FUN_1e21_0b92(st, x, y, timer);
        timer += 1;
    }
    set_sprite_timer(st, rec_sprite_id(rec), (int16_t)timer);
}

/* ------------------------------------------------------------------ */
/* Segment 1e21: travel and palette fades.                             */
/* ------------------------------------------------------------------ */

/* 1e21:001a -- palette fade-IN.
 * Copies the visible page, then steps the palette from black
 * (step 0) to full (step 63) over 64 retraces: each step
 * recomputes the palette with 2998:0316 (fade base `fade`, step
 * i, divisor 64) and installs `count` entries with 2b66:015f.
 * Each iteration also polls last_scancode == 0x43 and calls the
 * 13ad:1137 mute toggle when it matches.  (The first 0316 call
 * uses step 0, duplicating the i = 0 loop step, exactly as in
 * the original.) */
void dk_eng_FUN_1e21_001a(dk_engine_state_t *st, int count, int fade)
{
    uint8_t pal[768];
    int i;

    dk_eng_FUN_2998_0316(st->unk_54f2, pal, 0, count, fade, 0, 0x40);
    dk_eng_FUN_2b66_015f(pal, 0, count);
    dk_copy_visible_page();
    dk_eng_FUN_2b66_00e6(); /* show image, then fade palette */
    for (i = 0; i < 0x40; i++) {
        /* Passive pump so an F9 press during the
         * fade is seen (the original ISR updated the scancode
         * asynchronously); passive keeps headless pump
         * schedules unchanged. */
        dk_input_pump_passive(st);
        if (st->pointer_state.last_scancode == 0x43)
            dk_eng_FUN_13ad_1137();
        dk_eng_FUN_2998_0316(st->unk_54f2, pal, 0, count, fade, i, 0x40);
        dk_wait_retrace();
        dk_eng_FUN_2b66_015f(pal, 0, count);
        drak_present(); /* palette step must reach screen */
    }
}

/* 1e21:00ca -- palette fade-OUT.
 * Steps the palette from full (step 64) to black (step 0) over
 * 64 retraces: the first 0316 call uses step 0x40, the loop
 * uses step 0x3F - i.  No visible-page copy (unlike 001a). */
void dk_eng_FUN_1e21_00ca(dk_engine_state_t *st, int count, int fade)
{
    uint8_t pal[768];
    int i;

    dk_eng_FUN_2998_0316(st->unk_54f2, pal, 0, count, fade, 0x40, 0x40);
    dk_eng_FUN_2b66_015f(pal, 0, count);
    for (i = 0; i < 0x40; i++) {
        /* Passive pump so an F9 press during the
         * fade is seen (the original ISR updated the scancode
         * asynchronously); passive keeps headless pump
         * schedules unchanged. */
        dk_input_pump_passive(st);
        if (st->pointer_state.last_scancode == 0x43)
            dk_eng_FUN_13ad_1137();
        dk_eng_FUN_2998_0316(st->unk_54f2, pal, 0, count, fade, 0x3F - i,
                             0x40);
        dk_wait_retrace();
        dk_eng_FUN_2b66_015f(pal, 0, count);
        drak_present(); /* palette step must reach screen */
    }
}

/* ------------------------------------------------------------------ */
/* Static helpers for the 1564 / 22db / 1e21 sections below.           */
/* ------------------------------------------------------------------ */

/* The current monster record (st->unk_5994) resolved as a DGROUP
 * far pointer, or NULL when it is not DGROUP-resident. */
static dk_char_record_t *current_monster(dk_engine_state_t *st)
{
    return dk_eng_char_record(st, st->unk_5994);
}

/* The frame-list base for `rec` (rec->runtime_ptr resolved), or
 * NULL when it is not DGROUP-resident.  Callers read the u16
 * entry at [rec->unk_3e * 2] from it. */
static const uint8_t *resolve_frame_list(dk_engine_state_t *st,
                                         const dk_char_record_t *rec)
{
    return dk_eng_farptr(st, rec->runtime_ptr);
}

/* The u16 frame-list entry at the record's frame index, or 0
 * when the list is not DGROUP-resident or the (record-byte)
 * index would read past the DGROUP end. */
static uint16_t frame_list_entry(dk_engine_state_t *st,
                                 const dk_char_record_t *rec)
{
    const uint8_t *frame_list = resolve_frame_list(st, rec);

    if (!frame_list)
        return 0;
    if ((size_t)rec_frame_idx(rec) * 2 + 2 >
        (size_t)(DK_ENGINE_STACK_ALIAS - rec->runtime_ptr.offset))
        return 0;
    return rd_u16(frame_list + rec_frame_idx(rec) * 2);
}

/* (int16_t)(a - b) >> 2 with the original's SAR semantics: the
 * 16-bit subtraction wraps, then the shift is arithmetic. */
static int16_t sar2_diff(uint16_t a, uint16_t b)
{
    int16_t d = (int16_t)(a - b);
    return (int16_t)(d >> 2);
}

/* The record's sprite rect: (x - hw, y - hh, x + hw, y).  The
 * original builds these as unsigned bytes widened to int, then
 * truncates to int16 when the overlap helper reads them. */
static void sprite_rect(const dk_char_record_t *rec, int16_t r[4])
{
    r[0] = (int16_t)((int)rec->sprite_x - (int)rec_half_w(rec));
    r[1] = (int16_t)((int)rec->sprite_y - (int)rec_half_h(rec));
    r[2] = (int16_t)((int)rec->sprite_x + (int)rec_half_w(rec));
    r[3] = (int16_t)rec->sprite_y;
}

/* ------------------------------------------------------------------ */
/* Segment 1564: spawn, placement and animation.                       */
/* ------------------------------------------------------------------ */

/* 1564:000c -- FUN_1564_000c.  Computes unk_6d82 = clamp(zone_id
 * + best, 0, 0x11), where best is the largest +0x5E byte among
 * party members whose +0x3B equals ui_char_flag, then loads the
 * palette via 1055:00fe(index).  (+0x5E is the light level LIGHT
 * and torches adjust; the decompiler's word-pointer +0x2F is
 * +0x5E bytes -- confirmed in the original binary, file offset
 * 0x8070: mov es:[bx+0x5e],al.) */
void dk_eng_FUN_1564_000c(dk_engine_state_t *st)
{
    int best = 0;
    int v;
    int i;

    for (i = 0; i < 4; i++) {
        const dk_char_record_t *rec = &st->party_records[i];
        if (rec->class_mask_monster == st->ui_char_flag &&
            best < (int)(int8_t)rec->unk_5d[1])
            best = (int)(int8_t)rec->unk_5d[1];
    }
    v = (int)st->zone_id + best;
    if (v < 0)
        v = 0;
    if (v > 0x11)
        v = 0x11;
    st->unk_6d82 = (uint16_t)v;
    dk_eng_FUN_1055_00fe(st, v);
}

/* 1564:0087 -- FUN_1564_0087.  Returns a pointer to the word
 * after the first zero u16 in the per-faction flag table for
 * `slot` (npc_record_ptrs[slot] + 6), or NULL when the entry
 * does not resolve.  Zone NPC tables live in the
 * registered NPC-chunk blob installed by 13ad:1205, not DGROUP,
 * so resolve through the blob registry (dk_eng_resolve_farptr,
 * as 1564:0f5e/0af3 already do for the same block).  The old
 * DGROUP-only resolution returned NULL for every zone table, so
 * 00b8 always read (0, 0) and 00fc never wrote in a zone: the
 * 1564:085a spawn-rect marker (the interior bottom box) never
 * drew, and every other descriptor consumer saw zeroes.  The
 * terminator walk is bounded by the resolved length (
 * for every segment kind, VGA included -- the old form left a
 * VGA table's walk unbounded over the draw target). */
static uint8_t *npc_desc_base(dk_engine_state_t *st, int slot,
                              size_t *out_remaining)
{
    dk_farptr_t fp;
    uint8_t *base;
    size_t remaining = 0;
    size_t pos;

    *out_remaining = 0;
    if (!st || slot < 0 || slot >= 32)
        return NULL;
    fp = st->npc_record_ptrs[slot];
    base = dk_eng_resolve_farptr_len(st, fp, &remaining);
    if (!base)
        return NULL;
    pos = 6; /* table entries start 6 bytes in */
    for (;;) {
        uint16_t v;
        if (pos + 2 > remaining)
            return NULL;
        v = rd_u16(base + pos);
        pos += 2;
        if (v == 0)
            break;
    }
    *out_remaining = remaining - pos;
    return base + pos;
}

uint8_t *dk_eng_FUN_1564_0087(dk_engine_state_t *st, int slot)
{
    size_t remaining;
    return npc_desc_base(st, slot, &remaining);
}

/* 1564:00b8 -- FUN_1564_00b8.  Fills *out1 and *out2 with the two
 * descriptor bytes for (faction, idx) from the 0087 table.  A
 * NULL table reads as (0, 0). */
void dk_eng_FUN_1564_00b8(dk_engine_state_t *st, int faction, int idx,
                          int *out1, int *out2)
{
    size_t remaining = 0;
    const uint8_t *base = npc_desc_base(st, faction, &remaining);

    /* An out-of-table idx reads as the NULL table. */
    if (!base || idx < 0 || (size_t)idx * 2 + 2 > remaining) {
        *out1 = 0;
        *out2 = 0;
        return;
    }
    *out1 = base[idx * 2];
    *out2 = base[idx * 2 + 1];
}

/* 1564:00fc -- FUN_1564_00fc.  Sets the descriptor bytes for
 * (faction, idx): byte0 = `b`, and byte1 = `v` unless `v` equals
 * npc_record_count.  A NULL table is a no-op. */
void dk_eng_FUN_1564_00fc(dk_engine_state_t *st, int faction, int idx,
                          uint8_t b, int v)
{
    size_t remaining = 0;
    uint8_t *base = npc_desc_base(st, faction, &remaining);

    if (!base || idx < 0 || (size_t)idx * 2 + 2 > remaining)
        return; 
    base[idx * 2] = b;
    if (v != (int)st->npc_record_count)
        base[idx * 2 + 1] = (uint8_t)v;
}

/* 1564:01ba -- FUN_1564_01ba.  Installs the default NPC record
 * table: zeroes every party member's +0x3B, sets ui_char_flag
 * = 0, and npc_record_ptrs[0] = DGROUP:0x0816. */
void dk_eng_FUN_1564_01ba(dk_engine_state_t *st)
{
    int i;

    for (i = 0; i < 4; i++)
        st->party_records[i].class_mask_monster = 0;
    st->ui_char_flag = 0;
    st->npc_record_ptrs[0].offset = 0x0816;
    st->npc_record_ptrs[0].segment = DK_DGROUP_SEG;
}

/* 1564:01f7 -- FUN_1564_01f7 (pure).  Returns the 1-based index
 * of the first rect (of `count` int16 x0,y0,x1,y1 rects)
 * containing (x, y), or 0 if none.  Bounds are inclusive. */
int dk_eng_FUN_1564_01f7(int x, int y, const int16_t *rects, int count)
{
    int i;

    for (i = 0; i < count; i++) {
        const int16_t *r = &rects[i * 4];
        if (x >= r[0] && y >= r[1] && x <= r[2] && y <= r[3])
            return i + 1;
    }
    return 0;
}

/* 1564:0267 -- FUN_1564_0267 (pure).  Returns the 1-based index
 * of the first rect (of `count`) overlapping `r1`, or 0 if
 * none. */
int dk_eng_FUN_1564_0267(const int16_t *r1, const int16_t *rects,
                         int count)
{
    int i;

    for (i = 0; i < count; i++) {
        if (dk_eng_FUN_2c5b_0000(r1, &rects[i * 4]))
            return i + 1;
    }
    return 0;
}

/* 1564:0366 -- FUN_1564_0366.  Spawn-point query for record
 * `rec`: copies the 8 spawn rects, centres rects 1..3 on the
 * record's faction Y (y0 = y - 0x28, y1 = y + 2), and finds the
 * rect containing (*out_x, *out_y).  On a hit whose 00b8 out1
 * has bit 0x80 set, writes the 1-based rect index to rec+0x194
 * and the rect centre to *out_x (x) and *out_y (y1 - 1). */
void dk_eng_FUN_1564_0366(dk_engine_state_t *st, dk_char_record_t *rec,
                          int *out_x, int *out_y)
{
    int16_t rects[8 * 4];
    int faction_y;
    int hit;
    int out1, out2;
    int i;

    faction_y = (int)dk_eng_FUN_1a4a_07e4(st, rec->class_mask_monster);
    dk_eng_FUN_1a4a_0461((const uint8_t *)st->monster_spawn_rects,
                         (uint8_t *)rects, 64);
    for (i = 1; i <= 3; i++) {
        rects[i * 4 + 1] = (int16_t)(faction_y - 0x28);
        rects[i * 4 + 3] = (int16_t)(faction_y + 2);
    }
    hit = dk_eng_FUN_1564_01f7(*out_x, *out_y, rects, 8);
    if (hit > 0) {
        dk_eng_FUN_1564_00b8(st, rec->class_mask_monster, hit - 1,
                             &out1, &out2);
        if ((out1 & 0x80) != 0) {
            const int16_t *r = &rects[(hit - 1) * 4];
            set_rec_room(rec, (int16_t)hit);
            *out_y = r[3] - 1;
            *out_x = ((r[2] - r[0]) >> 1) + r[0];
        }
    }
}

/* 1564:04ab -- FUN_1564_04ab.  Deploys record `rec` from slot
 * `slot` at map position (x, y): calls 0366 to find the spawn
 * rect, then combat's 191b:0b67 with the rect centre.  When the
 * record has the level-up gate bit (effect_flags 0x08000000)
 * and the 0x200 bit with a zero random(3) roll, the position is
 * replaced by a random one (random(200)+0x1C, random(0x40));
 * the 0x400 bit makes it return early. */
void dk_eng_FUN_1564_04ab(dk_engine_state_t *st, dk_char_record_t *rec,
                          int slot, int x, int y)
{
    int out_x = x - 0x40;
    int out_y = y - 3;

    if ((rec->effect_flags & DK_EFF_LEVELUP_OK) != 0) {
        if ((rec->effect_flags & 0x00000400u) != 0)
            return;
        if ((rec->effect_flags & 0x00000200u) != 0 &&
            eng_random(3) == 0) {
            out_x = eng_random(200) + 0x1C;
            out_y = eng_random(0x40);
        }
        st->unk_697a = 0;
    }
    dk_eng_FUN_1564_0366(st, rec, &out_x, &out_y);
    dk_eng_FUN_191b_0b67(st, rec, slot, out_x, out_y);
}

/* 1564:0793 -- FUN_1564_0793.  Sprite-bounds query for party
 * member `slot`: *out1 = sprite_x + 0x40, *out2 = sprite_y +
 * rec[0x20] + 3, *out3 = sprite width, *out4 = sprite height
 * (via 2d8c:0085 on the table at DS:0x678E), then draws the
 * sprite via 1564:0564 at (x0 - (width>>1), y0 - 1).  The sprite
 * index is unk_1e34[frame_list[rec[0x3E]]] -- the frame-list
 * entry is read as a u16 and doubled with 16-bit wraparound, so
 * an entry of 0xFFFF reads unk_1e34[-1] (faithful).  Callers may
 * alias out1==out3 and out2==out4 (the shipped callers do), so
 * the x/y are kept in locals and the width is read back from
 * *out3 after the 0085 call.  No-op when party[slot].hp_cur ==
 * 0. */
void dk_eng_FUN_1564_0793(dk_engine_state_t *st, int slot, int *out1,
                          int *out2, int *out3, int *out4)
{
    dk_char_record_t *rec;
    const uint8_t *spr;
    uint16_t entry;
    uint16_t sprite;
    int x0, y0;
    int w;
    uint16_t h = 0;
    dk_farptr_t table;

    if (slot < 0 || slot >= 4)
        return;
    rec = &st->party_records[slot];
    if (rec->hp_cur == 0)
        return;
    entry = frame_list_entry(st, rec);
    spr = dk_eng_dgroup_ptr_c(st, (uint16_t)(0x1E34u + (uint16_t)entry * 2u));
    sprite = spr ? rd_u16(spr) : 0;
    x0 = (int)rec->sprite_x + 0x40;
    y0 = (int)rec->sprite_y + rec_i16_20(rec) + 3;
    *out1 = x0;
    *out2 = y0;
    table = st->portrait_dest_ptr[slot];
    dk_eng_FUN_2d8c_0085(st, (int)sprite, table, out3, &h);
    *out4 = (int)h;
    w = *out3;
    dk_eng_FUN_1564_0564(st, slot, (int)sprite, x0 - (w >> 1), y0 - 1, rec);
}

/* 1564:096c -- FUN_1564_096c.  Builds the sprite-order list
 * for `count` records from `rec`: for each record whose +0x3B
 * equals ui_char_flag and which is alive (hp_cur != 0 or
 * +0x50 != 0), writes (sprite_y, idx|mode); then walks the 8
 * effect slots (stopping at the first slot whose two u16s at
 * +0x16/+0x18 are both zero) and, for a slot whose +0x15
 * byte is -1 or ui_char_flag and whose +0x17/+0x18 bytes are
 * not both zero, writes (slot[1] + 0x14 (mode 0x1000) or
 * slot[1] + 1f9d:0443 out3, idx<<4 | mode | 0x4000 |
 * effect_idx).  Returns the number of u16 pairs written. */
int dk_eng_FUN_1564_096c(dk_engine_state_t *st, dk_char_record_t *rec,
                         int count, unsigned int mode, uint16_t *out)
{
    int pairs = 0;
    int i;

    for (i = 0; i < count; i++) {
        dk_char_record_t *r = rec + i;
        int j;

        if (r->class_mask_monster == st->ui_char_flag &&
            (r->hp_cur != 0 || r->unk_50 != 0)) {
            out[0] = r->sprite_y;
            out[1] = (uint16_t)((unsigned)i | mode);
            out += 2;
            pairs++;
            for (j = 0; j < 8; j++) {
                const uint8_t *slot = (const uint8_t *)&r->effects[j];
                uint16_t yoff;

                if (rd_u16(slot + 0x16) == 0 && rd_u16(slot + 0x18) == 0)
                    break;
                if (((int8_t)slot[0x15] == -1 ||
                     slot[0x15] == st->ui_char_flag) &&
                    ((int8_t)slot[0x17] != 0 || (int8_t)slot[0x18] != 0)) {
                    if (mode == 0x1000) {
                        yoff = (uint16_t)(slot[1] + 0x14);
                    } else {
                        int o1, o2, o3;
                        dk_eng_FUN_1f9d_0443(st, r, &o1, &o2, &o3);
                        yoff = (uint16_t)(slot[1] + o3);
                    }
                    out[0] = yoff;
                    out[1] = (uint16_t)(((unsigned)i << 4) | mode |
                                         0x4000u | (unsigned)j);
                    out += 2;
                    pairs++;
                }
            }
        }
    }
    return pairs;
}

/* 1564:0aa6 -- FUN_1564_0aa6.  Builds the combined sprite-order
 * list in the scratch record: party members (mode 0x1000) then
 * monsters (mode 0x2000).  Returns the total pair count. */
int dk_eng_FUN_1564_0aa6(dk_engine_state_t *st)
{
    /* Build in an aligned local seeded from the whole scratch
     * record, so bytes past the returned pair count keep their
     * previous values exactly as the in-place form left them. */
    uint16_t pairs[sizeof(st->scratch_record) / 2];
    int n1, n2;
    memcpy(pairs, st->scratch_record, sizeof(pairs));
    n1 = dk_eng_FUN_1564_096c(st, st->party_records, 4, 0x1000, pairs);
    n2 = dk_eng_FUN_1564_096c(st, st->monster_records, 4, 0x2000,
                              pairs + n1 * 2);
    memcpy(st->scratch_record, pairs, sizeof(pairs));
    return n1 + n2;
}

/* Reloads `rec`->runtime_ptr from the far-pointer table at
 * DS:0x1ED4 + `byte_off`.  The table has 20 entries; the
 * original reads it with a byte offset that can run past the
 * array (the caller passes (count + prev) * 4), so the offset
 * is wrapped to u16 and a NULL resolve is a no-op. */
static void reload_frame_list(dk_engine_state_t *st,
                              dk_char_record_t *rec, int byte_off)
{
    const uint8_t *tp =
        dk_eng_dgroup_ptr_c(st, (uint16_t)(0x1ED4u + (uint16_t)byte_off));

    if (!tp)
        return;
    rec->runtime_ptr.offset = rd_u16(tp);
    rec->runtime_ptr.segment = rd_u16(tp + 2);
}

/* 1564:0db0 -- FUN_1564_0db0.  Advances the animation of each
 * live party member (effect bit 0x400 clear): rec[0x3E]++ and,
 * when the frame list hits -1, rec[0x3E] = 0 plus the 0x0A/0x0F
 * end-of-animation handling.  Then the walk/cycle state
 * (rec[0x40] vs rec[0x3F]) drives a frame-list reload from the
 * table at DS:0x1ED4. */
void dk_eng_FUN_1564_0db0(dk_engine_state_t *st)
{
    int i;

    for (i = 0; i < 4; i++) {
        dk_char_record_t *rec = &st->party_records[i];
        uint16_t entry;
        uint8_t saved_cur;

        if (rec->hp_cur == 0 ||
            (rec->effect_flags & 0x00000400u) != 0)
            continue;
        saved_cur = rec_anim_cur(rec);
        set_rec_frame_idx(rec, (uint8_t)(rec_frame_idx(rec) + 1));
        entry = frame_list_entry(st, rec);
        if (entry == 0xFFFF) {
            set_rec_frame_idx(rec, 0);
            if (rec_anim_state(rec) == 0x0A)
                set_rec_anim_count(rec, 0);
            if (rec_anim_state(rec) == 0x0F) {
                rec->effect_flags &= ~DK_EFF_STATUS_ACTIVE;
                set_rec_anim_count(rec, 0);
            }
        }
        if ((rec->effect_flags & DK_EFF_STATUS_ACTIVE) != 0)
            saved_cur = 0;
        if (saved_cur == 0) {
            if (rec_anim_count(rec) == 0x05)
                set_rec_anim_count(rec, 0);
        } else {
            set_rec_anim_count(rec, 5);
        }
        if (rec_anim_count(rec) == rec_anim_state(rec)) {
            if (rec_anim_prev(rec) != saved_cur && saved_cur != 0) {
                set_rec_anim_prev(rec, saved_cur);
                set_rec_frame_idx(rec, 0);
                reload_frame_list(st, rec,
                                  ((int)rec_anim_count(rec) +
                                   (int)rec_anim_prev(rec)) * 4);
            }
        } else {
            set_rec_frame_idx(rec, 0);
            if (saved_cur == 0) {
                reload_frame_list(st, rec,
                                  ((int)rec_anim_count(rec) +
                                   (int)rec_anim_prev(rec)) * 4);
            } else {
                reload_frame_list(st, rec,
                                  ((int)rec_anim_count(rec) +
                                   (int)saved_cur) * 4);
            }
            set_rec_anim_state(rec, rec_anim_count(rec));
        }
    }
}

/* 1564:1264 -- FUN_1564_1264.  World tick: when the current
 * character's faction changed, copies it into unk_3a and
 * ui_char_flag and marks unk_1d10; when unk_1d10 is set,
 * refreshes the scene (0f5e) and the palette (000c).  Then the
 * view is rebuilt (11dc:07ac, 013f) and the frame is presented
 * (2435:0bd2). */
/* Module game directory (installed by main; mirrors screens' and
 * scripts' installers).  1564:1264's 0f5e call needs it and the
 * enclosing function takes no game_dir. */
static const char *s_world_game_dir;

void dk_eng_world_set_game_dir(const char *dir)
{
    s_world_game_dir = dir;
}

const char *dk_eng_world_game_dir(void)
{
    return s_world_game_dir;
}

void dk_eng_FUN_1564_1264(dk_engine_state_t *st)
{
    dk_char_record_t *cur =
        dk_eng_char_record(st, st->current_char_ptr);

    if (cur && cur->unk_3a != cur->class_mask_monster) {
        cur->unk_3a = cur->class_mask_monster;
        st->ui_char_flag = cur->class_mask_monster;
        st->unk_1d10 = 1;
    }
    if (st->unk_1d10 != 0) {
        st->unk_1d10 = 0;
        dk_eng_FUN_1564_0f5e(st, dk_eng_world_game_dir());
        dk_eng_FUN_1564_000c(st);
    }
    dk_eng_FUN_11dc_07ac(st);
    dk_eng_FUN_1564_013f(st);
    dk_eng_FUN_2435_0bd2(st);
}

/* 1564:1453 -- FUN_1564_1453.  Monster-count incrementer for a
 * faction: walks the 14f2 byte list backwards (unk_08c2 down to
 * 1) calling helpers' 1f9d:24ca until it returns something other
 * than -1, then deploys `rec` (slot `slot`) at the centre of
 * the returned spawn rect via 04ab. */
void dk_eng_FUN_1564_1453(dk_engine_state_t *st, dk_char_record_t *rec,
                          int slot)
{
    int i = (int)st->unk_08c2;
    int found;

    if (st->unk_08c2 == 0)
        return;
    /* The list holds at most 0x27 entries (14f2's cap); a
     * corrupt count would walk the list backwards out of the
     * unk_53fa array. */
    if (i > 0x27)
        i = 0x27;
    do {
        int prev = i - 1;

        if (prev < 0)
            return;
        found = dk_eng_FUN_1f9d_24ca(st, rec->class_mask_monster,
                                     st->unk_53fa[3 + i]);
        i = prev;
    } while (found == -1);
    {
        const dk_zone_rect_t *r = &st->monster_spawn_rects[found];
        dk_eng_FUN_1564_04ab(st, rec, slot,
                             (((int)(int16_t)r->x1 - (int)(int16_t)r->x0) >> 1) +
                                 (int)(int16_t)r->x0 + 0x40,
                             (((int)(int16_t)r->y1 - (int)(int16_t)r->y0) >> 1) +
                                 (int)(int16_t)r->y0 + 3);
    }
}

/* 1564:14f2 -- FUN_1564_14f2.  Appends `value` to the faction's
 * monster-count list (unk_53fa + 4), capped at 39 entries; at
 * the cap the list shifts left and `value` overwrites the last
 * entry.  Then marks every live party member of `faction`
 * (other than unk_698a) in unk_081c + 0xA2. */
void dk_eng_FUN_1564_14f2(dk_engine_state_t *st, int faction, int value)
{
    int i;

    if (st->unk_08c2 < 0x27) {
        st->unk_53fa[4 + st->unk_08c2] = (uint8_t)value;
        st->unk_08c2 = (uint16_t)(st->unk_08c2 + 1);
    } else {
        for (i = 0; i < 0x27; i++)
            st->unk_53fa[4 + i] = st->unk_53fa[5 + i];
        /* At the cap unk_08c2 is 0x27 and the write lands on
         * the last list byte; a corrupt larger count must not
         * write past unk_53fa. */
        st->unk_53fa[4 + 0x27] = (uint8_t)value;
    }
    for (i = 0; i < 4; i++) {
        dk_char_record_t *rec = &st->party_records[i];

        if (rec->hp_cur != 0 && i != (int)st->unk_698a &&
            (int)rec->class_mask_monster == faction)
            st->unk_081c[0xA2 + i] = 1;
    }
}

/* 1564:157d -- FUN_1564_157d.  Monster-spawn tick: for each
 * party member whose +0x3B matches the class byte of
 * party[unk_698a] and whose unk_081c + 0xA2 flag is set, clears
 * the flag and runs combat's 191b:064a; if the flag was clear
 * the count is incremented, otherwise a random(10) == 0 roll
 * deploys a monster via 1453.  When all four flags were clear,
 * the monster list is emptied (unk_08c2 = 0). */
void dk_eng_FUN_1564_157d(dk_engine_state_t *st)
{
    int cleared = 0;
    int i;

    /* unk_698a names a party member 0..3; a corrupt value
     * would index past party_records. */
    if (st->unk_698a >= 4)
        return;

    for (i = 0; i < 4; i++) {
        dk_char_record_t *rec = &st->party_records[i];

        if (rec->class_mask_monster ==
            st->party_records[st->unk_698a].class_mask_monster) {
            if (st->unk_081c[0xA2 + i] == 1) {
                st->unk_081c[0xA2 + i] = 0;
                dk_eng_FUN_191b_064a(st, rec, i);
            } else {
                cleared++;
                if (eng_random(10) == 0)
                    dk_eng_FUN_1564_1453(st, rec, i);
            }
        }
    }
    if (cleared == 4)
        st->unk_08c2 = 0;
}

/* 1564:1630 -- FUN_1564_1630.  NPC interaction test for record
 * `rec`: when the record has the level-up gate bit and its
 * +0x41 byte has bit 0x20, runs combat's 1b20:0395, clears the
 * descriptor pair for (faction, target) and (dir, slot), and
 * returns 1 (setting unk_1d10 when the faction matches and
 * slot > 4); otherwise returns 0. */
uint16_t dk_eng_FUN_1564_1630(dk_engine_state_t *st, dk_char_record_t *rec,
                              int target, int dir)
{
    int faction = rec->class_mask_monster;

    if ((rec->effect_flags & DK_EFF_LEVELUP_OK) == 0 ||
        (rec_anim_flags(rec) & 0x20) == 0)
        return 0;
    dk_eng_FUN_1b20_0395(st, rec, rec_anim_flags(rec) & 0x1F);
    dk_eng_FUN_1564_00fc(st, faction, target, 0xC0, dir);
    /* target is a door index 0..7 (room - 1); a corrupt value
     * would read past the DS:0x1B30 table. */
    if (target >= 0 && target <= 7)
        dk_eng_FUN_1564_00fc(st, dir, st->unk_1b1e[0x12 + target],
                             0xC0, faction);
    if (faction == (int)st->ui_char_flag && target > 4)
        st->unk_1d10 = 1;
    return 1;
}

/* 1564:16c7 -- FUN_1564_16c7.  NPC dialogue dispatch for record
 * `rec` (party member `slot` facing target `target`): reads
 * the descriptor pair via 00b8; when the room is not occupied
 * and the record lacks the 0x00100000 effect bit and 1630
 * reports no interaction, prints the "room is empty" dialogue
 * line.  When the target is the NPC count, an all-friendly
 * party sets unk_697a = 1.  Otherwise tries combat's 191b:0000
 * (returning the room on success) or 12ad. */
uint16_t dk_eng_FUN_1564_16c7(dk_engine_state_t *st, dk_char_record_t *rec,
                              int slot, int target)
{
    int out1, out2;

    dk_eng_FUN_1564_00b8(st, rec->class_mask_monster, target, &out1, &out2);
    if ((out1 & 0x40) == 0 &&
        (rec->effect_flags & 0x00100000u) == 0 &&
        dk_eng_FUN_1564_1630(st, rec, target, out2) == 0) {
        /* The message text is the far pointer stored at entry 8
         * (+0x20) of the table msg_base_ptr_2 points to. */
        const uint8_t *msg_table =
            dk_eng_farptr(st, st->msg_base_ptr_2);
        const char *text = NULL;

        if (msg_table)
            text = (const char *)dk_eng_farptr(
                st, dk_load_farptr(msg_table + 8 * 4));
        if (text)
            dk_eng_dialogue_line_builder(st, text, 0xDE);
    } else if (out2 == (int)st->npc_record_count) {
        if ((rec->effect_flags & DK_EFF_LEVELUP_OK) != 0) {
            int i;

            for (i = 0; i < 4; i++) {
                const dk_char_record_t *m = &st->party_records[i];

                if (m->hp_cur != 0 &&
                    m->class_mask_monster != rec->class_mask_monster)
                    return 0;
            }
            st->unk_697a = 1;
        }
    } else if (dk_eng_FUN_191b_0000(st, rec, out2, target, slot) != 0) {
        return (uint16_t)rec_room(rec);
    } else {
        dk_eng_FUN_1564_12ad(st, rec, target, out2, slot);
    }
    return 0;
}

/* 1564:17dc -- FUN_1564_17dc.  Returns the rect-overlap test
 * (2c5b:0000) between the record's sprite rect and the spawn
 * rect `idx` (0 or > 3 selects the full rect; otherwise the
 * rect is centred on the faction Y).  Ghidra renders this void;
 * 193a tests the return value. */
int dk_eng_FUN_1564_17dc(dk_engine_state_t *st, dk_char_record_t *rec,
                         int idx)
{
    int16_t r1[4];
    int16_t r2[4];
    const dk_zone_rect_t *r;

    /* idx is a door/zone index 0..7 (room - 1, or the flags
     * low byte); a corrupt value would read past the spawn
     * rects.  No overlap, as for a miss. */
    if (idx < 0 || idx > 7)
        return 0;
    r1[0] = (int16_t)((int)rec->sprite_x - (int)rec_half_w(rec));
    r1[1] = (int16_t)((int)rec->sprite_y - (int)rec_half_h(rec));
    r1[2] = (int16_t)((int)rec->sprite_x + (int)rec_half_w(rec));
    r1[3] = (int16_t)rec->sprite_y;
    if (idx == 0 || idx > 3) {
        r = &st->monster_spawn_rects[idx];
        r2[0] = (int16_t)r->x0;
        r2[1] = (int16_t)r->y0;
        r2[2] = (int16_t)r->x1;
        r2[3] = (int16_t)r->y1;
    } else {
        int y = (int)dk_eng_FUN_1a4a_07e4(st, rec->class_mask_monster);
        r = &st->monster_spawn_rects[idx];
        r2[0] = (int16_t)r->x0;
        r2[1] = (int16_t)(y - 0x28);
        r2[2] = (int16_t)r->x1;
        r2[3] = (int16_t)(y + 3);
    }
    return dk_eng_FUN_2c5b_0000(r1, r2);
}

/* 1564:193a -- FUN_1564_193a.  Room-entry sweep: while
 * unk_6984 != 1, for each live party member standing in a room
 * with a zero +0x20 word, tests 17dc against (room - 1) and
 * replaces the room with the result of 16c7 on a hit.  Then
 * runs 157d and helpers' 1f9d:1a03. */
void dk_eng_FUN_1564_193a(dk_engine_state_t *st)
{
    int i;

    if (st->unk_6984 == 1)
        return;
    for (i = 0; i < 4; i++) {
        dk_char_record_t *rec = &st->party_records[i];

        if (rec_room(rec) != 0 && rec->hp_cur != 0 &&
            rec_i16_20(rec) == 0 &&
            dk_eng_FUN_1564_17dc(st, rec, rec_room(rec) - 1) != 0) {
            int16_t room = (int16_t)dk_eng_FUN_1564_16c7(
                st, rec, i, rec_room(rec) - 1);
            set_rec_room(rec, room);
        }
    }
    dk_eng_FUN_1564_157d(st);
    dk_eng_FUN_1f9d_1a03(st);
}

/* 1564:19c1 -- FUN_1564_19c1.  Reads party member `idx`'s
 * sprite position into *out1 and *out2. */
void dk_eng_FUN_1564_19c1(dk_engine_state_t *st, int idx,
                          unsigned int *out1, unsigned int *out2)
{
    if (idx < 0 || idx > 3) {
        *out1 = 0;
        *out2 = 0;
        return;
    }
    *out1 = st->party_records[idx].sprite_x;
    *out2 = st->party_records[idx].sprite_y;
}

/* 1564:1a6b -- FUN_1564_1a6b.  Sets party member `idx`'s sprite
 * position to (a, b). */
void dk_eng_FUN_1564_1a6b(dk_engine_state_t *st, int idx, uint8_t a,
                          uint8_t b)
{
    if (idx < 0 || idx > 3)
        return;
    st->party_records[idx].sprite_x = (uint8_t)a;
    st->party_records[idx].sprite_y = (uint8_t)b;
}

/* ------------------------------------------------------------------ */
/* Segment 22db: travel-particle scatter and behaviour.                */
/* ------------------------------------------------------------------ */

/* 22db:0003 -- FUN_22db_0003.  Scatters 20 travel particles
 * around (x, y) into the 4-u16 entries at DS:0x58C2: [0] =
 * random(5)+x-2, [1] = random(5)+y-2, [3] = -(random(10)+3),
 * [2] = random(13)-6.  The random calls happen in the order
 * 5, 5, 10, 13 per entry (the LCG state is deterministic). */
void dk_eng_FUN_22db_0003(dk_engine_state_t *st, int x, int y)
{
    int i;

    st->unk_58b8 = 1;
    for (i = 0; i < 20; i++) {
        uint8_t *e = &st->unk_58c2[i * 8];

        wr_u16(e + 0, (uint16_t)(eng_random(5) + x - 2));
        wr_u16(e + 2, (uint16_t)(eng_random(5) + y - 2));
        wr_u16(e + 6, (uint16_t)(-(eng_random(10) + 3)));
        wr_u16(e + 4, (uint16_t)(eng_random(13) - 6));
    }
}

/* 22db:016e -- FUN_22db_016e.  Reads the travel target
 * (unk_5896, unk_58b6) into *out1 and *out2. */
void dk_eng_FUN_22db_016e(dk_engine_state_t *st, uint16_t *out1,
                          uint16_t *out2)
{
    *out1 = st->unk_5896;
    *out2 = st->unk_58b6;
}

/* 22db:0185 -- FUN_22db_0185.  Sets the travel target
 * (unk_5896, unk_58b6) to (x, y). */
void dk_eng_FUN_22db_0185(dk_engine_state_t *st, int x, int y)
{
    st->unk_5896 = (uint16_t)x;
    st->unk_58b6 = (uint16_t)y;
}

/* 22db:019c -- FUN_22db_019c.  Reads the travel origin
 * (unk_5878, unk_5898) into *out1 and *out2. */
void dk_eng_FUN_22db_019c(dk_engine_state_t *st, uint16_t *out1,
                          uint16_t *out2)
{
    *out1 = st->unk_5878;
    *out2 = st->unk_5898;
}

/* 22db:01b3 -- FUN_22db_01b3.  Sets the travel origin
 * (unk_5878, unk_5898) to (x, y). */
void dk_eng_FUN_22db_01b3(dk_engine_state_t *st, int x, int y)
{
    st->unk_5878 = (uint16_t)x;
    st->unk_5898 = (uint16_t)y;
}

/* 22db:01ca -- FUN_22db_01ca.  Overlap test for the current
 * monster: builds the record's sprite rect and tests it with
 * combat's 191b:0dda (idx 4, faction 0, flag 0).  On a hit,
 * rec+0x5F = (return & 0xFF) + 0x80 -- note the disassembly
 * ADDS 0x80; the working decompile's "- 0x80" is wrong. */
void dk_eng_FUN_22db_01ca(dk_engine_state_t *st)
{
    dk_char_record_t *rec = current_monster(st);
    int16_t r[4];
    unsigned int ret;

    if (!rec)
        return;
    sprite_rect(rec, r);
    ret = dk_eng_FUN_191b_0dda(st, r, 4, 0, 0);
    if (ret != 0)
        set_rec_b5f(rec, (uint8_t)((ret & 0xFF) + 0x80));
}

/* 22db:0283 -- FUN_22db_0283.  Scatters up to 10 drift
 * particles for the current monster: d = rec[0x50] -
 * rec[0x51] (as unsigned bytes), clamped to 10; the first d
 * entries get (random(12)+5896-6, random(12)+58b6-6,
 * -(random(5)+2), random(2)==0 ? 0xFFFF : 1) and the rest get
 * 0 in unk_5822.  Sets unk_5964 = 1. */
void dk_eng_FUN_22db_0283(dk_engine_state_t *st)
{
    dk_char_record_t *rec = current_monster(st);
    int d;
    int i;

    if (!rec)
        return;
    d = (int)rec->unk_50 - (int)rec->hp_cur;
    if (d > 0) {
        if (d > 10)
            d = 10;
        st->unk_5964 = 1;
        for (i = 0; i < 10; i++) {
            if (i < d) {
                st->unk_584a[i] =
                    (uint16_t)(eng_random(12) + (int)st->unk_5896 - 6);
                st->unk_585e[i] =
                    (uint16_t)(eng_random(12) + (int)st->unk_58b6 - 6);
                st->unk_5836[i] = (uint16_t)(-(eng_random(5) + 2));
                st->unk_5822[i] = eng_random(2) == 0 ? 0xFFFF : 1;
            } else {
                st->unk_5822[i] = 0;
            }
        }
    }
}

/* 22db:033f -- FUN_22db_033f.  Clears the drift particles
 * (unk_5822[10] = 0) and unk_5964. */
void dk_eng_FUN_22db_033f(dk_engine_state_t *st)
{
    int i;

    for (i = 0; i < 10; i++)
        st->unk_5822[i] = 0;
    st->unk_5964 = 0;
}

/* 22db:053c -- FUN_22db_053c.  Travel-end handler for record
 * `rec`: tests the rect (580A-0x4F, 580C-0x12, 580A-0x31,
 * 580C+0xC) with 191b:0dda (idx 4, faction rec[0x3B], flag 1);
 * on a hit runs 1c82:0985 with the hit party record (index
 * guarded to < 4).  unk_598e = 0xFFFF unconditionally. */
void dk_eng_FUN_22db_053c(dk_engine_state_t *st, dk_char_record_t *rec)
{
    int16_t rect[4];
    unsigned int ret;

    rect[0] = (int16_t)((int)st->unk_580a - 0x4F);
    rect[1] = (int16_t)((int)st->unk_580c - 0x12);
    rect[2] = (int16_t)((int)st->unk_580a - 0x31);
    rect[3] = (int16_t)((int)st->unk_580c + 0xC);
    ret = dk_eng_FUN_191b_0dda(st, rect, 4, rec->class_mask_monster, 1);
    if (ret != 0 && (ret & 0xFF) < 4)
        dk_eng_FUN_1c82_0985(st, rec, &st->party_records[ret & 0xFF]);
    st->unk_598e = 0xFFFF;
}

/* 22db:05d7 -- FUN_22db_05d7.  Behaviour dispatch for record
 * `rec`: reads the behaviour table bytes at DS:0xD68+i and
 * DS:0xD66+i (i = rec[0x197] * 28, read via dgroup_ptr so a
 * large rec[0x197] reads past the unk_0d60 array faithfully),
 * derives unk_58bc (1/2/3/6/8 from the first byte when the
 * behaviour is < 0xE, else 6 when the second is 5, else 2), and
 * either sets unk_598e = 0xFFFF or stores the record's offset
 * from monster_records in unk_598e and starts travel via
 * 1e21:0798. */
void dk_eng_FUN_22db_05d7(dk_engine_state_t *st, dk_char_record_t *rec)
{
    int i = (int)rec_b197(rec) * 28;
    const uint8_t *p68 =
        dk_eng_dgroup_ptr_c(st, (uint16_t)(0xD68u + (uint16_t)i));
    const uint8_t *p66 =
        dk_eng_dgroup_ptr_c(st, (uint16_t)(0xD66u + (uint16_t)i));
    int v68 = p68 ? (int)(int8_t)*p68 : 0;
    int v66 = p66 ? (int)(int8_t)*p66 : 0;

    st->unk_58bc = 0xFFFF;
    st->unk_18d8 = 0;
    if ((int)rec_behaviour(rec) < 0xE) {
        if (v68 == 1 || v68 == 2 || v68 == 3 || v68 == 6 || v68 == 8) {
            st->unk_58bc = (uint16_t)v68;
        } else if (v66 == 5) {
            st->unk_58bc = 6;
        } else {
            st->unk_58bc = 2;
        }
    }
    if (st->unk_58bc == 0xFFFF) {
        st->unk_598e = 0xFFFF;
    } else {
        /* The record's element offset from monster_records; a
         * party record gives a negative value, wrapped to u16. */
        ptrdiff_t off = (const uint8_t *)rec -
                        (const uint8_t *)st->monster_records;
        st->unk_598e =
            (uint16_t)(off / (ptrdiff_t)sizeof(dk_char_record_t));
        dk_eng_FUN_1e21_0798(st, rec);
    }
}

/* 22db:0ae4 -- FUN_22db_0ae4.  Travel-bounds handler for the
 * current monster (limit `limit`): while rec[0x199] == 0 it
 * rolls random(4) (0 sets unk_5810 = 1), clears unk_5808 /
 * sets unk_5810 = 0xFFFF when unk_5812 < limit, and tests two
 * random(0x20) rolls against the limit; a random(0x1E) == 0
 * roll reloads rec[0x199] = random(0x14) + 1.  Otherwise
 * rec[0x199]-- (u8 wrap) and unk_5810/unk_5808 = 0. */
void dk_eng_FUN_22db_0ae4(dk_engine_state_t *st, int limit)
{
    dk_char_record_t *rec = current_monster(st);
    int r;

    if (!rec)
        return;
    if (rec_b199(rec) == 0) {
        if (eng_random(4) == 0)
            st->unk_5810 = 1;
        if ((int)st->unk_5812 < limit) {
            st->unk_5808 = 0;
            st->unk_5810 = 0xFFFF;
        }
        r = eng_random(0x20);
        if ((int)st->unk_5812 - r < limit)
            st->unk_5810 = 0xFFFF;
        r = eng_random(0x20);
        if (limit < r)
            st->unk_5810 = 1;
        if (eng_random(0x1E) == 0)
            rec->unk_194[5] = (uint8_t)(eng_random(0x14) + 1);
    } else {
        rec->unk_194[5] = (uint8_t)(rec_b199(rec) - 1);
        st->unk_5810 = 0;
        st->unk_5808 = 0;
    }
}

/* 22db:0b8c -- FUN_22db_0b8c.  Travel-drift handler for the
 * current monster (limit `limit`): when rec[0x199] == 0 and
 * unk_5812 <= limit, unk_5808 = -(random(10)+4) and
 * unk_5810 = 1, and a random(10) == 0 roll sets rec[0x199] =
 * random(0x1E).  Otherwise rec[0x199]-- (u8 wrap) and
 * unk_5810/unk_5808 = 0, with the same drift set when the
 * counter reaches 0. */
void dk_eng_FUN_22db_0b8c(dk_engine_state_t *st, int limit)
{
    dk_char_record_t *rec = current_monster(st);

    if (!rec)
        return;
    if (rec_b199(rec) == 0) {
        if ((int)st->unk_5812 <= limit) {
            st->unk_5808 = (uint16_t)(-(eng_random(10) + 4));
            st->unk_5810 = 1;
            if (eng_random(10) == 0)
                rec->unk_194[5] = (uint8_t)eng_random(0x1E);
        }
    } else {
        rec->unk_194[5] = (uint8_t)(rec_b199(rec) - 1);
        st->unk_5810 = 0;
        st->unk_5808 = 0;
        if (rec_b199(rec) == 0) {
            st->unk_5808 = (uint16_t)(-(eng_random(10) + 4));
            st->unk_5810 = 1;
        }
    }
}

/* 22db:0d8a -- FUN_22db_0d8a.  Scatter drift for the travel
 * particles: when unk_599a == 0, plays song 0xB first.  For
 * each of 16 u16 entries a[i] at DS:0x5878+i*2 and b[i] at
 * DS:0x5898+i*2: a[i] += (i even ? -(2*i + unk_599a) :
 * +(2*i + unk_599a)), b[i] += -2*i (u16 wrap arithmetic). */
void dk_eng_FUN_22db_0d8a(dk_engine_state_t *st)
{
    int i;

    if (st->unk_599a == 0)
        dk_sound_play_song(st, 0xB);
    for (i = 0; i < 16; i++) {
        uint8_t *a = dk_eng_dgroup_ptr(st, 0x5878 + i * 2);
        uint8_t *b = dk_eng_dgroup_ptr(st, 0x5898 + i * 2);
        uint16_t av = a ? rd_u16(a) : 0;
        uint16_t bv = b ? rd_u16(b) : 0;

        if ((i & 1) == 0)
            av = (uint16_t)(av - (uint16_t)(2 * i + (int)st->unk_599a));
        else
            av = (uint16_t)(av + (uint16_t)(2 * i + (int)st->unk_599a));
        bv = (uint16_t)(bv - (uint16_t)(2 * i));
        if (a)
            wr_u16(a, av);
        if (b)
            wr_u16(b, bv);
    }
}

/* 22db:14e9 -- FUN_22db_14e9.  One-byte tail entry (14e8 is a
 * bare ret): presents the frame via 2b66:00e6.  This is the
 * 0d1e interior loop's only present, after 10f5 has drawn the
 * deployed sprites; it was a no-op main_stubs entry until
 * Which is why the party sprites never reached the
 * display in real flow.  World owns segment 22db, so the real
 * definition lives here and shadows the stub archive entry. */
void dk_eng_FUN_22db_14e9(dk_engine_state_t *st)
{
    (void)st;
    dk_eng_FUN_2b66_00e6();
}

/* ------------------------------------------------------------------ */
/* Segment 1e21: travel steps and the intro screen.                    */
/* ------------------------------------------------------------------ */

/* 1e21:04e9 -- FUN_1e21_04e9.  Travel animation step for record
 * `rec`: advances (580A, 580C) by (delta_58be, delta_58c0) and
 * draws three lines on each side from the old position to the
 * new one (colours 0xB, 9, 9; the outer lines are offset by
 * -1/+1 on the start x).  The left side is drawn only when
 * `flag` == 0.  The half-width comes from helpers' 1f9d:0443
 * out2.  Increments unk_5962; at 4, ends travel via
 * 22db:053c and scatters particles via 22db:0003. */
void dk_eng_FUN_1e21_04e9(dk_engine_state_t *st, dk_char_record_t *rec,
                          int flag)
{
    int o1, o2, o3;
    int half;
    int old_y;
    int x_right, x_left;

    dk_eng_FUN_1f9d_0443(st, rec, &o1, &o2, &o3);
    half = o2;
    old_y = (int)st->unk_580c;
    x_right = (int)st->unk_580a + half;
    x_left = (int)st->unk_580a - half;
    st->unk_580a = (uint16_t)((int)st->unk_580a + (int)st->delta_58be);
    st->unk_580c = (uint16_t)((int)st->unk_580c + (int)st->delta_58c0);
    if (flag == 0) {
        int x_end = (int)st->unk_580a - half;
        dk_eng_FUN_2cf6_0004(x_left, old_y, x_end, (int)st->unk_580c, 0xB);
        dk_eng_FUN_2cf6_0004(x_left - 1, old_y, x_end, (int)st->unk_580c,
                             9);
        dk_eng_FUN_2cf6_0004(x_left + 1, old_y, x_end, (int)st->unk_580c,
                             9);
    }
    {
        int x_end = (int)st->unk_580a + half;
        dk_eng_FUN_2cf6_0004(x_right, old_y, x_end, (int)st->unk_580c,
                             0xB);
        dk_eng_FUN_2cf6_0004(x_right - 1, old_y, x_end,
                             (int)st->unk_580c, 9);
        dk_eng_FUN_2cf6_0004(x_right + 1, old_y, x_end,
                             (int)st->unk_580c, 9);
    }
    st->unk_5962 = (uint16_t)(st->unk_5962 + 1);
    if (st->unk_5962 == 4) {
        dk_eng_FUN_22db_053c(st, rec);
        dk_eng_FUN_22db_0003(st, (int)st->unk_580a, (int)st->unk_580c);
    }
}

/* 1e21:0605 -- FUN_1e21_0605.  Travel animation step for
 * record `rec`: draws a random-walk line trail from the
 * record's position (unk_1956 == -1: sprite_x+0x40,
 * sprite_y+3; else 5896 + 1f9d:0443 out2, 58B6 + out3),
 * advancing unk_5962*2 steps (each: r = random(9) +
 * (delta_58be>>1) + x, x2 = r-4, y2 = (delta_58c0>>1) + y,
 * lines (x,y)->(x2,y2) colour 0xB and (x+1,y)->(r-3,y2)
 * colour 9), then four tail lines to (x2-/+4, y2+7).
 * Increments unk_5962; at 4, stores the end position in
 * 580A/580C and ends travel via 22db:053c/0003. */
void dk_eng_FUN_1e21_0605(dk_engine_state_t *st, dk_char_record_t *rec)
{
    int o1, o2, o3;
    int x, y;
    int steps;
    int i;

    dk_eng_FUN_1f9d_0443(st, rec, &o1, &o2, &o3);
    if (st->unk_1956 == 0xFFFF) {
        x = (int)rec->sprite_x + 0x40;
        y = (int)rec->sprite_y + 3;
    } else {
        x = o2 + (int)st->unk_5896;
        y = o3 + (int)st->unk_58b6;
    }
    st->unk_5962 = (uint16_t)(st->unk_5962 + 1);
    steps = (int)st->unk_5962 * 2;
    for (i = 0; i < steps; i++) {
        int r = eng_random(9) + ((int)st->delta_58be >> 1) + x;
        int x2 = r - 4;
        int y2 = ((int)st->delta_58c0 >> 1) + y;

        dk_eng_FUN_2cf6_0004(x, y, x2, y2, 0xB);
        dk_eng_FUN_2cf6_0004(x + 1, y, r - 3, y2, 9);
        x = x2;
        y = y2;
    }
    dk_eng_FUN_2cf6_0004(x, y, x - 4, y + 7, 0xB);
    dk_eng_FUN_2cf6_0004(x + 1, y, x - 4, y + 7, 9);
    dk_eng_FUN_2cf6_0004(x, y, x + 4, y + 7, 0xB);
    dk_eng_FUN_2cf6_0004(x + 1, y, x + 4, y + 7, 9);
    if (st->unk_5962 == 4) {
        st->unk_580a = (uint16_t)x;
        st->unk_580c = (uint16_t)y;
        dk_eng_FUN_22db_053c(st, rec);
        dk_eng_FUN_22db_0003(st, (int)st->unk_580a, (int)st->unk_580c);
    }
}

/* 1e21:0798 -- FUN_1e21_0798.  Travel setup for record `rec`:
 * sets the travel start (580A, 580C) (unk_1956 == -1:
 * sprite_x+0x40, sprite_y + 1f9d:0443 out3 + 3; else 5896,
 * out3 + 58B6) and the signed deltas (delta_58be =
 * (5802-580A)>>2, delta_58c0 = (5806-580C)>>2, arithmetic
 * shift on the wrapped 16-bit difference), resets unk_5962
 * and plays a random song (random(4)+0x1C). */
void dk_eng_FUN_1e21_0798(dk_engine_state_t *st, dk_char_record_t *rec)
{
    int o1, o2, o3;

    dk_eng_FUN_1f9d_0443(st, rec, &o1, &o2, &o3);
    if (st->unk_1956 == 0xFFFF) {
        st->unk_580a = (uint16_t)((int)rec->sprite_x + 0x40);
        st->unk_580c = (uint16_t)((int)rec->sprite_y + o3 + 3);
    } else {
        st->unk_580a = st->unk_5896;
        st->unk_580c = (uint16_t)(o3 + (int)st->unk_58b6);
    }
    st->delta_58be = sar2_diff(st->unk_5802, st->unk_580a);
    st->delta_58c0 = sar2_diff(st->unk_5806, st->unk_580c);
    st->unk_5962 = 0;
    dk_sound_play_song(st, eng_random(4) + 0x1C);
}

/* 1e21:08c1 -- FUN_1e21_08c1.  Sprite blit for record `rec` at
 * direction `dir`: resolves the sprite frame from the
 * behaviour table at DS:0x1828 (a far pointer per behaviour;
 * behaviour >= 6 reads past the 6-entry table, and a
 * non-DGROUP far pointer returns early) and the frame list,
 * then for each of 8 directions blits the sprite at
 * (dir_x[d]*dir + sprite_x + 0x40 - (width>>1),
 * dir_y[d]*dir + sprite_y + 3) via 2ca0:0190, after clipping
 * the destination rect with 1e21:0841/0881. */
void dk_eng_FUN_1e21_08c1(dk_engine_state_t *st, dk_char_record_t *rec,
                          int dir)
{
    const uint8_t *tfp;
    const uint8_t *table;
    const uint8_t *spr;
    dk_farptr_t table_fp;
    uint16_t entry;
    uint16_t sprite;
    dk_farptr_t shape;
    int w = 0;
    uint16_t h = 0;
    int d;

    tfp = dk_eng_dgroup_ptr_c(st, (uint16_t)(0x1828u +
                                             (uint16_t)rec_behaviour(rec) * 4u));
    if (!tfp)
        return;
    table_fp.offset = rd_u16(tfp);
    table_fp.segment = rd_u16(tfp + 2);
    table = dk_eng_farptr(st, table_fp);
    if (!table)
        return;
    entry = frame_list_entry(st, rec);
    spr = dk_eng_dgroup_ptr_c(st, (uint16_t)(table_fp.offset +
                                             (uint16_t)entry * 2u));
    sprite = spr ? rd_u16(spr) : 0;
    shape = dk_eng_FUN_1f9d_000b(st, rec);
    dk_eng_FUN_2d8c_0085(st, (int)sprite, shape, &w, &h);
    for (d = 0; d < 8; d++) {
        int x = (int)dir_table_x(st, d) * dir + (int)rec->sprite_x +
                0x40 - (w >> 1);
        int y = (int)dir_table_y(st, d) * dir + (int)rec->sprite_y + 3;
        int a1, w2, i6, i7, y1, y2;

        if (d < 4) {
            a1 = x;
            w2 = w >> 1;
            i6 = d + 1;
            i7 = d;
        } else {
            a1 = (w >> 1) + x;
            i6 = 8 - d;
            i7 = 7 - d;
            w2 = w;
        }
        y1 = y - ((int)h >> 2) * i7;
        y2 = y - ((int)h >> 2) * i6;
        w2 += x;
        dk_eng_FUN_1e21_0841(st, a1, w2);
        dk_eng_FUN_1e21_0881(st, y2, y1);
        dk_eng_FUN_2ca0_0190((int)sprite, x, y, st->frame_buffer_ptr,
                             shape);
    }
}

/* Load one BPE-compressed chunk of the file named by
 * st->filename_table_ptr entry 0 (the table is installed by the
 * loader; its entries are DGROUP far pointers to filename
 * strings).  Returns a malloc'd decoded buffer, or NULL. */
/* Resolve filename-table entry `idx` to its name, bounded:
 * the entry itself must lie inside DGROUP (before the stack
 * alias) and the name must be NUL-terminated inside the state
 * allocation.  The unbounded form read the entry and then
 * strcmp'd the name past the allocation for a corrupt table
 * pointer near the DGROUP end. */
static const char *table_entry_name(dk_engine_state_t *st, int idx)
{
    size_t off;
    dk_farptr_t name_fp;
    if (!st || idx < 0 ||
        st->filename_table_ptr.segment != DK_DGROUP_SEG)
        return NULL;
    off = (size_t)st->filename_table_ptr.offset + (size_t)idx * 4u;
    if (off + 4u > DK_ENGINE_STACK_ALIAS)
        return NULL;
    memcpy(&name_fp, (const uint8_t *)st + off, sizeof(name_fp));
    return dk_eng_farptr_cstr(st, name_fp);
}

static uint8_t *load_table_chunk(dk_engine_state_t *st, const char *game_dir,
                                 int chunk, size_t *len_out)
{
    const char *name;
    int i;

    name = table_entry_name(st, 0);
    if (!name)
        return NULL;
    /* The table names the same files as dk_filenames[] (entry 0 is
     * "gardevga.6c1"); resolve the index and reuse load_file_chunk.
     * Fall back to loading by name when it is not in the table. */
    for (i = 0; i < (int)DK_FILENAME_COUNT; i++) {
        if (strcmp(name, dk_filenames[i]) == 0)
            return load_file_chunk(game_dir, i, chunk, len_out);
    }
    {
        uint8_t *file;
        size_t file_len = 0;
        uint8_t *decoded;

        file = load_game_file(game_dir, name, &file_len);
        if (!file)
            return NULL;
        decoded = bpe_container_decode_chunk(file, file_len, chunk,
                                             len_out, NULL);
        free(file);
        return decoded;
    }
}

/* 1e21:0c21 -- FUN_1e21_0c21.  The code-entry screen: reads up
 * to six scancodes (a repeated scancode is stored once), shows
 * the `heap` frame with the chunk-1 overlay (2d99:01c0) on a
 * 30000->0x100 countdown, validates the six scancodes against
 * the 36-entry table at DS:0x0CFD (index < 0x1A -> 'A'+index,
 * else index+0x16; the converted values are discarded), then
 * waits for input (unk_3544, a scancode, a direction bit, or
 * button 2).  The four stored words (30000, 0x6F, 0x33, 1)
 * are locals, NOT arguments to inventory_enter_save (the
 * decompile's call is a phantom).  The empty loop over the six
 * characters when unk_3544 == 0 is in the shipped binary. */
void dk_eng_FUN_1e21_0c21(dk_engine_state_t *st, const char *game_dir,
                          uint8_t *heap)
{
    int countdown = 30000;
    int code[6] = {0, 0, 0, 0, 0, 0};
    int count = 0;
    int prev = 0;
    uint8_t *chunk1;
    size_t chunk1_len = 0;
    dk_farptr_t blob = {0, 0};

    dk_inventory_enter_save();
    chunk1 = load_table_chunk(st, game_dir, 1, &chunk1_len);
    dk_sound_stub_0585(0x3E, 0);
    st->pointer_state.last_scancode = 0;
    if (chunk1)
        blob = dk_eng_renderer_register_blob(chunk1, chunk1_len);
    while (countdown > 0x100) {
        int sc;
        /* The original's keyboard ISR fed last_scancode
         * during the countdown (that is how the code word was
         * typed); the port must pump or no key ever arrives. */
        dk_input_pump(st);
        if (world_modal_exit_requested()) {
            break; /* window close ends the countdown at once */
        }
        sc = (int)st->pointer_state.last_scancode;

        if (sc == 'C') {
            dk_eng_FUN_13ad_1137();
            sc = 0;
        }
        if (sc != 0 && sc != prev && count < 6) {
            code[count++] = sc;
            prev = sc;
        }
        /* Restore the saved frame into the draw buffer (the
         * port's screen page), not the platform framebuffer:
         * the scaled display list below draws into the draw
         * buffer, so restoring any other buffer lets the
         * large-scale frames accumulate. */
        if (heap)
            dk_eng_FUN_2cec_0008_len(dk_eng_renderer_draw_buffer(),
                                     65536, heap, 64000);
        countdown -= 600;
        if (countdown < 0x100) {
            countdown = 0x100;
            if (st->sound_mode == 0x4D41 &&
                (uint8_t)st->unk_1b0a == 0) {
                dk_sound_play_song(st, 0xB);
                dk_eng_FUN_2aac_000b(0x7F, 0, 0x2000);
            }
        }
        dk_eng_FUN_2d99_01c0(st, 0, 0x6F, 0x33, blob, countdown);
        dk_eng_FUN_2b66_00e6();
    }
    if (chunk1) {
        dk_eng_renderer_unregister_blob(blob);
        free(chunk1);
    }
    {
        int i, j;

        for (i = 0; i < 6; i++) {
            for (j = 0; j < 36; j++) {
                if (code[i] == (int)st->unk_0cfd[j]) {
                    if (j < 0x1A)
                        code[i] = j + 'A';
                    else
                        code[i] = j + 0x16;
                    break;
                }
            }
        }
    }
    /* The shipped code tests unk_3544 and runs an empty loop
     * over the six characters; it has no effect. */
    if (st->unk_3544 == 0) {
        int i;

        for (i = 0; i < 6; i++) {
        }
    }
    /* Wait for input: unk_3544 (read once), a scancode, a
     * direction bit, or button 2.  Pump inside the
     * wait -- without it this loop could never observe input
     * (the ISR that updated these fields in the original does
     * not exist in the port), so letting the intro finish
     * without pressing a key, or starting with the DRK intro
     * flag off, hung forever.  The headless auto-input Return
     * tap now also reaches this wait. */
    {
        int c = (int)st->unk_3544;

        do {
            if (world_modal_exit_requested())
                break;
            if (c != 0 || st->pointer_state.last_scancode != 0)
                break;
            c = (int)st->pointer_state.dir_bits;
            if (c == 0 && st->pointer_state.buttons_b == 0)
                dk_input_pump(st);
        } while (st->pointer_state.buttons_b == 0 &&
                 !world_modal_exit_requested());
    }
    if (world_modal_exit_requested())
        return; /* closed: no song restart, no F9 toggle */
    if (st->sound_mode == 0x4D41 && (uint8_t)st->unk_1b0a == 0)
        dk_eng_FUN_2aac_000b(0, 0, 0x8000);
    if (st->pointer_state.last_scancode == 'C')
        dk_eng_FUN_13ad_1137();
}

/* 1e21:139c -- FUN_1e21_139c.  The intro screen: loads the
 * gardevga chunks (0 = logo, 2 = intro sprites; chunk 1 is
 * loaded by 0c21), runs the star-field and scrolling display,
 * then calls 0c21 with the saved frame.  The visible-page
 * writes collapse to the frame buffer in the port, and the
 * frame-buffer/visible-page swap at the end is a no-op. */
void dk_eng_FUN_1e21_139c(dk_engine_state_t *st, const char *game_dir)
{
    uint8_t *chunk0;
    size_t chunk0_len = 0;
    uint8_t *chunk2;
    size_t chunk2_len = 0;
    uint8_t *heap;
    dk_farptr_t blob0 = {0, 0};
    dk_farptr_t blob2 = {0, 0};
    int y = 0xC3;
    int shift = 0x80;
    int i;

    /* The intro drives screens/renderer helpers that install
     * the font through the attached screens state (the no-state
     * 073f form); attach this state so they cannot read a
     * different, already-returned one. */
    dk_eng_screens_attach_state(st);
    dk_eng_FUN_2b66_00d6();
    dk_eng_FUN_2b66_00e6();
    dk_eng_FUN_2b66_00d6();
    chunk0 = load_table_chunk(st, game_dir, 0, &chunk0_len);
    dk_eng_FUN_1055_0f53(st, table_entry_name(st, 25));
    dk_eng_FUN_1a4a_0461((const uint8_t *)st->sprintf_buf,
                         (uint8_t *)st->unk_54f2, 0x300);
    if (chunk0)
        blob0 = dk_eng_renderer_register_blob(chunk0, chunk0_len);
    dk_eng_FUN_2ca0_0190(0, 0, 0x6E, st->frame_buffer_ptr, blob0);
    dk_eng_FUN_2ca0_0190(1, 0, 199, st->frame_buffer_ptr, blob0);
    if (chunk0) {
        dk_eng_renderer_unregister_blob(blob0);
        free(chunk0);
    }
    heap = (uint8_t *)malloc(64000);
    if (heap)
        dk_eng_FUN_2cec_0008_len(heap, 64000,
                                     dk_eng_renderer_draw_buffer(),
                                     65536);
    dk_eng_FUN_2ca0_016a(0, 0x13F);
    dk_eng_FUN_2ca0_017d(0, 0xC2);
    dk_eng_FUN_11dc_073f(st, 0xB);
    chunk2 = load_table_chunk(st, game_dir, 2, &chunk2_len);
    st->pointer_state.last_scancode = 0;
    if (heap)
        dk_eng_FUN_2cec_0008_len(dk_eng_renderer_draw_buffer(),
                                     65536, heap, 64000);
    dk_sound_stub_0585(0x25, 0);
    dk_eng_FUN_1e21_001a(st, 0x100, 0);
    dk_eng_FUN_2ca0_017d(0, 0xBE);
    dk_sound_stub_0585(0x2A, 0);
    if (chunk2)
        blob2 = dk_eng_renderer_register_blob(chunk2, chunk2_len);
    while (shift != 0) {
        if (heap)
            dk_eng_FUN_2cec_0008_len(dk_eng_renderer_draw_buffer(),
                                     65536, heap, 64000);
        shift >>= 1;
        dk_eng_FUN_2ca0_0190(0, 0x32, shift + y, st->frame_buffer_ptr,
                             blob2);
        dk_eng_FUN_2b66_00e6();
        /* Passive pump (see main.h).  The scroll
         * loops previously never pumped, so a key/click/stick
         * press during the ~86 presents was only seen at the
         * 0c21 wait -- and a press+release was lost entirely.
         * Passive delivery sees it at once without shifting
         * the headless auto-input schedule (a regular pump
         * here would inject Return taps into the scroll and
         * move the pump-72 F2 tap out of the drive dialogue). */
        dk_input_pump_passive(st);
        if (st->pointer_state.last_scancode == 'C')
            dk_eng_FUN_13ad_1137();
        else
            (void)dk_lcg_rand();
    }
    if (heap)
        dk_eng_FUN_2cec_0008_len(dk_eng_renderer_draw_buffer(),
                                     65536, heap, 64000);
    y = 0x40;
    for (i = 0; i < 13; i++) {
        int j;

        if (st->unk_3544 == 0) {
            for (j = 0; j < 5; j++) {
                int a, b;

                dk_input_pump_passive(st); /* Above */
                (void)dk_lcg_rand();
                if (st->pointer_state.last_scancode != 0 ||
                    st->pointer_state.dir_bits != 0 ||
                    st->pointer_state.buttons_b != 0) {
                    j = 5;
                    st->unk_3544 = 1;
                }
                if (heap)
                    dk_eng_FUN_2cec_0008_len(dk_eng_renderer_draw_buffer(),
                                     65536, heap, 64000);
                a = eng_random(0x51);
                b = eng_random(8) + y;
                dk_eng_FUN_1e21_0256(st, 0xD1, 0x44, 0x9C, b, 1, 0,
                                     0x10);
                dk_eng_FUN_1e21_0256(st, 0xE5, 0x43, 0x9C, b + 8, 1, 0,
                                     0x10);
                dk_eng_FUN_1e21_0256(st, a + 0x40, b, a + 0x40, b, 1, 1,
                                     1);
                dk_eng_FUN_2b66_00e6();
                if (st->pointer_state.last_scancode == 'C')
                    dk_eng_FUN_13ad_1137();
            }
        }
        dk_input_pump_passive(st); /* Above */
        if (heap)
            dk_eng_FUN_2cec_0008_len(dk_eng_renderer_draw_buffer(),
                                     65536, heap, 64000);
        dk_eng_FUN_1e21_117e(st, i, y);
        if (heap)
            dk_eng_FUN_2cec_0008_len(heap, 64000,
                                     dk_eng_renderer_draw_buffer(),
                                     65536);
        dk_eng_FUN_2b66_00e6();
        y += 9;
    }
    if (heap)
        dk_eng_FUN_2cec_0008_len(dk_eng_renderer_draw_buffer(),
                                     65536, heap, 64000);
    dk_eng_FUN_1e21_0c21(st, game_dir, heap);
    if (chunk2) {
        dk_eng_renderer_unregister_blob(blob2);
        free(chunk2);
    }
    free(heap);
    st->unk_0cd6 = 1;
    /* Delay loop: counts l6 to 0x45C0 with l4 counting the
     * 0xFFFE->0xFFFF wraps (l4 < 4 keeps it going); exits
     * early on unk_3544 == 1 or any input.  Ported literally;
     * the state fields are re-read each iteration. */
    {
        uint16_t l4 = 0;
        uint16_t l6;

        for (l6 = 0; (l4 < 4 || (l4 == 4 && l6 < 0x45C0)); l6++) {
            if (st->unk_3544 == 1 ||
                st->pointer_state.last_scancode != 0 ||
                st->pointer_state.dir_bits != 0 ||
                st->pointer_state.buttons_b != 0) {
                l4 = 4;
                l6 = 0x45C0;
            }
            l4 += (0xFFFE < l6) ? 1 : 0;
        }
    }
    dk_eng_FUN_1e21_11ec(st, game_dir);
    dk_eng_FUN_1e21_00ca(st, 0x100, 0);
    /* The original swaps frame_buffer_ptr to the visible
     * page, clears it (2b66:00d6) and restores the pointer:
     * the draw buffer keeps the interface image 11ec just
     * blitted, the screen goes black.  Clearing the draw
     * target here erased the bottom interface (spell bar,
     * message frame, action grid) for the whole session. */
    dk_eng_renderer_clear_visible_page();
    dk_eng_FUN_2b66_015f(st->unk_54f2, 0, 0x100);
}
