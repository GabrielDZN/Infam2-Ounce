enum { EG_PREDEC_VALID = 1u << 16, EG_PREDEC_SLOT_MASK = 0xFFu, EG_PREDEC_SET_SHIFT = 8, EG_PREDEC_MAX_SETS = 256 };
_Static_assert(PRESSURE_SPAN == MESH_MIN_RING - MESH_CAPACITY, "the pressure pool is the ring minus residency");
_Static_assert(MESH_DENSE_SETS <= EG_PREDEC_MAX_SETS, "the predecode index packs the set in a byte");
_Static_assert(MESH_SET_BYTES == 64 * MESH_BLOCK_BYTES && MESH_SLOT_BYTES < MESH_SET_BYTES,
               "one bitmap per resident set");
_Static_assert(MESH_DENSE_WAYS == 64 && MESH_DENSE_SETS*MESH_DENSE_BYTES == MESH_CAPACITY &&
               MESH_SLOT_BYTES < MESH_DENSE_BYTES && MESH_DENSE_SETS >= 2 &&
               !(MESH_DENSE_SETS & (MESH_DENSE_SETS-1)) && !(MESH_SETS & (MESH_SETS-1)),
               "one slot bit per dense block, two distinct candidate sets");
static uint64_t eg_mesh_blocks(unsigned first, unsigned count)
{
    return ((UINT64_C(1) << count) - 1) << first;
}

static uint64_t eg_mesh_fits(uint64_t available, unsigned blocks)
{
    uint64_t fit=available;
    for (unsigned j=1;j<blocks && fit;j++) fit &= available>>j;
    return fit;
}

/* Meshes can share position samples while their weights or final stream
 * change. A different sample rejects a candidate, never proves equality. */
static unsigned eg_mesh_bucket(uint32_t key, const eg_mesh_layout *map, const uint8_t *const inputs[20])
{
    const unsigned last=map->n-1;
    const uint8_t *stream=inputs[map->field[last]];
    uint32_t a,b,c;
    memcpy(&a,inputs[7],4);
    memcpy(&b,stream,4);
    memcpy(&c,stream+map->width[last]-4,4);
    return ((key ^ (a*0x85ebca6bu) ^ (b*0x9e3779b9u) ^ (c*0xc2b2ae35u))>>16)%MESH_BUCKETS;
}

/* The guard protects the index and its backing slots together. The key
 * only filters candidates. Byte equality is still mandatory on every hit. */
static int eg_dense_lookup(eg_mesh_cache *cache, const eg_mesh_set *set, uint32_t key, unsigned bucket,
                           uint32_t live, const eg_mesh_layout *map, const uint8_t *const inputs[20])
{
    uint64_t mask=set->buckets[bucket];
    while (mask) {
        unsigned i=__builtin_ctzll(mask);
        mask&=mask-1;
        const eg_mesh *slot=&set->slots[i];
        if (slot->key!=key || slot->count!=live) continue;
        EGPU_MESH_ADD(cache,comparisons,1);
        const uint8_t *data=set->data+slot->first_block*MESH_DENSE_BLOCK;
        if (eg_mesh_match(slot,data,map,inputs,key,live)) return (int)i;
    }
    return -1;
}

/* Only GPU retirement can release the protected blocks. Reader-only pins
 * may disappear while the generation stays the same and cannot justify
 * remembering a failed allocation. A full hint never suppresses a hit. */
