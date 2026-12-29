/* QoL items 9-11 panel regression tests. */
#include <stdio.h>
#include <string.h>

#include "drakkhen/platform.h"
#include "drakkhen/qol_panels.h"
#include "drakkhen/qol_pause.h"
#include "drakkhen/qol_map.h"
#include "drakkhen/qol_status.h"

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
    qol_spell_grid_t grid;
    qol_caster_info_t caster;
    qol_journal_t journal;
    char buf[4096];
    uint8_t fb[DRAK_VIDEO_SIZE];
    qol_panel_palette_t palette = qol_panel_palette(true);
    /* GAME.7AL indices: white is 16, not 15 (dark blue/sky). */
    check(palette.text == 16 && palette.border == 16 &&
              palette.background == 0,
          "panel palette: white text/border (16)");
    check(dk_qol_status_default_palette().text == 16 &&
              dk_qol_status_default_palette().hp_bar == 68,
          "status palette: white text, green HP bar");
    check(dk_qol_map_default_palette().text == 16 &&
              dk_qol_map_default_palette().visited == 68,
          "map palette: white text, green visited");
    {
        dk_qol_pause_t pause;
        dk_qol_pause_init(&pause);
        dk_qol_pause_focus_lost(&pause);
        check(dk_qol_pause_is_paused(&pause),
              "focus loss pauses");
        dk_qol_pause_focus_gained(&pause);
        check(!dk_qol_pause_is_paused(&pause),
              "focus regain resumes focus pause");
        dk_qol_pause_set_paused(&pause, true);
        dk_qol_pause_focus_lost(&pause);
        dk_qol_pause_focus_gained(&pause);
        check(dk_qol_pause_is_paused(&pause),
              "focus regain keeps manual pause");
    }
    int i;

    memset(&caster, 0, sizeof(caster));
    caster.alive = true;
    caster.level = 1;
    caster.mp_cur = 100;
    caster.class_mask = 4; /* magician */
    caster.selected_spell = 3;
    qol_spell_grid_init(&grid, 2, 3);
    check(grid.cursor == 3, "grid starts at selected spell");
    check(qol_spell_grid_move(&grid, 1, 1) == 9,
          "grid move right+down");
    check(qol_spell_grid_move(&grid, -99, -99) == 1,
          "grid clamps low");
    check(qol_spell_grid_move(&grid, 99, 99) == 23,
          "grid clamps high");
    check(qol_spell_grid_reason(&caster, 3) == QOL_SPELL_CASTABLE,
          "LIGHTNG castable for mage");
    caster.class_mask = 1; /* fighter */
    check(qol_spell_grid_reason(&caster, 1) ==
              QOL_SPELL_WRONG_CLASS,
          "HEALMIN wrong class for fighter");
    caster.level = 1;
    caster.class_mask = 8;
    check(qol_spell_grid_reason(&caster, 20) ==
              QOL_SPELL_LEVEL_TOO_LOW,
          "RESUREC level reason");
    caster.level = 24;
    caster.mp_cur = 0;
    check(qol_spell_grid_reason(&caster, 1) ==
              QOL_SPELL_NOT_ENOUGH_MP,
          "MP reason");
    caster.alive = false;
    check(qol_spell_grid_reason(&caster, 1) == QOL_SPELL_DEAD,
          "dead reason");
    check(qol_spell_grid_format_detail(buf, sizeof(buf), 3,
                                       &caster) > 0 &&
              strstr(buf, "LIGHTNG - ") == buf,
          "detail keeps original spell name first");
    memset(fb, 0, sizeof(fb));
    caster.alive = true;
    caster.mp_cur = 100;
    qol_spell_grid_draw(&grid, &caster, "MALIKA", fb,
                        DRAK_VIDEO_W, DRAK_VIDEO_H, &palette, 1);
    {
        int nonzero = 0;
        for (i = 0; i < DRAK_VIDEO_SIZE; i++)
            if (fb[i]) nonzero++;
        check(nonzero > 1000, "spell grid draws");
    }

    /* Spell detail at text scale 2 draws at
     * scale 1 (no clipped tail): detail rows y=148..152
     * and, since, a wrapped row y=156..160;
     * nothing in y=162..165 above the hints at y=166. */
    memset(fb, 0, sizeof(fb));
    qol_spell_grid_draw(&grid, &caster, "MALIKA", fb,
                        DRAK_VIDEO_W, DRAK_VIDEO_H, &palette, 2);
    {
        int x, y, detail_px = 0, below_px = 0;
        for (y = 148; y < 154; y++)
            for (x = 14; x < 300; x++)
                if (fb[y * DRAK_VIDEO_W + x] == palette.text)
                    detail_px++;
        for (y = 162; y < 166; y++)
            for (x = 14; x < 300; x++)
                if (fb[y * DRAK_VIDEO_W + x] == palette.text)
                    below_px++;
        check(detail_px > 50 && below_px == 0,
              "stage53 spell detail scale2 not clipped");
    }

    /* A long detail (SHIELD) wraps onto the
     * second detail row instead of truncating its tail. */
    grid.cursor = 8;
    memset(fb, 0, sizeof(fb));
    qol_spell_grid_draw(&grid, &caster, "MALIKA", fb,
                        DRAK_VIDEO_W, DRAK_VIDEO_H, &palette, 1);
    {
        int x, y, wrap_px = 0;
        for (y = 156; y < 162; y++)
            for (x = 14; x < 300; x++)
                if (fb[y * DRAK_VIDEO_W + x] == palette.text)
                    wrap_px++;
        check(wrap_px > 10, "stage57 long spell detail wraps");
    }
    grid.cursor = 3;

    memset(&journal, 0, sizeof(journal));
    journal.zone_sub = 13;
    for (i = 0; i < 15; i++) journal.markers[i] = true;
    check(qol_journal_marker_count(&journal) == 15,
          "journal marker count");
    check(strstr(qol_journal_next_transition(13),
                 "does not label") != NULL,
          "journal next step plain wording");
    check(qol_journal_next_transition(14) == NULL,
          "journal final step");
    check(qol_journal_format(buf, sizeof(buf), &journal) > 0 &&
              strstr(buf, "Story flag 16: not done yet") != NULL &&
              strstr(buf, "chunk") == NULL &&
              strstr(buf, "zone_sub") == NULL,
          "journal format plain wording, no jargon");
    {
        char small[16];
        int full = qol_journal_format(buf, sizeof(buf), &journal);
        int need = qol_journal_format(small, sizeof(small), &journal);
        check(need == full && need >= (int)sizeof(small) &&
                  strlen(small) == sizeof(small) - 1,
              "journal format truncation reports full length");
        journal.zone_sub = 99;
        qol_journal_format(buf, sizeof(buf), &journal);
        check(strstr(buf, "Story progress: step 14 of 14") != NULL,
              "journal step clamped for display");
        journal.zone_sub = 13;
    }
    memset(fb, 0, sizeof(fb));
    qol_journal_draw(&journal, fb, DRAK_VIDEO_W, DRAK_VIDEO_H,
                     &palette, 1);
    {
        int nonzero = 0;
        for (i = 0; i < DRAK_VIDEO_SIZE; i++)
            if (fb[i]) nonzero++;
        check(nonzero > 1000, "journal draws");
    }

    {
        dk_char_record_t party[DK_PARTY_SIZE];
        qol_inventory_panel_t panel;
        memset(party, 0, sizeof(party));
        for (i = 0; i < DK_PARTY_SIZE; i++) {
            party[i].hp_cur = party[i].hp_max = 10;
            party[i].held_weapon_slot = DK_HELD_EMPTY;
            (void)snprintf(party[i].name, sizeof(party[i].name),
                           "P%d", i);
        }
        party[0].items[0].id = 0x20;
        party[0].items[0].flags = 0x0F;
        qol_inventory_panel_init(&panel, 0);
        check(qol_inventory_panel_handle_key(
                  &panel, party, 'd', DRAK_KEY_LEFT,
                  DRAK_KEY_RIGHT, DRAK_KEY_TAB),
              "panel drop key consumed");
        check(party[0].items[0].id == 0, "panel dropped item");
        check(qol_inventory_panel_handle_key(
                  &panel, party, 'u', DRAK_KEY_LEFT,
                  DRAK_KEY_RIGHT, DRAK_KEY_TAB),
              "panel undo key consumed");
        check(party[0].items[0].id == 0x20, "panel undo restored");
        check(qol_inventory_panel_handle_key(
                  &panel, party, 't', DRAK_KEY_LEFT,
                  DRAK_KEY_RIGHT, DRAK_KEY_TAB),
              "panel transfer key consumed");
        check(party[0].items[0].id == 0 &&
                  party[1].items[0].id == 0x20,
              "panel transfer moved item");
        memset(fb, 0, sizeof(fb));
        qol_inventory_panel_draw(&panel, party, fb, DRAK_VIDEO_W,
                                 DRAK_VIDEO_H, &palette, 1);
        {
            int nonzero = 0;
            for (i = 0; i < DRAK_VIDEO_SIZE; i++)
                if (fb[i]) nonzero++;
            check(nonzero > 500, "inventory panel draws");
        }
        /* Long message at text scale 2 must not paint past
         * the panel right edge (x=311): it draws at scale 1
         * instead of clipping.  Message row is y=158 at
         * scale 2 (28 + 4*24 + 34). */
        (void)snprintf(panel.message, sizeof(panel.message),
                       "No repair done (none worn/low or no jades)");
        memset(fb, 0, sizeof(fb));
        qol_inventory_panel_draw(&panel, party, fb, DRAK_VIDEO_W,
                                 DRAK_VIDEO_H, &palette, 2);
        {
            int x, y, past = 0, msg_px = 0;
            for (y = 156; y < 172; y++)
                for (x = 313; x < DRAK_VIDEO_W; x++)
                    if (fb[y * DRAK_VIDEO_W + x] == palette.text)
                        past++;
            for (y = 156; y < 172; y++)
                for (x = 14; x < 300; x++)
                    if (fb[y * DRAK_VIDEO_W + x] == palette.text)
                        msg_px++;
            check(past == 0 && msg_px > 50,
                  "inventory message scale2 not clipped");
        }
    }
    /* D then R then U must not revert the repair
     * (undo invalidated by repair of the snapshot member). */
    {
        dk_char_record_t party[DK_PARTY_SIZE];
        qol_inventory_panel_t panel;
        memset(party, 0, sizeof(party));
        for (i = 0; i < DK_PARTY_SIZE; i++) {
            party[i].hp_cur = 10;
            party[i].held_weapon_slot = 0x7F;
            (void)snprintf(party[i].name, sizeof(party[i].name),
                           "P%d", i);
        }
        party[0].jades = 100;
        party[0].items[0].id = 1;
        party[0].items[0].flags = 0xC0;
        party[0].items[0].power = 15;
        party[0].items[0].price = 7;
        party[0].items[1].id = 0x20;
        party[0].items[1].flags = 0x0F;
        qol_inventory_panel_init(&panel, 0);
        (void)qol_inventory_panel_handle_key(
            &panel, party, 'd', DRAK_KEY_LEFT, DRAK_KEY_RIGHT,
            DRAK_KEY_TAB);
        (void)qol_inventory_panel_handle_key(
            &panel, party, 'r', DRAK_KEY_LEFT, DRAK_KEY_RIGHT,
            DRAK_KEY_TAB);
        check(party[0].items[0].power == 25 && party[0].jades == 93,
              "stage40 panel repair charged");
        (void)qol_inventory_panel_handle_key(
            &panel, party, 'u', DRAK_KEY_LEFT, DRAK_KEY_RIGHT,
            DRAK_KEY_TAB);
        check(party[0].items[0].power == 25 && party[0].jades == 93,
              "stage40 undo after repair does not revert it");
        check(strstr(panel.message, "Nothing to undo") != NULL,
              "stage40 undo after repair invalidated");
    }
    /* Member validation, grid overflow, panel close
     * invalidates undo, corrupt panel indices are repaired. */
    qol_spell_grid_init(&grid, 99, 3);
    check(grid.member == 0, "stage41 spell grid member validated");
    grid.cursor = 23;
    check(qol_spell_grid_move(&grid, 1000000, 1000000) == 23,
          "stage41 grid move overflow clamps high");
    check(qol_spell_grid_move(&grid, -1000000, -1000000) == 1,
          "stage41 grid move overflow clamps low");
    {
        dk_char_record_t party[DK_PARTY_SIZE];
        qol_inventory_panel_t panel;
        memset(party, 0, sizeof(party));
        for (i = 0; i < DK_PARTY_SIZE; i++) {
            party[i].hp_cur = 10;
            party[i].held_weapon_slot = DK_HELD_EMPTY;
        }
        party[0].items[0].id = 0x20;
        party[0].items[0].flags = 0x0F;
        qol_inventory_panel_init(&panel, 0);
        (void)qol_inventory_panel_handle_key(
            &panel, party, 'd', DRAK_KEY_LEFT, DRAK_KEY_RIGHT,
            DRAK_KEY_TAB);
        qol_inventory_panel_close(&panel);
        (void)qol_inventory_panel_handle_key(
            &panel, party, 'u', DRAK_KEY_LEFT, DRAK_KEY_RIGHT,
            DRAK_KEY_TAB);
        check(party[0].items[0].id == 0 &&
                  strstr(panel.message, "Nothing to undo") != NULL,
              "stage41 panel close invalidates undo");
        panel.member = 99;
        panel.target = -5;
        check(qol_inventory_panel_handle_key(
                  &panel, party, 'x', DRAK_KEY_LEFT,
                  DRAK_KEY_RIGHT, DRAK_KEY_TAB) == false &&
                  panel.member == 0 && panel.target == 1,
              "stage41 corrupt panel indices repaired");
        memset(fb, 0, sizeof(fb));
        panel.member = 1000000;
        panel.target = -1000000;
        qol_inventory_panel_draw(&panel, party, fb, DRAK_VIDEO_W,
                                 DRAK_VIDEO_H, &palette, 1000000);
        check(1, "stage41 corrupt panel draw survives");
        qol_spell_grid_draw(&grid, &caster, "MALIKA", fb,
                            DRAK_VIDEO_W, DRAK_VIDEO_H, &palette,
                            1000000);
        check(1, "stage41 huge text scale draw survives");
    }
    /* Mouse hit tests: panel bounds, spell cells,
     * inventory rows at both text scales. */
    check(qol_panel_point_inside(8, 8) &&
              qol_panel_point_inside(311, 191) &&
              !qol_panel_point_inside(7, 100) &&
              !qol_panel_point_inside(312, 100) &&
              !qol_panel_point_inside(100, 192),
          "panel point inside bounds");
    check(qol_spell_grid_cell_at(14, 28) == 1,
          "spell cell 1 hit");
    check(qol_spell_grid_cell_at(14 + 2 * 60, 28 + 22) == 8,
          "spell cell row2 col3 hit");
    check(qol_spell_grid_cell_at(14 + 2 * 60, 28 + 4 * 22) == 23,
          "spell cell 23 hit");
    check(qol_spell_grid_cell_at(14 + 3 * 60, 28 + 4 * 22) == 0,
          "spell grid empty slot past 23 misses");
    check(qol_spell_grid_cell_at(14, 20) == 0 &&
              qol_spell_grid_cell_at(11, 28) == 0 &&
              qol_spell_grid_cell_at(-100, -100) == 0,
          "spell cell outside misses");
    /* Header rows at y=24 stepping 9 (scale 1) / 13
     * (scale 2); the item list below is not a member row. */
    check(qol_inventory_row_at(20, 24, 1) == 0 &&
              qol_inventory_row_at(20, 24 + 9, 1) == 1 &&
              qol_inventory_row_at(20, 24 + 27, 1) == 3 &&
              qol_inventory_row_at(20, 24 + 36, 1) == -1 &&
              qol_inventory_row_at(20, 23, 1) == -1,
          "inventory rows scale 1");
    check(qol_inventory_row_at(20, 24 + 13, 2) == 1 &&
              qol_inventory_row_at(20, 24 + 39, 2) == 3 &&
              qol_inventory_row_at(20, 24 + 52, 2) == -1 &&
              qol_inventory_row_at(4, 24, 1) == -1,
          "inventory rows scale 2 and outside");
    /* Selected member's items are drawn by name below the
     * headers (list area y=70..118 at scale 1), and
     * Up/Down scroll a list that overflows it. */
    {
        dk_char_record_t party[DK_PARTY_SIZE];
        qol_inventory_panel_t panel;
        int x, y, list_px = 0, empty_px = 0;
        memset(party, 0, sizeof(party));
        for (i = 0; i < DK_PARTY_SIZE; i++) {
            party[i].hp_cur = party[i].hp_max = 10;
            party[i].held_weapon_slot = DK_HELD_EMPTY;
            (void)snprintf(party[i].name, sizeof(party[i].name),
                           "P%d", i);
        }
        qol_inventory_panel_init(&panel, 0);
        memset(fb, 0, sizeof(fb));
        qol_inventory_panel_draw(&panel, party, fb, DRAK_VIDEO_W,
                                 DRAK_VIDEO_H, &palette, 1);
        for (y = 70; y < 119; y++)
            for (x = 14; x < 300; x++)
                if (fb[y * DRAK_VIDEO_W + x] == palette.text)
                    empty_px++;
        /* 16 distinct worn unknown items: 8 wrapped lines,
         * one more than the 7 shown, so it must scroll. */
        for (i = 0; i < DK_ITEM_SLOTS; i++) {
            party[0].items[i].id = (uint8_t)(100 + i);
            party[0].items[i].flags = 0x80 | 0x0F;
            party[0].magic_items[i].id = (uint8_t)(120 + i);
            party[0].magic_items[i].flags = 0x80 | 0x0F;
        }
        memset(fb, 0, sizeof(fb));
        qol_inventory_panel_draw(&panel, party, fb, DRAK_VIDEO_W,
                                 DRAK_VIDEO_H, &palette, 1);
        for (y = 70; y < 119; y++)
            for (x = 14; x < 300; x++)
                if (fb[y * DRAK_VIDEO_W + x] == palette.text)
                    list_px++;
        check(list_px > empty_px + 200,
              "inventory item names drawn in list area");
        check(panel.item_scroll == 0, "item scroll starts at top");
        check(qol_inventory_panel_handle_key(
                  &panel, party, DRAK_KEY_DOWN, DRAK_KEY_LEFT,
                  DRAK_KEY_RIGHT, DRAK_KEY_TAB) &&
                  panel.item_scroll == 1,
              "item list scrolls down");
        check(qol_inventory_panel_handle_key(
                  &panel, party, DRAK_KEY_DOWN, DRAK_KEY_LEFT,
                  DRAK_KEY_RIGHT, DRAK_KEY_TAB) &&
                  panel.item_scroll == 1,
              "item list scroll clamps at end");
        check(qol_inventory_panel_handle_key(
                  &panel, party, DRAK_KEY_UP, DRAK_KEY_LEFT,
                  DRAK_KEY_RIGHT, DRAK_KEY_TAB) &&
                  panel.item_scroll == 0,
              "item list scrolls up");
        (void)qol_inventory_panel_handle_key(
            &panel, party, DRAK_KEY_DOWN, DRAK_KEY_LEFT,
            DRAK_KEY_RIGHT, DRAK_KEY_TAB);
        check(qol_inventory_panel_handle_key(
                  &panel, party, DRAK_KEY_RIGHT, DRAK_KEY_LEFT,
                  DRAK_KEY_RIGHT, DRAK_KEY_TAB) &&
                  panel.member == 1 && panel.item_scroll == 0,
              "member change resets item scroll");
        /* Large text still draws the list (narrower). */
        memset(fb, 0, sizeof(fb));
        panel.member = 0;
        qol_inventory_panel_draw(&panel, party, fb, DRAK_VIDEO_W,
                                 DRAK_VIDEO_H, &palette, 2);
        list_px = 0;
        for (y = 90; y < 138; y++)
            for (x = 14; x < 300; x++)
                if (fb[y * DRAK_VIDEO_W + x] == palette.text)
                    list_px++;
        check(list_px > 200, "inventory items drawn at scale 2");
    }
    printf("qol_panels: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
