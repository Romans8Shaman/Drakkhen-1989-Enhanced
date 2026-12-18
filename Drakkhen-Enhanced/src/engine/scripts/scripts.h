/* scripts.h -- the Drakkhen script system (Stage 2b part 2, scripts
 * workstream).
 *
 * What this is, in plain terms: the game runs small programs ("scripts")
 * stored in the zone files (REG.7C1, one chunk per zone).  A script is a
 * list of records; each record is either a test ("is this condition
 * true?"), an assignment ("set that variable"), an action ("spawn a
 * monster", "give the player a sword", "show this line of dialogue") or
 * a control record (loops, counted blocks, calls into another script).
 * This file ports the whole interpreter: the record dispatcher
 * (2645:0a3b), the condition/action evaluator (2645:0535), the
 * comparison and bitfield helpers, the scripted-action dispatcher
 * (2435:1054), the event/hazard tick (2435:0bd2), the reward handlers
 * (2435:0924/09e2/0ae4), the save/load of script state (OBJET.SAV,
 * ACTIV.SAV) and the building dispatcher (1f9d:07c9).
 *
 * The script-data format is documented in SCRIPT_FORMAT.md (same
 * directory).  Function-by-function notes, divergences and open items
 * are in NOTES.md.
 *
 * State: every function takes dk_engine_state_t *st (DGROUP) first.
 * The script pointers in DGROUP (unk_6d98 etc.) are far pointers in
 * the original; in the port their OFFSET words hold byte offsets into
 * two malloc'd buffers owned by this module (the loaded REG chunk and
 * the OBJET variable file), and their segment words are unused (set
 * to 0 by the loaders).  The two buffer bases are module statics --
 * a 64-bit pointer cannot fit in a dk_farptr_t, so this is the one
 * sanctioned exception to "no second copy of a global"; the DGROUP
 * offset words remain the single source of truth for every position
 * (cursor, stack top, variable base).  If the coordinator later adds
 * native-pointer fields to dk_engine_state_t, only the two accessor
 * helpers in scripts.c need to change.
 *
 * Buffers carry 256 bytes of zeroed slack on each side: the original
 * relied on far-heap slack for its stack (6db0) and second array
 * (6dbe), both of which point at end-of-buffer in the shipped data
 * files.  Reads/writes that would run past the slack return 0 / are
 * dropped (the original read heap garbage or corrupted the heap
 * there); see NOTES.md "Divergences".
 *
 * Every function carries its original segment:offset in a comment,
 * plus the Ghidra FUN_ name where it was renamed.
 */

#ifndef DRAKKHEN_ENGINE_SCRIPTS_H
#define DRAKKHEN_ENGINE_SCRIPTS_H

#include <stddef.h>
#include <stdint.h>

#include "drakkhen/records.h" /* dk_char_record_t, dk_item_t */
#include "drakkhen/types.h"   /* u8/u16/u32, dk_farptr_t */
#include "engine_state.h"     /* dk_engine_state_t */
#include "sound_game.h"       /* dk_sound_play_song, dk_inventory_exit_restore */

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ */
/* Script-engine core (segment 2645).                                  */
/* ------------------------------------------------------------------ */

/* 2645:0001 -- FUN_2645_0001: advance the script cursor by `n` words
 * and add `n` to the 32-bit position counter (unk_6dac/unk_6dae).
 * Both additions are 16-bit (the position add zero-extends `n`, as
 * the original's add/adc pair does). */
void dk_eng_script_advance(dk_engine_state_t *st, int n);

/* 2645:001c -- FUN_2645_001c: pointer to script word `idx` (base +
 * idx*2, 16-bit wrap).  The second argument is ignored by the
 * original (kept for call-site shape).  Returns NULL if the resolved
 * offset is outside the loaded chunk (plus slack); the original
 * would dereference a wild pointer there. */
uint8_t *dk_eng_script_ptr_at(dk_engine_state_t *st, int idx, int unused_hi);

/* 2645:0031 -- FUN_2645_0031: seek the script cursor to word `idx`
 * and set the 32-bit position counter to (hi:idx). */
