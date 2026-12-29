/* qol_controls.c -- see qol_controls.h. */

#include "drakkhen/qol_controls.h"

#include <ctype.h>
#include <string.h>

static const int k_action_key[QOL_ACTION_COUNT] = {
    DRAK_KEY_UP,       /* QOL_ACTION_UP */
    DRAK_KEY_DOWN,     /* QOL_ACTION_DOWN */
    DRAK_KEY_LEFT,     /* QOL_ACTION_LEFT */
    DRAK_KEY_RIGHT,    /* QOL_ACTION_RIGHT */
    DRAK_KEY_HOME,     /* QOL_ACTION_UP_LEFT */
    DRAK_KEY_PAGEUP,   /* QOL_ACTION_UP_RIGHT */
    DRAK_KEY_END,      /* QOL_ACTION_DOWN_LEFT */
    DRAK_KEY_PAGEDOWN, /* QOL_ACTION_DOWN_RIGHT */
    DRAK_KEY_RETURN,   /* QOL_ACTION_CONFIRM */
    DRAK_KEY_ESCAPE,   /* QOL_ACTION_CANCEL */
    DRAK_KEY_SPACE,    /* QOL_ACTION_BUTTON1 */
    DRAK_KEY_INSERT    /* QOL_ACTION_BUTTON2 */
};

static const char *const k_action_name[QOL_ACTION_COUNT] = {
    "up", "down", "left", "right",
    "up_left", "up_right", "down_left", "down_right",
    "confirm", "cancel", "button1", "button2"
};

void qol_controls_defaults(qol_controls_t *out)
{
    int i;
    if (!out)
        return;
    memset(out, 0, sizeof(*out));
    for (i = 0; i < QOL_ACTION_COUNT; i++)
        out->key_binding[i] = k_action_key[i];
    out->mouse_swap_buttons = false;
    out->pointer_speed_percent = 100;
    out->gamepad_enabled = true;
    out->gamepad_use_controller = false;
    out->gamepad_axis_x = 0;
    out->gamepad_axis_y = 1;
    out->gamepad_button1 = 0;
    out->gamepad_button2 = 1;
    out->gamepad_deadzone = 0;
}

static bool key_is_bindable(int key)
{
    char buf[16];
    return qol_controls_key_name(key, buf, sizeof(buf));
}

bool qol_controls_key_reserved(int key)
{
    switch (key) {
    case 'm': case 'M': /* map */
    case 'g': case 'G': /* log */
    case 'k': case 'K': /* spell grid */
    case 'f': case 'F': /* journal */
    case 'p': case 'P': /* pack */
    case 'e': case 'E': /* manual */
    case 'a': case 'A': /* save slots */
    case 'o': case 'O': /* settings panel */
    case 's': case 'S': /* save panel save */
    case 'l': case 'L': /* save panel load */
    case 'q': case 'Q': /* save panel quicksave */
    case 'd': case 'D': /* pack drop */
    case 'u': case 'U': /* pack undo */
    case 't': case 'T': /* pack transfer */
    case 'r': case 'R': /* pack repair */
    case '.':           /* wait */
    case 'y': case 'Y': case 'n': case 'N': /* dialogue */
        return true;
    default:
        /* F11 fullscreen is consumed before remap;
         * F1-F4/F9 are original functions. */
        return key == DRAK_KEY_TAB || key == DRAK_KEY_F10 ||
               key == DRAK_KEY_F12 || key == DRAK_KEY_F11 ||
               key == DRAK_KEY_F1 || key == DRAK_KEY_F2 ||
               key == DRAK_KEY_F3 || key == DRAK_KEY_F4 ||
               key == DRAK_KEY_F9 || key == DRAK_KEY_F5 ||
               key == DRAK_KEY_F6 || key == DRAK_KEY_F7 ||
               key == DRAK_KEY_F8 ||
               key == DRAK_KEY_PRINTSCREEN;
    }
}

