/* qol_help.c -- QoL 17-20, see qol_help.h. */
#include "drakkhen/qol_help.h"
#include "drakkhen/qol_info.h"
#include <stdio.h>
#include <string.h>

void qol_help_defaults(qol_help_settings_t *out)
{
    if (!out) return;
    out->durability_warning = true;
    out->breakage_percent = 100;
    out->friendly_protection = true;
    out->wait_ticks = 60;
    out->auto_pause = true;
    out->autosave_enabled = false; /* No unprompted writes */
    out->auto_combat = true;
}

/* A bool field filled from arbitrary bytes (a hand-built or
 * corrupt settings struct) can hold a value other than 0/1;
 * reading it as bool is undefined behaviour, so sanitising
 * normalises it through its byte representation first. */
static void normalize_bool(bool *value)
{
    unsigned char byte;
    memcpy(&byte, value, sizeof(byte));
    *value = byte != 0;
}

void qol_help_sanitize(qol_help_settings_t *s)
{
    if (!s) return;
    normalize_bool(&s->durability_warning);
    normalize_bool(&s->friendly_protection);
    normalize_bool(&s->auto_pause);
    normalize_bool(&s->autosave_enabled);
    normalize_bool(&s->auto_combat);
    if (s->breakage_percent < 0) s->breakage_percent = 0;
    if (s->breakage_percent > 400) s->breakage_percent = 400;
    if (s->wait_ticks < 1) s->wait_ticks = 1;
    if (s->wait_ticks > 600) s->wait_ticks = 600;
}

static const struct { const char *title; const char *body; } k_pages[] = {
    { "MANUAL 1/6 GOAL + KEYS",
      "Explore, survive, follow the\n"
      "dragon lords' quests. Story\n"
      "progress so far: F journal.\n"
      "M map+compass  Tab party\n"
      "G log  K spells  F journal\n"
      "P pack  E manual  . wait\n"
      "A save slots/quicksave\n"
      "Panels: click to choose;\n"
      "right-click or ESC closes.\n"
      "ESC: close/cancel/No.\n"
      "F10 pause  F12 speed\n"
      "HOLD Up to travel; hold\n"
      "Left/Right to turn. Shift\n"
      "+arrows: fine move/turn.\n"
      "Click window if keys fail.\n"
      "Left click: attack/cast.\n"
      "Right click: move/select.\n"
      "Hover names every button.\n"
      "Enter: individual mode;\n"
      "Enter again: regroup/travel.\n"
      "O settings  F11 fullscreen." },
    { "MANUAL 2/6 COMBAT + XP",
      "Combat is real-time. Select a\n"
      "member (F1-F4), weapon or spell\n"
      "(K grid outdoors; indoors click\n"
      "the spell bar; Enter in the grid\n"
      "only selects),\n"
      "then click the target.\n"
      "Melee-ready members in range\n"
      "counterattack; party equips\n"
      "best weapons, focuses weakest\n"
      "monster, heals under 35% HP.\n"
      "auto_combat=0 in cfg off.\n"
      "QoL XP: half by damage, half\n"
      "shared by the living; catch-up\n"
      "bonus if over 2 levels behind.\n"
      "SHIELD negates heavy hits.\n"
      "Fleeing beats dying: XP kept\n"
      "only from damage already done." },
    { "MANUAL 3/6 SPELLS",
      "Original names kept; K shows\n"
      "subtitle, MP cost, min level,\n"
      "hotkey for all 23 spells.\n"
      "HEALMIN/HEALMAJ heal, LIGHTNG\n"
      "damage, SHIELD protection,\n"
      "INVISIB unseen, TELEPOR move,\n"
      "UNLOCK doors, RESURREC dead.\n"
      "MP regens indoors over time;\n"
      "rest where it is safe." },
    { "MANUAL 4/6 ITEMS + REPAIR",
      "P pack: D drop unequipped,\n"
      "U undo, T transfer, R repair\n"
      "worn armour near breaking\n"
      "(costs jades, +10 power).\n"
      "Armour can break on strong\n"
      "hits; warnings appear in log\n"
      "and pack panel. Compare gear\n"
      "before wearing: group replaces\n"
      "worn item of same group." },
    { "MANUAL 5/6 WORLD + NIGHT",
      "Compass top-right; M map fills\n"
      "as you visit tiles. Night is\n"
      "dangerous and profitable:\n"
      "heading chooses the monster.\n"
      ". waits (clock only, no regen\n"
      "in overworld; wait_ticks in\n"
      "settings sets the length).\n"
      "A: save slots (S, L and Q\n"
      "each press twice). Loading\n"
      "a slot\n"
      "copies it to the stock save.\n"
      "autosave_enabled=1 in cfg\n"
      "rotates 3 autosaves on zone\n"
      "change + original save.\n"
      "Palace saving allowed\n"
      "when no monster is live." },
    { "MANUAL 6/6 FRIENDLY + HELP",
      "Friendly protection: first hit\n"
      "on a friend/NPC is blocked\n"
      "with a warning; repeat the\n"
      "attack promptly to confirm.\n"
      "Disable in drakkhen-qol.cfg:\n"
      "friendly_protection=0\n"
      "durability_warning=0\n"
      "breakage_percent=100\n"
      "wait_ticks=60\n"
      "E/Esc closes. Left/Right page." },
};
int qol_manual_page_count(void)
{ return (int)(sizeof(k_pages)/sizeof(k_pages[0])); }
int qol_manual_clamp_page(int page)
{
    int n = qol_manual_page_count();
    if (page < 0) return 0;
    if (page >= n) return n - 1;
    return page;
}
const char *qol_manual_page_title(int page)
{ return k_pages[qol_manual_clamp_page(page)].title; }
const char *qol_manual_page_body(int page)
{ return k_pages[qol_manual_clamp_page(page)].body; }

