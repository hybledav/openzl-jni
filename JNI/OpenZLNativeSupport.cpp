#include "OpenZLNativeSupport.h"
#include "openzl/zl_version.h"
#include "openzl/zl_codec_output_cache.h"
#include "openzl/codecs/zl_transformer.h"

#include <array>
#include <cstdio>
#include <limits>
#include <mutex>
#include <new>
#include <stdexcept>
#include <string>
#include <utility>
#include <type_traits>

namespace {

CachedJNIRefs gJNIRefs;

constexpr int MAX_GLOBAL_CACHE = 8;
constexpr size_t MAX_RETAINED_OUTPUT_BYTES = 1024 * 1024;
NativeState* globalCache[MAX_GLOBAL_CACHE];
int globalCacheSize = 0;
std::mutex globalCacheMutex;
thread_local std::unique_ptr<NativeState> tlsCachedState;

jclass makeGlobalClassRef(JNIEnv* env, const char* name)
{
    jclass local = env->FindClass(name);
    if (!local) {
        return nullptr;
    }
    jclass global = static_cast<jclass>(env->NewGlobalRef(local));
    env->DeleteLocalRef(local);
    return global;
}

bool ensureExceptionClass(JNIEnv* env, jclass& target, const char* name)
{
    if (target != nullptr) {
        return true;
    }
    target = makeGlobalClassRef(env, name);
    return target != nullptr;
}

} // namespace

CachedJNIRefs& JniRefs()
{
    return gJNIRefs;
}

NativeState::ScratchBuffer::Checkout NativeState::ScratchBuffer::acquire(size_t required)
{
    Checkout checkout;
    if (required > MAX_RETAINED_OUTPUT_BYTES) {
        // Array-returning JNI calls copy the output before releasing their checkout.
        checkout.temporary_.reset(new uint8_t[required]);
        checkout.data_ = checkout.temporary_.get();
        return checkout;
    }
    if (capacity < required) {
        data.reset(new uint8_t[required]);
        capacity = required;
    }
    checkout.data_ = data.get();
    return checkout;
}

NativeState::NativeState(ZL_GraphID graph)
        : startingGraph(graph)
{
    std::unique_ptr<ZL_CCtx, decltype(&ZL_CCtx_free)> compressionContext(
            ZL_CCtx_create(), ZL_CCtx_free);
    std::unique_ptr<ZL_DCtx, decltype(&ZL_DCtx_free)> decompressionContext(
            ZL_DCtx_create(), ZL_DCtx_free);
    if (!compressionContext || !decompressionContext) {
        throw std::bad_alloc();
    }
    compressor.setParameter(openzl::CParam::FormatVersion, ZL_getDefaultEncodingVersion());
    applyDefaultParameters(compressionContext.get(), decompressionContext.get());
    configureGraph(compressionContext.get(), compressor.get(), startingGraph);
    cctx = compressionContext.release();
    dctx = decompressionContext.release();
}

NativeState::~NativeState()
{
    if (cctx) {
        ZL_CCtx_free(cctx);
    }
    if (dctx) {
        ZL_DCtx_free(dctx);
    }
}

void NativeState::expectSuccess(ZL_Report report, const char* action)
{
    if (ZL_isError(report)) {
        throw std::runtime_error(std::string(action)
                + " failed: error code "
                + std::to_string(static_cast<long>(ZL_RES_code(report))));
    }
}

void NativeState::applyDefaultParameters(ZL_CCtx* cctx, ZL_DCtx* dctx)
{
    expectSuccess(
            ZL_CCtx_setParameter(cctx, ZL_CParam_stickyParameters, 1),
            "ZL_CCtx_setParameter(stickyParameters)");
    expectSuccess(
            ZL_DCtx_setParameter(dctx, ZL_DParam_stickyParameters, 1),
            "ZL_DCtx_setParameter(stickyParameters)");
}

void NativeState::configureGraph(ZL_CCtx* cctx, ZL_Compressor* compressor, ZL_GraphID graph)
{
    expectSuccess(
            ZL_Compressor_selectStartingGraphID(compressor, graph),
            "ZL_Compressor_selectStartingGraphID");
    expectSuccess(
            ZL_CCtx_refCompressor(cctx, compressor),
            "ZL_CCtx_refCompressor");
    expectSuccess(
            ZL_CCtx_selectStartingGraphID(cctx, compressor, graph, nullptr),
            "ZL_CCtx_selectStartingGraphID");
}

void NativeState::setGraph(ZL_GraphID graph)
{
    configureGraph(cctx, compressor.get(), graph);
    startingGraph = graph;
}

