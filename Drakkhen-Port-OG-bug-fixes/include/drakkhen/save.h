/*
 * save.h — PERSO.SAV (and OBJET.SAV / ACTIV.SAV) file formats.
 *
 * PERSO.SAV is 1994 bytes (0x7CA).  The first 0x7C8 bytes are obfuscated
 * by XORing byte i with (i & 0xFF); a u16 checksum sits at +0x7C8.  The
 * checksum is the plain sum of the ENCODED bytes [0, 0x7C8), mod 2^16 —
 * verified against the user's save (stored 0xCD38 == sum of encoded
 * bytes; the decoded bytes sum to 0x2104).
 *
 * Stock loader behaviour worth knowing: the loader reads the checksum
 * word into a local and then never uses it — a corrupt checksum does
 * NOT stop a stock load.  The port's dk_save_verify() is therefore a
 * diagnostic, not a gate: warn on mismatch, load anyway.
 *
 * The save is marshalled through a heap buffer (save_marshal_bufptr,
 * DS:53F4) by save_loader (13ad:09c7) and the writer at 13ad:06xx, in
 * this order: byte 0, byte 1, current_char_index (2), party (0x668),
 * save globals (0x50 -> DS:02DC), member counters (0x40 -> DS:700C),
 * quest counters (0xCC -> DS:6F38), checksum (2).
 */

#ifndef DRAKKHEN_SAVE_H
#define DRAKKHEN_SAVE_H

#include <stddef.h>

#include "drakkhen/types.h"
#include "drakkhen/records.h"
#include "drakkhen/world.h"

#define DK_PERSO_SIZE      0x7CAu /* 1994 bytes */
#define DK_PERSO_CODED_LEN 0x7C8u /* XOR-obfuscated region */
#define DK_PERSO_CHECKSUM_OFF 0x7C8u
#define DK_PERSO_PARTY_OFF    0x004u
#define DK_PERSO_GLOBALS_OFF  0x66Cu
#define DK_PERSO_MEMBER_CTR_OFF 0x6BCu
#define DK_PERSO_QUEST_CTR_OFF  0x6FCu

#define DK_MEMBER_CTR_SIZE 0x40u /* DS:700C, [4 members][16] */
#define DK_QUEST_CTR_COUNT 51u   /* DS:6F38, 51 entries x 4 bytes */
#define DK_QUEST_CTR_SIZE  0xCCu

/* ------------------------------------------------------------------ */
/* dk_quest_counter_t — one DS:6F38 quest-progress entry (4 bytes).    */
/* Only byte 0 is ever nonzero in a real save (values 1..4); the       */
/* counters are INCREMENTED as the party advances, so they are         */
/* progress step counters, not booleans.  Non-zero entries come in     */
/* consecutive clusters (one cluster per location, one counter per     */
/* NPC/topic within it).  The counter-index -> quest-step mapping is   */
/* NOT established.                                                    */
/* ------------------------------------------------------------------ */

DK_PACKED_BEGIN
typedef struct DK_PACKED {
    u8 count;       /* +0: progress count (observed 0..4) */
    u8 reserved[3]; /* +1..+3: always 0 in real saves */
} dk_quest_counter_t;
DK_PACKED_END

DK_STATIC_ASSERT(sizeof(dk_quest_counter_t) == 4, "quest counter is 4B");
DK_STATIC_ASSERT(_Alignof(dk_quest_counter_t) == 1, "packed quest alignment");
DK_STATIC_ASSERT(offsetof(dk_quest_counter_t, count) == 0, "quest count");

/* ------------------------------------------------------------------ */
/* dk_perso_save_t — the whole decoded PERSO.SAV, 1994 bytes.          */
/* After dk_save_decode(), memcpy the image into a local of this type  */
/* before field access (Stage 2w: no packed-struct overlay on a        */
/* malloc'd/stack byte buffer).  The checksum field holds the stored   */
/* checksum word (it is not part of the XOR region, never decoded).    */
/* ------------------------------------------------------------------ */

DK_PACKED_BEGIN
typedef struct DK_PACKED {
    u8  flags_byte0;   /* +0x000: flags.  The writer sources this byte
                              from the last-scancode variable (per the
                              decompilation — possibly a quirk, or a
                              mislabelled variable); the loader reads
                              it and discards it.  Observed 0. */
    u8  zone_flags;    /* +0x001: zone flags.  Low nibble -> zone_sub
                              (DS:67A0); bit 0x10 is tested by the
                              loader.  Observed 0x10. */
    u16 current_char_index; /* +0x002: -> DS:6CF0 */
    dk_char_record_t party[DK_PARTY_SIZE]; /* +0x004: -> DS:5A2E */
    dk_save_globals_t globals; /* +0x66C: -> DS:02DC */
    u8  member_counters[DK_PARTY_SIZE][16]; /* +0x6BC: -> DS:700C,
                              indexed [member][0..15]; all zero in the
                              user's save */
    dk_quest_counter_t quest_counters[DK_QUEST_CTR_COUNT]; /* +0x6FC */
    u16 checksum;      /* +0x7C8: stored checksum (sum of the ENCODED
                              bytes [0, 0x7C8)); NOT XOR-coded */
} dk_perso_save_t;
DK_PACKED_END

DK_STATIC_ASSERT(sizeof(dk_perso_save_t) == DK_PERSO_SIZE,
                 "PERSO.SAV must be 1994 bytes");
DK_STATIC_ASSERT(_Alignof(dk_perso_save_t) == 1,
                 "packed perso save alignment");
