#include "protobuf/ExplicitCompressorCache.h"

#include <cassert>
#include <memory>
#include <stdexcept>
#include <string>

namespace {
struct Converter {
    explicit Converter(const std::string& serialized)
    {
        if (serialized == "invalid") {
            throw std::invalid_argument("invalid graph");
        }
    }
};

using Cache = openzl::protobuf::jni::ExplicitCompressorCache<Converter>;

void entryLimitAndRecency()
{
    Cache cache;
    std::weak_ptr<Converter> first = cache.get("type", "first");
    std::weak_ptr<Converter> second = cache.get("type", "second");
    std::weak_ptr<Converter> third = cache.get("type", "third");
    std::weak_ptr<Converter> fourth = cache.get("type", "fourth");
    assert(cache.get("type", "first") == first.lock());
    auto fifth = cache.get("type", "fifth");
    assert(second.expired());
    assert(!first.expired() && !third.expired() && !fourth.expired());
    assert(cache.get("type", "fifth") == fifth);
    // The type participates in identity even for the same graph bytes.
    assert(cache.get("other-type", "fifth") != fifth);
}

void keyByteLimitAndOversizedKeys()
{
    constexpr size_t twoMiB = 2 * 1024 * 1024;
    Cache cache;
    std::string firstKey(twoMiB, 'a');
    std::string secondKey(twoMiB, 'b');
    std::weak_ptr<Converter> first = cache.get("type", firstKey);
    assert(!first.expired());
    std::weak_ptr<Converter> second = cache.get("type", secondKey);
    // Including both type strings, the keys exceed the 4 MiB budget.
    assert(first.expired() && !second.expired());
    std::weak_ptr<Converter> oversized = cache.get("type", std::string(2 * twoMiB, 'c'));
    assert(oversized.expired());
    assert(!second.expired());
}

void activeLeaseAndFailedConstruction()
{
    Cache cache;
    auto active = cache.get("type", "active");
    std::weak_ptr<Converter> observed = active;
    for (int i = 0; i < 4; ++i) {
        cache.get("type", std::to_string(i));
    }
    // Eviction drops only the cache's lease. An in-progress call still owns the
    // converter and must not use a dangling pointer.
    assert(cache.get("type", "active") != active);
    active.reset();
    assert(observed.expired());
    auto existing = cache.get("type", "active");
    try {
        cache.get("type", "invalid");
        assert(false);
    } catch (const std::invalid_argument&) {
        assert(cache.get("type", "active") == existing);
    }
}
} // namespace

int main()
{
    entryLimitAndRecency();
    keyByteLimitAndOversizedKeys();
    activeLeaseAndFailedConstruction();
}
