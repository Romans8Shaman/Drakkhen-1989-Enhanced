/* main.c -- the engine main module (segments 1055, 13ad, 2e52, 22db).
 *
 * Port of the 41 `main` functions of logs/engine_subsystems.csv, the
 * frame loop, dk_input_pump, and the engine entry point
 * (FUN_13ad_182f).  See main.h and NOTES.md for the checklist,
 * the frame-order proof, the divergences, and the open items.
 *
 * DGROUP discipline: every offset is either a named field of
 * dk_engine_state_t or a dg_u8/dg_u16/dg_i16 access on
 * (uint8_t *)st + off with the DS offset in the comment.  The
 * 0x70F0..0x754F tail (stack_alias) is never read or written.
 *
 * RNG discipline: the engine never seeds its RNG (RNG_SEEDING.md);
 * dk_lcg_rand() / dk_lfsr_rand() only, never libc rand.
 *
 * Shims: the DOS calls the original made here (2a9f/2e4a/2b27 init,
 * 2b66:00bd retrace wait, 2998:0234/02de palette fades, 2aac/2b83
 * sound-driver init) have no port implementation; they map to the
 * platform layer (drak_platform_*, drak_sound_*, dk_wait_retrace) or
 * to a documented no-op.  See NOTES.md §3.
 */

#include "main.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "drakkhen/assets.h"
#include "drakkhen/bpe.h"
#include "drakkhen/platform.h"
#include "drakkhen/qol_info.h"
#include "drakkhen/qol_log.h"
#include "drakkhen/qol_map.h"
#include "drakkhen/qol_av.h"
#include "drakkhen/qol_panels.h"
#include "drakkhen/qol_pause.h"
#include "drakkhen/qol_settings.h"
#include "drakkhen/qol_status.h"
#include "drakkhen/qol_help.h"
#include "drakkhen/qol_saves.h" /* Save slots */
#include "drakkhen/qol_wiring.h" /* Wiring */
#include "drakkhen/qol_interface.h"

static int qol_handle_key(dk_engine_state_t *st, int key);
static int qol_panel_open(void);
static void qol_handle_panel_click(dk_engine_state_t *st, int button,
                                   int x, int y);
static void qol_on_load_save(dk_engine_state_t *st, const char *path);
static void qol_reset_session(void); 
#include "drakkhen/rng.h"
#include "drakkhen/save.h"
#include "drakkhen/script_input.h"
#include "drakkhen/text.h"
#include "drakkhen/types.h"
#include "drakkhen/world.h"
#include "engine_state.h"
#include "helpers/helpers.h"
#include "combat/combat.h"
#include "screens/screens.h"
#include "renderer/renderer.h"
#include "scripts/scripts.h"
#include "spells/spells.h"
#include "world/world.h"
#include "sound_game.h"

/* ------------------------------------------------------------------ */
/* DGROUP accessors (offsets are DS offsets, see engine_state.h).      */
/* ------------------------------------------------------------------ */

static uint8_t dg_u8(const dk_engine_state_t *st, uint16_t off)
{
    if (off >= sizeof(dk_engine_state_t))
        return 0;
    return ((const uint8_t *)st)[off];
}

static void dg_set_u8(dk_engine_state_t *st, uint16_t off, uint8_t v)
{
    if (off < sizeof(dk_engine_state_t))
        ((uint8_t *)st)[off] = v;
}

static uint16_t dg_u16(const dk_engine_state_t *st, uint16_t off)
{
    uint16_t v;
    if ((uint32_t)off + 2u > sizeof(dk_engine_state_t))
        return 0;
    memcpy(&v, (const uint8_t *)st + off, 2);
    return v;
}

static void dg_set_u16(dk_engine_state_t *st, uint16_t off, uint16_t v)
{
    if ((uint32_t)off + 2u > sizeof(dk_engine_state_t))
        return;
    memcpy((uint8_t *)st + off, &v, 2);
}

static int16_t dg_i16(const dk_engine_state_t *st, uint16_t off)
{
    int16_t v;
    if ((uint32_t)off + 2u > sizeof(dk_engine_state_t))
        return 0;
    memcpy(&v, (const uint8_t *)st + off, 2);
    return v;
}

/* ------------------------------------------------------------------ */
/* Module state.                                                       */
/* ------------------------------------------------------------------ */

static char g_game_dir[DRAK_PATH_MAX] = "";
static int g_force_speaker = 0;
/* Run-control state (quit flag, frame cap/count) lives in
 * drakkhen_core now (src/engine_run.c); see engine_run.h.  It
 * used to be file-static here, which broke the build once
 * screens.c needed it (verification fix). */
/* Headless auto-input / watchdog (see main.h).
 * g_pumps_since_frame is the watchdog budget counter (reset
 * only by a completed counted frame); g_pumps_since_auto is
 * the Return-tap spacing counter (also reset by each tap). */
#define DK_HEADLESS_RETURN_AFTER_PUMPS 8
#define DK_HEADLESS_F2_AFTER_PUMPS 72
/* 1024 pumps: legit waits resolve within ~72 (F2 drive dialogue);
 * a larger budget lets a stuck interior loop render thousands of
 * scene frames before aborting (ambient-spawn trap). */
#define DK_HEADLESS_PUMP_BUDGET 1024
static int g_headless_auto_input = 0;
static dk_engine_headless_abort_fn g_headless_abort_fn = NULL;
static void *g_headless_abort_ctx = NULL;
static int g_pumps_since_frame = 0;
static int g_pumps_since_auto = 0;
static int g_auto_input_count = 0;
/* The state the (void) 13ad:1137 mute wrapper toggles on; set by
 * dk_engine_frame() and by 182f at startup. */
static dk_engine_state_t *g_frame_st = NULL;

/* Heap buffers whose DGROUP farptr slots cannot hold a flat
 * pointer.  The buffers live here and are registered as renderer
 * blobs so the slots resolve (see NOTES.md §2, "heap farptrs");
 * a slot stays {0, 0} only when its load/registration failed. */
static uint8_t *g_font_buf;        /* 2c92:0006 font file (quete.fnt) */
static dk_farptr_t g_font_blob;    /* registered blob for g_font_buf */
static uint8_t *g_chunk_59f2;      /* 1205: shape-blob chunk (59f2) */
static uint8_t *g_chunk_6778;      /* 1205: NPC-table chunk (6778) */
static uint8_t *g_inte_buf;        /* 1205: inte_vga decoded file */
static uint8_t *g_inte_67a2;       /* 1205: inte table entry 0 (67a2) */
static uint8_t *g_inte_677c;       /* 1205: inte table entry 1 (677c) */
static uint8_t *g_buf_6754;        /* 1205: 0x83D6 scratch buffer (6754) */
static uint8_t *g_portrait_buf;    /* 14d9: four portrait buffers */
static dk_farptr_t g_portrait_blobs[4]; /* one registered blob per slice */
static uint8_t *g_intro_chunk;     /* 182f: intro chunk 5 */
static uint8_t *g_music_chunk;     /* 182f: music chunk 4 */
static dk_farptr_t g_npc_blob;     /* 1205: registered NPC-table blob */
static dk_farptr_t g_inte_blob;    /* 1205: registered inte blob */
static dk_farptr_t g_inte_677c_blob; /* 1205: 677c sub-blob (>64K off) */
static dk_farptr_t g_inte_59de_blob; /* 1205: 59de sub-blob (>64K off) */
static dk_farptr_t g_blob_59f2;    /* 1205: registered shape-chunk blob */
static dk_farptr_t g_blob_6754;    /* 1205: registered 0x83D6 buffer blob */

static uint32_t read_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* Frame-order log (white-box proof for the frame-order test). */
#define DK_ORDER_MAX 24
static const char *g_order[DK_ORDER_MAX];
static int g_order_n = 0;

static void note_order(const char *name)
{
    if (g_order_n < DK_ORDER_MAX)
        g_order[g_order_n++] = name;
}

/* Test-only allocation fault injection: while the
 * countdown is positive, main_malloc fails as if malloc had
 * returned NULL, decrementing it per attempt.  It covers this
 * module's own heap buffers (the 1205 0x83D6 scratch buffer and
 * the 14d9 portrait buffers); chunk/file loads allocate in
 * bpe.c/files.c and already fail through their NULL returns.
 * Production code never sets it. */
static int g_alloc_fail_countdown;

void dk_engine_fail_next_alloc_for_test(int count)
{
    g_alloc_fail_countdown = count > 0 ? count : 0;
}

static uint8_t *main_malloc(size_t size)
{
    if (g_alloc_fail_countdown > 0) {
        g_alloc_fail_countdown--;
        return NULL;
    }
    return (uint8_t *)malloc(size);
}

/* ------------------------------------------------------------------ */
/* Runtime configuration.                                              */
/* ------------------------------------------------------------------ */

void dk_engine_set_game_dir(const char *dir)
{
    if (dir) {
        /* An over-long dir fails closed (empty)
         * instead of truncating to a different directory. */
        if (strlen(dir) < sizeof(g_game_dir))
            strcpy(g_game_dir, dir);
        else
            g_game_dir[0] = '\0';
    }
    dk_eng_scripts_set_game_dir(g_game_dir);
    dk_eng_renderer_set_game_dir(g_game_dir);
    /* Coverage audit: screens' file loads (drk_file_open,
     * 1a4a:0114, 1564:0f5e) and world's 1264 scene refresh read
     * their own installed game directory, which nothing forwarded
     * to -- they fell back to bare filenames (the process working
     * directory) in production. */
    dk_eng_screens_set_game_dir(g_game_dir);
    dk_eng_world_set_game_dir(g_game_dir);
    /* Each engine launch is self-contained (the
     * launcher menu can relaunch in-process), so QoL session
     * state -- overlay, fog, log, pause/speed, panels,
     * autosave baseline, pending events, sticky/suppressed
     * buttons -- must not leak from the previous launch into
     * a new game.  Settings are deliberately kept. */
    qol_reset_session();
}

void dk_engine_set_force_speaker(int force)
{
    int want;
    g_force_speaker = force ? 1 : 0;
    /* Forcing the speaker must select the speaker driver, not
     * just the engine's sound_mode: the platform engine
     * defaults to AdLib, so a forced-MB run used to hand
     * speaker banks to the IFGM parser, which rejected them,
     * and every song/SFX stayed silent.  Apply it to a live
     * sound engine here; the startup paths apply it after
     * drak_sound_init (sound_init_for_mode below), since this
     * is normally called before sound is up. */
    want = g_force_speaker ? DRAK_SOUND_SPEAKER : DRAK_SOUND_ADLIB;
    if (drak_sound_driver() != 0 && drak_sound_driver() != want)
        drak_sound_set_driver(want);
}

/* Bring sound up in the driver the engine's sound_mode names
 * (see dk_engine_set_force_speaker).  A driver already in the
 * wanted mode is left alone: selecting it again would reset
 * the sequencers and drop the loaded banks. */
static void sound_init_for_mode(dk_engine_state_t *st)
{
    (void)drak_sound_init();
    if (drak_sound_driver() != 0 &&
        drak_sound_driver() != st->sound_mode)
        drak_sound_set_driver(st->sound_mode);
}

/* (dk_engine_set_frame_cap / frame_count / frame_cap_reached /
 * request_quit / quit_requested live in src/engine_run.c now;
 * see engine_run.h.  Verification fix.) */

void dk_engine_set_headless_auto_input(
    int enabled, dk_engine_headless_abort_fn abort_fn,
    void *abort_ctx)
{
    g_headless_auto_input = enabled != 0;
    g_headless_abort_fn = enabled ? abort_fn : NULL;
    g_headless_abort_ctx = enabled ? abort_ctx : NULL;
    /* The same abort bounds a corrupt REG script, which
     * never pumps input and so is invisible to the pump watchdog
     * (type>9 loop / uncapped recursion in 2645:0a3b). */
    dk_eng_scripts_set_headless_guard(enabled, abort_fn, abort_ctx);
    g_pumps_since_frame = 0;
    g_pumps_since_auto = 0;
    if (enabled)
        g_auto_input_count = 0;
}

int dk_engine_headless_auto_input_count(void)
{
    return g_auto_input_count;
}

/* Record one completed counted frame (see main.h for what
 * counts).  `only_if_capped` is for the 1055:0ff8 top loop:
 * uncapped interactive play must not grow the counter (the
 * original has no such counter; dk_engine_run_frames() callers
 * without a cap still rely on dk_engine_frame() counting).
 * The count is clamped at the cap so a nested loop completing
 * the last frame cannot make an outer frame overshoot it.
 * Completing a frame also resets the headless watchdog. */
static void note_frame_completed(int only_if_capped)
{
    dk_engine_note_frame_completed(only_if_capped);
    g_pumps_since_frame = 0;
    g_pumps_since_auto = 0;
}

void dk_engine_clear_quit(void)
{
    dk_engine_reset_run_state();
    g_pumps_since_frame = 0;
    g_pumps_since_auto = 0;
}

int dk_engine_frame_order(const char ***names_out)
{
    if (names_out)
        *names_out = g_order;
    return g_order_n;
}

/* Reset the frame-order log.  dk_engine_frame() does this itself
 * at the start of every frame; tests that call the 1180
 * dispatcher directly (Wave 3: the 0ff8 frame runner no longer
 * calls it) use this between calls so each check sees one
 * dispatcher's sequence. */
void dk_engine_reset_frame_order(void)
{
    g_order_n = 0;
}

/* ------------------------------------------------------------------ */
/* Shims for unported DOS calls (see NOTES.md §3).                     */
/* ------------------------------------------------------------------ */

/* 2b66:00bd -- the retrace wait.  In the port the frame pacing is
 * the executable's job; dk_wait_retrace() is the platform shim. */
static void wait_retrace(void)
{
    dk_wait_retrace();
}

/* 2a9f:0038/00c2/0006, 2e4a:000c, 2b27:0162, 2ac6:02be -- DOS
 * initialisation (interrupt vectors, file handles, timer).  The
 * port's platform layer owns all of this; nothing to do here. */
static void dos_init_shim(void)
{
}

/* 182f's DOS drive queries (2a9f:0038 current drive,
 * 2a9f:00c2 floppy count) were no-ops, leaving DGROUP 0x0582=0
 * and unk_674e=0, so 13ad:06a7 took mode -1 and the save/load
 * drive-selection dialogue never appeared.  The Steam/DOSBox
 * install runs from hard disk C: (drive 2, so 0x0582 =
 * (drive > 1) = 1) with one floppy (unk_674e = 1), giving
 * 06a7 mode 1 (F1 Drive A / F2 Hard Disk). */
static void dos_drive_init(dk_engine_state_t *st)
{
    st->unk_697c = 2;
    st->unk_674e = 1;
    dg_set_u16(st, 0x0582, 1);
}

/* 2b27:0193 / 2e4a:0036 -- DOS exit cleanup (restore vectors).
 * The platform layer owns this; the executable calls
 * drak_platform_shutdown(). */
static void dos_exit_shim(void)
{
}

/* copyprotect_gate -- 1e21:1149, the copy-protection gate.
 * Reachable (13ad:182f, 13ad:1180, 1055:0395) and ported
 * faithfully: while the u32 counter at DS:1B1A/1B1C is below
 * 0x4C1 it sets the DS:1B18 flag and increments, so the counter
 * caps at exactly 0x4C1 and the high word never carries.
 * The prompt call after the compare (push cs; call 1e21:0f81)
 * is skipped unconditionally in the Steam build by the 0xEB
 * byte at decoded offset 0x11D87 (GOG stock 0x75, jne), and
 * that skipped call is the prompt's only call site in the
 * image -- so copyprotect_prompt/dialog and the DATAEXT
 * readers 2a97:000c/0043 are dead code and deliberately not
 * implemented (proof:
 * the project notes).  DATAEXT
 * itself is still loaded into unk_696e by 1e21:11ec, as in
 * the original. */
static void copyprotect_gate(dk_engine_state_t *st)
{
    if (st->copyprotect_counter_hi == 0 &&
        st->copyprotect_counter < 0x4C1u) {
        st->copyprotect_flag = 1;
        st->copyprotect_counter =
            (uint16_t)(st->copyprotect_counter + 1u);
    }
}

/* ------------------------------------------------------------------ */
/* Local file/chunk loaders (2951/2c28/2c92 loaders are real
 * now -- renderer_chunk_loader.c / renderer_loader.c /
 * renderer_file_loader.c -- but main still loads what it needs
 * directly for buffer ownership/lifetime; see NOTES.md §3).
 * (previously described those loaders as no-op stubs.) */
/* ------------------------------------------------------------------ */

/* Read `name` from the game directory.  drak_read_file resolves
 * the basename case-insensitively (exact, UPPER, lower, unique
 * mixed case -- files.c; the shipped files are uppercase 8.3
 * while the DGROUP names are lowercase, and an extraction may
 * be any mixed case).  A path that would truncate fails
 * instead of silently opening a different file. */
static int read_game_file(const char *name, uint8_t **out,
                          size_t *len_out)
{
    char path[DRAK_PATH_MAX];
    int wrote;
    if (!name || !out)
        return -1;
    *out = NULL;
    /* The name comes from the live filename table or another
     * DGROUP string, so it must be a plain basename: a corrupt
     * entry such as "../outside.al" must not read outside the
     * game directory.  Backslash/colon are separator/drive
     * syntax only on Windows; on POSIX they are legal filename
     * characters. */
    if (g_game_dir[0] == '\0' || name[0] == '\0' ||
        strcmp(name, ".") == 0 || strcmp(name, "..") == 0 ||
        strchr(name, '/') != NULL)
        return -1;
#ifdef _WIN32
    if (strchr(name, '\\') != NULL || strchr(name, ':') != NULL)
        return -1;
#endif
    wrote = snprintf(path, sizeof(path), "%s/%s", g_game_dir, name);
    if (wrote < 0 || (size_t)wrote >= sizeof(path))
        return -1;
    *out = drak_read_file(path, len_out);
    return *out ? 0 : -1;
}

/* FUN_2951_000a's job: load a game file by name and BPE-decode its
 * chunk `chunk`.  Returns a malloc'd buffer (free with free()). */
static uint8_t *load_file_chunk(const char *name, int chunk,
                                size_t *out_len)
{
    uint8_t *file;
    size_t file_len = 0;
    uint8_t *decoded;
    if (read_game_file(name, &file, &file_len) != 0)
        return NULL;
    decoded = bpe_container_decode_chunk(file, file_len, chunk,
                                         out_len, NULL);
    free(file);
    return decoded;
}

/* Resolve a filename farptr from the DGROUP filename table
 * (filename_table_ptr, DS 0x1A30 = VGA table / 0x1A9C = the other
 * table -- see dk_engine_filename_table in engine_state.h) and
 * load + BPE-decode its chunk `chunk`.  The farptr entries are
 * DGROUP farptrs (offset, segment 0x13ad); the strings live in the
 * DGROUP image, so dk_eng_farptr_c resolves them.  Returns a
 * malloc'd buffer or NULL. */
static const char *table_name(dk_engine_state_t *st, int entry);

static uint8_t *load_table_chunk(dk_engine_state_t *st, int entry,
                                 int chunk, size_t *out_len)
{
    const char *name = table_name(st, entry);
    if (!name)
        return NULL;
    return load_file_chunk(name, chunk, out_len);
}

/* Resolve the filename string for a DK_FILE_* table entry from the
 * live filename table (the same resolution load_table_chunk
 * uses).  The port's dk_filename() is static to helpers.c, so
 * main resolves the table entry itself.  Returns NULL when the
 * table is not installed.  The entry index and the
 * table offset are bounds-checked -- the old form wrapped the
 * offset in 16 bits and memcpy'd from past the state image for
 * an out-of-range entry or a corrupt table pointer. */
static const char *table_name(dk_engine_state_t *st, int entry)
{
    dk_farptr_t name_fp;
    size_t table_off;
    if (!st || !st->filename_table_ptr.offset)
        return NULL;
    if (entry < 0 || entry >= (int)DK_FILENAME_COUNT)
        return NULL;
    table_off = (size_t)st->filename_table_ptr.offset +
                (size_t)entry * sizeof(name_fp);
    if (table_off + sizeof(name_fp) > sizeof(dk_engine_state_t))
        return NULL;
    memcpy(&name_fp, (const uint8_t *)st + table_off,
           sizeof(name_fp));
    return dk_eng_farptr_cstr(st, name_fp); 
}

/* FUN_2c92_0006's job: load the font file named by `name_fp`
 * (DGROUP 0x080C = "quete.fnt") and install it.  The file is a
 * plain (non-container) file; the bytes are registered as a
 * renderer blob so 2e33:00df can resolve them. */
static void load_font_file(dk_engine_state_t *st, dk_farptr_t name_fp)
{
    const char *name = dk_eng_farptr_cstr(st, name_fp);
    uint8_t *buf;
    size_t len = 0;
    dk_farptr_t fp;
    if (!name)
        return;
    if (read_game_file(name, &buf, &len) != 0 || len == 0) {
        free(buf);
        return;
    }
    fp = dk_eng_renderer_register_blob(buf, len);
    if (fp.offset == 0 && fp.segment == 0) {
        free(buf);
        return;
    }
    /* Release the previous font buffer instead of
     * leaking it (and its registry slot) on every repeat load.
     * Only free it while the registry still maps its slot to
     * that exact buffer: 11ec's old-font free may already have
     * released it, in which case the slot is empty or reused. */
    if (g_font_buf &&
        dk_eng_renderer_registered_blob(g_font_blob) == g_font_buf) {
        dk_eng_renderer_unregister_blob(g_font_blob);
        free(g_font_buf);
    }
    g_font_buf = buf;
    g_font_blob = fp;
    st->unk_59d8 = fp.offset;
    st->unk_59da = fp.segment;
    dk_eng_FUN_2e33_00df(st, fp, 3);
}

/* ------------------------------------------------------------------ */
/* dk_input_pump and the scancode table.                               */
/* ------------------------------------------------------------------ */

/* The AZERTY table from the creator port (port/src/creator/
 * creator_ui.c:41, DS:0x1062, 128 bytes, verbatim): scancode ->
 * the character the original's keyboard layout produces.  The
 * engine, like the creator, compares scancodes against this table
 * when a key's meaning depends on the layout (the game was written
 * for an AZERTY keyboard). */
static const uint8_t dk_azerty_table[128] = {
    /* 0x00 */ 0x00, 0x01, '1', '2', '3', '4', '5', '6',
               '7', '8', '9', '0', 0x00, '-', 0x0e, 0x00,
    /* 0x10 */ 'A', 'Z', 'E', 'R', 'T', 'Y', 'U', 'I',
               'O', 'P', 0x00, 0x00, 0x1c, 0x00, 'Q', 'S',
    /* 0x20 */ 'D', 'F', 'G', 'H', 'J', 'K', 'L', 'M',
               0x00, 0x00, 0x00, 0x00, 'W', 'X', 'C', 'V',
    /* 0x30 */ 'B', 'N', 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
               0x00, ' ', 0x00, 0xf1, 0xf2, 0xf3, 0xf4, 0xf5,
    /* 0x40 */ 0xf6, 0xf7, 0xf8, 0xf9, 0xfa, 0x00, 0x00, 0x00,
               0x00, 0x00, '-', 0x00, 0x00, 0x00, 0x00, 0x00,
    /* 0x50 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
               0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    /* 0x60 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
               '7', '8', '9', '4', '5', '6', '1', '2',
    /* 0x70 */ '3', '0', '.', 0x1c, 0x00, 0x00, 0x00, 0x00,
               ' ', 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
};

/* Translate one platform key to the original's Set-1 scancode.
 * Letters and digits go through the reverse AZERTY lookup (the
 * key types what it says); the fixed keys are direct.  This is
 * the creator's key_to_scancode verbatim (creator_ui.c): letters
 * arrive lowercase from the platform and the table holds
 * capitals, digits and '-' map as themselves.  0 = no scancode
 * for this key. */
uint8_t dk_engine_key_to_scancode(int key)
{
    int i;
    switch (key) {
    case DRAK_KEY_ESCAPE: return 0x01;
    case DRAK_KEY_TAB: return 0x0F;
    case DRAK_KEY_BACKSPACE: return 0x0E;
    case DRAK_KEY_RETURN: return 0x1C;
    case DRAK_KEY_SPACE: return 0x39;
    case DRAK_KEY_HOME: return 0x47;
    case DRAK_KEY_UP: return 0x48;
    case DRAK_KEY_PAGEUP: return 0x49;
    case DRAK_KEY_LEFT: return 0x4B;
    case DRAK_KEY_RIGHT: return 0x4D;
    case DRAK_KEY_END: return 0x4F;
    case DRAK_KEY_DOWN: return 0x50;
    case DRAK_KEY_PAGEDOWN: return 0x51;
    case DRAK_KEY_INSERT: return 0x52;
    case DRAK_KEY_DELETE: return 0x53;
    case DRAK_KEY_F1: return 0x3B;
    case DRAK_KEY_F2: return 0x3C;
    case DRAK_KEY_F3: return 0x3D;
    case DRAK_KEY_F4: return 0x3E;
    case DRAK_KEY_F5: return 0x3F;
    case DRAK_KEY_F6: return 0x40;
    case DRAK_KEY_F7: return 0x41;
    case DRAK_KEY_F8: return 0x42;
    case DRAK_KEY_F9: return 0x43;
    case DRAK_KEY_F10: return 0x44;
    default:
        break;
    }
    if (key >= 'a' && key <= 'z')
        key -= 'a' - 'A';
    if (key >= 0 && key < 128) {
        for (i = 1; i < 128; i++) {
            if (dk_azerty_table[i] == (uint8_t)key)
                return (uint8_t)i;
        }
    }
    return 0;
}

/* Sticky-button state and modal-panel button
 * suppression, file-scope so session/panel resets can clear
 * them (they were pump-local statics). */
static qol_sticky_buttons_t s_qol_sticky;
static int s_qol_sticky_ready;
static uint16_t s_qol_suppressed_buttons;

static void pump_pointer_key(dk_engine_state_t *st, uint8_t sc,
                             int down)
{
    uint8_t bits = st->pointer_state.dir_bits;
    switch (sc) {
    case 0x48: /* up */
        bits = (uint8_t)(down ? (bits | DK_DIR_UP)
                              : (bits & ~DK_DIR_UP));
        break;
    case 0x50: /* down */
        bits = (uint8_t)(down ? (bits | DK_DIR_DOWN)
                              : (bits & ~DK_DIR_DOWN));
        break;
    case 0x4B: /* left */
        bits = (uint8_t)(down ? (bits | DK_DIR_LEFT)
                              : (bits & ~DK_DIR_LEFT));
        break;
    case 0x4D: /* right */
        bits = (uint8_t)(down ? (bits | DK_DIR_RIGHT)
                              : (bits & ~DK_DIR_RIGHT));
        break;
    case 0x39: /* space */
        bits = (uint8_t)(down ? (bits | DK_DIR_SPACE)
                              : (bits & ~DK_DIR_SPACE));
        break;
    default:
        break;
    }
    st->pointer_state.dir_bits = bits;
    /* The keyboard button keys are derived from held state at
     * the end of the pump (see dk_input_pump_internal). */
    /* The pointer itself is stepped from dir_bits by the timer
     * update at the end of the pump (2b27:031c); a
     * mouse move event sets the pointer directly (below). */
}

/* Timer pointer step: the original's timer handler
 * (2b27:02b6 -> 031c, the creator's 132f:0328 shifted) stepped
 * the pointer from dir_bits with acceleration, clamped to
 * x 0..310, y 0..190, at the PIT callback rate
 * 1193182/(5461*4) = 54.623 Hz asynchronously.  The port
 * previously never stepped the engine pointer, so a stick or
 * arrow user could walk/turn/press but not aim.  Flattened
 * into the pump exactly as the creator's: real
 * elapsed time interactively (exact-rational accumulator, no
 * drift), one virtual tick per non-passive pump while scripted
 * input is active so deterministic schedules stay pump-counted.
 * Passive pumps apply real elapsed time only (the intro/fade
 * polls the original's asynchronous callback also ran during);
 * scripted passive pumps do not step. */
static int s_ptr_step_suppressed; /* arrows = travel here */
static int s_ptr_accel_shift;
static int s_ptr_accel_count;
static uint64_t s_ptr_step_accum;
static uint32_t s_ptr_clock_ms;
static int s_ptr_clock_valid;

#define DK_PTR_PIT_HZ 1193182u
#define DK_PTR_STEP_SCALED (21844u * 1000u)

/* Fast-forward the owed steps in closed form
 * instead of stepping one by one: a huge elapsed time (a
 * multi-week suspend, a tick-counter wrap) owed hundreds of
 * millions of steps and hung the pump catching up.  Direction
 * is fixed for the whole advance, acceleration saturates at
 * shift 2 after at most two raises, and the pointer clamps
 * monotonically, so the result -- position, accel
 * count/shift, remainder -- is exactly the per-step loop's
 * (the creator's advance does the same). */
static void engine_pointer_advance_scaled(dk_engine_state_t *st,
                                          uint64_t scaled)
{
    static const int8_t dx_table[16] = {
        0, 0, 0, 0, -1, -1, -1, 0, 1, 1, 1, 0, 0, 0, 0, 0
    };
    static const int8_t dy_table[16] = {
        0, -1, 1, 0, 0, -1, 1, 0, 0, -1, 1, 0, 0, 0, 0, 0
    };
    uint64_t total = s_ptr_step_accum + scaled;
    uint64_t left = total / DK_PTR_STEP_SCALED;
    uint64_t magnitude = 0;
    int dir;
    int64_t nx, ny;

    s_ptr_step_accum = total % DK_PTR_STEP_SCALED;
    if (left == 0)
        return;
    dir = st->pointer_state.dir_bits & 0x0F;
    if (dir == 0) {
        s_ptr_accel_shift = 0;
        s_ptr_accel_count = 0;
    } else {
        if (s_ptr_accel_count < 0 || s_ptr_accel_count > 9)
            s_ptr_accel_count = 0;
        if (s_ptr_accel_shift < 0)
            s_ptr_accel_shift = 0;
        if (s_ptr_accel_shift > 2)
            s_ptr_accel_shift = 2;
        while (left > 0) {
            uint64_t to_raise;
            if (s_ptr_accel_shift >= 2) {
                magnitude += left * 4u;
                s_ptr_accel_count =
                    (int)((s_ptr_accel_count + left) % 10u);
                left = 0;
                break;
            }
            to_raise = (uint64_t)(10 - s_ptr_accel_count);
            if (left < to_raise) {
                magnitude += left *
                             (uint64_t)(1 << s_ptr_accel_shift);
                s_ptr_accel_count += (int)left;
                left = 0;
            } else {
                magnitude += (to_raise - 1) *
                                 (uint64_t)(1 << s_ptr_accel_shift) +
                             (uint64_t)(2 << s_ptr_accel_shift);
                left -= to_raise;
                s_ptr_accel_count = 0;
                s_ptr_accel_shift++;
            }
        }
    }
    nx = (int64_t)st->pointer_state.ptr_x +
         (int64_t)dx_table[dir] * (int64_t)magnitude;
    ny = (int64_t)st->pointer_state.ptr_y +
         (int64_t)dy_table[dir] * (int64_t)magnitude;
    st->pointer_state.ptr_x =
        (uint16_t)(nx < 0 ? 0 : nx > 310 ? 310 : nx);
    st->pointer_state.ptr_y =
        (uint16_t)(ny < 0 ? 0 : ny > 190 ? 190 : ny);
}

static void engine_pointer_timer_update(dk_engine_state_t *st,
                                        int passive)
{
    uint32_t now;

    if (s_ptr_step_suppressed) {
        /* Arrow keys mean travel in this context (top-level
         * loop, individual-mode arrow exit), not pointer
         * aiming: do not step the pointer, and discard the
         * owed time/acceleration so aiming does not lurch
         * when a modal context resumes stepping.  Mouse-move
         * events still place the pointer directly. */
        s_ptr_accel_shift = 0;
        s_ptr_accel_count = 0;
        s_ptr_step_accum = 0;
        if (drak_script_input_active()) {
            s_ptr_clock_valid = 0;
        } else {
            s_ptr_clock_ms = drak_ticks_ms();
            s_ptr_clock_valid = 1;
        }
        return;
    }

    if (drak_script_input_active()) {
        s_ptr_clock_valid = 0;
        if (!passive)
            engine_pointer_advance_scaled(st, DK_PTR_STEP_SCALED);
        return;
    }
    now = drak_ticks_ms();
    if (s_ptr_clock_valid)
        engine_pointer_advance_scaled(
            st, (uint64_t)(now - s_ptr_clock_ms) * DK_PTR_PIT_HZ);
    s_ptr_clock_ms = now;
    s_ptr_clock_valid = 1;
}

/* passive: deliver pending real/scripted-due events
 * and refresh level state (arrows, joystick) exactly as a
 * regular pump, but do not advance the scripted pump counter
 * and do not count toward / inject the headless auto-input
 * schedule.  The intro scroll and palette fades poll input
 * state the original's ISR updated asynchronously; pumping
 * them regularly would inject auto-Return taps during the
 * scroll and move the F2 drive-dialogue tap (pump 72) into
 * it, shifting every deterministic headless schedule.  A
 * passive pump keeps those schedules byte-identical while a
 * real key/click/stick press during the scroll is seen at
 * once, as in the original. */
