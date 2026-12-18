/*
 * types.h — fixed-width types, portable packing, static-assert helpers.
 *
 * Drakkhen decompilation project (project — the game this
 * describes is a commercial title; nothing in this tree redistributes its
 * code or assets, and the port reads the user's own game files).
 *
 * The original game is a 16-bit Turbo C 2.0 large-model DOS program.  All
 * multi-byte values in its files and in-memory records are LITTLE-ENDIAN,
 * and its structs have NO padding (Turbo C packs byte-aligned fields with
 * no inserted padding for these layouts).  Every struct in this tree is
 * therefore declared packed, and every one carries _Static_asserts on its
 * size and on the offset of every documented field, so a compiler that
 * lays a struct out differently fails the build instead of silently
 * corrupting a save file.
 *
 * Host assumptions (checked at compile time where possible):
 *   - little-endian host (x86, x86-64, ARM LE — i.e. every target that
 *     matters for this port).  Struct overlays of save data depend on it.
 *   - 8-bit bytes, two's-complement ints (universal on the targets).
 *   - C11 or later.
 */

#ifndef DRAKKHEN_TYPES_H
#define DRAKKHEN_TYPES_H

#include <stddef.h>
#include <stdint.h>
#include <string.h> /* memcpy, for the unaligned accessors below */

/* ------------------------------------------------------------------ */
/* Fixed-width integer aliases (the original code thought in bytes,    */
/* words and dwords; these names keep the headers readable).           */
/* ------------------------------------------------------------------ */

typedef uint8_t  u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef int8_t   i8;
typedef int16_t  i16;
typedef int32_t  i32;

/* ------------------------------------------------------------------ */
/* Portable packing.                                                   */
/*                                                                     */
/* MSVC has no __attribute__((packed)); GCC/Clang have no                */
/* __pragma(pack).  The pair below covers both: wrap each packed        */
/* struct in DK_PACKED_BEGIN / DK_PACKED_END and tag the struct with    */
/* DK_PACKED.  On MSVC the pragmas do the work; on GCC/Clang the        */
/* attribute does.                                                     */
/*                                                                     */
/*   DK_PACKED_BEGIN                                                   */
/*   typedef struct DK_PACKED { ... } dk_foo_t;                        */
/*   DK_PACKED_END                                                     */
/* ------------------------------------------------------------------ */

#if defined(_MSC_VER)
#  define DK_PACKED_BEGIN __pragma(pack(push, 1))
#  define DK_PACKED_END   __pragma(pack(pop))
#  define DK_PACKED        /* packing comes from the pragma */
#elif defined(__GNUC__) || defined(__clang__)
#  define DK_PACKED_BEGIN /* nothing */
#  define DK_PACKED_END   /* nothing */
#  define DK_PACKED __attribute__((packed))
#else
#  error "drakkhen: no packing support known for this compiler"
#endif

/* ------------------------------------------------------------------ */
/* Static-assert helper.  Every struct in this tree asserts its size   */
/* and the offset of every documented field.                           */
/* ------------------------------------------------------------------ */

#define DK_STATIC_ASSERT(cond, msg) _Static_assert((cond), msg)

/* ------------------------------------------------------------------ */
/* Endianness: the file formats are little-endian.  Refuse to build    */
/* on a big-endian host rather than silently byte-swapping saves.      */
/* ------------------------------------------------------------------ */

#if defined(__BYTE_ORDER__) && defined(__ORDER_LITTLE_ENDIAN__)
#  if __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#    error "drakkhen: this port requires a little-endian host"
#  endif
#elif defined(_MSC_VER)
/* MSVC targets (x86, x86-64, ARM/ARM64 Windows) are little-endian. */
#elif defined(__x86_64__) || defined(__i386__) || defined(__aarch64__) || \
      defined(__arm__)
/* Known little-endian architectures; nothing to check. */
#else
#  warning "drakkhen: cannot prove a little-endian host; struct overlays assume LE"
#endif

