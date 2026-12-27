/* PS3_EDGE_IDX_GPU in the draw engine (rsx_edge_idx.inc): a draw whose index list is a stamped slot of the SPU store.
 *
 * Runs the real engine against the stub backend of test_rsx_draw_engine.c, the real Edge item table and the real index store: the
 * list is published as a slot, its first 16 bytes are the stamp and the rest of its guest range is garbage that must never be read.
 * What is checked is what the draw sends the backend (the indices, the resident index buffer from the third use, the vertex jobs)
 * and what is left in guest memory (the stamp stays when the slot is taken, the real list is there when the slot is not). */
#define main edge_idx_harness_main
#include "test_rsx_draw_engine.c"
#undef main

#include "spu_edge_gpu.h"
#include "rsx_edge_idx_list.h"
#include <assert.h>
#include <unistd.h>

extern rsx_edge_idx_table* rsx_edge_idx_test_table(void);

enum {
    LIST_COUNT = 192,
    VERTEX_COUNT = 64,
    LIST_BYTES = LIST_COUNT * 2,
    ITEM_VERTEX_BYTES = 12,
    ITEM_HEADER_BYTES = 512,
    ITEM_FORMAT_FLOAT3 = 2,
    VERTEX_EA = 0x50000,
    OTHER_VERTEX_EA = 0x58000,
    LIST_EA_FIRST = 0x60000,
    LIST_EA_STEP = 0x1000,
    GARBAGE_BYTE = 0xEE,
    RING_BYTES = 1 << 20,
    REPORT_BYTES = 8192,
    CORRUPTED_POSITION = 5,
    LAST_TRIANGLE_FIRST_INDEX = LIST_COUNT - 3,
    ANY_FRAME = 1,
};

static u8 g_ring[RING_BYTES] __attribute__((aligned(4096)));
static u16 g_list[LIST_COUNT];
static u8 g_list_bytes[LIST_BYTES];
static unsigned g_jobs_taken, g_draws_with_index_buffer, g_index_buffers_made;
static int g_index_buffer_matched_list;

static int stub_edge_jobs(void* user, const rsx_be_edge_job* jobs, u32 count)
{
    (void)user; (void)jobs;
    g_jobs_taken += count;
    return 1;
}

static u32 stub_index_buffer_create(void* user, const void* data, u32 bytes)
{
    if (bytes == LIST_COUNT * sizeof(u32)) g_index_buffers_made++;
    return stub_vbuf_create(user, data, bytes);
}

static void stub_draw_vertices_with_index_buffer(void* user, rsx_topology topology, const void* vertices, u32 vertex_count, u32 stride,
                                                 u32 index_buffer, u32 index_count)
{
    g_draws_with_index_buffer++;
    const u32* indices = index_buffer && index_buffer <= stub_vb_n ? (const u32*)stub_vb[index_buffer] : NULL;
    g_index_buffer_matched_list = indices && index_count == LIST_COUNT;
    for (u32 i = 0; g_index_buffer_matched_list && i < index_count; i++) g_index_buffer_matched_list = indices[i] == g_list[i];
    stub_draw(user, topology, vertices, vertex_count, stride, indices, index_count);
}

static void build_list(void)
{
    for (u32 i = 0; i < LIST_COUNT; i++) {
        g_list[i] = (u16)(i < VERTEX_COUNT ? i : (i * 7u + 3u) % VERTEX_COUNT);
        g_list_bytes[2u * i] = (u8)(g_list[i] >> 8);
        g_list_bytes[2u * i + 1u] = (u8)g_list[i];
    }
}

