/*
 * spells.c -- the Drakkhen spell system (engine segment 170e, plus
 * the 28a0 effect-slot family and the 1c82 targeting family).
 *
 * This file ports 73 of the 75 CSV rows for subsystem "spells".
 * The other two rows are both named `caseD_0` and are spurious:
 * each one points at a byte inside a larger function's case bodies
 * (170e:1824 sits mid-instruction inside FUN_170e_17f9; 28a0:01e2
 * sits mid-instruction inside FUN_28a0_016f), and neither address
 * is the target of any call or pointer anywhere in the image.  Both
 * are folded into their real functions and flagged for CSV removal
 * in NOTES.md.
 *
 * Conventions (see spells.h for the corrected spell-record layout):
 *  - Every function carries its original segment:offset, and the
 *    Ghidra FUN_ name where it was renamed.
 *  - The original manipulates the 4-byte effect_flags as two
 *    separate words (+0x0C low, +0x0E high).  This file uses 32-bit
 *    masks: a high-word bit H is 1u << (H + 16).  The masks below
 *    are named after the original's word and bit (LO/HI).
 *  - The original's 16-bit byte/word arithmetic wraps; the port
 *    reproduces the wraps with explicit uint8_t/uint16_t casts.
 *  - The engine never seeds its RNG.  Random draws go through
 *    dk_rand_n() (FUN_2429_000f: n < 1 gives 0, else
 *    dk_lcg_rand() % n) -- never libc rand.
 */
#include "spells.h"

#include <stddef.h>  /* offsetof */
#include <stdio.h>   /* snprintf */
#include <stdlib.h>  /* abs */
#include <string.h>  /* memcpy, memset, strcpy, strcat */

#include "drakkhen/rng.h"
#include "drakkhen/qol_interface.h"

/* ------------------------------------------------------------------ */
/* Effect-flag masks (dk_char_record_t.effect_flags, a u32).          */
/* ------------------------------------------------------------------ */

/* Low word (+0x0C) bits. */
#define EFF_LO_0001 0x00000001u  /* set while effect 12 is live */
#define EFF_LO_0002 0x00000002u  /* set on expiry of effect 9 */
#define EFF_LO_0008 0x00000008u  /* passive effect id 5 */
#define EFF_LO_0010 0x00000010u  /* weapon mode (1027 / 1537 / 11eb) */
#define EFF_LO_0100 0x00000100u  /* passive effect id 3 */
#define EFF_LO_0200 0x00000200u  /* set while effect 10 is live */
#define EFF_LO_0400 0x00000400u  /* set while effect 11 is live */
#define EFF_LO_0800 0x00000800u  /* set while effect 13 is live */
#define EFF_LO_2000 0x00002000u  /* passive effect id 7 */
#define EFF_LO_4000 0x00004000u  /* passive effect id 14 / effect 25 */
#define EFF_LO_8000 0x00008000u  /* passive effect id 15 / effect 26 */

/* High word (+0x0E) bits, as dword masks. */
#define EFF_HI_0001 0x00010000u  /* set while effect 27 is live */
#define EFF_HI_0002 0x00020000u  /* passive effect id 13 / effect 28 */
#define EFF_HI_0008 0x00080000u  /* half MP cost (1099 / 113d / 1b21) */
#define EFF_HI_0020 0x00200000u  /* cleared on portrait select (1f77) */
#define EFF_HI_0040 0x00400000u  /* cure flag (143f consumes, 17f9 sets) */
#define EFF_HI_0080 0x00800000u  /* acted this tick (1537 / 18cd) */
#define EFF_HI_1000 0x10000000u  /* cleared on poison expiry (143f) */
#define EFF_HI_4000 0x40000000u  /* set on cast / shield (1b21 / 1295) */
/* DK_EFF_STATUS_ACTIVE (0x04000000u), DK_EFF_LEVELUP_OK (0x08000000u)
 * and DK_EFF_RECUPERATION (0x60000000u) are defined in records.h and
 * used directly. */

/* ------------------------------------------------------------------ */
/* Internal helpers.                                                  */
/* ------------------------------------------------------------------ */

/* FUN_2429_000f: the engine's random(n).  n < 1 gives 0, otherwise
 * the next LCG draw modulo n. */
static int dk_rand_n(int n) {
    if (n < 1) {
        return 0;
    }
    return (int)dk_lcg_rand() % n;
}

/* Spell-record field accessors.  The field names in records.h are
 * wrong for four of these (see spells.h); the accessors contain the
 * mislabels so the rest of the file reads the truth. */
static uint8_t spell_mp_cost(const dk_spell_record_t *spell) {
    /* +5: the high byte of the +4 word. */
    return (uint8_t)(spell->unk_04 >> 8);
}

static uint8_t spell_class_flags(const dk_spell_record_t *spell) {
    /* +4 low byte: class mask (low nibble) plus flag bits 0x40/0x80. */
    return (uint8_t)(spell->unk_04 & 0xFFu);
}

static uint8_t spell_min_level(const dk_spell_record_t *spell) {
    /* +8: records.h calls this field `mp_cost`; it is the minimum
     * level needed to cast the spell. */
    return spell->mp_cost;
}

static uint16_t spell_duration_raw(const dk_spell_record_t *spell) {
    /* +6: effect duration (0x8000 bit means "level times the
     * remaining bits"). */
    return spell->unk_06;
}

static uint8_t spell_dispatch(const dk_spell_record_t *spell) {
    /* +10: records.h calls this field `has_status`; it is a
     * dispatch code (0 none, 1 moving effect, 31 dispel). */
    return spell->has_status;
}

/* Resolve a message-table entry to its far pointer.  The table base
 * is msg_base_ptr_2, which the engine installs at runtime to point
 * at msg_base_3; if it was never installed, the empty far pointer
 * (which resolves to nothing) is returned. */
static dk_farptr_t msg_entry(dk_engine_state_t *st, int idx) {
    const uint8_t *table = dk_eng_farptr_c(st, st->msg_base_ptr_2);
    dk_farptr_t zero = { 0, 0 };
    if (table == NULL || idx < 0 ||
        (size_t)st->msg_base_ptr_2.offset + (size_t)idx * 4 + 4 >
            sizeof(dk_engine_state_t)) {
        return zero;
    }
    return dk_load_farptr(table + (ptrdiff_t)idx * 4);
}

/* Resolve a message-table entry to a host string.  A missing table
 * yields the empty string rather than a crash. */
static const char *msg_string(dk_engine_state_t *st, int idx) {
    dk_farptr_t entry = msg_entry(st, idx);
    const char *s = dk_eng_farptr_cstr(st, entry);
    return (s != NULL) ? s : "";
}

/* Show a message-table entry as a dialogue line (no character). */
static void show_msg(dk_engine_state_t *st, int idx, uint16_t code) {
    dk_eng_dialogue_line_builder(st, msg_string(st, idx), code);
}

/* Show a message-table entry for a character (name-prefixed). */
static void show_msg_for(dk_engine_state_t *st, dk_char_record_t *rec, int idx, int code) {
    dk_eng_FUN_1a4a_03c7(st, rec, msg_string(st, idx), code);
}

/* Save-globals words at 0x030A / 0x031C / 0x032A.  These are read
 * and written as WORDS by the original, but the declared struct
 * splits them across the byte fields unk_30a / unk_30b (see NOTES.md
 * -- the coordinator is asked to rename them as u16 fields).  Read
 * and write them byte-wise until then. */
static uint16_t save_word_030a(const dk_engine_state_t *st) {
    return (uint16_t)((uint16_t)st->save_globals.unk_30a |
                      ((uint16_t)st->save_globals.unk_30b[0] << 8));
}

static uint16_t save_word_032a(const dk_engine_state_t *st) {
    return (uint16_t)((uint16_t)st->save_globals.unk_30b[0x1F] |
                      ((uint16_t)st->save_globals.unk_30b[0x20] << 8));
}

static void set_save_word_031c(dk_engine_state_t *st, uint16_t value) {
    st->save_globals.unk_30b[0x11] = (uint8_t)(value & 0xFFu);
    st->save_globals.unk_30b[0x12] = (uint8_t)(value >> 8);
}

/* The currently selected character, via the runtime far pointer
 * installed by FUN_170e_0006. */
static dk_char_record_t *current_char(dk_engine_state_t *st) {
    return dk_eng_char_record(st, st->current_char_ptr);
}

/* Phial arg -> spell index (DS:0x1BFF, 32 entries).  The declared
 * field unk_1bff covers only the first 16 bytes; entries 16..31 are
 * the first 16 bytes of loot_tiers_armour (the fields are adjacent
 * in the packed struct, and the original indexes 0..31 straight
 * across the boundary -- the loot bytes double as spell indices).
 * See NOTES.md. */
static uint8_t phial_spell_index(const dk_engine_state_t *st, int arg) {
    return ((const uint8_t *)&st->unk_1bff[0])[arg & 0x1F];
}

/* Door-pair map (DS:0x1B30, 8 bytes) inside unk_1b1e at offset 0x12:
 * [4,7,6,5,0,3,2,1] -- an involution (each door's twin). */
static uint8_t door_pair(const dk_engine_state_t *st, int i) {
    return st->unk_1b1e[0x12 + i];
}

/* Dispel weights for FUN_1c82_0506 (DS:0x1DC6, 6 bytes) inside
 * unk_1da8 at offset 0x1E: [0,0,50,30,20,0]. */
static const uint8_t *dispel_weights(const dk_engine_state_t *st) {
    return &st->unk_1da8[0x1E];
}

/* LIGHTNG animation frame -> sprite table (DS:0x1D44): the spell
 * code reads script_table entries 4 onwards as frames, and -1 ends
 * the animation.  Values are signed 16-bit. */
static int16_t anim_frame_sprite(const dk_engine_state_t *st, int frame) {
    /* Frames run 0..4 (table[8] is the -1 terminator); a
     * corrupt frame byte would read past script_table[22].
     * -1 ends the animation / draws nothing, as the
     * terminator does. */
    if (frame < 0 || frame > 17)
        return -1;
    return (int16_t)st->script_table[4 + frame];
}

/* FUN_1e21_17ca -- a single `retf` at 1e21:17ca (verified from the
 * binary: the byte at that address is 0xCB, and the function is not
 * in the inventory).  Called only from the click dispatcher, zone 7,
 * when button 1 is down.  A no-op by construction. */
static void fun_1e21_17ca_noop(dk_engine_state_t *st) {
    (void)st;
}

/* ------------------------------------------------------------------ */
/* dk_eng_spell_record -- the spell-table lookup (spells.h).          */
/* ------------------------------------------------------------------ */

/* The 24 declared slots at DS:0x08C4 are immediately followed by the
 * ten hidden records (spell_table_hidden, DS:0x0A14) in the packed
 * struct, so slots 24..33 land exactly where the original's
 * `0x08C4 + idx * 14` computation lands.  Both ranges are declared
 * dk_spell_record_t subobjects, so no cast overlay or
 * past-the-array indexing is involved.  Anything outside 0..33
 * (only reachable from a corrupt save/script value, never from the
 * shipped tables) resolves to the slot-0 dummy instead of reading
 * neighbouring DGROUP data as a spell record. */
const dk_spell_record_t *dk_eng_spell_record(dk_engine_state_t *st, int idx) {
    if (idx < 0 || idx > 33) {
        idx = 0;
    }
    if (idx < 24) {
        return &st->spell_table[idx];
    }
    return &st->spell_table_hidden[idx - 24];
}


/* ------------------------------------------------------------------ */
/* Character selection and effect dispatch (170e).                    */
/* ------------------------------------------------------------------ */

/* 170e:0006 -- select the current character: set the index and the
 * runtime far pointer to that party record.  Clamp idx to
 * 0..3 -- live callers are all bounded, but both save loaders pass
 * a save-derived index straight through, and the shop exit passes
 * main_loop_flag - 1, so an out-of-range value used to wrap the
 * pointer to a neighbouring record (or before party_records). */
void dk_eng_FUN_170e_0006(dk_engine_state_t *st, int idx) {
    if (idx < 0 || idx > 3)
        idx = 0;
    st->current_char_index = (uint16_t)idx;
    st->current_char_ptr.offset =
        (uint16_t)(offsetof(dk_engine_state_t, party_records) +
                   (size_t)idx * sizeof(dk_char_record_t));
    st->current_char_ptr.segment = DK_DGROUP_SEG;
}

