/* test_engine_matrix.c -- full gameplay matrix (scripted/headless).
 *
 * Usage: test_engine_matrix [engine_bin] [perso_sav] [game_dir] [version]
 *   version is "port", "og" or "enhanced" (CTest passes it; the
 *   default is "port").  It selects only the documented intended
 *   version differences asserted below (poison first tick, night
 *   count); every other cell must behave identically in all three
 *   versions.  The Enhanced build additionally runs the combined
 *   QoL cell (all overlays/systems in one live engine run), which
 *   is compiled in only where the QoL headers exist.
 *
 * Cells (each on a fresh state, scripted input only):
 *   A. Creator -> engine -> save -> reload -> continue, for six
 *      parties: the four class rotations (every class in every
 *      slot) plus fighter/mage and scout/priest sex pairs.  Creator
 *      encode determinism is checked per party.
 *   B. Solo rotations (each member sole survivor) and all six
 *      alive pairs: exit interior, walk, turn, idle, save/reload;
 *      the dead stay dead, the living stay alive.  Solo MALIKA
 *      additionally selects/steps/casts her spell and uses the
 *      temple, exactly as a one-member party.
 *   C. Full-party systems in one run: portrait selection, spell
 *      select/step/cast, temple heal of a wounded member, fresh
 *      poison slot (first-damage timing is the documented
 *      Port-vs-OG/Enhanced difference), poison death of a
 *      1-HP member, save/reload with the corpse persisted.
 *   D. Night clock: dawn transition sets the night-encounter
 *      count (1 Port/OG, 2 Enhanced by default), a full 9-step
 *      clock cycle wraps, and the view-mode transitions fire.
 *   E. Credits, full sequence (not capped): the 40-line scroll
 *      runs to counter 1285, the quit handler fires, a second
 *      consecutive run in the same process repeats exactly and
 *      the blob registry does not grow.
 *   F. Enhanced only: non-default settings (autosave on, wait
 *      ticks, night 3/day, high contrast, large overlay text,
 *      durability warning) with map, party, log, spell grid,
 *      journal, inventory, manual, save panel quicksave + slot
 *      load, wait, pause, speed and a zone_sub autosave all in
 *      one engine run.
 *
 * Choreography rules are the playthrough test's: a Return exit
 * is scheduled before any frame that might enter the 0d1e
 * interior loop, and a click is held for two pumps.
 */
#define _POSIX_C_SOURCE 200809L /* setenv() in main() */

#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "drakkhen/creator.h"
#include "drakkhen/platform.h"
#include "drakkhen/rng.h"
#include "drakkhen/save.h"
#include "drakkhen/script_input.h"
#include "engine_state.h"
#include "main.h"
#include "renderer/renderer.h"
#include "scripts/scripts.h"

#if defined(__has_include)
# if __has_include("drakkhen/qol_settings.h")
#  define DK_MATRIX_HAVE_QOL 1
#  include "drakkhen/qol_log.h"
#  include "drakkhen/qol_pause.h"
#  include "drakkhen/qol_saves.h"
#  include "drakkhen/qol_settings.h"
# endif
#endif

#define DRAKKHEN_DEFAULT_ENGINE_BIN "unpacked/DRAKM.01.bin"
#define DRAKKHEN_DEFAULT_PERSO "tests/data/PERSO.SAV"
#define DRAKKHEN_DEFAULT_GAME_DIR "Drakkhen/game"

static int failures = 0;
static int checks = 0;
static const char *g_version = "port";
static const char *g_section = "";

#define CHECK(cond)                                                       \
    do {                                                                  \
        checks++;                                                         \
        if (!(cond)) {                                                    \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);        \
            failures++;                                                   \
        }                                                                 \
    } while (0)

static int is_port(void) { return strcmp(g_version, "port") == 0; }
static int is_enhanced(void)
{
    return strcmp(g_version, "enhanced") == 0;
}

/* Headless 2b27:01ef stub, as in the playthrough test. */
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

static void ev_key(int type, int key, int delay)
{
    drak_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = (drak_event_type)type;
    ev.key = key;
    drak_script_inject_delayed(&ev, delay);
}

static void ev_mouse(int button, int pressed, int x, int y, int delay)
{
    drak_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = pressed < 0 ? DRAK_EVENT_MOUSE_MOVE
                          : DRAK_EVENT_MOUSE_BUTTON;
    ev.mouse_button = button;
    ev.mouse_pressed = pressed > 0;
    ev.mouse_x = x;
    ev.mouse_y = y;
    drak_script_inject_delayed(&ev, delay);
}

static void press_return(void)
{
    ev_key(DRAK_EVENT_KEY_DOWN, DRAK_KEY_RETURN, 3);
    ev_key(DRAK_EVENT_KEY_UP, DRAK_KEY_RETURN, 6);
}

/* One mouse click through the frame loop, playthrough
 * choreography: press at pump 1, release at pump 3, and the
 * interior-exit Return at pumps 7/10 -- the gap lets the 0d1e
 * loop dispatch with the button released, which is what
 * resets the spell-bar debounce counter (unk_1d0c) between
 * clicks.  A Return at pump 3 exits before that reset and
 * the next spell-bar step click is debounced away. */
static void click(dk_engine_state_t *st, int button, int x, int y)
{
    ev_mouse(0, -1, x, y, 0);
    ev_mouse(button, 1, x, y, 1);
    ev_mouse(button, 0, x, y, 3);
    ev_key(DRAK_EVENT_KEY_DOWN, DRAK_KEY_RETURN, 7);
    ev_key(DRAK_EVENT_KEY_UP, DRAK_KEY_RETURN, 10);
    (void)dk_engine_run_frames(st, 4);
}

#ifdef DK_MATRIX_HAVE_QOL
/* One key tap through the frame loop (down, hold two pumps,
 * up).  No Return is scheduled: a Return delivered after the
 * tap frames enters the 0d1e interior loop on a later cell's
 * frames and traps it (observed with F1/F2 taps), and in the
 * Enhanced spell grid a stray Return would select a spell. */
