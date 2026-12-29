/*
 * combat.c -- Drakkhen engine combat subsystem ().
 *
 * Movement / hit-testing (191b), the party tick (1564), damage
 * (1a4a:0646), loot / XP / attacks (1c82) and the knockback tick
 * (1e21:0bd7).  Monster functions live in combat_monsters.c.
 *
 * Every function carries its original segment:offset in a comment.
 * DGROUP is touched only through the dk_engine_state_t fields
 * (passed as `st`) and the dk_combat_* accessors in combat.h.
 * RNG comes from dk_lcg_rand() via dk_combat_random(); the engine
 * never seeds its RNG.
 */

#include "combat.h"
#include "renderer/renderer.h" /* target swap for 6766 draws */
#include "spells/spells.h" /* dk_eng_spell_record: hidden slots 24..33 */ /* target swap for 6766 draws */
#include "drakkhen/qol_inventory.h"
#include "drakkhen/qol_settings.h"
#include "drakkhen/qol_help.h"
#include "drakkhen/qol_log.h"

/* Show a message-table entry for a character (name-prefixed):
 * "<name> <msg>" with the given dialogue code (spells.c pattern). */
static void combat_msg_for(dk_engine_state_t *st, dk_char_record_t *rec,
                           int idx, int code)
{
    dk_eng_FUN_1a4a_03c7(st, rec, dk_combat_msg_string(st, idx), code);
}

/* ------------------------------------------------------------------ */
/* Segment 191b -- movement and hit-testing.                           */
/* ------------------------------------------------------------------ */

/* 191b:0000 -- hit-test at a point for record `rec`: the test rect
 * is built from the direction tables, then 11a8 is called.  On a
 * monster hit (0x2000) with a 1-in-100 roll the monster is knocked
 * to a free spot; on a party hit (0x1000) from a monster caller the
 * record attacks that party member. */
unsigned int dk_eng_FUN_191b_0000(dk_engine_state_t *st,
                                  dk_char_record_t *rec,
                                  uint16_t faction, int dir, int c)
{
    int x;
    int y;
    int hw;
    int hh;
    int hit;

    /* dir is a door/zone index 0..7 (room - 1, or the flags low
     * byte); a corrupt value would read past the direction
     * tables.  No hit, as for a blocked test. */
    if (dir < 0 || dir > 7)
        return 0;
    x = (int)st->unk_1b1e[2 + dir];  /* dir_table_x (DS:0x1B20) */
    y = (int)st->unk_1b1e[10 + dir]; /* dir_table_y (DS:0x1B28) */
    hw = dk_combat_rec_half_w(rec);
    hh = dk_combat_rec_half_h(rec);

    if (dir == 0)
        x -= hw;
    else if (dir == 4)
        x += hw;
    else if (dir < 5)
        y = 0x7F;
    else
        y = (int)dk_eng_FUN_1a4a_07e4(st, faction) + hh;
    hit = dk_eng_FUN_191b_11a8(st, x - hw, y - hh, x + hw, y, c, faction);
    if (hit != 0) {
        if (((hit & 0x1000) == 0) || c < 4) {
            if (((hit & 0x2000) != 0) && c < 4 &&
                dk_combat_random(100) == 0) {
                dk_char_record_t *mon = &st->monster_records[hit & 0xFF];
                mon->sprite_y = 0;
                {
                    int tries = 0;
                    while ((dk_eng_FUN_1f9d_0ba3(
                                st, mon, (hit & 0xFF) + 4) & 0xFF) == 0 &&
                           ++tries < 100000)
                        ; /* Original hangs if arena full */
                }
            }
        } else {
            dk_eng_attack(st, rec, &st->party_records[hit & 0xFF]);
        }
    }
    return (unsigned int)hit;
}

/* 191b:0131 -- collision response, case A: retarget the mover from
 * the scratch rect (DAT_676C) and the mover's divisor.  The switch
 * is on (rect[0] - 1); the untouched coordinate keeps the mover's
 * current position. */
void dk_eng_FUN_191b_0131(dk_engine_state_t *st, dk_char_record_t *rec,
                          dk_eng_mover_t *mover, const int16_t *rect)
{
    int sx = (int8_t)mover->sx;
    int sy = (int8_t)mover->sy;
    int hw = dk_combat_rec_half_w(rec);
    int hh = dk_combat_rec_half_h(rec);
    int divisor = mover->divisor;
    int w_left = rect[1] - hw - divisor;
    int w_right = rect[3] + hw + divisor;
    int w_top = rect[2] - divisor;
    int w_bottom = rect[4] + hh + divisor;
    int si = mover->cur_x;
    int di = mover->cur_y;

    (void)st;
    switch (rect[0] - 1) {
    case 0:
        si = (sx <= 0) ? w_left : w_right;
        break;
    case 1:
        di = (sy <= 0) ? w_top : w_bottom;
        break;
    case 2:
        si = (sx >= 0) ? w_right : w_left;
        break;
    case 3:
        di = (sy >= 0) ? w_bottom : w_top;
        break;
    default:
        break;
    }
    mover->tgt_x = (uint16_t)si;
    mover->tgt_y = (uint16_t)di;
}

/* 191b:0209 -- nudge the mover target +-5 by the slot-state
 * direction byte (1: y+=5; 2: x-=5; 3: y-=5; 4: x+=5). */
void dk_eng_FUN_191b_0209(dk_engine_state_t *st, dk_eng_mover_t *mover,
                          const uint8_t *state)
{
    uint16_t x = mover->cur_x;
    uint16_t y = mover->cur_y;

    (void)st;
    switch (state[0]) {
    case 1:
        y = (uint16_t)(y + 5);
        break;
    case 2:
        x = (uint16_t)(x - 5);
        break;
    case 3:
        y = (uint16_t)(y - 5);
        break;
    case 4:
        x = (uint16_t)(x + 5);
        break;
    default:
        break;
    }
    mover->tgt_x = x;
    mover->tgt_y = y;
}

/* 191b:026a -- retarget the mover along a wall: for a vertical
 * collision (rect[0] in {1, 3}) the target y stays and the target x
 * moves to a rect edge; otherwise the target x stays and the target
 * y moves to a rect edge. */
void dk_eng_FUN_191b_026a(dk_engine_state_t *st, dk_char_record_t *rec,
                          dk_eng_mover_t *mover, const int16_t *rect)
{
    int divisor = mover->divisor;
    int hw = dk_combat_rec_half_w(rec);
    int hh = dk_combat_rec_half_h(rec);

    (void)st;
    if (rect[0] == 1 || rect[0] == 3) {
        mover->tgt_y = (uint16_t)mover->cur_y;
        mover->tgt_x = (uint16_t)((dk_combat_rec_dir_3c(rec) == 2)
                                      ? rect[3] + hw + divisor
                                      : (rect[1] - hw) - divisor);
    } else {
        mover->tgt_x = (uint16_t)mover->cur_x;
        mover->tgt_y = (uint16_t)((dk_combat_rec_dir_3c(rec) == 1)
                                      ? rect[2] - divisor
                                      : rect[4] + hh + divisor);
    }
}

/* 191b:0322 -- slide the mover target by the collision code: the
 * target starts at the current position and is nudged by `code` or
 * by the slot state's previous collision code. */
void dk_eng_FUN_191b_0322(dk_engine_state_t *st, dk_eng_mover_t *mover,
                          const uint8_t *state, int code)
{
    int dir = state[0];
    int x = mover->cur_x;
    int y = mover->cur_y;

    (void)st;
    if (code == 1 || dir == 1)
        y += 2;
    if (code == 3 || dir == 3)
        y -= 2;
    if (code == 4 || dir == 4) {
        x += 0x10;
        y += (mover->cur_y < y) ? 10 : -10;
    }
    if (code == 2 || dir == 2) {
        x -= 0x10;
        y += (mover->cur_y < y) ? 10 : -10;
    }
    if (dir == 4)
        x += 2;
    if (dir == 2)
        x -= 2;
    mover->tgt_x = (uint16_t)x;
    mover->tgt_y = (uint16_t)y;
}

/* 191b:03e9 -- collision response, case B: retarget the mover from
 * the scratch rect, dispatched on the slot state's collision code.
 * DIVERGENCE (see NOTES.md): the original leaves SI/DI in the
 * caller's registers for the cases that do not set them; the values
 * reaching here from the frame dispatcher are unobservable from C,
 * so they are initialised from the mover's current position (the
 * same initialisation 0131 uses) -- a case that sets neither
 * coordinate then writes the current position, a no-op. */
void dk_eng_FUN_191b_03e9(dk_engine_state_t *st, dk_char_record_t *rec,
                          dk_eng_mover_t *mover, const int16_t *rect,
                          const uint8_t *state)
{
    int hw = dk_combat_rec_half_w(rec);
    int hh = dk_combat_rec_half_h(rec);
    int divisor = mover->divisor;
    int w_left = rect[1] - hw - divisor;
    int w_right = rect[3] + hw + divisor;
    int w_top = rect[2] - divisor;
    int w_bottom = rect[4] + hh + divisor;
    int code = rect[0];
    int si = mover->cur_x;
    int di = mover->cur_y;

    (void)st;
    switch (state[0] - 1) {
    case 0:
        si = (code == 2) ? w_right : w_left;
        break;
    case 1:
        si = w_right;
        di = (code == 1) ? w_top : w_bottom;
        break;
    case 2:
        di = w_bottom;
        si = (code == 2) ? w_right : w_left;
        break;
    case 3:
        si = w_left;
        di = (code == 1) ? w_top : w_bottom;
        break;
    default:
        break;
    }
    mover->tgt_x = (uint16_t)si;
    mover->tgt_y = (uint16_t)di;
}

