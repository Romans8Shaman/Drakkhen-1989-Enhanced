/* harness.c -- "hello world" harness for the Drakkhen port scaffold.
 *
 * Proves the pipeline works end to end:
 *   1. opens a 320x200 window (scaled 3x) through the platform layer,
 *   2. loads DRAKM.CC1 (path from argv[1], else the game dir),
 *   3. decodes chunk 1 (engine, 159,904 bytes) and chunk 0 (creator,
 *      36,938 bytes in the known release) with the C BPE decoder
 *      and verifies both start with "MZ"; a different decoded
 *      size is reported as a possible variant release, not a
 *      failure (the launcher accepts those with a warning),
 *   4. draws a test pattern into the framebuffer (a palette gradient
 *      plus two bars whose lengths encode the decoded chunk sizes,
 *      green if the checks passed, red if any failed),
 *   5. presents it, waits for a key press, a mouse click, window close,
 *      or ~2 seconds, then exits 0 (1 if any check failed).
 *
 * Usage: harness [path/to/DRAKM.CC1]
 */

#include "drakkhen/bpe.h"
#include "drakkhen/platform.h"

#include <stdbool.h>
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

#define EXPECTED_ENGINE_SIZE 159904u
#define EXPECTED_CREATOR_SIZE 36938u

/* Palette indices used by the test pattern. */
#define PAL_BLACK 0
#define PAL_WHITE 1
#define PAL_GREEN 2
#define PAL_RED 3
#define PAL_GRADIENT 16 /* gradient runs 16..255 */

static void fill_rect(uint8_t *fb, int x, int y, int w, int h, uint8_t color) {
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > DRAK_VIDEO_W) w = DRAK_VIDEO_W - x;
    if (y + h > DRAK_VIDEO_H) h = DRAK_VIDEO_H - y;
    if (w <= 0 || h <= 0)
        return;
    for (int row = 0; row < h; row++)
        memset(fb + (y + row) * DRAK_VIDEO_W + x, color, (size_t)w);
}

static void draw_test_pattern(bool ok, size_t engine_size,
                              size_t creator_size) {
    uint8_t *fb = drak_framebuffer();

    /* Palette: black, white, green, red, then a blue-to-cyan gradient. */
    drak_color pal[256];
    memset(pal, 0, sizeof(pal));
    pal[PAL_BLACK] = (drak_color){ 0, 0, 0 };
    pal[PAL_WHITE] = (drak_color){ 255, 255, 255 };
    pal[PAL_GREEN] = (drak_color){ 0, 220, 0 };
    pal[PAL_RED] = (drak_color){ 220, 0, 0 };
    for (int i = PAL_GRADIENT; i < 256; i++) {
        int t = i - PAL_GRADIENT; /* 0..239 */
        pal[i].r = (uint8_t)(t / 4);
        pal[i].g = (uint8_t)(t / 2);
        pal[i].b = (uint8_t)(64 + t / 2);
    }
    drak_set_palette(pal, 0, 256);

    /* Background: vertical gradient bands. */
    for (int x = 0; x < DRAK_VIDEO_W; x++) {
        uint8_t c = (uint8_t)(PAL_GRADIENT +
                              (x * (255 - PAL_GRADIENT)) / DRAK_VIDEO_W);
        for (int y = 0; y < DRAK_VIDEO_H; y++)
            fb[y * DRAK_VIDEO_W + x] = c;
    }

    /* Two bars encoding the decoded sizes, scaled to the engine size. */
    uint8_t bar = ok ? PAL_GREEN : PAL_RED;
    /* Clamp before scaling: size * 280 overflowed size_t on
     * 32-bit builds for a chunk decoding past ~15 MB. */
    int engine_w = engine_size >= EXPECTED_ENGINE_SIZE ? 280
        : (int)((engine_size * 280u) / EXPECTED_ENGINE_SIZE);
    int creator_w = creator_size >= EXPECTED_ENGINE_SIZE ? 280
        : (int)((creator_size * 280u) / EXPECTED_ENGINE_SIZE);
    fill_rect(fb, 20, 60, engine_w, 24, bar);
    fill_rect(fb, 20, 100, creator_w, 24, bar);
    /* White frames around the bars. */
    fill_rect(fb, 20, 60, 280, 1, PAL_WHITE);
    fill_rect(fb, 20, 83, 280, 1, PAL_WHITE);
    fill_rect(fb, 20, 100, 280, 1, PAL_WHITE);
    fill_rect(fb, 20, 123, 280, 1, PAL_WHITE);
    /* Status block: green/red square, top left. */
    fill_rect(fb, 20, 20, 24, 24, bar);
}

