/* The reference buffers still contain every mesh. Each active chunk only
 * contains the geometry that belongs to it, so a missed bind loses pixels. */
static void reject_changes(const rsx_be_shadow_group* valid)
{
    rsx_be_shadow_binding bad[4];
    rsx_be_shadow_group group = *valid;
    s_vk.shadow_rebind = vk_sl_rebind_configure("0");
    assert(!s_vk_shadow_ops.group(NULL, &group));
    s_vk.shadow_rebind = vk_sl_rebind_configure("1");
    assert(s_vk_shadow_ops.can_rebind && s_vk_shadow_ops.can_rebind(NULL));
    group.vertex_buffer = 4;
    assert(!s_vk_shadow_ops.group(NULL, &group));
    group = *valid;
    group.index_buffer = UINT32_MAX;
    assert(!s_vk_shadow_ops.group(NULL, &group));
    group = *valid;
    group.change_count = 0;
    group.changes = NULL;
    s_vb.nchunks = 2;
    group.vertex_buffer = 2;
    assert(!s_vk_shadow_ops.group(NULL, &group));
    s_vb.nchunks = 5;
    group.index_buffer = 4;
    group.vertex_buffer = valid->vertex_buffer;
    assert(!s_vk_shadow_ops.group(NULL, &group));
    group = *valid;
    group.changes = NULL;
    assert(!s_vk_shadow_ops.group(NULL, &group));
    group.changes = bad;
    group.change_count = group.draw_count;
    assert(!s_vk_shadow_ops.group(NULL, &group));
    group.change_count = 4;
    for (unsigned i = 0; i < 7; ++i) {
        memcpy(bad, valid->changes, sizeof bad);
        if (i == 0) bad[0].first_draw = 0;
        if (i == 1) bad[3].first_draw = group.draw_count;
        if (i == 2) bad[2].first_draw = bad[1].first_draw;
        if (i == 3) bad[3].first_draw = bad[2].first_draw - 1;
        if (i == 4) bad[3].vertex_buffer = UINT32_MAX;
        if (i == 5) bad[3].index_buffer = s_vb.nchunks;
        if (i == 6) bad[2].index_buffer = 4; /* In range, released chunk. */
        assert(!s_vk_shadow_ops.group(NULL, &group));
    }
    assert(!direct_calls && !indirect_calls && !vb_binds && !ib_binds && !pipelines && !descriptors);
    assert(s_batch.ucur == PACK_START && !s_batch.draws && !s_batch.merged && !s_vk.shadow_shared.groups);
}

