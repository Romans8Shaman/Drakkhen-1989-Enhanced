/* helpers.c — Drakkhen engine helpers subsystem ().
 *
 * Record/item/level-up/save-load helpers, string/stat/table utilities.
 * Ported from the original 16-bit DOS engine (DRAKM.01.bin, Turbo C 2.0
 * large model) into portable C11.  Every function carries its original
 * segment:offset and its Ghidra FUN_ name where it was renamed.
 *
 * Rules followed here:
 *   - DGROUP access only through dk_engine_state_t fields (passed as st);
 *     unnamed tables are reached by struct-base byte indexing with the
 *     DS address in a comment (see NOTES.md for the coordinator's list).
 *   - No libc rand, never seeded: dk_rand_n() below is a file-local copy
 *     of the LCG helper (spells.c and scripts.c each have their own).
 *   - File I/O through drak_read_file()/drak_write_file() (platform.h),
 *     which resolve basenames case-insensitively (exact, UPPER,
 *     lower, unique mixed case -- files.c).
 *   - Original quirks/bugs are preserved and marked with QUIRK.
 */
#include "helpers.h"

#include "drakkhen/engine_run.h" /* quit flag / frame cap (load waits) */
#include "drakkhen/platform.h"
#include "drakkhen/qol_settings.h"
#include "drakkhen/qol_wiring.h" /* Pending events */
#include "drakkhen/rng.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Static helpers                                                      */
/* ------------------------------------------------------------------ */

/* A quit request (window close in the 06a7/04f8 drive dialogue)
 * or a reached frame cap cancels the load: the probe loop below
 * must not re-ask a dialogue that now returns abort at once
 * (that re-ask spun tight), and 0d84 must not report the close
 * as a bad file. */
static bool helpers_modal_exit_requested(void)
{
    return dk_engine_quit_requested() ||
           dk_engine_frame_cap_reached();
}

/* Byte-level get/put on an arbitrary base (used for DGROUP tables and
 * record fields that have no named struct field, and to avoid taking
 * the address of packed members). */
static uint16_t get_u16(const void *base, size_t off)
{
    uint16_t v;
    memcpy(&v, (const uint8_t *)base + off, 2);
    return v;
}

static int16_t get_i16(const void *base, size_t off)
{
    int16_t v;
    memcpy(&v, (const uint8_t *)base + off, 2);
    return v;
}

static uint32_t get_u32(const void *base, size_t off)
{
    uint32_t v;
    memcpy(&v, (const uint8_t *)base + off, 4);
    return v;
}

static void put_u16(void *base, size_t off, uint16_t v)
{
    memcpy((uint8_t *)base + off, &v, 2);
}

static void put_u32(void *base, size_t off, uint32_t v)
{
    memcpy((uint8_t *)base + off, &v, 4);
}

static uint16_t bswap16(uint16_t v)
{
    return (uint16_t)(((v & 0xFFu) << 8) | (v >> 8));
}

/* random(n): the engine's own helper — LCG draw modulo n, 0 when n <= 0.
 * (File-local copy; spells.c and scripts.c each have their own.) */
static int dk_rand_n(int n)
{
    if (n <= 0) return 0;
    return (int)(dk_lcg_rand() % (unsigned int)n);
}

/* Join game_dir and a filename into a DRAK_PATH_MAX path (scripts pattern).
 * A NULL or empty game_dir means "the bare name" (a relative path,
 * matching the original's DOS current-directory behaviour).
 * The name must be a plain basename: it comes from the live
 * filename table (or the drk name slots), so a corrupt entry
 * such as "../outside.sav" must not read or write outside the
 * game directory.  Backslash and colon are separators/drive
 * syntax only on Windows; on POSIX they are legal filename
 * characters and stay usable. */
static int join_game_path(char *dst, size_t dst_len, const char *game_dir,
                          const char *name)
{
    size_t dl = game_dir ? strlen(game_dir) : 0;
    size_t nl;
    if (!name || name[0] == '\0' || strcmp(name, ".") == 0 ||
        strcmp(name, "..") == 0 || strchr(name, '/') != NULL)
        return 0;
#ifdef _WIN32
    if (strchr(name, '\\') != NULL || strchr(name, ':') != NULL)
        return 0;
#endif
    nl = strlen(name);
    if (dl == 0) {
        if (nl + 1 > dst_len) return 0;
        memcpy(dst, name, nl + 1);
        return 1;
    }
    if (dl + 1 + nl + 1 > dst_len) return 0;
    memcpy(dst, game_dir, dl);
    dst[dl] = '/';
    memcpy(dst + dl + 1, name, nl + 1);
    return 1;
}

/* Read a game file (drak_read_file resolves the basename
 * case-insensitively -- files.c).  Returns a malloc'd buffer
 * (caller frees) or NULL. */
static uint8_t *dk_read_game_file(const char *game_dir, const char *name,
                                  size_t *out_len)
{
    char path[DRAK_PATH_MAX];

    if (!name || name[0] == '\0') return NULL;
    if (!join_game_path(path, sizeof(path), game_dir, name))
        return NULL;
    return drak_read_file(path, out_len);
}

/* Write a game file (drak_write_file reuses an existing case
 * spelling -- exact, UPPER, lower, unique mixed -- and
 * otherwise creates the name as given).  Returns 1 on success. */
static int dk_write_game_file(const char *game_dir, const char *name,
                              const uint8_t *data, size_t len)
{
    char path[DRAK_PATH_MAX];

    if (!name || name[0] == '\0' || (!data && len != 0)) return 0;
    if (!join_game_path(path, sizeof(path), game_dir, name)) return 0;
    return drak_write_file(path, data, len) ? 1 : 0;
}

/* Resolve a filename-table entry to a host string.  Falls back to the
 * dk_filenames[] constants when the live table is not installed or the
 * entry does not resolve. */
static const char *dk_filename(dk_engine_state_t *st, int idx)
{
    if (idx < 0 || idx >= (int)DK_FILENAME_COUNT) return NULL;
    if (!st) return dk_filenames[idx];
    if (st->filename_table_ptr.segment != 0xA000u) {
        size_t room = 0;
        const uint8_t *tab = dk_eng_resolve_farptr_c_len(
            st, st->filename_table_ptr, &room);
        if (tab && (size_t)idx * 4 + 4 <= room) {
            const char *s = dk_eng_farptr_cstr(
                st, dk_load_farptr(tab + (size_t)idx * 4));
            if (s && s[0] != '\0') return s;
        }
    }
    return dk_filenames[idx];
}

/* Preflight the three save files as a set before any of them
 * is replaced: every target must be writable (not blocked by
 * a directory, a non-regular or read-only file, or ambiguous
 * case spellings) and no two may be the same file through
 * links, where writing each in turn would leave every name
 * holding the last member's bytes. */
static int save_trio_preflight(dk_engine_state_t *st,
                               const char *game_dir)
{
    static const int idx[3] = { DK_FILE_PERSO_SAV, DK_FILE_OBJET_SAV,
                                DK_FILE_ACTIV_SAV };
    char paths[3][DRAK_PATH_MAX];
    int i, j;
    for (i = 0; i < 3; i++) {
        const char *name = dk_filename(st, idx[i]);
        if (!join_game_path(paths[i], sizeof(paths[i]), game_dir,
                            name))
            return 0;
        if (drak_path_replace_state_utf8(paths[i]) == 2)
            return 0;
    }
    for (i = 0; i < 3; i++)
        for (j = i + 1; j < 3; j++)
            if (drak_paths_same_file_utf8(paths[i], paths[j]))
                return 0;
    return 1;
}

/* Monster heap buffer for FUN_1f9d_1126 / the 2d8c table accessors.
 * The original farmallocs 35000 bytes at 1126 and the heap is real
 * memory from then on.  The port registers the buffer as a
 * renderer blob in 1126 itself and stores the blob segment in the
 * heap slots, so building-interior/overlay loads into unk_5988 work
 * before any monster-chunk load (previously segment-0 slots only
 * adopted lazily in 28f9:0009 and those loads no-opped).  Declared
 * here rather than including renderer.h (conflicting signatures).
 * (Divergence: the original leaks the buffer on a second call; the
 * port unregisters, frees and reallocates.) */
extern dk_farptr_t dk_eng_renderer_register_blob(const uint8_t *base,
                                                 size_t len);
extern void dk_eng_renderer_unregister_blob(dk_farptr_t fp);
extern const uint8_t *dk_eng_renderer_registered_blob(dk_farptr_t fp);
extern size_t dk_eng_renderer_blob_remaining(dk_farptr_t fp);
static uint8_t *s_monster_alloc;
static size_t s_monster_len;
static dk_farptr_t s_monster_blob;

/* Resolve a far pointer that names a 4-byte table entry (2d8c accessors).
 * The entry is a u32 BYTE OFFSET into the table, not the entry bytes
 * themselves: the original (2d8c:0004/0048/0085) loads the u32 at
 * table + idx*4 (idx*4 wraps in 16 bits, as the original's BX
 * arithmetic does), adds the table offset, normalises the resulting
 * far pointer, and reads the header bytes AT the target.  So
 * b0 = target[0], b1 = target[1] with target = base + entry.
 * DGROUP tables resolve through dk_eng_farptr_c; segment-0 tables
 * are the 1126 malloc buffer; heap sprite tables resolve through
 * the renderer's blob registry (generation-tagged segments).  Returns 1
 * and fills b0/b1 on success.  (Divergence: the original wraps
 * offsets past the segment end; the port bounds-checks where a
 * length is known and returns 0 instead.) */
static const uint8_t *dk_blob_base(dk_farptr_t fp);

static int dk_table_entry(dk_engine_state_t *st, dk_farptr_t table, int idx,
                          uint8_t *b0, uint8_t *b1)
{
    const uint8_t *base;
    const uint8_t *target;
    size_t table_len;
    uint16_t byte_off;
    uint32_t entry;

    if (table.segment == DK_DGROUP_SEG) {
        base = dk_eng_farptr_c(st, table);
        if (!base) return 0;
        /* Stop at the stack-alias region, which is
         * not game state; the full struct length let a
         * corrupt entry target read header bytes from there. */
        table_len = DK_ENGINE_STACK_ALIAS - (size_t)table.offset;
    } else if (table.segment == 0 && s_monster_alloc) {
        if ((size_t)table.offset >= s_monster_len) return 0;
        base = s_monster_alloc + table.offset;
        table_len = s_monster_len - (size_t)table.offset;
    } else {
        base = dk_blob_base(table);
        if (!base) return 0;
        /* The table farptr names a table INSIDE the blob (e.g.
         * the resi_vga table's entry 1 at +656, installed by
         * 2c28:000f): entries are read at table + idx*4 and the
         * target is table + entry, so the offset belongs on the
         * base -- as the DGROUP and segment-0 branches above
         * already do.  Without it the entries are read from the
         * blob start (the pointer table itself) and the target
         * is a wild pointer once the entries are relocated
         * farptrs. */
        /* The registered length IS known -- use it.
         * The old form left table_len = 0 (unknown) for blob
         * tables and read the entry/target unbounded, so a
         * table offset past the blob end (or a corrupt entry)
         * read wild memory (ASan-proven). */
        table_len = dk_eng_renderer_blob_remaining(table);
        if (table_len == 0) return 0;
        base = base + table.offset;
    }
    /* 16-bit wrap, matching the original's BX arithmetic. */
    byte_off = (uint16_t)((uint16_t)idx * 4u);
    if ((size_t)byte_off + 4u > table_len) return 0;
    entry = (uint32_t)base[byte_off]
        | ((uint32_t)base[byte_off + 1] << 8)
        | ((uint32_t)base[byte_off + 2] << 16)
        | ((uint32_t)base[byte_off + 3] << 24);
    if ((uint64_t)entry + 2u > (uint64_t)table_len) return 0;
    target = base + entry;
    *b0 = target[0];
    *b1 = target[1];
    return 1;
}

/* Heap sprite tables live in blobs registered with the renderer
 * (generation-tagged segment).  Declared here rather than including
 * renderer.h (the two headers declare several symbols with
 * different signatures). */
static const uint8_t *dk_blob_base(dk_farptr_t fp)
{
    return dk_eng_renderer_registered_blob(fp);
}

/* The drk1..drk8 file handles for drk_file_open (13ad:0361).  Each slot
 * holds a whole file read in at open time; reads advance s_drk_pos. */
static uint8_t *s_drk_data[8];
static size_t s_drk_len[8];
static size_t s_drk_pos[8];

/* ------------------------------------------------------------------ */
/* 13ad segment — file loading, message tables, save/load              */
/* ------------------------------------------------------------------ */

/* 13ad:0004 file_loader_init — try drksv (entry 19), else drk7
 * (entry 11); read three single bytes into one local (the third
 * survives) and install the file callback {0x1548, 0x13AD}.
 * Returns the byte, or 0 when neither file can be opened.  (Divergence:
 * a failed open leaves the byte uninitialised in the original; the
 * port returns 0 deterministically.) */
int dk_eng_file_loader_init(dk_engine_state_t *st, const char *game_dir)
{
    const char *name;
    uint8_t *data = NULL;
    size_t len = 0;
    uint8_t b = 0;

    if (!st) return 0;
    st->file_callback_ptr.offset = 0;
    st->file_callback_ptr.segment = 0;
    name = dk_filename(st, DK_FILE_DRKSV);
    if (name) data = dk_read_game_file(game_dir, name, &len);
    if (data && len == 0) {
        free(data);
        data = NULL;
    }
    if (!data) {
        name = dk_filename(st, DK_FILE_DRK7);
        if (name) data = dk_read_game_file(game_dir, name, &len);
    }
    if (data) {
        if (len >= 1) b = data[0];
        if (len >= 2) b = data[1];
        if (len >= 3) b = data[2];
        free(data);
    }
    st->file_callback_ptr.offset = 0x1548;
    st->file_callback_ptr.segment = 0x13AD;
    return (int)b;
}

/* 13ad:00d1 message_table_bases — install the message-table base
 * pointers (all DGROUP far pointers, offsets via offsetof()). */
void dk_eng_message_table_bases(dk_engine_state_t *st, uint8_t flag)
{
    st->boot_flag = flag;
    st->msg_base_ptr_1.offset =
        (uint16_t)offsetof(dk_engine_state_t, msg_base_1);
    st->msg_base_ptr_1.segment = DK_DGROUP_SEG;
    st->msg_base_ptr_3.offset =
        (uint16_t)offsetof(dk_engine_state_t, msg_base_2);
    st->msg_base_ptr_3.segment = DK_DGROUP_SEG;
    st->msg_base_ptr_2.offset =
        (uint16_t)offsetof(dk_engine_state_t, msg_base_3);
    st->msg_base_ptr_2.segment = DK_DGROUP_SEG;
    /* &message_table.entry[N]: the far-pointer slot itself. */
    st->item_names_ptr.offset =
        (uint16_t)(offsetof(dk_engine_state_t, message_table) + 17u * 4u);
    st->item_names_ptr.segment = DK_DGROUP_SEG;
    st->class_names_ptr.offset =
        (uint16_t)(offsetof(dk_engine_state_t, message_table) + 43u * 4u);
    st->class_names_ptr.segment = DK_DGROUP_SEG;
    st->shop_table_ptr.offset =
        (uint16_t)(offsetof(dk_engine_state_t, message_table) + 51u * 4u);
    st->shop_table_ptr.segment = DK_DGROUP_SEG;
}

