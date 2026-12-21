/* QoL items 12-13 regression tests. */
#include <stdio.h>
#include <string.h>
#include <limits.h>

#include "drakkhen/qol_av.h"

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
    qol_graphics_settings_t g;
    qol_sound_settings_t s;
    int x, y, w, h;
    drak_color in = { 100, 50, 200 };
    drak_color out;
    int16_t samples[6] = { 1000, -1000, 30000, -30000, 100, 300 };

    qol_graphics_defaults(&g);
    qol_sound_defaults(&s);
    qol_view_rect(&g, 960, 600, &x, &y, &w, &h);
    check(x == 0 && y == 0 && w == 960 && h == 600,
          "default integer square rect");
    qol_view_rect(&g, 1000, 600, &x, &y, &w, &h);
    check(w == 960 && h == 600 && x == 20 && y == 0,
          "default letterbox centres");
    g.aspect_mode = QOL_ASPECT_INTEGER_4_3;
    qol_view_rect(&g, 960, 720, &x, &y, &w, &h);
    check(w == 960 && h == 720, "integer 4:3 rect");
    g.aspect_mode = QOL_ASPECT_FIT_SQUARE;
    qol_view_rect(&g, 1000, 600, &x, &y, &w, &h);
    check(w == 960 && h == 600, "fit square rect");
    g.aspect_mode = QOL_ASPECT_STRETCH;
    qol_view_rect(&g, 1000, 600, &x, &y, &w, &h);
    check(x == 0 && y == 0 && w == 1000 && h == 600,
          "stretch rect");
    qol_graphics_defaults(&g);
    out = qol_transform_colour(&g, in);
    check(out.r == 100 && out.g == 50 && out.b == 200,
          "default colour identity");
    g.brightness_percent = 150;
    out = qol_transform_colour(&g, in);
    check(out.r == 150 && out.g == 75 && out.b == 255,
          "brightness clamps");
    g.brightness_percent = 100;
    g.colour_vision_mode = QOL_COLOUR_VISION_DEUTAN;
    out = qol_transform_colour(&g, in);
    check(out.r != in.r || out.g != in.g || out.b != in.b,
          "colour-vision transform changes colour");
    check(qol_flash_clamp_channel(&g, false, 0, 255) == 255,
          "flash clamp off identity");
    g.flash_clamp = true;
    g.flash_max_delta = 32;
    check(qol_flash_clamp_channel(&g, false, 0, 255) == 32 &&
              qol_flash_clamp_channel(&g, false, 255, 0) == 223,
          "flash clamp limits both directions");
    /* Convergence: pending until target reached. */
    {
        int v = 0, steps = 0;
        check(qol_flash_clamp_pending(&g, false, 0, 255),
              "stage41 flash pending far from target");
        while (qol_flash_clamp_pending(&g, false, (uint8_t)v, 255) &&
               steps < 20) {
            v = qol_flash_clamp_channel(&g, false, (uint8_t)v, 255);
            steps++;
        }
        v = qol_flash_clamp_channel(&g, false, (uint8_t)v, 255);
        check(v == 255 && steps == 7,
              "stage41 flash converges in 8 steps of 32");
        check(!qol_flash_clamp_pending(&g, false, 255, 255),
              "stage41 flash not pending at target");
    }

    {
        uint8_t fb[DRAK_VIDEO_SIZE];
        drak_color palette[256];
        FILE *f;
        long size;
        memset(fb, 1, sizeof(fb));
        memset(palette, 0, sizeof(palette));
        palette[1].r = 255;
        qol_graphics_defaults(&g);
        (void)remove("qol_av_test.ppm");
        check(qol_write_screenshot_ppm("qol_av_test.ppm", fb,
                                       palette, &g),
              "screenshot writes");
        check(!qol_write_screenshot_ppm("qol_av_test.ppm", fb,
                                        palette, &g),
              "stage41 screenshot never overwrites");
        f = fopen("qol_av_test.ppm", "rb");
        check(f != NULL, "screenshot exists");
        if (f) {
            char header[16] = { 0 };
            check(fread(header, 1, 15, f) == 15 &&
                      strncmp(header, "P6\n320 200\n255\n", 15) == 0,
                  "screenshot PPM header");
            (void)fseek(f, 0, SEEK_END);
            size = ftell(f);
            check(size == 15 + DRAK_VIDEO_SIZE * 3,
                  "screenshot exact size");
            fclose(f);
            (void)remove("qol_av_test.ppm");
        }
    }

    check(qol_sound_volume_127(-1) == -1, "game volume sentinel");
    check(qol_sound_volume_127(0) == 0 &&
              qol_sound_volume_127(50) == 63 &&
              qol_sound_volume_127(100) == 127,
          "percent to 0..127");
    qol_audio_process(samples, 3, 100, false, &s);
    check(samples[0] == 1000 && samples[2] == 30000,
          "default audio identity");
    s.mono = true;
    qol_audio_process(samples, 3, 100, false, &s);
    check(samples[0] == 0 && samples[1] == 0 &&
              samples[4] == 200 && samples[5] == 200,
          "mono averages pairs");
    samples[0] = 30000; samples[1] = -30000;
    s.mono = false;
    s.limiter = true;
    s.limiter_ceiling_percent = 90;
    qol_audio_process(samples, 1, 100, false, &s);
    check(samples[0] > 29490 && samples[0] < 30000 &&
              samples[1] == -samples[0],
          "limiter soft-clips above ceiling");
    samples[0] = 1000; samples[1] = -1000;
    qol_audio_process(samples, 1, 50, false, &s);
    check(samples[0] == 500 && samples[1] == -500,
          "master volume still applies");
    qol_audio_process(samples, 1, 100, true, &s);
    check(samples[0] == 0 && samples[1] == 0, "mute zeroes");

    g.aspect_mode = 99;
    g.brightness_percent = 999;
    qol_graphics_sanitize(&g);
    check(g.aspect_mode == QOL_ASPECT_STRETCH &&
              g.brightness_percent == 150,
          "graphics sanitize clamps");
    s.music_volume_percent = 999;
    qol_sound_sanitize(&s);
    check(s.music_volume_percent == 100, "sound sanitize clamps");

    /* Unsanitised extreme brightness must clamp, not overflow. */
    qol_graphics_defaults(&g);
    g.brightness_percent = INT_MAX;
    out = qol_transform_colour(&g, in);
    check(out.r == 150 && out.g == 75 && out.b == 255,
          "extreme brightness clamped to 150 percent");

    printf("qol_av: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
