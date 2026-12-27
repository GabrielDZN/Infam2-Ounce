/* spu_edge_bones.h: the shared pieces of PS3_EDGE_BONES_GPU, the bone palette of an Edge segment taken from a per-frame pool of
 * guest matrix runs instead of one private copy per segment.
 *
 * The Edge job fetches the segment's bone matrices from guest memory (one or two runs of 48-byte 3x4 matrices), subtracts a
 * per-part rest translation from each matrix's w column (0x5490) and repacks the 3x3 part for the skinning kernel (each output
 * row takes the diagonal of the input rows: out[row][col] = in[col][(col + row) % 3]). A deferred segment used to copy that
 * palette into the GPU ring. With the pool, the run as the job fetched it is written to the ring once per frame and every
 * segment that fetched bytes it holds points at it; the shader repeats the subtraction and the repack.
 *
 * The pool lives in the ring regions of spu_edge_gpu.c (one region per renderer frame), so an entry has the lifetime of the
 * frame that wrote it. Entries are found by guest address and verified against a cached copy of their bytes, never by the
 * address alone.
 *
 * Header word 13 of an item names the layout of its palette area: 0 = the palette's bytes, EDGE_BONES_DESCRIPTOR_MAGIC = a
 * descriptor of EDGE_BONES_DESCRIPTOR_WORDS words, in host order:
 *   [0] magic, [1] matrices in run 0, [2] ring word offset of run 0, [3] matrices in run 1, [4] ring word offset of run 1,
 *   [5..7] the rest translation words of the three rows (the SPU's float bits).
 * Matrix i of the palette is matrix i of run 0, or matrix i - [1] of run 1; a palette index past both runs is never fetched
 * (the item's weights never reach it). */
#ifndef SPU_EDGE_BONES_H
#define SPU_EDGE_BONES_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

enum {
    EDGE_BONES_OFF = 0, EDGE_BONES_ON = 1, EDGE_BONES_CHECK = 2,
    EDGE_BONES_MATRIX_BYTES = 48, EDGE_BONES_MAX_MATRICES = 256, EDGE_BONES_MAX_PIECES = 2,
    EDGE_BONES_HEADER_WORD = 13,
    EDGE_BONES_DESCRIPTOR_WORDS = 8, EDGE_BONES_DESCRIPTOR_BYTES = 4 * EDGE_BONES_DESCRIPTOR_WORDS,
    EDGE_BONES_ROWS = 3, EDGE_BONES_ROW_WORDS = 4,
    EDGE_BONES_TRANSLATION_WORD = 3,          /* the w word of each matrix row */
    EDGE_BONES_REST_FIRST_OFFSET = 116,       /* the rest translation: three words from here in the part's record */
    EDGE_BONES_MAX_EXPONENT = 0xFC            /* above this a subtraction could leave the range both the SPU and the GPU keep exact */
};
#define EDGE_BONES_DESCRIPTOR_MAGIC 0x424E4731u

/* The GETs a thread made lately, newest last: how the job's palette was assembled from guest memory. */
enum { SPU_EDGE_GET_LOG_ENTRIES = 32 };
typedef struct { uint32_t local_address, effective_address, bytes; } spu_edge_get_record;
typedef struct { uint32_t count; spu_edge_get_record record[SPU_EDGE_GET_LOG_ENTRIES]; } spu_edge_get_log;
/* the image whose GETs are logged; 0 = none (the hook in spu_overlay_note_get costs one load and a branch) */
extern int g_spu_edge_get_image;
spu_edge_get_log* spu_edge_get_log_thread(void);

typedef struct { uint32_t ea, bytes; const uint8_t* data; } spu_edge_bones_piece;
typedef struct {
    uint32_t generation;                       /* the ring region holding the runs; the item must be written into the same one */
    uint32_t matrices[EDGE_BONES_MAX_PIECES];
    uint32_t word_offset[EDGE_BONES_MAX_PIECES];
    const uint8_t* shadow[EDGE_BONES_MAX_PIECES];   /* the cached copy of each run's bytes (what the GPU reads), valid while the region is */
} spu_edge_bones_link;
enum {
    EDGE_BONES_LINKED, EDGE_BONES_NO_RING, EDGE_BONES_RING_FULL, EDGE_BONES_TABLE_FULL, EDGE_BONES_BUSY, EDGE_BONES_RANGE
};
/* content_misses: a run held the piece's address range with other bytes. ring_mismatches (check mode): the ring's bytes
 * differ from the cached copy just written. */
typedef struct {
    uint32_t hits, inserts, bytes_inserted, bytes_referenced, reason, content_misses, ring_mismatches;
} spu_edge_bones_outcome;

/* Pool side (spu_edge_gpu.c). 1 = every piece is resident in the current frame's region, with the bytes of its piece (a hit's
 * bytes are verified against the cached copy). 0 = nothing referenced; outcome.reason says why. */
int spu_edge_bones_link_pieces(const spu_edge_bones_piece* pieces, unsigned count, spu_edge_bones_link* link,
                               spu_edge_bones_outcome* outcome);
/* an item allocation that will not be published: drop its writer pin */
void spu_edge_bones_abandon(uint32_t generation);

enum {
    EDGE_BONES_STAT_SEGMENTS, EDGE_BONES_STAT_LINKED, EDGE_BONES_STAT_NO_CAPTURE, EDGE_BONES_STAT_POSE, EDGE_BONES_STAT_PIECES,
    EDGE_BONES_STAT_RANGE, EDGE_BONES_STAT_EXPONENT, EDGE_BONES_STAT_MISMATCH_PALETTE, EDGE_BONES_STAT_REFUSED_NO_RING,
    EDGE_BONES_STAT_REFUSED_FULL, EDGE_BONES_STAT_REFUSED_TABLE, EDGE_BONES_STAT_REFUSED_BUSY,
    EDGE_BONES_STAT_PIECE_HITS, EDGE_BONES_STAT_PIECE_INSERTS, EDGE_BONES_STAT_BYTES_REFERENCED, EDGE_BONES_STAT_BYTES_INSERTED,
    EDGE_BONES_STAT_BYTES_INLINE_AVOIDED, EDGE_BONES_STAT_GENERATION_MISMATCH, EDGE_BONES_STAT_DESCRIPTOR_ITEMS,
    EDGE_BONES_STAT_CHECKED, EDGE_BONES_STAT_CHECK_MISMATCH, EDGE_BONES_STAT_SHADOW_MISMATCH, EDGE_BONES_STAT_SAMPLED_NS,
    EDGE_BONES_STAT_SAMPLES, EDGE_BONES_STAT_RING_BYTES_CHECKED, EDGE_BONES_STAT_CONTENT_MISSES, EDGE_BONES_STAT_GEOMETRY,
    EDGE_BONES_STAT_REACH, EDGE_BONES_STAT_POOL_CHECKED, EDGE_BONES_STAT_POOL_CHECK_MISMATCH, EDGE_BONES_STAT_TRUNCATED, EDGE_BONES_STAT_COUNT
};
void spu_edge_bones_stats_add(const uint64_t delta[EDGE_BONES_STAT_COUNT]);
void spu_edge_bones_stat_one(unsigned stat, uint64_t amount);
void spu_edge_bones_set_mode(int mode);
/* spu_edge_gpu.c's own hooks: a new ring forgets the pool; a region about to be reused forgets its cached copies; the report */
void spu_edge_bones_reset(void);
void spu_edge_bones_retire(uint32_t generation);
void spu_edge_bones_report(void);
#ifdef __cplusplus
}
#endif
#endif