static void tap_key(dk_engine_state_t *st, int key)
{
    ev_key(DRAK_EVENT_KEY_DOWN, key, 0);
    ev_key(DRAK_EVENT_KEY_UP, key, 2);
    (void)dk_engine_run_frames(st, 3);
}

/* Enhanced auto-pause (default on) fires on a low-HP/death edge
 * and gates the game tick, so a scripted click pumped while
 * auto-paused never dispatches.  That is intended QoL, not a
 * temple defect: run one frame so the edge is observed, then
 * resume with F10 exactly as a player would. */
static void resume_if_paused(dk_engine_state_t *st)
{
    dk_engine_frame(st);
    if (dk_qol_pause_is_paused(dk_qol_pause_global()))
        tap_key(st, DRAK_KEY_F10);
}
#endif

static void hold_key(dk_engine_state_t *st, int key, int frames)
{
    ev_key(DRAK_EVENT_KEY_DOWN, key, 0);
    drak_script_set_key(key, 1);
    (void)dk_engine_run_frames(st, frames);
    ev_key(DRAK_EVENT_KEY_UP, key, 0);
    drak_script_set_key(key, 0);
}

static void matrix_watchdog_abort(void *ctx)
{
    longjmp(*(jmp_buf *)ctx, 1);
}

/* Idle frames with the headless auto-input enabled, exactly as
 * the CLI headless run does: an ambient encounter can open a
 * dialogue wait mid-idle (observed ~35 frames into an idle
 * creator party), and the auto-Return tap is the faithful
 * player input that leaves it.  The watchdog turns a wait
 * Return cannot satisfy into a test failure, not a hang. */
static void idle_frames(dk_engine_state_t *st, int n)
{
    jmp_buf abort_jump;
    volatile int aborted = 0;
    dk_engine_set_headless_auto_input(1, matrix_watchdog_abort,
                                      &abort_jump);
    if (setjmp(abort_jump) != 0)
        aborted = 1;
    else
        (void)dk_engine_run_frames(st, n);
    dk_engine_set_headless_auto_input(0, NULL, NULL);
    CHECK(aborted == 0);
    dk_engine_clear_quit();
}

/* Fresh state through the resume path.  When alive_mask >= 0 the
 * party is edited after the save load and before resume_init, so
 * the resume sees exactly the doctored party a save file with
 * those HP values would present (a probe state, labelled as
 * such: it proves engine behaviour for solo/pair parties, it is
 * not a playthrough claim). */
static dk_engine_state_t *fresh_state(const char *engine_bin,
                                      const char *perso,
                                      const char *game_dir,
                                      int alive_mask, int current)
{
    dk_engine_state_t *st =
        (dk_engine_state_t *)calloc(1, sizeof(*st));
    int i;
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
    if (alive_mask >= 0) {
        for (i = 0; i < 4; i++)
            if (!(alive_mask & (1 << i)))
                st->party_records[i].hp_cur = 0;
        if (current >= 0)
            st->current_char_index = current;
    }
    /* Simulate a fresh process for the script buffers: a prior
     * cell's OBJET vars/chunk must not be live when 1205 runs
     * the zone entry script, or it grants the palace +400 XP
     * to this cell's party (the resume path loads vars only
     * after 1205, exactly to avoid that grant). */
    dk_eng_script_free_chunk(st);
    dk_eng_script_free_vars(st);
    dk_engine_resume_init(st);
    dk_eng_FUN_1055_0f1e(st);
    dk_eng_FUN_13ad_1205(st, (int)st->save_globals.zone);
    if (dk_engine_resume_load_script_state(st) != 0) {
        free(st);
        return NULL;
    }
    dk_engine_clear_quit();
    drak_script_clear();
    return st;
}

static void exit_interior(dk_engine_state_t *st)
{
    press_return();
    (void)dk_engine_run_frames(st, 1);
    CHECK((dg16(st, 0x030A) & 0x10u) == 0);
}

static int total_jades(const dk_engine_state_t *st)
{
    int i, g = 0;
    for (i = 0; i < 4; i++)
        g += (int)st->party_records[i].jades;
    return g;
}

/* Save, reload into a bare state, and check the party HP row. */
static void check_save_reload_hp(dk_engine_state_t *st,
                                 const char *engine_bin,
                                 const char *game_dir,
                                 const char *path)
{
    dk_engine_state_t *re =
        (dk_engine_state_t *)calloc(1, sizeof(*re));
    int i;
    CHECK(re != NULL);
    if (!re)
        return;
    CHECK(dk_engine_write_save_file(st, path) == 0);
    dk_engine_load_dgroup(re, engine_bin);
    dk_engine_set_game_dir(game_dir);
    CHECK(dk_engine_load_save_file(re, path) == 0);
    for (i = 0; i < 4; i++)
        CHECK(re->party_records[i].hp_cur ==
              st->party_records[i].hp_cur);
    free(re);
    remove(path);
}

/* ---------------------------------------------------------------- */
/* A. Creator -> engine -> save -> reload -> continue.              */
/* ---------------------------------------------------------------- */