static void dk_input_pump_internal(dk_engine_state_t *st, int passive)
{
    drak_event ev;
    if (!st)
        return;
    /* Scripted input advances one pump per invocation (see
     * script_input.h): this is what lets a scheduled release
     * arrive in the middle of an input wait below. */
    if (!passive)
        drak_script_begin_pump();
    if (!passive && g_headless_auto_input) {
        /* Headless deterministic run (see main.h):
         * a wait that pumps repeatedly without completing a
         * frame gets the faithful player input for it -- a
         * Return tap -- and a wait Return cannot satisfy is
         * aborted by budget instead of hanging forever.  The
         * tap press is delivered by the next pump and the
         * release by the one after (see script_input.h). */
        g_pumps_since_frame++;
        g_pumps_since_auto++;
        if (g_pumps_since_frame > DK_HEADLESS_PUMP_BUDGET) {
            dk_engine_headless_abort_fn fn = g_headless_abort_fn;
            void *ctx = g_headless_abort_ctx;
            g_headless_auto_input = 0;
            g_headless_abort_fn = NULL;
            g_headless_abort_ctx = NULL;
            if (fn)
                fn(ctx); /* must not return */
            dk_engine_request_quit();
        } else if (g_pumps_since_frame ==
                   DK_HEADLESS_F2_AFTER_PUMPS) {
            /* Drive-selection dialogue (13ad:04f8): F2 = hard
             * disk.  See main.h.  This replaces the Return tap
             * due this cycle: queued behind it, the F2 press
             * and release would be delivered by the same pump
             * and the dialogue would never see the press. */
            if (drak_script_inject_key_tap(DRAK_KEY_F2))
                g_auto_input_count++;
            g_pumps_since_auto = 0;
        } else if (g_pumps_since_auto >
                   DK_HEADLESS_RETURN_AFTER_PUMPS) {
            if (drak_script_inject_key_tap(DRAK_KEY_RETURN))
                g_auto_input_count++;
            g_pumps_since_auto = 0;
        }
    }
    /* A click reads as 2 for exactly one pump, then 1 while held
     * (the creator's just-clicked semantics) -- buttons_a only.
     * buttons_b is a LEVEL bitmask (see below); it is not
     * degraded here. */
    if (st->pointer_state.buttons_a == 2)
        st->pointer_state.buttons_a = 1;
    /* Press edges seen in this drain, latched for
     * exactly this pump (applied after the level
     * derivation below): a press+release that both
     * queue during one present interval was drained
     * together and left no trace in last_scancode /
     * buttons_b, so waits never saw the tap.  The
     * original's ISR + fast polling saw it.  The next
     * pump re-derives levels and clears the latch, so
     * wait-for-release loops still terminate. */
    {
        uint8_t latch_scancode = 0;
        uint16_t latch_buttons_b = 0;
        /* Button bits pressed while a QoL panel was open
         * during this drain.  The level suppression below
         * only records bits held at the end of a pump that
         * ends with the panel still open, so a press inside
         * the panel followed by the closing key in the same
         * drain used to fire in the game: as a level if
         * still held, and via the press-edge latch if it
         * was a tap.  Such presses are not latched, and
         * their bits merge into the suppressed set below
         * (a release in the same drain clears the bit, so
         * a fresh press after the close still fires). */
        uint16_t panel_suppressed_buttons = 0;
    while (drak_poll_event(&ev)) {
        switch (ev.type) {
        case DRAK_EVENT_QUIT:
            dk_engine_request_quit();
            break;
        case DRAK_EVENT_KEY_DOWN: {
            uint8_t sc = dk_engine_key_to_scancode(ev.key);
            if (qol_panel_open()) {
                if (sc == 0x39 || sc == 0x11 || sc == 0x53)
                    panel_suppressed_buttons = (uint16_t)(
                        panel_suppressed_buttons | 1u);
                if (sc == 0x10 || sc == 0x52)
                    panel_suppressed_buttons = (uint16_t)(
                        panel_suppressed_buttons | 2u);
            }
            if (qol_handle_key(st, ev.key))
                break;
            if (sc == 0)
                break;
            st->pointer_state.last_scancode = sc;
            latch_scancode = sc;
            if (sc == 0x39 || sc == 0x11 || sc == 0x53)
                latch_buttons_b = (uint16_t)(latch_buttons_b | 1u);
            if (sc == 0x10 || sc == 0x52)
                latch_buttons_b = (uint16_t)(latch_buttons_b | 2u);
            pump_pointer_key(st, sc, 1);
            break;
        }
        case DRAK_EVENT_KEY_UP: {
            uint8_t sc = dk_engine_key_to_scancode(ev.key);
            if (sc == 0x39 || sc == 0x11 || sc == 0x53)
                panel_suppressed_buttons = (uint16_t)(
                    panel_suppressed_buttons & ~1u);
            if (sc == 0x10 || sc == 0x52)
                panel_suppressed_buttons = (uint16_t)(
                    panel_suppressed_buttons & ~2u);
            if (sc == 0)
                break;
            /* Key-up clears last_scancode only if it matches the
             * key still held down (the ISR's behaviour). */
            if (st->pointer_state.last_scancode == sc)
                st->pointer_state.last_scancode = 0;
            pump_pointer_key(st, sc, 0);
            break;
        }
        case DRAK_EVENT_MOUSE_MOVE:
            st->pointer_state.ptr_x =
                (uint16_t)(ev.mouse_x < 0 ? 0
                           : ev.mouse_x > 310 ? 310 : ev.mouse_x);
            st->pointer_state.ptr_y =
                (uint16_t)(ev.mouse_y < 0 ? 0
                           : ev.mouse_y > 190 ? 190 : ev.mouse_y);
            break;
        case DRAK_EVENT_MOUSE_BUTTON: {
            st->pointer_state.ptr_x =
                (uint16_t)(ev.mouse_x < 0 ? 0
                           : ev.mouse_x > 310 ? 310 : ev.mouse_x);
            st->pointer_state.ptr_y =
                (uint16_t)(ev.mouse_y < 0 ? 0
                           : ev.mouse_y > 190 ? 190 : ev.mouse_y);
            /* Wave 3 fix (2026-11-28): the mouse buttons are a
             * LEVEL bitmask on buttons_b, not a 2-then-1
             * transient.  Evidence: the DGROUP key table
             * (0x3D87) and the keyboard ISR (2b27:0093) put
             * Space/W-position/Delete in buttons_b bit 0 and Q-position/Insert in
             * bit 1, held while the key is down; every consumer
             * of buttons_b -- the click dispatcher (button 1 =
             * act/open, button 2 = select/step), the spell bar
             * (1 = toggle weapon, 2 = step spell), the cast
             * path (1 = cast, 2 = move-to) and the character
             * screen (1 = exit, 2 = load) -- reads those two
             * values as two different buttons, not as
             * just-pressed vs held.  The mouse maps the same
             * way through the original mouse table at DGROUP
             * 0x3CF6 (int 33h BX index -> buttons_b): BX=1
             * (left) -> 2, BX=2 (right) -> 1, BX=3 -> 3
             * (DOSBox left-click selects the Save
             * menu row, whose original test is buttons_b==2).
             * The old model (right
             * click = 2 for one pump, then 1) made a right
             * click hit BOTH branches in turn -- e.g. a
             * spell-bar click stepped the spell and then
             * toggled weapon mode, and a character-screen
             * click loaded the game and then could never exit
             * it (139f's entry wait consumed the held 1).  The
             * left click still sets buttons_a as before (the
             * creator's just-clicked semantics); the engine
             * never reads buttons_a. */
            if (qol_settings_current()->accessibility.sticky_buttons &&
                (ev.mouse_button == 1 || ev.mouse_button == 3)) {
                bool logical = false;
                if (!s_qol_sticky_ready) {
                    qol_sticky_buttons_init(&s_qol_sticky, true);
                    s_qol_sticky_ready = 1;
                }
                if (!qol_sticky_buttons_event(
                        &s_qol_sticky, ev.mouse_button,
                        ev.mouse_pressed, &logical))
                    break; /* physical release swallowed */
                ev.mouse_pressed = logical;
            }
            if (ev.mouse_button == 1)
                st->pointer_state.buttons_a = (uint16_t)(
                    ev.mouse_pressed && !qol_panel_open() ? 2 : 0);
            /* Modal panels react to the mouse (spell
             * cells, save rows, inventory rows, manual
             * pages; right-click or click outside closes).
             * The press is still recorded as suppressed
             * below, so holding the button through the
             * close cannot fire it in the game. */
            if (ev.mouse_pressed && qol_panel_open())
                qol_handle_panel_click(st, ev.mouse_button,
                                       ev.mouse_x, ev.mouse_y);
            if (ev.mouse_pressed && qol_panel_open())
                panel_suppressed_buttons = (uint16_t)(
                    panel_suppressed_buttons |
                    (ev.mouse_button == 1 ? 2u : 1u));
            else if (ev.mouse_pressed && ev.mouse_button == 1)
                latch_buttons_b = (uint16_t)(latch_buttons_b | 2u);
            else if (ev.mouse_pressed)
                latch_buttons_b = (uint16_t)(latch_buttons_b | 1u);
            else
                panel_suppressed_buttons = (uint16_t)(
                    panel_suppressed_buttons &
                    ~(ev.mouse_button == 1 ? 2u : 1u));
            /* buttons_b is derived from the held mouse/keyboard
             * state after the drain, below. */
            break;
        }
        default:
            break;
        }
    }
    /* Derive arrow bits from held state every pump:
     * event handling above sets/clears them, but OR-only held
     * checks latched a released arrow forever.  The 0x80 bit
     * is derived the same way: Space held, or
     * joystick button 1 below -- event-only management would
     * latch it after a stick-button release. */
    st->pointer_state.dir_bits &=
        (uint8_t)(~(DK_DIR_UP | DK_DIR_DOWN | DK_DIR_LEFT |
                   DK_DIR_RIGHT | DK_DIR_SPACE) & 0xFFu);
    if (drak_key_is_down(DRAK_KEY_UP))
        st->pointer_state.dir_bits |= DK_DIR_UP;
    if (drak_key_is_down(DRAK_KEY_DOWN))
        st->pointer_state.dir_bits |= DK_DIR_DOWN;
    if (drak_key_is_down(DRAK_KEY_LEFT))
        st->pointer_state.dir_bits |= DK_DIR_LEFT;
    if (drak_key_is_down(DRAK_KEY_RIGHT))
        st->pointer_state.dir_bits |= DK_DIR_RIGHT;
    /* Diagonal key-table entries (same DS:3D87 table
     * as the creator): Home/PgUp/End/PgDn scancodes
     * 0x47/0x49/0x4F/0x51 carry flag pairs 5/9/6/10.  Physical
     * numpad corners arrive as digit codes from the platform
     * and stay indistinguishable from the digit row (creator
     * README documents the limitation). */
    if (drak_key_is_down(DRAK_KEY_HOME))
        st->pointer_state.dir_bits |= DK_DIR_UP | DK_DIR_LEFT;
    if (drak_key_is_down(DRAK_KEY_PAGEUP))
        st->pointer_state.dir_bits |= DK_DIR_UP | DK_DIR_RIGHT;
    if (drak_key_is_down(DRAK_KEY_END))
        st->pointer_state.dir_bits |= DK_DIR_DOWN | DK_DIR_LEFT;
    if (drak_key_is_down(DRAK_KEY_PAGEDOWN))
        st->pointer_state.dir_bits |= DK_DIR_DOWN | DK_DIR_RIGHT;
    if (drak_key_is_down(DRAK_KEY_SPACE))
        st->pointer_state.dir_bits |= DK_DIR_SPACE;
    /* Joystick: read only while a calibration is
     * stored, as in the original (engine 2b27:0217/02b6 gate
     * on the launcher's calibration flag; an uncalibrated or
     * absent stick contributes nothing, so keyboard/mouse
     * play and headless schedules are unaffected).  Axis bits
     * merge with the arrow bits; button 1 = buttons_b 1 +
     * dir_bits 0x80, button 2 = buttons_b 2 (platform.h).  The
     * original's stick/mouse/keyboard handlers each overwrote
     * buttons_b (last writer wins); the port ORs the sources,
     * as it already did for mouse+keyboard. */
    {
        drak_joystick_calibration_t cal;
        drak_joystick_state_t joy;
        uint16_t joy_buttons_b = 0;
        if (drak_joystick_get_calibration(&cal) &&
            drak_joystick_poll(&joy)) {
            st->pointer_state.dir_bits |=
                (uint8_t)drak_joystick_dir_bits(&joy, &cal);
            if (joy.buttons & 1u)
                joy_buttons_b |= 1u;
            if (joy.buttons & 2u)
                joy_buttons_b |= 2u;
        }
        /* Mouse + keyboard button bits, derived from held
         * state every pump (mouse left/Q-position/Insert = 2,
         * mouse right+middle/Space/W-position/Delete = 1;
         * DGROUP key table 0x3D87 + mouse table 0x3CF6, both
         * levels).  Event-latched bits used to stick when a
         * release never arrived as an event -- focus loss, a
         * cleared script, or quitting to the launcher menu
         * with a button held and starting again.  Sticky
         * buttons are the one logical level that outlives the
         * physical release, so they read the sticky state. */
        {
            uint32_t mouse_mask = 0;
            uint16_t level_buttons_b = joy_buttons_b;
            bool sticky =
                qol_settings_current()->accessibility.sticky_buttons &&
                s_qol_sticky_ready;
            drak_mouse_state(NULL, NULL, &mouse_mask);
            if (sticky ? s_qol_sticky.logical_down[1]
                       : (mouse_mask & 1u) != 0)
                level_buttons_b = (uint16_t)(level_buttons_b | 2u);
            if (sticky ? s_qol_sticky.logical_down[3]
                       : (mouse_mask & 4u) != 0)
                level_buttons_b = (uint16_t)(level_buttons_b | 1u);
            if (mouse_mask & 2u)
                level_buttons_b = (uint16_t)(level_buttons_b | 1u);
            if (drak_key_is_down(DRAK_KEY_SPACE) ||
                drak_key_is_down('w') ||
                drak_key_is_down(DRAK_KEY_DELETE))
                level_buttons_b = (uint16_t)(level_buttons_b | 1u);
            if (drak_key_is_down('q') ||
                drak_key_is_down(DRAK_KEY_INSERT))
                level_buttons_b = (uint16_t)(level_buttons_b | 2u);
            st->pointer_state.buttons_b = level_buttons_b;
        }
    }
    qol_movement_state_set(
        &qol_settings_current()->movement,
        drak_key_is_down(DRAK_KEY_LSHIFT) ||
            drak_key_is_down(DRAK_KEY_RSHIFT),
        drak_key_is_down(DRAK_KEY_LALT) ||
            drak_key_is_down(DRAK_KEY_RALT),
        drak_key_is_down(DRAK_KEY_LEFT),
        drak_key_is_down(DRAK_KEY_RIGHT));
    if (qol_panel_open()) {
        st->pointer_state.dir_bits &=
            (uint8_t)(~(DK_DIR_UP | DK_DIR_DOWN | DK_DIR_LEFT |
                       DK_DIR_RIGHT | DK_DIR_SPACE) & 0xFFu);
        /* Isolate modal panels from button levels.
         * A mouse/stick/keyboard button pressed or held
         * inside the panel used to fire in the game the
         * moment the panel closed (buttons_b is a level,
         * re-derived from held mouse/keyboard/joystick state).
         * Record and mask held bits until release, and clear
         * the sticky latch. */
        st->pointer_state.buttons_b = qol_panel_button_suppress(
            &s_qol_suppressed_buttons, true,
            st->pointer_state.buttons_b);
        st->pointer_state.buttons_a = 0;
        qol_sticky_buttons_init(&s_qol_sticky, true);
        s_qol_sticky_ready = 1;
        qol_movement_state_reset();
    } else if (s_qol_suppressed_buttons != 0 ||
               panel_suppressed_buttons != 0) {
        s_qol_suppressed_buttons = (uint16_t)(
            s_qol_suppressed_buttons | panel_suppressed_buttons);
        st->pointer_state.buttons_b = qol_panel_button_suppress(
            &s_qol_suppressed_buttons, false,
            st->pointer_state.buttons_b);
    }
    /* A press latched before a panel opened later in this
     * same drain must not surface while the panel is open;
     * the gated frame would not dispatch it, but the next
     * pump re-derives levels and the tap is simply lost,
     * exactly as a held level is masked above. */
    if (!qol_panel_open()) {
        if (latch_scancode != 0 &&
            st->pointer_state.last_scancode == 0)
            st->pointer_state.last_scancode = latch_scancode;
        st->pointer_state.buttons_b = (uint16_t)(
            st->pointer_state.buttons_b | latch_buttons_b);
    }
    }
    /* Timer pointer step, after the mouse/stick/
     * keyboard refresh, as the original callback ran after
     * its input handlers. */
    engine_pointer_timer_update(st, passive);
    /* Modal waits only pump: redraw a moved pointer on
     * the presented framebuffer now, or it stays frozen
     * at its old spot until the wait ends (OS cursor is
     * hidden).  No-op when unmoved / nothing presented. */
    dk_eng_pointer_fb_refresh(st);
}

void dk_input_pump(dk_engine_state_t *st)
{
    dk_input_pump_internal(st, 0);
}

void dk_input_pump_passive(dk_engine_state_t *st)
{
    dk_input_pump_internal(st, 1);
}

/* Pump in a context where arrow keys travel instead of
 * aiming the pointer (see engine_pointer_timer_update).
 * Only the direct pump is suppressed: nested modal loops
 * entered from it pump normally and keep arrow aiming. */
static void dk_input_pump_travel(dk_engine_state_t *st)
{
    int prev = s_ptr_step_suppressed;
    s_ptr_step_suppressed = 1;
    dk_input_pump(st);
    s_ptr_step_suppressed = prev;
}

/* ------------------------------------------------------------------ */
/* State setup / save files.                                           */
/* ------------------------------------------------------------------ */

int dk_engine_load_dgroup_mem(dk_engine_state_t *st, const uint8_t *img,
                              size_t len)
{
    if (!st || !img)
        return -1;
    /* The DGROUP image is 0x4960 bytes at IMAGE offset 0x1FD40
     * (test_engine_state.c uses the same offsets).  `img` is the
     * whole decoded MZ file (159,904 bytes), so the file offset is
     * the MZ header size + 0x1FD40 -- the header size comes from
     * e_cparhdr (0x2A00 for the shipped engine).  Wave 3 fix
     * (2026-11-28): the old code copied from img + 0x1FD40,
     * i.e. 0x2A00 bytes too early, so the "DGROUP image" was
     * actually code and data from before DGROUP -- every DGROUP
     * table the engine read at runtime (sine tables, the
     * filename table, the zone rects, the NPC defaults) was
     * garbage, the filename table pointer resolved to nothing
     * (no zone data ever loaded), and last_scancode initialised
     * to 0x8E from a code byte instead of the real 0x00.  The
     * tests were unaffected: they all strip the header
     * themselves (bin + 0x2A00 + 0x1FD40). */
    if (len < 10 || img[0] != 'M' || img[1] != 'Z')
        return -1;
    {
        size_t header =
            ((size_t)img[8] | ((size_t)img[9] << 8)) * 16u;
        size_t dgroup_off = header + (size_t)0x1FD40;
        if (len < dgroup_off + (size_t)0x4960)
            return -1;
        memset(st, 0, sizeof(*st));
        memcpy(st, img + dgroup_off, 0x4960);
    }
    return 0;
}

int dk_engine_load_dgroup(dk_engine_state_t *st, const char *path)
{
    uint8_t *img;
    size_t len = 0;
    int rc;
    if (!st || !path)
        return -1;
    img = drak_read_file(path, &len);
    if (!img)
        return -1;
    rc = dk_engine_load_dgroup_mem(st, img, len);
    free(img);
    return rc;
}

/* The PERSO.SAV marshal layout (FUN_13ad_0749 writes it, 13ad:09c7
 * reads it back; dk_save_encode adds the checksum at +0x7C8):
 *   +0x000  u8  last_scancode (written, ignored on load)
 *   +0x001  u8  zone_sub | 0x10
 *   +0x002  u16 current_char_index
 *   +0x004  4 party records (0x668)
 *   +0x66C  save globals (0x50)
 *   +0x6BC  member counters (0x40)
 *   +0x6FC  quest counters (0xCC)
 *   +0x7C8  u16 checksum (sum of the encoded bytes [0, 0x7C8)) */

int dk_engine_load_save_file(dk_engine_state_t *st, const char *path)
{
    uint8_t *file;
    size_t len = 0;
    dk_perso_save_t save;
    size_t i;
    if (!st || !path)
        return -1;
    file = drak_read_file(path, &len);
    /* Original requires exact size (2000-byte cap read);. */
    if (!file || len != DK_PERSO_SIZE) {
        free(file);
        return -1;
    }
    memcpy(&save, file, sizeof(save));
    free(file);
    dk_save_decode((uint8_t *)&save);
    /* Byte 0 (last_scancode) is discarded by the original loader. */
    st->zone_sub = (uint8_t)(save.zone_flags & 0x0F);
    st->current_char_index = save.current_char_index;
    memcpy(st->party_records, save.party, sizeof(st->party_records));
    memcpy(&st->save_globals, &save.globals,
           sizeof(st->save_globals));
    memcpy(st->member_counters, save.member_counters,
           sizeof(st->member_counters));
    memcpy(st->quest_counters, save.quest_counters,
           sizeof(st->quest_counters));
    /* The per-record fixups the original loader applies
     * (13ad:09c7, also in helpers' save_loader): the Recuperation
     * bits (effect_flags high word 0x6000), unk_39 |= 0x11, the
     * monster class mask cleared, the runtime pointer re-pointed
     * at index_ptr_table[1], unk_3e cleared; the two globals flags
     * set to 0xFF. */
    for (i = 0; i < 4; i++) {
        dk_char_record_t *rec = &st->party_records[i];
        rec->effect_flags |= 0x60000000u;
        rec->unk_39 = (uint8_t)(rec->unk_39 | 0x11);
        rec->class_mask_monster = 0;
        rec->runtime_ptr = st->index_ptr_table[1];
        rec->unk_3e = 0;
    }
    st->save_globals.flag_dd = 0xFF;
    st->save_globals.flag_e1 = 0xFF;
    /* The current-character pointer follows the index: the
     * original loader's tail calls 170e:0006(current_char_index),
     * which sets current_char_ptr to the party record itself
     * (DGROUP:0x5A2E + idx * 0x19A), NOT to the record's
     * runtime_ptr (the frame list at index_ptr_table[1]).
     * Copying runtime_ptr here (the old code) made every
     * current-char consumer read/write the frame-list table as
     * a character record -- e.g. a script XP grant wrote
     * experience at DGROUP:0x1E80, corrupting the frame list
     * and crashing the sprite draw (tour, leg 8). */
    if (st->current_char_index < 4) {
        st->current_char_ptr.offset = (uint16_t)(
            0x5A2Eu + (unsigned)st->current_char_index * 0x19Au);
        st->current_char_ptr.segment = DK_DGROUP_SEG;
    }
    /* zone_id is derived from the loaded clock (arc_table[clock+1])
     * -- the loader's garbled assignment (helpers NOTES.md leaves
     * it open; the expression is the same one 015c uses, and for
     * the user's save it gives 15, the value 182f sets -- see
     * NOTES.md). */
    if (st->save_globals.clock_a < 9)
        st->zone_id = st->arc_table[st->save_globals.clock_a + 1];
    qol_on_load_save(st, path); /* Fog + night count */
    return 0;
}

int dk_engine_write_save_file(dk_engine_state_t *st, const char *path)
{
    dk_perso_save_t save;
    if (!st || !path)
        return -1;
    memset(&save, 0, sizeof(save));
    /* Byte0 = 0: this UI-less writer mirrors the
     * 0749 marshal, whose last_scancode source has just been
     * cleared by 04f8's entry/exit key-release waits in the
     * drive dialogue (06a7 mode 1, F2 hard disk -- the resumed
     * state dos_drive_init installs), matching every original
     * DOS save.  Copying the live scancode here leaked
     * whatever key happened to be held at shutdown into the
     * save.  The real 0749 tail (helpers' save_load) still
     * sources last_scancode, preserving the faithful mode -1
     * (no dialogue) byte.  The loader discards byte0 either
     * way. */
    save.flags_byte0 = 0;
    save.zone_flags = (uint8_t)(st->zone_sub | 0x10);
    save.current_char_index = st->current_char_index;
    memcpy(save.party, st->party_records, sizeof(save.party));
    memcpy(&save.globals, &st->save_globals, sizeof(save.globals));
    memcpy(save.member_counters, st->member_counters,
           sizeof(save.member_counters));
    memcpy(save.quest_counters, st->quest_counters,
           sizeof(save.quest_counters));
    dk_save_encode((uint8_t *)&save);
    /* drak_write_file reuses an existing case spelling of the
     * save file instead of creating a second one. */
    return drak_write_file(path, (const uint8_t *)&save,
                           sizeof(save)) ? 0 : -1;
}

/* Allocate the four 0x2FDA portrait buffers (13ad:14d9) and
 * install their far pointers at portrait_dest_ptr[0..3]
 * (DGROUP 0x678E).   (2026-12-05): the port previously
 * allocated the buffers but stored {0, 0} in the slots, so
 * 13ad:092d's 2951:01f6 portrait loads had nowhere to land and
 * 1ad6:0199's portrait blit read a null far pointer -- no faces
 * ever drew.  The original farmallocs four separate buffers;
 * the port keeps one allocation but registers each 0x2FDA
 * slice as its OWN blob (integration), so the copy
 * room the 2951 loader computes from the registered length is
 * the individual slice -- a corrupt oversized portrait chunk
 * truncates at its slice instead of overwriting the next
 * party member's portrait (the shipped chunks max 12,198 B and
 * fit either way).  Re-allocation unregisters the previous
 * slices first so repeated resume_init/14d9 calls do not leak
 * registry slots or leave a stale registration. */
static void free_portrait_buffers(void)
{
    int i;
    for (i = 0; i < 4; i++) {
        if (g_portrait_blobs[i].segment != 0)
            dk_eng_renderer_unregister_blob(g_portrait_blobs[i]);
        g_portrait_blobs[i] = (dk_farptr_t){ 0, 0 };
    }
    free(g_portrait_buf);
    g_portrait_buf = NULL;
}

static void alloc_portrait_buffers(dk_engine_state_t *st)
{
    int i;
    free_portrait_buffers();
    g_portrait_buf = main_malloc(4u * 0x2FDAu);
    if (g_portrait_buf) {
        memset(g_portrait_buf, 0, 4u * 0x2FDAu);
        for (i = 0; i < 4; i++)
            g_portrait_blobs[i] = dk_eng_renderer_register_blob(
                g_portrait_buf + (size_t)i * 0x2FDAu, 0x2FDAu);
    }
    for (i = 0; i < 4; i++)
        st->portrait_dest_ptr[i] = g_portrait_blobs[i];
}

/* dk_engine_resume_init -- the non-interactive part of the 182f /
 * 14d9 initialisation, for the headless resume path (load a save
 * and play from it).  Wave 3 finding (2026-11-28): run_from_save
 * used to call 0f1e + 1205 with no 182f/14d9 prefix at all, so
 * filename_table_ptr was {0,0} and EVERY table-chunk load in 1205
 * (script chunk, shape chunk, inte pointer table, NPC chunk,
 * background chunk) silently returned NULL -- the zone "loaded"
 * with no data, the NPC walk found 0 records, and the first 10f5
 * frame crashed in 1564:0af3 reading a sprite list out of the
 * DGROUP code bytes at 0x0816.  The full 182f cannot be reused
 * here (it runs the interactive intro: the intro image, the
 * 500-frame key wait, 1e21:139c), so this performs only the steps
 * the resume path needs, in the original's order where they have
 * one:
 *   - card pinned to VGA (the launcher's choice): unk_6980 = 5,
 *     filename_table_ptr = the VGA table at 0x1A30 (182f).
 *   - file_callback_ptr, DGROUP 0x3DE0 = 1, isr_chain_flag = 0,
 *     unk_7056 = {0,0} (182f).
 *   - sound detect (17ea) + sound_mode + drak_sound_init (182f).
 *     The music bank is NOT loaded here: 182f loads the INTRO
 *     bank, and the zone bank is loaded later on the resume
 *     path by the view computation in 0f1e (0a5b -> 0633 ->
 *     05ad -> 04dd -> dk_sound_play_area(zone)), which loads
 *     MUSIC chunk zone+0x10 -- verified by test (bank length
 *     5775 = MUSIC.8C1 chunk 18 for zone 2, content hash
 *     matches).  No explicit load is needed in resume_init;
 *     see NOTES.md section 12.
 *   - the text font (load_font_file, SPOC; 182f) -- the 10f5 draw
 *     step renders text through it.
 *   - 1055:0ee5 + 29f7:082c (182f, before the intro).
 *   - 170e:0006 (current character, from the loaded save), the
 *     28a0:0598 no-op, 1f9d:1126 (monster pool reset) and the four
 *     portrait buffers (14d9).
 *   - the 14d9 scalars (resolution, 2026-11-28):
 *     unk_6776 = 0, main_loop_flag = 0, unk_6978 = 0,
 *     unk_6984 = 1.  The apparent 14d9/1448 disagreement is
 *     only transient: 1448's prologue sets 6776 = 8, 6984 = 0
 *     DURING its zone-entry loop and its epilogue restores
 *     6776 = 0, 6984 = 1 on exit (decompile FUN_13ad_1448,
 *     prologue and epilogue).  The resume path runs 1205
 *     directly, never inside a 1448 loop, so the resumed
 *     open-world values are 14d9's: 0 and 1.  With 6984 = 1,
 *     1180 skips the script-refresh block (2435:030f) and 10f5
 *     runs 11dc:170f instead of 1564:1264; the 16-frame save
 *     diff is 67 bytes (not 68 -- NIKKY's +0x3A redeploy
 *     marker, save offset 62, is cleared by the refresh when
 *     6984 = 0).  See NOTES.md section 11.
 * Call after dk_engine_load_save_file, before 0f1e / 1205.  The
 * game dir must already be set (dk_engine_set_game_dir). */
void dk_engine_resume_init(dk_engine_state_t *st)
{
    int i;
    if (!st)
        return;
    g_frame_st = st;
    /* Wire the screens attached state (screens.h says
     * main calls this once at startup; nothing did). Without it
     * every no-state dk_11dc_073f(param) call -- dialogue draw
     * 1a4a:02a7, 11ec's 073f(0xB), sound options -- was a no-op,
     * so the font mode / text colour never installed. */
    dk_eng_screens_attach_state(st);
    dk_eng_overlay_attach_state(st); /* pointer present */
    dos_drive_init(st);
    st->unk_6980 = 5;
    st->filename_table_ptr.offset = 0x1A30;
    st->filename_table_ptr.segment = DK_DGROUP_SEG;
    st->file_callback_ptr.offset = 0x1548;
    st->file_callback_ptr.segment = 0x13AD;
    /* 182f installs the message-table base pointers
     * (13ad:00d1); resume_init skipped it, leaving msg_base_ptr_3
     * / class_names_ptr {0,0} so character-screen stat labels
     * and class name resolved to empty strings. */
    dk_eng_FUN_13ad_00d1(st, 1);
    dg_set_u8(st, 0x3DE0, 1);
    st->isr_chain_flag = 0;
    st->unk_7056.offset = 0;
    st->unk_7056.segment = 0;
    st->sound_mode =
        (uint16_t)(dk_eng_FUN_13ad_17ea(st) == 1 ? 0x4D41 : 0x4D42);
    sound_init_for_mode(st);
    /* 182f hands the INTRO chunk 4 SFX data to the
     * driver (2aac:0152, AH=08); resume_init bypasses 182f, so
     * do the same handoff here or every song/SFX is silent on
     * the resume path (dk_ifgm_play_song no-ops with no SFX
     * data loaded).  AdLib only, as in 182f. */
    if (st->sound_mode == 0x4D41) {
        size_t sfx_len = 0;
        free(g_music_chunk);
        g_music_chunk = load_table_chunk(st, DK_FILE_INTRO, 4,
                                         &sfx_len);
        if (g_music_chunk)
            (void)drak_sound_load_sfx_data(g_music_chunk, sfx_len);
    }
    load_font_file(st, (dk_farptr_t){ 0x080C, DK_DGROUP_SEG });
    dk_eng_FUN_1055_0ee5(st);
    dk_eng_FUN_29f7_082c(st);
    /* The palette loads the resume path skipped.
     * 1e21:139c loads garde.6al via 0f53 (entry 25) and copies
     * sprintf_buf to unk_54f2 (the 001a/00ca fade source); the
     * save_loader then loads game.7AL via 0f53 on first load
     * (unk_1b08 == 1), leaving sprintf_buf as the game palette
     * 00fe fades from.  Without these, sprintf_buf stayed BSS
     * zero and every 00fe installed black for entries 0..127
     * (except entry 15, the sky midpoint) and 192..255 were
     * never installed at all -- index-exact frames, black RGB
     * (probe.pal dump vs DOSBox).  The interactive
     * 139c fade-in/out between the two loads is not reproduced;
     * only the resulting buffer/palette state is. */
    dk_eng_FUN_1055_0f53(st, table_name(st, DK_FILE_GARDE_AL));
    memcpy(st->unk_54f2, st->sprintf_buf, 0x300);
    dk_eng_FUN_1055_0f53(st, table_name(st, DK_FILE_GAME_AL));
    /*  (2026-12-05): the non-interactive tail of the
     * intro driver.  In the original, 182f calls 1e21:139c
     * (intro screen) whose last step is 1e21:11ec -- load
     * resi_vga.6c0 (font, portrait/sprite table unk_67a6, effect
     * sprites, text, sprite records unk_6972), blit the
     * gardevga interface image, allocate the unk_6766 screen
     * buffer -- then 182f calls 11dc:073f(0) (install the resi
     * font, mode 0) and 11dc:07ac (restore the saved screen
     * area) before 14d9.  The resume path skipped all of it, so
     * at the load state the interface frame, spell-bar names,
     * inventory icons and portrait sprite table were never
     * installed (pixel diff: spell bar 91.4%, inventory 88.8%).
     * 139c's interactive star-field/scroll is not reproduced;
     * only its state-installing tail (11ec) is, at the same
     * point in the sequence.  This is not a hack-call: DOSBox
     * reaches the load state only through 182f -> 139c -> 11ec
     * -> 073f(0) -> 07ac -> 14d9 -> load menu -> save_loader. */
    dk_eng_FUN_1e21_11ec(st, g_game_dir);
    dk_eng_FUN_11dc_073f(st, 0);
    dk_eng_FUN_11dc_07ac(st);
    /* Wave 3 fix (2026-11-28): unk_6976 = 0x80 was missing here.
     * Both 13ad:14d9 and 13ad:1448 (the zone-entry prologue)
     * set it, so the resumed game must have it too: with the
     * LEVELUP_OK gate (effect_flags 0x08000000) set on the
     * party, 170e:1b21 refuses every cast while unk_6976 bit
     * 0x80 is clear, so no spell could ever be cast after a
     * resume.  The original's 182f prefix runs 14d9 after the
     * load, setting unk_6976 = 0x80 (magic allowed).  
     * (2026-11-28) also sets the other 14d9 scalars here:
     * unk_6776 = 0, main_loop_flag = 0, unk_6978 = 0,
     * unk_6984 = 1.  The apparent 14d9/1448 disagreement is
     * only transient (1448's prologue 6776=8, 6984=0 applies
     * during its zone-entry loop; its epilogue restores 0/1),
     * so the resumed open-world values are 14d9's.  See the
     * dk_engine_resume_init header comment and NOTES.md
     * section 11. */
    st->unk_6976 = 0x80;
    st->unk_6776 = 0;
    st->main_loop_flag = 0;
    st->unk_6978 = 0;
    st->unk_6984 = 1;
    dk_eng_FUN_170e_0006(st, (int)st->current_char_index);
    dk_eng_FUN_28a0_0598(st);
    dk_eng_FUN_1f9d_1126(st);
    alloc_portrait_buffers(st);
    /*  (2026-12-05): the save_loader (13ad:09c7) steps
     * the resume path bypasses by loading the save file
     * directly: 13ad:092d loads each member's pers_vga portrait
     * chunk into portrait_dest_ptr[i] (chunk = class byte), and
     * the loader then sets effect_flags |= 0x60000000 so
     * 1ad6:0199 redraws the portrait (0x20000000) and stat bars
     * (0x40000000) on the first frame.  Without 092d the faces
     * never draw at the load state (portrait region 207 nonzero
     * pixels, frames/bars only, vs DOSBox 3,790). */
    dk_eng_FUN_13ad_092d(st);
    for (i = 0; i < 4; i++)
        st->party_records[i].effect_flags |= 0x60000000u;
}

