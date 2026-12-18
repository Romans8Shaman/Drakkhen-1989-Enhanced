/*
 * combat.h -- Drakkhen engine combat subsystem (Stage 2b part 2).
 *
 * Monster ticks + monster AI, encounters, loot/XP paths, damage.
 * 86 functions ported from the CSV's 88 combat rows (see NOTES.md:
 * 1c82:0200 is the tail of 00d5, 22db:1048 is not a function).
 *
 * Every function carries its original segment:offset in a comment.
 * Renames use the dk_eng_ prefix and the established names from the
 * inventory / recovered files (dk_eng_damage, dk_eng_spawn_monster,
 * dk_eng_create_monster, ...).  Everything else is
 * dk_eng_FUN_<seg>_<off>.
 *
 * Cross-subsystem calls: functions already declared by world.h
 * (pulled in through engine_state.h) are NOT redeclared here.
 * Functions owned by other subsystems but not declared in world.h
 * are declared as extern prototypes below (see DEPENDENCIES in
 * NOTES.md).  Two of those conflict with a sibling header's
 * declaration of the same symbol; combat.h uses the true
 * per-disassembly signature and NOTES.md records the conflict:
 *   - dk_eng_FUN_1f9d_2d60: 4 out-pointers (renderer.h says 3).
 *   - dk_eng_FUN_28f9_0009: original (kind, off, seg) shape
 *     (sound_game.h provides dk_sound_load_mons_chunk instead).
 */

#ifndef DRAKKHEN_ENGINE_COMBAT_H
#define DRAKKHEN_ENGINE_COMBAT_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "drakkhen/types.h"
#include "drakkhen/records.h"
#include "drakkhen/rng.h"
#include "engine_state.h"

/* ------------------------------------------------------------------ */
/* The mover type (dk_eng_mover_t, records.h) at record +0x24.        */
/* Stage 2x: the record declares it as a union member (like the       */
/* spell-effect slot), so these accessors return &rec->mover --       */
/* defined representation punning -- instead of casting byte          */
/* storage to dk_eng_mover_t * over the u8 sprite/unk fields.         */
/* ------------------------------------------------------------------ */

static inline dk_eng_mover_t *dk_combat_mover(dk_char_record_t *rec)
{
    return &rec->mover;
}

static inline const dk_eng_mover_t *dk_combat_mover_c(
    const dk_char_record_t *rec)
{
    return &rec->mover;
}

/* ------------------------------------------------------------------ */
/* Small helpers.                                                      */
/* ------------------------------------------------------------------ */

/* random(n) -- FUN_2429_000f: LCG rand() % n; n < 1 returns 0 WITHOUT
 * consuming a random number.  Never libc rand, never seeded. */
static inline int dk_combat_random(int n)
{
    if (n < 1)
        return 0;
    return (int)dk_lcg_rand() % n;
}

/* Unaligned little-endian u16/i16 access for packed regions
 * (world.c pattern). */
static inline uint16_t dk_combat_rd_u16(const uint8_t *p)
{
    uint16_t v;
    memcpy(&v, p, 2);
    return v;
}

static inline int16_t dk_combat_rd_i16(const uint8_t *p)
{
    int16_t v;
    memcpy(&v, p, 2);
    return v;
}

static inline void dk_combat_wr_u16(uint8_t *p, uint16_t v)
{
    memcpy(p, &v, 2);
}

static inline void dk_combat_wr_i16(uint8_t *p, int16_t v)
{
    memcpy(p, &v, 2);
}

/* Record index (0..7) of a party/monster record: the original's
 * FUN_1000_0452 signed 32-bit ldiv of (rec_off - 0x5A2E) / 0x19A.
 * Party records are 0..3, monsters 4..7. */
static inline int dk_combat_rec_index(const dk_engine_state_t *st,
                                      const dk_char_record_t *rec)
{
    uint16_t off = (uint16_t)((const uint8_t *)rec - (const uint8_t *)st);
    return (int)((int32_t)off - 0x5A2E) / 0x19A;
}

/* The shared rect scratch buffer DAT_676C (DS:0x676C, 5 u16 words)
 * is accessed through the DGROUP word accessors, not a cast word
 * pointer (Stage 2v cast-align audit). */

/* Message-table entry resolution (spells.c pattern): the table base
 * is msg_base_ptr_2, installed at runtime to point at msg_base_3;
 * a missing table yields the empty far pointer / empty string. */
static inline dk_farptr_t dk_combat_msg_entry(dk_engine_state_t *st,
                                              int idx)
{
    const uint8_t *table = dk_eng_farptr_c(st, st->msg_base_ptr_2);
    dk_farptr_t zero = { 0, 0 };
    if (table == NULL || idx < 0 ||
        (size_t)st->msg_base_ptr_2.offset + (size_t)idx * 4 + 4 >
            sizeof(dk_engine_state_t))
        return zero;
    return dk_load_farptr(table + (ptrdiff_t)idx * 4);
}

static inline const char *dk_combat_msg_string(dk_engine_state_t *st,
                                               int idx)
{
    dk_farptr_t entry = dk_combat_msg_entry(st, idx);
    const char *s = dk_eng_farptr_cstr(st, entry);
    return (s != NULL) ? s : "";
}

/* ------------------------------------------------------------------ */
/* Character-record byte fields without named struct members         */
/* (records.h keeps them as unk_* arrays; the accessors name the      */
/* offsets these functions use -- world.c pattern).                   */
/* ------------------------------------------------------------------ */

static inline int16_t dk_combat_rec_vel_x(const dk_char_record_t *rec)
{
    return dk_combat_rd_i16(&rec->unk_1c[0]); /* +0x1C: velocity x */
}

static inline void dk_combat_set_rec_vel_x(dk_char_record_t *rec,
                                           int16_t v)
{
    dk_combat_wr_i16(&rec->unk_1c[0], v);
}

static inline int16_t dk_combat_rec_vel_y(const dk_char_record_t *rec)
{
    return dk_combat_rd_i16(&rec->unk_1c[2]); /* +0x1E: velocity y */
}

