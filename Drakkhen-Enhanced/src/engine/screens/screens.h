/* screens.h -- the Drakkhen engine screens subsystem (Stage 2b part 2).
 *
 * Owns the 109 CSV functions (logs/engine_subsystems.csv, subsystem ==
 * screens): the inventory / character / dialogue / shop / temple UI,
 * the F-key handlers and the message screens, plus two interior entry
 * points the CSV does not list as rows but other subsystems call:
 * 11dc:1c58 (SIGNATURES.md) and 2743:062d (SIGNATURES.md).
 *
 * Conventions (see port/src/engine/README.md):
 *   - Every function takes dk_engine_state_t *st first and reaches
 *     DGROUP only through its named fields, except the three
 *     sound-contract functions, whose signatures are fixed by
 *     sound_game.h (dk_inventory_enter_save / dk_inventory_exit_restore
 *     / dk_draw_options_box take no state; dk_11dc_073f takes only the
 *     mode int).  Those three read state, when they need it, through
 *     the attached-state pointer installed by
 *     dk_eng_screens_attach_state() -- see below.  That pointer is a
 *     reference to main's single state struct, never a copy.
 *   - Function names are dk_eng_<name> where the decompile/CSV gives
 *     an established name, else dk_eng_FUN_<seg>_<off>.  Every
 *     function carries its original seg:off in a comment.
 *   - The engine never seeds its RNG: random(n) is dk_lcg_rand() % n
 *     (FUN_2429_000f wraps the LCG rand, 2fcc:0013), n < 1 gives 0 and
 *     consumes no random number.  Never libc rand().
 *   - Drawing goes through the renderer/platform layer only; this
 *     subsystem implements no drawing primitive.  Renderer routines
 *     are declared as externs at the bottom of this header.
 *   - Message strings live in DGROUP (st->string_block, the message
 *     tables).  Screens code resolves a DGROUP far pointer to a host
 *     string with dk_scr_resolve_str() (screens.c); callers pass
 *     plain C strings.
 *
 * Cross-subsystem signature conflicts known at write time (the
 * coordinator reconciles them; see NOTES.md "Signature conflicts"):
 *   - dk_eng_dialogue_line_builder: scripts.h declares (st, const
 *     char *, int); spells.h declares (st, u16 off, u16 seg, u16
 *     code); world.h declares (st, const char *, unsigned int).
 *     This header declares (st, const char *, unsigned int).
 *   - dk_eng_FUN_2435_0f25: scripts.h declares (st, rec, int, int);
 *     spells.h declares (st, rec, uint16_t, int).  This header
 *     follows scripts.h.
 *   - dk_eng_FUN_2ca0_0190 (blitter): world.h declares it without a
 *     state parameter; spells.h declares it with one.  This header
 *     follows world.h / SIGNATURES.md (5 args, no state).
 *   - dk_eng_FUN_2cf6_0004 (line draw): world.h declares it without
 *     a state parameter; spells.h declares it with one.  This header
 *     follows world.h.
 */

#ifndef DRAKKHEN_ENGINE_SCREENS_H
#define DRAKKHEN_ENGINE_SCREENS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "drakkhen/records.h" /* dk_char_record_t, dk_item_t */
#include "drakkhen/types.h"   /* u8/u16/u32, dk_farptr_t */
#include "engine_state.h"     /* dk_engine_state_t */

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ */
/* Attached state (sound-contract functions only).                     */
/*                                                                     */
/* dk_11dc_073f(int) is called by the sound engine without a state     */
/* pointer, but the original reads the font-table far pointer from     */
/* DGROUP 0x59D8/0x59DA.  Main (or the coordinator's wiring) calls     */
/* dk_eng_screens_attach_state(&g_eng) once at startup; the           */
/* no-state functions then read through that pointer.  It is a        */
/* reference to the single engine state, never a second copy.  If      */
/* nothing was attached, dk_11dc_073f still installs the mode and     */
/* uses a zero font-table pointer (the renderer treats that as         */
/* "no table installed").                                             */
/* ------------------------------------------------------------------ */

void dk_eng_screens_attach_state(dk_engine_state_t *st);

/* Install the game directory used by the file loads that take a
 * game_dir (1a4a:0114, drk_file_open).  Main calls this once at
 * startup; until then the directory is NULL (bare filenames). */
void dk_eng_screens_set_game_dir(const char *dir);
const char *dk_eng_screens_game_dir(void);

/* ------------------------------------------------------------------ */
/* Sound-contract functions (signatures fixed by sound_game.h).        */
/* ------------------------------------------------------------------ */

/* 1a4a:00b2 -- inventory_enter_save: save the screen on entering an
 * inventory/overlay screen (blitter window (0,0x13F) / (0,199)). */
void dk_inventory_enter_save(void);

/* 1a4a:0091 -- inventory_exit_restore: restore the screen on
 * leaving an inventory/overlay screen (blitter window
 * (0x40,0x13F) / (3,0x82)). */
void dk_inventory_exit_restore(void);

/* 1a4a:028a -- dk_draw_options_box: draw the options screen's panel
 * background (rectangle (0x57,0x8F)-(0xE8,0xBC), colour 0xD1).  The
 * original lives at 1a4a:028a; the sound agent named it
 * dk_draw_options_box. */
void dk_draw_options_box(void);

/* 11dc:073f -- install the message-table/font pointer (DGROUP
 * 0x59D8/0x59DA) and mode byte `param` (renderer 2e33:00df). */
void dk_11dc_073f(int param);

/* ------------------------------------------------------------------ */
/* Segment 11dc -- dialogue/UI screens (40).                           */
/* ------------------------------------------------------------------ */

/* 11dc:0004 -- FUN_11dc_0004: party damage tick from the world
 * (sprite-position check, then 1000 damage via 1a4a:0646). */
void dk_eng_FUN_11dc_0004(dk_engine_state_t *st);

/* 11dc:00b8 -- FUN_11dc_00b8: turn the party 16 steps and redraw. */
void dk_eng_FUN_11dc_00b8(dk_engine_state_t *st);

/* 11dc:010c -- FUN_11dc_010c: building-entry gate; returns 0, 1 or 2. */
int dk_eng_FUN_11dc_010c(dk_engine_state_t *st);

/* 11dc:01eb -- FUN_11dc_01eb: draw the deployed party portraits. */
void dk_eng_FUN_11dc_01eb(dk_engine_state_t *st);

/* 11dc:0236 -- FUN_11dc_0236: random deployed-party portrait refresh. */
void dk_eng_FUN_11dc_0236(dk_engine_state_t *st);

/* 11dc:02c1 -- FUN_11dc_02c1: area trigger in the x band
 * 0x20C8..0x212C (random song / cutscene). */
void dk_eng_FUN_11dc_02c1(dk_engine_state_t *st);

/* 11dc:0313 -- FUN_11dc_0313: area trigger (position/zone based). */
void dk_eng_FUN_11dc_0313(dk_engine_state_t *st);

/* 11dc:03e2 -- FUN_11dc_03e2: area trigger (position/zone based). */
void dk_eng_FUN_11dc_03e2(dk_engine_state_t *st);

/* 11dc:051c -- FUN_11dc_051c: empty in the original (a bare
 * return); its one call site (055d) passes two arguments the body
 * never reads.  Kept with the call-site shape. */
