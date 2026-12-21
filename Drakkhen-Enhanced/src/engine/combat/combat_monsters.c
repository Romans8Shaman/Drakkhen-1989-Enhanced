/* Drakkhen engine: combat subsystem, monster half (1f9d + 22db).
 *
 * This file holds the monster-side combat functions: the monster
 * ticks (2280/2c0e), monster AI (273a/2880/2b6c and helpers), monster
 * creation/spawning (13c0/1853), monster removal (06f1/103a), the
 * door/wander state machine (2903), the bounds query (3114) and the
 * travel-monster routines (22db:069d/0771/07eb/0c18/0d11/0d6e).
 * The movement/hit-test/damage/loot half lives in combat.c.
 *
 * Every function carries its original segment:offset in a comment.
 * Renames use the dk_eng_ prefix and the established names from the
 * inventory/recovered files.  DGROUP access is only through
 * dk_engine_state_t fields (passed as `st`); the sanctioned
 * exception is dk_eng_dgroup_ptr() for regions with no named field
 * (the 0x5878/0x5898 u16 tables, the 0x1868 table, the 0x599E far
 * pointer array, the 0x5872/0x5874 words).
 *
 * The monster ticks (2280/2525/2c0e/3114) are ported from
 * decompiled/recovered_functions.c (HIGH confidence, re-verified
 * from the image in).  1f9d:0de5, 1f9d:059f and 22db:069d
 * are re-recovered from the objdump disassembly of
 * unpacked/DRAKM.01.bin (Ghidra's renderings are contamination --
 * see NOTES.md).
 */

#include "combat.h"

#include <stddef.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Local helpers                                                      */
/* ------------------------------------------------------------------ */

/* Read the behaviour frame-list far pointer for behaviour `beh`
 * from the DS:0x1810 table, then read the far-pointer entry at
 * `index` from the list it points at.  All 0x1810 entries have
 * segment 0x1FD4 (DGROUP), so the list resolves in practice; a
 * NULL resolution returns a zero far pointer (defensive only). */
static dk_farptr_t combat_frame_list_entry(dk_engine_state_t *st, int beh,
                                           int index)
{
    dk_farptr_t list_fp;
    const uint8_t *list;
    dk_farptr_t entry = { 0, 0 };

    {
        const uint8_t *tab =
            dk_eng_dgroup_ptr_c(st, (uint16_t)(0x1810 + beh * 4));

        if (tab == NULL)
            return entry;
        memcpy(&list_fp, tab, sizeof(list_fp));
    }
    list = dk_eng_farptr_c(st, list_fp);
    if (list == NULL)
        return entry;
    /* index is a sum of two record bytes; a corrupt pair would
     * read past the DGROUP-resident list (and past the state
     * allocation when the list sits near the DGROUP end). */
    if (index < 0 ||
        (size_t)index * 4 + 4 >
            (size_t)(DK_ENGINE_STACK_ALIAS - list_fp.offset))
        return entry;
    memcpy(&entry, list + index * 4, sizeof(entry));
    return entry;
}

/* The 0658 byte scaling: the original multiplies in 16 bits (the
 * product's high word is discarded by cwtd) and divides signed by
 * 180; reproduce with int16_t arithmetic, then take the low byte. */
static uint8_t combat_scale_byte(uint8_t v, int factor)
{
    int16_t prod =
        (int16_t)(uint16_t)((unsigned int)v * (unsigned int)factor);

    return (uint8_t)(prod / 180);
}

/* Build the DGROUP far pointer for a character record (the spells.c
 * 170e:0006 pattern: offset from party_records, segment 0x1FD4). */
/* A record's DGROUP far pointer.  The offset is the record's byte
 * offset in the state struct.  (Do NOT compute it from the record
 * index: the monster array does not follow the party array
 * contiguously -- the slot-state table sits between them -- so
 * party_base + index*0x19A lands 0x50 bytes short for monsters.) */
static dk_farptr_t combat_rec_farptr(dk_engine_state_t *st,
                                     dk_char_record_t *rec)
{
    dk_farptr_t fp;

    fp.offset = (uint16_t)((const uint8_t *)rec - (const uint8_t *)st);
    fp.segment = DK_DGROUP_SEG;
    return fp;
}

/* ------------------------------------------------------------------ */
/* 1f9d monster functions (offset order)                              */
/* ------------------------------------------------------------------ */

/* 1f9d:002e -- hurt the last party member found in the danger zone
 * (1564:19c1 result in (0x43, 0x97)); 10 damage and a -500 timer. */
void dk_eng_FUN_1f9d_002e(dk_engine_state_t *st)
{
    int i;
    int found = -1;

    for (i = 0; i < 4; i++) {
        dk_char_record_t *rec = &st->party_records[i];
        unsigned int out1, out2;

        if (rec->hp_cur == 0)
            continue;
        dk_eng_FUN_1564_19c1(st, i, &out1, &out2);
        if (out1 > 0x43 && out1 < 0x97)
            found = i;
    }
    if (found != -1) {
        dk_char_record_t *rec = &st->party_records[found];

        dk_eng_damage(st, rec, 10);
        dk_combat_set_rec_i16_20(rec, -500);
    }
}

/* 1f9d:00be -- advance a monster's animation / script clock.
 * Kind-table +8 is the frame count (signed char); +7 is the
 * behaviour (signed char); +6 == 0x0A is the 002e special case. */
void dk_eng_FUN_1f9d_00be(dk_engine_state_t *st, dk_char_record_t *rec)
{
    const uint8_t *kind =
        dk_combat_kind_entry(st, dk_combat_rec_kind_197(rec));
    int frame_count = (int)(int8_t)kind[8];

    if (st->unk_53ea == 0) {
        st->unk_53e6 = (uint16_t)(st->unk_53e6 + 0x14);
        if (st->unk_599c <= st->unk_53e6) {
            st->unk_53ea = 1;
            st->unk_53e6 = st->unk_599c;
        }
    }
    if (dk_eng_FUN_1f9d_3363(st, rec) == 0) {
        dk_combat_set_rec_frame_3e(rec,
                                   (uint8_t)dk_combat_random(frame_count));
    } else {
        int beh = (int)(int8_t)kind[7];

        if (beh == 0x10 &&
            (unsigned int)dk_combat_rec_frame_3e(rec) ==
                (unsigned int)(frame_count - 1)) {
            if ((int8_t)kind[6] == 0x0A) {
                if (st->unk_0d5c == 0) {
                    dk_eng_FUN_1f9d_002e(st);
                    st->unk_0d5c = 0x1E;
                } else {
                    st->unk_0d5c = (uint16_t)(st->unk_0d5c - 1);
                    if (st->unk_0d5c == 0)
                        dk_eng_FUN_1f9d_06f1(st, rec);
                }
            }
        } else {
            int8_t step = dk_combat_rec_step_198(rec);

            dk_combat_set_rec_frame_3e(
                rec,
                (uint8_t)((int)(int8_t)dk_combat_rec_frame_3e(rec) +
                          (int)step));
            if (beh == 0x0E && dk_combat_random(0xF) == 0)
                dk_combat_set_rec_step_198(rec, (int8_t)(-step));
            if ((unsigned int)dk_combat_rec_frame_3e(rec) ==
                (unsigned int)(frame_count - 1))
                dk_combat_set_rec_step_198(rec, (int8_t)0xFF);
            if ((int8_t)dk_combat_rec_frame_3e(rec) == 0)
                dk_combat_set_rec_step_198(rec, 1);
        }
    }
}

/* 1f9d:0269 -- knock a monster back: find a free spot with 0ba3,
 * set the velocity from the displacement, state 3. */
void dk_eng_FUN_1f9d_0269(dk_engine_state_t *st, dk_char_record_t *rec)
{
    uint8_t old_x = rec->sprite_x;
    uint8_t old_y = rec->sprite_y;
    uint16_t c;

    rec->sprite_x = 0;
    rec->sprite_y = 0;
    c = dk_eng_FUN_1f9d_0ba3(st, rec,
                             (int)dk_combat_rec_id_4e(rec) + 4);
    if ((c & 0xFF) == 0) {
        rec->sprite_x = old_x;
        rec->sprite_y = old_y;
    } else {
        int16_t vx = (int16_t)((int)old_x - (int)rec->sprite_x);
        int16_t vy = (int16_t)((int)old_y - (int)rec->sprite_y);

        dk_combat_set_rec_vel_x(rec, vx);
        dk_combat_set_rec_vel_y(rec, vy);
        dk_combat_set_rec_state_22(rec, 3);
        /* +0x50 saves hp_cur; the record is then emptied. */
        dk_combat_set_rec_flag_50(rec, rec->hp_cur);
        rec->hp_cur = 0;
        dk_combat_set_rec_dir_3c(rec, (uint8_t)(vx < 1 ? 2 : 4));
        dk_combat_set_rec_dir_3d(rec, 0);
        dk_combat_set_rec_40(rec, 10);
        dk_combat_set_rec_3f(rec, 0);
    }
}

/* 1f9d:0345 -- set up a monster's projectile (travel target):
 * unk_580a/580c are the launch point, unk_5806 the arc height,
 * unk_5802 the landing x (kept when 0c18 finds a target and
 * random(4) == 0). */
void dk_eng_FUN_1f9d_0345(dk_engine_state_t *st, dk_char_record_t *rec,
                          int p2, int p3)
{
    int base_x = (int)rec->sprite_x + 0x40;
    int beh = (int)dk_combat_rec_behaviour_196(rec);
    int frame = (int)dk_combat_rec_frame_3e(rec);
    int i = (beh - 10) * 0x0E + frame * 4 + 4;
    int target;

    st->unk_580a = (uint16_t)(base_x + p2);
    st->unk_580c = (uint16_t)((int)rec->sprite_y + 3 + p3);
    st->unk_5806 = (uint16_t)(dk_combat_random(0x1E) + 100);
    target = dk_eng_FUN_22db_0c18(st, rec);
    /* random(4) is rolled only when a target was found. */
    if (target == -1 || dk_combat_random(4) != 0) {
        const uint8_t *tbl = dk_eng_dgroup_ptr_c(st, 0x1868);
        /* The DS:0x1868 table holds behaviours 10..13 x frames
         * 0..2 (0x70 bytes); corrupt behaviour/frame bytes would
         * read unrelated DGROUP as the lo/hi pair.  Fall back to
         * lo == hi == 0 (landing at the launch x). */
        int lo = 0;
        int hi = 0;

        if (i >= 0 && (i + 2) * 2 <= 0x70) {
            lo = (int)dk_combat_rd_u16(tbl + i * 2);
            hi = (int)dk_combat_rd_u16(tbl + (i + 1) * 2);
        }

        st->unk_5802 =
            (uint16_t)(dk_combat_random((hi - lo) + 1) + lo + base_x);
    }
    st->unk_58bc = 8;
    st->unk_598e = dk_combat_rec_id_4e(rec);
    dk_sound_stub_0255();
}

/* 1f9d:059f -- magic-using monster AI: when the animation clock
 * has run out, pick a spell target (0c18) or flee (053a).
 * Re-recovered from disassembly; Ghidra's tail is contamination. */
void dk_eng_FUN_1f9d_059f(dk_engine_state_t *st, dk_char_record_t *rec)
{
    if (dk_combat_random(10) == 0 && st->unk_598e == 0xFFFF &&
        st->unk_53e6 == st->unk_599c &&
        dk_combat_rec_state_22(rec) == 0) {
        int v = dk_eng_FUN_1f9d_0420(st, rec);

        if (v == 5 || v == 6 || v == 7 || v == 9) {
            int out1, out2, out3;

            dk_eng_FUN_1f9d_0443(st, rec, &out1, &out2, &out3);
            if ((int)dk_combat_rec_frame_3e(rec) == out1) {
                int r = dk_eng_FUN_22db_0c18(st, rec);

                if (r == -1)
                    dk_eng_FUN_1f9d_053a(st, rec);
                else
                    dk_eng_FUN_22db_05d7(st, rec);
            }
        }
    }
}