/* Load OBJET/ACTIV script state on the --load-save resume
 * path.  The original save_loader (13ad:09c7) loads both before the
 * top loop; the resume path previously loaded neither, so an
 * in-game Save reverted ACTIV progress to stock and never wrote
 * OBJET.  Call AFTER 1205: 1205 is the port's overworld data load
 * and its 0f5e tail runs the entry script (2435:030f), which the
 * original does not run on load -- loading vars first granted
 * +400 XP and rewrote OBJET (measured vs DOSBox, save
 * roundtrip).  Loading after 1205 preserves both files exactly;
 * the entry script still runs on real building entry (1448).
 * Returns 0 on success, -1 on failure (as save_loader fails). */
int dk_engine_resume_load_script_state(dk_engine_state_t *st)
{
    if (!st)
        return -1;
    if (!dk_eng_script_load_vars(st, g_game_dir))
        return -1;
    if (!dk_eng_script_load_blocks(st, g_game_dir,
                                   st->unk_2490 + 0x30Au, 6))
        return -1;
    return 0;
}

/* ------------------------------------------------------------------ */
/* Frame runner.                                                       */
/* ------------------------------------------------------------------ */

int dk_engine_run_frames(dk_engine_state_t *st, int n)
{
    int i;
    for (i = 0; i < n; i++) {
        if (dk_engine_quit_requested())
            break;
        if (dk_engine_frame_cap_reached())
            break;
        dk_engine_frame(st);
    }
    return dk_engine_frame_count();
}


/* ---- QoL 0-20 overlay glue (qol branch only) ----
 * Keys (consumed here, never reach the original input paths):
 *   M map+compass, Tab party overview, G message log,
 *   K spell grid (original names + subtitles; Enter selects,
 *   never casts), F quest journal (folio), P inventory pack panel,
 *   A save slots/quicksave, E manual,. wait,
 *   F10 pause, F12 speed, PrintScreen screenshot.
 * M/G/K/F/P/E/A/Tab are not original spell hotkeys or dialogue
 * yes/no keys (verified
 * table in qol_info.c); F10/F12/PrintScreen have no original
 * handler.  Spell/journal/inventory panels gate the top-level
 * game tick while open (the spell grid is a deliberate free
 * pause); nested loops still pause at the next top-level
 * frame, as with F10.  A persistent compass label is drawn
 * top-right every top-level frame. */
static dk_qol_map_t g_qol_map;
static int g_qol_map_ready;
static int g_qol_overlay; /* 0 none,1 party,2 log,3 spells,4 journal,5 inventory,6 manual,7 saves,8 settings */
static int g_qol_settings_cursor;
static int g_qol_in_0d1e; /* indoor/individual loop: panels+pause gate it too */
static qol_save_panel_t g_qol_save_panel;
static dk_qol_slot_meta_t g_qol_save_metas[DK_QOL_TOTAL_SLOTS];
static qol_autosave_state_t g_qol_autosave = { -1 };
static int g_qol_manual_page;
static qol_spell_grid_t g_qol_spell_grid;
static qol_inventory_panel_t g_qol_inventory_panel;
static int g_qol_panels_ready;
static uint32_t g_qol_last_log_total;
static int g_qol_message_age_frames;
static int g_qol_screenshot_counter;
/* Empty until a save/load associates fog with a
 * slot; the old CWD default let a new game inherit (and
 * overwrite) an unrelated game's fog sidecar. */
static char g_qol_map_path[DRAK_PATH_MAX] = "";
static int g_qol_top_level_pump; /* Nested-modal gate */
static int g_qol_game_started; /* first top-level frame seen */
/* Visual pass: clean scene snapshot.  Gated
 * (panel/paused/slow-motion) frames do not redraw the
 * scene, so overlay pixels accumulated in the framebuffer:
 * closing the map/save panel while paused left it on
 * screen, and the PAUSED label survived resuming.  Normal
 * frames snapshot the scene before overlays draw; gated
 * frames restore it first, then draw current overlays. */
static uint8_t g_qol_clean_fb[DRAK_VIDEO_SIZE];
static int g_qol_clean_fb_ready;

static int qol_panel_open(void)
{
    /* The message log and the map cover (nearly) the
     * whole screen, so they gate the game tick and
     * suppress button levels exactly like the modal
     * panels: arrows/clicks used to travel, deploy and
     * fight blind behind them.  The party overview is a
     * small glance panel and deliberately stays live. */
    return (g_qol_overlay >= 2 && g_qol_overlay <= 8) ||
           dk_qol_map_visible(&g_qol_map);
}

/* Fresh QoL session for each engine launch (see
 * dk_engine_set_game_dir).  Settings persist; everything
 * tied to the previous party/save does not. */
static void qol_reset_session(void)
{
    dk_qol_map_init(&g_qol_map);
    g_qol_map_ready = 1; /* clear fog; do not load a sidecar */
    g_qol_map_path[0] = '\0';
    g_qol_overlay = 0;
    g_qol_settings_cursor = 0;
    g_qol_in_0d1e = 0;
    qol_save_panel_init(&g_qol_save_panel);
    memset(g_qol_save_metas, 0, sizeof(g_qol_save_metas));
    qol_autosave_state_init(&g_qol_autosave);
    g_qol_manual_page = 0;
    qol_spell_grid_init(&g_qol_spell_grid, 0, 1);
    qol_inventory_panel_init(&g_qol_inventory_panel, 0);
    qol_inventory_panel_close(&g_qol_inventory_panel);
    g_qol_panels_ready = 0;
    g_qol_last_log_total = 0;
    g_qol_message_age_frames = 0;
    g_qol_screenshot_counter = 0;
    g_qol_top_level_pump = 0;
    g_qol_game_started = 0;
    g_qol_clean_fb_ready = 0;
    dk_qol_log_clear(dk_qol_log_global());
    dk_qol_pause_init(dk_qol_pause_global());
    qol_friendly_guard_init(qol_friendly_guard_global(), true);
    qol_movement_state_reset();
    qol_wiring_reset_pending();
    qol_sticky_buttons_init(&s_qol_sticky, true);
    s_qol_sticky_ready = 1;
    s_qol_suppressed_buttons = 0;
}

static int qol_current_member(dk_engine_state_t *st)
{
    int member = (int)st->current_char_index;
    if (member < 0 || member >= DK_PARTY_SIZE)
        member = 0;
    return member;
}

static qol_caster_info_t qol_caster_info(dk_engine_state_t *st,
                                         int member)
{
    const dk_char_record_t *rec;
    qol_caster_info_t caster;
    if (member < 0 || member >= DK_PARTY_SIZE)
        member = 0;
    rec = &st->party_records[member];
    memset(&caster, 0, sizeof(caster));
    caster.alive = rec->hp_cur != 0;
    caster.level = rec->level;
    caster.mp_cur = rec->mp_cur;
    caster.mp_cost_halved =
        (rec->effect_flags & 0x00080000u) != 0;
    caster.class_mask = rec->class_mask;
    caster.selected_spell = rec->unk_54[1];
    caster.weapon_mode =
        (rec->effect_flags & 0x00000010u) != 0;
    return caster;
}

/* Fog is per save file on this load path.  The
 * sidecar is "<save path>.qol-map.bin"; a save with no sidecar
 * starts with clear fog instead of inheriting another save's.
 * The in-game loader now notes the load
 * (qol_wiring_note_load in helpers save_loader) and
 * qol_poll_pending_events() below applies this same reset at
 * the next top-level frame, so fog/pause/log switch on an
 * in-game load too.  Also fixes the night count for a save
 * loaded before its first QoL night. */
static void qol_on_load_save(dk_engine_state_t *st, const char *path)
{
    int n = (path && path[0])
                ? snprintf(g_qol_map_path, sizeof(g_qol_map_path),
                           "%s.qol-map.bin", path)
                : -1; /* No ".qol-map.bin" in the CWD */
    if (n < 0 || (size_t)n >= sizeof(g_qol_map_path))
        g_qol_map_path[0] = '\0'; /* No shared CWD fog */
    dk_qol_map_init(&g_qol_map);
    (void)dk_qol_map_load_file(&g_qol_map, g_qol_map_path);
    g_qol_map_ready = 1;
    st->save_globals.unk_e2 = (uint8_t)qol_night_count_on_load(
        (int)st->save_globals.clock_a,
        (int)st->save_globals.unk_e2,
        qol_settings_current()->difficulty.night_encounters_per_day);
    /* Close every overlay, not just the save
     * panel -- a spell grid/inventory/journal left open over
     * a loaded party acted on stale member/cursor/message
     * state (Enter could select a spell for the new party
     * from the old grid). */
    g_qol_overlay = 0;
    dk_qol_map_set_visible(&g_qol_map, 0);
    g_qol_manual_page = 0;
    qol_save_panel_init(&g_qol_save_panel);
    if (g_qol_panels_ready) {
        int member = qol_current_member(st);
        qol_spell_grid_init(&g_qol_spell_grid, member,
                            st->party_records[member].unk_54[1]);
        qol_inventory_panel_init(&g_qol_inventory_panel, member);
        qol_inventory_panel_close(&g_qol_inventory_panel);
    }
    dk_qol_pause_reset_baseline(dk_qol_pause_global());
    dk_qol_log_clear(dk_qol_log_global());
    qol_friendly_guard_init(qol_friendly_guard_global(), true);
    qol_movement_state_reset();
    /* A load must not fire the zone-change autosave
     * or leave a stale panel/message state behind. */
    qol_autosave_state_init(&g_qol_autosave);
    g_qol_last_log_total = 0;
    g_qol_message_age_frames = 0;
}

/* ---- Save slots / quicksave / autosave ---- */

/* Marshal the live trio in memory.  PERSO mirrors
 * dk_engine_write_save_file (byte0 = 0, discarded on load);
 * OBJET is the scripts-owned 210-byte buffer; ACTIV is built
 * by the helpers accessor split out for this.  Fails closed
 * (returns 0, nothing written) when script state is not
 * installed or ACTIV is not exactly 360 bytes. */
static int qol_marshal_trio(dk_engine_state_t *st,
                            dk_qol_save_data_t *data)
{
    dk_perso_save_t save;
    const uint8_t *objet;
    size_t objet_len = 0, activ_len = 0;

    objet = dk_eng_scripts_objet_data(&objet_len);
    if (!objet || objet_len < DK_OBJET_SIZE)
        return 0;
    if (!dk_eng_script_activ_image(st, st->unk_2490 + 0x30Au, 6,
                                   data->activ, &activ_len) ||
        activ_len != DK_ACTIV_SIZE)
        return 0;
    memset(&save, 0, sizeof(save));
    save.flags_byte0 = 0;
    save.zone_flags = (uint8_t)(0x10u | (st->zone_sub & 0x0Fu));
    save.current_char_index = (uint16_t)st->current_char_index;
    memcpy(save.party, st->party_records, sizeof(save.party));
    memcpy(&save.globals, &st->save_globals, sizeof(save.globals));
    memcpy(save.member_counters, st->member_counters,
           sizeof(save.member_counters));
    memcpy(save.quest_counters, st->quest_counters,
           sizeof(save.quest_counters));
    dk_save_encode((uint8_t *)&save);
    memcpy(data->perso, &save, DK_PERSO_SIZE);
    memcpy(data->objet, objet, DK_OBJET_SIZE);
    return 1;
}

static void qol_refresh_save_metas(void)
{
    if (g_game_dir[0] == '\0' ||
        dk_qol_saves_list(g_game_dir, g_qol_save_metas) < 0)
        memset(g_qol_save_metas, 0, sizeof(g_qol_save_metas));
}

static void qol_save_panel_message(const char *msg)
{
    (void)snprintf(g_qol_save_panel.message,
                   sizeof(g_qol_save_panel.message), "%s", msg);
    dk_qol_log_capture(msg);
}

/* Fog belongs to the slot it was saved with.
 * Persist the current visited-fog into the slot directory
 * and follow it (further exploration updates that slot's
 * sidecar, as it previously updated the loaded save's). */
static void qol_persist_fog_to_slot(dk_qol_slot_t slot)
{
    char path[DRAK_PATH_MAX];
    if (g_game_dir[0] == '\0' ||
        dk_qol_saves_slot_fog_path(g_game_dir, slot, path,
                                   sizeof(path)) != DK_QOL_SAVE_OK)
        return;
    if (dk_qol_map_save_file(&g_qol_map, path) == 0) {
        (void)snprintf(g_qol_map_path, sizeof(g_qol_map_path),
                       "%s", path);
        g_qol_map_ready = 1;
    }
}

/* Stage a slot's fog into the stock sidecar before the
 * original loader runs, so qol_on_load_save picks up that
 * slot's fog.  A slot with no sidecar clears the stock
 * sidecar instead of inheriting the previous save's fog. */
static void qol_stage_slot_fog(dk_qol_slot_t slot)
{
    char src[DRAK_PATH_MAX];
    char dst[DRAK_PATH_MAX];
    uint8_t *data;
    size_t len = 0;
    if (dk_qol_saves_slot_fog_path(g_game_dir, slot, src,
                                   sizeof(src)) != DK_QOL_SAVE_OK ||
        dk_qol_saves_slot_fog_path(g_game_dir,
                                   dk_qol_slot_manual(1), dst,
                                   sizeof(dst)) != DK_QOL_SAVE_OK)
        return;
    if (strcmp(src, dst) == 0)
        return; /* slot 1 is the stock save */
    data = drak_read_file(src, &len);
    if (!data) {
        (void)drak_remove_utf8(dst);
        return;
    }
    if (!drak_write_file(dst, data, len))
        (void)drak_remove_utf8(dst); /* clear, never stale */
    free(data);
}

/* Save/quicksave/autosave share this: marshal, then write via
 * the atomic slot module.  Slot 1 is the stock trio in the
 * game directory by design (qol_saves.h). */
static void qol_write_slot(dk_engine_state_t *st, dk_qol_slot_t slot,
                           const char *label, int autosave)
{
    dk_qol_save_data_t *data = malloc(sizeof(*data));
    dk_qol_save_result_t result;
    char msg[64];

    if (!data) {
        qol_save_panel_message("Save failed: out of memory");
        return;
    }
    if (g_game_dir[0] == '\0' || !qol_marshal_trio(st, data)) {
        qol_save_panel_message(
            "Save failed: no game dir or script state");
        free(data);
        return;
    }
    if (autosave) {
        dk_qol_slot_t used;
        result = dk_qol_saves_autosave(g_game_dir, data, label, 0,
                                       &used);
        if (result == DK_QOL_SAVE_OK) {
            qol_persist_fog_to_slot(used);
            (void)snprintf(msg, sizeof(msg), "Autosaved (%s)",
                           qol_save_slot_label(
                               DK_QOL_MANUAL_SLOTS + used.index));
        }
    } else {
        result = dk_qol_saves_write(g_game_dir, slot, data, label, 0);
        if (result == DK_QOL_SAVE_OK) {
            qol_persist_fog_to_slot(slot);
            (void)snprintf(msg, sizeof(msg), "Saved: %s", label);
        }
    }
    if (result != DK_QOL_SAVE_OK)
        (void)snprintf(msg, sizeof(msg), "Save failed: %s",
                       dk_qol_saves_result_str(result));
    qol_save_panel_message(msg);
    qol_refresh_save_metas();
    free(data);
}

/* Load a slot through the original in-game loader: the trio
 * is first staged into the stock save (slot 1), then
 * 13ad:0d84 loads it with the full original re-entry.  The
 * panel says so; a failed read stages nothing. */
static void qol_load_slot(dk_engine_state_t *st, int list_index)
{
    dk_qol_save_data_t *data = malloc(sizeof(*data));
    dk_qol_slot_t slot = dk_qol_slot_from_list_index(list_index);
    dk_qol_save_result_t result;
    char msg[64];

    if (!data || g_game_dir[0] == '\0') {
        qol_save_panel_message("Load failed: no game directory");
        free(data);
        return;
    }
    result = dk_qol_saves_read(g_game_dir, slot, data, NULL);
    if (result == DK_QOL_SAVE_OK &&
        !(slot.kind == DK_QOL_SLOT_MANUAL && slot.index == 1)) {
        /* Staging overwrites the stock trio (slot 1) with
         * no undo: back the current stock trio up first
         * (pre-load-backup/), and refuse the load if that
         * backup cannot be written -- never destroy the
         * current party to load another one.  An absent or
         * unreadable stock trio has nothing good to back
         * up, so loading over it stays possible. */
        dk_qol_save_data_t *stock = malloc(sizeof(*stock));
        if (!stock) {
            result = DK_QOL_SAVE_ERR_IO;
        } else {
            if (dk_qol_saves_read(g_game_dir,
                                  dk_qol_slot_manual(1),
                                  stock, NULL) == DK_QOL_SAVE_OK)
                result = dk_qol_saves_write(
                    g_game_dir, dk_qol_slot_backup(), stock,
                    "Before loading another slot", 0);
            free(stock);
        }
        if (result != DK_QOL_SAVE_OK) {
            (void)snprintf(msg, sizeof(msg),
                           "Load refused: backup failed: %s",
                           dk_qol_saves_result_str(result));
            qol_save_panel_message(msg);
            qol_refresh_save_metas();
            free(data);
            return;
        }
    }
    if (result == DK_QOL_SAVE_OK)
        result = dk_qol_saves_write(g_game_dir,
                                    dk_qol_slot_manual(1), data,
                                    qol_save_slot_label(list_index),
                                    0);
    free(data);
    if (result != DK_QOL_SAVE_OK) {
        (void)snprintf(msg, sizeof(msg), "Load failed: %s",
                       dk_qol_saves_result_str(result));
        qol_save_panel_message(msg);
        qol_refresh_save_metas();
        return;
    }
    qol_stage_slot_fog(slot); /* Per-slot fog */
    if (slot.kind == DK_QOL_SLOT_MANUAL && slot.index == 1)
        (void)snprintf(msg, sizeof(msg), "Loading %s",
                       qol_save_slot_label(list_index));
    else
        (void)snprintf(msg, sizeof(msg),
                       "Loading %s (old save in pre-load-backup)",
                       qol_save_slot_label(list_index));
    qol_save_panel_message(msg);
    g_qol_overlay = 0;
    dk_eng_FUN_13ad_0d84(st, 1, g_game_dir);
    qol_refresh_save_metas();
}

static void qol_maybe_autosave(dk_engine_state_t *st,
                               const char *why)
{
    if (!qol_settings_current()->help.autosave_enabled)
        return;
    qol_write_slot(st, dk_qol_slot_auto(1), why, 1);
}

/* Pending-event poll, once per top-level frame:
 * in-game load reset (fog/pause/log/autosave baseline) and
 * the opt-in autosave after an original save or a zone_sub
 * change.  Defaults preserve prior behaviour: autosave is
 * off unless autosave_enabled=1 in the QoL config. */
static void qol_poll_pending_events(dk_engine_state_t *st)
{
    /* DRAK_PATH_MAX buffers (were 512/600 with a
     * %.500s truncation) so long game dirs keep their fog
     * sidecar; an over-long join fails closed to no sidecar
     * instead of a truncated wrong path. */
    char dir[DRAK_PATH_MAX];
    char path[DRAK_PATH_MAX];

    if (qol_wiring_take_load(dir, sizeof(dir))) {
        int n = snprintf(path, sizeof(path), "%s/PERSO.SAV",
                         dir[0] ? dir : g_game_dir);
        if (n < 0 || (size_t)n >= sizeof(path))
            path[0] = '\0';
        qol_on_load_save(st, path);
        dk_qol_log_capture("Loaded adventure (QoL state reset)");
    }
    {
        int saved = qol_wiring_take_original_save();
        int zoned = qol_autosave_on_zone(
            &g_qol_autosave,
            qol_settings_current()->help.autosave_enabled,
            (int)st->zone_sub);
        /* One rotation even if both triggers fire together. */
        if (saved && zoned)
            qol_maybe_autosave(st, "autosave: save + zone change");
        else if (saved)
            qol_maybe_autosave(st, "autosave: original save");
        else if (zoned)
            qol_maybe_autosave(st, "autosave: zone change");
        if (saved)
            /* An original (stock) save associates
             * the current fog with slot 1, even when the
             * opt-in autosave is off. */
            qol_persist_fog_to_slot(dk_qol_slot_manual(1));
    }
}

static void qol_ensure_panels(dk_engine_state_t *st)
{
    if (!g_qol_map_ready) {
        dk_qol_map_init(&g_qol_map);
        if (g_qol_map_path[0] != '\0')
            (void)dk_qol_map_load_file(&g_qol_map, g_qol_map_path);
        g_qol_map_ready = 1;
    }
    if (!g_qol_panels_ready) {
        int member = qol_current_member(st);
        qol_spell_grid_init(&g_qol_spell_grid, member,
                            st->party_records[member].unk_54[1]);
        qol_inventory_panel_init(&g_qol_inventory_panel, member);
        g_qol_panels_ready = 1;
    }
}

static void qol_open_overlay(dk_engine_state_t *st, int overlay)
{
    qol_ensure_panels(st);
    if (g_qol_overlay == 5 && overlay != 5)
        qol_inventory_panel_close(&g_qol_inventory_panel);
    g_qol_overlay = g_qol_overlay == overlay ? 0 : overlay;
    if (overlay == 5 && g_qol_overlay == 0)
        qol_inventory_panel_close(&g_qol_inventory_panel);
    dk_qol_map_set_visible(&g_qol_map, 0);
    if (g_qol_overlay == 3) {
        int member = qol_current_member(st);
        qol_spell_grid_init(&g_qol_spell_grid, member,
                            st->party_records[member].unk_54[1]);
    } else if (g_qol_overlay == 6) {
        g_qol_manual_page = 0; /* Reopen at page 1 */
    } else if (g_qol_overlay == 7) {
        qol_save_panel_init(&g_qol_save_panel);
        qol_refresh_save_metas();
    } else if (g_qol_overlay == 5) {
        g_qol_inventory_panel.member = qol_current_member(st);
        if (g_qol_inventory_panel.target ==
            g_qol_inventory_panel.member)
            g_qol_inventory_panel.target =
                (g_qol_inventory_panel.member + 1) % DK_PARTY_SIZE;
    }
}

/* Select the spell-grid cursor spell for its member and
 * close the grid (Enter key, or clicking the already-chosen
 * cell).  Selection only, never a cast; a spell the member
 * cannot cast is not selectable, as with Enter. */
static void qol_select_spell(dk_engine_state_t *st)
{
    int member = g_qol_spell_grid.member;
    int spell = g_qol_spell_grid.cursor;
    qol_caster_info_t caster;
    dk_char_record_t *rec;
    if (member < 0 || member >= DK_PARTY_SIZE)
        member = g_qol_spell_grid.member = 0;
    caster = qol_caster_info(st, member);
    if (qol_spell_grid_reason(&caster, spell) != QOL_SPELL_CASTABLE)
        return;
    rec = &st->party_records[member];
    if (caster.weapon_mode)
        dk_eng_FUN_1c82_1027(st, rec);
    rec->unk_54[0] = 0x20;
    rec->unk_54[1] = (uint8_t)spell;
    /* Mirror the original hotkey selection, which also
     * records the spell in the weapon/spell toggle restore
     * slot. */
    rec->class_group = (uint8_t)spell;
    rec->unk_39 = (uint8_t)(rec->unk_39 | 1u);
    g_qol_overlay = 0;
}

static void qol_close_overlay(void)
{
    if (g_qol_overlay == 5)
        qol_inventory_panel_close(&g_qol_inventory_panel);
    g_qol_overlay = 0;
}

/* Mouse for the modal panels.  Button 1 is the left button;
 * any other button, or a left click outside the panel,
 * closes it (the same escape every modal panel already
 * offers on ESC).  Inside: spell grid click chooses a spell
 * and clicking the chosen spell selects it; inventory click
 * chooses the member; save panel click chooses the row only
 * (S/L/Q press-twice still guards save/load/quicksave);
 * manual click turns the page toward the clicked half;
 * journal has nothing to choose, so inside clicks do
 * nothing.  Clicks on the non-modal map/party/log overlays
 * are deliberately not intercepted: the game is live under
 * them and a click there must still deploy/talk/fight. */
static void qol_handle_panel_click(dk_engine_state_t *st, int button,
                                   int x, int y)
{
    qol_ensure_panels(st);
    /* Log/map/journal: any click closes (they have no
     * clickable rows; clicks used to do nothing at all,
     * leaving ESC/keyboard as the only way out). */
    if (dk_qol_map_visible(&g_qol_map)) {
        dk_qol_map_set_visible(&g_qol_map, 0);
        return;
    }
    if (g_qol_overlay == 2 || g_qol_overlay == 4) {
        qol_close_overlay();
        return;
    }
    if (g_qol_overlay < 3 || g_qol_overlay > 8)
        return; /* log/map: clicks suppressed, keys close */
    if (button != 1 || !qol_panel_point_inside(x, y)) {
        qol_close_overlay();
        return;
    }
    if (g_qol_overlay == 3) {
        int spell = qol_spell_grid_cell_at(x, y);
        if (spell == 0)
            return;
        if (spell == g_qol_spell_grid.cursor)
            qol_select_spell(st);
        else
            g_qol_spell_grid.cursor = spell;
    } else if (g_qol_overlay == 5) {
        int row = qol_inventory_row_at(
            x, y,
            qol_settings_current()->accessibility.overlay_text_scale);
        if (row >= 0) {
            g_qol_inventory_panel.member = row;
            if (g_qol_inventory_panel.target == row)
                g_qol_inventory_panel.target =
                    (row + 1) % DK_PARTY_SIZE;
        }
    } else if (g_qol_overlay == 6) {
        g_qol_manual_page = qol_manual_clamp_page(
            g_qol_manual_page + (x >= 160 ? 1 : -1));
    } else if (g_qol_overlay == 7) {
        qol_save_panel_click_row(&g_qol_save_panel,
                                 qol_save_panel_row_at(x, y));
    } else if (g_qol_overlay == 8) {
        int row = qol_settings_panel_row_at(x, y);
        if (row >= 0) {
            qol_settings_t next = *qol_settings_current();
            char msg[64];
            g_qol_settings_cursor = row;
            if (qol_settings_panel_adjust(&next, row, 0)) {
                qol_settings_set_current(&next);
                if (qol_settings_panel_format_row(
                        msg, sizeof(msg),
                        qol_settings_current(), row) > 0)
                    dk_qol_log_capture(msg);
            }
        }
    }
}

static int qol_handle_key(dk_engine_state_t *st, int key)
{
    dk_qol_pause_t *pause = dk_qol_pause_global();
    qol_ensure_panels(st);

    if (key == DRAK_KEY_PRINTSCREEN) {
        if (qol_settings_current()->graphics.screenshot_enabled) {
            drak_color palette[256];
            char path[64];
            int attempt;
            int found_free = 0;
            drak_get_palette(palette, 0, 256);
            for (attempt = 0; attempt < 1000; attempt++) {
                g_qol_screenshot_counter++;
                (void)snprintf(path, sizeof(path),
                               "drakkhen-screenshot-%03d.ppm",
                               g_qol_screenshot_counter);
                /* Existence without opening: probing with
                 * fopen("rb") blocked forever on a FIFO planted
                 * under a screenshot name, and reported a
                 * dangling symlink as free, so the exclusive
                 * create then failed instead of trying the
                 * next name. */
                if (!drak_path_exists_utf8(path)) {
                    found_free = 1;
                    break;
                }
            }
            /* 1000 existing screenshots used to fall
             * through and overwrite the last one. */
            if (!found_free)
                dk_qol_log_capture(
                    "Screenshot failed: 1000 names in use");
            else if (qol_write_screenshot_ppm(
                    path, drak_framebuffer(), palette,
                    &qol_settings_current()->graphics)) {
                char msg[80];
                (void)snprintf(msg, sizeof(msg),
                               "Screenshot %s", path);
                dk_qol_log_capture(msg);
            } else {
                dk_qol_log_capture(
                    "Screenshot failed: write error"); 
            }
        }
        return 1;
    }

    /* Pause/speed act everywhere, including inside
     * modal panels and nested loops.  F12 used to be
     * swallowed by open panels and modal F10 toggled without
     * the log line the top-level path writes. */
    /* Before the game starts (title/launcher screens pump
     * input too) F10/F12 must not arm a pause or a speed
     * change the player cannot see: the game used to start
     * paused.  Consume the key, change nothing. */
    if (!g_qol_game_started &&
        (key == DRAK_KEY_F10 || key == DRAK_KEY_F12))
        return 1;
    if (key == DRAK_KEY_F10) {
        dk_qol_pause_toggle(pause);
        dk_qol_log_capture(dk_qol_pause_is_paused(pause)
                               ? "Paused (F10 resumes)"
                               : "Resumed");
        return 1;
    }
    if (key == DRAK_KEY_F12) {
        char buf[48];
        (void)snprintf(buf, sizeof buf, "Speed %d%% (F12 cycles)",
                       dk_qol_pause_cycle_speed(pause));
        dk_qol_log_capture(buf);
        return 1;
    }

    /* Open modal panels consume their navigation/action keys. */
    if (g_qol_overlay == 3) {
        int member = g_qol_spell_grid.member;
        if (member < 0 || member >= DK_PARTY_SIZE)
            member = g_qol_spell_grid.member = 0;
        if (key == DRAK_KEY_ESCAPE || key == 'k' || key == 'K') {
            g_qol_overlay = 0;
            return 1;
        }
        if (key >= DRAK_KEY_F1 && key <= DRAK_KEY_F1 + 3) {
            /* F1-F4 choose the caster without closing
             * and reopening the grid (they were dead keys
             * inside the modal). */
            int next = key - DRAK_KEY_F1;
            qol_spell_grid_init(&g_qol_spell_grid, next,
                                st->party_records[next].unk_54[1]);
            return 1;
        }
        if (key == DRAK_KEY_LEFT)
            (void)qol_spell_grid_move(&g_qol_spell_grid, -1, 0);
        else if (key == DRAK_KEY_RIGHT)
            (void)qol_spell_grid_move(&g_qol_spell_grid, 1, 0);
        else if (key == DRAK_KEY_UP)
            (void)qol_spell_grid_move(&g_qol_spell_grid, 0, -1);
        else if (key == DRAK_KEY_DOWN)
            (void)qol_spell_grid_move(&g_qol_spell_grid, 0, 1);
        else if (key == DRAK_KEY_RETURN)
            qol_select_spell(st);
        return 1;
    }
    if (g_qol_overlay == 4) {
        if (key == DRAK_KEY_ESCAPE || key == 'f' || key == 'F')
            g_qol_overlay = 0;
        return 1;
    }
    if (g_qol_overlay == 6) {
        if (key == DRAK_KEY_ESCAPE || key == 'e' || key == 'E')
            g_qol_overlay = 0;
        else if (key == DRAK_KEY_LEFT)
            g_qol_manual_page = qol_manual_clamp_page(g_qol_manual_page - 1);
        else if (key == DRAK_KEY_RIGHT)
            g_qol_manual_page = qol_manual_clamp_page(g_qol_manual_page + 1);
        return 1;
    }
    if (g_qol_overlay == 5) {
        if (key == DRAK_KEY_ESCAPE || key == 'p' || key == 'P') {
            g_qol_overlay = 0;
            qol_inventory_panel_close(&g_qol_inventory_panel);
            return 1;
        }
        {
            /* Log only a new panel message.
             * Member/target navigation returned true with the
             * stale message unchanged, re-logging it (and the
             * initial hint) on every arrow/Tab press. */
            char before[sizeof(g_qol_inventory_panel.message)];
            (void)snprintf(before, sizeof(before), "%s",
                           g_qol_inventory_panel.message);
            if (qol_inventory_panel_handle_key(
                    &g_qol_inventory_panel, st->party_records, key,
                    DRAK_KEY_LEFT, DRAK_KEY_RIGHT, DRAK_KEY_TAB) &&
                strcmp(before, g_qol_inventory_panel.message) != 0)
                dk_qol_log_capture(g_qol_inventory_panel.message);
        }
        return 1;
    }

    if (g_qol_overlay == 7) {
        qol_save_action_t action;
        if (key == DRAK_KEY_ESCAPE || key == 'a' || key == 'A') {
            g_qol_overlay = 0;
            return 1;
        }
        action = qol_save_panel_handle_key(
            &g_qol_save_panel, key, DRAK_KEY_UP, DRAK_KEY_DOWN);
        if (action == QOL_SAVE_ACTION_SAVE)
            qol_write_slot(st,
                           dk_qol_slot_from_list_index(
                               g_qol_save_panel.cursor),
                           qol_save_slot_label(g_qol_save_panel.cursor),
                           0);
        else if (action == QOL_SAVE_ACTION_LOAD)
            qol_load_slot(st, g_qol_save_panel.cursor);
        else if (action == QOL_SAVE_ACTION_QUICKSAVE)
            qol_write_slot(st, dk_qol_slot_quick(), "Quicksave", 0);
        return 1;
    }

    if (g_qol_overlay == 8) {
        if (key == DRAK_KEY_ESCAPE || key == 'o' || key == 'O') {
            g_qol_overlay = 0;
            return 1;
        }
        if (key == DRAK_KEY_UP)
            g_qol_settings_cursor =
                (g_qol_settings_cursor + QOL_SETTINGS_PANEL_ROWS - 1) %
                QOL_SETTINGS_PANEL_ROWS;
        else if (key == DRAK_KEY_DOWN)
            g_qol_settings_cursor =
                (g_qol_settings_cursor + 1) % QOL_SETTINGS_PANEL_ROWS;
        else if (key == DRAK_KEY_LEFT || key == DRAK_KEY_RIGHT ||
                 key == DRAK_KEY_RETURN) {
            qol_settings_t next = *qol_settings_current();
            char msg[64];
            int dir = key == DRAK_KEY_LEFT ? -1
                    : key == DRAK_KEY_RIGHT ? 1 : 0;
            if (qol_settings_panel_adjust(
                    &next, g_qol_settings_cursor, dir)) {
                qol_settings_set_current(&next);
                if (qol_settings_panel_format_row(
                        msg, sizeof(msg), qol_settings_current(),
                        g_qol_settings_cursor) > 0)
                    dk_qol_log_capture(msg);
            }
        }
        return 1;
    }

    /* ESC closes the non-modal overlays (party, log,
     * map) too, not just the modal panels: ESC is the
     * universal "close this" key a modern player tries
     * first, and it used to fall through to the original
     * ESC handler with the overlay still on screen.  Only
     * consumed while an overlay is actually open, so plain
     * ESC in the game keeps its original meaning. */
    if (key == DRAK_KEY_ESCAPE &&
        (g_qol_top_level_pump || g_qol_in_0d1e) &&
        (g_qol_overlay == 1 || g_qol_overlay == 2 ||
         dk_qol_map_visible(&g_qol_map))) {
        g_qol_overlay = 0;
        dk_qol_map_set_visible(&g_qol_map, 0);
        return 1;
    }

    /* While the full-screen log/map is open, keys
     * other than the panel-switch keys are consumed, like
     * the modal panels: spell hotkeys, F1-F4 and wait used
     * to act blind behind them. */
    if ((g_qol_top_level_pump || g_qol_in_0d1e) &&
        (g_qol_overlay == 2 || dk_qol_map_visible(&g_qol_map)) &&
        !(key == 'm' || key == 'M' || key == DRAK_KEY_TAB ||
          key == 'g' || key == 'G' || key == 'k' || key == 'K' ||
          key == 'f' || key == 'F' || key == 'p' || key == 'P' ||
          key == 'e' || key == 'E' || key == 'a' || key == 'A' ||
          key == 'o' || key == 'O'))
        return 1;

    /* Nested-modal suppression: panel/map/wait keys
     * only act on the top-level frame pump.  Inside a nested
     * modal loop (dialogue, character screen, interior) they
     * pass through to the original modal instead of opening a
     * panel that cannot gate that loop, or advancing the clock
     * with wait.  Screenshot/pause/speed above/below still act. */
    /* Indoors (0d1e) panels/pause gate the loop itself
     * (see dk_eng_FUN_1055_0d1e), so panel keys act there
     * too; wait ('.') still must not advance the clock
     * inside a nested loop.  Other nested modals
     * (dialogue, character screen) keep passing through. */
    if (!g_qol_top_level_pump && !g_qol_in_0d1e &&
        (key == 'm' || key == 'M' || key == DRAK_KEY_TAB ||
         key == 'g' || key == 'G' || key == 'k' || key == 'K' ||
         key == 'f' || key == 'F' || key == 'p' || key == 'P' ||
         key == 'e' || key == 'E' || key == 'a' || key == 'A' ||
         key == 'o' || key == 'O' || key == '.'))
        return 0;
    if (!g_qol_top_level_pump && key == '.')
        return 0;
    if (key == 'm' || key == 'M') {
        (void)dk_qol_map_handle_key(&g_qol_map, key);
        if (dk_qol_map_visible(&g_qol_map))
            g_qol_overlay = 0;
        return 1;
    }
    if (key == DRAK_KEY_TAB) {
        qol_open_overlay(st, 1);
        return 1;
    }
    if (key == 'g' || key == 'G') {
        qol_open_overlay(st, 2);
        return 1;
    }
    if (key == 'k' || key == 'K') {
        qol_open_overlay(st, 3);
        return 1;
    }
    if (key == 'f' || key == 'F') {
        qol_open_overlay(st, 4);
        return 1;
    }
    if (key == 'p' || key == 'P') {
        qol_open_overlay(st, 5);
        if (g_qol_overlay == 5 &&
            qol_settings_current()->help.durability_warning) {
            char warn[96];
            if (qol_durability_warning_count_ex(
                    &st->party_records[qol_current_member(st)],
                    qol_settings_current()->help.breakage_percent) > 0 &&
                qol_format_durability_warning_ex(
                    warn, sizeof warn,
                    &st->party_records[qol_current_member(st)],
                    qol_settings_current()->help.breakage_percent) > 0)
                dk_qol_log_capture(warn);
        }
        return 1;
    }
    if (key == 'e' || key == 'E') {
        qol_open_overlay(st, 6);
        return 1;
    }
    if (key == 'a' || key == 'A') {
        qol_open_overlay(st, 7);
        return 1;
    }
    if (key == 'o' || key == 'O') {
        qol_open_overlay(st, 8);
        g_qol_settings_cursor = 0;
        return 1;
    }
    if (key == '.') {
        /* Wait must not bypass pause. */
        if (dk_qol_pause_is_paused(pause))
            return 1;
        /* QoL 20 wait: clock ticks only, no regen added. */
        int i, ticks = qol_settings_current()->help.wait_ticks;
        for (i = 0; i < ticks; i++)
            dk_eng_FUN_1055_015c(st);
        dk_qol_log_capture("Waited (clock advanced)");
        return 1;
    }
    return 0;
}

