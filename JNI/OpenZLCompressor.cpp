#include "OpenZLCompressor.h"
#include "OpenZLNativeSupport.h"
#include "OpenZLLegacyJni.h"
#include "absl/strings/escaping.h"
#include "openzl/cpp/CParam.hpp"
#include "openzl/cpp/CCtx.hpp"
#include "openzl/cpp/Compressor.hpp"
#include "openzl/zl_compress.h"
#include "openzl/zl_version.h"
#include "openzl/zl_codec_output_cache.h"
#include "openzl/codecs/zl_brute_force_selector.h"
#include "cli/utils/compress_profiles.h"
#include "cli/utils/util.h"
#include "custom_parsers/dependency_registration.h"
#include "custom_parsers/sddl/sddl_profile.h"
#include "tools/sddl/compiler/Compiler.h"
#include "tools/sddl/compiler/Exception.h"
#include "tools/io/InputSetDir.h"
#include "tools/training/utils/utils.h"
#include "tools/training/train.h"
#include <cstdio>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <memory>
#include <new>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

std::string copyArrayBytes(JNIEnv* env, jbyteArray array)
{
    if (!array) throw std::invalid_argument("Byte array is required");
    std::string bytes(static_cast<size_t>(env->GetArrayLength(array)), '\0');
    if (!bytes.empty()) {
        env->GetByteArrayRegion(array, 0, static_cast<jsize>(bytes.size()), reinterpret_cast<jbyte*>(bytes.data()));
    }
    return bytes;
}

std::string copyJavaString(JNIEnv* env, jstring value)
{
    if (!value) throw std::invalid_argument("String is required");
    const char* chars = env->GetStringUTFChars(value, nullptr);
    if (!chars) return {};
    const auto release = [env, value](const char* ptr) { env->ReleaseStringUTFChars(value, ptr); };
    const std::unique_ptr<const char, decltype(release)> view(chars, release);
    return std::string(view.get());
}

bool isSddlProfile(const std::string& profile)
{
    return profile == "sddl" || profile == "sddl2";
}

const char* profileArgumentName(const std::string& profile)
{
    if (isSddlProfile(profile)) return "descriptionPath";
    if (profile == "csv") return "separator";
    if (profile == "numeric-ml-selector-64") return "compressorDirectory";
    return nullptr;
}

openzl::cli::ProfileArgs makeProfileArgs(const std::string& profile, const std::string* argument = nullptr)
{
    openzl::arg::ArgParser parser;
    openzl::cli::ProfileArgs::addArgs(parser);

    std::vector<std::string> argvStorage = { "openzl-jni", "--profile", profile };
    if (argument != nullptr) {
        const char* name = profileArgumentName(profile);
        if (name == nullptr) {
            throw std::invalid_argument("Profile " + profile + " does not accept a profile argument");
        }
        if (argument->empty()) {
            throw std::invalid_argument("Profile " + profile + " requires a nonempty " + name);
        }
        argvStorage.push_back("--profile-arg=" + *argument);
    }

    std::vector<char*> argv;
    argv.reserve(argvStorage.size());
    for (auto& arg : argvStorage) {
        argv.push_back(arg.data());
    }

    return openzl::cli::ProfileArgs(parser.parse(static_cast<int>(argv.size()), argv.data()));
}

void registerSavedProfile(openzl::Compressor& compressor, const std::string& profile,
        const openzl::cli::CompressProfile& definition, const std::string& graphBytes)
{
    if (isSddlProfile(profile)) {
        openzl::custom_parsers::processDependencies(compressor, graphBytes);
    } else {
        const auto args = makeProfileArgs(profile);
        compressor.selectStartingGraph(definition.gen(compressor.get(),
                definition.opaque ? definition.opaque.get() : nullptr, args));
    }
}

