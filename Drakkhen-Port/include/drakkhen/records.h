/*
 * records.h — the game's data records as C structs.
 *
 * Every layout here is byte-exact against the original DOS binary and the
 * user's own PERSO.SAV (see README.md in this directory for the
 * confirmed-vs-inferred list and the discrepancies found between the
 * QOL research docs while building these headers).
 *
 * DS addresses are for the VGA engine (DRAKM.CC1 chunk 1, DGROUP 0x1FD4).
 * The same record layouts are shared by the character creator (chunk 0),
 * which keeps its own copy of the item catalog at DS:0DA4.
 *
 * Recovered symbol names (from SYMBOLS.md / the named decompilation):
 *   party_records  DS:5A2E   4 x dk_char_record_t (monsters: DS:60E6)
 *   spell_table    DS:08C4   24 x dk_spell_record_t (slot 0 = no spell)
 *   item_catalog   DS:1F34   47 x dk_item_t
 *   weapon_catalog DS:201E   item_catalog[39] (the 8 weapons)
 *   class_index_map DS:1BAE  mask -> class index
 *   mp_class_table DS:1BB7   per-class MP base/per-level
 *   magictype_to_id DS:1BF9  magic-item type -> item id
 *   loot_tiers_armour  DS:1C0F   loot_tiers_weapons DS:1C3F
 *   id_to_nameindex    DS:1CBB   item id -> name ordinal
 */

#ifndef DRAKKHEN_RECORDS_H
#define DRAKKHEN_RECORDS_H

#include "drakkhen/types.h"

/* ------------------------------------------------------------------ */
/* Party / record counts                                               */
/* ------------------------------------------------------------------ */

#define DK_PARTY_SIZE      4      /* characters in the party */
#define DK_CHAR_RECORD_LEN 0x19Au /* 410 bytes */
#define DK_ITEM_SLOTS      8      /* slots per item array */
#define DK_SPELL_COUNT     23     /* real spells; table has 24 slots */
#define DK_SPELL_SLOTS     24     /* slot 0 = "no spell" dummy */
#define DK_SPELL_REC_LEN   14
#define DK_CATALOG_COUNT   47
#define DK_MAX_LEVEL       0x18u  /* 24, the level-up loop cap */
#define DK_MAX_HP          250u   /* engine clamp on max HP */
#define DK_MAX_MP          254u   /* engine clamp on max MP (0xFE) */

/* ------------------------------------------------------------------ */
/* dk_item_t — 6-byte item record.                                     */
/*                                                                     */
/* Three 8-slot arrays of these live in every character record:        */
/*   +0x64 items       (ordinary gear; slots 0/1 are a monster's       */
/*                      innate attack/defence, players start at 2)     */
/*   +0x94 magic_items (rings/sceptres/phials — built, not catalogued) */
/* The same 6 bytes are the item catalog's record format.              */
/*                                                                     */
/* Byte +4/+5 have a dual nature, and the docs disagree about them:    */
/*   - In the CATALOG, +4..+5 are a u16 little-endian PRICE (all       */
/*     catalog prices are < 256, so the high byte is always 0).        */
/*   - give_item() copies a catalog record into a free slot and then   */
/*     overwrites +5 with its quantity argument, and the inventory     */
/*     list draw displays byte +5 as the quantity (FUN_1b20_0819).     */
/*   So in an INVENTORY record +4 is the price (one byte is enough)    */
/*   and +5 is the quantity.  The creator's private catalog prices     */
/*   everything at 1, which is why every starting item reads 01 00.    */
/* ------------------------------------------------------------------ */

DK_PACKED_BEGIN
typedef struct DK_PACKED {
    u8 flags;   /* +0: bit7 worn, bit5 weapon, bit4 revealed in list,
                       low nibble = class mask allowed to use it */
    u8 variant; /* +1: for rings/sceptres/phials the spell index
                       (0 = empty phial); other items: see catalog */
    u8 power;   /* +2: damage/armour value for catalog items; for a
                       magic item, (type << 5) | arg */
    u8 id;      /* +3: item type id (0x04..0x44); 0 = free slot */
    u8 price;   /* +4: price in jade (catalog: low byte of u16 price) */
    u8 qty;     /* +5: quantity (inventory; catalog: price high byte) */
} dk_item_t;
DK_PACKED_END

DK_STATIC_ASSERT(sizeof(dk_item_t) == 6, "dk_item_t must be 6 bytes");
DK_STATIC_ASSERT(_Alignof(dk_item_t) == 1, "packed item alignment");
DK_STATIC_ASSERT(offsetof(dk_item_t, flags) == 0, "item flags");
DK_STATIC_ASSERT(offsetof(dk_item_t, variant) == 1, "item variant");
DK_STATIC_ASSERT(offsetof(dk_item_t, power) == 2, "item power");
DK_STATIC_ASSERT(offsetof(dk_item_t, id) == 3, "item id");
DK_STATIC_ASSERT(offsetof(dk_item_t, price) == 4, "item price");
DK_STATIC_ASSERT(offsetof(dk_item_t, qty) == 5, "item qty");

/* Item flag bits (byte +0). */
#define DK_ITEM_WORN      0x80u /* equipped */
#define DK_ITEM_WEAPON    0x20u /* a weapon: equipping it sets +0x56 */
#define DK_ITEM_REVEALED  0x10u /* shown in the inventory list */
#define DK_ITEM_CLASSMASK 0x0Fu /* low nibble: classes allowed to use */

/* Magic-item types (make_magic_item / magic_item_builder_core).
 * type -> id via magictype_to_id (DS:1BF9): 04 05 06 07 42 43.
 * Record byte +2 = (type << 5) | arg; byte +1 = spell variant
 * (0xFF forced when type == 4).  Type 3 -> id 0x07 = ring. */
