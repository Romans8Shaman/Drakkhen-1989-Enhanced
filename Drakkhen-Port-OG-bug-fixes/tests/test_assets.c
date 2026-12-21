/* test_assets.c -- verify the asset loaders against the real game files.
 *
 * Usage: test_assets [game_dir]
 * Default comes from the build (DRAKKHEN_DEFAULT_GAME_DIR).
 * Exits 0 if every check passes.
 *
 * Checks:
 *   GAME.7AL: 768 bytes -> 256 palette entries, entry 0 black,
 *     entries 1 and 4 match their known 6-bit values scaled << 2.
 *   0.7XT: 96 entries; entry 0 decodes to "Hello stranger!",
 *     entry 94 (0x5E) to "Come back later.", entry 95 to
 *     "Riches cannot win your head."; out-of-range entries are NULL.
 *   1.7XT / 2.7XT: 16 / 32 entries.
 *   SPOC_VGA.6C0: the text font loads (614 bytes, blob 2 of the
 *     decoded file); 'H' is 4 px wide with rows "#..#" / "####",
 *     'A' is 4 px wide, space is 0 px wide.
 */

#include "drakkhen/assets.h"
#include "drakkhen/bpe.h"
#include "drakkhen/platform.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Build-time default paths come from the generated
 * drakkhen_paths.h (see root CMakeLists.txt); the fallback
 * below keeps manual compiles working. */