/* 170e:0028 -- if the spell-target selector is armed (bits 0x3000),
 * pick the target record (party if bit 0x1000, monsters otherwise)
 * and, if the caster and the target are on opposite sides of the
 * 0x800 "monster" flag, run the strike resolver (0d14) on them. */
void dk_eng_FUN_170e_0028(dk_engine_state_t *st, dk_char_record_t *rec,
                          dk_spell_effect_t *slot) {
    uint16_t sel = st->spell_target_selector;
    dk_char_record_t *target;

    if ((sel & 0x3000u) == 0 || (sel & 0xFFu) > 3) {
        return; /* Corrupt selector guard */
    }
    if ((sel & 0x1000u) == 0) {
        target = &st->monster_records[sel & 0xFFu];
    } else {
        target = &st->party_records[sel & 0xFFu];
    }
    if ((rec->effect_flags & DK_EFF_LEVELUP_OK) !=
        (target->effect_flags & DK_EFF_LEVELUP_OK)) {
        dk_eng_FUN_1c82_0d14(st, rec, target, slot);
    }
}

/* Draw one effect sprite: measure it, then blit it centred on x. */
static void draw_effect_sprite(dk_engine_state_t *st, int sprite, int x, int y,
                               int *out_w, uint16_t *out_h) {
    dk_farptr_t sprite_table = { st->unk_6786, st->unk_6788 };
    dk_eng_FUN_2d8c_0085(st, sprite, sprite_table, out_w, out_h);
    dk_eng_FUN_2ca0_0190((uint16_t)sprite, x - (*out_w >> 1), y,
                         st->frame_buffer_ptr, sprite_table);
}

/* 170e:00c4 -- draw an effect slot's graphic and report the drawn
 * rectangle.  `packed` encodes the record index (bits 4..7), the
 * party/monster bit (0x1000) and the slot index (bits 0..3).  The
 * out params are always written: x/y default to the slot's current
 * position (slot+0/+1 plus the 0x40/3 screen offsets), w/h default
 * to 0. */
void dk_eng_FUN_170e_00c4(dk_engine_state_t *st, uint16_t packed, int *out_x,
                          int *out_y, int *out_w, uint16_t *out_h) {
    int rec_idx = (int)((packed >> 4) & 0xFu);
    int slot_idx = (int)(packed & 0xFu);
    dk_char_record_t *rec;
    dk_spell_effect_t *slot;
    if (slot_idx >= DK_EFFECT_SLOTS ||
        rec_idx >= 4) {
        *out_x = 0x40; *out_y = 3; *out_w = 0; *out_h = 0;
        return; /* Corrupt packed index guard */
    }
    rec = ((packed & 0x1000u) != 0)
              ? &st->party_records[rec_idx]
              : &st->monster_records[rec_idx];
    slot = &rec->effects[slot_idx];
    int x = (int)slot->unk_00[0] + 0x40;
    int y = (int)slot->unk_00[1] + 3;

    *out_x = x;
    *out_y = y;
    *out_w = 0;
    *out_h = 0;

    if ((slot->rec_0a != 0) || (slot->rec_0b == 0)) {
        /* Animated (moving) effect: the current frame (slot+0x14)
         * selects a sprite from the frame table.  A -1 entry, a
         * zero frame counter or a non-zero status type draws
         * nothing. */
        int16_t sprite;
        dk_farptr_t sprite_table = { st->unk_6786, st->unk_6788 };

        if (slot->rec_0b != 0) {
            return;
        }
        if (slot->rec_0c == 0) {
            return;
        }
        sprite = anim_frame_sprite(st, slot->unk_14);
        if (sprite == -1) {
            return;
        }
        dk_eng_FUN_2d8c_0085(st, sprite, sprite_table, out_w, out_h);
        /* Note: unlike the status-type sprites below, the animated
         * sprite is blitted at the slot position, not centred. */
        dk_eng_FUN_2ca0_0190((uint16_t)sprite, x, y,
                             st->frame_buffer_ptr, sprite_table);
        return;
    }

    /* Status-type effect: the type byte (slot+0x0B) picks the sprite. */
    switch (slot->rec_0b) {
    case 1:
        draw_effect_sprite(st, 7, x, y, out_w, out_h);
        return;
    case 4: {
        /* Lightning bolt: a horizontal or vertical line in colour 9,
         * chosen by comparing the two line-end bytes (slot+7 and
         * slot+6), drawn in a 3x3 box. */
        int x0;
        int y0;
        int x1;
        int y1;
        if (slot->unk_06[1] < slot->unk_06[0]) {
            x0 = (int)slot->unk_00[0] - 2;
            y0 = (int)slot->unk_00[1] - 3;
            x1 = (int)slot->unk_00[0] + 2;
            y1 = y0;
        } else {
            x0 = (int)slot->unk_00[0];
            y0 = (int)slot->unk_00[1] - 5;
            x1 = x0;
            y1 = (int)slot->unk_00[1];
        }
        dk_eng_FUN_2cf6_0004(x0 + 0x40, y0 + 3, x1 + 0x40, y1 + 3, 9);
        *out_x = x;
        *out_y = y;
        *out_w = 3;
        *out_h = 3;
        return;
    }
    case 10:
        draw_effect_sprite(st, 9, x, y, out_w, out_h);
        return;
    case 11:
        draw_effect_sprite(st, 8, x, y, out_w, out_h);
        return;
    case 30:
        draw_effect_sprite(st, 10, x, y, out_w, out_h);
        return;
    case 33:
        draw_effect_sprite(st, 11, x, y, out_w, out_h);
        return;
    case 34:
        draw_effect_sprite(st, 9, x, y, out_w, out_h);
        return;
    default:
        return;
    }
}

/* 170e:0339 -- face the character towards the effect slot's target
 * point: pick the dominant axis, then the direction on it (4/2 for
 * west/east, 1/3 for north/south).  Only applies if the character
 * is not already facing (unk_3f[1] != 0x0F). */
void dk_eng_FUN_170e_0339(dk_engine_state_t *st, dk_char_record_t *rec,
                          dk_spell_effect_t *slot) {
    int dx = (int)slot->x - (int)rec->sprite_x;
    int dy = (int)slot->y - ((int)rec->sprite_y - 0x10);
    uint8_t dir;
    (void)st;

    if (abs(dy) < abs(dx)) {
        dir = (dx < 1) ? 4 : 2;
    } else {
        dir = (dy < 1) ? 1 : 3;
    }
    if (rec->unk_3f[1] != 0x0F) {
        rec->unk_3c[0] = dir;
        rec->unk_3c[1] = 0;
    }
}

/* 170e:03c6 -- launch (or re-aim) a moving effect.  If the caster
 * has no status effect running, the slot is initialised: the caster
 * offset comes from 0443 for party members (a fixed (0, -20) for
 * monsters), the slot's current position is set from the sprite
 * position plus that offset, and the slot flags' high word is set
 * to 6 before the slot is registered with 04b2.  Otherwise, on the
 * first call the caster is faced at the target and locked facing
 * (unk_3f[1] = 0x0F). */
void dk_eng_FUN_170e_03c6(dk_engine_state_t *st, dk_spell_effect_t *slot,
                          dk_char_record_t *rec) {
    if ((rec->effect_flags & DK_EFF_STATUS_ACTIVE) == 0) {
        int dx = 0;
        int dy = -20;
        int unused = 0;
        slot->fired_once = 0;
        slot->unk_14 = 0;
        slot->rec_0a = 0;
        if ((rec->effect_flags & DK_EFF_LEVELUP_OK) == 0) {
            dk_eng_FUN_1f9d_0443(st, rec, &unused, &dx, &dy);
        }
        /* Byte arithmetic: the sprite coordinates and the offsets
         * are added as signed chars and stored back as bytes. */
        slot->unk_00[0] = (uint8_t)((int)rec->sprite_x + (int8_t)dx);
        slot->unk_00[1] = (uint8_t)((int)rec->sprite_y + (int8_t)dy);
        /* Slot word +0x0E = 6: the high word of the flags dword
         * (the low word is preserved). */
        slot->flags = (slot->flags & 0x0000FFFFu) | (6u << 16);
        /* The effect slot's first 16 bytes ARE the mover (union
         * member, records.h): unk_00 is cur_x/cur_y, x/y are
         * tgt_x/tgt_y, unk_06 is dx_abs/dy_abs/step/dominant/
         * accum, flags low is sx/sy and flags high (6, just set)
         * is the divisor. */
        dk_eng_FUN_191b_04b2(st, &slot->mover);
    } else if (slot->fired_once == 0) {
        slot->fired_once = 1;
        dk_eng_FUN_170e_0339(st, rec, slot);
        rec->unk_3f[1] = 0x0F;
    }
}

/* 170e:049a -- the dispatch-code-1 / dispatch-code-31 path of the
 * per-tick effect driver: 1 launches a moving effect (03c6), 31
 * runs the dispel cleanup (1e21:0240) and clears the status-active
 * flag and the slot's launch state.  (The original's caller passes
 * record/slot indices through to 03c6, which ignores them; the port
 * drops them.) */
void dk_eng_FUN_170e_049a(dk_engine_state_t *st, dk_spell_effect_t *slot,
                          dk_char_record_t *rec) {
    if (slot->rec_0a == 1) {
        dk_eng_FUN_170e_03c6(st, slot, rec);
    } else if (slot->rec_0a == 0x1F) {
        dk_eng_FUN_1e21_0240(st, rec);
        rec->effect_flags &= ~DK_EFF_STATUS_ACTIVE;
        slot->fired_once = 0;
        slot->rec_0a = 0;
    }
}

/* The 0613 block of 0502: the fired_once byte becomes the selected
 * target (1-based) when bit 0x1000 of the selector is set, else 0. */
static void set_fired_from_selector(dk_engine_state_t *st,
                                    dk_spell_effect_t *slot) {
    if ((st->spell_target_selector & 0x1000u) == 0) {
        slot->fired_once = 0;
    } else {
        slot->fired_once =
            (uint8_t)((st->spell_target_selector & 0x7Fu) + 1);
    }
}

/* 170e:0502 -- the status-type (slot+0x0B) path of the per-tick
 * effect driver.  First the hit test (0a22) runs; a non-zero result
 * aborts the whole step.  Type 1 is the lightning strike: resolve
 * the target (0028), raise the light level by 2, refresh the screen
 * and play one of two strike sounds.  Types 11/4/10/33/34 pick the
 * fired_once target through the selector (party members use bit
 * 0x1000, monsters bit 0x2000); type 30 always uses bit 0x1000.
 * Every path ends by clearing the status type and the frame. */
void dk_eng_FUN_170e_0502(dk_engine_state_t *st, dk_spell_effect_t *slot,
                          dk_char_record_t *rec, int record_idx) {
    int base;

    if (slot->rec_0b == 0) {
        return;
    }
    base = ((rec->effect_flags & DK_EFF_LEVELUP_OK) == 0) ? 4 : 0;
    if (dk_eng_FUN_191b_0a22(st, &slot->mover,
                             (base + record_idx) | 0x4000,
                             rec->class_mask_monster) != 0) {
        return;
    }

    switch (slot->rec_0b) {
    case 1:
        dk_eng_FUN_170e_0028(st, rec, slot);
        rec->unk_5d[1] = (uint8_t)(rec->unk_5d[1] + 2);
        dk_eng_FUN_1564_000c(st);
        dk_eng_sound_event(st, (dk_rand_n(2) == 0) ? 0x0B : 7);
        break;
    case 11:
    case 4:
    case 10:
    case 33:
    case 34:
        /* The 05d5 path. */
        if ((rec->effect_flags & DK_EFF_LEVELUP_OK) == 0) {
            set_fired_from_selector(st, slot);
        } else if ((st->spell_target_selector & 0x2000u) == 0) {
            slot->fired_once = 0;
        } else {
            slot->fired_once =
                (uint8_t)((st->spell_target_selector & 0x7Fu) + 1);
        }
        break;
    case 30:
        set_fired_from_selector(st, slot);
        break;
    default:
        break;
    }

    slot->rec_0b = 0;
    slot->unk_14 = 0;
}

