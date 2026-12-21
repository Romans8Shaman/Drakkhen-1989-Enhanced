/* test_bpe.c -- verify the C BPE decoder against reference outputs.
 *
 * Decodes the game's containers with the C decoder and compares the
 * results byte-for-byte against the reference files produced by the
 * Python decoder in  (the unpacked/.bin files).
 *
 * Usage: test_bpe [game_dir] [unpacked_dir]
 * Defaults come from the build (DRAKKHEN_DEFAULT_GAME_DIR /
 * DRAKKHEN_DEFAULT_UNPACKED_DIR). Exits 0 if every check passes.
 *
 * Checks:
 *   DRAKM.CC1 chunk 0 == DRAKM.00.bin (36,938 B, creator)
 *   DRAKM.CC1 chunk 1 == DRAKM.01.bin (159,904 B, engine)
 *   DRAKTJ.CC1 chunk 0 == DRAKTJ.00.bin (159,656 B)
 *   DRAKTJ.CC1 chunk 1 == DRAKTJ.01.bin (614 B)
 *   DRDRIVER.6C1 chunk 0 == DRDRIVER.00.bin (3,942 B)
 *   RESI_VGA.6C0 bare chunk decodes to 40,256 bytes
 */

#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE /* mkdtemp (tests) */
#endif
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L /* symlink/link (tests) */
#endif
#include "drakkhen/bpe.h"
#include "drakkhen/platform.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Build-time default paths come from the generated
 * drakkhen_paths.h (see root CMakeLists.txt); the fallback
 * below keeps manual compiles working. */
#if defined(__has_include)
# if __has_include("drakkhen_paths.h")
#  include "drakkhen_paths.h"
# endif
#endif
#ifndef DRAKKHEN_DEFAULT_GAME_DIR
#define DRAKKHEN_DEFAULT_GAME_DIR "."
#endif
#ifndef DRAKKHEN_DEFAULT_UNPACKED_DIR
#define DRAKKHEN_DEFAULT_UNPACKED_DIR "."
#endif

static int g_failures;

static void check_container_chunk(const char *game_dir,
                                  const char *unpacked_dir,
                                  const char *container,
                                  int chunk, const char *reference) {
    char cpath[1024], rpath[1024];
    snprintf(cpath, sizeof(cpath), "%s/%s", game_dir, container);
    snprintf(rpath, sizeof(rpath), "%s/%s", unpacked_dir, reference);

    size_t ref_len = 0;
    uint8_t *ref = drak_read_file(rpath, &ref_len);
    if (!ref) {
        printf("FAIL %s chunk %d: cannot read reference %s\n",
               container, chunk, rpath);
        g_failures++;
        return;
    }
    size_t got_len = 0;
    int blocks = 0;
    uint8_t *got = bpe_load_container_chunk(cpath, chunk, &got_len, &blocks);
    if (!got) {
        printf("FAIL %s chunk %d: decode error: %s\n",
               container, chunk, bpe_error());
        free(ref);
        g_failures++;
        return;
    }
    if (got_len != ref_len) {
        printf("FAIL %s chunk %d: size %llu, expected %llu\n",
               container, chunk, (unsigned long long)got_len, (unsigned long long)ref_len);
        g_failures++;
    } else if (memcmp(got, ref, ref_len) != 0) {
        size_t first = 0;
        while (first < ref_len && got[first] == ref[first])
            first++;
        printf("FAIL %s chunk %d: bytes differ, first at offset %llu "
               "(got 0x%02x, expected 0x%02x)\n",
               container, chunk, (unsigned long long)first, got[first], ref[first]);
        g_failures++;
    } else {
        printf("PASS %s chunk %d: %llu bytes in %d blocks, "
               "byte-identical to %s\n",
               container, chunk, (unsigned long long)got_len, blocks, reference);
    }
    free(ref);
    free(got);
}

static void check_bare_chunk(const char *game_dir, const char *file,
                             size_t expected_len) {
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", game_dir, file);
    size_t got_len = 0;
    int blocks = 0;
    uint8_t *got = bpe_load_bare_chunk(path, &got_len, &blocks);
    if (!got) {
        printf("FAIL %s: decode error: %s\n", file, bpe_error());
        g_failures++;
        return;
    }
    if (got_len != expected_len) {
        printf("FAIL %s: size %llu, expected %llu\n",
               file, (unsigned long long)got_len, (unsigned long long)expected_len);
        g_failures++;
    } else {
        printf("PASS %s: %llu bytes in %d blocks (bare .C0 chunk)\n",
               file, (unsigned long long)got_len, blocks);
    }
    free(got);
}

/* Fuzz regression: a crafted expansion bomb (40 doubling
 * pairs -> 2^40 output from 125 packed bytes) and corrupt headers
 * claiming huge sizes must fail cleanly, not attempt the
 * allocation.  Before the fix the bomb aborted under ASan
 * (allocation-size-too-big in decode_block's realloc). */
static void check_bomb(void) {
    uint8_t buf[4 + 3 * 40 + 1];
    int i;
    buf[0] = 40; buf[1] = 0; buf[2] = 1; buf[3] = 0;
    for (i = 0; i < 40; i++)
        buf[4 + i] = (uint8_t)(i + 1);
    for (i = 0; i < 40; i++) {
        uint8_t child = (i == 0) ? (uint8_t)'A' : (uint8_t)i;
        buf[4 + 40 + i] = child;
        buf[4 + 80 + i] = child;
    }
    buf[4 + 120] = 40;
    if (bpe_decode(buf, sizeof(buf), 100, NULL) != NULL) {
        printf("FAIL bomb: decoded past expected length\n");
        g_failures++;
    } else {
        printf("PASS bomb: expansion past expected length rejected\n");
    }
    if (bpe_decode(buf, sizeof(buf), (size_t)1 << 40, NULL) != NULL) {
        printf("FAIL bomb: huge expected length accepted\n");
        g_failures++;
    } else {
        printf("PASS bomb: huge expected length rejected\n");
    }
    /* Bare chunk header claiming near-4 GiB packed/unpacked. */
    {
        uint8_t hdr[16];
        memset(hdr, 0xFF, sizeof(hdr));
        if (bpe_decode_bare(hdr, sizeof(hdr), NULL, NULL) != NULL) {
            printf("FAIL bomb: corrupt bare header accepted\n");
            g_failures++;
        } else {
            printf("PASS bomb: corrupt bare header rejected\n");
        }
    }
    /* Container with a chunk offset past end of file. */
    {
        uint8_t cont[14] = {0, 1, 0xFF, 0xFF, 0xFF, 0xF0,
                            0, 0, 0, 0, 0, 0, 0, 0};
        if (bpe_container_decode_chunk(cont, sizeof(cont), 0,
                                       NULL, NULL) != NULL) {
            printf("FAIL bomb: corrupt container offset accepted\n");
            g_failures++;
        } else {
            printf("PASS bomb: corrupt container offset rejected\n");
        }
    }
}

/* ---- Allocation-failure (OOM) paths ----
 *
 * Every allocation point in bpe.c (raw-block realloc, pair-block
 * realloc, whole-file malloc, zero-length malloc) and files.c
 * (drak_read_file malloc, which is also the palette/.XT loaders'
 * only allocation; the font loader allocates through bpe.c) is
 * failed in turn via the test hooks: for each operation, arm
 * "skip k allocations, fail the next" for k = 0, 1, 2,... until
 * the operation succeeds. Every armed run must fail cleanly
 * (NULL/false, out-params and caller structs untouched) and an
 * immediate unarmed retry must succeed byte-identically -- the
 * recovery contract. Leaks/double-frees on the cleanup paths are
 * caught by the ASan/LSan build, not by these checks.
 */

#include "drakkhen/assets.h"

#include <stdarg.h>

static int g_alloc_checks;

/* Printf-format checking for check() so a literal
 * % in a message (or a missing/mistyped argument) is a
 * compile warning, not a runtime garble. */
#if defined(__GNUC__) || defined(__clang__)
#if defined(__MINGW32__)
#define DK_CHECK_FMT __attribute__((format(gnu_printf, 2, 3)))
#else
#define DK_CHECK_FMT __attribute__((format(printf, 2, 3)))
#endif
#else
#define DK_CHECK_FMT
#endif
static void DK_CHECK_FMT check_alloc(bool ok, const char *fmt, ...) {
    va_list ap;
    g_alloc_checks++;
    if (!ok) {
        printf("FAIL alloc: ");
        va_start(ap, fmt);
        vprintf(fmt, ap);
        va_end(ap);
        printf("\n");
        g_failures++;
    }
}

