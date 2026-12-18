/* renderer_internal.h -- shared internals for the Drakkhen engine renderer.
 *
 * Stage 2b part 2. Private to port/src/engine/renderer/; nothing here is
 * part of the public renderer API (see renderer.h). The renderer is split
 * into two translation units (renderer.c: primitives, buffers, text,
 * palette, presents, polygon fill, display lists, overlay, 2998 scene
 * support; renderer_game.c: the 40 CSV game functions) because the single
 * file would run past ~3000 lines; see NOTES.md.
 *
 * Conventions: C11, -Wall -Wextra -Werror. DGROUP access ONLY through
 * named fields of dk_engine_state_t; never raw offsets, never a second
 * copy of a global. Original quirks/bugs are preserved faithfully and
 * marked with a comment.
 */
#ifndef DRAKKHEN_ENGINE_RENDERER_INTERNAL_H
#define DRAKKHEN_ENGINE_RENDERER_INTERNAL_H

#include <stdbool.h>
#include <stdint.h>
#include "drakkhen/types.h"
#include "engine_state.h"

/* Size of the renderer-owned buffers (draw, second, saved page). The
 * original's framebuffer segment is 64 KB; all primitives address it
 * with 16-bit offsets that wrap within the segment. Only the first
 * 64000 bytes (320x200) are displayed; the port allocates the full
 * 65536 so wrapped offsets stay in-bounds instead of corrupting the
 * heap (the original's farmalloc'd draw buffer was only 64000 bytes).
 * Present functions copy exactly 64000 bytes. */
#define DK_ENG_BUFFER_SIZE 65536u

/* ------------------------------------------------------------------ */
/* Little-endian field access                                         */
/* ------------------------------------------------------------------ */

/* The game data is little-endian; read/write it explicitly so the port
 * is correct on any host. */

static inline uint16_t dk_eng_read_u16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline int16_t dk_eng_read_i16(const uint8_t *p)
{
    return (int16_t)dk_eng_read_u16(p);
}

static inline void dk_eng_write_u16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

/* Read a far pointer (offset word, segment word) from 4 bytes. Used for
 * far-pointer arrays the header declares as byte arrays (e.g. the
 * per-character sprite tables in st->portrait_dest_ptr). */
static inline dk_farptr_t dk_eng_farptr_from_bytes(const uint8_t *p)
{
    dk_farptr_t fp;
    fp.offset = dk_eng_read_u16(p);
    fp.segment = dk_eng_read_u16(p + 2);
    return fp;
}

static inline void dk_eng_farptr_to_bytes(uint8_t *p, dk_farptr_t fp)
{
    dk_eng_write_u16(p, fp.offset);
    dk_eng_write_u16(p + 2, fp.segment);
}

/* ------------------------------------------------------------------ */
/* Retrace pacing (2b66:00bd)                                          */
/* ------------------------------------------------------------------ */

/* The original sets VGA mode 13h (2b66:0009 stores 0x13 and calls
 * int 10h) and 00bd polls port 0x3DA bit 3 until vertical retrace
 * starts, so a wait ends at the next retrace boundary: mode 13h
 * refreshes at 70.086 Hz, period 14.268 ms.  The port previously
 * slept a flat 17 ms after the frame's work (~59 Hz before sleep
 * overshoot, work time added on top), so every retrace-paced loop
 * (0ff8 top loop, 0d1e interior, 1448 zone entry, palette fades)
 * ran measurably slower than the original and drifted in phase.
 * Stage 2l: waits are aligned to a fixed deadline grid instead --
 * work shorter than one period is absorbed, sleep overshoot is
 * compensated by the next wait, and a stale or far-future deadline
 * (long pause, headless fast-forward, tick wrap) resyncs to now
 * rather than bursting or sleeping for a huge interval.
 * Stage 2r: work that overruns by up to one extra period ends at
 * the next grid boundary, as the original's 0x3DA poll did --
 * previously any overrun resynced to now + period, so 20 ms of
 * work cost a 34.3 ms period instead of the hardware's 28.5 ms
 * (two periods, one missed boundary).  A longer overrun is a
 * pause, not a missed boundary, and still resyncs. */
#define DK_RETRACE_PERIOD_US 14268u

static inline uint64_t dk_retrace_deadline_us(uint64_t prev_deadline_us,
                                              uint64_t now_us)
{
    uint64_t deadline_us;
    if (prev_deadline_us == 0 ||
        prev_deadline_us > now_us + DK_RETRACE_PERIOD_US ||
        now_us > prev_deadline_us + 2u * DK_RETRACE_PERIOD_US)
        return now_us + DK_RETRACE_PERIOD_US;
    deadline_us = prev_deadline_us + DK_RETRACE_PERIOD_US;
    if (deadline_us <= now_us)
        deadline_us += DK_RETRACE_PERIOD_US;
    return deadline_us;
}

