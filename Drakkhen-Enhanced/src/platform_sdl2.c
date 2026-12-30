/* platform_sdl2.c -- SDL2 implementation of the platform interface.
 *
 * Video: the game draws into a 320x200 indexed framebuffer; on present
 * it is converted through the palette into a streaming RGBA texture.
 * The conversion (64k pixels) is trivial work and keeps the code
 * renderer-independent -- palettised textures are not supported by every
 * SDL2 renderer, and the dummy video driver used for headless testing
 * only offers a software renderer.
 */

#include "drakkhen/platform.h"
#include "drakkhen/qol_pause.h"
#include "drakkhen/qol_settings.h"
#include "drakkhen/script_input.h"

#include <SDL.h>
#include <stdlib.h>
#include <string.h>

#include "sound_engine.h"

static SDL_Window *g_window;
static SDL_Renderer *g_renderer;
static SDL_Texture *g_texture;
static SDL_Joystick *g_joystick; /* first stick, if any */
static bool g_joy_calibrated;
static drak_joystick_calibration_t g_joy_cal;
static SDL_JoystickID g_joy_cal_owner = -1; /* calibrated instance,
    -1 = set with no stick open (adopt first stick) */
static SDL_GameController *g_controller; /* QoL opt-in mapping */
static bool g_qol_persist; /* interactive run: save cfg on shutdown */
static bool g_qol_scale_saved; /* cfg named a window scale */
static qol_pointer_state_t g_pointer; /* QoL pointer speed */
static uint8_t g_framebuffer[DRAK_VIDEO_SIZE];
static drak_color g_palette[256];
static uint32_t g_rgba[DRAK_VIDEO_SIZE];
/* Last uploaded frame: the game presents ~2.3-2.5
 * times per dispatch, often with identical pixels (the original
 * re-copied to VGA memory each time; the port's conversion +
 * texture upload is pure overhead then).  When framebuffer and
 * palette both match the last upload, drak_present skips the
 * conversion/upload and only re-clears/copies/presents, so a
 * resize, fullscreen toggle or expose still redraws the
 * letterbox from the resident texture.  Invalidated on
 * init/shutdown (new texture). */
static uint8_t g_presented_fb[DRAK_VIDEO_SIZE];
static drak_color g_presented_palette[256];
static uint32_t g_palette_rgba[256];
static drak_color g_presented_transformed[256];
static qol_graphics_settings_t g_presented_graphics;
static bool g_presented_reduced_flashing;
static bool g_presented_valid;
static bool g_presented_flash_pending; /* Clamp has
    not converged; keep stepping even on identical frames */
static int g_mouse_x, g_mouse_y;
static uint32_t g_mouse_buttons;
/* Keys currently held, by drak_key code, as delivered to the game.
 * Tracked so a focus loss can synthesise the matching KEY_UP /
 * mouse-button-up events: the OS may never deliver the real
 * releases (Alt-Tab while holding Space or a mouse button), and a
 * level-based consumer would otherwise see the input held forever
 *.  The synthetic releases queue here and are returned
 * by drak_poll_event() before any newer SDL event. */
#define DK_HELD_KEY_MAX 512
static bool g_held_keys[DK_HELD_KEY_MAX];
/* Sized for the worst case release_all_input can queue:
 * every held key plus the three mouse buttons.  The old
 * 128 dropped releases silently once more than 128
 * inputs were held (the held-key table has 512 slots
 * and scripted input can fill it), leaving consumers
 * believing those inputs were still down. */
#define DK_SYNTH_QUEUE_LEN (DK_HELD_KEY_MAX + 3)
static drak_event g_synth_queue[DK_SYNTH_QUEUE_LEN];
static int g_synth_head, g_synth_count;

/* ---- key mapping: SDL scancode + keysym -> drak_key ----
 *  (AZERTY): letters come from the layout-dependent
 * keysym (the label the user pressed: A on AZERTY is 'a', not
 * the 'q' its US-QWERTY-named scancode used to produce);
 * digits/punctuation/specials stay positional (see
 * drak_key_from_label in platform.h). */

static int map_key_positional(SDL_Scancode sc) {
    switch (sc) {
    case SDL_SCANCODE_ESCAPE:    return DRAK_KEY_ESCAPE;
    case SDL_SCANCODE_RETURN:    return DRAK_KEY_RETURN;
    case SDL_SCANCODE_TAB:       return DRAK_KEY_TAB;
    case SDL_SCANCODE_BACKSPACE: return DRAK_KEY_BACKSPACE;
    case SDL_SCANCODE_SPACE:     return DRAK_KEY_SPACE;
    case SDL_SCANCODE_UP:        return DRAK_KEY_UP;
    case SDL_SCANCODE_DOWN:      return DRAK_KEY_DOWN;
    case SDL_SCANCODE_LEFT:      return DRAK_KEY_LEFT;
    case SDL_SCANCODE_RIGHT:     return DRAK_KEY_RIGHT;
    case SDL_SCANCODE_HOME:      return DRAK_KEY_HOME;
    case SDL_SCANCODE_END:       return DRAK_KEY_END;
    case SDL_SCANCODE_PAGEUP:    return DRAK_KEY_PAGEUP;
    case SDL_SCANCODE_PAGEDOWN:  return DRAK_KEY_PAGEDOWN;
    case SDL_SCANCODE_INSERT:    return DRAK_KEY_INSERT;
    case SDL_SCANCODE_DELETE:    return DRAK_KEY_DELETE;
    case SDL_SCANCODE_F1:        return DRAK_KEY_F1;
    case SDL_SCANCODE_F2:        return DRAK_KEY_F2;
    case SDL_SCANCODE_F3:        return DRAK_KEY_F3;
    case SDL_SCANCODE_F4:        return DRAK_KEY_F4;
    case SDL_SCANCODE_F5:        return DRAK_KEY_F5;
    case SDL_SCANCODE_F6:        return DRAK_KEY_F6;
    case SDL_SCANCODE_F7:        return DRAK_KEY_F7;
    case SDL_SCANCODE_F8:        return DRAK_KEY_F8;
    case SDL_SCANCODE_F9:        return DRAK_KEY_F9;
    case SDL_SCANCODE_F10:       return DRAK_KEY_F10;
    case SDL_SCANCODE_F11:       return DRAK_KEY_F11;
    case SDL_SCANCODE_F12:       return DRAK_KEY_F12;
    case SDL_SCANCODE_LSHIFT:    return DRAK_KEY_LSHIFT;
    case SDL_SCANCODE_RSHIFT:    return DRAK_KEY_RSHIFT;
    case SDL_SCANCODE_LCTRL:     return DRAK_KEY_LCTRL;
    case SDL_SCANCODE_RCTRL:     return DRAK_KEY_RCTRL;
    case SDL_SCANCODE_LALT:      return DRAK_KEY_LALT;
    case SDL_SCANCODE_RALT:      return DRAK_KEY_RALT;
    case SDL_SCANCODE_PRINTSCREEN: return DRAK_KEY_PRINTSCREEN;
    /* Keypad Enter is Return, and '-' / '.' are name-entry
     * characters in the creator (its AZERTY table holds both);
     * These used to map to DRAK_KEY_NONE, so the keypad
     * and the '-' / '.' keys did nothing at all. */
    case SDL_SCANCODE_KP_ENTER:  return DRAK_KEY_RETURN;
    case SDL_SCANCODE_MINUS:
    case SDL_SCANCODE_KP_MINUS:  return '-';
    case SDL_SCANCODE_PERIOD:
    case SDL_SCANCODE_KP_PERIOD: return '.';
    default: break;
    }
    /* Letters and digits: scancodes are laid out in ASCII order for
     * A-Z and 0-9, so map them to their ASCII codes.  The keypad
     * digits map to the same codes as the digit row. */
    if (sc >= SDL_SCANCODE_A && sc <= SDL_SCANCODE_Z)
        return 'a' + (sc - SDL_SCANCODE_A);
    if (sc >= SDL_SCANCODE_1 && sc <= SDL_SCANCODE_9)
        return '1' + (sc - SDL_SCANCODE_1);
    if (sc == SDL_SCANCODE_0)
        return '0';
    if (sc >= SDL_SCANCODE_KP_1 && sc <= SDL_SCANCODE_KP_9)
        return '1' + (sc - SDL_SCANCODE_KP_1);
    if (sc == SDL_SCANCODE_KP_0)
        return '0';
    return DRAK_KEY_NONE;
}
static int map_key(SDL_Scancode sc, SDL_Keycode sym) {
    return drak_key_from_label((int)sym, map_key_positional(sc));
}

