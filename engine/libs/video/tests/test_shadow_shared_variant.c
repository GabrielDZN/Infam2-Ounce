/* Test the actual program-owned pipeline cache and its failure/lifetime paths
 * separately from the grouped draw fixture. Use real offscreen pipelines. */
#include "mdi_test_vk.h"
#include "shadow_instance_fixture.c"

static mdi_rig *rig;
static VkShaderModule fragment;
static unsigned builds;
static int reject_build;

VkResult fixture_make_pipeline(VkShaderModule shader, VkPipeline *out)
{
    ++builds;
    if (reject_build) return VK_ERROR_OUT_OF_HOST_MEMORY;
    const mdi_rig_pipeline_state less = {1, 1, VK_COMPARE_OP_LESS, 15};
    *out = mdi_rig_make_pipeline_with_state(rig, shader, fragment, rig->layout1, less);
    return VK_SUCCESS;
}

void check_shadow_variants(mdi_rig *g, VkShaderModule fs, VkPipeline original, const u32 *words, size_t count)
{
    rig = g;
    fragment = fs;
    for (int fail = 0; fail <= 1; ++fail) {
        fixture_init(g->device, g->layout1, original, words, count);
        builds = 0;
        reject_build = fail;
        const shadow_rows *rows = NULL;
        assert(!vk_shadow_shared_variant(&program, VK_ENG_TOPOLOGIES, original, &rows));
        assert(!rows && !builds);
        VkPipeline packed = vk_shadow_shared_variant(&program, 0, original, &rows);
        assert(builds == 1 && !!packed == !fail && !!rows == !fail);
        const shadow_rows *again = NULL;
        assert(vk_shadow_shared_variant(&program, 0, original, &again) == packed);
        assert(again == rows && builds == 1);
        reject_build = 0;
        VkPipeline ordinary = vk_shadow_variant(&program, 0, original);
        assert(ordinary && ordinary != packed && builds == 2);
        assert(vk_shadow_variant(&program, 0, original) == ordinary && builds == 2);
        assert(vk_shadow_shared_variant(&program, 0, original, &again) == packed && builds == 2);
        if (!fail) {
            assert(rows && rows != &program.shadow->layout && rows->count == program.shadow->layout.count);
            assert(rows->count == 7 && rows->source[0] == 19 && rows->source[1] == 512 && rows->source[2] == 513);
            for (unsigned i = 0; i < 4; ++i) assert(rows->source[3+i] == 256+i);
        }
        fixture_release();
        assert(!program.shadow);
    }
    const shadow_rows *none = NULL;
    builds = 0;
    fixture_init(g->device, g->layout1, original, words, 4);
    assert(!vk_shadow_shared_variant(&program, 0, original, &none));
    assert(!vk_shadow_variant(&program, 0, original) && !none && !builds);
    fixture_release();
    rig = NULL;
}
