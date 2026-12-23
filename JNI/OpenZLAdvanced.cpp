#include "OpenZLCompressor.h"
#include "OpenZLNativeSupport.h"
#include "OpenZLTypedFrame.h"
#include "generated/io_github_hybledav_OpenZLDecodedStreams.h"
#include "openzl/cpp/CCtx.hpp"
#include "openzl/cpp/DCtx.hpp"
#include "openzl/cpp/Input.hpp"
#include "openzl/cpp/FrameInfo.hpp"
#include "openzl/cpp/Output.hpp"
#include "openzl/codecs/zl_lz.h"
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <vector>

namespace {
struct PendingJavaException {};
void checkJava(JNIEnv* env) { if (env->ExceptionCheck()) throw PendingJavaException{}; }

template<class T> struct Local {
    JNIEnv* env;
    T value;
    Local(JNIEnv* e, T v) : env(e), value(v) { checkJava(e); }
    ~Local() { if (value) env->DeleteLocalRef(value); }
    Local(const Local&) = delete;
};
void nativeFailure(JNIEnv* env, const char* operation, int code,
                   const char* message, const char* context)
{
    if (env->ExceptionCheck()) return;
    Local<jclass> cls(env, env->FindClass("io/github/hybledav/OpenZLException"));
    if (!cls.value) throw std::runtime_error("Unable to resolve OpenZLException class");
    jmethodID ctor = env->GetMethodID(cls.value, "<init>", "(ILjava/lang/String;Ljava/lang/String;Ljava/lang/String;)V");
    checkJava(env);
    if (!ctor) throw std::runtime_error("Unable to resolve OpenZLException constructor");
    // Local checks pending Java exceptions after each allocation. Also stop
    // immediately if a JNI implementation returned null without an exception.
    Local<jstring> op(env, env->NewStringUTF(operation));
    if (!op.value) throw std::bad_alloc();
    Local<jstring> msg(env, env->NewStringUTF(message));
    if (!msg.value) throw std::bad_alloc();
    Local<jstring> ctx(env, env->NewStringUTF(context));
    if (!ctx.value) throw std::bad_alloc();
    Local<jobject> error(env, env->NewObject(cls.value, ctor, code, op.value, msg.value, ctx.value));
    if (!error.value) throw std::bad_alloc();
    env->Throw(static_cast<jthrowable>(error.value));
}
} // namespace

void translateOpenZLException(JNIEnv* env, const char* operation) noexcept
{
    if (env->ExceptionCheck()) {
        return;
    }
    try {
        try {
            throw;
        } catch (const std::bad_alloc&) {
            throw;
        } catch (const openzl::Exception& e) {
            const std::string context(e.errorContext().data(), e.errorContext().size());
            nativeFailure(env, operation, e.code() ? static_cast<int>(*e.code()) : -1,
                    e.what(), context.c_str());
        } catch (const std::exception& e) {
            nativeFailure(env, operation, -1, e.what(), "");
        }
    } catch (const PendingJavaException&) {
    } catch (const std::bad_alloc&) {
        throwNew(env, JniRefs().outOfMemoryError, "Native allocation failed");
    } catch (...) {
        throwNew(env, JniRefs().illegalStateException, "Native operation failed");
    }
}