/* 191b:04b2 -- (re)initialise the mover's step state from its
 * target: |dx|/|dy| (byte-truncated), the dominant axis, the signed
 * steps (the divisor's low byte, signed by the delta) and the step
 * countdown (|dy|/divisor or |dx|/divisor).  NOTE: a divisor of 0
 * would divide by zero in the original too; it is 2 in practice
 * (set by 13c0) and no combat function changes it. */
void dk_eng_FUN_191b_04b2(dk_engine_state_t *st, dk_eng_mover_t *mover)
{
    int dx = (int)(int16_t)(mover->tgt_x - mover->cur_x);
    int dy = (int)(int16_t)(mover->tgt_y - mover->cur_y);
    uint8_t div_b = (uint8_t)mover->divisor;

    (void)st;
    mover->dx_abs = (uint8_t)dk_eng_FUN_1a4a_044c(st, dx);
    mover->dy_abs = (uint8_t)dk_eng_FUN_1a4a_044c(st, dy);
    mover->dominant = (mover->dy_abs < mover->dx_abs) ? 1 : 0;
    mover->sx = (int8_t)((dx < 1) ? -(int)div_b : (int)div_b);
    mover->sy = (int8_t)((dy < 1) ? -(int)div_b : (int)div_b);
    mover->accum = 0;
    /* Port guard: divisor 0 (corrupt/zeroed records) would FPE;
     * the original traps too.  Legit divisor is 2 (13c0). */
    if (mover->divisor == 0)
        mover->step = 0;
    else if (mover->dominant == 0)
        mover->step = (uint8_t)(mover->dy_abs / mover->divisor);
    else
        mover->step = (uint8_t)(mover->dx_abs / mover->divisor);
}

/* 191b:0572 -- one step along the x-dominant axis (Bresenham):
 * returns 2 when moving left, 4 when moving right. */
int dk_eng_FUN_191b_0572(dk_engine_state_t *st, dk_eng_mover_t *mover,
                         int *x_out, int *y_out)
{
    (void)st;
    mover->accum = (uint16_t)(mover->accum + mover->dy_abs);
    *x_out = (int)mover->sx + (int)mover->cur_x;
    *y_out = mover->cur_y;
    if (mover->dx_abs <= mover->accum) {
        mover->accum = (uint16_t)(mover->accum - mover->dx_abs);
        *y_out += mover->sy;
    }
    return (mover->sx < 1) ? 4 : 2;
}

/* 191b:05dd -- one step along the y-dominant axis (Bresenham):
 * returns 1 when moving up, 3 when moving down. */
int dk_eng_FUN_191b_05dd(dk_engine_state_t *st, dk_eng_mover_t *mover,
                         int *x_out, int *y_out)
{
    (void)st;
    mover->accum = (uint16_t)(mover->accum + mover->dx_abs);
    *x_out = mover->cur_x;
    *y_out = (int)mover->sy + (int)mover->cur_y;
    if (mover->dy_abs <= mover->accum) {
        mover->accum = (uint16_t)(mover->accum - mover->dy_abs);
        *x_out += mover->sx;
    }
    return (mover->sy < 1) ? 1 : 3;
}

/* 191b:064a -- clear one record's slot state (state byte 0, step 0). */
void dk_eng_FUN_191b_064a(dk_engine_state_t *st, dk_char_record_t *rec,
                          int idx)
{
    /* idx is a record index 0..7; a corrupt id byte would write
     * past the slot-state table (or through a NULL resolve). */
    if (idx >= 0 && idx <= 7)
        dk_combat_slot_state(st, idx)[1] = 0;
    dk_combat_mover(rec)->step = 0;
}

/* 191b:066d -- clear every party record's slot state. */
void dk_eng_FUN_191b_066d(dk_engine_state_t *st)
{
    int i;

    for (i = 0; i < 4; i++)
        dk_eng_FUN_191b_064a(st, &st->party_records[i], i);
}

/* 191b:06b2 -- move one step with collision handling.  The step
 * countdown is decremented, the step is taken (05dd/0572), and the
 * new position is hit-tested with 11a8.  On a clear path the mover
 * advances; on a blocked path the blocked counter grows, the
 * target-link bytes (+0x5F) are exchanged with the record hit, and
 * the collision response (0131/03e9/026a/0322) retargets the mover.
 * Returns the direction 1..4, or 0 when blocked outright (0x8000
 * hit with no +0x194 flags). */
uint16_t dk_eng_FUN_191b_06b2(dk_engine_state_t *st,
                              dk_eng_mover_t *mover, int idx,
                              dk_char_record_t *rec)
{
    uint8_t *entry = dk_combat_slot_state(st, idx);
    int x, y, dir, hit;

    mover->step = (uint8_t)(mover->step - 1);
    if (mover->dominant == 0)
        dir = dk_eng_FUN_191b_05dd(st, mover, &x, &y);
    else
        dir = dk_eng_FUN_191b_0572(st, mover, &x, &y);
    hit = dk_eng_FUN_191b_11a8(st, x - dk_combat_rec_half_w(rec),
                               y - dk_combat_rec_half_h(rec),
                               x + dk_combat_rec_half_w(rec), y, idx,
                               rec->class_mask_monster);
    st->spell_target_selector = (uint16_t)hit;
    if (hit == 0) {
        dk_combat_wr_u16(&entry[2], 0);
        mover->cur_x = (uint8_t)x;
        mover->cur_y = (uint8_t)y;
        if (entry[1] == 3)
            entry[1] = 0;
    } else {
        uint16_t counter =
            (uint16_t)(dk_combat_slot_counter(entry) + 1);

        dk_combat_wr_u16(&entry[2], counter);
        if (counter < 4) {
            if (((hit & 0x1000) != 0) && idx > 3) {
                dk_char_record_t *party =
                    &st->party_records[hit & 0x7F];

                dk_combat_set_rec_tgt_5f(party,
                                         (uint8_t)((idx - 4) | 0x80));
                dk_combat_set_rec_tgt_5f(rec,
                                         (uint8_t)((hit & 0x7F) | 0x80));
            }
            if (((hit & 0x2000) != 0) && idx < 4) {
                dk_char_record_t *mon =
                    &st->monster_records[hit & 0x7F];

                dk_combat_set_rec_tgt_5f(mon, (uint8_t)(idx | 0x80));
                dk_combat_set_rec_tgt_5f(rec,
                                         (uint8_t)((hit & 0x7F) | 0x80));
            }
            if (entry[1] == 0) {
                dk_combat_wr_u16(&entry[4], mover->tgt_x);
                dk_combat_wr_u16(&entry[6], mover->tgt_y);
            }
            if ((hit & 0x8000) != 0) {
                if (dk_combat_rec_flags_194(rec) == 0) {
                    entry[1] = 0;
                    mover->step = 0;
                    return 0;
                }
                dk_eng_FUN_191b_0322(st, mover, entry, hit & 0xFF);
                dk_eng_FUN_191b_04b2(st, mover);
                entry[1] = 2;
                return (uint16_t)dir;
            }
            {
                /* DAT_676C scratch rect: copy through the DGROUP
                 * word accessors rather than casting the packed
                 * state bytes to int16_t *. */
                int16_t rect[5];
                int i;

                for (i = 0; i < 5; i++)
                    rect[i] = dk_eng_dgroup_i16(
                        st, (uint16_t)(0x676C + i * 2));
                if (entry[1] == 1)
                    dk_eng_FUN_191b_03e9(st, rec, mover, rect, entry);
                else if (entry[1] == 3)
                    dk_eng_FUN_191b_026a(st, rec, mover, rect);
                else
                    dk_eng_FUN_191b_0131(st, rec, mover, rect);
                entry[1] = 1;
                entry[0] = (uint8_t)rect[0];
            }
        } else {
            dk_combat_wr_u16(&entry[2], 0);
            mover->tgt_x =
                (uint16_t)(dk_combat_random(11) + mover->cur_x - 5);
            mover->tgt_y =
                (uint16_t)(dk_combat_random(11) + mover->cur_y - 5);
            entry[1] = 1;
        }
        /* Blocked paths only: the original re-inits the mover
         * (04b2) here; the clear path returns without it, so the
         * Bresenham accumulator carries across steps (
         * timing disassembly). */
        dk_eng_FUN_191b_04b2(st, mover);
    }
    return (uint16_t)dir;
}

/* 191b:097d -- move one step with a small-rect hit test (the 0x4000
 * movement mode): returns 1 when the step was taken, 0 when blocked
 * (the mover's target is reset to its current position). */
int dk_eng_FUN_191b_097d(dk_engine_state_t *st, dk_eng_mover_t *mover,
                         unsigned int flags, uint16_t faction)
{
    int x, y, dir, hit;

    mover->step = (uint8_t)(mover->step - 1);
    if (mover->dominant == 0)
        dir = dk_eng_FUN_191b_05dd(st, mover, &x, &y);
    else
        dir = dk_eng_FUN_191b_0572(st, mover, &x, &y);
    (void)dir;
    hit = dk_eng_FUN_191b_11a8(st, x + 6, y - 4, x + 14, y, flags,
                               faction);
    st->spell_target_selector = (uint16_t)hit;
    if (hit == 0) {
        mover->cur_x = (uint8_t)x;
        mover->cur_y = (uint8_t)y;
        return 1;
    }
    mover->step = 0;
    mover->tgt_x = mover->cur_x;
    mover->tgt_y = mover->cur_y;
    return 0;
}