/* ------------------------------------------------------------------ */
/* RNG wrapper (2429:000f, unassigned in the subsystem CSV)           */
/* ------------------------------------------------------------------ */

/* FUN_2429_000f: n < 1 ? 0 : dk_lcg_rand() % n. The engine never seeds
 * its RNG (see RNG_SEEDING.md), so the sequence is fixed. Defined in
 * renderer.c; shared by the game functions. The helpers workstream may
 * canonicalise this as a public dk_rand() later; until then the
 * renderer owns this three-line wrapper internally. */
int dk_eng_rand_n(int n);

/* The game directory installed by dk_eng_renderer_set_game_dir
 * (renderer.c); the 2951:01f6 chunk loader resolves filenames
 * against it.  Never NULL (empty string when unset). */
const char *dk_eng_renderer_game_dir(void);

/* ------------------------------------------------------------------ */
/* Overlay internals (2ac6) -- state lives in renderer.c              */
/* ------------------------------------------------------------------ */

/* True when the present-callback dance is installed (FUN_2ac6_02be) and
 * the overlay is active, i.e. present_all must run the pre/post
 * pointer dance. */
bool dk_eng_overlay_dance_active(const dk_engine_state_t *st);

/* The pre-present callback (FUN_2ac6_02ED): capture the background
 * under the pointer from the draw buffer and draw the pointer sprite
 * into the draw buffer. */
void dk_eng_overlay_pre_present(dk_engine_state_t *st);

/* The post-present callback (FUN_2ac6_0300): erase the pointer sprite
 * from the draw buffer; if the pointer moved, capture the background
 * from the visible page and redraw the sprite there. */
void dk_eng_overlay_post_present(dk_engine_state_t *st);

/* ------------------------------------------------------------------ */
/* View-struct mirror (world-owned type, mirrored here)               */
/* ------------------------------------------------------------------ */

/* dk_rend_view_t mirrors world.h's dk_view_struct_t byte for byte
 * (200 bytes; same field offsets, verified by the asserts below).
 * This header does not include ../world/world.h: the duplicate
 * 1564/1e21 declarations across the two headers keep them apart,
 * so the mirror is retained deliberately (Stage 30C: world.h's
 * signatures are no longer placeholders, but deleting the mirror
 * remains unverified and out of scope).  The mirror is safe only
 * because the layout is asserted here and in world.h; the two
 * structs must stay in lockstep. */
typedef struct {
    int16_t points[32][2]; /* +0x00: 32 (x, y) points, int16 each */
    uint8_t flags[32];     /* +0x80: one flag byte per point */
    uint16_t unk_a0;       /* +0xA0: nonzero means "has data" */
    uint16_t unk_a2;       /* +0xA2: nonzero means "has data" */
    uint16_t point_count;  /* +0xA4: number of points */
    uint16_t unk_a6;       /* +0xA6: unknown */
    int16_t origin_x;      /* +0xA8: view origin X (world coords) */
    int16_t origin_y;      /* +0xAA: view origin Y (world coords) */
    uint16_t unk_ac;       /* +0xAC: nonzero selects the 0531 path */
    uint8_t tail[26];      /* +0xAE: unknown */
} dk_rend_view_t;

DK_STATIC_ASSERT(sizeof(dk_rend_view_t) == 200, "rend view is 200B");
DK_STATIC_ASSERT(offsetof(dk_rend_view_t, flags) == 0x80, "rend view flags");
DK_STATIC_ASSERT(offsetof(dk_rend_view_t, point_count) == 0xA4, "rend view count");
DK_STATIC_ASSERT(offsetof(dk_rend_view_t, origin_x) == 0xA8, "rend view orgx");
DK_STATIC_ASSERT(offsetof(dk_rend_view_t, origin_y) == 0xAA, "rend view orgy");
DK_STATIC_ASSERT(offsetof(dk_rend_view_t, unk_ac) == 0xAC, "rend view ac");

/* Mirror of world.h's dk_view_buffers_t (same layout, same order). */
typedef struct {
    int16_t *buf_a;           /* base+0x514 */
    int16_t *buf_b;           /* base+0x614 */
    uint8_t *flags;           /* base+0x714 */
    dk_rend_view_t *structs;  /* base+0x1F4 */
    uint8_t *out;             /* base+0x750 */
} dk_rend_view_buffers_t;

/* World-owned: returns the view block's five regions (world-owned
 * static storage; always available, zero-initialised). Declared
 * here with the mirror type; the definition lives in world.c. */
dk_rend_view_buffers_t dk_eng_view_buffers(void);

/* The 32-byte pattern table built by FUN_29f7_082c (world-owned
 * storage; defined in world.c). */
extern uint8_t dk_eng_view_pattern[32];

