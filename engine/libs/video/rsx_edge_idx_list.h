#pragma once
/* PS3_EDGE_IDX_GPU, the renderer's memory of decoded Edge index lists (engine/libs/video/rsx_edge_idx.inc drives it).
 *
 * A mesh segment's index list is the same every frame, but each frame's copy sits at another place in the output ring, so a cache keyed
 * by address never repeats. This one is keyed by the list's content: the slot's 64-bit hash (spu_edge_idx.h) and the index count pick
 * an entry, and every lookup that is to be used compares the entry's stored copy of the list with the bytes byte for byte, so the
 * hash only chooses where to look and a weak or colliding hash can cost a miss, never a wrong list. An entry holds what the ranged
 * remap makes of the list (lowest vertex, span, the occurrence map as vertex - lowest) and, from its second use, a GPU index buffer
 * made from that map. The references a draw gets from an entry are those rsx_decode_direct_remap_impl gives for the same bytes (the test compares
 * them), for the draw's own base index. */
#include "rsx_draw_direct_remap.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum {
    RSX_EDGE_IDX_SETS = 1024,   /* a crowd frame makes 870 to 941 lookups */
    RSX_EDGE_IDX_WAYS = 4,
    RSX_EDGE_IDX_MIN_INDICES = 6,
    RSX_EDGE_IDX_MAX_INDICES = 16384,
    RSX_EDGE_IDX_ELEMENT_LIMIT = 0x000FFFFF,
    RSX_EDGE_IDX_SOURCE_BYTES_PER_INDEX = 2,
    RSX_EDGE_IDX_MAP_BYTES_PER_INDEX = 4,
    RSX_EDGE_IDX_GPU_BYTES_PER_INDEX = 4,
    RSX_EDGE_IDX_HASH_MIX = 0x9E3779B1,
    RSX_EDGE_IDX_CLASS_INDICES = 256,   /* a pool block holds a whole number of these */
    RSX_EDGE_IDX_CLASSES = RSX_EDGE_IDX_MAX_INDICES / RSX_EDGE_IDX_CLASS_INDICES,
    RSX_EDGE_IDX_STALE_FRAMES = 1,      /* under byte pressure, a list unused for longer is given up */
    RSX_EDGE_IDX_SWEEP_PER_BUILD = 512, /* entries looked at for that by one build */
    RSX_EDGE_IDX_IDLE_FRAMES = 600,     /* a list unused this long goes back to the heap, over the cap or not */
    RSX_EDGE_IDX_AGE_PER_FRAME = 16,    /* entries looked at for that by the first lookup of a frame: a lap in 256 frames */
    RSX_EDGE_IDX_GPU_CLASSES = 33,      /* the backend's vbuf size classes, 256 B to 64 KB, the largest list's buffer */
};

typedef struct {
    u64 hash;
    u64 serial;  /* of the immutable list (spu_edge_idx.h) the bytes were last found equal to; 0 = none */
    u32 count, lo, span, uses, last_frame, ibuf, ibuf_failed;
    u8* bytes;   /* the list as the guest holds it: big-endian 16-bit indices */
    u32* map;    /* vertex - lo, one per index; also the start of the entry's pool block */
} rsx_edge_idx_entry;

/* A block not in use: map then bytes, for its class's capacity. */
typedef struct rsx_edge_idx_block { struct rsx_edge_idx_block* next; } rsx_edge_idx_block;

typedef struct {
    rsx_edge_idx_entry entry[RSX_EDGE_IDX_SETS][RSX_EDGE_IDX_WAYS];
    u64 bytes_used, bytes_limit, ibuf_bytes, ibuf_limit;
    void (*release_ibuf)(void* user, u32 ibuf);
    void* user;
    u64 lookups, hits, compares, collisions, built, declined_shape, declined_budget, evicted;
    u64 serial_hits, serial_differs;
    u32 check_serials;   /* compare even where the serials are equal, and count a difference */
    rsx_edge_idx_block* pool[RSX_EDGE_IDX_CLASSES];
    u64 pooled_bytes;   /* blocks kept for reuse; bytes_used + pooled_bytes never passes bytes_limit */
    u32 sweep, sweep_frame, sweep_barren, age_cursor, age_frame;
    u64 sweep_scanned, aged;
    u32 ibuf_live[RSX_EDGE_IDX_GPU_CLASSES], ibuf_peak[RSX_EDGE_IDX_GPU_CLASSES];
    u64 ibuf_reserved;  /* peak blocks of every class: what the backend may keep for these buffers, never past ibuf_limit */
} rsx_edge_idx_table;

