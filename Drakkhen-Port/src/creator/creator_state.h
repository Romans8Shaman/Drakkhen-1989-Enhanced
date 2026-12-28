/* creator_state.h -- the creator's flattened DGROUP (internal).
 *
 * The original is a 16-bit large-model program: its game state lives
 * in DGROUP (segment 0x16B8) as scattered globals addressed by DS
 * offsets.  This struct is that state, flattened: one struct, plain
 * fields, with the original DS address in a comment per field so
 * each one can be checked against the decompile.  UI-only state
 * (framebuffers, loaded assets) lives here too; the pure-logic path
 * (dk_creator_build_party) only touches the party/roll fields.
 *
 * Two buffers mirror the original's double-buffering:
 *   fb_draw -- DAT_16b8_1894, the buffer game code draws into.
 *   fb_bg   -- DAT_16b8_216C, the 64,000-byte background workspace
 *              (the decoded scene image is composed there, then
 *              copied to fb_draw by 15a4:0006).
 * Presenting copies fb_draw into the platform framebuffer and calls
 * drak_present() (13e9:00ec in the original).
 */

#ifndef DRAKKHEN_CREATOR_STATE_H
#define DRAKKHEN_CREATOR_STATE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "drakkhen/assets.h"
#include "drakkhen/creator.h"
#include "drakkhen/platform.h"
#include "drakkhen/records.h"
#include "drakkhen/save.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    /* ---- party + creation state (the save's inputs) ---- */
    dk_char_record_t party[DK_PARTY_SIZE]; /* DS:1AF0, 4 x 0x19A */
    int edited;              /* edited char index (edited_char_ptr
                                DS:217C: 0x1AF0 + edited * 0x19A) */
    uint8_t rolled[6];       /* DS:218A: the six rolled stat values */
    uint8_t chars_created;   /* DS:1AEC: characters finished so far */
    uint8_t stat_bonus;      /* DS:2158: added to every stat roll
                                (1794 sets it to 0 -- rolls are pure
                                4d6-drop-lowest) */
    uint8_t abort;           /* DS:215A: set to abort creation */
    uint8_t hp_rolled;       /* DS:2190: 1 once 0fe5 has run */
    uint8_t roll_state;      /* DS:2192: stat-roll state machine
                                (0 fresh, 1-2 re-rolled, 3 done) */
    uint8_t satisfied;       /* DS:21AC: "Satisfied?" dialog pending */
    uint8_t assigning;       /* DS:2180: a rolled value is picked */
    uint8_t stat_list;       /* DS:2198: the stat list is the active
                                picker list (set by 0dd7 for the
                                whole assignment screen; distinct
                                from 2180, which toggles per drag) */
    uint8_t selected_value;  /* DS:21A6: picked rolled-value index
                                (9 = none) */
    uint8_t portrait;        /* DS:21A8: edited char's portrait id */
    uint16_t portraits[4];   /* DS:219E: portrait id per character
                                (u16 entries -- 0b23 reads them as
                                words; values are 0..7) */
    uint8_t sex_offset;      /* DS:1AE6: 0 male, 4 female (portrait
                                and class-name offset) */
    uint8_t name_done;       /* DS:1AEE: name input finished */
    uint8_t cursor_flag;     /* DS:0312: stat-list cursor state */

    /* ---- 055d screen phase flags ---- */
    uint8_t phase_sex;       /* DS:2168: sex list visible */
    uint8_t phase_name;      /* DS:216A: name input pending */
    uint8_t phase_stats;     /* DS:2182: class/stat list visible */
    uint8_t viewing_other;   /* DS:2176: viewing another character */
    uint8_t blink;           /* DS:2174: cursor blink counter */
    /* Class-availability tables (DS:1ACA female, DS:1AD4 male):
     * taken[sex][class] = 1 once a character of that sex has taken
     * the class -- each (sex, class) combination can be chosen
     * only once per party.  u16 entries (03c1/1794 read and clear
     * them as words).  Cleared per party by 1794. */
    uint16_t taken_female[4];
    uint16_t taken_male[4];

    /* ---- exit ---- */
    /* Set by dk_creator_exit (02cb); every UI loop checks it and
     * unwinds to main, which shuts down.  The original calls
     * exit(0) from inside the loops; the port unwinds instead so
     * main() can free the buffers and close the platform. */
    bool quit;

    /* ---- config ---- */
    uint8_t lang;            /* DS:0310: text layout variant
                                (1f2a sets 1; 0/2/3 shift columns) */
    uint8_t hard_disk;       /* DS:030A: nonzero = hard-disk install */
    uint8_t config_byte;     /* DS:030C: DRK file's first byte
                                (5 -> VGA filename table) */
    uint8_t drive_choice;    /* DS:21B0: save-drive choice (1/2/3) */
    uint16_t sound_mode;     /* DS:2184: 0x4D41 AdLib / 0x4D42 speaker */
    uint8_t music_muted;     /* DS:030E: F9 mute flag (0116 toggle) */
    bool music_started;      /* intro bank loaded + started (20f3);
                                false when audio is unavailable */

    /* ---- input state (keyboard ISR / pointer) ---- */
    uint8_t last_scancode;   /* DS:1208: last key scancode (0 none) */
    /* Port-only key-press queue for name entry: a fast tap can
     * deliver key-down and key-up in the same pump drain, which
     * the level-only last_scancode would lose before the text
     * input loop ever saw it.  Presses are queued here and
     * consumed by dk_creator_input_text; cleared on entry so a
     * key from an earlier screen cannot type into the name. */
    uint8_t key_queue[16];
    uint8_t key_queue_head;
    uint8_t key_queue_count;
    /* Port-only: set by dk_creator_input_text when ESC ended
     * name entry with an empty name, so the caller can ask to
     * quit.  last_scancode cannot carry this: a fast ESC tap's
     * key-up can clear it in the text-box tick before the
     * caller looks. */
    bool input_esc;
    uint8_t dir_bits;        /* DS:120A: 1 up, 2 down, 4 left,
                                8 right, 0x80 stick button 1 /
                                W-position/Space/Insert keys;
                                Home/PgUp/End/PgDn set the
                                diagonal pairs 5/9/6/10
                                (key table DS:11C1) */
    uint8_t key_state_120c;  /* DS:120C: the key table's 0x40-flag
                                entries write direction bits here
                                instead of DS:120A (scancode 0x11
                                -> 1, 0x2D -> 2, 0x20 -> 8; the
                                0x1E -> 4 entry is unreachable,
                                shadowed by the earlier 0x1E
                                button entry, first match wins).
                                No creator code reads DS:120C --
                                it is the low byte of the
                                buttons_a word in the shared
                                input layout, dead state in both
                                programs -- but the pump maintains
                                it faithfully */
    int ptr_x, ptr_y;        /* DS:120E/1210: pointer position */
    uint8_t mouse_buttons;   /* DS:1212: button level word --
                                1 = mouse-right / stick button 1 /
                                W-position/Space/Delete,
                                2 = mouse-left / stick button 2 /
                                Q-position/Insert,
                                3 = both (mouse table DS:1130,
                                stick handler 132f:02c2) */
    uint8_t mouse_src;       /* mouse contribution to mouse_buttons
                                (the original overwrote DS:1212 per
                                handler, last writer wins; the port
                                ORs mouse + stick + keyboard, as
                                the engine pump does) */
    uint8_t joy_src;         /* stick contribution to mouse_buttons */
    uint8_t kb_src;          /* keyboard button-key contribution
                                (ISR key table DS:11C1: Q-position/
                                Insert -> 2, W-position/Space/
                                Delete -> 1) */
    int ptr_accel_shift;     /* DS:1216: pointer accel shift 0..2 */
    int ptr_accel_count;     /* DS:1218: steps at the current shift */
    /* Pointer-step timer: the original stepped the
     * pointer from the 54.623 Hz timer callback (132f:02c2 ->
     * 0328; PIT divisor DS:1A14 = 0x1555, callbacks every 4th
     * PIT tick, reload DS:1A16 = 3), asynchronously in every
     * foreground loop.  The port accumulates elapsed time in
     * the pump instead: ptr_step_accum is the sub-step remainder
     * in scaled units (elapsed_ms * 1193182; one step per
     * 21844 * 1000 units, the exact rational period), and
     * ptr_clock_ms/ptr_clock_valid are the last real-clock
     * sample.  While scripted input is active the pump advances
     * exactly one virtual timer tick per pump instead of reading
     * the clock, so headless schedules stay deterministic. */
    uint64_t ptr_step_accum;
    uint32_t ptr_clock_ms;
    bool ptr_clock_valid;

    /* ---- video ---- */
    uint8_t *fb_draw;        /* 64,000-byte draw buffer (DAT 1894) */
    uint8_t *fb_bg;          /* 64,000-byte background buffer (216C) */
    /* When set, the drawing primitives target fb_bg instead of
     * fb_draw -- this is the 1140 buffer swap (DAT 1894 := 216C
     * while the creation screen is redrawn onto the background). */
    bool draw_on_bg;
    uint8_t text_color;      /* current font color (1634:00d5) */

    /* ---- loaded assets ---- */
    dk_font_t font;          /* the SPOC_VGA text font */
    bool font_loaded;
    uint8_t *spoc;           /* decoded SPOC_VGA.6C0 image */
    size_t spoc_len;
    const uint8_t *sprites;  /* blob 0: sprite table + data */
    const uint8_t *scene;    /* blob 1: background scene image */
    /* 4000-byte scene-decoder output (DAT 2178, the 15e5:01b8
     * scratch blob holding one decimated portrait frame). */
    uint8_t *scene_buf;
    drak_color palette[256]; /* installed palette (GAME.6AL) */

    /* ---- paths ---- */
    char game_dir[DRAK_PATH_MAX];      /* where the original files live */
    char out_dir[DRAK_PATH_MAX];       /* where saves are written */

    /* ---- scripted mode ---- */
    bool scripted;           /* true: no window, no input waits */
    const dk_creator_script_t *script; /* the driving script */
} dk_creator_state_t;

