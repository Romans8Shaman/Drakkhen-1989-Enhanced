/* sound_game.c -- game-side sound functions (segments 28f9 + 2e4f
 * + 13ad:1137 + 1f9d:0d9a).
 *
 * Faithful port of the engine's music control, options screens,
 * sound-event entry point, F9 mute toggle and record sound
 * trigger.  The original segment:offset of each function is kept in
 * its comment.  All audio goes through the platform sound API
 * (drakkhen/platform.h) instead of INT F0; the driver contract is
 * documented in port/src/sound/IFGM_CONTRACT.md.
 *
 * Quirks reproduced exactly (see the contract doc for the
 * disassembly evidence):
 *   - 1B0A == 1 means music MUTED and 1B09 == 1 means sound MUTED
 *     (both start 0 = unmuted); the options screen labels show the
 *     ACTION the key performs, so "Music ON" is displayed when
 *     music is muted.
 *   - The MB (speaker) branch of 0134 never restarts the music
 *     (the original pushes three words for the two-argument
 *     speaker command, so the command reads DX = 1 and the result
 *     stays 0).
 *   - The SFX tick interval IS the SFX id (the driver's AH=0C
 *     handler reads CL for both), so SFX durations scale with id.
 *   - Un-muting via the F9 toggle (13ad:1137) restores FULL volume,
 *     not the configured music volume.
 *   - sound_event (2e4f:0000) is DORMANT: it writes two variables
 *     nothing reads, and never produces sound.
 *
 * Argument order (headless DOSBox comparison): the
 * original far wrappers take (CX=value, SI=mask, DX=cmd), so the
 * disassembly call patterns read (1, 0, 0x1000) for "fade
 * interval 1" and (vol, 0, 0x8000) for "fade to vol".  The port's
 * platform API takes (mask, value, cmd) instead, so those calls
 * are written (0, 1, 0x1000) and (0, vol, 0x8000) here.  Passing
 * the original order through the platform API sets the music
 * volume to 0 and the music renders near-silent (peak ~88 vs
 * ~14,900 for the intro bank) -- do not "restore" it.
 */

#include "sound_game.h"

#include "drakkhen/bpe.h"
#include "drakkhen/engine_run.h"
#include "drakkhen/qol_log.h"
#include "drakkhen/qol_settings.h"
#include "drakkhen/text.h"

#include <stdio.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

/* ---- option-screen strings (byte-exact from the binary,
 * DS:0x3545-0x3622).  The leading spaces are layout: spaces are
 * transparent in the font renderer, so two draws at the same row
 * compose one line (a label, then a string whose leading spaces
 * position its text). ---- */
static const char k_str_volume_title[] = "             Volume";        /* 0x3545 */
static const char k_str_music[] = "Music";                             /* 0x3559 */
static const char k_str_f1_f2[] = "              F1 Less     F2 More"; /* 0x355F */
static const char k_str_sound[] = "Sound";                             /* 0x3581 */
static const char k_str_f3_f4[] = "              F3 Less    F4 More";  /* 0x3587 */
static const char k_str_exit[] = "Exit";                               /* 0x35A8 */
static const char k_str_esc[] = "              ESC";                   /* 0x35AD */
static const char k_str_f1[] = "F1";                                   /* 0x35BF */
static const char k_str_music_on[] = "       Music ON";                /* 0x35C2 */
static const char k_str_music_off[] = "       Music OFF";              /* 0x35D5 */
static const char k_str_f2[] = "F2";                                   /* 0x35E6 */
static const char k_str_sound_on[] = "       Sound ON";                /* 0x35E9 */
static const char k_str_sound_off[] = "       Sound OFF";              /* 0x35FC */
static const char k_str_f3[] = "F3";                                   /* 0x360D */
static const char k_str_volume[] = "       Volume";                    /* 0x3610 */
static const char k_str_esc_key[] = "ESC";                             /* 0x361E */
static const char k_str_exit_opt[] = "       Exit";                    /* 0x3622 */

/* ---- engine-state accessors (byte-exact) ---- */

/* DS:0x1B0A music-mute flag: byte-accessed in the original
 * (`cmpb $0x1,0x1b0a`); only the low byte is ever read or written. */
