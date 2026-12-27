#ifndef SPU_HOST_PUT_H
#define SPU_HOST_PUT_H

#include <stdbool.h>
#include <stdint.h>

struct spu_context;
typedef void (*spu_put_ls_hook_fn)(struct spu_context*, uint32_t lsa, uint32_t ea, uint32_t size);

typedef struct {
    spu_put_ls_hook_fn local_store_hook;
    bool (*can_publish)(const struct spu_context*);
    void (*before_publish)(uint32_t ea, uint32_t size);
} spu_host_put_hooks;

extern spu_put_ls_hook_fn g_spu_put_ls_hook;
extern const spu_host_put_hooks* g_spu_host_put_hooks;

/* The one PUT a hook armed may leave out [skip_from, skip_to) of its bytes: they are dead (the segment went to the GPU in their place). */
typedef struct {
    uint32_t skip_from, skip_to;
} spu_put_skip;
typedef int (*spu_put_skip_fn)(const void* source, uint32_t ea, uint32_t size, spu_put_skip* skip);
#if defined(_MSC_VER)
__declspec(selectany) spu_put_skip_fn g_spu_put_skip_hook = 0;
#else
__attribute__((weak)) spu_put_skip_fn g_spu_put_skip_hook = 0;
#endif

/* Called with the local store of a lifted run that has just ended, however it ended. */
typedef void (*spu_run_end_fn)(const uint8_t* ls);
#if defined(_MSC_VER)
__declspec(selectany) spu_run_end_fn g_spu_run_end_hook = 0;
#else
__attribute__((weak)) spu_run_end_fn g_spu_run_end_hook = 0;
#endif

/* A local-store hook can rewrite its source. Use its host equivalent only
 * when that adapter owns the installed hook and the worker is eligible. */
static inline bool spu_host_put_allowed(const struct spu_context* worker)
{
    const spu_host_put_hooks* hooks = g_spu_host_put_hooks;
    return !g_spu_put_ls_hook ||
           (hooks && hooks->local_store_hook == g_spu_put_ls_hook && hooks->can_publish(worker));
}

static inline void spu_host_put_notify(uint32_t ea, uint32_t size)
{
    const spu_host_put_hooks* hooks = g_spu_host_put_hooks;
    if (g_spu_put_ls_hook && hooks && hooks->local_store_hook == g_spu_put_ls_hook)
        hooks->before_publish(ea, size);
}

#endif
