/* Analyze both specializations without Vulkan. The Python verifier interprets
 * the actual generated addresses independently of both layout builders. */
#include <assert.h>
#include <stdio.h>
#include "vk_shadow_spirv.h"

int main(int argc, char **argv)
{
    assert(argc == 3);
    FILE *f = fopen(argv[1], "rb");
    assert(f && !fseek(f, 0, SEEK_END));
    const long bytes = ftell(f);
    assert(bytes > 0 && bytes % 4 == 0);
    rewind(f);
    uint32_t *src = malloc(bytes);
    assert(src && fread(src, 1, bytes, f) == (size_t)bytes && !fclose(f));
    shadow_rows before = {0}, after = {0};
    size_t n = 0, m = 0;
    uint32_t *ordinary = shadow_instance_spirv(src, bytes / 4, &before, &n);
    uint32_t *shared = shadow_shared_spirv(src, bytes / 4, &after, &m);
    assert(!!ordinary == !!n && !!n == !!before.count);
    assert(!!shared == !!m && !!m == !!after.count);
    for (unsigned i = 0; i < before.count; ++i) printf("%u ", before.source[i]);
    puts("");
    for (unsigned i = 0; i < after.count; ++i) printf("%u ", after.source[i]);
    puts("");
    if (shared) {
        f = fopen(argv[2], "wb");
        assert(f && fwrite(shared, 4, m, f) == m && !fclose(f));
    }
    free(src);
    free(ordinary);
    free(shared);
    return 0;
}