jobjectArray trainFromDirectoryImpl(JNIEnv* env,
        const std::string& profile,
        const std::string& dir,
        jint maxTimeSecs,
        jint threads,
        jint numSamples,
        jboolean pareto,
        jint maxNumCandidates = 0,
        jint formatVersion = 0,
        bool dictionaryTraining = false,
        bool returnCandidates = false,
        const std::string* profileArgument = nullptr)
{
    const auto& profiles = openzl::cli::compressProfiles();
    auto it = profiles.find(profile);
    if (it == profiles.end()) {
        std::string message = "Unknown compression profile: " + profile;
        throwIllegalArgument(env, message);
        return nullptr;
    }

    try {
        if (maxTimeSecs < 0 || threads < 0 || numSamples < 0 || maxNumCandidates < 0 || formatVersion < 0) {
            throw std::invalid_argument("Training limits and formatVersion must not be negative");
        }
        auto args = makeProfileArgs(profile, profileArgument);
        openzl::tools::io::InputSetDir set(dir, false);
        std::vector<openzl::training::MultiInput> multi;
        for (const auto& inp : set) {
            openzl::training::MultiInput mi;
            mi.add(inp);
            multi.emplace_back(std::move(mi));
        }
        if (multi.empty()) {
            throw std::invalid_argument("Training directory must contain samples");
        }

        openzl::Compressor compressor;
        auto* profilePtr = it->second.get();
        ZL_GraphID gid = profilePtr->gen(compressor.get(), profilePtr->opaque ? profilePtr->opaque.get() : nullptr, args);
        compressor.selectStartingGraph(gid);
        compressor.setParameter(openzl::CParam::FormatVersion,
                formatVersion == 0 ? ZL_getDefaultEncodingVersion() : formatVersion);

        openzl::training::TrainParams params;
        if (threads > 0) {
            params.threads = static_cast<uint32_t>(threads);
        }
        if (numSamples > 0) {
            params.numSamples = static_cast<size_t>(numSamples);
        }
        if (maxTimeSecs > 0) {
            params.maxTimeSecs = static_cast<size_t>(maxTimeSecs);
        }
        params.paretoFrontier = pareto != JNI_FALSE;
        params.dictTraining = dictionaryTraining;
        if (maxNumCandidates > 0) {
            // Upstream crowding-distance pruning needs six points (three objectives).
            // Prune safely there, then apply the requested public result limit below.
            params.maxNumCandidates = static_cast<size_t>(maxNumCandidates < 6 ? 6 : maxNumCandidates);
        }

        // The serialized SDDL graph already contains its compiled program.
        if (isSddlProfile(profile)) {
            params.compressorGenFunc = openzl::custom_parsers::createCompressorFromSerialized;
        } else {
            params.compressorGenFunc = [profilePtr, args](
                    openzl::poly::string_view serialized,
                    openzl::poly::string_view dictBundle) {
                auto up = std::make_unique<openzl::Compressor>();
                try {
                    ZL_GraphID gid = profilePtr->gen(up->get(), profilePtr->opaque ? profilePtr->opaque.get() : nullptr, args);
                    up->selectStartingGraph(gid);
                } catch (...) {
                }
                up->deserialize(serialized, dictBundle);
                return up;
            };
        }

        auto trained = openzl::training::train(multi, compressor, params);
        if (maxNumCandidates > 0 && trained.size() > static_cast<size_t>(maxNumCandidates)) {
            trained.resize(static_cast<size_t>(maxNumCandidates));
        }

        jclass byteArrClass = env->FindClass(returnCandidates
                ? "io/github/hybledav/TrainedCompressor" : "[B");
        if (!byteArrClass) {
            return nullptr;
        }
        jmethodID constructor = returnCandidates
                ? env->GetMethodID(byteArrClass, "<init>", "(Ljava/lang/String;[B[B)V") : nullptr;
        if (returnCandidates && !constructor) return nullptr;
        jstring profileName = returnCandidates ? env->NewStringUTF(profile.c_str()) : nullptr;
        if (returnCandidates && !profileName) return nullptr;
        jobjectArray out = env->NewObjectArray(static_cast<jsize>(trained.size()), byteArrClass, nullptr);
        if (out == nullptr) {
            return nullptr;
        }
        for (size_t i = 0; i < trained.size(); ++i) {
            const auto& serialized = trained[i].serializedCompressor;
            jbyteArray ba = env->NewByteArray(static_cast<jsize>(serialized.size()));
            if (ba == nullptr) {
                return nullptr;
            }
            if (!serialized.empty()) {
                env->SetByteArrayRegion(
                        ba,
                        0,
                        static_cast<jsize>(serialized.size()),
                        reinterpret_cast<const jbyte*>(serialized.data()));
            }
            if (env->ExceptionCheck()) return nullptr;
            if (returnCandidates) {
                const std::string bundle = trained[i].dicts.empty() ? std::string() : trained[i].packFatBundle();
                jbyteArray dict = env->NewByteArray(static_cast<jsize>(bundle.size()));
                if (!dict) return nullptr;
                if (!bundle.empty()) {
                    env->SetByteArrayRegion(dict, 0, static_cast<jsize>(bundle.size()),
                            reinterpret_cast<const jbyte*>(bundle.data()));
                    if (env->ExceptionCheck()) return nullptr;
                }
                jobject candidate = env->NewObject(byteArrClass, constructor, profileName, ba, dict);
                if (!candidate) return nullptr;
                env->SetObjectArrayElement(out, static_cast<jsize>(i), candidate);
                env->DeleteLocalRef(candidate);
                env->DeleteLocalRef(dict);
            } else {
                env->SetObjectArrayElement(out, static_cast<jsize>(i), ba);
            }
            env->DeleteLocalRef(ba);
            if (env->ExceptionCheck()) return nullptr;
        }
        return out;
    } catch (const std::invalid_argument& ex) {
        throwIllegalArgument(env, ex.what());
        return nullptr;
    } catch (const openzl::cli::InvalidArgsException& ex) {
        throwIllegalArgument(env, ex.what());
        return nullptr;
    } catch (const std::exception& ex) {
        throwIllegalState(env, ex.what());
        return nullptr;
    }
}

} // namespace

extern "C" JNIEXPORT void JNICALL Java_io_github_hybledav_OpenZLCompressor_setTryGraphCacheBudgetNative(
        JNIEnv* env, jobject obj, jlong bytes) try
{
    auto* state = getState(env, obj);
    if (!ensureState(state, "setTryGraphCacheBudget")) return;
    if (bytes < 0 || static_cast<uint64_t>(bytes) > std::numeric_limits<size_t>::max()) {
        throwIllegalArgument(env, "Cache budget must fit a non-negative native size");
        return;
    }
    try {
        openzl::unwrap(ZL_CCtx_setTryGraphCacheBudget(state->cctx, static_cast<size_t>(bytes)));
        state->tryGraphCacheBudget = static_cast<size_t>(bytes);
    } catch (const std::exception& ex) {
        throwIllegalState(env, ex.what());
    }
} catch (...) {
    translateOpenZLException(env, "setTryGraphCacheBudget");
}