/* Synthetic stream builders. Block output sizes grow fast enough
 * that every block forces a realloc of the output buffer. */
static const size_t k_block_out[5] = {10, 50, 200, 800, 3000};
#define ALLOC_STREAM_MAX 8192
#define ALLOC_EXPECT_MAX 8192

static void put_raw_block(uint8_t *packed, size_t *plen,
                          uint8_t *expect, size_t *elen,
                          size_t out_size, int more) {
    packed[(*plen)++] = 0;
    packed[(*plen)++] = (uint8_t)more;
    packed[(*plen)++] = (uint8_t)(out_size & 0xFF);
    packed[(*plen)++] = (uint8_t)(out_size >> 8);
    for (size_t i = 0; i < out_size; i++) {
        uint8_t b = (uint8_t)((*elen * 7u + 3u) & 0xFFu);
        packed[(*plen)++] = b;
        expect[(*elen)++] = b;
    }
}

static void put_pair_block(uint8_t *packed, size_t *plen,
                           uint8_t *expect, size_t *elen,
                           size_t out_size, int more) {
    size_t clen = out_size / 2; /* pair X -> "AB" */
    packed[(*plen)++] = 1;
    packed[(*plen)++] = (uint8_t)more;
    packed[(*plen)++] = (uint8_t)(clen & 0xFF);
    packed[(*plen)++] = (uint8_t)(clen >> 8);
    packed[(*plen)++] = 'X'; /* code */
    packed[(*plen)++] = 'A'; /* left */
    packed[(*plen)++] = 'B'; /* right */
    for (size_t i = 0; i < clen; i++) {
        packed[(*plen)++] = 'X';
        expect[(*elen)++] = 'A';
        expect[(*elen)++] = 'B';
    }
}

/* kind: 0 = all raw, 1 = all pair, 2 = alternating raw/pair. */
static void build_stream(int kind, uint8_t *packed, size_t *plen,
                         uint8_t *expect, size_t *elen) {
    *plen = 0;
    *elen = 0;
    for (int i = 0; i < 5; i++) {
        int more = i < 4;
        if (kind == 1 || (kind == 2 && (i & 1)))
            put_pair_block(packed, plen, expect, elen,
                           k_block_out[i], more);
        else
            put_raw_block(packed, plen, expect, elen,
                          k_block_out[i], more);
    }
}

/* Sweep bpe_decode over the stream; returns the number of
 * allocations the decode performs (the k at which it succeeds). */
static int sweep_bpe_decode(const char *name, const uint8_t *packed,
                            size_t plen, const uint8_t *expect,
                            size_t elen) {
    for (int k = 0; k < 64; k++) {
        int blocks = -777;
        bpe_fail_alloc_for_test(k, 1);
        uint8_t *out = bpe_decode(packed, plen, elen, &blocks);
        bpe_fail_alloc_for_test(0, 0);
        if (out) {
            check_alloc(blocks == 5, "%s: blocks %d", name, blocks);
            check_alloc(elen == 0 || memcmp(out, expect, elen) == 0,
                        "%s: bytes differ at k=%d", name, k);
            free(out);
            printf("PASS alloc: %s sweep, %d allocation(s) each "
                   "failed in turn\n", name, k);
            return k;
        }
        check_alloc(strcmp(bpe_error(), "out of memory") == 0,
                    "%s k=%d: error \"%s\", want out of memory",
                    name, k, bpe_error());
        check_alloc(blocks == -777,
                    "%s k=%d: out_blocks touched on failure", name, k);
        /* Recovery: immediate retry succeeds byte-identically. */
        out = bpe_decode(packed, plen, elen, &blocks);
        check_alloc(out && blocks == 5 &&
                        (elen == 0 || memcmp(out, expect, elen) == 0),
                    "%s k=%d: retry after OOM failed", name, k);
        free(out);
    }
    check_alloc(false, "%s: sweep never succeeded", name);
    return -1;
}

static void check_alloc_streams(void) {
    static uint8_t packed[ALLOC_STREAM_MAX];
    static uint8_t expect[ALLOC_EXPECT_MAX];
    size_t plen, elen;
    int n;

    build_stream(0, packed, &plen, expect, &elen);
    n = sweep_bpe_decode("raw multi-block", packed, plen, expect, elen);
    check_alloc(n >= 5, "raw sweep covered %d reallocs, want >= 5", n);

    build_stream(1, packed, &plen, expect, &elen);
    n = sweep_bpe_decode("pair multi-block", packed, plen, expect, elen);
    check_alloc(n >= 5, "pair sweep covered %d reallocs, want >= 5", n);

    build_stream(2, packed, &plen, expect, &elen);
    n = sweep_bpe_decode("mixed raw/pair", packed, plen, expect, elen);
    check_alloc(n >= 5, "mixed sweep covered %d reallocs, want >= 5", n);

    /* Repeated / delayed failures, then recovery. */
    build_stream(2, packed, &plen, expect, &elen);
    bpe_fail_alloc_for_test(0, 3);
    for (int i = 0; i < 3; i++) {
        uint8_t *out = bpe_decode(packed, plen, elen, NULL);
        check_alloc(out == NULL, "count=3: attempt %d succeeded", i);
        free(out);
    }
    {
        uint8_t *out = bpe_decode(packed, plen, elen, NULL);
        check_alloc(out && memcmp(out, expect, elen) == 0,
                    "count=3: recovery after 3 OOMs failed");
        free(out);
    }
    bpe_fail_alloc_for_test(2, 2);
    {
        uint8_t *out = bpe_decode(packed, plen, elen, NULL);
        check_alloc(out == NULL, "skip=2,count=2: first run succeeded");
        free(out);
        out = bpe_decode(packed, plen, elen, NULL);
        check_alloc(out == NULL, "skip=2,count=2: second run succeeded");
        free(out);
        out = bpe_decode(packed, plen, elen, NULL);
        check_alloc(out && memcmp(out, expect, elen) == 0,
                    "skip=2,count=2: recovery failed");
        free(out);
    }
    /* Disarming with count <= 0 cancels a pending failure. */
    bpe_fail_alloc_for_test(0, 5);
    bpe_fail_alloc_for_test(0, 0);
    {
        uint8_t *out = bpe_decode(packed, plen, elen, NULL);
        check_alloc(out != NULL, "disarm: decode still failed");
        free(out);
    }
}

static void check_alloc_zero_and_null(void) {
    /* Zero-length success is non-NULL (fix) and its one
     * allocation can fail. */
    static const uint8_t raw_empty[4] = {0, 0, 0, 0};
    static const uint8_t pair_empty[7] = {1, 0, 0, 0, 'X', 'A', 'B'};
    static const uint8_t bare_empty[12] = {
        0, 0, 0, 4, 0, 0, 0, 0, 0, 0, 0, 0};
    size_t len;
    int blocks;
    uint8_t *out;

    bpe_fail_alloc_for_test(0, 1);
    out = bpe_decode(raw_empty, sizeof(raw_empty), 0, NULL);
    check_alloc(out == NULL &&
                    strcmp(bpe_error(), "out of memory") == 0,
                "zero raw: OOM not reported");
    out = bpe_decode(raw_empty, sizeof(raw_empty), 0, &blocks);
    check_alloc(out != NULL && blocks == 1,
                "zero raw: success must be non-NULL");
    free(out);

    out = bpe_decode(pair_empty, sizeof(pair_empty), 0, &blocks);
    check_alloc(out != NULL && blocks == 1,
                "zero pair: success must be non-NULL");
    free(out);

    len = 999;
    blocks = -7;
    out = bpe_decode_bare(bare_empty, sizeof(bare_empty), &len, &blocks);
    check_alloc(out != NULL && len == 0 && blocks == 1,
                "zero bare: out=%p len=%llu blocks=%d",
                (void *)out, (unsigned long long)len, blocks);
    free(out);

    /* Zero expected but stream produces bytes: clean failure. */
    {
        static const uint8_t raw3[7] = {0, 0, 3, 0, 'a', 'b', 'c'};
        out = bpe_decode(raw3, sizeof(raw3), 0, NULL);
        check_alloc(out == NULL, "zero expected, 3 produced: accepted");
        free(out);
    }

    /* NULL inputs fail cleanly, armed or not, and consume no
     * armed failure (no allocation is attempted). */
    bpe_fail_alloc_for_test(0, 1);
    check_alloc(bpe_decode(NULL, 4, 0, NULL) == NULL, "NULL packed");
    check_alloc(bpe_decode(NULL, 0, 0, NULL) == NULL, "NULL packed 0");
    check_alloc(bpe_decode_bare(NULL, 16, NULL, NULL) == NULL,
                "NULL bare file");
    check_alloc(bpe_container_chunk_count(NULL, 16) == -1,
                "NULL container count");
    check_alloc(bpe_container_decode_chunk(NULL, 16, 0, NULL, NULL)
                    == NULL,
                "NULL container chunk");
    check_alloc(bpe_load_bare_chunk(NULL, NULL, NULL) == NULL,
                "NULL bare path");
    check_alloc(bpe_load_container_chunk(NULL, 0, NULL, NULL) == NULL,
                "NULL container path");
    /* The armed failure is still pending for a real allocation. */
    out = bpe_decode(raw_empty, sizeof(raw_empty), 0, NULL);
    check_alloc(out == NULL, "NULL inputs consumed armed failure");
    free(out);
    out = bpe_decode(raw_empty, sizeof(raw_empty), 0, NULL);
    check_alloc(out != NULL, "recovery after NULL+OOM failed");
    free(out);
}

