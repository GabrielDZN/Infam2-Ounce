/* spu_edge_mesh.h (PS3_EDGE_NATIVE_JOB): the contract between the four parts of the native Edge Geometry job.
 *
 * The Edge job's loop asks for its next segment. With the switch on, native code answers in its place: it claims the segments itself
 * and emits each one from a stored description of its mesh. The store (this file) keeps, per mesh, everything of a segment that is the
 * same every frame: the decoded vertex streams (in the GPU buffer), the decoded index list (in host memory), the shader's item header
 * and the command-buffer words. What changes per frame is the pose, the instance's rest translation and the ring addresses.
 *
 * A segment whose mesh is unknown, changed or not coverable runs on the lifted path, and the store learns the mesh from what that path
 * published. A refusal is therefore always safe: the picture is the lifted path's.
 *
 * The four parts, and who implements what:
 *   LOOP      natives/spu/edge223_loop.h           claims, emits, hands segments to the lifted path, stops the job early
 *   STORE     engine/runtime/spu/spu_edge_mesh.inc every function declared below, the static area, the counters, the report
 *   RENDERER  engine/libs/video/rsx_edge_native.inc turns the two stamps back into an item and an index list
 *   CHECK     natives/spu/edge223_check.h          compares a native segment with the lifted one
 *
 * SWITCHES (read once, before any SPU thread runs)
 *   PS3_EDGE_NATIVE_JOB       0 off (default): nothing is registered, allocated or changed.
 *                             1 on.
 *                             2 check: every segment runs and is drawn by the lifted path; the native result is built beside it,
 *                               writes nothing the guest or the renderer reads, and is compared.
 *   PS3_EDGE_NATIVE_CHECK     N. Mode 1: one native segment in N goes through the lifted path and is compared (0 = none, default).
 *                             Mode 2: one segment in N is built and compared (0 or 1 = every one).
 *   PS3_EDGE_NATIVE_BATCH     records claimed with one atomic, 1..SPU_EMESH_MAX_BATCH (default SPU_EMESH_MAX_BATCH).
 *   PS3_EDGE_NATIVE_STORE_MB  the static area, 8..48 (default 32). It is taken out of the existing ring, see STATIC AREA.
 *   PS3_EDGE_NATIVE_AUDIT_KB  guest bytes the rolling full check reads per frame, 0..1024 (default 32, 0 = off).
 * The mode is refused, with one start line that names the cause, unless: PS3RECOMP_EDGE_GPUSKIN=1 without its replay test,
 * PS3_EDGE_IDX_GPU=1, PS3_EDGE_RECORD is not 0 (it switches the write stamps on), PS3_EDGE_BONES_GPU=1, HZ_POSE_LINK is not 1, and a
 * comparator is registered when the settings ask for comparisons.
 * The game's own triangle cull must be off (PS3RECOMP_MESH_TRIM=0, the default): a culled index list changes with the view. That switch
 * can move at run time, so the loop asks edge_cull_trim_off() at every job start and leaves the whole job lifted when it says no.
 *
 * THREADS
 *   SPU workers   known, acquire, current, retire, release, learn_*, compare, audit_step, count. Several run at once.
 *   Renderer      vertex_view, index_view, index_release, materialize_*, count, report. One thread.
 *   Start-up      configure, set_compare, set_materializer, reset: before any SPU thread runs, or with all of them stopped.
 *   The main program's threads call nothing here.
 * No function here blocks on another thread, except that a learner may take the store's own mutex for its allocations. known, acquire,
 * current, the views and the release calls never take a lock.
 *
 * OWNERSHIP AND LIFETIME OF AN ENTRY
 *   EMPTY -> LEARNING -> READY -> RETIRED -> LEARNING ... ; REFUSED is an entry that says "do not learn this mesh yet".
 *   LEARNING belongs to one thread, which won a compare-and-swap. A thread that loses it leaves the segment lifted (SPU_EMESH_BUSY).
 *   READY is immutable, but for the fields under "shared": anybody holding a reference may read all of it.
 *   A reference (`readers`) is held from acquire to release. The holder calls spu_emesh_mark_used while holding it.
 *   Memory of an entry (static area, index list, the entry itself) may be reused only when all of these hold:
 *     its state is RETIRED (or READY and chosen for replacement, which first makes it RETIRED), `readers` is 0, and
 *     (int32_t)(spu_egpu_gen() - last_used) >= SPU_EMESH_REUSE_FRAMES.
 *   Four frames, because the renderer may take an item two frames after the SPU wrote it, marks the entry used when it does, and its
 *   GPU work is complete two frames after that; one more frame covers the renderer's CPU fallback.
 *
 * MEMORY ORDERING
 *   Entry publication: every field, the static streams and the list are written first, then state = READY with release. Readers load
 *   state with acquire.
 *   Acquire against replacement: a reader adds itself to `readers` (seq_cst), then loads `state` (seq_cst). A replacer stores RETIRED
 *   (seq_cst), then loads `readers` (seq_cst). One of them sees the other. A reader that finds anything but READY backs out.
 *   `serial` changes with every learned entry and is never 0 or reused, so a stamp that outlived its entry is recognised.
 *   Learning against the game's writes: arm the write stamps of all static ranges first, let the lifted path read them, hash and copy
 *   the raw bytes, then query the stamps. Unchanged stamps prove that decoded data and hashes describe the same bytes.
 *   Emission: GPU item bytes, then both stamps, then a release fence, then hole words 1.., then hole word 0 with release. Word 0 was a
 *   jump to itself, on which the command reader waits. The reader pairs with that release: while the mode is not 0 it loads every
 *   command header with acquire, at both places that load one (cellGcmSys.c, gcm_rsx_process_fifo_unlocked). An acquire fence where the
 *   reader leaves the wait would not do: a hole that is filled before the reader arrives never makes it wait.
 *   Every guest write of the loop ends like a DMA PUT: with g_spu_put_hook(ea, bytes), if it is set, after the store. That call moves the
 *   write stamps and tells the command reader which block was written.
 *
 * CLAIMED RECORDS
 *   A record that was claimed is finished by the job that claimed it: nobody else can take it, and the command reader stands on its hole
 *   until it is filled.
 *   The records of a batch are finished in list order, so the guest ring holds a job's segments in the order of its records, exactly as
 *   the lifted loop leaves it. The command reader releases a segment by storing that segment's own end in the label, whatever the label
 *   held before. A segment placed behind later ones would move the label past bytes that are still to be drawn, and the next writer
 *   that waits for room could take them, stamps included.
 *   So the first record that is not emitted, for whatever reason (refused, sampled), ends the emission. It is handed over, and every
 *   record behind it waits, the ones with known meshes too. When the lifted loop asks for its next record the rest goes on in order.
 *   The lifted loop may stop after any segment it is given, so the records that wait must be protected:
 *     - guest ring room for every claimed record is reserved before the claim (budget / SPU_EMESH_SEGMENT_RING_BYTES records at most);
 *     - while a record waits behind the one handed over, the job's time limit in local store is 0. The limit is put back with the last
 *       record of the batch, handed over or emitted, and before the loop claims again or reports the end of the list;
 *     - a call that emitted the last of a batch left over from an earlier call tests the time itself before it claims again: the lifted
 *       loop had no limit to test;
 *     - if the job reaches its end with a record waiting all the same, the loop is entered again (SPU_EMESH_C_RESUMED, must stay 0).
 *
 * RECOGNISABLE SEGMENTS
 *   The renderer knows a native segment by its two stamps only: it reads 16 bytes at element 0 of attribute register 0 and of the
 *   index array. The segment's other arrays start inside the first vertex and belong to it by range. A draw that reaches into a
 *   segment without register 0 at its first vertex, or without the index array at the start of its list, would read stale ring bytes,
 *   and nothing would tell. So learn_close stores a hole only if its commands cannot do that. All of these must hold:
 *     - one index array word (0x181C), and it names the first byte of the segment's ring range, where the list starts (index_delta 0);
 *     - attribute register 0 is set once (0x1680), to the first vertex, and its format word (0x1740) switches it on (type and size not 0);
 *     - every other attribute register the hole sets starts inside the first vertex, once, with its format word in the hole as well;
 *     - every one of these formats has the item's vertex size as its stride and no divider;
 *     - one begin and one end (0x1808). All words above come before the begin, and the draw words (0x1824) lie between the two;
 *     - the draw words start at index 0, follow each other without a gap and add up to index_count;
 *     - every index of the list is below numv.
 *   Otherwise the mesh is REFUSED at once and counted (SPU_EMESH_C_LEARN_UNMARKED), and its segments stay lifted.
 *   The rules on stride, first vertex and index also keep every span of such a draw inside [ea0, ea0 + need): it cannot start in a
 *   native item and run into the segment behind it, native or lifted.
 *   The renderer does its part: when the vertex program does not read register 0, but reads one that starts inside the first vertex of
 *   register 0's array, it looks for the stamp at register 0 too. A register 0 left over from an earlier draw must not count: its
 *   stamp may be lost by now, and a lost stamp drops the draw.
 *
 * CHANGED STATIC MESHES: what is guaranteed
 *   The write tracker keeps one version per 4 KB page. Every noted write after arming moves the version: SPU DMA writes, atomic line
 *   writes, file reads, and the renderer's own transfers. Such a change is seen by the next segment that uses the mesh.
 *   Not seen: a store by the main program's own code, or by native code that does not call rsx_wt_note_write.
 *   Guards for that gap, all in spu_emesh_current unless noted:
 *     every use          the 80-byte mesh header and the 32-byte format descriptor are compared;
 *     once per frame     three 16-byte windows of every static stream (first, middle, last) are compared;
 *     rolling, by audit  every raw byte of every entry is hashed again, PS3_EDGE_NATIVE_AUDIT_KB per frame, and compared.
 *   A difference retires the entry at once, so the next use is lifted. If the page version did not move by the following frame, the
 *   change was missed by the tracker: it is counted (SPU_EMESH_C_AUDIT_MISSED), logged, its pages are distrusted and the mesh stays
 *   lifted from then on. A missed change can be drawn for at most one lap of the audit: raw store bytes / audit bytes frames.
 *
 * STATIC AREA
 *   The GPU has no memory left for a second buffer, so the area is the end of the ring's shared span:
 *     [0, 112 MB - store) ring, [112 MB - store, 112 MB) static area, [112 MB, 128 MB) the resident cache, unchanged.
 *   It exists only while the mode is not 0 and the ring is the 128 MB one in pressure mode; otherwise the mode is refused when the
 *   ring is set and the job stays lifted. The lifted path keeps the 40 MB peak for one frame and a lower floor for consecutive ones. */