/* ---- lifecycle ---- */

static int g_headless;
/* The dummy-driver hints this file set for a headless run.
 * They must be reset when headless is turned off again:
 * SDL hints outlive SDL_Quit, so a later interactive init
 * (or a standalone sound init) in the same process used to
 * keep opening the dummy video/audio drivers -- an invisible
 * window and silence.  Only hints set here are reset; an
 * explicit SDL_VIDEODRIVER/SDL_AUDIODRIVER in the environment
 * was never overridden and is left alone. */
static bool g_headless_video_hint;
static bool g_headless_audio_hint;
/* SDL subsystems this platform instance initialised, so a
 * failed init (and shutdown) quits exactly those instead of
 * SDL_Quit, which also tore down a standalone sound engine's
 * audio subsystem/device while its state stayed live. */
static Uint32 g_platform_subsystems;

static void reset_headless_hints(void)
{
#if SDL_VERSION_ATLEAST(2, 24, 0)
    if (g_headless_video_hint)
        SDL_ResetHint(SDL_HINT_VIDEODRIVER);
    if (g_headless_audio_hint)
        SDL_ResetHint(SDL_HINT_AUDIODRIVER);
#endif
    g_headless_video_hint = false;
    g_headless_audio_hint = false;
}

void drak_platform_set_headless(int headless) {
    g_headless = headless != 0;
    if (!g_headless)
        reset_headless_hints();
}

int drak_platform_init(const char *title, int scale) {
    /* A second init without shutdown leaked the
     * window/renderer/texture/joystick and unbalanced SDL's
     * init refcount (one shutdown for two inits).  Re-init
     * now shuts the previous instance down first, matching
     * the stub's reset-on-init. */
    if (g_window)
        drak_platform_shutdown();

    /* QoL settings (items 0+8): interactive runs load the cfg
     * file; headless runs never touch it, so scripted behaviour
     * is unchanged.  Defaults reproduce the previous behaviour
     * exactly (window_scale 0 keeps the caller's scale). */
    g_qol_persist = false;
    g_qol_scale_saved = false;
    qol_pointer_reset(&g_pointer);
    if (g_headless) {
        /* Reset settings like stub; stale cfg must not
         * leak into deterministic headless runs. */
        qol_settings_t defaults;
        qol_settings_defaults(&defaults);
        qol_settings_set_current(&defaults);
    }
    if (!g_headless) {
        qol_settings_t settings;
        (void)qol_settings_load(NULL, &settings);
        qol_settings_set_current(&settings);
        g_qol_persist = true;
        if (settings.window_scale > 0) {
            scale = settings.window_scale;
            g_qol_scale_saved = true;
        }
    }
    if (scale < 1)
        scale = 1;
    if (scale > 8)
        scale = 8; /* Overflow/off-screen guard */
    /* No input state may survive from a previous init/shutdown
     * cycle (mouse buttons and position used to). */
    g_mouse_x = g_mouse_y = 0;
    g_mouse_buttons = 0;
    memset(g_held_keys, 0, sizeof(g_held_keys));
    g_synth_head = g_synth_count = 0;

    if (!g_headless)
        reset_headless_hints();
    if (g_headless) {
        /* Headless run: dummy drivers, so no display
         * or audio device is needed.  An explicit environment
         * setting wins over the hint. */
        if (!getenv("SDL_VIDEODRIVER")) {
            SDL_SetHint(SDL_HINT_VIDEODRIVER, "dummy");
            g_headless_video_hint = true;
        }
        if (!getenv("SDL_AUDIODRIVER")) {
            SDL_SetHint(SDL_HINT_AUDIODRIVER, "dummy");
            g_headless_audio_hint = true;
        }
    }
    /* AUDIO is deliberately not initialised here --
     * drak_sound_init brings it up separately, so a bogus/absent
     * audio driver degrades to silence instead of killing the game. */
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER) != 0) {
        SDL_Log("SDL_Init failed: %s", SDL_GetError());
        return -1;
    }
    g_platform_subsystems = SDL_INIT_VIDEO | SDL_INIT_TIMER;
    /* Joystick is optional: a missing game-port
     * equivalent must never block startup -- the original ran
     * keyboard/mouse-only until calibration succeeded.  Open
     * the first stick now; hotplug is handled in poll. */
    if (SDL_InitSubSystem(SDL_INIT_JOYSTICK) == 0) {
        g_platform_subsystems |= SDL_INIT_JOYSTICK;
        if (SDL_NumJoysticks() > 0)
            g_joystick = SDL_JoystickOpen(0);
    }
    /* QoL gamepad mapping: only when opted in, open the first
     * recognised controller; poll falls back to the joystick
     * mapping layer when none is present. */
    if (qol_settings_current()->controls.gamepad_use_controller &&
        SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER) == 0) {
        g_platform_subsystems |= SDL_INIT_GAMECONTROLLER;
        int i;
        for (i = 0; i < SDL_NumJoysticks(); i++) {
            if (SDL_IsGameController(i)) {
                g_controller = SDL_GameControllerOpen(i);
                break;
            }
        }
    }

    /* Resizable: the framebuffer is presented
     * letterboxed at an integer scale (see view_rect), so any
     * window size -- or fullscreen via F11 / Alt+Enter -- keeps
     * square pixels and the mouse mapping stays exact.  Before
     * this the window was fixed at scale x 320x200 with no
     * fullscreen at all. */
    /* Default window size fits the display (largest integer
     * scale that fits the usable area) unless the saved
     * settings name a scale; headless keeps the requested
     * scale exactly. */
    if (!g_headless && !g_qol_scale_saved) {
        SDL_Rect usable;
        int frame_h =
            (qol_settings_current()->graphics.aspect_mode ==
                 QOL_ASPECT_INTEGER_4_3 ||
             qol_settings_current()->graphics.aspect_mode ==
                 QOL_ASPECT_FIT_4_3)
                ? 240
                : DRAK_VIDEO_H;
        if (SDL_GetDisplayUsableBounds(0, &usable) == 0)
            scale = drak_default_window_scale(
                scale, usable.w, usable.h, frame_h);
    }
    g_window = SDL_CreateWindow(
        title ? title : "Drakkhen",
        SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
        DRAK_VIDEO_W * scale,
        ((qol_settings_current()->graphics.aspect_mode ==
              QOL_ASPECT_INTEGER_4_3 ||
          qol_settings_current()->graphics.aspect_mode ==
              QOL_ASPECT_FIT_4_3)
             ? 240
             : DRAK_VIDEO_H) * scale,
        SDL_WINDOW_SHOWN | SDL_WINDOW_RESIZABLE |
            SDL_WINDOW_ALLOW_HIGHDPI); 
    if (!g_window) {
        SDL_Log("SDL_CreateWindow failed: %s", SDL_GetError());
        if (g_controller) { /* QoL twin */
            SDL_GameControllerClose(g_controller);
            g_controller = NULL;
        }
        if (g_joystick) {
            SDL_JoystickClose(g_joystick);
            g_joystick = NULL;
        }
        SDL_QuitSubSystem(g_platform_subsystems);
        g_platform_subsystems = 0;
        return -1;
    }
    SDL_SetWindowMinimumSize(g_window, DRAK_VIDEO_W, DRAK_VIDEO_H);
    /* Ask for keyboard focus: a window created after
     * console/menu interaction (the launcher's second
     * launch) can be visible but unfocused under
     * Windows foreground rules, so keys went to the
     * console.  Harmless if the OS denies it. */
    if (!g_headless) {
        SDL_RaiseWindow(g_window);
        SDL_SetWindowInputFocus(g_window);
    }
    if (!g_headless && qol_settings_current()->fullscreen)
        SDL_SetWindowFullscreen(g_window,
                                SDL_WINDOW_FULLSCREEN_DESKTOP);

    /* Prefer accelerated rendering; fall back to software (the dummy
     * video driver only offers software). */
    g_renderer = SDL_CreateRenderer(g_window, -1, SDL_RENDERER_ACCELERATED);
    if (!g_renderer)
        g_renderer = SDL_CreateRenderer(g_window, -1, SDL_RENDERER_SOFTWARE);
    if (!g_renderer) {
        SDL_Log("SDL_CreateRenderer failed: %s", SDL_GetError());
        SDL_DestroyWindow(g_window);
        g_window = NULL;
        if (g_controller) { /* QoL twin */
            SDL_GameControllerClose(g_controller);
            g_controller = NULL;
        }
        if (g_joystick) {
            SDL_JoystickClose(g_joystick);
            g_joystick = NULL;
        }
        SDL_QuitSubSystem(g_platform_subsystems);
        g_platform_subsystems = 0;
        return -1;
    }
    /* QoL graphics: nearest by default (crisp 320x200 pixels);
     * linear only when configured. */
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY,
                qol_settings_current()->graphics.linear_filter
                    ? "linear"
                    : "nearest");

    /* RGBA8888 (not RGBA32, which is ABGR8888 on little-endian
     * hosts) to match the R<<24|G<<16|B<<8|A packing in
     * drak_present.  Portability audit. */
    g_texture = SDL_CreateTexture(
        g_renderer, SDL_PIXELFORMAT_RGBA8888, SDL_TEXTUREACCESS_STREAMING,
        DRAK_VIDEO_W, DRAK_VIDEO_H);
