/* world.h -- world subsystem: zones, movement, travel, view computation.
 *
 * Port of the 62 world functions of the Drakkhen engine (segments
 * 1564, 1e21, 1f9d, 22db, 29f7, 2d3d), per logs/engine_subsystems.csv.
 * Every function carries its original segment:offset in its comment.
 * Established names are kept (movement_handler, turning_handler,
 * view_code_compute); the rest are dk_eng_FUN_<seg>_<off>.
 *
 * Conventions (see port/src/engine/README.md):
 *   - DGROUP access only through named fields of dk_engine_state_t,
 *     passed as `dk_engine_state_t *st`.  Pure helpers (no DGROUP
 *     access) take no state parameter.
 *   - Far pointers become flat pointers.  A far pointer into DGROUP
 *     is resolved by the CALLER with dk_eng_farptr(); a far pointer
 *     into heap data (loaded files, the view buffers) is resolved
 *     with dk_eng_resolve_farptr() (below).
 *   - Original quirks and bugs are preserved and commented, except
 *     reads of uninitialized stack, which are replaced by a
 *     deterministic 0 (noted in NOTES.md).
 *
 * The view pipeline (29f7) works on three buffers in the 0x818-byte
 * heap block allocated by FUN_1055_0979 (main): point buffer A at
 * base+0x514 (DGROUP 0x4FBE), point buffer B at base+0x614 (DGROUP
 * 0x4FE2), the per-point flag bytes at base+0x714 (DGROUP 0x53CC),
 * plus the four 200-byte view structs at base+0x1F4 (DGROUP 0x4FCE)
 * and the line-output buffer at base+0x750 (DGROUP 0x4FB6).  The
 * pipeline stages are: 01f0 rotate, 032e clip, 06fb near-plane
 * clip, 03f5/0580 project, 0448 draw/scan.  Each stage appends a
 * copy of the first point after the last (closing the polygon).
 *
 * Heap pointers are meaningless in the port (engine_state.h: they
 * are "replaced by malloc'd buffers at the call site"), so the
 * world module owns the view block as a static buffer, and the
 * DGROUP far-pointer slots (0x4FBE, 0x4FE2, 0x53CC, 0x4FCE,
 * 0x4FB6) are NOT consulted -- they exist only to keep the struct
 * layout true.  The renderer reaches the same block through
 * dk_eng_view_buffers().  The shape data (base 0x4FC6/0x4FC8,
 * offset table 0x53C8) points into a loaded file; whoever loads
 * that file installs the flat pointers with
 * dk_eng_set_shape_data().
 */

#ifndef DRAKKHEN_ENGINE_WORLD_H
#define DRAKKHEN_ENGINE_WORLD_H

#include <stddef.h>
#include <stdint.h>

#include "drakkhen/records.h"
#include "drakkhen/types.h"
#include "drakkhen/world.h"
#include "engine_state.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ */
/* Shared types.                                                       */
/* ------------------------------------------------------------------ */

/* dk_view_struct_t -- one 200-byte (0xC8) view-data struct, as used
 * by FUN_29f7_0448/02a4/032e.  Four of them live in the view heap
 * block at DGROUP 0x4FCE + 200*k (k = 0..3), filled by
 * FUN_2998_00aa (renderer) and drawn by scene_draw_and_present.
 * Points are int16 pairs; flags are one byte per point.  The
 * layout needs no packing: every member is naturally aligned,
 * so sizeof is 200 either way (verified by the asserts below). */
typedef struct {
    int16_t points[32][2]; /* +0x00: 32 (x, y) points, int16 each */
    uint8_t flags[32];     /* +0x80: one flag byte per point */
    uint16_t unk_a0;       /* +0xA0: nonzero means "has data" (with +0xA2) */
    uint16_t unk_a2;       /* +0xA2: nonzero means "has data" (with +0xA0) */
    uint16_t point_count;  /* +0xA4: number of points in the list */
    uint16_t unk_a6;       /* +0xA6: unknown */
    int16_t origin_x;      /* +0xA8: view origin X (world coords) */
    int16_t origin_y;      /* +0xAA: view origin Y (world coords) */
    uint16_t unk_ac;       /* +0xAC: nonzero selects the 0531 sprite path */
    uint8_t tail[26];      /* +0xAE: unknown */
} dk_view_struct_t;

DK_STATIC_ASSERT(sizeof(dk_view_struct_t) == 200, "view struct is 200B");
DK_STATIC_ASSERT(offsetof(dk_view_struct_t, flags) == 0x80, "view flags");
DK_STATIC_ASSERT(offsetof(dk_view_struct_t, point_count) == 0xA4, "view count");
DK_STATIC_ASSERT(offsetof(dk_view_struct_t, origin_x) == 0xA8, "view orgx");
DK_STATIC_ASSERT(offsetof(dk_view_struct_t, origin_y) == 0xAA, "view orgy");
DK_STATIC_ASSERT(offsetof(dk_view_struct_t, unk_ac) == 0xAC, "view ac");

/* dk_view_buffers_t -- the five regions of the 0x818-byte view
 * block (offsets as allocated by FUN_1055_0979).  buf_a/buf_b hold
 * up to 64 int16 (x, y) points each (plus one appended closing
 * point); flags holds one byte per point; structs holds the four
 * 200-byte view structs; out is the 200-byte line-output buffer. */
typedef struct {
    int16_t *buf_a;          /* base+0x514 */
    int16_t *buf_b;          /* base+0x614 */
    uint8_t *flags;          /* base+0x714 */
    dk_view_struct_t *structs; /* base+0x1F4 */
    uint8_t *out;            /* base+0x750 */
} dk_view_buffers_t;

/* Returns the view block's five regions (world-owned static
 * storage; always available, zero-initialised). */
dk_view_buffers_t dk_eng_view_buffers(void);

/* Installs the shape-data pointers for 05d5/05fc: `base` is the
 * shape-data base (DGROUP 0x4FC6/0x4FC8 in the original) and
 * `offsets` the per-shape offset table (DGROUP 0x53C8).  Called by
 * whoever loads the shape file (the travel functions, main's
 * FUN_1055_0d1e).  Either pointer may be NULL (no shape data
 * loaded); 05d5/05fc then do nothing. */
void dk_eng_set_shape_data_ex(uint8_t *base, size_t base_len,
                              const uint8_t *offsets, size_t offsets_count);

/* dk_eng_view_pattern -- the 32-byte pattern table built by
 * FUN_29f7_082c at segment 29f7 offset 0x0024 (code-segment data,
 * NOT DGROUP) and read by the renderer's FUN_29f7_087c.  Exposed
 * here so the renderer can read it. */
