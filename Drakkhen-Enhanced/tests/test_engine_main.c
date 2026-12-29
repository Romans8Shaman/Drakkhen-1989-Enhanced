/* test_engine_main.c -- tests for the main subsystem (Wave 2b).
 *
 * Usage:
 *   test_engine_main [engine_bin] [perso_sav] [game_dir]
 *
 *   engine_bin the decoded engine image (default
 *               unpacked/DRAKM.01.bin)
 *   perso_sav a PERSO.SAV to load (default
 *               tests/data/PERSO.SAV -- the user's save:
 *               party NIKKY/ROMUALD/MALIKA/WILLOW, zone 2 Earth,
 *               start (5803, 10015), heading 194)
 *   game_dir the game files (default Drakkhen/game)
 *
 * Four tests:
 *   1. Frame order: the 1180 dispatcher, called directly, must
 *      run its ticks in the original's exact order (the 32-tick
 *      015c/055b pair fires when the 0x02FE counter is a multiple
 *      of 32), and a second call must skip that pair.  (Wave 3:
 *      dk_engine_frame now mirrors the original's 0ff8 top loop,
 *      which does not call 1180 -- it runs inside 0d1e/1448 in
 *      the original -- so the order is checked on the dispatcher
 *      itself.)
 *   2. Input pump: the AZERTY scancode translation, the
 *      buttons_b level bitmask (Wave 3: left/Space = 1,
 *      right/'q' = 2, held while down; buttons_a keeps the
 *      2 -> 1 degrade), and no-event stability.
 *   3. Headless run: load the save, write the 0-frame control
 *      save, run 16 frames (exiting the 0d1e interior loop with
 *      a scripted Return, as a player would), write the save
 *      back, and compare byte-for-byte -- control vs original
 *      against the load-time set, frames vs control against the
 *      frame-advance set.  Anything outside either set is a
 *      regression.
 *   4. Headless auto-input: the same 16-frame run
 *      with no manually scripted Return (the pump's auto-input
 *      leaves the 0d1e wait), the 0ff8 top loop counting
 *      toward a frame cap, and the input-wait watchdog abort.
 *   5. Zones 4/5 full load: 1205/13d8 for the last
 *      two 0-based zones (NPC walk, shape/NPC/background blobs,
 *      party initialisation, deterministic reload, unload
 *      slot clearing).
 *   6. Zone-loader failures: missing game directory,
 *      invalid zone, and allocation-failure injection for the
 *      6754 scratch and portrait buffers -- deterministic
 *      degraded state, then recovery.
 *   7. Blob-slot retention: the one-time +1 registry
 *      slot after the first zone-0 load/unload is the lazily
 *      adopted 35000-byte monster heap, retained by 13d8 as in
 *      the original; 1055:1190 teardown clears its slots and
 *      re-adoption works.
 *   8. Credits dragons: the real 1055:12b9 intro
 *      over a zeroed framebuffer must bake all four dragons
 *      into the unk_6766 backup (signed 0x048E base pairs).
 */

#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "drakkhen/platform.h"
#include "drakkhen/rng.h"
#include "drakkhen/save.h"
#include "drakkhen/script_input.h"
#include "engine_state.h"
#include "main.h"
#include "launcher_calibration.h"
#include "screens/screens.h"
#include "scripts/scripts.h"
#include "world/world.h"

#if defined(__has_include)
# if __has_include("drakkhen/qol_settings.h")
#  define DK_TEST_HAVE_QOL_PANELS 1
# endif
#endif

#define DRAKKHEN_DEFAULT_ENGINE_BIN "unpacked/DRAKM.01.bin"
#define DRAKKHEN_DEFAULT_PERSO "tests/data/PERSO.SAV"
#define DRAKKHEN_DEFAULT_GAME_DIR "Drakkhen/game"
#define DRAKKHEN_TEST_SAVE_OUT "drakkhen_test_main_out.sav"
#define DRAKKHEN_TEST_SAVE_CONTROL "drakkhen_test_main_ctrl.sav"

static int failures = 0;

#define CHECK(cond)                                                       \
    do {                                                                  \
        if (!(cond)) {                                                    \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);        \
            failures++;                                                   \
        }                                                                 \
    } while (0)

static uint8_t *read_file(const char *path, size_t *len_out)
{
    FILE *f = fopen(path, "rb");
    uint8_t *buf;
    size_t len, n;
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    len = (size_t)ftell(f);
    fseek(f, 0, SEEK_SET);
    buf = (uint8_t *)malloc(len ? len : 1);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    n = fread(buf, 1, len, f);
    fclose(f);
    if (n != len) {
        free(buf);
        return NULL;
    }
    *len_out = len;
    return buf;
}

/* Extreme-argument hardening: word-truncated interpolation,
 * palette bounds, zone/area clamps.  None of these may overflow,
 * divide by zero, or read outside the state image. */
static void test_extreme_args(dk_engine_state_t *st)
{
    uint8_t pal[768];
    uint8_t out[768];
    memset(pal, 0x40, sizeof(pal));
    memset(out, 0, sizeof(out));
    CHECK(dk_eng_FUN_2998_0216(0, 1, 1, 65536) == 0);
    CHECK(dk_eng_FUN_2998_0216(10, 20, 1, 2) == 15);
    (void)dk_eng_FUN_2998_0216(-2147483647 - 1, 2147483647, 1, 1);
    dk_eng_FUN_2998_0234(st, 0x123, 0x456, 2147483647, 0x3F);
    dk_eng_FUN_2998_0316(pal, out, 2147483647, 1, 0, 1, 17);
    dk_eng_FUN_2998_0316(pal, out, 0, 2147483647, 0, 1, 17);
    dk_eng_FUN_2998_0316(pal, out, -1, 1, 0, 1, 17);
    /* start + count past the 256-colour palette read
     * past the source; only the in-palette part transforms. */
    memset(out, 0xEE, sizeof(out));
    dk_eng_FUN_2998_0316(pal, out, 200, 100, 0, 17, 17);
    CHECK(out[55 * 3] == 0x40 && out[56 * 3] == 0xEE);
    /* A sky-buffer step outside its 64 entries wrote
     * into neighbouring DGROUP fields. */
    {
        uint8_t before = ((const uint8_t *)st)[0x4FF6 + 300];
        dk_eng_FUN_2998_0234(st, 0x123, 0x456, 100, 0x3F);
        dk_eng_FUN_2998_0234(st, 0x123, 0x456, -1, 0x3F);
        CHECK(((const uint8_t *)st)[0x4FF6 + 300] == before);
    }
    st->arc_table[0] = 0xFFFFu;
    dk_eng_FUN_1055_0007(st);
    dk_eng_FUN_1055_0007(st);
    st->save_globals.y = -32768;
    st->save_globals.flag_e1 = 0;
    dk_eng_FUN_1055_05ad(st);
    CHECK(st->save_globals.zone == 0);
}

/* ------------------------------------------------------------------ */
/* Test 1: frame order.                                                */
/* ------------------------------------------------------------------ */

static const char *expected_frame1[] = {
    "2435:030f", "1055:015c", "2435:055b", "1c82:146c", "1c82:18cd",
    "170e:1f77", "1564:0db0", "1f9d:2280", "1564:02be", "1f9d:2c0e",
    "170e:1aca", "1c82:189e", "1b20:15a0", "261b:000f", "1564:193a",
    "2435:1d31",
};

static const char *expected_frame2[] = {
    "2435:030f", "1c82:146c", "1c82:18cd", "170e:1f77", "1564:0db0",
    "1f9d:2280", "1564:02be", "1f9d:2c0e", "170e:1aca", "1c82:189e",
    "1b20:15a0", "261b:000f", "1564:193a", "2435:1d31",
};

static void check_order(const char *label, const char **expected,
                        int expected_n)
{
    const char **names = NULL;
    int n = dk_engine_frame_order(&names);
    int i;
    CHECK(n == expected_n);
    if (n != expected_n) {
        printf("  %s: got %d entries, expected %d\n", label, n,
               expected_n);
        for (i = 0; i < n; i++)
            printf("    [%d] %s\n", i, names[i]);
        return;
    }
    for (i = 0; i < n; i++) {
        if (strcmp(names[i], expected[i]) != 0) {
            printf("FAIL %s: entry %d is '%s', expected '%s'\n",
                   label, i, names[i], expected[i]);
            failures++;
        }
    }
}

static void test_frame_order(dk_engine_state_t *st)
{
    int zone;
    printf("frame-order test\n");
    dk_engine_clear_quit();
    dk_lcg_reset();
    zone = (int)st->save_globals.zone;
    /* The 182f/14d9 prefix (filename table, font, monster pool)
     * -- without it 1205 loads no zone data at all. */
    dk_engine_resume_init(st);
    dk_eng_FUN_1055_0f1e(st);
    dk_eng_FUN_13ad_1205(st, zone);
    st->unk_6984 = 0;
    /* The 0x02FE counter is save_globals.unk_fe[0..1]; start it
     * at 0 so the first frame fires the 32-tick pair. */
    st->save_globals.unk_fe[0] = 0;
    st->save_globals.unk_fe[1] = 0;
    /* Wave 3: dk_engine_frame() now mirrors the original's 0ff8
     * top loop, which does NOT call the 1180 dispatcher (it runs
     * inside 0d1e/1448 in the original), so the 1180 order is
     * checked by calling the dispatcher directly -- the order log
     * is a property of 1180 itself, and this keeps the unit check
     * exact instead of smuggling a 1180 call into every frame. */
    dk_engine_reset_frame_order();
    dk_eng_FUN_13ad_1180(st);
    check_order("frame 1", expected_frame1,
                (int)(sizeof(expected_frame1) /
                      sizeof(expected_frame1[0])));
    dk_engine_reset_frame_order();
    dk_eng_FUN_13ad_1180(st);
    check_order("frame 2", expected_frame2,
                (int)(sizeof(expected_frame2) /
                      sizeof(expected_frame2[0])));
    CHECK(dk_engine_run_frames(st, 0) == 0);
}

/* Copy-protection gate (1e21:1149) reachability.
 * The gate is reachable (182f/1180/1055:0395) but the prompt
 * and DATAEXT readers are dead in the Steam build (0xEB skip
 * over the prompt's only call site).  Drive the gate through
 * 1055:0395's nibble-2 tick: flag set, counter increments
 * only below 0x4C1 and caps there, high word untouched, and
 * a nonzero high word disables it entirely.  State restored
 * afterwards. */
static void test_copyprotect_gate(dk_engine_state_t *st)
{
    uint16_t saved_flag = st->copyprotect_flag;
    uint16_t saved_counter = st->copyprotect_counter;
    uint16_t saved_hi = st->copyprotect_counter_hi;
    uint16_t saved_fe;
    uint16_t saved_030a;
    int i;
    printf("copyprotect-gate test\n");
    memcpy(&saved_fe, st->save_globals.unk_fe, 2);
    memcpy(&saved_030a, (uint8_t *)st + 0x030A, 2);
    /* 0x030A bit 0x10 keeps 0395 off the 11dc ticks. */
    {
        uint16_t v = (uint16_t)(saved_030a | 0x10u);
        memcpy((uint8_t *)st + 0x030A, &v, 2);
    }
    st->copyprotect_flag = 0;
    st->copyprotect_counter = 0;
    st->copyprotect_counter_hi = 0;
    for (i = 0; i < 3; i++) {
        uint16_t fe = 2; /* nibble 2 -> gate tick */
        memcpy(st->save_globals.unk_fe, &fe, 2);
        (void)dk_eng_FUN_1055_0395(st);
    }
    CHECK(st->copyprotect_flag == 1);
    CHECK(st->copyprotect_counter == 3);
    CHECK(st->copyprotect_counter_hi == 0);
    /* Cap: at 0x4C1 the gate stops (and never prompts). */
    st->copyprotect_counter = 0x4C0;
    for (i = 0; i < 3; i++) {
        uint16_t fe = 2;
        memcpy(st->save_globals.unk_fe, &fe, 2);
        (void)dk_eng_FUN_1055_0395(st);
    }
    CHECK(st->copyprotect_counter == 0x4C1);
    CHECK(st->copyprotect_counter_hi == 0);
    /* Nonzero high word: gate is inert, flag untouched. */
    st->copyprotect_flag = 0;
    st->copyprotect_counter = 0;
    st->copyprotect_counter_hi = 1;
    {
        uint16_t fe = 2;
        memcpy(st->save_globals.unk_fe, &fe, 2);
        (void)dk_eng_FUN_1055_0395(st);
    }
    CHECK(st->copyprotect_flag == 0);
    CHECK(st->copyprotect_counter == 0);
    CHECK(st->copyprotect_counter_hi == 1);
    st->copyprotect_flag = saved_flag;
    st->copyprotect_counter = saved_counter;
    st->copyprotect_counter_hi = saved_hi;
    memcpy(st->save_globals.unk_fe, &saved_fe, 2);
    memcpy((uint8_t *)st + 0x030A, &saved_030a, 2);
}

/* ------------------------------------------------------------------ */
/* Test 2: input pump.                                                 */
/* ------------------------------------------------------------------ */