/* 1f9d:0658 -- scale a monster's size/speed by a random factor
 * (unk_599c = random(0x11)*8 + 0x44).  The byte scalings use the
 * original's 16-bit mul/div (see combat_scale_byte); the x/y
 * scalings are plain signed int division.  `ptr` is the kind-table
 * entry; its +10 byte is read into unk_59aa and scaled in place. */
void dk_eng_FUN_1f9d_0658(dk_engine_state_t *st, dk_char_record_t *rec,
                          uint8_t *ptr, int x, int y)
{
    int factor;

    st->unk_599c = (uint16_t)(dk_combat_random(0x11) * 8 + 0x44);
    st->unk_53e6 = 0;
    st->unk_53ea = 0;
    factor = (int)st->unk_599c;
    st->unk_5818 = (uint16_t)((factor * x) / 0xB4);
    st->unk_581a = (uint16_t)((factor * y) / 0xB4);
    st->unk_59aa = (uint16_t)ptr[10];
    rec->unk_32[2] = combat_scale_byte(rec->unk_32[2], factor);
    rec->unk_32[3] = combat_scale_byte(rec->unk_32[3], factor);
    ptr[10] = combat_scale_byte(ptr[10], factor);
}

/* 1f9d:06f1 -- remove a monster from play (despawn + cleanup).
 * unk_34f4 is unk_34f0[2] as a u16 (see NOTES.md). */
void dk_eng_FUN_1f9d_06f1(dk_engine_state_t *st, dk_char_record_t *rec)
{
    if (st->unk_6d86 == 0 && st->unk_6d84 == 1) {
        st->unk_6976 = (uint16_t)(st->unk_6976 | 0x20);
        st->unk_6d86 = 0;
        st->unk_6d84 = 0;
    }
    dk_combat_set_rec_flag_50(rec, 0);
    rec->hp_cur = 0;
    dk_eng_script_clear_slot(st, (int)dk_combat_rec_id_4e(rec));
    if (dk_combat_rec_behaviour_196(rec) > 0x0D) {
        /* Kind-table +0x0A, by flat DGROUP offset: the table
         * runs past unk_0d60 for kind >= 24 (see combat.h). */
        uint8_t *kind_a = (uint8_t *)dk_eng_dgroup_ptr(
            st, (uint16_t)(0x0D6Au +
                           (unsigned int)dk_combat_rec_kind_197(rec) *
                               0x1Cu));
        if (kind_a != NULL)
            *kind_a = (uint8_t)st->unk_59aa;
    }
    st->unk_598e = 0xFFFF;
    st->unk_18d8 = 0;
    dk_combat_set_rec_state_22(rec, 0);
    dk_eng_FUN_170e_0710(st, st->party_records,
                         (int)dk_combat_rec_id_4e(rec), 4);
    dk_eng_FUN_170e_06d6(st, rec);
    st->unk_04ba = 0;
    if ((uint16_t)dk_combat_rec_id_4e(rec) == st->unk_34f0[2]) {
        st->unk_34f0[2] = 0xFFFF;
        dk_eng_sound_event(st, 0);
    }
}

/* 1f9d:0ba3 -- find a free deployment spot for a record: try up to
 * 20 random positions; returns (new_y_high_byte << 8) |
 * success_flag -- callers test the low byte only.  The two random
 * draws at the end of the loop body run even on the successful
 * iteration (the body falls through to them). */
uint16_t dk_eng_FUN_1f9d_0ba3(dk_engine_state_t *st, dk_char_record_t *rec,
                             int param_2)
{
    int floor_y =
        (int)dk_eng_FUN_1a4a_07e4(st, (int)rec->class_mask_monster);
    int hw = (int)dk_combat_rec_half_w(rec);
    int hh = (int)dk_combat_rec_half_h(rec);
    int span_x = 0x100 - 2 * hw;
    int span_y = 0x80 - hh - floor_y;
    int x = (int)rec->sprite_x;
    int y = (int)rec->sprite_y;
    int success = 0;
    int i;

    for (i = 0; i < 0x14; i++) {
        int hit = dk_eng_FUN_191b_11a8(st, x - hw, y - hh, x + hw, y,
                                       (unsigned int)param_2,
                                       rec->class_mask_monster);
        if (hit == 0) {
            i = 0x14;
            rec->sprite_x = (uint8_t)x;
            rec->sprite_y = (uint8_t)y;
            success = 1;
        }
        x = dk_combat_random(span_x) + hw;
        y = dk_combat_random(span_y) + hh + floor_y;
    }
    return (uint16_t)(((y >> 8) << 8) | success);
}

/* 1f9d:0de5 -- monster state restore (kind-table case dispatch).
 * `other` is the kind-table entry pointer; its +6 byte selects the
 * case.  Re-recovered from disassembly; Ghidra's 705-line rendering
 * is contamination (the CSV "monster AI master" note is wrong --
 * the AI dispatch lives in 2280/2c0e/2b6c/2880/273a). */
void dk_eng_FUN_1f9d_0de5(dk_engine_state_t *st, dk_char_record_t *rec,
                          const uint8_t *other)
{
    int restore = 0;
    int8_t sel = (int8_t)other[6];

    /* +0x50 saves hp_cur; the record is then emptied. */
    dk_combat_set_rec_flag_50(rec, rec->hp_cur);
    rec->hp_cur = 0;
    switch (sel) {
    case 0:
    case 6:
    case 7:
    case 8:
    case 9:
    case 10:
        restore = 1;
        break;
    case 5:
        st->unk_53e6 = st->unk_599c;
        /* fall through */
    case 1:
    case 4:
        if (st->unk_6984 != 1)
            restore = 1;
        else
            dk_eng_FUN_1f9d_0d4e(st, rec);
        break;
    case 2:
        dk_sound_trigger_record(st, (uint8_t *)rec);
        break;
    case 3:
        if (st->unk_6984 != 1)
            restore = 1;
        else
            dk_eng_FUN_1f9d_0ca5(st, rec);
        break;
    default:
        break;
    }
    if (restore == 1) {
        rec->hp_cur = dk_combat_rec_flag_50(rec);
        dk_combat_set_rec_flag_50(rec, 0);
    }
}

/* 1f9d:0fb6 -- apply a monster's velocity, despawn out of bounds. */
void dk_eng_FUN_1f9d_0fb6(dk_engine_state_t *st, dk_char_record_t *rec)
{
    if (st->unk_1956 == 0xFFFF || rec->hp_cur != 0) {
        int new_x = (int)rec->sprite_x + (int)dk_combat_rec_vel_x(rec);
        int new_y = (int)rec->sprite_y + (int)dk_combat_rec_vel_y(rec);

        if (new_x < 1 || new_x > 0xFE || new_y < 1 || new_y > 0x7D)
            dk_eng_FUN_1f9d_06f1(st, rec);
        else {
            rec->sprite_x = (uint8_t)new_x;
            rec->sprite_y = (uint8_t)new_y;
        }
    }
}

/* 1f9d:103a -- remove monster slot `idx`. */
void dk_eng_remove_monster(dk_engine_state_t *st, int idx)
{
    if (idx < 0 || idx > 3) return; /* Slot bound */
    dk_eng_FUN_1f9d_06f1(st, &st->monster_records[idx]);
}

/* 1f9d:1056 -- set/clear a monster's effect-flags high bit 0x80
 * (0x00800000u).  (The decompiler shows a phantom first param.) */
void dk_eng_set_monster_effect(dk_engine_state_t *st, int idx, int flag)
{
    dk_char_record_t *rec;
    if (idx < 0 || idx > 3) return; /* Slot bound */
    rec = &st->monster_records[idx];

    if (flag == 0)
        rec->effect_flags &= ~0x00800000u;
    else
        rec->effect_flags |= 0x00800000u;
}

/* 1f9d:10e1 -- despawn all monsters (or the travel-monster path). */
void dk_eng_FUN_1f9d_10e1(dk_engine_state_t *st)
{
    if (st->unk_1956 == 0xFFFF) {
        int i;

        for (i = 0; i < 4; i++)
            dk_eng_FUN_1f9d_06f1(st, &st->monster_records[i]);
        dk_eng_FUN_1f9d_1201(st);
    } else {
        dk_eng_FUN_22db_0d6e(st);
    }
}

/* 1f9d:117b -- find a free monster slot, else evict the first
 * monster whose priority byte (signed) is below `priority`. */
int dk_eng_FUN_1f9d_117b(dk_engine_state_t *st, int priority)
{
    int i;

    for (i = 0; i < 4; i++) {
        dk_char_record_t *rec = &st->monster_records[i];

        if (rec->hp_cur == 0 && rec->unk_50 == 0)
            return i;
    }
    for (i = 0; i < 4; i++) {
        dk_char_record_t *rec = &st->monster_records[i];

        if ((int)(int8_t)dk_combat_rec_prio_23(rec) < priority) {
            dk_eng_FUN_1f9d_06f1(st, rec);
            return i;
        }
    }
    return -1;
}

/* 1f9d:129c -- assign a monster its song slot / graphics chunk.
 * The song-slot byte is id_table_5990[rec+0x4E]; the kind bytes are
 * unk_5985/unk_5986 (0xFF = unassigned, compared as signed -1 in
 * the original).  The graphics chunk far pointer is the entry at
 * 0x599E + slot*4.  unk_34f4 is unk_34f0[2] as a u16. */
void dk_eng_FUN_1f9d_129c(dk_engine_state_t *st, dk_char_record_t *rec)
{
    int kind = (int)dk_combat_rec_kind_197(rec);

    /* Rec+0x4E indexes id_table_5990[4]; a corrupt
     * value > 3 read/wrote past it.  Fail closed (no song-slot
     * assignment) -- live monsters always carry their slot 0..3. */
    if (dk_combat_rec_id_4e(rec) > 3)
        return;

    if (st->id_table_5990[dk_combat_rec_id_4e(rec)] == 0xFF) {
        if (st->unk_1956 == 0xFFFF) {
            int slot;

            if (st->unk_5985 == 0xFF || st->unk_5985 == (uint8_t)kind)
                slot = 0;
            else if (st->unk_5986 == 0xFF ||
                     st->unk_5986 == (uint8_t)kind)
                slot = 1;
            else {
                int c;

                st->unk_0d5e = (uint16_t)(st->unk_0d5e ^ 1);
                /* Mask to the two song slots; a corrupt
                 * unk_0d5e otherwise made slot an arbitrary index
                 * into the 0x599E far-pointer array.  Legitimate
                 * unk_0d5e is 0/1, so this changes nothing live. */
                slot = ((int)dk_eng_FUN_1f9d_122b(st, (int)st->unk_0d5e) ^
                        (int)st->unk_0d5e) & 1;
                for (c = 0; c < 4; c++) {
                    if (st->id_table_5990[c] == (uint8_t)slot)
                        st->id_table_5990[c] = 0xFF;
                }
            }
            if ((slot == 0 ? st->unk_5985 : st->unk_5986) !=
                (uint8_t)kind) {
                dk_farptr_t chunk_fp;

                if (slot == 0)
                    st->unk_5985 = (uint8_t)kind;
                else
                    st->unk_5986 = (uint8_t)kind;
                memcpy(&chunk_fp,
                       dk_eng_dgroup_ptr(st, 0x599E + slot * 4),
                       sizeof(chunk_fp));
                dk_eng_FUN_28f9_0009(st, kind, chunk_fp.offset,
                                     chunk_fp.segment);
            }
            st->id_table_5990[dk_combat_rec_id_4e(rec)] = (uint8_t)slot;
        } else {
            int load_kind = kind;

            if (load_kind == 0x15)
                load_kind = 0x16;
            dk_eng_FUN_28f9_0009(st, load_kind,
                                 st->heap_buffer_ptr.offset,
                                 st->heap_buffer_ptr.segment);
            st->id_table_5990[dk_combat_rec_id_4e(rec)] = 0;
        }
    }
    if (st->unk_34f0[2] == 0xFFFF)
        dk_sound_stub_0254();
}

