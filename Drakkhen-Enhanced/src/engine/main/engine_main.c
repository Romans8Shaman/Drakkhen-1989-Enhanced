/* engine_main.c -- the `drakkhen` executable: launcher + engine entry.
 *
 * Usage:
 *   drakkhen --game-dir DIR [--out-dir DIR] [--headless] [--frames N]
 *            [--load-save PATH] [--save-out PATH] [--creator] [--speaker]
 *
 *   --game-dir DIR original Drakkhen game files (required)
 *   --out-dir DIR creator save directory (default: the game dir;
 *                    engine saves use --save-out / the game dir)
 *   --headless deterministic bounded run: skip the launcher
 *                    menu, dummy SDL drivers, scripted Return taps
 *                    leave the original's input waits.
 *                    Requires --frames N.
 *   --frames N run N counted frames (1..1000000), then shut
 *                    down.  Without --headless this is a bounded
 *                    interactive run (no scripted input).
 *   --load-save PATH load a PERSO.SAV and resume from it
 *   --save-out PATH write the state out as a PERSO.SAV on shutdown
 *                    (not written if a headless run is incomplete)
 *   --creator run the character creator instead of the engine
 *                    (the launcher's F1 path; conflicts with the
 *                    engine-only options above)
 *   --speaker force the PC-speaker driver ('MB') instead of AdLib
 *
 * Launcher flow (from decompiled/DRAKKHEN_COM.c and the QoL
 * launcher notes):
 *   - entry: FUN_0000_1bf5 (init) + FUN_0000_1193 (CONFIG.TAT read).
 *     The 1193 reads CONFIG.TAT (1526 bytes) whole; the word at
 *     +0x0A is the chosen video card (0xFFFF = ask, 4 = VGA), and
 *     the record it selects pairs a driver with an executable --
 *     for VGA, drdriver.6c1 + DRAKM.cc1.
 *   - menu loop: FUN_0000_10a5 draws the menu, FUN_0000_15c2 reads
 *     F1..F5 (0..4), dispatch is 0 Creation, 1 Game (both launch
 *     via FUN_0000_1281, which EXECs the selected chunk and
 *     RETURNS TO THE MENU when it exits), 2 Select video card
 *     (FUN_0000_10f1), 3 Joystick calibration (FUN_0000_1654),
 *     4 Return to DOS.
 *   - launch (1281): BPE-decompress the driver + engine/creator,
 *     verify the MZ magic and sizes, then jump into it.
 *
 * Port: the video card is pinned to VGA (the port is always
 * 320x200 VGA; the other cards' executables/assets are not
 * supported); joystick calibration runs the original's
 * three-position flow (session-only, no file).  The
 * menu is a text menu on the
 * console in the original's order (headless mode skips it);
 * Creation/Game return to it afterwards, as the original did,
 * unless a bounded/one-shot option (--frames/--load-save/
 * --save-out/--creator) was given.  The BPE decompress is a
 * verification step (the engine loads its files from the game dir
 * at runtime); the "jump into the engine" is a call to 182f (or,
 * for a loaded save, the resume path: 0f1e + 1205 + run_frames).
 *
 * Exit codes: 0 success (a headless run completed all N frames),
 * 1 user abort (quit from the menu / creator abort), 2 usage
 * error, 3 runtime failure (missing game files, bad BPE, no
 * DGROUP, or a headless run that ended before N frames --
 * including the input-wait watchdog abort, see main.h).
 */

#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "drakkhen/bpe.h"
#include "drakkhen/creator.h"
#include "drakkhen/platform.h"
#include "drakkhen/rng.h"
#include "engine_state.h"
#include "helpers/helpers.h"
#include "launcher_calibration.h"
#include "main.h"

/* Known decoded sizes (verified against the Steam copy):
 * DRAKM.CC1 chunk 1 is the engine (159,904 bytes), chunk 0 is the
 * character creator (36,938 bytes); DRDRIVER.6C1 chunk 0 is the
 * VGA record's driver (3,942 bytes; the.1C1/.2C1 copies shipped
 * alongside are byte-identical, but.6C1 is the one CONFIG.TAT
 * pairs with DRAKM --).  The executables start with the
 * MZ magic; the driver is a raw.COM-style binary.
 *
 * These sizes are the KNOWN release, not a hard requirement.
 * Evidence for relaxing the old exact-size gate: the creator
 * and driver images are decoded, checked and freed -- never
 * executed or read again (creator tables and the sound driver
 * are compiled into the port) -- and from the engine image
 * only the DGROUP slice is copied out, bounds-checked in
 * dk_engine_load_dgroup_mem.  So a different release whose
 * images are structurally sound (self-consistent MZ header,
 * DGROUP slice present) is accepted with a warning instead of
 * being refused outright; the warning matters because the
 * DGROUP offset and the compiled-in tables come from the
 * known release, so a genuinely different build may still
 * misbehave.  Truncated or structurally impossible images are
 * still rejected.  The original launcher EXECed whatever it
 * decoded with no size check at all. */