void dk_eng_FUN_11dc_051c(dk_engine_state_t *st, int unused1, int unused2);

/* 11dc:0521 -- FUN_11dc_0521: blit the sprite at the 0x6786 far
 * pointer at (x, y), mode = script_table[4 + idx]. */
void dk_eng_FUN_11dc_0521(dk_engine_state_t *st, int x, int y, int idx);

/* 11dc:055d -- FUN_11dc_055d: dialogue display helper (see .c). */
void dk_eng_FUN_11dc_055d(dk_engine_state_t *st);

/* 11dc:05d3 -- FUN_11dc_05d3: dialogue display helper (see .c). */
void dk_eng_FUN_11dc_05d3(dk_engine_state_t *st);

/* 11dc:0694 -- FUN_11dc_0694: small helper (see .c). */
void dk_eng_FUN_11dc_0694(dk_engine_state_t *st);

/* 11dc:06a6 -- FUN_11dc_06a6: message/flag helper (see .c). */
void dk_eng_FUN_11dc_06a6(dk_engine_state_t *st);

/* 11dc:073f -- state-taking twin of dk_11dc_073f (above). */
void dk_eng_FUN_11dc_073f(dk_engine_state_t *st, int param);

/* 11dc:0756 -- FUN_11dc_0756: blit the saved screen area back
 * (mode/x/y + the 0x67A6 source far pointer). */
void dk_eng_FUN_11dc_0756(dk_engine_state_t *st, int mode, int x, int y);

/* 11dc:077b -- FUN_11dc_077b: frame copy via 2cf1:0002. */
void dk_eng_FUN_11dc_077b(dk_engine_state_t *st);

/* 11dc:07ac -- FUN_11dc_07ac: restore the saved screen area
 * (2cec:0020, saved buffer -> framebuffer).  Also declared in
 * world.h. */
void dk_eng_FUN_11dc_07ac(dk_engine_state_t *st);

/* 11dc:07cd -- FUN_11dc_07cd: save the screen area
 * (2cec:0020, framebuffer -> saved buffer). */
void dk_eng_FUN_11dc_07cd(dk_engine_state_t *st);

/* 11dc:07ee -- FUN_11dc_07ee: double screen restore with a present
 * in between (flicker/flash effect). */
void dk_eng_FUN_11dc_07ee(dk_engine_state_t *st);

/* 11dc:07fc -- FUN_11dc_07fc: screen restore + the 1a4a:02a7
 * dialogue-panel draw. */
void dk_eng_FUN_11dc_07fc(dk_engine_state_t *st);

/* 11dc:0806 -- FUN_11dc_0806: song-0x12 animation (3 x 15 frames
 * of the 0x5988 sprite). */
void dk_eng_FUN_11dc_0806(dk_engine_state_t *st);

/* 11dc:0863 -- FUN_11dc_0863: load a file chunk (filename-table
 * entry 5) into the 0x5988 buffer. */
void dk_eng_FUN_11dc_0863(dk_engine_state_t *st);

/* 11dc:0894 -- FUN_11dc_0894: screen helper (see .c). */
void dk_eng_FUN_11dc_0894(dk_engine_state_t *st);

/* 11dc:0955 -- FUN_11dc_0955: screens fallback used by the TELEPOR
 * spell handler when unk_6984 is set (also declared in spells.h). */
void dk_eng_FUN_11dc_0955(dk_engine_state_t *st);

/* 11dc:09f7 -- FUN_11dc_09f7: screen helper (see .c). */
void dk_eng_FUN_11dc_09f7(dk_engine_state_t *st);

/* 11dc:0a34 -- FUN_11dc_0a34: screen helper (see .c). */
void dk_eng_FUN_11dc_0a34(dk_engine_state_t *st);

/* 11dc:0ac9 -- FUN_11dc_0ac9: screen helper (see .c). */
void dk_eng_FUN_11dc_0ac9(dk_engine_state_t *st);

/* 11dc:0bd5 -- FUN_11dc_0bd5: death/resurrection animation for
 * party member `idx` (song 0x1A, 20 frames, then 191b:064a). */
void dk_eng_FUN_11dc_0bd5(dk_engine_state_t *st, int idx);

/* 11dc:0cd8 -- temple_service: temple service for party member
 * `idx` (also declared in spells.h). */
void dk_eng_temple_service(dk_engine_state_t *st, int idx);

/* 11dc:0e65 -- FUN_11dc_0e65: true when party member `idx` is
 * dead (hp_cur == 0). */
bool dk_eng_FUN_11dc_0e65(dk_engine_state_t *st, int idx);

/* 11dc:0e8a -- FUN_11dc_0e8a: small helper (see .c). */
void dk_eng_FUN_11dc_0e8a(dk_engine_state_t *st);

/* 11dc:0ebe -- FUN_11dc_0ebe: screen helper (see .c). */
void dk_eng_FUN_11dc_0ebe(dk_engine_state_t *st);

/* 11dc:10ae -- FUN_11dc_10ae: find a live party member whose
 * 19c1 coordinate lies in the (a, b) x (3, c) window; returns the
 * member index or -1. */
int dk_eng_FUN_11dc_10ae(dk_engine_state_t *st, int a, int b, int c);

/* 11dc:1119 -- FUN_11dc_1119: building-interior entry driver;
 * returns 1 when the 0ebe interior was entered, else 0. */
int dk_eng_FUN_11dc_1119(dk_engine_state_t *st);

/* 11dc:170f -- FUN_11dc_170f: screen helper (see .c). */
void dk_eng_FUN_11dc_170f(dk_engine_state_t *st);

/* 11dc:1825 -- FUN_11dc_1825: small helper (see .c). */
void dk_eng_FUN_11dc_1825(dk_engine_state_t *st);

/* 11dc:1856 -- FUN_11dc_1856: draw the price/message box for
 * code `code` (loads the box data via 1a4a:0114). */
void dk_eng_FUN_11dc_1856(dk_engine_state_t *st, int code);

/* 11dc:1b81 -- FUN_11dc_1b81: screen helper (see .c). */
void dk_eng_FUN_11dc_1b81(dk_engine_state_t *st);

/* 11dc:1c58 -- FUN_11dc_1c58: separate function inside 1b81's
 * range (SIGNATURES.md); returns the sub-call's result.  Not a CSV
 * row; the scripts subsystem calls it. */
int dk_eng_FUN_11dc_1c58(dk_engine_state_t *st);

/* 11dc:1c88 -- FUN_11dc_1c88: screen helper (see .c). */
void dk_eng_FUN_11dc_1c88(dk_engine_state_t *st);

/* ------------------------------------------------------------------ */
/* Segment 13ad -- main-module dialogue/message screens (7).           */
/* ------------------------------------------------------------------ */

/* 13ad:0190 -- FUN_13ad_0190: dialog/message display.  `msg` is the
 * message farptr to show (NULL draws only the msg_base_3 entry-35
 * line); the function swaps in the visible page, draws the box and
 * the centred lines, waits for a key, then restores. */
void dk_eng_FUN_13ad_0190(dk_engine_state_t *st, const char *msg);

/* 13ad:04b7 -- FUN_13ad_04b7: dialog-flow chain step: shows the
 * message-table entry selected by unk_6980 / shop_flag_byte. */
void dk_eng_FUN_13ad_04b7(dk_engine_state_t *st);