/* 13ad:00d1 FUN_ alias (screens.h declares this name). */
void dk_eng_FUN_13ad_00d1(dk_engine_state_t *st, int flag)
{
    dk_eng_message_table_bases(st, flag);
}

/* 13ad:0361 drk_file_open — try drk1..drk8 (names at DS:0x05E2, 5 bytes
 * apart) case-insensitively, loading each whole file into a handle
 * slot.  Returns a handle 1..8, or 0 when none opens. */
int dk_eng_drk_file_open(dk_engine_state_t *st, const char *game_dir)
{
    int i;

    if (!st) return 0;
    st->file_callback_ptr.offset = 0;
    st->file_callback_ptr.segment = 0;
    for (i = 0; i < 8; i++) {
        const char *slot = dk_eng_dgroup_ptr_c(st, 0x05E2u + (size_t)i * 5u);
        char slot_name[6];
        char fallback[16]; /* See creator_main.c */
        const char *nm;
        size_t len = 0;
        uint8_t *data;
        /* Each name lives in a 5-byte slot ("drk1" plus NUL);
         * copy it bounded instead of trusting a NUL to exist
         * before the end of DGROUP. */
        slot_name[0] = '\0';
        if (slot) {
            size_t k;
            for (k = 0; k < 5 && slot[k] != '\0'; k++)
                slot_name[k] = slot[k];
            slot_name[k] = '\0';
            if (k == 5)
                slot_name[0] = '\0'; /* unterminated slot */
        }
        nm = slot_name;
        if (nm[0] == '\0') {
            snprintf(fallback, sizeof(fallback), "drk%d", i + 1);
            nm = fallback;
        }
        data = dk_read_game_file(game_dir, nm, &len);
        if (data && len == 0) {
            /* An empty drk file carries no config byte; keep
             * scanning instead of selecting the non-VGA table
             * on a corrupt first file. */
            free(data);
            data = NULL;
        }
        if (data) {
            free(s_drk_data[i]); /* repeat open without close */
            s_drk_data[i] = data;
            s_drk_len[i] = len;
            s_drk_pos[i] = 0;
            st->file_callback_ptr.offset = 0x1548;
            st->file_callback_ptr.segment = 0x13AD;
            return i + 1;
        }
    }
    st->file_callback_ptr.offset = 0x1548;
    st->file_callback_ptr.segment = 0x13AD;
    return 0;
}

/* Read len bytes from a drk_file_open handle (2bf3 read pair in the
 * original).  Returns the number of bytes read. */
size_t dk_eng_drk_file_read(int handle, uint8_t *buf, size_t len)
{
    size_t avail;
    if (handle < 1 || handle > 8 || !s_drk_data[handle - 1]) return 0;
    avail = s_drk_len[handle - 1] - s_drk_pos[handle - 1];
    if (len > avail) len = avail;
    if (len > 0) {
        memcpy(buf, s_drk_data[handle - 1] + s_drk_pos[handle - 1], len);
        s_drk_pos[handle - 1] += len;
    }
    return len;
}

/* Close a drk_file_open handle (2bf3 close in the original). */
void dk_eng_drk_file_close(int handle)
{
    if (handle < 1 || handle > 8) return;
    free(s_drk_data[handle - 1]);
    s_drk_data[handle - 1] = NULL;
    s_drk_len[handle - 1] = 0;
    s_drk_pos[handle - 1] = 0;
}

/* 13ad:086c save_load (CSV: caseD_0) — save the adventure: marshal the
 * party/save-globals/counters into a dk_perso_save_t, XOR-encode it
 * (dk_save_encode, checksum at +0x7C8), write perso.sav (entry 9),
 * then write objet.sav and activ.sav.  Returns 1 only when
 * all three writes succeed.
 * (Divergence: the original XOR-encodes the DGROUP marshal buffer in
 * place (save_marshal_bufptr, DS:0x53F4); the port encodes a stack
 * copy.  Buffer location only.) */
int dk_eng_save_load(dk_engine_state_t *st, const char *game_dir)
{
    dk_perso_save_t sv;
    const char *name;
    int written;

    memset(&sv, 0, sizeof(sv));
    /* byte0 = last_scancode (0749 marshal source, decompile
     * confirmed); byte1 = 0x10 | zone_sub.  In the
     * normal menu flow 0749's 06a7/04f8 drive dialogue has
     * already waited for the Y and F2 releases, so this is 0,
     * as in the original DOS saves; mode -1 (no dialogue)
     * faithfully keeps the held confirm scancode.  Byte0 is
     * discarded on load. */
    sv.flags_byte0 = st->pointer_state.last_scancode;
    sv.zone_flags = (uint8_t)(0x10u | (st->zone_sub & 0x0Fu));
    sv.current_char_index = (uint16_t)st->current_char_index;
    memcpy(&sv.party, st->party_records, sizeof(sv.party));
    memcpy(&sv.globals, &st->save_globals, sizeof(sv.globals));
    memcpy(&sv.member_counters, st->member_counters,
           sizeof(sv.member_counters));
    memcpy(&sv.quest_counters, st->quest_counters, sizeof(sv.quest_counters));
    dk_save_encode((uint8_t *)&sv);

    /* The trio is one save: preflight every member, write the
     * side files first and perso.sav last as the commit point,
     * and report failure when any member cannot be written.
     * Writing perso.sav first and ignoring the side results
     * reported success beside stale or blocked objet/activ
     * files, which the next load then read as current. */
    if (!save_trio_preflight(st, game_dir)) return 0;
    if (!dk_eng_FUN_2645_0db5(st, game_dir)) return 0;
    if (!dk_eng_script_save_active(st, game_dir)) return 0;
    name = dk_filename(st, DK_FILE_PERSO_SAV);
    written = dk_write_game_file(game_dir, name, (const uint8_t *)&sv,
                                 DK_PERSO_SIZE);
    if (!written) return 0;
    /*  (QoL): note the original save so main.c can
     * rotate an autosave at the next top-level frame when
     * autosave_enabled is set (default off: no effect). */
    qol_wiring_note_original_save();
    return 1;
}

/* 13ad:092d FUN_13ad_092d — refresh party portraits: zero 0x20 bytes at
 * DS:0x6098, then for each member whose class/effect byte changed,
 * call the portrait loader (2951:01f6) with filename entry 2, the
 * class byte and the dest farptr from portrait_dest_ptr[i].
 *  (2026-12-05): the 01f6 arguments are now the original's
 * (disassembly 13ad:092d: les bx,[0x60d8] = filename_table_ptr;
 * push es:[bx+0xA], es:[bx+8] = entry 2's far pointer, then the
 * class byte as the chunk index, then portrait_dest_ptr[i]).
 * The port previously passed (DK_FILE_PERS_VGA, 0) = (2, 0), which
 * named no filename at all. */
void dk_eng_FUN_13ad_092d(dk_engine_state_t *st)
{
    int i;

    /* DS:0x6098, 0x20 bytes — covers unk_6096[2] + slot_state_6099. */
    memset((uint8_t *)st + 0x6098, 0, 0x20);
    for (i = 0; i < 4; i++) {
        dk_char_record_t *rec = &st->party_records[i];
        unsigned ci = (unsigned)(rec->class_mask & 0x0Fu);
        uint8_t b;
        dk_farptr_t dst;
        /* QUIRK: class_index_map has 9 entries but the mask can be
         * 0..15; the original reads past the table.  Clamp to the
         * last entry (real party masks are 1/2/4/8). */
        if (ci >= 9) ci = 8;
        b = (uint8_t)(st->class_index_map[ci] |
                      (uint8_t)(rec->effect_flags & 4u));
        if (st->unk_057e[i] != b) {
            size_t tab_room = 0;
            const uint8_t *tab =
                st->filename_table_ptr.segment == 0xA000u
                    ? NULL
                    : dk_eng_resolve_farptr_c_len(
                          st, st->filename_table_ptr, &tab_room);
            st->unk_057e[i] = b;
            memcpy(&dst, (const uint8_t *)st + 0x678Eu + (size_t)i * 4u, 4);
            if (tab && (size_t)DK_FILE_PERS_VGA * 4 + 4 <= tab_room) {
                dk_farptr_t pers = dk_load_farptr(
                    tab + (size_t)DK_FILE_PERS_VGA * 4);
                dk_eng_FUN_2951_01f6(st, (int)pers.offset,
                                     (int)pers.segment, (int)b, dst);
            }
        }
    }
}

/* 13ad:09c7 save_loader — load the adventure.  Steps (see NOTES.md):
 * clear the dialogue panel, probe perso.sav (entry 9), read exactly
 * 0x7CA bytes, XOR-decode, restore party/globals/counters, free and
 * reload script vars, reload the active-script blocks when byte1 has
 * 0x10 set, then re-enter the game (portrait refresh, save-globals
 * flags, main/world/combat/spells re-entry, overlay mode dance).
 * Returns 1 on success, 0 on failure. */
int dk_eng_save_loader(dk_engine_state_t *st, int flag,
                       const char *game_dir)
{
    const char *name;
    uint8_t *raw;
    size_t len = 0;
    dk_perso_save_t sv;
    uint8_t byte1;
    int i;

    dk_eng_FUN_1a4a_041c(st);
    name = dk_filename(st, DK_FILE_PERSO_SAV);
    /* Existence probe loop (13ad:06a7): ask once per probe; abort when
     * the user cancels and no save was ever loaded (unk_1b08 == 0). */
    for (;;) {
        int c;
        if (helpers_modal_exit_requested()) return 0;
        c = dk_eng_FUN_13ad_06a7(st, 0) ? 1 : 0;
        if (c != 0) break;
        if (helpers_modal_exit_requested()) return 0;
        if (st->unk_1b08 == 0) return 0;
    }
    if (!name) return 0;
    raw = dk_read_game_file(game_dir, name, &len);
    if (!raw || len != DK_PERSO_SIZE) {
        free(raw);
        return 0;
    }
    /* The checksum word at +0x7C8 is read and never used (quirk). */
    (void)get_u16(raw, DK_PERSO_CHECKSUM_OFF);
    dk_save_decode(raw);
    /* Copy into a declared struct object before field access
     *: no packed-struct overlay on the malloc'd file
     * image.  Same bytes, same reads. */
    memcpy(&sv, raw, sizeof(sv));
    byte1 = sv.zone_flags;
    /* byte0 is read into a local and immediately overwritten by byte1
     * in the original, so it is discarded on load (quirk). */
    st->zone_sub = (uint8_t)(byte1 & 0x0Fu);
    st->current_char_index = (uint16_t)sv.current_char_index;
    memcpy(st->party_records, sv.party, sizeof(st->party_records));
    memcpy(&st->save_globals, &sv.globals, sizeof(st->save_globals));
    memcpy(st->member_counters, sv.member_counters,
           sizeof(st->member_counters));
    memcpy(st->quest_counters, sv.quest_counters, sizeof(st->quest_counters));

    if (st->unk_1b08 == 0) dk_eng_script_free_vars(st);
    if (!dk_eng_script_load_vars(st, game_dir)) {
        free(raw);
        return 0;
    }
    /* The original tests the 2435:02b9 return value; scripts'
     * dk_eng_script_load_active() returns void, so the port calls
     * load_blocks directly (see NOTES.md). */
    if ((byte1 & 0x10u) == 0 ||
        dk_eng_script_load_blocks(st, game_dir, st->unk_2490 + 0x30Au, 6) != 0) {
        st->file_callback_ptr.offset = 0x1548;
        st->file_callback_ptr.segment = 0x13AD;
        dk_eng_FUN_2a9f_0047(st, (int)st->unk_697c);
        dk_eng_FUN_13ad_092d(st);
        st->save_globals.flag_dd = 0xFF;
        st->save_globals.flag_e1 = 0xFF;
        if (st->unk_1b08 == 1) {
            const char *fn21;
            st->unk_1b08 = 0;
            dk_eng_FUN_1055_0f1e(st);
            fn21 = dk_filename(st, DK_FILE_GAME_AL);
            dk_eng_FUN_1055_0f53(st, fn21);
        }
        dk_eng_turning_handler(st);
        dk_eng_FUN_1055_0bc5(st);
        dk_eng_FUN_1055_015c(st);
        for (i = 0; i < 4; i++) {
            dk_char_record_t *rec = &st->party_records[i];
            rec->effect_flags |= 0x60000000u;
            rec->unk_39 = (uint8_t)(rec->unk_39 | 0x11u);
            rec->class_mask_monster = 0;
            rec->runtime_ptr = st->index_ptr_table[1];
            rec->unk_3e = 0;
        }
        dk_eng_FUN_191b_066d(st);
        /* The decompile (DRAKM_engine.c:3917, FUN_13ad_09c7)
         * derives zone_id = arc_table[clock_a + 1] here, the same
         * expression as 0ebe/015c/dk_engine_load_save_file.  The
         * original stores a word (value < 256, so unk_679f = 0);
         * clock_a > 8 is corrupt-save only and keeps the stale
         * zone_id rather than reading past the table. */
        if (st->save_globals.clock_a < 9) {
            st->zone_id =
                (uint8_t)(st->arc_table[st->save_globals.clock_a + 1]
                          & 0xFFu);
            st->unk_679f[0] = 0;
        }
        dk_set_overlay_mode(0x40);
        dk_eng_FUN_2b66_00e6();
        /* OPEN: FUN_2cec_0008 visible-page -> framebuffer copy omitted
         * (renderer-owned; see NOTES.md). */
        if (flag != 0) dk_eng_FUN_1564_000c(st);
        dk_set_overlay_mode(0);
        st->unk_0486 = 0;
        st->unk_0488 = 1;
        dk_eng_FUN_1f9d_10e1(st);
        dk_eng_FUN_170e_0006(st, (int)st->current_char_index);
        free(raw);
        /*  (QoL): in-game load hook.  main.c polls at
         * the next top-level frame and switches fog sidecar,
         * resets pause/auto-pause baseline and the message
         * log, and re-baselines the autosave zone trigger --
         * the same reset the CLI --load-save path applies. */
        qol_wiring_note_load(game_dir);
        return 1;
    }
    free(raw);
    return 0;
}

/* 13ad:0d84 FUN_13ad_0d84 — load-adventure driver: overlay mode 0x40,
 * clear the file callback, save_loader; on failure show " Load
 * Adventure Aborted" (code 2), on success " Load Adventure Ok"
 * (code 2); restore the callback, play song 0x13 when the sound mode
 * is 'MA', reset the 01ac timer to 100, overlay mode 0. */
