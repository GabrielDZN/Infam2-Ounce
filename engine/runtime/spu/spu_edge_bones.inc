/* spu_edge_bones.inc (included by spu_edge_gpu.c): the per-frame pool of guest matrix runs behind PS3_EDGE_BONES_GPU.
 *
 * A run is a stretch of 48-byte matrices written once into the current frame's ring region, with a cached copy (the shadow) the
 * CPU can compare against: the ring is write-combined memory the CPU must not read back. The table finds runs by guest address in
 * shards of 32 KB of address space; a run belongs to the shard of its first byte, so a lookup tries the shard of the piece and the
 * one before it. A piece is a hit only when a run of the current frame contains its address range AND the run's cached bytes
 * equal the piece's bytes: the address is a hint, never proof.
 *
 * Nothing here waits. A shard that another thread holds is a refusal (the caller writes the palette as before), and so is a
 * full shard, region or shadow arena. A thread holds the region's writer pin through a lookup or insert, so the frame
 * turnover (which waits for the pins before it reuses a region) cannot reset that region's arena under it. The shadow arena of
 * a region is allocated when the region is first used. */
enum {
    BONES_SHARD_SHIFT = 15, BONES_SHARDS = 256, BONES_SHARD_RUNS = 64, BONES_CANDIDATES = 4,
    BONES_DEFAULT_ARENA_KB = 8192, BONES_ALIGN = 16u, BONES_WORD_BYTES = 4u,
    BONES_MAX_RUN_BYTES = EDGE_BONES_MAX_MATRICES * EDGE_BONES_MATRIX_BYTES
};
typedef struct { uint32_t generation, ea, bytes, ring_word, shadow_at; } bones_run;
typedef struct { uint32_t busy; bones_run run[BONES_SHARD_RUNS]; } bones_shard;
typedef struct { uint32_t ea, bytes, ring_word, shadow_at; } bones_candidate;

static bones_shard s_bones_shard[BONES_SHARDS];
static uint8_t* s_bones_arena[SPU_EGPU_MAX_REGIONS];
static uint32_t s_bones_arena_used[SPU_EGPU_MAX_REGIONS];
static uint32_t s_bones_arena_bytes;
static uint64_t s_bones_stat[EDGE_BONES_STAT_COUNT];
static int s_bones_mode;
static pthread_once_t s_bones_once = PTHREAD_ONCE_INIT;

void spu_edge_bones_set_mode(int mode) { __atomic_store_n(&s_bones_mode, mode, __ATOMIC_RELEASE); }

void spu_edge_bones_stats_add(const uint64_t delta[EDGE_BONES_STAT_COUNT])
{
    for (unsigned i = 0; i < EDGE_BONES_STAT_COUNT; i++)
        if (delta[i]) __atomic_fetch_add(&s_bones_stat[i], delta[i], __ATOMIC_RELAXED);
}
void spu_edge_bones_stat_one(unsigned stat, uint64_t amount)
{
    if (stat < EDGE_BONES_STAT_COUNT) __atomic_fetch_add(&s_bones_stat[stat], amount, __ATOMIC_RELAXED);
}

/* a new ring: the callers have stopped publishing */
void spu_edge_bones_reset(void)
{
    for (unsigned i = 0; i < BONES_SHARDS; i++) memset(&s_bones_shard[i], 0, sizeof s_bones_shard[i]);
    for (unsigned i = 0; i < SPU_EGPU_MAX_REGIONS; i++) __atomic_store_n(&s_bones_arena_used[i], 0u, __ATOMIC_RELAXED);
}
void spu_edge_bones_retire(uint32_t generation)
{
    __atomic_store_n(&s_bones_arena_used[generation % s_nreg], 0u, __ATOMIC_RELEASE);
}

static void bones_read_arena_size(void)
{
    const char* kb = getenv("PS3_EDGE_BONES_POOL_KB");
    const long wanted = kb ? atol(kb) : BONES_DEFAULT_ARENA_KB;
    s_bones_arena_bytes = (uint32_t)((wanted > 0 ? wanted : BONES_DEFAULT_ARENA_KB) * 1024L) & ~(BONES_ALIGN - 1u);
}