/* 1f9d:13c0 -- create a monster record of `kind` in `slot`.
 * Returns 1 on success, 0 when no deployment spot was found.
 * (The QoL label "character_creation_routine" is a misnomer: this
 * creates MONSTER records.)  Kind-table entry layout (28 bytes,
 * DS:0xD60 + kind*0x1C): +0..3 name, +4 class index (masked 0x7F,
 * *6 -> class_templates) and loot tier (low nibble), +6 the 0420
 * value, +7 behaviour, +8 frame count, +9 table index, +0xA the
 * byte 06f1 writes unk_59aa into, +0xB items[1].variant, +0xC
 * jades low, +0xE xp_pool low, +0x10 hp base, +0x11 items[0].power,
 * +0x12 half-width, +0x13 half-height.
 * Effect flags: low word 0x12 always, high word 0x80 iff flag.
 * For behaviour 6..8 the sprite position is left uninitialised
 * by the original and overwritten by 07eb right after; the port
 * writes 0 there instead (same observable result). */
uint16_t dk_eng_create_monster(dk_engine_state_t *st, int kind, int level,
                               int priority, int slot, int arg5, int arg6,
                               int flag)
{
    const uint8_t *entry = dk_combat_kind_entry(st, kind);
    dk_char_record_t *rec;

    /* Hardening (risk): a negative kind
     * (sign-extended spawn byte, only reachable from corrupt
     * save/out-of-world state -- shipped spawn values are
     * <= 58) wraps the kind-table offset into the DGROUP
     * stack-alias region, where dk_eng_dgroup_ptr_c returns
     * NULL.  The original reads past DGROUP there; the port
     * must not strcpy from NULL, so refuse the spawn (the
     * same observable failure as no deployment spot). */
    if (entry == NULL)
        return 0;
    /* Slot/kind bounds.  slot indexes monster_records[4],
     * id_table_5990[4] and the 0x6098 slot-state table; kind
     * indexes the 60-entry kind table (0..59) -- past that the
     * "entry" is unrelated DGROUP bytes and its name field need
     * not terminate.  Refuse the spawn, as for a negative kind. */
    if (slot < 0 || slot > 3 || kind < 0 || kind > 59)
        return 0;
    uint8_t beh;
    uint8_t local_16 = 0;
    uint8_t local_14 = 0;

    {
        uint8_t *slot_entry = dk_eng_dgroup_ptr(st, 0x6098 + (slot + 4) * 8);

        slot_entry[0] = 0;
        slot_entry[1] = 0;
        dk_combat_wr_u16(slot_entry + 2, 0);
    }
    rec = &st->monster_records[slot];
    memset(rec, 0, sizeof(*rec));
    rec->unk_4e = (uint8_t)slot;
    /* Bounded name copy.  The kind name is 3 chars + NUL
     * in the shipped table, but strcpy (2f04:000c) into name[7]
     * overran the record if the table bytes had no NUL within 7;
     * copy at most 6 and terminate (record was just memset). */
    {
        int ni;
        for (ni = 0; ni < 6 && entry[ni] != 0; ni++)
            rec->name[ni] = (char)entry[ni];
        rec->name[ni] = '\0';
    }
    rec->unk_194[3] = (uint8_t)kind;
    beh = entry[7];
    rec->unk_194[2] = beh;
    if (beh > 5)
        dk_eng_FUN_1f9d_1201(st);
    st->id_table_5990[slot] = 0xFF;
    rec->unk_1c[7] = (uint8_t)priority;
    rec->jades = dk_combat_rd_u16(&entry[0x0C]);
    rec->unk_3a = st->ui_char_flag;
    rec->class_mask_monster = st->ui_char_flag;
    rec->unk_32[2] = entry[0x12];
    rec->unk_32[3] = entry[0x13];
    rec->hp_max =
        (uint8_t)(dk_combat_random((int)entry[0x10] * 4) +
                  (int)entry[0x10] * 4);
    rec->hp_cur = rec->hp_max;
    rec->level_highest = (uint8_t)level;
    rec->level = (uint8_t)level;
    rec->xp_pool = dk_combat_rd_u16(&entry[0x0E]);
    rec->class_mask = 1;
    rec->items[0].flags = 0x21;
    rec->items[0].power = entry[0x11];
    rec->items[0].id = 4;
    rec->items[1].flags = 0xC0;
    rec->items[1].variant = entry[0x0B];
    rec->items[1].id = 4;
    dk_combat_set_rec_dir_3c(rec, 3);
    dk_combat_set_rec_3f(rec, 0);
    dk_combat_set_rec_40(rec, 0);
    dk_combat_wr_i16(&rec->unk_32[0], 2);
    rec->effect_flags = flag != 0 ? 0x00800012u : 0x00000012u;
    dk_combat_set_rec_cnt_199(rec, 1);
    dk_eng_FUN_1f9d_0e92(st, rec);
    {
        const uint8_t *tmpl =
            ((const uint8_t *)st + 0x1BBF + (entry[4] & 0x7F) * 6) /* Flat DGROUP, no array-bounds UB */;
        int a;

        for (a = 0; a < 6; a++)
            rec->stats[a] =
                (uint8_t)(dk_combat_random(4) + tmpl[a]);
    }
    if (beh < 6 || (beh > 8 && beh < 0x0E)) {
        if ((entry[8] & 0xF) == 7) {
            int idx = (int)(int8_t)entry[8] >> 4;

            rec->mp_cur = (uint8_t)(level * 8 + 0x14);
            rec->class_mask = 4;
            rec->unk_54[1] = *(const uint8_t *)dk_eng_dgroup_ptr_c(
                st, (uint16_t)(0xD56 + idx));
        }
        if (beh < 10 || beh > 13) {
            dk_farptr_t list_fp;
            const uint8_t *list;

            {
                const uint8_t *tab = dk_eng_dgroup_ptr_c(
                    st, (uint16_t)(0x1810 + beh * 4));

                if (tab != NULL)
                    memcpy(&list_fp, tab, sizeof(list_fp));
                else
                    list_fp.offset = 0, list_fp.segment = 0;
            }
            list = dk_eng_farptr_c(st, list_fp);
            /* Entry 3 must lie inside DGROUP; a corrupt table
             * pointer near the DGROUP end would read past it. */
            if (list != NULL &&
                (size_t)(DK_ENGINE_STACK_ALIAS - list_fp.offset) >= 16)
                memcpy(&rec->runtime_ptr, list + 12,
                       sizeof(rec->runtime_ptr));
            local_16 = (uint8_t)arg5;
            local_14 = (uint8_t)arg6;
        } else {
            const uint8_t *tbl = dk_eng_dgroup_ptr_c(st, 0x1868);

            local_16 = (uint8_t)dk_combat_rd_u16(
                tbl + (beh - 10) * 0x1C);
            local_14 = (uint8_t)dk_combat_rd_u16(
                tbl + ((beh - 10) * 0x0E + 1) * 2);
        }
    }
    if (beh > 13) {
        int t = (int)(int8_t)entry[9];

        st->unk_53ea = 0;
        dk_eng_FUN_1f9d_0658(st, rec, (uint8_t *)entry,
                             (int)(int8_t)((const uint8_t *)st)[0x18DA + t * 4],
                             (int)(int8_t)((const uint8_t *)st)[0x18DA + t * 4 + 1]);
        if ((int8_t)entry[6] == 0x0A) {
            local_16 = 0x91;
            local_14 = 0x4B;
            st->unk_599c = 0x100;
            st->unk_53e6 = 0x100;
            st->unk_53ea = 1;
        } else {
            if ((int8_t)entry[6] == 0x09) {
                local_16 = 0x80;
            } else {
                int pick = dk_eng_FUN_22db_0c18(st, rec);

                if (pick == -1)
                    pick = dk_combat_random(4);
                local_16 = st->party_records[pick].sprite_x;
            }
            local_14 = (uint8_t)(dk_combat_rec_half_h(rec) +
                                 st->unk_697e + 1);
        }
    }
    rec->sprite_x = local_16;
    rec->sprite_y = local_14;
    if (beh < 6 || beh > 8) {
        if (kind != 6 && kind != 0x3B && kind != 0x17 &&
            (dk_eng_FUN_1f9d_0ba3(st, rec, slot + 4) & 0xFF) == 0) {
            dk_combat_set_rec_flag_50(rec, 0);
            rec->hp_cur = 0;
            return 0;
        }
    } else {
        dk_eng_FUN_22db_07eb(st, rec, slot, arg5);
    }
    if (kind == 0x3B || kind == 0x21)
        dk_combat_set_rec_i16_20(rec, -25);
    dk_eng_FUN_1f9d_129c(st, rec);
    dk_eng_FUN_1f9d_0de5(st, rec, entry);
    return 1;
}

/* 1f9d:1853 -- spawn a monster (slot search + create); returns the
 * slot index or -1. */
int dk_eng_spawn_monster(dk_engine_state_t *st, int a, int b, int c, int d,
                         int e, int f)
{
    int kind = a;
    int level = b;
    int priority = c;
    int arg4 = d;
    int arg5 = e;
    int flag = f;

    if (level > 0x16)
        level = 0x16;
    if (st->unk_1956 == 0xFFFF) {
        if (flag == 0) {
            if ((st->unk_6976 & 0x20) == 0) {
                st->unk_6d86 = 0;
                st->unk_6d84 = 0;
            } else {
                st->unk_6976 = (uint16_t)(st->unk_6976 & ~0x20u);
                st->unk_6d86 = 0;
                st->unk_6d84 = 1;
            }
        }
        {
            int n = dk_eng_FUN_1f9d_192e(st, st->ui_char_flag);

            if ((n < 2 ||
                 dk_eng_FUN_1f9d_197e(st, st->ui_char_flag, priority) !=
                     0) &&
                (st->unk_6984 != 1 || n != 1)) {
                int slot = dk_eng_FUN_1f9d_117b(st, priority);

                if (slot != -1 &&
                    dk_eng_create_monster(st, kind, level, priority,
                                          slot, arg4, arg5, flag) != 0) {
                    st->unk_53f0 = (uint16_t)kind;
                    return slot;
                }
            }
        }
    }
    return -1;
}

/* 1f9d:197e -- evict a same-faction monster below `priority`;
 * returns 1 when one was evicted.  The "not found" return's low
 * byte is 0 (the decompiler's (uint)local_c & 0xff00 is the loop
 * pointer's high byte, never read by callers). */
unsigned int dk_eng_FUN_1f9d_197e(dk_engine_state_t *st, uint16_t faction,
                                  int priority)
{
    int i;

    for (i = 0; i < 4; i++) {
        dk_char_record_t *rec = &st->monster_records[i];

        if (rec->class_mask_monster == (uint8_t)faction &&
            (rec->hp_cur != 0 || rec->unk_50 != 0) &&
            (int)(int8_t)dk_combat_rec_prio_23(rec) < priority) {
            dk_eng_FUN_1f9d_06f1(st, rec);
            return 1;
        }
    }
    return 0;
}

/* 1f9d:1a03 -- zone-change faction pass over the monsters. */
void dk_eng_FUN_1f9d_1a03(dk_engine_state_t *st)
{
    int i;

    for (i = 0; i < 4; i++) {
        dk_char_record_t *rec = &st->monster_records[i];

        if ((dk_combat_rec_flags_194(rec) & 0x800) != 0) {
            int zone = (int)(dk_combat_rec_flags_194(rec) & 0xFF);
            int out_flags, out_other;
            int count;
            unsigned int hit;

            dk_eng_FUN_1564_00b8(st, rec->class_mask_monster, zone,
                                 &out_flags, &out_other);
            count = dk_eng_FUN_1f9d_192e(st, (uint16_t)out_other);
            hit = dk_eng_FUN_191b_0000(st, rec, (uint16_t)out_other,
                                       zone, i + 4);
            if (hit == 0 &&
                (count < 2 ||
                 (count > 1 &&
                  dk_eng_FUN_1f9d_197e(st, (uint16_t)out_other,
                                       (int)(int8_t)
                                           dk_combat_rec_prio_23(rec)) !=
                      0))) {
                uint8_t old_faction;

                dk_combat_set_rec_cnt_199(rec, 0);
                old_faction = rec->class_mask_monster;
                dk_eng_FUN_1564_16c7(st, rec, i, zone);
                if (rec->class_mask_monster != old_faction &&
                    old_faction == st->ui_char_flag)
                    dk_eng_sound_event(st, 0);
            }
            dk_combat_set_rec_flags_194(rec, 0);
        }
    }
}