void dk_eng_FUN_13ad_0d84(dk_engine_state_t *st, int flag,
                          const char *game_dir)
{
    int ok;

    dk_set_overlay_mode(0x40);
    st->file_callback_ptr.offset = 0;
    st->file_callback_ptr.segment = 0;
    ok = dk_eng_save_loader(st, flag, game_dir);
    if (helpers_modal_exit_requested()) {
        /* Window close in the drive dialogue: restore the
         * callback/overlay and unwind; this is not a load
         * failure, so no "Aborted" line and no 16a4(4). */
        st->file_callback_ptr.offset = 0x1548;
        st->file_callback_ptr.segment = 0x13AD;
        dk_set_overlay_mode(0);
        return;
    }
    if (ok == 0) {
        const char *msg;
        if (st->unk_1b08 == 1) dk_eng_FUN_13ad_16a4(st, 4);
        msg = dk_eng_dgroup_ptr_c(st, 0x068Eu);
        if (!msg) msg = "        Load Adventure Aborted";
        dk_eng_dialogue_line_builder(st, msg, 2);
        st->unk_0486 = 0;
    } else {
        const char *msg = dk_eng_dgroup_ptr_c(st, 0x06ADu);
        if (!msg) msg = "        Load Adventure Ok";
        dk_eng_dialogue_line_builder(st, msg, 2);
    }
    dk_eng_FUN_2a9f_0047(st, (int)st->unk_697c);
    st->file_callback_ptr.offset = 0x1548;
    st->file_callback_ptr.segment = 0x13AD;
    if (st->sound_mode == 0x4D41u) dk_sound_play_song(st, 0x13);
    dk_eng_FUN_1564_01ac(st, 100);
    dk_set_overlay_mode(0);
}

/* 13ad:1548 FUN_13ad_1548 — show a file-related message: pick a message
 * by the extension character (the char after the first '.' within the
 * first 9 characters of the filename), then display it.  Picks:
 *   's' -> msg_base_3[45]; '1' -> message_table[67]; '2' -> [73];
 *   '3' -> [70]; '4' -> [85]; '5' -> [72]; '7' -> [86] (shop flag 0);
 *   '8' -> [83] (shop flag 0); anything else (incl. '6' and shop flag
 *   set) -> [81].  When unk_057e[4] is set, "Hard Disk Problem" is
 *   shown instead and FUN_13ad_16a4(0) is called.  Always returns 1.
 *   (Divergence: an unmatched extension leaves the message
 *   uninitialised in the original; the port defaults to [81].) */
int dk_eng_FUN_13ad_1548(dk_engine_state_t *st, const char *filename)
{
    const char *msg = NULL;
    char ext = '\0';
    int i;

    if (st->unk_057e[4] != 0) {
        const char *hd = dk_eng_dgroup_ptr_c(st, 0x0704u);
        if (!hd) hd = "Hard Disk Problem";
        dk_eng_FUN_13ad_0190(st, hd);
        if (!helpers_modal_exit_requested())
            dk_eng_FUN_13ad_16a4(st, 0);
        return 1;
    }
    for (i = 0; i < 9 && filename[i] != '\0'; i++) {
        if (filename[i] == '.') {
            ext = filename[i + 1];
            break;
        }
    }
    switch (ext) {
    case 's':
        msg = dk_eng_farptr_cstr(st, st->msg_base_3[45]);
        break;
    case '1':
        msg = dk_eng_farptr_cstr(st, st->message_table.entry[67]);
        break;
    case '2':
        msg = dk_eng_farptr_cstr(st, st->message_table.entry[73]);
        break;
    case '3':
        msg = dk_eng_farptr_cstr(st, st->message_table.entry[70]);
        break;
    case '4':
        msg = dk_eng_farptr_cstr(st, st->message_table.entry[85]);
        break;
    case '5':
        msg = dk_eng_farptr_cstr(st, st->message_table.entry[72]);
        break;
    case '7':
        if (st->shop_flag_byte == 0)
            msg = dk_eng_farptr_cstr(st, st->message_table.entry[86]);
        break;
    case '8':
        if (st->shop_flag_byte == 0)
            msg = dk_eng_farptr_cstr(st, st->message_table.entry[83]);
        break;
    default:
        break;
    }
    if (!msg) msg = dk_eng_farptr_cstr(st, st->message_table.entry[81]);
    dk_eng_FUN_13ad_0190(st, msg);
    return 1;
}

/* ------------------------------------------------------------------ */
/* 1564 segment — party/zone utilities                                 */
/* ------------------------------------------------------------------ */

/* 1564:01ac FUN_1564_01ac — set unk_697e and unk_081a to v. */
void dk_eng_FUN_1564_01ac(dk_engine_state_t *st, uint16_t v)
{
    st->unk_697e = v;
    st->unk_081a = v;
}

/* 1564:01ca party_zero_init — zero every party member's
 * class_mask_monster (+0x3B), clear ui_char_flag, and point
 * npc_record_ptrs[0] at DS:0x0816. */
void dk_eng_party_zero_init(dk_engine_state_t *st)
{
    int i;

    for (i = 0; i < 4; i++) st->party_records[i].class_mask_monster = 0;
    st->ui_char_flag = 0;
    st->npc_record_ptrs[0].offset = 0x0816;
    st->npc_record_ptrs[0].segment = DK_DGROUP_SEG;
}

/* ------------------------------------------------------------------ */
/* 1a4a segment — stat/string/item utilities                          */
/* ------------------------------------------------------------------ */

/* 1a4a:001c FUN_1a4a_001c — 1 iff every item id (+0x67) and every
 * magic-item id (+0x97) slot of all 4 party members is 0. */
int dk_eng_FUN_1a4a_001c(dk_engine_state_t *st)
{
    int i, j;

    for (i = 0; i < 4; i++) {
        const dk_char_record_t *rec = &st->party_records[i];
        for (j = 0; j < 8; j++) {
            if (rec->items[j].id != 0) return 0;
            if (rec->magic_items[j].id != 0) return 0;
        }
    }
    return 1;
}

/* 1a4a:00d1 FUN_1a4a_00d1 — copy filename-table entry 13 ("0.7xt")
 * into the shared string buffer unk_59e8, replace its first char with
 * '0' + slot, return the buffer. */
char *dk_eng_FUN_1a4a_00d1(dk_engine_state_t *st, int slot)
{
    const char *name;
    size_t n;
    if (!st) return NULL;
    st->unk_59e8[0] = '\0';
    if (slot < 0 || slot > 9) return (char *)st->unk_59e8;
    name = dk_filename(st, DK_FILE_XT_0);
    if (!name || name[0] == '\0') return (char *)st->unk_59e8;
    n = strlen(name);
    if (n > sizeof(st->unk_59e8) - 1) n = sizeof(st->unk_59e8) - 1;
    memcpy(st->unk_59e8, name, n);
    st->unk_59e8[n] = '\0';
    st->unk_59e8[0] = (uint8_t)('0' + (slot & 0xFF));
    return (char *)st->unk_59e8;
}

/* 1a4a:0114 FUN_1a4a_0114 — load entry `entry` of the.7xt
 * dialogue file for `slot` (filename from 00d1) into `out` (up to
 * 800 bytes).  Returns 1 on success, else 0.  Disassembly
 * (file offset 0xCFB4): the file starts with a big-endian u16
 * offset table (2bf3:0248 reads u16s byte-swapped via 020f); the
 * first offset is the table size in bytes; 0114 reads the table,
 * seeks (2bf3:0004) to table[entry], then reads 800 raw bytes
 * (2bf3:0194).  Callers pass entry reliably: 2435:0f25 pushes its
 * param (bp+0xA), 11dc:1856 pushes its code (bp+6) — Ghidra dropped
 * both.  Defensive divergence: out-of-table entry / out-of-file
 * offset returns 0 and `out` is zero-filled first (the original
 * would seek/read garbage); valid files are byte-identical.
 * Slot is a filename digit (live callers pass 0/1/2);
 * a slot outside 0..9 would wrap 00d1's first byte to a non-digit
 * (255 -> '/'), so it returns 0 instead of opening a mangled
 * name.  A NULL `out` likewise returns 0. */
int dk_eng_FUN_1a4a_0114(dk_engine_state_t *st, const char *game_dir,
                         int slot, uint8_t *out, int entry)
{
    char *name;
    uint8_t *data;
    size_t len = 0;
    size_t n;
    unsigned int table_bytes;
    unsigned int offset;

    dk_eng_FUN_13ad_048d(st, 2);
    if (!out) return 0;
    memset(out, 0, 800);
    if (slot < 0 || slot > 9) return 0;
    name = dk_eng_FUN_1a4a_00d1(st, slot);
    data = dk_read_game_file(game_dir, name, &len);
    if (!data) return 0;
    if (len < 2 || entry < 0) {
        free(data);
        return 0;
    }
    table_bytes = ((unsigned int)data[0] << 8) | data[1];
    if (table_bytes < 2 || (size_t)table_bytes > len ||
        (unsigned int)entry >= table_bytes / 2u) {
        free(data);
        return 0;
    }
    offset = ((unsigned int)data[entry * 2] << 8) | data[entry * 2 + 1];
    /* An entry offset pointing into the offset table
     * itself is corrupt (all 144 shipped entries start at or
     * after table_bytes); the old form returned table bytes as
     * dialogue.  Odd table sizes and short final entries stay
     * accepted, as pinned. */
    if ((size_t)offset < (size_t)table_bytes ||
        (size_t)offset >= len) {
        free(data);
        return 0;
    }
    n = len - offset;
    if (n > 800) n = 800;
    memcpy(out, data + offset, n);
    free(data);
    return 1;
}

/* 1a4a:01e7 FUN_1a4a_01e7 — busy-wait n * 1000 empty iterations.
 * (Preserved as a volatile loop; do NOT replace with sleep — the
 * original's timing is the behaviour.) */
void dk_eng_FUN_1a4a_01e7(dk_engine_state_t *st, int n)
{
    volatile int sink = 0;
    int i, j;
    (void)st;
    for (i = 0; i < n; i++)
        for (j = 0; j < 1000; j++) sink = j;
    (void)sink;
}

/* 1a4a:0461 FUN_1a4a_0461 — far memcpy, ported as libc memcpy.
 * NOTE the argument order is (src, dst, count) — the original
 * Ghidra order, src first. */
void dk_eng_FUN_1a4a_0461(const uint8_t *src, uint8_t *dst, size_t count)
{
    memcpy(dst, src, count);
}

/* 1a4a:044c FUN_1a4a_044c — absolute value (st unused; screens.c calls
 * it with st).  Uses the unsigned trick so INT_MIN is defined. */
int dk_eng_FUN_1a4a_044c(dk_engine_state_t *st, int v)
{
    unsigned u;
    (void)st;
    if (v >= 0) return v;
    u = (unsigned)(-(v + 1)) + 1u;
    return (int)u;
}

/* 1a4a:04a1/04ba/04d3/04ec/0505/051e — stat getters: base stat +
 * signed buff byte at +0x48+i.  (The decompile order is scrambled:
 * 04d3 reads +0x45, 04ec reads +0x44.) */
int dk_eng_FUN_1a4a_04a1(dk_engine_state_t *st, dk_char_record_t *rec)
{
    (void)st;
    return (int)rec->stats[0] + (int)(int8_t)((const uint8_t *)rec)[0x48];
}

int dk_eng_FUN_1a4a_04ba(dk_engine_state_t *st, dk_char_record_t *rec)
{
    (void)st;
    return (int)rec->stats[1] + (int)(int8_t)((const uint8_t *)rec)[0x49];
}

int dk_eng_FUN_1a4a_04d3(dk_engine_state_t *st, dk_char_record_t *rec)
{
    (void)st;
    return (int)rec->stats[3] + (int)(int8_t)((const uint8_t *)rec)[0x4B];
}

int dk_eng_FUN_1a4a_04ec(dk_engine_state_t *st, dk_char_record_t *rec)
{
    (void)st;
    return (int)rec->stats[2] + (int)(int8_t)((const uint8_t *)rec)[0x4A];
}

int dk_eng_FUN_1a4a_0505(dk_engine_state_t *st, dk_char_record_t *rec)
{
    (void)st;
    return (int)rec->stats[4] + (int)(int8_t)((const uint8_t *)rec)[0x4C];
}

int dk_eng_FUN_1a4a_051e(dk_engine_state_t *st, dk_char_record_t *rec)
{
    (void)st;
    return (int)rec->stats[5] + (int)(int8_t)((const uint8_t *)rec)[0x4D];
}

/* 1a4a:060e heal — add amount to hp_cur (byte arithmetic: wraps past
 * 255 — quirk preserved), set effect_flags high 0x4000, then clamp to
 * hp_max by unsigned byte comparison.  The amount is a char in the
 * original (truncated here). */
void dk_eng_heal(dk_engine_state_t *st, dk_char_record_t *rec, int amount)
{
    (void)st;
    rec->hp_cur = (uint8_t)(rec->hp_cur + (int8_t)amount);
    rec->effect_flags |= 0x40000000u;
    if (rec->hp_max < rec->hp_cur) rec->hp_cur = rec->hp_max;
}

/* 1a4a:060e FUN_ alias (spells.c calls this name). */
void dk_eng_FUN_1a4a_060e(dk_engine_state_t *st, dk_char_record_t *rec,
                          int amount)
{
    dk_eng_heal(st, rec, amount);
}

/* 1a4a:06f8 mp_add_clamp — add amount to mp_cur (byte arithmetic,
 * wraps — quirk preserved), set effect_flags high 0x4000, clamp to
 * mp_max by unsigned byte comparison. */
void dk_eng_mp_add_clamp(dk_engine_state_t *st, dk_char_record_t *rec,
                         int amount)
{
    (void)st;
    rec->mp_cur = (uint8_t)(rec->mp_cur + (int8_t)amount);
    rec->effect_flags |= 0x40000000u;
    if (rec->mp_max < rec->mp_cur) rec->mp_cur = rec->mp_max;
}

/* 1a4a:0730 FUN_1a4a_0730 — snprintf "%d" of lo into the shared string
 * buffer unk_59e8 and return it.  (hi is the sign-extension word,
 * redundant.  Divergence: negative values format as "-N" here; the
 * original's divmod produces garbage chars for negatives.) */
char *dk_eng_FUN_1a4a_0730(dk_engine_state_t *st, int lo, int hi)
{
    (void)hi;
    snprintf((char *)st->unk_59e8, sizeof(st->unk_59e8), "%d", lo);
    return (char *)st->unk_59e8;
}

/* 1a4a:07e4 FUN_1a4a_07e4 — *(u16 *)(npc_record_ptrs[faction] + 4)
 * & 0xFF, i.e. the byte at record+4 of the resolved far pointer.
 * Returns 0 when the pointer does not resolve. */
unsigned int dk_eng_FUN_1a4a_07e4(dk_engine_state_t *st, int faction)
{
    const uint8_t *p;
    size_t room = 0;
    if (faction < 0 || faction >= 32) return 0;
    p = dk_eng_resolve_farptr_c_len(st, st->npc_record_ptrs[faction],
                                    &room);
    if (!p || room < 5) return 0; 
    return (unsigned int)p[4];
}

/* 1a4a:07fb fee_scale — if value & mask, value = level * (value & ~mask)
 * (16-bit arithmetic). */
uint16_t dk_eng_fee_scale(dk_engine_state_t *st, dk_char_record_t *rec,
                          uint16_t value, uint16_t mask)
{
    (void)st;
    if ((value & mask) != 0)
        value = (uint16_t)((unsigned)rec->level *
                           (unsigned)(value & (uint16_t)~mask));
    return value;
}

/* 1a4a:0821 pay_richest — deduct (hi,lo) jades from the richest party
 * member.  Ties keep the lowest index; the comparison is high word
 * first, then low (u32 compare).  Returns the member index, or -1
 * (0xFFFF) when the richest cannot afford it (no deduction). */
