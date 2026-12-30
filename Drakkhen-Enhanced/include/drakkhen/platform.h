/* platform.h -- the platform interface for the Drakkhen port.
 *
 * One small module replaces every DOS dependency behind a stable
 * interface, implemented once on SDL2 (platform_sdl2.c) and once as a
 * no-op stub for headless builds (platform_stub.c). Game code talks only
 * to this header; no SDL types leak into it.
 *
 * Video model: the engine draws into a 320x200 8-bit indexed framebuffer
 * (the VGA mode 13h screen, DS:3DF6 in the original) and presents it.
 * The platform scales it to the window and converts through the palette.
 *
 * Input model: the original read the keyboard ISR and an emulated pointer
 * (arrow keys drive a pointer; clicks dispatch through the zone table).
 * Here the platform feeds the same concepts as events: key presses and a
 * pointer position in 320x200 framebuffer coordinates, whether it came
 * from a real mouse or from keyboard emulation in the game layer.
 *
 * Sound: the IFGM/INT F0 contract (). The platform
 * owns a sound engine -- an OPL2 (YM3812) emulator core driven by a
 * faithful port of the IFGM driver, plus a faithful port of the
 * in-engine PC-speaker driver -- and game code talks to it through
 * the drak_sound_* functions below. The full contract is documented
 * in port/src/sound/IFGM_CONTRACT.md. The character creator needs
 * no sound.
 */

#ifndef DRAKKHEN_PLATFORM_H
#define DRAKKHEN_PLATFORM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- video ---- */

#define DRAK_VIDEO_W 320
#define DRAK_VIDEO_H 200
#define DRAK_VIDEO_SIZE (DRAK_VIDEO_W * DRAK_VIDEO_H)

/* One palette entry, 8 bits per channel. The original VGA palette
 * (GAME.7AL) stores 6-bit DAC values; the game layer scales them
 * with drak_vga6_to_8() before handing them here. */
typedef struct {
    uint8_t r, g, b;
} drak_color;

/* Scale a 6-bit VGA DAC channel to 8 bits by bit replication,
 * (v << 2) | (v >> 4) -- the expansion DOSBox applies to DAC
 * values in its screenshots (every channel value in the
 *  DOSBox captures is of this form; plain v << 2 is
 * up to 3 too dark per channel and never reaches 255).  Bits
 * above bit 5 are masked off, as the VGA DAC ignores them. */
static inline uint8_t drak_vga6_to_8(uint8_t v)
{
    v = (uint8_t)(v & 0x3Fu);
    return (uint8_t)((v << 2) | (v >> 4));
}

/* ---- palette-stable overlay colours ----
 * Modern overlay drawing (Enhanced panels/labels, the pointer
 * in every version) used hard-coded GAME.7AL indices (white
 * 16, yellow 100, ...).  Those entries are not stable: the
 * game fades entries 0..127 for night/interior light and for
 * fade-in/out, and rewrites 128..191 as the sky gradient, so
 * panels and the pointer faded/shifted with the scene and
 * could vanish into it.
 *
 * Fix: indices 240..250 are platform-owned overlay colours.
 * In every shipped .AL palette (GAME.2/6/7AL, GARDE.2/6AL,
 * END.8AL) entries 224..254 are the magenta placeholder
 * (63,0,63) -- unused by the game's art -- so reserving
 * 240..250 takes nothing the game displays.  The platform
 * pins those entries to the fixed daylight GAME.7AL RGB
 * below after every palette install (drak_set_palette and
 * init, SDL2 and stub alike), so no game palette, fade or
 * sky cycle can move them; overlay drawing remaps its
 * GAME.7AL index onto the reserved index at draw time
 * (dk_qol_fb_rect for Enhanced panels/labels,
 * pointer_draw_into for the pointer).  Screenshots read the
 * same pinned palette back, so they match the screen.
 * A game pixel that somehow used 240..250 would now show
 * the overlay colour instead of magenta. */
#define DRAK_OVERLAY_INDEX_FIRST 240
#define DRAK_OVERLAY_INDEX_LAST 250
enum {
    DRAK_OVERLAY_BLACK = 240,      /* game 0 */
    DRAK_OVERLAY_WHITE = 241,      /* game 16 */
    DRAK_OVERLAY_LIGHT_GREY = 242, /* game 20 */
    DRAK_OVERLAY_MID_GREY = 243,   /* game 22 */
    DRAK_OVERLAY_DARK_GREY = 244,  /* game 26 */
    DRAK_OVERLAY_ORANGE = 245,     /* game 11 */
    DRAK_OVERLAY_YELLOW = 246,     /* game 100 */
    DRAK_OVERLAY_GREEN = 247,      /* game 68 */
    DRAK_OVERLAY_RED = 248,        /* game 38 */
    DRAK_OVERLAY_LIGHT_RED = 249,  /* game 36 */
    DRAK_OVERLAY_CYAN = 250        /* game 120 */
};