#define DK_MAGIC_TYPE_SPELLBOOK 0u /* id 0x04 */
#define DK_MAGIC_TYPE_SCEPTRE   1u /* id 0x05 */
#define DK_MAGIC_TYPE_PHIAL     2u /* id 0x06 */
#define DK_MAGIC_TYPE_RING      3u /* id 0x07 */
#define DK_MAGIC_TYPE_42        4u /* id 0x42, unnamed kind */
#define DK_MAGIC_TYPE_43        5u /* id 0x43, unnamed kind */

/* ------------------------------------------------------------------ */
/* dk_spell_record_t — 14-byte spell record (spell_table, DS:08C4).    */
/*                                                                     */
/* SPELL INDEXING IS 1-BASED in the engine's own terms, and the table  */
/* has 24 slots: slot 0 is a dummy ("no spell" — its name pointer      */
/* aims at a NUL byte, minimum level 0) and slots 1..23 are the spells.      */
/* Proof: a magic item's variant byte IS the spell index, and a        */
/* RESTORE ring carries variant 18; slot 18's name pointer reads       */
/* RESTORE and its minimum level reads 10, matching the documented list.     */
/* NOTES.md's "rec = 0x08C4 + index*14" is right only with a 1-based   */
/* index; its spell list is in slot order 1..23, not 0..22.            */
/* ------------------------------------------------------------------ */

DK_PACKED_BEGIN
typedef struct DK_PACKED {
    dk_farptr_t name_ptr; /* +0: far ptr to the NUL-terminated name
                                 (DGROUP; see dk_spell_names) */
    u16 unk_04;           /* +4: low byte = class mask/flags,
                                 high byte (+5) = MP cost.  The field
                                 name is kept for layout stability;
                                 spells.c accessors decode it. */
    u16 unk_06;           /* +6: effect duration; 0x8000 bit means
                                 "level times the remaining bits" */
    u8 mp_cost;           /* +8: MINIMUM LEVEL to cast (the name is
                                 a historical mislabel, kept so the
                                 packed layout and existing callers
                                 do not churn; see spells.c) */
    u8 amount;            /* +9: damage or heal amount; high bit set
                                 on LIGHTNG (0x85), SHIELD/HEALMAJ
                                 (0x82), ANTIMAT (0x86) — meaning
                                 unconfirmed */
    u8 has_status;        /* +10: dispatch code (0 none, 1 moving
                                 effect, 31 dispel on DISPELL); the
                                 name is a historical mislabel */
    u8 status_type;       /* +11: status-effect type id (observed
                                 1, 4, 10, 11, 30, 33, 34; 4 only in
                                 the dummy slot 0) */
    u8 unk_0c;            /* +12: unknown (0 except LIGHTNG = 1) */
    u8 effect_id;         /* +13: animation/effect index */
} dk_spell_record_t;
DK_PACKED_END

DK_STATIC_ASSERT(sizeof(dk_spell_record_t) == 14, "spell record is 14B");
DK_STATIC_ASSERT(_Alignof(dk_spell_record_t) == 1, "packed spell alignment");
DK_STATIC_ASSERT(offsetof(dk_spell_record_t, name_ptr) == 0, "spell name");
DK_STATIC_ASSERT(offsetof(dk_spell_record_t, unk_04) == 4, "spell +4");
DK_STATIC_ASSERT(offsetof(dk_spell_record_t, unk_06) == 6, "spell +6");
DK_STATIC_ASSERT(offsetof(dk_spell_record_t, mp_cost) == 8, "spell MP");
DK_STATIC_ASSERT(offsetof(dk_spell_record_t, amount) == 9, "spell amount");
DK_STATIC_ASSERT(offsetof(dk_spell_record_t, has_status) == 10, "spell +10");
DK_STATIC_ASSERT(offsetof(dk_spell_record_t, status_type) == 11, "spell +11");
DK_STATIC_ASSERT(offsetof(dk_spell_record_t, unk_0c) == 12, "spell +12");
DK_STATIC_ASSERT(offsetof(dk_spell_record_t, effect_id) == 13, "spell +13");

/* Spell indices (1-based; 0 = no spell).  Names live at DS:0AA1. */
typedef enum {
    DK_SPELL_NONE = 0,
    DK_SPELL_HEALMIN = 1,
    DK_SPELL_CURE,
    DK_SPELL_LIGHTNG,
    DK_SPELL_INVISIB,
    DK_SPELL_LIGHT,
    DK_SPELL_STRENGH,
    DK_SPELL_LANGUAG,
    DK_SPELL_SHIELD,
    DK_SPELL_HEALMAJ,
    DK_SPELL_UNLOCK,
    DK_SPELL_ANTIMAT,
    DK_SPELL_LOCK,
    DK_SPELL_PARALYS,
    DK_SPELL_DISPELL,
    DK_SPELL_CONFUSI,
    DK_SPELL_SPEED,
    DK_SPELL_ISOLATI,
    DK_SPELL_RESTORE,
    DK_SPELL_ANTIMAG,
    DK_SPELL_RESUREC,
    DK_SPELL_BLINDNE,
    DK_SPELL_TELEPOR,
    DK_SPELL_IMPROV
} dk_spell_index_t;

/* Spell names in slot order (slot 0 is the empty dummy name). */
static const char *const dk_spell_names[DK_SPELL_SLOTS] = {
    "", "HEALMIN", "CURE", "LIGHTNG", "INVISIB", "LIGHT", "STRENGH",
    "LANGUAG", "SHIELD", "HEALMAJ", "UNLOCK", "ANTIMAT", "LOCK",
    "PARALYS", "DISPELL", "CONFUSI", "SPEED", "ISOLATI", "RESTORE",
    "ANTIMAG", "RESUREC", "BLINDNE", "TELEPOR", "IMPROV"
};