/* 191b:0a22 -- movement dispatcher for a slot.  When the step
 * countdown has reached 0 a new target is needed (restore the saved
 * target, or nudge by the slot state's direction byte); otherwise
 * the mover takes a step (06b2, or 097d in the 0x4000 mode).
 * Returns 0 when a new target was set, else the 06b2/097d result. */
int dk_eng_FUN_191b_0a22(dk_engine_state_t *st, dk_eng_mover_t *mover,
                         unsigned int flags, uint16_t faction)
{
    int idx = (int)(flags & 0xFF);

    if (mover->step == 0) {
        if ((flags & 0x4000) == 0) {
            uint8_t *entry;

            if ((flags & 0x2000) != 0)
                idx += 4;
            /* idx is a record index 0..7; a corrupt monster id
             * byte would read/write past the slot-state table. */
            if (idx > 7)
                return 0;
            entry = dk_combat_slot_state(st, idx);
            if (entry[1] == 2) {
                mover->tgt_x = dk_combat_slot_saved_x(entry);
                mover->tgt_y = dk_combat_slot_saved_y(entry);
                dk_eng_FUN_191b_04b2(st, mover);
                entry[1] = 3;
            } else if (entry[1] == 1) {
                entry[1] = 2;
                dk_eng_FUN_191b_0209(st, mover, entry);
                dk_eng_FUN_191b_04b2(st, mover);
            }
        }
        return 0;
    }
    if ((flags & 0x4000) == 0) {
        dk_char_record_t *rec;

        if ((flags & 0x2000) != 0)
            idx += 4;
        if (idx > 7)
            return 0;
        rec = (idx < 4) ? &st->party_records[idx]
                        : &st->monster_records[idx - 4];
        return dk_eng_FUN_191b_06b2(st, mover, idx, rec);
    }
    return dk_eng_FUN_191b_097d(st, mover, flags, faction);
}

/* 191b:0b67 -- place a record at (x, y) (clamped to the screen and
 * the faction's floor) and re-initialise its mover. */
void dk_eng_FUN_191b_0b67(dk_engine_state_t *st, dk_char_record_t *rec,
                          int idx, int x, int y)
{
    uint8_t *entry;
    int hw;

    /* idx is a record index 0..7; a corrupt id/slot would write
     * past the slot-state table (or through a NULL resolve). */
    if (idx < 0 || idx > 7)
        return;
    entry = dk_combat_slot_state(st, idx);
    hw = dk_combat_rec_half_w(rec);
    int hh = dk_combat_rec_half_h(rec);
    int ymin = (int)dk_eng_FUN_1a4a_07e4(st, rec->class_mask_monster) + hh;

    entry[1] = 0;
    dk_combat_wr_u16(&entry[2], 0);
    if (x < hw + 1)
        x = hw + 1;
    if (x > 0xFF - hw)
        x = 0xFF - hw;
    if (y < ymin)
        y = ymin;
    if (y > 0x7F)
        y = 0x7F;
    dk_combat_mover(rec)->tgt_x = (uint16_t)x;
    dk_combat_mover(rec)->tgt_y = (uint16_t)y;
    dk_eng_FUN_191b_04b2(st, dk_combat_mover(rec));
}

/* 191b:0c35 -- axis-aligned bounding-box collision test: copies
 * rect_b into the scratch buffer (words 1..4), finds which edge of
 * rect_a penetrates least into rect_b, stores the 1-based index in
 * scratch word 0 and returns it.  DIVERGENCE (see NOTES.md): when
 * no edge of A lies inside B all four distances are the 2000
 * sentinel and the original returns/stores an uninitialised stack
 * slot; the port returns/stores 0 deterministically. */
int dk_eng_rect_collide(dk_engine_state_t *st, const int16_t *rect_a,
                        const int16_t *rect_b)
{
    int dist[4];
    int result = 0;
    int best = 2000;
    int i;

    dk_eng_dgroup_set_i16(st, 0x676C + 2, rect_b[0]);
    dk_eng_dgroup_set_i16(st, 0x676C + 4, rect_b[1]);
    dk_eng_dgroup_set_i16(st, 0x676C + 6, rect_b[2]);
    dk_eng_dgroup_set_i16(st, 0x676C + 8, rect_b[3]);

    dist[0] = 2000;
    if (rect_b[1] <= rect_a[3] && rect_a[3] <= rect_b[3])
        dist[0] = rect_a[3] - rect_b[1];
    dist[1] = 2000;
    if (rect_b[0] <= rect_a[0] && rect_a[0] <= rect_b[2])
        dist[1] = rect_b[2] - rect_a[0];
    dist[2] = 2000;
    if (rect_b[1] <= rect_a[1] && rect_a[1] <= rect_b[3])
        dist[2] = rect_b[3] - rect_a[1];
    dist[3] = 2000;
    if (rect_b[0] <= rect_a[2] && rect_a[2] <= rect_b[2])
        dist[3] = rect_a[2] - rect_b[0];

    for (i = 0; i < 4; i++) {
        if (dist[i] < best) {
            result = i + 1;
            best = dist[i];
        }
    }
    dk_eng_dgroup_set_i16(st, 0x676C, (int16_t)result);
    return result;
}

/* 191b:0dda -- party hit-scan against `rect`: the first alive party
 * member of `faction` (skipping `skip_idx`) whose sprite rect
 * overlaps `rect` wins; returns its index | 0x1000, or 0.  The top
 * edge uses the half-height, or 0x0F when `flag` is set. */
unsigned int dk_eng_FUN_191b_0dda(dk_engine_state_t *st, int16_t *rect,
                                  int skip_idx, uint16_t faction,
                                  int flag)
{
    int i;
    unsigned int result = 0;

    for (i = 0; i < 4; i++) {
        dk_char_record_t *rec = &st->party_records[i];
        int16_t local[4];

        if (rec->class_mask_monster != faction)
            continue;
        if (rec->hp_cur == 0)
            continue;
        if (i == skip_idx)
            continue;
        local[0] = (int16_t)(rec->sprite_x - dk_combat_rec_half_w(rec));
        local[1] = (int16_t)rec->sprite_y;
        if (flag == 0)
            local[1] =
                (int16_t)(local[1] - dk_combat_rec_half_h(rec));
        else
            local[1] = (int16_t)(local[1] - 0x0F);
        local[2] = (int16_t)(rec->sprite_x + dk_combat_rec_half_w(rec));
        local[3] = (int16_t)rec->sprite_y;
        if (dk_eng_FUN_2c5b_0000(rect, local) != 0)
            result = (unsigned int)dk_eng_rect_collide(st, rect, local);
        if (result != 0)
            break;
    }
    if (result != 0)
        return (unsigned int)(i | 0x1000);
    return 0;
}

/* 191b:0ef9 -- monster hit-scan against `rect`: the first monster
 * of `faction` that is alive (hp != 0 or +0x50 != 0, skipping
 * `skip_idx`) whose sprite rect overlaps `rect` wins; returns its
 * index | 0x2000, or 0.  The top edge uses the half-height, or the
 * kind table's +0x0A byte when `flag` is set. */
unsigned int dk_eng_FUN_191b_0ef9(dk_engine_state_t *st, int16_t *rect,
                                  int skip_idx, uint16_t faction,
                                  int flag)
{
    int i;
    unsigned int result = 0;

    for (i = 0; i < 4; i++) {
        dk_char_record_t *rec = &st->monster_records[i];
        dk_eng_mover_t *mover = dk_combat_mover(rec);
        int16_t local[4];

        if (rec->class_mask_monster != faction)
            continue;
        if (i == skip_idx)
            continue;
        if (rec->hp_cur == 0 && rec->unk_50 == 0)
            continue;
        local[0] = (int16_t)(mover->cur_x - dk_combat_rec_half_w(rec));
        local[1] = (int16_t)mover->cur_y;
        if (flag == 0) {
            local[1] =
                (int16_t)(local[1] - dk_combat_rec_half_h(rec));
        } else {
            const uint8_t *kind = dk_combat_kind_entry(
                st, dk_combat_rec_kind_197(rec));

            local[1] = (int16_t)(local[1] - kind[0x0A]);
        }
        local[2] = (int16_t)(mover->cur_x + dk_combat_rec_half_w(rec));
        local[3] = (int16_t)mover->cur_y;
        if (dk_eng_FUN_2c5b_0000(rect, local) != 0)
            result = (unsigned int)dk_eng_rect_collide(st, rect, local);
        if (result != 0)
            break;
    }
    if (result != 0)
        return (unsigned int)(i | 0x2000);
    return 0;
}

/* 191b:1056 -- NPC-record hit-scan against `rect`: walks the
 * npc_record_ptrs[param_4] table (first word = count, then 4-byte
 * entries: index word, packed word), builds a rect for each entry
 * whose +4 word passes the `param_3` / kind test, and hit-tests it.
 * Returns 0x4000 on a hit, 0 otherwise.  QUIRK: on a kind-test
 * failure the entry pointer has advanced by only one word, so the
 * loop re-reads the packed word as the next index -- faithful to
 * the original.  The NPC table and unk_677c (inte
 * entry 1) are heap blobs in production, so both resolve through
 * the renderer blob registry.  The walk is bounded by
 * the resolved length for every segment kind (the old form
 * treated a DGROUP/VGA table or file as unbounded and formed
 * the entry/record pointers before checking them). */