#if SDL_VERSION_ATLEAST(2, 0, 12)
    if (g_texture)
        (void)SDL_SetTextureScaleMode(
            g_texture,
            qol_settings_current()->graphics.linear_filter
                ? SDL_ScaleModeLinear
                : SDL_ScaleModeNearest);
#endif
    if (!g_texture) {
        SDL_Log("SDL_CreateTexture failed: %s", SDL_GetError());
        SDL_DestroyRenderer(g_renderer);
        g_renderer = NULL;
        SDL_DestroyWindow(g_window);
        g_window = NULL;
        if (g_controller) { /* QoL twin */
            SDL_GameControllerClose(g_controller);
            g_controller = NULL;
        }
        if (g_joystick) {
            SDL_JoystickClose(g_joystick);
            g_joystick = NULL;
        }
        SDL_QuitSubSystem(g_platform_subsystems);
        g_platform_subsystems = 0;
        return -1;
    }

    /* Default palette: index 0 black, the rest a grey ramp, until the
     * game loads GAME.7AL. */
    memset(g_framebuffer, 0, sizeof(g_framebuffer));
    for (int i = 0; i < 256; i++) {
        g_palette[i].r = g_palette[i].g = g_palette[i].b = (uint8_t)i;
    }
    g_palette[0].r = g_palette[0].g = g_palette[0].b = 0;
    drak_overlay_pin_palette(g_palette);
    g_presented_valid = false; /* new texture holds nothing yet */
    /* Hide the OS cursor inside the game window: the game
     * and the creator both draw their own pointer arrow, so
     * the OS arrow on top of it showed as a double cursor.
     * SDL restores the OS cursor outside the window, and
     * shutdown re-enables it.  Mouse motion/buttons are
     * unaffected. */
    SDL_ShowCursor(SDL_DISABLE);
    g_presented_flash_pending = false;
    return 0;
}

void drak_platform_shutdown(void) {
    SDL_ShowCursor(SDL_ENABLE); /* undo the init hide */
    /* QoL: persist interactive settings, capturing the live
     * fullscreen state and window scale first. */
    if (g_qol_persist && g_window) {
        qol_settings_t settings = *qol_settings_current();
        Uint32 flags = SDL_GetWindowFlags(g_window);
        settings.fullscreen =
            (flags & SDL_WINDOW_FULLSCREEN) != 0;
        if (!settings.fullscreen) {
            int w = 0, h = 0, sx, sy;
            SDL_GetWindowSize(g_window, &w, &h);
            sx = w / DRAK_VIDEO_W;
            sy = h / DRAK_VIDEO_H;
            settings.window_scale = sx < sy ? sx : sy;
            if (settings.window_scale < 1)
                settings.window_scale = 1;
        }
        qol_settings_set_current(&settings);
        (void)qol_settings_save(NULL, &settings);
    }
    g_qol_persist = false;
    if (g_controller) {
        SDL_GameControllerClose(g_controller);
        g_controller = NULL;
    }
    if (g_joystick) {
        SDL_JoystickClose(g_joystick);
        g_joystick = NULL;
    }
    /* Calibration itself survives shutdown (the launcher
     * calibrates, shuts down, and the game re-inits), but the
     * calibrated stick's instance id does not: it names one
     * connection, and the reopened stick may carry a different
     * id, which made get_calibration reject the calibration
     * the launcher had just stored.  Forget the owner so the
     * first stick of the next init adopts it, as a calibration
     * stored with no stick open already does.  A removal
     * during a run still clears the calibration. */
    g_joy_cal_owner = -1;
    g_mouse_buttons = 0;
    memset(g_held_keys, 0, sizeof(g_held_keys));
    g_synth_head = g_synth_count = 0;
    g_presented_valid = false;
    g_presented_flash_pending = false;
    drak_sound_shutdown(); /* idempotent; closes the audio device first */
    if (g_texture) {
        SDL_DestroyTexture(g_texture);
        g_texture = NULL;
    }
    if (g_renderer) {
        SDL_DestroyRenderer(g_renderer);
        g_renderer = NULL;
    }
    if (g_window) {
        SDL_DestroyWindow(g_window);
        g_window = NULL;
    }
    if (g_platform_subsystems) {
        SDL_QuitSubSystem(g_platform_subsystems);
        g_platform_subsystems = 0;
    }
}

