/* Included after the normal Edge staging functions and fast draw checks.
 * Both jobs would be in the same pre-draw dispatch. Identical read-only
 * ring inputs, source span and slot writes yield identical position rows. */
static int vk_eg_position_pair_equal(const u32* older, const u32* newer, VkDeviceSize offset)
{
    if (newer[3]!=offset || (older[3]%VK_EG_POSITION_STRIDE) ||
        older[3]+(u64)older[2]*older[4]>offset) return 0;
    for (unsigned i=0;i<VK_EG_QUEUE_WORDS;i++)
        if (i!=3 && older[i]!=newer[i]) return 0;
    return 1;
}

/* Keep the optional queue lookup out of the ordinary staging call sites. */
static __attribute__((noinline)) VkDeviceSize vk_eg_stage_position(
        const void* vertices, VkDeviceSize voff, u32 count, VkDeviceSize bytes)
{
    vk_eg_slot* slot=&s_vkeg.s[s_fif_cur];
    const rsx_be_edge_job* job=&s_vkeg.pend[0];
    const u32 previous=slot->nj;
    const u32 groups=(count+63u)/64u;
    if (!s_vkeg.skip_owned_rows || s_vkeg.pre_failed ||
        s_fdb.verify || s_fdb.stream>=2 || s_fdc.on ||
        previous>=VK_EG_JOBS || slot->ng>VK_EG_GROUPS || groups>VK_EG_GROUPS-slot->ng ||
        s_batch.varena.size>s_vkeg.max_range ||
        !vk_eg_pure_position(job,count,voff,bytes,s_batch.varena.size)) {
        vk_stage_batched_vertices(vertices,voff,count,VK_EG_POSITION_STRIDE,bytes);
        return voff;
    }

    vk_eg_reuse_stats* stats=&s_vkeg.reuse;
    stats->candidates++;
    const u32 hash=vk_eg_position_hash(job);
    u32* hint=&slot->positions.recent[hash & (VK_EG_HINTS-1u)];
    u32* queued=(u32*)slot->jobs.ptr;
    const u32* prior=vk_eg_position_match(job,hash,*hint,queued,previous,(u32)voff,(u32)bytes);
    u32* next=queued+VK_EG_QUEUE_WORDS*previous;
    if (prior) stats->matches++;
    if (s_vkeg.reuse_mode==VK_EG_REUSE) {
        s_vkeg.take=0;
        s_vkeg.draws++;
        s_vkeg.row_candidates+=bytes;
        s_vkeg.rows_skipped++;
        s_vkeg.row_bytes+=bytes;
        if (prior) {
            /* The reservation stays consumed. Neither the arena cursor nor
             * any future draw can overwrite the earlier output. */
            stats->reused++;
            stats->rows+=count;
            stats->groups+=groups;
            return prior[3];
        }
        vk_eg_position_words(next,job,(u32)voff);
        vk_eg_append_groups(slot,count,groups);
        slot->nj++;
        s_vkeg.jobs++;
        *hint=vk_eg_position_hint(hash,previous);
        return voff;
    }

    u32 expected[VK_EG_QUEUE_WORDS];
    vk_eg_position_words(expected,job,(u32)voff);
    const unsigned long long owned=s_vkeg.rows_skipped;
    vk_stage_batched_vertices(vertices,voff,count,VK_EG_POSITION_STRIDE,bytes);
    const int appended=slot->nj==previous+1u;
    stats->encoded++;
    if (prior) stats->checked++;
    if (!appended || s_vkeg.rows_skipped!=owned+1u || memcmp(expected,next,sizeof expected) ||
        (prior && !vk_eg_position_pair_equal(prior,next,voff))) stats->different++;
    if (appended) *hint=vk_eg_position_hint(hash,previous);
    return voff;
}

static inline __attribute__((always_inline)) VkDeviceSize vk_stage_draw_vertices(
        const void* vertices, VkDeviceSize voff, u32 vertex_count, u32 stride, VkDeviceSize vbytes)
{
    if (s_vkeg.reuse_mode && stride==VK_EG_POSITION_STRIDE && s_vkeg.take==1)
        return vk_eg_stage_position(vertices,voff,vertex_count,vbytes);
    vk_stage_batched_vertices(vertices,voff,vertex_count,stride,vbytes);
    return voff;
}