static bool binding_used(const qol_controls_t *controls, int upto,
                         int key)
{
    int i;
    for (i = 0; i < upto; i++)
        if (controls->key_binding[i] == key)
            return true;
    return false;
}


/* A bool field filled from arbitrary bytes (a hand-built or
 * corrupt settings struct) can hold a value other than 0/1;
 * reading it as bool is undefined behaviour, so sanitising
 * normalises it through its byte representation first. */
static void normalize_bool(bool *value)
{
    unsigned char byte;
    memcpy(&byte, value, sizeof(byte));
    *value = byte != 0;
}

void qol_controls_sanitize(qol_controls_t *controls)
{
    /* Fallback pool when a duplicate's own default is already
     * taken by an earlier explicit binding: canonical keys
     * first (an unused canonical means its action moved), then
     * function/other named keys.  None is reserved. */
    static const int fallback[] = {
        DRAK_KEY_UP, DRAK_KEY_DOWN, DRAK_KEY_LEFT, DRAK_KEY_RIGHT,
        DRAK_KEY_HOME, DRAK_KEY_PAGEUP, DRAK_KEY_END,
        DRAK_KEY_PAGEDOWN, DRAK_KEY_RETURN, DRAK_KEY_ESCAPE,
        DRAK_KEY_SPACE, DRAK_KEY_INSERT, DRAK_KEY_DELETE,
        DRAK_KEY_BACKSPACE, DRAK_KEY_F5, DRAK_KEY_F6, DRAK_KEY_F7,
        DRAK_KEY_F8, DRAK_KEY_F9, DRAK_KEY_F11
    };
    int i;
    if (!controls)
        return;
    normalize_bool(&controls->mouse_swap_buttons);
    normalize_bool(&controls->gamepad_enabled);
    normalize_bool(&controls->gamepad_use_controller);
    for (i = 0; i < QOL_ACTION_COUNT; i++) {
        int key = controls->key_binding[i];
        size_t f;
        if (!key_is_bindable(key) || qol_controls_key_reserved(key))
            key = k_action_key[i];
        if (binding_used(controls, i, key)) {
            /* First action wins; later duplicate takes its
             * default if free, else first unused fallback.
             * (reverting blindly to the default
             * could still duplicate an earlier binding of
             * that very default.) */
            key = k_action_key[i];
            if (binding_used(controls, i, key)) {
                key = DRAK_KEY_NONE;
                for (f = 0; f < sizeof(fallback) / sizeof(fallback[0]);
                     f++) {
                    if (!binding_used(controls, i, fallback[f])) {
                        key = fallback[f];
                        break;
                    }
                }
            }
        }
        controls->key_binding[i] = key;
    }
    if (controls->pointer_speed_percent < 50)
        controls->pointer_speed_percent = 50;
    if (controls->pointer_speed_percent > 200)
        controls->pointer_speed_percent = 200;
    if (controls->gamepad_axis_x < 0)
        controls->gamepad_axis_x = 0;
    if (controls->gamepad_axis_y < 0)
        controls->gamepad_axis_y = 0;
    if (controls->gamepad_button1 < 0)
        controls->gamepad_button1 = 0;
    if (controls->gamepad_button2 < 0)
        controls->gamepad_button2 = 0;
    if (controls->gamepad_deadzone < 0)
        controls->gamepad_deadzone = 0;
    if (controls->gamepad_deadzone > 32767)
        controls->gamepad_deadzone = 32767;
    /* Poll caps axes 16 / buttons 64; clamp dead ids. */
    if (controls->gamepad_axis_x > 15) controls->gamepad_axis_x = 15;
    if (controls->gamepad_axis_y > 15) controls->gamepad_axis_y = 15;
    if (controls->gamepad_button1 > 63) controls->gamepad_button1 = 63;
    if (controls->gamepad_button2 > 63) controls->gamepad_button2 = 63;
    /* Gamepad axes/buttons: same index for both directions or
     * both buttons makes one direction/button unreachable. */
    if (controls->gamepad_axis_y == controls->gamepad_axis_x)
        controls->gamepad_axis_y = controls->gamepad_axis_x == 1 ? 0 : 1;
    if (controls->gamepad_button2 == controls->gamepad_button1)
        controls->gamepad_button2 =
            controls->gamepad_button1 == 1 ? 0 : 1;
}