void dk_eng_script_seek(dk_engine_state_t *st, int idx, int hi);

/* 2645:0056 -- FUN_2645_0056: read the script value stack at depth
 * `idx` below the top (index masked to 9 bits). */
uint16_t dk_eng_script_stack_read(dk_engine_state_t *st, int idx);

/* 2645:0073 -- FUN_2645_0073: read the second script array (6dbe)
 * at index `idx` (no masking). */
uint16_t dk_eng_script_array2_read(dk_engine_state_t *st, int idx);

/* 2645:0086 -- FUN_2645_0086: evaluate a kind-1 condition record at
 * the cursor and advance past it (by `advance` words if the result
 * is true, else by 3).  NOTE: the comparison it calls (2435:01f2)
 * is a stub that always returns 1, so the result is constant: 1
 * unless the record's bit 31 is set.  Preserved faithfully. */
void dk_eng_script_cond(dk_engine_state_t *st, int advance);

/* 2645:016c -- FUN_2645_016c: a counted block (kind-0 type-0 record).
 * If the record's count byte is 0, skip the whole block (`advance`
 * words); otherwise decrement the count IN THE LOADED BUFFER and
 * enter the block (advance 2 words). */
void dk_eng_script_counted_block(dk_engine_state_t *st, int advance);

/* 2645:019a -- FUN_2645_019a: reset a counted block's counter: the
 * word after the record at `idx` becomes (v<<8)|v where v is its
 * old bits 8..14 (the stored original count).  Second argument
 * ignored (kept for call-site shape). */
void dk_eng_script_reset_count(dk_engine_state_t *st, int idx, int unused);

/* 2645:01d6 -- FUN_2645_01d6: disable a counted block: clear the low
 * byte of the word after the record at `idx`, keeping the stored
 * original count in the high byte.  Second argument ignored. */
void dk_eng_script_clear_count(dk_engine_state_t *st, int idx, int unused);

/* 2645:0219 -- FUN_2645_0219: the script comparison operator.  Pure
 * function (no state).  op: 0 ==, 1 near (|a-b|<=2), 2 >=, 3 <=,
 * 4 !=, 5 far (|a-b|>2), 6 <, 7 >; op > 7 returns 0.  All signed;
 * near/far wrap near 32767 exactly as the original's 16-bit adds. */
int dk_eng_script_compare(int a, int op, int b);

/* 2645:02cf -- FUN_2645_02cf: the script arithmetic helper.  Pure
 * function.  op: 0 return b, 1 a-b, 2 a+b, 3 a/b (signed, 0 if
 * b==0), 4 a*b (low word), 5 a|b, 6 a&b, 7 a^b; op > 7 returns 0. */
int dk_eng_script_arith(int a, int op, int b);

/* 2645:0334 -- FUN_2645_0334: bitfield extract from script variable
 * `var`: spec low nibble = start bit, high nibble = end bit.
 * `sign_ext` sign-extends from the field's top bit.  Fields may
 * span the word boundary (end <= start reads two words).  The mask
 * tables are read with the original's exact over-read behaviour
 * for out-of-range indices (see NOTES.md). */
int dk_eng_script_extract(dk_engine_state_t *st, int var, int spec,
                          int sign_ext);

/* 2645:03f4 -- FUN_2645_03f4: bitfield insert into script variable
 * `var` (same spec layout as 0334).  `sign_ext` selects signed
 * clamping (to the field's signed range) instead of unsigned
 * clamping (to 0..max). */
void dk_eng_script_insert(dk_engine_state_t *st, int var, int spec,
                          int sign_ext, int value);

/* 2645:0535 -- FUN_2645_0535: the script condition/action evaluator.
 * Reads the record at the cursor; `mode` != 0 tests a condition
 * (result into unk_6db8, failed tests zero the advance), `mode` ==
 * 0 executes an assignment.  The record's type nibble selects how
 * the operands resolve and where the result goes (see
 * SCRIPT_FORMAT.md).  This is the LFSR's only caller: mode2 == 6
 * replaces the second operand with dk_lfsr_rand() % operand. */