uint16_t dk_eng_FUN_191b_1056(dk_engine_state_t *st, int16_t *rect,
                              int param_3, int param_4)
{
    dk_farptr_t fp;
    if (param_4 < 0 || param_4 >= 32) return 0; 
    fp = st->npc_record_ptrs[param_4];
    size_t table_len = 0;
    size_t file_len = 0;
    const uint8_t *table =
        dk_eng_resolve_farptr_c_len(st, fp, &table_len);
    const uint8_t *file;
    uint16_t result = 0;
    uint16_t count;
    size_t entry_off;

    if (table == NULL || table_len < 2)
        return 0;
    file = dk_eng_resolve_farptr_c_len(st, st->unk_677c, &file_len);
    if (file == NULL)
        return 0;
    count = dk_combat_rd_u16(table);
    entry_off = (size_t)(count * 2 + 3) * 2;
    while (result == 0 && entry_off + 4 <= table_len &&
           dk_combat_rd_u16(table + entry_off) != 0) {
        const uint8_t *entry = table + entry_off;
        uint16_t idx_word = dk_combat_rd_u16(entry);
        size_t rec_off = (size_t)((idx_word - 1) & 0x3FFF) * 6;
        const uint8_t *rec6;
        int local_4;

        if (rec_off + 6 > file_len)
            break;
        rec6 = file + rec_off;
        entry_off += 2;
        entry += 2;
        local_4 = dk_combat_rd_u16(&rec6[4]);
        if (param_3 < local_4 &&
            (local_4 < 3 || local_4 == 10 ||
             (local_4 > 0xB && local_4 < 0x17) || local_4 == 0x1A)) {
            uint16_t packed = dk_combat_rd_u16(entry);
            int x = ((packed >> 8) & 0xFF) + (int)rec6[0] * 2;
            int y = (packed & 0xFF) - (int)rec6[1];
            int16_t local_rect[4];

            entry_off += 2;
            local_rect[0] = (int16_t)x;
            local_rect[1] = (int16_t)(y - (int)rec6[3]);
            local_rect[2] = (int16_t)(x + (int)rec6[2] * 2);
            local_rect[3] = (int16_t)y;
            if (dk_eng_FUN_2c5b_0000(rect, local_rect) != 0)
                result =
                    (uint16_t)dk_eng_rect_collide(st, rect, local_rect);
        }
    }
    return (result != 0) ? 0x4000 : 0;
}

/* 191b:11a8 -- the master hit test.  `flags` carries the record
 * index in its low byte and the skip-bounds-check bit 0x4000;
 * `faction` is passed through to the scans.  On a bounds failure
 * the spell_target_selector is set to the 0x800x code and a
 * negative code is returned.  Otherwise the party scan (0dda),
 * monster scan (0ef9) and NPC scan (1056) run in order and the
 * first nonzero hit code is returned. */
int dk_eng_FUN_191b_11a8(dk_engine_state_t *st, int x0, int y0, int x1,
                         int y1, unsigned int flags, uint16_t faction)
{
    int16_t rect[4];
    int c = (int)(flags & 0xFF);
    int party_skip = (c < 4) ? c : 4;
    int monster_skip = (c < 4) ? 4 : c - 4;
    int flag = ((flags & 0x4000) != 0) ? 1 : 0;
    int hit;

    rect[0] = (int16_t)x0;
    rect[1] = (int16_t)y0;
    rect[2] = (int16_t)x1;
    rect[3] = (int16_t)y1;
    if ((flags & 0x4000) == 0) {
        unsigned int floor_y = dk_eng_FUN_1a4a_07e4(st, faction);

        if (y0 < (int)floor_y) {
            st->spell_target_selector = 0x8001;
            return -0x7FFF;
        }
        if (y1 > 0x7F && st->unk_0c06 == 0) {
            st->spell_target_selector = 0x8003;
            return -0x7FFD;
        }
        if (st->unk_6984 == 0) {
            /* Wall table at DS:0x1BE3 (16 bytes; the bytes span
             * class_templates[36..47] + unk_1bef[4] -- see
             * NOTES.md).  Only the top is clamped, as in the
             * original. */
            int t = y1 - 0x60;
            uint8_t wall;

            if (t > 0xF)
                t = 0xF;
            wall = *(const uint8_t *)dk_eng_dgroup_ptr_c(
                st, (uint16_t)(0x1BE3 + t));
            if (x0 < wall) {
                st->spell_target_selector = 0x8004;
                return -0x7FFC;
            }
            if (0x100 - wall < x1) {
                st->spell_target_selector = 0x8002;
                return -0x7FFE;
            }
        } else {
            if (x0 < 4) {
                st->spell_target_selector = 0x8004;
                return -0x7FFC;
            }
            if (x1 > 0xFB) {
                st->spell_target_selector = 0x8002;
                return -0x7FFE;
            }
        }
    }
    hit = (int)dk_eng_FUN_191b_0dda(st, rect, party_skip, faction, flag);
    if (hit == 0)
        hit = (int)dk_eng_FUN_191b_0ef9(st, rect, monster_skip, faction,
                                        flag);
    if (hit == 0) {
        if (st->unk_6984 != 0)
            return 0;
        hit = dk_eng_FUN_191b_1056(st, rect, flag, faction);
    }
    return hit;
}

/* ------------------------------------------------------------------ */
/* Segment 1564 -- party tick and repositioning.                       */
/* ------------------------------------------------------------------ */

/* 1564:02be -- dk_eng_party_tick: for each living party member
 * whose effect-flags LOW word does not have bit 0x400 set, step
 * its mover (0a22) and update its direction bytes (0x3C old,
 * 0x3D new).  When the mover reports direction 0, the
 * effect-flags high bit 0x80 is cleared.  (the gate
 * is the dword & 0x400 -- disassembly and/low, high and 0 --
 * not the high-word 0x0400 used by 20a6; this copy previously
 * tested 0x04000000.  Keep in sync with main's
 * dk_eng_FUN_1564_02be, the production definition.) */
void dk_eng_party_tick(dk_engine_state_t *st)
{
    int i;

    for (i = 0; i < 4; i++) {
        dk_char_record_t *rec = &st->party_records[i];
        int dir;

        if (rec->hp_cur == 0)
            continue;
        if ((rec->effect_flags & 0x400u) != 0)
            continue;
        dir = dk_eng_FUN_191b_0a22(st, dk_combat_mover(rec),
                                   (unsigned int)(i | 0x1000),
                                   rec->class_mask_monster);
        if (dk_combat_rec_dir_3d(rec) != (uint8_t)dir) {
            dk_combat_set_rec_dir_3c(rec, dk_combat_rec_dir_3d(rec));
            dk_combat_set_rec_dir_3d(rec, (uint8_t)dir);
        }
        if (dir == 0)
            rec->effect_flags &= ~0x00800000u;
    }
}

/* 1564:12ad -- set a record's faction and redeploy it at a
 * direction-table position.  The record is placed at (local_c,
 * local_a) and its mover target is set to the same point; then
 * 000c runs, and when the effect-flags high bit 0x800 is set the
 * record is either handed to 14f2 (when it is the 698a record)
 * or redeployed through 0ba3/0b67 (when the 0x8BE byte for its
 * index is 1 and the 698a party member shares the new faction).
 * The direction-table test is an if/else-if chain, as in 0000:
 * dir 0/4 adjust only the x coordinate; dir 1..3 force the y
 * coordinate to 0x7F; dir 5..7 use the half-height plus the
 * faction floor from 07e4. */
void dk_eng_FUN_1564_12ad(dk_engine_state_t *st, dk_char_record_t *rec,
                          int dir, int faction, int idx)
{
    dk_eng_mover_t *mover;

    /* dir is a door/zone index 0..7 (room - 1); a corrupt value
     * would read past the direction tables. */
    if (dir < 0 || dir > 7)
        return;
    mover = dk_combat_mover(rec);
    int floor_y = (int)dk_eng_FUN_1a4a_07e4(st, faction);
    int old_faction = rec->class_mask_monster;
    int hw = dk_combat_rec_half_w(rec);
    int hh = dk_combat_rec_half_h(rec);
    int local_c = (int)st->unk_1b1e[2 + dir];
    int local_a = (int)st->unk_1b1e[10 + dir];

    rec->class_mask_monster = (uint8_t)faction;
    mover->step = 0;
    if (dir == 0)
        local_c -= hw;
    else if (dir == 4)
        local_c += hw;
    else if (dir < 5)
        local_a = 0x7F;
    else
        local_a = hh + floor_y;
    if (idx == (int)st->current_char_index &&
        (rec->effect_flags & 0x08000000u) != 0)
        st->unk_1b14 = 1;
    mover->tgt_x = (uint16_t)local_c;
    mover->cur_x = (uint8_t)local_c;
    mover->tgt_y = (uint16_t)local_a;
    mover->cur_y = (uint8_t)local_a;
    dk_eng_FUN_1564_000c(st);
    if ((rec->effect_flags & 0x08000000u) != 0) {
        if (idx == (int)st->unk_698a) {
            dk_eng_FUN_1564_14f2(st, old_faction,
                                 rec->class_mask_monster);
        } else if (idx >= 0 && idx < 4 && st->unk_698a < 4 &&
                   st->unk_081c[0xA2 + idx] == 1 &&
                   st->party_records[st->unk_698a].class_mask_monster ==
                       (uint8_t)faction) {
            /* Probe a free spot with 0ba3 (it moves the sprite
             * as a side effect), restore the original sprite
             * position, then place the record at the probed
             * spot with 0b67 so the mover walks there. */
            int save_x = mover->cur_x;
            int save_y = mover->cur_y;
            int new_x, new_y;

            mover->cur_y = 0;
            {
                int tries = 0;
                while (dk_eng_FUN_1f9d_0ba3(st, rec, idx) == 0 &&
                       ++tries < 100000)
                    ; /* Bounded deployment */
            }
            new_x = mover->cur_x;
            new_y = mover->cur_y;
            mover->cur_x = (uint8_t)save_x;
            mover->cur_y = (uint8_t)save_y;
            dk_eng_FUN_191b_0b67(st, rec, idx, new_x, new_y);
            st->unk_081c[0xA2 + idx] = 0;
        }
    }
}

