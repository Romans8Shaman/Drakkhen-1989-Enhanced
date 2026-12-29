/* qol_saves.c -- see drakkhen/qol_saves.h. */

#include "drakkhen/qol_saves.h"
#include "drakkhen/platform.h" /*  UTF-8/atomic */

#include <errno.h>
#include <stdint.h>
#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Mkdir/stat/fopen/remove/rename all go through the
 * UTF-8 platform wrappers (wide APIs + long paths on Windows,
 * atomic MoveFileExW replace instead of remove-then-rename). */

static const char *const k_perso = "PERSO.SAV";
static const char *const k_objet = "OBJET.SAV";
static const char *const k_activ = "ACTIV.SAV";
static const char *const k_meta = "META.TXT";

/* ------------------------------------------------------------------ */
/* Slots                                                               */
/* ------------------------------------------------------------------ */

dk_qol_slot_t dk_qol_slot_manual(int index)
{
    dk_qol_slot_t s;
    s.kind = DK_QOL_SLOT_MANUAL;
    s.index = index;
    return s;
}

dk_qol_slot_t dk_qol_slot_quick(void)
{
    dk_qol_slot_t s;
    s.kind = DK_QOL_SLOT_QUICK;
    s.index = 1;
    return s;
}

dk_qol_slot_t dk_qol_slot_auto(int index)
{
    dk_qol_slot_t s;
    s.kind = DK_QOL_SLOT_AUTO;
    s.index = index;
    return s;
}

dk_qol_slot_t dk_qol_slot_backup(void)
{
    dk_qol_slot_t s;
    s.kind = DK_QOL_SLOT_BACKUP;
    s.index = 1;
    return s;
}

bool dk_qol_slot_valid(dk_qol_slot_t slot)
{
    switch (slot.kind) {
    case DK_QOL_SLOT_MANUAL:
        return slot.index >= 1 && slot.index <= DK_QOL_MANUAL_SLOTS;
    case DK_QOL_SLOT_QUICK:
        return true;
    case DK_QOL_SLOT_AUTO:
        return slot.index >= 1 && slot.index <= DK_QOL_AUTO_SLOTS;
    case DK_QOL_SLOT_BACKUP:
        return true;
    }
    return false;
}

dk_qol_slot_t dk_qol_slot_from_list_index(int list_index)
{
    if (list_index >= 0 && list_index < DK_QOL_MANUAL_SLOTS)
        return dk_qol_slot_manual(list_index + 1);
    if (list_index == DK_QOL_MANUAL_SLOTS)
        return dk_qol_slot_quick();
    if (list_index > DK_QOL_MANUAL_SLOTS &&
        list_index < DK_QOL_TOTAL_SLOTS)
        return dk_qol_slot_auto(list_index - DK_QOL_MANUAL_SLOTS);
    return dk_qol_slot_manual(0); /* invalid sentinel */
}

const char *dk_qol_saves_result_str(dk_qol_save_result_t result)
{
    switch (result) {
    case DK_QOL_SAVE_OK: return "ok";
    case DK_QOL_SAVE_ERR_INVALID: return "invalid argument";
    case DK_QOL_SAVE_ERR_NOT_FOUND: return "save not found";
    case DK_QOL_SAVE_ERR_BAD_SIZE: return "save file has wrong size";
    case DK_QOL_SAVE_ERR_PATH_TOO_LONG: return "path too long";
    case DK_QOL_SAVE_ERR_IO: return "I/O error";
    }
    return "unknown error";
}

/* ------------------------------------------------------------------ */
/* Paths                                                               */
/* ------------------------------------------------------------------ */

