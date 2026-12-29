/* qol_pause.c -- see drakkhen/qol_pause.h. */

#include "drakkhen/qol_pause.h"

#if defined(_MSC_VER)
#include <intrin.h>
#else
#include <stdatomic.h>
#endif
#include <stddef.h>
#include <string.h>

/* The global instance and its atomic paused snapshot for
 * the audio thread (see qol_pause.h).  Same interlocked /
 * C11-atomic pattern as the settings audio snapshot. */
static dk_qol_pause_t g_global;
static bool g_global_initialised;
#if defined(_MSC_VER)
static volatile long g_global_paused;
#else
static _Atomic int g_global_paused;
#endif

static void publish_global_paused(const dk_qol_pause_t *p)
{
    if (p != &g_global)
        return;
#if defined(_MSC_VER)
    (void)_InterlockedExchange(
        &g_global_paused,
        (p->paused || p->auto_paused || p->focus_paused) ? 1 : 0);
#else
    atomic_store_explicit(
        &g_global_paused,
        (p->paused || p->auto_paused || p->focus_paused) ? 1 : 0,
        memory_order_release);
#endif
}

bool dk_qol_pause_global_is_paused(void)
{
#if defined(_MSC_VER)
    return _InterlockedCompareExchange(&g_global_paused, 0, 0) != 0;
#else
    return atomic_load_explicit(&g_global_paused,
                                memory_order_acquire) != 0;
#endif
}

void dk_qol_pause_init(dk_qol_pause_t *p)
{
    if (!p)
        return;
    memset(p, 0, sizeof(*p));
    p->autopause_enabled = true;
    p->speed_percent = DK_QOL_SPEED_REALTIME;
    p->autopause_member = -1;
    publish_global_paused(p);
}

dk_qol_pause_t *dk_qol_pause_global(void)
{
    if (!g_global_initialised) {
        dk_qol_pause_init(&g_global);
        g_global_initialised = true;
    }
    return &g_global;
}

bool dk_qol_pause_is_paused(const dk_qol_pause_t *p)
{
    return p && (p->paused || p->auto_paused || p->focus_paused);
}

void dk_qol_pause_focus_lost(dk_qol_pause_t *p)
{
    if (!p)
        return;
    p->focus_paused = true;
    p->phase = 0;
    publish_global_paused(p);
}

void dk_qol_pause_focus_gained(dk_qol_pause_t *p)
{
    if (!p)
        return;
    p->focus_paused = false;
    p->phase = 0;
    publish_global_paused(p);
}

void dk_qol_pause_set_paused(dk_qol_pause_t *p, bool paused)
{
    if (!p)
        return;
    p->paused = paused;
    p->phase = 0; /* next frame after a resume always runs */
    publish_global_paused(p);
}

void dk_qol_pause_toggle(dk_qol_pause_t *p)
{
    if (!p)
        return;
    if (dk_qol_pause_is_paused(p))
        dk_qol_pause_resume(p);
    else
        dk_qol_pause_set_paused(p, true);
}

void dk_qol_pause_resume(dk_qol_pause_t *p)
{
    if (!p)
        return;
    p->paused = false;
    p->auto_paused = false;
    p->focus_paused = false;
    p->phase = 0;
    publish_global_paused(p);
}

int dk_qol_pause_speed_percent(const dk_qol_pause_t *p)
{
    return p ? p->speed_percent : DK_QOL_SPEED_REALTIME;
}

bool dk_qol_pause_set_speed(dk_qol_pause_t *p, int speed_percent)
{
    if (!p)
        return false;
    if (speed_percent != DK_QOL_SPEED_REALTIME &&
        speed_percent != DK_QOL_SPEED_HALF &&
        speed_percent != DK_QOL_SPEED_QUARTER)
        return false;
    p->speed_percent = speed_percent;
    p->phase = 0; /* responsive: next presented frame runs */
    return true;
}