static void creator_cell(const char *engine_bin, const char *game_dir,
                         const uint8_t classes[4],
                         const int female[4], const char *tag)
{
    static const char *names[4] = { "ALPHA", "BRAVO", "CHARLIE",
                                    "DELTA" };
    dk_creator_script_t script;
    dk_char_record_t party[4];
    uint8_t img_a[DK_PERSO_SIZE], img_b[DK_PERSO_SIZE];
    char path[128];
    dk_engine_state_t *st;
    int i, h0;

    memset(&script, 0, sizeof(script));
    for (i = 0; i < 4; i++) {
        script.chars[i].class_mask = classes[i];
        script.chars[i].female = female[i] != 0;
        snprintf(script.chars[i].name, sizeof(script.chars[i].name),
                 "%s", names[i]);
        script.chars[i].spins = (uint32_t)(10 + 17 * i);
        script.chars[i].assign[0] = (uint8_t)((i + 0) % 5);
        script.chars[i].assign[1] = (uint8_t)((i + 1) % 5);
        script.chars[i].assign[2] = (uint8_t)((i + 2) % 5);
        script.chars[i].assign[3] = (uint8_t)((i + 3) % 5);
        script.chars[i].assign[4] = (uint8_t)((i + 4) % 5);
    }
    /* Determinism: the same script builds the same party and the
     * same encoded save, twice. */
    CHECK(dk_creator_build_party(&script, party) == 0);
    CHECK(dk_creator_encode_save(party, false, img_a) == 0);
    {
        dk_char_record_t party2[4];
        CHECK(dk_creator_build_party(&script, party2) == 0);
        CHECK(dk_creator_encode_save(party2, false, img_b) == 0);
        CHECK(memcmp(img_a, img_b, DK_PERSO_SIZE) == 0);
    }
    for (i = 0; i < 4; i++) {
        CHECK(party[i].hp_cur > 0);
        CHECK(party[i].level == 1);
        CHECK(party[i].class_mask == classes[i]);
    }
    snprintf(path, sizeof(path), "drakkhen_test_matrix_%s.sav", tag);
    CHECK(dk_creator_write_save(party, path) == 0);

    /* The created party enters the engine, walks, turns, saves,
     * reloads and continues with names/classes/HP intact. */
    printf("matrix A %s entering engine\n", tag); fflush(stdout);
    st = fresh_state(engine_bin, path, game_dir, -1, -1);
    CHECK(st != NULL);
    if (!st) {
        remove(path);
        return;
    }
    for (i = 0; i < 4; i++) {
        CHECK(strncmp(st->party_records[i].name, names[i], 6) == 0);
        CHECK(st->party_records[i].hp_cur == party[i].hp_cur);
    }
    exit_interior(st);
    printf("matrix A %s interior exited\n", tag); fflush(stdout);
    h0 = (int)st->save_globals.heading;
    printf("matrix A %s pos %d,%d heading %d 030a %04x\n", tag,
           (int)st->save_globals.x, (int)st->save_globals.y,
           (int)st->save_globals.heading, dg16(st, 0x030A));
    fflush(stdout);
    hold_key(st, DRAK_KEY_UP, 30);
    printf("matrix A %s walked pos %d,%d\n", tag,
           (int)st->save_globals.x, (int)st->save_globals.y);
    fflush(stdout);
    hold_key(st, DRAK_KEY_RIGHT, 10);
    CHECK((int)st->save_globals.heading - h0 == 20);
    for (i = 0; i < 4; i++)
        CHECK(st->party_records[i].hp_cur > 0);
    check_save_reload_hp(st, engine_bin, game_dir,
                         "drakkhen_test_matrix_rt.sav");
    printf("matrix A %s save/reload done\n", tag); fflush(stdout);
    /* Continue after the reload point: more frames, no hang. */
    idle_frames(st, 60);
    for (i = 0; i < 4; i++)
        CHECK(st->party_records[i].hp_cur > 0);
    free(st);
    remove(path);
    printf("matrix A creator %s ok\n", tag); fflush(stdout);
}

static void test_creator(const char *engine_bin, const char *game_dir)
{
    static const uint8_t base[4] = { 1, 2, 4, 8 };
    int r, i;
    for (r = 0; r < 4; r++) {
        uint8_t classes[4];
        int female[4];
        char tag[16];
        for (i = 0; i < 4; i++) {
            classes[i] = base[(i + r) % 4];
            female[i] = (i + r) % 2;
        }
        snprintf(tag, sizeof(tag), "rot%d", r);
        creator_cell(engine_bin, game_dir, classes, female, tag);
    }
    {
        static const uint8_t fm[4] = { 1, 1, 4, 4 };
        static const int ff[4] = { 1, 0, 1, 0 };
        static const uint8_t sp[4] = { 2, 2, 8, 8 };
        static const int sf[4] = { 0, 1, 0, 1 };
        creator_cell(engine_bin, game_dir, fm, ff, "fightmage");
        creator_cell(engine_bin, game_dir, sp, sf, "scoutpriest");
    }
}

/* ---------------------------------------------------------------- */
/* B. Solo rotations and alive pairs.                               */
/* ---------------------------------------------------------------- */

static void solo_pair_cell(const char *engine_bin, const char *perso,
                           const char *game_dir, int alive_mask)
{
    int current = 0, i, h0;
    dk_engine_state_t *st;
    while (current < 4 && !(alive_mask & (1 << current)))
        current++;
    st = fresh_state(engine_bin, perso, game_dir, alive_mask,
                     current);
    CHECK(st != NULL);
    if (!st)
        return;
    exit_interior(st);
    h0 = (int)st->save_globals.heading;
    hold_key(st, DRAK_KEY_UP, 30);
    hold_key(st, DRAK_KEY_RIGHT, 10);
    idle_frames(st, 60);
    CHECK((int)st->save_globals.heading - h0 == 20);
    for (i = 0; i < 4; i++) {
        if (alive_mask & (1 << i))
            CHECK(st->party_records[i].hp_cur > 0);
        else
            CHECK(st->party_records[i].hp_cur == 0);
    }
    check_save_reload_hp(st, engine_bin, game_dir,
                         "drakkhen_test_matrix_solo.sav");
    free(st);
    printf("matrix B alive_mask %d ok\n", alive_mask);
}

