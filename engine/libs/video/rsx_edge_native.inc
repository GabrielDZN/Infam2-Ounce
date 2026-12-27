/* ---- (edge-native) PS3_EDGE_NATIVE_JOB ----------------------------------------------------------------------------------------
 * Included by rsx_draw_engine.c; the index list half is rsx_edge_native_idx.inc. A native segment (spu_edge_mesh.h) writes only two
 * 16-byte stamps into the ring: one at its first vertex, one at the start of its index list. Every other byte of both ranges is
 * stale memory from an earlier use of the ring, so each draw looks for the stamps before anything reads the ranges, and either takes
 * the GPU item and the list they name or has the real bytes written over them.
 *
 * The vertex stamp is looked for at element 0 of attribute register 0 only, which a stored hole always sets to the first vertex
 * (spu_edge_mesh.h, RECOGNISABLE SEGMENTS). The other arrays start inside the vertex and belong to the item by range: what lies
 * under their element 0 is stale ring memory, older stamps included. A draw therefore has at most one native item. An address inside
 * it never reaches the item table: the stamp of an older item can survive in the middle of a native range, and making that item real
 * would write over the native stamps.
 *
 * Only mode SPU_EMESH_ON writes stamps, so no other mode looks for them.
 *
 * Ordering: the stamps are written before the release store of the command-buffer hole's first word, and the command walker loads
 * every header with acquire in that mode (cellGcmSys.c). A draw's methods come out of that hole, so plain reads of the stamps here
 * are ordered after those writes, on the split renderer thread too (rsx_split.c publishes with a full barrier and reads with
 * acquire). The store's views do their own acquire on the entry they name. */
#include "spu_edge_mesh.h"

static const spu_emesh_settings k_en_off = { SPU_EMESH_OFF, 0, 1, 0, 0 };

static struct {
    const spu_emesh_settings* settings;   /* the store's, found at engine start; the mode is set when the SPU image registers */
    int prefetch_stamps;
    int on;                  /* a draw has looked for stamps: the index list looks too */
    int lost;                /* a stamp or a range could not be turned into bytes: the draw is dropped */
    int drawn;               /* this draw is counted in SPU_EMESH_C_DRAWS */
    int has, real, too_old;  /* the draw's item */
    spu_egpu_item item;
    spu_emesh_entry* list_hold;
    int list_open;
} s_en = { .settings = &k_en_off };

static void eng_en_start(void)
{
    memset(&s_en, 0, sizeof s_en);
    s_en.settings = spu_emesh_get_settings();
    const char* hints = getenv("PS3_EDGE_STAMP_PREFETCH");
    s_en.prefetch_stamps = hints && !strcmp(hints, "1");
}

/* Request both lines while dispatch still has the remaining packets and
 * layout to process. No pointer or stamp is retained. The final registers,
 * mappings, ordering and validity checks at END remain authoritative. */
static inline void eng_en_prefetch_stamps(const rsx_dispatch* r)
{
    if (s_guest_reader || s_rr_on != 0 || s_replay_capture_enabled != 0 || !vm_base || !ppu_vm_size ||
        __atomic_load_n(&s_en.settings->mode, __ATOMIC_RELAXED) != SPU_EMESH_ON) return;
    rsx_dsp_vertex_attr d;
    rsx_dsp_get_vertex_attr(r, 0, &d);
    const u32 base = rsx_dsp_vertex_data_base_offset(r);
    if (d.type && d.size && d.offset <= UINT32_MAX - base) {
        const u8* vertex = eng_guest_ptr_raw(d.location, base + d.offset, SPU_EMESH_STAMP_BYTES);
        if (vertex) __builtin_prefetch(vertex, 0, 3);
    }
    rsx_dsp_index_array ia;
    rsx_dsp_get_index_array(r, &ia);
    const u32 location = ia.location ? RSX_LOCATION_MAIN : RSX_LOCATION_LOCAL;
    const u8* indices = eng_guest_ptr_raw(location, ia.offset, SPU_EMESH_STAMP_BYTES);
    if (indices) __builtin_prefetch(indices, 0, 3);
}

static void eng_en_lost(void)
{
    if (!s_en.lost) spu_emesh_count(SPU_EMESH_C_LOST, 1);
    s_en.lost = 1;
    dc.fetch_ok = 0;
}

