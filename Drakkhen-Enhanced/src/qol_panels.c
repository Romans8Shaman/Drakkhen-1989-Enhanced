/* qol_panels.c -- see qol_panels.h. */
#include "drakkhen/qol_panels.h"

#include <stdio.h>
#include <string.h>

#include "drakkhen/qol_info.h"
#include "drakkhen/qol_map.h"
#include "drakkhen/qol_help.h"
#include "drakkhen/qol_settings.h"
#include "drakkhen/qol_wiring.h" /* Item compare */

static int clamp_text_scale(int text_scale)
{
    if (text_scale < 1) return 1;
    if (text_scale > 2) return 2; /* accessibility maximum */
    return text_scale;
}
static int clamp_member(int member)
{
    return member < 0 || member >= DK_PARTY_SIZE ? 0 : member;
}

qol_panel_palette_t qol_panel_palette(bool high_contrast)
{
    qol_panel_palette_t p;
    if (high_contrast) {
        p.background = 0;
        p.border = 15;
        p.text = 15;
        p.heading = 14;
        p.disabled = 8;
        p.selected = 10;
    } else {
        p.background = 0;
        p.border = 15;
        p.text = 15;
        p.heading = 14;
        p.disabled = 8;
        p.selected = 11;
    }
    return p;
}

static void panel_frame(uint8_t *fb, int fb_w, int fb_h,
                        const qol_panel_palette_t *palette,
                        const char *title, int text_scale)
{
    qol_panel_palette_t def = qol_panel_palette(false);
    if (!palette) palette = &def;
    text_scale = clamp_text_scale(text_scale);
    dk_qol_fb_rect(fb, fb_w, fb_h, 8, 8, 304, 184,
                   palette->background);
    dk_qol_fb_frame(fb, fb_w, fb_h, 8, 8, 304, 184, palette->border);
    dk_qol_fb_text(fb, fb_w, fb_h, 14, 12, title, palette->heading,
                   text_scale);
}

/* ---- spell grid ---- */

#define SPELL_GRID_COLS 5

void qol_spell_grid_init(qol_spell_grid_t *grid, int member,
                         int selected_spell)
{
    if (!grid) return;
    grid->member = clamp_member(member);
    grid->cursor = selected_spell;
    if (grid->cursor < 1 || grid->cursor > DK_QOL_SPELL_COUNT)
        grid->cursor = 1;
}

int qol_spell_grid_move(qol_spell_grid_t *grid, int dx, int dy)
{
    int pos;
    if (!grid) return 0;
    grid->member = clamp_member(grid->member);
    if (grid->cursor < 1 || grid->cursor > DK_QOL_SPELL_COUNT)
        grid->cursor = 1;
    if (dx < -DK_QOL_SPELL_COUNT) dx = -DK_QOL_SPELL_COUNT;
    if (dx > DK_QOL_SPELL_COUNT) dx = DK_QOL_SPELL_COUNT;
    if (dy < -DK_QOL_SPELL_COUNT) dy = -DK_QOL_SPELL_COUNT;
    if (dy > DK_QOL_SPELL_COUNT) dy = DK_QOL_SPELL_COUNT;
    pos = grid->cursor - 1 + dx + dy * SPELL_GRID_COLS;
    if (pos < 0) pos = 0;
    if (pos >= DK_QOL_SPELL_COUNT) pos = DK_QOL_SPELL_COUNT - 1;
    grid->cursor = pos + 1;
    return grid->cursor;
}

qol_spell_reason_t qol_spell_grid_reason(const qol_caster_info_t *caster,
                                         int spell_index)
{
    const dk_qol_spell_info_t *info = dk_qol_spell_info(spell_index);
    int cost;
    if (!caster || !info) return QOL_SPELL_WRONG_CLASS;
    if (!caster->alive) return QOL_SPELL_DEAD;
    if ((caster->class_mask & info->class_mask) == 0)
        return QOL_SPELL_WRONG_CLASS;
    if (caster->level < info->min_level)
        return QOL_SPELL_LEVEL_TOO_LOW;
    cost = info->mp_cost;
    if (caster->mp_cost_halved) cost >>= 1;
    if (caster->mp_cur < cost) return QOL_SPELL_NOT_ENOUGH_MP;
    return QOL_SPELL_CASTABLE;
}

