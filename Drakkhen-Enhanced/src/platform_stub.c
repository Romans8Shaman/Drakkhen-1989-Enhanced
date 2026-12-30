/* platform_stub.c -- no-op platform implementation.
 *
 * Used when SDL2 is unavailable (CMake option DRAKKHEN_USE_STUB=ON).
 * The framebuffer exists in memory and can be drawn into, but nothing is
 * ever shown; no input events are ever produced; timers use the C clock.
 * This lets the game logic, the BPE loader and the harness build and run
 * headless anywhere, with no dependencies beyond a C11 compiler.
 */

#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L /*  Darwin clock_gettime */ /* nanosleep() under strict C11 */
#endif

#include "drakkhen/platform.h"
#include "drakkhen/qol_pause.h"
#include "drakkhen/qol_settings.h"
#include "drakkhen/script_input.h"

#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <time.h>

#include "sound_engine.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

static uint8_t g_framebuffer[DRAK_VIDEO_SIZE];
static drak_color g_palette[256];
/* Wall-clock start time (never clock(): that counts CPU time, so a
 * sleeping harness would never reach its deadline). */
#ifdef _WIN32
static ULONGLONG g_start_ms;
#else
static struct timespec g_start;
#endif

static int g_headless;
static int g_initialized;
static int g_mouse_x, g_mouse_y;
static uint32_t g_mouse_buttons;

void drak_platform_set_headless(int headless) {
    /* The stub never opens a window or audio device; the flag
     * only skips pacing sleeps (see platform.h). */
    g_headless = headless != 0;
}

int drak_platform_init(const char *title, int scale) {
    (void)title;
    /* No mouse state survives an init/shutdown
     * cycle (the SDL2 platform already reset it; the stub
     * kept a stale position/buttons from scripted input). */
    g_mouse_x = g_mouse_y = 0;
    g_mouse_buttons = 0;
    (void)scale;
    /* QoL settings: the stub is headless and never reads or
     * writes the cfg file; current settings reset to defaults
     * so stub runs are deterministic.  The load/save API
     * itself is platform-independent (qol_settings.c). */
    qol_settings_reset_current();
    /* Re-init shuts the previous instance's sound down first,
     * matching the SDL2 platform (its re-init shutdown closes
     * the audio device and destroys the engine, so the driver
     * and bank do not survive).  A first init leaves a
     * standalone sound init alone, also matching SDL2. */
    if (g_initialized)
        drak_sound_shutdown();
    g_initialized = 1;
    memset(g_framebuffer, 0, sizeof(g_framebuffer));
    for (int i = 0; i < 256; i++) {
        g_palette[i].r = g_palette[i].g = g_palette[i].b = (uint8_t)i;
    }
    g_palette[0].r = g_palette[0].g = g_palette[0].b = 0;
    drak_overlay_pin_palette(g_palette);
#ifdef _WIN32
    g_start_ms = GetTickCount64();
#else
    clock_gettime(CLOCK_MONOTONIC, &g_start);
#endif
    return 0;
}

void drak_platform_shutdown(void) {
    g_initialized = 0;
    g_mouse_buttons = 0;
    drak_sound_shutdown(); /* Stub/SDL parity */
}

const char *drak_platform_name(void) {
    return "stub";
}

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

void drak_present(void) {
    /* Nothing to show. */
}