int qol_breakage_limit(int limit, int percent)
{
    long long v;
    if (limit <= 0) return limit;
    if (percent < 0) percent = 0;
    if (percent > 400) percent = 400;
    /* long long with an int-range clamp: the old long product
     * overflowed on Windows (32-bit long) and the cast back to
     * int wrapped to a negative limit for large inputs. */
    v = (long long)limit * percent / 100;
    if (percent > 0 && v < 1) v = 1;
    if (v > 2147483647LL) v = 2147483647LL;
    return (int)v;
}
bool qol_item_durability_warning_ex(const dk_item_t *item,
                                    int breakage_percent)
{
    dk_qol_item_info_t info;
    int limit;
    if (breakage_percent <= 0) return false; /* cannot break */
    if (!item || dk_qol_item_info(item, &info) != 0) return false;
    limit = qol_breakage_limit(21, breakage_percent);
    return info.category == DK_QOL_ITEM_ARMOUR && info.worn &&
           info.power != 0 && info.power < limit;
}
int qol_durability_warning_count_ex(const dk_char_record_t *rec,
                                    int breakage_percent)
{
    int i, n = 0;
    if (!rec) return 0;
    for (i = 0; i < 8; i++)
        if (qol_item_durability_warning_ex(&rec->items[i],
                                           breakage_percent)) n++;
    return n;
}
int qol_durability_warning_count(const dk_char_record_t *rec)
{
    return qol_durability_warning_count_ex(rec, 100);
}
int qol_format_durability_warning_ex(char *buf, size_t cap,
                                     const dk_char_record_t *rec,
                                     int breakage_percent)
{
    int i;
    if (!buf || cap == 0 || !rec) return -1;
    for (i = 0; i < 8; i++) {
        if (qol_item_durability_warning_ex(&rec->items[i],
                                           breakage_percent)) {
            return snprintf(buf, cap, "Warning: %s may break (power %d, R repairs in P)",
                            dk_qol_item_name(&rec->items[i]),
                            rec->items[i].power);
        }
    }
    return snprintf(buf, cap, "Armour OK");
}
int qol_format_durability_warning(char *buf, size_t cap,
                                  const dk_char_record_t *rec)
{
    return qol_format_durability_warning_ex(buf, cap, rec, 100);
}
int qol_repair_worn_armour_ex(dk_char_record_t *rec, int *cost_out,
                              int breakage_percent)
{
    int i, repaired = 0, cost = 0;
    if (cost_out) *cost_out = 0;
    if (!rec) return -1;
    if (breakage_percent <= 0) return 0;
    for (i = 0; i < 8; i++) {
        dk_item_t *item = &rec->items[i];
        int price;
        if (!qol_item_durability_warning_ex(item, breakage_percent))
            continue;
        price = item->price > 0 ? item->price : 1;
        if (rec->jades < (uint32_t)price) continue;
        rec->jades -= (uint32_t)price;
        cost += price;
        item->power = (uint8_t)(item->power + 10 > 255 ? 255 : item->power + 10);
        repaired++;
    }
    if (cost_out) *cost_out = cost;
    return repaired;
}
int qol_repair_worn_armour(dk_char_record_t *rec, int *cost_out)
{
    return qol_repair_worn_armour_ex(rec, cost_out, 100);
}

