/* qol_panels.c -- see qol_panels.h. */
#include "drakkhen/qol_panels.h"

#include <stdio.h>
#include <string.h>

#include "drakkhen/platform.h" /* DRAK_KEY_UP/DOWN, item scroll */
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
    /* GAME.7AL indices, NOT VGA-standard: 15 is dark
     * blue (and tracks the sky), 14 dark teal, 10 near
     * black -- the old values made panel text blue and
     * selected rows invisible.  16 white, 100 yellow,
     * 22 mid grey, 68 green, 11 orange. */
    qol_panel_palette_t p;
    p.background = 0;
    p.border = 16;
    p.text = 16;
    p.heading = 100;
    p.disabled = 22;
    p.selected = high_contrast ? 68 : 11;
    return p;
}

#define SPELL_GRID_COLS 5

bool qol_panel_point_inside(int x, int y)
{
    return x >= 8 && x < 8 + 304 && y >= 8 && y < 8 + 184;
}

int qol_spell_grid_cell_at(int x, int y)
{
    int col, row, spell;
    /* Cells are drawn at x=14+col*60, y=28+row*22 with the
     * selection frame at (x-2,y-2) sized 58x18; hit-test the
     * frame rectangle so the clickable area matches what the
     * player sees framed. */
    if (x < 12 || y < 26)
        return 0;
    col = (x - 12) / 60;
    row = (y - 26) / 22;
    if (col >= SPELL_GRID_COLS || row >= 5)
        return 0;
    if ((x - 12) % 60 >= 58 || (y - 26) % 22 >= 18)
        return 0;
    spell = row * SPELL_GRID_COLS + col + 1;
    return spell <= DK_QOL_SPELL_COUNT ? spell : 0;
}

int qol_inventory_row_at(int x, int y, int text_scale)
{
    int step, row;
    if (!qol_panel_point_inside(x, y))
        return -1;
    /* Header rows at y=24 stepping 9/13 (see the draw
     * layout); the item list below them is not clickable
     * per member. */
    step = clamp_text_scale(text_scale) > 1 ? 13 : 9;
    if (y < 24)
        return -1;
    row = (y - 24) / step;
    return row < DK_PARTY_SIZE ? row : -1;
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
                   "ARROWS/F1-F4 CHOOSE, ENTER SELECTS",
                   palette->heading, 1);
    dk_qol_fb_text(fb, fb_w, fb_h, 14, 176,
                   "CLICK: CHOOSE, CLICK AGAIN: SELECT",
                   palette->disabled, 1);
}

/* ---- quest journal ---- */

/* Plain wording only: the internal record names behind
 * these story flags are not shown to the player, and no
 * objective is guessed for a flag the original game does
 * not label. */
int qol_journal_marker_count(const qol_journal_t *journal)
{
    int i, n = 0;
    if (!journal) return -1;
    for (i = 0; i < 16; i++)
        if (journal->markers[i]) n++;
    return n;
}

