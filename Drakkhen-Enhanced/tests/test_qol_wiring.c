/*  QoL wiring regression tests. */
#include <stdio.h>
#include <string.h>
#include <limits.h>

#include "drakkhen/platform.h"
#include "drakkhen/qol_log.h"
#include "drakkhen/qol_settings.h"
#include "drakkhen/qol_wiring.h"

static int checks, failures;
static void check(int ok, const char *msg)
{
    checks++;
    if (!ok) {
        failures++;
        printf("FAIL: %s\n", msg);
    }
}

int main(int argc, char **argv)
{
    if (argc > 1) {
        fprintf(stderr, "usage: %s\n", argv[0]);
        return 2;
    }
    qol_save_panel_t panel;
    dk_qol_slot_meta_t meta;
    char buf[128];
    int i;

    /* Save panel: navigation wraps, S/L need a confirming
     * second press, other keys disarm, Q confirms too. */
    qol_save_panel_init(&panel);
    check(panel.cursor == 0 &&
          qol_save_panel_handle_key(&panel, DRAK_KEY_UP,
                                    DRAK_KEY_UP, DRAK_KEY_DOWN) ==
              QOL_SAVE_ACTION_NONE &&
          panel.cursor == DK_QOL_TOTAL_SLOTS - 1,
          "save panel up wraps to autosave 3");
    (void)qol_save_panel_handle_key(&panel, DRAK_KEY_DOWN,
                                    DRAK_KEY_UP, DRAK_KEY_DOWN);
    check(panel.cursor == 0, "save panel down wraps to slot 1");
    check(qol_save_panel_handle_key(&panel, 's', DRAK_KEY_UP,
                                    DRAK_KEY_DOWN) ==
              QOL_SAVE_ACTION_NONE &&
          strstr(panel.message, "again to confirm") != NULL,
          "first S only arms save");
    check(qol_save_panel_handle_key(&panel, 'x', DRAK_KEY_UP,
                                    DRAK_KEY_DOWN) ==
              QOL_SAVE_ACTION_NONE,
          "other key disarms");
    (void)qol_save_panel_handle_key(&panel, 's', DRAK_KEY_UP,
                                    DRAK_KEY_DOWN);
    check(qol_save_panel_handle_key(&panel, 'S', DRAK_KEY_UP,
                                    DRAK_KEY_DOWN) ==
              QOL_SAVE_ACTION_SAVE,
          "second S confirms save");
    (void)qol_save_panel_handle_key(&panel, 'l', DRAK_KEY_UP,
                                    DRAK_KEY_DOWN);
    check(qol_save_panel_handle_key(&panel, 's', DRAK_KEY_UP,
                                    DRAK_KEY_DOWN) ==
              QOL_SAVE_ACTION_NONE,
          "S does not confirm an armed load");
    (void)qol_save_panel_handle_key(&panel, 'l', DRAK_KEY_UP,
                                    DRAK_KEY_DOWN);
    check(qol_save_panel_handle_key(&panel, 'l', DRAK_KEY_UP,
                                    DRAK_KEY_DOWN) ==
              QOL_SAVE_ACTION_LOAD,
          "second L confirms load");
    check(qol_save_panel_handle_key(&panel, 'q', DRAK_KEY_UP,
                                    DRAK_KEY_DOWN) ==
              QOL_SAVE_ACTION_NONE &&
          strstr(panel.message, "Quicksave over") != NULL,
          "first Q only arms quicksave");
    check(qol_save_panel_handle_key(&panel, 'Q', DRAK_KEY_UP,
                                    DRAK_KEY_DOWN) ==
              QOL_SAVE_ACTION_QUICKSAVE,
          "second Q confirms quicksave");
    check(strcmp(qol_save_slot_label(8), "Quicksave") == 0 &&
          strcmp(qol_save_slot_label(11), "Autosave 3") == 0 &&
          qol_save_slot_label(12)[0] == '\0',
          "slot labels");
    memset(&meta, 0, sizeof(meta));
    qol_save_panel_format_row(buf, sizeof(buf), 3, &meta, true);
    check(strstr(buf, "> Slot 4") == buf &&
          strstr(buf, "(empty)") != NULL, "empty slot row");
    meta.exists = true;
    meta.trio_complete = false;
    meta.zone_sub = 5;
    meta.level_max = 9;
    meta.timestamp = 0;
    qol_save_panel_format_row(buf, sizeof(buf), 8, &meta, false);
    check(strstr(buf, "Quicksave") != NULL &&
          strstr(buf, "step 5 Lv9") != NULL &&
          strstr(buf, "INCOMPLETE") != NULL,
          "incomplete quicksave row flagged");

    /* Item compare lines: unequipped cuirass vs worn cuirass;
     * worn/empty/magic items produce no line. */
    {
        dk_char_record_t rec;
        char lines[3][64];
        memset(&rec, 0, sizeof(rec));
        rec.items[0] = dk_item_catalog[7];  /* cuirass */
        rec.items[0].flags |= DK_ITEM_WORN;
        rec.items[0].qty = 2;
        rec.items[1] = dk_item_catalog[11]; /* better cuirass */
        rec.items[2] = dk_item_catalog[40]; /* sword, none worn */
        check(qol_compare_lines(&rec, lines, 3) == 2 &&
              strstr(lines[0], "cuirass: vs worn cuirass: "
                               "armour +23") == lines[0] &&
              strstr(lines[1], "sword: no worn item") == lines[1],
              "compare lines for cuirass and sword");
        /* Shield vs worn sword (shared hand group)
         * says "replaces it", not a delta vs zero armour. */
        memset(&rec, 0, sizeof(rec));
        rec.items[0] = dk_item_catalog[40]; /* sword, worn */
        rec.items[0].flags |= DK_ITEM_WORN;
        rec.items[1] = dk_item_catalog[38]; /* shield, group 6 */
        check(qol_compare_lines(&rec, lines, 3) == 1 &&
              strstr(lines[0], "shield: vs worn sword: "
                               "replaces it") == lines[0],
              "stage53 shield vs sword compare replaces");
        check(qol_compare_lines(NULL, lines, 3) == 0 &&
              qol_compare_lines(&rec, lines, 0) == 0,
              "compare lines reject bad args");
    }

    /* Enemy hover: alive only, box hit, nearest centre wins. */
    {
        dk_char_record_t monsters[4];
        dk_qol_enemy_t enemy;
        memset(monsters, 0, sizeof(monsters));
        for (i = 0; i < 4; i++) {
            (void)snprintf(monsters[i].name,
                           sizeof(monsters[i].name), "M%d", i);
            monsters[i].sprite_x = 100;
            monsters[i].sprite_y = 80;
            monsters[i].hp_cur = 30;
            monsters[i].hp_max = 50;
        }
        monsters[1].sprite_x = 104; /* nearer to (105,80) */
        monsters[2].hp_cur = 0;     /* dead: never picked */
        monsters[2].sprite_x = 105;
        monsters[3].sprite_x = 200;
        /* Pointer is screen coords, sprite_x/y are
         * offset by (0x40, 3) -- monster 1 at sprite (104,80)
         * is under screen (168,83). */
        check(qol_enemy_hover_pick(monsters, 169, 83) == 1,
              "hover picks nearest alive monster (screen coords)");
        check(qol_enemy_hover_pick(monsters, 105, 80) == -1,
              "hover does not trigger 64px left of the sprite");
        check(qol_enemy_hover_pick(monsters, 10, 10) == -1,
              "hover misses empty screen");
        check(qol_enemy_hover_pick(NULL, 105, 80) == -1,
              "hover rejects NULL");
        qol_enemy_hover_fill(&monsters[1], &enemy);
        check(strcmp(enemy.name, "M1") == 0 && enemy.hp_cur == 30 &&
              enemy.hp_max == 50, "hover fill copies name/HP");
    }

    /* Autosave trigger: opt-in, baseline first, zone change
     * fires once. */
    {
        qol_autosave_state_t state;
        qol_autosave_state_init(&state);
        check(!qol_autosave_on_zone(&state, true, 3),
              "autosave baseline does not fire");
        check(!qol_autosave_on_zone(&state, true, 3),
              "same zone does not fire");
        check(qol_autosave_on_zone(&state, true, 4),
              "zone change fires when enabled");
        check(!qol_autosave_on_zone(&state, false, 5),
              "zone change silent when disabled");
        check(!qol_autosave_on_zone(&state, true, 5),
              "enabling later does not fire for current zone");
        check(qol_autosave_on_zone(&state, true, 6),
              "next zone change fires after enabling");
    }

    /* Pending load/original-save notes: consumed once, newest
     * load wins. */
    {
        char dir[64];
        qol_wiring_reset_pending();
        check(!qol_wiring_take_load(dir, sizeof(dir)) &&
              !qol_wiring_take_original_save(),
              "no pending events at start");
        qol_wiring_note_load("game-a");
        qol_wiring_note_load("game-b");
        check(qol_wiring_take_load(dir, sizeof(dir)) &&
              strcmp(dir, "game-b") == 0,
              "newest pending load wins");
        check(!qol_wiring_take_load(dir, sizeof(dir)),
              "pending load consumed once");
        qol_wiring_note_original_save();
        check(qol_wiring_take_original_save() &&
              !qol_wiring_take_original_save(),
              "pending original save consumed once");
    }

    /* A load supersedes an earlier original-save
     * note; a save noted after the load still counts. */
    {
        char dir[64];
        qol_wiring_reset_pending();
        qol_wiring_note_original_save();
        qol_wiring_note_load("game");
        check(qol_wiring_take_load(dir, sizeof(dir)) &&
              !qol_wiring_take_original_save(),
              "stage53 stale original-save dropped on load");
        qol_wiring_note_load("game");
        qol_wiring_note_original_save();
        check(qol_wiring_take_load(dir, sizeof(dir)) &&
              qol_wiring_take_original_save(),
              "stage53 save after load still counts");
    }

    /* A game dir longer than 511 chars survives
     * the pending-load note intact (was truncated at 512). */
    {
        static char long_dir[700];
        static char out_dir[4096];
        memset(long_dir, 'a', sizeof(long_dir) - 1);
        qol_wiring_reset_pending();
        qol_wiring_note_load(long_dir);
        check(qol_wiring_take_load(out_dir, sizeof(out_dir)) &&
              strcmp(out_dir, long_dir) == 0,
              "stage56 pending load keeps 699-char dir");
    }

    /* An over-long load directory is noted as empty (caller
     * fallback), never truncated to a wrong directory; a
     * too-small take buffer leaves the note pending. */
    {
        static char long_dir[6000];
        static char out_dir[8192];
        char small[5];
        memset(long_dir, 'a', 5000);
        long_dir[5000] = '\0';
        qol_wiring_reset_pending();
        qol_wiring_note_load(long_dir);
        check(qol_wiring_take_load(out_dir, sizeof(out_dir)) &&
                  out_dir[0] == '\0',
              "over-long pending load dir noted empty, not truncated");
        qol_wiring_note_load("game-directory");
        check(!qol_wiring_take_load(small, sizeof(small)) &&
                  qol_wiring_take_load(out_dir, sizeof(out_dir)) &&
                  strcmp(out_dir, "game-directory") == 0,
              "too-small take buffer leaves load note pending");
    }

    /* Modal panel button suppression until release. */
    {
        uint16_t suppressed = 0;
        check(qol_panel_button_suppress(&suppressed, true, 2) == 0 &&
              suppressed == 2,
              "stage53 panel records held button");
        check(qol_panel_button_suppress(&suppressed, false, 2) == 0,
              "stage53 held button masked after panel close");
        check(qol_panel_button_suppress(&suppressed, false, 0) == 0 &&
              suppressed == 0,
              "stage53 release clears suppression");
        check(qol_panel_button_suppress(&suppressed, false, 2) == 2,
              "stage53 fresh press fires after release");
        check(qol_panel_button_suppress(&suppressed, true, 3) == 0 &&
              qol_panel_button_suppress(&suppressed, false, 1) == 0 &&
              qol_panel_button_suppress(&suppressed, false, 2) == 2,
              "stage53 per-bit release");
    }

    /* Per-slot fog sidecar paths. */
    {
        char path[256];
        check(dk_qol_saves_slot_fog_path("game", dk_qol_slot_manual(1),
                                         path, sizeof(path)) ==
                  DK_QOL_SAVE_OK &&
              strcmp(path, "game/PERSO.SAV.qol-map.bin") == 0,
              "stage53 slot1 fog is stock sidecar");
        check(dk_qol_saves_slot_fog_path("game", dk_qol_slot_manual(3),
                                         path, sizeof(path)) ==
                  DK_QOL_SAVE_OK &&
              strcmp(path, "game/slot3/PERSO.SAV.qol-map.bin") == 0,
              "stage53 slot3 fog in slot dir");
        check(dk_qol_saves_slot_fog_path("game", dk_qol_slot_auto(2),
                                         path, sizeof(path)) ==
                  DK_QOL_SAVE_OK &&
              strcmp(path,
                     "game/autosave2/PERSO.SAV.qol-map.bin") == 0,
              "stage53 autosave fog in autosave dir");
    }

    /* Settings: autosave is opt-in (default preserves prior
     * behaviour: no unprompted file writes). */
    {
        qol_settings_t settings;
        qol_settings_defaults(&settings);
        check(!settings.help.autosave_enabled,
              "autosave default off");
        settings.help.autosave_enabled = true;
        check(qol_settings_save("qol_wiring_test.cfg", &settings) &&
              qol_settings_load("qol_wiring_test.cfg", &settings) &&
              settings.help.autosave_enabled,
              "autosave_enabled config round-trips");
        (void)remove("qol_wiring_test.cfg");
    }

    /* Log capture trims dialogue padding. */
    dk_qol_log_clear(dk_qol_log_global());
    check(dk_qol_log_capture("        Load Adventure Ok   ") == 1 &&
          strcmp(dk_qol_log_get_recent(dk_qol_log_global(), 0),
                 "Load Adventure Ok") == 0,
          "log trims dialogue padding");
    check(dk_qol_log_capture("Load Adventure Ok") == 0,
          "trimmed duplicate still dropped");
    dk_qol_log_clear(dk_qol_log_global());

    /* Hostile pointer coordinates must not overflow. */
    {
        dk_char_record_t monsters[4];
        memset(monsters, 0, sizeof(monsters));
        check(qol_enemy_hover_pick(monsters, INT_MIN, INT_MIN) == -1,
              "hover pick extreme pointer survives");
    }
    /* Save panel mouse rows: click selects only and
     * disarms a pending confirmation. */
    {
        qol_save_panel_t panel;
        qol_save_panel_init(&panel);
        check(qol_save_panel_row_at(20, 24) == 0 &&
                  qol_save_panel_row_at(20, 24 + 11 * 8) == 8 &&
                  qol_save_panel_row_at(20, 24 + 11 * 11) == 11 &&
                  qol_save_panel_row_at(20, 24 + 11 * 12) == -1 &&
                  qol_save_panel_row_at(4, 24) == -1 &&
                  qol_save_panel_row_at(20, 10) == -1,
              "save panel row hit tests");
        (void)qol_save_panel_handle_key(&panel, 's', DRAK_KEY_UP,
                                        DRAK_KEY_DOWN);
        check(panel.pending == QOL_SAVE_ACTION_SAVE,
              "save armed before click");
        qol_save_panel_click_row(&panel, 3);
        check(panel.cursor == 3 &&
                  panel.pending == QOL_SAVE_ACTION_NONE &&
                  strstr(panel.message, "Slot 4 selected") != NULL,
              "click row selects and disarms");
        qol_save_panel_click_row(&panel, 99);
        check(panel.cursor == 3, "click row out of range ignored");
    }
    printf("qol_wiring: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
