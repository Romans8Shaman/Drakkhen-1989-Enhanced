/* creator_ui.c -- the creator's interactive screens (103c:0116 and
 * friends), flattened from the 16-bit original.
 *
 * Input model: the original read a keyboard ISR (DAT 1208 = last
 * scancode), a mouse driver and the game-port joystick (the
 * 132f segment, the engine's 2b27 input code shifted +0xC).
 * Pointer DAT 120E/1210, button word DAT 1212 as a LEVEL:
 * 1 = mouse-right / stick button 1 / W-position, Space or
 * Delete key, 2 = mouse-left / stick button 2 / Q-position or
 * Insert key, 3 = both (mouse table DS:1130, stick handler
 * 132f:02c2, ISR key table DS:11C1 --) -- every
 * consumer tests == 2 for confirm/click/drag and waits for
 * == 0 for release.  (correction:
 * the port previously degraded a left click 2 -> 1 after one
 * iteration; the original holds 2 while the button is down.)
 * Stick axes and the arrow keys set direction bits in DAT 120A
 * (1 up, 2 down, 4 left, 8 right; stick button 1 and the
 * W-position/Space/Insert keys also set 0x80 -- Delete and
 * Q-position do not; Home/PgUp/End/PgDn set the diagonal pairs
 * 5/9/6/10 --) and the timer handler 132f:0328 steps
 * the pointer from
 * them with acceleration, clamped to x 0..310, y 0..190.  The
 * stick is read only while a launcher calibration is stored
 * (DS:18A6 gate in 02c2/0223; calibration is shared with the
 * engine, session-only -- see platform.h).  Pointer stepping is
 * timer-driven, not loop-driven: the original
 * registered 02c2 as a timer callback (132f:0130 via
 * 144a:01e1) on the PIT programmed to divisor 0x1555
 * (DS:1A14; 144a:0023 writes ports 0x43/0x40), and the INT 8
 * handler 144a:0170 dispatched callbacks every 4th PIT tick
 * (countdown DS:1A1A, reload DS:1A16 = 3), so 0328 stepped at
 * 1193182 / (5461 * 4) = 54.623 Hz asynchronously -- during
 * every foreground loop, including the bare waits (message/
 * disk/drive/abort/release/name), and even uncalibrated (02c2
 * jumps to the step when the stick gate is off, so arrow keys
 * still move the pointer).  The pump below therefore refreshes
 * buttons/dir_bits and then applies the steps the timer owes
 * for the elapsed real time; while scripted input is active it
 * advances exactly one virtual tick per pump instead, keeping
 * headless schedules deterministic (one step per ui_tick, as
 * before, plus one per bare-wait pump).
 *
 * Keyboard: the original is an AZERTY game -- its scancode table
 * (DS:0x1062, embedded below) maps the Q-position key to 'A' and
 * so on.  The port maps each platform key to the scancode whose
 * AZERTY entry is the character the user typed, so a QWERTY
 * keyboard types what it says while the input path (scancode ->
 * AZERTY table -> char) stays the original's.  The ESC key is
 * scancode 0x01; the 0116 music toggle compares against the ASCII
 * constant 'C' (0x43) -- which is the F9 scancode, so in the
 * original the toggle is keyed to F9, not C.
 *
 * The 1898 buffer (a third 64KB buffer the original uses for the
 * message screens and the 034e rect copy) has no observable effect
 * in the port: every loop iteration starts by copying the
 * background onto the draw buffer, so the message screens just
 * draw on the draw buffer directly.
 */

#include "creator_state.h"

#include <string.h>

#include "creator_data.h"
#include "drakkhen/rng.h"
#include "drakkhen/script_input.h"

/* ---- the AZERTY scancode table (DS:0x1062, 128 bytes, verbatim
 * from the creator binary) ---- */
static const uint8_t dk_azerty[128] = {
    /* 0x00 */ 0x00, 0x01, '1', '2', '3', '4', '5', '6',
               '7', '8', '9', '0', 0x00, '-', 0x0e, 0x00,
    /* 0x10 */ 'A', 'Z', 'E', 'R', 'T', 'Y', 'U', 'I',
               'O', 'P', 0x00, 0x00, 0x1c, 0x00, 'Q', 'S',
    /* 0x20 */ 'D', 'F', 'G', 'H', 'J', 'K', 'L', 'M',
               0x00, 0x00, 0x00, 0x00, 'W', 'X', 'C', 'V',
    /* 0x30 */ 'B', 'N', 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
               0x00, ' ', 0x00, 0xf1, 0xf2, 0xf3, 0xf4, 0xf5,
    /* 0x40 */ 0xf6, 0xf7, 0xf8, 0xf9, 0xfa, 0x00, 0x00, 0x00,
               0x00, 0x00, '-', 0x00, 0x00, 0x00, 0x00, 0x00,
    /* 0x50 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
               0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    /* 0x60 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
               '7', '8', '9', '4', '5', '6', '1', '2',
    /* 0x70 */ '3', '0', '.', 0x1c, 0x00, 0x00, 0x00, 0x00,
               ' ', 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
};

/* Map a platform key to the original's Set-1 scancode.  Letters and
 * digits go through a reverse lookup on the AZERTY table, so the
 * typed character is what the table produces; specials map
 * directly.  Returns 0 for keys the creator never sees. */
static uint8_t key_to_scancode(int key)
{
    int i;

    switch (key) {
    case DRAK_KEY_ESCAPE:
        return 0x01;
    case DRAK_KEY_BACKSPACE:
        return 0x0E;
    case DRAK_KEY_RETURN:
        return 0x1C;
    case DRAK_KEY_SPACE:
        return 0x39;
    case DRAK_KEY_UP:
        return 0x48;
    case DRAK_KEY_DOWN:
        return 0x50;
    case DRAK_KEY_LEFT:
        return 0x4B;
    case DRAK_KEY_RIGHT:
        return 0x4D;
    /* Diagonal keys (key table DS:11C1): Home/PgUp/
     * End/PgDn are scancodes 0x47/0x49/0x4F/0x51 -- the same
     * Set-1 codes the numpad corner keys (7/9/1/3) produced in
     * the original, whose ISR could not tell them apart.  The
     * port's platform layer maps the physical numpad corners to
     * digit codes instead (for name entry), so only
     * the navigation cluster reaches these scancodes here; see
     * README.  Mapping them also gives last_scancode the
     * original value, so they dismiss any-key waits as Insert/
     * Delete do, without typing (AZERTY table entries are 0). */
    case DRAK_KEY_HOME:
        return 0x47;
    case DRAK_KEY_PAGEUP:
        return 0x49;
    case DRAK_KEY_END:
        return 0x4F;
    case DRAK_KEY_PAGEDOWN:
        return 0x51;
    case DRAK_KEY_INSERT:
        return 0x52;
    case DRAK_KEY_DELETE:
        return 0x53;
    case DRAK_KEY_F1:
        return 0x3B;
    case DRAK_KEY_F2:
        return 0x3C;
    case DRAK_KEY_F3:
        return 0x3D;
    case DRAK_KEY_F4:
        return 0x3E;
    case DRAK_KEY_F5:
        return 0x3F;
    case DRAK_KEY_F6:
        return 0x40;
    case DRAK_KEY_F7:
        return 0x41;
    case DRAK_KEY_F8:
        return 0x42;
    case DRAK_KEY_F9:
        return 0x43;
    case DRAK_KEY_F10:
        return 0x44;
    default:
        break;
    }
    /* Letters arrive lowercase from the platform; the table holds
     * capitals.  Digits and '-' map as themselves. */
    if (key >= 'a' && key <= 'z')
        key -= 'a' - 'A';
    if (key >= 0 && key < 128) {
        for (i = 1; i < 128; i++) {
            if (dk_azerty[i] == (uint8_t)key)
                return (uint8_t)i;
        }
    }
    return 0;
}

