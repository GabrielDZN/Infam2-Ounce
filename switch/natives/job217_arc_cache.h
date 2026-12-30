/* job217_arc_cache.h -- the points of an arc kept between frames (PS3_J217_FAST bit 64). An arc lives several frames with the same seed and the job
 * builds the same points every frame; the point loop of 0x6740 is replaced by a copy of what it left in the store.
 *
 * One table for all worker threads. An entry is a sequence number lock: odd while it is written, and a writer claims it with one compare-exchange and
 * gives up if that fails, so nothing waits. Every access to an entry is a 64-bit (or 32-bit) atomic, so a reader that races a writer reads words of two
 * versions, never an undefined value; it keeps them in locals and uses them only when the sequence number did not move. The release fence after the
 * claim pairs with the acquire fence before the second read of the sequence number: a reader that saw any word of a new version also sees the claim. */
#ifndef JOB217_ARC_CACHE_H
#define JOB217_ARC_CACHE_H

#define ARC_CACHE_MAX_POINTS 32u
#ifndef ARC_CACHE_SETS
#define ARC_CACHE_SETS 512u
#endif
#define ARC_CACHE_WAYS 8u
#define ARC_CACHE_LINE 64
#define ARC_CACHE_MAX_BYTES (4u << 20)
#define ARC_CACHE_GENERATOR 0x9F60u                          /* flag quad, last output quad, table: */
#define ARC_CACHE_GENERATOR_BYTES 0xA0u                      /* up to 0xA000 */

#ifndef ARC_CACHE_FAULT
#define ARC_CACHE_FAULT(n) 0                                 /* the tests plant faults here */
#endif
#ifndef ARC_CACHE_SEE_KEY
#define ARC_CACHE_SEE_KEY(key) ((void)0)                     /* the tests look at the key here */
#endif
#ifndef ARC_CACHE_BETWEEN_COPIES
#define ARC_CACHE_BETWEEN_COPIES() ((void)0)                 /* the tests replace the entry here */
#endif

/* Everything the point loop reads. The loop's other operands are compile-time constants, and all threads run it in the same float mode (checked
 * before any native runs). */
typedef struct { uint64_t word[14]; } arc_cache_key;
/* everything the loop leaves in the store, as the store's own bytes; the segments are last so that only the arc's own are copied */
typedef struct {
    uint64_t last_step[2];                                   /* the frame's step slot */
    uint64_t generator_state[2];                             /* 0x9E50 */
    uint64_t generator[ARC_CACHE_GENERATOR_BYTES / 8];
    uint64_t segments[2 * ARC_CACHE_MAX_POINTS];             /* the point buffer */
} arc_cache_value;
typedef struct { uint8_t *segments, *last_step, *generator_state, *generator; } arc_cache_places;
typedef struct {
    uint32_t sequence;                                       /* odd while it is written */
    arc_cache_key key;
    arc_cache_value value;
} __attribute__((aligned(ARC_CACHE_LINE))) arc_cache_entry;

/* One cache line per set, so that a lookup touches only the entry it takes and a store only the one it replaces. The words are hints: an entry is
 * used only if its whole key matches, so a tag read too early or too late costs a hit, never a wrong result. */
typedef struct {
    uint32_t tag[ARC_CACHE_WAYS];                            /* of the key's hash; 0 = never written */
    uint32_t last_used[ARC_CACHE_WAYS];                      /* the clock when last stored or found */
} __attribute__((aligned(ARC_CACHE_LINE))) arc_cache_index;
_Static_assert(sizeof(arc_cache_index) == ARC_CACHE_LINE, "the index of a set fills one cache line");

#define ARC_CACHE_FIXED_WORDS (__builtin_offsetof(arc_cache_value, segments) / 8u)

static arc_cache_entry s_arc_cache[ARC_CACHE_SETS * ARC_CACHE_WAYS];
static arc_cache_index s_arc_cache_index[ARC_CACHE_SETS];
_Static_assert(sizeof s_arc_cache + sizeof s_arc_cache_index <= ARC_CACHE_MAX_BYTES, "the arc table is larger than its budget");
static uint32_t s_arc_cache_clock;                           /* counts stores */
static int s_arc_cache_on;
static _Thread_local struct { unsigned long long lookups, found, stored, over_count, busy; } t_arc_cache;