/* the cached copies of one region; NULL when memory is short (the pool then refuses, the items keep their own palettes) */
static uint8_t* bones_arena_of(uint32_t region)
{
    uint8_t* arena = __atomic_load_n(&s_bones_arena[region], __ATOMIC_ACQUIRE);
    if (arena) return arena;
    pthread_once(&s_bones_once, bones_read_arena_size);
    uint8_t* fresh = (uint8_t*)malloc(s_bones_arena_bytes);
    if (!fresh) return NULL;
    if (__atomic_compare_exchange_n(&s_bones_arena[region], &arena, fresh, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        fprintf(stderr, "[edge-bones] pool: region %u holds %u KB of cached copies, %u shards of %u runs\n", region, s_bones_arena_bytes >> 10,
                (unsigned)BONES_SHARDS, (unsigned)BONES_SHARD_RUNS);
        return fresh;
    }
    free(fresh);
    return arena;
}

static inline uint32_t bones_shard_of(uint32_t ea) { return (ea >> BONES_SHARD_SHIFT) & (BONES_SHARDS - 1u); }
static inline int bones_lock(bones_shard* s) { return !__atomic_exchange_n(&s->busy, 1u, __ATOMIC_ACQUIRE); }
static inline void bones_unlock(bones_shard* s) { __atomic_store_n(&s->busy, 0u, __ATOMIC_RELEASE); }
static inline uint32_t bones_be32(const uint8_t* p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

/* 0 = a shard was held by another thread */
static int bones_collect(uint32_t generation, uint32_t ea, uint32_t bytes, bones_candidate out[BONES_CANDIDATES], unsigned* count)
{
    *count = 0;
    const uint32_t first = bones_shard_of(ea), before = bones_shard_of(ea - (1u << BONES_SHARD_SHIFT));
    for (unsigned k = 0; k < 2 && (k == 0 || before != first); k++) {
        bones_shard* s = &s_bones_shard[k ? before : first];
        if (!bones_lock(s)) return 0;
        for (unsigned i = 0; i < BONES_SHARD_RUNS && *count < BONES_CANDIDATES; i++) {
            const bones_run* r = &s->run[i];
            if (r->generation == generation && r->bytes && r->ea <= ea && ea - r->ea + bytes <= r->bytes)
                out[(*count)++] = (bones_candidate){ r->ea, r->bytes, r->ring_word, r->shadow_at };
        }
        bones_unlock(s);
    }
    return 1;
}

/* every translation word keeps the exponent the shader's subtraction is exact for */
static int bones_in_range(const uint8_t* data, uint32_t bytes)
{
    for (uint32_t m = 0; m < bytes / EDGE_BONES_MATRIX_BYTES; m++)
        for (unsigned row = 0; row < EDGE_BONES_ROWS; row++) {
            const uint32_t w = bones_be32(data + (size_t)EDGE_BONES_MATRIX_BYTES * m + BONES_WORD_BYTES *
                                          (EDGE_BONES_ROW_WORDS * row + EDGE_BONES_TRANSLATION_WORD));
            if (((w >> 23) & 0xFFu) > EDGE_BONES_MAX_EXPONENT) return 0;
        }
    return 1;
}

/* Ring room for one run, taken the way spu_egpu_alloc takes it for an item: from the region's cursor, or in pressure mode from the
 * region's span (the region is a window of the shared pool there, and R->used is only written when the span is sealed).
 * `ring_at` is the byte offset in the ring. 0 = no room, nothing taken. */
static int bones_take_ring_room(egpu_region* R, uint32_t region, uint32_t size, uint32_t* ring_at)
{
    if (s_pressure) return egpu_reserve_span(&R->span, size, ring_at, 0);
    uint32_t used = __atomic_load_n(&R->used, __ATOMIC_RELAXED);
    do {
        if (size > s_region || used > s_region - size) return 0;
    } while (!__atomic_compare_exchange_n(&R->used, &used, used + size, 1, __ATOMIC_RELAXED, __ATOMIC_RELAXED));
    *ring_at = region * s_region + used;
    return 1;
}

static int bones_insert(egpu_region* R, uint32_t region, uint32_t generation, uint8_t* arena, const spu_edge_bones_piece* p,
                        spu_edge_bones_outcome* outcome, uint32_t* ring_word, const uint8_t** shadow)
{
    const uint32_t size = (p->bytes + BONES_ALIGN - 1u) & ~(BONES_ALIGN - 1u);
    if (!p->bytes || p->bytes > BONES_MAX_RUN_BYTES || (p->bytes % EDGE_BONES_MATRIX_BYTES) || (p->ea & (BONES_ALIGN - 1u)) ||
        !bones_in_range(p->data, p->bytes)) {
        outcome->reason = EDGE_BONES_RANGE;
        return 0;
    }
    uint32_t shadow_at = __atomic_load_n(&s_bones_arena_used[region], __ATOMIC_RELAXED);
    do {
        if (size > s_bones_arena_bytes || shadow_at > s_bones_arena_bytes - size) { outcome->reason = EDGE_BONES_RING_FULL; return 0; }
    } while (!__atomic_compare_exchange_n(&s_bones_arena_used[region], &shadow_at, shadow_at + size, 1, __ATOMIC_RELAXED, __ATOMIC_RELAXED));
    uint32_t ring_at;
    if (!bones_take_ring_room(R, region, size, &ring_at)) { outcome->reason = EDGE_BONES_RING_FULL; return 0; }
    uint8_t* const copy = arena + shadow_at;
    memcpy(copy, p->data, p->bytes);
    memcpy(s_upload.ring + ring_at, p->data, p->bytes);
    if (__atomic_load_n(&s_bones_mode, __ATOMIC_ACQUIRE) == EDGE_BONES_CHECK) {
        spu_edge_bones_stat_one(EDGE_BONES_STAT_RING_BYTES_CHECKED, p->bytes);
        if (memcmp(s_upload.ring + ring_at, copy, p->bytes)) outcome->ring_mismatches++;
    }
    bones_shard* s = &s_bones_shard[bones_shard_of(p->ea)];
    if (!bones_lock(s)) { outcome->reason = EDGE_BONES_BUSY; return 0; }
    bones_run* slot = NULL;
    for (unsigned i = 0; i < BONES_SHARD_RUNS && !slot; i++) if (s->run[i].generation != generation || !s->run[i].bytes) slot = &s->run[i];
    if (slot) *slot = (bones_run){ generation, p->ea, p->bytes, ring_at / BONES_WORD_BYTES, shadow_at };
    bones_unlock(s);
    if (!slot) { outcome->reason = EDGE_BONES_TABLE_FULL; return 0; }
    *ring_word = ring_at / BONES_WORD_BYTES;
    *shadow = copy;
    outcome->inserts++;
    outcome->bytes_inserted += p->bytes;
    return 1;
}

int spu_edge_bones_link_pieces(const spu_edge_bones_piece* pieces, unsigned count, spu_edge_bones_link* link, spu_edge_bones_outcome* outcome)
{
    memset(outcome, 0, sizeof *outcome);
    memset(link, 0, sizeof *link);
    if (!count || count > EDGE_BONES_MAX_PIECES || !spu_egpu_ready()) { outcome->reason = EDGE_BONES_NO_RING; return 0; }
    const uint32_t generation = spu_egpu_gen(), region = generation % s_nreg;
    uint8_t* const arena = bones_arena_of(region);
    if (!arena) { outcome->reason = EDGE_BONES_NO_RING; return 0; }
    egpu_region* R = &s_reg[region];
    egpu_region_pin pin;
    if (!egpu_pin_region(region, &pin)) { outcome->reason = EDGE_BONES_NO_RING; return 0; }
    int linked = 0;
    if (__atomic_load_n(&R->gen, __ATOMIC_SEQ_CST) != generation) { outcome->reason = EDGE_BONES_BUSY; goto unpin; }
    for (unsigned i = 0; i < count; i++) {
        const spu_edge_bones_piece* p = &pieces[i];
        bones_candidate candidate[BONES_CANDIDATES];
        unsigned candidates;
        if (!bones_collect(generation, p->ea, p->bytes, candidate, &candidates)) { outcome->reason = EDGE_BONES_BUSY; goto unpin; }
        int hit = 0;
        for (unsigned c = 0; c < candidates && !hit; c++) {
            const uint32_t into = p->ea - candidate[c].ea;
            const uint8_t* cached = arena + candidate[c].shadow_at + into;
            if (!memcmp(cached, p->data, p->bytes)) {
                link->word_offset[i] = candidate[c].ring_word + into / BONES_WORD_BYTES;
                link->shadow[i] = cached;
                outcome->hits++;
                hit = 1;
            } else outcome->content_misses++;
        }
        if (!hit) {
            uint32_t ring_word = 0;
            const uint8_t* shadow = NULL;
            if (!bones_insert(R, region, generation, arena, p, outcome, &ring_word, &shadow)) goto unpin;
            link->word_offset[i] = ring_word;
            link->shadow[i] = shadow;
        }
        link->matrices[i] = p->bytes / EDGE_BONES_MATRIX_BYTES;
        outcome->bytes_referenced += p->bytes;
    }
    link->generation = generation;
    linked = 1;
unpin:
    egpu_unpin_region(&pin);
    return linked;
}

/* an item allocation of this generation that will not be published: its writer pin */
void spu_edge_bones_abandon(uint32_t generation)
{
    egpu_abandon_allocation(generation);
}

void spu_edge_bones_report(void)
{
    if (!__atomic_load_n(&s_bones_mode, __ATOMIC_ACQUIRE)) return;
#define BONES_STAT(k) (unsigned long long)__atomic_load_n(&s_bones_stat[EDGE_BONES_STAT_##k], __ATOMIC_RELAXED)
    const unsigned long long inserted = BONES_STAT(BYTES_INSERTED), referenced = BONES_STAT(BYTES_REFERENCED), samples = BONES_STAT(SAMPLES);
    fprintf(stderr,
            "[edge-bones] frame=%u mode=%d segments=%llu linked=%llu no_capture=%llu geometry=%llu pose=%llu pieces=%llu range=%llu reach=%llu truncated=%llu "
            "exponent=%llu refused(no_ring=%llu full=%llu table=%llu busy=%llu) piece_hits=%llu piece_inserts=%llu content_misses=%llu "
            "referenced_bytes=%llu inserted_bytes=%llu dedup=%.2f descriptor_items=%llu generation_mismatch=%llu sample_mismatch=%llu "
            "avoided_bytes=%llu ns_per_segment=%.0f checked=%llu check_mismatch=%llu pool_checked=%llu pool_check_mismatch=%llu "
            "shadow_mismatch=%llu ring_bytes_checked=%llu\n",
            spu_egpu_gen(), __atomic_load_n(&s_bones_mode, __ATOMIC_RELAXED), BONES_STAT(SEGMENTS), BONES_STAT(LINKED), BONES_STAT(NO_CAPTURE),
            BONES_STAT(GEOMETRY), BONES_STAT(POSE), BONES_STAT(PIECES), BONES_STAT(RANGE), BONES_STAT(REACH), BONES_STAT(TRUNCATED), BONES_STAT(EXPONENT),
            BONES_STAT(REFUSED_NO_RING), BONES_STAT(REFUSED_FULL), BONES_STAT(REFUSED_TABLE), BONES_STAT(REFUSED_BUSY),
            BONES_STAT(PIECE_HITS), BONES_STAT(PIECE_INSERTS), BONES_STAT(CONTENT_MISSES), referenced, inserted,
            inserted ? (double)referenced / (double)inserted : 0.0, BONES_STAT(DESCRIPTOR_ITEMS), BONES_STAT(GENERATION_MISMATCH),
            BONES_STAT(MISMATCH_PALETTE), BONES_STAT(BYTES_INLINE_AVOIDED), samples ? (double)BONES_STAT(SAMPLED_NS) / (double)samples : 0.0,
            BONES_STAT(CHECKED), BONES_STAT(CHECK_MISMATCH), BONES_STAT(POOL_CHECKED), BONES_STAT(POOL_CHECK_MISMATCH),
            BONES_STAT(SHADOW_MISMATCH), BONES_STAT(RING_BYTES_CHECKED));
#undef BONES_STAT
}