/* The edited record (st->edited clamped to the party). */
static dk_char_record_t *edited_record(dk_creator_state_t *st)
{
    int idx = st->edited;
    if (idx < 0)
        idx = 0;
    if (idx > DK_PARTY_SIZE - 1)
        idx = DK_PARTY_SIZE - 1;
    return &st->party[idx];
}

/* ---- input ---- */

/* Clamp the pointer to the original's range (132f:038a:
 * x 0..310, y 0..190 -- the cursor sprite's travel). */
static void clamp_pointer(dk_creator_state_t *st)
{
    if (st->ptr_x < 0)
        st->ptr_x = 0;
    if (st->ptr_x > 310)
        st->ptr_x = 310;
    if (st->ptr_y < 0)
        st->ptr_y = 0;
    if (st->ptr_y > 190)
        st->ptr_y = 190;
}

/* Pointer-step period, exact: PIT clock 1193182 Hz, divisor
 * 0x1555 = 5461 (DS:1A14), callbacks every 4th tick (reload
 * DS:1A16 = 3), so one step per 21844/1193182 s = 18.307 ms
 * (54.623 Hz).  The accumulator is scaled by the PIT clock:
 * elapsed_ms contributes elapsed_ms * 1193182 units and one
 * step costs 21844 * 1000 units, so the rate has no rounding
 * drift (54 steps in the first 1000 ms from a zero remainder,
 * 55 in the next, 109 in 2000 ms). */
#define DK_PTR_PIT_HZ 1193182u
#define DK_PTR_STEP_SCALED (21844u * 1000u)

static int creator_pointer_advance_scaled(dk_creator_state_t *st,
                                          uint64_t scaled)
{
    /* Fast-forward the owed steps in closed form
     * instead of stepping one by one: a huge elapsed time (a
     * multi-week suspend, a tick-counter wrap) owed hundreds
     * of millions of steps and hung the pump catching up.
     * Direction is fixed for the whole advance, acceleration
     * saturates at shift 2 after at most two raises, and the
     * pointer clamps monotonically, so the result -- position,
     * accel count/shift, remainder, step count -- is exactly
     * the per-step loop's. */
    static const int8_t dx_table[16] = {
        0, 0, 0, 0, -1, -1, -1, 0, 1, 1, 1, 0, 0, 0, 0, 0
    };
    static const int8_t dy_table[16] = {
        0, -1, 1, 0, 0, -1, 1, 0, 0, -1, 1, 0, 0, 0, 0, 0
    };
    uint64_t total = st->ptr_step_accum + scaled;
    uint64_t steps = total / DK_PTR_STEP_SCALED;
    uint64_t left = steps;
    uint64_t magnitude = 0;
    int dir;
    int64_t nx, ny;

    st->ptr_step_accum = total % DK_PTR_STEP_SCALED;
    if (steps == 0)
        return 0;
    dir = st->dir_bits & 0x0F;
    if (dir == 0) {
        st->ptr_accel_shift = 0;
        st->ptr_accel_count = 0;
    } else {
        /* Sanitise the accel state to its invariant
         * range (count 0..9, shift 0..2) before using it as a
         * shift amount. */
        if (st->ptr_accel_count < 0 || st->ptr_accel_count > 9)
            st->ptr_accel_count = 0;
        if (st->ptr_accel_shift < 0)
            st->ptr_accel_shift = 0;
        if (st->ptr_accel_shift > 2)
            st->ptr_accel_shift = 2;
        while (left > 0) {
            uint64_t to_raise;
            if (st->ptr_accel_shift >= 2) {
                magnitude += left * 4u;
                st->ptr_accel_count =
                    (int)((st->ptr_accel_count + left) % 10u);
                break;
            }
            to_raise = (uint64_t)(10 - st->ptr_accel_count);
            if (left < to_raise) {
                magnitude += left *
                             (uint64_t)(1 << st->ptr_accel_shift);
                st->ptr_accel_count += (int)left;
                left = 0;
            } else {
                /* Steps before the raise use the old
                 * shift; the raising step itself uses the new
                 * one (the 10th step is already doubled). */
                magnitude += (to_raise - 1) *
                                 (uint64_t)(1 << st->ptr_accel_shift) +
                             (uint64_t)(2 << st->ptr_accel_shift);
                left -= to_raise;
                st->ptr_accel_count = 0;
                st->ptr_accel_shift++;
            }
        }
    }
    nx = (int64_t)st->ptr_x + (int64_t)dx_table[dir] *
                                 (int64_t)magnitude;
    ny = (int64_t)st->ptr_y + (int64_t)dy_table[dir] *
                                 (int64_t)magnitude;
    st->ptr_x = nx < 0 ? 0 : nx > 310 ? 310 : (int)nx;
    st->ptr_y = ny < 0 ? 0 : ny > 190 ? 190 : (int)ny;
    return steps > 2147483647u ? 2147483647 : (int)steps;
}

int dk_creator_pointer_advance_ms(dk_creator_state_t *st,
                                  uint32_t elapsed_ms)
{
    return creator_pointer_advance_scaled(
        st, (uint64_t)elapsed_ms * DK_PTR_PIT_HZ);
}

/* Apply the pointer steps owed since the last pump.  Interactive
 * play uses real elapsed time, so the step rate is the
 * original's 54.623 Hz whatever the foreground loop rate is
 * (~70 Hz present-paced UI loops, spinning bare waits, long
 * loads -- a stall catches up in one pump, as the asynchronous
 * callback would have stepped through it).  While scripted
 * input is active (or in --script mode) each pump is exactly
 * one virtual timer tick and the real clock is not consulted,
 * so deterministic schedules counted in pumps are unchanged in
 * kind: ui_tick still steps once, and bare-wait pumps now step
 * once each, as the original's callback did there.  The clock
 * baseline is dropped across a scripted stretch so returning to
 * real input cannot burst. */
static void creator_pointer_timer_update(dk_creator_state_t *st)
{
    uint32_t now;

    if (st->scripted || drak_script_input_active()) {
        st->ptr_clock_valid = false;
        (void)creator_pointer_advance_scaled(st,
                                             DK_PTR_STEP_SCALED);
        return;
    }
    now = drak_ticks_ms();
    if (st->ptr_clock_valid)
        (void)dk_creator_pointer_advance_ms(st,
                                            now - st->ptr_clock_ms);
    st->ptr_clock_ms = now;
    st->ptr_clock_valid = true;
}

