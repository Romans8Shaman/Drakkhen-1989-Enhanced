/* main.h -- the engine main module (segments 1055, 13ad, 2e52, 22db).
 *
 * Port of the 41 `main` functions of logs/engine_subsystems.csv, plus
 * the frame loop, dk_input_pump, the engine entry point, the save
 * load/write helpers the headless run uses, and the launcher flow.
 *
 * Conventions (see port/src/engine/README.md):
 *   - DGROUP only through dk_engine_state_t (engine_state.h).  Named
 *     fields where they exist; otherwise the dg_u8/dg_u16 accessors
 *     in main.c, with the DS offset in the comment.
 *   - Every ported function carries its original segment:offset and
 *     keeps the Ghidra FUN_<seg>_<off> name in its comment.
 *   - Exit paths never call exit(): FUN_13ad_16a4 / FUN_2e52_000c set
 *     the quit flag (dk_engine_quit_requested); the executable
 *     performs drak_platform_shutdown() and returns from main.
 *   - The engine never seeds its RNG (see RNG_SEEDING.md): no srand,
 *     no libc rand; dk_lcg_rand()/dk_lfsr_rand() only.
 *
 * Stopgap implementations (NOT main-owned, implemented here because
 * no subsystem defines them and the frame loop needs them; move them
 * to their owner at Wave 3 -- see NOTES.md):
 *   - FUN_1564_02be (combat-owned): the party facing/stance update.
 * FUN_2435_0bd2 (scripts-owned event/hazard tick) is only a
 * forwarder here since Stage 2k: the canonical implementation is
 * scripts' dk_eng_event_tick (the duplicate stopgap body was
 * removed after a disassembly check).
 *
 * The 2f99:004b sprite-chain link is NOT implemented here: it is
 * renderer-owned (all four call sites are renderer sprite-draw
 * code -- see NOTES.md) and stays in main_stubs until the renderer
 * re-recovers its true multi-argument form.
 */

#ifndef DRAKKHEN_ENGINE_MAIN_H
#define DRAKKHEN_ENGINE_MAIN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "engine_state.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ */
/* Runtime configuration (installed by the executable at startup).     */
/* ------------------------------------------------------------------ */

/* The game directory (the user's own original game files).  Used by
 * the loaders and sound-bank loads that take no game_dir of their
 * own.  Must be set before dk_eng_FUN_13ad_182f runs. */
void dk_engine_set_game_dir(const char *dir);

/* Force the PC-speaker driver ('MB') instead of AdLib ('MA').
 * Default off: FUN_13ad_17ea reports the AdLib driver present. */
void dk_engine_set_force_speaker(int force);

/* Cap on frames for dk_engine_run_frames() / the 1055:0ff8 loop
 * (0 = run until the quit flag).  The headless run sets this.
 * A counted frame is one completed dk_engine_frame(), one
 * completed 1055:0ff8 top-loop iteration (counted only while a
 * cap is set, so uncapped interactive play is unchanged), or
 * one 13ad:1448 zone-entry iteration.  Nested sub-loops inside
 * a frame (1055:0d1e interior, modal screens) are not counted
 * separately; the headless auto-input below is what leaves
 * their waits.  The count never exceeds the cap.
 * Declarations live in drakkhen/engine_run.h (the state itself
 * is in drakkhen_core, so subsystem files can use it too);
 * main.h re-exports them for its existing callers. */
#include "drakkhen/engine_run.h"

