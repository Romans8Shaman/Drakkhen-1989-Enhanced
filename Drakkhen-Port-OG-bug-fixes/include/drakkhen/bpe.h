/* bpe.h -- Drakkhen (Infogrames, 1989/1990, DOS) container + BPE decoder.
 *
 * C port of tools/drakkhen_bpe.py (written from scratch for this project,
 * from the formats documented in the DrakkhenPC-QOL NOTES.md and from the
 * BPE decoder disassembled out of the game's own launcher, DRAKKHEN.COM).
 *
 * Formats
 * -------
 * .C1 container:
 *     u16be nchunks
 *     nchunks * u32be chunk offsets (relative to the end of the offset table)
 *     each chunk: u32be packed size, u32be unpacked size, then BPE blocks
 *     (packed size counts only the BPE blocks, not the 8-byte size header)
 *
 * .C0 file: a bare BPE chunk -- [u32be packed][u32be unpacked][BPE blocks],
 *     no container header.
 *
 * BPE block:
 *     u8  npairs   number of pairs in this block's table (0 = raw copy)
 *     u8  more     nonzero = another block follows this one
 *     u16le len    number of COMPRESSED input bytes in this block
 *                  (for a raw block: number of bytes copied literally)
 *     then three tables of npairs bytes each, in file order:
 *         code[]   the code byte of each pair (1-based pair index)
 *         left[]   the left byte of each pair
 *         right[]  the right byte of each pair
 *     then `len` bytes of compressed data.
 *
 * Expansion semantics (the subtle part -- from the DRAKKHEN.COM decoder):
 *     Codes may be REUSED: the same code byte can appear in several pairs.
 *     index[byte] = the LATEST pair index using that byte as its code
 *                   (0 = the byte is a literal).
 *     next[i]     = the previous pair index with the same code as pair i
 *                   (0 = none), forming a newest-to-oldest chain.
 *     A top-level input byte expands through its latest pair definition.
 *     But a byte referenced INSIDE pair P expands only through a definition
 *     with index SMALLER than P: the decoder walks the duplicate chain from
 *     newest to oldest and takes the first definition older than P; if there
 *     is none, the byte is emitted as a literal. Because every nested
 *     expansion strictly decreases the pair index, expansion always
 *     terminates -- there are no cycles. A naive last-wins decoder builds
 *     cycles and hangs; this implementation performs the scoped chain-walk
 *     exactly as the original decoder does.
 *
 * All decode functions return a malloc'd buffer the caller must free(),
 * or NULL on error (see bpe_error() for a human-readable reason).
 * The buffer is exactly *out_len bytes long when out_len is given.
 * A successful zero-length decode returns a non-NULL buffer, so NULL
 * always means failure; on failure *out_len / *out_blocks are left
 * untouched. NULL input buffers/paths fail cleanly.
 */

#ifndef DRAKKHEN_BPE_H
#define DRAKKHEN_BPE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Human-readable reason for the most recent failure (never NULL). */
const char *bpe_error(void);

/* Decode one BPE stream (one chunk's worth of blocks) from `packed`
 * (`packed_len` bytes). The decoded output must be exactly `expected_len`
 * bytes or decoding fails. On success returns the decoded buffer and, if
 * `out_blocks` is non-NULL, stores the number of blocks decoded there. */
uint8_t *bpe_decode(const uint8_t *packed, size_t packed_len,
                    size_t expected_len, int *out_blocks);

/* Decode one bare .C0 chunk: `file` is the whole file in memory.
 * The file must be exactly 8 + packed bytes; truncated files and
 * files with trailing bytes after the packed stream are rejected
 * (Stage 2o integration -- every shipped .C0 is exact-size). */
uint8_t *bpe_decode_bare(const uint8_t *file, size_t file_len,
                         size_t *out_len, int *out_blocks);

/* .C1 container helpers: `file` is the whole container in memory. */
int bpe_container_chunk_count(const uint8_t *file, size_t file_len);
uint8_t *bpe_container_decode_chunk(const uint8_t *file, size_t file_len,
                                    int index, size_t *out_len,
                                    int *out_blocks);

/* Convenience: read a file from disk and decode it.
 * bpe_load_container_chunk loads a .C1 container and decodes chunk `index`.
 * bpe_load_bare_chunk loads a bare .C0 file and decodes it. */
uint8_t *bpe_load_container_chunk(const char *path, int index,
                                  size_t *out_len, int *out_blocks);
uint8_t *bpe_load_bare_chunk(const char *path, size_t *out_len,
                             int *out_blocks);

/* Test-only allocation fault injection (Stage 2o): after `skip`
 * further allocations in this module succeed, the next `count`
 * allocations (the decode buffer's realloc growth and the
 * whole-file read's malloc) fail as if malloc/realloc returned
 * NULL -- a failed realloc leaves the old block untouched, exactly
 * like the real thing. Only allocation attempts consume the
 * counters; missing/corrupt inputs that fail before allocating
 * leave them armed. Production code never calls this; a count
 * <= 0 disarms it. */
void bpe_fail_alloc_for_test(int skip, int count);

#ifdef __cplusplus
}
#endif

#endif /* DRAKKHEN_BPE_H */