#if defined(__has_include)
# if __has_include("drakkhen_paths.h")
#  include "drakkhen_paths.h"
# endif
#endif
#ifndef DRAKKHEN_DEFAULT_GAME_DIR
#define DRAKKHEN_DEFAULT_GAME_DIR "."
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
static void DK_CHECK_FMT check(bool ok, const char *fmt, ...) {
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

static void check_palette(const char *game_dir) {
    char path[1024];
    snprintf(path, sizeof(path), "%s/GAME.7AL", game_dir);
    drak_color pal[256];
    memset(pal, 0xAA, sizeof(pal));
    bool loaded = dk_load_palette_al(path, pal);
    check(loaded, "palette: GAME.7AL loads");
    if (!loaded)
        return;
    check(pal[0].r == 0 && pal[0].g == 0 && pal[0].b == 0,
          "palette: entry 0 is black");
    /* Known 6-bit values from the file, scaled by bit
     * replication (v << 2) | (v >> 4), as DOSBox expands DAC
     * values. */
    check(pal[1].r == 195 && pal[1].g == 227 && pal[1].b == 227,
          "palette: entry 1 is (195, 227, 227)");
    check(pal[4].r == 0 && pal[4].g == 65 && pal[4].b == 227,
          "palette: entry 4 is (0, 65, 227)");
    /* A missing file must fail cleanly. */
    check(!dk_load_palette_al("no-such-file.7AL", pal),
          "palette: missing file returns false");
}

static void check_xt(const char *game_dir, const char *file,
                     int expected_entries) {
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", game_dir, file);
    dk_xt_t xt;
    memset(&xt, 0, sizeof(xt));
    check(dk_xt_load(path, &xt), "%s: loads", file);
    if (!xt.data)
        return;
    check(xt.entry_count == expected_entries,
          "%s: %d entries (expected %d)", file, xt.entry_count,
          expected_entries);
    check(dk_xt_entry(&xt, -1) == NULL &&
              dk_xt_entry(&xt, expected_entries) == NULL,
          "%s: out-of-range entries are NULL", file);
    dk_xt_free(&xt);
}

static void check_xt_text(const char *game_dir) {
    char path[1024];
    snprintf(path, sizeof(path), "%s/0.7XT", game_dir);
    dk_xt_t xt;
    memset(&xt, 0, sizeof(xt));
    if (!dk_xt_load(path, &xt)) {
        check(false, "0.7XT: loads for text checks");
        return;
    }
    const char *e0 = dk_xt_entry(&xt, 0);
    check(e0 && strcmp(e0, "Hello stranger!") == 0,
          "0.7XT: entry 0 is \"Hello stranger!\"");
    check(dk_xt_entry_line_count(&xt, 0) == 6,
          "0.7XT: entry 0 has 6 lines");
    const char *e94 = dk_xt_entry(&xt, 94);
    check(e94 && strcmp(e94, "Come back later.") == 0,
          "0.7XT: entry 94 (0x5E) is \"Come back later.\"");
    const char *e95 = dk_xt_entry(&xt, 95);
    check(e95 && strcmp(e95, "Riches cannot win your head.") == 0,
          "0.7XT: entry 95 is \"Riches cannot win your head.\"");
    /* Credits regression: 1055:12b9 reads the 100-entry
     * BE offset table, seeks to table[92] (file bytes 0xB8/0xB9),
     * then reads 4000 bytes into the credits buffer; 4960 is
     * buf[1]<<5.  The production buffer is file-static and the
     * sequence ends in a key wait / quit handler, so this asserts
     * the seek arithmetic and resulting header on the real file
     * image; the live 4966-max regression is the drive capture. */
    {
        size_t off = 0;
        if (xt.len >= 0xBA)
            off = ((size_t)xt.data[0xB8] << 8) | xt.data[0xB9];
        check(xt.len >= 0xBA && off == 9586 && off < xt.len,
              "credits: table[92] seek offset is 9586 (got %llu)",
              (unsigned long long)off);
        check(off < xt.len && xt.len - off == 1616,
              "credits: 1616 bytes remain from entry 92 (got %llu)",
              (unsigned long long)(off < xt.len ? xt.len - off
                                                 : (size_t)0));
        check(off + 1 < xt.len && xt.data[off + 1] == 40 &&
                  (xt.data[off + 1] << 5) == 1280 &&
                  dk_xt_entry_line_count(&xt, 92) == 40,
              "credits: buf[1]==40, 4960==1280, 40 lines");
    }
    dk_xt_free(&xt);
}

static void check_font(const char *game_dir) {
    char path[1024];
    snprintf(path, sizeof(path), "%s/SPOC_VGA.6C0", game_dir);
    dk_font_t font;
    memset(&font, 0, sizeof(font));
    bool loaded = dk_font_load_spoc(path, &font);
    check(loaded, "font: SPOC_VGA.6C0 loads");
    if (!loaded)
        return;
    check(dk_font_glyph_width(&font, 'H') == 4,
          "font: 'H' is 4 px wide");
    check(dk_font_glyph_width(&font, 'A') == 4,
          "font: 'A' is 4 px wide");
    check(dk_font_glyph_width(&font, ' ') == 0,
          "font: space is 0 px wide");
    check(dk_font_glyph_width(&font, 200) == 0,
          "font: out-of-range char is 0 px wide");
    /* 'H' row 1 is "#..#", row 4 (the crossbar) is "####". */
    check(dk_font_glyph_bit(&font, 'H', 1, 0) &&
              !dk_font_glyph_bit(&font, 'H', 1, 1) &&
              !dk_font_glyph_bit(&font, 'H', 1, 2) &&
              dk_font_glyph_bit(&font, 'H', 1, 3),
          "font: 'H' row 1 is \"#..#\"");
    check(dk_font_glyph_bit(&font, 'H', 4, 0) &&
              dk_font_glyph_bit(&font, 'H', 4, 1) &&
              dk_font_glyph_bit(&font, 'H', 4, 2) &&
              dk_font_glyph_bit(&font, 'H', 4, 3),
          "font: 'H' row 4 is \"####\"");
    /* 'A' row 4 is the crossbar "####". */
    check(dk_font_glyph_bit(&font, 'A', 4, 0) &&
              dk_font_glyph_bit(&font, 'A', 4, 1) &&
              dk_font_glyph_bit(&font, 'A', 4, 2) &&
              dk_font_glyph_bit(&font, 'A', 4, 3),
          "font: 'A' row 4 is \"####\"");
    check(!dk_font_glyph_bit(&font, 'H', 7, 0) &&
              !dk_font_glyph_bit(&font, 'H', 1, 4),
          "font: out-of-range bits read false");
    check(!dk_font_load_spoc("no-such-file.6C0", &font),
          "font: missing file returns false");
    /* Rune-font header (resi entry 3): 'A'..'Y', 5 rows,
     * stride 16, table_end 88, 25 entries of width 5. */
    {
        uint8_t rune[138];
        dk_font_t rf;
        int i;
        memset(rune, 0, sizeof(rune));
        rune[0] = 'A'; rune[1] = 'Y'; rune[2] = 5; rune[3] = 16;
        rune[6] = 0; rune[7] = 88;
        for (i = 0; i < 25; i++) {
            uint16_t e = (uint16_t)((5u << 12) | (unsigned)(i * 5));
            rune[88 + i * 2] = (uint8_t)(e >> 8);
            rune[89 + i * 2] = (uint8_t)e;
        }
        check(dk_font_from_raw(rune, sizeof(rune), &rf),
              "rune font: header parses");
        check(dk_font_glyph_width(&rf, 'L') == 5,
              "rune font: 'L' is 5 px wide");
        check(dk_font_glyph_width(&rf, 'Z') == 0,
              "rune font: 'Z' out of range");
        check(!dk_font_glyph_bit(&rf, 'L', 5, 0),
              "rune font: row 5 out of range");
    }
}

/* Fuzz regression: a.XT entry whose line area has no
 * NUL before the entry end must be rejected at load, so
 * dk_xt_entry never hands out an unterminated string into the
 * file image.  Synthetic file: 1 entry, header_len 2, entry at
 * offset 2 with a 5-byte header and "abc" with no NUL. */
static void check_xt_unterminated(void) {
    static const uint8_t bad[] = {0, 2, 1, 1, 0, 0, 0, 'a', 'b', 'c'};
    static const uint8_t good[] = {0, 2, 1, 1, 0, 0, 0, 'a', 'b', 0};
    const char *path = "drakkhen_test_assets_xt.tmp";
    dk_xt_t xt;
    memset(&xt, 0, sizeof(xt));
    if (!drak_write_file(path, bad, sizeof(bad))) {
        check(false, "xt unterminated: temp file written");
        return;
    }
    check(!dk_xt_load(path, &xt),
          "xt unterminated: load rejected");
    dk_xt_free(&xt);
    memset(&xt, 0, sizeof(xt));
    if (drak_write_file(path, good, sizeof(good)) &&
        dk_xt_load(path, &xt)) {
        const char *e = dk_xt_entry(&xt, 0);
        check(e && strcmp(e, "ab") == 0,
              "xt terminated: entry reads \"ab\"");
    } else {
        check(false, "xt terminated: load accepted");
    }
    dk_xt_free(&xt);
}

/* ------------------------------------------------------------------ */
/* All-assets audit: every container/bare/raw file the
 * production port loads (VGA table + launcher + creator alternate
 * SPOC/palette), decoded from the real files with exact expected
 * lengths, plus destination-bound and corrupt-input checks. */

struct container_case {
    const char *file;
    int chunks;
    const size_t *lens;
};

static const size_t k_gardevga_lens[] = {
    65820, 1616, 14235, 25303, 57533, 13183
};
static const size_t k_pers_lens[] = {
    12198, 12012, 12047, 11809, 11224, 10520, 11560, 11106
};
static const size_t k_game_lens[] = {
    1276, 888, 1970, 10504, 7050, 11815, 5850, 9626, 7180, 11328,
    6282, 68, 68, 68, 68, 68, 68, 5208, 11853, 11310, 10848,
    33443, 33441, 33426, 33416, 33659, 33416, 3266, 2658, 2444,
    2512, 2082, 2064, 47776, 2756
};
static const size_t k_mons_lens[] = {
    14645, 12677, 12791, 13929, 16746, 7963, 12095, 4274, 9690,
    5494, 10416, 7938, 5210, 3932, 3599, 6879, 6013, 4316, 5164,
    6453, 2224, 8505, 2636, 3640, 4499, 4298, 2404, 3392, 2369,
    2651, 3135, 4527, 4252, 800, 1147, 371, 4846, 5540, 9122,
    2132, 9517, 14075, 15548, 13328, 13783, 13725, 17456, 14679,
    15794, 12532, 9643, 7066, 8403, 6829, 1245, 2436, 4309, 3107,
    2338, 438
};
static const size_t k_gameb_lens[] = {
    33418, 29666, 33268, 34114, 31342, 32910
};
static const size_t k_reg_lens[] = { 7297, 6158, 5916, 5108, 3598, 4675 };
static const size_t k_intro_lens[] = { 872, 1122, 4188, 2511, 3722 };
static const size_t k_music_lens[] = {
    1250, 1122, 2020, 1308, 1174, 1304, 1222, 1650, 3844, 2511,
    3844, 3844, 3844, 3844, 2172, 4902, 2915, 4794, 5775, 7118
};
static const size_t k_drakm_lens[] = { 36938, 159904 };
static const size_t k_driver_lens[] = { 3942 };

static const struct container_case k_containers[] = {
    { "GARDEVGA.6C1", 6, k_gardevga_lens },
    { "PERS_VGA.7C1", 8, k_pers_lens },
    { "GAME_VGA.7C1", 35, k_game_lens },
    { "MONS_VGA.8C1", 60, k_mons_lens },
    { "GAMEBVGA.8C1", 6, k_gameb_lens },
    { "REG.7C1", 6, k_reg_lens },
    { "INTRO.6C1", 5, k_intro_lens },
    { "MUSIC.8C1", 20, k_music_lens },
    { "DRAKM.CC1", 2, k_drakm_lens },
    { "DRDRIVER.1C1", 1, k_driver_lens },
};

static void check_containers(const char *game_dir) {
    size_t ci;
    int total = 0;
    for (ci = 0; ci < sizeof(k_containers) / sizeof(k_containers[0]);
         ci++) {
        const struct container_case *cc = &k_containers[ci];
        char path[1024];
        uint8_t *file;
        size_t file_len = 0;
        int count;
        int i;
        int bad = 0;
        snprintf(path, sizeof(path), "%s/%s", game_dir, cc->file);
        file = drak_read_file(path, &file_len);
        check(file != NULL, "%s: reads", cc->file);
        if (!file)
            continue;
        count = bpe_container_chunk_count(file, file_len);
        check(count == cc->chunks, "%s: %d chunks (expected %d)",
              cc->file, count, cc->chunks);
        for (i = 0; i < cc->chunks; i++) {
            size_t len = 0;
            uint8_t *decoded = bpe_container_decode_chunk(
                file, file_len, i, &len, NULL);
            if (!decoded || len != cc->lens[i])
                bad++;
            free(decoded);
            total++;
        }
        check(bad == 0, "%s: all %d chunks decode to expected "
              "lengths", cc->file, cc->chunks);
        /* Out-of-range chunks fail cleanly. */
        {
            size_t len = 0;
            check(bpe_container_decode_chunk(file, file_len,
                                             cc->chunks, &len,
                                             NULL) == NULL &&
                  bpe_container_decode_chunk(file, file_len, -1,
                                             &len, NULL) == NULL,
                  "%s: out-of-range chunk rejected", cc->file);
        }
        free(file);
    }
    check(total == 149, "containers: 149 reachable chunks decoded "
          "(got %d)", total);
    /* Destination bounds the production callers rely on. */
    check(k_pers_lens[0] <= 0x2FDAu,
          "bounds: largest portrait fits its 0x2FDA slice");
    check(k_game_lens[25] <= 0x83D6u,
          "bounds: largest background chunk fits 0x83D6");
    check(k_game_lens[33] <= 50000u,
          "bounds: shop chunk fits its 50000-byte buffer");
    check(k_gameb_lens[3] <= 35000u,
          "bounds: largest interior chunk fits monster heap");
    check(k_mons_lens[46] <= 17500u,
          "bounds: largest monster chunk fits slot-1 room");
    /* Credits regression: chunks 42..45 are MONS_VGA
     * (filename entry 6), not SPOC_VGA (entry 12, a bare file). */
    check(k_mons_lens[42] == 15548 && k_mons_lens[45] == 13725,
          "credits: MONS chunks 42..45 exist");
    {
        char path[1024];
        size_t len = 0;
        snprintf(path, sizeof(path), "%s/SPOC_VGA.6C0", game_dir);
        check(bpe_load_container_chunk(path, 42, &len, NULL) == NULL,
              "credits: SPOC_VGA has no chunk 42 (bare file)");
    }
}

static void check_bare_and_raw(const char *game_dir) {
    static const struct { const char *file; size_t len; } bare[] = {
        { "RESI_VGA.6C0", 40256 }, { "RESI_VGA.2C0", 40256 },
        { "EXTE_VGA.7C0", 13648 }, { "INTE_VGA.7C0", 81424 },
        { "SPOC_VGA.6C0", 56080 }, { "SPOC_VGA.2C0", 56080 },
    };
    static const struct { const char *file; size_t len; } raw[] = {
        { "GAME.7AL", 768 }, { "END.8AL", 768 },
        { "GARDE.6AL", 768 }, { "GAME.6AL", 768 },
        { "GAME.2AL", 768 }, { "GARDE.2AL", 768 },
        { "QUETE.FNT", 614 }, { "DATAEXT.6IN", 1250 },
        { "DATAEXT.2IN", 1250 }, { "0.7XT", 11202 },
        { "1.7XT", 4371 }, { "2.7XT", 4983 },
        { "ACTIV.SAV", 360 }, { "OBJET.SAV", 210 },
        { "PERSO.SAV", 1994 }, { "OBJET.1SR", 210 },
        { "ACTIV.1SR", 360 }, { "CONFIG.TAT", 1526 },
        { "DRK1", 4 }, { "DRK2", 4 }, { "DRK3", 4 },
        { "DRK6", 4 }, { "DRK7", 4 }, { "DRK8", 4 },
    };
    size_t i;
    for (i = 0; i < sizeof(bare) / sizeof(bare[0]); i++) {
        char path[1024];
        size_t len = 0;
        uint8_t *decoded;
        snprintf(path, sizeof(path), "%s/%s", game_dir, bare[i].file);
        decoded = bpe_load_bare_chunk(path, &len, NULL);
        check(decoded != NULL && len == bare[i].len,
              "%s: bare chunk decodes to %llu", bare[i].file,
              (unsigned long long)bare[i].len);
        free(decoded);
    }
    for (i = 0; i < sizeof(raw) / sizeof(raw[0]); i++) {
        char path[1024];
        size_t len = 0;
        uint8_t *data;
        snprintf(path, sizeof(path), "%s/%s", game_dir, raw[i].file);
        data = drak_read_file(path, &len);
        check(data != NULL && len == raw[i].len,
              "%s: raw file is %llu bytes", raw[i].file,
              (unsigned long long)raw[i].len);
        free(data);
    }
}

/* Missing / truncated / corrupt inputs fail cleanly (copies in
 * /tmp; the originals are never modified). */
static void check_corrupt(const char *game_dir) {
    char path[1024];
    uint8_t *file;
    size_t file_len = 0;
    size_t len = 0;
    const char *tmp = "drakkhen_test_assets_corrupt.tmp";

    check(bpe_load_container_chunk("no-such-file.7C1", 0, &len,
                                   NULL) == NULL,
          "corrupt: missing container rejected");
    check(bpe_load_bare_chunk("no-such-file.7C0", &len, NULL) == NULL,
          "corrupt: missing bare file rejected");

    /* Truncated container copy. */
    snprintf(path, sizeof(path), "%s/REG.7C1", game_dir);
    file = drak_read_file(path, &file_len);
    check(file != NULL && file_len > 100, "corrupt: REG copy read");
    if (file) {
        check(drak_write_file(tmp, file, file_len / 2),
              "corrupt: truncated copy written");
        check(bpe_load_container_chunk(tmp, 5, &len, NULL) == NULL,
              "corrupt: truncated container chunk rejected");
        /* Corrupt chunk count. */
        file[0] = 0xFF;
        file[1] = 0xFF;
        check(drak_write_file(tmp, file, file_len),
              "corrupt: bad-count copy written");
        check(bpe_load_container_chunk(tmp, 0, &len, NULL) == NULL,
              "corrupt: absurd chunk count rejected");
        free(file);
        file = NULL;
    }
    /* Truncated bare copy. */
    snprintf(path, sizeof(path), "%s/EXTE_VGA.7C0", game_dir);
    file = drak_read_file(path, &file_len);
    if (file) {
        check(drak_write_file(tmp, file, file_len - 1),
              "corrupt: truncated bare copy written");
        check(bpe_load_bare_chunk(tmp, &len, NULL) == NULL,
              "corrupt: truncated bare chunk rejected");
        free(file);
        file = NULL;
    } else {
        check(false, "corrupt: EXTE copy read");
    }
    /* Truncated palette / XT. */
    {
        drak_color pal[256];
        static const uint8_t short_pal[100] = { 0 };
        dk_xt_t xt;
        memset(&xt, 0, sizeof(xt));
        check(drak_write_file(tmp, short_pal, sizeof(short_pal)) &&
              !dk_load_palette_al(tmp, pal),
              "corrupt: short palette rejected");
        check(!dk_xt_load(tmp, &xt), "corrupt: bogus XT rejected");
        dk_xt_free(&xt);
    }
}


/* Corrupt/hand-built asset structs must fail closed
 * in the accessors, not read outside the image/font array. */
static void check_stage61_corrupt_structs(void) {
    dk_font_t font;
    dk_xt_t xt;
    static uint8_t img[16];
    memset(&font, 0, sizeof(font));
    font.len = 10;
    font.table_end = 60000;
    font.first = 0;
    font.last = 127;
    font.rows = 8;
    font.stride = 48;
    check(dk_font_glyph_width(&font, 'A') == 0,
          "61: corrupt font table_end width 0");
    check(!dk_font_glyph_bit(&font, 'A', 0, 0),
          "61: corrupt font glyph bit false");
    font.len = 65535; /* past the fixed data array */
    font.table_end = 600;
    check(dk_font_glyph_width(&font, 'A') == 0,
          "61: corrupt font len capped at array");
    memset(img, 0, sizeof(img));
    xt.data = img;
    xt.len = sizeof(img);
    xt.entry_count = 100000;
    check(dk_xt_entry(&xt, 99999) == NULL,
          "61: corrupt XT entry_count rejected");
    check(dk_xt_entry_line_count(&xt, 99999) == -1,
          "61: corrupt XT line count rejected");
    /* Mutated-after-load image: entry text with no NUL. */
    img[0] = 0; img[1] = 2; img[2] = 0; img[3] = 2;
    memset(img + 2, 'x', sizeof(img) - 2);
    img[1] = 2;
    xt.entry_count = 1;
    check(dk_xt_entry(&xt, 0) == NULL,
          "61: unterminated XT entry text rejected");
}

int main(int argc, char **argv) {
    if (argc > 2) {
        fprintf(stderr, "usage: %s [game_dir]\n", argv[0]);
        return 2;
    }
    const char *game_dir =
        argc > 1 ? argv[1] : DRAKKHEN_DEFAULT_GAME_DIR;

    printf("Asset loader test\n");
    printf("  game dir: %s\n", game_dir);

    check_palette(game_dir);
    check_xt(game_dir, "0.7XT", 96);
    check_xt(game_dir, "1.7XT", 16);
    check_xt(game_dir, "2.7XT", 32);
    check_xt_text(game_dir);
    check_xt_unterminated();
    check_font(game_dir);
    check_containers(game_dir);
    check_bare_and_raw(game_dir);
    check_corrupt(game_dir);
    check_stage61_corrupt_structs();

    printf("%s: %d check(s), %d failure(s)\n",
           g_failures == 0 ? "ALL TESTS PASSED" : "TESTS FAILED",
           g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