int qol_controls_action_key(qol_action_t action)
{
    if (action < 0 || action >= QOL_ACTION_COUNT)
        return DRAK_KEY_NONE;
    return k_action_key[action];
}

const char *qol_controls_action_name(qol_action_t action)
{
    if (action < 0 || action >= QOL_ACTION_COUNT)
        return NULL;
    return k_action_name[action];
}

int qol_controls_translate_key(const qol_controls_t *controls,
                               int physical_key)
{
    int i;
    if (!controls || physical_key == DRAK_KEY_NONE)
        return physical_key;
    for (i = 0; i < QOL_ACTION_COUNT; i++) {
        if (controls->key_binding[i] == physical_key)
            return k_action_key[i];
    }
    /* Not bound to anything: if it is an action's canonical key
     * whose action moved elsewhere, it no longer acts. */
    for (i = 0; i < QOL_ACTION_COUNT; i++) {
        if (k_action_key[i] == physical_key)
            return DRAK_KEY_NONE;
    }
    return physical_key;
}

/* ---- key names ---- */

struct key_name {
    const char *name;
    int key;
};

static const struct key_name k_key_names[] = {
    { "escape", DRAK_KEY_ESCAPE },
    { "return", DRAK_KEY_RETURN },
    { "tab", DRAK_KEY_TAB },
    { "backspace", DRAK_KEY_BACKSPACE },
    { "space", DRAK_KEY_SPACE },
    { "up", DRAK_KEY_UP },
    { "down", DRAK_KEY_DOWN },
    { "left", DRAK_KEY_LEFT },
    { "right", DRAK_KEY_RIGHT },
    { "home", DRAK_KEY_HOME },
    { "end", DRAK_KEY_END },
    { "pageup", DRAK_KEY_PAGEUP },
    { "pagedown", DRAK_KEY_PAGEDOWN },
    { "insert", DRAK_KEY_INSERT },
    { "delete", DRAK_KEY_DELETE },
    { "f1", DRAK_KEY_F1 }, { "f2", DRAK_KEY_F2 },
    { "f3", DRAK_KEY_F3 }, { "f4", DRAK_KEY_F4 },
    { "f5", DRAK_KEY_F5 }, { "f6", DRAK_KEY_F6 },
    { "f7", DRAK_KEY_F7 }, { "f8", DRAK_KEY_F8 },
    { "f9", DRAK_KEY_F9 }, { "f10", DRAK_KEY_F10 },
    { "f11", DRAK_KEY_F11 }, { "f12", DRAK_KEY_F12 },
    { "lshift", DRAK_KEY_LSHIFT }, { "rshift", DRAK_KEY_RSHIFT },
    { "lctrl", DRAK_KEY_LCTRL }, { "rctrl", DRAK_KEY_RCTRL },
    { "lalt", DRAK_KEY_LALT }, { "ralt", DRAK_KEY_RALT },
    /* Parse-only aliases (never written). */
    { "esc", DRAK_KEY_ESCAPE },
    { "enter", DRAK_KEY_RETURN },
    { "pgup", DRAK_KEY_PAGEUP },
    { "pgdn", DRAK_KEY_PAGEDOWN },
    { "ins", DRAK_KEY_INSERT },
    { "del", DRAK_KEY_DELETE }
};

static bool name_equals_ci(const char *a, const char *b)
{
    while (*a && *b) {
        if (tolower((unsigned char)*a) !=
            tolower((unsigned char)*b))
            return false;
        a++;
        b++;
    }
    return *a == *b;
}