/* The spell table itself, byte-exact from the Steam binary
 * (DS:08C4, 24 records).  The name_ptr fields are DGROUP far pointers
 * (segment 0x1FD4) and are only meaningful against the original binary;
 * use dk_spell_names for display.  Minimum levels read from +8 match
 * the documented list exactly once the 1-based indexing is applied:
 * HEALMIN/CURE/LIGHTNG/INVISIB 1; LIGHT/STRENGH/LANGUAG/SHIELD/UNLOCK/
 * SPEED 2; HEALMAJ 3; ANTIMAT 4; LOCK/PARALYS 5; TELEPOR 6; DISPELL 7;
 * CONFUSI/ISOLATI 8; RESTORE/ANTIMAG/RESUREC 10; BLINDNE 12; IMPROV 15.
 */
static const dk_spell_record_t dk_spell_table[DK_SPELL_SLOTS] = {
    /* slot 0: dummy ("no spell") */
    { { 0x0AA0, DK_DGROUP_SEG },     0, 0x0000,  0, 0x06, 1,  4, 0, 19 },
    /* 1 HEALMIN */ { { 0x0AA1, DK_DGROUP_SEG },  1164, 0x0000,  1, 0x04, 1, 30, 0,  1 },
    /* 2 CURE    */ { { 0x0AA9, DK_DGROUP_SEG },  1352, 0x0001,  1, 0x01, 0,  0, 0, 32 },
    /* 3 LIGHTNG */ { { 0x0AAE, DK_DGROUP_SEG },  1036, 0x0000,  1, 0x85, 1,  1, 1, 29 },
    /* 4 INVISIB */ { { 0x0AB6, DK_DGROUP_SEG },  3023, 0x8140,  1, 0x00, 0,  0, 0,  9 },
    /* 5 LIGHT   */ { { 0x0ABE, DK_DGROUP_SEG },   332, 0x0258,  2, 0x02, 0,  0, 0, 21 },
    /* 6 STRENGH */ { { 0x0AC4, DK_DGROUP_SEG },  2703, 0x80C8,  2, 0x01, 0,  0, 0,  3 },
    /* 7 LANGUAG */ { { 0x0ACC, DK_DGROUP_SEG },  3276, 0x00C8,  2, 0x00, 0,  0, 0, 12 },
    /* 8 SHIELD  */ { { 0x0AD4, DK_DGROUP_SEG },  1740, 0x806E,  2, 0x82, 0,  0, 0, 22 },
    /* 9 HEALMAJ */ { { 0x0ADB, DK_DGROUP_SEG },  5128, 0x0000,  3, 0x82, 0,  0, 0, 30 },
    /* 10 UNLOCK */ { { 0x0AE3, DK_DGROUP_SEG },  2118, 0x0000,  2, 0x00, 0,  0, 0, 17 },
    /* 11 ANTIMAT*/ { { 0x0AEA, DK_DGROUP_SEG },  1292, 0x0001,  4, 0x86, 1, 33, 0, 33 },
    /* 12 LOCK   */ { { 0x0AF2, DK_DGROUP_SEG },  2628, 0x0000,  5, 0x00, 0,  0, 0, 18 },
    /* 13 PARALYS*/ { { 0x0AF7, DK_DGROUP_SEG },  2564, 0x0190,  5, 0x00, 1, 11, 0, 11 },
    /* 14 DISPELL*/ { { 0x0AFF, DK_DGROUP_SEG },  7752, 0x0001,  7, 0x01, 31, 0, 0, 31 },
    /* 15 CONFUSI*/ { { 0x0B07, DK_DGROUP_SEG },  1028, 0x80C8,  8, 0x00, 1, 10, 0, 10 },
    /* 16 SPEED  */ { { 0x0B0F, DK_DGROUP_SEG },  4812, 0x01F4,  2, 0x00, 0,  0, 0,  2 },
    /* 17 ISOLATI*/ { { 0x0B15, DK_DGROUP_SEG },  5192, 0x8064,  8, 0x00, 1,  1, 0, 13 },
    /* 18 RESTORE*/ { { 0x0B1D, DK_DGROUP_SEG }, 10248, 0x0000, 10, 0x00, 0,  0, 0, 20 },
    /* 19 ANTIMAG*/ { { 0x0B25, DK_DGROUP_SEG }, 10308, 0x8064, 10, 0x00, 0,  0, 0, 14 },
    /* 20 RESUREC*/ { { 0x0B2D, DK_DGROUP_SEG }, 12872, 0x0001, 10, 0x01, 0,  0, 0, 23 },
    /* 21 BLINDNE*/ { { 0x0B35, DK_DGROUP_SEG },  6540, 0x803C, 12, 0x00, 1, 34, 0, 34 },
    /* 22 TELEPOR*/ { { 0x0B3D, DK_DGROUP_SEG },  7756, 0x0001,  6, 0x00, 0,  0, 0, 15 },
    /* 23 IMPROV */ { { 0x0B45, DK_DGROUP_SEG }, 25800, 0x0001, 15, 0x00, 0,  0, 0, 16 }
};

/* ------------------------------------------------------------------ */
/* dk_eng_mover_t — the 16-byte movement state.  It lives at char      */
/* record +0x24 (its first two bytes ARE the record's                  */
/* sprite_x/sprite_y; the divisor u16 at +14 is record +0x32) and,     */
/* identically, in the first 16 bytes of a spell-effect slot (below).  */
/* Defined here, not in combat.h, so the effect slot can name it as    */
/* a union member (Stage 2w).  (The 15-byte figure in old session      */
/* notes was an arithmetic slip: the divisor is a u16 at +14, so the   */
/* mover spans +0x24..+0x33 of a record.)                              */
/* ------------------------------------------------------------------ */

