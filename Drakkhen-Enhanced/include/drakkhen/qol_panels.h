/* qol_panels.h -- QoL items 9-11 panels: inventory bulk
 * actions, spell grid, and quest journal.
 *
 * Spell names are the original names, unchanged; subtitles
 * sit alongside them.  The journal shows only verified state:
 * zone_sub and OBJET marker vars 0x01..0x10 bit 0, with the
 * recorded setter/transition locations from the mechanics
 * model.  Other script counters are explicitly unlabelled;
 * no objective text is fabricated for them.
 */
#ifndef DRAKKHEN_QOL_PANELS_H
#define DRAKKHEN_QOL_PANELS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "drakkhen/qol_inventory.h"
#include "drakkhen/records.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint8_t background;
    uint8_t border;
    uint8_t text;
    uint8_t heading;
    uint8_t disabled;
    uint8_t selected;
} qol_panel_palette_t;

qol_panel_palette_t qol_panel_palette(bool high_contrast);

/* ---- mouse hit tests (modal panels) ----
 * The modal panels (spells/journal/inventory/manual/saves)
 * draw at (8,8) sized 304x184 and used to ignore the mouse
 * entirely: clicks were suppressed so they could not fire in
 * the game, but nothing in the panel reacted either, so a
 * modern player clicking a spell or a save row got silence.
 * These pure helpers map a screen point to what is drawn
 * there; main.c owns the click actions. */
bool qol_panel_point_inside(int x, int y);
/* Spell index 1..23 whose drawn cell contains (x,y), else 0. */
int qol_spell_grid_cell_at(int x, int y);
/* Party member 0..3 whose inventory header row contains
 * (x,y) at the given overlay text scale (1 or 2), else -1.
 * Header rows start at y=24, stepping 9 (scale 1) or 13
 * (scale 2); the selected member's item list is drawn
 * below them. */
int qol_inventory_row_at(int x, int y, int text_scale);

/* ---- spell grid (item 10) ---- */

typedef struct {
    int member;
    int cursor; /* spell index 1..23 */
} qol_spell_grid_t;

typedef struct {
    bool alive;
    int level;
    int mp_cur;
    bool mp_cost_halved;
    unsigned class_mask;
    int selected_spell; /* record +0x55, 0 = weapon/none */
    bool weapon_mode;
} qol_caster_info_t;

typedef enum {
    QOL_SPELL_CASTABLE = 0,
    QOL_SPELL_DEAD,
    QOL_SPELL_WRONG_CLASS,
    QOL_SPELL_LEVEL_TOO_LOW,
    QOL_SPELL_NOT_ENOUGH_MP
} qol_spell_reason_t;

void qol_spell_grid_init(qol_spell_grid_t *grid, int member,
                         int selected_spell);
/* Move cursor by grid delta (columns = 5), clamped to 1..23.
 * Returns the new cursor. */
int qol_spell_grid_move(qol_spell_grid_t *grid, int dx, int dy);
qol_spell_reason_t qol_spell_grid_reason(const qol_caster_info_t *caster,
                                         int spell_index);
const char *qol_spell_reason_text(qol_spell_reason_t reason);
/* Detail line.  Original name first. */
int qol_spell_grid_format_detail(char *buf, size_t cap, int spell_index,
                                 const qol_caster_info_t *caster);
void qol_spell_grid_draw(const qol_spell_grid_t *grid,
                         const qol_caster_info_t *caster,
                         const char *caster_name,
                         uint8_t *fb, int fb_w, int fb_h,
                         const qol_panel_palette_t *palette,
                         int text_scale);

/* ---- quest journal (item 11) ---- */

typedef struct {
    int zone_sub;       /* 0..14 */
    bool markers[16];   /* vars 0x01..0x10 bit 0 */
} qol_journal_t;

int qol_journal_marker_count(const qol_journal_t *journal);
/* Verified next zone_sub transition text, or NULL at 14 /
 * out of range.  Script-only advances say so plainly. */
const char *qol_journal_next_transition(int zone_sub);
/* Multi-line journal text (no trailing newline).
 * snprintf-style return: the full length needed, so a
 * return >= cap means truncation; -1 on bad arguments.
 * zone_sub is clamped to 0..14 for display. */
int qol_journal_format(char *buf, size_t cap,
                       const qol_journal_t *journal);
void qol_journal_draw(const qol_journal_t *journal,
                      uint8_t *fb, int fb_w, int fb_h,
                      const qol_panel_palette_t *palette,
                      int text_scale);

/* ---- inventory panel (item 9) ---- */

typedef struct {
    int member;
    int target;
    qol_inventory_snapshot_t snapshot;
    char message[64];
    /* First line of the selected member's item list shown;
     * Up/Down scroll it, changing member resets it. */
    int item_scroll;
} qol_inventory_panel_t;

void qol_inventory_panel_init(qol_inventory_panel_t *panel, int member);
/* Closing the pack panel invalidates drop undo, so
 * undo cannot be used after intervening play.  Callers must
 * call this on every close/switch away from the panel. */
void qol_inventory_panel_close(qol_inventory_panel_t *panel);
/* Handle a panel key against the party records.  Keys:
 * Left/Right choose member, Tab chooses transfer target,
 * Up/Down scroll the selected member's item list,
 * D drop-all-unequipped, U undo, T transfer-all to target,
 * R repair worn armour.  Returns true when the key was
 * consumed.  Close keys are the caller's job. */
bool qol_inventory_panel_handle_key(qol_inventory_panel_t *panel,
                                    dk_char_record_t party[DK_PARTY_SIZE],
                                    int key,
                                    int key_left, int key_right,
                                    int key_tab);
void qol_inventory_panel_draw(const qol_inventory_panel_t *panel,
                              const dk_char_record_t party[DK_PARTY_SIZE],
                              uint8_t *fb, int fb_w, int fb_h,
                              const qol_panel_palette_t *palette,
                              int text_scale);

#ifdef __cplusplus
}
#endif
#endif
