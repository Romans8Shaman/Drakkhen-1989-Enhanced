/* renderer_chunk_loader.c -- 2951:01f6, the .C1 container chunk
 * loader (Stage 2d, 2026-12-05).
 *
 * Own translation unit for the same reason as renderer_loader.c:
 * the helpers and screens tests define test-local recording stubs
 * of dk_eng_FUN_2951_01f6, and a stub only shadows an archive
 * member the link does not already need for another symbol.
 *
 * Original (disassembly 2951:01f6, decompile FUN_2951_01f6):
 *   FUN_2951_01f6(filename_farptr, chunk, dst_farptr)
 * copies the filename, appends ".CC1" when it has no '.', opens
 * it read-only, reads the u16 chunk-table size and the table,
 * seeks to table[chunk], reads the chunk's two big-endian u32
 * sizes (packed, unpacked), reads the packed bytes into the END
 * of the destination buffer, closes, and BPE-decodes in place
 * (2c90:0001) so the unpacked chunk lands at dst.  Returns
 * nonzero when the file opened.
 *
 * Port mapping: the file is read case-insensitively (the
 * central files.c resolver) from the game
 * directory installed by dk_eng_renderer_set_game_dir (the
 * original resolves names against the DOS current directory;
 * main's dk_engine_set_game_dir forwards here, and 11ec/0f5e
 * refresh it from their game_dir parameter).  The chunk is
 * decoded with bpe_container_decode_chunk into a fresh buffer
 * and copied to the resolved destination, bounded by the
 * destination blob's remaining length when the destination is a
 * registered blob (the original trusts the caller's buffer --
 * e.g. the 0x2FDA portrait buffers 14d9 allocates).  An
 * unresolvable destination or missing file is a clean no-op
 * where the original would write through a wild pointer.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "drakkhen/bpe.h"
#include "drakkhen/platform.h"
#include "renderer.h"
#include "renderer_internal.h"

/* The game-dir storage lives in renderer.c (dk_eng_renderer_
 * set_game_dir / dk_eng_renderer_game_dir): this TU must define
 * ONLY dk_eng_FUN_2951_01f6, or the helpers/screens tests'
 * recording stubs of 01f6 collide with it at link time. */

static bool chunk_join_path(char *out, size_t out_len,
                            const char *game_dir, const char *name)
{
    size_t dir_len, name_len, slash;
    if (!game_dir || !name)
        return false;
    /* Stage 61: the name comes from a DGROUP far pointer
     * (corrupt state / crafted data can point it at any
     * string); game files are flat basenames, so a name
     * containing a separator or drive colon -- e.g.
     * "../secret" -- must not escape the game directory. */
    if (!name[0] || strchr(name, '/') || strchr(name, '\\') ||
        strchr(name, ':'))
        return false;
    dir_len = strlen(game_dir);
    name_len = strlen(name);
    slash = (dir_len == 0 || game_dir[dir_len - 1] == '/' ||
             game_dir[dir_len - 1] == '\\') ? 0 : 1;
    if (dir_len + slash + name_len + 1 > out_len)
        return false;
    memcpy(out, game_dir, dir_len);
    if (slash)
        out[dir_len] = '/';
    memcpy(out + dir_len + slash, name, name_len + 1);
    return true;
}

static uint8_t *chunk_load_game_file(const char *name, size_t *out_len)
{
    char path[DRAK_PATH_MAX];

    if (!name)
        return NULL;
    if (!chunk_join_path(path, sizeof(path),
                         dk_eng_renderer_game_dir(), name))
        return NULL;
    return drak_read_file(path, out_len);
}

/* 2951:01f6 -- load chunk `chunk` of the .C1 container named by
 * the filename far pointer (a, b) = (offset, segment) into the
 * destination far pointer `dst`.  Callers: 13ad:092d (party
 * portraits, pers_vga entry 2, chunk = class byte), screens'
 * 11dc:06a6/0863 and friends (building/interior images). */
void dk_eng_FUN_2951_01f6(dk_engine_state_t *st, int a, int b, int chunk,
                          dk_farptr_t dst)
{
    dk_farptr_t name_fp;
    char name[64];
    uint8_t *file;
    size_t file_len = 0;
    uint8_t *decoded;
    size_t decoded_len = 0;
    uint8_t *dst_buf;
    size_t room;

    if (!st)
        return;
    name_fp.offset = (uint16_t)a;
    name_fp.segment = (uint16_t)b;
    /* Stage 51: bounded filename copy -- an unterminated
     * blob/DGROUP string must not strlen past its end.  The
     * cap preserves the old sizeof(name)-5 limit. */
    if (!dk_eng_resolve_farptr_cstr(st, name_fp, name,
                                    sizeof(name) - 5))
        return;
    if (!strchr(name, '.'))
        strcat(name, ".CC1");
    dst_buf = dk_eng_resolve_farptr(st, dst);
    if (!dst_buf)
        return;
    file = chunk_load_game_file(name, &file_len);
    if (!file)
        return;
    decoded = bpe_container_decode_chunk(file, file_len, chunk,
                                         &decoded_len, NULL);
    free(file);
    if (!decoded)
        return;
    /* Bound the copy by the destination's remaining length:
     * registered blobs by their registered length, DGROUP
     * destinations by the state size, and the VGA segment by
     * the 64K draw target (the resolver returns the target base
     * and ignores the offset, so apply it here).  Stage 2o: the
     * old form copied unbounded when the room was unknown --
     * an A000 destination (or any resolver success with no
     * registered length) could be overflowed by a chunk of up
     * to the BPE decoder's 1 MiB cap.  Unknown room now fails
     * closed. */
    {
        size_t dst_len = 0;
        uint8_t *resolved =
            dk_eng_resolve_farptr_len(st, dst, &dst_len);
        if (!resolved || resolved != dst_buf) {
            free(decoded);
            return;
        }
        room = dst_len;
    }
    if (dst.segment == 0xA000u) {
        /* The resolver returns the target base and ignores the
         * offset, so apply it here -- bounded by the target's
         * actual length (Stage 51), not an assumed 64 KiB. */
        if (dst.offset >= room) {
            free(decoded);
            return;
        }
        dst_buf += dst.offset;
        room -= dst.offset;
    }
    if (room == 0) {
        free(decoded);
        return;
    }
    if (decoded_len > room)
        decoded_len = room;
    memcpy(dst_buf, decoded, decoded_len);
    free(decoded);
}
