/* test_platform_input.c -- platform input/window behaviour
 *.
 *
 * Runs in both builds.  The stub build checks the scripted-input
 * path and the no-op contract; the SDL2 build additionally
 * injects real SDL events (dummy video/audio drivers via
 * drak_platform_set_headless) into the production platform layer
 * and checks the keyboard mapping, mouse scaling/letterbox,
 * focus-loss synthetic releases, fullscreen-key consumption, and
 * the presented pixels themselves (palette -> RGBA8888
 * texture -> renderer readback under the dummy/software renderer,
 * the check whose absence let the  RGBA32 texture-format
 * bug ship).  What this cannot check -- a real display/GPU,
 * real focus changes, actual fullscreen -- stays on the human
 * checklist.
 */

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "drakkhen/platform.h"
#include "drakkhen/script_input.h"

#ifdef DRAKKHEN_TEST_HAVE_SDL2
#define SDL_MAIN_HANDLED 1
#include <SDL.h>
#endif

static int failures = 0;
static int checks = 0;

#define CHECK(cond)                                                       \
    do {                                                                  \
        checks++;                                                         \
        if (!(cond)) {                                                    \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);        \
            failures++;                                                   \
        }                                                                 \
    } while (0)

/* Drain all pending events into out[]; returns the count. */
static int drain(drak_event *out, int max)
{
    int n = 0;
    drak_event ev;
    while (drak_poll_event(&ev)) {
        if (n < max)
            out[n] = ev;
        n++;
    }
    return n;
}

#ifdef DRAKKHEN_TEST_HAVE_SDL2
static void push_key(SDL_Scancode sc, int down, int repeat, Uint16 mod)
{
    SDL_Event e;
    memset(&e, 0, sizeof(e));
    e.type = down ? SDL_KEYDOWN : SDL_KEYUP;
    e.key.keysym.scancode = sc;
    e.key.keysym.sym = SDL_GetKeyFromScancode(sc);
    e.key.keysym.mod = mod;
    e.key.repeat = (Uint8)repeat;
    e.key.state = down ? SDL_PRESSED : SDL_RELEASED;
    SDL_PushEvent(&e);
}

static void push_button(int button, int down, int x, int y)
{
    SDL_Event e;
    memset(&e, 0, sizeof(e));
    e.type = down ? SDL_MOUSEBUTTONDOWN : SDL_MOUSEBUTTONUP;
    e.button.button = (Uint8)button;
    e.button.state = down ? SDL_PRESSED : SDL_RELEASED;
    e.button.x = x;
    e.button.y = y;
    SDL_PushEvent(&e);
}

static void push_motion(int x, int y)
{
    SDL_Event e;
    memset(&e, 0, sizeof(e));
    e.type = SDL_MOUSEMOTION;
    e.motion.x = x;
    e.motion.y = y;
    SDL_PushEvent(&e);
}

static void push_window(Uint8 what)
{
    SDL_Event e;
    memset(&e, 0, sizeof(e));
    e.type = SDL_WINDOWEVENT;
    e.window.event = what;
    SDL_PushEvent(&e);
}

/* Read one presented pixel back from the renderer in `format`
 *.  Only meaningful under the dummy video driver +
 * software renderer, whose back buffer survives
 * SDL_RenderPresent; the caller checks that precondition. */
static int read_pixel(SDL_Renderer *ren, int x, int y, Uint32 format,
                      uint32_t *out)
{
    SDL_Rect r;
    r.x = x;
    r.y = y;
    r.w = 1;
    r.h = 1;
    *out = 0xA5A5A5A5u;
    return SDL_RenderReadPixels(ren, &r, format, out, 4) == 0;
}
#endif /* DRAKKHEN_TEST_HAVE_SDL2 */


/* HiDPI mouse mapping + AZERTY label keys (pure
 * helpers, both builds). */
static void check_stage50_helpers(void)
{
    int fx = -1, fy = -1;
    /* 125% display: window 960x600 points, output 1200x750 px,
     * presented view 960x600 at (120,75) output px.  The
     * picture's left edge is at window x=96; the old
     * window-sized mapping put it at fx=32. */
    drak_mouse_to_framebuffer(96, 60, 960, 600, 1200, 750,
                              120, 75, 960, 600, &fx, &fy);
    CHECK(fx == 0 && fy == 0);
    drak_mouse_to_framebuffer(96 + 384, 60 + 240, 960, 600,
                              1200, 750, 120, 75, 960, 600,
                              &fx, &fy);
    CHECK(fx == 160 && fy == 100);
    /* Retina 2x, exact integer letterbox: unchanged. */
    drak_mouse_to_framebuffer(480, 300, 960, 600, 1920, 1200,
                              0, 0, 1920, 1200, &fx, &fy);
    CHECK(fx == 160 && fy == 100);
    /* Black bars clamp; degenerate sizes do not divide by 0. */
    drak_mouse_to_framebuffer(-50, 9999, 960, 600, 1200, 750,
                              120, 75, 960, 600, &fx, &fy);
    CHECK(fx == 0 && fy == 199);
    drak_mouse_to_framebuffer(10, 10, 0, 0, 0, 0, 0, 0, 0, 0,
                              &fx, &fy);
    CHECK(fx >= 0 && fx < 320 && fy >= 0 && fy < 200);
    /* AZERTY: A label (Q-position scancode, positional 'q')
     * types 'a'; Q label types 'q'; Z/W likewise.  Digits and
     * punctuation stay positional. */
    CHECK(drak_key_from_label('a', 'q') == 'a');
    CHECK(drak_key_from_label('q', 'a') == 'q');
    CHECK(drak_key_from_label('z', 'w') == 'z');
    CHECK(drak_key_from_label('w', 'z') == 'w');
    CHECK(drak_key_from_label('A', 'q') == 'a');
    CHECK(drak_key_from_label('&', '1') == '1');
    CHECK(drak_key_from_label(0, '-') == '-');
    CHECK(drak_key_from_label(0, DRAK_KEY_ESCAPE) ==
          DRAK_KEY_ESCAPE);
}