/* 13ad:04f8 -- FUN_13ad_04f8: dialog-flow chain step: draws the
 * option box for message index `msg_idx` and waits for F1/F2/F3
 * (or ESC); returns the chosen value (-2 = none, -1 = ESC-abort). */
int dk_eng_FUN_13ad_04f8(dk_engine_state_t *st, int msg_idx, int mode);

/* 13ad:06a7 -- FUN_13ad_06a7: dialog-flow chain step: asks the
 * save/load question for message index `msg_idx`; returns false
 * when the user aborts or the file open fails. */
bool dk_eng_FUN_13ad_06a7(dk_engine_state_t *st, int msg_idx);

/* 13ad:0e26 -- FUN_13ad_0e26: yes/no confirm dialogue: builds
 * the 5-line panel for `msg`/`code`, waits for 'Y' (0x15) or
 * 'N' (0x31); returns 1 for Y, 0 for N (Stage 2d disassembly;
 * Ghidra rendered the wait as an unconditional loop). */
int dk_eng_FUN_13ad_0e26(dk_engine_state_t *st, const char *msg,
                         unsigned int code);

/* 13ad:0ed1 -- FUN_13ad_0ed1: quit confirm; Y -> 13ad:16a4(0). */
void dk_eng_FUN_13ad_0ed1(dk_engine_state_t *st);

/* 13ad:0d1a -- save-adventure wrapper (no Ghidra function):
 * callback clear, 041c, overlay 0x40, 13ad:0749, Ok/Aborted
 * message, callback/overlay restore.  Called by 0ef0 Save. */
void dk_eng_FUN_13ad_0d1a(dk_engine_state_t *st);

/* 13ad:0ef0 -- in-game menu (Save/Load/Music/Quit/Cancel; no
 * Ghidra function).  Reached via 2435:1d31 grid cell 8 through
 * dk_eng_dialogue_grid_dispatch (main-owned dispatch). */
void dk_eng_FUN_13ad_0ef0(dk_engine_state_t *st);

/* 13ad:1675 -- FUN_13ad_1675: phial messages via 2f15:000d; `v1`/`v2`
 * are the two varargs of the middle message. */
void dk_eng_FUN_13ad_1675(dk_engine_state_t *st, int v1, int v2);

/* ------------------------------------------------------------------ */
/* Segment 1a4a -- inventory/dialogue string helpers (8).              */
/* ------------------------------------------------------------------ */

/* 1a4a:0261 -- FUN_1a4a_0261: draw the string from 1a4a:0730 at
 * (x, y) in the framebuffer. */
void dk_eng_FUN_1a4a_0261(dk_engine_state_t *st, int x, int y, int code);

/* 1a4a:02a7 -- FUN_1a4a_02a7: draw the dialogue panel (the 5
 * dialogue lines whose flags have bit 0x300 set). */
void dk_eng_FUN_1a4a_02a7(dk_engine_state_t *st);

/* 1a4a:033d -- dialogue_line_builder: shift the dialogue lines up
 * and append `msg` with flags `code` (| 0x300). */
void dk_eng_dialogue_line_builder(dk_engine_state_t *st, const char *msg,
                                  unsigned int code);

/* 1a4a:03c7 -- FUN_1a4a_03c7: show a message for a character
 * (name-prefixed): builds "<name> <msg>" then calls the dialogue
 * line builder.  Signature as established by spells.h. */
void dk_eng_FUN_1a4a_03c7(dk_engine_state_t *st, dk_char_record_t *rec,
                          const char *msg, int code);
/* 03c7 with a bare name string (Stage 2w; see combat.h). */
void dk_eng_FUN_1a4a_03c7_name(dk_engine_state_t *st, const char *name,
                               const char *msg, int code);

/* 1a4a:041c -- FUN_1a4a_041c: clear the dialogue panel (append the
 * empty message-table entry 5 times). */
void dk_eng_FUN_1a4a_041c(dk_engine_state_t *st);

/* 1a4a:0537 -- FUN_1a4a_0537: item display + apply for record
 * `rec`: walks the magic-item slots, shows matching items and
 * applies them (via 1b20:0f1e); returns the accumulated cost. */
int dk_eng_FUN_1a4a_0537(dk_engine_state_t *st, dk_char_record_t *rec,
                         unsigned int filter, int limit);

/* ------------------------------------------------------------------ */
/* Segment 1b20 -- inventory / character screens (14).                 */
/* ------------------------------------------------------------------ */

/* 1b20:0701 -- FUN_1b20_0701: item click handler (zone hit-test
 * via 1564:01f7, then 05f0).  `flag`/`slot` are the two int
 * arguments the callers pass; `item` is the item slot.  Returns
 * the 05f0 result, or (hit-test value & 0xFF00) when the click
 * missed. */
unsigned int dk_eng_FUN_1b20_0701(dk_engine_state_t *st, int flag, int slot,
                                  dk_item_t *item);

/* 1b20:0768 -- FUN_1b20_0768: signed-integer formatter (recovered
 * in full): "+123", "-45", or "" for zero, in the shared buffer
 * at DS:0x59E8; returns a pointer to it. */
const char *dk_eng_FUN_1b20_0768(dk_engine_state_t *st, int value);

/* 1b20:0819 -- FUN_1b20_0819: draw the item list `items` (count
 * slots) at x: names via item_names_ptr, quantities via 0768. */
void dk_eng_FUN_1b20_0819(dk_engine_state_t *st, const dk_item_t *items,
                          int count, int x);

/* 1b20:09bc -- FUN_1b20_09bc: dialogue display via 11dc:073f +
 * 1a4a:0261/0537. */
void dk_eng_FUN_1b20_09bc(dk_engine_state_t *st);

/* 1b20:09ed -- FUN_1b20_09ed: draw `msg` in the stat grid at cell
 * `idx` ((idx/3)*0x42+0x58, (idx%3)*8+0x60). */
void dk_eng_FUN_1b20_09ed(dk_engine_state_t *st, int idx, const char *msg);

/* 1b20:0a21 -- FUN_1b20_0a21: stat-display driver (8
 * message-table lines via 09ed). */
void dk_eng_FUN_1b20_0a21(dk_engine_state_t *st);

/* 1b20:0bfe -- FUN_1b20_0bfe: draw the character screen layout
 * (count entries from the DGROUP table at 0x0C14). */
void dk_eng_FUN_1b20_0bfe(dk_engine_state_t *st, int count);

/* 1b20:0ce4 -- FUN_1b20_0ce4: inventory display driver (calls the
 * 1a4a stat getters + 11dc:073f). */
void dk_eng_FUN_1b20_0ce4(dk_engine_state_t *st);

/* 1b20:0f88 -- FUN_1b20_0f88: inventory-item handler, called
 * from 139f cases 0 and 3.  Returns 1 only on the sell path
 * (unk_54f0 = slot code + 1, 6d72 = 0), else 0. */
int dk_eng_FUN_1b20_0f88(dk_engine_state_t *st);

/* 1b20:10da -- FUN_1b20_10da: inventory-screen state setter:
 * sets 0x6CE4 = mode, 0x59C8 = 1, and halves the 2d8c:0085
 * outputs into 0x5A2C/0x6096. */
void dk_eng_FUN_1b20_10da(dk_engine_state_t *st, int mode);

