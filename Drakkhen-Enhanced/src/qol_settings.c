/* qol_settings.c -- see qol_settings.h. */

#include "drakkhen/qol_settings.h"
#include "drakkhen/platform.h" /* Stage 50 UTF-8/atomic */

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void qol_settings_defaults(qol_settings_t *out)
{
    if (!out)
        return;
    memset(out, 0, sizeof(*out));
    out->window_scale = 0; /* caller's scale */
    out->fullscreen = false;
    out->master_volume = 100;
    out->mute = false;
    qol_controls_defaults(&out->controls);
    qol_graphics_defaults(&out->graphics);
    qol_sound_defaults(&out->sound);
    qol_movement_defaults(&out->movement);
    qol_difficulty_defaults(&out->difficulty);
    qol_accessibility_defaults(&out->accessibility);
    qol_help_defaults(&out->help);
}

void qol_settings_sanitize(qol_settings_t *settings)
{
    if (!settings)
        return;
    if (settings->window_scale < 0)
        settings->window_scale = 0;
    if (settings->window_scale > 8)
        settings->window_scale = 8;
    if (settings->master_volume < 0)
        settings->master_volume = 0;
    if (settings->master_volume > 100)
        settings->master_volume = 100;
    qol_controls_sanitize(&settings->controls);
    qol_graphics_sanitize(&settings->graphics);
    qol_sound_sanitize(&settings->sound);
    qol_movement_sanitize(&settings->movement);
    qol_difficulty_sanitize(&settings->difficulty);
    qol_accessibility_sanitize(&settings->accessibility);
    qol_help_sanitize(&settings->help);
}

const char *qol_settings_default_path(void)
{
    /* Stage 50: wide-environment read on Windows.  Re-read on
     * every call (env changes must take effect, as getenv's
     * did); the previous copy is freed, so the returned
     * pointer stays valid until the next call. */
    static char *env;
    free(env);
    env = drak_getenv_utf8(QOL_SETTINGS_ENV_PATH);
    return env ? env : QOL_SETTINGS_DEFAULT_PATH;
}

static const char *resolve_path(const char *path)
{
    return path ? path : qol_settings_default_path();
}

/* ---- parsing ---- */

static char *trim(char *s)
{
    char *end;
    while (*s && isspace((unsigned char)*s))
        s++;
    end = s + strlen(s);
    while (end > s && isspace((unsigned char)end[-1]))
        *--end = '\0';
    return s;
}

static bool parse_int(const char *value, int *out)
{
    char *end = NULL;
    long v;
    if (!value || !value[0])
        return false;
    v = strtol(value, &end, 10);
    if (end == value || *trim(end) != '\0')
        return false;
    if (v < -1000000L || v > 1000000L)
        return false;
    *out = (int)v;
    return true;
}

static bool parse_bool(const char *value, bool *out)
{
    static const char *const yes[] = { "1", "true", "yes", "on" };
    static const char *const no[] = { "0", "false", "no", "off" };
    size_t i;
    for (i = 0; i < sizeof(yes) / sizeof(yes[0]); i++) {
        const char *a = value, *b = yes[i];
        while (*a && *b &&
               tolower((unsigned char)*a) ==
                   tolower((unsigned char)*b)) {
            a++;
            b++;
        }
        if (!*a && !*b) {
            *out = true;
            return true;
        }
    }
    for (i = 0; i < sizeof(no) / sizeof(no[0]); i++) {
        const char *a = value, *b = no[i];
        while (*a && *b &&
               tolower((unsigned char)*a) ==
                   tolower((unsigned char)*b)) {
            a++;
            b++;
        }
        if (!*a && !*b) {
            *out = false;
            return true;
        }
    }
    return false;
}

