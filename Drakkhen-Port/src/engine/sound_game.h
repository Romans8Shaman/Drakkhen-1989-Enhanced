/* sound_game.h -- game-side sound functions (segments 28f9 + 2e4f
 * + 13ad:1137 + 1f9d:0d9a).
 *
 * Port of the engine's music control / options screens (segment 28f9,
 * 13 functions), the sound-event entry point (segment 2e4f, 2
 * functions), the F9 mute toggle (13ad:1137) and the record sound
 * trigger (1f9d:0d9a) -- 17 functions in all, per the groundwork
 * subsystem map (logs/engine_subsystems.csv).  All audio goes
 * through the platform sound API (drakkhen/platform.h) instead of
 * INT F0; the original segment:offset of each function is kept in
 * its comment.  The full driver contract is documented in
 * port/src/sound/IFGM_CONTRACT.md.
 *
 * Engine-state fields used (see engine_state.h; several are still
 * under the groundwork agent's placeholder names -- the meanings
 * below are established by the sound work and flagged to the
 * coordinator for renaming):
 *   unk_1b09 (u8, DS:1B09)  sound mute flag: 1 = muted
 *   unk_1b0a (u16, DS:1B0A) music mute flag: 1 = muted (BYTE-accessed
 *                            in the original; only the low byte is
 *                            ever read or written)
 *   sound_mode (u16, DS:1B0C) driver: 'MA' (0x4D41) AdLib / 'MB' (0x4D42)
 *                            PC speaker
 *   unk_1b0e (u16, DS:1B0E) music volume 0..0x7F (init 0x7F)
 *   unk_1b10 (u16, DS:1B10) SFX volume 0..0x7F (init 0x7F)
 *   unk_34f0[1] low byte (DS:0x34F2) first-load flag (init 1; the
 *                            first bank load skips the "stop current
 *                            music" step)
 *   unk_34f0[5..34] (DS:0x34FA) speaker SFX table: song id -> speaker
 *                            pattern id (30 u16 entries)
 *   pointer_state.last_scancode (DS:0x3DCE) last key scancode
 *   unk_4666 (u16, DS:0x4666) sound_event id (init 0xFFFF)
 *   unk_007f[2] (DS:0x007F) sound_event priority word
 *   sound_priority_table[89] (DS:0x4668) event priorities
 *   save_globals.zone (DS:0x02E0) current zone 0..3
 *
 * File loading: the load functions take the game directory and
 * resolve filenames through dk_filenames[] (text.h, the VGA table);
 * the live_4 (other-language) table selection is the engine config's
 * job.  Decoded chunks are handed to the platform (which copies
 * them) and freed; the original's long-lived DOS buffers
 * (DS:0x7056 music, DS:0x6782 SFX data) have no port equivalent.
 *
 * Helpers provided by the engine (other Wave 2 subsystems) are
 * declared at the bottom of this header with their contracts.  The
 * engine agent owns their implementation; the sound agent owns the
 * call sites here.
 */

#ifndef DRAKKHEN_ENGINE_SOUND_GAME_H
#define DRAKKHEN_ENGINE_SOUND_GAME_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "drakkhen/platform.h"
#include "engine_state.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 28f9:0009 -- load a chunk of mons_vga.8c1 (monster graphics, not
 * sound -- it happens to live in segment 28f9).  Decodes chunk
 * `chunk` of file entry DK_FILE_MONS_VGA and copies up to `out_len`
 * bytes into `out_buf`.  Returns false if the file cannot be read
 * or the chunk cannot be decoded (out_buf untouched). */
bool dk_sound_load_mons_chunk(dk_engine_state_t *eng, const char *game_dir,
                              int chunk, uint8_t *out_buf, size_t out_len);

/* 28f9:002a -- load a music bank: stop the current music (unless
 * this is the first load), decode chunk `chunk` of file
 * `file_index`, hand it to the driver, and fade it in if music is
 * not muted (MA: restart+loop, fade interval 1, volume 0, fade
 * target = music volume; MB: restart+loop).  A failed decode leaves
 * the previous bank in place and the music stopped (the original
 * would hand stale buffer contents to the driver). */