/* The backend's persistent buffer size classes (vk_vb_class_size): a freed block serves only its own class again. */
static inline u64 rsx_edge_idx_gpu_class_bytes(u32 gpu_class) { return (u64)(4u + (gpu_class & 3u)) << (6u + gpu_class / 4u); }

static inline u32 rsx_edge_idx_gpu_class_of(u64 bytes)
{
    u32 gpu_class = 0;
    while (rsx_edge_idx_gpu_class_bytes(gpu_class) < bytes) gpu_class++;
    return gpu_class;
}

static inline u32 rsx_edge_idx_class_of(u32 count) { return (count - 1u) / RSX_EDGE_IDX_CLASS_INDICES; }

static inline u32 rsx_edge_idx_class_capacity(u32 size_class) { return (size_class + 1u) * RSX_EDGE_IDX_CLASS_INDICES; }

static inline u64 rsx_edge_idx_class_bytes(u32 size_class)
{
    return (u64)rsx_edge_idx_class_capacity(size_class) * (RSX_EDGE_IDX_SOURCE_BYTES_PER_INDEX + RSX_EDGE_IDX_MAP_BYTES_PER_INDEX);
}

static inline u64 rsx_edge_idx_entry_bytes(u32 count) { return rsx_edge_idx_class_bytes(rsx_edge_idx_class_of(count)); }

static inline u32 rsx_edge_idx_set_of(u64 hash, u32 count)
{
    return (u32)((hash ^ (hash >> 32) ^ ((u64)count * RSX_EDGE_IDX_HASH_MIX)) % RSX_EDGE_IDX_SETS);
}

static inline void rsx_edge_idx_free_entry(rsx_edge_idx_table* table, rsx_edge_idx_entry* e)
{
    if (!e->bytes) return;
    if (e->ibuf && table->release_ibuf) table->release_ibuf(table->user, e->ibuf);
    if (e->ibuf) {
        table->ibuf_bytes -= (u64)e->count * RSX_EDGE_IDX_GPU_BYTES_PER_INDEX;
        table->ibuf_live[rsx_edge_idx_gpu_class_of((u64)e->count * RSX_EDGE_IDX_GPU_BYTES_PER_INDEX)]--;
    }
    const u32 size_class = rsx_edge_idx_class_of(e->count);
    table->bytes_used -= rsx_edge_idx_class_bytes(size_class);
    table->pooled_bytes += rsx_edge_idx_class_bytes(size_class);
    rsx_edge_idx_block* const block = (rsx_edge_idx_block*)(void*)e->map;
    block->next = table->pool[size_class];
    table->pool[size_class] = block;
    memset(e, 0, sizeof *e);
}

/* Returns pooled blocks to the heap until `need` more bytes stay inside the budget. */
static inline void rsx_edge_idx_trim_pool(rsx_edge_idx_table* table, u64 need)
{
    for (u32 size_class = 0; size_class < RSX_EDGE_IDX_CLASSES && table->bytes_used + table->pooled_bytes + need > table->bytes_limit; size_class++)
        while (table->pool[size_class] && table->bytes_used + table->pooled_bytes + need > table->bytes_limit) {
            rsx_edge_idx_block* const block = table->pool[size_class];
            table->pool[size_class] = block->next;
            table->pooled_bytes -= rsx_edge_idx_class_bytes(size_class);
            free(block);
        }
}

static inline void* rsx_edge_idx_take_block(rsx_edge_idx_table* table, u32 size_class)
{
    rsx_edge_idx_block* const block = table->pool[size_class];
    if (block) {
        table->pool[size_class] = block->next;
        table->pooled_bytes -= rsx_edge_idx_class_bytes(size_class);
        return block;
    }
    rsx_edge_idx_trim_pool(table, rsx_edge_idx_class_bytes(size_class));
    return malloc((size_t)rsx_edge_idx_class_bytes(size_class));
}

/* Lists no draw asked for lately, in whatever set they sit, give their bytes back before a new list is declined for them. A
 * whole lap that found none ends the sweeping for that frame. */
static inline void rsx_edge_idx_sweep(rsx_edge_idx_table* table, u64 need, u32 frame)
{
    if (table->sweep_frame != frame) {
        table->sweep_frame = frame;
        table->sweep_barren = 0;
    }
    for (u32 n = 0; n < RSX_EDGE_IDX_SWEEP_PER_BUILD && table->sweep_barren < RSX_EDGE_IDX_SETS * RSX_EDGE_IDX_WAYS &&
                    table->bytes_used + need > table->bytes_limit; n++) {
        const u32 at = table->sweep++ % (RSX_EDGE_IDX_SETS * RSX_EDGE_IDX_WAYS);
        rsx_edge_idx_entry* const e = &table->entry[at / RSX_EDGE_IDX_WAYS][at % RSX_EDGE_IDX_WAYS];
        table->sweep_scanned++;
        if (!e->bytes || frame - e->last_frame <= RSX_EDGE_IDX_STALE_FRAMES) {
            table->sweep_barren++;
            continue;
        }
        table->sweep_barren = 0;
        rsx_edge_idx_free_entry(table, e);
        table->evicted++;
    }
}

