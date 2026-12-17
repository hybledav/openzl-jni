#include "OpenZLCompressor.h"
#include "OpenZLArrayElements.h"
#include "OpenZLLegacyJni.h"
#include "OpenZLNativeSupport.h"
#include "openzl/zl_compress.h"
#include "openzl/zl_decompress.h"
#include <cstdio>
#include <limits>
#include <stdexcept>

namespace {

void logCompressionFailure(NativeState* state, ZL_Report result)
{
    std::fprintf(stderr, "ZL_CCtx_compress failed: error code %ld\n",
            static_cast<long>(ZL_RES_code(result)));
    const char* context = ZL_CCtx_getErrorContextString(state->cctx, result);
    if (context != nullptr) {
        std::fprintf(stderr, "ZL_CCtx_compress context: %s\n", context);
    }
}

void logDecompressionFailure(ZL_Report result, jint inputSize, size_t outputCapacity)
{
    std::fprintf(stderr,
            "ZL_DCtx_decompress failed: error code %ld, input size %ld, output buffer size %zu\n",
            static_cast<long>(ZL_RES_code(result)), static_cast<long>(inputSize), outputCapacity);
}

jint finishArrayWrite(JNIEnv* env, jbyteArray dst, jint offset, jint capacity,
        const OpenZLArrayElements<jbyteArray, jbyte>& destination, ZL_Report result)
{
    const size_t size = ZL_RES_value(result);
    if (size > static_cast<size_t>(capacity)) {
        throw std::length_error("OpenZL result exceeds the destination range");
    }
    const jint written = static_cast<jint>(size);
    if (destination.isCopy() && written > 0) {
        env->SetByteArrayRegion(dst, offset, written, destination.get() + offset);
    }
    return env->ExceptionCheck() ? -1 : written;
}

} // namespace

extern "C" JNIEXPORT jint JNICALL Java_io_github_hybledav_OpenZLCompressor_compressIntoNative(JNIEnv* env,
        jobject obj,
        jbyteArray src,
        jint srcOff,
        jint srcLen,
        jbyteArray dst,
        jint dstOff,
        jint dstLen) try
{
    auto* state = getState(env, obj);
    if (!ensureState(state, "compressInto")) {
        return -1;
    }
    state->compressionWarningsVisible = true;
    if (!checkArrayRange(env, src, srcOff, srcLen, "src") || !checkArrayRange(env, dst, dstOff, dstLen, "dst")) {
        return -1;
    }

    const auto source = byteArrayElements(env, src);
    if (source.get() == nullptr) {
        throwArrayAllocationError(env);
        return -1;
    }
    const auto destination = byteArrayElements(env, dst);
    if (destination.get() == nullptr) {
        throwArrayAllocationError(env);
        return -1;
    }

    const ZL_Report result = ZL_CCtx_compress(state->cctx,
            destination.get() + dstOff,
            static_cast<size_t>(dstLen),
            source.get() + srcOff,
            static_cast<size_t>(srcLen));
    if (ZL_isError(result)) {
        logCompressionFailure(state, result);
        return -1;
    }

    return finishArrayWrite(env, dst, dstOff, dstLen, destination, result);
} catch (...) {
    translateOpenZLException(env, "compressInto");
    return -1;
}

extern "C" JNIEXPORT jbyteArray JNICALL Java_io_github_hybledav_OpenZLCompressor_compress(JNIEnv* env, jobject obj, jbyteArray input) try
{
    auto* state = getState(env, obj);
    if (!ensureState(state, "compress")) {
        return nullptr;
    }
    state->compressionWarningsVisible = true;

    if (input == nullptr) {
        throwNew(env, JniRefs().nullPointerException, "input is null");
        return nullptr;
    }

    const size_t len = static_cast<size_t>(env->GetArrayLength(input));
    const size_t bound = ZL_compressBound(len);
    uint8_t* dstPtr = state->outputScratch.ensure(bound);
    ZL_Report result{};
    {
        const auto source = byteArrayElements(env, input);
        if (source.get() == nullptr) {
            throwArrayAllocationError(env);
            return nullptr;
        }
        result = ZL_CCtx_compress(state->cctx, dstPtr, bound, source.get(), len);
    }

    if (ZL_isError(result)) {
        logCompressionFailure(state, result);
        return nullptr;
    }

    const size_t compressedSize = ZL_RES_value(result);
    auto output = copyByteArrayToJava(env, dstPtr, compressedSize);
    if (output != nullptr) {
        state->outputScratch.setSize(compressedSize);
    }
    return output;
} catch (...) {
    translateOpenZLException(env, "compress");
    return nullptr;
}