/* ---- file helpers (creator_files in creator_logic.c) ---- */

/* Join dir + name into out (out_len bytes); returns false if it
 * does not fit, or if dir or name is empty. */
bool dk_creator_join_path(char *out, size_t out_len,
                          const char *dir, const char *name);

/* True when PERSO.SAV in out_dir is the same existing file as
 * OBJET.SAV / ACTIV.SAV there or as a .1sr template in
 * game_dir: writing the save set would overwrite one member
 * with another's bytes, so callers fail before writing. */
bool dk_creator_perso_aliases(const char *game_dir,
                              const char *out_dir);

/* Read a game file (DOS filenames are case-insensitive; the
 * shipped files are uppercase, the creator's table names
 * lowercase, an extraction may be mixed case -- drak_read_file
 * resolves all of these, see files.c).  Returns a malloc'd
 * buffer or NULL. */
uint8_t *dk_creator_read_game_file(dk_creator_state_t *st,
                                   const char *name, size_t *out_len);

/* ---- pure logic (creator_logic.c; declared in creator.h) ---- */

/* 12ad:0047 -- point-in-rect search: returns the 1-based index of
 * the first rect containing (x, y), or 0. */
int dk_creator_rect_search(int x, int y,
                           const dk_zone_rect_t *rects, int count);

