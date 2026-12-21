/* renderer_file_loader.c -- 2c92:0006, the raw file loader
 * (integration, 2026-12-05).
 *
 * Own translation unit for the same reason as
 * renderer_chunk_loader.c: the renderer test defines a
 * test-local recording stub of dk_eng_FUN_2c92_0006, and a stub
 * only shadows an archive member the link does not already
 * need for another symbol.  This TU defines ONLY that symbol.
 *
 * Original: FUN_2c92_0006(filename_farptr) farmallocs a buffer,
 * reads the whole named file into it, and returns the far
 * pointer (callers: 11ec loads dataext.6in into unk_696e; the
 * palette loader copies 0x300 bytes out of its result and
 * frees it; the font load installs quete.fnt from it -- those
 * two port paths already load their files directly and do not
 * call this).  Nothing in the port reads unk_696e yet (the
 * original reads 5-byte records from it), but the load itself
 * is now faithful instead of a no-op stub.
 *
 * Port mapping: read case-insensitively (the central files.c
 * resolver) from the game directory, register the buffer as a
 * blob, return its far pointer.  Slot-neutral on repeat
 * calls: the previous buffer is unregistered and freed first
 * (the original's caller owned the free; 11ec never frees
 * unk_696e, and the port calls 11ec per fresh state while the
 * registry is process-global -- same pattern as 11ec's own
 * slot-neutral repeat handling).  Missing file returns {0,0}.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "drakkhen/platform.h"
#include "renderer.h"
#include "renderer_internal.h"

static uint8_t *g_2c92_prev_buf;
static dk_farptr_t g_2c92_prev_fp;

static bool file_join_path(char *out, size_t out_len,
                           const char *game_dir, const char *name)
{
    size_t dir_len, name_len, slash;
    if (!game_dir || !name)
        return false;
    /* The name comes from a DGROUP far pointer
     * (corrupt state / crafted data can point it at any
     * string); game files are flat basenames, so a name
     * containing a separator or drive colon -- e.g.
     * "../secret" -- must not escape the game directory. */
    if (!name[0] || strcmp(name, ".") == 0 ||
        strcmp(name, "..") == 0 || strchr(name, '/'))
        return false;
#ifdef _WIN32
    /* Backslash/colon are separator/drive syntax only on
     * Windows; on POSIX they are legal filename characters. */
    if (strchr(name, '\\') || strchr(name, ':'))
        return false;
#endif
    dir_len = strlen(game_dir);
    name_len = strlen(name);
    slash = (dir_len == 0 || game_dir[dir_len - 1] == '/'
#ifdef _WIN32
             || game_dir[dir_len - 1] == '\\'
#endif
             ) ? 0 : 1;
    if (dir_len + slash + name_len + 1 > out_len)
        return false;
    memcpy(out, game_dir, dir_len);
    if (slash)
        out[dir_len] = '/';
    memcpy(out + dir_len + slash, name, name_len + 1);
    return true;
}

static uint8_t *file_load(const char *game_dir, const char *name,
                          size_t *out_len)
{
    char path[DRAK_PATH_MAX];

    if (!name)
        return NULL;
    if (!file_join_path(path, sizeof(path), game_dir, name))
        return NULL;
    return drak_read_file(path, out_len);
}

dk_farptr_t dk_eng_FUN_2c92_0006(dk_engine_state_t *st,
                                 const char *game_dir,
                                 dk_farptr_t name)
{
    char filename[256];
    uint8_t *buf;
    size_t len = 0;
    dk_farptr_t fp = { 0, 0 };

    if (!st)
        return fp;
    if (!dk_eng_resolve_farptr_cstr(st, name, filename,
                                    sizeof(filename)))
        return fp;
    if (!game_dir || !game_dir[0])
        game_dir = dk_eng_renderer_game_dir();
    buf = file_load(game_dir, filename, &len);
    if (!buf || len == 0) {
        free(buf);
        return fp;
    }
    if (g_2c92_prev_buf &&
        dk_eng_renderer_registered_blob(g_2c92_prev_fp) ==
            g_2c92_prev_buf) {
        dk_eng_renderer_unregister_blob(g_2c92_prev_fp);
        free(g_2c92_prev_buf);
    }
    g_2c92_prev_buf = NULL;
    g_2c92_prev_fp = fp;
    fp = dk_eng_renderer_register_blob(buf, len);
    if (fp.segment == 0) {
        free(buf);
        return fp;
    }
    g_2c92_prev_buf = buf;
    g_2c92_prev_fp = fp;
    return fp;
}
