/*
 * spells.h -- the Drakkhen spell system (Stage 2b part 2, SPELLS subsystem).
 *
 * Owns 73 functions (75 CSV rows minus the two spurious caseD_0 rows;
 * see NOTES.md): the spell-effect handlers and their far-pointer
 * dispatch table, the effect-slot builders, the cast path, the
 * passive-effect applier, the spell-targeting/UI family and the
 * main-screen click dispatcher.
 *
 * Conventions (see port/src/engine/README.md):
 *   - Every function takes dk_engine_state_t *st first and reaches
 *     DGROUP only through its named fields.
 *   - Function names are dk_eng_<name> where the decompile/CSV gives
 *     an established name, else dk_eng_FUN_<seg>_<off>.  Every
 *     function carries its original seg:off in a comment.
 *   - The engine never seeds its RNG: random(n) is dk_lcg_rand() % n
 *     (FUN_2429_000f wraps the LCG `rand`, 2fcc:0013), n < 1 gives 0.
 *     Never libc rand().
 *
 * Spell-record layout (CORRECTED -- see NOTES.md; records.h still
 * carries the old mislabels, the coordinator renames):
 *   +4 low byte  = class mask (low nibble) + flag bits 0x40/0x80
 *   +5 (high byte of the +4 word) = MP cost
 *   +6 (u16)     = effect duration; 0x8000 bit means per-level
 *   +8           = minimum level (records.h calls this mp_cost)
 *   +9           = amount; 0x80 bit means level-scaled (fee_scale)
 *   +10          = dispatch code (records.h calls this has_status):
 *                  0 = none, 1 = moving effect, 31 = dispel
 *   +11          = status-effect type id
 *   +12          = 1 only for LIGHTNG (bolt animation ticker)
 *   +13          = effect id, indexes the 35-entry handler table
 * Spell indexing is 1-based; slot 0 is the "no spell" dummy.  The ten
 * hidden records at DS:0x0A14 are spell-table slots 24..33 (phial
 * effect templates); dk_eng_spell_record() below covers 0..33.
 */

#ifndef DRAKKHEN_ENGINE_SPELLS_H
#define DRAKKHEN_ENGINE_SPELLS_H

#include "drakkhen/types.h"
#include "drakkhen/records.h"
#include "drakkhen/world.h"
#include "engine_state.h"
#include "combat/combat.h"  /* dk_eng_mover_t (191b:04b2/0a22 take it) */

/* ------------------------------------------------------------------ */
/* Effect-handler dispatch table (DS:0B56, 35 entries).                 */
/*                                                                     */
/* The original is one 35-entry far-pointer table at DS:0x0B56,        */
/* indexed by spell record +13 (effect_id); FUN_170e_1939 does         */
/* `lcall *0xb56(%bx)` with bx = effect_id * 4.  engine_state.h        */
/* still declares it as two fields (effect_table_0b56[16] at 0x0B56    */
/* and spell_effect_table[19] at 0x0B96); the coordinator merges       */
/* them.  The port cannot call through DOS far pointers, so the        */
/* dispatch table lives here as function pointers, in the same order   */
/* as the original table's targets (see spells.c).                     */
/* ------------------------------------------------------------------ */

typedef void (*dk_eng_spell_effect_handler_t)(dk_engine_state_t *st,
                                              dk_spell_effect_t *effects,
                                              dk_char_record_t *rec,
                                              int slot);

#define DK_SPELL_EFFECT_HANDLERS 35
extern const dk_eng_spell_effect_handler_t dk_eng_spell_effect_handlers[35];

/* Spell-table lookup covering slots 0..33 (the 24 declared slots plus
 * the ten hidden phial-template records at DS:0x0A14, which are the
 * contiguous continuation of the table). */
const dk_spell_record_t *dk_eng_spell_record(dk_engine_state_t *st, int idx);

/* ------------------------------------------------------------------ */
/* Spell system functions (73).  Segment:offset is the original.       */
/* ------------------------------------------------------------------ */

/* 170e:0006 -- select the current character (sets current_char_index
 * and current_char_ptr = party_records + idx * 0x19A). */