/* 170e:0638 -- the animation-frame (slot+0x0C) path of the per-tick
 * effect driver.  Only frame counters with rec_0c == 1 advance;
 * when the frame table returns -1 the animation ends, the light
 * level drops by 2 and the screen refreshes. */
void dk_eng_FUN_170e_0638(dk_engine_state_t *st, dk_spell_effect_t *slot,
                          dk_char_record_t *rec) {
    uint8_t frame;

    if (slot->rec_0c != 1) {
        return;
    }
    frame = slot->unk_14;
    slot->unk_14 = (uint8_t)(slot->unk_14 + 1);
    if (anim_frame_sprite(st, frame) == -1) {
        slot->rec_0c = 0;
        rec->unk_5d[1] = (uint8_t)(rec->unk_5d[1] - 2);
        dk_eng_FUN_1564_000c(st);
    }
}

/* 170e:0673 -- remove an effect slot: scan down from slot 7 for the
 * highest non-empty slot, copy it over the removed slot, and zero
 * the source.  The original's scan has no lower bound; in practice
 * the slot being removed is always non-empty, so the scan
 * terminates at or above it. */
void dk_eng_FUN_170e_0673(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          int slot) {
    dk_spell_effect_t *src;
    (void)st;
    /* Slot is an index into the 8-slot array; an
     * out-of-range value (corrupt caller state) used to memcpy
     * over neighbouring record bytes.  Live callers pass 0..7. */
    if (!effects || slot < 0 || slot >= DK_EFFECT_SLOTS)
        return;
    src = &effects[7];

    /* The original's scan has no lower bound; if every
     * slot were empty it would walk below effects[0] and copy/zero
     * neighbouring record bytes.  The removed slot is always
     * non-empty in live play, so this only changes the
     * all-empty case: just zero the slot instead. */
    while (src >= effects && (src->rec_0a == 0) && (src->rec_0b == 0) &&
           (src->rec_0c == 0) && (src->rec_0d == 0)) {
        src--;
    }
    if (src < effects) {
        memset(&effects[slot], 0, sizeof(dk_spell_effect_t));
        return;
    }
    memcpy(&effects[slot], src, sizeof(dk_spell_effect_t));
    memset(src, 0, sizeof(dk_spell_effect_t));
}

/* 170e:06d6 -- zero every effect slot's duration (called on death
 * by the damage routine, 0646). */
void dk_eng_FUN_170e_06d6(dk_engine_state_t *st, dk_char_record_t *rec) {
    int i;
    (void)st;

    for (i = 0; i < DK_EFFECT_SLOTS; i++) {
        rec->effects[i].duration = 0;
    }
}

/* 170e:0710 -- remove, from each living record in `recs`, every
 * effect slot whose fired_once byte is `target + 1` and whose
 * effect id is 10, 34 or 11.  (The scan stops at the first empty
 * slot.)  Quirk: after a slot is removed, the slot copied down in
 * its place is skipped -- the scan advances anyway. */
void dk_eng_FUN_170e_0710(dk_engine_state_t *st, dk_char_record_t *recs,
                          int target, int count) {
    int r;
    (void)st;
    if (!recs || count <= 0 || target < 0 || target > 254)
        return; /* Fired_once is a byte, target+1 fits */

    for (r = 0; r < count; r++) {
        dk_char_record_t *rec = &recs[r];
        int s = 0;
        if ((rec->hp_cur != 0) || (rec->unk_50 != 0)) {
            while ((s < DK_EFFECT_SLOTS) &&
                   ((rec->effects[s].rec_0a != 0) ||
                    (rec->effects[s].rec_0b != 0) ||
                    (rec->effects[s].rec_0c != 0) ||
                    (rec->effects[s].rec_0d != 0))) {
                dk_spell_effect_t *slot = &rec->effects[s];
                if (((int)slot->fired_once == target + 1) &&
                    ((slot->rec_0d == 10) || (slot->rec_0d == 34) ||
                     (slot->rec_0d == 11))) {
                    if (slot->rec_0a != 0) {
                        rec->effect_flags &= ~DK_EFF_STATUS_ACTIVE;
                    }
                    dk_eng_FUN_170e_0673(st, rec->effects, s);
                }
                s++;
            }
        }
    }
}

/* ------------------------------------------------------------------ */
/* Healing and the effect handlers (170e).                            */
/* ------------------------------------------------------------------ */

/* 170e:07ed -- heal a character by `amount`, capped at the missing
 * HP, and announce it ("<name> gets <N> Hit points").  Nothing
 * happens if the character is already at full HP. */
void dk_eng_FUN_170e_07ed(dk_engine_state_t *st, dk_char_record_t *rec,
                          int amount) {
    int missing = (int)rec->hp_max - (int)rec->hp_cur;
    char buf[40];

    if (missing < amount) {
        amount = missing;
    }
    if (amount <= 0) {
        return;
    }
    dk_eng_FUN_1a4a_060e(st, rec, amount);
    /* The message is built in a stack buffer: msg[50] ("gets ") +
     * the decimal amount (itoa, 0730) + msg[51] (" Hit points").
     * The old unbounded strcpy/strcat could overflow
     * buf[40] on a corrupt/modded message string; snprintf
     * truncates instead (shipped strings fit, so no live change). */
    snprintf(buf, sizeof(buf), "%s%s%s", msg_string(st, 50),
             dk_eng_FUN_1a4a_0730(st, amount, amount >> 15),
             msg_string(st, 51));
    dk_eng_FUN_1a4a_03c7(st, rec, buf, 0xDE);
}

/* 170e:07d9 -- handler 0: remove the slot, nothing else. */
void dk_eng_FUN_170e_07d9(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot) {
    (void)rec;
    dk_eng_FUN_170e_0673(st, effects, slot);
}

/* 170e:089b -- handler 1 (HEALMIN): heal the party member selected
 * by fired_once (1-based) by the spell's amount (level-scaled), then
 * remove the slot. */
void dk_eng_FUN_170e_089b(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot) {
    dk_spell_effect_t *s = &effects[slot];

    /* Fired_once is save-persisted, so a crafted save can
     * hold any value 0..255; the live producer only emits 1..4
     * (party/monster record indices + 1).  Guard the index. */
    if (s->fired_once >= 1 && s->fired_once <= 4) {
        const dk_spell_record_t *spell =
            dk_eng_spell_record(st, s->spell_idx);
        uint16_t amount = dk_eng_fee_scale(st, rec, spell->amount, 0x80);
        dk_eng_FUN_170e_07ed(st, &st->party_records[s->fired_once - 1],
                             (int)amount);
    }
    dk_eng_FUN_170e_0673(st, effects, slot);
}

/* 170e:0931 -- handler 30 (HEALMAJ): heal every living party member
 * of the caster's faction by the spell's amount (level-scaled),
 * then remove the slot. */
void dk_eng_FUN_170e_0931(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot) {
    const dk_spell_record_t *spell =
        dk_eng_spell_record(st, effects[slot].spell_idx);
    uint16_t amount = dk_eng_fee_scale(st, rec, spell->amount, 0x80);
    int i;

    for (i = 0; i < DK_PARTY_SIZE; i++) {
        dk_char_record_t *member = &st->party_records[i];
        if ((member->hp_cur != 0) &&
            (member->class_mask_monster == rec->class_mask_monster)) {
            dk_eng_FUN_1a4a_060e(st, member, (int)amount);
        }
    }
    dk_eng_FUN_170e_0673(st, effects, slot);
}

/* 170e:09ce -- handler 2 (SPEED): while the duration runs, the
 * sprite-type word is 3 and save byte 0x02DF is 10; on expiry the
 * sprite type goes back to 2, 0x02DF becomes 11 and the slot is
 * removed. */
void dk_eng_FUN_170e_09ce(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot) {
    dk_spell_effect_t *s = &effects[slot];

    if (s->duration == 0) {
        /* *(u16 *)(rec + 0x32) = 2. */
        rec->unk_32[0] = 2;
        rec->unk_32[1] = 0;
        st->save_globals.unk_02[1] = 0x0B;
        dk_eng_FUN_170e_0673(st, effects, slot);
    } else {
        s->duration--;
        st->save_globals.unk_02[1] = 10;
        /* *(u16 *)(rec + 0x32) = 3. */
        rec->unk_32[0] = 3;
        rec->unk_32[1] = 0;
    }
}

/* 170e:0a25 -- spell_effect_applier: the shared body behind the six
 * stat-buff handlers (effect ids 3..8).  On the first tick the
 * spell's RAW +9 amount byte (no level scaling) is ADDED to the
 * effective-stat counter at rec + 0x48 + stat_off; when the
 * duration runs out the same amount is SUBTRACTED and the slot is
 * removed.  The add/sub wraps like the original's signed-char
 * arithmetic. */
void dk_eng_spell_effect_applier(dk_engine_state_t *st,
                                 dk_spell_effect_t *effects,
                                 dk_char_record_t *rec, int slot,
                                 int stat_off) {
    dk_spell_effect_t *s = &effects[slot];
    const dk_spell_record_t *spell =
        dk_eng_spell_record(st, s->spell_idx);
    uint8_t *counter;

    if (stat_off == 0) {
        counter = &rec->unk_48;
    } else {
        counter = &rec->unk_49[stat_off - 1];
    }

    if (s->duration == 0) {
        /* Only subtract what the first tick added: a slot
         * whose duration was zeroed before that tick (death
         * in the cast frame) never applied its amount. */
        if (s->fired_once != 0)
            *counter = (uint8_t)(*counter - spell->amount);
        dk_eng_FUN_170e_0673(st, effects, slot);
    } else {
        s->duration--;
        if (s->fired_once == 0) {
            s->fired_once = 1;
            *counter = (uint8_t)(*counter + spell->amount);
        }
    }
}

/* The six wrappers.  The effect-id -> stat-offset mapping is
 * scrambled (ids 3..8 map to offsets 0,1,3,4,2,5), as in the
 * original. */
/* 170e:0ac9 -- handler 3: applier, stat offset 0. */
void dk_eng_FUN_170e_0ac9(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot) {
    dk_eng_spell_effect_applier(st, effects, rec, slot, 0);
}

/* 170e:0ae6 -- handler 4: applier, stat offset 1. */
void dk_eng_FUN_170e_0ae6(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot) {
    dk_eng_spell_effect_applier(st, effects, rec, slot, 1);
}

/* 170e:0b04 -- handler 5: applier, stat offset 3. */
void dk_eng_FUN_170e_0b04(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot) {
    dk_eng_spell_effect_applier(st, effects, rec, slot, 3);
}

/* 170e:0b22 -- handler 6: applier, stat offset 4. */
void dk_eng_FUN_170e_0b22(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot) {
    dk_eng_spell_effect_applier(st, effects, rec, slot, 4);
}

/* 170e:0b40 -- handler 7: applier, stat offset 2. */
void dk_eng_FUN_170e_0b40(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot) {
    dk_eng_spell_effect_applier(st, effects, rec, slot, 2);
}

/* 170e:0b5e -- handler 8: applier, stat offset 5. */
void dk_eng_FUN_170e_0b5e(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot) {
    dk_eng_spell_effect_applier(st, effects, rec, slot, 5);
}

/* 170e:0b7c -- handler 9 (INVISIB): the INVERTED flag handler.  While the
 * duration runs, low flag bit 0x2 is CLEARED; on expiry it is SET
 * and the slot is removed. */
void dk_eng_FUN_170e_0b7c(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot) {
    dk_spell_effect_t *s = &effects[slot];

    if (s->duration == 0) {
        rec->effect_flags |= EFF_LO_0002;
        dk_eng_FUN_170e_0673(st, effects, slot);
    } else {
        rec->effect_flags &= ~EFF_LO_0002;
        s->duration--;
    }
}

/* 170e:0beb -- set or clear flag bits on another record: the target
 * is party[idx] for a party caster and monsters[idx] for a monster
 * caster.  The low mask goes to the low word, the high mask to the
 * high word. */