static void test_input_pump(dk_engine_state_t *st)
{
    printf("input-pump test\n");
    /* AZERTY translation (the creator's table verbatim): 'a' is
     * where QWERTY 'q' is (0x10), 'z' is 0x11, 'q' is 0x1E. */
    CHECK(dk_engine_key_to_scancode('a') == 0x10);
    CHECK(dk_engine_key_to_scancode('z') == 0x11);
    CHECK(dk_engine_key_to_scancode('q') == 0x1E);
    CHECK(dk_engine_key_to_scancode('1') == 0x02);
    CHECK(dk_engine_key_to_scancode('0') == 0x0B);
    CHECK(dk_engine_key_to_scancode('-') == 0x0D);
    CHECK(dk_engine_key_to_scancode(DRAK_KEY_ESCAPE) == 0x01);
    CHECK(dk_engine_key_to_scancode(DRAK_KEY_RETURN) == 0x1C);
    CHECK(dk_engine_key_to_scancode(DRAK_KEY_SPACE) == 0x39);
    CHECK(dk_engine_key_to_scancode(DRAK_KEY_F9) == 0x43);
    CHECK(dk_engine_key_to_scancode(DRAK_KEY_F1) == 0x3B);
    /* Extended keys use their Set-1 scancodes (arrows
     * previously returned 0 and latched dir_bits forever;
     * Insert/Delete button keys were dead). */
    CHECK(dk_engine_key_to_scancode(DRAK_KEY_UP) == 0x48);
    CHECK(dk_engine_key_to_scancode(DRAK_KEY_DOWN) == 0x50);
    CHECK(dk_engine_key_to_scancode(DRAK_KEY_LEFT) == 0x4B);
    CHECK(dk_engine_key_to_scancode(DRAK_KEY_RIGHT) == 0x4D);
    CHECK(dk_engine_key_to_scancode(DRAK_KEY_INSERT) == 0x52);
    CHECK(dk_engine_key_to_scancode(DRAK_KEY_DELETE) == 0x53);
    CHECK(dk_engine_key_to_scancode(DRAK_KEY_TAB) == 0x0F);

    /* Click model (Wave 3 rewrite, 2026-11-28): buttons_b is a
     * LEVEL bitmask, not the old 2-then-1 transient.  Decoded
     * from the DGROUP key table (0x3D87) and the keyboard ISR
     * (2b27:0093): Space/Z/Delete set bit 0 (value 1) and
     * A/Insert set bit 1 (value 2) while held, and the mouse
     * maps the same way (left = 1, right/middle = 2).  Every
     * consumer reads the two values as two different buttons
     * (dispatcher: 1 = act/open, 2 = select/step; spell bar:
     * 1 = toggle weapon, 2 = step spell; cast: 1 = cast,
     * 2 = move-to; character screen: 1 = exit, 2 = load), so
     * the old model made one click hit both branches in turn.
     * buttons_a keeps the creator's 2-then-1 degrade.  The
     * checks below drive the pump with scripted events (the
     * stub build's drak_poll_event returns nothing on its
     * own). */
    drak_script_clear();
    memset(&st->pointer_state, 0, sizeof(st->pointer_state));
    st->pointer_state.last_scancode = 0x1C;
    st->pointer_state.ptr_x = 100;
    st->pointer_state.ptr_y = 50;
    /* No event: the pump leaves the state alone. */
    dk_input_pump(st);
    CHECK(st->pointer_state.buttons_a == 0);
    CHECK(st->pointer_state.buttons_b == 0);
    CHECK(st->pointer_state.last_scancode == 0x1C);
    CHECK(st->pointer_state.ptr_x == 100);
    CHECK(st->pointer_state.ptr_y == 50);
    CHECK(st->pointer_state.dir_bits == 0);
    /* buttons_a still degrades 2 -> 1 (direct write, as the
     * creator's just-clicked semantics). */
    st->pointer_state.buttons_a = 2;
    dk_input_pump(st);
    CHECK(st->pointer_state.buttons_a == 1);
    dk_input_pump(st);
    CHECK(st->pointer_state.buttons_a == 1);
    /* Right mouse down (button 3) -> buttons_b == 1 (original
     * mouse table 0x3CF6: left->2, right->1), held across pumps. */
    {
        drak_event ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = DRAK_EVENT_MOUSE_BUTTON;
        ev.mouse_button = 3;
        ev.mouse_pressed = 1;
        ev.mouse_x = 100;
        ev.mouse_y = 50;
        CHECK(drak_script_inject(&ev));
    }
    dk_input_pump(st);
    CHECK(st->pointer_state.buttons_b == 1);
    dk_input_pump(st);
    CHECK(st->pointer_state.buttons_b == 1);
    /* Right mouse up -> 0. */
    {
        drak_event ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = DRAK_EVENT_MOUSE_BUTTON;
        ev.mouse_button = 3;
        ev.mouse_pressed = 0;
        ev.mouse_x = 100;
        ev.mouse_y = 50;
        CHECK(drak_script_inject(&ev));
    }
    dk_input_pump(st);
    CHECK(st->pointer_state.buttons_b == 0);
    /* Left mouse down -> buttons_b == 2 and buttons_a == 2;
     * the next pump degrades buttons_a to 1, buttons_b stays. */
    {
        drak_event ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = DRAK_EVENT_MOUSE_BUTTON;
        ev.mouse_button = 1;
        ev.mouse_pressed = 1;
        ev.mouse_x = 100;
        ev.mouse_y = 50;
        CHECK(drak_script_inject(&ev));
    }
    dk_input_pump(st);
    CHECK(st->pointer_state.buttons_b == 2);
    CHECK(st->pointer_state.buttons_a == 2);
    dk_input_pump(st);
    CHECK(st->pointer_state.buttons_a == 1);
    CHECK(st->pointer_state.buttons_b == 2);
    {
        drak_event ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = DRAK_EVENT_MOUSE_BUTTON;
        ev.mouse_button = 1;
        ev.mouse_pressed = 0;
        ev.mouse_x = 100;
        ev.mouse_y = 50;
        CHECK(drak_script_inject(&ev));
    }
    dk_input_pump(st);
    CHECK(st->pointer_state.buttons_b == 0);
    /* Space (keyboard button 1) -> buttons_b == 1 while held. */
    {
        drak_event ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = DRAK_EVENT_KEY_DOWN;
        ev.key = DRAK_KEY_SPACE;
        CHECK(drak_script_inject(&ev));
    }
    dk_input_pump(st);
    CHECK(st->pointer_state.buttons_b == 1);
    CHECK(st->pointer_state.last_scancode == 0x39);
    dk_input_pump(st);
    CHECK(st->pointer_state.buttons_b == 1);
    {
        drak_event ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = DRAK_EVENT_KEY_UP;
        ev.key = DRAK_KEY_SPACE;
        CHECK(drak_script_inject(&ev));
    }
    dk_input_pump(st);
    CHECK(st->pointer_state.buttons_b == 0);
    CHECK(st->pointer_state.last_scancode == 0);
    /* A held button whose release never arrives as an event
     * (here the script is cleared mid-hold) must not stick:
     * buttons_b is derived from held state each pump. */
    {
        drak_event ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = DRAK_EVENT_KEY_DOWN;
        ev.key = DRAK_KEY_SPACE;
        CHECK(drak_script_inject(&ev));
    }
    dk_input_pump(st);
    CHECK(st->pointer_state.buttons_b == 1);
    drak_script_clear();
    dk_input_pump(st);
    CHECK(st->pointer_state.buttons_b == 0);
    st->pointer_state.last_scancode = 0;
    /* Forcing the speaker selects the platform speaker driver,
     * not just the engine sound_mode (speaker banks handed to
     * the AdLib parser were rejected and stayed silent). */
    if (drak_sound_init() == 0) {
        dk_engine_set_force_speaker(1);
        CHECK(drak_sound_driver() == DRAK_SOUND_SPEAKER);
        dk_engine_set_force_speaker(0);
        CHECK(drak_sound_driver() == DRAK_SOUND_ADLIB);
        drak_sound_shutdown();
    }
    /* 'q' is the AZERTY button-2 key (hardware scancode 0x1E,
     * the QWERTY 'a' position) -> buttons_b == 2 while held. */
    {
        drak_event ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = DRAK_EVENT_KEY_DOWN;
        ev.key = 'q';
        CHECK(drak_script_inject(&ev));
    }
    dk_input_pump(st);
    CHECK(st->pointer_state.buttons_b == 2);
    CHECK(st->pointer_state.last_scancode == 0x1E);
    {
        drak_event ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = DRAK_EVENT_KEY_UP;
        ev.key = 'q';
        CHECK(drak_script_inject(&ev));
    }
    dk_input_pump(st);
    CHECK(st->pointer_state.buttons_b == 0);
    /* Arrow hold/release: dir bit follows held state
     * and clears on release instead of latching. */
    {
        drak_event ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = DRAK_EVENT_KEY_DOWN;
        ev.key = DRAK_KEY_UP;
        CHECK(drak_script_inject(&ev));
    }
    dk_input_pump(st);
    CHECK((st->pointer_state.dir_bits & DK_DIR_UP) != 0);
    CHECK(st->pointer_state.last_scancode == 0x48);
    dk_input_pump(st);
    CHECK((st->pointer_state.dir_bits & DK_DIR_UP) != 0);
    {
        drak_event ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = DRAK_EVENT_KEY_UP;
        ev.key = DRAK_KEY_UP;
        CHECK(drak_script_inject(&ev));
    }
    dk_input_pump(st);
    CHECK((st->pointer_state.dir_bits & DK_DIR_UP) == 0);
    /* Insert/Delete are live button keys; W+Space release
     * re-derives from the W position still held. */
    {
        drak_event ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = DRAK_EVENT_KEY_DOWN;
        ev.key = DRAK_KEY_INSERT;
        CHECK(drak_script_inject(&ev));
    }
    dk_input_pump(st);
    CHECK(st->pointer_state.buttons_b == 2);
    {
        drak_event ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = DRAK_EVENT_KEY_UP;
        ev.key = DRAK_KEY_INSERT;
        CHECK(drak_script_inject(&ev));
        ev.type = DRAK_EVENT_KEY_DOWN;
        ev.key = 'w';
        CHECK(drak_script_inject(&ev));
        ev.key = DRAK_KEY_SPACE;
        CHECK(drak_script_inject(&ev));
    }
    dk_input_pump(st);
    CHECK(st->pointer_state.buttons_b == 1);
    {
        drak_event ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = DRAK_EVENT_KEY_UP;
        ev.key = DRAK_KEY_SPACE;
        CHECK(drak_script_inject(&ev));
    }
    dk_input_pump(st);
    CHECK(st->pointer_state.buttons_b == 1);
    {
        drak_event ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = DRAK_EVENT_KEY_UP;
        ev.key = 'w';
        CHECK(drak_script_inject(&ev));
    }
    dk_input_pump(st);
    CHECK(st->pointer_state.buttons_b == 0);
    /* Scripted key tap: press delivered by the next
     * pump, release by the pump after -- a wait loop sees the
     * press, and no held key leaks into the following frame. */
    CHECK(drak_script_inject_key_tap(DRAK_KEY_RETURN));
    dk_input_pump(st);
    CHECK(st->pointer_state.last_scancode == 0x1C);
    dk_input_pump(st);
    CHECK(st->pointer_state.last_scancode == 0);
    drak_script_clear();

    /* Timer pointer step + diagonals: scripted pumps
     * advance one virtual 54.623 Hz tick each.  Arrow-right
     * held steps the pointer (accel: 10th step x2); Home is
     * dir 5 and steps diagonally; release stops stepping. */
    memset(&st->pointer_state, 0, sizeof(st->pointer_state));
    st->pointer_state.ptr_x = 100;
    st->pointer_state.ptr_y = 100;
    drak_script_set_key(DRAK_KEY_RIGHT, 1);
    dk_input_pump(st);
    CHECK(st->pointer_state.dir_bits == DK_DIR_RIGHT);
    CHECK(st->pointer_state.ptr_x == 101);
    {
        int i;
        for (i = 0; i < 9; i++)
            dk_input_pump(st);
    }
    CHECK(st->pointer_state.ptr_x == 111);
    /* Keep scripted input active across the release pump (a
     * held 'z' has no dir bit) so the accel reset is a
     * deterministic virtual tick, not real-clock dependent. */
    drak_script_set_key('z', 1);
    drak_script_set_key(DRAK_KEY_RIGHT, 0);
    dk_input_pump(st);
    CHECK(st->pointer_state.ptr_x == 111);
    drak_script_set_key('z', 0);
    drak_script_set_key(DRAK_KEY_HOME, 1);
    dk_input_pump(st);
    CHECK(st->pointer_state.dir_bits ==
          (DK_DIR_UP | DK_DIR_LEFT));
    CHECK(st->pointer_state.ptr_x == 110 &&
          st->pointer_state.ptr_y == 99);
    drak_script_clear();
    dk_input_pump(st);
    CHECK(st->pointer_state.dir_bits == 0);

    /* Launcher calibration pump scheduling: a press
     * scheduled at pump 1 and release at pump 2 complete one
     * position in exactly two pumps; ESC cancels. */
    {
        int cx = 0, cy = 0;
        drak_script_clear();
        CHECK(drak_script_set_joystick_delayed(1, 1, -20000,
                                               -20000, 1));
        CHECK(drak_script_set_joystick_delayed(2, 1, -20000,
                                               -20000, 0));
        CHECK(dk_launcher_calibration_wait_position(
                  "upper-left", &cx, &cy) == 1);
        CHECK(cx == -20000 && cy == -20000);
        CHECK(drak_script_pump_count() == 2);
        drak_script_clear();
        {
            drak_event ev;
            memset(&ev, 0, sizeof(ev));
            ev.type = DRAK_EVENT_KEY_DOWN;
            ev.key = DRAK_KEY_ESCAPE;
            CHECK(drak_script_inject_delayed(&ev, 1));
        }
        CHECK(dk_launcher_calibration_wait_position(
                  "centre", &cx, &cy) == 0);
        drak_script_clear();
    }
}

