/* creator_main.c -- the creator driver (103c:1794, 103c:20f3) and
 * the post-creation save flow (1283:0154).
 *
 * The interactive run (20f3) is: find the config file, load SPOC +
 * palette + font, create the party (1794), then loop the save flow
 * until it succeeds.  The scripted run builds the party from a
 * script with no window and writes the saves directly.
 *
 * Divergences from the original (all documented in README.md):
 * - The drive screen (1283:0004) is drawn faithfully and the
 *   choice is recorded, but every choice maps to the configured
 *   out directory -- there are no floppy drives on a modern
 *   machine, and the floppy branch (1da9 + "not write-protected")
 *   is skipped.  The port is always a hard-disk install (030A=1)
 *   with a drive count (21B0) of 2, so the screen shows F1/F2/F3.
 * - Music: the original creator plays the intro
 *   file's chunk 3 (AdLib) / chunk 1 (speaker) bank during
 *   party creation, F9 toggles mute, and it stops before the
 *   save flow.  The port does the same through the platform
 *   sound API; if audio or the bank is unavailable the creator
 *   stays silent instead of prompting for the disk.
 * - The "intro.1C1" open/close at the end of main is skipped: the
 *   file does not exist in the shipped game directory, and the
 *   open's only effect in the original is a disk-error prompt if
 *   the file is missing -- which it always is.
 * - Exiting unwinds to main() instead of calling exit(0) from
 *   inside the UI loops (see dk_creator_exit).
 */

#include "creator_state.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "creator_data.h"
#include "drakkhen/bpe.h"
#include "drakkhen/rng.h"
#include "drakkhen/text.h"

/* 164f:0006 -- a libc helper in the original, not sound. */
void dk_creator_sound_event(int id)
{
    (void)id;
}

/* 20f3 music load/start.  The original detects IFGM
 * (1f58): present -> 'MA' and intro chunk 3, absent -> 'MB' and
 * intro chunk 1 (INTRO chunk 3 is the MUSIC chunk 9 ADLM bank,
 * chunk 1 the MUSIC chunk 1 speaker bank).  The port always has
 * the emulated OPL2, so it is normally 'MA'; a speaker driver
 * already selected on the platform is honoured.  Start commands
 * as in the original: AdLib cmd 0xA0 then volume 0x7F (cmd
 * 0x2000, platform argument order mask/value/cmd), speaker cmd
 * 0xA1.  Any failure leaves the creator silent. */
bool dk_creator_music_start(dk_creator_state_t *st,
                            const char *intro_name)
{
    uint8_t *file = NULL;
    uint8_t *bank = NULL;
    size_t file_len = 0;
    size_t bank_len = 0;
    int driver;
    int chunk;
    bool ok = false;

    if (!st || !intro_name || st->music_started)
        return st && st->music_started;
    if (drak_sound_init() != 0) {
        st->sound_mode = DRAK_SOUND_SPEAKER;
        return false;
    }
    driver = drak_sound_driver();
    if (driver == 0)
        return false;
    st->sound_mode = (uint16_t)driver;
    chunk = (driver == DRAK_SOUND_ADLIB) ? 3 : 1;
    file = dk_creator_read_game_file(st, intro_name, &file_len);
    if (!file)
        return false;
    bank = bpe_container_decode_chunk(file, file_len, chunk,
                                      &bank_len, NULL);
    free(file);
    if (!bank)
        return false;
    ok = drak_sound_load_music_bank(bank, bank_len);
    free(bank);
    if (!ok)
        return false;
    if (driver == DRAK_SOUND_ADLIB) {
        (void)drak_sound_music_cmd(0, 0, 0xA0);
        (void)drak_sound_music_cmd(0, 0x7F, 0x2000);
    } else {
        (void)drak_sound_music_cmd(0, 0, 0xA1);
    }
    st->music_muted = 0;
    st->music_started = true;
    return true;
}