extern "C" JNIEXPORT jlong JNICALL Java_io_github_hybledav_OpenZLCompressor_getTryGraphCacheBudgetNative(
        JNIEnv* env, jobject obj) try
{
    auto* state = getState(env, obj);
    if (!ensureState(state, "getTryGraphCacheBudget")) return 0;
    return static_cast<jlong>(state->tryGraphCacheBudget);
} catch (...) {
    translateOpenZLException(env, "getTryGraphCacheBudget");
    return 0;
}

static jobjectArray trainCandidatesFromDirectory(
        JNIEnv* env, jstring profileName, jstring directory, jstring profileArgument,
        jint maxTimeSecs, jint threads, jint numSamples, jboolean pareto,
        jint maxNumCandidates, jint formatVersion, jboolean dictionaryTraining)
{
    try {
        const auto profile = copyJavaString(env, profileName);
        if (env->ExceptionCheck()) return nullptr;
        const auto path = copyJavaString(env, directory);
        if (env->ExceptionCheck()) return nullptr;
        const auto argument = profileArgument == nullptr ? std::string() : copyJavaString(env, profileArgument);
        if (env->ExceptionCheck()) return nullptr;
        return trainFromDirectoryImpl(env, profile, path, maxTimeSecs, threads, numSamples, pareto,
                maxNumCandidates, formatVersion, dictionaryTraining != JNI_FALSE, true,
                profileArgument == nullptr ? nullptr : &argument);
    } catch (const std::exception& ex) {
        throwIllegalArgument(env, ex.what());
        return nullptr;
    }
}

extern "C" JNIEXPORT jobjectArray JNICALL Java_io_github_hybledav_OpenZLCompressor_trainCandidatesFromDirectoryNative(
        JNIEnv* env, jclass, jstring profileName, jstring directory,
        jint maxTimeSecs, jint threads, jint numSamples, jboolean pareto,
        jint maxNumCandidates, jint formatVersion, jboolean dictionaryTraining) try
{
    return trainCandidatesFromDirectory(env, profileName, directory, nullptr, maxTimeSecs, threads, numSamples,
            pareto, maxNumCandidates, formatVersion, dictionaryTraining);
} catch (...) {
    translateOpenZLException(env, "trainCandidatesFromDirectory");
    return nullptr;
}

extern "C" JNIEXPORT jobjectArray JNICALL Java_io_github_hybledav_OpenZLCompressor_trainCandidatesWithArgumentFromDirectoryNative(
        JNIEnv* env, jclass, jstring profileName, jstring directory, jstring profileArgument,
        jint maxTimeSecs, jint threads, jint numSamples, jboolean pareto,
        jint maxNumCandidates, jint formatVersion, jboolean dictionaryTraining) try
{
    return trainCandidatesFromDirectory(env, profileName, directory, profileArgument, maxTimeSecs, threads, numSamples,
            pareto, maxNumCandidates, formatVersion, dictionaryTraining);
} catch (...) {
    translateOpenZLException(env, "trainCandidatesWithArgumentFromDirectory");
    return nullptr;
}

extern "C" JNIEXPORT void JNICALL Java_io_github_hybledav_OpenZLCompressor_configureTrainedNative(
        JNIEnv* env, jobject obj, jstring profileName, jbyteArray serialized, jbyteArray dictionaryBundle) try
{
    auto* state = getState(env, obj);
    if (!ensureState(state, "configureTrained")) return;
    try {
        const auto profile = copyJavaString(env, profileName);
        if (env->ExceptionCheck()) return;
        const auto graphBytes = copyArrayBytes(env, serialized);
        if (env->ExceptionCheck()) return;
        const auto bundle = copyArrayBytes(env, dictionaryBundle);
        if (env->ExceptionCheck()) return;
        const auto& profiles = openzl::cli::compressProfiles();
        auto it = profiles.find(profile);
        if (it == profiles.end()) throw std::invalid_argument("Unknown compression profile: " + profile);
        openzl::Compressor compressor;
        compressor.setParameter(openzl::CParam::FormatVersion, ZL_getDefaultEncodingVersion());
        registerSavedProfile(compressor, profile, *it->second, graphBytes);
        compressor.deserialize(graphBytes, bundle);
        if (compressor.getParameter(openzl::CParam::FormatVersion) == 0) {
            compressor.setParameter(openzl::CParam::FormatVersion, ZL_getDefaultEncodingVersion());
        }
        std::unique_ptr<openzl::FatBundleDictLoader> loader;
        if (!bundle.empty()) {
            loader = std::make_unique<openzl::FatBundleDictLoader>();
            loader->loadFatBundle(bundle);
        }
        const auto graph = compressor.getStartingGraph();
        openzl::unwrap(ZL_CCtx_resetParameters(state->cctx));
        openzl::unwrap(ZL_DCtx_resetParameters(state->dctx));
        state->compressor = std::move(compressor);
        state->startingGraph = graph;
        // The decoding context borrows this pointer, including if reset() fails.
        ZL_DCtx_refDictLoader(state->dctx, loader
                ? ZL_FatBundleDictLoader_getDictLoader(loader->get()) : nullptr);
        state->dictionaryLoader = std::move(loader);
        state->reset();
    } catch (const std::exception& ex) {
        throwIllegalArgument(env, ex.what());
    }
} catch (...) {
    translateOpenZLException(env, "configureTrained");
}

extern "C" JNIEXPORT void JNICALL Java_io_github_hybledav_OpenZLCompressor_setDictionaryBundleNative(
        JNIEnv* env, jobject obj, jbyteArray dictionaryBundle) try
{
    auto* state = getState(env, obj);
    if (!ensureState(state, "setDictionaryBundle")) return;
    try {
        const auto bundle = copyArrayBytes(env, dictionaryBundle);
        if (env->ExceptionCheck()) return;
        state->setDictionaryBundle(bundle);
    } catch (const std::exception& ex) {
        throwIllegalArgument(env, ex.what());
    }
} catch (...) {
    translateOpenZLException(env, "setDictionaryBundle");
}