/* Headless auto-input + input-wait watchdog (Stage 2i).
 * Enabled only by the executable for `--headless --frames N`
 * deterministic runs; interactive play never enables it.
 *
 * While enabled, dk_input_pump() counts pumps since the last
 * completed counted frame.  After 8 such pumps it injects a
 * scripted Return tap (down, up next pump -- the faithful
 * player input for the waits the original blocks in: the
 * 1055:0d1e interior loop, the 182f intro skip, 1a4a:0214
 * dialogue waits, the death screen), repeating every 8 pumps
 * while no frame completes.  At 72 pumps without a frame it
 * also injects one F2 tap: the save/load drive-selection
 * dialogue (13ad:06a7 -> 04f8, reached on the full 182f path
 * before the first frame, and again after a death) only
 * accepts F1/F2/ESC, and F2 is the hard-disk choice a player
 * with an installed copy makes.  A normal frame pumps once
 * at its top, so open-world frames see no synthetic input.
 *
 * If more than 1024 pumps pass without a completed frame, the
 * run is stuck in a wait Return cannot satisfy (an F-key /
 * Y-N / button menu, the K debug trap): `abort_fn(abort_ctx)`
 * is called and must not return (the executable longjmps out,
 * reports the incomplete run and exits 3 without writing
 * --save-out).  If it does return, the watchdog disables
 * itself and requests quit.
 *
 * Enabling also arms the scripts corrupt-REG guard with the same
 * abort (Stage 2l, scripts.h): a script that loops or recurses
 * forever never pumps, so only its record/depth budget can stop
 * it.  Disabling disarms both and resets their counters. */
typedef void (*dk_engine_headless_abort_fn)(void *ctx);
void dk_engine_set_headless_auto_input(
    int enabled, dk_engine_headless_abort_fn abort_fn,
    void *abort_ctx);
/* How many auto-input taps have been injected since enabling. */
int dk_engine_headless_auto_input_count(void);

/* Test-only allocation fault injection (Stage 2m): the next
 * `count` allocations of this module's own heap buffers (the
 * 13ad:1205 0x83D6 scratch buffer, the 13ad:14d9 portrait
 * buffers) fail as if malloc returned NULL.  Production code
 * never calls this; it makes the zone-loader OOM paths
 * deterministically testable.  A count <= 0 disarms it. */
void dk_engine_fail_next_alloc_for_test(int count);

/* Quit flag: set by FUN_13ad_16a4 (quit handler) and by
 * dk_input_pump on a QUIT event.  The loops test it; the executable
 * shuts the platform down and returns from main when it is set.
 * dk_engine_request_quit / quit_requested are declared in
 * drakkhen/engine_run.h (included above).  dk_engine_clear_quit
 * is defined in main.c: it resets the run state and additionally
 * the headless watchdog's pump counters. */
void dk_engine_clear_quit(void);

/* ------------------------------------------------------------------ */
/* Frame order.  dk_engine_frame() is the port's per-frame step: pump
 * input once, run the dispatcher, present.  The order log records
 * the tick names in call order for the frame-order test (see
 * NOTES.md); it is a white-box proof that the dispatcher calls its
 * ticks in the original's order. */
/* ------------------------------------------------------------------ */

void dk_engine_frame(dk_engine_state_t *st);
int dk_engine_frame_order(const char ***names_out);
void dk_engine_reset_frame_order(void);

/* ------------------------------------------------------------------ */
/* dk_input_pump (assigned to main by the sound workstream).           */
/* Pump drak_poll_event() once per frame: translate drak_key codes to
 * the original's Set-1 scancodes (the AZERTY table from the creator
 * port applies -- see main.c), keep the emulated pointer in the
 * state struct (pointer_state.ptr_x/ptr_y; arrow keys move it, a
 * mouse move sets it, a click sets the button words).  Keyboard ISR
 * state (last_scancode etc.) is fed from events, not an ISR. */
/* ------------------------------------------------------------------ */

void dk_input_pump(dk_engine_state_t *st);

/* Passive pump (Stage 2q): deliver pending events and refresh
 * level state like dk_input_pump, but without advancing the
 * scripted pump counter or the headless auto-input schedule.
 * For loops that only poll input state the original's ISR
 * updated asynchronously (intro scroll, palette fades), where
 * a regular pump would shift deterministic headless timing. */
void dk_input_pump_passive(dk_engine_state_t *st);

/* Translate one platform key to the original's Set-1 scancode
 * (0 = no scancode for this key).  Exposed for the input test. */
uint8_t dk_engine_key_to_scancode(int key);

/* ------------------------------------------------------------------ */
/* State setup / save files.                                           */
/* ------------------------------------------------------------------ */