/* Stop the creator music (cmd 0x40 on both drivers, as after
 * 1794 in 20f3 and on the 02cb exit path). */
void dk_creator_music_stop(dk_creator_state_t *st)
{
    if (!st || !st->music_started)
        return;
    (void)drak_sound_music_cmd(0, 0, 0x40);
    (void)drak_sound_sfx_cmd(0, 0, 0x40); /* no SFX left sounding */
    st->music_started = false;
}

/* 103c:1f9d -- find the first drk1..drk8 file that opens in the
 * game directory, and return its first byte (5 = VGA filename
 * table, anything else = EGA).  The port is always a hard-disk
 * install (030A = 1). */
bool dk_creator_find_config(dk_creator_state_t *st, uint8_t *byte_out)
{
    int i;

    st->hard_disk = 1;
    for (i = 1; i <= 8; i++) {
        char name[16]; /* Sized for any int so GCC -O1 -Wformat-truncation stays silent; i is 1..8 */
        size_t len = 0;
        uint8_t *data;
        snprintf(name, sizeof(name), "drk%d", i);
        data = dk_creator_read_game_file(st, name, &len);
        if (data && len == 0) {
            /* Empty config file: no card byte; keep scanning
             * instead of selecting the EGA table. */
            free(data);
            data = NULL;
        }
        if (data) {
            if (byte_out)
                *byte_out = data[0];
            st->config_byte = data[0];
            free(data);
            return true;
        }
    }
    return false;
}

/* 103c:1da9 -- true iff NONE of drk1..drk8 opens in the OUT
 * directory (the save disk must be blank of game files).  Only
 * used by the floppy branch, which the port skips, but kept for
 * faithfulness. */
bool dk_creator_check_disks(dk_creator_state_t *st)
{
    int i;
    for (i = 1; i <= 8; i++) {
        char name[16]; /* Sized for any int so GCC -O1 -Wformat-truncation stays silent; i is 1..8 */
        char path[DRAK_PATH_MAX];
        size_t len = 0;
        uint8_t *data;
        snprintf(name, sizeof(name), "drk%d", i);
        if (!dk_creator_join_path(path, sizeof(path), st->out_dir,
                                  name))
            return false;
        data = drak_read_file(path, &len);
        if (data) {
            free(data);
            return false;
        }
    }
    return true;
}

/* 1283:0004 -- the drive-selection screen.  Returns 0/1/2 for
 * F1/F2/F3.  (The decompile's key-wait loop is lost; the real
 * behavior is a wait for F1/F2/F3, matching the three prompts.) */
int dk_creator_drive_screen(dk_creator_state_t *st)
{
    if (st->hard_disk == 0 && st->drive_choice == 1)
        return 0;
    dk_creator_clear_message_area(st);
    dk_creator_text_color(st, 2);
    /* Plain wording: every choice saves into the same game
     * folder in this port (there are no floppy drives), so the
     * original "F1 drive A: / F2 drive B: / F3 Hard Disk" menu
     * only confused -- players had to be told in the README
     * which key was safe.  F1/F2/F3 still answer as before,
     * and Enter now confirms too. */
    dk_creator_draw_text_at(st, 0x5A, 0x91, "Save your party");
    dk_creator_draw_text_at(st, 0x5A, 0x9B, "in the game folder.");
    dk_creator_draw_text_at(st, 0x5A, 0xA5, "Press Enter to save");
    dk_creator_draw_text_at(st, 0x5A, 0xAF, "(or F1, F2 or F3)");
    dk_creator_present(st);
    /* Wait for any pending key to clear, then for F1/F2/F3. */
    st->last_scancode = 0;
    for (;;) {
        uint8_t sc;
        if (!dk_creator_pump_input(st)) {
            st->quit = true;
            return 0;
        }
        sc = st->last_scancode;
        if (sc == 0x1C) /* Enter: confirm the save */
            return 1;
        if (sc == 0x3B)
            return 0;
        if (sc == 0x3C)
            return 1;
        if (sc == 0x3D)
            return 2;
        if (st->quit)
            return 0;
        dk_creator_input_wait_sleep(st);
    }
}

