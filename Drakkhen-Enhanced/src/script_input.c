/* script_input.c -- scripted (synthetic) input for the headless
 * harness and tests.  See script_input.h for the design: a FIFO of
 * events tagged with the pump number they become deliverable at,
 * a held-key set, and a synthetic joystick level that can itself
 * be scheduled by pump count.  Plain C11, no platform
 * types beyond drakkhen/platform.h.
 */

#include "drakkhen/script_input.h"

#include <limits.h>
#include <string.h>

#define DK_SCRIPT_QUEUE_LEN 256
#define DK_SCRIPT_MAX_KEY 512

typedef struct {
    drak_event ev;
    int deliver_pump;
} dk_script_entry_t;

/* One scheduled joystick level, in scheduling order. */
typedef struct {
    int due_pump;
    bool present;
    drak_joystick_state_t joy;
} dk_script_joy_entry_t;

static dk_script_entry_t s_queue[DK_SCRIPT_QUEUE_LEN];
static int s_head = 0;
static int s_count = 0;
static int s_pump = 0;
static bool s_held[DK_SCRIPT_MAX_KEY];
static int s_held_count;
static bool s_joy_present;
static drak_joystick_state_t s_joy;
static dk_script_joy_entry_t s_joy_queue[DK_SCRIPT_QUEUE_LEN];
static int s_joy_count;

/* Apply every scheduled joystick level due at the current pump
 * count, in scheduling order (last due entry wins), keeping the
 * not-yet-due entries in their relative order.  Unlike the event
 * FIFO, a sooner-due entry is not blocked behind a later one
 * scheduled before it: levels are state, not a stream, so only
 * the due pump (then scheduling order) decides. */
static void apply_due_joystick(void)
{
    int i;
    int keep = 0;

    for (i = 0; i < s_joy_count; i++) {
        if (s_joy_queue[i].due_pump <= s_pump) {
            s_joy_present = s_joy_queue[i].present;
            s_joy = s_joy_queue[i].joy;
        } else {
            s_joy_queue[keep++] = s_joy_queue[i];
        }
    }
    s_joy_count = keep;
}

void drak_script_begin_pump(void)
{
    /* Saturate instead of overflowing after INT_MAX
     * pumps; due entries still apply below. */
    if (s_pump < INT_MAX)
        s_pump++;
    /* A level due at this pump is effective for the whole pump:
     * both the engine and creator pumps call this before they
     * poll the stick, so a scheduled release is seen by the
     * wait loop iteration that pumped it, not the next one. */
    apply_due_joystick();
}

int drak_script_pump_count(void)
{
    return s_pump;
}

bool drak_script_inject_delayed(const drak_event *ev, int pumps)
{
    dk_script_entry_t *slot;
    if (!ev || s_count >= DK_SCRIPT_QUEUE_LEN)
        return false;
    /* Mirror the joystick scheduler -- a delay that
     * would overflow the pump counter is refused, not UB. */
    if (pumps > 0 && pumps > INT_MAX - s_pump)
        return false;
    slot = &s_queue[(s_head + s_count) % DK_SCRIPT_QUEUE_LEN];
    slot->ev = *ev;
    slot->deliver_pump = s_pump + (pumps > 0 ? pumps : 0);
    s_count++;
    return true;
}

bool drak_script_inject(const drak_event *ev)
{
    return drak_script_inject_delayed(ev, 0);
}

bool drak_script_inject_key_tap(int key)
{
    drak_event ev;
    if (s_count > DK_SCRIPT_QUEUE_LEN - 2)
        return false;
    /* The release is due two pumps out; near pump-counter
     * saturation its injection would be refused after the
     * press was already queued, leaving an orphan press
     * behind a false return.  Refuse the tap whole. */
    if (s_pump > INT_MAX - 2)
        return false;
    memset(&ev, 0, sizeof(ev));
    ev.type = DRAK_EVENT_KEY_DOWN;
    ev.key = key;
    /* Delays 1/2, not 0/1: a tap queued between pumps with
     * delays 0/1 would have both events due by the next pump
     * (the pump counter increments first), so the press would
     * never be observed.  With 1/2 the press is delivered by
     * the next pump and the release by the one after, whether
     * the tap is queued between pumps or from inside a pump
     * (the headless auto-input). */
    if (!drak_script_inject_delayed(&ev, 1))
        return false;
    ev.type = DRAK_EVENT_KEY_UP;
    return drak_script_inject_delayed(&ev, 2);
}

void drak_script_set_key(int key, int down)
{
    /* Key 0 is DRAK_KEY_NONE, never a held key: the SDL2
     * drak_key_is_down reports it false, so the stub must too. */
    if (key > 0 && key < DK_SCRIPT_MAX_KEY &&
        s_held[key] != (down != 0)) {
        s_held[key] = down != 0;
        s_held_count += down ? 1 : -1;
    }
}

bool drak_script_key_is_down(int key)
{
    if (key <= 0 || key >= DK_SCRIPT_MAX_KEY)
        return false;
    return s_held[key];
}

bool drak_script_poll(drak_event *ev)
{
    dk_script_entry_t *head;
    if (!ev || s_count <= 0)
        return false;
    head = &s_queue[s_head];
    if (head->deliver_pump > s_pump)
        return false;
    *ev = head->ev;
    s_head = (s_head + 1) % DK_SCRIPT_QUEUE_LEN;
    s_count--;
    /* Keep the held-key set in step with the delivered events, so
     * a scripted KEY_DOWN holds the key until its KEY_UP. */
    if (ev->type == DRAK_EVENT_KEY_DOWN)
        drak_script_set_key(ev->key, 1);
    else if (ev->type == DRAK_EVENT_KEY_UP)
        drak_script_set_key(ev->key, 0);
    return true;
}

void drak_script_set_joystick(int present, int axis_x, int axis_y,
                              uint32_t buttons)
{
    s_joy_present = present != 0;
    s_joy.axis_x = axis_x;
    s_joy.axis_y = axis_y;
    s_joy.buttons = buttons;
}

bool drak_script_set_joystick_delayed(int pumps, int present,
                                      int axis_x, int axis_y,
                                      uint32_t buttons)
{
    dk_script_joy_entry_t *slot;

    if (s_joy_count >= DK_SCRIPT_QUEUE_LEN)
        return false;
    if (pumps > 0 && pumps > INT_MAX - s_pump)
        return false;
    slot = &s_joy_queue[s_joy_count++];
    slot->due_pump = s_pump + (pumps > 0 ? pumps : 0);
    slot->present = present != 0;
    slot->joy.axis_x = axis_x;
    slot->joy.axis_y = axis_y;
    slot->joy.buttons = buttons;
    return true;
}

bool drak_script_joystick_poll(drak_joystick_state_t *out)
{
    /* Entries due at the current count apply even between pumps
     * (a pumps<=0 schedule, or the engine's passive pump, which
     * refreshes level state without advancing the counter). */
    apply_due_joystick();
    if (!out || !s_joy_present)
        return false;
    *out = s_joy;
    return true;
}

bool drak_script_input_active(void)
{
    return s_count > 0 || s_held_count > 0 || s_joy_present ||
           s_joy_count > 0;
}

void drak_script_clear(void)
{
    s_head = 0;
    s_count = 0;
    s_pump = 0;
    memset(s_held, 0, sizeof(s_held));
    s_held_count = 0;
    s_joy_present = false;
    s_joy_count = 0;
    drak_platform_reset_mouse_buttons();
}
