// The pinned OpenZL version exposes no public scratch capacity query.
// Compile its decoder here instead of editing the FetchContent checkout.
#include "openzl/decompress/decompress2.c"

int OpenZLJni_decoderFitsBudget(const ZL_DCtx* ctx, size_t remaining);

// Called after successful decompression and output cleanup. This limits
// retained arenas and header vectors, not codec state or peak decode memory.
int OpenZLJni_decoderFitsBudget(const ZL_DCtx* ctx, size_t remaining)
{
    const Arena* arenas[] = {
        ctx->chunkArena, ctx->decoderWkspArena, ctx->fusionWkspArena, ctx->streamArena
    };
    for (size_t i = 0; i < sizeof(arenas) / sizeof(arenas[0]); ++i) {
        size_t bytes = ALLOC_Arena_memAllocated(arenas[i]);
        if (bytes > remaining) return 0;
        remaining -= bytes;
    }

    size_t nodes = VECTOR_CAPACITY(ctx->dfh.nodes);
    if (nodes > remaining / sizeof(DFH_NodeInfo)) return 0;
    remaining -= nodes * sizeof(DFH_NodeInfo);
    size_t sizes = VECTOR_CAPACITY(ctx->dfh.storedStreamSizes);
    if (sizes > remaining / sizeof(size_t)) return 0;
    remaining -= sizes * sizeof(size_t);
    return VECTOR_CAPACITY(ctx->dfh.regenDistances) <= remaining / sizeof(uint32_t);
}