/* ---- drawing (creator_draw.c) ---- */
void dk_creator_draw_init(dk_creator_state_t *st);
void dk_creator_draw_shutdown(dk_creator_state_t *st);
/* Present the draw buffer (13e9:00ec). */
void dk_creator_present(dk_creator_state_t *st);
/* Next retrace-grid deadline (70.086 Hz) after a present;
 * pure, so tests can pin the pacing rule. */
uint64_t dk_creator_present_deadline_us(uint64_t prev_deadline_us,
                                        uint64_t now_us);
/* Copy the background buffer onto the draw buffer (15a4:0006). */
void dk_creator_bg_to_draw(dk_creator_state_t *st);
/* Copy the draw buffer onto the background buffer. */
void dk_creator_draw_to_bg(dk_creator_state_t *st);
/* Rect fill (15dc:0008) and line (15ae:0002) on the draw buffer. */
void dk_creator_fill_rect(dk_creator_state_t *st, int x0, int y0,
                          int x1, int y1, uint8_t color);
void dk_creator_draw_line(dk_creator_state_t *st, int x0, int y0,
                          int x1, int y1, uint8_t color);
/* Text (1634:0010/00d5/012d): set color, draw a string, measure. */
void dk_creator_text_color(dk_creator_state_t *st, uint8_t color);
void dk_creator_draw_text(dk_creator_state_t *st, int x, int y,
                          const char *text);
int dk_creator_text_width(dk_creator_state_t *st, const char *text);
/* Text wrappers (12ad:0001/0021): draw string / draw number. */
void dk_creator_draw_text_at(dk_creator_state_t *st, int x, int y,
                             const char *text);
void dk_creator_draw_number_at(dk_creator_state_t *st, int x, int y,
                               int value);
/* Sprite blit (1558:018e): draw sprite `id` with its bottom edge at
 * (x, y).  Bit 0x8000 of id flips horizontally; 0x4000 draws the
 * full-screen background image. */