/* ------------------------------------------------------------------ */
/* dk_farptr_t — a 16-bit far pointer as the original stored it:       */
/* offset word first, segment word second (4 bytes, little-endian).    */
/* Used for the spell-name pointers, the filename tables, the message  */
/* tables and the effect-handler table.  These values are only         */
/* meaningful against the original DOS binary (segment 0x1FD4 is       */
/* DGROUP, 0x070E is the spell-effect code segment); the port keeps    */
/* them for byte-faithful table data and resolves names through the    */
/* plain-C string tables in text.h instead of dereferencing them.      */
/* ------------------------------------------------------------------ */

DK_PACKED_BEGIN
typedef struct DK_PACKED {
    u16 offset;   /* +0 */
    u16 segment;  /* +2 */
} dk_farptr_t;
DK_PACKED_END

DK_STATIC_ASSERT(sizeof(dk_farptr_t) == 4, "dk_farptr_t must be 4 bytes");
DK_STATIC_ASSERT(_Alignof(dk_farptr_t) == 1, "packed farptr alignment");
DK_STATIC_ASSERT(offsetof(dk_farptr_t, offset) == 0, "farptr offset");
DK_STATIC_ASSERT(offsetof(dk_farptr_t, segment) == 2, "farptr segment");

/* DGROUP segment of the VGA engine (DRAKM.CC1 chunk 1). */
#define DK_DGROUP_SEG 0x1FD4u

/* ------------------------------------------------------------------ */
/* Alignment / strict-aliasing helpers (Stage 2v cast-align audit).   */
/*                                                                     */
/* The packed structs above have alignment 1, and much of the port    */
/* overlays byte buffers (DGROUP, decoded files, heap blobs) whose     */
/* word tables sit at offsets read from the game data.  Casting such  */
/* a byte pointer to u16/i16/u32 * is undefined behaviour when the    */
/* address is not suitably aligned, and dereferencing it also breaks  */
/* strict aliasing against the byte view -- both are exactly the      */
/* assumptions clang/MSVC optimisers are entitled to exploit, even    */
/* though x86-64/ARM64 hardware tolerates the access.  The accessors  */
/* below are the sanctioned replacement: memcpy loads/stores are      */
/* defined at any alignment, alias nothing, and every current         */
/* compiler folds them into a plain (possibly unaligned) load/store.  */
/* Use them for any word/dword access through a byte pointer whose    */
/* alignment is not proven by the type system.                        */
/* ------------------------------------------------------------------ */