static void qol_sync_configured_volumes(dk_engine_state_t *st)
{
    const qol_sound_settings_t *sound =
        &qol_settings_current()->sound;
    int music = qol_sound_volume_127(sound->music_volume_percent);
    int sfx = qol_sound_volume_127(sound->sfx_volume_percent);
    if (music >= 0 && (int)st->unk_1b0e != music) {
        st->unk_1b0e = (uint16_t)music;
        (void)drak_sound_music_cmd(0, (uint16_t)music, 0x2000);
    }
    if (sfx >= 0 && (int)st->unk_1b10 != sfx) {
        st->unk_1b10 = (uint16_t)sfx;
        (void)drak_sound_sfx_cmd(0, (uint16_t)sfx, 0x2000);
    }
}

/* Interface hover label strip: name what the buttons
 * under the pointer do, in plain words.  Drawn at top
 * level and in 0d1e individual/interior mode -- clicks
 * dispatch in 0d1e, so a top-level-only label was absent
 * exactly where the player aims. */
static void qol_draw_hover_label(dk_engine_state_t *st, uint8_t *fb)
{
    qol_panel_palette_t palette = qol_panel_palette(
        qol_settings_current()->accessibility.high_contrast_overlays);
    int px = (int)st->pointer_state.ptr_x;
    int py = (int)st->pointer_state.ptr_y;
    const char *label = "";
    int zi;
    for (zi = 0; zi < 9; zi++) {
        const dk_zone_rect_t *zr = &st->main_zone_table[zi];
        if (px >= zr->x0 && px <= zr->x1 &&
            py >= zr->y0 && py <= zr->y1) {
            label = qol_zone_label(zi + 1);
            if (zi == 7) {
                int cell = ((py - zr->y0) / 0x11) * 3 +
                           ((px - zr->x0) / 0x13);
                const char *cl = qol_grid_cell_label(cell);
                if (cl[0]) label = cl;
            }
            break;
        }
    }
    if (label[0]) {
        dk_qol_fb_rect(fb, DRAK_VIDEO_W, DRAK_VIDEO_H,
                       64, 188, 256, 10, palette.background);
        dk_qol_fb_text(fb, DRAK_VIDEO_W, DRAK_VIDEO_H,
                       66, 190, label, palette.text, 1);
    }
}

static void qol_draw_overlays(dk_engine_state_t *st, int scene_fresh)
{
    uint8_t *fb = drak_framebuffer();
    const qol_settings_t *settings = qol_settings_current();
    qol_panel_palette_t palette = qol_panel_palette(
        settings->accessibility.high_contrast_overlays);
    int text_scale = settings->accessibility.overlay_text_scale;
    int i;
    if (!fb)
        return;
    if (scene_fresh) {
        /* Snapshot the scene without pointer pixels, or a
         * gated frame resurrects a stale arrow. */
        dk_eng_pointer_fb_erase();
        memcpy(g_qol_clean_fb, fb, DRAK_VIDEO_SIZE);
        /* The scene redraw does not clear the top strip, so
         * a PAUSED label from a gated frame can be baked
         * into the snapshot; erase its rect row-wise from
         * the neighbouring sky pixels. */
        for (int y = 0; y < 10; y++)
            memset(g_qol_clean_fb + y * DRAK_VIDEO_W + 125,
                   g_qol_clean_fb[y * DRAK_VIDEO_W + 120], 70);
        g_qol_clean_fb_ready = 1;
    } else if (g_qol_clean_fb_ready) {
        memcpy(fb, g_qol_clean_fb, DRAK_VIDEO_SIZE);
        dk_eng_pointer_fb_invalidate();
    }
    qol_ensure_panels(st);
    if (dk_qol_map_set_position(&g_qol_map, (int)st->save_globals.x,
                                (int)st->save_globals.y,
                                st->save_globals.heading) == 1)
        /* Persist fog sidecar on each newly visited
         * tile (max 1024 writes); it was loaded but never saved. */
        (void)dk_qol_map_save_file(&g_qol_map, g_qol_map_path);
    /* Persistent compass, top-right (honours text scale). */
    {
        int cw = text_scale > 1 ? 56 : 28;
        dk_qol_fb_rect(fb, DRAK_VIDEO_W, DRAK_VIDEO_H, 320 - cw, 0,
                       cw, 5 * text_scale + 4, palette.background);
        dk_qol_fb_text(fb, DRAK_VIDEO_W, DRAK_VIDEO_H, 322 - cw, 2,
                       dk_qol_compass_label(st->save_globals.heading),
                       palette.text, text_scale);
    }
    if (dk_qol_pause_is_paused(dk_qol_pause_global())) {
        dk_qol_fb_rect(fb, DRAK_VIDEO_W, DRAK_VIDEO_H, 125, 0, 70,
                       5 * text_scale + 4, palette.background);
        dk_qol_fb_text(fb, DRAK_VIDEO_W, DRAK_VIDEO_H, 140, 2,
                       "PAUSED", palette.selected, text_scale);
    }
    if (settings->accessibility.high_contrast_overlays) {
        dk_qol_map_palette_t map_palette =
            dk_qol_map_default_palette();
        map_palette.background = palette.background;
        map_palette.border = palette.border;
        map_palette.text = palette.text;
        map_palette.party = palette.heading;
        map_palette.needle = palette.selected;
        dk_qol_map_draw_ex(&g_qol_map, fb, DRAK_VIDEO_W,
                           DRAK_VIDEO_H, &map_palette);
    } else {
        dk_qol_map_draw(&g_qol_map, fb, DRAK_VIDEO_W, DRAK_VIDEO_H);
    }
    if (dk_qol_map_visible(&g_qol_map))
        dk_qol_fb_text(fb, DRAK_VIDEO_W, DRAK_VIDEO_H, 96, 192,
                       "CLICK OR ESC CLOSES MAP", palette.heading,
                       1);
    if (g_qol_overlay == 1) {
        dk_qol_member_t members[4];
        for (i = 0; i < 4; i++) {
            const dk_char_record_t *r = &st->party_records[i];
            memset(&members[i], 0, sizeof members[i]);
            (void)snprintf(members[i].name, sizeof members[i].name,
                           "%.6s", r->name);
            members[i].level = r->level;
            members[i].hp_cur = r->hp_cur;
            members[i].hp_max = r->hp_max;
            members[i].mp_cur = r->mp_cur;
            members[i].mp_max = r->mp_max;
            members[i].xp = r->experience;
            members[i].xp_next =
                dk_qol_next_level_threshold(st,
                                            &st->party_records[i]);
            members[i].alive = r->hp_cur > 0;
        }
        if (settings->accessibility.high_contrast_overlays) {
            dk_qol_status_palette_t status_palette =
                dk_qol_status_default_palette();
            status_palette.background = palette.background;
            status_palette.border = palette.border;
            status_palette.text = palette.text;
            dk_qol_status_draw_party_ex(
                fb, DRAK_VIDEO_W, DRAK_VIDEO_H, members, 4, 60, 30,
                &status_palette);
        } else {
            dk_qol_status_draw_party(fb, DRAK_VIDEO_W, DRAK_VIDEO_H,
                                     members, 4, 60, 30);
        }
    } else if (g_qol_overlay == 2) {
        dk_qol_log_t *log = dk_qol_log_global();
        int n = dk_qol_log_count(log);
        int rows = text_scale > 1 ? 12 : 24;
        int first = n > rows ? n - rows : 0;
        dk_qol_fb_rect(fb, DRAK_VIDEO_W, DRAK_VIDEO_H, 8, 8, 304,
                       184, palette.background);
        dk_qol_fb_frame(fb, DRAK_VIDEO_W, DRAK_VIDEO_H, 8, 8, 304,
                        184, palette.border);
        dk_qol_fb_text(fb, DRAK_VIDEO_W, DRAK_VIDEO_H, 14, 12,
                       "MESSAGE LOG (CLICK/G/ESC CLOSES)", palette.heading,
                       text_scale);
        if (n == 0)
            dk_qol_fb_text(fb, DRAK_VIDEO_W, DRAK_VIDEO_H, 14, 24,
                           "(no messages yet)", palette.disabled, 1);
        if (text_scale > 1) {
            /* 40-char log lines are 320px wide at
             * scale 2 and clipped at the panel edge.  Wrap
             * each line into 36-char rows (14 + 36*8 = 302),
             * showing the last 12 rows. */
            char rows[12][37];
            int row_count = 0;
            for (i = 0; i < n; i++) {
                const char *line = dk_qol_log_get(log, i);
                int len = (int)strlen(line);
                int off = 0;
                if (len == 0)
                    len = 1;
                while (off < len) {
                    int chunk = len - off > 36 ? 36 : len - off;
                    if (row_count == 12) {
                        memmove(rows, rows + 1,
                                sizeof(rows) - sizeof(rows[0]));
                        row_count = 11;
                    }
                    memcpy(rows[row_count], line + off,
                           (size_t)chunk);
                    rows[row_count][chunk] = '\0';
                    row_count++;
                    off += chunk;
                }
            }
            for (i = 0; i < row_count; i++)
                dk_qol_fb_text(fb, DRAK_VIDEO_W, DRAK_VIDEO_H, 14,
                               24 + i * 14, rows[i], palette.text,
                               text_scale);
        } else {
            for (i = first; i < n; i++)
                dk_qol_fb_text(fb, DRAK_VIDEO_W, DRAK_VIDEO_H, 14,
                               24 + (i - first) * 7 * text_scale,
                               dk_qol_log_get(log, i), palette.text,
                               text_scale);
        }
    } else if (g_qol_overlay == 3) {
        int member = g_qol_spell_grid.member;
        qol_caster_info_t caster;
        if (member < 0 || member >= DK_PARTY_SIZE)
            member = g_qol_spell_grid.member = 0;
        caster = qol_caster_info(st, member);
        qol_spell_grid_draw(&g_qol_spell_grid, &caster,
                            st->party_records[member].name,
                            fb, DRAK_VIDEO_W, DRAK_VIDEO_H,
                            &palette, text_scale);
    } else if (g_qol_overlay == 4) {
        qol_journal_t journal;
        memset(&journal, 0, sizeof(journal));
        journal.zone_sub = st->zone_sub;
        for (i = 1; i <= 16; i++)
            journal.markers[i - 1] =
                dk_eng_script_extract(st, i, 0x10, 0) != 0;
        qol_journal_draw(&journal, fb, DRAK_VIDEO_W, DRAK_VIDEO_H,
                         &palette, text_scale);
    } else if (g_qol_overlay == 6) {
        const char *body = qol_manual_page_body(g_qol_manual_page);
        int row = 0;
        /* Pages run to 15 lines; at text scale 2
         * (14px rows) lines past ~11 fell below the panel
         * and were clipped away.  Long pages draw at scale
         * 1 so every line stays visible. */
        int body_scale = text_scale;
        {
            const char *scan = body;
            int lines = 1;
            while (*scan) {
                if (*scan == '\n') lines++;
                scan++;
            }
            if (24 + lines * 7 * body_scale > 192)
                body_scale = 1;
        }
        dk_qol_fb_rect(fb, DRAK_VIDEO_W, DRAK_VIDEO_H, 8, 8, 304, 184, palette.background);
        dk_qol_fb_frame(fb, DRAK_VIDEO_W, DRAK_VIDEO_H, 8, 8, 304, 184, palette.border);
        dk_qol_fb_text(fb, DRAK_VIDEO_W, DRAK_VIDEO_H, 14, 12,
                       qol_manual_page_title(g_qol_manual_page), palette.heading, text_scale);
        while (*body && row < 22) {
            char line[48]; int len = 0;
            while (body[len] && body[len] != '\n' && len < 47) len++;
            memcpy(line, body, (size_t)len); line[len] = 0;
            dk_qol_fb_text(fb, DRAK_VIDEO_W, DRAK_VIDEO_H, 14,
                           24 + row * 7 * body_scale, line, palette.text, body_scale);
            body += len + (body[len] == '\n' ? 1 : 0);
            row++;
        }
        dk_qol_fb_text(fb, DRAK_VIDEO_W, DRAK_VIDEO_H, 14, 180,
                       "CLICK LEFT/RIGHT: PAGE   E/ESC CLOSES",
                       palette.heading, 1);
    } else if (g_qol_overlay == 5) {
        qol_inventory_panel_draw(&g_qol_inventory_panel,
                                 st->party_records, fb,
                                 DRAK_VIDEO_W, DRAK_VIDEO_H,
                                 &palette, text_scale);
    }

    if (g_qol_overlay == 7) {
        dk_qol_fb_rect(fb, DRAK_VIDEO_W, DRAK_VIDEO_H, 8, 8, 304,
                       184, palette.background);
        dk_qol_fb_frame(fb, DRAK_VIDEO_W, DRAK_VIDEO_H, 8, 8, 304,
                        184, palette.border);
        dk_qol_fb_text(fb, DRAK_VIDEO_W, DRAK_VIDEO_H, 14, 12,
                       "SAVE SLOTS (A/ESC closes)",
                       palette.heading, text_scale);
        for (i = 0; i < DK_QOL_TOTAL_SLOTS; i++) {
            char row[64];
            qol_save_panel_format_row(row, sizeof(row), i,
                                      &g_qol_save_metas[i],
                                      i == g_qol_save_panel.cursor);
            dk_qol_fb_text(fb, DRAK_VIDEO_W, DRAK_VIDEO_H, 14,
                           24 + i * 11, row,
                           i == g_qol_save_panel.cursor
                               ? palette.selected
                               : palette.text,
                           1);
        }
        dk_qol_fb_text(fb, DRAK_VIDEO_W, DRAK_VIDEO_H, 14, 158,
                       "CLICK/UP/DOWN SELECT  S SAVE  L LOAD",
                       palette.heading, 1);
        dk_qol_fb_text(fb, DRAK_VIDEO_W, DRAK_VIDEO_H, 14, 168,
                       "S/L/Q TWICE  Q QUICKSAVE  LOAD->SLOT 1",
                       palette.heading, 1);
        dk_qol_fb_text(fb, DRAK_VIDEO_W, DRAK_VIDEO_H, 14, 180,
                       g_qol_save_panel.message, palette.text, 1);
    }

    if (g_qol_overlay == 8) {
        dk_qol_fb_rect(fb, DRAK_VIDEO_W, DRAK_VIDEO_H, 8, 8, 304,
                       184, palette.background);
        dk_qol_fb_frame(fb, DRAK_VIDEO_W, DRAK_VIDEO_H, 8, 8, 304,
                        184, palette.border);
        dk_qol_fb_text(fb, DRAK_VIDEO_W, DRAK_VIDEO_H, 14, 12,
                       "SETTINGS (O/ESC closes)", palette.heading,
                       text_scale);
        for (i = 0; i < QOL_SETTINGS_PANEL_ROWS; i++) {
            char row[64];
            if (qol_settings_panel_format_row(row, sizeof(row),
                                              settings, i) > 0)
                dk_qol_fb_text(fb, DRAK_VIDEO_W, DRAK_VIDEO_H, 14,
                               28 + i * 11, row,
                               i == g_qol_settings_cursor
                                   ? palette.selected : palette.text,
                               1);
        }
        dk_qol_fb_text(fb, DRAK_VIDEO_W, DRAK_VIDEO_H, 14, 132,
                       "UP/DOWN CHOOSE  LEFT/RIGHT CHANGE",
                       palette.heading, 1);
        dk_qol_fb_text(fb, DRAK_VIDEO_W, DRAK_VIDEO_H, 14, 141,
                       "CLICK A ROW TO CHANGE IT",
                       palette.heading, 1);
        dk_qol_fb_text(fb, DRAK_VIDEO_W, DRAK_VIDEO_H, 14, 152,
                       "KEYS: M MAP  G LOG  K SPELLS  F JOURNAL",
                       palette.text, 1);
        dk_qol_fb_text(fb, DRAK_VIDEO_W, DRAK_VIDEO_H, 14, 161,
                       "P PACK  E MANUAL  A SAVES  O SETTINGS",
                       palette.text, 1);
        dk_qol_fb_text(fb, DRAK_VIDEO_W, DRAK_VIDEO_H, 14, 170,
                       "TAB PARTY  . WAIT  F10 PAUSE  F12 SPEED",
                       palette.text, 1);
        dk_qol_fb_text(fb, DRAK_VIDEO_W, DRAK_VIDEO_H, 14, 181,
                       "CHANGES APPLY NOW, SAVED ON QUIT",
                       palette.disabled, 1);
    }

    if (g_qol_overlay == 0)
        qol_draw_hover_label(st, fb);
    /* Enemy hover: name + HP over the alive monster
     * under the pointer (display only, no state touched). */
    if (g_qol_overlay == 0 && !dk_qol_map_visible(&g_qol_map)) {
        int pick = qol_enemy_hover_pick(
            st->monster_records, (int)st->pointer_state.ptr_x,
            (int)st->pointer_state.ptr_y);
        if (pick >= 0) {
            dk_qol_enemy_t enemy;
            qol_enemy_hover_fill(&st->monster_records[pick], &enemy);
            if (settings->accessibility.high_contrast_overlays) {
                dk_qol_status_palette_t status_palette =
                    dk_qol_status_default_palette();
                status_palette.background = palette.background;
                status_palette.border = palette.border;
                status_palette.text = palette.text;
                dk_qol_status_draw_enemy_hover_ex(
                    fb, DRAK_VIDEO_W, DRAK_VIDEO_H, &enemy,
                    (int)st->pointer_state.ptr_x + 10,
                    (int)st->pointer_state.ptr_y + 10,
                    &status_palette);
            } else {
                dk_qol_status_draw_enemy_hover(
                    fb, DRAK_VIDEO_W, DRAK_VIDEO_H, &enemy,
                    (int)st->pointer_state.ptr_x + 10,
                    (int)st->pointer_state.ptr_y + 10);
            }
        }
    }

    /* Accessibility message persistence / captions: keep the
     * newest log line visible for the configured seconds
     * (approximated at 60 presented frames per second). */
    {
        dk_qol_log_t *log = dk_qol_log_global();
        uint32_t total = dk_qol_log_total(log);
        int seconds =
            settings->accessibility.message_persistence_seconds;
        if (total != g_qol_last_log_total) {
            g_qol_last_log_total = total;
            g_qol_message_age_frames = 0;
        } else if (g_qol_message_age_frames < 1000000) {
            g_qol_message_age_frames++;
        }
        if (seconds > 0 && dk_qol_log_count(log) > 0 &&
            g_qol_message_age_frames < seconds * 60 &&
            g_qol_overlay == 0) {
            const char *line = dk_qol_log_get_recent(log, 0);
            if (line) {
                char shown[37];
                int h = 5 * text_scale + 5;
                (void)snprintf(shown, sizeof(shown), "%s", line);
                dk_qol_fb_rect(fb, DRAK_VIDEO_W, DRAK_VIDEO_H,
                               8, 200 - h, 304, h,
                               palette.background);
                dk_qol_fb_text(fb, DRAK_VIDEO_W, DRAK_VIDEO_H,
                               14, 202 - h, shown, palette.text,
                               text_scale);
            }
        }
    }
    /* Pointer last: panels/map/log/pause/compass used to
     * draw over the presented arrow, and gated frames
     * never redrew it at all. */
    dk_eng_pointer_fb_draw(st);
}

/* QoL frame steps shared by dk_engine_frame (headless
 * --frames/tests) and the live 1055:0ff8 top-level loop.
 * They used to exist only in dk_engine_frame, which live
 * play never calls: packaged play runs 0ff8, so every QoL
 * panel key was suppressed as "nested modal", no overlay
 * ever drew, and F10/F12 were consumed forever by the
 * pre-game guard (g_qol_game_started was never set). */

/* Enhanced auto-combat defence: an attacked party fights
 * back as a party. Orders go through the real act-at-point path
 * (1537) so movement/collision/cadence stay original;
 * auto-equip fixes fresh parties holding nothing while
 * starting weapons sit in the pack. */
static int g_auto_frame;
static int g_auto_cooldown[4];
static int g_auto_defend_until, g_auto_last_party_hp = -1;
static uint32_t g_auto_party_fingerprint;
/* Reset every piece of auto-combat state.  Called from inside
 * qol_auto_tick when the party identity changes (load/new
 * party), so no panel/session code needs to know about it and
 * a stale defend window/cooldown can never act on a party it
 * was not earned with. */
static void qol_auto_reset_state(uint32_t fingerprint)
{
    g_auto_frame = 0;
    memset(g_auto_cooldown, 0, sizeof(g_auto_cooldown));
    g_auto_defend_until = 0;
    g_auto_last_party_hp = -1;
    g_auto_party_fingerprint = fingerprint;
}
static void qol_auto_equip(dk_engine_state_t *st)
{
    int i, j;
    for (i = 0; i < DK_PARTY_SIZE; i++) {
        dk_char_record_t *r = &st->party_records[i];
        int best = -1, best_score = -1;
        if (r->hp_cur == 0) continue;
        if (r->held_weapon_slot < DK_ITEM_SLOTS &&
            r->items[r->held_weapon_slot].id != 0)
            continue;
        for (j = 0; j < DK_ITEM_SLOTS; j++) {
            dk_item_t *it = &r->items[j];
            int score;
            if (it->id < 0x36 || it->id > 0x41) continue;
            if ((it->flags & r->class_mask) == 0) continue;
            score = (int)it->power + (int)it->qty * 4;
            if (score > best_score) { best_score = score; best = j; }
        }
        if (best >= 0) r->held_weapon_slot = (uint8_t)best;
    }
}
static void qol_auto_tick(dk_engine_state_t *st)
{
    int i, monsters = 0, total_hp = 0;
    int weakest_monster = -1, weakest_monster_hp = 1 << 30;
    uint32_t fingerprint =
        qol_auto_combat_party_fingerprint(st->party_records);
    if (fingerprint != g_auto_party_fingerprint) {
        /* First tick, a load, or a new party: baseline only,
         * no auto action this frame. */
        qol_auto_reset_state(fingerprint);
        for (i = 0; i < DK_PARTY_SIZE; i++)
            total_hp += st->party_records[i].hp_cur;
        g_auto_last_party_hp = total_hp;
        return;
    }
    for (i = 0; i < 4; i++) {
        dk_char_record_t *r = &st->party_records[i];
        if (g_auto_cooldown[i] > 0) g_auto_cooldown[i]--;
        total_hp += r->hp_cur;
        if (st->monster_records[i].hp_cur > 0 &&
            st->monster_records[i].unk_1c[6] == 0) {
            monsters++;
            if (st->monster_records[i].hp_cur < weakest_monster_hp) {
                weakest_monster_hp = st->monster_records[i].hp_cur;
                weakest_monster = i;
            }
        }
    }
    g_auto_frame++;
    if (g_auto_last_party_hp >= 0 && total_hp < g_auto_last_party_hp)
        g_auto_defend_until = g_auto_frame + 900;
    g_auto_last_party_hp = total_hp;
    if (!qol_settings_current()->help.auto_combat)
        return; /* auto_combat=0: no heal, no focus-fire */
    if (monsters == 0 || g_auto_frame >= g_auto_defend_until)
        return;
    qol_auto_equip(st);
    /* Auto-heal: only a member who can actually cast HEALMIN
     * (Magician/Priest, level, MP incl. half-cost flag, not
     * acted/casting, cooldown expired) heals the weakest member
     * under 35% HP, for the spell's real 4 HP (the item path
     * effect_slot_build_2 healed 8 and any class could do it).
     * The cast pose (+0x40 = 0x0F facing lock, direction/frame
     * reset), cast sound, acted flag and cooldown are all set,
     * and the healer's selected spell/weapon mode and target
     * link are left exactly as the player set them; the pose
     * clears through the normal animation tick. */
    {
        int target_member = -1;
        int healer = qol_autoheal_pick(st->party_records,
                                       g_auto_cooldown,
                                       &target_member);
        if (healer >= 0 && target_member >= 0) {
            dk_char_record_t *h = &st->party_records[healer];
            dk_char_record_t *t = &st->party_records[target_member];
            const dk_qol_spell_info_t *info =
                dk_qol_spell_info(DK_SPELL_HEALMIN);
            int cost = info ? info->mp_cost : 4;
            int amount = info ? info->amount : 4;
            if ((h->effect_flags & 0x00080000u) != 0) cost >>= 1;
            h->mp_cur = (uint8_t)(h->mp_cur - cost);
            qol_autoheal_cast_pose(h, t);
            dk_eng_sound_event(st, 0x17); /* cast sound (1b21) */
            dk_eng_FUN_170e_07ed(st, t, amount); /* HEALMIN: 4 HP */
            h->effect_flags |= 0x00800000u; /* acted */
            h->unk_5d[2] = 0; /* no stale target link */
            g_auto_cooldown[healer] = QOL_AUTOHEAL_COOLDOWN_FRAMES;
            dk_qol_log_capture("Auto-combat: HEALMIN cast");
        }
    }
    if (weakest_monster >= 0) {
        dk_char_record_t *m = &st->monster_records[weakest_monster];
        for (i = 0; i < DK_PARTY_SIZE; i++) {
            dk_char_record_t *r = &st->party_records[i];
            if (r->hp_cur == 0 || g_auto_cooldown[i] > 0) continue;
            if (r->unk_1c[6] != 0) continue;
            if ((r->effect_flags & 0x00800000u) != 0) continue;
            if ((r->effect_flags & DK_EFF_STATUS_ACTIVE) != 0)
                continue; /* mid-cast: do not steal the action */
            r->effect_flags |= 0x10u;
            dk_eng_FUN_1c82_1537(st, i, r, (int)m->sprite_x + 0x40,
                                 (int)m->sprite_y + 5);
            g_auto_cooldown[i] = qol_auto_combat_cooldown(r);
            if (g_auto_cooldown[i] < 5) g_auto_cooldown[i] = 5;
        }
    }
}
static int qol_frame_begin(dk_engine_state_t *st)
{
    g_frame_st = st;
    g_order_n = 0;
    /* Friendly-confirmation window counts presented
     * top-level frames, including paused/panel frames. */
    qol_friendly_guard_tick(qol_friendly_guard_global());
    qol_poll_pending_events(st); /* Load/autosave */
    if (!g_qol_game_started) {
        /* First frame of play: a pause armed before the
         * game started (focus loss on the title screen)
         * must not start the game paused. */
        g_qol_game_started = 1;
        dk_qol_pause_resume(dk_qol_pause_global());
    }
    g_qol_top_level_pump = 1;
    dk_input_pump_travel(st); /* arrows travel at top level */
    g_qol_top_level_pump = 0;
    qol_auto_tick(st);
    return !dk_engine_quit_requested() &&
           !dk_engine_frame_cap_reached();
}

/* QoL item 6 (pause / slow-motion / auto-pause) plus the
 * modal panels: gate the whole game tick at the top-level
 * loop.  Input is already pumped above (so the player can
 * unpause/close; the pump's pointer step is UI-only and
 * advances no clock/regen/effect/RNG state), party HP is
 * observed for the auto-pause edge, and a gated frame only
 * presents -- no walk/turn, ambient tick, scene dispatch,
 * sound tick, or counted frame, so the game clock, regen,
 * effects and RNG do not advance while paused or between
 * slow-motion ticks.  Default state is realtime and
 * unpaused, so faithful play is unchanged; auto-pause only
 * fires on a >25% -> <=25% HP or alive -> dead edge.
 * LIMIT: nested loops entered from inside a running frame
 * (1055:0d1e interior, 13ad:1180 dispatcher, combat/modal
 * waits) are not interrupted mid-frame; pause/panels take
 * effect at the next top-level frame.  Gated frames reset
 * the headless watchdog pump counter: an intentional pause
 * is not a stuck wait.  Returns 1 when the frame is gated. */
static int qol_frame_gate(dk_engine_state_t *st)
{
    dk_qol_pause_t *qol = dk_qol_pause_global();
    uint8_t hp_cur[DK_QOL_PAUSE_PARTY_MAX];
    uint8_t hp_max[DK_QOL_PAUSE_PARTY_MAX];
    int i;
    for (i = 0; i < DK_QOL_PAUSE_PARTY_MAX; i++) {
        hp_cur[i] = st->party_records[i].hp_cur;
        hp_max[i] = st->party_records[i].hp_max;
    }
    dk_qol_pause_set_autopause_enabled(
        qol, qol_settings_current()->help.auto_pause);
    {
        dk_qol_autopause_event_t ev =
            dk_qol_pause_observe_party(qol, hp_cur, hp_max,
                                       DK_QOL_PAUSE_PARTY_MAX);
        if (ev != DK_QOL_AUTOPAUSE_NONE) {
            char msg[64];
            int m = qol->autopause_member;
            (void)snprintf(msg, sizeof(msg),
                           "Auto-paused: member %d %s", m + 1,
                           ev == DK_QOL_AUTOPAUSE_DEATH
                               ? "dead" : "low HP");
            dk_qol_log_capture(msg);
        }
    }
    qol_sync_configured_volumes(st);
    if (qol_panel_open() || !dk_qol_pause_should_run(qol)) {
        g_pumps_since_frame = 0;
        qol_draw_overlays(st, 0);
        drak_present();
        return 1;
    }
    return 0;
}

/* Fresh scene+pointer into the framebuffer, QoL overlays
 * over it, present.  The scene draw already presented once;
 * this second present is what makes overlays (and the
 * compass) visible in live play, exactly as the headless
 * frame path has always done. */
static void qol_frame_end(dk_engine_state_t *st)
{
    /* No retrace wait: the scene present just paced this
     * frame; waiting again halved the loop to ~35 Hz. */
    dk_eng_present_no_retrace();
    qol_draw_overlays(st, 1);
    drak_present();
}