/* ------------------------------------------------------------------ */
/* Test 3: headless run + save round-trip (0-frame control method).    */
/* ------------------------------------------------------------------ */

/* Wave 3 rewrite (2026-11-28): the old whitelist was measured
 * against the wrong frame composition (1180 called every frame)
 * and the wrong DGROUP base, so its attributions were stale
 * (byte0 "0x8E", "stale by 10" sprite positions, "stale heading
 * trig" -- all measured with the DGROUP image shifted by the
 * 0x2A00 MZ header).  The test now compares in two stages, both
 * measured 2026-11-28 and deterministic across runs (identical
 * md5 over three runs):
 *
 *   stage A: 0-frame control -- load + resume_init + 0f1e + 1205
 *     + write, no frames.  48 bytes differ from the original
 *     save; they are the loader/zone-load effects, pinned by
 *     in_control_set().
 *   stage B: 16 frames after a scripted Return (which exits the
 *     0d1e interior loop the save's 030a bit 0x10 puts the game
 *     in).  68 bytes differ from the control; they are the frame
 *     advances, pinned by in_frame_advance_set().  (
 *     2026-11-28: was 68 with unk_6984 = 0; with the corrected
 *     resumed value 6984 = 1 the 1180 tick skips the
 *     script-refresh block, so NIKKY's +0x3A redeploy marker
 *     (save offset 0x3E) is no longer cleared by the frames --
 *     it is in the control diff but not in the stage-B diff,
 *     which alone would make the total 67; but unk_e4[5]
 *     (+0x0D) is now set too, 0x00->0x05 -- the shape loader
 *     29f7:05fc writes shape[0] there during the view scan as
 *     the party moves, now that shape data loads -- so the
 *     total is 68.  Both totals are CHECKed below, not just
 *     commented: the control total is 48 (05ad fix)
 *     and the frame-advance total is 68.)
 *
 * Party record i starts at 0x004 + i*0x19A; the save globals at
 * 0x66C.  All offsets are decoded PERSO.SAV offsets. */

/* Stage A: load-time bytes (0f1e/1205 + loader fixups).  Measured:
 * per member +0x39..0x3B (0x11, 0x1E, 0x10 -- record fixup) and
 * +0x60..0x63 (runtime_ptr, the DGROUP far pointer); members 2
 * and 3 sprite_x +0x24 (0x8C->0x96, 0xC8->0xD2 -- the redeploy
 * corrects the save's stale-by-10 values); globals flag_dd
 * (+0x01, 0xFF->0x96) and flag_e1 (+0x05, 0xFF->0x02, the 05ad
 * zone selection for y = 10015 -> zone 2), unk_e4 (+0x08..0x0B
 * = 66 25 01 FF, +0x0C = 06, +0x0E = 0x96 -- the 05ad/0633
 * zone-load recompute), the heading trig (+0x10..0x13, cos -16364 /
 * -sin 803, recomputed by 0f1e), 030a's high byte (+0x2F,
 * 0x00->0x10 -- 0633 sets bit 0x1000), unk_30b +0x30 (0x02,
 * the building kind) and +0x3C (0x1A).
 * (the 0633 swap fix -- +0x32 is the
 * building SPEECH (0x00 for the start building, matching the
 * save, so no diff), and +0x34 is the building TYPE (0xFF,
 * the type-table value for kind 2 in Earth, differing from
 * the save's 0x00).  Before the fix the two were swapped, so
 * +0x32 differed (0xFF) and +0x34 did not; the control total
 * is still 47 either way.)  (05ad fix:
 * unk_e4[3] is now 0xFF and unk_e4[4] is table[0x37E] = 6 at
 * the start position (main.c 05ad comment), so +0x0C differs
 * too and the control total is 48, not 47.) */
static int in_control_set(size_t off)
{
    int i;
    size_t base;
    if (off == 0x7C8 || off == 0x7C9)
        return 1; /* the checksum word */
    if (off == 0x66C + 0x01 || off == 0x66C + 0x05)
        return 1; /* flag_dd, flag_e1 */
    if (off >= 0x66C + 0x08 && off <= 0x66C + 0x0B)
        return 1; /* unk_e4[0..3] */
    if (off == 0x66C + 0x0C)
        return 1; /* unk_e4[4] (05ad fix: table[0x37E] = 6) */
    if (off == 0x66C + 0x0E)
        return 1; /* unk_e4[6], the view code */
    if (off >= 0x66C + 0x10 && off <= 0x66C + 0x13)
        return 1; /* cos_heading, neg_sin_heading */
    if (off == 0x66C + 0x2F || off == 0x66C + 0x30 ||
        off == 0x66C + 0x32 || off == 0x66C + 0x34 ||
        off == 0x66C + 0x3C)
        return 1; /* unk_30b tail bytes set by the zone load
                   * (kind/speech/type at +0x30/+0x32/+0x34) */
    for (i = 0; i < 4; i++) {
        base = 0x004 + (size_t)i * 0x19A;
        if (off >= base + 0x39 && off <= base + 0x3B)
            return 1; /* record fixup */
        if (off >= base + 0x60 && off <= base + 0x63)
            return 1; /* runtime_ptr */
        if ((i == 2 || i == 3) && off == base + 0x24)
            return 1; /* sprite_x redeploy (stale by 10) */
    }
    return 0;
}

/* Stage B: frame-advance bytes (16 frames vs the 0-frame
 * control).  Measured: per member the effect_flags high byte
 * (+0x0F, 0x68->0x08 -- the 02be clear in the 1180 tick inside
 * 0d1e), the deployed sprite position (+0x24/+0x25 -- the
 * movers walking toward the 01eb targets), the mover targets
 * (+0x26/+0x27 tgt_x = i*0x28+0x28, +0x28/+0x29 tgt_y = 0xA4 --
 * set by 01eb's 1a02 calls on Return), mover/slot state
 * (+0x2A..0x2C, +0x30/+0x31, +0x3C..0x40 -- written by the 10f5
 * world tick as the sprites move), the combat attack countdown
 * (+0x59, 0x01->0x00 -- the 1c82:16f2 loop), and the runtime_ptr
 * low byte (+0x60 -- re-pointed as the sprite animates);
 * globals clock_tick (+0x20), the 0x02FE counter (+0x22),
 * 030a's low byte (+0x2E, 0x10->0x00 -- the 0d1e exit clears
 * bit 0x10) and the unk_30b counters (+0x3A, +0x3C, +0x3E,
 * +0x4C).  The load-set record bytes +0x3A/+0x3B (0x1E/0x10)
 * are cleared back to 0 by the frame ticks ONLY when
 * unk_6984 = 0 (the 1180 script-refresh block consumes the
 * redeploy markers); with the corrected resumed value
 * unk_6984 = 1 they stay, so NIKKY's +0x3A is not
 * in the stage-B diff and the total is 67, not 68.  The set
 * still whitelists them either way.  (2026-11-28:
 * unk_e4[5] (+0x0D) is now set too, 0x00->0x05 -- the shape
 * loader 29f7:05fc writes shape[0] there during the view
 * scan as the party moves, now that shape data loads; the
 * total is 68, not 67.) */
static int in_frame_advance_set(size_t off)
{
    int i;
    size_t base;
    if (off == 0x7C8 || off == 0x7C9)
        return 1; /* the checksum word */
    if (off == 0x66C + 0x20 || off == 0x66C + 0x22 ||
        off == 0x66C + 0x2E)
        return 1; /* clock_tick, 02fe counter, 030a low byte */
    if (off == 0x66C + 0x0D)
        return 1; /* unk_e4[5] (shape[0] from 29f7:05fc) */
    if (off == 0x66C + 0x3A || off == 0x66C + 0x3C ||
        off == 0x66C + 0x3E || off == 0x66C + 0x4C)
        return 1; /* unk_30b frame counters */
    for (i = 0; i < 4; i++) {
        base = 0x004 + (size_t)i * 0x19A;
        if (off == base + 0x0F)
            return 1; /* effect_flags high byte (02be clear) */
        if (off >= base + 0x24 && off <= base + 0x29)
            return 1; /* sprite pos + mover targets */
        if (off >= base + 0x2A && off <= base + 0x2F)
            return 1; /* mover/slot state incl. +0x2E accumulator
                       * (04b2 re-init is blocked-only,
                       * so the accumulator carries across clear
                       * steps and is nonzero at save time) */
        if (off == base + 0x30 || off == base + 0x31)
            return 1; /* mover/slot state */
        if (off == base + 0x3A || off == base + 0x3B)
            return 1; /* redeploy markers cleared by the ticks */
        if (off >= base + 0x3C && off <= base + 0x40)
            return 1; /* mover/slot state */
        if (off == base + 0x59)
            return 1; /* combat attack countdown */
        if (off == base + 0x60)
            return 1; /* runtime_ptr low byte */
    }
    return 0;
}

static int count_diffs(const uint8_t *a, const uint8_t *b, size_t len,
                       int (*in_set)(size_t), const char *label,
                       int *total_out)
{
    size_t i;
    int diffs = 0, outside = 0;
    for (i = 0; i < len; i++) {
        if (a[i] != b[i]) {
            diffs++;
            if (!in_set(i)) {
                if (outside < 20)
                    printf("  diff outside the %s set at +0x%03llX: "
                           "0x%02X -> 0x%02X\n",
                           label, (unsigned long long)i, a[i], b[i]);
                outside++;
            }
        }
    }
    printf("  %s: %d bytes changed, %d outside the known set\n",
           label, diffs, outside);
    if (total_out)
        *total_out = diffs;
    return outside;
}

