/* engine_run.c -- engine run-control state (quit flag, frame cap/count).
 *
 * Single instance of the state declared in drakkhen/engine_run.h.
 * Moved here from main.c in the verification fix
 * (2026-12-06): screens.c's  R5 quit/frame-cap checks in
 * the 11dc:0ebe interior and shop loops need these symbols, but
 * the subsystem test executables link the subsystem libraries
 * without drakkhen_engine_main, where the state used to live, so
 * the build failed at link time with undefined references to
 * dk_engine_quit_requested / dk_engine_frame_cap_reached.
 * drakkhen_core is linked by every subsystem library and test,
 * so the state lives here now.  Semantics unchanged.
 */

#include "drakkhen/engine_run.h"

#include <limits.h>

/* Module state. */
static int g_frame_cap = 0;
static int g_frame_count = 0;
static bool g_quit = false;

void dk_engine_set_frame_cap(int cap)
{
    g_frame_cap = cap < 0 ? 0 : cap;
}

int dk_engine_frame_count(void)
{
    return g_frame_count;
}

bool dk_engine_frame_cap_reached(void)
{
    return g_frame_cap > 0 && g_frame_count >= g_frame_cap;
}

void dk_engine_note_frame_completed(int only_if_capped)
{
    if (!only_if_capped || g_frame_cap > 0) {
        /* Saturate at INT_MAX: uncapped counting used to
         * overflow signed int after INT_MAX frames. */
        if ((g_frame_cap == 0 || g_frame_count < g_frame_cap) &&
            g_frame_count < INT_MAX)
            g_frame_count++;
    }
}

void dk_engine_request_quit(void)
{
    g_quit = true;
}

bool dk_engine_quit_requested(void)
{
    return g_quit;
}

void dk_engine_reset_run_state(void)
{
    g_quit = false;
    g_frame_count = 0;
}