#define DK_KNOWN_ENGINE_LEN 159904u
#define DK_KNOWN_CREATOR_LEN 36938u
#define DK_KNOWN_DRIVER_LEN 3942u
/* Engine DGROUP slice (see dk_engine_load_dgroup_mem): 0x4960
 * bytes at image offset 0x1FD40, after the MZ header.  In the
 * known release the slice ends exactly at end-of-file. */
#define DK_ENGINE_DGROUP_IMG_OFF 0x1FD40u
#define DK_ENGINE_DGROUP_LEN 0x4960u
/* Upper bound for --frames: a scripted run must be finite and
 * the frame counter/cap arithmetic is int-based. */
#define DK_MAX_FRAMES 1000000

static void usage(const char *prog)
{
    fprintf(stderr,
            "Usage: %s --game-dir DIR [--out-dir DIR] [--headless] "
            "[--frames N]\n"
            "            [--load-save PATH] [--save-out PATH] "
            "[--creator] [--speaker]\n"
            "  --game-dir DIR   original Drakkhen game files\n"
            "  --out-dir DIR    creator save directory "
            "(default: the game dir)\n"
            "  --headless       bounded deterministic run "
            "(requires --frames)\n"
            "  --frames N       run N frames (1..1000000), "
            "then shut down\n"
            "  --load-save PATH load a PERSO.SAV and resume from it\n"
            "  --save-out PATH  write a PERSO.SAV on shutdown\n"
            "  --creator        run the character creator (F1)\n"
            "  --speaker        force the PC-speaker driver\n"
            "Exit codes: 0 success, 1 user abort, 2 usage, "
            "3 runtime failure\n"
            "            (incl. a headless run ending before "
            "N frames).\n",
            prog);
}

/* Value for an option that takes one: the next argv token, or
 * NULL (with a named error) when it is missing or is another
 * option.  Paths beginning with "--" must be spelled with a
 * directory prefix (e.g. ./--save). */
static const char *option_value(int argc, char **argv, int *i,
                                const char *opt)
{
    if (*i + 1 >= argc || argv[*i + 1][0] == '\0' ||
        strncmp(argv[*i + 1], "--", 2) == 0) {
        fprintf(stderr, "drakkhen: %s requires a value\n", opt);
        return NULL;
    }
    return argv[++*i];
}

/* Strict --frames parse: decimal digits only, 1..DK_MAX_FRAMES.
 * (atoi silently turned garbage/negative into 0 = unbounded,
 * which made `--headless --frames abc` hang forever.) */
static int parse_frames(const char *s, int *out)
{
    long v = 0;
    const char *p;
    if (!s || !*s)
        return -1;
    for (p = s; *p; p++) {
        if (*p < '0' || *p > '9')
            return -1;
        v = v * 10 + (*p - '0');
        if (v > DK_MAX_FRAMES)
            return -1;
    }
    if (v < 1)
        return -1;
    *out = (int)v;
    return 0;
}

/* Headless watchdog abort (see main.h): unwind to main()'s
 * setjmp so the incomplete run is reported with exit 3 and
 * --save-out is not written. */
static void headless_abort(void *ctx)
{
    longjmp(*(jmp_buf *)ctx, 1);
}

/* Join `dir` + "/" + `name` into `out` (size `out_size`).
 * Returns 0, or -1 when the result would be truncated (a
 * truncated path could silently open the wrong file). */
static int join_path(char *out, size_t out_size, const char *dir,
                     const char *name)
{
    size_t n;
    int wrote;
    if (!dir || dir[0] == '\0' || !name || name[0] == '\0')
        return -1;
    n = strlen(dir);
    if (dir[n - 1] == '/'
#ifdef _WIN32
        || dir[n - 1] == '\\'
#endif
        )
        wrote = snprintf(out, out_size, "%s%s", dir, name);
    else
        wrote = snprintf(out, out_size, "%s/%s", dir, name);
    return (wrote < 0 || (size_t)wrote >= out_size) ? -1 : 0;
}

/* Read a game file; drak_read_file resolves the basename
 * case-insensitively (exact, UPPER, lower, unique mixed case
 * -- files.c), so a lowercase or mixed-case extraction loads
 * at startup exactly as it does in the engine.  Returns NULL
 * on failure; *path_out receives the joined path tried, for
 * diagnostics. */
static uint8_t *read_game_file_case(const char *game_dir,
                                    const char *name, size_t *len_out,
                                    char *path_out, size_t path_size)
{
    if (path_size > 0)
        path_out[0] = '\0';
    if (!name || name[0] == '\0')
        return NULL;
    if (join_path(path_out, path_size, game_dir, name) != 0)
        return NULL;
    return drak_read_file(path_out, len_out);
}