extern uint8_t dk_eng_view_pattern[32];

/* ------------------------------------------------------------------ */
/* World functions, segment 1564 (23).                                 */
/* ------------------------------------------------------------------ */

/* 1564:000c -- void(void).  Computes the zone/palette index
 * unk_6d82 = clamp(zone_id + best, 0, 0x11), where best is the
 * largest +0x2F byte among party members whose +0x3B equals
 * ui_char_flag, then loads the palette via 1055:00fe(index). */
void dk_eng_FUN_1564_000c(dk_engine_state_t *st);

/* 1564:0087 -- returns a pointer to the word after the first
 * zero u16 at npc_record_ptrs[slot] + 6 (the descriptor bytes
 * 00b8/00fc index), or NULL when the entry does not resolve.
 * Zone tables live in the registered NPC-chunk blob, so the
 * resolution is blob-aware (Stage 2v). */
uint8_t *dk_eng_FUN_1564_0087(dk_engine_state_t *st, int slot);

/* 1564:00b8 -- slot lookup: for faction `faction` and slot index
 * `idx`, fills *out1 and *out2 with the slot's two descriptor bytes.
 * Called by combat's FUN_1f9d_24ca and by 16c7. */
void dk_eng_FUN_1564_00b8(dk_engine_state_t *st, int faction, int idx,
                          int *out1, int *out2);

/* 1564:00fc -- sets a slot's descriptor bytes for faction `faction`,
 * slot `idx`: byte0 = `b`, byte1 = `v`. */
void dk_eng_FUN_1564_00fc(dk_engine_state_t *st, int faction, int idx,
                          uint8_t b, int v);

/* 1564:01ba -- void(void).  Installs the default NPC record
 * table: zeroes every party member's +0x3B, sets ui_char_flag
 * = 0, and npc_record_ptrs[0] = DGROUP:0x0816 (the byte table
 * just past the menu strings; the disassembly stores DS into
 * 0x6CF4, so the segment is DGROUP, not the 0x2FD4 Ghidra
 * renders).  Does NOT touch npc_record_count. */
void dk_eng_FUN_1564_01ba(dk_engine_state_t *st);

/* 1564:01f7 -- point-in-rects test (pure): returns the 1-based
 * index of the first rect (of `count` int16 x0,y0,x1,y1 rects)
 * containing (x, y), or 0 if none.  Bounds are inclusive. */
int dk_eng_FUN_1564_01f7(int x, int y, const int16_t *rects, int count);

/* 1564:0267 -- rect-overlap search (pure): returns the 1-based
 * index of the first rect (of `count`) overlapping `r1`, or 0 if
 * none.  No call sites in the shipped engine (probably reached
 * via a function pointer); ported from the decompile. */
int dk_eng_FUN_1564_0267(const int16_t *r1, const int16_t *rects, int count);

/* 1564:0366 -- spawn-point query for record `rec`: copies the 8
 * spawn rects (DS:0x1D68), adjusts rects 1..3 around the record's
 * Y, and finds the rect containing the record's sprite position.
 * On a hit sets rec+0x194 to the 1-based rect index and fills
 * *out_x (rect centre X) and *out_y (rect.y1 - 1). */
void dk_eng_FUN_1564_0366(dk_engine_state_t *st, dk_char_record_t *rec,
                          int *out_x, int *out_y);

/* 1564:04ab -- deploys record `rec` from slot `slot` at map
 * position (`x`, `y`): calls 0366 to find the spawn rect, then
 * combat's 191b:0b67 with the rect centre.  (The Ghidra header's
 * (rec, x, y, dir) is wrong: the decompile and the 1453 call site
 * prove the parameters are (rec, slot, x, y).) */
void dk_eng_FUN_1564_04ab(dk_engine_state_t *st, dk_char_record_t *rec,
                          int slot, int x, int y);

/* 1564:0793 -- sprite-bounds query for party member `slot`:
 * *out1 = sprite_x + 0x40, *out2 = sprite_y + rec[0x20] + 3,
 * *out3 = sprite width, *out4 = sprite height (via 2d8c:0085
 * on the table at DS:0x678E), and draws the sprite via
 * 1564:0564.  The record is party_records[slot] (computed
 * inside, NOT a parameter -- the old declaration's trailing
 * `rec` parameter does not exist: the disassembly and the
 * 11dc call sites prove the signature is (slot, out1..out4),
 * 9 words).  Callers may alias out1==out3 and out2==out4 (the
 * shipped callers do: the width/height overwrite the x/y).
 * No-op when party[slot].hp_cur == 0. */
void dk_eng_FUN_1564_0793(dk_engine_state_t *st, int slot, int *out1,
                          int *out2, int *out3, int *out4);

/* 1564:096c -- sprite-frame query for record `rec`: for each of
 * `count` records starting at `rec`, writes (sprite_y, rec_idx |
 * mode) plus, for each set effect slot, (frame Y offset,
 * rec_idx<<4 | mode | 0x4000 | effect_idx) as u16 pairs into
 * `out`; returns the number of pairs written.  `mode` selects
 * the frame table (0x1000 = party, 0x2000 = monsters).
 * (The old declaration's `unsigned int *out` was wrong: the
 * original writes u16 pairs, 4 bytes per pair.) */
int dk_eng_FUN_1564_096c(dk_engine_state_t *st, dk_char_record_t *rec,
                         int count, unsigned int mode, uint16_t *out);

/* 1564:0aa6 -- returns the count of sprite-frame pairs 096c
 * wrote for the party (mode 0x1000) plus the monsters
 * (mode 0x2000) into the scratch record; also drives the idle
 * animation timer. */
int dk_eng_FUN_1564_0aa6(dk_engine_state_t *st);

/* 1564:0db0 -- per-tick animation update for all deployed records:
 * advances frame counters, fires frame sounds, and despawns
 * finished one-shot animations. */
void dk_eng_FUN_1564_0db0(dk_engine_state_t *st);

/* 1564:1264 -- the world tick: runs one tick of world simulation
 * (party/monster movement, encounters, clocks, animation). */
void dk_eng_FUN_1564_1264(dk_engine_state_t *st);

/* 1564:1453 -- places record `rec` at the building door for
 * slot `slot`: walks the unk_08c2 monster list backwards calling
 * 1f9d:24ca until it finds one, then deploys `rec` via 04ab at
 * the centre of monster_spawn_rects[slot].  (The old
 * declaration's far-pointer `door` parameter was wrong: 157d
 * calls it with a party index 0..3.) */
void dk_eng_FUN_1564_1453(dk_engine_state_t *st, dk_char_record_t *rec,
                          int slot);