void NativeState::reset()
{
    compressionWarningsVisible = false;
    decompressionWarningsVisible = false;
    expectSuccess(ZL_CCtx_resetParameters(cctx), "ZL_CCtx_resetParameters");
    expectSuccess(ZL_DCtx_resetParameters(dctx), "ZL_DCtx_resetParameters");
    applyDefaultParameters(cctx, dctx);
    ZL_DCtx_refDictLoader(dctx, dictionaryLoader
            ? ZL_FatBundleDictLoader_getDictLoader(dictionaryLoader->get()) : nullptr);
    configureGraph(cctx, compressor.get(), startingGraph);
}

void NativeState::setDictionaryBundle(const std::string& bundle)
{
    std::unique_ptr<openzl::FatBundleDictLoader> loader;
    if (!bundle.empty()) {
        loader = std::make_unique<openzl::FatBundleDictLoader>();
        loader->loadFatBundle(bundle);
    }
    ZL_DCtx_refDictLoader(dctx, loader
            ? ZL_FatBundleDictLoader_getDictLoader(loader->get()) : nullptr);
    dictionaryLoader = std::move(loader);
}

void NativeState::replaceConfiguration(openzl::Compressor&& newCompressor, ZL_GraphID graph,
        std::unique_ptr<openzl::FatBundleDictLoader>&& newLoader)
{
    // Both contexts borrow the new graph and dictionary. Prepare completely
    // separate contexts while the active ones retain their original owners.
    std::unique_ptr<ZL_CCtx, decltype(&ZL_CCtx_free)> compressionContext(
            ZL_CCtx_create(), ZL_CCtx_free);
    std::unique_ptr<ZL_DCtx, decltype(&ZL_DCtx_free)> decompressionContext(
            ZL_DCtx_create(), ZL_DCtx_free);
    if (!compressionContext || !decompressionContext) throw std::bad_alloc();
    applyDefaultParameters(compressionContext.get(), decompressionContext.get());
    configureGraph(compressionContext.get(), newCompressor.get(), graph);
    ZL_DCtx_refDictLoader(decompressionContext.get(), newLoader
            ? ZL_FatBundleDictLoader_getDictLoader(newLoader->get()) : nullptr);
    if (usesStackArena) {
        expectSuccess(ZL_CCtx_setDataArena(compressionContext.get(), ZL_DataArenaType_stack),
                "ZL_CCtx_setDataArena");
    }
    if (tryGraphCacheBudget != 0) {
        expectSuccess(ZL_CCtx_setTryGraphCacheBudget(compressionContext.get(), tryGraphCacheBudget),
                "ZL_CCtx_setTryGraphCacheBudget");
    }

    // All fallible preparation is complete. Release old borrowing contexts
    // before replacing their owners. No allocation or other fallible operation
    // may intervene between this point and installing the fully prepared state.
    static_assert(std::is_nothrow_move_assignable_v<openzl::Compressor>);
    ZL_CCtx_free(cctx);
    ZL_DCtx_free(dctx);
    compressor = std::move(newCompressor);
    dictionaryLoader = std::move(newLoader);
    cctx = compressionContext.release();
    dctx = decompressionContext.release();
    startingGraph = graph;
    compressionWarningsVisible = false;
    decompressionWarningsVisible = false;
}

bool initJniRefs(JNIEnv* env)
{
    auto& refs = JniRefs();
    if (!ensureExceptionClass(env, refs.nullPointerException, "java/lang/NullPointerException")) {
        return false;
    }
    if (!ensureExceptionClass(env, refs.illegalArgumentException, "java/lang/IllegalArgumentException")) {
        return false;
    }
    if (!ensureExceptionClass(env, refs.illegalStateException, "java/lang/IllegalStateException")) {
        return false;
    }
    if (!ensureExceptionClass(env, refs.outOfMemoryError, "java/lang/OutOfMemoryError")
            || env->ExceptionCheck()) {
        return false;
    }

    // JNI_OnLoad uses the class loader that loaded the native library. Resolve
    // the field on its declaring class, never on a caller's runtime subclass.
    // The local class reference is sufficient; a global reference would retain
    // the defining class loader indefinitely.
    jclass compressorClass = env->FindClass("io/github/hybledav/OpenZLCompressor");
    if (compressorClass == nullptr) {
        return false;
    }
    if (env->ExceptionCheck()) {
        env->DeleteLocalRef(compressorClass);
        return false;
    }
    jfieldID handleField = env->GetFieldID(compressorClass, "nativeHandle", "J");
    env->DeleteLocalRef(compressorClass);
    if (handleField == nullptr || env->ExceptionCheck()) {
        return false;
    }
    refs.nativeHandleField.store(handleField, std::memory_order_release);
    return true;
}