static void check_rebinds(mdi_rig *g, VkPipeline prepass, VkPipeline colours, VkPipeline compare,
                          VkPipeline list_colours, VkPipeline list_compare)
{
    scene s = {0};
    prepare(g, &s, 14, 2);
    u8 expected[PIXELS], actual[PIXELS];
    mdi_rig_begin_pass(g);
    plain(g, &s, s_fdt.pipe);
    mdi_rig_end_pass_and_read(g, expected);
    assert(mdi_rig_distinct_colours(expected) >= s.group.instances + 1);
    mdi_rig_buffer bank[4];
    for (unsigned b = 0; b < 4; ++b) {
        bank[b] = mdi_rig_make_buffer(g, MDI_RIG_BUFFER_BYTES,
            (b & 1) ? VK_BUFFER_USAGE_INDEX_BUFFER_BIT : VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
        memset(bank[b].mapped, 0, MDI_RIG_BUFFER_BYTES);
    }
    rsx_be_shadow_binding changes[] = {{3,2,1}, {4,2,3}, {8,0,1}, {12,0,3}};
    s.group.changes = changes;
    s.group.change_count = 4;
    for (u32 c = 0; c < s.group.draw_count; ++c) {
        unsigned v = c >= 3 && c < 8 ? 2 : 0;
        unsigned b = (c >= 4 && c < 8) || c >= 12 ? 3 : 1;
        unsigned vo = s.draws[c].vertex_offset * MDI_RIG_VERTEX_STRIDE;
        unsigned io = s.draws[c].first_index * sizeof(u32);
        memcpy((u8 *)bank[v].mapped + vo, (u8 *)g->vertices.mapped + vo, 4 * MDI_RIG_VERTEX_STRIDE);
        memcpy((u8 *)bank[b].mapped + io, (u8 *)g->indices.mapped + io, s.draws[c].index_count * sizeof(u32));
    }
    for (unsigned packing = 0; packing < 3; ++packing) for (unsigned indirect = 0; indirect < 3; ++indirect) {
        const char mode[2] = {(char)('0'+indirect), 0};
        for (int z = 0; z < 2; ++z) {
            mdi_rig_begin_pass(g);
            if (z) plain(g, &s, prepass);
            setup_group(g, mode, z ? compare : colours);
            shared_pipeline = z ? list_compare : list_colours;
            s_vk.shadow_shared = (vk_sl_shared){.mode = packing};
            s_vb.nchunks = 5;
            for (unsigned b = 0; b < 4; ++b) s_vb.chunk[b].buf = bank[b].buffer;
            reject_changes(&s.group);
            s_vk.shadow_rebind = vk_sl_rebind_configure("1");
            assert(s_vk_shadow_ops.group(NULL, &s.group));
            assert(pipelines == 2 && descriptors == 2 && vb_binds == 3 && ib_binds == 4);
            assert(s_vk.shadow_rebind.groups == 1 && s_vk.shadow_rebind.ranges == 5);
            assert(s_vk.shadow_rebind.same_vertex == 2 && s_vk.shadow_rebind.same_index == 1);
            assert(direct_calls == (indirect ? 3u : 14u) && indirect_calls == (indirect ? 3u : 0u));
            assert(s_vk.shadow_indirect.compared == (indirect == 2 ? 11u : 0u) && !s_vk.shadow_indirect.differ);
            assert(s_vk.shadow_indirect.short_groups == (indirect ? 2u : 0u));
            assert(s_batch.ucur == PACK_START + 16u * (packing ? 3 + 4*28 : 7*28) + (indirect ? 20*11 : 0));
            mdi_rig_end_pass_and_read(g, actual);
            assert(!mdi_rig_differing_pixels(expected, actual));
        }
    }
    /* A plausible but mistimed transition passes shape checks and changes the picture. */
    changes[0].first_draw = 2;
    mdi_rig_begin_pass(g);
    plain(g, &s, prepass);
    setup_group(g, "2", compare);
    shared_pipeline = list_compare;
    s_vk.shadow_shared = vk_sl_shared_configure("2");
    s_vk.shadow_rebind = vk_sl_rebind_configure("1");
    s_vb.nchunks = 4;
    for (unsigned b = 0; b < 4; ++b) s_vb.chunk[b].buf = bank[b].buffer;
    assert(s_vk_shadow_ops.group(NULL, &s.group));
    mdi_rig_end_pass_and_read(g, actual);
    assert(mdi_rig_differing_pixels(expected, actual));
    changes[0].first_draw = 3;
    /* Two objects in different ranges cover the same samples at exactly
     * equal depth. LESS must retain the first marker, even with indirect. */
    const unsigned front = 4, back = 8;
    u8* rows = g->arena.mapped;
    memcpy(rows + VS_STRIDE*back + 256*16, rows + VS_STRIDE*front + 256*16, 8);
    memcpy(rows + VS_STRIDE*back + 259*16, rows + VS_STRIDE*front + 259*16, 4);
    s.matrices[back][0] = s.matrices[front][0];
    s.matrices[back][1] = s.matrices[front][1];
    s.matrices[back][12] = s.matrices[front][12];
    mdi_rig_begin_pass(g);
    plain(g, &s, s_fdt.pipe);
    mdi_rig_end_pass_and_read(g, expected);
    mdi_rig_begin_pass(g);
    setup_group(g, "2", colours);
    shared_pipeline = list_colours;
    s_vk.shadow_shared = vk_sl_shared_configure("2");
    s_vk.shadow_rebind = vk_sl_rebind_configure("1");
    s_vb.nchunks = 4;
    for (unsigned b = 0; b < 4; ++b) s_vb.chunk[b].buf = bank[b].buffer;
    assert(s_vk_shadow_ops.group(NULL, &s.group));
    mdi_rig_end_pass_and_read(g, actual);
    assert(!mdi_rig_differing_pixels(expected, actual));
    rsx_be_shadow_draw swap = s.draws[2];
    s.draws[2] = s.draws[4];
    s.draws[4] = swap;
    mdi_rig_begin_pass(g);
    plain(g, &s, s_fdt.pipe);
    mdi_rig_end_pass_and_read(g, actual);
    assert(mdi_rig_differing_pixels(expected, actual));
    for (unsigned b = 0; b < 4; ++b) {
        drop_buffer(g, &bank[b]);
        s_vb.chunk[b].buf = VK_NULL_HANDLE;
    }
    s_vk.shadow_rebind = (vk_sl_rebind){0};
}