void dk_eng_FUN_170e_0006(dk_engine_state_t *st, int idx);

/* 170e:0028 -- if spell_target_selector names a target record whose
 * "monster" flag (effect_flags high 0x800) differs from the caster's,
 * resolve the spell hit through combat (FUN_1c82_0d14). */
void dk_eng_FUN_170e_0028(dk_engine_state_t *st, dk_char_record_t *rec,
                          dk_spell_effect_t *slot);

/* 170e:00c4 -- draw one effect slot's sprite (or status line) and
 * report its screen box.  `packed` is (record_idx << 4) | slot_idx
 * with bit 0x1000 selecting the party array over monsters.
 * out_w/out_h are set to 0, then filled by the sprite-size helper. */
void dk_eng_FUN_170e_00c4(dk_engine_state_t *st, uint16_t packed,
                          int *out_x, int *out_y, int *out_w, uint16_t *out_h);

/* 170e:0339 -- face the record toward the effect slot's target
 * (sets +0x3C direction, clears +0x3D), unless +0x40 == 0x0F. */
void dk_eng_FUN_170e_0339(dk_engine_state_t *st, dk_char_record_t *rec,
                          dk_spell_effect_t *slot);

/* 170e:03c6 -- moving-effect setup / arrival: while the caster's
 * status-active flag is clear, place the effect at the caster's
 * sprite position (offset by the 1f9d:0443 delta, default (0,-20))
 * and hand it to combat; once the flag is set, fire once (0339 and
 * +0x40 = 0x0F). */
void dk_eng_FUN_170e_03c6(dk_engine_state_t *st, dk_spell_effect_t *slot,
                          dk_char_record_t *rec);

/* 170e:049a -- per-slot driver for rec_0a (dispatch code): 1 runs the
 * moving effect (03c6); 31 runs the dispel path (helpers 1e21:0240,
 * clear status-active, clear fired_once and rec_0a). */
void dk_eng_FUN_170e_049a(dk_engine_state_t *st, dk_spell_effect_t *slot,
                          dk_char_record_t *rec);

/* 170e:0502 -- per-slot driver for rec_0b (status type): hit-test
 * through combat (191b:0a22), then the type switch (1 = LIGHTNG bolt
 * strike, 4/10/11/30/33/34 = targeted status, else clear). */
void dk_eng_FUN_170e_0502(dk_engine_state_t *st, dk_spell_effect_t *slot,
                          dk_char_record_t *rec, int record_idx);

/* 170e:0638 -- per-slot driver for rec_0c (LIGHTNG bolt animation):
 * advance the frame counter; when the frame table (DS:0x1D44) reads
 * -1, end the bolt (rec_0c = 0, light level -2, world redraw). */
void dk_eng_FUN_170e_0638(dk_engine_state_t *st, dk_spell_effect_t *slot,
                          dk_char_record_t *rec);

/* 170e:0673 -- remove effect slot `slot`: copy the highest non-empty
 * slot (scanning down from slot 7) over it, then zero the source. */
void dk_eng_FUN_170e_0673(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          int slot);

/* 170e:06d6 -- zero all eight effect durations of one record
 * (called by the damage routine when a character dies). */
void dk_eng_FUN_170e_06d6(dk_engine_state_t *st, dk_char_record_t *rec);

/* 170e:0710 -- over `count` records starting at `recs`, remove every
 * effect slot whose fired_once byte equals target+1 and whose
 * effect id is 10, 11 or 34 (clearing status-active first when the
 * slot carries a dispatch code). */
void dk_eng_FUN_170e_0710(dk_engine_state_t *st, dk_char_record_t *recs,
                          int target, int count);

/* 170e:07d9 -- effect handler 0: remove the slot, nothing else. */
void dk_eng_FUN_170e_07d9(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot);

/* 170e:07ed -- heal `rec` by `amount` (clamped to the missing HP),
 * showing the "gets <N> Hit points" message. */
void dk_eng_FUN_170e_07ed(dk_engine_state_t *st, dk_char_record_t *rec, int amount);