/* 1b20:1110 -- FUN_1b20_1110: jade-pooling / item-select
 * driver, called from 139f case 2 (return value discarded). */
void dk_eng_FUN_1b20_1110(dk_engine_state_t *st);

/* 1b20:1296 -- FUN_1b20_1296: character-screen click handler,
 * called from 139f case 1.  Returns 1 on member (re)select or
 * dismiss (6d72 set), else 0. */
int dk_eng_FUN_1b20_1296(dk_engine_state_t *st);

/* 1b20:139f -- FUN_1b20_139f: character/inventory screen.
 * Reads member index 0x6D72.  Flattened loop: returns
 * main_loop_flag while the screen stays up, 6d72 (0) on
 * dismiss/sell.  Cases: 0/3 -> 0f88, 1 -> 1296, 2 -> 1110. */
int dk_eng_FUN_1b20_139f(dk_engine_state_t *st);

/* 1b20:15a0 -- FUN_1b20_15a0: F5-F8 member-selection handler
 * (calls 139f). */
void dk_eng_FUN_1b20_15a0(dk_engine_state_t *st);

/* ------------------------------------------------------------------ */
/* Segment 1c82 -- message screens (2).                                */
/* ------------------------------------------------------------------ */

/* 1c82:0e5d -- FUN_1c82_0e5d: message screen display for record
 * `rec` at row `idx` (blit + text + rect + 11dc:073f). */
void dk_eng_FUN_1c82_0e5d(dk_engine_state_t *st, dk_char_record_t *rec,
                          int idx);

/* 1c82:0fb2 -- FUN_1c82_0fb2: screen driver (0e17 + 0e5d). */
void dk_eng_FUN_1c82_0fb2(dk_engine_state_t *st);

/* ------------------------------------------------------------------ */
/* Segment 1f9d -- monster velocity/state decay (1).                   */
/* ------------------------------------------------------------------ */

/* 1f9d:0ea9 -- FUN_1f9d_0ea9: monster velocity/state decay for
 * record `rec` (dispatches on rec byte +0x22, 1..4; Stage 2j
 * disassembly correction -- Ghidra's shop-loop "case 3" was
 * 2743:1319 merged in error).  Returns the done flag. */
unsigned int dk_eng_FUN_1f9d_0ea9(dk_engine_state_t *st,
                                 dk_char_record_t *rec);

/* ------------------------------------------------------------------ */
/* Segment 2435 -- dialogue / conversation / grid (7).                 */
/* ------------------------------------------------------------------ */

/* 2435:01fa -- FUN_2435_01fa: dialogue_line_builder wrapper
 * (scripts.h: dk_eng_show_dialogue_line). */
void dk_eng_show_dialogue_line(dk_engine_state_t *st, const char *msg);

/* 2435:087d -- FUN_2435_087d: message display (copies a message
 * into a slot); scripts.h: dk_eng_display_item_message. */
void dk_eng_display_item_message(dk_engine_state_t *st, const char *msg,
                                 int index);

/* 2435:0f25 -- FUN_2435_0f25: spellbook screen for a spellbook
 * item (record `rec`, variant `param`, mode `mode`). */
void dk_eng_FUN_2435_0f25(dk_engine_state_t *st, dk_char_record_t *rec,
                          int param, int mode);

/* 2435:15ef -- FUN_2435_15ef: dialogue (see .c). */
void dk_eng_FUN_2435_15ef(dk_engine_state_t *st);

/* Dialogue-grid interior entries (Stage 2f; DGROUP 0x2810
 * table, no arguments -- selected character via globals).
 * Cell 0 = 1c4c below, cell 1 = 1631 (scripts), cell 8 =
 * 13ad:0ef0. */
void dk_eng_FUN_2435_167c(dk_engine_state_t *st); /* cell 5 */
void dk_eng_FUN_2435_16b1(dk_engine_state_t *st); /* helper */
void dk_eng_FUN_2435_16c3(dk_engine_state_t *st, int mode);
void dk_eng_FUN_2435_18c6(dk_engine_state_t *st); /* cell 3 */
void dk_eng_FUN_2435_190f(dk_engine_state_t *st); /* cell 6 */
void dk_eng_FUN_2435_1b21(dk_engine_state_t *st); /* cell 4 */
void dk_eng_FUN_2435_1b3e(dk_engine_state_t *st); /* cell 2 */
void dk_eng_FUN_2435_1d18(dk_engine_state_t *st); /* cell 7 */

/* 2435:1aae -- FUN_2435_1aae: inventory save/restore around the
 * grid UI. */
void dk_eng_FUN_2435_1aae(dk_engine_state_t *st);

/* 2435:1c4c -- FUN_2435_1c4c: dialogue. */
void dk_eng_FUN_2435_1c4c(dk_engine_state_t *st);

/* 2435:1d31 -- FUN_2435_1d31: mouse hit-test on the 3x3 grid,
 * sets 0x6CEC selected cell; dispatches through the 0x2810
 * function table. */
void dk_eng_FUN_2435_1d31(dk_engine_state_t *st);

/* ------------------------------------------------------------------ */
/* Segment 261b -- F1-F4 key handler (1).                              */
/* ------------------------------------------------------------------ */

/* 261b:000f -- FUN_261b_000f: F1-F4 key handler. */
void dk_eng_FUN_261b_000f(dk_engine_state_t *st);

/* ------------------------------------------------------------------ */
/* Segment 2743 -- shop / conversation screens (27).                   */
/* ------------------------------------------------------------------ */

/* 2743:0000 -- FUN_2743_0000: shop/conversation screen helper. */
void dk_eng_FUN_2743_0000(dk_engine_state_t *st);

/* 2743:001d -- FUN_2743_001d: draw `msg` centred at (0xA0 - w/2,
 * y). */
void dk_eng_FUN_2743_001d(dk_engine_state_t *st, const char *msg, int y);

/* 2743:005b -- FUN_2743_005b: busy-wait loop (param_1 * 100
 * iterations). */
void dk_eng_FUN_2743_005b(dk_engine_state_t *st, int n);

/* 2743:0077 -- FUN_2743_0077: shop/conversation screen helper. */
void dk_eng_FUN_2743_0077(dk_engine_state_t *st);

/* 2743:00fa -- FUN_2743_00fa: shop/conversation screen helper. */
void dk_eng_FUN_2743_00fa(dk_engine_state_t *st);

/* 2743:0198 -- FUN_2743_0198: shop/conversation screen helper. */
void dk_eng_FUN_2743_0198(dk_engine_state_t *st);

/* 2743:01cc -- FUN_2743_01cc: price helper: returns value * 10. */
int dk_eng_FUN_2743_01cc(dk_engine_state_t *st, int value);

/* 2743:01d9 -- FUN_2743_01d9: shop/conversation screen helper. */
void dk_eng_FUN_2743_01d9(dk_engine_state_t *st);

/* 2743:0261 -- FUN_2743_0261: shop dialogue loop for shop-table
 * entry `idx` (same shape as 01d9). */
void dk_eng_FUN_2743_0261(dk_engine_state_t *st, int idx);

/* 2743:02cf -- caseD_1 (2743:02cf): shop/conversation helper.
 * The CSV names both 02cf and 0da8 "caseD_1"; they are distinct
 * functions and are kept apart by address here. */
void dk_eng_FUN_2743_02cf(dk_engine_state_t *st);