/* A few entries a frame: an idle list's block goes to the heap, not to the pool. */
static inline void rsx_edge_idx_age(rsx_edge_idx_table* table, u32 frame)
{
    if (table->age_frame == frame) return;
    table->age_frame = frame;
    for (u32 n = 0; n < RSX_EDGE_IDX_AGE_PER_FRAME; n++) {
        const u32 at = table->age_cursor++ % (RSX_EDGE_IDX_SETS * RSX_EDGE_IDX_WAYS);
        rsx_edge_idx_entry* const e = &table->entry[at / RSX_EDGE_IDX_WAYS][at % RSX_EDGE_IDX_WAYS];
        if (!e->bytes || frame - e->last_frame <= RSX_EDGE_IDX_IDLE_FRAMES) continue;
        const u32 size_class = rsx_edge_idx_class_of(e->count);
        rsx_edge_idx_free_entry(table, e);
        rsx_edge_idx_block* const block = table->pool[size_class];
        table->pool[size_class] = block->next;
        table->pooled_bytes -= rsx_edge_idx_class_bytes(size_class);
        free(block);
        table->aged++;
    }
}

static inline void rsx_edge_idx_clear(rsx_edge_idx_table* table)
{
    for (u32 set = 0; set < RSX_EDGE_IDX_SETS; set++)
        for (u32 way = 0; way < RSX_EDGE_IDX_WAYS; way++) rsx_edge_idx_free_entry(table, &table->entry[set][way]);
    rsx_edge_idx_trim_pool(table, table->bytes_limit + 1u);
}

/* The entry whose key (content hash and index count) is this one, if any; its bytes are not looked at. Only a check run uses this
 * alone, to ask whether the key can be trusted. */
static inline rsx_edge_idx_entry* rsx_edge_idx_probe(rsx_edge_idx_table* table, u64 hash, u32 count, u32 frame)
{
    rsx_edge_idx_age(table, frame);
    rsx_edge_idx_entry* ways = table->entry[rsx_edge_idx_set_of(hash, count)];
    for (u32 way = 0; way < RSX_EDGE_IDX_WAYS; way++) {
        rsx_edge_idx_entry* e = &ways[way];
        if (!e->bytes || e->hash != hash || e->count != count) continue;
        e->last_frame = frame;
        return e;
    }
    return NULL;
}

/* The entry for this list: the entry the key finds, if its stored bytes equal `bytes` (count indices). An entry the key finds whose
 * bytes differ is counted in `collisions` and dropped, and the lookup misses. `serial` names the immutable list `bytes` belongs to
 * (0 = none): an entry that was found equal to that list before is taken without reading the bytes. */
static inline rsx_edge_idx_entry* rsx_edge_idx_find(rsx_edge_idx_table* table, u64 hash, const u8* bytes, u32 count, uint64_t serial,
                                                    u32 frame)
{
    table->lookups++;
    rsx_edge_idx_entry* e = rsx_edge_idx_probe(table, hash, count, frame);
    if (!e) return NULL;
    const int same_list = serial && e->serial == serial;
    if (same_list && !table->check_serials) {
        table->serial_hits++;
        table->hits++;
        return e;
    }
    table->compares++;
    if (memcmp(e->bytes, bytes, (size_t)count * RSX_EDGE_IDX_SOURCE_BYTES_PER_INDEX)) {
        table->serial_differs += same_list;
        table->collisions++;
        rsx_edge_idx_free_entry(table, e);
        return NULL;
    }
    e->serial = serial;
    table->hits++;
    return e;
}

/* Decodes a list not held yet: the ranged remap of the copy being stored, as the direct decoder makes it. NULL when the list has no
 * ranged remap (a sparse one), is out of size, or does not fit the byte budget. `scratch_refs` holds `count` references. */
