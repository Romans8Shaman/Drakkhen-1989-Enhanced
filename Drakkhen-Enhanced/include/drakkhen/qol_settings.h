/* qol_settings.h -- QoL item 0: settings persistence (qol branch).
 *
 * Settings live outside the save-game format, in a plain
 * key=value text file (default "drakkhen-qol.cfg" in the
 * working directory; the DRAKKHEN_QOL_CONFIG environment
 * variable overrides the path, and an empty value disables
 * file I/O).  Unknown keys are ignored on load and preserved
 * verbatim on save; a UTF-8 BOM and inline #/; comments are
 * accepted; invalid values keep the previous/default value,
 * so a hand-edited or future file can never break startup.
 * Saves are atomic (tmp file + rename).  All defaults
 * reproduce the current qol build exactly.
 *
 * The SDL2 platform loads the file at drak_platform_init() and
 * saves it at drak_platform_shutdown(), interactive runs only:
 * headless runs and the stub platform never touch the file, so
 * scripted/deterministic behaviour is unchanged.  The
 * in-game settings panel (key O, below) edits
 * qol_settings_current() and the shutdown save persists it.
 */

#ifndef DRAKKHEN_QOL_SETTINGS_H
#define DRAKKHEN_QOL_SETTINGS_H

#include <stdbool.h>
#include <stddef.h>

#include "drakkhen/qol_av.h"
#include "drakkhen/qol_controls.h"
#include "drakkhen/qol_rules.h"
#include "drakkhen/qol_help.h"