/* 170e:089b -- effect handler 1 (HEALMIN): heal party member
 * (slot fired_once - 1) by the level-scaled amount, remove slot. */
void dk_eng_FUN_170e_089b(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot);

/* 170e:0931 -- effect handler 30 (HEALMAJ): heal every living
 * same-faction party member by the level-scaled amount, remove slot. */
void dk_eng_FUN_170e_0931(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot);

/* 170e:09ce -- effect handler 2 (SPEED): while the duration runs,
 * set the save byte 0x02DF to 10 and the record word +0x32 to 3;
 * on expiry set them to 11 and 2 and remove the slot. */
void dk_eng_FUN_170e_09ce(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot);

/* 170e:0a25 spell_effect_applier -- the temporary-stat-buff engine:
 * on first fire add the spell amount to rec +0x48+stat_off, on
 * expiry subtract it and remove the slot.  Duration ticks down
 * every call. */
void dk_eng_spell_effect_applier(dk_engine_state_t *st, dk_spell_effect_t *effects,
                                 dk_char_record_t *rec, int slot, int stat_off);

/* 170e:0ac9 -- effect handler 3: applier, stat offset 0. */
void dk_eng_FUN_170e_0ac9(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot);
/* 170e:0ae6 -- effect handler 4: applier, stat offset 1. */
void dk_eng_FUN_170e_0ae6(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot);
/* 170e:0b04 -- effect handler 5: applier, stat offset 3. */
void dk_eng_FUN_170e_0b04(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot);
/* 170e:0b22 -- effect handler 6: applier, stat offset 4. */
void dk_eng_FUN_170e_0b22(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot);
/* 170e:0b40 -- effect handler 7: applier, stat offset 2. */
void dk_eng_FUN_170e_0b40(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot);
/* 170e:0b5e -- effect handler 8: applier, stat offset 5. */
void dk_eng_FUN_170e_0b5e(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot);

/* 170e:0b7c -- effect handler 9 (INVISIB): while active, clear effect_flags
 * low bit 0x2; on expiry set it and remove the slot. */
void dk_eng_FUN_170e_0b7c(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot);

/* 170e:0beb -- set (set != 0) or clear (set == 0) the given
 * low/high effect_flags masks on party[idx] or monster[idx],
 * chosen by the `rec` argument's "monster" flag (high 0x800). */
void dk_eng_FUN_170e_0beb(dk_engine_state_t *st, dk_char_record_t *rec, int set,
                          uint16_t low_mask, uint16_t high_mask, int idx);

/* 170e:0c82 -- effect handler 10: targeted flag effect, low mask
 * 0x200, target = party/monster (fired_once - 1).  Fires through
 * 0beb while the duration runs; clears on expiry. */
void dk_eng_FUN_170e_0c82(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot);
/* 170e:0d2a -- effect handler 11: as 0c82 with low mask 0x400. */
void dk_eng_FUN_170e_0d2a(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot);

/* 170e:0dd2 -- effect handler 12: while active, set effect_flags
 * low bit 0x1; on expiry clear it and remove the slot. */
void dk_eng_FUN_170e_0dd2(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot);
/* 170e:0e41 -- effect handler 13: while active, set effect_flags
 * low bit 0x800; on expiry clear it and remove the slot. */
void dk_eng_FUN_170e_0e41(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot);

/* 170e:0eb0 improv_stat_handler -- effect handler 16 (IMPROV):
 * +1 to a random stat (unclamped), HP set to 1 (yes -- the
 * original really does that), 1/40 chance of -1 level. */
void dk_eng_improv_stat_handler(dk_engine_state_t *st, dk_spell_effect_t *effects,
                                dk_char_record_t *rec, int slot);

/* 170e:0ef6 -- effect handler 15 (TELEPOR): redeploy the record
 * with a random faction (0..npc_record_count-1), or run the
 * screens fallback when unk_6984 is set; remove the slot. */
void dk_eng_FUN_170e_0ef6(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot);