void dk_creator_draw_sprite(dk_creator_state_t *st, int id, int x, int y);
/* Same blit, but from an explicit sprite blob (used by 0ba4 to draw
 * sprite 0 of the scene decoder's output buffer). */
void dk_creator_draw_sprite_blob(dk_creator_state_t *st,
                                 const uint8_t *blob, size_t blob_len,
                                 int id, int x, int y);
/* Draw the background image (sprite 0x4000 from blob 1) onto the
 * background buffer (main's 1558:018e call). */
void dk_creator_draw_background(dk_creator_state_t *st);
/* Clip rectangle (1558:0168/017b). */
void dk_creator_clip_x(int x0, int x1);
void dk_creator_clip_y(int y0, int y1);
/* Rect copy between buffers (15a9:0000). */
void dk_creator_copy_rect(dk_creator_state_t *st,
                          const uint8_t *src, int sx, int sy,
                          uint8_t *dst, int dx, int dy,
                          int w, int h);
/* Centered text (103c:18f1). */
void dk_creator_draw_text_centered(dk_creator_state_t *st, int y,
                                   const char *text);
/* Double-line box (103c:0007). */
void dk_creator_draw_box(dk_creator_state_t *st, int x0, int y0,
                         int x1, int y1);

/* ---- input (creator_input in creator_ui.c) ---- */
/* Pump platform events into the state's input fields (the keyboard
 * ISR + pointer poll, flattened), then apply any pointer steps
 * the 54.623 Hz timer owes (real elapsed time interactively, one
 * virtual tick per pump while scripted input is active -- so the
 * pointer also moves during the bare pump waits, as the
 * original's asynchronous callback did).  Returns false on quit. */
bool dk_creator_pump_input(dk_creator_state_t *st);
/* Pace one iteration of a bare pump wait (wait-release, message/
 * disk/drive/abort/name-release/F9/view-char holds): sleep 1 ms
 * so the wait does not spin a core, but only while interactive
 * and unscripted -- drak_input_wait_sleep_ms already no-ops
 * while scripted input is active or headless, and st->scripted
 * (--script mode) is excluded here, so deterministic pump
 * schedules and the 54.623 Hz pointer-step accumulator (which
 * applies steps owed for the slept time at the next pump) are
 * unchanged. */
void dk_creator_input_wait_sleep(dk_creator_state_t *st);
/* Advance the pointer-step timer by elapsed_ms of virtual time,
 * applying one 132f:0328 step per whole 18.307 ms period owed
 * (exact rational rate 1193182 / (5461 * 4) Hz, remainder kept).
 * Returns the number of steps applied.  The pump calls this with
 * real elapsed time; tests call it directly for deterministic
 * rate/accel counts. */
int dk_creator_pointer_advance_ms(dk_creator_state_t *st,
                                  uint32_t elapsed_ms);
/* Wait until no key/button is pressed (the original's
 * `do {} while (DAT_16b8_1212 != 0)` loops). */
void dk_creator_wait_release(dk_creator_state_t *st);
/* The 0116 present+poll step every UI loop iteration performs:
 * redraw the party portraits, run the view-char check, present,
 * handle the F9 music toggle.  Its pump applies the pointer
 * steps the 54.623 Hz timer owes; it also ticks the sound
 * sequencer. */
void dk_creator_ui_tick(dk_creator_state_t *st);

/* ---- UI flows (creator_ui.c) ---- */
/* 103c:055d -- the main creation screen (class/sex/name). */
void dk_creator_screen_create(dk_creator_state_t *st);
/* 103c:0dd7 -- the stat-assignment screen. */
void dk_creator_screen_assign(dk_creator_state_t *st);
/* 103c:0ba4 -- roll the stats with the dice/portrait animation. */
void dk_creator_roll_with_animation(dk_creator_state_t *st);
/* 103c:0a89 -- the dice slide-out animation. */
void dk_creator_dice_out(dk_creator_state_t *st);
/* 103c:1140 -- redraw the creation screen. */
void dk_creator_redraw(dk_creator_state_t *st);
/* 103c:1703 -- "Group completed, keep these characters?" */
bool dk_creator_confirm_keep(dk_creator_state_t *st);
/* 103c:192f -- modal message box (3 layouts). */
void dk_creator_message_box(dk_creator_state_t *st, const char *text,
                            int layout);
