#include "flow_stats.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <sstream>

namespace convert {

namespace {

template<typename Array>
void writeArray(std::ostringstream& out, const Array& values) {
    out << '[';
    for (std::size_t i {0}; i < values.size(); ++i)
        out << (i ? "," : "") << values[i];
    out << ']';
}

}

FlowStats::FlowStats(std::size_t books)
    : books_(books)
{}

std::size_t FlowStats::distanceBucket(std::uint64_t ticks) {
    return std::min<std::size_t>(DISTANCE_BUCKETS - 1, std::bit_width(ticks));
}

std::size_t FlowStats::groupBucket(std::uint64_t count) {
    if (count <= 2) return count <= 1 ? 0 : 1;
    if (count <= 4) return 2;
    if (count <= 8) return 3;
    return 4;
}

std::size_t FlowStats::spreadBucket(std::int64_t ticks) {
    if (ticks <= 2) return ticks <= 1 ? 0 : 1;
    if (ticks <= 4) return 2;
    if (ticks <= 10) return 3;
    if (ticks <= 64) return 4;
    return 5;
}

void FlowStats::start(std::size_t book, const BookState& state) {
    PerBook& perBook = books_[book];
    perBook.previous = state;
    perBook.started = true;
}

void FlowStats::add(bool sell, std::int32_t price, std::int32_t ownBest, bool joinsLevel) {
    ++(joinsLevel ? addJoins_ : addCreates_);

    if (ownBest == 0) {
        ++addNoBest_;
        return;
    }

    std::int64_t distance = sell ? std::int64_t {price} - ownBest : std::int64_t {ownBest} - price;
    if (distance < 0) ++addImproves_;
    else ++addDistance_[distanceBucket(static_cast<std::uint64_t>(distance))];
}

void FlowStats::remove(Removal kind, bool sell, std::int32_t price, std::int32_t ownBest, bool emptiesLevel) {
    ++removals_[static_cast<std::size_t>(kind)][emptiesLevel ? 1 : 0];

    if (kind == Removal::fill || ownBest == 0) return;

    std::int64_t distance = sell ? std::int64_t {price} - ownBest : std::int64_t {ownBest} - price;
    if (distance >= 0) ++cancelDistance_[distanceBucket(static_cast<std::uint64_t>(distance))];
}

void FlowStats::group(std::uint32_t levels, std::uint32_t orders) {
    if (levels == 0 || orders == 0) return;
    ++groupLevels_[groupBucket(levels)];
    ++groupOrders_[groupBucket(orders)];
}

void FlowStats::closeWindow(std::size_t index, Window& window) {
    std::uint32_t bidRange = static_cast<std::uint32_t>(window.bidHigh - window.bidLow);
    std::uint32_t askRange = static_cast<std::uint32_t>(window.askHigh - window.askLow);
    ranges_[index].push_back(std::max(bidRange, askRange));
    window = {};
}

void FlowStats::message(std::size_t book, const BookState& state) {
    PerBook& perBook = books_[book];
    if (!perBook.started) start(book, state);
    const BookState& previous = perBook.previous;

    // Moves of the best
    if (previous.bestBid && state.bestBid && previous.bestBid != state.bestBid)
        ++bestChange_[distanceBucket(static_cast<std::uint64_t>(std::abs(std::int64_t {state.bestBid} - previous.bestBid)))];
    if (previous.bestAsk && state.bestAsk && previous.bestAsk != state.bestAsk)
        ++bestChange_[distanceBucket(static_cast<std::uint64_t>(std::abs(std::int64_t {state.bestAsk} - previous.bestAsk)))];

    // Spread
    if (state.bestBid && state.bestAsk) {
        std::int64_t spread = std::int64_t {state.bestAsk} - state.bestBid;
        if (spread <= 0) ++spreadLockedOrCrossed_;
        else ++spread_[spreadBucket(spread)];
    }

    // Range of the best over windows of messages
    for (std::size_t i {0}; i < WINDOWS; ++i) {
        Window& window = perBook.windows[i];
        if (state.bestBid) {
            window.bidLow = window.bidLow ? std::min(window.bidLow, state.bestBid) : state.bestBid;
            window.bidHigh = std::max(window.bidHigh, state.bestBid);
        }
        if (state.bestAsk) {
            window.askLow = window.askLow ? std::min(window.askLow, state.bestAsk) : state.bestAsk;
            window.askHigh = std::max(window.askHigh, state.bestAsk);
        }
        if (++window.messages == WINDOW_SIZES[i]) closeWindow(i, window);
    }

    // Size of the book
    if (++perBook.messages % SAMPLE_EVERY == 0) {
        samples_[0].push_back(state.restingBid);
        samples_[1].push_back(state.restingAsk);
        samples_[2].push_back(state.levelsBid);
        samples_[3].push_back(state.levelsAsk);
    }

    perBook.previous = state;
}

std::uint32_t FlowStats::percentile(std::vector<std::uint32_t> values, double fraction) {
    if (values.empty()) return 0;

    std::sort(values.begin(), values.end());
    std::size_t rank = static_cast<std::size_t>(std::ceil(fraction * static_cast<double>(values.size())));
    return values[std::clamp<std::size_t>(rank, 1, values.size()) - 1];
}

std::string FlowStats::toJson() const {
    std::ostringstream out;
    out << "{\"add_distance\":";
    writeArray(out, addDistance_);
    out << ",\"add_improves\":" << addImproves_ << ",\"add_no_best\":" << addNoBest_
        << ",\"cancel_distance\":";
    writeArray(out, cancelDistance_);
    out << ",\"adds_create_level\":" << addCreates_ << ",\"adds_join_level\":" << addJoins_;

    const char* names[REMOVALS] = {"cancel", "fill", "modify_away"};
    out << ",\"removals\":{";
    for (std::size_t i {0}; i < REMOVALS; ++i)
        out << (i ? "," : "") << '"' << names[i] << "\":{\"keeps_level\":" << removals_[i][0]
            << ",\"empties_level\":" << removals_[i][1] << '}';
    out << "},\"group_levels\":";
    writeArray(out, groupLevels_);
    out << ",\"group_orders\":";
    writeArray(out, groupOrders_);
    out << ",\"best_change\":";
    writeArray(out, bestChange_);

    out << ",\"best_range\":{";
    for (std::size_t i {0}; i < WINDOWS; ++i)
        out << (i ? "," : "") << '"' << WINDOW_SIZES[i] << "\":{\"windows\":" << ranges_[i].size()
            << ",\"p50\":" << percentile(ranges_[i], 0.5) << ",\"p90\":" << percentile(ranges_[i], 0.9)
            << ",\"p99\":" << percentile(ranges_[i], 0.99) << '}';

    const char* series[SERIES] = {"resting_bid", "resting_ask", "levels_bid", "levels_ask"};
    out << "},\"size\":{";
    for (std::size_t i {0}; i < SERIES; ++i) {
        std::vector<std::uint32_t> sorted = samples_[i];
        std::sort(sorted.begin(), sorted.end());
        out << (i ? "," : "") << '"' << series[i] << "\":{\"samples\":" << sorted.size()
            << ",\"min\":" << (sorted.empty() ? 0 : sorted.front())
            << ",\"median\":" << (sorted.empty() ? 0 : sorted[sorted.size() / 2])
            << ",\"max\":" << (sorted.empty() ? 0 : sorted.back()) << '}';
    }
    out << "},\"spread\":";
    writeArray(out, spread_);
    out << ",\"spread_locked_or_crossed\":" << spreadLockedOrCrossed_ << '}';
    return out.str();
}

}