static void check_alloc_overflow_corrupt(void) {
    static uint8_t packed[ALLOC_STREAM_MAX];
    static uint8_t expect[ALLOC_EXPECT_MAX];
    size_t plen, elen;
    build_stream(2, packed, &plen, expect, &elen);

    /* Overflow-size requests are rejected before allocating, so
     * an armed failure stays pending and the error is not OOM. */
    const size_t huge[] = {(size_t)-1, (size_t)1 << 40,
                           1024u * 1024u + 1u};
    for (size_t i = 0; i < sizeof(huge) / sizeof(huge[0]); i++) {
        bpe_fail_alloc_for_test(0, 1);
        uint8_t *out = bpe_decode(packed, plen, huge[i], NULL);
        check_alloc(out == NULL &&
                        strcmp(bpe_error(), "out of memory") != 0,
                    "huge expected %llu: out=%p err=%s",
                    (unsigned long long)huge[i], (void *)out, bpe_error());
        free(out);
        out = bpe_decode(packed, plen, elen, NULL);
        check_alloc(out == NULL,
                    "huge expected %llu consumed armed failure", (unsigned long long)huge[i]);
        free(out);
        out = bpe_decode(packed, plen, elen, NULL);
        check_alloc(out && memcmp(out, expect, elen) == 0,
                    "huge expected %llu: recovery failed", (unsigned long long)huge[i]);
        free(out);
    }

    /* Corrupt inputs combined with armed OOM: always clean NULL,
     * never a masked success, valid retry still works. */
    {
        uint8_t hdr[16];
        memset(hdr, 0xFF, sizeof(hdr));
        for (int k = 0; k < 3; k++) {
            bpe_fail_alloc_for_test(k, 1);
            check_alloc(bpe_decode_bare(hdr, sizeof(hdr), NULL, NULL)
                            == NULL,
                        "corrupt bare + OOM k=%d accepted", k);
            bpe_fail_alloc_for_test(0, 0);
        }
    }
    {
        static const uint8_t cont[14] = {0, 1, 0xFF, 0xFF, 0xFF, 0xF0,
                                         0, 0, 0, 0, 0, 0, 0, 0};
        bpe_fail_alloc_for_test(0, 1);
        check_alloc(bpe_container_decode_chunk(cont, sizeof(cont), 0,
                                               NULL, NULL) == NULL,
                    "corrupt container + OOM accepted");
        bpe_fail_alloc_for_test(0, 0);
        check_alloc(bpe_container_decode_chunk(cont, sizeof(cont), 5,
                                               NULL, NULL) == NULL,
                    "container index out of range accepted");
    }
    /* Truncated stream (valid prefix, cut mid-block) + OOM. */
    for (int k = 0; k < 4; k++) {
        bpe_fail_alloc_for_test(k, 1);
        uint8_t *out = bpe_decode(packed, plen - 100, elen, NULL);
        check_alloc(out == NULL, "truncated + OOM k=%d accepted", k);
        free(out);
        bpe_fail_alloc_for_test(0, 0);
    }
    {
        uint8_t *out = bpe_decode(packed, plen, elen, NULL);
        check_alloc(out && memcmp(out, expect, elen) == 0,
                    "corrupt+OOM: valid recovery failed");
        free(out);
    }

    /* Corrupt-stream cleanup paths (partial output freed), each
     * also with an armed OOM failure pending. */
    {
        static const uint8_t raw3[7] = {0, 0, 3, 0, 'a', 'b', 'c'};
        uint8_t *out;
        /* Produced less than expected. */
        out = bpe_decode(raw3, sizeof(raw3), 10, NULL);
        check_alloc(out == NULL, "short output accepted");
        free(out);
        /* Trailing packed bytes after the final block. */
        out = bpe_decode(raw3, sizeof(raw3), 3, NULL);
        check_alloc(out != NULL, "exact raw3 rejected");
        free(out);
        {
            uint8_t trail[8];
            memcpy(trail, raw3, sizeof(raw3));
            trail[7] = 0xEE;
            out = bpe_decode(trail, sizeof(trail), 3, NULL);
            check_alloc(out == NULL, "trailing bytes accepted");
            free(out);
        }
        /* Block header / raw / pair-table / pair-data overruns. */
        out = bpe_decode(raw3, 3, 3, NULL);
        check_alloc(out == NULL, "truncated block header accepted");
        free(out);
        {
            static const uint8_t raw_over[6] = {0, 0, 10, 0, 'a', 'b'};
            out = bpe_decode(raw_over, sizeof(raw_over), 10, NULL);
            check_alloc(out == NULL, "raw overrun accepted");
            free(out);
            static const uint8_t pair_over[6] = {5, 0, 1, 0, 'X', 'A'};
            out = bpe_decode(pair_over, sizeof(pair_over), 2, NULL);
            check_alloc(out == NULL, "pair table overrun accepted");
            free(out);
            static const uint8_t data_over[11] = {
                1, 0, 10, 0, 'X', 'A', 'B', 'X', 'X', 'X', 'X'};
            out = bpe_decode(data_over, sizeof(data_over), 20, NULL);
            check_alloc(out == NULL, "pair data overrun accepted");
            free(out);
        }
        /* Bare/container headers too short; chunk truncated. */
        check_alloc(bpe_decode_bare(raw3, 3, NULL, NULL) == NULL,
                    "short bare header accepted");
        check_alloc(bpe_container_chunk_count(raw3, 1) == -1,
                    "short container header accepted");
        {
            static const uint8_t cont[6] = {0, 2, 0, 0, 0, 0};
            check_alloc(bpe_container_chunk_count(cont, sizeof(cont))
                            == -1,
                        "short offset table accepted");
            static const uint8_t trunc[14] = {
                0, 1, 0, 0, 0, 0, 0, 0, 0, 100, 0, 0, 0, 3};
            check_alloc(bpe_container_decode_chunk(
                            trunc, sizeof(trunc), 0, NULL, NULL)
                            == NULL,
                        "truncated chunk accepted");
        }
        /* Too many blocks: 100001 empty raw blocks, more=1. */
        {
            size_t nblocks = 100002;
            uint8_t *many = (uint8_t *)malloc(nblocks * 4);
            check_alloc(many != NULL, "many-blocks buffer alloc");
            if (many) {
                for (size_t i = 0; i < nblocks; i++) {
                    many[i * 4] = 0;
                    many[i * 4 + 1] = 1;
                    many[i * 4 + 2] = 0;
                    many[i * 4 + 3] = 0;
                }
                bpe_fail_alloc_for_test(0, 1);
                out = bpe_decode(many, nblocks * 4, 0, NULL);
                check_alloc(out == NULL, "too many blocks accepted");
                free(out);
                bpe_fail_alloc_for_test(0, 0);
                free(many);
            }
        }
        /* size_t overflow in pair-expansion lengths: 100
         * doubling pairs overflow plen[] itself; 63 doubling
         * pairs referenced twice overflow the block total.
         * Both must fail before any allocation is attempted. */
        {
            uint8_t buf[4 + 3 * 100 + 2];
            for (int npairs = 63; npairs <= 100; npairs += 37) {
                size_t at = 0;
                buf[at++] = (uint8_t)npairs;
                buf[at++] = 0;
                buf[at++] = 2; /* clen */
                buf[at++] = 0;
                for (int i = 0; i < npairs; i++)
                    buf[at++] = (uint8_t)(i + 1); /* code */
                for (int rep = 0; rep < 2; rep++)
                    for (int i = 0; i < npairs; i++)
                        buf[at++] = i == 0 ? (uint8_t)'A'
                                           : (uint8_t)i;
                buf[at++] = (uint8_t)npairs;
                buf[at++] = (uint8_t)npairs;
                bpe_fail_alloc_for_test(0, 1);
                out = bpe_decode(buf, at, 1024, NULL);
                check_alloc(out == NULL &&
                                strstr(bpe_error(), "overflow")
                                    != NULL,
                            "%d doubling pairs: err=%s",
                            npairs, bpe_error());
                free(out);
                bpe_fail_alloc_for_test(0, 0);
            }
        }
        /* Directory as input/output path fails cleanly. */
        check_alloc(bpe_load_bare_chunk("/tmp", NULL, NULL) == NULL,
                    "directory bare load accepted");
        check_alloc(drak_read_file("/tmp", NULL) == NULL,
                    "directory read accepted");
        check_alloc(!drak_write_file("/tmp", raw3, 1),
                    "directory write accepted");
    }
}

