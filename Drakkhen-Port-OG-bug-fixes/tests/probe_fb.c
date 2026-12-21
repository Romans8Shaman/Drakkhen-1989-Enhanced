/* probe_fb —  renderer diagnostic (NOT a ctest test).
 *
 * Loads the save through the resume path (fresh_state, same as the
 * playthrough test), runs N frames with NO injected input, and dumps
 * drak_framebuffer() (320x200 palette indices) to a raw file, plus
 * diagnostics on stdout: font installed, fb nonzero count, per-region
 * nonzero counts, unk_e4 values, and the DGROUP scalars the renderer
 * reads (0x2D6 bound, 0x2D8 present flag, 0x30C building kind,
 * 0x030A flags, 0x0312).
 *
 * Usage:
 *   probe_fb <engine_bin> <perso> <game_dir> <frames> <out.raw>
 *          [press_return_first: 0|1]
 *
 * Compile (from build/, after a normal build):
 *   gcc -std=c11 -Wall -Wextra -I../include -I../src/engine \
 *     -I../src/engine/main ../tests/probe_fb.c -o probe_fb \
 *     -Wl,--start-group src/engine/main/libdrakkhen_engine_main.a \
 *     src/engine/helpers/libdrakkhen_engine_helpers.a \
 *     src/engine/combat/libdrakkhen_engine_combat.a \
 *     src/engine/screens/libdrakkhen_engine_screens.a \
 *     src/engine/renderer/libdrakkhen_engine_renderer.a \
 *     src/engine/scripts/libdrakkhen_engine_scripts.a \
 *     src/engine/spells/libdrakkhen_engine_spells.a \
 *     src/engine/world/libdrakkhen_engine_world.a \
 *     src/creator/libdrakkhen_creator.a \
 *     src/sound/libdrakkhen_sound.a libdrakkhen_core.a \
 *     libdrakkhen_engine_main_stubs.a -Wl,--end-group -lm
 *
 * Probe fidelity: the Return flow (press_return=1)
 * now queues the "Load Adventure Ok" dialogue line before
 * running frames, replicating the state 13ad:0d84 created in
 * DOS before the load screenshot (the resume path bypasses
 * 0d84); before, the Return frame lacked the line DOS still
 * showed (203px message artefact, now 0). For the load frame,
 * direct-draw p0 cannot be made faithful by adding the real
 * 22db:14e9 present alone: that presents the party sprites at
 * their 0c4b start positions (ground diff 6,712 -> 7,269px
 * measured), because the sprite movers tick in the 1180
 * dispatcher inside the 0d1e interior loop and DOSBox's load
 * screenshot shows them settled. The new p0loop mode replays
 * 0d1e's entry + loop body for N iterations (no input) and is
 * the faithful load-state comparison (ground 5,447px at
 * n>=20, sprite diff gone); p0 is kept unchanged as the
 * legacy direct-draw baseline (sprites drawn, not presented).
 * Neither change touches production code.
 */
#define _POSIX_C_SOURCE 200809L
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "drakkhen/assets.h"
#include "drakkhen/platform.h"
#include "drakkhen/rng.h"
#include "drakkhen/script_input.h"
#include "engine_state.h"
#include "helpers/helpers.h"
#include "main.h"
#include "renderer/renderer.h"
#include "screens/screens.h"
#include "scripts/scripts.h"
#include "world/world.h"

static unsigned dg16(const dk_engine_state_t *st, unsigned off)
{
    unsigned v = 0;
    memcpy(&v, (const unsigned char *)st + off, 2);
    return v;
}

/* Dump the installed RGB palette (256 x RGB bytes)
 * next to the index frame as "<out>.pal", so the actual colours
 * can be compared with a DOSBox screenshot's palette -- the raw
 * index dump alone cannot see palette/fade errors. */