static bool music_muted(const dk_engine_state_t *eng)
{
    return (eng->unk_1b0a & 0xFFu) == 1u;
}

/* DS:0x1B09 sound-mute flag (u8). */
static bool sound_muted(const dk_engine_state_t *eng)
{
    return eng->unk_1b09 == 1;
}

/* DS:0x34F2 first-load flag: low byte of unk_34f0[1] (init 1). */
static bool first_load(const dk_engine_state_t *eng)
{
    return (eng->unk_34f0[1] & 0xFFu) != 0u;
}

static void clear_first_load(dk_engine_state_t *eng)
{
    /* Byte store: clears only the low byte. */
    eng->unk_34f0[1] = (uint16_t)(eng->unk_34f0[1] & 0xFF00u);
}

static bool is_adlib(const dk_engine_state_t *eng)
{
    return eng->sound_mode == DRAK_SOUND_ADLIB;
}

static bool is_speaker(const dk_engine_state_t *eng)
{
    return eng->sound_mode == DRAK_SOUND_SPEAKER;
}

/* The blocking sound screens below wait on last_scancode, which
 * only the input pump updates.  A quit request (window close)
 * or a reached headless frame cap produces no key, so without
 * this check those loops waited forever; every other engine
 * loop tests the same flags. */
static bool sound_loop_exit_requested(void)
{
    return dk_engine_quit_requested() ||
           dk_engine_frame_cap_reached();
}

/* ---- file loading ---- */

/* Join game_dir + '/' + name into out.  '/' works on Windows too. */
static bool join_game_path(char *out, size_t out_len, const char *game_dir,
                           const char *name)
{
    size_t dir_len;
    size_t name_len;
    size_t pos;
    bool slash;

    if (!game_dir || !name)
        return false;
    dir_len = strlen(game_dir);
    name_len = strlen(name);
    /* A trailing backslash is a separator only on Windows;
     * on POSIX it is part of the directory name. */
    slash = (dir_len == 0 || game_dir[dir_len - 1] == '/'
#ifdef _WIN32
             || game_dir[dir_len - 1] == '\\'
#endif
             );
    if (dir_len + (slash ? (size_t)0 : (size_t)1) + name_len + 1 > out_len)
        return false;
    memcpy(out, game_dir, dir_len);
    pos = dir_len;
    if (!slash)
        out[pos++] = '/';
    memcpy(out + pos, name, name_len + 1);
    return true;
}

/* Decode one chunk of a container file from the game directory,
 * through a small decoded-chunk cache.  Returns a
 * BORROWED buffer owned by the cache (valid until the next
 * load_chunk call; both callers copy out of it immediately --
 * the monster loader into the caller's buffer, the bank loader
 * into the platform, which copies) or NULL on failure.
 * drak_read_file resolves the basename case-insensitively
 * (exact, UPPER, lower, unique mixed case -- files.c), so the
 * lowercase table names find the uppercase shipped files (or a
 * mixed-case extraction) on case-sensitive filesystems.
 *
 * Why: every monster spawn re-read and re-decoded the whole
 * 214,682-byte MONS_VGA.8C1 (131 reads / 28.1 MB per
 * 10,000 frames, each with a failed exact-case fopen and a
 * directory scan), and music-bank reloads did the same to
 * MUSIC.8C1.  The cache is keyed by the full joined path +
 * chunk, so a different game directory never hits another
 * directory's entry; failures are not cached, so a missing or
 * corrupt file is retried (and fails) exactly as before.  The
 * one behaviour change: replacing a container file mid-process
 * is no longer picked up for chunks already cached -- the
 * original re-read from disk, but game files do not change
 * during play.  Bounded LRU: 8 entries (monster chunks are
 * <= ~17 KB, banks smaller), evicting the least recent. */
#define DK_CHUNK_CACHE_LEN 8
typedef struct {
    char path[DRAK_PATH_MAX];
    int chunk;
    uint8_t *data; /* NULL = empty slot */
    size_t len;
    unsigned long last_use;
} dk_chunk_cache_entry_t;
static dk_chunk_cache_entry_t g_chunk_cache[DK_CHUNK_CACHE_LEN];
static unsigned long g_chunk_cache_tick;