void dk_eng_FUN_170e_0beb(dk_engine_state_t *st, dk_char_record_t *rec,
                          int set, uint16_t low_mask, uint16_t high_mask,
                          int idx) {
    dk_char_record_t *target;
    uint32_t mask = (uint32_t)low_mask | ((uint32_t)high_mask << 16);

    /* Idx is fired_once - 1 (1-based, save-persisted);
     * live values are 0..3.  Out-of-range indices used to index
     * past the record arrays. */
    if (idx < 0 || idx > 3)
        return;
    if ((rec->effect_flags & DK_EFF_LEVELUP_OK) == 0) {
        target = &st->party_records[idx];
    } else {
        target = &st->monster_records[idx];
    }
    if (set == 0) {
        target->effect_flags &= ~mask;
    } else {
        target->effect_flags |= mask;
    }
}

/* Shared body of handlers 10, 11 and 34 (0c82 / 0d2a / 1893): a
 * flag effect aimed at another record.  fired_once selects the
 * target (1-based); while the duration runs, the masks are SET on
 * the target each tick; on expiry they are CLEARED and the slot is
 * removed.  A zero fired_once zeroes the duration and removes the
 * slot at once. */
static void targeted_flag_effect(dk_engine_state_t *st,
                                 dk_spell_effect_t *effects,
                                 dk_char_record_t *rec, int slot,
                                 uint16_t low_mask, uint16_t high_mask) {
    dk_spell_effect_t *s = &effects[slot];

    /* Fired_once == 0 zeroes the duration and removes
     * the slot; an out-of-range fired_once (> 4, only reachable
     * from a crafted save) is treated the same way instead of
     * indexing a record out of bounds in 0beb. */
    if (s->fired_once == 0 || s->fired_once > 4) {
        s->duration = 0;
    } else if (s->duration != 0) {
        s->duration--;
        dk_eng_FUN_170e_0beb(st, rec, 1, low_mask, high_mask,
                             (int)s->fired_once - 1);
        return;
    } else {
        dk_eng_FUN_170e_0beb(st, rec, 0, low_mask, high_mask,
                             (int)s->fired_once - 1);
    }
    dk_eng_FUN_170e_0673(st, effects, slot);
}

/* 170e:0c82 -- handler 10: targeted flag, low mask 0x200. */
void dk_eng_FUN_170e_0c82(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot) {
    targeted_flag_effect(st, effects, rec, slot, 0x200, 0);
}

/* 170e:0d2a -- handler 11: targeted flag, low mask 0x400. */
void dk_eng_FUN_170e_0d2a(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot) {
    targeted_flag_effect(st, effects, rec, slot, 0x400, 0);
}

/* Shared body of the timed flag-bit handlers (0dd2 / 0e41 / 1544 /
 * 15b3 / 1622 / 1691): while the duration runs, SET the mask bits
 * and tick down; on expiry CLEAR them and remove the slot. */
static void timed_flag_effect(dk_engine_state_t *st,
                              dk_spell_effect_t *effects,
                              dk_char_record_t *rec, int slot,
                              uint32_t mask) {
    dk_spell_effect_t *s = &effects[slot];

    if (s->duration == 0) {
        rec->effect_flags &= ~mask;
        dk_eng_FUN_170e_0673(st, effects, slot);
    } else {
        rec->effect_flags |= mask;
        s->duration--;
    }
}

/* 170e:0dd2 -- handler 12: timed flag, low bit 0x1. */
void dk_eng_FUN_170e_0dd2(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot) {
    timed_flag_effect(st, effects, rec, slot, EFF_LO_0001);
}

/* 170e:0e41 -- handler 13: timed flag, low bit 0x800. */
void dk_eng_FUN_170e_0e41(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot) {
    timed_flag_effect(st, effects, rec, slot, EFF_LO_0800);
}

/* 170e:0eb0 -- handler 16 (IMPROV): +1 to a random stat (rand(6),
 * unclamped -- it wraps at 255), HP set to 1, and a 1-in-40 chance
 * of losing a level (also unclamped).  Then the slot is removed.
 *
 * The HP-to-1 line is faithful to the binary (verified from the
 * disassembly: `movb $0x1, %es:0x51(%bx)`).  It reads like a bug --
 * IMPROV cripples its target -- but it is what the original does. */
void dk_eng_improv_stat_handler(dk_engine_state_t *st,
                                dk_spell_effect_t *effects,
                                dk_char_record_t *rec, int slot) {
    int which = dk_rand_n(6);
    rec->stats[which] = (uint8_t)(rec->stats[which] + 1);
    rec->hp_cur = 1;
    if (dk_rand_n(40) == 0) {
        rec->level = (uint8_t)(rec->level - 1);
    }
    dk_eng_FUN_170e_0673(st, effects, slot);
}

/* 170e:0ef6 -- handler 15 (TELEPOR): in the overworld (unk_6984
 * == 0) the caster is moved to a random faction's location and the
 * screen refreshes; otherwise the 11dc:0955 path runs.  Then the
 * slot is removed. */
void dk_eng_FUN_170e_0ef6(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot) {
    if (st->unk_6984 == 0) {
        int faction = dk_rand_n((int)st->npc_record_count);
        dk_eng_FUN_1f9d_25f2(st, rec, (uint8_t)faction);
        dk_eng_FUN_1564_000c(st);
    } else {
        dk_eng_FUN_11dc_0955(st);
    }
    dk_eng_FUN_170e_0673(st, effects, slot);
}

/* 170e:0f3a -- handler 14 (ANTIMAG): while the duration runs, bit
 * 0x80 of unk_6976 is CLEARED (magic allowed); on expiry it is SET
 * (magic suppressed) and the slot is removed. */
void dk_eng_FUN_170e_0f3a(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot) {
    dk_spell_effect_t *s = &effects[slot];
    (void)rec;

    if (s->duration == 0) {
        st->unk_6976 = (uint16_t)(st->unk_6976 | 0x80u);
        dk_eng_FUN_170e_0673(st, effects, slot);
    } else {
        st->unk_6976 = (uint16_t)(st->unk_6976 & ~0x80u);
        s->duration--;
    }
}

/* 170e:0f9f -- the door message: 0 -> msg[10] ("The spell has no
 * effect."), 1 -> msg[11] ("The doors are closing."), 2 -> msg[12]
 * ("The doors are opening.").  Any other value shows nothing. */
void dk_eng_FUN_170e_0f9f(dk_engine_state_t *st, int which) {
    if (which == 0) {
        show_msg(st, 10, 0xDE);
    } else if (which == 1) {
        show_msg(st, 11, 0xDE);
    } else if (which == 2) {
        show_msg(st, 12, 0xDE);
    }
}

/* 170e:100a -- handler 17 (UNLOCK): mark the door state word
 * (save 0x031C) as open, then for each of the 8 door slots, if the
 * door is present (flag 0x80) and not yet open (flag 0x40 clear)
 * and leads somewhere real, open it and its twin (the door-pair
 * map) and play the door sound.  The message reports success (2)
 * or failure (0).  Then the slot is removed. */
void dk_eng_FUN_170e_100a(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot) {
    int result = 0;
    int i;

    set_save_word_031c(st, 1);
    if (st->unk_6984 == 0) {
        for (i = 0; i < 8; i++) {
            int flags = 0;
            int other = 0;
            dk_eng_FUN_1564_00b8(st, rec->class_mask_monster, i, &flags,
                                 &other);
            if ((((flags & 0x80u) != 0) && ((flags & 0x40u) == 0)) &&
                (other != st->npc_record_count)) {
                uint16_t new_flags = (uint16_t)(flags | 0x40u);
                dk_eng_FUN_1564_00fc(st, rec->class_mask_monster, i,
                                     new_flags, (int)other);
                dk_eng_FUN_1564_00fc(st, (uint8_t)other,
                                     (int)door_pair(st, i), new_flags,
                                     (int)rec->class_mask_monster);
                result = 2;
                dk_eng_sound_event(st, 4);
            }
        }
        dk_eng_FUN_170e_0f9f(st, result);
    }
    dk_eng_FUN_170e_0673(st, effects, slot);
}

/* 170e:10df -- handler 18 (LOCK): the mirror of UNLOCK.  Mark the
 * door state word closed, then for each present door clear the
 * 0x40 "open" flag on it and its twin.  (Unlike UNLOCK there is no
 * test that the door is currently open.)  Then the slot is
 * removed. */
void dk_eng_FUN_170e_10df(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot) {
    int result = 0;
    int i;

    set_save_word_031c(st, 0);
    if (st->unk_6984 == 0) {
        for (i = 0; i < 8; i++) {
            int flags = 0;
            int other = 0;
            dk_eng_FUN_1564_00b8(st, rec->class_mask_monster, i, &flags,
                                 &other);
            if (((flags & 0x80u) != 0) &&
                (other != st->npc_record_count)) {
                uint16_t new_flags = (uint16_t)(flags & ~0x40u);
                dk_eng_FUN_1564_00fc(st, rec->class_mask_monster, i,
                                     new_flags, (int)other);
                dk_eng_FUN_1564_00fc(st, (uint8_t)other,
                                     (int)door_pair(st, i), new_flags,
                                     (int)rec->class_mask_monster);
                result = 1;
                dk_eng_sound_event(st, 4);
            }
        }
        dk_eng_FUN_170e_0f9f(st, result);
    }
    dk_eng_FUN_170e_0673(st, effects, slot);
}

/* 170e:11ad -- handler 19: if fired_once selects a monster
 * (1-based), run 0b9b on the caster and that monster.  Then the
 * slot is removed. */
void dk_eng_FUN_170e_11ad(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot) {
    dk_spell_effect_t *s = &effects[slot];

    /* Fired_once is save-persisted; guard the
     * monster_records index (live values are 1..4). */
    if (s->fired_once >= 1 && s->fired_once <= 4) {
        dk_eng_FUN_1c82_0b9b(st, rec,
                             &st->monster_records[s->fired_once - 1]);
    }
    dk_eng_FUN_170e_0673(st, effects, slot);
}

/* 170e:1204 -- handler 20 (RESTORE): raise the caster's level by
 * one, up to the highest level ever reached.  Then the slot is
 * removed. */
void dk_eng_FUN_170e_1204(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot) {
    if (rec->level < rec->level_highest) {
        rec->level = (uint8_t)(rec->level + 1);
    }
    dk_eng_FUN_170e_0673(st, effects, slot);
}

/* 170e:1229 -- handler 21 (LIGHT): on the first tick the light
 * level rises by 2 and the screen refreshes; when the duration
 * runs out it drops by 2 again and the slot is removed. */
void dk_eng_FUN_170e_1229(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot) {
    dk_spell_effect_t *s = &effects[slot];

    if (s->duration == 0) {
        /* Only take back the +2 the first tick applied. */
        if (s->fired_once != 0) {
            rec->unk_5d[1] = (uint8_t)(rec->unk_5d[1] - 2);
            dk_eng_FUN_1564_000c(st);
        }
        dk_eng_FUN_170e_0673(st, effects, slot);
    } else {
        s->duration--;
        if (s->fired_once == 0) {
            s->fired_once = 1;
            rec->unk_5d[1] = (uint8_t)(rec->unk_5d[1] + 2);
            dk_eng_FUN_1564_000c(st);
        }
    }
}

/* 170e:1295 -- handler 22 (SHIELD): on the first tick the shield
 * flag (+0x5D) is set, the 0x4000 flag bit is set and the shield
 * messages play ("is protected" / "by a magic field"); on expiry
 * the flag is cleared and the "is no longer protected" message
 * plays, then the slot is removed. */
void dk_eng_FUN_170e_1295(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot) {
    dk_spell_effect_t *s = &effects[slot];

    if (s->duration == 0) {
        /* ENHANCED (original bug): overlap-recast trap.
         * The shield byte is boolean and only set on a slot's
         * first tick, but the original cleared it on ANY shield
         * slot's expiry -- recasting SHIELD before the old slot
         * expired left the new slot running with the flag clear
         * (shield silently down).  Only clear/announce when no
         * other live SHIELD slot remains.  See
         * ORIGINAL_BUGS_FIXED.md. */
        int other_shield = 0;
        int i;
        for (i = 0; i < DK_EFFECT_SLOTS; i++) {
            if (i != slot && effects[i].spell_idx == 8 &&
                effects[i].rec_0d == 22 &&
                effects[i].duration != 0) {
                other_shield = 1;
            }
        }
        if (!other_shield) {
            rec->unk_5d[0] = 0;
            show_msg(st, 0, 0xDE);
            show_msg_for(st, rec, 56, 0xDE);
        }
        rec->effect_flags |= EFF_HI_4000;
        dk_eng_FUN_170e_0673(st, effects, slot);
    } else {
        if (s->fired_once == 0) {
            s->fired_once = 1;
            show_msg(st, 0, 0xDE);
            show_msg_for(st, rec, 54, 0xDE);
            show_msg(st, 55, 0xDE);
            rec->unk_5d[0] = 1;
            rec->effect_flags |= EFF_HI_4000;
        }
        s->duration--;
    }
}

