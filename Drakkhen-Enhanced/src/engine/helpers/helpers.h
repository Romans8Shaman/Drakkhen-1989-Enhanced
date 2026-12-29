/* helpers.h -- Drakkhen engine helpers subsystem ().
 *
 * 91 functions (logs/engine_subsystems.csv, subsystem == helpers):
 * record/item/level-up/save-load helpers, string/stat/table utilities.
 * The CSV is the authority; every function below carries its original
 * segment:offset and its Ghidra FUN_ name where it was renamed.
 *
 * Conventions (see port/src/engine/README.md):
 * - DGROUP access only through dk_engine_state_t fields (passed as
 *   `st`); never raw offsets, never a second copy of a global.
 * - File I/O goes through drak_read_file / drak_write_file with a
 *   game_dir (the scripts pattern); file names are resolved
 *   case-insensitively by files.c (exact, UPPER, lower, unique
 *   mixed case).
 * - RNG comes from rng.h (dk_lcg_rand / dk_lfsr_rand); NEVER libc
 *   rand, never seed: the engine never seeds its RNG (RNG_SEEDING.md).
 * - Pure functions (no DGROUP access) take no `st`; every other
 *   function takes `st` first.
 * - This header does NOT include spells.h / screens.h / world.h /
 *   scripts.h: those headers declare several of the same symbols
 *   with conflicting signatures (blitter 2ca0:0190, dialogue_line_
 *   builder, 2cf6:0004, 2b66:00e6,...).  The cross-subsystem
 *   functions helpers needs are declared as extern prototypes
 *   below, using the form helpers adopts; every conflict is
 *   recorded in NOTES.md for the coordinator.
 *
 * 2c7f:0002 lfsr_rand is already ported as dk_lcg_rand()/dk_lfsr_rand()
 * in port/src/rng.c + port/include/drakkhen/rng.h; it is NOT
 * redeclared or redefined here (see NOTES.md).
 */

#ifndef DRAKKHEN_ENGINE_HELPERS_H
#define DRAKKHEN_ENGINE_HELPERS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "engine_state.h"
#include "drakkhen/records.h"
#include "drakkhen/save.h"
#include "drakkhen/text.h"
#include "drakkhen/types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ */
/* Segment 13ad -- file loading, save/load, message tables.           */
/* ------------------------------------------------------------------ */

/* 13ad:0004 file_loader_init -- open "drksv" (filename-table entry
 * 19), else "drk7" (entry 11); read three single bytes (only the
 * third survives); install file_callback_ptr = 13ad:1548.  Returns
 * the byte read, or 0 if neither file could be opened. */
int dk_eng_file_loader_init(dk_engine_state_t *st, const char *game_dir);

/* 13ad:00d1 message_table_bases -- install the message-table base
 * pointers (msg_base_ptr_1/2/3, item_names_ptr, class_names_ptr,
 * shop_table_ptr) and boot_flag = flag. */
void dk_eng_message_table_bases(dk_engine_state_t *st, uint8_t flag);

/* 13ad:00d1 -- same function under the name screens.h declares.
 * Wrapper (see helpers.c). */
void dk_eng_FUN_13ad_00d1(dk_engine_state_t *st, int flag);

/* 13ad:0361 drk_file_open -- try DRK1..DRK8 in turn (the names at
 * DS:0x05E2, 5 bytes apart) and load the first one found into the
 * helpers file-handle table.  Returns the handle (1..8) or 0 if
 * none was found.  The handle is read with dk_eng_drk_file_read
 * and released with dk_eng_drk_file_close.
 * NOTE: screens.h declares this as (st) with no game_dir; helpers
 * implements (st, game_dir) following the scripts file pattern --
 * see NOTES.md. */
int dk_eng_drk_file_open(dk_engine_state_t *st, const char *game_dir);

/* Read up to `len` bytes from an open drk handle into `buf`;
 * returns the number of bytes read (0 at end of file or on a bad
 * handle).  The port replacement for the 2bf3:0194 read on a
 * drk_file_open handle. */
size_t dk_eng_drk_file_read(int handle, uint8_t *buf, size_t len);

/* Release a drk handle (the port replacement for the 2bf3:022e
 * close on a drk_file_open handle). */
void dk_eng_drk_file_close(int handle);

/* 13ad:086c save_load (CSV name caseD_0) -- marshal the party,
 * save globals and counters into a PERSO.SAV image, XOR-encode it
 * (dk_save_encode), write perso.sav (filename-table entry 9),
 * then write objet.sav and activ.sav.  Returns 1 iff exactly
 * 0x7CA bytes were written, else 0. */
int dk_eng_save_load(dk_engine_state_t *st, const char *game_dir);

/* 13ad:092d FUN_13ad_092d -- refresh the party portraits: clear the
 * 0x20 bytes at DS:0x6098, then for each party member whose class
 * index/effect byte changed, reload the portrait chunk (filename
 * entry 2) into portrait_dest_ptr[i]. */
void dk_eng_FUN_13ad_092d(dk_engine_state_t *st);

/* 13ad:09c7 save_loader -- load perso.sav (filename-table entry 9)
 * and restore the party, save globals and counters; loads the
 * script variables (objet.sav) and, when the save's zone-flags
 * byte has bit 0x10, the script blocks (activ.sav).  Returns 1 on
 * success, 0 if no save is present / the load fails. */
int dk_eng_save_loader(dk_engine_state_t *st, int flag,
                       const char *game_dir);

/* 13ad:0d84 FUN_13ad_0d84 -- load-adventure driver: overlay mode
 * 0x40, save_loader(flag), dialogue ("Load Adventure Aborted" /
 * "Load Adventure Ok"), restore the file callback, play song 0x13
 * when sound_mode is 'MA', FUN_1564_01ac(100), overlay mode 0. */