bool qol_controls_parse_key(const char *name, int *out_key)
{
    size_t i;
    if (!name || !out_key || !name[0])
        return false;
    if (!name[1]) {
        char c = (char)tolower((unsigned char)name[0]);
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '.') {
            *out_key = c;
            return true;
        }
        return false;
    }
    for (i = 0; i < sizeof(k_key_names) / sizeof(k_key_names[0]);
         i++) {
        if (name_equals_ci(name, k_key_names[i].name)) {
            *out_key = k_key_names[i].key;
            return true;
        }
    }
    return false;
}

bool qol_controls_key_name(int key, char *buf, size_t buf_size)
{
    size_t i;
    const char *name = NULL;
    char single[2];
    if (!buf || buf_size == 0)
        return false;
    if ((key >= 'a' && key <= 'z') || (key >= '0' && key <= '9') ||
        key == '-' || key == '.') {
        single[0] = (char)key;
        single[1] = '\0';
        name = single;
    } else {
        /* Only the canonical spellings: the alias entries sit
         * after every canonical one, so first match wins. */
        for (i = 0;
             i < sizeof(k_key_names) / sizeof(k_key_names[0]); i++) {
            if (k_key_names[i].key == key) {
                name = k_key_names[i].name;
                break;
            }
        }
        if (!name)
            return false;
    }
    if (strlen(name) + 1 > buf_size)
        return false;
    memcpy(buf, name, strlen(name) + 1);
    return true;
}

/* ---- mouse ---- */

int qol_controls_translate_mouse_button(
    const qol_controls_t *controls, int button)
{
    if (!controls || !controls->mouse_swap_buttons)
        return button;
    if (button == 1)
        return 3;
    if (button == 3)
        return 1;
    return button;
}

uint32_t qol_controls_translate_mouse_buttons(
    const qol_controls_t *controls, uint32_t buttons)
{
    uint32_t swapped;
    if (!controls || !controls->mouse_swap_buttons)
        return buttons;
    swapped = buttons & ~(1u | 4u);
    if (buttons & 1u)
        swapped |= 4u;
    if (buttons & 4u)
        swapped |= 1u;
    return swapped;
}

/* ---- pointer speed ---- */

void qol_pointer_reset(qol_pointer_state_t *state)
{
    if (state)
        memset(state, 0, sizeof(*state));
}

static int clamp_int(int v, int lo, int hi)
{
    if (v < lo)
        return lo;
    if (v > hi)
        return hi;
    return v;
}

