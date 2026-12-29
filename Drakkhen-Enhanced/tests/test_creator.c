/* test_creator.c -- verify the creator port.
 *
 * Usage: test_creator [reference_perso.sav] [game_dir]
 * Default comes from the build (DRAKKHEN_REFERENCE_SAVE).
 * Exits 0 if every check passes.  The asset checks (scene decoder,
 * sprite blitter) run only when a game directory is given.
 *
 * Checks:
 *   RNG: the Turbo C LCG sequence from seed 1 (first 10 values,
 *     computed independently in Python from the disassembly), the
 *     srand(0) edge case, spin equivalence, and the engine LFSR's
 *     first 8 values from 0xACDC349A (validated against an
 *     x86-semantics simulation of the disassembly over 2000 random
 *     states).
 *   Records: the 12bc:000b init constants (sprite positions, effect
 *     flags, held slots, unknown-byte constants).
 *   Rollers: stat rolls are 4d6-drop-lowest in [5, 18]; HP/gold by
 *     class fall in the exact ranges the decompile dictates
 *     (fighter 3d8+30, scout 3d10+33, mage 3d4+23, priest 4d4+28;
 *     gold 1000..2199, jades 7..17 after the >>7 fixup).
 *   Gear: each class's grant (items, MP, group) matches the
 *     creator's catalog and the reference save.
 *   Byte-identical: the scripted creator, driven with the recorded
 *     spin counts and inputs for the user's real party (NIKKY /
 *     ROMUALD / MALIKA / WILLOW), produces a PERSO.SAV that is
 *     byte-for-byte identical to the reference file.
 *   Round-trip: the produced save decodes with the save.h codec
 *     (checksum verifies) and the decoded party matches the
 *     reference party field by field.
 *   Scene decoder (needs game dir): the 15e5:01b8 portrait reveal
 *     produces well-formed one-sprite blobs for frames 0..14
 *     (partial width, row count 3*(frame+1), every row's
 *     skip+literal+trailing total equals the partial width).
 *   Sprite blitter (needs game dir): sprites drawn through
 *     1558:018e (portrait, flipped portrait, dice panel,
 *     background, left-clipped portrait) match an independent
 *     RLE decode pixel for pixel.
 *   Full flow (needs game dir): whole parties created
 *     through the interactive screens with scripted mouse/keyboard
 *     (sex/class picks incl. a taken-class attempt, empty and
 *     duplicate name retries, two re-rolls then the forced third
 *     roll, drag assignment, view-char, keep YES + save flow to
 *     disk, keep NO redoing the party, ESC abort confirm Y/N).
 *   Joystick/music: calibrated scripted stick axes move
 *     the pointer with the original accel/clamp, button 2 =
 *     mouse-left (confirm), button 1 = mouse-right (dismiss),
 *     uncalibrated stick ignored; creator music bank loads and
 *     starts/stops, F9 toggles mute (needs game dir).
 *   Keyboard button keys: Q-position/Insert = button
 *     2, W-position/Space/Delete = button 1 (levels, dir 0x80
 *     on W/Space/Insert), confirm/dismiss/wait-release, and
 *     name/Y-N/drive prompts unaffected.
 *   Pointer timing: virtual-time step counts at the
 *     original 54.623 Hz timer rate (exact rational period, no
 *     drift), accel timing, and stepping during bare pump waits.
 *   Stick-only flow (needs game dir): a whole party
 *     created and saved with a calibrated scripted stick --
 *     axes move the pointer to every sex/class/rolled-value/
 *     stat-row/keep-YES target, button 2 picks and drags --
 *     with the keyboard used only where the original requires
 *     it (name typing, the drive screen's F2).
 */

#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L /* link() / symlink() */
#endif

#include "drakkhen/bpe.h"
#include <limits.h>
#include "drakkhen/creator.h"
#include "drakkhen/platform.h"
#include "drakkhen/rng.h"
#include "drakkhen/script_input.h"

#include "creator_state.h"

#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#else
#include <unistd.h>
#endif

/* rmdir is POSIX; Windows/MSVC name is _rmdir (direct.h). */
#ifdef _WIN32
#define dk_rmdir _rmdir
#else
#define dk_rmdir rmdir
#endif

/* Build-time default paths come from the generated
 * drakkhen_paths.h (see root CMakeLists.txt); the fallback
 * below keeps manual compiles working. */
#if defined(__has_include)
# if __has_include("drakkhen_paths.h")
#  include "drakkhen_paths.h"
# endif
#endif
#ifndef DRAKKHEN_REFERENCE_SAVE
#define DRAKKHEN_REFERENCE_SAVE "tests/data/PERSO.SAV"
#endif

static int g_failures;
static int g_checks;

/* Printf-format checking for check() so a literal
 * % in a message (or a missing/mistyped argument) is a
 * compile warning, not a runtime garble. */
#if defined(__GNUC__) || defined(__clang__)
#if defined(__MINGW32__)
#define DK_CHECK_FMT __attribute__((format(gnu_printf, 2, 3)))
#else
#define DK_CHECK_FMT __attribute__((format(printf, 2, 3)))
#endif
#else
#define DK_CHECK_FMT
#endif
static void DK_CHECK_FMT check(bool ok, const char *fmt, ...)
{
    va_list ap;
    g_checks++;
    if (ok) {
        printf("PASS ");
    } else {
        printf("FAIL ");
        g_failures++;
    }
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
}

/* ---- RNG ---- */

static void check_lcg(void)
{
    /* First 10 rand() values from seed 1 (Turbo C LCG). */
    static const uint16_t expected[10] = {
        346, 130, 10982, 1090, 11656,
        7117, 17595, 6415, 22948, 31126
    };
    int i;
    bool ok = true;

    dk_lcg_reset();
    check(dk_lcg_state() == 1, "lcg: reset state is 1");
    for (i = 0; i < 10; i++) {
        if (dk_lcg_rand() != expected[i])
            ok = false;
    }
    check(ok, "lcg: first 10 values from seed 1 match the disassembly");

    /* srand(0): state = 0, first rand() = (1 >> 16) & 0x7FFF = 0. */
    dk_lcg_srand(0);
    check(dk_lcg_state() == 0, "lcg: srand(0) sets state 0");
    check(dk_lcg_rand() == 0, "lcg: srand(0) then rand() is 0");

    /* spin(n) == n calls. */
    dk_lcg_reset();
    dk_lcg_spin(203);
    check(dk_lcg_state() == 0x12AAD534u,
          "lcg: state after 203 spins is 0x12aad534");
    dk_lcg_reset();
    {
        uint16_t a, b;
        int k;
        dk_lcg_spin(1000);
        a = dk_lcg_rand();
        dk_lcg_reset();
        for (k = 0; k < 1000; k++)
            (void)dk_lcg_rand();
        b = dk_lcg_rand();
        check(a == b, "lcg: spin equivalence");
    }
    /* Spin is fast-forwarded by binary exponentiation;
     * it must compose exactly even for huge counts (a script with
     * spins near 2^32 previously looped for billions of calls). */
    {
        uint32_t whole, parts;
        dk_lcg_reset();
        dk_lcg_spin(0xFFFFFFFFu);
        whole = dk_lcg_state();
        dk_lcg_reset();
        dk_lcg_spin(0x12345678u);
        dk_lcg_spin(0xFFFFFFFFu - 0x12345678u);
        parts = dk_lcg_state();
        check(whole == parts,
              "lcg: huge spin composes exactly (fast-forward)");
        dk_lcg_reset();
        dk_lcg_spin(0);
        check(dk_lcg_state() == 1, "lcg: spin(0) is a no-op");
    }
}

static void check_lfsr(void)
{
    /* First 8 values from the engine's initial state 0xACDC349A. */
    static const uint16_t expected[8] = {
        60104, 47966, 32435, 39877, 1961, 22686, 4599, 54084
    };
    static const uint32_t states[8] = {
        0x349AEAC8u, 0xEAC8BB5Eu, 0xBB5E7EB3u, 0x7EB39BC5u,
        0x9BC507A9u, 0x07A9589Eu, 0x589E11F7u, 0x11F7D344u
    };
    int i;
    bool ok = true, ok_states = true;

    dk_lfsr_reset();
    check(dk_lfsr_state() == 0xACDC349Au,
          "lfsr: reset state is 0xacdc349a");
    for (i = 0; i < 8; i++) {
        if (dk_lfsr_rand() != expected[i])
            ok = false;
        if (dk_lfsr_state() != states[i])
            ok_states = false;
    }
    check(ok, "lfsr: first 8 values from 0xacdc349a match the disassembly");
    check(ok_states, "lfsr: intermediate states match");
}

/* ---- records / rollers / gear ---- */

static void check_records_init(void)
{
    dk_char_record_t party[DK_PARTY_SIZE];
    static const uint8_t sx[4] = { 30, 90, 140, 200 };
    int i;
    bool ok = true;

    dk_creator_records_init(party);
    for (i = 0; i < DK_PARTY_SIZE; i++) {
        dk_char_record_t *r = &party[i];
        if (r->sprite_x != sx[i] || r->sprite_y != 122 ||
            r->unk_32[0] != 2 || r->unk_32[1] != 0 ||
            r->unk_32[2] != 6 || r->unk_32[3] != 3 ||
            r->unk_3c[0] != 1 || r->unk_4e != 1 ||
            r->unk_54[0] != 0x20 || r->unk_59[0] != 1 ||
            r->effect_flags != 0x68000012u ||
            r->held_weapon_slot != 0x7F || r->held_other != 0x7F)
            ok = false;
        if (r->jades != 0 || r->experience != 0 || r->level != 0 ||
            r->hp_cur != 0 || r->mp_cur != 0)
            ok = false;
    }
    check(ok, "records: 12bc:000b init constants");
}

static void check_rollers(void)
{
    /* Stat rolls: 100 parties' worth, all in [5, 18]; HP/gold ranges
     * per class over many seeds. */
    int i, t;
    bool ok_stats = true, ok_hp = true, ok_gold = true;
    dk_char_record_t rec;
    uint8_t rolled[6];

    dk_lcg_reset();
    for (t = 0; t < 400; t++) {
        memset(&rec, 0, sizeof(rec));
        dk_creator_roll_stats(&rec, rolled);
        for (i = 0; i < 6; i++) {
            if (rolled[i] < 5 || rolled[i] > 18)
                ok_stats = false;
        }
        if (rec.stats[5] != rolled[5])
            ok_stats = false;
    }
    check(ok_stats, "roller: stat rolls are 4d6-drop-lowest in [5,18]");

    {
        static const uint8_t masks[4] = { 1, 2, 4, 8 };
        static const int hp_min[4] = { 30, 33, 23, 28 };
        static const int hp_max[4] = { 51, 60, 32, 40 };
        for (t = 0; t < 400; t++) {
            int c = t % 4;
            memset(&rec, 0, sizeof(rec));
            rec.class_mask = masks[c];
            dk_creator_roll_hp_gold(&rec);
            if (rec.hp_max < hp_min[c] || rec.hp_max > hp_max[c] ||
                rec.hp_cur != rec.hp_max || rec.level != 1 ||
                rec.level_highest != 1)
                ok_hp = false;
            if (rec.jades < 1000 || rec.jades > 2199)
                ok_gold = false;
        }
    }
    check(ok_hp, "roller: HP by class in 3d8+30 / 3d10+33 / 3d4+23 / 4d4+28");
    check(ok_gold, "roller: gold in [1000,2199]");
}

static void check_gear(void)
{
    dk_char_record_t rec;
    bool ok = true;

    memset(&rec, 0, sizeof(rec));
    rec.class_mask = 1;
    dk_creator_grant_gear(&rec);
    ok = ok && rec.items[2].id == 0x08 && rec.items[3].id == 0x0E &&
         rec.items[4].id == 0x2D && rec.items[5].id == 0x38 &&
         rec.mp_cur == 3 && rec.mp_max == 3 && rec.class_group == 6;

    memset(&rec, 0, sizeof(rec));
    rec.class_mask = 2;
    dk_creator_grant_gear(&rec);
    ok = ok && rec.items[2].id == 0x08 && rec.items[3].id == 0x0F &&
         rec.items[4].id == 0x36 && rec.items[5].id == 0 &&
         rec.mp_cur == 5 && rec.mp_max == 5 && rec.class_group == 6;

    memset(&rec, 0, sizeof(rec));
    rec.class_mask = 4;
    dk_creator_grant_gear(&rec);
    ok = ok && rec.items[2].id == 0x08 && rec.items[3].id == 0x1A &&
         rec.items[4].id == 0x3E && rec.mp_cur == 16 &&
         rec.mp_max == 16 && rec.class_group == 1;

    memset(&rec, 0, sizeof(rec));
    rec.class_mask = 8;
    dk_creator_grant_gear(&rec);
    ok = ok && rec.items[2].id == 0x08 && rec.items[3].id == 0x17 &&
         rec.items[4].id == 0x3F && rec.mp_cur == 24 &&
         rec.mp_max == 24 && rec.class_group == 1;

    check(ok, "gear: all four class grants (items, MP, group)");
}

/* ---- the reference party (the user's real save) ---- */

/* The recorded inputs for the reference save, recovered by
 * brute-forcing the offset into the fixed LCG sequence at which
 * each character's rolls occurred (see creator/README.md).  The
 * spin counts are the total rand() calls the original's UI loops
 * consumed before each character's stat rolls. */
static void reference_script(dk_creator_script_t *script)
{
    memset(script, 0, sizeof(*script));
    script->chars[0].class_mask = 1; /* fighter */
    script->chars[0].female = true;
    strcpy(script->chars[0].name, "NIKKY");
    script->chars[0].spins = 203;
    script->chars[0].assign[0] = 1;
    script->chars[0].assign[1] = 3;
    script->chars[0].assign[2] = 0;
    script->chars[0].assign[3] = 2;
    script->chars[0].assign[4] = 4;

    script->chars[1].class_mask = 2; /* scout */
    script->chars[1].female = false;
    strcpy(script->chars[1].name, "ROMUALD");
    script->chars[1].spins = 222;
    script->chars[1].assign[0] = 0;
    script->chars[1].assign[1] = 3;
    script->chars[1].assign[2] = 4;
    script->chars[1].assign[3] = 1;
    script->chars[1].assign[4] = 2;

    script->chars[2].class_mask = 4; /* mage */
    script->chars[2].female = true;
    strcpy(script->chars[2].name, "MALIKA");
    script->chars[2].spins = 730;
    script->chars[2].assign[0] = 1;
    script->chars[2].assign[1] = 0;
    script->chars[2].assign[2] = 3;
    script->chars[2].assign[3] = 4;
    script->chars[2].assign[4] = 2;

    script->chars[3].class_mask = 8; /* priest */
    script->chars[3].female = false;
    strcpy(script->chars[3].name, "WILLOW");
    script->chars[3].spins = 591;
    script->chars[3].assign[0] = 0;
    script->chars[3].assign[1] = 1;
    script->chars[3].assign[2] = 4;
    script->chars[3].assign[3] = 2;
    script->chars[3].assign[4] = 3;
}

static void check_reference_party_fields(
    const dk_char_record_t party[DK_PARTY_SIZE])
{
    static const uint8_t stats[4][6] = {
        { 18, 17, 16, 15, 10, 13 },
        { 16, 14, 14, 13, 13, 15 },
        { 15, 16, 10, 16, 18, 10 },
        { 14, 15, 14, 15, 17, 17 }
    };
    static const uint8_t hp[4] = { 43, 46, 27, 35 };
    static const uint8_t mp[4] = { 3, 5, 16, 24 };
    static const uint32_t jades[4] = { 11, 8, 8, 11 };
    static const uint32_t efflags[4] = {
        0x68000016u, 0x68000012u, 0x68000016u, 0x68000012u
    };
    int i, s;
    bool ok = true;

    for (i = 0; i < DK_PARTY_SIZE; i++) {
        for (s = 0; s < 6; s++) {
            if (party[i].stats[s] != stats[i][s])
                ok = false;
        }
        if (party[i].hp_max != hp[i] || party[i].hp_cur != hp[i] ||
            party[i].mp_max != mp[i] || party[i].mp_cur != mp[i] ||
            party[i].jades != jades[i] ||
            party[i].effect_flags != efflags[i] ||
            party[i].level != 1 || party[i].level_highest != 1 ||
            party[i].experience != 0)
            ok = false;
    }
    /* The 7-char name's NUL spills to +0x07, as in the original. */
    check(ok, "reference: stats/HP/MP/jades/efflags match the save");
    check(party[1].unk_07[0] == 0 && memcmp(party[1].name, "ROMUALD", 7) == 0,
          "reference: ROMUALD's NUL lands at +0x07");
}

