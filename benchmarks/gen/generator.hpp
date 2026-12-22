#pragma once

#include "alias.hpp"
#include "bench_abi.h"
#include "calibration.hpp"
#include "orderbook/orderbook.hpp"
#include "presets.hpp"
#include "rng.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <queue>
#include <string>
#include <vector>

// The replay format is 32-bit, whatever the book takes
using Qty = std::uint32_t;

// One fill of an IOC: the resting order, its price and the shares taken
struct Fill {
    orderbook::OrderID id;
    orderbook::Price price;
    Qty qty;
};

// What one step of the generator did
struct Event {
    bench_record record {};
    orderbook::OrderID newID {0};           // what the engine returned (ADD, IOC, MODIFY)
    Qty oldQty {0};                         // the order before a MODIFY or a CANCEL
    orderbook::Price oldPrice {0};
    std::vector<Fill> fills;                // IOC only

    // What the replay checksum adds for this record
    std::uint64_t checksumTerm() const;
};

struct GeneratorStats {
    std::uint64_t adds {0};
    std::uint64_t fullCancels {0};          // a scheduled death carried out
    std::uint64_t overdueCancels {0};       // adds that carried out an overdue death instead
    std::uint64_t lateness {0};             // messages those deaths waited for the chain, summed
    std::uint64_t partialCancels {0};
    std::uint64_t replaces {0};
    std::uint64_t iocs {0};
    std::uint64_t iocFills {0};
    std::uint64_t fallbackAdds {0};         // the chain asked for something that was not possible
    std::uint64_t maxLifetime {0};          // longest lifetime scheduled, in messages
    std::int32_t minPrice {INT32_MAX};
    std::int32_t maxPrice {INT32_MIN};

    // Taken every SAMPLE_EVERY steps
    std::vector<std::uint32_t> restingBids, restingAsks, levelsBids, levelsAsks;
};

constexpr std::uint64_t SAMPLE_EVERY = 65'536;

// Synthetic order flow for one book. A Markov chain on event x side says what happens next, a
// random walk with rare jumps moves the market, and measured histograms give the distance,
// the lifetime and the size of every add. The shadow book is the engine itself, so every ID,
// fill and checkpoint is exact.
class Generator {
    private:
        struct Death {
            std::uint64_t step;
            orderbook::OrderID id;
            bool operator>(const Death& other) const {return step > other.step;}
        };

        using DeathQueue = std::priority_queue<Death, std::vector<Death>, std::greater<Death>>;

        struct Live {
            orderbook::OrderID id;
            std::uint64_t death;
        };

        // Open addressing from an order ID to its place in live_; 0 is no key
        class IdMap {
            private:
                std::vector<std::uint64_t> keys_;
                std::vector<std::uint32_t> values_;
                std::size_t count_ {0};

                std::size_t home(std::uint64_t key) const;
                void grow();

            public:
                IdMap();
                std::size_t size() const {return count_;}
                bool find(std::uint64_t key, std::uint32_t& value) const;
                void set(std::uint64_t key, std::uint32_t value);
                void erase(std::uint64_t key);
                void clear();
        };

        const Calibration& tables_;
        Preset preset_;
        std::uint64_t driftPerMillion_;
        Rng rng_;

        std::vector<AliasTable> trans_;
        AliasTable addDist_;
        std::vector<AliasTable> life_;      // one per distance row, rows without counts borrow a neighbour's
        AliasTable size_;
        std::vector<std::pair<std::uint32_t, std::uint32_t>> sizeRange_;
        AliasTable move_;
        AliasTable share_;
        AliasTable ratio_;
        AliasTable levelsTouched_;
        AliasTable ordersTouched_;

        std::uint32_t walkThreshold_;
        std::uint32_t jumpThreshold_;
        std::uint32_t pullPerTick_;