static inline void dk_combat_set_rec_vel_y(dk_char_record_t *rec,
                                           int16_t v)
{
    dk_combat_wr_i16(&rec->unk_1c[2], v);
}

static inline int16_t dk_combat_rec_i16_20(const dk_char_record_t *rec)
{
    return dk_combat_rd_i16(&rec->unk_1c[4]); /* +0x20: i16 timer */
}

static inline void dk_combat_set_rec_i16_20(dk_char_record_t *rec,
                                            int16_t v)
{
    dk_combat_wr_i16(&rec->unk_1c[4], v);
}

static inline uint8_t dk_combat_rec_state_22(const dk_char_record_t *rec)
{
    return rec->unk_1c[6]; /* +0x22: state byte */
}

static inline void dk_combat_set_rec_state_22(dk_char_record_t *rec,
                                              uint8_t v)
{
    rec->unk_1c[6] = v;
}

static inline uint8_t dk_combat_rec_prio_23(const dk_char_record_t *rec)
{
    return rec->unk_1c[7]; /* +0x23: priority */
}

static inline uint8_t dk_combat_rec_half_w(const dk_char_record_t *rec)
{
    return rec->unk_32[2]; /* +0x34: sprite half-width */
}

static inline uint8_t dk_combat_rec_half_h(const dk_char_record_t *rec)
{
    return rec->unk_32[3]; /* +0x35: sprite half-height */
}

static inline uint8_t dk_combat_rec_dir_3c(const dk_char_record_t *rec)
{
    return rec->unk_3c[0]; /* +0x3C: direction */
}

static inline void dk_combat_set_rec_dir_3c(dk_char_record_t *rec,
                                            uint8_t v)
{
    rec->unk_3c[0] = v;
}

static inline uint8_t dk_combat_rec_dir_3d(const dk_char_record_t *rec)
{
    return rec->unk_3c[1]; /* +0x3D: previous direction */
}

static inline void dk_combat_set_rec_dir_3d(dk_char_record_t *rec,
                                            uint8_t v)
{
    rec->unk_3c[1] = v;
}

static inline uint8_t dk_combat_rec_frame_3e(const dk_char_record_t *rec)
{
    return rec->unk_3e; /* +0x3E: animation frame */
}

static inline void dk_combat_set_rec_frame_3e(dk_char_record_t *rec,
                                              uint8_t v)
{
    rec->unk_3e = v;
}

static inline uint8_t dk_combat_rec_3f(const dk_char_record_t *rec)
{
    return rec->unk_3f[0]; /* +0x3F */
}

static inline void dk_combat_set_rec_3f(dk_char_record_t *rec, uint8_t v)
{
    rec->unk_3f[0] = v;
}

static inline uint8_t dk_combat_rec_40(const dk_char_record_t *rec)
{
    return rec->unk_3f[1]; /* +0x40: state byte (==10 tested) */
}

static inline void dk_combat_set_rec_40(dk_char_record_t *rec, uint8_t v)
{
    rec->unk_3f[1] = v;
}

static inline uint8_t dk_combat_rec_41(const dk_char_record_t *rec)
{
    return rec->unk_3f[2]; /* +0x41: selected magic slot */
}

static inline uint8_t dk_combat_rec_id_4e(const dk_char_record_t *rec)
{
    return rec->unk_4e; /* +0x4E: monster id / sprite id */
}

static inline uint8_t dk_combat_rec_flag_50(const dk_char_record_t *rec)
{
    return rec->unk_50; /* +0x50: monster active flag */
}

static inline void dk_combat_set_rec_flag_50(dk_char_record_t *rec,
                                             uint8_t v)
{
    rec->unk_50 = v;
}

static inline uint8_t dk_combat_rec_cnt_59(const dk_char_record_t *rec)
{
    return rec->unk_59[0]; /* +0x59: countdown */
}

static inline void dk_combat_set_rec_cnt_59(dk_char_record_t *rec,
                                            uint8_t v)
{
    rec->unk_59[0] = v;
}

static inline uint8_t dk_combat_rec_tgt_5f(const dk_char_record_t *rec)
{
    return rec->unk_5d[2]; /* +0x5F: target-record byte */
}

static inline void dk_combat_set_rec_tgt_5f(dk_char_record_t *rec,
                                            uint8_t v)
{
    rec->unk_5d[2] = v;
}

static inline uint16_t dk_combat_rec_flags_194(
    const dk_char_record_t *rec)
{
    return dk_combat_rd_u16(&rec->unk_194[0]); /* +0x194: flags word */
}

static inline void dk_combat_set_rec_flags_194(dk_char_record_t *rec,
                                               uint16_t v)
{
    dk_combat_wr_u16(&rec->unk_194[0], v);
}

static inline uint8_t dk_combat_rec_behaviour_196(
    const dk_char_record_t *rec)
{
    return rec->unk_194[2]; /* +0x196: behaviour / state code 0..16 */
}

static inline uint8_t dk_combat_rec_kind_197(const dk_char_record_t *rec)
{
    return rec->unk_194[3]; /* +0x197: monster kind / type */
}

static inline int8_t dk_combat_rec_step_198(const dk_char_record_t *rec)
{
    return (int8_t)rec->unk_194[4]; /* +0x198: signed step byte */
}

static inline void dk_combat_set_rec_step_198(dk_char_record_t *rec,
                                              int8_t v)
{
    rec->unk_194[4] = (uint8_t)v;
}

static inline uint8_t dk_combat_rec_cnt_199(const dk_char_record_t *rec)
{
    return rec->unk_194[5]; /* +0x199: countdown byte */
}

static inline void dk_combat_set_rec_cnt_199(dk_char_record_t *rec,
                                             uint8_t v)
{
    rec->unk_194[5] = v;
}