#ifdef __cplusplus
extern "C" {
#endif

#define QOL_SETTINGS_DEFAULT_PATH "drakkhen-qol.cfg"
#define QOL_SETTINGS_ENV_PATH "DRAKKHEN_QOL_CONFIG"

typedef struct {
    /* Window: scale 0 means "the caller's scale" (every caller
     * passes 3, i.e. 960x600); 1..8 overrides it.  Fullscreen
     * is the borderless-desktop mode F11 / Alt+Enter toggles. */
    int window_scale;
    bool fullscreen;
    /* Audio: the sound engine renders music and SFX already
     * mixed, so only a master gain/mute can be applied without
     * changing the engine; there are deliberately no separate
     * music/SFX volumes to pretend otherwise. */
    int master_volume; /* 0..100, default 100 */
    bool mute;
    qol_controls_t controls;
    /* QoL 9-16.  Every default reproduces exactly:
     * graphics integer/square/nearest/100%, sound game volumes
     * with no mono/limiter/captions, movement run/strafe off,
     * difficulty all 100% (night 2/day, the value),
     * accessibility all off at text scale 1. */
    qol_graphics_settings_t graphics;
    qol_sound_settings_t sound;
    qol_movement_settings_t movement;
    qol_difficulty_settings_t difficulty;
    qol_accessibility_settings_t accessibility;
    qol_help_settings_t help; /* QoL 17-20 */
} qol_settings_t;

void qol_settings_defaults(qol_settings_t *out);
void qol_settings_sanitize(qol_settings_t *settings);

/* Path used when load/save get NULL: the environment override
 * if set (possibly "" = disabled), else the default filename.
 * The returned pointer is not owned by the caller. */
const char *qol_settings_default_path(void);

/* Load into *out, starting from defaults.  A NULL path uses
 * qol_settings_default_path(); an empty path disables I/O.
 * Returns true when a file was read; a missing/unreadable/
 * disabled file leaves *out at defaults and returns false. */
bool qol_settings_load(const char *path, qol_settings_t *out);

/* Write every setting as key=value (sanitised copy; the
 * caller's struct is not modified).  NULL/empty path as in
 * load.  Returns false when disabled or the file cannot be
 * written completely. */
bool qol_settings_save(const char *path,
                       const qol_settings_t *settings);

/* Process-wide current settings, read by the platform layer.
 * Starts at defaults; qol_settings_set_current sanitises.
 * Game-thread only: set_current/reset rewrite the whole
 * struct, so no other thread may read through the returned
 * pointer while they run. */
const qol_settings_t *qol_settings_current(void);
void qol_settings_set_current(const qol_settings_t *settings);
void qol_settings_reset_current(void);

/* The audio fields of the current settings, as one snapshot. */
typedef struct {
    int master_volume; /* 0..100 */
    bool mute;
    qol_sound_settings_t sound;
} qol_audio_settings_t;

/* Copy the current audio fields into *out.  Safe to call from
 * the SDL audio callback thread while the game thread calls
 * qol_settings_set_current/reset: the fields travel through a
 * single atomic word published by those setters, so the
 * callback always sees one consistent combination instead of
 * racing the game thread's whole-struct rewrite. */
void qol_settings_audio_snapshot(qol_audio_settings_t *out);

/* ---- in-game settings panel (key O) ----
 * Every setting the config file writes (62 keys: 50 plain
 * keys plus the 12 key_<action> bindings), editable without
 * hand-editing the file.  The modal panel the caller draws
 * has room for 9 rows at y=28+row*11, so the settings are
 * paged: 8 setting rows plus a final "MORE > PAGE n/8"
 * navigation row.  Up/Down choose a row (the caller wraps
 * the cursor over the 9 visible rows), Left/Right change
 * the chosen setting, Enter or a click cycles it forward,
 * and Left/Right/Enter/click on the navigation row turns
 * the page (Left goes back, the rest go forward, wrapping
 * at both ends).  The page is panel state kept here, so
 * this paging works through the caller's existing 9-row
 * cursor/click handling with no extra keys.  Every change
 * takes effect immediately through
 * qol_settings_current() and persists via the existing
 * platform shutdown save (qol_settings_save). */
#define QOL_SETTINGS_PANEL_ROWS 9 /* visible rows incl. nav */
#define QOL_SETTINGS_PANEL_PAGE_ROWS 8 /* settings per page */
#define QOL_SETTINGS_PANEL_COUNT 62 /* every cfg key */
#define QOL_SETTINGS_PANEL_PAGES \
    ((QOL_SETTINGS_PANEL_COUNT + QOL_SETTINGS_PANEL_PAGE_ROWS - 1) / \
     QOL_SETTINGS_PANEL_PAGE_ROWS)
/* Current page 0..QOL_SETTINGS_PANEL_PAGES-1.  Setting a
 * page wraps modulo the page count. */
int qol_settings_panel_page(void);
void qol_settings_panel_set_page(int page);
/* Config-file key for a setting index 0..COUNT-1
 * ("window_scale", "key_up", ...), or NULL out of range.
 * The panel covers exactly the keys qol_settings_save
 * writes; the tests compare the two sets. */
const char *qol_settings_panel_config_key(int index);
/* "LABEL: VALUE" for a setting by global index, or for a
 * visible row 0..8 on the current page (row 8 is the page
 * navigation row; rows past the last setting on the final
 * page read "-- END --"/"").  -1 on bad arguments. */
int qol_settings_panel_format_setting(char *buf, size_t cap,
                                      const qol_settings_t *settings,
                                      int index);
int qol_settings_panel_format_row(char *buf, size_t cap,
                                  const qol_settings_t *settings,
                                  int row);
/* Adjust in place: dir -1/+1 steps down/up (booleans go
 * off/on, numbers clamp at their ends), dir 0 toggles a
 * boolean or cycles a number/key binding forward, wrapping
 * at the top.  Key bindings cycle through bindable,
 * non-reserved keys, skipping keys other actions use, so
 * the 12 bindings stay distinct.  Sanitises.  Adjusting
 * the navigation row turns the page and leaves the
 * settings unchanged.  False on bad arguments or an empty
 * row past the last setting. */
bool qol_settings_panel_adjust_setting(qol_settings_t *settings,
                                       int index, int dir);
bool qol_settings_panel_adjust(qol_settings_t *settings,
                               int row, int dir);
/* Visible row containing screen point (x,y) in the modal
 * panel (8,8,304x184), else -1. */
int qol_settings_panel_row_at(int x, int y);

#ifdef __cplusplus
}
#endif

#endif /* DRAKKHEN_QOL_SETTINGS_H */
