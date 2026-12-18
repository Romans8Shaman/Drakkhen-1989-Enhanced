/* creator.h -- the Drakkhen character creator port (public API).
 *
 * The creator is the separate program in DRAKM.CC1 chunk 0 (the
 * 36,938-byte MZ at unpacked/DRAKM.00.bin) that builds the starting
 * party and writes PERSO.SAV.  This is Stage 2b part 1's first
 * end-to-end milestone: a clean portable-C rewrite, flattened from
 * the 16-bit segmented model, verified to produce byte-identical
 * output to the original creator for the same inputs.
 *
 * Two ways to run it:
 *   - Interactive: dk_creator_run_interactive() opens the creation
 *     UI (SDL2 window via the platform layer) and lets the user
 *     create a party exactly as in the original.
 *   - Scripted: dk_creator_run_scripted() drives the same creation
 *     logic from a script (class/sex/name/rolls per character) with
 *     no window.  This is the verification hook: the script records
 *     the RNG "spin" counts the original's UI loops consumed, so a
 *     recorded run reproduces its save byte-for-byte.
 *
 * The pure logic (no files, no window) is dk_creator_build_party(),
 * which the tests use directly.
 *
 * Original function addresses are kept in comments throughout the
 * implementation (e.g. "103c:0fe5"), and Ghidra's FUN_ names are
 * kept as a comment where a function got a better name.
 */

#ifndef DRAKKHEN_CREATOR_H
#define DRAKKHEN_CREATOR_H

#include <stdbool.h>
#include <stdint.h>

#include "drakkhen/records.h"
#include "drakkhen/save.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- scripted creation ---- */

/* One character in a creation script.  This is everything the
 * original creator learns about a character from the user, plus the
 * RNG consumption the UI loops performed while the user was deciding.
 *
 * spins: the number of rand() calls the original consumed before this
 * character's stat rolls -- the 055d main-loop iterations (one per
 * iteration) plus the 034e text-box redraws during name entry (one
 * per redraw), plus any discarded re-roll sequences.  The LCG is
 * never reseeded, so the rolls are a pure function of the total
 * consumption before them; recording the spins reproduces them.
 *
 * assign: the stat assignment the user made in the 0dd7 screen: for
 * stat slot 0..4 (Strength..Education), the index into the five
 * assignable rolled values (rolled[0..4]).  rolled[5] always goes
 * to slot 5 (Luck) directly -- the original sets it in 0d44 before
 * the user assigns anything.  Each of 0..4 must appear exactly once.
 *
 * name: up to 10 characters (the original's 12f7 input limit is 11
 * including the NUL); the record holds 7 bytes + the NUL at +0x07,
 * so names longer than 7 characters spill into the record's
 * unknown bytes exactly as in the original (ROMUALD does this).
 * Only the characters 12f7 accepts (A-Z, 0-9, '-', '.', space),
 * non-empty, and distinct within the party, as 055d enforces;
 * likewise each (female, class_mask) pair may occur only once.
 */
typedef struct {
    uint8_t class_mask;  /* 1 fighter, 2 scout, 4 mage, 8 priest */
    bool female;         /* set -> efflags bit 2 (Amazon/Sorceress/
                            Priestess display names, +4 portrait) */
    char name[11];       /* NUL-terminated, max 10 chars */
    uint32_t spins;      /* rand() calls consumed before this char */
    uint8_t assign[5];   /* rolled-value index per stat slot 0..4 */
} dk_creator_script_char_t;

typedef struct {
    dk_creator_script_char_t chars[DK_PARTY_SIZE];
} dk_creator_script_t;

