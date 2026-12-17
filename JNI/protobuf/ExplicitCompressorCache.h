#pragma once

#include <algorithm>
#include <cstddef>
#include <list>
#include <memory>
#include <string>
#include <utility>

namespace openzl::protobuf::jni {

// Reuse a few recently used converters on each worker. The byte limit covers
// serialized keys, while the entry limit also bounds the number of decoded
// converter copies kept idle. A conversion holds its own lease on the converter.
template <typename Converter>
class ExplicitCompressorCache {
public:
    std::shared_ptr<Converter> get(const std::string& type, std::string serialized)
    {
        auto entry = std::find_if(entries_.begin(), entries_.end(), [&](const Entry& candidate) {
            return candidate.type == type && candidate.serialized == serialized;
        });
        if (entry != entries_.end()) {
            entries_.splice(entries_.begin(), entries_, entry);
            return entry->converter;
        }

        auto converter = std::make_shared<Converter>(serialized);
        if (serialized.size() > kMaxKeyBytes || type.size() > kMaxKeyBytes - serialized.size()) {
            return converter;
        }

        const auto keyBytes = type.size() + serialized.size();
        entries_.push_front({ type, std::move(serialized), converter });
        keyBytes_ += keyBytes;
        while (entries_.size() > kMaxEntries || keyBytes_ > kMaxKeyBytes) {
            const auto& oldest = entries_.back();
            keyBytes_ -= oldest.type.size() + oldest.serialized.size();
            entries_.pop_back();
        }
        return converter;
    }

private:
    static constexpr std::size_t kMaxEntries = 4;
    static constexpr std::size_t kMaxKeyBytes = 4 * (std::size_t{1} << 20);

    struct Entry {
        std::string type;
        std::string serialized;
        std::shared_ptr<Converter> converter;
    };

    std::list<Entry> entries_;
    std::size_t keyBytes_ = 0;
};

} // namespace openzl::protobuf::jni