/* 1f9d:1af9 -- pick a door index for a monster to head for. */
int dk_eng_FUN_1f9d_1af9(dk_engine_state_t *st, dk_char_record_t *rec)
{
    int doors[8];
    int count = 0;
    int i;

    for (i = 0; i < 8; i++) {
        int flags_out, other_out;

        dk_eng_FUN_1564_00b8(st, rec->class_mask_monster, i, &flags_out,
                             &other_out);
        if (((flags_out & 0x80) != 0) &&
            (other_out < (int)st->npc_record_count) &&
            ((flags_out & 0x40) != 0)) {
            doors[count] = i;
            count++;
        }
    }
    if (count == 0)
        return dk_combat_random(8);
    return doors[dk_combat_random(count)];
}

/* 1f9d:1b7d -- send a monster to a spawn rect; returns 1 on
 * success.  The midpoint x is rect.x0 + (rect.x1 - rect.x0)/2 and
 * the y is rect.y1 of monster_spawn_rects[pick]. */
uint16_t dk_eng_FUN_1f9d_1b7d(dk_engine_state_t *st, dk_char_record_t *rec)
{
    int doors80[8];
    int doors40[8];
    int n80 = 0;
    int n40 = 0;
    int i;

    dk_combat_set_rec_flags_194(rec, 0);
    for (i = 0; i < 8; i++) {
        int flags_out, other_out;

        dk_eng_FUN_1564_00b8(st, rec->class_mask_monster, i, &flags_out,
                             &other_out);
        if (((flags_out & 0x80) != 0) &&
            (other_out < (int)st->npc_record_count)) {
            doors80[n80] = i;
            n80++;
            if ((flags_out & 0x40) != 0) {
                doors40[n40] = i;
                n40++;
            }
        }
    }
    if (n80 == 0 && n40 == 0)
        return 0;
    {
        int pick;
        dk_zone_rect_t rect;
        int mid_x;

        if (dk_eng_FUN_1a4a_04d3(st, rec) < 9 || n40 == 0) {
            if (n80 == 0)
                pick = dk_combat_random(8);
            else
                pick = doors80[dk_combat_random(n80)];
            dk_combat_set_rec_flags_194(rec,
                                        (uint16_t)(pick | 0x4000));
        } else {
            pick = doors40[dk_combat_random(n40)];
            dk_combat_set_rec_flags_194(rec,
                                        (uint16_t)(pick | 0x6000));
        }
        rect = st->monster_spawn_rects[pick];
        mid_x = (int)rect.x0 + ((int)rect.x1 - (int)rect.x0) / 2;
        dk_eng_FUN_191b_0b67(st, rec,
                             (int)dk_combat_rec_id_4e(rec) + 4, mid_x,
                             (int)rect.y1);
    }
    return 1;
}

/* 1f9d:1cd2 -- redeploy a monster at a free spot nearby. */
void dk_eng_FUN_1f9d_1cd2(dk_engine_state_t *st, dk_char_record_t *rec)
{
    uint8_t save_x = rec->sprite_x;
    uint8_t save_y = rec->sprite_y;
    uint16_t c;
    uint8_t new_x, new_y;

    rec->sprite_y = 0;
    c = dk_eng_FUN_1f9d_0ba3(st, rec,
                             (int)dk_combat_rec_id_4e(rec) + 4);
    new_x = rec->sprite_x;
    new_y = rec->sprite_y;
    rec->sprite_x = save_x;
    rec->sprite_y = save_y;
    if ((c & 0xFF) != 0) {
        dk_eng_FUN_191b_0b67(st, rec,
                             (int)dk_combat_rec_id_4e(rec) + 4,
                             (int)new_x, (int)new_y);
        dk_combat_set_rec_flags_194(rec, 0x400);
    }
}

/* 1f9d:1d5f -- door-seeking movement for behaviour 0..2 monsters.
 * The flags word (+0x194) low byte is the door/zone index (0..7);
 * the "other" record is party_records[zone], where zone >= 4 reads
 * into monster_records (the original indexes the 8 records as one
 * contiguous array -- addressed here by DGROUP offset). */
void dk_eng_FUN_1f9d_1d5f(dk_engine_state_t *st, dk_char_record_t *rec)
{
    int local_e;
    int zone;

    if (dk_combat_rec_behaviour_196(rec) > 2)
        return;
    local_e = dk_eng_FUN_191b_0a22(st, dk_combat_mover(rec),
                                   (unsigned int)dk_combat_rec_id_4e(rec) |
                                       0x2000,
                                   rec->class_mask_monster);
    zone = (int)(dk_combat_rec_flags_194(rec) & 0xFF);
    if (dk_eng_FUN_1f9d_3363(st, rec) == 0) {
        int local_4;

        if (dk_combat_rec_cnt_199(rec) == 0) {
            local_4 = 5;
        } else {
            local_4 = (int)dk_combat_rec_cnt_199(rec) - 1;
            if (local_4 == 0) {
                local_e = 0;
                dk_combat_set_rec_flags_194(rec, 0);
                local_4 = 5;
            }
        }
        dk_combat_set_rec_cnt_199(rec, (uint8_t)local_4);
    }
    if (local_e == 0 && dk_combat_rec_id_4e(rec) <= 3 &&
        dk_combat_slot_state(st, (int)dk_combat_rec_id_4e(rec) + 4)[1] ==
            0) {
        if ((dk_combat_rec_flags_194(rec) & 0x4000) == 0) {
            if ((((dk_combat_rec_flags_194(rec) & 0x8000) == 0) ||
                 (dk_combat_rec_40(rec) == 10)) &&
                ((dk_combat_rec_flags_194(rec) & 0x400) == 0))
                goto done;
        } else {
            int flags_out, other_out;

            dk_eng_FUN_1564_00b8(st, rec->class_mask_monster, zone,
                                 &flags_out, &other_out);
            if (dk_eng_FUN_1564_17dc(st, rec, zone) != 0) {
                if (st->unk_6984 == 0) {
                    if (other_out < (int)st->npc_record_count)
                        dk_combat_set_rec_flags_194(
                            rec, (uint16_t)(zone | 0x800));
                } else {
                    dk_eng_FUN_1f9d_06f1(st, rec);
                }
                goto done;
            }
        }
    } else {
        if ((dk_combat_rec_flags_194(rec) & 0x8000) == 0) {
            if (((dk_combat_rec_flags_194(rec) & 0x4000) != 0) &&
                ((dk_combat_rec_flags_194(rec) & 0x2000) != 0)) {
                int flags_out, other_out;

                dk_eng_FUN_1564_00b8(st, rec->class_mask_monster, zone,
                                     &flags_out, &other_out);
                if ((flags_out & 0x80) == 0 ||
                    (((flags_out & 0x80) != 0) &&
                     ((flags_out & 0x40) == 0))) {
                    dk_combat_set_rec_flags_194(rec, 0);
                    dk_combat_set_rec_cnt_199(rec, 0);
                }
            }
            goto done;
        }
        {
            dk_char_record_t *other =
                dk_eng_char_record_at(
                    st, (uint16_t)(0x5A2E + zone * 0x19A));

            if (other != NULL &&
                dk_eng_FUN_1f9d_3241(st, rec, other) != 0 &&
                dk_eng_FUN_1f9d_331d(st, rec, other) != 0 &&
                other->hp_cur != 0 &&
                other->class_mask_monster == rec->class_mask_monster)
                goto done;
        }
    }
    dk_combat_set_rec_flags_194(rec, 0);
done:
    dk_combat_set_rec_dir_3d(rec, (uint8_t)local_e);
}

/* 1f9d:201a -- randomise a behaviour 10..13 monster's frame and
 * its two bytes in the DS:0x1846 table (10-byte structs).  RNG
 * order: random(3) always, then random(3) only if the first was 0
 * and unk_18d8 == 0, then random(3) always. */
void dk_eng_FUN_1f9d_201a(dk_engine_state_t *st, dk_char_record_t *rec)
{
    int beh = (int)dk_combat_rec_behaviour_196(rec);
    int base;

    /* Only behaviours 10..13 have DS:0x1846 table entries; a
     * corrupt behaviour byte would write past the table. */
    if (beh < 10 || beh > 13)
        return;
    base = (beh - 10) * 10;

    if (dk_combat_random(3) == 0 && st->unk_18d8 == 0) {
        int c = dk_combat_random(3);

        dk_combat_set_rec_frame_3e(rec, (uint8_t)c);
        st->unk_1000[0x848 + base] = (uint8_t)(c + 1);
    }
    if (dk_combat_random(3) == 0) {
        int bound =
            (int)dk_combat_rd_u16(&st->unk_1000[0x846 + base]);
        int c = dk_combat_random(bound);

        st->unk_1000[0x849 + base] = (uint8_t)(c + 4);
    }
}

/* 1f9d:20a6 -- behaviour update for a monster (frame advance and
 * frame-list selection).  The frame-list entry test reads a u16 at
 * runtime_ptr + frame*2 and compares it to 0xFFFF.  The
 * `local_a = 0` inside the 0bd7 condition is a comma-expression
 * side effect: it runs whenever the frame list is exhausted and
 * +0x3F was 10 or 0xF, whether or not 0bd7 is called. */
void dk_eng_FUN_1f9d_20a6(dk_engine_state_t *st, dk_char_record_t *rec)
{
    int beh = (int)dk_combat_rec_behaviour_196(rec);
    int local_c;
    int local_a;
    uint8_t local_8;
    uint8_t local_6;
    int v = dk_eng_FUN_1f9d_0420(st, rec);

    if ((v == 4 || v == 3 || v == 2) &&
        dk_combat_random(0x14) == 0 && dk_combat_rec_40(rec) != 10)
        dk_combat_set_rec_40(rec, 10);
    /* The locals are loaded AFTER the state-10 write above (the
     * original reads +0x3D/+0x40/+0x3F/+0x3C only then), so a
     * random hit really does select state 10's frame list. */
    local_c = (int)dk_combat_rec_dir_3d(rec);
    local_a = (int)dk_combat_rec_40(rec);
    local_8 = dk_combat_rec_3f(rec);
    local_6 = dk_combat_rec_dir_3c(rec);
    dk_combat_set_rec_frame_3e(
        rec, (uint8_t)(dk_combat_rec_frame_3e(rec) + 1));
    {
        const uint8_t *list = dk_eng_farptr_c(st, rec->runtime_ptr);
        uint16_t entry = 0;

        /* The frame index is a record byte; with a runtime
         * pointer near the DGROUP end a corrupt index would
         * read past DGROUP.  Out-of-range reads as entry 0. */
        if (list != NULL &&
            (size_t)dk_combat_rec_frame_3e(rec) * 2 + 2 <=
                (size_t)(DK_ENGINE_STACK_ALIAS -
                         rec->runtime_ptr.offset))
            entry = dk_combat_rd_u16(
                list + dk_combat_rec_frame_3e(rec) * 2);
        if (entry == 0xFFFF) {
            dk_combat_set_rec_frame_3e(rec, 0);
            rec->effect_flags &= ~0x04000000u;
            if (local_8 == 10 || local_8 == 0x0F) {
                local_a = 0;
                if (st->unk_6984 == 1 &&
                    dk_combat_rec_kind_197(rec) == 0x1F)
                    dk_eng_FUN_1e21_0bd7(st, 8);
            }
        }
    }
    if ((rec->effect_flags & 0x04000000u) != 0)
        local_c = 0;
    if (local_c == 0) {
        if (local_a == 5)
            local_a = 0;
    } else {
        local_a = 5;
    }
    if (local_a == (int)local_8) {
        if (local_c != (int)local_6 && local_c != 0) {
            dk_combat_set_rec_frame_3e(rec, 0);
            rec->runtime_ptr =
                combat_frame_list_entry(st, beh, local_a + local_c);
            local_6 = (uint8_t)local_c;
        }
    } else {
        dk_combat_set_rec_frame_3e(rec, 0);
        if (local_c != 0)
            local_6 = (uint8_t)local_c;
        rec->runtime_ptr = combat_frame_list_entry(
            st, beh, local_a + (int)local_6);
        local_8 = (uint8_t)local_a;
    }
    dk_combat_set_rec_dir_3d(rec, (uint8_t)local_c);
    dk_combat_set_rec_40(rec, (uint8_t)local_a);
    dk_combat_set_rec_3f(rec, local_8);
    dk_combat_set_rec_dir_3c(rec, local_6);
}