/* 1564:14f2 -- monster-count incrementer: appends `value` to the
 * unk_08c2 list (at 0x53FE+count, capped at 39 entries with a
 * left shift when full) and marks the 0x08BE slot flags for
 * alive party members whose faction matches `faction`.
 * (The old "building-entry check" description was wrong; the
 * CSV note "monster-count incrementer (0x08C2, capped at 39)"
 * is right.) */
void dk_eng_FUN_1564_14f2(dk_engine_state_t *st, int faction, int value);

/* 1564:157d -- monster-spawn tick: for each party member
 * whose faction matches party[unk_698a]'s class byte, clears
 * a set unk_081c + 0xA2 flag (running combat's 191b:064a) or,
 * when the flag was clear, may deploy a monster via 1453;
 * empties the monster list (unk_08c2 = 0) when all four
 * flags were clear. */
void dk_eng_FUN_1564_157d(dk_engine_state_t *st);

/* 1564:1630 -- NPC interaction test for record `rec` (party
 * member facing target `target`, direction `dir`): when the
 * record has the level-up gate bit and its +0x41 byte has bit
 * 0x20, runs combat's 1b20:0395, clears the descriptor pair
 * and returns 1 (setting unk_1d10 when the faction matches
 * and target > 4); otherwise returns 0. */
uint16_t dk_eng_FUN_1564_1630(dk_engine_state_t *st, dk_char_record_t *rec,
                              int target, int dir);

/* 1564:16c7 -- NPC dialogue dispatch for record `rec` (party
 * member `slot` facing target `target`): reads the descriptor
 * pair via 00b8; when the room is not occupied and 1630
 * reports no interaction, prints the "room is empty" dialogue
 * line.  When the target is the NPC count, an all-friendly
 * party sets unk_697a = 1.  Otherwise tries combat's
 * 191b:0000 (returning the room on success) or 12ad. */
uint16_t dk_eng_FUN_1564_16c7(dk_engine_state_t *st, dk_char_record_t *rec,
                              int slot, int target);

/* 1564:17dc -- sprite-rect overlap test for record `rec` against
 * spawn rect `idx`: returns nonzero if the record's sprite rect
 * overlaps the spawn rect.  (Ghidra says void; the return value
 * is the overlap helper's result and 193a tests it.) */
int dk_eng_FUN_1564_17dc(dk_engine_state_t *st, dk_char_record_t *rec,
                         int idx);

/* 1564:193a -- room-entry sweep (skipped while unk_6984 ==
 * 1): for each live party member standing in a room with a
 * zero +0x20 word, tests 17dc against (room - 1) and replaces
 * the room with the result of 16c7 on a hit; then runs 157d
 * and helpers' 1f9d:1a03. */
void dk_eng_FUN_1564_193a(dk_engine_state_t *st);

/* 1564:19c1 -- reads party member `idx`'s sprite position
 * into *out1 and *out2. */
void dk_eng_FUN_1564_19c1(dk_engine_state_t *st, int idx,
                          unsigned int *out1, unsigned int *out2);

/* 1564:1a6b -- sets party member `idx`'s sprite position to
 * (a, b). */
void dk_eng_FUN_1564_1a6b(dk_engine_state_t *st, int idx, uint8_t a,
                          uint8_t b);

/* ------------------------------------------------------------------ */
/* World functions, segment 1e21 (8).  Travel and the intro screen.    */
/* ------------------------------------------------------------------ */

/* 1e21:001a -- palette fade-IN: copies the visible page, then
 * steps the palette from black (step 0) to full (step 63) over
 * 64 retraces.  Ghidra says void(void); the disassembly shows
 * two real arguments: `count` (palette entries to process,
 * passed to 2998:0316 and 2b66:015f) and `fade` (the fade base
 * passed to 2998:0316).  Call sites pass (0x10, 0) and
 * (0x100, 0).  Each iteration also polls last_scancode == 0x43
 * and calls the 13ad:1137 mute toggle when it matches. */
void dk_eng_FUN_1e21_001a(dk_engine_state_t *st, int count, int fade);

/* 1e21:00ca -- palette fade-OUT: steps the palette from full
 * (step 64) to black (step 0) over 64 retraces.  Same arguments
 * as 001a, but no visible-page copy and the step counts down
 * (0x3F - i). */
void dk_eng_FUN_1e21_00ca(dk_engine_state_t *st, int count, int fade);

/* 1e21:04e9 -- travel animation step for record `rec`: draws
 * the record's movement lines (via the renderer's 2cf6:0004)
 * from the old position (580A/580C) to the new position
 * (advanced by the 58BE/58C0 deltas), using the frame X offset
 * (helpers' FUN_1f9d_0443, second out-parameter) as the
 * half-width.  When `flag` is 0, also draws the left-hand line
 * triplet.  Increments the 5962 step counter; at 4, calls
 * 22db:053c(rec) and 22db:0003(580A, 580C). */
void dk_eng_FUN_1e21_04e9(dk_engine_state_t *st, dk_char_record_t *rec,
                          int flag);

/* 1e21:0605 -- travel animation step for record `rec`: draws a
 * random-walk line trail (via the renderer's 2cf6:0004) from the
 * record's position (or the 5896/58B6 base plus the frame X/Y
 * offsets from helpers' FUN_1f9d_0443, second and third
 * out-parameters), advancing 5962*2 steps.  Increments the 5962
 * step counter; at 4, stores the end position in 580A/580C and
 * calls 22db:053c(rec) and 22db:0003(580A, 580C). */
void dk_eng_FUN_1e21_0605(dk_engine_state_t *st, dk_char_record_t *rec);

/* 1e21:0798 -- travel setup for record `rec`: sets the travel
 * start position (580A/580C) from the record's sprite position
 * (when 1956 == -1) or the 5896/58B6 base plus the frame Y
 * offset (helpers' FUN_1f9d_0443, third out-parameter),
 * computes the per-step deltas 58BE/58C0 = (target - start) >> 2
 * toward 5802/5806, resets the 5962 step counter, and plays
 * song random(4) + 0x1C. */
void dk_eng_FUN_1e21_0798(dk_engine_state_t *st, dk_char_record_t *rec);

/* 1e21:08c1 -- sprite blit for record `rec` at direction `dir`:
 * resolves the record's sprite frame and blits it at the
 * direction's offset (tables at DS:0x0D21/0x0D29). */
void dk_eng_FUN_1e21_08c1(dk_engine_state_t *st, dk_char_record_t *rec,
                          int dir);