/* Kind-table entry for a monster kind (DS:0xD60, 28-byte entries).
 * The table runs past the named unk_0d60 field (0x29F bytes =
 * kinds 0..23) into the following DGROUP region -- kind 33 is
 * reached in tests -- so address it by flat DGROUP offset, with
 * the original's 16-bit offset wraparound, rather than indexing
 * the field.  For every byte-valued kind (0..255) the offset
 * stays below the stack-alias region, so the pointer is never
 * NULL on a reachable path.  A negative kind (corrupt state
 * only, Stage 29/30C) wraps into the stack-alias region and
 * yields NULL; dk_eng_create_monster refuses those. */
static inline const uint8_t *dk_combat_kind_entry(
    const dk_engine_state_t *st, int kind)
{
    return (const uint8_t *)dk_eng_dgroup_ptr_c(
        st, (uint16_t)(0x0D60u + (unsigned int)kind * 0x1Cu));
}

/* Slot-state entry (8 bytes at DS:0x6098 + idx*8).  The named array
 * slot_state_6099 starts one byte into the entries (byte 1 is the
 * state 0..3); byte 0 is the collision code.  The entry base is
 * reached through the DGROUP image so idx 0 works too. */
static inline uint8_t *dk_combat_slot_state(dk_engine_state_t *st,
                                            int idx)
{
    return (uint8_t *)dk_eng_dgroup_ptr(st, (uint16_t)(0x6098 + idx * 8));
}

static inline const uint8_t *dk_combat_slot_state_c(
    const dk_engine_state_t *st, int idx)
{
    return (const uint8_t *)dk_eng_dgroup_ptr_c(st,
                                                (uint16_t)(0x6098 + idx * 8));
}

/* Slot-state sub-fields (entry-relative offsets). */
static inline uint8_t dk_combat_slot_code(const uint8_t *entry)
{
    return entry[0]; /* collision code */
}

static inline uint8_t dk_combat_slot_state_b(const uint8_t *entry)
{
    return entry[1]; /* state 0..3 */
}

static inline uint16_t dk_combat_slot_counter(const uint8_t *entry)
{
    return dk_combat_rd_u16(&entry[2]); /* blocked counter */
}

static inline uint16_t dk_combat_slot_saved_x(const uint8_t *entry)
{
    return dk_combat_rd_u16(&entry[4]); /* saved target x */
}

static inline uint16_t dk_combat_slot_saved_y(const uint8_t *entry)
{
    return dk_combat_rd_u16(&entry[6]); /* saved target y */
}

/* ------------------------------------------------------------------ */
/* Combat functions (combat.c: 191b / 1564 / 1a4a / 1c82 / 1e21).      */
/* ------------------------------------------------------------------ */

/* 191b:0000 -- hit-test at a point: returns the 11a8 hit code. */
unsigned int dk_eng_FUN_191b_0000(dk_engine_state_t *st,
                                  dk_char_record_t *rec,
                                  uint16_t faction, int dir, int c);

/* 191b:0131 -- collision response, case A (rect computed from the
 * mover's divisor and the record's half-size). */
void dk_eng_FUN_191b_0131(dk_engine_state_t *st, dk_char_record_t *rec,
                          dk_eng_mover_t *mover, const int16_t *rect);

/* 191b:0209 -- nudge the mover target +-5 by the slot-state
 * direction byte. */
void dk_eng_FUN_191b_0209(dk_engine_state_t *st, dk_eng_mover_t *mover,
                          const uint8_t *state);

/* 191b:026a -- retarget the mover along a wall (rect edges). */
void dk_eng_FUN_191b_026a(dk_engine_state_t *st, dk_char_record_t *rec,
                          dk_eng_mover_t *mover, const int16_t *rect);

/* 191b:0322 -- slide the mover target by the collision code. */
void dk_eng_FUN_191b_0322(dk_engine_state_t *st, dk_eng_mover_t *mover,
                          const uint8_t *state, int code);

/* 191b:03e9 -- collision response, case B (rect computed from the
 * slot state's collision code).  See NOTES.md: the SI/DI values the
 * original leaves in registers are initialised from the mover's
 * current position here. */
void dk_eng_FUN_191b_03e9(dk_engine_state_t *st, dk_char_record_t *rec,
                          dk_eng_mover_t *mover, const int16_t *rect,
                          const uint8_t *state);

/* 191b:04b2 -- (re)initialise the mover's step state. */
void dk_eng_FUN_191b_04b2(dk_engine_state_t *st, dk_eng_mover_t *mover);

/* 191b:0572 -- one step along the x-dominant axis; returns 2 or 4. */
int dk_eng_FUN_191b_0572(dk_engine_state_t *st, dk_eng_mover_t *mover,
                         int *x_out, int *y_out);

/* 191b:05dd -- one step along the y-dominant axis; returns 1 or 3. */
int dk_eng_FUN_191b_05dd(dk_engine_state_t *st, dk_eng_mover_t *mover,
                         int *x_out, int *y_out);

/* 191b:064a -- clear one record's slot state. */
void dk_eng_FUN_191b_064a(dk_engine_state_t *st, dk_char_record_t *rec,
                          int idx);

/* 191b:066d -- clear every party record's slot state. */
void dk_eng_FUN_191b_066d(dk_engine_state_t *st);

/* 191b:06b2 -- move one step with collision handling; returns the
 * direction 1..4, or 0 when blocked outright. */
uint16_t dk_eng_FUN_191b_06b2(dk_engine_state_t *st,
                              dk_eng_mover_t *mover, int idx,
                              dk_char_record_t *rec);

/* 191b:097d -- move one step, small-rect hit test; returns nonzero
 * when the step was taken. */
int dk_eng_FUN_191b_097d(dk_engine_state_t *st, dk_eng_mover_t *mover,
                         unsigned int flags, uint16_t faction);

/* 191b:0a22 -- movement dispatcher for a slot: returns the
 * direction 0..4. */
int dk_eng_FUN_191b_0a22(dk_engine_state_t *st, dk_eng_mover_t *mover,
                         unsigned int flags, uint16_t faction);

/* 191b:0b67 -- place a record at (x, y) (clamped) and re-init its
 * mover. */
void dk_eng_FUN_191b_0b67(dk_engine_state_t *st, dk_char_record_t *rec,
                          int idx, int x, int y);

