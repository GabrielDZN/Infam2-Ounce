/* ---- (edge-idx) PS3_EDGE_IDX_GPU ---------------------------------------------------------------------------------------------
 * Included by rsx_draw_engine.c. With the switch on, an Edge segment's index PUT carries a 16-byte stamp in place of the list: the
 * list itself is a slot in the SPU thread's store (engine/runtime/spu/spu_edge_idx.h) and guest memory past the stamp is whatever
 * the ring held before. This file makes sure no read of those bytes ever happens:
 *   - dc_fetch begins (eng_ix_begin): a draw's index range that overlaps a live slot either takes the slot (a draw of an Edge GPU
 *     item, in the one form the direct decoder would have taken) or has every slot it overlaps written into guest memory first;
 *   - the index loop reads the slot's bytes in place of the ring (eng_ix_open) and, when it can, takes the draw's references from a
 *     content-keyed entry (rsx_edge_idx_list.h) instead of decoding the list again: eng_ix_apply, the references and the occurrence
 *     map the direct decoder gives for the same bytes;
 *   - sink_end binds the entry's resident GPU index buffer (eng_ix_ibuf) from its second use, so the draw's indices are not copied
 *     into the index arena either.
 * A resident list is used only after a byte-for-byte compare of its stored copy with the slot (rsx_edge_idx_find), so the content hash
 * only chooses where to look.
 * Mode 2 changes nothing the draw sees: the PUT carried the real bytes, each read is compared with the slot stored for it, and the
 * resident list the slot's key finds (built from the slot when there is none, as mode 1 would) is compared with the bytes the draw
 * really reads (eng_ix_check_resident). The draw always uses the real bytes. */
#include "rsx_edge_idx_list.h"

enum {
    ENG_IX_IBUF_USES = 2,
    ENG_IX_MISMATCH_DETAILS = 8,
    ENG_IX_REPORT_EVERY_DRAWS = 1 << 16,
};
#define ENG_IX_BYTE_BUDGET (8ull << 20)
#define ENG_IX_GPU_BUDGET (3ull << 20)   /* leave headroom for other users of the persistent buffer */

static struct {
    rsx_edge_idx_table table;
    int ready, dedup, claim_ok, open;
    spu_eidx_view view;
    rsx_edge_idx_entry* cur;
    rsx_vertex_ref* check_refs;
    unsigned long long reads_overlapping, claimed, list_hits, list_built, list_declined, ibuf_draws, materialized_reads, unstamped_overlaps,
        stamp_lost, compared, mismatches, stamp_unclaimed, draws, check_lookups, check_found, check_built, check_compared, check_disagreements;
} s_ix;

static void eng_ix_release_ibuf(void* user, u32 ibuf) { (void)user; g.be->vbuf_release(g.be->user, ibuf); }
static u32 eng_ix_create_ibuf(void* user, const void* data, u32 bytes) { (void)user; return g.be->vbuf_create(g.be->user, data, bytes); }

static void eng_ix_ready(int mode)
{
    s_ix.table.bytes_limit = ENG_IX_BYTE_BUDGET;
    s_ix.table.ibuf_limit = ENG_IX_GPU_BUDGET;
    s_ix.table.release_ibuf = eng_ix_release_ibuf;
    s_ix.dedup = getenv("PS3RECOMP_ENG_DEDUP") != NULL;
    s_ix.ready = 1;
    fprintf(stderr, "[edge-idx] renderer, mode %d: %s\n", mode,
            mode == SPU_EIDX_CHECK ? "each index read is compared with the slot stored for it and with the resident list its key finds; the draw uses the real bytes"
                                   : "stamped index lists are taken from their slots, a resident list only after a byte compare with its slot; a resident GPU index buffer from the second use");
}

static void eng_replay_capture_init(void);

/* The draw in the one form whose indices the direct decoder remaps from a run of 16-bit triangle indices (dc_decode_direct with
 * implicit ranges), where the resident list gives the same references and the same occurrence map: a draw of an Edge GPU item's
 * vertexes, one batch, no array packets, no restart index, not captured for replay. */