/* Map a GAME.7AL overlay colour index to its reserved,
 * palette-stable index.  Unknown indices pass through
 * unchanged (a caller passing a custom palette colour keeps
 * exactly the old behaviour). */
static inline uint8_t drak_overlay_index_for(uint8_t game_index)
{
    switch (game_index) {
    case 0:   return DRAK_OVERLAY_BLACK;
    case 16:  return DRAK_OVERLAY_WHITE;
    case 20:  return DRAK_OVERLAY_LIGHT_GREY;
    case 22:  return DRAK_OVERLAY_MID_GREY;
    case 26:  return DRAK_OVERLAY_DARK_GREY;
    case 11:  return DRAK_OVERLAY_ORANGE;
    case 100: return DRAK_OVERLAY_YELLOW;
    case 68:  return DRAK_OVERLAY_GREEN;
    case 38:  return DRAK_OVERLAY_RED;
    case 36:  return DRAK_OVERLAY_LIGHT_RED;
    case 120: return DRAK_OVERLAY_CYAN;
    default:  return game_index;
    }
}

/* Pin the reserved overlay entries of a 256-entry palette to
 * their fixed RGB (the daylight GAME.7AL colours, expanded
 * with drak_vga6_to_8).  Called by both platform
 * implementations after init and after every
 * drak_set_palette, whatever the game installed. */
static inline void drak_overlay_pin_palette(drak_color palette[256])
{
    static const drak_color fixed[11] = {
        {0, 0, 0},       /* 240 black */
        {255, 255, 255}, /* 241 white */
        {162, 162, 162}, /* 242 light grey */
        {117, 117, 117}, /* 243 mid grey */
        {60, 60, 60},    /* 244 dark grey */
        {227, 130, 32},  /* 245 orange */
        {255, 255, 113}, /* 246 yellow */
        {73, 190, 81},   /* 247 green */
        {255, 32, 32},   /* 248 red */
        {255, 93, 93},   /* 249 light red */
        {0, 231, 231}    /* 250 cyan */
    };
    int i;
    if (!palette)
        return;
    for (i = 0; i < 11; i++)
        palette[DRAK_OVERLAY_INDEX_FIRST + i] = fixed[i];
}

/* ---- HiDPI mouse + keyboard-layout helpers ----
 * Pure arithmetic, in the header so the stub test suite can pin
 * them without SDL.  SDL mouse events are in window coordinates
 * (points), while the picture is presented in renderer-output
 * pixels; at a fractional display scale (Windows 125%/150%,
 * macOS Retina with a non-integer letterbox) the two view
 * rectangles quantise differently, so mapping the mouse through
 * a window-sized view rectangle lands tens of framebuffer pixels
 * away from the picture.  Convert the mouse position into output
 * pixels first, then map through the presented view rectangle. */
static inline void drak_mouse_to_framebuffer(
    int wx, int wy, int win_w, int win_h,
    int out_w, int out_h, int vx, int vy, int vw, int vh,
    int *fx, int *fy)
{
    int64_t ox, oy, x, y;
    if (win_w <= 0 || win_h <= 0) { win_w = out_w; win_h = out_h; }
    if (out_w <= 0 || out_h <= 0) { out_w = win_w; out_h = win_h; }
    if (win_w <= 0) win_w = 1;
    if (win_h <= 0) win_h = 1;
    if (vw <= 0) vw = 1;
    if (vh <= 0) vh = 1;
    /* Clamp every input to a range whose products
     * fit int64 (a mutated/extreme window size or mouse
     * position overflowed the multiplies below -- UBSan).
     * Real windows are far inside these bounds, and positions
     * outside them clamp to the framebuffer edge anyway. */
    if (win_w > (1 << 24)) win_w = 1 << 24;
    if (win_h > (1 << 24)) win_h = 1 << 24;
    if (out_w > (1 << 24)) out_w = 1 << 24;
    if (out_h > (1 << 24)) out_h = 1 << 24;
    if (vw > (1 << 24)) vw = 1 << 24;
    if (vh > (1 << 24)) vh = 1 << 24;
    if (vx > (1 << 24)) vx = 1 << 24;
    if (vx < -(1 << 24)) vx = -(1 << 24);
    if (vy > (1 << 24)) vy = 1 << 24;
    if (vy < -(1 << 24)) vy = -(1 << 24);
    if (wx > 2 * win_w) wx = 2 * win_w;
    if (wx < -win_w) wx = -win_w;
    if (wy > 2 * win_h) wy = 2 * win_h;
    if (wy < -win_h) wy = -win_h;
    ox = (int64_t)wx * out_w / win_w;
    oy = (int64_t)wy * out_h / win_h;
    x = (ox - vx) * DRAK_VIDEO_W / vw;
    y = (oy - vy) * DRAK_VIDEO_H / vh;
    if (x < 0) x = 0;
    if (x > DRAK_VIDEO_W - 1) x = DRAK_VIDEO_W - 1;
    if (y < 0) y = 0;
    if (y > DRAK_VIDEO_H - 1) y = DRAK_VIDEO_H - 1;
    if (fx) *fx = (int)x;
    if (fy) *fy = (int)y;
}