void dk_eng_FUN_13ad_0d84(dk_engine_state_t *st, int flag,
                          const char *game_dir);

/* 13ad:1548 FUN_13ad_1548 -- file callback (installed by
 * file_loader_init / drk_file_open): show the disk-change message
 * for `filename` (picked from the message table by the character
 * after the first '.'), or "Hard Disk Problem" when unk_0582 is
 * set.  Always returns 1. */
int dk_eng_FUN_13ad_1548(dk_engine_state_t *st, const char *filename);

/* ------------------------------------------------------------------ */
/* Segment 1564 -- tiny state helpers.                                 */
/* ------------------------------------------------------------------ */

/* 1564:01ac FUN_1564_01ac -- unk_697e = unk_081a = v. */
void dk_eng_FUN_1564_01ac(dk_engine_state_t *st, uint16_t v);

/* 1564:01ca party_zero_init -- zero class_mask_monster of all four
 * party records, ui_char_flag = 0, npc_record_ptrs[0] = {0x0816,
 * DK_DGROUP_SEG}. */
void dk_eng_party_zero_init(dk_engine_state_t *st);

/* ------------------------------------------------------------------ */
/* Segment 1a4a -- inventory predicates, stat getters, heal, money.   */
/* ------------------------------------------------------------------ */

/* 1a4a:001c FUN_1a4a_001c -- 1 iff every item id (+0x67) and
 * magic-item id (+0x97) slot of all four party members is 0. */
int dk_eng_FUN_1a4a_001c(dk_engine_state_t *st);

/* 1a4a:00d1 FUN_1a4a_00d1 -- dialogue-filename builder: copy
 * filename-table entry 13 ("0.7xt") into the shared buffer
 * unk_59e8, overwrite its first character with '0' + (slot & 0xFF),
 * and return the buffer. */
char *dk_eng_FUN_1a4a_00d1(dk_engine_state_t *st, int slot);

/* 1a4a:0114 FUN_1a4a_0114 -- load entry `entry` of the.7xt
 * dialogue file for `slot` into `out` (up to 800 bytes); the file
 * starts with a big-endian u16 offset table.  Disassembly
 * recovered the seek; see helpers.c. */
int dk_eng_FUN_1a4a_0114(dk_engine_state_t *st, const char *game_dir,
                         int slot, uint8_t *out, int entry);

/* 1a4a:01e7 FUN_1a4a_01e7 -- busy-wait: n * 1000 empty iterations.
 * Preserved as a volatile loop; never replaced with a sleep. */
void dk_eng_FUN_1a4a_01e7(dk_engine_state_t *st, int n);

/* 1a4a:0214 FUN_1a4a_0214 -- wait for a key/button: spin until the
 * last scancode and button_2 are both released, then poll
 * 2b27:01ef until a key/button (bit 0x80) arrives, consuming one
 * LCG draw per poll iteration.  (Do not call from tests: it
 * blocks.) */
void dk_eng_FUN_1a4a_0214(dk_engine_state_t *st);

/* 1a4a:044c FUN_1a4a_044c -- absolute value.  The st parameter is
 * unused (screens.c calls this form); INT_MIN maps to INT_MIN,
 * as in the original's 16-bit -x. */
int dk_eng_FUN_1a4a_044c(dk_engine_state_t *st, int v);

/* 1a4a:0461 FUN_1a4a_0461 -- far memcpy.  NOTE the argument order:
 * (src, dst, count) -- REVERSED vs libc memcpy(dst, src, count).
 * The implementation is memcpy(dst, src, count). */
void dk_eng_FUN_1a4a_0461(const uint8_t *src, uint8_t *dst, size_t count);

/* 1a4a:04a1/04ba/04d3/04ec/0505/051e -- stat getters: base stat +
 * signed buff byte.  The record offsets (not the call order) are:
 * 04a1 stats[0]+buff[0], 04ba stats[1]+buff[1], 04ec stats[2]+buff[2],
 * 04d3 stats[3]+buff[3], 0505 stats[4]+buff[4], 051e stats[5]+buff[5]. */
int dk_eng_FUN_1a4a_04a1(dk_engine_state_t *st, dk_char_record_t *rec);
int dk_eng_FUN_1a4a_04ba(dk_engine_state_t *st, dk_char_record_t *rec);
int dk_eng_FUN_1a4a_04d3(dk_engine_state_t *st, dk_char_record_t *rec);
int dk_eng_FUN_1a4a_04ec(dk_engine_state_t *st, dk_char_record_t *rec);
int dk_eng_FUN_1a4a_0505(dk_engine_state_t *st, dk_char_record_t *rec);
int dk_eng_FUN_1a4a_051e(dk_engine_state_t *st, dk_char_record_t *rec);

/* 1a4a:060e FUN_1a4a_060e -- heal: hp_cur = (uint8_t)(hp_cur +
 * amount) (byte arithmetic, wraps), effect_flags high |= 0x4000,
 * then clamp hp_cur to hp_max (unsigned byte compare).  Also
 * available as dk_eng_heal (scripts.h / screens.h name). */
void dk_eng_FUN_1a4a_060e(dk_engine_state_t *st, dk_char_record_t *rec,
                          int amount);
void dk_eng_heal(dk_engine_state_t *st, dk_char_record_t *rec, int amount);

/* 1a4a:06f8 mp_add_clamp -- the MP twin of heal: mp_cur =
 * (uint8_t)(mp_cur + amount), effect_flags high |= 0x4000, clamp
 * mp_cur to mp_max. */
void dk_eng_mp_add_clamp(dk_engine_state_t *st, dk_char_record_t *rec,
                         int amount);

/* 1a4a:0730 FUN_1a4a_0730 -- itoa: decimal string for the 32-bit
 * (lo, hi) value into the shared buffer unk_59e8; returns the
 * buffer.  `hi` is the redundant sign-extension word.  Negative
 * values are formatted with "%d" (the original's divmod loop
 * produces garbage characters for negatives -- see NOTES.md). */