/* 170e:13a7 -- handler 23 (RESUREC): every dead party member comes
 * back with 1 HP and the Recuperation flag; each has a 1-in-8
 * chance of losing 1 from a random stat.  Then the slot is
 * removed. */
void dk_eng_FUN_170e_13a7(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot) {
    int i;

    for (i = 0; i < DK_PARTY_SIZE; i++) {
        dk_char_record_t *member = &st->party_records[i];
        if (member->hp_cur == 0) {
            member->hp_cur = 1;
            member->effect_flags |= DK_EFF_RECUPERATION;
            if (dk_rand_n(8) == 0) {
                int which = dk_rand_n(6);
                member->stats[which] =
                    (uint8_t)(member->stats[which] - 1);
            }
            dk_eng_FUN_1f9d_25f2(st, member, rec->class_mask_monster);
        }
    }
    dk_eng_FUN_170e_0673(st, effects, slot);
}

/* 170e:143f -- handler 24 (poison): a countdown (fired_once) ticks
 * down each step without touching the duration; when it reaches
 * zero it is reset to random(10) + 40, the poison message plays
 * (1-in-4 chance), 1 HP of damage is dealt and -- if the victim
 * survives -- the duration ticks down.  If the duration is already
 * 0, or the cure flag (high 0x40) is set, or the victim dies, the
 * cure and 0x1000 flag bits are cleared and the slot is removed. */
void dk_eng_FUN_170e_143f(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot) {
    dk_spell_effect_t *s = &effects[slot];

    if ((s->duration != 0) && ((rec->effect_flags & EFF_HI_0040) == 0)) {
        /* ENHANCED (original bug): the slot is built
         * with fired_once = 0, so the first decrement wrapped
         * the countdown to 255 and first poison damage landed
         * on handler tick 256, while every later interval is
         * random(10)+40 (40-49).  Entry with countdown 0 only
         * happens for a fresh slot (the damage path resets to
         * 40-49 before returning), so initialise it to the
         * normal interval instead of wrapping.  See
         * ORIGINAL_BUGS_FIXED.md. */
        if (s->fired_once == 0) {
            s->fired_once = (uint8_t)(dk_rand_n(10) + 40);
            return;
        }
        s->fired_once = (uint8_t)(s->fired_once - 1);
        if (s->fired_once != 0) {
            return;
        }
        s->fired_once = (uint8_t)(dk_rand_n(10) + 40);
        if (dk_rand_n(4) == 0) {
            show_msg_for(st, rec, 52, 0xDD);
        }
        dk_eng_FUN_1a4a_0646(st, rec, 1);
        if (rec->hp_cur != 0) {
            s->duration--;
            return;
        }
    }
    rec->effect_flags &= ~EFF_HI_0040;
    rec->effect_flags &= ~EFF_HI_1000;
    dk_eng_FUN_170e_0673(st, effects, slot);
}

/* 170e:1544 -- handler 25: timed flag, low bit 0x4000. */
void dk_eng_FUN_170e_1544(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot) {
    timed_flag_effect(st, effects, rec, slot, EFF_LO_4000);
}

/* 170e:15b3 -- handler 26: timed flag, low bit 0x8000. */
void dk_eng_FUN_170e_15b3(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot) {
    timed_flag_effect(st, effects, rec, slot, EFF_LO_8000);
}

/* 170e:1622 -- handler 27: timed flag, high bit 0x1. */
void dk_eng_FUN_170e_1622(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot) {
    timed_flag_effect(st, effects, rec, slot, EFF_HI_0001);
}

/* 170e:1691 -- handler 28: timed flag, high bit 0x2. */
void dk_eng_FUN_170e_1691(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot) {
    timed_flag_effect(st, effects, rec, slot, EFF_HI_0002);
}

/* 170e:1700 -- handler 29 (LIGHTNG): remove the slot, nothing else
 * (the strike itself is handled by 0502's type-1 path). */
void dk_eng_FUN_170e_1700(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot) {
    (void)rec;
    dk_eng_FUN_170e_0673(st, effects, slot);
}

/* 170e:1714 -- handler 31 (DISPELL): unless the dispel lock
 * (unk_0cd8) is set, roll against (weighted stats >> 1) + level*2.
 * On success the thunder message plays and each of the first TWO
 * monster records of the caster's faction (the original's loop
 * bound is 0x641A -- two monsters, not four) takes random(level*10)
 * damage.  The slot is removed whenever the lock is clear, win or
 * lose; with the lock set the slot persists and retries next tick. */
void dk_eng_FUN_170e_1714(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot) {
    uint8_t level = rec->level;

    if (st->unk_0cd8 == 0) {
        int score = dk_eng_FUN_1c82_0506(st, dispel_weights(st), rec);
        int i;
        /* The original halves with an arithmetic shift (SAR);
         * both target compilers implement >> on negative ints as
         * an arithmetic shift, which is what this relies on. */
        score = (score >> 1) + (int)level * 2;
        if (dk_rand_n(100) <= score) {
            show_msg(st, 0, 0xDE);
            show_msg_for(st, rec, 58, 0xDE);
            for (i = 0; i < 2; i++) {
                dk_char_record_t *monster = &st->monster_records[i];
                if ((monster->hp_cur != 0) &&
                    (monster->class_mask_monster == st->ui_char_flag)) {
                    int damage = dk_rand_n((int)level * 10);
                    dk_eng_FUN_1a4a_0646(st, monster, damage);
                }
            }
        }
        dk_eng_FUN_170e_0673(st, effects, slot);
    }
}

/* 170e:17f9 -- handler 32 (CURE): announce "cures the group" and
 * set the cure flag (high 0x40) on every living party member of
 * the caster's faction.  Then the slot is removed.
 *
 * (The CSV row `caseD_0` @ 170e:1824 is part of this function --
 * it points at a byte inside this function's loop tail -- and is
 * folded in here.) */
void dk_eng_FUN_170e_17f9(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot) {
    int i;

    show_msg_for(st, rec, 57, 0xDE);
    for (i = 0; i < DK_PARTY_SIZE; i++) {
        dk_char_record_t *member = &st->party_records[i];
        if ((member->hp_cur != 0) &&
            (member->class_mask_monster == rec->class_mask_monster)) {
            member->effect_flags |= EFF_HI_0040;
        }
    }
    dk_eng_FUN_170e_0673(st, effects, slot);
}

/* 170e:187f -- handler 33 (ANTIMAT).  The original handler
 * only removed the slot: the projectile (0502 status 33)
 * recorded its target in fired_once, but nothing ever ran
 * the spell-damage attack, so the spell-11 branch of
 * 1c82:0d14 was dead and ANTIMAT could not hurt anything.
 * Run that attack on the recorded opposite-side target,
 * then remove the slot. */
void dk_eng_FUN_170e_187f(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot) {
    dk_spell_effect_t *effect;

    if (slot < 0 || slot > 7)
        return;
    effect = &effects[slot];

    if (effect->fired_once >= 1 && effect->fired_once <= 4) {
        /* Party casters carry DK_EFF_LEVELUP_OK and aim at
         * monsters; monster casters aim at the party (as in
         * 0beb). */
        dk_char_record_t *target =
            ((rec->effect_flags & DK_EFF_LEVELUP_OK) != 0)
                ? &st->monster_records[effect->fired_once - 1]
                : &st->party_records[effect->fired_once - 1];
        dk_eng_FUN_1c82_0d14(st, rec, target, effect);
    }
    dk_eng_FUN_170e_0673(st, effects, slot);
}

/* 170e:1893 -- handler 34 (BLINDNE): targeted flag, high mask 0x8000. */
void dk_eng_FUN_170e_1893(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot) {
    targeted_flag_effect(st, effects, rec, slot, 0, 0x8000);
}

/* ------------------------------------------------------------------ */
/* The effect-handler table and the per-tick driver (170e).           */
/* ------------------------------------------------------------------ */

/* The original's table at DS:0x0B56..0x0BE2 (35 far pointers,
 * indexed by the spell record's +13 effect id).  The port models it
 * as a function-pointer array; the table is declared in spells.h so
 * the test can check its shape. */
const dk_eng_spell_effect_handler_t dk_eng_spell_effect_handlers[DK_SPELL_EFFECT_HANDLERS] = {
    dk_eng_FUN_170e_07d9,              /* 0: remove slot */
    dk_eng_FUN_170e_089b,              /* 1: HEALMIN */
    dk_eng_FUN_170e_09ce,              /* 2: SPEED */
    dk_eng_FUN_170e_0ac9,              /* 3: stat buff, offset 0 */
    dk_eng_FUN_170e_0ae6,              /* 4: stat buff, offset 1 */
    dk_eng_FUN_170e_0b04,              /* 5: stat buff, offset 3 */
    dk_eng_FUN_170e_0b22,              /* 6: stat buff, offset 4 */
    dk_eng_FUN_170e_0b40,              /* 7: stat buff, offset 2 */
    dk_eng_FUN_170e_0b5e,              /* 8: stat buff, offset 5 */
    dk_eng_FUN_170e_0b7c,              /* 9: INVISIB (inverted flag 0x2) */
    dk_eng_FUN_170e_0c82,              /* 10: targeted flag 0x200 */
    dk_eng_FUN_170e_0d2a,              /* 11: targeted flag 0x400 */
    dk_eng_FUN_170e_0dd2,              /* 12: timed flag 0x1 */
    dk_eng_FUN_170e_0e41,              /* 13: timed flag 0x800 */
    dk_eng_FUN_170e_0f3a,              /* 14: ANTIMAG */
    dk_eng_FUN_170e_0ef6,              /* 15: TELEPOR */
    dk_eng_improv_stat_handler,        /* 16: IMPROV */
    dk_eng_FUN_170e_100a,              /* 17: UNLOCK */
    dk_eng_FUN_170e_10df,              /* 18: LOCK */
    dk_eng_FUN_170e_11ad,              /* 19: 0b9b on a monster */
    dk_eng_FUN_170e_1204,              /* 20: RESTORE */
    dk_eng_FUN_170e_1229,              /* 21: LIGHT */
    dk_eng_FUN_170e_1295,              /* 22: SHIELD */
    dk_eng_FUN_170e_13a7,              /* 23: RESUREC */
    dk_eng_FUN_170e_143f,              /* 24: poison */
    dk_eng_FUN_170e_1544,              /* 25: timed flag 0x4000 */
    dk_eng_FUN_170e_15b3,              /* 26: timed flag 0x8000 */
    dk_eng_FUN_170e_1622,              /* 27: timed flag high 0x1 */
    dk_eng_FUN_170e_1691,              /* 28: timed flag high 0x2 */
    dk_eng_FUN_170e_1700,              /* 29: LIGHTNG (remove slot) */
    dk_eng_FUN_170e_0931,              /* 30: HEALMAJ */
    dk_eng_FUN_170e_1714,              /* 31: DISPELL */
    dk_eng_FUN_170e_17f9,              /* 32: CURE */
    dk_eng_FUN_170e_187f,              /* 33: ANTIMAT strike */
    dk_eng_FUN_170e_1893,              /* 34: BLINDNE */
};

/* 170e:1939 -- run the effect handler for a slot: look up the
 * spell's +13 effect id and call the table entry.  The original
 * jumps through the table unchecked; every reachable effect id is
 * 0..34, so the port's bounds check is unreachable in practice. */
void dk_eng_FUN_170e_1939(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot) {
    const dk_spell_record_t *spell;
    if (!effects || !rec || slot < 0 || slot >= DK_EFFECT_SLOTS)
        return; 
    spell =
        dk_eng_spell_record(st, effects[slot].spell_idx);
    uint8_t effect_id = spell->effect_id;

    if (effect_id < DK_SPELL_EFFECT_HANDLERS) {
        dk_eng_spell_effect_handlers[effect_id](st, effects, rec, slot);
    }
}