int dk_qol_pause_cycle_speed(dk_qol_pause_t *p)
{
    int next;
    if (!p)
        return DK_QOL_SPEED_REALTIME;
    next = p->speed_percent == DK_QOL_SPEED_REALTIME
               ? DK_QOL_SPEED_HALF
               : p->speed_percent == DK_QOL_SPEED_HALF
                     ? DK_QOL_SPEED_QUARTER
                     : DK_QOL_SPEED_REALTIME;
    (void)dk_qol_pause_set_speed(p, next);
    return next;
}

void dk_qol_pause_set_autopause_enabled(dk_qol_pause_t *p, bool enabled)
{
    if (!p)
        return;
    p->autopause_enabled = enabled;
    if (!enabled)
        p->auto_paused = false; /* Disabling resumes auto */
    publish_global_paused(p);
}

void dk_qol_pause_reset_baseline(dk_qol_pause_t *p)
{
    if (!p)
        return;
    memset(p->hp_seen, 0, sizeof(p->hp_seen));
    memset(p->hp_was_low, 0, sizeof(p->hp_was_low));
    memset(p->hp_was_dead, 0, sizeof(p->hp_was_dead));
    p->auto_paused = false;
    p->autopause_member = -1;
    publish_global_paused(p);
}

static unsigned divisor_for_speed(int speed_percent)
{
    if (speed_percent == DK_QOL_SPEED_HALF)
        return 2;
    if (speed_percent == DK_QOL_SPEED_QUARTER)
        return 4;
    return 1;
}

bool dk_qol_pause_decide_for_tick(bool paused, int speed_percent,
                                  uint64_t tick)
{
    if (paused)
        return false;
    return tick % divisor_for_speed(speed_percent) == 0;
}

bool dk_qol_pause_should_run(dk_qol_pause_t *p)
{
    bool run;
    if (!p)
        return true; /* no state: faithful realtime */
    p->tick++;
    if (dk_qol_pause_is_paused(p)) {
        run = false;
    } else if (p->phase == 0) {
        run = true;
    } else {
        run = false;
    }
    if (run) {
        p->frames_run++;
        p->phase = 1 % divisor_for_speed(p->speed_percent);
    } else {
        p->frames_skipped++;
        if (!dk_qol_pause_is_paused(p)) {
            p->phase++;
            if (p->phase >= divisor_for_speed(p->speed_percent))
                p->phase = 0;
        }
    }
    return run;
}

dk_qol_autopause_event_t dk_qol_pause_observe_party(
    dk_qol_pause_t *p, const uint8_t *hp_cur, const uint8_t *hp_max,
    int count)
{
    dk_qol_autopause_event_t event = DK_QOL_AUTOPAUSE_NONE;
    int member = -1;
    int i;
    if (!p || !hp_cur || !hp_max)
        return DK_QOL_AUTOPAUSE_NONE;
    if (count > DK_QOL_PAUSE_PARTY_MAX)
        count = DK_QOL_PAUSE_PARTY_MAX;
    for (i = 0; i < count; i++) {
        bool dead, low;
        if (hp_max[i] == 0)
            continue; /* empty slot: no baseline, no event */
        dead = hp_cur[i] == 0;
        /* <= 25% exactly, integer-only: hp_cur/hp_max <= 1/4. */
        low = !dead &&
              (unsigned)hp_cur[i] * 4u <= (unsigned)hp_max[i];
        if (p->hp_seen[i] && p->autopause_enabled && !p->paused) {
            if (dead && !p->hp_was_dead[i]) {
                event = DK_QOL_AUTOPAUSE_DEATH;
                member = i;
            } else if (low && !p->hp_was_low[i] &&
                       event != DK_QOL_AUTOPAUSE_DEATH) {
                event = DK_QOL_AUTOPAUSE_LOW_HP;
                member = i;
            }
        }
        p->hp_seen[i] = true;
        p->hp_was_dead[i] = dead;
        p->hp_was_low[i] = low;
    }
    if (event != DK_QOL_AUTOPAUSE_NONE) {
        p->auto_paused = true;
        p->autopause_member = member;
        p->phase = 0;
        publish_global_paused(p);
    }
    return event;
}