char *dk_eng_FUN_1a4a_0730(dk_engine_state_t *st, int lo, int hi);

/* 1a4a:07e4 FUN_1a4a_07e4 -- *(u16*)(npc_record_ptrs[faction] + 4)
 * & 0xFF; 0 if the far pointer does not resolve. */
unsigned int dk_eng_FUN_1a4a_07e4(dk_engine_state_t *st, int faction);

/* 1a4a:07fb fee_scale -- if (value & mask), value becomes
 * rec->level * (value & ~mask) (16-bit arithmetic); else unchanged. */
uint16_t dk_eng_fee_scale(dk_engine_state_t *st, dk_char_record_t *rec,
                          uint16_t value, uint16_t mask);

/* 1a4a:0821 pay_richest -- deduct the 32-bit cost (hi, lo) in jades
 * from the richest party member (highest dword first, then low;
 * ties keep the lowest index).  Returns the member index, or -1
 * (0xFFFF in the original) if the richest member cannot afford it
 * (nothing is deducted then). */
int dk_eng_pay_richest(dk_engine_state_t *st, uint16_t lo, uint16_t hi);

/* ------------------------------------------------------------------ */
/* Segment 1ad6 -- party stat bars / portrait panel.                   */
/* ------------------------------------------------------------------ */

/* 1ad6:0003 FUN_1ad6_0003 -- clamp to 0x19 if greater; no lower
 * clamp (quirk preserved). */
int dk_eng_FUN_1ad6_0003(int x);

/* 1ad6:0016 FUN_1ad6_0016 -- draw party member `idx`'s HP/MP bars
 * (table at DS:0x1DCC, 8-byte entries): hp_max/10 colour 1,
 * hp_cur/10 colour 9, FUN_1a4a_0537 result >> 3 colour 0xB,
 * mp_max/10 colour 1, mp_cur/10 colour 4. */
void dk_eng_FUN_1ad6_0016(dk_engine_state_t *st, int idx);

/* 1ad6:0199 FUN_1ad6_0199 -- redraw the party portrait panel.
 * `buf` is the framebuffer far pointer to swap in (the original
 * swaps it into frame_buffer_ptr and restores it afterwards; the
 * port is single-buffered and ignores it -- see NOTES.md).  `a`
 * and `b` are passed through from screens.c (frame/rise/fall
 * counters); their meaning inside 0199 is unknown and they are
 * ignored.  NOTE: screens.h declares this form; the original's
 * decompile shows only the buffer parameter. */
void dk_eng_FUN_1ad6_0199(dk_engine_state_t *st, dk_farptr_t buf,
                          int a, int b);

/* ------------------------------------------------------------------ */
/* Segment 1b20 -- inventory sort / give / take / equip.              */
/* ------------------------------------------------------------------ */

/* 1b20:000a FUN_1b20_000a -- sort an 8-slot item array (6-byte
 * records): ids < 4 (unsigned) are zeroed; adjacent records swap
 * when (id_next - 1) < (id_cur - 1) (signed char arithmetic),
 * tracking the sort-key global unk_54ee; repeat until no swap;
 * then set flag 0x10 on the leading records with id > 3 and
 * return that count.  NOTE: screens.h declares this as (st) with
 * no arguments and a void return; helpers implements the faithful
 * form -- see NOTES.md. */
int dk_eng_FUN_1b20_000a(dk_engine_state_t *st, dk_item_t *items, int count);

/* 1b20:0117 FUN_1b20_0117 -- sort a record's items (preserving
 * held_weapon_slot via unk_54ee; count in unk_6752) and its magic
 * items (preserving +0x41 via unk_54ee; count in unk_6ce6).
 * NOTE: screens.h declares this returning int; the original
 * returns void -- see NOTES.md. */
void dk_eng_FUN_1b20_0117(dk_engine_state_t *st, dk_char_record_t *rec);

/* 1b20:0173 find_free_magic_slot -- first magic-item slot with
 * id byte (+0x97) == 0, else -1. */
int dk_eng_find_free_magic_slot(dk_engine_state_t *st,
                                dk_char_record_t *rec);

/* 1b20:01aa find_free_item_slot -- first item slot with id byte
 * (+0x67) == 0, else -1. */
int dk_eng_find_free_item_slot(dk_engine_state_t *st,
                               dk_char_record_t *rec);

/* 1b20:01e0 FUN_1b20_01e0 -- move `item` into unk_59bc's item slot
 * `slot` (+0x64): copy 6 bytes, zero the source item, clear the
 * worn bit (0x80) on the copy; OR 0x6000 into effect_flags high of
 * both xp_credit_target and unk_59bc. */
void dk_eng_FUN_1b20_01e0(dk_engine_state_t *st, dk_item_t *item, int slot);

/* 1b20:0269 FUN_1b20_0269 -- the magic-item twin of 01e0 (slot at
 * +0x94); no effect_flags side effect. */
void dk_eng_FUN_1b20_0269(dk_engine_state_t *st, dk_item_t *item, int slot);

/* 1b20:02bd FUN_1b20_02bd -- place `item` into unk_59bc's first
 * free item slot; returns 1 on success, 0 + "no room" dialogue
 * (message-table entry 19) when full.  If the item is a weapon
 * (0x20) taken from xp_credit_target's own items at its
 * held_weapon_slot, that slot is cleared to 0x7F. */
int dk_eng_FUN_1b20_02bd(dk_engine_state_t *st, dk_item_t *item);

/* 1b20:0360 FUN_1b20_0360 -- the magic-item twin of 02bd: 1 on
 * success, 0 on failure (the original returns 0xFF00, low byte 0). */
int dk_eng_FUN_1b20_0360(dk_engine_state_t *st, dk_item_t *item);