/* 170e:1990 -- the per-tick effect driver for an array of records.
 * Each record's low flag bits 0x0600 are cleared first (the
 * handlers re-set them while their effects are live); then each
 * non-empty slot is dispatched by its first non-zero byte in the
 * order rec_0a (049a), rec_0b (0502), rec_0c (0638), rec_0d (1939).
 * Finally, if the status-active flag is set but the character is
 * not facing either way (unk_3f[0]/[1] != 0x0F), it is cleared.
 * Quirk, shared with 0710: a slot copied down by 0673 during a
 * handler is skipped this tick -- the scan advances anyway. */
void dk_eng_FUN_170e_1990(dk_engine_state_t *st, dk_char_record_t *recs,
                          int count) {
    int r;
    if (!recs || count <= 0)
        return; 

    for (r = 0; r < count; r++) {
        dk_char_record_t *rec = &recs[r];
        int s = 0;

        rec->effect_flags &= ~0x00000600u;
        while ((s < DK_EFFECT_SLOTS) &&
               ((rec->effects[s].rec_0a != 0) ||
                (rec->effects[s].rec_0b != 0) ||
                (rec->effects[s].rec_0c != 0) ||
                (rec->effects[s].rec_0d != 0))) {
            dk_spell_effect_t *slot = &rec->effects[s];
            if (slot->rec_0a != 0) {
                dk_eng_FUN_170e_049a(st, slot, rec);
            } else if (slot->rec_0b != 0) {
                dk_eng_FUN_170e_0502(st, slot, rec, r);
            } else if (slot->rec_0c != 0) {
                dk_eng_FUN_170e_0638(st, slot, rec);
            } else if (slot->rec_0d != 0) {
                dk_eng_FUN_170e_1939(st, rec->effects, rec, s);
            }
            s++;
        }
        if (((rec->effect_flags & DK_EFF_STATUS_ACTIVE) != 0) &&
            (rec->unk_3f[0] != 0x0F) && (rec->unk_3f[1] != 0x0F)) {
            rec->effect_flags &= ~DK_EFF_STATUS_ACTIVE;
        }
    }
}

/* 170e:1aca -- drive the effects of the whole party and all four
 * monster records, one tick. */
void dk_eng_FUN_170e_1aca(dk_engine_state_t *st) {
    dk_eng_FUN_170e_1990(st, st->party_records, DK_PARTY_SIZE);
    dk_eng_FUN_170e_1990(st, st->monster_records, DK_PARTY_SIZE);
}

/* 170e:1aeb -- find the first empty effect slot (all four
 * rec_0a..rec_0d bytes zero), or 8 if the record is full. */
int dk_eng_FUN_170e_1aeb(dk_engine_state_t *st, dk_char_record_t *rec) {
    int s = 0;
    (void)st;

    while ((s < DK_EFFECT_SLOTS) &&
           ((rec->effects[s].rec_0a != 0) ||
            (rec->effects[s].rec_0b != 0) ||
            (rec->effects[s].rec_0c != 0) ||
            (rec->effects[s].rec_0d != 0))) {
        s++;
    }
    return s;
}

/* 170e:1b21 -- cast a spell.  Nothing happens if the caster already
 * has a status effect running.  A monster caster with magic
 * suppressed (unk_6976 bit 0x80 clear) gets the "You can't cast
 * spells right now..." message instead.  Otherwise the first free
 * slot is filled: the MP cost (halved by flag high 0x8) is checked
 * against the caster's MP, the cast sound plays (except for spell
 * 3, LIGHTNG, which is silent -- its strike makes the sound), the
 * duration is computed (level-scaled if the 0x8000 bit is set,
 * capped at 0xFFF -- ENHANCED saturates where the
 * original wrapped), and the slot is built.  A non-zero dispatch
 * code sets the status-active flag; the 0x4000 flag bit is always
 * set; slot+0x15 is the caster's faction unless the spell's 0x80
 * flag bit is set (then 0xFF); and a monster caster casting a
 * spell with the 0x40 flag bit toggles weapon mode (1027). */
void dk_eng_FUN_170e_1b21(dk_engine_state_t *st, dk_char_record_t *rec,
                          int spell_idx, int x, int y) {
    const dk_spell_record_t *spell;
    int slot_idx;
    uint16_t cost;
    uint16_t duration;

    if ((rec->effect_flags & DK_EFF_STATUS_ACTIVE) != 0) {
        return;
    }
    if (((st->unk_6976 & 0x80u) == 0) &&
        ((rec->effect_flags & DK_EFF_LEVELUP_OK) != 0)) {
        dk_eng_dialogue_line_builder(st, st->cant_cast_msg, 0xDE);
        dk_eng_dialogue_line_builder(st, st->right_now_msg, 0xDE);
        return;
    }
    slot_idx = dk_eng_FUN_170e_1aeb(st, rec);
    if (slot_idx == DK_EFFECT_SLOTS) {
        return;
    }
    spell = dk_eng_spell_record(st, spell_idx);
    cost = spell_mp_cost(spell);
    if ((rec->effect_flags & EFF_HI_0008) != 0) {
        cost = (uint16_t)(cost >> 1);
    }
    if (cost > rec->mp_cur) {
        return;
    }
    if (spell_idx != 3) {
        dk_eng_sound_event(st, 0x17);
    }
    /* ENHANCED (original bug): the original masked the
     * level-scaled duration with 0xFFF, so it wrapped instead of
     * capping -- INVISIB (320/level) fell to 64 ticks at level 13
     * (4160 & 0xFFF), 384 at 14, and STRENGH/CONFUSI (200/level)
     * wrapped at level 21.  Saturate at the 0xFFF cap the mask
     * evidently intended; durations at or below the cap are
     * unchanged.  See ORIGINAL_BUGS_FIXED.md. */
    duration = dk_eng_fee_scale(st, rec, spell_duration_raw(spell),
                                0x8000);
    if (duration > 0xFFFu) {
        duration = 0xFFFu;
    }
    rec->effects[slot_idx].duration = duration;
    rec->effects[slot_idx].spell_idx = (uint8_t)spell_idx;
    dk_eng_effect_slot_build(st, &rec->effects[slot_idx], spell, x, y);
    if (spell_dispatch(spell) != 0) {
        rec->effect_flags |= DK_EFF_STATUS_ACTIVE;
    }
    rec->mp_cur = (uint8_t)(rec->mp_cur - cost);
    rec->effect_flags |= EFF_HI_4000;
    if ((spell_class_flags(spell) & 0x80u) == 0) {
        rec->effects[slot_idx].unk_15 = st->ui_char_flag;
    } else {
        rec->effects[slot_idx].unk_15 = 0xFF;
    }
    if (((rec->effect_flags & DK_EFF_LEVELUP_OK) != 0) &&
        ((spell_class_flags(spell) & 0x40u) != 0)) {
        dk_eng_FUN_1c82_1027(st, rec);
    }
}

/* 170e:1cf0 -- the zone-9 click (spell-bar row select): the row is
 * (x - 3) >> 4.  If that party member is alive and a button is
 * down, clear unk_08c2 and record the row in unk_698a.  Zone 9
 * guarantees 3 <= x <= 63, hence 0 <= row <= 3. */
void dk_eng_FUN_170e_1cf0(dk_engine_state_t *st, int x) {
    int i = (x - 3) >> 4;

    if (i < 0 || i > 3)
        return;
    if ((st->party_records[i].hp_cur != 0) &&
        (st->pointer_state.buttons_b != 0)) {
        st->unk_08c2 = 0;
        st->unk_698a = (uint16_t)i;
    }
}

/* 170e:1d36 -- fire a bow: like a cast, but the slot is built from
 * the dummy spell (index 0) with duration 0, and the sound is 0x0E.
 * Nothing happens if the caster already has a status effect
 * running or has no free slot. */
void dk_eng_FUN_170e_1d36(dk_engine_state_t *st, dk_char_record_t *rec, int x,
                          int y) {
    int slot_idx;

    if ((rec->effect_flags & DK_EFF_STATUS_ACTIVE) != 0) {
        return;
    }
    slot_idx = dk_eng_FUN_170e_1aeb(st, rec);
    if (slot_idx == DK_EFFECT_SLOTS) {
        return;
    }
    rec->effects[slot_idx].unk_15 = st->ui_char_flag;
    rec->effects[slot_idx].duration = 0;
    rec->effects[slot_idx].spell_idx = 0;
    dk_eng_effect_slot_build(st, &rec->effects[slot_idx],
                             dk_eng_spell_record(st, 0), x, y);
    rec->effect_flags |= DK_EFF_STATUS_ACTIVE;
    dk_eng_sound_event(st, 0x0E);
}

/* 170e:1dcb -- find the party member (or monster) under a click.
 * The point is adjusted in place first (x - 0x40, y - 3).  The
 * party scan skips the current character, the dead and other
 * factions, and requires the point to be within 10 horizontally
 * and 28 vertically above the sprite; among the matches the one
 * with the LARGEST sprite_y (lowest on screen) wins.  If no party
 * member matches and check_monsters is set, a 2x2 box around the
 * point is tested against the monsters: 1 on a hit, -1 otherwise
 * (the monster index is discarded). */
int dk_eng_FUN_170e_1dcb(dk_engine_state_t *st, int x, int y,
                         int check_monsters) {
    int xa = x - 0x40;
    int ya = y - 3;
    int best = -1;
    int best_y = 0;
    int i;

    for (i = 0; i < DK_PARTY_SIZE; i++) {
        dk_char_record_t *member = &st->party_records[i];
        if ((i != (int)st->current_char_index) && (member->hp_cur != 0) &&
            (member->class_mask_monster == st->ui_char_flag) &&
            ((int)member->sprite_x - 10 <= xa) &&
            (xa <= (int)member->sprite_x + 10) &&
            ((int)member->sprite_y - 0x1C <= ya) &&
            (ya <= (int)member->sprite_y) &&
            (best_y < (int)member->sprite_y)) {
            best_y = (int)member->sprite_y;
            best = i;
        }
    }
    if ((check_monsters != 0) && (best == -1)) {
        int16_t rect[4];
        uint16_t hit;
        rect[0] = (int16_t)(xa - 1);
        rect[1] = (int16_t)(ya - 1);
        rect[2] = (int16_t)(xa + 1);
        rect[3] = (int16_t)(ya + 1);
        hit = dk_eng_FUN_191b_0ef9(st, rect, 4, (int)st->ui_char_flag, 1);
        best = ((hit & 0x2000u) == 0) ? -1 : 1;
    }
    return best;
}

/* 170e:1ed1 -- the zone-1 click.  Button 1 acts with the current
 * character (1537, at y + 2); button 2 selects the party member
 * under the click, or moves the current character (04ab) if the
 * click is on empty ground or on the current character.  The
 * unk_1b16 latch makes each physical press act only once (it is
 * cleared by the dispatcher when no button is down). */
void dk_eng_FUN_170e_1ed1(dk_engine_state_t *st, int button, int x, int y) {
    if (button == 1) {
        if (st->unk_1b16 == 0) {
            dk_char_record_t *cur;
            st->unk_1b16 = 1;
            cur = current_char(st);
            dk_eng_FUN_1c82_1537(st, (int)st->current_char_index, cur, x,
                                 y + 2);
        }
    } else if ((button == 2) && (st->unk_1b16 == 0)) {
        int hit;
        st->unk_1b16 = 1;
        hit = dk_eng_FUN_170e_1dcb(st, x, y + 2, 0);
        if ((hit == -1) || (hit == (int)st->current_char_index)) {
            dk_char_record_t *cur = current_char(st);
            dk_eng_FUN_1564_04ab(st, cur, (int)st->current_char_index, x,
                                 y + 2);
        } else {
            dk_char_record_t *cur;
            dk_eng_FUN_170e_0006(st, hit);
            cur = current_char(st);
            cur->unk_3a = st->ui_char_flag;
        }
    }
}