static int eg_dense_space(eg_mesh_cache *cache, eg_mesh_set *set, uint32_t now,
                          unsigned blocks, int *start)
{
    if (set->blocked_from && set->full_gen==now && blocks>=set->blocked_from) {
        EGPU_MESH_ADD(cache,full_skips,1);
        return -1;
    }
    uint64_t used=0, protected_blocks=0, readers=0;
    int empty=-1;
    for (unsigned i=0;i<MESH_DENSE_WAYS;i++) {
        const eg_mesh *slot=&set->slots[i];
        if (!slot->count) {
            if (empty<0) empty=(int)i;
            continue;
        }
        uint64_t span=eg_mesh_blocks(slot->first_block,slot->blocks);
        used|=span;
        if (now-slot->last_gen<s_nreg) protected_blocks|=span;
        else if (__atomic_load_n(&slot->readers,__ATOMIC_ACQUIRE)) readers|=span;
    }
    uint64_t fit=eg_mesh_fits(~used,blocks);
    if (!fit) fit=eg_mesh_fits(~(protected_blocks|readers),blocks);
    if (!fit) {
        if (!readers || !eg_mesh_fits(~protected_blocks,blocks)) {
            set->full_gen=now;
            set->blocked_from=blocks;
        }
        return -1;
    }
    *start=__builtin_ctzll(fit);
    if (empty>=0) return empty;
    /* With every slot used each one owns exactly one of the 64 blocks. */
    for (unsigned i=0;i<MESH_DENSE_WAYS;i++)
        if (set->slots[i].first_block==*start) return (int)i;
    return -1;
}

/* Find a contiguous run without moving any referenced bytes. Keep retired
 * meshes available for later hits whenever a completely unused run fits. */
static int eg_mesh_find_run(const eg_mesh_set *set, uint32_t now, unsigned blocks)
{
    uint64_t all = 0, pinned = 0;
    for (unsigned i = 0; i < MESH_PACKED_WAYS; ++i) {
        const eg_mesh *slot = &set->slots[i];
        if (!slot->count) continue;
        const uint64_t span = eg_mesh_blocks(slot->first_block, slot->blocks);
        all |= span;
        if (now - slot->last_gen < s_nreg || __atomic_load_n(&slot->readers,__ATOMIC_ACQUIRE)) pinned |= span;
    }
    for (unsigned pass = 0; pass < 2; ++pass) {
        uint64_t available = pass ? ~pinned : ~all;
        uint64_t fit = eg_mesh_fits(available,blocks);
        if (fit) return __builtin_ctzll(fit);
        if (all == pinned) break;
    }
    return -1;
}

/* Decoded streams named by the decoder's inputs. The index only suggests a slot; the slot's own copy
 * of the compressed bytes decides, so a stale or colliding entry costs a miss and nothing else. */
/* Replay negative controls (never set in a product build): 2 names a mesh by its vertex count alone, 3 trusts the other streams */
#ifndef EDGE_PREDEC_MUTATION
#define EDGE_PREDEC_MUTATION 0
#endif

static uint32_t eg_predec_sample(const uint8_t *bytes, uint32_t length)
{
    uint32_t a,b,c,d;
    memcpy(&a,bytes,4);
    memcpy(&b,bytes+length/3,4);
    memcpy(&c,bytes+2*(length/3),4);
    memcpy(&d,bytes+length-4,4);
    return (a*0x9e3779b9u)^(b*0x85ebca6bu)^(c*0xc2b2ae35u)^(d*0x27d4eb2fu);
}

static uint32_t eg_predec_hash(const spu_egpu_predec_key *key, const uint8_t *records, const uint8_t *tangents)
{
    if (EDGE_PREDEC_MUTATION==2) return key->count;
    uint32_t v=0x811c9dc5u;
    const uint32_t *words=(const uint32_t *)key;
    for (unsigned i=0;i<sizeof *key/4;i++) v=(v^words[i])*0x01000193u;
    v^=eg_predec_sample(records,9*key->count);
    if (key->tangents) v^=eg_predec_sample(tangents,3*key->count)*0x7feb352du;
    v^=v>>16;
    v*=0x7feb352du;
    return v^(v>>15);
}

static int eg_predec_streams_present(const eg_mesh *slot, const eg_predec *entry)
{
    for (uint32_t i=0;i<entry->outputs;i++) if (!(slot->stream_mask>>entry->field[i]&1u)) return 0;
    return 1;
}

static void eg_predec_free(eg_mesh_cache *cache, eg_mesh *slot)
{
    eg_predec *entry=slot->predec;
    if (!entry) return;
    slot->predec=NULL;
    __atomic_fetch_sub(&cache->predec_bytes,sizeof *entry+entry->record_bytes+entry->tangent_bytes,__ATOMIC_RELAXED);
    free(entry);
}