/* 2743:03b1 -- dialogue_routine: the dialogue dispatcher.
 * Returns the 01f7 hit-test result (0 = no hit). */
int dk_eng_dialogue_routine(dk_engine_state_t *st);

/* 2743:0477 -- FUN_2743_0477: shop/conversation screen helper. */
void dk_eng_FUN_2743_0477(dk_engine_state_t *st);

/* 2743:04c7 -- FUN_2743_04c7: shop/conversation screen helper:
 * reads a byte from the table at `ptr` for `mode`; returns it
 * (stored to 0x3475..0x3478 by 1f9d:0ea9). */
uint8_t dk_eng_FUN_2743_04c7(dk_engine_state_t *st, int mode,
                            dk_farptr_t ptr);

/* 2743:04ef -- FUN_2743_04ef: find `id` in the shop table
 * (0x6E06); returns the entry index or -1. */
int dk_eng_FUN_2743_04ef(dk_engine_state_t *st, int id);

/* 2743:0520 -- FUN_2743_0520: shop/conversation screen helper
 * (called with 0 by 1f9d:0ea9). */
void dk_eng_FUN_2743_0520(dk_engine_state_t *st, int mode);

/* 2743:062d -- separate tiny init routine inside 0520's range
 * (SIGNATURES.md).  Not a CSV row. */
void dk_eng_FUN_2743_062d(dk_engine_state_t *st);

/* 2743:0644 -- conversation_handler: the conversation dispatcher. */
void dk_eng_conversation_handler(dk_engine_state_t *st);

/* 2743:095c -- FUN_2743_095c: select party member `zone` (2..5)
 * and open that member's screen. */
void dk_eng_FUN_2743_095c(dk_engine_state_t *st, int zone);

/* 2743:09ec -- FUN_2743_09ec: party-member selection handler
 * (re-recovered in decompiled/working/recovered_engine2.c).
 * void(void). */
void dk_eng_FUN_2743_09ec(dk_engine_state_t *st);

/* 2743:0acf -- FUN_2743_0acf: shop/conversation screen helper.
 * Only the head/tail are recoverable (the middle switch is
 * contaminated with foreign code -- see NOTES.md); returns the
 * 6dfa value. */
unsigned int dk_eng_FUN_2743_0acf(dk_engine_state_t *st);

/* 2743:0c38 -- FUN_2743_0c38: alternate party-member selection
 * handler (used when DAT_2fd4_6de4 != 0). */
void dk_eng_FUN_2743_0c38(dk_engine_state_t *st);

/* 2743:0da8 -- caseD_1 (2743:0da8): shop/conversation helper
 * (distinct from 02cf; see above). */
void dk_eng_FUN_2743_0da8(dk_engine_state_t *st);

/* 2743:0e9c -- FUN_2743_0e9c: scan the quest counters down from
 * 6df8-2; returns the first nonzero index. */
int dk_eng_FUN_2743_0e9c(dk_engine_state_t *st);

/* 2743:0eb1 -- FUN_2743_0eb1: advance 6dfa to the next nonzero
 * quest counter (direction by 6dd0), recompute the price (6dfc)
 * and quantity (6de2); returns the counter index. */
int dk_eng_FUN_2743_0eb1(dk_engine_state_t *st);

/* 2743:0fb6 -- FUN_2743_0fb6: the inventory screen driver
 * (2743:0fb6 area; calls 2743:09ec + shop/conversation functions). */
void dk_eng_FUN_2743_0fb6(dk_engine_state_t *st);

/* 2743:122e -- FUN_2743_122e: shop/conversation screen helper. */
void dk_eng_FUN_2743_122e(dk_engine_state_t *st);

/* 2743:12c6 -- FUN_2743_12c6: shop/conversation screen helper. */
void dk_eng_FUN_2743_12c6(dk_engine_state_t *st);

/* 2743:1319 -- shop_interior: the shop interior screen. */
void dk_eng_shop_interior(dk_engine_state_t *st);

/* ------------------------------------------------------------------ */
/* Segment 29f7 -- F-key handler (1).                                  */
/* ------------------------------------------------------------------ */

/* 29f7:008c -- fkey_handler: the F-key dispatcher (F1-F6).
 * Also declared in world.h as dk_eng_fkey_handler. */
void dk_eng_fkey_handler(dk_engine_state_t *st);

/* Read the fkey handler's output pair (RAM 0x260AE/0x260AF).
 * Either pointer may be NULL.  No production consumer yet;
 * this is the test-observability read side (Stage 39). */
void dk_eng_fkey_pair(uint8_t *count, uint8_t *key);

/* ------------------------------------------------------------------ */
/* Segment 2f15 -- phial message formatter (1).                        */
/* ------------------------------------------------------------------ */

/* 2f15:000d -- FUN_2f15_000d: "The phial is filled" message
 * formatter.  `msg` is the message farptr the callers pass;
 * `v1`/`v2` are its varargs.  The recovered body formats a fixed
 * DGROUP string instead -- see NOTES.md. */
void dk_eng_FUN_2f15_000d(dk_engine_state_t *st, const char *msg, int v1,
                          int v2);

/* ------------------------------------------------------------------ */
/* External functions owned by other subsystems -- prototypes per      */
/* SIGNATURES.md and the sibling headers.  Never defined here.         */
/* Integration reconciles the names where sibling headers disagree    */
/* (see the header comment and NOTES.md "Signature conflicts").        */
/* ------------------------------------------------------------------ */

/* --- helpers (1a4a / 1b20 / 1c82 / 2435) --- */
int dk_eng_FUN_1a4a_001c(dk_engine_state_t *st); /* 1a4a:001c: any item? */
void dk_eng_FUN_1a4a_0214(dk_engine_state_t *st); /* 1a4a:0214: wait key */
char *dk_eng_FUN_1a4a_0730(dk_engine_state_t *st, int lo,
                          int hi); /* 1a4a:0730: number -> string */
int dk_eng_FUN_1a4a_044c(dk_engine_state_t *st, int v); /* 1a4a:044c:
 * heading -> int (used by 11dc:1119; returns int) */
int dk_eng_FUN_1f9d_0dc5(dk_engine_state_t *st,
                         dk_char_record_t *rec); /* 1f9d:0dc5:
 * 1 iff the i16 at DGROUP 0x57FA + rec byte +0x4E * 2 is < 0 */
void dk_eng_FUN_1a4a_0461(const uint8_t *src, uint8_t *dst,
                          size_t count); /* 1a4a:0461 far memcpy */
void dk_eng_heal(dk_engine_state_t *st, dk_char_record_t *rec,
                 int amount); /* 1a4a:060e */
void dk_eng_damage(dk_engine_state_t *st, dk_char_record_t *rec,
                   int amount); /* 1a4a:0646 */
int dk_eng_FUN_1b20_000a(dk_engine_state_t *st, dk_item_t *items,
                         int count); /* 1b20:000a (helpers form) */
void dk_eng_FUN_1b20_0117(dk_engine_state_t *st,
                          dk_char_record_t *rec); /* 1b20:0117 (void) */
void dk_eng_FUN_1b20_0395(dk_engine_state_t *st, dk_char_record_t *rec,
                          int slot); /* 1b20:0395: use item (rec,
 * slot) -- the 0f88 call sites pass two extra junk args (0, 1) */