/* 170e:0f3a -- effect handler 14 (ANTIMAG): while active, clear the
 * global "magic allowed" bit (unk_6976 bit 0x80); on expiry set it
 * and remove the slot. */
void dk_eng_FUN_170e_0f3a(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot);

/* 170e:0f9f -- show message-table entry 10, 11 or 12 ("The spell
 * has no effect." / "The doors are closing." / "The doors are
 * opening.") for `which` 0, 1 or 2. */
void dk_eng_FUN_170e_0f9f(dk_engine_state_t *st, int which);

/* 170e:100a -- effect handler 17 (UNLOCK): open every closed door
 * of the caster's faction (both directions of each door pair),
 * set the save word 0x031C to 1, report via 0f9f. */
void dk_eng_FUN_170e_100a(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot);
/* 170e:10df -- effect handler 18 (LOCK): close every open door of
 * the caster's faction, set the save word 0x031C to 0, report. */
void dk_eng_FUN_170e_10df(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot);

/* 170e:11ad -- effect handler 19: the dummy spell's effect --
 * melee-attack monster (fired_once - 1) through combat. */
void dk_eng_FUN_170e_11ad(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot);

/* 170e:1204 -- effect handler 20 (RESTORE): +1 level, up to the
 * highest level reached; remove the slot. */
void dk_eng_FUN_170e_1204(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot);

/* 170e:1229 -- effect handler 21 (LIGHT): +2 light level on first
 * fire, -2 on expiry; remove the slot. */
void dk_eng_FUN_170e_1229(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot);

/* 170e:1295 -- effect handler 22 (SHIELD): on first fire set the
 * shield byte (+0x5D) and announce it; on expiry clear the byte
 * and announce the end.  Sets effect_flags high 0x4000 in both
 * branches (never cleared here). */
void dk_eng_FUN_170e_1295(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot);

/* 170e:13a7 -- effect handler 23 (RESUREC): resurrect every dead
 * party member (HP 1, Recuperation flags, 1/8 chance of -1 to a
 * random base stat, redeploy with the caster's faction). */
void dk_eng_FUN_170e_13a7(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot);

/* 170e:143f -- effect handler 24 (poison): every 40-49 ticks deal
 * 1 damage (1/4 chance of the "has been poisoned" message);
 * ends when the duration expires, the victim dies, or the cure
 * flag (effect_flags high 0x40) is set -- clearing high 0x40 and
 * high 0x1000 on the way out. */
void dk_eng_FUN_170e_143f(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot);

/* 170e:1544 -- effect handler 25: while active, set effect_flags
 * low bit 0x4000; on expiry clear it and remove the slot. */
void dk_eng_FUN_170e_1544(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot);
/* 170e:15b3 -- effect handler 26: while active, set effect_flags
 * low bit 0x8000; on expiry clear it and remove the slot. */
void dk_eng_FUN_170e_15b3(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot);
/* 170e:1622 -- effect handler 27: while active, set effect_flags
 * high bit 0x1; on expiry clear it and remove the slot. */
void dk_eng_FUN_170e_1622(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot);
/* 170e:1691 -- effect handler 28: while active, set effect_flags
 * high bit 0x2; on expiry clear it and remove the slot. */
void dk_eng_FUN_170e_1691(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot);

/* 170e:1700 -- effect handler 29 (LIGHTNG): remove the slot. */
void dk_eng_FUN_170e_1700(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot);

/* 170e:1714 -- effect handler 31 (DISPELL): if unk_0cd8 is clear,
 * roll (0506 score / 2 + level * 2) against random(100); on
 * success damage the first TWO monster records of the player's
 * faction by random(level * 10) each -- two, not four: the
 * original loop bound is 0x641A, a faithful quirk. */
void dk_eng_FUN_170e_1714(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot);

/* 170e:17f9 -- effect handler 32 (CURE): announce "cures the
 * group" and set the cure flag (effect_flags high 0x40) on every
 * living same-faction party member; remove the slot. */
void dk_eng_FUN_170e_17f9(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot);