/* 103c:1794 -- create all four characters (interactive). */
void dk_creator_create_party(dk_creator_state_t *st)
{
    st->stat_bonus = 0;
    do {
        int i;
        /* Reinitialise the records on every pass: the
         * original initialised them once before this loop, so
         * a discarded party leaked into the redo -- a fighter
         * replaced by another class kept the fighter's sword
         * in slot 5, and a shorter name kept the old name's
         * tail bytes in the save. */
        dk_creator_records_init(st->party);
        st->chars_created = 0;
        st->abort = 0;
        st->edited = 0;
        for (i = 0; i < 4; i++) {
            st->taken_female[i] = 0;
            st->taken_male[i] = 0;
        }
        dk_creator_redraw(st);
        do {
            dk_creator_clear_stats(st);
            dk_creator_screen_create(st);
            if (st->quit)
                return;
            while (st->roll_state != 3 && st->abort == 0 &&
                   !st->quit) {
                dk_creator_roll_with_animation(st);
                if (st->quit)
                    return;
                if (st->roll_state == 0)
                    st->chars_created++;
                dk_creator_screen_assign(st);
                if (st->quit)
                    return;
                dk_creator_dice_out(st);
            }
            dk_creator_grant_gear(&st->party[st->edited]);
            /* The original advances the edited pointer past the
             * party after the 4th character and resets it to
             * char 3 below; clamping here is unobservable. */
            if (st->edited < DK_PARTY_SIZE - 1)
                st->edited++;
        } while (st->chars_created != 4 && st->abort == 0 &&
                 !st->quit);
        if (st->quit)
            return;
        st->edited = DK_PARTY_SIZE - 1;
    } while (!dk_creator_confirm_keep(st) && !st->quit);
    if (st->quit)
        return;
    dk_creator_bg_to_draw(st);
    dk_creator_redraw(st);
    dk_creator_ui_tick(st);
    /* The tail: jades >>= 7 and level = 1 for each record. */
    dk_creator_finish_party(st->party);
}

/* Load the SPOC image and split it into its blobs.  The decoded
 * image starts with a table of 4 u32 offsets (blob 0 = sprites,
 * blob 1 = background, blob 2 = font, blob 3 = none). */
static bool load_spoc(dk_creator_state_t *st, const char *name)
{
    size_t len = 0;
    uint8_t *raw = dk_creator_read_game_file(st, name, &len);
    uint8_t *decoded;
    size_t decoded_len = 0;
    uint32_t p0, p1, p2;

    if (!raw)
        return false;
    /* A bare chunk is exactly 8 + packed bytes; reject padded
     * or truncated files instead of decoding a prefix. */
    if (len < 8 ||
        (size_t)(((uint32_t)raw[0] << 24) | ((uint32_t)raw[1] << 16) |
                 ((uint32_t)raw[2] << 8) | (uint32_t)raw[3]) + 8u != len) {
        free(raw);
        return false;
    }
    decoded = bpe_decode_bare(raw, len, &decoded_len, NULL);
    free(raw);
    if (!decoded || decoded_len < 16) {
        free(decoded);
        return false;
    }
    p0 = (uint32_t)decoded[0] | ((uint32_t)decoded[1] << 8) |
         ((uint32_t)decoded[2] << 16) | ((uint32_t)decoded[3] << 24);
    p1 = (uint32_t)decoded[4] | ((uint32_t)decoded[5] << 8) |
         ((uint32_t)decoded[6] << 16) | ((uint32_t)decoded[7] << 24);
    p2 = (uint32_t)decoded[8] | ((uint32_t)decoded[9] << 8) |
         ((uint32_t)decoded[10] << 16) | ((uint32_t)decoded[11] << 24);
    /* Blob 0 starts after the 16-byte offset table. */
    if (p0 < 16 || p0 >= decoded_len || p1 <= p0 ||
        p1 >= decoded_len || p2 <= p1 || p2 >= decoded_len) {
        free(decoded);
        return false;
    }
    /* Validate the font before installing any state, so a
     * failed load leaves no half-installed SPOC behind. */
    if (!dk_font_from_spoc_decoded(decoded, decoded_len, &st->font)) {
        free(decoded);
        st->font_loaded = false;
        return false;
    }
    free(st->spoc);
    st->spoc = decoded;
    st->spoc_len = decoded_len;
    st->sprites = decoded + p0;
    st->scene = decoded + p1;
    st->font_loaded = true;
    return true;
}