namespace {
std::string bytes(JNIEnv* env, jbyteArray data)
{
    std::string result(static_cast<size_t>(env->GetArrayLength(data)), '\0');
    if (!result.empty()) env->GetByteArrayRegion(data, 0, static_cast<jsize>(result.size()), reinterpret_cast<jbyte*>(result.data()));
    checkJava(env);
    return result;
}
jbyteArray byteArray(JNIEnv* env, const void* ptr, size_t size) {
    auto result = copyByteArrayToJava(env, ptr, size);
    checkJava(env);
    return result;
}
jbyteArray compressInputs(JNIEnv* env, jobject self, jobjectArray descriptors,
                          bool hasDirectInputs)
{
    auto* state = getState(env, self);
    if (!state) return nullptr;
    try {
        Local<jclass> cls(env, env->FindClass("io/github/hybledav/TypedInput"));
        const auto typeField = env->GetFieldID(cls.value, "type", "I"); checkJava(env);
        const auto widthField = env->GetFieldID(cls.value, "width", "I"); checkJava(env);
        const auto dataField = env->GetFieldID(cls.value, "data", "[B"); checkJava(env);
        const auto lensField = env->GetFieldID(cls.value, "lengths", "[I"); checkJava(env);
        jfieldID directDataField = nullptr;
        if (hasDirectInputs) {
            directDataField = env->GetFieldID(cls.value, "directData", "Ljava/nio/ByteBuffer;");
            checkJava(env);
        }
        const jsize count = env->GetArrayLength(descriptors);
        std::vector<std::vector<uint64_t>> storage(static_cast<size_t>(count));
        std::vector<std::vector<uint32_t>> lengths(static_cast<size_t>(count));
        const uint64_t emptyInput = 0;
        std::vector<openzl::Input> inputs;
        inputs.reserve(count);
        for (jsize i = 0; i < count; ++i) {
            Local<jobject> descriptor(env, env->GetObjectArrayElement(descriptors, i));
            const jint type = env->GetIntField(descriptor.value, typeField); checkJava(env);
            const jint width = env->GetIntField(descriptor.value, widthField); checkJava(env);
            Local<jbyteArray> data(env, static_cast<jbyteArray>(env->GetObjectField(descriptor.value, dataField)));
            size_t size;
            const void* ptr;
            if (data.value) {
                size = static_cast<size_t>(env->GetArrayLength(data.value));
                storage[i].resize(size / sizeof(uint64_t) + 1);
                if (size) env->GetByteArrayRegion(data.value, 0, checkedJavaArraySize(size), reinterpret_cast<jbyte*>(storage[i].data()));
                checkJava(env);
                ptr = storage[i].data();
            } else {
                if (!directDataField) throw std::invalid_argument("Missing array input");
                // The descriptors array keeps each slice and its backing memory reachable until compression returns.
                Local<jobject> buffer(env, env->GetObjectField(descriptor.value, directDataField));
                const jlong capacity = env->GetDirectBufferCapacity(buffer.value);
                checkJava(env);
                if (capacity < 0) throw std::invalid_argument("Cannot access direct input buffer");
                size = static_cast<size_t>(capacity);
                ptr = size ? env->GetDirectBufferAddress(buffer.value) : &emptyInput;
                checkJava(env);
                if (!ptr) throw std::invalid_argument("Cannot access direct input buffer");
            }
            switch (type) {
                case 0: inputs.push_back(openzl::Input::refSerial(ptr, size)); break;
                case 1: inputs.push_back(openzl::Input::refStruct(ptr, width, size / width)); break;
                case 2: inputs.push_back(openzl::Input::refNumeric(ptr, width, size / width)); break;
                case 3: {
                    Local<jintArray> lens(env, static_cast<jintArray>(env->GetObjectField(descriptor.value, lensField)));
                    const jsize n = env->GetArrayLength(lens.value);
                    lengths[i].resize(n);
                    if (n) env->GetIntArrayRegion(lens.value, 0, n, reinterpret_cast<jint*>(lengths[i].data()));
                    checkJava(env);
                    inputs.push_back(openzl::Input::refString(ptr, size, lengths[i].data(), n));
                    break;
                }
                default: throw std::invalid_argument("Unknown input type");
            }
        }
        state->compressionWarningsVisible = false;
        const auto output = openzl::CCtxRef(state->cctx).compress(inputs);
        state->compressionWarningsVisible = true;
        return byteArray(env, output.data(), output.size());
    } catch (...) { translateOpenZLException(env, "compressInputs"); return nullptr; }
}
}