void dk_eng_script_eval(dk_engine_state_t *st, int mode, int advance);

/* 2645:0977 -- FUN_2645_0977: resolve a 12-bit script operand:
 * bits 0x4000/0x8000 of the raw value route it through the value
 * stack (0056) / second array (0073). */
int dk_eng_script_resolve(dk_engine_state_t *st, int value);

/* 2645:09a9 -- FUN_2645_09a9: resolve a 32-bit script operand
 * (returns a 32-bit value, not the 16-bit value Ghidra rendered).
 * Bits 0x4000/0x8000 of `hi` route the low word through 0056/0073;
 * if either bit is set the result is read from the u32 array
 * (6da4) at that index instead. */
uint32_t dk_eng_script_resolve32(dk_engine_state_t *st, int lo, int hi);

/* 2645:0a3b -- FUN_2645_0a3b: the script dispatcher loop.  Seeks to
 * word `idx` (position counter (hi:idx)) and runs records until a
 * type-9 record returns.  The original returns AX = 9 on exit, but
 * no caller observes it, so this is void.  A kind-0 record with a
 * type nibble > 9 loops forever without advancing in the original,
 * and type 5/6/7 recursion is uncapped there -- both only on
 * corrupt REG data (valid chunks never do either).  The guard
 * below bounds both in every run (Stage 52; previously headless
 * only, so interactive corrupt data hung / crashed). */
void dk_eng_script_run(dk_engine_state_t *st, int idx, int hi);

/* Corrupt-REG guard (Stage 2l headless, Stage 52 interactive).
 * Always enforced: one top-level dk_eng_script_run (nested type
 * 5/6/7 calls share the budget) may execute at most 1,048,576
 * records and nest at most 256 deep -- orders of magnitude past
 * any valid chunk (the largest shipped program is 2,155 words;
 * measured entry runs are far smaller, see NOTES.md), so valid
 * scripts are untouched.  Arming it with an abort fn (headless)
 * makes a trip call `abort_fn(abort_ctx)`, which must not return
 * (the executable longjmps out and exits 3, as with the
 * input-wait watchdog); if it does return, or no abort fn is
 * armed (interactive play), the corrupt run unwinds immediately
 * and play continues.  This is the only bound that can interrupt
 * a corrupt script: it never pumps input, so the pump-counting
 * watchdog cannot see it.  Disarming resets the depth counter
 * (so a longjmp out of a tripped run leaves no stale depth
 * behind) but keeps the last-run statistics for reporting. */
typedef void (*dk_eng_scripts_guard_abort_fn)(void *ctx);
void dk_eng_scripts_set_headless_guard(
    int enabled, dk_eng_scripts_guard_abort_fn abort_fn, void *abort_ctx);
/* Why the guard last tripped: 0 = never, 1 = record budget,
 * 2 = recursion depth.  Kept after the trip for reporting. */
int dk_eng_scripts_guard_reason(void);
/* Records executed / deepest nesting of the last top-level run
 * (tracked whether or not the guard is enabled). */
unsigned long dk_eng_scripts_last_run_records(void);
int dk_eng_scripts_last_run_max_depth(void);

/* 2645:0c5b -- FUN_2645_0c5b: run the loaded chunk's entry script
 * (the word index in the chunk header at +8).  Does nothing if no
 * chunk is loaded. */
void dk_eng_script_run_entry(dk_engine_state_t *st);

/* 2645:0c6f -- FUN_2645_0c6f: load a zone script chunk: read
 * reg.7c1 from `game_dir`, decode chunk `chunk`, install it as the
 * current script program and set the DGROUP script pointers from
 * its header.  Returns 1 on success, 0 if the file/chunk cannot be
 * loaded (the original would crash; the port fails cleanly -- see
 * NOTES.md).  On success a previously loaded chunk is freed and
 * replaced; on failure it is left installed untouched (the zone
 * loader 13ad:1205 frees it explicitly on failure, so a failed
 * zone transition cannot run the previous zone's script). */