const char *drak_platform_name(void) {
    return "SDL2";
}

/* ---- video ---- */

uint8_t *drak_framebuffer(void) {
    return g_framebuffer;
}

void drak_set_palette(const drak_color *colors, int first, int count) {
    if (!colors || count <= 0 || first >= 256)
        return; 
    if (first < 0) {
        /* A first far below zero made the pointer
         * adjustment itself overflow before the count check
         * could reject the call. */
        if (first < -count)
            return;
        count += first;
        colors -= first;
        first = 0;
    }
    if (count > 256 - first)
        count = 256 - first; /* No overflow */
    if (count <= 0)
        return;
    memcpy(&g_palette[first], colors, (size_t)count * sizeof(drak_color));
    /* Reserved overlay entries are platform-owned: a game
     * palette install / night fade / sky cycle must not
     * move panel, label or pointer colours. */
    drak_overlay_pin_palette(g_palette);
}

void drak_get_palette(drak_color *colors, int first, int count) {
    if (!colors || count <= 0 || first >= 256)
        return; 
    if (first < 0) {
        /* A first far below zero made the pointer
         * adjustment itself overflow before the count check
         * could reject the call. */
        if (first < -count)
            return;
        count += first;
        colors -= first;
        first = 0;
    }
    if (count > 256 - first)
        count = 256 - first; /* No overflow */
    if (count <= 0)
        return;
    memcpy(colors, &g_palette[first], (size_t)count * sizeof(drak_color));
}

/* The letterboxed view rectangle for a w x h area: the largest
 * integer scale that fits (crisp square pixels), centred; below
 * 320x200 a fractional fit instead.  Used for both the present
 * destination (renderer output pixels) and the mouse mapping
 * (window coordinates), so the two can never disagree about where
 * the picture is. */
static void view_rect(int w, int h, int *vx, int *vy, int *vw, int *vh) {
    qol_view_rect(&qol_settings_current()->graphics, w, h,
                  vx, vy, vw, vh);
}

void drak_present(void) {
    if (g_headless)
        return; /* framebuffer/palette state is maintained; only
                 * the window blit is skipped (software
                 * rendering every interior-loop iteration made
                 * headless runs crawl) */
    if (!g_renderer || !g_texture)
        return;
    {
        const qol_settings_t *settings = qol_settings_current();
        bool graphics_changed =
            !g_presented_valid ||
            memcmp(&g_presented_graphics, &settings->graphics,
                   sizeof(settings->graphics)) != 0 ||
            g_presented_reduced_flashing !=
                settings->accessibility.reduced_flashing;
        if (!g_presented_valid || graphics_changed ||
            g_presented_flash_pending ||
            memcmp(g_presented_palette, g_palette,
                   sizeof(g_palette)) != 0 ||
            memcmp(g_presented_fb, g_framebuffer,
                   DRAK_VIDEO_SIZE) != 0) {
        /* Palette -> RGBA table, rebuilt only on a palette or
         * graphics-settings change.  Brightness/colour-vision
         * transform first; flash clamp then limits the step
         * from the previously presented transformed palette. */
        if (!g_presented_valid || graphics_changed ||
            g_presented_flash_pending ||
            memcmp(g_presented_palette, g_palette,
                   sizeof(g_palette)) != 0) {
            bool flash_pending = false;
            for (int i = 0; i < 256; i++) {
                drak_color target = qol_transform_colour(
                    &settings->graphics, g_palette[i]);
                drak_color c = target;
                if (g_presented_valid) {
                    c.r = qol_flash_clamp_channel(
                        &settings->graphics,
                        settings->accessibility.reduced_flashing,
                        g_presented_transformed[i].r, c.r);
                    c.g = qol_flash_clamp_channel(
                        &settings->graphics,
                        settings->accessibility.reduced_flashing,
                        g_presented_transformed[i].g, c.g);
                    c.b = qol_flash_clamp_channel(
                        &settings->graphics,
                        settings->accessibility.reduced_flashing,
                        g_presented_transformed[i].b, c.b);
                    if (c.r != target.r || c.g != target.g ||
                        c.b != target.b)
                        flash_pending = true;
                }
                g_presented_transformed[i] = c;
                /* SDL_PIXELFORMAT_RGBA8888: R top byte, A bottom. */
                g_palette_rgba[i] = ((uint32_t)c.r << 24) |
                                    ((uint32_t)c.g << 16) |
                                    ((uint32_t)c.b << 8) |
                                    0xFFu;
            }
            g_presented_graphics = settings->graphics;
            g_presented_reduced_flashing =
                settings->accessibility.reduced_flashing;
            g_presented_flash_pending = flash_pending;
        }
        for (int i = 0; i < DRAK_VIDEO_SIZE; i++)
            g_rgba[i] = g_palette_rgba[g_framebuffer[i]];
        /* Only cache as presented when the upload
         * actually succeeded; a failed update used to mark
         * the stale texture current until the frame changed. */
        if (SDL_UpdateTexture(g_texture, NULL, g_rgba,
                              DRAK_VIDEO_W *
                                  (int)sizeof(uint32_t)) == 0) {
            memcpy(g_presented_fb, g_framebuffer,
                   DRAK_VIDEO_SIZE);
            memcpy(g_presented_palette, g_palette,
                   sizeof(g_palette));
            g_presented_valid = true;
        } else {
            g_presented_valid = false;
        }
        }
    }
    /* Black bars around the letterboxed integer-scaled picture.
     * No PRESENTVSYNC, deliberately: frame pacing is the
     * game's 70.086 Hz retrace grid (dk_wait_retrace, now
     * microsecond-precise), and a vsync-blocked present on a
     * 60 Hz display would pace every game loop at 60 Hz --
     * the whole game ~14% slow, travel and turning included.
     * The cost of no vsync is judder/tearing when 70 Hz
     * frames meet a 60 Hz panel (a beat every ~0.1 s); the
     * cost of vsync is wrong game speed.  Decoupling logic
     * from presentation (render latest state at display rate)
     * is the real fix and is a larger change than pacing. */
    SDL_SetRenderDrawColor(g_renderer, 0, 0, 0, 255);
    SDL_RenderClear(g_renderer);
    {
        int ow = 0, oh = 0;
        SDL_Rect dst;
        SDL_GetRendererOutputSize(g_renderer, &ow, &oh);
        if (ow > 0 && oh > 0) {
            view_rect(ow, oh, &dst.x, &dst.y, &dst.w, &dst.h);
            SDL_RenderCopy(g_renderer, g_texture, NULL, &dst);
        }
    }
    SDL_RenderPresent(g_renderer);
}