DK_PACKED_BEGIN
typedef struct DK_PACKED {
    u8  cur_x;   /* +0x00: current sprite x (== record sprite_x) */
    u8  cur_y;   /* +0x01: current sprite y (== record sprite_y) */
    u16 tgt_x;   /* +0x02: target x */
    u16 tgt_y;   /* +0x04: target y */
    u8  dx_abs;  /* +0x06: |dx| (byte-truncated) */
    u8  dy_abs;  /* +0x07: |dy| (byte-truncated) */
    u8  step;    /* +0x08: step countdown */
    u8  dominant;/* +0x09: 1 if |dy| < |dx| */
    u16 accum;   /* +0x0A: Bresenham accumulator */
    i8  sx;      /* +0x0C: signed x step */
    i8  sy;      /* +0x0D: signed y step */
    u16 divisor; /* +0x0E: step divisor (record +0x32) */
} dk_eng_mover_t;
DK_PACKED_END

DK_STATIC_ASSERT(sizeof(dk_eng_mover_t) == 16, "mover is 16 bytes");
DK_STATIC_ASSERT(_Alignof(dk_eng_mover_t) == 1, "packed mover alignment");
DK_STATIC_ASSERT(offsetof(dk_eng_mover_t, tgt_x) == 2, "mover tgt_x");
DK_STATIC_ASSERT(offsetof(dk_eng_mover_t, accum) == 10, "mover accum");
DK_STATIC_ASSERT(offsetof(dk_eng_mover_t, divisor) == 14, "mover divisor");

/* ------------------------------------------------------------------ */
/* dk_spell_effect_t — a live spell-effect slot (0x1A = 26 bytes).     */
/* 8 per character at char+0xC4, built by effect_slot_build            */
/* (28a0:0043) and effect_slot_build_2 (28a0:0096).  The "third 8x6    */
/* array" label in the later NOTES.md table is wrong: the decompiled   */
/* code indexes these with stride 0x1A (param_1 * 0x1a + 0xc4), and    */
/* 8 x 0x1A exactly fills +0xC4..+0x194.                               */
/*                                                                     */
/* The first 16 bytes ARE a dk_eng_mover_t: unk_00 is cur_x/cur_y,     */
/* x/y are tgt_x/tgt_y, unk_06 holds dx_abs/dy_abs/step/dominant/      */
/* accum, and the flags dword's low bytes are sx/sy with its high      */
/* word as the divisor.  That dual view is a union member (Stage 2w    */
/* aliasing audit): flags (u32) vs divisor (u16) / sx,sy (i8) is an    */
/* incompatible non-char overlap, so casting the slot to               */
/* dk_eng_mover_t * was the tree's only -Wstrict-aliasing hit;         */
/* &slot->mover is defined representation punning on C11/GCC/Clang/    */
/* MSVC.  The anonymous inner struct is tagged DK_PACKED as well:      */
/* packed does not propagate to nested struct types on GCC/Clang,      */
/* and without the tag its alignment would round the slot to 28B.      */
/* ------------------------------------------------------------------ */

DK_PACKED_BEGIN
typedef struct DK_PACKED {
    union {
        dk_eng_mover_t mover; /* +0x00..+0x0F: the mover view */
        struct DK_PACKED {
            u8  unk_00[2];  /* +0x00: unknown */
            u16 x;          /* +0x02: effect x (copied from char sprite x) */
            u16 y;          /* +0x04: effect y (copied from char sprite y) */
            u8  unk_06[6];  /* +0x06..0x0B: unknown */
            u32 flags;      /* +0x0C: flag dword */
            u16 duration;   /* +0x10: duration counter (set to 50 = 0x32) */
            u8  spell_idx;  /* +0x12: spell index (1-based) */
            u8  fired_once; /* +0x13: cleared by effect_slot_build */
            u8  unk_14;     /* +0x14: unknown */
            u8  unk_15;     /* +0x15: set to 0xFF by effect_slot_build_2 */
            u8  rec_0a;     /* +0x16: copied from spell record +10 */
            u8  rec_0b;     /* +0x17: copied from spell record +11 */
            u8  rec_0c;     /* +0x18: copied from spell record +12 */
            u8  rec_0d;     /* +0x19: copied from spell record +13 */
        };
    };
} dk_spell_effect_t;
DK_PACKED_END

DK_STATIC_ASSERT(sizeof(dk_spell_effect_t) == 0x1A, "effect slot is 26B");
DK_STATIC_ASSERT(_Alignof(dk_spell_effect_t) == 1, "packed effect alignment");
DK_STATIC_ASSERT(offsetof(dk_spell_effect_t, mover) == 0, "effect mover");
DK_STATIC_ASSERT(offsetof(dk_spell_effect_t, x) == 0x02, "effect x");
DK_STATIC_ASSERT(offsetof(dk_spell_effect_t, y) == 0x04, "effect y");
DK_STATIC_ASSERT(offsetof(dk_spell_effect_t, flags) == 0x0C, "effect flags");
DK_STATIC_ASSERT(offsetof(dk_spell_effect_t, duration) == 0x10, "effect dur");
DK_STATIC_ASSERT(offsetof(dk_spell_effect_t, spell_idx) == 0x12, "effect spell");
DK_STATIC_ASSERT(offsetof(dk_spell_effect_t, fired_once) == 0x13, "effect fired");
DK_STATIC_ASSERT(offsetof(dk_spell_effect_t, rec_0a) == 0x16, "effect +16");

#define DK_EFFECT_SLOTS 8
#define DK_EFFECT_DURATION_NEW 50u /* 0x32, set by effect_slot_build_2 */