/* Called with the set held and the slot's streams final. Only the first note of a slot is kept. */
static void eg_predec_attach(eg_mesh_cache *cache, unsigned set_index, unsigned slot_index,
                             const eg_mesh_layout *map, const spu_egpu_predec_note *note)
{
    eg_mesh *slot=&cache->sets[set_index].slots[slot_index];
    if (slot->predec) return;
    const spu_egpu_predec_key *key=&note->key;
    const uint32_t record_bytes=9*key->count, tangent_bytes=key->tangents ? 3*key->count : 0;
    const size_t size=sizeof(eg_predec)+record_bytes+tangent_bytes;
    if (key->live!=slot->count || note->outputs<2 || note->outputs>SPU_EGPU_PREDEC_OUTPUTS ||
        key->count<key->live || key->count>key->live+1 || !note->records || (tangent_bytes && !note->tangents)) goto declined;
    for (uint32_t i=0;i<note->outputs;i++) {
        unsigned j=0;
        while (j<map->n && map->field[j]!=note->field[i]) j++;
        if (j==map->n || note->field[i]==7 || (key->count>key->live && !note->lane[i])) goto declined;
    }
    if (__atomic_add_fetch(&cache->predec_bytes,size,__ATOMIC_RELAXED)>MESH_PREDEC_BUDGET) goto over_budget;
    eg_predec *entry=malloc(size);
    if (!entry) goto over_budget;
    memset(entry,0,sizeof *entry);
    entry->key=*key;
    entry->hash=eg_predec_hash(key,note->records,note->tangents);
    entry->outputs=note->outputs;
    entry->record_bytes=record_bytes;
    entry->tangent_bytes=tangent_bytes;
    for (uint32_t i=0;i<note->outputs;i++) {
        entry->field[i]=note->field[i];
        if (key->count>key->live) memcpy(entry->tail[i],note->lane[i],16);
    }
    memcpy(entry->bytes,note->records,record_bytes);
    if (tangent_bytes) memcpy(entry->bytes+record_bytes,note->tangents,tangent_bytes);
    slot->predec=entry;
    __atomic_store_n(&cache->predec_index[entry->hash&(MESH_PREDEC_INDEX-1)],
                     (uint64_t)entry->hash<<32|EG_PREDEC_VALID|(uint64_t)set_index<<EG_PREDEC_SET_SHIFT|slot_index,
                     __ATOMIC_RELEASE);
    SPU_EGPU_ADD(predec_attached,1);
    return;
over_budget:
    __atomic_fetch_sub(&cache->predec_bytes,size,__ATOMIC_RELAXED);
declined:
    SPU_EGPU_ADD(predec_attach_declined,1);
}

int spu_egpu_predec_enabled(void)
{
    const eg_mesh_cache *cache=s_upload.cache;
    return cache && cache->dense;
}