/* Case-insensitive byte search (a bounded memmem -- memmem is a
 * GNU extension, not C11).  CONFIG.TAT mixes cases in its file
 * names ("drdriver.6c1", "DRAKM.cc1"). */
static const uint8_t *find_bytes_ci(const uint8_t *data, size_t len,
                                    const char *needle)
{
    size_t i, j, needle_len = strlen(needle);
    if (needle_len == 0 || len < needle_len)
        return NULL;
    for (i = 0; i + needle_len <= len; i++) {
        for (j = 0; j < needle_len; j++) {
            uint8_t a = data[i + j];
            uint8_t b = (uint8_t)needle[j];
            if (a >= 'A' && a <= 'Z')
                a = (uint8_t)(a - 'A' + 'a');
            if (b >= 'A' && b <= 'Z')
                b = (uint8_t)(b - 'A' + 'a');
            if (a != b)
                break;
        }
        if (j == needle_len)
            return data + i;
    }
    return NULL;
}

/* Read CONFIG.TAT (the launcher's 1193 step).  Returns 0 when the
 * file exists, is the expected 1526 bytes, and names the VGA
 * record's driver/engine (drdriver.6c1 / DRAKM.cc1 --:
 * this used to look for "DRAKC", the CGA executable); -1
 * otherwise (a warning, not fatal -- the engine reads its files
 * by name from the DGROUP filename table, not from CONFIG.TAT).
 * The chosen-card word at +0x0A (0xFFFF = ask, 4 = VGA) is
 * reported when it selects a non-VGA card, which the port
 * ignores: VGA is pinned. */
static int read_config(const char *game_dir)
{
    char path[DRAK_PATH_MAX];
    uint8_t *data;
    size_t len = 0;
    int ok = -1;

    data = read_game_file_case(game_dir, "CONFIG.TAT", &len, path,
                               sizeof(path));
    if (!data) {
        fprintf(stderr, "drakkhen: warning: cannot read CONFIG.TAT "
                        "(%s)\n",
                path);
        return -1;
    }
    /* A different size is a variant release, not a failure:
     * warn, but still check the names it carries (the search
     * is bounds-checked) instead of skipping the check. */
    if (len != 1526)
        fprintf(stderr, "drakkhen: warning: CONFIG.TAT is %llu bytes "
                        "(known release: 1526); continuing\n",
                (unsigned long long)len);
    if (find_bytes_ci(data, len, "drdriver.6c1") == NULL ||
        find_bytes_ci(data, len, "drakm.cc1") == NULL)
        fprintf(stderr, "drakkhen: warning: CONFIG.TAT does not "
                        "name the VGA driver/engine "
                        "(drdriver.6c1 / DRAKM.cc1)\n");
    else
        ok = 0;
    if (len >= 12) {
        unsigned card = (unsigned)data[10] |
                        ((unsigned)data[11] << 8);
        if (card != 0xFFFFu && card != 4u)
            fprintf(stderr,
                    "drakkhen: warning: CONFIG.TAT selects video "
                    "card %u; the port is VGA-only and ignores "
                    "it\n",
                    card);
    }
    free(data);
    return ok;
}

/* The engine's DRK config scan (13ad:0361, mirrored here for a
 * clear startup error): the first non-empty drk1..drk8 file's
 * first byte selects the filename table (5 = VGA).  Anything
 * else selects the non-VGA table, whose files are not shipped
 * in the Steam copy -- the game would run degraded on missing
 * assets instead of failing (deleting DRK1 silently
 * fell back to DRK2's card byte 3).  Returns 0 for VGA, -1
 * (with a named error) otherwise.  The creator is not gated:
 * it has its own config scan and EGA table. */
static int check_drk_vga(const char *game_dir)
{
    int i;
    for (i = 1; i <= 8; i++) {
        char name[16]; /* See creator_main.c */
        char path[DRAK_PATH_MAX];
        size_t len = 0;
        uint8_t *data;
        snprintf(name, sizeof(name), "drk%d", i);
        data = read_game_file_case(game_dir, name, &len, path,
                                   sizeof(path));
        if (!data)
            continue;
        if (len == 0) {
            free(data);
            continue;
        }
        if (data[0] == 5) {
            free(data);
            return 0;
        }
        fprintf(stderr,
                "drakkhen: %s selects video card %u, not VGA (5); "
                "the non-VGA file set is not supported -- keep "
                "the original DRK1 in the game directory\n",
                name, (unsigned)data[0]);
        free(data);
        return -1;
    }
    fprintf(stderr,
            "drakkhen: no DRK1..DRK8 config file in '%s'; keep "
            "the original DRK1 in the game directory\n",
            game_dir);
    return -1;
}