static const uint8_t *load_chunk(const char *game_dir, int file_index,
                                 int chunk, size_t *out_len)
{
    char path[DRAK_PATH_MAX];
    const char *name;
    uint8_t *file;
    size_t file_len = 0;
    uint8_t *decoded;
    size_t decoded_len = 0;
    dk_chunk_cache_entry_t *slot = NULL;
    int i;

    if (!game_dir || file_index < 0 ||
        file_index >= (int)DK_FILENAME_COUNT || chunk < 0)
        return NULL;
    name = dk_filenames[file_index];
    if (!join_game_path(path, sizeof(path), game_dir, name))
        return NULL;
    for (i = 0; i < DK_CHUNK_CACHE_LEN; i++) {
        dk_chunk_cache_entry_t *e = &g_chunk_cache[i];
        if (e->data && e->chunk == chunk &&
            strcmp(e->path, path) == 0) {
            e->last_use = ++g_chunk_cache_tick;
            if (out_len)
                *out_len = e->len;
            return e->data;
        }
        if (!slot || (!e->data && slot->data) ||
            (e->data && slot->data && e->last_use < slot->last_use))
            slot = e;
    }
    /* Read once, then decode once: a corrupt file
     * must not fall through to a different spelling's file. */
    file = drak_read_file(path, &file_len);
    if (!file)
        return NULL;
    decoded = bpe_container_decode_chunk(file, file_len, chunk,
                                         &decoded_len, NULL);
    free(file);
    if (!decoded)
        return NULL; /* failures are not cached */
    free(slot->data);
    memcpy(slot->path, path, strlen(path) + 1); /* join bounded it */
    slot->chunk = chunk;
    slot->data = decoded;
    slot->len = decoded_len;
    slot->last_use = ++g_chunk_cache_tick;
    if (out_len)
        *out_len = decoded_len;
    return decoded;
}

/* ---- 28f9 functions ---- */

/* 28f9:0009 -- load a chunk of mons_vga.8c1 (monster graphics). */
bool dk_sound_load_mons_chunk(dk_engine_state_t *eng, const char *game_dir,
                              int chunk, uint8_t *out_buf, size_t out_len)
{
    size_t decoded_len = 0;
    const uint8_t *decoded;

    (void)eng; /* 0009 touches no engine state. */
    if (!out_buf || out_len == 0)
        return false;
    decoded = load_chunk(game_dir, DK_FILE_MONS_VGA, chunk, &decoded_len);
    if (!decoded)
        return false;
    /* A chunk that does not fit is a failure, not a silent
     * truncation reported as success. */
    if (decoded_len > out_len)
        return false;
    memcpy(out_buf, decoded, decoded_len);
    return true;
}

/* 28f9:002a -- load a music bank. */
void dk_sound_load_bank(dk_engine_state_t *eng, const char *game_dir,
                        int file_index, int chunk)
{
    size_t bank_len = 0;
    const uint8_t *bank;
    bool ok;

    if (!first_load(eng)) {
        /* Stop the current music (skipped on the first load),
         * and any sounding SFX/song with it, so a bank
         * change cannot leave the old area's effect droning
         * over the new music. */
        if (is_adlib(eng))
            (void)drak_sound_music_cmd(0, 0, 0x40);
        else
            (void)drak_sound_music_cmd(0, 0, 0x41);
        (void)drak_sound_sfx_cmd(0, 0, 0x40);
    } else {
        clear_first_load(eng);
    }
    bank = load_chunk(game_dir, file_index, chunk, &bank_len);
    if (!bank)
        return; /* Failed decode: the music stays stopped. */
    /* The platform copies the bank (AH=06 + AH=04 for AdLib). */
    ok = drak_sound_load_music_bank(bank, bank_len);
    if (!ok)
        return; /* Invalid bank: the music stays stopped. */
    if (is_adlib(eng)) {
        if (!music_muted(eng)) {
            /* Fade in: restart+loop, fade interval 1, volume 0,
             * fade target = music volume. */
            (void)drak_sound_music_cmd(0, 0, 0xA0);
            (void)drak_sound_music_cmd(0, 1, 0x1000);
            (void)drak_sound_music_cmd(0, 0, 0x2000);
            (void)drak_sound_music_cmd(0, (uint16_t)eng->unk_1b0e, 0x8000);
        }
    } else {
        if (!music_muted(eng))
            (void)drak_sound_music_cmd(0, 0, 0xA1);
    }
}