static void test_headless_run(dk_engine_state_t *st, const char *perso)
{
    uint8_t *orig = NULL, *ctrl = NULL, *out = NULL;
    size_t orig_len = 0, ctrl_len = 0, out_len = 0;
    int zone, ran;
    int outside_ctrl, outside_frames;

    printf("headless-run test (16 frames)\n");
    dk_engine_clear_quit();
    /* Reset BOTH generators: the frame-order test above draws
     * LFSR rolls (0236's dk_scr_random), and the 16-frame diff
     * is only reproducible from the program-start state of both.
     * (Wave 3: leaving the LFSR advanced changed 6 save bytes
     * -- the +0x3A/+0x3B record bytes and a +0x2D slot byte --
     * through RNG-dependent branches.) */
    dk_lcg_reset();
    dk_lfsr_reset();
    if (dk_engine_load_save_file(st, perso) != 0) {
        printf("FAIL: cannot load save '%s'\n", perso);
        failures++;
        return;
    }
    zone = (int)st->save_globals.zone;
    /* The loader's current_char_ptr must name the
     * party record itself (170e:0006: DGROUP:0x5A2E +
     * idx * 0x19A), not the record's runtime_ptr frame list.
     * The old copy made script actions write into the
     * frame-list table and crashed the sprite draw. */
    CHECK(st->current_char_index < 4);
    CHECK(st->current_char_ptr.offset ==
          (uint16_t)(0x5A2Eu +
                     (unsigned)st->current_char_index * 0x19Au));
    CHECK(st->current_char_ptr.segment == DK_DGROUP_SEG);
    dk_engine_resume_init(st);
    /*  (2026-11-28): the resumed open-world scalars
     * are 14d9's values -- unk_6776 = 0, unk_6984 = 1 (the
     * 1448 prologue's 8/0 apply only during its zone-entry
     * loop; its epilogue restores 0/1).  See main.c and
     * NOTES.md section 11. */
    CHECK(st->unk_6776 == 0);
    CHECK(st->unk_6984 == 1);
    /* Resume_init installs the game palette (139c's
     * garde.6al copy to unk_54f2 + save_loader's game.7AL load);
     * without it sprintf_buf stayed zero and 00fe installed
     * black.  Entry 1 is DAC (53,61,61) after 0f53's +5
     * adjustment, RGB (215,247,247) by bit replication. */
    {
        drak_color pal1;
        drak_get_palette(&pal1, 1, 1);
        CHECK(pal1.r == 215 && pal1.g == 247 && pal1.b == 247);
        CHECK(st->sprintf_buf[3] == 53 && st->sprintf_buf[4] == 61);
    }
    dk_eng_FUN_1055_0f1e(st);
    dk_eng_FUN_13ad_1205(st, zone);
    /* Stage A: the 0-frame control -- write the save before any
     * frame runs.  The loader/zone-load bytes change here and
     * only here. */
    if (dk_engine_write_save_file(st, DRAKKHEN_TEST_SAVE_CONTROL) != 0) {
        printf("FAIL: cannot write save '%s'\n",
               DRAKKHEN_TEST_SAVE_CONTROL);
        failures++;
        return;
    }
    /* Wave 3: the user's save has 030a bit 0x10 set, so the first
     * 0ff8 frame enters the 0d1e interior loop and waits for
     * input, exactly as the original would -- the loop only exits
     * on Return (010c -> 01eb -> 0236, with the party sprites
     * sliding to y = 0xA4 first).  Drive it out the way a player
     * would, with a scripted Return press a few pumps in. */
    {
        drak_event ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = DRAK_EVENT_KEY_DOWN;
        ev.key = DRAK_KEY_RETURN;
        drak_script_inject_delayed(&ev, 3);
        memset(&ev, 0, sizeof(ev));
        ev.type = DRAK_EVENT_KEY_UP;
        ev.key = DRAK_KEY_RETURN;
        drak_script_inject_delayed(&ev, 6);
    }
    /* Stage B: 16 frames, then write the save again. */
    ran = dk_engine_run_frames(st, 16);
    CHECK(ran == 16);
    if (dk_engine_write_save_file(st, DRAKKHEN_TEST_SAVE_OUT) != 0) {
        printf("FAIL: cannot write save '%s'\n",
               DRAKKHEN_TEST_SAVE_OUT);
        failures++;
        return;
    }
    orig = read_file(perso, &orig_len);
    ctrl = read_file(DRAKKHEN_TEST_SAVE_CONTROL, &ctrl_len);
    out = read_file(DRAKKHEN_TEST_SAVE_OUT, &out_len);
    CHECK(orig != NULL && ctrl != NULL && out != NULL);
    if (!orig || !ctrl || !out) {
        free(orig);
        free(ctrl);
        free(out);
        return;
    }
    CHECK(orig_len == DK_PERSO_SIZE);
    CHECK(ctrl_len == DK_PERSO_SIZE);
    CHECK(out_len == DK_PERSO_SIZE);
    if (orig_len != DK_PERSO_SIZE || ctrl_len != DK_PERSO_SIZE ||
        out_len != DK_PERSO_SIZE) {
        free(orig);
        free(ctrl);
        free(out);
        return;
    }
    dk_save_decode(orig);
    dk_save_decode(ctrl);
    dk_save_decode(out);
    {
        int ctrl_total = -1, frame_total = -1;
        outside_ctrl = count_diffs(orig, ctrl, DK_PERSO_SIZE,
                                   in_control_set, "control",
                                   &ctrl_total);
        CHECK(outside_ctrl == 0);
        /* The control total is 48 -- 47 for the
         * load-time set plus unk_e4[4] (+0x0C), set by the 05ad
         * else-binding fix (main.c, " fix": unk_e4[3]
         * = 0xFF, unk_e4[4] = table[0x37E] = 6 at the start
         * position).  Verified by the loader agent's revert
         * probes; pinned here so a future 05ad change shows
         * up as a failure, not a stale comment. */
        CHECK(ctrl_total == 48);
        outside_frames = count_diffs(ctrl, out, DK_PERSO_SIZE,
                                     in_frame_advance_set, "16 frames",
                                     &frame_total);
        CHECK(outside_frames == 0);
        /* The frame-advance total is 85 (was 68 in
         * The 191b:06b2 blocked-only 04b2 fix lets the
         * mover accumulator carry across clear steps, changing
         * the deploy path and 17 more mover-state bytes).
         * Derivation: 67 without
         * the 6984 = 1 correction (NIKKY's +0x3A marker no
         * longer cleared by the frames) plus unk_e4[5] (+0x0D),
         * set by the shape loader 29f7:05fc (world.c: shape[0])
         * during the view scan as the party moves.  Verified
         * by the loader agent's revert probes; pinned here. */
        CHECK(frame_total == 85);
    }
    free(orig);
    free(ctrl);
    free(out);
}

/* ------------------------------------------------------------------ */
/* Test 4: headless auto-input, 0ff8 frame cap, watchdog.  */
/* ------------------------------------------------------------------ */

static void test_watchdog_abort(void *ctx)
{
    longjmp(*(jmp_buf *)ctx, 1);
}

static void test_headless_auto_input(dk_engine_state_t *st,
                                     const char *perso)
{
    int zone, ran, i;
    jmp_buf abort_jump;
    volatile int aborted = 0;

    printf("headless auto-input test\n");
    /* (a) 16 frames from the save with NO manually scripted
     * Return: the first frame enters the 0d1e interior loop,
     * and the pump's auto-input Return taps leave it, exactly
     * as the `--headless --frames 16 --load-save` CLI run. */
    dk_engine_clear_quit();
    dk_engine_set_frame_cap(16);
    drak_script_clear();
    dk_lcg_reset();
    dk_lfsr_reset();
    if (dk_engine_load_save_file(st, perso) != 0) {
        printf("FAIL: cannot load save '%s'\n", perso);
        failures++;
        dk_engine_set_frame_cap(0);
        return;
    }
    zone = (int)st->save_globals.zone;
    dk_engine_resume_init(st);
    dk_eng_FUN_1055_0f1e(st);
    dk_eng_FUN_13ad_1205(st, zone);
    dk_engine_set_headless_auto_input(1, NULL, NULL);
    ran = dk_engine_run_frames(st, 16);
    dk_engine_set_headless_auto_input(0, NULL, NULL);
    CHECK(ran == 16);
    CHECK(dk_engine_headless_auto_input_count() >= 1);
    dk_engine_set_frame_cap(0);
    drak_script_clear();

    /* (b) The 0ff8 top loop counts completed iterations
     * toward a set frame cap (it checked the cap
     * but never advanced the counter, so the full 182f path
     * ran forever).  Entry runs 0d84 (drive-selection
     * dialogue + load), which the auto-input F2/Return taps
     * leave; the loop must stop at exactly the cap. */
    dk_engine_clear_quit();
#ifdef DK_TEST_HAVE_QOL_PANELS
    dk_engine_set_frame_cap(4);
    drak_script_clear();
#else
    dk_engine_set_frame_cap(4);
    drak_script_clear();
#endif
    dk_engine_set_headless_auto_input(1, NULL, NULL);
    dk_eng_FUN_1055_0ff8(st);
    dk_engine_set_headless_auto_input(0, NULL, NULL);
#ifdef DK_TEST_HAVE_QOL_PANELS
    CHECK(dk_engine_frame_count() == 4);
    {
        /* The live 0ff8 loop must run the QoL frame
         * steps: they used to exist only in
         * dk_engine_frame (headless --frames), so in
         * packaged play no overlay ever drew and panel
         * keys were suppressed as "nested modal".  The
         * persistent compass (top-right, reserved
         * overlay black background, white text) is drawn
         * by the shared
         * frame-end step after the scene. */
        const uint8_t *fb = drak_framebuffer();
        int x, y, compass_px = 0;
        CHECK(fb != NULL);
        if (fb) {
            for (y = 0; y < 9; y++)
                for (x = 292; x < 320; x++)
                    if (fb[y * DRAK_VIDEO_W + x] ==
                        DRAK_OVERLAY_WHITE)
                        compass_px++;
            CHECK(compass_px > 0);
            CHECK(fb[0 * DRAK_VIDEO_W + 292] ==
                  DRAK_OVERLAY_BLACK);
        }
    }
#else
    CHECK(dk_engine_frame_count() == 4);
#endif
    CHECK(dk_engine_headless_auto_input_count() >= 1);
    dk_engine_set_frame_cap(0);
    drak_script_clear();

    /* (c) Watchdog: pumps without a completed frame abort by
     * budget (4096) instead of hanging in a wait Return
     * cannot satisfy. */
    dk_engine_clear_quit();
    drak_script_clear();
    dk_engine_set_headless_auto_input(1, test_watchdog_abort,
                                      &abort_jump);
    if (setjmp(abort_jump) != 0) {
        aborted = 1;
    } else {
        for (i = 0; i < 10000; i++)
            dk_input_pump(st);
    }
    dk_engine_set_headless_auto_input(0, NULL, NULL);
    CHECK(aborted == 1);
    dk_engine_clear_quit();
    drak_script_clear();
}

/* The intro code-entry screen (1e21:0c21) must pump
 * input.  Its countdown and final wait poll last_scancode /
 * dir_bits / buttons_b, which only dk_input_pump updates in the
 * port (the original's ISR did); without the pump, letting the
 * intro finish untouched -- or starting with the DRK intro flag
 * off, so unk_3544 is never set -- hung forever.  A Return
 * scheduled after the ~50 countdown pumps must reach the final
 * wait and return from 0c21. */
static void test_intro_code_entry_pump(dk_engine_state_t *st,
                                       const char *game_dir)
{
    drak_event ev;

    printf("intro code-entry pump test (Stage 2p)\n");
    dk_engine_clear_quit();
    drak_script_clear();
    st->unk_3544 = 0;
    st->pointer_state.last_scancode = 0;
    st->pointer_state.dir_bits = 0;
    st->pointer_state.buttons_b = 0;
    st->sound_mode = 0x4D42; /* MB: no song preview in the test */
    memset(&ev, 0, sizeof(ev));
    ev.type = DRAK_EVENT_KEY_DOWN;
    ev.key = DRAK_KEY_RETURN;
    CHECK(drak_script_inject_delayed(&ev, 55));
    memset(&ev, 0, sizeof(ev));
    ev.type = DRAK_EVENT_KEY_UP;
    ev.key = DRAK_KEY_RETURN;
    CHECK(drak_script_inject_delayed(&ev, 58));
    dk_eng_FUN_1e21_0c21(st, game_dir, NULL);
    CHECK(st->pointer_state.last_scancode == 0x1C); /* Return */
    st->pointer_state.last_scancode = 0;
    drak_script_clear();

    /* Same-pump taps in the final wait: press+release
     * drained together must still advance (the pump
     * latches press edges for one pump).  A rescue
     * Return far later distinguishes a lost tap. */
    {
        int pumps_before;
        st->unk_3544 = 0;
        st->pointer_state.dir_bits = 0;
        st->pointer_state.buttons_b = 0;
        memset(&ev, 0, sizeof(ev));
        ev.type = DRAK_EVENT_KEY_DOWN;
        ev.key = DRAK_KEY_RETURN;
        CHECK(drak_script_inject_delayed(&ev, 55));
        ev.type = DRAK_EVENT_KEY_UP;
        CHECK(drak_script_inject_delayed(&ev, 55));
        ev.type = DRAK_EVENT_KEY_DOWN;
        CHECK(drak_script_inject_delayed(&ev, 200));
        pumps_before = drak_script_pump_count();
        dk_eng_FUN_1e21_0c21(st, game_dir, NULL);
        CHECK(drak_script_pump_count() - pumps_before == 55);
        st->pointer_state.last_scancode = 0;
        drak_script_clear();
    }
    {
        int pumps_before;
        st->unk_3544 = 0;
        st->pointer_state.dir_bits = 0;
        st->pointer_state.buttons_b = 0;
        memset(&ev, 0, sizeof(ev));
        ev.type = DRAK_EVENT_MOUSE_BUTTON;
        ev.mouse_button = 1;
        ev.mouse_pressed = 1;
        ev.mouse_x = 160;
        ev.mouse_y = 100;
        CHECK(drak_script_inject_delayed(&ev, 55));
        ev.mouse_pressed = 0;
        CHECK(drak_script_inject_delayed(&ev, 55));
        memset(&ev, 0, sizeof(ev));
        ev.type = DRAK_EVENT_KEY_DOWN;
        ev.key = DRAK_KEY_RETURN;
        CHECK(drak_script_inject_delayed(&ev, 200));
        pumps_before = drak_script_pump_count();
        dk_eng_FUN_1e21_0c21(st, game_dir, NULL);
        CHECK(drak_script_pump_count() - pumps_before == 55);
        CHECK(st->pointer_state.buttons_b == 2);
        st->pointer_state.last_scancode = 0;
        st->pointer_state.buttons_b = 0;
        drak_script_clear();
    }

    /* Window close in the final wait: a QUIT event where the
     * Return would have landed returns from 0c21 at that pump
     * (the rescue Return at pump 200 is never reached), and a
     * close during the countdown ends it at once. */
    {
        int pumps_before;
        st->unk_3544 = 0;
        st->pointer_state.dir_bits = 0;
        st->pointer_state.buttons_b = 0;
        memset(&ev, 0, sizeof(ev));
        ev.type = DRAK_EVENT_QUIT;
        CHECK(drak_script_inject_delayed(&ev, 55));
        ev.type = DRAK_EVENT_KEY_DOWN;
        ev.key = DRAK_KEY_RETURN;
        CHECK(drak_script_inject_delayed(&ev, 200));
        pumps_before = drak_script_pump_count();
        dk_eng_FUN_1e21_0c21(st, game_dir, NULL);
        CHECK(drak_script_pump_count() - pumps_before == 55);
        CHECK(dk_engine_quit_requested());
        CHECK(st->pointer_state.last_scancode == 0);
        dk_engine_clear_quit();
        drak_script_clear();
    }
    {
        int pumps_before;
        st->unk_3544 = 0;
        st->pointer_state.dir_bits = 0;
        st->pointer_state.buttons_b = 0;
        memset(&ev, 0, sizeof(ev));
        ev.type = DRAK_EVENT_QUIT;
        CHECK(drak_script_inject_delayed(&ev, 3));
        pumps_before = drak_script_pump_count();
        dk_eng_FUN_1e21_0c21(st, game_dir, NULL);
        CHECK(drak_script_pump_count() - pumps_before == 3);
        CHECK(dk_engine_quit_requested());
        dk_engine_clear_quit();
        drak_script_clear();
    }
}