static bool join_path(char *buf, size_t buf_len, const char *dir,
                      const char *name)
{
    size_t dir_len;
    int n;
    if (!dir || dir[0] == '\0' || !name || name[0] == '\0')
        return false;
    dir_len = strlen(dir);
    /* '/' is accepted by Windows file APIs as well as POSIX.
     * A trailing backslash is a separator only on Windows; on
     * POSIX it is part of the directory name. */
    if (dir[dir_len - 1] == '/'
#ifdef _WIN32
        || dir[dir_len - 1] == '\\'
#endif
        )
        n = snprintf(buf, buf_len, "%s%s", dir, name);
    else
        n = snprintf(buf, buf_len, "%s/%s", dir, name);
    return n >= 0 && (size_t)n < buf_len;
}

/* Join a slot member name, resolving an existing entry under
 * a different case spelling (a lowercase stock save in the
 * base directory is slot 1, exactly as the engine loaders
 * resolve it; the exact-name join used to report that slot
 * empty and a save created a second trio beside it). */
static bool member_path(char *buf, size_t buf_len, const char *dir,
                        const char *name)
{
    char resolved[DK_QOL_PATH_MAX];
    if (!join_path(buf, buf_len, dir, name))
        return false;
    if (drak_resolve_path_case_insensitive(buf, resolved,
                                           sizeof(resolved)) &&
        strlen(resolved) < buf_len)
        memcpy(buf, resolved, strlen(resolved) + 1);
    return true;
}

dk_qol_save_result_t dk_qol_saves_slot_dir(const char *base_dir,
                                           dk_qol_slot_t slot,
                                           char *buf, size_t buf_len)
{
    char sub[32];
    if (!base_dir || !base_dir[0] || !buf || buf_len == 0 ||
        !dk_qol_slot_valid(slot))
        return DK_QOL_SAVE_ERR_INVALID;
    if (slot.kind == DK_QOL_SLOT_MANUAL && slot.index == 1) {
        /* Legacy: slot 1 is the stock trio in the base itself. */
        if (strlen(base_dir) >= buf_len)
            return DK_QOL_SAVE_ERR_PATH_TOO_LONG;
        memcpy(buf, base_dir, strlen(base_dir) + 1);
        return DK_QOL_SAVE_OK;
    }
    if (slot.kind == DK_QOL_SLOT_MANUAL)
        (void)snprintf(sub, sizeof(sub), "slot%d", slot.index);
    else if (slot.kind == DK_QOL_SLOT_QUICK)
        (void)snprintf(sub, sizeof(sub), "quicksave");
    else if (slot.kind == DK_QOL_SLOT_BACKUP)
        (void)snprintf(sub, sizeof(sub), "pre-load-backup");
    else
        (void)snprintf(sub, sizeof(sub), "autosave%d", slot.index);
    if (!join_path(buf, buf_len, base_dir, sub))
        return DK_QOL_SAVE_ERR_PATH_TOO_LONG;
    /* An existing slot directory under a different case
     * spelling is this slot, as with the member files: a save
     * copied back as Slot2/ or QUICKSAVE/ (a Windows zip, a
     * hand rename) was reported empty and the next write
     * created a second slot2/ beside it.  Only a directory
     * resolves this way; a stray file named Slot2 does not
     * block creating the real slot2/. */
    {
        char resolved[DK_QOL_PATH_MAX];
        bool is_dir = false;
        if (drak_resolve_path_case_insensitive(buf, resolved,
                                               sizeof(resolved)) &&
            strlen(resolved) < buf_len &&
            drak_stat_utf8(resolved, &is_dir, NULL, NULL) &&
            is_dir)
            memcpy(buf, resolved, strlen(resolved) + 1);
    }
    return DK_QOL_SAVE_OK;
}

dk_qol_save_result_t dk_qol_saves_slot_fog_path(
    const char *base_dir, dk_qol_slot_t slot,
    char *buf, size_t buf_len)
{
    char dir[DK_QOL_PATH_MAX];
    dk_qol_save_result_t r =
        dk_qol_saves_slot_dir(base_dir, slot, dir, sizeof(dir));
    if (r != DK_QOL_SAVE_OK)
        return r;
    if (!buf || buf_len == 0)
        return DK_QOL_SAVE_ERR_INVALID;
    if (!member_path(buf, buf_len, dir, "PERSO.SAV.qol-map.bin"))
        return DK_QOL_SAVE_ERR_PATH_TOO_LONG;
    return DK_QOL_SAVE_OK;
}