void dk_eng_FUN_1b20_0427(dk_engine_state_t *st,
                          dk_char_record_t *rec,
                          int idx); /* 1b20:0427 */
void dk_eng_FUN_1b20_0536(dk_engine_state_t *st,
                          dk_char_record_t *rec,
                          int idx); /* 1b20:0536 */
int dk_eng_FUN_1b20_05f0(dk_engine_state_t *st, int is_ordinary, int slot,
                        dk_item_t *item); /* 1b20:05f0 */
void dk_eng_FUN_1b20_0f1e(dk_engine_state_t *st, dk_char_record_t *rec,
                          int slot); /* 1b20:0f1e: apply item (rec,
 * slot) -- the 0f88 call sites pass two extra junk args (0, 1) */
int dk_eng_FUN_1a4a_04a1(dk_engine_state_t *st,
                        dk_char_record_t *rec); /* 1a4a:04a1 stat */
int dk_eng_FUN_1a4a_04ba(dk_engine_state_t *st,
                        dk_char_record_t *rec); /* 1a4a:04ba stat */
int dk_eng_FUN_1a4a_04d3(dk_engine_state_t *st,
                        dk_char_record_t *rec); /* 1a4a:04d3 stat */
int dk_eng_FUN_1a4a_04ec(dk_engine_state_t *st,
                        dk_char_record_t *rec); /* 1a4a:04ec stat */
int dk_eng_FUN_1a4a_0505(dk_engine_state_t *st,
                        dk_char_record_t *rec); /* 1a4a:0505 stat */
int dk_eng_FUN_1a4a_051e(dk_engine_state_t *st,
                        dk_char_record_t *rec); /* 1a4a:051e stat */
void dk_qol_award_combat_xp(dk_engine_state_t *st,
                            dk_char_record_t *attacker, uint32_t xp);
void dk_qol_award_scripted_xp(dk_engine_state_t *st, uint32_t xp);
uint32_t dk_qol_next_level_threshold(dk_engine_state_t *st,
                                     dk_char_record_t *rec);
void dk_eng_level_up(dk_engine_state_t *st,
                     dk_char_record_t *rec); /* 1c82:036a */
int dk_eng_give_item(dk_engine_state_t *st, dk_char_record_t *rec,
                     const dk_item_t *item, int qty); /* 2435:0815 */
int dk_eng_make_magic_item(dk_engine_state_t *st, dk_char_record_t *rec,
                           int kind); /* 2435:06cf */
int dk_eng_build_magic_item(dk_engine_state_t *st, dk_char_record_t *rec,
                            int type, int arg,
                            int spell); /* 2435:076d */
void dk_eng_FUN_2435_0006(dk_engine_state_t *st, int idx,
                          int flag); /* 2435:0006 */
int dk_eng_script_stub_compare(void); /* 2435:01f2 */
int dk_eng_script_slot_alive(dk_engine_state_t *st,
                             int slot); /* 2435:0245 */
void dk_eng_script_refresh_and_run(dk_engine_state_t *st,
                                   int flag); /* 2435:030f */
void dk_eng_script_action(dk_engine_state_t *st,
                          int action); /* 2435:1054 */
int dk_eng_FUN_2435_1631(dk_engine_state_t *st); /* 2435:1631 */
void dk_eng_FUN_2435_0680(dk_engine_state_t *st, dk_char_record_t *rec,
                          int *x0, int *y0, int *x1,
                          int *y1); /* 2435:0680 pickup box (helpers) */
int dk_eng_script_reward_magic(dk_engine_state_t *st, unsigned param,
                               uint8_t *ctx,
                               int mode); /* 2435:0924 (scripts) */
int dk_eng_script_reward_weapon(dk_engine_state_t *st, unsigned param,
                                uint8_t *ctx,
                                int mode); /* 2435:09e2 (scripts) */
int dk_eng_script_reward_armour(dk_engine_state_t *st, unsigned param,
                                uint8_t *ctx,
                                int mode); /* 2435:0ae4 (scripts) */
void dk_eng_FUN_1f9d_263a(dk_engine_state_t *st,
                          dk_char_record_t *rec); /* 1f9d:263a (combat) */
int dk_eng_FUN_2c5b_0000(const int16_t *r1,
                         const int16_t *r2); /* 2c5b:0000 rect overlap */
int dk_eng_script_extract(dk_engine_state_t *st, int var, int spec,
                          int sign_ext); /* 2645:0334 */
void dk_eng_script_insert(dk_engine_state_t *st, int var, int spec,
                          int sign_ext, int value); /* 2645:03f4 */
void dk_eng_script_run_entry(dk_engine_state_t *st); /* 2645:0c5b */

/* --- world (1564 / 1e21 / 22db / 29f7 / 1055) --- */
void dk_eng_FUN_1564_000c(dk_engine_state_t *st); /* 1564:000c */
void dk_eng_FUN_1564_01ac(dk_engine_state_t *st,
                          uint16_t v); /* 1564:01ac: view fade step */
void dk_eng_FUN_1564_00b8(dk_engine_state_t *st, int faction, int idx,
                          int *out1, int *out2); /* 1564:00b8 */
void dk_eng_FUN_1564_00fc(dk_engine_state_t *st, int faction, int idx,
                          uint8_t b, int v); /* 1564:00fc */
int dk_eng_FUN_1564_01f7(int x, int y, const int16_t *rects,
                         int count); /* 1564:01f7 hit-test */
void dk_eng_FUN_1564_19c1(dk_engine_state_t *st, int zone,
                          unsigned int *out1,
                          unsigned int *out2); /* 1564:19c1 */
void dk_eng_FUN_1564_1a02(dk_engine_state_t *st, int idx, uint16_t x,
                          uint16_t y); /* 1564:1a02 (combat form) */
void dk_eng_FUN_1564_1a6b(dk_engine_state_t *st, int marker, uint8_t a,
                          uint8_t b); /* 1564:1a6b */
void dk_eng_FUN_1564_11fd(dk_engine_state_t *st); /* 1564:11fd */
void dk_eng_FUN_1564_0793(dk_engine_state_t *st, int slot, int *out1,
                          int *out2, int *out3,
                          int *out4); /* 1564:0793 (4 outs) */
/* The view block lives in world/world.h (dk_view_buffers_t);
 * screens only uses buf_a.  screens.c includes world.h for it.
 * (An earlier revision of this header declared its own
 * layout-identical copy; the integration pass (2026-11-28)
 * removed the duplicate so a TU may include both headers.) */
void dk_eng_turning_handler(dk_engine_state_t *st); /* 29f7:01a0 */
char *dk_eng_scene_draw_and_present(dk_engine_state_t *st,
                                    int present); /* 29f7:08f8 */
void dk_eng_FUN_1055_00fe(dk_engine_state_t *st, int fade); /* 1055:00fe */
void dk_eng_FUN_1055_0bc5(dk_engine_state_t *st); /* 1055:0bc5 */
void dk_eng_FUN_1055_0d1e(dk_engine_state_t *st, int v); /* 1055:0d1e */
void dk_eng_FUN_1055_0f1e(dk_engine_state_t *st); /* 1055:0f1e */
void dk_eng_FUN_1055_12b9(dk_engine_state_t *st); /* 1055:12b9 */
void dk_eng_FUN_1055_0875(dk_engine_state_t *st, int x, int y, int h,
                          int flag); /* 1055:0875 */