/* 103c:0068 -- load the palette, brightening raw 6-bit values
 * below 0x3B by +5, then install it.  Disassembly check
 * (file offset 0xE28 in unpacked/DRAKM.00.bin): the counter runs
 * 0..0x2FF over all 768 bytes with no skip, so entry 0 IS
 * brightened (GAME.6AL entry 0 raw (0,0,0) -> DAC (5,5,5) -> RGB
 * (20,20,20)); the compare is unsigned (`cmpb $0x3b`/`jae`), so a
 * raw byte >= 0x3B -- including > 63, which the DAC then masks --
 * is left unchanged.  The install (13e9:0165) writes DAC index 0
 * first (`out 0x3C8, 0`, count 0x100).  Raw bytes are read here
 * rather than recovered from scaled RGB so the > 63 case stays
 * exact (no shipped.AL byte exceeds 63). */
bool dk_creator_load_palette(dk_creator_state_t *st, const char *name)
{
    size_t len = 0;
    uint8_t *raw = dk_creator_read_game_file(st, name, &len);
    int i;

    if (!raw)
        return false;
    /* At least the 256 RGB triples; trailing bytes from a
     * variant release are ignored (see dk_load_palette_al). */
    if (len < 256u * 3u) {
        free(raw);
        return false;
    }
    for (i = 0; i < 256; i++) {
        uint8_t r = raw[i * 3 + 0];
        uint8_t g = raw[i * 3 + 1];
        uint8_t b = raw[i * 3 + 2];
        if (r < 0x3B)
            r = (uint8_t)(r + 5);
        if (g < 0x3B)
            g = (uint8_t)(g + 5);
        if (b < 0x3B)
            b = (uint8_t)(b + 5);
        st->palette[i].r = drak_vga6_to_8(r);
        st->palette[i].g = drak_vga6_to_8(g);
        st->palette[i].b = drak_vga6_to_8(b);
    }
    free(raw);
    drak_set_palette(st->palette, 0, 256);
    return true;
}

/* 1283:0154 -- the post-creation save flow.  Returns 1 on success,
 * 0 on failure (the caller retries). */