int dk_eng_pay_richest(dk_engine_state_t *st, uint16_t lo, uint16_t hi)
{
    int best = 0;
    uint32_t best_j;
    uint32_t cost;
    int i;

    best_j = st->party_records[0].jades;
    for (i = 1; i < 4; i++) {
        if (st->party_records[i].jades > best_j) {
            best_j = st->party_records[i].jades;
            best = i;
        }
    }
    cost = ((uint32_t)hi << 16) | (uint32_t)lo;
    if (best_j < cost) return -1;
    st->party_records[best].jades -= cost;
    return best;
}

/* ------------------------------------------------------------------ */
/* 1ad6 segment — party panel drawing                                  */
/* ------------------------------------------------------------------ */

/* 1ad6:0003 FUN_1ad6_0003 — clamp to 0x19 if greater (no lower
 * clamp — quirk). */
int dk_eng_FUN_1ad6_0003(int x)
{
    if (x > 0x19) return 0x19;
    return x;
}

/* 1ad6:0016 FUN_1ad6_0016 — draw one party member's stat bars: rect
 * outline, then HP bar (max color 1, current color 9), the 0537
 * result >> 3 (color 0xB), MP bar (max color 1, current color 4).
 * Panel table at DS:0x1DCC (unk_1da8 + 0x24, 8-byte entries). */
void dk_eng_FUN_1ad6_0016(dk_engine_state_t *st, int idx)
{
    dk_char_record_t *rec;
    int x0, y0, x1, len, v;

    if (idx < 0 || idx > 3) return;
    rec = &st->party_records[idx];
    x0 = (int)get_u16(st, 0x1DCCu + (size_t)idx * 8u);
    y0 = (int)get_u16(st, 0x1DCEu + (size_t)idx * 8u);
    x1 = (int)get_u16(st, 0x1DD0u + (size_t)idx * 8u);
    dk_eng_FUN_2d24_000a(x0, y0, x1 - 1, y0 + 5, 0);
    len = dk_eng_FUN_1ad6_0003((int)rec->hp_max / 10);
    dk_eng_FUN_2cf6_0238(x0, y0 + 1, x0 + len, 1);
    len = dk_eng_FUN_1ad6_0003((int)rec->hp_cur / 10);
    dk_eng_FUN_2cf6_0238(x0, y0 + 1, x0 + len, 9);
    v = dk_eng_FUN_1a4a_0537(st, rec, 0, 0);
    len = dk_eng_FUN_1ad6_0003(v >> 3);
    dk_eng_FUN_2cf6_0238(x0, y0 + 3, x0 + len, 0xB);
    len = dk_eng_FUN_1ad6_0003((int)rec->mp_max / 10);
    dk_eng_FUN_2cf6_0238(x0, y0 + 5, x0 + len, 1);
    len = dk_eng_FUN_1ad6_0003((int)rec->mp_cur / 10);
    dk_eng_FUN_2cf6_0238(x0, y0 + 5, x0 + len, 4);
}

/* 1ad6:0199 FUN_1ad6_0199 — redraw the party panel: blit setup, then
 * per member handle the 0x2000 redraw flag (portrait blit or skull
 * icons, plus worn-ORDINARY-item icons), the 0x4000 stat-bar flag,
 * and the dead/alive panel markers.  (Divergence: the original swaps
 * the framebuffer pointer with the passed buffer and restores it;
 * the port is single-buffer, so the swap is omitted and the a/b
 * arguments are accepted and ignored — their meaning is unknown.
 * See NOTES.md.) */
void dk_eng_FUN_1ad6_0199(dk_engine_state_t *st, dk_farptr_t buf, int a,
                          int b)
{
    int i;
    uint8_t *saved_target;
    size_t saved_target_len;
    uint8_t *dst_buf;

    (void)a;
    (void)b;
    dk_eng_FUN_2ca0_016a(0, 0x13F);
    dk_eng_FUN_2ca0_017d(3, 0x83);
    /* The original swaps frame_buffer_ptr to the passed
     * buffer for the whole function (disassembly 1ad6:0199: the
     * entry saves frame_buffer_ptr at [bp-4]/[bp-2] and stores the
     * passed farptr into DS:0x3DF6/0x3DF8; the epilogue at 1b1fb
     * restores it), so every panel draw lands in the buffer and
     * 11dc:07ac's restore of that buffer cannot resurrect a stale
     * frame.  The port's draws follow the renderer target (blits
     * honour the frame_buffer_ptr farptr, text/fills use
     * g_target), so swap the target to the resolved buffer here
     * and restore it on exit.  This replaces the portrait-column
     * mirror below, which copied the stale framebuffer frame
     * (including the world-selected member's red outline) into
     * the buffer.  Verified safe at load: DGROUP 0x02D8 is 0, so
     * the 2998:0458 gradient in 0bc5 covers only x64-319 and
     * never wipes the portrait column out of the buffer. */
    saved_target = dk_eng_renderer_target();
    saved_target_len = dk_eng_renderer_target_len();
    {
        size_t dst_len = 0;
        dst_buf = dk_eng_resolve_farptr_len(st, buf, &dst_len);
        if (dst_buf != NULL)
            dk_eng_renderer_set_target_len(dst_buf, dst_len);
    }
    st->unk_1d00 = 0;
    for (i = 0; i < 4; i++) {
        dk_char_record_t *rec = &st->party_records[i];
        /* Panel-position table at DS:0x1DF4: 8-byte rect entries
         * (x0, y0, x1, y1); px = x0, py = y1 (decompile: the table
         * pointer advances 4 ints per member, px = entry[0],
         * py = entry[3]).  Fix: the port used 16-byte
         * entries with py at +12, putting members 1-3 in the
         * wrong quadrants / off-panel. */
        int px = (int)get_u16(st, 0x1DF4u + (size_t)i * 8u);
        int py = (int)get_u16(st, 0x1DF4u + (size_t)i * 8u + 6u);
        if ((rec->effect_flags & 0x20000000u) != 0) {
            rec->effect_flags &= ~0x20000000u;
            dk_eng_FUN_2d24_000a(px + 1, py - 0x30, px + 0x1F, py, 0);
            if (rec->hp_cur == 0) {
                dk_eng_FUN_11dc_0756(st, 0x3B, px, py - 8);
                dk_eng_FUN_11dc_0756(st, 0x803B, px, py - 8);
            } else {
                dk_farptr_t src;
                int j;
                memcpy(&src, (const uint8_t *)st + 0x678Eu + (size_t)i * 4u,
                       4);
                dk_eng_FUN_2ca0_0190(0x15, px, py, st->frame_buffer_ptr,
                                     src);
                /* Worn ordinary items (at +0x64, id at +0x67): draw
                 * each one's icon from the 0x1B30/0x1B6B tables. */
                for (j = 0; j < 8; j++) {
                    const dk_item_t *it = &rec->items[j];
                    if (it->id != 0 && (it->flags & 0x80) != 0) {
                        int ix = (int)(int8_t)((const uint8_t *)st)
                                     [0x1B30u + it->id] +
                                 px;
                        int iy = (int)(int8_t)((const uint8_t *)st)
                                     [0x1B6Bu + it->id] +
                                 py;
                        dk_eng_FUN_11dc_0756(st, (int)it->id, ix, iy);
                    }
                }
            }
        }
        if ((rec->effect_flags & 0x40000000u) != 0) {
            rec->effect_flags &= ~0x40000000u;
            dk_eng_FUN_1ad6_0016(st, i);
        }
        if (rec->hp_cur == 0) {
            int x0 = (int)get_u16(st, 0x1DCCu + (size_t)i * 8u);
            int y0 = (int)get_u16(st, 0x1DCEu + (size_t)i * 8u);
            int x1 = (int)get_u16(st, 0x1DD0u + (size_t)i * 8u);
            dk_eng_FUN_2d24_000a(x0, y0, x1 - 1, y0 + 5, 0);
            dk_eng_FUN_2d24_000a(i * 0x10 + 5, 0x41, i * 0x10 + 0xB, 0x43,
                                 0);
            if ((int)st->current_char_index == i) {
                int c = 0;
                while (c < 4 && st->party_records[c].hp_cur == 0) c++;
                if (c < 4 && st->party_records[c].hp_cur != 0) {
                    dk_char_record_t *cur;
                    st->unk_698a = (uint16_t)c;
                    dk_eng_FUN_170e_0006(st, c);
                    cur = dk_eng_char_record(st, st->current_char_ptr);
                    if (cur && cur->class_mask_monster != st->ui_char_flag) {
                        st->event_state = 0;
                        cur->unk_3a = st->ui_char_flag;
                    }
                    dk_eng_FUN_1ad6_0016(st, c);
                }
            }
        } else {
            st->unk_1d00 = 1;
            dk_eng_FUN_2d24_000a(i * 0x10 + 5, 0x41, i * 0x10 + 0xB, 0x43,
                                 (i == (int)st->unk_698a) ? 9 : 0);
        }
    }
    dk_eng_renderer_set_target_len(saved_target,
                                   saved_target_len);
}

/* ------------------------------------------------------------------ */
/* 1b20 segment — inventory                                           */
/* ------------------------------------------------------------------ */

/* 1b20:000a FUN_1b20_000a — sort an 8-item array (6-byte records):
 * ids < 4 are zeroed; adjacent records swap when (id_next - 1) <
 * (id_cur - 1) (signed char arithmetic); the sort-key global
 * unk_54ee is adjusted when the swapped pair straddles it; repeat
 * until no swap.  Then flag 0x10 on the leading records with id > 3
 * and return that count. */
int dk_eng_FUN_1b20_000a(dk_engine_state_t *st, dk_item_t *items, int count)
{
    int swapped, n;

    do {
        int i;
        swapped = 0;
        for (i = 0; i + 1 < count; i++) {
            unsigned int key_cur, key_next;
            if (items[i].id < 4) items[i].id = 0;
            /* Disassembly compares (id-1) as unsigned bytes
             * (jbe): empty id 0 keys 255 and sorts last.  Signed
             * keys left empty slots in front, count 0, and the
             * character-screen item list drew nothing. */
            key_cur = (unsigned int)(uint8_t)(items[i].id - 1u);
            key_next = (unsigned int)(uint8_t)(items[i + 1].id - 1u);
            if (key_next < key_cur) {
                dk_item_t tmp = items[i + 1];
                items[i + 1] = items[i];
                items[i] = tmp;
                swapped = 1;
                if ((int)st->unk_54ee == i)
                    st->unk_54ee = (uint16_t)(st->unk_54ee + 1u);
                else if (i + 1 == (int)st->unk_54ee)
                    st->unk_54ee = (uint16_t)(st->unk_54ee - 1u);
            }
        }
    } while (swapped != 0);
    n = 0;
    while (n < count && items[n].id > 3) {
        items[n].flags |= 0x10;
        n++;
    }
    return n;
}

/* 1b20:0117 FUN_1b20_0117 — sort a record's items (preserving
 * held_weapon_slot via unk_54ee) and its magic items (preserving
 * unk_3f[2] via unk_54ee); results in unk_6752 / unk_6ce6. */
void dk_eng_FUN_1b20_0117(dk_engine_state_t *st, dk_char_record_t *rec)
{
    st->unk_54ee = rec->held_weapon_slot;
    st->unk_6752 =
        (uint16_t)dk_eng_FUN_1b20_000a(st, rec->items, 8);
    rec->held_weapon_slot = (uint8_t)st->unk_54ee;
    /*  (enhanced/qol original-game fix): unk_3f[2] is
     * the selected/worn magic slot in its low 3 bits plus flag
     * bits (0x80 worn).  Tracking the whole byte through the
     * sort never matched a slot index, so a worn item's slot
     * pointer was left pointing at whatever sorted into that
     * position.  Track unk_3f[2] & 7 and preserve the flags. */
    if (rec->unk_3f[2] != 0) {
        st->unk_54ee = (uint16_t)(rec->unk_3f[2] & 7u);
        st->unk_6ce6 =
            (uint16_t)dk_eng_FUN_1b20_000a(st, rec->magic_items, 8);
        rec->unk_3f[2] = (uint8_t)((rec->unk_3f[2] & ~7u) |
                                   ((uint8_t)st->unk_54ee & 7u));
    } else {
        /* No marker present; do not invent slot 7. */
        st->unk_6ce6 =
            (uint16_t)dk_eng_FUN_1b20_000a(st, rec->magic_items, 8);
    }
}

/* 1b20:0173 find_free_magic_slot — first magic slot with id == 0,
 * else -1. */
int dk_eng_find_free_magic_slot(dk_engine_state_t *st,
                                dk_char_record_t *rec)
{
    int i;
    (void)st;
    for (i = 0; i < 8; i++)
        if (rec->magic_items[i].id == 0) return i;
    return -1;
}

/* 1b20:01aa find_free_item_slot — first item slot with id == 0,
 * else -1. */
int dk_eng_find_free_item_slot(dk_engine_state_t *st,
                               dk_char_record_t *rec)
{
    int i;
    (void)st;
    for (i = 0; i < 8; i++)
        if (rec->items[i].id == 0) return i;
    return -1;
}

/* 1b20:01e0 FUN_1b20_01e0 — copy a 6-byte item into the unk_59bc
 * record's item slot, zero the source item, clear its worn bit; OR
 * 0x6000 into the effect_flags high word of both xp_credit_target
 * and the unk_59bc record. */
void dk_eng_FUN_1b20_01e0(dk_engine_state_t *st, dk_item_t *item, int slot)
{
    dk_char_record_t *dst = dk_eng_char_record(st, st->unk_59bc);
    dk_char_record_t *tgt;
    if (!dst) return; /* defensive: the original would fault */
    if (slot < 0 || slot > 7) return; /* item slots are 0..7 */
    dst->items[slot] = *item;
    memset(item, 0, sizeof(*item));
    dst->items[slot].flags &= 0x7F;
    tgt = dk_eng_char_record(st, st->xp_credit_target);
    if (tgt) tgt->effect_flags |= 0x60000000u;
    dst->effect_flags |= 0x60000000u;
}

/* 1b20:0269 FUN_1b20_0269 — magic-item variant of 01e0: copy into the
 * unk_59bc record's magic slot, zero the source, clear its worn bit. */
void dk_eng_FUN_1b20_0269(dk_engine_state_t *st, dk_item_t *item, int slot)
{
    dk_char_record_t *dst = dk_eng_char_record(st, st->unk_59bc);
    if (!dst) return; /* defensive: the original would fault */
    if (slot < 0 || slot > 7) return; /* magic slots are 0..7 */
    dst->magic_items[slot] = *item;
    memset(item, 0, sizeof(*item));
    dst->magic_items[slot].flags &= 0x7F;
}

/* 1b20:02bd FUN_1b20_02bd — place an item in the unk_59bc record's
 * inventory: 1 if placed, 0 with a "no room" dialogue (msg_base_3
 * entry 19) if full.  If the item is a weapon (0x20) and its slot
 * within xp_credit_target's items matches that record's
 * held_weapon_slot, the weapon slot is cleared to 0x7F. */
int dk_eng_FUN_1b20_02bd(dk_engine_state_t *st, dk_item_t *item)
{
    dk_char_record_t *dst = dk_eng_char_record(st, st->unk_59bc);
    int slot;
    if (!dst) return 0; /* defensive: the original would fault */
    slot = dk_eng_find_free_item_slot(st, dst);
    if (slot == -1) {
        const char *msg = dk_eng_farptr_cstr(st, st->msg_base_3[19]);
        dk_eng_dialogue_line_builder(st, msg, 1);
        return 0;
    }
    if ((item->flags & 0x20) != 0) {
        dk_char_record_t *tgt = dk_eng_char_record(st, st->xp_credit_target);
        if (tgt) {
            ptrdiff_t off =
                (const uint8_t *)item - (const uint8_t *)tgt->items;
            if (off >= 0 && off < 48 && (off % 6) == 0 &&
                (int)(off / 6) == (int)tgt->held_weapon_slot)
                tgt->held_weapon_slot = 0x7F;
        }
    }
    dk_eng_FUN_1b20_01e0(st, item, slot);
    return 1;
}

