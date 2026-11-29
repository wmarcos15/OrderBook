#include "latency_stats.hpp"

#include <algorithm>
#include <bit>

namespace latency {

std::size_t bucketOf(std::uint32_t value) {
    if (value < 8) return value;

    unsigned power = 31 - static_cast<unsigned>(std::countl_zero(value));
    std::size_t sub = (value >> (power - 3)) & 7;
    return (power - 2) * 8 + sub;
}

std::uint32_t bucketLow(std::size_t bucket) {
    if (bucket < 8) return static_cast<std::uint32_t>(bucket);

    unsigned power = static_cast<unsigned>(bucket / 8) + 2;
    std::uint64_t sub = bucket % 8;
    return static_cast<std::uint32_t>((8 + sub) << (power - 3));
}

std::uint32_t bucketHigh(std::size_t bucket) {
    if (bucket < 8) return static_cast<std::uint32_t>(bucket + 1);

    unsigned power = static_cast<unsigned>(bucket / 8) + 2;
    std::uint64_t high = (8 + bucket % 8 + 1) << (power - 3);
    return high > UINT32_MAX ? UINT32_MAX : static_cast<std::uint32_t>(high);
}

// Nearest rank: the smallest value with at least rank/10,000 of the values at or below it
static std::uint32_t valueAt(const std::vector<std::uint32_t>& sorted, std::uint64_t rank) {
    std::uint64_t n = sorted.size();
    std::uint64_t position = std::max<std::uint64_t>(1, (n * rank + 9'999) / 10'000);
    return sorted[position - 1];
}

Percentiles percentilesOf(std::vector<std::uint32_t>& values) {
    Percentiles result;
    if (values.empty()) return result;

    std::sort(values.begin(), values.end());
    result.n = values.size();
    result.p50 = valueAt(values, RANK_P50);
    result.p90 = valueAt(values, RANK_P90);
    result.p99 = valueAt(values, RANK_P99);
    result.p999 = valueAt(values, RANK_P999);
    result.p9999 = valueAt(values, RANK_P9999);
    result.max = values.back();
    return result;
}

// Indices of the count slowest ops among the given ones, ties broken by the lower index
static void slowest(const std::uint32_t* values, std::vector<std::uint64_t>& indices, std::size_t count) {
    auto slower = [values](std::uint64_t a, std::uint64_t b) {
        return values[a] != values[b] ? values[a] > values[b] : a < b;
    };

    if (count < indices.size()) {
        std::nth_element(indices.begin(), indices.begin() + static_cast<std::ptrdiff_t>(count), indices.end(), slower);
        indices.resize(count);
    }
}

Analysis analyse(const std::uint32_t* r0, const std::uint32_t* r1, const std::uint8_t* kinds,
        const std::uint8_t* allocs, std::size_t n) {
    Analysis analysis;
    analysis.repeats = r1 ? 2 : 1;

    const std::uint32_t* repeatValues[REPEATS] = {r0, r1};
    std::vector<std::uint64_t> slowIndices;

    for (std::size_t kind {0}; kind < BENCH_KINDS; ++kind) {
        std::vector<std::uint64_t> ofKind;
        for (std::size_t i {0}; i < n; ++i)
            if (kinds[i] == kind) ofKind.push_back(i);
        if (ofKind.empty()) continue;

        std::size_t slowCount = std::max<std::size_t>(1, (ofKind.size() + 999) / 1'000);

        for (std::size_t repeat {0}; repeat < analysis.repeats; ++repeat) {
            const std::uint32_t* values = repeatValues[repeat];

            std::vector<std::uint32_t> copy;
            copy.reserve(ofKind.size());
            for (std::uint64_t index : ofKind) {
                copy.push_back(values[index]);
                ++analysis.hist[kind][repeat][bucketOf(values[index])];
            }
            analysis.pct[kind][repeat] = percentilesOf(copy);

            std::vector<std::uint64_t> candidates = ofKind;
            slowest(values, candidates, slowCount);
            slowIndices.insert(slowIndices.end(), candidates.begin(), candidates.end());
        }
    }

    std::sort(slowIndices.begin(), slowIndices.end());
    slowIndices.erase(std::unique(slowIndices.begin(), slowIndices.end()), slowIndices.end());

    for (std::uint64_t index : slowIndices) {
        std::uint8_t kind = kinds[index];
        std::uint32_t first = r0[index];
        std::uint32_t second = r1 ? r1[index] : 0;
        bool recurs = r1 && first > analysis.pct[kind][0].p999 && second > analysis.pct[kind][1].p999;
        analysis.slow.push_back({index, kind, first, second, recurs, allocs[index] != 0});
    }
    return analysis;
}

}
