/*
 * PS3_RSX_MATERIAL_MEMO (rsx_material_memo.h): what the key holds, when an entry is valid, what is stored and what a
 * comparison reports. Run by test_rsx_material_memo.py.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rsx_material_memo.h"

static int s_failed, s_checks;
#define CHECK(condition) do { s_checks++; if (!(condition)) { s_failed++; \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); } } while (0)

typedef struct {
    rsx_dsp_texture units[RSX_BE_MAX_TEXTURES];
    rsx_dsp_vertex_texture vunits[RSX_BE_MAX_VERTEX_TEXTURES];
    rsx_be_render_state rs;
    uint32_t targets[RSX_BE_MAX_COLOR_TARGETS];
    uint8_t attrs[RSX_DSP_NUM_VERTEX_ATTR];
    uint32_t pipe[3];
    mm_key_inputs in;
} material;

static void material_init(material* m)
{
    memset(m, 0, sizeof *m);
    for (uint32_t u = 0; u < RSX_BE_MAX_TEXTURES; u++) m->units[u].offset = 0x1000u * u;
    m->in = (mm_key_inputs){ .programs = { .vp_hash = 0x1111, .fp_structural = 0x2222, .vp_instrs = 5,
                                           .fp_texture_mask = 5, .fp_sampled_units = 5, .fp_constants = 3 },
                             .unit_mask = 0x5, .units = m->units,
                             .vtex_mask = 0x2, .vunits = m->vunits, .rs = &m->rs, .targets = m->targets,
                             .n_targets = 2, .zslot = 1, .colour_format = 8, .layout_mask = 0x9, .layout_stride = 24,
                             .layout_count = 2, .topology = 1, .layout_attrs = m->attrs, .pipe_registers = m->pipe,
                             .n_pipe_registers = 3 };
}

static int same_key(const material* a, const material* b)
{
    static mm_key x, y;
    CHECK(mm_key_build(&x, &a->in) && mm_key_build(&y, &b->in));
    return mm_key_equal(&x, &y);
}

/* `change` alters `other`, a copy of `base`; the keys must then differ (in_key) or stay equal. */
#define KEY_CASE(in_key, change) do { material_init(&other); \
    change; CHECK(same_key(&base, &other) == !(in_key)); } while (0)

static void test_key(void)
{
    static material base, other;
    material_init(&base);
    KEY_CASE(0, (void)0);
    for (uint32_t u = 0; u < RSX_BE_MAX_TEXTURES; u++) {
        uint32_t* words = &other.units[u].offset;
        for (uint32_t w = 0; w < 15u; w++) KEY_CASE(u == 0 || u == 2, words[w] ^= 0x40u);
    }
    KEY_CASE(1, other.units[2].filter ^= 1u);
    for (uint32_t u = 0; u < RSX_BE_MAX_VERTEX_TEXTURES; u++)
        for (uint32_t w = 0; w < 15u; w++) KEY_CASE(u == 1, ((uint32_t*)&other.vunits[u])[w] ^= 1u);
    for (uint32_t w = 0; w < sizeof base.rs / 4u; w++) KEY_CASE(1, ((uint32_t*)&other.rs)[w] ^= 1u);
    KEY_CASE(1, other.targets[0] = 3);
    KEY_CASE(1, other.targets[1] = 3);
    KEY_CASE(0, other.targets[2] = 3);
    KEY_CASE(1, other.in.n_targets = 1);
    KEY_CASE(1, other.in.zslot = 2);
    KEY_CASE(1, other.in.colour_format = 5);
    KEY_CASE(1, other.in.layout_mask = 1);
    KEY_CASE(1, other.in.layout_stride = 20);
    KEY_CASE(1, other.in.layout_count = 1);
    KEY_CASE(1, other.attrs[1] = 3);
    KEY_CASE(1, other.in.topology = 2);
    for (uint32_t i = 0; i < 3u; i++) KEY_CASE(1, other.pipe[i] ^= 1u);
    KEY_CASE(1, other.in.depth_bounds_enable = 1);
    for (uint32_t bit = 0; bit < 32u; bit++) KEY_CASE(1, other.in.cube_volume_units = 1u << bit);
    for (uint32_t w = 0; w < MM_PROGRAM_WORDS; w++) KEY_CASE(1, ((uint32_t*)&other.in.programs)[w] ^= 1u);
    KEY_CASE(1, other.in.programs.vp_hash ^= 1ull << 40);
    KEY_CASE(1, other.in.programs.fp_structural ^= 1ull << 40);
    KEY_CASE(1, other.in.unit_mask = 0x1);
    KEY_CASE(1, other.in.vtex_mask = 0);
}