const char *qol_journal_next_transition(int zone_sub)
{
    if (zone_sub < 0 || zone_sub >= 14) return NULL;
    return "the original game does not label it";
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
    APPEND("Story progress: step %d of 14\n",
           clamp_zone_sub(journal->zone_sub));
    APPEND("Story flags done: %d of 16\n",
           qol_journal_marker_count(journal));
    for (i = 1; i <= 16; i++) {
        APPEND("Story flag %d: %s\n", i,
               journal->markers[i - 1] ? "done" : "not done yet");
    }
    n = clamp_zone_sub(journal->zone_sub);
    if (qol_journal_next_transition(n))
        APPEND("Next step: %s.\n",
               qol_journal_next_transition(n));
    else
        APPEND("Next step: none (final step).\n");
    APPEND("What to do: explore, talk to people, and "
           "follow what they ask. E is the manual, "
           "M the map, G the message log.\n");
    APPEND("No objective is guessed for flags the "
           "original game does not label.");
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
                "QUEST JOURNAL (F/ESC closes)", text_scale);
    (void)snprintf(line, sizeof(line),
                   "STORY STEP %d/14  FLAGS DONE %d/16",
                   clamp_zone_sub(journal->zone_sub),
                   qol_journal_marker_count(journal));
    dk_qol_fb_text(fb, fb_w, fb_h, 14, 24, line, palette->text,
                   text_scale);
    y = 40;
    for (i = 1; i <= 16; i++) {
        (void)snprintf(line, sizeof(line), "FLAG %d: %s", i,
                       journal->markers[i - 1] ? "DONE"
                                                : "NOT DONE YET");
        dk_qol_fb_text(fb, fb_w, fb_h, 14, y, line,
                       journal->markers[i - 1] ? palette->text
                                               : palette->disabled,
                       1);
        y += 7;
    }
    if (qol_journal_next_transition(
            clamp_zone_sub(journal->zone_sub))) {
        (void)snprintf(line, sizeof(line), "NEXT STEP: %s",
                       qol_journal_next_transition(
                           clamp_zone_sub(journal->zone_sub)));
        line[72] = '\0';
        dk_qol_fb_text(fb, fb_w, fb_h, 14, y + 4, line,
                       palette->heading, 1);
    } else {
        /* The formatted journal says this; the drawn
         * panel used to show no next-step line at all on
         * the final step. */
        dk_qol_fb_text(fb, fb_w, fb_h, 14, y + 4,
                       "NEXT STEP: NONE (FINAL STEP)",
                       palette->heading, 1);
    }
    dk_qol_fb_text(fb, fb_w, fb_h, 14, 160,
                   "WHAT TO DO: EXPLORE, TALK TO PEOPLE,",
                   palette->heading, 1);
    dk_qol_fb_text(fb, fb_w, fb_h, 14, 168,
                   "FOLLOW WHAT THEY ASK. E MANUAL, M MAP,",
                   palette->heading, 1);
    dk_qol_fb_text(fb, fb_w, fb_h, 14, 176,
                   "G LOG. CLICK OR ESC CLOSES THIS.",
                   palette->heading, 1);
    dk_qol_fb_text(fb, fb_w, fb_h, 14, 184,
                   "NO OBJECTIVE IS GUESSED FOR THESE FLAGS",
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
    if (panel->item_scroll < 0)
        panel->item_scroll = 0;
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
        panel->item_scroll = 0; /* new member, list from top */
        return true;
    }
    if (key == key_right) {
        panel->member = (panel->member + 1) % DK_PARTY_SIZE;
        if (panel->target == panel->member)
            panel->target = (panel->member + 1) % DK_PARTY_SIZE;
        panel->item_scroll = 0;
        return true;
    }
    if (key == DRAK_KEY_UP || key == DRAK_KEY_DOWN) {
        /* Scroll the selected member's item list.  The
         * clamp matches the draw layout at the current
         * overlay text scale (7 lines of 72 chars, or 4
         * lines of 36 at large text). */
        char lines[16][QOL_INVENTORY_LINE_MAX];
        int scale =
            qol_settings_current()->accessibility.overlay_text_scale;
        int total = qol_inventory_format_items(
            &party[panel->member], lines, 16, scale > 1 ? 36 : 72);
        int visible = scale > 1 ? 4 : 7;
        int max_scroll = total > visible ? total - visible : 0;
        panel->item_scroll += key == DRAK_KEY_DOWN ? 1 : -1;
        if (panel->item_scroll < 0)
            panel->item_scroll = 0;
        if (panel->item_scroll > max_scroll)
            panel->item_scroll = max_scroll;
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
    char item_lines[16][QOL_INVENTORY_LINE_MAX];
    int i, y, member, target, total_lines, visible, scroll;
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
    /* Member headers (clickable rows, see
     * qol_inventory_row_at): name, HP, and the counts.
     * The selected member's actual items are listed by
     * name below; Left/Right or a click shows another
     * member's items. */
    y = 24;
    for (i = 0; i < DK_PARTY_SIZE; i++) {
        const dk_char_record_t *rec = &party[i];
        if (text_scale > 1) {
            (void)snprintf(line, sizeof(line),
                           "%s%.6s HP%d/%d IT%d U%d%s",
                           i == member ? ">" : " ", rec->name,
                           rec->hp_cur, rec->hp_max,
                           qol_inventory_item_count(rec),
                           qol_inventory_unequipped_count(rec),
                           i == target ? " [T]" : "");
        } else {
            (void)snprintf(line, sizeof(line),
                           "%s%.6s HP %d/%d items %d unequipped %d "
                           "free %d/%d%s",
                           i == member ? "> " : "  ", rec->name,
                           rec->hp_cur, rec->hp_max,
                           qol_inventory_item_count(rec),
                           qol_inventory_unequipped_count(rec),
                           qol_inventory_free_slots(rec, false),
                           qol_inventory_free_slots(rec, true),
                           i == target ? " [target]" : "");
        }
        dk_qol_fb_text(fb, fb_w, fb_h, 14, y, line,
                       i == member ? palette->selected
                                      : palette->text,
                       text_scale);
        y += text_scale > 1 ? 13 : 9;
    }
    /* Selected member's items by name and count.  At
     * large text the list wraps narrower and shows fewer
     * lines; Up/Down scrolls either way, and the heading
     * says which lines are shown when it overflows. */
    total_lines = qol_inventory_format_items(
        &party[member], item_lines, 16, text_scale > 1 ? 36 : 72);
    if (total_lines < 1)
        total_lines = 1;
    visible = text_scale > 1 ? 4 : 7;
    scroll = panel->item_scroll;
    if (scroll < 0)
        scroll = 0;
    if (scroll > total_lines - visible)
        scroll = total_lines > visible ? total_lines - visible : 0;
    y += 2;
    if (total_lines > visible)
        (void)snprintf(line, sizeof(line),
                       "ITEMS - %.6s (%d) LINES %d-%d/%d UP/DOWN",
                       party[member].name,
                       qol_inventory_item_count(&party[member]),
                       scroll + 1,
                       scroll + visible < total_lines
                           ? scroll + visible
                           : total_lines,
                       total_lines);
    else
        (void)snprintf(line, sizeof(line), "ITEMS - %.6s (%d)",
                       party[member].name,
                       qol_inventory_item_count(&party[member]));
    dk_qol_fb_text(fb, fb_w, fb_h, 14, y, line, palette->heading,
                   text_scale);
    y += text_scale > 1 ? 12 : 8;
    for (i = 0; i < visible && scroll + i < total_lines; i++) {
        dk_qol_fb_text(fb, fb_w, fb_h, 14, y,
                       item_lines[scroll + i], palette->text,
                       text_scale);
        y += text_scale > 1 ? 12 : 7;
    }
    /* Reserve the full list height so the hints/message
     * below do not jump as the list length changes. */
    y += (visible - i) * (text_scale > 1 ? 12 : 7);
    dk_qol_fb_text(fb, fb_w, fb_h, 14, y + 2,
                   "CLICK/LEFT/RIGHT MEMBER, TAB TARGET",
                   palette->heading, 1);
    dk_qol_fb_text(fb, fb_w, fb_h, 14, y + 11,
                   "D DROP, U UNDO, T TRANSFER, R REPAIR",
                   palette->heading, 1);
    /* A long message at text scale 2 ran past the panel
     * edge and clipped; draw it at scale 1 when it does
     * not fit the panel width. */
    dk_qol_fb_text(fb, fb_w, fb_h, 14, y + 20, message,
                   palette->text,
                   dk_qol_fb_text_width(message, text_scale) > 292
                       ? 1
                       : text_scale);
    /* Item compare vs worn, for the selected member's
     * unequipped weapon/armour (display only), when the
     * scale-1 layout leaves room above the footer. */
    if (text_scale == 1) {
        char lines[2][64];
        int n = qol_compare_lines(&party[member], lines, 2);
        int row;
        if (n > 0)
            dk_qol_fb_text(fb, fb_w, fb_h, 14, y + 29,
                           "COMPARE VS WORN:", palette->heading, 1);
        for (row = 0; row < n; row++)
            dk_qol_fb_text(fb, fb_w, fb_h, 14, y + 37 + row * 8,
                           lines[row], palette->text, 1);
    }
    dk_qol_fb_text(fb, fb_w, fb_h, 14, 180,
                   "WORN ITEMS ARE NEVER DROPPED OR MOVED",
                   palette->disabled, 1);
}