int spu_egpu_predec_lookup(spu_egpu_predec_hit *out, const spu_egpu_predec_key *key,
                           const uint8_t *records, const uint8_t *tangents)
{
    eg_mesh_cache *cache=s_upload.cache;
    out->data=NULL;
    if (!cache || !cache->dense) return SPU_EGPU_PREDEC_OFF;
    SPU_EGPU_ADD(predec_lookups,1);
    const uint32_t hash=eg_predec_hash(key,records,tangents);
    const uint64_t entry=__atomic_load_n(&cache->predec_index[hash&(MESH_PREDEC_INDEX-1)],__ATOMIC_ACQUIRE);
    if (!(entry&EG_PREDEC_VALID) || (uint32_t)(entry>>32)!=hash) {
        SPU_EGPU_ADD(predec_absent,1);
        return SPU_EGPU_PREDEC_ABSENT;
    }
    const unsigned set_index=(unsigned)(entry>>EG_PREDEC_SET_SHIFT)&EG_PREDEC_SLOT_MASK,
                   slot_index=(unsigned)entry&EG_PREDEC_SLOT_MASK;
    if (set_index>=cache->set_count || slot_index>=MESH_DENSE_WAYS) {
        SPU_EGPU_ADD(predec_bounds,1);
        return SPU_EGPU_PREDEC_ABSENT;
    }
    eg_mesh_set *set=&cache->sets[set_index];
    if (__atomic_exchange_n(&set->busy,1u,__ATOMIC_ACQUIRE)) {
        SPU_EGPU_ADD(predec_busy,1);
        return SPU_EGPU_PREDEC_BUSY;
    }
    eg_mesh *slot=&set->slots[slot_index];
    eg_predec *found=slot->predec;
    int result=SPU_EGPU_PREDEC_MISMATCH;
    if (slot->count && found && found->hash==hash && eg_predec_streams_present(slot,found) &&
        (EDGE_PREDEC_MUTATION==2 || (!memcmp(&found->key,key,sizeof *key) &&
        spu_egpu_record_equal(&found->records_proof,SPU_EGPU_RECORD_STREAM_RECORDS,found->bytes,records,found->record_bytes) &&
        (!found->tangent_bytes || spu_egpu_record_equal(&found->tangents_proof,SPU_EGPU_RECORD_STREAM_TANGENTS,
                                                         found->bytes+found->record_bytes,tangents,found->tangent_bytes))))) {
        __atomic_fetch_add(&slot->readers,1,__ATOMIC_RELAXED);
        out->data=set->data+slot->first_block*cache->block_bytes;
        out->binding=s_mesh_binding;
        out->set=set_index;
        out->slot=slot_index;
        out->outputs=found->outputs;
        for (uint32_t i=0;i<found->outputs;i++) {
            const uint32_t field=found->field[i];
            out->field[i]=field;
            out->at[i]=slot->offsets[__builtin_popcount(slot->stream_mask&((1u<<field)-1u))];
        }
        memcpy(out->tail,found->tail,sizeof out->tail);
        result=SPU_EGPU_PREDEC_HIT;
    }
    __atomic_store_n(&set->busy,0u,__ATOMIC_RELEASE);
    if (result==SPU_EGPU_PREDEC_HIT) SPU_EGPU_ADD(predec_hits,1); else SPU_EGPU_ADD(predec_mismatch,1);
    return result;
}

/* Private to the existing ring owner. Claims a cache slot and a current
 * region writer pin. Hits keep all previous GPU references immutable. */