/* 28f9:0108 -- play the area music for a zone (MA only, zone < 4). */
void dk_sound_play_area(dk_engine_state_t *eng, const char *game_dir,
                        unsigned int zone)
{
    if (is_adlib(eng) && zone < 4)
        dk_sound_load_bank(eng, game_dir, DK_FILE_MUSIC, (int)zone + 0x10);
}

/* 28f9:0134 -- music restart check (every 50 main-loop ticks). */
void dk_sound_music_check_restart(dk_engine_state_t *eng,
                                  const char *game_dir)
{
    uint16_t result;

    /* No sound engine (audio device failed) -- the
     * command would report 0xFFFF forever and reload the bank
     * from disk every check.  Stay silent instead. */
    if (drak_sound_driver() == 0)
        return;
    if (is_adlib(eng)) {
        result = drak_sound_music_cmd(0, 0, 0x10);
    } else {
        /* THE MB BUG (faithful reproduction): the original pushes
         * three words for the two-argument speaker command, so the
         * command reads DX = 1 (which tests no bits) and the
         * result stays 0.  The all-stopped test below therefore
         * never matches, and speaker music never restarts. */
        result = drak_sound_music_cmd(0, 0, 0x0001);
    }
    if (result == 0xFFFF)
        dk_sound_play_area(eng, game_dir, eng->save_globals.zone);
}

/* 28f9:0178 -- play song song_id (0-29). */
void dk_sound_play_song(dk_engine_state_t *eng, int song_id)
{
    if (sound_muted(eng) || song_id < 0 || song_id >= 0x1E)
        return;
    if (qol_settings_current()->sound.captions_enabled) {
        char caption[40];
        (void)snprintf(caption, sizeof(caption),
                       "[sound %d]", song_id);
        (void)dk_qol_log_capture(caption);
    }
    if (is_speaker(eng)) {
        /* MB: trigger the speaker SFX from the song->pattern
         * table (unk_34f0[5 + id], DS:0x34FA). */
        uint16_t pattern = eng->unk_34f0[5 + song_id];
        (void)drak_sound_sfx_cmd(0, pattern, 0x81);
    } else {
        /* MA: fade the music out, then play through the SFX layer. */
        (void)drak_sound_music_cmd(0, 1, 0x1000);
        (void)drak_sound_music_cmd(0, 0, 0x2000);
        (void)drak_sound_music_cmd(0, (uint16_t)eng->unk_1b0e, 0x8000);
        drak_sound_play_song(song_id);
    }
}

/* 28f9:01f8 -- load bank param (MA chunk = param+8, MB chunk =
 * param). */
void dk_sound_load_bank_index(dk_engine_state_t *eng, const char *game_dir,
                              int param)
{
    int chunk = param;

    if (is_adlib(eng))
        /* A param near INT_MAX overflowed the addition.  Clamp
         * to a chunk index the decoder rejects, like any other
         * out-of-range chunk. */
        chunk = (param > INT_MAX - 8) ? INT_MAX : param + 8;
    dk_sound_load_bank(eng, game_dir, DK_FILE_MUSIC, chunk);
}

/* Stop every SFX voice (AdLib AH=0C stop / speaker SFX
 * stop).  Songs play through the SFX layer on AdLib, so a
 * music stop or a sound mute that only stopped the music
 * voices left the current song/effect droning on -- the
 * reported buzz that mute/stop did not silence. */
static void stop_sfx(void)
{
    (void)drak_sound_sfx_cmd(0, 0, 0x40);
}

/* 28f9:022a -- stop the music (and, in this port, any
 * sounding SFX/song with it: see stop_sfx). */
