/* script_input.h -- scripted (synthetic) input for the headless
 * harness and tests (Wave 3, 2026-11-28).
 *
 * The stub platform produces no input at all, and the SDL2 platform
 * needs a real keyboard/mouse, so a scripted playthrough needs a
 * way to feed synthetic events into dk_input_pump.  This module is
 * that way: a small FIFO of drak_event values that drak_poll_event()
 * (both platform implementations) consults before its real source,
 * plus a held-key set consulted by drak_key_is_down().
 *
 * Delivery is counted in PUMPS, not frames: dk_input_pump() calls
 * drak_script_begin_pump() once per invocation, and each queued
 * event carries the pump number it becomes deliverable at.  That
 * matters because the game waits for input inside its own loops
 * (1a4a:0214, 1055:0d1e's Return-release wait, 1b20:139f's
 * button-release wait): those loops pump repeatedly, so an event
 * scheduled a few pumps ahead arrives in the middle of the wait --
 * which a plain FIFO could never do, since one pump drains the
 * whole queue.  A test schedules a press for pump N and the
 * matching release for pump N+2, and the wait in between sees
 * exactly the press-then-release the original's keyboard ISR
 * would have fed it.
 *
 * The queue is strictly FIFO: an event scheduled far ahead
 * blocks later-queued events behind it, even ones due sooner,
 * so schedule in delivery order.
 *
 * The synthetic joystick level can likewise be
 * scheduled by pump count (
 * drak_script_set_joystick_delayed): a press, an axis move and
 * the matching release land on chosen pumps, so a wait-for-
 * release loop in either the engine pump or the creator pump
 * (both advance the same counter, then poll the stick) sees a
 * press-hold-release mid-flow instead of a level stuck on.
 *
 * The module is plain C11, part of drakkhen_core, and works in
 * both builds (the SDL2 build delivers scripted events before
 * real SDL events).  drak_script_clear() resets all state; tests
 * should call it between sections.
 */

#ifndef DRAKKHEN_SCRIPT_INPUT_H
#define DRAKKHEN_SCRIPT_INPUT_H

#include <stdbool.h>

#include "drakkhen/platform.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Enqueue `ev` for delivery at the next pump (delay 0).  Returns
 * false if the queue (256 entries) is full. */
bool drak_script_inject(const drak_event *ev);

/* Enqueue `ev` for delivery after `pumps` more dk_input_pump()
 * calls (pumps <= 0 means the next pump).  Returns false if the
 * queue is full or the delay would overflow the pump counter. */
bool drak_script_inject_delayed(const drak_event *ev, int pumps);

/* Enqueue a key tap: KEY_DOWN for `key` at the next pump and the
 * matching KEY_UP one pump later.  The one-pump hold is long
 * enough for a wait loop that pumps once per iteration to see
 * the press (1055:0d1e's Return handling, 1a4a:0214's key wait,
 * the 182f intro skip), and short enough that the release is
 * always delivered by the following pump, so a tap injected
 * inside one frame cannot leak a held key into the next frame's
 * key dispatch.  Returns false if the queue has no room for
 * both events (neither is queued then).  Used by the headless
 * auto-Return in dk_input_pump. */
bool drak_script_inject_key_tap(int key);

/* Set/clear a synthetic held key, reported by drak_key_is_down()
 * (ORed with the real key state in the SDL2 build).  KEY_DOWN /
 * KEY_UP events delivered from the queue update this set too, so
 * event-driven and state-driven input stay consistent. */
void drak_script_set_key(int key, int down);

/* True while `key` is held in the scripted set. */
bool drak_script_key_is_down(int key);

/* Set/clear a synthetic joystick level, reported by
 * drak_joystick_poll() in both builds ahead of any real stick,
 * so the pump's axis/button mapping is deterministically
 * testable headless.  present=0 clears it.  drak_script_clear()
 * clears it too.  An immediate set does not cancel levels
 * scheduled with drak_script_set_joystick_delayed(): a pending
 * entry still overwrites this level when its pump arrives
 * (the same relation drak_script_set_key has to queued
 * KEY_UP events). */
void drak_script_set_joystick(int present, int axis_x, int axis_y,
                              uint32_t buttons);

/* Schedule a synthetic joystick level to take effect `pumps`
 * pumps from now.  The entry becomes effective when
 * the pump counter reaches its due pump -- applied by
 * drak_script_begin_pump() at that pump boundary, before the
 * engine/creator pump polls the stick, so the whole pump sees
 * the new level.  pumps=1 therefore lands on the next pump;
 * pumps<=0 is due at once and is visible to the next joystick
 * poll even between pumps (as is any entry already due, e.g.
 * under the engine's passive pump, which does not advance the
 * counter).  Press-hold-release is two entries, e.g. a press
 * at pumps=1 and the centred release (present=1, axes 0,
 * buttons 0) at pumps=3: pumps 1-2 see the press held, pump 3
 * sees the release.  present=0 instead removes the stick
 * entirely at the due pump.  Entries apply in due-pump order
 * (scheduling order within one pump, last one wins); unlike
 * the event queue an entry due sooner is not blocked behind
 * one scheduled earlier for later, and levels due on the same
 * pump are not separately observed -- space a press and its
 * release at least one pump apart.  The queue holds 256
 * entries; returns false if it is full (or the delay would
 * overflow the pump counter).  drak_script_clear() drops all
 * pending entries. */
bool drak_script_set_joystick_delayed(int pumps, int present,
                                      int axis_x, int axis_y,
                                      uint32_t buttons);

/* Read the synthetic joystick level into `out`; false when
 * none is set.  Called by the platform drak_joystick_poll().
 * Applies any scheduled levels already due (see above) first. */
bool drak_script_joystick_poll(drak_joystick_state_t *out);

/* Advance the pump counter by one and apply scheduled
 * joystick levels due at the new count.  Called by
 * dk_input_pump() and the creator pump (once per invocation),
 * and by the launcher calibration waits (once per wait-loop
 * iteration, plus once before its presence poll --);
 * game tests do not call it directly. */
void drak_script_begin_pump(void);

/* The current pump count (how many dk_input_pump() calls have
 * run).  A debug aid for tuning scripted-input phase: events are
 * delivered by pump number, so a test that must land an event on
 * a particular pump (e.g. 139f's pre-switch pump) reads this to
 * work out the delay. */
int drak_script_pump_count(void);

/* Pop the next due scripted event into `ev`; false when none is
 * due.  Called by the platform drak_poll_event() implementations
 * before their real source. */
bool drak_script_poll(drak_event *ev);

/* True while any scripted input is pending or held (queued
 * events, held keys, a synthetic joystick, or a scheduled
 * joystick level not yet due).  The platform's input-wait
 * sleep consults this so a scripted run never sleeps in a wait
 * loop. */
bool drak_script_input_active(void);

/* Drop all queued events and scheduled joystick levels, and
 * clear the held-key set, the joystick level and the pump
 * counter.  Also clears the platform's held mouse-button mask
 * (below): a scripted press with no matching release otherwise
 * left the button held into the next section/run, now that the
 * pumps derive button levels from that mask. */
void drak_script_clear(void);

/* Implemented by each platform (stub and SDL2): forget the held
 * mouse-button mask.  Called by drak_script_clear. */
void drak_platform_reset_mouse_buttons(void);

#ifdef __cplusplus
}
#endif

#endif /* DRAKKHEN_SCRIPT_INPUT_H */