/* 1b20:0395 FUN_1b20_0395 -- drop a magic item from `rec` slot
 * `idx`: if worn, remove its effect (28a0:0448 with enable 0);
 * else if (power >> 5) == 2 and variant != 0, clear the variant;
 * else zero the slot, OR 0x6000, re-sort. */
void dk_eng_FUN_1b20_0395(dk_engine_state_t *st, dk_char_record_t *rec,
                          int idx);

/* 1b20:0427 FUN_1b20_0427 -- toggle the worn bit of item `idx`
 * (class-mask check first: "cannot use" dialogue, message-table
 * entry 34, when (class_mask & flags & 0xF) == 0 and flags & 0x40);
 * matching items (same 0x1C77 group byte, masked 0x7F) are unworn;
 * a weapon toggle updates held_weapon_slot.  Loop bound unk_6752. */
void dk_eng_FUN_1b20_0427(dk_engine_state_t *st, dk_char_record_t *rec,
                          int idx);

/* 1b20:0536 FUN_1b20_0536 -- the magic-item twin of 0427 (signed-
 * char 0x1C77 compare; 28a0:0448 applies/removes effects; final
 * call 0448(rec, slot, flags & 0x80)).  Loop bound unk_6ce6. */
void dk_eng_FUN_1b20_0536(dk_engine_state_t *st, dk_char_record_t *rec,
                          int idx);

/* 1b20:05f0 FUN_1b20_05f0 -- give `item` to party member unk_59b6:
 * sets unk_59bc to that member; if the target is the same faction
 * as xp_credit_target, or either is dead, routes to 02bd (ordinary,
 * is_ordinary != 0) or 0360 (magic) and clears the item's 0x10 flag
 * on success; else shows the "cannot" dialogue (message-table
 * entry 33).  Returns 1 on success, 0 otherwise.  NOTE: screens.h
 * declares the return as unsigned int; helpers returns int -- the
 * value is 0/1 either way (see NOTES.md).  The "cannot" message
 * itself is built by strcpy/strcat calls whose sources Ghidra
 * dropped; the port passes "" to 03c7 (see NOTES.md). */
int dk_eng_FUN_1b20_05f0(dk_engine_state_t *st, int is_ordinary, int slot,
                         dk_item_t *item);

/* 1b20:0f1e FUN_1b20_0f1e -- remove item `slot` from `rec`: OR
 * 0x6000, zero the slot, clear held_weapon_slot if it held it,
 * re-sort. */
void dk_eng_FUN_1b20_0f1e(dk_engine_state_t *st, dk_char_record_t *rec,
                          int slot);

/* ------------------------------------------------------------------ */
/* Segment 1c82 -- level-up, regen.                                    */
/* ------------------------------------------------------------------ */

/* 1c82:036a level_up_routine (FUN_1c82_036a) -- gated on
 * effect_flags high 0x800: while XP >= threshold and level < 24,
 * threshold = (max(20, 33 - level) * threshold) / 16; if the
 * resulting level differs from rec->level, set the new max MP
 * (mp_class_table[class][0] + mp_class_table[class][1] * level,
 * clamped 0xFE), show the name line (code 0xCF) and the
 * "<msg_base_3[13]> <level>" line, set level / level_highest,
 * and grow max HP by HP/16 (clamped 0xFA). */
void dk_eng_level_up(dk_engine_state_t *st, dk_char_record_t *rec);

/* QoL branch: shared XP awards. Combat: 50% to the
 * attacker (damage share) + 50% split equally among living party;
 * scripted: 50% to every living member, solo full value. Both add
 * +50% catch-up for a recipient >2 levels below the living party
 * maximum, then run level-up for each recipient. */
void dk_qol_award_combat_xp(dk_engine_state_t *st,
                            dk_char_record_t *attacker, uint32_t xp);
void dk_qol_award_scripted_xp(dk_engine_state_t *st, uint32_t xp);
/* QoL XP/next-level display helper: threshold for rec->level+1
 * under the x0.60 curve, or 0 at the level cap. */
uint32_t dk_qol_next_level_threshold(dk_engine_state_t *st,
                                     dk_char_record_t *rec);

/* 1c82:0506 FUN_1c82_0506 -- weighted stat score:
 * ((stat0-2)*w0 + (stat1-2)*w1 + (stat3-2)*w3 + (stat2-2)*w2 +
 *  (stat4-2)*w4 + (stat5-2)*w5) >> 4.  The accumulation is 16-bit
 * (as in the original) and the shift is arithmetic. */
int dk_eng_FUN_1c82_0506(dk_engine_state_t *st, const uint8_t *weights,
                         dk_char_record_t *rec);

/* 1c82:1392 FUN_1c82_1392 -- HP regen step: if the countdown (+0x36)
 * is 0, heal by random(2), set high 0x4000, reset the countdown to
 * level * -4 - 36 (signed char), halved (unsigned byte >> 1) when
 * effect_flags low word has 0x4000; else decrement the countdown. */
void dk_eng_FUN_1c82_1392(dk_engine_state_t *st, dk_char_record_t *rec);

/* 1c82:1404 FUN_1c82_1404 -- MP regen step: the twin of 1392 on
 * +0x58, +1 MP, reset to level * -4 + 120, halved when effect_flags
 * low word has 0x8000. */
void dk_eng_FUN_1c82_1404(dk_engine_state_t *st, dk_char_record_t *rec);

/* 1c82:146c regen_tick -- for each living party member, run the HP
 * regen step when HP < max and the MP regen step when MP < max;
 * then draw random(10) for EVERY member (even dead ones -- RNG
 * order matters); on a 0 with a worn selected magic item (+0x41
 * & 0x80), wear it out (variant 0: clear +0x41, unk_5d[1] -= 4,
 * 0395 + world 1564:000c) or decrement its variant. */