bool drak_poll_event(drak_event *ev) {
    if (!ev)
        return false;
    /* Scripted input (headless harness / tests) is delivered
     * before the real source; the stub has no real source. */
    if (drak_script_poll(ev)) {
        if (ev->type == DRAK_EVENT_MOUSE_MOVE) {
            g_mouse_x = ev->mouse_x; g_mouse_y = ev->mouse_y;
        } else if (ev->type == DRAK_EVENT_MOUSE_BUTTON) {
            g_mouse_x = ev->mouse_x; g_mouse_y = ev->mouse_y;
            if (ev->mouse_button >= 1 && ev->mouse_button <= 3) {
                if (ev->mouse_pressed)
                    g_mouse_buttons |= 1u << (ev->mouse_button - 1);
                else
                    g_mouse_buttons &= ~(1u << (ev->mouse_button - 1));
            }
        }
        return true;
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
    /* The stub produces no input of its own; scripted held keys
     * (drak_script_set_key / scripted KEY_DOWN) are the only
     * source here. */
    return drak_script_key_is_down(key);
}

/* Joystick: the stub has no stick; only scripted
 * state counts as present.  The calibration is process state
 * and deliberately survives init/shutdown, mirroring the
 * original's low-memory positions (see platform.h). */
static bool g_joy_calibrated;
static drak_joystick_calibration_t g_joy_cal;

bool drak_joystick_poll(drak_joystick_state_t *out) {
    if (!out)
        return false;
    return drak_script_joystick_poll(out);
}

bool drak_joystick_set_calibration(
    const drak_joystick_calibration_t *cal) {
    if (!cal) {
        g_joy_calibrated = false;
        return true;
    }
    if (!(cal->min_x < cal->center_x &&
          cal->center_x < cal->max_x &&
          cal->min_y < cal->center_y &&
          cal->center_y < cal->max_y))
        return false;
    g_joy_cal = *cal;
    g_joy_calibrated = true;
    return true;
}

bool drak_joystick_get_calibration(drak_joystick_calibration_t *out) {
    if (!out || !g_joy_calibrated)
        return false;
    *out = g_joy_cal;
    return true;
}

uint32_t drak_ticks_ms(void) {
#ifdef _WIN32
    return (uint32_t)(GetTickCount64() - g_start_ms);
#else
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    int64_t sec = (int64_t)(now.tv_sec - g_start.tv_sec);
    int64_t nsec = (int64_t)(now.tv_nsec - g_start.tv_nsec);
    int64_t ms = sec * 1000 + nsec / 1000000;
    return (uint32_t)(ms > 0 ? ms : 0);
#endif
}

uint64_t drak_ticks_us(void) {
#ifdef _WIN32
    /* QueryPerformanceCounter: GetTickCount64 is whole
     * milliseconds, too coarse for the retrace grid.  The
     * epoch is the counter's own (never reset by init), so
     * deadlines stay comparable across a re-init. */
    static LARGE_INTEGER freq;
    LARGE_INTEGER counter;
    if (freq.QuadPart == 0 &&
        !QueryPerformanceFrequency(&freq))
        return (uint64_t)GetTickCount64() * 1000u;
    if (!QueryPerformanceCounter(&counter))
        return (uint64_t)GetTickCount64() * 1000u;
    return (uint64_t)(counter.QuadPart / freq.QuadPart) *
               1000000u +
           (uint64_t)((counter.QuadPart % freq.QuadPart) *
                      1000000 / freq.QuadPart);
#else
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000000u +
           (uint64_t)(now.tv_nsec / 1000);
#endif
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
#ifdef _WIN32
            /* 1 ms steps, as in the SDL2 platform: a single
             * Sleep for the whole remainder overshoots by the
             * Windows timer granularity. */
            Sleep(1);
#else
            /* nanosleep is precise enough to sleep most of
             * the remainder in one call, leaving the spin
             * tail below. */
            struct timespec req;
            uint64_t coarse_us = remain_us - 1500u;
            req.tv_sec = (time_t)(coarse_us / 1000000u);
            req.tv_nsec = (long)(coarse_us % 1000000u) * 1000L;
            while (nanosleep(&req, &req) != 0 && errno == EINTR) { }
#endif
            if (g_headless || drak_script_input_active())
                return;
        } else {
            /* Spin tail (at most ~2 ms, once per retrace). */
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
#ifdef _WIN32
    Sleep(ms);
#else
    struct timespec req;
    req.tv_sec = (time_t)(ms / 1000);
    req.tv_nsec = (long)(ms % 1000) * 1000000L;
    while (nanosleep(&req, &req) != 0 && errno == EINTR) { }
#endif
}

void drak_input_wait_sleep_ms(uint32_t ms) {
    /* Pump-only wait loops: never sleep a scripted
     * run -- its schedule is counted in pumps.  The stub has no
     * real input, so an unscripted wait would otherwise spin. */
    if (drak_script_input_active())
        return;
    drak_sleep_ms(ms); /* itself a no-op while headless */
}

/* ---- sound (IFGM/OPL2 + PC speaker) ----
 *
 * The stub runs the full sound engine (same sequencers, same OPL2
 * core) with no audio device: nothing is ever heard, but the state
 * machine advances exactly as in the SDL2 build, so tests and
 * headless runs exercise the real sound code.  The game or a test
 * calls drak_sound_tick() to advance the sequencers (there is no
 * audio callback to do it). */

static dk_sound_engine_t *g_sound;

int drak_sound_init(void) {
    if (g_sound)
        return 0;
    g_sound = dk_sound_engine_create(44100);
    return g_sound ? 0 : -1;
}

void drak_sound_shutdown(void) {
    dk_sound_engine_destroy(g_sound);
    g_sound = NULL;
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
    /* Paused: sequencers freeze, as in the SDL2 callback. */
    if (g_sound && !dk_qol_pause_global_is_paused())
        dk_sound_engine_tick(g_sound);
}