/* Create one directory level; success if it exists afterwards. */
static bool ensure_dir(const char *path)
{
    bool is_dir = false;
    if (drak_mkdir_utf8(path))
        return true;
    return drak_stat_utf8(path, &is_dir, NULL, NULL) && is_dir;
}

/* ------------------------------------------------------------------ */
/* File helpers                                                        */
/* ------------------------------------------------------------------ */

/* Exact-size read.  Missing file and wrong size are distinct. */
static dk_qol_save_result_t read_exact(const char *path, uint8_t *out,
                                       size_t size)
{
    FILE *f;
    size_t got;
    int extra;
    /* Only regular files: opening a FIFO planted as a save
     * member blocks until a writer appears. */
    f = drak_fopen_regular_read_utf8(path);
    if (!f)
        return drak_path_exists_utf8(path)
                   ? DK_QOL_SAVE_ERR_IO
                   : DK_QOL_SAVE_ERR_NOT_FOUND;
    got = fread(out, 1, size, f);
    if (got != size) {
        bool bad = ferror(f) != 0;
        (void)fclose(f);
        return bad ? DK_QOL_SAVE_ERR_IO : DK_QOL_SAVE_ERR_BAD_SIZE;
    }
    extra = fgetc(f); /* one byte too many is also a bad size */
    if (extra != EOF) {
        (void)fclose(f);
        return DK_QOL_SAVE_ERR_BAD_SIZE;
    }
    if (ferror(f)) {
        (void)fclose(f);
        return DK_QOL_SAVE_ERR_IO;
    }
    (void)fclose(f);
    return DK_QOL_SAVE_OK;
}

static bool file_exact_size(const char *path, size_t size)
{
    uint64_t got = 0;
    return drak_stat_utf8(path, NULL, &got, NULL) &&
           got == (uint64_t)size;
}

/* Write to a uniquely named temp beside the final
 * file, created exclusively ("wbx").  The fixed "<name>.tmp"
 * opened with "wb" clobbered any pre-existing user file of
 * that name and followed a planted symlink, overwriting its
 * target and then renaming the link itself into place as the
 * save (proven; qol_map.c fixed the same shape in,
 * saves/settings were missed).  An existing "<name>.tmp" --
 * regular file, symlink or stale leftover -- is now skipped
 * for "<name>.tmp.1", ".2",... and never touched.  On
 * success the chosen path is in tmp_out (the caller renames
 * it and owns cleanup); on failure nothing we created is
 * left behind.  Names after the first are pid+counter
 * unique, so planted/stale ".tmp.N" files cannot exhaust
 * the ladder. */
static bool write_all_tmp(const char *final_path,
                          char *tmp_out, size_t tmp_len,
                          const void *data, size_t size)
{
    static unsigned long counter;
    int attempt;
    for (attempt = 0; attempt < 100; attempt++) {
        FILE *f;
        bool ok;
        /* First try the plain "<name>.tmp"; after that a
         * pid+counter name no planted or stale-leftover file
         * can predict.  The old ".tmp.1" .. ".tmp.99" ladder
         * was exhaustible: 100 planted names per member (or
         * 100 interrupted saves) made every later slot write
         * fail for good. */
        int n = attempt == 0
                    ? snprintf(tmp_out, tmp_len, "%s.tmp",
                               final_path)
                    : snprintf(tmp_out, tmp_len, "%s.tmp.%ld-%lu",
                               final_path,
#ifdef _WIN32
                               (long)_getpid(),
#else
                               (long)getpid(),
#endif
                               counter++);
        if (n < 0 || (size_t)n >= tmp_len)
            return false;
        f = drak_fopen_utf8(tmp_out, "wbx");
        if (!f) {
            /* Only an existing name is worth another try; a
             * read-only/full directory fails every name. */
            if (errno != EEXIST)
                return false;
            continue;
        }
        ok = size == 0 || fwrite(data, 1, size, f) == size;
        /* Sync before the rename, as the central atomic writer
         * does, so a crash cannot rename a save whose bytes
         * never reached storage. */
        if (ok && !drak_sync_file(f))
            ok = false;
        if (fclose(f) != 0)
            ok = false;
        if (!ok)
            (void)drak_remove_utf8(tmp_out);
        return ok;
    }
    return false;
}