static int eng_ix_draw_may_claim(const rsx_vertex_layout_plan* layout, int allow_remap, const rsx_dsp_index_array* ia)
{
    if (__builtin_expect(s_replay_capture_enabled < 0, 0)) eng_replay_capture_init();
    return s_eg.touch && dc.n_idx == 1 && !dc.n_arr && !dc.inl && dc.fetch_ok && allow_remap && layout->stride && !ia->is_u32 &&
           !rsx_dsp_restart_index_enabled(&g.rsx, ia->is_u32) && g.rsx.current_primitive == RSX_PRIMITIVE_TRIANGLES &&
           g.index_bounds_enabled && !s_ix.dedup && g.direct_remap_enabled && !eng_ds_enabled() && g.implicit_range_enabled &&
           eng_fetch_fast_on() && g.direct_triangle_indices_enabled && s_replay_capture_enabled == 0 && s_rr_on == 0 && g.be->edge_jobs;
}

#include "rsx_edge_native_idx.inc"   /* PS3_EDGE_NATIVE_JOB */

static void eng_ix_compare(const u8* run, u32 ea, u32 bytes, const spu_eidx_view* view)
{
    const u32 lo = ea > view->ea ? ea : view->ea;
    const u32 end_of_read = ea + bytes, end_of_slot = view->ea + view->size;
    const u32 hi = end_of_read < end_of_slot ? end_of_read : end_of_slot;
    if (hi <= lo) return;
    s_ix.compared++;
    if (!memcmp(view->bytes + (lo - view->ea), run + (lo - ea), hi - lo)) return;
    if (s_ix.mismatches++ < ENG_IX_MISMATCH_DETAILS)
        fprintf(stderr, "[edge-idx] MISMATCH: read of %u bytes at 0x%08X differs from the slot of %u bytes at 0x%08X (hash %016llX)\n",
                bytes, ea, view->size, view->ea, (unsigned long long)view->hash);
}

/* Check mode: the resident list the slot's content key finds (built from the slot when there is none, as mode 1 does) against the
 * bytes the draw reads. A key that finds a list other than the one in the ring is a disagreement: the entry is dropped, as
 * rsx_edge_idx_find drops it in mode 1. Nothing here reaches the draw. */
static void eng_ix_check_resident(const u8* run, u32 ea, u32 bytes, u32 index_bytes, const spu_eidx_view* view)
{
    const u32 count = bytes / RSX_EDGE_IDX_SOURCE_BYTES_PER_INDEX;
    if (index_bytes != RSX_EDGE_IDX_SOURCE_BYTES_PER_INDEX || view->ea != ea || count < 2u || count > view->count) return;
    s_ix.check_lookups++;
    rsx_edge_idx_entry* e = rsx_edge_idx_probe(&s_ix.table, view->hash, count, g.frames);
    if (e) {
        s_ix.check_found++;
    } else {
        if (!s_ix.check_refs) s_ix.check_refs = (rsx_vertex_ref*)malloc((size_t)RSX_EDGE_IDX_MAX_INDICES * sizeof(rsx_vertex_ref));
        if (!s_ix.check_refs) return;
        e = rsx_edge_idx_build(&s_ix.table, view->hash, view->bytes, count, g.frames, s_ix.check_refs);
        if (!e) return;
        s_ix.check_built++;
    }
    s_ix.check_compared++;
    if (!memcmp(e->bytes, run, bytes)) return;
    if (s_ix.check_disagreements++ < ENG_IX_MISMATCH_DETAILS) {
        u32 first_difference = 0;
        while (first_difference < bytes && e->bytes[first_difference] == run[first_difference]) first_difference++;
        fprintf(stderr, "[edge-idx] RESIDENT DISAGREES: the list that key %016llX (%u indices) finds differs from the %u bytes read at 0x%08X "
                        "(first difference at byte +0x%X)\n", (unsigned long long)view->hash, count, bytes, ea, first_difference);
    }
    rsx_edge_idx_free_entry(&s_ix.table, e);
}