/* 1f9d:2280 -- monster tick A (frame dispatcher).  Ported from
 * decompiled/recovered_functions.c.  The 28f9:0255 tail calls are
 * preserved; the stub takes no arguments in the port, so the flag
 * values (which the stub ignores) are dropped. */
void dk_eng_monster_tick_a(dk_engine_state_t *st)
{
    int i;

    for (i = 0; i < 4; i++) {
        dk_char_record_t *rec = &st->monster_records[i];

        if (rec->hp_cur == 0)
            continue;
        if (dk_eng_FUN_1f9d_3385(st, rec) == 0)
            continue;
        switch ((int)dk_combat_rec_behaviour_196(rec)) {
        case 0:
        case 1:
        case 2:
        case 3:
        case 4:
        case 5:
            dk_eng_FUN_1f9d_20a6(st, rec);
            dk_sound_stub_0255();
            break;
        case 6:
        case 7:
        case 8:
            dk_eng_FUN_22db_098c(st);
            break;
        case 9:
            break;
        case 10:
        case 11:
        case 12:
        case 13:
            dk_eng_FUN_1f9d_201a(st, rec);
            break;
        case 14:
        case 15:
        case 16:
            dk_eng_FUN_1f9d_00be(st, rec);
            dk_sound_stub_0255();
            break;
        default:
            break;
        }
    }
}

/* 1f9d:238e -- pick a party member for a monster to chase.
 * Each qualifying member contributes (6 - (051e >> 2)) entries to
 * the pick list (the list holds 24, as in the original: 4 members
 * x 6). */
uint16_t dk_eng_FUN_1f9d_238e(dk_engine_state_t *st, dk_char_record_t *rec)
{
    if (dk_eng_FUN_1f9d_32ba(st, rec) != 0) {
        int list[24];
        int count = 0;
        int i;

        for (i = 0; i < 4; i++) {
            dk_char_record_t *party = &st->party_records[i];

            if (party->hp_cur != 0 &&
                party->class_mask_monster == rec->class_mask_monster &&
                dk_eng_FUN_1f9d_3241(st, rec, party) != 0 &&
                dk_eng_FUN_1f9d_331d(st, rec, party) != 0) {
                int weight =
                    6 - (dk_eng_FUN_1a4a_051e(st, party) >> 2);
                int k;

                /* Corrupt-save guard: 051e can range far
                 * outside the in-play values, making weight up to
                 * 38; clamp to the original list design (4 x 6). */
                if (weight < 0)
                    weight = 0;
                if (weight > 6)
                    weight = 6;
                for (k = 0; k < weight && count < 24; k++)
                    list[count++] = i;
            }
        }
        if (count != 0) {
            int pick = list[dk_combat_random(count)];
            dk_char_record_t *party = &st->party_records[pick];

            dk_combat_set_rec_flags_194(rec, (uint16_t)(pick | 0x8000));
            dk_eng_FUN_191b_0b67(st, rec,
                                 (int)dk_combat_rec_id_4e(rec) + 4,
                                 (int)party->sprite_x,
                                 (int)party->sprite_y);
            return 1;
        }
    }
    return 0;
}

/* 1f9d:24ca -- find the door whose "other" value equals `x`. */
int dk_eng_FUN_1f9d_24ca(dk_engine_state_t *st, uint16_t faction, int x)
{
    int i;

    for (i = 0; i < 8; i++) {
        int flags_out, other_out;

        dk_eng_FUN_1564_00b8(st, (int)faction, i, &flags_out,
                             &other_out);
        if (x == other_out && (flags_out & 0x80) != 0 &&
            (flags_out & 0x40) != 0)
            return i;
    }
    return -1;
}

/* 1f9d:2525 -- place a monster at a zone's edge.  Ported from
 * decompiled/recovered_functions.c.  Takes THREE arguments (the
 * decompiler's 4-arg signature is wrong; the body never touches
 * the fourth).  The dead code at 0x254A (x = tbl[2] + hw + 1) is
 * unreachable and is preserved here only as this comment. */
void dk_eng_FUN_1f9d_2525(dk_engine_state_t *st, dk_char_record_t *rec,
                          int zone, int slot)
{
    dk_zone_rect_t rect;

    /* zone is the flags low byte (0..7 live) and slot a monster
     * index 0..3; corrupt values would read past the spawn
     * rects / write past the slot-state table. */
    if (zone < 0 || zone > 7 || slot < 0 || slot > 3)
        return;
    rect = st->monster_spawn_rects[zone];
    int sx, sy;

    if (zone == 4) {
        sx = (int)rect.x0 - (int)dk_combat_rec_half_w(rec) - 1;
        sy = (int)rect.y1;
    } else if (zone < 5) {
        sx = (int)rect.x0;
        sy = (int)rect.y1 + (int)dk_combat_rec_half_h(rec);
    } else {
        sx = (int)rect.x0;
        sy = (int)rect.y0 - 1;
    }
    dk_eng_FUN_191b_0b67(st, rec, slot + 4, sx, sy);
}

/* 1f9d:25f2 -- set a record's faction and redeploy it. */
void dk_eng_set_faction(dk_engine_state_t *st, dk_char_record_t *rec,
                        int faction)
{
    int index = dk_combat_rec_index(st, rec);
    uint16_t c;

    rec->class_mask_monster = (uint8_t)faction;
    {
        int tries = 0;

        /* Bounded deployment, as at the other 0ba3 call sites:
         * a record too wide for the arena (corrupt half-width)
         * can never deploy, and the original loop hangs. */
        do {
            c = dk_eng_FUN_1f9d_0ba3(st, rec, index);
        } while ((c & 0xFF) == 0 && ++tries < 100000);
    }
}

/* 1f9d:263a -- monster behaviour dispatch (by 0420 value). */
void dk_eng_FUN_1f9d_263a(dk_engine_state_t *st, dk_char_record_t *rec)
{
    int v;

    if (rec->hp_cur == 0)
        return;
    v = dk_eng_FUN_1f9d_0420(st, rec);
    if (v == 1) {
        if (st->unk_6984 != 1) {
            dk_eng_FUN_1f9d_1b7d(st, rec);
            return;
        }
    } else if (v == 3) {
        if (st->unk_6984 == 1)
            dk_eng_FUN_1f9d_25c5(st, rec);
        return;
    } else if (v != 4) {
        return;
    } else if (st->unk_6984 != 1) {
        return;
    }
    dk_eng_FUN_1f9d_053a(st, rec);
}

/* 1f9d:26c2 -- magic-using monster: cast at the travel target.
 * RNG order: random(10) first, then random(0x14). */
void dk_eng_FUN_1f9d_26c2(dk_engine_state_t *st, dk_char_record_t *rec)
{
    const uint8_t *kind =
        dk_combat_kind_entry(st, dk_combat_rec_kind_197(rec));

    if (((int)kind[8] & 0xF) == 7) {
        int i = dk_eng_FUN_22db_0c18(st, rec);

        if (i != -1) {
            int x = dk_combat_random(10) + (int)st->unk_5806 - 0x0D;
            int y = dk_combat_random(0x14) + (int)st->unk_5802 - 0x4A;

            dk_eng_FUN_170e_1b21(st, rec, (int)rec->unk_54[1], x, y);
        }
    }
}

/* 1f9d:273a -- monster decision tick.  random(10) is only rolled
 * when the three earlier conditions are all false (short-circuit).
 * random(100) is only rolled when the 0420 value is 3 or 4. */
void dk_eng_FUN_1f9d_273a(dk_engine_state_t *st, dk_char_record_t *rec,
                          unsigned int param_2)
{
    if (((param_2 & 0x8000) == 0) || ((param_2 & 0x4000) != 0) ||
        (rec->hp_cur < (rec->hp_max >> 2)) ||
        (dk_combat_random(10) == 0)) {
        if (dk_combat_random(0x32) == 0)
            dk_eng_FUN_1f9d_263a(st, rec);
    } else if ((rec->effect_flags & 0x00800000u) == 0) {
        dk_eng_FUN_1f9d_1cd2(st, rec);
    } else {
        int r;

        if (dk_combat_random(0x14) == 0)
            dk_eng_FUN_1f9d_26c2(st, rec);
        r = (int)dk_eng_FUN_1f9d_238e(st, rec);
        if (r == 0)
            r = (int)dk_eng_FUN_1f9d_1b7d(st, rec);
        if (r == 0)
            dk_eng_FUN_1f9d_1cd2(st, rec);
        {
            int v = dk_eng_FUN_1f9d_0420(st, rec);
            int beh = (int)dk_combat_rec_behaviour_196(rec);

            if ((v == 4 || v == 3) && dk_combat_random(100) == 0 &&
                beh != 10 && beh != 11 && beh != 12 && beh != 13 &&
                dk_combat_rec_state_22(rec) == 0 &&
                dk_combat_rec_kind_197(rec) != 0x3B &&
                rec->hp_cur != 0)
                dk_eng_FUN_1f9d_0269(st, rec);
        }
    }
}

/* 1f9d:2880 -- monster AI entry (movement vs decision).  The flags
 * test is a 16-bit word compare (verified by disassembly -- cmpw --
 * not the decompiler's 32-bit read). */
void dk_eng_FUN_1f9d_2880(dk_engine_state_t *st, dk_char_record_t *rec,
                          unsigned int param_2)
{
    if (dk_combat_rec_flags_194(rec) == 0 ||
        dk_combat_rec_behaviour_196(rec) > 2) {
        if (dk_combat_rec_cnt_199(rec) == 0)
            dk_eng_FUN_1f9d_273a(st, rec, param_2);
        else
            dk_combat_set_rec_cnt_199(
                rec, (uint8_t)(dk_combat_rec_cnt_199(rec) - 1));
    } else {
        dk_eng_FUN_1f9d_1d5f(st, rec);
    }
}

/* 1f9d:28cc -- restore a monster's HP byte (+0x51 <- +0x50).
 * Re-recovered from disassembly (11 bytes). */
void dk_eng_FUN_1f9d_28cc(dk_engine_state_t *st, dk_char_record_t *rec)
{
    (void)st;
    dk_combat_set_rec_flag_50(rec, rec->hp_cur);
    rec->hp_cur = 0;
}

/* 1f9d:28e1 -- restore a monster's HP byte and clear its flags.
 * Re-recovered from disassembly. */
void dk_eng_FUN_1f9d_28e1(dk_engine_state_t *st, dk_char_record_t *rec)
{
    (void)st;
    dk_combat_set_rec_flag_50(rec, rec->hp_cur);
    rec->hp_cur = 0;
    dk_combat_set_rec_cnt_199(rec, 0);
    dk_combat_set_rec_flags_194(rec, 0);
}

/* 1f9d:2903 -- monster door/wander state machine.  Decoded from
 * disassembly (the 00b8 outs: out1 = flags word, out2 = "other"
 * word).  In the 0x1000 branch, when the 00b8 condition fails the
 * flags keep their original value (zone | 0x1000). */
