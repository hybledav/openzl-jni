#include "OpenZLProtobuf.h"
#include "generated/io_github_hybledav_OpenZLNativeValidation.h"
#include "OpenZLLegacyJni.h"
#include "OpenZLNativeSupport.h"
#include "OpenZLTypedFrame.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <limits>
#include <mutex>
#include <optional>
#include <string>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "google/protobuf/descriptor.h"
#include "google/protobuf/descriptor.pb.h"
#include "google/protobuf/descriptor_database.h"
#include "google/protobuf/unknown_field_set.h"
#include "google/protobuf/dynamic_message.h"
#include "google/protobuf/io/coded_stream.h"
#include "google/protobuf/wire_format_lite.h"
#include "google/protobuf/util/json_util.h"
#include "google/protobuf/util/message_differencer.h"
#include "openzl/codecs/zl_clustering.h"
#include "openzl/cpp/CParam.hpp"
#include "openzl/shared/string_view.h"
#include "openzl/zl_reflection.h"
#include "openzl/zl_version.h"
#include "tools/protobuf/ProtoDeserializer.h"
#include "tools/protobuf/ProtoGraph.h"
#include "tools/protobuf/ProtoSerializer.h"
#include "protobuf/ExplicitCompressorCache.h"
#include "protobuf/StructuredProto.h"
#include "protobuf/GenericWireDecode.h"
#include "protobuf/ProtobufLayoutMismatch.h"
#include "tools/training/train.h"
#include "tools/training/train_exceptions.h"
#include "tools/training/train_params.h"
#include "openzl/codecs/zl_zstd.h"
#include "openzl/codecs/zl_clustering.h"
#include "tools/training/utils/utils.h"

namespace {
void throwLayoutMismatch(JNIEnv* env, const char* message) noexcept
{
    if (env->ExceptionCheck()) return;
    auto clazz = env->FindClass("io/github/hybledav/OpenZLLayoutMismatchException");
    if (clazz == nullptr) return;
    env->ThrowNew(clazz, message);
    env->DeleteLocalRef(clazz);
}

enum class Protocol : jint {
    Proto = 0,
    Zl    = 1,
    Json  = 2,
};

struct DirectIntoPerfCounters {
    std::atomic<uint64_t> parseNs{0};
    std::atomic<uint64_t> serializeNs{0};
    std::atomic<uint64_t> writeNs{0};
    std::atomic<uint64_t> calls{0};
};

struct StructuredPerfCounters {
    std::atomic<uint64_t> pinNs{0};
    std::atomic<uint64_t> buildNs{0};
    std::atomic<uint64_t> compressNs{0};
    std::atomic<uint64_t> outNs{0};
    std::atomic<uint64_t> calls{0};
};

DirectIntoPerfCounters& directIntoPerfCounters()
{
    static DirectIntoPerfCounters counters;
    return counters;
}

StructuredPerfCounters& structuredPerfCounters()
{
    static StructuredPerfCounters counters;
    return counters;
}

bool directIntoPerfEnabled()
{
    static bool enabled = []() {
        const char* raw = std::getenv("OPENZL_JNI_DIRECT_INTO_PROFILE");
        return raw != nullptr && raw[0] != '\0' && std::strcmp(raw, "0") != 0;
    }();
    return enabled;
}

bool structuredPerfEnabled()
{
    static bool enabled = []() {
        const char* raw = std::getenv("OPENZL_JNI_STRUCTURED_PROFILE");
        return raw != nullptr && raw[0] != '\0' && std::strcmp(raw, "0") != 0;
    }();
    return enabled;
}

void recordDirectIntoPerf(uint64_t parseNs, uint64_t serializeNs, uint64_t writeNs)
{
    if (!directIntoPerfEnabled()) {
        return;
    }
    auto& counters = directIntoPerfCounters();
    counters.parseNs.fetch_add(parseNs, std::memory_order_relaxed);
    counters.serializeNs.fetch_add(serializeNs, std::memory_order_relaxed);
    counters.writeNs.fetch_add(writeNs, std::memory_order_relaxed);
    uint64_t calls = counters.calls.fetch_add(1, std::memory_order_relaxed) + 1;
    if (calls % 1000 != 0) {
        return;
    }
    double parseUs = static_cast<double>(counters.parseNs.load(std::memory_order_relaxed)) / calls / 1000.0;
    double serializeUs = static_cast<double>(counters.serializeNs.load(std::memory_order_relaxed)) / calls / 1000.0;
    double writeUs = static_cast<double>(counters.writeNs.load(std::memory_order_relaxed)) / calls / 1000.0;
    std::fprintf(stderr,
            "[openzl-jni] direct-into avg parse=%.2f us serialize=%.2f us write=%.2f us calls=%llu\n",
            parseUs,
            serializeUs,
            writeUs,
            static_cast<unsigned long long>(calls));
}

void recordStructuredPerf(uint64_t pinNs, uint64_t buildNs, uint64_t compressNs, uint64_t outNs)
{
    if (!structuredPerfEnabled()) {
        return;
    }
    auto& counters = structuredPerfCounters();
    counters.pinNs.fetch_add(pinNs, std::memory_order_relaxed);
    counters.buildNs.fetch_add(buildNs, std::memory_order_relaxed);
    counters.compressNs.fetch_add(compressNs, std::memory_order_relaxed);
    counters.outNs.fetch_add(outNs, std::memory_order_relaxed);
    uint64_t calls = counters.calls.fetch_add(1, std::memory_order_relaxed) + 1;
    if (calls % 1000 != 0) {
        return;
    }
    double pinUs = static_cast<double>(counters.pinNs.load(std::memory_order_relaxed)) / calls / 1000.0;
    double buildUs = static_cast<double>(counters.buildNs.load(std::memory_order_relaxed)) / calls / 1000.0;
    double compressUs = static_cast<double>(counters.compressNs.load(std::memory_order_relaxed)) / calls / 1000.0;
    double outUs = static_cast<double>(counters.outNs.load(std::memory_order_relaxed)) / calls / 1000.0;
    std::fprintf(stderr,
            "[openzl-jni] structured avg pin=%.2f us build=%.2f us compress=%.2f us out=%.2f us calls=%llu\n",
            pinUs,
            buildUs,
            compressUs,
            outUs,
            static_cast<unsigned long long>(calls));
}

Protocol parseProtocol(JNIEnv* env, jint value)
{
    switch (static_cast<Protocol>(value)) {
    case Protocol::Proto:
    case Protocol::Zl:
    case Protocol::Json:
        return static_cast<Protocol>(value);
    default:
        throwIllegalArgument(env, "Unsupported protocol specified");
        return Protocol::Proto; // Unreachable after exception
    }
}

std::string copyArrayRange(JNIEnv* env, jbyteArray array, jint offset, jint length)
{
    std::string data(static_cast<size_t>(length), '\0');
    if (length > 0) {
        env->GetByteArrayRegion(array, offset, length, reinterpret_cast<jbyte*>(data.data()));
    }
    return data;
}

std::string copyArray(JNIEnv* env, jbyteArray array)
{
    if (!array) {
        throwNew(env, JniRefs().nullPointerException, "payload");
        return {};
    }
    return copyArrayRange(env, array, 0, env->GetArrayLength(array));
}

jbyteArray makeByteArray(JNIEnv* env, const std::string& data)
{
    if (data.size() > static_cast<size_t>(std::numeric_limits<jsize>::max())) {
        throwIllegalState(env, "Result exceeds Java array limit");
        return nullptr;
    }
    jbyteArray out = env->NewByteArray(static_cast<jsize>(data.size()));
    if (out == nullptr) {
        throwNew(env, JniRefs().outOfMemoryError, "Unable to allocate result array");
        return nullptr;
    }
    if (!data.empty()) {
        env->SetByteArrayRegion(
                out,
                0,
                static_cast<jsize>(data.size()),
                reinterpret_cast<const jbyte*>(data.data()));
    }
    return out;
}


jint encodeRequiredLength(size_t required)
{
    if (required > static_cast<size_t>(std::numeric_limits<jint>::max() - 1)) {
        return std::numeric_limits<jint>::min();
    }
    return -static_cast<jint>(required) - 1;
}

jint writeDirectBuffer(JNIEnv* env,
        jobject outputBuffer,
        jint outputPosition,
        jint outputLength,
        const std::string& data)
{
    if (!ensureDirectRange(env, outputBuffer, outputPosition, outputLength, "output")) {
        return 0;
    }
    if (data.size() > static_cast<size_t>(std::numeric_limits<jint>::max())) {
        throwIllegalState(env, "Converted payload exceeds Java buffer limit");
        return 0;
    }
    if (data.size() > static_cast<size_t>(outputLength)) {
        return encodeRequiredLength(data.size());
    }
    void* outputAddress = env->GetDirectBufferAddress(outputBuffer);
    if (outputAddress == nullptr) {
        throwIllegalArgument(env, "output must be a direct ByteBuffer");
        return 0;
    }
    if (!data.empty()) {
        char* target = static_cast<char*>(outputAddress) + outputPosition;
        std::memcpy(target, data.data(), data.size());
    }
    return static_cast<jint>(data.size());
}

std::string requireMessageType(JNIEnv* env, jstring typeName)
{
    if (typeName == nullptr) {
        throwNew(env, JniRefs().nullPointerException, "messageType");
        return {};
    }
    const char* chars = env->GetStringUTFChars(typeName, nullptr);
    if (chars == nullptr) {
        throwNew(env, JniRefs().outOfMemoryError, "Failed to read messageType");
        return {};
    }
    const auto release = [env, typeName](const char* ptr) { env->ReleaseStringUTFChars(typeName, ptr); };
    const std::unique_ptr<const char, decltype(release)> view(chars, release);
    std::string out(view.get());
    if (out.empty()) {
        throwIllegalArgument(env, "messageType must not be empty");
        return {};
    }
    return out;
}

void parseIntoMessage(
        JNIEnv* env,
        Protocol protocol,
        const std::string& payload,
        google::protobuf::Message& message,
        openzl::protobuf::ProtoDeserializer& deserializer)
{
    switch (protocol) {
    case Protocol::Proto: {
        if (!message.ParseFromString(payload)) {
            throwIllegalArgument(env, "Failed to parse protobuf payload");
        }
        return;
    }
    case Protocol::Zl: {
        deserializer.deserialize(payload, message);
        return;
    }
    case Protocol::Json: {
        auto status = google::protobuf::util::JsonStringToMessage(payload, &message);
        if (!status.ok()) {
            throwIllegalArgument(env, "Failed to parse JSON payload: " + std::string(status.message()));
        }
        return;
    }
    }
}

struct UnrepresentableField {
    const google::protobuf::Descriptor* messageType;
    int number;
    bool extension;
};

bool checkMapEntryFields(google::protobuf::io::CodedInputStream& input,
        const google::protobuf::Descriptor& descriptor, int groupField,
        std::optional<UnrepresentableField>& unsupported);

void inspectSerializedMapFields(std::string_view wire,
        const google::protobuf::Descriptor& descriptor,
        std::optional<UnrepresentableField>& unsupported)
{
    if (wire.size() > static_cast<size_t>(std::numeric_limits<int>::max())) {
        throw std::invalid_argument("Protobuf wire payload exceeds the validation size limit");
    }
    google::protobuf::io::CodedInputStream input(
            reinterpret_cast<const uint8_t*>(wire.data()), static_cast<int>(wire.size()));
    if (!checkMapEntryFields(input, descriptor, 0, unsupported) && !unsupported) {
        throw std::invalid_argument("Unable to verify protobuf map entry fields");
    }
}

// The generic field streams cannot carry unknown field values and their reader
// resolves fields by number using the message descriptor, excluding extensions.
// Check the entire populated message before collecting or producing those streams.
// JSON additionally expands Any.value according to its type URL. The separate
// template instantiation leaves the ordinary OpenZL traversal unchanged.
template <bool expandJsonAny = false>
std::optional<UnrepresentableField> findUnrepresentableField(
        const google::protobuf::Message& message, bool* containsMapEntries = nullptr, int depth = 0)
{
    // Raw protobuf parsing has its own recursion limit. Bound this walk as well
    // for messages produced by a legacy OpenZL decoder.
    if (depth > 100) {
        throw std::invalid_argument("Protobuf message nesting exceeds the validation limit");
    }
    const auto* descriptor = message.GetDescriptor();
    const auto* reflection = message.GetReflection();
    const auto& unknown = reflection->GetUnknownFields(message);
    if (unknown.field_count() != 0) {
        return UnrepresentableField{ descriptor, unknown.field(0).number(), false };
    }

    if (descriptor->extension_range_count() != 0) {
        std::vector<const google::protobuf::FieldDescriptor*> populated;
        reflection->ListFields(message, &populated);
        for (const auto* field : populated) {
            if (field->is_extension()) {
                return UnrepresentableField{ descriptor, field->number(), true };
            }
        }
    }

    if constexpr (expandJsonAny) {
        if (descriptor->full_name() == "google.protobuf.Any") {
            using Field = google::protobuf::FieldDescriptor;
            const auto* typeField = descriptor->FindFieldByNumber(1);
            const auto* valueField = descriptor->FindFieldByNumber(2);
            if (!typeField || !valueField || typeField->type() != Field::TYPE_STRING
                    || valueField->type() != Field::TYPE_BYTES
                    || typeField->is_repeated() || valueField->is_repeated()) {
                throw std::invalid_argument("Invalid google.protobuf.Any descriptor");
            }
            const auto typeUrl = reflection->GetString(message, typeField);
            std::string scratch;
            const auto& wire = reflection->GetStringReference(message, valueField, &scratch);
            if (typeUrl.empty() && wire.empty()) {
                return std::nullopt;
            }
            // Match Protobuf's JSON type lookup: resolve the suffix after the last
            // slash in the same descriptor pool used for the containing Any.
            const auto slash = typeUrl.rfind('/');
            if (slash == std::string::npos || slash == 0) {
                throw std::invalid_argument("Invalid type URL in google.protobuf.Any");
            }
            const auto* embeddedDescriptor =
                    descriptor->file()->pool()->FindMessageTypeByName(typeUrl.substr(slash + 1));
            if (!embeddedDescriptor) {
                throw std::invalid_argument("Unregistered embedded type in google.protobuf.Any");
            }
            google::protobuf::DynamicMessageFactory factory;
            const auto* prototype = factory.GetPrototype(embeddedDescriptor);
            if (!prototype || wire.size() > static_cast<size_t>(std::numeric_limits<int>::max())) {
                throw std::invalid_argument("Unable to validate embedded type in google.protobuf.Any");
            }
            std::unique_ptr<google::protobuf::Message> embedded(prototype->New());
            if (!embedded->ParseFromArray(wire.data(), static_cast<int>(wire.size()))) {
                throw std::invalid_argument("Invalid embedded protobuf payload in google.protobuf.Any");
            }
            bool embeddedHasMaps = false;
            auto unsupported = findUnrepresentableField<true>(*embedded, &embeddedHasMaps, depth + 1);
            // The protobuf map parser may discard unknown wire fields before
            // reflection sees them. Scan the embedded original wire too.
            if (!unsupported && embeddedHasMaps && !wire.empty()) {
                inspectSerializedMapFields(wire, *embeddedDescriptor, unsupported);
            }
            return unsupported;
        }
    }

    for (int i = 0; i < descriptor->field_count(); ++i) {
        const auto* field = descriptor->field(i);
        if (field->cpp_type() != google::protobuf::FieldDescriptor::CPPTYPE_MESSAGE) {
            continue;
        }
        if (field->is_repeated()) {
            const int count = reflection->FieldSize(message, field);
            if (containsMapEntries && field->is_map() && count != 0) {
                *containsMapEntries = true;
            }
            for (int index = 0; index < count; ++index) {
                auto unsupported = findUnrepresentableField<expandJsonAny>(
                        reflection->GetRepeatedMessage(message, field, index), containsMapEntries, depth + 1);
                if (unsupported) return unsupported;
            }
        } else if (reflection->HasField(message, field)) {
            auto unsupported = findUnrepresentableField<expandJsonAny>(
                    reflection->GetMessage(message, field), containsMapEntries, depth + 1);
            if (unsupported) return unsupported;
        }
    }
    return std::nullopt;
}

// Protobuf's map parser silently skips unknown tags inside synthetic map
// entries, and can discard earlier duplicate entries. Reflection therefore
// cannot see all their original fields. Inspect the wire input when the parsed
// message contains maps. The protobuf wire reader skips ordinary scalar values.
bool checkMapEntryFields(google::protobuf::io::CodedInputStream& input,
        const google::protobuf::Descriptor& descriptor, int groupField,
        std::optional<UnrepresentableField>& unsupported)
{
    using Wire = google::protobuf::internal::WireFormatLite;
    while (const uint32_t tag = input.ReadTag()) {
        const int number = Wire::GetTagFieldNumber(tag);
        const auto wireType = Wire::GetTagWireType(tag);
        if (wireType == Wire::WIRETYPE_END_GROUP) {
            return groupField == number;
        }
        const auto* field = descriptor.FindFieldByNumber(number);
        if (!field || (wireType != Wire::WireTypeForFieldType(static_cast<Wire::FieldType>(field->type()))
                && !(field->is_packable() && wireType == Wire::WIRETYPE_LENGTH_DELIMITED))) {
            unsupported = UnrepresentableField{ &descriptor, number, false };
            return false;
        }
        if (field->type() == google::protobuf::FieldDescriptor::TYPE_MESSAGE
                && wireType == Wire::WIRETYPE_LENGTH_DELIMITED) {
            int length;
            if (!input.ReadVarintSizeAsInt(&length) || length > input.BytesUntilLimit()
                    || !input.IncrementRecursionDepth()) {
                return false;
            }
            const auto limit = input.PushLimit(length);
            const bool valid = checkMapEntryFields(input, *field->message_type(), 0, unsupported)
                    && input.BytesUntilLimit() == 0;
            input.PopLimit(limit);
            input.DecrementRecursionDepth();
            if (!valid) return false;
        } else if (field->type() == google::protobuf::FieldDescriptor::TYPE_GROUP
                && wireType == Wire::WIRETYPE_START_GROUP) {
            if (!input.IncrementRecursionDepth()) return false;
            const bool valid = checkMapEntryFields(input, *field->message_type(), number, unsupported);
            input.DecrementRecursionDepth();
            if (!valid) return false;
        } else if (!Wire::SkipField(&input, tag)) {
            return false;
        }
    }
    return groupField == 0 && input.ConsumedEntireMessage();
}

bool requireRepresentableFields(JNIEnv* env, const google::protobuf::Message& message,
        std::string_view originalProto = {}, bool expandJsonAny = false)
{
    try {
        bool containsMapEntries = false;
        auto unsupported = expandJsonAny
                ? findUnrepresentableField<true>(message, &containsMapEntries)
                : findUnrepresentableField(message, &containsMapEntries);
        if (!unsupported && containsMapEntries && !originalProto.empty()) {
            inspectSerializedMapFields(originalProto, *message.GetDescriptor(), unsupported);
        }
        if (!unsupported) return true;
        throwIllegalArgument(env, "Protobuf field " + std::to_string(unsupported->number)
                + " in " + std::string(unsupported->messageType->full_name())
                + (unsupported->extension ? " is an extension" : " is unknown")
                + " and cannot be preserved by this conversion");
        return false;
    } catch (const std::invalid_argument& ex) {
        throwIllegalArgument(env, ex.what());
        return false;
    }
}

std::string serialiseMessage(
        JNIEnv* env,
        Protocol protocol,
        const google::protobuf::Message& message,
        openzl::protobuf::ProtoSerializer* serializer)
{
    switch (protocol) {
    case Protocol::Proto: {
        std::string out;
        if (!message.SerializeToString(&out)) {
            throwIllegalState(env, "Failed to serialise protobuf message");
        }
        return out;
    }
    case Protocol::Zl:
        if (!serializer) throw std::logic_error("Missing serializer for OpenZL output");
        return serializer->serialize(message);
    case Protocol::Json: {
        std::string json;
        auto status = google::protobuf::util::MessageToJsonString(message, &json);
        if (!status.ok()) {
            throwIllegalState(env, "Failed to serialise message to JSON: " + std::string(status.message()));
        }
        return json;
    }
    }
    throwIllegalState(env, "Unhandled protocol");
    return {};
}

void tuneSerializer(openzl::protobuf::ProtoSerializer& serializer)
{
    if (auto* compressor = serializer.getCompressor()) {
        if (compressor->getParameter(openzl::CParam::FormatVersion) == 0) {
            compressor->setParameter(openzl::CParam::FormatVersion, ZL_getDefaultEncodingVersion());
        }
        compressor->setParameter(openzl::CParam::CompressionLevel, 1);
        compressor->setParameter(openzl::CParam::MinStreamSize, 0);
    }
}

void configureSerializer(openzl::protobuf::ProtoSerializer& serializer)
{
    try {
        tuneSerializer(serializer);
    } catch (...) {
        // Ordinary conversion can fall back to upstream tuning defaults.
    }
}

constexpr size_t kMinTrainingSamples          = 4;
constexpr size_t kMaxTrainingSamples          = 24;
constexpr size_t kMinTrainingSampleBytes      = 1 << 10;   // 1 KiB
constexpr size_t kMaxTrainingCorpusBytes      = kMaxTrainingSamples * (1 << 20); // 24 MiB per type

struct SerializerCacheEntry {
    std::unique_ptr<openzl::protobuf::ProtoSerializer> serializer;
    size_t appliedGeneration = 0;
    bool usingTrainedGraph = false;