/* Load the DGROUP initial image (0x4960 bytes at image offset
 * 0x1FD40 of the decoded engine -- the file offset adds the MZ
 * header size, 0x2A00) into `st` and zero the BSS tail
 * (0x4960..0x754F), exactly as the DOS loader + entry code do.
 * Returns 0 on success, -1 if the file cannot be read or is too
 * short.  `path` is the decoded engine image
 * (unpacked/DRAKM.01.bin). */
int dk_engine_load_dgroup(dk_engine_state_t *st, const char *path);

/* As above, but from a memory buffer (the launcher's BPE-decoded
 * engine chunk) instead of a file. */
int dk_engine_load_dgroup_mem(dk_engine_state_t *st, const uint8_t *img,
                              size_t len);

/* Load a PERSO.SAV file into the live state (party records, save
 * globals, member counters, quest counters, current character,
 * zone_sub).  This is the headless-run loader: it mirrors the
 * marshal layout of FUN_13ad_0749 / save_loader (13ad:09c7) without
 * the UI.  Returns 0 on success, -1 on failure. */
int dk_engine_load_save_file(dk_engine_state_t *st, const char *path);

/* Write the live state out as a PERSO.SAV file (same marshal
 * layout, dk_save_encode checksum).  Returns 0 on success. */
int dk_engine_write_save_file(dk_engine_state_t *st, const char *path);

/* The non-interactive 182f/14d9 prefix for the headless resume
 * path: installs the VGA filename table, the sound detect, the
 * text font, 0ee5/082c, the current-character select, the monster
 * pool reset and the portrait buffers.  Call after
 * dk_engine_load_save_file, before 0f1e / 1205.  See main.c. */
void dk_engine_resume_init(dk_engine_state_t *st);

/* Load OBJET/ACTIV script state for the resume path.  Call after
 * 1205 (see main.c, Stage 2q).  Returns 0 on success, -1 on
 * failure. */
int dk_engine_resume_load_script_state(dk_engine_state_t *st);

/* ------------------------------------------------------------------ */
/* The 41 main functions (logs/engine_subsystems.csv).                 */
/* ------------------------------------------------------------------ */

/* 1055:0007 -- palette-cycle step (arc-table interpolation). */
void dk_eng_FUN_1055_0007(dk_engine_state_t *st);
/* 1055:00fe -- install the palette from the sprintf buffer. */
void dk_eng_FUN_1055_00fe(dk_engine_state_t *st, int fade);
/* 1055:015c -- clock tick: palette step, zone time, view-mode
 * transitions. */
void dk_eng_FUN_1055_015c(dk_engine_state_t *st);
/* 1055:031a -- draw the sun/moon sprite when the view mode is set. */
void dk_eng_FUN_1055_031a(dk_engine_state_t *st);
/* 1055:0395 -- per-frame ambient driver (clock, music check,
 * copy-protect gate, screen updates).  Returns the last sub-call
 * result (0 when no branch produced one). */
uint16_t dk_eng_FUN_1055_0395(dk_engine_state_t *st);
/* 1055:040b -- decode one scene item into `out` (15 items); returns
 * the end pointer.  `data` is the loaded scene blob; both lengths
 * are the real allocation lengths (Stage 49: no fake 64 KiB). */
uint8_t *dk_eng_FUN_1055_040b(dk_engine_state_t *st, int zone,
                              const uint8_t *data, size_t data_len,
                              uint8_t *out, size_t out_len);
/* 1055:04dd -- reload the zone's shape data for `zone_var`. */
void dk_eng_FUN_1055_04dd(dk_engine_state_t *st, uint8_t zone_var);
/* 1055:05ad -- recompute the zone from the party position. */
void dk_eng_FUN_1055_05ad(dk_engine_state_t *st);
/* 1055:0633 -- rebuild the four view-direction shape entries. */
void dk_eng_FUN_1055_0633(dk_engine_state_t *st);
/* 1055:0875 -- walk the party to (x, y, heading) over frames. */
void dk_eng_FUN_1055_0875(dk_engine_state_t *st, int x, int y,
                          int heading, int animate);