void dk_sound_stop_music(dk_engine_state_t *eng)
{
    if (is_adlib(eng))
        (void)drak_sound_music_cmd(0, 0, 0x40);
    else
        (void)drak_sound_music_cmd(0, 0, 0x41);
    stop_sfx();
}

/* 28f9:0254 -- 1-byte `retf` stub (empty). */
void dk_sound_stub_0254(void)
{
}

/* 28f9:0255 -- 1-byte `retf` stub (empty). */
void dk_sound_stub_0255(void)
{
}

/* 28f9:0256 -- draw one option line at (0x57, row*8 + 0x91). */
void dk_sound_draw_option_line(int row, const char *text)
{
    dk_text_draw(0x57, row * 8 + 0x91, text);
}

/* 28f9:0281 -- volume screen. */
void dk_sound_volume_screen(dk_engine_state_t *eng)
{
    int music_vol = eng->unk_1b0e;
    int sfx_vol = eng->unk_1b10;
    bool done = false;

    dk_draw_options_box();
    dk_sound_draw_option_line(0, k_str_volume_title);
    dk_sound_draw_option_line(2, k_str_music);
    dk_sound_draw_option_line(2, k_str_f1_f2);
    dk_sound_draw_option_line(3, k_str_sound);
    dk_sound_draw_option_line(3, k_str_f3_f4);
    dk_sound_draw_option_line(4, k_str_exit);
    dk_sound_draw_option_line(4, k_str_esc);
    dk_eng_FUN_2b66_00e6(); /* present target, not stale fb */
    while (!done) {
        if (sound_loop_exit_requested())
            break;
        /* 4x retrace wait = the original's key-repeat pacing
         * (~67 ms per iteration); the input pump is the port's
         * equivalent of the keyboard ISR, which updated
         * last_scancode asynchronously. */
        dk_wait_retrace();
        dk_wait_retrace();
        dk_wait_retrace();
        dk_wait_retrace();
        dk_input_pump(eng);
        {
            uint8_t sc = eng->pointer_state.last_scancode;
            if (sc == 0x3C && music_vol < 0x7F) /* F2: music louder */
                music_vol++;
            if (sc == 0x3B && music_vol > 0) /* F1: music quieter */
                music_vol--;
            if (sc == 0x3E && sfx_vol < 0x7F) /* F4: SFX louder */
                sfx_vol++;
            if (sc == 0x3D && sfx_vol > 0) /* F3: SFX quieter */
                sfx_vol--;
            if (sc == 0x01) /* ESC */
                done = true;
        }
        if (music_vol != eng->unk_1b0e) {
            eng->unk_1b0e = (uint16_t)music_vol;
            (void)drak_sound_music_cmd(0, (uint16_t)music_vol, 0x2000);
        }
        if (sfx_vol != eng->unk_1b10) {
            eng->unk_1b10 = (uint16_t)sfx_vol;
            (void)drak_sound_sfx_cmd(0, (uint16_t)sfx_vol, 0x2000);
            dk_sound_play_song(eng, 0x0B); /* preview song 11 */
        }
    }
}

