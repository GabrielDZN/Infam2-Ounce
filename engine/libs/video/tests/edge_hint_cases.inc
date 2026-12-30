/* Observe only the Edge header hints in an instrumented engine build. The
 * complete native draw tests run afterwards with the same memory backend. */
static const void* hinted[4];
static unsigned hint_count;

void test_header_hint(const void* ptr, int write)
{
    if (hint_count < 4) hinted[hint_count] = ptr;
    hint_count++;
    if (write) abort();
}

static void hint_start(const char* config, int mode, u32 vertex, u32 list)
{
    if (config) setenv("PS3_EDGE_STAMP_PREFETCH", config, 1);
    else unsetenv("PS3_EDGE_STAMP_PREFETCH");
    engine_with_native_backend(mode);
    bind_vertices(vertex);
    m(M_IDXBUF_OFFSET, list);
    m(M_IDXBUF_FORMAT, IDX_FORMAT_U16_MAIN);
    m(M_BEGIN_END, RSX_PRIMITIVE_TRIANGLES);
    hint_count = 0;
    memset(hinted, 0, sizeof hinted);
}

static void hint_cases(void)
{
    enum { VERTEX_BASE = 0x1738, SHIFT = 64 };
    /* A first draw has not yet resolved the replay setting. */
    hint_start("1", SPU_EMESH_ON, VERTEX_EA, LIST_EA);
    native_vertices_at(VERTEX_EA, 0);
    native_list_at(LIST_EA, LIST_COUNT);
    m(M_DRAW_INDEX_ARRAY, (LIST_COUNT-1u) << 24);
    CHECK(!hint_count, "no speculative hints before replay mode is known");
    m(M_BEGIN_END, 0u);
    rsx_draw_engine_present();
    engine_down();
    const char* off[] = { NULL, "0", "2", "10", "1x" };
    for (unsigned i = 0; i < sizeof(off)/sizeof(*off); ++i) {
        hint_start(off[i], SPU_EMESH_ON, VERTEX_EA, LIST_EA);
        m(M_DRAW_INDEX_ARRAY, 2u << 24);
        CHECK(!hint_count, "case %u: no hints with unset, disabled or malformed option", i);
        engine_down();
    }
    const int disabled[] = { SPU_EMESH_OFF, SPU_EMESH_CHECK };
    for (unsigned i = 0; i < sizeof(disabled)/sizeof(*disabled); ++i) {
        hint_start("1", disabled[i], VERTEX_EA, LIST_EA);
        m(M_DRAW_INDEX_ARRAY, 2u << 24);
        CHECK(!hint_count, "native mode %d has no published stamps", disabled[i]);
        engine_down();
    }

    hint_start("1", SPU_EMESH_ON, VERTEX_EA-SHIFT, LIST_EA);
    m(VERTEX_BASE, SHIFT);
    m(M_DRAW_INDEX_ARRAY, 1u | (2u << 24));
    CHECK(hint_count == 2 && hinted[0] == vm_base+VERTEX_EA && hinted[1] == vm_base+LIST_EA,
          "hint attribute 0 with base and the list start, before end, got %u hints", hint_count);
    m(M_DRAW_INDEX_ARRAY, 4u | (2u << 24));
    m(M_DRAW_INDEX_ARRAY, 9u | (2u << 24));
    CHECK(hint_count == 2, "one hint pair across merged and disjoint index packets");
    engine_down();

    hint_start("1", SPU_EMESH_ON, VERTEX_EA, LIST_EA);
    m(M_VTXBUF_OFFSET, VERTEX_EA);
    m(M_IDXBUF_FORMAT, IDX_FORMAT_U16_MAIN & ~15u);
    m(M_DRAW_INDEX_ARRAY, 2u << 24);
    CHECK(hint_count == 2 && hinted[0] == vm_base+GUEST_LOCAL_EA+VERTEX_EA &&
          hinted[1] == vm_base+GUEST_LOCAL_EA+LIST_EA, "local offsets resolve through GCM");
    engine_down();

    hint_start("1", SPU_EMESH_ON, VERTEX_EA, LIST_EA);
    rsx_draw_engine_set_guest_memory(custom_guest_read, &custom_reads);
    custom_reads = 0;
    m(M_DRAW_INDEX_ARRAY, 2u << 24);
    CHECK(!hint_count && !custom_reads, "do not add reads or hints through custom memory");
    rsx_draw_engine_set_guest_memory(NULL, NULL);
    engine_down();

    hint_start("1", SPU_EMESH_ON, GUEST_BYTES-15, GUEST_BYTES-16);
    m(M_DRAW_INDEX_ARRAY, 2u << 24);
    CHECK(hint_count == 1 && hinted[0] == vm_base+GUEST_BYTES-16, "only complete stamp at boundary");
    engine_down();

    hint_start("1", SPU_EMESH_ON, VERTEX_EA, GUEST_BYTES-3);
    m(VERTEX_BASE, 0xffffffffu);
    m(M_DRAW_INDEX_ARRAY, 2u << 24);
    CHECK(!hint_count, "no hint for wrap or invalid index address");
    engine_down();

    hint_start("1", SPU_EMESH_ON, VERTEX_EA, LIST_EA);
    m(M_VTXFMT, 0);
    m(M_DRAW_INDEX_ARRAY, 2u << 24);
    CHECK(hint_count == 1 && hinted[0] == vm_base+LIST_EA, "disabled vertex format");
    engine_down();

    hint_start("1", SPU_EMESH_ON, VERTEX_EA, LIST_EA);
    m(M_DRAW_ARRAYS, 2u << 24);
    CHECK(!hint_count, "array packet untouched");
    engine_down();

    /* Registers can still change after the hint. The draw must resolve the new pair. */
    hint_start("1", SPU_EMESH_ON, OTHER_VERTEX_EA, LIST_EA + LIST_EA_STEP);
    native_vertices_at(VERTEX_EA, 0);
    native_list_at(LIST_EA, LIST_COUNT);
    m(M_DRAW_INDEX_ARRAY, (LIST_COUNT-1u) << 24);
    CHECK(hint_count == 2 && hinted[0] == vm_base+OTHER_VERTEX_EA &&
          hinted[1] == vm_base+LIST_EA+LIST_EA_STEP, "hints use packet-time addresses");
    bind_vertices(VERTEX_EA);
    m(M_IDXBUF_OFFSET, LIST_EA);
    m(M_BEGIN_END, 0u);
    rsx_draw_engine_present();
    CHECK(g_jobs_taken == 1 && job_is_the_native_item(0, VERTEX_COUNT) &&
          indices_are(0, LIST_COUNT) && !f.holds && !f.vertex_writes && !f.index_writes,
          "normal validation uses live end-time registers and releases the hold");
    engine_down();
}