static int eg_mesh_try_set(eg_mesh_cache *cache, unsigned set_index, uint32_t key,
                           const eg_mesh_layout *map, const uint32_t *layout, uint32_t live,
                           const uint8_t *const inputs[20], uint32_t *word_off, uint32_t *gen,
                           const spu_egpu_snapshot *snapshot, unsigned bucket, uint64_t rejected,
                           const spu_egpu_predec_note *note)
{
    const uint32_t palette_end=layout[7];
    eg_mesh_set *set=&cache->sets[set_index];
    if (__atomic_exchange_n(&set->busy,1u,__ATOMIC_ACQUIRE)) {
        EGPU_MESH_ADD(cache,contention,1);
        return 0;
    }

    /* A reused slot is protected through the full CPU lifetime. Only the
     * renderer advances the generation, after the corresponding GPU fence
     * and after draining old writer pins. No worker waits for a slot. */
    const uint32_t now=spu_egpu_gen();
    int selected=-1, hit=0;
    uint32_t oldest=0;
    const int small=layout[28]-palette_end<=MESH_HALF;
    const unsigned first=cache->packed || small ? 0 : MESH_SMALL;
    const unsigned end=cache->packed ? cache->ways : small ? MESH_SMALL : MESH_WAYS;
    const unsigned bytes=layout[28]-palette_end;
    const unsigned blocks=cache->dense ? (bytes+MESH_DENSE_BLOCK-1)/MESH_DENSE_BLOCK :
                                        (bytes+MESH_BLOCK_BYTES-1)/MESH_BLOCK_BYTES;
    int start=0;
    if (snapshot) {
        /* The borrow forbids replacement even past normal GPU retirement.
         * The final output layout may differ from the prediction. */
        const eg_mesh *slot=&set->slots[snapshot->slot];
        if (slot->count==live && slot->stream_mask==map->mask) {
            hit=1;
            for (unsigned j=0;j<map->n;j++) if (slot->offsets[j]!=map->at[j]) hit=0;
            if (hit) selected=(int)snapshot->slot;
        }
    } else if (cache->dense) {
        if (rejected && rejected==set->revision)
            EGPU_MESH_ADD(cache,rechecks_saved,1);
        else
            selected=eg_dense_lookup(cache,set,key,bucket,live,map,inputs);
        hit=selected>=0;
        if (!hit) selected=eg_dense_space(cache,set,now,blocks,&start);
    } else for (unsigned i=first;i<end;++i) {
        eg_mesh *slot=&set->slots[i];
        uint32_t at=cache->packed ? slot->first_block*MESH_BLOCK_BYTES : eg_mesh_offset(i);
        if (slot->key==key && eg_mesh_match(slot,set->data+at,map,inputs,key,live)) {
            selected=(int)i; hit=1; break;
        }
        const uint32_t age=slot->count ? now-slot->last_gen : UINT32_MAX;
        if (age>=s_nreg && age>oldest && !__atomic_load_n(&slot->readers,__ATOMIC_ACQUIRE)) {
            selected=(int)i; oldest=age;
        }
    }
    if (cache->packed && !cache->dense && !hit && selected>=0) {
        start=eg_mesh_find_run(set,now,blocks);
        if (start<0) selected=-1;
    }
    const uint32_t dynamic=palette_end+map->padded;
    const uint32_t reserved=(dynamic+15u)&~15u;
    if (selected<0 || !spu_egpu_room(reserved)) {
        __atomic_store_n(&set->busy,0u,__ATOMIC_RELEASE);
        return 0;
    }
    uint8_t *p=spu_egpu_alloc(reserved,word_off,gen);
    if (!p) {
        __atomic_store_n(&set->busy,0u,__ATOMIC_RELEASE);
        return 0;
    }
    eg_mesh *slot=&set->slots[selected];
    if (cache->packed && !hit) {
        /* Commit after pinning the writer. A wider replacement can cover
         * multiple retired records. None may remain eligible for a hit. */
        const uint64_t span=eg_mesh_blocks((unsigned)start,blocks);
        for (unsigned i=0;i<end;++i) {
            eg_mesh *old=&set->slots[i];
            if (old->count && (eg_mesh_blocks(old->first_block,old->blocks)&span)) {
                if (cache->dense)
                    set->buckets[old->bucket] &= ~(UINT64_C(1)<<i);
                old->count=0;
                eg_predec_free(cache,old);
            }
        }
        if (cache->dense) {
            slot->bucket=(uint8_t)bucket;
            set->buckets[bucket] |= UINT64_C(1)<<selected;
            ++set->revision;
        }
        slot->first_block=(uint8_t)start;
        slot->blocks=(uint8_t)blocks;
        eg_predec_free(cache,slot);
    }
    const uint32_t offset=cache->packed ? slot->first_block*cache->block_bytes : eg_mesh_offset((unsigned)selected);
    const uint32_t origin=cache->start+(uint32_t)(set->data-cache->mirror)+offset;
    const uint32_t base=*word_off*4u;
    uint32_t h[SPU_EGPU_HDR_WORDS];
    memcpy(h,layout,sizeof h);
    h[29]=palette_end;
    h[6]+=*word_off;
    memcpy(p+sizeof h,inputs[6],palette_end-sizeof h);
    uint32_t cursor=palette_end;
    for (unsigned j=0;j<map->n;j++) {
        const uint32_t width=map->width[j], tail=map->span[j]-width;
        const unsigned k=map->field[j];
        const uint8_t *src=inputs[k];
        if (!hit) {
            if (!j) spu_egpu_record_forget(&slot->weights_proof);
            slot->offsets[j]=map->at[j];
            memcpy(set->data+offset+map->at[j],src,width);
            memcpy(s_upload.ring+origin+map->at[j],src,width);
        }
        if (tail) memcpy(p+cursor,src+width,tail);
        cursor+=tail;
        h[k]=k==7 ? origin : (origin+map->at[j])/4;
    }
    slot->last_gen=*gen;
    slot->key=key;
    slot->count=live;
    slot->stream_mask=map->mask;
    if (note && cache->dense) eg_predec_attach(cache,set_index,(unsigned)selected,map,note);
    __atomic_store_n(&set->busy,0u,__ATOMIC_RELEASE);
    memcpy(s_upload.ring+base,h,sizeof h);
    if (hit) EGPU_MESH_ADD(cache,hits,1); else EGPU_MESH_ADD(cache,inserts,1);
    EGPU_MESH_ADD(cache,original_bytes,layout[28]);
    EGPU_MESH_ADD(cache,upload_bytes,hit ? dynamic : layout[28]);
    return 1;
}