/* Letters are label-based, everything else positional (
 * AZERTY): SDL scancodes name physical positions by their US
 * QWERTY labels, so the old scancode-only mapping made the A key
 * on AZERTY type 'q' (and Q type 'a', Z/W likewise), even though
 * every consumer treats a letter drak_key as the typed character
 * (creator name entry, engine reverse-AZERTY lookup, QoL remap).
 * The layout-dependent keysym wins for a-z/A-Z; digits and
 * punctuation stay positional, because on AZERTY the digit row
 * is unshifted punctuation and the original's table reads that
 * row as digits regardless of shift.  `label` is the keysym
 * (SDL_Keycode, ASCII for letters); `positional` is the
 * scancode-derived drak_key. */
static inline int drak_key_from_label(int label, int positional)
{
    if (label >= 'a' && label <= 'z')
        return label;
    if (label >= 'A' && label <= 'Z')
        return label - 'A' + 'a';
    return positional;
}

/* Default window scale for a display's usable area: the largest
 * integer scale (1..6) whose window fits, reserving 48 px of
 * height for the title bar / window frame.  The old fixed scale 3
 * (960x600) was small on a modern 1080p+ display and wider than
 * an 800x600 one.  Unknown usable size keeps the requested
 * scale.  Pure arithmetic, pinned by test_platform_input. */
static inline int drak_default_window_scale(int requested,
                                            int usable_w,
                                            int usable_h,
                                            int frame_h)
{
    int s, sy;
    if (requested < 1)
        requested = 1;
    if (usable_w <= 0 || usable_h <= 0 || frame_h <= 0)
        return requested;
    s = usable_w / DRAK_VIDEO_W;
    sy = (usable_h - 48) / frame_h;
    if (sy < s)
        s = sy;
    if (s > 6)
        s = 6;
    return s < 1 ? 1 : s;
}

/* ---- keys ----
 * Platform-independent key codes. Letters and digits use their ASCII
 * values ('a'..'z', '0'..'9'); the rest are symbolic. */
enum drak_key {
    DRAK_KEY_NONE = 0,
    DRAK_KEY_ESCAPE = 256,
    DRAK_KEY_RETURN,
    DRAK_KEY_TAB,
    DRAK_KEY_BACKSPACE,
    DRAK_KEY_SPACE,
    DRAK_KEY_UP,
    DRAK_KEY_DOWN,
    DRAK_KEY_LEFT,
    DRAK_KEY_RIGHT,
    DRAK_KEY_HOME,
    DRAK_KEY_END,
    DRAK_KEY_PAGEUP,
    DRAK_KEY_PAGEDOWN,
    DRAK_KEY_INSERT,
    DRAK_KEY_DELETE,
    DRAK_KEY_F1,
    DRAK_KEY_F2,
    DRAK_KEY_F3,
    DRAK_KEY_F4,
    DRAK_KEY_F5,
    DRAK_KEY_F6,
    DRAK_KEY_F7,
    DRAK_KEY_F8,
    DRAK_KEY_F9,
    DRAK_KEY_F10,
    DRAK_KEY_F11,
    DRAK_KEY_F12,
    DRAK_KEY_LSHIFT,
    DRAK_KEY_RSHIFT,
    DRAK_KEY_LCTRL,
    DRAK_KEY_RCTRL,
    DRAK_KEY_LALT,
    DRAK_KEY_RALT,
    DRAK_KEY_PRINTSCREEN
};

/* ---- events ---- */