int main(int argc, char **argv) {
    drak_utf8_argv(&argc, &argv); /* UTF-8 paths */
    char default_path[DRAK_PATH_MAX];
    const char *cc1_path = NULL;

    if (argc > 2 ||
        (argc == 2 && argv[1][0] == '-' && argv[1][1] != '\0' &&
         strcmp(argv[1], "--help") != 0 &&
         strcmp(argv[1], "-h") != 0)) {
        /* Extra or unknown arguments used to be silently
         * ignored, so a mistyped invocation still reported
         * PASS for a file the user did not name.  A path
         * beginning with a dash must be spelled with a
         * directory prefix (e.g. ./-file). */
        fprintf(stderr, "Usage: %s [path/to/DRAKM.CC1]\n", argv[0]);
        return 2;
    }
    if (argc == 2 &&
        (strcmp(argv[1], "--help") == 0 ||
         strcmp(argv[1], "-h") == 0)) {
        printf("Usage: %s [path/to/DRAKM.CC1]\n", argv[0]);
        return 0;
    }
    if (argc > 1) {
        cc1_path = argv[1];
    } else {
        int wrote = snprintf(default_path, sizeof(default_path),
                             "%s/DRAKM.CC1",
                             DRAKKHEN_DEFAULT_GAME_DIR);
        if (wrote < 0 || (size_t)wrote >= sizeof(default_path)) {
            fprintf(stderr, "FATAL: game-dir path too long\n");
            return 1;
        }
        /* A lowercase/mixed-case extraction resolves through
         * the central case-insensitive reader in bpe.c/files.c. */
        cc1_path = default_path;
    }

    printf("Drakkhen port harness\n");
    if (drak_platform_init("Drakkhen -- port harness", 3) != 0) {
        fprintf(stderr, "FATAL: platform init failed\n");
        return 1;
    }
    printf("platform: %s\n", drak_platform_name());
    printf("loading: %s\n", cc1_path);

    bool ok = true;

    /* Chunk 1: the game engine. */
    size_t engine_len = 0;
    int engine_blocks = 0;
    uint8_t *engine = bpe_load_container_chunk(cc1_path, 1,
                                               &engine_len, &engine_blocks);
    if (!engine) {
        printf("chunk 1 (engine): DECODE FAILED: %s\n", bpe_error());
        ok = false;
    } else {
        bool mz = engine_len >= 2 && engine[0] == 'M' && engine[1] == 'Z';
        bool size_ok = engine_len == EXPECTED_ENGINE_SIZE;
        printf("chunk 1 (engine): %llu bytes in %d blocks, MZ=%s, size %s "
               "(known release %u)\n",
               (unsigned long long)engine_len, engine_blocks,
               mz ? "yes" : "NO",
               size_ok ? "OK" : "DIFFERENT (variant release?)",
               EXPECTED_ENGINE_SIZE);
        /* A different size alone is not a failure (the launcher
         * accepts structurally sound variant images with a
         * warning); no MZ magic is. */
        if (!mz)
            ok = false;
    }

    /* Chunk 0: the character creator. */
    size_t creator_len = 0;
    int creator_blocks = 0;
    uint8_t *creator = bpe_load_container_chunk(cc1_path, 0,
                                                &creator_len, &creator_blocks);
    if (!creator) {
        printf("chunk 0 (creator): DECODE FAILED: %s\n", bpe_error());
        ok = false;
    } else {
        bool mz = creator_len >= 2 && creator[0] == 'M' && creator[1] == 'Z';
        bool size_ok = creator_len == EXPECTED_CREATOR_SIZE;
        printf("chunk 0 (creator): %llu bytes in %d blocks, MZ=%s, size %s "
               "(known release %u)\n",
               (unsigned long long)creator_len, creator_blocks,
               mz ? "yes" : "NO",
               size_ok ? "OK" : "DIFFERENT (variant release?)",
               EXPECTED_CREATOR_SIZE);
        if (!mz)
            ok = false;
    }

    printf("verification: %s\n", ok ? "PASS" : "FAIL");

    draw_test_pattern(ok, engine_len, creator_len);
    drak_present();
    printf("test pattern presented; waiting for a key press, click, "
           "or 2 seconds...\n");

    /* Wait for input or ~2 seconds. */
    uint32_t deadline = drak_ticks_ms() + 2000;
    bool done = false;
    while (!done) {
        drak_event ev;
        while (drak_poll_event(&ev)) {
            if (ev.type == DRAK_EVENT_QUIT ||
                ev.type == DRAK_EVENT_KEY_DOWN ||
                (ev.type == DRAK_EVENT_MOUSE_BUTTON && ev.mouse_pressed)) {
                done = true;
                break;
            }
        }
        if ((int32_t)(drak_ticks_ms() - deadline) >= 0)
            done = true;
        if (!done)
            drak_sleep_ms(10);
    }

    free(engine);
    free(creator);
    drak_platform_shutdown();
    printf("harness exiting %d\n", ok ? 0 : 1);
    return ok ? 0 : 1;
}