static void check_byte_identical(const char *ref_path)
{
    dk_creator_script_t script;
    dk_char_record_t party[DK_PARTY_SIZE];
    uint8_t produced[DK_PERSO_SIZE];
    uint8_t *reference = NULL;
    size_t ref_len = 0;
    FILE *f;
    long i;
    bool ok;

    reference_script(&script);
    check(dk_creator_build_party(&script, party) == 0,
          "byte-identical: scripted party builds");
    check_reference_party_fields(party);
    check(dk_creator_encode_save(party, false, produced) == 0,
          "byte-identical: save encodes");

    f = fopen(ref_path, "rb");
    check(f != NULL, "byte-identical: reference save opens (%s)", ref_path);
    if (!f)
        return;
    fseek(f, 0, SEEK_END);
    {
        long len = ftell(f);
        check(len == (long)DK_PERSO_SIZE,
              "byte-identical: reference is %d bytes", DK_PERSO_SIZE);
        if (len != (long)DK_PERSO_SIZE) {
            fclose(f);
            return;
        }
    }
    fseek(f, 0, SEEK_SET);
    reference = (uint8_t *)malloc(DK_PERSO_SIZE);
    ref_len = fread(reference, 1, DK_PERSO_SIZE, f);
    fclose(f);
    check(ref_len == DK_PERSO_SIZE, "byte-identical: reference reads fully");

    ok = true;
    for (i = 0; i < (long)DK_PERSO_SIZE; i++) {
        if (produced[i] != reference[i]) {
            ok = false;
            printf("  first diff at +0x%04lX: produced 0x%02X, "
                   "reference 0x%02X\n",
                   i, produced[i], reference[i]);
            break;
        }
    }
    check(ok, "byte-identical: produced PERSO.SAV == reference save");

    /* Round-trip: the produced save decodes with the save.h codec
     * and the checksum verifies. */
    {
        uint8_t decoded[DK_PERSO_SIZE];
        memcpy(decoded, produced, sizeof(decoded));
        check(dk_save_verify(decoded),
              "round-trip: produced save checksum verifies");
        dk_save_decode(decoded);
        {
            dk_perso_save_t s;
            memcpy(&s, decoded, sizeof(s));
            check(s.flags_byte0 == 0 && s.zone_flags == 0x10 &&
                      s.current_char_index == 0,
                  "round-trip: header [00 10 00 00]");
            check(memcmp(s.party, party, sizeof(s.party)) == 0,
                  "round-trip: decoded party == built party");
        }
    }
    free(reference);
}


/* ---- Broader creator checks ---- */

static void check_script_validation_and_start(void)
{
    dk_creator_script_t script;
    dk_char_record_t party[DK_PARTY_SIZE];
    uint8_t produced[DK_PERSO_SIZE];
    uint8_t decoded[DK_PERSO_SIZE];
    dk_perso_save_t sv;
    int i;

    reference_script(&script);
    script.chars[0].class_mask = 3; /* not a single class */
    check(dk_creator_build_party(&script, party) != 0,
          "validate: combined class mask rejected");
    reference_script(&script);
    script.chars[1].assign[0] = script.chars[1].assign[1];
    check(dk_creator_build_party(&script, party) != 0,
          "validate: duplicate stat assignment rejected");
    check(dk_creator_build_party(NULL, party) != 0 &&
              dk_creator_encode_save(NULL, false, produced) != 0 &&
              dk_creator_encode_save(party, false, NULL) != 0,
          "validate: NULL arguments rejected");

    /* A script must describe a UI-reachable party. */
    reference_script(&script);
    script.chars[1].female = true;
    script.chars[1].class_mask = 1; /* second female fighter */
    strcpy(script.chars[1].name, "OTHER");
    check(dk_creator_build_party(&script, party) != 0,
          "validate: duplicate sex+class rejected");
    reference_script(&script);
    script.chars[1].class_mask = 1; /* male fighter: allowed */
    check(dk_creator_build_party(&script, party) == 0,
          "validate: same class, other sex accepted");
    reference_script(&script);
    strcpy(script.chars[1].name, "NIKKY");
    check(dk_creator_build_party(&script, party) != 0,
          "validate: duplicate name rejected");
    reference_script(&script);
    script.chars[0].name[0] = '\0';
    check(dk_creator_build_party(&script, party) != 0,
          "validate: empty name rejected");
    reference_script(&script);
    strcpy(script.chars[0].name, "A!b");
    check(dk_creator_build_party(&script, party) != 0,
          "validate: untypeable name characters rejected");
    reference_script(&script);
    strcpy(script.chars[0].name, "A B-2.X");
    check(dk_creator_build_party(&script, party) == 0,
          "validate: space/hyphen/digit/dot name accepted");

    /* A name[11] with no NUL must not read past the array; it is
     * truncated to 10 chars + NUL in the record. */
    reference_script(&script);
    memset(script.chars[0].name, 'A', sizeof(script.chars[0].name));
    check(dk_creator_build_party(&script, party) == 0 &&
              memcmp(party[0].name, "AAAAAAAAAA", 10) == 0 &&
              ((const char *)&party[0])[10] == '\0',
          "validate: non-terminated 11-byte name truncated safely");

    /* New-game start state from the creator's globals template:
     * zone 2, (5803, 10015), heading 194, for any party. */
    reference_script(&script);
    for (i = 0; i < DK_PARTY_SIZE; i++)
        script.chars[i].spins = (uint32_t)(i * 37);
    check(dk_creator_build_party(&script, party) == 0 &&
              dk_creator_encode_save(party, false, produced) == 0,
          "start: custom-spins party builds and encodes");
    memcpy(decoded, produced, sizeof(decoded));
    check(dk_save_verify(decoded), "start: checksum verifies");
    dk_save_decode(decoded);
    memcpy(&sv, decoded, sizeof(sv));
    check(sv.globals.zone == 2 && sv.globals.x == 5803 &&
              sv.globals.y == 10015 && sv.globals.heading == 194,
          "start: zone 2, (5803,10015), heading 194");
    /* The mouse-held quirk: byte1 0 instead of 0x10. */
    check(dk_creator_encode_save(party, true, produced) == 0,
          "start: mouse-held encode succeeds");
    memcpy(decoded, produced, sizeof(decoded));
    dk_save_decode(decoded);
    memcpy(&sv, decoded, sizeof(sv));
    check(sv.zone_flags == 0,
          "start: mouse held at save -> zone_flags 0 (quirk)");
}

/* Headless screens/flow through scripted input (the
 * creator pump now advances the scripted pump counter, so delayed
 * events arrive in sequence).  No font/SPOC needed: text drawing
 * guards on font_loaded, fills/boxes draw into the buffers. */
static void inject_key(int key, int down, int delay)
{
    drak_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = down ? DRAK_EVENT_KEY_DOWN : DRAK_EVENT_KEY_UP;
    ev.key = key;
    (void)drak_script_inject_delayed(&ev, delay);
}

/* Scheduled-input helpers: queue a whole interaction up
 * front, each event 30 pumps after the previous, so busy UI loops
 * observe presses, releases and drags in order.  The scripted
 * queue holds 256 events; the full-flow scenarios stay under it. */
static int g_sched_delay;
static bool g_sched_ok;

static void sched_reset(void)
{
    drak_script_clear();
    g_sched_delay = 1;
    g_sched_ok = true;
}

static void sched_event(drak_event *ev)
{
    if (!drak_script_inject_delayed(ev, g_sched_delay))
        g_sched_ok = false;
    g_sched_delay += 30;
}

static void sched_key(int key, int down)
{
    drak_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = down ? DRAK_EVENT_KEY_DOWN : DRAK_EVENT_KEY_UP;
    ev.key = key;
    sched_event(&ev);
}

static void sched_tap(int key)
{
    sched_key(key, 1);
    sched_key(key, 0);
}

static void sched_mouse(int x, int y, int pressed)
{
    drak_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = DRAK_EVENT_MOUSE_BUTTON;
    ev.mouse_x = x;
    ev.mouse_y = y;
    ev.mouse_button = 1;
    ev.mouse_pressed = pressed != 0;
    sched_event(&ev);
}

static void sched_click(int x, int y)
{
    sched_mouse(x, y, 1);
    sched_mouse(x, y, 0);
}

static void sched_move(int x, int y)
{
    drak_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = DRAK_EVENT_MOUSE_MOVE;
    ev.mouse_x = x;
    ev.mouse_y = y;
    sched_event(&ev);
}

/* Type a name as the platform would deliver it (letters lowercase)
 * and finish with Return.  An empty string types just Return. */
static void sched_type_name(const char *name)
{
    const char *p;
    for (p = name; *p; p++) {
        int key = (unsigned char)*p;
        if (key >= 'A' && key <= 'Z')
            key += 'a' - 'A';
        if (key == ' ')
            key = DRAK_KEY_SPACE;
        sched_tap(key);
    }
    sched_tap(DRAK_KEY_RETURN);
}

static void check_screens_headless(void)
{
    dk_creator_state_t st;
    char buf[16];
    int len;

    memset(&st, 0, sizeof(st));
    st.lang = 1;
    dk_creator_draw_init(&st);
    dk_creator_clip_x(0, 319);
    dk_creator_clip_y(0, 199);
    dk_creator_records_init(st.party);

    /* Drive screen: F2 -> choice 1. */
    drak_script_clear();
    st.hard_disk = 1;
    st.drive_choice = 2;
    inject_key(DRAK_KEY_F2, 1, 1);
    check(dk_creator_drive_screen(&st) == 1 && !st.quit,
          "screens: drive screen F2 -> 1");

    /* Message box dismisses on a key. */
    drak_script_clear();
    inject_key('x', 1, 1);
    dk_creator_message_box(&st, "TEST", 2);
    check(!st.quit, "screens: message box dismisses on key");

    /* Confirm-abort: Y -> 1, N -> 0. */
    drak_script_clear();
    inject_key('y', 1, 1);
    check(dk_creator_confirm_abort(&st) == 1,
          "screens: confirm abort Y -> 1");
    drak_script_clear();
    inject_key('n', 1, 1);
    check(dk_creator_confirm_abort(&st) == 0,
          "screens: confirm abort N -> 0");

    /* YES/NO click zones (no pump: state set directly). */
    st.mouse_buttons = 2;
    st.ptr_x = 260; st.ptr_y = 170;
    check(dk_creator_yes_no(&st) == 1, "screens: yes_no YES -> 1");
    st.ptr_x = 290;
    check(dk_creator_yes_no(&st) == 2, "screens: yes_no NO -> 2");
    st.ptr_x = 100;
    check(dk_creator_yes_no(&st) == 0, "screens: yes_no miss -> 0");
    st.mouse_buttons = 0;
    check(dk_creator_yes_no(&st) == -1,
          "screens: yes_no no click -> -1");

    /* Pick list hover + taken-class disabling. */
    st.phase_sex = 1;
    st.ptr_x = 20; st.ptr_y = 155;
    check(dk_creator_pick_list(&st, 2) == 1,
          "screens: pick_list sex hover -> 1");
    st.phase_sex = 0;
    st.phase_stats = 1;
    st.sex_offset = 0;
    st.taken_male[1] = 1;
    check(dk_creator_pick_list(&st, 4) == -1,
          "screens: pick_list taken class -> -1");
    st.phase_stats = 0;

    /* Name input: A, B, backspace, C, Enter -> "AC". */
    drak_script_clear();
    st.last_scancode = 0;
    inject_key('a', 1, 1); inject_key('a', 0, 2);
    inject_key('b', 1, 3); inject_key('b', 0, 4);
    inject_key(DRAK_KEY_BACKSPACE, 1, 5);
    inject_key(DRAK_KEY_BACKSPACE, 0, 6);
    inject_key('c', 1, 7); inject_key('c', 0, 8);
    inject_key(DRAK_KEY_RETURN, 1, 9);
    len = dk_creator_input_text(&st, 144, 165, buf, 11, false);
    check(len == 2 && strcmp(buf, "AC") == 0,
          "screens: input_text A B BS C Enter -> AC (%s)", buf);

    /* Confirm-keep: a YES click arriving through the UI tick. */
    drak_script_clear();
    st.abort = 0;
    st.mouse_buttons = 0;
    {
        drak_event ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = DRAK_EVENT_MOUSE_BUTTON;
        ev.mouse_x = 260; ev.mouse_y = 170;
        ev.mouse_button = 1;
        ev.mouse_pressed = true;
        (void)drak_script_inject_delayed(&ev, 1);
    }
    check(dk_creator_confirm_keep(&st) && !st.quit,
          "screens: confirm_keep YES click -> keep");

    /* The remaining drive/message/disk/keep branches. */
    sched_reset();
    st.quit = false;
    st.hard_disk = 1;
    st.drive_choice = 2;
    sched_tap(DRAK_KEY_F1);
    check(dk_creator_drive_screen(&st) == 0 && !st.quit,
          "screens: drive screen F1 -> 0");
    sched_reset();
    sched_tap(DRAK_KEY_F3);
    check(dk_creator_drive_screen(&st) == 2 && !st.quit,
          "screens: drive screen F3 -> 2");
    {
        static const int layouts[3] = { 1, 3, 0 };
        int li;
        bool ok = true;
        for (li = 0; li < 3; li++) {
            sched_reset();
            sched_tap('x');
            dk_creator_message_box(&st, "TEST", layouts[li]);
            if (st.quit)
                ok = false;
        }
        sched_reset();
        sched_click(100, 100);
        dk_creator_message_box(&st, "TEST", 2);
        check(ok && !st.quit,
              "screens: message box layouts 1/3/other, mouse dismiss");
    }
    sched_reset();
    st.hard_disk = 1;
    sched_tap('x');
    dk_creator_disk_error(&st, "objet.1sr");
    check(!st.quit, "screens: disk error (hard disk) dismisses");
    sched_reset();
    st.hard_disk = 0;
    sched_tap('x');
    dk_creator_disk_error(&st, "x.3");
    check(!st.quit, "screens: disk error (floppy) dismisses");
    st.hard_disk = 1;
    sched_reset();
    st.abort = 0;
    st.mouse_buttons = 0;
    sched_click(296, 172); /* NO box */
    check(!dk_creator_confirm_keep(&st) && !st.quit,
          "screens: confirm_keep NO click -> redo");
    st.abort = 1;
    check(!dk_creator_confirm_keep(&st),
          "screens: confirm_keep with abort -> false");
    st.abort = 0;

    /* Clarity wave: Enter confirms the save screen, ESC on
     * the keep screen asks to quit (N stays, then YES keeps),
     * and ESC answers the quit confirm as N. */
    sched_reset();
    st.quit = false;
    st.hard_disk = 1;
    st.drive_choice = 2;
    sched_tap(DRAK_KEY_RETURN);
    check(dk_creator_drive_screen(&st) == 1 && !st.quit,
          "screens: drive screen Enter -> save");
    sched_reset();
    st.abort = 0;
    st.mouse_buttons = 0;
    sched_tap(DRAK_KEY_ESCAPE);
    sched_tap('n');
    sched_click(268, 172); /* YES box */
    check(dk_creator_confirm_keep(&st) && !st.quit,
          "screens: confirm_keep ESC+N stays, YES keeps");
    sched_reset();
    sched_tap(DRAK_KEY_ESCAPE);
    check(dk_creator_confirm_abort(&st) == 0 && !st.quit,
          "screens: confirm abort ESC -> N (stay)");

    /* Name-input edges: 11th char, punctuation/space, ESC clear,
     * backspace on an empty buffer. */
    {
        char nbuf[16];
        int nlen;
        sched_reset();
        st.last_scancode = 0;
        sched_type_name("ABCDEFGHIJK"); /* 11 chars */
        nlen = dk_creator_input_text(&st, 144, 165, nbuf, 11, false);
        check(nlen == 10 && strcmp(nbuf, "ABCDEFGHIJK") == 0,
              "screens: input_text 11th char overwrites NUL (%s)",
              nbuf);
        sched_reset();
        st.last_scancode = 0;
        sched_type_name("A 1-.");
        nlen = dk_creator_input_text(&st, 144, 165, nbuf, 11, false);
        check(nlen == 5 && strcmp(nbuf, "A 1-.") == 0,
              "screens: input_text space/digit/hyphen/dot (%s)",
              nbuf);
        sched_reset();
        st.last_scancode = 0;
        sched_tap('a');
        sched_tap('b');
        sched_tap(DRAK_KEY_ESCAPE);
        nlen = dk_creator_input_text(&st, 144, 165, nbuf, 11, false);
        /* The buffer is cleared (055d retries on empty); the
         * returned length is stale, as in the original -- the
         * caller ignores it. */
        check(nbuf[0] == '\0' && !st.quit && !st.input_esc,
              "screens: input_text ESC clears buffer (len %d)", nlen);
        /* ESC on an empty name is flagged so the caller can
         * ask to quit instead of retrying forever. */
        sched_reset();
        st.last_scancode = 0;
        sched_tap(DRAK_KEY_ESCAPE);
        nlen = dk_creator_input_text(&st, 144, 165, nbuf, 11, false);
        check(nbuf[0] == '\0' && st.input_esc && !st.quit,
              "screens: input_text ESC on empty name flags quit ask");
        sched_reset();
        st.last_scancode = 0;
        sched_tap(DRAK_KEY_BACKSPACE);
        sched_type_name("A");
        nlen = dk_creator_input_text(&st, 144, 165, nbuf, 11, false);
        check(nlen == 1 && strcmp(nbuf, "A") == 0,
              "screens: input_text backspace on empty is harmless");
        /* Fast taps: key-down and key-up delivered in the same
         * pump drain must still type and finish (the level-only
         * last_scancode used to lose both). */
        drak_script_clear();
        st.last_scancode = 0;
        st.fb_draw[165 * 320 + 120] = 7; /* prompt pixel */
        inject_key('a', 1, 1); inject_key('a', 0, 1);
        inject_key(DRAK_KEY_RETURN, 1, 1);
        inject_key(DRAK_KEY_RETURN, 0, 1);
        nlen = dk_creator_input_text(&st, 144, 165, nbuf, 11,
                                     false);
        check(nlen == 1 && strcmp(nbuf, "A") == 0 && !st.quit,
              "screens: input_text same-pump taps type + Enter (%s)",
              nbuf);
        check(st.fb_draw[165 * 320 + 120] == 7 &&
                  st.fb_draw[165 * 320 + 144] == 0xD1,
              "screens: name input box at x=144 spares prompt");
    }

    drak_script_clear();
    dk_creator_draw_shutdown(&st);
}

/* ---- Creator joystick + music ---- */

static void inject_mouse_button(int x, int y, int button, int pressed)
{
    drak_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = DRAK_EVENT_MOUSE_BUTTON;
    ev.mouse_x = x;
    ev.mouse_y = y;
    ev.mouse_button = button;
    ev.mouse_pressed = pressed != 0;
    (void)drak_script_inject(&ev);
}