static void engine_with_edge_backend(int index_store_mode)
{
    static rsx_draw_backend backend;
    backend = g_stub_backend;
    backend.vbuf_create = stub_index_buffer_create;
    backend.vbuf_release = stub_vbuf_release;
    backend.draw_vbuf = stub_draw_vbuf;
    backend.draw_vbuf_ib = stub_draw_vbuf_ib;
    backend.draw_vertices_ib = stub_draw_vertices_with_index_buffer;
    backend.edge_jobs = stub_edge_jobs;
    memset(&stub, 0, sizeof stub);
    memset(stub_vb, 0, sizeof stub_vb);
    stub_vb_n = 0;
    g_jobs_taken = g_draws_with_index_buffer = g_index_buffers_made = 0;
    spu_eidx_revoke_range(0, GUEST_BYTES);
    spu_egpu_set_ring(g_ring, RING_BYTES);
    spu_eidx_configure(index_store_mode, 100);
    rsx_draw_engine_set_backend(&backend);
    CHECK(rsx_draw_engine_init(1280, 720) == 0, "engine up with the Edge backend (index store mode %d)", index_store_mode);
    m(M_CONTEXT_DMA_COLOR_A, DMA_LOCAL);
    m(M_SURFACE_CLIP_H, 256u << 16);
    m(M_SURFACE_CLIP_V, 256u << 16);
    m(M_COLOR_A_OFFSET, 0x40000u);
}

static void publish_vertex_item_at(u32 vertex_ea)
{
    spu_egpu_item item = { .ea0 = vertex_ea, .need = VERTEX_COUNT * ITEM_VERTEX_BYTES, .fmt = ITEM_FORMAT_FLOAT3, .numv = VERTEX_COUNT };
    uint32_t header_word_offset, generation;
    uint8_t* header = spu_egpu_alloc(ITEM_HEADER_BYTES, &header_word_offset, &generation);
    assert(header);
    item.hdr = header_word_offset;
    item.gen = generation;
    const int published = spu_egpu_publish(&item);
    assert(published);
    memset(vm_base + vertex_ea, GARBAGE_BYTE, item.need);
    spu_egpu_stamp(item.seq, vm_base + vertex_ea);
}

static u32 put_list_slot_counting(u32 list_ea, int slot_replaces_guest_bytes, u32 indices_in_list)
{
    uint8_t stamp[SPU_EIDX_STAMP_BYTES];
    spu_eidx_revoke_range(list_ea, list_ea + LIST_BYTES);
    const u32 id = spu_eidx_publish(g_list_bytes, list_ea, LIST_BYTES, indices_in_list, slot_replaces_guest_bytes, stamp);
    assert(id);
    if (slot_replaces_guest_bytes) {
        memset(vm_base + list_ea, GARBAGE_BYTE, LIST_BYTES);
        memcpy(vm_base + list_ea, stamp, sizeof stamp);
    } else {
        memcpy(vm_base + list_ea, g_list_bytes, LIST_BYTES);
    }
    return id;
}

static u32 put_list_slot(u32 list_ea, int slot_replaces_guest_bytes)
{
    return put_list_slot_counting(list_ea, slot_replaces_guest_bytes, LIST_COUNT);
}

static void draw_list_with_edge_vertices(u32 vertex_ea, u32 list_ea)
{
    m(M_VTXFMT, 2u | (3u << 4) | (ITEM_VERTEX_BYTES << 8));
    m(M_VTXBUF_OFFSET, 0x80000000u | vertex_ea);
    m(M_IDXBUF_OFFSET, list_ea);
    m(M_IDXBUF_FORMAT, 0x11);
    m(M_BEGIN_END, RSX_PRIMITIVE_TRIANGLES);
    m(M_VB_ELEMENT_BASE, 0u);
    m(M_DRAW_INDEX_ARRAY, (LIST_COUNT - 1u) << 24);
    m(M_BEGIN_END, 0u);
    rsx_draw_engine_present();
}

static int draw_sent_the_list(int draws_before)
{
    if (stub.n_draw != draws_before + 1 || stub.draw_indices != LIST_COUNT || stub.draw_vertices != VERTEX_COUNT) return 0;
    for (u32 i = 0; i < LIST_COUNT; i++)
        if (stub_indices[i] != g_list[i]) return 0;
    return 1;
}

static int guest_range_is_stamp_and_garbage(u32 list_ea)
{
    if (!spu_eidx_is_stamp(vm_base + list_ea)) return 0;
    for (u32 i = SPU_EIDX_STAMP_BYTES; i < LIST_BYTES; i++)
        if (vm_base[list_ea + i] != GARBAGE_BYTE) return 0;
    return 1;
}

static int guest_range_is_the_list(u32 list_ea) { return !memcmp(vm_base + list_ea, g_list_bytes, LIST_BYTES); }

static unsigned long long slots_written_so_far(void)
{
    spu_eidx_stats stats;
    spu_eidx_stats_sum(&stats);
    return stats.materialized;
}