/* A large mesh can occupy a quarter of a dense set. Give these layouts
 * the other halves of the original two sets as overflow destinations.
 * The common small layout still pays for at most two nonblocking probes. */
static unsigned eg_mesh_choices(const eg_mesh_cache *cache, const uint32_t *layout)
{
    return cache->dense && layout[28]-layout[7]>MESH_HALF ? 4u : 2u;
}

static unsigned eg_mesh_choice(const eg_mesh_cache *cache, uint32_t key, unsigned pass)
{
    const unsigned step=(key>>8)|1u;
    const unsigned primary=(key+((pass&1) ? step : 0))&(cache->set_count-1);
    return pass<2 ? primary : primary^(MESH_DENSE_SETS/2);
}

int spu_egpu_store_after_probe(const uint32_t *layout, uint32_t live, const uint8_t *const inputs[20],
                               uint32_t *word_off, uint32_t *gen, const spu_egpu_snapshot *probe)
{
    eg_mesh_cache *cache=s_upload.cache;
    if (!cache) return 0;
    eg_mesh_layout map;
    if (inputs[6] && layout[6]==SPU_EGPU_HDR_WORDS && !layout[29] &&
        eg_mesh_plan(&map,layout,layout[7],live)) {
        for (unsigned j=0;j<map.n;++j) if (!inputs[map.field[j]]) goto decline;
        const uint32_t key=eg_mesh_key(inputs[8],live,map.mask);
        const unsigned bucket=cache->dense ? eg_mesh_bucket(key,&map,inputs) : 0;
        /* On a miss the producer copied every input to its private job.
         * Only equal shapes can inherit the negative result. No pointer
         * into the guest store or lock crosses the deferral boundary. */
        const int checked=cache->dense && probe && !probe->data &&
            probe->binding==s_mesh_binding &&
            probe->key==key && probe->bucket==bucket && probe->live==live && probe->mask==map.mask &&
            probe->rows==layout[2] && probe->directions==layout[3] &&
            (!(map.mask>>17) || probe->attributes==layout[5]);
        const unsigned choices=eg_mesh_choices(cache,layout);
        for (unsigned pass=0;pass<choices;pass++) {
            const unsigned si=eg_mesh_choice(cache,key,pass);
            if (eg_mesh_try_set(cache,si,key,&map,layout,live,inputs,word_off,gen,NULL,bucket,
                                checked ? probe->rejected[pass] : 0,probe ? probe->note : NULL)) return 1;
        }
    }
decline:
    EGPU_MESH_ADD(cache,declines,1);
    EGPU_MESH_ADD(cache,original_bytes,layout[28]);
    EGPU_MESH_ADD(cache,upload_bytes,layout[28]);
    return 0;
}

int spu_egpu_store_resident(const uint32_t *layout, uint32_t live, const uint8_t *const inputs[20],
                            uint32_t *word_off, uint32_t *gen)
{
    return spu_egpu_store_after_probe(layout,live,inputs,word_off,gen,NULL);
}

/* Only borrow already resident streams. A miss cannot allocate a ring
 * region, evict another mesh or wait for a busy set. */