    openzl::protobuf::ProtoSerializer& getSerializer()
    {
        if (!serializer) {
            serializer = std::make_unique<openzl::protobuf::ProtoSerializer>();
            configureSerializer(*serializer);
        }
        return *serializer;
    }

    void discardTrainedGraph()
    {
        if (usingTrainedGraph) {
            serializer.reset();
            usingTrainedGraph = false;
        }
    }
};

struct ExplicitProtoSerializer {
    openzl::protobuf::ProtoSerializer serializer;

    explicit ExplicitProtoSerializer(const std::string& serialized)
    {
        openzl::Compressor trained;
        trained.deserialize(serialized);
        serializer.setCompressor(std::move(trained));
        configureSerializer(serializer);
    }
};

class CompressorTrainingRegistry {
public:
    enum class Failure : int { None, NoGraph, TrainingException, ApplicationException };

    struct State {
        std::mutex mutex;
        bool trainingComplete = false;
        bool trainingInProgress = false;
        size_t generation = 0; // Graph selection generation, including explicit disable.
        size_t configurationRevision = 0; // Invalidates an in-flight batch on reconfiguration.
        std::vector<std::string> samples;
        std::string serialized;
        size_t minSamples = kMinTrainingSamples;
        size_t inFlightSamples = 0;
        size_t inFlightBytes = 0;
        size_t trainingAttempts = 0;
        size_t trainingFailures = 0;
        size_t discardedAttempts = 0;
        size_t applicationFailures = 0;
        Failure lastFailure = Failure::None;
    };

    static size_t corpusSize(const std::vector<std::string>& samples)
    {
        size_t bytes = 0;
        for (const auto& sample : samples) bytes += sample.size();
        return bytes;
    }

    static CompressorTrainingRegistry& instance()
    {
        static CompressorTrainingRegistry registry;
        return registry;
    }

    State& state(const std::string& type)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto& entry = states_[type];
        if (!entry) {
            entry = std::make_unique<State>();
        }
        return *entry;
    }

private:
    CompressorTrainingRegistry() = default;

    std::mutex mutex_;
    std::unordered_map<std::string, std::unique_ptr<State>> states_;
};

SerializerCacheEntry& serializerEntryForType(const std::string& type);
std::shared_ptr<openzl::protobuf::ProtoSerializer> serializerForExplicitCompressor(
        JNIEnv* env,
        const std::string& type,
        jbyteArray compressorBytes);
void applyTrainedCompressor(
        const std::string& typeName,
        SerializerCacheEntry& entry);
void maybeAugmentTraining(
        const std::string& typeName,
        Protocol inputProtocol,
        const void* payloadPtr,
        size_t payloadLength,
        SerializerCacheEntry& entry);

using google::protobuf::DescriptorDatabase;
using google::protobuf::FileDescriptorProto;
using google::protobuf::SimpleDescriptorDatabase;

// Keep the database address used by the live pool stable. Replacing its contents
// after validation preserves existing descriptors and the caches that refer to them.
class PublishedDescriptorDatabase final : public DescriptorDatabase {
public:
    void publish(std::unique_ptr<SimpleDescriptorDatabase> database)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        database_ = std::move(database);
    }

    bool FindFileByName(StringViewArg name, FileDescriptorProto* output) override
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return database_->FindFileByName(name, output);
    }

    bool FindFileContainingSymbol(StringViewArg name, FileDescriptorProto* output) override
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return database_->FindFileContainingSymbol(name, output);
    }

    bool FindFileContainingExtension(StringViewArg type, int number, FileDescriptorProto* output) override
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return database_->FindFileContainingExtension(type, number, output);
    }

    bool FindAllExtensionNumbers(StringViewArg type, std::vector<int>* output) override
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return database_->FindAllExtensionNumbers(type, output);
    }

    bool FindAllFileNames(std::vector<std::string>* output) override
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return database_->FindAllFileNames(output);
    }

private:
    // Protobuf reflection can also query the database from an existing descriptor.
    std::mutex mutex_;
    std::unique_ptr<SimpleDescriptorDatabase> database_ = std::make_unique<SimpleDescriptorDatabase>();
};

FileDescriptorProto canonicalDescriptor(const google::protobuf::FileDescriptor& descriptor)
{
    FileDescriptorProto file;
    descriptor.CopyTo(&file);
    descriptor.CopyJsonNameTo(&file);
    // Use resolved import names and keep the public and weak flags attached
    // to the same imports when normalizing their order.
    const auto imports = file.dependency();
    auto* ordered = file.mutable_dependency();
    std::sort(ordered->begin(), ordered->end());
    for (auto* indices : {file.mutable_public_dependency(), file.mutable_weak_dependency()}) {
        for (auto& index : *indices) {
            index = static_cast<int>(std::lower_bound(ordered->begin(), ordered->end(), imports.Get(index))
                    - ordered->begin());
        }
        std::sort(indices->begin(), indices->end());
    }
    auto* optionImports = file.mutable_option_dependency();
    std::sort(optionImports->begin(), optionImports->end());
    return file;
}

const google::protobuf::FileDescriptor& requireFile(
        const google::protobuf::DescriptorPool& pool, const std::string& name)
{
    const auto* file = pool.FindFileByName(name);
    if (file == nullptr) {
        throw std::runtime_error("Failed to load descriptor: " + name);
    }
    return *file;
}

void checkSameDescriptor(const google::protobuf::FileDescriptor& left,
        const google::protobuf::FileDescriptor& right)
{
    if (!google::protobuf::util::MessageDifferencer::Equals(canonicalDescriptor(left), canonicalDescriptor(right))) {
        throw std::invalid_argument("Conflicting protobuf schema for file: " + std::string(left.name()));
    }
}

void addDescriptor(SimpleDescriptorDatabase& database, const FileDescriptorProto& file)
{
    if (!database.Add(file)) {
        throw std::invalid_argument("Conflicting protobuf symbols in file: " + file.name());
    }
}

void checkGeneratedSymbols(const google::protobuf::FileDescriptor& file)
{
    const auto& generated = *google::protobuf::DescriptorPool::generated_pool();
    const auto check = [&file, &generated](absl::string_view name, bool isPackage = false) {
        const auto* owner = generated.FindFileContainingSymbol(name);
        if (owner == nullptr || owner->name() == file.name()) {
            return;
        }
        const auto ownerPackage = owner->package();
        if (isPackage && (ownerPackage == name || (ownerPackage.size() > name.size()
                && ownerPackage.substr(0, name.size()) == name && ownerPackage[name.size()] == '.'))) {
            return;
        }
        throw std::invalid_argument("Conflicting protobuf symbol " + std::string(name) + " in file "
                + std::string(file.name()) + "; already defined in " + std::string(owner->name()));
    };

    // Sharing a generated package is valid. Introducing a package under a
    // generated type, or a declaration with the same name as a generated symbol, is not.
    for (auto scope = file.package(); !scope.empty();) {
        check(scope, true);
        const auto separator = scope.rfind('.');
        scope = scope.substr(0, separator == absl::string_view::npos ? 0 : separator);
    }
    // Nested symbols belong to their top-level declaration. Top-level enum
    // values occupy the enclosing package scope alongside the enum itself.
    for (int i = 0; i < file.message_type_count(); ++i) {
        check(file.message_type(i)->full_name());
    }
    for (int i = 0; i < file.enum_type_count(); ++i) {
        const auto* type = file.enum_type(i);
        check(type->full_name());
        for (int j = 0; j < type->value_count(); ++j) {
            check(type->value(j)->full_name());
        }
    }
    for (int i = 0; i < file.service_count(); ++i) {
        check(file.service(i)->full_name());
    }
    for (int i = 0; i < file.extension_count(); ++i) {
        check(file.extension(i)->full_name());
    }
}