/* Structural checks for a decoded MZ image.  Returns 0 when
 * the image is self-consistent: MZ magic, a header that fits
 * inside the image, and a declared image size (e_cp 512-byte
 * pages, e_cblp bytes in the last page) that the decoded
 * length covers.  A decoded length LARGER than declared is
 * accepted (overlay/padding from a variant release); smaller
 * is a truncated image and rejected.  In the known release
 * the declared size equals the decoded size exactly for both
 * executables.  *header_out receives the header size in bytes
 * (e_cparhdr paragraphs). */
static int check_mz_image(const uint8_t *img, size_t len,
                          size_t *header_out)
{
    size_t header, declared;
    unsigned cblp, cp;
    if (len < 28 || img[0] != 'M' || img[1] != 'Z')
        return -1;
    cblp = (unsigned)img[2] | ((unsigned)img[3] << 8);
    cp = (unsigned)img[4] | ((unsigned)img[5] << 8);
    header = ((size_t)img[8] | ((size_t)img[9] << 8)) * 16u;
    if (cp == 0 || cblp > 512 || header < 28 || header > len)
        return -1;
    declared = (size_t)(cp - 1) * 512u + (cblp ? cblp : 512u);
    if (declared < header || len < declared)
        return -1;
    if (header_out)
        *header_out = header;
    return 0;
}

/* BPE-decompress one container chunk and verify it is the
 * expected kind of image.  known_len is the known release's
 * decoded size: a different size warns (variant release) but
 * does not refuse, provided the image is structurally sound
 * (see the DK_KNOWN_* comment).  kind: 0 = raw driver (near
 * jump at offset 0, target inside the image), 1 = MZ creator
 * (structural check only; the image is not used further),
 * 2 = MZ engine (structural check plus the DGROUP slice the
 * port copies out must lie inside the image).  Returns the
 * decoded buffer (free with free()) or NULL on failure;
 * *len_out, when given, receives the decoded length. */
static uint8_t *verify_chunk(const char *game_dir, const char *file,
                             int chunk, size_t known_len,
                             const char *what, int kind,
                             size_t *len_out)
{
    char path[DRAK_PATH_MAX];
    uint8_t *raw;
    size_t raw_len = 0;
    uint8_t *decoded;
    size_t len = 0;
    size_t header = 0;

    raw = read_game_file_case(game_dir, file, &raw_len, path,
                              sizeof(path));
    if (!raw) {
        fprintf(stderr, "drakkhen: cannot read %s (%s)\n", file,
                path);
        return NULL;
    }
    decoded = bpe_container_decode_chunk(raw, raw_len, chunk, &len,
                                         NULL);
    free(raw);
    if (!decoded) {
        fprintf(stderr, "drakkhen: cannot decode %s chunk %d (%s)\n",
                file, chunk, what);
        return NULL;
    }
    if (kind == 0) {
        /* Raw .COM-style driver: a near jump (0xE9 rel16) whose
         * target must land inside the image. */
        long target;
        if (len < 256 || decoded[0] != 0xE9) {
            fprintf(stderr,
                    "drakkhen: %s chunk %d is not a plausible "
                    "driver image (%llu bytes)\n",
                    file, chunk, (unsigned long long)len);
            free(decoded);
            return NULL;
        }
        target = 3L + (long)(int16_t)((unsigned)decoded[1] |
                                     ((unsigned)decoded[2] << 8));
        if (target < 0 || (size_t)target >= len) {
            fprintf(stderr,
                    "drakkhen: %s chunk %d driver entry jump "
                    "lands outside the image\n",
                    file, chunk);
            free(decoded);
            return NULL;
        }
    } else if (check_mz_image(decoded, len, &header) != 0) {
        fprintf(stderr,
                "drakkhen: %s chunk %d is not a complete MZ "
                "executable image (%llu bytes; truncated or "
                "not the %s)\n",
                file, chunk, (unsigned long long)len, what);
        free(decoded);
        return NULL;
    } else if (kind == 2 &&
               len < header + DK_ENGINE_DGROUP_IMG_OFF +
                         DK_ENGINE_DGROUP_LEN) {
        fprintf(stderr,
                "drakkhen: %s chunk %d decoded to %llu bytes, "
                "too small to contain the engine data segment "
                "at its known location (needs at least %llu); "
                "this release is not supported\n",
                file, chunk, (unsigned long long)len,
                (unsigned long long)(header +
                                     DK_ENGINE_DGROUP_IMG_OFF +
                                     DK_ENGINE_DGROUP_LEN));
        free(decoded);
        return NULL;
    }
    if (len != known_len)
        fprintf(stderr,
                "drakkhen: warning: %s chunk %d (%s) decoded to "
                "%llu bytes; the known release is %llu.  "
                "Continuing -- this may be a different release "
                "of the game, which is not fully tested.\n",
                file, chunk, what, (unsigned long long)len,
                (unsigned long long)known_len);
    if (len_out)
        *len_out = len;
    return decoded;
}

