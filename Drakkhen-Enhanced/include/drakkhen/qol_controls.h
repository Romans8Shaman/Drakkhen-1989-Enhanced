/* qol_controls.h -- QoL item 8: remappable controls (qol branch).
 *
 * Pure mapping layer, no SDL types: platform_sdl2.c feeds it raw
 * drak_key codes / mouse buttons / stick axes and delivers the
 * translated result to the game.  Scripted input (script_input.h)
 * deliberately bypasses this layer, so deterministic runs and
 * tests keep byte-identical semantics.  Every default below
 * reproduces the pre-QoL platform behaviour exactly.
 */

#ifndef DRAKKHEN_QOL_CONTROLS_H
#define DRAKKHEN_QOL_CONTROLS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "drakkhen/platform.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Main remappable actions.  The canonical key each action
 * produces is the key the engine already understands (arrows
 * drive the emulated pointer, Space is button 1, Insert is
 * button 2 -- see src/engine/main/main.c dk_input_pump). */
typedef enum {
    QOL_ACTION_UP = 0,
    QOL_ACTION_DOWN,
    QOL_ACTION_LEFT,
    QOL_ACTION_RIGHT,
    QOL_ACTION_UP_LEFT,     /* Home */
    QOL_ACTION_UP_RIGHT,    /* PageUp */
    QOL_ACTION_DOWN_LEFT,   /* End */
    QOL_ACTION_DOWN_RIGHT,  /* PageDown */
    QOL_ACTION_CONFIRM,     /* Return */
    QOL_ACTION_CANCEL,      /* Escape */
    QOL_ACTION_BUTTON1,     /* Space */
    QOL_ACTION_BUTTON2,     /* Insert */
    QOL_ACTION_COUNT
} qol_action_t;

typedef struct {
    /* Physical drak_key bound to each action.  Defaults are the
     * canonical keys themselves (identity mapping).  Binding a
     * letter/digit means that key produces the action instead of
     * the character, including in name entry. */
    int key_binding[QOL_ACTION_COUNT];
    bool mouse_swap_buttons;    /* swap left/right; middle kept */
    int pointer_speed_percent;  /* 50..200, default 100 */
    /* Gamepad/joystick mapping layer.  Defaults are the first
     * stick's axes 0/1 and buttons 0/1, as before.  With
     * gamepad_use_controller the indices address SDL
     * GameController axes/buttons instead (0/1 = left stick,
     * buttons 0/1 = A/B) and the D-pad drives the axes to
     * their extremes; it is opt-in so existing sticks keep
     * their exact current mapping by default. */
    bool gamepad_enabled;
    bool gamepad_use_controller;
    int gamepad_axis_x;
    int gamepad_axis_y;
    int gamepad_button1;
    int gamepad_button2;
    int gamepad_deadzone;       /* 0..32767, default 0 (none) */
} qol_controls_t;

void qol_controls_defaults(qol_controls_t *out);
/* Clamp ranges and make key bindings distinct (Stage 41):
 * invalid bindings and bindings to reserved QoL keys (M map,
 * G log, K spells, F journal, P pack, E manual, A save slots,
 * D/U/T/R pack
 * actions, '.' wait, Tab party, F10 pause, F12 speed,
 * PrintScreen screenshot) revert; for a duplicate the first
 * action wins and the later action takes its default if free,
 * else the first unused canonical/fallback key.  The result
 * is always 12 distinct, non-reserved bindings. */
void qol_controls_sanitize(qol_controls_t *controls);
/* True for keys the QoL overlay layer owns (see above); they
 * cannot be bound to a remappable action. */
bool qol_controls_key_reserved(int key);

/* Canonical drak_key an action produces, DRAK_KEY_NONE if the
 * action is out of range. */
int qol_controls_action_key(qol_action_t action);
/* Config-file name of an action ("up", "confirm", ...), or
 * NULL if out of range. */
const char *qol_controls_action_name(qol_action_t action);

/* Translate one physical key.  A key bound to an action yields
 * that action's canonical key; a canonical key whose action is
 * bound elsewhere yields DRAK_KEY_NONE (the remap replaces it);
 * every other key passes through unchanged.  Identity when all
 * bindings are default. */
int qol_controls_translate_key(const qol_controls_t *controls,
                               int physical_key);

/* Key name <-> drak_key for the config file: "escape",
 * "return", "space", "up", "f9", single characters 'a'-'z',
 * '0'-'9', '-', '.'.  Parsing also accepts esc/enter/pgup/
 * pgdn/ins/del.  qol_controls_key_name returns false when the
 * key has no name or the buffer is too small. */
bool qol_controls_parse_key(const char *name, int *out_key);
bool qol_controls_key_name(int key, char *buf, size_t buf_size);

/* Mouse buttons are 1=left, 2=middle, 3=right; the mask form
 * uses bit0=left, bit1=middle, bit2=right (platform.h). */
int qol_controls_translate_mouse_button(
    const qol_controls_t *controls, int button);
uint32_t qol_controls_translate_mouse_buttons(
    const qol_controls_t *controls, uint32_t buttons);

/* Pointer speed.  The real mouse reports absolute positions, so
 * a speed other than 100% accumulates scaled deltas from the
 * last raw position (with sub-pixel remainder) into a virtual
 * pointer, clamped to the framebuffer.  At exactly 100% the
 * raw position is returned unchanged.  The first sample after
 * a reset snaps to the raw position at any speed. */
typedef struct {
    bool initialized;
    int last_raw_x, last_raw_y;
    int virt_x, virt_y;
    int remainder_x, remainder_y; /* hundredths of a pixel */
} qol_pointer_state_t;

void qol_pointer_reset(qol_pointer_state_t *state);
void qol_pointer_apply(const qol_controls_t *controls,
                       qol_pointer_state_t *state,
                       int raw_x, int raw_y, int *out_x, int *out_y);

/* Map raw stick axes/buttons through the gamepad settings into
 * the platform joystick state.  Missing axes read 0, missing
 * buttons read released; axes inside the deadzone read 0.
 * Returns false (and zeroes *out) when the gamepad is disabled
 * or out is NULL. */
bool qol_controls_map_gamepad(const qol_controls_t *controls,
                              const int *axes, int axis_count,
                              const bool *buttons, int button_count,
                              drak_joystick_state_t *out);

/* Stage 41 independent calibration: an SDL GameController's
 * axes are already standardised (-32768..32767, centre 0), so
 * it must not inherit a raw joystick's launcher calibration.
 * When use_controller is true this returns the standard
 * calibration; otherwise the stored stick calibration when
 * stick_valid.  Returns false when no calibration applies. */
bool qol_controls_calibration_for(
    bool use_controller,
    const drak_joystick_calibration_t *stick_cal, bool stick_valid,
    drak_joystick_calibration_t *out);

#ifdef __cplusplus
}
#endif

#endif /* DRAKKHEN_QOL_CONTROLS_H */