static inline rsx_edge_idx_entry* rsx_edge_idx_build(rsx_edge_idx_table* table, u64 hash, const u8* bytes, u32 count, u32 frame,
                                                     rsx_vertex_ref* scratch_refs)
{
    if (count < RSX_EDGE_IDX_MIN_INDICES || count > RSX_EDGE_IDX_MAX_INDICES) { table->declined_shape++; return NULL; }
    rsx_edge_idx_entry* ways = table->entry[rsx_edge_idx_set_of(hash, count)];
    const u64 need = rsx_edge_idx_entry_bytes(count);
    if (table->bytes_used + need > table->bytes_limit) rsx_edge_idx_sweep(table, need, frame);
    rsx_edge_idx_entry* victim = &ways[0];
    for (u32 way = 0; way < RSX_EDGE_IDX_WAYS; way++) {
        if (!ways[way].bytes) { victim = &ways[way]; break; }
        if (ways[way].last_frame < victim->last_frame) victim = &ways[way];
    }
    const u64 freed = victim->bytes ? rsx_edge_idx_entry_bytes(victim->count) : 0;
    if (table->bytes_used - freed + need > table->bytes_limit) { table->declined_budget++; return NULL; }
    if (victim->bytes) { rsx_edge_idx_free_entry(table, victim); table->evicted++; }
    u32* map = (u32*)rsx_edge_idx_take_block(table, rsx_edge_idx_class_of(count));
    if (!map) { table->declined_budget++; return NULL; }
    u8* source = (u8*)(map + rsx_edge_idx_class_capacity(rsx_edge_idx_class_of(count)));
    memcpy(source, bytes, (size_t)count * RSX_EDGE_IDX_SOURCE_BYTES_PER_INDEX);
    rsx_vertex_remap destination = { .occurrence_to_unique = map, .occurrence_capacity = count };
    rsx_vertex_ref_bounds bounds;
    u32 lazy;
    const u32 span = rsx_decode_direct_remap_impl(source, scratch_refs, count, 0, 0, &destination, &bounds, &lazy);
    if (!span) {
        const u32 size_class = rsx_edge_idx_class_of(count);
        rsx_edge_idx_block* const block = (rsx_edge_idx_block*)(void*)map;
        block->next = table->pool[size_class];
        table->pool[size_class] = block;
        table->pooled_bytes += need;
        table->declined_shape++;
        return NULL;
    }
    *victim = (rsx_edge_idx_entry){ .hash = hash, .count = count, .lo = bounds.low, .span = span, .last_frame = frame, .bytes = source, .map = map };
    table->bytes_used += need;
    table->built++;
    return victim;
}

/* The references a draw with this base index gets: refs[0] alone while the run cannot wrap (lazy), the whole run otherwise. Returns
 * the span; `refs` holds `span` references. */
static inline u32 rsx_edge_idx_refs(const rsx_edge_idx_entry* e, u32 base, rsx_vertex_ref* refs, rsx_vertex_ref_bounds* bounds, u32* lazy)
{
    *bounds = (rsx_vertex_ref_bounds){ e->lo, e->lo + e->span - 1u, base };
    if (e->span > 1u && (u64)rsx_vertex_element_index(e->lo, base, 0, 0) + e->span - 1u <= RSX_EDGE_IDX_ELEMENT_LIMIT) {
        refs[0] = (rsx_vertex_ref){ e->lo, base };
        *lazy = 1;
        return e->span;
    }
    for (u32 i = 0; i < e->span; i++) refs[i] = (rsx_vertex_ref){ e->lo + i, base };
    *lazy = 0;
    return e->span;
}

/* a GPU index buffer for the entry, once it has been used `uses_needed` times and the budget allows; `create` makes it from the map */
static inline u32 rsx_edge_idx_use(rsx_edge_idx_table* table, rsx_edge_idx_entry* e, u32 uses_needed,
                                   u32 (*create)(void* user, const void* data, u32 bytes))
{
    e->uses++;
    if (e->ibuf || e->ibuf_failed || e->uses < uses_needed || !create) return e->ibuf;
    const u64 bytes = (u64)e->count * RSX_EDGE_IDX_GPU_BYTES_PER_INDEX;
    const u32 gpu_class = rsx_edge_idx_gpu_class_of(bytes);
    const int grows = table->ibuf_live[gpu_class] == table->ibuf_peak[gpu_class];
    if (grows && table->ibuf_reserved + rsx_edge_idx_gpu_class_bytes(gpu_class) > table->ibuf_limit) return 0;
    e->ibuf = create(table->user, e->map, (u32)bytes);
    if (!e->ibuf) {
        e->ibuf_failed = 1;
        return 0;
    }
    table->ibuf_bytes += bytes;
    table->ibuf_live[gpu_class]++;
    if (grows) {
        table->ibuf_peak[gpu_class]++;
        table->ibuf_reserved += rsx_edge_idx_gpu_class_bytes(gpu_class);
    }
    return e->ibuf;
}