/* Atomic on both (rename / MoveFileExW). */
static bool rename_replace(const char *tmp_path, const char *path)
{
    return drak_replace_utf8(tmp_path, path);
}

/* ------------------------------------------------------------------ */
/* Metadata                                                            */
/* ------------------------------------------------------------------ */

static void sanitize_label(const char *label, char *out, size_t out_len)
{
    size_t i, o = 0;
    if (!label)
        label = "";
    for (i = 0; label[i] && o + 1 < out_len; i++) {
        char c = label[i];
        if (c == '\n' || c == '\r' || c == '\t')
            c = ' ';
        out[o++] = c;
    }
    out[o] = '\0';
}

static void parse_perso_meta(const uint8_t perso_raw[DK_PERSO_SIZE],
                             dk_qol_slot_meta_t *meta)
{
    uint8_t decoded[DK_PERSO_SIZE];
    dk_perso_save_t save;
    int i;
    memcpy(decoded, perso_raw, DK_PERSO_SIZE);
    dk_save_decode(decoded);
    /* memcpy into the packed struct, per save.h guidance. */
    memcpy(&save, decoded, sizeof(save));
    meta->zone = save.globals.zone;
    meta->zone_sub = save.zone_flags & 0x0F;
    meta->xp_total = 0;
    meta->level_max = 0;
    for (i = 0; i < DK_PARTY_SIZE; i++) {
        const dk_char_record_t *rec = &save.party[i];
        memcpy(meta->names[i], rec->name, 7);
        meta->names[i][6] = '\0';
        meta->xp_total += rec->experience;
        if (rec->level > meta->level_max)
            meta->level_max = rec->level;
        meta->hp_cur[i] = rec->hp_cur;
        meta->hp_max[i] = rec->hp_max;
    }
}

static void read_meta_file(const char *path, dk_qol_slot_meta_t *meta)
{
    char line[256];
    FILE *f;
    size_t total = 0;
    /* Only a regular file, and only so much of it: META.TXT
     * is three short lines, and an endless planted file must
     * not loop the slot listing forever. */
    f = drak_fopen_regular_read_utf8(path);
    if (!f)
        return;
    while (fgets(line, sizeof(line), f)) {
        total += strlen(line);
        if (total > 64u * 1024u)
            break;
        /* Skip an over-long line whole; its tail
         * used to be parsed as a fresh timestamp=/label=. */
        if (!strchr(line, '\n') && !feof(f)) {
            int ch;
            do {
                ch = fgetc(f);
            } while (ch != EOF && ch != '\n' &&
                     ++total <= 64u * 1024u);
            if (total > 64u * 1024u)
                break;
            continue;
        }
        if (strncmp(line, "timestamp=", 10) == 0) {
            char *end = NULL;
            long long v;
            errno = 0;
            v = strtoll(line + 10, &end, 10);
            /* Require a leading digit: a sign is not a
             * timestamp this writer produces. */
            /* An overflowing literal saturates in
             * strtoll; reject it instead of recording LLONG_MAX
             * as a real timestamp. */
            if (errno != ERANGE && line[10] >= '0' &&
                line[10] <= '9' && v > 0 && end &&
                (*end == '\n' || *end == '\r' || *end == '\0')) {
                meta->timestamp = (time_t)v;
                meta->has_meta_file = true;
            }
        } else if (strncmp(line, "sequence=", 9) == 0) {
            char *end = NULL;
            unsigned long long v;
            errno = 0;
            v = strtoull(line + 9, &end, 10);
            /* Require a leading digit: strtoull("-1") wraps to
             * UINT64_MAX, which recorded a corrupt sequence as
             * the newest possible and poisoned rotation. */
            if (errno != ERANGE && line[9] >= '0' &&
                line[9] <= '9' && end && end != line + 9 &&
                (*end == '\n' || *end == '\r' || *end == '\0')) {
                meta->sequence = (uint64_t)v;
                meta->has_meta_file = true;
            }
        } else if (strncmp(line, "label=", 6) == 0) {
            char *nl = strpbrk(line + 6, "\r\n");
            if (nl)
                *nl = '\0';
            sanitize_label(line + 6, meta->label, sizeof(meta->label));
            meta->has_meta_file = true;
        }
    }
    (void)fclose(f);
}