void qol_friendly_guard_init(qol_friendly_guard_t *g, bool enabled)
{
    if (!g) return;
    g->enabled = enabled; g->pending_key = -1; g->frames_left = 0;
    g->confirmed_key = -1; g->confirmed_frames_left = 0;
}
static bool friendly_applies(const qol_friendly_guard_t *g,
                             bool is_friendly, bool attacker_is_party)
{
    return g && g->enabled && is_friendly && attacker_is_party;
}
bool qol_friendly_guard_check(qol_friendly_guard_t *g, int target_key,
                              bool is_friendly, bool attacker_is_party)
{
    if (!friendly_applies(g, is_friendly, attacker_is_party))
        return true;
    if (g->pending_key == target_key && g->frames_left > 0) {
        g->pending_key = -1; g->frames_left = 0;
        return true;
    }
    g->pending_key = target_key;
    g->frames_left = QOL_FRIENDLY_WINDOW_FRAMES;
    g->confirmed_key = -1; g->confirmed_frames_left = 0;
    return false;
}
bool qol_friendly_guard_check_pre(qol_friendly_guard_t *g,
                                  int target_key, bool is_friendly,
                                  bool attacker_is_party)
{
    if (!friendly_applies(g, is_friendly, attacker_is_party))
        return true;
    if (g->confirmed_key == target_key &&
        g->confirmed_frames_left > 0)
        return true; /* already confirmed; apply consumes it */
    if (g->pending_key == target_key && g->frames_left > 0) {
        g->pending_key = -1; g->frames_left = 0;
        g->confirmed_key = target_key;
        /* Covers the armour->apply sequence in this call stack
         * plus one presented frame if armour absorbs the hit
         * entirely (apply is then never called). */
        g->confirmed_frames_left = 2;
        return true;
    }
    g->pending_key = target_key;
    g->frames_left = QOL_FRIENDLY_WINDOW_FRAMES;
    g->confirmed_key = -1; g->confirmed_frames_left = 0;
    return false;
}
bool qol_friendly_guard_check_apply(qol_friendly_guard_t *g,
                                    int target_key, bool is_friendly,
                                    bool attacker_is_party)
{
    if (!friendly_applies(g, is_friendly, attacker_is_party))
        return true;
    if (g->confirmed_key == target_key &&
        g->confirmed_frames_left > 0) {
        g->confirmed_key = -1; g->confirmed_frames_left = 0;
        return true;
    }
    return qol_friendly_guard_check(g, target_key, is_friendly,
                                    attacker_is_party);
}
void qol_friendly_guard_tick(qol_friendly_guard_t *g)
{
    if (!g) return;
    if (g->frames_left > 0 && --g->frames_left == 0)
        g->pending_key = -1;
    if (g->confirmed_frames_left > 0 &&
        --g->confirmed_frames_left == 0)
        g->confirmed_key = -1;
}
qol_friendly_guard_t *qol_friendly_guard_global(void)
{
    static qol_friendly_guard_t guard;
    static bool ready;
    if (!ready) {
        qol_friendly_guard_init(&guard, true);
        ready = true;
    }
    return &guard;
}
int qol_friendly_key(int attacker_index, int target_key)
{
    /* Clamp both fields so the packing cannot overflow; real
     * attacker indices and target keys are far below these. */
    if (attacker_index < 0) attacker_index = 0;
    if (attacker_index > 1000000) attacker_index = 1000000;
    if (target_key < 0) target_key = 0;
    if (target_key > 999) target_key = 999;
    return attacker_index * 1000 + target_key;
}
int qol_friendly_identity_key(int attacker_index, int slot,
                              const dk_char_record_t *target)
{
    uint32_t h = 2166136261u;
    int i;
    /* FNV-1a over attacker, slot and identity fields.  The
     * offsets are added in unsigned arithmetic: adding them
     * in int overflowed for extreme attacker/slot values. */
    h = (h ^ ((uint32_t)attacker_index + 1u)) * 16777619u;
    h = (h ^ ((uint32_t)slot + 101u)) * 16777619u;
    if (target) {
        for (i = 0; i < 7; i++)
            h = (h ^ (uint8_t)target->name[i]) * 16777619u;
        h = (h ^ target->class_mask_monster) * 16777619u;
        h = (h ^ target->hp_max) * 16777619u;
        h = (h ^ target->level) * 16777619u;
        /* Xp_pool drains in combat; excluding it keeps
         * confirm identity stable. */
    }
    return (int)(h & 0x7FFFFFFFu);
}