const char *qol_spell_reason_text(qol_spell_reason_t reason)
{
    switch (reason) {
    case QOL_SPELL_CASTABLE: return "ready";
    case QOL_SPELL_DEAD: return "dead";
    case QOL_SPELL_WRONG_CLASS: return "wrong class";
    case QOL_SPELL_LEVEL_TOO_LOW: return "level too low";
    case QOL_SPELL_NOT_ENOUGH_MP: return "not enough MP";
    }
    return "unavailable";
}

int qol_spell_grid_format_cell(char *buf, size_t cap, int spell_index,
                               const qol_caster_info_t *caster)
{
    const dk_qol_spell_info_t *info = dk_qol_spell_info(spell_index);
    qol_spell_reason_t reason;
    if (!buf || cap == 0 || !info) return -1;
    reason = qol_spell_grid_reason(caster, spell_index);
    if (reason == QOL_SPELL_CASTABLE)
        return snprintf(buf, cap, "%s %dMP", info->name, info->mp_cost);
    return snprintf(buf, cap, "%s (%s)", info->name,
                    qol_spell_reason_text(reason));
}

int qol_spell_grid_format_detail(char *buf, size_t cap, int spell_index,
                                 const qol_caster_info_t *caster)
{
    const dk_qol_spell_info_t *info = dk_qol_spell_info(spell_index);
    qol_spell_reason_t reason;
    if (!buf || cap == 0 || !info) return -1;
    reason = qol_spell_grid_reason(caster, spell_index);
    return snprintf(buf, cap, "%s - %s (%d MP, Lv%d+, key %s) [%s]",
                    info->name, info->subtitle, info->mp_cost,
                    info->min_level, info->hotkey,
                    qol_spell_reason_text(reason));
}