extern "C" JNIEXPORT void JNICALL Java_io_github_hybledav_OpenZLCompressor_configureBruteForceNative(
        JNIEnv* env, jobject obj, jintArray candidates) try
{
    auto* state = getState(env, obj);
    if (!ensureState(state, "configureBruteForce")) return;
    try {
        const jsize count = env->GetArrayLength(candidates);
        std::vector<jint> ids(static_cast<size_t>(count));
        env->GetIntArrayRegion(candidates, 0, count, ids.data());
        if (env->ExceptionCheck()) return;
        std::vector<ZL_GraphID> graphs;
        for (const auto id : ids) graphs.push_back(graphIdFromOrdinal(id));
        state->setGraph(openzl::unwrap(ZL_Compressor_buildBruteForceSelectorGraph(
                state->compressor.get(), graphs.data(), graphs.size())));
    } catch (const std::exception& ex) {
        throwIllegalArgument(env, ex.what());
    }
} catch (...) {
    translateOpenZLException(env, "configureBruteForce");
}

extern "C" JNIEXPORT jbyteArray JNICALL Java_io_github_hybledav_OpenZLCompressor_serializeCompressorNative(
        JNIEnv* env, jobject obj) try
{
    auto* state = getState(env, obj);
    if (!ensureState(state, "serializeCompressor")) return nullptr;
    const auto bytes = state->compressor.serialize();
    return copyByteArrayToJava(env, bytes.data(), bytes.size());
} catch (...) {
    translateOpenZLException(env, "serializeCompressor");
    return nullptr;
}

extern "C" JNIEXPORT jlong JNICALL Java_io_github_hybledav_OpenZLCompressor_nativeCreate(JNIEnv* env, jobject, jint graphOrdinal) try
{
    ZL_GraphID graph = graphIdFromOrdinal(graphOrdinal);
    return reinterpret_cast<jlong>(acquireState(graph));
} catch (...) {
    translateOpenZLException(env, "create");
    return 0;
}

extern "C" JNIEXPORT void JNICALL Java_io_github_hybledav_OpenZLCompressor_setParameter(JNIEnv* env, jobject obj, jint param, jint value) try
{
    auto* state = getState(env, obj);
    if (!ensureState(state, "setParameter")) {
        return;
    }
    const auto parameter = static_cast<openzl::CParam>(param);
    if (parameter == openzl::CParam::FormatVersion && value == 0) {
        value = ZL_getDefaultEncodingVersion();
    }
    try {
        state->compressor.setParameter(parameter, value);
    } catch (const std::exception& ex) {
        throwIllegalArgument(env, ex.what());
    }
} catch (...) {
    translateOpenZLException(env, "setParameter");
}

extern "C" JNIEXPORT jint JNICALL Java_io_github_hybledav_OpenZLCompressor_getParameter(JNIEnv* env, jobject obj, jint param) try
{
    auto* state = getState(env, obj);
    if (!ensureState(state, "getParameter")) {
        return 0;
    }
    return state->compressor.getParameter(static_cast<openzl::CParam>(param));
} catch (...) {
    translateOpenZLException(env, "getParameter");
    return 0;
}

extern "C" JNIEXPORT jint JNICALL Java_io_github_hybledav_OpenZLCompressor_getEffectiveFormatVersionNative(
        JNIEnv* env, jobject obj) try
{
    auto* state = getState(env, obj);
    if (!ensureState(state, "getFormatVersion")) return 0;
    const int contextVersion = ZL_CCtx_getParameter(state->cctx, ZL_CParam_formatVersion);
    if (contextVersion != 0) return contextVersion;
    const int compressorVersion = state->compressor.getParameter(openzl::CParam::FormatVersion);
    return compressorVersion != 0 ? compressorVersion : ZL_getDefaultEncodingVersion();
} catch (...) {
    translateOpenZLException(env, "getFormatVersion");
    return 0;
}

extern "C" JNIEXPORT jstring JNICALL Java_io_github_hybledav_OpenZLCompressor_serialize(JNIEnv* env, jobject obj) try
{
    auto* state = getState(env, obj);
    if (env->ExceptionCheck()) {
        return nullptr;
    }
    if (!ensureState(state, "serialize")) {
        return env->NewStringUTF("");
    }
    const auto bytes = state->compressor.serialize();
    // Padded Base64 uses four characters for each group of up to three bytes.
    constexpr size_t maxBase64InputSize = (static_cast<size_t>(std::numeric_limits<jsize>::max()) / 4) * 3;
    if (bytes.size() > maxBase64InputSize) {
        throw std::length_error("Base64 graph exceeds Java string limit");
    }
    const auto encoded = absl::Base64Escape(bytes);
    return env->NewStringUTF(encoded.c_str());
} catch (...) {
    translateOpenZLException(env, "serialize");
    return nullptr;
}

extern "C" JNIEXPORT jstring JNICALL Java_io_github_hybledav_OpenZLCompressor_serializeToJson(JNIEnv* env, jobject obj) try
{
    auto* state = getState(env, obj);
    if (!ensureState(state, "serializeToJson")) {
        return env->NewStringUTF("");
    }
    std::string result = state->compressor.serializeToJson();
    return env->NewStringUTF(result.c_str());
} catch (...) {
    translateOpenZLException(env, "serializeToJson");
    return nullptr;
}