static bool apply_pair(qol_settings_t *s, const char *key,
                       const char *value)
{
    qol_controls_t *c = &s->controls;
    int i;
    /* key_<action>=<key name>, e.g. key_up=w, key_confirm=return */
    if (strncmp(key, "key_", 4) == 0) {
        for (i = 0; i < QOL_ACTION_COUNT; i++) {
            if (strcmp(key + 4,
                       qol_controls_action_name(
                           (qol_action_t)i)) == 0) {
                int bound;
                if (qol_controls_parse_key(value, &bound))
                    c->key_binding[i] = bound;
                return true;
            }
        }
        return false; /* unknown action */
    }
    if (strcmp(key, "window_scale") == 0)
        (void)parse_int(value, &s->window_scale);
    else if (strcmp(key, "fullscreen") == 0)
        (void)parse_bool(value, &s->fullscreen);
    else if (strcmp(key, "master_volume") == 0)
        (void)parse_int(value, &s->master_volume);
    else if (strcmp(key, "mute") == 0)
        (void)parse_bool(value, &s->mute);
    else if (strcmp(key, "mouse_swap_buttons") == 0)
        (void)parse_bool(value, &c->mouse_swap_buttons);
    else if (strcmp(key, "pointer_speed_percent") == 0)
        (void)parse_int(value, &c->pointer_speed_percent);
    else if (strcmp(key, "gamepad_enabled") == 0)
        (void)parse_bool(value, &c->gamepad_enabled);
    else if (strcmp(key, "gamepad_use_controller") == 0)
        (void)parse_bool(value, &c->gamepad_use_controller);
    else if (strcmp(key, "gamepad_axis_x") == 0)
        (void)parse_int(value, &c->gamepad_axis_x);
    else if (strcmp(key, "gamepad_axis_y") == 0)
        (void)parse_int(value, &c->gamepad_axis_y);
    else if (strcmp(key, "gamepad_button1") == 0)
        (void)parse_int(value, &c->gamepad_button1);
    else if (strcmp(key, "gamepad_button2") == 0)
        (void)parse_int(value, &c->gamepad_button2);
    else if (strcmp(key, "gamepad_deadzone") == 0)
        (void)parse_int(value, &c->gamepad_deadzone);
    else if (strcmp(key, "aspect_mode") == 0)
        (void)parse_int(value, &s->graphics.aspect_mode);
    else if (strcmp(key, "linear_filter") == 0)
        (void)parse_bool(value, &s->graphics.linear_filter);
    else if (strcmp(key, "brightness_percent") == 0)
        (void)parse_int(value, &s->graphics.brightness_percent);
    else if (strcmp(key, "flash_clamp") == 0)
        (void)parse_bool(value, &s->graphics.flash_clamp);
    else if (strcmp(key, "flash_max_delta") == 0)
        (void)parse_int(value, &s->graphics.flash_max_delta);
    else if (strcmp(key, "colour_vision_mode") == 0)
        (void)parse_int(value, &s->graphics.colour_vision_mode);
    else if (strcmp(key, "screenshot_enabled") == 0)
        (void)parse_bool(value, &s->graphics.screenshot_enabled);
    else if (strcmp(key, "music_volume_percent") == 0)
        (void)parse_int(value, &s->sound.music_volume_percent);
    else if (strcmp(key, "sfx_volume_percent") == 0)
        (void)parse_int(value, &s->sound.sfx_volume_percent);
    else if (strcmp(key, "mono") == 0)
        (void)parse_bool(value, &s->sound.mono);
    else if (strcmp(key, "limiter") == 0)
        (void)parse_bool(value, &s->sound.limiter);
    else if (strcmp(key, "limiter_ceiling_percent") == 0)
        (void)parse_int(value, &s->sound.limiter_ceiling_percent);
    else if (strcmp(key, "captions_enabled") == 0)
        (void)parse_bool(value, &s->sound.captions_enabled);
    else if (strcmp(key, "f9_restore_configured_volume") == 0)
        (void)parse_bool(value,
                         &s->sound.f9_restore_configured_volume);
    else if (strcmp(key, "turn_speed") == 0)
        (void)parse_int(value, &s->movement.turn_speed);
    else if (strcmp(key, "run_enabled") == 0)
        (void)parse_bool(value, &s->movement.run_enabled);
    else if (strcmp(key, "strafe_enabled") == 0)
        (void)parse_bool(value, &s->movement.strafe_enabled);
    else if (strcmp(key, "damage_dealt_percent") == 0)
        (void)parse_int(value, &s->difficulty.damage_dealt_percent);
    else if (strcmp(key, "damage_taken_percent") == 0)
        (void)parse_int(value, &s->difficulty.damage_taken_percent);
    else if (strcmp(key, "xp_percent") == 0)
        (void)parse_int(value, &s->difficulty.xp_percent);
    else if (strcmp(key, "encounter_percent") == 0)
        (void)parse_int(value, &s->difficulty.encounter_percent);
    else if (strcmp(key, "temple_price_percent") == 0)
        (void)parse_int(value, &s->difficulty.temple_price_percent);
    else if (strcmp(key, "regen_percent") == 0)
        (void)parse_int(value, &s->difficulty.regen_percent);
    else if (strcmp(key, "hazard_percent") == 0)
        (void)parse_int(value, &s->difficulty.hazard_percent);
    else if (strcmp(key, "night_encounters_per_day") == 0)
        (void)parse_int(value,
                        &s->difficulty.night_encounters_per_day);
    else if (strcmp(key, "high_contrast_overlays") == 0)
        (void)parse_bool(value,
                         &s->accessibility.high_contrast_overlays);
    else if (strcmp(key, "sticky_buttons") == 0)
        (void)parse_bool(value, &s->accessibility.sticky_buttons);
    else if (strcmp(key, "overlay_text_scale") == 0)
        (void)parse_int(value, &s->accessibility.overlay_text_scale);
    else if (strcmp(key, "message_persistence_seconds") == 0)
        (void)parse_int(value,
                        &s->accessibility.message_persistence_seconds);
    else if (strcmp(key, "reduced_flashing") == 0)
        (void)parse_bool(value, &s->accessibility.reduced_flashing);
    else if (strcmp(key, "durability_warning") == 0)
        (void)parse_bool(value, &s->help.durability_warning);
    else if (strcmp(key, "breakage_percent") == 0)
        (void)parse_int(value, &s->help.breakage_percent);
    else if (strcmp(key, "friendly_protection") == 0)
        (void)parse_bool(value, &s->help.friendly_protection);
    else if (strcmp(key, "wait_ticks") == 0)
        (void)parse_int(value, &s->help.wait_ticks);
    else if (strcmp(key, "auto_pause") == 0)
        (void)parse_bool(value, &s->help.auto_pause);
    else if (strcmp(key, "autosave_enabled") == 0)
        (void)parse_bool(value, &s->help.autosave_enabled);
    else
        return false; /* unknown key (forward compatibility) */
    return true;
}