int spu_egpu_snapshot_take(spu_egpu_snapshot *out,const uint32_t *h,uint32_t live,
                           const uint8_t *const inputs[20])
{
    eg_mesh_cache *cache=s_upload.cache;
    eg_mesh_layout map;
    if (out->data) return 0;
    out->binding=0;
    if (!cache || !cache->packed || !eg_mesh_plan(&map,h,h[7],live)) return 0;
    for (unsigned j=0;j<map.n;j++) if (!inputs[map.field[j]]) return 0;
    const uint32_t key=eg_mesh_key(inputs[8],live,map.mask);
    if (cache->dense) {
        memset(out->rejected,0,sizeof out->rejected);
        out->binding=s_mesh_binding;
        out->key=key;
        out->bucket=eg_mesh_bucket(key,&map,inputs);
        out->mask=map.mask;
        out->live=live;
        out->rows=h[2];
        out->directions=h[3];
        out->attributes=h[5];
    }
    const unsigned choices=eg_mesh_choices(cache,h);
    for (unsigned pass=0;pass<choices;pass++) {
        const unsigned si=eg_mesh_choice(cache,key,pass);
        eg_mesh_set *set=&cache->sets[si];
        if (__atomic_exchange_n(&set->busy,1u,__ATOMIC_ACQUIRE)) continue;
        int match=-1;
        if (cache->dense) {
            match=eg_dense_lookup(cache,set,key,out->bucket,live,&map,inputs);
            if (match<0) out->rejected[pass]=set->revision;
        } else for (unsigned i=0;i<MESH_PACKED_WAYS;i++) {
            eg_mesh *slot=&set->slots[i];
            if (slot->key!=key || slot->count!=live) continue;
            const uint8_t *data=set->data+slot->first_block*MESH_BLOCK_BYTES;
            if (!eg_mesh_match(slot,data,&map,inputs,key,live)) continue;
            match=(int)i;
            break;
        }
        if (match>=0) {
            eg_mesh *slot=&set->slots[match];
            __atomic_fetch_add(&slot->readers,1,__ATOMIC_RELAXED);
            *out=(spu_egpu_snapshot){.data=set->data+slot->first_block*cache->block_bytes,
                .binding=s_mesh_binding,.set=si,.slot=(unsigned)match,.key=key};
        }
        __atomic_store_n(&set->busy,0u,__ATOMIC_RELEASE);
        if (out->data) {
            EGPU_MESH_ADD(cache,borrowed,1);
            return 1;
        }
    }
    return 0;
}

void spu_egpu_snapshot_release(spu_egpu_snapshot *s)
{
    if (s->data && s->binding==s_mesh_binding) {
        eg_mesh *slot=&s_upload.cache->sets[s->set].slots[s->slot];
        __atomic_fetch_sub(&slot->readers,1,__ATOMIC_RELEASE);
    }
    s->data=NULL;
    s->binding=0;
}

int spu_egpu_predec_hit_current(const spu_egpu_predec_hit *hit)
{
    return hit->data && hit->binding==s_mesh_binding;
}

int spu_egpu_snapshot_current(const spu_egpu_snapshot *snapshot)
{
    return snapshot->data && snapshot->binding==s_mesh_binding;
}

void spu_egpu_predec_release(spu_egpu_predec_hit *hit)
{
    if (hit->data && hit->binding==s_mesh_binding) {
        eg_mesh *slot=&s_upload.cache->sets[hit->set].slots[hit->slot];
        __atomic_fetch_sub(&slot->readers,1,__ATOMIC_RELEASE);
    }
    hit->data=NULL;
    hit->binding=0;
}

/* The decoded streams are the resident ones by construction; every other stream is compared as a take would.
 * The slot's fields are only stable under the set's flag: a store that hits the pinned slot rewrites them. A set that is busy
 * refuses; the caller then fills the lanes and takes the snapshot as before. */