/* 191b:0c35 -- axis-aligned bounding-box collision test; returns the
 * 1-based index of the least-penetrating edge (0 when no edge of A
 * lies inside B -- see NOTES.md). */
int dk_eng_rect_collide(dk_engine_state_t *st, const int16_t *rect_a,
                        const int16_t *rect_b);

/* 191b:0dda -- party hit-scan against a rect; returns idx|0x1000. */
unsigned int dk_eng_FUN_191b_0dda(dk_engine_state_t *st, int16_t *rect,
                                  int skip_idx, uint16_t faction,
                                  int flag);

/* 191b:0ef9 -- monster hit-scan against a rect; returns idx|0x2000. */
unsigned int dk_eng_FUN_191b_0ef9(dk_engine_state_t *st, int16_t *rect,
                                  int skip_idx, uint16_t faction,
                                  int flag);

/* 191b:1056 -- NPC-record hit-scan against a rect; returns 0x4000
 * on a hit, 0 otherwise. */
uint16_t dk_eng_FUN_191b_1056(dk_engine_state_t *st, int16_t *rect,
                              int param_3, int param_4);

/* 191b:11a8 -- the master hit test: bounds checks, then the party,
 * monster and NPC scans.  `flags` carries the record index in its
 * low byte and the skip-bounds-check bit 0x4000. */
int dk_eng_FUN_191b_11a8(dk_engine_state_t *st, int x0, int y0, int x1,
                         int y1, unsigned int flags, uint16_t faction);

/* 1564:02be -- party tick (called every frame by the dispatcher). */
void dk_eng_party_tick(dk_engine_state_t *st);

/* 1564:12ad -- set a record's faction and redeploy it at a
 * direction-table position. */
void dk_eng_FUN_1564_12ad(dk_engine_state_t *st, dk_char_record_t *rec,
                          int dir, int faction, int idx);

/* 1564:1a02 -- place party member `idx` at (x, y). */
void dk_eng_FUN_1564_1a02(dk_engine_state_t *st, int idx, uint16_t x,
                          uint16_t y);

/* 1a4a:0646 -- apply `amount` damage to a record (death handling). */
void dk_eng_damage(dk_engine_state_t *st, dk_char_record_t *rec,
                   int amount);

/* 1c82:000a -- weapon sound id for a record's held weapon. */
unsigned int dk_eng_FUN_1c82_000a(dk_engine_state_t *st,
                                  dk_char_record_t *rec, int flag);

/* 1c82:00d5 -- loot a dead monster into the attacker's inventory
 * (gold + armour + weapon + magic item). */
void dk_eng_loot_monster(dk_engine_state_t *st, dk_char_record_t *attacker,
                         dk_char_record_t *monster);

/* 1c82:05d0 -- apply a hit: message, sparks, XP award / death. */
void dk_eng_apply_damage(dk_engine_state_t *st, int damage,
                         dk_char_record_t *attacker,
                         dk_char_record_t *target);

/* 1c82:0873 -- armour absorption: returns the damage remaining
 * after the target's armour. */
int dk_eng_FUN_1c82_0873(dk_engine_state_t *st, int amount,
                         dk_char_record_t *attacker,
                         dk_char_record_t *target);

/* 1c82:0985 -- melee attack: hit roll, damage, apply. */
void dk_eng_attack(dk_engine_state_t *st, dk_char_record_t *attacker,
                   dk_char_record_t *target);

/* 1c82:0985 -- canonical FUN name for dk_eng_attack (world.c calls
 * it by this name; the two are the same function). */
void dk_eng_FUN_1c82_0985(dk_engine_state_t *st, dk_char_record_t *a,
                          dk_char_record_t *b);

/* 1c82:0b9b -- melee attack variant (no guard, no monster special
 * case; preserves the original's out-of-bounds weapon read -- see
 * NOTES.md). */
void dk_eng_FUN_1c82_0b9b(dk_engine_state_t *st, dk_char_record_t *attacker,
                          dk_char_record_t *target);

/* 1c82:0d14 -- spell-damage attack through an effect slot. */
void dk_eng_FUN_1c82_0d14(dk_engine_state_t *st, dk_char_record_t *attacker,
                          dk_char_record_t *target,
                          dk_spell_effect_t *effect_slot);

/* 1c82:162b -- poison a target on a hit (kind-gated). */
void dk_eng_FUN_1c82_162b(dk_engine_state_t *st, dk_char_record_t *a,
                          dk_char_record_t *b);

/* 1c82:16f2 -- attack loop over one record array (both directions). */
void dk_eng_FUN_1c82_16f2(dk_engine_state_t *st, dk_char_record_t *recs_a,
                          dk_char_record_t *recs_b, int count,
                          int base_idx);

/* 1c82:189e -- combat tick: party attacks, then monsters attack. */
void dk_eng_combat_tick(dk_engine_state_t *st);

/* 1e21:0bd7 -- knock every party member back by random(n)+8. */
void dk_eng_FUN_1e21_0bd7(dk_engine_state_t *st, int n);

/* ------------------------------------------------------------------ */
/* Monster functions (combat_monsters.c: 1f9d / 22db).                 */
/* ------------------------------------------------------------------ */

/* 1f9d:002e -- hurt the last party member found in the danger zone. */
void dk_eng_FUN_1f9d_002e(dk_engine_state_t *st);

/* 1f9d:00be -- advance a monster's animation / script clock. */
void dk_eng_FUN_1f9d_00be(dk_engine_state_t *st, dk_char_record_t *rec);

/* 1f9d:0269 -- knock a monster back (velocity + state 3). */
void dk_eng_FUN_1f9d_0269(dk_engine_state_t *st, dk_char_record_t *rec);

/* 1f9d:0345 -- set up a monster's projectile (travel target). */
void dk_eng_FUN_1f9d_0345(dk_engine_state_t *st, dk_char_record_t *rec,
                          int p2, int p3);

/* 1f9d:059f -- magic-using monster AI: pick a spell target. */
void dk_eng_FUN_1f9d_059f(dk_engine_state_t *st, dk_char_record_t *rec);