void dk_eng_regen_tick(dk_engine_state_t *st);

/* ------------------------------------------------------------------ */
/* Segment 1e21 -- dispel helper, blitter setup wrappers.             */
/* ------------------------------------------------------------------ */

/* 1e21:0002 FUN_1e21_0002 -- if unk_1b14 != 0, decrement it; if it
 * reaches 0, call renderer 2998:05c6. */
void dk_eng_FUN_1e21_0002(dk_engine_state_t *st);

/* 1e21:0240 FUN_1e21_0240 -- install the dispel target: store the
 * record's DGROUP far pointer at DS:0x57F6 (dispel_target_ptr) and
 * set unk_0cd8 = 10.  The reader is renderer 1e21:0466. */
void dk_eng_FUN_1e21_0240(dk_engine_state_t *st, dk_char_record_t *rec);

/* 1e21:0841 FUN_1e21_0841 -- clamp (x, y) to [0x40, 0x13F] and call
 * the 2ca0:016a blit setup.  NOTE: world.h declares this without
 * `st`; helpers implements the st-first form (world never calls
 * it) -- see NOTES.md. */
void dk_eng_FUN_1e21_0841(dk_engine_state_t *st, int x, int y);

/* 1e21:0881 FUN_1e21_0881 -- clamp (x, y) to [3, 0x82] and call
 * the 2ca0:017d blit setup.  Same world.h note as 0841. */
void dk_eng_FUN_1e21_0881(dk_engine_state_t *st, int x, int y);

/* 1e21:0b92 FUN_1e21_0b92 -- draw icon `idx` (clamped 0..9) at
 * (x + 16, y) via the blitter, mode from the table at DS:0x1D52
 * (script_table[11 + idx]), sprite at unk_6786/unk_6788. */
void dk_eng_FUN_1e21_0b92(dk_engine_state_t *st, int x, int y, int idx);

/* ------------------------------------------------------------------ */
/* Segment 1f9d -- monster/record queries and movement setup.         */
/* ------------------------------------------------------------------ */

/* 1f9d:000b FUN_1f9d_000b -- the sprite-data far pointer for `rec`:
 * id_table_5990[rec->unk_4e] indexes the far-pointer array at
 * DS:0x599E.  Returns {0, 0} when the index is out of range. */
dk_farptr_t dk_eng_FUN_1f9d_000b(dk_engine_state_t *st,
                                dk_char_record_t *rec);

/* 1f9d:0420 FUN_1f9d_0420 -- (int8_t)byte at
 * (rec->unk_194[3] * 0x1C + 0x0D66). */
int dk_eng_FUN_1f9d_0420(dk_engine_state_t *st, dk_char_record_t *rec);

/* 1f9d:0443 FUN_1f9d_0443 -- frame query for `rec`.  Parameter
 * order is the ORIGINAL's (out_extra, out_dx, out_dy): the
 * 0443 disassembly writes frame[2] (or `dir`) to the first out,
 * frame[0] to the second and frame[1] to the third.  (An earlier
 * port revision used the rotated (dx, dy, unused) order; the
 * integration pass (2026-11-28) restored the original order --
 * see INTEGRATION.md.) */
void dk_eng_FUN_1f9d_0443(dk_engine_state_t *st, dk_char_record_t *rec,
                          int *out_extra, int *out_dx, int *out_dy);

/* 1f9d:053a FUN_1f9d_053a -- monster spawn setup: +0x50 = 1,
 * hp_cur = 0, +0x22 = 8, +0x1C = 0x10 or 0xFFF0 (by random(2)),
 * +0x1E = 0, +0x3C = 2 or 4, +0x40 = 10, +0x3F = 0. */
void dk_eng_FUN_1f9d_053a(dk_engine_state_t *st, dk_char_record_t *rec);

/* 1f9d:0ca5 FUN_1f9d_0ca5 -- monster movement setup.  The original's
 * first parameter is a phantom word (never read); the port takes
 * (st, rec) only.  If random(2) == 0: +0x22 = 2, speed_0ca5 =
 * ((rec->unk_32[2] * 300) >> 6) + 30, unk_5998 = 0; else +0x22 = 3
 * and a random velocity (random(0x101) - 0x80) * 4.  Then +0x3C =
 * 4 if the velocity is negative else 2, +0x1C = velocity (low
 * word), +0x1E = 0xFF00, +0x40 = 10, +0x3F = 0. */
void dk_eng_FUN_1f9d_0ca5(dk_engine_state_t *st, dk_char_record_t *rec);

/* 1f9d:0d4e FUN_1f9d_0d4e -- +0x22 = 4; +0x3C = 4 or 2 by
 * random(2); +0x1C = 0x200 or 0xFE00; +0x1E = 0; +0x40 = 10,
 * +0x3F = 0. */
void dk_eng_FUN_1f9d_0d4e(dk_engine_state_t *st, dk_char_record_t *rec);

/* 1f9d:0dc5 FUN_1f9d_0dc5 -- 1 iff the u16 at (rec->unk_4e * 2 +
 * 0x57FA) is negative. */
int dk_eng_FUN_1f9d_0dc5(dk_engine_state_t *st, dk_char_record_t *rec);

/* 1f9d:0e92 FUN_1f9d_0e92 -- zero +0x22, +0x1E, +0x1C. */
void dk_eng_FUN_1f9d_0e92(dk_engine_state_t *st, dk_char_record_t *rec);

/* 1f9d:1126 FUN_1f9d_1126 -- zero monster_records, call 1201,
 * malloc 35000 bytes (the monster heap; registers it as a
 * renderer blob immediately, as the original heap is real memory
 * from 1126 on), set unk_59a2 / heap_buffer_ptr to {0x445C, heap_seg},
 * unk_5988 to {0, heap_seg}, unk_598e = 0xFFFF.  A re-call
 * unregisters, frees and re-allocates (the original leaks). */