/* Strip a UTF-8 BOM at the very start of a line buffer. */
static char *skip_bom(char *text)
{
    if ((unsigned char)text[0] == 0xEF &&
        (unsigned char)text[1] == 0xBB &&
        (unsigned char)text[2] == 0xBF)
        return text + 3;
    return text;
}

/* Stage 41 inline comments: no setting value (int, bool or key
 * name) can contain '#' or ';', so either starts a comment in
 * the value part: "wait_ticks=42 # slower" / "mute=1 ; off". */
static void strip_inline_comment(char *value)
{
    char *hash = strchr(value, '#');
    char *semi = strchr(value, ';');
    char *cut = hash && semi ? (hash < semi ? hash : semi)
                             : (hash ? hash : semi);
    if (cut)
        *cut = '\0';
}

bool qol_settings_load(const char *path, qol_settings_t *out)
{
    char line[512];
    FILE *f;
    if (!out)
        return false;
    qol_settings_defaults(out);
    path = resolve_path(path);
    if (!path[0])
        return false; /* disabled */
    f = drak_fopen_utf8(path, "r");
    if (!f)
        return false;
    while (fgets(line, sizeof(line), f)) {
        char *text;
        /* Stage 40: an over-long line must be skipped whole;
         * its tail used to be parsed as a fresh key=value. */
        if (!strchr(line, '\n') && !feof(f)) {
            int ch;
            do {
                ch = fgetc(f);
            } while (ch != EOF && ch != '\n');
            continue;
        }
        text = trim(skip_bom(trim(line)));
        char *eq;
        if (!text[0] || text[0] == '#' || text[0] == ';')
            continue;
        eq = strchr(text, '=');
        if (!eq)
            continue;
        *eq = '\0';
        strip_inline_comment(eq + 1);
        (void)apply_pair(out, trim(text), trim(eq + 1));
    }
    fclose(f);
    qol_settings_sanitize(out);
    return true;
}