/* 1055:0979 -- allocate the view-pipeline heap buffers. */
void dk_eng_FUN_1055_0979(dk_engine_state_t *st);
/* 1055:0a0b -- free the view-pipeline heap buffers. */
void dk_eng_FUN_1055_0a0b(dk_engine_state_t *st);
/* 1055:0a5b -- load the shape table (pers_vga) and install the
 * shape pointers. */
void dk_eng_FUN_1055_0a5b(dk_engine_state_t *st);
/* 1055:0bc5 -- redraw the 3D view onto the visible page. */
void dk_eng_FUN_1055_0bc5(dk_engine_state_t *st);
/* 1055:0c4b -- place the four scene markers. */
void dk_eng_FUN_1055_0c4b(dk_engine_state_t *st);
/* 1055:0ca7 -- view-mode change check (redraw on transition). */
void dk_eng_FUN_1055_0ca7(dk_engine_state_t *st);
/* 1055:0d1e -- the building/interior loop (param is the entry
 * scancode, -1 = none). */
void dk_eng_FUN_1055_0d1e(dk_engine_state_t *st, int param);
/* 1055:0eb9 -- key dispatcher for the top-level loop (P pause,
 * Return = interior, ESC = quit dialogue). */
void dk_eng_FUN_1055_0eb9(dk_engine_state_t *st);
/* 1055:0ee5 -- fill the 0x496C table (see NOTES.md: the original's
 * 32-bit divide makes every entry 0). */
void dk_eng_FUN_1055_0ee5(dk_engine_state_t *st);
/* 1055:0f1e -- (re)initialise the world after a load. */
void dk_eng_FUN_1055_0f1e(dk_engine_state_t *st);
/* 1055:0f53 -- load a palette file and install it. */
void dk_eng_FUN_1055_0f53(dk_engine_state_t *st,
                          const char *filename);
/* 1055:0ff8 -- the top-level game loop (runs until quit). */
void dk_eng_FUN_1055_0ff8(dk_engine_state_t *st);
/* 1055:10da -- credits-crawl text step. */
void dk_eng_FUN_1055_10da(dk_engine_state_t *st);
/* 1055:1190 -- free the portrait/shape buffers. */
void dk_eng_FUN_1055_1190(dk_engine_state_t *st);
/* 1055:1202 -- the death screen. */
void dk_eng_FUN_1055_1202(dk_engine_state_t *st);
/* 1055:12b9 -- the credits sequence. */
void dk_eng_FUN_1055_12b9(dk_engine_state_t *st);

/* 13ad:048d -- 1-byte retf no-op stub (called with arg 1 or 2). */
void dk_eng_FUN_13ad_048d(dk_engine_state_t *st, int mode);
/* 13ad:0749 -- "save adventure" flow (dialogue + marshal + write).
 * Returns 1 on success, 0 if the dialogue was declined. */
int dk_eng_FUN_13ad_0749(dk_engine_state_t *st);
/* 13ad:10f5 -- the per-frame draw step (view + world tick). */
void dk_eng_FUN_13ad_10f5(dk_engine_state_t *st);
/* 13ad:1137 -- F9 mute toggle (sound_game: dk_sound_toggle_mute).
 * Kept as a thin wrapper so the 1180 call site reads as written. */
void dk_eng_FUN_13ad_1137(void);
/* 13ad:1180 -- the main frame dispatcher (the frame order lives
 * here -- see NOTES.md). */
void dk_eng_FUN_13ad_1180(dk_engine_state_t *st);
/* 13ad:1205 -- load a zone's data (scripts, shapes, NPC table). */
void dk_eng_FUN_13ad_1205(dk_engine_state_t *st, int zone);
/* 13ad:13d8 -- unload a zone's data. */
void dk_eng_FUN_13ad_13d8(dk_engine_state_t *st);
/* 13ad:1448 -- zone entry: load the zone, run frames until the
 * zone-exit flags are set, unload. */