void dk_eng_FUN_1f9d_2903(dk_engine_state_t *st, dk_char_record_t *rec)
{
    uint16_t flags = dk_combat_rec_flags_194(rec);
    int slot = (int)dk_combat_rec_id_4e(rec);

    if (dk_combat_rec_cnt_199(rec) != 0) {
        dk_combat_set_rec_cnt_199(
            rec, (uint8_t)(dk_combat_rec_cnt_199(rec) - 1));
        dk_combat_set_rec_flags_194(rec, flags);
        return;
    }
    {
        int zone = (int)(flags & 0xFF);
        int v = dk_eng_FUN_1a4a_04d3(st, rec);

        if ((flags & 0x8000) != 0) {
            dk_combat_set_rec_cnt_199(
                rec, (uint8_t)(dk_combat_random(0x1E) + 0x1E));
            if (v > 6) {
                dk_char_record_t *party =
                    dk_eng_char_record_at(
                        st, (uint16_t)(0x5A2E + zone * 0x19A));
                int door = party == NULL ? -1 : dk_eng_FUN_1f9d_24ca(
                    st, rec->class_mask_monster,
                    (int)party->class_mask_monster);

                flags = (door == -1) ? 0 : (uint16_t)(door | 0x1000);
            } else {
                flags = 0;
            }
        } else if ((flags & 0x4000) != 0) {
            dk_combat_set_rec_cnt_199(
                rec, (uint8_t)(dk_combat_random(0x1E) + 0x1E));
            if (v > 6)
                flags = (uint16_t)(zone | 0x1000);
            else
                flags = 0;
        } else if ((flags & 0x1000) != 0) {
            int flags_out, other_out;

            dk_combat_set_rec_cnt_199(
                rec, (uint8_t)(dk_combat_random(0xF) + 0x0A));
            dk_eng_FUN_1564_00b8(st, rec->class_mask_monster, zone,
                                 &flags_out, &other_out);
            if (((flags_out & 0x80) != 0) &&
                ((flags_out & 0x40) != 0) &&
                (other_out < (int)st->npc_record_count)) {
                dk_eng_FUN_1f9d_2525(st, rec, zone, slot);
                flags = (uint16_t)(zone | 0x800);
            }
        } else {
            dk_combat_set_rec_cnt_199(
                rec, (uint8_t)(dk_combat_random(0x1E) + 0x14));
            flags = (uint16_t)(dk_eng_FUN_1f9d_1af9(st, rec) | 0x1000);
        }
        dk_combat_set_rec_flags_194(rec, flags);
    }
}

/* 1f9d:2a82 -- count same-faction live party members and their
 * reach/visibility bits.  NOTE the quirk: the 0x8000 bit is
 * ASSIGNED (uVar3 = 0x8000), not ORed, so a later 3241 hit clears
 * an earlier 0x4000. */
unsigned int dk_eng_FUN_1f9d_2a82(dk_engine_state_t *st,
                                 dk_char_record_t *rec)
{
    unsigned int flags = 0;
    unsigned int count = 0;
    int i;

    for (i = 0; i < 4; i++) {
        dk_char_record_t *party = &st->party_records[i];

        if (party->class_mask_monster == rec->class_mask_monster &&
            party->hp_cur != 0) {
            count++;
            if (dk_eng_FUN_1f9d_3241(st, rec, party) != 0)
                flags = 0x8000;
            if (dk_eng_FUN_1f9d_331d(st, rec, party) == 0)
                flags |= 0x4000;
        }
    }
    return flags | count;
}

/* 1f9d:2b03 -- sound-trigger tick for behaviour 10..13 monsters. */
void dk_eng_FUN_1f9d_2b03(dk_engine_state_t *st, dk_char_record_t *rec)
{
    if (dk_combat_random(0x14) == 0 && st->unk_18d8 == 0 &&
        dk_combat_rec_state_22(rec) == 0) {
        int out1, out2, out3;

        st->unk_18d8 = (uint16_t)(dk_combat_random(5) + 2);
        dk_eng_FUN_1f9d_0443(st, rec, &out1, &out2, &out3);
        dk_eng_FUN_1f9d_0345(st, rec, out2, out3);
    }
}

/* 1f9d:2b6c -- behaviour 0..5 AI tick. */
void dk_eng_FUN_1f9d_2b6c(dk_engine_state_t *st, dk_char_record_t *rec)
{
    if (dk_eng_FUN_1f9d_3385(st, rec) != 0) {
        int v = (int)dk_eng_FUN_1f9d_2a82(st, rec);

        if (v == 0) {
            if (rec->hp_cur != 0 && rec->unk_50 == 0)
                dk_eng_FUN_1f9d_28cc(st, rec);
            if (dk_combat_rec_behaviour_196(rec) < 3)
                dk_eng_FUN_1f9d_2903(st, rec);
        } else {
            if (rec->unk_50 != 0 && rec->hp_cur == 0 &&
                dk_combat_rec_state_22(rec) == 0)
                dk_eng_FUN_1f9d_28e1(st, rec);
            if (rec->hp_cur != 0)
                dk_eng_FUN_1f9d_2880(st, rec, (unsigned int)v);
        }
    }
}

/* 1f9d:2c0e -- monster tick B (state + AI dispatcher).  Ported from
 * decompiled/recovered_functions.c.  The +0x22 comparisons are
 * SIGNED byte compares.  The shared tail runs for every processed
 * monster, including case 9 and the default. */
void dk_eng_monster_tick_b(dk_engine_state_t *st)
{
    int i;

    st->active_monster_count = 0;
    for (i = 0; i < 4; i++) {
        dk_char_record_t *rec = &st->monster_records[i];

        if (rec->hp_cur == 0 && rec->unk_50 == 0)
            continue;
        st->active_monster_count =
            (uint16_t)(st->active_monster_count + 1);
        if ((int8_t)dk_combat_rec_state_22(rec) != 0) {
            if ((int8_t)dk_combat_rec_state_22(rec) < 5)
                dk_eng_FUN_1f9d_0ea9(st, rec);
            else if ((int8_t)dk_combat_rec_state_22(rec) < 9)
                dk_eng_FUN_1f9d_0fb6(st, rec);
        }
        switch ((int)dk_combat_rec_behaviour_196(rec)) {
        case 0:
        case 1:
        case 2:
        case 3:
        case 4:
        case 5:
            dk_eng_FUN_1f9d_2b6c(st, rec);
            break;
        case 6:
        case 7:
        case 8:
            dk_eng_FUN_22db_113f(st);
            break;
        case 9:
            break;
        case 10:
        case 11:
        case 12:
        case 13:
            dk_eng_FUN_1f9d_2b03(st, rec);
            break;
        case 14:
        case 15:
        case 16:
            dk_eng_FUN_1f9d_059f(st, rec);
            break;
        default:
            break;
        }
        if ((int8_t)dk_combat_rec_state_22(rec) > 9 &&
            rec->class_mask_monster != st->ui_char_flag)
            dk_eng_FUN_1f9d_06f1(st, rec);
    }
}

/* 1f9d:3114 -- monster bounds query: fills four out values.
 * Ported from decompiled/recovered_functions.c.  The 2d60 call
 * takes FOUR out-pointers (verified by disassembly; renderer.h
 * says three). */
void dk_eng_FUN_1f9d_3114(dk_engine_state_t *st, int idx, int *out1,
                          int *out2, int *out3, int *out4)
{
    dk_char_record_t *rec;

    /* idx comes from the renderer's sort flags (low 12 bits);
     * only 0..3 name a monster record. */
    if (idx < 0 || idx > 3) {
        *out1 = 0;
        *out2 = 0;
        *out3 = 0;
        *out4 = 0;
        return;
    }
    rec = &st->monster_records[idx];

    dk_eng_FUN_1f9d_129c(st, rec);
    switch ((int)dk_combat_rec_behaviour_196(rec)) {
    case 0:
    case 1:
    case 2:
    case 3:
    case 4:
    case 5:
        dk_eng_FUN_1f9d_2d60(st, rec, out1, out2, out3, out4);
        break;
    case 6:
    case 7:
    case 8:
        *out1 = 0;
        *out2 = 0;
        *out3 = 0;
        *out4 = 0;
        dk_eng_FUN_22db_146d(st);
        break;
    case 9:
        break;
    case 10:
    case 11:
    case 12:
    case 13:
        *out1 = 0;
        *out2 = 0;
        *out3 = 0;
        *out4 = 0;
        dk_eng_FUN_1f9d_2f03(st, rec);
        break;
    case 14:
    case 15:
    case 16:
        *out1 = 0;
        *out2 = 0;
        *out3 = 0;
        *out4 = 0;
        dk_eng_FUN_1f9d_020e(st, rec);
        break;
    default:
        break;
    }
    if (dk_combat_rec_state_22(rec) == 1)
        dk_eng_FUN_1f9d_2fe9(st, rec);
    if ((int)st->unk_598e == idx)
        dk_eng_FUN_22db_069d(st, rec);
}

/* 1f9d:3241 -- can this monster reach `other`? (returns 0/1).
 * The kind argument Ghidra shows on 0505/04d3 is phantom; both
 * take a single record pointer. */
uint16_t dk_eng_FUN_1f9d_3241(dk_engine_state_t *st, dk_char_record_t *rec,
                             dk_char_record_t *other)
{
    if (((other->effect_flags & 2u) == 0) ||
        ((other->effect_flags & 0x100u) != 0)) {
        int kind = (int)dk_combat_rec_kind_197(rec);

        if (kind != 0x1D && kind != 0x1E && kind != 0x21) {
            if (dk_eng_FUN_1a4a_0505(st, rec) +
                    dk_eng_FUN_1a4a_04d3(st, rec) <
                0x1F)
                return 0;
        }
    }
    return 1;
}

/* 1f9d:32ba -- is this monster in range of the party? (0/1).
 * The effect test is the HIGH word bit 0x8000 (0x80000000u). */
uint16_t dk_eng_FUN_1f9d_32ba(dk_engine_state_t *st, dk_char_record_t *rec)
{
    int kind = (int)dk_combat_rec_kind_197(rec);

    if (((rec->effect_flags & 0x80000000u) != 0) && kind != 0x1D &&
        kind != 0x1E && kind != 0x21) {
        if (dk_eng_FUN_1a4a_0505(st, rec) +
                dk_eng_FUN_1a4a_04d3(st, rec) <
            0x1F)
            return 0;
    }
    return 1;
}

/* 1f9d:331d -- is `other` visible to this monster? (0/1). */
uint16_t dk_eng_FUN_1f9d_331d(dk_engine_state_t *st, dk_char_record_t *rec,
                             dk_char_record_t *other)
{
    if ((other->effect_flags & 0x800u) != 0) {
        if (dk_eng_FUN_1a4a_0505(st, rec) +
                dk_eng_FUN_1a4a_04d3(st, rec) <
            0x1F)
            return 0;
    }
    return 1;
}

/* ------------------------------------------------------------------ */
/* 22db: travel-monster functions.                                      */
/* ------------------------------------------------------------------ */

/* The current travel monster (unk_5994), or NULL when it does not
 * resolve to a DGROUP record. */
static dk_char_record_t *combat_current_monster(dk_engine_state_t *st)
{
    return dk_eng_char_record(st, st->unk_5994);
}

/* 22db:069d -- lightning/effect step for the current travel
 * monster.  Re-recovered from disassembly (Ghidra shows four
 * phantom parameters; the real signature is one record pointer).
 * The 0256 push sequence carries the trailing args (8 and 1)
 * early, giving params (x1, y1, x2, y2, random(2)+1, 1, 8). */
