/* qol_rules.c -- see qol_rules.h. */
#include "drakkhen/qol_rules.h"

#include <string.h>

static int clamp_int(int v, int lo, int hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

void qol_movement_defaults(qol_movement_settings_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->turn_speed = 0;
    out->run_enabled = false;
    out->strafe_enabled = false;
    out->precision_enabled = true; /* fine control, not balance */
}

void qol_difficulty_defaults(qol_difficulty_settings_t *out)
{
    if (!out) return;
    out->damage_dealt_percent = 100;
    out->damage_taken_percent = 100;
    out->xp_percent = 100;
    out->encounter_percent = 100;
    out->temple_price_percent = 100;
    out->regen_percent = 100;
    out->hazard_percent = 100;
    out->night_encounters_per_day = 2;
}

void qol_accessibility_defaults(qol_accessibility_settings_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->overlay_text_scale = 1;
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

void qol_movement_sanitize(qol_movement_settings_t *s)
{
    if (!s) return;
    normalize_bool(&s->run_enabled);
    normalize_bool(&s->strafe_enabled);
    normalize_bool(&s->precision_enabled);
    s->turn_speed = clamp_int(s->turn_speed, 0, 4);
}

void qol_difficulty_sanitize(qol_difficulty_settings_t *s)
{
    if (!s) return;
    s->damage_dealt_percent = clamp_int(s->damage_dealt_percent, 0, 400);
    s->damage_taken_percent = clamp_int(s->damage_taken_percent, 0, 400);
    s->xp_percent = clamp_int(s->xp_percent, 0, 400);
    s->encounter_percent = clamp_int(s->encounter_percent, 0, 400);
    s->temple_price_percent = clamp_int(s->temple_price_percent, 0, 400);
    s->regen_percent = clamp_int(s->regen_percent, 0, 400);
    s->hazard_percent = clamp_int(s->hazard_percent, 0, 400);
    s->night_encounters_per_day =
        clamp_int(s->night_encounters_per_day, 0, 8);
}

void qol_accessibility_sanitize(qol_accessibility_settings_t *s)
{
    if (!s) return;
    normalize_bool(&s->high_contrast_overlays);
    normalize_bool(&s->sticky_buttons);
    normalize_bool(&s->reduced_flashing);
    s->overlay_text_scale = clamp_int(s->overlay_text_scale, 1, 2);
    s->message_persistence_seconds =
        clamp_int(s->message_persistence_seconds, 0, 60);
}

int qol_scale_percent_int(int value, int percent)
{
    long long scaled;
    if (value <= 0) return value;
    percent = clamp_int(percent, 0, 400);
    if (percent == 0) return 0;
    scaled = (long long)value * (long long)percent / 100LL;
    if (scaled < 1) scaled = 1;
    if (scaled > 1000000000LL) scaled = 1000000000LL;
    return (int)scaled;
}

uint32_t qol_scale_percent_u32(uint32_t value, int percent)
{
    uint64_t scaled;
    if (value == 0) return 0;
    percent = clamp_int(percent, 0, 400);
    if (percent == 0) return 0;
    scaled = (uint64_t)value * (uint64_t)percent / 100u;
    if (scaled < 1) scaled = 1;
    if (scaled > 0xFFFFFFFFu) scaled = 0xFFFFFFFFu;
    return (uint32_t)scaled;
}

int qol_encounter_denominator(int original_denominator, int percent)
{
    long long denom;
    if (original_denominator < 1) original_denominator = 1;
    percent = clamp_int(percent, 0, 400);
    if (percent == 0) return 0;
    denom = ((long long)original_denominator * 100LL + percent / 2) /
            percent;
    if (denom < 1) denom = 1;
    if (denom > 100000) denom = 100000;
    return (int)denom;
}

bool qol_encounter_roll_succeeds(int roll, int percent)
{
    return percent > 0 && roll == 0;
}

int qol_regen_countdown(int original_countdown, int percent)
{
    long long scaled;
    if (original_countdown < 0) original_countdown = 0;
    if (original_countdown > 255) original_countdown = 255;
    percent = clamp_int(percent, 0, 400);
    if (percent == 0) return 255;
    if (percent == 100) return original_countdown;
    scaled = ((long long)original_countdown * 100LL + percent / 2) /
             percent;
    if (scaled < 1) scaled = 1;
    if (scaled > 255) scaled = 255;
    return (int)scaled;
}

int qol_night_count_on_load(int clock_a, int saved_count,
                            int configured)
{
    configured = clamp_int(configured, 0, 8);
    if (clock_a >= 1 && clock_a <= 3)
        return configured;
    if (saved_count < 0) saved_count = 0;
    if (saved_count > configured) saved_count = configured;
    return saved_count;
}

static qol_movement_state_t g_movement_state;

void qol_movement_state_reset(void)
{
    memset(&g_movement_state, 0, sizeof(g_movement_state));
}

void qol_movement_state_set(const qol_movement_settings_t *settings,
                            bool shift_held, bool alt_held,
                            bool left_held, bool right_held)
{
    qol_movement_state_reset();
    if (!settings) return;
    g_movement_state.run_active =
        settings->run_enabled && shift_held;
    g_movement_state.precision_active =
        settings->precision_enabled && shift_held;
    if (settings->strafe_enabled && alt_held) {
        if (left_held && !right_held)
            g_movement_state.strafe = -1;
        else if (right_held && !left_held)
            g_movement_state.strafe = 1;
    }
}

qol_movement_state_t qol_movement_state_current(void)
{
    return g_movement_state;
}

int qol_movement_travel_substeps(const qol_movement_state_t *state)
{
    if (state && state->precision_active) /* precision wins over run: Shift must stay safe on bridges */
        return 1;
    return 3;
}

int qol_movement_turn_step(const qol_movement_state_t *state,
                           int step)
{
    if (step < 1)
        step = 1;
    if (state && state->precision_active && step > 1)
        return step / 2;
    return step;
}

void qol_sticky_buttons_init(qol_sticky_buttons_t *s, bool enabled)
{
    if (!s) return;
    memset(s, 0, sizeof(*s));
    s->enabled = enabled;
}

bool qol_sticky_buttons_event(qol_sticky_buttons_t *s, int button,
                              bool physical_pressed,
                              bool *logical_pressed)
{
    if (!s || !logical_pressed || button < 1 || button > 3)
        return false;
    if (!s->enabled) {
        s->logical_down[button] = physical_pressed;
        *logical_pressed = physical_pressed;
        return true;
    }
    if (!physical_pressed) {
        *logical_pressed = s->logical_down[button];
        return false; /* release is swallowed */
    }
    s->logical_down[button] = !s->logical_down[button];
    *logical_pressed = s->logical_down[button];
    return true;
}
