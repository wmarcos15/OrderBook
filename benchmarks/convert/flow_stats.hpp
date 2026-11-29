#pragma once
#include "fifo_book.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace convert {

enum class Removal {cancel, fill, modifyAway};

// The order flow statistics of the converted books, in the timed section: where orders arrive and
// leave relative to the best, how they change the levels, how aggressors sweep, how the best and
// the spread move, and how big the books are. A converter reports each change of its model as an
// event, with the numbers read from the model just before it (add, remove) or the state just after
// it (message). Every book of a converter adds to the same totals.
//
// Buckets: a distance or a move is log2: 0, 1, 2-3, 4-7 ... up to 2^20 and above (22 buckets).
// A group size is 1, 2, 3-4, 5-8, 9+. A spread is 1, 2, 3-4, 5-10, 11-64, 65+ ticks.
class FlowStats {
    public:
        static constexpr std::size_t DISTANCE_BUCKETS = 22;
        static constexpr std::size_t GROUP_BUCKETS = 5;
        static constexpr std::size_t SPREAD_BUCKETS = 6;
        static constexpr std::size_t WINDOWS = 4;
        static constexpr std::size_t REMOVALS = 3;
        static constexpr std::uint64_t WINDOW_SIZES[WINDOWS] = {1'000, 10'000, 100'000, 1'000'000};
        static constexpr std::uint64_t SAMPLE_EVERY = 100'000;

        // Resting orders and levels of the books at each sample: bid orders, ask orders, bid levels, ask levels
        static constexpr std::size_t SERIES = 4;

    private:
        struct Window {
            std::uint64_t messages {0};
            std::int32_t bidLow {0}, bidHigh {0}, askLow {0}, askHigh {0};
        };

        struct PerBook {
            bool started {false};
            BookState previous;
            std::uint64_t messages {0};
            std::array<Window, WINDOWS> windows {};
        };

        std::vector<PerBook> books_;

        std::array<std::uint64_t, DISTANCE_BUCKETS> addDistance_ {};
        std::array<std::uint64_t, DISTANCE_BUCKETS> cancelDistance_ {};
        std::uint64_t addImproves_ {0};
        std::uint64_t addNoBest_ {0};
        std::uint64_t addCreates_ {0};
        std::uint64_t addJoins_ {0};
        std::array<std::array<std::uint64_t, 2>, REMOVALS> removals_ {}; // [kind][keeps, empties]
        std::array<std::uint64_t, GROUP_BUCKETS> groupLevels_ {};
        std::array<std::uint64_t, GROUP_BUCKETS> groupOrders_ {};
        std::array<std::uint64_t, DISTANCE_BUCKETS> bestChange_ {};
        std::array<std::vector<std::uint32_t>, WINDOWS> ranges_;
        std::array<std::vector<std::uint32_t>, SERIES> samples_;
        std::array<std::uint64_t, SPREAD_BUCKETS> spread_ {};
        std::uint64_t spreadLockedOrCrossed_ {0};

        void closeWindow(std::size_t index, Window& window);

    public:
        explicit FlowStats(std::size_t books);

        static std::size_t distanceBucket(std::uint64_t ticks);
        static std::size_t groupBucket(std::uint64_t count);
        static std::size_t spreadBucket(std::int64_t ticks);

        // The state of a book at the start of the timed section, so that the first message has
        // something to be compared with
        void start(std::size_t book, const BookState& state);

        // An order about to rest. ownBest is the best price of its side, 0 when the side is empty;
        // joinsLevel says whether a level already exists at its price.
        void add(bool sell, std::int32_t price, std::int32_t ownBest, bool joinsLevel);

        // An order about to leave, or to shrink, without being replaced at the same place. Only a
        // cancel and a modifyAway (it moves or is replaced) count for the distance; ownBest is
        // read before the removal.
        void remove(Removal kind, bool sell, std::int32_t price, std::int32_t ownBest, bool emptiesLevel);

        // An aggressor group that has been applied: the levels and orders it touched
        void group(std::uint32_t levels, std::uint32_t orders);

        // The book after one source message was applied
        void message(std::size_t book, const BookState& state);

        const std::array<std::uint64_t, DISTANCE_BUCKETS>& addDistance() const {return addDistance_;}
        const std::array<std::uint64_t, DISTANCE_BUCKETS>& cancelDistance() const {return cancelDistance_;}
        std::uint64_t addImproves() const {return addImproves_;}
        std::uint64_t addNoBest() const {return addNoBest_;}
        std::uint64_t addCreates() const {return addCreates_;}
        std::uint64_t addJoins() const {return addJoins_;}
        std::uint64_t removalsEmptying(Removal kind) const {return removals_[static_cast<std::size_t>(kind)][1];}
        std::uint64_t removalsKeeping(Removal kind) const {return removals_[static_cast<std::size_t>(kind)][0];}
        const std::array<std::uint64_t, GROUP_BUCKETS>& groupLevels() const {return groupLevels_;}
        const std::array<std::uint64_t, GROUP_BUCKETS>& groupOrders() const {return groupOrders_;}
        const std::array<std::uint64_t, DISTANCE_BUCKETS>& bestChange() const {return bestChange_;}
        const std::vector<std::uint32_t>& ranges(std::size_t window) const {return ranges_[window];}
        const std::vector<std::uint32_t>& samples(std::size_t series) const {return samples_[series];}
        const std::array<std::uint64_t, SPREAD_BUCKETS>& spread() const {return spread_;}
        std::uint64_t spreadLockedOrCrossed() const {return spreadLockedOrCrossed_;}

        // Value at a fraction (0.5, 0.9, 0.99) of the sorted values, by nearest rank; 0 for none
        static std::uint32_t percentile(std::vector<std::uint32_t> values, double fraction);

        // A JSON object with every statistic
        std::string toJson() const;
};

}