void dk_eng_FUN_22db_0003(dk_engine_state_t *st, int dx,
                          int dy); /* 22db:0003 */
void dk_eng_FUN_22db_0086(dk_engine_state_t *st); /* 22db:0086 */
int dk_eng_pay_richest(dk_engine_state_t *st, uint16_t lo,
                       uint16_t hi); /* 1a4a:0821: deduct a 32-bit cost from the richest member; returns the member index or -1 */
int dk_eng_FUN_1a4a_0114(dk_engine_state_t *st, const char *game_dir,
                         int slot, uint8_t *out, int entry); /* 1a4a:0114: load a
 * box data file (helpers form; the game dir comes from
 * dk_eng_screens_set_game_dir) */
void dk_eng_FUN_1ad6_0199(dk_engine_state_t *st, dk_farptr_t buf, int a,
                          int b); /* 1ad6:0199: redraw the party portraits into buf */
void dk_eng_FUN_1564_0af3(dk_engine_state_t *st); /* 1564:0af3 */
void dk_eng_click_dispatcher(dk_engine_state_t *st); /* 170e:1f77 */
void dk_eng_regen_tick(dk_engine_state_t *st); /* 1c82:146c */
void dk_eng_FUN_1055_015c(dk_engine_state_t *st); /* 1055:015c clock tick */
void dk_eng_FUN_1055_0a0b(dk_engine_state_t *st); /* 1055:0a0b */
void dk_eng_FUN_191b_064a(dk_engine_state_t *st, dk_char_record_t *rec,
                          int idx); /* 191b:064a */
void dk_eng_FUN_28f9_0108(dk_engine_state_t *st,
                          unsigned int zone); /* 28f9:0108 area music (sound-owned wrapper; needs the game dir -- see NOTES.md) */
void dk_eng_FUN_28f9_01f8(dk_engine_state_t *st,
                          int param); /* 28f9:01f8 load bank index (sound-owned wrapper; see NOTES.md) */
void dk_eng_FUN_28f9_022a(dk_engine_state_t *st); /* 28f9:022a stop music */
void dk_sound_toggle_mute(dk_engine_state_t *st); /* 13ad:1137 F9 mute */
void dk_eng_FUN_1e21_0166(dk_engine_state_t *st, int x1, int y1, int x2,
                          int y2, int count); /* 1e21:0166: draw a
 * zone-rect frame (5 args at every call site) */
void dk_eng_FUN_1e21_0002(dk_engine_state_t *st); /* 1e21:0002 */
void dk_eng_FUN_1c82_0e17(dk_engine_state_t *st, int idx); /* 1c82:0e17:
 * per-member row draw (1c82 segment, not a screens CSV row) */
void dk_eng_FUN_2435_19b1(dk_engine_state_t *st); /* 2435:19b1 */
void dk_eng_FUN_2435_194a(dk_engine_state_t *st, int a,
                          int b); /* 2435:194a: draw a grid cell */
void dk_eng_FUN_1a4a_01e7(dk_engine_state_t *st, int ms); /* 1a4a:01e7 delay */
void dk_eng_FUN_1f9d_07e7_caseD_1(dk_engine_state_t *st); /* jump into
 * 1f9d:07e7's switch case 1 (called by 1f9d:0ea9) -- see NOTES.md */
int dk_eng_FUN_2ac6_021b(dk_engine_state_t *st, int param); /* 2ac6:021b
 * mode set (renderer form; returns the previous text-state
 * segment word; the 4th arg at the 0da8 call sites is junk and
 * is dropped) */
void dk_eng_dialogue_grid_dispatch(dk_engine_state_t *st,
                                   int cell); /* main-owned: dispatch
 * a 3x3 dialogue-grid cell through the DGROUP table at 0x2810 --
 * see NOTES.md */
void dk_eng_FUN_1564_0f5e(dk_engine_state_t *st,
                          const char *game_dir); /* 1564:0f5e */
void dk_eng_FUN_2435_00a2(dk_engine_state_t *st); /* 2435:00a2 */
unsigned int dk_eng_FUN_2c84_0065(dk_farptr_t ptr); /* 2c84:0065 free
 * (returns a value used by 1f9d:0ea9) */
dk_farptr_t dk_eng_FUN_2c84_0008(int size, int mode); /* 2c84:0008 alloc */
void dk_eng_FUN_298a_007b(uint8_t *p, int count); /* 298a:007b */
int dk_eng_FUN_2645_0e18(dk_engine_state_t *st); /* 2645:0e18 */
int dk_eng_FUN_2645_0d09(dk_engine_state_t *st,
                         const char *filename); /* 2645:0d09 load */
int dk_eng_FUN_2435_02b9(dk_engine_state_t *st); /* 2435:02b9 */
void dk_eng_FUN_13ad_092d(dk_engine_state_t *st); /* 13ad:092d: post-load */
void dk_eng_FUN_1055_0f53(dk_engine_state_t *st,
                          const char *filename); /* 1055:0f53 load */
void dk_eng_FUN_191b_066d(dk_engine_state_t *st); /* 191b:066d */
void dk_eng_FUN_1f9d_10e1(dk_engine_state_t *st); /* 1f9d:10e1 */
void dk_eng_FUN_22db_14e9(dk_engine_state_t *st); /* 22db:14e9 */
void dk_eng_FUN_1e21_0256(dk_engine_state_t *st, int x1, int y1,
                          int x2, int y2, int color, int flag,
                          int splits); /* 1e21:0256 */
void dk_eng_FUN_29f7_05d5(dk_engine_state_t *st); /* 29f7:05d5 */
void dk_eng_FUN_29f7_0531(dk_engine_state_t *st); /* 29f7:0531 */
void dk_eng_FUN_29f7_09bc(dk_engine_state_t *st); /* 29f7:09bc */
int dk_eng_FUN_29f7_0fb4(dk_engine_state_t *st,
                         int arg); /* 29f7:0fb4 (world-owned): called
 * by the 29f7:008c fkey handler when the key is 'A' (0x41, F7
 * scancode); returns a character -- see NOTES.md */

/* --- combat (1f9d / 22db) --- */
dk_farptr_t dk_eng_FUN_1f9d_000b(dk_engine_state_t *st,
                               dk_char_record_t *rec); /* 1f9d:000b: sprite-data far pointer for rec */
void dk_eng_FUN_1f9d_06f1(dk_engine_state_t *st,
                          dk_char_record_t *rec); /* 1f9d:06f1 */
void dk_eng_FUN_1f9d_1201(dk_engine_state_t *st); /* 1f9d:1201 */
int dk_eng_FUN_1f9d_0420(dk_engine_state_t *st,
                        dk_char_record_t *rec); /* 1f9d:0420 */
int dk_eng_FUN_1f9d_192e(dk_engine_state_t *st, int flag); /* 1f9d:192e */
int dk_eng_spawn_monster(dk_engine_state_t *st, int a, int b, int c, int d,
                         int e, int f); /* 1f9d:1853 */
void dk_eng_remove_monster(dk_engine_state_t *st, int idx); /* 1f9d:103a */
void dk_eng_set_monster_effect(dk_engine_state_t *st, int idx,
                               int flag); /* 1f9d:1056 */
void dk_eng_set_faction(dk_engine_state_t *st, dk_char_record_t *rec,
                        int faction); /* 1f9d:25f2 */