void dk_engine_frame(dk_engine_state_t *st)
{
    if (!st)
        return;
    if (!qol_frame_begin(st))
        return;
    if (qol_frame_gate(st))
        return;
    /* Wave 3 fix (2026-11-28): dk_engine_frame used to run only
     * the 1180 dispatcher (and, briefly, the 1448 zone-loop
     * composition).  Neither is the loop the game actually runs
     * in open-world play.  The original's top-level loop is
     * FUN_1055_0ff8 (decompiled/working/DRAKM_engine_working.c):
     * pump, 0eb9 on a key, 0d1e on button 2, 29f7:0104 (walk /
     * turn from the direction bits), 1055:0395 (the ambient
     * tick), the scene draw, and the 030a flag dispatch.  The
     * 1180 dispatcher runs inside the 0d1e interior loop and
     * the 1448 zone-entry loop, not here -- so plain frames do
     * NOT run the regen / combat / script ticks, exactly as in
     * the original.  (The headless runner used to call 1180
     * every frame, which also masked the DGROUP-base bug: with
     * the wrong DGROUP image the zone data never loaded and
     * 10f5 crashed on the first frame that ran it.) */
    if (st->pointer_state.last_scancode != 0)
        dk_eng_FUN_1055_0eb9(st);
    if (st->pointer_state.buttons_b != 0)
        dk_eng_FUN_1055_0d1e(st, -1);
    dk_eng_FUN_29f7_0104(st);
    dk_eng_FUN_1055_0395(st);
    (void)dk_eng_scene_draw_and_present(st, 1);
    if ((dg_u16(st, 0x030A) & 2u) != 0)
        dk_eng_FUN_11dc_0ac9(st);
    if ((dg_u16(st, 0x030A) & 0x20u) != 0)
        dk_eng_FUN_11dc_0894(st);
    if ((dg_u16(st, 0x030A) & 0x10u) != 0)
        dk_eng_FUN_1055_0d1e(st, -1);
    if ((dg_u16(st, 0x030A) & 0x200u) != 0)
        dk_eng_FUN_11dc_02c1(st);
    if ((dg_u16(st, 0x030A) & 1u) != 0) {
        dk_sound_play_song(st, 0x11);
        dk_eng_FUN_29f7_09bc(st);
    }
    drak_sound_tick();
    qol_frame_end(st);
    note_frame_completed(0);
}

/* ------------------------------------------------------------------ */
/* Segment 13ad: the engine core.                                      */
/* ------------------------------------------------------------------ */

/* 13ad:048d -- 1-byte `retf` no-op stub.  Called with 1 or 2 by the
 * zone entry/exit paths; the argument is meaningless. */
void dk_eng_FUN_13ad_048d(dk_engine_state_t *st, int mode)
{
    (void)st;
    (void)mode;
}

/* 13ad:1137 -- F9 mute toggle.  The sound workstream owns the
 * implementation (dk_sound_toggle_mute, sound_game.c:507); this is
 * the thin wrapper the 1180 call site reads as written.  QUIRK: the
 * original compares last_scancode against 'C' (0x43) -- that is
 * the F9 scancode, so the mute key is F9, not C.  The (void) form
 * is the established one (world.h:918 and the main_stubs stub);
 * the state comes from the module's current-state pointer, set by
 * dk_engine_frame() and by 182f at startup. */
void dk_eng_FUN_13ad_1137(void)
{
    if (!g_frame_st)
        return;
    dk_sound_toggle_mute(g_frame_st);
    /* The original then waits for F9 release
     * (while last_scancode == 0x43), so one press toggles
     * once.  The port previously returned at once, so every
     * caller polling per iteration (intro wait, fades, scroll)
     * re-toggled for as long as F9 was held.
     * Pump while waiting -- the ISR that cleared the scancode
     * in the original does not exist here.  A regular pump,
     * so the headless watchdog still bounds a scripted F9
     * press with no release. */
    while (g_frame_st->pointer_state.last_scancode == 0x43 &&
           !dk_engine_quit_requested() &&
           !dk_engine_frame_cap_reached()) {
        dk_input_pump(g_frame_st);
        drak_input_wait_sleep_ms(1); /* 2r: no core spin */
    }
}

/* 13ad:1180 -- the main frame dispatcher.  THE FRAME ORDER IS
 * BEHAVIOUR: the ticks below run in the original's exact order
 * (see NOTES.md §1 for the proof and the order log).  The 0x02FE
 * counter is advanced on the OLD value's 32-tick test: the
 * 015c/055b pair runs when the counter BEFORE the increment is a
 * multiple of 32. */
void dk_eng_FUN_13ad_1180(dk_engine_state_t *st)
{
    uint16_t old_counter;
    if (!st)
        return;
    copyprotect_gate(st);
    if (st->unk_6984 == 0) {
        note_order("2435:030f");
        dk_eng_script_refresh_and_run(st, (int)st->ui_char_flag);
        old_counter = dg_u16(st, 0x02FE);
        dg_set_u16(st, 0x02FE, (uint16_t)(old_counter + 1u));
        if ((old_counter & 0x1Fu) == 0) {
            note_order("1055:015c");
            dk_eng_FUN_1055_015c(st);
            note_order("2435:055b");
            dk_eng_random_spawn_tick(st);
        }
    }
    note_order("1c82:146c");
    dk_eng_regen_tick(st);
    note_order("1c82:18cd");
    dk_eng_FUN_1c82_18cd(st);
    note_order("170e:1f77");
    dk_eng_click_dispatcher(st);
    note_order("1564:0db0");
    dk_eng_FUN_1564_0db0(st);
    note_order("1f9d:2280");
    dk_eng_monster_tick_a(st);
    note_order("1564:02be");
    dk_eng_FUN_1564_02be(st);
    note_order("1f9d:2c0e");
    dk_eng_monster_tick_b(st);
    note_order("170e:1aca");
    dk_eng_FUN_170e_1aca(st);
    note_order("1c82:189e");
    dk_eng_combat_tick(st);
    note_order("1b20:15a0");
    dk_eng_FUN_1b20_15a0(st);
    note_order("261b:000f");
    dk_eng_FUN_261b_000f(st);
    note_order("1564:193a");
    dk_eng_FUN_1564_193a(st);
    note_order("2435:1d31");
    dk_eng_FUN_2435_1d31(st);
    if (st->pointer_state.last_scancode == 0x01) {
        note_order("13ad:0ed1");
        dk_eng_FUN_13ad_0ed1(st);
    }
    if (st->pointer_state.last_scancode == 0x43) {
        note_order("13ad:1137");
        dk_eng_FUN_13ad_1137();
    }
}

/* 13ad:10f5 -- the per-frame draw step: redraw the party panel,
 * run the world tick (or the 11dc:170f overlay tick when the world
 * is paused, unk_6984 != 0), then the view/world post-steps. */
void dk_eng_FUN_13ad_10f5(dk_engine_state_t *st)
{
    if (!st)
        return;
    /* 1ad6:0199's a/b arguments are accepted and ignored by the
     * port (their meaning is unknown -- helpers NOTES.md); the
     * buffer is the second framebuffer pointer (unk_6766). */
    dk_eng_FUN_1ad6_0199(st, st->unk_6766, 0, 0);
    dk_eng_FUN_1c82_0fb2(st);
    if (st->unk_6984 == 0)
        dk_eng_FUN_1564_1264(st);
    else
        dk_eng_FUN_11dc_170f(st);
    dk_eng_FUN_1564_11fd(st);
    dk_eng_FUN_1564_0af3(st);
    dk_eng_FUN_2435_1aae(st);
    dk_eng_FUN_1e21_0c15(st);
    dk_eng_FUN_1a4a_02a7(st);
}

/* 13ad:0749 -- "save adventure": the save/load dialogue (06a7),
 * the pre-save prep (191b:066d), then the marshal + write
 * (helpers' save_load) and the script-state save.  Returns 1 on
 * success, 0 if the dialogue was declined or the write failed. */
int dk_eng_FUN_13ad_0749(dk_engine_state_t *st)
{
    if (!st)
        return 0;
    if (!dk_eng_FUN_13ad_06a7(st, 1))
        return 0;
    if (dk_engine_quit_requested() || dk_engine_frame_cap_reached())
        return 0; /* closed in the dialogue: write no save */
    dk_eng_FUN_191b_066d(st);
    /* helpers' save_load does the marshal + PERSO.SAV write and
     * the OBJET/ACTIV saves (2645:0db5 + 2435:02d7); it returns 1
     * on success. */
    return dk_eng_save_load(st, g_game_dir);
}

/* Load a pointer-table file (FUN_2c28_000f's job): read the file
 * named by filename-table entry `entry`, BPE-decode it (container
 * chunk 0 for .C1 files, a bare chunk for .C0 files) and return the
 * decoded buffer (free with free()).  The first 28 bytes are 7
 * farptrs (offset, 0) into the buffer itself -- see NOTES.md. */
static uint8_t *load_pointer_table(dk_engine_state_t *st, int entry,
                                   size_t *out_len)
{
    const char *name = table_name(st, entry);
    const char *dot;
    uint8_t *file;
    size_t file_len = 0;
    uint8_t *decoded = NULL;
    if (!name)
        return NULL;
    if (read_game_file(name, &file, &file_len) != 0)
        return NULL;
    /* Pick the decoder from the filename instead of
     * trial-decoding.  The old container-then-bare order let a
     * crafted.C0 file be read as a container.  A bare chunk is
     * exactly [u32be packed][u32be unpacked][packed bytes] -- the
     * same exact-size rule renderer_loader.c's 2c28 applies. */
    dot = strrchr(name, '.');
    if (dot && dot[1] && (dot[2] == 'c' || dot[2] == 'C') &&
        dot[3] == '0' && dot[4] == '\0') {
        uint32_t packed;
        if (file_len >= 8) {
            packed = ((uint32_t)file[0] << 24) |
                     ((uint32_t)file[1] << 16) |
                     ((uint32_t)file[2] << 8) | (uint32_t)file[3];
            if (packed != 0 && (size_t)packed + 8u == file_len)
                decoded = bpe_decode_bare(file, file_len, out_len,
                                          NULL);
        }
    } else if (dot && dot[1] && (dot[2] == 'c' || dot[2] == 'C') &&
               dot[3] == '1' && dot[4] == '\0') {
        decoded = bpe_container_decode_chunk(file, file_len, 0,
                                             out_len, NULL);
    } else {
        decoded = bpe_container_decode_chunk(file, file_len, 0,
                                             out_len, NULL);
        if (!decoded)
            decoded = bpe_decode_bare(file, file_len, out_len, NULL);
    }
    free(file);
    return decoded;
}

/* 13ad:1205 -- load a zone's data: the script chunk, the shape
 * chunk (game_vga, chunk = zone_shape[zone] + 0x12), the pointer
 * table (inte_vga, whose first 28 bytes are the 7 farptrs), the
 * NPC table chunk (game_vga, chunk = zone + 0x1B), then the NPC
 * walk and the party-record initialisation.  The heap buffers are
 * kept in module statics and registered as renderer blobs so
 * their DGROUP farptr slots (59f2/67c4/6778/6754) resolve for
 * their consumers; 13d8 unregisters and frees them. */
void dk_eng_FUN_13ad_1205(dk_engine_state_t *st, int zone)
{
    size_t len_59f2 = 0;
    size_t len_inte = 0;
    size_t len_6778 = 0;
    uint8_t *inte;
    uint8_t *npc;
    size_t npc_len;
    int npc_count = 0;
    dk_farptr_t npc_blob;
    int i;
    if (!st)
        return;
    dk_eng_FUN_13ad_048d(st, 2);
    if (!dk_eng_script_load_chunk(st, g_game_dir, zone)) {
        /* A failed chunk load leaves the PREVIOUS
         * zone's chunk installed (the loader only replaces it on
         * success), while sync_in/reset_entry below already
         * target the new zone -- the mismatched entry script then
         * runs from 0f5e's 030f tail and can loop forever
         * (measured: zone 4 -> missing-dir zone 5 hung in a
         * counted block).  The rest of 1205 likewise frees the
         * previous zone's shape/inte/NPC data before loading, so
         * free the script chunk too: run_entry becomes a no-op
         * and the failed transition is deterministic. */
        dk_eng_script_free_chunk(st);
    }
    dk_eng_script_sync_in(st, zone);
    dk_eng_script_reset_entry(st);
    /* Shape chunk: game_vga chunk = zone_shape[zone] + 0x12, where
     * zone_shape is the byte table at DS:0x1C69 (zones 0..9:
     * 0,0,1,0,2,2,0,0,1,1).  Register it and point
     * unk_59f2 at the blob (it was fake {0,0}, so 1564:08ff's
     * blit from 59f2 no-opped); unregister the previous blob
     * first so repeated 1205 without 13d8 stays slot-neutral. */
    if (g_blob_59f2.segment != 0)
        dk_eng_renderer_unregister_blob(g_blob_59f2);
    g_blob_59f2 = (dk_farptr_t){ 0, 0 };
    free(g_chunk_59f2);
    g_chunk_59f2 = load_table_chunk(st, DK_FILE_GAME_VGA,
                                    (int)dg_u8(st, (uint16_t)(0x1C69u + (uint16_t)zone)) + 0x12,
                                    &len_59f2);
    g_blob_59f2 = dk_eng_renderer_register_blob(g_chunk_59f2,
                                                len_59f2);
    st->unk_59f2 = g_blob_59f2;
    /* Pointer table: inte_vga, decoded (bare BPE).  Its first 28
     * bytes are 7 u32 byte offsets into the buffer (2c28:000f
     * relocates each to a normalised far pointer; entries 1/2
     * are 0x13830/0x13B80, past the 64K farptr window):
     *   [0] -> 67a2 (the zone data block, u32 at +0 is the count)
     *   [1] -> 677c (transformed in place by 298a:005d)
     *   [2] -> 59de (the third data block)
     *   [3..6] -> reserved for other loaders (kept, unused here) */
    if (g_inte_677c_blob.segment != 0)
        dk_eng_renderer_unregister_blob(g_inte_677c_blob);
    g_inte_677c_blob = (dk_farptr_t){ 0, 0 };
    if (g_inte_59de_blob.segment != 0)
        dk_eng_renderer_unregister_blob(g_inte_59de_blob);
    g_inte_59de_blob = (dk_farptr_t){ 0, 0 };
    if (g_inte_blob.segment != 0)
        dk_eng_renderer_unregister_blob(g_inte_blob);
    g_inte_blob = (dk_farptr_t){ 0, 0 };
    free(g_inte_buf);
    g_inte_buf = NULL;
    g_inte_67a2 = NULL;
    g_inte_677c = NULL;
    inte = load_pointer_table(st, DK_FILE_INTE_VGA, &len_inte);
    if (inte && len_inte >= 28 &&
        (size_t)read_u32(inte) + 4u <= len_inte &&
        read_u32(inte) < 0x10000u &&
        (size_t)read_u32(inte + 4) < len_inte &&
        (size_t)read_u32(inte + 8) < len_inte) {
        uint32_t off0 = read_u32(inte);
        uint32_t off1 = read_u32(inte + 4);
        uint32_t off2 = read_u32(inte + 8);
        uint32_t count_word;
        uint16_t count16;
        g_inte_buf = inte;
        g_inte_67a2 = inte + off0;
        g_inte_677c = inte + off1;
        /* Register the inte buffer as a blob and point
         * the slots into it (they were fake {0,0} heap farptrs,
         * so blitter/table consumers of 67a2/677c/59de no-opped).
         * Unk_67c4 is the allocation base itself -- in
         * 1205 the 2c28:000f result DX:AX is stored to 67c6:67c4
         * before table entries [0..2] are dereferenced into
         * 67a2/677c/59de, and its only other reference is the
         * 13d8 farfree (the interior pointers are not freed). */
        g_inte_blob = dk_eng_renderer_register_blob(inte, len_inte);
        st->unk_67a2.offset = (uint16_t)off0;
        st->unk_67a2.segment = g_inte_blob.segment;
        /* 677c/59de sit past 64K, so a u16 farptr offset into
         * the inte blob cannot name them: register each as its
         * own sub-blob (offset 0).  Truncating the u32 offsets
         * to u16 (the old code) pointed 677c into the sprite
         * data, and 298a:005d then byte-swapped sprite 24/25
         * data in place -- the zone-3 interior top band. */
        g_inte_677c_blob = dk_eng_renderer_register_blob(
            inte + off1, len_inte - off1);
        st->unk_677c = g_inte_677c_blob;
        g_inte_59de_blob = dk_eng_renderer_register_blob(
            inte + off2, len_inte - off2);
        st->unk_59de = g_inte_59de_blob;
        st->unk_67c4 = g_inte_blob;
        /* 298a:005d's count is (u32 at 67a2) >> 2 (1000:0513 is a
         * 32-bit logical right shift by 2 -- disassembly of
         * 13ad:1205 at 0x14d71-0x14d8c; for the shipped inte_vga
         * the word is 562, so the count is 140).  The u16 at
         * 67a2+2 (the high word, 0 here) is 298a:000c's second
         * argument, which the port form drops. */
        count_word = dk_load_u32(g_inte_67a2);
        count16 = (uint16_t)((count_word >> 2) & 0xFFFFu);
        if ((size_t)off1 + (size_t)count16 * 6u <= len_inte)
            dk_eng_FUN_298a_005d(g_inte_677c,
                                 (int)count16);
    } else {
        /* The previous inte blob was unregistered and
         * freed above, so its slots must not keep pointing at
         * the old segment -- the blob registry reuses freed
         * slots, and a stale slot would resolve into an unrelated
         * live buffer.  A decoded-but-invalid inte buffer was
         * also leaked here (never adopted, never freed). */
        free(inte);
        st->unk_67a2 = (dk_farptr_t){ 0, 0 };
        st->unk_677c = (dk_farptr_t){ 0, 0 };
        st->unk_59de = (dk_farptr_t){ 0, 0 };
        st->unk_67c4 = (dk_farptr_t){ 0, 0 };
    }
    /* NPC table chunk: game_vga chunk = zone + 0x1B.
     * Unregister the previous NPC blob first (13d8 does it on
     * the normal unload path, but repeated 1205 without 13d8
     * -- test processes, resume -- leaked a slot per load). */
    if (g_npc_blob.segment != 0)
        dk_eng_renderer_unregister_blob(g_npc_blob);
    g_npc_blob = (dk_farptr_t){ 0, 0 };
    free(g_chunk_6778);
    g_chunk_6778 = NULL;
    g_chunk_6778 = load_table_chunk(st, DK_FILE_GAME_VGA,
                                    (int)(uint16_t)zone + 0x1B,
                                    &len_6778);
    st->unk_6778.offset = 0;
    st->unk_6778.segment = 0;
    if (g_chunk_6778 &&
        dk_eng_FUN_298a_000c_bounded(g_chunk_6778, len_6778) < 0) {
        /* Corrupt NPC chunk with no terminator inside
         * its length -- discard it rather than walk past the
         * allocation (the unbounded transform did).  The NPC
         * walk below then sees no chunk and fails cleanly. */
        free(g_chunk_6778);
        g_chunk_6778 = NULL;
        len_6778 = 0;
    }
    st->unk_60e4 = 0xFF;
    /* The 0x83D6-byte scratch buffer (2c84:0008).:
     * register it and point unk_6754 at the blob (it was fake
     * {0,0}, so 1564:0f5e could neither load the background
     * chunk into it nor blit it); unregister the previous blob
     * first so repeated 1205 without 13d8 stays slot-neutral. */
    if (g_blob_6754.segment != 0)
        dk_eng_renderer_unregister_blob(g_blob_6754);
    g_blob_6754 = (dk_farptr_t){ 0, 0 };
    free(g_buf_6754);
    g_buf_6754 = main_malloc(0x83D6);
    if (g_buf_6754)
        memset(g_buf_6754, 0, 0x83D6);
    g_blob_6754 = dk_eng_renderer_register_blob(
        g_buf_6754, g_buf_6754 ? 0x83D6u : 0u);
    st->unk_6754 = g_blob_6754;
    /* The NPC walk.  Each record starts with a farptr (the record
     * pointer), then 2 bytes, then a run of u16s terminated by 0
     * (step 4 bytes), then 18 bytes, then a run of u16s terminated
     * by 0 (step 4 bytes), then 2 bytes.  The walk stops at the
     * record whose first u16 is 0; the u16 after it is the
     * ui_char_flag for the zone.  The record pointers are stored
     * as farptrs into the registered NPC blob. */
    npc = g_chunk_6778;
    npc_len = len_6778 & ~(size_t)1u;
    npc_blob.offset = 0;
    npc_blob.segment = 0;
    if (npc && npc_len >= 2)
        npc_blob = dk_eng_renderer_register_blob(g_chunk_6778,
                                                 len_6778);
    g_npc_blob = npc_blob;
    /* Unk_6778 is the NPC chunk base itself (the
     * 2951:000a result; the walk below starts there and 13d8
     * farfrees it -- no other original reference).  It was
     * fake {0,0} even though the chunk was already registered
     * for npc_record_ptrs. */
    st->unk_6778 = npc_blob;
    /* The walk below advances a byte offset, not a pointer:
     * stepping a pointer 6/18/2 bytes from a position the
     * bounds check only proved 2 bytes readable formed a
     * pointer past the chunk allocation, which is undefined
     * behaviour even though it was never dereferenced there.
     * An offset past the end is well-defined and every read
     * stays behind the same bounds checks as before. */
    st->ui_char_flag = 0;
    /* Clear the record pointers before the walk.  On a
     * failed NPC load (or a zone with fewer records) the entries
     * past the new count otherwise keep the previous zone's blob
     * segment, which the registry may already have reused for
     * another buffer -- 0f5e reads npc_record_ptrs[ui_char_flag]
     * unconditionally, so a stale entry resolves into unrelated
     * live data instead of failing cleanly. */
    for (i = 0; i < 32; i++)
        st->npc_record_ptrs[i] = (dk_farptr_t){ 0, 0 };
    {
        size_t pos = 0;
        while (npc && pos + 2 <= npc_len &&
               dk_load_u16(npc + pos) != 0) {
            if (npc_count < 32) {
                st->npc_record_ptrs[npc_count].offset =
                    (uint16_t)(npc_blob.offset + pos);
                st->npc_record_ptrs[npc_count].segment =
                    npc_blob.segment;
            }
            npc_count++;
            pos += 6;
            while (pos + 2 <= npc_len &&
                   dk_load_u16(npc + pos) != 0)
                pos += 4;
            pos += 18;
            while (pos + 2 <= npc_len &&
                   dk_load_u16(npc + pos) != 0)
                pos += 4;
            pos += 2;
        }
        st->npc_record_count = (uint16_t)npc_count;
        if (npc && pos + 4 <= npc_len)
            st->ui_char_flag =
                (uint8_t)dk_load_u16(npc + pos + 2);
    }
    /* Party-record initialisation: each member's 0x3A byte is the
     * NPC count, 0x3B is the zone's ui_char_flag, and the sprite
     * positions are (i*60+30, 0x7A). */
    for (i = 0; i < 4; i++) {
        dk_char_record_t *rec = &st->party_records[i];
        rec->unk_3a = (uint8_t)npc_count;
        rec->class_mask_monster = st->ui_char_flag;
        rec->sprite_x = (uint8_t)(i * 60 + 30);
        rec->sprite_y = 0x7A;
    }
    dk_eng_FUN_1564_000c(st);
    dk_eng_FUN_1564_0f5e(st, g_game_dir);
}

/* 13ad:13d8 -- unload a zone's data: the monster cleanup, the heap
 * frees (the 2c84:0065 calls, here direct frees of the module
 * buffers), the script-state save and the script-chunk free.
 * The original farfrees exactly 6754/6778/67c4/59f2 here.  The
 * 35000-byte monster heap (5988, allocated by 1f9d:1126 at
 * init, blob-registered lazily by 28f9:0009's first segment-0
 * use) is deliberately NOT freed/unregistered: it is
 * program-lifetime, freed only by the 1055:1190 credits
 * teardown.  Identified it as the one-time +1 blob
 * slot after the first zone-0 load/unload (zone 0's entry
 * script spawns a monster, so 1205 -> 0f5e -> 2435:030f ->
 * spawn -> 1f9d:129c -> 28f9:0009 adopts the heap); the
 * retention is original-equivalent, not a leak. */
void dk_eng_FUN_13ad_13d8(dk_engine_state_t *st)
{
    int group;
    int i;
    if (!st)
        return;
    group = (int)st->unk_6d76 - 1;
    dk_eng_FUN_1f9d_10e1(st);
    if (g_blob_6754.segment != 0)
        dk_eng_renderer_unregister_blob(g_blob_6754);
    g_blob_6754 = (dk_farptr_t){ 0, 0 };
    free(g_buf_6754);
    g_buf_6754 = NULL;
    if (g_chunk_6778) {
        dk_eng_renderer_unregister_blob(g_npc_blob);
        g_npc_blob.offset = 0;
        g_npc_blob.segment = 0;
        free(g_chunk_6778);
        g_chunk_6778 = NULL;
    }
    if (g_inte_677c_blob.segment != 0)
        dk_eng_renderer_unregister_blob(g_inte_677c_blob);
    g_inte_677c_blob = (dk_farptr_t){ 0, 0 };
    if (g_inte_59de_blob.segment != 0)
        dk_eng_renderer_unregister_blob(g_inte_59de_blob);
    g_inte_59de_blob = (dk_farptr_t){ 0, 0 };
    if (g_inte_blob.segment != 0)
        dk_eng_renderer_unregister_blob(g_inte_blob);
    g_inte_blob = (dk_farptr_t){ 0, 0 };
    free(g_inte_buf);
    g_inte_buf = NULL;
    g_inte_67a2 = NULL;
    g_inte_677c = NULL;
    if (g_blob_59f2.segment != 0)
        dk_eng_renderer_unregister_blob(g_blob_59f2);
    g_blob_59f2 = (dk_farptr_t){ 0, 0 };
    free(g_chunk_59f2);
    g_chunk_59f2 = NULL;
    dk_eng_script_sync_out(st, group);
    dk_eng_script_free_chunk(st);
    /* The DGROUP slots for the buffers freed above
     * must not keep their blob segments -- the registry reuses
     * freed slots, so a stale slot (or NPC record pointer) would
     * resolve into an unrelated live buffer after unload.  The
     * NPC count is left alone (the original's farfree does not
     * touch it either); the next 1205 rebuilds count + pointers. */
    st->unk_6754 = (dk_farptr_t){ 0, 0 };
    st->unk_6778 = (dk_farptr_t){ 0, 0 };
    st->unk_67a2 = (dk_farptr_t){ 0, 0 };
    st->unk_677c = (dk_farptr_t){ 0, 0 };
    st->unk_59de = (dk_farptr_t){ 0, 0 };
    st->unk_67c4 = (dk_farptr_t){ 0, 0 };
    st->unk_59f2 = (dk_farptr_t){ 0, 0 };
    for (i = 0; i < 32; i++)
        st->npc_record_ptrs[i] = (dk_farptr_t){ 0, 0 };
    st->unk_1d0e = 0;
    dk_eng_FUN_1a4a_041c(st);
}

/* 13ad:1448 -- zone entry: load the zone, run frames until the
 * zone-exit flags are set (unk_1d02 set, or unk_1d00 cleared), then
 * unload.  PORT ADDITIONS: the loop pumps input once per iteration
 * (the original's keyboard ISR ran independently) and breaks on
 * the quit flag or the frame cap, so a headless run always
 * terminates. */
void dk_eng_FUN_13ad_1448(dk_engine_state_t *st, int zone)
{
    if (!st)
        return;
    /* Zone indexes the 10-entry zone_shape table
     * (zones 0..9) in 1205; the only production caller passes a
     * raw speech byte (0..255).  Fail closed on an invalid zone
     * instead of reading adjacent DGROUP bytes as a chunk index. */
    if (zone < 0 || zone > 9)
        return;
    st->unk_6776 = 8;
    st->unk_53f8 = 1;
    st->unk_1d02 = 0;
    st->unk_6984 = 0;
    st->unk_1d06 = 0;
    st->unk_1d04 = 0;
    st->unk_6d76 = (uint16_t)(zone + 1);
    dk_eng_FUN_13ad_1205(st, zone);
    st->unk_1b14 = 1;
    while (st->unk_1d02 == 0 && st->unk_1d00 != 0) {
        if (dk_engine_quit_requested())
            break;
        if (dk_engine_frame_cap_reached())
            break;
        dk_input_pump(st);
        dk_eng_FUN_13ad_10f5(st);
        dk_eng_FUN_1e21_0002(st);
        dk_eng_FUN_22db_14e9(st);
        dk_eng_FUN_13ad_1180(st);
        drak_sound_tick();
        /* No present here: original presents only in 14e9, before
         * 1180, so displayed frame lags dispatch by one iteration
         * (dispatch model). */
        note_frame_completed(0);
    }
    st->unk_6776 = 0;
    st->unk_6984 = 1; /* 1448 epilogue restores 6984 = 1 (the
                       * prologue's 0 applies only DURING the
                       * zone-entry loop); see the resume_init
                       * comment below. */
    dk_eng_FUN_13ad_13d8(st);
    dk_eng_FUN_13ad_048d(st, 2);
}

/* 13ad:14d9 -- post-load initialisation, then the top-level loop.
 * The four portrait buffers are 0x2FDA bytes each (the 2c84:0008
 * call passes DX:AX = 0x0000:0x2FDA as the size -- disassembly of
 * 13ad:14d9 at 0x14fe8-0x14fef).  Their DGROUP farptr
 * slots (portrait_dest_ptr) now point into the registered blob
 * (alloc_portrait_buffers); they were {0, 0}, which is why no
 * portrait face ever drew. */
void dk_eng_FUN_13ad_14d9(dk_engine_state_t *st)
{
    if (!st)
        return;
    st->unk_6776 = 0;
    dk_eng_FUN_170e_0006(st, 0);
    st->main_loop_flag = 0;
    st->unk_6978 = 0;
    st->unk_6976 = 0x80;
    st->unk_6984 = 1; /* 14d9 sets 6984 = 1 (decompile
                       * FUN_13ad_14d9); the port previously left
                       * it 0. */
    dk_eng_FUN_28a0_0598(st);
    dk_eng_FUN_1f9d_1126(st);
    alloc_portrait_buffers(st);
    dk_eng_FUN_1055_0ff8(st);
}

/* 13ad:16a4 -- the quit handler.  Prints the exit text (the 60x
 * and 12x newline loops scroll the text screen), the mode message
 * (1 = wrong code, 2 = bad checksum, 3 = not enough memory,
 * 4 = bad file), waits briefly, then the exit cleanup
 * (2e52:000c) and sets the quit flag -- the executable performs
 * drak_platform_shutdown() and returns from main.  The DOS exit
 * calls (2b27:0193, 2e4a:0036) and the AdLib driver's exit
 * (sound_driver_wrappers) are platform-owned no-ops here. */
void dk_eng_FUN_13ad_16a4(dk_engine_state_t *st, int mode)
{
    int i;
    if (!st)
        return;
    dk_eng_FUN_2a9f_0047(st, (int)st->unk_697c);
    st->file_callback_ptr.offset = 0;
    st->file_callback_ptr.segment = 0;
    st->isr_chain_flag = 1;
    /* 2aac:00fd (MA) / 2b83:0016 (MB) both stop the music. */
    dk_sound_stop_music(st);
    dk_set_overlay_mode(0x40);
    dk_eng_FUN_22db_14e7(st);
    dk_eng_FUN_2ac6_03ea(st);
    dos_exit_shim();
    for (i = 0; i < 60; i++)
        dk_eng_FUN_2f15_000d(
            st, (const char *)dk_eng_dgroup_ptr_c(st, 0x7A7), 0, 0);
    if (mode == 1)
        dk_eng_FUN_13ad_1675(st, 0x7A9, DK_DGROUP_SEG);
    else if (mode == 2)
        dk_eng_FUN_13ad_1675(st, 0x7C0, DK_DGROUP_SEG);
    else if (mode == 3)
        dk_eng_FUN_13ad_1675(st, 0x7D7, DK_DGROUP_SEG);
    else if (mode == 4)
        dk_eng_FUN_13ad_1675(st, 0x7EE, DK_DGROUP_SEG);
    for (i = 0; i < 12; i++)
        dk_eng_FUN_2f15_000d(
            st, (const char *)dk_eng_dgroup_ptr_c(st, 0x805), 0, 0);
    if (mode != 0)
        drak_sleep_ms(50); /* the original's busy-wait loop */
    dk_eng_FUN_2e52_000c(st, 0);
    dk_engine_request_quit();
}

/* 13ad:17ea -- sound-driver detection.  The original checks the
 * interrupt vector at 0x03C0 and calls 2fcf:000b; the port always
 * has the emulated OPL2, so this returns 1 (AdLib) unless the
 * speaker was forced (--speaker). */
uint16_t dk_eng_FUN_13ad_17ea(dk_engine_state_t *st)
{
    (void)st;
    return (uint16_t)(g_force_speaker ? 0 : 1);
}

/* 13ad:182f -- engine main.  The platform is already initialised
 * by the executable; the DOS-init calls (2a9f/2e4a/2b27/2ac6) are
 * no-ops here and the DGROUP image values stand for the fields
 * they would have set (unk_697c, unk_674e, unk_0582).  The DRK
 * file (drk_file_open) is read with the helpers' drk file API:
 * byte 0 = the video-card value, byte 1 = the intro flag
 * (file_read_buf[0]), bytes 2-3 = the shop flag (unk_6d94). */