void dk_eng_FUN_1f9d_1126(dk_engine_state_t *st);

/* 1f9d:1201 FUN_1f9d_1201 -- unk_5986 = unk_5985 = 0xFF;
 * id_table_5990[0..3] = 0xFF. */
void dk_eng_FUN_1f9d_1201(dk_engine_state_t *st);

/* 1f9d:122b FUN_1f9d_122b -- 1 if any monster record has
 * class_mask_monster == ui_char_flag, is alive (hp_cur != 0 or
 * unk_50 != 0), and id_table_5990[rec->unk_4e] == param (signed
 * compare), else 0.  QUIRK: the original's loop increments its
 * pointer by 0x19A twice per iteration (disassembly-verified), so
 * it only ever checks monsters 0 and 2 -- preserved. */
int dk_eng_FUN_1f9d_122b(dk_engine_state_t *st, int param);

/* 1f9d:192e FUN_1f9d_192e -- count monster records with
 * class_mask_monster == flag and alive (hp_cur != 0 or unk_50
 * != 0). */
int dk_eng_FUN_1f9d_192e(dk_engine_state_t *st, int flag);

/* 1f9d:1f99 FUN_1f9d_1f99 -- set rec_a's direction (+0x3C) from the
 * sprite-x/y byte differences to rec_b: 4/2 if |dx| > |dy| (by
 * sign of dx), else 1/3 (by sign of dy). */
void dk_eng_FUN_1f9d_1f99(dk_engine_state_t *st, dk_char_record_t *rec_a,
                         dk_char_record_t *rec_b);

/* 1f9d:25c5 FUN_1f9d_25c5 -- call 053a, then set the 32-bit word at
 * +0x1E to -(random(10) + 10) (so +0x1E = that value mod 2^16 and
 * +0x20 = 0xFFFF), +0x22 = 7. */
void dk_eng_FUN_1f9d_25c5(dk_engine_state_t *st, dk_char_record_t *rec);

/* 1f9d:2d17 FUN_1f9d_2d17 -- sprite-frame word lookup through the
 * far-pointer table at DS:0x1828, the record's runtime_ptr chain
 * and the direction byte.  LOW CONFIDENCE: the decompile is
 * garbled; the port implements the most plausible reading and
 * returns 0 when a pointer does not resolve -- see NOTES.md. */
uint16_t dk_eng_FUN_1f9d_2d17(dk_engine_state_t *st, dk_char_record_t *rec);

/* 1f9d:3363 FUN_1f9d_3363 -- 1 iff (effect_flags low word & 0x200)
 * == 0. */
int dk_eng_FUN_1f9d_3363(dk_engine_state_t *st, dk_char_record_t *rec);

/* 1f9d:3385 FUN_1f9d_3385 -- 1 iff (effect_flags low word & 0x400)
 * == 0. */
int dk_eng_FUN_1f9d_3385(dk_engine_state_t *st, dk_char_record_t *rec);

/* 1f9d:33a7 FUN_1f9d_33a7 -- 0 if rec->unk_194[3] is 0x1E, 0x1D,
 * '9', ':', '7' or '%', else 1. */
int dk_eng_FUN_1f9d_33a7(dk_engine_state_t *st, dk_char_record_t *rec);

/* ------------------------------------------------------------------ */
/* Segment 2435 -- spawn rects, magic-item creation, give_item.       */
/* ------------------------------------------------------------------ */

/* 2435:0515 FUN_2435_0515 -- spawn-rect centre: *x =
 * ((rect[idx].x1 - rect[idx].x0) >> 1) + rect[idx].x0 + 0x40;
 * *y = rect[idx].y1 + 3 (monster_spawn_rects[idx]). */
void dk_eng_spawn_rect_centre(dk_engine_state_t *st, int idx, int *x, int *y);

/* 2435:0680 FUN_2435_0680 -- item-pickup box around `rec`'s sprite:
 * (sprite_x - 12, sprite_y - 20, sprite_x + 12, sprite_y + 8).
 * The subtractions are unsigned-byte arithmetic (they wrap). */
void dk_eng_FUN_2435_0680(dk_engine_state_t *st, dk_char_record_t *rec,
                          int *x0, int *y0, int *x1, int *y1);

/* 2435:06cf make_magic_item -- if rec is alive, scan the magic_item_points
 * buffer (4-byte entries, unk_6d7a of them) for an entry point
 * inside the 0680 box (UNSIGNED comparisons); on a hit set
 * unk_1d04 = kind, unk_1d06 = entry[2] and return 1, else 0.
 * (The original returns an uninitialised high byte when hp_cur
 * is 0; the port returns 0 -- see NOTES.md.) */
int dk_eng_make_magic_item(dk_engine_state_t *st, dk_char_record_t *rec,
                           int kind);

/* 2435:076d magic_item_builder_core (FUN_2435_076d) -- build a magic
 * item of `type` (0..5) into rec's first free magic slot: flags
 * 0x0F, power = (type << 5) | arg (arg forced 0 when type == 0),
 * variant = spell (0xFF when type == 4), id = magictype_to_id[type],
 * price/qty 0; re-sort; return 1, else 0. */
int dk_eng_build_magic_item(dk_engine_state_t *st, dk_char_record_t *rec,
                            int type, int arg, int spell);

/* 2435:0815 give_item -- copy the 6-byte catalog `item` into rec's
 * first free item slot, set the qty byte to `qty` (low byte only),
 * re-sort; return 1 if a slot was found, else 0. */
int dk_eng_give_item(dk_engine_state_t *st, dk_char_record_t *rec,
                     const dk_item_t *item, int qty);

/* ------------------------------------------------------------------ */
/* Segment 2645 -- script-state file writers.                          */
/* ------------------------------------------------------------------ */