static void test_solo_pairs(const char *engine_bin, const char *perso,
                            const char *game_dir)
{
    int i, j;
    if (g_section[0] != 'S')
    for (i = 0; i < 4; i++)
        solo_pair_cell(engine_bin, perso, game_dir, 1 << i);
    if (g_section[0] != 'S')
    for (i = 0; i < 4; i++)
        for (j = i + 1; j < 4; j++)
            solo_pair_cell(engine_bin, perso, game_dir,
                           (1 << i) | (1 << j));

    /* Solo MALIKA (member 2) with spell + temple, the honest
     * run's shape in miniature. */
    {
        dk_engine_state_t *st = fresh_state(engine_bin, perso,
                                            game_dir, 1 << 2, 2);
        int gold0, mp0;
        CHECK(st != NULL);
        if (!st)
            return;
        exit_interior(st);
        /* Select MALIKA / leave weapon mode (right-click her
         * spell-bar row), step the spell, cast it. */
        click(st, 3, 40, 173);
        printf("matrix B solo MALIKA select cur %d eff %08x "
               "spell %d mp %d 1d0c %u 032a %04x 030a %04x\n",
               st->current_char_index,
               (unsigned)st->party_records[2].effect_flags,
               (int)st->party_records[2].unk_54[1],
               (int)st->party_records[2].mp_cur,
               (unsigned)st->unk_1d0c, dg16(st, 0x032A),
               dg16(st, 0x030A));
        fflush(stdout);
        CHECK(st->current_char_index == 2);
        CHECK((st->party_records[2].effect_flags & 0x10u) == 0);
        click(st, 1, 40, 173);
        printf("matrix B solo MALIKA stepped spell %d mp %d\n",
               (int)st->party_records[2].unk_54[1],
               (int)st->party_records[2].mp_cur);
        fflush(stdout);
        CHECK(st->party_records[2].unk_54[1] == 3);
        /* Relative MP: Enhanced QoL regen may have raised MP
         * above the fixture 16 before this cell in a full run;
         * the cast itself must still cost exactly 3. */
        mp0 = (int)st->party_records[2].mp_cur;
        CHECK(mp0 >= 13);
        click(st, 3, 160, 60);
        printf("matrix B solo MALIKA cast mp %d -> %d level %d "
               "xp %u pos %d,%d zone %d sub %d\n", mp0,
               (int)st->party_records[2].mp_cur,
               (int)st->party_records[2].level,
               (unsigned)st->party_records[2].experience,
               (int)st->save_globals.x, (int)st->save_globals.y,
               (int)st->save_globals.zone, (int)st->zone_sub);
        fflush(stdout);
        CHECK((int)st->party_records[2].mp_cur == mp0 - 3);
        /* Temple service: a dead member's portrait charges
         * nothing; MALIKA's own portrait (third zone) charges
         * the level-1 price once. */
        gold0 = total_jades(st);
#ifdef DK_MATRIX_HAVE_QOL
        resume_if_paused(st);
#endif
        ((unsigned char *)st)[0x30B] |= 0x04;
        click(st, 1, 15, 27);
        ((unsigned char *)st)[0x30B] &= ~0x04u;
        printf("matrix B solo MALIKA temple dead-portrait gold "
               "%d -> %d hp %d\n", gold0, total_jades(st),
               (int)st->party_records[2].hp_cur);
        CHECK(total_jades(st) == gold0);
#ifdef DK_MATRIX_HAVE_QOL
        resume_if_paused(st);
#endif
        ((unsigned char *)st)[0x30B] |= 0x04;
        click(st, 1, 47, 27); /* zone 4: member 2 portrait */
        ((unsigned char *)st)[0x30B] &= ~0x04u;
        printf("matrix B solo MALIKA temple own-portrait gold "
               "%d -> %d hp %d\n", gold0, total_jades(st),
               (int)st->party_records[2].hp_cur);
        CHECK(total_jades(st) == gold0 - 5);
        CHECK(st->party_records[2].hp_cur > 0);
        CHECK(st->party_records[0].hp_cur == 0);
        CHECK(st->party_records[1].hp_cur == 0);
        CHECK(st->party_records[3].hp_cur == 0);
        free(st);
    }
}

/* ---------------------------------------------------------------- */
/* C. Full-party systems: select, cast, temple, poison, death.      */
/* ---------------------------------------------------------------- */

static void set_poison(dk_char_record_t *rec, uint16_t duration,
                       uint8_t countdown)
{
    memset(&rec->effects[0], 0, sizeof(rec->effects[0]));
    rec->effects[0].duration = duration;
    rec->effects[0].spell_idx = 29; /* hidden poison slot */
    rec->effects[0].rec_0d = 24;    /* poison effect id */
    rec->effects[0].fired_once = countdown;
}