void dk_eng_FUN_13ad_182f(dk_engine_state_t *st)
{
    int handle;
    uint8_t card = 0;
    uint8_t shop = 0;
    int local_4;
    dk_farptr_t intro_fp;
    size_t intro_len = 0;
    int i;
    if (!st)
        return;
    g_frame_st = st;
    dk_eng_screens_attach_state(st);
    dk_eng_overlay_attach_state(st); /* pointer present */ /* See resume_init */
    dos_init_shim();
    dos_drive_init(st);
    copyprotect_gate(st);
    handle = dk_eng_drk_file_open(st, g_game_dir);
    /* Handles are 1..8; 0 means no drk file opened (
     * this tested >= 0, so the failure case fell through to
     * reads on handle 0 -- harmless only because they no-op). */
    if (handle > 0) {
        (void)dk_eng_drk_file_read(handle, &card, 1);
        (void)dk_eng_drk_file_read(handle, &st->file_read_buf[0], 1);
        (void)dk_eng_drk_file_read(handle, &shop, 1);
        (void)dk_eng_drk_file_read(handle, &shop, 1);
        dk_eng_drk_file_close(handle);
    }
    st->shop_flag_byte = shop;
    st->unk_6980 = card;
    /* 5 = VGA: the VGA filename table (0x1A30); anything else
     * takes the other table (0x1A9C).  The launcher pins VGA. */
    if (st->unk_6980 == 5) {
        st->filename_table_ptr.offset = 0x1A30;
        st->filename_table_ptr.segment = DK_DGROUP_SEG;
    } else {
        st->filename_table_ptr.offset = 0x1A9C;
        st->filename_table_ptr.segment = DK_DGROUP_SEG;
    }
    st->file_callback_ptr.offset = 0x1548;
    st->file_callback_ptr.segment = 0x13AD;
    dk_eng_FUN_13ad_00d1(st, 1);
    st->zone_id = 0x0F;
    if (dk_eng_FUN_13ad_17ea(st) == 1) {
        st->sound_mode = 0x4D41;
        local_4 = 2;
    } else {
        st->sound_mode = 0x4D42;
        local_4 = 0;
    }
    sound_init_for_mode(st);
    /* The driver workspace (2c84:0008 0x1C20 / 0x80C into unk_7056)
     * is platform-owned in the port; the slot stays {0, 0}. */
    st->unk_7056.offset = 0;
    st->unk_7056.segment = 0;
    /* DS:0x3DE0 (inside the reserved unk_3640 region): set to 1
     * by 182f; no named field exists, so the dg accessor is used. */
    dg_set_u8(st, 0x3DE0, 1);
    st->isr_chain_flag = 0;
    /* The save-marshal buffer is the module static g_save_buf. */
    load_font_file(st, (dk_farptr_t){ 0x080C, DK_DGROUP_SEG });
    dk_sound_load_bank(st, g_game_dir, DK_FILE_INTRO, local_4);
    if (st->sound_mode == 0x4D41) {
        size_t sfx_len = 0;
        if (st->unk_1b0a == 0)
            /* Platform order is (mask, value, cmd); the
             * original wrapper order was (value, mask, cmd).
             * The reversed call silenced channels
             * 0-6 of the intro bank. */
            (void)drak_sound_music_cmd(0, st->unk_1b0e, 0x2000);
        /* Music chunk 4 of intro.6c1 (the SFX data, 2aac:0152):
         * hand it to the driver (AH=08).  This handoff
         * was missing, so every song/SFX was silent in AdLib
         * mode in the real game flow.  The platform copies the
         * data; g_music_chunk is kept as the DGROUP-slot buffer
         * stand-in, as before. */
        free(g_music_chunk);
        g_music_chunk = load_table_chunk(st, DK_FILE_INTRO, 4,
                                         &sfx_len);
        if (g_music_chunk)
            (void)drak_sound_load_sfx_data(g_music_chunk, sfx_len);
        st->unk_6782.offset = 0;
        st->unk_6782.segment = 0;
    }
    if (st->file_read_buf[0] == 1) {
        free(g_intro_chunk);
        g_intro_chunk = load_table_chunk(st, DK_FILE_GARDEVGA, 5,
                                         &intro_len);
        intro_fp.offset = 0;
        intro_fp.segment = 0;
        if (g_intro_chunk)
            intro_fp = dk_eng_renderer_register_blob(g_intro_chunk,
                                                     intro_len);
        dk_eng_FUN_2ca0_0190(0, 0, 199, st->frame_buffer_ptr,
                             intro_fp);
        /* 2998:02de palette fade: the port installs the palette
         * from the DGROUP 0x54F2 scratch region directly. */
        dk_eng_FUN_2b66_015f(st->unk_54f2, 0, 256);
        if (g_intro_chunk) {
            dk_eng_renderer_unregister_blob(intro_fp);
            free(g_intro_chunk);
            g_intro_chunk = NULL;
        }
        dk_sound_stub_0585(0x0C, 0);
        dk_eng_FUN_1e21_001a(st, 0x10, 0);
        /* The 500-frame intro wait: a key or click skips it
         * (unk_3544 = 1); F9 toggles the mute instead. */
        for (i = 0; i < 500; i++) {
            dk_input_pump(st);
            if (dk_engine_quit_requested() ||
                dk_engine_frame_cap_reached())
                break; /* window close ends the intro wait */
            wait_retrace();
            if (st->pointer_state.last_scancode != 0 ||
                st->pointer_state.buttons_b != 0) {
                if (st->pointer_state.last_scancode == 0x43)
                    dk_eng_FUN_13ad_1137();
                else {
                    st->unk_3544 = 1;
                    break;
                }
            }
        }
        dk_sound_stub_0585(0x1B, 0);
        dk_eng_FUN_1e21_00ca(st, 0x10, 0);
    }
    if (dk_engine_quit_requested() || dk_engine_frame_cap_reached())
        return; /* closed during the intro: never enter the game */
    dk_eng_FUN_1055_0ee5(st);
    dk_eng_FUN_29f7_082c(st);
    dk_sound_stub_0585(0x1B, 0);
    dk_eng_FUN_1e21_139c(st, g_game_dir);
    if (dk_engine_quit_requested() || dk_engine_frame_cap_reached())
        return; /* closed during the scroll/code-entry wait */
    dk_eng_FUN_11dc_073f(st, 0);
    dk_eng_FUN_11dc_07ac(st);
    dk_eng_FUN_13ad_14d9(st);
    dk_eng_FUN_13ad_16a4(st, 0);
}

/* ------------------------------------------------------------------ */
/* Segment 22db: the two 1-byte `retf` no-op stubs.                    */
/* ------------------------------------------------------------------ */

/* 22db:14e7 -- called by the quit handler; empty. */
void dk_eng_FUN_22db_14e7(dk_engine_state_t *st)
{
    (void)st;
}

/* 22db:14e8 -- called by the interior loop; empty. */
void dk_eng_FUN_22db_14e8(dk_engine_state_t *st)
{
    (void)st;
}

/* ------------------------------------------------------------------ */
/* Segment 2e52: the sound-handler queue.                              */
/* ------------------------------------------------------------------ */

/* 2e52:000c -- sound-queue drain + exit cleanup.  In the port the
 * sound queue lives in the platform layer, so this is a no-op; the
 * executable performs the real shutdown after the quit flag. */
void dk_eng_FUN_2e52_000c(dk_engine_state_t *st, int code)
{
    (void)st;
    (void)code;
}

/* 2e52:003f -- enqueue a sound handler (off, seg) in the
 * 32-entry queue at DS:0x7062.  Returns false (0) when queued,
 * true (1) when the queue is full.  DORMANT: nothing in the port
 * drains this queue; the platform sound layer has its own. */
bool dk_eng_FUN_2e52_003f(dk_engine_state_t *st, uint16_t off,
                          uint16_t seg)
{
    if (!st)
        return true;
    if (st->sound_queue_count >= 0x20)
        return true;
    st->sound_handler_queue[st->sound_queue_count].offset = off;
    st->sound_handler_queue[st->sound_queue_count].segment = seg;
    st->sound_queue_count++;
    return false;
}

/* ------------------------------------------------------------------ */
/* Segment 1055: main-module functions (FUN_1055_*).                   */
/*                                                                     */
/* The 1055 segment holds the main loop, the zone/view setup, the      */
/* palette animation, the death screen and the credits sequence.       */
/* See NOTES.md §3 for the per-function notes.                         */
/* ------------------------------------------------------------------ */

/* 1055 buffers.  The far-heap allocator (2c84:0008/0065) is real
 * (calloc + blob registration / unregister + free, in
 * main_stubs/), but main keeps
 * its heap buffers as module storage and registers them in the
 * renderer's blob registry so the farptrs it stores resolve.  The
 * view block (0x818 bytes) is world-owned: reach it through
 * dk_eng_view_buffers(), never through a farptr slot. */
static uint8_t g_decode_buf[0xFFDC];   /* 0979: 4fae decode output */
static uint8_t *g_chunk_4fd6;          /* 04dd: game_vga chunk (param*2+3) */
static size_t g_chunk_4fd6_len;
static uint8_t *g_chunk_4fd2;          /* 04dd: game_vga chunk (param*2+4) */
static size_t g_chunk_4fd2_len;
static dk_farptr_t g_decode_blob;      /* registered blob for g_decode_buf */
static dk_farptr_t g_chunk_4fd6_blob;
static dk_farptr_t g_chunk_4fd2_blob;
static uint8_t *g_exte_buf;            /* 0a5b: exte_vga decoded file */
static size_t g_exte_len;
static dk_farptr_t g_exte_blob;
static dk_farptr_t g_spr_4fe6;         /* 0a5b: exte table entries 0..3 */
static dk_farptr_t g_spr_4fda;
static dk_farptr_t g_spr_4ff2;
static dk_farptr_t g_spr_4fea;
static size_t g_shape_4fb2_off;        /* 0a5b: shape-data offsets */
static size_t g_shape_4fee_off;
static size_t g_shape_53e2_off;
static size_t g_shape_53c8_off;
static uint8_t g_6766_buf[64000];      /* 12b9: 6766 framebuffer backup */
static dk_farptr_t g_6766_blob;
static uint8_t g_credits_buf[4000];    /* 12b9: credits text (0.7xt) */
static dk_farptr_t g_credits_blob;
static uint8_t g_font_copy_buf[700];   /* 12b9: font copy for 2e33:00df */
static uint8_t *g_mons_bufs[4];        /* 12b9: mons_vga chunks 42..45 */
static dk_farptr_t g_mons_chunks[4];
static uint8_t *g_chunk4_buf;          /* 12b9: gardevga chunk 4 */
static dk_farptr_t g_chunk4_blob;

/* Read a u16 from a byte buffer (host order; the 0a5b tables are
 * byte-swapped into host order by 298a:0098 before use). */
