#include "OpenZLCompressor.h"
#include "OpenZLArrayElements.h"
#include "OpenZLNativeSupport.h"
#include "openzl/zl_decompress.h"
#include <cstdint>
#include <limits>
#include <memory>
#include <stdexcept>
#include <vector>

namespace {

constexpr size_t kFrameMetadataFields = 6;
constexpr size_t kOutputMetadataFields = 3;
constexpr jlong kMixedOutputTypes = -1;
constexpr jlong kUnknownGraphId = -2; // OpenZLGraph.UNKNOWN
constexpr jlong kUnknownElementCount = -1;

std::vector<jlong> describeFrameInternal(const void* data, size_t length)
{
    std::unique_ptr<ZL_FrameInfo, decltype(&ZL_FrameInfo_free)> owned(
            ZL_FrameInfo_create(data, length), ZL_FrameInfo_free);
    auto* frameInfo = owned.get();
    if (frameInfo == nullptr) {
        throw std::runtime_error("Failed to create frame info");
    }

    ZL_Report formatReport = ZL_FrameInfo_getFormatVersion(frameInfo);
    if (ZL_isError(formatReport)) {
        throw std::runtime_error("Unable to read frame format version");
    }

    ZL_Report outputsReport = ZL_FrameInfo_getNumOutputs(frameInfo);
    if (ZL_isError(outputsReport)) {
        throw std::runtime_error("Unable to read frame outputs");
    }

    const size_t numOutputs = ZL_RES_value(outputsReport);
    if (numOutputs == 0) {
        throw std::runtime_error("Frame does not expose outputs");
    }
    if (numOutputs > (static_cast<size_t>(std::numeric_limits<jsize>::max()) - kFrameMetadataFields)
            / kOutputMetadataFields) {
        throw std::length_error("Frame output metadata exceeds the Java array limit");
    }

    std::vector<jlong> meta(kFrameMetadataFields);
    meta.reserve(kFrameMetadataFields + numOutputs * kOutputMetadataFields);
    const auto maxJavaLong = static_cast<uint64_t>(std::numeric_limits<jlong>::max());
    uint64_t originalSize = 0;
    jlong flavor = 0;
    jlong singleOutputCount = kUnknownElementCount;
    for (size_t i = 0; i < numOutputs; ++i) {
        const auto output = static_cast<int>(i);
        const auto sizeReport = ZL_FrameInfo_getDecompressedSize(frameInfo, output);
        const auto typeReport = ZL_FrameInfo_getOutputType(frameInfo, output);
        if (ZL_isError(sizeReport) || ZL_isError(typeReport)) {
            throw std::runtime_error("Unable to determine frame output size or type");
        }
        const auto size = ZL_RES_value(sizeReport);
        if (size > maxJavaLong - originalSize) {
            throw std::length_error("Decoded frame payload size exceeds the Java long range");
        }
        originalSize += size;
        const auto type = static_cast<jlong>(ZL_RES_value(typeReport));
        if (i == 0) {
            flavor = type;
        } else if (flavor != type) {
            flavor = kMixedOutputTypes;
        }

        const auto countReport = ZL_FrameInfo_getNumElts(frameInfo, output);
        jlong count = kUnknownElementCount;
        if (!ZL_isError(countReport) && ZL_RES_value(countReport) <= maxJavaLong) {
            count = static_cast<jlong>(ZL_RES_value(countReport));
        }
        if (numOutputs == 1) {
            singleOutputCount = count;
        }
        meta.push_back(type);
        meta.push_back(static_cast<jlong>(size));
        meta.push_back(count);
    }

    // Keep the summary prefix compatible with existing Java callers. The
    // format exposes output metadata but does not identify the encoder graph.
    meta[0] = static_cast<jlong>(originalSize);
    meta[1] = static_cast<jlong>(length);
    meta[2] = flavor;
    meta[3] = kUnknownGraphId;
    meta[4] = singleOutputCount;
    meta[5] = static_cast<jlong>(ZL_RES_value(formatReport));
    return meta;
}

jlongArray toJavaMetadata(JNIEnv* env, const std::vector<jlong>& meta)
{
    const jsize length = checkedJavaArraySize(meta.size());
    jlongArray result = env->NewLongArray(length);
    if (result == nullptr) {
        throwArrayAllocationError(env);
        return nullptr;
    }
    env->SetLongArrayRegion(result, 0, length, meta.data());
    return env->ExceptionCheck() ? nullptr : result;
}

} // namespace

extern "C" JNIEXPORT jlongArray JNICALL Java_io_github_hybledav_OpenZLCompressor_describeFrameNative(
        JNIEnv* env, jobject, jbyteArray src) try
{
    if (src == nullptr) {
        throwNew(env, JniRefs().nullPointerException, "compressed");
        return nullptr;
    }
    const size_t length = static_cast<size_t>(env->GetArrayLength(src));
    std::vector<jlong> meta;
    {
        const auto source = byteArrayElements(env, src);
        if (source.get() == nullptr) {
            throwArrayAllocationError(env);
            return nullptr;
        }
        meta = describeFrameInternal(source.get(), length);
    }
    return toJavaMetadata(env, meta);
} catch (...) {
    translateOpenZLException(env, "inspect");
    return nullptr;
}

extern "C" JNIEXPORT jlongArray JNICALL Java_io_github_hybledav_OpenZLCompressor_describeFrameDirectNative(
        JNIEnv* env, jobject, jobject buffer, jint position, jint length) try
{
    if (!ensureDirectRange(env, buffer, position, length, "compressed")) {
        return nullptr;
    }
    auto* base = static_cast<const uint8_t*>(env->GetDirectBufferAddress(buffer));
    if (!base) {
        return nullptr;
    }
    return toJavaMetadata(env, describeFrameInternal(base + position, static_cast<size_t>(length)));
} catch (...) {
    translateOpenZLException(env, "inspect");
    return nullptr;
}