/* 1b20:0360 FUN_1b20_0360 — magic-item variant of 02bd: 1 if placed,
 * 0 on failure (the original returns 0xFF00 — low byte 0). */
int dk_eng_FUN_1b20_0360(dk_engine_state_t *st, dk_item_t *item)
{
    dk_char_record_t *dst = dk_eng_char_record(st, st->unk_59bc);
    int slot;
    if (!dst) return 0; /* defensive: the original would fault */
    slot = dk_eng_find_free_magic_slot(st, dst);
    if (slot == -1) return 0;
    dk_eng_FUN_1b20_0269(st, item, slot);
    return 1;
}

/* 1b20:0395 FUN_1b20_0395 — remove a magic item from a record: if it
 * is worn, remove its effect (28a0:0448); if (power >> 5) == 2 and
 * variant != 0, clear the variant only; else zero the slot, OR
 * 0x6000, re-sort. */
void dk_eng_FUN_1b20_0395(dk_engine_state_t *st, dk_char_record_t *rec,
                          int idx)
{
    dk_item_t *slot;

    /* idx comes from the +0x41 marker byte (& 0x1F) or a slot
     * scan; live values are 0..7, a corrupt marker would zero
     * bytes past the magic-item array. */
    if (idx < 0 || idx > 7) return;
    slot = &rec->magic_items[idx];
    if ((slot->flags & 0x80) != 0)
        dk_eng_FUN_28a0_0448(st, rec, idx, 0);
    if (((slot->power >> 5) == 2) && slot->variant != 0) {
        slot->variant = 0;
    } else {
        memset((uint8_t *)rec + 0x94 + (size_t)idx * 6u, 0, 6);
        rec->effect_flags |= 0x60000000u;
        dk_eng_FUN_1b20_0117(st, rec);
    }
}

/* 1b20:0427 FUN_1b20_0427 — toggle the worn bit of an item slot:
 * refused with a "cannot use" dialogue (msg_base_3 entry 34) when
 * the class mask does not allow it (flags & 0x40 set and no class
 * overlap).  Matching items (group table at DS:0x1C77, masked
 * 0x7F) are unworn; a weapon toggle updates held_weapon_slot.
 * Loop bound is unk_6752. */
void dk_eng_FUN_1b20_0427(dk_engine_state_t *st, dk_char_record_t *rec,
                          int idx)
{
    dk_item_t *it;

    if (idx < 0 || idx > 7) return; /* item slots are 0..7 */
    it = &rec->items[idx];
    uint8_t grp;
    int i;

    if (((rec->class_mask & it->flags & 0x0Fu) == 0) &&
        ((it->flags & 0x40) != 0)) {
        const char *msg = dk_eng_farptr_cstr(st, st->msg_base_3[34]);
        dk_eng_dialogue_line_builder(st, msg, 1);
        return;
    }
    grp = ((const uint8_t *)st)[0x1C77u + it->id];
    for (i = 0; i < (int)st->unk_6752 && i < 8; i++) {
        dk_item_t *cur = &rec->items[i];
        if ((((const uint8_t *)st)[0x1C77u + cur->id] & 0x7F) ==
            (grp & 0x7F)) {
            if (i == idx) {
                cur->flags ^= 0x80;
                if ((cur->flags & 0x20) != 0) {
                    rec->held_weapon_slot = 0x7F;
                    if ((cur->flags & 0x80) != 0)
                        rec->held_weapon_slot = (uint8_t)idx;
                }
                rec->effect_flags |= 0x60000000u;
            } else {
                cur->flags &= 0x7F;
            }
        }
    }
}

/* 1b20:0536 FUN_1b20_0536 — magic-item worn toggle: matching items
 * (group table at DS:0x1C77, signed-char compare) are unworn with
 * their effect removed (28a0:0448); the toggled slot's effect is
 * applied/removed last.  Loop bound is unk_6ce6. */
void dk_eng_FUN_1b20_0536(dk_engine_state_t *st, dk_char_record_t *rec,
                          int idx)
{
    int8_t grp;

    if (idx < 0 || idx > 7) return; /* magic slots are 0..7 */
    grp = (int8_t)((const uint8_t *)st)[0x1C77u + rec->magic_items[idx].id];
    int i;

    for (i = 0; i < (int)st->unk_6ce6 && i < 8; i++) {
        dk_item_t *cur = &rec->magic_items[i];
        if ((int8_t)((const uint8_t *)st)[0x1C77u + cur->id] == grp) {
            if (i == idx) {
                cur->flags ^= 0x80;
            } else if ((cur->flags & 0x80) != 0) {
                cur->flags &= 0x7F;
                dk_eng_FUN_28a0_0448(st, rec, i, 0);
            }
        }
    }
    dk_eng_FUN_28a0_0448(st, rec, idx,
                         (int)(rec->magic_items[idx].flags & 0x80));
}

/* 1b20:05f0 FUN_1b20_05f0 — give an item to party member unk_59b6:
 * sets unk_59bc to that member; when the target is the same faction,
 * dead, or the member is dead, routes to 02bd/0360 and clears the
 * item flag 0x10 on success; otherwise shows a "cannot" message via
 * 03c7 plus dialogue msg_base_3 entry 33.  Returns 1/0.
 * (Divergence: the else-branch message is built by strcpy/strcat with
 * Ghidra-dropped sources in the original — unrecoverable; the port
 * passes "" to 03c7.  See NOTES.md.) */
int dk_eng_FUN_1b20_05f0(dk_engine_state_t *st, int is_ordinary, int slot,
                         dk_item_t *item)
{
    dk_char_record_t *tgt;
    dk_char_record_t *member;
    int ok = 0;

    st->unk_59bc.offset =
        (uint16_t)(offsetof(dk_engine_state_t, party_records) +
                   (uint16_t)st->unk_59b6 * 0x19Au);
    st->unk_59bc.segment = DK_DGROUP_SEG;
    tgt = dk_eng_char_record(st, st->xp_credit_target);
    member = (st->unk_59b6 < 4) ? &st->party_records[st->unk_59b6] : NULL;
    if (tgt && member) {
        if (tgt->class_mask_monster == member->class_mask_monster ||
            tgt->hp_cur == 0 || member->hp_cur == 0)
            ok = 1;
    }
    if (ok) {
        int r;
        if (is_ordinary == 0) {
            if ((item->flags & 0x80) != 0)
                dk_eng_FUN_1b20_0536(st, tgt, slot);
            r = dk_eng_FUN_1b20_0360(st, item);
        } else {
            r = dk_eng_FUN_1b20_02bd(st, item);
        }
        if (r != 0) item->flags &= 0xEF;
        return r;
    } else {
        const char *msg = dk_eng_farptr_cstr(st, st->msg_base_3[33]);
        dk_eng_FUN_1a4a_03c7(st, tgt, "", 0);
        dk_eng_dialogue_line_builder(st, msg, 1);
        return 0;
    }
}

/* 1b20:0f1e FUN_1b20_0f1e — drop an item slot: OR 0x6000, zero the
 * slot, clear held_weapon_slot if it held it, re-sort. */
void dk_eng_FUN_1b20_0f1e(dk_engine_state_t *st, dk_char_record_t *rec,
                         int idx)
{
    if (idx < 0 || idx > 7) return; /* item slots are 0..7 */
    rec->effect_flags |= 0x60000000u;
    memset((uint8_t *)rec + 0x64 + (size_t)idx * 6u, 0, 6);
    if (rec->held_weapon_slot == (uint8_t)idx) rec->held_weapon_slot = 0x7F;
    dk_eng_FUN_1b20_0117(st, rec);
}

/* ------------------------------------------------------------------ */
/* 1c82 segment — level-up and regeneration                            */
/* ------------------------------------------------------------------ */

/* 1c82:036a level_up_routine — gated on effect_flags high 0x800.
 * Threshold starts at xp_thresholds[class_index_map[class_mask & 0xF]]
 * (510/480/660/610); while XP >= threshold and the level counter is
 * below 24, threshold = max(20, 33 - counter) * threshold / 16 and the
 * counter grows.  If the counter equals the current level, nothing
 * changes.  Otherwise: new max MP = mp_class_table[class][0] +
 * mp_class_table[class][1] * counter (clamped 0xFE); the level-up
 * lines are shown (name with code 0xCF, then "<msg_base_3[13]>
 * <level>"); level and level_highest update; max HP += HP/16
 * (clamped 0xFA).
 * (mp_class_table is 9 classes x 2 bytes at DS:0x1BB7 (base at
 * +class*2, per-level at +class*2+1), overlapping
 * class_templates; engine_state.h declares it [18] in a union
 * with class_templates.  The class index is clamped to 3:
 * class_index_map maps masks to the 4 classes, xp_thresholds
 * has 4 entries.) */

/* QoL branch XP awards -- see QOL_IMPROVEMENTS.md.
 * Living = party record with hp_cur!= 0. */
static int qol_living_count(dk_engine_state_t *st, int *max_level)
{
    int i, n = 0, mx = 0;
    for (i = 0; i < 4; i++) {
        dk_char_record_t *m = &st->party_records[i];
        if (m->hp_cur != 0) {
            n++;
            if ((int)m->level > mx) mx = (int)m->level;
        }
    }
    if (max_level) *max_level = mx;
    return n;
}

static void qol_give(dk_engine_state_t *st, dk_char_record_t *rec,
                     uint32_t xp, int max_level)
{
    if (xp == 0) return;
    xp = qol_scale_percent_u32(
        xp, qol_settings_current()->difficulty.xp_percent);
    if (xp == 0) return;
    if (max_level - (int)rec->level > 2)
        xp = xp > 0xFFFFFFFFu - xp / 2 ? 0xFFFFFFFFu
                                        : xp + xp / 2;
    rec->experience = xp > 0xFFFFFFFFu - rec->experience
                          ? 0xFFFFFFFFu : rec->experience + xp;
    dk_eng_level_up(st, rec);
}

void dk_qol_award_combat_xp(dk_engine_state_t *st,
                            dk_char_record_t *attacker, uint32_t xp)
{
    int i, n, max_level;
    uint32_t damage_share, equal_pool, each, remainder;
    int attacker_is_party = attacker >= &st->party_records[0] &&
                            attacker < &st->party_records[4];
    if (!attacker_is_party) {
        attacker->experience += xp;
        return;
    }
    n = qol_living_count(st, &max_level);
    if (n <= 1) {
        /* Sole living member gets full XP even if the attacker
         * (e.g. a lingering spell effect) is dead. */
        for (i = 0; i < 4; i++)
            if (st->party_records[i].hp_cur != 0)
                qol_give(st, &st->party_records[i], xp, max_level);
        return;
    }
    damage_share = xp / 2;
    equal_pool = xp - damage_share;
    each = equal_pool / (uint32_t)n;
    remainder = equal_pool - each * (uint32_t)n;
    for (i = 0; i < 4; i++) {
        dk_char_record_t *m = &st->party_records[i];
        uint32_t award;
        if (m->hp_cur == 0) continue;
        award = each;
        if (m == attacker)
            award += damage_share + remainder;
        else if (attacker->hp_cur == 0 &&
                 damage_share + remainder != 0) {
            /* Dead attacker: damage share to first living
             * member.  Test share+remainder, not
             * share alone -- xp=1 (share 0, remainder 1) used
             * to award nothing at all. */
            award += damage_share + remainder;
            damage_share = 0;
            remainder = 0;
        }
        qol_give(st, m, award, max_level);
    }
}

void dk_qol_award_scripted_xp(dk_engine_state_t *st, uint32_t xp)
{
    int i, n, max_level;
    n = qol_living_count(st, &max_level);
    if (n <= 1) {
        for (i = 0; i < 4; i++)
            if (st->party_records[i].hp_cur != 0)
                qol_give(st, &st->party_records[i], xp, max_level);
        return;
    }
    for (i = 0; i < 4; i++) {
        dk_char_record_t *m = &st->party_records[i];
        if (m->hp_cur != 0)
            qol_give(st, m, xp / 2, max_level);
    }
}

uint32_t dk_qol_next_level_threshold(dk_engine_state_t *st,
                                     dk_char_record_t *rec)
{
    unsigned ci, cls, level;
    uint32_t threshold;
    if (rec->level >= 24) return 0;
    ci = (unsigned)(rec->class_mask & 0x0Fu);
    if (ci >= 9) ci = 8;
    cls = st->class_index_map[ci];
    if (cls >= 4) cls = 3;
    threshold = (uint32_t)st->xp_thresholds[cls] * 3u / 5u;
    for (level = 1; level < (unsigned)rec->level; level++) {
        int divisor = 33 - (int)level;
        if (divisor < 20) divisor = 20;
        threshold = (uint32_t)divisor * threshold / 16u;
    }
    return threshold;
}

void dk_eng_level_up(dk_engine_state_t *st, dk_char_record_t *rec)
{
    unsigned ci, cls;
    uint32_t threshold;
    unsigned level;
    unsigned new_mp, new_hp;
    const char *m13;
    char *num;
    char buf[128];

    if ((rec->effect_flags & 0x08000000u) == 0) return;
    ci = (unsigned)(rec->class_mask & 0x0Fu);
    if (ci >= 9) ci = 8;
    cls = st->class_index_map[ci];
    if (cls >= 4) cls = 3;
    /* QoL: thresholds x0.60 all classes. */
    threshold = (uint32_t)st->xp_thresholds[cls] * 3u / 5u;
    level = 1;
    while (threshold <= rec->experience && level < 24) {
        int divisor = 33 - (int)level;
        if (divisor < 20) divisor = 20;
        threshold = (uint32_t)((uint32_t)divisor * threshold) / 16u;
        level++;
    }
    if ((unsigned)rec->level == level) return;
    new_mp = (unsigned)((const uint8_t *)st)[0x1BB7u + cls * 2u] +
             (unsigned)((const uint8_t *)st)[0x1BB8u + cls * 2u] * level;
    if (new_mp > 0xFEu) new_mp = 0xFEu;
    rec->mp_max = (uint8_t)new_mp;
    dk_eng_dialogue_line_builder(st, rec->name, 0xCF);
    num = dk_eng_FUN_1a4a_0730(st, (int)level, 0);
    m13 = dk_eng_farptr_cstr(st, st->msg_base_3[13]);
    /* The original routes this through 03c7 (which composes
     * "<msg13> <number>"); the screens-form 03c7 name-prefixes, so
     * the port composes the string and shows it directly. */
    snprintf(buf, sizeof(buf), "%s %s", m13 ? m13 : "", num);
    dk_eng_dialogue_line_builder(st, buf, 0);
    rec->level = (uint8_t)level;
    if (rec->level_highest < (uint8_t)level)
        rec->level_highest = (uint8_t)level;
    new_hp = (unsigned)rec->hp_max + (unsigned)rec->hp_max / 16u;
    if (new_hp > 0xFAu) new_hp = 0xFAu;
    rec->hp_max = (uint8_t)new_hp;
}