void qol_spell_grid_draw(const qol_spell_grid_t *grid,
                         const qol_caster_info_t *caster,
                         const char *caster_name,
                         uint8_t *fb, int fb_w, int fb_h,
                         const qol_panel_palette_t *palette,
                         int text_scale)
{
    qol_panel_palette_t def = qol_panel_palette(false);
    char title[64];
    char detail[128];
    int i;
    if (!grid || !fb) return;
    /* A corrupt cursor matches no cell frame; the detail line
     * below is clamped to spell 1. */
    if (!palette) palette = &def;
    text_scale = clamp_text_scale(text_scale);
    (void)snprintf(title, sizeof(title), "SPELLS %.6s (K/ESC closes)",
                   caster_name ? caster_name : "");
    panel_frame(fb, fb_w, fb_h, palette, title, 1);
    for (i = 1; i <= DK_QOL_SPELL_COUNT; i++) {
        const dk_qol_spell_info_t *info = dk_qol_spell_info(i);
        int col = (i - 1) % SPELL_GRID_COLS;
        int row = (i - 1) / SPELL_GRID_COLS;
        int x = 14 + col * 60;
        int y = 28 + row * 22;
        qol_spell_reason_t reason =
            qol_spell_grid_reason(caster, i);
        uint8_t colour = reason == QOL_SPELL_CASTABLE
                             ? palette->text
                             : palette->disabled;
        char cell[32];
        if (i == grid->cursor)
            dk_qol_fb_frame(fb, fb_w, fb_h, x - 2, y - 2, 58, 18,
                            palette->selected);
        if (caster && caster->selected_spell == i)
            dk_qol_fb_text(fb, fb_w, fb_h, x, y, "*", palette->heading, 1);
        (void)snprintf(cell, sizeof(cell), "%s", info ? info->name : "?");
        dk_qol_fb_text(fb, fb_w, fb_h, x + 5, y, cell, colour, 1);
        (void)snprintf(cell, sizeof(cell), "%dMP Lv%d+",
                       info ? info->mp_cost : 0,
                       info ? info->min_level : 0);
        dk_qol_fb_text(fb, fb_w, fb_h, x + 5, y + 8, cell, colour, 1);
    }
    (void)qol_spell_grid_format_detail(
        detail, sizeof(detail),
        grid->cursor < 1 || grid->cursor > DK_QOL_SPELL_COUNT
            ? 1 : grid->cursor, caster);
    /* Visual pass: the detail string routinely
     * exceeds the 72 chars that fit at scale 1 (14 + 72*4),
     * so the old detail[72] truncation cut the cost/reason
     * tail off-screen.  Wrap at a word boundary onto a
     * second line (hints below keep their rows). */
    (void)text_scale;
    if (strlen(detail) > 72) {
        int cut = 72;
        while (cut > 0 && detail[cut] != ' ')
            cut--;
        if (cut <= 0)
            cut = 72;
        {
            int start = detail[cut] == ' ' ? cut + 1 : cut;
            detail[cut] = '\0';
        dk_qol_fb_text(fb, fb_w, fb_h, 14, 148, detail,
                       palette->text, 1);
        dk_qol_fb_text(fb, fb_w, fb_h, 14, 156,
                       detail + start, palette->text, 1);
        }
    } else {
        dk_qol_fb_text(fb, fb_w, fb_h, 14, 148, detail,
                       palette->text, 1);
    }
    dk_qol_fb_text(fb, fb_w, fb_h, 14, 166,
                   "ARROWS CHOOSE, ENTER SELECTS (NO CAST)",
                   palette->heading, 1);
    dk_qol_fb_text(fb, fb_w, fb_h, 14, 176,
                   "GREYED SPELLS SHOW THE REASON BELOW",
                   palette->disabled, 1);
}

/* ---- quest journal ---- */

static const char *const k_marker_setters[16] = {
    "chunk5 ui26 look2", "chunk5 ui26 look1",
    "chunk2 ui26 look11", "chunk2 ui26 look10",
    "chunk1 ui16 look19", "chunk1 ui16 look18",
    "chunk0 ui25 look9", "chunk0 ui25 look8",
    "chunk4 ui26 knights", "chunk5 ui1 Haz52 dead",
    "chunk2 ui1 Nak49", "chunk2 ui16 tail Nak48",
    "chunk3 ui0 accept2", "chunk1 ui0 Hag50 dead",
    "chunk2 ui29 accept zone5", "chunk0 ui13 lord bounce"
};

static const char *const k_next_transition[15] = {
    "0 to 1: script advance (trigger unlabelled)",
    "1 to 2: code transition at tile-x 0x1E",
    "2 to 3: script advance (trigger unlabelled)",
    "3 to 4: script advance (trigger unlabelled)",
    "4 to 5: code transition at tile-x 0x1A",
    "5 to 6: marker 0F accept chunk2 ui29",
    "6 to 8/9: chunk3 accept, then marker 0D",
    "7: stock-OBJET artefact, not a normal step",
    "8 to 9: marker 0D accept chunk3 ui0",
    "9 to 10: marker 09 knights chunk4 ui26",
    "10 to 11: marker 0B Nak49 chunk2 ui1",
    "11 to 12: marker 0E Hag50 dead chunk1 ui0",
    "12 to 13: marker 0A Haz52 dead chunk5 ui1",
    "13 to 14: all markers 01-10 set, refresh gate",
    NULL
};

int qol_journal_marker_count(const qol_journal_t *journal)
{
    int i, n = 0;
    if (!journal) return -1;
    for (i = 0; i < 16; i++)
        if (journal->markers[i]) n++;
    return n;
}