/* 1e21:0c21 -- the code-entry / intro screen: reads a code word
 * from the keyboard (36-entry scancode table at DS:0x0CFD) and
 * validates it.  (The Steam build skips the prompt; the screen
 * still runs.)  `heap` is the 64000-byte frame buffer passed in
 * by the sole caller 139c (the original's far-pointer
 * parameter): each iteration restores it to the frame buffer
 * and draws the chunk-1 overlay on top with 2d99:01c0.  It is
 * NOT the chunk-1 image -- displaying chunk 1 as the
 * background would be wrong (see NOTES.md).  May be NULL when
 * the caller has no saved frame (then only the overlay is
 * drawn). */
void dk_eng_FUN_1e21_0c21(dk_engine_state_t *st, const char *game_dir,
                          uint8_t *heap);

/* 1e21:139c -- the intro screen: loads the gardevga chunks,
 * runs the star-field and scrolling display, then calls 0c21.
 * Takes the game directory (like 0c21) so it can load the
 * chunks itself. */
void dk_eng_FUN_1e21_139c(dk_engine_state_t *st, const char *game_dir);

/* ------------------------------------------------------------------ */
/* World functions, segment 1f9d (2).  Monster sprite placement.       */
/* ------------------------------------------------------------------ */

/* 1f9d:097a -- monster sprite setup for record `rec`: resolves
 * the record's sprite id through the table at DS:0x1E32 and
 * installs its frame list. */
void dk_eng_FUN_1f9d_097a(dk_engine_state_t *st, dk_char_record_t *rec);

/* 1f9d:0ad1 -- monster sprite draw for record `rec` at screen
 * position (`x`, `y`): draws the record's current frame (via
 * helpers' FUN_1e21_0b92). */
void dk_eng_FUN_1f9d_0ad1(dk_engine_state_t *st, dk_char_record_t *rec,
                          int x, int y);

/* ------------------------------------------------------------------ */
/* World functions, segment 22db (13).  Movement and physics.          */
/* ------------------------------------------------------------------ */

/* 22db:0003 -- scatter: fills the 20-entry table at DS:0x58C2
 * (4 u16s per entry) with random offsets around (`dx`, `dy`)
 * and sets unk_58b8 = 1. */
void dk_eng_FUN_22db_0003(dk_engine_state_t *st, int dx, int dy);

/* 22db:016e -- position getter: fills *out_x and *out_y with
 * (unk_5896, unk_58b6). */
void dk_eng_FUN_22db_016e(dk_engine_state_t *st, uint16_t *out_x,
                          uint16_t *out_y);

/* 22db:0185 -- position setter: unk_5896 = `x`, unk_58b6 = `y`. */
void dk_eng_FUN_22db_0185(dk_engine_state_t *st, int x, int y);

/* 22db:019c -- position getter: fills *out_x and *out_y with
 * (unk_5878, unk_5898). */
void dk_eng_FUN_22db_019c(dk_engine_state_t *st, uint16_t *out_x,
                          uint16_t *out_y);

/* 22db:01b3 -- position setter: unk_5878 = `x`, unk_5898 = `y`. */
void dk_eng_FUN_22db_01b3(dk_engine_state_t *st, int x, int y);

/* 22db:01ca -- overlap test for the current monster
 * (st->unk_5994): builds its sprite rect and calls combat's
 * 191b:0dda (flag 0, faction 0, skip index 4); stores
 * (result + 0x80) at rec+0x5F.  (The decompile's
 * `local_10 + -0x80` is wrong: the disassembly adds 0x80.) */
void dk_eng_FUN_22db_01ca(dk_engine_state_t *st);

/* 22db:0283 -- scatter for the current monster
 * (st->unk_5994): fills the 10-entry unk_5822/5836/584a/585e
 * tables with random offsets when (byte)rec[0x50] -
 * (byte)rec[0x51] > 0 (clamped to 10); else zeroes unk_5822.
 * Sets unk_5964 = 1 when scattering. */
void dk_eng_FUN_22db_0283(dk_engine_state_t *st);

/* 22db:033f -- clears the 10-entry unk_5822 table and sets
 * unk_5964 = 0. */
void dk_eng_FUN_22db_033f(dk_engine_state_t *st);

/* 22db:053c -- travel-end handler for record `rec`: builds the
 * rect (unk_580a-0x4F, unk_580c-0x12, unk_580a-0x31,
 * unk_580c+0xC), calls combat's 191b:0dda (flag 1, faction
 * rec[0x3B], skip index 4), awards XP via 1c82:0985, and sets
 * unk_598e = 0xFFFF. */
void dk_eng_FUN_22db_053c(dk_engine_state_t *st, dk_char_record_t *rec);

/* 22db:05d7 -- behaviour dispatch for record `rec`: reads the
 * behaviour table at DS:0x0D60 + rec[0x197]*28, computes
 * unk_58bc (-1, or the table value when it applies), clears
 * unk_18d8, and either sets unk_598e = 0xFFFF or stores
 * (rec - monster_records) in unk_598e and calls 1e21:0798. */
void dk_eng_FUN_22db_05d7(dk_engine_state_t *st, dk_char_record_t *rec);

/* 22db:0ae4 -- flicker/update step for the current monster
 * (st->unk_5994) against `limit`: drives unk_5810/unk_5808
 * from random rolls and the rec+0x199 countdown. */
void dk_eng_FUN_22db_0ae4(dk_engine_state_t *st, int limit);

/* 22db:0b8c -- flicker/update step for the current monster
 * (st->unk_5994) against `limit`: drives unk_5810/unk_5808
 * from random rolls and the rec+0x199 countdown. */
void dk_eng_FUN_22db_0b8c(dk_engine_state_t *st, int limit);

/* 22db:0d8a -- scatter-drift step: if unk_599a is 0, plays
 * song 0xB; then drifts the two 16-entry u16 arrays at
 * DS:0x5878 and DS:0x5898 by (2*i + unk_599a) (alternating
 * sign) and -2*i. */
void dk_eng_FUN_22db_0d8a(dk_engine_state_t *st);

/* 22db:14e9 -- present the frame (2b66:00e6).  The 0d1e
 * interior loop's only present; see world.c. */
void dk_eng_FUN_22db_14e9(dk_engine_state_t *st);

/* ------------------------------------------------------------------ */
/* World functions, segment 29f7 (15).  View computation.              */
/* ------------------------------------------------------------------ */

/* 29f7:0046 -- view_code_compute: recomputes the view code from
 * the heading and position; if it changed, stores it and calls
 * FUN_1055_0633 (main) to rebuild the view. */
void dk_eng_view_code_compute(dk_engine_state_t *st);