bool dk_creator_pump_input(dk_creator_state_t *st)
{
    drak_event ev;
    drak_joystick_calibration_t cal;
    drak_joystick_state_t joy;
    uint32_t joy_dir = 0;

    /* Advance the scripted-input pump counter, as the
     * engine's dk_input_pump does: without this, delayed synthetic
     * events could never become due in the creator, so its screens
     * could not be driven headless in sequence.  No effect on real
     * input (the scripted queue is empty then). */
    drak_script_begin_pump();

    while (drak_poll_event(&ev)) {
        switch (ev.type) {
        case DRAK_EVENT_QUIT:
            return false;
        case DRAK_EVENT_KEY_DOWN: {
            uint8_t sc = key_to_scancode(ev.key);
            if (sc != 0) {
                st->last_scancode = sc;
                if (st->key_queue_count <
                    (uint8_t)sizeof(st->key_queue)) {
                    st->key_queue[(st->key_queue_head +
                                   st->key_queue_count) %
                                  (uint8_t)sizeof(st->key_queue)] =
                        sc;
                    st->key_queue_count++;
                }
            }
            break;
        }
        case DRAK_EVENT_KEY_UP: {
            uint8_t sc = key_to_scancode(ev.key);
            if (sc != 0 && st->last_scancode == sc)
                st->last_scancode = 0;
            break;
        }
        case DRAK_EVENT_MOUSE_MOVE:
            st->ptr_x = ev.mouse_x;
            st->ptr_y = ev.mouse_y;
            clamp_pointer(st);
            break;
        case DRAK_EVENT_MOUSE_BUTTON:
            st->ptr_x = ev.mouse_x;
            st->ptr_y = ev.mouse_y;
            clamp_pointer(st);
            /* The button level itself is derived from the
             * platform mouse state after the drain below. */
            break;
        default:
            break;
        }
    }

    /* Mouse table DS:1130: left -> 2, right -> 1, held as a
     * level while the button is down.  Derived from the
     * platform mouse state each pump (as the keyboard bits
     * below are), not latched from button events: a release
     * the event stream never delivered (focus loss, a cleared
     * script) used to leave the bit set for the rest of the
     * session.  Scripted buttons update the same state. */
    {
        uint32_t mouse_mask = 0;
        drak_mouse_state(NULL, NULL, &mouse_mask);
        st->mouse_src = (uint8_t)(((mouse_mask & 1u) ? 2 : 0) |
                                  ((mouse_mask & 4u) ? 1 : 0));
    }

    /* Joystick (132f:02c2): read only while a calibration is
     * stored, as in the original (DS:18A6 gate; uncalibrated or
     * absent stick contributes neither axes nor buttons).
     * Button 1 -> button word 1 + dir_bits 0x80, button 2 ->
     * button word 2 (mouse-right / mouse-left equivalents). */
    st->joy_src = 0;
    if (drak_joystick_get_calibration(&cal) &&
        drak_joystick_poll(&joy)) {
        joy_dir = drak_joystick_dir_bits(&joy, &cal);
        if (joy.buttons & 1u)
            st->joy_src |= 1;
        if (joy.buttons & 2u)
            st->joy_src |= 2;
    }
    /* Keyboard button keys (ISR key table DS:11C1, first match
     * wins; the handler at 132f:009f ORs flags>>4 & 3 into
     * DS:1212 on make and ANDs it out on break -- a LEVEL):
     * scancode 0x1E (flags 0x20) and Insert 0x52 (0xA0) -> 2,
     * the mouse-left value; 0x2C (0x90), Space 0x39 (0x90) and
     * Delete 0x53 (0x10) -> 1, the mouse-right value.  In the
     * port's scancode space (key_to_scancode's reverse AZERTY
     * lookup, as in the engine pump) 0x1E/0x2C are the platform
     * 'q'/'w' keys -- the Q/W physical positions on QWERTY, the
     * A/Z positions on AZERTY (see README AZERTY note).  The
     * 0x55/0x77/0x7D/0x7E table entries are synthetic codes no
     * platform key produces.  Derived from held state each pump
     * (like the arrows below and the engine's shared-bit
     * re-derivation), so releasing one of two keys that share a
     * bit keeps the bit while the other is held -- the original
     * ISR cleared it on either break -- and a focus-loss release
     * cannot latch.  The keypress is NOT consumed: last_scancode
     * still carries it, so Q/W/Space still type in name entry
     * while acting as buttons, exactly as in the original. */
    st->kb_src = 0;
    if (drak_key_is_down('q') || drak_key_is_down(DRAK_KEY_INSERT))
        st->kb_src |= 2;
    if (drak_key_is_down('w') || drak_key_is_down(DRAK_KEY_SPACE) ||
        drak_key_is_down(DRAK_KEY_DELETE))
        st->kb_src |= 1;
    st->mouse_buttons =
        (uint8_t)(st->mouse_src | st->joy_src | st->kb_src);

    /* Direction bits (DS:120A): stick axes merged with the arrow
     * keys (ISR key table DS:11C1: 48/50/4B/4D -> 1/2/4/8), the
     * diagonal keys (47/49/4F/51 -> 5/9/6/10, i.e. up+left,
     * up+right, down+left, down+right -- the 0328 dx/dy tables
     * already carry those entries) and the button
     * keys' 0x80 flag bit (W-position/Space/Insert set it;
     * Q-position and Delete do not), derived from held state
     * each pump so a release cannot latch.  As with the arrows,
     * releasing one of two keys sharing a bit keeps the bit
     * while the other is held; the original ISR cleared it on
     * either break. */
    st->dir_bits = (uint8_t)joy_dir;
    if (drak_key_is_down(DRAK_KEY_UP))
        st->dir_bits |= 1;
    if (drak_key_is_down(DRAK_KEY_DOWN))
        st->dir_bits |= 2;
    if (drak_key_is_down(DRAK_KEY_LEFT))
        st->dir_bits |= 4;
    if (drak_key_is_down(DRAK_KEY_RIGHT))
        st->dir_bits |= 8;
    if (drak_key_is_down(DRAK_KEY_HOME))
        st->dir_bits |= 5;
    if (drak_key_is_down(DRAK_KEY_PAGEUP))
        st->dir_bits |= 9;
    if (drak_key_is_down(DRAK_KEY_END))
        st->dir_bits |= 6;
    if (drak_key_is_down(DRAK_KEY_PAGEDOWN))
        st->dir_bits |= 10;
    if (drak_key_is_down('w') || drak_key_is_down(DRAK_KEY_SPACE) ||
        drak_key_is_down(DRAK_KEY_INSERT))
        st->dir_bits |= 0x80;

    /* Second key-state byte (DS:120C): the key table's 0x40-flag
     * entries OR their direction bits (flags & 0x8F) here
     * instead of DS:120A and set no button bits (handler
     * 132f:009f).  Reachable entries are scancode 0x11 flags
     * 0x41 -> 1, 0x2D flags 0x42 -> 2 and 0x20 flags 0x48 -> 8;
     * in the port's scancode space (key_to_scancode's reverse
     * AZERTY lookup) those are the platform 'z'/'x'/'d' keys.
     * The fourth entry, 0x1E flags 0x44 -> 4, is unreachable:
     * the earlier 0x1E flags 0x20 button entry matches first,
     * so the Q-position key never sets bit 4 here.  Nothing in
     * the creator reads DS:120C (it is the buttons_a low byte
     * of the shared input layout, dead in both programs), so
     * this is faithful dead state, maintained so the table's
     * semantics are complete and testable.  The keys are not
     * consumed: they still type in name entry via last_scancode,
     * as in the original. */
    st->key_state_120c = 0;
    if (drak_key_is_down('z'))
        st->key_state_120c |= 1;
    if (drak_key_is_down('x'))
        st->key_state_120c |= 2;
    if (drak_key_is_down('d'))
        st->key_state_120c |= 8;

    /* Timer callback (132f:02c2 -> 0328), flattened into the
     * pump: apply the pointer steps owed at 54.623 Hz.  This
     * runs in every pump -- UI loops and bare waits alike -- as
     * the asynchronous callback did, and after the mouse/stick
     * refresh, matching the original's callback order (mouse
     * 03c5 registered before stick 02c2). */
    creator_pointer_timer_update(st);
    return true;
}

