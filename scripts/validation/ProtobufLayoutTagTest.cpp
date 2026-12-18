// Compile against the matching JNI library and OpenZL headers. Exercise actual
// runtime metadata, which older OpenZL formats may discard in serialized frames.
#include "protobuf/ProtobufLayoutMismatch.h"

#include <cassert>
#include <vector>

using namespace openzl::protobuf::jni;

int main()
{
    uint32_t words[] = {kStructuredControlMagic, kStructuredControlFieldIds};
    std::vector<openzl::Output> outputs;
    auto control = openzl::Output::wrapNumeric(words, 2);
    control.commit(2);
    control.setIntMetadata(ZL_CLUSTERING_TAG_METADATA_ID, kStructuredFieldIdTag);
    outputs.emplace_back(std::move(control));
    assert(hasTaggedStructuredControls(outputs));

    words[1] = kStructuredControlFieldTypes; // A field-ID tag cannot carry a field-types header.
    bool malformed = false;
    try {
        (void)hasTaggedStructuredControls(outputs);
    } catch (const ProtobufLayoutMismatch&) {
        assert(false && "Malformed tagged data must not signal an alternate layout");
    } catch (const std::runtime_error&) {
        malformed = true;
    }
    assert(malformed);
}