/* ---- input ---- */

static void to_framebuffer_coords(int wx, int wy, int *fx, int *fy) {
    int w = 0, h = 0, ow = 0, oh = 0, vx, vy, vw, vh;
    SDL_GetWindowSize(g_window, &w, &h);
    /*  (HiDPI): mouse events are in window coordinates
     * but the picture is presented in renderer-output pixels.
     * Map through the presented view rectangle (output pixels),
     * converting the mouse position first; at fractional
     * display scales the window-sized rectangle quantises to a
     * different letterbox and the pointer landed offset from
     * the picture.  Positions in the black bars (or outside
     * the window, during a captured drag) clamp to the nearest
     * framebuffer edge. */
    if (g_renderer)
        SDL_GetRendererOutputSize(g_renderer, &ow, &oh);
    if (ow <= 0 || oh <= 0) {
        ow = w;
        oh = h;
    }
    view_rect(ow, oh, &vx, &vy, &vw, &vh);
    drak_mouse_to_framebuffer(wx, wy, w, h, ow, oh, vx, vy, vw, vh,
                              fx, fy);
}

static void synth_push(const drak_event *ev) {
    if (g_synth_count >= DK_SYNTH_QUEUE_LEN)
        return; /* state is cleared regardless; never block */
    g_synth_queue[(g_synth_head + g_synth_count) % DK_SYNTH_QUEUE_LEN] =
        *ev;
    g_synth_count++;
}

/* Focus lost / minimised: queue a release for everything the game
 * currently believes is held, then clear the held state.  If SDL
 * also delivers its own KEY_UPs afterwards they are harmless
 * duplicates (consumers clear state that is already clear). */
static void release_all_input(void) {
    int key, button;
    for (key = 0; key < DK_HELD_KEY_MAX; key++) {
        if (g_held_keys[key]) {
            drak_event ev;
            memset(&ev, 0, sizeof(ev));
            ev.type = DRAK_EVENT_KEY_UP;
            ev.key = key;
            synth_push(&ev);
            g_held_keys[key] = false;
        }
    }
    for (button = 1; button <= 3; button++) {
        if (g_mouse_buttons & (1u << (button - 1))) {
            drak_event ev;
            memset(&ev, 0, sizeof(ev));
            ev.type = DRAK_EVENT_MOUSE_BUTTON;
            ev.mouse_x = g_mouse_x;
            ev.mouse_y = g_mouse_y;
            ev.mouse_button = button;
            ev.mouse_pressed = false;
            synth_push(&ev);
        }
    }
    g_mouse_buttons = 0;
}

/* F11 / Alt+Enter: borderless fullscreen at the desktop
 * resolution (the letterbox keeps the aspect and integer scale).
 * Consumed by the platform; the game never sees the key.  A no-op
 * headless, where there is no real display to take over. */
static void toggle_fullscreen(void) {
    Uint32 flags;
    if (g_headless || !g_window)
        return;
    flags = SDL_GetWindowFlags(g_window);
    SDL_SetWindowFullscreen(
        g_window,
        (flags & SDL_WINDOW_FULLSCREEN) ? 0
                                        : SDL_WINDOW_FULLSCREEN_DESKTOP);
}

/* Scripted events update the same held-state the
 * SDL event path maintains (the stub already did for the
 * mouse).  Without this, drak_mouse_state was stale in
 * scripted SDL runs and a focus-loss release missed
 * scripted buttons/keys still held. */
static void track_scripted_event(const drak_event *ev) {
    switch (ev->type) {
    case DRAK_EVENT_MOUSE_MOVE:
        g_mouse_x = ev->mouse_x;
        g_mouse_y = ev->mouse_y;
        break;
    case DRAK_EVENT_MOUSE_BUTTON:
        g_mouse_x = ev->mouse_x;
        g_mouse_y = ev->mouse_y;
        /* Only the three buttons the interface defines, as in
         * the stub and the real SDL event path: tracking 4-8
         * here set mouse-state bits the stub never set and the
         * focus-loss release (buttons 1-3) never reported. */
        if (ev->mouse_button >= 1 && ev->mouse_button <= 3) {
            if (ev->mouse_pressed)
                g_mouse_buttons |= 1u << (ev->mouse_button - 1);
            else
                g_mouse_buttons &= ~(1u << (ev->mouse_button - 1));
        }
        break;
    case DRAK_EVENT_KEY_DOWN:
        if (ev->key > DRAK_KEY_NONE && ev->key < DK_HELD_KEY_MAX)
            g_held_keys[ev->key] = true;
        break;
    case DRAK_EVENT_KEY_UP:
        if (ev->key > DRAK_KEY_NONE && ev->key < DK_HELD_KEY_MAX)
            g_held_keys[ev->key] = false;
        break;
    default:
        break;
    }
}