#ifndef SPU_EDGE_MESH_H
#define SPU_EDGE_MESH_H
#include <stdint.h>
#include <string.h>
#include "spu_edge_gpu.h"
#include "spu_edge_bones.h"
#ifdef __cplusplus
extern "C" {
#endif

enum { SPU_EMESH_OFF = 0, SPU_EMESH_ON = 1, SPU_EMESH_CHECK = 2, SPU_EMESH_MODES };

enum {
    SPU_EMESH_SETS = 256, SPU_EMESH_WAYS = 8, SPU_EMESH_SLOTS = SPU_EMESH_SETS * SPU_EMESH_WAYS,
    SPU_EMESH_MAX_BATCH = 4,
    SPU_EMESH_SEGMENT_RING_BYTES = 0xC000,  /* a segment takes less than this; a budget below it is "no room". Less, not equal: a ring
                                             * filled to the last byte has cursor = label, which reads as an empty ring */
    SPU_EMESH_REUSE_FRAMES = 4,
    SPU_EMESH_RETRY_FRAMES = 600,           /* a REFUSED mesh is tried again after this many frames */
    SPU_EMESH_LEARN_PER_FRAME = 64,         /* meshes learned per frame at most: a new scene must not cost one long frame */
    SPU_EMESH_LEARN_STRIKES = 3,            /* passing failures (no room, stamp moved, not published) before a mesh is REFUSED. An entry
                                             * retired for a moved stamp counts as one: a mesh that shares a page with data written
                                             * every frame must not be learned every frame */
    SPU_EMESH_HOST_BYTES = 8 << 20,         /* cap for index lists and block hashes; the entry table comes on top */
    SPU_EMESH_STORE_BLOCK = 1024,           /* granularity of the static area */
    SPU_EMESH_AUDIT_BLOCK = 2048,           /* raw guest bytes behind one stored hash; the last block of a range may be shorter */
    SPU_EMESH_RECORD_BYTES = 32, SPU_EMESH_HEADER_BYTES = 80, SPU_EMESH_FORMAT_BYTES = 32,
    SPU_EMESH_STAMP_BYTES = 16,
    SPU_EMESH_HOLE_WORDS = 64,              /* the command-buffer hole, 256 bytes */
    SPU_EMESH_WRAP_WORDS = 8,               /* vertex cache commands put first when the guest ring starts over */
    SPU_EMESH_PATCHES = 12, SPU_EMESH_RANGES = 7, SPU_EMESH_POSE_PIECES = 2,
    SPU_EMESH_SENTINELS = 3 * SPU_EMESH_RANGES,
    SPU_EMESH_ITEM_BYTES = 4 * SPU_EGPU_HDR_WORDS + EDGE_BONES_DESCRIPTOR_BYTES   /* a native item before its pose bytes */
};

/* The record of a segment, 32 bytes, big-endian words */
enum {
    SPU_EMESH_REC_HOLE = 0x00, SPU_EMESH_REC_HEADER = 0x04, SPU_EMESH_REC_POSE = 0x08,
    SPU_EMESH_REC_OPTIONAL = 0x0C,          /* must be 0: the native path does not cover the optional block */
    SPU_EMESH_REC_FORMAT = 0x10, SPU_EMESH_REC_CONSTANTS = 0x14,
    SPU_EMESH_REC_VARIANT = 0x18            /* blend weight (16 bits), cull mode (8), 8 more */
};

/* Why a segment is not native, and what spu_emesh_current and the loop's own tests return. OK = 0. */
typedef enum {
    SPU_EMESH_OK = 0,
    SPU_EMESH_UNKNOWN,          /* no entry: the first sight of a mesh */
    SPU_EMESH_NOT_LEARNABLE,    /* a REFUSED entry (main-pass format 0x82, too large, repeated failures) */
    SPU_EMESH_BUSY,             /* another thread is learning or replacing it */
    SPU_EMESH_HEADER,           /* the mesh header or the format descriptor differs */
    SPU_EMESH_STAMP_MOVED,      /* a noted write touched a static range, or a page is no longer tracked */
    SPU_EMESH_SENTINEL,         /* a sentinel window differs although the stamp did not move */
    SPU_EMESH_OPTIONAL,         /* the record names the optional block, or no pose */
    SPU_EMESH_REST_EXPONENT,    /* a rest translation above EDGE_BONES_MAX_EXPONENT */
    SPU_EMESH_POSE_EXPONENT,    /* the same in the pose: known only after the copy */
    SPU_EMESH_WRAP,             /* the guest ring starts over and the hole has no room for the commands that needs */
    SPU_EMESH_NO_GPU_ROOM,      /* spu_egpu_alloc returned NULL */
    SPU_EMESH_MEMORY,           /* a guest range is not committed (spu_native_ea_ok) */
    SPU_EMESH_SAMPLED,          /* sent to the lifted path on purpose, to be compared */
    SPU_EMESH_VERDICTS
} spu_emesh_verdict;

typedef struct { uint32_t header_ea, format_ea, variant; } spu_emesh_key;

/* the key of a record in guest memory or local store */
static inline uint32_t spu_emesh_be32(const uint8_t* p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}
static inline spu_emesh_key spu_emesh_key_of(const uint8_t* record)
{
    spu_emesh_key k;
    k.header_ea = spu_emesh_be32(record + SPU_EMESH_REC_HEADER);
    k.format_ea = spu_emesh_be32(record + SPU_EMESH_REC_FORMAT);
    k.variant = spu_emesh_be32(record + SPU_EMESH_REC_VARIANT);
    return k;
}

/* A word of the hole that depends on where the segment lands. The value is written big-endian. */
typedef enum {
    SPU_EMESH_PATCH_OFFSET = 1,   /* io_start + (cursor - start) + delta: vertex arrays, index array (methods 0x1680.., 0x181C) */
    SPU_EMESH_PATCH_CURSOR,       /* cursor + delta: the value the label release writes (method 0x1D74) */
    SPU_EMESH_PATCH_LABEL         /* label_ea - 0x20000000: the label of the SPU that runs the job (method 0x1D6C); exactly one */
} spu_emesh_patch_kind;
typedef struct { uint16_t word; uint16_t kind; uint32_t delta; } spu_emesh_patch;

typedef struct { uint32_t ea, bytes; } spu_emesh_range;

enum { SPU_EMESH_EMPTY = 0, SPU_EMESH_LEARNING, SPU_EMESH_READY, SPU_EMESH_RETIRED, SPU_EMESH_REFUSED };

typedef struct spu_emesh_entry {
    /* ---- the description, immutable while READY */
    spu_emesh_key key;
    uint32_t serial;
    uint32_t slot;                              /* its index in the table, fixed */
    uint32_t item[SPU_EGPU_HDR_WORDS];          /* the shader's header. Streams at their static offsets; word 6 (palette) is 0 and set per use;
                                                 * word 13 = EDGE_BONES_DESCRIPTOR_MAGIC, word 28 = SPU_EMESH_ITEM_BYTES, word 29 = 0 */
    uint32_t fmt, numv, need;                   /* as spu_egpu_item */
    uint32_t ring_bytes;                        /* guest ring the segment takes, less than SPU_EMESH_SEGMENT_RING_BYTES */
    uint32_t vertex_delta, index_delta;         /* cursor to first vertex and to the index list, both multiples of 16. A learned entry's
                                                 * list is at 0 (RECOGNISABLE SEGMENTS) */
    uint32_t pose_offset[SPU_EMESH_POSE_PIECES], pose_bytes[SPU_EMESH_POSE_PIECES];   /* bytes from the record's pose; 48 a matrix; [1] may be 0 */
    uint32_t hole_words;                        /* up to and including the final skip */
    uint32_t hole_skip;                         /* the words the final skip jumps over; a wrap needs at least SPU_EMESH_WRAP_WORDS */
    uint32_t hole[SPU_EMESH_HOLE_WORDS];        /* in guest byte order */
    uint32_t patches;
    spu_emesh_patch patch[SPU_EMESH_PATCHES];
    uint32_t index_count;                       /* 16-bit big-endian indices */
    const uint8_t* index_bytes;                 /* host memory of the store, index_count * 2 bytes */
    uint64_t index_hash;                        /* the hash an index-list slot of the same bytes has (spu_edge_idx.inc) */
    uint64_t index_serial;                      /* SPU_EMESH_LIST_SERIAL | n: equal serial means equal bytes */
    /* ---- validity, immutable while READY; only the store reads it */
    uint8_t header[SPU_EMESH_HEADER_BYTES], format[SPU_EMESH_FORMAT_BYTES];
    uint32_t ranges;
    spu_emesh_range range[SPU_EMESH_RANGES];    /* header, format, then the raw streams */
    uint64_t stamp;                             /* the tracker's version sum over all ranges */
    uint32_t sentinels;
    struct { uint32_t ea; uint8_t bytes[16]; } sentinel[SPU_EMESH_SENTINELS];
    uint32_t blocks;
    uint64_t* block_hash;                       /* one per SPU_EMESH_AUDIT_BLOCK of each range, ranges in order */
    uint32_t store_at, store_bytes;             /* what it holds in the static area (shared streams excepted): the store's business */
    /* ---- shared, on a cache line of its own */
    _Alignas(64) uint32_t state;
    uint32_t readers;
    uint32_t last_used;                         /* spu_egpu_gen() of the last use */
    uint32_t checked;                           /* the frame + 1 whose sentinel compare passed; 0 = none */
} spu_emesh_entry;

typedef struct {
    int mode;
    uint32_t check_period, batch, store_bytes, audit_bytes;
} spu_emesh_settings;

/* ------------------------------------------------------------------ start-up */
/* Reads the switches, checks what the mode needs, prints one start line. Returns the mode in force. The loop's constructor calls it
 * once, after the Edge natives registered (their settings are what is checked). */
int spu_emesh_configure_from_env(void);
/* The same with given settings and tracker, for tests; tracker NULL = spu_egpu_record_platform_tracker(). All reads of guest memory
 * inside the store go through tracker->guest. */
int spu_emesh_configure(const spu_emesh_settings* settings, const spu_egpu_record_tracker* tracker);
const spu_emesh_settings* spu_emesh_get_settings(void);
/* 1 while native segments can be made: a mode is in force and the static area exists. Changes only when the ring is set, so a job
 * asks once, at its start, and keeps the answer. */
int spu_emesh_active(void);
/* Forgets every entry and counter. Tests, and a new ring; all SPU threads stopped. */
void spu_emesh_reset(void);
/* The static area inside the ring: byte offset and size. 0 = none. */
int spu_egpu_static_area(uint32_t* at, uint32_t* bytes);

/* ------------------------------------------------------------------ SPU workers: using a mesh */
/* 1 = a READY entry has this key. No reference, a hint for forming a batch: acquire may still fail. */
int spu_emesh_known(const spu_emesh_key* key);
/* The entry with a reference, or NULL and the reason (UNKNOWN, NOT_LEARNABLE, BUSY) in *why. */
spu_emesh_entry* spu_emesh_acquire(const spu_emesh_key* key, spu_emesh_verdict* why);
/* Whether the referenced entry still describes the guest's mesh: OK, HEADER, STAMP_MOVED or SENTINEL. Not OK = the entry was retired. */
spu_emesh_verdict spu_emesh_current(spu_emesh_entry* entry);
void spu_emesh_retire(spu_emesh_entry* entry);     /* no new reference; the caller's own stays valid until release */
void spu_emesh_release(spu_emesh_entry* entry);
/* While holding a reference, with the generation the GPU item was allocated in (or, in the renderer, the current one) */
static inline void spu_emesh_mark_used(spu_emesh_entry* entry, uint32_t gen)
{
    uint32_t seen = __atomic_load_n(&entry->last_used, __ATOMIC_RELAXED);
    while ((int32_t)(gen - seen) > 0 &&
           !__atomic_compare_exchange_n(&entry->last_used, &seen, gen, 1, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
}

/* ------------------------------------------------------------------ SPU workers: learning a mesh
 * One segment at a time per thread, in this order, all on the thread that runs the job:
 *   learn_open       the loop, just before it hands the record to the lifted path. Arms the write stamps of the mesh's static ranges and
 *                    hashes them; learn_close hashes them again and refuses the learn if they differ. While spu_emesh_learning() is
 *                    1 the edge record compares every stream byte for byte.
 *   learn_item       eg_publish_body, when the segment's GPU item was published. Never called for a segment the CPU skinned.
 *   compare          the loop, if it built a native result for this segment
 *   learn_close      the loop, when the lifted path asks for the next record or the job ends. Makes or replaces the entry, or not.
 * learn_drop replaces learn_close when the ring cursor after the segment is not known (a halted job). */
typedef struct {
    uint8_t record[SPU_EMESH_RECORD_BYTES];
    uint32_t ring_start, ring_io_start, ring_end;
    uint32_t cursor_before;                     /* the guest ring cursor the lifted path starts from, already written back */
} spu_emesh_handover;

/* What the lifted path published for a segment. Pointers belong to the caller of learn_item for the length of the call; the store
 * keeps its own copy, which learn_published returns until learn_close or learn_drop. */
typedef struct {
    spu_egpu_item item;
    uint32_t header[SPU_EGPU_HDR_WORDS];        /* the item's header with an inline palette; a stream field is 0 when the stream is absent */
    const uint8_t* stream[SPU_EGPU_HDR_WORDS];  /* by header word: 7 weights, 8 positions, 9..12 other inputs, 17..19 static outputs */
    uint32_t stream_bytes[SPU_EGPU_HDR_WORDS];
    const uint8_t* palette;                     /* as the lifted code left it: 48 bytes a matrix */
    uint32_t matrices;
} spu_emesh_published;

void spu_emesh_learn_open(const spu_emesh_handover* handover);
void spu_emesh_learn_item(const spu_emesh_published* published);
const spu_emesh_published* spu_emesh_learn_published(void);   /* NULL = the lifted path published nothing */
int spu_emesh_learn_close(uint32_t cursor_after);             /* 1 = an entry was made or replaced */
void spu_emesh_learn_drop(void);
/* 1 while learn_open is waiting for its item on this thread: a cheap test for eg_publish_body */
int spu_emesh_learning(void);

/* ------------------------------------------------------------------ SPU workers: comparing */
enum {
    SPU_EMESH_DIFF_HEADER = 1u << 0, SPU_EMESH_DIFF_PALETTE = 1u << 1, SPU_EMESH_DIFF_VERTICES = 1u << 2, SPU_EMESH_DIFF_INDEX = 1u << 3,
    SPU_EMESH_DIFF_HOLE = 1u << 4, SPU_EMESH_DIFF_CURSOR = 1u << 5,
    SPU_EMESH_DIFF_KINDS = 6,
    SPU_EMESH_DIFF_NOT_PUBLISHED = 1u << 6      /* nothing to compare with: counted apart, not a difference */
};
/* A native result that was built and not delivered: the item is in the GPU ring, the hole here, no stamp and no guest byte written. */
typedef struct {
    spu_emesh_entry* entry;                     /* referenced by the loop until compare has returned */
    uint8_t record[SPU_EMESH_RECORD_BYTES];
    uint32_t item_word, generation;
    uint32_t hole_words;
    uint32_t hole[SPU_EMESH_HOLE_WORDS];        /* guest byte order, patched, wrap commands included */
    uint32_t wrapped;
    uint32_t cursor_before, cursor_after;       /* cursor_after: what the native path would have written back */
    uint32_t vertex_ea, index_ea;
} spu_emesh_dry;
/* Bits of SPU_EMESH_DIFF_*. `cursor_lifted` is the cursor the lifted path wrote back. Must not change either argument. */
typedef uint32_t (*spu_emesh_compare_fn)(const spu_emesh_dry* native, const spu_emesh_published* lifted, uint32_t cursor_lifted);
void spu_emesh_set_compare(spu_emesh_compare_fn compare);
/* Runs the comparator, counts, logs the first few differences and, on a difference, retires the entry and refuses the mesh for good. */
uint32_t spu_emesh_compare(const spu_emesh_dry* native, uint32_t cursor_lifted);

/* ------------------------------------------------------------------ SPU workers: the rolling check
 * Called at every job start. The first caller of a frame hashes up to audit_bytes of raw guest bytes, the others return at once. */
void spu_emesh_audit_step(void);

/* ------------------------------------------------------------------ the two stamps
 * Four host-order words at the first vertex and at the start of the index list, in place of the data. A reader must see the magic and
 * the check. The generation in the vertex stamp is 16 bits, and the check is over all 32. */
#define SPU_EMESH_VERTEX_MAGIC 0x31564E45u      /* 'ENV1' */
#define SPU_EMESH_INDEX_MAGIC 0x31494E45u       /* 'ENI1' */
#define SPU_EMESH_ITEM_SEQ (1ull << 63)         /* set in spu_egpu_item.seq of a native item; the item table never sets it */
#define SPU_EMESH_LIST_SERIAL (1ull << 63)      /* set in the serial of a native list; the index store never sets it */
typedef struct { uint32_t w[4]; } spu_emesh_stamp;

static inline uint32_t spu_emesh_mix(uint32_t h, uint32_t v)
{
    h = (h ^ v) * 0x9E3779B1u;
    return h ^ h >> 15;
}
static inline uint32_t spu_emesh_check(uint32_t magic, uint32_t ea, uint32_t a, uint32_t b, uint32_t serial)
{
    return spu_emesh_mix(spu_emesh_mix(spu_emesh_mix(spu_emesh_mix(magic, ea), a), b), serial);
}
static inline spu_emesh_stamp spu_emesh_vertex_stamp(uint32_t ea0, uint32_t item_word, uint32_t gen, uint32_t slot, uint32_t serial)
{
    spu_emesh_stamp s;
    s.w[0] = SPU_EMESH_VERTEX_MAGIC;
    s.w[1] = item_word;
    s.w[2] = slot << 16 | (gen & 0xFFFFu);
    s.w[3] = spu_emesh_check(SPU_EMESH_VERTEX_MAGIC, ea0, item_word, gen, serial ^ slot << 16);
    return s;
}
static inline spu_emesh_stamp spu_emesh_index_stamp(uint32_t ea, uint32_t slot, uint32_t count, uint32_t serial)
{
    spu_emesh_stamp s;
    s.w[0] = SPU_EMESH_INDEX_MAGIC;
    s.w[1] = slot << 16 | (count & 0xFFFFu);
    s.w[2] = serial;
    s.w[3] = spu_emesh_check(SPU_EMESH_INDEX_MAGIC, ea, s.w[1], 0, serial);
    return s;
}
/* the full generation behind a stamp's 16 bits: the newest one not after `now` */
/* The reference again on an entry released after a dry build: 1 = its storage is still what was built from. */
static inline int spu_emesh_retake(spu_emesh_entry* entry, uint32_t serial)
{
    __atomic_add_fetch(&entry->readers, 1, __ATOMIC_SEQ_CST);
    const uint32_t state = __atomic_load_n(&entry->state, __ATOMIC_SEQ_CST);
    if ((state == SPU_EMESH_READY || state == SPU_EMESH_RETIRED) && entry->serial == serial) return 1;
    spu_emesh_release(entry);
    return 0;
}

static inline uint32_t spu_emesh_stamp_gen(uint32_t w2, uint32_t now) { return now - ((now - w2) & 0xFFFFu); }
static inline int spu_emesh_is_vertex_stamp(const uint8_t* head) { uint32_t m; memcpy(&m, head, 4); return m == SPU_EMESH_VERTEX_MAGIC; }
static inline int spu_emesh_is_index_stamp(const uint8_t* head) { uint32_t m; memcpy(&m, head, 4); return m == SPU_EMESH_INDEX_MAGIC; }

/* ------------------------------------------------------------------ renderer
 * `head` points at the 16 guest bytes of address `ea`: element 0 of attribute register 0 (the vertex stamp) or of the index array
 * (the index stamp), as the registers give it. No other array is looked at for a stamp: under its element 0 lies stale ring memory,
 * older stamps included. The other arrays belong to the item by range, [ea0, ea0 + need).
 * A stamp with the right magic whose view fails (0) belongs to a segment that is gone: the draw is dropped and counted.
 * An address inside a native item or list never goes on to spu_egpu_find, eng_egpu_mat or the index store. A native segment writes only
 * its two stamps, so the stamp of an older item can stand unharmed in the middle of its range, and making that item real would write
 * over the native stamps. */
/* Fills the item: ea0, need, fmt, numv, hdr, gen, and a seq unique to it with SPU_EMESH_ITEM_SEQ set. Marks the entry used.
 * spu_egpu_gpu_ok(out) then says whether the GPU may still take it. */
int spu_emesh_vertex_view(const uint8_t* head, uint32_t ea0, spu_egpu_item* out);
/* The list as an index store view: ea, size and count, hash, bytes, serial, stamped = 1, id = 0. *hold keeps the bytes until
 * index_release; never pass such a view to a spu_eidx_* function. */
int spu_emesh_index_view(const uint8_t* head, uint32_t ea, spu_eidx_view* out, spu_emesh_entry** hold);
void spu_emesh_index_release(spu_emesh_entry* hold);
/* A draw that cannot take the item or the list: the real bytes over the stamp, in guest memory. 1 = written; 0 = nothing was written and
 * the draw must be dropped. The vertexes come from the CPU model the Edge native registers, which returns the same. */
int spu_emesh_materialize_vertices(const spu_egpu_item* item, uint8_t* host_ea0);
int spu_emesh_materialize_index(const uint8_t* head, uint32_t ea, uint8_t* host_ea);
void spu_emesh_set_vertex_materializer(int (*fn)(const spu_egpu_item* item, const uint8_t* ring, uint8_t* host_ea0));

/* ------------------------------------------------------------------ counters and the report */
typedef enum {
    SPU_EMESH_C_NATIVE, SPU_EMESH_C_LIFTED,                       /* segments, the loop */
    SPU_EMESH_C_REFUSED,                                          /* + spu_emesh_verdict: why a segment was lifted, the loop */
    SPU_EMESH_C_REFUSED_END = SPU_EMESH_C_REFUSED + SPU_EMESH_VERDICTS,
    SPU_EMESH_C_JOBS = SPU_EMESH_C_REFUSED_END,                   /* jobs with at least one segment, the loop */
    SPU_EMESH_C_STOP_LIST, SPU_EMESH_C_STOP_TIME, SPU_EMESH_C_STOP_RING,   /* how the loop ended them; the lifted code's stops are not counted */
    SPU_EMESH_C_RESUMED,                                          /* a job at its end with a claimed record waiting: must stay 0 */
    SPU_EMESH_C_WRAPS, SPU_EMESH_C_ATOMICS, SPU_EMESH_C_ITEM_BYTES,
    SPU_EMESH_C_CPU_NS, SPU_EMESH_C_CPU_SEGMENTS,                 /* thread CPU time of sampled jobs that were native throughout */
    SPU_EMESH_C_CPU_MIXED_NS, SPU_EMESH_C_CPU_MIXED_SEGMENTS,     /* and of the other sampled jobs */
    SPU_EMESH_C_LEARNED, SPU_EMESH_C_REPLACED,                    /* the store: new entries; of those, the ones that took a used slot */
    SPU_EMESH_C_LEARN_FORMAT, SPU_EMESH_C_LEARN_SHAPE, SPU_EMESH_C_LEARN_STAMP, SPU_EMESH_C_LEARN_NOT_PUBLISHED,
    SPU_EMESH_C_LEARN_NO_SPACE, SPU_EMESH_C_LEARN_NO_SLOT, SPU_EMESH_C_LEARN_LATER, SPU_EMESH_C_LEARN_DROPPED,
    SPU_EMESH_C_AUDIT_BYTES, SPU_EMESH_C_AUDIT_LAPS, SPU_EMESH_C_AUDIT_LATE, SPU_EMESH_C_AUDIT_MISSED,
    SPU_EMESH_C_COMPARED, SPU_EMESH_C_NOT_PUBLISHED,              /* the comparator */
    SPU_EMESH_C_DIFF,                                             /* + the bit number of SPU_EMESH_DIFF_* */
    SPU_EMESH_C_DIFF_END = SPU_EMESH_C_DIFF + SPU_EMESH_DIFF_KINDS,
    SPU_EMESH_C_DRAWS = SPU_EMESH_C_DIFF_END,                     /* the renderer: draws that took a native item */
    SPU_EMESH_C_LISTS, SPU_EMESH_C_LOST, SPU_EMESH_C_TOO_OLD, SPU_EMESH_C_VERTICES_REAL, SPU_EMESH_C_LISTS_REAL,
    SPU_EMESH_C_LEARN_UNMARKED,                                   /* the store: the hole breaks a rule of RECOGNISABLE SEGMENTS */
    SPU_EMESH_C_LEARN_UNSKINNED, SPU_EMESH_C_LEARN_ONE_BONE,      /* kinds no run has compared yet: counted as format too */
    SPU_EMESH_C_EVICTED,                                          /* entries whose storage was taken to make room */
    SPU_EMESH_COUNTERS
} spu_emesh_counter;
/* Any thread. Adds to a block of the calling thread, so it costs no shared write; the report adds the blocks up. */
void spu_emesh_count(unsigned counter, unsigned long long amount);
void spu_emesh_counters_sum(unsigned long long out[SPU_EMESH_COUNTERS]);
/* The store's present size: READY entries, REFUSED entries, static bytes in use, host bytes in use */
void spu_emesh_occupancy(uint32_t* ready, uint32_t* refused, uint32_t* store_bytes, uint32_t* host_bytes);
/* Every 60 frames from spu_egpu_frame, nothing while the mode is 0. Per-frame figures are of the frames since the last report, totals
 * are marked "total". Three lines, in this form:
 *  [edge-native] frame=F mode=M per frame: native=x.x lifted=x.x jobs=x.x; refused: unknown=x.x not_learnable=x.x busy=x.x header=x.x stamp=x.x
 *      sentinel=x.x optional=x.x rest_exp=x.x pose_exp=x.x wrap=x.x gpu_room=x.x memory=x.x sampled=x.x; stops: list=x.x time=x.x ring=x.x,
 *      RESUMED total=n (must be 0); cpu_us_per_segment native=x.x (n) mixed=x.x (n)
 *  [edge-native-store] entries=n refused=n static_kb=n/n host_kb=n learned=n replaced=n evicted=n banned=n learning_off=0|1; not
 *      learned total: format=n shape=n stamp=n not_published=n space=n slot=n later=n dropped=n unmarked=n unskinned=n one_bone=n;
 *      audit: kb_per_frame=x.x laps=n late=n MISSED=n (must be 0)
 *  [edge-native-check] compared=n not_published=n DIFFER header=n palette=n vertices=n index=n hole=n cursor=n (must be 0); renderer total:
 *      draws=n lists=n lost=n too_old=n vertices_real=n lists_real=n */
void spu_emesh_report(void);

#ifdef __cplusplus
}
#endif

/* ------------------------------------------------------------------ stubs
 * One translation unit defines SPU_EMESH_DEFINE_STUBS before including this file and gets a store that is always off. It stands in
 * until the store is written, so that every other part builds, links and runs, with the job on the lifted path.
 * A host test that needs a store of its own compiles spu_edge_gpu.c with -DSPU_EMESH_EXTERNAL_STORE and defines the functions itself. */
#ifdef SPU_EMESH_DEFINE_STUBS
int spu_emesh_configure_from_env(void) { return SPU_EMESH_OFF; }
int spu_emesh_configure(const spu_emesh_settings* settings, const spu_egpu_record_tracker* tracker) { (void)settings; (void)tracker; return SPU_EMESH_OFF; }
const spu_emesh_settings* spu_emesh_get_settings(void) { static const spu_emesh_settings off = { SPU_EMESH_OFF, 0, 1, 0, 0 }; return &off; }
int spu_emesh_active(void) { return 0; }
void spu_emesh_reset(void) {}
int spu_egpu_static_area(uint32_t* at, uint32_t* bytes) { *at = *bytes = 0; return 0; }
int spu_emesh_known(const spu_emesh_key* key) { (void)key; return 0; }
spu_emesh_entry* spu_emesh_acquire(const spu_emesh_key* key, spu_emesh_verdict* why) { (void)key; *why = SPU_EMESH_UNKNOWN; return NULL; }
spu_emesh_verdict spu_emesh_current(spu_emesh_entry* entry) { (void)entry; return SPU_EMESH_HEADER; }
void spu_emesh_retire(spu_emesh_entry* entry) { (void)entry; }
void spu_emesh_release(spu_emesh_entry* entry) { (void)entry; }
void spu_emesh_learn_open(const spu_emesh_handover* handover) { (void)handover; }
void spu_emesh_learn_item(const spu_emesh_published* published) { (void)published; }
const spu_emesh_published* spu_emesh_learn_published(void) { return NULL; }
int spu_emesh_learn_close(uint32_t cursor_after) { (void)cursor_after; return 0; }
void spu_emesh_learn_drop(void) {}
int spu_emesh_learning(void) { return 0; }
void spu_emesh_set_compare(spu_emesh_compare_fn compare) { (void)compare; }
uint32_t spu_emesh_compare(const spu_emesh_dry* native, uint32_t cursor_lifted) { (void)native; (void)cursor_lifted; return SPU_EMESH_DIFF_NOT_PUBLISHED; }
void spu_emesh_audit_step(void) {}
int spu_emesh_vertex_view(const uint8_t* head, uint32_t ea0, spu_egpu_item* out) { (void)head; (void)ea0; (void)out; return 0; }
int spu_emesh_index_view(const uint8_t* head, uint32_t ea, spu_eidx_view* out, spu_emesh_entry** hold) { (void)head; (void)ea; (void)out; *hold = NULL; return 0; }
void spu_emesh_index_release(spu_emesh_entry* hold) { (void)hold; }
int spu_emesh_materialize_vertices(const spu_egpu_item* item, uint8_t* host_ea0) { (void)item; (void)host_ea0; return 0; }
int spu_emesh_materialize_index(const uint8_t* head, uint32_t ea, uint8_t* host_ea) { (void)head; (void)ea; (void)host_ea; return 0; }
void spu_emesh_set_vertex_materializer(int (*fn)(const spu_egpu_item* item, const uint8_t* ring, uint8_t* host_ea0)) { (void)fn; }
void spu_emesh_count(unsigned counter, unsigned long long amount) { (void)counter; (void)amount; }
void spu_emesh_counters_sum(unsigned long long out[SPU_EMESH_COUNTERS]) { memset(out, 0, SPU_EMESH_COUNTERS * sizeof *out); }
void spu_emesh_occupancy(uint32_t* ready, uint32_t* refused, uint32_t* store_bytes, uint32_t* host_bytes) { *ready = *refused = *store_bytes = *host_bytes = 0; }
void spu_emesh_report(void) {}
#endif
#endif