class DescriptorRegistry {
public:
    static DescriptorRegistry& instance()
    {
        static DescriptorRegistry registry;
        return registry;
    }

    void registerDescriptorSet(const google::protobuf::FileDescriptorSet& set)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        registerDescriptorSetLocked(set);
    }

    std::unique_ptr<google::protobuf::Message> newMessage(const std::string& type)
    {
        if (type.empty()) {
            throw std::runtime_error("Protobuf message type must not be empty");
        }
        std::lock_guard<std::mutex> lock(mutex_);
        return newMessageLocked(type);
    }

    bool hasType(const std::string& type)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return findDescriptorLocked(type) != nullptr;
    }

    bool hasStructuredType(const std::string& type)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (validatedStructuredTypes_.count(type) != 0) return true;
        const auto* descriptor = findDescriptorLocked(type);
        if (descriptor == nullptr) return false;
        // Descriptor registrations are immutable, so the result remains valid for this process.
        openzl::protobuf::validateStructuredProtoSchema(*descriptor);
        validatedStructuredTypes_.insert(type);
        return true;
    }

    const google::protobuf::Descriptor* descriptor(const std::string& type)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return findDescriptorLocked(type);
    }

private:
    DescriptorRegistry()
            : generated_db_(*google::protobuf::DescriptorPool::generated_pool()),
              merged_db_(&file_db_, &generated_db_),
              pool_(&merged_db_),
              factory_(&pool_)
    {
        factory_.SetDelegateToGeneratedFactory(true);
    }

    void registerDescriptorSetLocked(const google::protobuf::FileDescriptorSet& set)
    {
        SimpleDescriptorDatabase incoming;
        std::unordered_map<std::string, const FileDescriptorProto*> firstByName;
        std::vector<const FileDescriptorProto*> firstFiles;
        std::vector<const FileDescriptorProto*> repeats;
        for (const auto& file : set.file()) {
            auto [entry, first] = firstByName.emplace(file.name(), &file);
            if (first) {
                addDescriptor(incoming, file);
                firstFiles.push_back(&file);
            } else if (!google::protobuf::util::MessageDifferencer::Equals(file, *entry->second)) {
                repeats.push_back(&file);
            }
        }

        google::protobuf::MergedDescriptorDatabase incomingDatabase(&incoming, &merged_db_);
        google::protobuf::DescriptorPool incomingPool(&incomingDatabase);
        std::vector<const FileDescriptorProto*> additions;
        for (const auto* file : firstFiles) {
            if (const auto* registered = pool_.FindFileByName(file->name())) {
                checkSameDescriptor(*registered, requireFile(incomingPool, file->name()));
            } else {
                additions.push_back(file);
            }
        }
        for (const auto* file : repeats) {
            SimpleDescriptorDatabase duplicate;
            addDescriptor(duplicate, *file);
            google::protobuf::MergedDescriptorDatabase duplicateDatabase(&duplicate, &incomingDatabase);
            google::protobuf::DescriptorPool duplicatePool(&duplicateDatabase);
            checkSameDescriptor(requireFile(incomingPool, file->name()), requireFile(duplicatePool, file->name()));
        }
        if (additions.empty()) {
            return;
        }

        auto draft = std::make_unique<SimpleDescriptorDatabase>();
        std::vector<std::string> registeredNames;
        file_db_.FindAllFileNames(&registeredNames);
        for (const auto& name : registeredNames) {
            FileDescriptorProto file;
            if (!file_db_.FindFileByName(name, &file)) {
                throw std::logic_error("Missing registered descriptor: " + name);
            }
            addDescriptor(*draft, file);
        }
        for (const auto* file : additions) {
            addDescriptor(*draft, *file);
        }

        google::protobuf::MergedDescriptorDatabase draftDatabase(draft.get(), &generated_db_);
        google::protobuf::DescriptorPool draftPool(&draftDatabase);
        // Check additions before replaying earlier imports. Loading descriptor.proto
        // through a registered option extension first would make the pool reject a
        // generated-symbol clash before we can report both conflicting files.
        for (const auto* file : additions) {
            checkGeneratedSymbols(requireFile(draftPool, file->name()));
        }
        for (const auto& name : registeredNames) {
            requireFile(draftPool, name);
        }
        file_db_.publish(std::move(draft));
    }

    const google::protobuf::Descriptor* findDescriptorLocked(const std::string& type)
    {
        if (type.empty()) {
            return nullptr;
        }
        const auto* desc = pool_.FindMessageTypeByName(type);
        if (desc != nullptr) {
            return desc;
        }
        return google::protobuf::DescriptorPool::generated_pool()->FindMessageTypeByName(type);
    }

    std::unique_ptr<google::protobuf::Message> newMessageLocked(const std::string& type)
    {
        const auto* desc = findDescriptorLocked(type);
        if (desc == nullptr) {
            throw std::runtime_error("Unknown protobuf message type: " + type);
        }

        const google::protobuf::Message* prototype = nullptr;
        if (desc->file()->pool() == &pool_) {
            prototype = factory_.GetPrototype(desc);
        } else {
            prototype = google::protobuf::MessageFactory::generated_factory()->GetPrototype(desc);
        }
        if (prototype == nullptr) {
            throw std::runtime_error("Unable to create prototype for protobuf message type: " + type);
        }
        return std::unique_ptr<google::protobuf::Message>(prototype->New());
    }

    std::mutex mutex_;
    std::unordered_set<std::string> validatedStructuredTypes_;
    PublishedDescriptorDatabase file_db_;
    google::protobuf::DescriptorPoolDatabase generated_db_;
    google::protobuf::MergedDescriptorDatabase merged_db_;
    google::protobuf::DescriptorPool pool_;
    google::protobuf::DynamicMessageFactory factory_;
};

std::unique_ptr<google::protobuf::Message> makeMessage(const std::string& type)
{
    return DescriptorRegistry::instance().newMessage(type);
}

google::protobuf::Message& reusableMessage(const std::string& type)
{
    thread_local std::unordered_map<std::string, std::unique_ptr<google::protobuf::Message>> cache;
    auto it = cache.find(type);
    if (it == cache.end()) {
        it = cache.emplace(type, makeMessage(type)).first;
    }
    google::protobuf::Message* message = it->second.get();
    message->Clear();
    return *message;
}

std::string trainCompressorFromSamples(
        const std::string& typeName,
        const std::vector<std::string>& samples,
        size_t minSamples)
{
    if (samples.size() < minSamples) {
        return {};
    }

    openzl::protobuf::ProtoSerializer serializer;
    configureSerializer(serializer);
    std::unique_ptr<google::protobuf::Message> prototype = makeMessage(typeName);
    if (!prototype) {
        return {};
    }

    std::vector<openzl::training::MultiInput> multiInputs;
    multiInputs.reserve(samples.size());

    for (const std::string& sample : samples) {
        if (!prototype->ParseFromString(sample) || findUnrepresentableField(*prototype)) {
            continue;
        }
        auto inputs = serializer.getTrainingInputs(*prototype);
        openzl::training::MultiInput multi;
        for (auto& input : inputs) {
            multi.add(std::move(input));
        }
        multiInputs.emplace_back(std::move(multi));
    }

    if (multiInputs.size() < minSamples) {
        return {};
    }

    openzl::training::TrainParams params;
    params.numSamples      = multiInputs.size();
    params.paretoFrontier  = false;
    params.threads = 1;
    params.maxTimeSecs = 1;
    params.compressorGenFunc = [](
            openzl::poly::string_view serialized, openzl::poly::string_view dictBundle) {
        auto compressor = std::make_unique<openzl::Compressor>();
        compressor->selectStartingGraph(openzl::protobuf::ZL_Protobuf_registerGraph(compressor->get()));
        compressor->deserialize(serialized, dictBundle);
        return compressor;
    };

    auto trained = openzl::training::train(
            multiInputs,
            *serializer.getCompressor(),
            params);
    if (trained.empty()) {
        return {};
    }
    return std::move(trained.front().serializedCompressor);
}

SerializerCacheEntry& serializerEntryForType(const std::string& type)
{
    thread_local std::unordered_map<std::string, SerializerCacheEntry> cache;
    auto [it, inserted] = cache.try_emplace(type);
    (void)inserted;
    applyTrainedCompressor(type, it->second);
    return it->second;
}

std::shared_ptr<openzl::protobuf::ProtoSerializer> serializerForExplicitCompressor(
        JNIEnv* env,
        const std::string& type,
        jbyteArray compressorBytes)
{
    if (compressorBytes == nullptr) {
        return nullptr;
    }

    std::string serialized = copyArray(env, compressorBytes);
    if (env->ExceptionCheck()) {
        return nullptr;
    }

    thread_local openzl::protobuf::jni::ExplicitCompressorCache<ExplicitProtoSerializer> cache;
    auto explicitSerializer = cache.get(type, std::move(serialized));
    return { explicitSerializer, &explicitSerializer->serializer };
}

openzl::protobuf::ProtoDeserializer& deserializerForType(const std::string& type)
{
    thread_local std::unordered_map<std::string, std::unique_ptr<openzl::protobuf::ProtoDeserializer>> cache;
    auto it = cache.find(type);
    if (it == cache.end()) {
        it = cache.emplace(type, std::make_unique<openzl::protobuf::ProtoDeserializer>()).first;
    }
    return *it->second;
}

void applyTrainedCompressor(
        const std::string& typeName,
        SerializerCacheEntry& entry)
{
    auto& state = CompressorTrainingRegistry::instance().state(typeName);
    std::string serialized;
    size_t generation = 0;
    try {
        {
            std::lock_guard<std::mutex> lock(state.mutex);
            generation = state.generation;
            if (generation == entry.appliedGeneration) return;
            // Never use a graph from a previous selection after disabling or
            // publishing a replacement, even if the new graph cannot be applied.
            entry.discardTrainedGraph();
            if (state.serialized.empty()) {
                entry.appliedGeneration = generation;
                return;
            }
            serialized = state.serialized;
        }
        openzl::Compressor trained;
        trained.deserialize(serialized);
        auto replacement = std::make_unique<openzl::protobuf::ProtoSerializer>();
        replacement->setCompressor(std::move(trained));
        tuneSerializer(*replacement);
        {
            std::lock_guard<std::mutex> lock(state.mutex);
            if (state.generation != generation) return;
            entry.serializer = std::move(replacement);
            entry.usingTrainedGraph = true;
            entry.appliedGeneration = generation;
        }
    } catch (...) {
        std::lock_guard<std::mutex> lock(state.mutex);
        ++state.applicationFailures;
        state.lastFailure = CompressorTrainingRegistry::Failure::ApplicationException;
        // The default serializer remains available. Another conversion may retry.
    }
}

void maybeAugmentTraining(
        const std::string& typeName,
        Protocol inputProtocol,
        const void* payloadPtr,
        size_t payloadLength,
        SerializerCacheEntry& entry)
{
    if (inputProtocol != Protocol::Proto) return;
    if (payloadPtr == nullptr || payloadLength < kMinTrainingSampleBytes) return;

    auto& state = CompressorTrainingRegistry::instance().state(typeName);
    using TrainingFailure = CompressorTrainingRegistry::Failure;
    std::vector<std::string> samplesToTrain;
    size_t minSamplesForTraining = 0;
    size_t configurationRevision = 0;
    bool graphSelectionChanged = false;
    {
        std::lock_guard<std::mutex> lock(state.mutex);
        graphSelectionChanged = state.generation != entry.appliedGeneration;
        minSamplesForTraining = state.minSamples;
        if (minSamplesForTraining != 0 && !state.trainingComplete && !state.trainingInProgress) {
            // Each sample must fit its share of the raw corpus budget so the
            // configured minimum remains reachable without unbounded retention.
            if (state.samples.size() < minSamplesForTraining
                    && payloadLength <= kMaxTrainingCorpusBytes / minSamplesForTraining) {
                state.samples.emplace_back(static_cast<const char*>(payloadPtr), payloadLength);
            }
            if (state.samples.size() >= minSamplesForTraining) {
                configurationRevision = state.configurationRevision;
                state.trainingInProgress = true;
                state.inFlightSamples = state.samples.size();
                state.inFlightBytes = CompressorTrainingRegistry::corpusSize(state.samples);
                ++state.trainingAttempts;
                samplesToTrain.swap(state.samples);
            }
        }
    }
    if (samplesToTrain.empty()) {
        // Recheck the selection in case another caller finished training or
        // disabled it since the serializer was initially chosen.
        if (graphSelectionChanged) applyTrainedCompressor(typeName, entry);
        return;
    }

    std::string serialized;
    TrainingFailure failure = TrainingFailure::None;
    try {
        serialized = trainCompressorFromSamples(typeName, samplesToTrain, minSamplesForTraining);
        if (serialized.empty()) failure = TrainingFailure::NoGraph;
    } catch (...) {
        failure = TrainingFailure::TrainingException;
    }
    // Release retained raw samples before another caller can collect a batch.
    samplesToTrain.clear();
    {
        std::lock_guard<std::mutex> lock(state.mutex);
        state.trainingInProgress = false;
        state.inFlightSamples = 0;
        state.inFlightBytes = 0;
        if (failure != TrainingFailure::None) {
            ++state.trainingFailures;
            state.lastFailure = failure;
        }
        if (configurationRevision != state.configurationRevision) {
            // A disabled or reconfigured type cannot publish an old batch.
            ++state.discardedAttempts;
        } else if (failure == TrainingFailure::None) {
            state.serialized = std::move(serialized);
            state.trainingComplete = true;
            ++state.generation;
        }
    }
    applyTrainedCompressor(typeName, entry);
}


struct StructuredJNIRefs {
    jclass inputsClass = nullptr;
    jfieldID fieldIdsField = nullptr;
    jfieldID fieldTypesField = nullptr;
    jfieldID fieldLengthsField = nullptr;
    jfieldID fieldsField = nullptr;
    jfieldID fieldCountField = nullptr;

    jfieldID fieldStreamTagField = nullptr;
    jfieldID fieldStreamKindField = nullptr;
    jfieldID fieldStreamDataField = nullptr;
    jfieldID fieldStreamLengthsField = nullptr;

    jfieldID dataField = nullptr;
    jfieldID sizeField = nullptr;
};