const char *qol_journal_marker_setter(int marker)
{
    if (marker < 1 || marker > 16) return NULL;
    return k_marker_setters[marker - 1];
}

const char *qol_journal_next_transition(int zone_sub)
{
    if (zone_sub < 0 || zone_sub >= 14) return NULL;
    return k_next_transition[zone_sub];
}

static int clamp_zone_sub(int zone_sub)
{
    if (zone_sub < 0) return 0;
    if (zone_sub > 14) return 14;
    return zone_sub;
}

int qol_journal_format(char *buf, size_t cap,
                       const qol_journal_t *journal)
{
    size_t used = 0;  /* bytes written, excluding the NUL */
    size_t total = 0; /* bytes the full text needs */
    int i, n;
    if (!buf || cap == 0 || !journal) return -1;
    buf[0] = '\0';
    /* snprintf-style: the return is the full length needed,
     * so a return >= cap means truncation.  It used to return
     * cap - 1 on truncation, indistinguishable from an exact
     * fit. */
#define APPEND(...)                                                     \
    do {                                                                \
        int wrote_ = snprintf(buf + used, cap - used, __VA_ARGS__);    \
        if (wrote_ < 0) return -1;                                      \
        total += (size_t)wrote_;                                        \
        used += (size_t)wrote_;                                         \
        if (used >= cap)                                                \
            used = cap - 1;                                             \
    } while (0)
    APPEND("Progress step (zone_sub): %d of 14\n",
           clamp_zone_sub(journal->zone_sub));
    APPEND("Markers set: %d of 16\n", qol_journal_marker_count(journal));
    for (i = 1; i <= 16; i++) {
        APPEND("Marker %02X: %s (recorded setter %s)\n", i,
               journal->markers[i - 1] ? "set" : "not set",
               k_marker_setters[i - 1]);
    }
    n = clamp_zone_sub(journal->zone_sub);
    if (qol_journal_next_transition(n))
        APPEND("Next recorded step: %s\n",
               qol_journal_next_transition(n));
    else
        APPEND("Next recorded step: none (final step)\n");
    APPEND("Other script counters are unlabelled; "
           "no objective is guessed for them.");
#undef APPEND
    return (int)total;
}

void qol_journal_draw(const qol_journal_t *journal,
                      uint8_t *fb, int fb_w, int fb_h,
                      const qol_panel_palette_t *palette,
                      int text_scale)
{
    qol_panel_palette_t def = qol_panel_palette(false);
    char line[96];
    int i, y;
    if (!journal || !fb) return;
    if (!palette) palette = &def;
    text_scale = clamp_text_scale(text_scale);
    panel_frame(fb, fb_w, fb_h, palette,
                "QUEST JOURNAL (F/ESC closes)", 1);
    (void)snprintf(line, sizeof(line), "STEP %d/14  MARKERS %d/16",
                   clamp_zone_sub(journal->zone_sub),
                   qol_journal_marker_count(journal));
    dk_qol_fb_text(fb, fb_w, fb_h, 14, 24, line, palette->text,
                   text_scale);
    y = 40;
    for (i = 1; i <= 16; i++) {
        (void)snprintf(line, sizeof(line), "%02X %s %s", i,
                       journal->markers[i - 1] ? "SET " : "OPEN",
                       k_marker_setters[i - 1]);
        dk_qol_fb_text(fb, fb_w, fb_h, 14, y, line,
                       journal->markers[i - 1] ? palette->text
                                               : palette->disabled,
                       1);
        y += 7;
    }
    if (qol_journal_next_transition(
            clamp_zone_sub(journal->zone_sub))) {
        (void)snprintf(line, sizeof(line), "NEXT: %s",
                       qol_journal_next_transition(
                           clamp_zone_sub(journal->zone_sub)));
        line[72] = '\0';
        dk_qol_fb_text(fb, fb_w, fb_h, 14, y + 4, line,
                       palette->heading, 1);
    }
    dk_qol_fb_text(fb, fb_w, fb_h, 14, 176,
                   "OTHER SCRIPT COUNTERS UNLABELLED",
                   palette->disabled, 1);
}