int dk_eng_script_load_chunk(dk_engine_state_t *st, const char *game_dir,
                             int chunk);

/* 2645:0cf8 -- FUN_2645_0cf8: free the loaded script chunk. */
void dk_eng_script_free_chunk(dk_engine_state_t *st);

/* 2645:0d09 -- FUN_2645_0d09: load the script-variable file
 * (objet.sav, exactly 0xD2 bytes) from `game_dir` and set the
 * variable-array pointers from its header.  Returns 1 on success,
 * 0 if the file is missing or short (the allocated buffer is kept,
 * as in the original). */
int dk_eng_script_load_vars(dk_engine_state_t *st, const char *game_dir);

/* 2645:0d09 -- FUN form: load the script-variable file named by
 * `filename` (in the original the 139f case-2 caller passes
 * filename-table entry 8, the OBJET.SAV name) from the installed
 * game dir.  Returns 1 on success, 0 if the file is missing or
 * short.  Faithful adapter with no live port caller: helpers and
 * main call dk_eng_script_load_vars directly. */
int dk_eng_FUN_2645_0d09(dk_engine_state_t *st, const char *filename);

/* 2645:0e18 -- FUN_2645_0e18: free the script-variable buffer. */
void dk_eng_script_free_vars(dk_engine_state_t *st);

/* 2645:0e29 -- FUN_2645_0e29: copy a script-state group INTO the
 * script array: for each of the group's `count` entries, write
 * values[i] into the script word at indices[i].  `group` points at
 * a 10-byte struct { u16 count; farptr indices; farptr values }
 * inside DGROUP (see SCRIPT_FORMAT.md). */
void dk_eng_script_group_in(dk_engine_state_t *st, const uint8_t *group);

/* 2645:0e78 -- FUN_2645_0e78: copy a script-state group OUT of the
 * script array (the inverse of 0e29). */
void dk_eng_script_group_out(dk_engine_state_t *st, uint8_t *group);

/* 2645:0ec7 -- FUN_2645_0ec7: load `count` script-state blocks from
 * activ.sav in `game_dir` into the value buffers of the groups in
 * `table` (a DGROUP far-pointer table).  Returns 1 iff exactly
 * 0x168 (360) bytes were read in total, else 0. */
int dk_eng_script_load_blocks(dk_engine_state_t *st, const char *game_dir,
                              const uint8_t *table, int count);

/* ------------------------------------------------------------------ */
/* Scripted actions, rewards, refresh (segment 2435).                  */
/* ------------------------------------------------------------------ */

/* 2435:00a2 -- FUN_2435_00a2: refresh the 8 scene markers: clear
 * all of them, then re-draw marker j for each script variable
 * 0x10-j that reads nonzero. */
void dk_eng_refresh_markers(dk_engine_state_t *st);

/* 2435:01f2 -- FUN_2435_01f2: the stubbed-out script comparison.
 * The original is just `return 1` (verified from disassembly); it
 * takes no arguments and the 3 arguments its caller pushes are
 * ignored.  Kept as a function so the stub stays visible. */
int dk_eng_script_stub_compare(void);

/* 2435:0210 -- FUN_2435_0210: clear a monster slot: find
 * `slot_value` in the first 4 entries of the script monster-slot
 * table (DS:0x1D3C) and set it to 0xFFFF. */
void dk_eng_script_clear_slot(dk_engine_state_t *st, int slot_value);

/* 2435:0245 -- FUN_2435_0245: the "monster alive" byte for script
 * slot `slot`: monster[slot_table[slot]].unk_50 | .hp_cur, or 0 if
 * the slot is empty (-1).  The monster index is read with the
 * original's unchecked DGROUP indexing. */
int dk_eng_script_slot_alive(dk_engine_state_t *st, int slot);

/* 2435:0283 -- FUN_2435_0283: restore script-state group `group`
 * (0..5) from the ACTIV data into the script array. */
void dk_eng_script_sync_in(dk_engine_state_t *st, int group);