// Resolve the field IDs for each supported input layout once. The existing
// bridge and the library's own Java input type can coexist in one JVM.
const StructuredJNIRefs* structuredJniRefs(JNIEnv* env, jobject inputs)
{
    static std::mutex mutex;
    static StructuredJNIRefs layouts[2];
    std::lock_guard<std::mutex> lock(mutex);
    StructuredJNIRefs* slot = nullptr;
    for (auto& layout : layouts) {
        if (!layout.inputsClass) {
            slot = &layout;
            break;
        }
        if (env->IsInstanceOf(inputs, layout.inputsClass)) {
            return &layout;
        }
    }
    if (!slot) {
        throwIllegalArgument(env, "Unexpected structured protobuf input class");
        return nullptr;
    }
    auto inputClass = env->GetObjectClass(inputs);
    if (!inputClass) {
        return nullptr;
    }
    auto classClass = env->GetObjectClass(inputClass);
    if (!classClass) {
        return nullptr;
    }
    auto getName = env->GetMethodID(classClass, "getName", "()Ljava/lang/String;");
    if (!getName) {
        return nullptr;
    }
    auto name = static_cast<jstring>(env->CallObjectMethod(inputClass, getName));
    if (env->ExceptionCheck() || !name) {
        return nullptr;
    }
    const char* chars = env->GetStringUTFChars(name, nullptr);
    if (!chars) {
        return nullptr;
    }
    std::string inputName(chars);
    env->ReleaseStringUTFChars(name, chars);
    std::replace(inputName.begin(), inputName.end(), '.', '/');
    const std::string accumulatorName = inputName + "$ByteAccumulator";
    const std::string streamName = inputName + "$FieldStream";
    const std::string accumulatorSignature = "L" + accumulatorName + ";";
    const std::string fieldsSignature = "[L" + streamName + ";";

    auto accumulatorClass = env->FindClass(accumulatorName.c_str());
    if (!accumulatorClass) {
        return nullptr;
    }
    auto streamClass = env->FindClass(streamName.c_str());
    if (!streamClass) {
        return nullptr;
    }
    auto fieldId = [&](jclass owner, const char* field, const char* signature) {
        return env->ExceptionCheck() ? nullptr : env->GetFieldID(owner, field, signature);
    };

    StructuredJNIRefs resolved;
    resolved.fieldIdsField = fieldId(inputClass, "fieldIds", accumulatorSignature.c_str());
    resolved.fieldTypesField = fieldId(inputClass, "fieldTypes", accumulatorSignature.c_str());
    resolved.fieldLengthsField = fieldId(inputClass, "fieldLengths", accumulatorSignature.c_str());
    resolved.fieldsField = fieldId(inputClass, "fields", fieldsSignature.c_str());
    resolved.fieldCountField = fieldId(inputClass, "fieldCount", "I");
    resolved.fieldStreamTagField = fieldId(streamClass, "tag", "I");
    resolved.fieldStreamKindField = fieldId(streamClass, "kind", "I");
    resolved.fieldStreamDataField = fieldId(streamClass, "data", accumulatorSignature.c_str());
    resolved.fieldStreamLengthsField = fieldId(streamClass, "lengths", accumulatorSignature.c_str());
    resolved.dataField = fieldId(accumulatorClass, "data", "Ljava/nio/ByteBuffer;");
    resolved.sizeField = fieldId(accumulatorClass, "size", "I");
    if (env->ExceptionCheck()) {
        return nullptr;
    }
    resolved.inputsClass = static_cast<jclass>(env->NewGlobalRef(inputClass));
    if (!resolved.inputsClass) {
        return nullptr;
    }
    *slot = resolved;
    return slot;
}

struct StructuredPinnedBuffers {
    openzl::protobuf::StructuredProtoBuffers streams;
    std::vector<jobject> references;
};

void releaseStructuredPinnedBuffers(JNIEnv* env, StructuredPinnedBuffers& buffers)
{
    for (auto reference : buffers.references) {
        env->DeleteLocalRef(reference);
    }
    buffers.references.clear();
}

bool pinAccumulator(
        JNIEnv* env,
        jobject accumulator,
        const StructuredJNIRefs& refs,
        openzl::protobuf::StructuredProtoBuffer& stream,
        bool allowNull,
        std::vector<jobject>& references)
{
    if (accumulator == nullptr) {
        if (allowNull) {
            return true;
        }
        throwIllegalState(env, "Structured protobuf accumulator must not be null");
        return false;
    }
    references.push_back(accumulator);
    jobject data = env->GetObjectField(accumulator, refs.dataField);
    if (data == nullptr) {
        return false;
    }
    references.push_back(data);
    jint size = env->GetIntField(accumulator, refs.sizeField);
    if (size < 0) {
        throwIllegalState(env, "Structured protobuf input stream size must be non-negative");
        return false;
    }
    stream.size = static_cast<size_t>(size);
    if (stream.size == 0) {
        return true;
    }
    const auto* address = static_cast<const unsigned char*>(env->GetDirectBufferAddress(data));
    if (address == nullptr) {
        throwIllegalState(env, "Structured protobuf input buffer must be direct");
        return false;
    }
    stream.address = address;
    return true;
}

bool pinStructuredBuffers(JNIEnv* env, jobject inputs, StructuredPinnedBuffers& buffers)
{
    const auto* refs = structuredJniRefs(env, inputs);
    if (!refs) {
        return false;
    }
    auto& references = buffers.references;
    auto& streams = buffers.streams;
    auto fields = static_cast<jobjectArray>(env->GetObjectField(inputs, refs->fieldsField));
    const jint count = fields ? env->GetIntField(inputs, refs->fieldCountField) : 0;
    if (count < 0) {
        throwIllegalState(env, "Structured protobuf fieldCount must be non-negative");
        return false;
    }
    references.reserve(7 + size_t{5} * static_cast<size_t>(count));
    if (fields) {
        references.push_back(fields);
    }
    if (!pinAccumulator(env, env->GetObjectField(inputs, refs->fieldIdsField), *refs, streams.fieldIds, false, references)
            || !pinAccumulator(env, env->GetObjectField(inputs, refs->fieldTypesField), *refs, streams.fieldTypes, false, references)
            || !pinAccumulator(env, env->GetObjectField(inputs, refs->fieldLengthsField), *refs, streams.fieldLengths, false, references)) {
        return false;
    }

    streams.valueStreams.reserve(static_cast<size_t>(count));
    for (jsize i = 0; i < count; ++i) {
        jobject field = env->GetObjectArrayElement(fields, i);
        if (field == nullptr) {
            return false;
        }
        references.push_back(field);
        openzl::protobuf::StructuredProtoField stream;
        stream.tag = env->GetIntField(field, refs->fieldStreamTagField);
        stream.kind = env->GetIntField(field, refs->fieldStreamKindField);
        if (!pinAccumulator(env, env->GetObjectField(field, refs->fieldStreamDataField), *refs, stream.data, false, references)
                || !pinAccumulator(env, env->GetObjectField(field, refs->fieldStreamLengthsField), *refs, stream.lengths, true, references)) {
            return false;
        }
        streams.valueStreams.emplace_back(std::move(stream));
    }
    return true;
}

using openzl::protobuf::StructuredProtoCompressor;

StructuredProtoCompressor& defaultStructuredCompressor(const std::string& type)
{
    thread_local std::unordered_map<std::string, std::unique_ptr<StructuredProtoCompressor>> cache;
    auto it = cache.find(type);
    if (it == cache.end()) {
        auto compressor = std::make_unique<StructuredProtoCompressor>(
                *DescriptorRegistry::instance().descriptor(type));
        it = cache.emplace(type, std::move(compressor)).first;
    }
    return *it->second;
}

std::shared_ptr<StructuredProtoCompressor> explicitStructuredCompressor(
        const std::string& type,
        std::string serialized)
{
    thread_local openzl::protobuf::jni::ExplicitCompressorCache<StructuredProtoCompressor> cache;
    return cache.get(type, std::move(serialized));
}

jbyteArray compressStructuredPayload(
        JNIEnv* env,
        jobject structuredInputs,
        jbyteArray compressorBytes,
        const std::string& typeName)
{
    StructuredPinnedBuffers buffers;
    try {
        const auto pinStart = std::chrono::steady_clock::now();
        if (!pinStructuredBuffers(env, structuredInputs, buffers)) {
            releaseStructuredPinnedBuffers(env, buffers);
            return nullptr;
        }
        const auto pinEnd = std::chrono::steady_clock::now();
        const auto buildStart = std::chrono::steady_clock::now();
        auto inputs = openzl::protobuf::makeStructuredProtoInputs(buffers.streams);
        const auto buildEnd = std::chrono::steady_clock::now();
        std::string result;
        const auto compressStart = std::chrono::steady_clock::now();
        if (compressorBytes != nullptr) {
            std::string serialized = copyArray(env, compressorBytes);
            if (env->ExceptionCheck()) {
                releaseStructuredPinnedBuffers(env, buffers);
                return nullptr;
            }
            result = explicitStructuredCompressor(typeName, std::move(serialized))->compress(inputs);
        } else {
            result = defaultStructuredCompressor(typeName).compress(inputs);
        }
        const auto compressEnd = std::chrono::steady_clock::now();
        releaseStructuredPinnedBuffers(env, buffers);
        const auto outStart = std::chrono::steady_clock::now();
        jbyteArray out = makeByteArray(env, result);
        const auto outEnd = std::chrono::steady_clock::now();
        recordStructuredPerf(
                static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(pinEnd - pinStart).count()),
                static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(buildEnd - buildStart).count()),
                static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(compressEnd - compressStart).count()),
                static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(outEnd - outStart).count()));
        return out;
    } catch (const std::exception& ex) {
        releaseStructuredPinnedBuffers(env, buffers);
        throwIllegalState(env, ex.what());
        return nullptr;
    }
}

jbyteArray decompressStructuredPayload(
        JNIEnv* env,
        jbyteArray payload,
        const std::string& typeName,
        size_t maxWireBytes = openzl::protobuf::jni::wire::kMaxWireBytes,
        std::optional<size_t> maxReconstructionBytes = std::nullopt)
{
    try {
        std::string compressed = copyArray(env, payload);
        if (env->ExceptionCheck()) {
            return nullptr;
        }
        auto& message = reusableMessage(typeName);
        return makeByteArray(env, openzl::protobuf::decompressStructuredProto(compressed, message, maxWireBytes,
                maxReconstructionBytes));
    } catch (const openzl::protobuf::jni::ProtobufLayoutMismatch& ex) {
        throwLayoutMismatch(env, ex.what());
        return nullptr;
    } catch (const std::exception& ex) {
        throwIllegalState(env, ex.what());
        return nullptr;
    }
}

// One explicitly dictionary-configured context per calling thread. Replacement
// is transactional and bounded to the most recently used graph/bundle pair.
ZL_GraphID registerProtobufTrainingGraph(ZL_Compressor* compressor, bool dictionaries)
{
    if (!dictionaries) return openzl::protobuf::ZL_Protobuf_registerGraph(compressor);
    // The upstream Protobuf ACE graph contains no trainable dictionary nodes.
    // Preserve typed-stream clustering, with a dictionary-trainable Zstd backend.
    const ZL_GraphID backend = openzl::unwrap(ZL_Compressor_buildTrainableZstdGraph(compressor));
    ZL_ClusteringConfig config{};
    return ZL_Clustering_registerGraph(compressor, &config, &backend, 1);
}

struct DictionaryConversionContext {
    std::string graphBytes;
    std::string bundleBytes;
    std::unique_ptr<openzl::FatBundleDictLoader> loader;
    openzl::protobuf::ProtoSerializer serializer;
    openzl::protobuf::ProtoDeserializer deserializer;

    DictionaryConversionContext(std::string graph, std::string bundle)
            : graphBytes(std::move(graph)), bundleBytes(std::move(bundle))
    {
        if (!bundleBytes.empty()) {
            loader = std::make_unique<openzl::FatBundleDictLoader>();
            loader->loadFatBundle(bundleBytes);
            deserializer.refDictLoader(ZL_FatBundleDictLoader_getDictLoader(loader->get()));
        }
        if (!graphBytes.empty()) {
            openzl::Compressor trained;
            trained.selectStartingGraph(registerProtobufTrainingGraph(trained.get(), !bundleBytes.empty()));
            trained.deserialize(graphBytes, bundleBytes);
            serializer.setCompressor(std::move(trained));
        }
        configureSerializer(serializer);
    }
};

thread_local std::unique_ptr<DictionaryConversionContext> dictionaryConversionCache;

jbyteArray convertPayload(JNIEnv* env,
        Protocol inProto,
        Protocol outProto,
        const void* payloadPtr,
        size_t payloadLength,
        jbyteArray compressorBytes,
        const std::string& typeName)
{
    try {
        openzl::protobuf::ProtoSerializer* serializerPtr = nullptr;
        SerializerCacheEntry* serializerEntry = nullptr;
        std::shared_ptr<openzl::protobuf::ProtoSerializer> explicitSerializer;
        if (compressorBytes != nullptr) {
            explicitSerializer = serializerForExplicitCompressor(env, typeName, compressorBytes);
            serializerPtr = explicitSerializer.get();
            if (env->ExceptionCheck() || serializerPtr == nullptr) {
                return nullptr;
            }
        } else if (outProto == Protocol::Zl) {
            serializerEntry = &serializerEntryForType(typeName);
            serializerPtr = &serializerEntry->getSerializer();
        }

        google::protobuf::Message& message = reusableMessage(typeName);
        if (inProto == Protocol::Zl && outProto == Protocol::Proto && compressorBytes == nullptr) {
            std::string wire;
            const auto compressed = std::string_view(static_cast<const char*>(payloadPtr), payloadLength);
            const bool canonical = openzl::protobuf::jni::tryWriteCanonicalProtobuf(compressed, *message.GetDescriptor(), wire);
            if (canonical) {
                return makeByteArray(env, wire);
            }
        }
        openzl::protobuf::ProtoDeserializer& deserializer =
                deserializerForType(typeName);
        if (inProto == Protocol::Proto) {
            if (!message.ParseFromArray(payloadPtr, static_cast<int>(payloadLength))) {
                throwIllegalArgument(env, "Failed to parse protobuf payload");
                return nullptr;
            }
        } else {
            const char* charPtr = static_cast<const char*>(payloadPtr);
            std::string payload(charPtr, payloadLength);
            parseIntoMessage(env, inProto, payload, message, deserializer);
            if (env->ExceptionCheck()) {
                return nullptr;
            }
        }

        if (inProto == Protocol::Proto && outProto == Protocol::Proto) {
            return copyByteArrayToJava(env, payloadPtr, payloadLength);
        }
        const auto originalProto = inProto == Protocol::Proto
                ? std::string_view(static_cast<const char*>(payloadPtr), payloadLength) : std::string_view{};
        if (outProto != Protocol::Proto
                && !requireRepresentableFields(env, message, originalProto, outProto == Protocol::Json)) {
            return nullptr;
        }
        if (serializerEntry != nullptr && outProto == Protocol::Zl) {
            maybeAugmentTraining(
                    typeName,
                    inProto,
                    payloadPtr,
                    payloadLength,
                    *serializerEntry);
            // Training may have swapped the compressor; refresh pointer for clarity.
            serializerPtr = &serializerEntry->getSerializer();
        }

        std::string result = serialiseMessage(env, outProto, message, serializerPtr);
        if (env->ExceptionCheck()) {
            return nullptr;
        }
        return makeByteArray(env, result);
    } catch (const std::exception& ex) {
        throwIllegalState(env, ex.what());
        return nullptr;
    }
}
} // namespace