void clearJniRefs(JNIEnv* env)
{
    auto& refs = JniRefs();
    if (refs.nullPointerException) {
        env->DeleteGlobalRef(refs.nullPointerException);
        refs.nullPointerException = nullptr;
    }
    if (refs.illegalArgumentException) {
        env->DeleteGlobalRef(refs.illegalArgumentException);
        refs.illegalArgumentException = nullptr;
    }
    if (refs.illegalStateException) {
        env->DeleteGlobalRef(refs.illegalStateException);
        refs.illegalStateException = nullptr;
    }
    if (refs.outOfMemoryError) {
        env->DeleteGlobalRef(refs.outOfMemoryError);
        refs.outOfMemoryError = nullptr;
    }
    refs.nativeHandleField = nullptr;
}

static jfieldID requireNativeHandleField(JNIEnv* env, jobject obj)
{
    auto& refs = JniRefs();
    if (obj == nullptr) {
        throwNew(env, refs.nullPointerException, "Compressor instance is required");
        return nullptr;
    }
    jfieldID field = refs.nativeHandleField.load(std::memory_order_acquire);
    if (field == nullptr) {
        throwIllegalState(env, "Compressor native handle field is not initialized");
    }
    return field;
}

NativeState* acquireState(ZL_GraphID graph)
{
    std::unique_ptr<NativeState> state = std::move(tlsCachedState);
    if (!state) {
        std::lock_guard<std::mutex> lock(globalCacheMutex);
        if (globalCacheSize > 0) {
            state.reset(globalCache[--globalCacheSize]);
        }
    }
    if (!state) {
        return new NativeState(graph);
    }
    state->reset();
    state->setGraph(graph);
    return state.release();
}

void recycleState(NativeState* rawState) noexcept
{
    // The Cleaner may run without a Java caller. Own the state throughout the
    // reset so a failed cache preparation destroys it instead of escaping JNI.
    std::unique_ptr<NativeState> state(rawState);
    if (!state) {
        return;
    }
    try {
        // Detach references before dropping graphs and dictionaries from this owner.
        openzl::unwrap(ZL_CCtx_setTryGraphCacheBudget(state->cctx, 0));
        state->tryGraphCacheBudget = 0;
        openzl::unwrap(ZL_CCtx_resetParameters(state->cctx));
        openzl::unwrap(ZL_DCtx_resetParameters(state->dctx));
        state->setDictionaryBundle({});
        state->compressor = openzl::Compressor();
        state->startingGraph = ZL_GRAPH_ZSTD;
        state->compressor.setParameter(openzl::CParam::FormatVersion, ZL_getDefaultEncodingVersion());
        state->compressor.setParameter(openzl::CParam::CompressionLevel, ZL_COMPRESSIONLEVEL_DEFAULT);
        state->reset();
        if (state->usesStackArena) {
            openzl::unwrap(ZL_CCtx_setDataArena(state->cctx, ZL_DataArenaType_heap));
            state->usesStackArena = false;
        }
        if (!tlsCachedState) {
            tlsCachedState = std::move(state);
        } else {
            std::lock_guard<std::mutex> lock(globalCacheMutex);
            if (globalCacheSize < MAX_GLOBAL_CACHE) {
                globalCache[globalCacheSize++] = state.release();
            }
        }
    } catch (...) {
        // Caching is optional. Destruction is the safe fallback if reset fails.
    }
}

NativeState* getState(JNIEnv* env, jobject obj)
{
    jfieldID field = requireNativeHandleField(env, obj);
    if (field == nullptr) {
        return nullptr;
    }
    return reinterpret_cast<NativeState*>(env->GetLongField(obj, field));
}

void setNativeHandle(JNIEnv* env, jobject obj, NativeState* value)
{
    jfieldID field = requireNativeHandleField(env, obj);
    if (field == nullptr) {
        return;
    }
    env->SetLongField(obj, field, reinterpret_cast<jlong>(value));
}

void throwNew(JNIEnv* env, jclass clazz, const char* message) noexcept
{
    // A JNI allocation or callback may already have supplied the Java exception.
    if (env->ExceptionCheck()) {
        return;
    }
    if (clazz != nullptr) {
        env->ThrowNew(clazz, message);
        return;
    }
    jclass runtimeException = env->FindClass("java/lang/RuntimeException");
    if (runtimeException != nullptr) {
        env->ThrowNew(runtimeException, message);
        env->DeleteLocalRef(runtimeException);
    }
}

void throwArrayAllocationError(JNIEnv* env)
{
    if (!env->ExceptionCheck()) {
        throwNew(env, JniRefs().outOfMemoryError, "Unable to allocate or access Java array");
    }
}

jsize checkedJavaArraySize(size_t size)
{
    if (size > static_cast<size_t>(std::numeric_limits<jsize>::max())) {
        throw std::length_error("Output exceeds Java array limit");
    }
    return static_cast<jsize>(size);
}