/* 1f9d:0658 -- scale a monster's size/speed by a random factor. */
void dk_eng_FUN_1f9d_0658(dk_engine_state_t *st, dk_char_record_t *rec,
                          uint8_t *ptr, int x, int y);

/* 1f9d:06f1 -- remove a monster from play (despawn + cleanup). */
void dk_eng_FUN_1f9d_06f1(dk_engine_state_t *st, dk_char_record_t *rec);

/* 1f9d:0ba3 -- find a free deployment spot for a record; returns
 * (new_y_high_byte << 8) | success_flag -- callers test the low
 * byte only. */
uint16_t dk_eng_FUN_1f9d_0ba3(dk_engine_state_t *st, dk_char_record_t *rec,
                             int param_2);

/* 1f9d:0de5 -- monster state restore (kind-table case dispatch). */
void dk_eng_FUN_1f9d_0de5(dk_engine_state_t *st, dk_char_record_t *rec,
                          const uint8_t *other);

/* 1f9d:0fb6 -- apply a monster's velocity, despawn out of bounds. */
void dk_eng_FUN_1f9d_0fb6(dk_engine_state_t *st, dk_char_record_t *rec);

/* 1f9d:103a -- remove monster slot `idx`. */
void dk_eng_remove_monster(dk_engine_state_t *st, int idx);

/* 1f9d:1056 -- set/clear a monster's effect bit (high word 0x80). */
void dk_eng_set_monster_effect(dk_engine_state_t *st, int idx, int flag);

/* 1f9d:10e1 -- despawn all monsters (or the travel-monster path). */
void dk_eng_FUN_1f9d_10e1(dk_engine_state_t *st);

/* 1f9d:117b -- find a free monster slot (or evict a lower-priority
 * one); returns the slot index or -1. */
int dk_eng_FUN_1f9d_117b(dk_engine_state_t *st, int priority);

/* 1f9d:129c -- assign a monster its song slot / graphics chunk. */
void dk_eng_FUN_1f9d_129c(dk_engine_state_t *st, dk_char_record_t *rec);

/* 1f9d:13c0 -- create a monster record of `kind` in `slot`.
 * Returns 1 on success, 0 when no deployment spot was found. */
uint16_t dk_eng_create_monster(dk_engine_state_t *st, int kind, int level,
                               int priority, int slot, int arg5, int arg6,
                               int flag);

/* 1f9d:1853 -- spawn a monster (slot search + create); returns the
 * slot index or -1. */
int dk_eng_spawn_monster(dk_engine_state_t *st, int a, int b, int c, int d,
                         int e, int f);

/* 1f9d:197e -- evict a same-faction monster below `priority`;
 * returns 1 when one was evicted. */
unsigned int dk_eng_FUN_1f9d_197e(dk_engine_state_t *st, uint16_t faction,
                                  int priority);

/* 1f9d:1a03 -- zone-change faction pass over the monsters. */
void dk_eng_FUN_1f9d_1a03(dk_engine_state_t *st);

/* 1f9d:1af9 -- pick a door index for a monster to head for. */
int dk_eng_FUN_1f9d_1af9(dk_engine_state_t *st, dk_char_record_t *rec);

/* 1f9d:1b7d -- send a monster to a spawn rect; returns 1 on success. */
uint16_t dk_eng_FUN_1f9d_1b7d(dk_engine_state_t *st, dk_char_record_t *rec);

/* 1f9d:1cd2 -- redeploy a monster at a free spot nearby. */
void dk_eng_FUN_1f9d_1cd2(dk_engine_state_t *st, dk_char_record_t *rec);

/* 1f9d:1d5f -- monster movement AI (chase / door / wander). */
void dk_eng_FUN_1f9d_1d5f(dk_engine_state_t *st, dk_char_record_t *rec);

/* 1f9d:201a -- monster animation frame randomiser. */
void dk_eng_FUN_1f9d_201a(dk_engine_state_t *st, dk_char_record_t *rec);

/* 1f9d:20a6 -- monster frame-list advance. */
void dk_eng_FUN_1f9d_20a6(dk_engine_state_t *st, dk_char_record_t *rec);

/* 1f9d:2280 -- monster tick A (frame dispatcher). */
void dk_eng_monster_tick_a(dk_engine_state_t *st);

/* 1f9d:238e -- pick a party member for a monster to chase. */
uint16_t dk_eng_FUN_1f9d_238e(dk_engine_state_t *st, dk_char_record_t *rec);

/* 1f9d:24ca -- find the door whose "other" value equals `x`. */
int dk_eng_FUN_1f9d_24ca(dk_engine_state_t *st, uint16_t faction, int x);

/* 1f9d:2525 -- place a monster at a zone's edge. */
void dk_eng_FUN_1f9d_2525(dk_engine_state_t *st, dk_char_record_t *rec,
                          int zone, int slot);

/* 1f9d:25f2 -- set a record's faction and redeploy it. */
void dk_eng_set_faction(dk_engine_state_t *st, dk_char_record_t *rec,
                        int faction);

/* 1f9d:263a -- monster behaviour dispatch (by 0420 value). */
void dk_eng_FUN_1f9d_263a(dk_engine_state_t *st, dk_char_record_t *rec);

/* 1f9d:26c2 -- magic-using monster: cast at a party member. */
void dk_eng_FUN_1f9d_26c2(dk_engine_state_t *st, dk_char_record_t *rec);

/* 1f9d:273a -- monster decision tick. */
void dk_eng_FUN_1f9d_273a(dk_engine_state_t *st, dk_char_record_t *rec,
                          unsigned int param_2);

/* 1f9d:2880 -- monster AI entry (movement vs decision). */
void dk_eng_FUN_1f9d_2880(dk_engine_state_t *st, dk_char_record_t *rec,
                          unsigned int param_2);

/* 1f9d:28cc -- restore a monster's HP byte (+0x51 <- +0x50). */
void dk_eng_FUN_1f9d_28cc(dk_engine_state_t *st, dk_char_record_t *rec);

