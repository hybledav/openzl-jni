#include "protobuf/NativeValidationBatch.h"

#include <array>
#include <cstdlib>
#include <set>

namespace {
using namespace openzl::protobuf::validation;

void require(bool condition)
{
    if (!condition) std::abort();
}

struct MockBackend {
    std::vector<int> calls;
    int failAt = -1;
    bool mismatch = false;
    bool impossibleEncode = false;
    bool impossibleDecode = false;
    Status failure = Status::InvalidInput;
    Probe base{Status::Valid, 100, 0};
    Probe incumbent{Status::Valid, 101, 0};
    Probe third{Status::GraphRejected};

    Probe probe(int graph) const
    {
        if (graph == 0) return base;
        if (graph == 1) return incumbent;
        if (graph == 2) return {Status::RawFallback, 315, 1};
        if (graph == 3) return third;
        return {Status::Valid, 100 + graph, 0};
    }

    Stats run(int graph, int passes)
    {
        calls.push_back(graph);
        Stats stats{Status::Valid, 100 + graph, 0, 3 * passes, 17, 19, 23, 29};
        if (static_cast<int>(calls.size()) == failAt) {
            if (mismatch) ++stats.bytes;
            if (impossibleEncode) stats.encodeCpu = stats.encodeWall + 1;
            else if (impossibleDecode) stats.decodeCpu = stats.decodeWall + 1;
            else if (failure == Status::Valid) stats.decodeCpu = 0;
            else return {failure};
        }
        return stats;
    }
};

void checkSchedule()
{
    MockBackend backend;
    auto result = runBatch({3, 6, 1, true}, backend);
    require(result.status == Status::Valid && result.reference == 1 && result.passes == 11);
    require(result.pairs.size() == 12 && backend.calls.size() == 24);
    require(result.probes[2].status == Status::RawFallback && result.probes[3].bytes == -1);
    std::array<int, 6> first{};
    std::set<std::pair<int, int>> seen;
    size_t offset = 0;
    for (const auto& p : result.pairs) {
        require(p.candidate == 4 || p.candidate == 5);
        require(p.block >= 0 && p.block < kBlocks);
        require(seen.emplace(p.block, p.candidate).second);
        require(p.reference.ops == 33 && p.challenger.ops == 33);
        require(backend.calls[offset++] == (p.referenceFirst ? 1 : p.candidate));
        require(backend.calls[offset++] == (p.referenceFirst ? p.candidate : 1));
        first[p.candidate] += p.referenceFirst;
    }
    require(first[4] == 3 && first[5] == 3);
    auto raw = flatten(result);
    require(raw.size() == 9 + 6 * 4 + 12 * 19);
    require(raw[0] == kMagic && raw[1] == kVersion && raw[7] == 6 && raw[8] == 12);
    result.status = Status::BackendFailure;
    raw = flatten(result);
    require(raw.size() == 9 + 6 * 4 && raw[8] == 0);
}

void checkDeclines()
{
    MockBackend backend;
    require(runBatch({3, 6, 1, false}, backend).status == Status::InvalidInput);
    require(runBatch({3, 6, 2, true}, backend).status == Status::InvalidInput);
    require(runBatch({500, 130, 1, true}, backend).status == Status::BudgetExceeded);
    require(runBatch({501, 2, 0, true}, backend).status == Status::BudgetExceeded);
    require(runBatch({3, 131, 0, true}, backend).status == Status::BudgetExceeded);
    int passes = 0;
    require(planStatus({2, 2, 0, true}, passes, kMaxSnapshotBytes) == Status::BudgetExceeded);
    backend.base = {Status::UnsupportedRoute};
    const auto unavailable = runBatch({3, 6, 0, true}, backend);
    require(unavailable.status == Status::UnsupportedRoute && unavailable.probes.size() == 1);
    backend.base = {Status::Valid, 100, 0};
    backend.incumbent = {Status::GraphRejected};
    require(runBatch({3, 6, 1, true}, backend).status == Status::GraphRejected);
    backend.incumbent = {Status::BackendFailure};
    require(runBatch({3, 6, 0, true}, backend).status == Status::BackendFailure);
    backend.third = {Status::InvariantFailure};
    require(runBatch({3, 6, 0, true}, backend).status == Status::InvariantFailure);
    backend.incumbent = {Status::Valid, 0, 0};
    require(runBatch({3, 6, 0, true}, backend).status == Status::InvariantFailure);
    require(backend.calls.empty());

    for (const auto failure : {Status::Valid, Status::TimerFailure, Status::BackendFailure}) {
        MockBackend broken;
        broken.failure = failure;
        broken.failAt = 9;
        const auto result = runBatch({3, 6, 1, true}, broken);
        require(result.status == (failure == Status::Valid ? Status::TimerFailure : failure));
        require(broken.calls.size() == 9);
        require(result.pairs.empty() && flatten(result)[8] == 0);
    }
    for (const int failAt : {9, 10}) {
        for (const bool encode : {true, false}) {
            MockBackend broken;
            broken.failAt = failAt;
            broken.impossibleEncode = encode;
            broken.impossibleDecode = !encode;
            const auto result = runBatch({3, 6, 1, true}, broken);
            require(result.status == Status::TimerFailure);
            require(result.pairs.empty() && flatten(result)[8] == 0);
        }
    }
    MockBackend combined;
    combined.failAt = 9;
    combined.impossibleDecode = true;
    combined.mismatch = true;
    const auto invalid = runBatch({3, 6, 1, true}, combined);
    require(invalid.status == Status::InvariantFailure && invalid.pairs.empty());
    require(flatten(invalid)[8] == 0);
    Stats equal{Status::Valid, 100, 0, 33, 17, 19, 17, 19};
    require(clocksValid(equal));
    try {
        (void)add(std::numeric_limits<int64_t>::max(), 1);
        std::abort();
    } catch (const std::overflow_error&) {
    }
}
} // namespace

int main()
{
    checkSchedule();
    checkDeclines();
}