extern "C" JNIEXPORT jbyteArray JNICALL Java_io_github_hybledav_OpenZLProtobuf_decompressBoundedNative(
        JNIEnv* env, jclass, jbyteArray payload, jstring messageType, jint maxWireBytes, jlong maxReconstructionBytes) try
{
    auto typeName = requireMessageType(env, messageType);
    if (env->ExceptionCheck()) return nullptr;
    if (!DescriptorRegistry::instance().hasType(typeName)) {
        throwIllegalArgument(env, "Unknown protobuf message type: " + typeName);
        return nullptr;
    }
    try {
        const std::string compressed = copyArray(env, payload);
        if (env->ExceptionCheck()) return nullptr;
        const auto& prototype = reusableMessage(typeName);
        return makeByteArray(env, openzl::protobuf::jni::decompressBoundedLegacyProtobuf(compressed, prototype,
                static_cast<size_t>(maxWireBytes), static_cast<size_t>(maxReconstructionBytes)));
    } catch (const std::bad_alloc&) {
        throwNew(env, JniRefs().outOfMemoryError, "Native allocation failed");
        return nullptr;
    } catch (const openzl::protobuf::jni::ProtobufLayoutMismatch& ex) {
        throwLayoutMismatch(env, ex.what());
        return nullptr;
    } catch (const std::exception& ex) {
        throwIllegalState(env, ex.what());
        return nullptr;
    }
} catch (...) {
    translateOpenZLException(env, "decompressBounded");
    return nullptr;
}

extern "C" JNIEXPORT void JNICALL Java_io_github_hybledav_OpenZLProtobuf_clearDictionaryCacheNative(
        JNIEnv*, jclass)
{
    dictionaryConversionCache.reset();
}

extern "C" JNIEXPORT jbyteArray JNICALL Java_io_github_hybledav_OpenZLProtobuf_convertWithBundleNative(
        JNIEnv* env, jclass, jbyteArray payload, jint inputProtocol, jint outputProtocol,
        jbyteArray graph, jbyteArray bundle, jstring messageType) try
{
    if (!payload || !bundle) {
        throwNew(env, JniRefs().nullPointerException, "Payload and dictionary bundle are required");
        return nullptr;
    }
    const auto in = parseProtocol(env, inputProtocol);
    if (env->ExceptionCheck()) return nullptr;
    const auto out = parseProtocol(env, outputProtocol);
    if (env->ExceptionCheck()) return nullptr;
    const auto type = requireMessageType(env, messageType);
    if (env->ExceptionCheck()) return nullptr;
    try {
        const auto inputBytes = copyArray(env, payload);
        if (env->ExceptionCheck()) return nullptr;
        const auto graphBytes = graph ? copyArray(env, graph) : std::string();
        if (env->ExceptionCheck()) return nullptr;
        const auto bundleBytes = copyArray(env, bundle);
        if (env->ExceptionCheck()) return nullptr;
        if (!dictionaryConversionCache
                || dictionaryConversionCache->graphBytes != graphBytes
                || dictionaryConversionCache->bundleBytes != bundleBytes) {
            auto next = std::make_unique<DictionaryConversionContext>(graphBytes, bundleBytes);
            dictionaryConversionCache = std::move(next);
        }
        auto& context = *dictionaryConversionCache;
        auto& message = reusableMessage(type);
        message.Clear();
        parseIntoMessage(env, in, inputBytes, message, context.deserializer);
        if (env->ExceptionCheck()) return nullptr;
        if (in == Protocol::Proto && out == Protocol::Proto) {
            return makeByteArray(env, inputBytes);
        }
        if (out != Protocol::Proto && !requireRepresentableFields(env, message,
                in == Protocol::Proto ? std::string_view(inputBytes) : std::string_view{},
                out == Protocol::Json)) return nullptr;
        const auto result = serialiseMessage(env, out, message, &context.serializer);
        if (env->ExceptionCheck()) return nullptr;
        return makeByteArray(env, result);
    } catch (const std::exception& ex) {
        throwIllegalState(env, ex.what());
        return nullptr;
    }
} catch (...) {
    translateOpenZLException(env, "convertWithBundle");
    return nullptr;
}

extern "C" JNIEXPORT jbyteArray JNICALL Java_io_github_hybledav_OpenZLProtobuf_convertNative(
        JNIEnv* env,
        jclass,
        jbyteArray payload,
        jint inputProtocol,
        jint outputProtocol,
        jbyteArray compressorBytes,
        jstring messageType) try
{
    if (payload == nullptr) {
        throwNew(env, JniRefs().nullPointerException, "payload");
        return nullptr;
    }

    Protocol inProto = parseProtocol(env, inputProtocol);
    if (env->ExceptionCheck()) {
        return nullptr;
    }
    Protocol outProto = parseProtocol(env, outputProtocol);
    if (env->ExceptionCheck()) {
        return nullptr;
    }

    std::string typeName = requireMessageType(env, messageType);
    if (env->ExceptionCheck()) {
        return nullptr;
    }

    try {
        // Conversion can train graphs and allocate Java results; unpin before it runs.
        const std::string input = copyArray(env, payload);
        if (env->ExceptionCheck()) return nullptr;
        return convertPayload(env, inProto, outProto, input.data(), input.size(), compressorBytes, typeName);
    } catch (const std::exception& ex) {
        throwIllegalState(env, ex.what());
        return nullptr;
    }
} catch (...) {
    translateOpenZLException(env, "convert");
    return nullptr;
}

extern "C" JNIEXPORT void JNICALL Java_io_github_hybledav_OpenZLProtobuf_configureTrainingNative(
        JNIEnv* env,
        jclass,
        jstring messageType,
        jint minSamples) try
{
    if (minSamples < 0 || static_cast<size_t>(minSamples) > kMaxTrainingSamples) {
        throwIllegalArgument(env, "Automatic protobuf training supports 0.."
                + std::to_string(kMaxTrainingSamples) + " samples");
        return;
    }
    std::string typeName = requireMessageType(env, messageType);
    if (env->ExceptionCheck()) return;
    auto& state = CompressorTrainingRegistry::instance().state(typeName);
    std::lock_guard<std::mutex> lock(state.mutex);
    if (state.minSamples == static_cast<size_t>(minSamples)) return;
    state.minSamples = static_cast<size_t>(minSamples);
    ++state.configurationRevision;
    if (minSamples == 0) {
        state.samples.clear();
        std::string{}.swap(state.serialized);
        state.trainingComplete = false;
        ++state.generation;
        return;
    }
    const size_t maxSampleBytes = kMaxTrainingCorpusBytes / state.minSamples;
    state.samples.erase(std::remove_if(state.samples.begin(), state.samples.end(), [maxSampleBytes](const auto& sample) {
        return sample.size() > maxSampleBytes;
    }), state.samples.end());
} catch (...) {
    translateOpenZLException(env, "configureTraining");
}

extern "C" JNIEXPORT jlongArray JNICALL Java_io_github_hybledav_OpenZLProtobuf_automaticTrainingStatusNative(
        JNIEnv* env, jclass, jstring messageType) try
{
    const auto typeName = requireMessageType(env, messageType);
    if (env->ExceptionCheck()) return nullptr;
    auto& state = CompressorTrainingRegistry::instance().state(typeName);
    jlong values[11];
    {
        std::lock_guard<std::mutex> lock(state.mutex);
        values[0] = static_cast<jlong>(state.minSamples);
        values[1] = static_cast<jlong>(state.samples.size());
        values[2] = static_cast<jlong>(CompressorTrainingRegistry::corpusSize(state.samples));
        values[3] = static_cast<jlong>(state.inFlightSamples);
        values[4] = static_cast<jlong>(state.inFlightBytes);
        values[5] = state.trainingComplete;
        values[6] = static_cast<jlong>(state.trainingAttempts);
        values[7] = static_cast<jlong>(state.trainingFailures);
        values[8] = static_cast<jlong>(state.discardedAttempts);
        values[9] = static_cast<jlong>(state.applicationFailures);
        values[10] = static_cast<jlong>(state.lastFailure);
    }
    auto result = env->NewLongArray(11);
    if (result == nullptr) return nullptr;
    env->SetLongArrayRegion(result, 0, 11, values);
    return env->ExceptionCheck() ? nullptr : result;
} catch (...) {
    translateOpenZLException(env, "automaticTrainingStatus");
    return nullptr;
}

extern "C" JNIEXPORT jbyteArray JNICALL Java_io_github_hybledav_OpenZLProtobuf_convertDirectNative(
        JNIEnv* env,
        jclass,
        jobject payloadBuffer,
        jint length,
        jint inputProtocol,
        jint outputProtocol,
        jbyteArray compressorBytes,
        jstring messageType) try
{
    if (!ensureDirectRange(env, payloadBuffer, 0, length, "payload")) {
        return nullptr;
    }
    void* directAddress = env->GetDirectBufferAddress(payloadBuffer);
    const char* payloadPtr = static_cast<const char*>(directAddress);

    Protocol inProto = parseProtocol(env, inputProtocol);
    if (env->ExceptionCheck()) {
        return nullptr;
    }
    Protocol outProto = parseProtocol(env, outputProtocol);
    if (env->ExceptionCheck()) {
        return nullptr;
    }

    if (inProto != Protocol::Proto) {
        throwIllegalArgument(env, "Direct conversion currently supports PROTO input only");
        return nullptr;
    }

    std::string typeName = requireMessageType(env, messageType);
    if (env->ExceptionCheck()) {
        return nullptr;
    }

    try {
        openzl::protobuf::ProtoSerializer* serializerPtr = nullptr;
        SerializerCacheEntry* serializerEntry = nullptr;
        std::shared_ptr<openzl::protobuf::ProtoSerializer> explicitSerializer;
        if (compressorBytes != nullptr) {
            explicitSerializer = serializerForExplicitCompressor(env, typeName, compressorBytes);
            serializerPtr = explicitSerializer.get();
            if (env->ExceptionCheck() || serializerPtr == nullptr) {
                return nullptr;
            }
        } else if (outProto == Protocol::Zl) {
            serializerEntry = &serializerEntryForType(typeName);
            serializerPtr = &serializerEntry->getSerializer();
        }

        google::protobuf::Message& message = reusableMessage(typeName);
        message.Clear();
        if (!message.ParseFromArray(payloadPtr, static_cast<int>(length))) {
            throwIllegalArgument(env, "Failed to parse protobuf payload");
            return nullptr;
        }

        if (outProto == Protocol::Proto) {
            return copyByteArrayToJava(env, payloadPtr, static_cast<size_t>(length));
        }
        if (!requireRepresentableFields(env, message, std::string_view(payloadPtr, length),
                outProto == Protocol::Json)) {
            return nullptr;
        }
        if (serializerEntry != nullptr && outProto == Protocol::Zl) {
            maybeAugmentTraining(
                    typeName,
                    inProto,
                    payloadPtr,
                    static_cast<size_t>(length),
                    *serializerEntry);
            serializerPtr = &serializerEntry->getSerializer();
        }

        std::string result = serialiseMessage(env, outProto, message, serializerPtr);
        if (env->ExceptionCheck()) {
            return nullptr;
        }
        return makeByteArray(env, result);
    } catch (const std::exception& ex) {
        throwIllegalState(env, ex.what());
        return nullptr;
    }
} catch (...) {
    translateOpenZLException(env, "convertDirect");
    return nullptr;
}

extern "C" JNIEXPORT jlongArray JNICALL Java_io_github_hybledav_OpenZLProtobuf_directIntoProfileNative(
        JNIEnv* env,
        jclass) try
{
    auto& counters = directIntoPerfCounters();
    jlong values[5] = {
            directIntoPerfEnabled() ? 1 : 0,
            static_cast<jlong>(counters.parseNs.load(std::memory_order_relaxed)),
            static_cast<jlong>(counters.serializeNs.load(std::memory_order_relaxed)),
            static_cast<jlong>(counters.writeNs.load(std::memory_order_relaxed)),
            static_cast<jlong>(counters.calls.load(std::memory_order_relaxed))};
    jlongArray out = env->NewLongArray(5);
    if (out == nullptr) {
        throwNew(env, JniRefs().outOfMemoryError, "Unable to allocate direct-into profile snapshot");
        return nullptr;
    }
    env->SetLongArrayRegion(out, 0, 5, values);
    return out;
} catch (...) {
    translateOpenZLException(env, "directIntoProfile");
    return nullptr;
}

extern "C" JNIEXPORT jlongArray JNICALL Java_io_github_hybledav_OpenZLProtobuf_structuredProfileNative(
        JNIEnv* env,
        jclass) try
{
    auto& counters = structuredPerfCounters();
    jlong values[6] = {
            structuredPerfEnabled() ? 1 : 0,
            static_cast<jlong>(counters.pinNs.load(std::memory_order_relaxed)),
            static_cast<jlong>(counters.buildNs.load(std::memory_order_relaxed)),
            static_cast<jlong>(counters.compressNs.load(std::memory_order_relaxed)),
            static_cast<jlong>(counters.outNs.load(std::memory_order_relaxed)),
            static_cast<jlong>(counters.calls.load(std::memory_order_relaxed))};
    jlongArray out = env->NewLongArray(6);
    if (out == nullptr) {
        throwNew(env, JniRefs().outOfMemoryError, "Unable to allocate structured profile snapshot");
        return nullptr;
    }
    env->SetLongArrayRegion(out, 0, 6, values);
    return out;
} catch (...) {
    translateOpenZLException(env, "structuredProfile");
    return nullptr;
}

extern "C" JNIEXPORT jbyteArray JNICALL Java_io_github_hybledav_OpenZLStructuredProtobuf_compressStructuredNative(
        JNIEnv* env,
        jclass,
        jobject structuredInputs,
        jbyteArray compressorBytes,
        jstring messageType) try
{
    if (structuredInputs == nullptr) {
        throwNew(env, JniRefs().nullPointerException, "inputs");
        return nullptr;
    }

    std::string typeName = requireMessageType(env, messageType);
    if (env->ExceptionCheck()) {
        return nullptr;
    }

    if (!DescriptorRegistry::instance().hasStructuredType(typeName)) {
        throwIllegalArgument(env, "Unknown protobuf message type: " + typeName);
        return nullptr;
    }

    return compressStructuredPayload(env, structuredInputs, compressorBytes, typeName);
} catch (...) {
    translateOpenZLException(env, "compressStructured");
    return nullptr;
}