/* 1f9d:28e1 -- restore a monster's HP byte and clear its flags. */
void dk_eng_FUN_1f9d_28e1(dk_engine_state_t *st, dk_char_record_t *rec);

/* 1f9d:2903 -- monster door/wander state machine. */
void dk_eng_FUN_1f9d_2903(dk_engine_state_t *st, dk_char_record_t *rec);

/* 1f9d:2a82 -- party-member summary for a monster (count + flags). */
unsigned int dk_eng_FUN_1f9d_2a82(dk_engine_state_t *st,
                                 dk_char_record_t *rec);

/* 1f9d:2b03 -- monster projectile trigger. */
void dk_eng_FUN_1f9d_2b03(dk_engine_state_t *st, dk_char_record_t *rec);

/* 1f9d:2b6c -- monster per-frame state machine. */
void dk_eng_FUN_1f9d_2b6c(dk_engine_state_t *st, dk_char_record_t *rec);

/* 1f9d:2c0e -- monster tick B (state + AI dispatcher). */
void dk_eng_monster_tick_b(dk_engine_state_t *st);

/* 1f9d:3114 -- monster bounds query: fills four out values. */
void dk_eng_FUN_1f9d_3114(dk_engine_state_t *st, int idx, int *out1,
                          int *out2, int *out3, int *out4);

/* 1f9d:3241 -- can this monster reach `other`? (returns 0/1). */
uint16_t dk_eng_FUN_1f9d_3241(dk_engine_state_t *st, dk_char_record_t *rec,
                             dk_char_record_t *other);

/* 1f9d:32ba -- is this monster in range of the party? (0/1). */
uint16_t dk_eng_FUN_1f9d_32ba(dk_engine_state_t *st, dk_char_record_t *rec);

/* 1f9d:331d -- is `other` visible to this monster? (0/1). */
uint16_t dk_eng_FUN_1f9d_331d(dk_engine_state_t *st, dk_char_record_t *rec,
                             dk_char_record_t *other);

/* 22db:069d -- travel-monster effect dispatch (by unk_58bc). */
void dk_eng_FUN_22db_069d(dk_engine_state_t *st, dk_char_record_t *rec);

/* 22db:0771 -- reset the current travel monster's sprite. */
void dk_eng_FUN_22db_0771(dk_engine_state_t *st);

/* 22db:07eb -- set up the travel monster (zone load + tables). */
void dk_eng_FUN_22db_07eb(dk_engine_state_t *st, dk_char_record_t *rec,
                          int param_2, int param_3);

/* 22db:0c18 -- pick a party member for the travel monster to
 * target; returns the index or -1. */
int dk_eng_FUN_22db_0c18(dk_engine_state_t *st, dk_char_record_t *rec);

/* 22db:0d11 -- travel-monster state tick. */
void dk_eng_FUN_22db_0d11(dk_engine_state_t *st);

/* 22db:0d6e -- end the travel-monster sequence. */
void dk_eng_FUN_22db_0d6e(dk_engine_state_t *st);

/* 22db:098c -- travel-monster frame step (behaviour 6-8 tick A). */
void dk_eng_FUN_22db_098c(dk_engine_state_t *st);

/* 22db:113f -- travel-monster state/movement tick (tick B). */
void dk_eng_FUN_22db_113f(dk_engine_state_t *st);

/* 22db:146d -- travel-monster draw (bounds query 3114). */
void dk_eng_FUN_22db_146d(dk_engine_state_t *st);

/* ------------------------------------------------------------------ */
/* Cross-subsystem externs (declared here; defined elsewhere).       */
/*                                                                     */
/* NOTE (corrected 2026-11-28): engine_state.h pulls in only the     */
/* include-dir headers (drakkhen/world.h, ...), which declare NO     */
/* functions -- so the functions below are NOT already visible, and   */
/* combat.h declares the ones combat needs, using each owning        */
/* subsystem's established form (world/world.h, renderer.h,          */
/* helpers.h).  combat.c does NOT include the sibling headers:      */
/* several of them declare the same symbol with a different          */
/* signature (e.g. world.h's void 191b:0dda vs this file's unsigned  */
/* int form; spells.h's uint16_t* 1564:00b8 outs vs world.h's int*),  */
/* so including them would create conflicting declarations.  See    */
/* DEPENDENCIES in NOTES.md for the full list.                        */
/* ------------------------------------------------------------------ */

/* World (1564 / 1a4a:07e4 / 1055:040b) -- forms as in
 * port/src/engine/world/world.h. */
void dk_eng_FUN_1564_000c(dk_engine_state_t *st); /* 1564:000c */
void dk_eng_FUN_1564_00b8(dk_engine_state_t *st, int faction, int idx,
                          int *out1, int *out2); /* 1564:00b8 */
void dk_eng_FUN_1564_14f2(dk_engine_state_t *st, int faction,
                          int value); /* 1564:14f2 */
uint16_t dk_eng_FUN_1564_16c7(dk_engine_state_t *st,
                              dk_char_record_t *rec, int slot,
                              int target); /* 1564:16c7 */
int dk_eng_FUN_1564_17dc(dk_engine_state_t *st, dk_char_record_t *rec,
                         int idx); /* 1564:17dc */
void dk_eng_FUN_1564_19c1(dk_engine_state_t *st, int idx,
                          unsigned int *out1,
                          unsigned int *out2); /* 1564:19c1 */
unsigned int dk_eng_FUN_1a4a_07e4(dk_engine_state_t *st,
                                  int faction); /* 1a4a:07e4 */
uint8_t *dk_eng_FUN_1055_040b(dk_engine_state_t *st, int zone,
                              const uint8_t *data, size_t data_len,
                              uint8_t *out, size_t out_len); /* 1055:040b */

/* Helpers (1f9d:0443 / 2c5b:0000 / 1a4a:07fb fee_scale) -- forms as
 * in port/src/engine/helpers/helpers.h.  (1f9d:000b is NOT declared
 * here: no combat function is known to call it -- see NOTES.md.) */
