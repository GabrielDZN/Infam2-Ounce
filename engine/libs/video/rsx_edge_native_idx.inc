/* ---- (edge-native) the index list of a native segment (rsx_edge_native.inc) --------------------------------------------------
 * Included by rsx_edge_idx.inc, which owns s_ix. The stamp sits at element 0 of the index array. Such a list is claimed like a slot
 * of the index store, or written into guest memory; it never goes on to the store's overlap query, and its view is released through
 * spu_emesh_index_release, never through a spu_eidx_* call. */

static int eng_en_write_index(const u8* head, u32 ea)
{
    if (!spu_emesh_materialize_index(head, ea, vm_base + ea)) { eng_en_lost(); return 0; }
    spu_emesh_count(SPU_EMESH_C_LISTS_REAL, 1);
    rsx_hash_epoch_bump(RSX_HE_GUEST_WRITE);
    return 1;
}

/* 1 = element 0 of the index array holds a native stamp, and the list was claimed or written here. A draw may claim it only from its
 * first index and only as far as the list goes. */
static int eng_en_ix_begin(const rsx_vertex_layout_plan* layout, int allow_remap)
{
    if (!dc.n_idx || !vm_base) return 0;
    rsx_dsp_index_array ia;
    rsx_dsp_get_index_array(&g.rsx, &ia);
    const u32 ia_loc = ia.location ? RSX_LOCATION_MAIN : RSX_LOCATION_LOCAL;
    const u8* head = eng_guest_ptr(NULL, ia_loc, ia.offset, SPU_EMESH_STAMP_BYTES);
    if (!head || !spu_emesh_is_index_stamp(head)) return 0;
    if (s_en.lost) return 1;
    const u32 ea = (u32)(head - vm_base);
    if (__builtin_expect(!s_ix.ready, 0)) eng_ix_ready(spu_eidx_mode());
    spu_emesh_stamp stamp;
    memcpy(&stamp, head, sizeof stamp);
    const u32 listed = stamp.w[1] & 0xFFFFu;
    if (eng_ix_draw_may_claim(layout, allow_remap, &ia) && !dc.idx[0].first && dc.idx[0].count <= listed &&
        eng_guest_ptr(NULL, ia_loc, ia.offset, dc.idx[0].count * (u32)sizeof(u16)))
        s_ix.claim_ok = 1;
    else
        eng_en_write_index(head, ea);
    return 1;
}

/* eng_ix_open for a native stamp: the list's bytes, held until eng_en_ix_close, or NULL and the draw is dropped */
static const u8* eng_en_ix_open(const u8* run, u32 count)
{
    const u32 ea = (u32)(run - vm_base);
    spu_eidx_view view;
    spu_emesh_entry* hold = NULL;
    if (!spu_emesh_index_view(run, ea, &view, &hold)) { eng_en_lost(); return NULL; }
    if (count > view.count) {
        const int written = eng_en_write_index(run, ea);
        spu_emesh_index_release(hold);
        return written ? run : NULL;
    }
    s_en.list_hold = hold;
    s_en.list_open = 1;
    s_ix.view = view;
    s_ix.open = 1;
    spu_emesh_count(SPU_EMESH_C_LISTS, 1);
    return view.bytes;
}

static int eng_en_ix_close(void)
{
    if (!s_en.list_open) return 0;
    spu_emesh_index_release(s_en.list_hold);
    s_en.list_open = 0;
    s_ix.open = 0;
    return 1;
}