/* 29f7:0104 -- per-tick input handler: reads pointer_state.dir_bits,
 * sets the move direction (DS:02DC), turns the heading by the turn
 * step (DS:02DE, blocked backwards by flags bit 0x800), refreshes
 * cos/-sin from the sine table, then calls movement_handler. */
void dk_eng_FUN_29f7_0104(dk_engine_state_t *st);

/* 29f7:016c -- movement_handler: moves the party along the forward
 * vector by (cos,-sin) >> shift (DS:02DF), forward or backward
 * per the move direction (DS:02DC), then calls view_code_compute. */
void dk_eng_movement_handler(dk_engine_state_t *st);

/* 29f7:01a0 -- turning_handler: refreshes cos/-sin from the sine
 * table for the current heading, then calls view_code_compute. */
void dk_eng_turning_handler(dk_engine_state_t *st);

/* 29f7:01f0 -- rotates `point_count` points (DS:0x0318) from `src`
 * into `dst`, relative to (`param_3`, `param_4`), using the
 * stored cos/-sin; appends a copy of the first rotated point
 * after the last.  (The original patches self-modifying
 * immediates with the cos/sin and deltas; the port uses locals.) */
void dk_eng_FUN_29f7_01f0(dk_engine_state_t *st, const int16_t *src,
                          int16_t *dst, int param_3, int param_4);

/* 29f7:02a4 -- loads a packed point list from `src` into the view
 * struct `dst` (points at +0, flags at +0x80), forward or
 * reversed per the view-code bits 0x80/0x40. */
void dk_eng_FUN_29f7_02a4(dk_engine_state_t *st, const uint8_t *src,
                          dk_view_struct_t *dst);

/* 29f7:032e -- clips the rotated points (buffer A) against the
 * view frustum (0 < y < 0x258, |x| <= 0x100) into buffer B,
 * copying the flag bytes; sets the clipped count (DS:0x031A). */
void dk_eng_FUN_29f7_032e(dk_engine_state_t *st, dk_view_struct_t *view);

/* 29f7:03f5 -- projects the clipped points (buffer B) into screen
 * space (buffer A) using the perspective table at DS:0x496C
 * (table[i] = 65536 / (i + 30), filled by FUN_1055_0ee5); appends
 * a copy of the first projected point after the last. */
void dk_eng_FUN_29f7_03f5(dk_engine_state_t *st);

/* 29f7:0448 -- draws one view struct: rotates (01f0), clips
 * (032e), projects (03f5), then scans the projected points,
 * setting flags bits 0x40/0x01 for centred low points and
 * calling the renderer's 039e per visible point (or 0531 when
 * the struct's +0xAC flag is set and DS:0x02F8 is nonzero). */
void dk_eng_FUN_29f7_0448(dk_engine_state_t *st, dk_view_struct_t *view);

/* 29f7:0580 -- alternate projector (division-based): projects
 * the clipped points (buffer B) into buffer A with
 * x = byteswap(x)/(y+0x1E) + centre, y = 0xA00/(y+0x1E) + 0x43;
 * appends a copy of the first point after the last. */
void dk_eng_FUN_29f7_0580(dk_engine_state_t *st);

/* 29f7:05d5 -- increments the first byte of shapes 0x46..0x55 in
 * the shape data (base DGROUP 0x4FC6/0x4FC8, offset table DGROUP
 * 0x53C8). */
void dk_eng_FUN_29f7_05d5(dk_engine_state_t *st);

/* 29f7:05fc -- loads shape `shape_id`'s point list into buffer A
 * (bytes widened to int16 pairs); stores the shape's first byte
 * at DS:0x02E9 and its point count at DS:0x0318. */
void dk_eng_FUN_29f7_05fc(dk_engine_state_t *st, int shape_id);

/* 29f7:06fb -- near-plane clip: clips the polygon in buffer A
 * against y = 0 (interpolated points get y = 1) into buffer B,
 * processing the closing edge via the appended first point. */
void dk_eng_FUN_29f7_06fb(dk_engine_state_t *st);

/* 29f7:082c -- builds the 32-byte view pattern table
 * (dk_eng_view_pattern) from the four u16 bit patterns at
 * DS:0x03C6..0x03CC. */
void dk_eng_FUN_29f7_082c(dk_engine_state_t *st);

/* 29f7:09bc -- walks the party backward 4 steps with a redraw
 * after each step; then, if flags bit 0x40 is set, calls
 * FUN_1055_0d1e(0xB); clears flags bits 0x40 and 0x01. */
void dk_eng_FUN_29f7_09bc(dk_engine_state_t *st);

/* ------------------------------------------------------------------ */
/* World functions, segment 2d3d (1).  The packed scene decoder.       */
/* ------------------------------------------------------------------ */

/* 2d3d:01bc -- the packed scene-data decoder (the portrait
 * "materialize" effect).  Decodes sprite `item` of `blob` at
 * frame `frame` (0..14) into `out`, returning the number of bytes
 * written (the original's DX:AX next-out far pointer, as a byte
 * count; 0 on a bad input).  Tables verified byte-identical to
 * the creator's 15e5:01b8 decoder (frame masks 2d3d:0178, row masks
 * 2d3d:0196, decimation patterns 2d3d:03E2..04E6); see NOTES.md.
 * Frame 15 is never used (its jump-table entry points
 * mid-instruction).  The RLE encoder reproduces the original's
 * literal-scan off-by-one (see port/src/creator/scene.c). */
unsigned int dk_eng_FUN_2d3d_01bc(int item, int frame, const uint8_t *blob,
                                  size_t blob_len, uint8_t *out,
                                  size_t out_len);

/* ------------------------------------------------------------------ */
/* External functions owned by other subsystems -- prototypes per      */
/* SIGNATURES.md; integration reconciles.  Never defined here.         */
/* ------------------------------------------------------------------ */

/* Heap-pointer resolution: the world subsystem does NOT use a
 * heap registry.  Heap data it needs is reached as follows (see
 * the header comment above):
 *   - view buffers: the world-owned static block, via
 *     dk_eng_view_buffers();
 *   - shape data: installed flat pointers, via
 *     dk_eng_set_shape_data();
 *   - sprite data: far pointers passed through opaquely to the
 *     blitter (the renderer resolves them);
 *   - DGROUP tables (e.g. the 0x1828 far-pointer table): resolved
 *     in world.c with dk_eng_farptr() / dk_eng_dgroup_ptr(). */

/* --- helpers --- */

/* 1a4a:0461 -- far memcpy with REVERSED arguments vs libc: copies
 * `count` bytes from `src` to `dst`.  (Provided by helpers; the
 * port may inline it as memcpy(dst, src, count).) */
void dk_eng_FUN_1a4a_0461(const uint8_t *src, uint8_t *dst, size_t count);

