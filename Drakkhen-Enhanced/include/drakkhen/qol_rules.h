/* qol_rules.h -- QoL items 14-16 pure rules: movement,
 * difficulty scaling, and accessibility state.
 *
 * Defaults reproduce the qol build exactly.  The
 * engine integration points call these helpers only after the
 * original value/RNG draw has been produced, so changing a
 * percentage does not change RNG order or count.  Percentage
 * rule (QOL_RESEARCH.md item 15): value * percent / 100 with
 * integer truncation; a positive original value stays at
 * least 1 for every percent above zero, and 0% is an explicit
 * off switch that returns 0.
 */
#ifndef DRAKKHEN_QOL_RULES_H
#define DRAKKHEN_QOL_RULES_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    /* 0 = the save-globals turn step (current behaviour);
     * 1..4 = heading units per top-level movement tick. */
    int turn_speed;
    bool run_enabled;    /* Shift+forward/back = x1.5 step */
    bool strafe_enabled; /* Alt+Left/Right = sideways step */
    /* Shift = precision movement (default on): travel takes
     * one original step per tick instead of the Enhanced
     * three, and turning takes half the turn step (min 1),
     * for fine positioning/aiming.  When run is also enabled
     * precision wins for travel (Shift stays safe on
     * bridges/moats); disable precision to use run. */
    bool precision_enabled;
} qol_movement_settings_t;

typedef struct {
    int damage_dealt_percent; /* party -> non-party combat */
    int damage_taken_percent; /* non-party -> party combat */
    int xp_percent;           /* before catch-up bonus */
    int encounter_percent;    /* ambient/interior frequency */
    int temple_price_percent;
    int regen_percent;        /* frequency, via countdown */
    int hazard_percent;       /* event/water hazard damage */
    int night_encounters_per_day; /* current qol default: 2 */
} qol_difficulty_settings_t;

typedef struct {
    bool high_contrast_overlays;
    bool sticky_buttons;
    int overlay_text_scale; /* 1 current, 2 large */
    int message_persistence_seconds; /* 0 = off */
    bool reduced_flashing; /* also enables graphics clamp */
} qol_accessibility_settings_t;

void qol_movement_defaults(qol_movement_settings_t *out);
void qol_difficulty_defaults(qol_difficulty_settings_t *out);
void qol_accessibility_defaults(qol_accessibility_settings_t *out);
void qol_movement_sanitize(qol_movement_settings_t *s);
void qol_difficulty_sanitize(qol_difficulty_settings_t *s);
void qol_accessibility_sanitize(qol_accessibility_settings_t *s);

/* Scale a non-negative integer.  Negative input is returned
 * unchanged (callers only pass damage/XP/costs).  Percent is
 * clamped to 0..400 here as a final guard. */
int qol_scale_percent_int(int value, int percent);
uint32_t qol_scale_percent_u32(uint32_t value, int percent);

/* Encounter frequency uses a random(denominator)==0 test.
 * Return the denominator for percent, preserving exactly one
 * RNG draw at the call site.  0% returns 0, meaning "draw
 * with the original denominator, then suppress"; callers use
 * qol_encounter_roll_succeeds for that distinction. */
int qol_encounter_denominator(int original_denominator, int percent);
bool qol_encounter_roll_succeeds(int roll, int percent);

/* Regen frequency: scale a countdown inversely.  100% is the
 * identity; 200% halves it (minimum 1); 50% doubles it
 * (maximum 255, the byte countdown limit); 0% returns 255 and
 * the caller suppresses the heal/MP gain while preserving
 * any RNG draw the original made. */
int qol_regen_countdown(int original_countdown, int percent);

/* Night count on load: clock 1..3 is dawn/day before
 * the night trigger (clock 4/5), so the coming night gets the
 * full configured count even when the save predates QoL (saved
 * gate 1) or the setting changed.  During/after night the
 * saved remaining count is kept, capped at the configured
 * count, so reloading cannot refill a partly spent night. */
int qol_night_count_on_load(int clock_a, int saved_count,
                            int configured);

/* Runtime movement modifiers sampled by the input pump.
 * Process state, not saved.  Defaults are all inactive, and
 * the setters themselves enforce the opt-in settings. */
typedef struct {
    bool run_active;
    int strafe; /* -1 left, 0 none, +1 right */
    bool precision_active; /* Shift held + precision enabled */
} qol_movement_state_t;

/* Travel substeps per movement tick: the Enhanced three,
 * or one original step while precision is active (unless
 * run is active, which keeps the three faster steps). */
int qol_movement_travel_substeps(const qol_movement_state_t *state);

/* Turn step for a tick: half the configured/original step
 * (minimum 1 heading unit) while precision is active, the
 * step itself otherwise.  Heading is a byte (256 = 360
 * degrees), so the original step 2 at the 70 Hz tick is
 * ~2.8 degrees per frame; precision makes it ~1.4. */
int qol_movement_turn_step(const qol_movement_state_t *state,
                           int step);

void qol_movement_state_reset(void);
void qol_movement_state_set(const qol_movement_settings_t *settings,
                            bool shift_held, bool alt_held,
                            bool left_held, bool right_held);
qol_movement_state_t qol_movement_state_current(void);

/* Sticky-button accessibility state machine.  When enabled,
 * a press toggles the logical button and releases are
 * ignored; when disabled it is the identity.  Button numbers
 * are the platform's 1..3. */
typedef struct {
    bool enabled;
    bool logical_down[4];
} qol_sticky_buttons_t;

void qol_sticky_buttons_init(qol_sticky_buttons_t *s, bool enabled);
bool qol_sticky_buttons_event(qol_sticky_buttons_t *s, int button,
                              bool physical_pressed,
                              bool *logical_pressed);

#ifdef __cplusplus
}
#endif
#endif
