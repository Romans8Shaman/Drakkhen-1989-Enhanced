/* launcher_calibration.c -- joystick calibration
 * (FUN_0000_1654/167a, Stage 2q; extracted Stage 2t).
 *
 * The original prompts for upper-left, centre, then lower-right
 * ("Please hold stick at position shown. Push action button
 * and then release."), accepts a button press or any key but
 * ESC at each position, validates strictly increasing axes,
 * and stores the positions in low memory with an enable flag
 * -- never in a file, so calibration lasted one session and
 * the engine ignored the stick until it succeeded.  The port
 * mirrors that: platform calibration state, process lifetime,
 * no persistence.  A failed/cancelled calibration clears any
 * previous one, as 1654 cleared its flag first.
 *
 * Scripted input (Stage 2t): each wait-loop iteration advances
 * the scripted pump counter once (drak_script_begin_pump)
 * before draining events and polling the stick, exactly as the
 * engine/creator pumps do, so a stick level scheduled with
 * drak_script_set_joystick_delayed (and likewise a delayed
 * scripted key event, e.g. ESC) lands on a chosen iteration
 * and a deterministic test can schedule press/hold/release
 * per position.  The full run also advances one pump before
 * its initial presence poll, so a stick that only exists as a
 * pumps=1 scheduled level is seen there.  Interactively this
 * changes nothing: with no scripted input queued the counter
 * increment is unobservable, and the 10 ms wait pacing now
 * goes through drak_input_wait_sleep_ms, which sleeps the
 * same 10 ms while unscripted (and no-ops while scripted, so
 * a pump-counted schedule is not slowed). */

#include "launcher_calibration.h"

#include <stdio.h>

#include "drakkhen/platform.h"
#include "drakkhen/script_input.h"

int dk_launcher_calibration_wait_position(const char *prompt,
                                          int *x, int *y)
{
    drak_joystick_state_t joy;
    int key_held = 0;

    printf("%s\n", prompt);
    printf("Push action button and then release "
           "(ESC cancels).\n");
    fflush(stdout);
    /* Wait for a press: stick button edge, or any key but ESC
     * (the original's 17ab returns a press for both). */
    for (;;) {
        drak_event ev;
        drak_script_begin_pump();
        while (drak_poll_event(&ev)) {
            if (ev.type == DRAK_EVENT_QUIT)
                return 0;
            if (ev.type == DRAK_EVENT_KEY_DOWN) {
                if (ev.key == DRAK_KEY_ESCAPE)
                    return 0;
                key_held = ev.key;
                goto pressed;
            }
        }
        if (drak_joystick_poll(&joy) && joy.buttons != 0)
            goto pressed;
        drak_input_wait_sleep_ms(10);
    }
pressed:
    if (!drak_joystick_poll(&joy))
        return 0;
    *x = joy.axis_x;
    *y = joy.axis_y;
    /* Wait for release before the next prompt, so one press
     * cannot satisfy two positions. */
    for (;;) {
        drak_event ev;
        int buttons = 0;
        drak_script_begin_pump();
        while (drak_poll_event(&ev)) {
            if (ev.type == DRAK_EVENT_QUIT)
                return 0;
            if (ev.type == DRAK_EVENT_KEY_DOWN &&
                ev.key == DRAK_KEY_ESCAPE)
                return 0;
            if (ev.type == DRAK_EVENT_KEY_UP &&
                ev.key == key_held)
                key_held = 0;
        }
        if (drak_joystick_poll(&joy))
            buttons = (int)joy.buttons;
        if (buttons == 0 && key_held == 0)
            return 1;
        drak_input_wait_sleep_ms(10);
    }
}

void dk_launcher_run_joystick_calibration(void)
{
    drak_joystick_state_t joy;
    drak_joystick_calibration_t cal;

    drak_joystick_set_calibration(NULL); /* 1654 clears first */
    drak_platform_set_headless(0);
    if (drak_platform_init("Drakkhen - Joystick calibration", 3) != 0) {
        printf("Joystick calibration: cannot initialise the "
               "platform.\n");
        return;
    }
    /* Advance one scripted pump so a stick scheduled present
     * at pumps=1 passes this presence check (Stage 2t); a real
     * stick is unaffected. */
    drak_script_begin_pump();
    if (!drak_joystick_poll(&joy)) {
        /* The original's message (COM 0x77d). */
        printf("Problem: NO JOYSTICK CARD DETECTED.\n");
        printf("Keyboard/mouse only; the game runs without a "
               "stick.\n");
        drak_platform_shutdown();
        return;
    }
    printf("\nJoystick Calibration\n");
    printf("Please hold stick at position shown.\n");
    if (!dk_launcher_calibration_wait_position(
            "Upper-left corner", &cal.min_x, &cal.min_y) ||
        !dk_launcher_calibration_wait_position(
            "Centre", &cal.center_x, &cal.center_y) ||
        !dk_launcher_calibration_wait_position(
            "Lower-right corner", &cal.max_x, &cal.max_y)) {
        printf("Calibration cancelled; joystick disabled.\n");
        drak_platform_shutdown();
        return;
    }
    if (!drak_joystick_set_calibration(&cal)) {
        /* The original's message (COM 0x8bf). */
        printf("Problem: Calibration ERROR !\n");
        printf("Please, check your joystick.\n");
        drak_platform_shutdown();
        return;
    }
    printf("GOOD JOB -- Joystick now CALIBRATED !\n");
    printf("Calibration lasts this session only (as in the "
           "original; nothing is written to disk).\n");
    drak_platform_shutdown();
}