/* Stage 41: collect unknown key=value lines from the existing
 * file so a save does not delete future/hand-added settings.
 * Known keys are rewritten from the struct; comments and blank
 * lines are not preserved.  Bounded: 64 lines, 511 chars each. */
#define QOL_PRESERVED_MAX 64
static int collect_unknown_lines(const char *path,
                                 char lines[][512])
{
    char line[512];
    FILE *f = drak_fopen_utf8(path, "r");
    int n = 0;
    if (!f)
        return 0;
    while (n < QOL_PRESERVED_MAX && fgets(line, sizeof(line), f)) {
        char copy[512];
        char *text, *eq;
        qol_settings_t probe;
        if (!strchr(line, '\n') && !feof(f)) {
            int ch;
            do {
                ch = fgetc(f);
            } while (ch != EOF && ch != '\n');
            continue; /* over-long: skip whole */
        }
        memcpy(copy, line, sizeof(copy));
        text = trim(skip_bom(trim(copy)));
        if (!text[0] || text[0] == '#' || text[0] == ';')
            continue;
        eq = strchr(text, '=');
        if (!eq)
            continue;
        *eq = '\0';
        strip_inline_comment(eq + 1);
        qol_settings_defaults(&probe);
        if (apply_pair(&probe, trim(text), trim(eq + 1)))
            continue; /* known key: rewritten from struct */
        /* Preserve the original line verbatim (minus newline). */
        {
            size_t len = strlen(line);
            char *start = skip_bom(line);
            while (len > 0 && (line[len - 1] == '\n' ||
                               line[len - 1] == '\r'))
                line[--len] = '\0';
            (void)snprintf(lines[n], 512, "%s", trim(start));
            if (lines[n][0])
                n++;
        }
    }
    fclose(f);
    return n;
}