static void test_party_systems(const char *engine_bin,
                               const char *perso,
                               const char *game_dir)
{
    dk_engine_state_t *st =
        fresh_state(engine_bin, perso, game_dir, -1, -1);
    int i, gold0, hp0, frames;
    CHECK(st != NULL);
    if (!st)
        return;
    exit_interior(st);

    /* Portrait left-clicks select each member in turn (zones
     * 2-5: (15,27), (15,105), (47,27), (47,105)).  F1-F4 are
     * processed by 261b inside the interior loop, not by the
     * top-level frame, so portrait clicks are the open-world
     * selection path. */
    {
        static const int px[4] = { 15, 15, 47, 47 };
        static const int py[4] = { 27, 105, 27, 105 };
        for (i = 0; i < 4; i++) {
            click(st, 1, px[i], py[i]);
            printf("matrix C portrait %d cur %d\n", i,
                   st->current_char_index);
            fflush(stdout);
            CHECK(st->current_char_index == i);
        }
    }

    /* MALIKA spell select/step/cast (playthrough choreography). */
    click(st, 3, 40, 173);
    CHECK(st->current_char_index == 2);
    click(st, 1, 40, 173);
    CHECK(st->party_records[2].unk_54[1] == 3);
    {
        int mp0 = (int)st->party_records[2].mp_cur;
        click(st, 3, 160, 60);
        CHECK((int)st->party_records[2].mp_cur == mp0 - 3);
    }

    /* Temple heal: wound member 0, pay the level-1 price, and
     * observe the heal (the playthrough only checks the capped
     * full-HP payment). */
    st->party_records[0].hp_cur = 10;
    gold0 = total_jades(st);
    ((unsigned char *)st)[0x30B] |= 0x04;
    printf("matrix C temple pre-click 030a %04x cur %d\n",
           dg16(st, 0x030A), st->current_char_index);
    fflush(stdout);
#ifdef DK_MATRIX_HAVE_QOL
    /* Wounding to 10/43 crosses the auto-pause low-HP edge in
     * Enhanced; resume as a player would before clicking. */
    resume_if_paused(st);
#endif
    click(st, 1, 15, 27);
    ((unsigned char *)st)[0x30B] &= ~0x04u;
    printf("matrix C temple hp %d gold %d -> %d 030a %04x\n",
           (int)st->party_records[0].hp_cur, gold0,
           total_jades(st), dg16(st, 0x030A));
    CHECK(total_jades(st) == gold0 - 5);
    CHECK(st->party_records[0].hp_cur > 10);

    /* Fresh poison slot on member 1 (countdown 0, as the slot
     * builder creates it).  Documented difference: the Port
     * keeps the original wrap (first damage on handler tick
     * 256); OG/Enhanced initialise the countdown to 40-49, so
     * first damage lands on tick 41-50.  Effect handlers tick
     * in the 13ad:1180 frame dispatcher (the interior/zone
     * loop step; the open-world top loop does not run it), so
     * drive the dispatcher and count its calls. */
    hp0 = (int)st->party_records[1].hp_cur;
    set_poison(&st->party_records[1], 50, 0);
    frames = 0;
    while (frames < 400 &&
           (int)st->party_records[1].hp_cur == hp0) {
        dk_eng_FUN_13ad_1180(st);
        frames++;
    }
    printf("matrix C poison first damage after %d dispatcher "
           "calls (hp %d -> %d, countdown %d)\n",
           frames, hp0, (int)st->party_records[1].hp_cur,
           (int)st->party_records[1].effects[0].fired_once);
    CHECK((int)st->party_records[1].hp_cur == hp0 - 1);
    if (is_port())
        CHECK(frames == 256);
    else
        CHECK(frames >= 41 && frames <= 50);

    /* Poison death (fresh state, so the member-1 poison above
     * cannot interfere): member 3 at 1 HP with the countdown
     * about to fire dies on the first dispatcher call; the
     * rest of the party lives, and the corpse persists
     * through save/reload. */
    free(st);
    st = fresh_state(engine_bin, perso, game_dir, -1, -1);
    CHECK(st != NULL);
    if (!st)
        return;
    exit_interior(st);
    st->party_records[3].hp_cur = 1;
    set_poison(&st->party_records[3], 50, 1);
    frames = 0;
    while (frames < 200 && st->party_records[3].hp_cur != 0) {
        dk_eng_FUN_13ad_1180(st);
        frames++;
    }
    printf("matrix C poison death after %d dispatcher calls\n",
           frames);
    CHECK(frames == 1);
    CHECK(st->party_records[3].hp_cur == 0);
    CHECK(st->party_records[0].hp_cur > 0);
    CHECK(st->party_records[2].hp_cur > 0);
    check_save_reload_hp(st, engine_bin, game_dir,
                         "drakkhen_test_matrix_party.sav");
    free(st);
    printf("matrix C party systems ok\n");
}

/* ---------------------------------------------------------------- */
/* D. Night clock.                                                  */
/* ---------------------------------------------------------------- */

static void test_night_clock(const char *engine_bin,
                             const char *perso, const char *game_dir)
{
    dk_engine_state_t *st =
        fresh_state(engine_bin, perso, game_dir, -1, -1);
    int i, expect_night = is_enhanced() ? 2 : 1;
    CHECK(st != NULL);
    if (!st)
        return;
    /* Dawn transition: clock 0 -> 1 arms the night count. */
    st->unk_6984 = 1;
    st->save_globals.clock_a = 0;
    st->save_globals.clock_tick = 10000;
    st->save_globals.unk_e2 = 0;
    ((unsigned char *)st)[0x300] = 0;
    ((unsigned char *)st)[0x301] = 0;
    dk_eng_FUN_1055_015c(st);
    CHECK(st->save_globals.clock_a == 1);
    CHECK(st->save_globals.unk_e2 == expect_night);
    CHECK((int16_t)dg16(st, 0x0300) == -1);
    /* Full cycle: eight more forced advances wrap 1 -> ... -> 0. */
    for (i = 0; i < 8; i++) {
        st->save_globals.clock_tick = 10000;
        dk_eng_FUN_1055_015c(st);
    }
    CHECK(st->save_globals.clock_a == 0);
    /* Dusk transition: clock 5 -> 6 with view_mode 2. */
    st->save_globals.clock_a = 5;
    st->save_globals.clock_tick = 10000;
    ((unsigned char *)st)[0x300] = 2;
    ((unsigned char *)st)[0x301] = 0;
    dk_eng_FUN_1055_015c(st);
    CHECK(st->save_globals.clock_a == 6);
    CHECK((int16_t)dg16(st, 0x0300) == 1);
    free(st);
    printf("matrix D night clock ok (night count %d)\n",
           expect_night);
}

/* ---------------------------------------------------------------- */
/* E. Credits, full sequence, twice.                                */
/* ---------------------------------------------------------------- */