/* Sweep a disk load (whole-file malloc + decode reallocs). */
static int sweep_bpe_load(const char *name, const char *path,
                          int chunk /* -1 = bare */,
                          const uint8_t *expect, size_t elen) {
    for (int k = 0; k < 64; k++) {
        size_t len = 999999;
        int blocks = -777;
        bpe_fail_alloc_for_test(k, 1);
        uint8_t *out = chunk < 0
            ? bpe_load_bare_chunk(path, &len, &blocks)
            : bpe_load_container_chunk(path, chunk, &len, &blocks);
        bpe_fail_alloc_for_test(0, 0);
        if (out) {
            check_alloc(len == elen &&
                            (elen == 0 ||
                             memcmp(out, expect, elen) == 0),
                        "%s: success bytes differ at k=%d", name, k);
            free(out);
            printf("PASS alloc: %s sweep, %d allocation(s) each "
                   "failed in turn\n", name, k);
            return k;
        }
        check_alloc(strcmp(bpe_error(), "out of memory") == 0,
                    "%s k=%d: error \"%s\"", name, k, bpe_error());
        check_alloc(len == 999999 && blocks == -777,
                    "%s k=%d: out-params touched on failure", name, k);
        len = 0;
        out = chunk < 0
            ? bpe_load_bare_chunk(path, &len, NULL)
            : bpe_load_container_chunk(path, chunk, &len, NULL);
        check_alloc(out && len == elen &&
                        (elen == 0 || memcmp(out, expect, elen) == 0),
                    "%s k=%d: retry after OOM failed", name, k);
        free(out);
    }
    check_alloc(false, "%s: sweep never succeeded", name);
    return -1;
}

