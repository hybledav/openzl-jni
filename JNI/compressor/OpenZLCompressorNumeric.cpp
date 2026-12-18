#include "OpenZLCompressor.h"
#include "OpenZLArrayElements.h"
#include "OpenZLNativeSupport.h"
#include "openzl/zl_compress.h"
#include "openzl/zl_data.h"
#include "openzl/zl_decompress.h"
#include <algorithm>
#include <limits>
#include <memory>
#include <stdexcept>
#include <vector>

namespace {

template <class Array, class Element>
jbyteArray compressNumeric(JNIEnv* env, jobject obj, Array data, const char* operation,
        Element* (JNIEnv::*get)(Array, jboolean*), void (JNIEnv::*release)(Array, Element*, jint)) try
{
    auto* state = getState(env, obj);
    if (!ensureState(state, operation)) {
        return nullptr;
    }
    if (data == nullptr) {
        throwNew(env, JniRefs().nullPointerException, "data");
        return nullptr;
    }

    const size_t count = static_cast<size_t>(env->GetArrayLength(data));
    if (count > std::numeric_limits<size_t>::max() / sizeof(Element)) {
        throw std::length_error("Numeric input exceeds native size limit");
    }
    const size_t inputSize = count * sizeof(Element);
    const size_t bound = ZL_compressBound(inputSize);
    if (bound < inputSize) {
        throw std::length_error("Compression buffer exceeds native size limit");
    }
    auto scratch = state->outputScratch.acquire(bound);

    ZL_Report report{};
    {
        const OpenZLArrayElements source(env, data, get, release);
        if (source.get() == nullptr) {
            throwArrayAllocationError(env);
            return nullptr;
        }
        const std::unique_ptr<ZL_TypedRef, decltype(&ZL_TypedRef_free)> typedRef(
                ZL_TypedRef_createNumeric(source.get(), sizeof(Element), count), ZL_TypedRef_free);
        if (!typedRef) {
            throw std::bad_alloc();
        }
        state->compressionWarningsVisible = false;
        report = ZL_CCtx_compressTypedRef(state->cctx, scratch.data(), bound, typedRef.get());
        state->compressionWarningsVisible = !ZL_isError(report);
    }

    if (ZL_isError(report)) {
        return nullptr;
    }

    const size_t produced = ZL_RES_value(report);
    return copyByteArrayToJava(env, scratch.data(), produced);
} catch (...) {
    translateOpenZLException(env, operation);
    return nullptr;
}

template <class Array, class Element>
Array decompressNumeric(JNIEnv* env, jobject obj, jbyteArray src, const char* operation, const char* typeError,
        Array (JNIEnv::*newArray)(jsize), void (JNIEnv::*setRegion)(Array, jsize, jsize, const Element*)) try
{
    auto* state = getState(env, obj);
    if (!ensureState(state, operation)) {
        return nullptr;
    }
    if (src == nullptr) {
        throwNew(env, JniRefs().nullPointerException, "compressed");
        return nullptr;
    }

    const size_t len = static_cast<size_t>(env->GetArrayLength(src));
    ZL_OutputInfo info{};
    ZL_Report report{};
    std::vector<Element> buffer;
    {
        const auto source = byteArrayElements(env, src);
        if (source.get() == nullptr) {
            throwArrayAllocationError(env);
            return nullptr;
        }
        const ZL_Report sizeReport = ZL_getDecompressedSize(source.get(), len);
        if (ZL_isError(sizeReport)) {
            return nullptr;
        }
        const size_t elementCapacity = std::max<size_t>(1, ZL_RES_value(sizeReport) / sizeof(Element));
        checkedJavaArraySize(elementCapacity);
        buffer.resize(elementCapacity);
        state->decompressionWarningsVisible = false;
        report = ZL_DCtx_decompressTyped(state->dctx, &info, buffer.data(), buffer.size() * sizeof(Element),
                source.get(), len);
        state->decompressionWarningsVisible = !ZL_isError(report);
    }

    if (ZL_isError(report)) {
        return nullptr;
    }
    if (info.type != ZL_Type_numeric || info.fixedWidth != sizeof(Element)) {
        throwNew(env, JniRefs().illegalStateException, typeError);
        return nullptr;
    }
    if (info.numElts > buffer.size()) {
        throw std::length_error("Decompressed array exceeds native buffer capacity");
    }
    const jsize count = checkedJavaArraySize(info.numElts);
    Array result = (env->*newArray)(count);
    if (result == nullptr) {
        throwArrayAllocationError(env);
        return nullptr;
    }
    if (count > 0) {
        (env->*setRegion)(result, 0, count, buffer.data());
    }
    return env->ExceptionCheck() ? nullptr : result;
} catch (...) {
    translateOpenZLException(env, operation);
    return nullptr;
}

} // namespace

