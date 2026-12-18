/* engine_run.h -- engine run-control state (quit flag, frame cap/count).
 *
 * The headless / interactive run state that every engine loop tests:
 * the quit flag (set by FUN_13ad_16a4 and by dk_input_pump on a QUIT
 * event) and the frame cap/count used by `--headless --frames N`
 * deterministic runs (see the "Runtime configuration" comment in
 * main.h for what counts as a frame).
 *
 * This state used to live in main.c (file-static globals, with the
 * accessors declared in main.h). That broke the build the moment a
 * subsystem file needed it: Stage 8's R5 fix made screens.c test
 * the quit flag / frame cap in the 11dc:0ebe interior and shop
 * loops, but the subsystem test executables link the subsystem
 * libraries without drakkhen_engine_main, so the symbols were
 * undefined at link time. The state therefore lives here, in
 * drakkhen_core, which every subsystem library and test links;
 * main.h re-exports these declarations for its existing callers.
 * There is exactly one instance of the state; moving it changed
 * no semantics (Stage 8 verification fix, 2026-12-06).
 */

#ifndef DRAKKHEN_ENGINE_RUN_H
#define DRAKKHEN_ENGINE_RUN_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Cap on frames for dk_engine_run_frames() / the 1055:0ff8 loop
 * (0 = run until the quit flag).  The headless run sets this. */
void dk_engine_set_frame_cap(int cap);
int dk_engine_frame_count(void);
bool dk_engine_frame_cap_reached(void);

/* Record one completed counted frame.  `only_if_capped` is for the
 * 1055:0ff8 top loop: uncapped interactive play must not grow the
 * counter (the original has no such counter).  The count is
 * clamped at the cap so a nested loop completing the last frame
 * cannot make an outer frame overshoot it.  (The headless
 * watchdog's pump counters are reset by main.c's own wrapper,
 * not here.) */
void dk_engine_note_frame_completed(int only_if_capped);

/* Quit flag: set by FUN_13ad_16a4 (quit handler) and by
 * dk_input_pump on a QUIT event.  The loops test it; the executable
 * shuts the platform down and returns from main when it is set. */
void dk_engine_request_quit(void);
bool dk_engine_quit_requested(void);

/* Reset the run-control state: clear the quit flag and zero the
 * frame count.  main.c's dk_engine_clear_quit() calls this and
 * additionally resets the headless watchdog's pump counters. */
void dk_engine_reset_run_state(void);

#ifdef __cplusplus
}
#endif

#endif /* DRAKKHEN_ENGINE_RUN_H */