/* each argument is where the loop takes it from */
static inline arc_cache_key arc_cache_make_key(
    uint32_t count,                                          /* byte 0 of the arc's quad +96, lane 3 */
    int uses_fixed_step,                                     /* a flag byte of the same quad */
    u128 fixed_step,                                         /* 1 / count * quad 0x9EB0 * quad 0x9C50 */
    u128 cosine,                                             /* of the angle in the object's quad +624 */
    u128 length_low, u128 length_high,                       /* splats from the object's quad +608 */
    u128 seed,                                               /* the arc's quad +48: all the generator starts from */
    u128 target_quad,                                        /* quad 0x9EB0 */
    u128 first_direction,                                    /* quad 0x9C50 */
    u128 spread)                                             /* quad 0x9EE0 */
{
    const u128 none = { 0 };
    const u128 scalars = { ._u32 = { ARC_CACHE_FAULT(1) ? 0u : count, ARC_CACHE_FAULT(2) ? 0u : (uint32_t)uses_fixed_step,
                                     ARC_CACHE_FAULT(3) ? 0u : length_low._u32[0], ARC_CACHE_FAULT(4) ? 0u : length_high._u32[0] } };
    const u128 quads[] = { scalars, ARC_CACHE_FAULT(5) ? none : seed, ARC_CACHE_FAULT(6) ? none : fixed_step, ARC_CACHE_FAULT(7) ? none : cosine,
                           ARC_CACHE_FAULT(8) ? none : target_quad, ARC_CACHE_FAULT(9) ? none : first_direction, ARC_CACHE_FAULT(10) ? none : spread };
    arc_cache_key key;
    _Static_assert(sizeof quads == sizeof key, "the key holds every input");
    __builtin_memcpy(&key, quads, sizeof key);
    ARC_CACHE_SEE_KEY(&key);
    return key;
}

typedef struct { uint32_t set, tag; } arc_cache_slot;
static inline arc_cache_slot arc_cache_locate(const arc_cache_key* key)
{
    uint64_t hash = 0;
    for (unsigned i = 0; i < sizeof key->word / 8u; i++) hash = (hash ^ key->word[i]) * 0x9E3779B97F4A7C15ull;
    hash = (hash ^ (hash >> 29)) * 0xBF58476D1CE4E5B9ull;
    return (arc_cache_slot){ (uint32_t)(hash >> 40) % ARC_CACHE_SETS, (uint32_t)hash | 1u };
}
static inline void arc_cache_read_words(uint64_t* to, const uint64_t* shared, unsigned n)
{
    for (unsigned i = 0; i < n; i++) to[i] = __atomic_load_n(&shared[i], __ATOMIC_RELAXED);
}
static inline void arc_cache_write_words(uint64_t* shared, const uint64_t* from, unsigned n)
{
    for (unsigned i = 0; i < n; i++) __atomic_store_n(&shared[i], from[i], __ATOMIC_RELAXED);
}

/* 1 = `value` holds what was stored under this very key, whole */
static int arc_cache_find(const arc_cache_key* key, uint32_t count, arc_cache_value* value)
{
    const arc_cache_slot slot = arc_cache_locate(key);
    arc_cache_index* const index = &s_arc_cache_index[slot.set];
    for (unsigned way = 0; way < ARC_CACHE_WAYS; way++) {
        if (__atomic_load_n(&index->tag[way], __ATOMIC_RELAXED) != slot.tag) continue;
        const arc_cache_entry* const entry = &s_arc_cache[slot.set * ARC_CACHE_WAYS + way];
        const uint32_t sequence = __atomic_load_n(&entry->sequence, __ATOMIC_ACQUIRE);
        if (!sequence || (sequence & 1u)) continue;
        uint64_t difference = 0;
        for (unsigned i = 0; i < sizeof key->word / 8u; i++) difference |= __atomic_load_n(&entry->key.word[i], __ATOMIC_RELAXED) ^ key->word[i];
        if (difference) continue;
        ARC_CACHE_BETWEEN_COPIES();
        arc_cache_read_words((uint64_t*)value, (const uint64_t*)&entry->value, ARC_CACHE_FIXED_WORDS + 2u * count);
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (!ARC_CACHE_FAULT(11) && __atomic_load_n(&entry->sequence, __ATOMIC_RELAXED) != sequence) continue;
        const uint32_t now = __atomic_load_n(&s_arc_cache_clock, __ATOMIC_RELAXED);
        if (__atomic_load_n(&index->last_used[way], __ATOMIC_RELAXED) != now && !ARC_CACHE_FAULT(15)) __atomic_store_n(&index->last_used[way], now, __ATOMIC_RELAXED);
        return 1;
    }
    return 0;
}