/* 2435:029e -- FUN_2435_029e: save script-state group `group`
 * (0..5) from the script array into the ACTIV data. */
void dk_eng_script_sync_out(dk_engine_state_t *st, int group);

/* 2435:02b9 -- FUN_2435_02b9: load the ACTIV script state
 * (activ.sav, 6 blocks) from the installed game dir.  Returns the
 * load_blocks result (1 iff exactly 0x168 bytes were read); in
 * the original the 139f case-2 caller tests it and ignores the
 * result.  Faithful adapter with no live port caller: helpers
 * calls dk_eng_script_load_blocks directly to preserve that
 * return-value test. */
void dk_eng_script_load_active(dk_engine_state_t *st, const char *game_dir);
int dk_eng_FUN_2435_02b9(dk_engine_state_t *st);

/* Install the game directory used by the FUN-form loaders
 * (dk_eng_FUN_2435_02b9, dk_eng_FUN_2645_0d09), which take no
 * game_dir of their own.  Main calls this once at startup. */
void dk_eng_scripts_set_game_dir(const char *dir);

/* The OBJET script-variable buffer (s_objet_buf) and its length,
 * or NULL/0 when no buffer is installed.  Helpers' 2645:0db5
 * writer reaches it through the dk_eng_script_objet_data adapter
 * (main_stubs); this is the scripts-owned accessor behind it. */
const uint8_t *dk_eng_scripts_objet_data(size_t *out_len);

/* 2435:02d7 -- FUN_2435_02d7: save the ACTIV script state
 * (activ.sav, 6 blocks) to `game_dir`.  The result is ignored, as
 * in the original. */
void dk_eng_script_save_active(dk_engine_state_t *st, const char *game_dir);

/* 2435:02f5 -- FUN_2435_02f5: reset the current zone's entry
 * script's counted-block counter (019a on the zone's entry word
 * from the DS:0x27B2 table). */
void dk_eng_script_reset_entry(dk_engine_state_t *st);

/* 2435:030f -- FUN_2435_030f: refresh the script variables from
 * the live game state (party effects, zone, HP, monster-alive
 * flags, clock), run the entry script, then read the event state
 * and zone back out of the variables.  `flag` is ui_char_flag at
 * both call sites. */
void dk_eng_script_refresh_and_run(dk_engine_state_t *st, int flag);

/* 2435:055b -- FUN_2435_055b: the ambient monster-spawn tick: with
 * a probability that depends on the time of day, the zone and the
 * sub-zone, spawn one wandering monster near the party. */
void dk_eng_random_spawn_tick(dk_engine_state_t *st);

/* 2435:0924 / 09e2 / 0ae4 -- the quest-reward handlers.  `param`
 * packs the reward (bits 8 = quantity flag, bits 9..11 = tier);
 * `ctx` is the caller's record pointer (the word 4 bytes before it
 * gets bit 0x1000 set on success -- the "reward taken" flag);
 * `mode` != 0 only shows the reward's name instead of giving it.
 * Returns 0 (shown, or nothing given), 1 (given) or 0x80 (give /
 * build failed).  The caller is the 2435:17xx reward dispatcher
 * (not in the scripts subsystem; see NOTES.md). */
int dk_eng_script_reward_magic(dk_engine_state_t *st, unsigned param,
                               uint8_t *ctx, int mode);
int dk_eng_script_reward_weapon(dk_engine_state_t *st, unsigned param,
                                uint8_t *ctx, int mode);
int dk_eng_script_reward_armour(dk_engine_state_t *st, unsigned param,
                                uint8_t *ctx, int mode);

/* 2435:0bd2 -- FUN_2435_0bd2: the script-driven event/hazard tick,
 * called once per frame.  Dispatches on event_state (0 = idle,
 * 1-7 select the case); includes the caseD_2 fall-through (state 3
 * falls into the state-3 hazard code at 2435:0d02, which is NOT a
 * separate function).  void(void): the body reads no parameter and
 * no path sets a return value deliberately. */
void dk_eng_event_tick(dk_engine_state_t *st);