int dk_creator_save_flow(dk_creator_state_t *st)
{
    uint8_t *objet = NULL, *activ = NULL;
    size_t objet_len = 0, activ_len = 0;
    int choice;
    int ok = 0;

    /* 21B0 = drive count: 2, so the drive screen shows F1/F2/F3
     * (the common original setup: hard disk + two floppies). */
    st->drive_choice = 2;

    /* Load the .1sr templates (154e:0009).  The 0154 code also
     * opens activ.1sr and closes it first as a probe; a missing
     * file fails the same way here. */
    objet = dk_creator_read_game_file(st, "objet.1sr", &objet_len);
    activ = dk_creator_read_game_file(st, "activ.1sr", &activ_len);
    if (!objet || !activ || objet_len != DK_OBJET_SIZE ||
        activ_len != DK_ACTIV_SIZE) {
        dk_creator_disk_error(st, "objet.1sr");
        goto done;
    }
    choice = dk_creator_drive_screen(st);
    if (st->quit)
        goto done;
    /* The floppy branch (choice < 2: select drive, "not
     * write-protected" box, 1da9 disk check) is skipped: the port
     * is a hard-disk install and every choice maps to out_dir. */
    (void)choice;
    /* Preflight PERSO.SAV before the side saves, as in the
     * scripted path: a blocked target must not leave fresh
     * side saves behind a failed save flow. */
    {
        char perso_path[DRAK_PATH_MAX];
        if (!dk_creator_join_path(perso_path, sizeof(perso_path),
                                  st->out_dir, "PERSO.SAV") ||
            drak_path_replace_state_utf8(perso_path) == 2 ||
            dk_creator_perso_aliases(st->game_dir, st->out_dir))
            goto done;
    }
    /* Write objet.sav / activ.sav (1549:0000).  The templates
     * were already verified above; this re-reads them from the
     * game dir (small files, harmless). */
    if (dk_creator_write_side_saves(st->game_dir, st->out_dir) != 0)
        goto done;
    /* 1a8c with the infinite retry loop: on a write failure, show
     * the "Write error" box and try again. */
    for (;;) {
        uint8_t save[DK_PERSO_SIZE];
        char path[DRAK_PATH_MAX];
        bool button_held = (st->mouse_buttons == 1);
        if (dk_creator_encode_save(st->party, button_held, save) != 0)
            goto done;
        if (!dk_creator_join_path(path, sizeof(path), st->out_dir,
                                  "PERSO.SAV"))
            goto done;
        if (drak_write_file(path, save, sizeof(save))) {
            ok = 1;
            break;
        }
        dk_creator_message_box(
            st, dk_creator_messages[DK_CREATOR_MSG_WRITE_ERR], 2);
        if (st->quit)
            goto done;
    }

done:
    free(objet);
    free(activ);
    return ok;
}

/* 103c:20f3 -- run the creator end to end (interactive).  Returns
 * 0 on success (party created and saved), 1 if the user aborted
 * (ESC), -1 on a fatal error (missing game files). */
int dk_creator_run_interactive(const char *game_dir,
                               const char *out_dir)
{
    dk_creator_state_t st;
    const char *const *filenames;
    uint8_t config_byte = 0;
    int result = -1;

    memset(&st, 0, sizeof(st));
    /* Over-long dirs fail instead of truncating to a
     * different directory. */
    if ((game_dir && strlen(game_dir) >= sizeof(st.game_dir)) ||
        (out_dir && strlen(out_dir) >= sizeof(st.out_dir)))
        return -1;
    if (game_dir)
        strcpy(st.game_dir, game_dir);
    strcpy(st.out_dir, out_dir ? out_dir : ".");
    st.scripted = false;

    /* Preflight: config, SPOC/font and palette are
     * verified before the window opens, with named errors.
     * Previously the platform initialised first and a missing
     * config drew the disk-error box before font/palette load
     * (black on black) and waited invisibly. */
    if (!dk_creator_find_config(&st, &config_byte)) {
        fprintf(stderr,
                "creator: no DRK1..DRK8 config file in '%s'; "
                "copy your Steam game files there (keep DRK1)\n",
                st.game_dir);
        return -1;
    }
    filenames = (config_byte == 5)
                    ? dk_filenames
                    : dk_creator_filenames_ega;
    if (!load_spoc(&st, filenames[12])) {
        fprintf(stderr, "creator: cannot read %s in '%s'\n",
                filenames[12], st.game_dir);
        dk_creator_draw_shutdown(&st);
        return -1;
    }
    {
        size_t pal_len = 0;
        uint8_t *pal =
            dk_creator_read_game_file(&st, filenames[26], &pal_len);
        if (!pal || pal_len < 256u * 3u) {
            fprintf(stderr, "creator: cannot read %s in '%s'\n",
                    filenames[26], st.game_dir);
            free(pal);
            dk_creator_draw_shutdown(&st);
            return -1;
        }
        free(pal);
    }

    if (drak_platform_init("Drakkhen - Character Creator", 3) != 0) {
        dk_creator_draw_shutdown(&st);
        return -1;
    }

    /* Allocate the buffers (font 700 B is inside dk_font_t; the
     * scene buffer is 4000 B; the bg/draw buffers are 64,000 B). */
    dk_creator_draw_init(&st);
    st.scene_buf = (uint8_t *)calloc(4000, 1);
    if (!st.fb_draw || !st.fb_bg || !st.scene_buf)
        goto shutdown;
    dk_creator_clip_x(0, 0x13F);
    dk_creator_clip_y(0, 199);
    dk_creator_draw_background(&st);

    /* 0068: load + brighten + install the palette (table[26]). */
    if (!dk_creator_load_palette(&st, filenames[26]))
        goto shutdown;
    dk_creator_text_color(&st, 1);

    /* 1f58 + intro music load/start (20f3): entry 17 is the
     * intro file; chunk 3 AdLib / chunk 1 speaker.  Failure
     * (no audio, missing bank) leaves the creator silent. */
    (void)dk_creator_music_start(&st, filenames[17]);

    /* 1f2a: install the text tables (lang 1). */
    st.lang = 1;

    /* 12bc:000b: initialise the party records. */
    dk_creator_records_init(st.party);

    /* 1794: create the party. */
    dk_creator_create_party(&st);
    /* 20f3 stops the music after 1794, before the save flow. */
    dk_creator_music_stop(&st);
    if (st.quit) {
        result = 1; /* aborted */
        goto shutdown;
    }

    /* Loop the save flow until it succeeds (or the user quits). */
    while (dk_creator_save_flow(&st) == 0 && !st.quit)
        ;
    result = st.quit ? 1 : 0;

shutdown:
    /* 02cb exit path: stop the music and release the driver. */
    dk_creator_music_stop(&st);
    drak_sound_shutdown();
    free(st.scene_buf);
    /* draw_shutdown frees fb_draw, fb_bg, and the SPOC image. */
    dk_creator_draw_shutdown(&st);
    drak_platform_shutdown();
    return result;
}

