/*
 * test_qol_saves.c -- QoL items 6+7: pause/slow-motion/auto-pause
 * (qol_pause) and save slots (qol_saves).
 *
 * Self-contained: synthetic trio data in a fresh temp directory
 * under the working directory (or argv[1] as parent).  Never
 * touches the game directory.  Exit 0 = all checks passed.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifndef _WIN32
#include <ctype.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "drakkhen/qol_pause.h"
#include "drakkhen/qol_saves.h"
#include "drakkhen/save.h"

static int passed, failed;
static void check(int ok, const char *what)
{
    printf("  [%s] %s\n", ok ? "PASS" : "FAIL", what);
    if (ok) passed++; else failed++;
}

/* ---------------------------------------------------------------- */
/* Pause                                                             */
/* ---------------------------------------------------------------- */

static int run_pattern(dk_qol_pause_t *p, int frames, char *out)
{
    int i, ran = 0;
    for (i = 0; i < frames; i++) {
        int r = dk_qol_pause_should_run(p) ? 1 : 0;
        out[i] = r ? '1' : '0';
        ran += r;
    }
    out[frames] = '\0';
    return ran;
}

static void test_pause(void)
{
    dk_qol_pause_t p;
    char pat[32];
    uint8_t cur[4], max[4];

    printf("pause:\n");
    dk_qol_pause_init(&p);
    check(!dk_qol_pause_is_paused(&p) &&
          dk_qol_pause_speed_percent(&p) == 100,
          "default realtime, unpaused");
    check(run_pattern(&p, 8, pat) == 8 && strcmp(pat, "11111111") == 0,
          "realtime runs 8/8");

    dk_qol_pause_init(&p);
    check(dk_qol_pause_set_speed(&p, 50), "set 50% accepted");
    check(run_pattern(&p, 8, pat) == 4 && strcmp(pat, "10101010") == 0,
          "50% runs 10101010");
    check(dk_qol_pause_set_speed(&p, 25), "set 25% accepted");
    check(run_pattern(&p, 8, pat) == 2 && strcmp(pat, "10001000") == 0,
          "25% runs 10001000 (phase reset: first frame runs)");
    check(!dk_qol_pause_set_speed(&p, 33) &&
          dk_qol_pause_speed_percent(&p) == 25,
          "invalid speed 33 rejected, unchanged");
    check(dk_qol_pause_cycle_speed(&p) == 100 &&
          dk_qol_pause_cycle_speed(&p) == 50 &&
          dk_qol_pause_cycle_speed(&p) == 25 &&
          dk_qol_pause_cycle_speed(&p) == 100,
          "cycle 25->100->50->25->100");

    /* Pure tick decision agrees with the stateful gate. */
    check(dk_qol_pause_decide_for_tick(false, 50, 0) &&
          !dk_qol_pause_decide_for_tick(false, 50, 1) &&
          dk_qol_pause_decide_for_tick(false, 25, 4) &&
          !dk_qol_pause_decide_for_tick(false, 25, 5) &&
          !dk_qol_pause_decide_for_tick(true, 100, 0),
          "decide_for_tick pure function");

    dk_qol_pause_init(&p);
    dk_qol_pause_toggle(&p);
    check(dk_qol_pause_is_paused(&p) &&
          run_pattern(&p, 4, pat) == 0,
          "toggle pauses, 0/4 run");
    dk_qol_pause_toggle(&p);
    check(!dk_qol_pause_is_paused(&p) &&
          run_pattern(&p, 4, pat) == 4,
          "toggle resumes, 4/4 run");
    check(p.frames_run == 4 && p.frames_skipped == 4 && p.tick == 8,
          "run/skip/tick counters");

    /* Auto-pause edges. */
    dk_qol_pause_init(&p);
    memcpy(cur, (uint8_t[]){10, 50, 50, 50}, 4); /* slot0 already low */
    memcpy(max, (uint8_t[]){100, 100, 100, 100}, 4);
    check(dk_qol_pause_observe_party(&p, cur, max, 4) ==
              DK_QOL_AUTOPAUSE_NONE &&
          !dk_qol_pause_is_paused(&p),
          "first observation low = baseline, no auto-pause");
    cur[0] = 80; /* heal above threshold */
    check(dk_qol_pause_observe_party(&p, cur, max, 4) ==
              DK_QOL_AUTOPAUSE_NONE,
          "healing does not trigger");
    cur[0] = 25; /* exactly 25% */
    check(dk_qol_pause_observe_party(&p, cur, max, 4) ==
              DK_QOL_AUTOPAUSE_LOW_HP &&
          dk_qol_pause_is_paused(&p) && p.autopause_member == 0,
          "crossing to exactly 25% auto-pauses");
    dk_qol_pause_resume(&p);
    cur[0] = 20; /* still low: no re-trigger */
    check(dk_qol_pause_observe_party(&p, cur, max, 4) ==
              DK_QOL_AUTOPAUSE_NONE &&
          !dk_qol_pause_is_paused(&p),
          "resume while still low does not re-trigger");
    cur[1] = 0; /* death */
    check(dk_qol_pause_observe_party(&p, cur, max, 4) ==
              DK_QOL_AUTOPAUSE_DEATH &&
          dk_qol_pause_is_paused(&p) && p.autopause_member == 1,
          "alive->dead auto-pauses (death event)");
    dk_qol_pause_resume(&p);
    check(dk_qol_pause_observe_party(&p, cur, max, 4) ==
              DK_QOL_AUTOPAUSE_NONE,
          "staying dead does not re-trigger");

    /* Disabled auto-pause: edges tracked, never pauses. */
    dk_qol_pause_init(&p);
    dk_qol_pause_set_autopause_enabled(&p, false);
    memcpy(cur, (uint8_t[]){100, 100, 100, 100}, 4);
    (void)dk_qol_pause_observe_party(&p, cur, max, 4);
    cur[2] = 0;
    check(dk_qol_pause_observe_party(&p, cur, max, 4) ==
              DK_QOL_AUTOPAUSE_NONE &&
          !dk_qol_pause_is_paused(&p),
          "auto-pause disabled: death does not pause");

    /* Baseline reset (load), disable clears auto,
     * manual pause not eaten by auto edge. */
    dk_qol_pause_init(&p);
    memcpy(cur, (uint8_t[]){100, 100, 100, 100}, 4);
    memcpy(max, (uint8_t[]){100, 100, 100, 100}, 4);
    (void)dk_qol_pause_observe_party(&p, cur, max, 4);
    dk_qol_pause_reset_baseline(&p);
    cur[0] = 0;
    check(dk_qol_pause_observe_party(&p, cur, max, 4) ==
              DK_QOL_AUTOPAUSE_NONE && !dk_qol_pause_is_paused(&p),
          "stage44 baseline reset: loaded dead no auto-pause");
    cur[0] = 100;
    (void)dk_qol_pause_observe_party(&p, cur, max, 4);
    dk_qol_pause_set_paused(&p, true);
    cur[0] = 0;
    check(dk_qol_pause_observe_party(&p, cur, max, 4) ==
              DK_QOL_AUTOPAUSE_NONE && p.paused && !p.auto_paused,
          "stage44 manual pause not eaten by auto edge");
    dk_qol_pause_resume(&p);
    cur[0] = 100;
    (void)dk_qol_pause_observe_party(&p, cur, max, 4);
    cur[0] = 0;
    (void)dk_qol_pause_observe_party(&p, cur, max, 4);
    dk_qol_pause_set_autopause_enabled(&p, false);
    check(!dk_qol_pause_is_paused(&p),
          "stage44 disabling auto-pause clears auto pause");

    /* Empty slots (hp_max 0) ignored; NULL safety. */
    dk_qol_pause_init(&p);
    memcpy(cur, (uint8_t[]){0, 100, 100, 100}, 4);
    memcpy(max, (uint8_t[]){0, 100, 100, 100}, 4);
    (void)dk_qol_pause_observe_party(&p, cur, max, 4);
    check(dk_qol_pause_observe_party(&p, cur, max, 4) ==
              DK_QOL_AUTOPAUSE_NONE,
          "empty slot (hp_max 0) never triggers");
    check(dk_qol_pause_should_run(NULL) &&
          dk_qol_pause_observe_party(NULL, cur, max, 4) ==
              DK_QOL_AUTOPAUSE_NONE,
          "NULL state is safe (realtime)");

    /* Global paused snapshot for the audio callback:
     * follows manual, focus and auto pause of the global
     * instance only, and clears on resume. */
    dk_qol_pause_init(dk_qol_pause_global());
    check(!dk_qol_pause_global_is_paused(),
          "global snapshot: unpaused at init");
    dk_qol_pause_set_paused(dk_qol_pause_global(), true);
    check(dk_qol_pause_global_is_paused(),
          "global snapshot: manual pause publishes");
    dk_qol_pause_resume(dk_qol_pause_global());
    dk_qol_pause_focus_lost(dk_qol_pause_global());
    check(dk_qol_pause_global_is_paused(),
          "global snapshot: focus pause publishes");
    dk_qol_pause_focus_gained(dk_qol_pause_global());
    check(!dk_qol_pause_global_is_paused(),
          "global snapshot: resume clears");
    dk_qol_pause_init(&p);
    dk_qol_pause_set_paused(&p, true);
    check(!dk_qol_pause_global_is_paused(),
          "global snapshot: local instance does not publish");
}