extern "C" JNIEXPORT jbyteArray JNICALL Java_io_github_hybledav_OpenZLCompressor_compressInputsNative(
        JNIEnv* env, jobject self, jobjectArray descriptors) try
{
    return compressInputs(env, self, descriptors, false);
} catch (...) {
    translateOpenZLException(env, "compressInputs");
    return nullptr;
}

extern "C" JNIEXPORT jbyteArray JNICALL Java_io_github_hybledav_OpenZLCompressor_compressBorrowedInputsNative(
        JNIEnv* env, jobject self, jobjectArray descriptors) try
{
    return compressInputs(env, self, descriptors, true);
} catch (...) {
    translateOpenZLException(env, "compressBorrowedInputs");
    return nullptr;
}

extern "C" JNIEXPORT jobjectArray JNICALL Java_io_github_hybledav_OpenZLCompressor_decompressOutputsNative(
        JNIEnv* env, jobject self, jbyteArray frame) try
{
    auto* state = getState(env, self);
    if (!state) return nullptr;
    try {
        const auto input = bytes(env, frame);
        // Reject metadata that cannot be represented by Java arrays before
        // the upstream decoder attempts to allocate the corresponding outputs.
        const openzl::FrameInfo info(input);
        checkedJavaArraySize(info.numOutputs());
        for (size_t i = 0; i < info.numOutputs(); ++i) {
            checkedJavaArraySize(info.outputContentSize(i));
            if (info.outputType(i) == openzl::Type::String) {
                checkedJavaArraySize(info.unwrap(ZL_FrameInfo_getNumElts(info.get(), checkedJavaArraySize(i))));
            }
        }
        state->decompressionWarningsVisible = false;
        const auto outputs = openzl::DCtxRef(state->dctx).decompress(input);
        state->decompressionWarningsVisible = true;
        Local<jclass> cls(env, env->FindClass("io/github/hybledav/TypedOutput"));
        const auto ctor = env->GetMethodID(cls.value, "<init>", "(II[B[I)V"); checkJava(env);
        auto result = env->NewObjectArray(checkedJavaArraySize(outputs.size()), cls.value, nullptr); checkJava(env);
        for (size_t i = 0; i < outputs.size(); ++i) {
            const auto& out = outputs[i];
            int type;
            switch (out.type()) {
                case openzl::Type::Serial: type = 0; break;
                case openzl::Type::Struct: type = 1; break;
                case openzl::Type::Numeric: type = 2; break;
                case openzl::Type::String: type = 3; break;
                default: throw std::runtime_error("Unknown output type");
            }
            Local<jbyteArray> data(env, byteArray(env, out.ptr(), out.contentSize()));
            const jsize n = type == 3 ? checkedJavaArraySize(out.numElts()) : 0;
            Local<jintArray> lens(env, env->NewIntArray(n));
            if (n) env->SetIntArrayRegion(lens.value, 0, n, reinterpret_cast<const jint*>(out.stringLens()));
            checkJava(env);
            Local<jobject> item(env, env->NewObject(cls.value, ctor, type, type == 3 ? 0 : checkedJavaArraySize(out.eltWidth()), data.value, lens.value));
            env->SetObjectArrayElement(result, checkedJavaArraySize(i), item.value); checkJava(env);
        }
        return result;
    } catch (...) { translateOpenZLException(env, "decompressOutputs"); return nullptr; }
} catch (...) {
    translateOpenZLException(env, "decompressOutputs");
    return nullptr;
}