/* The launcher menu (the original's F1..F5 main menu, as a text
 * menu in the same order --; it previously listed Play
 * first and labelled the creator "(F1)" although no F-key was
 * read).  Returns 0 = game, 1 = creation, 2 = return to DOS.
 * Select-video-card explains the pinned VGA card;
 * joystick-calibration runs the three-position flow; both
 * loop, as the original's sub-menus returned to the main
 * menu.  EOF quits, so a closed
 * console cannot spin. */
static int launcher_menu(int speaker)
{
    char line[64];

    for (;;) {
        printf("\nDRAKKHEN\n");
        printf("  1  Creation (make a new party first)\n");
        printf("  2  Game (play with your party)\n");
        printf("  3  Select video card\n");
        printf("  4  Joystick calibration\n");
        printf("  5  Quit (close the game)\n");
        printf("Type a number 1-5, then press Enter.\n");
        printf("Choice: ");
        fflush(stdout);
        if (!fgets(line, sizeof(line), stdin)) {
            printf("No input; quitting Drakkhen.\n");
            return 2;
        }
        /* Consume an over-long line whole; its tail
         * must not be read as the next menu choice. */
        if (!strchr(line, '\n') && !feof(stdin)) {
            int ch;
            do {
                ch = fgetc(stdin);
            } while (ch != EOF && ch != '\n');
            printf("Choose 1-5.\n");
            continue;
        }
        {
            /* Accept surrounding spaces (" 2 " typed at a
             * console), but reject trailing junk: "2junk"
             * used to launch the game because only line[0]
             * was examined. */
            char *s = line;
            char *e;
            while (*s == ' ' || *s == '\t')
                s++;
            e = s + strlen(s);
            while (e > s && (e[-1] == '\n' || e[-1] == '\r' ||
                             e[-1] == ' ' || e[-1] == '\t'))
                *--e = '\0';
            if (s[0] == '\0' || s[1] != '\0') {
                printf("Choose 1-5.\n");
                continue;
            }
            switch (s[0]) {
        case '1':
            return 1;
        case '2':
            return 0;
        case '3':
            printf("Video card: VGA 256 colors (pinned -- the "
                   "port is always 320x200 VGA; CGA/EGA/Tandy/"
                   "Hercules are not supported).\n");
            printf("Sound: %s.\n",
                   speaker ? "PC speaker (MB, forced by --speaker)"
                           : "AdLib (MA); --speaker forces the PC "
                             "speaker (MB)");
            break;
        case '4':
            dk_launcher_run_joystick_calibration();
            break;
        case '5':
            printf("Quitting Drakkhen.\n");
            return 2;
        default:
            printf("Choose 1-5.\n");
            break;
            }
        }
    }
}

/* Run the engine from a loaded save (the headless resume path):
 * view setup (0f1e), zone load (1205) and N frames of the
 * dispatcher (run_frames).  The zone is the save's engine zone. */
static int run_from_save(dk_engine_state_t *st, int frames)
{
    int zone = (int)st->save_globals.zone;
    /* The 182f/14d9 prefix the resume path needs (filename table,
     * font, monster pool -- see dk_engine_resume_init). */
    dk_engine_resume_init(st);
    dk_eng_FUN_1055_0f1e(st);
    dk_eng_FUN_13ad_1205(st, zone);
    /* OBJET/ACTIV script state, after 1205 so the entry
     * script does not run on load (see main.c). */
    if (dk_engine_resume_load_script_state(st) != 0) {
        fprintf(stderr,
                "drakkhen: cannot load OBJET/ACTIV script state\n");
        return 3;
    }
    /* The original reaches the first frame through
     * 0ff8 -> 13ad:0d84, whose tail calls 1564:01ac(100)
     * (unk_697e = unk_081a = 100) after the zone/NPC load.
     * This resume order (0f1e then 1205) otherwise leaves
     * unk_697e = 97 from 1205's 0f5e NPC block, which drops
     * y >= 97 point sprites from 0bc5's backup scene (039e
     * guard) that DOSBox shows at load. */
    dk_eng_FUN_1564_01ac(st, 100);
    /* DS:0x679E (zone_id) is the overworld palette
     * brightness base, not the zone number.  The save loader
     * sets it from the clock arc table (arc_table[clock_a + 1])
     * before 1564:000c fades palette entries 0..127 by
     * (zone_id + best) / 17, and the building-exit path
     * restores the same clock value before calling 000c.
     * 1205 is only called by the original from the 1448
     * interior/zone entry, where 1564:0f5e overwrites 679E
     * with the NPC block's interior value; this resume path
     * calls 1205 in the overworld, so without restoring the
     * clock value the first 015c -> 000c tick installed the
     * interior fade (measured against DOSBox: zone 0 fade
     * 16/17, zone 1 10/17, zone 3 12/17 instead of the clock
     * 15/17 -- index frames exact, ~20k RGB pixels wrong;
     * zone 2 coincided at 15).  Restore it here, mirroring
     * the save loader; the clock_a guard matches
     * dk_engine_load_save_file. */
    if (st->save_globals.clock_a < 9)
        st->zone_id = st->arc_table[st->save_globals.clock_a + 1];
    if (frames > 0)
        dk_engine_run_frames(st, frames);
    else
        dk_eng_FUN_1055_0ff8(st);
    return 0;
}