void dk_eng_FUN_22db_069d(dk_engine_state_t *st, dk_char_record_t *rec)
{
    int idx;

    if (rec->hp_cur == 0)
        return;
    idx = (int)st->unk_58bc - 1;
    if (idx < 0 || idx > 7)
        return;
    switch (idx) {
    case 0:
        dk_eng_FUN_1e21_04e9(st, rec, 0);
        break;
    case 1:
        dk_eng_FUN_1e21_04e9(st, rec, 1);
        break;
    case 2:
        dk_eng_FUN_1e21_0605(st, rec);
        break;
    case 3:
    case 4:
    case 6:
        break;
    case 5:
        dk_eng_FUN_1e21_0256(st, (int)st->unk_580a, (int)st->unk_580c,
                             (int)st->unk_5802, (int)st->unk_5806,
                             dk_combat_random(2) + 1, 1, 8);
        st->unk_580a = st->unk_5802;
        st->unk_580c = st->unk_5806;
        dk_eng_FUN_22db_053c(st, rec);
        break;
    case 7:
        dk_eng_FUN_1e21_0a4c(st, (int)st->unk_580a, (int)st->unk_580c,
                             (int)st->unk_5802, (int)st->unk_5806);
        if (st->unk_18d8 == 0) {
            /* Same tail as case 5. */
            dk_eng_FUN_1e21_0256(st, (int)st->unk_580a,
                                 (int)st->unk_580c, (int)st->unk_5802,
                                 (int)st->unk_5806,
                                 dk_combat_random(2) + 1, 1, 8);
            st->unk_580a = st->unk_5802;
            st->unk_580c = st->unk_5806;
            dk_eng_FUN_22db_053c(st, rec);
        } else {
            st->unk_18d8 = (uint16_t)(st->unk_18d8 - 1);
        }
        break;
    }
}

/* 22db:0771 -- reset the current travel monster's sprite box. */
void dk_eng_FUN_22db_0771(dk_engine_state_t *st)
{
    dk_char_record_t *rec = combat_current_monster(st);

    if (rec == NULL)
        return;
    rec->sprite_x = 0x80;
    rec->sprite_y = 2;
    rec->unk_32[2] = 1;
    rec->unk_32[3] = 1;
}

/* 22db:07eb -- set up a travel monster.  The 5965/5975 formula is
 * byte = (char)(((i+1) * (ret >> 4)) >> 1) where ret is the
 * 2d8c:0004 return.  The first 040b call's return is stored in
 * unk_5814 (22db:11cf blits from it) and kept as the second
 * call's out.  Heap destinations resolve through the renderer's
 * blob registry (28f9:0009 adopts the monster heap). */
void dk_eng_FUN_22db_07eb(dk_engine_state_t *st, dk_char_record_t *rec,
                          int param_2, int param_3)
{
    dk_farptr_t data_fp;
    const uint8_t *data;
    uint8_t *out;
    uint8_t *loaded;
    int local_c;
    int i;

    st->unk_5876 = 2;
    st->unk_58b8 = 0xFFFF;
    st->unk_1956 = (uint16_t)param_2;
    st->unk_599a = 0;
    st->unk_5994 = combat_rec_farptr(st, rec);
    dk_combat_set_rec_flag_50(rec, rec->hp_cur);
    dk_combat_set_rec_cnt_199(rec, 0);
    dk_combat_set_rec_frame_3e(rec, 0);
    dk_combat_set_rec_step_198(rec, 1);
    st->unk_5802 = 0xC0;
    st->unk_5806 = 0x7D;
    st->unk_598e = 0xFFFF;
    st->unk_58ba = 0;
    st->unk_580e = 1;
    st->unk_5810 = 1;
    st->unk_5808 = 0;
    st->unk_5804 = 0;
    dk_combat_set_rec_flags_194(rec, 0);
    st->unk_5820 = 0;
    st->unk_59ac = dk_combat_rec_behaviour_196(rec);
    local_c = 0x19;
    if (st->unk_59ac == 8)
        local_c = 0x4B;
    if (st->unk_59ac == 6) {
        dk_combat_set_rec_cnt_199(rec, 0x28);
        st->unk_59ac = 7;
    }
    for (i = 0; i < 0x10; i++) {
        dk_eng_dgroup_set_u16(st, (uint16_t)(0x5878 + i * 2),
                              (uint16_t)(param_3 + 0x40));
        dk_eng_dgroup_set_u16(st, (uint16_t)(0x5898 + i * 2),
                              (uint16_t)local_c);
    }
    dk_eng_FUN_1f9d_129c(st, rec);
    st->unk_581c = st->unk_599e;
    data_fp = st->heap_buffer_ptr;
    data = dk_eng_resolve_farptr_c(st, data_fp);
    out = dk_eng_resolve_farptr(st, st->unk_581c);
    /* Real remaining lengths for 040b -- the monster
     * heap blob's registered length, or the DGROUP allocation
     * bound for a DGROUP-resident table; unknown room is 0 and
     * 040b fails closed instead of assuming 64 KiB. */
    {
        size_t data_len = dk_eng_renderer_blob_remaining(data_fp);
        size_t out_len = dk_eng_renderer_blob_remaining(st->unk_581c);
        size_t used;
        if (data_len == 0 && data_fp.segment == DK_DGROUP_SEG &&
            (size_t)data_fp.offset < sizeof(*st))
            data_len = sizeof(*st) - (size_t)data_fp.offset;
        if (out_len == 0 && st->unk_581c.segment == DK_DGROUP_SEG &&
            (size_t)st->unk_581c.offset < sizeof(*st))
            out_len = sizeof(*st) - (size_t)st->unk_581c.offset;
        loaded = dk_eng_FUN_1055_040b(st, 3, data, data_len, out,
                                      out_len);
        st->unk_5814 = st->unk_581c;
        if (out != NULL && loaded != NULL && loaded >= out)
            st->unk_5814.offset = (uint16_t)(
                st->unk_581c.offset +
                (uint16_t)(loaded - out));
        used = (out != NULL && loaded != NULL && loaded >= out &&
                (size_t)(loaded - out) <= out_len)
                   ? (size_t)(loaded - out)
                   : out_len;
        (void)dk_eng_FUN_1055_040b(st, 0, data, data_len, loaded,
                                   out_len - used);
    }
    {
        int ret = dk_eng_FUN_2d8c_0004(
            st, 3, st->heap_buffer_ptr);

        for (i = 0; i < 0x10; i++)
            st->unk_5965[i] = (uint8_t)(((i + 1) * (ret >> 4)) >> 1);
    }
    {
        int ret = dk_eng_FUN_2d8c_0004(
            st, 0, st->heap_buffer_ptr);

        for (i = 0; i < 0x10; i++)
            st->unk_5975[i] = (uint8_t)(((i + 1) * (ret >> 4)) >> 1);
    }
    dk_eng_FUN_22db_0771(st);
    dk_eng_FUN_22db_033f(st);
}

/* 22db:0c18 -- pick a party member for the travel monster to
 * chase, and record the target point in unk_5802/5806. */
int dk_eng_FUN_22db_0c18(dk_engine_state_t *st, dk_char_record_t *rec)
{
    if (dk_eng_FUN_1f9d_32ba(st, rec) != 0) {
        int list[4];
        int count = 0;
        int i;

        for (i = 0; i < 4; i++) {
            dk_char_record_t *party = &st->party_records[i];

            if (party->hp_cur != 0 &&
                party->class_mask_monster == rec->class_mask_monster &&
                dk_eng_FUN_1f9d_3241(st, rec, party) != 0 &&
                dk_eng_FUN_1f9d_331d(st, rec, party) != 0) {
                list[count] = i;
                count++;
            }
        }
        if (count != 0) {
            int pick = list[dk_combat_random(count)];
            dk_char_record_t *party = &st->party_records[pick];

            st->unk_5802 = (uint16_t)((int)party->sprite_x + 0x40);
            st->unk_5806 = (uint16_t)((int)party->sprite_y + 3);
            return pick;
        }
    }
    return -1;
}

/* 22db:0d11 -- travel-monster target tick.  The flags test is a
 * 16-bit word compare (verified by disassembly -- cmpw -- not
 * the decompiler's 32-bit read). */
void dk_eng_FUN_22db_0d11(dk_engine_state_t *st)
{
    dk_char_record_t *rec = combat_current_monster(st);

    if (rec == NULL)
        return;
    if (dk_combat_rec_flags_194(rec) == 0) {
        if (st->unk_598e == 0xFFFF) {
            int i = dk_eng_FUN_22db_0c18(st, rec);

            if (i != -1) {
                dk_combat_set_rec_flags_194(rec, 1);
                st->unk_5806 = (uint16_t)(st->unk_5806 - 5);
            }
        }
    } else {
        if (dk_combat_random(10) == 0)
            dk_combat_set_rec_flags_194(rec, 0);
    }
}

/* 22db:0d6e -- clear the travel monster. */
void dk_eng_FUN_22db_0d6e(dk_engine_state_t *st)
{
    dk_char_record_t *rec = combat_current_monster(st);

    st->unk_1956 = 0xFFFF;
    if (rec != NULL)
        dk_eng_FUN_1f9d_06f1(st, rec);
    dk_eng_FUN_1f9d_1201(st);
}

/* ------------------------------------------------------------------ */
/* 22db alternate entries: 098c / 113f / 146d and their   */
/* uninventoried sub-entries 078a / 0a1b / 0dfc / 0ed1 / 11cf,       */
/* recovered from disassembly (logs/objdump_engine.txt).  All take   */
/* no original arguments (11cf/0a1b take one) and operate on the     */
/* current travel monster at DS:0x5994, not on a loop record.        */
/* DS:0x5876 and DS:0x58BA are byte fields in u16 storage: byte      */
/* writes preserve the high byte, reads are signed-byte.             */
/* ------------------------------------------------------------------ */

static int8_t combat_byte_5876(const dk_engine_state_t *st)
{
    return (int8_t)(st->unk_5876 & 0xFFu);
}

static int8_t combat_byte_58ba(const dk_engine_state_t *st)
{
    return (int8_t)(st->unk_58ba & 0xFFu);
}

static void combat_set_byte_5876(dk_engine_state_t *st, uint8_t v)
{
    st->unk_5876 = (uint16_t)((st->unk_5876 & 0xFF00u) | v);
}

static void combat_set_byte_58ba(dk_engine_state_t *st, uint8_t v)
{
    st->unk_58ba = (uint16_t)((st->unk_58ba & 0xFF00u) | v);
}

/* 22db:098c -- frame step.  The reset block at 0a04 is dead:
 * cmpb $0,frame / jae is always taken (unsigned). */
void dk_eng_FUN_22db_098c(dk_engine_state_t *st)
{
    dk_char_record_t *rec = combat_current_monster(st);

    if (rec == NULL)
        return;
    if (st->unk_5820 != 1) {
        dk_combat_set_rec_frame_3e(rec, 0);
        return;
    }
    if (dk_combat_rec_step_198(rec) == 0 && dk_combat_random(0x14) == 0)
        dk_combat_set_rec_step_198(rec, 1);
    if (dk_combat_rec_step_198(rec) == 0)
        return;
    if (dk_combat_random(3) == 0)
        dk_combat_set_rec_frame_3e(
            rec, (uint8_t)(dk_combat_rec_frame_3e(rec) +
                           (uint8_t)dk_combat_rec_step_198(rec)));
    if (dk_combat_rec_frame_3e(rec) > 2) {
        dk_combat_set_rec_frame_3e(rec, 2);
        dk_combat_set_rec_step_198(rec, -1);
    }
}

/* 22db:078a -- place the sprite box from the trail head
 * (unk_5896/unk_58b6), or reset it via 0771 when out of range. */
static void combat_22db_078a(dk_engine_state_t *st)
{
    dk_char_record_t *rec = combat_current_monster(st);
    int16_t si = (int16_t)((int16_t)st->unk_5896 - 0x40);
    int16_t di = (int16_t)st->unk_58b6;

    if ((int16_t)(si - 0x10) < 0 || (int16_t)(si + 0x10) > 0xFF ||
        (int16_t)(di - 0x20) < 0 || di > 0x80) {
        dk_eng_FUN_22db_0771(st);
        return;
    }
    if (rec == NULL)
        return;
    rec->sprite_x = (uint8_t)si;
    rec->sprite_y = (uint8_t)di;
    rec->unk_32[2] = 0x10;
    rec->unk_32[3] = 0x20;
}

