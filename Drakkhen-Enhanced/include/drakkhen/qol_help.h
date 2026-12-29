/* qol_help.h -- QoL 17-20: manual/tutorial, durability
 * warning/repair, friendly-target protection, wait command.
 * Defaults: manual/wait are new keys only; durability warning
 * on (display/log only), breakage 100% (original), repair
 * available in inventory panel; friendly protection on
 * (first party->friendly hit blocked with warning, repeat
 * within window allowed).  Set friendly_protection=0 or
 * durability_warning=0 for behaviour exactly. */
#ifndef DRAKKHEN_QOL_HELP_H
#define DRAKKHEN_QOL_HELP_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "drakkhen/records.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool durability_warning;
    int breakage_percent; /* 0..400, 100 original */
    bool friendly_protection;
    int wait_ticks; /* clock ticks per . press, 1..600 */
    bool auto_pause; /* Low-HP/death auto-pause */
    bool autosave_enabled; /* Opt-in, default off */
    bool auto_combat; /* Counterattack + auto-heal/focus-fire;
                       * auto_combat=0 in cfg disables all three */
} qol_help_settings_t;
void qol_help_defaults(qol_help_settings_t *out);
void qol_help_sanitize(qol_help_settings_t *s);

/* 17 manual: pages of verified help text. */
int qol_manual_page_count(void);
const char *qol_manual_page_title(int page);
const char *qol_manual_page_body(int page); /* \n lines, <=38 chars */
int qol_manual_clamp_page(int page);

/* 18 durability: armour breaks in 1a4a:0537 when worn armour
 * power!=0 and power < incoming limit.  The warning
 * threshold scales with breakage_percent exactly like the
 * break limit (power < scaled limit 21; at 100% that is the
 * old power <= 20).  breakage_percent 0 suppresses warnings
 * and repair entirely (armour cannot break).  The non-_ex
 * forms use 100%. */
bool qol_item_durability_warning_ex(const dk_item_t *item,
                                    int breakage_percent);
int qol_durability_warning_count(const dk_char_record_t *rec);
int qol_durability_warning_count_ex(const dk_char_record_t *rec,
                                    int breakage_percent);
int qol_format_durability_warning(char *buf, size_t cap,
                                  const dk_char_record_t *rec);
int qol_format_durability_warning_ex(char *buf, size_t cap,
                                     const dk_char_record_t *rec,
                                     int breakage_percent);
/* Effective break limit after breakage_percent scaling. */
int qol_breakage_limit(int limit, int percent);
/* Repair worn armour: raise power by 10 (cap 255) per item,
 * cost = item price jades each (min 1), paid from rec->jades.
 * Only items below the scaled warning threshold.  Returns
 * repaired count, or -1 bad args.  No RNG, no other state. */
int qol_repair_worn_armour(dk_char_record_t *rec, int *cost_out);
int qol_repair_worn_armour_ex(dk_char_record_t *rec, int *cost_out,
                              int breakage_percent);

/* 19 friendly protection state machine.  Caller identifies a
 * friendly target (party member or same faction as party).
 * First hit on a target key is blocked; a repeat on same key
 * within window_frames is allowed (confirmation); other keys
 * reset.  Disabled = always allow. */
typedef struct {
    bool enabled;
    int pending_key; /* -1 none */
    int frames_left;
    /* Two-phase confirmation: a repeat hit confirmed
     * by the pre-armour check leaves a short-lived confirmed
     * key that the apply-damage check consumes, so the same
     * hit is not blocked twice and a blocked hit never reaches
     * armour absorption. */
    int confirmed_key; /* -1 none */
    int confirmed_frames_left;
} qol_friendly_guard_t;
void qol_friendly_guard_init(qol_friendly_guard_t *g, bool enabled);
/* Returns true if hit may proceed. */
bool qol_friendly_guard_check(qol_friendly_guard_t *g, int target_key,
                              bool is_friendly, bool attacker_is_party);
/* Pre-armour check (melee/spell entry): same first-hit block;
 * a confirming repeat records confirmed_key for check_apply. */
bool qol_friendly_guard_check_pre(qol_friendly_guard_t *g,
                                  int target_key, bool is_friendly,
                                  bool attacker_is_party);
/* Apply-damage check: consumes a matching confirmation from
 * check_pre; otherwise behaves exactly like check. */
bool qol_friendly_guard_check_apply(qol_friendly_guard_t *g,
                                    int target_key, bool is_friendly,
                                    bool attacker_is_party);
