/* renderer_loader.c -- the 2c28:000f bare-.C0 pointer-table loader
 *.
 *
 * This file is its own translation unit on purpose: the renderer
 * test defines a test-local stub of dk_eng_FUN_2c28_000f, and a
 * stub only shadows an archive member the link does not already
 * need.  If the loader lived in renderer_game.c, pulling that
 * object in for 1e21:11ec would drag the real loader along and
 * collide with the test's stub (multiple definition).  See
 * port/src/engine/main_stubs/README.md (one function per file).
 *
 * Filename case is resolved centrally by drak_read_file
 * (files.c); only the join is duplicated here.
 *
 * Conventions: C11, -Wall -Wextra -Werror.  DGROUP access ONLY
 * through dk_engine_state_t fields (passed as `st`) or the
 * dk_eng_resolve_farptr_c helper.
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

/* Join game_dir + name into `out` (world.c's join_game_path). */
static bool loader_join_path(char *out, size_t out_len,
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

/* Read a game file (case resolved by drak_read_file).
 * Returns a malloc'd file image, or NULL. */
static uint8_t *loader_load_game_file(const char *game_dir,
                                      const char *name, size_t *out_len)
{
    char path[DRAK_PATH_MAX];

    if (!game_dir || !name)
        return NULL;
    if (!loader_join_path(path, sizeof(path), game_dir, name))
        return NULL;
    return drak_read_file(path, out_len);
}

/* 2c28:000f -- FUN_2c28_000f: load a bare .C0 pointer-table file.
 *
 * The original (disassembly, Ghidra segment 2c28): takes a filename
 * far pointer (an entry of the DGROUP filename table), copies the
 * name into a 20-byte stack buffer, appends ".CC0" when the name has
 * no '.', opens it read-only (2bf3:002f, mode 0x3ED), reads two
 * big-endian u32s (packed size, unpacked size), farmallocs
 * unpacked+16 bytes, reads the packed bytes into the END of the
 * buffer, closes the file, BPE-decodes in place (2c90:0001), then
 * relocates the offset table at the buffer start: count = first
 * u16 >> 2; each entry (a u32 byte offset into the buffer) is
 * replaced by the normalised far pointer (buffer base + entry).
 * Returns the buffer, or NULL when the open or the allocation
 * fails.
 *
 * All three call sites pass .C0 files: 1055:0a5b loads exte_vga.7c0
 * (entry 3), 13ad:1205 loads inte_vga.7c0 (entry 4 -- the port's
 * 1205 uses main.c's load_pointer_table for it instead), and
 * 1e21:11ec loads resi_vga.6c0 (entry 1).  The "pers_vga loader"
 * name the Wave 2b report gave it is a misreading: 11ec passes
 * entry 1 (resi_vga.6c0), not entry 2 (pers_vga.7c1, a .C1
 * container).  PERS_VGA.7C1's chunk 0 is a 22-entry sprite-frame
 * table, not the table 11ec installs.
 *
 * Port mapping: the file is read through loader_load_game_file
 * and decoded with
 * bpe_decode_bare (the port allocates a fresh buffer instead of
 * decoding in place, so the +16 over-allocation is unnecessary).
 * The relocation writes (offset, blob segment) far pointers: the
 * buffer is registered with the renderer (full decoded length)
 * and each entry becomes (entry value, that segment), which is
 * the port's equivalent of the original's normalised far pointer
 * (the resolvers -- dk_eng_resolve_farptr, dk_scr_resolve_buf,
 * dk_table_entry -- all honour the offset into the registered
 * blob).  The caller (11ec) reuses this registration for
 * unk_4962 instead of registering the 28-byte header again.
 *
 * A .C1 container (or any file whose header does not describe a
 * bare chunk exactly) returns NULL: the original would misread
 * the container header as sizes and corrupt the heap; the port
 * fails cleanly.  Entries past the buffer end, or past the 64K
 * far-pointer window (the INTE table's 0x13830 entry -- that file
 * goes through main.c's load_pointer_table, which reads raw u32
 * offsets), also return NULL. */
uint8_t *dk_eng_FUN_2c28_000f(dk_engine_state_t *st, const char *game_dir,
                              dk_farptr_t name)
{
    char filename[256];
    uint8_t *file;
    size_t file_len = 0;
    uint8_t *decoded;
    size_t decoded_len = 0;
    uint32_t packed;
    uint32_t unpacked;
    uint16_t count;
    dk_farptr_t blob_fp;
    int i;

    if (!st || !game_dir)
        return NULL;
    if (!dk_eng_resolve_farptr_cstr(st, name, filename,
                                    sizeof(filename)))
        return NULL;
    file = loader_load_game_file(game_dir, filename, &file_len);
    if (!file)
        return NULL;
    /* A bare .C0 chunk is exactly [u32be packed][u32be unpacked]
     * [BPE blocks], 8 + packed bytes total.  A .C1 container fails
     * here (its second u32 is the first chunk offset, 0), as does
     * any truncated or padded file. */
    if (file_len < 8) {
        free(file);
        return NULL;
    }
    packed = ((uint32_t)file[0] << 24) | ((uint32_t)file[1] << 16) |
             ((uint32_t)file[2] << 8) | (uint32_t)file[3];
    unpacked = ((uint32_t)file[4] << 24) | ((uint32_t)file[5] << 16) |
               ((uint32_t)file[6] << 8) | (uint32_t)file[7];
    /* Unpacked must hold at least the first 4-byte
     * offset-table entry; 1..3 made dk_eng_read_u16(decoded)
     * read past the decoded allocation. */
    if (packed == 0 || unpacked < 4 || unpacked > (1u << 20) ||
        (size_t)packed + 8 != file_len) {
        free(file);
        return NULL;
    }
    decoded = bpe_decode_bare(file, file_len, &decoded_len, NULL);
    free(file);
    if (!decoded || decoded_len != (size_t)unpacked) {
        free(decoded);
        return NULL;
    }
    /* Relocate the offset table at the buffer start. */
    count = (uint16_t)(dk_eng_read_u16(decoded) >> 2);
    if (count == 0 || (size_t)count * 4 > decoded_len) {
        free(decoded);
        return NULL;
    }
    blob_fp = dk_eng_renderer_register_blob(decoded, decoded_len);
    if (blob_fp.segment == 0) {
        free(decoded);
        return NULL;
    }
    for (i = 0; i < (int)count; i++) {
        size_t at = (size_t)i * 4;
        uint32_t off = (uint32_t)decoded[at] |
                       ((uint32_t)decoded[at + 1] << 8) |
                       ((uint32_t)decoded[at + 2] << 16) |
                       ((uint32_t)decoded[at + 3] << 24);
        dk_farptr_t fp;
        if (off >= decoded_len || off >= 0x10000u) {
            dk_eng_renderer_unregister_blob(blob_fp);
            free(decoded);
            return NULL;
        }
        fp.offset = (uint16_t)off;
        fp.segment = blob_fp.segment;
        dk_eng_farptr_to_bytes(decoded + at, fp);
    }
    return decoded;
}