void dk_sound_load_bank(dk_engine_state_t *eng, const char *game_dir,
                        int file_index, int chunk);

/* 28f9:0108 -- play the area music for `zone`: MA only, zone < 4,
 * loads MUSIC chunk zone+16. */
void dk_sound_play_area(dk_engine_state_t *eng, const char *game_dir,
                        unsigned int zone);

/* 28f9:0134 -- music restart check (called every 50 main-loop
 * ticks): if all music channels are stopped, restart the area
 * music.  The MB branch NEVER fires in the original (it pushes
 * three words for the two-argument speaker command, so the command
 * reads DX = 1 and the result stays 0) -- reproduced here. */
void dk_sound_music_check_restart(dk_engine_state_t *eng,
                                  const char *game_dir);

/* 28f9:0178 -- play song `song_id` (0-29).  Gated on sound-not-muted
 * and the id range.  MA: fade the music out, then play through the
 * SFX layer.  MB: trigger the speaker SFX from the song->pattern
 * table. */
void dk_sound_play_song(dk_engine_state_t *eng, int song_id);

/* 28f9:01f8 -- load bank `param`: MA chunk = param+8, MB chunk =
 * param (speaker banks are MUSIC chunks 0-7, AdLib banks 8-15). */
void dk_sound_load_bank_index(dk_engine_state_t *eng, const char *game_dir,
                              int param);

/* 28f9:022a -- stop the music. */
void dk_sound_stop_music(dk_engine_state_t *eng);

/* 28f9:0254 -- 1-byte `retf` stub (empty).  Kept so call sites keep
 * working; does nothing. */
void dk_sound_stub_0254(void);

/* 28f9:0255 -- 1-byte `retf` stub (empty).  Kept so call sites keep
 * working; does nothing. */
void dk_sound_stub_0255(void);

/* 28f9:0256 -- draw one option line: `text` at x = 0x57,
 * y = row*8 + 0x91.  (The original takes the text as a far pointer;
 * the port takes a C string.) */
void dk_sound_draw_option_line(int row, const char *text);

/* 28f9:0281 -- volume screen: F1/F2 music volume, F3/F4 SFX volume,
 * ESC exit.  SFX volume changes preview song 11.  No driver check
 * (as in the original -- the screen is only reachable on MA). */
void dk_sound_volume_screen(dk_engine_state_t *eng);

/* 28f9:03c8 -- sound options screen: F1 music toggle, F2 sound
 * toggle, F3 volume screen (MA only), ESC exit.  The labels show
 * the ACTION ("Music ON" is displayed when music is muted). */
void dk_sound_options_screen(dk_engine_state_t *eng);

/* 28f9:0585 -- empty stub, called with (event_id, 0) -- vestigial
 * no-op.  Kept so call sites keep working; does nothing. */
void dk_sound_stub_0585(int event_id, int unused);

/* 2e4f:0000 -- sound_event: writes the event id to DS:0x4666 and a
 * priority to DS:0x007F, returns 0xFFFF.  DORMANT in the shipped
 * engine: neither variable is read anywhere, and its only call
 * sites are DOS error paths passing the DOS error code.  Ported
 * faithfully as a state-setter; it never produces sound. */
uint16_t dk_sound_event(dk_engine_state_t *eng, int16_t event_id);

/* 2e4f:003b -- 1-byte `retf` stub (empty).  Kept so call sites keep
 * working; does nothing. */
void dk_sound_stub_2e4f_003b(void);