void dk_eng_FUN_13ad_1448(dk_engine_state_t *st, int zone);
/* 13ad:14d9 -- post-load initialisation, then the top-level loop. */
void dk_eng_FUN_13ad_14d9(dk_engine_state_t *st);
/* 13ad:16a4 -- the quit handler (mode 0..4 selects the exit
 * message).  Sets the quit flag; the executable shuts down. */
void dk_eng_FUN_13ad_16a4(dk_engine_state_t *st, int mode);
/* 13ad:17ea -- sound-driver detection: 1 = AdLib present, 0 = use
 * the speaker.  The port always has the emulated OPL2, so this
 * returns 1 unless the speaker was forced. */
uint16_t dk_eng_FUN_13ad_17ea(dk_engine_state_t *st);
/* 13ad:182f -- engine main: platform init already done by the
 * executable; detects sound, loads the font and music bank, shows
 * the intro, then runs 14d9 (the game) and 16a4 (quit). */
void dk_eng_FUN_13ad_182f(dk_engine_state_t *st);

/* 22db:14e7 -- 1-byte retf no-op stub (quit-handler cleanup). */
void dk_eng_FUN_22db_14e7(dk_engine_state_t *st);
/* 22db:14e8 -- 1-byte retf no-op stub (interior-loop cleanup). */
void dk_eng_FUN_22db_14e8(dk_engine_state_t *st);

/* 2e52:000c -- sound-queue drain + exit cleanup.  In the port the
 * queue lives in the platform layer, so this is a no-op; the
 * executable performs the real shutdown. */
void dk_eng_FUN_2e52_000c(dk_engine_state_t *st, int code);
/* 2e52:003f -- enqueue a sound handler (farptr off/seg).  Returns
 * 0 when queued, 1 when the queue (32 entries) is full. */
bool dk_eng_FUN_2e52_003f(dk_engine_state_t *st, uint16_t off,
                          uint16_t seg);

/* ------------------------------------------------------------------ */
/* Stopgap implementations (combat-owned; see the header comment
 * and NOTES.md).  Declared here so the frame loop can call them;
 * they move to their owner at Wave 3. */
/* ------------------------------------------------------------------ */

/* 2435:0bd2 -- forwarder to scripts' dk_eng_event_tick (Stage 2k
 * dedup; world.c calls this FUN name). */
void dk_eng_FUN_2435_0bd2(dk_engine_state_t *st);
/* 1564:02be -- party facing/combat-stance update (combat). */
void dk_eng_FUN_1564_02be(dk_engine_state_t *st);

/* ------------------------------------------------------------------ */
/* Engine run helpers (used by the `drakkhen` executable).             */
/* ------------------------------------------------------------------ */

/* Run exactly `n` frames (one dk_engine_frame() each) or until
 * the quit flag or a set frame cap, whichever comes first.
 * Returns the cumulative counted-frame total
 * (dk_engine_frame_count()). */
int dk_engine_run_frames(dk_engine_state_t *st, int n);

/* ------------------------------------------------------------------ */
/* Launcher (DRAKKHEN.COM flow -- see engine_main.c and NOTES.md).
 * The menu, CONFIG.TAT read, BPE-decompress of the driver + engine,
 * then the jump into the engine (or the creator on F1).  Returns the
 * process exit code (0 engine ran and quit cleanly, 1 abort, 2 usage
 * error, 3 runtime failure). */
/* ------------------------------------------------------------------ */

/* The launcher itself is engine_main.c's main() plus its static
 * read_config / verify_chunk / launcher_menu helpers; the
 * joystick calibration lives in launcher_calibration.h/.c
 * (Stage 2t extraction, so tests can drive it).  (Stage 2j
 * coverage audit removed the
 * dk_launcher_read_config / dk_launcher_load_engine /
 * dk_launcher_run declarations that stood here: declaration-only,
 * no definition and no caller anywhere in the tree.) */

#ifdef __cplusplus
}
#endif

#endif /* DRAKKHEN_ENGINE_MAIN_H */