static int dump_palette_sidecar(const char *out)
{
    char path[1024];
    drak_color pal[256];
    FILE *f;
    if (snprintf(path, sizeof(path), "%s.pal", out) >=
        (int)sizeof(path)) {
        printf("FAIL: palette path too long\n");
        return 1;
    }
    drak_get_palette(pal, 0, 256);
    f = fopen(path, "wb");
    if (!f || fwrite(pal, 1, sizeof(pal), f) != sizeof(pal) ||
        fclose(f) != 0) {
        printf("FAIL: cannot write %s\n", path);
        if (f)
            fclose(f);
        return 1;
    }
    printf("wrote %s\n", path);
    return 0;
}

/* Write one 320x200 index frame plus its palette sidecar.
 * The mode branches used to ignore fopen/fwrite failure and
 * exit 0 with no output file written. */
static int dump_frame(const char *out, const uint8_t *fb)
{
    FILE *f = fopen(out, "wb");
    if (!f) {
        printf("FAIL: cannot open %s\n", out);
        return 1;
    }
    if (fwrite(fb, 1, 64000, f) != 64000 || fclose(f) != 0) {
        printf("FAIL: short write to %s\n", out);
        return 1;
    }
    printf("wrote %s\n", out);
    return dump_palette_sidecar(out);
}

static int parse_count(const char *text, int *out)
{
    char *end = NULL;
    long v;
    if (!text || !*text)
        return 0;
    v = strtol(text, &end, 10);
    if (!end || *end != '\0' || v < 0 || v > 1000000)
        return 0;
    *out = (int)v;
    return 1;
}

static int region_nonzero(const uint8_t *fb, int x0, int y0, int x1,
                          int y1)
{
    int n = 0, x, y;
    for (y = y0; y <= y1; y++)
        for (x = x0; x <= x1; x++)
            if (fb[(size_t)y * 320 + (size_t)x])
                n++;
    return n;
}