/* into an unused entry, else the one unused for longest; 0 = another thread is writing it and nothing was stored */
static int arc_cache_put(const arc_cache_key* key, uint32_t count, const arc_cache_value* value)
{
    const arc_cache_slot slot = arc_cache_locate(key);
    arc_cache_index* const index = &s_arc_cache_index[slot.set];
    const uint32_t now = __atomic_add_fetch(&s_arc_cache_clock, 1u, __ATOMIC_RELAXED);
    unsigned chosen = 0;
    int32_t oldest = -1;
    for (unsigned way = 0; way < ARC_CACHE_WAYS; way++) {
        if (!__atomic_load_n(&index->tag[way], __ATOMIC_RELAXED)) { chosen = way; break; }
        /* below 0: another thread used it after this one read the clock */
        const int32_t age = (int32_t)(now - __atomic_load_n(&index->last_used[way], __ATOMIC_RELAXED));
        if (ARC_CACHE_FAULT(14) ? (uint32_t)age > (uint32_t)oldest + 1u : age > oldest) { oldest = age; chosen = way; }
    }
    arc_cache_entry* const victim = &s_arc_cache[slot.set * ARC_CACHE_WAYS + chosen];
    uint32_t sequence = __atomic_load_n(&victim->sequence, __ATOMIC_RELAXED);
    if ((sequence & 1u) || !__atomic_compare_exchange_n(&victim->sequence, &sequence, sequence + 1u, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return 0;
    __atomic_thread_fence(__ATOMIC_RELEASE);
    /* at once: the other threads must not choose the entry again while it is written */
    __atomic_store_n(&index->last_used[chosen], now, __ATOMIC_RELAXED);
    __atomic_store_n(&index->tag[chosen], slot.tag, __ATOMIC_RELAXED);
    arc_cache_write_words(victim->key.word, key->word, sizeof key->word / 8u);
    arc_cache_write_words((uint64_t*)&victim->value, (const uint64_t*)value, ARC_CACHE_FIXED_WORDS + 2u * count);
    __atomic_store_n(&victim->sequence, sequence + 2u, __ATOMIC_RELEASE);
    return 1;
}

/* 1 = the store holds what the loop would have left in it; 0 = nothing changed */
static int arc_cache_restore(const arc_cache_key* key, uint32_t count, arc_cache_places places)
{
    arc_cache_value value;
    t_arc_cache.lookups++;
    if (!arc_cache_find(key, count, &value)) return 0;
    t_arc_cache.found++;
    __builtin_memcpy(places.segments, value.segments, 16u * count);
    if (!ARC_CACHE_FAULT(13)) __builtin_memcpy(places.last_step, value.last_step, sizeof value.last_step);
    if (!ARC_CACHE_FAULT(12)) {
        __builtin_memcpy(places.generator_state, value.generator_state, sizeof value.generator_state);
        __builtin_memcpy(places.generator, value.generator, sizeof value.generator);
    }
    return 1;
}
/* after the loop: what it left in the store */
static void arc_cache_keep(const arc_cache_key* key, uint32_t count, arc_cache_places places)
{
    arc_cache_value value;
    __builtin_memcpy(value.segments, places.segments, 16u * count);
    __builtin_memcpy(value.last_step, places.last_step, sizeof value.last_step);
    __builtin_memcpy(value.generator_state, places.generator_state, sizeof value.generator_state);
    __builtin_memcpy(value.generator, places.generator, sizeof value.generator);
    if (arc_cache_put(key, count, &value)) t_arc_cache.stored++;
    else t_arc_cache.busy++;
}

#endif /* JOB217_ARC_CACHE_H */