/* Joystick pump mapping, passive pump, intro scroll
 * skip, F9 wait-for-release. */
static void test_joystick_intro(dk_engine_state_t *st,
                                const char *game_dir)
{
    drak_joystick_calibration_t cal = {
        -30000, -28000, 0, 0, 30000, 28000
    };
    drak_event ev;
    int pumps_before;
    uint16_t mute_before;
    uint8_t mute2_before;

    printf("joystick/intro test (Stage 2q)\n");
    dk_engine_clear_quit();
    drak_script_clear();
    st->pointer_state.last_scancode = 0;
    st->pointer_state.dir_bits = 0;
    st->pointer_state.buttons_b = 0;

    /* Calibrated stick: axis bits + both buttons, then release
     * clears everything including dir bit 0x80. */
    CHECK(drak_joystick_set_calibration(&cal));
    drak_script_set_joystick(1, -30000, 20000, 3);
    dk_input_pump(st);
    CHECK(st->pointer_state.dir_bits == (0x04 | 0x02 | 0x80));
    CHECK(st->pointer_state.buttons_b == 3);
    drak_script_set_joystick(1, 0, 0, 0);
    dk_input_pump(st);
    CHECK(st->pointer_state.dir_bits == 0);
    CHECK(st->pointer_state.buttons_b == 0);
    /* Uncalibrated stick is ignored entirely (original gate). */
    CHECK(drak_joystick_set_calibration(NULL));
    drak_script_set_joystick(1, -30000, -28000, 3);
    dk_input_pump(st);
    CHECK(st->pointer_state.dir_bits == 0);
    CHECK(st->pointer_state.buttons_b == 0);
    drak_script_clear();

    /* Scheduled stick press-hold-release: the press
     * lands on the next pump, holds, and the centred release
     * clears dir/buttons (incl. 0x80) on its pump -- no manual
     * level change between pumps. */
    CHECK(drak_joystick_set_calibration(&cal));
    CHECK(drak_script_set_joystick_delayed(1, 1, -30000, 20000, 3));
    CHECK(drak_script_set_joystick_delayed(3, 1, 0, 0, 0));
    dk_input_pump(st); /* press edge */
    CHECK(st->pointer_state.dir_bits == (0x04 | 0x02 | 0x80));
    CHECK(st->pointer_state.buttons_b == 3);
    dk_input_pump(st); /* held */
    CHECK(st->pointer_state.dir_bits == (0x04 | 0x02 | 0x80));
    CHECK(st->pointer_state.buttons_b == 3);
    dk_input_pump(st); /* release edge */
    CHECK(st->pointer_state.dir_bits == 0);
    CHECK(st->pointer_state.buttons_b == 0);

    /* A passive pump refreshes the level but does not advance
     * the schedule: a press due next regular pump is not seen
     * passively, then lands on that pump. */
    CHECK(drak_script_set_joystick_delayed(1, 1, 30000, 0, 2));
    pumps_before = drak_script_pump_count();
    dk_input_pump_passive(st);
    CHECK(drak_script_pump_count() == pumps_before);
    CHECK(st->pointer_state.dir_bits == 0);
    CHECK(st->pointer_state.buttons_b == 0);
    dk_input_pump(st);
    CHECK(st->pointer_state.dir_bits == 0x08);
    CHECK(st->pointer_state.buttons_b == 2);

    /* Wait-for-release mid-flow: with the button held, a
     * release scheduled 3 pumps out ends a pump-until-released
     * loop (139f's shape) after exactly those 3 pumps. */
    {
        int pumps = 0;
        CHECK(drak_script_set_joystick_delayed(3, 1, 0, 0, 0));
        while (st->pointer_state.buttons_b != 0 && pumps < 10) {
            dk_input_pump(st);
            pumps++;
        }
        CHECK(pumps == 3);
        CHECK(st->pointer_state.dir_bits == 0);
        CHECK(st->pointer_state.buttons_b == 0);
    }
    CHECK(drak_joystick_set_calibration(NULL));
    drak_script_clear();

    /* Passive pump delivers due events without advancing the
     * scripted pump counter (headless schedule unchanged). */
    memset(&ev, 0, sizeof(ev));
    ev.type = DRAK_EVENT_KEY_DOWN;
    ev.key = DRAK_KEY_RETURN;
    CHECK(drak_script_inject(&ev));
    pumps_before = drak_script_pump_count();
    dk_input_pump_passive(st);
    CHECK(st->pointer_state.last_scancode == 0x1C);
    CHECK(drak_script_pump_count() == pumps_before);
    ev.type = DRAK_EVENT_KEY_UP;
    CHECK(drak_script_inject(&ev));
    dk_input_pump_passive(st);
    CHECK(st->pointer_state.last_scancode == 0);
    drak_script_clear();

    /* Intro scroll: a Return already queued when 139c starts
     * is seen by the passive pumps, sets unk_3544 (star loop
     * breaks), and the only regular pumps in the whole 139c
     * are 0c21's 50 countdown pumps. */
    dk_engine_resume_init(st);
    st->unk_3544 = 0;
    st->pointer_state.last_scancode = 0;
    st->pointer_state.dir_bits = 0;
    st->pointer_state.buttons_b = 0;
    st->sound_mode = 0x4D42;
    memset(&ev, 0, sizeof(ev));
    ev.type = DRAK_EVENT_KEY_DOWN;
    ev.key = DRAK_KEY_RETURN;
    CHECK(drak_script_inject(&ev));
    pumps_before = drak_script_pump_count();
    dk_eng_FUN_1e21_139c(st, game_dir);
    CHECK(st->unk_3544 == 1);
    CHECK(st->unk_0cd6 == 1);
    CHECK(drak_script_pump_count() - pumps_before == 50);
    st->pointer_state.last_scancode = 0;
    st->unk_3544 = 0;
    drak_script_clear();

    /* F9: one press toggles once and 1137 waits for release. */
    mute_before = st->unk_1b0a;
    mute2_before = st->unk_1b09;
    memset(&ev, 0, sizeof(ev));
    ev.type = DRAK_EVENT_KEY_DOWN;
    ev.key = DRAK_KEY_F9;
    CHECK(drak_script_inject(&ev));
    ev.type = DRAK_EVENT_KEY_UP;
    CHECK(drak_script_inject_delayed(&ev, 2));
    dk_input_pump(st);
    CHECK(st->pointer_state.last_scancode == 0x43);
    dk_eng_FUN_13ad_1137();
    CHECK(st->unk_1b0a == (uint16_t)(mute_before ^ 1u));
    CHECK(st->pointer_state.last_scancode == 0);
    st->unk_1b0a = mute_before;
    st->unk_1b09 = mute2_before;
    drak_script_clear();

    /* F9 held, window closed instead of released: 1137 toggles
     * once and its release wait returns on the quit pump. */
    memset(&ev, 0, sizeof(ev));
    ev.type = DRAK_EVENT_KEY_DOWN;
    ev.key = DRAK_KEY_F9;
    CHECK(drak_script_inject(&ev));
    dk_input_pump(st);
    CHECK(st->pointer_state.last_scancode == 0x43);
    memset(&ev, 0, sizeof(ev));
    ev.type = DRAK_EVENT_QUIT;
    CHECK(drak_script_inject(&ev));
    dk_eng_FUN_13ad_1137(); /* must return */
    CHECK(dk_engine_quit_requested());
    CHECK(st->unk_1b0a == (uint16_t)(mute_before ^ 1u));
    st->unk_1b0a = mute_before;
    st->unk_1b09 = mute2_before;
    st->pointer_state.last_scancode = 0;
    dk_engine_clear_quit();
    drak_script_clear();
}

/* The FUN-name event tick forwards to scripts'
 * canonical dk_eng_event_tick (duplicate stopgap removed).
 * State 2 in the wrong zone must clear event_state; state 0
 * must stay idle. */
static void test_event_tick_wiring(dk_engine_state_t *st)
{
    printf("event-tick wiring test\n");
    st->event_state = 2;
    st->unk_6d76 = 3; /* wrong zone for state 2 */
    dk_eng_FUN_2435_0bd2(st);
    CHECK(st->event_state == 0);
    st->event_state = 0;
    dk_eng_FUN_2435_0bd2(st);
    CHECK(st->event_state == 0);
    dk_eng_FUN_2435_0bd2(NULL); /* guarded forwarder */
}

/* Workstream 1: inte blob registration, 28f9:0009
 * monster-heap adoption, 2c84 farmalloc/farfree.:
 * the remaining fake slots 59f2/6754/6778/67c4.  Runs after
 * the frame-order test, which loaded a zone (1205). */
const uint8_t *dk_eng_resolve_farptr_c(const dk_engine_state_t *st,
                                       dk_farptr_t fp);
int dk_eng_renderer_blob_count(void);
size_t dk_eng_renderer_blob_remaining(dk_farptr_t fp);
void dk_eng_FUN_28f9_0009(dk_engine_state_t *st, int kind,
                          uint16_t out_off, uint16_t out_seg);
dk_farptr_t dk_eng_FUN_2c84_0008(int size, int mode);
unsigned int dk_eng_FUN_2c84_0065(dk_farptr_t ptr);
dk_farptr_t dk_eng_renderer_register_blob(const uint8_t *base,
                                         size_t len);
void dk_eng_renderer_unregister_blob(dk_farptr_t fp);

/* The one-time retained blob slot, identified as
 * the 35000-byte 1f9d:1126 monster heap.  Integration registers
 * it in 1126 itself (original heap is real memory from init;
 * building-interior loads into 5988 must work before any
 * monster load), so it is already adopted at resume.  13d8
 * must retain it -- the original farfrees only
 * 6754/6778/67c4/59f2 there; the heap is program-lifetime,
 * freed only by the 1055:1190 credits teardown -- and every
 * zone load/unload cycle must be slot-neutral. */
static void test_blob_slot_retention(dk_engine_state_t *st)
{
    int blobs_loaded;
    uint16_t heap_seg;

    printf("blob slot retention test\n");
    /* Precondition: save zone loaded, heap adopted at resume. */
    heap_seg = st->unk_5988.segment;
    CHECK(heap_seg != 0);
    CHECK(st->heap_buffer_ptr.segment == heap_seg &&
          st->heap_buffer_ptr.offset == 0x445C);
    CHECK(dk_eng_renderer_blob_remaining(st->unk_5988) == 35000);
    blobs_loaded = dk_eng_renderer_blob_count();

    /* Zone 2 cycle: six registry entries out/back (6754, NPC,
     * 59f2, and INTE as main + 677c/59de sub-blobs), heap kept. */
    dk_eng_FUN_13ad_13d8(st);
    CHECK(dk_eng_renderer_blob_count() == blobs_loaded - 6);
    CHECK(st->unk_5988.segment == heap_seg);
    dk_eng_FUN_13ad_1205(st, 2);
    CHECK(dk_eng_renderer_blob_count() == blobs_loaded);
    CHECK(st->unk_5988.segment == heap_seg);
    dk_eng_FUN_13ad_13d8(st);
    CHECK(dk_eng_renderer_blob_count() == blobs_loaded - 6);
    CHECK(st->unk_5988.segment == heap_seg);

    /* Zone 0 (entry script spawns a monster) is slot-neutral
     * too; unload retains the heap slot. */
    dk_eng_FUN_13ad_1205(st, 0);
    CHECK(dk_eng_renderer_blob_count() == blobs_loaded);
    CHECK(st->unk_5988.segment == heap_seg);
    CHECK(heap_seg != 0);
    CHECK(st->unk_5988.offset == 0);
    CHECK(dk_eng_renderer_blob_remaining(st->unk_5988) == 35000);
    CHECK(st->unk_599e.segment == heap_seg &&
          st->unk_599e.offset == 0);
    CHECK(st->unk_59a2.segment == heap_seg &&
          st->unk_59a2.offset == 0x445C);
    CHECK(st->heap_buffer_ptr.segment == heap_seg &&
          st->heap_buffer_ptr.offset == 0x445C);
    CHECK(dk_eng_resolve_farptr_c(st, st->unk_5988) != NULL);
    dk_eng_FUN_13ad_13d8(st);
    CHECK(dk_eng_renderer_blob_count() == blobs_loaded - 6);
    CHECK(st->unk_5988.segment == heap_seg);
    CHECK(dk_eng_renderer_blob_remaining(st->unk_5988) == 35000);
    CHECK(dk_eng_resolve_farptr_c(st, st->unk_5988) != NULL);

    /* Later cycles are slot-neutral, same heap segment. */
    dk_eng_FUN_13ad_1205(st, 0);
    CHECK(dk_eng_renderer_blob_count() == blobs_loaded);
    CHECK(st->unk_5988.segment == heap_seg);
    dk_eng_FUN_13ad_13d8(st);
    CHECK(dk_eng_renderer_blob_count() == blobs_loaded - 6);
    CHECK(st->unk_5988.segment == heap_seg);

    /* Restore the save's zone for the gaps test. */
    dk_eng_FUN_13ad_1205(st, (int)st->save_globals.zone);
    CHECK(dk_eng_renderer_blob_count() == blobs_loaded);
    CHECK(st->unk_5988.segment == heap_seg);
}