static uint16_t read_u16(const uint8_t *p)
{
    uint16_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

/* Resolve a farptr the way screens' dk_scr_resolve_buf does:
 * segment 0xA000 is the framebuffer, a registered blob resolves
 * through the blob registry (base + offset), anything else is a
 * DGROUP farptr. */
static uint8_t *resolve_buf_len(dk_engine_state_t *st, dk_farptr_t fp,
                                size_t *out_len)
{
    const uint8_t *base;
    *out_len = 0;
    if (fp.segment == 0xA000u) {
        /* VGA: target plus offset, bounded (see renderer). */
        size_t target_len = dk_eng_renderer_target_len();
        if ((size_t)fp.offset >= target_len)
            return NULL;
        *out_len = target_len - fp.offset;
        return dk_eng_renderer_target() + fp.offset;
    }
    base = dk_eng_renderer_registered_blob(fp);
    if (base != NULL) {
        /* Offset must lie inside the registered blob. */
        size_t remaining = dk_eng_renderer_blob_remaining(fp);
        if (remaining == 0)
            return NULL;
        *out_len = remaining;
        return (uint8_t *)base + fp.offset;
    }
    {
        uint8_t *p = (uint8_t *)dk_eng_farptr(st, fp);
        if (p != NULL)
            *out_len = sizeof(dk_engine_state_t) - fp.offset;
        return p;
    }
}

static uint8_t *resolve_buf(dk_engine_state_t *st, dk_farptr_t fp)
{
    size_t len;
    return resolve_buf_len(st, fp, &len);
}

/* 2429:000f(n): the original's random(n) -- dk_lcg_rand() % n
 * (n < 1 returns 0). */
static int rand_n(int n)
{
    if (n < 1)
        return 0;
    return (int)(dk_lcg_rand() % (uint32_t)n);
}

/* 2998:0216 -- linear interpolation.  The main_stubs entry returns
 * 0, which would teleport the party to (0,0) in the 0875 walk, so
 * main defines the real one (disassembly of 2998:0216: AX =
 * [BP+8]-[BP+6]; AX = AX*[BP+0xA]/[BP+0xC]; AX += [BP+6]).
 * a + (b-a)*c/d in 16-bit signed arithmetic; d == 0 returns a
 * (the original would divide by zero -- never reached: the 0875
 * loop only runs when the step count is nonzero).  The coordinator
 * must delete main_stubs/dk_eng_FUN_2998_0216.c when wiring main
 * in. */
int dk_eng_FUN_2998_0216(int a, int b, int c, int d)
{
    int32_t diff;
    int32_t denom = (int32_t)(int16_t)d;
    if (denom == 0)
        return (int)(int16_t)a;
    diff = (int32_t)(int16_t)((uint16_t)b - (uint16_t)a);
    return (int)(int16_t)a +
           (int)((diff * (int32_t)(int16_t)c) / denom);
}

/* 2998:0234 -- write palette entry `step` of the DGROUP 0x4FF6
 * sky buffer: each 4-bit channel of the packed colours a/b is
 * scaled <<2, interpolated by 0216(step, div), and stored.
 * Disassembly (real 1998:0234, file 0x1C5B4): DS = DGROUP,
 * SI = 0x4FF6 + step*3; channels are (x>>8)&0xF, (x>>4)&0xF,
 * x&0xF in that order; a result > 0xFF is replaced by 0x0F
 * (the DX=0xF mask register), not clamped to 0xFF.  The
 * main_stubs entry for 038a/0316 stays for subsystem tests;
 * this definition wins when main is linked (as with 0216). */
void dk_eng_FUN_2998_0234(dk_engine_state_t *st, int a, int b,
                          int step, int div)
{
    int shift;
    /* The sky buffer holds 64 entries (installed at DAC
     * 128 with count 64); a step outside it wrote into the
     * neighbouring DGROUP fields, wrapping the offset for
     * extreme steps. */
    if (!st || step < 0 || step >= 64)
        return;
    for (shift = 8; shift >= 0; shift -= 4) {
        int v = dk_eng_FUN_2998_0216(((a >> shift) & 0xF) << 2,
                                     ((b >> shift) & 0xF) << 2,
                                     step, div);
        if (v > 0xFF)
            v = 0x0F;
        dg_set_u8(st, (uint16_t)(0x4FF6u + (uint16_t)step * 3u +
                                 (unsigned)(8 - shift) / 4u),
                  (uint8_t)v);
    }
}

/* 2998:0316 -- palette transform.  Disassembly (real 1998:0316,
 * file 0x1C696): far src [BP+6], far dst [BP+0xA], start
 * [BP+0xE], count [BP+0x10], a [BP+0x12], b [BP+0x14],
 * c [BP+0x16]; SI = src + start*3; per colour, 3 bytes, each
 * out = min(0216(a, byte, b, c), 0xFF) (signed compare, low
 * byte stored).  No state struct and no DGROUP tables: the
 * 0216 it calls is the interpolation above (lcall 1998:0216,
 * file 0x1C6BE/0x1C6D6/0x1C6EE).  Count 0 would wrap the
 * original's LOOP to 65536 colours; no caller passes 0, and
 * the port returns instead. */
void dk_eng_FUN_2998_0316(const uint8_t *pal, uint8_t *out, int start,
                          int count, int fade1, int fade2, int fade3)
{
    int i;
    if (!pal || !out || count <= 0 || start < 0 || start > 256 ||
        count > 256)
        return;
    /* Entries past the 256-colour palette do not
     * exist; start + count beyond it read past the source
     * palette (and wrote past a 768-byte destination). */
    if (count > 256 - start)
        count = 256 - start;
    if (count <= 0)
        return;
    pal += start * 3;
    for (i = 0; i < count * 3; i++) {
        int v = dk_eng_FUN_2998_0216(fade1, pal[i], fade2, fade3);
        if (v > 0xFF)
            v = 0xFF;
        out[i] = (uint8_t)v;
    }
}

/* 2998:038a -- interpolate two packed 4-bit colours, returning
 * the packed result.  Disassembly (real 1998:038a, file
 * 0x1C70A): a [BP+6], b [BP+8], step [BP+0xA], div [BP+0xC];
 * per nibble min(0216(a_nib, b_nib, step, div), 0xF), packed
 * (hi<<8) | (mid<<4) | lo.  The old port declaration
 * (st, a, b, c, d, e, f) -> void was wrong; the return value
 * is what 0007/015c feed to 0234. */
int dk_eng_FUN_2998_038a(int a, int b, int step, int div)
{
    int lo = dk_eng_FUN_2998_0216(a & 0xF, b & 0xF, step, div);
    int hi = dk_eng_FUN_2998_0216((a >> 8) & 0xF, (b >> 8) & 0xF,
                                  step, div);
    int mid = dk_eng_FUN_2998_0216((a >> 4) & 0xF, (b >> 4) & 0xF,
                                   step, div);
    if (lo > 0xF)
        lo = 0xF;
    if (hi > 0xF)
        hi = 0xF;
    if (mid > 0xF)
        mid = 0xF;
    return (int)(((uint32_t)(hi & 0xF) << 8) |
                 ((uint32_t)(mid & 0xF) << 4) | (uint32_t)(lo & 0xF));
}

/* 1055:0007 -- palette animation.  FUN_1055_0007.  The 048c
 * counter increments every call; the animation runs on even
 * values.  arc_table[0] is the animation counter (it wraps at
 * 0x3F); indices 1..9 are the zone sequence.  Disassembly
 * (real 0055:0007, file 0x2F57): row = DGROUP 0x41E +
 * (arc0/8)*8; c0 = 038a(row[0], row[2], arc0%8, 8),
 * c1 = 038a(row[1], row[3], arc0%8, 8); 0234(c0, c1, i, 0x3F)
 * for i in 0..63 fills DGROUP 0x4FF6, installed at DAC 128. */
void dk_eng_FUN_1055_0007(dk_engine_state_t *st)
{
    uint16_t counter;
    int arc0, iVar4, i, c0, c1;
    if (!st)
        return;
    counter = dg_u16(st, 0x048C);
    dg_set_u16(st, 0x048C, (uint16_t)(counter + 1));
    if (((uint16_t)(counter + 1) & 1u) != 0)
        return;
    arc0 = (int)(st->arc_table[0] & 0x3Fu);
    iVar4 = (arc0 / 8) * 8;
    c0 = dk_eng_FUN_2998_038a((int)dg_u16(st, (uint16_t)(iVar4 + 0x41E)),
                              (int)dg_u16(st, (uint16_t)(iVar4 + 0x422)),
                              arc0 % 8, 8);
    c1 = dk_eng_FUN_2998_038a((int)dg_u16(st, (uint16_t)(iVar4 + 0x420)),
                              (int)dg_u16(st, (uint16_t)(iVar4 + 0x424)),
                              arc0 % 8, 8);
    st->arc_table[0] = (uint16_t)(arc0 + 1 > 0x3F ? 0 : arc0 + 1);
    for (i = 0; i < 0x40; i++)
        dk_eng_FUN_2998_0234(st, c0, c1, i, 0x3F);
    wait_retrace();
    dk_eng_FUN_2b66_015f((const uint8_t *)dk_eng_dgroup_ptr(st, 0x4FF6),
                         0x80, 0x40);
}

/* 1055:00fe -- palette fade/install.  FUN_1055_00fe.
 * Disassembly (real 0055:00fe, file 0x304E): local[0x18A];
 * 0316(src = DGROUP 0x50B9 = sprintf_buf, dst = local,
 * start 0, count 0x80, a 0, b = fade [BP+6], c 0x11), i.e.
 * each of the first 128 colours scaled by fade/17; then
 * local[45..47] = DGROUP 0x5056..0x5058 (entry 15 verbatim;
 * 0x5056 = 0x4FF6 + 32*3, i.e. sky-gradient entry 32, so entry
 * 15 tracks the sky midpoint -- confirmed against DOSBox
 * palettes at fade 15 and 14), wait retrace,
 * install 128 entries from local at DAC 0.
 * Entries 128..255 are NOT touched here: 128..191 come from
 * 0007/015c (DGROUP 0x4FF6) and 192..255 from the last full
 * install (0f53).  Callers pass fade 0x0E (1202/12b9), 0x0F
 * (character screen) or clamp(zone+best, 0, 0x11) (1564:000c). */
void dk_eng_FUN_1055_00fe(dk_engine_state_t *st, int fade)
{
    uint8_t local[0x18A];
    if (!st)
        return;
    dk_eng_FUN_2998_0316(st->sprintf_buf, local, 0, 0x80, 0, fade,
                         0x11);
    local[45] = dg_u8(st, 0x5056);
    local[46] = dg_u8(st, 0x5057);
    local[47] = dg_u8(st, 0x5058);
    wait_retrace();
    dk_eng_FUN_2b66_015f(local, 0, 0x80);
}

/* 1055:015c -- clock tick + palette animation.  FUN_1055_015c.
 * clock_1 = save_globals.clock_a (DS:0x02FA), clock_2 =
 * save_globals.clock_tick (0x02FC), view_mode = i16 at 0x0300.
 * The u32 at clock_1*8+0x3D2 is the clock-2 limit for this hour;
 * when clock_2 passes it, clock_1 advances (wrapping past 8)
 * and, when unk_6984 == 1, zone_id = arc_table[clock_1+1].
 * The view-mode transitions set the sun/moon position (0302,
 * 0304, 0306) and the 02e2 flag.  The second 038a call is missing
 * its last two arguments in the decompile; the first call's
 * (iVar5+0x3DA, segment) are used. */
void dk_eng_FUN_1055_015c(dk_engine_state_t *st)
{
    int clock_1, clock_2, view_mode, i, idx, c0, c1;
    uint16_t uVar1;
    uint16_t uVar4, uVar2;
    if (!st)
        return;
    clock_1 = (int)st->save_globals.clock_a;
    clock_2 = (int)st->save_globals.clock_tick;
    view_mode = (int)dg_i16(st, 0x0300);
    /*  (G1): clock_a is 0..8 in play, but it is a u16,
     * so a corrupt save can make idx = clock_1*8 wrap the u16
     * DGROUP offset and read outside the state struct (ASan
     * SEGV; the original's flat DGROUP read cannot fault). The
     * original's own advance step below wraps clock_1 > 8 to 0,
     * so normalize the table-read index the same way; the raw
     * clock_1 still drives the advance/view-mode logic and the
     * write-back at the end of this function. */
    idx = (clock_1 > 8 ? 0 : clock_1) * 8;
    uVar4 = dg_u16(st, (uint16_t)(idx + 0x3D0));
    /* Fix: the original reads the clock limit as a u16
     * at row+4 (file 0x30e7, cmp at 0x3187); row+6 is a 0xFFFF
     * sentinel. Reading a u32 made the limit ~0xFFFF0040, so
     * clock_a never advanced and night never arrived. */
    uVar1 = dg_u16(st, (uint16_t)(idx + 0x3D2));
    uVar2 = dg_u16(st, (uint16_t)(idx + 0x3D8));
    /* Disassembly (real 0055:015c, file 0x30AC): row = DGROUP
     * 0x3CE + clock_1*8; c0 = 038a(row[0], row[4], clock_2,
     * row[2]) and c1 = 038a(row[1], row[5], clock_2, row[2]),
     * where row[2] is the u16 limit at idx+0x3D2 (uVar1);
     * then 0234(c0, c1, i, 0x3F) fills DGROUP 0x4FF6. */
    c0 = dk_eng_FUN_2998_038a((int)dg_u16(st, (uint16_t)(idx + 0x3CE)),
                              (int)dg_u16(st, (uint16_t)(idx + 0x3D6)),
                              clock_2, (int)uVar1);
    c1 = dk_eng_FUN_2998_038a((int)uVar4, (int)uVar2, clock_2,
                              (int)(uint16_t)uVar1);
    for (i = 0; i < 0x40; i++)
        dk_eng_FUN_2998_0234(st, c0, c1, i, 0x3F);
    wait_retrace();
    dk_eng_FUN_2b66_015f((const uint8_t *)dk_eng_dgroup_ptr(st, 0x4FF6),
                         0x80, 0x40);
    dk_eng_FUN_1564_000c(st);
    clock_2 = clock_2 + 1;
    if ((int)uVar1 < clock_2) {
        clock_1 = clock_1 + 1;
        clock_2 = 0;
        if (8 < clock_1)
            clock_1 = 0;
        if (st->unk_6984 == 1)
            st->zone_id = (uint8_t)(st->arc_table[clock_1 + 1] & 0xFFu);
    }
    if (clock_1 == 1 && view_mode == 0) {
        view_mode = -1;
        dg_set_u16(st, 0x0302, 0x1B8);
        st->save_globals.unk_304 = 2;
        st->save_globals.unk_306 = 6;
        st->save_globals.unk_e2 = (uint16_t)qol_settings_current()->difficulty.night_encounters_per_day; /* QoL default 2/day */
    }
    if (clock_1 == 6 && view_mode == 2) {
        view_mode = 1;
        dg_set_u16(st, 0x0302, (uint16_t)(-0x1E0));
        st->save_globals.unk_304 = 0x50;
        st->save_globals.unk_306 = 6;
    }
    if (clock_1 == 3 && view_mode == 0) {
        view_mode = 2;
        dg_set_u16(st, 0x0302, 0);
        st->save_globals.unk_304 = 0x32;
        st->save_globals.unk_306 = 7;
    }
    if (view_mode == -1) {
        st->save_globals.unk_304 = (uint16_t)(st->save_globals.unk_304 + 1);
        dg_set_u16(st, 0x0302, (uint16_t)(dg_i16(st, 0x0302) + 1));
        if (0x52 < st->save_globals.unk_304)
            view_mode = 0;
    }
    if (view_mode == 1) {
        st->save_globals.unk_304 = (uint16_t)(st->save_globals.unk_304 - 1);
        dg_set_u16(st, 0x0302, (uint16_t)(dg_i16(st, 0x0302) + 1));
        if (st->save_globals.unk_304 < 2)
            view_mode = 0;
    }
    st->save_globals.clock_a = (uint16_t)clock_1;
    st->save_globals.clock_tick = (uint16_t)clock_2;
    dg_set_u16(st, 0x0300, (uint16_t)view_mode);
}

/* 1055:031a -- sun/moon blit.  FUN_1055_031a.  When a view mode
 * is active, the sun/moon sprite (exte table entry 0, installed
 * by 0a5b) is blitted at (iVar1, DAT_0304) with a clip window
 * around it, then the clip is restored to the full view
 * (y 3..0x82).  The decompile's first 017d call has a third
 * argument (iVar1) that also appears as the next call's x -- a
 * Ghidra duplication; the port form takes (y0, y1), so the call
 * is (3, 0x42). */
void dk_eng_FUN_1055_031a(dk_engine_state_t *st)
{
    int iVar1;
    if (!st)
        return;
    if (dg_i16(st, 0x0300) != 0) {
        iVar1 = (int)dg_i16(st, 0x0302) +
                (int)st->save_globals.heading * -8 +
                (int)dg_u16(st, 0x02DA);
        if ((int)dg_u16(st, 0x02D6) - 0x20 < iVar1 && iVar1 < 0x13F) {
            dk_eng_FUN_2ca0_017d(3, 0x42);
            dk_eng_FUN_2ca0_0190((int)st->save_globals.unk_306, iVar1,
                                 (int)st->save_globals.unk_304,
                                 st->frame_buffer_ptr, g_spr_4fe6);
            dk_eng_FUN_2ca0_017d(3, 0x82);
        }
    }
}

/* 1055:0395 -- per-frame tick.  FUN_1055_0395.  The 0x02FE counter
 * increments every call; its low nibble selects the tick: 0 ->
 * 015c (clock/palette), 1 -> 11dc:03e2, 2 -> the copy-protection
 * counter (dead code on the Steam build) plus 11dc:1825 when the
 * 030a bit 0x10 is clear, 3 -> 11dc:0313.  When 02fe % 0x32 == 0
 * the music restart check runs.  The 11dc calls return void in
 * the port (the decompile's assignments of their returns to
 * uVar2 are Ghidra artifacts), so uVar2 is the 02fe-derived
 * value throughout; the original's uVar2 is uninitialised on
 * some paths, the port initialises it to 0. */
uint16_t dk_eng_FUN_1055_0395(dk_engine_state_t *st)
{
    uint16_t uVar1, uVar2 = 0;
    uint16_t counter;
    if (!st)
        return 0;
    counter = dg_u16(st, 0x02FE);
    uVar1 = (uint16_t)(counter & 0xFu);
    dg_set_u16(st, 0x02FE, (uint16_t)(counter + 1));
    if (uVar1 == 0)
        dk_eng_FUN_1055_015c(st);
    if (uVar1 == 1)
        dk_eng_FUN_11dc_03e2(st);
    uVar2 = (uint16_t)(dg_u16(st, 0x02FE) / 0x32u);
    if (dg_u16(st, 0x02FE) % 0x32u == 0)
        dk_sound_music_check_restart(st, g_game_dir);
    if (uVar1 == 2)
        copyprotect_gate(st);
    if ((dg_u16(st, 0x030A) & 0x10u) == 0) {
        if (uVar1 == 2)
            dk_eng_FUN_11dc_1825(st);
        if (uVar1 == 3)
            dk_eng_FUN_11dc_0313(st);
        uVar2 = (uint16_t)(dg_u16(st, 0x02FE) & 0xFFu);
        if (uVar2 == 5)
            dk_eng_FUN_11dc_05d3(st);
    }
    return uVar2;
}

/* 1055:040b -- scene-frame decode.  FUN_1055_040b.  
 * rewrite (2026-11-28): the output is a sprite blob — a 16-entry
 * u32 offset table (bytes 0..63), then 15 decoded frames at
 * variable offsets starting at out+64.  Per frame f: table[f] =
 * (frame start - blob base) + 6 (the +6 is the 1000:0396 farptr
 * add before the 1000:0532 linear-difference call).  table[15]
 * (at out+60) = the flat 32-bit difference from the blob base to
 * the source sprite's entry in the 4fd6 chunk ((data + entry) -
 * base, entry the u32 at data + zone*4; the disassembly reads
 * only the low word and subtracts offsets only), so mode 15
 * blits the original full-detail chunk sprite while modes 0..14
 * blit the decimated frames.  The blitter recovers the header
 * with base + (int32_t)e - 2, which lands on the header at
 * data + entry - 2 ([u16 flags][u8 width blocks][u8 height]) --
 * the -2 belongs to the blitter, not to this table entry: an
 * earlier revision stored (data + entry - 2) - base here, which
 * made the blitter land 2 bytes early (header bytes 0, 0) and
 * reject every genuine mode-15 blit.
 * Each frame is decoded by 2d3d:01bc, which returns the number of
 * bytes written (its DX:AX next-out pointer as a byte count);
 * the decode pointer advances by that return, NOT by a fixed
 * 64-byte slot (frames can exceed 64 bytes).  Returns the next
 * free position after the last frame (the 04dd loop and the
 * combat caller advance by it).  The table entries are written
 * with memcpy (the blob need not be 4-byte aligned). */
uint8_t *dk_eng_FUN_1055_040b(dk_engine_state_t *st, int zone,
                              const uint8_t *data, size_t data_len,
                              uint8_t *out, size_t out_len)
{
    uint8_t *base;
    uint8_t *p;
    int frame;
    (void)st;
    if (!data || !out)
        return out;
    base = out;
    /* The caller supplies the real input/output
     * lengths (04dd: the 4fd6 chunk length and the decode
     * buffer's remaining space; combat 07eb: the monster-heap
     * blob's remaining lengths).  The old form assumed 64 KiB
     * for both, so a truncated/corrupt chunk was read past its
     * allocation and a small heap destination was written past
     * its end (ASan-proven). */
    if (out_len < 64)
        return out;
    p = base + 64;
    for (frame = 0; frame < 15; frame++) {
        uint32_t tab = (uint32_t)((size_t)(p - base) + 6u);
        unsigned w;
        memcpy(base + frame * 4, &tab, sizeof(tab));
        w = dk_eng_FUN_2d3d_01bc(zone, frame, data, data_len, p,
                                 out_len - (size_t)(p - base));
        p += w;
    }
    /* table[15]: the flat difference from the blob base to the
     * source sprite's entry in the chunk: (data + entry) - base,
     * where entry is the u32 at data + zone*4.  The sprite header
     * sits at data + entry - 2; the blitter's own -2 in
     * base + (int32_t)e - 2 lands on it.  (the -2 was
     * wrongly applied here before, so the blitter landed 2 bytes
     * early and rejected every genuine mode-15 blit.)  Stored as
     * a 32-bit two's-complement difference.  Under ASan the heap
     * sits ~3 TB from the static decode buffer, so the true
     * difference does not fit in int32 and truncates -- a genuine
     * mode-15 blit is then rejected (sprite skipped); no port
     * call site indexes table[15] today, so this is a known
     * ASan-layout limitation, not a plain-build behaviour
     * change. */
    {
        uint32_t entry = 0;
        uint32_t tab15 = 0;
        if (zone >= 0 && ((size_t)zone + 1) * 4 <= data_len) {
            entry = (uint32_t)data[zone * 4] |
                    ((uint32_t)data[zone * 4 + 1] << 8) |
                    ((uint32_t)data[zone * 4 + 2] << 16) |
                    ((uint32_t)data[zone * 4 + 3] << 24);
        }
        /* Only point table[15] at a header that lies inside the
         * input (header bytes entry-2..entry+1); a corrupt entry
         * past the chunk end (or near 2^32, where forming
         * data + entry is itself UB) leaves tab15 = 0 and the
         * blitter rejects the sprite. */
        if (entry >= 2 && (uint64_t)entry + 2 <= (uint64_t)data_len) {
            const uint8_t *src = data + entry;
            tab15 = (uint32_t)(int32_t)((intptr_t)src -
                                        (intptr_t)base);
        }
        memcpy(base + 15 * 4, &tab15, sizeof(tab15));
    }
    return p;
}

/* 1055:04dd -- load the zone's scene chunks.  FUN_1055_04dd.
 * Loads game_vga chunks (zone*2+3) into 4fd6 and (zone*2+4)
 * into 4fd2, plays the area music, zeroes 4fbc/4fba, then decodes
 * 8 scene frames (040b) into the 4fae buffer, storing each
 * frame's start farptr into the view block's out table (the 4fb6
 * slot).  The 2951:01f6 chunk loader is real
 * (renderer_chunk_loader.c); these loads are done here with
 * load_table_chunk for ownership. (comment fix.) */
void dk_eng_FUN_1055_04dd(dk_engine_state_t *st, uint8_t zone_var)
{
    uint8_t *out;
    dk_view_buffers_t vb;
    int i;
    if (!st)
        return;
    dk_eng_FUN_13ad_048d(st, 1);
    /* Unregister the previous chunks before freeing them:
     * re-registering without this leaked 2 of the 16 blob
     * registry slots per zone load and left dangling bases
     * pointing at freed memory (robustness). */
    if (g_chunk_4fd6_blob.segment != 0)
        dk_eng_renderer_unregister_blob(g_chunk_4fd6_blob);
    g_chunk_4fd6_blob = (dk_farptr_t){ 0, 0 };
    if (g_chunk_4fd2_blob.segment != 0)
        dk_eng_renderer_unregister_blob(g_chunk_4fd2_blob);
    g_chunk_4fd2_blob = (dk_farptr_t){ 0, 0 };
    free(g_chunk_4fd6);
    g_chunk_4fd6 = NULL;
    g_chunk_4fd6 = load_table_chunk(st, DK_FILE_GAME_VGA,
                                    (int)zone_var * 2 + 3,
                                    &g_chunk_4fd6_len);
    free(g_chunk_4fd2);
    g_chunk_4fd2 = NULL;
    g_chunk_4fd2 = load_table_chunk(st, DK_FILE_GAME_VGA,
                                    (int)zone_var * 2 + 4,
                                    &g_chunk_4fd2_len);
    if (g_chunk_4fd6)
        g_chunk_4fd6_blob =
            dk_eng_renderer_register_blob(g_chunk_4fd6, g_chunk_4fd6_len);
    if (g_chunk_4fd2)
        g_chunk_4fd2_blob =
            dk_eng_renderer_register_blob(g_chunk_4fd2, g_chunk_4fd2_len);
    /* Fix (2026-11-28): publish the chunk farptrs the
     * draw path reads — 039e takes the 4fd6 chunk from DGROUP
     * 0x4FD6/0x4FD8 and 0531 takes the 4fd2 chunk from DGROUP
     * 0x4FD2/0x4FD4.  The port loaded the chunks but never stored
     * their farptrs, so both readers saw {0,0}. */
    st->unk_4fd6 = g_chunk_4fd6_blob;
    st->unk_4fd2 = g_chunk_4fd2_blob.offset;
    st->unk_4fd4 = g_chunk_4fd2_blob.segment;
    dk_sound_play_area(st, g_game_dir, (int)zone_var);
    st->unk_4fbc = 0;
    st->unk_4fba = 0;
    out = g_decode_buf;
    vb = dk_eng_view_buffers();
    for (i = 0; i < 8; i++) {
        dk_farptr_t fp;
        fp.offset = (uint16_t)(g_decode_blob.offset +
                               (uint16_t)(out - g_decode_buf));
        fp.segment = g_decode_blob.segment;
        /* The 4fb6 table is 8 farptrs in the view block's out
         * region (base+0x750), 4 bytes each.  Fix
         * (2026-11-28): the 040b decodes from the 4fd6 chunk
         * (decompile FUN_1055_04dd passes DAT_2fd4_4fd6), NOT
         * the 4fd2 chunk -- the port passed 4fd2, so every 01bc
         * decode returned 0 (the 4fd2 chunk's headers have
         * height 0) and the decoded scene frames were empty,
         * which is why the trees/building/sprites never drew. */
        if (vb.out) {
            memcpy(vb.out + i * 4, &fp.offset, sizeof(uint16_t));
            memcpy(vb.out + i * 4 + 2, &fp.segment, sizeof(uint16_t));
        }
        out = dk_eng_FUN_1055_040b(
            st, i, g_chunk_4fd6,
            g_chunk_4fd6 ? g_chunk_4fd6_len : 0, out,
            (out >= g_decode_buf &&
             out <= g_decode_buf + sizeof(g_decode_buf))
                ? sizeof(g_decode_buf) - (size_t)(out - g_decode_buf)
                : 0);
    }
}

/* 1055:05ad -- zone/area selection from the party position.
 * FUN_1055_05ad.  local_4 = party_y/0x800 clamped to 7;
 * zone_var = local_4/2; 02e6 = table[local_4+0x372]; 02e7 = -1
 * (0xFF); when party_x is outside 0x800..0x37FF, 02e8 = 4 and,
 * when local_4 is not 0 or 7, 02e7 = zone_var; otherwise (x in
 * range) 02e8 = table[local_4+0x37A].  When zone_var changes,
 * flag_e1 is updated and 04dd(zone_var) loads the new area.
 * 02e6/02e7/02e8 are save_globals.unk_e4[2..4]; 02e1 is flag_e1. */
void dk_eng_FUN_1055_05ad(dk_engine_state_t *st)
{
    int local_4;
    uint8_t zone_var;
    if (!st)
        return;
    local_4 = (int)st->save_globals.y / 0x800;
    if (local_4 > 7)
        local_4 = 7;
    if (local_4 < 0)
        local_4 = 0;
    zone_var = (uint8_t)(local_4 / 2);
    st->save_globals.zone = zone_var;
    st->save_globals.unk_e4[2] = dg_u8(st, (uint16_t)(local_4 + 0x372));
    st->save_globals.unk_e4[3] = 0xFF;
    /* Fix (2026-11-28): the else belongs to the x-range
     * test, not to the local_4 test (the decompile's nesting).
     * The old code bound it to the second if, so at the start
     * position (x in range, local_4 = 4) it set unk_e4[3] =
     * zone_var and never set unk_e4[4]; the correct start values
     * are unk_e4[3] = -1 (0xFF) and unk_e4[4] = table[0x37E] = 6. */
    if (st->save_globals.x < 0x800 || st->save_globals.x > 0x37FF) {
        st->save_globals.unk_e4[4] = 4;
        if (local_4 != 0 && local_4 != 7)
            st->save_globals.unk_e4[3] = zone_var;
    } else {
        st->save_globals.unk_e4[4] = dg_u8(st, (uint16_t)(local_4 + 0x37A));
    }
    if (zone_var != st->save_globals.flag_e1) {
        st->save_globals.flag_e1 = zone_var;
        dk_eng_FUN_1055_04dd(st, zone_var);
    }
}

/* 1055:0633 -- view/surroundings scan.  FUN_1055_0633.  For each
 * of the 4 neighbouring tiles (the direction table at 0x332,
 * selected by the byte at 0x352 + (unk_e4[6] & 0x1F)), the shape
 * byte is read from the 4fb2 table at (tile*2), the shape data
 * pointer is 4fee + the u16 offset table at 53e2, and 29f7:02a4
 * fills the view struct (200 bytes apart, from the world-owned
 * view block).  The struct's +0xA0/+0xA2 hold the shape data's
 * (offset, segment) far pointer into the exte buffer (the segment
 * is the exte blob's registered segment; 00aa resolves it).
 * When the shape is 0x14 the tile is a building: the building
 * kind/type/speech come from the tables at 0x456/0x476, and the
 * 030a flags (0x1000, 2, 0x20, 0x200) and the 0320/0322
 * coordinates are set for the first tile.  Ends with 05ad(). */
void dk_eng_FUN_1055_0633(dk_engine_state_t *st)
{
    dk_view_buffers_t vb;
    int local_1a, local_c, iVar8;
    uint8_t cVar1, bVar2;
    int uVar4, uVar5;
    uint16_t flags;
    if (!st || !g_exte_buf)
        return;
    vb = dk_eng_view_buffers();
    uVar4 = (int)st->save_globals.x & 0xFE00;
    uVar5 = (int)st->save_globals.y & 0xFE00;
    iVar8 = uVar4 / 0x200 + uVar5 / 0x10;
    cVar1 = dg_u8(st, (uint16_t)(((int)st->save_globals.unk_e4[6] & 0x1F) + 0x352));
    flags = dg_u16(st, 0x030A);
    dg_set_u16(st, 0x030A, (uint16_t)(flags & 0xEFFFu));
    for (local_1a = 0; local_1a < 4; local_1a++) {
        dk_view_struct_t *vs = &vb.structs[local_1a];
        int local_14 = uVar4, local_12 = uVar5;
        uint8_t uVar6;
        size_t shape_off, shape_need;
        local_c = iVar8;
        bVar2 = dg_u8(st, (uint16_t)((int)cVar1 * 4 + 0x332 + local_1a));
        if ((bVar2 & 1u) != 0) {
            local_c = iVar8 + 1;
            local_14 = uVar4 + 0x200;
        }
        if ((bVar2 & 2u) != 0) {
            local_c = local_c - 1;
            local_14 = local_14 - 0x200;
        }
        if ((bVar2 & 4u) != 0) {
            local_c = local_c + 0x20;
            local_12 = uVar5 + 0x200;
        }
        if ((bVar2 & 8u) != 0) {
            local_c = local_c - 0x20;
            local_12 = local_12 - 0x200;
        }
        uVar6 = 0;
        if (local_c >= 0 && local_c < 0x400 &&
            g_shape_4fb2_off + (size_t)local_c * 2 < g_exte_len)
            uVar6 = g_exte_buf[g_shape_4fb2_off + (size_t)local_c * 2];
        /* A negative tile index would read before the shape
         * table in the original (undefined); the port treats it
         * as "no shape" (shape byte 0). */
        shape_off = g_shape_53e2_off + (size_t)uVar6 * 2 + 2 <=
                            g_exte_len
                        ? g_shape_4fee_off +
                              (size_t)read_u16(g_exte_buf +
                                               g_shape_53e2_off +
                                               (size_t)uVar6 * 2)
                        : g_exte_len;
        /* 02a4 reads the 2 header bytes, then the flag and
         * point arrays at +6+src[0] (plus 3*count more when
         * view-code bit 0x40 is set), with count capped at 32.
         * Validate that whole capped layout against the
         * remaining buffer, and that the offset fits the u16
         * farptr slot below, before calling it; a corrupt
         * shape offset near the end otherwise reads past the
         * exterior buffer. */
        shape_need = 0;
        if (shape_off < g_exte_len && g_exte_len - shape_off >= 2) {
            size_t count = g_exte_buf[shape_off + 1];
            if (count > 32) count = 32;
            shape_need = 6u + g_exte_buf[shape_off] + 3u * count;
            if ((st->save_globals.unk_e4[6] & 0x40u) != 0)
                shape_need += 3u * count;
        }
        if (local_14 < 0 || local_12 < 0 ||
            local_14 > 0x3FFF || local_12 > 0x3FFF ||
            shape_off >= g_exte_len || shape_off > 0xFFFFu ||
            shape_need == 0 ||
            shape_need > g_exte_len - shape_off) {
            vs->unk_a2 = 0;
            vs->unk_a0 = 0;
        } else {
            dk_eng_FUN_29f7_02a4(st, g_exte_buf + shape_off, vs);
            /* Fix (2026-11-28): +0xA0/+0xA2 is a FAR
             * pointer into the exte shape buffer, not an offset
             * plus a "has data" flag — the segment is the exte
             * blob's registered segment (00aa resolves it through
             * the registry). The old code stored 1, which 00aa
             * could never resolve. */
            vs->unk_a2 = g_exte_blob.segment;
            vs->unk_a0 = (uint16_t)(shape_off & 0xFFFFu);
            vs->point_count = dg_u16(st, 0x0318);
            vs->origin_x = (int16_t)local_14;
            vs->origin_y = (int16_t)local_12;
            vs->unk_ac = 0;
            if (uVar6 == 0x14) {
                uint8_t uVar7;
                dg_set_u16(st, 0x030A,
                           (uint16_t)(dg_u16(st, 0x030A) | 0x1000u));
                vs->unk_ac = 1;
                uVar7 = dg_u8(st, (uint16_t)(local_12 / 0x200 + 0x456));
                /* building_kind/speech/type at 0x030C/0x030E/
                 * 0x0310: kind = descriptor low nibble, speech =
                 * descriptor high nibble, type = type-table
                 * [zone*4+kind].  Verified three ways: the
                 * symbol file (building_kind 0x2004C,
                 * building_speech 0x2004E, building_type
                 * 0x20050 with DGROUP base img 0x1FD40),
                 * the QoL docs ("Derivation at 0055:079f:
                 * kind=[desc]&0xF -> [0x30C];
                 * speech=[desc]>>4 -> [0x30E]; [0x310] =
                 * typetable[zone*4+kind]"), and the screens
                 * subsystem, which reads speech from 0x030E
                 * and type from 0x0310 (1119/0ebe).  An
                 * earlier port version wrote the type-table
                 * value to 0x030E and speech to 0x0310, so
                 * 1119 always saw speech 255 for kind-2
                 * zone-2 buildings and its speech branches
                 * could never fire. */
                dg_set_u8(st, 0x030C, (uint8_t)(uVar7 & 0x0Fu));
                dg_set_u8(st, 0x030E, (uint8_t)(uVar7 >> 4));
                dg_set_u8(st, 0x0310,
                          dg_u8(st, (uint16_t)(0x0476u +
                              (uint16_t)st->save_globals.zone * 4u +
                              (uVar7 & 0x0Fu))));
                if (local_1a == 0) {
                    dg_set_u16(st, 0x030A,
                               (uint16_t)(dg_u16(st, 0x030A) | 2u));
                    dg_set_u16(st, 0x0320, (uint16_t)(local_14 + 0x100));
                    dg_set_u16(st, 0x0322, (uint16_t)(local_12 + 0x100));
                }
            } else if (local_1a == 0) {
                dg_set_u16(st, 0x030A,
                           (uint16_t)(dg_u16(st, 0x030A) & 0xFFFDu));
            }
            if (local_1a == 0) {
                if (uVar6 == 0x15) {
                    dg_set_u16(st, 0x030A,
                               (uint16_t)(dg_u16(st, 0x030A) | 0x20u));
                    dg_set_u16(st, 0x0320, (uint16_t)(local_14 + 0xE8));
                    dg_set_u16(st, 0x0322, (uint16_t)(local_12 + 0xC0));
                } else {
                    dg_set_u16(st, 0x030A,
                               (uint16_t)(dg_u16(st, 0x030A) & 0xFFDFu));
                }
                if (uVar6 == 0x20) {
                    dg_set_u16(st, 0x030A,
                               (uint16_t)(dg_u16(st, 0x030A) | 0x200u));
                } else {
                    dg_set_u16(st, 0x030A,
                               (uint16_t)(dg_u16(st, 0x030A) & 0xFDFFu));
                }
            }
        }
    }
    dk_eng_FUN_1055_05ad(st);
}

/* 1055:0875 -- walk to (x, y, heading).  FUN_1055_0875.
 * Interpolates the party position and heading over local_a
 * steps (local_a = (|dx|+|dy|)/40, at least the heading delta),
 * calling the turning handler and drawing the scene each step,
 * and the palette animation when animate is set.  Ends with
 * 0bc5, 030a = 0, 04ba = 0. */
void dk_eng_FUN_1055_0875(dk_engine_state_t *st, int x, int y,
                          int heading, int animate)
{
    int iVar1, iVar2, iVar3, local_a, local_6, local_4;
    int local_8, local_c;
    if (!st)
        return;
    iVar2 = (int)st->save_globals.y;
    iVar1 = (int)st->save_globals.x;
    iVar3 = (int)st->save_globals.heading;
    /* Word deltas, as in the original: an extreme target word
     * cannot overflow the subtraction or run the draw loop for
     * millions of steps.  Live targets are in-range words, so
     * their deltas and step counts are unchanged. */
    local_8 = (int)(int16_t)((uint16_t)y -
                             (uint16_t)st->save_globals.y);
    if (local_8 < 0)
        local_8 = -local_8;
    local_c = (int)(int16_t)((uint16_t)x -
                             (uint16_t)st->save_globals.x);
    if (local_c < 0)
        local_c = -local_c;
    local_a = (local_8 + local_c) / 0x28;
    local_6 = (int)(int16_t)((uint16_t)heading - (uint16_t)iVar3);
    if (local_6 < 0)
        local_6 = -local_6;
    if (local_a < local_6)
        local_a = local_6;
    if (local_a > 0x1000)
        local_a = 0x1000;
    if (local_6 > local_a)
        local_6 = local_a;
    for (local_4 = 1; local_4 <= local_a; local_4++) {
        st->save_globals.x =
            (int16_t)dk_eng_FUN_2998_0216(iVar1, x, local_4, local_a);
        st->save_globals.y =
            (int16_t)dk_eng_FUN_2998_0216(iVar2, y, local_4, local_a);
        if (local_4 <= local_6 && local_6 != 0)
            st->save_globals.heading =
                (uint8_t)dk_eng_FUN_2998_0216(iVar3, heading, local_4,
                                             local_6);
        dk_eng_turning_handler(st);
        dk_eng_scene_draw_and_present(st, 1);
        if (animate != 0)
            dk_eng_FUN_1055_0007(st);
    }
    dk_eng_FUN_1055_0bc5(st);
    dg_set_u16(st, 0x030A, 0);
    st->unk_04ba = 0;
}

/* 1055:0979 -- allocate the view heaps.  FUN_1055_0979.  The
 * three buffers are module storage, registered as blobs
 * (2c84:0008 is a real allocator; module storage is kept for
 * lifetime control --  comment fix).  The
 * 0x818-byte view block is world-owned (dk_eng_view_buffers());
 * its five farptr slots (4fce, 4fbe, 4fe2, 53cc, 4fb6) are set
 * to {0,0} -- the world reaches the block through the accessor,
 * never through these slots.  The 4fd2 slot is NOT a separate
 * allocation in the original (the decompile's
 * "s_shoes + 2 + iVar1" is garbled); the port keeps it as a
 * separate buffer, freed in 0a0b (a documented divergence). */
void dk_eng_FUN_1055_0979(dk_engine_state_t *st)
{
    if (!st)
        return;
    /* Unregister the previous registration first, as the
     * neighbouring loaders do, so repeated setup without the
     * matching teardown stays slot-neutral. */
    if (g_decode_blob.segment != 0)
        dk_eng_renderer_unregister_blob(g_decode_blob);
    g_decode_blob = (dk_farptr_t){ 0, 0 };
    g_decode_blob =
        dk_eng_renderer_register_blob(g_decode_buf, sizeof(g_decode_buf));
    st->unk_4fae = g_decode_blob;
    st->unk_4fb2 = (dk_farptr_t){ 0, 0 };
    st->unk_4fb6 = (dk_farptr_t){ 0, 0 };
    st->unk_4fce = (dk_farptr_t){ 0, 0 };
    st->unk_4fe2 = (dk_farptr_t){ 0, 0 };
    st->unk_4fee = (dk_farptr_t){ 0, 0 };
    st->unk_53c4 = (dk_farptr_t){ 0, 0 };
    st->unk_53cc = (dk_farptr_t){ 0, 0 };
    st->unk_53c8 = (dk_farptr_t){ 0, 0 };
}

/* Clear every slot that points into the exte buffer
 * (sprite farptrs + the world module's shape-data pointers).
 * 0a5b frees the previous buffer before loading its replacement
 * and 0a0b frees it outright; without this, a failed reload left
 * the world shape data pointing into freed memory. */
static void clear_exte_slots(dk_engine_state_t *st)
{
    g_spr_4fe6 = (dk_farptr_t){ 0, 0 };
    g_spr_4fda = (dk_farptr_t){ 0, 0 };
    g_spr_4ff2 = (dk_farptr_t){ 0, 0 };
    g_spr_4fea = (dk_farptr_t){ 0, 0 };
    st->unk_4fe6 = 0;
    st->unk_4fe8 = 0;
    st->unk_4fda = (dk_farptr_t){ 0, 0 };
    st->unk_4fea = (dk_farptr_t){ 0, 0 };
    st->unk_4ff2 = (dk_farptr_t){ 0, 0 };
    st->unk_4fc6 = 0;
    st->unk_4fc8 = 0;
    dk_eng_set_shape_data_ex(NULL, 0, NULL, 0);
}

/* 1055:0a0b -- free the view heaps.  FUN_1055_0a0b.  Frees the
 * exte_vga buffer (4fc2), the view block (53c4 -- world-owned,
 * nothing to free), the 4fd6 chunk and the 4fae decode buffer;
 * the port also frees its separate 4fd2 chunk (see 0979).
 * Cleanup is unregistering the blobs and freeing the malloc'd
 * buffers directly (2c84:0065 is a real farfree; these buffers
 * are main-owned --  comment fix).
 * Sets the overlay mode to 0 and flag_e1 to 0xFF. */
void dk_eng_FUN_1055_0a0b(dk_engine_state_t *st)
{
    if (!st)
        return;
    if (g_exte_blob.segment != 0)
        dk_eng_renderer_unregister_blob(g_exte_blob);
    g_exte_blob = (dk_farptr_t){ 0, 0 };
    free(g_exte_buf);
    g_exte_buf = NULL;
    g_exte_len = 0;
    clear_exte_slots(st);
    if (g_chunk_4fd6_blob.segment != 0)
        dk_eng_renderer_unregister_blob(g_chunk_4fd6_blob);
    g_chunk_4fd6_blob = (dk_farptr_t){ 0, 0 };
    free(g_chunk_4fd6);
    g_chunk_4fd6 = NULL;
    g_chunk_4fd6_len = 0;
    if (g_chunk_4fd2_blob.segment != 0)
        dk_eng_renderer_unregister_blob(g_chunk_4fd2_blob);
    g_chunk_4fd2_blob = (dk_farptr_t){ 0, 0 };
    free(g_chunk_4fd2);
    g_chunk_4fd2 = NULL;
    g_chunk_4fd2_len = 0;
    /* Clear the published chunk farptrs (set by 04dd). */
    st->unk_4fd6 = (dk_farptr_t){ 0, 0 };
    st->unk_4fd2 = 0;
    st->unk_4fd4 = 0;
    if (g_decode_blob.segment != 0)
        dk_eng_renderer_unregister_blob(g_decode_blob);
    g_decode_blob = (dk_farptr_t){ 0, 0 };
    dk_set_overlay_mode(0);
    st->save_globals.flag_e1 = 0xFF;
}

/* 1055:0a5b -- load the exterior shape file.  FUN_1055_0a5b.
 * Loads exte_vga.7c0 (filename table entry 3) and its 7-entry
 * pointer table.  Entries 0..3 are the sun/moon and overlay
 * sprites (4fe6/4fda/4ff2/4fea); entry 4's data gives 02e5,
 * 02e4 and the byte-swapped offsets local_10/local_e, from which
 * the shape tables are laid out: 4fb2 = data+10, 4fee = 4fb2+0x800,
 * 53e2 = 4fee+local_10, 4fc6 = 53e2+02e5*2, 53c8 = 4fc6+local_e.
 * The 298a:0098 calls byte-swap the two u16 tables in place.
 * The shape data is installed for the world module with
 * dk_eng_set_shape_data(base = 4fc6, offsets = 53c8). */
void dk_eng_FUN_1055_0a5b(dk_engine_state_t *st)
{
    uint8_t *table;
    size_t table_len = 0;
    const uint8_t *data;
    uint16_t local_10, local_e;
    size_t base_off;
    if (!st)
        return;
    if (g_exte_blob.segment != 0)
        dk_eng_renderer_unregister_blob(g_exte_blob);
    g_exte_blob = (dk_farptr_t){ 0, 0 };
    free(g_exte_buf);
    g_exte_buf = NULL;
    g_exte_len = 0;
    clear_exte_slots(st);
    table = load_pointer_table(st, DK_FILE_EXTE_VGA, &table_len);
    if (!table || table_len < 28) {
        free(table);
        return;
    }
    /* Entries 0..4 must point inside the decoded file and fit
     * the u16 farptr offsets they are installed into before any
     * slot is installed (a corrupt table installed
     * bogus sprite farptrs and only failed later, if at all;
     * an oversized decode past 64 KiB would truncate the
     * offset and point into the wrong part of the buffer). */
    {
        int i;
        for (i = 0; i < 5; i++) {
            if ((size_t)read_u32(table + (size_t)i * 4) >= table_len ||
                read_u32(table + (size_t)i * 4) > 0xFFFFu) {
                free(table);
                return;
            }
        }
    }
    g_exte_buf = table;
    g_exte_len = table_len;
    g_exte_blob = dk_eng_renderer_register_blob(g_exte_buf, g_exte_len);
    /* The pointer table is 7 u32 byte offsets into the buffer
     * (2c28:000f relocates each; the decoded exte_vga is 13648
     * bytes, so valid entries fit the blob farptr offset).
     * Build blob farptrs for entries 0..3. */
    g_spr_4fe6.offset =
        (uint16_t)(g_exte_blob.offset + read_u32(g_exte_buf + 0));
    g_spr_4fe6.segment = g_exte_blob.segment;
    g_spr_4fda.offset =
        (uint16_t)(g_exte_blob.offset + read_u32(g_exte_buf + 4));
    g_spr_4fda.segment = g_exte_blob.segment;
    g_spr_4ff2.offset =
        (uint16_t)(g_exte_blob.offset + read_u32(g_exte_buf + 8));
    g_spr_4ff2.segment = g_exte_blob.segment;
    g_spr_4fea.offset =
        (uint16_t)(g_exte_blob.offset + read_u32(g_exte_buf + 12));
    g_spr_4fea.segment = g_exte_blob.segment;
    /* The 4fe6/4fe8 slots are separate u16 words (the first
     * table entry's offset/segment); the 4fda/4fea/4ff2 slots
     * are farptrs.  All hold the blob farptr, so they resolve. */
    st->unk_4fe6 = g_spr_4fe6.offset;
    st->unk_4fe8 = g_spr_4fe6.segment;
    st->unk_4fda = g_spr_4fda;
    st->unk_4fea = g_spr_4fea;
    st->unk_4ff2 = g_spr_4ff2;
    if ((size_t)read_u32(g_exte_buf + 16) + 10u > g_exte_len)
        return; /* port guard: crafted pointer-table offset */
    data = g_exte_buf + read_u32(g_exte_buf + 16);
    st->save_globals.unk_e4[1] = data[0];
    st->save_globals.unk_e4[0] = data[1];
    local_10 = dk_eng_FUN_2c7c_000a(data + 4);
    local_e = dk_eng_FUN_2c7c_000a(data + 6);
    base_off = (size_t)(data - g_exte_buf) + 10;
    g_shape_4fb2_off = base_off;
    g_shape_4fee_off = base_off + 0x800;
    g_shape_53e2_off = g_shape_4fee_off + (size_t)local_10;
    g_shape_53c8_off =
        g_shape_53e2_off + (size_t)st->save_globals.unk_e4[1] * 2 +
        (size_t)local_e;
    /* The derived shape-table offsets are installed into u16
     * farptr slots (4fc6) and used as buffer offsets with
     * lengths derived from them; fail closed rather than
     * truncate one past 0xFFFF.  53c8 >= 4fc6 by construction,
     * so bounding 53c8 bounds 4fc6 too. */
    if (g_shape_4fb2_off > 0xFFFFu || g_shape_4fee_off > 0xFFFFu ||
        g_shape_53e2_off > 0xFFFFu || g_shape_53c8_off > 0xFFFFu)
        return;
    st->unk_4fc6 = (uint16_t)(g_shape_53e2_off +
                              (size_t)st->save_globals.unk_e4[1] * 2);
    st->unk_4fc8 = 0;
    if (g_shape_53e2_off + (size_t)st->save_globals.unk_e4[1] * 2u >
            g_exte_len ||
        g_shape_53c8_off + (size_t)st->save_globals.unk_e4[0] * 2u >
            g_exte_len)
        return; /* port guard: crafted shape-table sizes */
    /* Byte-swap the two u16 tables in place (298a:0098). */
    dk_eng_FUN_298a_0098(g_exte_buf + g_shape_53e2_off,
                         (int)st->save_globals.unk_e4[1]);
    dk_eng_FUN_298a_0098(g_exte_buf + g_shape_53c8_off,
                         (int)st->save_globals.unk_e4[0]);
    /* Install the shape data for the world module: base is the
     * 4fc6 pointer, offsets the 53c8 table. */
    dk_eng_set_shape_data_ex(g_exte_buf + st->unk_4fc6,
                          g_exte_len > st->unk_4fc6 ? g_exte_len - st->unk_4fc6 : 0,
                          g_exte_buf + g_shape_53c8_off,
                          st->save_globals.unk_e4[0]);
}

/* 1055:0bc5 -- draw the current scene.  FUN_1055_0bc5.  The
 * original swaps frame_buffer_ptr with the 6766 backup buffer,
 * draws, then restores it.  The swap is observable
 * and now reproduced -- the scene lands in the 6766 backup
 * (the registered spare blob), and 11dc:07ac copies its top
 * 0x83 rows back into the draw buffer at the top of every
 * 0d1e interior iteration, under the deployed sprites 10f5
 * draws.  Without the swap 07ac restored whatever stale
 * content the backup held over the scene/portraits.
 * 0312/0314 are the draw flags (0x0312/0x0314, inside
 * save_globals.unk_30b); 53c0 is set from the 53c4 view-block
 * farptr.  When 030a bit 0x80 is clear the scene is drawn
 * (present=0: into the backup, not the screen); otherwise the
 * overlay sprite at 5988 is blitted (installed by helpers
 * from 599e). */
void dk_eng_FUN_1055_0bc5(dk_engine_state_t *st)
{
    uint8_t *saved_target;
    size_t saved_target_len;
    uint8_t *backup;
    if (!st)
        return;
    dg_set_u16(st, 0x0312, 1);
    st->unk_53c0 = st->unk_53c4;
    dg_set_u16(st, 0x0314, 0);
    dk_inventory_exit_restore();
    saved_target = dk_eng_renderer_target();
    saved_target_len = dk_eng_renderer_target_len();
    {
        size_t backup_len = 0;
        backup = dk_eng_resolve_farptr_len(st, st->unk_6766,
                                           &backup_len);
        if (backup)
            dk_eng_renderer_set_target_len(backup, backup_len);
    }
    if ((dg_u16(st, 0x030A) & 0x80u) == 0) {
        (void)dk_eng_scene_draw_and_present(st, 0);
    } else {
        dk_eng_FUN_2ca0_0190(0x4000, 0x40, 0x82, st->unk_6766,
                             st->unk_5988);
    }
    dk_eng_renderer_set_target_len(saved_target, saved_target_len);
    dg_set_u16(st, 0x0312, 0);
}

/* 1055:0c4b -- set up the four party markers.  FUN_1055_0c4b.
 * 1564:1a6b(i, i*0x1E+0x50, 0x9B) and 1564:1a02(i, i*0x32+0x37,
 * 0x78) for i in 0..3; then 0c06 = 1, 0328 = 0. */
void dk_eng_FUN_1055_0c4b(dk_engine_state_t *st)
{
    int i;
    if (!st)
        return;
    for (i = 0; i < 4; i++) {
        dk_eng_FUN_1564_1a6b(st, i, (uint8_t)(i * 0x1E + 0x50), 0x9B);
        dk_eng_FUN_1564_1a02(st, i, (uint16_t)(i * 0x32 + 0x37), 0x78);
    }
    st->unk_0c06 = 1;
    dg_set_u16(st, 0x0328, 0);
}

/* 1055:0ca7 -- redraw when the view mode changed.  FUN_1055_0ca7.
 * When the saved view mode (0308) disagrees with the live view
 * mode (0300) about being 2, redraw; when the view mode is 1 or
 * -1 and the sun/moon position is on screen, redraw (the
 * decompile passes iVar1 to 0bc5, but the port form takes no
 * argument -- the phantom argument is dropped).  Then 0308 =
 * view_mode. */
void dk_eng_FUN_1055_0ca7(dk_engine_state_t *st)
{
    int view_mode, iVar1;
    if (!st)
        return;
    view_mode = (int)dg_i16(st, 0x0300);
    if ((dg_u8(st, 0x0308) == 2) != (view_mode == 2))
        dk_eng_FUN_1055_0bc5(st);
    if ((view_mode == 1 || view_mode == -1)) {
        iVar1 = (int)dg_i16(st, 0x0302) +
                (int)st->save_globals.heading * -8 + 0xC0;
        if ((int)dg_u16(st, 0x02D6) - 0x14 < iVar1 && iVar1 < 0x140)
            dk_eng_FUN_1055_0bc5(st);
    }
    dg_set_u8(st, 0x0308, (uint8_t)view_mode);
}

/* 1055:0d1e -- building/interior loop.  FUN_1055_0d1e.  Sets
 * 030a bit 0x10, runs 0c4b, the overlay to 0, 1564:01ba and 0bc5;
 * when param == 0x27 the monster is not spawned (04ba = 1);
 * otherwise spawn_monster(param, 0, 0, 0x82, 0x6E, flag) (flag
 * 1, or 0 for param 0x27).  Waits for Return to be released,
 * then loops while 0328 == 0: the 0395 tick, 0ca7 every 16th
 * tick when 04b6 is clear, 11dc:07ac, 1202 when 1d00 is 0,
 * 13ad:0d84(1) when 0486 is set, 11dc:06a6 when 0488 is set, and
 * -- when 030a bit 2 is clear or 11dc:1119 returns 0 -- the
 * 10f5 frame, 11dc:0694/1c88, the Return handling (11dc:010c/
 * 01eb), 11dc:0236 when 032a is set, 1e21:0002, the 22db:14e9
 * delay and the 1180 frame dispatcher.  Afterwards the overlay
 * goes to 0x40, 032a/0c06 are cleared, 030a bit 0x10 is cleared
 * and 1f9d:10e1 runs; iVar2 == 2 calls 11dc:00b8, otherwise the
 * scene is drawn twice with a present between (or 11dc:0a34
 * when 030a bit 2 is set).  Port additions: the input pump and
 * the quit/frame-cap checks each iteration. */
void dk_eng_FUN_1055_0d1e(dk_engine_state_t *st, int param)
{
    int iVar1 = 0, iVar2 = 0, uVar3 = 1;
    int qol_gated_snapshot = 0;
    if (!st)
        return;
    g_qol_in_0d1e = 1; /* panels/pause/auto work indoors */
    dg_set_u16(st, 0x030A, (uint16_t)(dg_u16(st, 0x030A) | 0x10u));
    dk_eng_FUN_1055_0c4b(st);
    dk_set_overlay_mode(0);
    dk_eng_FUN_1564_01ba(st);
    dk_eng_FUN_1055_0bc5(st);
    if (param == 0x27) {
        uVar3 = 0;
        st->unk_04ba = 1;
    }
    /* Wave 3 fix (2026-11-28): the original's "no monster" call is
     * 0d1e(-1) -- a 16-bit -1, i.e. 0xFFFF -- and every call site in
     * the port passes 0xFFFF.  But this function's param is a C
     * int, so 0xFFFF reads as 65535, not -1, and the old guard
     * spawned monster 65535: create_monster's name lookup strcpy'd
     * from a garbage pointer and segfaulted.  0d1e had never been
     * entered headless before Wave 3, so the bug was latent; the
     * first 0ff8 flag dispatch (030a bit 0x10 is set in the user's
     * save) tripped it.  Accept both spellings of -1. */
    if (param != -1 && param != 0xFFFF)
        (void)dk_eng_spawn_monster(st, param, 0, 0, 0x82, 0x6E, uVar3);
    while (st->pointer_state.last_scancode == 0x1C) {
        if (param == -1 || param == 0xFFFF)
            dk_input_pump_travel(st);
        else
            dk_input_pump(st);
        if (dk_engine_quit_requested() || dk_engine_frame_cap_reached())
            goto epilogue;
        drak_input_wait_sleep_ms(1); /* 2r: no core spin */
    }
    while (dg_u16(st, 0x0328) == 0) {
        if (param == -1 || param == 0xFFFF)
            dk_input_pump_travel(st);
        else
            dk_input_pump(st);
        if (dk_engine_quit_requested() || dk_engine_frame_cap_reached())
            goto epilogue;
        /* QoL gate indoors: an open panel/map/log or
         * F10 pause freezes the interior tick/dispatch
         * exactly as at top level (keys/clicks still pump
         * above, so it can always be closed/resumed).
         * First gated frame snapshots the interior scene;
         * later ones restore it under the panel. */
        if (qol_panel_open() ||
            dk_qol_pause_is_paused(dk_qol_pause_global())) {
            qol_draw_overlays(st, qol_gated_snapshot ? 0 : 1);
            qol_gated_snapshot = 1;
            drak_present();
            drak_input_wait_sleep_ms(10);
            continue;
        }
        qol_gated_snapshot = 0;
        /* Auto defence tick indoors too: it only
         * ran on top-level frames, so the party never
         * fought back inside buildings/individual mode. */
        qol_auto_tick(st);
        dk_eng_FUN_1055_0395(st);
        if ((dg_u16(st, 0x02FE) & 0xFu) == 0 && st->unk_04b6 == 0)
            dk_eng_FUN_1055_0ca7(st);
        dk_eng_FUN_22db_14e8(st);
        dk_eng_FUN_11dc_07ac(st);
        if (st->unk_1d00 == 0)
            dk_eng_FUN_1055_1202(st);
        if (st->unk_0486 != 0)
            dk_eng_FUN_13ad_0d84(st, 1, g_game_dir);
        if (st->unk_0488 != 0)
            dk_eng_FUN_11dc_06a6(st);
        if ((dg_u16(st, 0x030A) & 4u) == 0 ||
            (iVar1 = dk_eng_FUN_11dc_1119(st), iVar1 == 0)) {
            dk_eng_FUN_13ad_10f5(st);
            dk_eng_FUN_11dc_0694(st);
            dk_eng_FUN_11dc_1c88(st);
            if (st->pointer_state.last_scancode == 0x1C && iVar2 == 0 &&
                (iVar2 = dk_eng_FUN_11dc_010c(st), iVar2 != 0))
                dk_eng_FUN_11dc_01eb(st);
            if (dg_u16(st, 0x032A) != 0)
                dk_eng_FUN_11dc_0236(st);
            dk_eng_FUN_1e21_0002(st);
            dk_eng_FUN_22db_14e9(st);
            /* QoL clarity: individual mode (param -1) --
             * arrows exit to travel, mouse aims.  Say so,
             * with the hover label for what clicks do here.
             * Interior/monster calls (param != -1) keep
             * arrow aiming, so no travel banner there (it
             * used to show, wrongly, and in palette 15 --
             * dark blue, not white; white is 16). */
            {
                uint8_t *fb = drak_framebuffer();
                if (fb) {
                    dk_eng_pointer_fb_erase();
                    if (param == -1 || param == 0xFFFF) {
                        dk_qol_fb_rect(fb, DRAK_VIDEO_W,
                                       DRAK_VIDEO_H,
                                       58, 0, 84, 9, 0);
                        dk_qol_fb_text(fb, DRAK_VIDEO_W,
                                       DRAK_VIDEO_H, 60, 2,
                                       "ARROW KEYS = TRAVEL",
                                       16, 1);
                    }
                    qol_draw_hover_label(st, fb);
                    dk_eng_pointer_fb_draw(st);
                    drak_present();
                }
            }
            dk_eng_FUN_13ad_1180(st);
            if ((param==-1||param==0xFFFF) && (st->pointer_state.dir_bits & 0x0Fu) != 0)
                dg_set_u16(st, 0x0328, 1);
        }
    }
    /* The original's epilogue always runs; the old early
     * returns above used to skip it, leaving 030a bit 0x10 set and
     * the overlay at 0. */
epilogue:
    g_qol_in_0d1e = 0;
    dk_set_overlay_mode(0x40);
    dk_eng_FUN_22db_14e8(st);
    dg_set_u16(st, 0x032A, 0);
    st->unk_0c06 = 0;
    dg_set_u16(st, 0x030A, (uint16_t)(dg_u16(st, 0x030A) & 0xFFEFu));
    dk_eng_FUN_1f9d_10e1(st);
    if (iVar2 == 2) {
        dk_eng_FUN_11dc_00b8(st);
    } else if ((dg_u16(st, 0x030A) & 4u) == 0) {
        (void)dk_eng_scene_draw_and_present(st, 0);
        dk_eng_FUN_2b66_00e6();
        (void)dk_eng_scene_draw_and_present(st, 0);
        /* 2cec:0008(visible, fb) is omitted: the 00e6 present
         * above already copied the target to the visible page,
         * and in the port both resolve to the same buffer. */
    } else {
        dk_eng_FUN_11dc_0a34(st);
    }
    /* QoL exit latch: held Enter/button used to bounce
     * straight back into individual mode next frame, so
     * regroup looked broken.  Wait for release (bounded). */
    for (int latch_n = 0; latch_n < 180 &&
           (st->pointer_state.last_scancode == 0x1C ||
            st->pointer_state.buttons_b != 0) &&
           !dk_engine_quit_requested() &&
           !dk_engine_frame_cap_reached(); latch_n++) {
        if (param == -1 || param == 0xFFFF)
            dk_input_pump_travel(st);
        else
            dk_input_pump(st);
        drak_input_wait_sleep_ms(1);
    }
}

/* 1055:0eb9 -- key dispatcher.  FUN_1055_0eb9.  0x19 (P) is a
 * wait-for-release: the decompile renders it as an empty
 * infinite loop because Ghidra lost the condition -- the
 * correctly-rendered waits in 1137 (while last_scancode ==
 * 'C') and 0d1e (while last_scancode == 0x1c) show the shape,
 * so the port pumps until the key is released.  Return (0x1c)
 * enters the building loop (0d1e(-1)); ESC (0x01) calls
 * 13ad:0ed1. */
void dk_eng_FUN_1055_0eb9(dk_engine_state_t *st)
{
    if (!st)
        return;
    if (st->pointer_state.last_scancode == 0x19) {
        while (st->pointer_state.last_scancode == 0x19) {
            dk_input_pump(st);
            if (dk_engine_quit_requested() ||
                dk_engine_frame_cap_reached())
                return;
            drak_input_wait_sleep_ms(1); /* 2r: no core spin */
        }
    }
    if (st->pointer_state.last_scancode == 0x1C)
        dk_eng_FUN_1055_0d1e(st, 0xFFFF);
    if (st->pointer_state.last_scancode == 0x01)
        dk_eng_FUN_13ad_0ed1(st);
}

/* 1055:0ee5 -- fill the 800-entry table at 0x496C.
 * FUN_1055_0ee5.  Fix (2026-11-28): the table is
 * table[i] = 65536 / (i + 30), NOT all zeros.  The earlier
 * "divide quirk" reading came from Ghidra's decompile, which
 * mis-ordered the 32-bit divide's arguments; the disassembly
 * (1055:0ee5) is decisive: it pushes dx=0, ax=i+30 (the
 * denominator's high/low), then dx=1, ax=0 (the numerator's
 * high/low), so the callee's first 32-bit value (DX:AX) is
 * 0x10000 = 65536 and the second (CX:BX) is i+30.  The
 * quotient's low word is stored at 0x496C + i*2.  With the
 * table zeroed, the 03f5 perspective projection collapsed
 * every point to the view centre (192, 67) and no tree,
 * building or sprite ever drew. */
void dk_eng_FUN_1055_0ee5(dk_engine_state_t *st)
{
    int i;
    if (!st)
        return;
    /* unk_496c is a byte array; the table is 800 u16s at byte
     * offsets i*2 (read back by world's persp_table via
     * rd_u16). */
    for (i = 0; i < 800; i++) {
        uint16_t v = (uint16_t)(65536u / (unsigned)(i + 30));
        memcpy(&st->unk_496c[i * 2], &v, sizeof(v));
    }
}

/* 1055:0f1e -- view setup.  FUN_1055_0f1e.  0ee5, the loader
 * flags (flag_dd = flag_e1 = 0xFF), 0979, 0a5b, 1564:01ac(100),
 * the turning handler, 1564:01ba, 191b:066d, then 1b14 = 1. */
void dk_eng_FUN_1055_0f1e(dk_engine_state_t *st)
{
    if (!st)
        return;
    dk_eng_FUN_1055_0ee5(st);
    st->save_globals.flag_dd = 0xFF;
    st->save_globals.flag_e1 = 0xFF;
    dk_eng_FUN_1055_0979(st);
    dk_eng_FUN_1055_0a5b(st);
    dk_eng_FUN_1564_01ac(st, 100);
    dk_eng_turning_handler(st);
    dk_eng_FUN_1564_01ba(st);
    dk_eng_FUN_191b_066d(st);
    st->unk_1b14 = 1;
}

/* 1055:0f53 -- palette load.  FUN_1055_0f53.  Reads the palette
 * file (GAME.7AL / END.8AL -- both raw 768-byte files, not
 * containers) and copies 0x300 bytes into sprintf_buf, adding 5
 * to any byte below 0x3B when the index is past 2, then installs
 * it (015f, 0, 0x100).  The 2bf3 DOS open/close and the 2c92
 * file loader are replaced by a single read_game_file; the
 * 2b66:00bd call is the retrace-wait shim. */
void dk_eng_FUN_1055_0f53(dk_engine_state_t *st, const char *filename)
{
    uint8_t *file = NULL;
    size_t len = 0;
    int i;
    if (!st || !filename)
        return;
    if (read_game_file(filename, &file, &len) != 0 || !file ||
        len < 0x300) {
        free(file);
        return;
    }
    for (i = 0; i < 0x300; i++) {
        uint8_t b = file[i];
        if (b < 0x3B && i > 2)
            b = (uint8_t)(b + 5);
        st->sprintf_buf[i] = b;
    }
    free(file);
    wait_retrace();
    dk_eng_FUN_2b66_015f(st->sprintf_buf, 0, 0x100);
}

/* 1055:0ff8 -- top-level game loop.  FUN_1055_0ff8.  Clears the
 * draw target (2b66:00d6), sets 1b08 = 1, calls 13ad:0d84(0),
 * and -- on the speaker (MB) build -- loads music bank 0 and
 * stops the music.  Then, forever: a key calls 0eb9, button 2
 * calls 0d1e(-1), 29f7:0104, the 0395 tick, the scene draw, and
 * the 030a flag dispatch (bit 1 -> song 0x11 + 29f7:09bc, bit 2
 * -> 11dc:0ac9, bit 0x10 -> 0d1e(-1), bit 0x20 -> 11dc:0894,
 * bit 0x200 -> 11dc:02c1).  The original swaps
 * frame_buffer_ptr to the visible page, clears it and
 * restores the pointer, so the draw buffer keeps the
 * interface image; clearing the draw target instead erased
 * the bottom interface (spell bar, message frame, action
 * grid) for the whole session.  Port additions: the
 * input pump and the quit/frame-cap checks each iteration. */
void dk_eng_FUN_1055_0ff8(dk_engine_state_t *st)
{
    if (!st)
        return;
    dk_eng_renderer_clear_visible_page();
    st->unk_1b08 = 1;
    dk_eng_FUN_13ad_0d84(st, 0, g_game_dir);
    if (dk_engine_quit_requested() || dk_engine_frame_cap_reached())
        return; /* closed in the load dialogue */
    if (st->sound_mode == 0x4D42u) {
        dk_sound_load_bank_index(st, g_game_dir, 0);
        dk_sound_stop_music(st);
    }
    for (;;) {
        /* QoL frame steps (panels/pause/overlays) run
         * here too: this loop, not dk_engine_frame, is
         * what packaged play executes.  A gated (panel/
         * paused) iteration still counts toward a frame
         * cap so capped runs terminate. */
        if (!qol_frame_begin(st))
            return;
        if (qol_frame_gate(st)) {
            note_frame_completed(1);
            continue;
        }
        if (st->pointer_state.last_scancode != 0)
            dk_eng_FUN_1055_0eb9(st);
        if (st->pointer_state.buttons_b != 0)
            dk_eng_FUN_1055_0d1e(st, 0xFFFF);
        dk_eng_FUN_29f7_0104(st);
        dk_eng_FUN_1055_0395(st);
        (void)dk_eng_scene_draw_and_present(st, 1);
        if ((dg_u16(st, 0x030A) & 2u) != 0)
            dk_eng_FUN_11dc_0ac9(st);
        if ((dg_u16(st, 0x030A) & 0x20u) != 0)
            dk_eng_FUN_11dc_0894(st);
        if ((dg_u16(st, 0x030A) & 0x10u) != 0)
            dk_eng_FUN_1055_0d1e(st, 0xFFFF);
        if ((dg_u16(st, 0x030A) & 0x200u) != 0)
            dk_eng_FUN_11dc_02c1(st);
        if ((dg_u16(st, 0x030A) & 1u) != 0) {
            dk_sound_play_song(st, 0x11);
            dk_eng_FUN_29f7_09bc(st);
        }
        qol_frame_end(st);
        /* One completed top-loop iteration is one
         * counted frame while a cap is set.  Without this the
         * cap check above could never fire in the full 182f
         * path (g_frame_count only advanced in
         * dk_engine_frame/1448), so `--headless --frames N`
         * without --load-save ran forever.  Uncapped
         * interactive play does not count (see
         * note_frame_completed). */
        note_frame_completed(1);
    }
}

/* 1055:10da -- credits text scroller.  FUN_1055_10da.  4966
 * counts the lines; every line the visible page is scrolled
 * one row (the 2cf1 copy, src_y 0x8F-uVar2, dst_y 0x8E, height
 * uVar2+0x2E, where uVar2 = (7 < iVar3)); every 32nd line
 * (iVar3 == 8) a line of the credits text (at the 4968 farptr)
 * is drawn centred at (0xA0 - width/2, 0xB4) and the 4968
 * pointer advances past the NUL.  The 4968 farptr is a blob
 * farptr (registered in 12b9), resolved with resolve_buf. */
void dk_eng_FUN_1055_10da(dk_engine_state_t *st)
{
    int iVar3;
    if (!st)
        return;
    iVar3 = (int)(st->unk_4966 % 0x20u);
    st->unk_4966 = (uint16_t)(st->unk_4966 + 1);
    if (st->unk_4966 < st->unk_4960) {
        uint32_t uVar2 = (uint32_t)(7 < iVar3);
        {
            size_t src_len = 0, dst_len = 0;
            uint8_t *src = resolve_buf_len(st, st->visible_page_ptr,
                                           &src_len);
            uint8_t *dst = resolve_buf_len(st, st->frame_buffer_ptr,
                                           &dst_len);
            dk_eng_FUN_2cf1_0002_len(src, src_len, 0,
                                     0x8F - (int)uVar2, dst,
                                     dst_len, 0, 0x8E, 0x136,
                                     (int)uVar2 + 0x2E);
        }
        if (iVar3 == 8) {
            size_t text_len = 0, dst_len = 0, n = 0;
            const char *text = (const char *)resolve_buf_len(
                st, st->unk_4968, &text_len);
            uint8_t *dst;
            int width;
            if (!text)
                return;
            /* Bounded credits line. */
            while (n < text_len && text[n] != '\0')
                n++;
            width = dk_eng_FUN_2e33_0137_len(text, n);
            dst = resolve_buf_len(st, st->frame_buffer_ptr, &dst_len);
            dk_eng_FUN_2e33_001a_dst_len(0xA0 - width / 2, 0xB4,
                                         dst, dst_len, text, n);
            if (n < text_len) {
                st->unk_4968.offset =
                    (uint16_t)(st->unk_4968.offset + n + 1);
            } else {
                st->unk_4968 = (dk_farptr_t){ 0, 0 };
            }
        }
    }
}

/* 1055:1190 -- free the credits/portrait buffers.  FUN_1055_1190.
 * Frees the script variables (2645:0e18), the four portrait
 * buffers (0x678e, module storage allocated in 14d9), the four
 * mons_vga chunk buffers at 0x53d0 (loaded in 12b9), the
 * monster heap at 5988 (the 35000-byte 1f9d:1126 allocation;
 * This credits teardown is the ONLY original farfree
 * of it -- 13ad:13d8 frees only 6754/6778/67c4/59f2, so the
 * heap blob surviving zone unload is original-equivalent) and
 * the pers_vga table blob at 4962 (registered by the renderer
 * in 1e21:11ec; unregistered here), then 11dc:07cd.  The
 * cleanup is unregistering the blobs and freeing the malloc'd
 * buffers directly (2c84:0065 is a real farfree; these buffers
 * are main-owned --  comment fix). */
void dk_eng_FUN_1055_1190(dk_engine_state_t *st)
{
    int i;
    if (!st)
        return;
    dk_eng_script_free_vars(st);
    free_portrait_buffers();
    for (i = 0; i < 4; i++) {
        if (g_mons_chunks[i].segment != 0)
            dk_eng_renderer_unregister_blob(g_mons_chunks[i]);
        g_mons_chunks[i] = (dk_farptr_t){ 0, 0 };
        free(g_mons_bufs[i]);
        g_mons_bufs[i] = NULL;
        memset(st->unk_53d0 + i * 4, 0, sizeof(dk_farptr_t));
    }
    if (st->unk_5988.segment != 0) {
        /* Clear the heap slots' segment (offsets kept,
         * the 1f9d:1126 state) after unregistering.  The
         * registry reuses freed slots, so a stale segment would
         * resolve into an unrelated live buffer, and 28f9:0009's
         * adoption only rewrites segment-0 slots -- with the
         * stale segment kept, a post-teardown monster load
         * could never re-adopt the heap.  Only slots pointing
         * at the unregistered segment are touched. */
        uint16_t heap_seg = st->unk_5988.segment;
        dk_farptr_t *heap_slots[6];
        dk_eng_renderer_unregister_blob(st->unk_5988);
        heap_slots[0] = &st->unk_5988;
        heap_slots[1] = &st->unk_599e;
        heap_slots[2] = &st->unk_59a2;
        heap_slots[3] = &st->heap_buffer_ptr;
        heap_slots[4] = &st->unk_5814;
        heap_slots[5] = &st->unk_581c;
        for (i = 0; i < 6; i++) {
            if (heap_slots[i]->segment == heap_seg)
                heap_slots[i]->segment = 0;
        }
    }
    if (st->unk_4962.segment != 0)
        dk_eng_renderer_unregister_blob(st->unk_4962);
    dk_eng_FUN_11dc_07cd(st);
}

/* 1055:1202 -- death screen.  FUN_1055_1202.  Overlay 0x40, the
 * 048d no-op, 0486 = 1, the 00fe palette fade, 11dc:07cd, 0bc5,
 * 11dc:07ac, 11dc:1856(0x5D), 1f9d:10e1, the four 1c82:0e17
 * portrait draws (between inventory_enter_save/exit_restore),
 * the 00e6 present, the music stop, music bank 6, then a wait
 * for a key or button 2 (pumping input), and the music stop.
 * The 2cec:0008(visible, fb) copy is omitted: the 00e6 present
 * already copied the target to the visible page, and in the
 * port both resolve to the same buffer. */
void dk_eng_FUN_1055_1202(dk_engine_state_t *st)
{
    int i;
    if (!st)
        return;
    dk_set_overlay_mode(0x40);
    dk_eng_FUN_13ad_048d(st, 1);
    st->unk_0486 = 1;
    dk_eng_FUN_1055_00fe(st, 0xE);
    dk_eng_FUN_11dc_07cd(st);
    dk_eng_FUN_1055_0bc5(st);
    dk_eng_FUN_11dc_07ac(st);
    dk_eng_FUN_11dc_1856(st, 0x5D);
    dk_eng_FUN_1f9d_10e1(st);
    dk_inventory_enter_save();
    for (i = 0; i < 4; i++)
        dk_eng_FUN_1c82_0e17(st, i);
    dk_inventory_exit_restore();
    dk_eng_FUN_2b66_00e6();
    dk_sound_stop_music(st);
    dk_sound_load_bank_index(st, g_game_dir, 6);
    for (;;) {
        dk_input_pump(st);
        if (dk_engine_quit_requested() || dk_engine_frame_cap_reached())
            break;
        if (st->pointer_state.last_scancode != 0)
            break;
        if (st->pointer_state.buttons_b != 0)
            break;
    }
    dk_sound_stop_music(st);
}

/* 1055:12b9 -- credits sequence.  FUN_1055_12b9.  Overlay 0x40,
 * the 00fe palette fade, 0a0b (free the view heaps), the font
 * copy (700 bytes; the font at 59d8/59da copied in, 0x266
 * bytes), music bank 7, gardevga chunk 4 (the intro image) and
 * mons_vga chunks 42..45 (the four 53d0 sprites), the credits
 * text (0.7xt entry 92: the original reads 100 byte-swapped u16
 * table entries, seeks to table[92] (buffer+0xB8), then reads
 * 4000 bytes; the port seeks likewise in the read_game_file
 * image and zero-fills the tail past EOF), the 2d24 rect,
 * the 25-step 2cf1 scroll-in, the 4968/4960/4966 text-pointer
 * setup, the 0x80-step sprite/line scroll (1f9d:2eba, the
 * 2cec:0020 framebuffer backup every 32nd step, 0007, 00e6),
 * the font install (2e33:00df, mode 1), 1190, the 6766
 * framebuffer backup (64000 bytes), the credits scroll loop
 * (11dc:07ac, six 1-in-3 line draws, 0007, 10da, 00e6, until
 * 4966 passes 4960+5), the 6766 free, the target clear and
 * present, the chunk-4 blit at y=199, the end.8AL palette
 * (0f53), the present, the key wait, the music stop and the
 * quit handler (16a4).  Port additions: the input pump and the
 * quit/frame-cap checks in the scroll loop. */
void dk_eng_FUN_1055_12b9(dk_engine_state_t *st)
{
    int local_1a, iVar2;
    const char *credits_name;
    uint8_t *credits = NULL;
    size_t credits_len = 0;
    dk_farptr_t font_fp;
    if (!st)
        return;
    dk_set_overlay_mode(0x40);
    dk_eng_FUN_1055_00fe(st, 0xE);
    dk_eng_FUN_1055_0a0b(st);
    /* Font copy: the font farptr lives at 59d8/59da (two u16
     * words, not a farptr field). */
    font_fp.offset = st->unk_59d8;
    font_fp.segment = st->unk_59da;
    {
        const uint8_t *font_src = resolve_buf(st, font_fp);
        size_t room = dk_eng_renderer_blob_remaining(font_fp);
        memset(g_font_copy_buf, 0, 0x266);
        if (font_src && room)
            dk_eng_FUN_1a4a_0461(font_src, g_font_copy_buf,
                                 room < 0x266 ? room : 0x266);
    }
    dk_set_overlay_mode(0x40);
    /* 2cec:0008(visible, fb) omitted (both resolve to the
     * target in the port; the 00e6 present below covers it). */
    dk_sound_load_bank_index(st, g_game_dir, 7);
    /* 2cec:0008(fb, visible) omitted for the same reason. */
    if (g_chunk4_blob.segment != 0)
        dk_eng_renderer_unregister_blob(g_chunk4_blob);
    g_chunk4_blob = (dk_farptr_t){ 0, 0 };
    free(g_chunk4_buf);
    g_chunk4_buf = load_table_chunk(st, DK_FILE_GARDEVGA, 4, &credits_len);
    if (g_chunk4_buf) {
        g_chunk4_blob =
            dk_eng_renderer_register_blob(g_chunk4_buf, credits_len);
        credits_len = 0;
    }
    /* 2cec:0008(fb, visible) omitted for the same reason.
     * The four sprites are mons_vga chunks 42..45.
     * The original indexes the filename table by WORD 0xc
     * (byte offset 24 = entry 6, mons_vga.8c1); the port read
     * it as entry 12 (spoc_vga.6c0, a bare chunk with no chunk
     * 42), so every credits sprite load silently failed. */
    for (local_1a = 0; local_1a < 4; local_1a++) {
        size_t chunk_len = 0;
        if (g_mons_chunks[local_1a].segment != 0)
            dk_eng_renderer_unregister_blob(g_mons_chunks[local_1a]);
        g_mons_chunks[local_1a] = (dk_farptr_t){ 0, 0 };
        free(g_mons_bufs[local_1a]);
        g_mons_bufs[local_1a] =
            load_table_chunk(st, DK_FILE_MONS_VGA, local_1a + 0x2A,
                             &chunk_len);
        if (g_mons_bufs[local_1a]) {
            g_mons_chunks[local_1a] = dk_eng_renderer_register_blob(
                g_mons_bufs[local_1a], chunk_len);
        }
        memcpy(st->unk_53d0 + local_1a * 4, &g_mons_chunks[local_1a],
               sizeof(dk_farptr_t));
    }
    /* 2cec:0008(fb, visible) omitted for the same reason. */
    credits_name = dk_eng_FUN_1a4a_00d1(st, 0);
    memset(g_credits_buf, 0, sizeof(g_credits_buf));
    if (credits_name &&
        read_game_file(credits_name, &credits, &credits_len) == 0 &&
        credits && credits_len >= 0xBA) {
        /* Original: 0248 reads 100 BE u16 table, 0004 seeks to
         * table[0xB8/2]=table[92], 0194 reads 4000. */
        size_t off = ((size_t)credits[0xB8] << 8) | credits[0xB9];
        if (off < credits_len) {
            size_t n = credits_len - off;
            if (n > sizeof(g_credits_buf)) n = sizeof(g_credits_buf);
            memcpy(g_credits_buf, credits + off, n);
        }
    }
    free(credits);
    credits = NULL;
    g_credits_blob =
        dk_eng_renderer_register_blob(g_credits_buf, sizeof(g_credits_buf));
    dk_inventory_enter_save();
    dk_eng_FUN_2d24_000a(0x57, 0x8E, 0xE7, 0xBB, 0xD1);
    dk_inventory_exit_restore();
    dk_set_overlay_mode(0x40);
    dk_eng_FUN_2b66_00e6();
    /* 2cec:0008(visible, fb) omitted (see above). */
    for (local_1a = 1; local_1a < 0x1A; local_1a++) {
        {
            size_t src_len = 0, dst_len = 0;
            uint8_t *src = resolve_buf_len(st, st->visible_page_ptr,
                                           &src_len);
            uint8_t *dst = resolve_buf_len(st, st->frame_buffer_ptr,
                                           &dst_len);
            dk_eng_FUN_2cf1_0002_len(src, src_len, 5, 0x84, dst,
                                     dst_len, 0, 0x84,
                                     local_1a * -5 + 0x82, 0x44);
            dk_eng_FUN_2cf1_0002_len(src, src_len,
                                     local_1a * 5 + 0xB9, 0x84, dst,
                                     dst_len, local_1a * 5 + 0xBE,
                                     0x84, local_1a * -5 + 0x82,
                                     0x44);
        }
        dk_eng_FUN_22db_14e9(st);
    }
    st->unk_4968.offset = (uint16_t)(g_credits_blob.offset + 5);
    st->unk_4968.segment = g_credits_blob.segment;
    st->unk_4960 = (uint16_t)((uint16_t)g_credits_buf[1] << 5);
    st->unk_4966 = 0;
    dk_eng_FUN_11dc_07cd(st);
    for (local_1a = 0; local_1a < 0x80; local_1a++) {
        dk_eng_FUN_11dc_07ac(st);
        iVar2 = local_1a / 0x20;
        dk_eng_FUN_1f9d_2eba(st, iVar2,
                             (int)dg_i16(st, (uint16_t)(0x48E + iVar2 * 4)),
                             (local_1a % 0x20) * 5 +
                                 (int)dg_i16(st, (uint16_t)(0x48E + iVar2 * 4 + 2)),
                             g_mons_chunks[iVar2]);
        if (local_1a % 0x20 == 0x1F)
            {
                size_t src_len = 0, dst_len = 0;
                uint8_t *src = resolve_buf_len(
                    st, st->frame_buffer_ptr, &src_len);
                uint8_t *dst =
                    resolve_buf_len(st, st->unk_6766, &dst_len);
                dk_eng_FUN_2cec_0020_len(src, src_len, 3, dst,
                                         dst_len, 3, 0x80);
            }
        dk_eng_FUN_1055_0007(st);
        dk_eng_FUN_2b66_00e6();
    }
    dk_set_overlay_mode(0x40);
    /* 2cec:0008(visible, fb) omitted (see above). */
    dg_set_u16(st, 0x0CD6, 0);
    font_fp = dk_eng_renderer_register_blob(g_font_copy_buf,
                                            sizeof(g_font_copy_buf));
    dk_eng_FUN_2e33_00df(st, font_fp, 1);
    dk_eng_FUN_1055_1190(st);
    g_6766_blob =
        dk_eng_renderer_register_blob(g_6766_buf, sizeof(g_6766_buf));
    st->unk_6766 = g_6766_blob;
    dk_eng_FUN_2cec_0008(g_6766_buf, dk_eng_renderer_target());
    while (st->unk_4966 < (uint16_t)(st->unk_4960 + 5)) {
        dk_input_pump(st);
        if (dk_engine_quit_requested() || dk_engine_frame_cap_reached())
            break;
        dk_eng_FUN_11dc_07ac(st);
        if (rand_n(3) == 0)
            dk_eng_FUN_1e21_0256(st, 0x72, 0x29, 0xAF, 0x76, 0x0B, 0, 8);
        if (rand_n(3) == 0)
            dk_eng_FUN_1e21_0256(st, 0x7C, 0x28, 0xAF, 0x76, 1, 0, 8);
        if (rand_n(3) == 0)
            dk_eng_FUN_1e21_0256(st, 0x90, 0x1C, 0xAF, 0x76, 8, 1, 8);
        if (rand_n(3) == 0)
            dk_eng_FUN_1e21_0256(st, 0xC5, 0x16, 0xAF, 0x76, 3, 0, 8);
        if (rand_n(3) == 0)
            dk_eng_FUN_1e21_0256(st, 0xE8, 0x3D, 0xAF, 0x76, 9, 0, 8);
        if (rand_n(3) == 0)
            dk_eng_FUN_1e21_0256(st, 0xF2, 0x3D, 0xAF, 0x76, 0x0B, 1, 8);
        dk_eng_FUN_1055_0007(st);
        dk_eng_FUN_1055_10da(st);
        dk_eng_FUN_2b66_00e6();
        /* Scroll steps count toward a set frame cap
         * (only then), so a capped headless run breaks out of
         * the scroll at the cap instead of pumping through the
         * whole credits text; the final 0214 key wait below is
         * then satisfied by the headless auto-input. */
        note_frame_completed(1);
    }
    if (g_6766_blob.segment != 0)
        dk_eng_renderer_unregister_blob(g_6766_blob);
    g_6766_blob = (dk_farptr_t){ 0, 0 };
    dk_eng_FUN_2b66_00d6();
    dk_eng_FUN_2b66_00e6();
    dk_inventory_enter_save();
    dk_eng_FUN_2ca0_0190(0, 0, 199, st->frame_buffer_ptr, g_chunk4_blob);
    dk_inventory_exit_restore();
    dk_eng_FUN_1055_0f53(st, table_name(st, DK_FILE_END_AL));
    dk_eng_FUN_2b66_00e6();
    dk_eng_FUN_1a4a_0214(st);
    dk_sound_stop_music(st);
    dk_eng_FUN_13ad_16a4(st, 0);
}

/* ------------------------------------------------------------------ */
/* Stopgaps (flagged in NOTES.md; ownership stays with the owning     */
/* subsystem).                                                         */
/* ------------------------------------------------------------------ */

/* FUN_2435_0bd2 -- event/hazard tick.  Scripts-owned (per the
 * CSV); the single canonical implementation is
 * dk_eng_event_tick in scripts.c.  Removed the duplicate
 * stopgap body that lived here: disassembly of 2435:0bd2..0e6f
 * (sole far-call site world 1564:1264) matches the scripts copy,
 * including the ui_char_flag WORD compares (cmpw 0x6D7C) the
 * stopgap had as byte compares, and the scripts state-3 pixel
 * test now uses the real getpixel 2d39:000e the stopgap used.
 * This forwarder keeps the FUN name world.c calls. */
void dk_eng_FUN_2435_0bd2(dk_engine_state_t *st)
{
    if (!st)
        return;
    dk_eng_event_tick(st);
}

/* FUN_1564_02be -- party facing/combat-stance update.
 * Combat-owned per the CSV ("party facing/combat-stance update
 * via 191b:0a22"); no subsystem defines it, so main defines it
 * as a stopgap.  For each living party member (hp_cur!= 0;
 * This check was missing here, so a dead member's
 * mover still stepped every 1180 dispatch) with
 * effect_flags & 0x400 == 0: v = FUN_191b_0a22(mover at
 * rec+0x24, member|0x1000, rec faction byte +0x3B); when
 * rec[0x3D]!= (u8)v, shift rec[0x3C] = rec[0x3D] and
 * rec[0x3D] = v; when v == 0, clear effect_flags & 0x80 (via
 * the dword at +0x0E). */
void dk_eng_FUN_1564_02be(dk_engine_state_t *st)
{
    int i;
    if (!st)
        return;
    for (i = 0; i < 4; i++) {
        dk_char_record_t *rec = &st->party_records[i];
        uint8_t *bytes = (uint8_t *)rec;
        int v;
        if (rec->hp_cur == 0)
            continue;
        if ((rec->effect_flags & 0x400u) != 0)
            continue;
        /* The mover is the record's sprite position (rec+0x24);
         * 191b:0a22 takes (st, mover, member|0x1000, faction). */
        v = dk_eng_FUN_191b_0a22(st, &rec->mover,
                                 (unsigned int)(i | 0x1000),
                                 (uint16_t)bytes[0x3B]);
        if (bytes[0x3D] != (uint8_t)v) {
            bytes[0x3C] = bytes[0x3D];
            bytes[0x3D] = (uint8_t)v;
        }
        if (v == 0) {
            uint32_t flags;
            memcpy(&flags, bytes + 0x0E, sizeof(flags));
            flags &= ~0x80u;
            memcpy(bytes + 0x0E, &flags, sizeof(flags));
        }
    }
}