static void eng_en_write_vertices(const spu_egpu_item* it)
{
    if (!spu_emesh_materialize_vertices(it, vm_base + it->ea0)) { eng_en_lost(); return; }
    spu_emesh_count(SPU_EMESH_C_VERTICES_REAL, 1);
    rsx_hash_epoch_bump(RSX_HE_GUEST_WRITE);
}

/* the real bytes over a native item's stamp, once per draw */
static void eng_en_mat(const spu_egpu_item* it)
{
    const int current = s_en.has && it->ea0 == s_en.item.ea0;
    if (current && s_en.real) return;
    eng_en_write_vertices(it);
    if (current) s_en.real = 1;
}

static bool eng_en_item_holds(u32 ea) { return s_en.has && ea - s_en.item.ea0 < s_en.item.need; }

/* 1 = element 0 of register 0 has a native stamp, found or lost */
static int eng_en_look(const rsx_dsp_vertex_attr* d, u32 base)
{
    if (!d->type || !d->size) return 0;
    const u8* head = eng_guest_ptr_raw(d->location, base + d->offset, SPU_EMESH_STAMP_BYTES);
    if (!head || !spu_emesh_is_vertex_stamp(head)) return 0;
    if (!spu_emesh_vertex_view(head, (u32)(head - vm_base), &s_en.item)) { eng_en_lost(); return 1; }
    s_en.has = 1;
    return 1;
}

/* A program that does not read register 0 can still draw from a segment, whose stamp is at register 0's element 0. That register
 * counts only if an array the program reads starts inside its first vertex: a register left over from an earlier draw may point at a
 * lost stamp, which would drop a draw that never reads it. */
static int eng_en_unread_register0(const rsx_vertex_layout_plan* layout, rsx_dsp_vertex_attr* first)
{
    rsx_dsp_get_vertex_attr(&g.rsx, 0, first);
    if (!first->type || !first->size) return 0;
    for (u32 slot = 0; slot < layout->count; slot++) {
        rsx_dsp_vertex_attr d;
        rsx_dsp_get_vertex_attr(&g.rsx, layout->attrs[slot], &d);
        if (d.type && d.size && d.location == first->location && d.offset - first->offset < first->stride) return 1;
    }
    return 0;
}

/* At dc_fetch's start: 1 = the draw has a native stamp, found or lost, at element 0 of register 0. */
static int eng_en_begin(const rsx_vertex_layout_plan* layout)
{
    if (__builtin_expect(__atomic_load_n(&s_en.settings->mode, __ATOMIC_RELAXED) != SPU_EMESH_ON, 1)) return 0;
    s_en.on = 1;
    s_en.has = s_en.real = s_en.too_old = s_en.lost = s_en.drawn = 0;
    if (dc.inl || !layout->stride || !vm_base) return 0;
    const u32 base = rsx_dsp_vertex_data_base_offset(&g.rsx);
    rsx_dsp_vertex_attr d;
    if (layout->slot_by_attr[0] >= 0) rsx_dsp_get_vertex_attr(&g.rsx, 0, &d);
    else if (!eng_en_unread_register0(layout, &d)) return 0;
    return eng_en_look(&d, base);
}

/* A slot's span [eaF, eaF + bytes). 1 = it starts inside the native item, returned in `out`. A span that reaches into the item from
 * below makes it real here; a span that starts in it and runs past its end fails the caller's fit test. */
static int eng_en_slot(u32 eaF, u64 bytes, spu_egpu_item* out)
{
    if (eng_en_item_holds(eaF)) {
        *out = s_en.item;
        return 1;
    }
    if (s_en.has && eaF < s_en.item.ea0 && (u64)eaF + bytes > s_en.item.ea0) eng_en_mat(&s_en.item);
    return 0;
}

/* A slot the engine cannot place (no contiguous guest span) may fetch from the draw's item. */
static void eng_en_mat_all(void)
{
    if (s_en.has) eng_en_mat(&s_en.item);
}

static void eng_en_count_too_old(const spu_egpu_item* it)
{
    if (!eng_en_item_holds(it->ea0) || s_en.too_old) return;
    s_en.too_old = 1;
    spu_emesh_count(SPU_EMESH_C_TOO_OLD, 1);
}

static void eng_en_taken(void)
{
    if (!s_en.drawn) spu_emesh_count(SPU_EMESH_C_DRAWS, 1);
    s_en.drawn = 1;
}