        std::unique_ptr<orderbook::OrderBook> book_;
        orderbook::OrderID nextID_ {1};
        std::uint64_t step_ {0};
        std::int32_t market_ {MID0};
        std::uint64_t driftAccumulator_ {0};
        std::int64_t driftDirection_ {1};
        std::int64_t executionCredit_ {0};      // executions the chain drew minus the fills emitted
        bool drifting_ {false};             // the drift starts with the timed part, after the warm-up
        std::size_t previous_ {1};

        std::vector<Live> live_[2];         // resting orders by side, [0] bids and [1] asks
        IdMap where_;                       // id -> index << 1 | side
        DeathQueue deaths_[2];

        GeneratorStats stats_;

        static std::size_t sideIndex(bool buy) {return buy ? 0 : 1;}
        static orderbook::Side sideOf(bool buy) {return buy ? orderbook::Side::buy : orderbook::Side::sell;}

        void addResidents();
        void addLive(bool buy, orderbook::OrderID id, std::uint64_t death);
        void removeLive(orderbook::OrderID id);
        void renameLive(orderbook::OrderID oldID, orderbook::OrderID newID);
        const Death* earliestDeath(bool buy);

        orderbook::Price bestPrice(bool buy) const;     // 0 when the side is empty
        orderbook::Price clampPrice(bool buy, orderbook::Price price) const;
        void moveMarket();
        void fillRecord(Event& event, std::uint8_t op, bool sell, orderbook::Price price,
                Qty qty, std::uint32_t aux, orderbook::OrderID id) const;
        orderbook::OwnerID nextOwner() const {return static_cast<orderbook::OwnerID>(nextID_);}
        void checkID(const orderbook::OrderResult& result, orderbook::OrderID expected) const;

        std::int64_t sampleMove();
        Qty sampleSize();
        std::size_t sampleOrders();
        std::uint64_t sampleLifetime(std::size_t row);

        void cancelNow(orderbook::OrderID id, Event& event);
        void add(bool buy, Event& event);
        bool cancel(bool buy, Event& event);
        void nextFromChain(Event& event);
        bool replace(bool buy, Event& event);
        bool execute(bool restingBuy, Event& event);

    public:
        Generator(const Calibration& tables, const Preset& preset, std::uint64_t seed, std::uint64_t driftPerMillion);

        // Steps that are not written; call before begin()
        void warmUp(std::uint64_t messages);

        // Loads the resting orders into a fresh book with IDs 1 ... S, oldest first, and returns
        // them as the snapshot. Call once, before the first timed step.
        std::vector<bench_record> begin();

        // The next message; step() counts the messages so far
        void next(Event& event);
        std::uint64_t step() const {return step_;}

        // The state after the timed record with this index
        bench_checkpoint checkpoint(std::uint64_t record) const;

        const orderbook::OrderBook& book() const {return *book_;}
        const GeneratorStats& stats() const {return stats_;}
        std::int32_t market() const {return market_;}
};

// The state of a book as a checkpoint after the timed record with this index (0 = side empty)
bench_checkpoint checkpointOf(const orderbook::OrderBook& book, std::uint64_t record);

struct RunOptions {
    std::string presetName {"typical"};
    std::uint64_t seed {1};
    std::uint64_t messages {0};
    std::optional<std::uint64_t> warmup;    // the preset's warm-up when not given
    std::uint64_t drift {0};                // ticks per million messages
    bool snapshotOnly {false};
    std::string out;                        // a path, "-" for standard output, empty for none
    std::string itchOut;
};

struct RunSummary {
    std::uint64_t snapshotRecords {0};
    std::uint64_t timedRecords {0};
    std::uint64_t checkpoints {0};
    std::uint64_t checksum {0};
    std::uint64_t restingAtEnd {0};
    GeneratorStats stats;
    std::string json;
};

// Generates the replay (and the ITCH file) the options ask for. Throws on bad options or I/O errors.
RunSummary generate(const Calibration& tables, const RunOptions& options);

// Replays a written file into a fresh engine and compares IDs, fills, checkpoints and checksum.
// On failure, says what first went wrong.
bool verifyReplay(const std::string& path, std::string& problem);