static unsigned long long number_after(const char* text, const char* label)
{
    const char* at = strstr(text, label);
    return at ? strtoull(at + strlen(label), NULL, 10) : ~0ull;
}

static void read_engine_report(char* out, size_t capacity)
{
    fflush(stderr);
    FILE* capture = tmpfile();
    assert(capture);
    const int saved_stderr = dup(STDERR_FILENO);
    dup2(fileno(capture), STDERR_FILENO);
    rsx_draw_engine_egpu_report();
    fflush(stderr);
    dup2(saved_stderr, STDERR_FILENO);
    close(saved_stderr);
    rewind(capture);
    const size_t got = fread(out, 1, capacity - 1, capture);
    out[got] = 0;
    fclose(capture);
}

static void test_a_stamped_list_is_taken_without_reading_the_ring_and_becomes_a_resident_index_buffer(void)
{
    printf("-- a stamped list drawn with Edge vertexes\n");
    engine_with_edge_backend(SPU_EIDX_ON);
    const unsigned long long written_before = slots_written_so_far();
    publish_vertex_item_at(VERTEX_EA);
    for (u32 draw = 0; draw < 5; draw++) {
        const u32 list_ea = LIST_EA_FIRST + draw * LIST_EA_STEP;
        put_list_slot(list_ea, 1);
        const int draws_before = stub.n_draw;
        const unsigned jobs_before = g_jobs_taken, ib_draws_before = g_draws_with_index_buffer;
        draw_list_with_edge_vertices(VERTEX_EA, list_ea);
        CHECK(draw_sent_the_list(draws_before), "draw %u: the backend gets the list's own indices", draw);
        CHECK(guest_range_is_stamp_and_garbage(list_ea), "draw %u: the ring still holds the stamp and nothing past it", draw);
        CHECK(g_jobs_taken == jobs_before + 1, "draw %u: the vertex job is still taken (%u jobs)", draw, g_jobs_taken - jobs_before);
        CHECK((g_draws_with_index_buffer > ib_draws_before) == (draw >= 3),
              "draw %u: a resident index buffer is bound from the fourth draw of the list (%u such draws)", draw, g_draws_with_index_buffer);
    }
    CHECK(g_index_buffers_made == 1, "one index buffer was made for the list (%u)", g_index_buffers_made);
    CHECK(g_index_buffer_matched_list, "the resident index buffer holds the list's indices");
    CHECK(slots_written_so_far() == written_before, "no slot was written into guest memory");
    char report[REPORT_BYTES];
    read_engine_report(report, sizeof report);
    CHECK(number_after(report, "stamps without a slot ") == 0, "no stamp met without its slot");
    CHECK(number_after(report, "key collisions ") == 0, "no key collision");
    CHECK(number_after(report, "byte compares ") == number_after(report, "list hits "),
          "every resident list used was compared with its slot byte for byte (%llu compares, %llu hits)",
          number_after(report, "byte compares "), number_after(report, "list hits "));
    CHECK(number_after(report, "list hits ") >= 3, "the lists were found in the table (%llu hits)", number_after(report, "list hits "));
    engine_down();
}

static u64 slot_hash_at(u32 list_ea)
{
    spu_eidx_view view;
    const unsigned found = spu_eidx_overlaps(list_ea, list_ea + SPU_EIDX_STAMP_BYTES, &view, 1);
    assert(found == 1);
    const u64 hash = view.hash;
    spu_eidx_release(&view);
    return hash;
}

static void write_list_with_another_last_triangle(u8* bytes)
{
    memcpy(bytes, g_list_bytes, LIST_BYTES);
    for (u32 i = LAST_TRIANGLE_FIRST_INDEX; i < LIST_COUNT; i++) bytes[2u * i + 1u] = (u8)((g_list[i] + 1u) % VERTEX_COUNT);
}