/* 2435:0e73 -- FUN_2435_0e73: the scene/door action: reads script
 * variables 0x47/0x48/0x4A/0x4B and triggers two world actions
 * (1564:00fc), setting unk_1d10 when the first variable matches
 * the current character flag.  `flags` gains bit 0x20 when
 * variable 0x4B reads 1. */
void dk_eng_script_scene_action(dk_engine_state_t *st, int flags);

/* 2435:1054 -- FUN_2435_1054: the scripted-action dispatcher.
 * `action` 0..14 performs the action (parameters read from the
 * script variables); any other value plays sound (action - 15).
 * The switch guard is unsigned, so a negative action takes the
 * default branch. */
void dk_eng_script_action(dk_engine_state_t *st, int action);

/* 2435:1631 -- FUN_2435_1631: RECOVERED (no Ghidra decompile; see
 * NOTES.md for the recovery and its confidence).  The magic-item
 * action dispatcher, reached through the DS:0x2810 function table
 * (entry 1) by the 3x3-grid dispatcher 2435:1d31 (screens).  If
 * unk_6984 is set, returns the 11dc:1c58 result; else if the
 * 1f9d:192e test passes (or zone == 2 with flag 0x12), marks
 * unk_1d04 and returns make_magic_item(current char, 1); else
 * returns the 2435:15ef dialogue result. */
int dk_eng_FUN_2435_1631(dk_engine_state_t *st);

/* ------------------------------------------------------------------ */
/* Building dispatch (segment 1f9d).                                   */
/* ------------------------------------------------------------------ */

/* 1f9d:07c9 -- building_dispatch: the building/NPC state machine.
 * Ghidra's rendering of this function is wrong (its "case 0" script
 * path belongs to another function); this port follows the
 * disassembly.  `rec` is the building/NPC record; the original's
 * other three parameters are never read and are dropped.  Sets the
 * record's state byte (+0x22) to 0xA..0xD for building kinds 1..4
 * (playing a sound for kinds 1-2), or falls through to 1f9d:06f1. */
void dk_eng_building_dispatch(dk_engine_state_t *st, dk_char_record_t *rec);

/* ------------------------------------------------------------------ */
/* Test support: install synthetic script buffers (copies are made,   */
/* with the same slack as the file loaders).  The engine itself uses   */
/* the file loaders above; tests use this to run script programs      */
/* without game files.                                                 */
/* ------------------------------------------------------------------ */
void dk_eng_scripts_install_test_buffers(const uint8_t *reg, size_t reg_len,
                                         const uint8_t *objet,
                                         size_t objet_len);
void dk_eng_scripts_release_test_buffers(void);

/* Test-only allocation fault injection (Stage 2m): the next
 * `count` slack-buffer allocations (the 0c6f/0d09 loaders and the
 * test-buffer installer above) fail as if malloc returned NULL.
 * Production code never calls this; it makes the loader OOM paths
 * deterministically testable.  A count <= 0 disarms it. */
void dk_eng_scripts_fail_next_alloc_for_test(int count);

/* ------------------------------------------------------------------ */
/* External functions owned by other subsystems -- prototypes per      */
/* SIGNATURES.md; integration reconciles the names.  Never defined     */
/* here.  Sound goes through sound_game.h (included above), never      */
/* through platform sound calls directly.                              */
/* ------------------------------------------------------------------ */

/* helpers */
int dk_eng_make_magic_item(dk_engine_state_t *st, dk_char_record_t *rec,
                           int kind); /* 2435:06cf */
int dk_eng_build_magic_item(dk_engine_state_t *st, dk_char_record_t *rec,
                            int type, int arg,
                            int spell); /* 2435:076d */
int dk_eng_give_item(dk_engine_state_t *st, dk_char_record_t *rec,
                     const dk_item_t *item, int qty); /* 2435:0815 */
void dk_eng_spawn_rect_centre(dk_engine_state_t *st, int idx, int *x,
                              int *y); /* 2435:0515 */
