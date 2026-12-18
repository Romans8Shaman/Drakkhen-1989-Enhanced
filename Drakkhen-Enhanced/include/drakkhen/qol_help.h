/* qol_help.h -- QoL 17-20: manual/tutorial, durability
 * warning/repair, friendly-target protection, wait command.
 * Defaults: manual/wait are new keys only; durability warning
 * on (display/log only), breakage 100% (original), repair
 * available in inventory panel; friendly protection on
 * (first party->friendly hit blocked with warning, repeat
 * within window allowed).  Set friendly_protection=0 or
 * durability_warning=0 for Stage 35 behaviour exactly. */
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
    bool auto_pause; /* Stage 44: low-HP/death auto-pause */
    bool autosave_enabled; /* Stage 48: opt-in, default off */
} qol_help_settings_t;
void qol_help_defaults(qol_help_settings_t *out);
void qol_help_sanitize(qol_help_settings_t *s);

/* 17 manual: pages of verified help text. */
int qol_manual_page_count(void);
const char *qol_manual_page_title(int page);
const char *qol_manual_page_body(int page); /* \n lines, <=38 chars */
int qol_manual_clamp_page(int page);

/* 18 durability: armour breaks in 1a4a:0537 when worn armour
 * power !=0 and power < incoming limit.  Stage 41: the warning
 * threshold scales with breakage_percent exactly like the
 * break limit (power < scaled limit 21; at 100% that is the
 * old power <= 20).  breakage_percent 0 suppresses warnings
 * and repair entirely (armour cannot break).  The non-_ex
 * forms use 100%. */
bool qol_item_durability_warning(const dk_item_t *item);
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
    /* Stage 41 two-phase confirmation: a repeat hit confirmed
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
/* Stage 40: one shared guard, ticked once per presented frame
 * by the top-level loop (not once per hit, which let a
 * confirmation arrive arbitrarily late).  The key combines
 * attacker and target so a different attacker's first hit is
 * not a confirmation. */
qol_friendly_guard_t *qol_friendly_guard_global(void);
int qol_friendly_key(int attacker_index, int target_key);
/* Stage 41 identity key: attacker + record slot + stable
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

#ifdef __cplusplus
}
#endif
#endif