/* 13ad:1137 -- F9 mute toggle (called from the main loop when the
 * F9 key, scancode 0x43, is pressed; Ghidra renders the byte as
 * 'C').  Flips BOTH mute flags (1B0A music, 1B09 sound).  If music
 * is now muted, stops the music; else restarts it (MA: AH=0A
 * restart+loop; MB: speaker restart+loop), then waits for the F9
 * key to be released.  QUIRK: the restart path restores FULL
 * volume (0x7F), not the configured music volume -- the driver's
 * 0x80 restart resets channel volume, and this path performs no
 * fade/volume restore (unlike 002a's fade-in). */
void dk_sound_toggle_mute(dk_engine_state_t *eng);

/* 1f9d:0d9a -- sound trigger for a record: plays song 23, sets the
 * record's entry in the per-monster u16 table at DS:0x57FA to 0x32
 * (50), and sets record byte +0x22 to 1.  The record is a monster
 * record (segment 1f9d is the monster subsystem); its C type does
 * not exist yet in the port, so it is taken as an opaque byte
 * pointer -- the combat agent should retype the parameter when the
 * monster record is defined.  The DS:0x57FA table currently sits
 * inside the groundwork agent's reserved unk_54f2 array (flagged
 * for splitting out).  No call sites in the shipped engine (dead
 * code or called via a pointer); ported faithfully per the
 * subsystem map. */
void dk_sound_trigger_record(dk_engine_state_t *eng, uint8_t *record);

/* ---- helpers provided by the engine (other Wave 2 subsystems) ----
 *
 * These are declared here so sound_game.c compiles standalone; the
 * engine agent implements them when porting their subsystems.  Each
 * names the original function it ports.  The sound agent owns the
 * call sites; the engine agent owns these definitions (and may
 * rename them, updating the call sites in sound_game.c).
 */

/* 2e33:001a -- draw `text` at (x, y) in the 320x200 framebuffer,
 * using the game's font.  Spaces are transparent: the option
 * screens compose one line from two draws at the same row (a label,
 * then a string whose leading spaces position its text). */
void dk_text_draw(int x, int y, const char *text);

/* 2b66:00bd -- wait for one vertical retrace (~16.7 ms at 60 Hz).
 * The original polls VGA port 0x3DA; the port equivalent is a
 * ~17 ms sleep (or a real vsync wait).  The volume screen calls it
 * 4 times per loop iteration as its key-repeat pacing. */
void dk_wait_retrace(void);

/* Input pump (the keyboard ISR's port equivalent): poll the
 * platform input events and update eng->pointer_state (notably
 * last_scancode).  The original's keyboard ISR updated
 * last_scancode asynchronously; the port must pump explicitly,
 * because the volume/options screens are blocking loops that never
 * return to the game loop.  Called once per screen-loop iteration. */
void dk_input_pump(dk_engine_state_t *eng);

/* Inventory save/restore: save the game state (including the
 * screen) on entering an overlay screen, restore it on leaving. */
void dk_inventory_enter_save(void);
void dk_inventory_exit_restore(void);

/* 2ac6:0257 -- overlay mode: called with 0x40 on entering the sound
 * options screen and 0 on leaving.  (Manages a screen-mode flag and
 * the visible-page setup; the engine agent owns the details.) */
void dk_set_overlay_mode(int mode);

/* 1a4a:028a -- draw the options screen's panel background
 * (rectangle (0x57,0x8F)-(0xE8,0xBC), colour 0xD1, via
 * 2d24:000a). */
void dk_draw_options_box(void);

/* 11dc:073f -- called with 2 and 0xDE while setting up the options
 * screen.  Wraps 2e33:00df, which installs the message-table pointer
 * (DS:0x59D8) and a mode byte; its exact visual effect is
 * undetermined -- the engine agent owns porting it. */
void dk_11dc_073f(int param);

/* 2cec:0008 -- copy the saved visible page (64KB) into the
 * framebuffer, restoring the background behind the options screen. */
void dk_copy_visible_page(void);

#ifdef __cplusplus
}
#endif

#endif /* DRAKKHEN_ENGINE_SOUND_GAME_H */

void dk_eng_FUN_2b66_00e6(void); /* present draw target */
