// Use the same private context layout and budget function as the JNI build.
#include "OpenZLDecoderBudget.c"

int growDecoderStorage(ZL_DCtx* ctx, int mode)
{
    if (mode == 0) {
        if (!ALLOC_Arena_malloc(ctx->decoderWkspArena, 300 * 1024)) return 0;
    } else if (mode == 1) {
        if (VECTOR_RESERVE(ctx->dfh.nodes, 8192) < 8192) return 0;
    } else {
        if (!ALLOC_Arena_malloc(ctx->chunkArena, 150 * 1024)) return 0;
        if (!ALLOC_Arena_malloc(ctx->fusionWkspArena, 150 * 1024)) return 0;
    }
    cleanAllBuffers(ctx);
    return 1;
}