static void credits_run(const char *engine_bin, const char *game_dir,
                        int *blob_count_out)
{
    dk_engine_state_t *st =
        (dk_engine_state_t *)calloc(1, sizeof(*st));
    uint8_t *backup = (uint8_t *)calloc(1, 65536);
    uint8_t *font = (uint8_t *)calloc(1, 1024);
    uint8_t *visible = (uint8_t *)calloc(1, 64000);
    dk_farptr_t backup_fp, font_fp, visible_fp;
    jmp_buf abort_jump;
    volatile int aborted = 0;
    volatile long nz = 0;
    int i;
    uint8_t *fb;

    CHECK(st != NULL && backup != NULL && font != NULL &&
          visible != NULL);
    if (!st || !backup || !font || !visible) {
        free(st); free(backup); free(font); free(visible);
        return;
    }
    CHECK(dk_engine_load_dgroup(st, engine_bin) == 0);
    dk_engine_set_game_dir(game_dir);
    dk_engine_set_force_speaker(0);
    st->filename_table_ptr.offset = 0x1A30;
    st->filename_table_ptr.segment = DK_DGROUP_SEG;
    backup_fp = dk_eng_renderer_register_blob(backup, 65536);
    CHECK(backup_fp.segment != 0);
    st->unk_6766 = backup_fp;
    font_fp = dk_eng_renderer_register_blob(font, 1024);
    CHECK(font_fp.segment != 0);
    st->unk_59d8 = font_fp.offset;
    st->unk_59da = font_fp.segment;
    st->frame_buffer_ptr = (dk_farptr_t){ 0, 0xA000 };
    visible_fp = dk_eng_renderer_register_blob(visible, 64000);
    CHECK(visible_fp.segment != 0);
    st->visible_page_ptr = visible_fp;
    memset(dk_eng_renderer_target(), 0, 64000);

    /* Uncapped scroll (cap far above the 1285 steps) with the
     * headless auto-input satisfying the final key wait: the
     * whole 40-line credits sequence runs to completion. */
    dk_engine_clear_quit();
    dk_engine_set_frame_cap(100000);
    drak_script_clear();
    dk_engine_set_headless_auto_input(1, matrix_watchdog_abort,
                                      &abort_jump);
    if (setjmp(abort_jump) != 0)
        aborted = 1;
    else
        dk_eng_FUN_1055_12b9(st);
    dk_engine_set_headless_auto_input(0, NULL, NULL);
    dk_engine_set_frame_cap(0);
    CHECK(aborted == 0);
    printf("matrix E credits 4960=%u 4966=%u quit=%d blobs=%d\n",
           (unsigned)st->unk_4960, (unsigned)st->unk_4966,
           dk_engine_quit_requested(),
           dk_eng_renderer_blob_count());
    CHECK(st->unk_4960 == 1280);
    CHECK(st->unk_4966 == 1285);
    CHECK(dk_engine_quit_requested() != 0);
    fb = dk_eng_renderer_target();
    for (i = 0; i < 64000; i++)
        if (fb[i])
            nz++;
    CHECK(nz > 1000);
    if (blob_count_out)
        *blob_count_out = dk_eng_renderer_blob_count();
    dk_engine_clear_quit();
    drak_script_clear();
    dk_eng_renderer_unregister_blob(backup_fp);
    dk_eng_renderer_unregister_blob(font_fp);
    dk_eng_renderer_unregister_blob(visible_fp);
    free(backup);
    free(font);
    free(visible);
    free(st);
}

static void test_credits(const char *engine_bin, const char *game_dir)
{
    int blobs1 = -1, blobs2 = -1;
    credits_run(engine_bin, game_dir, &blobs1);
    credits_run(engine_bin, game_dir, &blobs2);
    /* The second run must not leak blob-registry slots. */
    CHECK(blobs1 > 0);
    CHECK(blobs2 == blobs1);
    printf("matrix E credits twice ok (blobs %d -> %d)\n", blobs1,
           blobs2);
}

/* ---------------------------------------------------------------- */
/* F. Enhanced combined QoL run.                                    */
/* ---------------------------------------------------------------- */

#ifdef DK_MATRIX_HAVE_QOL
static int file_exists(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return 0;
    fclose(f);
    return 1;
}

/* Whole-file backup/restore for the game-dir save trio: the
 * panel load writes the loaded trio back as the stock save in
 * the game directory, which would poison every later cell/run
 * that resumes script state from that directory (observed:
 * palace/level-2 state leaking into the solo cell). */
static unsigned char *read_whole_file(const char *path, long *len_out)
{
    FILE *f = fopen(path, "rb");
    long len;
    unsigned char *buf;
    if (!f)
        return NULL;
    if (fseek(f, 0, SEEK_END) != 0 || (len = ftell(f)) < 0 ||
        fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return NULL;
    }
    buf = (unsigned char *)malloc(len > 0 ? (size_t)len : 1);
    if (!buf || (len > 0 &&
                 fread(buf, 1, (size_t)len, f) != (size_t)len)) {
        free(buf);
        fclose(f);
        return NULL;
    }
    fclose(f);
    *len_out = len;
    return buf;
}

static void write_whole_file(const char *path,
                             const unsigned char *buf, long len)
{
    FILE *f = fopen(path, "wb");
    if (!f)
        return;
    if (len > 0)
        (void)fwrite(buf, 1, (size_t)len, f);
    fclose(f);
}