/* Every slot a read overlaps is stamped in guest memory (made real) or stale (forgotten): only a claimable read keeps its slot. */
static void eng_ix_make_real(spu_eidx_view* views, unsigned n)
{
    for (unsigned i = 0; i < n; i++) {
        if (views[i].stamped && spu_eidx_is_stamp(vm_base + views[i].ea)) {
            if (spu_eidx_materialize(&views[i], vm_base + views[i].ea)) s_ix.materialized_reads++;
            rsx_hash_epoch_bump(RSX_HE_GUEST_WRITE);
        } else {
            spu_eidx_revoke(views[i].id);
            s_ix.unstamped_overlaps++;
        }
        spu_eidx_release(&views[i]);
    }
}

static void eng_ix_begin(const rsx_vertex_layout_plan* layout, int allow_remap)
{
    s_ix.claim_ok = 0;
    s_ix.cur = NULL;
    if (__builtin_expect(s_en.on, 0) && eng_en_ix_begin(layout, allow_remap)) return;
    const int mode = spu_eidx_mode();
    if (__builtin_expect(mode == SPU_EIDX_OFF || !dc.n_idx || !vm_base || !spu_eidx_any_live(), 1)) return;
    if (__builtin_expect(!s_ix.ready, 0)) eng_ix_ready(mode);
    rsx_dsp_index_array ia;
    rsx_dsp_get_index_array(&g.rsx, &ia);
    const u32 esz = ia.is_u32 ? 4u : 2u;
    const u32 ia_loc = ia.location ? RSX_LOCATION_MAIN : RSX_LOCATION_LOCAL;
    const int may_claim = mode == SPU_EIDX_ON && eng_ix_draw_may_claim(layout, allow_remap, &ia);
    for (u32 b = 0; b < dc.n_idx; b++) {
        const u64 start = (u64)ia.offset + (u64)dc.idx[b].first * esz, bytes = (u64)dc.idx[b].count * esz;
        if (!bytes || start + bytes > 0x100000000ull) continue;
        const u8* run = eng_guest_ptr(NULL, ia_loc, (u32)start, (u32)bytes);
        if (!run) continue;
        const u32 ea = (u32)(run - vm_base);
        spu_eidx_view views[SPU_EIDX_MAX_VIEWS];
        const unsigned n = spu_eidx_overlaps(ea, ea + (u32)bytes, views, SPU_EIDX_MAX_VIEWS);
        if (mode == SPU_EIDX_CHECK) {
            if (spu_eidx_is_stamp(run)) s_ix.stamp_unclaimed++;
            for (unsigned i = 0; i < n; i++) {
                eng_ix_compare(run, ea, (u32)bytes, &views[i]);
                eng_ix_check_resident(run, ea, (u32)bytes, esz, &views[i]);
                spu_eidx_release(&views[i]);
            }
            s_ix.reads_overlapping += n != 0;
            continue;
        }
        if (!n) {
            if (spu_eidx_is_stamp(run)) { s_ix.stamp_lost++; dc.fetch_ok = 0; }
            continue;
        }
        s_ix.reads_overlapping++;
        if (may_claim && n == 1 && views[0].stamped && views[0].ea == ea && bytes <= (u64)views[0].count * sizeof(u16) && spu_eidx_is_stamp(run)) {
            s_ix.claim_ok = 1;
            spu_eidx_release(&views[0]);
            continue;
        }
        eng_ix_make_real(views, n);
        if (n == SPU_EIDX_MAX_VIEWS) {spu_eidx_materialize_range(ea, ea + (u32)bytes, vm_base); rsx_hash_epoch_bump(RSX_HE_GUEST_WRITE); }
    }
}