extern "C" JNIEXPORT jlong JNICALL Java_io_github_hybledav_OpenZLCompressor_maxCompressedSizeNative(JNIEnv* env,
        jclass,
        jint inputSize) try
{
    if (inputSize < 0) {
        throwNew(env, JniRefs().illegalArgumentException, "inputSize must be non-negative");
        return -1;
    }

    size_t bound = ZL_compressBound(static_cast<size_t>(inputSize));
    if (bound > static_cast<size_t>(std::numeric_limits<jlong>::max())) {
        throwNew(env, JniRefs().illegalStateException, "Compression bound exceeds jlong capacity");
        return -1;
    }
    return static_cast<jlong>(bound);
} catch (...) {
    translateOpenZLException(env, "maxCompressedSize");
    return -1;
}

extern "C" JNIEXPORT void JNICALL Java_io_github_hybledav_OpenZLCompressor_resetNative(JNIEnv* env, jobject obj) try
{
    auto* state = getState(env, obj);
    if (!ensureState(state, "reset")) {
        return;
    }
    state->reset();
} catch (...) {
    translateOpenZLException(env, "reset");
}

extern "C" JNIEXPORT void JNICALL Java_io_github_hybledav_OpenZLCompressor_destroyCompressor(JNIEnv* env, jobject obj) try
{
    auto* state = getState(env, obj);
    if (!ensureState(state, "destroy")) {
        return;
    }
    setNativeHandle(env, obj, nullptr);
    if (!env->ExceptionCheck()) {
        recycleState(state);
    }
} catch (...) {
    translateOpenZLException(env, "destroyCompressor");
}

extern "C" JNIEXPORT void JNICALL Java_io_github_hybledav_OpenZLCompressor_destroyCompressorHandleNative(JNIEnv*, jclass, jlong handle)
{
    if (handle == 0) {
        return;
    }
    auto* state = reinterpret_cast<NativeState*>(handle);
    recycleState(state);
}

extern "C" JNIEXPORT void JNICALL Java_io_github_hybledav_OpenZLCompressor_configureProfileNative(JNIEnv* env,
        jobject obj,
        jstring profileName,
        jobjectArray argKeys,
        jobjectArray argValues) try
{
    auto* state = getState(env, obj);
    if (!ensureState(state, "configureProfile")) {
        return;
    }
    if (profileName == nullptr) {
        throwNew(env, JniRefs().nullPointerException, "profileName");
        return;
    }

    const auto profile = copyJavaString(env, profileName);
    if (env->ExceptionCheck()) return;

    const auto& profiles = openzl::cli::compressProfiles();
    auto it = profiles.find(profile);
    if (it == profiles.end()) {
        std::string message = "Unknown compression profile: " + profile;
        throwIllegalArgument(env, message);
        return;
    }

    jsize keyCount = argKeys != nullptr ? env->GetArrayLength(argKeys) : 0;
    jsize valueCount = argValues != nullptr ? env->GetArrayLength(argValues) : 0;
    if (keyCount != valueCount) {
        throwIllegalArgument(env, "Argument keys and values must have the same length");
        return;
    }
    if (keyCount > 1) {
        throw std::invalid_argument("Profile " + profile + " accepts at most one argument");
    }

    std::string argument;
    if (keyCount == 1) {
        auto keyObj = static_cast<jstring>(env->GetObjectArrayElement(argKeys, 0));
        if (env->ExceptionCheck()) return;
        auto valueObj = static_cast<jstring>(env->GetObjectArrayElement(argValues, 0));
        if (env->ExceptionCheck()) return;
        if (keyObj == nullptr || valueObj == nullptr) {
            throwNew(env, JniRefs().nullPointerException, "arguments");
            return;
        }
        const auto key = copyJavaString(env, keyObj);
        if (env->ExceptionCheck()) return;
        const char* expected = profileArgumentName(profile);
        if (expected == nullptr || (key != expected && key != "TBD")) {
            throw std::invalid_argument("Unexpected argument '" + key + "' for profile " + profile);
        }
        argument = copyJavaString(env, valueObj);
        if (env->ExceptionCheck()) return;
    }

    auto args = makeProfileArgs(profile, keyCount == 0 ? nullptr : &argument);
    const int compressionLevel = state->compressor.getParameter(openzl::CParam::CompressionLevel);
    if (compressionLevel > 0) args.setRequestedCompressionLevel(compressionLevel);
    auto* profilePtr = it->second.get();
    ZL_GraphID graph = profilePtr->gen(
            state->compressor.get(),
            profilePtr->opaque ? profilePtr->opaque.get() : nullptr,
            args);
    state->setGraph(graph);
} catch (const openzl::cli::InvalidArgsException& ex) {
    throwIllegalArgument(env, ex.what());
} catch (const std::invalid_argument& ex) {
    throwIllegalArgument(env, ex.what());
} catch (...) {
    translateOpenZLException(env, "configureProfile");
}

extern "C" JNIEXPORT void JNICALL Java_io_github_hybledav_OpenZLCompressor_configureSddlNative(JNIEnv* env,
        jobject obj,
        jbyteArray compiledDescription) try
{
    auto* state = getState(env, obj);
    if (!ensureState(state, "configureSddl")) {
        return;
    }
    if (compiledDescription == nullptr) {
        throwNew(env, JniRefs().nullPointerException, "compiledDescription");
        return;
    }

    jsize length = env->GetArrayLength(compiledDescription);
    if (length <= 0) {
        throwIllegalArgument(env, "Compiled SDDL description must not be empty");
        return;
    }

    const auto description = copyArrayBytes(env, compiledDescription);
    if (env->ExceptionCheck()) {
        return;
    }
    auto result = ZL_SDDL_setupProfile(
            state->compressor.get(), description.data(), description.size());

    if (ZL_RES_isError(result)) {
        auto context = state->compressor.getErrorContextString(result);
        std::string message = "Failed to configure SDDL profile";
        if (!context.empty()) {
            message.append(": ").append(context.data(), context.size());
        }
        throwIllegalState(env, message);
        return;
    }

    state->setGraph(ZL_RES_value(result));
} catch (...) {
    translateOpenZLException(env, "configureSddl");
}