/* 103c:0195 -- YES/NO dialog; returns 1 YES, 2 NO, 0/neg none. */
int dk_creator_yes_no(dk_creator_state_t *st);
/* 103c:03c1 -- list picker; returns the picked index or -1. */
int dk_creator_pick_list(dk_creator_state_t *st, int count);
/* 103c:15aa -- view another character's sheet while clicked. */
void dk_creator_view_char(dk_creator_state_t *st);
/* 103c:163c -- clear the edited character's stats. */
void dk_creator_clear_stats(dk_creator_state_t *st);
/* 103c:0997 -- draw the five rolled values. */
void dk_creator_draw_rolled(dk_creator_state_t *st, int x, int y);
/* 103c:0b23 -- draw the created characters' portraits. */
void dk_creator_draw_party(dk_creator_state_t *st);
/* 103c:0219 -- clear the message area. */
void dk_creator_clear_message_area(dk_creator_state_t *st);
/* 12f7:0004 -- text/name input; returns the entered length. */
int dk_creator_input_text(dk_creator_state_t *st, int x, int y,
                          char *buf, int max_len, bool accented);
/* 103c:034e -- the text-box redraw callback (also the rand spin). */
void dk_creator_text_box(dk_creator_state_t *st, int x, int y,
                         const char *text);
/* 103c:024a -- "Are you sure ( Y - N )?"  Shows the prompt and waits
 * for Y or N; returns 0 for N, nonzero for Y.  (The decompile shows
 * an infinite loop with the key handling lost; the real behavior
 * is a Y/N wait, matching how 02cb uses the result.) */
int dk_creator_confirm_abort(dk_creator_state_t *st);
/* 103c:02cb -- exit path (1 = abort from ESC, 0 = normal).  With
 * abort=1 it asks 024a first; if the user says N it returns
 * without doing anything.  Otherwise it sets st->quit (the
 * original calls exit(0) here; the port unwinds to main instead). */
void dk_creator_exit(dk_creator_state_t *st, int abort);
/* 103c:1c63 -- disk-error handler: shows the insert-disk message
 * for `path` and waits for a key, then returns so the caller can
 * retry.  (The decompile shows an infinite loop; the real handler
 * returns to its caller after the key press -- the callers that
 * retry in a loop are 1a8c and 1283:0154.) */
void dk_creator_disk_error(dk_creator_state_t *st, const char *path);

/* ---- driver + save flow (creator_main.c) ---- */
/* 103c:0068 -- load + brighten (raw < 0x3B gets +5, entry 0
 * included) + install the 256-entry palette. */
bool dk_creator_load_palette(dk_creator_state_t *st, const char *name);
/* 103c:1794 -- create all four characters (interactive). */
void dk_creator_create_party(dk_creator_state_t *st);
/* 1283:0154 -- the post-creation save flow (drive prompt, copy the
 * .1sr templates, write PERSO.SAV).  Returns nonzero on success. */
int dk_creator_save_flow(dk_creator_state_t *st);
/* 1283:0004 -- the drive-selection screen. */
int dk_creator_drive_screen(dk_creator_state_t *st);
/* 103c:1da9 -- check the drk1..drk8 marker files exist. */
bool dk_creator_check_disks(dk_creator_state_t *st);
/* 103c:1f9d -- find the config file (first drk file that opens). */
bool dk_creator_find_config(dk_creator_state_t *st, uint8_t *byte_out);
/* 164f:0006 -- a libc helper in the original, not sound; kept as
 * a no-op.  The creator's only sound is its music (below). */
void dk_creator_sound_event(int id);
/* 20f3 music load/start: intro file (filename-table entry 17)
 * chunk 3 (AdLib) / chunk 1 (speaker), started with cmd
 * 0xA0 + volume 0x7F (AdLib) / 0xA1 (speaker).  Returns false
 * (creator stays silent) when audio or the bank is unavailable. */
bool dk_creator_music_start(dk_creator_state_t *st,
                            const char *intro_name);
/* Stop the creator music (cmd 0x40, as after 1794 and in 02cb).
 * No-op when it never started. */
void dk_creator_music_stop(dk_creator_state_t *st);

/* ---- packed scene decoder (scene.c) ---- */
/* 15e5:01b8 -- decode sprite `item` from `blob` at reveal `frame`
 * (0..14) into `out` (a 4000-byte buffer), producing a one-sprite
 * blob whose sprite 0 is the progressively revealed image.  Returns
 * (output write offset & 0xF), like the original (the creator
 * ignores the return value).  See scene.c for the full format. */
unsigned dk_creator_scene_decode(int item, int frame,
                                 const uint8_t *blob, size_t blob_len,
                                 uint8_t *out, size_t out_len);

#ifdef __cplusplus
}
#endif

#endif /* DRAKKHEN_CREATOR_STATE_H */