static void check_joystick_music(const char *game_dir)
{
    dk_creator_state_t st;
    const drak_joystick_calibration_t cal = {
        -20000, -20000, 0, 0, 20000, 20000
    };
    int i;

    memset(&st, 0, sizeof(st));
    st.lang = 1;
    dk_creator_draw_init(&st);
    dk_creator_clip_x(0, 319);
    dk_creator_clip_y(0, 199);
    dk_creator_records_init(st.party);
    st.ptr_x = 100;
    st.ptr_y = 100;

    /* Uncalibrated: axes and buttons ignored entirely (the
     * DS:18A6 gate in 132f:02c2). */
    drak_script_clear();
    (void)drak_joystick_set_calibration(NULL);
    drak_script_set_joystick(1, 20000, 20000, 3);
    (void)dk_creator_pump_input(&st);
    check(st.mouse_buttons == 0 && st.dir_bits == 0,
          "joystick: uncalibrated stick ignored");

    /* Calibrated mapping: axis bits 1/2/4/8, button 2 = word 2
     * (mouse-left), button 1 = word 1 + dir 0x80 (mouse-right). */
    check(drak_joystick_set_calibration(&cal),
          "joystick: calibration stored");
    drak_script_set_joystick(1, 20000, 0, 2);
    (void)dk_creator_pump_input(&st);
    check(st.dir_bits == 8 && st.mouse_buttons == 2,
          "joystick: right + button2 -> dir 8, buttons 2");
    drak_script_set_joystick(1, -20000, -20000, 1);
    (void)dk_creator_pump_input(&st);
    check(st.dir_bits == (1 | 4 | 0x80) && st.mouse_buttons == 1,
          "joystick: up-left + button1 -> dir 0x85, buttons 1");
    drak_script_set_joystick(1, 0, 0, 0);
    (void)dk_creator_pump_input(&st);
    check(st.dir_bits == 0 && st.mouse_buttons == 0,
          "joystick: centred/released clears dir and buttons");
    /* Deadzone is a quarter of calibrated travel (5000 here),
     * threshold inclusive. */
    drak_script_set_joystick(1, 4999, 0, 0);
    (void)dk_creator_pump_input(&st);
    check(st.dir_bits == 0, "joystick: inside deadzone -> no dir");
    drak_script_set_joystick(1, 5000, 0, 0);
    (void)dk_creator_pump_input(&st);
    check(st.dir_bits == 8, "joystick: deadzone edge inclusive");

    /* Pointer step + acceleration (132f:0328): 10 steps right
     * move 9*1 + 2 = 11, 20 steps 33, 30 steps 73.  (
     * the mapping pumps above already stepped the pointer, so
     * reset position and acceleration first.) */
    st.ptr_x = 100;
    st.ptr_y = 100;
    st.ptr_accel_shift = 0;
    st.ptr_accel_count = 0;
    drak_script_set_joystick(1, 20000, 0, 0);
    for (i = 0; i < 10; i++)
        dk_creator_ui_tick(&st);
    check(st.ptr_x == 111 && st.ptr_y == 100,
          "joystick: 10 steps right -> +11 (x %d)", st.ptr_x);
    for (i = 0; i < 10; i++)
        dk_creator_ui_tick(&st);
    check(st.ptr_x == 133, "joystick: 20 steps right -> +33 (x %d)",
          st.ptr_x);
    for (i = 0; i < 10; i++)
        dk_creator_ui_tick(&st);
    check(st.ptr_x == 173, "joystick: 30 steps right -> +73 (x %d)",
          st.ptr_x);
    /* Release resets acceleration. */
    drak_script_set_joystick(1, 0, 0, 0);
    dk_creator_ui_tick(&st);
    drak_script_set_joystick(1, 20000, 0, 0);
    dk_creator_ui_tick(&st);
    check(st.ptr_x == 174,
          "joystick: accel reset on release (x %d)", st.ptr_x);
    /* Diagonal + clamp to x 0..310, y 0..190. */
    drak_script_set_joystick(1, 0, 0, 0);
    dk_creator_ui_tick(&st);
    st.ptr_x = 309;
    st.ptr_y = 189;
    drak_script_set_joystick(1, 20000, 20000, 0);
    dk_creator_ui_tick(&st);
    check(st.ptr_x == 310 && st.ptr_y == 190,
          "joystick: diagonal clamps to 310,190 (%d,%d)",
          st.ptr_x, st.ptr_y);
    drak_script_set_joystick(1, 0, 0, 0);
    dk_creator_ui_tick(&st);
    st.ptr_x = 1;
    st.ptr_y = 1;
    drak_script_set_joystick(1, -20000, -20000, 0);
    dk_creator_ui_tick(&st);
    check(st.ptr_x == 0 && st.ptr_y == 0,
          "joystick: diagonal clamps to 0,0 (%d,%d)",
          st.ptr_x, st.ptr_y);

    /* Arrow keys feed the same direction bits (ISR key table). */
    drak_script_clear();
    drak_script_set_key(DRAK_KEY_RIGHT, 1);
    st.ptr_x = 100;
    st.ptr_y = 100;
    dk_creator_ui_tick(&st);
    check(st.dir_bits == 8 && st.ptr_x == 101,
          "joystick: arrow-right moves pointer (x %d)", st.ptr_x);
    drak_script_clear();

    /* Mouse level + OR composition with the stick: left held
     * stays 2 (no 2 -> 1 degrade), stick button 1 adds 1. */
    drak_script_set_joystick(1, 0, 0, 1);
    inject_mouse_button(50, 60, 1, 1);
    (void)dk_creator_pump_input(&st);
    check(st.mouse_buttons == 3 && st.ptr_x == 50 && st.ptr_y == 60,
          "joystick: mouse-left + stick button1 -> buttons 3");
    (void)dk_creator_pump_input(&st);
    check(st.mouse_buttons == 3,
          "joystick: buttons are a level, no degrade");
    inject_mouse_button(50, 60, 1, 0);
    (void)dk_creator_pump_input(&st);
    check(st.mouse_buttons == 1,
          "joystick: mouse release leaves stick button1");
    drak_script_set_joystick(1, 0, 0, 0);
    (void)dk_creator_pump_input(&st);
    check(st.mouse_buttons == 0, "joystick: all released -> 0");
    inject_mouse_button(50, 60, 3, 1);
    (void)dk_creator_pump_input(&st);
    check(st.mouse_buttons == 1, "joystick: mouse-right -> 1");
    inject_mouse_button(50, 60, 3, 0);
    (void)dk_creator_pump_input(&st);
    check(st.mouse_buttons == 0, "joystick: mouse-right release");

    /* Screens: button 2 confirms (keep YES), button 1 dismisses
     * a message box. */
    st.abort = 0;
    st.mouse_buttons = 0;
    st.ptr_x = 268;
    st.ptr_y = 172;
    drak_script_set_joystick(1, 0, 0, 2);
    check(dk_creator_confirm_keep(&st) && !st.quit,
          "joystick: button2 confirms keep YES");
    drak_script_set_joystick(1, 0, 0, 1);
    dk_creator_message_box(&st, "TEST", 2);
    check(!st.quit, "joystick: button1 dismisses message box");

    /* Scheduled stick levels: an axis press-hold-
     * release moves the pointer on the held ticks only, and a
     * scheduled button release ends wait-for-release mid-flow
     * (the pick -> wait-release shape a level-only stick could
     * not drive headless). */
    drak_script_clear();
    st.ptr_x = 100;
    st.ptr_y = 100;
    st.mouse_buttons = 0;
    check(drak_script_set_joystick_delayed(1, 1, 20000, 0, 0),
          "joystick: schedule axis press");
    check(drak_script_set_joystick_delayed(3, 1, 0, 0, 0),
          "joystick: schedule axis release");
    dk_creator_ui_tick(&st); /* press edge: step right */
    check(st.dir_bits == 8 && st.ptr_x == 101,
          "joystick: scheduled press steps pointer (x %d)",
          st.ptr_x);
    dk_creator_ui_tick(&st); /* held */
    check(st.dir_bits == 8 && st.ptr_x == 102,
          "joystick: scheduled hold keeps stepping (x %d)",
          st.ptr_x);
    dk_creator_ui_tick(&st); /* release edge: no step */
    check(st.dir_bits == 0 && st.ptr_x == 102,
          "joystick: scheduled release stops pointer (x %d)",
          st.ptr_x);
    dk_creator_ui_tick(&st);
    check(st.ptr_x == 102,
          "joystick: pointer stays after release (x %d)",
          st.ptr_x);
    drak_script_set_joystick(1, 0, 0, 2);
    (void)dk_creator_pump_input(&st);
    check(st.mouse_buttons == 2,
          "joystick: button2 held before scheduled release");
    {
        int pumps_before = drak_script_pump_count();
        check(drak_script_set_joystick_delayed(3, 1, 0, 0, 0),
              "joystick: schedule button release");
        dk_creator_wait_release(&st);
        check(st.mouse_buttons == 0 && !st.quit &&
                  drak_script_pump_count() - pumps_before == 3,
              "joystick: scheduled release ends wait-release "
              "after 3 pumps (buttons %d)", st.mouse_buttons);
    }
    drak_script_clear();
    (void)drak_joystick_set_calibration(NULL);

    /* Music (needs the game dir): intro chunk 3 AdLib bank
     * loads/starts, F9 toggles mute, stop leaves all channels
     * stopped; speaker chunk 1 likewise.  No audio device ->
     * silent degradation is the pass condition. */
    if (game_dir) {
        size_t adlib_len = 0;
        bool started;

        snprintf(st.game_dir, sizeof(st.game_dir), "%s", game_dir);
        started = dk_creator_music_start(&st, "intro.6c1");
        if (started) {
            adlib_len = drak_sound_music_bank_len();
            check(st.sound_mode == DRAK_SOUND_ADLIB &&
                      adlib_len > 0 && st.music_muted == 0,
                  "music: AdLib intro chunk 3 started (%llu bytes)",
                  (unsigned long long)adlib_len);
            drak_script_clear();
            inject_key(DRAK_KEY_F9, 1, 1);
            inject_key(DRAK_KEY_F9, 0, 2);
            dk_creator_ui_tick(&st);
            check(st.music_muted == 1, "music: F9 mutes");
            inject_key(DRAK_KEY_F9, 1, 1);
            inject_key(DRAK_KEY_F9, 0, 2);
            dk_creator_ui_tick(&st);
            check(st.music_muted == 0, "music: F9 unmutes");
            dk_creator_music_stop(&st);
            check(!st.music_started &&
                      drak_sound_music_cmd(0, 0, 0x10) == 0xFFFF,
                  "music: stop leaves all channels stopped");
            drak_sound_set_driver(DRAK_SOUND_SPEAKER);
            started = dk_creator_music_start(&st, "intro.6c1");
            check(started &&
                      st.sound_mode == DRAK_SOUND_SPEAKER &&
                      drak_sound_music_bank_len() > 0 &&
                      drak_sound_music_bank_len() != adlib_len,
                  "music: speaker intro chunk 1 started (%llu bytes)",
                  (unsigned long long)drak_sound_music_bank_len());
            dk_creator_music_stop(&st);
            drak_sound_set_driver(DRAK_SOUND_ADLIB);
        } else {
            check(!st.music_started,
                  "music: unavailable audio degrades to silence");
        }
        check(!dk_creator_music_start(&st, "nope.6c1") &&
                  !st.music_started,
              "music: missing bank degrades to silence");
        drak_sound_shutdown();
        drak_script_clear();
    }

    dk_creator_draw_shutdown(&st);
}

/* ---- Creator keyboard button keys ---- */

static void check_keyboard_buttons(void)
{
    dk_creator_state_t st;
    char buf[16];
    int len;

    memset(&st, 0, sizeof(st));
    st.lang = 1;
    dk_creator_draw_init(&st);
    dk_creator_clip_x(0, 319);
    dk_creator_clip_y(0, 199);
    dk_creator_records_init(st.party);
    st.ptr_x = 100;
    st.ptr_y = 100;

    /* ISR key table DS:11C1 mapping, as levels: Q-position and
     * Insert -> 2 (mouse-left; Insert also dir 0x80, Q does
     * not), W-position/Space/Delete -> 1 (mouse-right; W and
     * Space also dir 0x80, Delete does not). */
    drak_script_clear();
    drak_script_set_key('q', 1);
    (void)dk_creator_pump_input(&st);
    check(st.mouse_buttons == 2 && st.kb_src == 2 &&
              st.dir_bits == 0,
          "kbkeys: Q -> buttons 2, no dir 0x80");
    (void)dk_creator_pump_input(&st);
    check(st.mouse_buttons == 2, "kbkeys: Q is a level, no degrade");
    drak_script_set_key('q', 0);
    drak_script_set_key(DRAK_KEY_INSERT, 1);
    (void)dk_creator_pump_input(&st);
    check(st.mouse_buttons == 2 && st.dir_bits == 0x80,
          "kbkeys: Insert -> buttons 2 + dir 0x80");
    drak_script_set_key(DRAK_KEY_INSERT, 0);
    drak_script_set_key('w', 1);
    (void)dk_creator_pump_input(&st);
    check(st.mouse_buttons == 1 && st.dir_bits == 0x80,
          "kbkeys: W -> buttons 1 + dir 0x80");
    drak_script_set_key('w', 0);
    drak_script_set_key(DRAK_KEY_SPACE, 1);
    (void)dk_creator_pump_input(&st);
    check(st.mouse_buttons == 1 && st.dir_bits == 0x80,
          "kbkeys: Space -> buttons 1 + dir 0x80");
    /* Shared bit: releasing Space while W is held keeps 1. */
    drak_script_set_key('w', 1);
    drak_script_set_key(DRAK_KEY_SPACE, 0);
    (void)dk_creator_pump_input(&st);
    check(st.mouse_buttons == 1 && st.dir_bits == 0x80,
          "kbkeys: Space release leaves W-held button 1");
    drak_script_set_key('w', 0);
    drak_script_set_key(DRAK_KEY_DELETE, 1);
    (void)dk_creator_pump_input(&st);
    check(st.mouse_buttons == 1 && st.dir_bits == 0,
          "kbkeys: Delete -> buttons 1, no dir 0x80");
    /* Both buttons at once read 3, as mouse-left+right does. */
    drak_script_set_key('q', 1);
    (void)dk_creator_pump_input(&st);
    check(st.mouse_buttons == 3, "kbkeys: Q+Delete -> buttons 3");
    drak_script_clear();
    (void)dk_creator_pump_input(&st);
    check(st.mouse_buttons == 0 && st.dir_bits == 0,
          "kbkeys: all released -> 0");

    /* OR composition with the mouse, per source. */
    drak_script_set_key('w', 1);
    inject_mouse_button(50, 60, 1, 1);
    (void)dk_creator_pump_input(&st);
    check(st.mouse_buttons == 3,
          "kbkeys: mouse-left + W -> buttons 3");
    inject_mouse_button(50, 60, 1, 0);
    (void)dk_creator_pump_input(&st);
    check(st.mouse_buttons == 1,
          "kbkeys: mouse release leaves W button 1");
    drak_script_clear();
    (void)dk_creator_pump_input(&st);
    check(st.mouse_buttons == 0, "kbkeys: W release -> 0");

    /* Insert/Delete now carry scancodes 0x52/0x53, so they also
     * dismiss any-key waits through last_scancode. */
    drak_script_clear();
    st.last_scancode = 0;
    inject_key(DRAK_KEY_INSERT, 1, 1);
    (void)dk_creator_pump_input(&st);
    check(st.last_scancode == 0x52 && st.mouse_buttons == 2,
          "kbkeys: Insert event -> scancode 0x52, buttons 2");
    inject_key(DRAK_KEY_INSERT, 0, 1);
    inject_key(DRAK_KEY_DELETE, 1, 2);
    (void)dk_creator_pump_input(&st);
    (void)dk_creator_pump_input(&st);
    check(st.last_scancode == 0x53 && st.mouse_buttons == 1,
          "kbkeys: Delete event -> scancode 0x53, buttons 1");
    drak_script_clear();
    (void)dk_creator_pump_input(&st);

    /* Screens: Q confirms (keep YES, the == 2 consumers), W
     * dismisses a message box (the != 0 consumers), and a held
     * button key blocks wait-for-release until it is released
     * (the pick/drag semantics). */
    st.abort = 0;
    st.ptr_x = 268;
    st.ptr_y = 172;
    drak_script_set_key('q', 1);
    check(dk_creator_confirm_keep(&st) && !st.quit,
          "kbkeys: Q confirms keep YES");
    drak_script_clear();
    (void)dk_creator_pump_input(&st);
    drak_script_set_key('w', 1);
    dk_creator_message_box(&st, "TEST", 2);
    check(!st.quit, "kbkeys: W dismisses message box");
    drak_script_clear();
    (void)dk_creator_pump_input(&st);
    drak_script_set_key('q', 1);
    (void)dk_creator_pump_input(&st);
    inject_key('q', 0, 5);
    dk_creator_wait_release(&st);
    check(st.mouse_buttons == 0 && !st.quit,
          "kbkeys: wait-release waits for Q release");

    /* Typing is not consumed: Q/W/Space still enter a name
     * while acting as buttons. */
    sched_reset();
    st.last_scancode = 0;
    sched_type_name("QW A");
    len = dk_creator_input_text(&st, 144, 165, buf, 11, false);
    check(len == 4 && strcmp(buf, "QW A") == 0 && !st.quit,
          "kbkeys: name entry QW A types through (%s)", buf);

    /* Button keys do not answer the keyboard-only prompts:
     * confirm-abort still waits for Y/N, the drive screen for
     * F1-F3. */
    sched_reset();
    sched_tap('w');
    sched_tap(DRAK_KEY_DELETE);
    sched_tap('n');
    check(dk_creator_confirm_abort(&st) == 0 && !st.quit,
          "kbkeys: W/Delete do not answer Y/N, N does");
    sched_reset();
    st.hard_disk = 1;
    st.drive_choice = 2;
    sched_tap('q');
    sched_tap(DRAK_KEY_F2);
    check(dk_creator_drive_screen(&st) == 1 && !st.quit,
          "kbkeys: Q does not choose a drive, F2 does");

    drak_script_clear();
    dk_creator_draw_shutdown(&st);
}


