/*
 * world.h — world and global engine state.
 *
 * Covers the saved world globals (DS:02DC, the 0x50-byte block at
 * PERSO.SAV +0x66C), the screen zone table, the keyboard/pointer state,
 * the building/interior tables, the sound-event tables and the
 * copy-protection counter.  DS addresses are for the VGA engine.
 *
 * DS address map (the globals this header describes):
 *   02DC..032B  save_globals (this header's dk_save_globals_t)
 *   0456        building descriptors (32 bytes, indexed by Y-band)
 *   0476        interior type table (16 bytes, 4 zones x 4 kinds)
 *   1B18        copy-protect companion flag (written, never read)
 *   1B1A/1B1C   copy-protect counter u32 (fires at exactly 0x4C1)
 *   1DEC        main-screen zone table (9 zones)
 *   3D87        key table (scancode, flags)
 *   3DCE        last scancode; 3DD0 dir bits; 3DD4/3DD6 pointer X/Y
 *   3DF6        frame-buffer pointer (far ptr; see note below)
 *   4668        sound priority table; 46C2/46C6/46CA fixed vectors
 *   46CE        sound handler queue count; 7062 handler queue
 *   53F4        save_marshal_bufptr (far ptr to save staging heap)
 *   60D8        filename_table_ptr (far ptr, -> DS:1A30)
 *   67D0/67D2   current_char_ptr (far ptr = party + i*0x19A)
 *   679E        zone_id (0x0F outdoors -> 0x0E inside temple)
 *   67A0        zone_sub (save byte 1 & 0xF)
 *   6CF0        current_char_index
 *   700C        quest counters, per party member (0x40 bytes)
 *   6F38        quest counters, per location/NPC (0xCC bytes)
 *   7008        shop haggle modifier; 7052 shop flag; 675C boot flag
 */

#ifndef DRAKKHEN_WORLD_H
#define DRAKKHEN_WORLD_H

#include "drakkhen/types.h"

/* ------------------------------------------------------------------ */
/* dk_save_globals_t — the 0x50-byte world-global block.               */
/* DS:02DC..032B in memory; PERSO.SAV file +0x66C..+0x6BB.             */
/*                                                                     */
/* CAUTION — a real discrepancy: NOTES.md places the position at save  */
/* +0x684 (X) / +0x686 (Y) and the heading at +0x677.  Those are off   */
/* by +4.  The decompiled save_loader maps save +0x66C -> DS:02DC, so  */
/* with heading at DS:02E3, X at DS:02F0 and Y at DS:02F2 the save     */
/* offsets are +0x673 / +0x680 / +0x682 — and the user's save proves   */
/* it: +0x680/+0x682 read (5803, 10015), inside the island, while     */
/* +0x684/+0x686 read (-1, 0).  This struct follows the decompiler.    */
/*                                                                     */
/* Observed values in the comments are from the user's PERSO.SAV.      */
/* ------------------------------------------------------------------ */

DK_PACKED_BEGIN
typedef struct DK_PACKED {
    u8  unk_00;      /* +0x00 (02DC): unknown, observed 0 */
    u8  flag_dd;     /* +0x01 (02DD): loader sets 0xFF; observed FF */
    u8  unk_02[2];   /* +0x02 (02DE): unknown, observed 02 0B */
    u8  zone;        /* +0x04 (02E0): engine zone 0..3; 2 = EARTH,
                            the starting zone.  Engine zone order is
                            NOT element order. */
    u8  flag_e1;     /* +0x05 (02E1): loader sets 0xFF; observed FF */
    u8  unk_e2;      /* +0x06 (02E2): unknown, observed 01 */
    u8  heading;     /* +0x07 (02E3): heading byte 0..255 (full
                            circle).  Angle = (heading-64)*360/256. */
    u8  unk_e4[7];   /* +0x08 (02E4..02EA): unknown, observed 0 */
    u8  unk_eb;      /* +0x0F (02EB): unknown, observed 0x24 */
    i16 cos_heading; /* +0x10 (02EC): 16384 * cos(angle) */
    i16 neg_sin_heading; /* +0x12 (02EE): -16384 * sin(angle) */
    i16 x;           /* +0x14 (02F0): party X (island 0x800..0x3800) */
    i16 y;           /* +0x16 (02F2): party Y */
    u16 unk_f4;      /* +0x18 (02F4): unknown, observed 0xFFFF */
    u16 unk_f6;      /* +0x1A (02F6): signed arc counter word
                        (storage u16; live cycle 0..26, 101..110,
                        201..240; Stage 2z) */
    u16 unk_f8;      /* +0x1C (02F8): unknown, observed 1 */
    u16 clock_a;     /* +0x1E (02FA): clock */
    u16 clock_tick;  /* +0x20 (02FC): ~0.6 s tick clock */
    u8  unk_fe[5];   /* +0x22 (02FE..0302): unknown, observed 0 */
    u8  unk_303;     /* +0x27 (0303): unknown, observed 06 */
    u16 unk_304;     /* +0x28 (0304): unknown, observed 50 */
    u8  unk_306;     /* +0x2A (0306): unknown, observed 06 */
    u8  unk_307[3];  /* +0x2B (0307..0309): unknown, observed 0 */
    u8  unk_30a;     /* +0x2E (030A): unknown, observed 0x10 */
    u8  unk_30b[0x21]; /* +0x2F (030B..032B): unknown, observed 0 */
} dk_save_globals_t;
DK_PACKED_END