void dk_eng_FUN_1f9d_0443(dk_engine_state_t *st, dk_char_record_t *rec,
                          int *out_extra, int *out_dx,
                          int *out_dy); /* 1f9d:0443 */
int dk_eng_FUN_2c5b_0000(const int16_t *r1,
                         const int16_t *r2); /* 2c5b:0000 */
uint16_t dk_eng_fee_scale(dk_engine_state_t *st, dk_char_record_t *rec,
                          uint16_t value,
                          uint16_t mask); /* 1a4a:07fb fee_scale */

/* Renderer (1e21) -- forms as in
 * port/src/engine/renderer/renderer.h. */
void dk_eng_FUN_1e21_0256(dk_engine_state_t *st, int x1, int y1, int x2,
                          int y2, int color, int flag,
                          int splits); /* 1e21:0256 */
void dk_eng_FUN_1e21_0a4c(dk_engine_state_t *st, int x1, int y1, int x2,
                          int y2); /* 1e21:0a4c */
void dk_eng_FUN_1e21_04e9(dk_engine_state_t *st, dk_char_record_t *rec,
                          int flag); /* 1e21:04e9 */
void dk_eng_FUN_1e21_0605(dk_engine_state_t *st,
                          dk_char_record_t *rec); /* 1e21:0605 */

/* Helpers (1a4a / 1f9d / 1c82 / 2d8c). */
int dk_eng_FUN_1a4a_044c(dk_engine_state_t *st, int v); /* 1a4a:044c abs */
int dk_eng_FUN_1a4a_04d3(dk_engine_state_t *st,
                        dk_char_record_t *rec); /* 1a4a:04d3 stat */
int dk_eng_FUN_1a4a_0505(dk_engine_state_t *st,
                         dk_char_record_t *rec); /* 1a4a:0505 stat */
int dk_eng_FUN_1a4a_051e(dk_engine_state_t *st,
                         dk_char_record_t *rec); /* 1a4a:051e stat */
int dk_eng_FUN_1a4a_0537(dk_engine_state_t *st, dk_char_record_t *rec,
                         unsigned int filter, int limit); /* 1a4a:0537 */
char *dk_eng_FUN_1a4a_0730(dk_engine_state_t *st, int lo,
                          int hi); /* 1a4a:0730 ltoa */
void dk_eng_FUN_1a4a_03c7(dk_engine_state_t *st, dk_char_record_t *rec,
                         const char *msg, int code); /* 1a4a:03c7 */
/* 03c7 with a bare name string instead of a record (the loot/damage
 * decimal-buffer callers; Stage 2w -- no record type pun). */
void dk_eng_FUN_1a4a_03c7_name(dk_engine_state_t *st, const char *name,
                               const char *msg, int code);
void dk_eng_dialogue_line_builder(dk_engine_state_t *st, const char *msg,
                                  unsigned int code); /* 1a4a:033d */
int dk_eng_FUN_1f9d_0420(dk_engine_state_t *st,
                         dk_char_record_t *rec); /* 1f9d:0420 */
void dk_eng_FUN_1f9d_053a(dk_engine_state_t *st,
                          dk_char_record_t *rec); /* 1f9d:053a */
void dk_eng_FUN_1f9d_1201(dk_engine_state_t *st); /* 1f9d:1201 */
int dk_eng_FUN_1f9d_122b(dk_engine_state_t *st,
                        int param); /* 1f9d:122b */
int dk_eng_FUN_1f9d_192e(dk_engine_state_t *st,
                        int flag); /* 1f9d:192e */
void dk_eng_FUN_1f9d_1f99(dk_engine_state_t *st, dk_char_record_t *rec,
                          dk_char_record_t *target); /* 1f9d:1f99 */
void dk_eng_FUN_1f9d_25c5(dk_engine_state_t *st,
                          dk_char_record_t *rec); /* 1f9d:25c5 */
int dk_eng_FUN_1f9d_3363(dk_engine_state_t *st,
                         dk_char_record_t *rec); /* 1f9d:3363 */
int dk_eng_FUN_1f9d_3385(dk_engine_state_t *st,
                         dk_char_record_t *rec); /* 1f9d:3385 */
int dk_eng_FUN_1f9d_33a7(dk_engine_state_t *st,
                         dk_char_record_t *rec); /* 1f9d:33a7 */
void dk_eng_FUN_1f9d_0e92(dk_engine_state_t *st,
                          dk_char_record_t *rec); /* 1f9d:0e92 */
void dk_eng_FUN_1f9d_0d4e(dk_engine_state_t *st,
                          dk_char_record_t *rec); /* 1f9d:0d4e */
void dk_eng_FUN_1f9d_0ca5(dk_engine_state_t *st,
                          dk_char_record_t *rec); /* 1f9d:0ca5 */
int dk_eng_FUN_1c82_0506(dk_engine_state_t *st, const uint8_t *weights,
                         dk_char_record_t *rec); /* 1c82:0506 */
int dk_eng_FUN_2d8c_0004(dk_engine_state_t *st, int idx,
                         dk_farptr_t table); /* 2d8c:0004 (helpers form) */

/* Scripts (2435 / 1f9d:07c9 / 1c82:036a / 1a4a:060e). */
int dk_eng_give_item(dk_engine_state_t *st, dk_char_record_t *rec,
                     const dk_item_t *item, int qty); /* 2435:0815 */
int dk_eng_build_magic_item(dk_engine_state_t *st, dk_char_record_t *rec,
                            int type, int arg,
                            int spell); /* 2435:076d */
void dk_eng_script_clear_slot(dk_engine_state_t *st,
                              int slot_value); /* 2435:0210 */
void dk_eng_building_dispatch(dk_engine_state_t *st,
                              dk_char_record_t *rec); /* 1f9d:07c9 */
void dk_qol_award_combat_xp(dk_engine_state_t *st,
                            dk_char_record_t *attacker, uint32_t xp);