qol_wait_result_t qol_wait_advance(int clock_a, int clock_tick,
                                   const int limits[9], int ticks)
{
    qol_wait_result_t r;
    long long remaining = ticks;
    long long cycle = 0;
    int i;
    r.clock_a = clock_a; r.clock_tick = clock_tick; r.hours_crossed = 0;
    if (r.clock_a < 0 || r.clock_a > 8) r.clock_a = 0;
    if (r.clock_tick < 0) r.clock_tick = 0;
    if (!limits || ticks <= 0) return r;
    /* One full clock cycle is sum(limit + 1) ticks and crosses
     * nine hours, returning to the same phase and tick.  Skip
     * whole cycles arithmetically: a hostile tick count near
     * INT_MAX used to loop for billions of iterations.  The
     * skip is only valid once the tick is inside its phase
     * limit, so first step tick by tick until it is (at most
     * a few steps: an over-limit tick crosses on the next
     * step and resets to zero). */
    for (i = 0; i < 9; i++)
        cycle += (long long)(limits[i] < 0 ? 0 : limits[i]) + 1;
    while (remaining > 0) {
        int limit = limits[r.clock_a] < 0 ? 0 : limits[r.clock_a];
        if (r.clock_tick <= limit &&
            remaining <= (long long)limit - r.clock_tick) {
            /* No hour boundary inside the remaining ticks. */
            r.clock_tick += (int)remaining;
            remaining = 0;
            break;
        }
        if (r.clock_tick <= limit && remaining >= cycle) {
            long long cycles = remaining / cycle;
            remaining -= cycles * cycle;
            r.hours_crossed += (int)(cycles * 9);
            continue;
        }
        remaining--;
        /* At or past the limit this tick crosses the hour.
         * Compare before incrementing: an over-limit tick
         * near INT_MAX overflowed the increment. */
        if (r.clock_tick >= limit) {
            r.clock_tick = 0;
            r.clock_a = r.clock_a >= 8 ? 0 : r.clock_a + 1;
            r.hours_crossed++;
        } else {
            r.clock_tick++;
        }
    }
    return r;
}