int dk_eng_script_save_blocks(dk_engine_state_t *st, const char *game_dir,
                              const uint8_t *table,
                              int count); /* 2645:0f67 */
int dk_eng_FUN_1f9d_192e(dk_engine_state_t *st, int flag); /* 1f9d:192e */
int dk_eng_FUN_1f9d_0420(dk_engine_state_t *st,
                         dk_char_record_t *rec); /* 1f9d:0420 */
void dk_eng_heal(dk_engine_state_t *st, dk_char_record_t *rec,
                 int amount); /* 1a4a:060e */
void dk_qol_award_combat_xp(dk_engine_state_t *st,
                            dk_char_record_t *attacker, uint32_t xp);
void dk_qol_award_scripted_xp(dk_engine_state_t *st, uint32_t xp);
uint32_t dk_qol_next_level_threshold(dk_engine_state_t *st,
                                     dk_char_record_t *rec);
void dk_eng_level_up(dk_engine_state_t *st,
                     dk_char_record_t *rec); /* 1c82:036a */

/* combat */
int dk_eng_spawn_monster(dk_engine_state_t *st, int a, int b, int c, int d,
                         int e, int f); /* 1f9d:1853 */
void dk_eng_remove_monster(dk_engine_state_t *st, int idx); /* 1f9d:103a */
void dk_eng_set_monster_effect(dk_engine_state_t *st, int idx,
                               int flag); /* 1f9d:1056 */
void dk_eng_set_faction(dk_engine_state_t *st, dk_char_record_t *rec,
                        int faction); /* 1f9d:25f2 */
void dk_eng_FUN_1f9d_06f1(dk_engine_state_t *st,
                          dk_char_record_t *rec); /* 1f9d:06f1 */
void dk_eng_damage(dk_engine_state_t *st, dk_char_record_t *rec,
                   int amount); /* 1a4a:0646 */

/* screens */
void dk_eng_display_item_message(dk_engine_state_t *st, const char *msg,
                                 int index); /* 2435:087d */
void dk_eng_FUN_2435_0f25(dk_engine_state_t *st, dk_char_record_t *rec,
                          int param, int mode); /* 2435:0f25 */
void dk_eng_FUN_2435_15ef(dk_engine_state_t *st); /* 2435:15ef */
void dk_eng_dialogue_line_builder(dk_engine_state_t *st, const char *msg,
                                  unsigned int code); /* 1a4a:033d */
void dk_eng_show_dialogue_line(dk_engine_state_t *st,
                               const char *msg); /* 2435:01fa wrapper */
int dk_eng_FUN_11dc_1c58(dk_engine_state_t *st); /* 11dc:1c58 */

/* world */
void dk_eng_npc_table_bytes(dk_engine_state_t *st, int flag, int idx,
                            unsigned *out1,
                            unsigned *out2); /* 1564:00b8 */
void dk_eng_FUN_1564_00fc(dk_engine_state_t *st, int faction, int idx,
                          uint8_t b, int v); /* 1564:00fc */
void dk_eng_FUN_1564_000c(dk_engine_state_t *st); /* 1564:000c */

/* renderer */
void dk_eng_FUN_2435_0006(dk_engine_state_t *st, int i,
                          int flag); /* 2435:0006 */
void dk_eng_draw_lightning(dk_engine_state_t *st, int x1, int y1, int x2,
                           int y2, int colour, int unused,
                           int steps); /* 1e21:0256 */
void dk_eng_blit(dk_engine_state_t *st, unsigned mode, int x, int y,
                 uint8_t *dst, const uint8_t *src); /* 2ca0:0190 */
int dk_eng_FUN_2d39_000e(int x, int y); /* 2d39:000e getpixel:
                                         * frame_buffer_ptr +
                                         * y*320+x, 16-bit wrap */

/* spells */
void dk_eng_clear_effects(dk_engine_state_t *st,
                          dk_char_record_t *rec); /* 170e:06d6 */

#ifdef __cplusplus
}
#endif

#endif /* DRAKKHEN_ENGINE_SCRIPTS_H */