/* ------------------------------------------------------------------ */
/* Classes.                                                            */
/*                                                                     */
/* +0x37 holds a class MASK (1 fighter, 2 scout, 4 mage, 8 priest),   */
/* not an index.  The true class index 0..3 comes from                 */
/* class_index_map (DS:1BAE) indexed by (mask & 0x1F).  +0x38 is the   */
/* class GROUP (fighter/scout 6, mage/priest 1).  The 8-entry class    */
/* NAME table (Fighter, Scout, Magician, Priest, Amazon, Scout,       */
/* Sorceress, Priestess) is a separate, display-only list — the early  */
/* NOTES.md reading of +0x56 as a "class/portrait id" was wrong:       */
/* +0x56 is the held-weapon slot (see below).                          */
/* ------------------------------------------------------------------ */

#define DK_CLASS_MASK_FIGHTER 0x01u
#define DK_CLASS_MASK_SCOUT   0x02u
#define DK_CLASS_MASK_MAGE    0x04u
#define DK_CLASS_MASK_PRIEST  0x08u

#define DK_CLASS_GROUP_MARTIAL 6u /* fighter, scout */
#define DK_CLASS_GROUP_CASTER  1u /* mage, priest */

typedef enum {
    DK_CLASS_FIGHTER = 0,
    DK_CLASS_SCOUT,
    DK_CLASS_MAGE,
    DK_CLASS_PRIEST
} dk_class_index_t;

/* class_index_map (DS:1BAE): mask & 0x1F -> class index 0..3.
 * Only masks 1/2/4/8 are meaningful; the rest read 0. */
static const u8 dk_class_index_map[9] = { 0, 0, 1, 0, 2, 0, 0, 0, 3 };

/* MP formula table (DS:1BB7): per class, { base, per-level }.
 * Creation sets max MP = base (a level-1 party reads exactly
 * 3/5/16/24 in the user's save).  On level-up to level L the engine
 * recomputes max MP = base + per_level * L, clamped to 254 — so
 * NOTES.md's "base + per*level" describes the level-up path, not the
 * level-1 starting value. */
static const u8 dk_mp_class_table[4][2] = {
    { 3, 2 },   /* fighter */
    { 5, 1 },   /* scout   */
    { 16, 11 }, /* mage    */
    { 24, 9 }   /* priest  */
};

/* First-level XP thresholds (DS:1D34), per class index.  The level-up
 * loop starts from these and grows the threshold geometrically. */
static const u16 dk_xp_threshold_first[4] = { 510, 480, 660, 610 };

/* Class stat templates (DS:1BBF): 8 classes x 6 stats.  At creation
 * each stat = template byte + rand(0..3); max HP = 4*T + rand(4*T)
 * where T is... (see NOTES.md — the template values do not look like
 * plain starting stats; cls6 Sorceress reads 54,48,45,44,39,33, far
 * above the others.  Treat as byte-exact data, semantics open.) */
static const u8 dk_class_templates[8][6] = {
    { 9, 6, 7, 3, 2, 5 },      /* 0 Fighter   */
    { 10, 8, 7, 3, 2, 7 },     /* 1 Scout     */
    { 12, 10, 10, 6, 5, 12 },  /* 2 Magician  */
    { 16, 13, 12, 12, 9, 13 }, /* 3 Priest    */
    { 20, 16, 16, 18, 16, 18 },/* 4 Amazon    */
    { 23, 19, 20, 22, 20, 20 },/* 5 Scout (f) */
    { 54, 48, 45, 44, 39, 33 },/* 6 Sorceress */
    { 30, 20, 15, 11, 7, 3 }   /* 7 Priestess */
};

/* Magic-item type -> item id (DS:1BF9). */
static const u8 dk_magictype_to_id[6] = { 0x04, 0x05, 0x06, 0x07, 0x42, 0x43 };

/* Loot tier tables: 8 rows x 6 columns of catalog indices.
 * Armour rows index item_catalog directly; weapon rows index
 * weapon_catalog (catalog records 39..46), so weapon row 3 (all 7)
 * is all-bow.  These drive random drops only, never starting gear. */
static const u8 dk_loot_tiers_armour[8][6] = {
    { 25, 25, 26, 27, 28, 29 },
    { 7, 8, 9, 10, 11, 12 },
    { 19, 20, 21, 22, 23, 24 },
    { 0, 1, 0, 1, 1, 1 },
    { 13, 16, 14, 17, 15, 18 },
    { 30, 31, 31, 32, 32, 33 },
    { 34, 34, 35, 36, 37, 38 },
    { 3, 4, 5, 6, 2, 2 }
};
static const u8 dk_loot_tiers_weapons[8][6] = {
    { 0, 0, 0, 0, 0, 0 },
    { 1, 1, 1, 2, 2, 3 },
    { 6, 6, 6, 6, 6, 6 },
    { 7, 7, 7, 7, 7, 7 }, /* all bow */
    { 5, 5, 5, 5, 5, 5 },
    { 1, 2, 2, 3, 3, 3 },
    { 1, 2, 2, 4, 4, 4 },
    { 0, 0, 1, 0, 2, 2 }
};

/* id -> name ordinal (DS:1CBB), for item ids 0x04..0x44 (65 entries).
 * Name ordinal = table[id - 4] & 0x7F; the high bit (0x80) is a flag
 * the name display tests (FUN_2435_087d) — meaning unconfirmed. */
static const u8 dk_id_to_nameindex[65] = {
    128, 129, 2, 131, 4, 4, 5, 5, 6, 7, 8, 137, 137, 10, 10, 10, 10,
    10, 10, 11, 11, 11, 11, 11, 11, 12, 12, 12, 12, 12, 12, 141, 141,
    141, 141, 141, 141, 141, 141, 141, 141, 142, 142, 142, 142, 143,
    143, 143, 143, 143, 16, 16, 17, 17, 18, 18, 147, 20, 149, 22, 22,
    151, 24, 25
};