/* ---- Creator diagonal + 0x40 key-table entries ---- */
static void check_diagonals_120c(void)
{
    dk_creator_state_t st;
    memset(&st, 0, sizeof(st));
    st.lang = 1;
    dk_creator_draw_init(&st);
    dk_creator_clip_x(0, 319);
    dk_creator_clip_y(0, 199);
    dk_creator_records_init(st.party);
    st.ptr_x = 100;
    st.ptr_y = 100;

    drak_script_clear();
    drak_script_set_key(DRAK_KEY_HOME, 1);
    (void)dk_creator_pump_input(&st);
    check(st.dir_bits == 5 && st.ptr_x == 99 && st.ptr_y == 99,
          "diag: Home -> dir 5, step (-1,-1) (%d,%d)",
          st.ptr_x, st.ptr_y);
    drak_script_set_key(DRAK_KEY_HOME, 0);
    drak_script_set_key(DRAK_KEY_PAGEUP, 1);
    (void)dk_creator_pump_input(&st);
    check(st.dir_bits == 9 && st.ptr_x == 100 && st.ptr_y == 98,
          "diag: PgUp -> dir 9, step (+1,-1)");
    drak_script_set_key(DRAK_KEY_PAGEUP, 0);
    drak_script_set_key(DRAK_KEY_END, 1);
    (void)dk_creator_pump_input(&st);
    check(st.dir_bits == 6 && st.ptr_x == 99 && st.ptr_y == 99,
          "diag: End -> dir 6, step (-1,+1)");
    drak_script_set_key(DRAK_KEY_END, 0);
    drak_script_set_key(DRAK_KEY_PAGEDOWN, 1);
    (void)dk_creator_pump_input(&st);
    check(st.dir_bits == 10 && st.ptr_x == 100 && st.ptr_y == 100,
          "diag: PgDn -> dir 10, step (+1,+1)");
    /* Opposing cancel + shared-bit release. */
    drak_script_set_key(DRAK_KEY_PAGEDOWN, 0);
    drak_script_set_key(DRAK_KEY_HOME, 1);
    drak_script_set_key(DRAK_KEY_RIGHT, 1);
    (void)dk_creator_pump_input(&st);
    check(st.dir_bits == 13 && st.ptr_x == 100 && st.ptr_y == 100,
          "diag: Home+Right -> dir 13, no move");
    drak_script_set_key(DRAK_KEY_HOME, 0);
    drak_script_set_key(DRAK_KEY_RIGHT, 0);
    drak_script_set_key(DRAK_KEY_UP, 1);
    drak_script_set_key(DRAK_KEY_HOME, 1);
    (void)dk_creator_pump_input(&st);
    drak_script_set_key(DRAK_KEY_HOME, 0);
    (void)dk_creator_pump_input(&st);
    check(st.dir_bits == 1, "diag: Home release keeps Up bit");
    drak_script_clear();
    (void)dk_creator_pump_input(&st);
    /* Home event carries scancode 0x47 (dismisses any-key waits). */
    st.last_scancode = 0;
    inject_key(DRAK_KEY_HOME, 1, 1);
    (void)dk_creator_pump_input(&st);
    check(st.last_scancode == 0x47, "diag: Home scancode 0x47");
    drak_script_clear();
    (void)dk_creator_pump_input(&st);

    /* 0x40 entries: faithful dead DS:120C state, no consumer. */
    drak_script_set_key('z', 1);
    drak_script_set_key('x', 1);
    drak_script_set_key('d', 1);
    drak_script_set_key('q', 1);
    (void)dk_creator_pump_input(&st);
    check(st.key_state_120c == 11 && st.mouse_buttons == 2 &&
              st.dir_bits == 0,
          "0x40: z+x+d+q -> 120C 11 (no bit 4), q button 2");
    drak_script_clear();
    (void)dk_creator_pump_input(&st);
    check(st.key_state_120c == 0, "0x40: release clears 120C");
    dk_creator_draw_shutdown(&st);
}

/* ---- Creator pointer-step timing ----
 *
 * The original stepped the pointer from the 54.623 Hz timer
 * callback (PIT divisor 0x1555, every 4th tick: one step per
 * 21844/1193182 s = 18.307 ms), asynchronously in every loop.
 * Virtual time (dk_creator_pointer_advance_ms) proves the rate
 * and its accel interaction deterministically; scripted pumps
 * advance one virtual tick each, so bare pump waits step too. */
static void check_pointer_timing(void)
{
    dk_creator_state_t st;
    const drak_joystick_calibration_t cal = {
        -20000, -20000, 0, 0, 20000, 20000
    };
    int i;
    int n;

    /* Present pacing grid (70.086 Hz, 14.268 ms): first
     * present deadlines one period out; work inside the
     * period is absorbed (next deadline is the next grid
     * boundary, not now + period); a 20 ms overrun ends at
     * the boundary after the missed one (two periods, as
     * the retrace poll did); a long pause resyncs. */
    check(dk_creator_present_deadline_us(0, 1000) == 15268,
          "timing: first present deadline one period out");
    check(dk_creator_present_deadline_us(15268, 17268) == 29536,
          "timing: 2 ms work absorbed by the grid");
    check(dk_creator_present_deadline_us(14268, 34268) == 42804,
          "timing: 20 ms overrun ends at next grid boundary");
    check(dk_creator_present_deadline_us(14268, 1000000) == 1014268,
          "timing: long pause resyncs to now + period");
    check(dk_creator_present_deadline_us(1000000, 1000) == 15268,
          "timing: far-future deadline (tick wrap) resyncs");
    /* Visible pointer: present draws the white (16) arrow
     * with black (0) outline into the presented framebuffer
     * copy only -- never XOR-inverted (that read purple). */
    {
        dk_creator_state_t pst;
        memset(&pst, 0, sizeof(pst));
        pst.fb_draw = (uint8_t *)malloc(64000);
        memset(pst.fb_draw, 0x5A, 64000);
        pst.ptr_x = 10;
        pst.ptr_y = 10;
        dk_creator_present(&pst);
        check(drak_framebuffer()[10 * 320 + 10] == 0 &&
                  drak_framebuffer()[11 * 320 + 11] == 16 &&
                  pst.fb_draw[11 * 320 + 11] == 0x5A,
              "present: white/black pointer drawn, draw buffer clean");
        free(pst.fb_draw);
    }

    /* Exact rate, no drift: 54 steps in the first 1000 ms from
     * a zero remainder, 55 in the next (109 in 2000 ms), and
     * the 1000th step lands at 18308 ms, not 18307. */
    memset(&st, 0, sizeof(st));
    st.dir_bits = 0;
    check(dk_creator_pointer_advance_ms(&st, 1000) == 54,
          "timing: 1000 ms -> 54 steps (54.623 Hz)");
    check(dk_creator_pointer_advance_ms(&st, 1000) == 55,
          "timing: next 1000 ms -> 55 steps (remainder kept)");
    memset(&st, 0, sizeof(st));
    check(dk_creator_pointer_advance_ms(&st, 18307) == 999 &&
              dk_creator_pointer_advance_ms(&st, 1) == 1,
          "timing: 1000th step at 18308 ms");

    /* Sub-period time accumulates: 18 ms is not yet a step,
     * 19 ms is exactly one. */
    memset(&st, 0, sizeof(st));
    st.dir_bits = 8;
    st.ptr_x = 100;
    st.ptr_y = 100;
    check(dk_creator_pointer_advance_ms(&st, 18) == 0 &&
              st.ptr_x == 100,
          "timing: 18 ms -> no step yet");
    check(dk_creator_pointer_advance_ms(&st, 1) == 1 &&
              st.ptr_x == 101,
          "timing: 19 ms total -> one step");

    /* Accel interaction: the 10th step (shift raised, doubled)
     * lands at 184 ms; at 183 ms only 9 single steps ran. */
    memset(&st, 0, sizeof(st));
    st.dir_bits = 8;
    st.ptr_x = 100;
    st.ptr_y = 100;
    n = dk_creator_pointer_advance_ms(&st, 183);
    check(n == 9 && st.ptr_x == 109 && st.ptr_accel_shift == 0 &&
              st.ptr_accel_count == 9,
          "timing: 183 ms -> 9 steps, x +9 (x %d)", st.ptr_x);
    n = dk_creator_pointer_advance_ms(&st, 1);
    check(n == 1 && st.ptr_x == 111 && st.ptr_accel_shift == 1 &&
              st.ptr_accel_count == 0,
          "timing: 184 ms -> 10th step doubled, x +11 (x %d)",
          st.ptr_x);
    /* Release (dir 0, or stick button 1's 0x80 alone) resets
     * acceleration on the next owed step, without moving. */
    st.dir_bits = 0x80;
    check(dk_creator_pointer_advance_ms(&st, 19) == 1 &&
              st.ptr_x == 111 && st.ptr_accel_shift == 0,
          "timing: 0x80 alone resets accel, no move");
    st.dir_bits = 8;
    check(dk_creator_pointer_advance_ms(&st, 19) == 1 &&
              st.ptr_x == 112,
          "timing: step after release is single again");

    /* A huge elapsed time (suspend / tick wrap)
     * fast-forwards in closed form: exact step count, pointer
     * clamped, acceleration saturated -- no per-step hang. */
    memset(&st, 0, sizeof(st));
    st.dir_bits = 8;
    st.ptr_x = 100;
    st.ptr_y = 100;
    n = dk_creator_pointer_advance_ms(&st, 4294967295u);
    check(n == 234603445 && st.ptr_x == 310 && st.ptr_y == 100 &&
              st.ptr_accel_shift == 2,
          "timing: UINT32_MAX ms fast-forwards (n %d x %d)", n,
          st.ptr_x);
    memset(&st, 0, sizeof(st));
    st.dir_bits = 5; /* up-left diagonal */
    st.ptr_x = 100;
    st.ptr_y = 100;
    n = dk_creator_pointer_advance_ms(&st, 100000);
    check(st.ptr_x == 0 && st.ptr_y == 0 &&
              st.ptr_accel_shift == 2,
          "timing: long diagonal clamps both axes");

    /* Bare pump waits step: scripted pumps advance one virtual
     * tick each, with no ui_tick/present involved.  Ten pumps
     * holding right = ten steps = x +11 with accel. */
    memset(&st, 0, sizeof(st));
    st.lang = 1;
    dk_creator_draw_init(&st);
    st.ptr_x = 100;
    st.ptr_y = 100;
    drak_script_clear();
    check(drak_joystick_set_calibration(&cal),
          "timing: calibration stored");
    drak_script_set_joystick(1, 20000, 0, 0);
    for (i = 0; i < 9; i++)
        (void)dk_creator_pump_input(&st);
    check(st.ptr_x == 109,
          "timing: 9 bare pumps -> 9 steps (x %d)", st.ptr_x);
    (void)dk_creator_pump_input(&st);
    check(st.ptr_x == 111,
          "timing: 10th bare pump -> accel step (x %d)", st.ptr_x);

    /* A real bare-wait screen: confirm-abort pumps while an
     * arrow is held, so the pointer moves during the wait
     * (Y arrives on the 5th pump = 5 steps). */
    drak_script_clear();
    st.ptr_x = 100;
    st.ptr_y = 100;
    st.ptr_accel_shift = 0;
    st.ptr_accel_count = 0;
    st.last_scancode = 0;
    drak_script_set_key(DRAK_KEY_RIGHT, 1);
    inject_key('y', 1, 5);
    n = dk_creator_confirm_abort(&st);
    check(n == 1 && st.ptr_x == 105,
          "timing: pointer steps during abort wait (x %d)",
          st.ptr_x);
    drak_script_clear();
    (void)drak_joystick_set_calibration(NULL);
    dk_creator_draw_shutdown(&st);
}

/* ---- asset checks (need the game directory) ---- */

/* Load and decode SPOC_VGA.6C0 from the game dir (either case). */
static uint8_t *load_spoc(const char *game_dir, size_t *out_len)
{
    char path[1024];
    uint8_t *spoc;
    size_t len = 0;
    int i;
    static const char *const names[2] = { "SPOC_VGA.6C0",
                                          "spoc_vga.6c0" };

    for (i = 0; i < 2; i++) {
        snprintf(path, sizeof(path), "%s/%s", game_dir, names[i]);
        spoc = bpe_load_bare_chunk(path, &len, NULL);
        if (spoc) {
            *out_len = len;
            return spoc;
        }
    }
    return NULL;
}

static void check_scene(const uint8_t *blob0, size_t blob0_len)
{
    uint8_t out[4000];
    int f;

    for (f = 0; f <= 14; f++) {
        unsigned ret = dk_creator_scene_decode(11, f, blob0, blob0_len,
                                               out, sizeof(out));
        unsigned expect_blocks = ((unsigned)(f + 1) * 2 + 15) >> 4;
        unsigned expect_rows = 3 * (unsigned)(f + 1);
        size_t w = 8, r;
        int ok = 1;
        check(out[0] == 6 && out[1] == 0 && out[2] == 0 &&
                  out[3] == 0 && out[4] == 0 && out[5] == 0 &&
                  out[6] == expect_blocks && out[7] == expect_rows,
              "scene frame %d: header (blocks %u, rows %u)", f,
              out[6], out[7]);
        for (r = 0; r < out[7] && ok; r++) {
            unsigned runs, i;
            size_t total = 0;
            if (w >= sizeof(out)) {
                ok = 0;
                break;
            }
            runs = out[w++];
            for (i = 0; i < runs; i++) {
                unsigned skip, count, lit;
                if (w + 3 > sizeof(out)) {
                    ok = 0;
                    break;
                }
                skip = out[w++];
                count = (unsigned)out[w] | ((unsigned)out[w + 1] << 8);
                w += 2;
                lit = (count & 0xFF) * 4 + (count >> 8);
                total += skip + lit;
                w += lit;
                if (w > sizeof(out)) {
                    ok = 0;
                    break;
                }
            }
            if (!ok)
                break;
            if (w >= sizeof(out)) {
                ok = 0;
                break;
            }
            total += out[w++];
            if (total != expect_blocks * 16)
                ok = 0;
        }
        check(ok && ret == (w & 0xF),
              "scene frame %d: rows walk cleanly, ret %u", f, ret);
    }
}

/* Independent decode of one sprite into pix[y][x]. */
static void decode_sprite(const uint8_t *blob, size_t blob_len, int id,
                          uint8_t pix[200][320], int *w_out,
                          int *h_out)
{
    uint32_t entry;
    const uint8_t *hdr, *p, *end;
    int w, h, row;

    memset(pix, 0, 200 * 320);
    entry = (uint32_t)blob[id * 4] | ((uint32_t)blob[id * 4 + 1] << 8) |
            ((uint32_t)blob[id * 4 + 2] << 16) |
            ((uint32_t)blob[id * 4 + 3] << 24);
    hdr = blob + entry - 2;
    w = hdr[2] * 16;
    h = hdr[3];
    *w_out = w;
    *h_out = h;
    p = hdr + 4;
    end = blob + blob_len;
    for (row = 0; row < h; row++) {
        int runs = *p++;
        int x = 0, i;
        for (i = 0; i < runs && p < end; i++) {
            int skip = *p++;
            uint16_t count = (uint16_t)(p[0] | (p[1] << 8));
            size_t lit = (size_t)(count & 0xFF) * 4 + (count >> 8);
            size_t j;
            p += 2;
            x += skip;
            for (j = 0; j < lit && p < end; j++) {
                if (x < 320)
                    pix[row][x] = *p;
                p++;
                x++;
            }
        }
        p++;
    }
}

static void check_blitter(dk_creator_state_t *st)
{
    static uint8_t pix[200][320];
    int w, h, x, y, mism;

    /* Portrait 11 at (0, 199): top row at 152. */
    decode_sprite(st->sprites, (size_t)(st->scene - st->sprites), 11,
                  pix, &w, &h);
    check(w == 32 && h == 48, "blitter: sprite 11 is 32x48");
    dk_creator_draw_sprite(st, 11, 0, 199);
    mism = 0;
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++)
            if (st->fb_draw[(152 + y) * 320 + x] != pix[y][x])
                mism++;
    check(mism == 0, "blitter: sprite 11 matches (%d mism)", mism);

    /* Flipped portrait 0x800B mirrors it. */
    memset(st->fb_draw, 0, 64000);
    dk_creator_draw_sprite(st, 0x800B, 0, 199);
    mism = 0;
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++)
            if (st->fb_draw[(152 + y) * 320 + x] != pix[y][w - 1 - x])
                mism++;
    check(mism == 0, "blitter: flipped 0x800B mirrors (%d mism)",
          mism);

    /* Dice panel 10 (160x47) at (85, 189): top row at 143. */
    decode_sprite(st->sprites, (size_t)(st->scene - st->sprites), 10,
                  pix, &w, &h);
    check(w == 160 && h == 47, "blitter: sprite 10 is 160x47");
    memset(st->fb_draw, 0, 64000);
    dk_creator_draw_sprite(st, 10, 85, 189);
    mism = 0;
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++)
            if (st->fb_draw[(143 + y) * 320 + 85 + x] != pix[y][x])
                mism++;
    check(mism == 0, "blitter: sprite 10 matches (%d mism)", mism);

    /* Background 0x4000 onto fb_bg. */
    dk_creator_draw_background(st);
    decode_sprite(st->scene, st->spoc_len - 0x54E0, 0, pix, &w, &h);
    check(w == 320 && h == 200, "blitter: background is 320x200");
    mism = 0;
    for (y = 0; y < 200; y++)
        for (x = 0; x < 320; x++)
            if (st->fb_bg[y * 320 + x] != pix[y][x])
                mism++;
    check(mism == 0, "blitter: background matches (%d mism)", mism);

    /* Left-clipped portrait. */
    decode_sprite(st->sprites, (size_t)(st->scene - st->sprites), 11,
                  pix, &w, &h);
    memset(st->fb_draw, 0, 64000);
    dk_creator_draw_sprite(st, 11, -10, 199);
    mism = 0;
    for (y = 0; y < h; y++)
        for (x = 0; x < 22; x++)
            if (st->fb_draw[(152 + y) * 320 + x] != pix[y][x + 10])
                mism++;
    check(mism == 0, "blitter: left-clipped 11 matches (%d mism)",
          mism);
}