/* Build a party from a script: record init (12bc:000b), then per
 * character the spin consumption, the stat rolls (0d44), the user's
 * stat assignment (0dd7), the HP/gold rolls (0fe5) and the gear
 * grant (1690), then the post-creation fixups (1794 tail: jades
 * >>= 7, level = 1).  Pure logic -- no files, no window, no RNG
 * state left behind except the LCG's own advance.  Returns 0 on
 * success, -1 on a bad script (bad class mask, bad assignment, or
 * a party the interactive UI cannot produce: duplicate
 * sex+class, empty/duplicate name, untypeable name character). */
int dk_creator_build_party(const dk_creator_script_t *script,
                           dk_char_record_t party[DK_PARTY_SIZE]);

/* Encode a party into a PERSO.SAV image (1994 bytes) exactly as the
 * original's writer (103c:1a8c) does: header [0x00, 0x10, 0x0000],
 * party records, the globals template, zero member counters, the
 * quest-counter template, XOR obfuscation and the checksum.
 * `mouse_button_held` reproduces the original's quirk: if the mouse
 * button state was 1 at save time, header byte 1 is 0 instead of
 * 0x10.  Returns 0 on success, -1 on a NULL argument. */
int dk_creator_encode_save(const dk_char_record_t party[DK_PARTY_SIZE],
                           bool mouse_button_held,
                           uint8_t out[DK_PERSO_SIZE]);

/* Write a PERSO.SAV file for a party (encode + drak_write_file).
 * Returns 0 on success, -1 on failure. */
int dk_creator_write_save(const dk_char_record_t party[DK_PARTY_SIZE],
                          const char *path);

/* Copy the OBJET.SAV / ACTIV.SAV templates (objet.1sr, activ.1sr)
 * from the game directory to the output directory, as the original
 * does in 1283:0154.  Returns 0 on success, -1 if a template cannot
 * be read or written. */
int dk_creator_write_side_saves(const char *game_dir, const char *out_dir);

/* ---- pure logic (the testable pieces, one per original function) ---- */

/* 12bc:000b -- zero the 4 records and set the per-record defaults
 * (sprite positions, effect flags 0x68000012, held slots 0x7F, and
 * the small unknown-byte constants). */
void dk_creator_records_init(dk_char_record_t party[DK_PARTY_SIZE]);

/* 103c:0d44 -- roll the six stats (4d6 drop lowest, re-roll while
 * < 5) into rolled[6]; sets rec->stats[5] = rolled[5] directly. */
void dk_creator_roll_stats(dk_char_record_t *rec, uint8_t rolled[6]);

/* 103c:0fe5 -- roll starting HP and gold for a character (recovered
 * function CREATOR 13, HIGH confidence). */
void dk_creator_roll_hp_gold(dk_char_record_t *rec);

/* 103c:1690 -- grant starting gear by class (recovered CREATOR 14). */
void dk_creator_grant_gear(dk_char_record_t *rec);

/* The four gear grants (12bc:01f9/027c/02e4/034c). */
void dk_creator_gear_fighter(dk_char_record_t *rec);
void dk_creator_gear_scout(dk_char_record_t *rec);
void dk_creator_gear_priest(dk_char_record_t *rec);
void dk_creator_gear_mage(dk_char_record_t *rec);

/* 1794 tail -- for each character: jades >>= 7, level = 1. */
void dk_creator_finish_party(dk_char_record_t party[DK_PARTY_SIZE]);

/* ---- running the creator ---- */

/* Interactive creation: load the game files from `game_dir`, run the
 * creation UI, write PERSO.SAV (+ OBJET/ACTIV.SAV) to `out_dir`.
 * Returns 0 on success, nonzero on failure or user abort. */
int dk_creator_run_interactive(const char *game_dir, const char *out_dir);

/* Scripted creation: same as interactive, but driven by `script`
 * with no window (the platform stub is enough).  Returns 0 on
 * success, nonzero on failure. */
int dk_creator_run_scripted(const char *game_dir, const char *out_dir,
                            const dk_creator_script_t *script);

#ifdef __cplusplus
}
#endif

#endif /* DRAKKHEN_CREATOR_H */
