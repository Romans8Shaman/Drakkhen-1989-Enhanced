/* qol_wiring.c -- see qol_wiring.h. */
#include "drakkhen/qol_wiring.h"

#include <stdio.h>
#include <string.h>

#include "drakkhen/qol_info.h"

/* ---- save-slot panel ---- */

void qol_save_panel_init(qol_save_panel_t *panel)
{
    if (!panel) return;
    panel->cursor = 0;
    panel->pending = QOL_SAVE_ACTION_NONE;
    (void)snprintf(panel->message, sizeof(panel->message),
                   "S/L/Q save/load/quick (press twice)");
}

const char *qol_save_slot_label(int list_index)
{
    static const char *const labels[DK_QOL_TOTAL_SLOTS] = {
        "Slot 1", "Slot 2", "Slot 3", "Slot 4",
        "Slot 5", "Slot 6", "Slot 7", "Slot 8",
        "Quicksave", "Autosave 1", "Autosave 2", "Autosave 3"
    };
    if (list_index < 0 || list_index >= DK_QOL_TOTAL_SLOTS)
        return "";
    return labels[list_index];
}

qol_save_action_t qol_save_panel_handle_key(qol_save_panel_t *panel,
                                            int key, int key_up,
                                            int key_down)
{
    qol_save_action_t want = QOL_SAVE_ACTION_NONE;
    if (!panel) return QOL_SAVE_ACTION_NONE;
    if (panel->cursor < 0 || panel->cursor >= DK_QOL_TOTAL_SLOTS)
        panel->cursor = 0;
    if (key == key_up || key == key_down) {
        panel->cursor = (panel->cursor + DK_QOL_TOTAL_SLOTS +
                         (key == key_down ? 1 : -1)) %
                        DK_QOL_TOTAL_SLOTS;
        panel->pending = QOL_SAVE_ACTION_NONE;
        (void)snprintf(panel->message, sizeof(panel->message),
                       "%s selected", qol_save_slot_label(panel->cursor));
        return QOL_SAVE_ACTION_NONE;
    }
    if (key == 'q' || key == 'Q') want = QOL_SAVE_ACTION_QUICKSAVE;
    if (key == 's' || key == 'S') want = QOL_SAVE_ACTION_SAVE;
    if (key == 'l' || key == 'L') want = QOL_SAVE_ACTION_LOAD;
    if (want == QOL_SAVE_ACTION_NONE) {
        panel->pending = QOL_SAVE_ACTION_NONE;
        return QOL_SAVE_ACTION_NONE;
    }
    if (panel->pending == (int)want) {
        panel->pending = QOL_SAVE_ACTION_NONE;
        return want; /* confirmed */
    }
    panel->pending = (int)want;
    /* Quicksave overwrites the previous quicksave, so it
     * confirms on a second press like save/load instead
     * of firing at once. */
    (void)snprintf(panel->message, sizeof(panel->message),
                   "%s %s? Press %c again to confirm",
                   want == QOL_SAVE_ACTION_SAVE ? "Save to"
                   : want == QOL_SAVE_ACTION_QUICKSAVE
                       ? "Quicksave over"
                       : "Load",
                   want == QOL_SAVE_ACTION_QUICKSAVE
                       ? qol_save_slot_label(8)
                       : qol_save_slot_label(panel->cursor),
                   want == QOL_SAVE_ACTION_SAVE ? 'S'
                   : want == QOL_SAVE_ACTION_QUICKSAVE ? 'Q'
                                                       : 'L');
    return QOL_SAVE_ACTION_NONE;
}

int qol_save_panel_row_at(int x, int y)
{
    int row;
    if (x < 8 || x >= 8 + 304 || y < 24)
        return -1;
    row = (y - 24) / 11;
    return row < DK_QOL_TOTAL_SLOTS ? row : -1;
}