DK_STATIC_ASSERT(sizeof(dk_save_globals_t) == 0x50, "save globals are 0x50B");
DK_STATIC_ASSERT(_Alignof(dk_save_globals_t) == 1, "packed globals alignment");
DK_STATIC_ASSERT(offsetof(dk_save_globals_t, zone) == 0x04, "globals zone");
DK_STATIC_ASSERT(offsetof(dk_save_globals_t, heading) == 0x07, "globals heading");
DK_STATIC_ASSERT(offsetof(dk_save_globals_t, cos_heading) == 0x10, "globals cos");
DK_STATIC_ASSERT(offsetof(dk_save_globals_t, neg_sin_heading) == 0x12, "globals -sin");
DK_STATIC_ASSERT(offsetof(dk_save_globals_t, x) == 0x14, "globals x");
DK_STATIC_ASSERT(offsetof(dk_save_globals_t, y) == 0x16, "globals y");
DK_STATIC_ASSERT(offsetof(dk_save_globals_t, clock_a) == 0x1E, "globals clock_a");
DK_STATIC_ASSERT(offsetof(dk_save_globals_t, clock_tick) == 0x20, "globals tick");

/* World geometry.  A tile is 512 units; tile index = (Y/512)*32 +
 * X/512.  (DATAEXT.6IN is NOT world data: it is the copy-protection
 * code table -- 250 records of 5 XOR-obfuscated letters on a 25x25
 * grid, checksummed by 2a97:000c and matched by 2a97:0043; loaded
 * into unk_696e by 1e21:11ec.  Stage 2p.) */
#define DK_TILE_UNITS   512
#define DK_WORLD_TILES_X 32
#define DK_ISLAND_X_MIN 0x800
#define DK_ISLAND_X_MAX 0x3800

/* New-game start position. Corrected in Stage 2b part 1 (was 6441 /
 * 9971 / 60 from NOTES.md): the creator's save-globals template
 * (creator DS:0x4D8) and the engine's own initialized globals
 * (engine DS:02DC) both hold (5803, 10015), heading 194 — and the
 * user's fresh save agrees. 6441/9971 appear nowhere in either
 * binary. See header README discrepancy 13. */
#define DK_START_X       5803
#define DK_START_Y       10015
#define DK_START_HEADING 194

/* Engine zone ids.  Zone 2 is EARTH (the starting zone, probed live);
 * which element engine-zone 0 is remains unverified. */
#define DK_ZONE_COUNT 4
#define DK_ZONE_EARTH 2

/* Zone-id values at DS:679E (interior/exterior state). */
#define DK_ZONE_ID_OUTDOORS 0x0Fu
#define DK_ZONE_ID_TEMPLE   0x0Eu

/* ------------------------------------------------------------------ */
/* dk_zone_rect_t — one main-screen click zone (DS:1DEC, 9 zones).     */
/* Entry format is x0,y0,x1,y1; the fields must be u16 (zone 1, the    */
/* 3D view, spans (64,3)-(319,130), past the 255 a byte could hold).   */
/* The click dispatcher is at 070E:1F77 (jump table 070E:1FD9).        */
/* ------------------------------------------------------------------ */

DK_PACKED_BEGIN
typedef struct DK_PACKED {
    u16 x0; /* +0 */
    u16 y0; /* +2 */
    u16 x1; /* +4 */
    u16 y1; /* +6 */
} dk_zone_rect_t;
DK_PACKED_END

DK_STATIC_ASSERT(sizeof(dk_zone_rect_t) == 8, "zone rect is 8B");
DK_STATIC_ASSERT(_Alignof(dk_zone_rect_t) == 1, "packed rect alignment");
DK_STATIC_ASSERT(offsetof(dk_zone_rect_t, x0) == 0, "zone x0");
DK_STATIC_ASSERT(offsetof(dk_zone_rect_t, y0) == 2, "zone y0");
DK_STATIC_ASSERT(offsetof(dk_zone_rect_t, x1) == 4, "zone x1");
DK_STATIC_ASSERT(offsetof(dk_zone_rect_t, y1) == 6, "zone y1");

#define DK_SCREEN_ZONES 9

/* ------------------------------------------------------------------ */
/* dk_pointer_state_t — keyboard/pointer state, DS:3DCE..3DDA.         */
/* The keyboard ISR (seg 1B24) maintains this; the timer poll          */
/* (1B27:02B6) turns the direction bits into pointer motion.  The      */
/* keyboard EMULATES a pointer: the party turns when the pointer is    */
/* at the left/right edge, walks when at the top edge (back at the     */
/* bottom).  The button words' exact widths are inferred from the      */
/* 3DD2/3DD4 spacing.                                                  */
/* ------------------------------------------------------------------ */

