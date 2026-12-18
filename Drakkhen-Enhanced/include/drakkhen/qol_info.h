/*
 * qol_info.h -- QoL display information: spell subtitles and item
 * identification / comparison (QoL items 2 and 3).
 *
 * Display-only and RNG-neutral: nothing here mutates game state,
 * rolls dice, or hooks the engine.  The parent/integration layer
 * decides where the formatted strings are drawn.
 *
 * SPELL NAMES ARE THE ORIGINAL NAMES, UNCHANGED (explicit user
 * direction): HEALMIN, LIGHTNG, INVISIB, ...  The plain-English
 * text is a subtitle shown alongside the original name, never a
 * replacement for it.
 *
 * Sources for the spell table:
 *   - Names, MP cost, minimum level, class mask, duration word and
 *     amount byte are read at run time from dk_spell_table /
 *     dk_spell_names in records.h (byte-exact spell table DS:08C4,
 *     24 slots, slot 0 = dummy, slots 1..23 = the 23 spells).
 *     MP cost is record byte +5 (high byte of unk_04); byte +8
 *     (the field mislabelled mp_cost) is the minimum level.  See
 *     src/engine/spells/NOTES.md divergence #2 and
 *     tools/mechanics/dk_mechanics.py SPELLS (same 23 name/cost
 *     pairs, binary-verified there).
 *   - Subtitle/target text is from the effect handlers in
 *     src/engine/spells/spells.c (handler id = record byte +13)
 *     and tools/mechanics/MECHANICS_MODEL.md (spell damage, SHIELD
 *     armour base level*4+10, LIGHTNG/ANTIMAT kind immunity).
 *   - Hotkeys: the original spell-hotkey byte table at DGROUP
 *     0x2855, indexed by Set-1 scancode (screens.c 261b:000f:
 *     0 < scancode <= 0x35 selects the spell, subject to MP /
 *     level / class checks), read from the unpacked DRAKM.01.bin
 *     DGROUP image, with scancodes named through the AZERTY table
 *     in src/engine/main/main.c (the port translates a typed
 *     letter back through that same table, so the letter shown
 *     is the letter to type).  Every one of the 23 spells has a
 *     key; BLINDNE has two ('0' and 'O').  The selection logic is
 *     code-verified; the key labels are derived from those two
 *     tables and have NOT been verified by pressing each key in
 *     live play in this workstream.
 *
 * Unverified / name-derived spell semantics: LANGUAG and ISOLATI
 * are timed flag effects on the caster (handlers 12/13, low flag
 * bits 0x1 / 0x800) and CONFUSI / PARALYS / BLINDNE are timed flag
 * effects on the aimed target (handlers 10/11/34); the exact
 * downstream consequence of those flag bits was not traced here,
 * so their subtitles are the plain reading of the original name
 * plus the verified target/duration.  Durations are in engine
 * ticks; no tick-to-seconds conversion is claimed.
 *
 * Item sources: dk_item_t / dk_item_catalog / dk_id_to_nameindex
 * in records.h, dk_item_type_names in text.h, armour value
 * variant+qty (1a4a:0537, screens.c), weapon value power+qty*4
 * and hit bonus qty*4 (1c82:0985, combat.c; qty is the "+N"
 * bonus byte, not a stack count for gear), equip groups from the
 * table at DGROUP 0x1C77+id (1b20:0427/0536, helpers.c: wearing
 * an item unwears worn items of the same group, group masked
 * 0x7F), magic-item type/argument split power>>5 / power&0x1F
 * and the phial argument->spell table at DGROUP 0x1BFF
 * (28a0:0448, spells.c / spells NOTES.md).  The equip-group and
 * phial tables below were read from the unpacked DRAKM.01.bin
 * DGROUP image so this display helper needs no engine state.
 */

#ifndef DRAKKHEN_QOL_INFO_H
#define DRAKKHEN_QOL_INFO_H

#include <stddef.h>

#include "drakkhen/records.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ */
/* Spells (QoL item 2)                                                 */
/* ------------------------------------------------------------------ */

#define DK_QOL_SPELL_COUNT 23 /* slots 1..23; slot 0 is the dummy */