/* 1055:1190 is the one original farfree of the
 * monster heap.  It must unregister the heap blob AND clear
 * the heap slots' segment (offsets kept), so the stale
 * segment cannot resolve into a reused registry slot and the
 * next 28f9:0009 can re-adopt the heap.  Runs last: 1190 also
 * frees the portrait and 4962 blobs. */
static void test_monster_heap_teardown(dk_engine_state_t *st)
{
    int blobs;

    printf("monster heap teardown test\n");
    /* loader_failures ended in resume_init, whose 1f9d:1126
     * registered the heap; the explicit load is slot-neutral. */
    dk_eng_FUN_28f9_0009(st, 0, 0x445C, 0);
    CHECK(st->unk_5988.segment != 0);
    CHECK(dk_eng_renderer_blob_remaining(st->unk_5988) == 35000);
    blobs = dk_eng_renderer_blob_count();

    dk_eng_FUN_1055_1190(st);
    CHECK(st->unk_5988.segment == 0 && st->unk_5988.offset == 0);
    CHECK(st->unk_599e.segment == 0 && st->unk_599e.offset == 0);
    CHECK(st->unk_59a2.segment == 0 &&
          st->unk_59a2.offset == 0x445C);
    CHECK(st->heap_buffer_ptr.segment == 0 &&
          st->heap_buffer_ptr.offset == 0x445C);
    CHECK(dk_eng_renderer_blob_count() < blobs);
    CHECK(dk_eng_resolve_farptr_c(st, st->unk_5988) == NULL);

    /* Re-adoption after teardown works (same 35000-byte heap). */
    dk_eng_FUN_28f9_0009(st, 0, 0x445C, 0);
    CHECK(st->unk_5988.segment != 0);
    CHECK(st->heap_buffer_ptr.segment == st->unk_5988.segment);
    CHECK(dk_eng_renderer_blob_remaining(st->unk_5988) == 35000);
    CHECK(dk_eng_resolve_farptr_c(st, st->unk_5988) != NULL);

    /* Repeated view-heap setup without the matching teardown
     * must not leak blob registry slots. */
    dk_eng_FUN_1055_0979(st);
    blobs = dk_eng_renderer_blob_count();
    dk_eng_FUN_1055_0979(st);
    CHECK(dk_eng_renderer_blob_count() == blobs);
    CHECK(st->unk_4fae.segment != 0);
}

static void test_stage2k_gaps(dk_engine_state_t *st)
{
    const uint8_t *p;
    dk_farptr_t fp;
    int blobs;
    int i, nonzero;

    printf("stage2k gaps test\n");
    /* Inte entry 0 points into the whole registered blob;
     * entries 1/2 are u32 offsets past 64K, so 677c/59de are
     * registered as offset-0 sub-blobs. */
    CHECK(st->unk_67a2.segment != 0);
    CHECK(st->unk_677c.segment != 0 && st->unk_677c.offset == 0);
    CHECK(st->unk_59de.segment != 0 && st->unk_59de.offset == 0);
    p = dk_eng_resolve_farptr_c(st, st->unk_67a2);
    CHECK(p != NULL);
    if (p != NULL)
        CHECK((p[0] | (p[1] << 8)) == 562);
    CHECK(dk_eng_resolve_farptr_c(st, st->unk_677c) != NULL);
    CHECK(dk_eng_resolve_farptr_c(st, st->unk_59de) != NULL);
    /* Fake slots.  unk_67c4 is the inte allocation
     * base: same blob as 67a2 at offset 0, and its first three
     * table entries are u32 byte offsets (677c/59de past 64K). */
    CHECK(st->unk_67c4.offset == 0);
    CHECK(st->unk_67c4.segment == st->unk_67a2.segment);
    p = dk_eng_resolve_farptr_c(st, st->unk_67c4);
    CHECK(p != NULL);
    if (p != NULL) {
        CHECK(dk_load_u32(p) == st->unk_67a2.offset);
        CHECK(dk_load_u32(p + 4) == 79920u);
        CHECK(dk_load_u32(p + 8) == 80768u);
    }
    /* unk_59f2 is the registered shape chunk (1564:08ff blit
     * source): resolves to nonzero chunk bytes. */
    CHECK(st->unk_59f2.offset == 0 && st->unk_59f2.segment != 0);
    CHECK(dk_eng_renderer_blob_remaining(st->unk_59f2) > 0);
    p = dk_eng_resolve_farptr_c(st, st->unk_59f2);
    CHECK(p != NULL);
    nonzero = 0;
    if (p != NULL) {
        for (i = 0; i < 256; i++)
            if (p[i] != 0)
                nonzero = 1;
    }
    CHECK(nonzero);
    /* unk_6778 is the NPC chunk base: the first record pointer
     * resolves to the same address. */
    CHECK(st->unk_6778.offset == 0 && st->unk_6778.segment != 0);
    CHECK(st->npc_record_count > 0);
    CHECK(st->npc_record_ptrs[0].segment == st->unk_6778.segment);
    CHECK(dk_eng_resolve_farptr_c(st, st->unk_6778) != NULL);
    CHECK(dk_eng_resolve_farptr_c(st, st->unk_6778) ==
          dk_eng_resolve_farptr_c(st, st->npc_record_ptrs[0]));
    /* unk_6754 is the registered 0x83D6 buffer; 1205's 0f5e
     * loaded the background chunk into it, so it is nonzero. */
    CHECK(st->unk_6754.offset == 0 && st->unk_6754.segment != 0);
    CHECK(dk_eng_renderer_blob_remaining(st->unk_6754) == 0x83D6);
    p = dk_eng_resolve_farptr_c(st, st->unk_6754);
    CHECK(p != NULL);
    nonzero = 0;
    if (p != NULL) {
        for (i = 0; i < 0x83D6; i++)
            if (p[i] != 0)
                nonzero = 1;
    }
    CHECK(nonzero);
    /* A repeated 1205 without 13d8 (resume/test pattern) must
     * not leak registry slots for the zone buffers. */
    blobs = dk_eng_renderer_blob_count();
    dk_eng_FUN_13ad_1205(st, (int)st->save_globals.zone);
    printf("stage2l slots: blob count %d -> %d on 1205 reload\n",
           blobs, dk_eng_renderer_blob_count());
    CHECK(dk_eng_renderer_blob_count() == blobs);
    CHECK(st->unk_59f2.segment != 0 && st->unk_6754.segment != 0);
    CHECK(st->unk_6778.segment != 0 && st->unk_67c4.segment != 0);
    /* farmalloc/farfree round-trip + probe. */
    blobs = dk_eng_renderer_blob_count();
    fp = dk_eng_FUN_2c84_0008(50000, 0);
    CHECK(fp.segment != 0);
    CHECK(dk_eng_resolve_farptr_c(st, fp) != NULL);
    CHECK(dk_eng_FUN_2c84_0065(fp) == 0xFFFF);
    CHECK(dk_eng_FUN_2c84_0065(fp) == 0);
    CHECK(dk_eng_renderer_blob_count() == blobs);
    fp = dk_eng_FUN_2c84_0008(0xFFFF, 0xFFFF);
    CHECK(fp.segment == 0 && fp.offset == 0);
    /* Farfree refuses a plain-registered (static)
     * blob and an interior pointer into a farmalloc blob. */
    {
        static uint8_t plain_buf[64];
        dk_farptr_t plain =
            dk_eng_renderer_register_blob(plain_buf, sizeof(plain_buf));
        dk_farptr_t interior;
        CHECK(plain.segment != 0);
        CHECK(dk_eng_FUN_2c84_0065(plain) == 0);
        CHECK(dk_eng_resolve_farptr_c(st, plain) == plain_buf);
        dk_eng_renderer_unregister_blob(plain);
        fp = dk_eng_FUN_2c84_0008(256, 0);
        interior = fp;
        interior.offset = 16;
        CHECK(dk_eng_FUN_2c84_0065(interior) == 0);
        CHECK(dk_eng_resolve_farptr_c(st, fp) != NULL);
        CHECK(dk_eng_FUN_2c84_0065(fp) == 0xFFFF);
    }
    /* 28f9:0009 adopts the segment-0 monster heap and loads. */
    st->unk_599e = (dk_farptr_t){ 0, 0 };
    st->unk_59a2 = (dk_farptr_t){ 0x445C, 0 };
    st->heap_buffer_ptr = (dk_farptr_t){ 0x445C, 0 };
    st->unk_5988 = (dk_farptr_t){ 0, 0 };
    dk_eng_FUN_28f9_0009(st, 0, 0x445C, 0);
    CHECK(st->heap_buffer_ptr.segment != 0);
    CHECK(st->unk_599e.segment == st->heap_buffer_ptr.segment);
    CHECK(st->unk_59a2.segment == st->heap_buffer_ptr.segment);
    CHECK(st->unk_5988.segment == st->heap_buffer_ptr.segment);
    CHECK(st->heap_buffer_ptr.offset == 0x445C);
    p = dk_eng_resolve_farptr_c(st, st->heap_buffer_ptr);
    CHECK(p != NULL);
    nonzero = 0;
    if (p != NULL) {
        for (i = 0; i < 256; i++)
            if (p[i] != 0)
                nonzero = 1;
    }
    CHECK(nonzero);
}

/* Zones 4 and 5 (0-based) through the full zone
 * loader.  Runs after the frame-order/gaps tests, which leave a
 * zone loaded; each 1205 here must be blob-slot-neutral, and
 * 13d8 must clear the freed buffers' DGROUP slots.  Expected
 * values are data-derived (NPC chunk walk, chunk lengths,
 * background bytes) and were measured from the shipped files. */
static uint64_t fnv1a(const uint8_t *p, size_t n)
{
    uint64_t h = 1469598103934665603ull;
    size_t i;
    for (i = 0; i < n; i++) {
        h ^= p[i];
        h *= 1099511628211ull;
    }
    return h;
}

static void test_zones_4_5(dk_engine_state_t *st)
{
    static const struct {
        int zone;
        int npc;
        int ui;
        int y697e;
        size_t npc_len;
        uint16_t dc2;
    } zones[2] = {
        { 4, 27, 13, 96, 2082, 1382 },
        { 5, 30, 16, 100, 2064, 3030 },
    };
    int zi, i;

    printf("zones 4/5 load test\n");
    for (zi = 0; zi < 2; zi++) {
        int zone = zones[zi].zone;
        int blobs_loaded;
        const uint8_t *bg;
        const uint8_t *backup;
        long backup_nz = 0;
        uint64_t bg_hash;

        st->unk_6d76 = (uint16_t)(zone + 1);
        dk_eng_FUN_13ad_1205(st, zone);
        CHECK(st->npc_record_count == zones[zi].npc);
        CHECK(st->ui_char_flag == zones[zi].ui);
        CHECK(st->zone_id == 15);
        CHECK(st->unk_697e == zones[zi].y697e);
        CHECK(st->unk_60e4 == 2);
        CHECK(st->unk_6dc2.offset == zones[zi].dc2);
        CHECK(dk_eng_renderer_blob_remaining(st->unk_59f2) ==
              10848);
        CHECK(dk_eng_renderer_blob_remaining(st->unk_6778) ==
              zones[zi].npc_len);
        CHECK(dk_eng_renderer_blob_remaining(st->unk_6754) ==
              0x83D6);
        CHECK(st->npc_record_ptrs[0].segment ==
              st->unk_6778.segment);
        CHECK(st->npc_record_ptrs[zones[zi].npc].segment == 0 &&
              st->npc_record_ptrs[zones[zi].npc].offset == 0);
        for (i = 0; i < 4; i++) {
            CHECK(st->party_records[i].unk_3a == zones[zi].npc);
            CHECK(st->party_records[i].class_mask_monster ==
                  zones[zi].ui);
            CHECK(st->party_records[i].sprite_x == i * 60 + 30);
            CHECK(st->party_records[i].sprite_y == 0x7A);
        }
        /* Visual probe: the background chunk 0f5e loaded into
         * the 6754 buffer (exact bytes), and the scene backup
         * buffer it drew into is substantially non-empty. */
        bg = dk_eng_resolve_farptr_c(st, st->unk_6754);
        CHECK(bg != NULL);
        bg_hash = bg ? fnv1a(bg, 0x83D6) : 0;
        blobs_loaded = dk_eng_renderer_blob_count();
        printf("zone %d blobs %d bg hash %016llx\n", zone, blobs_loaded,
               (unsigned long long)bg_hash);
        CHECK(bg_hash == 0x0aceba94e203cfa7ull);
        backup = dk_eng_resolve_farptr_c(st, st->unk_6766);
        CHECK(backup != NULL);
        if (backup != NULL) {
            for (i = 0; i < 64000; i++)
                if (backup[i])
                    backup_nz++;
        }
        printf("zone %d backup nonzero %ld\n", zone, backup_nz);
        CHECK(backup_nz > 30000);

        /* Deterministic reload: same zone again, same state. */
        dk_eng_FUN_13ad_1205(st, zone);
        bg = dk_eng_resolve_farptr_c(st, st->unk_6754);
        CHECK(st->npc_record_count == zones[zi].npc &&
              st->ui_char_flag == zones[zi].ui &&
              bg != NULL && fnv1a(bg, 0x83D6) == bg_hash &&
              dk_eng_renderer_blob_count() == blobs_loaded);

        /* Unload: freed buffers' slots and NPC pointers clear,
         * and the six zone registry entries leave (INTE counts
         * as main + two >64K sub-blobs). */
        dk_eng_FUN_13ad_13d8(st);
        CHECK(st->unk_59f2.segment == 0 &&
              st->unk_6754.segment == 0 &&
              st->unk_6778.segment == 0 &&
              st->unk_67c4.segment == 0 &&
              st->unk_67a2.segment == 0 &&
              st->npc_record_ptrs[0].segment == 0);
        CHECK(dk_eng_renderer_blob_count() == blobs_loaded - 6);
    }

    /* Restore the save's zone for the following tests. */
    st->unk_6d76 = (uint16_t)(st->save_globals.zone + 1);
    dk_eng_FUN_13ad_1205(st, (int)st->save_globals.zone);
}