/* 170e:187f -- effect handler 33 (ANTIMAT): remove the slot. */
void dk_eng_FUN_170e_187f(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot);

/* 170e:1893 -- effect handler 34 (BLINDNE): as 0c82 with high
 * mask 0x8000. */
void dk_eng_FUN_170e_1893(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot);

/* 170e:1939 -- dispatch one effect slot through the handler table
 * by its spell's effect id. */
void dk_eng_FUN_170e_1939(dk_engine_state_t *st, dk_spell_effect_t *effects,
                          dk_char_record_t *rec, int slot);

/* 170e:1990 -- drive every effect slot of `count` records starting
 * at `recs`: refresh the low flag bits 0x0600 first, then per slot
 * dispatch on rec_0a (049a), rec_0b (0502), rec_0c (0638) or
 * rec_0d (1939); clear status-active afterwards unless +0x3F or
 * +0x40 is 0x0F. */
void dk_eng_FUN_170e_1990(dk_engine_state_t *st, dk_char_record_t *recs, int count);

/* 170e:1aca -- drive the party's effects, then the monsters'. */
void dk_eng_FUN_170e_1aca(dk_engine_state_t *st);

/* 170e:1aeb -- first free effect slot of a record (0..7), or 8. */
int dk_eng_FUN_170e_1aeb(dk_engine_state_t *st, dk_char_record_t *rec);

/* 170e:1b21 -- cast spell `spell_idx` from `rec` toward (x, y):
 * MP check (halved when effect_flags high 0x8 is set), duration
 * from fee_scale, slot build, MP spend, status-active flag. */
void dk_eng_FUN_170e_1b21(dk_engine_state_t *st, dk_char_record_t *rec,
                          int spell_idx, int x, int y);

/* 170e:1cf0 -- portrait-bar click at screen x: if that party
 * member is alive and a button is down, clear unk_08c2 and set
 * unk_698a to the member index. */
void dk_eng_FUN_170e_1cf0(dk_engine_state_t *st, int x);

/* 170e:1d36 -- build a dummy-spell (arrow/bolt) effect slot flying
 * to (x, y) and set status-active; sound 0x0E. */
void dk_eng_FUN_170e_1d36(dk_engine_state_t *st, dk_char_record_t *rec, int x, int y);

/* 170e:1dcb -- hit-test a click (x, y): the lowest living
 * same-faction party member (other than the current one) whose
 * sprite box contains the point, else (when check_monsters) 1 if
 * a monster box contains it, else -1. */
int dk_eng_FUN_170e_1dcb(dk_engine_state_t *st, int x, int y, int check_monsters);

/* 170e:1ed1 -- 3D-view click: button 1 casts/attacks through
 * 1537; button 2 selects the clicked party member or moves the
 * current character toward the click. */
void dk_eng_FUN_170e_1ed1(dk_engine_state_t *st, int button, int x, int y);

/* 170e:1f77 click_dispatcher -- the main-screen click dispatcher:
 * hit-tests the 9-zone table and routes the click (3D view,
 * portraits, spell bar, dialogue area, portrait bar). */
void dk_eng_click_dispatcher(dk_engine_state_t *st);

/* 1c82:1027 -- toggle spell/weapon mode: entering weapon mode
 * stashes the selected spell in +0x38, selects spell 0 and sets
 * the spell bound to 1; leaving restores the spell and sets the
 * bound to 32.  Always ORs 0x11 into +0x39. */
void dk_eng_FUN_1c82_1027(dk_engine_state_t *st, dk_char_record_t *rec);

/* 1c82:1099 -- select the previous castable spell (MP, level and
 * class tests); 1 on success, 0 (selection restored) on failure. */
int dk_eng_FUN_1c82_1099(dk_engine_state_t *st, dk_char_record_t *rec);

/* 1c82:113d -- select the next castable spell; 1 on success, 0
 * (selection restored) on failure. */
int dk_eng_FUN_1c82_113d(dk_engine_state_t *st, dk_char_record_t *rec);