int main(int argc, char **argv)
{
    const char *engine_bin, *perso, *game_dir, *out;
    int frames, press_return = 0;
    dk_engine_state_t *st;
    uint8_t *fb;
    FILE *f;

    if (argc < 6 || argc > 7) {
        fprintf(stderr,
                "usage: probe_fb <engine_bin> <perso> <game_dir> "
                "<frames|screen|walk|p0|p0loop> <out.raw> "
                "[press_return|n]\n");
        return 2;
    }
    engine_bin = argv[1];
    perso = argv[2];
    game_dir = argv[3];
    out = argv[5];
    /* An unknown mode word used to fall through atoi() to a
     * zero-frame dump and exit 0; extra arguments were
     * ignored.  Validate the mode/count arguments exactly. */
    if (strcmp(argv[4], "screen") == 0 ||
        strcmp(argv[4], "walk") == 0) {
        frames = 0;
        if (argc != 6) {
            fprintf(stderr, "probe_fb: %s takes no extra "
                            "argument\n", argv[4]);
            return 2;
        }
    } else if (strcmp(argv[4], "p0") == 0 ||
               strcmp(argv[4], "p0loop") == 0) {
        int n = 0;
        frames = 0;
        if (argc == 7 && !parse_count(argv[6], &n)) {
            fprintf(stderr, "probe_fb: bad iteration count "
                            "'%s'\n", argv[6]);
            return 2;
        }
    } else if (!parse_count(argv[4], &frames)) {
        fprintf(stderr, "probe_fb: bad frames/mode '%s'\n",
                argv[4]);
        return 2;
    } else if (argc == 7) {
        if (!parse_count(argv[6], &press_return) ||
            press_return > 1) {
            fprintf(stderr, "probe_fb: press_return must be "
                            "0 or 1\n");
            return 2;
        }
    }

    st = (dk_engine_state_t *)calloc(1, sizeof(*st));
    if (!st)
        return 1;
    if (dk_engine_load_dgroup(st, engine_bin) != 0) {
        printf("FAIL: load_dgroup %s\n", engine_bin);
        return 1;
    }
    dk_engine_set_game_dir(game_dir);
    dk_lcg_reset();
    dk_lfsr_reset();
    if (dk_engine_load_save_file(st, perso) != 0) {
        printf("FAIL: load_save_file\n");
        return 1;
    }
    dk_engine_resume_init(st);
    dk_eng_FUN_1055_0f1e(st);
    dk_eng_FUN_13ad_1205(st, (int)st->save_globals.zone);
    /* Mirror run_from_save's brightness restore.
     * 1205's 0f5e overwrites DS:0x679E (zone_id, the palette
     * fade base) with the interior NPC-block value; the
     * original overworld load never calls 1205 and the save
     * loader sets 679E = arc_table[clock_a + 1].  Without
     * this, zones 0/1/3 probes installed fades 16/10/12
     * instead of the clock 15 (index exact, RGB wrong). */
    if (st->save_globals.clock_a < 9)
        st->zone_id = st->arc_table[st->save_globals.clock_a + 1];
    dk_engine_clear_quit();

    /* Screen mode: replicate playthrough Test 3 (character
     * screen) -- click portrait 0, then 139f, counting the draw
     * buffer before/after. Usage: probe_fb <bin> <perso>
     * <game_dir> screen <out.raw> */
    if (frames == 0 && strcmp(argv[4], "screen") == 0) {
        uint8_t *db = dk_eng_renderer_draw_buffer();
        int before = 0, after = 0, i, r;
        st->pointer_state.ptr_x = 15;
        st->pointer_state.ptr_y = 27;
        st->pointer_state.buttons_b = 1;
        dk_eng_click_dispatcher(st);
        printf("screen: main_loop_flag=%d font_installed=%d\n",
               (int)st->main_loop_flag,
               (int)dk_eng_renderer_font_installed());
        for (i = 0; i < 4; i++) {
            uint16_t off, seg;
            memcpy(&off, (const uint8_t *)st + 0x678E + (size_t)i * 4,
                   2);
            memcpy(&seg, (const uint8_t *)st + 0x678E + (size_t)i * 4 + 2,
                   2);
            printf("screen: portrait_farptr[%d]=%04x/%04x "
                   "effect_flags=0x%08x hp=%d\n",
                   i, (unsigned)off, (unsigned)seg,
                   (unsigned)st->party_records[i].effect_flags,
                   (int)st->party_records[i].hp_cur);
        }
        st->pointer_state.buttons_b = 0;
        for (i = 0; i < 64000; i++)
            if (db[i])
                before++;
        r = dk_eng_FUN_1b20_139f(st);
        for (i = 0; i < 64000; i++)
            if (db[i])
                after++;
        printf("screen: 139f returned %d, drawbuf before=%d after=%d\n",
               r, before, after);
        return dump_frame(out, db);
    }

    printf("font_installed=%d font_mode=%d\n",
           (int)dk_eng_renderer_font_installed(),
           dk_eng_renderer_font_mode());
    printf("unk_e4: %u %u %u %u %u %u\n",
           (unsigned)st->save_globals.unk_e4[0],
           (unsigned)st->save_globals.unk_e4[1],
           (unsigned)st->save_globals.unk_e4[2],
           (unsigned)st->save_globals.unk_e4[3],
           (unsigned)st->save_globals.unk_e4[4],
           (unsigned)st->save_globals.unk_e4[5]);
    printf("dg 0x2D6=%u 0x2D8=%u 0x30C=%u 0x030A=0x%04x 0x0312=%u "
           "0x031A=%u\n",
           dg16(st, 0x02D6), dg16(st, 0x02D8), dg16(st, 0x030C),
           dg16(st, 0x030A), dg16(st, 0x0312), dg16(st, 0x031A));
    printf("unk_4fd2=%04x/%04x unk_4fd6=%04x/%04x unk_4fe6=%04x/%04x "
           "unk_4fea=%04x/%04x\n",
           (unsigned)st->unk_4fd2, (unsigned)st->unk_4fd4,
           (unsigned)st->unk_4fd6.offset, (unsigned)st->unk_4fd6.segment,
           (unsigned)st->unk_4fe6, (unsigned)st->unk_4fe8,
           (unsigned)st->unk_4fea.offset, (unsigned)st->unk_4fea.segment);

    /* Walk mode: press Return (exit 0d1e), then hold UP for 30
     * frames and report the party position delta. Usage:
     * probe_fb <bin> <perso> <game_dir> walk <out.raw> */
    if (strcmp(argv[4], "walk") == 0) {
        drak_event ev;
        int x0 = (int)st->save_globals.x;
        int y0 = (int)st->save_globals.y;
        memset(&ev, 0, sizeof(ev));
        ev.type = DRAK_EVENT_KEY_DOWN;
        ev.key = DRAK_KEY_RETURN;
        drak_script_inject_delayed(&ev, 3);
        memset(&ev, 0, sizeof(ev));
        ev.type = DRAK_EVENT_KEY_UP;
        ev.key = DRAK_KEY_RETURN;
        drak_script_inject_delayed(&ev, 6);
        (void)dk_engine_run_frames(st, 1);
        printf("walk: after Return x=%d y=%d 030A=0x%04x\n",
               (int)st->save_globals.x, (int)st->save_globals.y,
               dg16(st, 0x030A));
        x0 = (int)st->save_globals.x;
        y0 = (int)st->save_globals.y;
        drak_script_set_key(DRAK_KEY_UP, 1);
        {
            int f;
            for (f = 0; f < 6; f++) {
                (void)dk_engine_run_frames(st, 1);
                {
                    dk_view_buffers_t b = dk_eng_view_buffers();
                    int cnt = (int)dg16(st, 0x0318);
                    int i;
                    printf("walk: frame %d x=%d 030A=0x%04x "
                           "point_count=%d clipped=%d\n", f,
                           (int)st->save_globals.x, dg16(st, 0x030A),
                           cnt, dg16(st, 0x031A));
                    for (i = 0; i < cnt && i < 30; i++) {
                        int px = b.buf_a[i * 2];
                        int py = b.buf_a[i * 2 + 1];
                        int fl = b.flags[i];
                        int row = (py - 0x43) >> 2;
                        if (row > 15 && px > 0x82 && px < 0xD2)
                            printf("  TRIG pt %d x=%d y=%d flag=%d "
                                   "row=%d\n", i, px, py, fl, row);
                    }
                }
            }
            (void)dk_engine_run_frames(st, 24);
        }
        drak_script_set_key(DRAK_KEY_UP, 0);
        printf("walk: after 30 UP frames x=%d y=%d dx=%d dy=%d "
               "heading=%d\n",
               (int)st->save_globals.x, (int)st->save_globals.y,
               (int)st->save_globals.x - x0,
               (int)st->save_globals.y - y0,
               (int)st->save_globals.heading);
        return dump_frame(out, drak_framebuffer());
    }

    /* P0LOOP mode (supplementary): the load state as
     * the real 1055:0d1e interior loop presents it, for a fixed
     * number of iterations and with no input. The real loop
     * cannot be captured headless at the load state: it spins
     * while 0328 == 0, the frame cap counter only advances in
     * dk_engine_frame / 0ff8 (never inside 0d1e), and the only
     * exit is Return -- after which the sprites have slid away
     * (the Return frame). So this mode replays 0d1e's entry and
     * loop body verbatim (same production calls, same order,
     * same guards as main.c dk_eng_FUN_1055_0d1e) for N
     * iterations, omitting only the input pump, the Return
     * handling (11dc:010c/01eb/0236 -- no key is down), and the
     * exit sequence. That matters because the party-sprite
     * movers tick in the 1180 dispatcher (1180 -> 1564:02be ->
     * 191b:0a22): direct-draw p0 presents the sprites at their
     * 0c4b start positions, while DOSBox's load screenshot --
     * taken seconds into the loop -- shows them settled at
     * their 1a02 targets. Usage:
     *   probe_fb <bin> <perso> <game_dir> p0loop <out.raw> [n]
     * Default n=30. Each iteration waits one retrace in 14e9. */
    if (strcmp(argv[4], "p0loop") == 0) {
        int n = 30;
        if (argc == 7)
            (void)parse_count(argv[6], &n);
        int k;
        uint16_t flags030a;
        st->unk_6cec = 0xFFFFu;
        dk_eng_dialogue_line_builder(st, "        Load Adventure Ok",
                                     2);
        /* Restore unk_697e/unk_081a = 100, as the
         * load driver 13ad:0d84's 1564:01ac(100) leaves them
         * before 0ff8 dispatches into 0d1e. This probe's
         * resume order (0f1e then 1205) leaves 697e = 97 from
         * 1205's 0f5e NPC block instead; with the faithful
         * 039e guard (skip point sprites with y >= 697e while
         * 0312 == 1, i.e. in 0bc5's backup scene) that drops
         * the y=98 tree point DOS shows. */
        dk_eng_FUN_1564_01ac(st, 100);
        /* 0d1e entry, verbatim: */
        flags030a = (uint16_t)(dg16(st, 0x030A) | 0x10u);
        memcpy((unsigned char *)st + 0x030A, &flags030a, 2);
        dk_eng_FUN_1055_0c4b(st);
        dk_set_overlay_mode(0);
        dk_eng_FUN_1564_01ba(st);
        dk_eng_FUN_1055_0bc5(st);
        /* param == 0xFFFF (no monster spawn) and no Return held,
         * so the spawn and wait-for-release steps are no-ops. */
        for (k = 0; k < n; k++) {
            dk_eng_FUN_1055_0395(st);
            if ((dg16(st, 0x02FE) & 0xFu) == 0 && st->unk_04b6 == 0)
                dk_eng_FUN_1055_0ca7(st);
            dk_eng_FUN_11dc_07ac(st);
            if (st->unk_1d00 == 0)
                dk_eng_FUN_1055_1202(st);
            if (st->unk_0486 != 0)
                dk_eng_FUN_13ad_0d84(st, 1, game_dir);
            if (st->unk_0488 != 0)
                dk_eng_FUN_11dc_06a6(st);
            if ((dg16(st, 0x030A) & 4u) == 0 ||
                dk_eng_FUN_11dc_1119(st) == 0) {
                dk_eng_FUN_13ad_10f5(st);
                dk_eng_FUN_11dc_0694(st);
                dk_eng_FUN_11dc_1c88(st);
                /* No Return down: 010c/01eb/0236 omitted. */
                dk_eng_FUN_1e21_0002(st);
                dk_eng_FUN_22db_14e9(st);
                dk_eng_FUN_13ad_1180(st);
            }
        }
        fb = drak_framebuffer();
        printf("p0loop: iterations=%d font_installed=%d "
               "030A=0x%04x unk_0486=%u unk_0488=%u\n",
               n, (int)dk_eng_renderer_font_installed(),
               dg16(st, 0x030A), (unsigned)st->unk_0486,
               (unsigned)st->unk_0488);
        {
            int nz = 0, i;
            for (i = 0; i < 320 * 200; i++)
                if (fb[i])
                    nz++;
            printf("p0loop: fb_nonzero=%d\n", nz);
            printf("sky(64,3-319,40)=%d ground(64,41-319,130)=%d "
                   "portraits(0,0-63,127)=%d spellbar(0,131-56,195)=%d "
                   "msgbox(57,131-235,194)=%d "
                   "inventory(261,131-319,183)=%d\n",
                   region_nonzero(fb, 64, 3, 319, 40),
                   region_nonzero(fb, 64, 41, 319, 130),
                   region_nonzero(fb, 0, 0, 63, 127),
                   region_nonzero(fb, 0, 131, 56, 195),
                   region_nonzero(fb, 57, 131, 235, 194),
                   region_nonzero(fb, 261, 131, 319, 183));
        }
        return dump_frame(out, fb);
    }

    /* P0 mode: direct per-frame draw with no Return -- fresh_state,
     * queue the "Load Adventure Ok" line the way the load driver
     * 13ad:0d84 does, call 13ad:10f5 (the per-frame draw) N times,
     * present, and dump the framebuffer. This is the clean
     * load-state comparison (no Return first, so the original's
     * post-load state machine does not advance into story text).
     * Usage: probe_fb <bin> <perso> <game_dir> p0 <out.raw> [n] */
    if (strcmp(argv[4], "p0") == 0) {
        int n = 1;
        if (argc == 7)
            (void)parse_count(argv[6], &n);
        int k;
        /* The real DGROUP string 13ad:0d84 queues has
         * EIGHT leading spaces (helpers.c fallback); the old
         * one-space string drew the line 21 px (7 spaces x 3)
         * left of DOSBox. Likewise unk_6cec (grid hover cell,
         * BSS 0) is set to -1 by 2435:1d31 in the real flow
         * before the first 1aae draw when the mouse is not over
         * the grid (DOSBox cursor is top-left); p0 bypasses
         * 1d31, so without this the cell-0 highlight (0xDC)
         * drew over the grid's 200 outline. */
        st->unk_6cec = 0xFFFFu;
        dk_eng_dialogue_line_builder(st, "        Load Adventure Ok",
                                     2);
        /* The frame loop's order is scene draw (08f8, which draws
         * the sky/ground/sprites and presents) then the 10f5
         * per-frame draw (portraits, dialogue, overlays) then a
         * final present. Calling 08f8 directly skips the 0d1e
         * interior loop (which waits for Return when 030A bit
         * 0x10 is set), so this is the clean load state.
         *
         * Note: the deployed party sprites 10f5 ->
         * 1564:0af3 draws into the draw buffer are NOT
         * presented here (no 22db:14e9), so this frame retains
         * the 578px sprite diff vs DOSBox. Adding 14e9 alone
         * was measured and rejected: it presents the sprites
         * at their start positions (the movers tick via the
         * 1180 dispatcher inside 0d1e, which p0 bypasses) and
         * the ground diff grows 6,712 -> 7,269px. Use p0loop
         * mode for the faithful presented load frame. */
        for (k = 0; k < n; k++) {
            (void)dk_eng_scene_draw_and_present(st, 1);
            dk_eng_FUN_13ad_10f5(st);
        }
        drak_present();
        fb = drak_framebuffer();
        printf("p0: frames=%d font_installed=%d\n", n,
               (int)dk_eng_renderer_font_installed());
        printf("unk_e4: %u %u %u %u %u %u\n",
               (unsigned)st->save_globals.unk_e4[0],
               (unsigned)st->save_globals.unk_e4[1],
               (unsigned)st->save_globals.unk_e4[2],
               (unsigned)st->save_globals.unk_e4[3],
               (unsigned)st->save_globals.unk_e4[4],
               (unsigned)st->save_globals.unk_e4[5]);
        printf("dg 0x2D6=%u 0x2D8=%u 0x30C=%u 0x030A=0x%04x 0x0312=%u "
               "0x031A=%u\n",
               dg16(st, 0x02D6), dg16(st, 0x02D8), dg16(st, 0x030C),
               dg16(st, 0x030A), dg16(st, 0x0312), dg16(st, 0x031A));
        printf("unk_4fd2=%04x/%04x unk_4fd6=%04x/%04x unk_4fe6=%04x/%04x "
               "unk_4fea=%04x/%04x\n",
               (unsigned)st->unk_4fd2, (unsigned)st->unk_4fd4,
               (unsigned)st->unk_4fd6.offset, (unsigned)st->unk_4fd6.segment,
               (unsigned)st->unk_4fe6, (unsigned)st->unk_4fe8,
               (unsigned)st->unk_4fea.offset, (unsigned)st->unk_4fea.segment);
        {
            int nz = 0, i;
            for (i = 0; i < 320 * 200; i++)
                if (fb[i])
                    nz++;
            printf("p0: fb_nonzero=%d\n", nz);
            /* Shape-list diagnostic: the 00aa shape draw reads the
             * shape list from each view struct's farptr (unk_a0 /
             * unk_a2, installed by 0633 from the exte blob). */
            {
                dk_view_buffers_t vb = dk_eng_view_buffers();
                int s;
                for (s = 0; s < 4; s++) {
                    uint16_t a0 = vb.structs[s].unk_a0;
                    uint16_t a2 = vb.structs[s].unk_a2;
                    printf("p0: struct[%d] unk_a0=0x%04x unk_a2=0x%04x "
                           "point_count=%d origin=(%d,%d) unk_a6=%u "
                           "unk_ac=%u\n",
                           s, (unsigned)a0, (unsigned)a2,
                           (int)vb.structs[s].point_count,
                           (int)vb.structs[s].origin_x,
                           (int)vb.structs[s].origin_y,
                           (unsigned)vb.structs[s].unk_a6,
                           (unsigned)vb.structs[s].unk_ac);
                }
                for (s = 0; s < 8; s++) {
                    uint16_t off, seg;
                    memcpy(&off, vb.out + s * 4, 2);
                    memcpy(&seg, vb.out + s * 4 + 2, 2);
                    printf("p0: out_table[%d]=%04x/%04x\n", s,
                           (unsigned)off, (unsigned)seg);
                }
                /* Projected points (buf_a) and flags for struct 0,
                 * and the DGROUP clipped count (0x31A). */
                {
                    int k;
                    printf("p0: clipped_count(0x31A)=%u\n",
                           dg16(st, 0x031A));
                    for (k = 0; k < 8; k++) {
                        printf("p0: buf_a[%d]=(%d,%d) flag=%u\n", k,
                               (int)vb.buf_a[k * 2],
                               (int)vb.buf_a[k * 2 + 1],
                               (unsigned)vb.flags[k]);
                    }
                }
                /* Dump the first 040b frame's header (the decode
                 * blob at out_table[0]): the 16-entry u32 table
                 * then the frame data. */
                {
                    dk_farptr_t fp0;
                    const uint8_t *blob;
                    memcpy(&fp0.offset, vb.out, 2);
                    memcpy(&fp0.segment, vb.out + 2, 2);
                    blob = dk_eng_resolve_farptr_c(st, fp0);
                    if (blob) {
                        int k;
                        printf("p0: frame0 table[0..3]=");
                        for (k = 0; k < 4; k++) {
                            uint32_t v;
                            memcpy(&v, blob + k * 4, 4);
                            printf(" %u", (unsigned)v);
                        }
                        printf("\n");
                        printf("p0: frame0 bytes[64..80]=");
                        for (k = 64; k < 80; k++)
                            printf(" %02x", blob[k]);
                        printf("\n");
                    } else {
                        printf("p0: frame0 blob unresolvable\n");
                    }
                }
            }
            printf("p0: fb_nonzero=%d\n", nz);
            printf("sky(64,3-319,40)=%d ground(64,41-319,130)=%d "
                   "portraits(0,0-63,127)=%d spellbar(0,131-56,195)=%d "
                   "msgbox(57,131-235,194)=%d "
                   "inventory(261,131-319,183)=%d\n",
                   region_nonzero(fb, 64, 3, 319, 40),
                   region_nonzero(fb, 64, 41, 319, 130),
                   region_nonzero(fb, 0, 0, 63, 127),
                   region_nonzero(fb, 0, 131, 56, 195),
                   region_nonzero(fb, 57, 131, 235, 194),
                   region_nonzero(fb, 261, 131, 319, 183));
        }
        return dump_frame(out, fb);
    }

    if (press_return) {
        drak_event ev;
        /* Replicate the dialogue state DOS had at the
         * load screenshot. In the original, 13ad:0d84 queued
         * the "Load Adventure Ok" line (8 leading spaces,
         * colour 2 -- the exact dk_eng_dialogue_line_builder
         * call below, as in p0 mode) during the load, and the
         * line is still in the message box after Return. This
         * probe's resume path (load_save_file + resume_init +
         * 0f1e + 1205) never runs 0d84, so the Return frame
         * used to lack the line entirely (203px message diff:
         * 162 glyph px + 41px dialogue-rect edge). Queueing it
         * here only restores the initial state; the 30 frames
         * that follow may scroll or replace it exactly as real
         * flow would. Calling the real 0d84 instead would
         * reload the save, toggle overlay mode, restart the
         * song and reset 1564:01ac(100) AFTER resume_init /
         * 0f1e / 1205 -- an order the original never runs --
         * so the builder call is the faithful minimum.
         * unk_6cec = -1 for the same reason as p0 (mouse
         * off-grid; 2435:1d31 sets it in real flow). */
        st->unk_6cec = 0xFFFFu;
        dk_eng_dialogue_line_builder(st, "        Load Adventure Ok",
                                     2);
        /* Same 01ac(100) state restore as p0loop
         * (0d84 leaves unk_697e/unk_081a = 100; this probe's
         * 0f1e-then-1205 order leaves 97). */
        dk_eng_FUN_1564_01ac(st, 100);
        memset(&ev, 0, sizeof(ev));
        ev.type = DRAK_EVENT_KEY_DOWN;
        ev.key = DRAK_KEY_RETURN;
        drak_script_inject_delayed(&ev, 3);
        memset(&ev, 0, sizeof(ev));
        ev.type = DRAK_EVENT_KEY_UP;
        ev.key = DRAK_KEY_RETURN;
        drak_script_inject_delayed(&ev, 6);
    }
    (void)dk_engine_run_frames(st, frames);

    fb = drak_framebuffer();
    if (!fb) {
        printf("FAIL: no framebuffer\n");
        return 1;
    }
    {
        int nz = 0, i;
        for (i = 0; i < 320 * 200; i++)
            if (fb[i])
                nz++;
        printf("frames=%d fb_nonzero=%d\n", frames, nz);
        /* Regions reconstructed from the project notes §1.4 pixel
         * totals (sky and ground are given explicitly; the rest
         * factor exactly and tile the bottom strip):
         *   sky (64,3)-(319,40) = 9728
         *   ground (64,41)-(319,130) = 23040
         *   portraits (0,0)-(63,127) = 8192
         *   spell bar (0,131)-(56,195) = 3705
         *   message box (57,131)-(235,194) = 11456
         *   inventory (261,131)-(319,183) = 3127 */
        printf("sky(64,3-319,40)=%d ground(64,41-319,130)=%d "
               "portraits(0,0-63,127)=%d spellbar(0,131-56,195)=%d "
               "msgbox(57,131-235,194)=%d inventory(261,131-319,183)=%d\n",
               region_nonzero(fb, 64, 3, 319, 40),
               region_nonzero(fb, 64, 41, 319, 130),
               region_nonzero(fb, 0, 0, 63, 127),
               region_nonzero(fb, 0, 131, 56, 195),
               region_nonzero(fb, 57, 131, 235, 194),
               region_nonzero(fb, 261, 131, 319, 183));
    }
    f = fopen(out, "wb");
    if (!f) {
        printf("FAIL: cannot open %s\n", out);
        return 1;
    }
    if (fwrite(fb, 1, 320 * 200, f) != 320 * 200) {
        printf("FAIL: short write\n");
        fclose(f);
        return 1;
    }
    if (fclose(f) != 0) {
        printf("FAIL: short write to %s\n", out);
        return 1;
    }
    printf("wrote %s\n", out);
    return dump_palette_sidecar(out);
}