static void test_validity(void)
{
    const mm_validity base = { 1, 2, 3, 4, 5, 6, 7, { 0 } };
    mm_validity now = base;
    CHECK(mm_validity_outcome(&base, &now) == MM_HIT);
    now = base; now.frame++; CHECK(mm_validity_outcome(&base, &now) == MM_MISS_FRAME);
    now = base; now.texture_generation++; CHECK(mm_validity_outcome(&base, &now) == MM_MISS_TEXTURE_GENERATION);
    now = base; now.surface_generation++; CHECK(mm_validity_outcome(&base, &now) == MM_MISS_TARGET_GENERATION);
    now = base; now.zdepth_generation++; CHECK(mm_validity_outcome(&base, &now) == MM_MISS_TARGET_GENERATION);
    now = base; now.event++; CHECK(mm_validity_outcome(&base, &now) == MM_MISS_EVENT);
    now = base; now.environment_serial++; CHECK(mm_validity_outcome(&base, &now) == MM_MISS_ENVIRONMENT);
    now = base; now.icon_generation++; CHECK(mm_validity_outcome(&base, &now) == MM_MISS_ENVIRONMENT);
    for (uint32_t k = 0; k < MM_KNOBS; k++) {
        now = base; now.knobs[k]++;
        CHECK(mm_validity_outcome(&base, &now) == MM_MISS_ENVIRONMENT);
    }
}

static void set_key(mm_key* key, uint32_t material, uint32_t program, uint64_t hash)
{
    key->n_words = 2;
    key->words[0] = program;
    key->words[1] = material;
    key->material = material;
    key->hash = hash;
}

static void test_table(void)
{
    static mm_table table;
    static mm_key key;
    static mm_value value;
    memset(&table, 0, sizeof table);
    memset(&value, 0, sizeof value);
    mm_validity now = { .frame = 9 };
    mm_entry* found;
    set_key(&key, 1, 1, 3);
    CHECK(mm_lookup(&table, &key, &now, &found) == MM_MISS_NEW && !found);
    value.pipeline = 77;
    mm_store(&table, &key, &now, &value);
    CHECK(mm_lookup(&table, &key, &now, &found) == MM_HIT && found && found->value.pipeline == 77);
    mm_validity later = now;
    later.texture_generation = 1;
    CHECK(mm_lookup(&table, &key, &later, &found) == MM_MISS_TEXTURE_GENERATION && !found);
    value.pipeline = 78;
    mm_store(&table, &key, &later, &value);
    CHECK(mm_lookup(&table, &key, &later, &found) == MM_HIT && found->value.pipeline == 78);
    /* the same words under another hash are another key, and equal hashes with other words are too */
    set_key(&key, 1, 2, 4);
    CHECK(mm_lookup(&table, &key, &now, &found) == MM_MISS_NEW_PROGRAM);
    set_key(&key, 2, 1, 3);
    CHECK(mm_lookup(&table, &key, &later, &found) != MM_HIT && !found);
    set_key(&key, 5, 1, 900);
    CHECK(mm_lookup(&table, &key, &now, &found) == MM_MISS_NEW);
    /* a fifth key of one set pushes one out: named as such in that frame, as the frame's miss in the next */
    memset(&table, 0, sizeof table);
    for (uint32_t i = 0; i <= MM_WAYS; i++) { set_key(&key, i, 1, (i + 1u) * MM_SETS); mm_store(&table, &key, &now, &value); }
    uint32_t pushed_out = 0, lost = 0;
    for (uint32_t i = 0; i <= MM_WAYS; i++) {
        set_key(&key, i, 1, (i + 1u) * MM_SETS);
        const mm_outcome outcome = mm_lookup(&table, &key, &now, &found);
        if (outcome != MM_HIT) { lost++; pushed_out = i; CHECK(outcome == MM_MISS_COLLISION); }
    }
    CHECK(lost == 1);
    set_key(&key, pushed_out, 1, (pushed_out + 1u) * MM_SETS);
    later = now; later.frame++;
    CHECK(mm_lookup(&table, &key, &later, &found) == MM_MISS_FRAME);
}

static void test_slots(void)
{
    static mm_entry entry;
    int a, b;
    entry.value.loaded = (mm_slots){ &a, &b, 3 };
    const mm_slots same = { &a, &b, 3 };
    CHECK(mm_same_slots(&entry, &same));
    const mm_slots uploaded = { &a, &b, 4 };
    CHECK(!mm_same_slots(&entry, &uploaded));
    CHECK(mm_same_slots(&entry, &uploaded));
    const mm_slots moved_vp = { &b, &b, 4 }, moved_fp = { &b, &a, 4 };
    CHECK(!mm_same_slots(&entry, &moved_vp));
    CHECK(!mm_same_slots(&entry, &moved_fp));
}