/* 22db:0a1b -- shift the 16-word trail arrays at DS:0x5878 and
 * DS:0x5898: left when the long argument is 0, right otherwise.
 * The vacated end entry keeps its old value. */
static void combat_22db_0a1b(dk_engine_state_t *st, int flag)
{
    int i;

    if (flag == 0) {
        for (i = 1; i < 16; i++) {
            dk_eng_dgroup_set_u16(
                st, (uint16_t)(0x5878 + (i - 1) * 2),
                dk_eng_dgroup_u16(st, (uint16_t)(0x5878 + i * 2)));
            dk_eng_dgroup_set_u16(
                st, (uint16_t)(0x5898 + (i - 1) * 2),
                dk_eng_dgroup_u16(st, (uint16_t)(0x5898 + i * 2)));
        }
    } else {
        for (i = 15; i >= 1; i--) {
            dk_eng_dgroup_set_u16(
                st, (uint16_t)(0x5878 + i * 2),
                dk_eng_dgroup_u16(st,
                                  (uint16_t)(0x5878 + (i - 1) * 2)));
            dk_eng_dgroup_set_u16(
                st, (uint16_t)(0x5898 + i * 2),
                dk_eng_dgroup_u16(st,
                                  (uint16_t)(0x5898 + (i - 1) * 2)));
        }
    }
}

/* 22db:0dfc -- travel-monster state machine step.  Switch on
 * unk_5820, jump table at CS:0x0E12 = [0E1E,0E30,0E9D,0E9D,0E96,
 * 0E7D]; >5 goes straight to the tail at 0E9D. */
static void combat_22db_0dfc(dk_engine_state_t *st)
{
    dk_char_record_t *rec = combat_current_monster(st);

    if (rec == NULL)
        return;
    switch (st->unk_5820) {
    case 0:
        if ((st->unk_58ba & 0xFFu) == 0x35)
            st->unk_5820 = 1;
        break;
    case 1:
        if (dk_eng_FUN_1f9d_3385(st, rec) == 0)
            break;
        if (rec->hp_cur < (uint8_t)(rec->hp_max >> 2)) {
            if (dk_combat_random(0x32) == 0) {
                st->unk_5820 = 2;
                break;
            }
        }
        if (dk_combat_random(500) == 0)
            st->unk_5820 = 2;
        break;
    case 4:
        if ((st->unk_58ba & 0xFFu) == 0)
            dk_eng_FUN_22db_0d6e(st);
        break;
    case 5:
        dk_eng_FUN_22db_0771(st);
        dk_eng_FUN_22db_0d8a(st);
        st->unk_599a = (uint16_t)(st->unk_599a + 1);
        if ((int16_t)st->unk_599a > 0x19)
            dk_eng_FUN_22db_0d6e(st);
        break;
    default:
        break;
    }
    /* Tail 0E9D.  rec may have been despawned by 0d6e; the
     * original still reads it, and so does the port. */
    if (rec->unk_50 == rec->hp_cur)
        return;
    if (st->unk_5820 != 1)
        return;
    if (st->unk_5964 == 0)
        dk_eng_FUN_22db_0283(st);
    if (rec->hp_cur == 0)
        return;
    rec->unk_50 = rec->hp_cur;
}

/* 22db:0ed1 -- trail movement step.  The block at 1006..1050
 * (0b8c call and its branches) is unreachable: no jump-table
 * entry or jump reaches it, and the case blocks jump over it
 * to the tail at 1057.  It is not implemented. */
static void combat_22db_0ed1(dk_engine_state_t *st)
{
    dk_char_record_t *rec = combat_current_monster(st);
    int flag;
    uint16_t ux, uy;
    int16_t c, a, local_8, local_6, ax, dx;

    if (rec == NULL)
        return;
    flag = dk_eng_FUN_1f9d_3363(st, rec) ^ 1;
    combat_22db_0a1b(st, flag);
    if (flag == 0)
        dk_eng_FUN_22db_016e(st, &ux, &uy);
    else
        dk_eng_FUN_22db_019c(st, &ux, &uy);
    c = (int16_t)ux;
    a = (int16_t)uy;
    local_8 = 0;
    if (st->unk_5820 == 0)
        local_8 = 1;
    if (st->unk_5820 == 4)
        local_8 = -1;
    ax = (int16_t)(dk_combat_random(0x3F) + (int16_t)st->unk_5802 -
                   0x40);
    if (ax > c)
        st->unk_580e = (uint16_t)(dk_combat_random(2) + 1);
    dx = (int16_t)((int16_t)st->unk_5802 + 0x40 -
                   dk_combat_random(0x3F));
    if (dx < c)
        st->unk_580e = (uint16_t)(-(dk_combat_random(2) + 1));
    combat_set_byte_58ba(
        st, (uint8_t)((st->unk_58ba & 0xFFu) + (uint8_t)local_8));
    st->unk_5812 = (uint16_t)((int)combat_byte_58ba(st) + 0x44 -
                              (int)combat_byte_5876(st));
    if (st->unk_59ac == 7 && st->unk_5820 <= 4) {
        /* Jump table CS:0x0FCA = [0FFB,0FD4,0FDA,0FED,0FFB]. */
        switch (st->unk_5820) {
        case 1:
            combat_22db_078a(st);
            dk_eng_FUN_22db_0ae4(st, a);
            break;
        case 2:
            dk_eng_FUN_22db_0771(st);
            if (a <= -10)
                st->unk_5820 = 3;
            else
                st->unk_5810 = 0xFFFF;
            break;
        case 3:
            if (a >= 0x28)
                st->unk_5820 = 4;
            else
                st->unk_5810 = 1;
            break;
        default: /* 0 and 4 */
            dk_eng_FUN_22db_0ae4(st, a);
            break;
        }
    }
    /* Tail 1057. */
    st->unk_5804 = (uint16_t)((int16_t)st->unk_5804 +
                              (int16_t)st->unk_580e);
    local_6 = (int16_t)(combat_byte_5876(st) / 3);
    if ((int16_t)st->unk_5804 > local_6)
        st->unk_5804 = (uint16_t)local_6;
    if ((int16_t)-local_6 > (int16_t)st->unk_5804)
        st->unk_5804 = (uint16_t)-local_6;
    st->unk_5808 = (uint16_t)((int16_t)st->unk_5808 +
                              (int16_t)st->unk_5810);
    if ((int16_t)st->unk_5808 > 5)
        st->unk_5808 = 5;
    if ((int16_t)st->unk_5808 < -5)
        st->unk_5808 = (uint16_t)-5;
    a = (int16_t)(a + (int16_t)st->unk_5808);
    if (a > (int16_t)st->unk_5812)
        a = (int16_t)st->unk_5812;
    ax = (int16_t)st->unk_5804;
    c = (int16_t)(c + ax);
    if (st->unk_5820 < 2) {
        if (c < 0x46) {
            c = 0x46;
            st->unk_5804 = (uint16_t)-ax;
        }
        if (c > 0x139) {
            c = 0x139;
            st->unk_5804 = (uint16_t)(-(int16_t)st->unk_5804);
        }
    }
    if (combat_byte_58ba(st) > 0x35)
        combat_set_byte_58ba(st, 0x35);
    if (combat_byte_58ba(st) < 0)
        combat_set_byte_58ba(st, 0);
    if (flag == 0)
        dk_eng_FUN_22db_0185(st, c, a);
    else
        dk_eng_FUN_22db_01b3(st, c, a);
    combat_set_byte_5876(
        st, (uint8_t)((combat_byte_58ba(st) >> 2) + 2));
}

/* 22db:113f -- state step (0dfc), movement (0d11/0ed1/01ca)
 * unless state 5 or the 3385 gate is clear, then a random
 * behaviour dispatch (05d7) in state 1. */
void dk_eng_FUN_22db_113f(dk_engine_state_t *st)
{
    dk_char_record_t *rec = combat_current_monster(st);

    if (rec == NULL)
        return;
    combat_22db_0dfc(st);
    if (st->unk_5820 != 5 && dk_eng_FUN_1f9d_3385(st, rec) != 0) {
        dk_eng_FUN_22db_0d11(st);
        combat_22db_0ed1(st);
        dk_eng_FUN_22db_01ca(st);
    }
    if (st->unk_5820 != 1)
        return;
    if (dk_eng_FUN_1f9d_3385(st, rec) == 0)
        return;
    if (dk_eng_FUN_1f9d_3363(st, rec) == 0)
        return;
    if (dk_combat_random(10) != 0)
        return;
    if (dk_combat_rec_frame_3e(rec) != 0)
        return;
    if (dk_combat_rec_flags_194(rec) == 0)
        return;
    if (st->unk_598e != 0xFFFF)
        return;
    dk_eng_FUN_22db_05d7(st, rec);
}

/* 22db:11cf -- draw trail column 15: shadow lines when the
 * scale byte unk_5876 > 5, then (flag nonzero only) blit the
 * sprite from unk_5814 (scale < 15) or the heap buffer. */
static void combat_22db_11cf(dk_engine_state_t *st, int flag)
{
    dk_char_record_t *rec = combat_current_monster(st);
    int8_t scale = combat_byte_5876(st);
    int16_t local_4 = (int8_t)((const uint8_t *)st)[0x5975 + scale];
    int16_t di = (int16_t)st->unk_5896;
    int16_t local_2 = (int16_t)st->unk_58b6;

    if (scale > 5) {
        int16_t dx = (int16_t)(0x80 - (int16_t)(local_2 + 0x20));
        uint16_t prod;
        int16_t si;

        dx = (int16_t)(dx >> 3);
        prod = (uint16_t)((uint16_t)(scale - dx) *
                          (uint16_t)local_4);
        si = (int16_t)((int16_t)prod >> 4);
        if (si >= 0) {
            dk_eng_FUN_2cf6_0238((int16_t)(di - si),
                                 combat_byte_58ba(st) + 0x33,
                                 (int16_t)(di + si), 0);
            si = (int16_t)(si - 3);
            if (si >= 0) {
                dk_eng_FUN_2cf6_0238((int16_t)(di - si),
                                     combat_byte_58ba(st) + 0x32,
                                     (int16_t)(di + si), 0);
                dk_eng_FUN_2cf6_0238((int16_t)(di - si),
                                     combat_byte_58ba(st) + 0x34,
                                     (int16_t)(di + si), 0);
            }
        }
    }
    if (flag == 0)
        return;
    if (scale < 15) {
        dk_eng_FUN_2ca0_0190(scale, (int16_t)(di - local_4),
                             (int16_t)(scale + local_2 - 15),
                             st->frame_buffer_ptr, st->unk_5814);
    } else if (rec != NULL) {
        dk_eng_FUN_2ca0_0190(dk_combat_rec_frame_3e(rec),
                             (int16_t)(di - local_4),
                             (int16_t)(scale + local_2 - 15),
                             st->frame_buffer_ptr,
                             st->heap_buffer_ptr);
    }
}

/* 22db:146d -- draw step: rain columns (142f) and trail column
 * (11cf) in state-dependent order, scatter overlay (035b),
 * sprite flashes (0086), and the 28f9:0255 no-op at frame 2. */
void dk_eng_FUN_22db_146d(dk_engine_state_t *st)
{
    dk_char_record_t *rec = combat_current_monster(st);

    if (st->unk_598e != 0xFFFF && rec != NULL)
        dk_combat_set_rec_frame_3e(rec, 0);
    if (st->unk_5820 < 3 || st->unk_5820 >= 5) {
        dk_eng_FUN_22db_142f(st, 0);
        combat_22db_11cf(st, 1);
    } else {
        combat_22db_11cf(st, 0);
        dk_eng_FUN_22db_142f(st, 1);
    }
    if (st->unk_5964 == 1)
        dk_eng_FUN_22db_035b(st);
    if (st->unk_58b8 != 0xFFFF)
        dk_eng_FUN_22db_0086(st);
    if (rec != NULL && dk_combat_rec_frame_3e(rec) == 2)
        dk_sound_stub_0255();
}
