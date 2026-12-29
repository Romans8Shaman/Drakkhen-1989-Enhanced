/* qol_settings.c -- see qol_settings.h. */

#include "drakkhen/qol_settings.h"
#include "drakkhen/platform.h" /*  UTF-8/atomic */

#include <ctype.h>
#if defined(_MSC_VER)
#include <intrin.h>
#else
#include <stdatomic.h>
#endif
#include <stdint.h>
#include <stdarg.h>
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
    /* A struct filled from arbitrary bytes can hold bool
     * values other than 0/1; normalise the top-level pair as
     * every sub-struct sanitiser does for its own. */
    {
        unsigned char byte;
        memcpy(&byte, &settings->fullscreen, sizeof(byte));
        settings->fullscreen = byte != 0;
        memcpy(&byte, &settings->mute, sizeof(byte));
        settings->mute = byte != 0;
    }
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
    /* Wide-environment read on Windows.  Re-read on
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
    else if (strcmp(key, "auto_combat") == 0)
        (void)parse_bool(value, &s->help.auto_combat);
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

/* Inline comments: no setting value (int, bool or key
 * name) can contain '#' or ';', so either starts a comment in
 * the value part: "wait_ticks=42 # slower" / "mute=1; off". */
static void strip_inline_comment(char *value)
{
    char *hash = strchr(value, '#');
    char *semi = strchr(value, ';');
    char *cut = hash && semi ? (hash < semi ? hash : semi)
                             : (hash ? hash : semi);
    if (cut)
        *cut = '\0';
}

/* A settings file is a few dozen short lines plus preserved
 * unknown keys (bounded in collect_unknown_lines); anything
 * past this is not a settings file.  Without a bound, a
 * planted endless file looped the load forever, and a FIFO
 * blocked the open -- both hung startup, since the default
 * path is read on every interactive run. */
#define QOL_SETTINGS_MAX_BYTES (1024u * 1024u)