/* Extreme helper inputs overflowed int arithmetic
 * (UBSan); palette negative-first pointer adjustment. */
static void check_stage54_helpers(void)
{
    int fx = -1, fy = -1;
    drak_joystick_calibration_t cal;
    drak_color colors[4];
    drak_mouse_to_framebuffer(INT_MAX, INT_MAX, 1, 1,
                              INT_MAX, INT_MAX, 0, 0, 320, 200,
                              &fx, &fy);
    CHECK(fx >= 0 && fx < 320 && fy >= 0 && fy < 200);
    drak_mouse_to_framebuffer(INT_MIN, INT_MIN, INT_MAX, INT_MAX,
                              INT_MAX, INT_MAX, INT_MIN, INT_MIN,
                              INT_MAX, INT_MAX, &fx, &fy);
    CHECK(fx >= 0 && fx < 320 && fy >= 0 && fy < 200);
    memset(&cal, 0, sizeof(cal));
    cal.min_x = cal.min_y = -2000000000;
    cal.center_x = cal.center_y = 2000000000;
    cal.max_x = cal.max_y = INT_MAX;
    {
        drak_joystick_state_t joy;
        joy.axis_x = joy.axis_y = 0;
        joy.buttons = 0;
        (void)drak_joystick_dir_bits(&joy, &cal); /* no overflow */
        joy.axis_x = joy.axis_y = 2000000000;
        CHECK(drak_joystick_dir_bits(&joy, &cal) == 0);
    }
    memset(colors, 0x5A, sizeof(colors));
    drak_set_palette(colors, INT_MIN, 1); /* must not crash */
    drak_get_palette(colors, INT_MIN, 1);
    CHECK(colors[0].r == 0x5A);
}

