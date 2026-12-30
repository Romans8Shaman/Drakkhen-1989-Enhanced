/* QoL items 14-16 + settings round-trip regression tests. */
#include <stdio.h>
#include <string.h>

#include "drakkhen/qol_settings.h"

static int checks, failures;
static void check(int ok, const char *msg)
{
    checks++;
    if (!ok) {
        failures++;
        printf("FAIL: %s\n", msg);
    }
}

int main(int argc, char **argv)
{
    if (argc > 1) {
        fprintf(stderr, "usage: %s\n", argv[0]);
        return 2;
    }
    qol_settings_t s, loaded;
    qol_movement_state_t move;
    qol_sticky_buttons_t sticky;
    bool logical = false;

    qol_settings_defaults(&s);
    check(s.graphics.aspect_mode == 0 &&
              s.graphics.brightness_percent == 100 &&
              !s.graphics.linear_filter,
          "graphics defaults current");
    check(s.sound.music_volume_percent == -1 &&
              s.sound.sfx_volume_percent == -1 && !s.sound.mono &&
              !s.sound.limiter && !s.sound.captions_enabled,
          "sound defaults current");
    check(s.movement.turn_speed == 0 && !s.movement.run_enabled &&
              !s.movement.strafe_enabled &&
              s.movement.precision_enabled,
          "movement defaults off/current, precision on");
    check(s.difficulty.damage_dealt_percent == 100 &&
              s.difficulty.damage_taken_percent == 100 &&
              s.difficulty.xp_percent == 100 &&
              s.difficulty.encounter_percent == 100 &&
              s.difficulty.temple_price_percent == 100 &&
              s.difficulty.regen_percent == 100 &&
              s.difficulty.hazard_percent == 100 &&
              s.difficulty.night_encounters_per_day == 2,
          "difficulty defaults current qol");
    check(!s.accessibility.high_contrast_overlays &&
              !s.accessibility.sticky_buttons &&
              s.accessibility.overlay_text_scale == 1 &&
              s.accessibility.message_persistence_seconds == 0,
          "accessibility defaults off");

    check(qol_scale_percent_int(9, 100) == 9, "scale identity");
    check(qol_scale_percent_int(9, 50) == 4, "scale truncates");
    check(qol_scale_percent_int(1, 1) == 1, "positive minimum 1");
    check(qol_scale_percent_int(9, 0) == 0, "zero percent off");
    check(qol_scale_percent_u32(10000, 150) == 15000,
          "u32 scale");
    check(qol_encounter_denominator(60, 100) == 60,
          "encounter identity");
    check(qol_encounter_denominator(60, 200) == 30,
          "encounter double frequency");
    check(qol_encounter_denominator(60, 50) == 120,
          "encounter half frequency");
    check(qol_encounter_denominator(60, 0) == 0 &&
              !qol_encounter_roll_succeeds(0, 0),
          "encounter off suppresses after draw");
    check(qol_regen_countdown(160, 100) == 160, "regen identity");
    check(qol_regen_countdown(160, 200) == 80, "regen faster");
    check(qol_regen_countdown(160, 50) == 255, "regen slower caps");
    check(qol_regen_countdown(160, 0) == 255, "regen off countdown");

    qol_movement_state_set(&s.movement, true, true, true, false);
    move = qol_movement_state_current();
    check(!move.run_active && move.strafe == 0 &&
              move.precision_active,
          "run/strafe inactive by default, Shift precision on");
    check(qol_movement_travel_substeps(&move) == 1 &&
              qol_movement_turn_step(&move, 2) == 1 &&
              qol_movement_turn_step(&move, 4) == 2 &&
              qol_movement_turn_step(&move, 1) == 1,
          "precision: 1 travel substep, half turn step (min 1)");
    qol_movement_state_set(&s.movement, false, false, false, false);
    move = qol_movement_state_current();
    check(!move.precision_active &&
              qol_movement_travel_substeps(&move) == 3 &&
              qol_movement_turn_step(&move, 2) == 2 &&
              qol_movement_travel_substeps(NULL) == 3 &&
              qol_movement_turn_step(NULL, 0) == 1,
          "no Shift: 3 substeps, full turn step");
    s.movement.run_enabled = true;
    s.movement.strafe_enabled = true;
    qol_movement_state_set(&s.movement, true, true, false, true);
    move = qol_movement_state_current();
    check(move.run_active && move.strafe == 1,
          "run/strafe opt-in modifiers");
    check(qol_movement_travel_substeps(&move) == 1,
          "precision wins over run for travel substeps");
    s.movement.precision_enabled = false;
    qol_movement_state_set(&s.movement, true, false, false, false);
    move = qol_movement_state_current();
    check(!move.precision_active &&
              qol_movement_travel_substeps(&move) == 3,
          "precision off in settings: Shift does not fine-move");
    qol_movement_state_reset();

    qol_sticky_buttons_init(&sticky, false);
    check(qol_sticky_buttons_event(&sticky, 1, true, &logical) &&
              logical,
          "sticky off press identity");
    check(qol_sticky_buttons_event(&sticky, 1, false, &logical) &&
              !logical,
          "sticky off release identity");
    qol_sticky_buttons_init(&sticky, true);
    check(qol_sticky_buttons_event(&sticky, 1, true, &logical) &&
              logical,
          "sticky first press latches");
    check(!qol_sticky_buttons_event(&sticky, 1, false, &logical) &&
              logical,
          "sticky release swallowed");
    check(qol_sticky_buttons_event(&sticky, 1, true, &logical) &&
              !logical,
          "sticky second press releases");

    /* Full settings round-trip incl. QoL 9-16 keys. */
    qol_settings_defaults(&s);
    s.graphics.aspect_mode = 3;
    s.graphics.linear_filter = true;
    s.graphics.brightness_percent = 125;
    s.graphics.flash_clamp = true;
    s.graphics.colour_vision_mode = 2;
    s.sound.music_volume_percent = 40;
    s.sound.sfx_volume_percent = 70;
    s.sound.mono = true;
    s.sound.limiter = true;
    s.sound.captions_enabled = true;
    s.sound.f9_restore_configured_volume = true;
    s.movement.turn_speed = 3;
    s.movement.run_enabled = true;
    s.movement.strafe_enabled = true;
    s.movement.precision_enabled = false;
    s.difficulty.damage_dealt_percent = 125;
    s.difficulty.damage_taken_percent = 75;
    s.difficulty.xp_percent = 150;
    s.difficulty.encounter_percent = 50;
    s.difficulty.temple_price_percent = 80;
    s.difficulty.regen_percent = 200;
    s.difficulty.hazard_percent = 25;
    s.difficulty.night_encounters_per_day = 1;
    s.accessibility.high_contrast_overlays = true;
    s.accessibility.sticky_buttons = true;
    s.accessibility.overlay_text_scale = 2;
    s.accessibility.message_persistence_seconds = 8;
    s.accessibility.reduced_flashing = true;
    check(qol_settings_save("qol_rules_test.cfg", &s),
          "settings save");
    check(qol_settings_load("qol_rules_test.cfg", &loaded),
          "settings load");
    check(loaded.graphics.aspect_mode == 3 &&
              loaded.graphics.linear_filter &&
              loaded.graphics.brightness_percent == 125 &&
              loaded.graphics.flash_clamp &&
              loaded.graphics.colour_vision_mode == 2,
          "graphics round-trip");
    check(loaded.sound.music_volume_percent == 40 &&
              loaded.sound.sfx_volume_percent == 70 &&
              loaded.sound.mono && loaded.sound.limiter &&
              loaded.sound.captions_enabled &&
              loaded.sound.f9_restore_configured_volume,
          "sound round-trip");
    check(loaded.movement.turn_speed == 3 &&
              loaded.movement.run_enabled &&
              loaded.movement.strafe_enabled &&
              !loaded.movement.precision_enabled,
          "movement round-trip incl. precision_enabled");
    check(loaded.difficulty.damage_dealt_percent == 125 &&
              loaded.difficulty.damage_taken_percent == 75 &&
              loaded.difficulty.xp_percent == 150 &&
              loaded.difficulty.encounter_percent == 50 &&
              loaded.difficulty.temple_price_percent == 80 &&
              loaded.difficulty.regen_percent == 200 &&
              loaded.difficulty.hazard_percent == 25 &&
              loaded.difficulty.night_encounters_per_day == 1,
          "difficulty round-trip");
    check(loaded.accessibility.high_contrast_overlays &&
              loaded.accessibility.sticky_buttons &&
              loaded.accessibility.overlay_text_scale == 2 &&
              loaded.accessibility.message_persistence_seconds == 8 &&
              loaded.accessibility.reduced_flashing,
          "accessibility round-trip");
    (void)remove("qol_rules_test.cfg");

    s.difficulty.xp_percent = 9999;
    s.movement.turn_speed = 99;
    qol_settings_sanitize(&s);
    check(s.difficulty.xp_percent == 400 &&
              s.movement.turn_speed == 4,
          "settings sanitize clamps");

    /* Night count on load. */
    check(qol_night_count_on_load(2, 1, 2) == 2,
          "stage41 load before night gets full count");
    check(qol_night_count_on_load(3, 0, 2) == 2,
          "stage41 load day after spent gate refills");
    check(qol_night_count_on_load(4, 1, 2) == 1,
          "stage41 load during night keeps remaining");
    check(qol_night_count_on_load(5, 8, 2) == 2,
          "stage41 load caps at configured");
    check(qol_night_count_on_load(0, 1, 0) == 0,
          "stage41 configured zero stays zero");
    printf("qol_rules: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