/* 1c82:0506 FUN_1c82_0506 — weighted stat sum >> 4.  The weight order
 * is scrambled (w0, w1, w3, w2, w4, w5) because the stat getters are
 * called in the order 04a1, 04ba, 04d3, 04ec, 0505, 051e.  The
 * accumulation is 16-bit (16-bit mul/add, final sar $4). */
int dk_eng_FUN_1c82_0506(dk_engine_state_t *st, const uint8_t *weights,
                         dk_char_record_t *rec)
{
    int16_t acc = 0;

    acc = (int16_t)(acc +
                    (int16_t)((dk_eng_FUN_1a4a_04a1(st, rec) - 2) *
                              (int)weights[0]));
    acc = (int16_t)(acc +
                    (int16_t)((dk_eng_FUN_1a4a_04ba(st, rec) - 2) *
                              (int)weights[1]));
    acc = (int16_t)(acc +
                    (int16_t)((dk_eng_FUN_1a4a_04d3(st, rec) - 2) *
                              (int)weights[3]));
    acc = (int16_t)(acc +
                    (int16_t)((dk_eng_FUN_1a4a_04ec(st, rec) - 2) *
                              (int)weights[2]));
    acc = (int16_t)(acc +
                    (int16_t)((dk_eng_FUN_1a4a_0505(st, rec) - 2) *
                              (int)weights[4]));
    acc = (int16_t)(acc +
                    (int16_t)((dk_eng_FUN_1a4a_051e(st, rec) - 2) *
                              (int)weights[5]));
    return acc >> 4;
}

/* 1c82:1392 FUN_1c82_1392 — HP regen: if the countdown (+0x36) is 0,
 * heal by random(2) and reset it to level * -4 - 36 (signed char),
 * halved (unsigned byte >> 1) when effect_flags low word has 0x4000;
 * else decrement the countdown. */
void dk_eng_FUN_1c82_1392(dk_engine_state_t *st, dk_char_record_t *rec)
{
    (void)st;
    if (rec->hp_regen_countdown == 0) {
        int heal = dk_rand_n(2); /* draw always, as original */
        int percent =
            qol_settings_current()->difficulty.regen_percent;
        if (percent > 0)
            dk_eng_FUN_1a4a_060e(st, rec, heal);
        rec->hp_regen_countdown =
            (uint8_t)(int8_t)((int)rec->level * -4 - 36);
        if ((rec->effect_flags & 0x4000u) != 0)
            rec->hp_regen_countdown =
                (uint8_t)(rec->hp_regen_countdown >> 1);
        rec->hp_regen_countdown = (uint8_t)qol_regen_countdown(
            rec->hp_regen_countdown, percent);
    } else {
        rec->hp_regen_countdown--;
    }
}

/* 1c82:1404 FUN_1c82_1404 — MP regen: if the countdown (+0x58) is 0,
 * add 1 MP and reset it to level * -4 + 120 (signed char), halved
 * (unsigned byte >> 1) when effect_flags low word has 0x8000; else
 * decrement the countdown. */
void dk_eng_FUN_1c82_1404(dk_engine_state_t *st, dk_char_record_t *rec)
{
    (void)st;
    if (rec->mp_regen_countdown == 0) {
        int percent =
            qol_settings_current()->difficulty.regen_percent;
        if (percent > 0)
            dk_eng_mp_add_clamp(st, rec, 1);
        rec->mp_regen_countdown =
            (uint8_t)(int8_t)((int)rec->level * -4 + 120);
        if ((rec->effect_flags & 0x8000u) != 0)
            rec->mp_regen_countdown =
                (uint8_t)(rec->mp_regen_countdown >> 1);
        rec->mp_regen_countdown = (uint8_t)qol_regen_countdown(
            rec->mp_regen_countdown, percent);
    } else {
        rec->mp_regen_countdown--;
    }
}

/* 1c82:146c regen_tick — for each living party member, regen HP when
 * below max and MP when below max; then a random(10) draw is made
 * for EVERY member unconditionally (even dead ones — RNG order
 * matters).  When the draw is 0 and a magic item is worn in slot
 * +0x41: if that item's variant is 0, clear +0x41, reduce +0x5E by 4,
 * remove the item (0395) and call world 1564:000c; else decrement
 * the variant. */
void dk_eng_regen_tick(dk_engine_state_t *st)
{
    int i;

    for (i = 0; i < 4; i++) {
        dk_char_record_t *rec = &st->party_records[i];
        if (rec->hp_cur != 0) {
            if (rec->hp_cur < rec->hp_max) dk_eng_FUN_1c82_1392(st, rec);
            if (rec->mp_cur < rec->mp_max) dk_eng_FUN_1c82_1404(st, rec);
        }
        if (dk_rand_n(10) == 0 && (rec->unk_3f[2] & 0x80) != 0) {
            int slot = rec->unk_3f[2] & 0x07; /* magic_items has 8 slots */
            if (rec->magic_items[slot].variant == 0) {
                rec->unk_3f[2] = 0;
                rec->unk_5d[1] = (uint8_t)(rec->unk_5d[1] - 4u);
                dk_eng_FUN_1b20_0395(st, rec, slot);
                dk_eng_FUN_1564_000c(st);
            } else {
                rec->magic_items[slot].variant--;
            }
        }
    }
}

/* ------------------------------------------------------------------ */
/* 1e21 segment — timers, dispel target, blit helpers                 */
/* ------------------------------------------------------------------ */

/* 1e21:0002 FUN_1e21_0002 — decrement unk_1b14; when it reaches 0,
 * call renderer 2998:05c6. */
void dk_eng_FUN_1e21_0002(dk_engine_state_t *st)
{
    if (st->unk_1b14 != 0) {
        st->unk_1b14--;
        if (st->unk_1b14 == 0) dk_eng_FUN_2998_05c6(st);
    }
}

/* 1e21:0240 FUN_1e21_0240 — store the record's DGROUP far pointer at
 * DS:0x57F6 (st->dispel_target_ptr) and set unk_0cd8 to 10.  The
 * reader is renderer 1e21:0466.  (Divergence: the original stores a
 * raw far pointer; the port stores the record's DGROUP offset.  A
 * record outside DGROUP stores offset 0.) */
void dk_eng_FUN_1e21_0240(dk_engine_state_t *st, dk_char_record_t *rec)
{
    uintptr_t diff = (uintptr_t)rec - (uintptr_t)st;
    uint16_t off = (diff < sizeof(*st)) ? (uint16_t)diff : 0;
    st->dispel_target_ptr.offset = off;
    st->dispel_target_ptr.segment = DK_DGROUP_SEG;
    st->unk_0cd8 = 10;
}

/* 1e21:0841 FUN_1e21_0841 — clamp both params to [0x40, 0x13F], then
 * call renderer 2ca0:016a. */
void dk_eng_FUN_1e21_0841(dk_engine_state_t *st, int x, int y)
{
    (void)st;
    if (x < 0x40) x = 0x40;
    if (x > 0x13F) x = 0x13F;
    if (y < 0x40) y = 0x40;
    if (y > 0x13F) y = 0x13F;
    dk_eng_FUN_2ca0_016a(x, y);
}

/* 1e21:0881 FUN_1e21_0881 — clamp both params to [3, 0x82], then call
 * renderer 2ca0:017d. */
void dk_eng_FUN_1e21_0881(dk_engine_state_t *st, int x, int y)
{
    (void)st;
    if (x < 3) x = 3;
    if (x > 0x82) x = 0x82;
    if (y < 3) y = 3;
    if (y > 0x82) y = 0x82;
    dk_eng_FUN_2ca0_017d(x, y);
}

/* 1e21:0b92 FUN_1e21_0b92 — clamp idx to 0..9, blit via 2ca0:0190 with
 * the mode from script_table[11 + idx] (DS:0x1D52) and the sprite at
 * unk_6786/6788, at (x + 0x10, y). */
void dk_eng_FUN_1e21_0b92(dk_engine_state_t *st, int x, int y, int idx)
{
    uint16_t mode;
    dk_farptr_t src;

    if (idx < 0) idx = 0;
    if (idx > 9) idx = 9;
    mode = get_u16(st, 0x1D52u + (size_t)idx * 2u);
    src.offset = st->unk_6786;
    src.segment = st->unk_6788;
    dk_eng_FUN_2ca0_0190((int)mode, x + 0x10, y, st->frame_buffer_ptr, src);
}

/* ------------------------------------------------------------------ */
/* 1f9d segment — monster/record queries and motion                   */
/* ------------------------------------------------------------------ */

/* 1f9d:000b FUN_1f9d_000b — the far pointer at
 * 0x599E + id_table_5990[rec->unk_4e] * 4.  (Divergence: the index byte
 * must be 0..3 in practice; the port returns {0,0} otherwise.) */
dk_farptr_t dk_eng_FUN_1f9d_000b(dk_engine_state_t *st,
                                dk_char_record_t *rec)
{
    dk_farptr_t fp;
    unsigned t;
    fp.offset = 0;
    fp.segment = 0;
    if (rec->unk_4e > 3) return fp;
    t = st->id_table_5990[rec->unk_4e];
    if (t > 3) return fp;
    memcpy(&fp, (const uint8_t *)st + 0x599Eu + (size_t)t * 4u, 4);
    return fp;
}

/* 2f99:004b -- circular doubly-linked-list insert (the sprite
 * chain). The list head is the farptr at DGROUP 0x46D8/0x46DA
 * (st->heap_state_3/4); each node's prev farptr lives at node+8/
 * +0xA and its next farptr at node+0xC/+0xE. If the head is null,
 * the head becomes the node with self-links; otherwise the node
 * is inserted after the head (head->next = node, old_next->prev
 * = node, node->next = old_next, node->prev = head). Returns
 * nothing (the original leaves no meaningful value in AX/DX).
 *  (2026-11-28): this replaces the main_stubs entry that
 * returned {0,0} for a record. The five 1f9d call sites that used
 * it as a sprite lookup actually call 1f9d:000b (near calls
 * Ghidra mis-attributed to 2f99:004b); 004b itself has no live
 * caller in the exercised paths. NOTE: the link fields repurpose
 * a record's bytes +8..+0xF (the port's unk_07[1..4] and
 * effect_flags) while the record is on the list — the original
 * does the same; a record's save image and its runtime list
 * links share those bytes. */
void dk_eng_FUN_2f99_004b(dk_engine_state_t *st, dk_farptr_t node)
{
    uint8_t *node_p;
    uint8_t *head_p;
    uint8_t *next_p;
    dk_farptr_t head;
    dk_farptr_t old_next;
    if (!st)
        return;
    {
        size_t node_len = 0;
        node_p = dk_eng_resolve_farptr_len(st, node, &node_len);
        if (!node_p || node_len < 16)
            return; /* Link fields at +8..+0xF */
    }
    head.offset = st->heap_state_3;
    head.segment = st->heap_state_4;
    if (head.offset == 0 && head.segment == 0) {
        /* Empty list: head = node, self-links. */
        st->heap_state_3 = node.offset;
        st->heap_state_4 = node.segment;
        memcpy(node_p + 8, &node, sizeof(node));
        memcpy(node_p + 12, &node, sizeof(node));
        return;
    }
    {
        size_t head_len = 0;
        head_p = dk_eng_resolve_farptr_len(st, head, &head_len);
        if (!head_p || head_len < 16)
            return;
    }
    memcpy(&old_next, head_p + 12, sizeof(old_next));
    {
        size_t next_len = 0;
        next_p = dk_eng_resolve_farptr_len(st, old_next, &next_len);
        if (next_p && next_len < 12)
            next_p = NULL; /* prev link at +8..+0xB */
    }
    memcpy(head_p + 12, &node, sizeof(node));
    if (next_p)
        memcpy(next_p + 8, &node, sizeof(node));
    memcpy(node_p + 12, &old_next, sizeof(old_next));
    memcpy(node_p + 8, &head, sizeof(head));
}

/* 1f9d:0420 FUN_1f9d_0420 — (int8_t)byte at (unk_194[3] * 0x1C +
 * 0x0D66) (table inside unk_0d60, offset 6). */
int dk_eng_FUN_1f9d_0420(dk_engine_state_t *st, dk_char_record_t *rec)
{
    return (int)(int8_t)((const uint8_t *)st)
        [0x0D66u + (size_t)rec->unk_194[3] * 28u];
}

/* 1f9d:0443 FUN_1f9d_0443 — frame query.  u = unk_194[2], dir =
 * unk_3e.  If u is 10..13, dx/dy come from the 0x1868 table (words at
 * (u-10)*0xE + dir*4 + 2/3) and out_unused = dir; otherwise the frame
 * byte is (int8_t)byte[unk_194[3]*0x1C + 0x0D69], and for u < 14
 * dx/dy/extra are the frame-table bytes at 0x18DA + frame*4, else
 * dx = unk_5818, dy = unk_581a, extra = the frame[2] byte.
 * NOTE: the parameters are in the original's order (extra, dx,
 * dy); spells.c passes (&unused, &dx, &dy).  See NOTES.md. */
void dk_eng_FUN_1f9d_0443(dk_engine_state_t *st, dk_char_record_t *rec,
                          int *out_extra, int *out_dx, int *out_dy)
{
    unsigned u = rec->unk_194[2];
    int dir = rec->unk_3e;
    int8_t frame;

    if (u >= 10 && u <= 13) {
        int i = (int)(u - 10) * 0xE + dir * 4;
        *out_extra = dir;
        *out_dx = (int)get_u16(st, 0x1868u + (size_t)(i + 2) * 2u);
        *out_dy = (int)get_u16(st, 0x1868u + (size_t)(i + 3) * 2u);
        return;
    }
    frame = (int8_t)((const uint8_t *)st)
        [0x0D69u + (size_t)rec->unk_194[3] * 28u];
    if (u < 14) {
        /* The frame byte is signed, so the table offset is signed
         * arithmetic (frame * 4 can be negative). */
        const uint8_t *ftab =
            (const uint8_t *)st + 0x18DA + (int)frame * 4;
        *out_dx = (int)(int8_t)ftab[0];
        *out_dy = (int)(int8_t)ftab[1];
        *out_extra = (int)(int8_t)ftab[2];
    } else {
        const uint8_t *ftab =
            (const uint8_t *)st + 0x18DA + (int)frame * 4;
        *out_dx = (int)st->unk_5818;
        *out_dy = (int)st->unk_581a;
        *out_extra = (int)(int8_t)ftab[2];
    }
}

/* 1f9d:053a FUN_1f9d_053a — initialise a motion record: +0x50 = 1,
 * hp_cur = 0, +0x22 = 8, +0x1C = 0x10 or 0xFFF0 (by random(2)),
 * +0x1E = 0, +0x3C = 2 or 4, +0x40 = 10, +0x3F = 0. */
void dk_eng_FUN_1f9d_053a(dk_engine_state_t *st, dk_char_record_t *rec)
{
    (void)st;
    rec->unk_50 = 1;
    rec->hp_cur = 0;
    rec->unk_1c[6] = 8;
    put_u16(rec, 0x1C, (dk_rand_n(2) == 0) ? 0x0010u : 0xFFF0u);
    put_u16(rec, 0x1E, 0);
    rec->unk_3c[0] = (dk_rand_n(2) == 0) ? 2 : 4;
    rec->unk_3f[1] = 10;
    rec->unk_3f[0] = 0;
}