/* 2645:0db5 FUN_2645_0db5 -- write objet.sav (filename-table entry
 * 8) from the script variable buffer owned by scripts.  Returns 1
 * on success, 0 if the buffer is unavailable (the original
 * returns 1 unconditionally -- see NOTES.md).  The buffer is
 * obtained through dk_eng_script_objet_data (below), which scripts
 * must provide. */
int dk_eng_FUN_2645_0db5(dk_engine_state_t *st, const char *game_dir);

/* 2645:0f67 dk_eng_script_save_blocks (FUN_2645_0f67) -- write the
 * script-state blocks in `table` (a far-pointer table of `count`
 * entries; each block's first word x2 is its byte count and the
 * data far pointer is at block + 6) to activ.sav.  Returns 1 on
 * success, 0 on failure (the original returns void; the int
 * return is scripts.h's form). */
int dk_eng_script_save_blocks(dk_engine_state_t *st, const char *game_dir,
                              const uint8_t *table, int count);

/*  (QoL): in-memory form of the ACTIV image above
 * (same bounds); len_out receives the byte count (360 for a
 * complete save, 0 on failure, with `out` untouched).
 * Used by the save-slot marshal in main.c. */
int dk_eng_script_activ_image(dk_engine_state_t *st,
                              const uint8_t *table, int count,
                              uint8_t out[360], size_t *len_out);

/* ------------------------------------------------------------------ */
/* Segments 298a / 2c5b / 2c7c -- packed-data transforms, rects.       */
/* (Pure functions: no `st`.)                                          */
/* ------------------------------------------------------------------ */

/* 298a:000c FUN_298a_000c -- packed-data transform: byte-swaps
 * words in a tangled pattern until a 0 word is found; returns a
 * count.  Ported literally from the decompile; LOW CONFIDENCE
 * (its only caller ignores the return) -- see NOTES.md. */
int dk_eng_FUN_298a_000c(uint8_t *p);

/* Length-bounded form of 298a:000c for the NPC-table
 * loader.  Same transform, but every word access is checked
 * against `len`; returns -1 (buffer partly transformed, caller
 * must discard it) instead of walking past the chunk on a
 * corrupt/truncated table with no terminator. */
int dk_eng_FUN_298a_000c_bounded(uint8_t *p, size_t len);

/* 298a:005d FUN_298a_005d -- byte-swap every 3rd word of `count`
 * 3-word groups, in place.  (A do-while in the original: it runs
 * once even when count is 0.) */
void dk_eng_FUN_298a_005d(uint8_t *p, int count);

/* 298a:007b FUN_298a_007b -- byte-swap the first word of each of
 * `count` 2-word groups, in place. */
void dk_eng_FUN_298a_007b(uint8_t *p, int count);

/* 298a:0098 FUN_298a_0098 -- byte-swap every word of `count` words,
 * in place. */
void dk_eng_FUN_298a_0098(uint8_t *p, int count);

/* 298a:00b4 FUN_298a_00b4 -- bubble-sort `count` int16 (x, y) point
 * pairs by x, swapping both words of the pair. */
void dk_eng_FUN_298a_00b4(uint8_t *points, int count);

/* 2c5b:0000 FUN_2c5b_0000 -- rect overlap: 0 if r2.x1 < r1.x0 ||
 * r2.y1 < r1.y0 || r1.x1 < r2.x0 || r1.y1 < r2.y0, else 1.  Rects
 * are int16[4] {x0, y0, x1, y1}. */
int dk_eng_FUN_2c5b_0000(const int16_t *r1, const int16_t *r2);

/* 2c7c:000a FUN_2c7c_000a -- byte-swap: ((v & 0xFF) << 8) | (v >> 8).
 * Takes a pointer, returns the swapped VALUE, does not modify in
 * place. */
uint16_t dk_eng_FUN_2c7c_000a(const uint8_t *p);

/* ------------------------------------------------------------------ */
/* Segment 2d8c -- sprite-table measure.                               */
/*                                                                     */
/* The table is a far-pointer table of 4-byte entries; the entry's     */
/* first two bytes (b0, b1) pack the sprite's size: 0004 returns       */
/* b0 << 4; 0048 returns b1; 0085 sets *w = b0 << 4 and                 */
/* *h = ((b0 >> 4) << 8) | b1.  The decompile's "& 0xF" rendering is  */
/* a far-pointer normalisation artefact -- see NOTES.md.  A table      */
/* far pointer with segment 0 resolves against the 1126 heap buffer;  */
/* a DGROUP-segment table resolves through dk_eng_farptr.  The forms  */
/* below are spells.h's (spells.c calls 0085 this way); world.h       */
/* declares 0085 without `st` and with a host pointer -- see NOTES.md.*/
/* ------------------------------------------------------------------ */

/* 2d8c:0004 FUN_2d8c_0004 -- table[idx] byte 0 << 4, or 0 when the
 * table does not resolve.  The entry is a u32 BYTE OFFSET into
 * the table (not the entry bytes themselves): the original loads
 * the u32 at table + idx*4, adds the table offset, normalises
 * the far pointer, and reads byte 0 at the resulting target.
 * See NOTES.md and INTEGRATION.md. */
int dk_eng_FUN_2d8c_0004(dk_engine_state_t *st, int idx, dk_farptr_t table);

/* 2d8c:0048 FUN_2d8c_0048 -- table[idx] byte 1, or 0 when the table
 * does not resolve (same u32-offset entry layout as 0004). */
uint8_t dk_eng_FUN_2d8c_0048(dk_engine_state_t *st, int idx,
                            dk_farptr_t table);

/* 2d8c:0085 FUN_2d8c_0085 -- table[idx] width/height (see above);
 * writes 0/0 when the table does not resolve.  *w_out =
 * target[0] << 4, *h_out = ((target[0] >> 4) << 8) | target[1]. */