typedef enum {
    DRAK_EVENT_NONE = 0,
    DRAK_EVENT_QUIT,         /* window closed / platform wants to exit */
    DRAK_EVENT_KEY_DOWN,     /* key field holds a drak_key code */
    DRAK_EVENT_KEY_UP,       /* key field holds a drak_key code */
    DRAK_EVENT_MOUSE_MOVE,   /* mouse_x/mouse_y updated */
    DRAK_EVENT_MOUSE_BUTTON  /* mouse_button 1/2/3, mouse_pressed true=down */
} drak_event_type;

typedef struct {
    drak_event_type type;
    int key;                 /* valid for KEY_DOWN / KEY_UP */
    int mouse_x, mouse_y;    /* framebuffer coordinates (0..319, 0..199) */
    int mouse_button;        /* 1 = left, 2 = middle, 3 = right */
    bool mouse_pressed;
} drak_event;

/* ---- lifecycle ---- */

/* Request headless operation for the next drak_platform_init()
 *: no window on a real display and no audio device.
 * The SDL2 implementation selects SDL's dummy video/audio
 * drivers unless SDL_VIDEODRIVER / SDL_AUDIODRIVER are already
 * set in the environment (an explicit user setting wins); the
 * stub implementation is already headless and ignores this.
 * Call before drak_platform_init(); the engine executable calls
 * it only for `--headless --frames N` runs, never for
 * interactive play or the creator.  While headless,
 * drak_sleep_ms() is a no-op: the retrace pacing sleeps are
 * presentation timing only (game logic counts iterations, not
 * wall time), and skipping them keeps deterministic runs fast
 * instead of spending seconds in intro/fade pacing. */
void drak_platform_set_headless(int headless);

/* Initialise the platform: open a window titled `title` showing the
 * 320x200 framebuffer scaled by `scale` (e.g. 3 => 960x600 window).
 * The SDL2 window is resizable; the picture is presented
 * letterboxed at the largest integer scale that fits, and F11 /
 * Alt+Enter toggle borderless fullscreen (consumed by the
 * platform, never delivered as key events).  Mouse coordinates in
 * events are always framebuffer coordinates through that same
 * letterbox, clamped at the edges.  On focus loss / minimise the
 * SDL2 platform synthesises releases for every key and mouse
 * button the game believes is held, so level-based input cannot
 * stick when the OS swallows the real releases.
 * Returns 0 on success, -1 on failure. */
int drak_platform_init(const char *title, int scale);

/* Shut the platform down. Safe to call even if init failed. */
void drak_platform_shutdown(void);

/* Human-readable name of the active implementation ("SDL2" or "stub"). */
const char *drak_platform_name(void);

/* ---- video ---- */

/* The framebuffer the game draws into: 320*200 bytes, row-major,
 * one palette index per pixel. Valid after init until shutdown. */
uint8_t *drak_framebuffer(void);

/* Set `count` palette entries starting at index `first` (0..255). */
void drak_set_palette(const drak_color *colors, int first, int count);

/* Read back `count` palette entries starting at index `first`
 * (0..255) into `colors`.  Test/verification query only:
 * palette-index frame comparisons cannot see the installed RGB
 * palette, so probes dump it through this getter to compare the
 * actual colours against DOSBox screenshots. */
void drak_get_palette(drak_color *colors, int first, int count);

/* Present the current framebuffer contents to the window. */
void drak_present(void);

/* ---- input ---- */

/* Pop the next pending event into `ev`; returns false if the queue is
 * empty. Call repeatedly until it returns false to drain the queue. */
bool drak_poll_event(drak_event *ev);

/* Current pointer state in framebuffer coordinates. `buttons` is a
 * bitmask: bit 0 = left, bit 1 = middle, bit 2 = right. Any pointer
 * may be NULL. */
void drak_mouse_state(int *x, int *y, uint32_t *buttons);

/* True while `key` (a drak_key code) is physically held down, whether
 * or not its press produced an event yet. The game layer uses this
 * for the emulated pointer: holding an arrow key keeps the pointer
 * moving. Unknown codes read false. */
bool drak_key_is_down(int key);

/* ---- joystick ----
 * The original's only joystick is the DOS game-port stick: two
 * analog axes and two buttons, calibrated from the launcher
 * (DRAKKHEN.COM FUN_0000_1654: hold upper-left / centre /
 * lower-right, press a button at each; the three positions must
 * be strictly increasing on both axes).  Calibration was never
 * written to a file -- the positions lived in low memory
 * (0:0x260..0x26B) and an enable flag in the launcher, so it
 * lasted one boot session and the engine ignored the stick
 * entirely until calibration succeeded.  The port mirrors that:
 * calibration is process state (it survives platform
 * init/shutdown cycles within the launcher process, is never
 * persisted), and the game layer only reads the stick while a
 * calibration is stored.
 *
 * Axes are SDL-normalised (-32768..32767, up/left negative);
 * buttons bit 0 = first button, bit 1 = second.  In the
 * original (engine 2b27:0217/02b6) axis-low sets dir_bits
 * UP(1)/LEFT(4), axis-high DOWN(2)/RIGHT(8), button 1 sets
 * buttons_b bit 0 (value 1) plus dir_bits 0x80, and button 2
 * sets buttons_b bit 1 (value 2) -- the same values Space /
 * W-position / Delete / mouse-right (1) and Q-position /
 * Insert / mouse-left (2) produce, so stick, keyboard and
 * mouse are interchangeable at every consumer. */