/* ---------------------------------------------------------------- */
/* Saves                                                             */
/* ---------------------------------------------------------------- */

static dk_qol_save_data_t g_data, g_back;

static void make_data(uint8_t seed, const char *name, uint32_t xp,
                      int zone)
{
    uint8_t decoded[DK_PERSO_SIZE];
    dk_perso_save_t save;
    size_t i;
    memset(&save, 0, sizeof(save));
    save.zone_flags = 0x13; /* zone_sub 3 */
    memcpy(save.party[0].name, name,
           strlen(name) < 6 ? strlen(name) + 1 : 6);
    save.party[0].experience = xp;
    save.party[0].level = 7;
    save.party[0].hp_cur = 40;
    save.party[0].hp_max = 80;
    save.party[1].experience = 100;
    save.party[1].level = 3;
    save.globals.zone = (uint8_t)zone;
    memcpy(decoded, &save, sizeof(save));
    dk_save_encode(decoded);
    memcpy(g_data.perso, decoded, DK_PERSO_SIZE);
    for (i = 0; i < DK_OBJET_SIZE; i++)
        g_data.objet[i] = (uint8_t)(seed + i);
    for (i = 0; i < DK_ACTIV_SIZE; i++)
        g_data.activ[i] = (uint8_t)(seed * 3 + i);
}