/* The index loop is about to read `count` indices at `run` (the ring): the slot's bytes in their place, or NULL (the draw is dropped:
 * a stamp whose slot is gone holds no list at all). A list shorter than the read is written into guest memory instead: its hash does
 * not cover the bytes past its own count. */
static const u8* eng_ix_open(const u8* run, u32 count)
{
    if (__builtin_expect(s_en.on, 0) && spu_emesh_is_index_stamp(run)) return eng_en_ix_open(run, count);
    const u32 ea = (u32)(run - vm_base);
    spu_eidx_view view;
    if (!spu_eidx_stamp_view(run, ea, &view)) {
        if (!spu_eidx_is_stamp(run)) return run;
        s_ix.stamp_lost++;
        dc.fetch_ok = 0;
        return NULL;
    }
    if (count <= view.count) {
        s_ix.view = view;
        s_ix.open = 1;
        s_ix.claimed++;
        return view.bytes;
    }
    if (spu_eidx_materialize(&view, vm_base + ea)) s_ix.materialized_reads++;
    rsx_hash_epoch_bump(RSX_HE_GUEST_WRITE);
    spu_eidx_release(&view);
    return run;
}

static void eng_ix_close(void)
{
    if (!s_ix.open) return;
    if (__builtin_expect(s_en.on, 0) && eng_en_ix_close()) return;
    spu_eidx_release(&s_ix.view);
    s_ix.open = 0;
}

/* dc_decode_direct, first: the references of an opened list from its content-keyed entry, the span of the ranged remap as the
 * decoder returns it (0 = it decodes the slot's bytes as before). dc.refs already holds room for `count`. */
static u32 eng_ix_apply(u32 count, u32 base, rsx_vertex_ref_bounds* bounds)
{
    if (!s_ix.open || count < 2u || count > dc.ref_remap.occurrence_capacity || !dc.ref_remap.occurrence_to_unique) return 0;
    s_ix.table.check_serials = spu_eidx_share_mode() == SPU_EIDX_CHECK;
    rsx_edge_idx_entry* e = rsx_edge_idx_find(&s_ix.table, s_ix.view.hash, s_ix.view.bytes, count, s_ix.view.serial, g.frames);
    if (e) s_ix.list_hits++;
    else if ((e = rsx_edge_idx_build(&s_ix.table, s_ix.view.hash, s_ix.view.bytes, count, g.frames, dc.refs))) {
        e->serial = s_ix.view.serial;
        s_ix.list_built++;
    }
    else { s_ix.list_declined++; return 0; }
    const u32 span = rsx_edge_idx_refs(e, base, dc.refs, bounds, &dc.refs_lazy);
    dc.borrowed_indices = e->map;
    if (dc.refs_lazy) { dc.implicit_range = 1; dc.lazy_base = base; }
    g.direct_remap_indices += count;
    if (!bounds->low) g.direct_remap_zero_based += count;
    if (++g.direct_remap_draws == 1 || !(g.direct_remap_draws % 65536u))
        fprintf(stderr, "[direct-remap] draws=%llu indices=%llu zero_based_indices=%llu sparse_indices=%llu\n",
                (unsigned long long)g.direct_remap_draws, (unsigned long long)g.direct_remap_indices,
                (unsigned long long)g.direct_remap_zero_based, (unsigned long long)g.direct_remap_sparse);
    s_ix.cur = e;
    return span;
}

/* sink_end: the resident GPU index buffer of this draw's list, 0 = the indices go through the arena as ever */
static u32 eng_ix_ibuf(int indexed, u32 n_draw)
{
    const rsx_edge_idx_entry* e = s_ix.cur;
    if (!e || !indexed || dc.vbuf || n_draw != e->count || dc.borrowed_indices != e->map || !g.be->draw_vertices_ib) return 0;
    return e->ibuf;
}

