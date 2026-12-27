/* Included by edge223_record.h on hosts without the console's write tracker (the job replay).
 *
 * A write tracker that sees every write, built from what the jobs themselves read: each DMA GET that delivers guest
 * bytes copies them into a shadow of the guest space and, where they differ from what the shadow held, moves the version
 * of the pages concerned. The page versions follow the console tracker's rules (a page counts writes only once armed; a
 * distrusted page stays distrusted). It exists to exercise the identity proofs end to end where no guest memory exists;
 * it proves nothing about the console tracker's coverage. PS3_EDGE_RECORD_SHADOW=1. */
#ifndef EDGE223_RECORD_SHADOW_H
#define EDGE223_RECORD_SHADOW_H
#include <pthread.h>
#include <sys/mman.h>

enum {
    ERS_PAGE_SHIFT = 12,
    ERS_PAGES = 1 << (32 - ERS_PAGE_SHIFT)
};
#define ERS_SPACE (UINT64_C(1) << 32)
#define ERS_DISTRUSTED UINT64_MAX

static uint8_t *g_ers_bytes;
static uint64_t *g_ers_version;
static pthread_mutex_t g_ers_lock = PTHREAD_MUTEX_INITIALIZER;
static _Thread_local struct { uint32_t lsa, size; uint64_t ea; } t_ers_get;

static int ers_range(uint32_t ea, uint32_t bytes, uint32_t *first, uint32_t *last)
{
    if (!g_ers_bytes || !ea || !bytes || (uint64_t)ea + bytes > ERS_SPACE) return 0;
    *first = ea >> ERS_PAGE_SHIFT;
    *last = (uint32_t)(((uint64_t)ea + bytes - 1) >> ERS_PAGE_SHIFT);
    return 1;
}

static int ers_query_locked(uint32_t first, uint32_t last, uint64_t *stamp)
{
    uint64_t total = 0;
    for (uint32_t page = first; page <= last; page++) {
        if (!g_ers_version[page] || g_ers_version[page] == ERS_DISTRUSTED) return 0;
        total += g_ers_version[page];
    }
    *stamp += total;
    return 1;
}

static int ers_arm(uint32_t ea, uint32_t bytes, uint64_t *stamp)
{
    uint32_t first, last;
    if (!ers_range(ea, bytes, &first, &last)) return 0;
    pthread_mutex_lock(&g_ers_lock);
    int ok = 1;
    for (uint32_t page = first; page <= last && ok; page++) {
        if (g_ers_version[page] == ERS_DISTRUSTED) ok = 0;
        else if (!g_ers_version[page]) g_ers_version[page] = 1;
    }
    ok = ok && ers_query_locked(first, last, stamp);
    pthread_mutex_unlock(&g_ers_lock);
    return ok;
}

static int ers_query(uint32_t ea, uint32_t bytes, uint64_t *stamp)
{
    uint32_t first, last;
    if (!ers_range(ea, bytes, &first, &last)) return 0;
    pthread_mutex_lock(&g_ers_lock);
    const int ok = ers_query_locked(first, last, stamp);
    pthread_mutex_unlock(&g_ers_lock);
    return ok;
}

static const uint8_t *ers_guest(uint32_t ea, uint32_t bytes)
{
    uint32_t first, last;
    return ers_range(ea, bytes, &first, &last) ? g_ers_bytes + ea : NULL;
}

static void ers_distrust(uint32_t ea, uint32_t bytes)
{
    uint32_t first, last;
    if (!ers_range(ea, bytes, &first, &last)) return;
    pthread_mutex_lock(&g_ers_lock);
    for (uint32_t page = first; page <= last; page++) g_ers_version[page] = ERS_DISTRUSTED;
    pthread_mutex_unlock(&g_ers_lock);
}

static void ers_store(uint32_t ea, const uint8_t *bytes, uint32_t size)
{
    uint32_t first, last;
    if (!ers_range(ea, size, &first, &last)) return;
    pthread_mutex_lock(&g_ers_lock);
    for (uint32_t page = first; page <= last; page++) {
        const uint64_t page_start = (uint64_t)page << ERS_PAGE_SHIFT;
        const uint64_t from = page_start > ea ? page_start : ea;
        const uint64_t to = page_start + (1u << ERS_PAGE_SHIFT) < (uint64_t)ea + size ? page_start + (1u << ERS_PAGE_SHIFT) : (uint64_t)ea + size;
        const uint8_t *const source = bytes + (from - ea);
        if (memcmp(g_ers_bytes + from, source, to - from) &&
            g_ers_version[page] && g_ers_version[page] != ERS_DISTRUSTED) g_ers_version[page]++;
        memcpy(g_ers_bytes + from, source, to - from);
    }
    pthread_mutex_unlock(&g_ers_lock);
}

static void *ers_before(spu_context *spu, uint32_t lsa, uint64_t ea, uint32_t size)
{
    (void)spu;
    if (!size || ea > UINT32_MAX) return NULL;
    t_ers_get.lsa = lsa;
    t_ers_get.ea = ea;
    t_ers_get.size = size;
    return &t_ers_get;
}

static void ers_after(spu_context *spu, void *token)
{
    (void)token;
    const uint32_t local = t_ers_get.lsa & (SPU_LS_SIZE - 1);
    if (local + t_ers_get.size > SPU_LS_SIZE) return;
    ers_store((uint32_t)t_ers_get.ea, spu->ls + local, t_ers_get.size);
}

static const spu_egpu_record_tracker g_ers_tracker = { ers_arm, ers_query, ers_guest, ers_distrust };
static const spu_get_observer g_ers_observer = { ers_before, ers_after };

static const spu_egpu_record_tracker *edge_record_shadow_install(void)
{
    if (__atomic_load_n(&g_spu_get_observer, __ATOMIC_RELAXED)) return NULL;
    void *const bytes = mmap(NULL, ERS_SPACE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    uint64_t *const versions = calloc(ERS_PAGES, sizeof *versions);
    if (bytes == MAP_FAILED || !versions) {
        if (bytes != MAP_FAILED) munmap(bytes, ERS_SPACE);
        free(versions);
        return NULL;
    }
    g_ers_bytes = bytes;
    g_ers_version = versions;
    __atomic_store_n(&g_spu_get_observer, &g_ers_observer, __ATOMIC_RELEASE);
    return &g_ers_tracker;
}
#endif