/* Creation launch (1281 with chunk 0): verify the creator chunk,
 * then run it.  Only the creator chunk is verified -- a missing
 * engine/driver file must not block party creation, and a
 * missing creator chunk must not block the game (the
 * launcher previously verified everything before showing the
 * menu, so even Return-to-DOS failed on missing files).
 * Returns 0 saved, 1 aborted, 3 failed. */
static int run_creator(const char *game_dir, const char *out_dir)
{
    /* Overwrite warning: finishing Creation replaces the
     * existing party's PERSO.SAV / OBJET.SAV / ACTIV.SAV in
     * the output folder, with no undo.  Warn before the
     * creator opens when any of them already exists (either
     * case: Windows filesystems are case-insensitive), so a
     * stray Creation choice cannot silently destroy a party
     * in progress.  Anything but y/Y (including EOF) cancels
     * back to the menu as an abort. */
    {
        static const char *const save_names[] = {
            "PERSO.SAV", "perso.sav", "OBJET.SAV", "objet.sav",
            "ACTIV.SAV", "activ.sav"
        };
        size_t i;
        int existing = 0;
        for (i = 0; i < sizeof(save_names) / sizeof(save_names[0]);
             i++) {
            char path[DRAK_PATH_MAX];
            if (join_path(path, sizeof(path), out_dir,
                          save_names[i]) == 0 &&
                drak_path_exists_utf8(path))
                existing = 1;
        }
        if (existing) {
            char line[64];
            printf("Warning: Creation will replace the "
                   "existing party in %s (PERSO.SAV, "
                   "OBJET.SAV and ACTIV.SAV) when you finish. "
                   "There is no undo -- back those three "
                   "files up first if you want to keep that "
                   "party.\n", out_dir);
            printf("Type y then Enter to continue, anything "
                   "else to cancel: ");
            fflush(stdout);
            if (!fgets(line, sizeof(line), stdin) ||
                !((line[0] == 'y' || line[0] == 'Y') &&
                  (line[1] == '\n' || line[1] == '\r' ||
                   line[1] == '\0'))) {
                printf("Creation cancelled; existing party "
                       "kept.\n");
                return 1;
            }
        }
    }
    uint8_t *creator_img = verify_chunk(game_dir, "DRAKM.CC1", 0,
                                        DK_KNOWN_CREATOR_LEN,
                                        "creator", 1, NULL);
    int crc;
    if (!creator_img)
        return 3;
    free(creator_img);
    crc = dk_creator_run_interactive(game_dir, out_dir);
    if (crc == 0) {
        printf("drakkhen: party created and saved to %s\n", out_dir);
        return 0;
    }
    if (crc == 1) {
        printf("drakkhen: creator aborted\n");
        return 1;
    }
    fprintf(stderr, "drakkhen: creator failed\n");
    return 3;
}

/* Game launch (1281 with chunk 1): DRK/VGA check, verify the
 * VGA driver + engine chunks, platform init, then 182f (or the
 * --load-save resume path).  The engine image is kept only long
 * enough to load the DGROUP initial image from it.  Each launch
 * is self-contained (fresh state, platform init/shutdown) so
 * the menu loop can launch again, as the original EXEC did. */