static void test_a_resident_list_under_the_same_key_with_another_last_triangle_is_not_drawn(void)
{
    printf("-- a resident list under the key of a list whose last triangle differs\n");
    engine_with_edge_backend(SPU_EIDX_ON);
    publish_vertex_item_at(VERTEX_EA);
    put_list_slot(LIST_EA_FIRST, 1);
    draw_list_with_edge_vertices(VERTEX_EA, LIST_EA_FIRST);
    const u32 list_ea = LIST_EA_FIRST + LIST_EA_STEP;
    put_list_slot(list_ea, 1);
    u8 other_list[LIST_BYTES];
    write_list_with_another_last_triangle(other_list);
    CHECK(memcmp(other_list, g_list_bytes, LIST_BYTES) != 0, "the planted list differs from the real one");
    static rsx_vertex_ref scratch[LIST_COUNT];
    CHECK(rsx_edge_idx_build(rsx_edge_idx_test_table(), slot_hash_at(list_ea), other_list, LIST_COUNT, ANY_FRAME, scratch) != NULL,
          "the other list is resident under the real list's key");
    const int draws_before = stub.n_draw;
    draw_list_with_edge_vertices(VERTEX_EA, list_ea);
    CHECK(draw_sent_the_list(draws_before), "the backend gets the real list's indices, not the resident other list's");
    char report[REPORT_BYTES];
    read_engine_report(report, sizeof report);
    CHECK(number_after(report, "key collisions ") == 1, "the key's other list was found different and counted (%llu)", number_after(report, "key collisions "));
    put_list_slot(LIST_EA_FIRST + 2 * LIST_EA_STEP, 1);
    const int draws_after_rebuild = stub.n_draw;
    draw_list_with_edge_vertices(VERTEX_EA, LIST_EA_FIRST + 2 * LIST_EA_STEP);
    CHECK(draw_sent_the_list(draws_after_rebuild), "the next draw of the list is right as well");
    engine_down();
}

static void test_a_slot_shorter_than_the_read_is_written_into_guest_memory(void)
{
    printf("-- a stamped list shorter than the draw's read\n");
    engine_with_edge_backend(SPU_EIDX_ON);
    publish_vertex_item_at(VERTEX_EA);
    const u32 list_ea = LIST_EA_FIRST;
    put_list_slot_counting(list_ea, 1, LIST_COUNT / 2);
    const int draws_before = stub.n_draw;
    draw_list_with_edge_vertices(VERTEX_EA, list_ea);
    CHECK(draw_sent_the_list(draws_before), "the backend gets the whole list the draw asked for");
    CHECK(guest_range_is_the_list(list_ea), "the slot was written before the read");
    engine_down();
}

static void test_a_draw_that_does_not_take_the_slot_gets_the_real_list_in_guest_memory(void)
{
    printf("-- a stamped list drawn with ordinary vertexes\n");
    engine_with_edge_backend(SPU_EIDX_ON);
    const unsigned long long written_before = slots_written_so_far();
    publish_vertex_item_at(VERTEX_EA);
    const u32 list_ea = LIST_EA_FIRST;
    put_list_slot(list_ea, 1);
    const int draws_before = stub.n_draw;
    draw_list_with_edge_vertices(OTHER_VERTEX_EA, list_ea);
    CHECK(draw_sent_the_list(draws_before), "the backend gets the list's indices");
    CHECK(guest_range_is_the_list(list_ea), "the real list is in guest memory, every byte");
    CHECK(!spu_eidx_any_live(), "the slot is forgotten once written");
    CHECK(slots_written_so_far() == written_before + 1, "one slot was written");
    engine_down();
}

static void test_a_read_that_starts_inside_a_stamped_list_gets_the_real_list(void)
{
    printf("-- a read inside a stamped list\n");
    engine_with_edge_backend(SPU_EIDX_ON);
    publish_vertex_item_at(VERTEX_EA);
    const u32 list_ea = LIST_EA_FIRST;
    put_list_slot(list_ea, 1);
    static const u32 inner_offset = 36;
    m(M_VTXFMT, 2u | (3u << 4) | (ITEM_VERTEX_BYTES << 8));
    m(M_VTXBUF_OFFSET, 0x80000000u | VERTEX_EA);
    m(M_IDXBUF_OFFSET, list_ea + inner_offset);
    m(M_IDXBUF_FORMAT, 0x11);
    m(M_BEGIN_END, RSX_PRIMITIVE_TRIANGLES);
    m(M_DRAW_INDEX_ARRAY, (LIST_COUNT - inner_offset / 2u - 1u) << 24);
    m(M_BEGIN_END, 0u);
    rsx_draw_engine_present();
    CHECK(guest_range_is_the_list(list_ea), "the slot was written before the draw read from the middle of it");
    CHECK(stub.draw_indices == LIST_COUNT - inner_offset / 2u, "the draw has the indices from there on (%u)", stub.draw_indices);
    u32 lowest = ~0u;
    for (u32 i = inner_offset / 2u; i < LIST_COUNT; i++) lowest = g_list[i] < lowest ? g_list[i] : lowest;
    int same = 1;
    for (u32 i = 0; i < stub.draw_indices; i++) same &= stub_indices[i] == g_list[inner_offset / 2u + i] - lowest;
    CHECK(same, "and they are the list's own, from the lowest vertex it uses");
    engine_down();
}