typedef enum {
    DK_QOL_TARGET_UNKNOWN = 0,
    DK_QOL_TARGET_SELF,       /* effect slot acts on the caster */
    DK_QOL_TARGET_ONE_ALLY,   /* one selected party member */
    DK_QOL_TARGET_ALL_ALLIES, /* every living same-faction member */
    DK_QOL_TARGET_DEAD_ALLIES,
    DK_QOL_TARGET_ONE_ENEMY,  /* aimed / moving effect */
    DK_QOL_TARGET_ENEMIES,    /* more than one monster */
    DK_QOL_TARGET_DOORS,
    DK_QOL_TARGET_GLOBAL      /* whole-field effect */
} dk_qol_target_t;

typedef struct {
    int index;              /* 1..23, the engine spell index */
    const char *name;       /* ORIGINAL name, unchanged */
    const char *subtitle;   /* plain-English description */
    const char *hotkey;     /* key(s) that select it, e.g. "H", "0/O" */
    int mp_cost;            /* record byte +5 */
    int min_level;          /* record byte +8 */
    unsigned class_mask;    /* record byte +4, low nibble:
                               1 fighter, 2 scout, 4 mage, 8 priest */
    unsigned duration_word; /* record +6; 0x8000 = per-level */
    int duration_per_level; /* 1 if duration_word has 0x8000 set */
    int duration_ticks;     /* fixed ticks, or ticks per caster
                               level when duration_per_level; 0 or 1
                               for instant spells */
    const char *duration_text; /* "Instant", "600 ticks",
                                  "320 ticks/level", ... */
    int amount;             /* record byte +9 decoded: fixed amount,
                               or per-level amount when
                               amount_per_level (0x80 bit set) */
    int amount_per_level;
    dk_qol_target_t target;
    const char *target_text;
} dk_qol_spell_info_t;

/* Spell info for index 1..23, or NULL for any other index
 * (including 0, the "no spell" dummy).  The returned pointer is
 * to static storage; do not free or modify it. */
const dk_qol_spell_info_t *dk_qol_spell_info(int index);

/* Duration in ticks at a caster level, using the QoL/enhanced
 * rule (Stage 32): per-level durations saturate at 0xFFF instead
 * of wrapping (faithful INVISIB at level 13 would wrap to 64).
 * Fixed durations ignore the level.  Level < 1 is treated as 1
 * for per-level spells.  Returns -1 for a NULL info pointer. */
int dk_qol_spell_duration_ticks(const dk_qol_spell_info_t *info,
                                int caster_level);

/* "Magician/Priest" style class list for a class mask (low
 * nibble).  Writes into buf (NUL-terminated when cap > 0) and
 * returns the snprintf-style length that would have been
 * written, or -1 on bad arguments.  Mask 0 gives "no class". */
int dk_qol_format_class_mask(char *buf, size_t cap, unsigned class_mask);

/* One-line subtitle, original name first, e.g.
 *   "HEALMIN - Heal one ally by 4 HP (4 MP, Lv1+, key H)"
 * Returns the snprintf-style would-be length, or -1 for an
 * invalid spell index / bad buffer. */
int dk_qol_format_spell_subtitle(char *buf, size_t cap, int index);

/* Longer tooltip line: subtitle plus target, duration and
 * classes, e.g. "SHIELD - Protective magic field | 6 MP, Lv2+,
 * Magician/Priest, key S | Target: caster | Duration: 110
 * ticks/level (1100 at Lv10)".  The "(N at LvL)" part is only
 * added when caster_level >= 1 and the duration is per-level.
 * Same return convention as dk_qol_format_spell_subtitle. */
int dk_qol_format_spell_tooltip(char *buf, size_t cap, int index,
                                int caster_level);

/* ------------------------------------------------------------------ */
/* Items (QoL item 3)                                                  */
/* ------------------------------------------------------------------ */

typedef enum {
    DK_QOL_ITEM_EMPTY = 0, /* id 0: free slot */
    DK_QOL_ITEM_WEAPON,    /* flags bit 0x20 */
    DK_QOL_ITEM_ARMOUR,    /* flags bit 0x40 */
    DK_QOL_ITEM_MAGIC,     /* spell book / sceptre / phial / ring */
    DK_QOL_ITEM_OTHER
} dk_qol_item_category_t;