/* sink_end, after the draw: the second use of a list makes its buffer */
static void eng_ix_after_draw(u32 n_draw, u32 used_ibuf)
{
    rsx_edge_idx_entry* e = s_ix.cur;
    s_ix.cur = NULL;
    if (!e) return;
    s_ix.draws++;
    s_ix.ibuf_draws += used_ibuf != 0;
    const int can_make = !dc.vbuf && n_draw == e->count && dc.borrowed_indices == e->map && g.be->vbuf_create && g.be->vbuf_release &&
                         g.be->draw_vertices_ib;
    rsx_edge_idx_use(&s_ix.table, e, ENG_IX_IBUF_USES, can_make ? eng_ix_create_ibuf : NULL);
    if (!(s_ix.draws & (ENG_IX_REPORT_EVERY_DRAWS - 1u))) {
        const rsx_edge_idx_table* t = &s_ix.table;
        spu_eidx_stats spu_side;
        spu_eidx_stats_sum(&spu_side);
        fprintf(stderr, "[edge-idx] renderer: draws from a resident list %llu (GPU index buffer %llu), list hits %llu built %llu declined %llu, "
                        "evicted %llu, aged %llu, memory %llu KiB, GPU %llu KiB of %llu KiB reserved; serial hits %llu, "
                        "equal serials with other bytes %llu (must be 0), windows dropped %llu, shared list heap %llu KiB\n",
                s_ix.draws, s_ix.ibuf_draws, s_ix.list_hits, s_ix.list_built, s_ix.list_declined, (unsigned long long)t->evicted,
                (unsigned long long)t->aged, (unsigned long long)((t->bytes_used + t->pooled_bytes) >> 10),
                (unsigned long long)(t->ibuf_bytes >> 10), (unsigned long long)(t->ibuf_reserved >> 10), (unsigned long long)t->serial_hits,
                (unsigned long long)t->serial_differs, spu_side.windows_dropped, (unsigned long long)(spu_eidx_share_heap_bytes() >> 10));
    }
}

#ifdef RSX_EDGE_IDX_TEST_ACCESS
rsx_edge_idx_table* rsx_edge_idx_test_table(void) { return &s_ix.table; }
#endif

static void eng_ix_shutdown(void)
{
    if (!s_ix.ready) return;
    rsx_edge_idx_clear(&s_ix.table);
    free(s_ix.check_refs);
    memset(&s_ix, 0, sizeof s_ix);
}

static void eng_ix_report(void)
{
    if (!s_ix.ready) return;
    const rsx_edge_idx_table* table = &s_ix.table;
    fprintf(stderr, "[edge-idx] renderer: reads that overlapped a slot %llu, taken %llu (list hits %llu, built %llu, declined %llu; "
                    "byte compares %llu, key collisions %llu (0 expected; one costs a rebuild, never a wrong list); evicted %llu, "
                    "%llu KiB held, %llu KiB on the GPU), draws from a resident list %llu (GPU index buffer %llu), slots made real "
                    "%llu, unstamped overlaps forgotten %llu, stamps without a slot %llu (must be 0); check: compared %llu, "
                    "mismatches %llu (must be 0), stamps in the ring %llu (must be 0), resident lookups %llu (found %llu, built %llu), "
                    "resident lists compared with the real bytes %llu, disagreements %llu (must be 0)\n",
            s_ix.reads_overlapping, s_ix.claimed, s_ix.list_hits, s_ix.list_built, s_ix.list_declined,
            (unsigned long long)table->compares, (unsigned long long)table->collisions, (unsigned long long)table->evicted,
            (unsigned long long)(table->bytes_used >> 10), (unsigned long long)(table->ibuf_bytes >> 10), s_ix.draws, s_ix.ibuf_draws,
            s_ix.materialized_reads, s_ix.unstamped_overlaps, s_ix.stamp_lost, s_ix.compared, s_ix.mismatches, s_ix.stamp_unclaimed,
            s_ix.check_lookups, s_ix.check_found, s_ix.check_built, s_ix.check_compared, s_ix.check_disagreements);
}
