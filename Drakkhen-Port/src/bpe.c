/* bpe.c -- C port of tools/drakkhen_bpe.py.
 *
 * Decodes Drakkhen's BPE-compressed .C1 containers and bare .C0 chunks.
 * Implements the scoped chain-walk expansion semantics exactly (see bpe.h).
 *
 * Strategy per block: because a byte referenced inside pair P only ever
 * expands through a definition OLDER than P, pair expansion lengths can be
 * computed bottom-up in increasing pair-index order, with no recursion and
 * no memo table. The block's total output length is then known up front,
 * the output buffer is sized exactly, and a bounded-depth recursive
 * expander (depth <= npairs <= 255) fills it in.
 */

#include "drakkhen/bpe.h"
#include "drakkhen/platform.h" /* case-insensitive path resolver */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BPE_MAX_BLOCKS 100000

/* Upper bound on a decoded chunk.  The largest chunk in the
 * shipped files decodes to 163,174 bytes (DRAKE.CC1 chunk 1;
 * game assets max 81,424), so 1 MiB is >6x headroom.  The bound
 * exists so a corrupt chunk header (unpacked size) or a crafted
 * expansion bomb (doubling pair tables) fails cleanly instead of
 * attempting a multi-GB allocation and expansion write -- the
 * original decoded into fixed far buffers and would have
 * corrupted memory; the port must fail gracefully. */
#define BPE_MAX_DECODED (1024u * 1024u)

static char g_error[256];

static const char *set_error(const char *msg) {
    /* Keep the message short; callers only ever print it. */
    snprintf(g_error, sizeof(g_error), "%s", msg);
    return NULL;
}

const char *bpe_error(void) {
    return g_error[0] ? g_error : "no error";
}

/* Test-only allocation fault injection: while armed,
 * bpe_malloc/bpe_realloc fail as if the real allocator returned
 * NULL, after `skip` successful attempts, for `count` attempts.
 * A failed realloc leaves the caller's block untouched, matching
 * realloc semantics, so the decode cleanup path (free the partial
 * output) is exercised exactly as under real OOM. Production code
 * never arms it. */
static int g_alloc_fail_skip;
static int g_alloc_fail_count;

void bpe_fail_alloc_for_test(int skip, int count) {
    g_alloc_fail_skip = skip > 0 ? skip : 0;
    g_alloc_fail_count = count > 0 ? count : 0;
}

static int alloc_should_fail(void) {
    if (g_alloc_fail_skip > 0) {
        g_alloc_fail_skip--;
        return 0;
    }
    if (g_alloc_fail_count > 0) {
        g_alloc_fail_count--;
        return 1;
    }
    return 0;
}

static void *bpe_malloc(size_t size) {
    return alloc_should_fail() ? NULL : malloc(size);
}

static void *bpe_realloc(void *ptr, size_t size) {
    return alloc_should_fail() ? NULL : realloc(ptr, size);
}

/* ---- small endian helpers (input is unaligned) ---- */

static uint16_t rd_u16be(const uint8_t *p) {
    return (uint16_t)((p[0] << 8) | p[1]);
}

static uint16_t rd_u16le(const uint8_t *p) {
    return (uint16_t)(p[0] | (p[1] << 8));
}

