/* test_engine_playthrough.c -- Wave 3 scripted playthrough test. */
#define _POSIX_C_SOURCE 200809L /* setenv() in main() */

/* Usage:
 *   test_engine_playthrough [engine_bin] [perso_sav] [game_dir]
 *
 * Drives the ported engine through a meaningful gameplay sequence
 * with scripted input (the same choreography as the /tmp
 * probe_play2 scratch probe, which proved each step by hand):
 *   1. exit the 0d1e interior loop the save starts in (Return)
 *   2. walk forward 30 frames (arrow UP held)
 *   3. turn right 10 frames (arrow RIGHT held)
 *   4. select MALIKA and leave weapon mode (right-click her
 *      spell-bar row -- 11eb button 1 selects the character and
 *      toggles weapon mode off via 1027)
 *   5. step the spell bar (left-click the row's right half --
 *      113d steps to the next castable spell)
 *   6. cast the selected spell (right-click the play area -- 1ed1
 *      button 1 casts via 1537 -> 1b21)
 *   7. temple service (030a bit 0x400 + left-click a portrait --
 *      the temple charges 5 gold for a level-1 member)
 * and checks the state change each step produces.  The whole
 * sequence is then run a second time from a fresh state and the
 * two saves compared byte-for-byte (determinism), and the written
 * save re-loaded and compared to the file (round-trip).
 *
 * Two further checks live in their own fresh states so they do
 * not disturb the playthrough save:
 *   8. building detection -- 0633 sets 030a bit 0x1000 for the
 *      building next to the start tile, and bit 2 + 0320/0322 =
 *      the tile centre when the party stands on it.
 *   9. character-screen open -- the click dispatcher sets
 *      main_loop_flag on a portrait button-1 click, and a direct
 *      139f call (the screen's own function) draws the screen
 *      and returns main_loop_flag.  The full 15a0 loop is driven
 *      here and closes: the click is scheduled into 139f's
 *      pre-switch pump, 139f case 1 calls the 1296 click handler
 *      (screens follow-up -- the old case 1 re-ran
 *      11ec's tail and returned +4224 with the table installed),
 *      and 15a0 returns after exactly 5 pumps.  Test 3b repeats
 *      the open + close with the real resi table installed
 *      (11ec run first), and proves control returns to the world
 *      loop without forcing main_loop_flag = 0 (1296 sets 6d72
 *      = 0 on the exit path).
 *  10. music bank on resume -- the zone bank is NOT
 *      loaded by resume_init itself; it loads during 0f1e's
 *      view computation (0a5b -> 0633 -> 05ad -> 04dd ->
 *      play_area(zone)), and after the full resume path it is
 *      MUSIC.8C1 chunk 18 (zone 2): 5775 bytes, FNV-1a hash
 *      0x2abf01f06e51e662.
 *  11. speech-1 building entry -- the one speech-1
 *      building in the world, tile (5,10) (row 10 descriptor
 *      0x12: kind 2, speech 1, Earth type 255), is detected by
 *      0633, but the 1119 entry gate does NOT open for it: the
 *      gate needs a sprite with X in (114,146) and Y <
 *      unk_697e+5 = 89 (697e = 84), while 0c4b places the
 *      sprites at
 *      y = 155 sliding to a floor of 121 (mover divisor 2,
 *      target y = 120).  1119 returns 0 for 60 driven 0d1e
 *      iterations and 10ae(0xA2,0xE6,0x75) returns -1.  That
 *      is the original's arithmetic (decompile 0c4b/1119/10ae),
 *      not a port defect -- see NOTES.md section 10.
 *
 *  12. save-menu reachability -- the real grid
 *      dispatch (main_stubs dk_eng_dialogue_grid_dispatch,
 *      linked here, not a recording stub) opens the 13ad:0ef0
 *      in-game menu on cell 8 and does nothing on cells 0-7.
 *      The menu is exited via its Cancel row, so no save is
 *      written (the Save row itself is covered with a
 *      recording 0749 stub in test_engine_screens).
 *  13. F2 selection + menu Save byte0 -- 261b
 *      F1-F4 sets current_char_index, not main_loop_flag;
 *      the real Save row (Y confirm, F2 drive dialogue)
 *      writes PERSO byte0 = 0 into a /tmp copy dir.
 *  14. stick-only movement/turn/spell -- a
 *      calibrated scripted stick walks and turns with the
 *      same exact deltas as the arrow keys in steps 2-3, and
 *      its buttons select/step/cast MALIKA's spell as the
 *      mouse clicks in steps 4-6 do.  Keyboard exceptions:
 *      Return exits the 0d1e interior loop (Return-only in
 *      the original), and the pointer is positioned directly
 *      because the port has no engine pointer step from
 *      dir_bits (see Test 8).
 *
 * Choreography rules (learned the hard way in the probe): every
 * dk_engine_frame that might enter 0d1e must have its exit Return
 * ALREADY scheduled (delayed) before run_frames is called, because
 * 0d1e loops internally until the Return arrives; a click must be
 * held for at least 2 pumps for the dispatcher to see it.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#endif

#include "drakkhen/platform.h"
#include "drakkhen/rng.h"
#include "drakkhen/save.h"
#include "drakkhen/script_input.h"
#include "drakkhen/bpe.h"
#include "engine_state.h"
#include "main.h"
#include "spells/spells.h"
#include "screens/screens.h"
#include "renderer/renderer.h"

/* mkdir() takes a mode on POSIX; Windows has _mkdir (direct.h). */
static int make_dir(const char *path)
{
#if defined(_WIN32)
    return _mkdir(path);
#else
    return mkdir(path, 0777);
#endif
}

#define DRAKKHEN_DEFAULT_ENGINE_BIN "unpacked/DRAKM.01.bin"
#define DRAKKHEN_DEFAULT_PERSO "tests/data/PERSO.SAV"
#define DRAKKHEN_DEFAULT_GAME_DIR "Drakkhen/game"
#define DRAKKHEN_TEST_SAVE_A "drakkhen_test_playthrough_a.sav"
#define DRAKKHEN_TEST_SAVE_B "drakkhen_test_playthrough_b.sav"

static int failures = 0;

#define CHECK(cond)                                                       \
    do {                                                                  \
        if (!(cond)) {                                                    \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);        \
            failures++;                                                   \
        }                                                                 \
    } while (0)

/* Test-local 2b27:01ef stub (headless pattern): return 0x80 so the
 * 1a4a:0214 key-wait exits instead of spinning the RNG forever.
 * This shadows the main_stubs entry (the archive member is not
 * pulled when the test file already defines the symbol).  The
 * probe used the same value. */
int dk_eng_FUN_2b27_01ef(void)
{
    return 0x80;
}

static unsigned dg16(const dk_engine_state_t *st, unsigned off)
{
    unsigned v = 0;
    memcpy(&v, (const unsigned char *)st + off, 2);
    return v;
}

static int fb_nonzero(void)
{
    uint8_t *fb = drak_framebuffer();
    int nz = 0, i;
    if (!fb)
        return -1;
    for (i = 0; i < 320 * 200; i++)
        if (fb[i])
            nz++;
    return nz;
}

static int total_gold(const dk_engine_state_t *st)
{
    int i, g = 0;
    for (i = 0; i < 4; i++)
        g += (int)st->party_records[i].jades;
    return g;
}

static void ev_key(int type, int key, int delay)
{
    drak_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = (drak_event_type)type;
    ev.key = key;
    drak_script_inject_delayed(&ev, delay);
}

static void ev_mouse_move(int x, int y, int delay)
{
    drak_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = DRAK_EVENT_MOUSE_MOVE;
    ev.mouse_x = x;
    ev.mouse_y = y;
    drak_script_inject_delayed(&ev, delay);
}

static void ev_mouse_btn(int button, int pressed, int x, int y, int delay)
{
    drak_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = DRAK_EVENT_MOUSE_BUTTON;
    ev.mouse_button = button;
    ev.mouse_pressed = pressed != 0;
    ev.mouse_x = x;
    ev.mouse_y = y;
    drak_script_inject_delayed(&ev, delay);
}

static void press_return(void)
{
    ev_key(DRAK_EVENT_KEY_DOWN, DRAK_KEY_RETURN, 3);
    ev_key(DRAK_EVENT_KEY_UP, DRAK_KEY_RETURN, 6);
}

/* Fresh state through the resume path: load the save, resume_init,
 * 0f1e, 1205.  Both RNGs are reset before the load (program-start
 * semantics -- 0f1e/1205 consume RNG draws). */
