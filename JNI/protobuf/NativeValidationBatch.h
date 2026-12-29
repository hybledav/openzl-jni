#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <vector>

namespace openzl::protobuf::validation {

// Private JNI wire format shared with OpenZLNativeValidation.
constexpr int64_t kMagic = 0x5A4C4556;
constexpr int64_t kVersion = 1;
constexpr int kBlocks = 6;
constexpr int kMinOpsPerBlock = 32;
constexpr int kMaxSamples = 500;
constexpr int kMaxGraphs = 130;
constexpr int64_t kMaxWork = 200000;
constexpr int64_t kMaxProcessedBytes = int64_t{8} << 30;
constexpr size_t kMaxSnapshotBytes = size_t{64} << 20;
constexpr size_t kMaxGraphBytes = size_t{16} << 20;
constexpr size_t kMaxLanes = 65536;

enum class Status : int64_t {
    Valid = 0,
    GraphRejected = 1,
    RawFallback = 2,
    UnsupportedRoute = 3,
    TimerFailure = 4,
    InvariantFailure = 5,
    BudgetExceeded = 6,
    InvalidInput = 7,
    BackendFailure = 8,
    UnsupportedPlatform = 9,
};
inline int64_t code(Status s)
{
    return static_cast<int64_t>(s);
}
inline bool validCode(Status s)
{
    return code(s) >= 0 && code(s) <= code(Status::UnsupportedPlatform);
}
struct Stats {
    Status status = Status::InvalidInput;
    // In failure/unsupported observations, absent numbers are -1, not zero.
    int64_t bytes = -1;
    int64_t fallbacks = -1;
    int64_t ops = -1;
    int64_t encodeCpu = -1;
    int64_t decodeCpu = -1;
    int64_t encodeWall = -1;
    int64_t decodeWall = -1;
};
struct Probe {
    Status status = Status::InvalidInput;
    int64_t bytes = -1;
    int64_t fallbacks = -1;
};
struct Pair {
    int candidate = -1;
    int block = -1;
    bool referenceFirst = false;
    Stats reference;
    Stats challenger;
};
struct Batch {
    Status status = Status::InvalidInput;  // non-Valid cannot select anything
    int samples = 0;
    int reference = -1;
    int passes = 0;
    std::vector<Probe> probes;
    std::vector<Pair> pairs;
};
struct Plan {
    int samples = 0;
    int graphs = 0;  // 0=default, incumbent index either 0 or 1
    int incumbent = 0;
    bool disjoint = false;
};
inline int64_t add(int64_t a, int64_t b)
{
    if (a < 0 || b < 0 || b > std::numeric_limits<int64_t>::max() - a)
        throw std::overflow_error("validation sum");
    return a + b;
}
inline bool probeValid(const Probe& p, int n)
{
    if (!validCode(p.status)) return false;
    if (p.status == Status::Valid) return p.bytes > 0 && p.fallbacks == 0;
    if (p.status == Status::RawFallback) return p.bytes > 0 && p.fallbacks > 0 && p.fallbacks <= n;
    return p.bytes == -1 && p.fallbacks == -1;
}
// Each thread-CPU interval is enclosed by the matching wall interval.
// Reject uncertain clock readings without clamping or scoring partial evidence.
inline bool clocksValid(const Stats& s)
{
    return s.encodeCpu > 0 && s.decodeCpu > 0 &&
           s.encodeCpu <= s.encodeWall && s.decodeCpu <= s.decodeWall;
}
inline Status observationStatus(const Stats& s, const Probe& p, int64_t ops)
{
    if (!validCode(s.status)) return Status::InvariantFailure;
    if (s.status != Status::Valid) return s.status;
    // A clock fault must never hide a known byte or count mismatch from the caller.
    if (s.bytes != p.bytes || s.fallbacks != 0 || s.ops != ops) return Status::InvariantFailure;
    return clocksValid(s) ? Status::Valid : Status::TimerFailure;
}
inline bool rejectedProbe(Status s)
{
    return s == Status::GraphRejected || s == Status::RawFallback;
}
inline Status planStatus(const Plan& p, int& passes, size_t snapshotBytes = 0)
{
    if (!p.disjoint || p.samples < 2 || p.graphs < 2 || (p.incumbent != 0 && p.incumbent != 1) ||
        p.incumbent >= p.graphs)
        return Status::InvalidInput;
    if (p.samples > kMaxSamples || p.graphs > kMaxGraphs) return Status::BudgetExceeded;
    passes = std::max(1, (kMinOpsPerBlock + p.samples - 1) / p.samples);
    // Upper-bound probe, per-pair fresh warm pass, and measured passes.
    const int64_t traversals = p.graphs + (p.graphs - 1) * 2 * kBlocks * (passes + 1);
    if (traversals * p.samples > kMaxWork || snapshotBytes > static_cast<size_t>(kMaxProcessedBytes / traversals))
        return Status::BudgetExceeded;
    return Status::Valid;
}
// Backend contract: prepare once before runBatch; probe(index) is untimed
// and verifies structure/byte limits; run(index,passes) builds fresh context,
// one fixed untimed warm pass, measures only native encode/decode for each pass,
// and verifies invariant bytes/typed output outside clock. No managed callbacks.
template <class Backend>
Batch runBatch(const Plan& p, Backend& backend)
{
    Batch out;
    out.samples = p.samples;
    out.status = planStatus(p, out.passes);
    if (out.status != Status::Valid) return out;
    out.probes.reserve(size_t(p.graphs));
    // Keep probes in fixed index order, not measured order. No warm/cold timing contamination.
    for (int i = 0; i < p.graphs; i++) {
        auto q = backend.probe(i);
        if (!probeValid(q, p.samples)) {
            out.status = Status::InvariantFailure;
            return out;
        }
        out.probes.push_back(q);
        // An incomplete default cannot supply canonical bytes to compare later graphs.
        // A declined challenger must not hide a subsequent integrity failure.
        if ((i == 0 && q.status != Status::Valid) || q.status == Status::InvariantFailure) {
            out.status = q.status;
            return out;
        }
    }
    out.reference = p.incumbent;
    auto ref = out.probes[size_t(out.reference)].status;
    // Incumbent failure/recovery remains under the existing whole Java evaluator.
    // Do not publish a new default based only on native partial evidence.
    if (ref != Status::Valid) {
        out.status = ref;
        return out;
    }
    // Existing reference has zero raw fallbacks; candidates introducing raw
    // are ineligible under the original guard. Unknown route is round decline,
    // never silently reject a graph that may be valid with Java wire fallback.
    std::vector<int> active;
    for (int i = 1; i < p.graphs; i++) {
        if (i == p.incumbent) continue;
        auto s = out.probes[size_t(i)].status;
        if (s == Status::Valid)
            active.push_back(i);
        else if (!rejectedProbe(s)) {
            out.status = s;
            return out;
        }
    }
    out.pairs.reserve(active.size() * kBlocks);
    // AB/BA/BA/AB/AB/BA and reverse candidate traversal on alternating blocks.
    static constexpr bool baseOrder[kBlocks] = {true, false, false, true, true, false};
    const int64_t ops = int64_t(p.samples) * out.passes;
    for (int block = 0; block < kBlocks; block++) {
        for (size_t j = 0; j < active.size(); j++) {
            size_t ordinal = (block % 2) ? active.size() - 1 - j : j;
            int candidate = active[ordinal];
            bool refFirst = baseOrder[block] ^ (ordinal % 2 != 0);
            Pair pair{candidate, block, refFirst, {}, {}};
            for (bool reference : {refFirst, !refFirst}) {
                int index = reference ? out.reference : candidate;
                auto& stats = reference ? pair.reference : pair.challenger;
                stats = backend.run(index, out.passes);
                auto status = observationStatus(stats, out.probes[size_t(index)], ops);
                if (status != Status::Valid) {
                    // No partial observations if a clock failed or any invariant changed.
                    out.pairs.clear();
                    out.status = status;
                    return out;
                }
            }
            out.pairs.push_back(pair);
        }
    }
    out.status = Status::Valid;
    return out;
}
inline void appendStats(std::vector<int64_t>& out, const Stats& s)
{
    out.insert(out.end(), {code(s.status), s.bytes, s.fallbacks, s.ops, s.encodeCpu, s.decodeCpu,
                           s.encodeWall, s.decodeWall});
}
// Wire: header, one probe per graph, then raw pair rows. Explicit version/length.
// The Java side selects the graph. Native code only returns measurements.
inline std::vector<int64_t> flatten(const Batch& b)
{
    std::vector<int64_t> out;
    const size_t pairCount = b.status == Status::Valid ? b.pairs.size() : 0;
    out.reserve(9 + b.probes.size() * 4 + pairCount * 19);
    out.insert(out.end(), {kMagic, kVersion, code(b.status), b.samples, b.reference, b.passes, kBlocks,
                           int64_t(b.probes.size()), int64_t(pairCount)});
    for (size_t i = 0; i < b.probes.size(); i++) {
        const auto& p = b.probes[i];
        out.insert(out.end(), {int64_t(i), code(p.status), p.bytes, p.fallbacks});
    }
    if (pairCount == 0) return out;
    for (const auto& p : b.pairs) {
        out.insert(out.end(), {p.candidate, p.block, p.referenceFirst ? 1 : 0});
        appendStats(out, p.reference);
        appendStats(out, p.challenger);
    }
    return out;
}
}  // namespace openzl::protobuf::validation