/* Run the creator headless from a script (no window, no input).
 * Builds the party with the scripted RNG offsets and writes
 * PERSO.SAV + the side saves.  Returns 0 on success, -1 on
 * failure. */
int dk_creator_run_scripted(const char *game_dir, const char *out_dir,
                            const dk_creator_script_t *script)
{
    dk_creator_state_t st;
    char save_path[DRAK_PATH_MAX];

    if (!script || !game_dir)
        return -1;
    memset(&st, 0, sizeof(st));
    if (strlen(game_dir) >= sizeof(st.game_dir) ||
        (out_dir && strlen(out_dir) >= sizeof(st.out_dir)))
        return -1; /* Fail closed, never truncate */
    strcpy(st.game_dir, game_dir);
    strcpy(st.out_dir, out_dir ? out_dir : ".");
    st.scripted = true;
    st.script = script;

    /* The scripted path needs no window, but the save writer
     * shares the state; build the party through the pure logic. */
    dk_lcg_reset();
    if (dk_creator_build_party(script, st.party) != 0)
        return -1;

    /* Preflight the PERSO.SAV target before writing anything:
     * a blocked target (for example a directory of that name)
     * used to be discovered only after the side saves had
     * already overwritten the previous OBJET/ACTIV.SAV. */
    if (!dk_creator_join_path(save_path, sizeof(save_path),
                              st.out_dir, "PERSO.SAV") ||
        drak_path_replace_state_utf8(save_path) == 2 ||
        dk_creator_perso_aliases(st.game_dir, st.out_dir))
        return -1;

    /* Side saves first, then PERSO.SAV -- the original 1283:0154
     * order.  The scripted path previously wrote
     * PERSO.SAV first, so a missing/truncated.1sr template left
     * a fresh PERSO.SAV behind despite reporting failure. */
    if (dk_creator_write_side_saves(st.game_dir, st.out_dir) != 0)
        return -1;

    if (dk_creator_write_save(st.party, save_path) != 0)
        return -1;
    return 0;
}