extern "C" JNIEXPORT jint JNICALL Java_io_github_hybledav_OpenZLStructuredProtobuf_compressStructuredIntoNative(
        JNIEnv* env,
        jclass,
        jobject structuredInputs,
        jbyteArray compressorBytes,
        jstring messageType,
        jobject outputBuffer,
        jint outputPosition,
        jint outputLength) try
{
    if (structuredInputs == nullptr) {
        throwNew(env, JniRefs().nullPointerException, "inputs");
        return 0;
    }
    if (outputBuffer == nullptr) {
        throwNew(env, JniRefs().nullPointerException, "output");
        return 0;
    }
    if (outputPosition < 0 || outputLength < 0) {
        throwIllegalArgument(env, "output position/length must be non-negative");
        return 0;
    }

    std::string typeName = requireMessageType(env, messageType);
    if (env->ExceptionCheck()) {
        return 0;
    }

    if (!DescriptorRegistry::instance().hasStructuredType(typeName)) {
        throwIllegalArgument(env, "Unknown protobuf message type: " + typeName);
        return 0;
    }

    StructuredPinnedBuffers buffers;
    try {
        const auto pinStart = std::chrono::steady_clock::now();
        if (!pinStructuredBuffers(env, structuredInputs, buffers)) {
            releaseStructuredPinnedBuffers(env, buffers);
            return 0;
        }
        const auto pinEnd = std::chrono::steady_clock::now();
        const auto buildStart = std::chrono::steady_clock::now();
        auto inputs = openzl::protobuf::makeStructuredProtoInputs(buffers.streams);
        const auto buildEnd = std::chrono::steady_clock::now();

        std::string result;
        const auto compressStart = std::chrono::steady_clock::now();
        if (compressorBytes != nullptr) {
            std::string serialized = copyArray(env, compressorBytes);
            if (env->ExceptionCheck()) {
                releaseStructuredPinnedBuffers(env, buffers);
                return 0;
            }
            result = explicitStructuredCompressor(typeName, std::move(serialized))->compress(inputs);
        } else {
            result = defaultStructuredCompressor(typeName).compress(inputs);
        }
        const auto compressEnd = std::chrono::steady_clock::now();

        releaseStructuredPinnedBuffers(env, buffers);

        const auto outStart = std::chrono::steady_clock::now();
        jint written = writeDirectBuffer(env, outputBuffer, outputPosition, outputLength, result);
        const auto outEnd = std::chrono::steady_clock::now();
        if (!env->ExceptionCheck() && written >= 0) {
            recordStructuredPerf(
                    static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(pinEnd - pinStart).count()),
                    static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(buildEnd - buildStart).count()),
                    static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(compressEnd - compressStart).count()),
                    static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(outEnd - outStart).count()));
        }
        return written;
    } catch (const std::exception& ex) {
        releaseStructuredPinnedBuffers(env, buffers);
        throwIllegalState(env, ex.what());
        return 0;
    }
} catch (...) {
    translateOpenZLException(env, "compressStructuredInto");
    return 0;
}

extern "C" JNIEXPORT jbyteArray JNICALL Java_io_github_hybledav_OpenZLStructuredProtobuf_decompressStructuredNative(
        JNIEnv* env,
        jclass,
        jbyteArray payload,
        jstring messageType) try
{
    if (payload == nullptr) {
        throwNew(env, JniRefs().nullPointerException, "payload");
        return nullptr;
    }

    std::string typeName = requireMessageType(env, messageType);
    if (env->ExceptionCheck()) {
        return nullptr;
    }

    if (!DescriptorRegistry::instance().hasStructuredType(typeName)) {
        throwIllegalArgument(env, "Unknown protobuf message type: " + typeName);
        return nullptr;
    }

    return decompressStructuredPayload(env, payload, typeName);
} catch (...) {
    translateOpenZLException(env, "decompressStructured");
    return nullptr;
}

extern "C" JNIEXPORT jbyteArray JNICALL Java_io_github_hybledav_OpenZLStructuredProtobuf_decompressBoundedNative(
        JNIEnv* env, jclass, jbyteArray payload, jstring messageType, jint maxWireBytes, jlong maxReconstructionBytes) try
{
    auto typeName = requireMessageType(env, messageType);
    if (env->ExceptionCheck()) return nullptr;
    if (!DescriptorRegistry::instance().hasStructuredType(typeName)) {
        throwIllegalArgument(env, "Unknown protobuf message type: " + typeName);
        return nullptr;
    }
    return decompressStructuredPayload(env, payload, typeName, static_cast<size_t>(maxWireBytes),
            static_cast<size_t>(maxReconstructionBytes));
} catch (...) {
    translateOpenZLException(env, "decompressBounded");
    return nullptr;
}

namespace {
jbyteArray reconstructStructuredPayload(JNIEnv* env, jlong address, jstring messageType, size_t maxWireBytes,
        std::optional<size_t> maxReconstructionBytes = std::nullopt)
{
    auto typeName = requireMessageType(env, messageType);
    if (env->ExceptionCheck()) return nullptr;
    if (!DescriptorRegistry::instance().hasStructuredType(typeName)) {
        throwIllegalArgument(env, "Unknown protobuf message type: " + typeName);
        return nullptr;
    }
    try {
        const auto* frame = reinterpret_cast<const openzl::jni::TypedFrame*>(address);
        auto& message = reusableMessage(typeName);
        std::string proto;
        openzl::protobuf::reconstructStructuredProtoTo(frame->outputs, message, proto, maxWireBytes,
                maxReconstructionBytes);
        return makeByteArray(env, proto);
    } catch (const openzl::protobuf::jni::ProtobufLayoutMismatch& ex) {
        throwLayoutMismatch(env, ex.what());
        return nullptr;
    } catch (const std::exception& ex) {
        throwIllegalState(env, ex.what());
        return nullptr;
    }
}
} // namespace

extern "C" JNIEXPORT jbyteArray JNICALL Java_io_github_hybledav_OpenZLStructuredProtobuf_reconstructStructuredNative(
        JNIEnv* env, jclass, jlong address, jstring messageType) try
{
    return reconstructStructuredPayload(env, address, messageType, openzl::protobuf::jni::wire::kMaxWireBytes);
} catch (...) {
    translateOpenZLException(env, "reconstructStructured");
    return nullptr;
}

extern "C" JNIEXPORT jbyteArray JNICALL Java_io_github_hybledav_OpenZLStructuredProtobuf_reconstructBoundedNative(
        JNIEnv* env, jclass, jlong address, jstring messageType, jint maxWireBytes, jlong maxReconstructionBytes) try
{
    return reconstructStructuredPayload(env, address, messageType, static_cast<size_t>(maxWireBytes),
            static_cast<size_t>(maxReconstructionBytes));
} catch (...) {
    translateOpenZLException(env, "reconstructBounded");
    return nullptr;
}

extern "C" JNIEXPORT jbyteArray JNICALL Java_io_github_hybledav_OpenZLStructuredProtobuf_decompressStructuredToArrayNative(
        JNIEnv* env,
        jclass,
        jbyteArray payload,
        jint payloadLength,
        jstring messageType,
        jbyteArray output,
        jintArray length) try
{
    const auto typeName = requireMessageType(env, messageType);
    if (env->ExceptionCheck()) {
        return nullptr;
    }
    if (!DescriptorRegistry::instance().hasStructuredType(typeName)) {
        throwIllegalArgument(env, "Unknown protobuf message type: " + typeName);
        return nullptr;
    }
    try {
        std::string compressed(static_cast<size_t>(payloadLength), '\0');
        env->GetByteArrayRegion(payload, 0, payloadLength, reinterpret_cast<jbyte*>(compressed.data()));
        if (env->ExceptionCheck()) {
            return nullptr;
        }
        auto& message = reusableMessage(typeName);
        constexpr size_t maxRetainedBytes = 32 * 1024;
        thread_local std::string proto;
        try {
            openzl::protobuf::decompressStructuredProtoTo(compressed, message, proto);
        } catch (...) {
            if (proto.capacity() > maxRetainedBytes) {
                std::string{}.swap(proto);
            }
            throw;
        }

        // Move large storage out of the thread-local workspace before copying to Java.
        std::string temporary;
        if (proto.capacity() > maxRetainedBytes) {
            temporary.swap(proto);
        }
        const auto& result = temporary.empty() ? proto : temporary;
        if (result.size() > static_cast<size_t>(std::numeric_limits<jint>::max())) {
            throwIllegalState(env, "Decoded protobuf exceeds Java array limit");
            return nullptr;
        }
        jint size = static_cast<jint>(result.size());
        jbyteArray bytes = output;
        if (size > env->GetArrayLength(output)) {
            bytes = makeByteArray(env, result);
        } else if (size > 0) {
            env->SetByteArrayRegion(output, 0, size, reinterpret_cast<const jbyte*>(result.data()));
        }
        if (env->ExceptionCheck()) {
            return nullptr;
        }
        env->SetIntArrayRegion(length, 0, 1, &size);
        return bytes;
    } catch (const openzl::protobuf::jni::ProtobufLayoutMismatch& ex) {
        throwLayoutMismatch(env, ex.what());
        return nullptr;
    } catch (const std::exception& ex) {
        throwIllegalState(env, ex.what());
        return nullptr;
    }
} catch (...) {
    translateOpenZLException(env, "decompressStructuredToArray");
    return nullptr;
}

static jobjectArray trainStructured(
        JNIEnv* env,
        jobjectArray samples,
        const openzl::protobuf::StructuredProtoTrainingOptions& options,
        jstring messageType)
{
    if (samples == nullptr) {
        throwNew(env, JniRefs().nullPointerException, "samples");
        return nullptr;
    }

    jsize count = env->GetArrayLength(samples);
    if (count == 0) {
        throwIllegalArgument(env, "samples must not be empty");
        return nullptr;
    }

    std::string typeName = requireMessageType(env, messageType);
    if (env->ExceptionCheck()) {
        return nullptr;
    }
    if (!DescriptorRegistry::instance().hasStructuredType(typeName)) {
        throwIllegalArgument(env, "Unknown protobuf message type: " + typeName);
        return nullptr;
    }

    try {
        if (options.formatVersion != 0
            && (options.formatVersion < ZL_MIN_FORMAT_VERSION || options.formatVersion > ZL_MAX_FORMAT_VERSION)) {
            throwIllegalArgument(env, "Unsupported structured protobuf frame format: "
                    + std::to_string(options.formatVersion));
            return nullptr;
        }

        auto readSample = [env, samples](size_t idx) {
            auto sample = static_cast<jbyteArray>(
                    env->GetObjectArrayElement(samples, static_cast<jsize>(idx)));
            if (sample == nullptr) {
                if (!env->ExceptionCheck()) {
                    throwNew(env, JniRefs().nullPointerException, "samples element");
                }
                throw std::runtime_error("Failed to read structured protobuf sample");
            }
            auto payload = copyArray(env, sample);
            env->DeleteLocalRef(sample);
            if (env->ExceptionCheck()) {
                throw std::runtime_error("Failed to read structured protobuf sample");
            }
            return payload;
        };
        auto trained = openzl::protobuf::trainStructuredProto(
                *DescriptorRegistry::instance().descriptor(typeName),
                static_cast<size_t>(count),
                readSample,
                options);

        jclass byteArrClass = env->FindClass("[B");
        if (!byteArrClass) {
            return nullptr;
        }
        jobjectArray out = env->NewObjectArray(static_cast<jsize>(trained.size()), byteArrClass, nullptr);
        if (out == nullptr) {
            return nullptr;
        }
        for (size_t i = 0; i < trained.size(); ++i) {
            const auto& serialized = trained[i];
            jbyteArray elem = env->NewByteArray(static_cast<jsize>(serialized.size()));
            if (elem == nullptr) {
                return nullptr;
            }
            if (!serialized.empty()) {
                env->SetByteArrayRegion(
                        elem,
                        0,
                        static_cast<jsize>(serialized.size()),
                        reinterpret_cast<const jbyte*>(serialized.data()));
            }
            env->SetObjectArrayElement(out, static_cast<jsize>(i), elem);
            env->DeleteLocalRef(elem);
        }
        return out;
    } catch (const openzl::training::FormatVersionUnsupportedError& ex) {
        if (!env->ExceptionCheck()) {
            throwIllegalArgument(env, ex.what());
        }
        return nullptr;
    } catch (const std::exception& ex) {
        if (!env->ExceptionCheck()) {
            throwIllegalState(env, ex.what());
        }
        return nullptr;
    }
}

extern "C" JNIEXPORT jobjectArray JNICALL Java_io_github_hybledav_OpenZLStructuredProtobuf_trainStructuredNative(
        JNIEnv* env,
        jclass,
        jobjectArray samples,
        jint maxTimeSecs,
        jint threads,
        jint numSamples,
        jboolean pareto,
        jstring messageType) try
{
    return trainStructured(env, samples, {maxTimeSecs, threads, numSamples, pareto != JNI_FALSE}, messageType);
} catch (...) {
    translateOpenZLException(env, "trainStructured");
    return nullptr;
}

extern "C" JNIEXPORT jobjectArray JNICALL Java_io_github_hybledav_OpenZLStructuredProtobuf_trainStructuredWithOptionsNative(
        JNIEnv* env,
        jclass,
        jobjectArray samples,
        jint maxTimeSecs,
        jint threads,
        jint numSamples,
        jboolean pareto,
        jint maxNumCandidates,
        jint formatVersion,
        jstring messageType) try
{
    return trainStructured(env, samples,
            {maxTimeSecs, threads, numSamples, pareto != JNI_FALSE, maxNumCandidates, formatVersion}, messageType);
} catch (...) {
    translateOpenZLException(env, "trainStructuredWithOptions");
    return nullptr;
}