static uint32_t rd_u32be(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

/* ---- one block ---- */

typedef struct {
    const uint8_t *code;   /* npairs bytes, 0-based (pair i is code[i-1]) */
    const uint8_t *left;
    const uint8_t *right;
    int npairs;
    uint8_t index[256];    /* index[byte] = latest pair using it as code */
    uint8_t nxt[256];      /* nxt[i] = previous pair with pair i's code */
    size_t plen[256];      /* plen[i] = expansion length of pair i */
} block_tables;

/* Resolve byte x as referenced from inside pair `context`: walk the
 * duplicate chain newest->oldest and return the first pair index < context,
 * or 0 if x is a literal in this context. */
static int resolve_child(const block_tables *t, uint8_t x, int context) {
    int i = t->index[x];
    while (i != 0) {
        if (i < context)
            return i;
        i = t->nxt[i];
    }
    return 0;
}

/* Length of the expansion of byte x as referenced from inside pair
 * `context` (1 for a literal). Requires plen[] filled for indices
 * < context, which holds when computing plen[] in increasing order. */
static size_t child_len(const block_tables *t, uint8_t x, int context) {
    int i = resolve_child(t, x, context);
    if (i == 0)
        return 1;
    return t->plen[i];
}

/* Recursive expander: writes the expansion of pair i at *cursor.
 * Depth is bounded by npairs (<= 255) because every nested expansion
 * strictly decreases the pair index. */
static void expand_pair(const block_tables *t, int i, uint8_t **cursor) {
    const uint8_t child[2] = { t->left[i - 1], t->right[i - 1] };
    for (int k = 0; k < 2; k++) {
        int j = resolve_child(t, child[k], i);
        if (j == 0) {
            **cursor = child[k];
            (*cursor)++;
        } else {
            expand_pair(t, j, cursor);
        }
    }
}

/* Decode one block starting at `pos` in `data` (length `len`).
 * Appends the block's output to the growable `out` buffer.
 * `budget` is how many more output bytes the caller expects in
 * total; a block expanding past it is an error, checked BEFORE
 * allocating (expansion-bomb guard).
 * On success returns the position just past the block and stores the
 * block's `more` flag in *more_out. Returns 0 on error. */
static size_t decode_block(const uint8_t *data, size_t len, size_t pos,
                           uint8_t **out, size_t *out_len, size_t *out_cap,
                           size_t budget, int *more_out) {
    if (pos + 4 > len) {
        set_error("block header overruns input");
        return 0;
    }
    int npairs = data[pos];
    int more = data[pos + 1];
    size_t clen = rd_u16le(data + pos + 2);
    size_t p = pos + 4;

    if (npairs == 0) {
        /* Raw copy: `len` literal bytes. */
        if (p + clen > len) {
            set_error("raw block overruns input");
            return 0;
        }
        if (clen > budget) {
            set_error("block output exceeds expected length");
            return 0;
        }
        if (*out_len + clen > *out_cap) {
            size_t ncap = (*out_len + clen) * 2;
            if (ncap < *out_len + clen)
                ncap = *out_len + clen;
            uint8_t *nb = (uint8_t *)bpe_realloc(*out, ncap);
            if (!nb) {
                set_error("out of memory");
                return 0;
            }
            *out = nb;
            *out_cap = ncap;
        }
        if (clen > 0)
            memcpy(*out + *out_len, data + p, clen);
        *out_len += clen;
        *more_out = more;
        return p + clen;
    }

    if (p + 3u * (size_t)npairs > len) {
        set_error("pair table overruns input");
        return 0;
    }
    block_tables t;
    t.code = data + p;
    t.left = data + p + npairs;
    t.right = data + p + 2 * npairs;
    t.npairs = npairs;
    p += 3u * (size_t)npairs;
    if (p + clen > len) {
        set_error("block data overruns input");
        return 0;
    }
    const uint8_t *comp = data + p;
    p += clen;

    memset(t.index, 0, sizeof(t.index));
    memset(t.nxt, 0, sizeof(t.nxt));
    memset(t.plen, 0, sizeof(t.plen));
    for (int i = 1; i <= npairs; i++) {
        uint8_t c = t.code[i - 1];
        t.nxt[i] = t.index[c];
        t.index[c] = (uint8_t)i;
    }

    /* Bottom-up expansion lengths: children always resolve to strictly
     * smaller indices, so plen[i] only needs plen[< i]. */
    int overflow = 0;
    for (int i = 1; i <= npairs && !overflow; i++) {
        size_t a = child_len(&t, t.left[i - 1], i);
        size_t b = child_len(&t, t.right[i - 1], i);
        if (a > (size_t)-1 - b)
            overflow = 1;
        else
            t.plen[i] = a + b;
    }
    if (overflow) {
        set_error("pair expansion length overflow");
        return 0;
    }

    /* Total output length of this block. */
    size_t block_out = 0;
    for (size_t k = 0; k < clen; k++) {
        int i = t.index[comp[k]];
        size_t add = (i == 0) ? 1 : t.plen[i];
        if (add > (size_t)-1 - block_out) {
            set_error("block output length overflow");
            return 0;
        }
        block_out += add;
    }
    if (block_out > budget) {
        set_error("block output exceeds expected length");
        return 0;
    }

    if (*out_len + block_out > *out_cap) {
        size_t ncap = (*out_len + block_out) * 2;
        if (ncap < *out_len + block_out)
            ncap = *out_len + block_out;
        uint8_t *nb = (uint8_t *)bpe_realloc(*out, ncap);
        if (!nb) {
            set_error("out of memory");
            return 0;
        }
        *out = nb;
        *out_cap = ncap;
    }

    /* *out may still be NULL when block_out is 0 (clen == 0). */
    uint8_t *cursor = *out ? *out + *out_len : NULL;
    /* Defensive guard making the invariant explicit --
     * block_out == 0 iff clen == 0, so a non-empty block always
     * has a cursor; the analyzer could not prove it. */
    if (clen > 0 && !cursor) {
        set_error("out of memory");
        return 0;
    }
    for (size_t k = 0; k < clen; k++) {
        int i = t.index[comp[k]];
        if (i == 0) {
            *cursor++ = comp[k];
        } else {
            expand_pair(&t, i, &cursor);
        }
    }
    *out_len += block_out;
    *more_out = more;
    return p;
}

/* ---- whole-stream decode ---- */

uint8_t *bpe_decode(const uint8_t *packed, size_t packed_len,
                    size_t expected_len, int *out_blocks) {
    g_error[0] = '\0';
    uint8_t *out = NULL;
    size_t out_len = 0, out_cap = 0;
    size_t pos = 0;
    int blocks = 0;

    if (!packed) {
        set_error("null input");
        return NULL;
    }
    if (expected_len > BPE_MAX_DECODED) {
        snprintf(g_error, sizeof(g_error),
                 "expected length %llu exceeds maximum %u",
                 (unsigned long long)expected_len, BPE_MAX_DECODED);
        return NULL;
    }
    for (;;) {
        int more = 0;
        size_t npos = decode_block(packed, packed_len, pos,
                                   &out, &out_len, &out_cap,
                                   expected_len - out_len, &more);
        if (npos == 0) {
            free(out);
            return NULL;
        }
        pos = npos;
        blocks++;
        if (more == 0)
            break;
        if (blocks > BPE_MAX_BLOCKS) {
            free(out);
            set_error("too many blocks -- stream corrupt?");
            return NULL;
        }
    }
    if (out_len != expected_len) {
        free(out);
        snprintf(g_error, sizeof(g_error),
                 "decoded %llu bytes, expected %llu", (unsigned long long)out_len, (unsigned long long)expected_len);
        return NULL;
    }
    if (pos != packed_len) {
        free(out);
        snprintf(g_error, sizeof(g_error),
                 "decoded stream consumed %llu of %llu packed bytes",
                 (unsigned long long)pos, (unsigned long long)packed_len);
        return NULL;
    }
    if (!out) {
        /* Zero-length success: hand back a real buffer so NULL
         * unambiguously means failure. */
        out = (uint8_t *)bpe_malloc(1);
        if (!out) {
            set_error("out of memory");
            return NULL;
        }
    }
    if (out_blocks)
        *out_blocks = blocks;
    return out;
}

/* ---- bare .C0 chunk ---- */

uint8_t *bpe_decode_bare(const uint8_t *file, size_t file_len,
                         size_t *out_len, int *out_blocks) {
    g_error[0] = '\0';
    if (!file) {
        set_error("null input");
        return NULL;
    }
    if (file_len < 8) {
        set_error("file too short for a bare chunk header");
        return NULL;
    }
    size_t packed = rd_u32be(file);
    size_t unpacked = rd_u32be(file + 4);
    /* A bare chunk is exactly [u32be packed][u32be unpacked]
     * [packed bytes]: every shipped.C0 file is exactly
     * 8 + packed bytes (assets audit).  Reject both
     * truncation and trailing bytes after the packed stream --
     * the old form accepted a padded/concatenated file as
     * intact, which the font loader (dk_font_load_spoc, via
     * bpe_load_bare_chunk) reached unchecked.  Subtraction
     * form: 8 + packed wraps on 32-bit size_t when a corrupt
     * header claims a near-4 GiB packed size. */
    if (packed > file_len - 8) {
        set_error("bare chunk truncated");
        return NULL;
    }
    if (packed < file_len - 8) {
        set_error("bare chunk has trailing bytes");
        return NULL;
    }
    uint8_t *out = bpe_decode(file + 8, packed, unpacked, out_blocks);
    if (out && out_len)
        *out_len = unpacked;
    return out;
}

/* ---- .C1 container ---- */

int bpe_container_chunk_count(const uint8_t *file, size_t file_len) {
    g_error[0] = '\0';
    if (!file) {
        set_error("null input");
        return -1;
    }
    if (file_len < 2) {
        set_error("file too short for a container header");
        return -1;
    }
    int n = rd_u16be(file);
    if (2 + 4u * (size_t)n > file_len) {
        set_error("file too short for the chunk offset table");
        return -1;
    }
    return n;
}

uint8_t *bpe_container_decode_chunk(const uint8_t *file, size_t file_len,
                                    int index, size_t *out_len,
                                    int *out_blocks) {
    g_error[0] = '\0';
    int n = bpe_container_chunk_count(file, file_len);
    if (n < 0)
        return NULL;
    if (index < 0 || index >= n) {
        snprintf(g_error, sizeof(g_error),
                 "chunk index %d out of range (container has %d chunks)",
                 index, n);
        return NULL;
    }
    size_t hdr = 2 + 4u * (size_t)n;
    /* 64-bit start: hdr + a corrupt u32 offset wraps on 32-bit
     * size_t and could land back inside the file. */
    uint64_t start64 = (uint64_t)hdr +
                       rd_u32be(file + 2 + 4u * (size_t)index);
    size_t start;
    if (start64 > file_len || file_len - (size_t)start64 < 8) {
        set_error("chunk header overruns file");
        return NULL;
    }
    start = (size_t)start64;
    size_t packed = rd_u32be(file + start);
    size_t unpacked = rd_u32be(file + start + 4);
    if (packed > file_len - start - 8) {
        set_error("chunk truncated");
        return NULL;
    }
    uint8_t *out = bpe_decode(file + start + 8, packed, unpacked,
                              out_blocks);
    if (out && out_len)
        *out_len = unpacked;
    return out;
}

/* ---- disk convenience wrappers ---- */

static uint8_t *read_whole_file(const char *path, size_t *out_len) {
    if (!path) {
        set_error("null path");
        return NULL;
    }
    /* Only regular files are opened, as in drak_read_file:
     * a FIFO would block the open and a directory/device is
     * not a chunk file.  An existing non-regular exact path
     * fails instead of falling through to another spelling. */
    FILE *f = NULL;
    if (drak_is_regular_file_utf8(path)) {
        f = drak_fopen_utf8(path, "rb");
        if (!f) {
            snprintf(g_error, sizeof(g_error),
                     "cannot open file: %s", path);
            return NULL;
        }
    } else {
        bool is_dir;
        if (drak_stat_utf8(path, &is_dir, NULL, NULL)) {
            snprintf(g_error, sizeof(g_error),
                     "cannot open file: %s", path);
            return NULL;
        }
    }
    if (!f) {
        /* Same central case resolution as drak_read_file
         * (integration): exact, UPPER, lower, then a
         * unique mixed-case spelling; never a different file
         * when the exact one exists but is unreadable, and
         * never an ambiguous mixed-case guess.  This reader
         * stays separate from drak_read_file so its malloc
         * remains under this module's allocation fault hook. */
        char resolved[DRAK_PATH_MAX];
        if (!drak_resolve_path_case_insensitive(path, resolved,
                                                sizeof(resolved)) ||
            strcmp(resolved, path) == 0 ||
            !drak_is_regular_file_utf8(resolved) ||
            (f = drak_fopen_utf8(resolved, "rb")) == NULL) {
            snprintf(g_error, sizeof(g_error),
                     "cannot open file: %s", path);
            return NULL;
        }
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        set_error("cannot seek in file");
        return NULL;
    }
    long size = ftell(f);
    if (size < 0 || (uint64_t)size > (uint64_t)DRAK_WHOLE_FILE_MAX) {
        fclose(f);
        set_error("cannot determine file size");
        return NULL;
    }
    rewind(f);
    uint8_t *buf = (uint8_t *)bpe_malloc(size > 0 ? (size_t)size : 1);
    if (!buf) {
        fclose(f);
        set_error("out of memory");
        return NULL;
    }
    if (size > 0 && fread(buf, 1, (size_t)size, f) != (size_t)size) {
        free(buf);
        fclose(f);
        set_error("short read on file");
        return NULL;
    }
    fclose(f);
    *out_len = (size_t)size;
    return buf;
}

uint8_t *bpe_load_container_chunk(const char *path, int index,
                                  size_t *out_len, int *out_blocks) {
    size_t file_len = 0;
    uint8_t *file = read_whole_file(path, &file_len);
    if (!file)
        return NULL;
    uint8_t *out = bpe_container_decode_chunk(file, file_len, index,
                                              out_len, out_blocks);
    free(file);
    return out;
}

uint8_t *bpe_load_bare_chunk(const char *path, size_t *out_len,
                             int *out_blocks) {
    size_t file_len = 0;
    uint8_t *file = read_whole_file(path, &file_len);
    if (!file)
        return NULL;
    uint8_t *out = bpe_decode_bare(file, file_len, out_len, out_blocks);
    free(file);
    return out;
}
