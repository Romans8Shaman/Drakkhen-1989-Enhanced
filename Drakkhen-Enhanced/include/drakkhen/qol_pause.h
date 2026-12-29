/*
 * qol_pause.h -- QoL item 6: pause toggle, slow-motion, auto-pause.
 *
 * A pure state machine: it owns no clock, no RNG and no engine
 * state.  The top-level frame loop asks, once per presented frame,
 * "may the game tick this frame?" (dk_qol_pause_should_run) and
 * only runs the game tick (clock / regen / effects / RNG / combat)
 * when the answer is yes.  Skipped frames must still pump input
 * (so the player can unpause) and present, but must not advance
 * any game state -- that gating discipline is the caller's job;
 * this module only decides.
 *
 * Defaults are faithful: realtime (100%), not paused.  Auto-pause
 * is enabled by default (it is the requested QoL behaviour) but
 * only fires on an EDGE -- a living member crossing from above
 * 25% HP to at-or-below 25%, or from alive to dead.  A party
 * first observed already low/dead (e.g. a loaded save) does not
 * trigger it, and resuming while still low does not re-trigger
 * it until the member heals above 25% and crosses down again.
 *
 * Slow-motion is frame gating, not time scaling inside the tick:
 * 50% runs 1 of every 2 frames, 25% runs 1 of every 4.  The game
 * tick itself is byte-identical whenever it runs, so determinism
 * of a run-frame sequence is preserved; only wall-clock pace
 * changes.  Changing speed (or pausing/resuming) resets the gate
 * phase so the next frame after a resume always runs.
 */

#ifndef DRAKKHEN_QOL_PAUSE_H
#define DRAKKHEN_QOL_PAUSE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DK_QOL_PAUSE_PARTY_MAX 4
/* Auto-pause threshold: hp_cur * 4 <= hp_max  (<= 25%). */
#define DK_QOL_AUTOPAUSE_HP_PERCENT 25

typedef enum {
    DK_QOL_SPEED_QUARTER = 25,
    DK_QOL_SPEED_HALF = 50,
    DK_QOL_SPEED_REALTIME = 100
} dk_qol_speed_t;

typedef enum {
    DK_QOL_AUTOPAUSE_NONE = 0,
    DK_QOL_AUTOPAUSE_LOW_HP, /* crossed to <= 25% HP, still alive */
    DK_QOL_AUTOPAUSE_DEATH   /* crossed alive -> dead (wins ties) */
} dk_qol_autopause_event_t;

typedef struct {
    bool paused;        /* manual pause toggle */
    bool auto_paused;   /* set by dk_qol_pause_observe_party */
    bool focus_paused;  /* set on focus loss, cleared on regain */
    bool autopause_enabled;
    int speed_percent;  /* 100 / 50 / 25 */
    uint64_t tick;      /* presented frames decided so far */
    uint64_t frames_run;
    uint64_t frames_skipped;
    /* Gate phase: presented frames since the last run frame.
     * Reset on speed change / pause / resume. */
    unsigned phase;
    /* Auto-pause edge tracking, per party slot. */
    bool hp_seen[DK_QOL_PAUSE_PARTY_MAX];
    bool hp_was_low[DK_QOL_PAUSE_PARTY_MAX];
    bool hp_was_dead[DK_QOL_PAUSE_PARTY_MAX];
    int autopause_member; /* slot that last auto-paused, -1 none */
} dk_qol_pause_t;

/* Realtime, unpaused, auto-pause enabled, no HP baseline yet. */
void dk_qol_pause_init(dk_qol_pause_t *p);

/* The process-wide instance the engine frame loop gates on.
 * Lazily initialised to the defaults above.  UI code toggles
 * pause/speed through this; tests use their own instances. */
dk_qol_pause_t *dk_qol_pause_global(void);

bool dk_qol_pause_is_paused(const dk_qol_pause_t *p);

/* Thread-safe snapshot of the GLOBAL instance's paused
 * state, for the SDL audio callback: while paused the
 * callback outputs silence without rendering, so the
 * music/SFX sequencers freeze and resume in place instead
 * of playing on under the pause.  Published atomically by
 * every mutator when it changes the global instance. */
bool dk_qol_pause_global_is_paused(void);
/* Focus loss/gain: gain resumes only a focus pause,
 * never a manual or auto pause. */
void dk_qol_pause_focus_lost(dk_qol_pause_t *p);
void dk_qol_pause_focus_gained(dk_qol_pause_t *p);
void dk_qol_pause_set_paused(dk_qol_pause_t *p, bool paused);
void dk_qol_pause_toggle(dk_qol_pause_t *p);
/* Clear manual AND auto pause (the "resume" action). */
void dk_qol_pause_resume(dk_qol_pause_t *p);

int dk_qol_pause_speed_percent(const dk_qol_pause_t *p);
/* Accepts exactly 100/50/25; returns false (no change) otherwise. */
bool dk_qol_pause_set_speed(dk_qol_pause_t *p, int speed_percent);
/* 100 -> 50 -> 25 -> 100.  Returns the new speed. */
int dk_qol_pause_cycle_speed(dk_qol_pause_t *p);

void dk_qol_pause_set_autopause_enabled(dk_qol_pause_t *p, bool enabled);
/* Forget HP edge baseline + auto-pause (load/new game). */
void dk_qol_pause_reset_baseline(dk_qol_pause_t *p);

/*
 * Pure decision for a caller-owned tick counter: given the
 * presented-frame index `tick` (0-based, monotonic), should the
 * game tick run?  Paused: never.  100%: always.  50%: even
 * ticks.  25%: ticks divisible by 4.  Any other speed is treated
 * as realtime.  Callers that own their counter can use this
 * directly; dk_qol_pause_should_run is the stateful wrapper.
 */
bool dk_qol_pause_decide_for_tick(bool paused, int speed_percent,
                                  uint64_t tick);

/*
 * Stateful per-presented-frame decision.  Call exactly once per
 * presented frame, after pumping input and after
 * dk_qol_pause_observe_party.  Returns true when the caller may
 * run one game tick this frame.  Updates tick/run/skip counters.
 */
bool dk_qol_pause_should_run(dk_qol_pause_t *p);

/*
 * Feed current party HP (count clamped to 4; hp_max 0 = empty
 * slot, ignored).  On a low-HP or death edge (and auto-pause
 * enabled) sets auto_paused and returns the event; death takes
 * precedence when both happen in one observation.  The first
 * observation of each slot only establishes the baseline.
 * Call once per presented frame, before should_run, so the
 * frame that crosses the threshold is itself gated.
 */
dk_qol_autopause_event_t dk_qol_pause_observe_party(
    dk_qol_pause_t *p, const uint8_t *hp_cur, const uint8_t *hp_max,
    int count);

#ifdef __cplusplus
}
#endif

#endif /* DRAKKHEN_QOL_PAUSE_H */
