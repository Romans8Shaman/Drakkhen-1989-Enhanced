/* qol_av.c -- see qol_av.h. */
#include "drakkhen/qol_av.h"

#include <stdio.h>
#include <string.h>

static int clamp_int(int v, int lo, int hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

void qol_graphics_defaults(qol_graphics_settings_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->aspect_mode = QOL_ASPECT_INTEGER_SQUARE;
    out->brightness_percent = 100;
    out->flash_max_delta = 32;
    out->screenshot_enabled = true;
}

void qol_sound_defaults(qol_sound_settings_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->music_volume_percent = -1;
    out->sfx_volume_percent = -1;
    out->limiter_ceiling_percent = 90;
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

void qol_graphics_sanitize(qol_graphics_settings_t *s)
{
    if (!s) return;
    normalize_bool(&s->linear_filter);
    normalize_bool(&s->flash_clamp);
    normalize_bool(&s->screenshot_enabled);
    s->aspect_mode = clamp_int(s->aspect_mode, 0, QOL_ASPECT_STRETCH);
    s->brightness_percent = clamp_int(s->brightness_percent, 50, 150);
    s->flash_max_delta = clamp_int(s->flash_max_delta, 1, 255);
    s->colour_vision_mode =
        clamp_int(s->colour_vision_mode, 0, QOL_COLOUR_VISION_TRITAN);
}

void qol_sound_sanitize(qol_sound_settings_t *s)
{
    if (!s) return;
    normalize_bool(&s->mono);
    normalize_bool(&s->limiter);
    normalize_bool(&s->captions_enabled);
    normalize_bool(&s->f9_restore_configured_volume);
    s->music_volume_percent = clamp_int(s->music_volume_percent, -1, 100);
    s->sfx_volume_percent = clamp_int(s->sfx_volume_percent, -1, 100);
    s->limiter_ceiling_percent =
        clamp_int(s->limiter_ceiling_percent, 10, 100);
}

void qol_view_rect(const qol_graphics_settings_t *settings,
                   int window_w, int window_h,
                   int *x, int *y, int *w, int *h)
{
    qol_graphics_settings_t def;
    int logical_h = DRAK_VIDEO_H;
    int vw, vh;
    if (!settings) {
        qol_graphics_defaults(&def);
        settings = &def;
    }
    if (window_w < 1) window_w = 1;
    if (window_h < 1) window_h = 1;
    if (settings->aspect_mode == QOL_ASPECT_INTEGER_4_3 ||
        settings->aspect_mode == QOL_ASPECT_FIT_4_3)
        logical_h = 240;

    if (settings->aspect_mode == QOL_ASPECT_STRETCH) {
        vw = window_w;
        vh = window_h;
    } else if (settings->aspect_mode == QOL_ASPECT_INTEGER_SQUARE ||
               settings->aspect_mode == QOL_ASPECT_INTEGER_4_3) {
        int scale = window_w / DRAK_VIDEO_W;
        if (window_h / logical_h < scale)
            scale = window_h / logical_h;
        if (scale >= 1) {
            vw = DRAK_VIDEO_W * scale;
            vh = logical_h * scale;
        } else if ((int64_t)window_w * logical_h <= (int64_t)window_h * DRAK_VIDEO_W) {
            vw = window_w;
            vh = (int)((int64_t)window_w * logical_h / DRAK_VIDEO_W);
        } else {
            vh = window_h;
            vw = (int)((int64_t)window_h * DRAK_VIDEO_W / logical_h);
        }
    } else if ((int64_t)window_w * logical_h <= (int64_t)window_h * DRAK_VIDEO_W) {
        vw = window_w;
        vh = (int)((int64_t)window_w * logical_h / DRAK_VIDEO_W);
    } else {
        vh = window_h;
        vw = (int)((int64_t)window_h * DRAK_VIDEO_W / logical_h);
    }
    if (vw < 1) vw = 1;
    if (vh < 1) vh = 1;
    if (x) *x = (window_w - vw) / 2;
    if (y) *y = (window_h - vh) / 2;
    if (w) *w = vw;
    if (h) *h = vh;
}

static uint8_t scale_channel(int v, int percent)
{
    /* Clamp to the documented brightness range here as well as
     * in sanitize: an unsanitised percent near INT_MAX overflowed
     * the multiplication below. */
    percent = clamp_int(percent, 50, 150);
    v = v * percent / 100;
    return (uint8_t)clamp_int(v, 0, 255);
}

drak_color qol_transform_colour(const qol_graphics_settings_t *settings,
                                drak_color in)
{
    qol_graphics_settings_t def;
    int r, g, b;
    drak_color out;
    if (!settings) {
        qol_graphics_defaults(&def);
        settings = &def;
    }
    r = in.r; g = in.g; b = in.b;
    /* Colour-vision friendly remaps: keep luminance and move
     * the confusable channel difference into a channel the
     * viewer can distinguish.  These are presentation aids,
     * not a claim of exact perceptual simulation. */
    switch (settings->colour_vision_mode) {
    case QOL_COLOUR_VISION_PROTAN:
        r = (in.r * 60 + in.g * 40) / 100;
        g = (in.r * 30 + in.g * 70) / 100;
        b = clamp_int(in.b + (in.r - in.g) / 3, 0, 255);
        break;
    case QOL_COLOUR_VISION_DEUTAN:
        r = (in.r * 70 + in.g * 30) / 100;
        g = (in.r * 40 + in.g * 60) / 100;
        b = clamp_int(in.b + (in.g - in.r) / 3, 0, 255);
        break;
    case QOL_COLOUR_VISION_TRITAN:
        r = clamp_int(in.r + (in.b - in.g) / 3, 0, 255);
        g = (in.g * 70 + in.b * 30) / 100;
        b = (in.g * 40 + in.b * 60) / 100;
        break;
    default:
        break;
    }
    out.r = scale_channel(r, settings->brightness_percent);
    out.g = scale_channel(g, settings->brightness_percent);
    out.b = scale_channel(b, settings->brightness_percent);
    return out;
}

uint8_t qol_flash_clamp_channel(const qol_graphics_settings_t *settings,
                                bool reduced_flashing,
                                uint8_t previous, uint8_t target)
{
    int delta, max_delta;
    if (!settings || (!settings->flash_clamp && !reduced_flashing))
        return target;
    max_delta = clamp_int(settings->flash_max_delta, 1, 255);
    delta = (int)target - (int)previous;
    if (delta > max_delta) delta = max_delta;
    if (delta < -max_delta) delta = -max_delta;
    return (uint8_t)((int)previous + delta);
}

bool qol_flash_clamp_pending(const qol_graphics_settings_t *settings,
                             bool reduced_flashing,
                             uint8_t previous, uint8_t target)
{
    return qol_flash_clamp_channel(settings, reduced_flashing,
                                   previous, target) != target;
}

bool qol_write_screenshot_ppm(const char *path,
                              const uint8_t *framebuffer,
                              const drak_color palette[256],
                              const qol_graphics_settings_t *settings)
{
    FILE *f;
    int i;
    bool ok;
    if (!path || !path[0] || !framebuffer || !palette)
        return false;
    f = drak_fopen_utf8(path, "wbx"); /* exclusive: never overwrite */
    if (!f) return false;
    ok = fprintf(f, "P6\n%d %d\n255\n", DRAK_VIDEO_W, DRAK_VIDEO_H) >= 0;
    for (i = 0; ok && i < DRAK_VIDEO_SIZE; i++) {
        drak_color c = qol_transform_colour(settings,
                                            palette[framebuffer[i]]);
        unsigned char rgb[3];
        rgb[0] = c.r; rgb[1] = c.g; rgb[2] = c.b;
        ok = fwrite(rgb, 1, 3, f) == 3;
    }
    if (fclose(f) != 0) ok = false;
    if (!ok) (void)drak_remove_utf8(path);
    return ok;
}

int qol_sound_volume_127(int percent)
{
    if (percent < 0) return -1;
    percent = clamp_int(percent, 0, 100);
    return percent * 127 / 100;
}

static int16_t limit_sample(int v, int ceiling)
{
    int sign = v < 0 ? -1 : 1;
    int a = v < 0 ? -v : v;
    int headroom;
    if (a <= ceiling) return (int16_t)v;
    headroom = 32767 - ceiling;
    if (headroom <= 0) return (int16_t)(sign * 32767);
    /* Soft knee: excess is compressed into the headroom. */
    a = ceiling + (a - ceiling) * headroom /
                      (headroom + (a - ceiling));
    if (a > 32767) a = 32767;
    return (int16_t)(sign * a);
}

void qol_audio_process(int16_t *samples, int frames,
                       int master_volume_percent, bool mute,
                       const qol_sound_settings_t *settings)
{
    qol_sound_settings_t def;
    int volume, i, ceiling;
    if (!samples || frames <= 0) return;
    if (!settings) {
        qol_sound_defaults(&def);
        settings = &def;
    }
    volume = mute ? 0 : clamp_int(master_volume_percent, 0, 100);
    if (volume == 100 && !settings->mono && !settings->limiter)
        return;
    ceiling = 32767 * clamp_int(settings->limiter_ceiling_percent,
                                10, 100) / 100;
    for (i = 0; i < frames; i++) {
        size_t idx = (size_t)i * 2u;
        int l = samples[idx];
        int r = samples[idx + 1];
        if (settings->mono) {
            int m = (l + r) / 2;
            l = m; r = m;
        }
        l = l * volume / 100;
        r = r * volume / 100;
        if (settings->limiter) {
            l = limit_sample(l, ceiling);
            r = limit_sample(r, ceiling);
        }
        samples[idx] = (int16_t)clamp_int(l, -32768, 32767);
        samples[idx + 1] = (int16_t)clamp_int(r, -32768, 32767);
    }
}