void dk_eng_building_dispatch(dk_engine_state_t *st,
                              dk_char_record_t *rec); /* 1f9d:07c9 */

/* --- spells (170e / 1c82) --- */
void dk_eng_FUN_170e_0006(dk_engine_state_t *st, int idx); /* 170e:0006 */
void dk_eng_FUN_1c82_0d14(dk_engine_state_t *st, dk_char_record_t *attacker,
                          dk_char_record_t *target,
                          dk_spell_effect_t *effect_slot); /* 1c82:0d14 */
void dk_eng_FUN_1c82_0985(dk_engine_state_t *st, dk_char_record_t *a,
                          dk_char_record_t *b); /* 1c82:0985 */

/* --- main (13ad / 1055) --- */
void dk_eng_FUN_13ad_00d1(dk_engine_state_t *st, int flag); /* 13ad:00d1 message_table_bases */
void dk_eng_FUN_13ad_0118(dk_engine_state_t *st, int x0, int y0, int x1,
                          int y1); /* 13ad:0118: box + borders */
void dk_eng_FUN_13ad_048d(dk_engine_state_t *st, int mode); /* 13ad:048d */
void dk_eng_FUN_13ad_048e(dk_engine_state_t *st, int x, int y,
                          int idx); /* 13ad:048e: draw msg table entry
 * at (x, y); idx indexes the DGROUP table at 0x05A8 */
void dk_eng_FUN_13ad_1448(dk_engine_state_t *st, int zone); /* 13ad:1448 */
void dk_eng_FUN_13ad_16a4(dk_engine_state_t *st, int mode); /* 13ad:16a4 */
int dk_eng_FUN_13ad_0749(dk_engine_state_t *st); /* 13ad:0749 save
 * writer (main-owned); called by 13ad:0d1a */
int dk_eng_drk_file_open(dk_engine_state_t *st,
                         const char *game_dir); /* 13ad:0361: try
 * the save-file names in turn, return the handle or 0 (helpers
 * form; the game dir comes from dk_eng_screens_set_game_dir) */
void dk_eng_FUN_2bf3_022e(long handle); /* 2bf3:022e file close */
long dk_eng_FUN_2bf3_002f(dk_engine_state_t *st, const char *filename,
                          long mode); /* 2bf3:002f file open (see NOTES.md) */
void dk_eng_FUN_2951_01f6(dk_engine_state_t *st, int a, int b, int chunk,
                          dk_farptr_t dst); /* 2951:01f6 chunk load */

/* --- sound (28f9 / 2e4f; names as established by sound_game.h) --- */
void dk_sound_play_song(dk_engine_state_t *st, int song_id);
uint16_t dk_sound_event(dk_engine_state_t *st, int16_t event_id);
void dk_sound_draw_option_line(int row, const char *text);
void dk_sound_volume_screen(dk_engine_state_t *st);
void dk_sound_options_screen(dk_engine_state_t *st);

/* --- renderer / dosbios (mapped, not ported) --- */
void dk_text_draw(int x, int y, const char *text); /* 2e33:001a */
int dk_eng_FUN_2e33_0137(const char *text); /* 2e33:0137 text width */
void dk_eng_FUN_2e33_001a(int x, int y, uint8_t *dst,
                          const char *text); /* 2e33:001a text draw
 * (x, y, dst host pointer, text) */
void dk_eng_FUN_2f04_000c(char *dst, const char *src); /* 2f04:000c strcpy */
void dk_eng_FUN_2efc_000c(char *dst, const char *src); /* 2efc:000c strcat */
void dk_eng_FUN_2a9f_0047(dk_engine_state_t *st, int value); /* 2a9f:0047:
 * DOS int 0x21 call -- see NOTES.md */
void dk_eng_FUN_2f44_0037(dk_engine_state_t *st,
                          const char *text); /* 2f44:0037 display text */
int dk_eng_FUN_2fcc_0013(void); /* 2fcc:0013: the LCG rand (alias
 * for dk_lcg_rand); the old (st) -> void decl was wrong. */
void dk_eng_FUN_2e33_00df(dk_engine_state_t *st, dk_farptr_t table,
                          int mode); /* 2e33:00df font install */
void dk_wait_retrace(void); /* 2b66:00bd */
void dk_input_pump(dk_engine_state_t *st); /* keyboard ISR pump */
void dk_set_overlay_mode(int mode); /* 2ac6:0257 */
void dk_copy_visible_page(void); /* 2cec:0008 visible page -> fb */
void dk_eng_FUN_2b66_00e6(void); /* 2b66:00e6 present/copy */
void dk_eng_FUN_2b66_015f(const uint8_t *buf, int start,
                          int count); /* 2b66:015f palette install */
int dk_eng_FUN_2998_038a(int a, int b, int step, int div);
                          /* 2998:038a packed-colour interp */
void dk_eng_FUN_2998_0234(dk_engine_state_t *st, int a, int b,
                          int step, int div);
                          /* 2998:0234 sky-buffer entry write */
int dk_eng_FUN_2998_0216(int a, int b, int c, int d); /* 2998:0216 interp */
void dk_eng_FUN_2ca0_016a(int a, int b); /* 2ca0:016a blit setup */
void dk_eng_FUN_2ca0_017d(int a, int b); /* 2ca0:017d blit setup */
void dk_eng_FUN_2ca0_0190(int mode, int x, int y, dk_farptr_t dst,
                          dk_farptr_t src); /* 2ca0:0190 blitter */
void dk_eng_FUN_2cec_0020(const uint8_t *src, int src_row,
                          uint8_t *dst, int dst_row,
                          int row_count); /* 2cec:0020 strided copy */
void dk_eng_FUN_2cec_0008(uint8_t *dst,
                          const uint8_t *src); /* 2cec:0008 frame copy */
void dk_eng_FUN_2cf1_0002(const uint8_t *src, int src_x, int src_y,
                          uint8_t *dst, int dst_x, int dst_y,
                          int width,
                          int height); /* 2cf1:0002 rect copy */
void dk_eng_FUN_2d24_000a(int x0, int y0, int x1, int y1,
                          int color); /* 2d24:000a rect */
void dk_eng_FUN_2d2d_000d(int x, int y); /* 2d2d:000d pixel */
void dk_eng_FUN_2d2d_0098(int x, int y); /* 2d2d:0098 pixel */
int dk_eng_FUN_2d39_000e(int x, int y); /* 2d39:000e pixel read */
void dk_eng_FUN_2cf6_0004(int x1, int y1, int x2, int y2,
                          int color); /* 2cf6:0004 line */
void dk_eng_FUN_2cf6_0238(int x1, int y, int x2,
                          int color); /* 2cf6:0238 line (4 args) */
void dk_eng_FUN_2d99_02b8(dk_engine_state_t *st, int idx, int x, int y,
                          dk_farptr_t blob); /* 2d99:02b8 display-list draw */
void dk_eng_FUN_2d8c_0085(dk_engine_state_t *st, int sprite,
                          dk_farptr_t table, int *w_out,
                          uint16_t *h_out); /* 2d8c:0085 table lookup
 * (helpers form) */
int dk_eng_FUN_2b27_01ef(void); /* 2b27:01ef key/button poll */

#ifdef __cplusplus
}
#endif

#endif /* DRAKKHEN_ENGINE_SCREENS_H */
