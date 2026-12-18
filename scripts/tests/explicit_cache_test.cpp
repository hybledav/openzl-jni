#include "JNI/protobuf/ExplicitCompressorCache.h"

#include <cassert>
#include <memory>
#include <string>

namespace {
struct Converter {
    explicit Converter(const std::string&) {}
};

using Cache = openzl::protobuf::jni::ExplicitCompressorCache<Converter>;

void entryLimitAndLeases()
{
    Cache cache;
    auto active = cache.get("schema", "one");
    std::weak_ptr<Converter> oldest = active;
    std::weak_ptr<Converter> second = cache.get("schema", "two");
    cache.get("schema", "three");
    cache.get("schema", "four");
    assert(cache.get("schema", "one") == active); // A hit refreshes the LRU order.
    cache.get("schema", "five");
    assert(second.expired());
    assert(!oldest.expired());

    cache.get("schema", "six");
    cache.get("schema", "seven");
    cache.get("schema", "eight");
    cache.get("schema", "nine");
    assert(!oldest.expired()); // Eviction preserves an active lease.
    active.reset();
    assert(oldest.expired());
}

void keyByteLimit()
{
    Cache cache;
    constexpr std::size_t MiB = 1u << 20;
    std::weak_ptr<Converter> first = cache.get("schema", std::string(2 * MiB, 'a'));
    std::weak_ptr<Converter> second = cache.get("schema", std::string(2 * MiB, 'b'));
    // The keys include the schema string, so both no longer fit in 4 MiB.
    assert(first.expired());
    assert(!second.expired());
    auto oversized = cache.get("schema", std::string(4 * MiB, 'x'));
    std::weak_ptr<Converter> oversizedLease = oversized;
    oversized.reset();
    assert(oversizedLease.expired());
    assert(!second.expired());
}
} // namespace

int main()
{
    entryLimitAndLeases();
    keyByteLimit();
}