bool qol_settings_save(const char *path,
                       const qol_settings_t *settings)
{
    qol_settings_t s;
    FILE *f;
    int i, preserved_count, tmp_len;
    bool ok;
    char *tmp_path;
    static char preserved[QOL_PRESERVED_MAX][512];
    if (!settings)
        return false;
    path = resolve_path(path);
    if (!path[0])
        return false; /* disabled */
    s = *settings;
    qol_settings_sanitize(&s);
    preserved_count = collect_unknown_lines(path, preserved);
    /* Stage 41 atomic write: temp file then rename, so a
     * crash/full disk cannot truncate the existing settings.
     * Stage 50: dynamically sized temp name (a long config
     * path no longer fails at 1024) in the same directory.
     * Stage 56: the temp is created exclusively ("wx") under
     * a unique name -- the fixed "<path>.tmp" opened with "w"
     * clobbered a pre-existing user file of that name and
     * followed a planted symlink, overwriting its target
     * (proven; same shape qol_map fixed in Stage 50).  An
     * existing name is skipped for "<path>.tmp.1", ".2", ...
     * and never touched. */
    tmp_path = (char *)malloc(strlen(path) + 16);
    if (!tmp_path)
        return false;
    f = NULL;
    for (i = 0; i < 100 && !f; i++) {
        tmp_len = i == 0
                      ? snprintf(tmp_path, strlen(path) + 16,
                                 "%s.tmp", path)
                      : snprintf(tmp_path, strlen(path) + 16,
                                 "%s.tmp.%d", path, i);
        if (tmp_len < 0)
            break;
        f = drak_fopen_utf8(tmp_path, "wx");
    }
    if (!f) {
        free(tmp_path);
        return false;
    }
    ok = fprintf(f,
        "# Drakkhen QoL settings (outside the save-game format).\n"
        "# key=value; unknown keys are preserved on save.\n"
        "window_scale=%d\n"      /* 0 = caller's scale (3) */
        "fullscreen=%d\n"
        "master_volume=%d\n"     /* 0..100 */
        "mute=%d\n"
        "mouse_swap_buttons=%d\n"
        "pointer_speed_percent=%d\n" /* 50..200 */
        "gamepad_enabled=%d\n"
        "gamepad_use_controller=%d\n"
        "gamepad_axis_x=%d\n"
        "gamepad_axis_y=%d\n"
        "gamepad_button1=%d\n"
        "gamepad_button2=%d\n"
        "gamepad_deadzone=%d\n",
        s.window_scale, s.fullscreen ? 1 : 0, s.master_volume,
        s.mute ? 1 : 0, s.controls.mouse_swap_buttons ? 1 : 0,
        s.controls.pointer_speed_percent,
        s.controls.gamepad_enabled ? 1 : 0,
        s.controls.gamepad_use_controller ? 1 : 0,
        s.controls.gamepad_axis_x, s.controls.gamepad_axis_y,
        s.controls.gamepad_button1, s.controls.gamepad_button2,
        s.controls.gamepad_deadzone) >= 0;
    if (ok)
        ok = fprintf(f,
            "aspect_mode=%d\n" /* 0 int square,1 int 4:3,2 fit,3 fit 4:3,4 stretch */
            "linear_filter=%d\n"
            "brightness_percent=%d\n" /* 50..150 */
            "flash_clamp=%d\n"
            "flash_max_delta=%d\n"
            "colour_vision_mode=%d\n" /* 0 off,1 protan,2 deutan,3 tritan */
            "screenshot_enabled=%d\n"
            "music_volume_percent=%d\n" /* -1 = game setting */
            "sfx_volume_percent=%d\n"
            "mono=%d\n"
            "limiter=%d\n"
            "limiter_ceiling_percent=%d\n"
            "captions_enabled=%d\n"
            "f9_restore_configured_volume=%d\n"
            "turn_speed=%d\n" /* 0 = current, 1..4 override */
            "run_enabled=%d\n" /* Shift, default off */
            "strafe_enabled=%d\n" /* Alt+Left/Right, default off */
            "damage_dealt_percent=%d\n"
            "damage_taken_percent=%d\n"
            "xp_percent=%d\n"
            "encounter_percent=%d\n"
            "temple_price_percent=%d\n"
            "regen_percent=%d\n"
            "hazard_percent=%d\n"
            "night_encounters_per_day=%d\n"
            "high_contrast_overlays=%d\n"
            "sticky_buttons=%d\n"
            "overlay_text_scale=%d\n"
            "message_persistence_seconds=%d\n"
            "reduced_flashing=%d\n"
            "durability_warning=%d\n"
            "breakage_percent=%d\n" /* 100 original */
            "friendly_protection=%d\n"
            "wait_ticks=%d\n"
            "auto_pause=%d\n"
            "autosave_enabled=%d\n",
            s.graphics.aspect_mode,
            s.graphics.linear_filter ? 1 : 0,
            s.graphics.brightness_percent,
            s.graphics.flash_clamp ? 1 : 0,
            s.graphics.flash_max_delta,
            s.graphics.colour_vision_mode,
            s.graphics.screenshot_enabled ? 1 : 0,
            s.sound.music_volume_percent,
            s.sound.sfx_volume_percent,
            s.sound.mono ? 1 : 0,
            s.sound.limiter ? 1 : 0,
            s.sound.limiter_ceiling_percent,
            s.sound.captions_enabled ? 1 : 0,
            s.sound.f9_restore_configured_volume ? 1 : 0,
            s.movement.turn_speed,
            s.movement.run_enabled ? 1 : 0,
            s.movement.strafe_enabled ? 1 : 0,
            s.difficulty.damage_dealt_percent,
            s.difficulty.damage_taken_percent,
            s.difficulty.xp_percent,
            s.difficulty.encounter_percent,
            s.difficulty.temple_price_percent,
            s.difficulty.regen_percent,
            s.difficulty.hazard_percent,
            s.difficulty.night_encounters_per_day,
            s.accessibility.high_contrast_overlays ? 1 : 0,
            s.accessibility.sticky_buttons ? 1 : 0,
            s.accessibility.overlay_text_scale,
            s.accessibility.message_persistence_seconds,
            s.accessibility.reduced_flashing ? 1 : 0,
            s.help.durability_warning ? 1 : 0,
            s.help.breakage_percent,
            s.help.friendly_protection ? 1 : 0,
            s.help.wait_ticks,
            s.help.auto_pause ? 1 : 0,
            s.help.autosave_enabled ? 1 : 0) >= 0;
    for (i = 0; ok && i < QOL_ACTION_COUNT; i++) {
        char name[16];
        if (!qol_controls_key_name(s.controls.key_binding[i],
                                   name, sizeof(name)))
            ok = false;
        else
            ok = fprintf(f, "key_%s=%s\n",
                         qol_controls_action_name(
                             (qol_action_t)i),
                         name) >= 0;
    }
    if (ok && preserved_count > 0) {
        ok = fprintf(f, "# Preserved unknown settings:\n") >= 0;
        for (i = 0; ok && i < preserved_count; i++)
            ok = fprintf(f, "%s\n", preserved[i]) >= 0;
    }
    if (fflush(f) != 0)
        ok = false;
    if (fclose(f) != 0)
        ok = false;
    if (!ok) {
        (void)drak_remove_utf8(tmp_path);
        free(tmp_path);
        return false;
    }
    /* Stage 50: atomic replace on Windows too (MoveFileExW),
     * no remove-then-rename window. */
    ok = drak_replace_utf8(tmp_path, path);
    if (!ok)
        (void)drak_remove_utf8(tmp_path);
    free(tmp_path);
    return ok;
}