/* 28f9:03c8 -- sound options screen. */
void dk_sound_options_screen(dk_engine_state_t *eng)
{
    bool done = false;
    uint8_t max_key = 0x3E; /* F4 on MB (the F3 row is not drawn,
                             * but F3/F4 still exit the wait loop) */
    uint8_t sc;

    dk_inventory_enter_save();
    dk_set_overlay_mode(0x40);
    dk_wait_retrace();
    dk_copy_visible_page();
    dk_draw_options_box();
    dk_11dc_073f(2);
    dk_11dc_073f(0xDE);
    /* The labels show the ACTION: "Music ON" is displayed when
     * music is muted (press F1 to turn it on). */
    if (music_muted(eng)) {
        dk_sound_draw_option_line(0, k_str_f1);
        dk_sound_draw_option_line(0, k_str_music_on);
    } else {
        dk_sound_draw_option_line(0, k_str_f1);
        dk_sound_draw_option_line(0, k_str_music_off);
    }
    if (sound_muted(eng)) {
        dk_sound_draw_option_line(1, k_str_f2);
        dk_sound_draw_option_line(1, k_str_sound_on);
    } else {
        dk_sound_draw_option_line(1, k_str_f2);
        dk_sound_draw_option_line(1, k_str_sound_off);
    }
    if (is_adlib(eng)) {
        dk_sound_draw_option_line(2, k_str_f3);
        dk_sound_draw_option_line(2, k_str_volume);
        max_key = 0x3D; /* F3 */
    }
    dk_sound_draw_option_line(4, k_str_esc_key);
    dk_sound_draw_option_line(4, k_str_exit_opt);
    dk_eng_FUN_2b66_00e6(); /* present target, not stale fb */
    /* Wait for F1/F2/(F3/F4) or ESC.  The original is a busy loop
     * on last_scancode (the keyboard ISR updates it); the port
     * pumps input and paces the loop with a retrace wait. */
    while (!done) {
        if (sound_loop_exit_requested())
            break;
        dk_input_pump(eng);
        sc = eng->pointer_state.last_scancode;
        if ((sc > 0x3A && sc <= max_key) || sc == 0x01)
            done = true;
        else
            dk_wait_retrace();
    }
    sc = eng->pointer_state.last_scancode;
    if (sound_loop_exit_requested()) {
        /* Leaving because of a quit/cap, not a key: the stale
         * scancode must not toggle anything on the way out. */
    } else if (sc == 0x3B) { /* F1: toggle music mute */
        eng->unk_1b0a = (uint16_t)(eng->unk_1b0a ^ 1u);
        if (music_muted(eng))
            dk_sound_stop_music(eng);
    } else if (sc == 0x3C) { /* F2: toggle sound mute */
        eng->unk_1b09 = (uint8_t)(eng->unk_1b09 ^ 1u);
        if (sound_muted(eng))
            stop_sfx(); /* muting silences what is sounding */
    } else if (sc == 0x3D) { /* F3: volume screen */
        dk_sound_volume_screen(eng);
    }
    /* Wait for the key to be released (last_scancode == 0). */
    do {
        dk_input_pump(eng);
        dk_wait_retrace();
    } while (eng->pointer_state.last_scancode != 0 &&
             !sound_loop_exit_requested());
    dk_draw_options_box();
    dk_eng_FUN_2b66_00e6(); /* present target, not stale fb */
    dk_draw_options_box();
    dk_set_overlay_mode(0);
    dk_inventory_exit_restore();
}

/* 28f9:0585 -- empty stub, called with (event_id, 0) -- vestigial
 * no-op. */
void dk_sound_stub_0585(int event_id, int unused)
{
    (void)event_id;
    (void)unused;
}

/* ---- 2e4f functions ---- */

/* 2e4f:0000 -- sound_event.  DORMANT in the shipped engine: it
 * writes the event id to DS:0x4666 and a priority to DS:0x007F, and
 * neither variable is read anywhere; its only call sites are DOS
 * error paths passing the DOS error code.  Ported faithfully as a
 * state-setter; it never produces sound. */
uint16_t dk_sound_event(dk_engine_state_t *eng, int16_t event_id)
{
    int16_t priority;

    if (event_id >= 0) {
        if (event_id > 0x58)
            event_id = 0x57;
        eng->unk_4666 = (uint16_t)event_id;
        /* Sign-extended byte from the priority table. */
        priority = (int16_t)(int8_t)eng->sound_priority_table[event_id];
    } else {
        if (event_id >= -0x23) {
            eng->unk_4666 = 0xFFFF;
            priority = (int16_t)(-event_id);
        } else {
            event_id = 0x57;
            eng->unk_4666 = (uint16_t)event_id;
            priority = (int16_t)(int8_t)eng->sound_priority_table[event_id];
        }
    }
    /* DS:0x007F holds the priority as a little-endian u16. */
    eng->unk_007f[0] = (uint8_t)(priority & 0xFF);
    eng->unk_007f[1] = (uint8_t)((priority >> 8) & 0xFF);
    return 0xFFFF;
}

/* 2e4f:003b -- 1-byte `retf` stub (empty). */
void dk_sound_stub_2e4f_003b(void)
{
}

/* ---- 13ad:1137 ---- */