void qol_friendly_guard_tick(qol_friendly_guard_t *g);
#define QOL_FRIENDLY_WINDOW_FRAMES 600
/* One shared guard, ticked once per presented frame
 * by the top-level loop (not once per hit, which let a
 * confirmation arrive arbitrarily late).  The key combines
 * attacker and target so a different attacker's first hit is
 * not a confirmation. */
qol_friendly_guard_t *qol_friendly_guard_global(void);
int qol_friendly_key(int attacker_index, int target_key);
/* Identity key: attacker + record slot + stable
 * identity fields of the target record (name bytes, monster
 * class mask, hp_max, level, xp_pool).  A different occupant
 * reusing the same record slot therefore does not inherit a
 * pending confirmation unless every identity field matches
 * (an identical respawn is indistinguishable without a core
 * generation counter).  Always >= 0. */
int qol_friendly_identity_key(int attacker_index, int slot,
                              const dk_char_record_t *target);

/* 20 wait: pure clock advance plan.  Given clock_a 0..8 and
 * tick, and per-hour limits[9], advance ticks interruptibly
 * in caller chunks; returns hours crossed.  No regen: caller
 * runs only the clock function, preserving original rules. */
typedef struct { int clock_a; int clock_tick; int hours_crossed; } qol_wait_result_t;
qol_wait_result_t qol_wait_advance(int clock_a, int clock_tick,
                                   const int limits[9], int ticks);

/* Enhanced auto-combat helpers (pure, no RNG/state): the
 * counterattack in combat.c and the auto-heal in main.c share
 * these gates so they can be regression-tested without a frame.
 * Record fields used: +0x22 state byte (unk_1c[6], 0 = active),
 * +0x20 cannot-act timer (unk_1c[4..5]), +0x59 attack countdown
 * (unk_59[0]), direction bytes +0x3C/+0x3D, frame +0x3E and
 * animation state/count +0x3F/+0x40 (unk_3f[0]/[1]). */
#define QOL_AUTOHEAL_THRESHOLD_PCT 35
#define QOL_AUTOHEAL_COOLDOWN_FRAMES 60
/* Melee-ready: living, active, weapon mode, empty-handed or a
 * real non-bow held weapon, not already acted/casting, attack
 * countdown expired, and the monster inside sprite-rect melee
 * range (half-widths/heights plus a small weapon-reach slack).
 * A far-away or spell-mode member is left to the player's order
 * (or auto-combat's move-to-target order), never teleports a hit. */
bool qol_auto_combat_in_melee_range(const dk_char_record_t *member,
                                    const dk_char_record_t *monster);
bool qol_auto_combat_melee_ready(const dk_char_record_t *member,
                                 const dk_char_record_t *monster);
/* The 1c82:16f2 attack countdown, clamped so a high level or a
 * corrupt class mask can never wrap it to a huge/zero wait. */
int qol_auto_combat_cooldown(const dk_char_record_t *rec);
/* Start the swing/cast pose the animation tick (1564:0db0)
 * advances: face the target (1f9d:1f99 direction rule), reset
 * previous-direction/frame, and set +0x40 to 10 (swing, as
 * 1c82:16f2 does) or 0x0F (cast facing lock, as 170e:03c6). */
void qol_auto_combat_swing_pose(dk_char_record_t *member,
                                const dk_char_record_t *target);
void qol_autoheal_cast_pose(dk_char_record_t *healer,
                            const dk_char_record_t *target);
/* Pick an auto-heal: weakest living member under the threshold
 * and the first healer who can actually cast HEALMIN (class
 * mask + minimum level from the spell table -- Drakkhen has no
 * separate known-spells list -- MP cost with the half-cost flag,
 * alive/active, not acted/casting, cooldown expired).  Returns
 * the healer index and sets *target_out, or -1 (target -1). */
int qol_autoheal_pick(const dk_char_record_t party[DK_PARTY_SIZE],
                      const int cooldown[DK_PARTY_SIZE],
                      int *target_out);
/* Identity fingerprint of the party (names/classes/maxima, not
 * current HP/MP): a change means a load/new party, so stale
 * auto-combat frame/cooldown/defend state must reset. */
uint32_t qol_auto_combat_party_fingerprint(
    const dk_char_record_t party[DK_PARTY_SIZE]);

#ifdef __cplusplus
}
#endif
#endif