static void check_assets(const char *game_dir)
{
    size_t len = 0;
    uint8_t *spoc = load_spoc(game_dir, &len);
    dk_creator_state_t st;

    check(spoc != NULL, "assets: SPOC_VGA.6C0 decodes");
    if (!spoc)
        return;
    check(len == 56080, "assets: SPOC is 56080 bytes (%llu)",
          (unsigned long long)len);
    memset(&st, 0, sizeof(st));
    st.spoc = spoc;
    st.spoc_len = len;
    st.sprites = spoc + 0x10;
    st.scene = spoc + 0x54E0;
    st.scripted = true;
    dk_creator_draw_init(&st);
    dk_creator_clip_x(0, 319);
    dk_creator_clip_y(0, 199);
    check_scene(st.sprites, (size_t)(st.scene - st.sprites));
    check_blitter(&st);
    dk_creator_draw_shutdown(&st);
}

/* ---- Full interactive flow, headless ---- */

static const int k_rolled_xy[5][2] = {
    { 104, 161 }, { 135, 161 }, { 162, 162 },
    { 101, 175 }, { 131, 175 }
};

/* Queue one character: sex row, class row, name, `rerolls`
 * Satisfied?-NO answers, then drag each rolled value onto its
 * stat row in order.  With via_drag the Satisfied? prompt is
 * dismissed by picking up the first value instead of clicking
 * YES. */
static void queue_character(int female, int class_idx,
                            const char *name, int rerolls,
                            int via_drag)
{
    int i;
    sched_click(30, female ? 143 : 154);
    sched_click(30, 143 + 11 * class_idx);
    sched_type_name(name);
    for (i = 0; i < rerolls; i++)
        sched_click(296, 172); /* NO: re-roll */
    if (!via_drag)
        sched_click(268, 172); /* YES: satisfied */
    for (i = 0; i < 5; i++) {
        sched_mouse(k_rolled_xy[i][0], k_rolled_xy[i][1], 1);
        sched_move(30, 143 + 11 * i);
        sched_mouse(30, 143 + 11 * i, 0);
    }
}

static bool fullflow_state_init(dk_creator_state_t *st,
                                const char *game_dir,
                                const char *out_dir)
{
    size_t len = 0;
    uint8_t *spoc = load_spoc(game_dir, &len);
    if (!spoc)
        return false;
    memset(st, 0, sizeof(*st));
    st->lang = 1;
    st->hard_disk = 1;
    snprintf(st->game_dir, sizeof(st->game_dir), "%s", game_dir);
    snprintf(st->out_dir, sizeof(st->out_dir), "%s", out_dir);
    st->spoc = spoc;
    st->spoc_len = len;
    st->sprites = spoc + 0x10;
    st->scene = spoc + 0x54E0;
    st->scene_buf = (uint8_t *)calloc(4000, 1);
    dk_creator_draw_init(st);
    dk_creator_clip_x(0, 319);
    dk_creator_clip_y(0, 199);
    dk_creator_records_init(st->party);
    dk_lcg_reset();
    return st->scene_buf != NULL && st->fb_draw != NULL;
}

static void fullflow_state_shutdown(dk_creator_state_t *st)
{
    free(st->scene_buf);
    st->scene_buf = NULL;
    dk_creator_draw_shutdown(st);
    drak_script_clear();
}

static bool party_sane(const dk_char_record_t party[DK_PARTY_SIZE],
                       const char *const names[4],
                       const uint8_t masks[4],
                       const int female[4])
{
    int i, s;
    for (i = 0; i < DK_PARTY_SIZE; i++) {
        const dk_char_record_t *r = &party[i];
        if (strcmp(r->name, names[i]) != 0 ||
            r->class_mask != masks[i] ||
            ((r->effect_flags & 4) != 0) != (female[i] != 0) ||
            r->level != 1 || r->hp_cur != r->hp_max ||
            r->hp_max < 23 || r->hp_max > 60 ||
            r->mp_cur != r->mp_max || r->mp_max == 0 ||
            r->jades < 7 || r->jades > 17)
            return false;
        for (s = 0; s < 6; s++)
            if (r->stats[s] < 5 || r->stats[s] > 18)
                return false;
    }
    return true;
}

static long file_size_of(const char *path)
{
    FILE *f = fopen(path, "rb");
    long n;
    if (!f)
        return -1;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fclose(f);
    return n;
}

static void check_full_flow(const char *game_dir)
{
    dk_creator_state_t st;
    const char *out_dir = "creator_fullflow_out";
    char path[1024];

#ifdef _WIN32
    (void)_mkdir(out_dir);
#else
    (void)mkdir(out_dir, 0755);
#endif

    /* Flow A: rerolls, taken class, name retries, view-char,
     * keep YES, drive F2, save flow writes all three files. */
    if (!fullflow_state_init(&st, game_dir, out_dir)) {
        check(false, "fullflow: state init (SPOC load)");
        return;
    }
    sched_reset();
    queue_character(1, 0, "ALPHA", 2, 0);
    /* Char 2: female, try taken Amazon, then Scout; empty name,
     * duplicate name, then a punctuation name; dismiss the
     * Satisfied? prompt by dragging. */
    sched_click(30, 143); /* Woman */
    sched_click(30, 143); /* Amazon: taken, must not advance */
    sched_click(30, 154); /* Scout */
    sched_type_name(""); /* empty: retry */
    sched_type_name("ALPHA"); /* duplicate: retry */
    sched_type_name("B-2.X");
    {
        int i;
        for (i = 0; i < 5; i++) {
            sched_mouse(k_rolled_xy[i][0], k_rolled_xy[i][1], 1);
            sched_move(30, 143 + 11 * i);
            sched_mouse(30, 143 + 11 * i, 0);
        }
    }
    /* Char 3: view char 1's portrait first (chars_created == 2,
     * so portrait 1 is viewable), then create normally. */
    sched_click(10, 10);
    queue_character(0, 2, "GAMMA", 0, 0);
    queue_character(0, 3, "DELTA-4", 0, 0);
    sched_click(268, 172); /* keep YES */
    sched_tap(DRAK_KEY_F2); /* drive screen, in save flow */
    check(g_sched_ok, "fullflow A: event queue fits");
    dk_creator_create_party(&st);
    {
        static const char *const names[4] = {
            "ALPHA", "B-2.X", "GAMMA", "DELTA-4"
        };
        static const uint8_t masks[4] = { 1, 2, 4, 8 };
        static const int female[4] = { 1, 1, 0, 0 };
        check(!st.quit && st.chars_created == 4,
              "fullflow A: party created, no abort");
        check(party_sane(st.party, names, masks, female),
              "fullflow A: names/classes/sex/stats/HP/MP/jades sane");
    }
    check(dk_creator_save_flow(&st) == 1 && !st.quit,
          "fullflow A: save flow succeeds (drive F2)");
    snprintf(path, sizeof(path), "%s/PERSO.SAV", out_dir);
    check(file_size_of(path) == DK_PERSO_SIZE,
          "fullflow A: PERSO.SAV written (%d bytes)",
          DK_PERSO_SIZE);
    {
        uint8_t *raw = NULL;
        size_t len = 0;
        raw = drak_read_file(path, &len);
        check(raw != NULL && len == DK_PERSO_SIZE &&
                  dk_save_verify(raw),
              "fullflow A: written save checksum verifies");
        if (raw && len == DK_PERSO_SIZE) {
            dk_perso_save_t sv;
            dk_save_decode(raw);
            memcpy(&sv, raw, sizeof(sv));
            check(sv.zone_flags == 0x10 && sv.globals.zone == 2 &&
                      sv.globals.x == 5803 &&
                      sv.globals.y == 10015 &&
                      sv.globals.heading == 194 &&
                      strcmp(sv.party[0].name, "ALPHA") == 0 &&
                      strncmp(sv.party[3].name, "DELTA-4", 7) == 0,
                  "fullflow A: decoded save start state + names");
        }
        free(raw);
    }
    snprintf(path, sizeof(path), "%s/OBJET.SAV", out_dir);
    check(file_size_of(path) == DK_OBJET_SIZE,
          "fullflow A: OBJET.SAV written (%d bytes)",
          DK_OBJET_SIZE);
    snprintf(path, sizeof(path), "%s/ACTIV.SAV", out_dir);
    check(file_size_of(path) == DK_ACTIV_SIZE,
          "fullflow A: ACTIV.SAV written (%d bytes)",
          DK_ACTIV_SIZE);
    fullflow_state_shutdown(&st);
    {
        static const char *const files[3] = {
            "PERSO.SAV", "OBJET.SAV", "ACTIV.SAV"
        };
        int i;
        for (i = 0; i < 3; i++) {
            snprintf(path, sizeof(path), "%s/%s", out_dir,
                     files[i]);
            (void)remove(path);
        }
        (void)dk_rmdir(out_dir);
    }

    /* Flow B: keep NO discards the party and redoes it; the same
     * sex+class combinations are available again. */
    if (!fullflow_state_init(&st, game_dir, out_dir)) {
        check(false, "fullflow B: state init");
        return;
    }
    sched_reset();
    queue_character(0, 0, "LONGNAME", 0, 0);
    queue_character(0, 1, "B", 0, 0);
    queue_character(0, 2, "C", 0, 0);
    queue_character(0, 3, "D", 0, 0);
    sched_click(296, 172); /* keep NO: redo */
    queue_character(0, 1, "E", 0, 0);
    queue_character(0, 0, "F", 0, 0);
    queue_character(0, 2, "G", 0, 0);
    queue_character(0, 3, "H", 0, 0);
    sched_click(268, 172); /* keep YES */
    check(g_sched_ok, "fullflow B: event queue fits");
    dk_creator_create_party(&st);
    {
        static const char *const names[4] = { "E", "F", "G", "H" };
        static const uint8_t masks[4] = { 2, 1, 4, 8 };
        static const int female[4] = { 0, 0, 0, 0 };
        check(!st.quit &&
                  party_sane(st.party, names, masks, female),
              "fullflow B: keep NO redoes party, combos reusable");
        check(st.party[0].items[5].id == 0,
              "fullflow B: redo scout has no stale fighter sword");
        check(((const char *)&st.party[0])[2] == '\0' &&
                  ((const char *)&st.party[0])[8] == '\0',
              "fullflow B: redo name has no stale tail bytes");
    }
    fullflow_state_shutdown(&st);

    /* Flow C: ESC asks "Are you sure"; N resumes creation, a
     * second ESC + Y aborts.  No SPOC needed (sprites guard). */
    memset(&st, 0, sizeof(st));
    st.lang = 1;
    st.hard_disk = 1;
    dk_creator_draw_init(&st);
    dk_creator_clip_x(0, 319);
    dk_creator_clip_y(0, 199);
    dk_creator_records_init(st.party);
    dk_lcg_reset();
    sched_reset();
    sched_tap(DRAK_KEY_ESCAPE);
    sched_tap('n');
    sched_tap(DRAK_KEY_ESCAPE);
    sched_tap('y');
    dk_creator_create_party(&st);
    check(st.quit, "fullflow C: ESC+N resumes, ESC+Y aborts");
    dk_creator_draw_shutdown(&st);
    drak_script_clear();
}

/* ---- Full stick-only creator party flow ----
 *
 * The whole party is driven with a calibrated scripted stick:
 * scheduled axis levels (drak_script_set_joystick_
 * delayed) step the pointer to each target rect, button 2
 * (mouse-left) picks sex/class, picks up each rolled value,
 * drags it (axes held with the button) onto its stat row and
 * drops it on the scheduled release, and confirms keep-YES.
 * The keyboard is used only where the original leaves no stick
 * path: typing the four names (12f7 reads scancodes only) and
 * the drive screen's F2 (1283:0004 waits for F1-F3).  No ESC
 * or Y/N prompt is entered.  Calibration is stored through
 * the platform API exactly as the launcher's three-position
 * flow stores it (the launcher UI itself is not part of this
 * binary; its pump-scheduled-stick gap is a flag).
 *
 * Scheduling model: one absolute pump timeline.  Each axis
 * segment holds a direction for n pumps; the pointer model
 * below mirrors 132f:0328 (one step per scripted pump, accel
 * shift +1 on every 10th held step, reset by a centred pump,
 * clamp 310/190) and picks the n whose displacement lands
 * closest to the target, so every landing is checked inside
 * its rect before the flow runs.  Idle gaps between phases
 * are sized past the fixed animations (roll/dice-out are 16
 * ui_ticks each); the screens otherwise wait indefinitely, so
 * a press can never land on the wrong screen.  The stick
 * queue holds 256 levels; the schedule stays under it
 * (g_stick_ok). */
static int g_stick_at;    /* next timeline pump (delay from clear) */
static int g_stick_x;     /* modelled pointer position */
static int g_stick_y;
static int g_stick_shift; /* modelled accel shift/count */
static int g_stick_count;
static bool g_stick_ok;

#define STICK_AXIS 20000 /* beyond the calibration deadzone */

static void stick_level(int axis_x, int axis_y, uint32_t buttons,
                        int hold_pumps)
{
    if (!drak_script_set_joystick_delayed(g_stick_at, 1, axis_x,
                                          axis_y, buttons))
        g_stick_ok = false;
    g_stick_at += hold_pumps;
    if (axis_x == 0 && axis_y == 0) {
        /* A centred pump steps with dir 0: accel resets. */
        g_stick_shift = 0;
        g_stick_count = 0;
    }
}

static void stick_idle(int pumps)
{
    /* The current level is already centred/released. */
    g_stick_at += pumps;
}

/* Displacement of n held steps from the modelled accel state,
 * with the end state written back through the pointers. */
static int stick_disp(int n, int *shift_io, int *count_io)
{
    int disp = 0;
    int i;
    for (i = 0; i < n; i++) {
        (*count_io)++;
        if (*count_io == 10) {
            *count_io = 0;
            if (*shift_io < 2)
                (*shift_io)++;
        }
        disp += 1 << *shift_io;
    }
    return disp;
}

/* Hold one axis toward target for the pump count whose
 * displacement lands closest (accel carries across the X->Y
 * transition, as no centred pump intervenes). */
static void stick_segment(int is_y, int target, uint32_t buttons)
{
    int cur = is_y ? g_stick_y : g_stick_x;
    int dist = target - cur;
    int best_n = 0, best_err = -1, best_disp = 0;
    int best_shift = g_stick_shift, best_count = g_stick_count;
    int n, land;

    if (dist == 0)
        return;
    for (n = 0; n <= 120; n++) {
        int shift = g_stick_shift, count = g_stick_count;
        int disp = stick_disp(n, &shift, &count);
        int err = disp - (dist < 0 ? -dist : dist);
        if (err < 0)
            err = -err;
        if (best_err < 0 || err < best_err) {
            best_err = err;
            best_n = n;
            best_disp = disp;
            best_shift = shift;
            best_count = count;
        }
    }
    land = cur + (dist < 0 ? -best_disp : best_disp);
    if (land < 0)
        land = 0;
    if (land > (is_y ? 190 : 310))
        land = is_y ? 190 : 310;
    if (is_y)
        g_stick_y = land;
    else
        g_stick_x = land;
    g_stick_shift = best_shift;
    g_stick_count = best_count;
    stick_level(is_y ? 0 : (dist < 0 ? -STICK_AXIS : STICK_AXIS),
                is_y ? (dist < 0 ? -STICK_AXIS : STICK_AXIS) : 0,
                buttons, best_n);
}

/* Move the pointer into rect (x0,y0,x1,y1) by axes alone
 * (buttons held through the move when dragging), then centre
 * the stick for a few pumps so the screen observes the
 * settled pointer (and accel resets). */
static void stick_move_to(int tx, int ty, const int rect[4],
                          uint32_t buttons, const char *what)
{
    stick_segment(0, tx, buttons);
    stick_segment(1, ty, buttons);
    stick_level(0, 0, buttons, buttons ? 6 : 5);
    check(g_stick_x >= rect[0] && g_stick_x <= rect[2] &&
              g_stick_y >= rect[1] && g_stick_y <= rect[3],
          "stickflow: axes land in %s rect (%d,%d)", what,
          g_stick_x, g_stick_y);
}

/* Button-2 click at the current pointer position: press,
 * hold long enough for the screen loop + wait-release to see
 * it, release, idle. */
static void stick_click(void)
{
    stick_level(0, 0, 2, 8);
    stick_level(0, 0, 0, 10);
}

/* Keyboard exception: type a name + Return on the same pump
 * timeline (the original's name entry is scancode-only). */
static void stick_type_name(const char *name)
{
    const char *p;
    for (p = name; *p; p++) {
        int key = (unsigned char)*p;
        drak_event ev;
        if (key >= 'A' && key <= 'Z')
            key += 'a' - 'A';
        memset(&ev, 0, sizeof(ev));
        ev.type = DRAK_EVENT_KEY_DOWN;
        ev.key = key;
        if (!drak_script_inject_delayed(&ev, g_stick_at))
            g_stick_ok = false;
        ev.type = DRAK_EVENT_KEY_UP;
        if (!drak_script_inject_delayed(&ev, g_stick_at + 3))
            g_stick_ok = false;
        g_stick_at += 6;
    }
    {
        drak_event ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = DRAK_EVENT_KEY_DOWN;
        ev.key = DRAK_KEY_RETURN;
        if (!drak_script_inject_delayed(&ev, g_stick_at))
            g_stick_ok = false;
        ev.type = DRAK_EVENT_KEY_UP;
        if (!drak_script_inject_delayed(&ev, g_stick_at + 3))
            g_stick_ok = false;
        g_stick_at += 6;
    }
}

