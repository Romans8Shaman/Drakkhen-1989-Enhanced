/* launcher_calibration.h -- the launcher's joystick calibration
 * (DRAKKHEN.COM FUN_0000_1654/167a), extracted from engine_main.c
 * in Stage 2t so the flow is linkable from the engine-main
 * library (and therefore from tests) instead of living as statics
 * in the executable.  Behaviour is unchanged interactively; see
 * launcher_calibration.c for the scripted-input pump semantics
 * that make press/release schedulable deterministically. */

#ifndef DRAKKHEN_LAUNCHER_CALIBRATION_H
#define DRAKKHEN_LAUNCHER_CALIBRATION_H

#ifdef __cplusplus
extern "C" {
#endif

/* Wait for one calibration position: prompt, wait for a stick
 * button press (or any key but ESC), capture the stick axes
 * into x/y, then wait for release so one press cannot satisfy
 * two positions.  Returns 1 on success, 0 on cancel (ESC/quit)
 * or when no stick is present at the press.  Each wait-loop
 * iteration advances the scripted-input pump counter once
 * (drak_script_begin_pump) before polling, so a level scheduled
 * with drak_script_set_joystick_delayed lands on a chosen
 * iteration: e.g. a press at pumps=1 and a centred release at
 * pumps=2 complete one position in exactly two pumps. */
int dk_launcher_calibration_wait_position(const char *prompt,
                                          int *x, int *y);

/* The full three-position calibration (upper-left, centre,
 * lower-right): clears any previous calibration first, inits
 * the platform, reports a missing stick, validates strictly
 * increasing axes and stores the calibration for the session
 * (never persisted), then shuts the platform down.  One
 * scripted pump is advanced before the initial presence poll,
 * so a stick scheduled present at pumps=1 is seen there. */
void dk_launcher_run_joystick_calibration(void);

#ifdef __cplusplus
}
#endif

#endif /* DRAKKHEN_LAUNCHER_CALIBRATION_H */
