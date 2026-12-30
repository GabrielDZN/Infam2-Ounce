/* A hint is local to this slot and submission. Only an eligible, unmarked
 * command is inserted. Recheck the actual queued words before using it. */
static inline int vk_eg_match_dual(vk_eg_slot* slot,const rsx_be_edge_job* job,const u32* incoming)
{
    vk_eg_dual_stats* stats=&s_vkeg.dual;
    stats->candidates++;
    const u32 hash=vk_eg_position_hash(job);
    u32* hint=&slot->positions.recent[hash&(VK_EG_HINTS-1u)];
    const u32 prior=(*hint&UINT16_MAX)-1u;
    if (prior<slot->nj && !((*hint^hash)>>16)) {
        u32* queued=(u32*)slot->jobs.ptr+prior*VK_EG_DUAL_WORDS;
        u32 copy[VK_EG_DUAL_WORDS];
        const int check=s_vkeg.dual_mode==VK_EG_DUAL_CHECK;
        if (check) memcpy(copy,queued,sizeof copy);
        if (vk_eg_dual_encode(check?copy:queued,incoming,s_batch.varena.size)) {
            *hint=0;
            stats->pairs++;
            stats->rows+=job->count;
            stats->groups+=(job->count+63u)/64u;
            if (check) {
                stats->checked++;
                if (!vk_eg_dual_equivalent(copy,queued,incoming)) stats->different++;
                return 0;
            }
            stats->merged++;
            return 1;
        }
    }
    *hint=vk_eg_position_hint(hash,slot->nj);
    return 0;
}

/* A pure position never needs the material parser, partial copy or
 * arbitrary slot coverage loop. Keep the same reservation and counts. */
static inline int vk_eg_dual_position(vk_eg_slot* slot,VkDeviceSize offset,u32 count)
{
    const rsx_be_edge_job* job=s_vkeg.pend;
    const VkDeviceSize bytes=(u64)count*VK_EG_POSITION_STRIDE;
    const u32 groups=(count+63u)/64u;
    if (!s_vkeg.skip_owned_rows || s_vkeg.pre_failed || s_vkeg.reuse_mode ||
        count>UINT16_MAX || job->v0>UINT16_MAX || slot->nj>=VK_EG_JOBS ||
        slot->ng>VK_EG_GROUPS || groups>VK_EG_GROUPS-slot->ng || s_batch.varena.size>UINT32_MAX ||
        !vk_eg_pure_position(job,count,offset,bytes,s_batch.varena.size)) return 0;
    u32* next=(u32*)slot->jobs.ptr+slot->nj*VK_EG_DUAL_WORDS;
    vk_eg_position_words(next,job,(u32)offset);
    if (!vk_eg_match_dual(slot,job,next)) {
        vk_eg_append_groups(slot,count,groups);
        slot->nj++;
        s_vkeg.jobs++;
    }
    s_vkeg.draws++;
    s_vkeg.row_candidates+=bytes;
    s_vkeg.rows_skipped++;
    s_vkeg.row_bytes+=bytes;
    return 1;
}

static inline int vk_eg_dual_material(vk_eg_slot* slot,const rsx_be_edge_job* job,
        VkDeviceSize offset,u32 stride,u32 vertices,const u32* incoming)
{
    if (!s_vkeg.skip_owned_rows || s_vkeg.pre_failed || s_vkeg.reuse_mode ||
        job->hdr==RSX_GPU_RECORD || job->row0 || job->count!=vertices ||
        !vertices || vertices>UINT16_MAX || job->v0>UINT16_MAX ||
        job->spec[0]!=VK_EG_DUAL_POSITION || offset>UINT32_MAX ||
        ((offset|stride)&(VK_EG_DUAL_ALIGN-1u)) || stride<2u*VK_EG_DUAL_ALIGN ||
        stride>VK_EG_DUAL_MATERIAL_MAX || s_batch.varena.size>UINT32_MAX) return 0;
    return vk_eg_match_dual(slot,job,incoming);
}
