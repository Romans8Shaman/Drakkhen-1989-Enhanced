/*
 * qol_saves.h -- QoL item 7: save slots.
 *
 * 8 manual slots + 1 quicksave + 3 rotating autosaves (12 total).
 * Every slot stores the original save TRIO byte-for-byte, under
 * the original filenames, so a slot directory can be handed to
 * the existing engine loaders unchanged:
 *   PERSO.SAV  1994 bytes (XOR-coded party/globals, see save.h)
 *   OBJET.SAV   210 bytes (world-object pickup state)
 *   ACTIV.SAV   360 bytes (activity flags)
 * plus a small META.TXT sidecar (timestamp/label/zone/XP) that
 * the original game simply ignores.
 *
 * Layout under a caller-chosen base directory (the game/save dir):
 *   slot 1      <base>/PERSO.SAV + OBJET.SAV + ACTIV.SAV + META.TXT
 *               LEGACY COMPAT: slot 1 IS the original single save.
 *               An existing stock save in <base> shows up as slot 1
 *               with metadata parsed from PERSO.SAV (timestamp =
 *               file mtime when no META.TXT exists yet), and saving
 *               to slot 1 overwrites the stock trio in place, so
 *               the stock game / --load-save keep working.
 *   slots 2..8  <base>/slot<N>/  (same four filenames inside)
 *   quicksave   <base>/quicksave/
 *   autosaves   <base>/autosave<1..3>/
 * Only one directory level is created (base, then the slot dir);
 * the base's parent must already exist.
 *
 * Atomicity: all three payloads (and META.TXT) are first written
 * to "<name>.tmp" in the slot directory and closed; only then are
 * they renamed into place, OBJET and ACTIV first and PERSO LAST.
 * PERSO is the commit marker: a crash before its rename leaves
 * the previous PERSO (the previous save's party/zone) in place,
 * never a half-written file.  The replace is atomic
 * on Windows too (MoveFileExW via drak_replace_utf8; the old
 * remove-then-rename window is gone) and paths are UTF-8 /
 * long-path safe.  The tmp payloads are not fsync'ed here, so
 * this is crash-of-process atomic, not power-loss durable.
 *
 * This module moves bytes only.  Marshalling live engine state
 * into the trio (and applying a loaded trio) stays with the
 * existing engine save/load code; the integration point is to
 * feed its PERSO/OBJET/ACTIV images through here instead of
 * writing PERSO.SAV directly.
 */

#ifndef DRAKKHEN_QOL_SAVES_H
#define DRAKKHEN_QOL_SAVES_H

#include <stdbool.h>
#include "drakkhen/platform.h" /* DRAK_PATH_MAX */
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#include "drakkhen/save.h" /* DK_PERSO_SIZE / DK_OBJET_SIZE / DK_ACTIV_SIZE */

