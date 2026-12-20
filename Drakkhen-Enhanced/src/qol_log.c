/*
 * qol_log.c -- QoL message/dialogue log ring buffer.
 * See include/drakkhen/qol_log.h.  Display-only, RNG-neutral,
 * no engine hooks.
 */

#include "drakkhen/qol_log.h"
#include "drakkhen/qol_info.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

void dk_qol_log_init(dk_qol_log_t *log)
{
    if (log == NULL)
        return;
    memset(log, 0, sizeof(*log));
}

void dk_qol_log_clear(dk_qol_log_t *log)
{
    dk_qol_log_init(log);
}

/* A hand-built or corrupt log struct must not index outside
 * the ring: normalise head/count into range before use. */
static void log_normalise(dk_qol_log_t *log)
{
    log->head %= DK_QOL_LOG_LINES;
    if (log->head < 0)
        log->head += DK_QOL_LOG_LINES;
    if (log->count < 0)
        log->count = 0;
    if (log->count > DK_QOL_LOG_LINES)
        log->count = DK_QOL_LOG_LINES;
}

static int log_head(const dk_qol_log_t *log)
{
    int head = log->head % DK_QOL_LOG_LINES;
    return head < 0 ? head + DK_QOL_LOG_LINES : head;
}

static int log_count_clamped(const dk_qol_log_t *log)
{
    if (log->count < 0)
        return 0;
    if (log->count > DK_QOL_LOG_LINES)
        return DK_QOL_LOG_LINES;
    return log->count;
}

static void store_line(dk_qol_log_t *log, const char *text, size_t len)
{
    int idx;

    log_normalise(log);

    if (len > DK_QOL_LOG_WIDTH)
        len = DK_QOL_LOG_WIDTH;
    if (log->count < DK_QOL_LOG_LINES) {
        idx = (log->head + log->count) % DK_QOL_LOG_LINES;
        log->count++;
    } else {
        idx = log->head;
        log->head = (log->head + 1) % DK_QOL_LOG_LINES;
    }
    memcpy(log->lines[idx], text, len);
    log->lines[idx][len] = '\0';
    log->total++;
}

/* Wrap one newline-free segment into <=40-char lines.
 * Returns lines added.  An empty segment adds one empty line. */
static int push_segment(dk_qol_log_t *log, const char *seg, size_t len)
{
    int added = 0;

    if (len == 0) {
        store_line(log, "", 0);
        return 1;
    }
    while (len > 0) {
        size_t take;
        size_t i;

        if (len <= DK_QOL_LOG_WIDTH) {
            store_line(log, seg, len);
            added++;
            break;
        }
        /* Last space that lets the line fit, if any. */
        take = 0;
        for (i = 1; i <= DK_QOL_LOG_WIDTH; i++) {
            if (seg[i] == ' ')
                take = i;
        }
        if (take == 0) {
            take = DK_QOL_LOG_WIDTH; /* hard-split a long word */
            store_line(log, seg, take);
            added++;
            seg += take;
            len -= take;
        } else {
            store_line(log, seg, take);
            added++;
            seg += take;
            len -= take;
            while (len > 0 && *seg == ' ') {
                seg++;
                len--;
            }
        }
    }
    return added;
}

static int log_push_inner(dk_qol_log_t *log, const char *msg,
                          int check_duplicate)
{
    const char *p;
    int added = 0;

    if (log == NULL || msg == NULL || msg[0] == '\0')
        return 0;
    /* Whitespace-only messages add nothing
     * (dialogue panel-clear floods). */
    {
        const char *q = msg;
        while (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n')
            q++;
        if (*q == '\0')
            return 0;
    }
    if (check_duplicate) {
        /* Exact-duplicate-of-newest, compared in
         * stored (trimmed/wrapped) form.  The old filter
         * compared the whole trimmed message against the
         * single newest line, so a repeated message that
         * wrapped past 40 chars or contained a newline was
         * never recognised and flooded the log on every
         * dialogue repeat.  Render the candidate into a
         * scratch log and compare its lines with the newest
         * lines of the real log. */
        static dk_qol_log_t scratch; /* ~8 KB, off the stack */
        int i, n;
        dk_qol_log_init(&scratch);
        n = log_push_inner(&scratch, msg, 0);
        if (n > 0 && n <= dk_qol_log_count(log)) {
            int same = 1;
            for (i = 0; i < n; i++) {
                const char *cand = dk_qol_log_get(&scratch, i);
                const char *recent =
                    dk_qol_log_get_recent(log, n - 1 - i);
                if (!cand || !recent || strcmp(cand, recent) != 0) {
                    same = 0;
                    break;
                }
            }
            if (same)
                return 0;
        }
    }
    p = msg;
    for (;;) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);

        /* Trim dialogue padding per segment; a
         * segment that is all padding adds no line. */
        while (len > 0 && (*p == ' ' || *p == '\t' || *p == '\r')) {
            p++;
            len--;
        }
        while (len > 0 && (p[len - 1] == ' ' || p[len - 1] == '\t' ||
                           p[len - 1] == '\r'))
            len--;
        if (len > 0)
            added += push_segment(log, p, len);
        if (nl == NULL)
            break;
        p = nl + 1;
        if (*p == '\0')
            break;
    }
    return added;
}