/* World-owned 29f7 view-pipeline functions the renderer calls
 * (signatures as in world.h, with dk_rend_view_t in place of
 * dk_view_struct_t -- see the mirror note above). */
void dk_eng_FUN_29f7_01f0(dk_engine_state_t *st, const int16_t *src,
                          int16_t *dst, int param_3, int param_4);
void dk_eng_FUN_29f7_02a4(dk_engine_state_t *st, const uint8_t *src,
                          dk_rend_view_t *dst);
void dk_eng_FUN_29f7_032e(dk_engine_state_t *st, dk_rend_view_t *view);
void dk_eng_FUN_29f7_03f5(dk_engine_state_t *st);
void dk_eng_FUN_29f7_0448(dk_engine_state_t *st, dk_rend_view_t *view);
void dk_eng_FUN_29f7_0580(dk_engine_state_t *st);
void dk_eng_FUN_29f7_05d5(dk_engine_state_t *st);
void dk_eng_FUN_29f7_05fc(dk_engine_state_t *st, int shape_id);
void dk_eng_FUN_29f7_06fb(dk_engine_state_t *st);
void dk_eng_FUN_29f7_082c(dk_engine_state_t *st);
void dk_eng_FUN_29f7_09bc(dk_engine_state_t *st);

/* ------------------------------------------------------------------ */
/* 2998 scene support shared between renderer.c / renderer_game.c    */
/* ------------------------------------------------------------------ */

/* 2998:00aa -- polygon-fill driver for one view struct. */
void dk_eng_FUN_2998_00aa(dk_engine_state_t *st, dk_rend_view_t *view);

/* 2998:0168 -- draw one quad from the installed quad table. */
void dk_eng_FUN_2998_0168(dk_engine_state_t *st, int idx);

/* 2998:0062 / 0082 -- polygon fill of the current view buffers:
 * 0062 fills with the installed quad colour (the 0168 shade byte),
 * 0082 with the shape colour byte unk_e4[5] XOR the 00aa
 * shade byte (Stage 2f). Both read
 * the point count from save_globals (DAT_2645_0288). */
void dk_eng_FUN_2998_0062(dk_engine_state_t *st);
void dk_eng_FUN_2998_0082(dk_engine_state_t *st);

/* ------------------------------------------------------------------ */
/* Small DGROUP / record field helpers (no named field exists)        */
/* ------------------------------------------------------------------ */

/* Read/write a u16/i16 at a raw DGROUP offset (world.c uses the
 * same dk_eng_dgroup_ptr() pattern for its sprite_timer at 0x57FA).
 * Only for regions engine_state.h leaves unnamed; named fields are
 * always used where they exist. */
static inline uint16_t dk_eng_rd_u16(const dk_engine_state_t *st,
                                     uint16_t off)
{
    const uint8_t *p =
        (const uint8_t *)dk_eng_dgroup_ptr_c(st, off);
    return p ? dk_eng_read_u16(p) : 0;
}

static inline int16_t dk_eng_rd_i16(const dk_engine_state_t *st,
                                    uint16_t off)
{
    return (int16_t)dk_eng_rd_u16(st, off);
}

static inline void dk_eng_wr_u16(dk_engine_state_t *st, uint16_t off,
                                 uint16_t v)
{
    uint8_t *p = (uint8_t *)dk_eng_dgroup_ptr(st, off);
    if (p) dk_eng_write_u16(p, v);
}

/* The per-sprite animation timer table at DGROUP 0x57FA (int16 per
 * sprite id, the id being the record byte +0x4E). world.c's
 * sprite_timer()/set_sprite_timer() do the same thing. */
static inline int16_t dk_eng_sprite_timer(const dk_engine_state_t *st,
                                          int idx)
{
    return dk_eng_rd_i16(st, (uint16_t)(0x57FA + idx * 2));
}

static inline void dk_eng_set_sprite_timer(dk_engine_state_t *st,
                                           int idx, int16_t v)
{
    dk_eng_wr_u16(st, (uint16_t)(0x57FA + idx * 2), (uint16_t)v);
}

/* Read a little-endian i16/u16/byte out of a character record at a
 * byte offset (for the record's unnamed scratch fields, e.g. +0x1C
 * / +0x1E / +0x20 / +0x22). */
static inline int16_t dk_eng_rec_i16(const dk_char_record_t *rec,
                                     size_t off)
{
    return dk_eng_read_i16((const uint8_t *)rec + off);
}

static inline uint16_t dk_eng_rec_u16(const dk_char_record_t *rec,
                                      size_t off)
{
    return dk_eng_read_u16((const uint8_t *)rec + off);
}

static inline uint8_t dk_eng_rec_u8(const dk_char_record_t *rec,
                                    size_t off)
{
    return *((const uint8_t *)rec + off);
}

#endif /* DRAKKHEN_ENGINE_RENDERER_INTERNAL_H */