void dk_eng_FUN_2d8c_0085(dk_engine_state_t *st, int sprite,
                         dk_farptr_t table, int *w_out, uint16_t *h_out);

/* ------------------------------------------------------------------ */
/* Cross-subsystem functions helpers calls (extern prototypes).        */
/* Each is owned by another subsystem; the form below is the one      */
/* helpers adopts.  Conflicts with other headers' declarations are    */
/* recorded in NOTES.md (DEPENDENCIES).  Do NOT include the owning    */
/* subsystem's header here: several declare the same symbols with    */
/* different signatures.                                              */
/* ------------------------------------------------------------------ */

/* --- screens (dialogue / panels / file prompts) --- */
void dk_eng_dialogue_line_builder(dk_engine_state_t *st, const char *msg,
                                  unsigned int code);
void dk_eng_FUN_1a4a_03c7(dk_engine_state_t *st, dk_char_record_t *rec,
                         const char *msg, int code);
void dk_eng_FUN_1a4a_041c(dk_engine_state_t *st);
int dk_eng_FUN_1a4a_0537(dk_engine_state_t *st, dk_char_record_t *rec,
                         unsigned int filter, int limit);
void dk_eng_FUN_13ad_0190(dk_engine_state_t *st, const char *msg);
void dk_eng_FUN_13ad_16a4(dk_engine_state_t *st, int mode);
bool dk_eng_FUN_13ad_06a7(dk_engine_state_t *st, int msg_idx);
void dk_eng_FUN_13ad_048d(dk_engine_state_t *st, int mode);
void dk_eng_FUN_11dc_0756(dk_engine_state_t *st, int mode, int x, int y);
void dk_eng_FUN_2951_01f6(dk_engine_state_t *st, int a, int b, int chunk,
                          dk_farptr_t dst);
void dk_set_overlay_mode(int mode); /* 2ac6:0257 */
/* Renderer overlay attached-state detach (renderer.c);
 * declared here too so the launcher can drop the pointer
 * before freeing the engine state. */
void dk_eng_overlay_detach_state(dk_engine_state_t *st);
void dk_input_pump(dk_engine_state_t *st);

/* --- renderer / dosbios (mapped, not ported) --- */
uint8_t *dk_eng_resolve_farptr(dk_engine_state_t *st, dk_farptr_t fp);
const uint8_t *dk_eng_resolve_farptr_c(const dk_engine_state_t *st,
                                       dk_farptr_t fp);
void dk_eng_FUN_2f99_004b(dk_engine_state_t *st, dk_farptr_t node);
uint8_t *dk_eng_renderer_target(void);
void dk_eng_renderer_set_target(uint8_t *buf);
/* Length-bounded forms (renderer.c). */
uint8_t *dk_eng_resolve_farptr_len(dk_engine_state_t *st,
                                   dk_farptr_t fp, size_t *out_len);
const uint8_t *dk_eng_resolve_farptr_c_len(const dk_engine_state_t *st,
                                           dk_farptr_t fp,
                                           size_t *out_len);
size_t dk_eng_renderer_target_len(void);
void dk_eng_renderer_set_target_len(uint8_t *buf, size_t len);
void dk_eng_FUN_2ca0_0190(int mode, int x, int y, dk_farptr_t dst,
                          dk_farptr_t src);
void dk_eng_FUN_2ca0_016a(int a, int b);
void dk_eng_FUN_2ca0_017d(int a, int b);
void dk_eng_FUN_2d24_000a(int x0, int y0, int x1, int y1, int color);
void dk_eng_FUN_2cf6_0238(int x, int y, int x2, int color);
void dk_eng_FUN_2998_05c6(dk_engine_state_t *st);
void dk_eng_FUN_2b66_00e6(void);
int dk_eng_FUN_2b27_01ef(void);
void dk_eng_FUN_2a9f_0047(dk_engine_state_t *st, int value);

/* --- spells --- */
void dk_eng_FUN_170e_0006(dk_engine_state_t *st, int idx);
void dk_eng_FUN_28a0_0448(dk_engine_state_t *st, dk_char_record_t *rec,
                          int slot, int enable);

/* --- world --- */
void dk_eng_FUN_1564_000c(dk_engine_state_t *st);
void dk_eng_turning_handler(dk_engine_state_t *st);

/* --- combat --- */
void dk_eng_FUN_1f9d_10e1(dk_engine_state_t *st);
void dk_eng_FUN_191b_066d(dk_engine_state_t *st);

/* --- main (no header yet; signatures are best guesses) --- */
void dk_eng_FUN_1055_0f1e(dk_engine_state_t *st);
void dk_eng_FUN_1055_0f53(dk_engine_state_t *st, const char *filename);
void dk_eng_FUN_1055_0bc5(dk_engine_state_t *st);
void dk_eng_FUN_1055_015c(dk_engine_state_t *st);

/* --- scripts --- */
int dk_eng_script_load_vars(dk_engine_state_t *st, const char *game_dir);
void dk_eng_script_free_vars(dk_engine_state_t *st);
int dk_eng_script_load_blocks(dk_engine_state_t *st, const char *game_dir,
                              const uint8_t *table, int count);
int dk_eng_script_save_active(dk_engine_state_t *st, const char *game_dir);
/* NEW ACCESSOR (invented name): scripts must provide the objet
 * buffer (the 210-byte script-variable buffer it owns as static
 * s_objet_buf) for 2645:0db5 to write.  Returns NULL when the
 * buffer is unavailable; *out_len receives its length.  See
 * NOTES.md (OPEN item). */
const uint8_t *dk_eng_script_objet_data(dk_engine_state_t *st,
                                        size_t *out_len);

/* --- sound --- */
void dk_sound_play_song(dk_engine_state_t *st, int song_id);

#ifdef __cplusplus
}
#endif

#endif /* DRAKKHEN_ENGINE_HELPERS_H */