int main(int argc, char **argv)
{
    if (argc > 1) {
        fprintf(stderr, "usage: %s\n", argv[0]);
        return 2;
    }
    drak_event evs[32];
    int n;
    /* Default window scale fits the display. */
    CHECK(drak_default_window_scale(3, 1920, 1040, 200) == 4);
    CHECK(drak_default_window_scale(3, 1920, 1080, 200) == 5);
    CHECK(drak_default_window_scale(3, 1366, 728, 200) == 3);
    CHECK(drak_default_window_scale(3, 800, 552, 200) == 2);
    CHECK(drak_default_window_scale(3, 3840, 2120, 200) == 6);
    CHECK(drak_default_window_scale(3, 0, 0, 200) == 3);
    CHECK(drak_default_window_scale(3, 1920, 1040, 240) == 4);
    check_stage50_helpers();
    check_stage54_helpers();

    drak_platform_set_headless(1);
    CHECK(drak_platform_init("test_platform_input", 3) == 0);
    /* Palette-stable overlay colours: a full palette
     * install (night fade / palette swap) must not move the
     * reserved overlay entries, while game entries take the
     * installed values. */
    {
        drak_color all[256], got[256];
        int i;
        for (i = 0; i < 256; i++) {
            all[i].r = 10; all[i].g = 20; all[i].b = 30;
        }
        drak_set_palette(all, 0, 256);
        drak_get_palette(got, 0, 256);
        CHECK(got[16].r == 10 && got[16].g == 20 &&
              got[16].b == 30);
        CHECK(got[DRAK_OVERLAY_BLACK].r == 0 &&
              got[DRAK_OVERLAY_BLACK].g == 0 &&
              got[DRAK_OVERLAY_BLACK].b == 0);
        CHECK(got[DRAK_OVERLAY_WHITE].r == 255 &&
              got[DRAK_OVERLAY_WHITE].g == 255 &&
              got[DRAK_OVERLAY_WHITE].b == 255);
        CHECK(got[DRAK_OVERLAY_YELLOW].r == 255 &&
              got[DRAK_OVERLAY_YELLOW].g == 255 &&
              got[DRAK_OVERLAY_YELLOW].b == 113);
        CHECK(got[DRAK_OVERLAY_CYAN].r == 0 &&
              got[DRAK_OVERLAY_CYAN].g == 231 &&
              got[DRAK_OVERLAY_CYAN].b == 231);
        /* Partial install over the reserved range too. */
        drak_set_palette(all, DRAK_OVERLAY_INDEX_FIRST, 11);
        drak_get_palette(got, 0, 256);
        CHECK(got[DRAK_OVERLAY_WHITE].r == 255);
        /* Remap table: known overlay colours move, others
         * (custom palette colours) pass through. */
        CHECK(drak_overlay_index_for(0) == DRAK_OVERLAY_BLACK);
        CHECK(drak_overlay_index_for(16) == DRAK_OVERLAY_WHITE);
        CHECK(drak_overlay_index_for(100) ==
              DRAK_OVERLAY_YELLOW);
        CHECK(drak_overlay_index_for(120) == DRAK_OVERLAY_CYAN);
        CHECK(drak_overlay_index_for(15) == 15);
        CHECK(drak_overlay_index_for(200) == 200);
    }
#ifdef DRAKKHEN_TEST_HAVE_SDL2
    /* The game draws its own pointer arrow, so the OS
     * cursor must be hidden in the window (no double
     * cursor); shutdown below re-enables it. */
    CHECK(SDL_ShowCursor(SDL_QUERY) == SDL_DISABLE);
#endif
    drak_script_clear();
    n = drain(evs, 32);
    CHECK(n == 0);

    /* NULL event pointer is a clean false in both builds. */
    CHECK(!drak_poll_event(NULL));

    /* Scripted input: delivery, held-key set, tap timing. */
    {
        drak_event ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = DRAK_EVENT_KEY_DOWN;
        ev.key = DRAK_KEY_RETURN;
        CHECK(drak_script_inject(&ev));
        n = drain(evs, 32);
        CHECK(n == 1);
        CHECK(evs[0].type == DRAK_EVENT_KEY_DOWN);
        CHECK(evs[0].key == DRAK_KEY_RETURN);
        CHECK(drak_key_is_down(DRAK_KEY_RETURN));
        ev.type = DRAK_EVENT_KEY_UP;
        CHECK(drak_script_inject(&ev));
        n = drain(evs, 32);
        CHECK(n == 1 && evs[0].type == DRAK_EVENT_KEY_UP);
        CHECK(!drak_key_is_down(DRAK_KEY_RETURN));
        CHECK(!drak_key_is_down(DRAK_KEY_NONE));
        /* Key 0 is never a held key in either build. */
        drak_script_set_key(DRAK_KEY_NONE, 1);
        CHECK(!drak_key_is_down(DRAK_KEY_NONE));
        CHECK(!drak_script_input_active());
        CHECK(!drak_key_is_down(-1));
        CHECK(!drak_key_is_down(100000));
    }
    drak_script_clear();

    /* Headless pacing sleep is a no-op; ticks are monotonic. */
    {
        uint32_t t0 = drak_ticks_ms();
        drak_sleep_ms(50);
        CHECK(drak_ticks_ms() - t0 < 50);
        CHECK(drak_ticks_ms() >= t0);
    }

    /* Microsecond pacing clock + sleep-until: monotonic,
     * sub-millisecond resolution (not a whole-ms read scaled
     * up), a past deadline returns at once, and headless /
     * scripted sleep-until is a no-op like drak_sleep_ms. */
    {
        uint64_t u0 = drak_ticks_us();
        uint64_t u1 = drak_ticks_us();
        int saw_sub_ms = 0;
        int i;
        CHECK(u1 >= u0);
        for (i = 0; i < 200000 && !saw_sub_ms; i++) {
            uint64_t u = drak_ticks_us();
            CHECK(u >= u1);
            u1 = u;
            if (u % 1000u != 0)
                saw_sub_ms = 1;
        }
        CHECK(saw_sub_ms);
        u0 = drak_ticks_us();
        drak_sleep_until_us(u0 - 1000u); /* past: no wait */
        CHECK(drak_ticks_us() - u0 < 50000u);
        u0 = drak_ticks_us();
        drak_sleep_until_us(u0 + 50000u); /* headless: no-op */
        CHECK(drak_ticks_us() - u0 < 50000u);
        drak_platform_set_headless(0);
        drak_script_set_key(DRAK_KEY_SPACE, 1);
        u0 = drak_ticks_us();
        drak_sleep_until_us(u0 + 50000u); /* scripted: no-op */
        CHECK(drak_ticks_us() - u0 < 50000u);
        drak_script_clear();
        /* Real wait: lands on the deadline, not a whole
         * millisecond (or a timer tick) past it.  Bounds are
         * loose for loaded CI: at least most of the interval,
         * and well under the old rounded-up-ms + overshoot
         * worst case for a 12 ms wait. */
        u0 = drak_ticks_us();
        drak_sleep_until_us(u0 + 12000u);
        u1 = drak_ticks_us();
        CHECK(u1 - u0 >= 11000u);
        CHECK(u1 - u0 < 30000u);
        drak_platform_set_headless(1);
    }

    /* Input-wait sleep: no-op while headless or while
     * scripted input is active (pump-counted schedules must not
     * sleep), a real sleep otherwise. */
    {
        uint32_t t0;
        CHECK(!drak_script_input_active());
        t0 = drak_ticks_ms();
        drak_input_wait_sleep_ms(50); /* headless: no-op */
        CHECK(drak_ticks_ms() - t0 < 50);
        drak_platform_set_headless(0);
        drak_script_set_key(DRAK_KEY_SPACE, 1);
        CHECK(drak_script_input_active());
        t0 = drak_ticks_ms();
        drak_input_wait_sleep_ms(50); /* scripted: no-op */
        CHECK(drak_ticks_ms() - t0 < 50);
        t0 = drak_ticks_ms();
        drak_sleep_ms(50); /* scripted pacing: also no-op */
        CHECK(drak_ticks_ms() - t0 < 50);
        drak_script_clear();
        CHECK(!drak_script_input_active());
        t0 = drak_ticks_ms();
        drak_input_wait_sleep_ms(20); /* real wait: sleeps */
        CHECK(drak_ticks_ms() - t0 >= 10);
        drak_platform_set_headless(1);
    }

#ifdef DRAKKHEN_TEST_HAVE_SDL2
    /* Keyboard mapping, incl. the additions: keypad
     * Enter/digits, '-' and '.' (creator name entry).  Unmapped
     * keys and key repeats produce no event at all. */
    push_key(SDL_SCANCODE_A, 1, 0, 0);
    push_key(SDL_SCANCODE_A, 0, 0, 0);
    push_key(SDL_SCANCODE_KP_ENTER, 1, 0, 0);
    push_key(SDL_SCANCODE_KP_ENTER, 0, 0, 0);
    push_key(SDL_SCANCODE_KP_1, 1, 0, 0);
    push_key(SDL_SCANCODE_KP_1, 0, 0, 0);
    push_key(SDL_SCANCODE_KP_0, 1, 0, 0);
    push_key(SDL_SCANCODE_KP_0, 0, 0, 0);
    push_key(SDL_SCANCODE_MINUS, 1, 0, 0);
    push_key(SDL_SCANCODE_MINUS, 0, 0, 0);
    push_key(SDL_SCANCODE_PERIOD, 1, 0, 0);
    push_key(SDL_SCANCODE_PERIOD, 0, 0, 0);
    push_key(SDL_SCANCODE_KP_PERIOD, 1, 0, 0);
    push_key(SDL_SCANCODE_KP_PERIOD, 0, 0, 0);
    push_key(SDL_SCANCODE_CAPSLOCK, 1, 0, 0);
    push_key(SDL_SCANCODE_CAPSLOCK, 0, 0, 0);
    push_key(SDL_SCANCODE_UP, 1, 0, 0);
    push_key(SDL_SCANCODE_UP, 1, 1, 0); /* repeat: suppressed */
    push_key(SDL_SCANCODE_UP, 0, 0, 0);
    n = drain(evs, 32);
    CHECK(n == 16); /* 7 mapped pairs + Up pair; CapsLock/repeat none */
    if (n == 16) {
        CHECK(evs[0].key == 'a' && evs[1].key == 'a');
        CHECK(evs[2].key == DRAK_KEY_RETURN);
        CHECK(evs[3].key == DRAK_KEY_RETURN);
        CHECK(evs[4].key == '1' && evs[6].key == '0');
        CHECK(evs[8].key == '-' && evs[10].key == '.');
        CHECK(evs[12].key == '.');
        CHECK(evs[14].key == DRAK_KEY_UP);
        CHECK(evs[14].type == DRAK_EVENT_KEY_DOWN);
        CHECK(evs[15].key == DRAK_KEY_UP);
        CHECK(evs[15].type == DRAK_EVENT_KEY_UP);
    }

    /* Mouse scaling at the default 960x600 (3x, no bars) and
     * clamping outside the window. */
    push_motion(0, 0);
    push_motion(480, 300);
    push_motion(959, 599);
    push_motion(2000, -50);
    n = drain(evs, 32);
    CHECK(n == 4);
    if (n == 4) {
        CHECK(evs[0].mouse_x == 0 && evs[0].mouse_y == 0);
        CHECK(evs[1].mouse_x == 160 && evs[1].mouse_y == 100);
        CHECK(evs[2].mouse_x == 319 && evs[2].mouse_y == 199);
        CHECK(evs[3].mouse_x == 319 && evs[3].mouse_y == 0);
    }

    /* Side buttons are swallowed, not emitted as button 4/5
     * (the engine read those as right clicks).  Middle is kept. */
    push_button(SDL_BUTTON_X1, 1, 480, 300);
    push_button(SDL_BUTTON_X1, 0, 480, 300);
    push_button(SDL_BUTTON_X2, 1, 480, 300);
    push_button(SDL_BUTTON_X2, 0, 480, 300);
    push_button(SDL_BUTTON_MIDDLE, 1, 480, 300);
    push_button(SDL_BUTTON_MIDDLE, 0, 480, 300);
    n = drain(evs, 32);
    CHECK(n == 2);
    if (n == 2) {
        CHECK(evs[0].mouse_button == 2 && evs[0].mouse_pressed);
        CHECK(evs[1].mouse_button == 2 && !evs[1].mouse_pressed);
    }

    /* Focus loss synthesises releases for held key + button and
     * clears the mouse state; a second focus loss is a no-op. */
    push_key(SDL_SCANCODE_SPACE, 1, 0, 0);
    push_button(SDL_BUTTON_LEFT, 1, 480, 300);
    n = drain(evs, 32);
    CHECK(n == 2);
    {
        int x, y;
        uint32_t b;
        drak_mouse_state(&x, &y, &b);
        CHECK(b == 1u);
    }
    push_window(SDL_WINDOWEVENT_FOCUS_LOST);
    n = drain(evs, 32);
    CHECK(n == 2);
    if (n == 2) {
        CHECK(evs[0].type == DRAK_EVENT_KEY_UP);
        CHECK(evs[0].key == DRAK_KEY_SPACE);
        CHECK(evs[1].type == DRAK_EVENT_MOUSE_BUTTON);
        CHECK(evs[1].mouse_button == 1 && !evs[1].mouse_pressed);
    }
    {
        int x, y;
        uint32_t b;
        drak_mouse_state(&x, &y, &b);
        CHECK(b == 0u);
    }
    push_window(SDL_WINDOWEVENT_FOCUS_LOST);
    n = drain(evs, 32);
    CHECK(n == 0);
    /* Late real releases after the synthetic ones are delivered
     * as harmless duplicates. */
    push_key(SDL_SCANCODE_SPACE, 0, 0, 0);
    push_button(SDL_BUTTON_LEFT, 0, 480, 300);
    n = drain(evs, 32);
    CHECK(n == 2);

    /* Focus loss with more held inputs than the old
     * 128-entry synthetic-release queue: every release
     * must be delivered, none dropped.  Scripted key
     * codes fill the held table the same way the SDL
     * path does (track_scripted_event). */
    {
        static drak_event many[256];
        int i;
        for (i = 1; i <= 200; i++) {
            drak_event ev;
            memset(&ev, 0, sizeof(ev));
            ev.type = DRAK_EVENT_KEY_DOWN;
            ev.key = i;
            CHECK(drak_script_inject(&ev));
        }
        for (i = 1; i <= 3; i++) {
            drak_event ev;
            memset(&ev, 0, sizeof(ev));
            ev.type = DRAK_EVENT_MOUSE_BUTTON;
            ev.mouse_button = i;
            ev.mouse_pressed = 1;
            CHECK(drak_script_inject(&ev));
        }
        n = drain(many, 256);
        CHECK(n == 203);
        push_window(SDL_WINDOWEVENT_FOCUS_LOST);
        n = drain(many, 256);
        CHECK(n == 203);
        if (n == 203) {
            CHECK(many[0].type == DRAK_EVENT_KEY_UP &&
                  many[0].key == 1);
            CHECK(many[199].type == DRAK_EVENT_KEY_UP &&
                  many[199].key == 200);
            CHECK(many[200].type == DRAK_EVENT_MOUSE_BUTTON &&
                  many[200].mouse_button == 1 &&
                  !many[200].mouse_pressed);
            CHECK(many[202].type == DRAK_EVENT_MOUSE_BUTTON &&
                  many[202].mouse_button == 3 &&
                  !many[202].mouse_pressed);
        }
        drak_script_clear();
    }

    /* F11 / Alt+Enter are consumed by the platform (fullscreen
     * toggle; a no-op headless), never delivered to the game. */
    push_key(SDL_SCANCODE_F11, 1, 0, 0);
    push_key(SDL_SCANCODE_F11, 0, 0, 0);
    push_key(SDL_SCANCODE_RETURN, 1, 0, KMOD_LALT);
    push_key(SDL_SCANCODE_RETURN, 0, 0, KMOD_LALT);
    n = drain(evs, 32);
    CHECK(n == 0);
    /* Plain Return still reaches the game. */
    push_key(SDL_SCANCODE_RETURN, 1, 0, 0);
    push_key(SDL_SCANCODE_RETURN, 0, 0, 0);
    n = drain(evs, 32);
    CHECK(n == 2);
    /* Enter pressed before Alt: the Alt-modified release is
     * delivered, not consumed, or Return stays held forever. */
    push_key(SDL_SCANCODE_RETURN, 1, 0, 0);
    n = drain(evs, 32);
    CHECK(n == 1 && evs[0].type == DRAK_EVENT_KEY_DOWN);
    push_key(SDL_SCANCODE_RETURN, 0, 0, KMOD_LALT);
    n = drain(evs, 32);
    CHECK(n == 1 && evs[0].type == DRAK_EVENT_KEY_UP &&
          evs[0].key == DRAK_KEY_RETURN);
    /* A motion event's button mask is the held level: a
     * release outside the window clears the mask. */
    push_button(SDL_BUTTON_LEFT, 1, 480, 300);
    n = drain(evs, 32);
    CHECK(n == 1);
    {
        int mx, my;
        uint32_t buttons = 0;
        SDL_Event e;
        drak_mouse_state(&mx, &my, &buttons);
        CHECK(buttons == 1u);
        memset(&e, 0, sizeof(e));
        e.type = SDL_MOUSEMOTION;
        e.motion.x = 480;
        e.motion.y = 300;
        e.motion.state = 0; /* released outside */
        SDL_PushEvent(&e);
        n = drain(evs, 32);
        CHECK(n == 1 && evs[0].type == DRAK_EVENT_MOUSE_MOVE);
        drak_mouse_state(&mx, &my, &buttons);
        CHECK(buttons == 0u);
    }

    /* Resize: the window is resizable, and mouse mapping follows
     * the letterbox (1280x600 -> 3x picture centred, 160px bars;
     * bar positions clamp to the edge). */
    {
        SDL_Window *win = SDL_GetKeyboardFocus();
        if (!win)
            win = SDL_GetMouseFocus();
        CHECK(win != NULL);
        if (win) {
            int w = 0, h = 0;
            CHECK(SDL_GetWindowFlags(win) & SDL_WINDOW_RESIZABLE);
            SDL_SetWindowSize(win, 1280, 600);
            SDL_GetWindowSize(win, &w, &h);
            CHECK(w == 1280 && h == 600);
            n = drain(evs, 32); /* resize notifications: no events */
            CHECK(n == 0);
            push_motion(0, 300);    /* in the left bar */
            push_motion(160, 300);  /* picture left edge */
            push_motion(640, 300);  /* centre */
            push_motion(1119, 300); /* picture right edge */
            push_motion(1279, 300); /* in the right bar */
            n = drain(evs, 32);
            CHECK(n == 5);
            if (n == 5) {
                CHECK(evs[0].mouse_x == 0);
                CHECK(evs[1].mouse_x == 0);
                CHECK(evs[2].mouse_x == 160);
                CHECK(evs[3].mouse_x == 319);
                CHECK(evs[4].mouse_x == 319);
                CHECK(evs[2].mouse_y == 100);
            }
            SDL_SetWindowSize(win, 960, 600);
            n = drain(evs, 32);
            CHECK(n == 0);
        }
    }

    /* Presented-pixel readback: the palette ->
     * packed-RGBA8888 -> streaming-texture -> RenderCopy ->
     * RenderPresent path, read back with SDL_RenderReadPixels.
     * This is the coverage whose absence let the bug
     * ship (texture created as SDL_PIXELFORMAT_RGBA32, i.e.
     * ABGR8888 on little-endian, while pixels are packed
     * R<<24|G<<16|B<<8|A: index 1 below would have read back
     * 0xFF5634FF instead of 0x123456FF).
     *
     * drak_present() is a no-op while headless (
     * pacing), so clear the flag for this section only: the
     * dummy video/audio drivers were already selected at init,
     * so the window/renderer stay dummy/software and no display
     * is needed.  Assertions run only under that precondition --
     * after SDL_RenderPresent a real GPU back buffer is
     * undefined -- and are skipped (not failed) if the
     * environment overrode the dummy driver.  The flag is
     * restored before the joystick section's shutdown/init. */
    {
        SDL_Window *win = SDL_GetKeyboardFocus();
        SDL_Renderer *ren;
        SDL_RendererInfo info;
        const char *driver;
        if (!win)
            win = SDL_GetMouseFocus();
        CHECK(win != NULL);
        ren = win ? SDL_GetRenderer(win) : NULL;
        CHECK(ren != NULL);
        driver = SDL_GetCurrentVideoDriver();
        memset(&info, 0, sizeof(info));
        if (ren)
            CHECK(SDL_GetRendererInfo(ren, &info) == 0);
        if (ren && driver && strcmp(driver, "dummy") == 0 &&
            (info.flags & SDL_RENDERER_SOFTWARE)) {
            /* Every channel distinct where it matters, so any
             * channel swap/saturation is visible.  Window is
             * 960x600 here: 3x picture, no bars, framebuffer
             * pixel i covers window x 3i..3i+2. */
            static const drak_color pal[6] = {
                {0x0A, 0x14, 0x1E}, {0x12, 0x34, 0x56},
                {0xFF, 0x00, 0x00}, {0x00, 0xFF, 0x00},
                {0x00, 0x00, 0xFF}, {0xFF, 0xFF, 0xFF}
            };
            static const uint32_t want[6] = {
                0x0A141EFFu, 0x123456FFu, 0xFF0000FFu,
                0x00FF00FFu, 0x0000FFFFu, 0xFFFFFFFFu
            };
            uint8_t *fb = drak_framebuffer();
            uint32_t px = 0;
            int i;
            drak_set_palette(pal, 0, 6);
            memset(fb, 0, DRAK_VIDEO_SIZE);
            for (i = 0; i < 6; i++)
                fb[i] = (uint8_t)i;
            drak_platform_set_headless(0);
            drak_present();
            for (i = 0; i < 6; i++) {
                CHECK(read_pixel(ren, 3 * i + 1, 1,
                                 SDL_PIXELFORMAT_RGBA8888, &px));
                CHECK(px == want[i]);
            }
            /* Same pixel in ABGR8888 (= RGBA32 little-endian)
             * pins the byte order, not just the channels. */
            CHECK(read_pixel(ren, 4, 1, SDL_PIXELFORMAT_ABGR8888,
                             &px));
            CHECK(px == 0xFF563412u);
            /* Unchanged present (cached-upload path)
             * still redraws the resident texture. */
            drak_present();
            CHECK(read_pixel(ren, 4, 1, SDL_PIXELFORMAT_RGBA8888,
                             &px));
            CHECK(px == 0x123456FFu);
            /* Palette-only change re-uploads. */
            {
                drak_color c = {0xA1, 0xB2, 0xC3};
                drak_set_palette(&c, 1, 1);
            }
            drak_present();
            CHECK(read_pixel(ren, 4, 1, SDL_PIXELFORMAT_RGBA8888,
                             &px));
            CHECK(px == 0xA1B2C3FFu);
            /* Framebuffer-only change re-uploads. */
            fb[1] = 2;
            drak_present();
            CHECK(read_pixel(ren, 4, 1, SDL_PIXELFORMAT_RGBA8888,
                             &px));
            CHECK(px == 0xFF0000FFu);
            /* Letterbox: 1280x600 -> 3x picture centred, 160px
             * black bars; present redraws from the resident
             * texture after the resize. */
            SDL_SetWindowSize(win, 1280, 600);
            drak_present();
            CHECK(read_pixel(ren, 0, 300,
                             SDL_PIXELFORMAT_RGBA8888, &px));
            CHECK(px == 0x000000FFu);
            CHECK(read_pixel(ren, 159, 300,
                             SDL_PIXELFORMAT_RGBA8888, &px));
            CHECK(px == 0x000000FFu);
            CHECK(read_pixel(ren, 161, 1,
                             SDL_PIXELFORMAT_RGBA8888, &px));
            CHECK(px == 0x0A141EFFu);
            CHECK(read_pixel(ren, 164, 1,
                             SDL_PIXELFORMAT_RGBA8888, &px));
            CHECK(px == 0xFF0000FFu);
            CHECK(read_pixel(ren, 1120, 300,
                             SDL_PIXELFORMAT_RGBA8888, &px));
            CHECK(px == 0x000000FFu);
            SDL_SetWindowSize(win, 960, 600);
            n = drain(evs, 32);
            CHECK(n == 0);
            drak_platform_set_headless(1);
        } else {
            /* CTest sets the dummy drivers, so under that
             * setting a non-dummy/non-software renderer means
             * the readback check silently did not run. */
            const char *want = getenv("SDL_VIDEODRIVER");
            printf("test_platform_input: present readback skipped "
                   "(driver=%s renderer=%s; needs dummy+software)\n",
                   driver ? driver : "(null)",
                   info.name ? info.name : "(null)");
            CHECK(!(want && strcmp(want, "dummy") == 0));
        }
    }
#endif /* DRAKKHEN_TEST_HAVE_SDL2 */

    /* Joystick: calibration validation/storage,
     * axis deadzone mapping, scripted level poll.  Runs in
     * both builds; the SDL2 build adds a virtual stick. */
    {
        drak_joystick_calibration_t cal = {
            -30000, -28000, 1000, -500, 31000, 29000
        };
        drak_joystick_calibration_t bad = cal;
        drak_joystick_calibration_t got;
        drak_joystick_state_t joy = {0, 0, 0};

        CHECK(drak_joystick_set_calibration(NULL));
        CHECK(!drak_joystick_get_calibration(&got));
        CHECK(!drak_joystick_poll(NULL));
        bad.center_x = bad.min_x; /* not strictly increasing */
        CHECK(!drak_joystick_set_calibration(&bad));
        CHECK(!drak_joystick_get_calibration(&got));
        CHECK(drak_joystick_set_calibration(&cal));
        CHECK(drak_joystick_get_calibration(&got));
        CHECK(got.center_x == 1000 && got.max_y == 29000);
        /* Deadzone: quarter travel each side of centre.
         * X: centre 1000, low dead 7750, high dead 7500. */
        joy.axis_x = 1000; joy.axis_y = -500;
        CHECK(drak_joystick_dir_bits(&joy, &cal) == 0);
        joy.axis_x = 1000 - 7750;
        CHECK(drak_joystick_dir_bits(&joy, &cal) == 0x04u);
        joy.axis_x = 1000 - 7749;
        CHECK(drak_joystick_dir_bits(&joy, &cal) == 0);
        joy.axis_x = 1000 + 7500;
        CHECK(drak_joystick_dir_bits(&joy, &cal) == 0x08u);
        /* Y: centre -500, low dead 6875, high dead 7375. */
        joy.axis_x = 1000; joy.axis_y = -500 - 6875;
        CHECK(drak_joystick_dir_bits(&joy, &cal) == 0x01u);
        joy.axis_y = -500 + 7375;
        CHECK(drak_joystick_dir_bits(&joy, &cal) == 0x02u);
        /* Button 1 adds dir bit 0x80; button 2 adds none. */
        joy.axis_y = -500; joy.buttons = 1;
        CHECK(drak_joystick_dir_bits(&joy, &cal) == 0x80u);
        joy.buttons = 2;
        CHECK(drak_joystick_dir_bits(&joy, &cal) == 0);
        CHECK(drak_joystick_dir_bits(NULL, &cal) == 0);
        /* Uncalibrated mapping: centre 0, deadzone 8192. */
        joy.buttons = 0; joy.axis_x = -8192; joy.axis_y = 8192;
        CHECK(drak_joystick_dir_bits(&joy, NULL) == 0x06u);
        joy.axis_x = -8191; joy.axis_y = 8191;
        CHECK(drak_joystick_dir_bits(&joy, NULL) == 0);
        /* Scripted level counts as present in both builds. */
        drak_script_set_joystick(1, -20000, 20000, 3);
        CHECK(drak_joystick_poll(&joy));
        CHECK(joy.axis_x == -20000 && joy.axis_y == 20000 &&
              joy.buttons == 3u);
        drak_script_clear();
        /* Calibration survives shutdown/init (session state). */
        drak_platform_shutdown();
        CHECK(drak_joystick_get_calibration(&got));
        CHECK(drak_platform_init("test_platform_input", 3) == 0);
        CHECK(drak_joystick_get_calibration(&got));
        CHECK(drak_joystick_set_calibration(NULL));
        CHECK(!drak_joystick_get_calibration(&got));
    }

    /* Scheduled joystick levels: press-hold-release
     * by pump count.  This unit test drives the pump counter
     * directly; the engine/creator tests drive it through
     * their pumps.  Level assertions go through
     * drak_script_joystick_poll so a real stick in the SDL2
     * build cannot leak in; the production poll is checked
     * while a scripted level is present (it wins in both
     * builds). */
    {
        drak_joystick_state_t joy = {0, 0, 0};
        int i;

        drak_script_clear();
        CHECK(!drak_script_input_active());
        /* Press on pump 1, axis move on pump 2, centred
         * release on pump 4: held through pump 3. */
        CHECK(drak_script_set_joystick_delayed(1, 1, 20000, 0, 2));
        CHECK(drak_script_set_joystick_delayed(2, 1, -20000,
                                               20000, 3));
        CHECK(drak_script_set_joystick_delayed(4, 1, 0, 0, 0));
        CHECK(drak_script_input_active()); /* pending, not present */
        CHECK(!drak_script_joystick_poll(&joy));
        drak_script_begin_pump(); /* pump 1: press edge */
        CHECK(drak_script_joystick_poll(&joy));
        CHECK(joy.axis_x == 20000 && joy.axis_y == 0 &&
              joy.buttons == 2u);
        CHECK(drak_joystick_poll(&joy) && joy.buttons == 2u);
        drak_script_begin_pump(); /* pump 2: axis/button move */
        CHECK(drak_script_joystick_poll(&joy));
        CHECK(joy.axis_x == -20000 && joy.axis_y == 20000 &&
              joy.buttons == 3u);
        drak_script_begin_pump(); /* pump 3: still held */
        CHECK(drak_script_joystick_poll(&joy));
        CHECK(joy.buttons == 3u);
        drak_script_begin_pump(); /* pump 4: release edge */
        CHECK(drak_script_joystick_poll(&joy));
        CHECK(joy.axis_x == 0 && joy.axis_y == 0 &&
              joy.buttons == 0u);
        CHECK(drak_script_input_active()); /* present, centred */

        /* An immediate set does not cancel a pending entry. */
        CHECK(drak_script_set_joystick_delayed(2, 1, 0, 0, 0));
        drak_script_set_joystick(1, 20000, 0, 2);
        drak_script_begin_pump();
        CHECK(drak_script_joystick_poll(&joy) &&
              joy.buttons == 2u);
        drak_script_begin_pump();
        CHECK(drak_script_joystick_poll(&joy) &&
              joy.buttons == 0u);

        /* pumps<=0 is due at once, visible between pumps;
         * present=0 scheduled removes the stick. */
        CHECK(drak_script_set_joystick_delayed(0, 1, 1000, -1000,
                                               1));
        CHECK(drak_script_joystick_poll(&joy));
        CHECK(joy.axis_x == 1000 && joy.buttons == 1u);
        CHECK(drak_script_set_joystick_delayed(1, 0, 0, 0, 0));
        CHECK(drak_script_joystick_poll(&joy)); /* not yet due */
        drak_script_begin_pump();
        CHECK(!drak_script_joystick_poll(&joy));
        CHECK(!drak_script_input_active());

        /* Same-pump entries: last scheduled wins, the earlier
         * level is never observed.  A sooner-due entry is not
         * blocked behind a later one scheduled before it. */
        drak_script_clear();
        CHECK(drak_script_set_joystick_delayed(3, 1, 0, 0, 0));
        CHECK(drak_script_set_joystick_delayed(1, 1, 20000, 0, 2));
        CHECK(drak_script_set_joystick_delayed(1, 1, -20000, 0, 1));
        drak_script_begin_pump();
        CHECK(drak_script_joystick_poll(&joy));
        CHECK(joy.axis_x == -20000 && joy.buttons == 1u);
        drak_script_begin_pump();
        CHECK(drak_script_joystick_poll(&joy) &&
              joy.buttons == 1u);
        drak_script_begin_pump();
        CHECK(drak_script_joystick_poll(&joy) &&
              joy.buttons == 0u);

        /* Clear drops pending entries (and the counter). */
        CHECK(drak_script_set_joystick_delayed(1, 1, 20000, 0, 3));
        drak_script_clear();
        CHECK(!drak_script_input_active());
        drak_script_begin_pump();
        drak_script_begin_pump();
        CHECK(!drak_script_joystick_poll(&joy));

        /* Queue capacity: 256 pending entries, then false. */
        drak_script_clear();
        for (i = 0; i < 256; i++)
            CHECK(drak_script_set_joystick_delayed(1000, 1, 0, 0,
                                                   0));
        CHECK(!drak_script_set_joystick_delayed(1000, 1, 0, 0, 0));
        drak_script_clear();
        CHECK(!drak_script_input_active());

        /* An event delay that would overflow the pump
         * counter is refused (signed-overflow UB pre-fix, UBSan),
         * mirroring the joystick scheduler. */
        {
            drak_event ev;
            memset(&ev, 0, sizeof(ev));
            ev.type = DRAK_EVENT_KEY_DOWN;
            ev.key = 'A';
            drak_script_clear();
            drak_script_begin_pump();
            CHECK(!drak_script_inject_delayed(&ev, INT_MAX));
            CHECK(!drak_script_input_active());
            CHECK(drak_script_inject_delayed(&ev, 1));
            drak_script_clear();
        }
    }

#ifdef DRAKKHEN_TEST_HAVE_SDL2
#if SDL_VERSION_ATLEAST(2, 0, 14)
    /* Virtual joystick under the dummy drivers: attach, set
     * axes/buttons, poll through the production path, detach.
     * (Skipped silently if the dummy environment refuses.) */
    {
        int idx = SDL_JoystickAttachVirtual(
            SDL_JOYSTICK_TYPE_GAMECONTROLLER, 2, 2, 0);
        if (idx >= 0) {
            SDL_Joystick *vj = SDL_JoystickOpen(idx);
            drak_joystick_state_t joy;
            drak_event evs2[8];
            CHECK(vj != NULL);
            if (vj) {
                CHECK(SDL_JoystickSetVirtualAxis(vj, 0, -32768) == 0);
                CHECK(SDL_JoystickSetVirtualAxis(vj, 1, 32767) == 0);
                CHECK(SDL_JoystickSetVirtualButton(vj, 0, 1) == 0);
                CHECK(SDL_JoystickSetVirtualButton(vj, 1, 0) == 0);
                /* Let the platform see the hotplug event. */
                drain(evs2, 8);
                CHECK(drak_joystick_poll(&joy));
                CHECK(joy.axis_x == -32768 && joy.axis_y == 32767);
                CHECK(joy.buttons == 1u);
                SDL_JoystickClose(vj);
            }
            CHECK(SDL_JoystickDetachVirtual(idx) == 0);
            drain(evs2, 8);
        }
    }
#endif
#endif

    /* Scripted mouse updates mouse state in both
     * builds (SDL used to leave it stale), and re-init resets
     * it (stub used to keep it). */
    {
        drak_event ev;
        int mx = -1, my = -1;
        uint32_t buttons = 0;
        memset(&ev, 0, sizeof(ev));
        ev.type = DRAK_EVENT_MOUSE_BUTTON;
        ev.mouse_pressed = true;
        ev.mouse_x = 123;
        ev.mouse_y = 45;
        ev.mouse_button = 1;
        CHECK(drak_script_inject(&ev));
        n = drain(evs, 32);
        CHECK(n == 1);
        drak_mouse_state(&mx, &my, &buttons);
        CHECK(mx == 123 && my == 45 && buttons == 1u);
        ev.mouse_pressed = false;
        CHECK(drak_script_inject(&ev));
        n = drain(evs, 32);
        drak_mouse_state(&mx, &my, &buttons);
        CHECK(buttons == 0u);
        drak_script_clear();
        CHECK(drak_platform_init("test_platform_input", 3) == 0);
        drak_mouse_state(&mx, &my, &buttons);
        CHECK(mx == 0 && my == 0 && buttons == 0u);
        /* Scripted buttons outside the defined 1-3 range do
         * not set mouse-state bits in either build. */
        ev.mouse_pressed = true;
        ev.mouse_button = 4;
        CHECK(drak_script_inject(&ev));
        n = drain(evs, 32);
        CHECK(n == 1);
        drak_mouse_state(&mx, &my, &buttons);
        CHECK(buttons == 0u);
        ev.mouse_pressed = false;
        CHECK(drak_script_inject(&ev));
        n = drain(evs, 32);
        CHECK(n == 1);
        drak_script_clear();
        /* Re-init shuts the previous sound engine down in
         * both builds: the driver does not survive it. */
        CHECK(drak_sound_init() == 0);
        CHECK(drak_sound_driver() != 0);
        CHECK(drak_platform_init("test_platform_input", 3) == 0);
        CHECK(drak_sound_driver() == 0);
    }
#ifndef _WIN32
    /* Backslash is a filename character on POSIX;
     * case-insensitive resolution must find "A\B.SAV" when
     * asked for "a\b.sav" instead of scanning directory "a". */
    {
        static const uint8_t data[4] = { 'n', 'e', 'w', '!' };
        uint8_t *got;
        size_t got_len = 0;
        (void)drak_remove_utf8("stage54\\B.SAV");
        CHECK(drak_write_file("stage54\\B.SAV", data, 4));
        got = drak_read_file("STAGE54\\b.sav", &got_len);
        CHECK(got != NULL && got_len == 4 &&
              memcmp(got, data, 4) == 0);
        free(got);
        (void)drak_remove_utf8("stage54\\B.SAV");
    }
#endif

    drak_platform_shutdown();
#if defined(DRAKKHEN_TEST_HAVE_SDL2)
    CHECK(SDL_ShowCursor(SDL_QUERY) == SDL_ENABLE);
#endif
#if defined(DRAKKHEN_TEST_HAVE_SDL2)
#if SDL_VERSION_ATLEAST(2, 24, 0)
    /* Turning headless off resets the dummy-driver hints the
     * headless init set, so a later interactive init in this
     * process does not keep opening dummy drivers. */
    drak_platform_set_headless(0);
    if (!getenv("SDL_VIDEODRIVER")) {
        const char *hint = SDL_GetHint(SDL_HINT_VIDEODRIVER);
        CHECK(hint == NULL || strcmp(hint, "dummy") != 0);
    }
#endif
#endif
    printf("test_platform_input: %d checks, %d failures\n", checks,
           failures);
    return failures ? 1 : 0;
}