void qol_save_panel_click_row(qol_save_panel_t *panel, int row)
{
    if (!panel || row < 0 || row >= DK_QOL_TOTAL_SLOTS)
        return;
    panel->cursor = row;
    panel->pending = QOL_SAVE_ACTION_NONE;
    (void)snprintf(panel->message, sizeof(panel->message),
                   "%s selected", qol_save_slot_label(panel->cursor));
}

int qol_save_panel_format_row(char *buf, size_t cap, int list_index,
                              const dk_qol_slot_meta_t *meta,
                              bool selected)
{
    char when[24];
    if (!buf || cap == 0) return -1;
    if (list_index < 0 || list_index >= DK_QOL_TOTAL_SLOTS)
        return snprintf(buf, cap, "%s", "");
    if (!meta || !meta->exists)
        return snprintf(buf, cap, "%s %-10s (empty)",
                        selected ? ">" : " ",
                        qol_save_slot_label(list_index));
    if (!dk_qol_saves_format_time(meta->timestamp, when, sizeof(when)))
        (void)snprintf(when, sizeof(when), "no date");
    return snprintf(buf, cap, "%s %-10s step %d Lv%d %s%s",
                    selected ? ">" : " ",
                    qol_save_slot_label(list_index),
                    meta->zone_sub, meta->level_max, when,
                    meta->trio_complete ? "" : " INCOMPLETE");
}

/* ---- item compare ---- */

int qol_compare_lines(const dk_char_record_t *rec,
                      char lines[][64], int max_lines)
{
    int i, n = 0;
    if (!rec || !lines || max_lines <= 0) return 0;
    for (i = 0; i < DK_ITEM_SLOTS && n < max_lines; i++) {
        dk_qol_item_info_t info;
        int worn_idx;
        char cmp[96];
        if (dk_qol_item_info(&rec->items[i], &info) != 0 || info.worn)
            continue;
        if (info.category != DK_QOL_ITEM_WEAPON &&
            info.category != DK_QOL_ITEM_ARMOUR)
            continue;
        worn_idx = dk_qol_find_worn_comparable(
            rec->items, DK_ITEM_SLOTS, &rec->items[i]);
        if (dk_qol_format_item_compare(
                cmp, sizeof(cmp), &rec->items[i],
                worn_idx >= 0 ? &rec->items[worn_idx] : NULL) < 0)
            continue;
        (void)snprintf(lines[n], 64, "%.18s: %.42s", info.name, cmp);
        n++;
    }
    return n;
}

/* ---- enemy hover ---- */

int qol_enemy_hover_pick(const dk_char_record_t monsters[4],
                         int ptr_x, int ptr_y)
{
    int i, best = -1, best_dist = 0;
    if (!monsters) return -1;
    /* Ptr_x/ptr_y are screen coordinates; sprite_x/y
     * are in the engine's offset space.  The engine hit test
     * (170e:1dcb) converts with xa = x - 0x40, ya = y - 3
     * before comparing against sprite_x/y, and sprite drawing
     * adds 0x40 back.  Comparing the raw pointer against
     * sprite_x/y put the hover box 64px left of the monster. */
    /* Screen coordinates: clamp before subtracting so a
     * hostile INT_MIN pointer cannot overflow. */
    if (ptr_x < -10000) ptr_x = -10000;
    if (ptr_x > 10000) ptr_x = 10000;
    if (ptr_y < -10000) ptr_y = -10000;
    if (ptr_y > 10000) ptr_y = 10000;
    ptr_x -= 0x40;
    ptr_y -= 3;
    for (i = 0; i < 4; i++) {
        const dk_char_record_t *rec = &monsters[i];
        int hw, hh, dx, dy, dist;
        if (rec->hp_cur == 0) continue;
        hw = rec->unk_32[2] < 10 ? 10 : rec->unk_32[2];
        hh = rec->unk_32[3] < 14 ? 14 : rec->unk_32[3];
        dx = ptr_x - (int)rec->sprite_x;
        dy = ptr_y - (int)rec->sprite_y;
        if (dx < -hw || dx > hw || dy < -hh || dy > hh) continue;
        dist = dx * dx + dy * dy;
        if (best < 0 || dist < best_dist) {
            best = i;
            best_dist = dist;
        }
    }
    return best;
}