/* ---- current settings ---- */

/* Statically initialised to the defaults so the audio
 * callback can read current settings without a lazy-init
 * race on first use. */
static qol_settings_t g_current = {
    0, false, 100, false,
    { { DRAK_KEY_UP, DRAK_KEY_DOWN, DRAK_KEY_LEFT, DRAK_KEY_RIGHT,
        DRAK_KEY_HOME, DRAK_KEY_PAGEUP, DRAK_KEY_END,
        DRAK_KEY_PAGEDOWN, DRAK_KEY_RETURN, DRAK_KEY_ESCAPE,
        DRAK_KEY_SPACE, DRAK_KEY_INSERT },
      false, 100, true, false, 0, 1, 0, 1, 0 },
    { 0, false, 100, false, 32, 0, true },
    { -1, -1, false, false, 90, false, false },
    { 0, false, false },
    { 100, 100, 100, 100, 100, 100, 100, 2 },
    { false, false, 1, 0, false },
    { true, 100, true, 60, true, false } /* autosave off */
};
static bool g_current_ready = true;

const qol_settings_t *qol_settings_current(void)
{
    if (!g_current_ready) {
        qol_settings_defaults(&g_current);
        g_current_ready = true;
    }
    return &g_current;
}

void qol_settings_set_current(const qol_settings_t *settings)
{
    if (!settings)
        return;
    g_current = *settings;
    qol_settings_sanitize(&g_current);
    g_current_ready = true;
}

void qol_settings_reset_current(void)
{
    qol_settings_defaults(&g_current);
    g_current_ready = true;
}