void dk_creator_input_wait_sleep(dk_creator_state_t *st)
{
    /* Bare-wait pacing: the original busy-polled ISR
     * state; the port's pump-only waits spun a whole core.  One
     * 1 ms sleep per wait iteration (the engine's 
     * pattern) costs at most 1 ms of exit latency and changes
     * no game state: pointer steps owed for the slept time are
     * applied by the next pump's 54.623 Hz accumulator, so the
     * step rate and phase accounting are unchanged.  Never
     * sleeps a deterministic run: drak_input_wait_sleep_ms
     * no-ops while scripted input is active or headless, and
     * --script mode (st->scripted) is excluded here, so scripted
     * schedules counted in pumps are byte-identical. */
    if (!st->scripted)
        drak_input_wait_sleep_ms(1);
}

void dk_creator_wait_release(dk_creator_state_t *st)
{
    /* The original's `do {} while (DAT_16b8_1212 != 0)` loops wait
     * for the whole button word: a held mouse/stick button or
     * button key (Q/W/Space/Insert/Delete) blocks them, which is
     * what makes Q-key pick/drag work (pickup on == 2, drop when
     * the word returns to 0).  Other held keys do not block. */
    while (!st->quit && st->mouse_buttons != 0) {
        if (!dk_creator_pump_input(st))
            st->quit = true;
        dk_creator_input_wait_sleep(st);
    }
}

/* 103c:0116 -- the per-iteration tick: draw the party portraits,
 * run the view-char check, present, handle the music toggle.
 * The pump applies the pointer steps the 54.623 Hz timer owes
 * (the original's callback did so asynchronously);
 * the port also ticks the sound sequencer here. */
void dk_creator_ui_tick(dk_creator_state_t *st)
{
    if (st->scripted)
        return;
    if (!dk_creator_pump_input(st)) {
        st->quit = true;
        return;
    }
    if (st->music_started)
        drak_sound_tick();
    dk_creator_draw_party(st);
    dk_creator_view_char(st);
    dk_creator_present(st);
    /* The original compares the scancode against the ASCII constant
     * 'C' (0x43) -- the F9 scancode.  It toggles the mute flag
     * DS:030E: muted stops the music (cmd 0x40), unmuted restarts
     * it (cmd 0xA0 AdLib / 0xA1 speaker), then waits for release. */
    if (st->last_scancode == 'C') {
        st->music_muted ^= 1;
        if (st->music_started) {
            if (st->music_muted)
                (void)drak_sound_music_cmd(0, 0, 0x40);
            else
                (void)drak_sound_music_cmd(
                    0, 0,
                    st->sound_mode == DRAK_SOUND_ADLIB ? 0xA0
                                                       : 0xA1);
        }
        while (!st->quit && st->last_scancode == 'C') {
            if (!dk_creator_pump_input(st))
                st->quit = true;
            dk_creator_input_wait_sleep(st);
        }
    }
}

/* ---- small drawing helpers ---- */

/* 103c:0219 -- clear the message area. */
void dk_creator_clear_message_area(dk_creator_state_t *st)
{
    dk_creator_fill_rect(st, 0x57, 0x8F, 0xE8, 0xBC, 0xD1);
    dk_creator_text_color(st, 3);
}

/* 103c:0b23 -- draw the created characters' portraits. */
void dk_creator_draw_party(dk_creator_state_t *st)
{
    int i;
    for (i = 0; i < st->chars_created; i++) {
        int mark = dk_creator_portrait_marks[i];
        dk_creator_draw_sprite(st, (int)st->portraits[i] + 0xB,
                               dk_creator_char_pos[i][0],
                               dk_creator_char_pos[i][1]);
        dk_creator_fill_rect(st, mark + 2, 0x41, mark + 8, 0x43, 9);
    }
}

/* 103c:0997 -- draw the five rolled values (as digit sprites) at
 * the dice panel origin (x, y).  Values <= 4 are already assigned
 * (their slot holds the target stat index) and are not drawn. */
void dk_creator_draw_rolled(dk_creator_state_t *st, int x, int y)
{
    int i;
    for (i = 0; i < 5; i++) {
        uint8_t v = st->rolled[i];
        int dx, dy;
        if (i == st->selected_value) {
            dx = st->ptr_x - 8;
            dy = st->ptr_y + 4;
        } else {
            dx = (int)dk_creator_dice_pos[i][0] + x;
            dy = y - (int)dk_creator_dice_pos[i][1];
        }
        if (v > 4) {
            dk_creator_draw_sprite(st, v / 10, dx, dy);
            dk_creator_draw_sprite(st, v % 10, dx + 10, dy);
        }
    }
}

/* 103c:03c1 -- the list picker: draw the class/sex/stat list, return
 * the hovered index, or -1 if the hovered row is disabled (taken
 * class, or a stat slot already filled) or nothing is hovered. */
int dk_creator_pick_list(dk_creator_state_t *st, int count)
{
    int hovered =
        dk_creator_rect_search(st->ptr_x, st->ptr_y,
                               dk_creator_rects_list, count) - 1;
    int result = hovered;
    int i;

    for (i = 0; i < count; i++) {
        if (i == hovered)
            dk_creator_text_color(st, 0xF);
        else
            dk_creator_text_color(st, 10);
        if (st->phase_stats) {
            /* Class list: disabled if this sex already took it. */
            uint16_t taken =
                st->sex_offset != 0 ? st->taken_female[i]
                                    : st->taken_male[i];
            if (taken != 0 && i == hovered) {
                dk_creator_text_color(st, 4);
                result = -1;
            }
            dk_creator_draw_text_at(
                st, 0x0E, i * 0x0B + 0x8C,
                dk_creator_class_names[i + st->sex_offset]);
        }
        if (st->phase_sex) {
            dk_creator_draw_text_at(st, 0x0E, i * 0x0B + 0x8C,
                                    dk_creator_sex_names[i]);
        }
        if (st->stat_list) {
            /* Stat list: disabled if the slot is already filled. */
            dk_char_record_t *rec = edited_record(st);
            if (rec->stats[i] != 0 && i == hovered) {
                dk_creator_text_color(st, 4);
                result = -1;
            }
            dk_creator_draw_text_at(st, 0x0E, i * 0x0B + 0x8C,
                                    dk_creator_stat_names[i]);
        }
    }
    return result;
}

/* 103c:0195 -- the YES/NO dialog.  Draws the boxes and "YES NO";
 * on a click returns 1 (YES) or 2 (NO), 0 if the click missed
 * both boxes, -1 if there was no click.  Does NOT loop -- the
 * caller loops. */
int dk_creator_yes_no(dk_creator_state_t *st)
{
    dk_creator_draw_box(st, 0x101, 0xA8, 0x117, 0xB1);
    dk_creator_draw_box(st, 0x11D, 0xA8, 0x133, 0xB1);
    dk_creator_text_color(st, 4);
    dk_creator_draw_text_at(st, 0x106, 0xA9,
                            dk_creator_messages[DK_CREATOR_MSG_YES_NO]);
    if (st->mouse_buttons == 2) {
        return dk_creator_rect_search(st->ptr_x, st->ptr_y,
                                      dk_creator_rects_yesno, 2);
    }
    return -1;
}

/* 103c:1140 -- redraw the creation screen.  Draws onto the
 * background buffer unless viewing another character (2176), in
 * which case it draws on the draw buffer directly. */