static void test_a_stamp_whose_slot_is_gone_drops_the_draw(void)
{
    printf("-- a stamp without its slot\n");
    engine_with_edge_backend(SPU_EIDX_ON);
    publish_vertex_item_at(VERTEX_EA);
    const u32 lost_ea = LIST_EA_FIRST, kept_ea = LIST_EA_FIRST + LIST_EA_STEP;
    const u32 lost_id = put_list_slot(lost_ea, 1);
    put_list_slot(kept_ea, 1);
    spu_eidx_revoke(lost_id);
    const int draws_before = stub.n_draw;
    draw_list_with_edge_vertices(VERTEX_EA, lost_ea);
    CHECK(stub.n_draw == draws_before, "the draw is dropped instead of reading a stamp as indices");
    char report[REPORT_BYTES];
    read_engine_report(report, sizeof report);
    CHECK(number_after(report, "stamps without a slot ") == 1, "and it is counted");
    engine_down();
}

static void test_check_mode_compares_and_draws_with_the_guest_bytes(void)
{
    printf("-- check mode\n");
    engine_with_edge_backend(SPU_EIDX_CHECK);
    publish_vertex_item_at(VERTEX_EA);
    char report[REPORT_BYTES];
    for (u32 draw = 0; draw < 3; draw++) {
        const u32 list_ea = LIST_EA_FIRST + draw * LIST_EA_STEP;
        put_list_slot(list_ea, 0);
        const int draws_before = stub.n_draw;
        draw_list_with_edge_vertices(VERTEX_EA, list_ea);
        CHECK(draw_sent_the_list(draws_before), "draw %u: the backend gets the list's indices", draw);
        CHECK(guest_range_is_the_list(list_ea), "draw %u: the PUT's bytes are in guest memory", draw);
    }
    read_engine_report(report, sizeof report);
    CHECK(number_after(report, "mismatches ") == 0 && number_after(report, "compared ") == 3, "three reads compared, none differ");
    const char* resident_part = strstr(report, "resident lookups ");
    CHECK(resident_part && number_after(resident_part, "resident lookups ") == 3 && number_after(resident_part, "found ") == 2 &&
              number_after(resident_part, "built ") == 1,
          "each read looked its list up in the resident table as mode 1 would: 3 lookups, 2 found, 1 built (%llu, %llu, %llu)",
          resident_part ? number_after(resident_part, "resident lookups ") : 0ull, resident_part ? number_after(resident_part, "found ") : 0ull,
          resident_part ? number_after(resident_part, "built ") : 0ull);
    CHECK(number_after(report, "disagreements ") == 0, "and each resident list equalled the real bytes");
    const u32 list_ea = LIST_EA_FIRST + 3 * LIST_EA_STEP;
    put_list_slot(list_ea, 0);
    vm_base[list_ea + 2u * CORRUPTED_POSITION + 1u] ^= 1u;
    draw_list_with_edge_vertices(VERTEX_EA, list_ea);
    CHECK(stub_indices[CORRUPTED_POSITION] == (u32)(g_list[CORRUPTED_POSITION] ^ 1u), "the draw uses the guest's bytes, as before");
    read_engine_report(report, sizeof report);
    CHECK(number_after(report, "mismatches ") == 1, "a differing byte is counted");
    CHECK(number_after(report, "disagreements ") == 1, "and the resident list differs from the real bytes there too");
    engine_down();
}