/* ------------------------------------------------------------------ */
/* The item catalog (DS:1F34): 47 records x 6 bytes, byte-exact from   */
/* the Steam binary.  Item code = catalog index + 4; armour codes      */
/* 4..0x2A index here directly, weapon codes 0x2B+ index               */
/* weapon_catalog (records 39..46).  The bow is record 46 (code 50).  */
/* In the catalog, the (+4,+5) pair is the u16 LE price (high byte 0); */
/* the struct's qty field therefore reads the price high byte here.    */
/* The character creator (chunk 0) has its own copy at DS:0DA4 with    */
/* every price set to 1 — that is why starting gear reads 01 00.       */
/* ------------------------------------------------------------------ */

static const dk_item_t dk_item_catalog[DK_CATALOG_COUNT] = {
    /* flags var pow id  price qty   */ /* idx code */
    { 0x4F, 1,   0, 0x08, 1, 0 }, /*  0    4  shoes      */
    { 0x4F, 2,   0, 0x0A, 2, 0 }, /*  1    5  boots      */
    { 0x4F, 6,  50, 0x0C, 7, 0 }, /*  2    6             */
    { 0x4F, 1,   0, 0x0D, 1, 0 }, /*  3    7             */
    { 0x4F, 2,   0, 0x0E, 2, 0 }, /*  4    8  jacket     */
    { 0x4F, 4,   0, 0x0F, 3, 0 }, /*  5    9  leather    */
    { 0x4F, 5,  40, 0x10, 8, 0 }, /*  6   10             */
    { 0x43, 10, 60, 0x11, 11, 0 },/*  7   11  cuirass    */
    { 0x43, 14, 70, 0x12, 20, 0 },/*  8   12  cuirass    */
    { 0x47, 20, 90, 0x13, 40, 0 },/*  9   13  cuirass    */
    { 0x4B, 30, 120, 0x14, 80, 0 },/* 10  14  cuirass    */
    { 0x43, 35, 150, 0x15, 120, 0 },/* 11 15  cuirass    */
    { 0x43, 40, 200, 0x16, 220, 0 },/* 12 16  cuirass    */
    { 0x48, 4,  30, 0x17, 2, 0 }, /* 13   17  priest robe */
    { 0x48, 8,  60, 0x18, 12, 0 },/* 14   18  robe       */
    { 0x48, 14, 90, 0x19, 22, 0 },/* 15   19  robe       */
    { 0x44, 4,  30, 0x1A, 2, 0 }, /* 16   20  mage robe  */
    { 0x44, 8,  60, 0x1B, 9, 0 }, /* 17   21  robe       */
    { 0x44, 12, 90, 0x1C, 19, 0 },/* 18   22  robe       */
    { 0x4B, 10, 50, 0x1D, 7, 0 }, /* 19   23  greave     */
    { 0x4B, 14, 60, 0x1E, 19, 0 },/* 20   24  greave     */
    { 0x47, 20, 70, 0x1F, 30, 0 },/* 21   25  greave     */
    { 0x43, 30, 90, 0x20, 50, 0 },/* 22   26  greave     */
    { 0x4F, 35, 120, 0x21, 120, 0 },/* 23 27  greave     */
    { 0x43, 40, 140, 0x22, 180, 0 },/* 24 28  greave     */
    { 0x43, 6,  30, 0x23, 3, 0 }, /* 25   29  helmet     */
    { 0x43, 8,  40, 0x25, 7, 0 }, /* 26   30  helmet     */
    { 0x43, 10, 50, 0x27, 13, 0 },/* 27   31  helmet     */
    { 0x43, 14, 60, 0x29, 20, 0 },/* 28   32  helmet     */
    { 0x43, 20, 70, 0x2B, 40, 0 },/* 29   33  helmet     */
    { 0x4F, 5,  20, 0x2D, 2, 0 }, /* 30   34  buckler    */
    { 0x4F, 6,  30, 0x2E, 4, 0 }, /* 31   35  shield     */
    { 0x4F, 8,  40, 0x2F, 9, 0 }, /* 32   36  shield     */
    { 0x4F, 10, 50, 0x30, 18, 0 },/* 33   37  shield     */
    { 0x4F, 8,  40, 0x31, 17, 0 },/* 34   38  shield     */
    { 0x4B, 14, 50, 0x32, 21, 0 },/* 35   39  shield     */
    { 0x43, 16, 70, 0x33, 44, 0 },/* 36   40  shield     */
    { 0x4F, 20, 90, 0x34, 80, 0 },/* 37   41  shield     */
    { 0x4F, 25, 120, 0x35, 170, 0 },/* 38 42  shield     */
    { 0x2F, 2,   5, 0x36, 2, 0 }, /* 39   43  dagger     */
    { 0x2F, 2,   8, 0x38, 4, 0 }, /* 40   44  sword      */
    { 0x2B, 2,  13, 0x3A, 7, 0 }, /* 41   45  sword lg   */
    { 0x21, 2,  32, 0x3C, 20, 0 },/* 42   46  sabre      */
    { 0x23, 2,  55, 0x3D, 100, 0 },/* 43 47  drags (dragon sword) */
    { 0x2F, 2,   8, 0x3E, 1, 0 }, /* 44   48  rod        */
    { 0x2F, 2,   6, 0x3F, 1, 0 }, /* 45   49  bludgeon   */
    { 0x2F, 1,   6, 0x41, 8, 0 }  /* 46   50  bow ("arch") */
};

/* Weapon sub-catalog (DS:201E): catalog records 39..46. */
#define DK_WEAPON_CATALOG (&dk_item_catalog[39])
#define DK_WEAPON_COUNT   8