/* 1c82:11eb -- spell-bar click at (x, y): left half steps to the
 * previous spell, right half to the next (button 2, debounced);
 * button 1 selects the character and toggles spell/weapon mode. */
void dk_eng_FUN_1c82_11eb(dk_engine_state_t *st, int x, int y);

/* 1c82:1537 -- act at (x, y) for party member `idx`: in spell
 * mode cast the selected spell; in weapon mode fire the bow
 * (1/3 chance, then clear the acted flag) or attack/move through
 * the world routine.  Sets the acted flag except on the bow path. */
void dk_eng_FUN_1c82_1537(dk_engine_state_t *st, int idx, dk_char_record_t *rec,
                          int x, int y);

/* 1c82:18cd -- auto-act driver: while the global auto-act flag
 * (unk_6976 bit 0x20) is set, every living party member that has
 * not acted picks a random living same-faction monster (kind != 6)
 * and acts on it through 1537. */
void dk_eng_FUN_1c82_18cd(dk_engine_state_t *st);

/* 28a0:0009 spell_tick -- read the byte at rec + idx*6 + 0x95
 * (magic_items[idx].variant), decrement it if > 0, return the
 * ORIGINAL value. */
int dk_eng_spell_tick(dk_engine_state_t *st, dk_char_record_t *rec, int idx);

/* 28a0:0043 effect_slot_build -- fill an effect slot from a spell
 * record: fired_once = 0, rec_0a..rec_0d = spell +10..+13,
 * x/y = the given coordinates. */
void dk_eng_effect_slot_build(dk_engine_state_t *st, dk_spell_effect_t *slot,
                              const dk_spell_record_t *spell, int x, int y);

/* 28a0:0096 effect_slot_build_2 -- apply spell `spell_idx` to
 * `rec` (phial/ring path): spell 1 heals 8 directly, otherwise
 * build a 50-tick slot at the record's sprite position. */
void dk_eng_effect_slot_build_2(dk_engine_state_t *st, dk_char_record_t *rec,
                                int spell_idx);

/* 28a0:00db spell_record_indexer -- the tail of effect_slot_build_2
 * as its own entry point: build a 50-tick slot for `spell_idx` in
 * the given slot of `rec`.  In the binary this is an alternate
 * entry into effect_slot_build_2's body (no prologue, no callers);
 * the port implements it as a real function which
 * effect_slot_build_2 calls after finding the free slot. */
void dk_eng_spell_record_indexer(dk_engine_state_t *st, dk_char_record_t *rec,
                                 int slot, int spell_idx);

/* 28a0:016f -- passive-effect applier (magic items): set or clear
 * one of 14 effects by id (2..15): eight effect_flags bits and
 * six +0x48..+0x4D byte counters (+/-2).  Ids outside 2..15 do
 * nothing; `unused` (magic-item byte 2 >> 5) is never read. */
void dk_eng_FUN_28a0_016f(dk_engine_state_t *st, dk_char_record_t *rec,
                          int effect, int enable, int unused);

/* 28a0:0448 -- apply/remove a magic item's effect: type 0
 * spellbook (toggle worn bit, open the spellbook screen), types
 * 1/3 passive applier (016f), type 2 phial (drink: decrement the
 * variant byte, build the mapped spell's slot), type 4 (light
 * level +4 / 0), type 5 (+0x41 marker).  Always sets unk_676a. */
void dk_eng_FUN_28a0_0448(dk_engine_state_t *st, dk_char_record_t *rec,
                          int slot, int enable);

/* 28a0:0598 -- empty stub in the original (a single retf, called
 * once from main init); kept as an empty function. */
void dk_eng_FUN_28a0_0598(dk_engine_state_t *st);

/* ------------------------------------------------------------------ */
/* External functions owned by other subsystems -- prototypes per      */
/* SIGNATURES.md; integration reconciles.  Never defined here.         */
/* ------------------------------------------------------------------ */

/* --- helpers --- */

/* 1a4a:07fb fee_scale -- if (value & mask), value becomes
 * rec->level * (value & ~mask); else value unchanged. */