bool drak_poll_event(drak_event *ev) {
    SDL_Event e;
    if (!ev)
        return false;
    /* Scripted input (headless harness / tests) is delivered
     * before real SDL events. */
    if (drak_script_poll(ev)) {
        track_scripted_event(ev);
        return true;
    }
    /* Synthetic focus-loss releases before any newer SDL event. */
    if (g_synth_count > 0) {
        *ev = g_synth_queue[g_synth_head];
        g_synth_head = (g_synth_head + 1) % DK_SYNTH_QUEUE_LEN;
        g_synth_count--;
        return true;
    }
    while (SDL_PollEvent(&e)) {
        memset(ev, 0, sizeof(*ev));
        switch (e.type) {
        case SDL_RENDER_TARGETS_RESET:
        case SDL_RENDER_DEVICE_RESET:
            g_presented_valid = false; 
            break;
        case SDL_QUIT:
            ev->type = DRAK_EVENT_QUIT;
            return true;
        case SDL_WINDOWEVENT:
            if (e.window.event == SDL_WINDOWEVENT_FOCUS_GAINED ||
                e.window.event == SDL_WINDOWEVENT_RESTORED) {
                /* Resume only the focus-loss pause; a manual
                 * F10 / auto pause survives alt-tab.  Before
                 * this, clicking away and back froze the game
                 * until F10, with only a tiny PAUSED label. */
                if (!g_headless)
                    dk_qol_pause_focus_gained(
                        dk_qol_pause_global());
                continue;
            }
            if (e.window.event == SDL_WINDOWEVENT_FOCUS_LOST ||
                e.window.event == SDL_WINDOWEVENT_MINIMIZED) {
                /* QoL: losing focus pauses the game (F10
                 * resumes), so alt-tabbing away cannot leave
                 * the party being attacked unattended.  Only
                 * the top-level frame gate pauses, as with
                 * manual F10 pause. */
                if (!g_headless)
                    dk_qol_pause_focus_lost(
                        dk_qol_pause_global());
                release_all_input();
                if (g_synth_count > 0) {
                    *ev = g_synth_queue[g_synth_head];
                    g_synth_head =
                        (g_synth_head + 1) % DK_SYNTH_QUEUE_LEN;
                    g_synth_count--;
                    return true;
                }
            }
            continue;
        case SDL_KEYDOWN:
        case SDL_KEYUP: {
            int key = map_key(e.key.keysym.scancode,
                              e.key.keysym.sym);
            int down = (e.type == SDL_KEYDOWN);
            /* F11 / Alt+Enter toggle fullscreen and are consumed:
             * the game has no F11 function, and an Alt+Enter that
             * also reached the game would act as a stray Return. */
            if (e.key.keysym.scancode == SDL_SCANCODE_F11 ||
                ((e.key.keysym.scancode == SDL_SCANCODE_RETURN ||
                  e.key.keysym.scancode == SDL_SCANCODE_KP_ENTER) &&
                 (e.key.keysym.mod & KMOD_ALT))) {
                if (down && !e.key.repeat)
                    toggle_fullscreen();
                /* Enter pressed before Alt was delivered as a
                 * held key; consuming its Alt-modified release
                 * too left it held in the game forever.
                 * Deliver that one release (through the same
                 * remapping the press went through). */
                if (!down) {
                    int held_key = qol_controls_translate_key(
                        &qol_settings_current()->controls, key);
                    if (held_key >= 0 &&
                        held_key < DK_HELD_KEY_MAX &&
                        g_held_keys[held_key]) {
                        g_held_keys[held_key] = false;
                        ev->type = DRAK_EVENT_KEY_UP;
                        ev->key = held_key;
                        return true;
                    }
                }
                continue;
            }
            if (down && e.key.repeat)
                continue; /* game reads held keys, not repeats */
            if (key == DRAK_KEY_NONE)
                continue; /* unmapped key: no event, not a NONE */
            /* QoL remapping (identity by default). */
            key = qol_controls_translate_key(
                &qol_settings_current()->controls, key);
            if (key == DRAK_KEY_NONE)
                continue; /* canonical key bound elsewhere */
            if (key >= 0 && key < DK_HELD_KEY_MAX)
                g_held_keys[key] = down != 0;
            ev->type = down ? DRAK_EVENT_KEY_DOWN : DRAK_EVENT_KEY_UP;
            ev->key = key;
            return true;
        }
        case SDL_MOUSEMOTION: {
            int raw_x, raw_y;
            to_framebuffer_coords(e.motion.x, e.motion.y,
                                  &raw_x, &raw_y);
            qol_pointer_apply(
                &qol_settings_current()->controls, &g_pointer,
                raw_x, raw_y, &g_mouse_x, &g_mouse_y);
            /* The motion state's button mask is the current
             * level (through the left/right swap, as button
             * events store it): a button pressed outside the
             * window and dragged in otherwise left the held
             * mask stale until the next click. */
            g_mouse_buttons = qol_controls_translate_mouse_buttons(
                &qol_settings_current()->controls,
                (uint32_t)(e.motion.state &
                           (SDL_BUTTON_LMASK | SDL_BUTTON_MMASK |
                            SDL_BUTTON_RMASK)));
            ev->type = DRAK_EVENT_MOUSE_MOVE;
            ev->mouse_x = g_mouse_x;
            ev->mouse_y = g_mouse_y;
            return true;
        }
        case SDL_MOUSEBUTTONDOWN:
        case SDL_MOUSEBUTTONUP:
            /* Only the three buttons the interface defines.
             * Side buttons (X1/X2) used to be emitted as button
             * 4/5, which the engine's else-branch read as a
             * right click. */
            if (e.button.button != SDL_BUTTON_LEFT &&
                e.button.button != SDL_BUTTON_MIDDLE &&
                e.button.button != SDL_BUTTON_RIGHT)
                continue;
            {
                int raw_x, raw_y, button;
                to_framebuffer_coords(e.button.x, e.button.y,
                                      &raw_x, &raw_y);
                qol_pointer_apply(
                    &qol_settings_current()->controls, &g_pointer,
                    raw_x, raw_y, &g_mouse_x, &g_mouse_y);
                /* QoL left/right swap (identity by default);
                 * the held mask stores the swapped button so
                 * focus-loss releases match. */
                button = qol_controls_translate_mouse_button(
                    &qol_settings_current()->controls,
                    (int)e.button.button);
                if (e.type == SDL_MOUSEBUTTONDOWN)
                    g_mouse_buttons |= 1u << (button - 1);
                else
                    g_mouse_buttons &= ~(1u << (button - 1));
                ev->mouse_button = button;
            }
            ev->type = DRAK_EVENT_MOUSE_BUTTON;
            ev->mouse_x = g_mouse_x;
            ev->mouse_y = g_mouse_y;
            ev->mouse_pressed = (e.type == SDL_MOUSEBUTTONDOWN);
            return true;
        case SDL_CONTROLLERDEVICEADDED:
            if (!g_controller &&
                qol_settings_current()->controls
                    .gamepad_use_controller &&
                SDL_IsGameController(e.cdevice.which))
                g_controller =
                    SDL_GameControllerOpen(e.cdevice.which);
            continue;
        case SDL_CONTROLLERDEVICEREMOVED:
            if (g_controller &&
                SDL_JoystickInstanceID(
                    SDL_GameControllerGetJoystick(g_controller)) ==
                    e.cdevice.which) {
                SDL_GameControllerClose(g_controller);
                g_controller = NULL;
            }
            continue;
        case SDL_JOYDEVICEADDED:
            /* First stick wins, as at init. */
            if (!g_joystick)
                g_joystick = SDL_JoystickOpen(e.jdevice.which);
            continue;
        case SDL_JOYDEVICEREMOVED:
            if (g_joystick &&
                SDL_JoystickInstanceID(g_joystick) == e.jdevice.which) {
                if (g_joy_cal_owner == e.jdevice.which) {
                    g_joy_calibrated = false;
                    g_joy_cal_owner = -1;
                }
                SDL_JoystickClose(g_joystick);
                g_joystick = NULL;
                if (SDL_NumJoysticks() > 0)
                    g_joystick = SDL_JoystickOpen(0);
            }
            continue;
        default:
            continue;
        }
    }
    return false;
}
void drak_platform_reset_mouse_buttons(void)
{
    g_mouse_buttons = 0;
}

void drak_mouse_state(int *x, int *y, uint32_t *buttons) {
    if (x) *x = g_mouse_x;
    if (y) *y = g_mouse_y;
    if (buttons) *buttons = g_mouse_buttons;
}

bool drak_key_is_down(int key) {
    if (key == DRAK_KEY_NONE)
        return false;
    /* Scripted held keys (headless harness / tests) count as held
     * alongside the physical keyboard. */
    if (drak_script_key_is_down(key))
        return true;
    /* Pump so the state is current even if the game has not polled
     * events this frame. The reverse lookup reuses map_key, so held
     * keys and key events can never disagree about a code. */
    SDL_PumpEvents();
    int num_keys = 0;
    const Uint8 *state = SDL_GetKeyboardState(&num_keys);
    for (int sc = 0; sc < num_keys; sc++) {
        if (state[sc] &&
            qol_controls_translate_key(
                &qol_settings_current()->controls,
                map_key((SDL_Scancode)sc,
                        SDL_GetKeyFromScancode((SDL_Scancode)sc))) == key)
            return true;
    }
    return false;
}