int dk_qol_log_push(dk_qol_log_t *log, const char *msg)
{
    return log_push_inner(log, msg, 1);
}

int dk_qol_log_pushf(dk_qol_log_t *log, const char *fmt, ...)
{
    char buf[256];
    va_list ap;
    int n;

    if (log == NULL || fmt == NULL)
        return 0;
    va_start(ap, fmt);
    n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n < 0)
        return 0;
    return dk_qol_log_push(log, buf);
}

int dk_qol_log_count(const dk_qol_log_t *log)
{
    return log ? log_count_clamped(log) : 0;
}

uint32_t dk_qol_log_total(const dk_qol_log_t *log)
{
    return log ? log->total : 0;
}

const char *dk_qol_log_get(const dk_qol_log_t *log, int index)
{
    if (log == NULL || index < 0 ||
        index >= log_count_clamped(log))
        return NULL;
    return log->lines[(log_head(log) + index) % DK_QOL_LOG_LINES];
}

const char *dk_qol_log_get_recent(const dk_qol_log_t *log, int back)
{
    if (log == NULL || back < 0 ||
        back >= log_count_clamped(log))
        return NULL;
    return dk_qol_log_get(log, log_count_clamped(log) - 1 - back);
}

dk_qol_log_t *dk_qol_log_global(void)
{
    static dk_qol_log_t global_log; /* zero-initialised = empty */

    return &global_log;
}

int dk_qol_log_capture(const char *msg)
{
    return dk_qol_log_push(dk_qol_log_global(), msg);
}

/* ------------------------------------------------------------------ */
/* Combat / XP message formatting helpers                              */
/* ------------------------------------------------------------------ */

static int bad_args(const char *buf, size_t cap)
{
    return buf == NULL || cap == 0;
}

int dk_qol_format_combat_hit(char *buf, size_t cap,
                             const char *attacker,
                             const char *target, int damage)
{
    if (bad_args(buf, cap) || attacker == NULL || target == NULL)
        return -1;
    return snprintf(buf, cap, "%s hits %s for %d",
                    attacker, target, damage);
}

int dk_qol_format_combat_miss(char *buf, size_t cap,
                              const char *attacker,
                              const char *target)
{
    if (bad_args(buf, cap) || attacker == NULL || target == NULL)
        return -1;
    return snprintf(buf, cap, "%s misses %s", attacker, target);
}

int dk_qol_format_combat_kill(char *buf, size_t cap,
                              const char *target,
                              const char *killer)
{
    if (bad_args(buf, cap) || target == NULL)
        return -1;
    if (killer == NULL)
        return snprintf(buf, cap, "%s dies", target);
    return snprintf(buf, cap, "%s is slain by %s", target, killer);
}

int dk_qol_format_spell_cast(char *buf, size_t cap,
                             const char *caster, int spell_index)
{
    const dk_qol_spell_info_t *info = dk_qol_spell_info(spell_index);

    if (bad_args(buf, cap) || caster == NULL || info == NULL)
        return -1;
    return snprintf(buf, cap, "%s casts %s", caster, info->name);
}

int dk_qol_format_heal(char *buf, size_t cap,
                       const char *name, int amount)
{
    if (bad_args(buf, cap) || name == NULL)
        return -1;
    return snprintf(buf, cap, "%s gets %d Hit points", name, amount);
}

int dk_qol_format_xp_gain(char *buf, size_t cap,
                          const char *name, uint32_t xp)
{
    if (bad_args(buf, cap) || name == NULL)
        return -1;
    return snprintf(buf, cap, "%s gains %lu XP", name,
                    (unsigned long)xp);
}

int dk_qol_format_level_up(char *buf, size_t cap,
                           const char *name, int level)
{
    if (bad_args(buf, cap) || name == NULL)
        return -1;
    return snprintf(buf, cap, "%s reaches level %d", name, level);
}