uint16_t dk_eng_fee_scale(dk_engine_state_t *st, dk_char_record_t *rec,
                          uint16_t value, uint16_t mask);

/* 1f9d:0443 -- moving-effect delta: writes the (dx, dy) offset for
 * a flying effect and a third value the caller never reads.
 * Parameter order is the ORIGINAL's (out_extra, out_dx, out_dy). */
void dk_eng_FUN_1f9d_0443(dk_engine_state_t *st, dk_char_record_t *rec,
                          int *out_extra, int *out_dx, int *out_dy);

/* 1c82:0506 -- weighted stat score: sum over six stat accessors of
 * (stat - 2) * weights[i], >> 4.  The caller passes a 6-byte
 * weights table (DISPELL uses DS:0x1DC6). */
int dk_eng_FUN_1c82_0506(dk_engine_state_t *st, const uint8_t *weights,
                         dk_char_record_t *rec);

/* 1a4a:060e -- heal: hp_cur += amount (byte arithmetic, wraps),
 * set effect_flags high 0x4000, clamp to hp_max. */
void dk_eng_FUN_1a4a_060e(dk_engine_state_t *st, dk_char_record_t *rec, int amount);

/* 1a4a:0730 -- itoa: decimal string for the 32-bit (lo, hi) value,
 * written into the DS:0x59E8 buffer; returns the buffer. */
char *dk_eng_FUN_1a4a_0730(dk_engine_state_t *st, int lo, int hi);

/* 1e21:0240 -- dispel helper (far-pointer setter; exact behaviour
 * owned by helpers). */
void dk_eng_FUN_1e21_0240(dk_engine_state_t *st, dk_char_record_t *rec);

/* 2d8c:0085 -- sprite dimensions from a packed sprite table:
 * reads the entry for `sprite`, returns width (byte0 << 4) and a
 * packed height word. */
void dk_eng_FUN_2d8c_0085(dk_engine_state_t *st, int sprite, dk_farptr_t table,
                          int *w_out, uint16_t *h_out);

/* --- combat --- */

/* 1c82:0d14 -- resolve a spell hit: damage from the slot's spell
 * amount, the attacker's 0506 score and the level difference,
 * halved by the target's high flag 0x1, minus armour; spell 3
 * and spell 11 have immunity conditions. */
void dk_eng_FUN_1c82_0d14(dk_engine_state_t *st, dk_char_record_t *attacker,
                          dk_char_record_t *target, dk_spell_effect_t *slot);

/* 1c82:0b9b -- melee attack of `target` by `rec`. */
void dk_eng_FUN_1c82_0b9b(dk_engine_state_t *st, dk_char_record_t *rec,
                          dk_char_record_t *target);

/* 1f9d:25f2 -- set a record's faction byte (+0x3B) and (re)deploy
 * it in the world. */
void dk_eng_FUN_1f9d_25f2(dk_engine_state_t *st, dk_char_record_t *rec,
                          uint8_t faction);

/* 191b:04b2 -- launch a moving effect slot. */
void dk_eng_FUN_191b_04b2(dk_engine_state_t *st, dk_eng_mover_t *mover);

/* 191b:0a22 -- hit test for a status effect; nonzero means no hit. */
int dk_eng_FUN_191b_0a22(dk_engine_state_t *st, dk_eng_mover_t *mover,
                         unsigned int flags, uint16_t faction);

/* 191b:0ef9 -- monster hit test: returns the hit monster's index
 * ORed with 0x2000, or 0.  `rect` is four i16 words (x0, y0, x1,
 * y1); `skip_idx` excludes one monster (4 = none), `flag` selects
 * the bounds computation. */
unsigned int dk_eng_FUN_191b_0ef9(dk_engine_state_t *st, int16_t *rect,
                                  int skip_idx, uint16_t faction, int flag);

/* 1a4a:0646 -- damage: hp_cur -= amount (floored at 0), set
 * effect_flags high 0x6000; on death zero the effect durations,
 * clear effect_flags low 0x0E00 and (for monsters) run the death
 * screens path. */