int spu_egpu_predec_adopt(spu_egpu_snapshot *out, spu_egpu_predec_hit *hit, const uint32_t *h, uint32_t live,
                          const uint8_t *const inputs[20], const uint32_t fields[SPU_EGPU_PREDEC_OUTPUTS])
{
    eg_mesh_cache *cache=s_upload.cache;
    eg_mesh_layout map;
    if (out->data || !hit->data || hit->binding!=s_mesh_binding || !cache || !cache->dense ||
        hit->set>=cache->set_count || hit->slot>=MESH_DENSE_WAYS || !eg_mesh_plan(&map,h,h[7],live)) goto refused;
    eg_mesh_set *const set=&cache->sets[hit->set];
    if (__atomic_exchange_n(&set->busy,1u,__ATOMIC_ACQUIRE)) {
        SPU_EGPU_ADD(predec_adopt_busy,1);
        goto refused;
    }
    eg_mesh *slot=&set->slots[hit->slot];
    int compatible=slot->count==live && slot->stream_mask==map.mask;
    for (unsigned j=0;compatible && j<map.n;j++) if (slot->offsets[j]!=map.at[j]) compatible=0;
    uint32_t decoded=0;
    for (uint32_t i=0;compatible && i<hit->outputs;i++) {
        unsigned j=0;
        while (j<map.n && map.field[j]!=fields[i]) j++;
        if (j==map.n || fields[i]!=hit->field[i] || map.at[j]!=hit->at[i] || (decoded>>fields[i]&1u)) compatible=0;
        else decoded|=1u<<fields[i];
    }
    for (unsigned j=0;compatible && j<map.n;j++) {
        if (decoded>>map.field[j]&1u) continue;
        if (EDGE_PREDEC_MUTATION==3) continue;
        if (!inputs[map.field[j]]) compatible=0;
        else if (map.field[j]==7) compatible=spu_egpu_record_equal(&slot->weights_proof,SPU_EGPU_RECORD_STREAM_WEIGHTS,
                                                                 hit->data+map.at[j],inputs[7],map.width[j]);
        else if (memcmp(hit->data+map.at[j],inputs[map.field[j]],map.width[j])) compatible=0;
    }
    const uint32_t key=slot->key;
    __atomic_store_n(&set->busy,0u,__ATOMIC_RELEASE);
    if (!compatible) goto refused;
    *out=(spu_egpu_snapshot){.data=hit->data,.binding=hit->binding,.set=hit->set,.slot=hit->slot,.key=key};
    hit->data=NULL;
    hit->binding=0;
    EGPU_MESH_ADD(cache,borrowed,1);
    SPU_EGPU_ADD(predec_adopted,1);
    return 1;
refused:
    SPU_EGPU_ADD(predec_adopt_refused,1);
    return 0;
}

int spu_egpu_snapshot_store(const spu_egpu_snapshot *s,const uint32_t *h,uint32_t live,
                            const uint8_t *const inputs[20],uint32_t *word_off,uint32_t *gen)
{
    eg_mesh_cache *cache=s_upload.cache;
    eg_mesh_layout map;
    if (!s->data || s->binding!=s_mesh_binding || !cache || !inputs[6] ||
        h[6]!=SPU_EGPU_HDR_WORDS || h[29] || !eg_mesh_plan(&map,h,h[7],live)) return 0;
    for (unsigned j=0;j<map.n;j++) if (!inputs[map.field[j]]) return 0;
    if (!eg_mesh_try_set(cache,s->set,s->key,&map,h,live,inputs,word_off,gen,s,0,0,s->note)) return 0;
    EGPU_MESH_ADD(cache,reused,1);
    EGPU_MESH_ADD(cache,saved,h[28]-h[7]-map.padded);
    return 1;
}

/* Reassemble the exact contiguous item expected by the renderer's CPU
 * materializer. The original slot is immutable while its region is alive. */
void spu_egpu_unpack_resident(uint32_t *h, const uint8_t *ring, uint32_t base,
                             uint8_t *copy, uint32_t live)
{
    const uint32_t palette_end=h[29];
    eg_mesh_layout map;
    if (!eg_mesh_plan(&map,h,palette_end,live)) abort(); /* corrupt private header */
    memcpy(copy,ring+base,palette_end);
    uint32_t cursor=palette_end;
    for (unsigned j=0;j<map.n;++j) {
        const uint32_t width=map.width[j], tail=map.span[j]-width;
        const unsigned k=map.field[j];
        const uint32_t addr=k==7 ? h[k] : 4*h[k];
        const uint32_t offset=palette_end+map.at[j];
        memcpy(copy+offset,ring+addr,width);
        if (tail) memcpy(copy+offset+width,ring+base+cursor,tail);
        cursor+=tail;
        h[k]=k==7 ? base+offset : (base+offset)/4;
    }
    h[29]=0;
    memcpy(copy,h,MESH_HEADER_BYTES);
}