void qol_enemy_hover_fill(const dk_char_record_t *rec,
                          dk_qol_enemy_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    if (!rec) return;
    (void)snprintf(out->name, sizeof(out->name), "%.6s", rec->name);
    out->hp_cur = rec->hp_cur;
    out->hp_max = rec->hp_max;
}

/* ---- autosave trigger ---- */

void qol_autosave_state_init(qol_autosave_state_t *state)
{
    if (state) state->last_zone_sub = -1;
}

bool qol_autosave_on_zone(qol_autosave_state_t *state, bool enabled,
                          int zone_sub)
{
    bool fire;
    if (!state) return false;
    fire = enabled && state->last_zone_sub >= 0 &&
           zone_sub != state->last_zone_sub;
    state->last_zone_sub = zone_sub;
    return fire;
}

/* ---- pending engine events ---- */

static bool g_pending_load;
/* Was 512, silently truncating game dirs longer
 * than 511 chars (raised the path limit to
 * DRAK_PATH_MAX for long Windows paths); the fog sidecar
 * then switched to a wrong, truncated directory. */
static char g_pending_load_dir[DK_QOL_PATH_MAX];
static bool g_pending_original_save;

void qol_wiring_note_load(const char *game_dir)
{
    /* A load supersedes an earlier original-save
     * note.  Without this, save-then-load inside one nested
     * sequence fired the opt-in autosave after the load,
     * rotating an autosave of the loaded state labelled as
     * the pre-load save.  A save noted after the load still
     * counts. */
    g_pending_original_save = false;
    g_pending_load = true;
    /* A directory too long to store whole is noted as empty
     * (the caller falls back to its own game directory)
     * rather than truncated: a truncated directory would
     * switch the fog sidecar to a wrong, shorter path. */
    if (!game_dir || strlen(game_dir) >= sizeof(g_pending_load_dir))
        g_pending_load_dir[0] = '\0';
    else
        (void)snprintf(g_pending_load_dir,
                       sizeof(g_pending_load_dir), "%s", game_dir);
}

bool qol_wiring_take_load(char *game_dir_out, size_t cap)
{
    if (!g_pending_load) return false;
    /* Too small a buffer must not silently truncate the
     * directory and consume the note; leave it pending so
     * the caller can retry with room for the whole path. */
    if (game_dir_out && cap > 0 &&
        cap <= strlen(g_pending_load_dir))
        return false;
    g_pending_load = false;
    if (game_dir_out && cap > 0)
        (void)snprintf(game_dir_out, cap, "%s", g_pending_load_dir);
    g_pending_load_dir[0] = '\0';
    return true;
}

void qol_wiring_note_original_save(void)
{
    g_pending_original_save = true;
}

bool qol_wiring_take_original_save(void)
{
    bool was = g_pending_original_save;
    g_pending_original_save = false;
    return was;
}

void qol_wiring_reset_pending(void)
{
    g_pending_load = false;
    g_pending_load_dir[0] = '\0';
    g_pending_original_save = false;
}

uint16_t qol_panel_button_suppress(uint16_t *suppressed,
                                   bool panel_open,
                                   uint16_t buttons)
{
    if (!suppressed)
        return panel_open ? 0 : buttons;
    if (panel_open) {
        *suppressed = buttons;
        return 0;
    }
    {
        uint16_t held = buttons;
        buttons = (uint16_t)(buttons & (uint16_t)~*suppressed);
        /* Keep suppressing only bits still physically held; a
         * released bit may be pressed again at once.  The
         * caller passes the pre-mask level each pump, so a
         * held joystick bit (re-derived every pump, unlike
         * mouse/keyboard event state) stays suppressed until
         * release. */
        *suppressed = (uint16_t)(*suppressed & held);
    }
    return buttons;
}