void dk_eng_FUN_1a4a_0646(dk_engine_state_t *st, dk_char_record_t *rec, int amount);

/* --- world --- */

/* 1564:000c -- world redraw/refresh after a state change. */
void dk_eng_FUN_1564_000c(dk_engine_state_t *st);

/* 1564:00b8 -- door query: for faction `faction` and door index
 * `idx`, write the door flags byte and the paired-faction value
 * to the out parameters. */
void dk_eng_FUN_1564_00b8(dk_engine_state_t *st, int faction, int idx,
                          int *out1, int *out2);

/* 1564:00fc -- door write: set door `idx` of faction `a` to
 * `flags`, paired with `other`. */
void dk_eng_FUN_1564_00fc(dk_engine_state_t *st, int faction, int idx,
                          uint8_t b, int v);

/* 1564:04ab -- move/attack toward (x, y) for party member `idx`
 * (applies the -0x40/-3 screen-to-sprite adjustment itself). */
void dk_eng_FUN_1564_04ab(dk_engine_state_t *st, dk_char_record_t *rec, int idx,
                          int x, int y);

/* 1564:01f7 -- zone hit test: 1-based index of the zone
 * containing (x, y), or 0. */
int dk_eng_FUN_1564_01f7(int x, int y, const int16_t *rects, int count);

/* --- screens --- */

/* 1a4a:033d dialogue_line_builder -- show the message `msg` as a
 * dialogue line with `code` (screens form; the message is a plain
 * host string, resolved from its far pointer before calling). */
void dk_eng_dialogue_line_builder(dk_engine_state_t *st, const char *msg,
                                  unsigned int code);

/* 1a4a:03c7 -- show a message for a character (name-prefixed):
 * (rec, message, code).  The message is a plain host string
 * pointer, NOT a far pointer: one call site (07ed) builds its
 * message in a stack buffer and passes its address, so the port's
 * flattened form is `const char *`; message-table entries are
 * resolved to host pointers before calling.  (SIGNATURES.md's
 * `msg_farptr` form cannot express the stack-buffer call;
 * flagging as a correction in NOTES.md.) */
void dk_eng_FUN_1a4a_03c7(dk_engine_state_t *st, dk_char_record_t *rec,
                          const char *msg, int code);

/* 2435:0f25 -- spellbook screen for a spellbook item. */
void dk_eng_FUN_2435_0f25(dk_engine_state_t *st, dk_char_record_t *rec,
                          int param, int mode);

/* 11dc:0cd8 temple_service -- temple service for party member idx. */
void dk_eng_temple_service(dk_engine_state_t *st, int idx);

/* 11dc:0955 -- screens fallback used by the TELEPOR handler when
 * unk_6984 is set. */
void dk_eng_FUN_11dc_0955(dk_engine_state_t *st);

/* --- sound (sound workstream) --- */

/* Sound event by id (the original calls FUN_28f9_0178; ids used
 * here: 0x17 cast, 0x0E bow, 0x0B/7 bolt strike, 4 door). */
void dk_eng_sound_event(dk_engine_state_t *st, int id);

/* --- renderer / dosbios --- */

/* 2ca0:0190 sprite blitter.  Push order is (mode, x, y, dst, src):
 * the FIRST far pointer is the framebuffer (destination) and the
 * SECOND is the sprite table (source) -- the decompile body proves
 * it (param_4 is indexed with the 320-byte row stride, param_5 is
 * indexed by (mode & 0xFFF) * 4 as a sprite-offset table).
 * SIGNATURES.md names these two parameters (src, dst) in the
 * opposite order; integration should fix the names there. */
void dk_eng_FUN_2ca0_0190(int mode, int x, int y,
                          dk_farptr_t dst, dk_farptr_t src);

/* 2cf6:0004 -- draw a line from (x0, y0) to (x1, y1) in colour
 * (no `st`: the port's line primitives are stateless). */
void dk_eng_FUN_2cf6_0004(int x0, int y0,
                          int x1, int y1, int color);

#endif /* DRAKKHEN_ENGINE_SPELLS_H */