namespace {
constexpr size_t kStreamMetadataWords = 7;
constexpr size_t kStreamMetadataBytes = kStreamMetadataWords * sizeof(uint32_t);

bool packedOutputsFit(const ZL_FrameInfo* info, size_t count, uint64_t capacity)
{
    if (capacity < sizeof(uint32_t)) return false;
    uint64_t remaining = capacity - sizeof(uint32_t);
    if (count > remaining / kStreamMetadataBytes) return false;
    remaining -= count * static_cast<uint64_t>(kStreamMetadataBytes);
    for (size_t i = 0; i < count; ++i) {
        const auto output = checkedJavaArraySize(i);
        const auto size = openzl::unwrap(ZL_FrameInfo_getDecompressedSize(info, output));
        if (size > remaining) return false;
        remaining -= size;
        if (openzl::Type(openzl::unwrap(ZL_FrameInfo_getOutputType(info, output))) == openzl::Type::String) {
            // Older frames cannot report the number of strings before decode.
            const auto elements = ZL_FrameInfo_getNumElts(info, output);
            if (ZL_isError(elements)) return false;
            const auto countElts = ZL_validResult(elements);
            if (countElts > remaining / sizeof(uint32_t)) return false;
            remaining -= countElts * static_cast<uint64_t>(sizeof(uint32_t));
        }
    }
    return true;
}

int typedOutputKind(openzl::Type type)
{
    switch (type) {
        case openzl::Type::Serial: return 0;
        case openzl::Type::Struct: return 1;
        case openzl::Type::Numeric: return 2;
        case openzl::Type::String: return 3;
        default: throw std::invalid_argument("Unknown output type");
    }
}

void putNativeRegion(JNIEnv* env, jbyteArray output, size_t& position, const void* src, size_t bytes)
{
    if (bytes == 0) return;
    env->SetByteArrayRegion(output, checkedJavaArraySize(position), checkedJavaArraySize(bytes), static_cast<const jbyte*>(src));
    checkJava(env);
    position += bytes;
}

template <size_t Words>
void putMetadata(JNIEnv* env, jbyteArray output, size_t& position, const std::array<uint32_t, Words>& words)
{
    std::array<jbyte, Words * 4> encoded;
    for (size_t i = 0; i < Words; ++i) {
        for (size_t j = 0; j < 4; ++j) {
            encoded[i * 4 + j] = static_cast<jbyte>((words[i] >> (j * 8)) & 0xFF);
        }
    }
    putNativeRegion(env, output, position, encoded.data(), encoded.size());
}

struct TypedStreamSpec {
    int type;
    size_t width;
    size_t count;
    size_t payload;
    size_t lengthBytes;
    openzl::poly::optional<int> metadata;
};
} // namespace