extern "C" JNIEXPORT void JNICALL Java_io_github_hybledav_OpenZLCompressor_setDataArenaNative(JNIEnv* env,
        jobject obj,
        jint arenaOrdinal) try
{
    auto* state = getState(env, obj);
    if (!ensureState(state, "setDataArena")) {
        return;
    }

    if (arenaOrdinal < 0 || arenaOrdinal > 1) {
        throwNew(env, JniRefs().illegalArgumentException, "arenaOrdinal");
        return;
    }

    // Map Java ordinal to ZL_DataArenaType
    ZL_DataArenaType type = (arenaOrdinal == 1) ? ZL_DataArenaType_stack : ZL_DataArenaType_heap;

    ZL_Report r = ZL_CCtx_setDataArena(state->cctx, type);
    if (ZL_isError(r)) {
        const char* ctx = ZL_CCtx_getErrorContextString(state->cctx, r);
        std::string message = "Failed to set data arena";
        if (ctx && ctx[0] != '\0') {
            message.append(": ").append(ctx);
        }
        throwIllegalState(env, message);
        return;
    }
    state->usesStackArena = (type == ZL_DataArenaType_stack);
} catch (...) {
    translateOpenZLException(env, "setDataArena");
}

extern "C" JNIEXPORT jint JNICALL Java_io_github_hybledav_OpenZLCompressor_getDataArenaNative(
        JNIEnv* env, jobject obj) try
{
    auto* state = getState(env, obj);
    if (!ensureState(state, "getDataArena")) return 0;
    return state->usesStackArena ? 1 : 0;
} catch (...) {
    translateOpenZLException(env, "getDataArena");
    return 0;
}

extern "C" JNIEXPORT jobjectArray JNICALL Java_io_github_hybledav_OpenZLCompressor_listProfilesNative(JNIEnv* env,
        jclass) try
{
    const auto& profiles = openzl::cli::compressProfiles();
    jclass stringClass = env->FindClass("java/lang/String");
    if (!stringClass) {
        return nullptr;
    }
    jobjectArray arr = env->NewObjectArray(static_cast<jsize>(profiles.size()), stringClass, nullptr);
    if (arr == nullptr) {
        return nullptr;
    }
    jsize idx = 0;
    for (const auto& kv : profiles) {
        const std::string& name = kv.first;
        const std::string& desc = kv.second->description;
        std::string combined = name + ":" + desc;
        jstring jstr = env->NewStringUTF(combined.c_str());
        if (jstr == nullptr) {
            return nullptr;
        }
        env->SetObjectArrayElement(arr, idx++, jstr);
        env->DeleteLocalRef(jstr);
    }
    return arr;
} catch (...) {
    translateOpenZLException(env, "listProfiles");
    return nullptr;
}

extern "C" JNIEXPORT jobjectArray JNICALL Java_io_github_hybledav_OpenZLCompressor_trainFromDirectoryNative(JNIEnv* env,
        jclass,
        jstring profileName,
        jstring dirPath,
        jint maxTimeSecs,
        jint threads,
        jint numSamples,
        jboolean pareto) try
{
    if (profileName == nullptr) {
        throwNew(env, JniRefs().nullPointerException, "profileName");
        return nullptr;
    }
    if (dirPath == nullptr) {
        throwNew(env, JniRefs().nullPointerException, "dirPath");
        return nullptr;
    }
    const char* profileChars = env->GetStringUTFChars(profileName, nullptr);
    if (profileChars == nullptr) {
        throwNew(env, JniRefs().outOfMemoryError, "Unable to access profileName");
        return nullptr;
    }
    std::string profile(profileChars);
    env->ReleaseStringUTFChars(profileName, profileChars);

    const char* dirChars = env->GetStringUTFChars(dirPath, nullptr);
    if (dirChars == nullptr) {
        throwNew(env, JniRefs().outOfMemoryError, "Unable to access dirPath");
        return nullptr;
    }
    std::string dir(dirChars);
    env->ReleaseStringUTFChars(dirPath, dirChars);

    return trainFromDirectoryImpl(env, profile, dir, maxTimeSecs, threads, numSamples, pareto);
} catch (...) {
    translateOpenZLException(env, "trainFromDirectory");
    return nullptr;
}