/* 13ad:1137 -- F9 mute toggle.  Flips BOTH mute flags; if music is
 * now muted, stops the music, else restarts it.  QUIRK: the
 * restart restores FULL volume (0x7F), not the configured music
 * volume -- the driver's 0x80 restart resets channel volume, and
 * this path performs no fade/volume restore. */
void dk_sound_toggle_mute(dk_engine_state_t *eng)
{
    eng->unk_1b0a = (uint16_t)(eng->unk_1b0a ^ 1u);
    eng->unk_1b09 = (uint8_t)(eng->unk_1b09 ^ 1u);
    if (music_muted(eng)) {
        dk_sound_stop_music(eng); /* also silences SFX */
    } else if (sound_muted(eng)) {
        /* Flags were out of sync: this flip muted sound
         * while unmuting music, so silence the SFX too. */
        stop_sfx();
        if (is_adlib(eng))
            (void)drak_sound_music_cmd(0, 0, 0xA0);
        else
            (void)drak_sound_music_cmd(0, 0, 0xA1);
    } else if (is_adlib(eng)) {
        (void)drak_sound_music_cmd(0, 0, 0xA0);
        if (qol_settings_current()->sound
                .f9_restore_configured_volume) {
            int configured = qol_sound_volume_127(
                qol_settings_current()->sound.music_volume_percent);
            (void)drak_sound_music_cmd(
                0,
                (uint16_t)(configured >= 0 ? configured
                                           : eng->unk_1b0e),
                0x2000);
        }
    } else {
        (void)drak_sound_music_cmd(0, 0, 0xA1);
    }
    if (qol_settings_current()->sound.captions_enabled)
        (void)dk_qol_log_capture(music_muted(eng)
                                     ? "[sound muted]"
                                     : "[sound unmuted]");
    /* Wait for the F9 key (scancode 0x43) to be released.  The
     * original is a busy loop on last_scancode (the keyboard ISR
     * updates it); the port pumps input and paces the loop with a
     * retrace wait. */
    do {
        dk_input_pump(eng);
        dk_wait_retrace();
    } while (eng->pointer_state.last_scancode == 0x43 &&
             !sound_loop_exit_requested());
}

/* ---- 1f9d:0d9a ---- */

/* The per-monster u16 table at DS:0x57FA, indexed by the monster
 * record's byte at +0x4E.  In the state struct it is the named
 * field monster_anim_counter[4] (indices 0..3); larger indices
 * spill into the u16 fields at 0x5802..0x5812, exactly as in the
 * original's flat DGROUP -- see the sprite_timer comment in
 * world.c.  So address it through dk_eng_dgroup_ptr(), not through
 * the unk_54f2 scratch array: the table starts at unk_54f2+0x308,
 * four bytes past that array's declared end (0x304), and MinGW
 * GCC 13.2 flags the memcpy as -Wstringop-overflow under the
 * project's -Werror (Linux GCC 13.3 does not).  Same addresses,
 * same behaviour for every index; only the base expression
 * changes.  (Windows-build fix, 2026-11-28.) */
#define MONSTER_TABLE_OFFSET 0x57FAu

static void monster_table_set(dk_engine_state_t *eng, uint8_t idx,
                              uint16_t value)
{
    uint8_t *slot = dk_eng_dgroup_ptr(eng,
        (uint16_t)(MONSTER_TABLE_OFFSET + 2u * idx));
    uint16_t v = value;

    /* memcpy: the slot is u16-aligned (0x57FA is even, 2*idx is
     * even) but the base is a byte pointer, so stay explicit. */
    memcpy(slot, &v, sizeof(v));
}

/* 1f9d:0d9a -- sound trigger for a record: play song 23, set the
 * record's table entry to 0x32 (50), set record byte +0x22 to 1.
 * No call sites in the shipped engine (dead code or called via a
 * pointer); ported faithfully per the subsystem map. */
void dk_sound_trigger_record(dk_engine_state_t *eng, uint8_t *record)
{
    uint8_t idx;

    if (!record)
        return;
    dk_sound_play_song(eng, 0x17);
    idx = record[0x4E];
    monster_table_set(eng, idx, 0x32);
    record[0x22] = 1;
}