void qol_pointer_apply(const qol_controls_t *controls,
                       qol_pointer_state_t *state,
                       int raw_x, int raw_y, int *out_x, int *out_y)
{
    /* Clamp to the documented range: an unsanitised speed near
     * INT_MAX overflowed the scaled-delta multiplication. */
    int speed = controls
                    ? clamp_int(controls->pointer_speed_percent, 50, 200)
                    : 100;
    raw_x = clamp_int(raw_x, 0, DRAK_VIDEO_W - 1);
    raw_y = clamp_int(raw_y, 0, DRAK_VIDEO_H - 1);
    if (state)
        normalize_bool(&state->initialized);
    if (!state || speed == 100) {
        if (state) {
            state->initialized = true;
            state->last_raw_x = state->virt_x = raw_x;
            state->last_raw_y = state->virt_y = raw_y;
            state->remainder_x = state->remainder_y = 0;
        }
        if (out_x) *out_x = raw_x;
        if (out_y) *out_y = raw_y;
        return;
    }
    if (!state->initialized) {
        state->initialized = true;
        state->last_raw_x = state->virt_x = raw_x;
        state->last_raw_y = state->virt_y = raw_y;
        state->remainder_x = state->remainder_y = 0;
    } else {
        int total_x, total_y;
        /* Normalise a hand-built or corrupt state into the
         * ranges this function maintains (last/virtual inside
         * the framebuffer, remainder under one pixel): the
         * delta and accumulation arithmetic below overflowed
         * on extreme field values. */
        state->last_raw_x =
            clamp_int(state->last_raw_x, 0, DRAK_VIDEO_W - 1);
        state->last_raw_y =
            clamp_int(state->last_raw_y, 0, DRAK_VIDEO_H - 1);
        state->virt_x = clamp_int(state->virt_x, 0, DRAK_VIDEO_W - 1);
        state->virt_y = clamp_int(state->virt_y, 0, DRAK_VIDEO_H - 1);
        state->remainder_x = clamp_int(state->remainder_x, -99, 99);
        state->remainder_y = clamp_int(state->remainder_y, -99, 99);
        total_x = state->remainder_x +
                      (raw_x - state->last_raw_x) * speed;
        total_y = state->remainder_y +
                      (raw_y - state->last_raw_y) * speed;
        state->virt_x = clamp_int(state->virt_x + total_x / 100,
                                  0, DRAK_VIDEO_W - 1);
        state->virt_y = clamp_int(state->virt_y + total_y / 100,
                                  0, DRAK_VIDEO_H - 1);
        /* Keep the sub-pixel remainder, but not when clamped
         * at an edge, so pushing past the edge does not store
         * up motion that fires on the way back. */
        state->remainder_x =
            (state->virt_x == 0 ||
             state->virt_x == DRAK_VIDEO_W - 1)
                ? 0 : total_x % 100;
        state->remainder_y =
            (state->virt_y == 0 ||
             state->virt_y == DRAK_VIDEO_H - 1)
                ? 0 : total_y % 100;
        state->last_raw_x = raw_x;
        state->last_raw_y = raw_y;
    }
    if (out_x) *out_x = state->virt_x;
    if (out_y) *out_y = state->virt_y;
}

/* ---- gamepad ---- */

bool qol_controls_map_gamepad(const qol_controls_t *controls,
                              const int *axes, int axis_count,
                              const bool *buttons, int button_count,
                              drak_joystick_state_t *out)
{
    if (!out)
        return false;
    out->axis_x = 0;
    out->axis_y = 0;
    out->buttons = 0;
    if (!controls || !controls->gamepad_enabled)
        return false;
    if (axes && controls->gamepad_axis_x >= 0 &&
        controls->gamepad_axis_x < axis_count)
        out->axis_x = axes[controls->gamepad_axis_x];
    if (axes && controls->gamepad_axis_y >= 0 &&
        controls->gamepad_axis_y < axis_count)
        out->axis_y = axes[controls->gamepad_axis_y];
    {
        /* Clamp first: negating an unsanitised INT_MIN deadzone
         * was signed overflow. */
        int deadzone = controls->gamepad_deadzone;
        if (deadzone < 0)
            deadzone = 0;
        if (deadzone > 32767)
            deadzone = 32767;
        if (out->axis_x > -deadzone && out->axis_x < deadzone)
            out->axis_x = 0;
        if (out->axis_y > -deadzone && out->axis_y < deadzone)
            out->axis_y = 0;
    }
    if (buttons && controls->gamepad_button1 >= 0 &&
        controls->gamepad_button1 < button_count &&
        buttons[controls->gamepad_button1])
        out->buttons |= 1u;
    if (buttons && controls->gamepad_button2 >= 0 &&
        controls->gamepad_button2 < button_count &&
        buttons[controls->gamepad_button2])
        out->buttons |= 2u;
    return true;
}

bool qol_controls_calibration_for(
    bool use_controller,
    const drak_joystick_calibration_t *stick_cal, bool stick_valid,
    drak_joystick_calibration_t *out)
{
    if (!out)
        return false;
    if (use_controller) {
        out->min_x = -32768; out->center_x = 0; out->max_x = 32767;
        out->min_y = -32768; out->center_y = 0; out->max_y = 32767;
        return true;
    }
    if (!stick_valid || !stick_cal)
        return false;
    *out = *stick_cal;
    return true;
}