DK_PACKED_BEGIN
typedef struct DK_PACKED {
    u8  last_scancode; /* +0 (3DCE) */
    u8  unk_cf;        /* +1 (3DCF) */
    u8  dir_bits;      /* +2 (3DD0): 1 up, 2 down, 4 left, 8 right,
                              0x80 space */
    u8  unk_d1;        /* +3 (3DD1) */
    u16 buttons_a;     /* +4 (3DD2): buttons (width inferred) */
    u16 ptr_x;         /* +6 (3DD4): pointer X, 0..310 */
    u16 ptr_y;         /* +8 (3DD6): pointer Y, 0..190 */
    u16 buttons_b;     /* +10 (3DD8): buttons (width inferred) */
} dk_pointer_state_t;
DK_PACKED_END

DK_STATIC_ASSERT(sizeof(dk_pointer_state_t) == 12, "pointer state is 12B");
DK_STATIC_ASSERT(_Alignof(dk_pointer_state_t) == 1, "packed pointer alignment");
DK_STATIC_ASSERT(offsetof(dk_pointer_state_t, last_scancode) == 0, "ptr scancode");
DK_STATIC_ASSERT(offsetof(dk_pointer_state_t, dir_bits) == 2, "ptr dirbits");
DK_STATIC_ASSERT(offsetof(dk_pointer_state_t, ptr_x) == 6, "ptr x");
DK_STATIC_ASSERT(offsetof(dk_pointer_state_t, ptr_y) == 8, "ptr y");

#define DK_DIR_UP    0x01u
#define DK_DIR_DOWN  0x02u
#define DK_DIR_LEFT  0x04u
#define DK_DIR_RIGHT 0x08u
#define DK_DIR_SPACE 0x80u

#define DK_PTR_X_MAX 310
#define DK_PTR_Y_MAX 190

/* Video: the engine draws into a 320x200 frame buffer and presents
 * it.  DS:3DF6 holds the frame-buffer POINTER (a far pointer — the
 * 64,000-byte buffer cannot sit inside DGROUP at 0x3DF6, which would
 * run past the 64K segment).  The decompiled code names it
 * frame_buffer_ptr (with visible_page_ptr as its companion). */
#define DK_FRAME_WIDTH  320
#define DK_FRAME_HEIGHT 200

/* ------------------------------------------------------------------ */
/* Buildings and interiors.                                            */
/*   DS:0456 building descriptors, 32 bytes, indexed GLOBALLY by the   */
/*   door's map Y-band (Y >> 9); byte = speech<<4 | kind, 0xFF = no    */
/*   building.  (Zones occupy Y ranges, so bands group by zone.)       */
/*   DS:0476 interior type table, 16 bytes = 4 zones x 4 kinds,        */
/*   signed byte; -2 (0xFE) = item shop.                               */
/*   Door kind 1-4 -> interior scene 0xD/0xC/0xB/0xA; kind 3 plays     */
/*   song 0x17 (houses), kind 4 song 0x12 (temple).  The scene id is   */
/*   stored at door-entity +0x22.                                      */
/* ------------------------------------------------------------------ */

#define DK_BUILDING_BANDS 32
#define DK_BUILDING_NONE  0xFFu

#define DK_INTERIOR_TYPE_SHOP ((i8)-2) /* 0xFE */

#define DK_BUILDING_KIND_MIN 1u
#define DK_BUILDING_KIND_MAX 4u

/* Interior scene ids by door kind (kind 1..4). */
static const u8 dk_interior_scene_by_kind[4] = { 0x0D, 0x0C, 0x0B, 0x0A };

/* ------------------------------------------------------------------ */
/* Sound events (IFGM driver interface; see NOTES.md).                 */
/*   sound_event(id): ids 0..0x58 and negatives to -0x23.              */
/*   DS:4668 priority byte table; DS:46CE handler-queue count;         */
/*   DS:7062 handler queue (4-byte far pointers); DS:46C2/46C6/46CA    */
/*   fixed vectors (engine defaults installed at img 0x1EC49).         */
/* The queue entry is just a far pointer; the queue's length is not    */
/* documented, so no struct is asserted for it.                        */
/* ------------------------------------------------------------------ */

#define DK_SOUND_ID_MIN (-0x23)
#define DK_SOUND_ID_MAX 0x58

/* ------------------------------------------------------------------ */
/* Copy protection (solved; the Steam build skips the prompt).         */
/* A u32 counter at DS:1B1A/1B1C increments once per gate call and     */
/* fires the code-wheel prompt when it equals exactly 0x4C1 (1217);    */
/* leading ja/jae tests make it one-shot per session.  DS:1B18 is a    */
/* companion flag, written and never read.                             */
/* ------------------------------------------------------------------ */

#define DK_COPYPROTECT_FIRE_COUNT 0x4C1u /* 1217 */

#endif /* DRAKKHEN_WORLD_H */