extern "C" JNIEXPORT jbyteArray JNICALL Java_io_github_hybledav_OpenZLStructuredProtobuf_compressStructuredSampleNative(
        JNIEnv* env,
        jclass,
        jbyteArray sample,
        jbyteArray compressorBytes,
        jstring messageType) try
{
    if (sample == nullptr) {
        throwNew(env, JniRefs().nullPointerException, "sample");
        return nullptr;
    }

    std::string typeName = requireMessageType(env, messageType);
    if (env->ExceptionCheck()) {
        return nullptr;
    }
    if (!DescriptorRegistry::instance().hasStructuredType(typeName)) {
        throwIllegalArgument(env, "Unknown protobuf message type: " + typeName);
        return nullptr;
    }

    try {
        std::string payload = copyArray(env, sample);
        if (env->ExceptionCheck()) {
            return nullptr;
        }
        std::string result;
        if (compressorBytes != nullptr) {
            std::string serialized = copyArray(env, compressorBytes);
            if (env->ExceptionCheck()) {
                return nullptr;
            }
            result = explicitStructuredCompressor(typeName, std::move(serialized))->compressSample(payload);
        } else {
            result = defaultStructuredCompressor(typeName).compressSample(payload);
        }
        return makeByteArray(env, result);
    } catch (const std::exception& ex) {
        throwIllegalState(env, ex.what());
        return nullptr;
    }
} catch (...) {
    translateOpenZLException(env, "compressStructuredSample");
    return nullptr;
}

extern "C" JNIEXPORT jlongArray JNICALL Java_io_github_hybledav_OpenZLNativeValidation_evaluateNative(
        JNIEnv* env, jclass, jobjectArray samples, jintArray wireSizes, jobjectArray graphArray,
        jint incumbent, jboolean disjoint, jstring messageType, jint maxWireBytes, jlong maxWorkingBytes,
        jint maxPackedBytes) try {
    namespace eval = openzl::protobuf::validation;
    constexpr size_t kSnapshotCap = eval::kMaxSnapshotBytes;
    constexpr size_t kGraphCap = eval::kMaxGraphBytes;
    if (!samples || !wireSizes || !graphArray || maxWireBytes < 0 || maxWorkingBytes < 0 ||
        maxPackedBytes < 4 || maxPackedBytes > maxWorkingBytes ||
        static_cast<uint64_t>(maxWorkingBytes) > std::numeric_limits<size_t>::max()) {
        throwIllegalArgument(env, "Invalid native validation input/budget");
        return nullptr;
    }
    const jsize n = env->GetArrayLength(samples), g = env->GetArrayLength(graphArray);
    eval::Plan plan{n, g, incumbent, disjoint != JNI_FALSE};
    int passes = 0;
    const auto allowed = eval::planStatus(plan, passes);
    const auto send = [env](const std::vector<int64_t>& values) -> jlongArray {
        static_assert(sizeof(jlong) == sizeof(int64_t), "validation result width");
        if (values.size() > size_t(std::numeric_limits<jsize>::max())) {
            throwIllegalState(env, "Native validation result extent");
            return nullptr;
        }
        auto array = env->NewLongArray(static_cast<jsize>(values.size()));
        if (!array || env->ExceptionCheck()) return nullptr;
        // Exact C++ int64_t and jlong can be different typedefs. Copy typed
        // values rather than relying on pointer aliasing.
        std::vector<jlong> copy(values.begin(), values.end());
        env->SetLongArrayRegion(array, 0, static_cast<jsize>(copy.size()), copy.data());
        return env->ExceptionCheck() ? nullptr : array;
    };
    if (allowed != eval::Status::Valid) {
        eval::Batch decline;
        decline.status = allowed;
        decline.samples = n;
        decline.passes = passes;
        return send(eval::flatten(decline));
    }
#if !defined(__linux__)
    eval::Batch unsupported;
    unsupported.status = eval::Status::UnsupportedPlatform;
    unsupported.samples = n;
    return send(eval::flatten(unsupported));
#else
    if (env->GetArrayLength(wireSizes) != n) {
        throwIllegalArgument(env, "Native validation wire arity");
        return nullptr;
    }

    std::string type = requireMessageType(env, messageType);
    if (env->ExceptionCheck()) return nullptr;
    if (!DescriptorRegistry::instance().hasStructuredType(type)) {
        throwIllegalArgument(env, "Unknown structured protobuf validation type");
        return nullptr;
    }
    std::vector<jint> sizes(static_cast<size_t>(n));
    env->GetIntArrayRegion(wireSizes, 0, n, sizes.data());
    if (env->ExceptionCheck()) return nullptr;
    std::vector<size_t> wire;
    wire.reserve(static_cast<size_t>(n));
    size_t wireTotal = 0;
    for (auto size : sizes) {
        if (size < 0 || size > maxWireBytes || size_t(size) > kSnapshotCap - wireTotal) {
            throwIllegalArgument(env, "Native validation wire budget");
            return nullptr;
        }
        wireTotal += size_t(size);
        wire.push_back(size_t(size));
    }
    std::vector<std::string> owned;
    owned.reserve(static_cast<size_t>(n));
    size_t total = 0;
    for (jsize i = 0; i < n; i++) {
        auto input = static_cast<jbyteArray>(env->GetObjectArrayElement(samples, i));
        if (!input) {
            if (!env->ExceptionCheck()) throwIllegalArgument(env, "Missing validation sample");
            return nullptr;
        }
        auto len = env->GetArrayLength(input);
        if (len < 16 || size_t(len) > kSnapshotCap - total) {
            env->DeleteLocalRef(input);
            throwIllegalArgument(env, "Native validation sample budget");
            return nullptr;
        }
        total += size_t(len);
        owned.push_back(copyArray(env, input));
        env->DeleteLocalRef(input);
        if (env->ExceptionCheck()) return nullptr;
    }
    std::vector<std::optional<std::string>> graphs;
    graphs.reserve(static_cast<size_t>(g));
    if (eval::planStatus(plan, passes, total) != eval::Status::Valid) {
        eval::Batch decline;
        decline.status = eval::Status::BudgetExceeded;
        decline.samples = n;
        return send(eval::flatten(decline));
    }
    total = 0;
    for (jsize i = 0; i < g; i++) {
        auto input = static_cast<jbyteArray>(env->GetObjectArrayElement(graphArray, i));
        if (env->ExceptionCheck()) return nullptr;
        if (!input) {
            if (i != 0) {
                throwIllegalArgument(env, "Missing validation graph");
                return nullptr;
            }
            graphs.emplace_back(std::nullopt);
            continue;
        }
        auto len = env->GetArrayLength(input);
        if (i == 0 || len <= 0 || size_t(len) > kGraphCap - total) {
            env->DeleteLocalRef(input);
            throwIllegalArgument(env, "Native validation graph budget");
            return nullptr;
        }
        total += size_t(len);
        graphs.emplace_back(copyArray(env, input));
        env->DeleteLocalRef(input);
        if (env->ExceptionCheck()) return nullptr;
    }
    // All byte data is now owned by this native call. No input arrays are pinned.
    // The following function never calls Java; clocks cover only native codec work.
    auto& prototype = reusableMessage(type);
    auto result = openzl::protobuf::evaluateStructuredNativeValidation(
            prototype, std::move(owned), wire, graphs, plan, size_t(maxWireBytes), size_t(maxWorkingBytes),
            size_t(maxPackedBytes));
    return send(result);
#endif
} catch (...) {
    translateOpenZLException(env, "evaluateStructuredNativeValidation");
    return nullptr;
}

// Keep the existing field-stream entry points for binary compatibility.
extern "C" JNIEXPORT jbyteArray JNICALL Java_io_github_hybledav_OpenZLStructuredProtoBridge_compressStructuredNative(
        JNIEnv* env,
        jclass clazz,
        jobject structuredInputs,
        jbyteArray compressorBytes,
        jstring messageType)
{
    return Java_io_github_hybledav_OpenZLStructuredProtobuf_compressStructuredNative(env, clazz, structuredInputs, compressorBytes, messageType);
}

extern "C" JNIEXPORT jint JNICALL Java_io_github_hybledav_OpenZLStructuredProtoBridge_compressStructuredIntoNative(
        JNIEnv* env,
        jclass clazz,
        jobject structuredInputs,
        jbyteArray compressorBytes,
        jstring messageType,
        jobject outputBuffer,
        jint outputPosition,
        jint outputLength)
{
    return Java_io_github_hybledav_OpenZLStructuredProtobuf_compressStructuredIntoNative(env, clazz, structuredInputs, compressorBytes, messageType, outputBuffer, outputPosition, outputLength);
}

extern "C" JNIEXPORT jbyteArray JNICALL Java_io_github_hybledav_OpenZLStructuredProtoBridge_decompressStructuredNative(
        JNIEnv* env,
        jclass clazz,
        jbyteArray payload,
        jstring messageType)
{
    return Java_io_github_hybledav_OpenZLStructuredProtobuf_decompressStructuredNative(env, clazz, payload, messageType);
}

extern "C" JNIEXPORT jobjectArray JNICALL Java_io_github_hybledav_OpenZLStructuredProtoBridge_trainStructuredNative(
        JNIEnv* env,
        jclass clazz,
        jobjectArray samples,
        jint maxTimeSecs,
        jint threads,
        jint numSamples,
        jboolean pareto,
        jstring messageType)
{
    return Java_io_github_hybledav_OpenZLStructuredProtobuf_trainStructuredNative(env, clazz, samples, maxTimeSecs, threads, numSamples, pareto, messageType);
}

extern "C" JNIEXPORT jbyteArray JNICALL Java_io_github_hybledav_OpenZLStructuredProtoBridge_compressStructuredSampleNative(
        JNIEnv* env,
        jclass clazz,
        jbyteArray sample,
        jbyteArray compressorBytes,
        jstring messageType)
{
    return Java_io_github_hybledav_OpenZLStructuredProtobuf_compressStructuredSampleNative(env, clazz, sample, compressorBytes, messageType);
}

extern "C" JNIEXPORT jint JNICALL Java_io_github_hybledav_OpenZLProtobuf_convertDirectIntoNative(
        JNIEnv* env,
        jclass,
        jobject payloadBuffer,
        jint length,
        jint inputProtocol,
        jint outputProtocol,
        jbyteArray compressorBytes,
        jstring messageType,
        jobject outputBuffer,
        jint outputPosition,
        jint outputLength) try
{
    if (!ensureDirectRange(env, payloadBuffer, 0, length, "payload")
            || !ensureDirectRange(env, outputBuffer, outputPosition, outputLength, "output")) {
        return 0;
    }
    void* directAddress = env->GetDirectBufferAddress(payloadBuffer);
    const char* payloadPtr = static_cast<const char*>(directAddress);

    Protocol inProto = parseProtocol(env, inputProtocol);
    if (env->ExceptionCheck()) {
        return 0;
    }
    Protocol outProto = parseProtocol(env, outputProtocol);
    if (env->ExceptionCheck()) {
        return 0;
    }

    if (inProto != Protocol::Proto) {
        throwIllegalArgument(env, "Direct conversion currently supports PROTO input only");
        return 0;
    }

    std::string typeName = requireMessageType(env, messageType);
    if (env->ExceptionCheck()) {
        return 0;
    }

    try {
        openzl::protobuf::ProtoSerializer* serializerPtr = nullptr;
        SerializerCacheEntry* serializerEntry = nullptr;
        std::shared_ptr<openzl::protobuf::ProtoSerializer> explicitSerializer;
        if (compressorBytes != nullptr) {
            explicitSerializer = serializerForExplicitCompressor(env, typeName, compressorBytes);
            serializerPtr = explicitSerializer.get();
            if (env->ExceptionCheck() || serializerPtr == nullptr) {
                return 0;
            }
        } else if (outProto == Protocol::Zl) {
            serializerEntry = &serializerEntryForType(typeName);
            serializerPtr = &serializerEntry->getSerializer();
        }

        google::protobuf::Message& message = reusableMessage(typeName);
        message.Clear();
        auto parseStart = std::chrono::steady_clock::now();
        if (!message.ParseFromArray(payloadPtr, static_cast<int>(length))) {
            throwIllegalArgument(env, "Failed to parse protobuf payload");
            return 0;
        }
        uint64_t parseNs = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now() - parseStart)
                        .count());

        if (outProto != Protocol::Proto
                && !requireRepresentableFields(env, message, std::string_view(payloadPtr, length),
                outProto == Protocol::Json)) {
            return 0;
        }
        if (serializerEntry != nullptr && outProto == Protocol::Zl) {
            maybeAugmentTraining(
                    typeName,
                    inProto,
                    payloadPtr,
                    static_cast<size_t>(length),
                    *serializerEntry);
            serializerPtr = &serializerEntry->getSerializer();
        }

        auto serializeStart = std::chrono::steady_clock::now();
        // Copy via native storage first so overlapping input/output views are safe.
        std::string result = outProto == Protocol::Proto
                ? std::string(payloadPtr, static_cast<size_t>(length))
                : serialiseMessage(env, outProto, message, serializerPtr);
        if (env->ExceptionCheck()) {
            return 0;
        }
        uint64_t serializeNs = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now() - serializeStart)
                        .count());
        auto writeStart = std::chrono::steady_clock::now();
        jint written = writeDirectBuffer(env, outputBuffer, outputPosition, outputLength, result);
        if (!env->ExceptionCheck() && written > 0) {
            uint64_t writeNs = static_cast<uint64_t>(
                    std::chrono::duration_cast<std::chrono::nanoseconds>(
                            std::chrono::steady_clock::now() - writeStart)
                            .count());
            recordDirectIntoPerf(parseNs, serializeNs, writeNs);
        }
        return written;
    } catch (const std::exception& ex) {
        throwIllegalState(env, ex.what());
        return 0;
    }
} catch (...) {
    translateOpenZLException(env, "convertDirectInto");
    return 0;
}

extern "C" JNIEXPORT jbyteArray JNICALL Java_io_github_hybledav_OpenZLProtobuf_convertSliceNative(
        JNIEnv* env,
        jclass,
        jbyteArray payload,
        jint offset,
        jint length,
        jint inputProtocol,
        jint outputProtocol,
        jbyteArray compressorBytes,
        jstring messageType) try
{
    if (!checkArrayRange(env, payload, offset, length, "payload")) {
        return nullptr;
    }

    Protocol inProto = parseProtocol(env, inputProtocol);
    if (env->ExceptionCheck()) {
        return nullptr;
    }
    Protocol outProto = parseProtocol(env, outputProtocol);
    if (env->ExceptionCheck()) {
        return nullptr;
    }

    std::string typeName = requireMessageType(env, messageType);
    if (env->ExceptionCheck()) {
        return nullptr;
    }

    try {
        const auto input = copyArrayRange(env, payload, offset, length);
        if (env->ExceptionCheck()) {
            return nullptr;
        }
        return convertPayload(env,
                inProto,
                outProto,
                input.data(),
                input.size(),
                compressorBytes,
                typeName);
    } catch (const std::exception& ex) {
        throwIllegalState(env, ex.what());
        return nullptr;
    }
} catch (...) {
    translateOpenZLException(env, "convertSlice");
    return nullptr;
}