extern "C" JNIEXPORT jobjectArray JNICALL Java_io_github_hybledav_OpenZLCompressor_trainNative(JNIEnv* env,
        jclass,
        jstring profileName,
        jobjectArray inputs,
        jint maxTimeSecs,
        jint threads,
        jint numSamples,
        jboolean pareto) try
{
    if (profileName == nullptr) {
        throwNew(env, JniRefs().nullPointerException, "profileName");
        return nullptr;
    }
    if (inputs == nullptr) {
        throwNew(env, JniRefs().nullPointerException, "inputs");
        return nullptr;
    }

    const char* profileChars = env->GetStringUTFChars(profileName, nullptr);
    if (profileChars == nullptr) {
        throwNew(env, JniRefs().outOfMemoryError, "Unable to access profileName");
        return nullptr;
    }
    std::string profile(profileChars);
    env->ReleaseStringUTFChars(profileName, profileChars);

    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path tmpDir = fs::temp_directory_path(ec);
    if (ec) {
        throwIllegalState(env, "Unable to resolve temporary directory");
        return nullptr;
    }
    tmpDir /= fs::path("openzl-train-native-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    if (!fs::create_directories(tmpDir, ec) || ec) {
        throwIllegalState(env, "Unable to create temporary training directory");
        return nullptr;
    }

    jobjectArray result = nullptr;
    jsize count = env->GetArrayLength(inputs);
    for (jsize i = 0; i < count; ++i) {
        auto* arr = static_cast<jbyteArray>(env->GetObjectArrayElement(inputs, i));
        if (arr == nullptr) {
            arr = env->NewByteArray(0);
        }
        if (arr == nullptr) {
            throwNew(env, JniRefs().outOfMemoryError, "Unable to allocate empty input");
            goto cleanup;
        }
        jsize len = env->GetArrayLength(arr);
        std::string content;
        content.resize(static_cast<size_t>(len));
        if (len > 0) {
            env->GetByteArrayRegion(arr, 0, len, reinterpret_cast<jbyte*>(content.data()));
            if (env->ExceptionCheck()) {
                env->DeleteLocalRef(arr);
                goto cleanup;
            }
        }
        env->DeleteLocalRef(arr);

        fs::path filePath = tmpDir / std::to_string(static_cast<int>(i));
        std::ofstream out(filePath, std::ios::binary);
        if (!out) {
            throwIllegalState(env, "Unable to create temporary training file");
            goto cleanup;
        }
        out.write(content.data(), static_cast<std::streamsize>(content.size()));
        if (!out.good()) {
            throwIllegalState(env, "Unable to write temporary training file");
            goto cleanup;
        }
    }

    result = trainFromDirectoryImpl(env,
            profile,
            tmpDir.string(),
            maxTimeSecs,
            threads,
            numSamples,
            pareto);

cleanup:
    fs::remove_all(tmpDir, ec);
    return result;
} catch (...) {
    translateOpenZLException(env, "train");
    return nullptr;
}

// These entry points retain the legacy byte[][] API while honoring saved parameters.
extern "C" JNIEXPORT jbyteArray JNICALL Java_io_github_hybledav_OpenZLCompressor_compressWithProfileCheckedNative(
        JNIEnv* env, jclass, jstring profileName, jbyteArray input) try
{
    if (!profileName || !input) {
        throwNew(env, JniRefs().nullPointerException, "profileName and input are required");
        return nullptr;
    }
    try {
        const auto profile = copyJavaString(env, profileName);
        if (env->ExceptionCheck()) return nullptr;
        const auto bytes = copyArrayBytes(env, input);
        if (env->ExceptionCheck()) return nullptr;
        const auto& profiles = openzl::cli::compressProfiles();
        auto it = profiles.find(profile);
        if (it == profiles.end()) throw std::invalid_argument("Unknown compression profile: " + profile);
        openzl::Compressor compressor;
        compressor.setParameter(openzl::CParam::FormatVersion, ZL_getDefaultEncodingVersion());
        auto args = makeProfileArgs(profile);
        auto* definition = it->second.get();
        compressor.selectStartingGraph(definition->gen(compressor.get(),
                definition->opaque ? definition->opaque.get() : nullptr, args));
        openzl::CCtx context;
        context.refCompressor(compressor);
        const auto compressed = context.compressSerial(bytes);
        jbyteArray output = env->NewByteArray(static_cast<jsize>(compressed.size()));
        if (output) env->SetByteArrayRegion(output, 0, static_cast<jsize>(compressed.size()),
                reinterpret_cast<const jbyte*>(compressed.data()));
        return output;
    } catch (const std::exception& ex) {
        throwIllegalState(env, ex.what());
        return nullptr;
    }
} catch (...) {
    translateOpenZLException(env, "compressWithProfile");
    return nullptr;
}

extern "C" JNIEXPORT jbyteArray JNICALL Java_io_github_hybledav_OpenZLCompressor_compressWithSerializedCheckedNative(
        JNIEnv* env, jclass, jstring profileName, jbyteArray serialized, jbyteArray input) try
{
    if (!profileName || !serialized || !input) {
        throwNew(env, JniRefs().nullPointerException, "profileName, serialized and input are required");
        return nullptr;
    }
    try {
        const auto profile = copyJavaString(env, profileName);
        if (env->ExceptionCheck()) return nullptr;
        const auto graphBytes = copyArrayBytes(env, serialized);
        if (env->ExceptionCheck()) return nullptr;
        const auto bytes = copyArrayBytes(env, input);
        if (env->ExceptionCheck()) return nullptr;
        const auto& profiles = openzl::cli::compressProfiles();
        auto it = profiles.find(profile);
        if (it == profiles.end()) throw std::invalid_argument("Unknown compression profile: " + profile);
        openzl::Compressor compressor;
        compressor.setParameter(openzl::CParam::FormatVersion, ZL_getDefaultEncodingVersion());
        registerSavedProfile(compressor, profile, *it->second, graphBytes);
        compressor.deserialize(graphBytes);
        openzl::CCtx context;
        context.refCompressor(compressor);
        const auto compressed = context.compressSerial(bytes);
        jbyteArray output = env->NewByteArray(static_cast<jsize>(compressed.size()));
        if (output) env->SetByteArrayRegion(output, 0, static_cast<jsize>(compressed.size()),
                reinterpret_cast<const jbyte*>(compressed.data()));
        return output;
    } catch (const std::exception& ex) {
        throwIllegalState(env, ex.what());
        return nullptr;
    }
} catch (...) {
    translateOpenZLException(env, "compressWithSerialized");
    return nullptr;
}