typedef struct {
    int axis_x, axis_y;    /* -32768..32767 */
    uint32_t buttons;      /* bit 0 = button 1, bit 1 = button 2 */
} drak_joystick_state_t;

typedef struct {
    int min_x, min_y;      /* upper-left position */
    int center_x, center_y;
    int max_x, max_y;      /* lower-right position */
} drak_joystick_calibration_t;

/* Current stick level; false when no joystick is present (or
 * the platform is not initialised).  Scripted joystick state
 * (script_input.h) counts as present, for tests. */
bool drak_joystick_poll(drak_joystick_state_t *out);

/* Store a calibration (validated: min < centre < max on both
 * axes, as the original's 167a check; an invalid one is
 * rejected and any previous calibration is kept).  NULL clears
 * the calibration, disabling the stick as the original's
 * failed calibration did.  Returns true when stored/cleared. */
bool drak_joystick_set_calibration(
    const drak_joystick_calibration_t *cal);

/* Read back the stored calibration; false when none is stored
 * (the stick is then ignored by the game layer). */
bool drak_joystick_get_calibration(drak_joystick_calibration_t *out);

/* Map a stick level to the original's dir_bits direction bits
 * (1 up, 2 down, 4 left, 8 right; button 1 adds 0x80).  The
 * original compared raw game-port counts against centre +/- 30
 * counts (2b27:0251 patches those thresholds into 0217; the
 * count scale depended on CPU speed, so no exact normalised
 * equivalent exists).  The port's deadzone is a quarter of the
 * calibrated travel on each side of centre (minimum 512), or
 * +/-8192 uncalibrated.  Thresholds are inclusive, as in the
 * original (count <= low threshold sets the low bit). */
static inline uint32_t drak_joystick_dir_bits(
    const drak_joystick_state_t *joy,
    const drak_joystick_calibration_t *cal)
{
    uint32_t bits = 0;
    /* Int64 throughout -- a calibration with extreme
     * (but ordered) values overflowed the int subtractions. */
    int64_t cx = cal ? cal->center_x : 0;
    int64_t cy = cal ? cal->center_y : 0;
    int64_t dead_xl = cal ? (cx - cal->min_x) / 4 : 8192;
    int64_t dead_xh = cal ? (cal->max_x - cx) / 4 : 8192;
    int64_t dead_yl = cal ? (cy - cal->min_y) / 4 : 8192;
    int64_t dead_yh = cal ? (cal->max_y - cy) / 4 : 8192;
    if (dead_xl < 512) dead_xl = 512;
    if (dead_xh < 512) dead_xh = 512;
    if (dead_yl < 512) dead_yl = 512;
    if (dead_yh < 512) dead_yh = 512;
    if (!joy)
        return 0;
    if (joy->axis_x <= cx - dead_xl) bits |= 0x04u; /* left */
    if (joy->axis_x >= cx + dead_xh) bits |= 0x08u; /* right */
    if (joy->axis_y <= cy - dead_yl) bits |= 0x01u; /* up */
    if (joy->axis_y >= cy + dead_yh) bits |= 0x02u; /* down */
    if (joy->buttons & 1u) bits |= 0x80u;           /* button 1 */
    return bits;
}

/* ---- files ----
 * Plain whole-file reads/writes (game data, save files). The port reads
 * the user's own original game files; nothing is redistributed.
 *
 * DOS filenames are case-insensitive, so reads and writes resolve
 * the basename case-insensitively within the directory as given
 * (the directory part itself is never case-folded): the exact
 * spelling wins, then the all-upper spelling, then all-lower,
 * then a unique arbitrary mixed-case spelling found by scanning
 * the directory (integration -- the shipped files are
 * uppercase, the DGROUP names lowercase, and an extraction may
 * have produced any mixed case, e.g. Game_Vga.7c1).  If several
 * distinct mixed-case spellings exist and none of exact/upper/
 * lower does, the name is ambiguous and the operation fails
 * rather than opening a possibly-wrong file.  On Windows the
 * filesystem is already case-insensitive and the exact open
 * normally succeeds, so the scan is only a fallback there. */