/* Zone-loader failure paths.  A missing game
 * directory (or invalid zone) must degrade deterministically --
 * no NPCs, no script chunk (the previous zone's chunk is freed,
 * not run against the new zone's group/entry; that mismatch
 * hung before this stage), stale slots cleared -- and the next
 * good load must recover fully.  Allocation failure is injected
 * for main's own buffers (6754 scratch, portraits). */
static void test_loader_failures(dk_engine_state_t *st,
                                 const char *perso,
                                 const char *game_dir)
{
    const uint8_t *bg;
    long bg_nz;
    int i;

    printf("loader failure test\n");
    dk_engine_clear_quit();
    dk_lcg_reset();
    dk_lfsr_reset();
    if (dk_engine_load_save_file(st, perso) != 0) {
        printf("FAIL: cannot load save '%s'\n", perso);
        failures++;
        return;
    }
    dk_engine_set_game_dir(game_dir);
    dk_engine_resume_init(st);
    dk_eng_FUN_1055_0f1e(st);
    st->unk_6d76 = 5;
    dk_eng_FUN_13ad_1205(st, 4);
    CHECK(st->npc_record_count == 27);

    /* Missing directory: zone 5 load fails cleanly. */
    dk_engine_set_game_dir("/nonexistent-drakkhen-dir");
    st->unk_6d76 = 6;
    dk_eng_FUN_13ad_1205(st, 5);
    CHECK(st->npc_record_count == 0);
    CHECK(st->ui_char_flag == 0);
    CHECK(st->party_records[0].unk_3a == 0);
    CHECK(st->unk_59f2.segment == 0 &&
          st->unk_67c4.segment == 0 &&
          st->unk_67a2.segment == 0 &&
          st->unk_677c.segment == 0 &&
          st->unk_59de.segment == 0 &&
          st->unk_6778.segment == 0 &&
          st->npc_record_ptrs[0].segment == 0);
    /* The 6754 scratch still allocates, but stays zeroed (the
     * background chunk could not load). */
    CHECK(st->unk_6754.segment != 0);
    CHECK(dk_eng_renderer_blob_remaining(st->unk_6754) == 0x83D6);
    bg = dk_eng_resolve_farptr_c(st, st->unk_6754);
    bg_nz = 0;
    if (bg != NULL) {
        for (i = 0; i < 0x83D6; i++)
            if (bg[i])
                bg_nz++;
    }
    CHECK(bg != NULL && bg_nz == 0);
    /* No script chunk is installed: entry run is a no-op. */
    st->unk_6dac = 0x1234;
    dk_eng_script_run_entry(st);
    CHECK(st->unk_6dac == 0x1234);
    dk_eng_FUN_13ad_13d8(st);
    CHECK(st->unk_6754.segment == 0);

    /* Recovery with the real directory. */
    dk_engine_set_game_dir(game_dir);
    st->unk_6d76 = 6;
    dk_eng_FUN_13ad_1205(st, 5);
    CHECK(st->npc_record_count == 30 && st->ui_char_flag == 16);

    /* A palette name escaping the game directory (corrupt
     * filename table) must not be read. */
    {
        static uint8_t pal[768];
        memset(pal, 0x40, sizeof(pal));
        (void)drak_mkdir_utf8("drakkhen_main_test");
        (void)drak_mkdir_utf8("drakkhen_main_test/game");
        CHECK(drak_write_file("drakkhen_main_test/pal.al", pal,
                              sizeof(pal)));
        dk_engine_set_game_dir("drakkhen_main_test/game");
        memset(st->sprintf_buf, 0, 0x300);
        dk_eng_FUN_1055_0f53(st, "../pal.al");
        CHECK(st->sprintf_buf[10] == 0);
        dk_eng_FUN_1055_0f53(st, "..\\pal.al");
#ifdef _WIN32
        CHECK(st->sprintf_buf[10] == 0);
#endif
        dk_engine_set_game_dir(game_dir);
        (void)drak_remove_utf8("drakkhen_main_test/pal.al");
        (void)drak_remove_utf8("drakkhen_main_test/game");
        (void)drak_remove_utf8("drakkhen_main_test");
    }

    /* Invalid zone: no NPC chunk, no script chunk, no crash. */
    st->unk_6d76 = 100;
    dk_eng_FUN_13ad_1205(st, 99);
    CHECK(st->npc_record_count == 0);
    CHECK(st->unk_6778.segment == 0);
    st->unk_6dac = 0x1234;
    dk_eng_script_run_entry(st);
    CHECK(st->unk_6dac == 0x1234);
    dk_eng_FUN_13ad_13d8(st);

    /* Allocation failure: the 6754 scratch buffer.  The rest of
     * the zone still loads; the slot stays {0,0}. */
    dk_engine_fail_next_alloc_for_test(1);
    st->unk_6d76 = 5;
    dk_eng_FUN_13ad_1205(st, 4);
    CHECK(st->unk_6754.segment == 0 &&
          st->unk_6754.offset == 0);
    CHECK(st->npc_record_count == 27 && st->ui_char_flag == 13);
    CHECK(st->unk_59f2.segment != 0 &&
          st->unk_6778.segment != 0);
    dk_eng_FUN_13ad_1205(st, 4);
    CHECK(st->unk_6754.segment != 0);
    CHECK(dk_eng_renderer_blob_remaining(st->unk_6754) == 0x83D6);
    dk_eng_FUN_13ad_13d8(st);

    /* Allocation failure: the portrait buffers (resume_init).
     * Slots stay {0,0}; a repeat resume recovers them. */
    dk_engine_fail_next_alloc_for_test(1);
    dk_engine_resume_init(st);
    for (i = 0; i < 4; i++)
        CHECK(st->portrait_dest_ptr[i].segment == 0 &&
              st->portrait_dest_ptr[i].offset == 0);
    dk_engine_resume_init(st);
    /* Integration: each portrait slice is its own
     * registered blob (the original farmallocs four separate
     * buffers), so the 2951 loader's copy room is the 0x2FDA
     * slice, not the rest of a combined 4-slice blob -- a
     * corrupt oversized portrait cannot overwrite a neighbour. */
    for (i = 0; i < 4; i++) {
        CHECK(st->portrait_dest_ptr[i].segment != 0 &&
              st->portrait_dest_ptr[i].offset == 0 &&
              dk_eng_renderer_blob_remaining(
                  st->portrait_dest_ptr[i]) == 0x2FDA);
        if (i > 0)
            CHECK(st->portrait_dest_ptr[i].segment !=
                  st->portrait_dest_ptr[0].segment);
    }
}

/* Speech gates (disassembly-verified):
 * - 11dc:0004 (speech-0 arc) damages only a member whose record
 *   word at +0x20 is > 0 (cmpw $0,0x20(%bx); jle skip), NOT
 *   hp_max.  The teleported-save party has +0x20 == 0, so the
 *   arc sweep kills nobody idle, as in DOSBox (23 s, all alive).
 * - 11dc:1119 speech-5 entry requires abs((int8)heading) >= 0x7A
 *   (mov 0x2e3,%al; cbtw; call 044c; cmp $0x7a; jge).  Heading
 *   194 sign-extends to -62, abs 62, so the gate never opens at
 *   the start heading even with a sprite in the entry window,
 *   as in DOSBox; the unsigned reading (194) wrongly entered. */
static void test_speech_gates(dk_engine_state_t *st)
{
    int i;
    uint8_t saved_speech = ((uint8_t *)st)[0x030E];
    uint16_t saved_697e = st->unk_697e;
    uint16_t saved_0488 = st->unk_0488;
    int16_t saved_x = st->save_globals.x;
    int16_t saved_y = st->save_globals.y;
    uint8_t saved_heading = st->save_globals.heading;
    uint16_t saved_f6 = st->save_globals.unk_f6;
    uint8_t saved_hp[4], saved_sx[4], saved_sy[4];
    int16_t saved_20[4];
    printf("speech-gates test (Stage 2v)\n");
    for (i = 0; i < 4; i++) {
        saved_hp[i] = st->party_records[i].hp_cur;
        saved_sx[i] = st->party_records[i].sprite_x;
        saved_sy[i] = st->party_records[i].sprite_y;
        memcpy(&saved_20[i], (uint8_t *)&st->party_records[i] + 0x20, 2);
    }
    /* 0004: unk_f6 = 7 -> threshold 7*8+64 = 120; member 0 at
     * sprite_x 56 sits exactly on it (56+64). */
    st->save_globals.unk_f6 = 7;
    for (i = 0; i < 4; i++) {
        int16_t zero = 0;
        st->party_records[i].hp_cur = 10;
        st->party_records[i].hp_max = 10;
        st->party_records[i].sprite_x = 200;
        memcpy((uint8_t *)&st->party_records[i] + 0x20, &zero, 2);
    }
    st->party_records[0].sprite_x = 56;
    dk_eng_FUN_11dc_0004(st);
    CHECK(st->party_records[0].hp_cur == 10);
    /* +0x20 > 0 arms the arc for that member. */
    {
        int16_t one = 1;
        memcpy((uint8_t *)&st->party_records[0] + 0x20, &one, 2);
    }
    dk_eng_FUN_11dc_0004(st);
    CHECK(st->party_records[0].hp_cur == 0);
    CHECK(st->party_records[1].hp_cur == 10);
    /* 1119 speech 5 at tile (22,28): sprite 0 inside the entry
     * window (x in (114,146), y < 697e+5 = 111); 0488 set keeps
     * the trap branches out.  Blocked headings return 0. */
    st->save_globals.x = 22 * 512;
    st->save_globals.y = 28 * 512;
    ((uint8_t *)st)[0x030E] = 5;
    ((uint8_t *)st)[0x030F] = 0;
    st->unk_697e = 106;
    st->unk_0488 = 1;
    st->party_records[0].hp_cur = 10;
    st->party_records[0].sprite_x = 130;
    st->party_records[0].sprite_y = 109;
    for (i = 1; i < 4; i++) {
        st->party_records[i].sprite_x = 200;
        st->party_records[i].sprite_y = 121;
    }
    /* Frame cap bounds the zone-entry loop if a regression
     * reopens the gate, so the check fails instead of hanging. */
    dk_engine_set_frame_cap(1);
    st->save_globals.heading = 194; /* (int8)-62: abs 62 < 122 */
    CHECK(dk_eng_FUN_11dc_1119(st) == 0);
    st->save_globals.heading = 121; /* abs 121 < 122 */
    CHECK(dk_eng_FUN_11dc_1119(st) == 0);
    st->save_globals.heading = 135; /* (int8)-121: abs 121 < 122 */
    CHECK(dk_eng_FUN_11dc_1119(st) == 0);
    dk_engine_set_frame_cap(0);
    /* Restore. */
    ((uint8_t *)st)[0x030E] = saved_speech;
    st->unk_697e = saved_697e;
    st->unk_0488 = saved_0488;
    st->save_globals.x = saved_x;
    st->save_globals.y = saved_y;
    st->save_globals.heading = saved_heading;
    st->save_globals.unk_f6 = saved_f6;
    for (i = 0; i < 4; i++) {
        st->party_records[i].hp_cur = saved_hp[i];
        st->party_records[i].sprite_x = saved_sx[i];
        st->party_records[i].sprite_y = saved_sy[i];
        memcpy((uint8_t *)&st->party_records[i] + 0x20, &saved_20[i], 2);
    }
}

/* ------------------------------------------------------------------ */
/* Test 8: credits dragons (proven bug 7).                   */
/* ------------------------------------------------------------------ */

/* Renderer entry points with no header visible here (as above). */
uint8_t *dk_eng_renderer_target(void);
dk_farptr_t dk_eng_renderer_register_blob(const uint8_t *base,
                                          size_t size);
void dk_eng_renderer_unregister_blob(dk_farptr_t fp);