/* ---- inventory panel ---- */

void qol_inventory_panel_init(qol_inventory_panel_t *panel, int member)
{
    if (!panel) return;
    memset(panel, 0, sizeof(*panel));
    panel->member = member;
    if (panel->member < 0 || panel->member >= DK_PARTY_SIZE)
        panel->member = 0;
    panel->target = (panel->member + 1) % DK_PARTY_SIZE;
    (void)snprintf(panel->message, sizeof(panel->message),
                   "D drop, U undo, T transfer");
}

void qol_inventory_panel_close(qol_inventory_panel_t *panel)
{
    if (panel)
        panel->snapshot.valid = false;
}

static void validate_inventory_panel(qol_inventory_panel_t *panel)
{
    panel->member = clamp_member(panel->member);
    if (panel->target < 0 || panel->target >= DK_PARTY_SIZE ||
        panel->target == panel->member)
        panel->target = (panel->member + 1) % DK_PARTY_SIZE;
    panel->message[sizeof(panel->message) - 1] = '\0';
}

bool qol_inventory_panel_handle_key(qol_inventory_panel_t *panel,
                                    dk_char_record_t party[DK_PARTY_SIZE],
                                    int key,
                                    int key_left, int key_right,
                                    int key_tab)
{
    int n;
    if (!panel || !party) return false;
    validate_inventory_panel(panel);
    if (key == key_left) {
        panel->member =
            (panel->member + DK_PARTY_SIZE - 1) % DK_PARTY_SIZE;
        if (panel->target == panel->member)
            panel->target = (panel->member + 1) % DK_PARTY_SIZE;
        return true;
    }
    if (key == key_right) {
        panel->member = (panel->member + 1) % DK_PARTY_SIZE;
        if (panel->target == panel->member)
            panel->target = (panel->member + 1) % DK_PARTY_SIZE;
        return true;
    }
    if (key == key_tab) {
        do {
            panel->target = (panel->target + 1) % DK_PARTY_SIZE;
        } while (panel->target == panel->member);
        return true;
    }
    if (key == 'd' || key == 'D') {
        n = qol_inventory_drop_all_unequipped(
            &party[panel->member], panel->member, &panel->snapshot);
        (void)snprintf(panel->message, sizeof(panel->message),
                       n > 0 ? "Dropped %d unequipped (U undo)"
                             : "Nothing unequipped to drop", n);
        return true;
    }
    if (key == 'u' || key == 'U') {
        bool ok = qol_inventory_undo_drop(&party[panel->member],
                                          panel->member,
                                          &panel->snapshot);
        (void)snprintf(panel->message, sizeof(panel->message),
                       ok ? "Drop undone" : "Nothing to undo");
        return true;
    }
    if (key == 'r' || key == 'R') {
        int cost = 0;
        n = qol_repair_worn_armour_ex(
            &party[panel->member], &cost,
            qol_settings_current()->help.breakage_percent);
        if (n > 0 && panel->snapshot.member == panel->member)
            panel->snapshot.valid = false; /* Undo
                after repair would restore pre-repair items
                without refunding the jades. */
        (void)snprintf(panel->message, sizeof(panel->message),
                       n > 0 ? "Repaired %d armour for %d jades"
                             : "No repair done (none worn/low or no jades)",
                       n, cost);
        return true;
    }
    if (key == 't' || key == 'T') {
        n = qol_inventory_transfer_all_unequipped(
            &party[panel->member], &party[panel->target]);
        if (n > 0 && (panel->snapshot.member == panel->member ||
                      panel->snapshot.member == panel->target))
            panel->snapshot.valid = false; /* Undo
                after a transfer involving the snapshot member
                would overwrite/dupe transferred items. */
        (void)snprintf(panel->message, sizeof(panel->message),
                       "Transferred %d to %.6s", n,
                       party[panel->target].name);
        return true;
    }
    return false;
}