bool qol_settings_load(const char *path, qol_settings_t *out)
{
    char line[512];
    char resolved[DRAK_PATH_MAX];
    FILE *f;
    size_t total = 0;
    if (!out)
        return false;
    qol_settings_defaults(out);
    path = resolve_path(path);
    if (!path[0])
        return false; /* disabled */
    /* An existing file under a different case spelling is the
     * settings file, as with the save trio. */
    if (drak_resolve_path_case_insensitive(path, resolved,
                                           sizeof(resolved)))
        path = resolved;
    /* Only a regular file: a FIFO/device/directory planted at
     * the settings path is rejected, not opened. */
    f = drak_fopen_regular_read_utf8(path);
    if (!f)
        return false;
    while (fgets(line, sizeof(line), f)) {
        char *text;
        total += strlen(line);
        if (total > QOL_SETTINGS_MAX_BYTES) {
            fclose(f);
            qol_settings_defaults(out);
            return false;
        }
        /* An over-long line must be skipped whole;
         * its tail used to be parsed as a fresh key=value. */
        if (!strchr(line, '\n') && !feof(f)) {
            int ch;
            do {
                ch = fgetc(f);
            } while (ch != EOF && ch != '\n' &&
                     ++total <= QOL_SETTINGS_MAX_BYTES);
            if (total > QOL_SETTINGS_MAX_BYTES) {
                fclose(f);
                qol_settings_defaults(out);
                return false;
            }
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
    if (ferror(f)) {
        /* A directory opens successfully on POSIX and then
         * fails every read: that is not a settings file read. */
        fclose(f);
        qol_settings_defaults(out);
        return false;
    }
    fclose(f);
    qol_settings_sanitize(out);
    return true;
}

/* Collect unknown key=value lines from the existing
 * file so a save does not delete future/hand-added settings.
 * Known keys are rewritten from the struct; comments and blank
 * lines are not preserved.  Bounded: 1024 lines, 511 chars
 * each; exceeding the bound (or an over-long unknown line, or
 * an existing file that cannot be read) returns -1 so the
 * save fails and leaves the file untouched instead of
 * silently deleting the settings it could not preserve. */
#define QOL_PRESERVED_MAX 1024
static int collect_unknown_lines(const char *path,
                                 char lines[][512])
{
    char line[512];
    FILE *f = drak_fopen_regular_read_utf8(path);
    int n = 0;
    size_t total = 0;
    if (!f)
        return drak_path_exists_utf8(path) ? -1 : 0;
    while (fgets(line, sizeof(line), f)) {
        char copy[512];
        char *text, *eq;
        qol_settings_t probe;
        total += strlen(line);
        if (total > QOL_SETTINGS_MAX_BYTES) {
            fclose(f);
            return -1;
        }
        if (!strchr(line, '\n') && !feof(f)) {
            int ch;
            char *text2, *eq2;
            qol_settings_t probe2;
            bool known = false;
            /* Decide from the first chunk whether this
             * over-long line is a known key (rewritten from
             * the struct, safe to skip) or an unknown one
             * (cannot be preserved whole: fail the save). */
            memcpy(copy, line, sizeof(copy));
            text2 = trim(skip_bom(trim(copy)));
            if (!text2[0] || text2[0] == '#' || text2[0] == ';')
                known = true;
            else if ((eq2 = strchr(text2, '=')) != NULL) {
                *eq2 = '\0';
                qol_settings_defaults(&probe2);
                known = apply_pair(&probe2, trim(text2), "");
            }
            do {
                ch = fgetc(f);
            } while (ch != EOF && ch != '\n' &&
                     ++total <= QOL_SETTINGS_MAX_BYTES);
            if (total > QOL_SETTINGS_MAX_BYTES || !known) {
                fclose(f);
                return -1;
            }
            continue; /* over-long known/comment: skip whole */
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
        if (n >= QOL_PRESERVED_MAX) {
            fclose(f);
            return -1;
        }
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
    if (ferror(f)) {
        fclose(f);
        return -1;
    }
    fclose(f);
    return n;
}

/* Growable text buffer for building the settings file in
 * memory, so the write itself can go through the central
 * atomic writer (which preserves symlinks/hard links, keeps
 * permissions, refuses read-only targets and reuses an
 * existing case spelling -- the old private tmp+rename here
 * broke a symlinked settings file and silently replaced a
 * read-only one). */
typedef struct {
    char *data;
    size_t len;
    size_t cap;
} text_buf_t;

#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 2, 3)))
#endif
static bool buf_appendf(text_buf_t *buf, const char *fmt, ...)
{
    va_list ap;
    int need;
    va_start(ap, fmt);
    need = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (need < 0)
        return false;
    if (buf->len + (size_t)need + 1 > buf->cap) {
        size_t cap = buf->cap ? buf->cap : 4096;
        char *grown;
        while (cap < buf->len + (size_t)need + 1)
            cap *= 2;
        grown = (char *)realloc(buf->data, cap);
        if (!grown)
            return false;
        buf->data = grown;
        buf->cap = cap;
    }
    va_start(ap, fmt);
    (void)vsnprintf(buf->data + buf->len, buf->cap - buf->len,
                    fmt, ap);
    va_end(ap);
    buf->len += (size_t)need;
    return true;
}

bool qol_settings_save(const char *path,
                       const qol_settings_t *settings)
{
    qol_settings_t s;
    int i, preserved_count;
    bool ok;
    char resolved[DRAK_PATH_MAX];
    char (*preserved)[512];
    text_buf_t out = { NULL, 0, 0 };
    if (!settings)
        return false;
    path = resolve_path(path);
    if (!path[0])
        return false; /* disabled */
    if (drak_resolve_path_case_insensitive(path, resolved,
                                           sizeof(resolved)))
        path = resolved;
    s = *settings;
    qol_settings_sanitize(&s);
    preserved = (char (*)[512])malloc(
        (size_t)QOL_PRESERVED_MAX * sizeof(*preserved));
    if (!preserved)
        return false;
    preserved_count = collect_unknown_lines(path, preserved);
    if (preserved_count < 0) {
        /* Unknown settings exist that cannot be preserved;
         * fail rather than delete them. */
        free(preserved);
        return false;
    }
    ok = buf_appendf(&out,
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
        s.controls.gamepad_deadzone);
    if (ok)
        ok = buf_appendf(&out,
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
            "autosave_enabled=%d\n"
            "auto_combat=%d\n",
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
            s.help.autosave_enabled ? 1 : 0,
            s.help.auto_combat ? 1 : 0);
    for (i = 0; ok && i < QOL_ACTION_COUNT; i++) {
        char name[16];
        if (!qol_controls_key_name(s.controls.key_binding[i],
                                   name, sizeof(name)))
            ok = false;
        else
            ok = buf_appendf(&out, "key_%s=%s\n",
                         qol_controls_action_name(
                             (qol_action_t)i),
                         name);
    }
    if (ok && preserved_count > 0) {
        ok = buf_appendf(&out, "# Preserved unknown settings:\n");
        for (i = 0; ok && i < preserved_count; i++)
            ok = buf_appendf(&out, "%s\n", preserved[i]);
    }
    free(preserved);
    if (ok)
        ok = drak_write_file(path, (const uint8_t *)out.data,
                             out.len);
    free(out.data);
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
    { true, 100, true, 60, true, false, true } /* autosave off */
};
static bool g_current_ready = true;

/* The audio fields packed into one atomic word for the audio
 * callback (see qol_settings_audio_snapshot).  Layout, all
 * values sanitised before packing: master_volume 7 bits,
 * mute 1, music/sfx percent + 1 (so -1 fits) 7 bits each,
 * mono 1, limiter 1, limiter ceiling 7, captions 1,
 * f9-restore 1.  Statically initialised to the defaults
 * (master 100, unmuted, music/sfx -1, mono/limiter/captions/
 * f9 off, ceiling 90) to match g_current above. */
#define QOL_AUDIO_PACK(master, mute, music, sfx, mono, limiter, \
                       ceiling, captions, f9)                     \
    ((uint64_t)(master) | ((uint64_t)(mute) << 7) |               \
     ((uint64_t)((music) + 1) << 8) |                             \
     ((uint64_t)((sfx) + 1) << 15) |                              \
     ((uint64_t)(mono) << 22) | ((uint64_t)(limiter) << 23) |     \
     ((uint64_t)(ceiling) << 24) |                                \
     ((uint64_t)(captions) << 31) | ((uint64_t)(f9) << 32))
#if defined(_MSC_VER)
/* MSVC's C11 atomics support is experimental and is not enabled
 * by a plain /std:c11 build, so use the equivalent interlocked
 * operations for this single packed word.  The exchange store
 * and compare-exchange load preserve the release/acquire
 * publication of the whole audio snapshot. */
static volatile __int64 g_audio_packed =
    (__int64)QOL_AUDIO_PACK(100, 0, -1, -1, 0, 0, 90, 0, 0);
#else
static _Atomic uint64_t g_audio_packed =
    QOL_AUDIO_PACK(100, 0, -1, -1, 0, 0, 90, 0, 0);
#endif

static void publish_audio_settings(void)
{
    uint64_t packed =
        QOL_AUDIO_PACK(g_current.master_volume, g_current.mute,
                       g_current.sound.music_volume_percent,
                       g_current.sound.sfx_volume_percent,
                       g_current.sound.mono,
                       g_current.sound.limiter,
                       g_current.sound.limiter_ceiling_percent,
                       g_current.sound.captions_enabled,
                       g_current.sound.f9_restore_configured_volume);
#if defined(_MSC_VER)
    (void)_InterlockedExchange64(&g_audio_packed, (__int64)packed);
#else
    atomic_store_explicit(&g_audio_packed, packed,
                          memory_order_release);
#endif
}

void qol_settings_audio_snapshot(qol_audio_settings_t *out)
{
    uint64_t packed;
    if (!out)
        return;
#if defined(_MSC_VER)
    packed = (uint64_t)_InterlockedCompareExchange64(
        &g_audio_packed, 0, 0);
#else
    packed = atomic_load_explicit(&g_audio_packed,
                                  memory_order_acquire);
#endif
    out->master_volume = (int)(packed & 0x7Fu);
    out->mute = ((packed >> 7) & 1u) != 0;
    out->sound.music_volume_percent =
        (int)((packed >> 8) & 0x7Fu) - 1;
    out->sound.sfx_volume_percent =
        (int)((packed >> 15) & 0x7Fu) - 1;
    out->sound.mono = ((packed >> 22) & 1u) != 0;
    out->sound.limiter = ((packed >> 23) & 1u) != 0;
    out->sound.limiter_ceiling_percent =
        (int)((packed >> 24) & 0x7Fu);
    out->sound.captions_enabled = ((packed >> 31) & 1u) != 0;
    out->sound.f9_restore_configured_volume =
        ((packed >> 32) & 1u) != 0;
}

const qol_settings_t *qol_settings_current(void)
{
    if (!g_current_ready) {
        qol_settings_defaults(&g_current);
        g_current_ready = true;
        publish_audio_settings();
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
    publish_audio_settings();
}

void qol_settings_reset_current(void)
{
    qol_settings_defaults(&g_current);
    g_current_ready = true;
    publish_audio_settings();
}

/* ---- in-game settings panel ---- */

int qol_settings_panel_format_row(char *buf, size_t cap,
                                  const qol_settings_t *settings,
                                  int row)
{
    if (!buf || cap == 0 || !settings ||
        row < 0 || row >= QOL_SETTINGS_PANEL_ROWS)
        return -1;
    switch (row) {
    case 0:
        return snprintf(buf, cap, "TEXT SIZE: %s",
                        settings->accessibility.overlay_text_scale > 1
                            ? "LARGE" : "NORMAL");
    case 1:
        return snprintf(buf, cap, "HIGH CONTRAST PANELS: %s",
                        settings->accessibility.high_contrast_overlays
                            ? "ON" : "OFF");
    case 2:
        return snprintf(buf, cap, "AUTO-PAUSE LOW HP: %s",
                        settings->help.auto_pause ? "ON" : "OFF");
    case 3:
        return snprintf(buf, cap, "AUTOSAVE: %s",
                        settings->help.autosave_enabled ? "ON" : "OFF");
    case 4:
        return snprintf(buf, cap, "STICKY BUTTONS: %s",
                        settings->accessibility.sticky_buttons
                            ? "ON" : "OFF");
    case 5:
        return snprintf(buf, cap, "MESSAGE STAYS: %d SEC",
                        settings->accessibility
                            .message_persistence_seconds);
    case 6:
        return snprintf(buf, cap, "MASTER VOLUME: %d%%",
                        settings->master_volume);
    case 7:
        return snprintf(buf, cap, "MUTE: %s",
                        settings->mute ? "ON" : "OFF");
    default:
        return snprintf(buf, cap, "FRIENDLY PROTECTION: %s",
                        settings->help.friendly_protection
                            ? "ON" : "OFF");
    }
}

bool qol_settings_panel_adjust(qol_settings_t *settings,
                               int row, int dir)
{
    if (!settings || row < 0 || row >= QOL_SETTINGS_PANEL_ROWS)
        return false;
    if (dir < -1) dir = -1;
    if (dir > 1) dir = 1;
    switch (row) {
    case 0:
        settings->accessibility.overlay_text_scale =
            dir < 0 ? 1
            : dir > 0 ? 2
            : settings->accessibility.overlay_text_scale > 1 ? 1 : 2;
        break;
    case 1:
        settings->accessibility.high_contrast_overlays =
            !settings->accessibility.high_contrast_overlays;
        break;
    case 2:
        settings->help.auto_pause = !settings->help.auto_pause;
        break;
    case 3:
        settings->help.autosave_enabled =
            !settings->help.autosave_enabled;
        break;
    case 4:
        settings->accessibility.sticky_buttons =
            !settings->accessibility.sticky_buttons;
        break;
    case 5: {
        static const int steps[] = { 0, 3, 5, 10 };
        int cur = settings->accessibility
                      .message_persistence_seconds;
        int i, idx = 0;
        for (i = 0; i < 4; i++)
            if (steps[i] == cur)
                idx = i;
        idx = (idx + (dir < 0 ? 3 : 1)) % 4;
        settings->accessibility.message_persistence_seconds =
            steps[idx];
        break;
    }
    case 6:
        settings->master_volume += (dir < 0 ? -10 : 10);
        break;
    case 7:
        settings->mute = !settings->mute;
        break;
    default:
        settings->help.friendly_protection =
            !settings->help.friendly_protection;
        break;
    }
    qol_settings_sanitize(settings);
    return true;
}

int qol_settings_panel_row_at(int x, int y)
{
    int row;
    if (x < 8 || x >= 8 + 304 || y < 28)
        return -1;
    row = (y - 28) / 11;
    return row < QOL_SETTINGS_PANEL_ROWS ? row : -1;
}