static int run_engine(const char *game_dir, int headless, int frames,
                      const char *load_save, const char *save_out,
                      int speaker)
{
    dk_engine_state_t *st = NULL;
    uint8_t *engine_img = NULL;
    size_t engine_len = 0;
    uint8_t *driver;
    int rc = 0;

    if (check_drk_vga(game_dir) != 0)
        return 3;
    driver = verify_chunk(game_dir, "DRDRIVER.6C1", 0,
                          DK_KNOWN_DRIVER_LEN, "driver", 0, NULL);
    engine_img = verify_chunk(game_dir, "DRAKM.CC1", 1,
                              DK_KNOWN_ENGINE_LEN, "engine", 2,
                              &engine_len);
    if (!driver || !engine_img) {
        free(driver);
        free(engine_img);
        return 3;
    }
    free(driver);

    /* Platform init, then the DGROUP image from the decoded
     * engine chunk.  Headless runs use dummy SDL drivers. */
    drak_platform_set_headless(headless);
    if (drak_platform_init("Drakkhen", 3) != 0) {
        fprintf(stderr, "drakkhen: cannot initialise the platform\n");
        free(engine_img);
        return 3;
    }
    st = (dk_engine_state_t *)calloc(1, sizeof(*st));
    if (!st) {
        fprintf(stderr, "drakkhen: out of memory\n");
        free(engine_img);
        drak_platform_shutdown();
        return 3;
    }
    /* The actual decoded length, not the known release's:
     * load_dgroup_mem bounds-checks the DGROUP slice against
     * it, and a padded variant image is longer. */
    if (dk_engine_load_dgroup_mem(st, engine_img, engine_len) != 0) {
        fprintf(stderr, "drakkhen: cannot load the DGROUP image\n");
        free(engine_img);
        dk_eng_overlay_detach_state(st);
        free(st);
        drak_platform_shutdown();
        return 3;
    }
    free(engine_img);
    engine_img = NULL;

    dk_engine_set_game_dir(game_dir);
    dk_engine_set_force_speaker(speaker);
    dk_engine_clear_quit();
    dk_engine_set_frame_cap(frames);
    dk_lcg_reset();

    {
        /* Headless watchdog unwind point.  Locals
         * read after a possible longjmp are volatile copies, as
         * C requires for setjmp/longjmp. */
        jmp_buf abort_jump;
        volatile int headless_aborted = 0;
        volatile int run_rc = 0;
        const char *volatile v_load_save = load_save;
        const char *volatile v_save_out = save_out;
        volatile int v_headless = headless;
        volatile int v_frames = frames;

        if (v_headless) {
            dk_engine_set_headless_auto_input(1, headless_abort,
                                               &abort_jump);
            if (setjmp(abort_jump) != 0)
                headless_aborted = 1;
        }
        if (!headless_aborted) {
            if (v_load_save) {
                /* Resume: load the save, then the resume path. */
                if (dk_engine_load_save_file(st, v_load_save) != 0) {
                    fprintf(stderr,
                            "drakkhen: cannot load save '%s'\n",
                            v_load_save);
                    run_rc = 3;
                } else {
                    printf("drakkhen: loaded save '%s' "
                           "(zone %d, %d frames)\n",
                           v_load_save,
                           (int)st->save_globals.zone, v_frames);
                    fflush(stdout);
                    run_rc = run_from_save(st, v_frames);
                }
            } else {
                /* Full engine main (182f): DOS init, sound
                 * detect, intro, the 0ff8 main loop, then the
                 * quit handler (16a4). */
                if (v_headless) {
                    printf("drakkhen: headless run, %d frames\n",
                           v_frames);
                    fflush(stdout);
                }
                dk_eng_FUN_13ad_182f(st);
            }
        }
        dk_engine_set_headless_auto_input(0, NULL, NULL);
        rc = run_rc;
        if (headless_aborted) {
            fprintf(stderr,
                    "drakkhen: headless run aborted by the "
                    "watchdog after %d of %d frames "
                    "(%d auto-input taps)\n",
                    dk_engine_frame_count(), v_frames,
                    dk_engine_headless_auto_input_count());
            rc = 3;
        } else if (v_headless && rc == 0) {
            if (dk_engine_frame_count() >= v_frames) {
                printf("drakkhen: headless run completed %d "
                       "frames (%d auto-input taps)\n",
                       dk_engine_frame_count(),
                       dk_engine_headless_auto_input_count());
            } else {
                fprintf(stderr,
                        "drakkhen: headless run ended after %d "
                        "of %d frames\n",
                        dk_engine_frame_count(), v_frames);
                rc = 3;
            }
        }
        if (rc == 0 && v_save_out) {
            if (dk_engine_write_save_file(st, v_save_out) != 0) {
                fprintf(stderr, "drakkhen: cannot write save '%s'\n",
                        v_save_out);
                rc = 3;
            } else {
                printf("drakkhen: wrote save '%s'\n", v_save_out);
            }
        }
    }

    /* Drop the renderer's attached-state pointer before
     * freeing: it must not dangle into the menu loop. */
    dk_eng_overlay_detach_state(st);
    free(st);
    drak_platform_shutdown();
    return rc;
}