#ifdef __cplusplus
extern "C" {
#endif

#define DK_QOL_MANUAL_SLOTS 8
#define DK_QOL_AUTO_SLOTS 3
#define DK_QOL_TOTAL_SLOTS (DK_QOL_MANUAL_SLOTS + 1 + DK_QOL_AUTO_SLOTS)
#define DK_QOL_PATH_MAX DRAK_PATH_MAX 
#define DK_QOL_LABEL_MAX 64

typedef enum {
    DK_QOL_SLOT_MANUAL = 0, /* index 1..8 */
    DK_QOL_SLOT_QUICK,      /* index ignored (use 1) */
    DK_QOL_SLOT_AUTO,       /* index 1..3 */
    /* The pre-load backup (<base>/pre-load-backup/): not a
     * listed slot.  Loading any slot other than slot 1
     * stages it into the stock trio, overwriting slot 1;
     * the previous stock trio is written here first (and
     * the load is refused if that backup fails), so the
     * overwritten party stays recoverable by copying the
     * three files back.  Index ignored (use 1). */
    DK_QOL_SLOT_BACKUP
} dk_qol_slot_kind_t;

typedef struct {
    dk_qol_slot_kind_t kind;
    int index;
} dk_qol_slot_t;

dk_qol_slot_t dk_qol_slot_manual(int index); /* 1..8 */
dk_qol_slot_t dk_qol_slot_quick(void);
dk_qol_slot_t dk_qol_slot_auto(int index);   /* 1..3 */
dk_qol_slot_t dk_qol_slot_backup(void);      /* pre-load backup */
bool dk_qol_slot_valid(dk_qol_slot_t slot);
/* List order: manual 1..8, quicksave, autosave 1..3.
 * Returns an invalid slot (index 0 manual) out of range. */
dk_qol_slot_t dk_qol_slot_from_list_index(int list_index);

typedef enum {
    DK_QOL_SAVE_OK = 0,
    DK_QOL_SAVE_ERR_INVALID,       /* bad slot / NULL argument */
    DK_QOL_SAVE_ERR_NOT_FOUND,     /* slot (or a trio member) absent */
    DK_QOL_SAVE_ERR_BAD_SIZE,      /* trio member not its exact size */
    DK_QOL_SAVE_ERR_PATH_TOO_LONG,
    DK_QOL_SAVE_ERR_IO
} dk_qol_save_result_t;

const char *dk_qol_saves_result_str(dk_qol_save_result_t result);

/* The trio, exactly as stored on disk (PERSO still XOR-coded). */
typedef struct {
    uint8_t perso[DK_PERSO_SIZE];
    uint8_t objet[DK_OBJET_SIZE];
    uint8_t activ[DK_ACTIV_SIZE];
} dk_qol_save_data_t;

typedef struct {
    bool exists;          /* PERSO.SAV present with exact size */
    bool trio_complete;   /* OBJET + ACTIV also present, exact size */
    bool checksum_ok;     /* PERSO checksum diagnostic (not a gate:
                             the stock loader ignores it, so a bad
                             checksum still loads -- see save.h) */
    bool has_meta_file;   /* META.TXT was present and parsed */
    dk_qol_slot_t slot;
    time_t timestamp;     /* META.TXT time, else PERSO mtime, else 0 */
    uint64_t sequence;    /* META.TXT write sequence:
                             breaks same-second autosave ties;
                             0 when absent (earlier META) */
    char label[DK_QOL_LABEL_MAX];
    /* Parsed from the decoded PERSO image; valid when exists. */
    int zone;             /* globals.zone, engine zone 0..3 */
    int zone_sub;         /* save byte 1 low nibble */
    uint64_t xp_total;    /* sum of party experience */
    int level_max;        /* highest party level */
    char names[4][7];     /* party names, NUL-terminated */
    uint8_t hp_cur[4];
    uint8_t hp_max[4];
} dk_qol_slot_meta_t;

/* Directory holding a slot's trio (slot 1: the base itself).
 * Writes into buf; DK_QOL_SAVE_ERR_PATH_TOO_LONG if it won't fit. */
dk_qol_save_result_t dk_qol_saves_slot_dir(const char *base_dir,
                                           dk_qol_slot_t slot,
                                           char *buf, size_t buf_len);

/* Fog sidecar path for a slot: "<slot dir>/
 * PERSO.SAV.qol-map.bin", the same name the load path uses
 * next to the stock PERSO.SAV, so each slot carries its own
 * visited-fog instead of sharing the stock save's.  The
 * caller owns the file contents (qol_map sidecar format). */
dk_qol_save_result_t dk_qol_saves_slot_fog_path(
    const char *base_dir, dk_qol_slot_t slot,
    char *buf, size_t buf_len);

/*
 * Write a slot atomically (tmp files, PERSO renamed last).
 * `label` may be NULL (stored empty; newlines are stripped).
 * `when` is the metadata timestamp; 0 means time(NULL).
 * Creates base/slot directories as needed.
 */
dk_qol_save_result_t dk_qol_saves_write(const char *base_dir,
                                        dk_qol_slot_t slot,
                                        const dk_qol_save_data_t *data,
                                        const char *label, time_t when);

/*
 * Read a slot's trio.  All three members must exist at their
 * exact sizes (ERR_NOT_FOUND / ERR_BAD_SIZE otherwise).  When
 * meta_out is non-NULL it is filled as in dk_qol_saves_meta.
 * A PERSO checksum mismatch does NOT fail the read.
 */
dk_qol_save_result_t dk_qol_saves_read(const char *base_dir,
                                       dk_qol_slot_t slot,
                                       dk_qol_save_data_t *data_out,
                                       dk_qol_slot_meta_t *meta_out);

/* Metadata only (no trio payload returned).  An absent slot is
 * DK_QOL_SAVE_OK with meta->exists == false. */
dk_qol_save_result_t dk_qol_saves_meta(const char *base_dir,
                                       dk_qol_slot_t slot,
                                       dk_qol_slot_meta_t *meta_out);

/* All 12 slots in list order.  Returns the number filled (12),
 * or -1 on invalid arguments (including an empty base_dir).
 * Absent slots have exists=false. */
int dk_qol_saves_list(const char *base_dir,
                      dk_qol_slot_meta_t metas[DK_QOL_TOTAL_SLOTS]);

/*
 * Autosave rotation: pick the autosave slot to overwrite next --
 * an empty slot first (lowest index), else the oldest timestamp
 * (ties: lowest index).  Pure helper over caller-supplied state,
 * plus the filesystem version and a write-through convenience.
 * A corrupt autosave (unreadable/wrong-size PERSO or
 * incomplete trio) counts as empty and is replaced first.
 */
int dk_qol_autosave_pick(const bool exists[DK_QOL_AUTO_SLOTS],
                         const time_t timestamps[DK_QOL_AUTO_SLOTS]);
/* As above, with META write sequences breaking timestamp
 * ties: among equal timestamps the lowest
 * sequence is oldest.  Without this, autosaves written in
 * the same second collapsed onto autosave 1 forever, since
 * the overwritten slot's timestamp never became strictly
 * newer than the others. */
int dk_qol_autosave_pick_ex(const bool exists[DK_QOL_AUTO_SLOTS],
                            const time_t timestamps[DK_QOL_AUTO_SLOTS],
                            const uint64_t sequences[DK_QOL_AUTO_SLOTS]);
dk_qol_save_result_t dk_qol_saves_next_autosave(const char *base_dir,
                                                dk_qol_slot_t *slot_out);
dk_qol_save_result_t dk_qol_saves_autosave(const char *base_dir,
                                           const dk_qol_save_data_t *data,
                                           const char *label, time_t when,
                                           dk_qol_slot_t *used_out);

/* "2026-12-14 21:15" local time; false for timestamp 0 / no room. */
bool dk_qol_saves_format_time(time_t when, char *buf, size_t buf_len);

#ifdef __cplusplus
}
#endif

#endif /* DRAKKHEN_QOL_SAVES_H */