static inline u16 dk_load_u16(const void *p)
{
    u16 v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static inline i16 dk_load_i16(const void *p)
{
    i16 v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static inline u32 dk_load_u32(const void *p)
{
    u32 v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static inline void dk_store_u16(void *p, u16 v)
{
    memcpy(p, &v, sizeof(v));
}

static inline void dk_store_i16(void *p, i16 v)
{
    memcpy(p, &v, sizeof(v));
}

static inline void dk_store_u32(void *p, u32 v)
{
    memcpy(p, &v, sizeof(v));
}

/* A far pointer read out of a byte table (message/filename tables
 * reached through a DGROUP far pointer): the sanctioned replacement
 * for casting the table base to dk_farptr_t * and indexing it
 * (Stage 2w aliasing audit).  Same 4 bytes, no struct overlay. */
static inline dk_farptr_t dk_load_farptr(const void *p)
{
    dk_farptr_t fp;
    const u8 *b = (const u8 *)p;
    fp.offset = dk_load_u16(b);
    fp.segment = dk_load_u16(b + 2);
    return fp;
}

/* ------------------------------------------------------------------ */
/* Accepted aliasing patterns (Stage 2w residual audit, reduced      */
/* further in Stages 2x/2y; final classification Stage 2z).           */
/*                                                                     */
/* Stage 2x removed the remaining overlays whose storage had a       */
/* known declared type or a cheap copy-out: the record mover at      */
/* +0x24 is now a union member of dk_char_record_t (like the         */
/* spell-effect slot), the ten hidden spell records at DS:0x0A14     */
/* are declared dk_spell_record_t spell_table_hidden[10] instead     */
/* of a byte array indexed past spell_table, and the scripts         */
/* catalog lookup memcpy's the 6 item bytes into a local dk_item_t    */
/* instead of returning a cast pointer into DGROUP (past the         */
/* catalog those bytes are filename strings).  Production casts to   */
/* dk_eng_mover_t *, dk_spell_record_t * and dk_item_t * are now 0.  */
/* Stage 2y routed the char-record resolutions through the typed     */
/* accessors in engine_state.h (dk_eng_char_record / _at / _at_c /   */
/* _c, plus the runtime-segment _rt form for the screens resolver):  */
/* an offset that is exactly a party_records/monster_records         */
/* element start -- the values the engine installs into              */
/* current_char_ptr, xp_credit_target, unk_59bc, unk_5994,           */
/* dispel_target_ptr, and the zone 0..3 flat party lookups --        */
/* returns the declared subobject itself (same address,              */
/* write-through, re-entrant visibility unchanged; no                */
/* copy-in/copy-out).  All 13 scattered explicit casts and 8         */
/* implicit void* conversions are gone; the only char-record        */
/* overlay casts left in production are the four bounded fallbacks   */
/* inside those accessors (_at, _at_c, _rt, _c), reached only for    */
/* corrupt/other DGROUP offsets, the deliberate idx 4..7 flat        */
/* addressing, the _rt stack-alias-inclusive bound, or a             */
/* blob/VGA-resolved pointer.  Stage 2z re-audited the whole         */
/* production tree (113 files): 18 packed types (alignment 1, now    */
/* _Alignof-asserted, except dk_engine_state_t at 16), 3 unions,     */
/* no other cast to a packed struct type, no implicit void* ->       */
/* packed conversion, no word-pointer cast, no restrict, no          */
/* bitfields.  Four packed types (dk_objet_save_t,                   */
/* dk_activ_save_t, dk_xt_entry_header_t, dk_rune_metric_t) are      */
/* documentation-only: defined and asserted, never instantiated.    */
/* The other formal residue is declared packed-array subscripts      */
/* whose index is producer-bounded but not locally proven (party/    */
/* monster records, effects, items): defined in range, and only a    */
/* corrupt index -- which the original's flat 16-bit addressing      */
/* would have wrapped into DGROUP -- makes them out-of-bounds        */
/* subscripts here.  Clamping or rerouting those through the         */
/* accessors would change corrupt-state behaviour (NULL or a         */
/* different record where the original read flat bytes), so they      */
/* are classified and left, not silently "fixed".                    */
/*                                                                     */
/* What remains after Stages 2v/2w/2x/2y/2z, and why it is accepted    */
/* rather than claimed eliminated:                                   */
/*                                                                     */
/* 1. Packed-struct member access through a struct pointer derived   */
/*    from a byte buffer (DGROUP offsets, blob bases, and the        */
/*    char-record far-pointer resolutions: current_char_ptr,         */
/*    xp_credit_target, unk_59bc, unk_5994, dispel_target_ptr).      */
/*    When those far pointers hold the values the engine installs    */
/*    (party_records/monster_records elements) the pointer denotes   */
/*    a declared dk_char_record_t subobject and the access is        */
/*    defined; the formal residue is a corrupt/other DGROUP offset   */
/*    resolving to storage declared as something else, plus the      */
/*    flat 0x5A2E + idx*0x19A addressing (idx 4..7 deliberately      */
/*    lands past party_records, screens 11dc:0bd5) and the            */
/*    0x5A2E + zone*0x19A party lookups in combat_monsters.          */
/*    Alignment: the packed type has alignment 1 on GCC/Clang        */
/*    (__attribute__((packed))) and MSVC (__pragma pack(1)), so     */
/*    the compiler generates unaligned-safe member accesses;         */
/*    -Wcast-align=strict and -Waddress-of-packed-member are clean.  */
/*    Effective type: formally, storage with a declared type (the    */
/*    DGROUP struct, a byte array) accessed through an incompatible  */
/*    struct lvalue is UB on paper (C11 6.5p7), and malloc'd blob    */
/*    storage only acquires an effective type from stores/memcpy.    */
/*    In practice GCC/Clang/MSVC all treat a packed struct overlay   */
/*    of byte storage as the intended reinterpretation, the port     */
/*    builds at -O3 with strict aliasing ON and passes 19/19, and    */
/*    the alternative (byte APIs for every record field, or a        */
/*    copy-in/copy-out record layer that would change what           */
/*    re-entrant readers see mid-function) would rewrite the whole   */
/*    engine.  The places two incompatible NON-char types overlapped */
/*    (spell-effect flags u32 vs mover divisor/sx; record sprite/    */
/*    unk bytes vs mover words) are now union members, which C11,    */
/*    GCC, Clang and MSVC all define as representation punning.      */
/* 2. Character-type access to any object ((u8 *)st + off, raw       */
/*    record bytes): always defined (C11 6.5p7, 6.2.6.1p7) and      */
/*    aliases everything, so named-field reads after byte writes     */
/*    cannot be cached across.  This is the bulk of the tree.        */
/* 3. Same-type / signed-unsigned-corresponding overlaps (mover       */
/*    tgt_x vs effect x, both u16; i16/u16 word views via the        */
/*    memcpy accessors): defined.                                    */
/* 4. memcpy/memset into or out of a declared struct object          */
/*    (DGROUP image into dk_engine_state_t, save marshal/decode      */
/*    through a local dk_perso_save_t): defined; the representation  */
/*    of integer/char members has no trap values here.               */
/* 5. No restrict qualifier anywhere, so DGROUP accesses through     */
/*    the st parameter must be assumed to alias; the residual        */
/*    optimiser hazard needs same-function incompatible non-char     */
/*    accesses, of which the audits found none left (GCC             */
/*    -Wstrict-aliasing=1 sweep: 2 sites before Stage 2w, 0 after;   */
/*    Stage 2x re-sweep also 0).                                     */
/*                                                                     */
/* Do not "fix" any of this by casting through void *: that silences */
/* a warning and changes nothing for the optimiser.  New code: use   */
/* the memcpy accessors / dk_load_farptr for byte-table reads, copy  */
/* file images into a local struct before field access, and model    */
/* genuine dual views as union members.                              */
/* ------------------------------------------------------------------ */

/* DK_ALIGN16 -- raise a packed struct type's alignment to 16 without
 * disturbing its packed member offsets.  Only usable on a struct
 * whose size is a multiple of 16 (C requires sizeof to be a multiple
 * of the alignment so arrays stay aligned); dk_engine_state_t
 * (0x7550 bytes) qualifies.  Place it between the struct keyword /
 * DK_PACKED tag and the opening brace:
 *
 *   typedef struct DK_PACKED DK_ALIGN16 { ... } dk_foo_t;
 *
 * On MSVC the pack(1) pragma still packs the members and
 * __declspec(align(16)) sets the type alignment; on GCC/Clang the
 * aligned attribute combines with packed the same way.  This makes
 * every instance (static, stack, calloc'd -- calloc already returns
 * max_align_t storage) 16-byte aligned, so a field at an even
 * DGROUP offset is genuinely 2-byte aligned and one at a multiple
 * of 4 is 4-byte aligned, instead of merely usually aligned. */
#if defined(_MSC_VER)
#  define DK_ALIGN16 __declspec(align(16))
#elif defined(__GNUC__) || defined(__clang__)
#  define DK_ALIGN16 __attribute__((aligned(16)))
#else
#  error "drakkhen: no alignment support known for this compiler"
#endif

#endif /* DRAKKHEN_TYPES_H */