/* 1a4a:07e4 -- returns *(u16*)(npc_record_ptrs[faction]+4) & 0xFF. */
unsigned int dk_eng_FUN_1a4a_07e4(dk_engine_state_t *st, int faction);

/* 1f9d:000b -- returns the sprite-data far pointer for record
 * `rec` (via the id table at DS:0x5990 and the pointer table at
 * DS:0x599E, indexed by rec+0x4E). */
dk_farptr_t dk_eng_FUN_1f9d_000b(dk_engine_state_t *st,
                                dk_char_record_t *rec);

/* 1f9d:0443 -- frame query for record `rec`: fills three
 * out-parameters (frame index, X offset, Y offset).  Callers use
 * one of them; see NOTES.md. */
void dk_eng_FUN_1f9d_0443(dk_engine_state_t *st, dk_char_record_t *rec,
                          int *out_extra, int *out_dx, int *out_dy);

/* 1b20:0395 -- effect-slot operation on record `rec`, slot `idx`. */
void dk_eng_FUN_1b20_0395(dk_engine_state_t *st, dk_char_record_t *rec,
                          int idx);

/* 2cf6:0004 -- line draw from (x1, y1) to (x2, y2) in colour
 * `color` (renderer).  Swaps the endpoints when x2 < x1. */
void dk_eng_FUN_2cf6_0004(int x1, int y1, int x2, int y2, int color);

/* 2c5b:0000 -- rect overlap: returns 1 if the two int16
 * x0,y0,x1,y1 rects overlap, else 0. */
int dk_eng_FUN_2c5b_0000(const int16_t *r1, const int16_t *r2);

/* 2d8c:0085 -- sprite dimensions from a packed sprite table:
 * reads the entry for `sprite`, returns width (byte0 << 4) and
 * a packed height word.  Signature as established by spells.h
 * (the old flat-pointer form without `st` was wrong). */
void dk_eng_FUN_2d8c_0085(dk_engine_state_t *st, int sprite,
                          dk_farptr_t table, int *w_out,
                          uint16_t *h_out);

/* 1564:01ac -- sets DGROUP 0x697E and 0x081A to `v` (the 039e
 * threshold and its companion). */
void dk_eng_FUN_1564_01ac(dk_engine_state_t *st, uint16_t v);

/* 1e21:0240 -- installs far pointer `p` at DGROUP 0x57F6 and sets
 * DGROUP 0x0CD8 to 10. */
void dk_eng_FUN_1e21_0240(dk_engine_state_t *st, dk_char_record_t *rec);

/* 1e21:0841 -- clamps (x, y) to [0x40, 0x13F] and calls the
 * 2ca0:016a line routine. */
void dk_eng_FUN_1e21_0841(dk_engine_state_t *st, int x, int y);

/* 1e21:0881 -- clamps (x, y) to [3, 0x82] and calls the 2ca0:017d
 * line routine. */
void dk_eng_FUN_1e21_0881(dk_engine_state_t *st, int x, int y);

/* 1e21:0b92 -- draws icon `idx` (clamped 0..9) at (x+16, y) via
 * the blitter (mode table at DS:0x1D52, sprite at DS:0x6786). */
void dk_eng_FUN_1e21_0b92(dk_engine_state_t *st, int x, int y, int idx);

/* 298a:00b4 -- bubble-sorts `count` int16 (x, y) point pairs by x. */
void dk_eng_FUN_298a_00b4(uint8_t *points, int count);

/* --- screens --- */

/* 11dc:073f -- installs the message-table pointer (DS:0x59D8) and
 * mode byte `param`.  Name and signature as established by the
 * sound agent (sound_game.h). */
void dk_11dc_073f(int param);

/* 11dc:07ac -- void(void): restores the saved screen area (via
 * 2cec:0020). */
void dk_eng_FUN_11dc_07ac(dk_engine_state_t *st);

/* 1a4a:033d -- dialogue_line_builder: shifts the 4 dialogue lines
 * and appends `text` with flags `flags`. */
void dk_eng_dialogue_line_builder(dk_engine_state_t *st, const char *text,
                                  unsigned int flags);

/* 1a4a:00b2 / 1a4a:0091 -- inventory save/restore.  Names as
 * established by the sound agent (sound_game.h). */
void dk_inventory_enter_save(void);
void dk_inventory_exit_restore(void);

/* 29f7:008c -- fkey_handler: the F-key dispatcher (F1-F6). */
void dk_eng_fkey_handler(dk_engine_state_t *st);

/* --- combat --- */

/* 191b:0000 -- combat helper: (rec, a, b, c). */
unsigned int dk_eng_FUN_191b_0000(dk_engine_state_t *st,
                                 dk_char_record_t *rec, uint16_t faction,
                                 int dir, int c);

/* 191b:064a -- clears the slot state for record `rec`, slot `idx`. */
void dk_eng_FUN_191b_064a(dk_engine_state_t *st, dk_char_record_t *rec,
                          int idx);

/* 191b:0b67 -- combat helper: (rec, a, b, c). */
void dk_eng_FUN_191b_0b67(dk_engine_state_t *st, dk_char_record_t *rec,
                          int idx, int x, int y);

/* 191b:0dda -- party overlap scan: returns 0, or (idx-1)|0x1000
 * for the first party member whose sprite rect overlaps `rect`
 * (excluding index `idx`); on an overlap calls 191b:0c35.  The
 * member rect is (x-hw, y or y-hh, x+hw, y); `flag` 0 uses
 * y0 = y-hh, otherwise y0 = y-0xF.  (The old (st, rec, idx,
 * faction, flag) returning void was wrong: the decompile and
 * the 22db call sites prove the parameters are (rect, idx,
 * faction, flag) and the return is an unsigned result.) */
unsigned int dk_eng_FUN_191b_0dda(dk_engine_state_t *st, int16_t *rect,
                                  int skip_idx, uint16_t faction, int flag);

/* 1c82:0985 -- XP award driver for records `a` and `b`. */
void dk_eng_FUN_1c82_0985(dk_engine_state_t *st, dk_char_record_t *a,
                          dk_char_record_t *b);

/* 1f9d:06f1 -- despawns record `rec` (clears +0x50/+0x51). */
void dk_eng_FUN_1f9d_06f1(dk_engine_state_t *st, dk_char_record_t *rec);

/* 1f9d:1a03 -- void(void): scans monster records for the 0x800
 * bit at +0x194. */
void dk_eng_FUN_1f9d_1a03(dk_engine_state_t *st);

/* 1f9d:24ca -- slot scan for faction `faction` and value `x`:
 * returns the slot index or -1. */