static int file_exists(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (f) fclose(f);
    return f != NULL;
}

#ifndef _WIN32
/* Count directory entries equal to name ignoring case.  On a
 * case-insensitive filesystem (macOS default) "slot2" and
 * "Slot2" are one entry, so existence of the other spelling
 * proves nothing; only the entry count distinguishes a
 * second directory from the same one. */
static int count_entries_icase(const char *dir, const char *name)
{
    DIR *d = opendir(dir);
    struct dirent *e;
    int n = 0;
    if (!d)
        return -1;
    while ((e = readdir(d)) != NULL) {
        const char *a = e->d_name, *b = name;
        while (*a && *b &&
               tolower((unsigned char)*a) ==
                   tolower((unsigned char)*b)) {
            a++;
            b++;
        }
        if (!*a && !*b)
            n++;
    }
    closedir(d);
    return n;
}
#endif

static void test_saves(const char *parent)
{
    char base[512], base2[600], path[1024], dir[1024];
    dk_qol_slot_meta_t meta, metas[DK_QOL_TOTAL_SLOTS];
    dk_qol_slot_t used;
    time_t t0 = (time_t)1700000000;
    int i;

    printf("saves:\n");
    (void)snprintf(base, sizeof(base), "%s/qol_test_%lld", parent,
                   (long long)time(NULL));
    (void)snprintf(base2, sizeof(base2), "%s_legacy", base);

    check(dk_qol_slot_valid(dk_qol_slot_manual(1)) &&
          dk_qol_slot_valid(dk_qol_slot_manual(8)) &&
          !dk_qol_slot_valid(dk_qol_slot_manual(9)) &&
          !dk_qol_slot_valid(dk_qol_slot_manual(0)) &&
          dk_qol_slot_valid(dk_qol_slot_quick()) &&
          dk_qol_slot_valid(dk_qol_slot_auto(3)) &&
          !dk_qol_slot_valid(dk_qol_slot_auto(4)) &&
          dk_qol_slot_valid(dk_qol_slot_backup()),
          "slot validation 8 manual + quick + 3 auto + backup");
    check(dk_qol_slot_from_list_index(0).index == 1 &&
          dk_qol_slot_from_list_index(8).kind == DK_QOL_SLOT_QUICK &&
          dk_qol_slot_from_list_index(11).kind == DK_QOL_SLOT_AUTO &&
          dk_qol_slot_from_list_index(11).index == 3 &&
          !dk_qol_slot_valid(dk_qol_slot_from_list_index(12)),
          "list order manual1..8, quick, auto1..3");

    check(dk_qol_saves_slot_dir(base, dk_qol_slot_manual(1),
                                dir, sizeof(dir)) == DK_QOL_SAVE_OK &&
          strcmp(dir, base) == 0,
          "slot1 dir is base itself (legacy trio)");
    check(dk_qol_saves_slot_dir(base, dk_qol_slot_manual(2),
                                dir, sizeof(dir)) == DK_QOL_SAVE_OK &&
          strstr(dir, "slot2") != NULL,
          "slot2 in slot2/ subdir");
    check(dk_qol_saves_slot_dir(base, dk_qol_slot_backup(),
                                dir, sizeof(dir)) == DK_QOL_SAVE_OK &&
          strstr(dir, "pre-load-backup") != NULL,
          "pre-load backup in pre-load-backup/ subdir");

    /* Empty base: list all absent, read not found. */
    check(dk_qol_saves_list(base, metas) == DK_QOL_TOTAL_SLOTS &&
          !metas[0].exists && !metas[11].exists,
          "empty base lists 12 absent slots");
    check(dk_qol_saves_read(base, dk_qol_slot_manual(3), &g_back,
                            NULL) == DK_QOL_SAVE_ERR_NOT_FOUND,
          "read absent slot -> NOT_FOUND");

    /* Write slot 2, read back byte-identical + metadata. */
    make_data(1, "MALIKA", 12345, 2);
    check(dk_qol_saves_write(base, dk_qol_slot_manual(2), &g_data,
                             "before palace", t0) == DK_QOL_SAVE_OK,
          "write slot2");
    memset(&g_back, 0, sizeof(g_back));
    check(dk_qol_saves_read(base, dk_qol_slot_manual(2), &g_back,
                            &meta) == DK_QOL_SAVE_OK &&
          memcmp(&g_data, &g_back, sizeof(g_data)) == 0,
          "slot2 trio round-trips byte-identical");
    /* Pre-load backup holds a trio byte-identical and is
     * not one of the 12 listed slots. */
    check(dk_qol_saves_write(base, dk_qol_slot_backup(), &g_data,
                             "Before loading another slot", t0) ==
              DK_QOL_SAVE_OK &&
          dk_qol_saves_read(base, dk_qol_slot_backup(), &g_back,
                            NULL) == DK_QOL_SAVE_OK &&
          memcmp(&g_data, &g_back, sizeof(g_data)) == 0 &&
          dk_qol_saves_list(base, metas) == DK_QOL_TOTAL_SLOTS,
          "pre-load backup trio round-trips, list stays 12");
    check(meta.exists && meta.trio_complete && meta.checksum_ok &&
          meta.has_meta_file && meta.timestamp == t0 &&
          strcmp(meta.label, "before palace") == 0 &&
          meta.zone == 2 && meta.zone_sub == 3 &&
          meta.xp_total == 12445 && meta.level_max == 7 &&
          strcmp(meta.names[0], "MALIKA") == 0 &&
          meta.hp_cur[0] == 40 && meta.hp_max[0] == 80,
          "metadata: timestamp/label/zone/zone_sub/XP/level/name/HP");
    (void)snprintf(path, sizeof(path), "%s/slot2/PERSO.SAV.tmp", base);
    check(!file_exists(path), "no .tmp left after atomic write");

    /* Pre-existing "<name>.tmp" user files are
     * neither clobbered nor deleted by a save (the fixed
     * temp name used to overwrite them, and a phase-1
     * failure deleted all four). */
    {
        FILE *f;
        char text[16] = {0};
        (void)snprintf(path, sizeof(path),
                       "%s/slot2/PERSO.SAV.tmp", base);
        f = fopen(path, "wb");
        if (f) { fputs("USERFILE", f); fclose(f); }
        (void)snprintf(path, sizeof(path),
                       "%s/slot2/OBJET.SAV.tmp", base);
        f = fopen(path, "wb");
        if (f) { fputs("USERFILE2", f); fclose(f); }
        make_data(5, "MALIKA", 777, 2);
        check(dk_qol_saves_write(base, dk_qol_slot_manual(2),
                                 &g_data, "again", t0 + 5) ==
                  DK_QOL_SAVE_OK,
              "stage56 save succeeds beside planted .tmp files");
        (void)snprintf(path, sizeof(path),
                       "%s/slot2/PERSO.SAV.tmp", base);
        f = fopen(path, "rb");
        if (f) { size_t got = fread(text, 1, sizeof(text) - 1, f);
                 text[got] = '\0';
                 fclose(f); }
        check(strcmp(text, "USERFILE") == 0,
              "stage56 planted PERSO.SAV.tmp untouched");
        memset(text, 0, sizeof(text));
        (void)snprintf(path, sizeof(path),
                       "%s/slot2/OBJET.SAV.tmp", base);
        f = fopen(path, "rb");
        if (f) { size_t got = fread(text, 1, sizeof(text) - 1, f);
                 text[got] = '\0';
                 fclose(f); }
        check(strcmp(text, "USERFILE2") == 0,
              "stage56 planted OBJET.SAV.tmp untouched");
        (void)snprintf(path, sizeof(path),
                       "%s/slot2/PERSO.SAV.tmp.1", base);
        check(!file_exists(path),
              "stage56 no unique .tmp.1 left after write");
        check(dk_qol_saves_read(base, dk_qol_slot_manual(2),
                                &g_back, NULL) == DK_QOL_SAVE_OK &&
              memcmp(&g_data, &g_back, sizeof(g_data)) == 0,
              "stage56 trio still round-trips");
    }

    /* Slot 1 legacy: trio lands directly in base. */
    make_data(2, "NIKKY", 500, 0);
    check(dk_qol_saves_write(base, dk_qol_slot_manual(1), &g_data,
                             NULL, t0 + 10) == DK_QOL_SAVE_OK,
          "write slot1 (legacy)");
    (void)snprintf(path, sizeof(path), "%s/PERSO.SAV", base);
    check(file_exists(path), "slot1 PERSO.SAV in base dir");
    (void)snprintf(path, sizeof(path), "%s/OBJET.SAV", base);
    check(file_exists(path), "slot1 OBJET.SAV in base dir");

    /* Quicksave + overwrite updates contents. */
    make_data(3, "WILLOW", 900, 1);
    check(dk_qol_saves_write(base, dk_qol_slot_quick(), &g_data,
                             "quick", t0 + 20) == DK_QOL_SAVE_OK &&
          dk_qol_saves_meta(base, dk_qol_slot_quick(), &meta) ==
              DK_QOL_SAVE_OK &&
          meta.xp_total == 1000,
          "quicksave write + meta");
    make_data(4, "WILLOW", 1900, 1);
    check(dk_qol_saves_write(base, dk_qol_slot_quick(), &g_data,
                             "quick2", t0 + 30) == DK_QOL_SAVE_OK &&
          dk_qol_saves_read(base, dk_qol_slot_quick(), &g_back,
                            &meta) == DK_QOL_SAVE_OK &&
          memcmp(&g_data, &g_back, sizeof(g_data)) == 0 &&
          meta.timestamp == t0 + 30,
          "quicksave overwrite replaces trio + timestamp");

    /* Label newline sanitised (META.TXT stays parseable). */
    check(dk_qol_saves_write(base, dk_qol_slot_manual(8), &g_data,
                             "a\nb", t0 + 40) == DK_QOL_SAVE_OK &&
          dk_qol_saves_meta(base, dk_qol_slot_manual(8), &meta) ==
              DK_QOL_SAVE_OK &&
          strcmp(meta.label, "a b") == 0,
          "label newline sanitised");

    /* Autosave rotation: fill 1,2,3 then overwrite oldest (1). */
    for (i = 0; i < 3; i++) {
        make_data((uint8_t)(10 + i), "AUTO", (uint32_t)(i * 100), 2);
        check(dk_qol_saves_autosave(base, &g_data, "auto",
                                    t0 + 100 + i * 10, &used) ==
                  DK_QOL_SAVE_OK &&
              used.kind == DK_QOL_SLOT_AUTO && used.index == i + 1,
              "autosave fills empty slots in order");
    }
    make_data(20, "AUTO", 9999, 2);
    check(dk_qol_saves_autosave(base, &g_data, "auto-new",
                                t0 + 200, &used) == DK_QOL_SAVE_OK &&
          used.index == 1,
          "4th autosave overwrites oldest (auto1)");
    check(dk_qol_saves_meta(base, dk_qol_slot_auto(1), &meta) ==
              DK_QOL_SAVE_OK &&
          meta.timestamp == t0 + 200 && meta.xp_total == 10099,
          "rotated autosave holds newest data");
    check(dk_qol_saves_next_autosave(base, &used) == DK_QOL_SAVE_OK &&
          used.index == 2,
          "next autosave would overwrite auto2 (now oldest)");
    {
        bool ex[3] = {true, true, true};
        time_t ts[3] = {5, 5, 9};
        check(dk_qol_autosave_pick(ex, ts) == 1,
              "pick: timestamp tie keeps lowest index");
        ex[1] = false;
        check(dk_qol_autosave_pick(ex, ts) == 2,
              "pick: empty slot beats older timestamp");
    }

    /* Same-second autosaves rotate 1,2,3,1,2,3
     * (META sequence breaks the timestamp tie; before, the
     * 4th..6th all collapsed onto autosave 1). */
    {
        char base3[600];
        int expect[6] = {1, 2, 3, 1, 2, 3};
        int ok = 1;
        (void)snprintf(base3, sizeof(base3), "%s_same_second", base);
        for (i = 0; i < 6; i++) {
            make_data((uint8_t)(40 + i), "AUTO", (uint32_t)i, 2);
            if (dk_qol_saves_autosave(base3, &g_data, "auto",
                                      t0 + 1000, &used) !=
                    DK_QOL_SAVE_OK ||
                used.index != expect[i])
                ok = 0;
        }
        check(ok, "stage53 same-second autosaves rotate 1,2,3,1,2,3");
        check(dk_qol_saves_meta(base3, dk_qol_slot_auto(3), &meta) ==
                  DK_QOL_SAVE_OK &&
              meta.sequence == 6,
              "stage53 autosave META sequence recorded");
        {
            bool ex[3] = {true, true, true};
            time_t ts[3] = {5, 5, 5};
            uint64_t seq[3] = {9, 3, 7};
            check(dk_qol_autosave_pick_ex(ex, ts, seq) == 2,
                  "stage53 pick_ex sequence breaks tie");
        }
    }

    /* Legacy stock save: trio written directly, no META.TXT. */
    make_data(7, "ROMUALD", 777, 3);
    {
        /* Use slot1 write into base2, then delete META.TXT to
         * simulate a stock save that predates QoL slots. */
        check(dk_qol_saves_write(base2, dk_qol_slot_manual(1),
                                 &g_data, NULL, t0) == DK_QOL_SAVE_OK,
              "legacy fixture write");
        (void)snprintf(path, sizeof(path), "%s/META.TXT", base2);
        (void)remove(path);
    }
    check(dk_qol_saves_meta(base2, dk_qol_slot_manual(1), &meta) ==
              DK_QOL_SAVE_OK &&
          meta.exists && meta.trio_complete && !meta.has_meta_file &&
          meta.timestamp > 0 && meta.zone == 3 &&
          meta.xp_total == 877 &&
          strcmp(meta.names[0], "ROMUAL") == 0, /* 6-char field */
          "legacy slot1: meta parsed from PERSO, mtime timestamp");
    check(dk_qol_saves_read(base2, dk_qol_slot_manual(1), &g_back,
                            NULL) == DK_QOL_SAVE_OK &&
          memcmp(&g_data, &g_back, sizeof(g_data)) == 0,
          "legacy slot1 trio reads back");

    /* Corrupt checksum: read still OK, diagnostic flags it. */
    g_data.perso[10] ^= 0xFF;
    check(dk_qol_saves_write(base, dk_qol_slot_manual(4), &g_data,
                             NULL, t0) == DK_QOL_SAVE_OK &&
          dk_qol_saves_read(base, dk_qol_slot_manual(4), &g_back,
                            &meta) == DK_QOL_SAVE_OK &&
          !meta.checksum_ok,
          "bad PERSO checksum loads anyway, checksum_ok=false");

    /* Truncated member -> BAD_SIZE. */
    (void)snprintf(path, sizeof(path), "%s/slot4/OBJET.SAV", base);
    {
        FILE *f = fopen(path, "wb");
        if (f) { (void)fputc(1, f); fclose(f); }
    }
    check(dk_qol_saves_read(base, dk_qol_slot_manual(4), &g_back,
                            NULL) == DK_QOL_SAVE_ERR_BAD_SIZE,
          "truncated OBJET -> BAD_SIZE");
    check(dk_qol_saves_meta(base, dk_qol_slot_manual(4), &meta) ==
              DK_QOL_SAVE_OK &&
          meta.exists && !meta.trio_complete,
          "meta reports incomplete trio");

    /* Empty base list is -1, not 12 absent slots. */
    check(dk_qol_saves_list("", metas) == -1,
          "stage41 empty base list -1");
    check(dk_qol_saves_list(NULL, metas) == -1,
          "stage41 NULL base list -1");

    /* Corrupt autosave is replaceable.  Truncate
     * autosave2's PERSO; rotation must pick it, not abort or
     * overwrite a good slot. */
    (void)snprintf(path, sizeof(path), "%s/autosave2/PERSO.SAV", base);
    {
        FILE *f = fopen(path, "wb");
        if (f) { (void)fputc(1, f); fclose(f); }
    }
    check(dk_qol_saves_next_autosave(base, &used) == DK_QOL_SAVE_OK &&
              used.index == 2,
          "stage41 corrupt autosave picked for replacement");
    make_data(30, "AUTO", 4242, 2);
    check(dk_qol_saves_autosave(base, &g_data, "auto-fixed",
                                t0 + 300, &used) == DK_QOL_SAVE_OK &&
              used.index == 2 &&
              dk_qol_saves_meta(base, dk_qol_slot_auto(2), &meta) ==
                  DK_QOL_SAVE_OK &&
              meta.trio_complete && meta.xp_total == 4342,
          "stage41 corrupt autosave replaced with good trio");

    /* Over-long META line skipped whole; its tail
     * must not parse as timestamp/label. */
    (void)snprintf(path, sizeof(path), "%s/slot2/META.TXT", base);
    {
        FILE *f = fopen(path, "w");
        int j;
        if (f) {
            fputs("label=", f);
            for (j = 0; j < 300; j++) fputc('x', f);
            fputs("timestamp=9999999999\n", f);
            fputs("timestamp=1700000123\nlabel=real\n", f);
            fclose(f);
        }
    }
    check(dk_qol_saves_meta(base, dk_qol_slot_manual(2), &meta) ==
              DK_QOL_SAVE_OK &&
              meta.timestamp == (time_t)1700000123 &&
              strcmp(meta.label, "real") == 0,
          "stage41 over-long META line skipped whole");

    /* Overflowing META timestamp/sequence literals
     * are rejected, not saturated to LLONG_MAX/ULLONG_MAX. */
    {
        FILE *f = fopen(path, "w");
        if (f) {
            fputs("timestamp=99999999999999999999999\n", f);
            fputs("sequence=99999999999999999999999\n", f);
            fputs("label=overflow\n", f);
            fclose(f);
        }
    }
    check(dk_qol_saves_meta(base, dk_qol_slot_manual(2), &meta) ==
              DK_QOL_SAVE_OK &&
              strcmp(meta.label, "overflow") == 0 &&
              meta.sequence == 0 &&
              meta.timestamp != (time_t)9223372036854775807LL,
          "stage55 overflowing META numbers rejected");

    /* A corrupt UINT64_MAX sequence saturates on the
     * next write instead of wrapping to 0. */
    make_data(31, "SAT", 100, 1);
    check(dk_qol_saves_write(base, dk_qol_slot_manual(2), &g_data,
                             "sat", t0 + 400) == DK_QOL_SAVE_OK,
          "stage55 saturation slot written");
    {
        FILE *f = fopen(path, "w");
        if (f) {
            fputs("timestamp=1700000400\n", f);
            fputs("sequence=18446744073709551615\n", f);
            fputs("label=sat\n", f);
            fclose(f);
        }
    }
    check(dk_qol_saves_write(base, dk_qol_slot_manual(2), &g_data,
                             "sat2", t0 + 401) == DK_QOL_SAVE_OK &&
              dk_qol_saves_meta(base, dk_qol_slot_manual(2), &meta) ==
                  DK_QOL_SAVE_OK &&
              meta.sequence == 18446744073709551615ULL,
          "stage55 sequence saturates at UINT64_MAX, no wrap");

    /* Invalid arguments. */
    check(dk_qol_saves_write(base, dk_qol_slot_manual(9), &g_data,
                             NULL, 0) == DK_QOL_SAVE_ERR_INVALID &&
          dk_qol_saves_read(base, dk_qol_slot_manual(2), NULL,
                            NULL) == DK_QOL_SAVE_ERR_INVALID,
          "invalid slot / NULL data rejected");

    /* List reflects reality. */
    check(dk_qol_saves_list(base, metas) == DK_QOL_TOTAL_SLOTS &&
          metas[0].exists && metas[1].exists && !metas[2].exists &&
          metas[8].exists && metas[9].exists && metas[11].exists,
          "list: slot1,2,quick,autos present; slot3 absent");

    {
        char buf[64];
        check(dk_qol_saves_format_time(t0, buf, sizeof(buf)) &&
              strlen(buf) == 16 && !dk_qol_saves_format_time(0, buf,
              sizeof(buf)),
              "format_time YYYY-MM-DD HH:MM, 0 rejected");
    }
    /* A negative sequence in META.TXT is corrupt, not the
     * newest possible sequence. */
    {
        FILE *f;
        (void)snprintf(path, sizeof(path), "%s/slot2/META.TXT", base);
        f = fopen(path, "w");
        check(f != NULL, "rewrite META for sequence check");
        if (f) {
            fputs("timestamp=1700000000\nsequence=-1\n", f);
            fclose(f);
        }
        check(dk_qol_saves_meta(base, dk_qol_slot_manual(2),
                                &meta) == DK_QOL_SAVE_OK &&
                  meta.sequence == 0,
              "negative META sequence rejected");
        check(dk_qol_saves_write(base, dk_qol_slot_manual(2),
                                 &g_data, "neg", (time_t)-1) ==
                  DK_QOL_SAVE_ERR_INVALID,
              "negative write timestamp rejected");
    }
#ifndef _WIN32
    /* Lowercase stock trio is slot 1; a symlinked member is
     * written through; a read-only member blocks the write
     * before any member changes. */
    {
        char lower[640], cmd[2048];
        (void)snprintf(lower, sizeof(lower), "%s_lower", base);
        make_data(9, "LOWER", 500, 1);
        check(dk_qol_saves_write(lower, dk_qol_slot_manual(1),
                                 &g_data, "lower", t0) ==
                  DK_QOL_SAVE_OK,
              "write trio for lowercase check");
        (void)snprintf(cmd, sizeof(cmd),
                       "cd %s && mv PERSO.SAV perso.sav && "
                       "mv OBJET.SAV objet.sav && "
                       "mv ACTIV.SAV activ.sav && rm META.TXT",
                       lower);
        check(system(cmd) == 0, "rename trio to lowercase");
        check(dk_qol_saves_meta(lower, dk_qol_slot_manual(1),
                                &meta) == DK_QOL_SAVE_OK &&
                  meta.exists && meta.trio_complete,
              "lowercase stock trio is slot 1");
        check(dk_qol_saves_read(lower, dk_qol_slot_manual(1),
                                &g_back, NULL) == DK_QOL_SAVE_OK &&
                  memcmp(&g_data, &g_back, sizeof(g_data)) == 0,
              "lowercase stock trio reads back");
        (void)snprintf(cmd, sizeof(cmd), "chmod 444 %s/objet.sav",
                       lower);
        check(system(cmd) == 0, "make objet read-only");
        make_data(10, "LOWER", 600, 1);
        check(dk_qol_saves_write(lower, dk_qol_slot_manual(1),
                                 &g_data, "blocked", t0) ==
                  DK_QOL_SAVE_ERR_IO,
              "read-only member blocks slot write");
        (void)snprintf(cmd, sizeof(cmd), "chmod 644 %s/objet.sav",
                       lower);
        /* Assign, do not cast to void: glibc marks system()
         * warn_unused_result, and under fortification (the
         * Release -O3 build) a (void) cast does not suppress
         * it, so this line failed the Release build.  The
         * restore is best-effort; the read-back check below
         * is what proves the trio survived. */
        {
            int rc = system(cmd);
            (void)rc;
        }
        check(dk_qol_saves_read(lower, dk_qol_slot_manual(1),
                                &g_back, NULL) == DK_QOL_SAVE_OK &&
                  g_back.objet[0] == 9,
              "blocked write left previous trio untouched");
    }
#endif
#ifndef _WIN32
    /* Linked trio members fail before anything is written;
     * a FIFO member/meta is rejected, not opened. */
    {
        char alias[640], p[768], q[768];
        (void)snprintf(alias, sizeof(alias), "%s_alias", base);
        make_data(11, "ALIAS", 700, 1);
        check(dk_qol_saves_write(alias, dk_qol_slot_manual(1),
                                 &g_data, "alias", t0) ==
                  DK_QOL_SAVE_OK,
              "write trio for alias check");
        (void)snprintf(p, sizeof(p), "%s/ACTIV.SAV", alias);
        (void)remove(p);
        (void)snprintf(q, sizeof(q), "%s/OBJET.SAV", alias);
        check(link(q, p) == 0, "hard-link objet/activ");
        make_data(12, "ALIAS", 800, 1);
        check(dk_qol_saves_write(alias, dk_qol_slot_manual(1),
                                 &g_data, "alias2", t0) ==
                  DK_QOL_SAVE_ERR_IO,
              "linked trio members rejected");
        {
            FILE *f = fopen(q, "rb");
            check(f != NULL && fgetc(f) == 11,
                  "linked members untouched");
            if (f)
                fclose(f);
        }
        (void)snprintf(p, sizeof(p), "%s/META.TXT", alias);
        (void)remove(p);
        check(mkfifo(p, 0600) == 0, "make META fifo");
        check(dk_qol_saves_meta(alias, dk_qol_slot_manual(1),
                                &meta) == DK_QOL_SAVE_OK &&
                  meta.exists,
              "FIFO META rejected without blocking");
        (void)remove(p);
        (void)snprintf(p, sizeof(p), "%s/PERSO.SAV", alias);
        (void)remove(p);
        check(mkfifo(p, 0600) == 0, "make PERSO fifo");
        check(dk_qol_saves_read(alias, dk_qol_slot_manual(1),
                                &g_back, NULL) == DK_QOL_SAVE_ERR_IO,
              "FIFO save member rejected without blocking");
        (void)remove(p);
    }
#endif
#ifndef _WIN32
    /* A slot directory under a different case spelling is the
     * slot (Slot2/ copied back from Windows was reported
     * empty, and the next write made a second slot2/), and
     * planted ".tmp"/".tmp.N" names cannot exhaust the temp
     * ladder and block every later save. */
    {
        char cased[640], cmd[2048], path[768];
        int i2;
        (void)snprintf(cased, sizeof(cased), "%s_cased", base);
        make_data(13, "CASED", 900, 1);
        check(dk_qol_saves_write(cased, dk_qol_slot_manual(2),
                                 &g_data, "cased", t0) ==
                  DK_QOL_SAVE_OK,
              "write trio for slot-case check");
        (void)snprintf(cmd, sizeof(cmd), "mv %s/slot2 %s/Slot2",
                       cased, cased);
        check(system(cmd) == 0, "rename slot2 to Slot2");
        check(dk_qol_saves_meta(cased, dk_qol_slot_manual(2),
                                &meta) == DK_QOL_SAVE_OK &&
                  meta.exists && meta.trio_complete,
              "Slot2 directory is slot 2");
        check(dk_qol_saves_read(cased, dk_qol_slot_manual(2),
                                &g_back, NULL) == DK_QOL_SAVE_OK &&
                  memcmp(&g_data, &g_back, sizeof(g_data)) == 0,
              "Slot2 trio reads back");
        for (i2 = 0; i2 < 100; i2++) {
            FILE *f;
            if (i2 == 0)
                (void)snprintf(path, sizeof(path),
                               "%s/Slot2/OBJET.SAV.tmp", cased);
            else
                (void)snprintf(path, sizeof(path),
                               "%s/Slot2/OBJET.SAV.tmp.%d",
                               cased, i2);
            f = fopen(path, "w");
            if (f) {
                fputs("planted", f);
                fclose(f);
            }
        }
        make_data(14, "CASED", 1000, 1);
        check(dk_qol_saves_write(cased, dk_qol_slot_manual(2),
                                 &g_data, "cased2", t0) ==
                  DK_QOL_SAVE_OK,
              "planted .tmp ladder does not block slot write");
        (void)snprintf(path, sizeof(path),
                       "%s/Slot2/OBJET.SAV.tmp", cased);
        {
            FILE *f = fopen(path, "r");
            char buf[16] = {0};
            check(f != NULL &&
                      fread(buf, 1, sizeof(buf) - 1, f) > 0 &&
                      strcmp(buf, "planted") == 0,
                  "planted .tmp untouched");
            if (f)
                fclose(f);
        }
        check(count_entries_icase(cased, "slot2") == 1,
              "no second slot2 beside Slot2");
    }
#endif
    printf("  (test data left in %s and %s)\n", base, base2);
}

int main(int argc, char **argv)
{
    if (argc > 2) {
        fprintf(stderr, "usage: %s [dir]\n", argv[0]);
        return 2;
    }
    test_pause();
    test_saves(argc > 1 ? argv[1] : ".");
    printf("test_qol_saves: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