typedef struct {
    const char *name;      /* original item-type name ("cuirass",
                              "sword lg", "arch", ...), "empty" for
                              a free slot, "unknown item" when the
                              id has no name ordinal */
    int name_ordinal;      /* 0..25 into dk_item_type_names, or -1 */
    dk_qol_item_category_t category;
    int equip_group;       /* DGROUP 0x1C77 table, masked 0x7F;
                              -1 when the id is out of table range.
                              Wearing an item unwears worn items
                              of the same group. */
    int id;
    int worn;              /* flags bit 0x80 */
    int revealed;          /* flags bit 0x10 */
    unsigned class_mask;   /* flags low nibble */
    int variant;           /* byte +1 (armour base value; phial
                              charges; see magic fields below) */
    int power;             /* byte +2 (weapon base value; armour
                              break threshold; magic type/arg) */
    int price;             /* byte +4, jades */
    int bonus;             /* byte +5 ("qty"): the "+N" bonus */
    int armour_value;      /* variant + bonus for armour, else 0:
                              the 1a4a:0537 contribution when worn */
    int weapon_value;      /* power + bonus*4 for weapons, else 0 */
    int hit_bonus;         /* bonus*4 for weapons, else 0 */
    /* Magic items only (category == DK_QOL_ITEM_MAGIC); -1/0 else.
     * type = power >> 5, arg = power & 0x1F (28a0:0448):
     *   0 spell book, 1 sceptre, 2 phial, 3 ring.
     * For a phial, magic_spell_index is the spell the phial
     * table maps arg to (0 = empty phial effect) and variant is
     * the remaining charges.  For a sceptre/ring, arg is the
     * passive effect id. */
    int magic_type;
    int magic_arg;
    int magic_spell_index; /* phial spell 1..23 (or hidden 24..31
                              effect template), else 0 */
} dk_qol_item_info_t;

/* Fill *out from an item record (ordinary or magic slot).
 * Returns 0 on success, 1 for an empty slot (out is still
 * filled, name "empty"), -1 on NULL arguments.  Display-only:
 * the item is never modified. */
int dk_qol_item_info(const dk_item_t *item, dk_qol_item_info_t *out);

/* Original item-type name, "empty", or "unknown item".
 * Never NULL (NULL item gives "empty"). */
const char *dk_qol_item_name(const dk_item_t *item);

/* Equip group (masked 0x7F) for an item id, or -1 when the id
 * is outside the DGROUP 0x1C77 table range (0..0x44). */
int dk_qol_item_equip_group_for_id(int id);

/* Index of the worn item in items[0..count) that wearing
 * `candidate` would replace: same equip group, worn bit set,
 * and not the candidate itself (pointer identity).  -1 when
 * there is none or on bad arguments.  Works for an ordinary
 * items[] array or a magic_items[] array. */
int dk_qol_find_worn_comparable(const dk_item_t *items, int count,
                                const dk_item_t *candidate);

typedef struct {
    int has_worn;       /* a worn comparison item was supplied */
    int armour_delta;   /* candidate armour_value - worn's */
    int weapon_delta;   /* candidate weapon_value - worn's */
    int hit_delta;      /* candidate hit_bonus - worn's */
    int power_delta;    /* candidate power - worn's */
    int price_delta;    /* candidate price - worn's */
} dk_qol_item_compare_t;

/* Compare a candidate against the currently worn item of its
 * equip group (worn may be NULL).  Returns 0 on success, -1 on
 * NULL candidate/out.  Deltas are candidate minus worn, so a
 * positive armour/weapon delta is an upgrade. */
int dk_qol_compare_item(const dk_item_t *candidate,
                        const dk_item_t *worn,
                        dk_qol_item_compare_t *out);

/* One-line identification, e.g.
 *   "cuirass +2: armour 12, power 60, 11 jades, Fighter/Scout"
 *   "sword +1: weapon 12, hit +4, power 8, 4 jades, all classes"
 *   "phial: HEALMIN, 3 charges left"
 * Same return convention as dk_qol_format_spell_subtitle;
 * -1 only on bad buffer arguments (an empty slot formats as
 * "empty"). */
int dk_qol_format_item_info(char *buf, size_t cap,
                            const dk_item_t *item);

/* One-line comparison against the worn item, e.g.
 *   "vs worn cuirass: armour +5, power +30, price +9 jades"
 *   "vs worn dagger: weapon +4, hit +0, power +5, price +2 jades"
 *   "no worn item in this equip group"
 * worn may be NULL.  Same return convention as above. */
int dk_qol_format_item_compare(char *buf, size_t cap,
                               const dk_item_t *candidate,
                               const dk_item_t *worn);

#ifdef __cplusplus
}
#endif

#endif /* DRAKKHEN_QOL_INFO_H */