DK_STATIC_ASSERT(offsetof(dk_perso_save_t, flags_byte0) == 0x000, "save byte0");
DK_STATIC_ASSERT(offsetof(dk_perso_save_t, zone_flags) == 0x001, "save byte1");
DK_STATIC_ASSERT(offsetof(dk_perso_save_t, current_char_index) == 0x002, "save curchar");
DK_STATIC_ASSERT(offsetof(dk_perso_save_t, party) == DK_PERSO_PARTY_OFF, "save party");
DK_STATIC_ASSERT(offsetof(dk_perso_save_t, globals) == DK_PERSO_GLOBALS_OFF, "save globals");
DK_STATIC_ASSERT(offsetof(dk_perso_save_t, member_counters) == DK_PERSO_MEMBER_CTR_OFF, "save memberctr");
DK_STATIC_ASSERT(offsetof(dk_perso_save_t, quest_counters) == DK_PERSO_QUEST_CTR_OFF, "save questctr");
DK_STATIC_ASSERT(offsetof(dk_perso_save_t, checksum) == DK_PERSO_CHECKSUM_OFF, "save checksum");

/* ------------------------------------------------------------------ */
/* Codec.  Implemented as static inline here (no .c file) so the       */
/* headers are self-contained; the port's save/load module can call    */
/* these directly or move them into a .c file later.                   */
/*                                                                     */
/* The XOR is self-inverse: decoding and encoding are the same         */
/* operation (byte i ^= i & 0xFF, i < 0x7C8).  The checksum is         */
/* computed over the ENCODED bytes, exactly as the stock writer does:  */
/*   for (i = 0; i < 0x7C8; i++) { buf[i] ^= i; sum += buf[i]; }       */
/* ------------------------------------------------------------------ */

/* Sum of bytes [0, len), mod 2^16 — the PERSO.SAV checksum. */
static inline u16 dk_save_checksum(const u8 *buf, size_t len)
{
    u32 sum = 0;
    size_t i;
    for (i = 0; i < len; i++)
        sum += buf[i];
    return (u16)(sum & 0xFFFFu);
}

/* XOR-decode (or encode — the operation is its own inverse) the first
 * DK_PERSO_CODED_LEN bytes of buf in place.  The checksum word at
 * +0x7C8 is left untouched.  buf must hold at least DK_PERSO_SIZE. */
static inline void dk_save_xor_codec(u8 *buf)
{
    size_t i;
    for (i = 0; i < DK_PERSO_CODED_LEN; i++)
        buf[i] ^= (u8)(i & 0xFFu);
}

/* Decode a raw file image in place (XOR only; checksum untouched). */
static inline void dk_save_decode(u8 *buf)
{
    dk_save_xor_codec(buf);
}

/* Encode a decoded image in place: XOR the body, then compute the
 * checksum over the encoded bytes and store it at +0x7C8. */
static inline void dk_save_encode(u8 *buf)
{
    u16 sum;
    dk_save_xor_codec(buf);
    sum = dk_save_checksum(buf, DK_PERSO_CODED_LEN);
    buf[DK_PERSO_CHECKSUM_OFF] = (u8)(sum & 0xFFu);
    buf[DK_PERSO_CHECKSUM_OFF + 1] = (u8)((sum >> 8) & 0xFFu);
}

/* Verify a raw (still encoded) file image: does the stored checksum
 * match the sum of the encoded bytes?  Returns nonzero on match.
 * The stock loader does not enforce this; use as a diagnostic. */
static inline int dk_save_verify(const u8 *raw)
{
    u16 stored = (u16)(raw[DK_PERSO_CHECKSUM_OFF] |
                       ((u16)raw[DK_PERSO_CHECKSUM_OFF + 1] << 8));
    return dk_save_checksum(raw, DK_PERSO_CODED_LEN) == stored;
}

/* ------------------------------------------------------------------ */
/* OBJET.SAV — 210-byte world-object pickup state.  u32 header, NOT    */
/* XOR-coded, NOT inventory.  (Filename table entries 8 = objet.sav,  */
/* 23 = objet.6sr.)  Only the size and the u32 header are documented;  */
/* the rest is opaque payload.                                         */
/* ------------------------------------------------------------------ */

#define DK_OBJET_SIZE 210u

DK_PACKED_BEGIN
typedef struct DK_PACKED {
    u32 header;      /* +0x00: u32 header */
    u8  payload[206];/* +0x04: pickup state (opaque) */
} dk_objet_save_t;
DK_PACKED_END

DK_STATIC_ASSERT(sizeof(dk_objet_save_t) == DK_OBJET_SIZE, "OBJET.SAV is 210B");
DK_STATIC_ASSERT(_Alignof(dk_objet_save_t) == 1, "packed objet alignment");
DK_STATIC_ASSERT(offsetof(dk_objet_save_t, header) == 0, "objet header");

/* ------------------------------------------------------------------ */
/* ACTIV.SAV — 360 activity flag bytes, NOT XOR-coded.  (Filename      */
/* table entries 7 = activ.sav, 24 = activ.6sr.)                       */
/* ------------------------------------------------------------------ */

#define DK_ACTIV_SIZE 360u

DK_PACKED_BEGIN
typedef struct DK_PACKED {
    u8 flags[DK_ACTIV_SIZE];
} dk_activ_save_t;
DK_PACKED_END

DK_STATIC_ASSERT(sizeof(dk_activ_save_t) == DK_ACTIV_SIZE, "ACTIV.SAV is 360B");
DK_STATIC_ASSERT(_Alignof(dk_activ_save_t) == 1, "packed activ alignment");

#endif /* DRAKKHEN_SAVE_H */