/* ---- Enhanced auto-combat gates (see qol_help.h) ---- */
static int auto_abs(int v) { return v < 0 ? -v : v; }
static bool auto_active(const dk_char_record_t *rec)
{
    /* +0x22 state byte must be 0 (the dk_eng_attack guard) and
     * the +0x20 cannot-act timer must not be negative (1537). */
    int16_t word_20 = (int16_t)(uint16_t)(
        (uint16_t)rec->unk_1c[4] | ((uint16_t)rec->unk_1c[5] << 8));
    return rec->unk_1c[6] == 0 && word_20 >= 0;
}
static bool auto_busy(const dk_char_record_t *rec)
{
    /* Acted (a player/auto order is in progress), casting a
     * status spell, or not deployed (0x400, as 0db0/02be skip). */
    return (rec->effect_flags &
            (0x00800000u | DK_EFF_STATUS_ACTIVE | 0x00000400u)) != 0;
}
bool qol_auto_combat_in_melee_range(const dk_char_record_t *member,
                                    const dk_char_record_t *monster)
{
    int dx, dy, reach_x, reach_y;
    if (!member || !monster) return false;
    dx = auto_abs((int)member->sprite_x - (int)monster->sprite_x);
    dy = auto_abs((int)member->sprite_y - (int)monster->sprite_y);
    reach_x = (int)member->unk_32[2] + (int)monster->unk_32[2] + 4;
    reach_y = (int)member->unk_32[3] + (int)monster->unk_32[3] + 2;
    return dx <= reach_x && dy <= reach_y;
}
bool qol_auto_combat_melee_ready(const dk_char_record_t *member,
                                 const dk_char_record_t *monster)
{
    if (!member || !monster) return false;
    if (member->hp_cur == 0 || monster->hp_cur == 0) return false;
    if (!auto_active(member) || !auto_active(monster)) return false;
    if (auto_busy(member)) return false;
    if ((member->effect_flags & 0x00000010u) == 0)
        return false; /* spell mode: not melee-ready */
    if (member->unk_59[0] != 0) return false; /* attack cooldown */
    if (member->held_weapon_slot != DK_HELD_EMPTY) {
        const dk_item_t *held;
        if (member->held_weapon_slot >= DK_ITEM_SLOTS) return false;
        held = &member->items[member->held_weapon_slot];
        if (held->id == 0 || held->variant == 1)
            return false; /* empty slot held, or a bow (1537) */
    }
    return qol_auto_combat_in_melee_range(member, monster);
}
int qol_auto_combat_cooldown(const dk_char_record_t *rec)
{
    int cd;
    if (!rec) return 5;
    cd = ((int)(rec->class_mask & 0x0Fu) * 2 + 5) -
         ((int)rec->level / 4);
    if (cd < 3) cd = 3;
    if (cd > 30) cd = 30;
    return cd;
}
static void auto_face(dk_char_record_t *rec,
                      const dk_char_record_t *target)
{
    int dx = auto_abs((int)rec->sprite_x - (int)target->sprite_x);
    int dy = auto_abs((int)rec->sprite_y - (int)target->sprite_y);
    if (dx > dy)
        rec->unk_3c[0] = (uint8_t)(rec->sprite_x > target->sprite_x
                                       ? 4 : 2);
    else
        rec->unk_3c[0] = (uint8_t)(rec->sprite_y > target->sprite_y
                                       ? 1 : 3);
    rec->unk_3c[1] = 0; /* previous direction: restart cycle */
    rec->unk_3e = 0;    /* first animation frame */
}
void qol_auto_combat_swing_pose(dk_char_record_t *member,
                                const dk_char_record_t *target)
{
    if (!member || !target) return;
    auto_face(member, target);
    member->unk_3f[1] = 10; /* +0x40 swing state (16f2) */
}
void qol_autoheal_cast_pose(dk_char_record_t *healer,
                            const dk_char_record_t *target)
{
    if (!healer || !target) return;
    auto_face(healer, target);
    healer->unk_3f[1] = 0x0F; /* +0x40 cast facing lock (03c6) */
}
int qol_autoheal_pick(const dk_char_record_t party[DK_PARTY_SIZE],
                      const int cooldown[DK_PARTY_SIZE],
                      int *target_out)
{
    const dk_qol_spell_info_t *info = dk_qol_spell_info(DK_SPELL_HEALMIN);
    int i, weakest = -1, weakest_pct = 101;
    if (target_out) *target_out = -1;
    if (!party || !info) return -1;
    for (i = 0; i < DK_PARTY_SIZE; i++) {
        const dk_char_record_t *r = &party[i];
        if (r->hp_cur > 0 && r->hp_max > 0 && r->hp_cur < r->hp_max) {
            int pct = (int)r->hp_cur * 100 / (int)r->hp_max;
            if (pct < weakest_pct) { weakest_pct = pct; weakest = i; }
        }
    }
    if (weakest < 0 || weakest_pct >= QOL_AUTOHEAL_THRESHOLD_PCT)
        return -1;
    for (i = 0; i < DK_PARTY_SIZE; i++) {
        const dk_char_record_t *r = &party[i];
        int cost = info->mp_cost;
        if ((r->effect_flags & 0x00080000u) != 0) cost >>= 1;
        if (r->hp_cur == 0 || !auto_active(r) || auto_busy(r))
            continue;
        if (cooldown && cooldown[i] > 0) continue;
        if (((unsigned)r->class_mask & info->class_mask) == 0)
            continue; /* HEALMIN: Magician/Priest only */
        if ((int)r->level < info->min_level) continue;
        if ((int)r->mp_cur < cost) continue;
        if (target_out) *target_out = weakest;
        return i;
    }
    return -1;
}
uint32_t qol_auto_combat_party_fingerprint(
    const dk_char_record_t party[DK_PARTY_SIZE])
{
    uint32_t h = 2166136261u;
    int i, j;
    if (!party) return 0;
    for (i = 0; i < DK_PARTY_SIZE; i++) {
        const dk_char_record_t *r = &party[i];
        for (j = 0; j < 7; j++)
            h = (h ^ (uint8_t)r->name[j]) * 16777619u;
        h = (h ^ r->class_mask) * 16777619u;
        h = (h ^ r->class_mask_monster) * 16777619u;
        h = (h ^ r->hp_max) * 16777619u;
        h = (h ^ r->mp_max) * 16777619u;
        h = (h ^ r->level) * 16777619u;
    }
    return h ? h : 1u;
}