namespace {
// Keep at most one idle frame across threads. Nested visitors and concurrent
// calls own distinct contexts. Never hold the cache lock while decoding.
using FramePtr = std::unique_ptr<openzl::jni::TypedFrame>;
std::mutex idleMutex;
FramePtr idleFrame;

FramePtr acquireFrame()
{
    {
        std::lock_guard<std::mutex> lock(idleMutex);
        if (idleFrame) return std::move(idleFrame);
    }
    return std::make_unique<openzl::jni::TypedFrame>();
}

void releaseFrame(FramePtr frame) noexcept
{
    // Only successfully opened frames reach closeNative. Failed decodes
    // destroy their context on the open path. Drop unusually large storage.
    if (!frame || frame->input.capacity() > 65536 || frame->outputs.capacity() > 64) return;
    frame->outputs.clear();
    frame->input.clear();
    try {
        frame->decoder.resetParameters();
        std::lock_guard<std::mutex> lock(idleMutex);
        if (!idleFrame) idleFrame = std::move(frame);
    } catch (...) {
        // Reuse is optional. Destruction remains safe during exception unwinding.
    }
}

jint openTypedFrame(
        JNIEnv* env,
        jbyteArray compressed,
        size_t inputSize,
        jbyteArray workspace,
        jint metadataKey,
        jlongArray opened)
{
    if (compressed == nullptr || workspace == nullptr) {
        throwNew(env, JniRefs().nullPointerException, "Typed frame and workspace are required");
        return -1;
    }
    try {
        std::array<char, 512> prefix;
        const size_t prefixSize = std::min(prefix.size(), inputSize);
        if (prefixSize > 0) {
            env->GetByteArrayRegion(compressed, 0, checkedJavaArraySize(prefixSize), reinterpret_cast<jbyte*>(prefix.data()));
            checkJava(env);
        }
        using FrameInfo = std::unique_ptr<ZL_FrameInfo, decltype(&ZL_FrameInfo_free)>;
        FrameInfo info(ZL_FrameInfo_create(prefix.data(), prefixSize), ZL_FrameInfo_free);
        auto frame = acquireFrame();
        auto& fullInput = frame->input;
        const auto readRest = [&] {
            fullInput.resize(inputSize);
            std::memcpy(fullInput.data(), prefix.data(), prefixSize);
            env->GetByteArrayRegion(compressed, checkedJavaArraySize(prefixSize), checkedJavaArraySize(inputSize - prefixSize),
                    reinterpret_cast<jbyte*>(fullInput.data() + prefixSize));
            checkJava(env);
        };
        if (!info && inputSize > prefixSize) {
            // A valid header may extend beyond the prefix. Let the original parser retry.
            readRest();
            info.reset(ZL_FrameInfo_create(fullInput.data(), fullInput.size()));
        }
        if (!info) {
            throw openzl::ExceptionBuilder("FrameInfo: Corrupt OpenZL compressed frame")
                    .withErrorCode(ZL_ErrorCode_corruption)
                    .build();
        }
        const size_t count = openzl::unwrap(ZL_FrameInfo_getNumOutputs(info.get()));
        const auto capacity = static_cast<size_t>(env->GetArrayLength(workspace));
        if (!packedOutputsFit(info.get(), count, capacity)) return -1;

        if (inputSize > prefixSize && fullInput.empty()) readRest();
        if (fullInput.empty()) fullInput.assign(prefix.data(), prefixSize);
        frame->decode(count);
        const auto& outputs = frame->outputs;
        auto publish = [&] (jint size) {
            jlong ptr = reinterpret_cast<jlong>(frame.get());
            env->SetLongArrayRegion(opened, 0, 1, &ptr);
            checkJava(env);
            frame.release();
            return size;
        };
        std::vector<TypedStreamSpec> specs;
        specs.reserve(outputs.size());
        size_t actual = sizeof(uint32_t);
        if (outputs.size() != count) throw std::runtime_error("Decoded stream count differs from the frame header");
        for (const auto& stream : outputs) {
            const int type = typedOutputKind(stream.type());
            const size_t size = stream.contentSize();
            const size_t countElts = stream.numElts();
            if (countElts > static_cast<size_t>(std::numeric_limits<jsize>::max())) return publish(-1);
            const size_t width = type == 3 ? 0 : stream.eltWidth();
            if (kStreamMetadataBytes > capacity - actual) return publish(-1);
            actual += kStreamMetadataBytes;
            if (size > capacity - actual) return publish(-1);
            actual += size;
            if (type == 3 && countElts > (capacity - actual) / sizeof(uint32_t)) return publish(-1);
            const size_t lens = type == 3 ? countElts * sizeof(uint32_t) : 0;
            actual += lens;
            specs.push_back({type, width, countElts, size, lens, stream.getIntMetadata(metadataKey)});
        }

        size_t position = 0;
        putMetadata(env, workspace, position, std::array<uint32_t, 1>{static_cast<uint32_t>(count)});
        for (size_t i = 0; i < count; ++i) {
            const auto& spec = specs[i];
            const auto& stream = outputs[i];
            putMetadata(env, workspace, position, std::array<uint32_t, kStreamMetadataWords>{
                    static_cast<uint32_t>(spec.type), static_cast<uint32_t>(spec.width),
                    static_cast<uint32_t>(spec.count), spec.metadata.has_value() ? uint32_t(1) : uint32_t(0),
                    spec.metadata.has_value() ? static_cast<uint32_t>(*spec.metadata) : uint32_t(0),
                    static_cast<uint32_t>(spec.payload), static_cast<uint32_t>(spec.lengthBytes),
            });
            putNativeRegion(env, workspace, position, stream.ptr(), spec.payload);
            if (spec.lengthBytes != 0) putNativeRegion(env, workspace, position, stream.stringLens(), spec.lengthBytes);
        }
        return publish(checkedJavaArraySize(position));
    } catch (...) {
        translateOpenZLException(env, "decodeInto");
        return -1;
    }
}

} // namespace