dk_qol_save_result_t dk_qol_saves_meta(const char *base_dir,
                                       dk_qol_slot_t slot,
                                       dk_qol_slot_meta_t *meta_out)
{
    char dir[DK_QOL_PATH_MAX];
    char path[DK_QOL_PATH_MAX];
    uint8_t perso[DK_PERSO_SIZE];
    dk_qol_save_result_t r;
    int64_t mtime = 0;

    if (!meta_out)
        return DK_QOL_SAVE_ERR_INVALID;
    memset(meta_out, 0, sizeof(*meta_out));
    meta_out->slot = slot;
    r = dk_qol_saves_slot_dir(base_dir, slot, dir, sizeof(dir));
    if (r != DK_QOL_SAVE_OK)
        return r;
    if (!member_path(path, sizeof(path), dir, k_perso))
        return DK_QOL_SAVE_ERR_PATH_TOO_LONG;
    r = read_exact(path, perso, DK_PERSO_SIZE);
    if (r == DK_QOL_SAVE_ERR_NOT_FOUND)
        return DK_QOL_SAVE_OK; /* absent slot: exists stays false */
    if (r != DK_QOL_SAVE_OK)
        return r;
    meta_out->exists = true;
    meta_out->checksum_ok = dk_save_verify(perso) != 0;
    parse_perso_meta(perso, meta_out);
    if (drak_stat_utf8(path, NULL, NULL, &mtime))
        meta_out->timestamp = (time_t)mtime; /* legacy fallback */
    if (member_path(path, sizeof(path), dir, k_objet) &&
        file_exact_size(path, DK_OBJET_SIZE) &&
        member_path(path, sizeof(path), dir, k_activ) &&
        file_exact_size(path, DK_ACTIV_SIZE))
        meta_out->trio_complete = true;
    if (member_path(path, sizeof(path), dir, k_meta))
        read_meta_file(path, meta_out);
    return DK_QOL_SAVE_OK;
}

int dk_qol_saves_list(const char *base_dir,
                      dk_qol_slot_meta_t metas[DK_QOL_TOTAL_SLOTS])
{
    int i;
    if (!base_dir || !base_dir[0] || !metas)
        return -1;
    for (i = 0; i < DK_QOL_TOTAL_SLOTS; i++) {
        if (dk_qol_saves_meta(base_dir,
                              dk_qol_slot_from_list_index(i),
                              &metas[i]) != DK_QOL_SAVE_OK) {
            memset(&metas[i], 0, sizeof(metas[i]));
            metas[i].slot = dk_qol_slot_from_list_index(i);
        }
    }
    return DK_QOL_TOTAL_SLOTS;
}

/* ------------------------------------------------------------------ */
/* Write / read                                                        */
/* ------------------------------------------------------------------ */

struct trio_member {
    const char *name;
    const uint8_t *data;
    size_t size;
};