/* Joystick: level poll of the first stick's first
 * two axes/buttons -- the original game-port stick had exactly
 * those.  Scripted state wins, for deterministic tests.  The
 * calibration is process state and deliberately survives
 * init/shutdown, mirroring the original's low-memory positions
 * (see platform.h); it is never written to a file. */

bool drak_joystick_poll(drak_joystick_state_t *out) {
    if (!out)
        return false;
    if (drak_script_joystick_poll(out))
        return true;
    {
        /* QoL mapping layer; defaults are axes 0/1, buttons
         * 0/1, no deadzone -- exactly the previous poll. */
        const qol_controls_t *controls =
            &qol_settings_current()->controls;
        int axes[16];
        bool buttons[64];
        int i, n_axes = 0, n_buttons = 0;
        if (controls->gamepad_use_controller && g_controller &&
            SDL_JoystickGetAttached(
                SDL_GameControllerGetJoystick(g_controller))) {
            SDL_GameControllerUpdate();
            n_axes = SDL_CONTROLLER_AXIS_MAX;
            if (n_axes > 16)
                n_axes = 16;
            for (i = 0; i < n_axes; i++)
                axes[i] = SDL_GameControllerGetAxis(
                    g_controller, (SDL_GameControllerAxis)i);
            n_buttons = SDL_CONTROLLER_BUTTON_MAX;
            if (n_buttons > 64)
                n_buttons = 64;
            for (i = 0; i < n_buttons; i++)
                buttons[i] = SDL_GameControllerGetButton(
                                 g_controller,
                                 (SDL_GameControllerButton)i) != 0;
            if (!qol_controls_map_gamepad(controls, axes, n_axes,
                                          buttons, n_buttons,
                                          out))
                return false;
            /* D-pad drives the mapped axes to their extremes. */
            if (SDL_GameControllerGetButton(
                    g_controller, SDL_CONTROLLER_BUTTON_DPAD_LEFT))
                out->axis_x = -32768;
            if (SDL_GameControllerGetButton(
                    g_controller, SDL_CONTROLLER_BUTTON_DPAD_RIGHT))
                out->axis_x = 32767;
            if (SDL_GameControllerGetButton(
                    g_controller, SDL_CONTROLLER_BUTTON_DPAD_UP))
                out->axis_y = -32768;
            if (SDL_GameControllerGetButton(
                    g_controller, SDL_CONTROLLER_BUTTON_DPAD_DOWN))
                out->axis_y = 32767;
            return true;
        }
        if (!g_joystick || !SDL_JoystickGetAttached(g_joystick))
            return false;
        SDL_JoystickUpdate();
        n_axes = SDL_JoystickNumAxes(g_joystick);
        if (n_axes > 16)
            n_axes = 16;
        for (i = 0; i < n_axes; i++)
            axes[i] = SDL_JoystickGetAxis(g_joystick, i);
        n_buttons = SDL_JoystickNumButtons(g_joystick);
        if (n_buttons > 64)
            n_buttons = 64;
        for (i = 0; i < n_buttons; i++)
            buttons[i] =
                SDL_JoystickGetButton(g_joystick, i) != 0;
        return qol_controls_map_gamepad(controls, axes, n_axes,
                                        buttons, n_buttons, out);
    }
}

bool drak_joystick_set_calibration(
    const drak_joystick_calibration_t *cal) {
    if (!cal) {
        g_joy_calibrated = false;
        g_joy_cal_owner = -1;
        return true;
    }
    if (!(cal->min_x < cal->center_x &&
          cal->center_x < cal->max_x &&
          cal->min_y < cal->center_y &&
          cal->center_y < cal->max_y))
        return false;
    g_joy_cal = *cal;
    g_joy_calibrated = true;
    g_joy_cal_owner = g_joystick
        ? SDL_JoystickInstanceID(g_joystick) : -1;
    return true;
}

bool drak_joystick_get_calibration(drak_joystick_calibration_t *out) {
    bool use_controller =
        qol_settings_current()->controls.gamepad_use_controller &&
        g_controller &&
        SDL_JoystickGetAttached(
            SDL_GameControllerGetJoystick(g_controller));
    bool stick_valid = g_joy_calibrated &&
        (!g_joystick || g_joy_cal_owner == -1 ||
         g_joy_cal_owner == SDL_JoystickInstanceID(g_joystick));
    /* Controller axes are standardised and never
     * inherit the raw stick's calibration; a stick calibration
     * does not apply to a different stick instance. */
    return qol_controls_calibration_for(use_controller, &g_joy_cal,
                                        stick_valid, out);
}

/* ---- timer ---- */

uint32_t drak_ticks_ms(void) {
    return SDL_GetTicks();
}

uint64_t drak_ticks_us(void) {
    /* SDL's performance counter is monotonic and, on Windows,
     * backed by QueryPerformanceCounter (sub-microsecond);
     * SDL_GetTicks is whole milliseconds.  Split the division
     * so counter * 1000000 cannot overflow. */
    uint64_t freq = SDL_GetPerformanceFrequency();
    uint64_t counter = SDL_GetPerformanceCounter();
    if (freq == 0)
        return (uint64_t)SDL_GetTicks() * 1000u;
    return (counter / freq) * 1000000u +
           ((counter % freq) * 1000000u) / freq;
}

void drak_sleep_until_us(uint64_t deadline_us) {
    if (g_headless || drak_script_input_active())
        return; /* pacing only; see drak_sleep_ms */
    for (;;) {
        uint64_t now_us = drak_ticks_us();
        uint64_t remain_us;
        if (now_us >= deadline_us)
            return;
        remain_us = deadline_us - now_us;
        if (remain_us > 2000u) {
            /* Coarse phase in 1 ms steps, re-checking the
             * clock each step: one SDL_Delay for the whole
             * remainder overshoots by the OS timer granularity
             * (a millisecond or more on Windows) and that
             * overshoot landed directly on the frame boundary.
             * Stepping keeps any single overshoot inside the
             * spin tail below. */
            SDL_Delay(1);
            if (g_headless || drak_script_input_active())
                return;
        } else {
            /* Spin tail (at most ~2 ms, once per retrace):
             * the only way to land on a sub-millisecond
             * deadline with a millisecond sleep primitive. */
            SDL_CPUPauseInstruction();
        }
    }
}

void drak_sleep_ms(uint32_t ms) {
    if (g_headless || drak_script_input_active())
        return; /* pacing only; see drak_platform_set_headless.
                 * Scripted runs are pump-counted and deterministic
                 * (creator pointer timer, input-wait sleep), so
                 * real-time pacing only made them slow and
                 * load-dependent: test_creator took 135 s stub /
                 * >300 s SDL2 under load. Real play has no scripted
                 * input and still paces. */
    SDL_Delay(ms);
}

void drak_input_wait_sleep_ms(uint32_t ms) {
    /* Pump-only wait loops: never sleep a scripted
     * run -- its schedule is counted in pumps. */
    if (drak_script_input_active())
        return;
    drak_sleep_ms(ms); /* itself a no-op while headless */
}