extern "C" JNIEXPORT void JNICALL Java_io_github_hybledav_OpenZLDecodedStreams_checkOutputLimitNative(
        JNIEnv* env, jclass, jbyteArray compressed, jlong maxOutputBytes) try
{
    try {
        const auto input = bytes(env, compressed);
        const openzl::FrameInfo info(input);
        if (!packedOutputsFit(info.get(), info.numOutputs(), static_cast<uint64_t>(maxOutputBytes))) {
            throwIllegalState(env, "OpenZL frame is outside the verified decoded stream budget");
        }
    } catch (...) {
        translateOpenZLException(env, "checkOutputLimit");
    }
} catch (...) {
    translateOpenZLException(env, "checkOutputLimit");
}

extern "C" JNIEXPORT jint JNICALL Java_io_github_hybledav_OpenZLDecodedStreams_openIntoNative(
        JNIEnv* env, jclass, jbyteArray compressed, jint length, jbyteArray workspace, jint metadataKey, jlongArray opened) try
{
    if (compressed == nullptr) {
        throwNew(env, JniRefs().nullPointerException, "Typed input is required");
        return -1;
    }
    if (length < 0 || length > env->GetArrayLength(compressed)) {
        throwNew(env, JniRefs().illegalArgumentException, "Invalid typed input length");
        return -1;
    }
    return openTypedFrame(env, compressed, static_cast<size_t>(length), workspace, metadataKey, opened);
} catch (...) {
    translateOpenZLException(env, "openInto");
    return -1;
}

extern "C" JNIEXPORT void JNICALL Java_io_github_hybledav_OpenZLDecodedStreams_closeNative(
        JNIEnv*, jclass, jlong address)
{
    releaseFrame(FramePtr(reinterpret_cast<openzl::jni::TypedFrame*>(address)));
}

extern "C" JNIEXPORT void JNICALL Java_io_github_hybledav_OpenZLCompressor_setOptionsNative(
        JNIEnv* env, jobject self, jboolean decompression, jintArray values) try
{
    auto* state = getState(env, self);
    if (!state) return;
    constexpr int cids[] = {2, 3, 4, 5, 6, 7, 11, 12};
    constexpr int dids[] = {2, 3, 4};
    const int* ids = decompression ? dids : cids;
    const int count = decompression ? 3 : 8;
    try {
        std::vector<jint> next(count), previous(count);
        env->GetIntArrayRegion(values, 0, count, next.data()); checkJava(env);
        for (int i = 0; i < count; ++i) previous[i] = decompression
                ? ZL_DCtx_getParameter(state->dctx, static_cast<ZL_DParam>(ids[i]))
                : ZL_CCtx_getParameter(state->cctx, static_cast<ZL_CParam>(ids[i]));
        for (int i = 0; i < count; ++i) {
            auto report = decompression
                    ? ZL_DCtx_setParameter(state->dctx, static_cast<ZL_DParam>(ids[i]), next[i])
                    : ZL_CCtx_setParameter(state->cctx, static_cast<ZL_CParam>(ids[i]), next[i]);
            if (ZL_isError(report)) {
                // Capture context before rollback calls can invalidate upstream error storage.
                const std::string context = decompression
                        ? ZL_DCtx_getErrorContextString(state->dctx, report)
                        : ZL_CCtx_getErrorContextString(state->cctx, report);
                const int code = static_cast<int>(ZL_RES_code(report));
                for (int k = 0; k <= i; ++k) {
                    if (decompression) (void)ZL_DCtx_setParameter(state->dctx, static_cast<ZL_DParam>(ids[k]), previous[k]);
                    else (void)ZL_CCtx_setParameter(state->cctx, static_cast<ZL_CParam>(ids[k]), previous[k]);
                }
                nativeFailure(env, "setOptions", code, ZL_ErrorCode_toString(static_cast<ZL_ErrorCode>(code)), context.c_str());
                return;
            }
        }
    } catch (...) { translateOpenZLException(env, "setOptions"); }
} catch (...) {
    translateOpenZLException(env, "setOptions");
}