static void test_enhanced_combined(const char *engine_bin,
                                   const char *perso,
                                   const char *game_dir)
{
    qol_settings_t settings;
    dk_engine_state_t *st;
    char path[1024];
    int log0, hp0;
    uint16_t clock0;
    static const char *const trio_names[3] = {
        "PERSO.SAV", "OBJET.SAV", "ACTIV.SAV"
    };
    unsigned char *trio_backup[3] = { NULL, NULL, NULL };
    long trio_len[3] = { 0, 0, 0 };
    int ti2;

    /* Non-default settings across every group at once. */
    qol_settings_defaults(&settings);
    settings.help.autosave_enabled = true;
    settings.help.wait_ticks = 30;
    settings.help.durability_warning = true;
    settings.difficulty.night_encounters_per_day = 3;
    settings.accessibility.high_contrast_overlays = true;
    settings.accessibility.overlay_text_scale = 2;
    settings.movement.run_enabled = true;
    settings.movement.strafe_enabled = true;
    qol_settings_set_current(&settings);
    CHECK(qol_settings_current()->help.autosave_enabled);
    CHECK(qol_settings_current()->difficulty
              .night_encounters_per_day == 3);

    for (ti2 = 0; ti2 < 3; ti2++) {
        snprintf(path, sizeof(path), "%s/%s", game_dir,
                 trio_names[ti2]);
        trio_backup[ti2] = read_whole_file(path, &trio_len[ti2]);
    }

    /* Isolate slot assertions from trios left in the writable
     * game copy by earlier runs. */
    {
        static const char *const slots[] = {
            "quicksave", "autosave1", "autosave2", "autosave3"
        };
        static const char *const trio[] = {
            "PERSO.SAV", "OBJET.SAV", "ACTIV.SAV"
        };
        size_t si, ti;
        for (si = 0; si < sizeof(slots) / sizeof(slots[0]); si++)
            for (ti = 0; ti < sizeof(trio) / sizeof(trio[0]); ti++) {
                snprintf(path, sizeof(path), "%s/%s/%s",
                         game_dir, slots[si], trio[ti]);
                (void)remove(path);
            }
    }
    st = fresh_state(engine_bin, perso, game_dir, -1, -1);
    CHECK(st != NULL);
    if (!st) {
        for (ti2 = 0; ti2 < 3; ti2++)
            free(trio_backup[ti2]);
        qol_settings_reset_current();
        return;
    }
    exit_interior(st);
    hold_key(st, DRAK_KEY_UP, 20);
    printf("matrix F after walk pos %d,%d heading %d 030a %04x "
           "log %d\n", (int)st->save_globals.x,
           (int)st->save_globals.y,
           (int)st->save_globals.heading, dg16(st, 0x030A),
           dk_qol_log_count(dk_qol_log_global()));
    fflush(stdout);

    /* Every overlay opens and closes over the live scene. */
    tap_key(st, 'm');            /* map + compass */
    tap_key(st, 'm');
    tap_key(st, DRAK_KEY_TAB);   /* party overview */
    tap_key(st, DRAK_KEY_TAB);
    tap_key(st, 'g');            /* message log */
    tap_key(st, 'g');
    tap_key(st, 'f');            /* quest journal */
    tap_key(st, 'f');
    tap_key(st, 'e');            /* manual */
    tap_key(st, DRAK_KEY_RIGHT); /* manual page turn */
    tap_key(st, 'e');
    tap_key(st, 'p');            /* inventory pack panel */
    tap_key(st, DRAK_KEY_RIGHT);
    tap_key(st, DRAK_KEY_TAB);
    tap_key(st, 'p');

    /* Spell grid: open for MALIKA, move, Enter selects (never
     * casts: MP unchanged), overlay closes. */
    click(st, 1, 47, 27); /* MALIKA portrait */
    CHECK(st->current_char_index == 2);
    {
        int mp0 = (int)st->party_records[2].mp_cur;
        tap_key(st, 'k');
        tap_key(st, DRAK_KEY_RIGHT);
        tap_key(st, DRAK_KEY_RIGHT);
        tap_key(st, DRAK_KEY_RETURN);
        CHECK((int)st->party_records[2].mp_cur == mp0);
        CHECK(st->party_records[2].unk_54[1] == 3);
        printf("matrix F spell grid selected %d mp %d\n",
               (int)st->party_records[2].unk_54[1], mp0);
    }

    /* Wait: the clock advances and the log records it. */
    log0 = dk_qol_log_count(dk_qol_log_global());
    clock0 = st->save_globals.clock_tick;
    tap_key(st, '.');
    printf("matrix F wait clock_tick %u -> %u log %d -> %d\n",
           (unsigned)clock0,
           (unsigned)st->save_globals.clock_tick, log0,
           dk_qol_log_count(dk_qol_log_global()));
    CHECK(dk_qol_log_count(dk_qol_log_global()) > log0);

    /* Pause gates the world; resume restores it.  Speed cycles. */
    {
        int x0 = (int)st->save_globals.x;
        int h0 = (int)st->save_globals.heading;
        tap_key(st, DRAK_KEY_F10);
        hold_key(st, DRAK_KEY_RIGHT, 10);
        CHECK((int)st->save_globals.heading == h0);
        CHECK((int)st->save_globals.x == x0);
        tap_key(st, DRAK_KEY_F10);
        hold_key(st, DRAK_KEY_RIGHT, 10);
        CHECK((int)st->save_globals.heading != h0);
        tap_key(st, DRAK_KEY_F12);
        tap_key(st, DRAK_KEY_F12);
    }

    /* Save panel quicksave writes the trio under the game dir. */
    hp0 = (int)st->party_records[0].hp_cur;
    tap_key(st, 'a');
    tap_key(st, 'q'); /* arm quicksave */
    tap_key(st, 'q'); /* confirm quicksave */
    tap_key(st, 'a');
    snprintf(path, sizeof(path), "%s/quicksave/PERSO.SAV",
             game_dir);
    CHECK(file_exists(path));
    snprintf(path, sizeof(path), "%s/quicksave/OBJET.SAV",
             game_dir);
    CHECK(file_exists(path));
    snprintf(path, sizeof(path), "%s/quicksave/ACTIV.SAV",
             game_dir);
    CHECK(file_exists(path));

    /* Zone_sub change with autosave on writes a rotating
     * autosave trio at the next top-level frame. */
    st->zone_sub = (uint8_t)(st->zone_sub + 1);
    idle_frames(st, 10);
    {
        int found = 0, i;
        for (i = 1; i <= 3; i++) {
            snprintf(path, sizeof(path),
                     "%s/autosave%d/PERSO.SAV", game_dir, i);
            if (file_exists(path))
                found++;
        }
        printf("matrix F autosave trios found %d\n", found);
        CHECK(found >= 1);
    }

    /* Wound the party, then load the quicksave back through
     * the panel (cursor down to the quicksave row, L twice):
     * HP returns to the quicksaved value and overlays close. */
    st->party_records[0].hp_cur = 1;
    log0 = dk_qol_log_count(dk_qol_log_global());
    dk_engine_frame(st);
    dk_engine_frame(st);
    CHECK(dk_qol_log_count(dk_qol_log_global()) > log0);
    tap_key(st, DRAK_KEY_F10);   /* resume from auto-pause */
    tap_key(st, 'a');
    {
        int i;
        for (i = 0; i < 8; i++)
            tap_key(st, DRAK_KEY_DOWN);
    }
    tap_key(st, 'l');
    /* The load runs the original drive-selection dialogue
     * (F2 = hard disk) and a message wait inside the confirm
     * pump; schedule those keys into the nested wait.  The
     * confirm key-down must be queued FIRST: the script FIFO
     * delivers strictly in order, so a future-due F2 queued
     * ahead of it would block the confirm itself. */
    ev_key(DRAK_EVENT_KEY_DOWN, 'l', 0);
    ev_key(DRAK_EVENT_KEY_DOWN, DRAK_KEY_F2, 20);
    ev_key(DRAK_EVENT_KEY_UP, DRAK_KEY_F2, 26);
    ev_key(DRAK_EVENT_KEY_DOWN, DRAK_KEY_RETURN, 40);
    ev_key(DRAK_EVENT_KEY_UP, DRAK_KEY_RETURN, 46);
    ev_key(DRAK_EVENT_KEY_UP, 'l', 50);
    idle_frames(st, 10);
    printf("matrix F quickload hp %d (quicksaved %d)\n",
           (int)st->party_records[0].hp_cur, hp0);
    CHECK((int)st->party_records[0].hp_cur == hp0);

    /* Night count follows the configured 3/day. */
    st->unk_6984 = 1;
    st->save_globals.clock_a = 0;
    st->save_globals.clock_tick = 10000;
    st->save_globals.unk_e2 = 0;
    ((unsigned char *)st)[0x300] = 0;
    ((unsigned char *)st)[0x301] = 0;
    dk_eng_FUN_1055_015c(st);
    CHECK(st->save_globals.unk_e2 == 3);

    free(st);
    for (ti2 = 0; ti2 < 3; ti2++) {
        if (trio_backup[ti2]) {
            snprintf(path, sizeof(path), "%s/%s", game_dir,
                     trio_names[ti2]);
            write_whole_file(path, trio_backup[ti2],
                             trio_len[ti2]);
            free(trio_backup[ti2]);
        }
    }
    qol_settings_reset_current();
    printf("matrix F enhanced combined ok\n");
}
#endif /* DK_MATRIX_HAVE_QOL */

