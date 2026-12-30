/* test_qol_settings.c -- QoL items 0+8: settings persistence
 * and the controls mapping layer.  Pure API tests plus a
 * headless platform init proving no cfg file is touched. */

#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L /* setenv/unsetenv */
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "drakkhen/platform.h"
#include "drakkhen/qol_settings.h"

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

static const char *k_path = "test_qol_settings.cfg";

static void write_text(const char *path, const char *text)
{
    FILE *f = fopen(path, "w");
    CHECK(f != NULL);
    if (f) {
        CHECK(fputs(text, f) >= 0);
        CHECK(fclose(f) == 0);
    }
}

static bool file_exists(const char *path)
{
    FILE *f = fopen(path, "r");
    if (f)
        fclose(f);
    return f != NULL;
}

int main(int argc, char **argv)
{
    if (argc > 1) {
        fprintf(stderr, "usage: %s\n", argv[0]);
        return 2;
    }
    qol_settings_t s, loaded;
    int i, key, x, y;
    char name[16];

    remove(k_path);

    /* Defaults reproduce the pre-QoL build exactly. */
    qol_settings_defaults(&s);
    CHECK(s.help.auto_combat); /* auto-combat on by default */
    CHECK(s.window_scale == 0); /* caller's scale (3) */
    CHECK(!s.fullscreen);
    CHECK(s.master_volume == 100);
    CHECK(!s.mute);
    CHECK(!s.controls.mouse_swap_buttons);
    CHECK(s.controls.pointer_speed_percent == 100);
    CHECK(s.controls.gamepad_enabled);
    CHECK(!s.controls.gamepad_use_controller);
    CHECK(s.controls.gamepad_axis_x == 0);
    CHECK(s.controls.gamepad_axis_y == 1);
    CHECK(s.controls.gamepad_button1 == 0);
    CHECK(s.controls.gamepad_button2 == 1);
    CHECK(s.controls.gamepad_deadzone == 0);
    for (i = 0; i < QOL_ACTION_COUNT; i++)
        CHECK(s.controls.key_binding[i] ==
              qol_controls_action_key((qol_action_t)i));

    /* Identity translation under defaults. */
    for (key = 0; key < 512; key++)
        CHECK(qol_controls_translate_key(&s.controls, key) == key);
    CHECK(qol_controls_translate_mouse_button(&s.controls, 1) == 1);
    CHECK(qol_controls_translate_mouse_button(&s.controls, 3) == 3);
    CHECK(qol_controls_translate_mouse_buttons(&s.controls, 7u) == 7u);

    /* Round-trip every field through the cfg file. */
    s.window_scale = 4;
    s.fullscreen = true;
    s.master_volume = 37;
    s.mute = true;
    s.controls.mouse_swap_buttons = true;
    s.controls.pointer_speed_percent = 150;
    s.controls.gamepad_enabled = false;
    s.controls.gamepad_use_controller = true;
    s.controls.gamepad_axis_x = 2;
    s.controls.gamepad_axis_y = 3;
    s.controls.gamepad_button1 = 4;
    s.controls.gamepad_button2 = 5;
    s.controls.gamepad_deadzone = 6000;
    s.controls.key_binding[QOL_ACTION_UP] = 'w';
    s.controls.key_binding[QOL_ACTION_DOWN] = 'z'; /* S reserved */
    s.controls.key_binding[QOL_ACTION_CONFIRM] = 'x';
    s.controls.key_binding[QOL_ACTION_BUTTON1] = 'b' /* F9 reserved original mute */;
    s.help.auto_combat = false; /* auto_combat=0 disables it */
    CHECK(qol_settings_save(k_path, &s));
    CHECK(qol_settings_load(k_path, &loaded));
    CHECK(loaded.window_scale == 4);
    CHECK(loaded.fullscreen);
    CHECK(loaded.master_volume == 37);
    CHECK(loaded.mute);
    CHECK(loaded.controls.mouse_swap_buttons);
    CHECK(loaded.controls.pointer_speed_percent == 150);
    CHECK(!loaded.controls.gamepad_enabled);
    CHECK(loaded.controls.gamepad_use_controller);
    CHECK(loaded.controls.gamepad_axis_x == 2);
    CHECK(loaded.controls.gamepad_axis_y == 3);
    CHECK(loaded.controls.gamepad_button1 == 4);
    CHECK(loaded.controls.gamepad_button2 == 5);
    CHECK(loaded.controls.gamepad_deadzone == 6000);
    CHECK(!loaded.help.auto_combat);
    CHECK(loaded.controls.key_binding[QOL_ACTION_UP] == 'w');
    CHECK(loaded.controls.key_binding[QOL_ACTION_DOWN] == 'z');
    CHECK(loaded.controls.key_binding[QOL_ACTION_CONFIRM] == 'x');
    CHECK(loaded.controls.key_binding[QOL_ACTION_BUTTON1] ==
          'b' /* F9 reserved original mute */);
    CHECK(loaded.controls.key_binding[QOL_ACTION_LEFT] ==
          DRAK_KEY_LEFT);

    /* Remapped translation: bound key acts, old canonical
     * key is suppressed, unrelated keys pass through. */
    CHECK(qol_controls_translate_key(&loaded.controls, 'w') ==
          DRAK_KEY_UP);
    CHECK(qol_controls_translate_key(&loaded.controls,
                                     DRAK_KEY_UP) ==
          DRAK_KEY_NONE);
    CHECK(qol_controls_translate_key(&loaded.controls, 'o') == 'o');
    CHECK(qol_controls_translate_key(&loaded.controls,
                                     DRAK_KEY_LEFT) ==
          DRAK_KEY_LEFT);
    /* Swapping two actions swaps them. */
    qol_settings_defaults(&s);
    s.controls.key_binding[QOL_ACTION_UP] = DRAK_KEY_DOWN;
    s.controls.key_binding[QOL_ACTION_DOWN] = DRAK_KEY_UP;
    qol_settings_sanitize(&s);
    CHECK(qol_controls_translate_key(&s.controls, DRAK_KEY_UP) ==
          DRAK_KEY_DOWN);
    CHECK(qol_controls_translate_key(&s.controls, DRAK_KEY_DOWN) ==
          DRAK_KEY_UP);

    /* Mouse swap: left/right only. */
    qol_settings_defaults(&s);
    s.controls.mouse_swap_buttons = true;
    CHECK(qol_controls_translate_mouse_button(&s.controls, 1) == 3);
    CHECK(qol_controls_translate_mouse_button(&s.controls, 2) == 2);
    CHECK(qol_controls_translate_mouse_button(&s.controls, 3) == 1);
    CHECK(qol_controls_translate_mouse_buttons(&s.controls, 1u) == 4u);
    CHECK(qol_controls_translate_mouse_buttons(&s.controls, 4u) == 1u);
    CHECK(qol_controls_translate_mouse_buttons(&s.controls, 7u) == 7u);

    /* Missing file / disabled path: defaults, false. */
    remove(k_path);
    CHECK(!qol_settings_load(k_path, &loaded));
    CHECK(loaded.master_volume == 100);
    CHECK(loaded.window_scale == 0);
    CHECK(!qol_settings_load("", &loaded));
    CHECK(!qol_settings_save("", &s));
    CHECK(!qol_settings_load(k_path, NULL));
    CHECK(!qol_settings_save(k_path, NULL));

    /* Hand-edited file: comments, whitespace, unknown keys,
     * invalid values ignored, out-of-range values clamped. */
    write_text(k_path,
               "# comment\n"
               "; another\n"
               "\n"
               " window_scale = 99 \n"
               "master_volume=-5\n"
               "mute=yes\n"
               "fullscreen=maybe\n"
               "pointer_speed_percent=10\n"
               "future_setting=123\n"
               "key_up = i\n"
               "key_down=nonsense\n"
               "key_nope=w\n"
               "garbage line\n");
    CHECK(qol_settings_load(k_path, &loaded));
    CHECK(loaded.window_scale == 8);       /* clamped */
    CHECK(loaded.master_volume == 0);      /* clamped */
    CHECK(loaded.mute);
    CHECK(!loaded.fullscreen);             /* invalid: default */
    CHECK(loaded.controls.pointer_speed_percent == 50);
    CHECK(loaded.controls.key_binding[QOL_ACTION_UP] == 'i');
    CHECK(loaded.controls.key_binding[QOL_ACTION_DOWN] ==
          DRAK_KEY_DOWN);

    /* An over-long line is skipped whole; its tail
     * must not parse as a fresh key=value. */
    {
        FILE *f = fopen(k_path, "w");
        int i;
        CHECK(f != NULL);
        if (f) {
            for (i = 0; i < 600; i++) fputc('x', f);
            fputs("wait_ticks=99\nwait_ticks=42\n", f);
            fclose(f);
        }
        CHECK(qol_settings_load(k_path, &loaded));
        CHECK(loaded.help.wait_ticks == 42);
    }

    /* Duplicate bindings: first action wins, later reverts. */
    qol_settings_defaults(&s);
    s.controls.key_binding[QOL_ACTION_UP] = 'w';
    s.controls.key_binding[QOL_ACTION_DOWN] = 'w';
    s.controls.key_binding[QOL_ACTION_LEFT] = -1; /* invalid */
    qol_settings_sanitize(&s);
    CHECK(s.controls.key_binding[QOL_ACTION_UP] == 'w');
    CHECK(s.controls.key_binding[QOL_ACTION_DOWN] == DRAK_KEY_DOWN);
    CHECK(s.controls.key_binding[QOL_ACTION_LEFT] == DRAK_KEY_LEFT);

    /* Duplicates always distinct, QoL keys reserved. */
    qol_settings_defaults(&s);
    s.controls.key_binding[QOL_ACTION_UP] = DRAK_KEY_DOWN;
    s.controls.key_binding[QOL_ACTION_DOWN] = DRAK_KEY_DOWN;
    qol_settings_sanitize(&s);
    {
        int a, b, distinct = 1;
        for (a = 0; a < QOL_ACTION_COUNT; a++)
            for (b = a + 1; b < QOL_ACTION_COUNT; b++)
                if (s.controls.key_binding[a] ==
                    s.controls.key_binding[b])
                    distinct = 0;
        CHECK(distinct);
        CHECK(s.controls.key_binding[QOL_ACTION_UP] == DRAK_KEY_DOWN);
        CHECK(s.controls.key_binding[QOL_ACTION_DOWN] != DRAK_KEY_DOWN);
    }
    qol_settings_defaults(&s);
    s.controls.key_binding[QOL_ACTION_UP] = 'm';
    s.controls.key_binding[QOL_ACTION_DOWN] = '.';
    s.controls.key_binding[QOL_ACTION_LEFT] = DRAK_KEY_TAB;
    s.controls.key_binding[QOL_ACTION_RIGHT] = DRAK_KEY_F10;
    s.controls.key_binding[QOL_ACTION_CONFIRM] = 'e';
    qol_settings_sanitize(&s);
    CHECK(s.controls.key_binding[QOL_ACTION_UP] == DRAK_KEY_UP);
    CHECK(s.controls.key_binding[QOL_ACTION_DOWN] == DRAK_KEY_DOWN);
    CHECK(s.controls.key_binding[QOL_ACTION_LEFT] == DRAK_KEY_LEFT);
    CHECK(s.controls.key_binding[QOL_ACTION_RIGHT] == DRAK_KEY_RIGHT);
    CHECK(s.controls.key_binding[QOL_ACTION_CONFIRM] ==
          DRAK_KEY_RETURN);
    CHECK(qol_controls_key_reserved('p') &&
          qol_controls_key_reserved(DRAK_KEY_F12) &&
          !qol_controls_key_reserved('w'));
    /* Save-panel S/L/Q are reserved too, so a
     * remap cannot steal them (binding reverts to default). */
    CHECK(qol_controls_key_reserved('s') &&
          qol_controls_key_reserved('l') &&
          qol_controls_key_reserved('q') &&
          qol_controls_key_reserved('S'));
    qol_settings_defaults(&s);
    s.controls.key_binding[QOL_ACTION_DOWN] = 's';
    s.controls.key_binding[QOL_ACTION_CONFIRM] = 'l';
    qol_settings_sanitize(&s);
    CHECK(s.controls.key_binding[QOL_ACTION_DOWN] == DRAK_KEY_DOWN);
    CHECK(s.controls.key_binding[QOL_ACTION_CONFIRM] ==
          DRAK_KEY_RETURN);
    /* All-same binding still yields 12 distinct keys. */
    qol_settings_defaults(&s);
    for (i = 0; i < QOL_ACTION_COUNT; i++)
        s.controls.key_binding[i] = 'w';
    qol_settings_sanitize(&s);
    {
        int a, b, distinct = 1;
        for (a = 0; a < QOL_ACTION_COUNT; a++)
            for (b = a + 1; b < QOL_ACTION_COUNT; b++)
                if (s.controls.key_binding[a] ==
                    s.controls.key_binding[b])
                    distinct = 0;
        CHECK(distinct);
    }
    /* Calibration independence. */
    {
        drak_joystick_calibration_t stick = { -100, -90, 5, 6, 200, 210 };
        drak_joystick_calibration_t got;
        CHECK(qol_controls_calibration_for(true, &stick, true, &got) &&
              got.min_x == -32768 && got.center_x == 0 &&
              got.max_x == 32767);
        CHECK(qol_controls_calibration_for(false, &stick, true, &got) &&
              got.min_x == -100 && got.max_y == 210);
        CHECK(!qol_controls_calibration_for(false, &stick, false, &got));
    }
    /*  BOM + inline comments + unknown preserved +
     * atomic save (tmp blocked leaves original intact). */
    {
        FILE *f = fopen(k_path, "wb");
        CHECK(f != NULL);
        if (f) {
            fputs("\xEF\xBB\xBFwait_ticks=42 # slower\n", f);
            fputs("mute=1 ; quiet\n", f);
            fputs("future_setting=123\n", f);
            fputs("key_up=i # north\n", f);
            fclose(f);
        }
        CHECK(qol_settings_load(k_path, &loaded));
        CHECK(loaded.help.wait_ticks == 42);
        CHECK(loaded.mute);
        CHECK(loaded.controls.key_binding[QOL_ACTION_UP] == 'i');
        loaded.master_volume = 33;
        CHECK(qol_settings_save(k_path, &loaded));
        CHECK(!file_exists("test_qol_settings.cfg.tmp"));
        {
            char text[8192];
            FILE *f2 = fopen(k_path, "r");
            size_t got = f2 ? fread(text, 1, sizeof(text) - 1, f2) : 0;
            text[got] = '\0';
            if (f2) fclose(f2);
            CHECK(strstr(text, "future_setting=123") != NULL);
            CHECK(strstr(text, "master_volume=33") != NULL);
        }
        CHECK(qol_settings_load(k_path, &loaded));
        CHECK(loaded.master_volume == 33 &&
              loaded.help.wait_ticks == 42);
    }

    /* A pre-existing "<cfg>.tmp" user file is
     * neither clobbered nor deleted by a settings save. */
    {
        FILE *f = fopen("test_qol_settings.cfg.tmp", "wb");
        char text[16] = {0};
        CHECK(f != NULL);
        if (f) { fputs("USERFILE", f); fclose(f); }
        qol_settings_defaults(&s);
        s.master_volume = 44;
        CHECK(qol_settings_save(k_path, &s));
        f = fopen("test_qol_settings.cfg.tmp", "rb");
        if (f) { size_t got = fread(text, 1, sizeof(text) - 1, f);
                 text[got] = '\0';
                 fclose(f); }
        CHECK(strcmp(text, "USERFILE") == 0);
        CHECK(!file_exists("test_qol_settings.cfg.tmp.1"));
        CHECK(qol_settings_load(k_path, &loaded));
        CHECK(loaded.master_volume == 44);
        (void)remove("test_qol_settings.cfg.tmp");
    }

    /* Key names round-trip; aliases parse; junk rejected. */
    for (i = 0; i < QOL_ACTION_COUNT; i++) {
        key = qol_controls_action_key((qol_action_t)i);
        CHECK(qol_controls_key_name(key, name, sizeof(name)));
        CHECK(qol_controls_parse_key(name, &x));
        CHECK(x == key);
        CHECK(qol_controls_action_name((qol_action_t)i) != NULL);
    }
    CHECK(qol_controls_parse_key("ESC", &x) && x == DRAK_KEY_ESCAPE);
    CHECK(qol_controls_parse_key("enter", &x) &&
          x == DRAK_KEY_RETURN);
    CHECK(qol_controls_parse_key("PgUp", &x) &&
          x == DRAK_KEY_PAGEUP);
    CHECK(qol_controls_parse_key("Q", &x) && x == 'q');
    CHECK(!qol_controls_parse_key("", &x));
    CHECK(!qol_controls_parse_key("banana", &x));
    CHECK(!qol_controls_parse_key(NULL, &x));
    CHECK(!qol_controls_key_name(DRAK_KEY_NONE, name, sizeof(name)));
    CHECK(qol_controls_action_key(QOL_ACTION_COUNT) ==
          DRAK_KEY_NONE);

    /* Pointer speed: 100% exact, 200% doubles deltas, 50%
     * halves with remainder, first sample snaps, clamps. */
    {
        qol_pointer_state_t pointer;
        qol_settings_defaults(&s);
        qol_pointer_reset(&pointer);
        qol_pointer_apply(&s.controls, &pointer, 10, 20, &x, &y);
        CHECK(x == 10 && y == 20);
        qol_pointer_apply(&s.controls, &pointer, 110, 70, &x, &y);
        CHECK(x == 110 && y == 70);

        s.controls.pointer_speed_percent = 200;
        qol_pointer_reset(&pointer);
        qol_pointer_apply(&s.controls, &pointer, 100, 100, &x, &y);
        CHECK(x == 100 && y == 100); /* snap */
        qol_pointer_apply(&s.controls, &pointer, 110, 90, &x, &y);
        CHECK(x == 120 && y == 80);
        qol_pointer_apply(&s.controls, &pointer, 319, 0, &x, &y);
        CHECK(x == DRAK_VIDEO_W - 1 && y == 0); /* clamped */

        s.controls.pointer_speed_percent = 50;
        qol_pointer_reset(&pointer);
        qol_pointer_apply(&s.controls, &pointer, 100, 100, &x, &y);
        qol_pointer_apply(&s.controls, &pointer, 101, 100, &x, &y);
        CHECK(x == 100 && y == 100); /* half pixel held */
        qol_pointer_apply(&s.controls, &pointer, 102, 100, &x, &y);
        CHECK(x == 101 && y == 100);
    }

    /* Gamepad mapping: defaults, custom indices, deadzone,
     * missing axes/buttons, disabled. */
    {
        int axes[4] = { 1000, -2000, 3000, -4000 };
        bool buttons[4] = { true, false, false, true };
        drak_joystick_state_t joy;
        qol_settings_defaults(&s);
        CHECK(qol_controls_map_gamepad(&s.controls, axes, 4,
                                       buttons, 4, &joy));
        CHECK(joy.axis_x == 1000 && joy.axis_y == -2000);
        CHECK(joy.buttons == 1u);
        s.controls.gamepad_axis_x = 2;
        s.controls.gamepad_axis_y = 3;
        s.controls.gamepad_button1 = 3;
        s.controls.gamepad_button2 = 0;
        s.controls.gamepad_deadzone = 3500;
        CHECK(qol_controls_map_gamepad(&s.controls, axes, 4,
                                       buttons, 4, &joy));
        CHECK(joy.axis_x == 0);      /* 3000 inside deadzone */
        CHECK(joy.axis_y == -4000);  /* outside */
        CHECK(joy.buttons == 3u);
        CHECK(qol_controls_map_gamepad(&s.controls, axes, 1,
                                       buttons, 1, &joy));
        CHECK(joy.axis_x == 0 && joy.axis_y == 0);
        CHECK(joy.buttons == 2u);    /* button2 index 0 held */
        s.controls.gamepad_enabled = false;
        CHECK(!qol_controls_map_gamepad(&s.controls, axes, 4,
                                        buttons, 4, &joy));
        CHECK(joy.axis_x == 0 && joy.buttons == 0u);
        CHECK(!qol_controls_map_gamepad(&s.controls, axes, 4,
                                        buttons, 4, NULL));
    }

    /* Current-settings store sanitises and resets. */
    qol_settings_defaults(&s);
    s.master_volume = 250;
    qol_settings_set_current(&s);
    CHECK(qol_settings_current()->master_volume == 100);
    qol_settings_reset_current();
    CHECK(qol_settings_current()->master_volume == 100);
    CHECK(qol_settings_current()->window_scale == 0);

    /* Audio snapshot (the audio callback's view) tracks the
     * setters field for field, including the -1 percents. */
    {
        qol_audio_settings_t audio;
        qol_settings_defaults(&s);
        s.master_volume = 37;
        s.mute = true;
        s.sound.music_volume_percent = 55;
        s.sound.sfx_volume_percent = -1;
        s.sound.mono = true;
        s.sound.limiter = true;
        s.sound.limiter_ceiling_percent = 42;
        s.sound.captions_enabled = true;
        s.sound.f9_restore_configured_volume = true;
        qol_settings_set_current(&s);
        qol_settings_audio_snapshot(&audio);
        CHECK(audio.master_volume == 37 && audio.mute &&
              audio.sound.music_volume_percent == 55 &&
              audio.sound.sfx_volume_percent == -1 &&
              audio.sound.mono && audio.sound.limiter &&
              audio.sound.limiter_ceiling_percent == 42 &&
              audio.sound.captions_enabled &&
              audio.sound.f9_restore_configured_volume);
        qol_settings_reset_current();
        qol_settings_audio_snapshot(&audio);
        CHECK(audio.master_volume == 100 && !audio.mute &&
              audio.sound.music_volume_percent == -1 &&
              audio.sound.sfx_volume_percent == -1 &&
              !audio.sound.mono && !audio.sound.limiter &&
              audio.sound.limiter_ceiling_percent == 90 &&
              !audio.sound.captions_enabled &&
              !audio.sound.f9_restore_configured_volume);
    }

#ifndef _WIN32
    /* Environment path override, empty disables. */
    CHECK(setenv(QOL_SETTINGS_ENV_PATH, k_path, 1) == 0);
    CHECK(strcmp(qol_settings_default_path(), k_path) == 0);
    qol_settings_defaults(&s);
    s.master_volume = 42;
    CHECK(qol_settings_save(NULL, &s));
    CHECK(qol_settings_load(NULL, &loaded));
    CHECK(loaded.master_volume == 42);
    CHECK(setenv(QOL_SETTINGS_ENV_PATH, "", 1) == 0);
    CHECK(!qol_settings_load(NULL, &loaded));
    CHECK(unsetenv(QOL_SETTINGS_ENV_PATH) == 0);
    CHECK(strcmp(qol_settings_default_path(),
                 QOL_SETTINGS_DEFAULT_PATH) == 0);
#endif

    /* Headless/stub platform init+shutdown touches no cfg
     * file (deterministic runs stay byte-identical). */
    remove(QOL_SETTINGS_DEFAULT_PATH);
    drak_platform_set_headless(1);
    CHECK(drak_platform_init("test_qol_settings", 3) == 0);
    if (strcmp(drak_platform_name(), "stub") == 0)
        CHECK(qol_settings_current()->master_volume == 100);
    drak_platform_shutdown();
    CHECK(!file_exists(QOL_SETTINGS_DEFAULT_PATH));

    /* Unsanitised extreme pointer speed/deadzone clamp. */
    {
        qol_controls_t c;
        qol_pointer_state_t st;
        int axes[2] = {100, -100};
        bool buttons[2] = {false, false};
        drak_joystick_state_t joy;
        int px, py;
        qol_controls_defaults(&c);
        c.pointer_speed_percent = INT_MAX;
        qol_pointer_reset(&st);
        qol_pointer_apply(&c, &st, 0, 0, &px, &py);
        qol_pointer_apply(&c, &st, 319, 199, &px, &py);
        CHECK(px == 319 && py == 199);
        c.gamepad_deadzone = INT_MIN;
        CHECK(qol_controls_map_gamepad(&c, axes, 2, buttons, 2, &joy) &&
              joy.axis_x == 100 && joy.axis_y == -100);
        /* A corrupt pointer state is normalised instead of
         * overflowing the scaled-delta arithmetic. */
        c.pointer_speed_percent = 200;
        memset(&st, 0, sizeof(st));
        st.initialized = true;
        st.last_raw_x = INT_MIN;
        st.virt_x = INT_MAX;
        st.remainder_x = INT_MAX;
        qol_pointer_apply(&c, &st, 319, 0, &px, &py);
        CHECK(px >= 0 && px < DRAK_VIDEO_W &&
              py >= 0 && py < DRAK_VIDEO_H);
    }
    /* More unknown settings than the old preservation bound
     * survive a save; an over-long unknown line fails the
     * save and leaves the file untouched. */
    {
        FILE *f = fopen(k_path, "w");
        int i2;
        CHECK(f != NULL);
        if (f) {
            for (i2 = 0; i2 < 70; i2++)
                fprintf(f, "future_%d=%d\n", i2, i2);
            fclose(f);
        }
        qol_settings_defaults(&s);
        CHECK(qol_settings_save(k_path, &s));
        f = fopen(k_path, "r");
        CHECK(f != NULL);
        if (f) {
            char buf2[8192];
            size_t got = fread(buf2, 1, sizeof(buf2) - 1, f);
            buf2[got] = '\0';
            fclose(f);
            CHECK(strstr(buf2, "future_69=69") != NULL);
        }
        f = fopen(k_path, "w");
        CHECK(f != NULL);
        if (f) {
            int i3;
            fputs("future_long=", f);
            for (i3 = 0; i3 < 600; i3++)
                fputc('x', f);
            fputc('\n', f);
            fclose(f);
        }
        CHECK(!qol_settings_save(k_path, &s));
    }
    /* Loading a directory is not a successful read. */
    CHECK(!qol_settings_load(".", &s));
#ifndef _WIN32
    /* A FIFO settings file is rejected, not opened (the open
     * would block), and saving over it fails untouched. */
    remove(k_path);
    CHECK(mkfifo(k_path, 0600) == 0);
    CHECK(!qol_settings_load(k_path, &s));
    qol_settings_defaults(&s);
    CHECK(!qol_settings_save(k_path, &s));
    remove(k_path);
    /* An oversized settings file is rejected, not looped. */
    {
        FILE *f = fopen(k_path, "w");
        int i4;
        CHECK(f != NULL);
        if (f) {
            for (i4 = 0; i4 < 20000; i4++)
                fputs("# padding padding padding padding padding "
                      "padding padding padding padding padding\n", f);
            fclose(f);
        }
        CHECK(!qol_settings_load(k_path, &s));
        CHECK(!qol_settings_save(k_path, &s));
    }
#endif

    /* A settings struct filled from arbitrary bytes holds
     * bool fields with values other than 0/1; sanitising
     * normalises them instead of reading an invalid bool. */
    {
        qol_settings_t corrupt;
        qol_audio_settings_t audio;
        memset(&corrupt, 0xA5, sizeof(corrupt));
        qol_settings_sanitize(&corrupt);
        {
            unsigned char fs_byte, mute_byte;
            memcpy(&fs_byte, &corrupt.fullscreen, sizeof(fs_byte));
            memcpy(&mute_byte, &corrupt.mute, sizeof(mute_byte));
            CHECK(fs_byte == 1 && mute_byte == 1);
        }
        CHECK(corrupt.fullscreen && corrupt.mute &&
              corrupt.controls.mouse_swap_buttons &&
              corrupt.graphics.linear_filter &&
              corrupt.sound.mono && corrupt.movement.run_enabled &&
              corrupt.accessibility.sticky_buttons &&
              corrupt.help.friendly_protection);
        qol_settings_set_current(&corrupt);
        qol_settings_audio_snapshot(&audio);
        CHECK(audio.mute && audio.sound.mono);
        qol_settings_reset_current();
    }

    /* In-game settings panel: 8 setting rows plus a
     * page-navigation row, covering every config key. */
    {
        qol_settings_t panel;
        char row[64];
        int i5, j5;
        qol_settings_defaults(&panel);
        qol_settings_panel_set_page(0);
        CHECK(qol_settings_panel_page() == 0);
        CHECK(QOL_SETTINGS_PANEL_PAGES == 8);
        for (i5 = 0; i5 < QOL_SETTINGS_PANEL_ROWS; i5++)
            CHECK(qol_settings_panel_format_row(
                      row, sizeof(row), &panel, i5) > 0);
        CHECK(qol_settings_panel_format_row(
                  row, sizeof(row), &panel, 8) > 0 &&
              strstr(row, "PAGE 1/8") != NULL);
        CHECK(qol_settings_panel_format_row(
                  row, sizeof(row), &panel, -1) == -1);
        CHECK(qol_settings_panel_format_row(
                  row, sizeof(row), &panel,
                  QOL_SETTINGS_PANEL_ROWS) == -1);
        CHECK(qol_settings_panel_adjust(&panel, 0, 0) &&
              panel.accessibility.overlay_text_scale == 2);
        CHECK(qol_settings_panel_adjust(&panel, 0, -1) &&
              panel.accessibility.overlay_text_scale == 1);
        CHECK(qol_settings_panel_adjust(&panel, 3, 0) &&
              panel.help.autosave_enabled);
        /* Left/Right on a boolean are off/on, not toggle. */
        CHECK(qol_settings_panel_adjust(&panel, 3, 1) &&
              panel.help.autosave_enabled);
        CHECK(qol_settings_panel_adjust(&panel, 3, -1) &&
              !panel.help.autosave_enabled);
        CHECK(qol_settings_panel_adjust(&panel, 5, 1) &&
              panel.accessibility.message_persistence_seconds == 3);
        CHECK(qol_settings_panel_adjust(&panel, 6, -1) &&
              panel.master_volume == 90);
        panel.master_volume = 100;
        CHECK(qol_settings_panel_adjust(&panel, 6, 1) &&
              panel.master_volume == 100); /* clamped */
        CHECK(qol_settings_panel_adjust(&panel, 6, 0) &&
              panel.master_volume == 0); /* click cycles/wraps */
        CHECK(!qol_settings_panel_adjust(&panel, 99, 1));
        CHECK(qol_settings_panel_row_at(20, 28) == 0);
        CHECK(qol_settings_panel_row_at(20, 28 + 11 * 8) == 8);
        CHECK(qol_settings_panel_row_at(20, 27) == -1);
        CHECK(qol_settings_panel_row_at(4, 40) == -1);
        CHECK(qol_settings_panel_row_at(20, 28 + 11 * 9) == -1);

        /* Paging through the navigation row: Right/Enter/
         * click (dir +1/0) forward, Left back, wrapping.
         * Turning a page changes no setting. */
        qol_settings_defaults(&panel);
        CHECK(qol_settings_panel_adjust(&panel, 8, 1) &&
              qol_settings_panel_page() == 1 &&
              panel.master_volume == 100);
        CHECK(qol_settings_panel_format_row(
                  row, sizeof(row), &panel, 0) > 0 &&
              strstr(row, "FRIENDLY PROTECTION") != NULL);
        CHECK(qol_settings_panel_adjust(&panel, 8, -1) &&
              qol_settings_panel_page() == 0);
        CHECK(qol_settings_panel_adjust(&panel, 8, -1) &&
              qol_settings_panel_page() ==
                  QOL_SETTINGS_PANEL_PAGES - 1);
        /* Final page: 6 key rows, precision, then empty. */
        CHECK(qol_settings_panel_format_row(
                  row, sizeof(row), &panel, 5) > 0 &&
              strstr(row, "KEY BUTTON 2") != NULL);
        CHECK(qol_settings_panel_format_row(
                  row, sizeof(row), &panel, 6) > 0 &&
              strstr(row, "PRECISION (SHIFT)") != NULL);
        CHECK(qol_settings_panel_format_row(
                  row, sizeof(row), &panel, 7) > 0 &&
              strstr(row, "END") != NULL);
        CHECK(!qol_settings_panel_adjust(&panel, 7, 1));
        CHECK(qol_settings_panel_adjust(&panel, 8, 0) &&
              qol_settings_panel_page() == 0);
        qol_settings_panel_set_page(-9);
        CHECK(qol_settings_panel_page() ==
              QOL_SETTINGS_PANEL_PAGES - 1);
        qol_settings_panel_set_page(0);

        /* Every setting formats, fits the caller's 64-char
         * row, and has a unique config key. */
        for (i5 = 0; i5 < QOL_SETTINGS_PANEL_COUNT; i5++) {
            int len = qol_settings_panel_format_setting(
                row, sizeof(row), &panel, i5);
            CHECK(len > 0 && len < (int)sizeof(row));
            CHECK(qol_settings_panel_config_key(i5) != NULL);
            for (j5 = i5 + 1; j5 < QOL_SETTINGS_PANEL_COUNT; j5++)
                CHECK(strcmp(qol_settings_panel_config_key(i5),
                             qol_settings_panel_config_key(j5)) != 0);
        }
        CHECK(qol_settings_panel_config_key(-1) == NULL);
        CHECK(qol_settings_panel_config_key(
                  QOL_SETTINGS_PANEL_COUNT) == NULL);
        CHECK(qol_settings_panel_format_setting(
                  row, sizeof(row), &panel,
                  QOL_SETTINGS_PANEL_COUNT) == -1);
        CHECK(!qol_settings_panel_adjust_setting(
            &panel, QOL_SETTINGS_PANEL_COUNT, 1));

        /* Coverage is exact: the panel keys are precisely
         * the keys qol_settings_save writes. */
        {
            char keys[80][64];
            int key_count = 0;
            FILE *f;
            char line[256];
            qol_settings_defaults(&panel);
            remove(k_path); /* oversized-file test left one */
            CHECK(qol_settings_save(k_path, &panel));
            f = fopen(k_path, "r");
            CHECK(f != NULL);
            while (f && fgets(line, sizeof(line), f)) {
                char *eq = strchr(line, '=');
                if (!eq || line[0] == '#')
                    continue;
                *eq = '\0';
                CHECK(key_count < 80);
                if (key_count < 80)
                    (void)snprintf(keys[key_count++], 64, "%.63s",
                                   line);
            }
            if (f)
                fclose(f);
            CHECK(key_count == QOL_SETTINGS_PANEL_COUNT);
            for (i5 = 0; i5 < QOL_SETTINGS_PANEL_COUNT; i5++) {
                int found = 0;
                for (j5 = 0; j5 < key_count; j5++)
                    if (strcmp(keys[j5],
                               qol_settings_panel_config_key(i5)) == 0)
                        found++;
                CHECK(found == 1);
            }
        }

        /* Adjusting every setting in each direction from
         * defaults succeeds and stays sanitised: bindings
         * distinct and non-reserved, percents in range. */
        for (i5 = 0; i5 < QOL_SETTINGS_PANEL_COUNT; i5++) {
            int dir;
            for (dir = -1; dir <= 1; dir++) {
                qol_settings_defaults(&panel);
                CHECK(qol_settings_panel_adjust_setting(
                    &panel, i5, dir));
                for (j5 = 0; j5 < QOL_ACTION_COUNT; j5++) {
                    int k5;
                    CHECK(!qol_controls_key_reserved(
                        panel.controls.key_binding[j5]));
                    for (k5 = j5 + 1; k5 < QOL_ACTION_COUNT; k5++)
                        CHECK(panel.controls.key_binding[j5] !=
                              panel.controls.key_binding[k5]);
                }
                CHECK(panel.difficulty.damage_dealt_percent >= 0 &&
                      panel.difficulty.damage_dealt_percent <= 400);
                CHECK(panel.controls.gamepad_axis_x !=
                      panel.controls.gamepad_axis_y);
                CHECK(panel.controls.gamepad_button1 !=
                      panel.controls.gamepad_button2);
            }
        }

        /* Spot-check the special values by config key. */
        {
            qol_settings_t loaded_panel;
            int idx_window = -1, idx_music = -1, idx_damage = -1;
            int idx_key_up = -1, idx_aspect = -1;
            for (i5 = 0; i5 < QOL_SETTINGS_PANEL_COUNT; i5++) {
                const char *key = qol_settings_panel_config_key(i5);
                if (strcmp(key, "window_scale") == 0) idx_window = i5;
                if (strcmp(key, "music_volume_percent") == 0)
                    idx_music = i5;
                if (strcmp(key, "damage_dealt_percent") == 0)
                    idx_damage = i5;
                if (strcmp(key, "key_up") == 0) idx_key_up = i5;
                if (strcmp(key, "aspect_mode") == 0) idx_aspect = i5;
            }
            CHECK(idx_window >= 0 && idx_music >= 0 &&
                  idx_damage >= 0 && idx_key_up >= 0 &&
                  idx_aspect >= 0);
            qol_settings_defaults(&panel);
            CHECK(qol_settings_panel_format_setting(
                      row, sizeof(row), &panel, idx_window) > 0 &&
                  strstr(row, "AUTO") != NULL);
            panel.window_scale = 8;
            CHECK(qol_settings_panel_adjust_setting(
                      &panel, idx_window, 0) &&
                  panel.window_scale == 0);
            CHECK(qol_settings_panel_format_setting(
                      row, sizeof(row), &panel, idx_music) > 0 &&
                  strstr(row, "GAME SETTING") != NULL);
            CHECK(qol_settings_panel_adjust_setting(
                      &panel, idx_music, 1) &&
                  panel.sound.music_volume_percent == 0);
            panel.sound.music_volume_percent = 100;
            CHECK(qol_settings_panel_adjust_setting(
                      &panel, idx_music, 0) &&
                  panel.sound.music_volume_percent == -1);
            CHECK(qol_settings_panel_adjust_setting(
                      &panel, idx_damage, 1) &&
                  panel.difficulty.damage_dealt_percent == 110);
            panel.difficulty.damage_dealt_percent = 400;
            CHECK(qol_settings_panel_adjust_setting(
                      &panel, idx_damage, 1) &&
                  panel.difficulty.damage_dealt_percent == 400);
            CHECK(qol_settings_panel_adjust_setting(
                      &panel, idx_aspect, 1) &&
                  panel.graphics.aspect_mode == 1);
            /* Key binding cycles past the keys the other
             * actions use: UP -> DELETE -> back to UP. */
            qol_settings_defaults(&panel);
            CHECK(panel.controls.key_binding[QOL_ACTION_UP] ==
                  DRAK_KEY_UP);
            CHECK(qol_settings_panel_adjust_setting(
                      &panel, idx_key_up, 1) &&
                  panel.controls.key_binding[QOL_ACTION_UP] ==
                      DRAK_KEY_DELETE);
            CHECK(qol_settings_panel_format_setting(
                      row, sizeof(row), &panel, idx_key_up) > 0 &&
                  strstr(row, "DELETE") != NULL);
            CHECK(qol_settings_panel_adjust_setting(
                      &panel, idx_key_up, -1) &&
                  panel.controls.key_binding[QOL_ACTION_UP] ==
                      DRAK_KEY_UP);
            /* Panel edits persist through the existing
             * save/load: change, save, load, compare. */
            CHECK(qol_settings_panel_adjust_setting(
                &panel, idx_damage, 1));
            CHECK(qol_settings_panel_adjust_setting(
                &panel, idx_key_up, 1));
            CHECK(qol_settings_save(k_path, &panel));
            CHECK(qol_settings_load(k_path, &loaded_panel));
            CHECK(loaded_panel.difficulty.damage_dealt_percent ==
                  110);
            CHECK(loaded_panel.controls
                      .key_binding[QOL_ACTION_UP] == DRAK_KEY_DELETE);
        }
        qol_settings_panel_set_page(0);
    }

    remove(k_path);
    printf("test_qol_settings: %d checks, %d failures\n",
           checks, failures);
    return failures ? 1 : 0;
}