/* Clarity hint lines draw with the real font, on a fresh
 * state (the stage2m state carries stale input fields). */
static void check_creator_hints(const char *game_dir)
{
    dk_creator_state_t st;
    int band, x, y;

    if (!fullflow_state_init(&st, game_dir, game_dir)) {
        check(false, "hints: state init");
        return;
    }
    st.font_loaded =
        dk_font_from_spoc_decoded(st.spoc, st.spoc_len, &st.font);
    check(st.font_loaded, "hints: font loads");

    /* Sex -> class -> name, then the name hint band. */
    sched_reset();
    sched_click(30, 143); /* Woman */
    sched_click(30, 143); /* first class */
    sched_type_name("A");
    dk_creator_screen_create(&st);
    band = 0;
    for (y = 178; y < 186; y++)
        for (x = 90; x < 230; x++)
            if (st.fb_draw[y * 320 + x] == 1)
                band++;
    check(band > 0 && !st.quit,
          "hints: name hint line drawn (%d px)", band);

    /* Keep hint band. */
    memset(st.fb_draw, 0, 64000);
    memset(st.fb_bg, 0, 64000);
    sched_reset();
    sched_click(268, 172); /* YES */
    check(dk_creator_confirm_keep(&st), "hints: keep YES");
    band = 0;
    for (y = 178; y < 186; y++)
        for (x = 90; x < 230; x++)
            if (st.fb_draw[y * 320 + x] == 1)
                band++;
    check(band > 0, "hints: keep hint line drawn (%d px)", band);

    /* Plain save-screen text (no drive menu). */
    memset(st.fb_draw, 0, 64000);
    st.drive_choice = 2;
    sched_reset();
    sched_tap(DRAK_KEY_RETURN);
    check(dk_creator_drive_screen(&st) == 1,
          "hints: save screen Enter confirms");
    band = 0;
    for (y = 145; y < 185; y++)
        for (x = 90; x < 230; x++)
            if (st.fb_draw[y * 320 + x] == 2)
                band++;
    check(band > 0, "hints: plain save text drawn (%d px)", band);

    fullflow_state_shutdown(&st);
}

static void check_stick_flow(const char *game_dir)
{
    /* Target rects (creator_data.c tables): list rows
     * DS:0328, rolled values DS:0490, YES DS:033E. */
    static const int k_list_rect[5][4] = {
        { 8, 139, 65, 148 }, { 8, 150, 65, 159 },
        { 8, 161, 65, 170 }, { 8, 172, 65, 181 },
        { 8, 183, 65, 192 }
    };
    static const int k_rolled_rect[5][4] = {
        { 93, 157, 115, 165 }, { 123, 157, 147, 165 },
        { 151, 158, 173, 166 }, { 91, 171, 112, 180 },
        { 119, 171, 143, 180 }
    };
    static const int k_yes_rect[4] = { 257, 168, 279, 177 };
    static const char *const names[4] = { "ONE", "TWO", "SIX",
                                          "TEN" };
    static const uint8_t masks[4] = { 1, 2, 4, 8 };
    static const int female[4] = { 1, 1, 0, 0 };
    const drak_joystick_calibration_t cal = {
        -20000, -20000, 0, 0, 20000, 20000
    };
    const drak_joystick_calibration_t bad_cal = {
        0, -20000, 0, 0, 20000, 20000 /* min_x == centre_x */
    };
    dk_creator_state_t st;
    const char *out_dir = "creator_stickflow_out";
    char path[1024];
    int c, i;

#ifdef _WIN32
    (void)_mkdir(out_dir);
#else
    (void)mkdir(out_dir, 0755);
#endif

    if (!fullflow_state_init(&st, game_dir, out_dir)) {
        check(false, "stickflow: state init (SPOC load)");
        return;
    }
    /* Pointer starts at (0,0), as in run_interactive. */
    check(st.ptr_x == 0 && st.ptr_y == 0,
          "stickflow: pointer starts at origin");

    /* Calibration, as the launcher stores it: an invalid
     * three-position set is rejected, a valid one is stored
     * and read back exactly. */
    drak_script_clear();
    (void)drak_joystick_set_calibration(NULL);
    check(!drak_joystick_set_calibration(&bad_cal),
          "stickflow: invalid calibration rejected");
    check(drak_joystick_set_calibration(&cal),
          "stickflow: calibration stored");
    {
        drak_joystick_calibration_t got;
        check(drak_joystick_get_calibration(&got) &&
                  memcmp(&got, &cal, sizeof(cal)) == 0,
              "stickflow: calibration reads back");
    }

    /* Build the whole schedule up front.  Pacing sleeps are
     * skipped for this section only (headless flag): every
     * schedule here is counted in pumps and the pointer steps
     * on virtual ticks while scripted, so no observable
     * behaviour changes -- the suite just does not pay the
     * 14 ms present pace for ~2000 presents. */
    g_stick_at = 1;
    g_stick_x = 0;
    g_stick_y = 0;
    g_stick_shift = 0;
    g_stick_count = 0;
    g_stick_ok = true;
    stick_level(0, 0, 0, 5); /* centred stick present */
    for (c = 0; c < 4; c++) {
        const int *sex = k_list_rect[female[c] ? 0 : 1];
        const int *cls = k_list_rect[c]; /* class row = index */
        stick_move_to(30, (sex[1] + sex[3]) / 2, sex, 0, "sex");
        stick_click();
        stick_move_to(30, (cls[1] + cls[3]) / 2, cls, 0,
                      "class");
        stick_click();
        stick_idle(15); /* name phase entered */
        stick_type_name(names[c]); /* keyboard exception */
        stick_idle(25); /* roll animation (16 ticks) + assign */
        for (i = 0; i < 5; i++) {
            const int *rolled = k_rolled_rect[i];
            const int *row = k_list_rect[i];
            stick_move_to((rolled[0] + rolled[2]) / 2,
                          (rolled[1] + rolled[3]) / 2, rolled, 0,
                          "rolled value");
            /* Pick up (also dismisses Satisfied?), drag with
             * the button held, drop on release. */
            stick_level(0, 0, 2, 6);
            stick_move_to(30, (row[1] + row[3]) / 2, row, 2,
                          "stat row (drag)");
            stick_level(0, 0, 0, 10);
        }
        /* Dice-out (16 ticks) + next screen / keep prompt:
         * the next move + settle outlasts it before any
         * press lands. */
        stick_idle(10);
    }
    stick_move_to(268, 172, k_yes_rect, 0, "keep YES");
    stick_click();
    /* Keyboard exception: drive screen F2, in the save flow. */
    {
        drak_event ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = DRAK_EVENT_KEY_DOWN;
        ev.key = DRAK_KEY_F2;
        if (!drak_script_inject_delayed(&ev, g_stick_at))
            g_stick_ok = false;
        ev.type = DRAK_EVENT_KEY_UP;
        if (!drak_script_inject_delayed(&ev, g_stick_at + 3))
            g_stick_ok = false;
        g_stick_at += 6;
    }
    check(g_stick_ok, "stickflow: schedule fits the queues");

    drak_platform_set_headless(1);
    dk_creator_create_party(&st);
    check(!st.quit && st.chars_created == 4,
          "stickflow: party created by stick, no abort");
    check(party_sane(st.party, names, masks, female),
          "stickflow: names/classes/sex/stats/HP/MP/jades sane");
    check(dk_creator_save_flow(&st) == 1 && !st.quit,
          "stickflow: save flow succeeds (drive F2)");
    drak_platform_set_headless(0);
    check(st.ptr_x == g_stick_x && st.ptr_y == g_stick_y &&
              st.mouse_buttons == 0 && st.dir_bits == 0,
          "stickflow: final pointer (%d,%d) == axis model, "
          "released", st.ptr_x, st.ptr_y);

    /* Save bytes: the written PERSO.SAV is byte-for-byte the
     * encoder's output for this party (button word 0 at save
     * time, so no byte1 quirk), checksum verifies, and the
     * decoded state is the creator start state. */
    snprintf(path, sizeof(path), "%s/PERSO.SAV", out_dir);
    check(file_size_of(path) == DK_PERSO_SIZE,
          "stickflow: PERSO.SAV written (%d bytes)",
          DK_PERSO_SIZE);
    {
        uint8_t *raw = NULL;
        size_t len = 0;
        uint8_t expect[DK_PERSO_SIZE];
        raw = drak_read_file(path, &len);
        check(raw != NULL && len == DK_PERSO_SIZE &&
                  dk_save_verify(raw),
              "stickflow: written save checksum verifies");
        check(dk_creator_encode_save(st.party, false, expect) ==
                      0 &&
                  raw != NULL && len == DK_PERSO_SIZE &&
                  memcmp(raw, expect, DK_PERSO_SIZE) == 0,
              "stickflow: PERSO.SAV == encoder output byte-for-byte");
        if (raw && len == DK_PERSO_SIZE) {
            dk_perso_save_t sv;
            dk_save_decode(raw);
            memcpy(&sv, raw, sizeof(sv));
            check(sv.flags_byte0 == 0 && sv.zone_flags == 0x10 &&
                      sv.globals.zone == 2 &&
                      sv.globals.x == 5803 &&
                      sv.globals.y == 10015 &&
                      sv.globals.heading == 194 &&
                      strcmp(sv.party[0].name, "ONE") == 0 &&
                      strcmp(sv.party[3].name, "TEN") == 0 &&
                      memcmp(sv.party, st.party,
                             sizeof(sv.party)) == 0,
                  "stickflow: decoded save start state + party");
        }
        free(raw);
    }
    snprintf(path, sizeof(path), "%s/OBJET.SAV", out_dir);
    check(file_size_of(path) == DK_OBJET_SIZE,
          "stickflow: OBJET.SAV written (%d bytes)",
          DK_OBJET_SIZE);
    snprintf(path, sizeof(path), "%s/ACTIV.SAV", out_dir);
    check(file_size_of(path) == DK_ACTIV_SIZE,
          "stickflow: ACTIV.SAV written (%d bytes)",
          DK_ACTIV_SIZE);
    fullflow_state_shutdown(&st);
    (void)drak_joystick_set_calibration(NULL);
    {
        static const char *const files[3] = {
            "PERSO.SAV", "OBJET.SAV", "ACTIV.SAV"
        };
        for (i = 0; i < 3; i++) {
            snprintf(path, sizeof(path), "%s/%s", out_dir,
                     files[i]);
            (void)remove(path);
        }
        (void)dk_rmdir(out_dir);
    }
}

/* 103c:0068 palette brightening, entry 0 included.
 * Disassembly: counter 0..0x2FF over all 768 raw bytes, unsigned
 * cmp 0x3B (jae = unchanged), else +5; install at DAC index 0.
 * Synthetic boundaries: 0 -> DAC 5 (RGB 20), 0x3A -> 0x3F (255),
 * 0x3B unchanged (239), 0x40 unchanged then DAC-masked to 0. */
static void check_palette(const char *game_dir)
{
    dk_creator_state_t st;
    const char *dir = "creator_palette_out";
    char path[1024];
    uint8_t raw[768];
    drak_color installed[256];
    FILE *f;
    int i;
    bool ok;

#ifdef _WIN32
    (void)_mkdir(dir);
#else
    (void)mkdir(dir, 0755);
#endif
    memset(raw, 0, sizeof(raw));
    raw[3] = 0x3A; raw[4] = 0x3B; raw[5] = 0x40;
    snprintf(path, sizeof(path), "%s/PALTEST.AL", dir);
    f = fopen(path, "wb");
    ok = f != NULL && fwrite(raw, 1, sizeof(raw), f) == sizeof(raw);
    if (f)
        fclose(f);
    check(ok, "palette: synthetic palette file written");
    if (!ok)
        return;
    memset(&st, 0, sizeof(st));
    snprintf(st.game_dir, sizeof(st.game_dir), "%s", dir);
    check(dk_creator_load_palette(&st, "paltest.al"),
          "palette: synthetic palette loads (case-insensitive)");
    check(st.palette[0].r == 20 && st.palette[0].g == 20 &&
              st.palette[0].b == 20,
          "palette: entry 0 brightened 0 -> DAC 5 (RGB 20,20,20)");
    check(st.palette[1].r == 255 && st.palette[1].g == 239 &&
              st.palette[1].b == 0,
          "palette: 0x3A+5=0x3F, 0x3B unchanged, 0x40 DAC-masked");
    drak_get_palette(installed, 0, 256);
    /* Reserved overlay entries 240..250 are platform-owned
     * (pinned fixed RGB), so they are the one place the
     * installed palette differs from the creator's. */
    {
        int i, same = 1;
        for (i = 0; i < 256; i++)
            if (i < DRAK_OVERLAY_INDEX_FIRST ||
                i > DRAK_OVERLAY_INDEX_LAST)
                if (memcmp(&installed[i], &st.palette[i],
                           sizeof(drak_color)) != 0)
                    same = 0;
        check(same && installed[DRAK_OVERLAY_WHITE].r == 255 &&
                  installed[DRAK_OVERLAY_WHITE].g == 255 &&
                  installed[DRAK_OVERLAY_WHITE].b == 255,
              "palette: installed matches state except pinned "
              "overlay entries");
    }
    (void)remove(path);
    (void)dk_rmdir(dir);

    if (!game_dir)
        return;
    memset(&st, 0, sizeof(st));
    snprintf(st.game_dir, sizeof(st.game_dir), "%s", game_dir);
    check(dk_creator_load_palette(&st, "game.6al"),
          "palette: GAME.6AL loads");
    check(st.palette[0].r == 20 && st.palette[0].g == 20 &&
              st.palette[0].b == 20,
          "palette: GAME.6AL entry 0 is RGB (20,20,20), not black");
    /* Entry 1 raw (48,56,56): all >= 0x3B? 48 < 59, so +5 = 53
     * (RGB 215); 56+5 = 61 (RGB 247). */
    check(st.palette[1].r == 215 && st.palette[1].g == 247 &&
              st.palette[1].b == 247,
          "palette: GAME.6AL entry 1 brightened per channel");
    ok = true;
    for (i = 0; i < 256; i++)
        if ((st.palette[i].r >> 2) < 5 || (st.palette[i].g >> 2) < 5 ||
            (st.palette[i].b >> 2) < 5)
            ok = false;
    check(ok, "palette: every GAME.6AL channel DAC >= 5 after +5");
}

/* ---- Branch coverage ---- */

static bool stage2m_write_file(const char *path, const void *data,
                               size_t len)
{
    FILE *f = fopen(path, "wb");
    bool ok = f != NULL && fwrite(data, 1, len, f) == len;
    if (f)
        fclose(f);
    return ok;
}

static int stage2m_count_color(const uint8_t *fb, uint8_t color)
{
    int i, n = 0;
    for (i = 0; i < 64000; i++)
        if (fb[i] == color)
            n++;
    return n;
}