void dk_qol_award_scripted_xp(dk_engine_state_t *st, uint32_t xp);
uint32_t dk_qol_next_level_threshold(dk_engine_state_t *st,
                                     dk_char_record_t *rec);
void dk_eng_level_up(dk_engine_state_t *st,
                     dk_char_record_t *rec); /* 1c82:036a */
void dk_eng_heal(dk_engine_state_t *st, dk_char_record_t *rec,
                 int amount); /* 1a4a:060e */

/* Spells (170e / 28a0). */
void dk_eng_FUN_170e_06d6(dk_engine_state_t *st,
                          dk_char_record_t *rec); /* 170e:06d6 */
void dk_eng_FUN_170e_0710(dk_engine_state_t *st, dk_char_record_t *recs,
                          int target, int count); /* 170e:0710 */
void dk_eng_FUN_170e_1b21(dk_engine_state_t *st, dk_char_record_t *rec,
                          int spell_idx, int x, int y); /* 170e:1b21 */
void dk_eng_effect_slot_build_2(dk_engine_state_t *st,
                                dk_char_record_t *rec,
                                int spell_idx); /* 28a0:0096 */

/* Screens (11dc / 1f9d:0ea9 / 2f04). */
void dk_eng_FUN_11dc_0bd5(dk_engine_state_t *st, int idx); /* 11dc:0bd5 */
unsigned int dk_eng_FUN_1f9d_0ea9(dk_engine_state_t *st,
                                 dk_char_record_t *rec); /* 1f9d:0ea9 */
void dk_eng_FUN_2f04_000c(char *dst, const char *src); /* 2f04:000c */

/* Sound (28f9). */
void dk_eng_sound_event(dk_engine_state_t *st, int id); /* 28f9:0178 */
void dk_sound_trigger_record(dk_engine_state_t *st,
                             uint8_t *record); /* 1f9d:0d9a */
void dk_sound_stub_0254(void); /* 28f9:0254 (1-byte retf stub) */
void dk_sound_stub_0255(void); /* 28f9:0255 (1-byte retf stub) */
/* 28f9:0009 in its ORIGINAL shape (kind + DGROUP far pointer).
 * sound_game.h provides dk_sound_load_mons_chunk with a different
 * shape; the coordinator must provide this adapter.  See NOTES.md. */
void dk_eng_FUN_28f9_0009(dk_engine_state_t *st, int kind, uint16_t out_off,
                          uint16_t out_seg);

/* Renderer (2d2d / 2d39 / 1f9d:020e / 2d60 / 2f03 / 2fe9).  The 2d2d /
 * 2d39 functions take no state pointer (renderer.h). */
void dk_eng_FUN_2d2d_00c2(int color); /* 2d2d:00c2 */
void dk_eng_FUN_2d2d_000d(int x, int y); /* 2d2d:000d */
int dk_eng_FUN_2d39_000e(int x, int y); /* 2d39:000e */
void dk_eng_FUN_1f9d_020e(dk_engine_state_t *st,
                          dk_char_record_t *rec); /* 1f9d:020e */
void dk_eng_FUN_1f9d_2d60(dk_engine_state_t *st, dk_char_record_t *rec,
                          int *out1, int *out2, int *out3,
                          int *out4); /* 1f9d:2d60 (4 outs -- see
                                          NOTES.md; renderer.h says 3) */
void dk_eng_FUN_1f9d_2f03(dk_engine_state_t *st,
                          dk_char_record_t *rec); /* 1f9d:2f03 */
void dk_eng_FUN_1f9d_2fe9(dk_engine_state_t *st,
                          dk_char_record_t *rec); /* 1f9d:2fe9 */

/* 22db entry points owned by world/renderer (098c/113f/146d are
 * combat's own, declared with the monster functions above). */
void dk_eng_FUN_22db_016e(dk_engine_state_t *st, uint16_t *out_x,
                          uint16_t *out_y); /* 22db:016e */
void dk_eng_FUN_22db_0185(dk_engine_state_t *st, int x,
                          int y); /* 22db:0185 */
void dk_eng_FUN_22db_019c(dk_engine_state_t *st, uint16_t *out_x,
                          uint16_t *out_y); /* 22db:019c */
void dk_eng_FUN_22db_01b3(dk_engine_state_t *st, int x,
                          int y); /* 22db:01b3 */
void dk_eng_FUN_22db_01ca(dk_engine_state_t *st); /* 22db:01ca */
void dk_eng_FUN_22db_0283(dk_engine_state_t *st); /* 22db:0283 */
void dk_eng_FUN_22db_0ae4(dk_engine_state_t *st,
                          int limit); /* 22db:0ae4 */
void dk_eng_FUN_22db_0d8a(dk_engine_state_t *st); /* 22db:0d8a */
void dk_eng_FUN_22db_0086(dk_engine_state_t *st); /* 22db:0086 */
void dk_eng_FUN_22db_035b(dk_engine_state_t *st); /* 22db:035b */
void dk_eng_FUN_22db_142f(dk_engine_state_t *st,
                          int flag); /* 22db:142f */
void dk_eng_FUN_2ca0_0190(int mode, int x, int y, dk_farptr_t dst,
                          dk_farptr_t src); /* 2ca0:0190 blitter */
void dk_eng_FUN_2cf6_0238(int x1, int y, int x2,
                          int color); /* 2cf6:0238 hline */
uint8_t *dk_eng_resolve_farptr(dk_engine_state_t *st,
                               dk_farptr_t fp);
const uint8_t *dk_eng_resolve_farptr_c(const dk_engine_state_t *st,
                                       dk_farptr_t fp);
size_t dk_eng_renderer_blob_remaining(dk_farptr_t fp);
void dk_eng_FUN_22db_053c(dk_engine_state_t *st,
                          dk_char_record_t *rec); /* 22db:053c */
void dk_eng_FUN_22db_05d7(dk_engine_state_t *st,
                          dk_char_record_t *rec); /* 22db:05d7 */
void dk_eng_FUN_22db_033f(dk_engine_state_t *st); /* 22db:033f */

#endif /* DRAKKHEN_ENGINE_COMBAT_H */