/* All paths in the port are UTF-8.  On Windows the
 * ANSI CRT functions interpret them in the system code page
 * (characters outside it are lost, and paths over MAX_PATH
 * fail), so every file operation goes through these wrappers:
 * they convert to UTF-16, add the \\?\ long-path prefix to
 * absolute paths that need it, and call the wide APIs.  On
 * POSIX they are the plain calls.  Internal path buffers are
 * DRAK_PATH_MAX bytes; a longer path fails closed instead of
 * truncating to a different file. */
#define DRAK_PATH_MAX 4096

/* fopen() for a UTF-8 path (mode as fopen's). */
FILE *drak_fopen_utf8(const char *path, const char *mode);
/* remove() for a UTF-8 path; true on success. */
bool drak_remove_utf8(const char *path);
/* Atomically replace `path` with the already-written `tmp_path`
 * (same directory): rename() on POSIX, MoveFileExW with
 * REPLACE_EXISTING|WRITE_THROUGH on Windows -- never the
 * remove-then-rename window the QoL writers used to have. */
bool drak_replace_utf8(const char *tmp_path, const char *path);
/* mkdir() one level for a UTF-8 path; true if created. */
bool drak_mkdir_utf8(const char *path);
/* stat() for a UTF-8 path: fills *is_dir / *size / *mtime
 * (seconds since the epoch; any may be NULL); false when the
 * path cannot be stat'ed. */
bool drak_stat_utf8(const char *path, bool *is_dir, uint64_t *size,
                    int64_t *mtime);
/* True when `path` exists and is a regular file, following
 * links.  Readers check this before opening so a planted FIFO
 * or device in place of a game/save file cannot block the
 * open (or feed it forever), and a directory is not read as
 * an empty file. */
bool drak_is_regular_file_utf8(const char *path);
/* Open an existing regular file for binary reading, or NULL.
 * The open itself is non-blocking and the opened descriptor is
 * checked, so swapping a FIFO/device/directory in between a
 * caller's stat and this open cannot block or feed the reader
 * (the check-then-fopen shape could).  Symlinks to a regular
 * file are followed; a dangling link fails. */
FILE *drak_fopen_regular_read_utf8(const char *path);
/* True when a directory entry exists at `path`, without
 * following a final symlink: a dangling link, FIFO, directory
 * or device counts as existing (its name is in use), unlike
 * stat().  For choosing an unused output name without opening
 * whatever is planted there. */
bool drak_path_exists_utf8(const char *path);
/* Flush `fp` and sync it to storage without closing it. */
bool drak_sync_file(FILE *fp);
/* Sync a directory so a rename/creation inside it is durable.
 * Best-effort at call sites: the rename has already happened. */
bool drak_sync_directory_utf8(const char *path);
/* Largest file the whole-file readers will load.  The largest
 * shipped game file is 261,131 bytes and every save/sidecar
 * is smaller, so this is generous headroom; without a bound a
 * planted multi-gigabyte file was read fully into memory
 * before any format check could reject it. */
#define DRAK_WHOLE_FILE_MAX (16u * 1024u * 1024u)
/* getenv() returning a malloc'd UTF-8 value (free with free()),
 * or NULL when unset.  On Windows reads the wide environment. */
char *drak_getenv_utf8(const char *name);
/* Replace argc/argv with UTF-8 copies of the real command line
 * (Windows: GetCommandLineW + CommandLineToArgvW; the ANSI argv
 * main() receives has already lost characters outside the code
 * page).  No-op elsewhere.  Call first in main(); the copies
 * intentionally live for the process lifetime. */
void drak_utf8_argv(int *argc, char ***argv);

/* Resolve `path` to the existing directory entry it names under
 * the case rules above, writing the actual path to `out`.
 * Returns false when no entry matches, the match is ambiguous,
 * or the result would not fit in `out_size` bytes. */
bool drak_resolve_path_case_insensitive(const char *path, char *out,
                                        size_t out_size);

/* True when both paths name the same existing file, following
 * links and resolving each basename case-insensitively as the
 * read/write paths do.  False when either path does not exist
 * (or cannot be identified). */
bool drak_paths_same_file_utf8(const char *a, const char *b);

/* Read a whole file into a malloc'd buffer; NULL on failure
 * (including a NULL path). An empty file returns a non-NULL
 * buffer with *out_len == 0. On failure *out_len is untouched.
 * `out_len` receives the file size (may be NULL).  The basename
 * is resolved case-insensitively as described above, but only
 * when the exact path cannot be opened: an existing-but-
 * unreadable exact file never falls through to a different
 * spelling.  Only a regular file of at most
 * DRAK_WHOLE_FILE_MAX bytes is read; anything else fails. */
