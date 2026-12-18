#pragma once

#include <jni.h>
#include <atomic>
#include <cstddef>
#include <memory>
#include <string>
#include "openzl/cpp/Compressor.hpp"
#include "openzl/cpp/FatBundleDictLoader.hpp"
#include "openzl/zl_compress.h"
#include "openzl/zl_compressor.h"
#include "openzl/zl_decompress.h"
#include "openzl/zl_opaque_types.h"

struct CachedJNIRefs {
    std::atomic<jfieldID> nativeHandleField{ nullptr };
    jclass nullPointerException = nullptr;
    jclass illegalArgumentException = nullptr;
    jclass illegalStateException = nullptr;
    jclass outOfMemoryError = nullptr;
};

struct NativeState {
    class ScratchBuffer {
    public:
        class Checkout {
        public:
            uint8_t* data() const noexcept { return data_; }

        private:
            friend class ScratchBuffer;
            uint8_t* data_ = nullptr;
            std::unique_ptr<uint8_t[]> temporary_;
        };

        Checkout acquire(size_t required);

    private:
        std::unique_ptr<uint8_t[]> data;
        size_t capacity = 0;
    };

    openzl::Compressor compressor;
    ZL_CCtx* cctx = nullptr;
    ZL_DCtx* dctx = nullptr;
    ZL_GraphID startingGraph{ ZL_GRAPH_ZSTD };
    ScratchBuffer outputScratch;
    std::unique_ptr<openzl::FatBundleDictLoader> dictionaryLoader;
    size_t tryGraphCacheBudget = 0;
    bool usesStackArena = false;
    // Warning storage belongs to reusable upstream contexts. Hide warnings from
    // an earlier owner or session until this owner performs the relevant operation.
    bool compressionWarningsVisible = false;
    bool decompressionWarningsVisible = false;

    explicit NativeState(ZL_GraphID graph);
    ~NativeState();

    NativeState(const NativeState&) = delete;
    NativeState& operator=(const NativeState&) = delete;

    void reset();
    void setGraph(ZL_GraphID graph);
    void setDictionaryBundle(const std::string& bundle);
    void replaceConfiguration(openzl::Compressor&& newCompressor, ZL_GraphID graph,
            std::unique_ptr<openzl::FatBundleDictLoader>&& newLoader);

private:
    static void expectSuccess(ZL_Report report, const char* action);
    static void applyDefaultParameters(ZL_CCtx* cctx, ZL_DCtx* dctx);
    static void configureGraph(ZL_CCtx* cctx, ZL_Compressor* compressor, ZL_GraphID graph);
};

CachedJNIRefs& JniRefs();

bool initJniRefs(JNIEnv* env);
void clearJniRefs(JNIEnv* env);

NativeState* acquireState(ZL_GraphID graph);
void recycleState(NativeState* state) noexcept;

NativeState* getState(JNIEnv* env, jobject obj);
void setNativeHandle(JNIEnv* env, jobject obj, NativeState* value);

bool ensureState(NativeState* state, const char* method);
bool checkArrayRange(JNIEnv* env, jbyteArray array, jint offset, jint length, const char* name);
bool ensureDirect(JNIEnv* env, jobject buffer, const char* name);
bool ensureDirectRange(JNIEnv* env,
        jobject buffer,
        jint position,
        jint length,
        const char* name);

void throwNew(JNIEnv* env, jclass clazz, const char* message) noexcept;
void throwArrayAllocationError(JNIEnv* env);
void translateOpenZLException(JNIEnv* env, const char* operation) noexcept;

jsize checkedJavaArraySize(size_t size);
jbyteArray copyByteArrayToJava(JNIEnv* env, const void* data, size_t size);
// Use non-allocating exception translation in catch handlers, including when
// a native allocation has failed.
void throwIllegalState(JNIEnv* env, const char* message) noexcept;
void throwIllegalArgument(JNIEnv* env, const char* message) noexcept;
inline void throwIllegalState(JNIEnv* env, const std::string& message) noexcept
{
    throwIllegalState(env, message.c_str());
}
inline void throwIllegalArgument(JNIEnv* env, const std::string& message) noexcept
{
    throwIllegalArgument(env, message.c_str());
}

ZL_GraphID graphIdFromOrdinal(jint ordinal);
jint graphOrdinalFromId(ZL_GraphID graph);
bool graphEquals(ZL_GraphID lhs, ZL_GraphID rhs);
