/* qol_av.h -- QoL items 12-13: graphics and sound options.
 *
 * Presentation-layer only.  Defaults are pixel/sample
 * identical to Stage 34: integer square-pixel letterbox,
 * nearest filtering, brightness 100%, no flash clamp, no
 * colour-vision transform, master volume only, no mono, no
 * limiter, captions off, and the original F9 full-volume
 * restart quirk preserved.
 */
#ifndef DRAKKHEN_QOL_AV_H
#define DRAKKHEN_QOL_AV_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "drakkhen/platform.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    QOL_ASPECT_INTEGER_SQUARE = 0, /* current behaviour */
    QOL_ASPECT_INTEGER_4_3 = 1,    /* 320x240 logical picture */
    QOL_ASPECT_FIT_SQUARE = 2,     /* fractional 8:5 fit */
    QOL_ASPECT_FIT_4_3 = 3,        /* fractional 4:3 fit */
    QOL_ASPECT_STRETCH = 4         /* fill the window */
} qol_aspect_mode_t;

typedef enum {
    QOL_COLOUR_VISION_OFF = 0,
    QOL_COLOUR_VISION_PROTAN = 1,
    QOL_COLOUR_VISION_DEUTAN = 2,
    QOL_COLOUR_VISION_TRITAN = 3
} qol_colour_vision_mode_t;

typedef struct {
    int aspect_mode;          /* qol_aspect_mode_t */
    bool linear_filter;       /* false = nearest (current) */
    int brightness_percent;   /* 50..150, default 100 */
    bool flash_clamp;
    int flash_max_delta;      /* per channel/present, 1..255 */
    int colour_vision_mode;   /* qol_colour_vision_mode_t */
    bool screenshot_enabled;  /* PrintScreen, default true */
} qol_graphics_settings_t;

typedef struct {
    /* -1 = use the game's own 0..127 volume (current);
     * 0..100 = configured percent, authoritative. */
    int music_volume_percent;
    int sfx_volume_percent;
    bool mono;
    bool limiter;
    int limiter_ceiling_percent; /* 10..100, default 90 */
    bool captions_enabled;
    bool f9_restore_configured_volume;
} qol_sound_settings_t;

void qol_graphics_defaults(qol_graphics_settings_t *out);
void qol_sound_defaults(qol_sound_settings_t *out);
void qol_graphics_sanitize(qol_graphics_settings_t *s);
void qol_sound_sanitize(qol_sound_settings_t *s);

/* Destination rectangle for a window/output size.  The SDL
 * platform uses this for both presentation and mouse mapping,
 * so they cannot disagree.  Invalid sizes yield a 1x1 rect. */
void qol_view_rect(const qol_graphics_settings_t *settings,
                   int window_w, int window_h,
                   int *x, int *y, int *w, int *h);

/* Transform one palette colour for brightness/colour-vision.
 * Default settings return the input unchanged. */
drak_color qol_transform_colour(const qol_graphics_settings_t *settings,
                                drak_color in);

/* Limit one channel's change from the previously presented
 * value.  Disabled settings return target unchanged. */
uint8_t qol_flash_clamp_channel(const qol_graphics_settings_t *settings,
                                bool reduced_flashing,
                                uint8_t previous, uint8_t target);
/* Stage 41: true when one clamp step from previous does not
 * reach target, i.e. the presenter must keep stepping on
 * later presents even if palette/framebuffer stop changing
 * (otherwise the picture never converges to the target). */
bool qol_flash_clamp_pending(const qol_graphics_settings_t *settings,
                             bool reduced_flashing,
                             uint8_t previous, uint8_t target);

/* Write a binary PPM (P6) screenshot.  Palette colours are
 * transformed with the graphics settings; flash clamp is not
 * applied to the file.  Stage 41: the file is created
 * exclusively -- an existing path is never overwritten.
 * Returns false on bad input, existing path, or write failure. */
bool qol_write_screenshot_ppm(const char *path,
                              const uint8_t *framebuffer,
                              const drak_color palette[256],
                              const qol_graphics_settings_t *settings);

/* Convert a configured percent to the game's 0..127 volume.
 * -1 (use game setting) returns -1. */
int qol_sound_volume_127(int percent);

/* Apply master volume/mute, mono, and limiter to interleaved
 * stereo s16 samples in place.  The Stage 34 path (volume
 * 100, unmuted, mono/limiter off) leaves samples untouched.
 * Mono averages each pair before limiting.  The limiter is a
 * transparent ceiling: samples at/below it are unchanged,
 * above it they are soft-clipped toward full scale. */
void qol_audio_process(int16_t *samples, int frames,
                       int master_volume_percent, bool mute,
                       const qol_sound_settings_t *settings);

#ifdef __cplusplus
}
#endif
#endif