extern "C" JNIEXPORT jbyteArray JNICALL Java_io_github_hybledav_OpenZLCompressor_decompress(JNIEnv* env, jobject obj, jbyteArray input) try
{
    auto* state = getState(env, obj);
    if (!ensureState(state, "decompress")) {
        return nullptr;
    }
    state->decompressionWarningsVisible = true;

    if (input == nullptr) {
        throwNew(env, JniRefs().nullPointerException, "input is null");
        return nullptr;
    }

    const jsize len = env->GetArrayLength(input);
    size_t outCap;
    ZL_Report result{};
    {
        const auto source = byteArrayElements(env, input);
        if (source.get() == nullptr) {
            throwArrayAllocationError(env);
            return nullptr;
        }

        const ZL_Report sizeReport = ZL_getDecompressedSize(source.get(), static_cast<size_t>(len));
        if (ZL_isError(sizeReport)) {
            std::fprintf(stderr, "ZL_getDecompressedSize failed: error code %ld, input size %ld\n",
                    static_cast<long>(ZL_RES_code(sizeReport)), static_cast<long>(len));
            return nullptr;
        }

        outCap = ZL_RES_value(sizeReport);
        checkedJavaArraySize(outCap);
        uint8_t* dstPtr = state->outputScratch.ensure(outCap);
        result = ZL_DCtx_decompress(state->dctx, dstPtr, outCap, source.get(), static_cast<size_t>(len));
    }

    if (ZL_isError(result)) {
        logDecompressionFailure(result, len, outCap);
        return nullptr;
    }

    const size_t decompressedSize = ZL_RES_value(result);
    auto output = copyByteArrayToJava(env, state->outputScratch.ptr(), decompressedSize);
    if (output != nullptr) {
        state->outputScratch.setSize(decompressedSize);
    }
    return output;
} catch (...) {
    translateOpenZLException(env, "decompress");
    return nullptr;
}

extern "C" JNIEXPORT jbyteArray JNICALL Java_io_github_hybledav_OpenZLCompressor_decompressNative(
        JNIEnv* env, jobject obj, jbyteArray input)
{
    return Java_io_github_hybledav_OpenZLCompressor_decompress(env, obj, input);
}

extern "C" JNIEXPORT jint JNICALL Java_io_github_hybledav_OpenZLCompressor_decompressIntoNative(JNIEnv* env,
        jobject obj,
        jbyteArray src,
        jint srcOff,
        jint srcLen,
        jbyteArray dst,
        jint dstOff,
        jint dstLen) try
{
    auto* state = getState(env, obj);
    if (!ensureState(state, "decompressInto")) {
        return -1;
    }
    state->decompressionWarningsVisible = true;
    if (!checkArrayRange(env, src, srcOff, srcLen, "src") || !checkArrayRange(env, dst, dstOff, dstLen, "dst")) {
        return -1;
    }

    const auto source = byteArrayElements(env, src);
    if (source.get() == nullptr) {
        throwArrayAllocationError(env);
        return -1;
    }
    const auto destination = byteArrayElements(env, dst);
    if (destination.get() == nullptr) {
        throwArrayAllocationError(env);
        return -1;
    }

    const ZL_Report result = ZL_DCtx_decompress(state->dctx,
            destination.get() + dstOff,
            static_cast<size_t>(dstLen),
            source.get() + srcOff,
            static_cast<size_t>(srcLen));
    if (ZL_isError(result)) {
        logDecompressionFailure(result, srcLen, static_cast<size_t>(dstLen));
        return -1;
    }

    return finishArrayWrite(env, dst, dstOff, dstLen, destination, result);
} catch (...) {
    translateOpenZLException(env, "decompressInto");
    return -1;
}

extern "C" JNIEXPORT jlong JNICALL Java_io_github_hybledav_OpenZLCompressor_getDecompressedSizeNative(JNIEnv* env,
        jobject obj,
        jbyteArray input) try
{
    auto* state = getState(env, obj);
    if (!ensureState(state, "getDecompressedSize")) {
        return -1;
    }

    if (input == nullptr) {
        throwNew(env, JniRefs().nullPointerException, "input is null");
        return -1;
    }

    const size_t len = static_cast<size_t>(env->GetArrayLength(input));
    ZL_Report sizeReport{};
    {
        const OpenZLArrayElements source(env, static_cast<jarray>(input),
                &JNIEnv::GetPrimitiveArrayCritical, &JNIEnv::ReleasePrimitiveArrayCritical);
        if (source.get() == nullptr) {
            throwArrayAllocationError(env);
            return -1;
        }
        sizeReport = ZL_getDecompressedSize(source.get(), len);
    }
    if (ZL_isError(sizeReport)) {
        return -1;
    }
    const size_t size = ZL_RES_value(sizeReport);
    if (size > static_cast<size_t>(std::numeric_limits<jlong>::max())) {
        throw std::length_error("Decompressed size exceeds Java long range");
    }
    return static_cast<jlong>(size);
} catch (...) {
    translateOpenZLException(env, "getDecompressedSize");
    return -1;
}