/* 1564:1a02 -- place party member `idx` at (x, y): set the mover
 * target, clear the slot state (byte 0, counter 0) and re-init
 * the mover.  The sprite position itself is not moved here. */
void dk_eng_FUN_1564_1a02(dk_engine_state_t *st, int idx, uint16_t x,
                          uint16_t y)
{
    dk_char_record_t *rec;
    uint8_t *entry;

    if (idx < 0 || idx > 3)
        return;
    rec = &st->party_records[idx];
    entry = dk_combat_slot_state(st, idx);

    dk_combat_mover(rec)->tgt_x = x;
    dk_combat_mover(rec)->tgt_y = y;
    entry[1] = 0;
    dk_combat_wr_u16(&entry[2], 0);
    dk_eng_FUN_191b_04b2(st, dk_combat_mover(rec));
}

/* ------------------------------------------------------------------ */
/* Segment 1a4a -- damage.                                             */
/* ------------------------------------------------------------------ */

/* 1a4a:0646 -- dk_eng_damage: subtract `amount` from a record's
 * HP (floored at 0) and set the effect-flags high bits 0x6000.
 * On death the effect durations are zeroed (170e:06d6), the
 * effect-flags low word is masked with 0xF1FF, and when the
 * effect-flags high bit 0x800 is set the record's +0x50 flag is
 * cleared and 11dc:0bd5 runs for the record's index (party
 * 0..3, monster 4..7). */
void dk_eng_damage(dk_engine_state_t *st, dk_char_record_t *rec,
                   int amount)
{
    int hp;
    /* Damage contract: a negative amount is not healing.
     * No caller passes one (attacks and spell damage are
     * guarded positive, script fields are masked small), but
     * an unguarded negative wrapped hp_cur through the u8
     * cast below and INT_MIN overflowed the subtraction.
     * Clamp to 0, preserving the existing zero-amount
     * behaviour (flags set, death handling if already at 0). */
    if (amount < 0)
        amount = 0;
    hp = (int)rec->hp_cur - amount;

    if (hp < 0)
        hp = 0;
    rec->hp_cur = (uint8_t)hp;
    rec->effect_flags |= 0x60000000u;
    if (hp == 0) {
        dk_eng_FUN_170e_06d6(st, rec);
        rec->effect_flags &= 0xFFFFF1FFu;
        if ((rec->effect_flags & 0x08000000u) != 0) {
            rec->unk_50 = 0;
            dk_eng_FUN_11dc_0bd5(st, dk_combat_rec_index(st, rec));
        }
    }
}

/* ------------------------------------------------------------------ */
/* Segment 1c82 -- loot, XP and attacks.                               */
/* ------------------------------------------------------------------ */

/* Message-table entry by byte offset: 162b's entry 52 lives past
 * the 48-entry msg_base_3, in the contiguous message_table, so it
 * is read by byte offset rather than by indexing a 48-entry
 * array. */
static const char *combat_msg_string_byte(dk_engine_state_t *st, int idx)
{
    const uint8_t *base =
        (const uint8_t *)dk_eng_farptr_c(st, st->msg_base_ptr_2);
    dk_farptr_t entry = { 0, 0 };
    const char *s;

    if (base == NULL || idx < 0 ||
        (size_t)st->msg_base_ptr_2.offset + (size_t)idx * 4 + 4 >
            sizeof(dk_engine_state_t))
        return "";
    memcpy(&entry, base + idx * (int)sizeof(dk_farptr_t), sizeof(entry));
    s = dk_eng_farptr_cstr(st, entry);
    return (s != NULL) ? s : "";
}

/* 1c82:000a -- weapon sound id for a record's held weapon.  The
 * early exit (empty-handed, or a record of another faction)
 * plays nothing and returns 0 in the port (the original returns
 * with AX unspecified; callers ignore it).  A weapon id outside
 * 0..0xB -- including an id below 0x36, which goes negative
 * after the -0x36 and so fails the original's unsigned > 0xB
 * test -- plays sound 0.  Otherwise the sound depends on the
 * weapon id and on `flag` (jump table at CS:0x005C). */
unsigned int dk_eng_FUN_1c82_000a(dk_engine_state_t *st,
                                  dk_char_record_t *rec, int flag)
{
    int wid;
    unsigned int sound = 0;

    /* Held_weapon_slot is save-persisted; values 8..254
     * (other than the 0x7F empty-hand marker) used to index past
     * the 8-entry items[] array.  Treat them as empty-handed. */
    if (rec->held_weapon_slot == 0x7F ||
        rec->held_weapon_slot >= DK_ITEM_SLOTS)
        return 0;
    if (rec->class_mask_monster != st->ui_char_flag)
        return 0;
    wid = (int)rec->items[rec->held_weapon_slot].id - 0x36;
    if ((unsigned int)wid <= 0xB) {
        switch (wid) {
        case 0: /* dagger 0x36 */
            sound = (flag != 0) ? 13 : 8;
            break;
        case 1:
        case 3:
        case 5:
        case 10:
            sound = 0;
            break;
        case 2: /* sword 0x38 */
        case 4: /* large sword 0x3A */
        case 6: /* sabre 0x3C */
        case 7: /* 0x3D */
            sound = (flag != 0) ? 0 : 5;
            break;
        case 8: /* rod 0x3E */
            sound = (flag != 0) ? 28 : 14;
            break;
        case 9: /* bludgeon 0x3F */
            sound = (flag != 0) ? 10 : 1;
            break;
        case 11: /* bow 0x41 */
            sound = (flag != 0) ? 12 : 14;
            break;
        default:
            sound = 0;
            break;
        }
    }
    dk_eng_sound_event(st, (int)sound);
    return sound;
}

/* 1c82:00d5 -- dk_eng_loot_monster: loot a dead monster into the
 * attacker's inventory (gold + armour + weapon + magic item).
 * The monster's jades word selects the branches: low nibble
 * (gold tier), 0x80 (armour), 0x1000 (weapon), 0x4000 (magic).
 * The loot byte tables at DS:0xCBC (armour) and DS:0xCA4
 * (weapons) live inside unk_0c9f at +0x1D / +5; the armour table
 * read can run 4 bytes past that 0x35-byte array (idx 6,
 * random 3) into the next DGROUP field -- the read stays inside
 * the state struct.  The item pointer is the catalog entry at
 * loot_tiers_armour/weapons[tier + byte*6] (the *6 in the
 * original is the byte scaling the C array index already
 * performs). */
void dk_eng_loot_monster(dk_engine_state_t *st, dk_char_record_t *attacker,
                         dk_char_record_t *monster)
{
    uint32_t jades = monster->jades;
    int tier = (int)(dk_combat_kind_entry(
                         st, dk_combat_rec_kind_197(monster))[4] &
                     0xF);

    if ((jades & 0xF) != 0) {
        uint16_t base =
            dk_combat_rd_u16(&st->unk_1d12[2 + (jades & 0xF) * 2]);
        uint32_t gold = (uint32_t)dk_combat_random((int)base) + base;
        char *num;

        attacker->jades += gold;
        dk_eng_dialogue_line_builder(st, dk_combat_msg_string(st, 0),
                                     0xCF);
        combat_msg_for(st, attacker, 31, 0xCF); /* "finds" */
        num = dk_eng_FUN_1a4a_0730(st, (int)gold, (int)(gold >> 15));
        /* The original passes the 0730 decimal buffer as the
         * "record" to 03c7, which copies the name from it -- here
         * the decimal string itself (see NOTES.md).  The name
         * variant does the same without the record type pun
         *. */
        dk_eng_FUN_1a4a_03c7_name(st, num,
                             dk_combat_msg_string(st, 32), 0xDC);
    }
    if ((jades & 0x80) != 0) {
        int idx = (int)((jades & 0x60) >> 4);
        int qty = 0;
        int byte;

        if ((jades & 0x100) != 0)
            qty = (int)((int16_t)st->unk_6d76 >> 1);
        /* Flat DGROUP read: the armour offsets (0x1D + idx*4 +
         * random(4), idx up to 6) run past the named unk_0c9f
         * array into the following DGROUP bytes, as in the
         * original.  Shipped bytes are 0..7 and tiers 0..5, so
         * the tier-table index stays within its 48 entries and
         * the catalog index within the catalog; a corrupt table
         * byte must not index past either. */
        byte = (int)((const uint8_t *)st)[0x0C9F + 0x1D + idx * 4 +
                                          dk_combat_random(4)];
        if (tier + byte * 6 < 48 &&
            st->loot_tiers_armour[tier + byte * 6] < 47) {
            dk_item_t item =
                dk_item_catalog[st->loot_tiers_armour[tier + byte * 6]];
            item.qty = (uint8_t)qty;
            if (!dk_eng_give_item(st, attacker, &item, qty)) {
                int preferred = (int)(attacker - st->party_records);
                if (preferred < 0 || preferred >= DK_PARTY_SIZE)
                    preferred = 0;
                (void)qol_inventory_place_overflow(
                    st->party_records, preferred, &item, false);
            }
        }
    }
    if ((jades & 0x1000) != 0) {
        int idx = (int)((jades & 0xC00) >> 9);
        int qty = 0;
        int byte;

        if ((jades & 0x2000) != 0)
            qty = (int)((int16_t)st->unk_6d76 >> 1);
        byte = (int)((const uint8_t *)st)[0x0C9F + 5 + idx * 4 +
                                          dk_combat_random(4)];
        if (tier + byte * 6 < 48 &&
            st->loot_tiers_weapons[tier + byte * 6] < 8) {
            dk_item_t item =
                DK_WEAPON_CATALOG[st->loot_tiers_weapons[tier + byte * 6]];
            item.qty = (uint8_t)qty;
            if (!dk_eng_give_item(st, attacker, &item, qty)) {
                int preferred = (int)(attacker - st->party_records);
                if (preferred < 0 || preferred >= DK_PARTY_SIZE)
                    preferred = 0;
                (void)qol_inventory_place_overflow(
                    st->party_records, preferred, &item, false);
            }
        }
    }
    if ((jades & 0x4000) != 0) {
        int type = dk_combat_random(5) + 1;
        int arg = 0;
        int spell = 0;

        if ((jades & 0x8000) != 0) {
            arg = dk_combat_random(0x10);
            spell = dk_combat_random(2) +
                    (int)((int16_t)st->unk_6d76 >> 1);
        }
        if (!dk_eng_build_magic_item(st, attacker, type, arg, spell)) {
            dk_item_t item;
            int preferred = (int)(attacker - st->party_records);
            memset(&item, 0, sizeof(item));
            item.flags = 0x0F;
            if (type == 0) arg = 0;
            item.power = (uint8_t)((type << 5) | arg);
            item.variant = (uint8_t)(type == 4 ? 0xFF : spell);
            item.id = st->magictype_to_id[type];
            if (preferred < 0 || preferred >= DK_PARTY_SIZE)
                preferred = 0;
            (void)qol_inventory_place_overflow(
                st->party_records, preferred, &item, true);
        }
    }
}