dk_qol_save_result_t dk_qol_saves_write(const char *base_dir,
                                        dk_qol_slot_t slot,
                                        const dk_qol_save_data_t *data,
                                        const char *label, time_t when)
{
    char dir[DK_QOL_PATH_MAX];
    char meta_text[512];
    char clean_label[DK_QOL_LABEL_MAX];
    dk_qol_slot_meta_t meta;
    struct trio_member members[4];
    char tmp_paths[4][DK_QOL_PATH_MAX];
    char final_paths[4][DK_QOL_PATH_MAX];
    int replace_state[4];
    dk_qol_save_result_t r;
    int i, n;

    if (!data || when < 0)
        return DK_QOL_SAVE_ERR_INVALID;
    r = dk_qol_saves_slot_dir(base_dir, slot, dir, sizeof(dir));
    if (r != DK_QOL_SAVE_OK)
        return r;
    if (!ensure_dir(base_dir) || !ensure_dir(dir))
        return DK_QOL_SAVE_ERR_IO;
    if (when == 0)
        when = time(NULL);
    sanitize_label(label, clean_label, sizeof(clean_label));

    memset(&meta, 0, sizeof(meta));
    parse_perso_meta(data->perso, &meta);
    {
        /* Write sequence: autosave slots share one
         * sequence space so rotation can order same-second
         * writes; other slots count their own writes.  A
         * manual save into an autosave slot also takes the
         * next sequence, so rotation does not immediately
         * overwrite it as "oldest". */
        uint64_t sequence = 0;
        int j;
        if (slot.kind == DK_QOL_SLOT_AUTO) {
            for (j = 1; j <= DK_QOL_AUTO_SLOTS; j++) {
                dk_qol_slot_meta_t other;
                if (dk_qol_saves_meta(base_dir,
                                      dk_qol_slot_auto(j),
                                      &other) == DK_QOL_SAVE_OK &&
                    other.sequence > sequence)
                    sequence = other.sequence;
            }
        } else {
            dk_qol_slot_meta_t other;
            if (dk_qol_saves_meta(base_dir, slot, &other) ==
                DK_QOL_SAVE_OK)
                sequence = other.sequence;
        }
        /* Saturate instead of wrapping a corrupt
         * UINT64_MAX sequence to 0 (which made the newest
         * autosave look oldest in rotation). */
        meta.sequence =
            sequence == UINT64_MAX ? UINT64_MAX : sequence + 1;
    }
    n = snprintf(meta_text, sizeof(meta_text),
                 "version=1\nkind=%d\nindex=%d\ntimestamp=%lld\n"
                 "sequence=%llu\n"
                 "label=%s\nzone=%d\nzone_sub=%d\nxp_total=%llu\n"
                 "level_max=%d\n",
                 (int)slot.kind, slot.index, (long long)when,
                 (unsigned long long)meta.sequence,
                 clean_label, meta.zone, meta.zone_sub,
                 (unsigned long long)meta.xp_total, meta.level_max);
    if (n < 0 || (size_t)n >= sizeof(meta_text))
        return DK_QOL_SAVE_ERR_IO;

    /* Rename order: OBJET, ACTIV, META, PERSO last (commit). */
    members[0].name = k_objet;
    members[0].data = data->objet;
    members[0].size = DK_OBJET_SIZE;
    members[1].name = k_activ;
    members[1].data = data->activ;
    members[1].size = DK_ACTIV_SIZE;
    members[2].name = k_meta;
    members[2].data = (const uint8_t *)meta_text;
    members[2].size = (size_t)n;
    members[3].name = k_perso;
    members[3].data = data->perso;
    members[3].size = DK_PERSO_SIZE;

    for (i = 0; i < 4; i++) {
        tmp_paths[i][0] = '\0';
        if (!member_path(final_paths[i], DK_QOL_PATH_MAX, dir,
                         members[i].name))
            return DK_QOL_SAVE_ERR_PATH_TOO_LONG;
        /* A blocked member (directory, non-regular or
         * read-only file) fails the whole write before any
         * member is touched: renaming over a read-only save
         * used to succeed silently, and a blocked PERSO was
         * only discovered after OBJET/ACTIV/META had already
         * been replaced.  A linked member is written through
         * in phase 2 instead of being replaced. */
        replace_state[i] =
            drak_path_replace_state_utf8(final_paths[i]);
        if (replace_state[i] == 2)
            return DK_QOL_SAVE_ERR_IO;
    }
    /* No two members may be the same file through links:
     * writing each in turn would leave every linked name
     * holding the last member's bytes while reporting
     * success (hard-linked OBJET/ACTIV proved it). */
    for (i = 0; i < 4; i++) {
        int j;
        for (j = i + 1; j < 4; j++)
            if (drak_paths_same_file_utf8(final_paths[i],
                                         final_paths[j]))
                return DK_QOL_SAVE_ERR_IO;
    }
    /* Phase 1: every tmp fully written and closed.  A failure
     * here leaves the previous slot completely untouched, and
     * cleanup removes only temps this call created (
     * it used to delete all four fixed ".tmp" names, including
     * pre-existing user files it had not written yet). */
    for (i = 0; i < 4; i++) {
        if (replace_state[i] == 1)
            continue; /* linked: written through in phase 2 */
        if (!write_all_tmp(final_paths[i], tmp_paths[i],
                           DK_QOL_PATH_MAX, members[i].data,
                           members[i].size)) {
            int j;
            for (j = 0; j < i; j++)
                if (tmp_paths[j][0])
                    (void)drak_remove_utf8(tmp_paths[j]);
            return DK_QOL_SAVE_ERR_IO;
        }
    }
    /* Phase 2: rename into place, PERSO last.  A failure here
     * can leave OBJET/ACTIV newer than PERSO, but never a
     * half-written file, and PERSO still names the old save. */
    for (i = 0; i < 4; i++) {
        bool placed = replace_state[i] == 1
                          ? drak_write_file(final_paths[i],
                                            members[i].data,
                                            members[i].size)
                          : rename_replace(tmp_paths[i],
                                           final_paths[i]);
        if (placed && replace_state[i] != 1)
            /* Make this rename durable before the next member
             * (PERSO, the commit marker, last): without it a
             * power loss could persist the PERSO rename but
             * not an earlier member's, leaving a new PERSO
             * over old OBJET/ACTIV.  Best-effort, as in the
             * central writer. */
            (void)drak_sync_directory_utf8(dir);
        if (!placed) {
            int j;
            for (j = i; j < 4; j++)
                if (tmp_paths[j][0])
                    (void)drak_remove_utf8(tmp_paths[j]);
            return DK_QOL_SAVE_ERR_IO;
        }
    }
    return DK_QOL_SAVE_OK;
}

