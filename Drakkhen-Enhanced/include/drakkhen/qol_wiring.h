/* qol_wiring.h -- wiring for the QoL surfaces that
 * were libraries only (save slots/quicksave/autosave, item
 * compare, enemy hover, message-log capture, in-game load
 * hook).  Pure helpers + two pending-event flags live here so
 * they are unit-testable without the engine; src/engine/main/
 * main.c owns the live overlay, trio marshalling and drawing.
 * QoL branch only.  Nothing here touches RNG or game state. */
#ifndef DRAKKHEN_QOL_WIRING_H
#define DRAKKHEN_QOL_WIRING_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "drakkhen/qol_saves.h"
#include "drakkhen/qol_status.h"
#include "drakkhen/records.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- save-slot panel (key A, overlay 7) ---- */

typedef enum {
    QOL_SAVE_ACTION_NONE = 0,
    QOL_SAVE_ACTION_SAVE,      /* confirmed save to selected slot */
    QOL_SAVE_ACTION_LOAD,      /* confirmed load of selected slot */
    QOL_SAVE_ACTION_QUICKSAVE  /* confirmed quicksave */
} qol_save_action_t;

typedef struct {
    int cursor;        /* list index 0..DK_QOL_TOTAL_SLOTS-1 */
    int pending;       /* qol_save_action_t awaiting confirm, or 0 */
    char message[64];
} qol_save_panel_t;

void qol_save_panel_init(qol_save_panel_t *panel);
/* Keys are plain ints (drak_key values for arrows/escape are
 * passed in by the caller, as in qol_inventory_panel_handle_key).
 * Up/Down move, S/L/Q arm then confirm on a second press of
 * the same key (any other key disarms).
 * Returns the action the caller must perform, else NONE.
 * Close keys are the caller's job. */
qol_save_action_t qol_save_panel_handle_key(qol_save_panel_t *panel,
                                            int key, int key_up,
                                            int key_down);
/* "Slot 3", "Quicksave", "Autosave 2"; "" out of range. */
const char *qol_save_slot_label(int list_index);
/* One panel row: "> Slot 3  zone 5  Lv9  2026-12-15 21:15" or
 * "  Slot 4  (empty)".  snprintf-style return. */
/* Save-panel list index whose drawn row contains (x,y),
 * else -1.  Rows are drawn at y=24+i*11 inside the modal
 * panel (8,8,304x184).  Clicking only selects the row; the
 * destructive S/L/Q actions still need their press-twice
 * keys, so a stray click can never overwrite a save. */
int qol_save_panel_row_at(int x, int y);
/* Select a row by click: moves the cursor and disarms any
 * pending S/L/Q confirmation (an armed save must not land
 * on a row the player clicked after arming it). */
void qol_save_panel_click_row(qol_save_panel_t *panel, int row);
int qol_save_panel_format_row(char *buf, size_t cap, int list_index,
                              const dk_qol_slot_meta_t *meta,
                              bool selected);

/* ---- item compare (inventory panel) ---- */

/* Up to max_lines compare lines for a member's unequipped
 * weapon/armour vs the worn item in the same equip group,
 * e.g. "Sword: vs worn Dagger: weapon +3, hit +0, ...".
 * Lines are truncated to 63 chars.  Returns lines written. */
int qol_compare_lines(const dk_char_record_t *rec,
                      char lines[][64], int max_lines);

/* ---- enemy hover ---- */

/* Index of the alive monster whose sprite box contains the
 * screen pointer (ptr_x, ptr_y), nearest centre first; -1 if
 * none.  Screen coordinates are converted to sprite space
 * (x - 0x40, y - 3, as the engine hit test 170e:1dcb does)
 * before comparing with centre sprite_x/sprite_y and
 * half-size unk_32[2]/[3] (minimum 10x14).  Dead/empty
 * records (hp_cur == 0) never match. */
int qol_enemy_hover_pick(const dk_char_record_t monsters[4],
                         int ptr_x, int ptr_y);
/* Fill a hover struct from a monster record (name %.6s). */
void qol_enemy_hover_fill(const dk_char_record_t *rec,
                          dk_qol_enemy_t *out);

/* ---- autosave trigger decision ---- */

typedef struct {
    int last_zone_sub; /* -1 = no baseline yet */
} qol_autosave_state_t;

void qol_autosave_state_init(qol_autosave_state_t *state);
/* True when an autosave should fire: enabled, a baseline
 * exists, and zone_sub changed since it.  Always updates the
 * baseline, so enabling autosave mid-game does not fire for
 * the current zone, and a load (baseline reset by the caller
 * via init) does not fire either. */
bool qol_autosave_on_zone(qol_autosave_state_t *state, bool enabled,
                          int zone_sub);

/* ---- pending engine events (helpers -> main) ---- */

/* The in-game loader (helpers save_loader) and the original
 * save writer (helpers save_load) run inside nested engine
 * loops that cannot touch the QoL overlay/fog state owned by
 * main.c.  They note the event here; main.c polls once per
 * top-level frame and applies fog/pause/log reset (load) or
 * the opt-in autosave (original save).  Each note is consumed
 * exactly once; a second note before polling replaces the
 * first (only the newest load matters).  A load directory
 * too long to store whole is noted as empty (caller
 * fallback) instead of truncated, and taking a load into a
 * buffer too small for the whole directory returns false
 * and leaves the note pending. */
void qol_wiring_note_load(const char *game_dir);
bool qol_wiring_take_load(char *game_dir_out, size_t cap);
void qol_wiring_note_original_save(void);
bool qol_wiring_take_original_save(void);
void qol_wiring_reset_pending(void); /* tests / startup */

/* Modal-panel button isolation: while a panel is
 * open, record the held button level in *suppressed and
 * return 0; after it closes, mask those bits until each is
 * released, so a click/stick press that began (or was held)
 * inside the panel does not fire in the game on close.
 * `buttons` is the pre-mask level for this pump. */
uint16_t qol_panel_button_suppress(uint16_t *suppressed,
                                   bool panel_open,
                                   uint16_t buttons);

#ifdef __cplusplus
}
#endif
#endif