/* QoL 19 friendly-target protection: identity-keyed
 * (slot + record identity fields, so a reused slot does not
 * inherit a confirmation) and two-phase.  The pre-armour check
 * runs at armour absorption / spell entry, so a blocked first
 * hit cannot break armour; a confirming repeat is consumed by
 * the apply-damage check.  Residual: poison (162b) is applied
 * by the attack loop before melee and is not gated here. */
static int qol_friendly_allows(dk_engine_state_t *st,
                               dk_char_record_t *attacker,
                               dk_char_record_t *target, int pre)
{
    qol_friendly_guard_t *guard = qol_friendly_guard_global();
    int attacker_party = attacker >= &st->party_records[0] &&
                         attacker < &st->party_records[DK_PARTY_SIZE];
    int target_party = target >= &st->party_records[0] &&
                       target < &st->party_records[DK_PARTY_SIZE];
    int friendly = target_party ||
        ((target->effect_flags & 0x08000000u) != 0 &&
         st->ui_char_flag != 0 &&
         target->class_mask_monster == st->ui_char_flag);
    int slot = target_party
        ? (int)(target - &st->party_records[0])
        : 100 + dk_combat_rec_index(st, target);
    int key = qol_friendly_identity_key(
        attacker_party
            ? (int)(attacker - &st->party_records[0]) : 0,
        slot, target);
    int allowed;
    guard->enabled = qol_settings_current()->help.friendly_protection;
    allowed = pre
        ? qol_friendly_guard_check_pre(guard, key, friendly != 0,
                                       attacker_party != 0)
        : qol_friendly_guard_check_apply(guard, key, friendly != 0,
                                         attacker_party != 0);
    if (!allowed)
        dk_qol_log_capture(
            "Friendly target blocked: repeat attack to confirm");
    return allowed;
}

/* 1c82:05d0 -- dk_eng_apply_damage: apply a hit to `target` --
 * message, hit sparks, XP award or death.  The guard is
 * target +0x22 == 0 and target hp != 0.  The message is
 * "<target> receives" (0xDD) when the attacker's effect-flags
 * high bit 0x800 is clear, "<attacker> inflicts" (0xCF)
 * otherwise, followed by the damage number and "damage points"
 * with the same code.  Hit sparks (3 plots) run only when the
 * target's faction is the player's and unk_1956 == -1, with
 * the framebuffer switched to unk_6766 for the duration.
 * XP (the disassembly's reading, not Ghidra's): when the hit
 * is not lethal, XP = damage * target.xp_pool / target.hp_cur
 * (unsigned 32-bit multiply/divide -- there is no 0x1000
 * constant anywhere in the function); the attacker gains that
 * XP, the monster's xp_pool loses it, and the target loses the
 * damage.  When lethal, the target is damaged to death (0646),
 * the attacker gains the monster's whole xp_pool, and a
 * non-0x800 target is building-dispatched and looted while a
 * 0x800 target goes through 170e:0710 with count 4. */
void dk_eng_apply_damage(dk_engine_state_t *st, int damage,
                         dk_char_record_t *attacker,
                         dk_char_record_t *target)
{
    int code;

    /* Damage contract: non-positive damage is a no-op hit.
     * Every caller already guards damage > 0; without this a
     * negative amount took the non-lethal branch, awarded
     * XP from the unsigned wrap of damage * xp_pool, and
     * wrapped hp_cur upward. */
    if (damage <= 0)
        return;
    if (dk_combat_rec_state_22(target) != 0 || target->hp_cur == 0)
        return;
    if (!qol_friendly_allows(st, attacker, target, 0))
        return;
    {
        int attacker_party = attacker >= &st->party_records[0] &&
                             attacker < &st->party_records[DK_PARTY_SIZE];
        int target_party = target >= &st->party_records[0] &&
                           target < &st->party_records[DK_PARTY_SIZE];
        const qol_difficulty_settings_t *diff =
            &qol_settings_current()->difficulty;
        if (attacker_party && !target_party)
            damage = qol_scale_percent_int(
                damage, diff->damage_dealt_percent);
        else if (target_party && !attacker_party)
            damage = qol_scale_percent_int(
                damage, diff->damage_taken_percent);
        else if (target_party && attacker_party)
            damage = qol_scale_percent_int(
                damage, diff->damage_taken_percent);
    }
    target->effect_flags |= 0x40000000u;
    if ((attacker->effect_flags & 0x08000000u) == 0) {
        combat_msg_for(st, target, 39, 0xDD); /* "receives" */
        code = 0xDD;
    } else {
        combat_msg_for(st, attacker, 40, 0xCF); /* "inflicts" */
        code = 0xCF;
    }
    {
        char *num = dk_eng_FUN_1a4a_0730(st, damage, damage >> 15);

        /* See 00d5: the decimal buffer is the "name". */
        dk_eng_FUN_1a4a_03c7_name(st, num,
                             dk_combat_msg_string(st, 41), code);
    }
    (void)dk_eng_FUN_1c82_000a(st, attacker, 1);
    if (target->class_mask_monster == st->ui_char_flag &&
        st->unk_1956 == 0xFFFF) {
        dk_farptr_t saved_fb = st->frame_buffer_ptr;
        uint8_t *saved_target = dk_eng_renderer_target();
        size_t saved_target_len = dk_eng_renderer_target_len();
        uint8_t *backup;
        size_t backup_len = 0;
        int s;

        st->frame_buffer_ptr = st->unk_6766;
        backup = dk_eng_resolve_farptr_len(st, st->unk_6766,
                                           &backup_len);
        if (backup != NULL)
            dk_eng_renderer_set_target_len(backup, backup_len);
        dk_eng_FUN_2d2d_00c2(9);
        for (s = 0; s < 3; s++) {
            int sx = dk_combat_random(11) + (int)target->sprite_x + 0x3B;
            int sy = (int)target->sprite_y + 3;

            if (sy > 0x81)
                sy = 0x81;
            sy -= dk_combat_random(3);
            if (dk_eng_FUN_2d39_000e(sx, sy) != 4)
                dk_eng_FUN_2d2d_000d(sx, sy);
        }
        dk_eng_renderer_set_target_len(saved_target,
                                       saved_target_len);
        st->frame_buffer_ptr = saved_fb;
    }
    if (damage < (int)target->hp_cur) {
        uint32_t xp = (uint32_t)damage * target->xp_pool /
                      (uint32_t)target->hp_cur;

        dk_qol_award_combat_xp(st, attacker, xp);
        target->xp_pool -= xp;
        target->hp_cur = (uint8_t)((int)target->hp_cur - damage);
    } else {
        dk_eng_damage(st, target, damage);
        dk_qol_award_combat_xp(st, attacker, target->xp_pool);
        if ((target->effect_flags & 0x08000000u) == 0) {
            dk_eng_building_dispatch(st, target);
            dk_eng_loot_monster(st, attacker, target);
        } else {
            dk_eng_FUN_170e_0710(st, st->monster_records,
                                 dk_combat_rec_index(st, target), 4);
        }
    }
}

/* 1c82:0873 -- armour absorption: returns the damage remaining
 * after the target's armour (0537).  A non-monster target
 * (effect high 0x800 clear) loses 0537(target, 0, 0).  A
 * monster target first gets a random(0x12)+2 <= attacker
 * stats[1] check for 0537(target, 5, amount); the amount<1
 * early return and the random(100) chain run regardless of
 * that check's outcome: <5 loses 0537(target, 4, amount),
 * <0x23 loses 0537(target, 1, amount), otherwise it loses
 * 0537(target, 2, amount) + 0537(target, 3, 0) +
 * 0537(target, 8, 0).  The three calls in the last branch are
 * sequenced (0537 has side effects). */