/* 1055:12b9's 128-step intro draws the four mons_vga 42..45
 * dragons at the DGROUP 0x048E base pairs, restoring the
 * background from the pre-existing unk_6766 backup (11dc:07ac)
 * each step and baking each finished dragon back into that
 * same backup every 32nd step (2cec:0020), so the dragons
 * accumulate.  Bug 7 was two defects in that loop: the pairs
 * were read unsigned (Y 0xFFD8/0xFFEC became 65496/65516 and
 * every blit clipped away), and the bake went to an unrelated
 * static buffer instead of unk_6766 (only the last dragon
 * would have survived).  This drives the real 12b9 on a fresh
 * state over a zeroed framebuffer with a test-owned unk_6766
 * backup, caps the scroll after a couple of steps (the
 * headless auto-input satisfies the final key wait), then
 * censuses the backup: post-intro it must hold all four
 * dragons over the zero background.  Pre-fix it is all zero;
 * with only the signed-Y half fixed only dragon 3's band is
 * populated.  Runs last: 12b9 ends in the quit handler. */
static void test_credits_dragons(const char *engine_bin,
                                 const char *game_dir)
{
    static const int16_t pairs[4][2] = {
        { 130, -40 }, { 100, -20 }, { 210, -40 }, { 250, -20 }
    };
    /* One x band per dragon base x (100/130/210/250), rows
     * 0..130 (the 07ac/07cd backup extent). */
    static const int bands[4][2] = {
        { 115, 159 }, { 70, 114 }, { 180, 224 }, { 225, 289 }
    };
    dk_engine_state_t *st;
    uint8_t *backup;
    uint8_t *font;
    uint8_t *visible;
    dk_farptr_t backup_fp;
    dk_farptr_t font_fp;
    dk_farptr_t visible_fp;
    volatile long band_nz[4] = { 0, 0, 0, 0 };
    volatile long total_nz = 0;
    jmp_buf abort_jump;
    volatile int aborted = 0;
    int i, x, y;

    printf("credits dragons test (1055:12b9 intro)\n");
    st = (dk_engine_state_t *)calloc(1, sizeof(*st));
    backup = (uint8_t *)calloc(1, 65536);
    font = (uint8_t *)calloc(1, 1024);
    visible = (uint8_t *)calloc(1, 64000);
    if (!st || !backup || !font || !visible) {
        printf("FAIL: credits dragons: out of memory\n");
        failures++;
        free(st);
        free(backup);
        free(font);
        free(visible);
        return;
    }
    if (dk_engine_load_dgroup(st, engine_bin) != 0) {
        printf("FAIL: credits dragons: cannot load DGROUP\n");
        failures++;
        free(st);
        free(backup);
        free(font);
        free(visible);
        return;
    }
    /* Pin the signed base pairs the intro must read as int16. */
    for (i = 0; i < 4; i++) {
        CHECK(dk_eng_dgroup_i16(st, (uint16_t)(0x48E + i * 4)) ==
              pairs[i][0]);
        CHECK(dk_eng_dgroup_i16(st, (uint16_t)(0x48E + i * 4 + 2)) ==
              pairs[i][1]);
    }
    dk_engine_set_game_dir(game_dir);
    dk_engine_set_force_speaker(0);
    /* 182f pins the VGA filename table; without it every
     * table-chunk load in 12b9 (gardevga 4, mons 42..45)
     * silently returns NULL on a fresh DGROUP state. */
    st->filename_table_ptr.offset = 0x1A30;
    st->filename_table_ptr.segment = DK_DGROUP_SEG;
    backup_fp = dk_eng_renderer_register_blob(backup, 65536);
    CHECK(backup_fp.segment != 0);
    st->unk_6766 = backup_fp;
    /* 12b9 copies 0x266 bytes from the font at 59d8/59da
     * (loaded at startup in the live game); stand in a zeroed
     * font buffer.  Glyphs are irrelevant to the dragon census. */
    font_fp = dk_eng_renderer_register_blob(font, 1024);
    CHECK(font_fp.segment != 0);
    st->unk_59d8 = font_fp.offset;
    st->unk_59da = font_fp.segment;
    st->frame_buffer_ptr = (dk_farptr_t){ 0, 0xA000 };
    /* Distinct visible page (as in the original): aliasing it
     * to the framebuffer makes the 2cf1 scroll-in copy overlap
     * itself, which ASan rightly rejects. */
    visible_fp = dk_eng_renderer_register_blob(visible, 64000);
    CHECK(visible_fp.segment != 0);
    st->visible_page_ptr = visible_fp;
    memset(dk_eng_renderer_target(), 0, 64000);
    dk_engine_clear_quit();
    dk_engine_set_frame_cap(2);
    drak_script_clear();
    dk_engine_set_headless_auto_input(1, test_watchdog_abort,
                                      &abort_jump);
    if (setjmp(abort_jump) != 0) {
        aborted = 1;
    } else {
        dk_eng_FUN_1055_12b9(st);
    }
    dk_engine_set_headless_auto_input(0, NULL, NULL);
    dk_engine_set_frame_cap(0);
    dk_engine_clear_quit();
    drak_script_clear();
    CHECK(aborted == 0);
    CHECK(st->unk_4960 == 1280);
    for (y = 0; y <= 130; y++) {
        for (x = 0; x < 320; x++) {
            if (backup[y * 320 + x] == 0)
                continue;
            total_nz++;
            for (i = 0; i < 4; i++)
                if (x >= bands[i][0] && x <= bands[i][1])
                    band_nz[i]++;
        }
    }
    printf("credits dragons: backup nonzero %ld, bands "
           "%ld %ld %ld %ld\n",
           (long)total_nz, (long)band_nz[0], (long)band_nz[1],
           (long)band_nz[2], (long)band_nz[3]);
    for (i = 0; i < 4; i++)
        CHECK(band_nz[i] > 500);
    CHECK(total_nz > 2000);
    dk_eng_renderer_unregister_blob(backup_fp);
    dk_eng_renderer_unregister_blob(font_fp);
    dk_eng_renderer_unregister_blob(visible_fp);
    free(backup);
    free(font);
    free(visible);
    free(st);
}


#ifdef DK_TEST_HAVE_QOL_PANELS
/* QoL panel isolation vs the press-edge latch: a button tap
 * inside a modal panel, followed by the closing key in the
 * same event drain, must not fire in the game (the latch was
 * ORed in after the panel level suppression), and a button
 * pressed inside the panel and still held at the close must
 * stay suppressed until release, then fire on a fresh press.
 * A tap latched before the panel opens later in the same
 * drain must not surface while the panel is open either. */
static void panel_test_key(int type, int key)
{
    drak_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = (drak_event_type)type;
    ev.key = key;
    CHECK(drak_script_inject(&ev));
}
static void panel_test_mouse(int pressed)
{
    drak_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = DRAK_EVENT_MOUSE_BUTTON;
    ev.mouse_button = 1;
    ev.mouse_pressed = pressed;
    ev.mouse_x = 160;
    ev.mouse_y = 100;
    CHECK(drak_script_inject(&ev));
}
static void panel_test_open(dk_engine_state_t *st)
{
    /* Panels open only on the top-level frame pump. */
    panel_test_key(DRAK_EVENT_KEY_DOWN, 'k');
    panel_test_key(DRAK_EVENT_KEY_UP, 'k');
    dk_engine_frame(st);
}
static void test_qol_panel_latch(dk_engine_state_t *st)
{
    printf("qol panel latch test\n");
    dk_engine_clear_quit();
    dk_engine_set_frame_cap(0);
    drak_script_clear();
    memset(&st->pointer_state, 0, sizeof(st->pointer_state));

    /* Tap inside the panel + closing Escape, one drain. */
    panel_test_open(st);
    panel_test_mouse(1);
    panel_test_mouse(0);
    panel_test_key(DRAK_EVENT_KEY_DOWN, DRAK_KEY_ESCAPE);
    panel_test_key(DRAK_EVENT_KEY_UP, DRAK_KEY_ESCAPE);
    dk_input_pump(st);
    CHECK(st->pointer_state.buttons_b == 0);
    CHECK(st->pointer_state.buttons_a == 0);

    /* Pressed inside, still held at the close: suppressed
     * until release; a fresh press then fires. */
    panel_test_open(st);
    panel_test_mouse(1);
    panel_test_key(DRAK_EVENT_KEY_DOWN, DRAK_KEY_ESCAPE);
    panel_test_key(DRAK_EVENT_KEY_UP, DRAK_KEY_ESCAPE);
    dk_input_pump(st);
    CHECK(st->pointer_state.buttons_b == 0);
    dk_input_pump(st);
    CHECK(st->pointer_state.buttons_b == 0);
    panel_test_mouse(0);
    dk_input_pump(st);
    CHECK(st->pointer_state.buttons_b == 0);
    panel_test_mouse(1);
    dk_input_pump(st);
    CHECK(st->pointer_state.buttons_b == 2);
    panel_test_mouse(0);
    dk_input_pump(st);
    CHECK(st->pointer_state.buttons_b == 0);

    /* Same for a keyboard button (Space) held at the close. */
    panel_test_open(st);
    panel_test_key(DRAK_EVENT_KEY_DOWN, DRAK_KEY_SPACE);
    panel_test_key(DRAK_EVENT_KEY_DOWN, DRAK_KEY_ESCAPE);
    panel_test_key(DRAK_EVENT_KEY_UP, DRAK_KEY_ESCAPE);
    dk_input_pump(st);
    CHECK(st->pointer_state.buttons_b == 0);
    dk_input_pump(st);
    CHECK(st->pointer_state.buttons_b == 0);
    panel_test_key(DRAK_EVENT_KEY_UP, DRAK_KEY_SPACE);
    dk_input_pump(st);
    panel_test_key(DRAK_EVENT_KEY_DOWN, DRAK_KEY_SPACE);
    dk_input_pump(st);
    CHECK(st->pointer_state.buttons_b == 1);
    panel_test_key(DRAK_EVENT_KEY_UP, DRAK_KEY_SPACE);
    dk_input_pump(st);
    CHECK(st->pointer_state.buttons_b == 0);
    st->pointer_state.last_scancode = 0;

    /* Tap latched before the opening key in the same drain
     * does not surface while the panel is open. */
    panel_test_mouse(1);
    panel_test_mouse(0);
    panel_test_key(DRAK_EVENT_KEY_DOWN, 'k');
    panel_test_key(DRAK_EVENT_KEY_UP, 'k');
    dk_engine_frame(st);
    CHECK(st->pointer_state.buttons_b == 0);
    panel_test_key(DRAK_EVENT_KEY_DOWN, DRAK_KEY_ESCAPE);
    panel_test_key(DRAK_EVENT_KEY_UP, DRAK_KEY_ESCAPE);
    dk_input_pump(st);
    CHECK(st->pointer_state.buttons_b == 0);
    drak_script_clear();
}
#endif /* DK_TEST_HAVE_QOL_PANELS */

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
    dk_engine_state_t *st;

    st = (dk_engine_state_t *)calloc(1, sizeof(*st));
    if (!st) {
        fprintf(stderr, "test_engine_main: out of memory\n");
        return 1;
    }
    if (dk_engine_load_dgroup(st, engine_bin) != 0) {
        fprintf(stderr, "test_engine_main: cannot load DGROUP from "
                        "'%s'\n",
                engine_bin);
        free(st);
        return 1;
    }
    dk_engine_set_game_dir(game_dir);
    dk_engine_set_force_speaker(0);
    if (dk_engine_load_save_file(st, perso) != 0) {
        fprintf(stderr, "test_engine_main: cannot load save '%s'\n",
                perso);
        free(st);
        return 1;
    }

    test_event_tick_wiring(st);
    test_extreme_args(st);
    test_speech_gates(st);
    test_copyprotect_gate(st);
    test_frame_order(st);
    test_blob_slot_retention(st);
    test_stage2k_gaps(st);
    test_zones_4_5(st);
    test_input_pump(st);
    /* A fresh state for the headless run (the frame-order test
     * already advanced the counter). */
    free(st);
    st = (dk_engine_state_t *)calloc(1, sizeof(*st));
    if (!st) {
        fprintf(stderr, "test_engine_main: out of memory\n");
        return 1;
    }
    if (dk_engine_load_dgroup(st, engine_bin) != 0) {
        fprintf(stderr, "test_engine_main: cannot load DGROUP from "
                        "'%s'\n",
                engine_bin);
        free(st);
        return 1;
    }
    dk_engine_set_game_dir(game_dir);
    dk_engine_set_force_speaker(0);
    test_headless_run(st, perso);
    test_headless_auto_input(st, perso);
    test_intro_code_entry_pump(st, game_dir);
    test_joystick_intro(st, game_dir);
    test_loader_failures(st, perso, game_dir);
    test_monster_heap_teardown(st);
    test_credits_dragons(engine_bin, game_dir);
#ifdef DK_TEST_HAVE_QOL_PANELS
    test_qol_panel_latch(st);
#endif

    free(st);
    if (failures) {
        printf("test_engine_main: %d FAILURE(S)\n", failures);
        return 1;
    }
    printf("test_engine_main: all checks passed\n");
    return 0;
}