void dk_creator_redraw(dk_creator_state_t *st)
{
    dk_char_record_t *rec = edited_record(st);
    int i;

    st->draw_on_bg = (st->viewing_other == 0);
    dk_creator_fill_rect(st, 0x20, 3, 0x11F, 0x4D, 0xF);
    dk_creator_fill_rect(st, 0x30, 0xF, 0x10F, 0x7A, 0x67);
    dk_creator_draw_sprite(st, 0x13, 0x20, 0x82);
    dk_creator_draw_sprite(st, 0x8013, 0x10F, 0x82);
    dk_creator_draw_sprite(st, 0x14, 0x30, 0x0E);
    dk_creator_draw_sprite(st, 0x15, 0x30, 0x81);
    dk_creator_text_color(st, 10);
    if (st->name_done == 0 && st->viewing_other == 0) {
        dk_creator_draw_text_at(
            st, 0x4A, 0x19,
            dk_creator_messages[DK_CREATOR_MSG_CLASS]);
        dk_creator_draw_text_at(
            st, 0xB4, 0x19,
            dk_creator_messages[DK_CREATOR_MSG_NAME]);
    } else {
        int cls = dk_creator_mask_to_class[rec->class_mask & 0xF];
        if ((rec->effect_flags & 4) != 0)
            cls += 4;
        dk_creator_draw_text_at(st, 0x4A, 0x19,
                                dk_creator_class_names[cls]);
        dk_creator_draw_text_at(st, 0xB4, 0x19, rec->name);
    }
    dk_creator_draw_line(st, 0x36, 0x23, 0x109, 0x23, 0xC);
    dk_creator_draw_line(st, 0x36, 0x24, 0x109, 0x24, 0xC);
    dk_creator_draw_line(st, 0x36, 0x6C, 0x109, 0x6C, 0xC);
    dk_creator_draw_line(st, 0x36, 0x6D, 0x109, 0x6D, 0xC);
    dk_creator_draw_text_at(
        st, 0xB4, 0x3D, dk_creator_messages[DK_CREATOR_MSG_LIFE]);
    dk_creator_draw_text_at(
        st, 0xB4, 0x4D, dk_creator_messages[DK_CREATOR_MSG_GOLD]);
    for (i = 0; i < 6; i++) {
        int y = i * 10 + 0x2B;
        int name_x = (st->lang == 1) ? 0x46 : 0x4A;
        dk_creator_text_color(st, 10);
        dk_creator_draw_text_at(st, name_x, y,
                                dk_creator_stat_names[i]);
        dk_creator_text_color(st, 4);
        if (rec->stats[i] == 0) {
            dk_creator_draw_text_at(
                st, 0x7D, y,
                dk_creator_messages[DK_CREATOR_MSG_DOTS2]);
        } else {
            dk_creator_draw_number_at(st, 0x7D, y, rec->stats[i]);
        }
    }
    if (st->hp_rolled == 0 && st->viewing_other == 0) {
        int hp_x = (st->lang == 3) ? 0xF8 : 0xEC;
        int gold_x = (st->lang == 3) ? 0xF2 : 0xE6;
        dk_creator_draw_text_at(
            st, hp_x, 0x3D,
            dk_creator_messages[DK_CREATOR_MSG_DOTS2]);
        dk_creator_draw_text_at(
            st, gold_x, 0x4D,
            dk_creator_messages[DK_CREATOR_MSG_DOTS4]);
    } else {
        int hp_x = (st->lang == 3) ? 0xFA : 0xEE;
        int gold_x = (st->lang == 3) ? 0xF2 : 0xE6;
        dk_creator_draw_number_at(st, hp_x, 0x3D, rec->hp_cur);
        dk_creator_draw_number_at(st, gold_x, 0x4D,
                                  (int)(rec->jades & 0xFFFF));
    }
    st->draw_on_bg = false;
}

/* 103c:15aa -- while a finished character's portrait is clicked,
 * show that character's sheet.  Preserved original quirk: the
 * test is b < chars_created (1-based), so the most recently
 * finished character cannot be viewed during the class/sex/name
 * phase (before its first roll increments chars_created). */
void dk_creator_view_char(dk_creator_state_t *st)
{
    if (st->mouse_buttons == 2) {
        int b = dk_creator_rect_search(st->ptr_x, st->ptr_y,
                                       dk_creator_rects_chars, 4);
        if (b > 0 && b < st->chars_created) {
            int saved = st->edited;
            st->edited = b - 1;
            st->viewing_other = 1;
            dk_creator_redraw(st);
            st->viewing_other = 0;
            dk_creator_draw_party(st);
            dk_creator_present(st);
            while (!st->quit && st->mouse_buttons != 0) {
                if (!dk_creator_pump_input(st))
                    st->quit = true;
                dk_creator_input_wait_sleep(st);
            }
            st->edited = saved;
            dk_creator_redraw(st);
        }
    }
}

/* 103c:163c -- clear the edited character's stats before a roll. */
void dk_creator_clear_stats(dk_creator_state_t *st)
{
    dk_char_record_t *rec = edited_record(st);
    int i;

    st->selected_value = 9;
    st->name_done = 0;
    st->hp_rolled = 0;
    st->roll_state = 0;
    for (i = 0; i < 6; i++) {
        rec->stats[i] = 0;
        ((uint8_t *)&rec->unk_48)[i] = 0;
    }
    dk_creator_redraw(st);
}

/* 103c:034e -- the text-box redraw callback.  Draws the box and the
 * text, spins rand() once (the name-input spin -- part of the
 * verification RNG sequence), and runs the UI tick.  The original
 * also copies the box rect from the 1898 buffer; the port's
 * buffers are already in sync, so that copy is a no-op. */
void dk_creator_text_box(dk_creator_state_t *st, int x, int y,
                         const char *text)
{
    dk_creator_fill_rect(st, x, y, x + 0x46, y + 10, 0xD1);
    dk_creator_draw_text_at(st, x, y, text);
    /* Visible cursor: the display string ends in a space, which
     * alone left name entry looking blank/stuck.  Draw a small
     * block at the insertion point (text width includes the
     * trailing space's advance). */
    {
        int cx = x + dk_creator_text_width(st, text) - 3;
        if (cx < x)
            cx = x;
        dk_creator_fill_rect(st, cx, y + 7, cx + 4, y + 8,
                             st->text_color);
    }
    (void)dk_lcg_rand();
    dk_creator_ui_tick(st);
}

/* 12f7:0004 -- text/name input.  Reads keys through the AZERTY
 * table, appends A-Z/0-9/'-'./space, backspace, Enter to finish,
 * ESC to clear and finish.  The buffer holds max_len+1 bytes: an
 * 11th character overwrites the NUL (the original's boundary
 * behavior -- the 055d buffer has room, and the record copy of 11
 * chars + NUL fits name[7]+unk_07[5] exactly).  Returns the
 * entered length (10 at most, even with 11 chars in the buffer).
 * The accented-character branch (F1-F10 keys) is dead: the
 * creator passes accented = 0, and the 0xEBE strings are empty. */