static dk_engine_state_t *fresh_state(const char *engine_bin,
                                      const char *perso,
                                      const char *game_dir)
{
    dk_engine_state_t *st =
        (dk_engine_state_t *)calloc(1, sizeof(*st));
    if (!st)
        return NULL;
    dk_engine_load_dgroup(st, engine_bin);
    dk_engine_set_game_dir(game_dir);
    dk_lcg_reset();
    dk_lfsr_reset();
    if (dk_engine_load_save_file(st, perso) != 0) {
        free(st);
        return NULL;
    }
    dk_engine_resume_init(st);
    dk_eng_FUN_1055_0f1e(st);
    dk_eng_FUN_13ad_1205(st, (int)st->save_globals.zone);
    if (dk_engine_resume_load_script_state(st) != 0) {
        free(st);
        return NULL;
    }
    dk_engine_clear_quit();
    return st;
}

/* Fresh state teleported to (x, y) in `zone`: the position/zone
 * override lands after the save load and before resume_init, so
 * 0f1e's 0633 scan and 1205 see the teleported tile exactly as a
 * teleported save copy would present it.  The 01ac /
 * brightness restores mirror run_from_save. */
static dk_engine_state_t *fresh_state_at(const char *engine_bin,
                                         const char *perso,
                                         const char *game_dir,
                                         int x, int y, int zone)
{
    dk_engine_state_t *st =
        (dk_engine_state_t *)calloc(1, sizeof(*st));
    if (!st)
        return NULL;
    dk_engine_load_dgroup(st, engine_bin);
    dk_engine_set_game_dir(game_dir);
    dk_lcg_reset();
    dk_lfsr_reset();
    if (dk_engine_load_save_file(st, perso) != 0) {
        free(st);
        return NULL;
    }
    st->save_globals.x = (int16_t)x;
    st->save_globals.y = (int16_t)y;
    st->save_globals.zone = (uint8_t)zone;
    dk_engine_resume_init(st);
    dk_eng_FUN_1055_0f1e(st);
    dk_eng_FUN_13ad_1205(st, zone);
    if (dk_engine_resume_load_script_state(st) != 0) {
        free(st);
        return NULL;
    }
    if (st->save_globals.clock_a < 9)
        st->zone_id = st->arc_table[st->save_globals.clock_a + 1];
    dk_engine_clear_quit();
    st->unk_6cec = 0xFFFFu;
    dk_eng_FUN_1564_01ac(st, 100);
    return st;
}

/* The scripted playthrough (steps 1-7).  Returns the state so the
 * caller can write the save; every step CHECKs its expected state
 * change. */
static dk_engine_state_t *run_playthrough(const char *engine_bin,
                                          const char *perso,
                                          const char *game_dir)
{
    dk_engine_state_t *st = fresh_state(engine_bin, perso, game_dir);
    int x0, y0, h0;
    if (!st) {
        printf("FAIL: fresh_state failed\n");
        failures++;
        return NULL;
    }
    drak_script_clear();

    /* 0. Sanity: the load state (the user's save, zone 2 Earth). */
    CHECK(st->save_globals.x == 5803);
    CHECK(st->save_globals.y == 10015);
    CHECK(st->save_globals.heading == 194);
    CHECK(dg16(st, 0x030A) == 0x1010);
    /* A building neighbours the start tile (0633, zone load). */
    CHECK((dg16(st, 0x030A) & 0x1000u) != 0);

    /* 1. Exit the 0d1e interior loop the save starts in.  The
     * sky alone is 16384 nonzero pixels; a second playthrough
     * in the same process draws more (the renderer's module
     * state persists across fresh states), so the check is a
     * floor, not an exact count -- the exact 16384 is the
     * fresh-process value (probe_fb).  The save, unlike the
     * framebuffer, is byte-identical across runs (Test 1). */
    press_return();
    (void)dk_engine_run_frames(st, 1);
    CHECK((dg16(st, 0x030A) & 0x10u) == 0);
    { int nz = fb_nonzero(); CHECK(nz >= 16384); }

    /* 2. Walk forward 30 frames (UP held): Enhanced travel
     * is 3 substeps of 8/frame with the blocker projection
     * between substeps, +x at
     * heading 194 (forward is -cos in x; sin ~0.049/frame rounds
     * to 0 in y).  The road east from the start is BLOCKED, so
     * the party does NOT walk +240: the party's own tile
     * (11,19), shape 0x09, point 10 (raw (56,72), flag 0) sits
     * essentially under the party, and at x=5851 29f7:0448
     * projects it to screen (192,140) — dead centre, row 15 —
     * so it sets 030a bit 0x01 and 29f7:09bc pushes the party
     * back 32.  Frame trace (WALK follow-up, verified
     * against the disassembly and against DOSBox captures that
     * match the port's renders exactly at x=5803/5843/5835/
     * 5819): frame 0 substeps to 5827; frame 1 substeps
     * 5835, 5843, 5851, triggers, and lands at 5819; then
     * the 2-frame cycle 5843, 5819 repeats.  After 30 frames
     * the party is at 5819: dx = +16, dy = 0.  (A single
     * triple step instead of substeps jumped the blocker
     * window and ended at dx = +560, through the road.)
     * expectation predates the correct 0ee5 perspective table,
     * with which 0448 never fired. */
    x0 = (int)st->save_globals.x;
    y0 = (int)st->save_globals.y;
    ev_key(DRAK_EVENT_KEY_DOWN, DRAK_KEY_UP, 0);
    drak_script_set_key(DRAK_KEY_UP, 1);
    (void)dk_engine_run_frames(st, 30);
    ev_key(DRAK_EVENT_KEY_UP, DRAK_KEY_UP, 0);
    drak_script_set_key(DRAK_KEY_UP, 0);
    CHECK((int)st->save_globals.x - x0 == 16);
    CHECK((int)st->save_globals.y - y0 == 0);

    /* 3. Turn right 10 frames: +2/frame, trig recomputed. */
    h0 = (int)st->save_globals.heading;
    ev_key(DRAK_EVENT_KEY_DOWN, DRAK_KEY_RIGHT, 0);
    drak_script_set_key(DRAK_KEY_RIGHT, 1);
    (void)dk_engine_run_frames(st, 10);
    ev_key(DRAK_EVENT_KEY_UP, DRAK_KEY_RIGHT, 0);
    drak_script_set_key(DRAK_KEY_RIGHT, 0);
    CHECK((int)st->save_globals.heading - h0 == 20);
    CHECK(st->save_globals.heading == 214);
    CHECK(st->save_globals.cos_heading == -14054);
    CHECK(st->save_globals.neg_sin_heading == 8422);

    /* 4. Select MALIKA and leave weapon mode: right-click her
     * (mouse right = buttons_b 1 in the original table)
     * spell-bar row (40,173).  MALIKA loads in weapon mode
     * (effect_flags bit 0x10 set, from the save); 11eb button 1
     * selects the character and toggles weapon mode off (1027),
     * restoring her selected spell (1) from class_group and the
     * bound (32). */
    CHECK(st->party_records[2].effect_flags == 0x08000016u);
    CHECK(st->current_char_index == 0);
    ev_mouse_move(40, 173, 0);
    ev_mouse_btn(1, 1, 40, 173, 1);
    ev_mouse_btn(1, 0, 40, 173, 3);
    ev_key(DRAK_EVENT_KEY_DOWN, DRAK_KEY_RETURN, 7);
    ev_key(DRAK_EVENT_KEY_UP, DRAK_KEY_RETURN, 10);
    (void)dk_engine_run_frames(st, 4);
    CHECK(st->party_records[2].effect_flags == 0x08000006u);
    CHECK(st->current_char_index == 2);
    CHECK(st->party_records[2].unk_54[1] == 1);
    CHECK(st->party_records[2].unk_54[0] == 32);

    /* 5. Step the spell bar: left-click the row's right half
     * (mouse left = buttons_b 2)
     * (next spell).  113d steps 1 -> 3, skipping uncastable
     * spell 2. */
    ev_mouse_move(40, 173, 0);
    ev_mouse_btn(3, 1, 40, 173, 1);
    ev_mouse_btn(3, 0, 40, 173, 3);
    ev_key(DRAK_EVENT_KEY_DOWN, DRAK_KEY_RETURN, 7);
    ev_key(DRAK_EVENT_KEY_UP, DRAK_KEY_RETURN, 10);
    (void)dk_engine_run_frames(st, 4);
    CHECK(st->party_records[2].unk_54[1] == 3);
    CHECK(st->party_records[2].unk_39 == 0x14);

    /* 6. Cast the selected spell: right-click the play area
     * (160,60).  1ed1 button 1 casts via 1537 -> 1b21; spell 3
     * costs 3 MP. */
    CHECK(st->party_records[2].mp_cur == 16);
    ev_mouse_move(160, 60, 0);
    ev_mouse_btn(1, 1, 160, 60, 1);
    ev_mouse_btn(1, 0, 160, 60, 6);
    ev_key(DRAK_EVENT_KEY_DOWN, DRAK_KEY_RETURN, 9);
    ev_key(DRAK_EVENT_KEY_UP, DRAK_KEY_RETURN, 12);
    (void)dk_engine_run_frames(st, 4);
    CHECK(st->party_records[2].mp_cur == 13);
    CHECK(st->party_records[2].unk_54[1] == 3);

    /* 7. Temple service: 030a bit 0x400 + left-click a portrait
     * (2-pump tap charges exactly once).  Cost is level^3 * 5
     * gold = 5 for level 1; the party is at full HP so the heal
     * is capped and the observable effect is the payment. */
    CHECK(total_gold(st) == 38);
    CHECK(st->party_records[0].hp_cur == 43);
    CHECK(st->party_records[0].hp_max == 43);
    ((unsigned char *)st)[0x30B] |= 0x04;
    ev_mouse_move(15, 27, 0);
    ev_mouse_btn(1, 1, 15, 27, 1);
    ev_mouse_btn(1, 0, 15, 27, 3); /* 2-pump tap: charges once;
                                     * a 3-pump hold repeats it */
    ev_key(DRAK_EVENT_KEY_DOWN, DRAK_KEY_RETURN, 7);
    ev_key(DRAK_EVENT_KEY_UP, DRAK_KEY_RETURN, 10);
    (void)dk_engine_run_frames(st, 4);
    CHECK(total_gold(st) == 33);
    CHECK(st->party_records[0].hp_cur == 43);
    ((unsigned char *)st)[0x30B] &= ~0x04u;

    return st;
}