extern "C" JNIEXPORT void JNICALL Java_io_github_hybledav_OpenZLCompressor_configureLzNative(
        JNIEnv* env, jobject self, jintArray values) try
{
    auto* state = getState(env, self);
    if (!state) return;
    try {
        constexpr int ids[] = {1, 100, 101, 103, 104, 105, 106, 10000, 10001, 102};
        jint settings[10];
        env->GetIntArrayRegion(values, 0, 10, settings); checkJava(env);
        std::vector<ZL_IntParam> params;
        // Entropy thresholds use -1 for unspecified; explicit zero is meaningful.
        for (int i = 0; i < 10; ++i) if ((i == 7 || i == 8) ? settings[i] >= 0 : settings[i] != 0) params.push_back({ids[i], settings[i]});
        ZL_LocalParams local{};
        local.intParams = {params.data(), params.size()};
        ZL_ParameterizedGraphDesc desc{};
        desc.graph = ZL_GRAPH_LZ;
        desc.localParams = &local;
        const auto graph = ZL_Compressor_registerParameterizedGraph(state->compressor.get(), &desc);
        if (graphEquals(graph, ZL_GRAPH_ILLEGAL)) throw std::runtime_error("Unable to register LZ parameters");
        state->setGraph(graph);
    } catch (...) { translateOpenZLException(env, "configureLz"); }
} catch (...) {
    translateOpenZLException(env, "configureLz");
}

extern "C" JNIEXPORT jobjectArray JNICALL Java_io_github_hybledav_OpenZLCompressor_getWarningsNative(
        JNIEnv* env, jobject self, jboolean decompression) try
{
    auto* state = getState(env, self);
    if (!state) return nullptr;
    try {
        const bool visible = decompression ? state->decompressionWarningsVisible : state->compressionWarningsVisible;
        const auto warnings = !visible ? ZL_Error_Array{nullptr, 0}
                : decompression ? ZL_DCtx_getWarnings(state->dctx) : ZL_CCtx_getWarnings(state->cctx);
        Local<jclass> cls(env, env->FindClass("io/github/hybledav/OpenZLWarning"));
        const auto ctor = env->GetMethodID(cls.value, "<init>", "(ILjava/lang/String;Ljava/lang/String;)V"); checkJava(env);
        auto result = env->NewObjectArray(checkedJavaArraySize(warnings.size), cls.value, nullptr); checkJava(env);
        for (size_t i = 0; i < warnings.size; ++i) {
            const auto error = warnings.errors[i];
            Local<jstring> message(env, env->NewStringUTF(ZL_E_codeStr(error)));
            Local<jstring> context(env, env->NewStringUTF(decompression
                    ? ZL_DCtx_getErrorContextString_fromError(state->dctx, error)
                    : ZL_CCtx_getErrorContextString_fromError(state->cctx, error)));
            Local<jobject> item(env, env->NewObject(cls.value, ctor, static_cast<int>(ZL_E_code(error)), message.value, context.value));
            env->SetObjectArrayElement(result, checkedJavaArraySize(i), item.value); checkJava(env);
        }
        return result;
    } catch (...) { translateOpenZLException(env, "getWarnings"); return nullptr; }
} catch (...) {
    translateOpenZLException(env, "getWarnings");
    return nullptr;
}