jbyteArray copyByteArrayToJava(JNIEnv* env, const void* data, size_t size)
{
    const jsize length = checkedJavaArraySize(size);
    jbyteArray result = env->NewByteArray(length);
    if (result == nullptr) {
        throwArrayAllocationError(env);
        return nullptr;
    }
    if (length > 0) {
        env->SetByteArrayRegion(result, 0, length, static_cast<const jbyte*>(data));
    }
    return env->ExceptionCheck() ? nullptr : result;
}

void throwIllegalState(JNIEnv* env, const char* message) noexcept
{
    throwNew(env, JniRefs().illegalStateException, message);
}

void throwIllegalArgument(JNIEnv* env, const char* message) noexcept
{
    throwNew(env, JniRefs().illegalArgumentException, message);
}

bool ensureState(NativeState* state, const char* method)
{
    if (state != nullptr) {
        return true;
    }
    std::fprintf(stderr, "OpenZLCompressor.%s called after close()\n", method);
    return false;
}

bool checkArrayRange(JNIEnv* env,
        jbyteArray array,
        jint offset,
        jint length,
        const char* name)
{
    auto& refs = JniRefs();
    if (array == nullptr) {
        throwNew(env, refs.nullPointerException, name);
        return false;
    }
    if (offset < 0 || length < 0) {
        throwNew(env, refs.illegalArgumentException, "offset or length is negative");
        return false;
    }
    jsize arrayLen = env->GetArrayLength(array);
    if (offset > arrayLen || length > arrayLen - offset) {
        throwNew(env, refs.illegalArgumentException, "offset/length out of bounds");
        return false;
    }
    return true;
}

bool ensureDirect(JNIEnv* env, jobject buffer, const char* name)
{
    auto& refs = JniRefs();
    if (buffer == nullptr) {
        throwNew(env, refs.nullPointerException, name);
        return false;
    }
    void* addr = env->GetDirectBufferAddress(buffer);
    if (addr == nullptr) {
        throwNew(env, refs.illegalArgumentException, "ByteBuffer must be direct");
        return false;
    }
    return true;
}

bool ensureDirectRange(JNIEnv* env,
        jobject buffer,
        jint position,
        jint length,
        const char* name)
{
    auto& refs = JniRefs();
    if (!ensureDirect(env, buffer, name)) {
        return false;
    }
    if (position < 0 || length < 0) {
        throwNew(env, refs.illegalArgumentException, "Negative position or length");
        return false;
    }
    jlong capacity = env->GetDirectBufferCapacity(buffer);
    if (capacity < 0) {
        throwNew(env, refs.illegalStateException, "Unable to query direct buffer capacity");
        return false;
    }
    jlong end = static_cast<jlong>(position) + static_cast<jlong>(length);
    if (end > capacity) {
        throwNew(env, refs.illegalArgumentException, "position/length exceed buffer capacity");
        return false;
    }
    return true;
}

ZL_GraphID graphIdFromOrdinal(jint ordinal)
{
    switch (ordinal) {
    case 1:
        return ZL_GRAPH_COMPRESS_GENERIC;
    case 2:
        return ZL_GRAPH_NUMERIC;
    case 3:
        return ZL_GRAPH_STORE;
    case 4:
        return ZL_GRAPH_BITPACK;
    case 5:
        return ZL_GRAPH_FSE;
    case 6:
        return ZL_GRAPH_HUFFMAN;
    case 7:
        return ZL_GRAPH_ENTROPY;
    case 8:
        return ZL_GRAPH_CONSTANT;
    case 9:
        return ZL_GRAPH_TRANSFORMER_NUMERIC;
    case 0:
    default:
        return ZL_GRAPH_ZSTD;
    }
}

bool graphEquals(ZL_GraphID lhs, ZL_GraphID rhs)
{
    return lhs.gid == rhs.gid;
}

jint graphOrdinalFromId(ZL_GraphID graph)
{
    if (graphEquals(graph, ZL_GRAPH_ZSTD)) {
        return 0;
    }
    if (graphEquals(graph, ZL_GRAPH_COMPRESS_GENERIC)) {
        return 1;
    }
    if (graphEquals(graph, ZL_GRAPH_NUMERIC)) {
        return 2;
    }
    if (graphEquals(graph, ZL_GRAPH_STORE)) {
        return 3;
    }
    if (graphEquals(graph, ZL_GRAPH_BITPACK)) {
        return 4;
    }
    if (graphEquals(graph, ZL_GRAPH_FSE)) {
        return 5;
    }
    if (graphEquals(graph, ZL_GRAPH_HUFFMAN)) {
        return 6;
    }
    if (graphEquals(graph, ZL_GRAPH_ENTROPY)) {
        return 7;
    }
    if (graphEquals(graph, ZL_GRAPH_CONSTANT)) {
        return 8;
    }
    if (graphEquals(graph, ZL_GRAPH_TRANSFORMER_NUMERIC)) {
        return 9;
    }
    return -1;
}