static int read_file(const char *path, uint8_t **out, size_t *len)
{
    FILE *f = fopen(path, "rb");
    long n;
    if (!f)
        return -1;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    *out = (uint8_t *)malloc((size_t)(n > 0 ? n : 1));
    if (!*out) {
        fclose(f);
        return -1;
    }
    *len = fread(*out, 1, (size_t)n, f);
    fclose(f);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc > 4) {
        fprintf(stderr, "usage: %s [engine_bin] [perso] [game_dir]\n", argv[0]);
        return 2;
    }
    const char *engine_bin =
        argc > 1 ? argv[1] : DRAKKHEN_DEFAULT_ENGINE_BIN;
    const char *perso =
        argc > 2 ? argv[2] : DRAKKHEN_DEFAULT_PERSO;
    const char *game_dir =
        argc > 3 ? argv[3] : DRAKKHEN_DEFAULT_GAME_DIR;
    dk_engine_state_t *st_a, *st_b;
    uint8_t *a = NULL, *b = NULL;
    size_t la = 0, lb = 0;

    /* Headless: default SDL to its dummy audio driver when the
     * caller did not choose one, so the sound engine (and the
     * music-bank load in Test 4) works on machines with no
     * audio hardware, e.g. this VM.  Harmless in the stub
     * build (no SDL) and when a real driver is already
     * selected (overwrite = 0).  Must run before any
     * resume_init -> drak_sound_init. */
#ifdef _WIN32
    /* MinGW strict-C11 headers do not declare setenv. */
    if (!getenv("SDL_AUDIODRIVER"))
        _putenv("SDL_AUDIODRIVER=dummy");
#else
    setenv("SDL_AUDIODRIVER", "dummy", 0);