/* 1f9d:0ca5 FUN_1f9d_0ca5 — motion init variant: random(2) == 0 sets
 * +0x22 = 2, a computed speed into speed_0ca5 and unk_5998 = 0; else
 * +0x22 = 3 and local_4 = (random(0x101) - 0x80) * 4.  Then +0x3C =
 * 4 if local_4 < 0 else 2; *(int*)(rec + 0x1C) = local_4;
 * *(u16*)(rec + 0x1E) = 0xFF00; +0x40 = 10, +0x3F = 0.
 * (The first parameter is a word in the decompile that is never
 * read — a phantom parameter, dropped.) */
void dk_eng_FUN_1f9d_0ca5(dk_engine_state_t *st, dk_char_record_t *rec)
{
    int local_4;

    if (dk_rand_n(2) == 0) {
        uint32_t v;
        rec->unk_1c[6] = 2;
        local_4 = 0;
        /* speed_0ca5 = (uint16_t)(((uint32_t)unk_32[2] * 300 >> 6) + 30) */
        v = ((uint32_t)rec->unk_32[2] * 300u >> 6) + 30u;
        st->speed_0ca5[0] = (uint8_t)(v & 0xFFu);
        st->speed_0ca5[1] = (uint8_t)((v >> 8) & 0xFFu);
        st->unk_5998 = 0;
    } else {
        rec->unk_1c[6] = 3;
        local_4 = (dk_rand_n(0x101) - 0x80) * 4;
    }
    rec->unk_3c[0] = (local_4 < 0) ? 4 : 2;
    put_u16(rec, 0x1C, (uint16_t)local_4);
    put_u16(rec, 0x1E, 0xFF00u);
    rec->unk_3f[1] = 10;
    rec->unk_3f[0] = 0;
}

/* 1f9d:0d4e FUN_1f9d_0d4e — motion init variant: +0x22 = 4; +0x3C =
 * 4/2 and +0x1C = 0x200/0xFE00 by random(2); +0x1E = 0; +0x40 = 10,
 * +0x3F = 0. */
void dk_eng_FUN_1f9d_0d4e(dk_engine_state_t *st, dk_char_record_t *rec)
{
    (void)st;
    rec->unk_1c[6] = 4;
    if (dk_rand_n(2) == 0) {
        rec->unk_3c[0] = 4;
        put_u16(rec, 0x1C, 0x0200u);
    } else {
        rec->unk_3c[0] = 2;
        put_u16(rec, 0x1C, 0xFE00u);
    }
    put_u16(rec, 0x1E, 0);
    rec->unk_3f[1] = 10;
    rec->unk_3f[0] = 0;
}

/* 1f9d:0dc5 FUN_1f9d_0dc5 — 1 iff the int16 at (unk_4e * 2 + 0x57FA)
 * (table inside unk_54f2, offset 0x308) is negative. */
int dk_eng_FUN_1f9d_0dc5(dk_engine_state_t *st, dk_char_record_t *rec)
{
    return (get_i16(st, 0x57FAu + (size_t)rec->unk_4e * 2u) < 0) ? 1 : 0;
}

/* 1f9d:0e92 FUN_1f9d_0e92 — zero +0x22, +0x1E and +0x1C. */
void dk_eng_FUN_1f9d_0e92(dk_engine_state_t *st, dk_char_record_t *rec)
{
    (void)st;
    rec->unk_1c[6] = 0;
    put_u16(rec, 0x1E, 0);
    put_u16(rec, 0x1C, 0);
}

/* 1f9d:1126 FUN_1f9d_1126 — reset the monster pool: zero
 * monster_records, call 1201, malloc 35000 bytes and register it
 * as a blob; unk_599e/unk_5988 = {0, heap_seg},
 * unk_59a2/heap_buffer_ptr = {0x445C, heap_seg}, unk_598e = 0xFFFF.
 * heap_seg is 0 only if the allocation/registration failed. */
void dk_eng_FUN_1f9d_1126(dk_engine_state_t *st)
{
    uint16_t old_seg = s_monster_blob.segment;
    uint16_t heap_seg = 0;

    memset(st->monster_records, 0, sizeof(st->monster_records));
    dk_eng_FUN_1f9d_1201(st);
    /* Unregister only if the slot still names our buffer: the
     * 1055:1190 teardown may already have unregistered it and
     * the registry may have reused the segment since. */
    if (s_monster_alloc && old_seg != 0 &&
        dk_eng_renderer_registered_blob(s_monster_blob) ==
            s_monster_alloc)
        dk_eng_renderer_unregister_blob(s_monster_blob);
    s_monster_blob = (dk_farptr_t){ 0, 0 };
    free(s_monster_alloc);
    s_monster_alloc = malloc(35000);
    s_monster_len = s_monster_alloc ? 35000 : 0;
    if (s_monster_alloc) {
        s_monster_blob = dk_eng_renderer_register_blob(
            s_monster_alloc, s_monster_len);
        heap_seg = s_monster_blob.segment;
    }
    st->unk_599e.offset = 0;
    st->unk_599e.segment = heap_seg;
    st->unk_5988 = st->unk_599e;
    st->unk_59a2.offset = 0x445C;
    st->unk_59a2.segment = heap_seg;
    st->heap_buffer_ptr.offset = 0x445C;
    st->heap_buffer_ptr.segment = heap_seg;
    /* Copies of the old heap pointer follow the new allocation. */
    if (old_seg != 0 && st->unk_5814.segment == old_seg)
        st->unk_5814.segment = heap_seg;
    if (old_seg != 0 && st->unk_581c.segment == old_seg)
        st->unk_581c.segment = heap_seg;
    st->unk_598e = 0xFFFF;
}

/* 1f9d:1201 FUN_1f9d_1201 — unk_5986 = unk_5985 = 0xFF;
 * id_table_5990[0..3] = 0xFF. */
void dk_eng_FUN_1f9d_1201(dk_engine_state_t *st)
{
    int i;
    st->unk_5986 = 0xFF;
    st->unk_5985 = 0xFF;
    for (i = 0; i < 4; i++) st->id_table_5990[i] = 0xFF;
}

/* 1f9d:122b FUN_1f9d_122b — 1 iff a monster of the current faction
 * (class_mask_monster == ui_char_flag) is alive (hp_cur != 0 or
 * unk_50 != 0) and (int8_t)id_table_5990[unk_4e] == param.
 * QUIRK: the original advances its pointer by 0x19A twice per
 * iteration, so it only ever checks monsters 0 and 2. */
int dk_eng_FUN_1f9d_122b(dk_engine_state_t *st, int param)
{
    int i;

    for (i = 0; i < 4; i += 2) {
        const dk_char_record_t *m = &st->monster_records[i];
        if (m->class_mask_monster == st->ui_char_flag &&
            (m->hp_cur != 0 || m->unk_50 != 0) && m->unk_4e <= 3 &&
            (int8_t)st->id_table_5990[m->unk_4e] == param)
            return 1;
    }
    return 0;
}

/* 1f9d:192e FUN_1f9d_192e — count monsters of the given faction that
 * are alive (hp_cur != 0 or unk_50 != 0).  Checks all 4 records. */
int dk_eng_FUN_1f9d_192e(dk_engine_state_t *st, int flag)
{
    int n = 0;
    int i;

    for (i = 0; i < 4; i++) {
        const dk_char_record_t *m = &st->monster_records[i];
        if ((int)m->class_mask_monster == flag &&
            (m->hp_cur != 0 || m->unk_50 != 0))
            n++;
    }
    return n;
}

/* 1f9d:1f99 FUN_1f9d_1f99 — set rec_a's direction (+0x3C): 4/2 if
 * |dx| > |dy| (by sprite-x/y byte differences, unsigned), else 1/3. */
void dk_eng_FUN_1f9d_1f99(dk_engine_state_t *st, dk_char_record_t *rec_a,
                         dk_char_record_t *rec_b)
{
    int dx, dy;

    dx = dk_eng_FUN_1a4a_044c(st, (int)rec_a->sprite_x - (int)rec_b->sprite_x);
    dy = dk_eng_FUN_1a4a_044c(st, (int)rec_a->sprite_y - (int)rec_b->sprite_y);
    if (dx > dy)
        rec_a->unk_3c[0] = (rec_a->sprite_x > rec_b->sprite_x) ? 4 : 2;
    else
        rec_a->unk_3c[0] = (rec_a->sprite_y > rec_b->sprite_y) ? 1 : 3;
}

/* 1f9d:25c5 FUN_1f9d_25c5 — call 053a, then *(int*)(rec + 0x1E) =
 * -(random(10) + 10), +0x22 = 7. */
void dk_eng_FUN_1f9d_25c5(dk_engine_state_t *st, dk_char_record_t *rec)
{
    int32_t v;
    dk_eng_FUN_1f9d_053a(st, rec);
    /* NOTE: 053a draws first (two random(2)); this draw comes after. */
    v = -(int32_t)(dk_rand_n(10) + 10);
    put_u32(rec, 0x1E, (uint32_t)v);
    rec->unk_1c[6] = 7;
}

/* 1f9d:2d17 FUN_1f9d_2d17 — far-pointer table lookup: outer =
 * *(farptr*)(0x1828 + unk_194[2] * 4); inner = *(farptr*)(runtime_ptr);
 * k = *(u16*)(inner + unk_3e * 2); return *(u16*)(outer + k * 2).
 * LOW CONFIDENCE (garbled decompile); returns 0 when a pointer does
 * not resolve or the read would leave DGROUP. */
uint16_t dk_eng_FUN_1f9d_2d17(dk_engine_state_t *st, dk_char_record_t *rec)
{
    dk_farptr_t outer_fp;
    const uint8_t *outer;
    const uint8_t *inner_base;
    dk_farptr_t inner_fp;
    const uint8_t *inner;
    size_t outer_off, inner_off;
    uint16_t k;

    memcpy(&outer_fp, (const uint8_t *)st + 0x1828u +
                         (size_t)rec->unk_194[2] * 4u,
           4);
    outer = dk_eng_farptr_c(st, outer_fp);
    if (!outer) return 0;
    inner_base = dk_eng_farptr_c(st, rec->runtime_ptr);
    if (!inner_base) return 0;
    memcpy(&inner_fp, inner_base, 4);
    inner = dk_eng_farptr_c(st, inner_fp);
    if (!inner) return 0;
    inner_off = (size_t)(inner - (const uint8_t *)st);
    if (inner_off + (size_t)rec->unk_3e * 2u + 2u > sizeof(*st)) return 0;
    k = get_u16(inner, (size_t)rec->unk_3e * 2u);
    outer_off = (size_t)(outer - (const uint8_t *)st);
    if (outer_off + (size_t)k * 2u + 2u > sizeof(*st)) return 0;
    return get_u16(outer, (size_t)k * 2u);
}

/* 1f9d:3363 FUN_1f9d_3363 — 1 iff effect_flags low word bit 0x200 is
 * clear. */
int dk_eng_FUN_1f9d_3363(dk_engine_state_t *st, dk_char_record_t *rec)
{
    (void)st;
    return ((rec->effect_flags & 0x200u) == 0) ? 1 : 0;
}

/* 1f9d:3385 FUN_1f9d_3385 — 1 iff effect_flags low word bit 0x400 is
 * clear. */
int dk_eng_FUN_1f9d_3385(dk_engine_state_t *st, dk_char_record_t *rec)
{
    (void)st;
    return ((rec->effect_flags & 0x400u) == 0) ? 1 : 0;
}

/* 1f9d:33a7 FUN_1f9d_33a7 — 0 if unk_194[3] is 0x1E, 0x1D, '9', ':',
 * '7' or '%', else 1. */
int dk_eng_FUN_1f9d_33a7(dk_engine_state_t *st, dk_char_record_t *rec)
{
    uint8_t v = rec->unk_194[3];
    (void)st;
    if (v == 0x1E || v == 0x1D || v == '9' || v == ':' || v == '7' ||
        v == '%')
        return 0;
    return 1;
}

/* ------------------------------------------------------------------ */
/* 2435 segment — magic-item creation                                  */
/* ------------------------------------------------------------------ */

/* 2435:0515 spawn_rect_centre — *x = (rect[idx].x1 - rect[idx].x0)/2
 * + rect[idx].x0 + 0x40; *y = rect[idx].y1 + 3. */
void dk_eng_spawn_rect_centre(dk_engine_state_t *st, int idx, int *x,
                              int *y)
{
    const dk_zone_rect_t *r;
    if (idx < 0 || idx > 7) {
        *x = 0;
        *y = 0;
        return;
    }
    r = &st->monster_spawn_rects[idx];
    *x = ((int)r->x1 - (int)r->x0) / 2 + (int)r->x0 + 0x40;
    *y = (int)r->y1 + 3;
}

/* 2435:0680 FUN_2435_0680 — bounding box around a sprite:
 * (sprite_x - 0xC, sprite_y - 0x14) to (sprite_x + 0xC, sprite_y + 8). */
void dk_eng_FUN_2435_0680(dk_engine_state_t *st, dk_char_record_t *rec,
                          int *x0, int *y0, int *x1, int *y1)
{
    (void)st;
    *x0 = (int)rec->sprite_x - 0xC;
    *y0 = (int)rec->sprite_y - 0x14;
    *x1 = (int)rec->sprite_x + 0xC;
    *y1 = (int)rec->sprite_y + 8;
}

/* 2435:06cf make_magic_item — if the record is alive, scan the
 * magic_item_points buffer (4-byte entries, unk_6d7a of them) for a point
 * inside the 0680 box (UNSIGNED comparisons — the box wraps to huge
 * values when sprite_x < 12 or sprite_y < 20, so nothing matches).
 * On a hit, set unk_1d04 = kind, unk_1d06 = entry[2], return 1.
 * Returns 0 otherwise.  (Divergence: the original returns
 * local_c & 0xFF00 when the loop completes and uninitialised garbage
 * when hp_cur == 0; the port returns 0 in both cases.) */
int dk_eng_make_magic_item(dk_engine_state_t *st, dk_char_record_t *rec,
                           int kind)
{
    int x0, y0, x1, y1;
    unsigned i;

    if (rec->hp_cur == 0) return 0;
    dk_eng_FUN_2435_0680(st, rec, &x0, &y0, &x1, &y1);
    /* The buffer holds 10 points; the renderer caps the count
     * there, a corrupt larger count would scan past it. */
    for (i = 0; i < (unsigned)st->unk_6d7a &&
                i < sizeof(st->magic_item_points) / 4u; i++) {
        const uint8_t *e = (const uint8_t *)st + 0x6CBCu + (size_t)i * 4u;
        if ((unsigned)x0 <= e[0] && e[0] <= (unsigned)x1 &&
            (unsigned)y0 <= e[1] && e[1] <= (unsigned)y1) {
            st->unk_1d04 = (uint16_t)kind;
            st->unk_1d06 = e[2];
            return 1;
        }
    }
    return 0;
}

/* 2435:076d build_magic_item — build a magic item into a free slot:
 * type < 6 required; slot flags 0x0F; type 0 forces arg 0; power =
 * (type << 5) | arg; type 4 forces spell 0xFF; variant = spell;
 * id = magictype_to_id[type]; price/qty 0; re-sort.  Returns 1/0. */