static void test_check_mode_counts_a_resident_list_that_differs_from_the_real_bytes_and_still_draws_the_real_ones(void)
{
    printf("-- check mode, a resident list under the key that differs from the ring\n");
    engine_with_edge_backend(SPU_EIDX_CHECK);
    publish_vertex_item_at(VERTEX_EA);
    put_list_slot(LIST_EA_FIRST, 0);
    draw_list_with_edge_vertices(VERTEX_EA, LIST_EA_FIRST);
    const u32 list_ea = LIST_EA_FIRST + LIST_EA_STEP;
    put_list_slot(list_ea, 0);
    u8 other_list[LIST_BYTES];
    write_list_with_another_last_triangle(other_list);
    rsx_edge_idx_entry* resident = rsx_edge_idx_probe(rsx_edge_idx_test_table(), slot_hash_at(list_ea), LIST_COUNT, ANY_FRAME);
    CHECK(resident != NULL, "the first draw made the list resident");
    if (resident) memcpy(resident->bytes, other_list, LIST_BYTES);
    const int draws_before = stub.n_draw;
    draw_list_with_edge_vertices(VERTEX_EA, list_ea);
    CHECK(draw_sent_the_list(draws_before), "the draw still uses the real bytes");
    CHECK(guest_range_is_the_list(list_ea), "guest memory is untouched");
    char report[REPORT_BYTES];
    read_engine_report(report, sizeof report);
    CHECK(number_after(report, "disagreements ") == 1, "the resident list that differs from the ring is counted (%llu)", number_after(report, "disagreements "));
    CHECK(number_after(report, "mismatches ") == 0, "the slot itself equals the ring");
    put_list_slot(LIST_EA_FIRST + 2 * LIST_EA_STEP, 0);
    draw_list_with_edge_vertices(VERTEX_EA, LIST_EA_FIRST + 2 * LIST_EA_STEP);
    read_engine_report(report, sizeof report);
    CHECK(number_after(report, "disagreements ") == 1, "the dropped entry is built again from the slot and then agrees");
    engine_down();
}

static void test_the_switch_off_leaves_a_draw_with_plain_bytes_alone(void)
{
    printf("-- switch off\n");
    engine_with_edge_backend(SPU_EIDX_OFF);
    publish_vertex_item_at(VERTEX_EA);
    memcpy(vm_base + LIST_EA_FIRST, g_list_bytes, LIST_BYTES);
    const int draws_before = stub.n_draw;
    draw_list_with_edge_vertices(VERTEX_EA, LIST_EA_FIRST);
    CHECK(draw_sent_the_list(draws_before), "the backend gets the list's indices");
    char report[REPORT_BYTES];
    read_engine_report(report, sizeof report);
    CHECK(!strstr(report, "[edge-idx] renderer"), "the renderer glue printed nothing");
    engine_down();
}

int main(void)
{
    setenv("PS3RECOMP_EDGE_GPUSKIN", "1", 1);
    setenv("PS3RECOMP_ENG_DIRECT_REMAP", "1", 1);
    setenv("PS3RECOMP_ENG_IMPLICIT_RANGE", "1", 1);
    setenv("PS3RECOMP_WTRACK", "0", 1);
    vm_base = (u8*)calloc(1, GUEST_BYTES);
    if (!vm_base) { printf("[FAIL] guest memory\n"); return 1; }
    ppu_vm_size = GUEST_BYTES;
    build_list();
    test_a_stamped_list_is_taken_without_reading_the_ring_and_becomes_a_resident_index_buffer();
    test_a_draw_that_does_not_take_the_slot_gets_the_real_list_in_guest_memory();
    test_a_slot_shorter_than_the_read_is_written_into_guest_memory();
    test_a_read_that_starts_inside_a_stamped_list_gets_the_real_list();
    test_a_stamp_whose_slot_is_gone_drops_the_draw();
    test_a_resident_list_under_the_same_key_with_another_last_triangle_is_not_drawn();
    test_check_mode_compares_and_draws_with_the_guest_bytes();
    test_check_mode_counts_a_resident_list_that_differs_from_the_real_bytes_and_still_draws_the_real_ones();
    test_the_switch_off_leaves_a_draw_with_plain_bytes_alone();
    free(vm_base);
    printf(g_failures ? "\n%d check(s) FAILED\n" : "\nall checks passed\n", g_failures);
    return g_failures ? 1 : 0;
}