int main(int argc, char **argv)
{
    drak_utf8_argv(&argc, &argv); /* UTF-8 paths */
    const char *game_dir = NULL;
    const char *out_dir = NULL;
    const char *load_save = NULL;
    const char *save_out = NULL;
    int headless = 0, creator = 0, speaker = 0, frames = 0;
    int i;

    for (i = 1; i < argc; i++) {
        const char *value;
        if (strcmp(argv[i], "--game-dir") == 0) {
            value = option_value(argc, argv, &i, "--game-dir");
            if (!value) {
                usage(argv[0]);
                return 2;
            }
            game_dir = value;
        } else if (strcmp(argv[i], "--out-dir") == 0) {
            value = option_value(argc, argv, &i, "--out-dir");
            if (!value) {
                usage(argv[0]);
                return 2;
            }
            out_dir = value;
        } else if (strcmp(argv[i], "--headless") == 0) {
            headless = 1;
        } else if (strcmp(argv[i], "--frames") == 0) {
            value = option_value(argc, argv, &i, "--frames");
            if (!value) {
                usage(argv[0]);
                return 2;
            }
            if (parse_frames(value, &frames) != 0) {
                fprintf(stderr,
                        "drakkhen: --frames must be an integer "
                        "1..%d (got '%s')\n",
                        DK_MAX_FRAMES, value);
                usage(argv[0]);
                return 2;
            }
        } else if (strcmp(argv[i], "--load-save") == 0) {
            value = option_value(argc, argv, &i, "--load-save");
            if (!value) {
                usage(argv[0]);
                return 2;
            }
            load_save = value;
        } else if (strcmp(argv[i], "--save-out") == 0) {
            value = option_value(argc, argv, &i, "--save-out");
            if (!value) {
                usage(argv[0]);
                return 2;
            }
            save_out = value;
        } else if (strcmp(argv[i], "--creator") == 0) {
            creator = 1;
        } else if (strcmp(argv[i], "--speaker") == 0) {
            speaker = 1;
        } else if (strcmp(argv[i], "--help") == 0 ||
                   strcmp(argv[i], "-h") == 0) {
            usage(argv[0]);
            return 0;
        } else {
            fprintf(stderr, "drakkhen: unknown argument '%s'\n",
                    argv[i]);
            usage(argv[0]);
            return 2;
        }
    }
    if (!game_dir) {
        fprintf(stderr, "drakkhen: --game-dir is required\n");
        usage(argv[0]);
        return 2;
    }
    if (!out_dir)
        out_dir = game_dir;
    /* Conflicting / unbounded combinations are usage errors,
     * not silent ignores or hangs: the creator is
     * interactive and has no frame/headless/save-resume mode
     * (scripted creation is the separate `creator` executable),
     * and a headless run without a frame bound would wait in
     * the original's input loops forever on the stub build. */
    if (creator && (headless || frames > 0 || load_save ||
                    save_out || speaker)) {
        fprintf(stderr,
                "drakkhen: --creator conflicts with --headless, "
                "--frames, --load-save, --save-out and "
                "--speaker\n");
        usage(argv[0]);
        return 2;
    }
    if (headless && frames == 0) {
        fprintf(stderr,
                "drakkhen: --headless requires --frames N "
                "(bounded deterministic run; omit --headless "
                "for interactive play)\n");
        usage(argv[0]);
        return 2;
    }

    /* Launcher init (1bf5) + CONFIG.TAT read (1193).  The video
     * card is pinned to VGA. */
    (void)read_config(game_dir);

    /* --creator is the one-shot Creation launch. */
    if (creator)
        return run_creator(game_dir, out_dir);

    /* Headless is the one-shot Game launch (no menu). */
    if (headless)
        return run_engine(game_dir, headless, frames, load_save,
                          save_out, speaker);

    /* Menu loop: Creation/Game return here afterwards, as the
     * original launcher did after EXEC (-- previously
     * the process exited after either, so a party created from
     * the menu could not be played without relaunching).
     * Bounded/one-shot options keep the single-pass behaviour
     * and exit codes: --frames is a bounded run that shuts
     * down, and --load-save/--save-out name one resume/write. */
    {
        int loop_menu = (frames == 0 && !load_save && !save_out);
        for (;;) {
            int choice = launcher_menu(speaker);
            int rc;
            if (choice == 2)
                return 1; /* Return to DOS */
            if (choice == 1)
                rc = run_creator(game_dir, out_dir);
            else
                rc = run_engine(game_dir, headless, frames,
                                load_save, save_out, speaker);
            if (!loop_menu)
                return rc;
            if (rc != 3)
                printf("Back at the launcher menu. Choose 2 "
                       "to play again, 1 to make a new party, "
                       "or 5 to quit.\n");
            if (rc == 3)
                printf("Could not start. Check that your "
                       "original game files sit directly in "
                       "the game folder (not in a subfolder "
                       "inside it), then choose again -- or "
                       "choose 5 to quit.\n");
            /* rc 0 (saved / quit the game), 1 (creator
             * aborted) or 3 (could not start, e.g. game
             * files not copied in yet): back to the menu
             * instead of exiting, so a first run with an
             * empty game folder can be fixed and retried
             * without relaunching.  One-shot/bounded runs
             * above still return rc 3 unchanged. */
        }
    }
}