int dk_eng_build_magic_item(dk_engine_state_t *st, dk_char_record_t *rec,
                            int type, int arg, int spell)
{
    int slot;
    dk_item_t *it;

    if (type < 0 || type >= 6) return 0;
    slot = dk_eng_find_free_magic_slot(st, rec);
    if (slot == -1) return 0;
    it = &rec->magic_items[slot];
    it->flags = 0x0F;
    if (type == 0) arg = 0;
    it->power = (uint8_t)((type << 5) | arg);
    if (type == 4) spell = 0xFF;
    it->variant = (uint8_t)spell;
    it->id = st->magictype_to_id[type];
    it->price = 0;
    it->qty = 0;
    dk_eng_FUN_1b20_0117(st, rec);
    return 1;
}

/* 2435:0815 give_item — copy a 6-byte catalog item into a free item
 * slot, set the qty byte (low byte of qty only), re-sort.  Returns
 * 1 if a slot was found, 0 otherwise. */
int dk_eng_give_item(dk_engine_state_t *st, dk_char_record_t *rec,
                     const dk_item_t *item, int qty)
{
    int slot;

    slot = dk_eng_find_free_item_slot(st, rec);
    if (slot == -1) return 0;
    rec->items[slot] = *item;
    rec->items[slot].qty = (uint8_t)qty;
    dk_eng_FUN_1b20_0117(st, rec);
    return 1;
}

/* ------------------------------------------------------------------ */
/* 2645 segment — script save writers                                  */
/* ------------------------------------------------------------------ */

/* 2645:0db5 FUN_2645_0db5 — write objet.sav (entry 8): the script
 * variable buffer (DK_OBJET_SIZE bytes) whose byte count is the u32
 * at buf+4.  The buffer is owned by scripts; the port reaches it
 * through dk_eng_script_objet_data().  Returns 1 on success, 0 when
 * the buffer is unavailable (the original returns 1 unconditionally
 * — divergence). */
int dk_eng_FUN_2645_0db5(dk_engine_state_t *st, const char *game_dir)
{
    size_t len = 0;
    const uint8_t *data = dk_eng_script_objet_data(st, &len);
    const char *name;
    size_t n;

    if (!data || len == 0) return 0;
    /* The byte count lives at +4; a short buffer has none. */
    n = len >= 8 ? (size_t)get_u32(data, 4) : len;
    if (n == 0 || n > len) n = len;
    if (n > DK_OBJET_SIZE) n = DK_OBJET_SIZE;
    name = dk_filename(st, DK_FILE_OBJET_SAV);
    return dk_write_game_file(game_dir, name, data, n);
}

/* 2645:0f67 script_save_blocks — write activ.sav (entry 7) from a
 * far-pointer table (count entries): each block's first word x 2 is
 * its byte count and the data far pointer is at block+6.  Returns
 * 1 on success.  (The original returns void and writes the blocks
 * one by one through a file handle; the port accumulates and writes
 * once.) */
int dk_eng_script_activ_image(dk_engine_state_t *st,
                              const uint8_t *table, int count,
                              uint8_t out[360], size_t *len_out)
{
    uint8_t image[360];
    size_t total = 0;
    int i;

    /* Fail-closed ACTIV bounds (mirror of load_blocks):
     * exactly 6 groups totalling exactly 360 bytes, every
     * block header and data buffer inside DGROUP.  On any
     * violation nothing is produced -- *len_out is 0 and
     * `out` is untouched, never a partial image -- so a
     * corrupt group table cannot truncate activ.sav to a
     * size the loader rejects, or over-read into it.  The
     * image is built in a local buffer and copied out only
     * once complete.  Split out of
     * dk_eng_script_save_blocks so the QoL save-slot marshal
     * can build the ACTIV image in memory; the file writer
     * below is byte-identical to before. */
    if (len_out) *len_out = 0;
    if (!st || !table || !out || count != 6) return 0;
    for (i = 0; i < count; i++) {
        dk_farptr_t block_fp;
        const uint8_t *block;
        dk_farptr_t data_fp;
        const uint8_t *data;
        size_t n;

        memcpy(&block_fp, table + (size_t)i * 4u, 4);
        if (block_fp.segment != DK_DGROUP_SEG ||
            (size_t)block_fp.offset + 10u > DK_ENGINE_DGROUP_SIZE)
            return 0;
        block = dk_eng_farptr_c(st, block_fp);
        if (!block) return 0;
        n = (size_t)get_u16(block, 0) * 2u;
        memcpy(&data_fp, block + 6, 4);
        if (data_fp.segment != DK_DGROUP_SEG ||
            (size_t)data_fp.offset + n > DK_ENGINE_DGROUP_SIZE ||
            total + n > 360u)
            return 0;
        data = dk_eng_farptr_c(st, data_fp);
        if (!data) return 0;
        if (n > 0) {
            memcpy(image + total, data, n);
            total += n;
        }
    }
    if (total != 360u) return 0;
    memcpy(out, image, total);
    if (len_out) *len_out = total;
    return 1;
}

int dk_eng_script_save_blocks(dk_engine_state_t *st, const char *game_dir,
                              const uint8_t *table, int count)
{
    uint8_t buf[360];
    size_t total = 0;
    const char *name;

    if (!dk_eng_script_activ_image(st, table, count, buf, &total))
        return 0;
    name = dk_filename(st, DK_FILE_ACTIV_SAV);
    return dk_write_game_file(game_dir, name, buf, total);
}

/* ------------------------------------------------------------------ */
/* 298a segment — packed-data transforms                               */
/* ------------------------------------------------------------------ */

/* 298a:000c FUN_298a_000c — packed-data transform: a tangle of
 * byte-swapped u16 copies with sentinel-0 termination; processes
 * groups until a 0 word and returns a count.  Literal transcription
 * of the decompile.  LOW CONFIDENCE.  Its only caller is the
 * 13ad:1675 loader, which ignores the return value. */
int dk_eng_FUN_298a_000c(uint8_t *p)
{
    uint8_t *pi5 = p;
    uint8_t *pi9 = NULL;
    int n = 0;
    uint8_t *pi6 = p + 2;
    uint16_t v = dk_load_u16(p);

    for (;;) {
        uint8_t *pi8, *pi7;
        int k;

        dk_store_u16(pi5, bswap16(v));
        dk_store_u16(pi5 + 2, bswap16(dk_load_u16(pi6)));
        pi8 = pi5 + 6;
        dk_store_u16(pi5 + 4, bswap16(dk_load_u16(pi6 + 2)));
        for (;;) {
            pi7 = pi6 + 6;
            v = bswap16(dk_load_u16(pi6 + 4));
            pi9 = pi8 + 2;
            dk_store_u16(pi8, v);
            if (v == 0) break;
            pi8 = pi8 + 4;
            dk_store_u16(pi9, bswap16(dk_load_u16(pi7)));
            pi6 = pi6 + 4;
        }
        for (k = 8; k != 0; k--) {
            uint8_t *pi2 = pi9;
            uint8_t *pi1 = pi7;
            pi9 = pi9 + 2;
            pi7 = pi7 + 2;
            dk_store_u16(pi2, dk_load_u16(pi1));
        }
        for (;;) {
            pi8 = pi7 + 2;
            v = bswap16(dk_load_u16(pi7));
            pi5 = pi9 + 2;
            dk_store_u16(pi9, v);
            if (v == 0) break;
            pi7 = pi7 + 4;
            v = dk_load_u16(pi8);
            pi9 = pi9 + 4;
            dk_store_u16(pi5, bswap16(v));
        }
        pi6 = pi7 + 4;
        v = dk_load_u16(pi8);
        if (v == 0) break;
        n++;
    }
    dk_store_u16(pi5, 0);
    dk_store_u16(pi9 + 4, bswap16(dk_load_u16(pi6)));
    return n;
}


/* Bounded 298a:000c (see helpers.h).  Offset form of
 * the literal transcription above; each load/store is checked
 * against len before it happens. */
static int bounded_load(const uint8_t *p, size_t len, size_t off,
                        uint16_t *out)
{
    if (off + 2u > len) return 0;
    *out = dk_load_u16(p + off);
    return 1;
}

static int bounded_store(uint8_t *p, size_t len, size_t off,
                         uint16_t v)
{
    if (off + 2u > len) return 0;
    dk_store_u16(p + off, v);
    return 1;
}

int dk_eng_FUN_298a_000c_bounded(uint8_t *p, size_t len)
{
    size_t pi5 = 0, pi6 = 2, pi8 = 0, pi7 = 0, pi9 = 0;
    int n = 0;
    uint16_t v, t;
    if (!p || !bounded_load(p, len, 0, &v)) return -1;
    for (;;) {
        int k;
        if (!bounded_store(p, len, pi5, bswap16(v))) return -1;
        if (!bounded_load(p, len, pi6, &t)) return -1;
        if (!bounded_store(p, len, pi5 + 2, bswap16(t))) return -1;
        pi8 = pi5 + 6;
        if (!bounded_load(p, len, pi6 + 2, &t)) return -1;
        if (!bounded_store(p, len, pi5 + 4, bswap16(t))) return -1;
        for (;;) {
            pi7 = pi6 + 6;
            if (!bounded_load(p, len, pi6 + 4, &t)) return -1;
            v = bswap16(t);
            pi9 = pi8 + 2;
            if (!bounded_store(p, len, pi8, v)) return -1;
            if (v == 0) break;
            pi8 = pi8 + 4;
            if (!bounded_load(p, len, pi7, &t)) return -1;
            if (!bounded_store(p, len, pi9, bswap16(t))) return -1;
            pi6 = pi6 + 4;
        }
        for (k = 8; k != 0; k--) {
            size_t pi2 = pi9;
            size_t pi1 = pi7;
            pi9 = pi9 + 2;
            pi7 = pi7 + 2;
            if (!bounded_load(p, len, pi1, &t)) return -1;
            if (!bounded_store(p, len, pi2, t)) return -1;
        }
        for (;;) {
            pi8 = pi7 + 2;
            if (!bounded_load(p, len, pi7, &t)) return -1;
            v = bswap16(t);
            pi5 = pi9 + 2;
            if (!bounded_store(p, len, pi9, v)) return -1;
            if (v == 0) break;
            pi7 = pi7 + 4;
            if (!bounded_load(p, len, pi8, &v)) return -1;
            pi9 = pi9 + 4;
            if (!bounded_store(p, len, pi5, bswap16(v))) return -1;
        }
        pi6 = pi7 + 4;
        if (!bounded_load(p, len, pi8, &v)) return -1;
        if (v == 0) break;
        n++;
    }
    if (!bounded_store(p, len, pi5, 0)) return -1;
    if (!bounded_load(p, len, pi6, &t)) return -1;
    if (!bounded_store(p, len, pi9 + 4, bswap16(t))) return -1;
    return n;
}

/* 298a:005d FUN_298a_005d — in-place stride-3 u16 copy, byte-swapping
 * every 3rd word.  Do-while: runs once even when count is 0. */
void dk_eng_FUN_298a_005d(uint8_t *p, int count)
{
    int i;
    if (count <= 0) return; /* port guard: crafted count 0 */

    for (i = 0; i < count; i++)
        dk_store_u16(p + 6*i + 4,
                     bswap16(dk_load_u16(p + 6*i + 4)));
}

/* 298a:007b FUN_298a_007b — in-place stride-2 u16 copy, byte-swapping
 * every 2nd word. */
void dk_eng_FUN_298a_007b(uint8_t *p, int count)
{
    int i;
    if (count <= 0) return; /* port guard: crafted count 0 */

    for (i = 0; i < count; i++)
        dk_store_u16(p + 4*i, bswap16(dk_load_u16(p + 4*i)));
}

/* 298a:0098 FUN_298a_0098 — in-place u16 copy, byte-swapping every
 * word. */
void dk_eng_FUN_298a_0098(uint8_t *p, int count)
{
    int i;
    if (count <= 0) return; /* port guard: crafted count 0 */

    for (i = 0; i < count; i++)
        dk_store_u16(p + 2*i, bswap16(dk_load_u16(p + 2*i)));
}

/* 298a:00b4 FUN_298a_00b4 — bubble sort of (x, y) int16 pairs by x,
 * swapping both words of the pair.  Byte-pointer form:
 * the pairs live in DGROUP scratch, so word access goes through the
 * memcpy accessors. */
void dk_eng_FUN_298a_00b4(uint8_t *points, int count)
{
    int swapped;

    if (count <= 1) return;
    do {
        uint8_t *p = points;
        int i;
        swapped = 0;
        for (i = count - 1; i != 0; i--) {
            if (dk_load_i16(p + 4) < dk_load_i16(p)) {
                int16_t tx = dk_load_i16(p + 4);
                int16_t ty = dk_load_i16(p + 6);
                swapped = 1;
                dk_store_i16(p + 4, dk_load_i16(p));
                dk_store_i16(p + 6, dk_load_i16(p + 2));
                dk_store_i16(p, tx);
                dk_store_i16(p + 2, ty);
            }
            p += 4;
        }
    } while (swapped != 0);
}

/* ------------------------------------------------------------------ */
/* 2c5b / 2c7c / 2d8c — rect test, byte swap, table accessors          */
/* ------------------------------------------------------------------ */

/* 2c5b:0000 FUN_2c5b_0000 — rect overlap: 0 if r2 is strictly left,
 * above, or right/below r1, else 1.  Rects are int16[4] {x0,y0,x1,y1}. */
int dk_eng_FUN_2c5b_0000(const int16_t *r1, const int16_t *r2)
{
    if (r2[2] < r1[0] || r2[3] < r1[1] || r1[2] < r2[0] || r1[3] < r2[1])
        return 0;
    return 1;
}

/* 2c7c:000a FUN_2c7c_000a — byte-swap: returns the swapped VALUE,
 * does not modify in place. */
uint16_t dk_eng_FUN_2c7c_000a(const uint8_t *p)
{
    return bswap16(dk_load_u16(p));
}

/* 2d8c:0004 FUN_2d8c_0004 — entry = table + idx*4; return entry[0]
 * << 4.  (The decompile's "& 0xF" rendering is a far-pointer
 * normalisation artefact.) */
int dk_eng_FUN_2d8c_0004(dk_engine_state_t *st, int idx, dk_farptr_t table)
{
    uint8_t b0, b1;
    if (!dk_table_entry(st, table, idx, &b0, &b1)) return 0;
    return (int)b0 << 4;
}

/* 2d8c:0048 FUN_2d8c_0048 — entry = table + idx*4; return entry[1]. */
uint8_t dk_eng_FUN_2d8c_0048(dk_engine_state_t *st, int idx, dk_farptr_t table)
{
    uint8_t b0, b1;
    if (!dk_table_entry(st, table, idx, &b0, &b1)) return 0;
    return b1;
}

/* 2d8c:0085 FUN_2d8c_0085 — entry = table + idx*4; *w = entry[0] << 4;
 * *h = ((entry[0] >> 4) << 8) | entry[1]. */
void dk_eng_FUN_2d8c_0085(dk_engine_state_t *st, int sprite,
                          dk_farptr_t table, int *w_out, uint16_t *h_out)
{
    uint8_t b0, b1;
    if (!dk_table_entry(st, table, sprite, &b0, &b1)) {
        *w_out = 0;
        *h_out = 0;
        return;
    }
    *w_out = (int)b0 << 4;
    *h_out = (uint16_t)(((b0 >> 4) << 8) | b1);
}