int dk_eng_FUN_1c82_0873(dk_engine_state_t *st, int amount,
                         dk_char_record_t *attacker,
                         dk_char_record_t *target)
{
    if (!qol_friendly_allows(st, attacker, target, 1))
        return 0; /* blocked before armour can break */
    if ((target->effect_flags & 0x08000000u) == 0) {
        amount -= dk_eng_FUN_1a4a_0537(st, target, 0, 0);
    } else {
        if (dk_combat_random(0x12) + 2 <= (int)attacker->stats[1])
            amount -= dk_eng_FUN_1a4a_0537(st, target, 5, amount);
        if (amount < 1)
            return 0;
        {
            int roll = dk_combat_random(100);

            if (roll < 5) {
                amount -= dk_eng_FUN_1a4a_0537(st, target, 4, amount);
            } else if (roll < 0x23) {
                amount -= dk_eng_FUN_1a4a_0537(st, target, 1, amount);
            } else {
                int a = dk_eng_FUN_1a4a_0537(st, target, 2, amount);
                int b = dk_eng_FUN_1a4a_0537(st, target, 3, 0);
                int c = dk_eng_FUN_1a4a_0537(st, target, 8, 0);

                amount -= a + b + c;
            }
        }
    }
    return amount;
}

/* 1c82:0985 -- dk_eng_attack: melee attack.  The guard is
 * target +0x22 == 0 and target hp != 0.  The hit chance is
 * (attacker.level - target.level)*2, plus 0506 (weights
 * 0x1DA8), plus 0x14 when the attacker's effect-flags low bit
 * 0x2000 is set; when the attacker is a monster (effect high
 * 0x800) and both unk_59e4/unk_59e6 are 0, level < 4 adds 10,
 * otherwise the chance is replaced by -0x3C.  A held weapon
 * adds qty*4 and, when its class mask does not match the
 * attacker's, subtracts 0x14.  A hit (random(100) <= chance)
 * deals damage = (0506 (weights 0x1DAE) + level-diff*2) *
 * weapon / 100, where the weapon value is power + qty*4 (or
 * (stats[0]>>2)+1 empty-handed); the 0x2000 effect adds 0x14
 * to the base and multiplies the weapon value by 1.5; then
 * damage += random(damage+1), and it is halved when the
 * target's effect-flags high bit 1 is set.  The damage goes
 * through 0873 (armour); when positive it is applied (05d0)
 * and the attacker levels up. */
void dk_eng_attack(dk_engine_state_t *st, dk_char_record_t *attacker,
                   dk_char_record_t *target)
{
    int hit_chance;
    int damage;

    if (dk_combat_rec_state_22(target) != 0 || target->hp_cur == 0)
        return;
    (void)dk_eng_FUN_1c82_000a(st, attacker, 0);
    hit_chance = ((int)attacker->level - (int)target->level) * 2;
    if ((attacker->effect_flags & 0x08000000u) != 0) {
        if (st->unk_59e4 == 0 && st->unk_59e6 == 0) {
            if (attacker->level < 4)
                hit_chance += 10;
        } else {
            hit_chance = -0x3C;
        }
    }
    hit_chance += dk_eng_FUN_1c82_0506(st, &st->unk_1da8[0], attacker);
    if ((attacker->effect_flags & 0x00002000u) != 0)
        hit_chance += 0x14;
    /* Held_weapon_slot >= 8 (save-persisted, other than
     * the 0x7F empty-hand marker) used to read past items[8]. */
    if (attacker->held_weapon_slot != 0x7F &&
        attacker->held_weapon_slot < DK_ITEM_SLOTS) {
        dk_item_t *item = &attacker->items[attacker->held_weapon_slot];

        hit_chance += (int)item->qty * 4;
        if ((item->flags & attacker->class_mask) == 0)
            hit_chance -= 0x14;
    }
    if (dk_combat_random(100) <= hit_chance) {
        int base = dk_eng_FUN_1c82_0506(st, &st->unk_1da8[6], attacker) +
                   ((int)attacker->level - (int)target->level) * 2;
        int weapon;

        if (attacker->held_weapon_slot == 0x7F ||
            attacker->held_weapon_slot >= DK_ITEM_SLOTS)
            weapon = ((int)attacker->stats[0] >> 2) + 1;
        else
            weapon =
                (int)attacker->items[attacker->held_weapon_slot].power +
                (int)attacker->items[attacker->held_weapon_slot].qty * 4;
        if ((attacker->effect_flags & 0x00002000u) != 0) {
            base += 0x14;
            weapon += weapon >> 1;
        }
        damage = base * weapon / 100;
        damage += dk_combat_random(damage + 1);
        if ((target->effect_flags & 0x00020000u) != 0)
            damage >>= 1;
        damage = dk_eng_FUN_1c82_0873(st, damage, attacker, target);
        if (damage > 0) {
            dk_eng_apply_damage(st, damage, attacker, target);
            dk_eng_level_up(st, attacker);
        }
    }
    /* QoL (Enhanced only): auto fight back.  When a monster
     * melee-attacks a party member (hit or miss -- the attempt
     * is what the party answers), every melee-ready living
     * member in sprite-rect range counterattacks once, instead
     * of standing idle until the player selects them and
     * clicks.  A member who is far away, in spell mode, holding
     * a bow, already acted/casting, or still on attack cooldown
     * does not teleport a hit in; auto-combat's move-to-target
     * order (main.c) is what brings them into the fight.  The
     * victim must still be alive/active after the monster's
     * swing, and the monster must still be alive/active and in
     * range of the victim, so a scripted/remote call to this
     * function cannot start a counterattack across the screen.
     * Each counterattacker gets the real swing trigger the
     * normal attack loop (1c82:16f2) applies -- face target,
     * direction/frame reset, +0x40 = 10, slot state cleared --
     * before the damage roll, so a miss still visibly swings
     * (previously damage landed with no animation at all), plus
     * the 16f2 attack countdown and the acted flag, so neither
     * the combat tick nor auto-combat reuses them immediately.
     * Guarded against recursion, and auto_combat=0 in the QoL
     * config disables it (with auto-heal/focus-fire). */
    {
        static int qol_counterattacking;
        int attacker_is_monster =
            attacker >= &st->monster_records[0] &&
            attacker < &st->monster_records[4];
        int target_is_party =
            target >= &st->party_records[0] &&
            target < &st->party_records[DK_PARTY_SIZE];
        if (!qol_counterattacking && attacker_is_monster &&
            target_is_party &&
            qol_settings_current()->help.auto_combat &&
            target->hp_cur != 0 &&
            dk_combat_rec_state_22(target) == 0 &&
            attacker->hp_cur != 0 &&
            dk_combat_rec_state_22(attacker) == 0 &&
            /* Victim-range check without requiring the victim
             * personally to be melee-ready (a spell-mode victim
             * still gets defended by melee-ready allies): */
            qol_auto_combat_in_melee_range(target, attacker)) {
            int i;
            qol_counterattacking = 1;
            for (i = 0; i < DK_PARTY_SIZE; i++) {
                dk_char_record_t *member = &st->party_records[i];
                if (attacker->hp_cur == 0 ||
                    dk_combat_rec_state_22(attacker) != 0)
                    break; /* dead/inactive: stop swinging */
                if (!qol_auto_combat_melee_ready(member, attacker))
                    continue;
                qol_auto_combat_swing_pose(member, attacker);
                dk_eng_FUN_191b_064a(st, member, i);
                dk_combat_set_rec_cnt_59(
                    member,
                    (uint8_t)qol_auto_combat_cooldown(member));
                member->effect_flags |= 0x00800000u; /* acted */
                dk_combat_set_rec_tgt_5f(member, 0);
                dk_eng_attack(st, member, attacker);
            }
            qol_counterattacking = 0;
        }
    }
}

/* 0b9b's weapon read.  ORIGINAL BUG (preserved): 0b9b reads
 * items[slot] without checking for the empty-hand marker
 * (0x7F), so an empty-handed attacker reads past the end of
 * the record: slot*6 is 0x2FA, so the power byte lands at
 * record+0x360 and the quantity byte at record+0x363 -- inside
 * the DGROUP image (a neighbouring record's effects area), so
 * the read is reproduced as a DGROUP-relative byte read.
 * (An earlier note gave +0x2F4/+0x2F7; the disassembly shows
 * the address is slot*6 + the field offset, i.e. +0x360/+0x363.)
 * For a real slot the bytes are the item's power and quantity. */
static void combat_0b9b_weapon(dk_engine_state_t *st,
                               dk_char_record_t *rec, int slot,
                               int *power_out, int *qty_out)
{
    if (slot == 0x7F) {
        uint16_t rec_off =
            (uint16_t)((const uint8_t *)rec - (const uint8_t *)st);

        *power_out = (int)*(const uint8_t *)dk_eng_dgroup_ptr_c(
            st, (uint16_t)(rec_off + 0x360));
        *qty_out = (int)*(const uint8_t *)dk_eng_dgroup_ptr_c(
            st, (uint16_t)(rec_off + 0x363));
    } else if (slot >= DK_ITEM_SLOTS) {
        /* A save-persisted slot 8..254 is not the
         * original's 0x7F empty-hand read; report no weapon
         * instead of reading past items[8]. */
        *power_out = 0;
        *qty_out = 0;
    } else {
        *power_out = (int)rec->items[slot].power;
        *qty_out = (int)rec->items[slot].qty;
    }
}

/* 1c82:0985 -- canonical FUN name for dk_eng_attack (world.c calls
 * it by this name; the two are the same function). */
void dk_eng_FUN_1c82_0985(dk_engine_state_t *st, dk_char_record_t *a,
                          dk_char_record_t *b)
{
    dk_eng_attack(st, a, b);
}