/* 170e:1f77 -- click_dispatcher: the main click handler.  (Ghidra's
 * decompile of this function is unusable; the port is built from
 * the disassembly.)  If the save word at 0x032A is non-zero,
 * nothing happens.  Otherwise the zone under the pointer is looked
 * up in the 9-entry zone table:
 *   1: the play area -- 1ed1, unless save word 0x030A bit 0x80
 *      is set;
 *   2-5: the party portraits -- button 2 selects the character
 *      (or runs the temple service when 0x030A bit 0x400 is set);
 *      button 1 sets main_loop_flag to the portrait index + 1;
 *   6: the spell bar -- 11eb;
 *   7: button 2 clears the dialogue line; button 1 runs the
 *      1e21:17ca no-op stub;
 *   8: nothing;
 *   9: the spell-bar row select -- 1cf0. */
void dk_eng_click_dispatcher(dk_engine_state_t *st) {
    int x;
    int y;
    int button;
    int zone;

    if (save_word_032a(st) != 0) {
        return;
    }
    x = (int)st->pointer_state.ptr_x;
    y = (int)st->pointer_state.ptr_y;
    button = (int)st->pointer_state.buttons_b;
    if (button == 0) {
        st->unk_1b16 = 0;
    }
    /* dk_zone_rect_t is 4 x int16 (x0, y0, x1, y1), so the table
     * is the int16 rect array 01f7 reads.  Copy it to an aligned
     * local first: main_zone_table is a packed member
     * (alignment 1), so casting it to const int16_t * is formally
     * UB / strict-aliasing even though DS:1DEC is even and the
     * state base is now 16-byte aligned. */
    {
        int16_t rects[DK_SCREEN_ZONES * 4];
        memcpy(rects, st->main_zone_table, sizeof(rects));
        zone = dk_eng_FUN_1564_01f7(x, y, rects, DK_SCREEN_ZONES);
    }
    if (zone <= 0) {
        return;
    }
    if (zone > DK_SCREEN_ZONES) {
        return;
    }
    /* Enhanced modern mouse: left click acts in the play
     * area / spell bar (original DOS mapping had attack on
     * the right button, which reads as broken today). */
    button = qol_modern_button(zone, button);

    switch (zone) {
    case 1:
        if ((save_word_030a(st) & 0x80u) == 0) {
            dk_eng_FUN_170e_1ed1(st, button, x, y);
        }
        break;
    case 2:
    case 3:
    case 4:
    case 5: {
        int idx = zone - 2;
        if (button == 2) {
            if ((save_word_030a(st) & 0x400u) != 0) {
                dk_eng_temple_service(st, idx);
            } else if (st->party_records[idx].hp_cur != 0) {
                dk_char_record_t *cur;
                dk_eng_FUN_170e_0006(st, idx);
                cur = current_char(st);
                cur->unk_3a = st->ui_char_flag;
                cur->effect_flags &= ~EFF_HI_0020;
            }
        } else if (button == 1) {
            st->main_loop_flag = (uint16_t)(idx + 1);
        }
        break;
    }
    case 6: {
        /* 11eb reads buttons_b directly; present the
         * modern-translated button for this call only. */
        uint16_t saved = st->pointer_state.buttons_b;
        st->pointer_state.buttons_b = (uint16_t)button;
        dk_eng_FUN_1c82_11eb(st, x, y);
        st->pointer_state.buttons_b = saved;
        break;
    }
    case 7:
        /* Either button clears the message in Enhanced. */
        if (button != 0) {
            show_msg(st, 0, 1);
            fun_1e21_17ca_noop(st);
        }
        break;
    case 8:
        break;
    case 9:
        dk_eng_FUN_170e_1cf0(st, x);
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* Spell selection and targeting (1c82).                              */
/* ------------------------------------------------------------------ */

/* 1c82:1027 -- toggle weapon mode.  The +0x39 byte gets bits 0x11
 * either way.  Entering weapon mode: set low flag 0x10, stash the
 * selected spell (+0x55) in +0x38, clear +0x55 and set the spell
 * bound (+0x54) to 1.  Leaving it: clear 0x10, restore +0x55 from
 * the stash and set the bound to 0x20.
 *
 * NOTE: +0x38 is declared `class_group` in records.h; this function
 * clobbers it with the stashed spell index on the first toggle, and
 * no runtime reader of the class-group value is known.  See
 * NOTES.md. */
void dk_eng_FUN_1c82_1027(dk_engine_state_t *st, dk_char_record_t *rec) {
    (void)st;
    rec->unk_39 = (uint8_t)(rec->unk_39 | 0x11u);
    if ((rec->effect_flags & EFF_LO_0010) == 0) {
        rec->effect_flags |= EFF_LO_0010;
        rec->class_group = rec->unk_54[1];
        rec->unk_54[1] = 0;
        rec->unk_54[0] = 1;
    } else {
        rec->effect_flags &= ~EFF_LO_0010;
        rec->unk_54[1] = rec->class_group;
        rec->unk_54[0] = 0x20;
    }
}

/* The shared castability test of 1099/113d: the spell is castable
 * if the caster has enough MP (halved by flag high 0x8), is high
 * enough level, and its class mask overlaps the spell's. */
static int spell_castable(dk_engine_state_t *st, dk_char_record_t *rec,
                          const dk_spell_record_t *spell) {
    uint16_t cost = spell_mp_cost(spell);
    (void)st;
    if ((rec->effect_flags & EFF_HI_0008) != 0) {
        cost = (uint16_t)(cost >> 1);
    }
    if (rec->mp_cur < cost) {
        return 0;
    }
    if (rec->level < spell_min_level(spell)) {
        return 0;
    }
    if ((rec->class_mask & spell_class_flags(spell)) == 0) {
        return 0;
    }
    return 1;
}

/* 1c82:1099 -- step the selected spell (+0x55) DOWN to the nearest
 * castable one, or restore the original and return 0 if none is.
 * On success +0x39 gains bit 0x1. */
int dk_eng_FUN_1c82_1099(dk_engine_state_t *st, dk_char_record_t *rec) {
    uint8_t orig = rec->unk_54[1];

    for (;;) {
        const dk_spell_record_t *spell;
        if (rec->unk_54[1] == 0) {
            rec->unk_54[1] = orig;
            return 0;
        }
        rec->unk_54[1] = (uint8_t)(rec->unk_54[1] - 1);
        spell = dk_eng_spell_record(st, rec->unk_54[1]);
        if (spell_castable(st, rec, spell)) {
            break;
        }
    }
    rec->unk_39 = (uint8_t)(rec->unk_39 | 1u);
    return 1;
}

/* 1c82:113d -- step the selected spell (+0x55) UP to the nearest
 * castable one, bounded by +0x54 (the spell-count bound); restore
 * the original and return 0 if none is.  On success +0x39 gains
 * bit 0x1.  (Ghidra's decompile returns `next & 0xff00` on the
 * failure path; the disassembly shows `mov $0, %al` -- the return
 * is 0.) */
int dk_eng_FUN_1c82_113d(dk_engine_state_t *st, dk_char_record_t *rec) {
    uint8_t orig = rec->unk_54[1];

    for (;;) {
        uint16_t next = (uint16_t)((uint16_t)rec->unk_54[1] + 1u);
        const dk_spell_record_t *spell;
        if ((uint16_t)rec->unk_54[0] <= next) {
            rec->unk_54[1] = orig;
            return 0;
        }
        rec->unk_54[1] = (uint8_t)(rec->unk_54[1] + 1);
        spell = dk_eng_spell_record(st, rec->unk_54[1]);
        if (spell_castable(st, rec, spell)) {
            break;
        }
    }
    rec->unk_39 = (uint8_t)(rec->unk_39 | 1u);
    return 1;
}

/* 1c82:11eb -- the spell-bar click.  The bar starts at zone-table
 * entry 5 (x0 6, y0 138); each party row is a 14-pixel band
 * (y0+14r < y <= y0+14r+14), split into a left half (x0+1..x0+0x1F,
 * previous spell) and a right half (x0+0x1F..x0+0x3D, next spell).
 * Every row's +0x39 byte is set to 0x10 as the scan passes it,
 * whether or not the click is in that row.  Button 2 steps the
 * spell with a debounce counter (unk_1d0c: the step only runs when
 * the counter is 0 or above 5, and the counter increments on every
 * button-2 click); button 1 with a zero counter selects the
 * character and toggles weapon mode.  A successful step or select
 * ends the scan (the remaining rows are not processed). */
void dk_eng_FUN_1c82_11eb(dk_engine_state_t *st, int x, int y) {
    int x0 = (int)st->main_zone_table[5].x0;
    int x_left = x0 + 1;
    int x_mid = x0 + 0x1F;
    int x_end = x0 + 0x3D;
    int y_top = (int)st->main_zone_table[5].y0;
    int row;

    for (row = 0; row < DK_PARTY_SIZE; row++) {
        dk_char_record_t *rec = &st->party_records[row];
        int y_bot = y_top + 14;

        rec->unk_39 = 0x10;
        if ((rec->hp_cur != 0) && (y_top < y) && (y <= y_bot)) {
            if ((int)st->pointer_state.buttons_b == 0) {
                st->unk_1d0c = 0;
            }
            if ((x_left <= x) && (x < x_mid)) {
                /* Left half: previous spell. */
                st->unk_6982 = (uint16_t)(row + 1);
                if ((rec->effect_flags & EFF_LO_0010) == 0) {
                    rec->unk_39 = (uint8_t)(rec->unk_39 | 2u);
                }
                if ((int)st->pointer_state.buttons_b == 2) {
                    if ((st->unk_1d0c == 0) || (st->unk_1d0c > 5)) {
                        if (dk_eng_FUN_1c82_1099(st, rec) != 0) {
                            st->unk_1d0c =
                                (uint16_t)(st->unk_1d0c + 1);
                            return;
                        }
                    }
                    st->unk_1d0c = (uint16_t)(st->unk_1d0c + 1);
                }
            } else if ((x_mid <= x) && (x < x_end)) {
                /* Right half: next spell. */
                st->unk_6982 = (uint16_t)(row + 1);
                if ((rec->effect_flags & EFF_LO_0010) == 0) {
                    rec->unk_39 = (uint8_t)(rec->unk_39 | 4u);
                }
                if ((int)st->pointer_state.buttons_b == 2) {
                    if ((st->unk_1d0c == 0) || (st->unk_1d0c > 5)) {
                        if (dk_eng_FUN_1c82_113d(st, rec) != 0) {
                            st->unk_1d0c =
                                (uint16_t)(st->unk_1d0c + 1);
                            return;
                        }
                    }
                    st->unk_1d0c = (uint16_t)(st->unk_1d0c + 1);
                }
            }
            if (((int)st->pointer_state.buttons_b == 1) &&
                (st->unk_1d0c == 0) && (x_left <= x) && (x < x_end)) {
                dk_char_record_t *cur;
                st->unk_1d0c = 1;
                dk_eng_FUN_170e_0006(st, (int)st->unk_6982 - 1);
                cur = current_char(st);
                cur->unk_3a = st->ui_char_flag;
                dk_eng_FUN_1c82_1027(st, rec);
                return;
            }
        }
        y_top += 14;
    }
}

/* 1c82:1537 -- act with a character at a point.  In spell mode
 * (low flag 0x10 clear) the selected spell is cast at the point
 * (adjusted by -0x40/-3) and the "acted" flag (high 0x80) is set.
 * In weapon mode: with a held weapon, a negative word at rec+0x20
 * aborts the action entirely (no flag change); a bow (held item
 * variant 1) fires on a 1-in-3 chance and CLEARS the acted flag;
 * anything else moves/attacks through 04ab (which applies the
 * -0x40/-3 adjustment itself) and sets the acted flag. */
void dk_eng_FUN_1c82_1537(dk_engine_state_t *st, int idx,
                          dk_char_record_t *rec, int x, int y) {
    if ((rec->effect_flags & EFF_LO_0010) == 0) {
        rec->unk_3c[1] = 0;
        dk_eng_FUN_170e_1b21(st, rec, (int)rec->unk_54[1], x - 0x40, y - 3);
    } else {
        int weapon = (int)rec->held_weapon_slot;
        /* Held_weapon_slot is save-persisted; a corrupt
         * value 8..254 (other than the 0x7F empty marker) must not
         * index items[8] -- treat it as empty-handed, as combat.c
         * already does. */
        if (weapon != DK_HELD_EMPTY && weapon < DK_ITEM_SLOTS) {
            /* The signed 16-bit word at rec + 0x20 (inside the
             * unk_1c bytes): negative means "cannot act yet". */
            int16_t word_20 = (int16_t)(uint16_t)(
                (uint16_t)rec->unk_1c[4] |
                ((uint16_t)rec->unk_1c[5] << 8));
            if (word_20 < 0) {
                return;
            }
            if (rec->items[weapon].variant == 1) {
                rec->unk_3c[1] = 0;
                if (dk_rand_n(3) == 0) {
                    dk_eng_FUN_170e_1d36(st, rec, x - 0x40, y - 3);
                }
                rec->effect_flags &= ~EFF_HI_0080;
                return;
            }
        }
        dk_eng_FUN_1564_04ab(st, rec, idx, x, y);
    }
    rec->effect_flags |= EFF_HI_0080;
}

/* 1c82:18cd -- the monster AI's spell step.  Runs only when
 * unk_6976 bit 0x20 is set and (unk_1956 is -1 or unk_5820 is 1).
 * Each living party member that has not acted this tick picks a
 * random living monster of its faction (kind 6 excluded) and acts
 * on it through 1537. */
void dk_eng_FUN_1c82_18cd(dk_engine_state_t *st) {
    int i;

    if (((st->unk_6976 & 0x20u) == 0) ||
        !((st->unk_1956 == 0xFFFFu) || (st->unk_5820 == 1))) {
        return;
    }
    for (i = 0; i < DK_PARTY_SIZE; i++) {
        dk_char_record_t *member = &st->party_records[i];
        if ((member->hp_cur != 0) &&
            ((member->effect_flags & EFF_HI_0080) == 0)) {
            int targets[DK_PARTY_SIZE];
            int n = 0;
            int j;
            for (j = 0; j < DK_PARTY_SIZE; j++) {
                dk_char_record_t *monster = &st->monster_records[j];
                if ((monster->hp_cur != 0) &&
                    (monster->unk_194[3] != 6) &&
                    (monster->class_mask_monster ==
                     member->class_mask_monster)) {
                    targets[n++] = j;
                }
            }
            if (n != 0) {
                dk_char_record_t *monster =
                    &st->monster_records[targets[dk_rand_n(n)]];
                dk_eng_FUN_1c82_1537(st, i, member,
                                     (int)monster->sprite_x + 0x40,
                                     (int)monster->sprite_y + 5);
            }
        }
    }
}

/* ------------------------------------------------------------------ */
/* Effect slots and magic items (28a0).                               */
/* ------------------------------------------------------------------ */

/* 28a0:0009 -- spell_tick: read a magic item's variant byte
 * (magic_items[idx].variant, at rec + idx*6 + 0x95), decrement it
 * if it is positive, and return the ORIGINAL value.  (Missed by
 * Ghidra; recovered by hand.) */
int dk_eng_spell_tick(dk_engine_state_t *st, dk_char_record_t *rec, int idx) {
    int value;
    (void)st;

    if (idx < 0 || idx > 7)
        return 0; /* magic slots are 0..7 */
    value = (int)rec->magic_items[idx].variant;
    if (value > 0) {
        rec->magic_items[idx].variant = (uint8_t)(value - 1);
    }
    return value;
}

/* 28a0:0043 -- effect_slot_build: fill an effect slot from a spell
 * record: fired_once = 0, the +10..+13 bytes copied into
 * rec_0a..rec_0d, and the target point stored as u16s. */
void dk_eng_effect_slot_build(dk_engine_state_t *st, dk_spell_effect_t *slot,
                              const dk_spell_record_t *spell, int x, int y) {
    (void)st;
    slot->fired_once = 0;
    slot->rec_0a = spell->has_status;   /* +10 dispatch code */
    slot->rec_0b = spell->status_type;  /* +11 status type */
    slot->rec_0c = spell->unk_0c;       /* +12 */
    slot->rec_0d = spell->effect_id;    /* +13 effect id */
    slot->x = (uint16_t)x;
    slot->y = (uint16_t)y;
}

/* 28a0:00db -- spell_record_indexer: build an effect slot for a
 * spell index the item way -- duration 50, slot+0x15 = 0xFF, the
 * target point is the character's own sprite position, and a
 * non-zero dispatch code sets the status-active flag.
 *
 * In the binary this is an alternate entry point INSIDE
 * effect_slot_build_2's body (no prologue, no callers anywhere);
 * the port implements it as a real function that 0096 calls. */
void dk_eng_spell_record_indexer(dk_engine_state_t *st, dk_char_record_t *rec,
                                 int slot, int spell_idx) {
    const dk_spell_record_t *spell;
    dk_spell_effect_t *s;

    if (slot < 0 || slot >= DK_EFFECT_SLOTS)
        return;
    spell = dk_eng_spell_record(st, spell_idx);
    s = &rec->effects[slot];

    s->duration = DK_EFFECT_DURATION_NEW;
    s->spell_idx = (uint8_t)spell_idx;
    s->unk_15 = 0xFF;
    dk_eng_effect_slot_build(st, s, spell, (int)rec->sprite_x,
                             (int)rec->sprite_y);
    if (spell->has_status != 0) {
        rec->effect_flags |= DK_EFF_STATUS_ACTIVE;
    }
}

/* 28a0:0096 -- effect_slot_build_2: apply a spell index to a
 * character the item way.  Dead characters get nothing.  Index 1
 * (HEALMIN) heals 8 HP directly instead of building a slot;
 * anything else builds a slot through the indexer (if one is
 * free). */
void dk_eng_effect_slot_build_2(dk_engine_state_t *st, dk_char_record_t *rec,
                                int spell_idx) {
    int slot_idx;

    if (rec->hp_cur == 0) {
        return;
    }
    if (spell_idx == 1) {
        dk_eng_FUN_170e_07ed(st, rec, 8);
        return;
    }
    slot_idx = dk_eng_FUN_170e_1aeb(st, rec);
    if (slot_idx == DK_EFFECT_SLOTS) {
        return;
    }
    dk_eng_spell_record_indexer(st, rec, slot_idx, spell_idx);
}

/* Set or clear one effect_flags bit, per 016f's enable word. */
static void set_flag_bit(dk_char_record_t *rec, uint32_t bit, int enable) {
    if (enable != 0) {
        rec->effect_flags |= bit;
    } else {
        rec->effect_flags &= ~bit;
    }
}

/* Add or subtract 2 from an effective-stat counter, per 016f's
 * enable word.  The arithmetic wraps like the original's. */
static void bump_counter(uint8_t *counter, int enable) {
    if (enable != 0) {
        *counter = (uint8_t)(*counter + 2);
    } else {
        *counter = (uint8_t)(*counter - 2);
    }
}

/* 28a0:016f -- the passive-effect dispatcher for magic items.  The
 * effect id is its own id space (the magic item's power byte &
 * 0x1F), matching neither the spell +11 column nor the +13 column:
 *   2: flag bit 0x100000     3: flag bit 0x100
 *   4: +0x48 counter +-2     5: flag bit 0x8
 *   6: flag bit 0x80000      7: flag bit 0x2000
 *   8: +0x49 counter +-2     9: +0x4B counter +-2
 *  10: +0x4C counter +-2    11: +0x4A counter +-2
 *  12: +0x4D counter +-2    13: flag bit 0x20000
 *  14: flag bit 0x4000      15: flag bit 0x8000
 * Any other id does nothing.  `enable` sets the flag / adds 2 when
 * non-zero, clears it / subtracts 2 when zero (so enabling twice
 * adds 4).  `unused` (the power byte >> 5) is never read.
 *
 * (The CSV row `caseD_0` @ 28a0:01e2 is part of this function --
 * it points at a byte inside the effect-3 case body -- and is
 * folded in here.) */
void dk_eng_FUN_28a0_016f(dk_engine_state_t *st, dk_char_record_t *rec,
                          int effect, int enable, int unused) {
    (void)st;
    (void)unused;

    switch (effect) {
    case 2:
        set_flag_bit(rec, 0x00100000u, enable);
        break;
    case 3:
        set_flag_bit(rec, EFF_LO_0100, enable);
        break;
    case 4:
        bump_counter(&rec->unk_48, enable);
        break;
    case 5:
        set_flag_bit(rec, EFF_LO_0008, enable);
        break;
    case 6:
        set_flag_bit(rec, 0x00080000u, enable);
        break;
    case 7:
        set_flag_bit(rec, EFF_LO_2000, enable);
        break;
    case 8:
        bump_counter(&rec->unk_49[0], enable);
        break;
    case 9:
        bump_counter(&rec->unk_49[2], enable);
        break;
    case 10:
        bump_counter(&rec->unk_49[3], enable);
        break;
    case 11:
        bump_counter(&rec->unk_49[1], enable);
        break;
    case 12:
        bump_counter(&rec->unk_49[4], enable);
        break;
    case 13:
        set_flag_bit(rec, EFF_HI_0002, enable);
        break;
    case 14:
        set_flag_bit(rec, EFF_LO_4000, enable);
        break;
    case 15:
        set_flag_bit(rec, EFF_LO_8000, enable);
        break;
    default:
        break;
    }
}

/* 28a0:0448 -- apply a magic item's effect when it is worn or
 * removed.  The item's power byte splits into a type (bits 5..7)
 * and an argument (bits 0..4):
 *   0 spellbook: on wear, toggle the item's 0x80 worn bit and open
 *     the spellbook screen (0f25); on removal, nothing.
 *   1 sceptre, 3 ring: the passive-effect dispatcher (016f) with
 *     the argument as the effect id.
 *   2 phial: on wear, mark +0x41 as 0x40|slot, take one charge
 *     (spell_tick); if a charge was left, apply the spell the
 *     phial table maps the argument to.
 *   4: mark +0x41 as 0x80|slot and raise the light level by 4 on
 *     wear; on removal zero the light level.  Refresh the screen
 *     unless the main loop is running.
 *   5: mark +0x41 as 0x20|slot on wear.
 * Types above 5 do nothing.  Every path -- including the early
 * exits -- sets unk_676a to 1.  (The original returns a value in
 * AX, but every caller ignores it; the port is void.) */
void dk_eng_FUN_28a0_0448(dk_engine_state_t *st, dk_char_record_t *rec,
                          int slot, int enable) {
    dk_item_t *item;
    uint8_t power;

    /* slot comes from the +0x41 marker byte or a slot scan;
     * live values are 0..7.  unk_676a is set on every path. */
    if (slot < 0 || slot > 7) {
        st->unk_676a = 1;
        return;
    }
    item = &rec->magic_items[slot];
    power = item->power;
    int type = (int)(power >> 5);
    int arg = (int)(power & 0x1F);

    switch (type) {
    case 0:
        if (enable == 0) {
            break;
        }
        item->flags = (uint8_t)(item->flags ^ 0x80u);
        dk_eng_FUN_2435_0f25(st, rec, (uint16_t)item->variant, 0);
        break;
    case 1:
    case 3:
        dk_eng_FUN_28a0_016f(st, rec, arg, enable, type);
        break;
    case 2: {
        int left;
        rec->unk_3f[2] = 0;
        if (enable == 0) {
            break;
        }
        rec->unk_3f[2] = (uint8_t)(0x40u | (uint8_t)slot);
        left = dk_eng_spell_tick(st, rec, slot);
        if (left == 0) {
            break;
        }
        dk_eng_effect_slot_build_2(st, rec,
                                   (int)phial_spell_index(st, arg));
        break;
    }
    case 4:
        rec->unk_3f[2] = 0;
        if (enable != 0) {
            rec->unk_3f[2] = (uint8_t)(0x80u | (uint8_t)slot);
            rec->unk_5d[1] = (uint8_t)(rec->unk_5d[1] + 4);
        } else {
            rec->unk_5d[1] = 0;
        }
        if (st->main_loop_flag == 0) {
            dk_eng_FUN_1564_000c(st);
        }
        break;
    case 5:
        rec->unk_3f[2] = 0;
        if (enable != 0) {
            rec->unk_3f[2] = (uint8_t)(0x20u | (uint8_t)slot);
        }
        break;
    default:
        break;
    }
    st->unk_676a = 1;
}

/* 28a0:0598 -- an empty stub in the original (a single `retf`),
 * called once from the main initialisation (FUN_13ad_14d9).
 * Nothing to port. */
void dk_eng_FUN_28a0_0598(dk_engine_state_t *st) {
    (void)st;
}