int dk_eng_FUN_1f9d_24ca(dk_engine_state_t *st, uint16_t faction, int x);

/* 1f9d:3114 -- monster bounds query: fills *out1..*out4 with the
 * screen bounds of monster `idx` (or zeroes them). */
void dk_eng_FUN_1f9d_3114(dk_engine_state_t *st, int idx, int *out1,
                          int *out2, int *out3, int *out4);

/* 1564:02be -- per-tick party animation update (combat-owned). */
void dk_eng_FUN_1564_02be(dk_engine_state_t *st);

/* 1564:12ad -- combat-owned: (rec, a, b, c) per its Ghidra
 * header. */
void dk_eng_FUN_1564_12ad(dk_engine_state_t *st, dk_char_record_t *rec,
                          int dir, int faction, int idx);

/* 1564:1a02 -- combat-owned: place party member `idx` at (x, y). */
void dk_eng_FUN_1564_1a02(dk_engine_state_t *st, int idx, uint16_t x,
                          uint16_t y);

/* 1e21:0bd7 -- sets each party member's +0x20 to -(random(n)+8). */
void dk_eng_FUN_1e21_0bd7(dk_engine_state_t *st, int n);

/* --- scripts --- */

/* 2435:030f -- script trigger for value `v`. */
void dk_eng_FUN_2435_030f(dk_engine_state_t *st, int v);

/* 2435:0bd2 -- void(void) per SIGNATURES.md (Ghidra invents a
 * parameter). */
void dk_eng_FUN_2435_0bd2(dk_engine_state_t *st);

/* 1f9d:07c9 -- building_dispatch (scripts-owned): dispatches the
 * building interior for building kind `kind`.  NOTE: the world
 * task brief listed this as a key world function, but the
 * subsystem CSV assigns it to scripts; the world subsystem calls
 * it and does not define it. */
void dk_eng_building_dispatch(dk_engine_state_t *st, dk_char_record_t *rec);

/* --- renderer --- */

/* The port's draw buffer (the collapsed screen page the
 * primitives draw into; renderer.h).  The intro heap
 * save/restore (139c/0c21) must operate on this buffer, not
 * the platform framebuffer, or scaled display-list frames
 * accumulate instead of being erased by the restore
 * (Stage 2d integration). */
uint8_t *dk_eng_renderer_draw_buffer(void);

/* 29f7:039e -- draws one projected point: (x, y, flag, row) as
 * passed in registers (BP, AX, CH, DX) by 0448.  Returns AX. */
int dk_eng_FUN_29f7_039e(dk_engine_state_t *st, int x, int y, int flag,
                         int row);

/* 29f7:0531 -- draws the current-object sprite (reads buffer A[0]
 * and DS:0x030C). */
void dk_eng_FUN_29f7_0531(dk_engine_state_t *st);

/* 29f7:08f8 -- scene_draw_and_present: draws the 3D view (and the
 * 4 view structs via 0448) and presents the frame when `present`
 * is nonzero. */
char *dk_eng_scene_draw_and_present(dk_engine_state_t *st, int present);

/* 2ca0:0190 -- the blitter: draw the sprite entry `mode & 0xFFF`
 * from the sprite blob `src` at (x, y) into `dst`.  Signature
 * as established by renderer.h (no `st`); spells.h declares it
 * with a leading `st` -- the coordinator reconciles that
 * disagreement (see NOTES.md).  Heap blobs must be registered
 * with dk_eng_renderer_register_blob first. */
void dk_eng_FUN_2ca0_0190(int mode, int x, int y, dk_farptr_t dst,
                          dk_farptr_t src);

/* 2ca0:016a -- set the clip rect's x bounds (x0, x1).  Renderer
 * module state; defaults to the full screen (0, 319). */
void dk_eng_FUN_2ca0_016a(int x0, int x1);

/* 2ca0:017d -- set the clip rect's y bounds (y0, y1).  Defaults
 * to the full screen (0, 199). */
void dk_eng_FUN_2ca0_017d(int y0, int y1);

/* 2d99:01c0 -- display-list draw with the transform: draw entry
 * `idx` of the display list `blob` at (x, y).  `scale_param` is
 * the sixth word the original's call sites push: the display
 * list scale, points ((raw+offset)*scale_param)>>8 (Stage 2d
 * disassembly).  Signature
 * as established by renderer.h. */
void dk_eng_FUN_2d99_01c0(dk_engine_state_t *st, int idx, int x, int y,
                          dk_farptr_t blob, int scale_param);

/* 2b66:00d6 -- clear 64000 bytes at the current draw target. */
void dk_eng_FUN_2b66_00d6(void);

/* 2b66:00e6 -- invoke the overlay hooks (a no-op in the port)
 * and copy the current draw target into the visible page
 * (64000 bytes).  Signature as established by renderer.h. */
void dk_eng_FUN_2b66_00e6(void);

/* Renderer blob registry (renderer.h): register a heap blob so
 * far pointers to it resolve (generation-tagged segment, Stage 60).  World
 * registers the decoded intro-screen chunks before blitting
 * them and unregisters them before freeing. */
dk_farptr_t dk_eng_renderer_register_blob(const uint8_t *base,
                                          size_t len);
void dk_eng_renderer_unregister_blob(dk_farptr_t fp);
size_t dk_eng_renderer_blob_remaining(dk_farptr_t fp);
/* Resolve a far pointer into DGROUP or a registered blob
 * (renderer.h); NULL when it does not resolve. */
uint8_t *dk_eng_resolve_farptr(dk_engine_state_t *st, dk_farptr_t fp);
uint8_t *dk_eng_resolve_farptr_len(dk_engine_state_t *st,
                                   dk_farptr_t fp, size_t *out_len); /* Stage 51 */

/* 1564:013f / 0564 / 085a / 08ff / 0af3 / 0f5e / 11fd -- renderer
 * sprite routines.  Signatures as established by renderer.h;
 * the renderer agent owns the details. */
void dk_eng_FUN_1564_013f(dk_engine_state_t *st);
void dk_eng_FUN_1564_0564(dk_engine_state_t *st, int idx, int mode,
                          int x, int y, dk_char_record_t *rec);
void dk_eng_FUN_1564_085a(dk_engine_state_t *st);
void dk_eng_FUN_1564_08ff(dk_engine_state_t *st, int mode, int x,
                          int y);
void dk_eng_FUN_1564_0af3(dk_engine_state_t *st);
void dk_eng_FUN_1564_0f5e(dk_engine_state_t *st, const char *game_dir);
void dk_eng_FUN_1564_11fd(dk_engine_state_t *st);