int dk_creator_input_text(dk_creator_state_t *st, int x, int y,
                          char *buf, int max_len, bool accented)
{
    int len = 0;
    bool done = false;
    char display[48];

    (void)accented; /* the creator always passes false */
    buf[0] = '\0';
    /* Discard presses from earlier screens; from here on the
     * queue preserves fast taps whose key-up arrives in the
     * same pump drain as the key-down. */
    st->key_queue_head = 0;
    st->key_queue_count = 0;
    st->input_esc = false;
    while (!done && !st->quit) {
        uint8_t ch;
        if (st->key_queue_count != 0) {
            uint8_t sc = st->key_queue[st->key_queue_head];
            st->key_queue_head =
                (uint8_t)((st->key_queue_head + 1) %
                          (uint8_t)sizeof(st->key_queue));
            st->key_queue_count--;
            ch = dk_azerty[sc & 0x7F];
        } else {
            ch = dk_azerty[st->last_scancode & 0x7F];
        }
        bool is_alnum =
            (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') ||
            ch == '-' || ch == '.';
        if (is_alnum) {
            int new_len = len + 1;
            buf[len] = (char)ch;
            buf[new_len] = '\0';
            if (new_len == max_len)
                new_len = len;
            /* Wait for release (the translated char changes). */
            while (!st->quit &&
                   dk_azerty[st->last_scancode & 0x7F] == ch) {
                if (!dk_creator_pump_input(st))
                    st->quit = true;
                dk_creator_input_wait_sleep(st);
            }
            len = new_len;
        } else if (ch == ' ') {
            /* Space: the original detects it through the 132f:01fb
             * state byte (bit 0x80); the observable behavior is
             * "space appends a space", implemented here directly. */
            int new_len = len + 1;
            buf[len] = ' ';
            buf[new_len] = '\0';
            if (new_len == max_len)
                new_len = len;
            while (!st->quit &&
                   drak_key_is_down(DRAK_KEY_SPACE)) {
                if (!dk_creator_pump_input(st))
                    st->quit = true;
                dk_creator_input_wait_sleep(st);
            }
            len = new_len;
        } else if (ch == 0x0E) {
            /* Backspace. */
            if (len == max_len - 1 && buf[len] != '\0') {
                buf[len] = '\0';
            } else if (len != 0) {
                len--;
                buf[len] = '\0';
            }
            while (!st->quit &&
                   dk_azerty[st->last_scancode & 0x7F] == 0x0E) {
                if (!dk_creator_pump_input(st))
                    st->quit = true;
                dk_creator_input_wait_sleep(st);
            }
        } else if (ch == 0x01) {
            /* ESC: clear the buffer, done.  Remember an ESC
             * on an already-empty name: the caller asks to
             * quit then, instead of retrying forever. */
            if (len == 0)
                st->input_esc = true;
            buf[0] = '\0';
            done = true;
        } else if (ch == 0x1C) {
            /* Enter: terminate, done. */
            if (len + 1 == max_len)
                buf[len + 1] = '\0';
            else
                buf[len] = '\0';
            done = true;
        }
        /* Display text = buffer + a trailing space (the cursor). */
        {
            size_t n = strlen(buf);
            if (n > sizeof(display) - 2)
                n = sizeof(display) - 2;
            memcpy(display, buf, n);
            display[n] = ' ';
            display[n + 1] = '\0';
        }
        dk_creator_text_box(st, x, y, display);
        if (done)
            return len;
    }
    return len;
}

/* 103c:0ba4 -- roll the stats with the dice/portrait animation. */
void dk_creator_roll_with_animation(dk_creator_state_t *st)
{
    int cx = dk_creator_char_pos[st->chars_created][0];
    int cy = dk_creator_char_pos[st->chars_created][1];
    int k;

    dk_creator_roll_stats(edited_record(st), st->rolled);
    dk_creator_clip_y(0, 0xBE);
    for (k = 0; k < 16 && !st->quit; k++) {
        dk_creator_bg_to_draw(st);
        if (st->roll_state == 0) {
            dk_creator_clip_x((cx + 0x10) - k, 0x13F);
            if (k < 15) {
                (void)dk_creator_scene_decode(
                    (int)st->portrait + 0xB, k, st->sprites,
                    (size_t)(st->scene - st->sprites), st->scene_buf,
                    4000);
                dk_creator_draw_sprite_blob(
                    st, st->scene_buf, 4000, 0, (15 - k) + cx,
                    cy - (15 - k));
            } else {
                dk_creator_draw_sprite(st, (int)st->portrait + 0xB,
                                       (15 - k) + cx, cy - (15 - k));
            }
        }
        dk_creator_clip_x(0, 0x13F);
        dk_creator_draw_sprite(st, 10, 0x55, k * -4 + 0xF9);
        dk_creator_draw_rolled(st, 0x55, k * -4 + 0xF9);
        dk_creator_ui_tick(st);
    }
    dk_creator_clip_y(0, 199);
}

/* 103c:0a89 -- the dice slide-out animation. */
void dk_creator_dice_out(dk_creator_state_t *st)
{
    int k;

    dk_creator_clip_y(0, 0xBE);
    for (k = 15; k >= 0 && !st->quit; k--) {
        dk_creator_bg_to_draw(st);
        dk_creator_draw_sprite(st, 10, 0x55, k * -4 + 0xF9);
        dk_creator_draw_rolled(st, 0x55, k * -4 + 0xF9);
        dk_creator_ui_tick(st);
    }
    dk_creator_clip_y(0, 199);
}

/* Plain on-screen hint line in the free strip at the bottom of
 * the central panel (y 178, below the 155/165 prompt lines; the
 * panel interior ends at y 188).  The original screens gave no
 * instructions at all: nothing said to click, that Enter finishes
 * a name, or what ESC does on each screen (it differs), so a
 * first-time player could sit on a screen that looked stuck.
 * Colour 1 matches the prompt lines. */
static void dk_creator_hint(dk_creator_state_t *st, const char *text)
{
    dk_creator_text_color(st, 1);
    dk_creator_draw_text_centered(st, 178, text);
}

/* 103c:055d -- the main creation screen: sex, then class, then
 * name.  Reconstructed from the disassembly (the decompile is
 * garbled by control-flow recovery failures). */
void dk_creator_screen_create(dk_creator_state_t *st)
{
    dk_char_record_t *rec = edited_record(st);
    char name_buf[12];

    /* 055d's init: 2182=0 (class list hidden), 2168=1 (sex list
     * shown), 216A=0, 1AEE=0, 2174=0. */
    st->phase_sex = 1;
    st->phase_name = 0;
    st->phase_stats = 0;
    st->name_done = 0;
    st->blink = 0;
    while (st->name_done == 0 && st->abort == 0 && !st->quit) {
        dk_creator_bg_to_draw(st);
        /* The spin: one rand() per iteration. */
        (void)dk_lcg_rand();
        dk_creator_text_color(st, 1);
        if (st->phase_sex || st->phase_stats) {
            int num_x = (st->lang == 2) ? 164
                                        : (st->lang == 1) ? 194 : 184;
            dk_creator_draw_text_at(
                st, 120, 165,
                dk_creator_messages[DK_CREATOR_MSG_OF_CHAR]);
            dk_creator_draw_number_at(st, num_x, 165,
                                      st->chars_created + 1);
        }
        if (st->phase_name) {
            /* Name entry: show the class name, then read the
             * name (retry while empty or a duplicate). */
            int cls = dk_creator_mask_to_class[rec->class_mask & 0xF];
            if ((rec->effect_flags & 4) != 0)
                cls += 4;
            dk_creator_draw_text_at(st, 120, 155,
                                    dk_creator_class_names[cls]);
            dk_creator_draw_text_at(
                st, 120, 165,
                dk_creator_messages[DK_CREATOR_MSG_NAME_COLON]);
            dk_creator_hint(st, "Enter: done. ESC: clear name");
            dk_creator_ui_tick(st);
            /* The original copies 1894->1898 here (saving the
             * screen under the text box); the port's text box
             * fills its own rect each iteration at x=144, right
             * of the "Name:" prompt at x=120, so the class name
             * and prompt persist on the draw buffer because the
             * input loop never copies bg->draw. */
            for (;;) {
                int i, dup = 0;
                (void)dk_creator_input_text(st, 144, 165, name_buf,
                                            11, false);
                if (st->quit)
                    return;
                if (name_buf[0] == '\0') {
                    /* ESC with an empty name asks to quit the
                     * creator, like ESC on the other screens.
                     * Before this, ESC in name entry only cleared
                     * and retried forever, so there was no way
                     * out of this screen except typing a name.
                     * ESC with text typed still just clears it
                     * (the input routine returns empty either way,
                     * so the first ESC clears and a second ESC,
                     * on the now-empty name, asks).  Enter on an
                     * empty name still just retries. */
                    if (st->input_esc) {
                        st->input_esc = false;
                        st->last_scancode = 0;
                        dk_creator_exit(st, 1);
                        if (st->quit)
                            return;
                        /* Staying: redraw the prompt lines the
                         * confirm box covered. */
                        dk_creator_bg_to_draw(st);
                        dk_creator_text_color(st, 1);
                        dk_creator_draw_text_at(
                            st, 120, 155,
                            dk_creator_class_names[cls]);
                        dk_creator_draw_text_at(
                            st, 120, 165,
                            dk_creator_messages[
                                DK_CREATOR_MSG_NAME_COLON]);
                        dk_creator_hint(
                            st, "Enter: done. ESC: clear name");
                        dk_creator_ui_tick(st);
                    }
                    continue;
                }
                for (i = 0; i < st->chars_created; i++) {
                    if (strcmp(st->party[i].name, name_buf) == 0)
                        dup = 1;
                }
                if (!dup)
                    break;
            }
            /* Copy into the record: up to 11 chars + NUL fills
             * name[7] + unk_07[5] exactly.  memcpy through the
             * record base, not strcpy(rec->name,...): the spill
             * past name[7] is intended, and _FORTIFY_SOURCE
             * aborts a strcpy whose destination object is the
             * 7-byte field for any name of 7+ characters
             * (full-flow test). */
            memcpy((char *)rec, name_buf, strlen(name_buf) + 1);
            st->phase_name = 0;
            st->name_done = 1;
        }
        if (st->phase_stats) {
            int pick;
            dk_creator_draw_text_at(
                st, 120, 155,
                dk_creator_messages[DK_CREATOR_MSG_CHOOSE_CLASS]);
            dk_creator_hint(st, "Click a class. ESC: quit");
            pick = dk_creator_pick_list(st, 4);
            if (pick >= 0 && st->mouse_buttons == 2) {
                static const uint8_t masks[4] = { 1, 2, 4, 8 };
                rec->class_mask = masks[pick];
                st->portrait = (uint8_t)pick;
                st->portraits[st->chars_created] = (uint16_t)pick;
                st->phase_stats = 0;
                st->phase_name = 1;
                if ((rec->effect_flags & 4) != 0) {
                    st->taken_female[pick] = 1;
                    st->portrait = (uint8_t)(pick + 4);
                    st->portraits[st->chars_created] =
                        (uint16_t)(pick + 4);
                } else {
                    st->taken_male[pick] = 1;
                }
                dk_creator_wait_release(st);
            }
        }
        if (st->phase_sex) {
            int pick;
            dk_creator_draw_text_at(
                st, 120, 155,
                dk_creator_messages[DK_CREATOR_MSG_CHOOSE_SEX]);
            dk_creator_hint(st, "Click a choice. ESC: quit");
            pick = dk_creator_pick_list(st, 2);
            if (pick >= 0 && st->mouse_buttons == 2) {
                if (pick == 0) {
                    rec->effect_flags |= 4;
                    st->sex_offset = 4;
                } else {
                    rec->effect_flags &= ~4u;
                    st->sex_offset = 0;
                }
                st->phase_sex = 0;
                st->phase_stats = 1;
                dk_creator_wait_release(st);
            }
        }
        /* Blink the current character's portrait underline. */
        if (st->blink >= 10 && st->blink <= 20) {
            int mark = dk_creator_portrait_marks[st->chars_created];
            dk_creator_fill_rect(st, mark + 2, 65, mark + 8, 67, 9);
        }
        if (st->blink == 20)
            st->blink = 0;
        st->blink++;
        dk_creator_ui_tick(st);
        if (st->last_scancode == 0x01) {
            st->last_scancode = 0;
            dk_creator_exit(st, 1);
        }
    }
    /* 1140 draws the finished screen onto the background buffer
     * (the original swaps 1894<->216C around the call; 1140's own
     * buffer selection does the same thing here). */
    dk_creator_redraw(st);
}

/* 103c:0dd7 -- the stat-assignment screen: drag the five rolled
 * values onto the stat slots (the sixth, Luck, is already in the
 * record).  The "Satisfied?" prompt offers a re-roll; answering
 * NO bumps the roll state and exits so the driver re-rolls. */
void dk_creator_screen_assign(dk_creator_state_t *st)
{
    dk_char_record_t *rec = edited_record(st);
    int counter = 6;

    st->assigning = 0;
    st->stat_list = 1;
    if (st->roll_state == 2) {
        st->satisfied = 0;
        st->roll_state = 3;
    } else {
        st->satisfied = 1;
    }
    do {
        dk_creator_bg_to_draw(st);
        if (st->assigning == 0) {
            (void)dk_creator_pick_list(st, 5);
            st->cursor_flag = 0;
        }
        dk_creator_draw_sprite(st, 10, 0x55, 0xBD);
        /* Right-panel hints: what NO means while the prompt is
         * up, then how assignment works once it is dismissed
         * (the screen otherwise shows bare numbers and stat
         * names with no instruction).  Lines sit between
         * "Satisfied?" (y 143) and the YES/NO boxes (y 168)
         * and below the boxes (y 182), inside the right panel. */
        dk_creator_text_color(st, 1);
        if (st->satisfied != 0) {
            dk_creator_draw_text_at(st, 250, 154, "NO: re-roll");
        } else {
            dk_creator_draw_text_at(st, 250, 150, "Drag a number");
            dk_creator_draw_text_at(st, 250, 160, "onto a stat");
        }
        dk_creator_draw_text_at(st, 250, 182, "ESC: quit");
        if (st->satisfied != 0) {
            int answer;
            dk_creator_text_color(st, 0xF);
            dk_creator_draw_text_at(
                st, 0x104, 0x8F,
                dk_creator_messages[DK_CREATOR_MSG_SATISFIED]);
            answer = dk_creator_yes_no(st);
            if (answer > 0) {
                if (answer == 1) {
                    st->satisfied = 0;
                } else {
                    st->hp_rolled = 0;
                    st->roll_state = (uint8_t)(st->roll_state + 1);
                    counter = 0;
                }
                dk_creator_wait_release(st);
            }
            dk_creator_text_color(st, 10);
        }
        if (st->mouse_buttons == 2 && st->assigning == 0) {
            int hit = dk_creator_rect_search(
                st->ptr_x, st->ptr_y, dk_creator_rects_rolled, 5);
            if (hit > 0) {
                /* Clicking a rolled value dismisses the prompt
                 * even if the value cannot be picked up. */
                st->satisfied = 0;
                if (st->rolled[hit - 1] > 4) {
                    st->assigning = 1;
                    st->selected_value = (uint8_t)(hit - 1);
                }
            }
        }
        if (st->assigning != 0) {
            int pick;
            st->cursor_flag = 0x87;
            pick = dk_creator_pick_list(st, 5);
            if (st->mouse_buttons == 0) {
                if (pick >= 0) {
                    rec->stats[pick] = st->rolled[st->selected_value];
                    dk_creator_redraw(st);
                    /* Mark the value used: it now holds the
                     * target slot index (<= 4, so unpickable). */
                    st->rolled[st->selected_value] = (uint8_t)pick;
                    counter--;
                }
                st->assigning = 0;
                st->selected_value = 9;
            }
        }
        if (counter == 1) {
            if (st->hp_rolled == 0)
                dk_creator_roll_hp_gold(rec);
            counter = 0;
            st->roll_state = 3;
        }
        dk_creator_draw_rolled(st, 0x55, 0xBD);
        dk_creator_ui_tick(st);
        if (st->last_scancode == 0x01) {
            st->last_scancode = 0;
            dk_creator_exit(st, 1);
        }
    } while (counter != 0 && st->abort == 0 && !st->quit);
    st->stat_list = 0;
    st->cursor_flag = 0;
}

/* 103c:1703 -- "Group completed. Do you want to keep these
 * characters?"  Returns true on YES (keep), false on NO (redo the
 * whole party) or abort. */
bool dk_creator_confirm_keep(dk_creator_state_t *st)
{
    if (st->abort != 0)
        return false;
    for (;;) {
        int answer;
        dk_creator_bg_to_draw(st);
        dk_creator_text_color(st, 1);
        dk_creator_draw_text_centered(
            st, 0x9B,
            dk_creator_messages[DK_CREATOR_MSG_GROUP_DONE_1]);
        dk_creator_draw_text_centered(
            st, 0xA5,
            dk_creator_messages[DK_CREATOR_MSG_GROUP_DONE_2]);
        dk_creator_hint(st, "Click YES or NO. ESC: quit");
        answer = dk_creator_yes_no(st);
        if (answer > 0)
            return answer == 1;
        if (st->quit)
            return false;
        dk_creator_redraw(st);
        dk_creator_ui_tick(st);
        /* ESC asks to quit the creator, as on the other
         * screens; it used to do nothing here, so a
         * keyboard player had no way out but clicking. */
        if (st->last_scancode == 0x01) {
            st->last_scancode = 0;
            dk_creator_exit(st, 1);
            if (st->quit)
                return false;
        }
    }
}

/* 103c:192f -- modal message box.  Layout 1: switch-off / text /
 * switch-on (no "Press any key").  Layout 2: insert-formatted /
 * text / press-key.  Layout 3: text / insert-DRAKKHEN-II /
 * press-key.  Any other layout: insert-disk / text / press-key.
 * Waits for a key or a mouse button, erases the text, presents. */
void dk_creator_message_box(dk_creator_state_t *st, const char *text,
                            int layout)
{
    dk_creator_text_color(st, 1);
    dk_creator_fill_rect(st, 0x5A, 0x91, 0xE1, 0xBD, 0xD1);
    if (layout == 1) {
        dk_creator_draw_text_centered(
            st, 0x96, dk_creator_messages[DK_CREATOR_MSG_SWITCH_OFF]);
        dk_creator_draw_text_centered(st, 0xA0, text);
        dk_creator_draw_text_centered(
            st, 0xAA, dk_creator_messages[DK_CREATOR_MSG_SWITCH_ON]);
    } else if (layout == 2) {
        dk_creator_draw_text_centered(
            st, 0x96, dk_creator_messages[DK_CREATOR_MSG_INSERT_FMT]);
        dk_creator_draw_text_centered(st, 0xA0, text);
        dk_creator_draw_text_centered(
            st, 0xAA, dk_creator_messages[DK_CREATOR_MSG_PRESS_KEY]);
    } else if (layout == 3) {
        dk_creator_draw_text_centered(st, 0x96, text);
        dk_creator_draw_text_centered(
            st, 0xA0, dk_creator_messages[DK_CREATOR_MSG_INSERT_II]);
        dk_creator_draw_text_centered(
            st, 0xAA, dk_creator_messages[DK_CREATOR_MSG_PRESS_KEY]);
    } else {
        dk_creator_draw_text_centered(
            st, 0x96, dk_creator_messages[DK_CREATOR_MSG_INSERT_DISK]);
        dk_creator_draw_text_centered(st, 0xA0, text);
        dk_creator_draw_text_centered(
            st, 0xAA, dk_creator_messages[DK_CREATOR_MSG_PRESS_KEY]);
    }
    /* A click dismisses the box too; say so (the box only
     * ever said "Press any key", and layout 1 said nothing). */
    dk_creator_draw_text_centered(st, 180, "(or click)");
    dk_creator_present(st);
    st->last_scancode = 0;
    while (!st->quit && st->last_scancode == 0 &&
           st->mouse_buttons == 0) {
        if (!dk_creator_pump_input(st))
            st->quit = true;
        dk_creator_input_wait_sleep(st);
    }
    dk_creator_fill_rect(st, 0x5A, 0x91, 0xE1, 0xBD, 0xD1);
    dk_creator_present(st);
}

/* 103c:024a -- "Are you sure ( Y - N )?"  Shows the prompt and waits
 * for Y or N; returns 0 for N, nonzero for Y. */
int dk_creator_confirm_abort(dk_creator_state_t *st)
{
    int answer = 0;

    dk_creator_clear_message_area(st);
    dk_creator_draw_text_centered(st, 0x96, "Quit the creator?");
    dk_creator_draw_text_centered(st, 0xA0, "Are you sure ( Y - N )?");
    dk_creator_draw_text_centered(st, 0xAA, "Y: quit   N or ESC: stay");
    dk_creator_present(st);
    st->last_scancode = 0;
    while (!st->quit && answer == 0) {
        uint8_t ch;
        if (!dk_creator_pump_input(st)) {
            st->quit = true;
            break;
        }
        ch = dk_azerty[st->last_scancode & 0x7F];
        if (ch == 'Y') {
            answer = 1;
        } else if (ch == 'N') {
            answer = 0;
            break;
        } else if (ch == 0x01) {
            /* ESC counts as N.  Wait for it to be released:
             * a held ESC otherwise still reads as pressed in
             * the caller's next loop iteration and immediately
             * reopens this confirm. */
            while (!st->quit && st->last_scancode == 0x01) {
                if (!dk_creator_pump_input(st))
                    st->quit = true;
                dk_creator_input_wait_sleep(st);
            }
            break;
        } else {
            dk_creator_input_wait_sleep(st);
        }
    }
    /* The answering keypress overwrites the ESC scancode, so the
     * caller's ESC check does not refire (as in the original). */
    return st->quit ? 0 : answer;
}

/* 103c:02cb -- exit path. */
void dk_creator_exit(dk_creator_state_t *st, int abort)
{
    if (abort == 1 && dk_creator_confirm_abort(st) == 0)
        return;
    st->quit = true;
}

/* 103c:1c63 -- disk-error handler: show the insert-disk message
 * for the failing file and wait for a key, then return so the
 * caller can retry. */
void dk_creator_disk_error(dk_creator_state_t *st, const char *path)
{
    dk_creator_clear_message_area(st);
    if (st->hard_disk == 0) {
        /* Floppy install: "Insert DRAKKHEN N" from the digit
         * after the '.' in the filename (drk1..drk5). */
        const char *dot = strchr(path, '.');
        int n = (dot && dot[1] >= '1' && dot[1] <= '5')
                    ? dot[1] - '1'
                    : 0;
        dk_creator_draw_text_centered(
            st, 0xA0,
            dk_creator_messages[DK_CREATOR_MSG_INSERT_D1 + n]);
    } else {
        dk_creator_draw_text_centered(st, 0xA0,
                                      "Hard Disk Problem");
    }
    /* Name the file that failed: "Hard Disk Problem" alone
     * gave the player nothing to check or report. */
    if (path && path[0] != '\0')
        dk_creator_draw_text_centered(st, 0x96, path);
    dk_creator_draw_text_centered(
        st, 0xAA, dk_creator_messages[DK_CREATOR_MSG_PRESS_KEY]);
    dk_creator_draw_text_centered(st, 180, "(or click)");
    dk_creator_present(st);
    st->last_scancode = 0;
    while (!st->quit && st->last_scancode == 0 &&
           st->mouse_buttons == 0) {
        if (!dk_creator_pump_input(st))
            st->quit = true;
        dk_creator_input_wait_sleep(st);
    }
}