static void test_store_rules(void)
{
    const mm_store_facts good = { .textures_reusable = 1, .every_unit_plain = 1 };
    mm_store_facts f = good;
    CHECK(mm_store_refusal(&f) == MM_STORE_OK);
    f = good; f.textures_reusable = 0; CHECK(mm_store_refusal(&f) == MM_REFUSED_TEXTURES_NOT_REUSABLE);
    f = good; f.every_unit_plain = 0; CHECK(mm_store_refusal(&f) == MM_REFUSED_NOT_PLAIN);
    f = good; f.unit_shares_target = 1; CHECK(mm_store_refusal(&f) == MM_REFUSED_SHARES_TARGET);
    f = good; f.unit_gpu_effect = 1; CHECK(mm_store_refusal(&f) == MM_REFUSED_GPU_EFFECT);
    f = good; f.depth_bounds = 1; CHECK(mm_store_refusal(&f) == MM_REFUSED_DEPTH_BOUNDS);
    f = good; f.framebuffer_fetch = 1; CHECK(mm_store_refusal(&f) == MM_REFUSED_FRAMEBUFFER_FETCH);
    f = good; f.pipeline_none = 1; CHECK(mm_store_refusal(&f) == MM_REFUSED_PIPELINE_NONE);
    f = good; f.pipeline_fixed = 1; CHECK(mm_store_refusal(&f) == MM_REFUSED_PIPELINE_FIXED);
    f = good; f.textures_moved = 1; CHECK(mm_store_refusal(&f) == MM_REFUSED_TEXTURES_MOVED);
}

static void test_comparison(void)
{
    static mm_value memo, actual;
    memset(&memo, 0, sizeof memo);
    memo.n_units = 3;
    memo.units[0] = (mm_unit){ 4, 40, 1 }; memo.units[1] = (mm_unit){ 5, 50, 1 }; memo.units[2] = (mm_unit){ 4, 40, 1 };
    actual = memo;
    CHECK(mm_compare(&memo, &actual, actual.fp_constants) == 0);
#define FIELD_CASE(field, change) do { actual = memo; change; CHECK(mm_compare(&memo, &actual, memo.fp_constants) == 1u << (field)); } while (0)
    FIELD_CASE(MM_FIELD_TEXTURES, actual.textures[3] = 1);
    FIELD_CASE(MM_FIELD_SAMPLERS, actual.samplers[3].wrap_s = 1);
    FIELD_CASE(MM_FIELD_TEXTURE_MASK, actual.tex_mask = 1);
    FIELD_CASE(MM_FIELD_VERTEX_TEXTURES, actual.vtextures[1] = 1);
    FIELD_CASE(MM_FIELD_VERTEX_SAMPLERS, actual.vsamplers[1].wrap_s = 1);
    FIELD_CASE(MM_FIELD_VERTEX_TEXTURE_MASK, actual.vtex_mask = 1);
    FIELD_CASE(MM_FIELD_PIPELINE, actual.pipeline = 1);
    FIELD_CASE(MM_FIELD_FRAMEBUFFER_FETCH, actual.fbf_applied = 1);
    FIELD_CASE(MM_FIELD_FP_CONSTANTS, actual.fp_constants = &actual);
    FIELD_CASE(MM_FIELD_UNITS, actual.units[1].cache_entry = 6);
    FIELD_CASE(MM_FIELD_UNITS, actual.units[1].levels = 2);
    actual = memo;
    actual.loaded.vp_gen = 9;
    CHECK(mm_compare(&memo, &actual, actual.fp_constants) == 0);
#undef FIELD_CASE
    const uint32_t shared[3] = { 13, 12, 13 };
    CHECK(mm_use_serials_match(&memo, 10, 13, shared));
    CHECK(!mm_use_serials_match(&memo, 10, 10, shared));
    CHECK(!mm_use_serials_match(&memo, 10, 14, shared));
    const uint32_t swapped[3] = { 12, 13, 12 };
    CHECK(!mm_use_serials_match(&memo, 10, 13, swapped));
}

int main(void)
{
    test_key();
    test_validity();
    test_table();
    test_slots();
    test_store_rules();
    test_comparison();
    printf("material memo: %d checks, %d failed\n", s_checks, s_failed);
    return s_failed != 0;
}