#endif

    /* --- Test 0: the 2c28:000f loader, via 11ec. */
    /* Runs FIRST, on a minimal state (DGROUP only -- no save,
     * no zone), because the blob registry is empty here and
     * 2c28 needs one slot to register its buffer; by Test 3
     * the registry is full and 2c28 fails cleanly.  The check
     * is slot-neutral: after verifying, both blobs 11ec
     * registered (the resi_vga table and the 6766 draw buffer)
     * are unregistered and freed, so later tests see the same
     * registry they would have seen without it.  11ec works on
     * a minimal state (the renderer test does the same); the
     * framebuffer is a static array, so the blit and 07cd are
     * safe.  The installed table is checked against an
     * independent BPE decode of RESI_VGA.6C0. */
    {
        dk_engine_state_t *st =
            (dk_engine_state_t *)calloc(1, sizeof(*st));
        if (!st) {
            printf("FAIL: loader state alloc failed\n");
            failures++;
        } else {
            char resi_path[512];
            uint8_t *file = NULL, *dec = NULL;
            const uint8_t *tbl = NULL, *buf6766 = NULL;
            size_t flen = 0, dlen = 0;
            int i, nz = 0, blocks = 0;
            static const uint32_t raw_off[8] = {
                0x20, 0x290, 0x7C90, 0x8D70,
                0x8E00, 0x97D0, 0x98E0, 0x0000
            };
            dk_engine_load_dgroup(st, engine_bin);
            dk_engine_set_game_dir(game_dir);
            /* Bare.C0 with unpacked size 1 fails. */
            {
                static const uint8_t tiny[13] = {
                    0, 0, 0, 5, 0, 0, 0, 1,
                    0, 0, 1, 0, 4
                };
                FILE *tf;
                dk_farptr_t name_fp;
                make_dir("drakkhen_test_tiny_loader");
                tf = fopen("drakkhen_test_tiny_loader/tiny.c0",
                           "wb");
                CHECK(tf != NULL);
                if (tf) {
                    CHECK(fwrite(tiny, 1, sizeof(tiny), tf) ==
                          sizeof(tiny));
                    fclose(tf);
                }
                memcpy(st->sprintf_buf, "tiny.c0", 8);
                name_fp.offset = (uint16_t)offsetof(
                    dk_engine_state_t, sprintf_buf);
                name_fp.segment = DK_DGROUP_SEG;
                CHECK(dk_eng_FUN_2c28_000f(
                          st, "drakkhen_test_tiny_loader",
                          name_fp) == NULL);
                remove("drakkhen_test_tiny_loader/tiny.c0");
                /* A farptr loader name containing a
                 * separator must not escape the game dir
                 * (the tiny.c0 above would be reachable as
                 *../drakkhen_test_tiny_loader/tiny.c0 from a
                 * sibling game dir). */
                memcpy(st->sprintf_buf,
                       "../drakkhen_test_tiny_loader/tiny.c0",
                       37);
                CHECK(dk_eng_FUN_2c28_000f(
                          st, "drakkhen_test_tiny_loader",
                          name_fp) == NULL);
                memcpy(st->sprintf_buf, "../secret.txt", 14);
                CHECK(dk_eng_FUN_2c92_0006(
                          st, "drakkhen_test_tiny_loader",
                          name_fp)
                          .segment == 0);
            }
            dk_eng_FUN_1e21_11ec(st, game_dir);
            snprintf(resi_path, sizeof(resi_path),
                     "%s/RESI_VGA.6C0", game_dir);
            if (read_file(resi_path, &file, &flen) != 0) {
                printf("FAIL: cannot read %s\n", resi_path);
                failures++;
            } else {
                dec = bpe_decode_bare(file, flen, &dlen,
                                      &blocks);
                CHECK(dec != NULL);
                CHECK(dlen == 40256);
                tbl = dk_eng_renderer_registered_blob(
                    st->unk_4962);
                CHECK(tbl != NULL);
                if (tbl) {
                    /* The buffer is the decode, except the
                     * 007b-swapped sprite-record region
                     * [39136,39808) (and the first 32 bytes,
                     * which are the relocated table). */
                    CHECK(memcmp(tbl + 32, dec + 32,
                                 39136 - 32) == 0);
                    CHECK(memcmp(tbl + 39808, dec + 39808,
                                 40256 - 39808) == 0);
                    /* The 8 entries are farptrs into the blob
                     * (offset = the raw u32, segment = the
                     * blob's segment). */
                    for (i = 0; i < 8; i++) {
                        uint16_t eo = 0, es = 0;
                        memcpy(&eo, tbl + 4 * i, 2);
                        memcpy(&es, tbl + 4 * i + 2, 2);
                        CHECK(eo == (uint16_t)raw_off[i]);
                        CHECK(es == st->unk_4962.segment);
                    }
                    /* The portrait faces (table entry 1,
                     * +656..31904) are present: 29,510 nonzero
                     * bytes, exactly the decode's count -- not
                     * blank, not stale-buffer garbage. */
                    for (i = 656; i < 31904; i++)
                        if (tbl[i])
                            nz++;
                    CHECK(nz == 29510);
                    /* The 007b byte-swap ran on the six
                     * 112-byte sprite records at +39136: word
                     * 334 is bswap(0x1080) = 0x8010. */
                    {
                        uint16_t w334 = 0;
                        memcpy(&w334, tbl + 39136 + 334 * 2, 2);
                        CHECK(w334 == 0x8010);
                    }
                    /* 2d8c:0085 reads the portrait/sprite
                     * dimensions off the installed table. */
                    {
                        static const int ew[3] = {16, 240, 224};
                        static const int eh[3] = {128, 5, 8};
                        for (i = 0; i < 3; i++) {
                            int w = -1;
                            uint16_t h = 0;
                            dk_eng_FUN_2d8c_0085(
                                st, i, st->unk_67a6, &w, &h);
                            CHECK(w == ew[i]);
                            CHECK(h == eh[i]);
                        }
                    }
                }
                free(dec);
                free(file);
            }
            /* 2c92:0006 really loaded dataext.6in (1250 bytes)
             * into unk_696e (was a no-op stub). */
            CHECK(st->unk_696e.segment != 0 &&
                  dk_eng_renderer_blob_remaining(st->unk_696e) == 1250);
            /* Slot-neutral teardown: unregister and free the
             * blobs 11ec registered, so the registry is empty
             * again for Test 1.  (The gardevga chunk was
             * already freed by 11ec itself.)  Also leave the
             * draw buffer and framebuffer as found: 11ec's
             * gardevga blit filled them, and Test 3's draw
             * check (and Test 1's framebuffer floor) assume a
             * clean start. */
            buf6766 = dk_eng_renderer_registered_blob(
                st->unk_6766);
            dk_eng_renderer_unregister_blob(st->unk_6766);
            if (buf6766)
                free((void *)buf6766);
            if (tbl) {
                dk_eng_renderer_unregister_blob(st->unk_4962);
                free((void *)tbl);
            }
            {
                const uint8_t *dataext =
                    dk_eng_renderer_registered_blob(st->unk_696e);
                dk_eng_renderer_unregister_blob(st->unk_696e);
                if (dataext)
                    free((void *)dataext);
            }
            memset(dk_eng_renderer_draw_buffer(), 0, 64000);
            memset(drak_framebuffer(), 0, 320 * 200);
            free(st);
        }
    }

    /* --- Test 3b: character-screen open AND close WITH the real
     * resi table installed (screens follow-up).  Runs
     * right after Test 0, while the blob registry is still
     * empty (Test 0 tore its blobs down): 11ec needs 2 slots
     * (the resi table + the 6766 draw buffer).  The old 139f
     * case 1 re-ran 11ec's tail here -- a second 298a:007b swap
     * that restored word[334] to 0x1080 and returned +4224 --
     * so 15a0 looped forever once the table was installed; the
     * fixed case 1 calls the 1296 click handler instead, and
     * clicking the already-selected portrait sets 6d72 (=
     * main_loop_flag) to 0 and returns 1, so 139f returns 0
     * and 15a0 exits.  The zone load's blobs stay registered
     * (as in every other test), so Test 2 now runs with the
     * registry full -- it tolerates that, like Tests 3 and 5
     * already did. */
    {
        dk_engine_state_t *st = fresh_state(engine_bin, perso, game_dir);
        if (!st) {
            printf("FAIL: screen-table fresh_state failed\n");
            failures++;
        } else {
            int r;
            dk_eng_FUN_1e21_11ec(st, game_dir);
            /* The table is installed: 4962 is a registered blob
             * (segment != 0) and 6972 points at its entry 6
             * (the six 112-byte sprite records, already
             * byte-swapped by 11ec: word[334] == 0x8010). */
            CHECK(st->unk_4962.segment != 0);
            {
                uint16_t w334 = 0;
                const uint8_t *tbl = dk_eng_renderer_registered_blob(
                    st->unk_4962);
                CHECK(tbl != NULL);
                if (tbl) {
                    memcpy(&w334, tbl + 39136 + 334 * 2, 2);
                    CHECK(w334 == 0x8010);
                }
            }
            /* Open: the dispatcher sets main_loop_flag (= 6d72)
             * = 1 on a portrait-0 button-1 click. */
            st->pointer_state.ptr_x = 15;
            st->pointer_state.ptr_y = 27;
            st->pointer_state.buttons_b = 1;
            dk_eng_click_dispatcher(st);
            CHECK(st->main_loop_flag == 1);
            CHECK(dg16(st, 0x6D72) == 1);
            /* The screen draws with the real table installed
             * (same hermetic draw check as Test 3). */
            st->pointer_state.buttons_b = 0;
            {
                uint8_t *db = dk_eng_renderer_draw_buffer();
                int before = 0, after = 0, i;
                memset(db, 0, 64000);
                for (i = 0; i < 64000; i++)
                    if (db[i])
                        before++;
                r = dk_eng_FUN_1b20_139f(st);
                for (i = 0; i < 64000; i++)
                    if (db[i])
                        after++;
                CHECK(r == 1);
                CHECK(after > before);
            }
            /* Close: the full 15a0 loop, with the click
             * scheduled into the do/while's pre-switch pump
             * (delay 2) and the release at delay 5, as in
             * Test 3.  The mouse-button level latch is
             * process-global and is NOT reset by
             * drak_script_clear, so the release must actually
             * be delivered -- never leave a DOWN queued without
             * its UP, or the next section's entry wait eats it. */
            st->main_loop_flag = 1;
            drak_script_clear();
            ev_mouse_btn(3, 1, 15, 27, 2);
            ev_mouse_btn(3, 0, 15, 27, 5);
            dk_eng_FUN_1b20_15a0(st);
            /* We are here, so 15a0 returned instead of looping
             * forever -- and the real exit ran: 1296 set 6d72
             * (= main_loop_flag) to 0.  The button level is
             * clear again and the loop took only a few pumps. */
            CHECK(st->pointer_state.buttons_b == 0);
            CHECK(st->main_loop_flag == 0);
            CHECK(dg16(st, 0x6D72) == 0);
            {
                int pumps = drak_script_pump_count();
                printf("15a0 close (table installed): pump count %d "
                       "(expect 5)\n",
                       pumps);
                CHECK(pumps >= 2 && pumps <= 20);
            }
            /* Control returns to the world loop WITHOUT forcing
             * main_loop_flag = 0 (Test 3 has to force it,
             * because the old case 1 never cleared 6d72): with
             * 6d72 == 0 the next frame does not re-enter 15a0
             * (it returns at once on the 6d72 > 0 guard), and a
             * Return exits the 0d1e interior loop, clearing the
             * 030a bit 0x10. */
            drak_script_clear();
            press_return();
            (void)dk_engine_run_frames(st, 1);
            CHECK((dg16(st, 0x030A) & 0x10u) == 0);
            /* Slot-neutral teardown for 11ec's blobs (as in
             * Test 0): unregister and free the resi table and
             * the draw buffer, and clear the buffers 11ec's
             * gardevga blit filled. */
            {
                const uint8_t *buf6766 =
                    dk_eng_renderer_registered_blob(st->unk_6766);
                const uint8_t *tbl =
                    dk_eng_renderer_registered_blob(st->unk_4962);
                dk_eng_renderer_unregister_blob(st->unk_6766);
                if (buf6766)
                    free((void *)buf6766);
                if (tbl) {
                    dk_eng_renderer_unregister_blob(st->unk_4962);
                    free((void *)tbl);
                }
            }
            memset(dk_eng_renderer_draw_buffer(), 0, 64000);
            memset(drak_framebuffer(), 0, 320 * 200);
            free(st);
        }
    }

    /* --- Test 1: the scripted playthrough, twice, byte-identical. */
    st_a = run_playthrough(engine_bin, perso, game_dir);
    if (st_a) {
        CHECK(dk_engine_write_save_file(st_a, DRAKKHEN_TEST_SAVE_A) == 0);
        free(st_a);
    }
    st_b = run_playthrough(engine_bin, perso, game_dir);
    if (st_b) {
        CHECK(dk_engine_write_save_file(st_b, DRAKKHEN_TEST_SAVE_B) == 0);
        free(st_b);
    }
    if (read_file(DRAKKHEN_TEST_SAVE_A, &a, &la) == 0 &&
        read_file(DRAKKHEN_TEST_SAVE_B, &b, &lb) == 0) {
        CHECK(la == lb);
        CHECK(la > 0 && memcmp(a, b, la) == 0);
        /* Round-trip: re-load the written save and compare bytes. */
        {
            dk_engine_state_t *st = (dk_engine_state_t *)calloc(
                1, sizeof(*st));
            if (st) {
                dk_engine_load_dgroup(st, engine_bin);
                dk_engine_set_game_dir(game_dir);
                CHECK(dk_engine_load_save_file(
                          st, DRAKKHEN_TEST_SAVE_A) == 0);
                CHECK(dk_engine_write_save_file(
                          st, "drakkhen_test_playthrough_rt.sav") == 0);
                free(st);
            }
        }
        /* Round-trip: re-load the written save and write it
         * again.  The result is NOT byte-identical -- and that
         * is the original's behaviour, not a defect: the load
         * path recomputes a fixed set of bytes (the per-member
         * +0x0F effect-flags high byte, +0x39 record fixup and
         * +0x60 runtime_ptr, the flag_dd/flag_e1 zone selection,
         * and the checksum), so a load+save cycle rewrites
         * exactly those 16 bytes.  Assert the diff is exactly
         * that set, nothing else. */
        {
            uint8_t *c = NULL;
            size_t lc = 0;
            if (read_file("drakkhen_test_playthrough_rt.sav",
                          &c, &lc) == 0) {
                size_t i;
                int outside = 0;
                CHECK(lc == la);
                for (i = 0; i < la && i < lc; i++) {
                    if (a[i] != c[i]) {
                        size_t rec = (i - 0x004) % 0x19A;
                        size_t rel = (i - 0x004) / 0x19A;
                        int in_set =
                            (i >= 0x004 && rel < 4 &&
                             (rec == 0x0F || rec == 0x39 ||
                              rec == 0x3E || rec == 0x60)) ||
                            i == 0x66C + 0x01 || i == 0x66C + 0x05 ||
                            i == 0x7C8 || i == 0x7C9;
                        if (!in_set)
                            outside++;
                    }
                }
                CHECK(outside == 0);
                free(c);
            } else {
                printf("FAIL: round-trip save not written\n");
                failures++;
            }
        }
    } else {
        printf("FAIL: playthrough saves not written\n");
        failures++;
    }
    free(a);
    free(b);

    /* --- Test 2: building detection (fresh state). */
    {
        dk_engine_state_t *st = fresh_state(engine_bin, perso, game_dir);
        if (!st) {
            printf("FAIL: building fresh_state failed\n");
            failures++;
        } else {
            /* Adjacent: the building next to the start tile sets
             * 030a bit 0x1000 at load (kind 2, speech 0, type 255).
             * 0633 used to write speech and type
             * swapped (030E = 255, 0310 = 0); the corrected
             * layout is kind -> 030C, speech -> 030E,
             * type-table value -> 0310 (symbol file + QoL
             * docs + the screens subsystem's reads). */
            CHECK((dg16(st, 0x030A) & 0x1000u) != 0);
            CHECK(((const unsigned char *)st)[0x030C] == 2);
            CHECK(((const unsigned char *)st)[0x030E] == 0);
            CHECK(((const unsigned char *)st)[0x0310] == 255);
            /* Standing on it: the first neighbour is the party's
             * own tile, so bit 2 + 0320/0322 = the tile centre. */
            st->save_globals.x = 6400;
            st->save_globals.y = 9984;
            ((unsigned char *)st)[0x30A] = 0;
            ((unsigned char *)st)[0x30B] = 0;
            dk_eng_FUN_1055_0633(st);
            CHECK((dg16(st, 0x030A) & 0x1002u) == 0x1002u);
            CHECK(dg16(st, 0x0320) == 6400);
            CHECK(dg16(st, 0x0322) == 9984);
            free(st);
        }
    }

    /* --- Test 3: character-screen open AND close, then the
     * 2c28:000f loader (fresh state). */
    {
        dk_engine_state_t *st = fresh_state(engine_bin, perso, game_dir);
        if (!st) {
            printf("FAIL: screen fresh_state failed\n");
            failures++;
        } else {
            int r;
            /* The dispatcher: a button-1 click on portrait 0
             * (zone 2, 15,27) sets main_loop_flag = idx+1 = 1. */
            st->pointer_state.ptr_x = 15;
            st->pointer_state.ptr_y = 27;
            st->pointer_state.buttons_b = 1;
            dk_eng_click_dispatcher(st);
            CHECK(st->main_loop_flag == 1);
            /* 139f (the screen itself, called directly): with no
             * button down it runs case 0 -- draws the screen
             * (into the draw buffer; the present step copies it
             * to the visible framebuffer) and returns
             * main_loop_flag.  The full 15a0 loop is driven
             * below.  The draw buffer is cleared first so the
             * check is hermetic: the 3D view from Tests 1-2
             * already fills it, and the character screen
             * overwrites that (it has transparent regions), so
             * comparing against the leftover 3D view would
             * fail as the renderer fills in more of the view. */
            st->pointer_state.buttons_b = 0;
            {
                uint8_t *db = dk_eng_renderer_draw_buffer();
                int before = 0, after = 0, i;
                memset(db, 0, 64000);
                for (i = 0; i < 64000; i++)
                    if (db[i])
                        before++;
                r = dk_eng_FUN_1b20_139f(st);
                for (i = 0; i < 64000; i++)
                    if (db[i])
                        after++;
                CHECK(r == 1);
                CHECK(after > before);
            }
            /* The full 15a0 loop, closed: 15a0 waits for a
             * button-1 click, dispatches it through 139f, and
             * exits when 139f returns 0.  The click is scheduled
             * into the do/while's pre-switch pump (delay 2) so
             * 139f's entry wait -- which consumes a button held
             * at entry -- does not eat it; the release is
             * scheduled at delay 5 for the post-loop release
             * wait (probe: the loop returns after exactly 5
             * pumps).  The close runs in the fresh-state flow,
             * where the resi_vga table is not yet installed;
             * Test 3b repeats it with the real table installed
             * (139f case 1 now calls the 1296 click handler --
             * see screens/NOTES.md -- instead of re-running
             * 11ec's tail, which returned +4224 and looped
             * forever once the table was installed).  The
             * mouse-button level latch is process-global (main.c)
             * and is NOT reset by drak_script_clear, so the
             * release must actually be delivered -- never leave
             * a DOWN queued without its UP, or the next
             * section's entry wait eats it. */
            st->main_loop_flag = 1;
            drak_script_clear();
            ev_mouse_btn(3, 1, 15, 27, 2);
            ev_mouse_btn(3, 0, 15, 27, 5);
            dk_eng_FUN_1b20_15a0(st);
            /* We are here, so 15a0 returned instead of looping
             * forever.  The release was delivered (the button
             * level is clear again) and the loop took only a few
             * pumps. */
            CHECK(st->pointer_state.buttons_b == 0);
            {
                int pumps = drak_script_pump_count();
                printf("15a0 close: pump count %d (expect 5)\n",
                       pumps);
                CHECK(pumps >= 2 && pumps <= 20);
            }
            /* Control returns to the world loop: the real exit
             * (the 1296 click handler, called from 139f case 1)
             * sets 6d72 to 0, so main_loop_flag is already 0 --
             * assert that instead of forcing it (the old code
             * had to force it, because the old case 1 never
             * cleared 6d72).  Then a Return exits the 0d1e
             * interior loop, clearing the 030a bit 0x10. */
            CHECK(st->main_loop_flag == 0);
            CHECK(dg16(st, 0x6D72) == 0);
            drak_script_clear();
            press_return();
            (void)dk_engine_run_frames(st, 1);
            CHECK((dg16(st, 0x030A) & 0x10u) == 0);
            /* The 2c28:000f loader is verified in Test 0, not
             * here: by Test 3's position the blob registry is
             * full (four zone loads in this process, 16 slots),
             * so 11ec's 2c28 cannot register its buffer and
             * returns NULL.  (13d8 frees nothing here -- the
             * zone blobs never registered in the first place.)
             * The open + close WITH the table installed is
             * Test 3b, which runs right after Test 0 while the
             * registry is still empty. */
            free(st);
        }
    }

    /* --- Test 4: music bank on resume. */
    {
        dk_engine_state_t *st =
            (dk_engine_state_t *)calloc(1, sizeof(*st));
        if (!st) {
            printf("FAIL: music-bank state alloc failed\n");
            failures++;
        } else {
            dk_engine_load_dgroup(st, engine_bin);
            dk_engine_set_game_dir(game_dir);
            dk_lcg_reset();
            dk_lfsr_reset();
            if (dk_engine_load_save_file(st, perso) != 0) {
                printf("FAIL: music-bank load failed\n");
                failures++;
            } else {
                /* Fresh sound engine: earlier tests in this
                 * process already loaded a bank, and
                 * drak_sound_init is a no-op when one exists,
                 * so drop it first -- resume_init re-creates
                 * it.  (In a fresh process the engine starts
                 * with no bank at all.) */
                drak_sound_shutdown();
                dk_engine_resume_init(st);
                /* resume_init loads NO bank: 182f loads the
                 * INTRO bank, and the zone bank loads later. */
                CHECK(drak_sound_music_bank_len() == 0);
                dk_eng_FUN_1055_0f1e(st);
                /* 0f1e's view computation (0a5b -> 0633 ->
                 * 05ad -> 04dd -> play_area(zone)) loads the
                 * zone bank: MUSIC.8C1 chunk zone+0x10, chunk
                 * 18 for zone 2 -- 5775 bytes, content hash
                 * 0x2abf01f06e51e662 (decoded from MUSIC.8C1
                 * with tools/drakkhen_bpe.py).  1205 keeps it. */
                CHECK(drak_sound_music_bank_len() == 5775);
                CHECK(drak_sound_music_bank_hash() ==
                      0x2abf01f06e51e662ull);
                dk_eng_FUN_13ad_1205(st, (int)st->save_globals.zone);
                CHECK(drak_sound_music_bank_len() == 5775);
                CHECK(drak_sound_music_bank_hash() ==
                      0x2abf01f06e51e662ull);
                dk_engine_clear_quit();
            }
            free(st);
        }
    }

    /* --- Test 5: speech-1 building entry. */
    {
        dk_engine_state_t *st = fresh_state(engine_bin, perso, game_dir);
        if (!st) {
            printf("FAIL: speech-1 fresh_state failed\n");
            failures++;
        } else {
            int i, gate_opened = 0;
            /* The one speech-1 building in the world: tile
             * (5,10), centre (2816,5376).  Row 10 of the
             * DGROUP 0x456 descriptor table is 0x12 (kind 2,
             * speech 1); the Earth type-table value for kind 2
             * is 255.  Teleport the party onto it and run
             * 0633 (the building detector). */
            st->save_globals.x = 2816;
            st->save_globals.y = 5376;
            dk_eng_FUN_1055_0633(st);
            CHECK((dg16(st, 0x030A) & 0x1000u) != 0);
            CHECK(((const unsigned char *)st)[0x030C] == 2);
            CHECK(((const unsigned char *)st)[0x030E] == 1);
            CHECK(((const unsigned char *)st)[0x0310] == 255);
            CHECK(dg16(st, 0x0320) == 2816);
            CHECK(dg16(st, 0x0322) == 5376);
            /* Drive the 0d1e entry loop by hand, the way 0d1e
             * does it: 0c4b places the sprites, then each
             * iteration evaluates 1119 (the entry gate) and
             * advances the world (10f5) and the movers
             * (1180).  The gate needs a sprite with X in
             * (114,146) and Y < unk_697e+5.  In a fresh
             * process unk_697e is 97 (the NPC-block word+4
             * low byte, set by 1205's 0f5e), so the threshold
             * is 102.  In THIS process it is 100 (threshold
             * 105): fresh_state loads the zone without the
             * 1448 epilogue unload (13d8), so by the fifth
             * zone load the 16-slot blob registry is
             * exhausted, the NPC blob registers with segment
             * 0, 0f5e cannot resolve it, and 697e stays at
             * the 01ac value 100.  That is a test-harness
             * artifact, not a game bug -- the real 1448 flow
             * unloads (13d8) on every zone exit -- and it
             * does not change the finding: either threshold
             * is far below the sprite floor.  0c4b targets
             * y = 120 with mover divisor 2 from y = 155, so
             * the sprites slide to a floor of 121 and the
             * gate never opens -- 1119 returns 0 on every
             * iteration and the speech-1 trap branch's
             * 10ae(0xA2,0xE6,0x75) returns -1 (its window is
             * Y+3 < 117).  That is the original's arithmetic
             * (decompile 1055:0c4b, 11dc:1119, 11dc:10ae),
             * not a port defect: no sprite can ever get
             * below Y = 121 while the threshold is 102/105,
             * so the interior (0ebe) is unreachable for this
             * building in the original too.  The test pins
             * the measured gate inputs so any future change
             * to the mover, 0c4b or 697e shows up here. */
            {
                int thr = (int)st->unk_697e + 5;
                CHECK(thr == 102 || thr == 105);
                CHECK(thr < 121);
            }
            {
                unsigned gate_697e = st->unk_697e;
                dk_eng_FUN_1055_0c4b(st);
                for (i = 0; i < 60; i++) {
                    int r = dk_eng_FUN_11dc_1119(st);
                    if (r != 0)
                        gate_opened = 1;
                    dk_eng_FUN_13ad_10f5(st);
                    dk_eng_FUN_13ad_1180(st);
                }
                CHECK(gate_opened == 0);
                CHECK(st->unk_697e == gate_697e);
            }
            for (i = 0; i < 4; i++) {
                CHECK(st->party_records[i].sprite_y == 121);
            }
            CHECK(dk_eng_FUN_11dc_10ae(st, 0xA2, 0xE6, 0x75) == -1);
            free(st);
        }
    }

    /* --- Test 5b: building entry by click-deploy.
     * Test 5's gate never opens IDLE, but it is not unreachable:
     * in the 0ac9 -> 0d1e approach loop the click dispatcher is
     * live, and a left click in the play area deploys the current
     * character toward the click (170e:1ed1 -> 1564:04ab).  At
     * the Earth inn (tile (8,20), centre (4352,10496), speech 15
     * kind 3 type 0) a click at (200,65) walks sprite 0 through
     * the 1119 window (x in (114,146), y < 697e+5 = 111) and
     * 0ebe's building interior runs; the dialogue-grid cell 7
     * click then exits it (697a set) and Return exits the
     * approach loop.  DOSBox-verified the DOS interior
     * frame matches the port's except the 97px cursor, palette
     * exact.  The odd-x click (193,65) is the negative control:
     * the mover's 2px steps land sprite 0 at y = 111, never
     * below the threshold, so no interior runs and the cell-7
     * click is inert (697a clear) -- the two runs end in
     * distinguishable sprite/1d02 states, pinned below.  No
     * initial Return: that would exit the approach loop itself
     * (01eb) before the click. */
    {
        int run;
        for (run = 0; run < 2; run++) {
            int click_x = run == 0 ? 200 : 193;
            dk_engine_state_t *st = fresh_state_at(
                engine_bin, perso, game_dir, 4352, 10496, 2);
            if (!st) {
                printf("FAIL: inn click-entry fresh_state_at\n");
                failures++;
                continue;
            }
            CHECK(((const unsigned char *)st)[0x030E] == 15);
            CHECK(((const unsigned char *)st)[0x0310] == 0);
            drak_script_clear();
            ev_mouse_move(click_x, 65, 30);
            ev_mouse_btn(3, 1, click_x, 65, 31);
            ev_mouse_btn(3, 0, click_x, 65, 34);
            ev_mouse_move(282, 183, 120);
            ev_mouse_btn(1, 1, 282, 183, 121);
            ev_mouse_btn(1, 0, 282, 183, 124);
            ev_key(DRAK_EVENT_KEY_DOWN, DRAK_KEY_RETURN, 220);
            ev_key(DRAK_EVENT_KEY_UP, DRAK_KEY_RETURN, 223);
            /* One frame only: the approach/interior/Return-exit
             * completes inside frame 1, and since 11dc:0a34
             * correctly clears 030A bit 0x04 on exit (mask
             * 0xFFFB), a second frame re-dispatches
             * the building approach with all scripted events
             * consumed and waits forever. */
            (void)dk_engine_run_frames(st, 1);
            if (run == 0) {
                /* Interior ran and exited via cell 7. */
                CHECK(st->unk_1d02 == 1);
                CHECK(st->unk_697a == 0);
                CHECK(st->party_records[0].sprite_x == 40);
                CHECK(st->party_records[0].sprite_y == 158);
                CHECK(st->party_records[3].sprite_x == 166);
                CHECK(st->party_records[3].sprite_y == 158);
            } else {
                /* Gate never opened: no interior, cell 7 inert. */
                CHECK(st->unk_1d02 == 0);
                CHECK(st->party_records[0].sprite_x == 48);
                CHECK(st->party_records[0].sprite_y == 157);
                CHECK(st->party_records[3].sprite_x == 160);
                CHECK(st->party_records[3].sprite_y == 163);
            }
            free(st);
        }
    }

    /* --- Test 5c: speech-zone click-deploy outcomes.
     * Same (200,65) click at pump 30 as Test 5b, at the three
     * speech buildings whose DOS interiors could not be captured
     * with this party (see the project notes):
     *  - speech 0, tile (12,19): the dragon-arc trap
     *    (11dc:1119, 10ae(0xAF,0xD4,0x6E)) is exempt while the
     *    arc counter 02F6 is in (13,27), or when the deployed
     *    member's effect bit 0x2 is clear.  This case uses the
     *    arc-independent route: MALIKA selects/steps to
     *    INVISIB (spell 4, level 1; handler 9 clears bit 0x2),
     *    casts it in the approach loop, then deploys through
     *    the gate and zone 0 is entered (6d76 = 1,
     *    party alive).  DOSBox at every tried plain-click
     *    timing instead trap-killed member 0, and the port's
     *    trap-kill approach frame matches that DOS frame
     *    except the 97px cursor, palette exact; the DOS
     *    INVISIB sequence selected/cast correctly but the
     *    deployed member still died, so no DOS interior is
     *    claimed for zone 0.
     *  - speech 1, tile (5,10): gate y < 697e+5 = 89 lies inside
     *    the trap window (10ae(0xA2,0xE6,0x75): x in (98,166),
     *    y < 114), so the deployed member is killed (damage
     *    1000) before reaching the gate; only 031C!= 0 (UNLOCK
     *    cast inside the approach loop; 0ac9 clears it on entry
     *    and UNLOCK needs level 2, this party is level 1)
     *    disables the trap.  DOSBox confirms the kill; the
     *    approach frame matches except the 97px cursor.
     *  - speech 2, tile (9,3): the 1119 guard requires
     *    zone_sub > 4 (tile (26,3) requires zone_sub == 4 and
     *    advances it to 5 in 0ebe); at zone_sub = 0 the sprite
     *    freezes at the door (136,109) and no interior runs.
     *    DOSBox confirms; approach frame matches except the
     *    97px cursor, palette exact. */
    {
        static const struct {
            int x, y, zone, speech;
        } cases[3] = {
            { 6400, 9984, 2, 0 },  /* speech 0 tile (12,19) */
            { 2816, 5376, 1, 1 },  /* speech 1 tile (5,10) */
            { 4864, 1792, 0, 2 },  /* speech 2 tile (9,3) */
        };
        int c;
        for (c = 0; c < 3; c++) {
            dk_engine_state_t *st = fresh_state_at(
                engine_bin, perso, game_dir,
                cases[c].x, cases[c].y, cases[c].zone);
            if (!st) {
                printf("FAIL: speech click-entry fresh_state_at\n");
                failures++;
                continue;
            }
            CHECK(((const unsigned char *)st)[0x030E] ==
                  cases[c].speech);
            CHECK(st->zone_sub == 0);
            drak_script_clear();
            if (c == 0) {
                /* MALIKA spell-bar row: right-click select,
                 * left-click step twice (1 -> 3 -> 4 INVISIB),
                 * right-click cast at (200,65), left-click
                 * deploy at the same point. */
                ev_mouse_move(40, 173, 30);
                ev_mouse_btn(1, 1, 40, 173, 31);
                ev_mouse_btn(1, 0, 40, 173, 34);
                ev_mouse_btn(3, 1, 40, 173, 61);
                ev_mouse_btn(3, 0, 40, 173, 64);
                ev_mouse_btn(3, 1, 40, 173, 91);
                ev_mouse_btn(3, 0, 40, 173, 94);
                ev_mouse_move(200, 65, 130);
                ev_mouse_btn(1, 1, 200, 65, 131);
                ev_mouse_btn(1, 0, 200, 65, 134);
                ev_mouse_btn(3, 1, 200, 65, 221);
                ev_mouse_btn(3, 0, 200, 65, 224);
            } else {
                ev_mouse_move(200, 65, 30);
                ev_mouse_btn(3, 1, 200, 65, 31);
                ev_mouse_btn(3, 0, 200, 65, 34);
            }
            if (c == 0) {
                /* Zone loop has no cell-7 exit (697a clear);
                 * bound it with the frame cap instead. */
                dk_engine_set_frame_cap(
                    dk_engine_frame_count() + 200);
                (void)dk_engine_run_frames(st, 3);
                dk_engine_set_frame_cap(0);
                /* 0310 reads -1 again after the cap breaks
                 * the zone loop and 0ebe's epilogue runs;
                 * 6d76 = 1 (zone 0 + 1) is the entry proof. */
                CHECK(st->unk_6d76 == 1);
                CHECK(st->party_records[0].hp_cur > 0);
                CHECK(st->party_records[2].hp_cur > 0);
            } else {
                ev_key(DRAK_EVENT_KEY_DOWN, DRAK_KEY_RETURN, 220);
                ev_key(DRAK_EVENT_KEY_UP, DRAK_KEY_RETURN, 223);
                /* One frame only, as in 5b above: a second
                 * frame re-enters the building approach
                 * (030A bit 0x04 now cleared on exit) with
                 * no scripted events left and hangs. */
                (void)dk_engine_run_frames(st, 1);
                CHECK((int)(int8_t)((const unsigned char *)st)[0x0310]
                      == -1);
                if (c == 1) {
                    /* Trap kill: member 0 dead, current advances. */
                    CHECK(st->party_records[0].hp_cur == 0);
                    CHECK(st->current_char_index == 1);
                } else {
                    /* Guard block: alive, no interior ran
                     * (standalone probe: frozen at the door
                     * sprite (136,109) before the Return). */
                    CHECK(st->party_records[0].hp_cur > 0);
                    CHECK(st->zone_sub == 0);
                }
            }
            free(st);
        }
    }

    /* --- Test 6: save menu reachable via grid dispatch (2d). */
    {
        dk_engine_state_t *st = fresh_state(engine_bin, perso, game_dir);
        if (!st) {
            printf("FAIL: grid-menu fresh_state failed\n");
            failures++;
        } else {
            int cell, pumps_before;
            /* Cells 0-7 dispatch to recovered handlers; with
             * no NPC/dialogue state they must not pump input. */
            drak_script_clear();
            for (cell = 0; cell < 8; cell++)
                dk_eng_dialogue_grid_dispatch(st, cell);
            CHECK(drak_script_pump_count() == 0);
            /* Cell 8 opens the 0ef0 menu.  Guards must pass in
             * the resumed open-world state (unk_6984 == 1,
             * 030A bit 0x80 clear, shop_flag clear). */
            CHECK(st->unk_6984 == 1);
            CHECK((dg16(st, 0x030A) & 0x80u) == 0);
            CHECK(st->shop_flag == 0);
            /* Hover the Cancel row (row 4: y = 0x91 + 4*8 =
             * 0xB1, x inside [0x57,0xE7]), press button 2
             * (left mouse button) after 2 pumps, release
             * after 6.  Cancel returns without 041c and
             * without touching the save writer. */
            st->pointer_state.ptr_x = 0x70;
            st->pointer_state.ptr_y = 0xB1;
            st->pointer_state.buttons_b = 0;
            st->pointer_state.last_scancode = 0;
            ev_mouse_btn(1, 1, 0x70, 0xB1, 2);
            ev_mouse_btn(1, 0, 0x70, 0xB1, 6);
            pumps_before = drak_script_pump_count();
            dk_eng_dialogue_grid_dispatch(st, 8);
            /* The menu loop pumped input (entry waits + draw
             * loop + release wait) and returned on Cancel. */
            CHECK(drak_script_pump_count() > pumps_before);
            CHECK(st->pointer_state.buttons_b == 0);
            drak_script_clear();
            free(st);
        }
    }

    /* --- Test 7: F2 selection (261b) + menu Save byte0 (2r).
     * 261b:000f F1-F4 writes current_char_index (0x6CF0) and
     * current_char_ptr, NOT main_loop_flag (0x6D72, the 15a0
     * character-screen gate): the old port conflated them, so
     * the headless auto-F2 tap inside a 0d1e ambient-monster
     * loop opened the character screen and trapped the tour.
     * Menu Save: 0ef0 Save row -> 0e26 Y -> 0d1a -> 0749 ->
     * 06a7 drive dialogue (mode 1 in the resumed state:
     * 0582=1, 674e=1, 697c=2) -> 04f8 waits for the Y release,
     * takes F2, waits for its release, so the marshal's
     * last_scancode byte0 is 0, as in every original DOS save
     *.  The trio is written to a scratch copy dir,
     * never the game directory. */
    {
        dk_engine_state_t *st = fresh_state(engine_bin, perso, game_dir);
        if (!st) {
            printf("FAIL: menu-save fresh_state failed\n");
            failures++;
        } else {
            const char *save_dir = "drakkhen_test_playthrough_save";
            uint8_t *raw = NULL;
            size_t raw_len = 0;
            CHECK(dg16(st, 0x0582) == 1);
            CHECK(st->unk_674e == 1);
            CHECK(st->unk_697c == 2);
            /* F2 selects member 1 without opening the screen. */
            st->main_loop_flag = 0;
            st->current_char_index = 0;
            st->pointer_state.last_scancode = 0x3C; /* F2 */
            dk_eng_FUN_261b_000f(st);
            CHECK(st->main_loop_flag == 0);
            CHECK(st->current_char_index == 1);
            CHECK(st->current_char_ptr.offset ==
                  (uint16_t)(0x5A2Eu + 0x19Au));
            CHECK(st->party_records[1].unk_3a == st->ui_char_flag);
            st->pointer_state.last_scancode = 0;
            /* Menu Save into the scratch dir. */
            (void)make_dir(save_dir);
            remove("drakkhen_test_playthrough_save/PERSO.SAV");
            remove("drakkhen_test_playthrough_save/perso.sav");
            remove("drakkhen_test_playthrough_save/OBJET.SAV");
            remove("drakkhen_test_playthrough_save/objet.sav");
            remove("drakkhen_test_playthrough_save/ACTIV.SAV");
            remove("drakkhen_test_playthrough_save/activ.sav");
            dk_engine_set_game_dir(save_dir);
            drak_script_clear();
            st->pointer_state.ptr_x = 0x70;
            st->pointer_state.ptr_y = 0x91; /* Save row */
            st->pointer_state.buttons_b = 0;
            st->pointer_state.last_scancode = 0;
            ev_mouse_move(0x70, 0x91, 1);
            ev_mouse_btn(1, 1, 0x70, 0x91, 2);
            ev_key(DRAK_EVENT_KEY_DOWN, 'y', 6);
            ev_key(DRAK_EVENT_KEY_UP, 'y', 12);
            ev_key(DRAK_EVENT_KEY_DOWN, DRAK_KEY_F2, 18);
            ev_key(DRAK_EVENT_KEY_UP, DRAK_KEY_F2, 24);
            ev_mouse_btn(1, 0, 0x70, 0x91, 30);
            dk_eng_dialogue_grid_dispatch(st, 8);
            dk_engine_set_game_dir(game_dir);
            CHECK(st->pointer_state.last_scancode == 0);
            CHECK(st->pointer_state.buttons_b == 0);
            if (read_file("drakkhen_test_playthrough_save/"
                          "PERSO.SAV", &raw, &raw_len) != 0 &&
                read_file("drakkhen_test_playthrough_save/"
                          "perso.sav", &raw, &raw_len) != 0) {
                printf("FAIL: menu Save wrote no PERSO.SAV\n");
                failures++;
            } else {
                CHECK(raw_len == DK_PERSO_SIZE);
                CHECK(dk_save_verify(raw));
                dk_save_decode(raw);
                CHECK(raw[0] == 0); /* byte0: not the Y scancode */
                CHECK(raw[1] == 0x10);
                CHECK((raw[2] | (raw[3] << 8)) == 1);
                free(raw);
            }
            drak_script_clear();
            free(st);
        }
    }

    /* --- Test 8: stick-only movement/turn/spell.
     * A calibrated scripted stick, scheduled by pump count
     *, drives the same sequence the arrow keys and
     * mouse drive in run_playthrough steps 2-6, with the same
     * exact expectations: walk dx +16/dy 0 over 30 frames
     * (the blocked-road pushback cycle), turn +20 heading
     * over 10 frames, then MALIKA select (button 1), spell
     * step (button 2) and cast (button 1, MP 16 -> 13).
     * Exceptions, both original/port facts rather than test
     * shortcuts: leaving the 0d1e interior loop is
     * Return-only in the original (11dc:010c), so each click
     * phase keeps its scheduled Return; and the pointer is
     * positioned directly in state before each click phase
     * because the port has no engine pointer step from
     * dir_bits (the original timer handler stepped it; the
     * creator's step is implemented, the engine's is not --
     * flagged for the coordinator), so stick axes cannot
     * place the engine pointer.  Calibration is stored
     * through the platform API as the launcher stores it and
     * cleared afterwards (process state). */
    {
        dk_engine_state_t *st = fresh_state(engine_bin, perso,
                                            game_dir);
        if (!st) {
            printf("FAIL: stickflow fresh_state failed\n");
            failures++;
        } else {
            const drak_joystick_calibration_t cal = {
                -30000, -28000, 0, 0, 30000, 28000
            };
            drak_joystick_calibration_t got;
            int x0, y0, h0, x1;

            drak_script_clear();
            CHECK(drak_joystick_set_calibration(NULL));
            CHECK(drak_joystick_set_calibration(&cal));
            CHECK(drak_joystick_get_calibration(&got) &&
                  memcmp(&got, &cal, sizeof(cal)) == 0);
            CHECK(st->save_globals.x == 5803);
            CHECK(st->save_globals.y == 10015);
            CHECK(st->save_globals.heading == 194);

            /* Exit the interior loop (Return exception). */
            press_return();
            (void)dk_engine_run_frames(st, 1);
            CHECK((dg16(st, 0x030A) & 0x10u) == 0);

            /* Inside the deadzone the calibrated stick is
             * centred: no dir bits, no movement or turn. */
            x0 = (int)st->save_globals.x;
            y0 = (int)st->save_globals.y;
            h0 = (int)st->save_globals.heading;
            CHECK(drak_script_set_joystick_delayed(1, 1, 1000,
                                                   1000, 0));
            (void)dk_engine_run_frames(st, 3);
            CHECK((int)st->save_globals.x == x0);
            CHECK((int)st->save_globals.y == y0);
            CHECK((int)st->save_globals.heading == h0);
            CHECK(st->pointer_state.dir_bits == 0);
            CHECK(st->pointer_state.buttons_b == 0);

            /* Walk forward 30 frames, axis up held from the
             * scheduled press: same blocked-road cycle as
             * arrow UP (dx +16, dy 0).  The scheduled centred
             * release then stops movement on its frame. */
            x0 = (int)st->save_globals.x;
            y0 = (int)st->save_globals.y;
            CHECK(drak_script_set_joystick_delayed(1, 1, 0,
                                                   -28000, 0));
            (void)dk_engine_run_frames(st, 30);
            CHECK((int)st->save_globals.x - x0 == 16);
            CHECK((int)st->save_globals.y - y0 == 0);
            CHECK(st->pointer_state.dir_bits == 1);
            x1 = (int)st->save_globals.x;
            CHECK(drak_script_set_joystick_delayed(1, 1, 0, 0,
                                                   0));
            (void)dk_engine_run_frames(st, 1);
            CHECK((int)st->save_globals.x == x1);
            CHECK(st->pointer_state.dir_bits == 0);
            CHECK(st->pointer_state.buttons_b == 0);

            /* Turn right 10 frames, axis right held: +2/frame
             * to heading 214, trig recomputed, as arrow RIGHT.
             * The scheduled release stops the turn. */
            h0 = (int)st->save_globals.heading;
            CHECK(drak_script_set_joystick_delayed(1, 1, 30000,
                                                   0, 0));
            (void)dk_engine_run_frames(st, 10);
            CHECK((int)st->save_globals.heading - h0 == 20);
            CHECK(st->save_globals.heading == 214);
            CHECK(st->save_globals.cos_heading == -14054);
            CHECK(st->save_globals.neg_sin_heading == 8422);
            CHECK(st->pointer_state.dir_bits == 8);
            CHECK(drak_script_set_joystick_delayed(1, 1, 0, 0,
                                                   0));
            (void)dk_engine_run_frames(st, 1);
            CHECK(st->save_globals.heading == 214);
            CHECK(st->pointer_state.dir_bits == 0);

            /* Select MALIKA and leave weapon mode: stick
             * button 1 (buttons_b 1, the mouse-right value) on
             * her spell-bar row, scheduled press/release with
             * the mouse choreography's pump delays. */
            CHECK(st->party_records[2].effect_flags ==
                  0x08000016u);
            CHECK(st->current_char_index == 0);
            st->pointer_state.ptr_x = 40;
            st->pointer_state.ptr_y = 173;
            CHECK(drak_script_set_joystick_delayed(1, 1, 0, 0,
                                                   2));
            CHECK(drak_script_set_joystick_delayed(3, 1, 0, 0,
                                                   0));
            ev_key(DRAK_EVENT_KEY_DOWN, DRAK_KEY_RETURN, 7);
            ev_key(DRAK_EVENT_KEY_UP, DRAK_KEY_RETURN, 10);
            (void)dk_engine_run_frames(st, 4);
            CHECK(st->party_records[2].effect_flags ==
                  0x08000006u);
            CHECK(st->current_char_index == 2);
            CHECK(st->party_records[2].unk_54[1] == 1);
            CHECK(st->party_records[2].unk_54[0] == 32);

            /* Step the spell bar: stick button 2 (buttons_b 2,
             * the mouse-left value) steps 1 -> 3. */
            st->pointer_state.ptr_x = 40;
            st->pointer_state.ptr_y = 173;
            CHECK(drak_script_set_joystick_delayed(1, 1, 0, 0,
                                                   1));
            CHECK(drak_script_set_joystick_delayed(3, 1, 0, 0,
                                                   0));
            ev_key(DRAK_EVENT_KEY_DOWN, DRAK_KEY_RETURN, 7);
            ev_key(DRAK_EVENT_KEY_UP, DRAK_KEY_RETURN, 10);
            (void)dk_engine_run_frames(st, 4);
            CHECK(st->party_records[2].unk_54[1] == 3);
            CHECK(st->party_records[2].unk_39 == 0x14);

            /* Cast: stick button 1 in the play area spends
             * spell 3's 3 MP. */
            CHECK(st->party_records[2].mp_cur == 16);
            st->pointer_state.ptr_x = 160;
            st->pointer_state.ptr_y = 60;
            CHECK(drak_script_set_joystick_delayed(1, 1, 0, 0,
                                                   2));
            CHECK(drak_script_set_joystick_delayed(6, 1, 0, 0,
                                                   0));
            ev_key(DRAK_EVENT_KEY_DOWN, DRAK_KEY_RETURN, 9);
            ev_key(DRAK_EVENT_KEY_UP, DRAK_KEY_RETURN, 12);
            (void)dk_engine_run_frames(st, 4);
            CHECK(st->party_records[2].mp_cur == 13);
            CHECK(st->party_records[2].unk_54[1] == 3);
            CHECK(st->pointer_state.buttons_b == 0);
            CHECK(st->pointer_state.dir_bits == 0);

            drak_script_clear();
            CHECK(drak_joystick_set_calibration(NULL));
            free(st);
        }
    }

    if (failures == 0)
        printf("test_engine_playthrough: all checks passed\n");
    else
        printf("test_engine_playthrough: %d FAILURES\n", failures);
    return failures ? 1 : 0;
}