void qol_inventory_panel_draw(const qol_inventory_panel_t *panel,
                              const dk_char_record_t party[DK_PARTY_SIZE],
                              uint8_t *fb, int fb_w, int fb_h,
                              const qol_panel_palette_t *palette,
                              int text_scale)
{
    qol_panel_palette_t def = qol_panel_palette(false);
    char line[96];
    char message[64];
    int i, y, member, target;
    if (!panel || !party || !fb) return;
    member = clamp_member(panel->member);
    target = panel->target;
    if (target < 0 || target >= DK_PARTY_SIZE || target == member)
        target = (member + 1) % DK_PARTY_SIZE;
    memcpy(message, panel->message, sizeof(message));
    message[sizeof(message) - 1] = '\0';
    if (!palette) palette = &def;
    text_scale = clamp_text_scale(text_scale);
    panel_frame(fb, fb_w, fb_h, palette,
                "INVENTORY (P/ESC closes)", 1);
    y = 28;
    for (i = 0; i < DK_PARTY_SIZE; i++) {
        const dk_char_record_t *rec = &party[i];
        if (text_scale > 1) {
            /* Full line is ~38 chars = 304px at
             * scale 2 and clipped the free/target tail. */
            (void)snprintf(line, sizeof(line),
                           "%s%.6s HP%d/%d UNEQ%d FREE%d%s",
                           i == member ? "> " : "  ", rec->name,
                           rec->hp_cur, rec->hp_max,
                           qol_inventory_unequipped_count(rec),
                           qol_inventory_free_slots(rec, false),
                           i == target ? " [T]" : "");
            dk_qol_fb_text(fb, fb_w, fb_h, 14, y, line,
                           i == member ? palette->selected
                                          : palette->text,
                           text_scale);
            y += 12 * text_scale;
            continue;
        }
        (void)snprintf(line, sizeof(line),
                       "%s%.6s HP %d/%d unequipped %d free %d/%d%s",
                       i == member ? "> " : "  ", rec->name,
                       rec->hp_cur, rec->hp_max,
                       qol_inventory_unequipped_count(rec),
                       qol_inventory_free_slots(rec, false),
                       qol_inventory_free_slots(rec, true),
                       i == target ? " [target]" : "");
        dk_qol_fb_text(fb, fb_w, fb_h, 14, y, line,
                       i == member ? palette->selected
                                          : palette->text,
                       text_scale);
        y += 12 * text_scale;
    }
    dk_qol_fb_text(fb, fb_w, fb_h, 14, y + 8,
                   "LEFT/RIGHT MEMBER, TAB TARGET", palette->heading, 1);
    dk_qol_fb_text(fb, fb_w, fb_h, 14, y + 18,
                   "D DROP, U UNDO, T TRANSFER, R REPAIR" /* Hint */,
                   palette->heading, 1);
    dk_qol_fb_text(fb, fb_w, fb_h, 14, y + 34, message,
                   palette->text, text_scale);
    /* Item compare vs worn, for the selected
     * member's unequipped weapon/armour (display only). */
    {
        char lines[3][64];
        int n = y + 82 < 176
                    ? qol_compare_lines(&party[member], lines, 3)
                    : 0; /* text scale 2: no room, skip */
        int row;
        if (n > 0)
            dk_qol_fb_text(fb, fb_w, fb_h, 14, y + 48,
                           "COMPARE VS WORN:", palette->heading, 1);
        for (row = 0; row < n; row++)
            dk_qol_fb_text(fb, fb_w, fb_h, 14,
                           y + 58 + row * 8, lines[row],
                           palette->text, 1);
    }
    dk_qol_fb_text(fb, fb_w, fb_h, 14, 176,
                   "WORN ITEMS ARE NEVER DROPPED OR MOVED",
                   palette->disabled, 1);
}