int main(int argc, char **argv)
{
    const char *engine_bin =
        argc > 1 ? argv[1] : DRAKKHEN_DEFAULT_ENGINE_BIN;
    const char *perso =
        argc > 2 ? argv[2] : DRAKKHEN_DEFAULT_PERSO;
    const char *game_dir =
        argc > 3 ? argv[3] : DRAKKHEN_DEFAULT_GAME_DIR;
    if (argc > 4)
        g_version = argv[4];
    if (argc > 5)
        g_section = argv[5];
    if (argc > 6) {
        fprintf(stderr,
                "usage: %s [engine_bin] [perso] [game_dir] "
                "[port|og|enhanced] [section A-F]\n",
                argv[0]);
        return 2;
    }
    /* Reject bad version/section values instead of running
     * zero (or the wrong) cells and reporting green: an
     * unknown version silently skipped the Enhanced cell
     * and flipped the documented version differences, and
     * an unknown section ran no cell at all (0 checks,
     * exit 0).  Section F exists only in the Enhanced
     * build.  The minimum-check floors below catch the
     * same false green if a cell ever returns early. */
    {
        static const char *const versions[] = {
            "port", "og", "enhanced"
        };
        size_t vi;
        int version_ok = 0;
        int section_ok = argc <= 5 ||
            (g_section[0] && !g_section[1] &&
             strchr("ABCDEFS", g_section[0]) != NULL);
        for (vi = 0; vi < sizeof(versions) / sizeof(versions[0]);
             vi++)
            if (strcmp(g_version, versions[vi]) == 0)
                version_ok = 1;
#ifndef DK_MATRIX_HAVE_QOL
        if (g_section[0] == 'F')
            section_ok = 0;
#endif
        if (g_section[0] == 'F' && !is_enhanced())
            section_ok = 0;
        if (!version_ok || !section_ok) {
            fprintf(stderr,
                    "usage: %s [engine_bin] [perso] [game_dir] "
                    "[port|og|enhanced] [section A-F]\n",
                    argv[0]);
            return 2;
        }
    }
#ifdef _WIN32
    if (!getenv("SDL_AUDIODRIVER"))
        _putenv("SDL_AUDIODRIVER=dummy");
#else
    setenv("SDL_AUDIODRIVER", "dummy", 0);
#endif
    setvbuf(stdout, NULL, _IOLBF, 0);
    /* Headless: pacing sleeps off (the full credits scroll is
     * 1285 presented steps; real-time pacing would make this
     * cell wall-clock-bound and load-dependent). */
    drak_platform_set_headless(1);
    printf("test_engine_matrix version=%s\n", g_version);
    if (!g_section[0] || g_section[0] == 'A')
        test_creator(engine_bin, game_dir);
    if (!g_section[0] || g_section[0] == 'B' ||
            g_section[0] == 'S')
        test_solo_pairs(engine_bin, perso, game_dir);
    if (!g_section[0] || g_section[0] == 'C')
        test_party_systems(engine_bin, perso, game_dir);
    if (!g_section[0] || g_section[0] == 'D')
        test_night_clock(engine_bin, perso, game_dir);
    if (!g_section[0] || g_section[0] == 'E')
        test_credits(engine_bin, game_dir);
#ifdef DK_MATRIX_HAVE_QOL
    if (is_enhanced() && (!g_section[0] || g_section[0] == 'F'))
        test_enhanced_combined(engine_bin, perso, game_dir);
#endif
    drak_platform_set_headless(0);
    /* Minimum checks per run (the counts when this floor
     * was set: A 270, B 163, S 13, C 26, D 7, E 22, F 20;
     * a full run is 488, or 508 with the Enhanced cell).
     * Adding checks raises the count freely; dropping a
     * cell or returning early falls below the floor. */
    {
        int min_checks;
        switch (g_section[0]) {
        case 'A': min_checks = 270; break;
        case 'B': min_checks = 163; break;
        case 'S': min_checks = 13; break;
        case 'C': min_checks = 26; break;
        case 'D': min_checks = 7; break;
        case 'E': min_checks = 22; break;
        case 'F': min_checks = 20; break;
        default:  min_checks = is_enhanced() ? 508 : 488; break;
        }
        if (checks < min_checks) {
            printf("FAIL: only %d checks, expected at least %d "
                   "(section '%s', version '%s')\n",
                   checks, min_checks,
                   g_section[0] ? g_section : "all", g_version);
            failures++;
        }
    }
    printf("test_engine_matrix: %d checks, %d failures\n", checks,
           failures);
    return failures ? 1 : 0;
}