extern "C" JNIEXPORT jbyteArray JNICALL Java_io_github_hybledav_OpenZLCompressor_compressIntsNative(JNIEnv* env, jobject obj, jintArray data)
{
    return compressNumeric(env, obj, data, "compressInts", &JNIEnv::GetIntArrayElements, &JNIEnv::ReleaseIntArrayElements);
}

extern "C" JNIEXPORT jbyteArray JNICALL Java_io_github_hybledav_OpenZLCompressor_compressLongsNative(JNIEnv* env, jobject obj, jlongArray data)
{
    return compressNumeric(env, obj, data, "compressLongs", &JNIEnv::GetLongArrayElements, &JNIEnv::ReleaseLongArrayElements);
}

extern "C" JNIEXPORT jbyteArray JNICALL Java_io_github_hybledav_OpenZLCompressor_compressFloatsNative(JNIEnv* env, jobject obj, jfloatArray data)
{
    return compressNumeric(env, obj, data, "compressFloats", &JNIEnv::GetFloatArrayElements, &JNIEnv::ReleaseFloatArrayElements);
}

extern "C" JNIEXPORT jbyteArray JNICALL Java_io_github_hybledav_OpenZLCompressor_compressDoublesNative(JNIEnv* env, jobject obj, jdoubleArray data)
{
    return compressNumeric(env, obj, data, "compressDoubles", &JNIEnv::GetDoubleArrayElements, &JNIEnv::ReleaseDoubleArrayElements);
}

extern "C" JNIEXPORT jintArray JNICALL Java_io_github_hybledav_OpenZLCompressor_decompressIntsNative(JNIEnv* env, jobject obj, jbyteArray src)
{
    return decompressNumeric(env, obj, src, "decompressInts", "Compressed stream is not an int array",
            &JNIEnv::NewIntArray, &JNIEnv::SetIntArrayRegion);
}

extern "C" JNIEXPORT jlongArray JNICALL Java_io_github_hybledav_OpenZLCompressor_decompressLongsNative(JNIEnv* env, jobject obj, jbyteArray src)
{
    return decompressNumeric(env, obj, src, "decompressLongs", "Compressed stream is not a long array",
            &JNIEnv::NewLongArray, &JNIEnv::SetLongArrayRegion);
}

extern "C" JNIEXPORT jfloatArray JNICALL Java_io_github_hybledav_OpenZLCompressor_decompressFloatsNative(JNIEnv* env, jobject obj, jbyteArray src)
{
    return decompressNumeric(env, obj, src, "decompressFloats", "Compressed stream is not a float array",
            &JNIEnv::NewFloatArray, &JNIEnv::SetFloatArrayRegion);
}

extern "C" JNIEXPORT jdoubleArray JNICALL Java_io_github_hybledav_OpenZLCompressor_decompressDoublesNative(JNIEnv* env, jobject obj, jbyteArray src)
{
    return decompressNumeric(env, obj, src, "decompressDoubles", "Compressed stream is not a double array",
            &JNIEnv::NewDoubleArray, &JNIEnv::SetDoubleArrayRegion);
}