static void put_be32(uint8_t *p, size_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static void check_alloc_disk(const char *game_dir) {
    static uint8_t packed[ALLOC_STREAM_MAX];
    static uint8_t expect[ALLOC_EXPECT_MAX];
    static uint8_t filebuf[ALLOC_STREAM_MAX + 64];
    size_t plen, elen;
    build_stream(2, packed, &plen, expect, &elen);

    /* Synthetic bare .C0 on disk. */
    const char *bare_path = "drakkhen_test_bpe_alloc_bare.tmp";
    put_be32(filebuf, plen);
    put_be32(filebuf + 4, elen);
    memcpy(filebuf + 8, packed, plen);
    check_alloc(drak_write_file(bare_path, filebuf, plen + 8),
                "write synthetic bare file");
    int n = sweep_bpe_load("bare load (synthetic)", bare_path, -1,
                           expect, elen);
    check_alloc(n >= 6, "bare load covered %d allocs, want >= 6 "
                "(file malloc + reallocs)", n);
    remove(bare_path);

    /* Synthetic container: chunk 0 = the stream, chunk 1 = zero
     * length. */
    const char *cont_path = "drakkhen_test_bpe_alloc_cont.tmp";
    size_t hdr = 2 + 8;
    size_t chunk0_len = 8 + plen;
    filebuf[0] = 0;
    filebuf[1] = 2;
    put_be32(filebuf + 2, 0);
    put_be32(filebuf + 6, chunk0_len);
    put_be32(filebuf + hdr, plen);
    put_be32(filebuf + hdr + 4, elen);
    memcpy(filebuf + hdr + 8, packed, plen);
    size_t at = hdr + chunk0_len;
    put_be32(filebuf + at, 4);
    put_be32(filebuf + at + 4, 0);
    filebuf[at + 8] = 0;
    filebuf[at + 9] = 0;
    filebuf[at + 10] = 0;
    filebuf[at + 11] = 0;
    check_alloc(drak_write_file(cont_path, filebuf, at + 12),
                "write synthetic container");
    n = sweep_bpe_load("container load (synthetic)", cont_path, 0,
                       expect, elen);
    check_alloc(n >= 6, "container load covered %d allocs", n);
    {
        size_t len = 999;
        bpe_fail_alloc_for_test(0, 1);
        uint8_t *out = bpe_load_container_chunk(cont_path, 1, &len,
                                                NULL);
        check_alloc(out == NULL && len == 999,
                    "zero container chunk: OOM not clean");
        free(out);
        out = bpe_load_container_chunk(cont_path, 1, &len, NULL);
        check_alloc(out != NULL && len == 0,
                    "zero container chunk: success must be non-NULL");
        free(out);
    }
    remove(cont_path);

    /* Missing file + armed OOM: open fails first, armed failure
     * stays pending, then a valid load hits it and recovers. */
    {
        char path[1024];
        snprintf(path, sizeof(path), "%s/RESI_VGA.6C0", game_dir);
        bpe_fail_alloc_for_test(0, 1);
        check_alloc(bpe_load_bare_chunk("no-such-file.6C0", NULL, NULL)
                        == NULL,
                    "missing bare file accepted");
        size_t len = 0;
        uint8_t *out = bpe_load_bare_chunk(path, &len, NULL);
        check_alloc(out == NULL,
                    "missing file consumed armed failure");
        free(out);
        out = bpe_load_bare_chunk(path, &len, NULL);
        check_alloc(out && len == 40256,
                    "missing+OOM: recovery failed (len %llu)", (unsigned long long)len);
        if (out) {
            /* Real-file sweep against the recovered bytes. */
            int m = sweep_bpe_load("bare load RESI_VGA.6C0", path, -1,
                                   out, len);
            check_alloc(m >= 2, "RESI sweep covered %d allocs", m);
        }
        free(out);
    }

    /* Real container chunk sweep (DRAKM.CC1 chunk 0). */
    {
        char path[1024];
        snprintf(path, sizeof(path), "%s/DRAKM.CC1", game_dir);
        size_t len = 0;
        uint8_t *base = bpe_load_container_chunk(path, 0, &len, NULL);
        check_alloc(base != NULL, "DRAKM.CC1 chunk 0 baseline load");
        if (base) {
            int m = sweep_bpe_load("container load DRAKM.CC1/0", path,
                                   0, base, len);
            check_alloc(m >= 2, "DRAKM sweep covered %d allocs", m);
        }
        free(base);
    }
}

static void check_alloc_files(void) {
    const char *path = "drakkhen_test_bpe_alloc_read.tmp";
    static const uint8_t data[] = "allocation failure test data";
    size_t len;
    uint8_t *buf;

    check_alloc(drak_write_file(path, data, sizeof(data)),
                "write read-test file");
    /* The single malloc, failed; out_len untouched; retry ok. */
    len = 999;
    drak_read_file_fail_alloc_for_test(0, 1);
    buf = drak_read_file(path, &len);
    check_alloc(buf == NULL && len == 999,
                "read OOM: buf=%p len=%llu", (void *)buf, (unsigned long long)len);
    free(buf);
    buf = drak_read_file(path, &len);
    check_alloc(buf && len == sizeof(data) &&
                    memcmp(buf, data, sizeof(data)) == 0,
                "read OOM: recovery failed");
    free(buf);
    /* skip=1: the one allocation succeeds despite the arm. */
    drak_read_file_fail_alloc_for_test(1, 1);
    buf = drak_read_file(path, &len);
    check_alloc(buf != NULL, "read skip=1 should succeed");
    free(buf);
    drak_read_file_fail_alloc_for_test(0, 0);
    remove(path);

    /* Empty file: non-NULL, len 0; OOM still applies. */
    check_alloc(drak_write_file(path, NULL, 0),
                "write empty file (NULL data, len 0)");
    len = 999;
    buf = drak_read_file(path, &len);
    check_alloc(buf != NULL && len == 0,
                "empty read: buf=%p len=%llu", (void *)buf, (unsigned long long)len);
    free(buf);
    drak_read_file_fail_alloc_for_test(0, 1);
    buf = drak_read_file(path, &len);
    check_alloc(buf == NULL, "empty read OOM accepted");
    free(buf);
    buf = drak_read_file(path, &len);
    check_alloc(buf != NULL && len == 0, "empty read recovery failed");
    free(buf);
    remove(path);

    /* Missing / NULL path + armed OOM: no allocation attempted,
     * armed failure stays pending. */
    check_alloc(drak_write_file(path, data, sizeof(data)),
                "rewrite read-test file");
    drak_read_file_fail_alloc_for_test(0, 1);
    check_alloc(drak_read_file("no-such-file.bin", NULL) == NULL,
                "missing read accepted");
    check_alloc(drak_read_file(NULL, NULL) == NULL, "NULL read path");
    buf = drak_read_file(path, NULL);
    check_alloc(buf == NULL, "missing/NULL consumed armed failure");
    free(buf);
    buf = drak_read_file(path, NULL);
    check_alloc(buf != NULL, "read recovery after missing+OOM failed");
    free(buf);
    remove(path);

    check_alloc(!drak_write_file(NULL, data, 1), "write NULL path");
    check_alloc(!drak_write_file(path, NULL, 1), "write NULL data");
}

static bool font_equal(const dk_font_t *a, const dk_font_t *b) {
    return a->len == b->len && a->table_end == b->table_end &&
           a->first == b->first && a->last == b->last &&
           a->rows == b->rows && a->stride == b->stride &&
           memcmp(a->data, b->data, sizeof(a->data)) == 0;
}

static void check_alloc_assets(const char *game_dir) {
    char path[1024];

    /* Palette: sole allocation is drak_read_file's malloc. */
    snprintf(path, sizeof(path), "%s/GAME.7AL", game_dir);
    {
        drak_color pal[256], base[256], sentinel[256];
        memset(sentinel, 0xAA, sizeof(sentinel));
        check_alloc(dk_load_palette_al(path, base),
                    "palette baseline load");
        memcpy(pal, sentinel, sizeof(pal));
        drak_read_file_fail_alloc_for_test(0, 1);
        check_alloc(!dk_load_palette_al(path, pal),
                    "palette OOM accepted");
        check_alloc(memcmp(pal, sentinel, sizeof(pal)) == 0,
                    "palette OOM touched out");
        check_alloc(dk_load_palette_al(path, pal) &&
                        memcmp(pal, base, sizeof(pal)) == 0,
                    "palette OOM recovery failed");
        check_alloc(!dk_load_palette_al(NULL, pal), "palette NULL path");
        check_alloc(!dk_load_palette_al(path, NULL), "palette NULL out");
        /* Corrupt (wrong size) + armed OOM. */
        const char *bad = "drakkhen_test_bpe_alloc_pal.tmp";
        check_alloc(drak_write_file(bad, (const uint8_t *)"short", 5),
                    "write corrupt palette");
        memcpy(pal, sentinel, sizeof(pal));
        drak_read_file_fail_alloc_for_test(0, 1);
        check_alloc(!dk_load_palette_al(bad, pal) &&
                        memcmp(pal, sentinel, sizeof(pal)) == 0,
                    "corrupt palette + OOM not clean");
        drak_read_file_fail_alloc_for_test(0, 0);
        check_alloc(!dk_load_palette_al(bad, pal),
                    "corrupt palette accepted unarmed");
        remove(bad);
    }

    /* .XT: sole allocation is drak_read_file's malloc; a failed
     * reload leaves the previously loaded table usable. */
    snprintf(path, sizeof(path), "%s/0.7XT", game_dir);
    {
        dk_xt_t xt;
        memset(&xt, 0, sizeof(xt));
        xt.len = 777;
        xt.entry_count = 55;
        drak_read_file_fail_alloc_for_test(0, 1);
        check_alloc(!dk_xt_load(path, &xt), "xt OOM accepted");
        check_alloc(xt.data == NULL && xt.len == 777 &&
                        xt.entry_count == 55,
                    "xt OOM touched out");
        check_alloc(dk_xt_load(path, &xt) && xt.entry_count == 96,
                    "xt OOM recovery failed");
        uint8_t *old_data = xt.data;
        drak_read_file_fail_alloc_for_test(0, 1);
        check_alloc(!dk_xt_load(path, &xt), "xt reload OOM accepted");
        const char *e0 = dk_xt_entry(&xt, 0);
        check_alloc(xt.data == old_data && e0 &&
                        strcmp(e0, "Hello stranger!") == 0,
                    "xt failed reload clobbered live table");
        dk_xt_free(&xt);
        dk_xt_free(&xt); /* double free of the struct is safe */
        dk_xt_free(NULL);
        check_alloc(!dk_xt_load(NULL, &xt), "xt NULL path");
        check_alloc(!dk_xt_load(path, NULL), "xt NULL out");
        /* Corrupt .XT + armed OOM. */
        static const uint8_t bad_xt[] = {0, 2, 1, 1, 0, 0, 0,
                                         'a', 'b', 'c'};
        const char *bad = "drakkhen_test_bpe_alloc_xt.tmp";
        check_alloc(drak_write_file(bad, bad_xt, sizeof(bad_xt)),
                    "write corrupt xt");
        memset(&xt, 0, sizeof(xt));
        drak_read_file_fail_alloc_for_test(0, 1);
        check_alloc(!dk_xt_load(bad, &xt) && xt.data == NULL,
                    "corrupt xt + OOM not clean");
        drak_read_file_fail_alloc_for_test(0, 0);
        check_alloc(!dk_xt_load(bad, &xt), "corrupt xt accepted");
        dk_xt_free(&xt);
        remove(bad);
    }

    /* Font: allocations are bpe.c's (file malloc + decode
     * reallocs); sweep every one. Failure leaves *out untouched
     * (fix: header fields were committed before
     * validation finished). */
    snprintf(path, sizeof(path), "%s/SPOC_VGA.6C0", game_dir);
    {
        dk_font_t font, base, sentinel;
        memset(&base, 0, sizeof(base));
        check_alloc(dk_font_load_spoc(path, &base),
                    "font baseline load");
        memset(&sentinel, 0xAA, sizeof(sentinel));
        int total = -1;
        for (int k = 0; k < 64; k++) {
            memcpy(&font, &sentinel, sizeof(font));
            bpe_fail_alloc_for_test(k, 1);
            bool ok = dk_font_load_spoc(path, &font);
            bpe_fail_alloc_for_test(0, 0);
            if (ok) {
                check_alloc(font_equal(&font, &base),
                            "font sweep k=%d bytes differ", k);
                total = k;
                break;
            }
            check_alloc(memcmp(&font, &sentinel, sizeof(font)) == 0,
                        "font OOM k=%d touched out", k);
            memset(&font, 0, sizeof(font));
            check_alloc(dk_font_load_spoc(path, &font) &&
                            font_equal(&font, &base),
                        "font OOM k=%d recovery failed", k);
        }
        check_alloc(total >= 2, "font sweep covered %d allocs", total);
        printf("PASS alloc: font load sweep, %d allocation(s) each "
               "failed in turn\n", total);
        check_alloc(!dk_font_load_spoc(NULL, &font), "font NULL path");
        check_alloc(!dk_font_load_spoc(path, NULL), "font NULL out");
        check_alloc(memcmp(&font, &base, sizeof(font)) == 0 ||
                        font_equal(&font, &base),
                    "font NULL-arg calls touched out");
    }
    /* Corrupt font header: *out untouched (partial-commit fix),
     * through both raw and SPOC-decoded entry points. */
    {
        uint8_t raw[64];
        dk_font_t font, sentinel;
        memset(raw, 0, sizeof(raw));
        raw[0] = 'A'; raw[1] = 'Y'; raw[2] = 5; raw[3] = 16;
        raw[6] = 0; raw[7] = 88; /* need 138 > 64 available */
        memset(&sentinel, 0xAA, sizeof(sentinel));
        memcpy(&font, &sentinel, sizeof(font));
        check_alloc(!dk_font_from_raw(raw, sizeof(raw), &font) &&
                        memcmp(&font, &sentinel, sizeof(font)) == 0,
                    "corrupt raw font touched out");
        uint8_t spoc[32];
        memset(spoc, 0, sizeof(spoc));
        spoc[0] = 16; /* table bytes */
        spoc[8] = 16; /* font blob offset -> zeroed header */
        memcpy(&font, &sentinel, sizeof(font));
        check_alloc(!dk_font_from_spoc_decoded(spoc, sizeof(spoc),
                                               &font) &&
                        memcmp(&font, &sentinel, sizeof(font)) == 0,
                    "corrupt spoc font touched out");
        check_alloc(!dk_font_from_raw(NULL, 64, &font),
                    "raw font NULL input");
        check_alloc(!dk_font_from_spoc_decoded(NULL, 32, &font),
                    "spoc font NULL input");
    }
}

/* Integration: central case-insensitive basename
 * resolution (files.c) and bare-chunk trailing-byte rejection.
 * Preference: exact, then UPPER, then lower, then a unique
 * mixed-case spelling; ambiguous mixed spellings fail closed.
 * Skipped on Windows, whose filesystem cannot hold the
 * case-variant files this test creates side by side.  The
 * helpers themselves are portable (UTF-8 fopen). */
#ifndef _WIN32 /* only the case test uses it */
static bool write_exact(const char *path, const void *data, size_t len) {
    FILE *f = drak_fopen_utf8(path, "wb");
    bool ok;
    if (!f)
        return false;
    ok = len == 0 || fwrite(data, 1, len, f) == len;
    if (fclose(f) != 0)
        ok = false;
    return ok;
}

#endif

static bool read_exact_is(const char *path, const char *want) {
    char buf[64];
    size_t n;
    FILE *f = drak_fopen_utf8(path, "rb");
    if (!f)
        return false;
    n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = '\0';
    return strcmp(buf, want) == 0;
}

static bool read_via_is(const char *path, const char *want) {
    size_t len = 0;
    uint8_t *data = drak_read_file(path, &len);
    bool ok = data && len == strlen(want) &&
              memcmp(data, want, len) == 0;
    free(data);
    return ok;
}
#ifndef _WIN32
#include <unistd.h>
/* Unique per-process directory for the case tests: fixed /tmp
 * names collided when the three versions' suites (or parallel
 * CTest runs) ran at once -- ambiguous-write checks failed on
 * another run's files. Rotating buffers: callers use each path
 * immediately; the cleanup list holds basenames, not paths. */
static char g_case_dir[256];
static const char *case_path(const char *name) {
    static char bufs[32][512];
    static unsigned next_buf;
    char *buf;
    if (!g_case_dir[0]) {
        char tmpl[] = "/tmp/dkcase-XXXXXX";
        char *dir = mkdtemp(tmpl);
        snprintf(g_case_dir, sizeof(g_case_dir), "%s",
                 dir ? dir : "/tmp");
    }
    buf = bufs[next_buf++ % 32u];
    snprintf(buf, 512, "%s/%s", g_case_dir, name);
    return buf;
}
#endif

static void check_case_resolution(const char *game_dir) {
#ifdef _WIN32
    (void)game_dir;
    printf("PASS case: skipped on Windows (case-insensitive FS)\n");
#else
    static const char *const cleanup[] = { /* basenames */
        "DkCase2oGame_Vga.7c1",
        "DKCASE2OPREF.TXT", "dkcase2opref.txt",
        "DkCase2oPref.Txt",
        "DkCase2oAmbig.One", "dKcAsE2oAmbig.oNe",
        "DKCASE2OAMBIG.ONE",
        "DkCase2oPerso.Sav", "DKCASE2OPERSO.SAV",
        "DkCase2oNew.Sav", "DkCase2oBare.6c0",
        "drakkhen_test_bpe_font_trailing.tmp",
    };
    char resolved[512];
    size_t i;
    for (i = 0; i < sizeof(cleanup) / sizeof(cleanup[0]); i++)
        remove(case_path(cleanup[i]));

    /* Default macOS APFS is case-insensitive like Windows: the
     * case-variant files below cannot coexist there.  Probe at
     * runtime (a case-sensitive APFS volume still runs the test)
     * and skip cleanly instead of failing.. */
    if (write_exact(case_path("DkCaseProbe.Txt"), "x", 1)) {
        FILE *probe = fopen(case_path("DKCASEPROBE.TXT"), "rb");
        if (probe) {
            fclose(probe);
            remove(case_path("DkCaseProbe.Txt"));
            if (g_case_dir[0])
                (void)rmdir(g_case_dir);
            printf("PASS case: skipped (case-insensitive FS)\n");
            return;
        }
        remove(case_path("DkCaseProbe.Txt"));
    }

    /* Unique mixed-case spelling found from any request case. */
    check_alloc(write_exact(case_path("DkCase2oGame_Vga.7c1"), "mixed", 5),
                "case: write mixed file");
    check_alloc(read_via_is(case_path("DKCASE2OGAME_VGA.7C1"), "mixed"),
                "case: upper request missed mixed file");
    check_alloc(read_via_is(case_path("dkcase2ogame_vga.7c1"), "mixed"),
                "case: lower request missed mixed file");
    check_alloc(read_via_is(case_path("Dkcase2oGAME_vga.7C1"), "mixed"),
                "case: distinct mixed request missed mixed file");
    check_alloc(drak_resolve_path_case_insensitive(
                    case_path("dkcase2ogame_vga.7c1"), resolved,
                    sizeof(resolved)) &&
                strcmp(resolved, case_path("DkCase2oGame_Vga.7c1")) == 0,
                "case: resolver returned %s", resolved);

    /* Preference: UPPER over lower+mixed, then lower over
     * mixed; an exact spelling always wins. */
    check_alloc(write_exact(case_path("DKCASE2OPREF.TXT"), "upper", 5) &&
                write_exact(case_path("dkcase2opref.txt"), "lower", 5) &&
                write_exact(case_path("DkCase2oPref.Txt"), "mixed", 5),
                "case: write preference files");
    check_alloc(read_via_is(case_path("dKcAsE2OpReF.tXt"), "upper"),
                "case: UPPER not preferred over lower/mixed");
    check_alloc(read_via_is(case_path("dkcase2opref.txt"), "lower"),
                "case: exact lower did not win");
    check_alloc(read_via_is(case_path("DKCASE2OPREF.TXT"), "upper"),
                "case: exact UPPER did not win");
    remove(case_path("DKCASE2OPREF.TXT"));
    check_alloc(read_via_is(case_path("dKcAsE2OpReF.tXt"), "lower"),
                "case: lower not preferred over mixed");
    remove(case_path("dkcase2opref.txt"));
    check_alloc(read_via_is(case_path("dKcAsE2OpReF.tXt"), "mixed"),
                "case: unique mixed not found after lower removed");

    /* Ambiguous mixed spellings: read and write fail closed,
     * no new file is created, existing files are untouched. */
    check_alloc(write_exact(case_path("DkCase2oAmbig.One"), "aaa", 3) &&
                write_exact(case_path("dKcAsE2oAmbig.oNe"), "bbb", 3),
                "case: write ambiguous files");
    check_alloc(!drak_resolve_path_case_insensitive(
                    case_path("DKCASE2OAMBIG.ONE"), resolved,
                    sizeof(resolved)),
                "case: ambiguous name resolved to %s", resolved);
    check_alloc(drak_read_file(case_path("DKCASE2OAMBIG.ONE"), NULL) == NULL,
                "case: ambiguous read opened a file");
    check_alloc(!drak_write_file(case_path("DKCASE2OAMBIG.ONE"),
                                 (const uint8_t *)"zzz", 3),
                "case: ambiguous write accepted");
    check_alloc(!read_exact_is(case_path("DKCASE2OAMBIG.ONE"), "zzz") &&
                read_exact_is(case_path("DkCase2oAmbig.One"), "aaa") &&
                read_exact_is(case_path("dKcAsE2oAmbig.oNe"), "bbb"),
                "case: ambiguous write touched a file");

    /* Write reuses an existing mixed spelling; a name with no
     * existing spelling is created exactly as given. */
    check_alloc(write_exact(case_path("DkCase2oPerso.Sav"), "old", 3),
                "case: write mixed save");
    check_alloc(drak_write_file(case_path("DKCASE2OPERSO.SAV"),
                                (const uint8_t *)"new", 3),
                "case: write over mixed save failed");
    {
        FILE *exact = fopen(case_path("DKCASE2OPERSO.SAV"), "rb");
        check_alloc(read_exact_is(case_path("DkCase2oPerso.Sav"), "new") &&
                    exact == NULL,
                    "case: write created a second save spelling");
        if (exact)
            fclose(exact);
    }
    check_alloc(drak_write_file(case_path("DkCase2oNew.Sav"),
                                (const uint8_t *)"fresh", 5) &&
                read_exact_is(case_path("DkCase2oNew.Sav"), "fresh"),
                "case: write of new file failed");

    /* BPE disk reader resolves mixed case too, and a bare
     * chunk with trailing bytes is rejected everywhere --
     * in memory, on disk, and through dk_font_load_spoc. */
    {
        static const uint8_t bare[15] = {
            0, 0, 0, 7, 0, 0, 0, 3, 0, 0, 3, 0, 'a', 'b', 'c'};
        uint8_t padded[16];
        size_t len = 999;
        uint8_t *out;
        memcpy(padded, bare, sizeof(bare));
        padded[15] = 0xEE;
        check_alloc(write_exact(case_path("DkCase2oBare.6c0"), bare,
                                sizeof(bare)),
                    "case: write mixed bare file");
        out = bpe_load_bare_chunk(case_path("DKCASE2OBARE.6C0"), &len, NULL);
        check_alloc(out && len == 3 && memcmp(out, "abc", 3) == 0,
                    "case: bpe load missed mixed bare file");
        free(out);
        bpe_fail_alloc_for_test(0, 1);
        check_alloc(bpe_decode_bare(padded, sizeof(padded), NULL,
                                    NULL) == NULL &&
                    strstr(bpe_error(), "trailing") != NULL,
                    "bare trailing bytes accepted: %s", bpe_error());
        out = bpe_decode_bare(bare, sizeof(bare), &len, NULL);
        check_alloc(out == NULL,
                    "bare trailing rejection consumed armed failure");
        free(out);
        out = bpe_decode_bare(bare, sizeof(bare), &len, NULL);
        check_alloc(out && len == 3,
                    "bare recovery after trailing+OOM failed");
        free(out);
        check_alloc(write_exact(case_path("DkCase2oBare.6c0"), padded,
                                sizeof(padded)),
                    "case: write padded bare file");
        check_alloc(bpe_load_bare_chunk(case_path("DkCase2oBare.6c0"),
                                        NULL, NULL) == NULL,
                    "padded bare file loaded from disk");
    }
    {
        char spoc_path[1024];
        size_t spoc_len = 0;
        uint8_t *spoc;
        dk_font_t font, sentinel;
        snprintf(spoc_path, sizeof(spoc_path), "%s/SPOC_VGA.6C0",
                 game_dir);
        spoc = drak_read_file(spoc_path, &spoc_len);
        check_alloc(spoc != NULL, "font trailing: read real SPOC");
        if (spoc) {
            const char *tmp =
                case_path("drakkhen_test_bpe_font_trailing.tmp");
            FILE *f = fopen(tmp, "wb");
            bool wrote = f && fwrite(spoc, 1, spoc_len, f) ==
                                  spoc_len &&
                         fputc(0xEE, f) != EOF;
            if (f && fclose(f) != 0)
                wrote = false;
            check_alloc(wrote, "font trailing: write padded copy");
            memset(&sentinel, 0xAA, sizeof(sentinel));
            memcpy(&font, &sentinel, sizeof(font));
            check_alloc(!dk_font_load_spoc(tmp, &font) &&
                        memcmp(&font, &sentinel, sizeof(font)) == 0,
                        "font loader accepted trailing-byte SPOC");
            check_alloc(dk_font_load_spoc(spoc_path, &font),
                        "font loader rejected exact SPOC (control)");
            remove(tmp);
        }
        free(spoc);
    }

    for (i = 0; i < sizeof(cleanup) / sizeof(cleanup[0]); i++)
        remove(case_path(cleanup[i]));
    if (g_case_dir[0])
        (void)rmdir(g_case_dir);
    printf("PASS case: mixed-case resolution + bare trailing "
           "rejection\n");
#endif
}


/* ---- Atomic replace, UTF-8 and long paths ---- */
#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#else
#include <io.h>
#include <sys/stat.h>
#endif

static void check_stage50_files(void) {
    const char *dir = "dk50-\xc3\xbc\xc3\xb1\xc3\xaf-\xe6\x97\xa5\xe6\x9c\xac";
    char path[512];
    char *env;
    bool is_dir = false;
    uint64_t size = 0;
    int64_t mtime = 0;
    (void)drak_remove_utf8("dk50-atomic.sav");
    check_alloc(drak_write_file("dk50-atomic.sav",
                                (const uint8_t *)"old-save", 8),
                "stage50: atomic write create");
    check_alloc(drak_write_file("dk50-atomic.sav",
                                (const uint8_t *)"new", 3) &&
                read_exact_is("dk50-atomic.sav", "new"),
                "stage50: atomic replace over existing");
    check_alloc(drak_stat_utf8("dk50-atomic.sav", &is_dir, &size,
                               &mtime) &&
                !is_dir && size == 3 && mtime > 0,
                "stage50: stat utf8");
    /* Read-only target: replace must fail, content intact. */
#ifndef _WIN32
    check_alloc(chmod("dk50-atomic.sav", 0444) == 0,
                "stage50: chmod read-only");
#else
    check_alloc(_chmod("dk50-atomic.sav", _S_IREAD) == 0,
                "stage50: chmod read-only");
#endif
    check_alloc(!drak_write_file("dk50-atomic.sav",
                                 (const uint8_t *)"zzz", 3) &&
                read_exact_is("dk50-atomic.sav", "new"),
                "stage50: read-only target replaced");
#ifndef _WIN32
    (void)chmod("dk50-atomic.sav", 0644);
    /* Symlink and hard link are written through, not replaced. */
    (void)remove("dk50-link.sav");
    (void)remove("dk50-hard.sav");
    if (symlink("dk50-atomic.sav", "dk50-link.sav") == 0) {
        check_alloc(drak_write_file("dk50-link.sav",
                                    (const uint8_t *)"via-link", 8) &&
                    read_exact_is("dk50-atomic.sav", "via-link"),
                    "stage50: symlink not written through");
        (void)remove("dk50-link.sav");
    }
    if (link("dk50-atomic.sav", "dk50-hard.sav") == 0) {
        check_alloc(drak_write_file("dk50-hard.sav",
                                    (const uint8_t *)"via-hard", 8) &&
                    read_exact_is("dk50-atomic.sav", "via-hard"),
                    "stage50: hard link not written through");
        (void)remove("dk50-hard.sav");
    }
    /* Non-regular files are never opened: a FIFO read/write
     * would block, a directory read used to succeed empty,
     * and a link to a FIFO is a blocked write target. */
    (void)remove("dk-fifo.sav");
    (void)remove("dk-fifo-link.sav");
    if (mkfifo("dk-fifo.sav", 0600) == 0) {
        size_t flen = 0;
        check_alloc(drak_read_file("dk-fifo.sav", &flen) == NULL,
                    "files: FIFO read accepted");
        check_alloc(bpe_load_bare_chunk("dk-fifo.sav", &flen,
                                        NULL) == NULL,
                    "files: FIFO chunk read accepted");
        check_alloc(!drak_write_file("dk-fifo.sav",
                                     (const uint8_t *)"x", 1),
                    "files: FIFO write accepted");
        check_alloc(drak_path_replace_state_utf8("dk-fifo.sav") == 2,
                    "files: FIFO replace state not blocked");
        if (symlink("dk-fifo.sav", "dk-fifo-link.sav") == 0) {
            check_alloc(!drak_write_file("dk-fifo-link.sav",
                                         (const uint8_t *)"x", 1),
                        "files: link-to-FIFO write accepted");
            check_alloc(drak_path_replace_state_utf8(
                            "dk-fifo-link.sav") == 2,
                        "files: link-to-FIFO not blocked");
            (void)remove("dk-fifo-link.sav");
        }
        (void)remove("dk-fifo.sav");
    }
    check_alloc(drak_read_file(".", NULL) == NULL,
                "files: directory read accepted");
    /* Existence without opening (screenshot name choice): a
     * dangling link's name is in use even though stat fails,
     * and a FIFO counts without being opened. */
    (void)remove("dk-dangling.sav");
    if (symlink("dk-no-such-target.sav", "dk-dangling.sav") == 0) {
        check_alloc(drak_path_exists_utf8("dk-dangling.sav") &&
                    !drak_path_exists_utf8("dk-no-such-target.sav"),
                    "files: dangling link existence");
        check_alloc(drak_fopen_regular_read_utf8(
                        "dk-dangling.sav") == NULL,
                    "files: dangling link regular-open accepted");
        (void)remove("dk-dangling.sav");
    }
    check_alloc(drak_sync_directory_utf8("."),
                "files: sync directory failed");
    /* A size-0-reporting regular file with content (procfs)
     * reads its content, not an empty success. */
    {
        size_t plen = 0;
        uint8_t *proc = drak_read_file("/proc/version", &plen);
        check_alloc(proc == NULL || plen > 0,
                    "files: procfs read came back empty");
        free(proc);
    }
    /* A write bit for somebody else is not write permission:
     * mode 0002 owned by this user must not be replaced by
     * the atomic rename (another user's 0600 save in a
     * writable directory was replaced, locking them out).
     * Root bypasses permission checks, so only test unprivileged. */
    if (getuid() != 0) {
        (void)chmod("dk50-atomic.sav", 0002);
        check_alloc(drak_path_replace_state_utf8(
                        "dk50-atomic.sav") == 2 &&
                    !drak_write_file("dk50-atomic.sav",
                                     (const uint8_t *)"zzz", 3),
                    "files: other-writable-only target replaced");
        (void)chmod("dk50-atomic.sav", 0644);
    }
    /* Oversized whole-file read fails before allocating. */
    {
        FILE *f = fopen("dk-oversized.sav", "wb");
        check_alloc(f != NULL, "files: oversized fixture");
        if (f) {
            check_alloc(ftruncate(fileno(f),
                                  (off_t)DRAK_WHOLE_FILE_MAX + 1) == 0,
                        "files: oversized truncate");
            fclose(f);
            check_alloc(drak_read_file("dk-oversized.sav",
                                       NULL) == NULL,
                        "files: oversized read accepted");
            (void)remove("dk-oversized.sav");
        }
    }
    /* Mode preserved across atomic replace. */
    (void)chmod("dk50-atomic.sav", 0640);
    check_alloc(drak_write_file("dk50-atomic.sav",
                                (const uint8_t *)"mode", 4),
                "stage50: mode-preserve write");
    {
        struct stat st;
        check_alloc(stat("dk50-atomic.sav", &st) == 0 &&
                    (st.st_mode & 0777) == 0640,
                    "stage50: mode not preserved (%o)",
                    (unsigned)(st.st_mode & 0777));
    }
#else
    (void)_chmod("dk50-atomic.sav", _S_IREAD | _S_IWRITE);
#endif
    (void)drak_remove_utf8("dk50-atomic.sav");
    /* Directory target fails. */
    check_alloc(!drak_write_file(".", (const uint8_t *)"x", 1),
                "stage50: directory write accepted");
    /* drak_replace_utf8 over an existing file. */
    check_alloc(drak_write_file("dk50-repl.tmp",
                                (const uint8_t *)"tmp", 3) &&
                drak_write_file("dk50-repl.sav",
                                (const uint8_t *)"old", 3) &&
                drak_replace_utf8("dk50-repl.tmp", "dk50-repl.sav") &&
                read_exact_is("dk50-repl.sav", "tmp"),
                "stage50: replace_utf8");
    (void)drak_remove_utf8("dk50-repl.sav");
    /* UTF-8 directory + file, case-variant read. */
    (void)drak_mkdir_utf8(dir);
    snprintf(path, sizeof(path), "%s/Perso.Sav", dir);
    check_alloc(drak_write_file(path, (const uint8_t *)"utf8", 4),
                "stage50: utf8 dir write");
    snprintf(path, sizeof(path), "%s/PERSO.SAV", dir);
    check_alloc(read_via_is(path, "utf8"),
                "stage50: utf8 dir case-variant read");
    snprintf(path, sizeof(path), "%s/Perso.Sav", dir);
    (void)drak_remove_utf8(path);
    (void)drak_remove_utf8(dir);
    /* Long path (>260 chars): nested dirs, write + read. */
    {
        static char long_path[DRAK_PATH_MAX];
        int i;
        strcpy(long_path, "dk50-long");
        (void)drak_mkdir_utf8(long_path);
        for (i = 0; i < 14; i++) {
            strcat(long_path, "/0123456789abcdefghij");
            (void)drak_mkdir_utf8(long_path);
        }
        strcat(long_path, "/PERSO.SAV");
        check_alloc(strlen(long_path) > 260,
                    "stage50: long path only %llu chars",
                    (unsigned long long)strlen(long_path));
        check_alloc(drak_write_file(long_path,
                                    (const uint8_t *)"long", 4) &&
                    read_exact_is(long_path, "long"),
                    "stage50: long path write/read");
        (void)drak_remove_utf8(long_path);
        for (i = 0; i < 14; i++) {
            char *slash = strrchr(long_path, '/');
            if (slash)
                *slash = '\0';
            (void)drak_remove_utf8(long_path);
        }
        (void)drak_remove_utf8("dk50-long");
    }
    env = drak_getenv_utf8("PATH");
    check_alloc(env != NULL && env[0] != '\0',
                "stage50: getenv utf8 PATH");
    free(env);
    printf("PASS stage50: atomic/utf8/long paths\n");
}

static void check_alloc_failures(const char *game_dir) {
    check_alloc_streams();
    check_alloc_zero_and_null();
    check_alloc_overflow_corrupt();
    check_alloc_disk(game_dir);
    check_alloc_files();
    check_alloc_assets(game_dir);
    check_case_resolution(game_dir);
    check_stage50_files();
    /* Never leave a hook armed for other checks. */
    bpe_fail_alloc_for_test(0, 0);
    drak_read_file_fail_alloc_for_test(0, 0);
    printf("alloc: %d check(s)\n", g_alloc_checks);
}


int main(int argc, char **argv) {
    if (argc > 3) {
        fprintf(stderr, "usage: %s [game_dir] [unpacked_dir]\n", argv[0]);
        return 2;
    }
    const char *game_dir =
        argc > 1 ? argv[1] : DRAKKHEN_DEFAULT_GAME_DIR;
    const char *unpacked_dir =
        argc > 2 ? argv[2] : DRAKKHEN_DEFAULT_UNPACKED_DIR;

    printf("BPE decoder test\n");
    printf("  game dir:     %s\n", game_dir);
    printf("  unpacked dir: %s\n", unpacked_dir);

    check_container_chunk(game_dir, unpacked_dir,
                          "DRAKM.CC1", 0, "DRAKM.00.bin");
    check_container_chunk(game_dir, unpacked_dir,
                          "DRAKM.CC1", 1, "DRAKM.01.bin");
    check_container_chunk(game_dir, unpacked_dir,
                          "DRAKTJ.CC1", 0, "DRAKTJ.00.bin");
    check_container_chunk(game_dir, unpacked_dir,
                          "DRAKTJ.CC1", 1, "DRAKTJ.01.bin");
    check_container_chunk(game_dir, unpacked_dir,
                          "DRDRIVER.6C1", 0, "DRDRIVER.00.bin");
    check_bare_chunk(game_dir, "RESI_VGA.6C0", 40256);
    check_bomb();
    check_alloc_failures(game_dir);

    printf("%s: %d failure(s)\n",
           g_failures == 0 ? "ALL TESTS PASSED" : "TESTS FAILED",
           g_failures);
    return g_failures == 0 ? 0 : 1;
}