// Older Java releases still declare these methods as native. Their symbols
// remain available, while the current Java wrappers verify identity first.
extern "C" JNIEXPORT jbyteArray JNICALL Java_io_github_hybledav_OpenZLCompressor_compressWithProfileNative(
        JNIEnv* env, jclass cls, jstring profileName, jbyteArray input)
{
    return Java_io_github_hybledav_OpenZLCompressor_compressWithProfileCheckedNative(
            env, cls, profileName, input);
}

extern "C" JNIEXPORT jbyteArray JNICALL Java_io_github_hybledav_OpenZLCompressor_compressWithSerializedNative(
        JNIEnv* env, jclass cls, jstring profileName, jbyteArray serialized, jbyteArray input)
{
    return Java_io_github_hybledav_OpenZLCompressor_compressWithSerializedCheckedNative(
            env, cls, profileName, serialized, input);
}

namespace {

void throwSddlDiagnostic(JNIEnv* env, jstring sourceName,
                         const openzl::sddl::CompilerException& diagnostic)
{
    // The compiler formats and owns the diagnostic message. Its SourceLocation borrows the now-destroyed Source.
    jclass cls = env->FindClass("io/github/hybledav/OpenZLSddlException");
    if (!cls) return;
    jmethodID ctor = env->GetMethodID(cls, "<init>", "(Ljava/lang/String;Ljava/lang/String;)V");
    if (!ctor) return;
    jstring message = env->NewStringUTF(diagnostic.what());
    if (!message) return;
    auto error = static_cast<jthrowable>(env->NewObject(cls, ctor, message, sourceName));
    if (error) env->Throw(error);
}

jbyteArray compileSddl(JNIEnv* env,
        jstring source,
        jstring sourceName,
        jboolean includeDebugInfo,
        jint verbosity)
{
    if (source == nullptr) {
        throwNew(env, JniRefs().nullPointerException, "description");
        return nullptr;
    }

    std::string compiled;
    try {
        const auto sourceText = copyJavaString(env, source);
        if (env->ExceptionCheck()) return nullptr;
        if (!sourceName) {
            sourceName = env->NewStringUTF("<jni>");
            if (!sourceName) return nullptr;
        }
        const auto filename = copyJavaString(env, sourceName);
        if (env->ExceptionCheck()) return nullptr;
        openzl::sddl::Compiler::Options options;
        if (!includeDebugInfo) {
            options.with_no_debug_info();
        }
        if (verbosity != 0) {
            options.with_verbosity(static_cast<int>(verbosity));
        }
        openzl::sddl::Compiler compiler{ std::move(options) };
        try {
            compiled = compiler.compile(sourceText, filename);
        } catch (const openzl::sddl::CompilerException& ex) {
            throwSddlDiagnostic(env, sourceName, ex);
            return nullptr;
        }
    } catch (const std::bad_alloc&) {
        throwNew(env, JniRefs().outOfMemoryError, "Native allocation failed");
        return nullptr;
    } catch (const std::exception& ex) {
        throwIllegalState(env, ex.what());
        return nullptr;
    }

    if (compiled.empty()) {
        throwIllegalState(env, "Compiler returned empty result");
        return nullptr;
    }

    jbyteArray result = env->NewByteArray(static_cast<jsize>(compiled.size()));
    if (result == nullptr) {
        throwNew(env, JniRefs().outOfMemoryError, "Unable to allocate compiled output");
        return nullptr;
    }

    env->SetByteArrayRegion(result,
            0,
            static_cast<jsize>(compiled.size()),
            reinterpret_cast<const jbyte*>(compiled.data()));
    return result;
}

}

extern "C" JNIEXPORT jbyteArray JNICALL Java_io_github_hybledav_OpenZLSddl_compileNative(JNIEnv* env,
        jclass, jstring source, jboolean includeDebugInfo, jint verbosity) try
{
    return compileSddl(env, source, nullptr, includeDebugInfo, verbosity);
} catch (...) {
    translateOpenZLException(env, "compile");
    return nullptr;
}

extern "C" JNIEXPORT jbyteArray JNICALL Java_io_github_hybledav_OpenZLSddl_compileNamedNative(JNIEnv* env,
        jclass, jstring source, jstring sourceName, jboolean includeDebugInfo, jint verbosity) try
{
    return compileSddl(env, source, sourceName, includeDebugInfo, verbosity);
} catch (...) {
    translateOpenZLException(env, "compileNamed");
    return nullptr;
}

extern "C" JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM* vm, void*)
{
    void* envVoid = nullptr;
    if (vm == nullptr || vm->GetEnv(&envVoid, JNI_VERSION_1_6) != JNI_OK) {
        return JNI_ERR;
    }
    JNIEnv* env = static_cast<JNIEnv*>(envVoid);
    if (!initJniRefs(env)) {
        clearJniRefs(env);
        return JNI_ERR;
    }
    return JNI_VERSION_1_6;
}

extern "C" JNIEXPORT void JNICALL JNI_OnUnload(JavaVM* vm, void*)
{
    void* envVoid = nullptr;
    if (vm != nullptr && vm->GetEnv(&envVoid, JNI_VERSION_1_6) == JNI_OK) {
        JNIEnv* env = static_cast<JNIEnv*>(envVoid);
        clearJniRefs(env);
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
        }
    }
}