dk_qol_save_result_t dk_qol_saves_read(const char *base_dir,
                                       dk_qol_slot_t slot,
                                       dk_qol_save_data_t *data_out,
                                       dk_qol_slot_meta_t *meta_out)
{
    char dir[DK_QOL_PATH_MAX];
    char path[DK_QOL_PATH_MAX];
    dk_qol_save_result_t r;
    struct {
        const char *name;
        uint8_t *data;
        size_t size;
    } members[3];
    int i;

    if (!data_out)
        return DK_QOL_SAVE_ERR_INVALID;
    r = dk_qol_saves_slot_dir(base_dir, slot, dir, sizeof(dir));
    if (r != DK_QOL_SAVE_OK)
        return r;
    members[0].name = k_perso;
    members[0].data = data_out->perso;
    members[0].size = DK_PERSO_SIZE;
    members[1].name = k_objet;
    members[1].data = data_out->objet;
    members[1].size = DK_OBJET_SIZE;
    members[2].name = k_activ;
    members[2].data = data_out->activ;
    members[2].size = DK_ACTIV_SIZE;
    for (i = 0; i < 3; i++) {
        if (!member_path(path, sizeof(path), dir, members[i].name))
            return DK_QOL_SAVE_ERR_PATH_TOO_LONG;
        r = read_exact(path, members[i].data, members[i].size);
        if (r != DK_QOL_SAVE_OK)
            return r;
    }
    if (meta_out)
        return dk_qol_saves_meta(base_dir, slot, meta_out);
    return DK_QOL_SAVE_OK;
}