static jobjectArray trainProtobufImpl(
        JNIEnv* env,
        jobjectArray samples,
        jint inputProtocol,
        jint maxTimeSecs,
        jint threads,
        jint numSamples,
        jboolean pareto,
        jint maxNumCandidates,
        jint formatVersion,
        jstring messageType,
        bool dictionaryTraining,
        bool returnCandidates)
{
    if (samples == nullptr) {
        throwNew(env, JniRefs().nullPointerException, "samples");
        return nullptr;
    }

    jsize count = env->GetArrayLength(samples);
    if (count == 0) {
        throwIllegalArgument(env, "samples must not be empty");
        return nullptr;
    }

    Protocol inProto = parseProtocol(env, inputProtocol);
    if (env->ExceptionCheck()) {
        return nullptr;
    }

    std::string typeName = requireMessageType(env, messageType);
    if (env->ExceptionCheck()) {
        return nullptr;
    }

    try {
        openzl::protobuf::ProtoSerializer serializer;
        openzl::protobuf::ProtoDeserializer deserializer;
        std::vector<openzl::training::MultiInput> multiInputs;
        multiInputs.reserve(static_cast<size_t>(count));

        for (jsize idx = 0; idx < count; ++idx) {
            auto sample = static_cast<jbyteArray>(env->GetObjectArrayElement(samples, idx));
            if (sample == nullptr) {
                throwNew(env, JniRefs().nullPointerException, "samples element");
                return nullptr;
            }
            std::string payload = copyArray(env, sample);
            env->DeleteLocalRef(sample);
            if (env->ExceptionCheck()) return nullptr;

            google::protobuf::Message& message = reusableMessage(typeName);
            parseIntoMessage(env, inProto, payload, message, deserializer);
            if (env->ExceptionCheck()) {
                return nullptr;
            }

            if (!requireRepresentableFields(env, message,
                    inProto == Protocol::Proto ? std::string_view(payload) : std::string_view{})) {
                return nullptr;
            }
            auto trainingInputs = serializer.getTrainingInputs(message);
            openzl::training::MultiInput multi;
            for (auto& input : trainingInputs) {
                multi.add(std::move(input));
            }
            multiInputs.emplace_back(std::move(multi));
        }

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
        params.noAceSuccessors = dictionaryTraining;
        if (maxNumCandidates > 0) { // Upstream crowding-distance pruning needs six points (three objectives).
            // Prune safely there, then apply the requested public result limit below.
            params.maxNumCandidates = static_cast<size_t>(maxNumCandidates < 6 ? 6 : maxNumCandidates);
        }
        params.compressorGenFunc = [dictionaryTraining](
                openzl::poly::string_view serialized,
                openzl::poly::string_view dictBundle) {
            auto up = std::make_unique<openzl::Compressor>();
            try {
                ZL_GraphID gid = registerProtobufTrainingGraph(up->get(), dictionaryTraining);
                up->selectStartingGraph(gid);
            } catch (...) {
            }
            up->deserialize(serialized, dictBundle);
            return up;
        };

        openzl::Compressor dictionaryCompressor;
        if (dictionaryTraining) {
            dictionaryCompressor.selectStartingGraph(registerProtobufTrainingGraph(dictionaryCompressor.get(), true));
        }
        auto& compressor = dictionaryTraining ? dictionaryCompressor : *serializer.getCompressor();
        compressor.setParameter(openzl::CParam::FormatVersion,
                formatVersion == 0 ? ZL_getDefaultEncodingVersion() : formatVersion);
        auto trained = openzl::training::train(multiInputs, compressor, params);
        if (maxNumCandidates > 0 && trained.size() > static_cast<size_t>(maxNumCandidates)) {
            trained.resize(static_cast<size_t>(maxNumCandidates));
        }

        jclass elementClass = env->FindClass(returnCandidates ? "io/github/hybledav/TrainedCompressor" : "[B");
        if (!elementClass) return nullptr;
        jmethodID constructor = returnCandidates
                ? env->GetMethodID(elementClass, "<init>", "(Ljava/lang/String;[B[B)V") : nullptr;
        if (returnCandidates && !constructor) return nullptr;
        jstring profile = returnCandidates ? env->NewStringUTF("protobuf") : nullptr;
        if (returnCandidates && !profile) return nullptr;
        auto out = env->NewObjectArray(static_cast<jsize>(trained.size()), elementClass, nullptr);
        if (!out) return nullptr;
        for (size_t i = 0; i < trained.size(); ++i) {
            jbyteArray graph = makeByteArray(env, trained[i].serializedCompressor);
            if (!graph) return nullptr;
            if (returnCandidates) {
                jbyteArray bundle = makeByteArray(env, trained[i].dicts.empty()
                        ? std::string() : trained[i].packFatBundle());
                if (!bundle) return nullptr;
                jobject candidate = env->NewObject(elementClass, constructor, profile, graph, bundle);
                if (!candidate) return nullptr;
                env->SetObjectArrayElement(out, static_cast<jsize>(i), candidate);
                env->DeleteLocalRef(candidate);
                env->DeleteLocalRef(bundle);
            } else {
                env->SetObjectArrayElement(out, static_cast<jsize>(i), graph);
            }
            env->DeleteLocalRef(graph);
            if (env->ExceptionCheck()) return nullptr;
        }
        return out;
    } catch (const std::exception& ex) {
        throwIllegalState(env, ex.what());
        return nullptr;
    }
}

extern "C" JNIEXPORT jobjectArray JNICALL Java_io_github_hybledav_OpenZLProtobuf_trainNative(
        JNIEnv* env, jclass, jobjectArray samples, jint inputProtocol,
        jint maxTimeSecs, jint threads, jint numSamples, jboolean pareto,
        jint maxNumCandidates, jint formatVersion, jstring messageType) try
{
    return trainProtobufImpl(env, samples, inputProtocol, maxTimeSecs, threads,
            numSamples, pareto, maxNumCandidates, formatVersion, messageType, false, false);
} catch (...) {
    translateOpenZLException(env, "train");
    return nullptr;
}

extern "C" JNIEXPORT jobjectArray JNICALL Java_io_github_hybledav_OpenZLProtobuf_trainCandidatesNative(
        JNIEnv* env, jclass, jobjectArray samples, jint inputProtocol,
        jint maxTimeSecs, jint threads, jint numSamples, jboolean pareto,
        jint maxNumCandidates, jint formatVersion, jboolean dictionaryTraining, jstring messageType) try
{
    return trainProtobufImpl(env, samples, inputProtocol, maxTimeSecs, threads,
            numSamples, pareto, maxNumCandidates, formatVersion, messageType,
            dictionaryTraining != JNI_FALSE, true);
} catch (...) {
    translateOpenZLException(env, "trainCandidates");
    return nullptr;
}

extern "C" JNIEXPORT void JNICALL Java_io_github_hybledav_OpenZLProtobuf_registerSchemaNative(
        JNIEnv* env,
        jclass,
        jbyteArray descriptorBytes) try
{
    if (descriptorBytes == nullptr) {
        throwNew(env, JniRefs().nullPointerException, "descriptorBytes");
        return;
    }

    std::string buffer = copyArray(env, descriptorBytes);
    if (env->ExceptionCheck()) {
        return;
    }

    google::protobuf::FileDescriptorSet set;
    if (!set.ParseFromString(buffer)) {
        throwIllegalArgument(env, "Failed to parse descriptor set");
        return;
    }

    DescriptorRegistry::instance().registerDescriptorSet(set);
} catch (const std::invalid_argument& ex) {
    throwNew(env, JniRefs().illegalArgumentException, ex.what());
} catch (...) {
    translateOpenZLException(env, "registerSchema");
}

extern "C" JNIEXPORT jstring JNICALL Java_io_github_hybledav_OpenZLProtobuf_graphJsonNative(
        JNIEnv* env,
        jclass,
        jstring messageType) try
{
    std::string typeName = requireMessageType(env, messageType);
    if (env->ExceptionCheck()) {
        return nullptr;
    }
    try {
        SerializerCacheEntry& entry = serializerEntryForType(typeName);
        openzl::Compressor* compressor = entry.getSerializer().getCompressor();
        if (compressor == nullptr) {
            throwIllegalState(env, "No compressor available for graph export");
            return nullptr;
        }
        std::string json = compressor->serializeToJson();
        return env->NewStringUTF(json.c_str());
    } catch (const std::exception& ex) {
        throwIllegalState(env, ex.what());
        return nullptr;
    }
} catch (...) {
    translateOpenZLException(env, "graphJson");
    return nullptr;
}

extern "C" JNIEXPORT jstring JNICALL Java_io_github_hybledav_OpenZLProtobuf_graphJsonFromCompressorNative(
        JNIEnv* env,
        jclass,
        jbyteArray compressorBytes) try
{
    if (compressorBytes == nullptr) {
        throwNew(env, JniRefs().nullPointerException, "compressorBytes");
        return nullptr;
    }
    try {
        std::string serialized = copyArray(env, compressorBytes);
        if (env->ExceptionCheck()) {
            return nullptr;
        }
        openzl::Compressor trained;
        trained.deserialize(serialized);
        std::string json = trained.serializeToJson();
        return env->NewStringUTF(json.c_str());
    } catch (const std::exception& ex) {
        throwIllegalState(env, ex.what());
        return nullptr;
    }
} catch (...) {
    translateOpenZLException(env, "graphJsonFromCompressor");
    return nullptr;
}

namespace {
const char* graphTypeName(ZL_GraphType type)
{
    switch (type) {
    case ZL_GraphType_standard:
        return "standard";
    case ZL_GraphType_static:
        return "static";
    case ZL_GraphType_selector:
        return "selector";
    case ZL_GraphType_function:
        return "function";
    case ZL_GraphType_multiInput:
        return "multi_input";
    case ZL_GraphType_parameterized:
        return "parameterized";
    case ZL_GraphType_segmenter:
        return "segmenter";
    default:
        return "unknown";
    }
}

std::string graphNameOrId(const ZL_Compressor* compressor, ZL_GraphID graph)
{
    const char* name = ZL_Compressor_Graph_getName(compressor, graph);
    if (name != nullptr && name[0] != '\0') {
        return std::string(name);
    }
    return std::to_string(static_cast<uint64_t>(graph.gid));
}
} // namespace

extern "C" JNIEXPORT jstring JNICALL Java_io_github_hybledav_OpenZLProtobuf_graphDetailJsonNative(
        JNIEnv* env,
        jclass,
        jstring messageType) try
{
    std::string typeName = requireMessageType(env, messageType);
    if (env->ExceptionCheck()) {
        return nullptr;
    }
    try {
        SerializerCacheEntry& entry = serializerEntryForType(typeName);
        openzl::Compressor* compressor = entry.getSerializer().getCompressor();
        if (compressor == nullptr) {
            throwIllegalState(env, "No compressor available for graph detail export");
            return nullptr;
        }

        ZL_GraphID start{};
        bool hasStart = ZL_Compressor_getStartingGraphID(compressor->get(), &start);
        if (!hasStart) {
            throwIllegalState(env, "Starting graph not available");
            return nullptr;
        }

        std::unordered_set<uint64_t> visited;
        std::vector<ZL_GraphID> queue;
        queue.push_back(start);
        visited.insert(static_cast<uint64_t>(start.gid));

        std::ostringstream out;
        out << "{\n";
        out << "  \"start\": \"" << graphNameOrId(compressor->get(), start) << "\",\n";
        out << "  \"graphs\": [\n";

        bool firstGraph = true;
        for (size_t idx = 0; idx < queue.size(); ++idx) {
            ZL_GraphID gid = queue[idx];
            ZL_GraphType type = ZL_Compressor_getGraphType(compressor->get(), gid);
            ZL_GraphID base = ZL_Compressor_Graph_getBaseGraphID(compressor->get(), gid);
            ZL_GraphIDList successors = ZL_Compressor_Graph_getSuccessors(compressor->get(), gid);
            ZL_GraphIDList customGraphs = ZL_Compressor_Graph_getCustomGraphs(compressor->get(), gid);
            ZL_NodeIDList customNodes = ZL_Compressor_Graph_getCustomNodes(compressor->get(), gid);

            for (size_t s = 0; s < successors.nbGraphIDs; ++s) {
                uint64_t succId = static_cast<uint64_t>(successors.graphids[s].gid);
                if (visited.insert(succId).second) {
                    queue.push_back(successors.graphids[s]);
                }
            }
            for (size_t s = 0; s < customGraphs.nbGraphIDs; ++s) {
                uint64_t cid = static_cast<uint64_t>(customGraphs.graphids[s].gid);
                if (visited.insert(cid).second) {
                    queue.push_back(customGraphs.graphids[s]);
                }
            }

            if (!firstGraph) {
                out << ",\n";
            }
            firstGraph = false;

            out << "    {\n";
            out << "      \"id\": \"" << graphNameOrId(compressor->get(), gid) << "\",\n";
            out << "      \"type\": \"" << graphTypeName(type) << "\",\n";
            if (base.gid != 0) {
                out << "      \"base\": \"" << graphNameOrId(compressor->get(), base) << "\",\n";
            }
            out << "      \"successors\": [";
            for (size_t s = 0; s < successors.nbGraphIDs; ++s) {
                if (s > 0) {
                    out << ", ";
                }
                out << "\"" << graphNameOrId(compressor->get(), successors.graphids[s]) << "\"";
            }
            out << "],\n";

            out << "      \"customGraphs\": [";
            for (size_t s = 0; s < customGraphs.nbGraphIDs; ++s) {
                if (s > 0) {
                    out << ", ";
                }
                out << "\"" << graphNameOrId(compressor->get(), customGraphs.graphids[s]) << "\"";
            }
            out << "],\n";

            out << "      \"customNodes\": [";
            for (size_t n = 0; n < customNodes.nbNodeIDs; ++n) {
                if (n > 0) {
                    out << ", ";
                }
                const char* nodeName = ZL_Compressor_Node_getName(compressor->get(), customNodes.nodeids[n]);
                if (nodeName == nullptr) {
                    out << "\"\"";
                } else {
                    out << "\"" << nodeName << "\"";
                }
            }
            out << "]\n";
            out << "    }";
        }
        out << "\n  ]\n";
        out << "}\n";

        std::string json = out.str();
        return env->NewStringUTF(json.c_str());
    } catch (const std::exception& ex) {
        throwIllegalState(env, ex.what());
        return nullptr;
    }
} catch (...) {
    translateOpenZLException(env, "graphDetailJson");
    return nullptr;
}