/* 1c82:0b9b -- melee attack variant: the same shape as 0985 but
 * with no +0x22/hp guard, no monster (0x800/59e4) special case
 * and no class-mask check; the weights are 0x1DB4 / 0x1DBA and
 * the weapon contribution is *2, not *4.  The weapon bytes come
 * through combat_0b9b_weapon (see above) so the empty-handed
 * out-of-bounds read is preserved. */
void dk_eng_FUN_1c82_0b9b(dk_engine_state_t *st, dk_char_record_t *attacker,
                          dk_char_record_t *target)
{
    int hit_chance;
    int damage;
    int slot = attacker->held_weapon_slot;
    int power, qty;

    (void)dk_eng_FUN_1c82_000a(st, attacker, 0);
    hit_chance = ((int)attacker->level - (int)target->level) * 2;
    hit_chance += dk_eng_FUN_1c82_0506(st, &st->unk_1da8[12], attacker);
    if ((attacker->effect_flags & 0x00002000u) != 0)
        hit_chance += 0x14;
    combat_0b9b_weapon(st, attacker, slot, &power, &qty);
    hit_chance += qty * 2;
    if (dk_combat_random(100) <= hit_chance) {
        int base = dk_eng_FUN_1c82_0506(st, &st->unk_1da8[18], attacker) +
                   ((int)attacker->level - (int)target->level) * 2;
        int weapon = power + qty * 2;

        if ((attacker->effect_flags & 0x00002000u) != 0) {
            base += 0x14;
            weapon += weapon >> 1;
        }
        damage = base * weapon / 100;
        damage += dk_combat_random(damage + 1);
        if ((target->effect_flags & 0x00020000u) != 0)
            damage >>= 1;
        damage = dk_eng_FUN_1c82_0873(st, damage, attacker, target);
        if (damage > 0) {
            dk_eng_apply_damage(st, damage, attacker, target);
            dk_eng_level_up(st, attacker);
        }
    }
}

/* 1c82:0d14 -- spell-damage attack through an effect slot:
 * damage = fee_scale(attacker, spell_table[slot.spell_idx].amount,
 * 0x80) * (0506 (weights 0x1DC0) + (attacker.level -
 * target.level)*8) / 100, halved when the target's
 * effect-flags high bit 0 is set, less 0537(target, 0, 0).
 * The damage is zeroed when the spell is 3 (LIGHTNG) and 33a7
 * returns 0, or the spell is 11 and 33a7 returns nonzero (33a7
 * is called exactly once).  When positive it is applied (05d0)
 * and the attacker levels up. */
void dk_eng_FUN_1c82_0d14(dk_engine_state_t *st, dk_char_record_t *attacker,
                          dk_char_record_t *target,
                          dk_spell_effect_t *effect_slot)
{
    int spell_idx;
    if (!qol_friendly_allows(st, attacker, target, 1))
        return; /* blocked before armour/spell side effects */
    spell_idx = effect_slot->spell_idx;
    int base = dk_eng_FUN_1c82_0506(st, &st->unk_1da8[24], attacker);
    int fee = (int)dk_eng_fee_scale(
        st, attacker, dk_eng_spell_record(st, spell_idx)->amount,
        0x80);
    int damage = fee * (base + ((int)attacker->level -
                                (int)target->level) * 8) / 100;
    int v33a7 = dk_eng_FUN_1f9d_33a7(st, target);

    if ((target->effect_flags & 0x00010000u) != 0)
        damage >>= 1;
    damage -= dk_eng_FUN_1a4a_0537(st, target, 0, 0);
    if ((spell_idx == 3 && v33a7 == 0) ||
        (spell_idx == 11 && v33a7 != 0))
        damage = 0;
    if (damage > 0) {
        dk_eng_apply_damage(st, damage, attacker, target);
        dk_eng_level_up(st, attacker);
    }
}

/* 1c82:162b -- poison a target on a hit.  Only when `a` is not a
 * monster (effect high 0x800 clear) and `b` is not already
 * poisoned (effect high 0x1000 clear), and only for kinds 0, 1,
 * 0x1C, 0x23 and 0x36: on random(100 - 4*a.level) == 0 the
 * target gains the effect-flags high bit 0x1000, the "has been
 * poisoned" message (entry 52) is shown and an effect slot is
 * built (28a0:0096, spell 0x1D).  When the level is 25 or more
 * the random bound is <= 0, so dk_combat_random returns 0
 * without consuming a number and the test always passes. */
void dk_eng_FUN_1c82_162b(dk_engine_state_t *st, dk_char_record_t *a,
                          dk_char_record_t *b)
{
    int kind;

    if ((a->effect_flags & 0x08000000u) != 0)
        return;
    if ((b->effect_flags & 0x10000000u) != 0)
        return;
    kind = dk_combat_rec_kind_197(a);
    if (kind != 0 && kind != 1 && kind != 0x1C && kind != 0x23 &&
        kind != 0x36)
        return;
    if (dk_combat_random(100 - 4 * (int)a->level) != 0)
        return;
    b->effect_flags |= 0x10000000u;
    dk_eng_FUN_1a4a_03c7(st, b, combat_msg_string_byte(st, 52), 0xDD);
    dk_eng_effect_slot_build_2(st, b, 0x1D);
}

/* 1c82:16f2 -- attack loop over one record array: for each
 * alive record whose +0x59 countdown has expired, the target
 * is recs_b[(rec+0x5F & 0x7F)]; when the target-link bit
 * (0x80) and the record's effect-flags high bit 0x80 are both
 * set and the target is alive, the record poisons (162b) and
 * attacks (0985) it, then the target gains the effect-flags
 * high bit 0x80 (unless it is a monster, high 0x800, in which
 * case the countdown is just 5 - level/4) and the record's
 * countdown is set to ((class_mask & 0xF)*2 + 5) - level/4,
 * halved when the record is a monster with effect-flags low
 * bit 0x1000 set; the record's effect-flags high bit 0x80 is
 * cleared.  When the record's +0x40 is 5 or 0 it is turned
 * toward the target (1f99), its direction bytes are reset
 * (0x3D = 0, 0x40 = 10) and its slot state is cleared (064a).
 * The target link (+0x5F) is cleared either way.  A record
 * whose countdown has not expired just counts down. */
void dk_eng_FUN_1c82_16f2(dk_engine_state_t *st, dk_char_record_t *recs_a,
                          dk_char_record_t *recs_b, int count,
                          int base_idx)
{
    int i;

    for (i = 0; i < count; i++) {
        dk_char_record_t *rec = &recs_a[i];

        if (rec->hp_cur == 0)
            continue;
        if (dk_combat_rec_cnt_59(rec) != 0) {
            dk_combat_set_rec_cnt_59(
                rec, (uint8_t)(dk_combat_rec_cnt_59(rec) - 1));
            continue;
        }
        {
            /* Target-link byte is save-persisted; guard
             * corrupt index >3 (was wild dereference). */
            dk_char_record_t *target =
                (dk_combat_rec_tgt_5f(rec) & 0x7F) <= 3
                    ? &recs_b[dk_combat_rec_tgt_5f(rec) & 0x7F]
                    : NULL;

            if (target &&
                ((dk_combat_rec_tgt_5f(rec) & 0x80) != 0) &&
                ((rec->effect_flags & 0x00800000u) != 0) &&
                target->hp_cur != 0) {
                dk_eng_FUN_1c82_162b(st, rec, target);
                dk_eng_attack(st, rec, target);
                if ((target->effect_flags & 0x08000000u) == 0) {
                    int countdown =
                        ((int)(rec->class_mask & 0xF) * 2 + 5) -
                        ((int)rec->level >> 2);

                    target->effect_flags |= 0x00800000u;
                    if (((rec->effect_flags & 0x08000000u) != 0) &&
                        ((rec->effect_flags & 0x00001000u) != 0))
                        countdown >>= 1;
                    dk_combat_set_rec_cnt_59(rec, (uint8_t)countdown);
                    rec->effect_flags &= ~0x00800000u;
                } else {
                    dk_combat_set_rec_cnt_59(
                        rec, (uint8_t)(5 - ((int)rec->level >> 2)));
                }
                if (dk_combat_rec_40(rec) == 5 ||
                    dk_combat_rec_40(rec) == 0) {
                    dk_eng_FUN_1f9d_1f99(st, rec, target);
                    dk_combat_set_rec_dir_3d(rec, 0);
                    dk_combat_set_rec_40(rec, 10);
                    dk_eng_FUN_191b_064a(st, rec, i + base_idx);
                }
            }
            dk_combat_set_rec_tgt_5f(rec, 0);
        }
    }
}

/* 1c82:189e -- dk_eng_combat_tick: the party attacks, then the
 * monsters attack. */
void dk_eng_combat_tick(dk_engine_state_t *st)
{
    dk_eng_FUN_1c82_16f2(st, st->party_records, st->monster_records, 4,
                         0);
    dk_eng_FUN_1c82_16f2(st, st->monster_records, st->party_records, 4,
                         4);
}

/* ------------------------------------------------------------------ */
/* Segment 1e21 -- knockback.                                          */
/* ------------------------------------------------------------------ */

/* 1e21:0bd7 -- knock every party member back: *(i16*)(rec+0x20)
 * = -(random(n) + 8). */
void dk_eng_FUN_1e21_0bd7(dk_engine_state_t *st, int n)
{
    int i;

    for (i = 0; i < 4; i++)
        dk_combat_set_rec_i16_20(&st->party_records[i],
                                 (int16_t)(-(dk_combat_random(n) + 8)));
}