uint8_t *drak_read_file(const char *path, size_t *out_len);

/* Test-only allocation fault injection: after `skip`
 * further drak_read_file allocations succeed, the next `count`
 * fail as if malloc returned NULL. Only allocation attempts
 * consume the counters. Production code never calls this; a
 * count <= 0 disarms it. */
void drak_read_file_fail_alloc_for_test(int skip, int count);

/* Write `len` bytes to a file, replacing it atomically
 * (unique temp file in the same directory, flushed
 * and fsync'ed, then drak_replace_utf8 -- a crash or full disk
 * mid-write leaves the previous save intact instead of
 * truncating it; the existing file's permissions are kept, a
 * read-only or non-regular target fails, and a symlink or
 * hard-linked target is written through in place so the link
 * is preserved); returns true on success.  An existing file under a different case spelling is
 * reused (same preference order as reads), so saving PERSO.SAV
 * over an existing Perso.Sav updates that file instead of
 * creating a second save; with no existing spelling the exact
 * path is created.  Ambiguous mixed-case spellings fail. */
bool drak_write_file(const char *path, const uint8_t *data, size_t len);

/* Classify an existing write target for writers that stage
 * several files and rename them into place themselves:
 * 0 = absent, or a plain writable regular
 * file an atomic replace may overwrite; 1 = a symlink or
 * hard-linked file, which must be written through in place
 * (drak_write_file does this) so the link is preserved
 * instead of being replaced by a new regular file; 2 =
 * blocked (a directory, a non-regular file, or a read-only
 * file an atomic replace would silently overwrite where a
 * truncating write would have failed).  The basename is
 * resolved case-insensitively first, as in drak_write_file. */
int drak_path_replace_state_utf8(const char *path);

/* ---- timer ---- */

/* Milliseconds since an arbitrary epoch (init time). Wraps after ~49 days. */
uint32_t drak_ticks_ms(void);

/* Microseconds from a monotonic clock (arbitrary epoch, never
 * reset by init/shutdown, so deadlines stay comparable across
 * a re-init).  This is the retrace-pacing clock: the old path
 * read whole milliseconds (drak_ticks_ms() * 1000) and slept a
 * whole number of milliseconds rounded up, quantising every
 * 14.268 ms frame boundary to a 1 ms grid -- up to ~7% of a
 * frame of phase jitter before the OS sleep's own overshoot. */
uint64_t drak_ticks_us(void);

/* Sleep at least `ms` milliseconds (coarse; for non-pacing
 * waits such as the input-wait and busy-wait loops). */
void drak_sleep_ms(uint32_t ms);

/* Sleep until a drak_ticks_us() deadline, precisely: coarse
 * 1 ms sleeps while more than ~2 ms remain, then a short
 * spin tail, so the wake lands on the deadline instead of up
 * to a millisecond (plus OS overshoot) past it.  A deadline
 * already past returns at once.  No-op while headless or
 * while scripted input is active, exactly as drak_sleep_ms,
 * so deterministic pump-counted runs neither sleep nor spin
 * and their schedules are unchanged. */
void drak_sleep_until_us(uint64_t deadline_us);

/* Sleep inside a pump-only input wait loop (wait-for-release /
 * button waits): the original busy-polled the keyboard
 * ISR state, and the port's pump-only equivalent spun a whole
 * core while a key was held.  A 1 ms sleep there costs at most
 * 1 ms of release latency and changes no game state.  No-op
 * while headless (as drak_sleep_ms) and while scripted input is
 * active, so deterministic runs counted in pumps neither sleep
 * nor change schedule. */
void drak_input_wait_sleep_ms(uint32_t ms);

/* ---- sound (IFGM/OPL2 + PC speaker) ----
 *
 * The platform owns a sound engine: a faithful port of the IFGM
 * driver (INT F0) driving an emulated OPL2 (YM3812), plus a faithful
 * port of the in-engine PC-speaker driver.  The full contract --
 * every driver function, the MUSIC data format, the timer model and
 * the original's quirks -- is documented in
 * port/src/sound/IFGM_CONTRACT.md.
 *
 * Driver selection mirrors the original: at startup the game picks
 * AdLib ('MA') when the IFGM driver is present, else speaker ('MB').
 * The port always has the emulated OPL2, so it is normally 'MA';
 * 'MB' stays available for fidelity and testing.  Only one driver is
 * active at a time.
 *
 * Threading: in SDL2 builds the sequencers are driven from the audio
 * callback, and the command functions below lock the audio device
 * while they run, so the game thread may call them at any time.
 * drak_sound_tick() is for stub/headless builds and tests only (see
 * below).  Call drak_sound_init() after drak_platform_init(). */