/* 1e21:0166 / 0256 / 0466 / 0a4c / 0c15 / 117e / 11ec -- renderer
 * routines.  Signatures as established by renderer.h. */
void dk_eng_FUN_1e21_0166(dk_engine_state_t *st, int x1, int y1,
                          int x2, int y2, int count);
void dk_eng_FUN_1e21_0256(dk_engine_state_t *st, int x1, int y1,
                          int x2, int y2, int color, int flag,
                          int splits);
void dk_eng_FUN_1e21_0466(dk_engine_state_t *st);
void dk_eng_FUN_1e21_0a4c(dk_engine_state_t *st, int x1, int y1,
                          int x2, int y2);
void dk_eng_FUN_1e21_0c15(dk_engine_state_t *st);
void dk_eng_FUN_1e21_117e(dk_engine_state_t *st, int msg, int y);
void dk_eng_FUN_1e21_11ec(dk_engine_state_t *st, const char *game_dir);

/* Module game directory (installed by main; mirrors screens' and
 * scripts' installers).  Used by 1564:1264's 0f5e call, whose
 * enclosing function takes no game_dir. */
void dk_eng_world_set_game_dir(const char *dir);
const char *dk_eng_world_game_dir(void);

/* --- main --- */

/* 1055:00fe -- loads the palette with fade step `fade` (the
 * second fade argument to 2998:0316) and waits for retrace.
 * (The old void(void) declaration was wrong: the disassembly
 * reads [bp+6] and passes it to 2998:0316, and the 000c call
 * site passes the computed index.) */
void dk_eng_FUN_1055_00fe(dk_engine_state_t *st, int fade);

/* 1055:0633 -- void(void): rebuilds the view after a view-code
 * change. */
void dk_eng_FUN_1055_0633(dk_engine_state_t *st);

/* 1055:0d1e -- blocking turn/wait routine for value `v`. */
void dk_eng_FUN_1055_0d1e(dk_engine_state_t *st, int v);

/* 1055:040b -- the main-loop zone loader (called by 001a/00ca with
 * the zone file data).  Signature per its Ghidra header; the main
 * agent owns the details. */
uint8_t *dk_eng_FUN_1055_040b(dk_engine_state_t *st, int zone,
                              const uint8_t *data, size_t data_len,
                              uint8_t *out, size_t out_len);

/* 1055:0f53 -- main-loop helper (called by 0c21): loads the file
 * named `filename` (helpers form). */
void dk_eng_FUN_1055_0f53(dk_engine_state_t *st, const char *filename);

/* --- sound (names as established by the sound agent) --- */

/* 28f9:0178 -- play song `song_id` (0-29).  The 0798 call site
 * pushes two extra junk words the callee ignores; the port calls
 * it with one argument. */
void dk_sound_play_song(dk_engine_state_t *st, int song_id);

/* 2e4f:0000 -- sound_event: writes the event id to DS:0x4666 and
 * a priority to DS:0x007F.  DORMANT in the shipped engine (never
 * produces sound). */
uint16_t dk_sound_event(dk_engine_state_t *st, int16_t event_id);

/* 28f9:0585 -- empty stub, called with (event_id, 0). */
void dk_sound_stub_0585(int event_id, int unused);

/* --- DOS/BIOS and library routines (mapped, not ported) --- */

/* 2cec:0008 -- copies 64000 bytes from `src` to `dst` (the frame
 * copy).  WARNING: the original's parameter order is (src, dst)
 * -- the decompile's call sites pass (source, dest) -- so a
 * decompile call FUN_2cec_0008(A, B) ports as
 * dk_eng_FUN_2cec_0008(B, A) (arguments swapped).  See NOTES.md. */
void dk_eng_FUN_2cec_0008(uint8_t *dst, const uint8_t *src);
/* Stage 60: explicit-length form; the 64000-byte heap above is
 * not a registered blob, and lengthless copies now fail closed
 * on unknown buffers instead of assuming 64 KiB. */
void dk_eng_FUN_2cec_0008_len(uint8_t *dst, size_t dst_len,
                              const uint8_t *src, size_t src_len);

/* dk_copy_visible_page -- RENDERER-owned (renderer.h): copy the
 * saved visible page (64000 bytes) into the current draw target.
 * Declared here because world.c's fade code calls it; do NOT
 * implement it in world. */
void dk_copy_visible_page(void);

/* 2aac:000b -- IFGM driver poll (int F0) when the driver is
 * present.  Takes three int arguments (the 0c21 call sites
 * pass (0x7F, 0, 0x2000) and (0, 0, 0x8000); the body reads
 * [bp+6] and [bp+8]).  The platform sound layer owns the
 * driver; this is a poll point the platform may implement as
 * a no-op.  (The old void(void) declaration was wrong.) */
void dk_eng_FUN_2aac_000b(int a, int b, int c);

/* 2b66:00bd -- wait for one vertical retrace.  Name as established
 * by the sound agent (sound_game.h). */
void dk_wait_retrace(void);

/* 2b66:015f -- installs `count` palette entries from `buf`
 * (768-byte palette buffer), starting at index `start`. */
void dk_eng_FUN_2b66_015f(const uint8_t *buf, int start, int count);

/* 2998:0316 -- palette fade step: builds a palette in `out`
 * from the palette data at `pal`, starting at entry `start`,
 * processing `count` entries.  Each component is interpolated
 * by 2998:0216(fade1, component, fade2, fade3) =
 * (component - fade1) * fade2 / fade3 + fade1, clamped to 0xFF.
 * (fade1 = fade base, fade2 = step, fade3 = 64.)  Pure: reads
 * only its arguments.  Ghidra's rendering is garbled; the
 * signature follows the 001a/00ca call sites, verified from the
 * disassembly (see NOTES.md). */
void dk_eng_FUN_2998_0316(const uint8_t *pal, uint8_t *out, int start,
                          int count, int fade1, int fade2, int fade3);

/* 13ad:1137 -- F9 mute toggle (called from the fade loops when
 * last_scancode == 0x43). */
void dk_eng_FUN_13ad_1137(void);

/* Input pump (main-owned; stands in for the keyboard/mouse ISRs).
 * The intro code-entry screen (1e21:0c21) polls last_scancode /
 * dir_bits / buttons_b, which only this pump updates in the port. */
void dk_input_pump(dk_engine_state_t *st);

/* Passive pump (Stage 2q, main.h): same delivery/level refresh
 * without advancing scripted/headless pump schedules; used by
 * the intro scroll and palette fades. */
void dk_input_pump_passive(dk_engine_state_t *st);

#ifdef __cplusplus
}
#endif

#endif /* DRAKKHEN_ENGINE_WORLD_H */
