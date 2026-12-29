/*
 * test_qol_map.c -- QoL items 1+5: fog map/compass (qol_map) and
 * numeric HP/MP/XP + party overview + enemy hover (qol_status).
 * Pure unit test: no game files needed.  Exit 0 = all checks pass.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "drakkhen/platform.h"
#include "drakkhen/qol_map.h"
#include "drakkhen/qol_status.h"

static int checks_passed = 0;
static int checks_failed = 0;

static void check(int ok, const char *what)
{
    printf("  [%s] %s\n", ok ? "PASS" : "FAIL", what);
    if (ok)
        checks_passed++;
    else
        checks_failed++;
}

#define FB_W 320
#define FB_H 200
static uint8_t fb[FB_W * FB_H];

static int fb_count_colour(uint8_t colour)
{
    int i;
    int n = 0;

    for (i = 0; i < FB_W * FB_H; i++) {
        if (fb[i] == colour)
            n++;
    }
    return n;
}

int main(int argc, char **argv)
{
    if (argc > 1) {
        fprintf(stderr, "usage: %s\n", argv[0]);
        return 2;
    }
    dk_qol_map_t map;
    dk_qol_map_palette_t pal = dk_qol_map_default_palette();
    char buf[256];
    int n;

    printf("test_qol_map: fog, compass, sidecar, status\n");

    /* ---- fog marking ---- */
    dk_qol_map_init(&map);
    check(dk_qol_map_visited_count(&map) == 0, "init: 0 visited");
    check(!dk_qol_map_visible(&map), "init: overlay hidden");
    check(dk_qol_map_mark_coord(&map, 0, 0) == 1,
          "mark (0,0) newly visited");
    check(dk_qol_map_mark_coord(&map, 0x1FF, 0x1FF) == 0,
          "mark (0x1FF,0x1FF) same tile 0,0");
    check(dk_qol_map_mark_coord(&map, 0x200, 0) == 1,
          "mark (0x200,0) is tile 1,0");
    check(dk_qol_map_tile_visited(&map, 1, 0) &&
          !dk_qol_map_tile_visited(&map, 2, 0),
          "tile_visited distinguishes neighbours");
    check(dk_qol_map_coord_visited(&map, 0x200 + 5, 7) &&
          !dk_qol_map_coord_visited(&map, 0x400, 0),
          "coord_visited uses coord/0x200");
    check(dk_qol_map_mark_coord(&map, 32 * 0x200 - 1,
                                32 * 0x200 - 1) == 1,
          "mark last tile (31,31) at max coord");
    check(dk_qol_map_mark_coord(&map, 32 * 0x200, 0) == -1 &&
          dk_qol_map_mark_coord(&map, -1, 0) == -1 &&
          dk_qol_map_mark_coord(&map, 0, -0x200) == -1 &&
          dk_qol_map_mark_tile(&map, 32, 0) == -1 &&
          dk_qol_map_mark_tile(NULL, 0, 0) == -1,
          "out-of-range / NULL marks rejected");
    check(dk_qol_map_visited_count(&map) == 3,
          "visited count = 3 after marks");
    dk_qol_map_clear_visited(&map);
    check(dk_qol_map_visited_count(&map) == 0,
          "clear_visited empties fog");

    /* ---- position + toggle + M key ---- */
    check(dk_qol_map_set_position(&map, 5803, 10015, 194) == 1,
          "set_position at new-game start marks tile");
    check(map.party_tile_x == 11 && map.party_tile_y == 19 &&
          map.have_position && map.heading == 194,
          "start tile is (11,19), heading stored");
    check(dk_qol_map_set_position(&map, -5, -5, 128) == -1 &&
          map.party_tile_x == 11 && map.heading == 128,
          "out-of-range position keeps old tile, updates heading");
    check(dk_qol_map_toggle(&map) == 1 && dk_qol_map_visible(&map),
          "toggle shows overlay");
    check(dk_qol_map_handle_key(&map, 'm') == 1 &&
          !dk_qol_map_visible(&map),
          "'m' key hides overlay");
    check(dk_qol_map_handle_key(&map, 'M') == 1 &&
          dk_qol_map_visible(&map),
          "'M' key shows overlay");
    check(dk_qol_map_handle_key(&map, 'x') == 0 &&
          dk_qol_map_visible(&map),
          "other keys ignored");

    /* ---- compass: cardinals from movement math ---- */
    check(dk_qol_compass_index(128) == DK_QOL_COMPASS_N &&
          strcmp(dk_qol_compass_label(128), "N") == 0 &&
          dk_qol_compass_degrees(128) == 0,
          "heading 128 = N, 0 deg");
    check(dk_qol_compass_index(192) == DK_QOL_COMPASS_E &&
          dk_qol_compass_degrees(192) == 90,
          "heading 192 = E, 90 deg");
    check(dk_qol_compass_index(194) == DK_QOL_COMPASS_E,
          "new-game heading 194 = E (walks +X)");
    check(dk_qol_compass_index(0) == DK_QOL_COMPASS_S &&
          dk_qol_compass_degrees(0) == 180,
          "heading 0 = S, 180 deg");
    check(dk_qol_compass_index(64) == DK_QOL_COMPASS_W &&
          dk_qol_compass_degrees(64) == 270,
          "heading 64 = W, 270 deg");
    check(strcmp(dk_qol_compass_label(160), "NE") == 0 &&
          strcmp(dk_qol_compass_label(224), "SE") == 0 &&
          strcmp(dk_qol_compass_label(32), "SW") == 0 &&
          strcmp(dk_qol_compass_label(96), "NW") == 0,
          "intercardinals NE/SE/SW/NW");
    check(strcmp(dk_qol_compass_label(144), "NNE") == 0 &&
          strcmp(dk_qol_compass_label(112), "NNW") == 0,
          "16-point labels NNE/NNW");
    /* Point boundaries: N spans 120..135, E spans 184..199,
     * S spans 248..255 and 0..7. */
    check(dk_qol_compass_index(120) == DK_QOL_COMPASS_N &&
          dk_qol_compass_index(135) == DK_QOL_COMPASS_N &&
          dk_qol_compass_index(119) == DK_QOL_COMPASS_NNW &&
          dk_qol_compass_index(136) == DK_QOL_COMPASS_NNE,
          "N point boundary 120..135");
    check(dk_qol_compass_index(184) == DK_QOL_COMPASS_E &&
          dk_qol_compass_index(199) == DK_QOL_COMPASS_E &&
          dk_qol_compass_index(200) == DK_QOL_COMPASS_ESE,
          "E point boundary 184..199");
    check(dk_qol_compass_index(248) == DK_QOL_COMPASS_S &&
          dk_qol_compass_index(255) == DK_QOL_COMPASS_S &&
          dk_qol_compass_index(7) == DK_QOL_COMPASS_S &&
          dk_qol_compass_index(8) == DK_QOL_COMPASS_SSW,
          "S point wraps 248..7");
    check(strcmp(dk_qol_compass_label_index(-1), "?") == 0 &&
          strcmp(dk_qol_compass_label_index(16), "?") == 0,
          "bad compass index gives ?");

    /* ---- sidecar round-trip + corruption ---- */
    {
        uint8_t rec[DK_QOL_MAP_SIDECAR_SIZE];
        dk_qol_map_t map2;
        const char *path = "test_qol_map_sidecar.tmp";

        dk_qol_map_init(&map2);
        check(dk_qol_map_sidecar_size() ==
                  (size_t)DK_QOL_MAP_SIDECAR_SIZE,
              "sidecar size constant agrees");
        n = dk_qol_map_serialize(&map, rec, sizeof(rec));
        check(n == DK_QOL_MAP_SIDECAR_SIZE, "serialize full record");
        check(dk_qol_map_serialize(&map, rec, sizeof(rec) - 1) == -1,
              "serialize rejects short buffer");
        check(dk_qol_map_deserialize(&map2, rec, sizeof(rec)) == 0 &&
              dk_qol_map_visited_count(&map2) ==
                  dk_qol_map_visited_count(&map) &&
              dk_qol_map_tile_visited(&map2, 11, 19),
              "deserialize restores fog");
        rec[20] ^= 0xFF; /* corrupt a visited byte */
        dk_qol_map_init(&map2);
        (void)dk_qol_map_mark_tile(&map2, 3, 3);
        check(dk_qol_map_deserialize(&map2, rec, sizeof(rec)) == -1 &&
              dk_qol_map_visited_count(&map2) == 1 &&
              dk_qol_map_tile_visited(&map2, 3, 3),
              "corrupt checksum rejected, map untouched");
        check(dk_qol_map_save_file(&map, path) == 0,
              "save_file writes sidecar");
        dk_qol_map_init(&map2);
        check(dk_qol_map_load_file(&map2, path) == 0 &&
              dk_qol_map_tile_visited(&map2, 11, 19),
              "load_file restores fog");
        (void)remove(path);
        check(dk_qol_map_load_file(&map2, path) == -1 &&
              dk_qol_map_tile_visited(&map2, 11, 19),
              "missing sidecar is error, fog kept");
        /* Trailing bytes after a valid sidecar are
         * corruption, not ignored junk. */
        check(dk_qol_map_save_file(&map, path) == 0,
              "stage55 sidecar rewritten for trailing-byte test");
        {
            FILE *f = fopen(path, "ab");
            if (f) {
                (void)fputc(0x41, f);
                (void)fclose(f);
            }
        }
        dk_qol_map_init(&map2);
        check(dk_qol_map_load_file(&map2, path) == -1 &&
              dk_qol_map_visited_count(&map2) == 0,
              "stage55 sidecar trailing byte rejected, fog untouched");
        (void)remove(path);
#ifndef _WIN32
        /* A FIFO sidecar is rejected, not opened. */
        check(mkfifo(path, 0600) == 0, "make sidecar fifo");
        check(dk_qol_map_load_file(&map2, path) == -1,
              "FIFO sidecar rejected without blocking");
        (void)remove(path);
#endif
    }

    /* ---- map drawing ---- */
    memset(fb, 0xAA, sizeof(fb));
    dk_qol_map_set_visible(&map, 0);
    dk_qol_map_draw(&map, fb, FB_W, FB_H);
    check(fb_count_colour(0xAA) == FB_W * FB_H,
          "hidden overlay draws nothing");
    dk_qol_map_set_position(&map, 5803, 10015, 194);
    (void)dk_qol_map_mark_tile(&map, 12, 19); /* visited, no marker */
    dk_qol_map_set_visible(&map, 1);
    dk_qol_map_draw(&map, fb, FB_W, FB_H);
    check(fb[24 * FB_W + 40] == pal.unvisited,
          "unvisited tile (0,0) drawn as fog");
    check(fb[(24 + 19 * 5) * FB_W + (40 + 11 * 5)] == pal.party,
          "party marker on tile (11,19)");
    check(fb_count_colour(pal.visited) > 0,
          "visited tiles drawn");
    check(fb_count_colour(pal.needle) > 0,
          "compass needle drawn");
    check(fb_count_colour(pal.text) > 0, "labels drawn");
    /* Map title must clear the tile frame (top y=23):
     * no title pixels in rows 21..22 under the title. */
    {
        int x, y, gap_px = 0, title_px = 0;
        for (y = 11; y < 21; y++)
            for (x = 40; x < 72; x++)
                if (fb[y * FB_W + x] == pal.text) title_px++;
        for (y = 21; y < 23; y++)
            for (x = 40; x < 72; x++)
                if (fb[y * FB_W + x] == pal.text) gap_px++;
        check(title_px > 20 && gap_px == 0,
              "map title clears tile frame");
    }
    /* Tiny / NULL framebuffers must not crash or write OOB. */
    {
        uint8_t tiny[16];

        memset(tiny, 0, sizeof(tiny));
        dk_qol_map_draw_overlay(&map, tiny, 4, 4);
        dk_qol_map_draw_overlay(&map, NULL, FB_W, FB_H);
        dk_qol_map_draw_overlay(NULL, fb, FB_W, FB_H);
        dk_qol_fb_text(tiny, 4, 4, -3, -3, "HELLO", 15, 2);
        check(1, "clipping / NULL draw calls survive");
    }
    /* Punctuation used by QoL strings must not
     * fall back to the '?' glyph. */
    {
        static const char punct[] = "_[]=!*;<>";
        int distinct = 1, i;
        for (i = 0; punct[i]; i++) {
            uint8_t a[64], b[64];
            memset(a, 0, sizeof(a));
            memset(b, 0, sizeof(b));
            dk_qol_fb_text(a, 8, 8, 0, 0, (char[]){punct[i], 0},
                           15, 1);
            dk_qol_fb_text(b, 8, 8, 0, 0, "?", 15, 1);
            if (memcmp(a, b, sizeof(a)) == 0)
                distinct = 0;
        }
        check(distinct, "stage57 punctuation glyphs distinct");
    }
    check(dk_qol_fb_text_width("MAP", 1) == 11 &&
          dk_qol_fb_text_width("", 1) == 0 &&
          dk_qol_fb_text_width(NULL, 1) == 0,
          "text width helper");

    /* ---- status formatting ---- */
    check(dk_qol_percent(50, 100) == 50 &&
          dk_qol_percent(0, 100) == 0 &&
          dk_qol_percent(150, 100) == 100 &&
          dk_qol_percent(-5, 100) == 0 &&
          dk_qol_percent(10, 0) == 0,
          "percent clamps");
    n = dk_qol_format_hp(buf, sizeof(buf), 42, 100);
    check(n == (int)strlen("HP 42/100") &&
          strcmp(buf, "HP 42/100") == 0, "format HP");
    n = dk_qol_format_mp(buf, sizeof(buf), 7, 24);
    check(strcmp(buf, "MP 7/24") == 0 && n == 7, "format MP");
    (void)dk_qol_format_xp(buf, sizeof(buf), 325525u, 0u);
    check(strcmp(buf, "XP 325,525") == 0,
          "format XP with separators, no next");
    (void)dk_qol_format_xp(buf, sizeof(buf), 216u, 510u);
    check(strcmp(buf, "XP 216/510") == 0, "format XP with next");
    (void)dk_qol_format_xp(buf, sizeof(buf), 1000000u, 253505u);
    check(strcmp(buf, "XP 1,000,000/253,505") == 0,
          "format XP millions grouping");
    {
        char small[6];

        n = dk_qol_format_hp(small, sizeof(small), 42, 100);
        check(n == 9 && strcmp(small, "HP 42") == 0,
              "truncation is clean, returns needed length");
        n = dk_qol_format_hp(NULL, 0, 42, 100);
        check(n == 9, "NULL/0 sizing call");
    }

    {
        dk_qol_member_t party[2];
        dk_qol_enemy_t enemy;

        memset(party, 0, sizeof(party));
        strcpy(party[0].name, "MALIKA");
        party[0].level = 15;
        party[0].hp_cur = 210;
        party[0].hp_max = 210;
        party[0].mp_cur = 90;
        party[0].mp_max = 110;
        party[0].xp = 325525u;
        party[0].xp_next = 0u;
        party[0].alive = 1;
        strcpy(party[1].name, "WILLOW");
        party[1].level = 1;
        party[1].hp_cur = 0;
        party[1].hp_max = 30;
        party[1].mp_cur = 24;
        party[1].mp_max = 24;
        party[1].xp = 216u;
        party[1].xp_next = 610u;
        party[1].alive = 0;

        (void)dk_qol_format_member(buf, sizeof(buf), &party[0]);
        check(strcmp(buf,
                     "MALIKA L15 HP 210/210 MP 90/110 "
                     "XP 325,525") == 0,
              "format member line");
        (void)dk_qol_format_party(buf, sizeof(buf), party, 2);
        check(strstr(buf, "MALIKA L15") == buf &&
              strstr(buf, "\nWILLOW L1 HP 0/30 MP 24/24 "
                          "XP 216/610 DEAD") != NULL,
              "format party overview, dead marked");
        check(dk_qol_format_party(buf, sizeof(buf), party, 0) == 0 &&
              buf[0] == '\0' &&
              dk_qol_format_member(buf, sizeof(buf), NULL) == 0,
              "empty party / NULL member format empty");

        memset(&enemy, 0, sizeof(enemy));
        strcpy(enemy.name, "GOBLIN");
        enemy.hp_cur = 30;
        enemy.hp_max = 50;
        (void)dk_qol_format_enemy(buf, sizeof(buf), &enemy);
        check(strcmp(buf, "GOBLIN HP 30/50 (60%)") == 0,
              "format enemy hover with percent");
        enemy.hp_max = 0;
        (void)dk_qol_format_enemy(buf, sizeof(buf), &enemy);
        check(strcmp(buf, "GOBLIN HP 30") == 0,
              "format enemy hover, unknown max");
        enemy.name[0] = '\0';
        (void)dk_qol_format_enemy(buf, sizeof(buf), &enemy);
        check(strcmp(buf, "HP 30") == 0,
              "format enemy hover, no name");

        /* ---- status drawing ---- */
        memset(fb, 0xAA, sizeof(fb));
        dk_qol_status_draw_party(fb, FB_W, FB_H, party, 2, 10, 10);
        check(fb_count_colour(0xAA) < FB_W * FB_H &&
              fb_count_colour(dk_qol_status_default_palette()
                                  .hp_bar) > 0 &&
              fb_count_colour(dk_qol_status_default_palette()
                                  .mp_bar) > 0,
              "party overview panel + bars drawn");
        /* Close hint footer inside the panel (2 members at
         * y=10: panel height 84, hint rows 85..89). */
        {
            int x, y, hint_px = 0;
            uint8_t text_col =
                dk_qol_status_default_palette().text;
            for (y = 84; y < 93; y++)
                for (x = 16; x < 90; x++)
                    if (fb[y * FB_W + x] == text_col) hint_px++;
            check(hint_px > 10, "party overview close hint drawn");
        }
        memset(fb, 0xAA, sizeof(fb));
        dk_qol_status_draw_party(fb, FB_W, FB_H, party, 0, 10, 10);
        dk_qol_status_draw_party(fb, FB_W, FB_H, NULL, 2, 10, 10);
        check(fb_count_colour(0xAA) == FB_W * FB_H,
              "empty party draws nothing");

        strcpy(enemy.name, "GOBLIN");
        enemy.hp_cur = 30;
        enemy.hp_max = 50;
        memset(fb, 0xAA, sizeof(fb));
        /* Hover at the far corner must clamp inside, not overflow. */
        dk_qol_status_draw_enemy_hover(fb, FB_W, FB_H, &enemy,
                                       FB_W - 2, FB_H - 2);
        check(fb_count_colour(0xAA) < FB_W * FB_H &&
              fb[(FB_H - 1) * FB_W + (FB_W - 1)] != 0xAA,
              "enemy hover clamped at corner");
        dk_qol_status_draw_enemy_hover(fb, FB_W, FB_H, NULL, 0, 0);
        dk_qol_status_draw_enemy_hover(NULL, FB_W, FB_H, &enemy,
                                       0, 0);
        check(1, "NULL hover calls survive");
    }

    /* Atomic sidecar (no.tmp left, overwrite ok),
     * framebuffer overflow clamps, corrupt party tile. */
    {
        const char *path = "test_qol_map_atomic.bin";
        FILE *probe;
        remove(path);
        remove("test_qol_map_atomic.bin.tmp");
        dk_qol_map_init(&map);
        (void)dk_qol_map_mark_tile(&map, 1, 1);
        check(dk_qol_map_save_file(&map, path) == 0,
              "stage41 atomic sidecar save");
        probe = fopen("test_qol_map_atomic.bin.tmp", "rb");
        check(probe == NULL, "stage41 no sidecar tmp left");
        if (probe) fclose(probe);
        (void)dk_qol_map_mark_tile(&map, 2, 2);
        check(dk_qol_map_save_file(&map, path) == 0,
              "stage41 atomic sidecar overwrite");
        dk_qol_map_init(&map);
        check(dk_qol_map_load_file(&map, path) == 0 &&
                  dk_qol_map_visited_count(&map) == 2,
              "stage41 atomic sidecar reloads newest");
        remove(path);
        memset(fb, 0xAA, sizeof(fb));
        dk_qol_fb_rect(fb, FB_W, FB_H, INT_MAX - 1, INT_MAX - 1,
                       INT_MAX, INT_MAX, 7);
        dk_qol_fb_frame(fb, FB_W, FB_H, INT_MAX - 1, 0,
                        INT_MAX, INT_MAX, 7);
        /* Far edge at INT_MAX + 1: forming y + h (or x + w)
         * in int overflowed before the -1. */
        dk_qol_fb_frame(fb, FB_W, FB_H, 0, INT_MAX, 10, 2, 7);
        dk_qol_fb_frame(fb, FB_W, FB_H, INT_MAX, 0, 2, 10, 7);
        dk_qol_fb_text(fb, FB_W, FB_H, INT_MAX - 1, INT_MAX - 1,
                       "HELLO", 7, INT_MAX);
        check(fb_count_colour(0xAA) == FB_W * FB_H,
              "stage41 fb overflow draws nothing off-screen");
        check(dk_qol_fb_text_width("HELLO", INT_MAX) > 0,
              "stage41 text width scale clamped");
        map.have_position = 1;
        map.party_tile_x = INT_MAX;
        map.party_tile_y = INT_MIN;
        dk_qol_map_draw_overlay(&map, fb, FB_W, FB_H);
        check(1, "stage41 corrupt party tile draw survives");
    }
    /* Frame far edges beyond coordinate 100000 are drawn
     * when the framebuffer really is that large. */
    {
        int w = 200020, h = 12;
        uint8_t *big = calloc((size_t)w * (size_t)h, 1);
        check(big != NULL, "large framebuffer allocated");
        if (big) {
            dk_qol_fb_frame(big, w, h, 200000, 2, 6, 6, 9);
            check(big[5 * w + 200005] == 9,
                  "frame right edge beyond 100000 drawn");
            free(big);
        }
        w = 12; h = 200020;
        big = calloc((size_t)w * (size_t)h, 1);
        check(big != NULL, "tall framebuffer allocated");
        if (big) {
            dk_qol_fb_frame(big, w, h, 2, 200000, 6, 6, 9);
            check(big[200005 * w + 4] == 9,
                  "frame bottom edge beyond 100000 drawn");
            free(big);
        }
    }
    /* Palette-stable overlay colours: drawing on the
     * real platform framebuffer remaps GAME.7AL overlay
     * indices onto the reserved fixed-RGB indices; a
     * caller's own buffer keeps the given index, and an
     * unknown (custom) colour passes through either way. */
    {
        uint8_t *pfb = drak_framebuffer();
        check(pfb != NULL, "overlay remap: platform fb exists");
        if (pfb) {
            dk_qol_fb_rect(pfb, FB_W, FB_H, 0, 0, 4, 4, 16);
            dk_qol_fb_rect(pfb, FB_W, FB_H, 8, 0, 4, 4, 100);
            dk_qol_fb_rect(pfb, FB_W, FB_H, 16, 0, 4, 4, 15);
            check(pfb[0] == DRAK_OVERLAY_WHITE &&
                      pfb[8] == DRAK_OVERLAY_YELLOW &&
                      pfb[16] == 15,
                  "overlay remap: platform fb uses reserved "
                  "indices, custom colour unchanged");
        }
        memset(fb, 0, sizeof(fb));
        dk_qol_fb_rect(fb, FB_W, FB_H, 0, 0, 4, 4, 16);
        check(fb[0] == 16,
              "overlay remap: own buffer keeps given index");
    }
    printf("test_qol_map: %d passed, %d failed\n",
           checks_passed, checks_failed);
    return checks_failed == 0 ? 0 : 1;
}