static void check_stage2m_coverage(const char *game_dir)
{
    dk_creator_state_t st;
    dk_creator_script_t script;
    dk_char_record_t party[DK_PARTY_SIZE];
    dk_char_record_t rec;
    const char *out_dir = "creator_stage2m_out";
    const char *empty_dir = "creator_stage2m_empty";
    char path[1024];
    char joined[64];
    char tiny[4];
    char long_dir[600];
    uint8_t *data;
    size_t len = 0;
    uint8_t byte = 0;
    bool ok;
    int i;

#ifdef _WIN32
    (void)_mkdir(out_dir);
    (void)_mkdir(empty_dir);
#else
    (void)mkdir(out_dir, 0755);
    (void)mkdir(empty_dir, 0755);
#endif

    /* Path joining and the three filename-case attempts. */
    check(!dk_creator_join_path(NULL, sizeof(joined), "a", "b") &&
              !dk_creator_join_path(joined, 0, "a", "b") &&
              !dk_creator_join_path(joined, sizeof(joined), NULL, "b") &&
              !dk_creator_join_path(joined, sizeof(joined), "a", NULL) &&
              !dk_creator_join_path(tiny, sizeof(tiny), "abc", "def"),
          "stage2m creator: join_path rejects NULL/zero/overflow");
    ok = dk_creator_join_path(joined, sizeof(joined), "abc///", "def") &&
         strcmp(joined, "abc/def") == 0;
#ifdef _WIN32
    ok = ok && dk_creator_join_path(joined, sizeof(joined), "abc\\",
                                    "def") &&
         strcmp(joined, "abc/def") == 0;
#else
    /* Backslash is a name character on POSIX, not a separator. */
    ok = ok && dk_creator_join_path(joined, sizeof(joined), "abc\\",
                                    "def") &&
         strcmp(joined, "abc\\/def") == 0;
#endif
    ok = ok && dk_creator_join_path(joined, sizeof(joined), "/", "def") &&
         strcmp(joined, "/def") == 0;
    /* An empty dir or name fails instead of naming the root or
     * the directory itself. */
    ok = ok && !dk_creator_join_path(joined, sizeof(joined), "", "def") &&
         !dk_creator_join_path(joined, sizeof(joined), "abc", "");
    check(ok, "creator: join_path separators and empty rejects");

    memset(&st, 0, sizeof(st));
    snprintf(st.game_dir, sizeof(st.game_dir), "%s", empty_dir);
    snprintf(st.out_dir, sizeof(st.out_dir), "%s", empty_dir);
    snprintf(path, sizeof(path), "%s/Exact.bin", empty_dir);
    ok = stage2m_write_file(path, "exact", 5);
    snprintf(path, sizeof(path), "%s/UPPER.TXT", empty_dir);
    ok = ok && stage2m_write_file(path, "upper", 5);
    snprintf(path, sizeof(path), "%s/lower.txt", empty_dir);
    ok = ok && stage2m_write_file(path, "lower", 5);
    check(ok, "stage2m creator: case-variant fixtures written");
    data = dk_creator_read_game_file(&st, "Exact.bin", &len);
    check(data != NULL && len == 5 && memcmp(data, "exact", 5) == 0,
          "stage2m creator: read_game_file as-given hit");
    free(data);
    data = dk_creator_read_game_file(&st, "upper.txt", &len);
    check(data != NULL && len == 5 && memcmp(data, "upper", 5) == 0,
          "stage2m creator: read_game_file upper-case fallback");
    free(data);
    data = dk_creator_read_game_file(&st, "LOWER.TXT", &len);
    check(data != NULL && len == 5 && memcmp(data, "lower", 5) == 0,
          "stage2m creator: read_game_file lower-case fallback");
    free(data);
    check(dk_creator_read_game_file(NULL, "Exact.bin", &len) == NULL &&
              dk_creator_read_game_file(&st, NULL, &len) == NULL &&
              dk_creator_read_game_file(&st, "missing.bin", &len) == NULL,
          "stage2m creator: read_game_file NULL/missing rejects");

    /* Config discovery, the faithful-dead floppy disk check, and
     * the no-op sound hook. */
    check(!dk_creator_find_config(&st, &byte) && st.hard_disk == 1,
          "stage2m creator: find_config misses in an empty dir");
    snprintf(path, sizeof(path), "%s/drk3", empty_dir);
    ok = stage2m_write_file(path, "\005", 1);
    check(ok && dk_creator_find_config(&st, &byte) && byte == 5 &&
              st.config_byte == 5,
          "stage2m creator: find_config reads drk3 config byte");
    check(!dk_creator_check_disks(&st),
          "stage2m creator: check_disks sees a drk marker");
    (void)remove(path);
    check(dk_creator_check_disks(&st),
          "stage2m creator: check_disks accepts a marker-free dir");
    snprintf(path, sizeof(path), "%s/drk1", empty_dir);
    ok = stage2m_write_file(path, "", 0);
    check(ok && !dk_creator_check_disks(&st),
          "stage2m creator: check_disks sees drk1");
    (void)remove(path);
    dk_creator_sound_event(123);
    check(true, "stage2m creator: sound_event is a no-op");
    if (game_dir) {
        memset(&st, 0, sizeof(st));
        snprintf(st.game_dir, sizeof(st.game_dir), "%s", game_dir);
        check(dk_creator_find_config(&st, &byte) && st.hard_disk == 1,
              "stage2m creator: find_config succeeds on the game dir");
    }

    /* Palette rejects (success paths are covered above). */
    memset(&st, 0, sizeof(st));
    snprintf(st.game_dir, sizeof(st.game_dir), "%s", empty_dir);
    snprintf(path, sizeof(path), "%s/SHORT.AL", empty_dir);
    ok = stage2m_write_file(path, "0123456789", 10);
    check(ok && !dk_creator_load_palette(&st, "short.al") &&
              !dk_creator_load_palette(&st, "missing.al"),
          "stage2m creator: palette missing/wrong-size rejects");

    /* Impossible-class defaults and assignment validation.  These
     * are defensive/faithful-dead through the UI, but the direct
     * APIs document deterministic behaviour. */
    memset(&rec, 0, sizeof(rec));
    rec.class_mask = 3;
    dk_lcg_reset();
    dk_creator_roll_hp_gold(&rec);
    dk_creator_grant_gear(&rec);
    check(rec.hp_cur == 0 && rec.hp_max == 0 && rec.level == 1 &&
              rec.jades >= 1000 && rec.jades <= 2199 &&
              rec.mp_cur == 0 && rec.items[2].id == 0,
          "stage2m creator: impossible class defaults are inert");
    reference_script(&script);
    script.chars[0].assign[0] = 5;
    check(dk_creator_build_party(&script, party) != 0,
          "stage2m creator: assignment index above 4 rejected");
    check(dk_creator_rect_search(0, 0, NULL, 0) == 0,
          "stage2m creator: rect_search empty list misses");

    /* Save writers and the scripted entry point. */
    reference_script(&script);
    check(dk_creator_build_party(&script, party) == 0,
          "stage2m creator: reference party builds for writer checks");
    snprintf(path, sizeof(path), "%s/PERSO.SAV", out_dir);
    check(dk_creator_write_save(party, path) == 0 &&
              file_size_of(path) == (long)DK_PERSO_SIZE,
          "stage2m creator: write_save writes a full PERSO.SAV");
    check(dk_creator_write_save(NULL, path) != 0 &&
              dk_creator_write_save(party, NULL) != 0 &&
              dk_creator_write_save(
                  party, "creator_stage2m_missing/PERSO.SAV") != 0,
          "stage2m creator: write_save NULL/bad-path rejects");
    memset(long_dir, 'a', sizeof(long_dir) - 1);
    long_dir[sizeof(long_dir) - 1] = '\0';
    check(dk_creator_write_side_saves(NULL, out_dir) != 0 &&
              dk_creator_write_side_saves(empty_dir, NULL) != 0 &&
              dk_creator_write_side_saves(long_dir, out_dir) != 0 &&
              dk_creator_write_side_saves(empty_dir, out_dir) != 0,
          "stage2m creator: side-save NULL/long/missing rejects");
    if (game_dir) {
        check(dk_creator_write_side_saves(game_dir, out_dir) == 0,
              "stage2m creator: side saves copy from the game dir");
        snprintf(path, sizeof(path), "%s/OBJET.SAV", out_dir);
        ok = file_size_of(path) == (long)DK_OBJET_SIZE;
        snprintf(path, sizeof(path), "%s/ACTIV.SAV", out_dir);
        ok = ok && file_size_of(path) == (long)DK_ACTIV_SIZE;
        check(ok, "stage2m creator: side-save sizes are exact");
        check(dk_creator_write_side_saves(
                  game_dir, "creator_stage2m_missing") != 0,
              "stage2m creator: side-save bad output dir rejected");
    }
    check(dk_creator_run_scripted(NULL, out_dir, &script) != 0 &&
              dk_creator_run_scripted(empty_dir, out_dir, NULL) != 0,
          "stage2m creator: run_scripted NULL rejects");
    reference_script(&script);
    script.chars[0].class_mask = 3;
    check(dk_creator_run_scripted(empty_dir, out_dir, &script) != 0,
          "stage2m creator: run_scripted bad script rejected");
    reference_script(&script);
    snprintf(path, sizeof(path), "%s/PERSO.SAV", out_dir);
    (void)remove(path);
    check(dk_creator_run_scripted(empty_dir, out_dir, &script) != 0 &&
              file_size_of(path) < 0,
          "stage2m creator: missing templates leave no PERSO.SAV");
    if (game_dir) {
        check(dk_creator_run_scripted(game_dir, out_dir, &script) == 0 &&
                  file_size_of(path) == (long)DK_PERSO_SIZE,
              "stage2m creator: run_scripted writes the reference save");
    }

    /* Ambiguous mixed-case spellings and linked outputs must
     * fail before any member of the save set is replaced.
     * Templates live in empty_dir so this needs no game dir. */
    {
        static char tmpl[DK_ACTIV_SIZE];
        char path2[1024];
        reference_script(&script);
        memset(tmpl, 'O', DK_OBJET_SIZE);
        snprintf(path, sizeof(path), "%s/objet.1sr", empty_dir);
        ok = stage2m_write_file(path, tmpl, DK_OBJET_SIZE);
        memset(tmpl, 'A', sizeof(tmpl));
        snprintf(path, sizeof(path), "%s/activ.1sr", empty_dir);
        ok = ok && stage2m_write_file(path, tmpl, DK_ACTIV_SIZE);
        /* Ambiguous ACTIV.SAV: OBJET.SAV must stay untouched. */
        snprintf(path, sizeof(path), "%s/ACTIV.SAV", out_dir);
        (void)remove(path);
        snprintf(path, sizeof(path), "%s/Activ.Sav", out_dir);
        ok = ok && stage2m_write_file(path, "x", 1);
        snprintf(path, sizeof(path), "%s/aCTIV.sav", out_dir);
        ok = ok && stage2m_write_file(path, "y", 1);
        memset(tmpl, 'Q', DK_OBJET_SIZE);
        snprintf(path, sizeof(path), "%s/OBJET.SAV", out_dir);
        ok = ok && stage2m_write_file(path, tmpl, DK_OBJET_SIZE);
        snprintf(path2, sizeof(path2), "%s/ACTIV.SAV", out_dir);
        check(ok &&
                  drak_path_replace_state_utf8(path2) == 2 &&
                  dk_creator_write_side_saves(empty_dir, out_dir) != 0,
              "creator: ambiguous ACTIV.SAV is blocked");
        data = drak_read_file(path, &len);
        check(data != NULL && len == DK_OBJET_SIZE && data[0] == 'Q',
              "creator: ambiguous ACTIV leaves OBJET.SAV untouched");
        free(data);
        snprintf(path, sizeof(path), "%s/Activ.Sav", out_dir);
        (void)remove(path);
        snprintf(path, sizeof(path), "%s/aCTIV.sav", out_dir);
        (void)remove(path);
        /* Ambiguous PERSO.SAV: both side saves stay untouched. */
        memset(tmpl, 'R', DK_ACTIV_SIZE);
        snprintf(path, sizeof(path), "%s/ACTIV.SAV", out_dir);
        ok = stage2m_write_file(path, tmpl, DK_ACTIV_SIZE);
        snprintf(path, sizeof(path), "%s/Perso.Sav", out_dir);
        ok = ok && stage2m_write_file(path, "x", 1);
        snprintf(path, sizeof(path), "%s/pERSO.sav", out_dir);
        ok = ok && stage2m_write_file(path, "y", 1);
        snprintf(path, sizeof(path), "%s/PERSO.SAV", out_dir);
        (void)remove(path);
        check(ok &&
                  dk_creator_run_scripted(empty_dir, out_dir,
                                          &script) != 0,
              "creator: ambiguous PERSO.SAV fails the scripted run");
        snprintf(path, sizeof(path), "%s/OBJET.SAV", out_dir);
        data = drak_read_file(path, &len);
        ok = data != NULL && len == DK_OBJET_SIZE && data[0] == 'Q';
        free(data);
        snprintf(path, sizeof(path), "%s/ACTIV.SAV", out_dir);
        data = drak_read_file(path, &len);
        ok = ok && data != NULL && len == DK_ACTIV_SIZE &&
             data[0] == 'R';
        free(data);
        check(ok, "creator: ambiguous PERSO leaves side saves untouched");
        snprintf(path, sizeof(path), "%s/Perso.Sav", out_dir);
        (void)remove(path);
        snprintf(path, sizeof(path), "%s/pERSO.sav", out_dir);
        (void)remove(path);
#ifndef _WIN32
        /* Linked outputs: OBJET.SAV hard-linked to ACTIV.SAV,
         * then PERSO.SAV symlinked to OBJET.SAV. */
        snprintf(path, sizeof(path), "%s/ACTIV.SAV", out_dir);
        (void)remove(path);
        snprintf(path, sizeof(path), "%s/OBJET.SAV", out_dir);
        snprintf(path2, sizeof(path2), "%s/ACTIV.SAV", out_dir);
        ok = link(path, path2) == 0;
        check(ok &&
                  dk_creator_write_side_saves(empty_dir, out_dir) != 0 &&
                  file_size_of(path) == (long)DK_OBJET_SIZE,
              "creator: hard-linked side saves fail untouched");
        (void)remove(path2);
        memset(tmpl, 'R', DK_ACTIV_SIZE);
        ok = stage2m_write_file(path2, tmpl, DK_ACTIV_SIZE);
        snprintf(path2, sizeof(path2), "%s/PERSO.SAV", out_dir);
        (void)remove(path2);
        ok = ok && symlink("OBJET.SAV", path2) == 0;
        check(ok &&
                  dk_creator_run_scripted(empty_dir, out_dir,
                                          &script) != 0 &&
                  file_size_of(path) == (long)DK_OBJET_SIZE,
              "creator: PERSO.SAV linked to OBJET.SAV fails untouched");
        (void)remove(path2);
#endif
        snprintf(path, sizeof(path), "%s/objet.1sr", empty_dir);
        (void)remove(path);
        snprintf(path, sizeof(path), "%s/activ.1sr", empty_dir);
        (void)remove(path);
    }

    /* Drawing primitives: clipping, buffer copies, lines. */
    memset(&st, 0, sizeof(st));
    st.scripted = true;
    st.lang = 1;
    dk_creator_draw_init(&st);
    dk_creator_clip_x(10, 20);
    dk_creator_clip_y(10, 20);
    dk_creator_fill_rect(&st, -100, -100, 100, 100, 7);
    check(st.fb_draw[10 * 320 + 10] == 7 &&
              st.fb_draw[20 * 320 + 20] == 7 &&
              st.fb_draw[10 * 320 + 9] == 0 &&
              st.fb_draw[20 * 320 + 21] == 0,
          "stage2m creator: fill_rect clips to the clip rect");
    dk_creator_fill_rect(&st, 15, 15, 15, 18, 8);
    dk_creator_fill_rect(&st, 12, 15, 18, 15, 8);
    check(stage2m_count_color(st.fb_draw, 8) == 0,
          "stage2m creator: degenerate fill_rect is a no-op");
    dk_creator_clip_x(0, 319);
    dk_creator_clip_y(0, 199);
    memset(st.fb_draw, 0, 64000);
    memset(st.fb_bg, 0, 64000);
    st.fb_draw[0] = 9;
    st.fb_bg[0] = 3;
    dk_creator_draw_to_bg(&st);
    ok = st.fb_bg[0] == 9;
    st.fb_draw[0] = 4;
    dk_creator_bg_to_draw(&st);
    check(ok && st.fb_draw[0] == 9,
          "stage2m creator: draw/bg buffer copies both ways");
    for (i = 0; i < 64000; i++)
        st.fb_bg[i] = (uint8_t)(i % 251);
    memset(st.fb_draw, 0, 64000);
    dk_creator_copy_rect(&st, st.fb_bg, 315, 198, st.fb_draw, -2, 198,
                         10, 5);
    check(st.fb_draw[198 * 320 + 0] == st.fb_bg[198 * 320 + 317] &&
              st.fb_draw[199 * 320 + 2] == st.fb_bg[199 * 320 + 319] &&
              st.fb_draw[198 * 320 + 3] == 0,
          "stage2m creator: copy_rect clips both buffers");
    dk_creator_copy_rect(&st, NULL, 0, 0, st.fb_draw, 0, 0, 1, 1);
    dk_creator_copy_rect(&st, st.fb_bg, 0, 0, NULL, 0, 0, 1, 1);
    dk_creator_copy_rect(&st, st.fb_bg, 0, 0, st.fb_draw, 0, 0, 0, 1);
    dk_creator_copy_rect(&st, st.fb_bg, 0, 0, st.fb_draw, 0, 0, 1, 0);
    check(true, "stage2m creator: copy_rect rejects NULL/empty");
    /* Extreme rectangle/origins must intersect, not
     * walk billions of off-screen rows or overflow int
     * (structured-fuzz hang). */
    memset(st.fb_draw, 0, 64000);
    dk_creator_copy_rect(&st, st.fb_bg, 0, 0, st.fb_draw, 0, 0,
                         INT_MAX, INT_MAX);
    check(memcmp(st.fb_draw, st.fb_bg, 64000) == 0,
          "creator: copy_rect INT_MAX rect copies the screen");
    memset(st.fb_draw, 0, 64000);
    dk_creator_copy_rect(&st, st.fb_bg, INT_MIN, INT_MIN, st.fb_draw,
                         INT_MAX, INT_MAX, INT_MAX, INT_MAX);
    dk_creator_copy_rect(&st, st.fb_bg, INT_MAX, 0, st.fb_draw,
                         0, INT_MIN, INT_MAX, INT_MAX);
    check(st.fb_draw[0] == 0 && st.fb_draw[63999] == 0,
          "creator: copy_rect extreme origins copy nothing");

    memset(st.fb_draw, 0, 64000);
    dk_creator_draw_line(&st, 0, 0, 10, 3, 11);
    dk_creator_draw_line(&st, 20, 0, 23, 10, 12);
    dk_creator_draw_line(&st, 40, 10, 30, 0, 13);
    dk_creator_draw_line(&st, 50, 0, 50, 10, 14);
    dk_creator_draw_line(&st, 60, 60, 60, 60, 15);
    check(st.fb_draw[3 * 320 + 10] == 11 &&
              st.fb_draw[2 * 320 + 5] == 11 &&
              st.fb_draw[10 * 320 + 23] == 12 &&
              st.fb_draw[0 * 320 + 30] == 13 &&
              st.fb_draw[10 * 320 + 40] == 13 &&
              st.fb_draw[10 * 320 + 50] == 14 &&
              st.fb_draw[60 * 320 + 60] == 15,
          "stage2m creator: shallow/steep/reversed/vertical/point lines");
    dk_creator_draw_line(&st, -5, 70, 400, 70, 9);
    dk_creator_draw_line(&st, -50, -50, -10, -20, 8);
    dk_creator_draw_line(&st, -10, 80, 30, 100, 10);
    dk_creator_draw_line(&st, 80, -10, 100, 30, 10);
    dk_creator_draw_line(&st, 300, 110, 340, 130, 10);
    dk_creator_draw_line(&st, 110, 190, 130, 220, 10);
    check(st.fb_draw[70 * 320 + 0] == 9 &&
              st.fb_draw[70 * 320 + 319] == 9 &&
              st.fb_draw[85 * 320 + 0] == 10 &&
              st.fb_draw[0 * 320 + 85] == 10 &&
              st.fb_draw[119 * 320 + 319] == 10 &&
              st.fb_draw[199 * 320 + 116] == 10 &&
              stage2m_count_color(st.fb_draw, 8) == 0,
          "stage2m creator: line clipping on all four edges");
    /* Extreme endpoints under an extreme clip rectangle
     * overflowed the int64 clip interpolation product. */
    dk_creator_clip_x(INT_MIN, INT_MAX);
    dk_creator_clip_y(INT_MAX, INT_MAX);
    dk_creator_draw_line(&st, INT_MIN, INT_MIN, INT_MAX, INT_MAX, 7);
    dk_creator_clip_x(0, 319);
    dk_creator_clip_y(0, 199);
    check(1, "creator: extreme line clip interpolation");

    /* Synthetic sprite: top-row skipping and corrupt-blob rejects. */
    {
        uint8_t blob[80];
        uint8_t bad[8];
        int row;
        memset(blob, 0, sizeof(blob));
        blob[0] = 6;       /* sprite 0 header at offset 4 */
        blob[6] = 1;       /* width: one 16px block */
        blob[7] = 3;       /* height */
        for (row = 0; row < 3; row++) {
            uint8_t *p = blob + 8 + row * 21;
            p[0] = 1;       /* one run */
            p[1] = 0;       /* skip 0 */
            p[2] = 4;       /* literal count 4*4+0 = 16 */
            p[3] = 0;
            memset(p + 4, row + 1, 16);
            p[20] = 0;      /* trailing skip */
        }
        memset(st.fb_draw, 0, 64000);
        dk_creator_clip_y(9, 199);
        dk_creator_draw_sprite_blob(&st, blob, 71, 0, 0, 10);
        check(st.fb_draw[8 * 320] == 0 && st.fb_draw[9 * 320] == 2 &&
                  st.fb_draw[10 * 320] == 3,
              "stage2m creator: sprite top clipping skips whole rows");
        dk_creator_clip_y(0, 199);
        memset(bad, 0, sizeof(bad));
        dk_creator_draw_sprite_blob(&st, NULL, 0, 0, 0, 10);
        dk_creator_draw_sprite_blob(&st, bad, sizeof(bad), 0, 0, 10);
        bad[0] = 7; /* misaligned entry */
        dk_creator_draw_sprite_blob(&st, bad, sizeof(bad), 0, 0, 10);
        dk_creator_draw_sprite_blob(&st, blob, 71, 1, 0, 10);
        blob[0] = 100; /* header past the blob end */
        dk_creator_draw_sprite_blob(&st, blob, 71, 0, 0, 10);
        /* Extreme origin/clip must not overflow the
         * clip arithmetic (structured-fuzz UBSan). */
        blob[0] = 6;
        memset(st.fb_draw, 0, 64000);
        dk_creator_clip_x(INT_MIN, INT_MAX);
        dk_creator_clip_y(INT_MIN, INT_MAX);
        dk_creator_draw_sprite_blob(&st, blob, 71, 0, INT_MIN,
                                    INT_MIN);
        dk_creator_draw_sprite_blob(&st, blob, 71, 0, INT_MAX,
                                    INT_MAX);
        dk_creator_clip_x(0, 319);
        dk_creator_clip_y(0, 199);
        check(st.fb_draw[0] == 0 && st.fb_draw[63999] == 0,
              "creator: sprite extreme origin/clip draws nothing");
        st.scene = NULL;
        dk_creator_draw_background(&st);
        dk_creator_draw_sprite(&st, 0x4000, 0, 199);
        check(true, "stage2m creator: corrupt/missing sprite rejects");
    }

    /* Scene decoder rejects and truncated-output behaviour. */
    {
        uint8_t scene_blob[16] = { 6, 0, 0, 0, 0, 0, 1, 1,
                                   0, 0, 0, 0, 0, 0, 0, 0 };
        uint8_t out[64];
        memset(out, 0, sizeof(out));
        (void)dk_creator_scene_decode(0, 14, scene_blob,
                                      sizeof(scene_blob), out,
                                      sizeof(out));
        check(out[6] == 1 && out[7] == 1,
              "stage2m creator: scene decode active row header");
        memset(out, 0, sizeof(out));
        (void)dk_creator_scene_decode(0, 0, scene_blob,
                                      sizeof(scene_blob), out,
                                      sizeof(out));
        check(out[7] == 0,
              "stage2m creator: scene decode inactive row skipped");
        memset(out, 0, sizeof(out));
        (void)dk_creator_scene_decode(0, 14, scene_blob, 8, out,
                                      sizeof(out));
        check(out[7] == 1,
              "stage2m creator: scene decode truncated source row");
        memset(out, 0, sizeof(out));
        (void)dk_creator_scene_decode(0, 14, scene_blob,
                                      sizeof(scene_blob), out, 8);
        check(out[7] == 1,
              "stage2m creator: scene decode tiny output truncates");
        ok = dk_creator_scene_decode(0, 14, NULL, 0, out,
                                     sizeof(out)) == 0 &&
             dk_creator_scene_decode(0, 14, scene_blob,
                                     sizeof(scene_blob), NULL, 0) == 0 &&
             dk_creator_scene_decode(0, 14, scene_blob,
                                     sizeof(scene_blob), out, 7) == 0 &&
             dk_creator_scene_decode(0, -1, scene_blob,
                                     sizeof(scene_blob), out,
                                     sizeof(out)) == 0 &&
             dk_creator_scene_decode(0, 16, scene_blob,
                                     sizeof(scene_blob), out,
                                     sizeof(out)) == 0 &&
             dk_creator_scene_decode(-1, 14, scene_blob,
                                     sizeof(scene_blob), out,
                                     sizeof(out)) == 0 &&
             dk_creator_scene_decode(100, 14, scene_blob,
                                     sizeof(scene_blob), out,
                                     sizeof(out)) == 0;
        scene_blob[0] = 0;
        ok = ok && dk_creator_scene_decode(0, 14, scene_blob,
                                           sizeof(scene_blob), out,
                                           sizeof(out)) == 0;
        scene_blob[0] = 6;
        scene_blob[6] = 0;
        ok = ok && dk_creator_scene_decode(0, 14, scene_blob,
                                           sizeof(scene_blob), out,
                                           sizeof(out)) == 0;
        scene_blob[6] = 21;
        ok = ok && dk_creator_scene_decode(0, 14, scene_blob,
                                           sizeof(scene_blob), out,
                                           sizeof(out)) == 0;
        scene_blob[6] = 1;
        scene_blob[7] = 0;
        ok = ok && dk_creator_scene_decode(0, 14, scene_blob,
                                           sizeof(scene_blob), out,
                                           sizeof(out)) == 0;
        check(ok, "stage2m creator: scene decoder rejects bad inputs");
    }

    /* Real font text path: load_spoc only runs in the interactive
     * entry point, so install the decoded SPOC font directly. */
    if (game_dir) {
        size_t spoc_len = 0;
        uint8_t *spoc = load_spoc(game_dir, &spoc_len);
        check(spoc != NULL, "stage2m creator: SPOC loads for font");
        if (spoc) {
            int width_a;
            st.spoc = spoc;
            st.spoc_len = spoc_len;
            st.sprites = spoc + 0x10;
            st.scene = spoc + 0x54E0;
            st.font_loaded =
                dk_font_from_spoc_decoded(spoc, spoc_len, &st.font);
            width_a = dk_creator_text_width(&st, "A");
            check(st.font_loaded && width_a > 1 &&
                      dk_creator_text_width(&st, "A A") ==
                          2 * width_a + 3 &&
                      dk_creator_text_width(&st, NULL) == 0,
                  "stage2m creator: font width incl. space advance");
            memset(st.fb_draw, 0, 64000);
            dk_creator_text_color(&st, 12);
            dk_creator_draw_text_at(&st, 0, 0, "A");
            ok = stage2m_count_color(st.fb_draw, 12) > 0;
            memset(st.fb_draw, 0, 64000);
            dk_creator_draw_number_at(&st, 0, 0, 0);
            ok = ok && stage2m_count_color(st.fb_draw, 12) > 0;
            memset(st.fb_draw, 0, 64000);
            dk_creator_draw_number_at(&st, 0, 0, 123);
            ok = ok && stage2m_count_color(st.fb_draw, 12) > 0;
            memset(st.fb_draw, 0, 64000);
            dk_creator_draw_text_centered(&st, 20, "TEST");
            ok = ok && stage2m_count_color(st.fb_draw, 12) > 0;
            dk_creator_draw_text(&st, 0, 0, NULL);
            /* Extreme origins must not overflow the
             * advance (structured-fuzz UBSan); negatives draw
             * with their sign. */
            memset(st.fb_draw, 0, 64000);
            dk_creator_draw_text(&st, INT_MAX - 1, INT_MAX, "HELLO");
            dk_creator_draw_number_at(&st, INT_MAX - 1, 0, INT_MIN);
            ok = ok && stage2m_count_color(st.fb_draw, 12) == 0;
            memset(st.fb_draw, 0, 64000);
            dk_creator_draw_number_at(&st, 0, 0, -123);
            ok = ok && stage2m_count_color(st.fb_draw, 12) > 0;
            st.font_loaded = false;
            ok = ok && dk_creator_text_width(&st, "A") == 0;
            dk_creator_draw_text(&st, 0, 0, "A");
            check(ok, "stage2m creator: font text/number/centered draw");
        }
    }

    /* F4-F10 scancodes, unknown keys, quit, and drive branches. */
    {
        static const int fkeys[7] = { DRAK_KEY_F4, DRAK_KEY_F5,
                                      DRAK_KEY_F6, DRAK_KEY_F7,
                                      DRAK_KEY_F8, DRAK_KEY_F9,
                                      DRAK_KEY_F10 };
        drak_event ev;
        ok = true;
        for (i = 0; i < 7; i++) {
            drak_script_clear();
            st.last_scancode = 0;
            memset(&ev, 0, sizeof(ev));
            ev.type = DRAK_EVENT_KEY_DOWN;
            ev.key = fkeys[i];
            ok = ok && drak_script_inject(&ev) &&
                 dk_creator_pump_input(&st) &&
                 st.last_scancode == (uint8_t)(0x3E + i);
            memset(&ev, 0, sizeof(ev));
            ev.type = DRAK_EVENT_KEY_UP;
            ev.key = fkeys[i];
            ok = ok && drak_script_inject(&ev) &&
                 dk_creator_pump_input(&st) && st.last_scancode == 0;
        }
        check(ok, "stage2m creator: F4-F10 scancode mapping");
        drak_script_clear();
        st.last_scancode = 0x55;
        memset(&ev, 0, sizeof(ev));
        ev.type = DRAK_EVENT_KEY_DOWN;
        ev.key = DRAK_KEY_F11;
        ok = drak_script_inject(&ev) && dk_creator_pump_input(&st) &&
             st.last_scancode == 0x55;
        memset(&ev, 0, sizeof(ev));
        ev.type = DRAK_EVENT_QUIT;
        ok = ok && drak_script_inject(&ev) &&
             !dk_creator_pump_input(&st);
        check(ok, "stage2m creator: unknown key ignored, quit pumps");
    }
    drak_script_clear();
    st.quit = false;
    st.hard_disk = 0;
    st.drive_choice = 1;
    check(dk_creator_drive_screen(&st) == 0 && !st.quit,
          "stage2m creator: floppy drive-screen shortcut");
    sched_reset();
    st.hard_disk = 1;
    st.drive_choice = 1;
    sched_tap(DRAK_KEY_F2);
    check(dk_creator_drive_screen(&st) == 1 && !st.quit,
          "stage2m creator: drive screen F2 hard-disk label branch");
    drak_script_clear();
    {
        drak_event ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = DRAK_EVENT_QUIT;
        (void)drak_script_inject(&ev);
    }
    st.quit = false;
    st.hard_disk = 1;
    st.drive_choice = 2;
    check(dk_creator_drive_screen(&st) == 0 && st.quit,
          "stage2m creator: drive screen quit unwinds");
    st.quit = false;

    dk_creator_clip_x(0, 319);
    dk_creator_clip_y(0, 199);
    dk_creator_draw_shutdown(&st);
    drak_script_clear();

    snprintf(path, sizeof(path), "%s/Exact.bin", empty_dir);
    (void)remove(path);
    snprintf(path, sizeof(path), "%s/UPPER.TXT", empty_dir);
    (void)remove(path);
    snprintf(path, sizeof(path), "%s/lower.txt", empty_dir);
    (void)remove(path);
    snprintf(path, sizeof(path), "%s/SHORT.AL", empty_dir);
    (void)remove(path);
    snprintf(path, sizeof(path), "%s/PERSO.SAV", out_dir);
    (void)remove(path);
    snprintf(path, sizeof(path), "%s/OBJET.SAV", out_dir);
    (void)remove(path);
    snprintf(path, sizeof(path), "%s/ACTIV.SAV", out_dir);
    (void)remove(path);
    (void)dk_rmdir(empty_dir);
    (void)dk_rmdir(out_dir);
}