/* Driver selectors ('MA' / 'MB', the values the original stores in
 * DS:0x1B0C).  Same values as DK_SOUND_* in sound/sound_engine.h. */
#define DRAK_SOUND_ADLIB 0x4D41
#define DRAK_SOUND_SPEAKER 0x4D42

int drak_sound_init(void);   /* 0 on success, -1 if audio is unavailable */
void drak_sound_shutdown(void);

/* Current driver (DRAK_SOUND_ADLIB / DRAK_SOUND_SPEAKER), or 0 if
 * sound is not initialised. */
int drak_sound_driver(void);

/* Select the driver.  This is a full sound reset: both sequencers
 * are stopped and re-initialised and the loaded banks are dropped
 * (the game reloads the appropriate bank afterwards, as the original
 * does at startup).  The original never switches drivers at runtime. */
void drak_sound_set_driver(int driver);

/* Hand a decoded music bank to the active driver (an ADLM bank for
 * AdLib, a speaker bank for speaker).  The data is COPIED; the
 * caller keeps its buffer.  Returns false if the data fails
 * validation (the previous bank, if any, is kept).  For AdLib this
 * performs the engine's 2aac:017c sequence (AH=06 handoff + AH=04
 * chip reset).  Does not start playback -- the game starts it with
 * drak_sound_music_cmd, exactly like the original's load-bank
 * flow. */
bool drak_sound_load_music_bank(const uint8_t *bank, size_t len);

/* Length in bytes of the currently loaded music bank, or 0 when no
 * bank is loaded (or sound is not initialised).  Test/verification
 * query only; see dk_sound_engine_music_bank_len. */
size_t drak_sound_music_bank_len(void);

/* FNV-1a 64-bit hash of the currently loaded music bank, or 0 when
 * no bank is loaded (or sound is not initialised).
 * Test/verification query only; see
 * dk_sound_engine_music_bank_hash. */
uint64_t drak_sound_music_bank_hash(void);

/* Hand decoded ADLN SFX data to the AdLib driver.  The data is
 * COPIED.  Returns false if the data fails validation, or if the
 * driver is not AdLib (the speaker driver has no separate SFX data:
 * its SFX are patterns in the music bank). */
bool drak_sound_load_sfx_data(const uint8_t *data, size_t len);

/* Music command: IFGM AH=0A in AdLib mode (mask selects channels, 0
 * = all 11; value and cmd are the CX and DX arguments -- see
 * IFGM_CONTRACT.md §3 for the DX bit table), the speaker 2b83:0363
 * command in speaker mode (mask and value ignored there; cmd is the
 * flags word).  Returns the query result: the maximum note counter
 * over non-stopped channels (0xFFFF iff all stopped) when cmd bit
 * 0x10 is set without 0x2000, the volume-reached result (0xFFFF iff
 * all channels are at the target) when 0x10 and 0x2000 are both
 * set, else the (possibly ANDed) mask.  In speaker mode returns the
 * pattern counter when cmd bit 0x10 is set, else 0. */
uint16_t drak_sound_music_cmd(uint16_t mask, uint16_t value, uint16_t cmd);

/* SFX command: IFGM AH=0C in AdLib mode (same DX bit table as AH=0A,
 * except bit 0x0080 starts an SFX -- value is the SFX id -- and
 * there is no fade-interval bit), the speaker 2b83:03ba command in
 * speaker mode (mask ignored; value is the SFX/pattern id, cmd is
 * the flags word).  Returns the query result, as above. */
uint16_t drak_sound_sfx_cmd(uint16_t mask, uint16_t value, uint16_t cmd);

/* Play a song (0-29) through the AdLib SFX layer.  A no-op in
 * speaker mode: the game layer maps songs to speaker patterns there
 * and calls drak_sound_sfx_cmd directly (as the original does). */
void drak_sound_play_song(int song_id);

/* Advance the sequencers by one IFGM tick (18.304 ms).  In SDL2
 * builds the audio callback drives the sequencers and this is a
 * no-op; in stub builds the game or a test calls it to advance the
 * (silent) sequencer, so the music state machine (restart checks,
 * song ends) keeps working headless. */
void drak_sound_tick(void);

#ifdef __cplusplus
}
#endif

#endif /* DRAKKHEN_PLATFORM_H */
