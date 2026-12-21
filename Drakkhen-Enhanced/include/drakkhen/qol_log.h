/*
 * qol_log.h -- QoL message/dialogue log (QoL item 4).
 *
 * A fixed ring buffer of the last 200 message lines, each at
 * most 40 characters (the original dialogue line width; see
 * DK_XT_LINE_WRAP in text.h).  Capture is display-only and
 * RNG-neutral: pushing, formatting and reading messages never
 * touches game state or any RNG, so wiring capture into the
 * dialogue/combat message paths cannot change a playthrough.
 * No engine hooks live here; the parent/integration layer calls
 * dk_qol_log_push() (or the global-log wrapper) wherever a
 * message is shown, and draws dk_qol_log_get() lines wherever
 * the log is displayed.
 *
 * Long messages are word-wrapped to 40 characters and stored as
 * consecutive lines; embedded newlines start a new line.  When
 * the ring is full the oldest lines are overwritten.
 *
 * The struct is caller-owned (allocate it statically; it is
 * about 8 KB) so tests and multiple logs need no globals.  A
 * single process-wide log is also provided for the common
 * engine-integration case.  Not thread-safe: the engine is
 * single-threaded and capture is expected on that thread.
 */

#ifndef DRAKKHEN_QOL_LOG_H
#define DRAKKHEN_QOL_LOG_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DK_QOL_LOG_LINES 200 /* lines retained */
#define DK_QOL_LOG_WIDTH 40  /* characters per line, excl. NUL */

typedef struct {
    char lines[DK_QOL_LOG_LINES][DK_QOL_LOG_WIDTH + 1];
    int head;            /* index of the oldest retained line */
    int count;           /* lines currently retained, 0..200 */
    uint32_t total;      /* lines ever pushed (wraps at 2^32) */
} dk_qol_log_t;

/* Empty the log.  Safe on a zero-initialised struct; NULL is a
 * no-op.  Call once before first use (or zero-initialise). */
void dk_qol_log_init(dk_qol_log_t *log);
void dk_qol_log_clear(dk_qol_log_t *log); /* same as init */

/* Capture one message.  NULL and empty messages are ignored.
 * Text longer than 40 characters is word-wrapped (a single
 * word longer than 40 is hard-split); '\n' forces a new line.
 * Returns the number of log lines added, 0 if ignored. */
int dk_qol_log_push(dk_qol_log_t *log, const char *msg);

/* printf-style capture; the formatted text (up to 255 chars,
 * longer is truncated before wrapping) goes through
 * dk_qol_log_push.  Same return convention. */
#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 2, 3)))
#endif
int dk_qol_log_pushf(dk_qol_log_t *log, const char *fmt, ...);

/* Lines currently retained (0..200) and lines ever pushed.
 * NULL log gives 0. */
int dk_qol_log_count(const dk_qol_log_t *log);
uint32_t dk_qol_log_total(const dk_qol_log_t *log);

/* Retrieval, oldest first: index 0 is the oldest retained line,
 * index count-1 the newest.  NULL when out of range.  The
 * pointer is into the ring and is invalidated by later pushes
 * that overwrite that line. */
const char *dk_qol_log_get(const dk_qol_log_t *log, int index);

/* Retrieval from the newest end: back 0 is the newest line,
 * back 1 the one before it, and so on.  NULL when out of
 * range. */
const char *dk_qol_log_get_recent(const dk_qol_log_t *log, int back);

/* Process-wide log for engine integration.  The returned log is
 * zero-initialised static storage, ready to push to. */
dk_qol_log_t *dk_qol_log_global(void);
int dk_qol_log_capture(const char *msg); /* push to the global log */

/* ------------------------------------------------------------------ */
/* Combat / XP message formatting helpers                              */
/*                                                                     */
/* Each writes one plain line into buf (NUL-terminated when          */
/* cap > 0) and returns the snprintf-style would-be length, or -1    */
/* on bad arguments (NULL name/buf).  Names are used as given;       */
/* spell names are the original names.  Feed the result to           */
/* dk_qol_log_push, or use dk_qol_log_pushf with the same text.      */
/* ------------------------------------------------------------------ */

/* "MALIKA hits Dragon for 9" / "... for 1" (no plural fuss). */
int dk_qol_format_combat_hit(char *buf, size_t cap,
                             const char *attacker,
                             const char *target, int damage);
/* "MALIKA misses Dragon" */
int dk_qol_format_combat_miss(char *buf, size_t cap,
                              const char *attacker,
                              const char *target);
/* "Dragon is slain by MALIKA" (killer may be NULL: "Dragon dies") */
int dk_qol_format_combat_kill(char *buf, size_t cap,
                              const char *target,
                              const char *killer);
/* "MALIKA casts LIGHTNG" (spell index 1..23, original name;
 * -1 for an invalid index) */
int dk_qol_format_spell_cast(char *buf, size_t cap,
                             const char *caster, int spell_index);
/* "MALIKA gets 12 Hit points" (the original heal wording) */
int dk_qol_format_heal(char *buf, size_t cap,
                       const char *name, int amount);
/* "MALIKA gains 772 XP" */
int dk_qol_format_xp_gain(char *buf, size_t cap,
                          const char *name, uint32_t xp);
/* "MALIKA reaches level 14" */
int dk_qol_format_level_up(char *buf, size_t cap,
                           const char *name, int level);

#ifdef __cplusplus
}
#endif

#endif /* DRAKKHEN_QOL_LOG_H */