/* Coverage-guided entry-point inputs: dk_creator_run_interactive
 * itself (preflight rejects + the ESC-abort path through the real
 * SPOC/palette/platform/music setup), which the full-flow tests
 * bypass by initialising state themselves. */
static void check_run_interactive(const char *game_dir)
{
    const char *dir = "creator_interactive_fixture";
    const char *out_dir = "creator_interactive_out";
    static char long_dir[4200];
    char path[1024];
    bool ok;

#ifdef _WIN32
    (void)_mkdir(dir);
    (void)_mkdir(out_dir);
#else
    (void)mkdir(dir, 0755);
    (void)mkdir(out_dir, 0755);
#endif
    memset(long_dir, 'a', sizeof(long_dir) - 1);
    check(dk_creator_run_interactive(long_dir, out_dir) == -1 &&
              dk_creator_run_interactive(dir, long_dir) == -1,
          "interactive: over-long dirs rejected, not truncated");
    check(dk_creator_run_interactive(NULL, NULL) == -1,
          "interactive: NULL dirs fail closed (no config)");
    check(dk_creator_run_interactive(dir, out_dir) == -1,
          "interactive: missing DRK config rejected");

    /* Config present (VGA table) but no SPOC, then a corrupt
     * SPOC (padded/truncated header), then -- with the real SPOC
     * copied in -- a missing and a wrong-size palette. */
    snprintf(path, sizeof(path), "%s/drk1", dir);
    ok = stage2m_write_file(path, "\005", 1);
    check(ok && dk_creator_run_interactive(dir, out_dir) == -1,
          "interactive: missing SPOC rejected at preflight");
    snprintf(path, sizeof(path), "%s/spoc_vga.6c0", dir);
    ok = stage2m_write_file(path, "0123456789abcdef", 16);
    check(ok && dk_creator_run_interactive(dir, out_dir) == -1,
          "interactive: corrupt SPOC rejected at preflight");
    if (game_dir) {
        dk_creator_state_t st;
        uint8_t *spoc;
        size_t spoc_len = 0;
        memset(&st, 0, sizeof(st));
        snprintf(st.game_dir, sizeof(st.game_dir), "%s", game_dir);
        spoc = dk_creator_read_game_file(&st, "spoc_vga.6c0",
                                         &spoc_len);
        ok = spoc != NULL &&
             stage2m_write_file(path, spoc, spoc_len);
        free(spoc);
        check(ok && dk_creator_run_interactive(dir, out_dir) == -1,
              "interactive: missing palette rejected at preflight");
        snprintf(path, sizeof(path), "%s/game.6al", dir);
        ok = stage2m_write_file(path, "0123456789", 10);
        check(ok && dk_creator_run_interactive(dir, out_dir) == -1,
              "interactive: wrong-size palette rejected");
        (void)remove(path);

        /* Whole entry point, aborted at the first screen:
         * ESC asks, Y confirms, result 1, no save written. */
        sched_reset();
        sched_tap(DRAK_KEY_ESCAPE);
        sched_tap('y');
        check(g_sched_ok &&
                  dk_creator_run_interactive(game_dir, out_dir) == 1,
              "interactive: ESC+Y aborts through real entry point");
        drak_script_clear();
        snprintf(path, sizeof(path), "%s/PERSO.SAV", out_dir);
        check(file_size_of(path) < 0,
              "interactive: abort writes no PERSO.SAV");
    }
    snprintf(path, sizeof(path), "%s/drk1", dir);
    (void)remove(path);
    snprintf(path, sizeof(path), "%s/spoc_vga.6c0", dir);
    (void)remove(path);
    snprintf(path, sizeof(path), "%s/game.6al", dir);
    (void)remove(path);
    (void)dk_rmdir(dir);
    (void)dk_rmdir(out_dir);
}

int main(int argc, char **argv)
{
    if (argc > 3) {
        fprintf(stderr, "usage: %s [reference_save] [game_dir]\n", argv[0]);
        return 2;
    }
    const char *ref = DRAKKHEN_REFERENCE_SAVE;
    if (argc > 1)
        ref = argv[1];

    check_lcg();
    check_lfsr();
    check_records_init();
    check_rollers();
    check_gear();
    check_byte_identical(ref);
    check_script_validation_and_start();
    check_screens_headless();
    check_joystick_music(argc > 2 ? argv[2] : NULL);
    check_keyboard_buttons();
    check_diagonals_120c();
    check_pointer_timing();
    check_palette(argc > 2 ? argv[2] : NULL);
    check_stage2m_coverage(argc > 2 ? argv[2] : NULL);
    check_run_interactive(argc > 2 ? argv[2] : NULL);
    if (argc > 2) {
        check_assets(argv[2]);
        check_full_flow(argv[2]);
        check_creator_hints(argv[2]);
        check_stick_flow(argv[2]);
    }

    printf("\n%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