/* ------------------------------------------------------------------ */
/* Autosave rotation                                                   */
/* ------------------------------------------------------------------ */

int dk_qol_autosave_pick_ex(const bool exists[DK_QOL_AUTO_SLOTS],
                            const time_t timestamps[DK_QOL_AUTO_SLOTS],
                            const uint64_t sequences[DK_QOL_AUTO_SLOTS])
{
    int i, best = 0;
    if (!exists || !timestamps)
        return 1;
    for (i = 0; i < DK_QOL_AUTO_SLOTS; i++) {
        if (!exists[i])
            return i + 1; /* empty slot first, lowest index */
    }
    for (i = 1; i < DK_QOL_AUTO_SLOTS; i++) {
        if (timestamps[i] < timestamps[best] ||
            (timestamps[i] == timestamps[best] && sequences &&
             sequences[i] < sequences[best]))
            best = i; /* older wins; sequence breaks ties */
    }
    return best + 1;
}

int dk_qol_autosave_pick(const bool exists[DK_QOL_AUTO_SLOTS],
                         const time_t timestamps[DK_QOL_AUTO_SLOTS])
{
    return dk_qol_autosave_pick_ex(exists, timestamps, NULL);
}

dk_qol_save_result_t dk_qol_saves_next_autosave(const char *base_dir,
                                                dk_qol_slot_t *slot_out)
{
    bool exists[DK_QOL_AUTO_SLOTS];
    time_t stamps[DK_QOL_AUTO_SLOTS];
    uint64_t sequences[DK_QOL_AUTO_SLOTS];
    int i;
    if (!slot_out)
        return DK_QOL_SAVE_ERR_INVALID;
    if (!base_dir || !base_dir[0])
        return DK_QOL_SAVE_ERR_INVALID;
    for (i = 0; i < DK_QOL_AUTO_SLOTS; i++) {
        dk_qol_slot_meta_t meta;
        dk_qol_save_result_t r = dk_qol_saves_meta(
            base_dir, dk_qol_slot_auto(i + 1), &meta);
        /* A corrupt autosave (bad PERSO size, or an
         * incomplete trio) is replaceable, exactly like an
         * empty slot.  It used to abort rotation forever, so
         * no autosave could ever be written again.  A usable
         * slot needs a complete trio; checksum mismatch alone
         * still loads (see header) and is not corruption here. */
        exists[i] = r == DK_QOL_SAVE_OK && meta.exists &&
                    meta.trio_complete;
        stamps[i] = exists[i] ? meta.timestamp : 0;
        sequences[i] = exists[i] ? meta.sequence : 0;
    }
    *slot_out = dk_qol_slot_auto(
        dk_qol_autosave_pick_ex(exists, stamps, sequences));
    return DK_QOL_SAVE_OK;
}

dk_qol_save_result_t dk_qol_saves_autosave(const char *base_dir,
                                           const dk_qol_save_data_t *data,
                                           const char *label, time_t when,
                                           dk_qol_slot_t *used_out)
{
    dk_qol_slot_t slot;
    dk_qol_save_result_t r =
        dk_qol_saves_next_autosave(base_dir, &slot);
    if (r != DK_QOL_SAVE_OK)
        return r;
    r = dk_qol_saves_write(base_dir, slot, data, label, when);
    if (r == DK_QOL_SAVE_OK && used_out)
        *used_out = slot;
    return r;
}

bool dk_qol_saves_format_time(time_t when, char *buf, size_t buf_len)
{
    struct tm *tmv;
    if (!buf || buf_len == 0 || when == 0)
        return false;
    tmv = localtime(&when);
    if (!tmv)
        return false;
    return strftime(buf, buf_len, "%Y-%m-%d %H:%M", tmv) != 0;
}