/* Item code <-> catalog index.  Codes 4..0x2A are armour (index
 * code-4); codes 0x2B+ are weapons (index code-0x2B into the weapon
 * sub-catalog).  Note the code is NOT the record's id byte: the id
 * byte is a separate namespace (see dk_id_to_nameindex). */
#define DK_ITEM_CODE_MIN 4u
#define DK_ITEM_CODE_MAX 50u /* bow */

/* ------------------------------------------------------------------ */
/* dk_char_record_t — the 0x19A-byte character record.                 */
/*                                                                     */
/* Party array: 4 records at DS:5A2E (party_records), also in          */
/* PERSO.SAV at file +4.  A second array with the same stride holds    */
/* monsters/NPCs at DS:60E6.  Monsters share the layout family: their  */
/* +0x18 is the remaining XP pool dword and +0x51 is their HP.         */
/*                                                                     */
/* Field status: "observed" values are from the user's PERSO.SAV       */
/* (a fresh level-1 party: NIKKY/ROMUALD/MALIKA/WILLOW).  Unknown      */
/* bytes are named unk_* with their observed values in comments; they  */
/* are part of the layout and must round-trip through saves.           */
/* ------------------------------------------------------------------ */

DK_PACKED_BEGIN
typedef struct DK_PACKED {
    char name[7];        /* +0x00: name, 6 chars + NUL */
    u8   unk_07[5];      /* +0x07: unknown, observed 0 */
    u32  effect_flags;   /* +0x0C: passive-effect bits.  High word
                                (+0x0E): 0x0400 set while a status
                                effect is active, 0x0800 gates the
                                level-up routine, 0x6000 Recuperation
                                (ORed in by the loader and by temple
                                healing).  Low word observed 0x16
                                (fighter/mage) / 0x12 (scout/priest),
                                meaning unknown. */
    u32  jades;          /* +0x10: money, 32-bit little-endian */
    u32  experience;     /* +0x14: experience points */
    u32  xp_pool;        /* +0x18: monster records only: remaining
                                XP pool; 0 in party records */
    u8   unk_1c[8];      /* +0x1C..0x23: unknown, observed 0 */
    /* +0x24..0x35: the mover view (Stage 2x).  Bytes +0x24..0x33
     * ARE a dk_eng_mover_t (sprite_x/sprite_y are its cur_x/cur_y,
     * unk_32[0..1] its divisor); unk_32[2..3] (+0x34/+0x35, sprite
     * half-width/height) sit just past the mover.  Modelling the
     * dual view as a union member -- exactly as the spell-effect
     * slot does -- makes &rec->mover defined representation
     * punning instead of a cast overlaying u16 mover fields on
     * declared u8 storage.  The anonymous inner struct is tagged
     * DK_PACKED: packed does not propagate to nested struct types
     * on GCC/Clang (Stage 2w).  Layout is unchanged and pinned by
     * the offsetof asserts below. */
    union {
        dk_eng_mover_t mover; /* +0x24..0x33: the mover view */
        struct DK_PACKED {
            u8   sprite_x;       /* +0x24: sprite screen x (deployed) */
            u8   sprite_y;       /* +0x25: sprite screen y (deployed) */
            u8   unk_26[12];     /* +0x26..0x31: mover tgt/step/accum/sx/sy */
            u8   unk_32[4];      /* +0x32..0x35: divisor lo/hi, then
                                    half-width/half-height; observed
                                    02 00 06 03 */
        };
    };
    u8   hp_regen_countdown; /* +0x36: HP regen countdown; at 0 grants
                                +1 HP and resets to 0xDC - 4*level */
    u8   class_mask;     /* +0x37: class bitmask (1/2/4/8) */
    u8   class_group;    /* +0x38: class group (6 martial, 1 caster) */
    u8   unk_39;         /* +0x39: unknown; loader ORs 0x11 into it */
    u8   unk_3a;         /* +0x3A: unknown, observed 0 */
    u8   class_mask_monster; /* +0x3B: monster class mask; 0 for party
                                (loader clears it) */
    u8   unk_3c[2];      /* +0x3C..0x3D: unknown, observed 0 */
    u8   unk_3e;         /* +0x3E: unknown; loader clears it */
    u8   unk_3f[3];      /* +0x3F..0x41: unknown, observed 0 */
    u8   stats[6];       /* +0x42..0x47: the six stats (STR CON INT
                                + three unnamed).  Stock stats never
                                grow on level-up; only the IMPROV
                                spell adds +1 to a random one. */
    u8   unk_48;         /* +0x48: unknown, 0 in saves.  NOTES.md
                                reports the spell code adding/
                                subtracting at [target+0x48] — likely
                                a combat scratch field, not the
                                stored HP (which is +0x51). */
    u8   unk_49[5];      /* +0x49..0x4D: unknown, observed 0 */
    u8   unk_4e;         /* +0x4E: monster slot id 0..3 (set by
                            create_monster; indexes id_table_5990 and
                            the 0x57FA timer table).  Party records
                            carry 1 (creator); a corrupt save byte
                            here only reaches flat-DGROUP 0x57FA
                            accesses and the guarded 1f9d:000b. */
    u8   hp_max;         /* +0x4F: max HP (clamp 250) */
    u8   unk_50;         /* +0x50: unknown, observed 0 */
    u8   hp_cur;         /* +0x51: current HP; 0 = dead (the alive
                                check) */
    u8   level_highest;  /* +0x52: highest level reached */
    u8   level;          /* +0x53: current level (max 24) */
    u8   unk_54[2];      /* +0x54..0x55: unknown, observed 20 00 */
    u8   held_weapon_slot; /* +0x56: item-slot index of the wielded
                                weapon; 0x7F = empty-handed.  The
                                early NOTES.md reading of this byte
                                as a class/portrait id was wrong. */
    u8   held_other;     /* +0x57: unknown; stays 0x7F even with a
                                shield worn */
    u8   mp_regen_countdown; /* +0x58: MP regen countdown; at 0 grants
                                +1 MP and resets to 0x78 - 4*level */
    u8   unk_59[2];      /* +0x59..0x5A: unknown, observed 01 00 */
    u8   mp_cur;         /* +0x5B: current MP (the regen/spend code
                                adds to and clamps this byte) */
    u8   mp_max;         /* +0x5C: max MP (the clamp; set by the
                                level-up routine) */
    u8   unk_5d[3];      /* +0x5D..0x5F: unknown, observed 0 */
    dk_farptr_t runtime_ptr; /* +0x60: runtime far pointer, written
                                by the loader from DS:1ED8/1EDA;
                                0 in saves */
    dk_item_t items[DK_ITEM_SLOTS];       /* +0x64: ordinary gear */
    dk_item_t magic_items[DK_ITEM_SLOTS]; /* +0x94: rings/sceptres/
                                                 phials */
    dk_spell_effect_t effects[DK_EFFECT_SLOTS]; /* +0xC4: live spell
                                                 effects, 0x1A each */
    u8   unk_194[6];     /* +0x194..0x199: unknown tail, observed 0 */
} dk_char_record_t;
DK_PACKED_END

