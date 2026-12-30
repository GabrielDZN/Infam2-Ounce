/* spu_edge_get_log.inc (included by spu_channels.c): a short per-thread log of the DMA GETs one image made (PS3_EDGE_BONES_GPU).
 * The Edge job's bone palette is assembled from one or two GETs of guest memory; the log tells the palette's consumer where
 * each piece came from. It is a hint for finding a piece again, never a source of bytes. */
#include "spu_edge_bones.h"

int g_spu_edge_get_image;

spu_edge_get_log* spu_edge_get_log_thread(void)
{
    static SPU_THREAD_LOCAL spu_edge_get_log log;
    return &log;
}

static void spu_edge_get_note(spu_context* ctx, uint32_t ea, const uint8_t* ls, uint32_t bytes)
{
    const int image = __atomic_load_n(&g_spu_edge_get_image, __ATOMIC_RELAXED);
    if (ctx->image_id != image && ctx->resident_ovl != image) return;
    spu_edge_get_log* log = spu_edge_get_log_thread();
    spu_edge_get_record* record = &log->record[log->count % SPU_EDGE_GET_LOG_ENTRIES];
    record->local_address = (uint32_t)(ls - SPU_LS_BASE(ctx));
    record->effective_address = ea;
    record->bytes = bytes;
    log->count++;
}