/* ---- sound (IFGM/OPL2 + PC speaker) ----
 *
 * The sound engine (src/sound/sound_engine.c) owns the IFGM driver,
 * the speaker driver and the OPL2 core; this file only owns the SDL2
 * audio device and its callback.  The callback renders from the
 * engine; the game-thread functions below lock the audio device
 * while they run (which pauses the callback), so the two threads can
 * never interleave. */

static dk_sound_engine_t *g_sound;
static SDL_AudioDeviceID g_audio_dev;
/* The headless mode the engine was created under.
 * Tick/shutdown used to consult the live g_headless flag, so
 * toggling headless between init and shutdown double-ticked
 * the sequencer (callback + tick) or quit the audio
 * subsystem unbalanced. */
static int g_sound_headless;

static void audio_callback(void *userdata, Uint8 *stream, int len) {
    /* Stereo 16-bit: 4 bytes per frame.  SDL does not document the
     * stream alignment, so render into an aligned staging buffer
     * and memcpy out (cast-align audit). */
    int16_t tmp[512]; /* 256 stereo frames per chunk */
    int frames = len / 4;
    (void)userdata;
    if (!g_sound || len <= 0) {
        /* Callback with no engine (shutdown race / failed
         * init): silence, never stale stream contents. */
        if (stream && len > 0)
            memset(stream, 0, (size_t)len);
        return;
    }
    if (dk_qol_pause_global_is_paused()) {
        /* Paused (F10 / auto / focus): silence WITHOUT
         * rendering, so the sequencers freeze and the
         * music/SFX resume where they left off instead
         * of playing on under the pause. */
        memset(stream, 0, (size_t)len);
        return;
    }
    while (frames > 0) {
        int n = frames > 256 ? 256 : frames;
        dk_sound_engine_render(g_sound, tmp, n);
        /* QoL master volume/mute + mono/limiter.  Defaults
         * leave samples untouched.  Read through the atomic
         * snapshot: this callback runs on SDL's audio thread
         * while the game thread may rewrite the current
         * settings struct (init/shutdown, a future settings
         * screen), and reading the struct directly raced it. */
        {
            qol_audio_settings_t audio;
            qol_settings_audio_snapshot(&audio);
            qol_audio_process(tmp, n, audio.master_volume,
                              audio.mute, &audio.sound);
        }
        memcpy(stream, tmp, (size_t)n * 4u);
        stream += n * 4;
        frames -= n;
    }
}

static void audio_lock(void *ctx) {
    SDL_LockAudioDevice(*(const SDL_AudioDeviceID *)ctx);
}

static void audio_unlock(void *ctx) {
    SDL_UnlockAudioDevice(*(const SDL_AudioDeviceID *)ctx);
}

int drak_sound_init(void) {
    if (g_sound)
        return 0;
    g_sound_headless = g_headless;
    if (g_headless) {
        /* Headless: no audio device.  The engine is
         * tick-driven by drak_sound_tick (one tick per engine
         * frame), exactly as in the stub build, so a headless
         * run's sequencer state -- and therefore its save
         * output -- does not depend on the dummy audio
         * driver's callback timing. */
        g_sound = dk_sound_engine_create(44100);
        return g_sound ? 0 : -1;
    }
    /* Bring the audio subsystem up (a no-op reference-count bump
     * when drak_platform_init already did SDL_Init, and the only
     * init needed when the sound API is used standalone, e.g. by
     * the sound test -- no video/window is involved). */
    if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
        SDL_Log("SDL_InitSubSystem(AUDIO) failed: %s", SDL_GetError());
        return -1;
    }
    /* Open the device first (allowing a frequency change -- the
     * engine runs at whatever rate the device provides), then
     * create the engine at the obtained rate. */
    SDL_AudioSpec want, have;
    SDL_zero(want);
    want.freq = 44100;
    want.format = AUDIO_S16SYS;
    want.channels = 2;
    want.samples = 1024;
    want.callback = audio_callback;
    g_audio_dev = SDL_OpenAudioDevice(
        NULL, 0, &want, &have, SDL_AUDIO_ALLOW_FREQUENCY_CHANGE);
    if (g_audio_dev == 0) {
        SDL_Log("SDL_OpenAudioDevice failed: %s", SDL_GetError());
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        return -1;
    }
    g_sound = dk_sound_engine_create(have.freq);
    if (!g_sound) {
        SDL_CloseAudioDevice(g_audio_dev);
        g_audio_dev = 0;
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        return -1;
    }
    dk_sound_engine_set_lock(g_sound, audio_lock, audio_unlock,
                             &g_audio_dev);
    SDL_PauseAudioDevice(g_audio_dev, 0);
    return 0;
}

void drak_sound_shutdown(void) {
    /* Only balance the SDL_InitSubSystem from a successful init
     * (a failed init already balanced its own, and a never-run
     * init must not touch the subsystem drak_platform_init
     * holds). */
    bool was_up = (g_sound != NULL) && !g_sound_headless;
    if (g_audio_dev != 0) {
        /* Close the device before destroying the engine, so the
         * callback cannot run during or after the destroy. */
        SDL_CloseAudioDevice(g_audio_dev);
        g_audio_dev = 0;
    }
    dk_sound_engine_destroy(g_sound);
    g_sound = NULL;
    if (was_up)
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
}

int drak_sound_driver(void) {
    return g_sound ? dk_sound_engine_driver(g_sound) : 0;
}

void drak_sound_set_driver(int driver) {
    if (g_sound)
        dk_sound_engine_set_driver(g_sound, driver);
}

bool drak_sound_load_music_bank(const uint8_t *bank, size_t len) {
    return g_sound ? dk_sound_engine_load_music_bank(g_sound, bank, len)
                   : false;
}

size_t drak_sound_music_bank_len(void) {
    return g_sound ? dk_sound_engine_music_bank_len(g_sound) : 0;
}

uint64_t drak_sound_music_bank_hash(void) {
    return g_sound ? dk_sound_engine_music_bank_hash(g_sound) : 0;
}

bool drak_sound_load_sfx_data(const uint8_t *data, size_t len) {
    return g_sound ? dk_sound_engine_load_sfx_data(g_sound, data, len)
                   : false;
}

uint16_t drak_sound_music_cmd(uint16_t mask, uint16_t value, uint16_t cmd) {
    /* 0xFFFF = "everything stopped" when sound is not initialised. */
    return g_sound ? dk_sound_engine_music_cmd(g_sound, mask, value, cmd)
                   : 0xFFFF;
}

uint16_t drak_sound_sfx_cmd(uint16_t mask, uint16_t value, uint16_t cmd) {
    return g_sound ? dk_sound_engine_sfx_cmd(g_sound, mask, value, cmd)
                   : 0xFFFF;
}

void drak_sound_play_song(int song_id) {
    if (g_sound)
        dk_sound_engine_play_song(g_sound, song_id);
}

void drak_sound_tick(void) {
    /* Interactive: the audio callback drives the sequencers.
     * Headless has no device, so the frame tick drives them
     * (see drak_sound_init). */
    if (g_sound_headless && g_sound &&
        !dk_qol_pause_global_is_paused())
        dk_sound_engine_tick(g_sound);
}