DK_STATIC_ASSERT(sizeof(dk_char_record_t) == DK_CHAR_RECORD_LEN,
                 "character record must be 0x19A bytes");
DK_STATIC_ASSERT(_Alignof(dk_char_record_t) == 1,
                 "packed char record alignment");
DK_STATIC_ASSERT(offsetof(dk_char_record_t, name) == 0x00, "char name");
DK_STATIC_ASSERT(offsetof(dk_char_record_t, effect_flags) == 0x0C, "char efflags");
DK_STATIC_ASSERT(offsetof(dk_char_record_t, jades) == 0x10, "char jades");
DK_STATIC_ASSERT(offsetof(dk_char_record_t, experience) == 0x14, "char xp");
DK_STATIC_ASSERT(offsetof(dk_char_record_t, xp_pool) == 0x18, "char xppool");
DK_STATIC_ASSERT(offsetof(dk_char_record_t, sprite_x) == 0x24, "char sprx");
DK_STATIC_ASSERT(offsetof(dk_char_record_t, mover) == 0x24, "char mover");
DK_STATIC_ASSERT(offsetof(dk_char_record_t, unk_26) == 0x26, "char unk26");
DK_STATIC_ASSERT(offsetof(dk_char_record_t, unk_32) == 0x32, "char unk32");
DK_STATIC_ASSERT(offsetof(dk_char_record_t, sprite_y) == 0x25, "char spry");
DK_STATIC_ASSERT(offsetof(dk_char_record_t, hp_regen_countdown) == 0x36, "char hpregen");
DK_STATIC_ASSERT(offsetof(dk_char_record_t, class_mask) == 0x37, "char classmask");
DK_STATIC_ASSERT(offsetof(dk_char_record_t, class_group) == 0x38, "char classgrp");
DK_STATIC_ASSERT(offsetof(dk_char_record_t, class_mask_monster) == 0x3B, "char monstermask");
DK_STATIC_ASSERT(offsetof(dk_char_record_t, stats) == 0x42, "char stats");
DK_STATIC_ASSERT(offsetof(dk_char_record_t, hp_max) == 0x4F, "char hpmax");
DK_STATIC_ASSERT(offsetof(dk_char_record_t, hp_cur) == 0x51, "char hpcur");
DK_STATIC_ASSERT(offsetof(dk_char_record_t, level_highest) == 0x52, "char highlvl");
DK_STATIC_ASSERT(offsetof(dk_char_record_t, level) == 0x53, "char level");
DK_STATIC_ASSERT(offsetof(dk_char_record_t, held_weapon_slot) == 0x56, "char heldwpn");
DK_STATIC_ASSERT(offsetof(dk_char_record_t, held_other) == 0x57, "char heldother");
DK_STATIC_ASSERT(offsetof(dk_char_record_t, mp_regen_countdown) == 0x58, "char mpregen");
DK_STATIC_ASSERT(offsetof(dk_char_record_t, mp_cur) == 0x5B, "char mpcur");
DK_STATIC_ASSERT(offsetof(dk_char_record_t, mp_max) == 0x5C, "char mpmax");
DK_STATIC_ASSERT(offsetof(dk_char_record_t, runtime_ptr) == 0x60, "char runtimeptr");
DK_STATIC_ASSERT(offsetof(dk_char_record_t, items) == 0x64, "char items");
DK_STATIC_ASSERT(offsetof(dk_char_record_t, magic_items) == 0x94, "char magicitems");
DK_STATIC_ASSERT(offsetof(dk_char_record_t, effects) == 0xC4, "char effects");

/* Effect-flag bits (dk_char_record_t.effect_flags, dword at +0x0C).
 * The engine manipulates these as the HIGH WORD at +0x0E; the values
 * below are the dword equivalents. */
#define DK_EFF_STATUS_ACTIVE 0x04000000u /* a status effect is live */
#define DK_EFF_LEVELUP_OK    0x08000000u /* level-up routine gate */
#define DK_EFF_RECUPERATION  0x60000000u /* Recuperation (temple/load) */

/* Regen countdown resets (deployed loops only — the packed world view
 * never regenerates in stock Drakkhen). */
#define DK_HP_REGEN_BASE 0xDCu /* reset = 0xDC - 4*level */
#define DK_MP_REGEN_BASE 0x78u /* reset = 0x78 - 4*level */

/* Empty-hand marker for held_weapon_slot / held_other. */
#define DK_HELD_EMPTY 0x7Fu

#endif /* DRAKKHEN_RECORDS_H */
